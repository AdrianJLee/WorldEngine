#pragma once

#include "WUI/Common/EditorPanel.h"
#include "World/Gameplay/Framework/InputMap.h"

#include <cstdint>
#include <filesystem>
#include <string>

namespace World
{
	//
	//
	class InputMapPanel final : public EditorPanel
	{
	public:
		const char* Id() const override { return "input"; }
		const char* Title() const override { return m_PanelTitle.c_str(); }
		void OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host) override;

	private:
		void EnsureLoaded();
		bool Save();
		void MarkDirtyAndSave(const std::string& what);

		void RenderActionsSection(Wui::WuiContext& ctx, const Wui::WuiTheme& theme, const Wui::WuiRect& rect);
		void RenderAxesSection(Wui::WuiContext& ctx, const Wui::WuiTheme& theme, const Wui::WuiRect& rect);
		void RenderContextsSection(Wui::WuiContext& ctx, const Wui::WuiTheme& theme, const Wui::WuiRect& rect);
		float ActionsListHeight(float sectionWidth) const;
		float AxesListHeight(float sectionWidth) const;
		float ContextsListHeight(float sectionWidth) const;

		Gameplay::InputMap m_Map;
		std::filesystem::path m_Path;
		bool m_Loaded = false;
		std::string m_Status;
		bool m_StatusError = false;

		std::string m_RebindingAction;
		std::string m_AppendKeyAction;

		std::string m_NewActionName;
		std::string m_NewAxisName;
		std::string m_NewContextName;

		float m_ScrollActions = 0.0f;
		float m_ScrollAxes = 0.0f;
		float m_ScrollContexts = 0.0f;
		std::string m_PanelTitle { "输入映射" };
	};
}
