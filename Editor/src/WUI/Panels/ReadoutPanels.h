#pragma once

#include "WUI/Common/EditorPanel.h"
#include "World/WUI/WuiWidget.h"
#include "World/WUI/Widgets/WuiPlot.h"

#include <memory>
#include <map>
#include <string>
#include <vector>

namespace World
{
	class SystemsPanel final : public EditorPanel
	{
	public:
		const char* Id() const override { return "systems"; }
		const char* Title() const override { return "Systems Pipeline"; }
		void OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host) override;

	private:
		std::shared_ptr<Wui::WuiBox> m_Root;
		std::vector<std::shared_ptr<Wui::WuiLabel>> m_Lines;
		std::vector<std::unique_ptr<bool>> m_Toggles;
		std::vector<std::shared_ptr<Wui::WuiCheckbox>> m_Checkboxes;
		std::vector<bool> m_EnabledBeforePaint;
		struct SystemRow
		{
			Scene::FrameSystemTiming Timing;
			bool Sampled = false;
		};
		std::weak_ptr<Scene> m_DisplayedScene;
		std::vector<SystemRow> m_SystemRows;
	};

	class MemoryPanel final : public EditorPanel
	{
	public:
		const char* Id() const override { return "memory"; }
		const char* Title() const override { return "Memory Analyzer"; }
		void OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host) override;

	private:
		std::shared_ptr<Wui::WuiBox> m_Root;
		std::shared_ptr<Wui::WuiPlot> m_Trend;
		std::vector<std::shared_ptr<Wui::WuiLabel>> m_Lines;
		static constexpr size_t kTrendFrames = 600;
		float m_TrendHistory[kTrendFrames] = {};
		float m_TrendHistoryGpu[kTrendFrames] = {};
		size_t m_TrendCount = 0;
		size_t m_BuiltLines = 0;
	};

	class OperationsPanel final : public EditorPanel
	{
	public:
		const char* Id() const override { return "operations"; }
		const char* Title() const override { return "Operations"; }
		void OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host) override;

	private:
		std::shared_ptr<Wui::WuiBox> m_Root;
		std::shared_ptr<Wui::WuiScrollArea> m_Scroll;
		struct Source { uint64_t Last = 0; std::string Name; };
		std::map<const Wui::WuiContext*, Source> m_Sources;
		uint64_t m_NextWindow = 1;
		uint64_t m_NextSequence = 1;
		std::string m_Filter, m_Result;

	public:
		struct Entry { Wui::WuiOpRecord Record; std::string Window; };
		void Collect(Wui::WuiContext& context, const std::string& panel);
		void Forget(Wui::WuiContext& context);
		void Export(PanelHost& host);
	private:
		std::vector<Entry> m_Entries;
		std::vector<const Entry*> VisibleEntries();
	};
}
