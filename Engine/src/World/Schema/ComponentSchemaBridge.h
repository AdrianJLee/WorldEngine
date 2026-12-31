#pragma once


#include "World/Core/Timestep.h"
#include "World/Schema/Schema.h"
#include "World/Scene/Components.h"
#include "World/Scene/ComponentLayoutBudget.h"
#include "World/Scene/Entity.h"

#include <entt.hpp>
#include <type_traits>
#include <unordered_map>

namespace World::Schema
{
	// The generated array accessor sees structured values. Never persist or copy
	// the registry handle as a value, even for an intra-scene duplicate.
	std::vector<MaterialSlotRecord> ReadSlotRecords(const MaterialSlotHandle& handle);
	bool WriteSlotRecords(const MaterialSlotHandle& handle, const std::vector<MaterialSlotRecord>& records);

	template <typename Pack>
	Value PackSequence(const MaterialSlotHandle& handle, Pack&& pack)
	{
		return PackSequence(ReadSlotRecords(handle), std::forward<Pack>(pack));
	}

	template <typename Unpack>
	bool UnpackSequence(const Value& value, MaterialSlotHandle* handle, Unpack&& unpack)
	{
		std::vector<MaterialSlotRecord> records;
		return handle && UnpackSequence(value, &records, std::forward<Unpack>(unpack))
			&& WriteSlotRecords(*handle, records);
	}

	inline bool IsTagComponent(uint32_t componentId)
	{
		return componentId == static_cast<uint32_t>(entt::type_id<World::UUIDComponent>().hash());
	}

	inline World::UUID GetEntityUUID(entt::registry& registry, entt::entity entity)
	{
		return registry.get<World::UUIDComponent>(entity).ID;
	}

	template <typename T>
	StorageBinding MakeComponentStorage()
	{
		static_assert(ComponentLayoutExempt<T>::value || std::is_trivially_copyable_v<T>,
			"Component must stay trivially copyable (no std::string/container/Ref<T>/virtual/raw handle). "
			"Use PathId/NameId/InlineString<N> or move runtime state into a Scene-internal table. "
			"See docs/dev/performance-and-data-layout.md §4.2 C1.");
		static_assert(ComponentLayoutExempt<T>::value || sizeof(T) <= kComponentCacheLineBytes,
			"Component must fit one 64B cache line. Narrow the fields, split hot/cold data, or register an "
			"exemption (with reason + review date) in Engine/src/World/Scene/ComponentLayoutBudget.h. "
			"See docs/dev/performance-and-data-layout.md §4.2 C1 / §4.6.");

		StorageBinding binding;
		binding.ComponentId = static_cast<uint32_t>(entt::type_id<T>().hash());
		binding.Add = [](void* rawEntity)
		{
			static_cast<World::Entity*>(rawEntity)->AddComponent<T>();
		};
		binding.Copy = IsTagComponent(binding.ComponentId) ? nullptr : +[](void* rawDst, void* rawSrc)
		{
			auto* dst = static_cast<World::Entity*>(rawDst);
			auto* src = static_cast<World::Entity*>(rawSrc);
			dst->AddOrReplaceComponent<T>(src->GetComponent<T>());
		};
		binding.CopyAll = [](void* rawDstRegistry, void* rawSrcRegistry, const void* rawEntityMap)
		{
			auto& dstRegistry = *static_cast<entt::registry*>(rawDstRegistry);
			auto& srcRegistry = *static_cast<entt::registry*>(rawSrcRegistry);
			const auto& entityMap = *static_cast<const std::unordered_map<World::UUID, entt::entity>*>(rawEntityMap);
			for (auto entity : srcRegistry.view<T>())
			{
				const World::UUID entityId = GetEntityUUID(srcRegistry, entity);
				const auto it = entityMap.find(entityId);
				if (it != entityMap.end())
					dstRegistry.emplace_or_replace<T>(it->second, srcRegistry.get<T>(entity));
			}
		};
		return binding;
	}
}
