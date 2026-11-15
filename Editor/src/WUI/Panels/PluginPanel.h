#pragma once

#include "WUI/Common/EditorPanel.h"

#include <string>

namespace World
{
	class EditorShell;

	//
	//
	class PluginPanel final : public EditorPanel
	{
	public:
		PluginPanel(EditorShell& shell, std::string panelId);
		const char* Id() const override { return m_Id.c_str(); }
		const char* Title() const override { return m_Id.c_str(); }
		void OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host) override;

	private:
		EditorShell& m_Shell;
		std::string m_Id;
	};
}
