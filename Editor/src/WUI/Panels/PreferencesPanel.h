#pragma once

#include "WUI/Common/EditorPanel.h"
#include "WUI/Shell/SettingsUi.h"

#include <array>
#include <string>

namespace World
{
	class PreferencesPanel final : public EditorPanel
	{
	public:
		const char* Id() const override { return "prefs"; }
		const char* Title() const override { return m_PanelTitle.c_str(); }
		void OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host) override;

	private:
		std::string m_PanelTitle { "编辑器偏好" };
		enum class Category
		{
			General = 0,
			Appearance = 1,
			Editor = 2,
			Workflow = 3,
			Automation = 4,
			Diagnostics = 5,
			About = 6,
			Count = 7,
		};
		void DrawCategoryList(Wui::WuiContext& ctx, const Wui::WuiRect& rect, const Wui::WuiTheme& theme);
		void DrawAbout(Wui::WuiContext& ctx, const Wui::WuiRect& rect, const Wui::WuiTheme& theme);

		Category m_Category = Category::General;
		std::array<Editor::SettingsPageState, static_cast<size_t>(Category::Count)> m_PageStates;
		std::string m_Status;
		double m_StatusSeconds = 0.0;
	};
}
