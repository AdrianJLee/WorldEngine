#pragma once

#include "World/Core/Export.h"
#include <glm/glm.hpp>
#include <string>
#include <string_view>
#include <vector>

namespace World::Physics2D
{
	WLD_API std::vector<glm::vec2> ParsePointList(std::string_view text);
	WLD_API std::string FormatPointList(const std::vector<glm::vec2>& points);

	WLD_API std::vector<glm::vec2> GetDefaultPolygonPoints();
	WLD_API std::vector<glm::vec2> GetDefaultChainPoints();

	WLD_API float ComputePolygonSignedArea(const std::vector<glm::vec2>& points);

	WLD_API bool IsPolygonConvex(const std::vector<glm::vec2>& points);

	WLD_API std::vector<std::vector<glm::vec2>> DecomposeOrTriangulatePolygon(const std::vector<glm::vec2>& points);

	WLD_API bool EvaluatePlatformEffector(float surfaceArcDeg, float rotOffsetDeg, float entityRotZ,
		const glm::vec2& normalFromPlatformToOther, const glm::vec2& relVelocity);
}
