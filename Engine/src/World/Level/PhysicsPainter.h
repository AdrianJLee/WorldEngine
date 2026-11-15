#pragma once

#include "World/Core/Export.h"
#include "World/Terrain/Terrain.h"
#include <glm/glm.hpp>
#include <vector>
#include <cstdint>

namespace World
{
	class WLD_API PhysicsPainter
	{
	public:
		static std::vector<glm::vec3> ScatterPoints(
			const glm::vec3& center,
			float radius,
			uint32_t count,
			float minDistance = 0.5f,
			uint32_t seed = 1337);

		static void SettleOnTerrain(
			const std::vector<glm::vec3>& dropPoints,
			const glm::vec3& halfExtents,
			const TerrainData& terrain,
			std::vector<glm::mat4>& outSettledXforms,
			bool alignToNormal = true,
			bool randomYaw = false,
			uint32_t seed = 42);
	};
}
