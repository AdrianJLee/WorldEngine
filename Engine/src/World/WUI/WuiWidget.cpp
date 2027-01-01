#include "wldpch.h"
#include "World/WUI/WuiWidget.h"

#include "World/WUI/WuiWidgets.h"
#include "WuiWidgets_Internal.h"
#include "World/WUI/WuiAccessibility.h"
#include "World/WUI/WuiLocalization.h"
#include "World/Core/KeyCodes.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>

namespace World::Wui
{
	// ---- WuiPaintContext ----

	void WuiPaintContext::PushClip(const WuiRect& rect)
	{
		m_ClipStack.push_back(m_Clip);
		const float x0 = std::max(m_Clip.X, rect.X);
		const float y0 = std::max(m_Clip.Y, rect.Y);
		const float x1 = std::min(m_Clip.X + m_Clip.W, rect.X + rect.W);
		const float y1 = std::min(m_Clip.Y + m_Clip.H, rect.Y + rect.H);
		m_Clip = { x0, y0, std::max(0.0f, x1 - x0), std::max(0.0f, y1 - y0) };
		m_Context.PushClipRect(m_Clip);
		m_Context.Commands().push_back({ WuiDrawKind::ClipPush, m_Clip, { 0, 0, 0, 0 } });
	}

	void WuiPaintContext::PopClip()
	{
		if (!m_ClipStack.empty())
		{
			m_Context.PopClipRect();
			m_Clip = m_ClipStack.back();
			m_ClipStack.pop_back();
		}
		m_Context.Commands().push_back({ WuiDrawKind::ClipPop, m_Clip, { 0, 0, 0, 0 } });
	}

	// ---- WuiWidget ----

	void WuiWidget::EnsureInstanceId()
	{
		// Older retained trees (breadcrumbs and operations) create controls
		// once without a key. Their identity lasts exactly as long as the
		// retained object, independent of address reuse or translated labels.
		static std::atomic<WuiId> next { 0 };
		if (!m_Id)
			m_Id = ++next;
	}

	WuiWidgetPtr WuiWidget::HitTest(glm::vec2 point)
	{
		return m_Rect.Contains(point) ? shared_from_this() : nullptr;
	}

	void WuiWidget::Invalidate()
	{
		const bool wasDirty = m_Dirty;
		m_Dirty = true;
		if (!wasDirty)
			if (const WuiWidgetPtr parent = m_Parent.lock())
			parent->Invalidate();
	}


	void WuiWidget::RegisterFocusable(WuiPaintContext& context)
	{
		if (m_Id == 0)
			return;
		context.Context().RegisterFocusable(m_Id, m_Rect);
	}

	void WuiWidget::PaintFocusRing(WuiPaintContext& context)
	{
		if (m_Id == 0)
			return;
		Wui::DrawFocusRing(context.Context(), m_Rect, m_Id, Wui::CurrentTheme());
	}

	// ---- WuiBox ----

	void WuiBox::Add(const WuiWidgetPtr& child, const WuiFlexItem& item)
	{
		if (!child)
			return;
		child->SetParent(shared_from_this());
		m_Children.push_back({ child, item });
		Invalidate();
	}

	void WuiBox::Clear()
	{
		if (m_Children.empty())
			return;
		m_Children.clear();
		Invalidate();
	}

	WuiMeasure WuiBox::Measure(const WuiConstraints& constraints)
	{
		if (!m_Dirty)
			return m_Measured;

		std::vector<WuiFlexItem> items;
		items.reserve(m_Children.size());
		const bool row = Direction == WuiDirection::Row;
		const WuiConstraints childConstraints { 0, 0, 1e30f, 1e30f };
		for (const WuiFlexChild& child : m_Children)
		{
			const WuiMeasure measured = child.Widget->Measure(childConstraints);
			WuiFlexItem item = child.Item;
			const float intrinsicMain = row ? measured.Width : measured.Height;
			item.MinMain = intrinsicMain;
			item.MaxMain = child.Item.MaxMain > 1e29f ? intrinsicMain
				: std::max(child.Item.MaxMain, intrinsicMain);
			item.MinCross = row ? measured.Height : measured.Width;
			item.MaxCross = child.Item.MaxCross;
			items.push_back(item);
		}

		const WuiFlexLayout layout { Direction, AlignMain, AlignCross, Gap };
		const WuiFlexResult result = SolveFlex(layout, items, constraints);
		m_Measured = row
			? WuiMeasure { result.MainSize, result.CrossSize }
			: WuiMeasure { result.CrossSize, result.MainSize };
		MarkClean();
		return m_Measured;
	}

	void WuiBox::Arrange(const WuiRect& rect)
	{
		if (!m_Dirty && m_Rect.X == rect.X && m_Rect.Y == rect.Y && m_Rect.W == rect.W && m_Rect.H == rect.H)
			return;
		m_Rect = rect;
		WuiConstraints constraints { rect.W, rect.H, rect.W, rect.H };
		Measure(constraints);

		const bool row = Direction == WuiDirection::Row;
		std::vector<WuiFlexItem> items;
		items.reserve(m_Children.size());
		for (const WuiFlexChild& child : m_Children)
		{
			const WuiMeasure measured = child.Widget->Measure({ 0, 0, 1e30f, 1e30f });
			WuiFlexItem item = child.Item;
			const float intrinsicMain = row ? measured.Width : measured.Height;
			item.MinMain = intrinsicMain;
			item.MaxMain = child.Item.MaxMain > 1e29f ? intrinsicMain
				: std::max(child.Item.MaxMain, intrinsicMain);
			item.MinCross = row ? measured.Height : measured.Width;
			items.push_back(item);
		}
		const WuiFlexResult result = SolveFlex(
			{ Direction, AlignMain, AlignCross, Gap }, items, { rect.W, rect.H, rect.W, rect.H });

		for (size_t i = 0; i < m_Children.size(); ++i)
		{
			const WuiRect& childRect = result.Rects[i];
			WuiRect absolute = { rect.X + childRect.X, rect.Y + childRect.Y, childRect.W, childRect.H };
			if (AlignCross == WuiAlign::Stretch)
			{
				if (row) absolute.H = rect.H;
				else absolute.W = rect.W;
			}
			m_Children[i].Widget->Arrange(absolute);
		}
		MarkClean();
	}

	void WuiBox::Paint(WuiPaintContext& context)
	{
		context.PushClip(m_Rect);
		for (const WuiFlexChild& child : m_Children)
			child.Widget->Paint(context);
		context.PopClip();
	}

	WuiWidgetPtr WuiBox::HitTest(glm::vec2 point)
	{
		if (!m_Rect.Contains(point))
			return nullptr;
		for (auto it = m_Children.rbegin(); it != m_Children.rend(); ++it)
			if (WuiWidgetPtr hit = it->Widget->HitTest(point))
				return hit;
		return shared_from_this();
	}

	// ---- WuiLabel ----

	WuiMeasure WuiLabel::Measure(const WuiConstraints& constraints)
	{
		const float width = FixedWidth >= 0 ? FixedWidth : constraints.MinW;
		const float height = FixedHeight >= 0 ? FixedHeight : std::max(constraints.MinH, FontSize);
		MarkClean();
		return { width, height };
	}

	void WuiLabel::Paint(WuiPaintContext& context)
	{
		WuiDrawCommand command { WuiDrawKind::Text, { m_Rect.X, m_Rect.Y + std::max(0.0f, (m_Rect.H - FontSize) * 0.5f), m_Rect.W, FontSize },
			Color, 0, 1.0f, LocalizeLiteral(Text), FontSize, Bold };
		context.Context().Commands().push_back(std::move(command));
	}

	// ---- WuiButton ----

	WuiMeasure WuiButton::Measure(const WuiConstraints& constraints)
	{
		const auto clampSize = [](float value, float minValue, float maxValue)
		{
			return std::max(minValue, std::min(value, maxValue));
		};
		MarkClean();
		return { clampSize(80.0f, constraints.MinW, constraints.MaxW), clampSize(24.0f, constraints.MinH, constraints.MaxH) };
	}

	void WuiButton::Paint(WuiPaintContext& context)
	{
		EnsureInstanceId();
		WuiContext& ctx = context.Context();
		const bool disabled = Disabled || !Enabled || Style.Disabled;
		if (!disabled)
			RegisterFocusable(context);
		const bool focused = !disabled && Id() != 0 && ctx.Focus() == Id();
		const WuiTheme& theme = CurrentTheme();
		const std::string localizedLabel = LocalizeLiteral(Label);
		const bool hovered = ctx.IsHovered(m_Rect);
		const bool pressed = hovered && ctx.Input().MouseDown[0];
		const WuiButtonResolvedStyle resolved = ResolveButtonStyle(&Style, disabled, pressed, hovered, focused,
			disabled ? theme.ContentBg
				: (pressed ? theme.ActiveBg : (hovered ? theme.ButtonHover : theme.ButtonBg)),
			theme.BorderStrong, disabled ? theme.TextDisabled : theme.Text, theme.FocusRing);
		ctx.Commands().push_back({ WuiDrawKind::Rect, m_Rect, resolved.Bg, theme.Radius });
		if ((!disabled && (hovered || pressed || focused)) || resolved.BorderCovered)
			ctx.Commands().push_back({ WuiDrawKind::RectOutline, m_Rect, resolved.Border, theme.Radius, 1.0f });
		const bool truncated = WuiWidgetsDetail::DrawControlLabel(ctx, m_Rect, localizedLabel, resolved.Text,
			resolved.FontSize, resolved.PaddingX, resolved.Bold, CenterLabel);
		if (resolved.FocusRingCovered)
			DrawFocusRing(ctx, m_Rect, Id(), theme, &resolved.FocusRing);
		else
			PaintFocusRing(context);
		WuiWidgetsDetail::RegisterAccessNode(Id(), "button", m_Rect, localizedLabel, {}, !disabled, !disabled,
			focused, WuiWidgetsDetail::ControlTooltip(ctx, m_Rect, localizedLabel, truncated), true);
		if (!disabled && hovered)
			ctx.SetCursor(WuiCursor::Hand);
		if (ctx.ActivateButton(Id(), m_Rect, !disabled) && OnClick)
			ctx.QueueCommand(OnClick);
	}

	// ---- WuiCheckbox ----

	WuiMeasure WuiCheckbox::Measure(const WuiConstraints& constraints)
	{
		const float width = 24.0f + MeasureTextWithHook(LocalizeLiteral(Label), CurrentTheme().FontSizeTitle, WuiFontFamily::Ui);
		MarkClean();
		return { std::max(constraints.MinW, std::min(width, constraints.MaxW)),
			std::max(constraints.MinH, std::min(22.0f, constraints.MaxH)) };
	}

	void WuiCheckbox::Paint(WuiPaintContext& context)
	{
		EnsureInstanceId();
		WuiContext& ctx = context.Context();
		const bool enabled = !Disabled && Value;
		if (enabled)
			RegisterFocusable(context);
		if (ctx.RouteTarget(Id(), m_Rect, "checkbox", WuiTargetIntent::Activate, enabled).Activated)
			*Value = !*Value;

		const WuiRect box { m_Rect.X, m_Rect.Y + (m_Rect.H - 18.0f) * 0.5f, 18, 18 };
		const bool value = Value ? *Value : false;
		const WuiTheme& theme = CurrentTheme();
		ctx.Commands().push_back({ WuiDrawKind::Rect, box, value ? theme.Accent : theme.ContentBg, 3.0f });
		ctx.Commands().push_back({ WuiDrawKind::RectOutline, box, theme.BorderStrong, 3.0f, 1.0f });
		const std::string localizedLabel = LocalizeLiteral(Label);
		const WuiRect area { m_Rect.X + 24.0f, m_Rect.Y, m_Rect.W - 24.0f, m_Rect.H };
		const bool truncated = WuiWidgetsDetail::DrawControlLabel(ctx, area, localizedLabel,
			enabled ? theme.Text : theme.TextDisabled, theme.FontSizeTitle, 0.0f);
		WuiWidgetsDetail::RegisterAccessNode(Id(), "checkbox", m_Rect, localizedLabel, value ? "true" : "false",
			enabled, enabled, enabled && ctx.Focus() == Id(),
			WuiWidgetsDetail::ControlTooltip(ctx, m_Rect, localizedLabel, truncated), true);
		if (enabled)
			PaintFocusRing(context);
		if (enabled && ctx.IsHovered(m_Rect))
			ctx.SetCursor(WuiCursor::Hand);
	}

	// ---- WuiImage ----

	void WuiImage::Paint(WuiPaintContext& context)
	{
		context.Context().Commands().push_back({ WuiDrawKind::Image, m_Rect, Tint, 0, 1.0f, "", 15.0f, false, TextureId, Uv });
	}

	// ---- WuiTextField ----

	WuiMeasure WuiTextField::Measure(const WuiConstraints& constraints)
	{
		MarkClean();
		return { std::max(constraints.MinW, std::min(120.0f, constraints.MaxW)),
			std::max(constraints.MinH, std::min(24.0f, constraints.MaxH)) };
	}

	void WuiTextField::Paint(WuiPaintContext& context)
	{
		EnsureInstanceId();
		if (!Buffer)
			return;
		RegisterFocusable(context);
		bool cancelled = false;
		TextFieldA11y a11y;
		a11y.Label = A11yLabel;
		a11y.Placeholder = A11yPlaceholder;
		const TextFieldA11y* a11yPtr = (A11yLabel.empty() && A11yPlaceholder.empty()) ? nullptr : &a11y;
		if (TextField(context.Context(), Id(), m_Rect, *Buffer, Theme ? *Theme : WuiDefaultTheme(),
			&cancelled, a11yPtr))
		{
			if (OnCommit) OnCommit();
		}
		else if (cancelled)
		{
			if (OnCancel) OnCancel();
		}
		PaintFocusRing(context);
	}

	// ---- WuiDragFloat ----

	WuiMeasure WuiDragFloat::Measure(const WuiConstraints& constraints)
	{
		MarkClean();
		return { std::max(constraints.MinW, std::min(80.0f, constraints.MaxW)),
			std::max(constraints.MinH, std::min(22.0f, constraints.MaxH)) };
	}

	void WuiDragFloat::Paint(WuiPaintContext& context)
	{
		EnsureInstanceId();
		if (!Value)
			return;
		RegisterFocusable(context);
		DragFloat(context.Context(), Id(), m_Rect, *Value, Speed, Min, Max, Theme ? *Theme : WuiDefaultTheme());
		PaintFocusRing(context);
	}

	// ---- WuiDragInt ----

	WuiMeasure WuiDragInt::Measure(const WuiConstraints& constraints)
	{
		MarkClean();
		return { std::max(constraints.MinW, std::min(80.0f, constraints.MaxW)),
			std::max(constraints.MinH, std::min(22.0f, constraints.MaxH)) };
	}

	void WuiDragInt::Paint(WuiPaintContext& context)
	{
		EnsureInstanceId();
		if (!Value)
			return;
		RegisterFocusable(context);
		DragInt(context.Context(), Id(), m_Rect, *Value, Min, Max, Theme ? *Theme : WuiDefaultTheme());
		PaintFocusRing(context);
	}

	// ---- WuiCombo ----

	WuiMeasure WuiCombo::Measure(const WuiConstraints& constraints)
	{
		MarkClean();
		return { std::max(constraints.MinW, std::min(120.0f, constraints.MaxW)),
			std::max(constraints.MinH, std::min(24.0f, constraints.MaxH)) };
	}

	void WuiCombo::Paint(WuiPaintContext& context)
	{
		EnsureInstanceId();
		std::vector<std::string> empty;
		const std::vector<std::string>& options = Options ? *Options : empty;
		int selected = Selected ? *Selected : -1;
		Combo(context.Context(), Id(), m_Rect, Label, options, selected, Theme ? *Theme : WuiDefaultTheme(),
			{}, false, SelectorUse::Fill);
		if (Selected)
			*Selected = selected;
	}

	// ---- WuiScrollArea ----

	WuiMeasure WuiScrollArea::Measure(const WuiConstraints& constraints)
	{
		MarkClean();
		return { constraints.MinW, constraints.MinH };
	}

	void WuiScrollArea::Arrange(const WuiRect& rect)
	{
		m_Rect = rect;
		if (Child)
			Child->Arrange({ rect.X, rect.Y - m_ScrollY, rect.W, std::max(rect.H, ContentHeight) });
		MarkClean();
	}

	void WuiScrollArea::Paint(WuiPaintContext& context)
	{
		float scrollY = m_ScrollY;
		BeginScrollArea(context.Context(), m_Rect, ContentHeight, scrollY, Theme ? *Theme : WuiDefaultTheme());
		if (Child)
		{
			Child->Arrange({ m_Rect.X, m_Rect.Y - scrollY, m_Rect.W, std::max(m_Rect.H, ContentHeight) });
			Child->Paint(context);
		}
		EndScrollArea(context.Context());
		m_ScrollY = scrollY;
	}

	WuiWidgetPtr WuiScrollArea::HitTest(glm::vec2 point)
	{
		if (!m_Rect.Contains(point))
			return nullptr;
		if (Child)
			if (WuiWidgetPtr hit = Child->HitTest(point))
				return hit;
		return shared_from_this();
	}

	// ---- WuiProgress ----

	WuiMeasure WuiProgress::Measure(const WuiConstraints& constraints)
	{
		MarkClean();
		return { std::max(constraints.MinW, 8.0f), std::max(constraints.MinH, 8.0f) };
	}

	void WuiProgress::Paint(WuiPaintContext& context)
	{
		WuiContext& ctx = context.Context();
		const float clamped = std::max(0.0f, std::min(1.0f, Fraction));
		const float radius = std::max(0.0f, Radius);
		ctx.Commands().push_back({ WuiDrawKind::Rect, m_Rect, TrackColor, radius });
		if (clamped > 0.001f && m_Rect.W > 0.0f && m_Rect.H > 0.0f)
		{
			WuiDrawCommand fill;
			fill.Kind = WuiDrawKind::Rect;
			fill.Rect = { m_Rect.X, m_Rect.Y, m_Rect.W * clamped, m_Rect.H };
			fill.Color = FillColor;
			fill.Rounding = radius;
			fill.BevelStrength = 0.35f;
			ctx.Commands().push_back(std::move(fill));
		}
		if (BorderColor.A > 0.001f)
			ctx.Commands().push_back({ WuiDrawKind::RectOutline, m_Rect, BorderColor, radius, 1.0f });
	}

	// ---- WuiSpinner ----

	WuiMeasure WuiSpinner::Measure(const WuiConstraints& constraints)
	{
		MarkClean();
		return { std::max(constraints.MinW, 16.0f), std::max(constraints.MinH, 16.0f) };
	}

	void WuiSpinner::Paint(WuiPaintContext& context)
	{
		WuiContext& ctx = context.Context();
		if (!ctx.ClipAllows(m_Rect) || m_Rect.W <= 2.0f || m_Rect.H <= 2.0f)
			return;

		constexpr float kTwoPi = 6.28318530718f;
		const float stroke = std::clamp(StrokeWidth, 1.0f, std::min(m_Rect.W, m_Rect.H) * 0.35f);
		const float outerR = std::max(4.0f, std::min(m_Rect.W, m_Rect.H) * 0.5f - 1.0f);
		const float innerR = std::max(1.5f, outerR - stroke);
		const glm::vec2 center { m_Rect.X + m_Rect.W * 0.5f, m_Rect.Y + m_Rect.H * 0.5f };

		const auto drawRingArc = [&](float startAngle, float endAngle, int segments,
			const WuiColor& baseCol, bool fadeTail)
		{
			for (int i = 0; i < segments; ++i)
			{
				const float t0 = static_cast<float>(i) / static_cast<float>(segments);
				const float t1 = static_cast<float>(i + 1) / static_cast<float>(segments);
				const float a0 = startAngle + (endAngle - startAngle) * t0;
				const float a1 = startAngle + (endAngle - startAngle) * t1;
				const glm::vec2 d0 { std::cos(a0), std::sin(a0) };
				const glm::vec2 d1 { std::cos(a1), std::sin(a1) };

				WuiColor segCol = baseCol;
				if (fadeTail)
					segCol.A *= (0.18f + 0.82f * t1);

				WuiDrawCommand cmd;
				cmd.Kind = WuiDrawKind::Quad;
				cmd.Color = segCol;
				cmd.Vertices = {
					center + d0 * outerR,
					center + d1 * outerR,
					center + d1 * innerR,
					center + d0 * innerR
				};
				ctx.Commands().push_back(std::move(cmd));
			}
		};

		if (TrackColor.A > 0.001f)
			drawRingArc(0.0f, kTwoPi, 18, TrackColor, false);

		float headAngle = PhaseRadians;
		if (AutoAdvance)
		{
			static const auto s_Start = std::chrono::steady_clock::now();
			const double elapsedSec = std::chrono::duration<double>(
				std::chrono::steady_clock::now() - s_Start).count();
			headAngle = static_cast<float>(std::fmod(elapsedSec * static_cast<double>(Speed), static_cast<double>(kTwoPi)));
		}
		constexpr float kArcSpan = 4.05f; // ~232 deg active arc
		drawRingArc(headAngle - kArcSpan, headAngle, 12, Color, true);
	}

	// ---- WuiListRow ----

	WuiMeasure WuiListRow::Measure(const WuiConstraints& constraints)
	{
		MarkClean();
		return { constraints.MinW, std::max(constraints.MinH, FontSize + 6.0f) };
	}

	namespace
	{
		struct ListRowEvents
		{
			uint64_t Frame = 0, Mount = 0;
			std::vector<std::pair<WuiId, WuiTargetInput>> Gestures;
		};

		ListRowEvents& RowEvents(WuiContext& ctx)
		{
			auto& events = ctx.Persist<ListRowEvents>(HashId("wui.list-row.pointer-events"), {});
			if (events.Frame != ctx.Frame() || events.Mount != ctx.Mount())
			{
				events.Frame = ctx.Frame();
				events.Mount = ctx.Mount();
				events.Gestures.clear();
			}
			return events;
		}
	}

	WuiTargetInput WuiListRow::PointerInput(WuiContext& ctx) const
	{
		for (const auto& entry : RowEvents(ctx).Gestures)
			if (entry.first == Id()) return entry.second;
		return {};
	}

	void WuiListRow::Paint(WuiPaintContext& context)
	{
		EnsureInstanceId();
		WuiContext& ctx = context.Context();
		if (!ctx.ClipAllows(m_Rect))
			return;

		const bool hovered = ctx.IsHovered(m_Rect);
		const bool focused = Focused(ctx);
		RegisterFocusable(context);
		if (Selected)
			ctx.Commands().push_back({ WuiDrawKind::Rect, m_Rect, SelectedFill, 2.0f });
		else if (hovered)
			ctx.Commands().push_back({ WuiDrawKind::Rect, m_Rect, HoverFill, 2.0f });
		const WuiTheme& theme = CurrentTheme();
		ctx.Commands().push_back({ WuiDrawKind::Text,
			{ m_Rect.X + 6 + Indent, m_Rect.Y + (m_Rect.H - FontSize) * 0.5f, 0, 0 },
		theme.Text, 0, 1.0f, Text, FontSize, false });
		if (m_Id != 0)
		{
			WuiAccessNode node;
			node.Id = m_Id;
			node.Window = WuiAccessibility::Get().CurrentWindow();
			node.Panel = WuiAccessibility::Get().CurrentPanel();
			node.Kind = "list-row";
			node.Label = Text;
			node.Value = AccessValue;
			node.Tooltip = AccessTooltip;
			node.Rect = m_Rect;
			node.Focused = focused;
			WuiAccessibility::Get().Register(node);
		}
		PaintFocusRing(context);
		const auto input = ctx.RouteTarget(Id(), m_Rect, "list-row", WuiTargetIntent::Activate, !Disabled,
			HashId(AccessValue.c_str()));
		if (input.Pressed || input.Held || input.Released || input.Cancelled)
			RowEvents(ctx).Gestures.emplace_back(Id(), input);
		if (input.Activated && OnClick)
			ctx.QueueCommand(OnClick);
	}

	// ---- WuiImageButton ----

	WuiMeasure WuiImageButton::Measure(const WuiConstraints& constraints)
	{
		MarkClean();
		return { constraints.MinW, constraints.MinH };
	}

	void WuiImageButton::Paint(WuiPaintContext& context)
	{
		EnsureInstanceId();
		WuiContext& ctx = context.Context();
		const WuiTheme& theme = CurrentTheme();
		const bool enabled = !Dim && !Disabled;
		if (enabled)
			RegisterFocusable(context);
		const bool hovered = ctx.IsHovered(m_Rect);
		if (hovered)
			ctx.Commands().push_back({ WuiDrawKind::Rect, m_Rect, theme.HoverBg, 2.0f });
		if (TextureId && !Dim)
			ctx.Commands().push_back({ WuiDrawKind::Image, m_Rect, theme.TextBright, 0, 1.0f, "", 15.0f, false, TextureId, Uv });
		else if (TextureId)
			ctx.Commands().push_back({ WuiDrawKind::Image, m_Rect, theme.TextDisabled, 0, 1.0f, "", 15.0f, false, TextureId, Uv });
		if (m_Id != 0)
		{
			WuiAccessNode node;
			node.Id = m_Id;
			node.Window = WuiAccessibility::Get().CurrentWindow();
			node.Panel = WuiAccessibility::Get().CurrentPanel();
			node.Kind = "button";
			node.Label = LocalizeLiteral(Label);
			node.Tooltip = LocalizeLiteral(Tooltip);
			node.Localized = true;
			node.Rect = m_Rect;
			node.Enabled = enabled;
			node.Interactive = enabled;
			node.Focused = enabled && Focused(ctx);
			WuiAccessibility::Get().Register(node);
		}
		if (hovered)
		{
			if (enabled)
				ctx.SetCursor(WuiCursor::Hand);
			if (!Tooltip.empty())
				ctx.SetTooltip(LocalizeLiteral(Tooltip));
		}
		if (enabled)
			PaintFocusRing(context);
		if (ctx.ActivateButton(Id(), m_Rect, enabled) && OnClick)
			ctx.QueueCommand(OnClick);
	}

	// ---- WuiSection ----

	WuiMeasure WuiSection::Measure(const WuiConstraints& constraints)
	{
		MarkClean();
		return { constraints.MinW, 24.0f + (Open ? ContentHeight : 0.0f) };
	}

	void WuiSection::Arrange(const WuiRect& rect)
	{
		m_Rect = rect;
		m_ContentRect = { rect.X + 10, rect.Y + 24, rect.W - 10, ContentHeight };
		MarkClean();
	}

	void WuiSection::Paint(WuiPaintContext& context)
	{
		EnsureInstanceId();
		WuiContext& ctx = context.Context();
		const WuiTheme& theme = CurrentTheme();
		const WuiRect header { m_Rect.X, m_Rect.Y, m_Rect.W, 24 };
		ctx.Commands().push_back({ WuiDrawKind::Rect, header, Open ? theme.ActiveBg : HeaderFill, 2.0f });
		ctx.Commands().push_back({ WuiDrawKind::Text,
			{ header.X + 6, header.Y + 3, 0, 0 },
			theme.Text, 0, 1.0f, (Open ? "- " : "+ ") + Title, 14.0f, false });
		if (ctx.RouteTarget(Id(), header, "section", WuiTargetIntent::Activate, !Disabled).Activated)
		{
			Open = !Open;
			Invalidate();
		}
		if (Open && DrawContent)
			DrawContent(ctx, m_ContentRect);
	}

	WuiWidgetPtr WuiSection::HitTest(glm::vec2 point)
	{
		return m_Rect.Contains(point) ? shared_from_this() : nullptr;
	}

	// ---- WuiCustom ----

	WuiMeasure WuiCustom::Measure(const WuiConstraints& constraints)
	{
		MarkClean();
		return { constraints.MinW, std::max(constraints.MinH, ContentHeight) };
	}

	void WuiCustom::Paint(WuiPaintContext& context)
	{
		if (Draw)
			Draw(context.Context(), m_Rect);
	}


	void LayoutWidgetTree(const WuiWidgetPtr& root, const WuiRect& rect)
	{
		if (!root)
			return;
		root->Arrange(rect);
	}
}
