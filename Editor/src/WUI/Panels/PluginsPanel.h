#pragma once

#include "WUI/Common/EditorPanel.h"

#include <string>

namespace World
{
	class EditorShell;

	//
	//
	//
	class PluginsPanel final : public EditorPanel
	{
	public:
		explicit PluginsPanel(EditorShell& shell);
		const char* Id() const override { return "plugins"; }
		const char* Title() const override { return m_PanelTitle.c_str(); }
		void OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host) override;

	private:
		std::string m_PanelTitle { "插件" };
		EditorShell& m_Shell;
		std::string m_SelectedId;
	};
}
