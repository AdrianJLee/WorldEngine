#include "WuiWidgets_Internal.h"
#include "World/WUI/WuiLocalization.h"

namespace World::Wui
{

using namespace WuiWidgetsDetail;

namespace WuiWidgetsDetail
{

WuiDeferredPopupLayer& DeferredPopupLayer(WuiContext& ctx){
			WuiDeferredPopupLayer& layer = ctx.Persist<WuiDeferredPopupLayer>(
				HashId("world.wui.deferred-popup"), {});
			if (layer.Frame != ctx.Frame())
			{
				layer.Commands.clear();
				layer.Frame = ctx.Frame();
			}
			return layer;
		}


void FlushDeferredPopupDraws(WuiContext& ctx){
			WuiDeferredPopupLayer& layer = DeferredPopupLayer(ctx);
			if (layer.Frame != ctx.Frame() || layer.Commands.empty())
				return;
			ctx.PushOverlay();
			std::vector<WuiDrawCommand>& target = ctx.Commands();
			for (WuiDrawCommand& command : layer.Commands)
				target.push_back(command);
			ctx.PopOverlay();
			layer.Commands.clear();
		}

}

void Tooltip(WuiContext& ctx, const WuiRect& hoverRect, const std::string& text){
		if (text.empty() || !ctx.IsHovered(hoverRect))
			return;
		ctx.SetTooltip(LocalizeLiteral(text));
	}


void DrawTooltip(WuiContext& ctx, const WuiTheme& theme){
		FlushDeferredPopupDraws(ctx);
		const std::string& text = ctx.Tooltip();
		if (text.empty())
			return;
		const float fontSize = theme.FontSizeSmall;
		const float padding = 8.0f;
		const float lineHeight = fontSize + 6.0f;
		const float maxTextWidth = 380.0f;
		const std::vector<std::string> lines = WrapTooltipText(ctx, text, fontSize, maxTextWidth);
		float textWidth = 0.0f;
		for (const std::string& line : lines)
			textWidth = std::max(textWidth, ctx.MeasureTextWidth(line, fontSize));
		const float height = static_cast<float>(lines.size()) * lineHeight + padding * 2.0f;
		const glm::vec2 viewport = ctx.ViewportSize();
		glm::vec2 pos { ctx.Input().MousePos.x + 16.0f, ctx.Input().MousePos.y + 20.0f };
		const float panelWidth = textWidth + padding * 2.0f;
		if (pos.x + panelWidth > viewport.x - 4.0f)
			pos.x = std::max(4.0f, ctx.Input().MousePos.x - panelWidth - 12.0f);
		if (pos.y + height > viewport.y - 4.0f)
			pos.y = std::max(4.0f, ctx.Input().MousePos.y - height - 12.0f);
		const WuiRect panel { pos.x, pos.y, panelWidth, height };
		ctx.PushOverlay();
		DrawPanelSurface(ctx, panel, theme);
		float y = panel.Y + padding;
		for (const std::string& line : lines)
		{
			ctx.Commands().push_back({ WuiDrawKind::Text, { panel.X + padding, y, 0, 0 },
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
		const bool focused = ctx.Focus() == id;
		RegisterAccessNode(id, "button", rect, label, std::string(), true, true, focused);
		ctx.RegisterFocusable(id, rect);
		const bool hovered = ctx.IsHovered(rect);
		const bool pressed = ctx.Input().MouseDown[0] && hovered;
		const bool keyActivated = focused
			&& (ctx.WasKeyPressed(KeyCodes::Enter) || ctx.WasKeyPressed(KeyCodes::Space));
		const WuiButtonResolvedStyle resolved = ResolveButtonStyle(style, style != nullptr && style->Disabled,
			pressed, hovered, focused, hovered ? theme.ButtonHover : theme.ButtonBg,
			theme.Border, pressed ? theme.Accent : theme.Text, theme.FocusRing);
		ctx.Commands().push_back({ WuiDrawKind::Rect, rect, resolved.Bg, 3.0f });
		ctx.Commands().push_back({ WuiDrawKind::RectOutline, rect, resolved.Border, 3.0f, 1.0f });
		ctx.Commands().push_back({ WuiDrawKind::Text,
			{ rect.X + resolved.PaddingX, rect.Y + (rect.H - resolved.FontSize) * 0.5f, 0, 0 },
			resolved.Text, 0, 1.0f, localizedLabel, resolved.FontSize, resolved.Bold });
		DrawFocusRing(ctx, rect, id, theme, resolved.FocusRingCovered ? &resolved.FocusRing : nullptr);
		return (hovered && ctx.Input().MouseClicked[0]) || keyActivated;
	}


bool ButtonEx(WuiContext& ctx, WuiId id, const WuiRect& rect, const std::string& label, const WuiTheme& theme, bool enabled, bool primary, const std::string& tooltip, ButtonTone tone){
		const std::string localizedLabel = LocalizeLiteral(label);
		const bool hovered = ctx.IsHovered(rect);
		const bool focused = ctx.Focus() == id;
		const bool flat = (tone != ButtonTone::Default) && !primary;
		const bool drawSurface = !flat || hovered || !enabled;
		const WuiColor fill = !enabled ? theme.PanelBg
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
		ctx.Commands().push_back({ WuiDrawKind::Text,
			{ rect.X + 8.0f, rect.Y + (rect.H - 15.0f) * 0.5f, 0, 0 }, textColor, 0, 1.0f, localizedLabel, 15.0f, false });
		if (id != 0)
		{
			WuiAccessNode node;
			node.Id = id;
			node.Window = WuiAccessibility::Get().CurrentWindow();
			node.Panel = WuiAccessibility::Get().CurrentPanel();
			node.Kind = "button";
			node.Label = localizedLabel;
			node.Value = LocalizeLiteral(tooltip);
			node.Tooltip = LocalizeLiteral(tooltip);
			node.Localized = true;
			node.Rect = rect;
			node.Enabled = enabled;
			node.Interactive = true;
			node.Focused = focused;
			WuiAccessibility::Get().Register(node);
		}
		if (enabled)
		{
			ctx.RegisterFocusable(id, rect);
			DrawFocusRing(ctx, rect, id, theme);
		}
		if (hovered && !tooltip.empty())
			Tooltip(ctx, rect, tooltip);
		if (enabled)
		{
			if (hovered)
				ctx.SetCursor(WuiCursor::Hand);
			const bool keyActivated = focused
				&& (ctx.WasKeyPressed(KeyCodes::Enter) || ctx.WasKeyPressed(KeyCodes::Space));
			return (hovered && ctx.Input().MouseClicked[0]) || keyActivated;
		}
		return false;
	}


bool Toggle(WuiContext& ctx, WuiId id, const WuiRect& rect, const std::string& label, const WuiTheme& theme){
		const std::string localizedLabel = LocalizeLiteral(label);
		bool& value = ctx.Persist<bool>(id, false);
		const bool focused = ctx.Focus() == id;
		const bool keyActivated = focused
			&& (ctx.WasKeyPressed(KeyCodes::Enter) || ctx.WasKeyPressed(KeyCodes::Space));
		if (ctx.IsClicked(rect) || keyActivated)
			value = !value;
		RegisterAccessNode(id, "toggle", rect, label, value ? "on" : "off", true, true, focused);
		ctx.RegisterFocusable(id, rect);

		const WuiRect box { rect.X, rect.Y + (rect.H - 16.0f) * 0.5f, 16.0f, 16.0f };
		ctx.Commands().push_back({ WuiDrawKind::Rect, box, value ? theme.Accent : theme.ButtonBg, 3.0f });
		ctx.Commands().push_back({ WuiDrawKind::RectOutline, box, theme.Border, 3.0f, 1.0f });
		if (value)
		{
			PushLineQuad(ctx, { box.X + 3.5f, box.Y + 8.2f }, { box.X + 6.5f, box.Y + 11.5f }, 1.8f, theme.WindowBg);
			PushLineQuad(ctx, { box.X + 6.5f, box.Y + 11.5f }, { box.X + 12.5f, box.Y + 4.5f }, 1.8f, theme.WindowBg);
		}
		ctx.Commands().push_back({ WuiDrawKind::Text, { rect.X + 24.0f, rect.Y + (rect.H - 15.0f) * 0.5f, 0, 0 }, theme.Text, 0, 1.0f, localizedLabel, 15.0f, false });
		DrawFocusRing(ctx, rect, id, theme);
		return value;
	}


bool TabBar(WuiContext& ctx, WuiId id, const WuiRect& rect, const std::vector<std::string>& tabs, int& active, const WuiTheme& theme, int* closeRequested){
		if (closeRequested)
			*closeRequested = -1;
		if (id == 0 || tabs.empty())
			return false;
		if (active < 0 || active >= static_cast<int>(tabs.size()))
			active = 0;
		bool changed = false;
		const float tabW = rect.W / static_cast<float>(tabs.size());
		bool groupFocused = ctx.Focus() == id;
		for (size_t i = 0; i < tabs.size() && !groupFocused; ++i)
			groupFocused = ctx.Focus() == DerivedChildId(id, ".tab.", i);
		RegisterAccessNode(id, "tab-bar", rect, std::string(), tabs[static_cast<size_t>(active)], true, true,
			groupFocused);
		ctx.Commands().push_back({ WuiDrawKind::Rect, { rect.X, rect.Y + rect.H - 1.0f, rect.W, 1.0f }, theme.Border, 0.0f });
		for (size_t i = 0; i < tabs.size(); ++i)
		{
			const WuiRect tab { rect.X + tabW * static_cast<float>(i), rect.Y, tabW, rect.H };
			const WuiId tabId = DerivedChildId(id, ".tab.", i);
			const bool isActive = static_cast<int>(i) == active;
			const bool hovered = ctx.IsHovered(tab);
			const std::string localizedTab = LocalizeLiteral(tabs[i]);
			RegisterAccessNode(tabId, "tab", tab, tabs[i], isActive ? "true" : "false", true, true,
				ctx.Focus() == tabId);
			ctx.RegisterFocusable(tabId, tab);
			if (isActive)
				ctx.Commands().push_back({ WuiDrawKind::Rect, tab, theme.ActiveBg, 0.0f });
			else if (hovered)
				ctx.Commands().push_back({ WuiDrawKind::Rect, tab, theme.HoverBg, 0.0f });
			if (hovered)
				ctx.SetCursor(WuiCursor::Hand);
			const std::string text = EllipsizeToWidth(ctx, localizedTab, std::max(0.0f, tab.W - theme.Pad * 2.0f), theme.FontSizeBody);
			if (!text.empty())
				ctx.Commands().push_back({ WuiDrawKind::Text,
					{ tab.X + theme.Pad, tab.Y + (tab.H - theme.FontSizeBody) * 0.5f, 0, 0 },
					isActive ? theme.Text : theme.TextMuted, 0, 1.0f, text, theme.FontSizeBody, false });
			if (isActive)
			{
				ctx.Commands().push_back({ WuiDrawKind::Rect,
					{ tab.X, tab.Y + tab.H - 2.0f, tab.W, 2.0f }, theme.Accent, 0.0f });
			}
			DrawFocusRing(ctx, tab, tabId, theme);
			const bool keyActivated = ctx.Focus() == tabId
				&& (ctx.WasKeyPressed(KeyCodes::Enter) || ctx.WasKeyPressed(KeyCodes::Space));
			if (ctx.IsClicked(tab) || keyActivated)
			{
				if (!isActive)
				{
					active = static_cast<int>(i);
					changed = true;
				}
			}
			else if (closeRequested && ctx.IsClicked(tab, 2))
				*closeRequested = static_cast<int>(i);
		}
		return changed;
	}


bool Segmented(WuiContext& ctx, WuiId id, const WuiRect& rect, const std::vector<std::string>& options, int& selected, const WuiTheme& theme){
		if (options.empty())
			return false;
		if (selected < 0 || selected >= static_cast<int>(options.size()))
			selected = 0;
		bool changed = false;
		bool groupFocused = ctx.Focus() == id;
		for (size_t i = 0; i < options.size() && !groupFocused; ++i)
			groupFocused = ctx.Focus() == DerivedChildId(id, ".segment.", i);
		RegisterAccessNode(id, "segmented", rect, std::string(), options[static_cast<size_t>(selected)],
			true, true, groupFocused);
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
			RegisterAccessNode(optionId, "segmented-option", option, options[i], isSelected ? "true" : "false",
				true, true, ctx.Focus() == optionId);
			ctx.RegisterFocusable(optionId, option);
			const WuiRect inner { option.X + 1.0f, option.Y + 1.0f,
				std::max(0.0f, option.W - 2.0f), std::max(0.0f, option.H - 2.0f) };
			if (isSelected)
				ctx.Commands().push_back({ WuiDrawKind::Rect, inner, theme.ActiveBg, std::max(0.0f, theme.Radius - 1.0f) });
			else if (hovered)
				ctx.Commands().push_back({ WuiDrawKind::Rect, inner, theme.HoverBg, std::max(0.0f, theme.Radius - 1.0f) });
			if (hovered)
				ctx.SetCursor(WuiCursor::Hand);
			const std::string text = EllipsizeToWidth(ctx, localizedOption, std::max(0.0f, option.W - theme.Pad * 2.0f), theme.FontSizeSmall);
			if (!text.empty())
				ctx.Commands().push_back({ WuiDrawKind::Text,
					{ option.X + theme.Pad, option.Y + (option.H - theme.FontSizeSmall) * 0.5f, 0, 0 },
					isSelected ? theme.Accent : theme.Text, 0, 1.0f, text, theme.FontSizeSmall, false });
			DrawFocusRing(ctx, option, optionId, theme);
			const bool keyActivated = ctx.Focus() == optionId
				&& (ctx.WasKeyPressed(KeyCodes::Enter) || ctx.WasKeyPressed(KeyCodes::Space));
			if ((ctx.IsClicked(option) || keyActivated) && !isSelected)
			{
				selected = static_cast<int>(i);
				changed = true;
			}
		}
		return changed;
	}


bool Checkbox(WuiContext& ctx, WuiId id, const WuiRect& rect, const std::string& label, bool& value, const WuiTheme& theme){
		return Checkbox(ctx, id, rect, label, std::string(), value, theme);
	}


bool Checkbox(WuiContext& ctx, WuiId id, const WuiRect& rect, const std::string& label, const std::string& term, bool& value, const WuiTheme& theme){
		const std::string localizedLabel = LocalizeLiteral(label);
		const std::string localizedTerm = LocalizeLiteral(term);
		bool changed = false;
		const bool focused = ctx.Focus() == id;
		const bool keyActivated = focused
			&& (ctx.WasKeyPressed(KeyCodes::Enter) || ctx.WasKeyPressed(KeyCodes::Space));
		if (ctx.IsClicked(rect) || keyActivated)
		{
			value = !value;
			changed = true;
		}
		RegisterAccessNode(id, "checkbox", rect,
			localizedTerm.empty() ? localizedLabel : (localizedLabel + " (" + localizedTerm + ")"), value ? "true" : "false", true, true, focused, std::string(), true);
		ctx.RegisterFocusable(id, rect);
		const WuiRect box { rect.X, rect.Y + (rect.H - 16.0f) * 0.5f, 16.0f, 16.0f };
		ctx.Commands().push_back({ WuiDrawKind::Rect, box, value ? theme.Accent : theme.ButtonBg, 3.0f });
		ctx.Commands().push_back({ WuiDrawKind::RectOutline, box, theme.Border, 3.0f, 1.0f });
		const float labelSize = 15.0f;
		ctx.Commands().push_back({ WuiDrawKind::Text, { rect.X + 24.0f, rect.Y + (rect.H - labelSize) * 0.5f, 0, 0 },
			theme.Text, 0, 1.0f, localizedLabel, labelSize, false });
		if (!term.empty())
		{
			const float termSize = theme.FontSizeCaption;
			const float termX = rect.X + 24.0f + ctx.MeasureTextWidth(localizedLabel, labelSize) + 6.0f;
			const float termBudget = (rect.X + rect.W) - termX;
			const std::string shownTerm = termBudget <= 0.0f
				? std::string()
				: (ctx.MeasureTextWidth(localizedTerm, termSize) <= termBudget
					? localizedTerm
					: EllipsizeToWidth(ctx, localizedTerm, termBudget, termSize));
			if (!shownTerm.empty())
				ctx.Commands().push_back({ WuiDrawKind::Text, { termX, rect.Y + (rect.H - termSize) * 0.5f, 0, 0 },
					theme.TextMuted, 0, 1.0f, shownTerm, termSize, false });
		}
		DrawFocusRing(ctx, rect, id, theme);
		return changed;
	}


bool CheckboxMixed(WuiContext& ctx, WuiId id, const WuiRect& rect, const std::string& label, bool& value, bool mixed, const WuiTheme& theme){
		const std::string localizedLabel = LocalizeLiteral(label);
		bool changed = false;
		const bool focused = ctx.Focus() == id;
		const bool keyActivated = focused
			&& (ctx.WasKeyPressed(KeyCodes::Enter) || ctx.WasKeyPressed(KeyCodes::Space));
		if (ctx.IsClicked(rect) || keyActivated)
		{
			mixed = false;
			value = true;
			changed = true;
		}
		RegisterAccessNode(id, "checkbox", rect, label,
			mixed ? "mixed" : (value ? "true" : "false"), true, true, focused);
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
		ctx.Commands().push_back({ WuiDrawKind::Text, { rect.X + 24.0f, rect.Y + (rect.H - 15.0f) * 0.5f, 0, 0 },
			theme.Text, 0, 1.0f, localizedLabel, 15.0f, false });
		DrawFocusRing(ctx, rect, id, theme);
		return changed;
	}


void SliderFloat(WuiContext& ctx, WuiId id, const WuiRect& rect, float& value, float min, float max, const WuiTheme& theme){
		constexpr float kKeyboardStepFraction = 0.01f;
		const bool focused = ctx.Focus() == id;
		RegisterAccessNode(id, "slider", rect, std::string(), FloatToText(value), true, true, focused);
		ctx.RegisterFocusable(id, rect);
		const float range = std::max(0.0001f, max - min);
		if (ctx.Input().MouseDown[0] && ctx.IsHovered(rect))
		{
			const float fraction = (ctx.Input().MousePos.x - rect.X) / std::max(1.0f, rect.W);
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

int Utf8Count(const std::string& text){
			int count = 0;
			for (size_t i = 0; i < text.size();)
			{
				const unsigned char c = static_cast<unsigned char>(text[i]);
				i += (c & 0x80) ? ((c & 0xE0) == 0xC0 ? 2 : ((c & 0xF0) == 0xE0 ? 3 : 4)) : 1;
				++count;
			}
			return count;
		}


size_t Utf8Offset(const std::string& text, int cursor){
			if (cursor < 0) return text.size();
			size_t offset = 0;
			int index = 0;
			while (offset < text.size() && index < cursor)
			{
				const unsigned char c = static_cast<unsigned char>(text[offset]);
				offset += (c & 0x80) ? ((c & 0xE0) == 0xC0 ? 2 : ((c & 0xF0) == 0xE0 ? 3 : 4)) : 1;
				++index;
			}
			return offset;
		}


int CursorAtX(const std::string& text, float x, float fontSize){
			if (x <= 0)
				return 0;
			float accumulated = 0;
			int index = 0;
			for (size_t i = 0; i < text.size();)
			{
				const unsigned char c = static_cast<unsigned char>(text[i]);
				const int length = (c & 0x80) ? ((c & 0xE0) == 0xC0 ? 2 : ((c & 0xF0) == 0xE0 ? 3 : 4)) : 1;
				const float width = (c < 0x80) ? fontSize * 0.52f : fontSize * 0.95f;
				if (x < accumulated + width * 0.5f)
					return index;
				accumulated += width;
				i += length;
				++index;
			}
			return index;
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
			if (ctx.Input().Ctrl && ctx.WasKeyPressed(KeyCodes::A))
			{
				selStart = 0;
				selEnd = Utf8Count(buffer);
				cursor = selEnd;
			}
			if (ctx.Input().Ctrl)
			{
				const bool hasSelection = selStart >= 0 && selEnd > selStart;
				if (ctx.WasKeyPressed(KeyCodes::C) && ctx.SetClipboard && hasSelection)
				{
					const size_t from = Utf8Offset(buffer, selStart);
					const size_t to = Utf8Offset(buffer, selEnd);
					ctx.SetClipboard(std::string_view(buffer).substr(from, to - from));
				}
				if (ctx.WasKeyPressed(KeyCodes::X) && ctx.SetClipboard && hasSelection)
				{
					const size_t from = Utf8Offset(buffer, selStart);
					const size_t to = Utf8Offset(buffer, selEnd);
					ctx.SetClipboard(std::string_view(buffer).substr(from, to - from));
					buffer.erase(from, to - from);
					cursor = selStart;
					selStart = -1;
					selEnd = -1;
				}
				if (ctx.WasKeyPressed(KeyCodes::V) && ctx.GetClipboard)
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
			for (uint32_t codepoint : ctx.Input().TextInput)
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
			}
			const int count = Utf8Count(buffer);
			if (cursor > count) cursor = count;
			const bool shift = ctx.Input().Shift;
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
			if (ctx.WasKeyTriggered(KeyCodes::Left) && cursor > 0)
			{
				if (shift) moveEdge(cursor - 1);
				else { --cursor; selStart = -1; selEnd = -1; }
			}
			if (ctx.WasKeyTriggered(KeyCodes::Right) && cursor < count)
			{
				if (shift) moveEdge(cursor + 1);
				else { ++cursor; selStart = -1; selEnd = -1; }
			}
			if (ctx.WasKeyTriggered(KeyCodes::Home))
			{
				if (shift) moveEdge(0);
				else { cursor = 0; selStart = -1; selEnd = -1; }
			}
			if (ctx.WasKeyTriggered(KeyCodes::End))
			{
				if (shift) moveEdge(count);
				else { cursor = count; selStart = -1; selEnd = -1; }
			}
			if (ctx.WasKeyTriggered(KeyCodes::Backspace))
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
			if (ctx.WasKeyTriggered(KeyCodes::Delete))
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
			if (ctx.WasKeyTriggered(KeyCodes::Enter)) submitted = true;
			if (ctx.WasKeyTriggered(KeyCodes::Escape)) cancelled = true;
			return submitted || cancelled;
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
