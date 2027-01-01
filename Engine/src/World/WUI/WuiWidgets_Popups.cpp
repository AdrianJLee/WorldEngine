#include "WuiWidgets_Internal.h"
#include "World/WUI/WuiResetField.h"
#include "World/WUI/WuiComponentRegistry.h"
#include "World/WUI/WuiTextLayout.h"
#include "World/WUI/Widgets/WuiToolbarCommand.h"
#include "World/WUI/WuiLocalization.h"

namespace World::Wui
{

using namespace WuiWidgetsDetail;

void Tooltip(WuiContext& ctx, const WuiRect& hoverRect, const std::string& text){
		if (text.empty() || !ctx.IsHovered(hoverRect))
			return;
		ctx.SetTooltip(LocalizeLiteral(text));
	}


namespace
{
	struct ToolbarHint
	{
		uint64_t Frame = 0, Scope = 0;
		WuiId Id = 0;
		glm::vec2 Mouse {};
		WuiRect Anchor {};
		std::string Text;
	};

	ToolbarHint& WindowToolbarHint(WuiContext& ctx)
	{
		const auto document = ctx.BindingScope();
		ctx.SetBindingScope(0);
		auto& hint = ctx.Persist<ToolbarHint>(HashId("world.wui.toolbar-hint"), {});
		ctx.SetBindingScope(document);
		return hint;
	}

	struct ResetSwatches
	{
		uint64_t Frame = 0;
		std::string Text;
		WuiColor Current, Target;
	};

	// A window draws its tooltip after the panel's document binding has ended.
	ResetSwatches& WindowSwatches(WuiContext& ctx)
	{
		const auto document = ctx.BindingScope();
		ctx.SetBindingScope(0);
		auto& preview = ctx.Persist<ResetSwatches>(HashId("world.wui.reset-swatches"), {});
		ctx.SetBindingScope(document);
		return preview;
	}

	void PaintSwatch(WuiContext& ctx, const WuiRect& box, const WuiColor& color, const WuiTheme& theme)
	{
		auto& commands = ctx.Commands();
		commands.push_back({ WuiDrawKind::Rect, box, theme.ButtonBg, 2.0f });
		if (color.A < 1.0f)
		{
			const float half = box.W * 0.5f;
			commands.push_back({ WuiDrawKind::Rect, { box.X, box.Y, half, half }, theme.TextMuted });
			commands.push_back({ WuiDrawKind::Rect, { box.X + half, box.Y + half, half, half }, theme.TextMuted });
		}
		commands.push_back({ WuiDrawKind::Rect, box, color, 2.0f });
		commands.push_back({ WuiDrawKind::RectOutline, box, theme.BorderStrong, 2.0f, 1.0f });
	}
}

void ResetValueTooltip(WuiContext& ctx, const WuiRect& suffix, const std::string& label,
	const std::string& current, const std::string& target, bool colors)
{
	if (!ctx.IsHovered(suffix)) return;
	std::string text = label + "\n" + Tr("wui.prop.reset.current", "Current") + "  " + current
		+ "\n" + Tr("wui.prop.reset.target", "Restore to") + "  " + target;
	WuiColor from, to;
	if (colors && ParseComponentColor(current, from) && ParseComponentColor(target, to))
		WindowSwatches(ctx) = { ctx.Frame(), text, from, to };
	ctx.SetTooltip(std::move(text));
}

void FocusTooltip(WuiContext& ctx, WuiId id, const WuiRect& rect, const std::string& text)
{
	if (!id || ctx.Focus() != id || text.empty() || !ctx.ClipAllows(rect)) return;
	auto& hint = WindowToolbarHint(ctx);
	const auto& input = ctx.Input();
	if (ctx.HasOpenPopup() || input.MouseDown[0] || input.MouseClicked[0] || input.MouseClicked[1]
		|| ctx.WasKeyPressed(KeyCodes::Escape) || ctx.WasKeyPressed(KeyCodes::Space) || ctx.WasKeyPressed(KeyCodes::Enter))
		return;
	if (ctx.WasKeyPressed(KeyCodes::Tab))
		hint = { ctx.Frame(), ctx.BindingScope(), id, input.MousePos, rect, text };
	else if (hint.Id == id && hint.Scope == ctx.BindingScope() && hint.Frame + 1 == ctx.Frame()
		&& hint.Mouse.x == input.MousePos.x && hint.Mouse.y == input.MousePos.y)
	{
		hint.Frame = ctx.Frame();
		hint.Anchor = rect;
		hint.Text = text;
	}
}

void DrawTooltip(WuiContext& ctx, const WuiTheme& theme){
		WuiDeferredPopupScope::Flush(ctx);
		const auto& hint = WindowToolbarHint(ctx);
		const bool keyboard = hint.Frame == ctx.Frame() && !hint.Text.empty() && !ctx.HasOpenPopup();
		const std::string& text = keyboard ? hint.Text : ctx.Tooltip();
		if (text.empty())
			return;
		const float fontSize = theme.FontSizeSmall;
		const float padding = 8.0f;
		const float lineHeight = fontSize + 6.0f;
		const float margin = 4.f;
		const glm::vec2 viewport = ctx.ViewportSize();
		const auto& preview = WindowSwatches(ctx);
		const bool colorPreview = preview.Frame == ctx.Frame() && preview.Text == text;
		const float sample = 12.0f;
		const float inset = colorPreview ? sample + theme.PadSmall : 0.0f;
		// Wrap in this window's design coordinates before choosing the side of
		// the pointer. Moving a 380-unit panel cannot fix a 290-unit client.
		const float maxTextWidth = std::min(380.f, viewport.x - 2.f * (margin + padding) - inset);
		const float maxTextHeight = viewport.y - 2.f * (margin + padding);
		if (maxTextWidth < fontSize || maxTextHeight < lineHeight) return;
		auto lines = WrapTooltipText(ctx, text, fontSize, maxTextWidth);
		const size_t maxLines = static_cast<size_t>(maxTextHeight / lineHeight);
		const bool truncated = lines.size() > maxLines;
		if (truncated)
		{
			// Keep the final part of the filename when even a fully wrapped
			// tooltip is taller than the entire client.
			const auto tail = EllipsizeMiddleToWidth(ctx, "…" + lines.back(), maxTextWidth, fontSize);
			lines.resize(maxLines);
			lines.back() = tail;
		}
		const bool swatches = colorPreview && !truncated && lines.size() >= 3;
		float textWidth = 0.0f;
		for (const std::string& line : lines)
			textWidth = std::max(textWidth, ctx.MeasureTextWidth(line, fontSize));
		const float height = static_cast<float>(lines.size()) * lineHeight + padding * 2.0f;
		glm::vec2 pos { ctx.Input().MousePos.x + 16.0f, ctx.Input().MousePos.y + 20.0f };
		const float panelWidth = std::min(textWidth, maxTextWidth) + padding * 2.0f + inset;
		if (pos.x + panelWidth > viewport.x - margin)
			pos.x = ctx.Input().MousePos.x - panelWidth - 12.0f;
		if (pos.y + height > viewport.y - margin)
			pos.y = ctx.Input().MousePos.y - height - 12.0f;
		if (keyboard)
		{
			pos.x = hint.Anchor.X;
			pos.y = hint.Anchor.Y + hint.Anchor.H + theme.PadSmall;
			if (pos.y + height > viewport.y - margin)
				pos.y = hint.Anchor.Y - height - theme.PadSmall;
		}
		pos.x = std::clamp(pos.x, margin, std::max(margin, viewport.x - panelWidth - margin));
		pos.y = std::clamp(pos.y, margin, std::max(margin, viewport.y - height - margin));
		const WuiRect panel { pos.x, pos.y, panelWidth, height };
		ctx.PushOverlay();
		DrawPanelSurface(ctx, panel, theme);
		float y = panel.Y + padding;
		for (size_t i = 0; i < lines.size(); ++i)
		{
			const auto& line = lines[i];
			const bool value = swatches && i >= lines.size() - 2;
			if (value)
				PaintSwatch(ctx, { panel.X + padding, y + (fontSize - sample) * 0.5f, sample, sample },
					i == lines.size() - 2 ? preview.Current : preview.Target, theme);
			ctx.Commands().push_back({ WuiDrawKind::Text, { panel.X + padding + (value ? inset : 0.0f), y, 0, 0 },
				theme.Text, 0, 1.0f, line, fontSize, false });
			y += lineHeight;
		}
		ctx.PopOverlay();
	}


void DrawFocusRing(WuiContext& ctx, const WuiRect& rect, WuiId id, const WuiTheme& theme, const WuiColor* ringColor){
		if (id == 0 || ctx.Focus() != id)
			return;
		if (!ctx.ClipAllows(rect))
			return;
		//
		const WuiColor base = ringColor != nullptr ? *ringColor : theme.FocusRing;
		const auto scaled = [](const WuiColor& color, float alphaScale)
		{
			return WuiColor { color.R, color.G, color.B,
				std::clamp(color.A * alphaScale, 0.0f, 1.0f) };
		};
		ctx.PushOverlay();
		ctx.Commands().push_back({ WuiDrawKind::RectOutline, rect,
			scaled(base, kFocusRingCoreAlpha), theme.Radius, kFocusRingCoreThickness });
		const float glow = kFocusRingGlowInset;
		ctx.Commands().push_back({ WuiDrawKind::RectOutline,
			{ rect.X - glow, rect.Y - glow, rect.W + glow * 2.0f, rect.H + glow * 2.0f },
			scaled(base, kFocusRingGlowAlpha), theme.Radius + 2.5f, kFocusRingGlowThickness });
		ctx.PopOverlay();
	}


WuiButtonResolvedStyle ResolveButtonStyle(const WuiButtonStyle* style, bool disabled, bool pressed, bool hovered, bool focused, const WuiColor& fallbackBg, const WuiColor& fallbackBorder, const WuiColor& fallbackText, const WuiColor& fallbackFocusRing){
		const WuiButtonStyle::State state = disabled ? WuiButtonStyle::State::Disabled
			: (pressed ? WuiButtonStyle::State::Pressed
				: (hovered ? WuiButtonStyle::State::Hover
					: (focused ? WuiButtonStyle::State::Focused : WuiButtonStyle::State::Normal)));
		const WuiButtonStateColors* colors = style != nullptr
			? &style->Colors[static_cast<size_t>(state)] : nullptr;
		WuiButtonResolvedStyle resolved;
		resolved.State = state;
		resolved.BgCovered = colors != nullptr && colors->Bg.has_value();
		resolved.BorderCovered = colors != nullptr && colors->Border.has_value();
		resolved.TextCovered = colors != nullptr && colors->Text.has_value();
		resolved.Bg = resolved.BgCovered ? *colors->Bg : fallbackBg;
		resolved.Border = resolved.BorderCovered ? *colors->Border : fallbackBorder;
		resolved.Text = resolved.TextCovered ? *colors->Text : fallbackText;
		const std::optional<WuiColor>* ring = style != nullptr
			? &style->Colors[static_cast<size_t>(WuiButtonStyle::State::Focused)].Border : nullptr;
		resolved.FocusRingCovered = ring != nullptr && ring->has_value();
		resolved.FocusRing = resolved.FocusRingCovered ? **ring : fallbackFocusRing;
		resolved.PaddingX = style != nullptr && style->PaddingX >= 0.0f ? style->PaddingX : 8.0f;
		resolved.FontSize = style != nullptr && style->FontSize > 0.0f ? style->FontSize : 15.0f;
		resolved.Bold = style != nullptr && style->Bold;
		return resolved;
	}


bool Button(WuiContext& ctx, WuiId id, const WuiRect& rect, const std::string& label, const WuiTheme& theme, const WuiButtonStyle* style){
		const std::string localizedLabel = LocalizeLiteral(label);
		const bool enabled = !style || !style->Disabled;
		const auto gesture = ctx.RouteActionTarget(id, rect, "button", enabled);
		const bool focused = enabled && ctx.Focus() == id;
		if (enabled)
			ctx.RegisterFocusable(id, rect);
		const bool hovered = ctx.IsHovered(rect);
		const bool pressed = enabled && hovered && (gesture.Held || (ctx.Input().MouseDown[0] && !ctx.PresentedFrame()));
		if (enabled && hovered)
			ctx.SetCursor(WuiCursor::Hand);
		const WuiButtonResolvedStyle resolved = ResolveButtonStyle(style, style != nullptr && style->Disabled,
			pressed, hovered, focused, hovered ? theme.ButtonHover : theme.ButtonBg,
			theme.Border, pressed ? theme.Accent : theme.Text, theme.FocusRing);
		ctx.Commands().push_back({ WuiDrawKind::Rect, rect, resolved.Bg, 3.0f });
		ctx.Commands().push_back({ WuiDrawKind::RectOutline, rect, resolved.Border, 3.0f, 1.0f });
		const bool truncated = DrawControlLabel(ctx, rect, localizedLabel, resolved.Text, resolved.FontSize,
			resolved.PaddingX, resolved.Bold);
		RegisterAccessNode(id, "button", rect, localizedLabel, {}, enabled, enabled, focused,
			ControlTooltip(ctx, rect, localizedLabel, truncated), true);
		DrawFocusRing(ctx, rect, id, theme, resolved.FocusRingCovered ? &resolved.FocusRing : nullptr);
		return gesture.Activated;
	}


bool ButtonEx(WuiContext& ctx, WuiId id, const WuiRect& rect, const std::string& label, const WuiTheme& theme, bool enabled, bool primary, const std::string& tooltip, ButtonTone tone){
		const std::string localizedLabel = LocalizeLiteral(label);
		const auto gesture = ctx.RouteActionTarget(id, rect, "button", enabled);
		const bool hovered = ctx.IsHovered(rect);
		const bool focused = enabled && ctx.Focus() == id;
		const bool flat = (tone != ButtonTone::Default) && !primary;
		const bool drawSurface = !flat || hovered || !enabled;
		const WuiColor fill = !enabled ? theme.PanelBg : gesture.Held && hovered ? theme.ActiveBg
			: (primary ? theme.Accent
				: (hovered ? theme.ButtonHover : (flat ? theme.Transparent : theme.ButtonBg)));
		if (drawSurface)
		{
			ctx.Commands().push_back({ WuiDrawKind::Rect, rect, fill, 3.0f });
			const WuiColor outline = !enabled ? theme.Border
				: (hovered ? (tone == ButtonTone::Muted ? theme.BorderStrong : theme.Accent) : theme.Border);
			ctx.Commands().push_back({ WuiDrawKind::RectOutline, rect, outline, 3.0f, 1.0f });
		}
		const WuiColor toneText = tone == ButtonTone::Action ? theme.Accent
			: (tone == ButtonTone::Muted ? (hovered ? theme.Text : theme.TextMuted) : theme.Text);
		const WuiColor textColor = !enabled ? theme.TextDisabled : (primary ? theme.WindowBg : toneText);
		const bool truncated = DrawControlLabel(ctx, rect, localizedLabel, textColor, theme.FontSizeTitle, theme.Pad);
		const std::string tip = ControlTooltip(ctx, rect, localizedLabel, truncated, tooltip);
		RegisterAccessNode(id, "button", rect, localizedLabel, tooltip.empty() ? tooltip : tip,
			enabled, enabled, focused, tip, true);
		if (enabled)
		{
			ctx.RegisterFocusable(id, rect);
			DrawFocusRing(ctx, rect, id, theme);
		}
		if (enabled && hovered)
			ctx.SetCursor(WuiCursor::Hand);
		return gesture.Activated;
	}


namespace
{
	void DrawCheckLabel(WuiContext& ctx, WuiId id, const char* kind, const WuiRect& rect, const std::string& label,
		const std::string& term, const char* value, bool focused, const WuiTheme& theme)
	{
		const WuiRect area { rect.X + 24.0f, rect.Y, rect.W - 24.0f, rect.H };
		const auto shown = DrawControlLabelWithTerm(ctx, area, label, term, theme.Text, theme.FontSizeTitle, theme);
		RegisterAccessNode(id, kind, rect, shown.Full, value, true, true, focused,
			ControlTooltip(ctx, rect, shown.Full, shown.Truncated), true);
	}
}

bool Toggle(WuiContext& ctx, WuiId id, const WuiRect& rect, const std::string& label, const WuiTheme& theme){
		bool& value = ctx.Persist<bool>(id, false);
		const bool focused = ctx.Focus() == id;
		if (ctx.RouteTarget(id, rect, "toggle", WuiTargetIntent::Activate).Activated)
			value = !value;
		ctx.RegisterFocusable(id, rect);

		const WuiRect box { rect.X, rect.Y + (rect.H - 16.0f) * 0.5f, 16.0f, 16.0f };
		ctx.Commands().push_back({ WuiDrawKind::Rect, box, value ? theme.Accent : theme.ButtonBg, 3.0f });
		ctx.Commands().push_back({ WuiDrawKind::RectOutline, box, theme.Border, 3.0f, 1.0f });
		if (value)
		{
			PushLineQuad(ctx, { box.X + 3.5f, box.Y + 8.2f }, { box.X + 6.5f, box.Y + 11.5f }, 1.8f, theme.WindowBg);
			PushLineQuad(ctx, { box.X + 6.5f, box.Y + 11.5f }, { box.X + 12.5f, box.Y + 4.5f }, 1.8f, theme.WindowBg);
		}
		DrawCheckLabel(ctx, id, "toggle", rect, label, {}, value ? "on" : "off", focused, theme);
		DrawFocusRing(ctx, rect, id, theme);
		return value;
	}


namespace
{
	// Resolve the selection before drawing any children. Visual state and
	// accessibility then reflect the same model even on the release frame.
	struct ChoiceState { int Held = -1; bool Focused = false; };

	ChoiceState RouteChoices(WuiContext& ctx, WuiId id, const WuiRect& rect,
		const std::vector<std::string>& options, int& selected, bool tabs, int* closeRequested)
	{
		const auto* prefix = tabs ? ".tab." : ".segment.";
		const float width = rect.W / static_cast<float>(options.size());
		ChoiceState state;
		state.Focused = ctx.Focus() == id;
		for (size_t i = 0; i < options.size(); ++i)
		{
			const auto child = DerivedChildId(id, prefix, i);
			const auto binding = HashId(options[i].c_str());
			const WuiRect row { rect.X + width * static_cast<float>(i), rect.Y, width, rect.H };
			const auto select = ctx.RouteActionTarget(child, row, tabs ? "tab" : "segmented-option", true, binding);
			if (select.Held) state.Held = static_cast<int>(i);
			if (select.Activated) selected = static_cast<int>(i);
			if (closeRequested && ctx.RouteActionTarget(child, row, "tab-close", true, binding, 2).Activated)
				*closeRequested = static_cast<int>(i);
			state.Focused |= ctx.Focus() == child;
		}
		return state;
	}
}

bool TabBar(WuiContext& ctx, WuiId id, const WuiRect& rect, const std::vector<std::string>& tabs, int& active, const WuiTheme& theme, int* closeRequested){
		if (closeRequested)
			*closeRequested = -1;
		if (id == 0 || tabs.empty())
			return false;
		if (active < 0 || active >= static_cast<int>(tabs.size()))
			active = 0;
		const int previous = active;
		const auto state = RouteChoices(ctx, id, rect, tabs, active, true, closeRequested);
		const float tabW = rect.W / static_cast<float>(tabs.size());
		RegisterAccessNode(id, "tab-bar", rect, std::string(), tabs[static_cast<size_t>(active)], true, true,
			state.Focused);
		ctx.Commands().push_back({ WuiDrawKind::Rect, { rect.X, rect.Y + rect.H - 1.0f, rect.W, 1.0f }, theme.Border, 0.0f });
		for (size_t i = 0; i < tabs.size(); ++i)
		{
			const WuiRect tab { rect.X + tabW * static_cast<float>(i), rect.Y, tabW, rect.H };
			const WuiId tabId = DerivedChildId(id, ".tab.", i);
			const bool isActive = static_cast<int>(i) == active;
			const bool hovered = ctx.IsHovered(tab);
			const std::string localizedTab = LocalizeLiteral(tabs[i]);
			ctx.RegisterFocusable(tabId, tab);
			if (state.Held == static_cast<int>(i) && hovered)
				ctx.Commands().push_back({ WuiDrawKind::Rect, tab, theme.Selection, 0.0f });
			else if (isActive)
				ctx.Commands().push_back({ WuiDrawKind::Rect, tab, theme.ActiveBg, 0.0f });
			else if (hovered)
				ctx.Commands().push_back({ WuiDrawKind::Rect, tab, theme.HoverBg, 0.0f });
			if (hovered)
				ctx.SetCursor(WuiCursor::Hand);
			const bool truncated = DrawControlLabel(ctx, tab, localizedTab, isActive ? theme.Text : theme.TextMuted,
				theme.FontSizeBody, theme.Pad);
			RegisterAccessNode(tabId, "tab", tab, localizedTab, isActive ? "true" : "false", true, true,
				ctx.Focus() == tabId, ControlTooltip(ctx, tab, localizedTab, truncated), true);
			if (isActive)
			{
				ctx.Commands().push_back({ WuiDrawKind::Rect,
					{ tab.X, tab.Y + tab.H - 2.0f, tab.W, 2.0f }, theme.Accent, 0.0f });
			}
			DrawFocusRing(ctx, tab, tabId, theme);
		}
		return previous != active;
	}


bool Segmented(WuiContext& ctx, WuiId id, const WuiRect& rect, const std::vector<std::string>& options, int& selected, const WuiTheme& theme){
		if (options.empty())
			return false;
		if (selected < 0 || selected >= static_cast<int>(options.size()))
			selected = 0;
		const int previous = selected;
		const auto state = RouteChoices(ctx, id, rect, options, selected, false, nullptr);
		RegisterAccessNode(id, "segmented", rect, std::string(), options[static_cast<size_t>(selected)],
			true, true, state.Focused);
		ctx.Commands().push_back({ WuiDrawKind::Rect, rect, theme.ButtonBg, theme.Radius });
		ctx.Commands().push_back({ WuiDrawKind::RectOutline, rect, theme.Border, theme.Radius, 1.0f });
		const float optionW = rect.W / static_cast<float>(options.size());
		for (size_t i = 0; i < options.size(); ++i)
		{
			const WuiRect option { rect.X + optionW * static_cast<float>(i), rect.Y, optionW, rect.H };
			const WuiId optionId = DerivedChildId(id, ".segment.", i);
			const bool isSelected = static_cast<int>(i) == selected;
			const bool hovered = ctx.IsHovered(option);
			const std::string localizedOption = LocalizeLiteral(options[i]);
			ctx.RegisterFocusable(optionId, option);
			const WuiRect inner { option.X + 1.0f, option.Y + 1.0f,
				std::max(0.0f, option.W - 2.0f), std::max(0.0f, option.H - 2.0f) };
			if (state.Held == static_cast<int>(i) && hovered)
				ctx.Commands().push_back({ WuiDrawKind::Rect, inner, theme.Selection, theme.Radius });
			else if (isSelected)
				ctx.Commands().push_back({ WuiDrawKind::Rect, inner, theme.ActiveBg, std::max(0.0f, theme.Radius - 1.0f) });
			else if (hovered)
				ctx.Commands().push_back({ WuiDrawKind::Rect, inner, theme.HoverBg, std::max(0.0f, theme.Radius - 1.0f) });
			if (hovered)
				ctx.SetCursor(WuiCursor::Hand);
			const bool truncated = DrawControlLabel(ctx, option, localizedOption, isSelected ? theme.Accent : theme.Text,
				theme.FontSizeSmall, theme.Pad);
			RegisterAccessNode(optionId, "segmented-option", option, localizedOption, isSelected ? "true" : "false",
				true, true, ctx.Focus() == optionId, ControlTooltip(ctx, option, localizedOption, truncated), true);
			DrawFocusRing(ctx, option, optionId, theme);
		}
		return previous != selected;
	}


bool Checkbox(WuiContext& ctx, WuiId id, const WuiRect& rect, const std::string& label, bool& value, const WuiTheme& theme){
		return Checkbox(ctx, id, rect, label, std::string(), value, theme);
	}


bool Checkbox(WuiContext& ctx, WuiId id, const WuiRect& rect, const std::string& label, const std::string& term, bool& value, const WuiTheme& theme){
		bool changed = false;
		const bool focused = ctx.Focus() == id;
		if (ctx.RouteTarget(id, rect, "checkbox", WuiTargetIntent::Activate).Activated)
		{
			value = !value;
			changed = true;
		}
		ctx.RegisterFocusable(id, rect);
		const WuiRect box { rect.X, rect.Y + (rect.H - 16.0f) * 0.5f, 16.0f, 16.0f };
		ctx.Commands().push_back({ WuiDrawKind::Rect, box, value ? theme.Accent : theme.ButtonBg, 3.0f });
		ctx.Commands().push_back({ WuiDrawKind::RectOutline, box, theme.Border, 3.0f, 1.0f });
		DrawCheckLabel(ctx, id, "checkbox", rect, label, term, value ? "true" : "false", focused, theme);
		DrawFocusRing(ctx, rect, id, theme);
		return changed;
	}


bool CheckboxMixed(WuiContext& ctx, WuiId id, const WuiRect& rect, const std::string& label, bool& value, bool mixed, const WuiTheme& theme){
		bool changed = false;
		const bool focused = ctx.Focus() == id;
		if (ctx.RouteTarget(id, rect, "checkbox", WuiTargetIntent::Activate).Activated)
		{
			value = mixed || !value;
			mixed = false;
			changed = true;
		}
		ctx.RegisterFocusable(id, rect);
		const WuiRect box { rect.X, rect.Y + (rect.H - 16.0f) * 0.5f, 16.0f, 16.0f };
		ctx.Commands().push_back({ WuiDrawKind::Rect, box, (value || mixed) ? theme.Accent : theme.ButtonBg, 3.0f });
		ctx.Commands().push_back({ WuiDrawKind::RectOutline, box, theme.Border, 3.0f, 1.0f });
		if (mixed)
		{
			ctx.Commands().push_back({ WuiDrawKind::Rect,
				{ box.X + 4.0f, box.Y + box.H * 0.5f - 1.0f, box.W - 8.0f, 2.0f }, theme.Text, 1.0f });
		}
		else if (value)
		{
			PushLineQuad(ctx, { box.X + 4.0f, box.Y + 8.5f }, { box.X + 7.0f, box.Y + 11.5f }, 2.0f, theme.Text);
			PushLineQuad(ctx, { box.X + 7.0f, box.Y + 11.5f }, { box.X + 12.0f, box.Y + 5.0f }, 2.0f, theme.Text);
		}
		DrawCheckLabel(ctx, id, "checkbox", rect, label, {}, mixed ? "mixed" : (value ? "true" : "false"), focused, theme);
		DrawFocusRing(ctx, rect, id, theme);
		return changed;
	}


void SliderFloat(WuiContext& ctx, WuiId id, const WuiRect& rect, float& value, float min, float max, const WuiTheme& theme){
		constexpr float kKeyboardStepFraction = 0.01f;
		const bool focused = ctx.Focus() == id;
		RegisterAccessNode(id, "slider", rect, std::string(), FloatToText(value), true, true, focused);
		ctx.RegisterFocusable(id, rect);
		const float range = std::max(0.0001f, max - min);
		const auto gesture = ctx.RouteTarget(id, rect, "slider", WuiTargetIntent::Drag);
		if (gesture.Pressed) ctx.SetFocus(id);
		if (!gesture.Cancelled && (gesture.Pressed || gesture.Held || gesture.Released))
		{
			const float x = gesture.Released ? gesture.ReleasePosition.x : ctx.Input().MousePos.x;
			const float fraction = (x - rect.X) / std::max(1.0f, rect.W);
			value = min + std::max(0.0f, std::min(1.0f, fraction)) * range;
		}
		if (focused)
		{
			const float step = range * kKeyboardStepFraction;
			if (ctx.WasKeyPressed(KeyCodes::Left))
				value = std::max(min, value - step);
			if (ctx.WasKeyPressed(KeyCodes::Right))
				value = std::min(max, value + step);
		}

		const float trackH = 4.0f;
		const float trackY = rect.Y + rect.H * 0.5f - trackH * 0.5f;
		ctx.Commands().push_back({ WuiDrawKind::Rect, { rect.X, trackY, rect.W, trackH }, theme.ButtonBg, 2.0f });
		const float fraction = (value - min) / range;
		ctx.Commands().push_back({ WuiDrawKind::Rect, { rect.X, trackY, rect.W * fraction, trackH }, theme.Accent, 2.0f });
		ctx.Commands().push_back({ WuiDrawKind::Rect, { rect.X + rect.W * fraction - 4.0f, rect.Y + (rect.H - 12.0f) * 0.5f, 8.0f, 12.0f }, theme.Text, 2.0f });
		DrawFocusRing(ctx, rect, id, theme);
	}

namespace WuiWidgetsDetail
{

namespace
{
	size_t NextUtf8Bytes(std::string_view text, size_t offset)
	{
		if (offset >= text.size())
			return 0;
		const unsigned char lead = static_cast<unsigned char>(text[offset]);
		size_t length = 1;
		if (lead < 0x80u)
			length = 1;
		else if ((lead & 0xE0u) == 0xC0u)
			length = 2;
		else if ((lead & 0xF0u) == 0xE0u)
			length = 3;
		else if ((lead & 0xF8u) == 0xF0u)
			length = 4;
		return std::min(length, text.size() - offset);
	}

	uint32_t DecodeUtf8At(std::string_view text, size_t offset, size_t& length)
	{
		length = NextUtf8Bytes(text, offset);
		if (length == 0)
			return 0;
		const unsigned char lead = static_cast<unsigned char>(text[offset]);
		uint32_t codepoint = lead;
		if (length == 2)
			codepoint = lead & 0x1Fu;
		else if (length == 3)
			codepoint = lead & 0x0Fu;
		else if (length == 4)
			codepoint = lead & 0x07u;
		for (size_t byteIdx = 1; byteIdx < length; ++byteIdx)
			codepoint = (codepoint << 6) | (static_cast<unsigned char>(text[offset + byteIdx]) & 0x3Fu);
		return codepoint;
	}

	enum class CharTokenKind : uint8_t
	{
		Word = 0,
		Space = 1,
		Punct = 2
	};

	CharTokenKind ClassifyCodepoint(uint32_t codepoint)
	{
		if (codepoint == ' ' || codepoint == '	' || codepoint == 0x3000u)
			return CharTokenKind::Space;
		if ((codepoint >= '0' && codepoint <= '9')
			|| (codepoint >= 'A' && codepoint <= 'Z')
			|| (codepoint >= 'a' && codepoint <= 'z')
			|| codepoint == '_'
			|| codepoint >= 0x80u)
			return CharTokenKind::Word;
		return CharTokenKind::Punct;
	}
}

int Utf8Count(std::string_view text){
			int count = 0;
			size_t offset = 0;
			while (offset < text.size())
			{
				const size_t step = NextUtf8Bytes(text, offset);
				offset += step > 0 ? step : 1;
				++count;
			}
			return count;
		}


size_t Utf8Offset(std::string_view text, int cursor){
			if (cursor < 0) return text.size();
			size_t offset = 0;
			int index = 0;
			while (offset < text.size() && index < cursor)
			{
				const size_t step = NextUtf8Bytes(text, offset);
				offset += step > 0 ? step : 1;
				++index;
			}
			return offset;
		}


int CursorAtX(const WuiContext& ctx, std::string_view text, float localX, float fontSize, WuiFontFamily family){
			if (localX <= 0.0f || text.empty())
				return 0;
			if (const auto run = TextLayout::Lookup(text, fontSize, family, false, ctx.Mount()))
				return static_cast<int>(run->Cursor(localX));
			std::vector<size_t> boundaries;
			boundaries.reserve(text.size() + 1);
			boundaries.push_back(0);
			size_t offset = 0;
			while (offset < text.size())
			{
				const size_t step = NextUtf8Bytes(text, offset);
				offset += step > 0 ? step : 1;
				boundaries.push_back(offset);
			}
			const int count = static_cast<int>(boundaries.size()) - 1;
			if (count <= 0)
				return 0;
			const auto prefixWidth = [&](int cpIndex) -> float
			{
				if (cpIndex <= 0)
					return 0.0f;
				return ctx.MeasureTextWidth(
					text.substr(0, boundaries[static_cast<size_t>(cpIndex)]), fontSize, family);
			};
			const float totalWidth = prefixWidth(count);
			if (localX >= totalWidth)
				return count;
			int low = 0;
			int high = count;
			float lowWidth = 0.0f;
			float highWidth = totalWidth;
			while (low + 1 < high)
			{
				const int mid = low + (high - low) / 2;
				const float midWidth = prefixWidth(mid);
				if (midWidth <= localX)
				{
					low = mid;
					lowWidth = midWidth;
				}
				else
				{
					high = mid;
					highWidth = midWidth;
				}
			}
			return (localX < (lowWidth + highWidth) * 0.5f) ? low : high;
		}


std::pair<int, int> WordRangeAtCursor(std::string_view text, int cursor){
			std::vector<CharTokenKind> kinds;
			kinds.reserve(text.size());
			size_t offset = 0;
			while (offset < text.size())
			{
				size_t length = 1;
				const uint32_t codepoint = DecodeUtf8At(text, offset, length);
				kinds.push_back(ClassifyCodepoint(codepoint));
				offset += length > 0 ? length : 1;
			}
			const int count = static_cast<int>(kinds.size());
			if (count <= 0)
				return { 0, 0 };
			const int clamped = std::clamp(cursor, 0, count);
			int start = clamped;
			int end = clamped;
			while (start > 0 && kinds[static_cast<size_t>(start - 1)] == CharTokenKind::Word)
				--start;
			while (end < count && kinds[static_cast<size_t>(end)] == CharTokenKind::Word)
				++end;
			if (end > start)
				return { start, end };
			const int probe = std::clamp(clamped < count ? clamped : count - 1, 0, count - 1);
			const CharTokenKind targetKind = kinds[static_cast<size_t>(probe)];
			start = probe;
			end = probe + 1;
			while (start > 0 && kinds[static_cast<size_t>(start - 1)] == targetKind)
				--start;
			while (end < count && kinds[static_cast<size_t>(end)] == targetKind)
				++end;
			return { start, end };
		}


float ComputeTextBoxOriginX(const WuiContext& ctx, std::string_view text, float areaX, float areaWidth,
	float fontSize, float scrollX, bool rightAlign){
			if (rightAlign)
			{
				const float fullWidth = ctx.MeasureTextWidth(text, fontSize);
				if (fullWidth <= areaWidth)
					return areaX + (areaWidth - fullWidth);
			}
			return areaX - scrollX;
		}


void HandleTextBoxMouse(WuiContext& ctx, const WuiRect& hitRect, float textOriginX, float fontSize,
	bool selectAllOnDoubleClick, std::string_view buffer, int& cursor, int& selStart, int& selEnd,
	int& dragAnchor, bool& mouseSelecting, bool allowShiftExtend){
			const bool clickedInBox = ctx.Input().MouseClicked[0] && ctx.IsHovered(hitRect);
			if (clickedInBox)
			{
				const int count = Utf8Count(buffer);
				const int clicked = CursorAtX(ctx, buffer, ctx.Input().MousePos.x - textOriginX, fontSize);
				if (ctx.Input().MouseDoubleClicked[0])
				{
					if (selectAllOnDoubleClick)
					{
						dragAnchor = 0;
						cursor = count;
						selStart = count > 0 ? 0 : -1;
						selEnd = count > 0 ? count : -1;
					}
					else
					{
						const auto [wordStart, wordEnd] = WordRangeAtCursor(buffer, clicked);
						dragAnchor = wordStart;
						cursor = wordEnd;
						selStart = (wordEnd > wordStart) ? wordStart : -1;
						selEnd = (wordEnd > wordStart) ? wordEnd : -1;
					}
					mouseSelecting = false;
				}
				else if (allowShiftExtend && ctx.Input().Shift)
				{
					int anchor = (cursor >= 0) ? std::min(cursor, count) : count;
					if (selStart >= 0 && selEnd > selStart)
						anchor = (cursor == selStart) ? selEnd : selStart;
					dragAnchor = anchor;
					cursor = clicked;
					if (clicked != anchor)
					{
						selStart = std::min(anchor, clicked);
						selEnd = std::max(anchor, clicked);
					}
					else
					{
						selStart = -1;
						selEnd = -1;
					}
					mouseSelecting = true;
				}
				else
				{
					cursor = clicked;
					dragAnchor = clicked;
					mouseSelecting = true;
					selStart = -1;
					selEnd = -1;
				}
			}
			if (mouseSelecting && ctx.Input().MouseDown[0])
			{
				const int current = CursorAtX(ctx, buffer, ctx.Input().MousePos.x - textOriginX, fontSize);
				cursor = current;
				if (current != dragAnchor)
				{
					selStart = std::min(dragAnchor, current);
					selEnd = std::max(dragAnchor, current);
				}
				else
				{
					selStart = -1;
					selEnd = -1;
				}
			}
			if (mouseSelecting && (ctx.Input().MouseReleased[0] || !ctx.Input().MouseDown[0]))
				mouseSelecting = false;
		}


float UpdateTextBoxScrollX(const WuiContext& ctx, std::string_view buffer, float areaWidth, float fontSize,
	float prevScrollX, int cursor, bool focused, bool rightAlign){
			const auto run = TextLayout::Lookup(buffer, fontSize, WuiFontFamily::Ui, false, ctx.Mount());
			const float fullWidth = run ? run->Width : ctx.MeasureTextWidth(buffer, fontSize);
			if (!focused || areaWidth <= 0.0f || (rightAlign && fullWidth <= areaWidth))
				return 0.0f;
			const float maxScrollX = std::max(0.0f, fullWidth - areaWidth);
			const int count = run ? static_cast<int>(run->Glyphs.size()) : Utf8Count(buffer);
			const int clampedCursor = std::clamp(cursor < 0 ? count : cursor, 0, count);
			const float caretWidth = run ? (clampedCursor == count ? fullWidth : run->Glyphs[clampedCursor].X)
				: ctx.MeasureTextWidth(buffer.substr(0, Utf8Offset(buffer, clampedCursor)), fontSize);
			float nextScrollX = std::clamp(prevScrollX, 0.0f, maxScrollX);
			if (caretWidth < nextScrollX)
				nextScrollX = caretWidth;
			else if (caretWidth > nextScrollX + areaWidth)
				nextScrollX = caretWidth - areaWidth;
			return std::clamp(nextScrollX, 0.0f, maxScrollX);
		}


void InsertUtf8At(std::string& text, size_t offset, uint32_t codepoint){
			std::string encoded;
			AppendUtf8(encoded, codepoint);
			text.insert(offset, encoded);
		}


void EraseBefore(std::string& text, int& cursor){
			const size_t offset = Utf8Offset(text, cursor);
			if (offset == 0) return;
			size_t start = offset - 1;
			while (start > 0 && (static_cast<unsigned char>(text[start]) & 0xC0) == 0x80) --start;
			text.erase(start, offset - start);
			--cursor;
		}


void EraseAt(std::string& text, int cursor){
			const size_t offset = Utf8Offset(text, cursor);
			if (offset >= text.size()) return;
			size_t end = offset + 1;
			while (end < text.size() && (static_cast<unsigned char>(text[end]) & 0xC0) == 0x80) ++end;
			text.erase(offset, end - offset);
		}


bool EditUpdate(WuiContext& ctx, std::string& buffer, int& cursor, int& selStart, int& selEnd, bool& submitted, bool& cancelled){
			submitted = false;
			cancelled = false;
			if (cursor < 0) cursor = Utf8Count(buffer);
			const auto apply = [&](const WuiInputEvent* event)
			{
				const bool ctrl = event ? event->Ctrl : ctx.Input().Ctrl;
				const auto pressed = [&](uint32_t key)
				{
					return event ? (event->Kind == WuiEventKind::KeyDown && event->Code == key)
						: ctx.WasKeyPressed(key);
				};
				const auto triggered = [&](uint32_t key)
				{
					return event ? (pressed(key) || (event->Kind == WuiEventKind::KeyRepeat && event->Code == key))
						: ctx.WasKeyTriggered(key);
				};
				if (ctrl && pressed(KeyCodes::A))
				{
					selStart = 0;
					selEnd = Utf8Count(buffer);
					cursor = selEnd;
				}
				if (ctrl)
				{
					const bool hasSelection = selStart >= 0 && selEnd > selStart;
					if (pressed(KeyCodes::C) && ctx.SetClipboard && hasSelection)
					{
						const size_t from = Utf8Offset(buffer, selStart);
						const size_t to = Utf8Offset(buffer, selEnd);
						ctx.SetClipboard(std::string_view(buffer).substr(from, to - from));
					}
					if (pressed(KeyCodes::X) && ctx.SetClipboard && hasSelection)
					{
						const size_t from = Utf8Offset(buffer, selStart);
						const size_t to = Utf8Offset(buffer, selEnd);
						ctx.SetClipboard(std::string_view(buffer).substr(from, to - from));
						buffer.erase(from, to - from);
						cursor = selStart;
						selStart = -1;
						selEnd = -1;
					}
					if (pressed(KeyCodes::V) && ctx.GetClipboard)
					{
						std::string clip;
						if (ctx.GetClipboard(clip) && !clip.empty())
						{
							clip.erase(std::remove(clip.begin(), clip.end(), '\r'), clip.end());
							clip.erase(std::remove(clip.begin(), clip.end(), '\n'), clip.end());
							const bool replacing = selStart >= 0 && selEnd > selStart;
							const int insertAt = replacing ? selStart : cursor;
							const size_t byteAt = Utf8Offset(buffer, insertAt);
							if (replacing)
								buffer.erase(byteAt, Utf8Offset(buffer, selEnd) - byteAt);
							buffer.insert(byteAt, clip);
							cursor = insertAt + Utf8Count(clip);
							selStart = -1;
							selEnd = -1;
						}
					}
				}
				const auto insert = [&](uint32_t codepoint)
				{
					if (selStart >= 0 && selEnd > selStart)
					{
						buffer.erase(Utf8Offset(buffer, selStart), Utf8Offset(buffer, selEnd) - Utf8Offset(buffer, selStart));
						cursor = selStart;
					}
					selStart = -1;
					selEnd = -1;
					InsertUtf8At(buffer, Utf8Offset(buffer, cursor), codepoint);
					++cursor;
				};
				if (!event)
				{
					for (uint32_t codepoint : ctx.Input().TextInput)
						insert(codepoint);
				}
				else if (event->Kind == WuiEventKind::Text)
					insert(event->Code);
				const int count = Utf8Count(buffer);
				if (cursor > count) cursor = count;
				const bool shift = (event ? event->Shift : ctx.Input().Shift);
				auto moveEdge = [&](int candidate)
				{
					if (selStart < 0 || selEnd <= selStart)
					{
						selStart = cursor;
						selEnd = cursor;
					}
					if (std::abs(candidate - selStart) <= std::abs(candidate - selEnd))
						selStart = candidate;
					else
						selEnd = candidate;
					cursor = candidate;
					if (selStart > selEnd) std::swap(selStart, selEnd);
					if (selStart == selEnd) { selStart = -1; selEnd = -1; }
				};
				if (triggered(KeyCodes::Left) && cursor > 0)
				{
					if (shift) moveEdge(cursor - 1);
					else { --cursor; selStart = -1; selEnd = -1; }
				}
				if (triggered(KeyCodes::Right) && cursor < count)
				{
					if (shift) moveEdge(cursor + 1);
					else { ++cursor; selStart = -1; selEnd = -1; }
				}
				if (triggered(KeyCodes::Home))
				{
					if (shift) moveEdge(0);
					else { cursor = 0; selStart = -1; selEnd = -1; }
				}
				if (triggered(KeyCodes::End))
				{
					if (shift) moveEdge(count);
					else { cursor = count; selStart = -1; selEnd = -1; }
				}
				if (triggered(KeyCodes::Backspace))
				{
					if (selStart >= 0 && selEnd > selStart)
					{
						buffer.erase(Utf8Offset(buffer, selStart), Utf8Offset(buffer, selEnd) - Utf8Offset(buffer, selStart));
						cursor = selStart;
						selStart = -1;
						selEnd = -1;
					}
					else if (cursor > 0)
						EraseBefore(buffer, cursor);
				}
				if (triggered(KeyCodes::Delete))
				{
					if (selStart >= 0 && selEnd > selStart)
					{
						buffer.erase(Utf8Offset(buffer, selStart), Utf8Offset(buffer, selEnd) - Utf8Offset(buffer, selStart));
						cursor = selStart;
						selStart = -1;
						selEnd = -1;
					}
					else if (cursor < Utf8Count(buffer))
						EraseAt(buffer, cursor);
				}
				if (triggered(KeyCodes::Enter)) submitted = true;
				if (triggered(KeyCodes::Escape)) cancelled = true;
				return submitted || cancelled;
			};
			// A frame may contain text, navigation and deletion in any order.
			// Respect the host's filtered key/text projection on legacy panels.
			bool ordered = false;
			for (const auto& event : ctx.Input().Events)
			{
				if (event.Kind != WuiEventKind::KeyDown && event.Kind != WuiEventKind::KeyRepeat
					&& event.Kind != WuiEventKind::Text)
					continue;
				ordered = true;
				if ((event.Kind == WuiEventKind::KeyDown && !ctx.WasKeyPressed(event.Code))
					|| (event.Kind == WuiEventKind::KeyRepeat && !ctx.WasKeyRepeated(event.Code))
					|| (event.Kind == WuiEventKind::Text && ctx.Input().TextInput.empty()))
					continue;
				if (apply(&event))
					return true;
			}
			return !ordered && apply(nullptr);
		}


void PushTextFieldCommand(WuiContext& ctx, const WuiRect& rect, const std::string& text, const WuiTheme& theme, bool focused, bool hovered, int selStart, int selEnd){
			ctx.Commands().push_back({ WuiDrawKind::Rect, rect, theme.ButtonBg, 3.0f });
			ctx.Commands().push_back({ WuiDrawKind::RectOutline, rect, focused ? theme.Accent : theme.Border, 3.0f, focused ? 1.5f : 1.0f });
			WuiDrawCommand command { WuiDrawKind::Text, { rect.X + 6.0f, rect.Y + (rect.H - 15.0f) * 0.5f, 0, 0 }, theme.Text, 0, 1.0f, text, 15.0f, false };
			command.TextSelStart = (focused && selStart >= 0 && selEnd > selStart) ? static_cast<int>(Utf8Offset(text, selStart)) : -1;
			command.TextSelEnd = (focused && selStart >= 0 && selEnd > selStart) ? static_cast<int>(Utf8Offset(text, selEnd)) : -1;
			ctx.Commands().push_back(std::move(command));
			(void)hovered;
		}


std::string TrimNumberText(std::string text){
			if (text.find('.') == std::string::npos)
				return text;
			size_t last = text.find_last_not_of('0');
			if (last == std::string::npos)
				return "0";
			if (text[last] == '.')
				--last;
			text.erase(last + 1);
			if (text == "-0")
				text = "0";
			return text;
		}

}
}
