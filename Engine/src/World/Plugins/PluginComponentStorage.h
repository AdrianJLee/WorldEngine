#pragma once

// ============================================================================
//
//
//
//
//
//
// ============================================================================

#include "World/Schema/Schema.h"

#include <cstdint>
#include <string>

#include <entt.hpp>

namespace World::Plugins
{
	constexpr uint32_t kPluginComponentIdFlag = 0x80000000u;
	constexpr uint32_t kPluginComponentTierCount = 8;
	constexpr uint32_t kPluginComponentSlotCount = 64;
	constexpr uint32_t kPluginComponentMaxBytes = 2048;
	constexpr uint32_t kPluginComponentAlignmentCap = 16;

	inline constexpr uint32_t kPluginComponentTierBytes[kPluginComponentTierCount] =
		{ 16u, 32u, 64u, 128u, 256u, 512u, 1024u, 2048u };

	constexpr uint32_t PluginComponentTierFor(uint32_t componentSize)
	{
		for (uint32_t tier = 0; tier < kPluginComponentTierCount; ++tier)
			if (componentSize <= kPluginComponentTierBytes[tier])
				return tier;
		return kPluginComponentTierCount;
	}

	constexpr uint32_t MakePluginComponentId(uint32_t tier, uint32_t slot)
	{
		return kPluginComponentIdFlag | ((tier & 0x7u) << 8) | (slot & 0xFFu);
	}

	bool MakePluginComponentStorageBinding(uint32_t componentSize, uint32_t alignment,
		uint32_t slot, World::Schema::StorageBinding* outBinding, std::string* error);

	//
	bool AddPluginComponentInstance(entt::registry& registry, uint32_t componentId,
		entt::entity entity);
	bool RemovePluginComponentInstance(entt::registry& registry, uint32_t componentId,
		entt::entity entity);
	void* PluginComponentInstancePointer(entt::registry& registry, uint32_t componentId,
		entt::entity entity);
	const void* PluginComponentInstancePointer(const entt::registry& registry, uint32_t componentId,
		entt::entity entity);
}
