#pragma once

#include "World/WUI/WuiCore.h"

#include <algorithm>
#include <cmath>

namespace World::EditorShellDetail::WindowPlacement
{
	using Wui::WuiRect;

	// Layout rectangles, GLFW positions and Win32 work areas are physical pixels.
	// Only the minimum usable size and the grip come from logical UI dimensions.
	inline float Scale(float value)
	{
		return std::isfinite(value) ? std::clamp(value, 1.0f, 4.0f) : 1.0f;
	}

	inline WuiRect Sanitize(WuiRect rect, float scale)
	{
		const auto finite = [](float v) { return std::isfinite(v) ? std::round(std::clamp(v, -1.0e6f, 1.0e6f)) : 0.0f; };
		const float factor = Scale(scale);
		return { finite(rect.X), finite(rect.Y),
			std::clamp(finite(rect.W), std::ceil(240.0f * factor), 32768.0f),
			std::clamp(finite(rect.H), std::ceil(160.0f * factor), 32768.0f) };
	}

	inline WuiRect Fit(WuiRect rect, const WuiRect& work, float scale)
	{
		rect = Sanitize(rect, scale);
		if (!(work.W > 0 && work.H > 0)) return rect;
		rect.W = std::min(rect.W, work.W);
		rect.H = std::min(rect.H, work.H);
		rect.X = std::clamp(rect.X, work.X, work.X + (work.W - rect.W));
		rect.Y = std::clamp(rect.Y, work.Y, work.Y + (work.H - rect.H));
		return rect;
	}

	// A window can intentionally span displays. Only rescue it when the user
	// cannot reach enough of the top strip to drag it back.
	inline bool CanGrab(const WuiRect& rect, const WuiRect& work, float scale)
	{
		if (!(rect.W > 0 && rect.H > 0 && work.W > 0 && work.H > 0)) return false;
		const float factor = Scale(scale);
		const float width = std::min({ rect.W, work.W, std::ceil(96.0f * factor) });
		const float height = std::min({ rect.H, work.H, std::ceil(24.0f * factor) });
		// The rightmost controls minimize, maximize or close the window.
		const float controls = std::min(std::ceil(102.0f * factor), rect.W - width);
		const float visible = std::min(rect.X + rect.W - controls, work.X + work.W) - std::max(rect.X, work.X);
		return visible >= width && rect.Y >= work.Y && rect.Y + height <= work.Y + work.H;
	}
}
