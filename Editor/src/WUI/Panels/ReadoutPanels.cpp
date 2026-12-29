#include "wldpch.h"
#include <cstring>
#include "WUI/Panels/MaterialEditorPanel_DraftIO.h"
#include "World/WUI/WuiJson.h"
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
#include <unordered_map>
#include <string_view>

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

		constexpr float kOperationHeight = 20.0f;
		constexpr float kOperationPitch = kOperationHeight + 4.0f;

		void DrawOperationRows(Wui::WuiContext& ctx, const Wui::WuiRect& content, const std::vector<const OperationsPanel::Entry*>& records)
		{
			const auto visible = ctx.ClippedRect(content);
			if (visible.W <= 0.0f || visible.H <= 0.0f)
				return;
			const auto first = static_cast<size_t>(std::max(0.0f, visible.Y - content.Y) / kOperationPitch);
			for (size_t i = first; i < records.size(); ++i)
			{
				const float y = content.Y + static_cast<float>(i) * kOperationPitch;
				if (y >= visible.Y + visible.H)
					break;
				if (y + kOperationHeight <= visible.Y)
					continue;
				const auto& item = *records[records.size() - 1 - i];
				const auto& record = item.Record;
				const auto text = "[" + item.Window + "] " + Wui::TrFormat("panel.readouts.operations.record", "F{frame} [{category}] {action}",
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
		// A presented frame may contain zero or several fixed steps. Keep each
		// observed system's row until unregister, but measure only this frame.
		auto& rows = m_SystemRows;
		if (!scene || scene != m_DisplayedScene.lock())
		{
			rows.clear();
			m_DisplayedScene = scene;
		}
		if (scene)
		{
			const auto& samples = scene->GetFrameSystemTimings();
			rows.erase(std::remove_if(rows.begin(), rows.end(), [&](const SystemRow& row)
				{ return !scene->HasFrameSystem(row.Timing.Name); }), rows.end());
			std::unordered_map<std::string_view, size_t> byName;
			byName.reserve(rows.size() + samples.size());
			// The index refers to names owned by rows. Keep their storage stable.
			rows.reserve(rows.size() + samples.size());
			for (size_t i = 0; i < rows.size(); ++i)
			{
				byName.emplace(rows[i].Timing.Name, i);
				rows[i].Timing.Milliseconds = 0.0;
				rows[i].Sampled = false;
			}
			bool reorder = false;
			for (const auto& sample : samples)
			{
				const auto entry = byName.find(sample.Name);
				if (entry == byName.end())
				{
					if (!scene->HasFrameSystem(sample.Name))
						continue;
					rows.push_back({ sample, true });
					byName.emplace(rows.back().Timing.Name, rows.size() - 1);
					reorder = true;
					continue;
				}
				auto& row = rows[entry->second];
				reorder |= row.Timing.Phase != sample.Phase;
				row.Timing.Phase = sample.Phase;
				row.Timing.Owner = sample.Owner;
				row.Timing.ParallelSafe = sample.ParallelSafe;
				row.Timing.Milliseconds += sample.Milliseconds;
				row.Sampled = true;
			}
			if (reorder)
				std::stable_sort(rows.begin(), rows.end(), [](const SystemRow& left, const SystemRow& right)
					{ return left.Timing.Phase < right.Timing.Phase; });
		}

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
			if (rows.empty())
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
				const size_t requiredLines = rows.size() + 3;
				if (m_Lines.size() != requiredLines)
				{
					m_Root->Clear();
					m_Root->Invalidate();
					m_Lines.clear();
					m_Lines.reserve(requiredLines);
					m_Toggles.clear();
					m_Checkboxes.clear();
					m_EnabledBeforePaint.resize(rows.size());
					const size_t systemRows = rows.size();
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
							m_Checkboxes.push_back(check);
							m_Toggles.push_back(std::move(toggle));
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
					{ { "count", std::to_string(rows.size()) } });
				m_Lines[1]->Color = host.Theme().Text;

				double totalMs = 0.0;
				size_t disabledCount = 0;
				for (size_t i = 0; i < rows.size(); ++i)
				{
					const auto& timing = rows[i].Timing;
					totalMs += timing.Milliseconds;
					const bool enabled = scene->IsFrameSystemEnabled(timing.Name);
					if (!enabled) ++disabledCount;
					m_EnabledBeforePaint[i] = enabled;
					*m_Toggles[i] = enabled;
					m_Checkboxes[i]->SetId(Wui::HashId(("systems.enabled." + std::string(timing.Name)).c_str()));

					char elapsed[32];
					if (rows[i].Sampled)
						std::snprintf(elapsed, sizeof(elapsed), "%.3f", timing.Milliseconds);
					m_Lines[2 + i]->Text = Wui::TrFormat("panel.readouts.systems.timing",
						"[{phase}] {owner}: {name} ({thread}){disabled} - {time} ms",
						{ { "phase", ReadoutToken("panel.readouts.phase.", Gameplay::SystemPhaseName(timing.Phase)) },
						  { "owner", timing.Owner }, { "name", timing.Name },
						  { "thread", timing.ParallelSafe ? Wui::Tr("panel.readouts.systems.parallel", "Parallel")
							: Wui::Tr("panel.readouts.systems.main", "Main Thread") },
						  { "disabled", enabled ? "" : Wui::Tr("panel.readouts.systems.disabled", " (off)") },
						  { "time", rows[i].Sampled ? elapsed : "—" } });
					m_Lines[2 + i]->Color = host.Theme().Text;
				}

				char summaryBuffer[128];
				std::snprintf(summaryBuffer, sizeof(summaryBuffer), "%.3f", totalMs);
				m_Lines[2 + rows.size()]->Text = Wui::TrFormat("panel.readouts.systems.total",
					"Total Pipeline Time: {time} ms", { { "time", summaryBuffer } });
				m_Lines[2 + rows.size()]->Color = host.Theme().Success;

				{
					Wui::WuiAccessNode node;
					node.Id = Wui::HashId("systems.pipeline");
					node.Window = Wui::WuiAccessibility::Get().CurrentWindow();
					node.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
					node.Kind = "status";
					node.Label = "systems pipeline";
					node.Value = "count=" + std::to_string(rows.size()) +
						" disabled=" + std::to_string(disabledCount) +
						" totalMs=" + std::to_string(totalMs);
					node.Rect = { rect.X + 8.0f, rect.Y + 8.0f, rect.W - 16.0f, 16.0f };
					node.Interactive = false;
					Wui::WuiAccessibility::Get().Register(node);
				}
			}
		}

		LayoutReadout(ctx, rect, host.Theme(), m_Root, "systems.scroll", "systems.offset");
		if (rows.empty())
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
		// Retained checkboxes mutate their bound value during Paint. Compare to
		// this frame's read, never to a previous scene or a cached timing row.
		if (scene && scene == host.GetActiveScene())
		{
			for (size_t i = 0; i < rows.size() && i < m_Toggles.size(); ++i)
			{
				const auto& name = rows[i].Timing.Name;
				if (*m_Toggles[i] != m_EnabledBeforePaint[i])
					scene->SetFrameSystemEnabled(name, *m_Toggles[i]);
				if (const auto* live = Wui::WuiAccessibility::Get().Find(m_Checkboxes[i]->Id()))
				{
					auto node = *live;
					node.Label = name;
					node.Value = scene->IsFrameSystemEnabled(name) ? "true" : "false";
					Wui::WuiAccessibility::Get().Register(node);
				}
			}
		}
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

		static constexpr size_t kBaseLines = 7;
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
			float low = 0.f, high = 0.f;
			for (size_t i = 0; i < count; ++i)
			{
				const float heap = static_cast<float>(liveTrend[i] / (1024.0 * 1024.0));
				const float gpuMb = static_cast<float>(gpuTrend[i] / (1024.0 * 1024.0));
				m_TrendHistory[i] = heap;
				m_TrendHistoryGpu[i] = gpuMb;
				low = i ? std::min({ low, heap, gpuMb }) : std::min(heap, gpuMb);
				high = std::max({ high, heap, gpuMb });
			}
			m_Trend->Samples = m_TrendHistory;
			m_Trend->SampleCount = m_TrendCount;
			m_Trend->Samples2 = m_TrendHistoryGpu;
			m_Trend->SampleCount2 = m_TrendCount;
			const float range = std::max(1.f, (high - low) * 1.04f);
			m_Trend->MinValue = std::max(0.f, (low + high - range) * .5f);
			m_Trend->MaxValue = m_Trend->MinValue + range;
			m_Trend->WarnThreshold = -1.0f;
		}

		size_t cursor = 0;
		char buffer[192];

		std::snprintf(buffer, sizeof(buffer), "%s %.1f MiB (%s %.1f)   %s %llu",
			Wui::Tr("memory.heap", "Heap").c_str(),
			static_cast<double>(Profiling::MemoryTrack::HeapLiveBytes()) / (1024.0 * 1024.0),
			Wui::Tr("memory.peak", "peak").c_str(),
			static_cast<double>(Profiling::MemoryTrack::HeapPeakBytes()) / (1024.0 * 1024.0),
			Wui::Tr("memory.allocations", "Allocations").c_str(),
			static_cast<unsigned long long>(Profiling::MemoryTrack::LiveAllocationCount()));
		setLine(cursor++, buffer, normal);

		std::snprintf(buffer, sizeof(buffer), "%s %.1f MiB",
			Wui::Tr("memory.vram", "VRAM resident").c_str(),
			static_cast<double>(Profiling::MemoryTrack::GpuResidentBytes()) / (1024.0 * 1024.0));
		setLine(cursor++, buffer, normal);

		std::snprintf(buffer, sizeof(buffer), "%s",
			Wui::Tr("memory.curveLegend", "chart: green = heap, orange = VRAM").c_str());
		setLine(cursor++, buffer, muted);

		std::snprintf(buffer, sizeof(buffer), "%s  %.2f – %.2f MiB",
			Wui::Tr("memory.axis", "Vertical range").c_str(), m_Trend->MinValue, m_Trend->MaxValue);
		setLine(cursor++, buffer, muted);

		std::snprintf(buffer, sizeof(buffer), "-- %s (%zu) --",
			Wui::Tr("memory.section.pools", "Pools by allocator").c_str(), allocatorCount);
		setLine(cursor++, buffer, section);
		for (size_t i = 0; i < allocatorCount; ++i)
		{
			const auto& stat = allocators[i];
			std::snprintf(buffer, sizeof(buffer), "%.2f / %.1f MiB",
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
			std::snprintf(buffer, sizeof(buffer), "%.3f MiB  (%llu)",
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
			std::snprintf(buffer, sizeof(buffer), "%.2f MiB  (%llu)",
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
			node.Value = std::string(value) + " minMiB=" + std::to_string(m_Trend->MinValue) +
				" maxMiB=" + std::to_string(m_Trend->MaxValue);
			if (m_TrendCount)
				node.Value += " trendHeapMiB=" + std::to_string(m_TrendHistory[m_TrendCount - 1]) +
					" trendGpuMiB=" + std::to_string(m_TrendHistoryGpu[m_TrendCount - 1]);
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

	void OperationsPanel::Collect(Wui::WuiContext& context, const std::string& panel)
	{
		auto& source = m_Sources[&context];
		if (source.Name.empty())
			source.Name = panel.empty() ? "main" : "float-" + std::to_string(m_NextWindow++) + " / " + panel;
		const auto& records = context.Ops().Records();
		if (records.empty()) { source.Last = 0; return; }
		if (records.back().Seq == source.Last) return;
		if (records.back().Seq < source.Last) source.Last = 0;
		const auto first = std::upper_bound(records.begin(), records.end(), source.Last,
			[](uint64_t seq, const auto& record) { return seq < record.Seq; });
		for (auto it = first; it != records.end(); ++it)
		{
			m_Entries.push_back({*it, source.Name});
			m_Entries.back().Record.Seq = 0;
		}
		source.Last = records.back().Seq;
		std::stable_sort(m_Entries.begin(), m_Entries.end(), [](const Entry& a, const Entry& b) {
			return a.Record.TimeMs < b.Record.TimeMs;
		});
		if (m_Entries.size() > Wui::WuiOperationLog::MaxRecords)
			m_Entries.erase(m_Entries.begin(), m_Entries.end() - Wui::WuiOperationLog::MaxRecords);
	}

	void OperationsPanel::Forget(Wui::WuiContext& context)
	{
		Collect(context, {});
		m_Sources.erase(&context);
	}

	std::vector<const OperationsPanel::Entry*> OperationsPanel::VisibleEntries()
	{
		std::vector<const Entry*> rows;
		for (auto& entry : m_Entries)
		{
			// Assign only after every window's events have been merged, before filtering.
			if (!entry.Record.Seq) entry.Record.Seq = m_NextSequence++;
			if (m_Filter.empty() || entry.Window == m_Filter) rows.push_back(&entry);
		}
		return rows;
	}

	void OperationsPanel::Export(PanelHost& host)
	{
		using Json = Wui::JsonValue;
		const bool zh = Wui::GetLanguage().rfind("zh", 0) == 0;
		const auto path = std::filesystem::path(WLD_OUTPUT_DIR) / "wui-ops.json";
		std::error_code ec;
		const auto output = std::filesystem::absolute(path, ec);
		try
		{
			const auto rows = VisibleEntries();
			std::string data = "[";
			const auto quote = [](const std::string& text) { return Json::MakeString(text).Dump(); };
			for (const auto* item : rows)
			{
				const auto& op = item->Record;
				if (data.size() > 1) data += ',';
				// WUI records integer milliseconds. Preserve them and the original
				// sequence through export, even when two windows alternate quickly.
				data += R"({"seq":)" + std::to_string(op.Seq)
					+ R"(,"frame":)" + std::to_string(op.Frame)
					+ R"(,"time":)" + std::to_string(static_cast<uint64_t>(op.TimeMs))
					+ R"(,"window":)" + quote(item->Window)
					+ R"(,"category":)" + quote(op.Category)
					+ R"(,"action":)" + quote(op.Action)
					+ R"(,"target":)" + quote(op.Target)
					+ R"(,"detail":)" + quote(op.Detail) + "}";
			}
			data += ']';
			const auto perms = std::filesystem::status(path, ec).permissions();
			using Perms = std::filesystem::perms;
			if (!ec && (perms & (Perms::owner_write | Perms::group_write | Perms::others_write)) == Perms::none)
				throw std::runtime_error(zh ? "输出文件为只读，请取消只读后重试。" : "The output file is read-only.");
			std::string error;
			if (!AssetDraftIO::Write(path, data, error))
				throw std::runtime_error(error);
			m_Result = (zh ? "已导出 " : "Exported ") + std::to_string(rows.size()) + " · " + output.u8string();
			WLD_CORE_INFO("{}", m_Result);
		}
		catch (const std::exception& error)
		{
			m_Result = (zh ? "导出失败 " : "Export failed ") + output.u8string() + " · " + error.what();
			WLD_CORE_WARN("{}", m_Result);
		}
		host.Notify(m_Result);
	}

	void OperationsPanel::OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host)
	{
		if (!m_Root)
		{
			m_Root = std::make_shared<Wui::WuiBox>();
			m_Root->Direction = Wui::WuiDirection::Column;
			m_Scroll = std::make_shared<Wui::WuiScrollArea>();
			m_Scroll->Child = std::make_shared<Wui::WuiSpacer>();
			m_Root->Add(m_Scroll, { 0, 1e30f, 0, 1e30f, 1 });
		}
		const auto& theme = host.Theme();
		const bool zh = Wui::GetLanguage().rfind("zh", 0) == 0;
		std::vector<std::string> names {zh ? "所有窗口" : "All windows"};
		for (const auto& entry : m_Entries)
			if (std::find(names.begin(), names.end(), entry.Window) == names.end()) names.push_back(entry.Window);
		if (!m_Filter.empty() && std::find(names.begin(), names.end(), m_Filter) == names.end())
			names.push_back(m_Filter);
		int index = m_Filter.empty() ? 0 : static_cast<int>(std::find(names.begin(), names.end(), m_Filter) - names.begin());
		const float x = rect.X + 8, y = rect.Y + 8, w = std::max(0.0f, rect.W - 16);
		const bool narrow = w < 320;
		const float buttons = narrow ? y + 28 : y;
		const float right = narrow ? x : x + w - 152;
		if (Wui::Combo(ctx, Wui::HashId("operations.window"), {x, y, narrow ? w : w - 160, 24}, "", names, index, theme))
			m_Filter = index == 0 ? std::string{} : names.at(index);
		const float buttonWidth = narrow ? std::max(0.0f, (w - 8) * .5f) : 72.0f;
		if (Wui::Button(ctx, Wui::HashId("operations.export"), {right, buttons, buttonWidth, 24}, zh ? "导出" : "Export", theme))
			Export(host);
		if (Wui::Button(ctx, Wui::HashId("operations.clear"), {right + buttonWidth + 8, buttons, buttonWidth, 24},
			Wui::Tr("panel.readouts.operations.clear", "Clear"), theme))
		{
			m_Entries.erase(std::remove_if(m_Entries.begin(), m_Entries.end(), [&](const Entry& entry) {
				return m_Filter.empty() || entry.Window == m_Filter;
			}), m_Entries.end());
			m_Result.clear();
			ctx.RecordOp("ops", "clear", m_Filter, "");
		}
		const auto rows = VisibleEntries();
		const auto count = std::to_string(rows.size()) + (zh ? " 条 · 最近 " : " entries · latest ") +
			std::to_string(Wui::WuiOperationLog::MaxRecords);
		const Wui::WuiRect status {x, buttons + 28, w, 20};
		Wui::LiteralLabel(ctx, status, count, theme.TextMuted, theme.FontSizeSmall);
		const float resultHeight = m_Result.empty() ? 0.0f : 40.0f;
		if (resultHeight) Wui::LabelWrapped(ctx, {x, status.Y + 20}, m_Result, w, theme.Text, theme.FontSizeSmall, theme, 2);
		Wui::WuiAccessNode node;
		node.Id = Wui::HashId("operations.summary");
		node.Window = Wui::WuiAccessibility::Get().CurrentWindow();
		node.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
		node.Kind = "status";
		node.Rect = status;
		node.Label = count;
		node.Value = names[index] + " · " + m_Result;
		node.Interactive = false;
		Wui::WuiAccessibility::Get().Register(node);
		const float top = status.Y + 24 + resultHeight;
		m_Scroll->ContentHeight = static_cast<float>(rows.size()) * kOperationPitch + 8.0f;
		Wui::LayoutWidgetTree(m_Root, {x, top, w, std::max(0.0f, rect.Y + rect.H - top - 8)});
		Wui::WuiPaintContext paint(ctx);
		m_Root->Paint(paint);
		Wui::ClipScope clip(ctx, m_Scroll->Rect());
		DrawOperationRows(ctx, m_Scroll->Child->Rect(), rows);
	}
}
