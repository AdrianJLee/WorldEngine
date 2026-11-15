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

		Rhi::Handle<Rhi::Texture> CreateTextureFromArtifact(const std::string& path, const TextureAsset& asset,
			ArtifactLoadInfo& out)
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

			Rhi::TextureDesc desc;
			desc.Type = Rhi::TextureType::Texture2D;
			desc.Format = format;
			desc.Extent = { header.Width, header.Height, 1 };
			desc.MipLevels = mipLevels;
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
			uploads.reserve(mipLevels);
			for (uint32_t mip = 0; mip < mipLevels; ++mip)
			{
				const uint8_t* data = asset.MipData(mip);
				const uint64_t size = asset.MipSize(mip);
				if (!data || size == 0)
				{
					WLD_CORE_WARN("[material] texture '{0}': artifact mip {1} is missing; "
						"falling back to the source image", path, mip);
					return nullptr;
				}
				uploads.push_back(Rhi::TextureMipUpload { mip, data, size });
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

	TextureLibrary::AsyncResult DecodeTextureNow(const std::string& normalizedPath)
	{
		TextureLibrary::AsyncResult result;
		const TextureAsset asset = LoadTextureAsset(normalizedPath, /*flipVertically*/ false);
		if (asset.FromArtifact)
		{
			result.UseSource = false;
			result.Asset = asset;
			result.Ok = true;
			return result;
		}

		result.UseSource = true;
		result.Source = asset.Source;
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
		m_Entries.clear();
		m_Samplers.clear();
		m_Device = nullptr;

		{
			std::lock_guard<std::mutex> lock(m_AsyncMutex);
			m_AsyncResults.clear();
			m_AsyncReady.clear();
			m_AsyncPending.clear();
		}
		m_InFlight.Cancel();
		if (JobSystem::IsRunning())
			JobSystem::Wait(&m_InFlight);
	}

	void TextureLibrary::Invalidate(PathId path)
	{
		if (!path.IsValid())
			return;

		std::vector<Rhi::Handle<Rhi::Texture>> oldHandles;
		for (const bool srgb : { true, false })
		{
			const auto cached = m_Entries.find(MakeKey(path, srgb));
			if (cached == m_Entries.end())
				continue;
			oldHandles.push_back(cached->second.Texture);
			m_Entries.erase(cached);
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

	Rhi::Handle<Rhi::Texture> TextureLibrary::Upload(PathId path, AsyncResult& result, Entry& out)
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
		Rhi::Handle<Rhi::Texture> texture = CreateTextureFromArtifact(normalized, result.Asset, info);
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
		fallback.Source = LoadTextureData(ResolveTextureSourcePath(normalized), /*flipVertically*/ false);
		fallback.Ok = fallback.Source.Valid;
		return Upload(path, fallback, out);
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


	void TextureLibrary::RequestAsync(PathId path, bool srgb)
	{
		if (!path.IsValid())
			return;
		const std::uint64_t key = MakeKey(path, srgb);
		{
			std::lock_guard<std::mutex> lock(m_AsyncMutex);
			if (m_AsyncPending.count(key) || m_AsyncResults.count(key))
				return;
			m_AsyncPending.insert(key);
		}

		const std::string logical(StringPool::Get().PathOf(path));
		const bool runAsync = JobSystem::IsRunning() && JobSystem::ParallelAllowed();
		if (!runAsync)
		{
			AsyncResult result = DecodeTextureNow(logical);
			result.Srgb = srgb;
			Publish(path, srgb, std::move(result));
			return;
		}

		struct DecodeJob
		{
			TextureLibrary* Self = nullptr;
			PathId Path;
			bool Srgb = false;
			std::string LogicalPath;
		};
		JobDecl job;
		job.Emplace(DecodeJob { this, path, srgb, logical });
		job.Priority = JobPriority::Low;
		job.Counter = &m_InFlight;
		job.Entry = [](void* data)
		{
			auto* payload = static_cast<DecodeJob*>(data);
			AsyncResult result = DecodeTextureNow(payload->LogicalPath);
			result.Srgb = payload->Srgb;
			payload->Self->Publish(payload->Path, payload->Srgb, std::move(result));
		};
		JobSystem::Kick(std::move(job));
	}

	void TextureLibrary::RequestAsync(const std::string& logicalPath, bool srgb)
	{
		if (logicalPath.empty())
			return;
		RequestAsync(StringPool::Get().InternPath(logicalPath), srgb);
	}

	void TextureLibrary::Publish(PathId path, bool srgb, AsyncResult result)
	{
		std::lock_guard<std::mutex> lock(m_AsyncMutex);
		const std::uint64_t key = MakeKey(path, srgb);
		if (!m_AsyncPending.count(key))
			return;
		m_AsyncResults[key] = std::move(result);
		m_AsyncReady.push_back(path);
	}

	std::size_t TextureLibrary::PumpCompletions()
	{
		std::vector<PathId> ready;
		{
			std::lock_guard<std::mutex> lock(m_AsyncMutex);
			if (!Renderer::GetDevice())
				return 0;
			ready.swap(m_AsyncReady);
		}

		std::size_t committed = 0;
		for (const PathId path : ready)
		{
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
				if (!result.Ok)
					continue;
				Entry entry;
				entry.Texture = Upload(path, result, entry);
				if (!entry.Texture)
					continue;
				entry.Valid = true;
				m_Entries.emplace(key, std::move(entry));
				++committed;
			}
		}
		return committed;
	}

	std::size_t TextureLibrary::PendingCount() const
	{
		std::lock_guard<std::mutex> lock(m_AsyncMutex);
		return m_AsyncPending.size();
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
