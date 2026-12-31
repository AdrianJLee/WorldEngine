#include "wldpch.h"

#include "World/Asset/ScenePrefetch.h"

#include "World/Asset/AsyncLoader.h"
#include "World/Asset/WModelIO.h"
#include "World/Renderer/MaterialLibrary.h"
#include "World/Renderer/Mesh.h"
#include "World/Renderer/Texture/TextureLibrary.h"

#include <algorithm>
#include <filesystem>
#include <unordered_set>
#include "World/Core/WorldContext.h"
#include "World/Scene/Components.h"
#include "World/Scene/MaterialSlotOverrides.h"
#include "World/Scene/Scene.h"

namespace World
{
	namespace
	{
		bool HasResolvablePath(const AssetRef& asset) { return asset.HasPath(); }
	}

	ScenePrefetchResult PrefetchSceneAssets(WorldContext& context, const Scene& scene)
	{
		ScenePrefetchResult result;
		if (!context.Resources().Has<AsyncLoader>())
			context.Resources().Emplace<AsyncLoader>();
		AsyncLoader& loader = context.Resources().Get<AsyncLoader>();

		std::unordered_set<PathId> seenMeshes;
		const auto request = [&](const AssetRef& asset)
		{
			if (!HasResolvablePath(asset))
				return;
			if (seenMeshes.insert(asset.Path).second)
				result.MeshPaths.push_back(asset.Path);
			bool startedNew = false;
			loader.RequestMesh(asset.Path, &startedNew);
			if (startedNew)
				++result.Requested;
			else
				++result.AlreadyKnown;
		};

		const auto requestMeshLods = [&](const entt::entity entity, const AssetRef& baseMesh, const entt::registry& reg)
		{
			const auto* lod = reg.try_get<MeshLODComponent>(entity);
			if (!lod)
				return;
			if (lod->CustomMeshOverride.HasPath())
				request(lod->CustomMeshOverride);
			if (!baseMesh.HasPath() || lod->MaxLODLevel == 0)
				return;
			const std::string& basePath = StringPool::Get().PathOf(baseMesh.Path);
			if (basePath.empty())
				return;
			std::filesystem::path p(basePath);
			std::string ext = p.extension().string();
			for (char& c : ext)
				if (c >= 'A' && c <= 'Z') c += ('a' - 'A');
			if (ext != ".wmodel")
				return;
			const std::filesystem::path parentDir = p.parent_path();
			std::string stem = p.stem().string();
			const size_t lodPos = stem.rfind("_LOD");
			if (lodPos != std::string::npos && lodPos + 4 < stem.size())
			{
				bool allDigits = true;
				for (size_t i = lodPos + 4; i < stem.size(); ++i)
				{
					if (stem[i] < '0' || stem[i] > '9') { allDigits = false; break; }
				}
				if (allDigits)
					stem = stem.substr(0, lodPos);
			}
			const uint8_t maxLevel = std::clamp<uint8_t>(lod->MaxLODLevel, 1u, 7u);
			for (uint8_t level = 1u; level <= maxLevel; ++level)
			{
				const std::string lodFile = stem + "_LOD" + std::to_string(level) + ".wmodel";
				const std::filesystem::path lodPath = parentDir.empty() ? std::filesystem::path(lodFile) : (parentDir / lodFile);
				const std::string lodStr = lodPath.generic_string();
				if (Asset::WModelIO::Exists(lodStr))
					request(AssetRef::FromPath(lodStr));
			}
		};

		std::unordered_set<PathId> checkedShadowProxies;
		const auto requestDenseShadowLod = [&](const entt::entity entity, const AssetRef& baseMesh, uint8_t castShadow, const entt::registry& reg)
		{
			if (castShadow == 0 || !baseMesh.HasPath() || reg.any_of<MeshLODComponent>(entity))
				return;
			if (!checkedShadowProxies.insert(baseMesh.Path).second)
				return;
			const std::string& basePath = StringPool::Get().PathOf(baseMesh.Path);
			if (basePath.empty())
				return;
			uint32_t vCount = 0, iCount = 0;
			if (!Asset::WModelIO::ReadCounts(basePath, vCount, iCount) || iCount < 45000u)
				return;
			std::filesystem::path p(basePath);
			std::string ext = p.extension().string();
			for (char& c : ext)
				if (c >= 'A' && c <= 'Z') c += ('a' - 'A');
			if (ext != ".wmodel")
				return;
			const std::filesystem::path parentDir = p.parent_path();
			const std::string stem = p.stem().string();
			for (uint8_t lvl : { uint8_t(3), uint8_t(4) })
			{
				const std::string lodFile = stem + "_LOD" + std::to_string(lvl) + ".wmodel";
				const std::filesystem::path lodPath = parentDir.empty() ? std::filesystem::path(lodFile) : (parentDir / lodFile);
				const std::string lodStr = lodPath.generic_string();
				if (Asset::WModelIO::Exists(lodStr))
					request(AssetRef::FromPath(lodStr));
			}
		};

		std::unordered_set<PathId> seenMaterials;
		std::unordered_set<std::string> requestedTextures;
		const auto requestTex = [&](const std::string& texPath, bool srgb)
		{
			if (texPath.empty() || !requestedTextures.insert(texPath + (srgb ? ":1" : ":0")).second)
				return;
			TextureLibrary::Get().RequestAsync(texPath, srgb);
		};
		const auto requestProperties = [&](const MaterialDesc& desc)
		{
			requestTex(desc.AlbedoTexture, true);
			requestTex(desc.NormalTexture, false);
			requestTex(desc.MetallicRoughnessTexture, false);
			requestTex(desc.OcclusionTexture, false);
			requestTex(desc.EmissiveTexture, true);
			requestTex(desc.HeightTexture, false);
			requestTex(desc.WrinkleNormalTexture, false);
		};
		const auto prefetchMaterialTextures = [&](const AssetRef& matAsset)
		{
			if (!matAsset.HasPath() || !seenMaterials.insert(matAsset.Path).second)
				return;
			result.MaterialPaths.push_back(matAsset.Path);
			const Ref<Material> mat = MaterialLibrary::Get().Load(matAsset.Path);
			if (!mat)
				return;
			requestProperties(mat->GetDesc());
			for (const MaterialParamDecl& decl : mat->Params())
			{
				if (IsTextureParamType(decl.Type))
					requestTex(mat->ResolvedParamValue(decl.Name), true);
			}
		};

		std::unordered_set<PathId> checkedSlots;
		const auto prefetchRenderer = [&](const AssetRef& mesh, const AssetRef& material)
		{
			if (material.HasPath()) prefetchMaterialTextures(material);
			if (!mesh.HasPath() || !checkedSlots.insert(mesh.Path).second) return;
			const auto cached = Mesh::FindCachedWModel(mesh.Path);
			Asset::WModelData metadata;
			const auto model = StringPool::Get().PathOf(mesh.Path);
			if (!cached && !Asset::WModelIO::ReadMetadata(model, metadata, nullptr)) return;
			const auto& slots = cached ? cached->GetMaterialSlots() : metadata.MaterialSlots;
			for (const auto& slot : slots)
			{
				if (slot.empty()) continue;
				if (!cached && model.rfind("engine/", 0) == 0 && slot.rfind("engine/", 0) != 0 &&
					context.Vfs().Exists("engine/" + slot))
					prefetchMaterialTextures(AssetRef::FromPath("engine/" + slot));
				else prefetchMaterialTextures(AssetRef::FromPath(slot));
			}
		};

		const entt::registry& registry = scene.GetRegistry();
		for (const entt::entity entity : registry.view<MeshRendererComponent>())
		{
			const auto& mr = registry.get<MeshRendererComponent>(entity);
			request(mr.Mesh);
			requestMeshLods(entity, mr.Mesh, registry);
			requestDenseShadowLod(entity, mr.Mesh, 1, registry);
			prefetchRenderer(mr.Mesh, mr.Material);
			if (const auto* mc = registry.try_get<MeshletComponent>(entity); mc && mc->Enabled != 0 && mr.Mesh.HasPath())
			{
				SceneMeshletPrefetchTarget tgt;
				tgt.MeshPath = mr.Mesh.Path;
				tgt.MeshIndex = mr.MeshIndex > 0 ? static_cast<uint32_t>(mr.MeshIndex) : 0u;
				tgt.MaxV = std::clamp<uint32_t>(mc->MaxVertices, 8u, 64u);
				tgt.MaxT = std::clamp<uint32_t>(mc->MaxTriangles, 4u, 126u);
				result.Meshlets.push_back(tgt);
			}
		}
		for (const entt::entity entity : registry.view<SkinnedMeshRendererComponent>())
		{
			const auto& smr = registry.get<SkinnedMeshRendererComponent>(entity);
			request(smr.Mesh);
			requestMeshLods(entity, smr.Mesh, registry);
			requestDenseShadowLod(entity, smr.Mesh, smr.CastShadow, registry);
			prefetchRenderer(smr.Mesh, smr.Material);
		}
		for (const auto entity : registry.view<MaterialSlotOverridesComponent>())
		{
			const auto& handle = registry.get<MaterialSlotOverridesComponent>(entity).Records;
			for (const auto& slot : GetMaterialSlots(handle.Owner))
			{
				if (!slot.MaterialPath.empty()) prefetchMaterialTextures(AssetRef::FromPath(slot.MaterialPath));
				requestProperties(slot.Patch.Values);
				for (const auto& param : slot.Patch.Params)
				{
					const auto type = slot.ParamTypes.find(param.Name);
					if (type != slot.ParamTypes.end() && IsTextureParamType(type->second)) requestTex(param.Value, true);
				}
			}
		}
		for (const entt::entity entity : registry.view<ClothComponent>())
		{
			const auto& cloth = registry.get<ClothComponent>(entity);
			if (cloth.Enabled && scene.IsEntityInActiveDataLayers(entity))
				prefetchMaterialTextures(cloth.Material);
		}
		for (const entt::entity entity : registry.view<MeshCollider3DComponent>())
			request(registry.get<MeshCollider3DComponent>(entity).Mesh);
		for (const entt::entity entity : registry.view<DecalComponent>())
		{
			const AssetRef& decal = registry.get<DecalComponent>(entity).DecalMaterial;
			if (!decal.HasPath()) continue;
			const std::string& p = StringPool::Get().PathOf(decal.Path);
			if (p.size() >= 5 && p.compare(p.size() - 5, 5, ".wmat") == 0)
				prefetchMaterialTextures(decal);
			else
				TextureLibrary::Get().RequestAsync(decal.Path, /*srgb*/ true);
		}
		for (const entt::entity entity : registry.view<SpriteComponent>())
		{
			const AssetRef& texture = registry.get<SpriteComponent>(entity).Texture;
			if (!texture.HasPath())
				continue;
			TextureLibrary::Get().RequestAsync(texture.Path, /*srgb*/ true);
			++result.Requested;
		}

		return result;
	}
}
