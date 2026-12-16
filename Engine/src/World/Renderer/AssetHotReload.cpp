#include "wldpch.h"

#include "World/Renderer/AssetHotReload.h"

#include "World/Renderer/Material.h"

#include "World/Core/Application.h"
#include "World/Utils/Paths.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <system_error>
#include <utility>

namespace World
{
	namespace
	{
		constexpr uint64_t kFnvOffsetBasis = 0xcbf29ce484222325ull;
		constexpr uint64_t kFnvPrime = 0x100000001b3ull;

		uint64_t HashBytes(const void* data, std::size_t size)
		{
			uint64_t hash = kFnvOffsetBasis;
			const auto* bytes = static_cast<const unsigned char*>(data);
			for (std::size_t index = 0; index < size; ++index)
			{
				hash ^= bytes[index];
				hash *= kFnvPrime;
			}
			return hash;
		}

		std::filesystem::path DiskPathFor(const std::string& logicalPath)
		{
			return World::Paths::AssetRoot() / logicalPath;
		}

		bool StartsWithCaseInsensitive(std::string_view text, std::string_view prefix)
		{
			if (text.size() < prefix.size())
				return false;
			for (size_t i = 0; i < prefix.size(); ++i)
			{
				if (std::tolower(static_cast<unsigned char>(text[i]))
					!= std::tolower(static_cast<unsigned char>(prefix[i])))
					return false;
			}
			return true;
		}

		std::filesystem::path ResolveDiskPathForStat(const std::string& logicalPath)
		{
			if (logicalPath.empty())
				return {};
			if (StartsWithCaseInsensitive(logicalPath, "engine/content/")
				|| StartsWithCaseInsensitive(logicalPath, "engine\\content\\"))
			{
				const std::filesystem::path& engineRoot = World::Paths::EngineContentRoot();
				if (!engineRoot.empty())
					return engineRoot / logicalPath.substr(15);
			}
			else if (StartsWithCaseInsensitive(logicalPath, "engine/")
				|| StartsWithCaseInsensitive(logicalPath, "engine\\"))
			{
				const std::filesystem::path& engineRoot = World::Paths::EngineContentRoot();
				if (!engineRoot.empty())
					return engineRoot / logicalPath.substr(7);
			}
			return DiskPathFor(logicalPath);
		}

		bool ReadDiskFileBytes(const std::filesystem::path& diskPath, std::vector<uint8_t>& out)
		{
			if (diskPath.empty())
				return false;
			std::ifstream file(diskPath, std::ios::binary | std::ios::ate);
			if (!file.is_open())
				return false;
			const std::streamoff fileSize = file.tellg();
			if (fileSize < 0)
				return false;
			file.seekg(0, std::ios::beg);
			out.resize(static_cast<std::size_t>(fileSize));
			if (fileSize > 0)
			{
				file.read(reinterpret_cast<char*>(out.data()), fileSize);
				if (!file && file.gcount() != fileSize)
				{
					out.clear();
					return false;
				}
			}
			return true;
		}

		bool StatDiskFile(const std::string& logicalPath, std::uintmax_t& outSize,
			std::filesystem::file_time_type& outMtime)
		{
			std::filesystem::path diskPath = ResolveDiskPathForStat(logicalPath);
			if (diskPath.empty())
				return false;
			std::error_code ec;
			std::filesystem::directory_entry entry(diskPath, ec);
			if (ec || !entry.is_regular_file(ec) || ec)
			{
				const std::filesystem::path& engineRoot = World::Paths::EngineContentRoot();
				if (!engineRoot.empty() && !StartsWithCaseInsensitive(logicalPath, "engine/")
					&& !StartsWithCaseInsensitive(logicalPath, "engine\\"))
				{
					diskPath = engineRoot / logicalPath;
					entry.assign(diskPath, ec);
					if (ec || !entry.is_regular_file(ec) || ec)
						return false;
				}
				else
				{
					return false;
				}
			}
			const std::uintmax_t size = entry.file_size(ec);
			if (ec)
				return false;
			const std::filesystem::file_time_type mtime = entry.last_write_time(ec);
			if (ec)
				return false;
			outSize = size;
			outMtime = mtime;
			return true;
		}

		constexpr int kMaxMaterialParentDepth = 8;

		AssetFingerprint FingerprintAssetInternal(const std::string& logicalPath, std::string* error, int depth);

		bool IsMaterialPath(const std::string& logicalPath)
		{
			return logicalPath.size() >= 5 && logicalPath.compare(logicalPath.size() - 5, 5, ".wmat") == 0;
		}

		void MixFingerprint(uint64_t& value, uint64_t other)
		{
			value ^= other;
			value *= kFnvPrime;
		}
	}

	bool ReadAssetBytes(const std::string& logicalPath, std::vector<uint8_t>& out, std::string* error)
	{
		if (logicalPath.empty())
		{
			if (error) *error = "asset path is empty";
			return false;
		}

		const std::filesystem::path primaryDisk = ResolveDiskPathForStat(logicalPath);
		if (ReadDiskFileBytes(primaryDisk, out))
		{
			if (error) error->clear();
			return true;
		}
		if (!StartsWithCaseInsensitive(logicalPath, "engine/")
			&& !StartsWithCaseInsensitive(logicalPath, "engine\\"))
		{
			const std::filesystem::path& engineRoot = World::Paths::EngineContentRoot();
			if (!engineRoot.empty() && ReadDiskFileBytes(engineRoot / logicalPath, out))
			{
				if (error) error->clear();
				return true;
			}
		}

		if (Application::HasInstance())
		{
			std::error_code vfsError;
			std::vector<uint8_t> bytes;
			if (Application::Get().GetContext().Vfs().Read(logicalPath, bytes, vfsError) && !bytes.empty())
			{
				out = std::move(bytes);
				if (error) error->clear();
				return true;
			}
		}

		if (error) *error = "asset not found: " + logicalPath;
		return false;
	}

	namespace
	{
		struct MaterialLinks
		{
			std::string Parent, Shader;
		};

		MaterialLinks ReadMaterialLinks(const std::vector<uint8_t>& bytes, uint64_t hash)
		{
			// Parsing is independent of the current project, but reading the
			// referenced files is not. Cache only the two normalized strings.
			// Compare the original bytes as well: a collision can only evict a
			// parsed document, never redirect the watch to a different asset.
			struct CachedDocument
			{
				std::string Source;
				MaterialLinks Links;
			};
			static std::array<CachedDocument, 128> documents;
			static std::mutex mutex;
			const bool cacheable = !bytes.empty() && bytes.size() <= 16 * 1024;
			auto& entry = documents[hash % documents.size()];
			if (cacheable)
			{
				std::lock_guard<std::mutex> guard(mutex);
				if (entry.Source.size() == bytes.size() &&
					std::memcmp(entry.Source.data(), bytes.data(), bytes.size()) == 0)
					return entry.Links;
			}

			// Never hold the cache lock across parsing or recursive file reads.
			std::string text(bytes.begin(), bytes.end());
			MaterialDocument document;
			const bool parsed = MaterialIO::ParseDocument(text, document, nullptr).Success;
			MaterialLinks links;
			if (parsed)
				links.Parent = std::move(document.ParentPath);
			if (document.HasShader)
				links.Shader = std::move(document.Values.ShaderPath);
			if (cacheable && parsed)
			{
				CachedDocument fresh { std::move(text), links };
				std::lock_guard<std::mutex> guard(mutex);
				entry = std::move(fresh);
			}
			return links;
		}

		AssetFingerprint FingerprintAssetInternal(const std::string& logicalPath, std::string* error, int depth)
		{
			AssetFingerprint result;
			if (logicalPath.empty())
			{
				if (error) *error = "asset path is empty";
				return result;
			}

			std::vector<uint8_t> bytes;
			std::string readError;
			if (ReadAssetBytes(logicalPath, bytes, &readError))
			{
				result.Value = (bytes.empty() ? kFnvOffsetBasis : HashBytes(bytes.data(), bytes.size()));
				result.FromContent = true;
				result.Exists = true;

				if (IsMaterialPath(logicalPath) && depth < kMaxMaterialParentDepth)
				{
					const auto links = ReadMaterialLinks(bytes, result.Value);
					if (!links.Parent.empty())
					{
						const AssetFingerprint parent =
							FingerprintAssetInternal(links.Parent, nullptr, depth + 1);
						MixFingerprint(result.Value, parent.Value);
						MixFingerprint(result.Value, parent.Exists ? 0x9e3779b97f4a7c15ull : 0ull);
					}
					if (!links.Shader.empty())
					{
						const AssetFingerprint shader =
							FingerprintAssetInternal(links.Shader, nullptr, depth + 1);
						MixFingerprint(result.Value, shader.Value);
						MixFingerprint(result.Value, shader.Exists ? 0x9e3779b97f4a7c15ull : 0ull);
					}
				}
				if (error) error->clear();
				return result;
			}

			std::error_code ec;
			const std::filesystem::path diskPath = DiskPathFor(logicalPath);
			const uintmax_t size = std::filesystem::file_size(diskPath, ec);
			if (ec)
			{
				if (error) *error = readError;
				return result;
			}
			const std::filesystem::file_time_type writeTime = std::filesystem::last_write_time(diskPath, ec);
			if (ec)
			{
				if (error) *error = readError;
				return result;
			}
			const std::string key = std::to_string(static_cast<unsigned long long>(size)) + "|" +
				std::to_string(static_cast<long long>(writeTime.time_since_epoch().count()));
			result.Value = HashBytes(key.data(), key.size());
			result.FromContent = false;
			result.Exists = true;
			if (error) error->clear();
			return result;
		}
	}

	AssetFingerprint FingerprintAsset(const std::string& logicalPath, std::string* error)
	{
		return FingerprintAssetInternal(logicalPath, error, 0);
	}

	AssetFileWatch::AssetFileWatch(double debounceSeconds, bool metadataFastPath)
		: m_MetadataFastPath(metadataFastPath)
	{
		if (std::isfinite(debounceSeconds) && debounceSeconds > 0.0)
			m_DebounceSeconds = debounceSeconds;
	}

	void AssetFileWatch::Watch(const std::string& logicalPath)
	{
		if (logicalPath.empty())
			return;
		Entry entry;
		entry.Stable = FingerprintAsset(logicalPath);
		entry.Pending = entry.Stable;
		if (m_MetadataFastPath)
			entry.HasDiskStamp = StatDiskFile(logicalPath, entry.DiskSize, entry.DiskMtime);
		m_Entries[logicalPath] = std::move(entry);
	}

	void AssetFileWatch::Unwatch(const std::string& logicalPath)
	{
		m_Entries.erase(logicalPath);
	}

	void AssetFileWatch::Clear()
	{
		m_Entries.clear();
	}

	bool AssetFileWatch::IsWatched(const std::string& logicalPath) const
	{
		return m_Entries.find(logicalPath) != m_Entries.end();
	}

	std::vector<std::string> AssetFileWatch::WatchedPaths() const
	{
		std::vector<std::string> paths;
		paths.reserve(m_Entries.size());
		for (const auto& entry : m_Entries)
			paths.push_back(entry.first);
		std::sort(paths.begin(), paths.end());
		return paths;
	}

	std::vector<std::string> AssetFileWatch::Poll(double deltaSeconds)
	{
		std::vector<std::string> changed;
		if (!std::isfinite(deltaSeconds) || deltaSeconds < 0.0)
			deltaSeconds = 0.0;

		for (auto& [path, entry] : m_Entries)
		{
			std::uintmax_t diskSize = 0;
			std::filesystem::file_time_type diskMtime {};
			const bool haveDiskStamp = m_MetadataFastPath && StatDiskFile(path, diskSize, diskMtime);
			if (m_MetadataFastPath && !entry.HasPending && entry.Stable.Exists && entry.Stable.FromContent
				&& entry.HasDiskStamp && haveDiskStamp
				&& diskSize == entry.DiskSize && diskMtime == entry.DiskMtime)
			{
				continue;
			}
			const AssetFingerprint current = FingerprintAsset(path);
			if (haveDiskStamp)
			{
				entry.DiskSize = diskSize;
				entry.DiskMtime = diskMtime;
				entry.HasDiskStamp = true;
			}
			else
			{
				entry.HasDiskStamp = false;
			}
			if (current.Exists == entry.Stable.Exists && current.Value == entry.Stable.Value)
			{
				entry.HasPending = false;
				entry.Elapsed = 0.0;
				continue;
			}
			if (!entry.HasPending || current.Value != entry.Pending.Value
				|| current.Exists != entry.Pending.Exists)
			{
				entry.Pending = current;
				entry.HasPending = true;
				entry.Elapsed = 0.0;
				continue;
			}
			entry.Elapsed += deltaSeconds;
			if (entry.Elapsed >= m_DebounceSeconds)
			{
				entry.Stable = entry.Pending;
				entry.HasPending = false;
				entry.Elapsed = 0.0;
				changed.push_back(path);
			}
		}

		std::sort(changed.begin(), changed.end());
		return changed;
	}
}
