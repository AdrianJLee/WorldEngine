#pragma once

#include "World/Core/Export.h"
#include <functional>
#include <string>
#include <vector>

namespace World
{
	class Window;

	// The filter sees the original release point in physical client pixels.
	// Only matching batches are consumed, so sibling views can be drawn in
	// either order. Window::ConsumeDroppedFiles drains the remaining batches.
	WLD_API std::vector<std::string> ConsumeFileDropsAt(Window& window,
		const std::function<bool(int, int)>& accepts);
}
