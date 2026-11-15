#include "wldpch.h"
#include "World/Gameplay/Prefab/Prefab.h"

#include "World/Core/Log.h"
#include "World/Scene/Components.h"
#include "World/Scene/Hierarchy.h"
#include "World/Scene/SceneSerializer.h"

#include <memory>
#include <algorithm>
#include <unordered_set>

namespace World::Gameplay
{
	namespace
	{
		entt::entity FindPrefabRoot(const Scene& scene)
		{
			const entt::registry& registry = scene.GetRegistry();
			for (const auto entity : registry.view<UUIDComponent>())
			{
				const auto* hierarchy = registry.try_get<HierarchyComponent>(entity);
				if (!hierarchy || hierarchy->Parent == entt::null || !registry.valid(hierarchy->Parent))
					return entity;
			}
			return entt::null;
		}
	}

	bool SaveFromScene(Scene& source, Entity root, const std::filesystem::path& path,
		std::string* error)
	{
		if (!root.IsValid() || root.GetScene() != &source)
		{
			if (error) *error = "prefab root is not valid in the given scene";
			return false;
		}

		const Ref<Scene> staging = CreateRef<Scene>(source.GetContext());
		const PrefabInstanceResult staged = Instantiate(source, root, *staging, entt::null);
		if (!staged.IsValid())
		{
			if (error) *error = "failed to stage prefab subtree";
			return false;
		}

		std::vector<entt::entity> sourceOrder;
		FlattenInstanceSubtree(source.GetRegistry(), static_cast<entt::entity>(root), sourceOrder);
		std::vector<entt::entity> stagingOrder;
		FlattenInstanceSubtree(staging->GetRegistry(), static_cast<entt::entity>(staged.Root), stagingOrder);
		const size_t uuidCount = std::min(sourceOrder.size(), stagingOrder.size());
		for (size_t i = 0; i < uuidCount; ++i)
		{
			if (const auto* srcUuid = source.GetRegistry().try_get<UUIDComponent>(sourceOrder[i]))
				staging->GetRegistry().emplace_or_replace<UUIDComponent>(stagingOrder[i], srcUuid->ID);
		}

		staging->GetWorldSettings() = Scene::WorldSettings {};

		SceneSerializer serializer(staging);
		if (!serializer.Serialize(path.string()))
		{
			if (error) *error = serializer.GetLastError().empty()
				? ("failed to write prefab: " + path.string()) : serializer.GetLastError();
			return false;
		}
		if (error) error->clear();
		WLD_CORE_INFO("Prefab saved: {0} ({1} entities)", path.generic_string(), staged.EntityCount);
		return true;
	}

	PrefabInstanceResult InstantiateFromFile(const std::filesystem::path& path,
		Scene& destination, entt::entity parent)
	{
		PrefabInstanceResult result;
		const Ref<Scene> staging = CreateRef<Scene>(destination.GetContext());
		SceneSerializer serializer(staging);
		if (!serializer.Deserialize(path.string()))
		{
			WLD_CORE_ERROR("Prefab::InstantiateFromFile: {0} ({1})", path.generic_string(),
				serializer.GetLastError());
			return result;
		}

		const entt::entity prefabRoot = FindPrefabRoot(*staging);
		if (prefabRoot == entt::null)
		{
			WLD_CORE_ERROR("Prefab::InstantiateFromFile: no root entity in {0}", path.generic_string());
			return result;
		}

		result = Instantiate(*staging, Entity(staging.get(), prefabRoot), destination, parent);
		if (result.IsValid())
			WLD_CORE_INFO("Prefab instantiated: {0} ({1} entities)", path.generic_string(), result.EntityCount);
		return result;
	}

	PrefabInstanceResult InstantiateFromFileWithIds(const std::filesystem::path& path,
		Scene& destination, entt::entity parent, const std::vector<uint64_t>& entityUuids)
	{
		PrefabInstanceResult result = InstantiateFromFile(path, destination, parent);
		if (!result.IsValid())
			return result;
		if (entityUuids.empty())
			return result;

		std::vector<entt::entity> subtree;
		FlattenInstanceSubtree(destination.GetRegistry(), static_cast<entt::entity>(result.Root), subtree);
		const size_t count = std::min(subtree.size(), entityUuids.size());
		for (size_t i = 0; i < count; ++i)
			destination.GetRegistry().emplace_or_replace<UUIDComponent>(subtree[i], UUID(entityUuids[i]));
		if (subtree.size() != entityUuids.size())
			WLD_CORE_WARN("Prefab::InstantiateFromFileWithIds: '{0}' has {1} entities but {2} recorded id(s); "
				"the extra entities keep freshly generated ids",
				path.generic_string(), subtree.size(), entityUuids.size());
		return result;
	}

	void CollectTemplateLocalIds(const entt::registry& registry, entt::entity root,
		std::vector<PrefabLocalId>& outIds)
	{
		outIds.clear();
		std::vector<entt::entity> subtree;
		FlattenInstanceSubtree(registry, root, subtree);
		outIds.reserve(subtree.size());
		for (const entt::entity handle : subtree)
		{
			if (const auto* uuid = registry.try_get<UUIDComponent>(handle))
				outIds.push_back(static_cast<uint64_t>(uuid->ID));
			else
				outIds.push_back(0);
		}
	}

	PrefabInstanceResult InstantiateFromFileWithMapping(const std::filesystem::path& path,
		Scene& destination, entt::entity parent,
		std::unordered_map<PrefabLocalId, uint64_t>& inOutMapping,
		const std::vector<PrefabLocalId>& tombstones)
	{
		PrefabInstanceResult result;
		const Ref<Scene> staging = CreateRef<Scene>(destination.GetContext());
		SceneSerializer serializer(staging);
		if (!serializer.Deserialize(path.string()))
		{
			WLD_CORE_ERROR("Prefab::InstantiateFromFileWithMapping: {0} ({1})",
				path.generic_string(), serializer.GetLastError());
			return result;
		}

		const entt::entity prefabRoot = FindPrefabRoot(*staging);
		if (prefabRoot == entt::null)
		{
			WLD_CORE_ERROR("Prefab::InstantiateFromFileWithMapping: no root entity in {0}", path.generic_string());
			return result;
		}

		const auto* rootUuidComp = staging->GetRegistry().try_get<UUIDComponent>(prefabRoot);
		const uint64_t rootLocalId = rootUuidComp ? static_cast<uint64_t>(rootUuidComp->ID) : 0;
		if (std::find(tombstones.begin(), tombstones.end(), rootLocalId) != tombstones.end())
		{
			WLD_CORE_WARN("Prefab::InstantiateFromFileWithMapping: instance root {0} is in tombstones", rootLocalId);
			return result;
		}

		result = Instantiate(*staging, Entity(staging.get(), prefabRoot), destination, parent);
		if (!result.IsValid())
			return result;

		std::vector<entt::entity> stagingSubtree;
		FlattenInstanceSubtree(staging->GetRegistry(), prefabRoot, stagingSubtree);

		std::vector<entt::entity> destinationSubtree;
		FlattenInstanceSubtree(destination.GetRegistry(), static_cast<entt::entity>(result.Root), destinationSubtree);

		const size_t count = std::min(stagingSubtree.size(), destinationSubtree.size());
		std::unordered_set<PrefabLocalId> tombstoneSet(tombstones.begin(), tombstones.end());

		std::vector<entt::entity> toRemove;
		for (size_t i = 0; i < count; ++i)
		{
			const entt::entity stageHandle = stagingSubtree[i];
			const entt::entity destHandle = destinationSubtree[i];
			const auto* uuidComp = staging->GetRegistry().try_get<UUIDComponent>(stageHandle);
			const PrefabLocalId localId = uuidComp ? static_cast<uint64_t>(uuidComp->ID) : 0;

			if (tombstoneSet.count(localId) > 0)
			{
				toRemove.push_back(destHandle);
				continue;
			}

						const auto it = inOutMapping.find(localId);
			if (it != inOutMapping.end())
			{
				destination.GetRegistry().emplace_or_replace<UUIDComponent>(destHandle, UUID(it->second));
			}
			else
			{
				const uint64_t newUuid = static_cast<uint64_t>(destination.GetRegistry().get<UUIDComponent>(destHandle).ID);
				inOutMapping[localId] = newUuid;
			}
		}

		for (const entt::entity doomed : toRemove)
		{
			World::Hierarchy::ClearParent(destination.GetRegistry(), doomed);
			destination.GetRegistry().destroy(doomed);
			if (result.EntityCount > 0)
				--result.EntityCount;
		}

		World::Hierarchy::UpdateWorldTransforms(destination.GetRegistry());
		return result;
	}
}


