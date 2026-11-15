#pragma once

// ============================================================================
//
//
// ============================================================================

#include "World/Core/UUID.h"
#include "World/Schema/Schema.h"

#include <cstdint>
#include <string>
#include <vector>

namespace World::Plugins
{
	struct PluginComponentFieldSnapshot
	{
		uint64_t FieldId = 0;
		std::string Name;
		World::Schema::Value Value;
	};

	struct PluginComponentInstanceSnapshot
	{
		World::UUID EntityId;
		uint32_t ComponentId = 0;
		std::string ComponentType;
		std::vector<PluginComponentFieldSnapshot> Fields;
	};

	struct PluginReloadResult
	{
		enum class Phase : uint8_t
		{
			Unloaded = 0,
			Loaded = 1,
			RolledBack = 2,
			Failed = 3,
		};

		Phase ResultPhase = Phase::Failed;
		bool Ok = false;
		bool RolledBack = false;
		bool Unloaded = false;
		uint32_t InstancesSnapshotted = 0;
		uint32_t InstancesRestored = 0;
		uint32_t InstancesSkipped = 0;
		std::string PluginId;
		std::string Message;
		std::vector<std::string> Diagnostics;
		std::string LibraryPath;
		std::string RollbackPath;
	};

	inline const char* PluginReloadPhaseName(PluginReloadResult::Phase phase)
	{
		switch (phase)
		{
			case PluginReloadResult::Phase::Unloaded: return "unloaded";
			case PluginReloadResult::Phase::Loaded: return "loaded";
			case PluginReloadResult::Phase::RolledBack: return "rolled-back";
			case PluginReloadResult::Phase::Failed: return "failed";
		}
		return "unknown";
	}
}
