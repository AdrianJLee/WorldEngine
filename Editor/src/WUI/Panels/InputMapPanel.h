#pragma once

#include "WUI/Common/EditorPanel.h"
#include "WUI/Common/GameplayDraft.h"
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
		friend class EditorDocumentSession;
		void BindDocumentView(class EditorViewState& view);

	public:
		const char* Id() const override { return "input"; }
		const char* Title() const override { return m_PanelTitle.c_str(); }
		void OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host) override;

		bool OnShortcut(uint32_t key, bool ctrl, bool shift, bool alt) override;
		void CollectDrafts(PanelHost& host, std::vector<EditorDraft>& out) override;
		bool RestoreDraft(PanelHost& host, const std::string& key, const std::string& bytes, std::string& error) override;

	private:
		void EnsureLoaded();
		void Discard();
		bool Save();
		void MarkDirty(const std::string& what);

		void RenderActionsSection(Wui::WuiContext& ctx, const Wui::WuiTheme& theme, const Wui::WuiRect& rect);
		void RenderAxesSection(Wui::WuiContext& ctx, const Wui::WuiTheme& theme, const Wui::WuiRect& rect);
		void RenderContextsSection(Wui::WuiContext& ctx, const Wui::WuiTheme& theme, const Wui::WuiRect& rect);
		float ActionsListHeight(float sectionWidth) const;
		float AxesListHeight(float sectionWidth) const;
		float ContextsListHeight(float sectionWidth) const;

		Gameplay::InputMap m_Map;
		std::filesystem::path m_Path;
		bool m_Loaded = false;
		bool m_LoadFailed = false;
		bool m_Dirty = false;
		uint64_t m_Revision = 0;
		uint64_t m_SettingsGeneration = ~0ULL;
		std::string m_LogicalPath;
		GameplayDraft::Baseline m_Baseline;
		int m_NewActionType = 0;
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
