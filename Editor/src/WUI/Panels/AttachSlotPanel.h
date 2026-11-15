#pragma once

#include "WUI/Common/EditorPanel.h"

namespace World
{
	class AttachSlotPanel final : public EditorPanel
	{
	public:
		const char* Id() const override { return "attach_slot"; }
		const char* Title() const override { return "Attach Slot"; }
		void OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host) override;
	};
}
