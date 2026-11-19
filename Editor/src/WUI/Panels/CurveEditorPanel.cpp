#include "World/WUI/WuiLocalization.h"
#include "wldpch.h"
#include "WUI/Panels/CurveEditorPanel.h"
#include "World/WUI/WuiWidgets.h"
#include "World/WUI/Widgets/WuiChrome.h"
#include "World/Core/KeyCodes.h"
#include "World/Utils/Paths.h"
#include "World/Core/Log.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <filesystem>

namespace World
{
	static inline std::string CurveTr(std::string_view key, std::string_view fallback)
	{
		return Wui::Tr(std::string("panel.curve_editor.") + std::string(key), fallback);
	}

	static inline std::string CurveFmt(std::string_view key, std::string_view fallback,
		const std::vector<std::pair<std::string_view, std::string_view>>& args)
	{
		return Wui::TrFormat(std::string("panel.curve_editor.") + std::string(key), fallback, args);
	}

	static inline float MeasureButtonWidth(Wui::WuiContext& ctx, const std::string& label, float minW = 50.0f)
	{
		constexpr float kButtonFontSize = 15.0f;
		constexpr float kButtonPaddingX = 22.0f;
		return std::max(minW, ctx.MeasureTextWidth(label, kButtonFontSize) + kButtonPaddingX);
	}

	static bool SaveCurveToFile(const std::string& filepath, const CubicBezierCurve& curve)
	{
		return curve.SaveToFile(filepath);
	}

	static bool LoadCurveFromFile(const std::string& filepath, CubicBezierCurve& outCurve)
	{
		return outCurve.LoadFromFile(filepath);
	}

	static bool ClipLineSegment2D(glm::vec2& p0, glm::vec2& p1, float minX, float maxX, float minY, float maxY)
	{
		float t0 = 0.0f, t1 = 1.0f;
		const float dx = p1.x - p0.x;
		const float dy = p1.y - p0.y;

		const auto clipTest = [&](float p, float q) -> bool
		{
			if (p < 0.0f)
			{
				const float r = q / p;
				if (r > t1) return false;
				if (r > t0) t0 = r;
			}
			else if (p > 0.0f)
			{
				const float r = q / p;
				if (r < t0) return false;
				if (r < t1) t1 = r;
			}
			else if (q < 0.0f)
			{
				return false;
			}
			return true;
		};

		if (clipTest(-dx, p0.x - minX) &&
			clipTest(dx, maxX - p0.x) &&
			clipTest(-dy, p0.y - minY) &&
			clipTest(dy, maxY - p0.y))
		{
			if (t1 < 1.0f)
			{
				p1.x = p0.x + t1 * dx;
				p1.y = p0.y + t1 * dy;
			}
			if (t0 > 0.0f)
			{
				p0.x = p0.x + t0 * dx;
				p0.y = p0.y + t0 * dy;
			}
			return true;
		}
		return false;
	}

	static void DrawClippedLine(Wui::WuiContext& ctx, glm::vec2 p0, glm::vec2 p1, const Wui::WuiRect& bounds, const Wui::WuiColor& color, float thickness)
	{
		if (ClipLineSegment2D(p0, p1, bounds.X, bounds.X + bounds.W, bounds.Y, bounds.Y + bounds.H))
		{
			Wui::LineSegment(ctx, p0, p1, color, thickness);
		}
	}

	CurveEditorPanel::CurveEditorPanel()
		: m_TangentModeComboOptions({ "Aligned ", "Free ", "Clamped ", "Broken " })
		, m_ExtrapComboOptions({ "Clamp ", "Cycle ", "PingPong ", "Linear " })
	{
		m_Curve = CubicBezierCurve::EaseInOut();
		UpdateTitle();
	}

	void CurveEditorPanel::SetCurve(const CubicBezierCurve& curve)
	{
		m_Curve = curve;
		m_SelectedKeyframeIndex = 0;
		m_IsDirty = true;
		UpdateTitle();
		FrameAll();
	}

	std::filesystem::path CurveEditorPanel::ResolvePhysicalPath(const std::string& path) const
	{
		std::string normalized = path;
		std::replace(normalized.begin(), normalized.end(), '\\', '/');
		if (normalized.empty())
			normalized = "curves/new_curve.wcurve";

		std::string logical = normalized;
		if (logical.rfind("assets/", 0) == 0 || logical.rfind("assets\\", 0) == 0)
			logical = logical.substr(7);
		else if (logical.rfind("engine/", 0) == 0 || logical.rfind("engine\\", 0) == 0)
		{
			std::filesystem::path fromEngine = Paths::EngineContentRoot() / logical.substr(7);
			if (std::filesystem::exists(fromEngine))
				return fromEngine;
		}

		std::filesystem::path p(normalized);
		if (p.is_absolute() && std::filesystem::exists(p))
			return p;

		std::filesystem::path fromAsset = Paths::AssetRoot() / logical;
		if (std::filesystem::exists(fromAsset))
			return fromAsset;

		std::filesystem::path fromProj = Paths::ProjectDir() / logical;
		if (std::filesystem::exists(fromProj))
			return fromProj;

		return fromAsset;
	}

	void CurveEditorPanel::LoadAsset(const std::string& logicalPath)
	{
		std::filesystem::path fullPath = ResolvePhysicalPath(logicalPath);

		CubicBezierCurve loaded;
		if (LoadCurveFromFile(fullPath.string(), loaded))
		{
			m_Curve = loaded;
			std::error_code ec;
			std::filesystem::path rel = std::filesystem::relative(fullPath, Paths::AssetRoot(), ec);
			if (!ec && !rel.empty() && rel.string().find("..") == std::string::npos)
				m_LoadedPath = rel.generic_string();
			else
				m_LoadedPath = logicalPath;

			m_IsDirty = false;
			m_SelectedKeyframeIndex = 0;
			m_StatusFeedback = CurveTr("loaded", "已成功加载曲线资产：") + m_LoadedPath;
			UpdateTitle();
			FrameAll();
		}
		else
		{
			m_StatusFeedback = CurveTr("failed_to_load", "加载曲线资产失败：") + logicalPath;
		}
	}

	bool CurveEditorPanel::SaveAsset()
	{
		if (m_LoadedPath.empty())
		{
			m_LoadedPath = "curves/new_curve.wcurve";
		}

		std::filesystem::path fullPath = ResolvePhysicalPath(m_LoadedPath);
		if (!fullPath.is_absolute() || (fullPath.string().find(Paths::AssetRoot().string()) == std::string::npos
			&& fullPath.string().find(Paths::EngineContentRoot().string()) == std::string::npos))
		{
			if (m_LoadedPath.rfind("engine/", 0) == 0 || m_LoadedPath.rfind("engine\\", 0) == 0)
				fullPath = Paths::EngineContentRoot() / m_LoadedPath.substr(7);
			else
			{
				std::string sub = m_LoadedPath;
				if (sub.rfind("assets/", 0) == 0 || sub.rfind("assets\\", 0) == 0)
					sub = sub.substr(7);
				fullPath = Paths::AssetRoot() / sub;
			}
		}

		std::error_code ec;
		std::filesystem::create_directories(fullPath.parent_path(), ec);

		if (SaveCurveToFile(fullPath.string(), m_Curve))
		{
			m_IsDirty = false;
			std::filesystem::path rel = std::filesystem::relative(fullPath, Paths::AssetRoot(), ec);
			if (!ec && !rel.empty() && rel.string().find("..") == std::string::npos)
				m_LoadedPath = rel.generic_string();
			m_StatusFeedback = CurveTr("saved", "已成功保存曲线资产：") + m_LoadedPath;
			UpdateTitle();
			return true;
		}
		m_StatusFeedback = CurveTr("save_failed", "保存曲线资产失败：") + fullPath.string();
		return false;
	}

	void CurveEditorPanel::Revert()
	{
		if (!m_LoadedPath.empty())
			LoadAsset(m_LoadedPath);
		else
		{
			m_Curve = CubicBezierCurve::EaseInOut();
			m_IsDirty = false;
			m_SelectedKeyframeIndex = 0;
			UpdateTitle();
			FrameAll();
		}
	}

	void CurveEditorPanel::FrameAll()
	{
		if (m_Curve.KeyframeCount() == 0)
		{
			m_ViewMinTime = -0.2f;
			m_ViewMaxTime = 1.2f;
			m_ViewMinValue = -0.2f;
			m_ViewMaxValue = 1.2f;
			return;
		}

		float minT = m_Curve.GetKeyframe(0).Time;
		float maxT = m_Curve.GetKeyframe(0).Time;
		float minV = m_Curve.GetKeyframe(0).Value;
		float maxV = m_Curve.GetKeyframe(0).Value;

		for (size_t i = 0; i < m_Curve.KeyframeCount(); ++i)
		{
			const auto& kf = m_Curve.GetKeyframe(i);
			minT = std::min(minT, kf.Time);
			maxT = std::max(maxT, kf.Time);
			minV = std::min(minV, kf.Value);
			maxV = std::max(maxV, kf.Value);
		}

		float spanT = std::max(maxT - minT, 0.1f);
		float spanV = std::max(maxV - minV, 0.1f);

		m_ViewMinTime = minT - spanT * 0.15f;
		m_ViewMaxTime = maxT + spanT * 0.15f;
		m_ViewMinValue = minV - spanV * 0.15f;
		m_ViewMaxValue = maxV + spanV * 0.15f;
	}

	void CurveEditorPanel::SetSelectedTangentFlat()
	{
		if (m_SelectedKeyframeIndex >= 0 && m_SelectedKeyframeIndex < static_cast<int>(m_Curve.KeyframeCount()))
		{
			auto& kf = m_Curve.GetKeyframeMut(m_SelectedKeyframeIndex);
			kf.InTangent = 0.0f;
			kf.OutTangent = 0.0f;
			kf.Mode = TangentMode::Aligned;
			m_Curve.PrecomputeLut(256);
			m_IsDirty = true;
			UpdateTitle();
		}
	}

	void CurveEditorPanel::SetSelectedTangentLinear()
	{
		if (m_SelectedKeyframeIndex >= 0 && m_SelectedKeyframeIndex < static_cast<int>(m_Curve.KeyframeCount()))
		{
			auto& kf = m_Curve.GetKeyframeMut(m_SelectedKeyframeIndex);
			size_t idx = static_cast<size_t>(m_SelectedKeyframeIndex);
			float inSlope = 0.0f;
			float outSlope = 0.0f;
			if (idx > 0)
			{
				const auto& prev = m_Curve.GetKeyframe(idx - 1);
				float dt = kf.Time - prev.Time;
				if (std::abs(dt) > 1e-5f) inSlope = (kf.Value - prev.Value) / dt;
			}
			if (idx + 1 < m_Curve.KeyframeCount())
			{
				const auto& next = m_Curve.GetKeyframe(idx + 1);
				float dt = next.Time - kf.Time;
				if (std::abs(dt) > 1e-5f) outSlope = (next.Value - kf.Value) / dt;
			}
			kf.InTangent = inSlope;
			kf.OutTangent = outSlope;
			kf.Mode = TangentMode::Broken;
			m_Curve.PrecomputeLut(256);
			m_IsDirty = true;
			UpdateTitle();
		}
	}

	void CurveEditorPanel::SetSelectedTangentSmooth()
	{
		m_Curve.AutoSmoothTangents();
		m_Curve.PrecomputeLut(256);
		m_IsDirty = true;
		UpdateTitle();
	}

	void CurveEditorPanel::SetSelectedTangentStep()
	{
		if (m_SelectedKeyframeIndex >= 0 && m_SelectedKeyframeIndex < static_cast<int>(m_Curve.KeyframeCount()))
		{
			auto& kf = m_Curve.GetKeyframeMut(m_SelectedKeyframeIndex);
			kf.InTangent = 0.0f;
			kf.OutTangent = 9999.0f;
			kf.Mode = TangentMode::Broken;
			m_Curve.PrecomputeLut(256);
			m_IsDirty = true;
			UpdateTitle();
		}
	}

	bool CurveEditorPanel::OnShortcut(uint32_t keyCode, bool ctrl, bool shift, bool alt)
	{
		(void)shift;
		(void)alt;
		if (ctrl && keyCode == KeyCodes::S)
		{
			SaveAsset();
			return true;
		}
		if (keyCode == KeyCodes::F)
		{
			FrameAll();
			return true;
		}
		return false;
	}

	void CurveEditorPanel::UpdateTitle()
	{
		char buf[256];
		if (m_LoadedPath.empty())
		{
			std::string untitled = CurveTr("title_untitled", "曲线编辑器 - [未命名]");
			std::snprintf(buf, sizeof(buf), "%s%s", untitled.c_str(), m_IsDirty ? "*" : "");
		}
		else
		{
			std::string name = std::filesystem::path(m_LoadedPath).filename().string();
			std::string fmt = CurveFmt("title_format", "曲线编辑器 - [{name}]", {{"name", name}});
			std::snprintf(buf, sizeof(buf), "%s%s", fmt.c_str(), m_IsDirty ? "*" : "");
		}
		m_Title = buf;
	}

	float CurveEditorPanel::TimeToScreenX(float t, const Wui::WuiRect& r) const
	{
		float span = m_ViewMaxTime - m_ViewMinTime;
		if (span <= 1e-5f) return r.X;
		return r.X + (t - m_ViewMinTime) / span * r.W;
	}

	float CurveEditorPanel::ValueToScreenY(float v, const Wui::WuiRect& r) const
	{
		float span = m_ViewMaxValue - m_ViewMinValue;
		if (span <= 1e-5f) return r.Y + r.H * 0.5f;
		return r.Y + (1.0f - (v - m_ViewMinValue) / span) * r.H;
	}

	float CurveEditorPanel::ScreenXToTime(float sx, const Wui::WuiRect& r) const
	{
		float span = m_ViewMaxTime - m_ViewMinTime;
		if (r.W <= 1e-5f) return m_ViewMinTime;
		return m_ViewMinTime + (sx - r.X) / r.W * span;
	}

	float CurveEditorPanel::ScreenYToValue(float sy, const Wui::WuiRect& r) const
	{
		float span = m_ViewMaxValue - m_ViewMinValue;
		if (r.H <= 1e-5f) return m_ViewMinValue;
		return m_ViewMinValue + (1.0f - (sy - r.Y) / r.H) * span;
	}
	void CurveEditorPanel::OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host)
	{
		const Wui::WuiTheme& theme = host.Theme();
		Wui::PanelBackground(ctx, rect, theme.PanelBg);
		Wui::WuiId baseId = 0x510000;

		float y = rect.Y + 6.0f;

		const std::vector<std::string> extrapOptions = {
			CurveTr("extrap_clamp", "保持边界 (Clamp)"),
			CurveTr("extrap_cycle", "周期循环 (Cycle)"),
			CurveTr("extrap_pingpong", "往返反射 (PingPong)"),
			CurveTr("extrap_linear", "线性外推 (Linear)")
		};

		const std::vector<std::string> tangentModeOptions = {
			CurveTr("mode_aligned", "对齐联动 (Aligned)"),
			CurveTr("mode_free", "自由独立 (Free)"),
			CurveTr("mode_clamped", "约束切线 (Clamped)"),
			CurveTr("mode_broken", "断开切线 (Broken)")
		};

		Wui::Label(ctx, { rect.X + 12.0f, y + 4.0f }, m_Title, theme.Text, theme.FontSizeTitle);

		float titleW = ctx.MeasureTextWidth(m_Title, theme.FontSizeTitle);
		float actionX = std::max(rect.X + 240.0f, rect.X + 16.0f + titleW + 16.0f);

		const std::string saveLabel = CurveTr("save", "保存");
		const float saveW = MeasureButtonWidth(ctx, saveLabel, 56.0f);
		if (Wui::Button(ctx, baseId++, { actionX, y, saveW, 22.0f }, saveLabel, theme))
		{
			SaveAsset();
			host.MarkDocumentDirty();
		}
		actionX += saveW + 6.0f;

		const std::string revertLabel = CurveTr("revert", "还原");
		const float revertW = MeasureButtonWidth(ctx, revertLabel, 56.0f);
		if (Wui::Button(ctx, baseId++, { actionX, y, revertW, 22.0f }, revertLabel, theme))
		{
			Revert();
		}
		actionX += revertW + 6.0f;

		const std::string frameLabel = CurveTr("frame_all", "适形居中 (F)");
		const float frameW = MeasureButtonWidth(ctx, frameLabel, 90.0f);
		if (Wui::Button(ctx, baseId++, { actionX, y, frameW, 22.0f }, frameLabel, theme))
		{
			FrameAll();
		}
		actionX += frameW + 6.0f;

		std::string snapLabel = m_SnapToGrid
			? CurveTr("snap_on", "网格吸附: 开 (0.05)")
			: CurveTr("snap_off", "网格吸附: 关 (0.05)");
		const float snapW = MeasureButtonWidth(ctx, snapLabel, 120.0f);
		if (Wui::Button(ctx, baseId++, { actionX, y, snapW, 22.0f }, snapLabel, theme))
		{
			m_SnapToGrid = !m_SnapToGrid;
		}
		actionX += snapW + 10.0f;

		if (!m_StatusFeedback.empty())
		{
			Wui::Label(ctx, { actionX, y + 4.0f }, m_StatusFeedback, theme.Success, theme.FontSizeSmall);
		}

		y += 28.0f;

		float toolX = rect.X + 12.0f;
		const std::string tanLabel = CurveTr("tangents_label", "切线模式:");
		Wui::Label(ctx, { toolX, y + 4.0f }, tanLabel, theme.TextMuted, theme.FontSizeSmall);
		toolX += ctx.MeasureTextWidth(tanLabel, theme.FontSizeSmall) + 10.0f;

		const std::string flatLabel = CurveTr("tangent_flat", "水平 (Flat)");
		const float flatW = MeasureButtonWidth(ctx, flatLabel, 80.0f);
		if (Wui::Button(ctx, baseId++, { toolX, y, flatW, 22.0f }, flatLabel, theme)) SetSelectedTangentFlat();
		Wui::Tooltip(ctx, { toolX, y, flatW, 22.0f }, CurveTr("tooltip_flat", "设置关键帧切线为水平 (Flat)"));
		toolX += flatW + 6.0f;

		const std::string linLabel = CurveTr("tangent_linear", "线性 (Linear)");
		const float linW = MeasureButtonWidth(ctx, linLabel, 80.0f);
		if (Wui::Button(ctx, baseId++, { toolX, y, linW, 22.0f }, linLabel, theme)) SetSelectedTangentLinear();
		Wui::Tooltip(ctx, { toolX, y, linW, 22.0f }, CurveTr("tooltip_linear", "设置关键帧切线为线性 (Linear)"));
		toolX += linW + 6.0f;

		const std::string smoothLabel = CurveTr("tangent_smooth", "平滑 (Smooth)");
		const float smoothW = MeasureButtonWidth(ctx, smoothLabel, 86.0f);
		if (Wui::Button(ctx, baseId++, { toolX, y, smoothW, 22.0f }, smoothLabel, theme)) SetSelectedTangentSmooth();
		Wui::Tooltip(ctx, { toolX, y, smoothW, 22.0f }, CurveTr("tooltip_smooth", "设置关键帧切线为平滑 (Smooth)"));
		toolX += smoothW + 6.0f;

		const std::string stepLabel = CurveTr("tangent_step", "阶梯 (Step)");
		const float stepW = MeasureButtonWidth(ctx, stepLabel, 80.0f);
		if (Wui::Button(ctx, baseId++, { toolX, y, stepW, 22.0f }, stepLabel, theme)) SetSelectedTangentStep();
		Wui::Tooltip(ctx, { toolX, y, stepW, 22.0f }, CurveTr("tooltip_step", "设置关键帧切线为阶梯 (Step)"));
		toolX += stepW + 8.0f;

		Wui::LineSegment(ctx, { toolX, y + 2.0f }, { toolX, y + 20.0f }, theme.BorderStrong, 1.0f);
		toolX += 10.0f;

		const std::string preLoopLabel = CurveTr("pre_loop", "前向循环:");
		Wui::Label(ctx, { toolX, y + 4.0f }, preLoopLabel, theme.TextMuted, theme.FontSizeSmall);
		toolX += ctx.MeasureTextWidth(preLoopLabel, theme.FontSizeSmall) + 8.0f;

		int preExtrap = static_cast<int>(m_Curve.PreExtrapolation);
		const float extrapW = 140.0f;
		if (Wui::Combo(ctx, baseId++, { toolX, y, extrapW, 22.0f }, "PreLoopCombo", extrapOptions, preExtrap, theme))
		{
			m_Curve.PreExtrapolation = static_cast<CurveExtrapolation>(preExtrap);
			m_IsDirty = true;
			UpdateTitle();
		}
		toolX += extrapW + 12.0f;

		const std::string postLoopLabel = CurveTr("post_loop", "后向循环:");
		Wui::Label(ctx, { toolX, y + 4.0f }, postLoopLabel, theme.TextMuted, theme.FontSizeSmall);
		toolX += ctx.MeasureTextWidth(postLoopLabel, theme.FontSizeSmall) + 8.0f;

		int postExtrap = static_cast<int>(m_Curve.PostExtrapolation);
		if (Wui::Combo(ctx, baseId++, { toolX, y, extrapW, 22.0f }, "PostLoopCombo", extrapOptions, postExtrap, theme))
		{
			m_Curve.PostExtrapolation = static_cast<CurveExtrapolation>(postExtrap);
			m_IsDirty = true;
			UpdateTitle();
		}
		y += 28.0f;

		const float canvasMarginX = 12.0f;
		const float canvasWidth = std::max(rect.W - canvasMarginX * 2.0f, 100.0f);
		const float bottomBarHeight = 124.0f;
		const float canvasHeight = std::max(rect.H - (y - rect.Y) - bottomBarHeight, 160.0f);
		const Wui::WuiRect canvasRect { rect.X + canvasMarginX, y, canvasWidth, canvasHeight };

		Wui::PanelBackground(ctx, canvasRect, theme.ContentBg, 3.0f);
		Wui::LineSegment(ctx, { canvasRect.X, canvasRect.Y }, { canvasRect.X + canvasRect.W, canvasRect.Y }, theme.Border, 1.0f);
		Wui::LineSegment(ctx, { canvasRect.X, canvasRect.Y + canvasRect.H }, { canvasRect.X + canvasRect.W, canvasRect.Y + canvasRect.H }, theme.Border, 1.0f);
		Wui::LineSegment(ctx, { canvasRect.X, canvasRect.Y }, { canvasRect.X, canvasRect.Y + canvasRect.H }, theme.Border, 1.0f);
		Wui::LineSegment(ctx, { canvasRect.X + canvasRect.W, canvasRect.Y }, { canvasRect.X + canvasRect.W, canvasRect.Y + canvasRect.H }, theme.Border, 1.0f);

		float u0x = TimeToScreenX(0.0f, canvasRect);
		float u1x = TimeToScreenX(1.0f, canvasRect);
		float u0y = ValueToScreenY(0.0f, canvasRect);
		float u1y = ValueToScreenY(1.0f, canvasRect);

		float unitLeft = std::max(std::min(u0x, u1x), canvasRect.X);
		float unitRight = std::min(std::max(u0x, u1x), canvasRect.X + canvasRect.W);
		float unitTop = std::max(std::min(u0y, u1y), canvasRect.Y);
		float unitBottom = std::min(std::max(u0y, u1y), canvasRect.Y + canvasRect.H);

		if (unitRight > unitLeft && unitBottom > unitTop)
		{
			Wui::WuiRect unitRect { unitLeft, unitTop, unitRight - unitLeft, unitBottom - unitTop };
			Wui::WuiColor unitBg = theme.ContentBg;
			Wui::PanelBackground(ctx, unitRect, unitBg, 0.0f);
			DrawClippedLine(ctx, glm::vec2(u0x, u0y), glm::vec2(u1x, u0y), canvasRect, theme.BorderStrong, 1.0f);
			DrawClippedLine(ctx, glm::vec2(u1x, u0y), glm::vec2(u1x, u1y), canvasRect, theme.BorderStrong, 1.0f);
			DrawClippedLine(ctx, glm::vec2(u1x, u1y), glm::vec2(u0x, u1y), canvasRect, theme.BorderStrong, 1.0f);
			DrawClippedLine(ctx, glm::vec2(u0x, u1y), glm::vec2(u0x, u0y), canvasRect, theme.BorderStrong, 1.0f);
			if (u1x - 52.0f >= canvasRect.X && u1y + 2.0f <= canvasRect.Y + canvasRect.H)
				Wui::Label(ctx, { u1x - 52.0f, u1y + 2.0f }, "[1.0, 1.0]", theme.TextDisabled, theme.FontSizeCaption);
		}

		auto calcNiceStep = [](float span, int maxTicks) -> float {
			float rawStep = span / static_cast<float>(maxTicks);
			if (rawStep <= 1e-6f) return 1.0f;
			float exp = std::floor(std::log10(rawStep));
			float frac = rawStep / std::pow(10.0f, exp);
			float nice = 1.0f;
			if (frac > 5.0f) nice = 10.0f;
			else if (frac > 2.0f) nice = 5.0f;
			else if (frac > 1.0f) nice = 2.0f;
			return nice * std::pow(10.0f, exp);
		};

		float stepT = calcNiceStep(m_ViewMaxTime - m_ViewMinTime, 8);
		float stepV = calcNiceStep(m_ViewMaxValue - m_ViewMinValue, 6);

		float startT = std::floor(m_ViewMinTime / stepT) * stepT;
		for (float t = startT; t <= m_ViewMaxTime; t += stepT)
		{
			float sx = TimeToScreenX(t, canvasRect);
			if (sx >= canvasRect.X && sx <= canvasRect.X + canvasRect.W)
			{
				bool isOrigin = std::abs(t) < stepT * 0.001f;
				Wui::WuiColor lineCol = isOrigin ? theme.Accent : theme.Border;
				float thick = isOrigin ? 1.5f : 1.0f;
				Wui::LineSegment(ctx, { sx, canvasRect.Y }, { sx, canvasRect.Y + canvasRect.H }, lineCol, thick);

				char buf[32];
				std::snprintf(buf, sizeof(buf), (std::abs(t) < 0.001f) ? "0.0s" : "%.2gs", t);
				Wui::Label(ctx, { sx + 3.0f, canvasRect.Y + canvasRect.H - 16.0f }, buf, theme.TextDisabled, theme.FontSizeCaption);
			}
		}

		float startV = std::floor(m_ViewMinValue / stepV) * stepV;
		for (float v = startV; v <= m_ViewMaxValue; v += stepV)
		{
			float sy = ValueToScreenY(v, canvasRect);
			if (sy >= canvasRect.Y && sy <= canvasRect.Y + canvasRect.H)
			{
				bool isOrigin = std::abs(v) < stepV * 0.001f;
				Wui::WuiColor lineCol = isOrigin ? theme.Accent : theme.Border;
				float thick = isOrigin ? 1.5f : 1.0f;
				Wui::LineSegment(ctx, { canvasRect.X, sy }, { canvasRect.X + canvasRect.W, sy }, lineCol, thick);

				char buf[32];
				std::snprintf(buf, sizeof(buf), (std::abs(v) < 0.001f) ? "0.0" : "%.2g", v);
				Wui::Label(ctx, { canvasRect.X + 4.0f, sy - 14.0f }, buf, theme.TextDisabled, theme.FontSizeCaption);
			}
		}

		if (m_Curve.KeyframeCount() >= 2)
		{
			float firstT = m_Curve.GetKeyframe(0).Time;
			float lastT = m_Curve.GetKeyframe(m_Curve.KeyframeCount() - 1).Time;
			Wui::WuiColor ghostCol = { theme.Accent.R, theme.Accent.G, theme.Accent.B, 0.35f };

			if (m_ViewMinTime < firstT)
			{
				const int ghostSamples = 60;
				float gT0 = m_ViewMinTime;
				float gT1 = firstT;
				glm::vec2 gPrev { TimeToScreenX(gT0, canvasRect), ValueToScreenY(m_Curve.Evaluate(gT0), canvasRect) };
				for (int i = 1; i <= ghostSamples; ++i)
				{
					float curT = gT0 + (gT1 - gT0) * (static_cast<float>(i) / ghostSamples);
					glm::vec2 gCur { TimeToScreenX(curT, canvasRect), ValueToScreenY(m_Curve.Evaluate(curT), canvasRect) };
					if (i % 2 == 1) DrawClippedLine(ctx, gPrev, gCur, canvasRect, ghostCol, 1.5f);
					gPrev = gCur;
				}
			}

			if (m_ViewMaxTime > lastT)
			{
				const int ghostSamples = 60;
				float gT0 = lastT;
				float gT1 = m_ViewMaxTime;
				glm::vec2 gPrev { TimeToScreenX(gT0, canvasRect), ValueToScreenY(m_Curve.Evaluate(gT0), canvasRect) };
				for (int i = 1; i <= ghostSamples; ++i)
				{
					float curT = gT0 + (gT1 - gT0) * (static_cast<float>(i) / ghostSamples);
					glm::vec2 gCur { TimeToScreenX(curT, canvasRect), ValueToScreenY(m_Curve.Evaluate(curT), canvasRect) };
					if (i % 2 == 1) DrawClippedLine(ctx, gPrev, gCur, canvasRect, ghostCol, 1.5f);
					gPrev = gCur;
				}
			}
		}

		const int numSamples = std::clamp(static_cast<int>(canvasRect.W / 2.5f), 80, 500);
		float tStart = ScreenXToTime(canvasRect.X, canvasRect);
		glm::vec2 prevPt { canvasRect.X, ValueToScreenY(m_Curve.Evaluate(tStart), canvasRect) };
		for (int i = 1; i <= numSamples; ++i)
		{
			float sx = canvasRect.X + (static_cast<float>(i) / numSamples) * canvasRect.W;
			float t = ScreenXToTime(sx, canvasRect);
			float val = m_Curve.Evaluate(t);
			glm::vec2 currPt { sx, ValueToScreenY(val, canvasRect) };
			DrawClippedLine(ctx, prevPt, currPt, canvasRect, theme.Accent, 2.5f);
			prevPt = currPt;
		}

		const bool hasSelectedKf = (m_SelectedKeyframeIndex >= 0 && m_SelectedKeyframeIndex < static_cast<int>(m_Curve.KeyframeCount()));
		glm::vec2 inHandleScreenPos { 0.0f, 0.0f };
		glm::vec2 outHandleScreenPos { 0.0f, 0.0f };
		glm::vec2 selectedKfScreenPt { 0.0f, 0.0f };

		const glm::vec2 mousePos = ctx.Input().MousePos;
		const bool inCanvas = canvasRect.Contains(mousePos);
		m_HoveredKeyframeIndex = -1;
		m_HoveredInHandle = false;
		m_HoveredOutHandle = false;

		for (size_t k = 0; k < m_Curve.KeyframeCount(); ++k)
		{
			const auto& kf = m_Curve.GetKeyframe(k);
			float ptX = TimeToScreenX(kf.Time, canvasRect);
			float ptY = ValueToScreenY(kf.Value, canvasRect);
			glm::vec2 ptPos { ptX, ptY };

			bool isSel = (static_cast<int>(k) == m_SelectedKeyframeIndex);
			bool isHover = inCanvas && (glm::distance(mousePos, ptPos) <= 7.0f);
			if (isHover) m_HoveredKeyframeIndex = static_cast<int>(k);

			if (ptX >= canvasRect.X - 8.0f && ptX <= canvasRect.X + canvasRect.W + 8.0f &&
				ptY >= canvasRect.Y - 8.0f && ptY <= canvasRect.Y + canvasRect.H + 8.0f)
			{
				if (isSel)
				{
					selectedKfScreenPt = ptPos;
					DrawClippedLine(ctx, glm::vec2(ptX - 7.0f, ptY), glm::vec2(ptX, ptY - 7.0f), canvasRect, theme.Accent, 2.0f);
					DrawClippedLine(ctx, glm::vec2(ptX, ptY - 7.0f), glm::vec2(ptX + 7.0f, ptY), canvasRect, theme.Accent, 2.0f);
					DrawClippedLine(ctx, glm::vec2(ptX + 7.0f, ptY), glm::vec2(ptX, ptY + 7.0f), canvasRect, theme.Accent, 2.0f);
					DrawClippedLine(ctx, glm::vec2(ptX, ptY + 7.0f), glm::vec2(ptX - 7.0f, ptY), canvasRect, theme.Accent, 2.0f);
				}

				Wui::WuiColor fillCol = isSel ? theme.Warning : (isHover ? theme.Accent : theme.Text);
				DrawClippedLine(ctx, glm::vec2(ptX - 4.0f, ptY), glm::vec2(ptX, ptY - 4.0f), canvasRect, fillCol, 2.0f);
				DrawClippedLine(ctx, glm::vec2(ptX, ptY - 4.0f), glm::vec2(ptX + 4.0f, ptY), canvasRect, fillCol, 2.0f);
				DrawClippedLine(ctx, glm::vec2(ptX + 4.0f, ptY), glm::vec2(ptX, ptY + 4.0f), canvasRect, fillCol, 2.0f);
				DrawClippedLine(ctx, glm::vec2(ptX, ptY + 4.0f), glm::vec2(ptX - 4.0f, ptY), canvasRect, fillCol, 2.0f);
			}
		}

		if (hasSelectedKf)
		{
			const auto& selKf = m_Curve.GetKeyframe(m_SelectedKeyframeIndex);
			const float handlePixelLength = 48.0f;

			float inSx = selectedKfScreenPt.x - handlePixelLength;
			float inT = ScreenXToTime(inSx, canvasRect);
			float inVal = selKf.Value - selKf.InTangent * (selKf.Time - inT);
			float inSy = ValueToScreenY(inVal, canvasRect);
			inHandleScreenPos = { inSx, inSy };

			float outSx = selectedKfScreenPt.x + handlePixelLength;
			float outT = ScreenXToTime(outSx, canvasRect);
			float outVal = selKf.Value + selKf.OutTangent * (outT - selKf.Time);
			float outSy = ValueToScreenY(outVal, canvasRect);
			outHandleScreenPos = { outSx, outSy };

			m_HoveredInHandle = inCanvas && (glm::distance(mousePos, inHandleScreenPos) <= 7.0f);
			m_HoveredOutHandle = inCanvas && (glm::distance(mousePos, outHandleScreenPos) <= 7.0f);

			Wui::WuiColor inColor = m_HoveredInHandle ? theme.Warning : theme.Info;
			Wui::WuiColor outColor = m_HoveredOutHandle ? theme.Warning : theme.Accent;

			DrawClippedLine(ctx, selectedKfScreenPt, inHandleScreenPos, canvasRect, inColor, 1.5f);
			DrawClippedLine(ctx, selectedKfScreenPt, outHandleScreenPos, canvasRect, outColor, 1.5f);

			auto drawHandleCircle = [&](glm::vec2 hp, const Wui::WuiColor& c, bool hover) {
				float r = hover ? 5.0f : 3.5f;
				DrawClippedLine(ctx, glm::vec2(hp.x - r, hp.y), glm::vec2(hp.x, hp.y - r), canvasRect, c, 2.0f);
				DrawClippedLine(ctx, glm::vec2(hp.x, hp.y - r), glm::vec2(hp.x + r, hp.y), canvasRect, c, 2.0f);
				DrawClippedLine(ctx, glm::vec2(hp.x + r, hp.y), glm::vec2(hp.x, hp.y + r), canvasRect, c, 2.0f);
				DrawClippedLine(ctx, glm::vec2(hp.x, hp.y + r), glm::vec2(hp.x - r, hp.y), canvasRect, c, 2.0f);
			};
			drawHandleCircle(inHandleScreenPos, inColor, m_HoveredInHandle);
			drawHandleCircle(outHandleScreenPos, outColor, m_HoveredOutHandle);
		}

		if (m_IsPlaying)
		{
			m_PreviewT += 0.016f * m_PlaySpeed;
			if (m_PreviewT > 1.0f) m_PreviewT = std::fmod(m_PreviewT, 1.0f);
		}

		m_EvaluatedValue = m_Curve.Evaluate(m_PreviewT);
		float playheadX = TimeToScreenX(m_PreviewT, canvasRect);
		float playheadY = ValueToScreenY(m_EvaluatedValue, canvasRect);

		if (playheadX >= canvasRect.X && playheadX <= canvasRect.X + canvasRect.W)
		{
			Wui::LineSegment(ctx, { playheadX, canvasRect.Y }, { playheadX, canvasRect.Y + canvasRect.H }, theme.Success, 1.5f);
			DrawClippedLine(ctx, glm::vec2(playheadX - 5.0f, canvasRect.Y), glm::vec2(playheadX + 5.0f, canvasRect.Y), canvasRect, theme.Success, 2.0f);
			DrawClippedLine(ctx, glm::vec2(playheadX + 5.0f, canvasRect.Y), glm::vec2(playheadX, canvasRect.Y + 8.0f), canvasRect, theme.Success, 2.0f);
			DrawClippedLine(ctx, glm::vec2(playheadX, canvasRect.Y + 8.0f), glm::vec2(playheadX - 5.0f, canvasRect.Y), canvasRect, theme.Success, 2.0f);

			if (playheadY >= canvasRect.Y && playheadY <= canvasRect.Y + canvasRect.H)
			{
				DrawClippedLine(ctx, glm::vec2(playheadX - 4.0f, playheadY), glm::vec2(playheadX + 4.0f, playheadY), canvasRect, theme.Success, 2.5f);
				DrawClippedLine(ctx, glm::vec2(playheadX, playheadY - 4.0f), glm::vec2(playheadX, playheadY + 4.0f), canvasRect, theme.Success, 2.5f);
			}
		}

		if (inCanvas && !m_IsPanning && !m_IsDraggingKeyframe && !m_IsDraggingInHandle && !m_IsDraggingOutHandle)
		{
			Wui::WuiColor crosshairCol { theme.BorderStrong.R, theme.BorderStrong.G, theme.BorderStrong.B, 0.4f };
			Wui::LineSegment(ctx, { mousePos.x, canvasRect.Y }, { mousePos.x, canvasRect.Y + canvasRect.H }, crosshairCol, 1.0f);
			Wui::LineSegment(ctx, { canvasRect.X, mousePos.y }, { canvasRect.X + canvasRect.W, mousePos.y }, crosshairCol, 1.0f);

			float hoverT = ScreenXToTime(mousePos.x, canvasRect);
			float hoverV = ScreenYToValue(mousePos.y, canvasRect);
			char hudBuf[64];
			std::snprintf(hudBuf, sizeof(hudBuf), "T: %.3fs | V: %.3f", hoverT, hoverV);

			float hudX = std::min(mousePos.x + 12.0f, canvasRect.X + canvasRect.W - 120.0f);
			float hudY = std::max(mousePos.y - 20.0f, canvasRect.Y + 4.0f);
			Wui::WuiRect hudRect { hudX, hudY, 114.0f, 18.0f };
			Wui::PanelBackground(ctx, hudRect, theme.PanelBg, 2.0f);
			Wui::Label(ctx, { hudX + 4.0f, hudY + 2.0f }, hudBuf, theme.Text, theme.FontSizeCaption);
		}

		if (ctx.Input().MouseClicked[2] && inCanvas)
		{
			m_IsPanning = true;
			m_PanStartMouse = mousePos;
			m_PanStartMinTime = m_ViewMinTime;
			m_PanStartMaxTime = m_ViewMaxTime;
			m_PanStartMinValue = m_ViewMinValue;
			m_PanStartMaxValue = m_ViewMaxValue;
		}
		else if (m_IsPanning)
		{
			if (ctx.Input().MouseDown[2])
			{
				float dx = mousePos.x - m_PanStartMouse.x;
				float dy = mousePos.y - m_PanStartMouse.y;
				float spanT = m_PanStartMaxTime - m_PanStartMinTime;
				float spanV = m_PanStartMaxValue - m_PanStartMinValue;
				float dt = -dx / canvasRect.W * spanT;
				float dv = dy / canvasRect.H * spanV;
				m_ViewMinTime = m_PanStartMinTime + dt;
				m_ViewMaxTime = m_PanStartMaxTime + dt;
				m_ViewMinValue = m_PanStartMinValue + dv;
				m_ViewMaxValue = m_PanStartMaxValue + dv;
			}
			else
			{
				m_IsPanning = false;
			}
		}

		if (ctx.Input().MouseDoubleClicked[2] && inCanvas)
		{
			FrameAll();
		}

		if (inCanvas && ctx.Input().Wheel != 0.0f)
		{
			float wheel = ctx.Input().Wheel;
			float zoomFactor = (wheel > 0.0f) ? 0.85f : 1.15f;
			float mouseT = ScreenXToTime(mousePos.x, canvasRect);
			float mouseV = ScreenYToValue(mousePos.y, canvasRect);
			m_ViewMinTime = mouseT + (m_ViewMinTime - mouseT) * zoomFactor;
			m_ViewMaxTime = mouseT + (m_ViewMaxTime - mouseT) * zoomFactor;
			m_ViewMinValue = mouseV + (m_ViewMinValue - mouseV) * zoomFactor;
			m_ViewMaxValue = mouseV + (m_ViewMaxValue - mouseV) * zoomFactor;
		}

		if (ctx.Input().MouseClicked[1] && inCanvas)
		{
			m_ContextMenuPos = mousePos;
			m_ContextMenuTime = ScreenXToTime(mousePos.x, canvasRect);
			m_ContextMenuValue = ScreenYToValue(mousePos.y, canvasRect);

			m_ContextMenuOnKeyframe = false;
			for (size_t k = 0; k < m_Curve.KeyframeCount(); ++k)
			{
				const auto& kf = m_Curve.GetKeyframe(k);
				glm::vec2 kfPos { TimeToScreenX(kf.Time, canvasRect), ValueToScreenY(kf.Value, canvasRect) };
				if (glm::distance(mousePos, kfPos) <= 8.0f)
				{
					m_SelectedKeyframeIndex = static_cast<int>(k);
					m_ContextMenuOnKeyframe = true;
					break;
				}
			}
			ctx.OpenPopup(Wui::HashId("curve_editor.context_menu"));
		}

		if (ctx.Input().MouseClicked[0] && inCanvas)
		{
			bool hit = false;

			if (hasSelectedKf)
			{
				if (glm::distance(mousePos, inHandleScreenPos) <= 9.0f)
				{
					m_IsDraggingInHandle = true;
					m_DragStartMouse = mousePos;
					hit = true;
				}
				else if (glm::distance(mousePos, outHandleScreenPos) <= 9.0f)
				{
					m_IsDraggingOutHandle = true;
					m_DragStartMouse = mousePos;
					hit = true;
				}
			}

			if (!hit)
			{
				for (size_t k = 0; k < m_Curve.KeyframeCount(); ++k)
				{
					const auto& kf = m_Curve.GetKeyframe(k);
					glm::vec2 kfPos { TimeToScreenX(kf.Time, canvasRect), ValueToScreenY(kf.Value, canvasRect) };
					if (glm::distance(mousePos, kfPos) <= 9.0f)
					{
						m_SelectedKeyframeIndex = static_cast<int>(k);
						m_IsDraggingKeyframe = true;
						m_DragStartMouse = mousePos;
						m_DragKeyframeStartTime = kf.Time;
						m_DragKeyframeStartVal = kf.Value;
						hit = true;
						break;
					}
				}
			}

			if (!hit && ctx.Input().MouseDoubleClicked[0])
			{
				float addT = ScreenXToTime(mousePos.x, canvasRect);
				float addV = ScreenYToValue(mousePos.y, canvasRect);
				if (m_SnapToGrid)
				{
					addT = std::round(addT / m_SnapTimeStep) * m_SnapTimeStep;
					addV = std::round(addV / m_SnapValStep) * m_SnapValStep;
				}
				Keyframe newKf(addT, addV, 0.0f, 0.0f, TangentMode::Aligned);
				size_t newIdx = m_Curve.AddKeyframe(newKf);
				m_Curve.PrecomputeLut(256);
				m_SelectedKeyframeIndex = static_cast<int>(newIdx);
				m_IsDirty = true;
				UpdateTitle();
				host.MarkDocumentDirty();
			}
		}

		if (ctx.Input().MouseDown[0] && hasSelectedKf)
		{
			auto& mutKf = m_Curve.GetKeyframeMut(m_SelectedKeyframeIndex);

			if (m_IsDraggingInHandle)
			{
				float curT = ScreenXToTime(mousePos.x, canvasRect);
				float curV = ScreenYToValue(mousePos.y, canvasRect);
				float dt = curT - mutKf.Time;
				float dv = curV - mutKf.Value;
				if (std::abs(dt) > 1e-4f)
				{
					float slope = dv / dt;
					mutKf.InTangent = slope;
					if (mutKf.Mode == TangentMode::Aligned)
						mutKf.OutTangent = slope;
					m_Curve.PrecomputeLut(256);
					m_IsDirty = true;
					UpdateTitle();
				}
			}
			else if (m_IsDraggingOutHandle)
			{
				float curT = ScreenXToTime(mousePos.x, canvasRect);
				float curV = ScreenYToValue(mousePos.y, canvasRect);
				float dt = curT - mutKf.Time;
				float dv = curV - mutKf.Value;
				if (std::abs(dt) > 1e-4f)
				{
					float slope = dv / dt;
					mutKf.OutTangent = slope;
					if (mutKf.Mode == TangentMode::Aligned)
						mutKf.InTangent = slope;
					m_Curve.PrecomputeLut(256);
					m_IsDirty = true;
					UpdateTitle();
				}
			}
			else if (m_IsDraggingKeyframe)
			{
				float curT = ScreenXToTime(mousePos.x, canvasRect);
				float curV = ScreenYToValue(mousePos.y, canvasRect);
				float startT = ScreenXToTime(m_DragStartMouse.x, canvasRect);
				float startV = ScreenYToValue(m_DragStartMouse.y, canvasRect);
				float dt = curT - startT;
				float dv = curV - startV;

				float newT = m_DragKeyframeStartTime + dt;
				float newV = m_DragKeyframeStartVal + dv;

				if (ctx.Input().Shift)
				{
					if (std::abs(mousePos.x - m_DragStartMouse.x) > std::abs(mousePos.y - m_DragStartMouse.y))
						newV = m_DragKeyframeStartVal;
					else
						newT = m_DragKeyframeStartTime;
				}

				if (m_SnapToGrid)
				{
					newT = std::round(newT / m_SnapTimeStep) * m_SnapTimeStep;
					newV = std::round(newV / m_SnapValStep) * m_SnapValStep;
				}

				size_t idx = static_cast<size_t>(m_SelectedKeyframeIndex);
				float minT = (idx > 0) ? m_Curve.GetKeyframe(idx - 1).Time + 0.001f : -100.0f;
				float maxT = (idx + 1 < m_Curve.KeyframeCount()) ? m_Curve.GetKeyframe(idx + 1).Time - 0.001f : 100.0f;
				mutKf.Time = std::clamp(newT, minT, maxT);
				mutKf.Value = newV;
				m_Curve.PrecomputeLut(256);
				m_IsDirty = true;
				UpdateTitle();
			}
		}

		if (ctx.Input().MouseReleased[0])
		{
			m_IsDraggingKeyframe = false;
			m_IsDraggingInHandle = false;
			m_IsDraggingOutHandle = false;
		}

		if (inCanvas && (ctx.WasKeyPressed(KeyCodes::Delete) || ctx.WasKeyPressed(KeyCodes::Backspace)))
		{
			if (hasSelectedKf)
			{
				m_Curve.RemoveKeyframe(m_SelectedKeyframeIndex);
				m_Curve.PrecomputeLut(256);
				if (m_SelectedKeyframeIndex >= static_cast<int>(m_Curve.KeyframeCount()))
					m_SelectedKeyframeIndex = static_cast<int>(m_Curve.KeyframeCount()) - 1;
				m_IsDirty = true;
				UpdateTitle();
				host.MarkDocumentDirty();
			}
		}

		if (inCanvas && ctx.WasKeyPressed(KeyCodes::F))
		{
			FrameAll();
		}

		y += canvasHeight + 10.0f;
		float bottomX = rect.X + 12.0f;

		const std::string playIcon = m_IsPlaying ? CurveTr("pause", "|| 暂停") : CurveTr("play", "> 播放");
		const float playBtnW = MeasureButtonWidth(ctx, playIcon, 66.0f);
		if (Wui::Button(ctx, baseId++, { bottomX, y, playBtnW, 22.0f }, playIcon, theme))
		{
			m_IsPlaying = !m_IsPlaying;
		}
		bottomX += playBtnW + 10.0f;

		const std::string evalTimeLabel = CurveTr("eval_time", "采样时间 (s):");
		Wui::Label(ctx, { bottomX, y + 4.0f }, evalTimeLabel, theme.TextMuted, theme.FontSizeSmall);
		bottomX += ctx.MeasureTextWidth(evalTimeLabel, theme.FontSizeSmall) + 6.0f;

		if (Wui::DragFloat(ctx, baseId++, { bottomX, y, 76.0f, 22.0f }, m_PreviewT, 0.01f, 0.0f, 100.0f, theme))
		{
			m_EvaluatedValue = m_Curve.Evaluate(m_PreviewT);
		}
		bottomX += 82.0f;

		char evalValBuf[32];
		std::snprintf(evalValBuf, sizeof(evalValBuf), "%.3f", m_EvaluatedValue);
		std::string evalBuf = CurveFmt("eval_value", "f(t) = {val}", {{"val", evalValBuf}});
		Wui::Label(ctx, { bottomX, y + 4.0f }, evalBuf, theme.Text, theme.FontSizeSmall);
		bottomX += std::max(80.0f, ctx.MeasureTextWidth(evalBuf, theme.FontSizeSmall) + 12.0f);

		const std::string addKeyText = CurveTr("add_key_eval", "+ 在采样时间处打点");
		const float addKeyW = MeasureButtonWidth(ctx, addKeyText, 130.0f);
		if (Wui::Button(ctx, baseId++, { bottomX, y, addKeyW, 22.0f }, addKeyText, theme))
		{
			Keyframe newKf(m_PreviewT, m_EvaluatedValue, 0.0f, 0.0f, TangentMode::Aligned);
			size_t newIdx = m_Curve.AddKeyframe(newKf);
			m_Curve.PrecomputeLut(256);
			m_SelectedKeyframeIndex = static_cast<int>(newIdx);
			m_IsDirty = true;
			UpdateTitle();
			host.MarkDocumentDirty();
		}
		y += 26.0f;

		if (m_Curve.KeyframeCount() > 0)
		{
			if (m_SelectedKeyframeIndex >= static_cast<int>(m_Curve.KeyframeCount()))
				m_SelectedKeyframeIndex = static_cast<int>(m_Curve.KeyframeCount()) - 1;
			if (m_SelectedKeyframeIndex < 0)
				m_SelectedKeyframeIndex = 0;

			auto& selectedKf = m_Curve.GetKeyframeMut(m_SelectedKeyframeIndex);
			float kfRowX = rect.X + 12.0f;

			std::string kfTitle = CurveFmt("kf_header", "关键帧 #{index}/{total}:",
				{{"index", std::to_string(m_SelectedKeyframeIndex + 1)},
				 {"total", std::to_string(m_Curve.KeyframeCount())}});
			Wui::Label(ctx, { kfRowX, y + 4.0f }, kfTitle, theme.Text, theme.FontSizeSmall);
			kfRowX += ctx.MeasureTextWidth(kfTitle, theme.FontSizeSmall) + 8.0f;

			if (Wui::Button(ctx, baseId++, { kfRowX, y, 24.0f, 22.0f }, "<", theme))
			{
				if (m_SelectedKeyframeIndex > 0) m_SelectedKeyframeIndex--;
			}
			kfRowX += 28.0f;
			if (Wui::Button(ctx, baseId++, { kfRowX, y, 24.0f, 22.0f }, ">", theme))
			{
				if (m_SelectedKeyframeIndex + 1 < static_cast<int>(m_Curve.KeyframeCount())) m_SelectedKeyframeIndex++;
			}
			kfRowX += 32.0f;

			int curMode = static_cast<int>(selectedKf.Mode);
			const float kfModeW = 140.0f;
			if (Wui::Combo(ctx, baseId++, { kfRowX, y, kfModeW, 22.0f }, "KfModeCombo", tangentModeOptions, curMode, theme))
			{
				selectedKf.Mode = static_cast<TangentMode>(curMode);
				if (selectedKf.Mode == TangentMode::Aligned)
					selectedKf.InTangent = selectedKf.OutTangent;
				m_Curve.PrecomputeLut(256);
				m_IsDirty = true;
				UpdateTitle();
			}
			kfRowX += kfModeW + 8.0f;

			const std::string timeLabel = CurveTr("time", "时间 (s):");
			Wui::Label(ctx, { kfRowX, y + 4.0f }, timeLabel, theme.TextMuted, theme.FontSizeSmall);
			kfRowX += ctx.MeasureTextWidth(timeLabel, theme.FontSizeSmall) + 6.0f;
			if (Wui::DragFloat(ctx, baseId++, { kfRowX, y, 76.0f, 22.0f }, selectedKf.Time, 0.01f, 0.0f, 0.0f, theme))
			{
				m_Curve.PrecomputeLut(256);
				m_IsDirty = true;
				UpdateTitle();
			}
			kfRowX += 82.0f;

			const std::string valLabel = CurveTr("value", "数值:");
			Wui::Label(ctx, { kfRowX, y + 4.0f }, valLabel, theme.TextMuted, theme.FontSizeSmall);
			kfRowX += ctx.MeasureTextWidth(valLabel, theme.FontSizeSmall) + 6.0f;
			if (Wui::DragFloat(ctx, baseId++, { kfRowX, y, 76.0f, 22.0f }, selectedKf.Value, 0.01f, 0.0f, 0.0f, theme))
			{
				m_Curve.PrecomputeLut(256);
				m_IsDirty = true;
				UpdateTitle();
			}
			kfRowX += 82.0f;

			const std::string inTanLabel = CurveTr("in_tan", "入切线:");
			Wui::Label(ctx, { kfRowX, y + 4.0f }, inTanLabel, theme.TextMuted, theme.FontSizeSmall);
			kfRowX += ctx.MeasureTextWidth(inTanLabel, theme.FontSizeSmall) + 6.0f;
			if (Wui::DragFloat(ctx, baseId++, { kfRowX, y, 70.0f, 22.0f }, selectedKf.InTangent, 0.05f, 0.0f, 0.0f, theme))
			{
				if (selectedKf.Mode == TangentMode::Aligned) selectedKf.OutTangent = selectedKf.InTangent;
				m_Curve.PrecomputeLut(256);
				m_IsDirty = true;
				UpdateTitle();
			}
			kfRowX += 76.0f;

			const std::string outTanLabel = CurveTr("out_tan", "出切线:");
			Wui::Label(ctx, { kfRowX, y + 4.0f }, outTanLabel, theme.TextMuted, theme.FontSizeSmall);
			kfRowX += ctx.MeasureTextWidth(outTanLabel, theme.FontSizeSmall) + 6.0f;
			if (Wui::DragFloat(ctx, baseId++, { kfRowX, y, 70.0f, 22.0f }, selectedKf.OutTangent, 0.05f, 0.0f, 0.0f, theme))
			{
				if (selectedKf.Mode == TangentMode::Aligned) selectedKf.InTangent = selectedKf.OutTangent;
				m_Curve.PrecomputeLut(256);
				m_IsDirty = true;
				UpdateTitle();
			}
			kfRowX += 76.0f;

			const std::string delLabel = CurveTr("delete_key", "删除");
			const float delW = MeasureButtonWidth(ctx, delLabel, 56.0f);
			if (Wui::Button(ctx, baseId++, { kfRowX, y, delW, 22.0f }, delLabel, theme))
			{
				m_Curve.RemoveKeyframe(m_SelectedKeyframeIndex);
				m_Curve.PrecomputeLut(256);
				if (m_SelectedKeyframeIndex >= static_cast<int>(m_Curve.KeyframeCount()))
					m_SelectedKeyframeIndex = static_cast<int>(m_Curve.KeyframeCount()) - 1;
				m_IsDirty = true;
				UpdateTitle();
				host.MarkDocumentDirty();
			}
		}
		y += 26.0f;

		Wui::WuiRect footerRect { rect.X + 12.0f, y, rect.W - 24.0f, 20.0f };
		Wui::PanelBackground(ctx, footerRect, theme.HoverBg, 2.0f);

		std::string guideText = CurveTr("guide", "[中键拖拽] 平移画布   [滚轮] 缩放视图   [右键] 快捷菜单   [F] 适形居中   [双击画布] 新增关键帧   [Delete] 删除关键帧   [Shift] 锁定单轴   [Ctrl+S] 保存");
		Wui::Label(ctx, { footerRect.X + 8.0f, footerRect.Y + 3.0f }, guideText, theme.TextDisabled, theme.FontSizeCaption);

		Wui::WuiId contextMenuId = Wui::HashId("curve_editor.context_menu");
		Wui::WuiRect menuPanel;
		size_t menuItemsCount = m_ContextMenuOnKeyframe ? 9u : 8u;

		if (Wui::BeginContextMenu(ctx, contextMenuId, m_ContextMenuPos, 240.0f, menuItemsCount, &menuPanel, theme))
		{
			float itemY = menuPanel.Y + 4.0f;
			auto nextItem = [&itemY, &menuPanel]()
			{
				Wui::WuiRect item { menuPanel.X + 4.0f, itemY, menuPanel.W - 8.0f, 22.0f };
				itemY += 22.0f;
				return item;
			};

			if (m_ContextMenuOnKeyframe && hasSelectedKf)
			{
				if (Wui::ContextMenuItem(ctx, Wui::HashId("ctx.flat"), nextItem(), CurveTr("ctx_tan_flat", "切线模式: 水平 (Flat)"), theme))
				{
					SetSelectedTangentFlat();
					host.MarkDocumentDirty();
					ctx.CloseAllPopups();
				}
				if (Wui::ContextMenuItem(ctx, Wui::HashId("ctx.linear"), nextItem(), CurveTr("ctx_tan_linear", "切线模式: 线性 (Linear)"), theme))
				{
					SetSelectedTangentLinear();
					host.MarkDocumentDirty();
					ctx.CloseAllPopups();
				}
				if (Wui::ContextMenuItem(ctx, Wui::HashId("ctx.smooth"), nextItem(), CurveTr("ctx_tan_smooth", "切线模式: 平滑 (Smooth)"), theme))
				{
					SetSelectedTangentSmooth();
					host.MarkDocumentDirty();
					ctx.CloseAllPopups();
				}
				if (Wui::ContextMenuItem(ctx, Wui::HashId("ctx.step"), nextItem(), CurveTr("ctx_tan_step", "切线模式: 阶梯 (Step)"), theme))
				{
					SetSelectedTangentStep();
					host.MarkDocumentDirty();
					ctx.CloseAllPopups();
				}

				Wui::ContextMenuSeparator(ctx, nextItem(), theme);

				auto& kf = m_Curve.GetKeyframeMut(m_SelectedKeyframeIndex);
				if (Wui::ContextMenuToggleItem(ctx, Wui::HashId("ctx.mode_aligned"), nextItem(), CurveTr("ctx_mode_aligned", "手柄联动: 对齐 (Aligned)"), kf.Mode == TangentMode::Aligned, theme))
				{
					kf.Mode = TangentMode::Aligned;
					kf.InTangent = kf.OutTangent;
					m_Curve.PrecomputeLut(256);
					m_IsDirty = true;
					UpdateTitle();
					host.MarkDocumentDirty();
					ctx.CloseAllPopups();
				}
				if (Wui::ContextMenuToggleItem(ctx, Wui::HashId("ctx.mode_broken"), nextItem(), CurveTr("ctx_mode_broken", "手柄联动: 断开 (Broken)"), kf.Mode == TangentMode::Broken, theme))
				{
					kf.Mode = TangentMode::Broken;
					m_IsDirty = true;
					UpdateTitle();
					host.MarkDocumentDirty();
					ctx.CloseAllPopups();
				}

				Wui::ContextMenuSeparator(ctx, nextItem(), theme);

				if (Wui::ContextMenuItem(ctx, Wui::HashId("ctx.del"), nextItem(), CurveTr("ctx_delete_kf", "删除关键帧"), theme))
				{
					m_Curve.RemoveKeyframe(m_SelectedKeyframeIndex);
					m_Curve.PrecomputeLut(256);
					if (m_SelectedKeyframeIndex >= static_cast<int>(m_Curve.KeyframeCount()))
						m_SelectedKeyframeIndex = static_cast<int>(m_Curve.KeyframeCount()) - 1;
					m_IsDirty = true;
					UpdateTitle();
					host.MarkDocumentDirty();
					ctx.CloseAllPopups();
				}
			}
			else
			{
				char tBuf[32], vBuf[32];
				std::snprintf(tBuf, sizeof(tBuf), "%.2f", m_ContextMenuTime);
				std::snprintf(vBuf, sizeof(vBuf), "%.2f", m_ContextMenuValue);
				std::string addLabel = CurveFmt("ctx_add_kf", "添加关键帧 (t={t}, v={v})", {{"t", tBuf}, {"v", vBuf}});
				if (Wui::ContextMenuItem(ctx, Wui::HashId("ctx.add_key"), nextItem(), addLabel, theme))
				{
					float addT = m_ContextMenuTime;
					float addV = m_ContextMenuValue;
					if (m_SnapToGrid)
					{
						addT = std::round(addT / m_SnapTimeStep) * m_SnapTimeStep;
						addV = std::round(addV / m_SnapValStep) * m_SnapValStep;
					}
					Keyframe newKf(addT, addV, 0.0f, 0.0f, TangentMode::Aligned);
					size_t newIdx = m_Curve.AddKeyframe(newKf);
					m_Curve.PrecomputeLut(256);
					m_SelectedKeyframeIndex = static_cast<int>(newIdx);
					m_IsDirty = true;
					UpdateTitle();
					host.MarkDocumentDirty();
					ctx.CloseAllPopups();
				}

				Wui::ContextMenuSeparator(ctx, nextItem(), theme);

				if (Wui::ContextMenuItem(ctx, Wui::HashId("ctx.frame_all"), nextItem(), CurveTr("ctx_frame_all", "适形居中视图 (Frame All)"), theme))
				{
					FrameAll();
					ctx.CloseAllPopups();
				}

				Wui::ContextMenuSeparator(ctx, nextItem(), theme);

				if (Wui::ContextMenuItem(ctx, Wui::HashId("ctx.preset_linear"), nextItem(), CurveTr("ctx_preset_linear", "经典预设: 线性 (Linear)"), theme))
				{
					m_Curve = CubicBezierCurve::Linear();
					m_SelectedKeyframeIndex = 0;
					m_IsDirty = true;
					UpdateTitle();
					FrameAll();
					host.MarkDocumentDirty();
					ctx.CloseAllPopups();
				}
				if (Wui::ContextMenuItem(ctx, Wui::HashId("ctx.preset_ease_in"), nextItem(), CurveTr("ctx_preset_ease_in", "经典预设: 缓入 (Ease In)"), theme))
				{
					m_Curve = CubicBezierCurve::EaseIn();
					m_SelectedKeyframeIndex = 0;
					m_IsDirty = true;
					UpdateTitle();
					FrameAll();
					host.MarkDocumentDirty();
					ctx.CloseAllPopups();
				}
				if (Wui::ContextMenuItem(ctx, Wui::HashId("ctx.preset_ease_out"), nextItem(), CurveTr("ctx_preset_ease_out", "经典预设: 缓出 (Ease Out)"), theme))
				{
					m_Curve = CubicBezierCurve::EaseOut();
					m_SelectedKeyframeIndex = 0;
					m_IsDirty = true;
					UpdateTitle();
					FrameAll();
					host.MarkDocumentDirty();
					ctx.CloseAllPopups();
				}
				if (Wui::ContextMenuItem(ctx, Wui::HashId("ctx.preset_ease_in_out"), nextItem(), CurveTr("ctx_preset_ease_in_out", "经典预设: 缓入缓出 (Ease In-Out)"), theme))
				{
					m_Curve = CubicBezierCurve::EaseInOut();
					m_SelectedKeyframeIndex = 0;
					m_IsDirty = true;
					UpdateTitle();
					FrameAll();
					host.MarkDocumentDirty();
					ctx.CloseAllPopups();
				}
				if (Wui::ContextMenuItem(ctx, Wui::HashId("ctx.preset_bounce"), nextItem(), CurveTr("ctx_preset_bounce", "经典预设: 物理弹跳 (Bounce)"), theme))
				{
					m_Curve = CubicBezierCurve::Bounce();
					m_SelectedKeyframeIndex = 0;
					m_IsDirty = true;
					UpdateTitle();
					FrameAll();
					host.MarkDocumentDirty();
					ctx.CloseAllPopups();
				}
			}

			Wui::EndContextMenu(ctx, contextMenuId, menuPanel, theme);
		}
	}
}
