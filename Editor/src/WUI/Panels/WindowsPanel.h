#pragma once

#include "WUI/Common/EditorPanel.h"

namespace World
{
	class WindowsPanel final : public EditorPanel
	{
	public:
		const char* Id() const override { return "windows"; }
		const char* Title() const override { return "Independent Windows"; }
		void OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host) override;
	};
}
