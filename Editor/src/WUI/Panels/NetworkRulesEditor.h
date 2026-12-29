#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace World
{
	class PanelHost;
	struct EditorDraft;
	namespace Wui { class WuiContext; struct WuiRect; }

	// Project documents have their own history, separate from the current level.
	class NetworkRulesEditor final
	{
	public:
		NetworkRulesEditor();
		~NetworkRulesEditor();
		bool OnShortcut(uint32_t keyCode, bool ctrl, bool shift, bool alt);
		void Draw(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host, bool services, bool idle, const std::string& publication);
		bool Dirty(bool services) const;
		void CollectDrafts(PanelHost& host, bool idle, std::vector<EditorDraft>& drafts);
		bool RestoreDraft(PanelHost& host, const std::string& key, const std::string& snapshot, std::string& error);
		static bool ReadDraft(const std::string& key, const std::string& snapshot, bool& existed,
			std::string& baseline, std::string& draft);

	private:
		struct Impl;
		std::unique_ptr<Impl> m_Impl;
	};
}
