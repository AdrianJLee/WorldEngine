#include "GameAPI.h"
#include "Systems/ExampleSystems.h"

//
namespace World::Game
{
	void AttachProjectSystems(Scene& scene)
	{
		scene.RegisterSystem<ExampleSpinSystem>();
		scene.RegisterSystem<ExampleEntityCountSystem>();
	}

	void DetachProjectSystems(Scene& scene)
	{
		scene.UnregisterSystem<ExampleSpinSystem>();
		scene.UnregisterSystem<ExampleEntityCountSystem>();
	}
}
