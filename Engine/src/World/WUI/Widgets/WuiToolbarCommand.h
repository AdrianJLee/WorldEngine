#pragma once

#include "World/WUI/WuiWidgets.h"

namespace World::Wui
{
	// Decorative glyph inside a larger hit target, e.g. an expandable section.
	WLD_API void ToolbarGlyph(WuiContext& ctx, const WuiRect& rect, const std::string& icon,
		const WuiColor& color);

	// Icon-only actions retain textual names for accessibility and shortcut hints.
	WLD_API bool ToolbarCommand(WuiContext& ctx, WuiId id, const WuiRect& rect,
		const std::string& icon, const std::string& label, const std::string& hint,
		const WuiTheme& theme, bool enabled = true, bool selected = false);

	// Tab focus anchors a hint to the control until pointer movement or dismissal.
	WLD_API void FocusTooltip(WuiContext& ctx, WuiId id, const WuiRect& rect, const std::string& text);
}
