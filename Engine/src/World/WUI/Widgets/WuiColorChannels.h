#pragma once

#include "World/WUI/WuiWidgets.h"

namespace World::Wui
{
	// Linear RGB, including values above white for emission.
	WLD_API bool ColorChannels(WuiContext& ctx, WuiId id, const WuiRect& rect,
		glm::vec3& value, float step, float upper, const WuiTheme& theme);
}
