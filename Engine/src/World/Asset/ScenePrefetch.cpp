#include "wldpch.h"

#include "World/Asset/ScenePrefetch.h"

#include "World/Asset/AsyncLoader.h"
#include "World/Renderer/Texture/TextureLibrary.h"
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

		const entt::registry& registry = scene.GetRegistry();
		for (const entt::entity entity : registry.view<MeshRendererComponent>())
			request(registry.get<MeshRendererComponent>(entity).Mesh);
		for (const entt::entity entity : registry.view<SkinnedMeshRendererComponent>())
			request(registry.get<SkinnedMeshRendererComponent>(entity).Mesh);
		for (const entt::entity entity : registry.view<MeshCollider3DComponent>())
			request(registry.get<MeshCollider3DComponent>(entity).Mesh);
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
