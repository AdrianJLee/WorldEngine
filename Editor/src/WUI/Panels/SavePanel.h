#pragma once

#include "WUI/Common/EditorPanel.h"

namespace World
{
	class SavePanel final : public EditorPanel
	{
	public:
		const char* Id() const override { return "save"; }
		const char* Title() const override { return "Saves"; }
		void OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host) override;

	private:
		std::string m_Status;
		double m_StatusUntil = 0.0;
	};
}
