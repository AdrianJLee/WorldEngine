#pragma once

//
//
//

#include "World/Core/Export.h"

namespace World
{
	class Scene;
}

namespace World::Gameplay
{
	class GameApp;
}

namespace World::UI
{
	struct UiBindingContext
	{
		const World::Scene* Scene = nullptr;
		Gameplay::GameApp* App = nullptr;
	};

	WLD_API void RegisterEcsBindingResolver();

	WLD_API void RegisterServiceBindingResolver(World::Gameplay::GameApp& app);

	WLD_API void RegisterScriptBindingResolver();

	WLD_API void RegisterBuiltinBindingSources(World::Gameplay::GameApp* app = nullptr);
}
