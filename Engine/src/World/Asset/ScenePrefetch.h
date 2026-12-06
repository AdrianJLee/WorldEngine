#pragma once

#include "World/Core/Export.h"

#include "World/Core/StringPool.h"
#include <cstddef>
#include <cstdint>
#include <vector>

namespace World
{
	class Scene;
	class WorldContext;

	// ---------------------------------------------------------------------------
	//
	//
	// ---------------------------------------------------------------------------
	struct SceneMeshletPrefetchTarget
	{
		PathId MeshPath;
		uint32_t MeshIndex = 0;
		uint32_t MaxV = 64u;
		uint32_t MaxT = 126u;
	};

	struct ScenePrefetchResult
	{
		std::size_t Requested = 0;
		std::size_t AlreadyKnown = 0;
		std::vector<PathId> MeshPaths;
		std::vector<PathId> MaterialPaths;
		std::vector<SceneMeshletPrefetchTarget> Meshlets;
	};

	WLD_API ScenePrefetchResult PrefetchSceneAssets(WorldContext& context, const Scene& scene);
}
