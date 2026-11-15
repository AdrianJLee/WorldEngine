#include "wldpch.h"

#include "World/Renderer/AssetRegistry.h"

#include "World/Renderer/MaterialLibrary.h"
#include "World/Asset/AssetCatalog.h"
#include "World/Asset/AsyncLoader.h"
#include "World/Core/WorldContext.h"
#include "World/Renderer/Texture/TextureLibrary.h"

namespace World
{
	AssetRegistry::Entry& AssetRegistry::Touch(PathId path, Kind kind)
	{
		Entry& entry = m_Entries[path];
		entry.Type = kind;
		entry.LastUse = m_Frame;
		return entry;
	}

	AssetCatalog* AssetRegistry::Catalog()
	{
		if (!m_Context)
			return nullptr;
		return m_Context->Resources().TryGet<AssetCatalog>();
	}

	PathId AssetRegistry::RemapByIdentity(const AssetRef& asset, const char* kindLabel)
	{
		if (!asset.Identity.IsValid())
			return PathId();
		AssetCatalog* catalog = Catalog();
		if (!catalog)
			return PathId();
		const PathId found = catalog->FindPath(asset.Identity);
		if (found.IsValid())
		{
			WLD_CORE_WARN("[asset] {0} reference recovered by identity (rename/move): {1} -> {2}", kindLabel,
				FormatAssetId(asset.Identity), StringPool::Get().PathOf(found));
			return found;
		}
		return PathId();
	}

	Ref<Mesh> AssetRegistry::ResolveMesh(const AssetRef& asset, std::string* error)
	{
		PathId path = asset.Path;
		Ref<Mesh> mesh;
		if (path.IsValid())
		{
			Touch(path, Kind::Mesh);
			mesh = Mesh::LoadWModel(path, error);
		}
		if (!mesh)
		{
			if (const PathId remapped = RemapByIdentity(asset, "mesh"); remapped.IsValid() && remapped != path)
			{
				Touch(remapped, Kind::Mesh);
				mesh = Mesh::LoadWModel(remapped, error);
				path = remapped;
			}
		}
		if (!mesh && error && error->empty())
			*error = path.IsValid() ? "Mesh load failed '" + StringPool::Get().PathOf(path) + "'" : "path is empty";
		return mesh;
	}

	Rhi::Handle<Rhi::Texture> AssetRegistry::ResolveTexture(const AssetRef& asset, std::string* error)
	{
		PathId path = asset.Path;
		Rhi::Handle<Rhi::Texture> texture;
		if (path.IsValid())
		{
			Touch(path, Kind::Texture);
			texture = TextureLibrary::Get().Get(path, /*srgb*/ true);
		}
		if (!texture)
		{
			if (const PathId remapped = RemapByIdentity(asset, "texture"); remapped.IsValid() && remapped != path)
			{
				Touch(remapped, Kind::Texture);
				texture = TextureLibrary::Get().Get(remapped, /*srgb*/ true);
				path = remapped;
			}
		}
		if (!texture && error && error->empty())
			*error = path.IsValid() ? "Texture unavailable '" + StringPool::Get().PathOf(path) + "'" : "path is empty";
		return texture;
	}

	Ref<Material> AssetRegistry::ResolveMaterial(const AssetRef& asset, std::string* error)
	{
		PathId path = asset.Path;
		Ref<Material> material;
		if (path.IsValid())
		{
			Touch(path, Kind::Material);
			material = MaterialLibrary::Get().Load(path, error);
		}
		if (!material)
		{
			if (const PathId remapped = RemapByIdentity(asset, "material"); remapped.IsValid() && remapped != path)
			{
				Touch(remapped, Kind::Material);
				material = MaterialLibrary::Get().Load(remapped, error);
				path = remapped;
			}
		}
		if (!material && error && error->empty())
			*error = path.IsValid() ? "Material load failed '" + StringPool::Get().PathOf(path) + "'" : "path is empty";
		return material;
	}

	uint64_t AssetRegistry::BeginFrame()
	{
		return ++m_Frame;
	}

	std::size_t AssetRegistry::CollectGarbage()
	{
		if (m_Frame == 0)
			return 0;

		std::size_t freed = 0;
		std::vector<std::pair<PathId, Kind>> victims;
		for (const auto& [path, entry] : m_Entries)
		{
			if (m_Pinned.count(path))
				continue;
			const uint64_t idle = m_Frame - entry.LastUse;
			if (idle > kResidentIdleFrames || (kResidentIdleFrames == 0 && idle > 0))
				victims.emplace_back(path, entry.Type);
		}

		for (const auto& [path, kind] : victims)
		{
			if (Evict(path, kind))
				++freed;
			m_Entries.erase(path);
		}
		return freed;
	}

	bool AssetRegistry::Evict(PathId path, Kind kind)
	{
		switch (kind)
		{
			case Kind::Mesh:
				return Mesh::EvictWModel(path);
			case Kind::Texture:
				TextureLibrary::Get().Invalidate(path);
				return true;
			case Kind::Material:
				return false;
		}
		return false;
	}

	void AssetRegistry::Pin(PathId path)
	{
		if (path.IsValid())
			m_Pinned.insert(path);
	}

	void AssetRegistry::Unpin(PathId path)
	{
		m_Pinned.erase(path);
	}

	bool AssetRegistry::IsPinned(PathId path) const
	{
		return m_Pinned.count(path) != 0;
	}

	void AssetRegistry::Invalidate(PathId path)
	{
		Mesh::EvictWModel(path);
		TextureLibrary::Get().Invalidate(path);
		m_Entries.erase(path);
	}

	void AssetRegistry::Clear()
	{
		for (const auto& [path, entry] : m_Entries)
			Evict(path, entry.Type);
		m_Entries.clear();
		m_Pinned.clear();
	}

	std::vector<std::string> AssetRegistry::Describe() const
	{
		std::vector<std::string> lines;
		lines.reserve(m_Entries.size());
		for (const auto& [path, entry] : m_Entries)
		{
			const char* type = entry.Type == Kind::Mesh ? "mesh"
				: (entry.Type == Kind::Texture ? "texture" : "material");
			lines.push_back(std::string(type) + " " + std::string(StringPool::Get().PathOf(path))
				+ " idle=" + std::to_string(m_Frame - entry.LastUse)
				+ (m_Pinned.count(path) ? " pinned" : ""));
		}
		return lines;
	}

	bool AssetRegistry::PrefetchMesh(const AssetRef& asset)
	{
		if (!m_Context || !asset.HasPath())
			return false;
		if (!m_Context->Resources().Has<AsyncLoader>())
			m_Context->Resources().Emplace<AsyncLoader>();
		AsyncLoader& loader = m_Context->Resources().Get<AsyncLoader>();
		loader.RequestMesh(asset.Path);
		return true;
	}

	std::size_t AssetRegistry::PendingLoadCount() const
	{
		if (!m_Context)
			return 0;
		const AsyncLoader* loader = m_Context->Resources().TryGet<AsyncLoader>();
		return loader ? loader->PendingCount() : 0;
	}

	std::string AssetRegistry::DescribeLoads() const
	{
		if (!m_Context)
			return {};
		const AsyncLoader* loader = m_Context->Resources().TryGet<AsyncLoader>();
		return loader ? loader->Describe() : std::string();
	}
}
