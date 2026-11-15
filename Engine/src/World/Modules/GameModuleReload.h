#pragma once

#include "World/Core/Export.h"

//
//

#include "World/Modules/ModuleManager.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace World
{
	class WorldContext;
	class Scene;
}

namespace World::Modules
{
	struct GameModuleReloadResult
	{
		ModuleManager::Status Status = ModuleManager::Status::Ok;
		bool RolledBack = false;
		bool ModuleUnloaded = false;
		uint32_t AbiVersion = 0;
		std::size_t InstancesDrained = 0;
		std::size_t InstancesRestored = 0;
		std::string Message;
		std::vector<std::string> Diagnostics;
		std::string ModulePath;
		std::string RollbackPath;
	};

	class WLD_API GameModuleReload
	{
	public:
		static constexpr const char* GameModuleId = "game";

		static bool Unload(WorldContext& context, Scene* scene, GameModuleReloadResult* result = nullptr);
		static bool Load(WorldContext& context, Scene* scene, GameModuleReloadResult* result = nullptr);
		static bool Reload(WorldContext& context, Scene* scene, GameModuleReloadResult* result = nullptr);
		static bool IsUnloaded(const WorldContext& context);
	};
}
