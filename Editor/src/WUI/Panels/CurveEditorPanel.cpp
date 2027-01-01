#include "WUI/Common/EditorViewState.h"
#include "World/WUI/WuiLocalization.h"
#include "WUI/Common/PanelTargets.h"
#include "wldpch.h"
#include "WUI/Panels/CurveEditorPanel.h"
#include "World/WUI/WuiWidgets.h"
#include "World/WUI/Widgets/WuiChrome.h"
#include "World/Core/KeyCodes.h"
#include "World/Utils/Paths.h"
#include "World/Core/Log.h"

#include <algorithm>
#include <array>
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
		auto& scratch = m_Documents[m_Key];
		scratch.Saved = scratch.Current = m_Curve.SerializeToYaml();
		UpdateTitle();
	}

	void CurveEditorPanel::SetCurve(const CubicBezierCurve& curve)
	{
		m_Curve = curve;
		m_SelectedKeyframeIndex = 0;
		m_IsDirty = m_Changed = true;
		UpdateTitle();
		FrameAll();
	}

	void CurveEditorPanel::Capture(bool dragging)
	{
		auto& doc = m_Documents.at(m_Key);
		doc.Selected = m_SelectedKeyframeIndex;
		doc.Preview = m_PreviewT;
		doc.Left = m_ViewMinTime;
		doc.Right = m_ViewMaxTime;
		doc.Bottom = m_ViewMinValue;
		doc.Top = m_ViewMaxValue;
		doc.HasView = true;
		if (m_Changed)
		{
			doc.Record(m_Curve.SerializeToYaml(), dragging);
			m_IsDirty = doc.Dirty();
			m_Changed = false;
			UpdateTitle();
		}
		if (!dragging) doc.Dragging = false;
	}

	void CurveEditorPanel::Activate(const std::string& key, CubicBezierCurve next)
	{
		const auto& doc = m_Documents.at(key);
		m_Curve = std::move(next);
		m_Key = key;
		m_LoadedPath = doc.Exists ? key : std::string{};
		m_IsDirty = doc.Dirty();
		m_IsPlaying = m_IsPanning = m_Changed = false;
		m_IsDraggingKeyframe = m_IsDraggingInHandle = m_IsDraggingOutHandle = false;
		m_HoveredKeyframeIndex = -1;
		m_SelectedKeyframeIndex = std::clamp(doc.Selected, 0, std::max(0, static_cast<int>(m_Curve.KeyframeCount()) - 1));
		m_PreviewT = doc.Preview;
		if (doc.HasView)
		{
			m_ViewMinTime = doc.Left;
			m_ViewMaxTime = doc.Right;
			m_ViewMinValue = doc.Bottom;
			m_ViewMaxValue = doc.Top;
		}
		else FrameAll();
		UpdateTitle();
	}

	void CurveEditorPanel::LoadAsset(const std::string& logicalPath)
	{
		const auto key = logicalPath == "@untitled.wcurve" ? logicalPath : WorkbenchDraft::Normalize(logicalPath, ".wcurve");
		if (key == m_Key) return;
		auto it = m_Documents.find(key);
		CubicBezierCurve next;
		std::string source;
		if (key.empty() || (it == m_Documents.end() && !AssetDraftIO::Read(WorkbenchDraft::Physical(key), source))
			|| !next.DeserializeFromYaml(it == m_Documents.end() ? source : it->second.Current))
		{
			m_StatusFeedback = CurveTr("failed_to_load", "Could not load curve: ") + logicalPath;
			return;
		}
		Capture();
		if (it == m_Documents.end()) m_Documents[key].Open(std::move(source), next.SerializeToYaml());
		Activate(key, std::move(next));
		m_StatusFeedback = CurveTr("loaded", "Curve loaded: ") + key;
	}

	bool CurveEditorPanel::SaveDocument(std::string key, std::string& error)
	{
		auto it = m_Documents.find(key);
		CubicBezierCurve check;
		if (it == m_Documents.end() || !check.DeserializeFromYaml(it->second.Current)) return false;
		auto target = key;
		if (!it->second.Exists)
		{
			target = "curves/new_curve.wcurve";
			std::error_code ec;
			for (int suffix = 1; std::filesystem::exists(WorkbenchDraft::Physical(target), ec) || m_Documents.count(target); ++suffix)
				target = "curves/new_curve_" + std::to_string(suffix) + ".wcurve";
		}
		if (!it->second.Commit(target, error)) return false;
		if (target != key)
		{
			auto node = m_Documents.extract(it);
			node.key() = target;
			m_Documents.insert(std::move(node));
		}
		if (key == m_Key)
		{
			m_Key = m_LoadedPath = target;
			m_IsDirty = false;
			UpdateTitle();
		}
		return true;
	}

	bool CurveEditorPanel::SaveAsset()
	{
		if (m_ReadOnly) return false;
		Capture();
		std::string error;
		const bool ok = SaveDocument(m_Key, error);
		m_StatusFeedback = ok ? CurveTr("saved", "Curve saved: ") + m_LoadedPath
			: CurveTr("save_failed", "Could not save curve: ") + error;
		return ok;
	}

	void CurveEditorPanel::Revert()
	{
		CubicBezierCurve next;
		auto& doc = m_Documents.at(m_Key);
		std::string disk;
		if (doc.Exists && (!AssetDraftIO::Read(WorkbenchDraft::Physical(m_Key), disk) || !next.DeserializeFromYaml(disk)))
		{
			m_StatusFeedback = CurveTr("failed_to_load", "Could not load curve: ") + m_Key;
			return;
		}
		if (!doc.Exists) next = CubicBezierCurve::EaseInOut();
		Capture();
		doc.Disk = std::move(disk);
		doc.Saved = next.SerializeToYaml();
		doc.Record(doc.Saved);
		Activate(m_Key, std::move(next));
		m_StatusFeedback = WorkbenchDraft::Text("Reverted. Ctrl+Z to undo.", "已还原，可按 Ctrl+Z 撤销。");
	}

	void CurveEditorPanel::CollectDrafts(PanelHost&, std::vector<EditorDraft>& out)
	{
		if (m_Changed) Capture();
		WorkbenchDraft::Collect(m_Documents, out,
			[this](const auto& key, std::string& error) { return SaveDocument(key, error); },
			[this](const auto& key) {
				if (key != m_Key) { m_Documents.erase(key); return; }
				auto& doc = m_Documents.at(key);
				CubicBezierCurve next;
				if (!next.DeserializeFromYaml(doc.Saved)) next = CubicBezierCurve::EaseInOut();
				doc.Current = doc.Saved;
				doc.Undo.clear();
				doc.Redo.clear();
				Activate(key, std::move(next));
			});
	}

	bool CurveEditorPanel::RestoreDraft(PanelHost&, const std::string& key, const std::string& bytes, std::string& error)
	{
		CurveDocument doc;
		CubicBezierCurve next;
		if (key.empty() || !doc.Restore(bytes, error) || !next.DeserializeFromYaml(doc.Current)
			|| (doc.Exists ? WorkbenchDraft::Normalize(key, ".wcurve") != key : key != "@untitled.wcurve")) return false;
		Capture();
		auto it = m_Documents.find(key);
		if (it != m_Documents.end() && it->second.Dirty()) return false;
		m_Documents[key] = std::move(doc);
		Activate(key, std::move(next));
		return true;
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
			m_IsDirty = m_Changed = true;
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
			m_IsDirty = m_Changed = true;
			UpdateTitle();
		}
	}

	void CurveEditorPanel::SetSelectedTangentSmooth()
	{
		m_Curve.AutoSmoothTangents();
		m_Curve.PrecomputeLut(256);
		m_IsDirty = m_Changed = true;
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
			m_IsDirty = m_Changed = true;
			UpdateTitle();
		}
	}

	bool CurveEditorPanel::HandleDocumentHistory(bool redo)
	{
		if (m_ReadOnly) return false;
		Capture();
		auto& doc = m_Documents.at(m_Key);
		if (doc.Step(redo))
		{
			CubicBezierCurve next;
			if (next.DeserializeFromYaml(doc.Current)) Activate(m_Key, std::move(next));
			else doc.Step(!redo);
		}
		return true;
	}

	bool CurveEditorPanel::OnShortcut(uint32_t keyCode, bool ctrl, bool shift, bool alt)
	{
		if (m_ReadOnly || Wui::WuiTextFocus::Get().BlocksShortcuts()) return false;
		bool redo = false;
		if (WorkbenchDraft::HistoryKey(keyCode, ctrl, shift, alt, redo))
			return HandleDocumentHistory(redo);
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
		if (m_LoadedPath.empty())
			m_Title = CurveTr("title_untitled", "Curve Editor - [Untitled]");
		else
		{
			const auto name = std::filesystem::u8path(m_LoadedPath).filename().u8string();
			m_Title = CurveFmt("title_format", "Curve Editor - [{name}]", {{"name", name}});
		}
		if (m_IsDirty) m_Title += " *";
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
		m_ReadOnly = host.IsReadOnlyMode();
		const Wui::WuiTheme& theme = host.Theme();
		Wui::PanelBackground(ctx, rect, theme.PanelBg);
		Wui::WuiId baseId = 0x510000;

		using Wui::WuiRect;
		const float pad = theme.Pad, gap = theme.PadSmall, h = theme.ControlHeight;
		if (rect.W <= 6 * pad || rect.H <= 2 * gap) return;
		auto& generation = ctx.Persist<uint32_t>(Wui::HashId("curve_editor.language"), 0);
		if (generation != Wui::LocalizationGeneration())
		{
			UpdateTitle();
			generation = Wui::LocalizationGeneration();
		}

		const std::vector<std::string> extrapOptions = {
			CurveTr("extrap_clamp", "Clamp"), CurveTr("extrap_cycle", "Cycle"),
			CurveTr("extrap_pingpong", "Ping-Pong"), CurveTr("extrap_linear", "Linear")
		};
		const std::vector<std::string> tangentModeOptions = {
			CurveTr("mode_free", "Free"), CurveTr("mode_aligned", "Aligned"),
			CurveTr("mode_clamped", "Clamped"), CurveTr("mode_broken", "Broken")
		};
		const std::string saveLabel = CurveTr("save", "Save"), revertLabel = CurveTr("revert", "Revert");
		const std::string undoLabel = WorkbenchDraft::Text("Undo", "撤销"), redoLabel = WorkbenchDraft::Text("Redo", "重做");
		const auto frameLabel = CurveTr("frame_all", "Frame All (F)");
		const auto snapLabel = m_SnapToGrid ? CurveTr("snap_on", "Snap: On (0.05)") : CurveTr("snap_off", "Snap: Off (0.05)");
		const auto tanLabel = CurveTr("tangents_label", "Tangents");
		const std::array<std::string, 4> tangents {{
			CurveTr("tangent_flat", "Flat"), CurveTr("tangent_linear", "Linear"),
			CurveTr("tangent_smooth", "Smooth"), CurveTr("tangent_step", "Step")
		}};
		const std::array<std::string, 4> tips {{
			CurveTr("tooltip_flat", "Set a flat tangent."), CurveTr("tooltip_linear", "Set a linear tangent."),
			CurveTr("tooltip_smooth", "Smooth the tangent."), CurveTr("tooltip_step", "Set a stepped tangent.")
		}};
		const auto preLoopLabel = CurveTr("pre_loop", "Before"), postLoopLabel = CurveTr("post_loop", "After");
		const auto playIcon = m_IsPlaying ? CurveTr("pause", "Pause") : CurveTr("play", "Play");
		const auto evalTimeLabel = CurveTr("eval_time", "Sample time (s)");
		const auto addKeyText = CurveTr("add_key_eval", "Add Key at Sample Time");
		const auto delLabel = CurveTr("delete_key", "Delete");
		const std::array<std::string, 4> propertyLabels {{
			CurveTr("time", "Time (s)"), CurveTr("value", "Value"), CurveTr("in_tan", "In tangent"), CurveTr("out_tan", "Out tangent")
		}};
		const auto textW = [&](const std::string& text) { return std::ceil(ctx.MeasureTextWidth(text, theme.FontSizeSmall)); };
		const auto comboW = [&](const std::vector<std::string>& options) {
			float width = 0;
			for (const auto& option : options) width = std::max(width, std::ceil(ctx.MeasureTextWidth(option, theme.FontSizeTitle)));
			return width + 4 * pad;
		};
		struct CurveRow { WuiRect Label, Control; };
		struct CurveLayout
		{
			WuiRect Title, Save, Revert, Undo, Redo, Frame, Snap, Status, TangentTitle, Canvas, Play, Eval, Add;
			std::array<WuiRect, 4> Tangents;
			CurveRow Pre, Post, Sample;
			WuiRect Key, Previous, Next, Mode, Delete, Footer;
			std::array<CurveRow, 4> Properties;
			float Height = 0;
		};
		const auto arrange = [&](float available, float top, float canvasHeight) {
			CurveLayout layout;
			const float left = rect.X + pad;
			float x = left, y = top;
			const auto newline = [&] { x = left; y += h + gap; };
			const auto next = [&](float requested) {
				const float w = std::min(available, requested);
				if (x > left && x + w > left + available) newline();
				const WuiRect area {x, y, w, h};
				x += w + gap;
				return area;
			};
			const auto field = [&](const std::string& name, float width) {
				const float labelW = textW(name);
				if (x > left && x + labelW + gap + width > left + available) newline();
				return CurveRow {next(labelW), next(width)};
			};
			const float saveW = MeasureButtonWidth(ctx, saveLabel), revertW = MeasureButtonWidth(ctx, revertLabel);
			const float frameW = MeasureButtonWidth(ctx, frameLabel), snapW = MeasureButtonWidth(ctx, snapLabel);
			const float undoW = MeasureButtonWidth(ctx, undoLabel), redoW = MeasureButtonWidth(ctx, redoLabel);
			const float actionsW = saveW + revertW + undoW + redoW + frameW + snapW + 6 * gap;
			const float titleW = std::floor(available - actionsW);
			const bool ownRow = titleW < 144;
			const float room = ownRow ? available : titleW;
			const float captionW = m_StatusFeedback.empty() ? Wui::SelectorWidth(Wui::SelectorUse::Reference, room) : room;
			const bool showStatus = !m_StatusFeedback.empty() && captionW >= 320;
			const float titleBudget = showStatus ? std::min(captionW * 0.6f, std::ceil(ctx.MeasureTextWidth(m_Title, theme.FontSizeTitle))) : captionW;
			layout.Title = next(Wui::SelectorWidth(Wui::SelectorUse::Reference, titleBudget));
			if (showStatus) layout.Status = next(captionW - titleBudget - gap);
			if (ownRow) newline();
			layout.Save = next(saveW);
			layout.Revert = next(revertW);
			layout.Undo = next(undoW);
			layout.Redo = next(redoW);
			layout.Frame = next(frameW);
			layout.Snap = next(snapW);
			newline();
			if (!showStatus && !m_StatusFeedback.empty())
			{
				layout.Status = next(available);
				newline();
			}
			layout.TangentTitle = next(textW(tanLabel));
			for (size_t i = 0; i < tangents.size(); ++i)
				layout.Tangents[i] = next(MeasureButtonWidth(ctx, tangents[i]));
			layout.Pre = field(preLoopLabel, comboW(extrapOptions));
			layout.Post = field(postLoopLabel, comboW(extrapOptions));
			newline();
			layout.Canvas = {left, y + gap, available, canvasHeight};
			y += canvasHeight + gap + pad;
			layout.Play = next(MeasureButtonWidth(ctx, playIcon, 72));
			layout.Sample = field(evalTimeLabel, 80);
			layout.Eval = next(112);
			layout.Add = next(MeasureButtonWidth(ctx, addKeyText));
			newline();
			layout.Key = next(128);
			layout.Previous = next(28);
			layout.Next = next(28);
			layout.Mode = next(comboW(tangentModeOptions));
			for (size_t i = 0; i < propertyLabels.size(); ++i)
				layout.Properties[i] = field(propertyLabels[i], 76);
			layout.Delete = next(MeasureButtonWidth(ctx, delLabel));
			newline();
			layout.Footer = next(available);
			layout.Height = y + h - top;
			return layout;
		};

		const WuiRect viewport {rect.X + pad, rect.Y + gap, rect.W - 2 * pad, rect.H - 2 * gap};
		constexpr float minCanvasH = 120;
		const float minHeight = arrange(viewport.W, 0, minCanvasH).Height;
		const bool overflow = minHeight > viewport.H;
		const float pageW = viewport.W - (overflow ? 2 * pad : 0);
		const float canvasH = minCanvasH + std::max(0.f, viewport.H - minHeight);
		auto& scroll = ctx.Persist<float>(Wui::HashId("curve_editor.scroll.offset"), 0.f);
		const auto before = arrange(pageW, viewport.Y - scroll, canvasH);
		if (overflow)
			Wui::ScrollBar(ctx, Wui::HashId("curve_editor.scroll.bar"), {viewport.X + pageW + gap, viewport.Y, 2 * pad - gap, viewport.H},
				before.Height, viewport.H, scroll, theme, false);
		// Keep wheel zoom local to the plot, including when the panel needs scrolling.
		ctx.PushHoverBlocker(before.Canvas);
		Wui::BeginScrollArea(ctx, viewport, before.Height, scroll, theme, Wui::HashId("curve_editor.scroll"));
		ctx.PopHoverBlocker();
		const auto layout = arrange(pageW, viewport.Y - scroll, canvasH);
		std::vector<std::string> titles, keys;
		int current = 0;
		for (const auto& [key, doc] : m_Documents)
		{
			if (key != m_Key && !doc.Exists && !doc.Dirty() && doc.Redo.empty()) continue;
			if (m_Key == key) current = static_cast<int>(keys.size());
			keys.push_back(key);
			titles.push_back((doc.Exists ? key : CurveTr("title_untitled", "Curve Editor - [Untitled]")) + (doc.Dirty() ? " *" : ""));
		}
		if (keys.size() <= 1) Wui::LiteralLabel(ctx, layout.Title, m_Title, theme.Text, theme.FontSizeTitle);
		else if (Wui::Combo(ctx, Wui::HashId("curve.documents"), layout.Title, m_Title, titles, current, theme)
			&& current >= 0 && static_cast<size_t>(current) < keys.size())
			LoadAsset(keys[current]);
		ctx.SetEditBinding(Wui::HashId(m_Key.c_str()), 0);
		if (Wui::ButtonEx(ctx, baseId++, layout.Save, saveLabel, theme, !m_ReadOnly, false, "Ctrl+S"))
			SaveAsset();
		if (Wui::ButtonEx(ctx, baseId++, layout.Revert, revertLabel, theme, !m_ReadOnly, false,
			WorkbenchDraft::Text("Restore the last saved curve.", "恢复上次保存的曲线。"))) Revert();
		if (Wui::ButtonEx(ctx, Wui::HashId("curve.undo"), layout.Undo, undoLabel, theme, CanDocumentHistory(false), false, "Ctrl+Z"))
			HandleDocumentHistory(false);
		if (Wui::ButtonEx(ctx, Wui::HashId("curve.redo"), layout.Redo, redoLabel, theme, CanDocumentHistory(true), false, "Ctrl+Y"))
			HandleDocumentHistory(true);
		if (Wui::Button(ctx, baseId++, layout.Frame, frameLabel, theme)) FrameAll();
		if (Wui::Button(ctx, baseId++, layout.Snap, snapLabel, theme)) m_SnapToGrid = !m_SnapToGrid;
		Wui::LiteralLabel(ctx, layout.Status, m_StatusFeedback, theme.TextMuted, theme.FontSizeSmall);
		Wui::LiteralLabel(ctx, layout.TangentTitle, tanLabel, theme.TextMuted, theme.FontSizeSmall);
		for (size_t i = 0; i < tangents.size(); ++i)
		{
			if (!Wui::ButtonEx(ctx, baseId++, layout.Tangents[i], tangents[i], theme, true, false, tips[i])) continue;
			switch (i)
			{
			case 0: SetSelectedTangentFlat(); break;
			case 1: SetSelectedTangentLinear(); break;
			case 2: SetSelectedTangentSmooth(); break;
			case 3: SetSelectedTangentStep(); break;
			}
		}
		const auto extrapolation = [&](const CurveRow& row, const std::string& name, CurveExtrapolation& value) {
			Wui::LiteralLabel(ctx, row.Label, name, theme.TextMuted, theme.FontSizeSmall);
			int selected = static_cast<int>(value);
			if (Wui::Combo(ctx, baseId++, row.Control, name, extrapOptions, selected, theme))
			{
				value = static_cast<CurveExtrapolation>(selected);
				m_IsDirty = m_Changed = true;
				UpdateTitle();
			}
		};
		extrapolation(layout.Pre, preLoopLabel, m_Curve.PreExtrapolation);
		extrapolation(layout.Post, postLoopLabel, m_Curve.PostExtrapolation);

		const WuiRect& canvasRect = layout.Canvas;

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
		const bool inCanvas = ctx.IsHovered(canvasRect);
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

		const auto pan = PanelTargets::Drag(ctx, "curve_editor.pan", canvasRect, "Pan", PanelTargets::Id(m_LoadedPath), 2);
		if (pan.Pressed)
		{
			m_IsPanning = true;
			m_PanStartMouse = pan.PressPosition;
			m_PanStartMinTime = m_ViewMinTime;
			m_PanStartMaxTime = m_ViewMaxTime;
			m_PanStartMinValue = m_ViewMinValue;
			m_PanStartMaxValue = m_ViewMaxValue;
		}
		if (m_IsPanning)
		{
			if (PanelTargets::Tracking(pan))
			{
				float dx = PanelTargets::Position(pan, ctx).x - m_PanStartMouse.x;
				float dy = PanelTargets::Position(pan, ctx).y - m_PanStartMouse.y;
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

		if (!pan.Held) m_IsPanning = false;
		if (pan.Pressed && pan.DoubleClicked)
		{
			m_IsPanning = false;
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

		const auto curve = PanelTargets::Curve(ctx, "curve_editor.plot", m_LoadedPath, canvasRect,
			m_Curve.KeyframeCount(), [&](size_t i)
			{
				const auto& kf = m_Curve.GetKeyframe(i);
				return glm::vec2 { TimeToScreenX(kf.Time, canvasRect), ValueToScreenY(kf.Value, canvasRect) };
			}, hasSelectedKf ? m_SelectedKeyframeIndex : -1, inHandleScreenPos, outHandleScreenPos, 9.0f, 9.0f);
		if (curve.Context.Pressed)
		{
			m_ContextMenuPos = curve.Context.PressPosition;
			m_ContextMenuTime = ScreenXToTime(m_ContextMenuPos.x, canvasRect);
			m_ContextMenuValue = ScreenYToValue(m_ContextMenuPos.y, canvasRect);
			m_ContextMenuOnKeyframe = curve.ContextKey >= 0;
			if (m_ContextMenuOnKeyframe) m_SelectedKeyframeIndex = curve.ContextKey;
			ctx.OpenPopup(Wui::HashId("curve_editor.context_menu"));
		}

		if (curve.Point.Pressed)
		{
			m_SelectedKeyframeIndex = curve.Key;
			m_IsDraggingInHandle = curve.In;
			m_IsDraggingOutHandle = curve.Out;
			m_IsDraggingKeyframe = !curve.In && !curve.Out;
			m_DragStartMouse = curve.Point.PressPosition;
			const auto& kf = m_Curve.GetKeyframe(curve.Key);
			m_DragKeyframeStartTime = kf.Time;
			m_DragKeyframeStartVal = kf.Value;
		}
		if (curve.Plot.Activated && curve.Plot.DoubleClicked)
		{
			float addT = ScreenXToTime(curve.Plot.ReleasePosition.x, canvasRect);
			float addV = ScreenYToValue(curve.Plot.ReleasePosition.y, canvasRect);
			if (m_SnapToGrid)
			{
				addT = std::round(addT / m_SnapTimeStep) * m_SnapTimeStep;
				addV = std::round(addV / m_SnapValStep) * m_SnapValStep;
			}
			Keyframe newKf(addT, addV, 0.0f, 0.0f, TangentMode::Aligned);
			size_t newIdx = m_Curve.AddKeyframe(newKf);
			m_Curve.PrecomputeLut(256);
			m_SelectedKeyframeIndex = static_cast<int>(newIdx);
			m_IsDirty = m_Changed = true;
			UpdateTitle();
		}

		const auto dragPos = curve.In || curve.Out ? curve.Position : PanelTargets::Position(curve.Point, ctx);
		if (curve.Moving && curve.Key == m_SelectedKeyframeIndex)
		{
			auto& mutKf = m_Curve.GetKeyframeMut(m_SelectedKeyframeIndex);

			if (m_IsDraggingInHandle)
			{
				float curT = ScreenXToTime(dragPos.x, canvasRect);
				float curV = ScreenYToValue(dragPos.y, canvasRect);
				float dt = curT - mutKf.Time;
				float dv = curV - mutKf.Value;
				if (std::abs(dt) > 1e-4f)
				{
					float slope = dv / dt;
					mutKf.InTangent = slope;
					if (mutKf.Mode == TangentMode::Aligned)
						mutKf.OutTangent = slope;
					m_Curve.PrecomputeLut(256);
					m_IsDirty = m_Changed = true;
					UpdateTitle();
				}
			}
			else if (m_IsDraggingOutHandle)
			{
				float curT = ScreenXToTime(dragPos.x, canvasRect);
				float curV = ScreenYToValue(dragPos.y, canvasRect);
				float dt = curT - mutKf.Time;
				float dv = curV - mutKf.Value;
				if (std::abs(dt) > 1e-4f)
				{
					float slope = dv / dt;
					mutKf.OutTangent = slope;
					if (mutKf.Mode == TangentMode::Aligned)
						mutKf.InTangent = slope;
					m_Curve.PrecomputeLut(256);
					m_IsDirty = m_Changed = true;
					UpdateTitle();
				}
			}
			else if (m_IsDraggingKeyframe)
			{
				float curT = ScreenXToTime(dragPos.x, canvasRect);
				float curV = ScreenYToValue(dragPos.y, canvasRect);
				float startT = ScreenXToTime(m_DragStartMouse.x, canvasRect);
				float startV = ScreenYToValue(m_DragStartMouse.y, canvasRect);
				float dt = curT - startT;
				float dv = curV - startV;

				float newT = m_DragKeyframeStartTime + dt;
				float newV = m_DragKeyframeStartVal + dv;

				if (ctx.Input().Shift)
				{
					if (std::abs(dragPos.x - m_DragStartMouse.x) > std::abs(dragPos.y - m_DragStartMouse.y))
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
				m_IsDirty = m_Changed = true;
				UpdateTitle();
			}
		}

		if (!curve.Point.Held)
		{
			m_IsDraggingKeyframe = false;
			m_IsDraggingInHandle = false;
			m_IsDraggingOutHandle = false;
		}

		if (inCanvas && !ctx.IsTextInputActive() && (ctx.WasKeyPressed(KeyCodes::Delete) || ctx.WasKeyPressed(KeyCodes::Backspace)))
		{
			if (hasSelectedKf)
			{
				m_Curve.RemoveKeyframe(m_SelectedKeyframeIndex);
				m_Curve.PrecomputeLut(256);
				if (m_SelectedKeyframeIndex >= static_cast<int>(m_Curve.KeyframeCount()))
					m_SelectedKeyframeIndex = static_cast<int>(m_Curve.KeyframeCount()) - 1;
				m_IsDirty = m_Changed = true;
				UpdateTitle();
			}
		}

		if (inCanvas && !ctx.IsTextInputActive() && ctx.WasKeyPressed(KeyCodes::F))
		{
			FrameAll();
		}

		if (Wui::Button(ctx, baseId++, layout.Play, playIcon, theme)) m_IsPlaying = !m_IsPlaying;
		Wui::LiteralLabel(ctx, layout.Sample.Label, evalTimeLabel, theme.TextMuted, theme.FontSizeSmall);
		if (Wui::DragFloat(ctx, baseId++, layout.Sample.Control, m_PreviewT, 0.01f, 0.0f, 100.0f, theme))
			m_EvaluatedValue = m_Curve.Evaluate(m_PreviewT);
		char evalValBuf[32];
		std::snprintf(evalValBuf, sizeof(evalValBuf), "%.3f", m_EvaluatedValue);
		Wui::LiteralLabel(ctx, layout.Eval, CurveFmt("eval_value", "f(t) = {val}", {{"val", evalValBuf}}), theme.Text, theme.FontSizeSmall);
		if (Wui::Button(ctx, baseId++, layout.Add, addKeyText, theme))
		{
			Keyframe newKf(m_PreviewT, m_EvaluatedValue, 0.0f, 0.0f, TangentMode::Aligned);
			size_t newIdx = m_Curve.AddKeyframe(newKf);
			m_Curve.PrecomputeLut(256);
			m_SelectedKeyframeIndex = static_cast<int>(newIdx);
			m_IsDirty = m_Changed = true;
			UpdateTitle();
		}

		if (m_Curve.KeyframeCount() > 0)
		{
			const int last = static_cast<int>(m_Curve.KeyframeCount()) - 1;
			m_SelectedKeyframeIndex = std::clamp(m_SelectedKeyframeIndex, 0, last);
			if (Wui::ButtonEx(ctx, baseId++, layout.Previous, "<", theme, m_SelectedKeyframeIndex > 0, false,
				CurveTr("previous", "Previous keyframe"))) --m_SelectedKeyframeIndex;
			if (Wui::ButtonEx(ctx, baseId++, layout.Next, ">", theme, m_SelectedKeyframeIndex < last, false,
				CurveTr("next", "Next keyframe"))) ++m_SelectedKeyframeIndex;
			const auto kfTitle = CurveFmt("kf_header", "Keyframe #{index}/{total}",
				{{"index", std::to_string(m_SelectedKeyframeIndex + 1)}, {"total", std::to_string(m_Curve.KeyframeCount())}});
			Wui::LiteralLabel(ctx, layout.Key, kfTitle, theme.Text, theme.FontSizeSmall);
			auto& selectedKf = m_Curve.GetKeyframeMut(m_SelectedKeyframeIndex);
			int curMode = static_cast<int>(selectedKf.Mode);
			bool changed = Wui::Combo(ctx, baseId++, layout.Mode, tanLabel, tangentModeOptions, curMode, theme);
			if (changed)
			{
				selectedKf.Mode = static_cast<TangentMode>(curMode);
				if (selectedKf.Mode == TangentMode::Aligned)
					selectedKf.InTangent = selectedKf.OutTangent;
			}
			const auto edit = [&](size_t index, float& value, float speed) {
				const auto& field = layout.Properties[index];
				Wui::LiteralLabel(ctx, field.Label, propertyLabels[index], theme.TextMuted, theme.FontSizeSmall);
				return Wui::DragFloat(ctx, baseId++, field.Control, value, speed, 0.0f, 0.0f, theme);
			};
			changed |= edit(0, selectedKf.Time, 0.01f);
			changed |= edit(1, selectedKf.Value, 0.01f);
			if (edit(2, selectedKf.InTangent, 0.05f))
			{
				if (selectedKf.Mode == TangentMode::Aligned) selectedKf.OutTangent = selectedKf.InTangent;
				changed = true;
			}
			if (edit(3, selectedKf.OutTangent, 0.05f))
			{
				if (selectedKf.Mode == TangentMode::Aligned) selectedKf.InTangent = selectedKf.OutTangent;
				changed = true;
			}
			if (changed)
			{
				m_Curve.PrecomputeLut(256);
				m_IsDirty = m_Changed = true;
				UpdateTitle();
			}
			if (Wui::Button(ctx, baseId++, layout.Delete, delLabel, theme))
			{
				m_Curve.RemoveKeyframe(m_SelectedKeyframeIndex);
				m_Curve.PrecomputeLut(256);
				if (m_SelectedKeyframeIndex >= static_cast<int>(m_Curve.KeyframeCount()))
					m_SelectedKeyframeIndex = static_cast<int>(m_Curve.KeyframeCount()) - 1;
				m_IsDirty = m_Changed = true;
				UpdateTitle();
			}
		}
		Wui::PanelBackground(ctx, layout.Footer, theme.HoverBg, theme.Radius);
		const auto guide = CurveTr("guide", "Middle-drag to pan   Wheel to zoom   Right-click for options   F to frame all   Double-click to add a key   Delete to remove   Shift to lock an axis   Ctrl+S to save");
		Wui::LiteralLabel(ctx, {layout.Footer.X + pad, layout.Footer.Y, layout.Footer.W - 2 * pad, h},
			guide, theme.TextMuted, theme.FontSizeCaption);
		Wui::EndScrollArea(ctx);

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
				if (Wui::ContextMenuItem(ctx, Wui::HashId("ctx.flat"), nextItem(), CurveTr("ctx_tan_flat", "Tangent: Flat"), theme))
				{
					SetSelectedTangentFlat();
					ctx.CloseAllPopups();
				}
				if (Wui::ContextMenuItem(ctx, Wui::HashId("ctx.linear"), nextItem(), CurveTr("ctx_tan_linear", "Tangent: Linear"), theme))
				{
					SetSelectedTangentLinear();
					ctx.CloseAllPopups();
				}
				if (Wui::ContextMenuItem(ctx, Wui::HashId("ctx.smooth"), nextItem(), CurveTr("ctx_tan_smooth", "Tangent: Smooth"), theme))
				{
					SetSelectedTangentSmooth();
					ctx.CloseAllPopups();
				}
				if (Wui::ContextMenuItem(ctx, Wui::HashId("ctx.step"), nextItem(), CurveTr("ctx_tan_step", "Tangent: Step"), theme))
				{
					SetSelectedTangentStep();
					ctx.CloseAllPopups();
				}

				Wui::ContextMenuSeparator(ctx, nextItem(), theme);

				auto& kf = m_Curve.GetKeyframeMut(m_SelectedKeyframeIndex);
				if (Wui::ContextMenuToggleItem(ctx, Wui::HashId("ctx.mode_aligned"), nextItem(), CurveTr("ctx_mode_aligned", "Handles: Aligned"), kf.Mode == TangentMode::Aligned, theme))
				{
					kf.Mode = TangentMode::Aligned;
					kf.InTangent = kf.OutTangent;
					m_Curve.PrecomputeLut(256);
					m_IsDirty = m_Changed = true;
					UpdateTitle();
					ctx.CloseAllPopups();
				}
				if (Wui::ContextMenuToggleItem(ctx, Wui::HashId("ctx.mode_broken"), nextItem(), CurveTr("ctx_mode_broken", "Handles: Broken"), kf.Mode == TangentMode::Broken, theme))
				{
					kf.Mode = TangentMode::Broken;
					m_IsDirty = m_Changed = true;
					UpdateTitle();
					ctx.CloseAllPopups();
				}

				Wui::ContextMenuSeparator(ctx, nextItem(), theme);

				if (Wui::ContextMenuItem(ctx, Wui::HashId("ctx.del"), nextItem(), CurveTr("ctx_delete_kf", "Delete Keyframe"), theme))
				{
					m_Curve.RemoveKeyframe(m_SelectedKeyframeIndex);
					m_Curve.PrecomputeLut(256);
					if (m_SelectedKeyframeIndex >= static_cast<int>(m_Curve.KeyframeCount()))
						m_SelectedKeyframeIndex = static_cast<int>(m_Curve.KeyframeCount()) - 1;
					m_IsDirty = m_Changed = true;
					UpdateTitle();
					ctx.CloseAllPopups();
				}
			}
			else
			{
				char tBuf[32], vBuf[32];
				std::snprintf(tBuf, sizeof(tBuf), "%.2f", m_ContextMenuTime);
				std::snprintf(vBuf, sizeof(vBuf), "%.2f", m_ContextMenuValue);
				std::string addLabel = CurveFmt("ctx_add_kf", "Add Keyframe (t={t}, v={v})", {{"t", tBuf}, {"v", vBuf}});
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
					m_IsDirty = m_Changed = true;
					UpdateTitle();
					ctx.CloseAllPopups();
				}

				Wui::ContextMenuSeparator(ctx, nextItem(), theme);

				if (Wui::ContextMenuItem(ctx, Wui::HashId("ctx.frame_all"), nextItem(), CurveTr("ctx_frame_all", "Frame All"), theme))
				{
					FrameAll();
					ctx.CloseAllPopups();
				}

				Wui::ContextMenuSeparator(ctx, nextItem(), theme);

				if (Wui::ContextMenuItem(ctx, Wui::HashId("ctx.preset_linear"), nextItem(), CurveTr("ctx_preset_linear", "Preset: Linear"), theme))
				{
					m_Curve = CubicBezierCurve::Linear();
					m_SelectedKeyframeIndex = 0;
					m_IsDirty = m_Changed = true;
					UpdateTitle();
					FrameAll();
					ctx.CloseAllPopups();
				}
				if (Wui::ContextMenuItem(ctx, Wui::HashId("ctx.preset_ease_in"), nextItem(), CurveTr("ctx_preset_ease_in", "Preset: Ease In"), theme))
				{
					m_Curve = CubicBezierCurve::EaseIn();
					m_SelectedKeyframeIndex = 0;
					m_IsDirty = m_Changed = true;
					UpdateTitle();
					FrameAll();
					ctx.CloseAllPopups();
				}
				if (Wui::ContextMenuItem(ctx, Wui::HashId("ctx.preset_ease_out"), nextItem(), CurveTr("ctx_preset_ease_out", "Preset: Ease Out"), theme))
				{
					m_Curve = CubicBezierCurve::EaseOut();
					m_SelectedKeyframeIndex = 0;
					m_IsDirty = m_Changed = true;
					UpdateTitle();
					FrameAll();
					ctx.CloseAllPopups();
				}
				if (Wui::ContextMenuItem(ctx, Wui::HashId("ctx.preset_ease_in_out"), nextItem(), CurveTr("ctx_preset_ease_in_out", "Preset: Ease In-Out"), theme))
				{
					m_Curve = CubicBezierCurve::EaseInOut();
					m_SelectedKeyframeIndex = 0;
					m_IsDirty = m_Changed = true;
					UpdateTitle();
					FrameAll();
					ctx.CloseAllPopups();
				}
				if (Wui::ContextMenuItem(ctx, Wui::HashId("ctx.preset_bounce"), nextItem(), CurveTr("ctx_preset_bounce", "Preset: Bounce"), theme))
				{
					m_Curve = CubicBezierCurve::Bounce();
					m_SelectedKeyframeIndex = 0;
					m_IsDirty = m_Changed = true;
					UpdateTitle();
					FrameAll();
					ctx.CloseAllPopups();
				}
			}

			Wui::EndContextMenu(ctx, contextMenuId, menuPanel, theme);
		}
		Capture(ctx.Input().MouseDown[0]);
	}
}

namespace World
{
	void CurveEditorPanel::BindDocumentView(EditorViewState& view)
	{
		view.Copy(m_SelectedKeyframeIndex, m_PreviewT, m_EvaluatedValue, m_ViewMinTime, m_ViewMaxTime,
			m_ViewMinValue, m_ViewMaxValue, m_SnapToGrid, m_SnapTimeStep, m_SnapValStep, m_IsPlaying, m_PlaySpeed);
		view.Init(m_HoveredKeyframeIndex, -1);
		view.Fresh(m_HoveredInHandle, m_HoveredOutHandle, m_IsPanning, m_PanStartMouse,
			m_PanStartMinTime, m_PanStartMaxTime, m_PanStartMinValue, m_PanStartMaxValue,
			m_IsDraggingKeyframe, m_IsDraggingInHandle, m_IsDraggingOutHandle, m_DragStartMouse,
			m_DragKeyframeStartTime, m_DragKeyframeStartVal, m_ContextMenuPos, m_ContextMenuTime,
			m_ContextMenuValue, m_ContextMenuOnKeyframe);
	}
}
