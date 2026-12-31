#include "wldpch.h"

#include "World/Renderer/Texture/TextureLibrary.h"

#include "World/Core/Log.h"
#include "World/Renderer/Renderer.h"
#include "World/Renderer/Texture/TextureData.h"
#include "World/Renderer/Texture/TextureImportSettings.h"
#include "World/Core/Thread/JobSystem.h"

#include <algorithm>
#include <string>
#include <vector>

namespace World
{
	namespace
	{
		Rhi::Format ArtifactRhiFormat(TextureBlockFormat block, bool srgb)
		{
			switch (block)
			{
				case TextureBlockFormat::Rgba8:
					return srgb ? Rhi::Format::R8G8B8A8_SRGB : Rhi::Format::R8G8B8A8_UNORM;
				case TextureBlockFormat::Rgba16f:
					return Rhi::Format::R16G16B16A16_SFLOAT;
				case TextureBlockFormat::Bc1:
					return srgb ? Rhi::Format::BC1_UNORM_SRGB : Rhi::Format::BC1_UNORM;
				case TextureBlockFormat::Bc3:
					return srgb ? Rhi::Format::BC3_UNORM_SRGB : Rhi::Format::BC3_UNORM;
				case TextureBlockFormat::Bc7:
					return srgb ? Rhi::Format::BC7_UNORM_SRGB : Rhi::Format::BC7_UNORM;
				case TextureBlockFormat::Bc5:
					return Rhi::Format::BC5_UNORM;
				case TextureBlockFormat::Bc4:
					return Rhi::Format::BC4_UNORM;
				default:
					return Rhi::Format::Undefined;
			}
		}

		const char* WrapName(TextureWrap wrap)
		{
			switch (wrap)
			{
				case TextureWrap::Repeat: return "repeat";
				case TextureWrap::Clamp: return "clamp";
				case TextureWrap::Mirror: return "mirror";
			}
			return "?";
		}

		const char* FilterName(TextureFilter filter)
		{
			switch (filter)
			{
				case TextureFilter::Point: return "point";
				case TextureFilter::Bilinear: return "bilinear";
				case TextureFilter::Trilinear: return "trilinear";
			}
			return "?";
		}

		Rhi::SamplerDesc ArtifactSamplerDesc(const std::string& path, const TextureArtifactHeader& header,
			uint32_t& outRequestedAnisotropy)
		{
			Rhi::SamplerDesc desc;
			switch (static_cast<TextureWrap>(header.Wrap))
			{
				case TextureWrap::Repeat:
					desc.AddressU = desc.AddressV = desc.AddressW = Rhi::SamplerAddressMode::Repeat;
					break;
				case TextureWrap::Clamp:
					desc.AddressU = desc.AddressV = desc.AddressW = Rhi::SamplerAddressMode::ClampToEdge;
					break;
				case TextureWrap::Mirror:
					desc.AddressU = desc.AddressV = desc.AddressW = Rhi::SamplerAddressMode::MirroredRepeat;
					break;
				default:
					WLD_CORE_WARN("[material] texture '{0}': artifact wrap={1} is unknown; using repeat",
						path, header.Wrap);
					desc.AddressU = desc.AddressV = desc.AddressW = Rhi::SamplerAddressMode::Repeat;
					break;
			}
			switch (static_cast<TextureFilter>(header.Filter))
			{
				case TextureFilter::Point:
					desc.MinFilter = Rhi::Filter::Nearest;
					desc.MagFilter = Rhi::Filter::Nearest;
					desc.MipmapMode = Rhi::SamplerMipmapMode::Nearest;
					break;
				case TextureFilter::Bilinear:
					desc.MinFilter = Rhi::Filter::Linear;
					desc.MagFilter = Rhi::Filter::Linear;
					desc.MipmapMode = Rhi::SamplerMipmapMode::Nearest;
					break;
				case TextureFilter::Trilinear:
					desc.MinFilter = Rhi::Filter::Linear;
					desc.MagFilter = Rhi::Filter::Linear;
					desc.MipmapMode = Rhi::SamplerMipmapMode::Linear;
					break;
				default:
					WLD_CORE_WARN("[material] texture '{0}': artifact filter={1} is unknown; using trilinear",
						path, header.Filter);
					desc.MinFilter = Rhi::Filter::Linear;
					desc.MagFilter = Rhi::Filter::Linear;
					desc.MipmapMode = Rhi::SamplerMipmapMode::Linear;
					break;
			}

			outRequestedAnisotropy = std::clamp(header.Anisotropy, 1u, 16u);
			float anisotropy = static_cast<float>(outRequestedAnisotropy);
			const Rhi::Capabilities& capabilities = Renderer::GetDevice()->GetCapabilities();
			if (anisotropy > 1.0f && !capabilities.AnisotropicFiltering)
				anisotropy = 1.0f;
			else if (anisotropy > capabilities.MaxSamplerAnisotropy)
				anisotropy = std::max(1.0f, capabilities.MaxSamplerAnisotropy);
			desc.MaxAnisotropy = anisotropy;
			return desc;
		}

		struct ArtifactLoadInfo
		{
			TextureBlockFormat Format = TextureBlockFormat::Rgba8;
			TextureWrap Wrap = TextureWrap::Repeat;
			TextureFilter Filter = TextureFilter::Trilinear;
			uint32_t RequestedAnisotropy = 1;
			Rhi::SamplerDesc Sampler;
		};

		std::string NormalizeTextureLookupPath(const std::string& path)
		{
			std::string normalized = path;
			std::replace(normalized.begin(), normalized.end(), '\\', '/');
			if (normalized.rfind("assets/", 0) == 0)
				normalized = normalized.substr(7);
			return normalized;
		}

		std::uint64_t MakeThumbnailKey(PathId path, uint32_t maxEdge)
		{
			return (static_cast<std::uint64_t>(path.Value) << 16) | (maxEdge & 0xFFFFu);
		}

		PathId ThumbnailPathFromKey(std::uint64_t key)
		{
			return PathId { static_cast<uint32_t>(key >> 16) };
		}

		Rhi::Handle<Rhi::Texture> CreateTextureFromArtifact(const std::string& path, const TextureAsset& asset,
			ArtifactLoadInfo& out, uint32_t maxEdge = 0)
		{
			const TextureArtifactHeader& header = asset.Header;
			Rhi::Device* device = Renderer::GetDevice().get();
			const Rhi::Format format = ArtifactRhiFormat(header.Format, header.Srgb);
			if (format == Rhi::Format::Undefined)
			{
				WLD_CORE_WARN("[material] texture '{0}': artifact format {1} has no RHI mapping; "
					"falling back to the source image", path, TextureBlockFormatName(header.Format));
				return nullptr;
			}
			if (IsBlockCompressed(header.Format) && !device->GetCapabilities().TextureCompressionBC)
			{
				WLD_CORE_WARN("[material] texture '{0}': device does not support BC texture compression; "
					"falling back to the source image", path);
				return nullptr;
			}

			const uint32_t maxMips = TextureArtifactHeader::MipCountFor(header.Width, header.Height);
			uint32_t mipLevels = header.MipCount;
			if (mipLevels > maxMips)
			{
				WLD_CORE_WARN("[material] texture '{0}': artifact declares {1} mips for {2}x{3}, "
					"clamping to {4}", path, mipLevels, header.Width, header.Height, maxMips);
				mipLevels = maxMips;
			}

			uint32_t startMip = 0;
			uint32_t uploadWidth = header.Width;
			uint32_t uploadHeight = header.Height;
			if (maxEdge > 0 && mipLevels > 1)
			{
				const bool bc = IsBlockCompressed(header.Format);
				for (uint32_t m = 0; m < mipLevels; ++m)
				{
					uint32_t mw = 0, mh = 0;
					header.MipExtent(m, mw, mh);
					if (bc && (mw < 4 || mh < 4))
						break;
					startMip = m;
					uploadWidth = mw;
					uploadHeight = mh;
					if (std::max(mw, mh) <= maxEdge)
						break;
				}
			}
			const uint32_t uploadMips = mipLevels - startMip;

			Rhi::TextureDesc desc;
			desc.Type = Rhi::TextureType::Texture2D;
			desc.Format = format;
			desc.Extent = { uploadWidth, uploadHeight, 1 };
			desc.MipLevels = uploadMips;
			desc.Usage = Rhi::TextureUsageSampled | Rhi::TextureUsageTransferDst;
			desc.SynchronousUpload = true;
			desc.DebugName = "Material." + path;
			Rhi::Handle<Rhi::Texture> texture = device->CreateTexture(desc);
			if (!texture)
			{
				WLD_CORE_WARN("[material] texture '{0}': creating a {1} texture failed; "
					"falling back to the source image", path, TextureBlockFormatName(header.Format));
				return nullptr;
			}

			std::vector<Rhi::TextureMipUpload> uploads;
			uploads.reserve(uploadMips);
			for (uint32_t mip = startMip; mip < mipLevels; ++mip)
			{
				const uint8_t* data = asset.MipData(mip);
				const uint64_t size = asset.MipSize(mip);
				if (!data || size == 0)
				{
					WLD_CORE_WARN("[material] texture '{0}': artifact mip {1} is missing; "
						"falling back to the source image", path, mip);
					return nullptr;
				}
				uploads.push_back(Rhi::TextureMipUpload { mip - startMip, data, size });
			}
			texture->SetDataMips(uploads.data(), uploads.size());

			WLD_CORE_INFO("[material] texture '{0}': artifact format={1} {2}x{3} mips={4} srgb={5}",
				path, TextureBlockFormatName(header.Format), header.Width, header.Height,
				mipLevels, header.Srgb ? 1 : 0);

			out.Format = header.Format;
			out.Wrap = static_cast<TextureWrap>(header.Wrap);
			out.Filter = static_cast<TextureFilter>(header.Filter);
			out.Sampler = ArtifactSamplerDesc(path, header, out.RequestedAnisotropy);
			out.Sampler.DebugName = "Material." + path + ".Sampler";
			return texture;
		}
	}

	TextureLibrary::AsyncResult DecodeTextureNow(const std::string& normalizedPath, uint32_t maxEdge = 0)
	{
		TextureLibrary::AsyncResult result;
		result.MaxEdge = maxEdge;
		const TextureAsset asset = LoadTextureAsset(normalizedPath, /*flipVertically*/ false);
		if (asset.FromArtifact)
		{
			result.UseSource = false;
			result.Asset = asset;
			result.Ok = true;
			return result;
		}

		result.UseSource = true;
		result.Source = (maxEdge > 0 && asset.Source.Valid)
			? DownsampleTextureData(asset.Source, maxEdge)
			: asset.Source;
		if (std::getenv("WLD_TRACE_3D"))
			WLD_CORE_INFO("[material] decode texture '{0}' valid={1} size={2}x{3}",
				normalizedPath, static_cast<int>(result.Source.Valid),
				result.Source.Width, result.Source.Height);
		result.Ok = result.Source.Valid;
		if (!result.Ok)
			result.Error = "texture could not be decoded";
		return result;
	}

	TextureLibrary& TextureLibrary::Get()
	{
		static TextureLibrary* instance = new TextureLibrary();
		return *instance;
	}

	void TextureLibrary::Shutdown()
	{
		Get().Clear();
	}

	void TextureLibrary::Clear()
	{
		m_ClearVersion = ++m_InvalidationVersion;
		m_PathVersions.clear();
		m_Entries.clear();
		m_ThumbEntries.clear();
		m_ThumbFailed.clear();
		m_Samplers.clear();
		m_Device = nullptr;

		{
			std::lock_guard<std::mutex> lock(m_AsyncMutex);
			m_AsyncResults.clear();
			m_AsyncReady.clear();
			m_AsyncPending.clear();
			m_ThumbAsyncResults.clear();
			m_ThumbAsyncReady.clear();
			m_ThumbAsyncPending.clear();
		}
		m_InFlight.Cancel();
		if (JobSystem::IsRunning())
			JobSystem::Wait(&m_InFlight);
	}

	bool TextureLibrary::InvalidatedSince(const std::string& logicalPath, uint64_t version) const
	{
		if (version < m_ClearVersion) return true;
		if (logicalPath.empty() || version == m_InvalidationVersion) return false;
		const auto found = m_PathVersions.find(StringPool::Get().InternPath(logicalPath).Value);
		return found != m_PathVersions.end() && found->second > version;
	}

	void TextureLibrary::Invalidate(PathId path)
	{
		if (!path.IsValid())
			return;

		m_PathVersions[path.Value] = ++m_InvalidationVersion;
		// A decode queued before reimport must not win a race against the
		// next request for this same logical path.
		{
			std::lock_guard<std::mutex> lock(m_AsyncMutex);
			for (bool srgb : { true, false })
			{
				const auto key = MakeKey(path, srgb);
				m_AsyncPending.erase(key);
				m_AsyncResults.erase(key);
			}
			m_AsyncReady.erase(std::remove(m_AsyncReady.begin(), m_AsyncReady.end(), path), m_AsyncReady.end());
			for (auto it = m_ThumbAsyncPending.begin(); it != m_ThumbAsyncPending.end(); )
			{
				if (ThumbnailPathFromKey(it->first) != path) { ++it; continue; }
				m_ThumbAsyncResults.erase(it->first);
				it = m_ThumbAsyncPending.erase(it);
			}
			m_ThumbAsyncReady.erase(std::remove_if(m_ThumbAsyncReady.begin(), m_ThumbAsyncReady.end(),
				[path](uint64_t key) { return ThumbnailPathFromKey(key) == path; }), m_ThumbAsyncReady.end());
		}

		std::vector<Rhi::Handle<Rhi::Texture>> oldHandles;
		for (const bool srgb : { true, false })
		{
			const auto cached = m_Entries.find(MakeKey(path, srgb));
			if (cached == m_Entries.end())
				continue;
			oldHandles.push_back(cached->second.Texture);
			m_Entries.erase(cached);
		}
		for (auto it = m_ThumbEntries.begin(); it != m_ThumbEntries.end(); )
		{
			if (ThumbnailPathFromKey(it->first) == path)
			{
				oldHandles.push_back(it->second);
				it = m_ThumbEntries.erase(it);
			}
			else
				++it;
		}
		for (auto it = m_ThumbFailed.begin(); it != m_ThumbFailed.end(); )
		{
			if (ThumbnailPathFromKey(*it) == path)
				it = m_ThumbFailed.erase(it);
			else
				++it;
		}
		if (oldHandles.empty())
			return;

		Renderer::QueueRelease([oldHandles]() {});
	}

	Rhi::Handle<Rhi::Texture> TextureLibrary::CreateWhite()
	{
		Rhi::TextureDesc desc;
		desc.Type = Rhi::TextureType::Texture2D;
		desc.Format = Rhi::Format::R8G8B8A8_UNORM;
		desc.Extent = { 1, 1, 1 };
		desc.Usage = Rhi::TextureUsageSampled | Rhi::TextureUsageTransferDst;
		desc.DebugName = "Material.White";
		Rhi::Handle<Rhi::Texture> texture = Renderer::GetDevice()->CreateTexture(desc);
		if (texture)
		{
			static const uint8_t white[4] = { 255, 255, 255, 255 };
			texture->SetData(white, sizeof(white));
		}
		return texture;
	}

	Rhi::Handle<Rhi::Texture> TextureLibrary::Upload(PathId path, AsyncResult& result, Entry& out,
		uint32_t maxEdge)
	{
		const std::string normalized(StringPool::Get().PathOf(path));
		if (result.UseSource)
		{
			const TextureData& data = result.Source;
			Rhi::TextureDesc desc;
			desc.Type = Rhi::TextureType::Texture2D;
			desc.Format = result.Srgb ? Rhi::Format::R8G8B8A8_SRGB : Rhi::Format::R8G8B8A8_UNORM;
			desc.Extent = { data.Width, data.Height, 1 };
			desc.Usage = Rhi::TextureUsageSampled | Rhi::TextureUsageTransferDst;
			desc.SynchronousUpload = true;
			desc.DebugName = "Material." + normalized;
			Rhi::Handle<Rhi::Texture> texture = Renderer::GetDevice()->CreateTexture(desc);
			if (texture && !data.Pixels.empty())
				texture->SetData(data.Pixels.data(), data.Pixels.size());
			return texture;
		}

		ArtifactLoadInfo info;
		Rhi::Handle<Rhi::Texture> texture = CreateTextureFromArtifact(normalized, result.Asset, info, maxEdge);
		if (texture)
		{
			out.FromArtifact = true;
			out.Format = info.Format;
			out.Wrap = info.Wrap;
			out.Filter = info.Filter;
			out.RequestedAnisotropy = info.RequestedAnisotropy;
			out.Sampler = info.Sampler;
			return texture;
		}
		AsyncResult fallback;
		fallback.Srgb = result.Srgb;
		fallback.UseSource = true;
		TextureData raw = LoadTextureData(ResolveTextureSourcePath(normalized), /*flipVertically*/ false);
		fallback.Source = (maxEdge > 0 && raw.Valid) ? DownsampleTextureData(raw, maxEdge) : std::move(raw);
		fallback.Ok = fallback.Source.Valid;
		if (!fallback.Ok && maxEdge > 0)
			return nullptr;
		return Upload(path, fallback, out, 0);
	}

	bool TextureLibrary::IsBc5Artifact(PathId path, bool srgb) const
	{
		if (!Renderer::GetDevice() || m_Device != Renderer::GetDevice().get() || !path.IsValid())
			return false;
		const auto cached = m_Entries.find(MakeKey(path, srgb));
		return cached != m_Entries.end() && cached->second.FromArtifact
			&& cached->second.Format == TextureBlockFormat::Bc5;
	}

	Rhi::Handle<Rhi::Sampler> TextureLibrary::GetSampler(PathId path, bool srgb)
	{
		Rhi::Device* device = Renderer::GetDevice().get();
		if (!device)
			return nullptr;

		if (m_Device != device)
		{
			m_Entries.clear();
			m_Samplers.clear();
			m_Device = device;
		}

		if (!path.IsValid())
			return nullptr;
		const std::string normalized(StringPool::Get().PathOf(path));
		const auto cached = m_Entries.find(MakeKey(path, srgb));
		if (cached == m_Entries.end() || !cached->second.FromArtifact)
			return nullptr;

		const Entry& entry = cached->second;
		const Rhi::SamplerDesc& desc = entry.Sampler;
		const std::string key = std::to_string(static_cast<int>(desc.AddressU)) + ":"
			+ std::to_string(static_cast<int>(desc.MinFilter)) + ":"
			+ std::to_string(static_cast<int>(desc.MipmapMode)) + ":"
			+ std::to_string(static_cast<int>(desc.MaxAnisotropy));
		const auto found = m_Samplers.find(key);
		if (found != m_Samplers.end())
			return found->second;

		Rhi::Handle<Rhi::Sampler> sampler = device->CreateSampler(desc);
		if (!sampler)
		{
			WLD_CORE_WARN("[material] texture '{0}': creating the artifact sampler failed; "
				"using the shared sampler", normalized);
			return nullptr;
		}
		m_Samplers.emplace(key, sampler);
		const std::string clampNote = desc.MaxAnisotropy < static_cast<float>(entry.RequestedAnisotropy)
			? " (clamped from " + std::to_string(entry.RequestedAnisotropy) + ")" : std::string();
		WLD_CORE_INFO("[material] per-texture sampler '{0}': wrap={1} filter={2} aniso={3}{4}",
			normalized, WrapName(entry.Wrap), FilterName(entry.Filter),
			static_cast<int>(desc.MaxAnisotropy), clampNote);
		return sampler;
	}

	Rhi::Handle<Rhi::Texture> TextureLibrary::Get(PathId path, bool srgb)
	{
		if (!Renderer::GetDevice())
			return nullptr;

		if (m_Device != Renderer::GetDevice().get())
		{
			m_Entries.clear();
			m_ThumbEntries.clear();
			m_ThumbFailed.clear();
			m_Samplers.clear();
			m_Device = Renderer::GetDevice().get();
		}

				std::string normalized = path.IsValid() ? StringPool::Get().PathOf(path) : std::string();
		if (normalized.rfind("assets/", 0) == 0 || normalized.rfind("assets\\", 0) == 0)
			normalized = normalized.substr(7);
		const std::uint64_t key = MakeKey(path, srgb);
		const auto cached = m_Entries.find(key);
		if (cached != m_Entries.end())
			return cached->second.Texture;

		Entry entry;
		if (normalized.empty())
		{
			entry.Texture = CreateWhite();
		}
		else
		{
			AsyncResult result;
			bool haveResult = false;
			{
				std::lock_guard<std::mutex> lock(m_AsyncMutex);
				if (const auto ready = m_AsyncResults.find(key); ready != m_AsyncResults.end())
				{
					result = std::move(ready->second);
					m_AsyncResults.erase(ready);
					m_AsyncPending.erase(key);
					m_AsyncReady.erase(std::remove(m_AsyncReady.begin(), m_AsyncReady.end(), path),
						m_AsyncReady.end());
					haveResult = true;
				}
			}
			if (!haveResult)
			{
				result = DecodeTextureNow(normalized);
				result.Srgb = srgb;
			}
			entry.Texture = result.Ok ? Upload(path, result, entry) : nullptr;
			if (!entry.Texture)
			{
				entry = Entry {};
				entry.Texture = CreateWhite();
			}
		}
		const Rhi::Handle<Rhi::Texture> texture = entry.Texture;
		entry.Valid = texture != nullptr;
		m_Entries.emplace(key, std::move(entry));
		return texture;
	}


	Rhi::Handle<Rhi::Texture> TextureLibrary::GetOrRequestAsync(PathId path, bool srgb, bool* outPending)
	{
		if (outPending) *outPending = false;
		if (!Renderer::GetDevice())
			return nullptr;

		if (m_Device != Renderer::GetDevice().get())
		{
			m_Entries.clear();
			m_ThumbEntries.clear();
			m_ThumbFailed.clear();
			m_Samplers.clear();
			m_Device = Renderer::GetDevice().get();
		}

		std::string normalized = path.IsValid() ? StringPool::Get().PathOf(path) : std::string();
		if (normalized.rfind("assets/", 0) == 0 || normalized.rfind("assets\\", 0) == 0)
			normalized = normalized.substr(7);
		if (normalized.empty())
			return Get(PathId(), srgb);

		const std::uint64_t key = MakeKey(path, srgb);
		if (const auto cached = m_Entries.find(key); cached != m_Entries.end())
			return cached->second.Texture;

		RequestAsync(path, srgb);
		bool hasReadyResult = false;
		AsyncResult readyResult;
		{
			std::lock_guard<std::mutex> lock(m_AsyncMutex);
			if (const auto ready = m_AsyncResults.find(key); ready != m_AsyncResults.end())
			{
				readyResult = std::move(ready->second);
				m_AsyncResults.erase(ready);
				m_AsyncPending.erase(key);
				m_AsyncReady.erase(std::remove(m_AsyncReady.begin(), m_AsyncReady.end(), path),
					m_AsyncReady.end());
				hasReadyResult = true;
			}
		}
		if (hasReadyResult)
		{
			Entry entry;
			entry.Texture = readyResult.Ok ? Upload(path, readyResult, entry) : nullptr;
			if (!entry.Texture)
			{
				entry = Entry {};
				entry.Texture = CreateWhite();
				entry.Valid = false;
			}
			else
			{
				entry.Valid = true;
			}
			const Rhi::Handle<Rhi::Texture> texture = entry.Texture;
			m_Entries.emplace(key, std::move(entry));
			return texture;
		}

		if (outPending) *outPending = true;
		return Get(PathId(), srgb);
	}

	Rhi::Handle<Rhi::Texture> TextureLibrary::GetOrRequestAsync(const std::string& logicalPath, bool srgb,
		bool* outPending)
	{
		return GetOrRequestAsync(
			logicalPath.empty() ? PathId() : StringPool::Get().InternPath(logicalPath), srgb, outPending);
	}

	void TextureLibrary::RequestAsync(PathId path, bool srgb)
	{
		if (!path.IsValid())
			return;
		const std::uint64_t key = MakeKey(path, srgb);
		uint64_t request;
		{
			std::lock_guard<std::mutex> lock(m_AsyncMutex);
			if (m_AsyncPending.count(key) || m_AsyncResults.count(key))
				return;
			request = ++m_NextRequest;
			m_AsyncPending.emplace(key, request);
		}

		const std::string logical(StringPool::Get().PathOf(path));
		const bool runAsync = JobSystem::IsRunning() && JobSystem::ParallelAllowed();
		if (!runAsync)
		{
			AsyncResult result = DecodeTextureNow(logical);
			result.Srgb = srgb;
			Publish(path, srgb, request, std::move(result));
			return;
		}

		struct DecodeJob
		{
			TextureLibrary* Self = nullptr;
			uint64_t Request = 0;
			PathId Path;
			bool Srgb = false;
			std::string LogicalPath;
		};
		JobDecl job;
		job.Emplace(DecodeJob { this, request, path, srgb, logical });
		job.Priority = JobPriority::Low;
		job.Counter = &m_InFlight;
		job.Entry = [](void* data)
		{
			auto* payload = static_cast<DecodeJob*>(data);
			AsyncResult result = DecodeTextureNow(payload->LogicalPath);
			result.Srgb = payload->Srgb;
			payload->Self->Publish(payload->Path, payload->Srgb, payload->Request, std::move(result));
		};
		JobSystem::Kick(std::move(job));
	}

	void TextureLibrary::RequestAsync(const std::string& logicalPath, bool srgb)
	{
		if (logicalPath.empty())
			return;
		RequestAsync(StringPool::Get().InternPath(logicalPath), srgb);
	}

	void TextureLibrary::Publish(PathId path, bool srgb, uint64_t request, AsyncResult result)
	{
		std::lock_guard<std::mutex> lock(m_AsyncMutex);
		const std::uint64_t key = MakeKey(path, srgb);
		const auto pending = m_AsyncPending.find(key);
		if (pending == m_AsyncPending.end() || pending->second != request)
			return;
		m_AsyncResults[key] = std::move(result);
		m_AsyncReady.push_back(path);
	}

	void TextureLibrary::RequestThumbnailAsync(const std::string& logicalPath, uint32_t maxEdge)
	{
		const std::string normalized = NormalizeTextureLookupPath(logicalPath);
		if (normalized.empty())
			return;
		const PathId path = StringPool::Get().InternPath(normalized);
		if (!path.IsValid())
			return;
		const uint32_t cappedEdge = std::clamp(maxEdge, 16u, 512u);
		const std::uint64_t thumbKey = MakeThumbnailKey(path, cappedEdge);
		uint64_t request;
		{
			std::lock_guard<std::mutex> lock(m_AsyncMutex);
			if (m_ThumbAsyncPending.count(thumbKey) || m_ThumbAsyncResults.count(thumbKey))
				return;
			request = ++m_NextRequest;
			m_ThumbAsyncPending.emplace(thumbKey, request);
		}

		const bool runAsync = JobSystem::IsRunning() && JobSystem::ParallelAllowed();
		if (!runAsync)
		{
			AsyncResult result = DecodeTextureNow(normalized, cappedEdge);
			result.Srgb = true;
			PublishThumbnail(path, cappedEdge, request, std::move(result));
			return;
		}

		struct ThumbDecodeJob
		{
			TextureLibrary* Self = nullptr;
			uint64_t Request = 0;
			PathId Path;
			uint32_t MaxEdge = 128;
			std::string LogicalPath;
		};
		JobDecl job;
		job.Emplace(ThumbDecodeJob { this, request, path, cappedEdge, normalized });
		job.Priority = JobPriority::Low;
		job.Counter = &m_InFlight;
		job.Entry = [](void* data)
		{
			auto* payload = static_cast<ThumbDecodeJob*>(data);
			AsyncResult result = DecodeTextureNow(payload->LogicalPath, payload->MaxEdge);
			result.Srgb = true;
			payload->Self->PublishThumbnail(payload->Path, payload->MaxEdge, payload->Request, std::move(result));
		};
		JobSystem::Kick(std::move(job));
	}

	void TextureLibrary::PublishThumbnail(PathId path, uint32_t maxEdge, uint64_t request, AsyncResult result)
	{
		std::lock_guard<std::mutex> lock(m_AsyncMutex);
		const std::uint64_t thumbKey = MakeThumbnailKey(path, maxEdge);
		const auto pending = m_ThumbAsyncPending.find(thumbKey);
		if (pending == m_ThumbAsyncPending.end() || pending->second != request)
			return;
		m_ThumbAsyncResults[thumbKey] = std::move(result);
		m_ThumbAsyncReady.push_back(thumbKey);
	}

	Rhi::Handle<Rhi::Texture> TextureLibrary::TryGetOrRequestThumbnailAsync(
		const std::string& logicalPath, uint32_t maxEdge, bool* outFailed)
	{
		if (outFailed) *outFailed = false;
		if (!Renderer::GetDevice())
			return nullptr;

		if (m_Device != Renderer::GetDevice().get())
		{
			m_Entries.clear();
			m_ThumbEntries.clear();
			m_ThumbFailed.clear();
			m_Samplers.clear();
			m_Device = Renderer::GetDevice().get();
		}

		const std::string normalized = NormalizeTextureLookupPath(logicalPath);
		if (normalized.empty())
		{
			if (outFailed) *outFailed = true;
			return nullptr;
		}
		const PathId path = StringPool::Get().InternPath(normalized);
		if (!path.IsValid())
		{
			if (outFailed) *outFailed = true;
			return nullptr;
		}

		const PathId rawPath = StringPool::Get().InternPath(logicalPath);
		for (const PathId candidate : { path, rawPath })
		{
			if (!candidate.IsValid()) continue;
			for (const bool srgb : { true, false })
			{
				if (const auto full = m_Entries.find(MakeKey(candidate, srgb));
					full != m_Entries.end() && full->second.Valid && full->second.Texture)
				{
					return full->second.Texture;
				}
			}
		}

		const uint32_t cappedEdge = std::clamp(maxEdge, 16u, 512u);
		const std::uint64_t thumbKey = MakeThumbnailKey(path, cappedEdge);
		if (const auto cached = m_ThumbEntries.find(thumbKey); cached != m_ThumbEntries.end())
			return cached->second;
		if (m_ThumbFailed.count(thumbKey) != 0)
		{
			if (outFailed) *outFailed = true;
			return nullptr;
		}

		RequestThumbnailAsync(normalized, cappedEdge);
		return nullptr;
	}

	std::size_t TextureLibrary::PumpCompletions()
	{
		return PumpCompletions(0);
	}

	std::size_t TextureLibrary::PumpCompletions(std::size_t maxUploads)
	{
		std::vector<PathId> ready;
		std::vector<std::uint64_t> readyThumbs;
		{
			std::lock_guard<std::mutex> lock(m_AsyncMutex);
			if (!Renderer::GetDevice())
				return 0;
			ready.swap(m_AsyncReady);
			readyThumbs.swap(m_ThumbAsyncReady);
		}

		std::size_t committed = 0;
		size_t readyIndex = 0;
		for (; readyIndex < ready.size(); ++readyIndex)
		{
			if (maxUploads > 0 && committed >= maxUploads)
				break;
			const PathId path = ready[readyIndex];
			for (const bool srgb : { true, false })
			{
				const std::uint64_t key = MakeKey(path, srgb);
				AsyncResult result;
				{
					std::lock_guard<std::mutex> lock(m_AsyncMutex);
					const auto found = m_AsyncResults.find(key);
					if (found == m_AsyncResults.end())
						continue;
					result = std::move(found->second);
					m_AsyncResults.erase(found);
					m_AsyncPending.erase(key);
				}
				if (m_Entries.count(key))
					continue;
				Entry entry;
				if (result.Ok)
					entry.Texture = Upload(path, result, entry);
				if (!entry.Texture)
				{
					entry = Entry {};
					entry.Texture = CreateWhite();
					entry.Valid = false;
				}
				else
				{
					entry.Valid = true;
				}
				m_Entries.emplace(key, std::move(entry));
				++committed;
			}
		}

		size_t thumbIndex = 0;
		for (; thumbIndex < readyThumbs.size(); ++thumbIndex)
		{
			if (maxUploads > 0 && committed >= maxUploads)
				break;
			const std::uint64_t thumbKey = readyThumbs[thumbIndex];
			AsyncResult result;
			{
				std::lock_guard<std::mutex> lock(m_AsyncMutex);
				const auto found = m_ThumbAsyncResults.find(thumbKey);
				if (found == m_ThumbAsyncResults.end())
					continue;
				result = std::move(found->second);
				m_ThumbAsyncResults.erase(found);
				m_ThumbAsyncPending.erase(thumbKey);
			}
			if (m_ThumbEntries.count(thumbKey))
				continue;
			const PathId path = ThumbnailPathFromKey(thumbKey);
			const uint32_t maxEdge = static_cast<uint32_t>(thumbKey & 0xFFFFu);
			Entry entry;
			Rhi::Handle<Rhi::Texture> tex = result.Ok ? Upload(path, result, entry, maxEdge) : nullptr;
			if (tex)
			{
				m_ThumbEntries.emplace(thumbKey, std::move(tex));
				++committed;
			}
			else
			{
				m_ThumbFailed.insert(thumbKey);
			}
		}

		if (readyIndex < ready.size() || thumbIndex < readyThumbs.size())
		{
			std::lock_guard<std::mutex> lock(m_AsyncMutex);
			if (readyIndex < ready.size())
				m_AsyncReady.insert(m_AsyncReady.end(),
					ready.begin() + static_cast<std::ptrdiff_t>(readyIndex), ready.end());
			if (thumbIndex < readyThumbs.size())
				m_ThumbAsyncReady.insert(m_ThumbAsyncReady.end(),
					readyThumbs.begin() + static_cast<std::ptrdiff_t>(thumbIndex), readyThumbs.end());
		}

		return committed;
	}

	std::size_t TextureLibrary::PendingCount() const
	{
		std::lock_guard<std::mutex> lock(m_AsyncMutex);
		return m_AsyncPending.size();
	}

	std::size_t TextureLibrary::PendingThumbnailCount() const
	{
		std::lock_guard<std::mutex> lock(m_AsyncMutex);
		return m_ThumbAsyncPending.size();
	}

	std::string TextureLibrary::DescribeLoads() const
	{
		std::lock_guard<std::mutex> lock(m_AsyncMutex);
		std::size_t ready = 0;
		std::size_t failed = 0;
		for (const auto& [key, result] : m_AsyncResults)
			if (result.Ok) ++ready; else ++failed;
		return "loaded=" + std::to_string(ready)
			+ " pending=" + std::to_string(m_AsyncPending.size())
			+ " failed=" + std::to_string(failed);
	}


	Rhi::Handle<Rhi::Texture> TextureLibrary::Get(const std::string& logicalPath, bool srgb)
	{
		return Get(logicalPath.empty() ? PathId() : StringPool::Get().InternPath(logicalPath), srgb);
	}

	void TextureLibrary::Invalidate(const std::string& logicalPath)
	{
		if (logicalPath.empty())
			return;
		Invalidate(StringPool::Get().InternPath(logicalPath));
	}

	bool TextureLibrary::IsBc5Artifact(const std::string& logicalPath, bool srgb) const
	{
		return IsBc5Artifact(
			logicalPath.empty() ? PathId() : StringPool::Get().InternPath(logicalPath), srgb);
	}

	Rhi::Handle<Rhi::Sampler> TextureLibrary::GetSampler(const std::string& logicalPath, bool srgb)
	{
		return GetSampler(
			logicalPath.empty() ? PathId() : StringPool::Get().InternPath(logicalPath), srgb);
	}
}
