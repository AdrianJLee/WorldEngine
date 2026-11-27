#include "wldpch.h"
#include "Texture/TextureImportWatch.h"

#include "Texture/TextureArtifactBaker.h"

#include "WUI/Panels/TextureSettingsPanel.h"

#include "World/Core/Sha256.h"
#include "World/Renderer/MaterialLibrary.h"
#include "World/Renderer/Texture/TextureCompiler.h"
#include "World/Utils/Paths.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <fstream>
#include <iterator>
#include <sstream>
#include <utility>

namespace World
{
	namespace
	{
		const char* const kSourceCandidates[] = { ".png", ".jpg", ".jpeg", ".tga", ".bmp" };
		constexpr std::size_t kReadChunkBytes = 8192;
		constexpr std::size_t kHeaderProbeLimit = Editor::TextureImportWatch::kHeaderProbeBytes;

		double WallClockSeconds()
		{
			return std::chrono::duration<double>(
				std::chrono::steady_clock::now().time_since_epoch()).count();
		}

		std::string LowerExtension(const std::filesystem::path& path)
		{
			std::string extension = path.extension().string();
			std::transform(extension.begin(), extension.end(), extension.begin(),
				[](unsigned char character) { return static_cast<char>(std::tolower(character)); });
			return extension;
		}

		bool IsTextureAssetFilePath(const std::filesystem::path& path)
		{
			return LowerExtension(path) == ".wtex";
		}

		std::string TrimAscii(const std::string& text)
		{
			const auto notSpace = [](unsigned char character) { return std::isspace(character) == 0; };
			std::string trimmed = text;
			trimmed.erase(trimmed.begin(), std::find_if(trimmed.begin(), trimmed.end(), notSpace));
			trimmed.erase(std::find_if(trimmed.rbegin(), trimmed.rend(), notSpace).base(), trimmed.end());
			return trimmed;
		}

		bool ReadFileBytes(const std::filesystem::path& path, std::vector<uint8_t>& out,
			std::string& error)
		{
			std::ifstream input(path, std::ios::binary);
			if (!input.is_open())
			{
				error = "cannot read " + path.generic_string();
				return false;
			}
			input.seekg(0, std::ios::end);
			const std::streamoff size = input.tellg();
			if (size < 0)
			{
				error = "cannot read " + path.generic_string();
				return false;
			}
			input.seekg(0, std::ios::beg);
			out.resize(static_cast<std::size_t>(size));
			if (size > 0)
			{
				input.read(reinterpret_cast<char*>(out.data()), size);
				if (!input && input.gcount() != size)
				{
					out.clear();
					error = "cannot read " + path.generic_string();
					return false;
				}
			}
			return true;
		}

		bool ProbeTextureAssetHeader(const std::filesystem::path& file, bool& outContainer,
			std::string& outSource)
		{
			outContainer = false;
			outSource.clear();
			std::ifstream input(file, std::ios::binary);
			if (!input.is_open())
				return false;
			std::string text;
			text.reserve(kReadChunkBytes);
			char buffer[kReadChunkBytes];
			while (text.size() < kHeaderProbeLimit && input.good())
			{
				input.read(buffer, static_cast<std::streamsize>(sizeof(buffer)));
				const std::streamsize read = input.gcount();
				if (read <= 0)
					break;
				text.append(buffer, static_cast<std::size_t>(read));
				const std::size_t marker = text.find(kTextureAssetPayloadMarker);
				if (marker != std::string::npos)
				{
					text.erase(marker);
					outContainer = true;
					break;
				}
			}
			std::istringstream stream(text);
			std::string line;
			while (std::getline(stream, line))
			{
				const std::string trimmed = TrimAscii(line);
				if (trimmed.rfind("source:", 0) != 0)
					continue;
				std::string value = TrimAscii(trimmed.substr(std::string("source:").size()));
				if (value.size() >= 2
					&& ((value.front() == '"' && value.back() == '"')
						|| (value.front() == '\'' && value.back() == '\'')))
					value = value.substr(1, value.size() - 2);
				outSource = value;
				break;
			}
			return true;
		}
	}

	namespace Editor
	{
		TextureImportWatch::~TextureImportWatch()
		{
			Shutdown();
		}

		void TextureImportWatch::Poll(double deltaSeconds)
		{
			const std::filesystem::path contentRoot = Paths::AssetRoot();
			if (contentRoot.empty())
				return;
			if (contentRoot != m_ContentRoot)
			{
				m_ContentRoot = contentRoot;
				m_Files.clear();
				m_Assets.clear();
				m_Fingerprints.clear();
				for (auto& [key, fut] : m_PendingHashes)
					if (fut.valid()) fut.wait();
				m_PendingHashes.clear();
				m_RescanTimer = 0.0;
				m_FingerprintTimer = 0.0;
			}
			PollAsyncRescan();
			m_RescanTimer -= deltaSeconds;
			if (m_RescanTimer <= 0.0)
			{
				m_RescanTimer = kRescanSeconds;
				Rescan();
			}

			m_FingerprintTimer += deltaSeconds;
			if (m_FingerprintTimer >= kFingerprintPollSeconds)
			{
				const double fpDelta = m_FingerprintTimer;
				m_FingerprintTimer = 0.0;
				std::vector<std::string> stableChanges;
				for (const WatchFile& file : m_Files)
				{
					std::unordered_map<std::string, Fingerprint>::iterator found =
						m_Fingerprints.find(file.Absolute.generic_string());
					if (found == m_Fingerprints.end())
						continue;
					UpdateFingerprint(file, found->second, fpDelta, stableChanges);
				}
				for (const std::string& assetLogical : stableChanges)
					EnqueueBake(assetLogical);
			}
		}

		void TextureImportWatch::PollAsyncRescan()
		{
			if (!m_RescanRunning || !m_RescanFuture.valid())
				return;
			if (m_RescanFuture.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready)
				return;
			RescanSnapshot snap = m_RescanFuture.get();
			m_RescanRunning = false;
			if (snap.ContentRoot != m_ContentRoot)
				return;
			ApplyRescanResult(std::move(snap.Files), std::move(snap.Assets));
			if (m_Assets.size() != m_ReportedAssetCount || m_Files.size() != m_ReportedFileCount)
			{
				m_ReportedAssetCount = m_Assets.size();
				m_ReportedFileCount = m_Files.size();
				WLD_CORE_INFO("[asset-hot-reload] texture watch: {0} asset(s), {1} file(s) under '{2}'",
					m_Assets.size(), m_Files.size(), m_ContentRoot.generic_string());
			}
		}

		void TextureImportWatch::Rescan()
		{
			if (m_ContentRoot.empty() || !std::filesystem::is_directory(m_ContentRoot))
			{
				m_Files.clear();
				m_Assets.clear();
				m_Fingerprints.clear();
				for (auto& [key, fut] : m_PendingHashes)
					if (fut.valid()) fut.wait();
				m_PendingHashes.clear();
				return;
			}
			if (m_RescanRunning)
				return;

			const std::filesystem::path root = m_ContentRoot;
			m_RescanRunning = true;
			m_RescanFuture = std::async(std::launch::async, [root]() -> RescanSnapshot
			{
				RescanSnapshot snap;
				snap.ContentRoot = root;
				std::vector<std::filesystem::path> found;
				std::error_code walkError;
				std::filesystem::recursive_directory_iterator iterator(root,
					std::filesystem::directory_options::skip_permission_denied, walkError);
				const std::filesystem::recursive_directory_iterator end;
				while (!walkError && iterator != end)
				{
					std::error_code entryError;
					const std::filesystem::directory_entry entry = *iterator;
					if (entry.is_regular_file(entryError) && IsTextureAssetFilePath(entry.path()))
					{
						found.push_back(entry.path());
						if (found.size() >= kMaxWatchedAssets)
							break;
					}
					iterator.increment(walkError);
				}
				std::sort(found.begin(), found.end());

				for (const std::filesystem::path& absolute : found)
				{
					std::error_code relativeError;
					const std::filesystem::path relative =
						std::filesystem::relative(absolute, root, relativeError);
					if (relativeError || relative.empty() || relative.is_absolute())
						continue;
					const std::string logical = relative.generic_string();
					snap.Assets.push_back(logical);
					snap.Files.push_back(WatchFile { logical, absolute });

					bool container = false;
					std::string declaredSource;
					if (!ProbeTextureAssetHeader(absolute, container, declaredSource) || container)
						continue;
					std::string sourceLogical = declaredSource;
					if (sourceLogical.empty())
					{
						const std::filesystem::path asset(logical);
						for (const char* extension : kSourceCandidates)
						{
							const std::filesystem::path candidate =
								asset.parent_path() / (asset.stem().string() + extension);
							std::error_code existsError;
							if (std::filesystem::is_regular_file(root / candidate, existsError))
							{
								sourceLogical = candidate.generic_string();
								break;
							}
						}
					}
					if (sourceLogical.empty())
						continue;
					const std::filesystem::path sourceAbsolute = root / sourceLogical;
					std::error_code existsError;
					if (!std::filesystem::is_regular_file(sourceAbsolute, existsError))
						continue;
					snap.Files.push_back(WatchFile { logical, sourceAbsolute });
				}
				return snap;
			});
		}

		void TextureImportWatch::ApplyRescanResult(std::vector<WatchFile>&& files,
			std::vector<std::string>&& assets)
		{
			std::unordered_map<std::string, Fingerprint> next;
			for (const WatchFile& file : files)
			{
				const std::string key = file.Absolute.generic_string();
				if (next.find(key) != next.end())
					continue;
				const auto existing = m_Fingerprints.find(key);
				next.emplace(key, existing != m_Fingerprints.end() ? existing->second
					: Fingerprint {});
			}

			m_Fingerprints.swap(next);
			m_Files.swap(files);
			m_Assets.swap(assets);
		}

		void TextureImportWatch::UpdateFingerprint(const WatchFile& file, Fingerprint& state,
			double deltaSeconds, std::vector<std::string>& outStableChanges)
		{
			const std::string key = file.Absolute.generic_string();
			auto pendingIt = m_PendingHashes.find(key);
			if (pendingIt != m_PendingHashes.end() && pendingIt->second.valid())
			{
				if (pendingIt->second.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready)
					return;
				const HashTaskResult res = pendingIt->second.get();
				m_PendingHashes.erase(pendingIt);
				if (!res.Ok)
				{
					state.Pending = false;
					state.PendingSeconds = 0.0;
					return;
				}
				if (!state.StampValid)
				{
					state.StampValid = true;
					state.Size = res.Size;
					state.Mtime = res.Mtime;
					state.Hash = res.Hash;
					state.HashKnown = true;
					state.Pending = false;
					state.PendingSeconds = 0.0;
					return;
				}
				if (state.HashKnown && res.Hash == state.Hash)
				{
					state.Size = res.Size;
					state.Mtime = res.Mtime;
					state.Pending = false;
					state.PendingSeconds = 0.0;
					return;
				}
				if (!state.Pending || state.PendingHash != res.Hash)
					state.PendingSeconds = 0.0;
				state.Pending = true;
				state.PendingHash = res.Hash;
				state.PendingSize = res.Size;
				state.PendingMtime = res.Mtime;
				return;
			}

			std::error_code statError;
			if (!std::filesystem::is_regular_file(file.Absolute, statError))
			{
				state = Fingerprint {};
				return;
			}
			const std::uintmax_t size = std::filesystem::file_size(file.Absolute, statError);
			if (statError)
				return;
			const std::filesystem::file_time_type mtime =
				std::filesystem::last_write_time(file.Absolute, statError);
			if (statError)
				return;

			if (!state.StampValid)
			{
				const std::filesystem::path absPath = file.Absolute;
				m_PendingHashes.emplace(key, std::async(std::launch::async,
					[absPath, size, mtime]() -> HashTaskResult
					{
						HashTaskResult res { size, mtime, false, {} };
						std::vector<uint8_t> bytes;
						std::string readError;
						if (ReadFileBytes(absPath, bytes, readError))
						{
							res.Hash = Crypto::Sha256Hex(bytes);
							res.Ok = true;
						}
						return res;
					}));
				return;
			}
			if (!state.Pending && size == state.Size && mtime == state.Mtime)
				return;
			if (state.Pending && size == state.PendingSize && mtime == state.PendingMtime)
			{
				state.PendingSeconds += deltaSeconds;
			}
			else
			{
				const std::filesystem::path absPath = file.Absolute;
				m_PendingHashes.emplace(key, std::async(std::launch::async,
					[absPath, size, mtime]() -> HashTaskResult
					{
						HashTaskResult res { size, mtime, false, {} };
						std::vector<uint8_t> bytes;
						std::string readError;
						if (ReadFileBytes(absPath, bytes, readError))
						{
							res.Hash = Crypto::Sha256Hex(bytes);
							res.Ok = true;
						}
						return res;
					}));
				return;
			}

			if (!state.Pending)
				return;
			if (state.PendingSeconds < kStableSeconds)
				return;
			state.Hash = state.PendingHash;
			state.HashKnown = true;
			state.Size = state.PendingSize;
			state.Mtime = state.PendingMtime;
			state.Pending = false;
			state.PendingSeconds = 0.0;
			WLD_CORE_INFO("[asset-hot-reload] texture changed '{0}' -> queued rebake", file.AssetLogical);
			outStableChanges.push_back(file.AssetLogical);
		}

		void TextureImportWatch::EnqueueBake(const std::string& assetLogical)
		{
			const TextureAssetDocument document = LoadTextureAssetDocument(m_ContentRoot, assetLogical);
			if (!document.Valid)
			{
				WLD_CORE_WARN("[asset-hot-reload] texture rebake skipped '{0}': {1}", assetLogical,
					document.Error);
				return;
			}
			TextureSourceResolution resolution;
			if (!ResolveTextureSource(m_ContentRoot, assetLogical, document.Settings, resolution))
			{
				WLD_CORE_WARN("[asset-hot-reload] texture rebake skipped '{0}': {1}", assetLogical,
					resolution.Error);
				return;
			}

			BakeRequest request;
			request.ContentRoot = m_ContentRoot;
			request.AssetLogical = assetLogical;
			request.SourceLogical = resolution.BytesLogical;
			request.Settings = document.Settings;
			if (resolution.Embedded && !document.Payload.empty())
				request.Bytes = document.Payload;
			else if (!resolution.BytesLogical.empty() && !resolution.Embedded)
				request.AbsoluteSource = (m_ContentRoot / resolution.BytesLogical).string();
			else
			{
				WLD_CORE_WARN("[asset-hot-reload] texture rebake skipped '{0}': "
					"the byte source is empty (container without payload)", assetLogical);
				return;
			}

			bool superseded = false;
			bool startedWorker = false;
			{
				std::lock_guard<std::mutex> lock(m_Mutex);
				if (m_Shutdown)
					return;
				request.Serial = ++m_Serial;
				const auto existing = m_Pending.find(assetLogical);
				if (existing != m_Pending.end())
				{
					existing->second = std::move(request);
					superseded = true;
				}
				else
				{
					m_Pending.emplace(assetLogical, std::move(request));
					m_PendingOrder.push_back(assetLogical);
				}
				if (!m_Worker.joinable())
				{
					m_Worker = std::thread([this] { WorkerLoop(); });
					startedWorker = true;
				}
			}
			if (superseded)
				WLD_CORE_INFO("[asset-hot-reload] texture watch: merged rebake for '{0}' (supersedes queued)",
					assetLogical);
			if (startedWorker)
				WLD_CORE_INFO("[asset-hot-reload] texture bake worker started");
			m_Cv.notify_one();
		}

		void TextureImportWatch::Pump()
		{
			std::vector<BakeOutcome> ready;
			{
				std::lock_guard<std::mutex> lock(m_Mutex);
				while (!m_ReadyOrder.empty())
				{
					const std::string key = m_ReadyOrder.front();
					m_ReadyOrder.pop_front();
					const auto found = m_Ready.find(key);
					if (found == m_Ready.end())
						continue;
					ready.push_back(std::move(found->second));
					m_Ready.erase(found);
				}
			}
			for (const BakeOutcome& outcome : ready)
			{
				if (!outcome.Success)
				{
					WLD_CORE_WARN("[asset-hot-reload] texture rebake failed '{0}': {1}",
						outcome.AssetLogical, outcome.Error);
					continue;
				}
				std::string commitError;
				const std::filesystem::path byteSourceFile = outcome.ContentRoot / outcome.SourceLogical;
				if (!CommitTextureArtifact(outcome.ContentRoot, outcome.SourceLogical, byteSourceFile,
						outcome.Bytes, outcome.Header, commitError))
				{
					WLD_CORE_WARN("[asset-hot-reload] texture rebake failed '{0}': {1}",
						outcome.AssetLogical, commitError);
					continue;
				}
				WLD_CORE_INFO("[asset-hot-reload] texture rebaked '{0}' ({1:.0f} ms)",
					outcome.AssetLogical, outcome.ElapsedMs);
				MaterialLibrary::Get().InvalidateTextureDependents(outcome.AssetLogical);
			}
		}

		void TextureImportWatch::Shutdown()
		{
			if (m_RescanFuture.valid())
				m_RescanFuture.wait();
			m_RescanRunning = false;
			for (auto& [key, fut] : m_PendingHashes)
				if (fut.valid()) fut.wait();
			m_PendingHashes.clear();
			{
				std::lock_guard<std::mutex> lock(m_Mutex);
				if (m_Shutdown)
					return;
				m_Shutdown = true;
			}
			m_Cv.notify_all();
			if (m_Worker.joinable())
				m_Worker.join();
			std::lock_guard<std::mutex> lock(m_Mutex);
			m_Pending.clear();
			m_PendingOrder.clear();
			m_Ready.clear();
			m_ReadyOrder.clear();
		}

		void TextureImportWatch::WorkerLoop()
		{
			for (;;)
			{
				BakeRequest request;
				{
					std::unique_lock<std::mutex> lock(m_Mutex);
					m_Cv.wait(lock, [this] { return m_Shutdown || !m_Pending.empty(); });
					if (m_Shutdown)
						return;
					if (m_PendingOrder.empty())
					{
						m_Pending.clear();
						continue;
					}
					const std::string frontKey = m_PendingOrder.front();
					m_PendingOrder.pop_front();
					const auto found = m_Pending.find(frontKey);
					if (found == m_Pending.end())
						continue;
					request = std::move(found->second);
					m_Pending.erase(found);
				}

				BakeOutcome outcome;
				outcome.Serial = request.Serial;
				outcome.ContentRoot = request.ContentRoot;
				outcome.AssetLogical = request.AssetLogical;
				outcome.SourceLogical = request.SourceLogical;
				const double started = WallClockSeconds();
				try
				{
					outcome.Success = !request.Bytes.empty()
						? TextureCompiler::BakeBytes(request.Bytes, request.Settings, outcome.Bytes,
							outcome.Header, outcome.Error)
						: TextureCompiler::BakeFile(std::filesystem::path(request.AbsoluteSource),
							request.Settings, outcome.Bytes, outcome.Header, outcome.Error);
				}
				catch (const std::exception& exception)
				{
					outcome.Success = false;
					outcome.Error = std::string("bake threw: ") + exception.what();
				}
				catch (...)
				{
					outcome.Success = false;
					outcome.Error = "bake threw an unknown exception";
				}
				outcome.ElapsedMs = (WallClockSeconds() - started) * 1000.0;

				bool dropped = false;
				{
					std::lock_guard<std::mutex> lock(m_Mutex);
					if (m_Shutdown)
						return;
					if (m_Pending.find(request.AssetLogical) != m_Pending.end())
					{
						dropped = true;
					}
					else
					{
						const std::string& key = request.AssetLogical;
						const auto ready = m_Ready.find(key);
						if (ready == m_Ready.end())
						{
							m_Ready.emplace(key, std::move(outcome));
							m_ReadyOrder.push_back(key);
						}
						else
							ready->second = std::move(outcome);
					}
				}
				if (dropped)
					WLD_CORE_INFO("[asset-hot-reload] texture watch: dropped superseded rebake for '{0}'",
						request.AssetLogical);
			}
		}
	}
}
