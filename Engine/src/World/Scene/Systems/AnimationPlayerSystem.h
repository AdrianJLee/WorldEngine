#pragma once

#include "World/Core/Export.h"
#include <entt.hpp>

namespace World
{
	class Scene;

	class WLD_API AnimationPlayerSystem
	{
	public:
		static void Update(Scene& scene, float deltaSeconds);
	};
}
