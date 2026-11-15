#include "wldpch.h"
#include "WUI/Panels/PluginPanel.h"

#include "WUI/Shell/EditorShell.h"

namespace World
{
	PluginPanel::PluginPanel(EditorShell& shell, std::string panelId)
		: m_Shell(shell), m_Id(std::move(panelId)) {}

	void PluginPanel::OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host)
	{
		(void)host;
		m_Shell.DrawPluginPanel(ctx, rect, m_Id);
	}
}
