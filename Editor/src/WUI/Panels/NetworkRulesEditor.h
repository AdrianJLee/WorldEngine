#pragma once

#include <cstdint>
#include <memory>

namespace World
{
	class PanelHost;
	namespace Wui { class WuiContext; struct WuiRect; }

	// Project documents have their own history, separate from the current level.
	class NetworkRulesEditor final
	{
	public:
		NetworkRulesEditor();
		~NetworkRulesEditor();
		bool OnShortcut(uint32_t keyCode, bool ctrl, bool shift, bool alt);
		void Draw(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host, bool services, bool idle);
		bool Dirty(bool services) const;

	private:
		struct Impl;
		std::unique_ptr<Impl> m_Impl;
	};
}
