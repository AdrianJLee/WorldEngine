#pragma once

#include "World/Core/Export.h"
#include <glm/glm.hpp>
#include <cstdint>
#include <vector>

namespace World
{
	enum class TilemapGridType : uint8_t
	{
		Orthogonal = 0,
		Isometric = 1,
		HexagonalPointy = 2,
		HexagonalFlat = 3
	};

	class WLD_API TilemapGridUtils
	{
	public:
		static glm::vec2 GridToLocal(int x, int y, TilemapGridType type,
			const glm::vec2& cellSize, uint32_t mapW, uint32_t mapH);

		static glm::ivec2 LocalToGrid(const glm::vec2& localPos, TilemapGridType type,
			const glm::vec2& cellSize, uint32_t mapW, uint32_t mapH);

		static std::vector<glm::vec2> GetCellPolygon(int x, int y, TilemapGridType type,
			const glm::vec2& cellSize, uint32_t mapW, uint32_t mapH);

		static float ComputeIsometricDepthKey(int x, int y);

		static const char* GetGridTypeName(TilemapGridType type);
		static TilemapGridType ParseGridTypeName(const char* name);
	};
}
