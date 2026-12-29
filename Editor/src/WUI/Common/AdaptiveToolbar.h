#pragma once

#include "World/WUI/WuiLocalization.h"
#include "World/WUI/WuiWidgets.h"
#include "World/WUI/Widgets/WuiChrome.h"
#include <algorithm>
#include <cmath>

namespace World::Editor
{
	// WUI rectangles and font metrics are both in design units.
	inline float ToolbarButtonWidth(Wui::WuiContext& ctx, const std::string& label)
	{
		return std::ceil(ctx.MeasureTextWidth(label, 15.0f) / 4.0f) * 4.0f + 20.0f;
	}

	// Lay out before painting so a wrapped toolbar also moves the canvas and its hit targets.
	class AdaptiveToolbar
	{
	public:
		AdaptiveToolbar(Wui::WuiContext& ctx, const Wui::WuiRect& bounds)
			: m_Context(ctx), m_Bounds(bounds), m_X(bounds.X + 8), m_Y(bounds.Y + 4) {}

		Wui::WuiRect Take(float width)
		{
			width = std::clamp(width, 0.0f, std::max(0.0f, m_Bounds.W - 16));
			if (m_X > m_Bounds.X + 8 && m_X + width > m_Bounds.X + m_Bounds.W - 8)
			{
				m_X = m_Bounds.X + 8;
				m_Y += 28;
			}
			const Wui::WuiRect result { m_X, m_Y, width, 24 };
			m_X += width + 4;
			return result;
		}

		Wui::WuiRect Button(const std::string& label) { return Take(ToolbarButtonWidth(m_Context, label)); }
		Wui::WuiRect Bounds() const { return { m_Bounds.X, m_Bounds.Y, m_Bounds.W, m_Y + 28 - m_Bounds.Y }; }

	private:
		Wui::WuiContext& m_Context;
		Wui::WuiRect m_Bounds;
		float m_X, m_Y;
	};

}
