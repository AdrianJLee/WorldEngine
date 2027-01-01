#pragma once

#include "World/WUI/WuiCore.h"

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace World
{
	class Window;

	// Snapshot of a mounted window, in its own client design units. Rect
	// excludes the caption buttons. Tabs are the visible slots, in order.
	struct WorkspaceNativeStrip
	{
		std::string Key;
		uint64_t Generation = 0;
		void* Handle = nullptr; // Window::GetPlatformWindowHandle()
		Wui::WuiRect Rect;
		std::vector<std::pair<std::string, Wui::WuiRect>> Tabs;
	};

	struct WorkspaceNativeDrop
	{
		std::string Key;
		uint64_t Generation = 0;
		std::string Anchor; // Empty appends, otherwise insert relative to this page.
		bool After = false;
	};

	// Synchronous capture loop. The optional point is the original press
	// in physical pixels of the source client, before crossing a DPI seam.
	// No workspace state is mutated here.
	// Revalidate the returned destination and its generation before committing.
	WorkspaceNativeDrop DragWorkspaceWindow(Window& source,
		const std::vector<WorkspaceNativeStrip>& targets, const std::string& hint,
		glm::vec2 pressClientPixels = { -1.0f, -1.0f });
}
