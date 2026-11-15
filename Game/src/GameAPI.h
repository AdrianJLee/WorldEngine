#pragma once

#include "World/Core/WorldContext.h"
#include "World/Modules/WeModule.h"

namespace World
{
	class Scene;
}

#ifdef _MSC_VER
#ifdef GAME_BUILD_DLL
#define GAME_API __declspec(dllexport)
#else
#define GAME_API __declspec(dllimport)
#endif
#else
#define GAME_API
#endif

// Game module entry point: the host queries the module descriptor here and performs explicit registration; Game.dll has no registration-table singleton.
extern "C" GAME_API const World::Modules::WeModule* WeGameModuleQuery(uint32_t hostAbiVersion);

namespace World::Game
{
	// ---- PURE-ECS: project-level system attach points ----
	// Projects implement these two functions in their own sources (template: <project root>/src/GameProject.cpp); the Game module
	// registers them as WorldContext scene hooks, called once on every scene enter/leave
	// (editor Play/Simulate, standalone Runtime, and the Game host all use the same path).
	//
	//   AttachProjectSystems - attach this project's C++ systems to the scene:
	//       scene.RegisterSystem<MyMovementSystem>();
	//   DetachProjectSystems - remove the systems attached above (names must match Attach):
	//       scene.UnregisterFrameSystem("MyMovementSystem");
	//
	// **Systems live only for one runtime session**: Play stops -> Detach; Play again -> Attach (same lifecycle as Lua system scripts).
	// Components (pure data) are declared with WE_SCHEMA_BODY in <project root>/src/Components/*.h and compiled into this module's schema-generated
	// registry; neither requires changing engine sources.
	//
	// When the project does not provide src/GameProject.cpp, the Game module compiles an empty implementation (see GameAPI.cpp),
	// so the build does not fail because of a missing file.
	void AttachProjectSystems(Scene& scene);
	void DetachProjectSystems(Scene& scene);
}
