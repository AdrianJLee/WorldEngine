#include "wldpch.h"
#include "World/WUI/Widgets/WuiPlot.h"

#include "World/WUI/WuiWidgets.h"

#include <algorithm>
#include <cmath>

namespace World::Wui
{
	WuiMeasure WuiPlot::Measure(const WuiConstraints& constraints)
	{
		MarkClean();
		const float h = std::max(constraints.MinH, MinHeight);
		return { constraints.MinW, std::min(h, constraints.MaxH) };
	}

	void WuiPlot::Paint(WuiPaintContext& context)
	{
		if (m_Rect.W <= 0.0f || m_Rect.H <= 0.0f)
			return;

		WuiContext& ctx = context.Context();

		if (GridColor.A > 0.001f)
		{
			for (int i = 1; i <= 3; ++i)
			{
				const float gy = m_Rect.Y + (m_Rect.H * static_cast<float>(i)) / 4.0f;
				LineSegment(ctx, { m_Rect.X, gy }, { m_Rect.X + m_Rect.W, gy }, GridColor, 1.0f);
			}
			for (int i = 1; i <= 4; ++i)
			{
				const float gx = m_Rect.X + (m_Rect.W * static_cast<float>(i)) / 5.0f;
				LineSegment(ctx, { gx, m_Rect.Y }, { gx, m_Rect.Y + m_Rect.H }, GridColor, 1.0f);
			}
		}

		float minVal = (MinValue <= 0.0f) ? 0.0f : MinValue;
		float maxVal = MaxValue;
		if (maxVal <= 0.0f)
		{
			float peak = 0.0f;
			if (Samples && SampleCount > 0)
			{
				for (size_t i = 0; i < SampleCount; ++i)
				{
					if (Samples[i] > peak)
						peak = Samples[i];
				}
			}
			maxVal = std::max(peak, 1e-3f);
		}
		if (maxVal <= minVal)
			maxVal = minVal + 1e-3f;

		float padTop = 6.0f;
		float padBottom = 4.0f;
		if (m_Rect.H < padTop + padBottom + 2.0f)
		{
			padTop = m_Rect.H * 0.1f;
			padBottom = m_Rect.H * 0.1f;
		}
		const float innerTop = m_Rect.Y + padTop;
		const float innerBottom = m_Rect.Y + m_Rect.H - padBottom;
		const float innerH = std::max(1.0f, innerBottom - innerTop);

		auto MapY = [&](float val) -> float {
			float t = (val - minVal) / (maxVal - minVal);
			t = std::max(0.0f, std::min(1.0f, t));
			return innerBottom - t * innerH;
		};

		// ---------------------------------------------------------------------------
		//
		// ---------------------------------------------------------------------------
		const int columns = std::max(1, static_cast<int>(m_Rect.W));
		const auto drawSeries = [&](const float* samples, size_t count, const WuiColor& color,
			bool withFill, const WuiColor& fillColor, float thickness)
		{
			if (!samples || count == 0)
				return;

			if (count <= static_cast<size_t>(columns))
			{
				const float denom = (count > 1) ? static_cast<float>(count - 1) : 1.0f;
				if (count == 1)
				{
					const float y = MapY(samples[0]);
					if (withFill && fillColor.A > 0.001f)
					{
						WuiDrawCommand fillCmd;
						fillCmd.Kind = WuiDrawKind::Quad;
						fillCmd.Color = fillColor;
						fillCmd.Vertices = {
							glm::vec2{ m_Rect.X, y }, glm::vec2{ m_Rect.X + m_Rect.W, y },
							glm::vec2{ m_Rect.X + m_Rect.W, innerBottom }, glm::vec2{ m_Rect.X, innerBottom } };
						ctx.Commands().push_back(std::move(fillCmd));
					}
					if (color.A > 0.001f)
						LineSegment(ctx, { m_Rect.X, y }, { m_Rect.X + m_Rect.W, y }, color, thickness);
					return;
				}
				for (size_t i = 0; i + 1 < count; ++i)
				{
					const float x0 = m_Rect.X + (static_cast<float>(i) / denom) * m_Rect.W;
					const float x1 = m_Rect.X + (static_cast<float>(i + 1) / denom) * m_Rect.W;
					const float y0 = MapY(samples[i]);
					const float y1 = MapY(samples[i + 1]);
					if (withFill && fillColor.A > 0.001f)
					{
						WuiDrawCommand fillCmd;
						fillCmd.Kind = WuiDrawKind::Quad;
						fillCmd.Color = fillColor;
						fillCmd.Vertices = {
							glm::vec2{ x0, y0 }, glm::vec2{ x1, y1 },
							glm::vec2{ x1, innerBottom }, glm::vec2{ x0, innerBottom } };
						ctx.Commands().push_back(std::move(fillCmd));
					}
					if (color.A > 0.001f)
						LineSegment(ctx, { x0, y0 }, { x1, y1 }, color, thickness);
				}
				return;
			}

			// ---------------------------------------------------------------------
			//
			//
			//
			// ---------------------------------------------------------------------
			float previousX = 0.0f;
			float previousY = 0.0f;
			bool hasPrevious = false;

			for (int column = 0; column < columns; ++column)
			{
				const size_t begin = (count * static_cast<size_t>(column)) / static_cast<size_t>(columns);
				size_t finish = (count * static_cast<size_t>(column + 1)) / static_cast<size_t>(columns);
				if (finish <= begin)
					finish = begin + 1;
				if (finish > count)
					finish = count;
				if (begin >= count)
					break;

				float low = samples[begin];
				float high = samples[begin];
				for (size_t i = begin + 1; i < finish; ++i)
				{
					if (samples[i] < low) low = samples[i];
					if (samples[i] > high) high = samples[i];
				}

				const float x = m_Rect.X + static_cast<float>(column);
				const float xMid = x + 0.5f;
				const float yHigh = MapY(high);
				const float yLow = std::max(MapY(low), yHigh + 1.0f);
				const float yTrace = MapY(samples[finish - 1]);

				if (withFill && fillColor.A > 0.001f)
				{
					WuiDrawCommand fillCmd;
					fillCmd.Kind = WuiDrawKind::Quad;
					fillCmd.Color = fillColor;
					fillCmd.Vertices = {
						glm::vec2{ x, yTrace }, glm::vec2{ x + 1.0f, yTrace },
						glm::vec2{ x + 1.0f, innerBottom }, glm::vec2{ x, innerBottom } };
					ctx.Commands().push_back(std::move(fillCmd));
				}

				if (color.A > 0.001f && (yLow - yHigh) > 1.5f)
					LineSegment(ctx, { xMid, yHigh }, { xMid, yLow }, color, 1.0f);

				if (color.A > 0.001f)
				{
					if (hasPrevious)
						LineSegment(ctx, { previousX, previousY }, { xMid, yTrace }, color, thickness);
					previousX = xMid;
					previousY = yTrace;
					hasPrevious = true;
				}
			}
		};

		drawSeries(Samples2, SampleCount2, LineColor2, FillSecond, FillColor2, 1.0f);

		if (Style == Kind::Line)
		{
			drawSeries(Samples, SampleCount, LineColor, true, FillColor, 1.5f);
		}
		else if (Style == Kind::Bars && Samples && SampleCount > 0)
		{
			const float slotW = m_Rect.W / static_cast<float>(SampleCount);
			const float barW = (slotW > 2.0f) ? (slotW - 1.0f) : slotW;
			for (size_t i = 0; i < SampleCount; ++i)
			{
				const float barX = m_Rect.X + static_cast<float>(i) * slotW;
				const float y = MapY(Samples[i]);
				const float barH = std::max(0.0f, innerBottom - y);
				if (FillColor.A > 0.001f && barH > 0.0f)
					ctx.Commands().push_back({ WuiDrawKind::Rect, { barX, y, barW, barH }, FillColor });
				if (LineColor.A > 0.001f && barW > 0.0f)
					ctx.Commands().push_back({ WuiDrawKind::Rect, { barX, y, barW, std::min(1.5f, barH > 0.0f ? barH : 1.0f) }, LineColor });
			}
		}

		for (uint32_t i = 0; i < GuideCount && i < kMaxGuides; ++i)
		{
			const Guide& guide = Guides[i];
			if (guide.Color.A <= 0.001f)
				continue;
			if (guide.Value < minVal || guide.Value > maxVal)
				continue;
			const float guideY = MapY(guide.Value);
			LineSegment(ctx, { m_Rect.X, guideY }, { m_Rect.X + m_Rect.W, guideY }, guide.Color, 1.0f);
		}

		if (WarnThreshold >= 0.0f && ThresholdColor.A > 0.001f)
		{
			const float warnY = MapY(WarnThreshold);
			LineSegment(ctx, { m_Rect.X, warnY }, { m_Rect.X + m_Rect.W, warnY }, ThresholdColor, 1.0f);
		}
	}
}
