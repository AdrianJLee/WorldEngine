#pragma once

#include "World/WUI/WuiWidgets.h"

#include <array>
#include <cmath>

namespace World::Wui
{
	// A passive glyph shared by menu commands, favorite buttons and badges.
	// Filled stars can omit the stroke at small sizes to keep the notches clear.
	inline void StarGlyph(WuiContext& ctx, glm::vec2 center, float radius, const WuiColor& color,
		bool filled, float stroke)
	{
		static const auto unit = [] {
			std::array<glm::vec2, 10> points;
			for (size_t i = 0; i < points.size(); ++i)
			{
				const float angle = static_cast<float>(i) * 0.62831853f;
				points[i] = glm::vec2(std::sin(angle), -std::cos(angle)) * (i % 2 ? 3.4f / 7.0f : 1.0f);
			}
			return points;
		}();
		const auto point = [&](size_t i) { return center + unit[i % unit.size()] * radius; };
		if (filled)
			for (size_t i = 0; i < unit.size(); i += 2)
				ConvexQuad(ctx, { center, point(i + unit.size() - 1), point(i), point(i + 1) }, color);
		if (stroke > 0.0f)
			for (size_t i = 0; i < unit.size(); ++i)
				LineSegment(ctx, point(i), point(i + 1), color, stroke);
	}
}
