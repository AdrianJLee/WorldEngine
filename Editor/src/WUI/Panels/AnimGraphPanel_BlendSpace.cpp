#include "WUI/Panels/AnimGraphPanel.h"
#include "WUI/Common/PanelTargets.h"

#include "World/WUI/WuiAccessibility.h"
#include "World/WUI/WuiLocalization.h"
#include "World/WUI/Widgets/WuiChrome.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <initializer_list>
#include <string_view>
#include <utility>

namespace World
{
	namespace
	{
		constexpr float kRowH = 24.0f;
		constexpr float kSampleRowH = 28.0f;
		constexpr float kCanvasPadLeft = 46.0f;
		constexpr float kCanvasPadBottom = 22.0f;

		std::string AGTr(const char* key, const char* fallback)
		{
			return Wui::Tr(std::string("panel.animgraph.") + key, fallback);
		}

		std::string AGFmt(const char* key, const char* fallback,
			std::initializer_list<std::pair<std::string_view, std::string_view>> args = {})
		{
			return Wui::TrFormat(std::string("panel.animgraph.") + key, fallback,
				std::vector<std::pair<std::string_view, std::string_view>>(args));
		}

		std::string FormatFloat(float value, int decimals = 2)
		{
			char buffer[64] = {};
			std::snprintf(buffer, sizeof(buffer), "%.*f", decimals, static_cast<double>(value));
			return buffer;
		}

		std::string TrimAscii(std::string text)
		{
			const size_t first = text.find_first_not_of(" \t\r\n");
			if (first == std::string::npos)
				return {};
			const size_t last = text.find_last_not_of(" \t\r\n");
			return text.substr(first, last - first + 1);
		}

		struct BlendMap
		{
			Wui::WuiRect Plot;
			float MinX = 0.0f;
			float MaxX = 6.0f;
			float MinY = -180.0f;
			float MaxY = 180.0f;
			bool TwoD = true;

			glm::vec2 ToScreen(float x, float y) const
			{
				const float tx = (x - MinX) / std::max(0.0001f, MaxX - MinX);
				const float ty = (y - MinY) / std::max(0.0001f, MaxY - MinY);
				return { Plot.X + std::clamp(tx, 0.0f, 1.0f) * Plot.W,
					Plot.Y + Plot.H - std::clamp(ty, 0.0f, 1.0f) * Plot.H };
			}

			glm::vec2 ToParam(glm::vec2 screen) const
			{
				const float tx = (screen.x - Plot.X) / std::max(1.0f, Plot.W);
				const float ty = 1.0f - (screen.y - Plot.Y) / std::max(1.0f, Plot.H);
				return { MinX + std::clamp(tx, 0.0f, 1.0f) * (MaxX - MinX),
					MinY + std::clamp(ty, 0.0f, 1.0f) * (MaxY - MinY) };
			}
		};

		Wui::WuiColor WithAlpha(Wui::WuiColor color, float alpha)
		{
			color.A = alpha;
			return color;
		}

		std::string AxisTitle(const std::string& name, const AnimGraph::AnimParameterDefinition* definition)
		{
			if (definition == nullptr || definition->Unit.empty())
				return name;
			return name + " (" + definition->Unit + ")";
		}

		std::string AxisReadout(const std::string& name, const AnimGraph::AnimParameterDefinition* definition, float value)
		{
			std::string text = name + " " + FormatFloat(value, 2);
			if (definition != nullptr && !definition->Unit.empty())
				text += " " + definition->Unit;
			return text;
		}

		float AxisDragSpeed(const AnimGraph::AnimParameterDefinition* definition)
		{
			if (definition == nullptr)
				return 0.05f;
			return std::max(0.01f, (definition->MaxValue - definition->MinValue) / 1000.0f);
		}

		BlendMap MakeBlendMap(const Wui::WuiRect& canvas, const AnimState& state, bool twoD,
			float paramX, float paramY, const AnimGraph::AnimParameterDefinition* defX,
			const AnimGraph::AnimParameterDefinition* defY)
		{
			BlendMap map;
			map.TwoD = twoD;
			// Both sample hit-testing and rendering reserve the same tool strip.
			constexpr float plotTop = kRowH + 12.0f;
			map.Plot = { canvas.X + kCanvasPadLeft, canvas.Y + plotTop,
				std::max(1.0f, canvas.W - kCanvasPadLeft - 8.0f),
				std::max(1.0f, canvas.H - kCanvasPadBottom - plotTop) };

			float minX = defX != nullptr ? defX->MinValue : 0.0f;
			float maxX = defX != nullptr ? defX->MaxValue : (twoD ? 6.0f : 4.0f);
			float minY = defY != nullptr ? defY->MinValue : -180.0f;
			float maxY = defY != nullptr ? defY->MaxValue : 180.0f;
			if (twoD)
			{
				for (const BlendSample2D& sample : state.Blend2D.GetSamples())
				{
					maxX = std::max(maxX, sample.Point.x);
					minX = std::min(minX, sample.Point.x);
					maxY = std::max(maxY, sample.Point.y);
					minY = std::min(minY, sample.Point.y);
				}
				maxX = std::max(maxX, paramX);
				minX = std::min(minX, paramX);
				maxY = std::max(maxY, paramY);
				minY = std::min(minY, paramY);
			}
			else
			{
				for (const BlendSample1D& sample : state.Blend1D.GetSamples())
				{
					maxX = std::max(maxX, sample.Value);
					minX = std::min(minX, sample.Value);
				}
				maxX = std::max(maxX, paramX);
				minX = std::min(minX, paramX);
			}

			if (maxX - minX < 0.5f)
			{
				minX -= 0.25f;
				maxX += 0.25f;
			}
			if (maxY - minY < 1.0f)
			{
				minY -= 0.5f;
				maxY += 0.5f;
			}
			map.MinX = minX;
			map.MaxX = maxX;
			map.MinY = minY;
			map.MaxY = maxY;
			return map;
		}


	}

	// ---------------------------------------------------------------------------
	// ---------------------------------------------------------------------------

	void AnimGraphPanel::RebuildTriangulation()
	{
		m_TrianglesDirty = false;
		m_Triangles.clear();

		const AnimState* state = SelectedState();
		if (state == nullptr || state->Kind != AnimStateKind::BlendSpace2D)
			return;

		for (const BlendTriangle2D& triangle : state->Blend2D.GetTriangles())
		{
			m_Triangles.push_back({ static_cast<int>(triangle.A), static_cast<int>(triangle.B),
				static_cast<int>(triangle.C) });
		}
	}

	// ---------------------------------------------------------------------------
	// ---------------------------------------------------------------------------

	// One-dimensional samples are sorted on every rebuild. Preserve the
	// captured identity through a crossing, including repeated clip names.
	static int BlendSlot(int index, int origin, int current)
	{
		if (origin < 0 || current < 0) return index;
		if (index == current) return origin;
		if (index >= origin && index < current) return index + 1;
		if (index <= origin && index > current) return index - 1;
		return index;
	}

	void AnimGraphPanel::DrawBlendCanvas(Wui::WuiContext& ctx, const Wui::WuiRect& canvas, PanelHost& host,
		const Wui::WuiTheme& theme, const AnimState& state, bool blend2d)
	{
		(void)host;
		Wui::PanelBackground(ctx, canvas, theme.ContentBg, theme.Radius);
		const AnimGraph::AnimParameterDefinition* defX = m_Graph.FindParameterDefinition(state.ParameterX);
		const AnimGraph::AnimParameterDefinition* defY = m_Graph.FindParameterDefinition(state.ParameterY);
		const float paramX = ParamValue(state.ParameterX);
		const float paramY = ParamValue(state.ParameterY);
		BlendMap map = MakeBlendMap(canvas, state, blend2d, paramX, paramY, defX, defY);
		if (m_DragSample >= 0)
		{
			map.MinX = m_DragMinX;
			map.MaxX = m_DragMaxX;
			map.MinY = m_DragMinY;
			map.MaxY = m_DragMaxY;
		}

		Wui::PanelBackground(ctx, map.Plot, theme.PanelBg, 2.0f);

		const auto fit = AGTr("blend.fit", "Fit");
		const auto grid = AGTr("blend.grid", "Grid");
		const float gap = theme.PadSmall;
		const float btnW = std::max(1.f, std::min((canvas.W - 3 * gap) * 0.5f,
			std::ceil(std::max(ctx.MeasureTextWidth(fit, theme.FontSizeTitle), ctx.MeasureTextWidth(grid, theme.FontSizeTitle))) + 2 * theme.Pad));
		const Wui::WuiRect gridRect {canvas.X + canvas.W - gap - btnW, canvas.Y + gap, btnW, kRowH};
		const Wui::WuiRect fitRect {gridRect.X - gap - btnW, gridRect.Y, btnW, kRowH};
		if (Wui::ButtonEx(ctx, Wui::HashId("animgraph.blend.fit"), fitRect, fit, theme, true, false,
			AGTr("blend.fit.tooltip", "Fit the blend space to the samples.")))
		{
			m_DragSample = -1;
			m_DragPending = -1;
		}
		if (Wui::ButtonEx(ctx, Wui::HashId("animgraph.blend.grid"), gridRect, grid, theme, true, m_BlendShowGrid,
			AGTr("blend.grid.tooltip", "Show or hide grid lines.")))
			m_BlendShowGrid = !m_BlendShowGrid;

		std::string axes = "X  " + AxisTitle(state.ParameterX, defX);
		if (blend2d) axes += "    Y  " + AxisTitle(state.ParameterY, defY);
		Wui::LiteralLabel(ctx, {canvas.X + gap, fitRect.Y, fitRect.X - canvas.X - 2 * gap, kRowH},
			axes, theme.TextMuted, theme.FontSizeCaption);
		const int xDivisions = std::clamp(static_cast<int>(map.Plot.W / 48), 1, 6);
		const int yDivisions = blend2d ? 4 : 2;
		for (int i = 0; i <= xDivisions; ++i)
		{
			const float x = map.Plot.X + map.Plot.W * static_cast<float>(i) / static_cast<float>(xDivisions);
			if (m_BlendShowGrid)
				Wui::LineSegment(ctx, { x, map.Plot.Y }, { x, map.Plot.Y + map.Plot.H },
					WithAlpha(theme.Border, 0.55f), 1.0f);
			const float value = map.MinX + (map.MaxX - map.MinX) * static_cast<float>(i)
				/ static_cast<float>(xDivisions);
			char label[32] = {};
			std::snprintf(label, sizeof(label), "%.1f", static_cast<double>(value));
			const float cell = map.Plot.W / xDivisions;
			const float w = std::min(cell, std::ceil(ctx.MeasureTextWidth(label, theme.FontSizeCaption)) + gap);
			const float labelX = std::min(x - 0.5f * w, canvas.X + canvas.W - w);
			Wui::LiteralLabel(ctx, {labelX, map.Plot.Y + map.Plot.H, w, kCanvasPadBottom}, label, theme.TextMuted, theme.FontSizeCaption);
		}
		for (int i = 0; i <= yDivisions; ++i)
		{
			const float y = map.Plot.Y + map.Plot.H * static_cast<float>(i) / static_cast<float>(yDivisions);
			if (m_BlendShowGrid)
				Wui::LineSegment(ctx, { map.Plot.X, y }, { map.Plot.X + map.Plot.W, y },
					WithAlpha(theme.Border, 0.55f), 1.0f);
			if (blend2d)
			{
				const float value = map.MaxY - (map.MaxY - map.MinY) * static_cast<float>(i)
					/ static_cast<float>(yDivisions);
				char label[32] = {};
				std::snprintf(label, sizeof(label), "%.0f", static_cast<double>(value));
				Wui::LiteralLabel(ctx, {canvas.X + gap, y - 8, kCanvasPadLeft - 2 * gap, 16}, label, theme.TextMuted, theme.FontSizeCaption);
			}
		}

		Wui::LineSegment(ctx, { map.Plot.X, map.Plot.Y + map.Plot.H },
			{ map.Plot.X + map.Plot.W, map.Plot.Y + map.Plot.H }, theme.BorderStrong, 1.0f);
		Wui::LineSegment(ctx, { map.Plot.X, map.Plot.Y }, { map.Plot.X, map.Plot.Y + map.Plot.H },
			theme.BorderStrong, 1.0f);



		const std::vector<BlendSample2D>& samples2d = state.Blend2D.GetSamples();
		const std::vector<BlendSample1D>& samples1d = state.Blend1D.GetSamples();
		const size_t sampleCount = blend2d ? samples2d.size() : samples1d.size();

		{
			Wui::WuiAccessNode canvasNode;
			canvasNode.Id = Wui::HashId("animgraph.blend.canvas");
			canvasNode.Window = Wui::WuiAccessibility::Get().CurrentWindow();
			canvasNode.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
			canvasNode.Kind = "blend-space-canvas";
			canvasNode.Label = blend2d ? AGTr("blend.node.2d", "Blend Space 2D") : AGTr("blend.node.1d", "Blend Space 1D");
			canvasNode.Value = "samples=" + std::to_string(sampleCount)
				+ " triangles=" + std::to_string(blend2d ? m_Triangles.size() : 0)
				+ " paramX=" + state.ParameterX + (blend2d ? (" paramY=" + state.ParameterY) : std::string());
			canvasNode.Rect = canvas;
			canvasNode.Interactive = false;
			Wui::WuiAccessibility::Get().Register(canvasNode);
		}

		if (sampleCount == 0)
		{
			Wui::LiteralLabel(ctx, {map.Plot.X + gap, map.Plot.Y + 0.5f * (map.Plot.H - kRowH), map.Plot.W - 2 * gap, kRowH},
				AGTr("blend.empty", "No samples yet - use + Add Sample below."), theme.TextMuted, theme.FontSizeSmall);
			return;
		}
		// Use the actual runtime evaluator, including its edge projection and
		// degenerate-sample fallbacks, for the live point weights.
		std::vector<std::pair<size_t, float>> weights;
		if (blend2d)
			state.Blend2D.Evaluate({ paramX, paramY }, weights);
		else
		{
			size_t a = 0, b = 0;
			float fraction = 0.0f;
			state.Blend1D.Evaluate(paramX, a, b, fraction);
			weights.emplace_back(a, 1.0f - fraction);
			if (b != a) weights.emplace_back(b, fraction);
		}
		const auto weightAt = [&](size_t sample)
		{
			for (const auto& entry : weights)
				if (entry.first == sample) return entry.second;
			return 0.0f;
		};
		if (blend2d && m_TrianglesDirty)
			RebuildTriangulation();

		if (blend2d && !samples2d.empty() && m_Triangles.empty())
		{
			const std::string hint = samples2d.size() < 3
				? AGFmt("blend.need_three", "Add at least 3 samples to form blend triangles (currently {count}).",
					{ { "count", std::to_string(samples2d.size()) } })
				: AGTr("blend.collinear", "Samples are collinear - add a point off the line to form triangles.");
			Wui::LiteralLabel(ctx, {map.Plot.X + gap, map.Plot.Y + 0.5f * (map.Plot.H - kRowH), map.Plot.W - 2 * gap, kRowH}, hint,
				theme.Warning, theme.FontSizeSmall);
		}
		if (blend2d)
		{
			for (const std::array<int, 3>& tri : m_Triangles)
			{
				if (tri[0] < 0 || tri[1] < 0 || tri[2] < 0
					|| static_cast<size_t>(tri[0]) >= samples2d.size()
					|| static_cast<size_t>(tri[1]) >= samples2d.size()
					|| static_cast<size_t>(tri[2]) >= samples2d.size())
					continue;
				const glm::vec2 a = map.ToScreen(samples2d[static_cast<size_t>(tri[0])].Point.x,
					samples2d[static_cast<size_t>(tri[0])].Point.y);
				const glm::vec2 b = map.ToScreen(samples2d[static_cast<size_t>(tri[1])].Point.x,
					samples2d[static_cast<size_t>(tri[1])].Point.y);
				const glm::vec2 c = map.ToScreen(samples2d[static_cast<size_t>(tri[2])].Point.x,
					samples2d[static_cast<size_t>(tri[2])].Point.y);
				const Wui::WuiColor line = WithAlpha(theme.Accent, 0.30f);
				Wui::LineSegment(ctx, a, b, line, 1.0f);
				Wui::LineSegment(ctx, b, c, line, 1.0f);
				Wui::LineSegment(ctx, c, a, line, 1.0f);
			}
		}
		else
		{
			const float centerY = map.Plot.Y + map.Plot.H * 0.5f;
			Wui::LineSegment(ctx, { map.Plot.X, centerY }, { map.Plot.X + map.Plot.W, centerY },
				WithAlpha(theme.Accent, 0.28f), 1.0f);
		}

		for (size_t i = 0; i < sampleCount; ++i)
		{
			const float px = blend2d ? samples2d[i].Point.x : samples1d[i].Value;
			const float py = blend2d ? samples2d[i].Point.y : 0.0f;
			const glm::vec2 screen = map.ToScreen(px, py);
			const bool selected = static_cast<int>(i) == m_SelectedSample;
			const bool hovered = static_cast<int>(i) == m_HoverSample;
			const float size = selected || hovered ? 11.0f : 9.0f;
			const Wui::WuiRect dot { screen.x - size * 0.5f, screen.y - size * 0.5f, size, size };
			const float influence = weightAt(i);
			Wui::PanelBackground(ctx, dot, selected ? theme.Accent : influence > 0.0f
				? WithAlpha(theme.Info, 0.35f + 0.65f * influence) : theme.CardBg, 2.0f);
			Wui::HighlightOutline(ctx, dot, selected ? theme.Accent : theme.BorderStrong, 2.0f, 1.0f);

			const std::string& clip = blend2d ? samples2d[i].ClipName : samples1d[i].ClipName;
			if (!clip.empty())
			{
				const float labelW = ctx.MeasureTextWidth(clip, theme.FontSizeCaption);
				float labelX = screen.x + 8.0f;
				if (labelX + labelW > map.Plot.X + map.Plot.W)
					labelX = screen.x - 8.0f - labelW;
				const float labelY = screen.y - theme.FontSizeCaption - 3.0f < map.Plot.Y
					? screen.y + 5.0f
					: screen.y - theme.FontSizeCaption - 3.0f;
				Wui::Label(ctx, { labelX, labelY }, clip, selected ? theme.Text : theme.TextMuted,
					theme.FontSizeCaption);
			}
		}

		{
			const float px = std::clamp(paramX, map.MinX, map.MaxX);
			const float py = blend2d ? std::clamp(paramY, map.MinY, map.MaxY) : 0.0f;
			const glm::vec2 cross = map.ToScreen(px, py);
			const Wui::WuiColor crossColor = WithAlpha(theme.Info, 0.85f);

			Wui::LineSegment(ctx, { cross.x, map.Plot.Y }, { cross.x, map.Plot.Y + map.Plot.H },
				crossColor, 1.0f);
			if (blend2d)
				Wui::LineSegment(ctx, { map.Plot.X, cross.y }, { map.Plot.X + map.Plot.W, cross.y },
					crossColor, 1.0f);

			const float markerSize = 5.0f;
			Wui::PanelBackground(ctx, { cross.x - markerSize * 0.5f, map.Plot.Y + map.Plot.H - markerSize, markerSize, markerSize },
				theme.Info, markerSize * 0.5f);

			if (blend2d)
			{
				Wui::PanelBackground(ctx, { map.Plot.X, cross.y - markerSize * 0.5f, markerSize, markerSize },
					theme.Info, markerSize * 0.5f);
			}

			Wui::PanelBackground(ctx, { cross.x - 5.0f, cross.y - 5.0f, 10.0f, 10.0f },
				WithAlpha(theme.Info, 0.35f), 5.0f);
			Wui::PanelBackground(ctx, { cross.x - 3.0f, cross.y - 3.0f, 6.0f, 6.0f },
				theme.Info, 3.0f);
			Wui::PanelBackground(ctx, { cross.x - 1.0f, cross.y - 1.0f, 2.0f, 2.0f },
				theme.TextBright, 1.0f);

			std::string readout;
			if (blend2d)
				readout = AGFmt("blend.readout.2d", "{x}   {y}",
					{ { "x", AxisReadout(state.ParameterX, defX, paramX) },
						{ "y", AxisReadout(state.ParameterY, defY, paramY) } });
			else
				readout = AGFmt("blend.readout.1d", "{x}",
					{ { "x", AxisReadout(state.ParameterX, defX, paramX) } });

			const float badgeW = std::min(map.Plot.W - 16.0f, ctx.MeasureTextWidth(readout, theme.FontSizeCaption) + 12.0f);
			const Wui::WuiRect badgeRect { map.Plot.X + 6.0f, map.Plot.Y + map.Plot.H - 20.0f, badgeW, 16.0f };
			Wui::PanelBackground(ctx, badgeRect, WithAlpha(theme.PanelBg, 0.85f), 3.0f);
			Wui::Label(ctx, { badgeRect.X + 6.0f, badgeRect.Y + 2.0f },
				Wui::EllipsizeMiddleToWidth(ctx, readout, badgeW - 12.0f, theme.FontSizeCaption),
				theme.TextBright, theme.FontSizeCaption);
		}

		for (size_t i = 0; i < sampleCount; ++i)
		{
			const std::string& clip = blend2d ? samples2d[i].ClipName : samples1d[i].ClipName;
			Wui::WuiAccessNode node;
			node.Id = PanelTargets::Id("animgraph.blend.sample." + std::to_string(
				BlendSlot(static_cast<int>(i), m_DragPending, m_DragSample)));
			node.Window = Wui::WuiAccessibility::Get().CurrentWindow();
			node.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
			node.Kind = "blend-sample";
			node.Label = clip.empty()
				? AGFmt("blend.sample.label", "Sample {index}", { { "index", std::to_string(i) } }) : clip;
			std::string value;
			if (blend2d)
				value = AxisReadout(state.ParameterX, defX, samples2d[i].Point.x) + "   "
					+ AxisReadout(state.ParameterY, defY, samples2d[i].Point.y);
			else
				value = AxisReadout(state.ParameterX, defX, samples1d[i].Value);
			node.Value = value;
			node.Rect = PanelTargets::Around(map.ToScreen(blend2d ? samples2d[i].Point.x : samples1d[i].Value,
				blend2d ? samples2d[i].Point.y : 0.0f), 9.0f, map.Plot);
			node.Tooltip = node.Label + "\n" + AGFmt("blend.weight", "Current weight: {weight}%",
				{ { "weight", FormatFloat(weightAt(i) * 100.0f, 3) } }) + "\n"
				+ AxisReadout(state.ParameterX, defX, paramX)
				+ (blend2d ? "   " + AxisReadout(state.ParameterY, defY, paramY) : std::string());
			node.Interactive = true;
			Wui::Tooltip(ctx, node.Rect, node.Tooltip);
			Wui::WuiAccessibility::Get().Register(node);
		}
	}

	// ---------------------------------------------------------------------------
	// ---------------------------------------------------------------------------

	void AnimGraphPanel::UpdateBlendDrag(Wui::WuiContext& ctx, const Wui::WuiRect& canvas,
		const std::string& stateName, bool blend2d)
	{
		const AnimState* state = m_Graph.FindState(stateName);
		if (state == nullptr)
			return;
		const AnimGraph::AnimParameterDefinition* defX = m_Graph.FindParameterDefinition(state->ParameterX);
		const AnimGraph::AnimParameterDefinition* defY = m_Graph.FindParameterDefinition(state->ParameterY);
		const BlendMap map = MakeBlendMap(canvas, *state, blend2d, ParamValue(state->ParameterX),
			ParamValue(state->ParameterY), defX, defY);

		const std::vector<BlendSample2D>& samples2d = state->Blend2D.GetSamples();
		const std::vector<BlendSample1D>& samples1d = state->Blend1D.GetSamples();
		const size_t sampleCount = blend2d ? samples2d.size() : samples1d.size();
		const std::string scope = m_LoadedPath + "/" + stateName + (blend2d ? "/2d/" : "/1d/") + std::to_string(sampleCount);
		auto gesture = PanelTargets::Drag(ctx, "animgraph.blend.plot", map.Plot, stateName, PanelTargets::Id(scope));
		int pressedSample = -1;
		m_HoverSample = -1;
		for (size_t i = 0; i < sampleCount; ++i)
		{
			const glm::vec2 screen = map.ToScreen(blend2d ? samples2d[i].Point.x : samples1d[i].Value,
				blend2d ? samples2d[i].Point.y : 0.0f);
			const int slot = BlendSlot(static_cast<int>(i), m_DragPending, m_DragSample);
			const auto input = ctx.RouteDragTarget(PanelTargets::Id("animgraph.blend.sample." + std::to_string(slot)),
				PanelTargets::Around(screen, 9.0f, map.Plot), "blend-sample", true,
				PanelTargets::Id(scope + "/" + (blend2d ? samples2d[i].ClipName : samples1d[i].ClipName)));
			if (input.Pressed || PanelTargets::Tracking(input))
			{
				gesture = input;
				pressedSample = static_cast<int>(i);
			}
			if (ctx.IsHovered(map.Plot) && glm::length(screen - ctx.Input().MousePos) <= 9.0f)
				m_HoverSample = static_cast<int>(i);
		}
		if (m_HoverSample >= 0 && m_DragSample < 0)
			ctx.SetCursor(Wui::WuiCursor::Hand);

		if (gesture.Pressed)
		{
			m_SelectedSample = m_DragPending = pressedSample;
			m_DragSample = -1;
			m_DragChanged = false;
			m_DragStartPos = gesture.PressPosition;
			m_DragGrabOffset = {};
			if (pressedSample >= 0)
			{
				const size_t i = static_cast<size_t>(pressedSample);
				m_DragGrabOffset = map.ToScreen(blend2d ? samples2d[i].Point.x : samples1d[i].Value,
					blend2d ? samples2d[i].Point.y : 0.0f) - m_DragStartPos;
			}
		}
		const glm::vec2 mouse = PanelTargets::Position(gesture, ctx);
		if (m_DragPending >= 0 && m_DragSample < 0 && PanelTargets::Tracking(gesture))
		{
			if (static_cast<size_t>(m_DragPending) < sampleCount
				&& glm::length(mouse - m_DragStartPos) > 5.0f)
			{
				m_DragSample = m_DragPending;
				m_DragMinX = map.MinX;
				m_DragMaxX = map.MaxX;
				m_DragMinY = map.MinY;
				m_DragMaxY = map.MaxY;
			}
			else if (static_cast<size_t>(m_DragPending) < sampleCount || m_HoverSample >= 0)
			{
				ctx.SetCursor(Wui::WuiCursor::Hand);
			}
		}

		if (m_DragSample >= 0 && PanelTargets::Tracking(gesture)
			&& static_cast<size_t>(m_DragSample) < sampleCount)
		{
			ctx.SetCursor(Wui::WuiCursor::ResizeNWSE);
			BlendMap dragMap = map;
			dragMap.MinX = m_DragMinX;
			dragMap.MaxX = m_DragMaxX;
			dragMap.MinY = m_DragMinY;
			dragMap.MaxY = m_DragMaxY;
			const glm::vec2 param = dragMap.ToParam(mouse + m_DragGrabOffset);
			const float x = std::clamp(std::round(param.x / 0.05f) * 0.05f, dragMap.MinX, dragMap.MaxX);
			const float y = std::clamp(std::round(param.y), dragMap.MinY, dragMap.MaxY);
			const float originalX = blend2d ? samples2d[static_cast<size_t>(m_DragSample)].Point.x
				: samples1d[static_cast<size_t>(m_DragSample)].Value;
			const float originalY = blend2d ? samples2d[static_cast<size_t>(m_DragSample)].Point.y : 0.0f;
			const bool moved = blend2d
				? (std::fabs(x - originalX) > 0.0005f || std::fabs(y - originalY) > 0.0005f)
				: (std::fabs(x - originalX) > 0.0005f);

			if (moved)
			{
				AnimState updated = *state;
				if (blend2d)
				{
					const std::string clip = updated.Blend2D.GetSamples()[static_cast<size_t>(m_DragSample)].ClipName;
					BlendSpace2D rebuilt;
					const auto& current = updated.Blend2D.GetSamples();
					for (size_t i = 0; i < current.size(); ++i)
					{
						if (static_cast<int>(i) == m_DragSample)
							rebuilt.AddSample({ x, y }, clip);
						else
							rebuilt.AddSample(current[i].Point, current[i].ClipName);
					}
					updated.Blend2D = rebuilt;
				}
				else
				{
					const std::string clip = updated.Blend1D.GetSamples()[static_cast<size_t>(m_DragSample)].ClipName;
					BlendSpace1D rebuilt;
					const auto& current = updated.Blend1D.GetSamples();
					for (size_t i = 0; i < current.size(); ++i)
					{
						if (static_cast<int>(i) == m_DragSample)
							rebuilt.AddSample(x, clip);
						else
							rebuilt.AddSample(current[i].Value, current[i].ClipName);
					}
					updated.Blend1D = rebuilt;
					const auto& sorted = updated.Blend1D.GetSamples();
					const auto movedSample = std::find_if(sorted.begin(), sorted.end(), [&](const BlendSample1D& sample)
						{ return sample.ClipName == clip && sample.Value == x; });
					if (movedSample != sorted.end())
						m_SelectedSample = m_DragSample = static_cast<int>(movedSample - sorted.begin());
				}

				if (!m_DragChanged)
				{
					PushUndo();
					m_DragChanged = true;
				}
				ReplaceState(stateName, updated, false);
				m_TrianglesDirty = false;
			}
		}

		if ((m_DragSample >= 0 || m_DragPending >= 0) && !gesture.Held)
		{
			if (m_DragChanged)
				m_TrianglesDirty = true;
			m_DragSample = -1;
			m_DragPending = -1;
			m_DragChanged = false;
			m_DragGrabOffset = glm::vec2 { 0.0f, 0.0f };
		}
	}

	// ---------------------------------------------------------------------------
	// ---------------------------------------------------------------------------

	void AnimGraphPanel::RenderBlendSpaceCard(Wui::WuiContext& ctx, const Wui::WuiRect& area, PanelHost& host,
		const Wui::WuiTheme& theme)
	{
		Wui::PanelBackground(ctx, area, theme.CardBg, theme.Radius);
		const AnimState* state = SelectedState();
		if (state == nullptr || state->Kind == AnimStateKind::SingleClip)
			return;

		const bool blend2d = state->Kind == AnimStateKind::BlendSpace2D;
		Wui::SectionHeader(ctx, { area.X + theme.Pad, area.Y + 2.0f, area.W - theme.Pad * 2.0f, kRowH },
			blend2d ? AGTr("blend.node.2d", "Blend Space 2D") : AGTr("blend.node.1d", "Blend Space 1D"), theme.Text, theme, theme.FontSizeTitle);
		if (area.W > 430.0f)
		{
			const std::string hint = AGTr("blend.hint", "Drag over 5 px to move - release to retriangulate");
			Wui::Label(ctx, { area.X + area.W - 258.0f, area.Y + 7.0f },
				Wui::EllipsizeMiddleToWidth(ctx, hint, 250.0f, theme.FontSizeCaption),
				theme.TextDisabled, theme.FontSizeCaption);
		}

		const Wui::WuiRect canvas { area.X + theme.Pad, area.Y + kRowH + 2.0f,
			area.W - theme.Pad * 2.0f, 260.0f };
		m_CanvasRect = canvas;

		const std::string stateName = state->Name;
		UpdateBlendDrag(ctx, canvas, stateName, blend2d);
		state = m_Graph.FindState(stateName);
		if (state == nullptr)
			return;
		DrawBlendCanvas(ctx, canvas, host, theme, *state, blend2d);

		const std::string paramX = state->ParameterX;
		const std::string paramY = state->ParameterY;
		std::vector<std::string> axisParameterNames;
		for (const auto& entry : m_Graph.GetParameterDefinitions())
			if (entry.second.Type == AnimGraph::AnimParameterType::Float)
				axisParameterNames.push_back(entry.first);
		std::vector<std::string> axisOptions = axisParameterNames;
		const std::string customLabel = AGTr("blend.param.custom", "Custom…");
		axisOptions.push_back(customLabel);
		auto axisIndex = [&](const std::string& name)
		{
			const auto found = std::find(axisParameterNames.begin(), axisParameterNames.end(), name);
			return found == axisParameterNames.end()
				? static_cast<int>(axisParameterNames.size())
				: static_cast<int>(std::distance(axisParameterNames.begin(), found));
		};
		float y = canvas.Y + canvas.H + 4.0f;
		const float labelW = 24.0f;
		const float fieldW = std::max(60.0f, (area.W - theme.Pad * 2.0f - labelW - theme.PadSmall) * 0.5f);
		const Wui::WuiRect xField { area.X + theme.Pad + labelW, y, fieldW, kRowH };
		const Wui::WuiRect yField { xField.X + fieldW + theme.PadSmall, y, fieldW, kRowH };

		Wui::Label(ctx, { area.X + theme.Pad, y + 4.0f }, "X", theme.TextMuted, theme.FontSizeCaption);
		int xIndex = axisIndex(paramX);
		if (Wui::Combo(ctx, Wui::HashId("animgraph.blend.param.x"), xField, "",
			axisOptions, xIndex, theme, paramX.empty() ? customLabel : paramX))
		{
			AnimState updated = *state;
			if (xIndex >= 0 && static_cast<size_t>(xIndex) < axisParameterNames.size())
				updated.ParameterX = axisParameterNames[static_cast<size_t>(xIndex)];
			else
				updated.ParameterX.clear();
			if (ReplaceState(stateName, updated))
				m_LayerMaskTextKey.clear();
		}
		Wui::Tooltip(ctx, xField, AGTr("blend.param.x.tooltip",
			"Float parameter driving the horizontal axis. Choose Custom to type an identifier manually."));

		if (blend2d)
		{
			Wui::Label(ctx, { yField.X - 14.0f, y + 4.0f }, "Y", theme.TextMuted, theme.FontSizeCaption);
			int yIndex = axisIndex(paramY);
			if (Wui::Combo(ctx, Wui::HashId("animgraph.blend.param.y"), yField, "",
				axisOptions, yIndex, theme, paramY.empty() ? customLabel : paramY))
			{
				const AnimState* live = m_Graph.FindState(stateName);
				if (live != nullptr)
				{
					AnimState updated = *live;
					if (yIndex >= 0 && static_cast<size_t>(yIndex) < axisParameterNames.size())
						updated.ParameterY = axisParameterNames[static_cast<size_t>(yIndex)];
					else
						updated.ParameterY.clear();
					if (ReplaceState(stateName, updated))
						m_LayerMaskTextKey.clear();
				}
			}
			Wui::Tooltip(ctx, yField, AGTr("blend.param.y.tooltip",
				"Float parameter driving the vertical axis. Choose Custom to type an identifier manually."));
		}

		const bool xCustom = std::find(axisParameterNames.begin(), axisParameterNames.end(), paramX) == axisParameterNames.end();
		const bool yCustom = blend2d
			&& std::find(axisParameterNames.begin(), axisParameterNames.end(), paramY) == axisParameterNames.end();
		if (xCustom || yCustom)
		{
			const std::string customKey = "blend|" + stateName + "|" + paramX + "|" + paramY;
			if (m_LayerMaskTextKey != customKey)
			{
				m_LayerMaskTextKey = customKey;
				m_LayerMaskTextBuffer = paramX;
				m_NewParameterBuffer = paramY;
			}
			const float customY = y + kRowH + 4.0f;
			const Wui::WuiRect xCustomField { xField.X, customY, xField.W, kRowH };
			Wui::Label(ctx, { area.X + theme.Pad, customY + 4.0f }, "X", theme.TextMuted, theme.FontSizeCaption);
			Wui::TextFieldA11y xA11y { AGTr("blend.param.x.a11y", "Blend X parameter"), "CustomX" };
			if (Wui::TextField(ctx, Wui::HashId("animgraph.blend.param.x.custom"), xCustomField,
				m_LayerMaskTextBuffer, theme, nullptr, &xA11y) && m_LayerMaskTextBuffer != paramX)
			{
				const AnimState* live = m_Graph.FindState(stateName);
				if (live != nullptr)
				{
					AnimState updated = *live;
					updated.ParameterX = TrimAscii(m_LayerMaskTextBuffer);
					if (ReplaceState(stateName, updated))
						m_LayerMaskTextKey.clear();
				}
			}
			Wui::Tooltip(ctx, xCustomField, AGTr("blend.param.x.custom.tooltip",
				"Custom identifier for the horizontal axis. Press Enter to apply."));
			if (blend2d)
			{
				const Wui::WuiRect yCustomField { yField.X, customY, yField.W, kRowH };
				Wui::Label(ctx, { yField.X - 14.0f, customY + 4.0f }, "Y", theme.TextMuted, theme.FontSizeCaption);
				Wui::TextFieldA11y yA11y { AGTr("blend.param.y.a11y", "Blend Y parameter"), "CustomY" };
				if (Wui::TextField(ctx, Wui::HashId("animgraph.blend.param.y.custom"), yCustomField,
					m_NewParameterBuffer, theme, nullptr, &yA11y) && m_NewParameterBuffer != paramY)
				{
					const AnimState* live = m_Graph.FindState(stateName);
					if (live != nullptr)
					{
						AnimState updated = *live;
						updated.ParameterY = TrimAscii(m_NewParameterBuffer);
						if (ReplaceState(stateName, updated))
							m_LayerMaskTextKey.clear();
					}
				}
				Wui::Tooltip(ctx, yCustomField, AGTr("blend.param.y.custom.tooltip",
					"Custom identifier for the vertical axis. Press Enter to apply."));
			}
		}
	}
	// ---------------------------------------------------------------------------
	// ---------------------------------------------------------------------------

	void AnimGraphPanel::RenderSamplesCard(Wui::WuiContext& ctx, const Wui::WuiRect& area, PanelHost& host,
		const Wui::WuiTheme& theme)
	{
		Wui::PanelBackground(ctx, area, theme.CardBg, theme.Radius);
		const AnimState* selected = SelectedState();
		if (selected == nullptr || selected->Kind == AnimStateKind::SingleClip)
			return;

		const bool blend2d = selected->Kind == AnimStateKind::BlendSpace2D;
		const std::string stateName = selected->Name;
		const std::string parameterX = selected->ParameterX;
		const std::string parameterY = selected->ParameterY;
		const AnimGraph::AnimParameterDefinition* defX = m_Graph.FindParameterDefinition(parameterX);
		const AnimGraph::AnimParameterDefinition* defY = m_Graph.FindParameterDefinition(parameterY);
		const std::vector<BlendSample2D> samples2d = selected->Blend2D.GetSamples();
		const std::vector<BlendSample1D> samples1d = selected->Blend1D.GetSamples();
		const size_t sampleCount = blend2d ? samples2d.size() : samples1d.size();

		const std::string samplesHeader = AGFmt("blend.samples", "SAMPLES ({count})",
			{ { "count", std::to_string(sampleCount) } });
		Wui::Label(ctx, { area.X + theme.Pad, area.Y + 5.0f }, samplesHeader, theme.TextMuted,
			theme.FontSizeCaption);
		if (blend2d && area.W > 320.0f)
		{
			const std::string columns = AGFmt("blend.columns", "X: {x}    Y: {y}",
				{ { "x", AxisTitle(parameterX, defX) }, { "y", AxisTitle(parameterY, defY) } });
			Wui::Label(ctx, { area.X + area.W - 200.0f, area.Y + 5.0f },
				Wui::EllipsizeMiddleToWidth(ctx, columns, 190.0f, theme.FontSizeCaption),
				theme.TextDisabled, theme.FontSizeCaption);
		}

		auto copyState = [this, &stateName]() -> AnimState
		{
			const AnimState* live = m_Graph.FindState(stateName);
			return live ? *live : AnimState {};
		};

		float y = area.Y + kRowH + 1.0f;
		for (size_t i = 0; i < sampleCount; ++i)
		{
			const Wui::WuiRect row { area.X + theme.PadSmall, y, area.W - theme.PadSmall * 2.0f, kSampleRowH };
			if (row.Y + row.H > area.Y + area.H - kRowH - 2.0f)
				break;
			const bool hovered = ctx.IsHovered(row);
			const bool selectedRow = static_cast<int>(i) == m_SelectedSample;
			Wui::HoverRow(ctx, row, hovered, selectedRow, theme, 3.0f);
			const std::string& sampleName = blend2d ? samples2d[i].ClipName : samples1d[i].ClipName;
			if (PanelTargets::Action(ctx, "animgraph.sample.row." + std::to_string(i), row, sampleName, theme,
				true, PanelTargets::Id(m_LoadedPath + "/" + stateName + "/" + sampleName), "list-item").Activated)
				m_SelectedSample = static_cast<int>(i);

			const float xW = 66.0f;
			const float yW = 66.0f;
			const float deleteW = kRowH;
			const float clipW = std::max(50.0f, row.W - xW - (blend2d ? yW : 0.0f) - deleteW - theme.Pad * 4.0f);
			const Wui::WuiRect xRect { row.X + theme.PadSmall, row.Y + 2.0f, xW, kRowH };
			const Wui::WuiRect yRect { xRect.X + xW + theme.PadSmall, xRect.Y, yW, kRowH };
			const Wui::WuiRect clipRect { (blend2d ? yRect.X + yW : xRect.X + xW) + theme.PadSmall,
				xRect.Y, clipW, kRowH };
			const Wui::WuiRect deleteRect { clipRect.X + clipW + theme.PadSmall, xRect.Y, deleteW, kRowH };

			float x = blend2d ? samples2d[i].Point.x : samples1d[i].Value;
			const float originalX = x;
			const Wui::WuiId xId = Wui::HashId(("animgraph.sample.x." + std::to_string(i)).c_str());
			const float xMin = defX != nullptr ? defX->MinValue : -100.0f;
			const float xMax = defX != nullptr ? defX->MaxValue : 100.0f;
			bool xChanged = Wui::DragFloat(ctx, xId, xRect, x, AxisDragSpeed(defX), xMin, xMax, theme);
			Wui::Tooltip(ctx, xRect, AGFmt("blend.sample.x.tooltip", "Sample coordinate on {axis}.",
				{ { "axis", AxisTitle(parameterX, defX) } }));

			float sampleY = blend2d ? samples2d[i].Point.y : 0.0f;
			const float originalY = sampleY;
			bool yChanged = false;
			Wui::WuiId yId = 0;
			if (blend2d)
			{
				yId = Wui::HashId(("animgraph.sample.y." + std::to_string(i)).c_str());
				const float yMin = defY != nullptr ? defY->MinValue : -360.0f;
				const float yMax = defY != nullptr ? defY->MaxValue : 360.0f;
				yChanged = Wui::DragFloat(ctx, yId, yRect, sampleY, AxisDragSpeed(defY), yMin, yMax, theme);
				Wui::Tooltip(ctx, yRect, AGFmt("blend.sample.y.tooltip", "Sample coordinate on {axis}.",
					{ { "axis", AxisTitle(parameterY, defY) } }));
			}

			std::string clip = sampleName;
			const std::string key = (blend2d ? "sample2d/" : "sample1d/") + stateName + "/" + std::to_string(i)
				+ "/" + std::to_string(originalX) + "/" + std::to_string(originalY);
			const bool clipChanged = RenderClipField(ctx, host, clipRect, key,
				AGTr("state.clip", "Clip"), clip, AGTr("blend.sample.clip.tooltip", "Clip sampled at this point."));

			if (Wui::ActionButton(ctx,
				Wui::HashId(("animgraph.sample.delete." + std::to_string(i)).c_str()), deleteRect, "-", theme,
				true, AGTr("blend.sample.delete.tooltip", "Remove this sample point."), true))
			{
				AnimState updated = copyState();
				if (blend2d)
				{
					BlendSpace2D rebuilt;
					for (size_t k = 0; k < updated.Blend2D.GetSamples().size(); ++k)
						if (k != i)
							rebuilt.AddSample(updated.Blend2D.GetSamples()[k].Point,
								updated.Blend2D.GetSamples()[k].ClipName);
					updated.Blend2D = rebuilt;
				}
				else
				{
					BlendSpace1D rebuilt;
					for (size_t k = 0; k < updated.Blend1D.GetSamples().size(); ++k)
						if (k != i)
							rebuilt.AddSample(updated.Blend1D.GetSamples()[k].Value,
								updated.Blend1D.GetSamples()[k].ClipName);
					updated.Blend1D = rebuilt;
				}
				ReplaceState(stateName, updated);
				m_SelectedSample = -1;
				m_TrianglesDirty = true;
				break;
			}

			const bool positionChanged = (xChanged || yChanged)
				&& (x != originalX || (blend2d && sampleY != originalY));
			if (positionChanged || clipChanged)
			{
				if (positionChanged)
				{
					const bool continuous = ctx.Input().MouseDown[0]
						&& (ctx.IsHovered(xRect) || (blend2d && ctx.IsHovered(yRect))
							|| ctx.Focus() == xId || (blend2d && ctx.Focus() == yId));
					BeginContinuousEdit(stateName + ".sample." + std::to_string(i), continuous);
				}
				else
				{
					PushUndo();
				}
				AnimState updated = copyState();
				if (blend2d)
				{
					BlendSpace2D rebuilt;
					for (size_t k = 0; k < updated.Blend2D.GetSamples().size(); ++k)
					{
						if (k == i)
							rebuilt.AddSample({ xChanged ? x : originalX, yChanged ? sampleY : originalY }, clip);
						else
							rebuilt.AddSample(updated.Blend2D.GetSamples()[k].Point,
								updated.Blend2D.GetSamples()[k].ClipName);
					}
					updated.Blend2D = rebuilt;
				}
				else
				{
					BlendSpace1D rebuilt;
					for (size_t k = 0; k < updated.Blend1D.GetSamples().size(); ++k)
					{
						if (k == i)
							rebuilt.AddSample(x, clip);
						else
							rebuilt.AddSample(updated.Blend1D.GetSamples()[k].Value,
								updated.Blend1D.GetSamples()[k].ClipName);
					}
					updated.Blend1D = rebuilt;
				}
				ReplaceState(stateName, updated, false);
				if (yChanged && m_DragSample < 0)
					m_TrianglesDirty = true;
			}

			y += kSampleRowH;
		}

		const Wui::WuiRect addRect { area.X + theme.Pad, area.Y + area.H - kRowH - 2.0f,
			area.W - theme.Pad * 2.0f, kRowH };
		if (Wui::ActionButton(ctx, Wui::HashId("animgraph.sample.add"), addRect, AGTr("blend.sample.add", "+ Add Sample"), theme, true,
			AGTr("blend.sample.add.tooltip", "Add a sample at the current preview parameters."), false))
		{
			AnimState updated = copyState();
			const std::string clip = updated.ClipName.empty() ? std::string("Idle") : updated.ClipName;
			const float sampleX = ParamValue(updated.ParameterX);
			const float sampleY = ParamValue(updated.ParameterY);
			if (blend2d)
				updated.Blend2D.AddSample({ sampleX, sampleY }, clip);
			else
				updated.Blend1D.AddSample(sampleX, clip);
			ReplaceState(stateName, updated);
			m_SelectedSample = -1;
			m_TrianglesDirty = true;
		}
	}
}
