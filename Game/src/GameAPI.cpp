#include "GameAPI.h"
#include "Generated/Game/GameSchemaRegistration.h"

namespace
{
	bool RegisterGameModule(World::WorldContext& context)
	{
		if (!World::Schema::RegisterGameSchemaModule(context.Schemas()))
			return false;
		// PURE-ECS: project-level C++ system attach point (implemented by the project in src/GameProject.cpp; empty when absent).
		context.AddSceneSystemsHook(&World::Game::AttachProjectSystems, &World::Game::DetachProjectSystems);
		return true;
	}

	void UnregisterGameModule(World::WorldContext& context)
	{
		context.RemoveSceneSystemsHook(&World::Game::AttachProjectSystems, &World::Game::DetachProjectSystems);
		World::Schema::UnregisterGameSchemaModule(context.Schemas());
	}

	const World::Modules::WeModule kGameModule = {
		sizeof(World::Modules::WeModule),
		World::Modules::WE_MODULE_ABI_VERSION,
		"game",
		"WorldEngine Game Module",
		1,
		&RegisterGameModule,
		&UnregisterGameModule,
	};
}

extern "C" GAME_API const World::Modules::WeModule* WeGameModuleQuery(uint32_t hostAbiVersion)
{
	if (hostAbiVersion < World::Modules::WE_MODULE_ABI_VERSION)
		return nullptr;
	return &kGameModule;
}

#if defined(WLD_GAME_NO_PROJECT_HOOK)
// Empty implementation when the project does not provide <project root>/src/GameProject.cpp (detected at build time; see Game/CMakeLists.txt):
// Both the engine skeleton build and zero-system projects take this path, so a missing file cannot break the link.
namespace World::Game
{
	void AttachProjectSystems(Scene&) {}
	void DetachProjectSystems(Scene&) {}
}
#endif
