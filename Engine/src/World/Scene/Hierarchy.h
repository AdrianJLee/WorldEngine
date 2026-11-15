#pragma once

#include "World/Core/Export.h"
#include "World/Scene/Components.h"

#include <cstdint>

namespace World
{
	namespace Hierarchy
	{
		inline const std::vector<entt::entity>& ChildrenOf(const entt::registry& registry, entt::entity entity)
		{
			static const std::vector<entt::entity> empty;
			const auto* children = registry.try_get<HierarchyChildrenComponent>(entity);
			return children ? children->Children : empty;
		}

		inline std::vector<entt::entity>& MutableChildren(entt::registry& registry, entt::entity entity)
		{
			return registry.get_or_emplace<HierarchyChildrenComponent>(entity).Children;
		}

		WLD_API bool SetParent(entt::registry& registry, entt::entity child, entt::entity parent);
		WLD_API bool InsertChild(entt::registry& registry, entt::entity child, entt::entity parent,
			size_t index);
		WLD_API int32_t GetChildIndex(const entt::registry& registry, entt::entity child);
		WLD_API void ClearParent(entt::registry& registry, entt::entity child);
		WLD_API bool IsAncestorOf(const entt::registry& registry, entt::entity ancestor, entt::entity node);
		WLD_API uint32_t GetDepth(const entt::registry& registry, entt::entity node);
		WLD_API uint32_t UpdateWorldTransforms(entt::registry& registry);
	}
}
