#include "wldpch.h"

#include "World/Asset/ScenePrefetch.h"

#include "World/Asset/AsyncLoader.h"
#include "World/Renderer/MaterialLibrary.h"
#include "World/Renderer/Texture/TextureLibrary.h"

#include <unordered_set>
#include "World/Core/WorldContext.h"
#include "World/Scene/Components.h"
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

		const auto request = [&](const AssetRef& asset)
		{
			if (!HasResolvablePath(asset))
				return;
			bool startedNew = false;
			loader.RequestMesh(asset.Path, &startedNew);
			if (startedNew)
				++result.Requested;
			else
				++result.AlreadyKnown;
		};

		std::unordered_set<PathId> seenMaterials;
		std::unordered_set<std::string> requestedTextures;
		const auto prefetchMaterialTextures = [&](const AssetRef& matAsset)
		{
			if (!matAsset.HasPath() || !seenMaterials.insert(matAsset.Path).second)
				return;
			const Ref<Material> mat = MaterialLibrary::Get().Load(matAsset.Path);
			if (!mat)
				return;
			const MaterialDesc& desc = mat->GetDesc();
			const auto requestTex = [&](const std::string& texPath, bool srgb)
			{
				if (texPath.empty() || !requestedTextures.insert(texPath + (srgb ? ":1" : ":0")).second)
					return;
				TextureLibrary::Get().RequestAsync(texPath, srgb);
			};
			requestTex(desc.AlbedoTexture, true);
			requestTex(desc.NormalTexture, false);
			requestTex(desc.MetallicRoughnessTexture, false);
			requestTex(desc.OcclusionTexture, false);
			requestTex(desc.EmissiveTexture, true);
			requestTex(desc.HeightTexture, false);
			for (const MaterialParamDecl& decl : mat->Params())
			{
				if (IsTextureParamType(decl.Type))
					requestTex(mat->ResolvedParamValue(decl.Name), true);
			}
		};

		const entt::registry& registry = scene.GetRegistry();
		for (const entt::entity entity : registry.view<MeshRendererComponent>())
		{
			const auto& mr = registry.get<MeshRendererComponent>(entity);
			request(mr.Mesh);
			prefetchMaterialTextures(mr.Material);
		}
		for (const entt::entity entity : registry.view<SkinnedMeshRendererComponent>())
		{
			const auto& smr = registry.get<SkinnedMeshRendererComponent>(entity);
			request(smr.Mesh);
			prefetchMaterialTextures(smr.Material);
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
