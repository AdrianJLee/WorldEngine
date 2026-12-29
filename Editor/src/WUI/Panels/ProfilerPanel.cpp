#include "wldpch.h"
#include "WUI/Panels/ProfilerPanel.h"

#include "World/Profiling/MemoryTrack.h"
#include "World/Renderer/Renderer2D.h"
#include "World/Renderer/Renderer3D.h"
#include "World/Profiling/Telemetry.h"
#include "World/Scene/Scene.h"
#include "World/WUI/WuiAccessibility.h"
#include "World/WUI/WuiLocalization.h"
#include "World/WUI/WuiWidget.h"

#include <cstdio>

namespace World
{
	namespace
	{
		//
		constexpr int kLineCount = 15;
	}

	void ProfilerPanel::OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host)
	{
		const Wui::WuiTheme& theme = host.Theme();
		const Profiling::Telemetry::StatsSnapshot snapshot = Profiling::Telemetry::GetStats();

		if (!m_Root)
		{
			m_Root = std::make_shared<Wui::WuiBox>();
			m_Root->Direction = Wui::WuiDirection::Column;
			m_Root->Gap = 4;

			m_Plot = std::make_shared<Wui::WuiPlot>();
			m_Plot->Style = Wui::WuiPlot::Kind::Line;
			m_Plot->LineColor = theme.Info;
			m_Plot->FillColor = { theme.Info.R, theme.Info.G, theme.Info.B, 0.16f };
			m_Plot->ThresholdColor = theme.Danger;
			m_Root->Add(m_Plot, { 0, 1e30f, 0, 120, 0 });

			for (int i = 0; i < kLineCount; ++i)
			{
				auto label = std::make_shared<Wui::WuiLabel>();
				label->FontSize = 13;
				m_Root->Add(label);
				m_Lines.push_back(label);
			}
		}

		m_HistoryCount = Profiling::Telemetry::CollectFrameHistory(m_History, kHistoryFrames);
		m_Plot->Samples = m_History;
		m_Plot->SampleCount = m_HistoryCount;
		m_Plot->MinValue = 0.0f;
		m_Plot->MaxValue = 100.0f;
		m_Plot->WarnThreshold = snapshot.Frame.JankThresholdMs > 0.0f
			? snapshot.Frame.JankThresholdMs : -1.0f;

		{
			uint32_t guide = 0;
			if (snapshot.Frame.P50Ms > 0.0f)
				m_Plot->Guides[guide++] = { snapshot.Frame.P50Ms, { theme.Success.R, theme.Success.G, theme.Success.B, 0.55f } };
			if (snapshot.Frame.P95Ms > 0.0f)
				m_Plot->Guides[guide++] = { snapshot.Frame.P95Ms, { theme.Warning.R, theme.Warning.G, theme.Warning.B, 0.55f } };
			if (snapshot.Frame.P99Ms > 0.0f)
				m_Plot->Guides[guide++] = { snapshot.Frame.P99Ms, { theme.Danger.R, theme.Danger.G, theme.Danger.B, 0.55f } };
			m_Plot->GuideCount = guide;
		}

		const auto setLine = [this](int index, const char* text, const Wui::WuiColor& color)
		{
			m_Lines[index]->Text = text;
			m_Lines[index]->Color = color;
		};
		const Wui::WuiColor normal = theme.Text;
		const Wui::WuiColor muted = theme.TextMuted;
		const Wui::WuiColor good = theme.Success;
		const Wui::WuiColor head = theme.Accent;

		char buffer[200];

		const auto section = [&](int index, const char* key, const char* fallback)
		{
			std::snprintf(buffer, sizeof(buffer), "-- %s --", Wui::Tr(key, fallback).c_str());
			setLine(index, buffer, head);
		};

		{
			const double gpuMs = Renderer3D::GetSceneStatistics().GpuMilliseconds;
			if (gpuMs > 0.0)
				std::snprintf(buffer, sizeof(buffer), "%s %llu      %.2f ms      GPU %.2f ms",
					Wui::Tr("profiler.frame", "Frame").c_str(),
					static_cast<unsigned long long>(snapshot.FrameIndex),
					snapshot.Frame.LastMs, gpuMs);
			else
				std::snprintf(buffer, sizeof(buffer), "%s %llu      %.2f ms      GPU %s",
					Wui::Tr("profiler.frame", "Frame").c_str(),
					static_cast<unsigned long long>(snapshot.FrameIndex),
					snapshot.Frame.LastMs, Wui::Tr("profiler.notMeasured", "not measured").c_str());
			setLine(0, buffer, normal);

			std::snprintf(buffer, sizeof(buffer), "%.1f FPS  ·  %s %zu %s", snapshot.Frame.EmaFps,
				Wui::Tr("profiler.chart", "Chart: latest").c_str(), m_HistoryCount,
				Wui::Tr("profiler.frames", "frames").c_str());
			setLine(1, buffer, normal);

			std::snprintf(buffer, sizeof(buffer), "%s  ·  %u %s",
				Wui::Tr("profiler.cumulative", "Cumulative percentiles").c_str(),
				snapshot.Frame.SampleCount, Wui::Tr("profiler.samples", "samples").c_str());
			setLine(2, buffer, muted);
			if (snapshot.Frame.P50Ms >= 0.f)
				std::snprintf(buffer, sizeof(buffer), "P50 %.1f   P95 %.1f   P99 %.1f   Max %.1f ms",
					snapshot.Frame.P50Ms, snapshot.Frame.P95Ms, snapshot.Frame.P99Ms, snapshot.Frame.MaxMs);
			else
				std::snprintf(buffer, sizeof(buffer), "%s", Wui::Tr("profiler.thresholdPending", "baseline not ready").c_str());
			setLine(3, buffer, normal);

			if (snapshot.Frame.JankThresholdMs > 0.0f)
				std::snprintf(buffer, sizeof(buffer), "%u %s over %.1f ms (2x typical)",
					snapshot.Frame.JankCount, Wui::Tr("profiler.jankFrames", "slow frames").c_str(),
					snapshot.Frame.JankThresholdMs);
			else
				std::snprintf(buffer, sizeof(buffer), "%u %s (%s)",
					snapshot.Frame.JankCount, Wui::Tr("profiler.jankFrames", "slow frames").c_str(),
					Wui::Tr("profiler.thresholdPending", "baseline not ready").c_str());
			setLine(4, buffer, snapshot.Frame.JankCount > 0
				? theme.Warning : good);
		}

		section(5, "profiler.section.render", "RENDER");
		{
			const Renderer3D::SceneStatistics scene = Renderer3D::GetSceneStatistics();
			const Renderer3D::Statistics r3 = Renderer3D::GetStats();

			std::snprintf(buffer, sizeof(buffer), "%s %u      %s %u",
				Wui::Tr("profiler.draws", "Draws").c_str(), scene.DrawCalls,
				Wui::Tr("profiler.triangles", "Triangles").c_str(), scene.Triangles);
			setLine(6, buffer, normal);

			std::snprintf(buffer, sizeof(buffer), "%u of %u %s      %s %u",
				scene.Submitted, scene.Objects, Wui::Tr("profiler.visible", "visible").c_str(),
				Wui::Tr("profiler.culled", "Culled").c_str(), scene.Culled);
			setLine(7, buffer, normal);

			std::snprintf(buffer, sizeof(buffer), "%s %u of %u      %s %.2f ms",
				Wui::Tr("profiler.lights", "Lights").c_str(), r3.Lights, r3.MaxLights,
				Wui::Tr("profiler.shadow", "Shadow").c_str(), r3.ShadowPassMilliseconds);
			const bool overflow = r3.DroppedLights > 0 || scene.DroppedObjects > 0;
			setLine(8, buffer, overflow ? theme.Warning : normal);
		}

		section(9, "profiler.section.memory", "MEMORY");
		std::snprintf(buffer, sizeof(buffer), "%s %.1f MB (%s %.1f)      %s %llu",
			Wui::Tr("profiler.heap", "Heap").c_str(),
			static_cast<double>(snapshot.Memory.CpuTotalBytes) / (1024.0 * 1024.0),
			Wui::Tr("profiler.peak", "peak").c_str(),
			static_cast<double>(snapshot.Memory.CpuPeakBytes) / (1024.0 * 1024.0),
			Wui::Tr("profiler.allocations", "Allocations").c_str(),
			static_cast<unsigned long long>(Profiling::MemoryTrack::LiveAllocationCount()));
		setLine(10, buffer, normal);
		std::snprintf(buffer, sizeof(buffer), "%s %.1f MB      %s %.1f MB",
			Wui::Tr("profiler.vram", "VRAM").c_str(),
			static_cast<double>(snapshot.Memory.GpuResidentBytes) / (1024.0 * 1024.0),
			Wui::Tr("profiler.pools", "Pools").c_str(),
			static_cast<double>(Profiling::MemoryTrack::PoolUsedBytes()) / (1024.0 * 1024.0));
		setLine(11, buffer, normal);

		{
			if (snapshot.Capture.Active)
				std::snprintf(buffer, sizeof(buffer), "%s  %u / %u %s",
					Wui::Tr("profiler.capturing", "Capturing").c_str(),
					snapshot.Capture.FramesCaptured, snapshot.Capture.FramesRequested,
					Wui::Tr("profiler.frames", "frames").c_str());
			else if (snapshot.Capture.HasResult)
				std::snprintf(buffer, sizeof(buffer), "%s  %s",
					Wui::Tr("profiler.captureSaved", "Captured").c_str(),
					snapshot.Capture.OutputPath.c_str());
			else
				std::snprintf(buffer, sizeof(buffer), "%s  %s",
					Wui::Tr("profiler.capture", "Capture").c_str(),
					Wui::Tr("profiler.idle", "idle").c_str());
			setLine(12, buffer, snapshot.Capture.DroppedEvents > 0
				? theme.Danger : muted);
		}

		section(13, "profiler.section.hotspots", "HOTSPOTS");
		{
			std::string hotDesc = Wui::Tr("profiler.noHotspots", "no active frame systems");
			Wui::WuiColor hotColor = muted;
			if (Ref<Scene> activeScene = host.GetActiveScene())
			{
				const auto& timings = activeScene->GetFrameSystemTimings();
				if (!timings.empty())
				{
					const Scene::FrameSystemTiming* top1 = nullptr;
					const Scene::FrameSystemTiming* top2 = nullptr;
					for (const auto& t : timings)
					{
						if (!top1 || t.Milliseconds > top1->Milliseconds)
						{
							top2 = top1;
							top1 = &t;
						}
						else if (!top2 || t.Milliseconds > top2->Milliseconds)
						{
							top2 = &t;
						}
					}

					if (top1 && top1->Milliseconds > 0.0)
					{
						char hotBuf[200];
						if (top2 && top2->Milliseconds > 0.0)
						{
							std::snprintf(hotBuf, sizeof(hotBuf), "%s %.2f ms      %s %.2f ms",
								top1->Name.c_str(), top1->Milliseconds,
								top2->Name.c_str(), top2->Milliseconds);
						}
						else
						{
							std::snprintf(hotBuf, sizeof(hotBuf), "%s %.2f ms",
								top1->Name.c_str(), top1->Milliseconds);
						}
						hotDesc = hotBuf;

						const bool isSpike = top1->Milliseconds >= 4.0 ||
							(snapshot.Frame.LastMs > 0.0f && top1->Milliseconds >= snapshot.Frame.LastMs * 0.35);
						hotColor = isSpike ? theme.Danger : normal;
					}
				}
			}
			setLine(14, hotDesc.c_str(), hotColor);
		}
		{
			Wui::WuiAccessNode node;
			node.Id = Wui::HashId("profiler.summary");
			node.Window = Wui::WuiAccessibility::Get().CurrentWindow();
			node.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
			node.Kind = "status";
			node.Label = "profiler summary";
			char value[256];
			std::snprintf(value, sizeof(value),
				"frame=%llu lastMs=%.3f p50=%.3f p95=%.3f p99=%.3f max=%.3f jank=%u "
				"fps=%.2f heapLive=%lld gpuResident=%lld",
				static_cast<unsigned long long>(snapshot.FrameIndex),
				snapshot.Frame.LastMs, snapshot.Frame.P50Ms, snapshot.Frame.P95Ms,
				snapshot.Frame.P99Ms, snapshot.Frame.MaxMs, snapshot.Frame.JankCount,
				snapshot.Frame.EmaFps,
				static_cast<long long>(snapshot.Memory.CpuTotalBytes),
				static_cast<long long>(snapshot.Memory.GpuResidentBytes));
			node.Value = std::string(value) + " cumulativeSamples=" + std::to_string(snapshot.Frame.SampleCount) +
				" chartFrames=" + std::to_string(m_HistoryCount);
			node.Rect = { rect.X + 8.0f, rect.Y + 8.0f, rect.W - 16.0f, 16.0f };
			node.Interactive = false;
			node.Tooltip =
				"Cumulative percentile guides: green = p50 (typical), yellow = p95, red = p99, orange = 2x p50 threshold. "
				"GPU ms requires project setting rendering.gpu_timing = on (then it lags ~3 frames). "
				"Capture: set WLD_TELEMETRY_CAPTURE=<frames> (and WLD_TELEMETRY_OUT=<path>).";
			Wui::WuiAccessibility::Get().Register(node);
		}

		Wui::LayoutWidgetTree(m_Root, { rect.X + 8, rect.Y + 8, rect.W - 16, rect.H - 16 });
		Wui::WuiPaintContext paint(ctx);
		m_Root->Paint(paint);
	}
}
