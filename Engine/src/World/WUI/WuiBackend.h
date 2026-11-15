#pragma once

#include "World/WUI/WuiContext.h"

namespace World::Wui
{
	class WuiBackend
	{
	public:
		virtual ~WuiBackend() = default;
		virtual bool BeginFrame(WuiInputState& input) = 0;
		virtual void Render(const std::vector<WuiDrawCommand>& commands, const std::vector<WuiDrawCommand>& overlayCommands) = 0;
		virtual void EndFrame(WuiCursor cursor = WuiCursor::Arrow) = 0;
	};
}
