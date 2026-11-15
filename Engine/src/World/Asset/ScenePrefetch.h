#pragma once

#include "World/Core/Export.h"

#include <cstddef>

namespace World
{
	class Scene;
	class WorldContext;

	// ---------------------------------------------------------------------------
	//
	//
	// ---------------------------------------------------------------------------
	struct ScenePrefetchResult
	{
		std::size_t Requested = 0;
		std::size_t AlreadyKnown = 0;
	};

	WLD_API ScenePrefetchResult PrefetchSceneAssets(WorldContext& context, const Scene& scene);
}
