#pragma once

#include "WUI/Common/EditorPanel.h"
#include "World/WUI/WuiWidget.h"
#include "World/WUI/Widgets/WuiPlot.h"

#include <memory>
#include <vector>

namespace World
{
	//
	//
	class ProfilerPanel final : public EditorPanel
	{
	public:
		const char* Id() const override { return "profiler"; }
		const char* Title() const override { return "Profiler"; }
		void OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host) override;

		static constexpr size_t kHistoryFrames = 600;

	private:
		std::shared_ptr<Wui::WuiBox> m_Root;
		std::shared_ptr<Wui::WuiPlot> m_Plot;
		std::vector<std::shared_ptr<Wui::WuiLabel>> m_Lines;
		float m_History[kHistoryFrames] = {};
		size_t m_HistoryCount = 0;
	};
}
