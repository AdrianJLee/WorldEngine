#pragma once

#include "WUI/Common/EditorPanel.h"
#include "WUI/Panels/NetworkPublish.h"
#include "WUI/Panels/NetworkRulesEditor.h"

#include <chrono>
#include <optional>

namespace World
{
	class NetworkPlaySession;

	class NetworkPanel final : public EditorPanel
	{
	public:
		explicit NetworkPanel(NetworkPlaySession& session) : m_Session(session) {}
		const char* Id() const override { return "network"; }
		const char* Title() const override { return "Network Play"; }
		void OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host) override;
		bool OnShortcut(uint32_t keyCode, bool ctrl, bool shift, bool alt) override;
		void CollectDrafts(PanelHost& host, std::vector<EditorDraft>& drafts) override;
		bool RestoreDraft(PanelHost& host, const std::string& key, const std::string& snapshot, std::string& error) override;

	private:
		NetworkPlaySession& m_Session;
		NetworkRulesEditor m_Rules;
		NetworkPublish m_Publish;
		int m_PublishRole = 0;
		int m_PublishModule = 0;
		float m_PublishScroll = 0;
		int m_Page = 0;
		float m_Scroll = 0;
		float m_TraceScroll = 0;
		int64_t m_TraceMs = 0;
		std::optional<size_t> m_SteppedFrame;
		int m_TraceDetail = 0;
		uint64_t m_TrackedObject = 0;
		std::string m_Filter, m_TraceRun;
		bool m_Playing = false;
		std::chrono::steady_clock::time_point m_PlayStart;

		void DrawDiagnostics(Wui::WuiContext& ctx, const Wui::WuiRect& rect, const Wui::WuiTheme& theme);
		void DrawPublish(Wui::WuiContext& ctx, const Wui::WuiRect& rect, const Wui::WuiTheme& theme, bool editable);
	};
}
