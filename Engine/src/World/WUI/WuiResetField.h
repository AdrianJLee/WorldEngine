#pragma once

#include "World/WUI/WuiWidgets.h"
#include <algorithm>

namespace World::Wui
{
	inline constexpr float ResetFieldWidth = 26.0f;

	// The control and the reset target share one visual field but never share
	// input. Split by capability, not by the current value, to keep drags stable.
	inline PropertyRowLayout SplitResetField(WuiRect outer)
	{
		PropertyRowLayout layout;
		outer.W = std::max(0.0f, outer.W);
		outer.H = std::max(0.0f, outer.H);
		const float width = std::min(ResetFieldWidth, outer.W * 0.5f);
		const float height = std::min(outer.H, 28.0f);
		// Contains() includes both edges. The separator belongs to the reset alone.
		layout.Field = { outer.X, outer.Y, std::max(0.0f, outer.W - width - 1.0f), outer.H };
		layout.Reset = { outer.X + outer.W - width, outer.Y + (outer.H - height) * 0.5f, width, height };
		return layout;
	}

	// Pass the suffix returned by SplitResetField, not the entire value field.
	WLD_API bool ResetFieldEnd(WuiContext& ctx, WuiId id, const WuiRect& suffix,
		bool modified, bool enabled, const WuiTheme& theme, const std::string& label,
		const std::string& tooltip, bool framed = true);

	// Call after the value editor has returned and the restore succeeded.
	WLD_API void DiscardResetDraft(WuiContext& ctx, WuiId field);

	WLD_API void ResetValueTooltip(WuiContext& ctx, const WuiRect& suffix, const std::string& label,
		const std::string& current, const std::string& target, bool colors = false);
}
