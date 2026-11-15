#pragma once

#include "World/Core/Export.h"
#include "World/Core/AssetRef.h"
#include "World/Core/StringPool.h"
#include "World/Renderer/Mesh.h"
#include "World/RHI/Rhi.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace World
{
	class WorldContext;
	class AssetCatalog;

	// ---------------------------------------------------------------------------
	//
	//
	//
	//
	// ---------------------------------------------------------------------------
	class WLD_API AssetRegistry
	{
	public:
		static constexpr uint64_t kResidentIdleFrames = 600;

		Ref<Mesh> ResolveMesh(const AssetRef& asset, std::string* error = nullptr);
		Rhi::Handle<Rhi::Texture> ResolveTexture(const AssetRef& asset, std::string* error = nullptr);
		Ref<class Material> ResolveMaterial(const AssetRef& asset, std::string* error = nullptr);

		bool PrefetchMesh(const AssetRef& asset);
		std::size_t PendingLoadCount() const;
		std::string DescribeLoads() const;

		void BindContext(WorldContext* context) { m_Context = context; }

		uint64_t BeginFrame();

		std::size_t CollectGarbage();

		void Pin(PathId path);
		void Unpin(PathId path);
		bool IsPinned(PathId path) const;

		void Invalidate(PathId path);
		void Clear();

		std::size_t ResidentCount() const { return m_Entries.size(); }
		uint64_t Frame() const { return m_Frame; }
		std::vector<std::string> Describe() const;

	private:
		enum class Kind : uint8_t { Mesh, Texture, Material };

		struct Entry
		{
			Kind Type = Kind::Mesh;
			uint64_t LastUse = 0;
		};

		Entry& Touch(PathId path, Kind kind);
		bool Evict(PathId path, Kind kind);
		AssetCatalog* Catalog();
		PathId RemapByIdentity(const AssetRef& asset, const char* kindLabel);

		WorldContext* m_Context = nullptr;
		uint64_t m_Frame = 0;
		std::unordered_map<PathId, Entry> m_Entries;
		std::unordered_set<PathId> m_Pinned;
	};
}
