#pragma once

#include "World/Core/Export.h"
#include "World/Scene/Components.h"

namespace World
{
	class WLD_API HLODManager
	{
	public:
		static void EvaluateCluster(
			float distanceToCamera,
			float transitionDistance,
			float cullDistance,
			bool& outDrawProxy,
			bool& outDrawChildren);
	};
}
