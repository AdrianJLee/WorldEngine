#pragma once

#include "World/WUI/WuiContext.h"

#include <cstddef>
#include <string>

namespace World
{
	// Sample game HUD: proves game UI and the editor share the same WUI widget library.
	void DrawGameHud(Wui::WuiContext& ctx, size_t entityCount);

	// T5c streaming loading overlay: covers the screen while assets load in the background (name + progress); the host stops calling it when done.
	// Uses the same WUI controls as the HUD — no second UI implementation is needed.
	void DrawLoadingOverlay(Wui::WuiContext& ctx, std::size_t pending, std::size_t failed,
		const std::string& summary);
}
