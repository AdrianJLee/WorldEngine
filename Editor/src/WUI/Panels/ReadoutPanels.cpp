#include "wldpch.h"
#include <cstring>
#include "WUI/Panels/ReadoutPanels.h"

#include "World/Profiling/MemoryTrack.h"
#include "World/Profiling/Telemetry.h"
#include "World/Renderer/Renderer2D.h"
#include "World/Renderer/Renderer3D.h"
#include "World/WUI/WuiWidget.h"
#include "World/WUI/WuiAccessibility.h"
#include "World/WUI/WuiLocalization.h"
#include "World/WUI/WuiWidgets.h"
#include "World/WUI/Widgets/WuiChrome.h"
#include <algorithm>

namespace World
{
	namespace
	{
		void FitReadout(Wui::WuiContext& ctx, Wui::WuiLabel& label, float right)
		{
			const auto& bounds = label.Rect();
			const float width = std::max(0.0f, right - bounds.X);
			const auto visible = ctx.ClippedRect({ bounds.X, bounds.Y, width, bounds.H });
			if (visible.W <= 0.0f || visible.H <= 0.0f)
				return;
			const std::string shown = Wui::EllipsizeMiddleToWidth(ctx, label.Text, width, label.FontSize);
			if (shown != label.Text && ctx.IsHovered(visible))
				ctx.SetTooltip(label.Text);
			label.Text = shown;
		}

		void LayoutReadout(Wui::WuiContext& ctx, const Wui::WuiRect& rect, const Wui::WuiTheme& theme,
			const std::shared_ptr<Wui::WuiBox>& root, const char* scrollId, const char* offsetId)
		{
			const Wui::WuiRect view { rect.X + theme.Pad, rect.Y + theme.Pad,
				std::max(0.0f, rect.W - theme.Pad * 2.0f), std::max(0.0f, rect.H - theme.Pad * 2.0f) };
			const bool rebuild = root->IsDirty();
			const float height = std::max(view.H, root->Measure({}).Height);
			// Measure clears the dirty flag even when newly added rows still need arranging.
			if (rebuild)
				root->Invalidate();
			auto& scroll = ctx.Persist<float>(Wui::HashId(offsetId), 0.0f);
			Wui::BeginScrollArea(ctx, view, height, scroll, theme, Wui::HashId(scrollId));
			Wui::LayoutWidgetTree(root, { view.X, view.Y - scroll, view.W, height });
		}

		std::string ReadoutToken(const char* prefix, const std::string& token)
		{
			const std::string key = prefix + token;
			return Wui::HasLocalizationKey(key) ? Wui::Tr(key, token) : token;
		}

		constexpr float kOperationHeight = 16.0f;
		constexpr float kOperationPitch = kOperationHeight + 1.0f;

		void DrawOperationRows(Wui::WuiContext& ctx, const Wui::WuiRect& content)
		{
			const auto visible = ctx.ClippedRect(content);
			if (visible.W <= 0.0f || visible.H <= 0.0f)
				return;
			const auto& records = ctx.Ops().Records();
			const auto first = static_cast<size_t>(std::max(0.0f, visible.Y - content.Y) / kOperationPitch);
			for (size_t i = first; i < records.size(); ++i)
			{
				const float y = content.Y + static_cast<float>(i) * kOperationPitch;
				if (y >= visible.Y + visible.H)
					break;
				if (y + kOperationHeight <= visible.Y)
					continue;
				const auto& record = records[records.size() - 1 - i];
				const auto text = Wui::TrFormat("panel.readouts.operations.record", "F{frame} [{category}] {action}",
					{ { "frame", std::to_string(record.Frame) },
					  { "category", ReadoutToken("panel.readouts.category.", record.Category) },
					  { "action", ReadoutToken("panel.readouts.action.", record.Action) } })
					+ (record.Target.empty() ? "" : " " + record.Target) + (record.Detail.empty() ? "" : " " + record.Detail);
				Wui::LiteralLabel(ctx, { content.X, y, content.W, kOperationHeight }, text, Wui::CurrentTheme().Text, 12.0f);
			}
		}
	}

	void SystemsPanel::OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host)
	{
		const Ref<Scene> scene = host.GetActiveScene();

		if (!m_Root)
		{
			m_Root = std::make_shared<Wui::WuiBox>();
			m_Root->Direction = Wui::WuiDirection::Column;
			m_Root->Gap = 2;
		}

		if (!scene)
		{
			if (m_Lines.size() != 1)
			{
				m_Root->Clear();
				m_Root->Invalidate();
				m_Lines.clear();
				auto label = std::make_shared<Wui::WuiLabel>();
				label->FontSize = 14;
				m_Root->Add(label);
				m_Lines.push_back(label);
			}
			m_Lines[0]->Text = Wui::Tr("panel.readouts.systems.no_scene", "No active scene.");
			m_Lines[0]->Color = host.Theme().TextMuted;
		}
		else
		{
			const auto& timings = scene->GetFrameSystemTimings();
			if (timings.empty())
			{
				if (m_Lines.size() != 2)
				{
					m_Root->Clear();
					m_Root->Invalidate();
					m_Lines.clear();
					for (int i = 0; i < 2; ++i)
					{
						auto label = std::make_shared<Wui::WuiLabel>();
						label->FontSize = 14;
						m_Root->Add(label);
						m_Lines.push_back(label);
					}
				}
				m_Lines[0]->Text = Wui::Tr("panel.readouts.systems.title", "Systems Pipeline:");
				m_Lines[0]->Color = host.Theme().TextMuted;
				m_Lines[1]->Text = Wui::Tr("panel.readouts.systems.no_timings", "No system timings available (idle or unsimulated).");
				m_Lines[1]->Color = host.Theme().TextMuted;
			}
			else
			{
				const size_t requiredLines = timings.size() + 3;
				if (m_Lines.size() != requiredLines)
				{
					m_Root->Clear();
					m_Root->Invalidate();
					m_Lines.clear();
					m_Lines.reserve(requiredLines);
					m_Toggles.clear();
					m_ToggleNames.clear();
					m_Rows.clear();
					const size_t systemRows = timings.size();
					for (size_t i = 0; i < requiredLines; ++i)
					{
						if (i >= 2 && i < 2 + systemRows)
						{
							auto rowBox = std::make_shared<Wui::WuiBox>();
							rowBox->Direction = Wui::WuiDirection::Row;
							rowBox->Gap = 6;
							auto toggle = std::make_unique<bool>(true);
							auto check = std::make_shared<Wui::WuiCheckbox>();
							check->Value = toggle.get();
							constexpr float rowHeight = 22.0f;
							rowBox->Add(check, { 0, 1e30f, 0, rowHeight });
							auto label = std::make_shared<Wui::WuiLabel>();
							label->FontSize = 14;
							rowBox->Add(label, { 0, 1e30f, 0, rowHeight, 1 });
							m_Root->Add(rowBox);
							m_Rows.push_back(rowBox);
							m_Toggles.push_back(std::move(toggle));
							m_ToggleNames.emplace_back();
							m_Lines.push_back(label);
						}
						else
						{
							auto label = std::make_shared<Wui::WuiLabel>();
							label->FontSize = 14;
							m_Root->Add(label);
							m_Lines.push_back(label);
						}
					}
				}

				m_Lines[0]->Text = Wui::Tr("panel.readouts.systems.title", "Systems Pipeline:");
				m_Lines[0]->Color = host.Theme().TextMuted;

				m_Lines[1]->Text = Wui::TrFormat("panel.readouts.systems.count", "Systems Count: {count}",
					{ { "count", std::to_string(timings.size()) } });
				m_Lines[1]->Color = host.Theme().Text;

				double totalMs = 0.0;
				size_t disabledCount = 0;
				for (size_t i = 0; i < timings.size(); ++i)
				{
					const auto& timing = timings[i];
					totalMs += timing.Milliseconds;
					if (!timing.Enabled)
						++disabledCount;

					if (i < m_Toggles.size() && scene && m_Toggles[i])
					{
						if (m_ToggleNames[i] != timing.Name)
						{
							m_ToggleNames[i] = timing.Name;
							*m_Toggles[i] = scene->IsFrameSystemEnabled(timing.Name);
						}
						else if (*m_Toggles[i] != scene->IsFrameSystemEnabled(timing.Name))
						{
							scene->SetFrameSystemEnabled(timing.Name, *m_Toggles[i]);
						}
					}

					char elapsed[32];
					std::snprintf(elapsed, sizeof(elapsed), "%.3f", timing.Milliseconds);
					m_Lines[2 + i]->Text = Wui::TrFormat("panel.readouts.systems.timing",
						"[{phase}] {owner}: {name} ({thread}){disabled} - {time} ms",
						{ { "phase", ReadoutToken("panel.readouts.phase.", Gameplay::SystemPhaseName(timing.Phase)) },
						  { "owner", timing.Owner }, { "name", timing.Name },
						  { "thread", timing.ParallelSafe ? Wui::Tr("panel.readouts.systems.parallel", "Parallel")
							: Wui::Tr("panel.readouts.systems.main", "Main Thread") },
						  { "disabled", timing.Enabled ? "" : Wui::Tr("panel.readouts.systems.disabled", " (off)") },
						  { "time", elapsed } });
					m_Lines[2 + i]->Color = host.Theme().Text;
				}

				char summaryBuffer[128];
				std::snprintf(summaryBuffer, sizeof(summaryBuffer), "%.3f", totalMs);
				m_Lines[2 + timings.size()]->Text = Wui::TrFormat("panel.readouts.systems.total",
					"Total Pipeline Time: {time} ms", { { "time", summaryBuffer } });
				m_Lines[2 + timings.size()]->Color = host.Theme().Success;

				{
					Wui::WuiAccessNode node;
					node.Id = Wui::HashId("systems.pipeline");
					node.Window = Wui::WuiAccessibility::Get().CurrentWindow();
					node.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
					node.Kind = "status";
					node.Label = "systems pipeline";
					node.Value = "count=" + std::to_string(timings.size()) +
						" disabled=" + std::to_string(disabledCount) +
						" totalMs=" + std::to_string(totalMs);
					node.Rect = { rect.X + 8.0f, rect.Y + 8.0f, rect.W - 16.0f, 16.0f };
					node.Interactive = false;
					Wui::WuiAccessibility::Get().Register(node);
				}
			}
		}

		LayoutReadout(ctx, rect, host.Theme(), m_Root, "systems.scroll", "systems.offset");
		if (!scene || scene->GetFrameSystemTimings().empty())
		{
			const auto& status = m_Lines.back();
			Wui::WuiAccessNode node;
			node.Id = Wui::HashId("systems.pipeline");
			node.Kind = "status";
			node.Label = Wui::Tr("panel.systems", "Systems Pipeline");
			node.Value = status->Text;
			node.Rect = ctx.ClippedRect(status->Rect());
			node.Interactive = false;
			Wui::WuiAccessibility::Get().Register(node);
		}
		for (const auto& line : m_Lines)
			FitReadout(ctx, *line, rect.X + rect.W - host.Theme().Pad);
		Wui::WuiPaintContext paint(ctx);
		m_Root->Paint(paint);
		Wui::EndScrollArea(ctx);
	}

	void MemoryPanel::OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host)
	{
		Profiling::MemoryTrack::AllocatorStat allocators[Profiling::MemoryTrack::kMaxAllocators];
		const size_t allocatorCount =
			Profiling::MemoryTrack::CollectAllocators(allocators, Profiling::MemoryTrack::kMaxAllocators);

		Profiling::MemoryTrack::TagStat tags[Profiling::MemoryTrack::kMaxTags];
		const size_t tagCount = Profiling::MemoryTrack::CollectTags(tags, Profiling::MemoryTrack::kMaxTags);

		Profiling::MemoryTrack::GpuOwnerStat gpu[Profiling::MemoryTrack::kMaxGpuOwners];
		const size_t gpuCount = Profiling::MemoryTrack::CollectGpuOwners(gpu, Profiling::MemoryTrack::kMaxGpuOwners);

		static constexpr size_t kBaseLines = 6;
		const size_t requiredLines = kBaseLines + allocatorCount + tagCount + gpuCount;

		if (!m_Root)
		{
			m_Root = std::make_shared<Wui::WuiBox>();
			m_Root->Direction = Wui::WuiDirection::Column;
			m_Root->Gap = 2;

			m_Trend = std::make_shared<Wui::WuiPlot>();
			m_Trend->Style = Wui::WuiPlot::Kind::Line;
			m_Trend->LineColor = { 0.55f, 0.85f, 0.55f, 1.0f };
			m_Trend->FillColor = { 0.55f, 0.85f, 0.55f, 0.16f };
			m_Trend->LineColor2 = { 1.0f, 0.72f, 0.35f, 1.0f };
			m_Trend->FillSecond = false;
			m_Trend->MinHeight = 96.0f;
			m_Root->Add(m_Trend);
		}

		if (m_Lines.size() != requiredLines)
		{
			m_Root->Invalidate();
			m_Root->Clear();
			m_Lines.clear();
			m_Root->Add(m_Trend);
			for (size_t i = 0; i < requiredLines; ++i)
			{
				auto label = std::make_shared<Wui::WuiLabel>();
				label->FontSize = 13;
				m_Root->Add(label);
				m_Lines.push_back(label);
			}
			m_BuiltLines = requiredLines;
		}

		const auto setLine = [this](size_t index, const char* text, const Wui::WuiColor& color)
		{
			if (index >= m_Lines.size())
				return;
			m_Lines[index]->Text = text;
			m_Lines[index]->Color = color;
		};

		const auto& normal = host.Theme().Text;
		const auto& muted = host.Theme().TextMuted;
		const auto& section = host.Theme().Accent;

		{
			uint64_t liveTrend[MemoryPanel::kTrendFrames] = {};
			uint64_t gpuTrend[MemoryPanel::kTrendFrames] = {};
			const size_t count = Profiling::MemoryTrack::CollectTrend(
				liveTrend, gpuTrend, MemoryPanel::kTrendFrames);
			m_TrendCount = count;
			float peakMb = 0.0f;
			for (size_t i = 0; i < count; ++i)
			{
				const float mb = static_cast<float>(static_cast<double>(liveTrend[i]) / (1024.0 * 1024.0));
				m_TrendHistory[i] = mb;
				if (mb > peakMb)
					peakMb = mb;
				m_TrendHistoryGpu[i] = static_cast<float>(static_cast<double>(gpuTrend[i]) / (1024.0 * 1024.0));
			}
			m_Trend->Samples = m_TrendHistory;
			m_Trend->SampleCount = m_TrendCount;
			m_Trend->Samples2 = m_TrendHistoryGpu;
			m_Trend->SampleCount2 = m_TrendCount;
			for (size_t i = 0; i < count; ++i)
				if (m_TrendHistoryGpu[i] > peakMb)
					peakMb = m_TrendHistoryGpu[i];
			float minMb = peakMb;
			for (size_t i = 0; i < count; ++i)
				if (m_TrendHistory[i] < minMb)
					minMb = m_TrendHistory[i];
			if (count == 0 || peakMb - minMb < 0.05f)
			{
				minMb = peakMb > 0.5f ? (peakMb - 0.5f) : 0.0f;
				peakMb = minMb + 1.0f;
			}
			m_Trend->MinValue = (minMb > 0.0f) ? (minMb * 0.98f) : 0.0f;
			m_Trend->MaxValue = peakMb * 1.02f;
			m_Trend->WarnThreshold = -1.0f;
		}

		size_t cursor = 0;
		char buffer[192];

		std::snprintf(buffer, sizeof(buffer), "%s %.1f MB (%s %.1f)   %s %llu",
			Wui::Tr("memory.heap", "Heap").c_str(),
			static_cast<double>(Profiling::MemoryTrack::HeapLiveBytes()) / (1024.0 * 1024.0),
			Wui::Tr("memory.peak", "peak").c_str(),
			static_cast<double>(Profiling::MemoryTrack::HeapPeakBytes()) / (1024.0 * 1024.0),
			Wui::Tr("memory.allocations", "Allocations").c_str(),
			static_cast<unsigned long long>(Profiling::MemoryTrack::LiveAllocationCount()));
		setLine(cursor++, buffer, normal);

		std::snprintf(buffer, sizeof(buffer), "%s %.1f MB",
			Wui::Tr("memory.vram", "VRAM resident").c_str(),
			static_cast<double>(Profiling::MemoryTrack::GpuResidentBytes()) / (1024.0 * 1024.0));
		setLine(cursor++, buffer, normal);

		std::snprintf(buffer, sizeof(buffer), "%s",
			Wui::Tr("memory.curveLegend", "chart: green = heap, orange = VRAM").c_str());
		setLine(cursor++, buffer, muted);

		std::snprintf(buffer, sizeof(buffer), "-- %s (%zu) --",
			Wui::Tr("memory.section.pools", "Pools by allocator").c_str(), allocatorCount);
		setLine(cursor++, buffer, section);
		for (size_t i = 0; i < allocatorCount; ++i)
		{
			const auto& stat = allocators[i];
			std::snprintf(buffer, sizeof(buffer), "%.2f / %.1f MB",
				static_cast<double>(stat.UsedBytes) / (1024.0 * 1024.0),
				static_cast<double>(stat.TotalReserved) / (1024.0 * 1024.0));
			setLine(cursor++, (std::string(stat.Name ? stat.Name : "?") + "  " + buffer).c_str(), normal);
		}

		std::snprintf(buffer, sizeof(buffer), "-- %s (%zu) --",
			Wui::Tr("memory.section.tags", "Heap by subsystem").c_str(), tagCount);
		setLine(cursor++, buffer, section);
		for (size_t i = 0; i < tagCount; ++i)
		{
			const auto& stat = tags[i];
			std::snprintf(buffer, sizeof(buffer), "%.3f MB  (%llu)",
				static_cast<double>(stat.LiveBytes) / (1024.0 * 1024.0),
				static_cast<unsigned long long>(stat.LiveCount));
			setLine(cursor++, (std::string(stat.Name ? stat.Name : "?") + "  " + buffer).c_str(), stat.LiveBytes > 0 ? normal : muted);
		}

		std::snprintf(buffer, sizeof(buffer), "-- %s (%zu) --",
			Wui::Tr("memory.section.gpu", "VRAM by owner").c_str(), gpuCount);
		setLine(cursor++, buffer, section);
		for (size_t i = 0; i < gpuCount; ++i)
		{
			const auto& stat = gpu[i];
			std::snprintf(buffer, sizeof(buffer), "%.2f MB  (%llu)",
				static_cast<double>(stat.Bytes) / (1024.0 * 1024.0),
				static_cast<unsigned long long>(stat.LiveCount));
			setLine(cursor++, (std::string(stat.Name ? stat.Name : "?") + "  " + buffer).c_str(), normal);
		}

		{
			char value[256];
			std::snprintf(value, sizeof(value),
				"trendFrames=%llu heapLive=%llu heapPeak=%llu liveAllocs=%llu pools=%llu gpuResident=%llu untrackedFrees=%llu",
				static_cast<unsigned long long>(m_TrendCount),
				static_cast<unsigned long long>(Profiling::MemoryTrack::HeapLiveBytes()),
				static_cast<unsigned long long>(Profiling::MemoryTrack::HeapPeakBytes()),
				static_cast<unsigned long long>(Profiling::MemoryTrack::LiveAllocationCount()),
				static_cast<unsigned long long>(Profiling::MemoryTrack::PoolUsedBytes()),
				static_cast<unsigned long long>(Profiling::MemoryTrack::GpuResidentBytes()),
				static_cast<unsigned long long>(Profiling::MemoryTrack::UnknownFrees()));
			Wui::WuiAccessNode node;
			node.Id = Wui::HashId("memory.summary");
			node.Window = Wui::WuiAccessibility::Get().CurrentWindow();
			node.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
			node.Kind = "status";
			node.Label = "memory summary";
			node.Value = value;
			node.Rect = { rect.X + 8.0f, rect.Y + 8.0f, rect.W - 16.0f, 16.0f };
			node.Interactive = false;
			Wui::WuiAccessibility::Get().Register(node);
		}

		LayoutReadout(ctx, rect, host.Theme(), m_Root, "memory.scroll", "memory.offset");
		for (const auto& line : m_Lines)
			FitReadout(ctx, *line, rect.X + rect.W - host.Theme().Pad);
		Wui::WuiPaintContext paint(ctx);
		m_Root->Paint(paint);
		Wui::EndScrollArea(ctx);
	}

	void OperationsPanel::OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost&)
	{
		if (!m_Root)
		{
			m_Root = std::make_shared<Wui::WuiBox>();
			m_Root->Direction = Wui::WuiDirection::Column;
			m_Root->Gap = 4;
			m_Scroll = std::make_shared<Wui::WuiScrollArea>();
			// Reserve the full scrollable extent without retaining a widget per record.
			m_Scroll->Child = std::make_shared<Wui::WuiSpacer>();
			m_Root->Add(m_Scroll, { 0, 1e30f, 0, 1e30f, 1 });

			auto clear = std::make_shared<Wui::WuiButton>();
			m_Root->Add(clear);
		}
		auto clear = std::static_pointer_cast<Wui::WuiButton>(m_Root->Children().back().Widget);
		clear->Label = Wui::Tr("panel.readouts.operations.clear", "Clear");
		clear->OnClick = [&ctx] { ctx.Ops().Clear(); ctx.RecordOp("ops", "clear", "", ""); };

		m_Scroll->ContentHeight = static_cast<float>(ctx.Ops().Count()) * kOperationPitch + 8.0f;

		Wui::LayoutWidgetTree(m_Root, { rect.X + 8, rect.Y + 8, rect.W - 16, rect.H - 16 });
		Wui::WuiPaintContext paint(ctx);
		m_Root->Paint(paint);
		// Paint has applied this frame's wheel and arranged the child at the new offset.
		Wui::ClipScope clip(ctx, m_Scroll->Rect());
		DrawOperationRows(ctx, m_Scroll->Child->Rect());
	}
}
