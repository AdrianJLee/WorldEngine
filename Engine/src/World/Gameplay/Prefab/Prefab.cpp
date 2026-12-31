#include "wldpch.h"
#include "World/Gameplay/Prefab/Prefab.h"

#include "World/Core/Log.h"
#include "World/Scene/Components.h"
#include "World/Scene/Hierarchy.h"
#include "World/Scene/MaterialSlotOverrides.h"

#include <algorithm>
#include <unordered_map>
#include <vector>

namespace World::Gameplay
{
	namespace
	{
		//
		//
		void CopySchemaComponents(const Scene& source, Scene& destination,
			entt::entity from, entt::entity to)
		{
			Entity sourceEntity(const_cast<Scene*>(&source), from);
			Entity destinationEntity(&destination, to);
			const auto& schemas = source.GetContext().Schemas();
			for (const Schema::TypeSchema* schema : schemas.List(Schema::TypeCategory::Component))
			{
				if (!schema || !schema->Storage || !schema->Storage->Copy)
					continue;
				if (schema->NotInPrefab || schema->Id.Name == "World::UUIDComponent"
					|| schema->Id.Name == "World::HierarchyComponent")
					continue;
				if (!sourceEntity.HasComponent(schema->Storage->ComponentId))
					continue;
				schema->Storage->Copy(static_cast<void*>(&destinationEntity),
					static_cast<void*>(&sourceEntity));
			}
		}

		void CollectSubtree(const entt::registry& registry, entt::entity root,
			std::vector<entt::entity>& out, std::unordered_map<entt::entity, entt::entity>& parents)
		{
			std::vector<entt::entity> stack { root };
			while (!stack.empty())
			{
				const entt::entity current = stack.back();
				stack.pop_back();
				if (!registry.valid(current) || parents.find(current) != parents.end())
					continue;

				const auto* hierarchy = registry.try_get<HierarchyComponent>(current);
				const entt::entity sourceParent =
					(hierarchy && hierarchy->Parent != entt::null && registry.valid(hierarchy->Parent))
						? hierarchy->Parent : entt::null;
				parents[current] = current == root ? entt::null : sourceParent;
				out.push_back(current);

				if (!hierarchy)
					continue;
				std::vector<entt::entity> children = Hierarchy::ChildrenOf(registry, current);
				std::reverse(children.begin(), children.end());
				for (const entt::entity child : children)
					stack.push_back(child);
			}
		}
	}

	PrefabInstanceResult Instantiate(const Scene& source, Entity sourceRoot,
		Scene& destination, entt::entity parent)
	{
		PrefabInstanceResult result;
		if (!sourceRoot.IsValid() || sourceRoot.GetScene() != &source)
		{
			WLD_CORE_WARN("Prefab::Instantiate: source entity is not valid in the given scene");
			return result;
		}

		const entt::registry& sourceRegistry = source.GetRegistry();
		entt::registry& destinationRegistry = destination.GetRegistry();
		const entt::entity sourceRootHandle = static_cast<entt::entity>(sourceRoot);

		std::vector<entt::entity> subtree;
		std::unordered_map<entt::entity, entt::entity> sourceParents;
		CollectSubtree(sourceRegistry, sourceRootHandle, subtree, sourceParents);
		if (subtree.empty())
			return result;

		std::unordered_map<entt::entity, entt::entity> remap;
		for (const entt::entity from : subtree)
		{
			const entt::entity to = destinationRegistry.create();
			remap[from] = to;
			CopySchemaComponents(source, destination, from, to);
			destinationRegistry.emplace_or_replace<UUIDComponent>(to, UUID());
			MaterialSlotStorage::RememberTemplate(Entity(&destination, to), Entity(const_cast<Scene*>(&source), from));
		}

		for (const entt::entity from : subtree)
		{
			const auto it = sourceParents.find(from);
			if (it == sourceParents.end() || it->second == entt::null)
				continue;
			const auto parentRemap = remap.find(it->second);
			if (parentRemap != remap.end())
				Hierarchy::SetParent(destinationRegistry, remap[from], parentRemap->second);
		}
		if (parent != entt::null && destinationRegistry.valid(parent))
			Hierarchy::SetParent(destinationRegistry, remap[sourceRootHandle], parent);

		Hierarchy::UpdateWorldTransforms(destinationRegistry);
		result.Root = Entity(&destination, remap[sourceRootHandle]);
		result.EntityCount = static_cast<uint32_t>(subtree.size());
		return result;
	}

	void FlattenInstanceSubtree(const entt::registry& registry, entt::entity root,
		std::vector<entt::entity>& out)
	{
		out.clear();
		if (root == entt::null || !registry.valid(root))
			return;
		std::unordered_map<entt::entity, entt::entity> parents;
		CollectSubtree(registry, root, out, parents);
	}
}
