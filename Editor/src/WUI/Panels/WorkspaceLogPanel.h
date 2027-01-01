#pragma once

#include "WUI/Common/EditorPanel.h"

#include <string>
#include <vector>

namespace World
{
	class WorkspaceLogPanel final : public EditorPanel
	{
	public:
		const char* Id() const override { return "workspace_log"; }
		const char* Title() const override { return "Log"; }
		void OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host) override;

	private:
		std::string m_Filter;
		std::vector<std::string> m_Lines;
		std::vector<size_t> m_Matches;
		float m_Scroll = 0.f;
		bool m_Live = true;
	};
}
