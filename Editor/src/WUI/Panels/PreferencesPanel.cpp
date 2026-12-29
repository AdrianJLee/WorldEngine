#include "wldpch.h"
#include "WUI/Panels/PreferencesPanel.h"

#include "Core/EditorPreferences.h"
#include "World/Settings/SettingsRegistry.h"
#include "World/WUI/WuiAccessibility.h"
#include "World/WUI/WuiLocalization.h"
#include "World/WUI/WuiWidgets.h"
#include "World/WUI/Widgets/WuiChrome.h"

#include <chrono>

namespace World
{
	namespace
	{
		double NowSeconds()
		{
			return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
		}

		struct CategoryEntry
		{
			int Index;
			const char* Group;
			const char* Key;
			const char* English;
		};
		const CategoryEntry kCategories[] = {
			{ 0, "General",     "prefs.category.general",     "General" },
			{ 1, "Appearance",  "prefs.category.appearance",  "Appearance" },
			{ 2, "Editor",      "prefs.category.editor",      "Editor" },
			{ 3, "Workflow",    "prefs.category.workflow",    "Workflow" },
			{ 4, "Automation",  "prefs.category.automation",  "Automation" },
			{ 5, "Diagnostics", "prefs.category.diagnostics", "Diagnostics" },
			{ 6, "",            "prefs.category.about",       "About" },
		};

		bool GroupHasModified(const char* group)
		{
			if (!group || !*group)
				return false;
			for (const Settings::SettingDescriptor* descriptor :
				Settings::SettingsRegistry::Get().OfScope(Settings::SettingScope::Editor, group))
				if (descriptor->IsDefault && !descriptor->IsDefault())
					return true;
			return false;
		}
	}

	void PreferencesPanel::DrawCategoryList(Wui::WuiContext& ctx, const Wui::WuiRect& rect, const Wui::WuiTheme& theme)
	{
		Wui::PanelBackground(ctx, rect, theme.ContentBg, 0.0f);
		float y = rect.Y + 6.0f;
		for (const CategoryEntry& entry : kCategories)
		{
			const Wui::WuiRect row { rect.X + 4.0f, y, rect.W - 8.0f, 26.0f };
			const bool selected = static_cast<int>(m_Category) == entry.Index;
			if (selected)
			{
				Wui::PanelBackground(ctx, row, theme.Selection, 3.0f);
				Wui::PanelBackground(ctx, { row.X, row.Y, 2.0f, row.H }, theme.Accent, 0.0f);
			}
			else if (ctx.IsHovered(row))
				Wui::PanelBackground(ctx, row, theme.HoverBg, 3.0f);
			const Wui::LocalizedLabel localized = Wui::TrLabel(entry.Key, entry.English);
			const std::string& label = localized.Text;
			Wui::Label(ctx, { row.X + 12.0f, row.Y + 5.0f }, label,
				selected ? theme.Text : theme.TextMuted, 13.0f);
			float termX = row.X + 12.0f + ctx.MeasureTextWidth(label, 13.0f) + 6.0f;
			if (!localized.Term.empty())
			{
				Wui::Label(ctx, { termX, row.Y + 6.0f }, localized.Term, theme.TextMuted, 11.0f);
				termX += ctx.MeasureTextWidth(localized.Term, 11.0f) + 6.0f;
			}
			if (GroupHasModified(entry.Group))
				Wui::PanelBackground(ctx, { termX, row.Y + 11.0f, 5.0f, 5.0f }, theme.Accent, 2.5f);
			Wui::WuiAccessNode node;
			node.Id = Wui::HashId(("prefs.category." + std::string(entry.English)).c_str());
			node.Window = Wui::WuiAccessibility::Get().CurrentWindow();
			node.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
			node.Kind = "prefs-category";
			node.Label = label;
			node.Value = selected ? "active" : "inactive";
			node.Rect = row;
			node.Enabled = true;
			node.Interactive = true;
			node.Visible = true;
			node.Focused = ctx.Focus() == node.Id;
			ctx.RegisterFocusable(node.Id, row);
			const auto action = ctx.RouteActionTarget(node.Id, row, node.Kind.c_str(), true);
			Wui::DrawFocusRing(ctx, row, node.Id, theme);
			Wui::WuiAccessibility::Get().Register(node);
			if (action.Activated)
				m_Category = static_cast<Category>(entry.Index);
			y += 28.0f;
		}
	}

	void PreferencesPanel::DrawAbout(Wui::WuiContext& ctx, const Wui::WuiRect& rect, const Wui::WuiTheme& theme)
	{
		const float x = rect.X;
		float y = rect.Y;
		Wui::Label(ctx, { x, y }, Wui::Tr("prefs.path", "Preferences file"), theme.TextMuted, 12.0f);
		Wui::Label(ctx, { x, y + 20.0f }, Editor::EditorPreferences::Get().Path().string(), theme.Text, 12.0f);
		y += 48.0f;
		Wui::Label(ctx, { x, y }, Wui::Tr("prefs.about.hint",
			"Editor preferences are user-level and are not committed with the project."),
			theme.TextMuted, 12.0f);
		y += 24.0f;
		Wui::Label(ctx, { x, y }, Wui::Tr("prefs.about.environment",
			"Environment variables (WLD_LANG / WLD_UI_THEME / WLD_UI_SCALE / WLD_UI_TERM_HINTS) override this file."),
			theme.TextMuted, 12.0f);
	}

	void PreferencesPanel::OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host)
	{
		m_PanelTitle = Wui::Tr("panel.prefs", "编辑器偏好");
		const Wui::WuiTheme& theme = host.Theme();
		const float sidebarWidth = 170.0f;
		const Wui::WuiRect sidebar { rect.X, rect.Y, sidebarWidth, rect.H };
		const Wui::WuiRect content { rect.X + sidebarWidth + 12.0f, rect.Y + 10.0f,
			rect.W - sidebarWidth - 24.0f, rect.H - 20.0f };

		DrawCategoryList(ctx, sidebar, theme);

		if (m_Category == Category::About)
		{
			DrawAbout(ctx, content, theme);
			return;
		}

		const CategoryEntry& entry = kCategories[static_cast<size_t>(m_Category)];
		const std::vector<std::string> groups { entry.Group };
		auto& state = m_PageStates[static_cast<size_t>(m_Category)];
		auto page = content;
		page.H = std::max(0.f, content.H - theme.ControlHeight);
		if (Editor::DrawSettingsPage(ctx, page, theme, Settings::SettingScope::Editor, groups, state))
		{
			m_Status = state.ChangedRestart
				? Wui::Tr("prefs.saved_restart", "Saved. Restart the editor to apply this change.")
				: Wui::Tr("prefs.saved_immediate", "Saved and applied immediately.");
			m_StatusSeconds = NowSeconds();
		}

		const auto& error = Editor::EditorPreferences::Get().LastSaveError();
		if (!error.empty() || (!m_Status.empty() && NowSeconds() - m_StatusSeconds < 4.0))
		{
			const auto message = error.empty() ? m_Status : Wui::Tr("prefs.save_failed", "Save failed") + " · " + error;
			const Wui::WuiRect line { content.X, content.Y + page.H, content.W, theme.ControlHeight };
			Wui::LiteralLabel(ctx, line, message, error.empty() ? theme.Success : theme.Danger, theme.FontSizeSmall);
			Wui::Tooltip(ctx, line, message);
			Wui::WuiAccessNode node;
			node.Id = Wui::HashId("prefs.status");
			node.Kind = "status";
			node.Label = m_PanelTitle;
			node.Value = message;
			node.Rect = line;
			node.Interactive = false;
			Wui::WuiAccessibility::Get().Register(node);
		}
	}
}
