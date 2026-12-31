#pragma once

#include "World/Core/Export.h"
#include "World/RHI/Rhi.h"
#include "World/Core/StringPool.h"
#include "World/Core/Thread/Thread.h"
#include "World/Renderer/Texture/TextureData.h"
#include "World/Renderer/Texture/TextureArtifact.h"
#include "World/Renderer/Texture/TextureImportSettings.h"

#include <cstdint>
#include <string>
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace World
{
	//
	//
	//
	class WLD_API TextureLibrary
	{
	public:
		static TextureLibrary& Get();
		static void Shutdown();

		Rhi::Handle<Rhi::Texture> Get(PathId path, bool srgb);
		Rhi::Handle<Rhi::Texture> Get(const std::string& logicalPath, bool srgb);
		Rhi::Handle<Rhi::Texture> GetOrRequestAsync(PathId path, bool srgb, bool* outPending = nullptr);
		Rhi::Handle<Rhi::Texture> GetOrRequestAsync(const std::string& logicalPath, bool srgb,
			bool* outPending = nullptr);
		void Clear();

		void Invalidate(PathId path);
		void Invalidate(const std::string& logicalPath);

		// Render-thread versioning. The fast check is global; only a path
		// actually sampled by the draw can force a descriptor rewrite.
		uint64_t InvalidationVersion() const { return m_InvalidationVersion; }
		bool InvalidatedSince(const std::string& logicalPath, uint64_t version) const;

		//
		//
		void RequestAsync(PathId path, bool srgb);
		void RequestAsync(const std::string& logicalPath, bool srgb);
		void RequestThumbnailAsync(const std::string& logicalPath, uint32_t maxEdge = 128);
		Rhi::Handle<Rhi::Texture> TryGetOrRequestThumbnailAsync(const std::string& logicalPath,
			uint32_t maxEdge = 128, bool* outFailed = nullptr);
		std::size_t PumpCompletions();
		std::size_t PumpCompletions(std::size_t maxUploads);
		std::size_t PendingCount() const;
		std::size_t PendingThumbnailCount() const;
		std::string DescribeLoads() const;

		struct AsyncResult
		{
			bool Srgb = false;
			bool UseSource = false;
			uint32_t MaxEdge = 0;
			TextureAsset Asset;
			TextureData Source;
			bool Ok = false;
			std::string Error;
		};

		bool IsBc5Artifact(PathId path, bool srgb) const;
		bool IsBc5Artifact(const std::string& logicalPath, bool srgb) const;

		Rhi::Handle<Rhi::Sampler> GetSampler(PathId path, bool srgb);
		Rhi::Handle<Rhi::Sampler> GetSampler(const std::string& logicalPath, bool srgb);

	private:
		TextureLibrary() = default;

		struct Entry
		{
			Rhi::Handle<Rhi::Texture> Texture;
			bool Valid = true;
			bool FromArtifact = false;
			TextureBlockFormat Format = TextureBlockFormat::Rgba8;
			TextureWrap Wrap = TextureWrap::Repeat;
			TextureFilter Filter = TextureFilter::Trilinear;
			uint32_t RequestedAnisotropy = 1;
			Rhi::SamplerDesc Sampler;
		};

		Rhi::Handle<Rhi::Texture> CreateWhite();
		Rhi::Handle<Rhi::Texture> Load(const std::string& logicalPath, bool srgb, Entry& out);
		static std::uint64_t MakeKey(PathId path, bool srgb)
		{
			return (static_cast<std::uint64_t>(path.Value) << 1) | (srgb ? 1ull : 0ull);
		}

		uint64_t m_InvalidationVersion = 1;
		uint64_t m_ClearVersion = 1;
		std::unordered_map<uint32_t, uint64_t> m_PathVersions;
		std::unordered_map<std::uint64_t, Entry> m_Entries;
		std::unordered_map<std::uint64_t, Rhi::Handle<Rhi::Texture>> m_ThumbEntries;
		std::unordered_set<std::uint64_t> m_ThumbFailed;
		std::unordered_map<std::string, Rhi::Handle<Rhi::Sampler>> m_Samplers;

		void Publish(PathId path, bool srgb, uint64_t request, AsyncResult result);
		void PublishThumbnail(PathId path, uint32_t maxEdge, uint64_t request, AsyncResult result);
		Rhi::Handle<Rhi::Texture> Upload(PathId path, AsyncResult& result, Entry& out,
			uint32_t maxEdge = 0);

		mutable std::mutex m_AsyncMutex;
		std::unordered_map<std::uint64_t, AsyncResult> m_AsyncResults;
		std::vector<PathId> m_AsyncReady;
		uint64_t m_NextRequest = 0;
		std::unordered_map<std::uint64_t, uint64_t> m_AsyncPending;
		std::unordered_map<std::uint64_t, AsyncResult> m_ThumbAsyncResults;
		std::vector<std::uint64_t> m_ThumbAsyncReady;
		std::unordered_map<std::uint64_t, uint64_t> m_ThumbAsyncPending;
		JobCounter m_InFlight;
		void* m_Device = nullptr;
	};
}
