#include "WuiWidgets_Internal.h"
#include "World/WUI/WuiResetField.h"
#include "World/WUI/Widgets/WuiColorChannels.h"
#include "World/WUI/WuiTree.h"
#include "World/WUI/WuiWidget.h"
#include "World/WUI/WuiTextLayout.h"
#include "World/Core/Utf8.h"
#include "World/WUI/WuiLocalization.h"

namespace World::Wui
{

using namespace WuiWidgetsDetail;

namespace WuiWidgetsDetail
{
void RegisterAccessNode(WuiId id, const char* kind, const WuiRect& rect, const std::string& label, const std::string& value, bool enabled , bool interactive , bool focused , const std::string& tooltip , bool localized ){
			if (id == 0 || !WuiAccessibility::Get().Enabled())
				return;
			WuiAccessNode node;
			node.Id = id;
			node.Window = WuiAccessibility::Get().CurrentWindow();
			node.Panel = WuiAccessibility::Get().CurrentPanel();
			node.Kind = kind;
			node.Label = localized ? label : LocalizeLiteral(label);
			node.Value = localized ? value : LocalizeLiteral(value);
			node.Tooltip = localized ? tooltip : LocalizeLiteral(tooltip);
			node.Localized = true;
			node.Rect = rect;
			node.Enabled = enabled;
			node.Interactive = interactive;
			node.Focused = focused;
			WuiAccessibility::Get().Register(node);
		}


std::string FloatToText(float value){
			char buffer[32] = {};
			std::snprintf(buffer, sizeof(buffer), "%.3f", value);
			return buffer;
		}


void AppendUtf8(std::string& buffer, uint32_t codepoint){
			if (codepoint < 0x80)
				buffer.push_back(static_cast<char>(codepoint));
			else if (codepoint < 0x800)
			{
				buffer.push_back(static_cast<char>(0xC0 | (codepoint >> 6)));
				buffer.push_back(static_cast<char>(0x80 | (codepoint & 0x3F)));
			}
			else if (codepoint < 0x10000)
			{
				buffer.push_back(static_cast<char>(0xE0 | (codepoint >> 12)));
				buffer.push_back(static_cast<char>(0x80 | ((codepoint >> 6) & 0x3F)));
				buffer.push_back(static_cast<char>(0x80 | (codepoint & 0x3F)));
			}
			else
			{
				buffer.push_back(static_cast<char>(0xF0 | (codepoint >> 18)));
				buffer.push_back(static_cast<char>(0x80 | ((codepoint >> 12) & 0x3F)));
				buffer.push_back(static_cast<char>(0x80 | ((codepoint >> 6) & 0x3F)));
				buffer.push_back(static_cast<char>(0x80 | (codepoint & 0x3F)));
			}
		}


void PopUtf8(std::string& buffer){
			World::Utf8::PopBack(buffer);
		}


WuiId DerivedChildId(WuiId parent, const char* category, size_t index){
			const std::string key = std::to_string(parent) + category + std::to_string(index);
			return HashId(key.c_str());
		}


WuiId ComboOptionId(WuiId comboId, size_t index){
			return DerivedChildId(comboId, ".option.", index);
		}


void PushLineQuad(WuiContext& ctx, glm::vec2 from, glm::vec2 to, float thickness, const WuiColor& color){
			const glm::vec2 delta = to - from;
			const float length = glm::length(delta);
			if (length <= 0.0001f)
				return;
			const glm::vec2 normal { -delta.y / length * thickness * 0.5f, delta.x / length * thickness * 0.5f };
			WuiDrawCommand command;
			command.Kind = WuiDrawKind::Quad;
			command.Color = color;
			command.Vertices = { from + normal, to + normal, to - normal, from - normal };
			ctx.Commands().push_back(std::move(command));
		}


static float ControlTextWidth(const WuiContext& ctx, std::string_view text, float fontSize, bool bold)
{
	if (!bold)
		return ctx.MeasureTextWidth(text, fontSize);
	if (const auto run = TextLayout::Lookup(text, fontSize, WuiFontFamily::Ui, true, ctx.Mount()))
		return run->Width;
	return MeasureTextWithHook(text, fontSize, WuiFontFamily::Ui, true);
}

std::string EllipsizeToWidth(const WuiContext& ctx, std::string_view text, float maxWidth, float fontSize, bool bold)
{
	if (maxWidth <= 0.0f || text.empty())
		return {};
	if (ControlTextWidth(ctx, text, fontSize, bold) <= maxWidth)
		return std::string(text);

	// Measure complete candidates so the ellipsis uses the same face and size as the label.
	constexpr auto dots = u8"\u2026";
	if (ControlTextWidth(ctx, dots, fontSize, bold) > maxWidth)
		return {};
	std::vector<size_t> boundaries;
	for (size_t i = 0; i < text.size(); ++i)
		if (!World::Utf8::IsContinuation(text[i]))
			boundaries.push_back(i);
	std::string best = dots;
	size_t lo = 0, hi = boundaries.size();
	while (lo + 1 < hi)
	{
		const size_t mid = lo + (hi - lo) / 2;
		std::string candidate(text.substr(0, boundaries[mid]));
		candidate += dots;
		if (ControlTextWidth(ctx, candidate, fontSize, bold) <= maxWidth)
		{
			best = std::move(candidate);
			lo = mid;
		}
		else
			hi = mid;
	}
	return best;
}

bool DrawControlLabel(WuiContext& ctx, const WuiRect& rect, const std::string& label, const WuiColor& color,
	float fontSize, float paddingX, bool bold, bool centered, float offsetY)
{
	if (label.empty())
		return false;
	if (rect.W <= 0.0f || rect.H <= 0.0f)
		return true;
	const float size = std::min(fontSize, rect.H);
	const float width = ControlTextWidth(ctx, label, size, bold);
	const bool truncated = width > rect.W;
	// Give up padding before dropping a compact icon or a label that fits edge to edge.
	std::string shortened;
	if (truncated)
	{
		shortened = EllipsizeToWidth(ctx, label, rect.W - 2.0f * paddingX, size, bold);
		if (shortened.empty() && paddingX > 0.0f)
			shortened = EllipsizeToWidth(ctx, label, rect.W, size, bold);
		if (shortened.empty())
			return true;
	}
	const float shownWidth = truncated ? ControlTextWidth(ctx, shortened, size, bold) : width;
	const float inset = std::max(0.0f, (rect.W - shownWidth) * 0.5f);
	const float x = rect.X + (centered ? inset : std::min(paddingX, inset));
	const float y = rect.Y + std::clamp((rect.H - size) * 0.5f + offsetY, 0.0f, rect.H - size);
	ctx.Commands().push_back({ WuiDrawKind::Text, { x, y, 0, 0 }, color, 0, 1.0f,
		truncated ? shortened : label, size, bold });
	return truncated;
}

ControlLabel DrawControlLabelWithTerm(WuiContext& ctx, const WuiRect& rect, const std::string& label,
	const std::string& term, const WuiColor& color, float fontSize, const WuiTheme& theme)
{
	ControlLabel result { LocalizeLiteral(label), false };
	result.Truncated = DrawControlLabel(ctx, rect, result.Full, color, fontSize, 0.0f);
	if (!term.empty() && ShowTermHints() && term != result.Full)
	{
		// Keep the original English term and give the translated label first use of the row.
		if (!result.Truncated && rect.W > 0.0f && rect.H > 0.0f)
		{
			const float advance = ctx.MeasureTextWidth(result.Full, std::min(fontSize, rect.H)) + 6.0f;
			const WuiRect termRect { rect.X + advance, rect.Y, rect.W - advance, rect.H };
			result.Truncated = DrawControlLabel(ctx, termRect, term, theme.TextMuted, theme.FontSizeCaption, 0.0f);
		}
		result.Full += " (" + term + ")";
	}
	return result;
}

std::string ControlTooltip(WuiContext& ctx, const WuiRect& rect, const std::string& label, bool truncated,
	const std::string& explicitTip)
{
	if (!truncated && explicitTip.empty())
		return {};
	std::string tip = explicitTip.empty() ? label : LocalizeLiteral(explicitTip);
	if ((!explicitTip.empty() || ctx.Tooltip().empty()) && ctx.IsHovered(rect))
		ctx.SetTooltip(tip);
	return tip;
}

}

void DrawPanelSurface(WuiContext& ctx, const WuiRect& rect, const WuiTheme& theme){
		ctx.Commands().push_back({ WuiDrawKind::Rect, rect, theme.PanelBg, 3.0f });
		ctx.Commands().push_back({ WuiDrawKind::RectOutline, rect, theme.Border, 3.0f, 1.0f });
	}


void Panel(WuiContext& ctx, const WuiRect& rect, const std::string& title, const WuiTheme& theme){
		const std::string localizedTitle = LocalizeLiteral(title);
		ctx.Commands().push_back({ WuiDrawKind::Rect, rect, theme.PanelBg, 4.0f });
		ctx.Commands().push_back({ WuiDrawKind::RectOutline, rect, theme.Border, 4.0f, 1.0f });
		const WuiRect header { rect.X, rect.Y, rect.W, 26.0f };
		ctx.Commands().push_back({ WuiDrawKind::Rect, header, theme.PanelHeader, 4.0f });
		ctx.Commands().push_back({ WuiDrawKind::Text, { header.X + 10.0f, header.Y + 4.0f, 0, 0 }, theme.Text, 0, 1.0f, localizedTitle, 15.0f, false });
	}


void Label(WuiContext& ctx, const glm::vec2& pos, const std::string& text, const WuiColor& color, float fontSize){
		ctx.Commands().push_back({ WuiDrawKind::Text, { pos.x, pos.y, 0, 0 }, color, 0, 1.0f,
			LocalizeLiteral(text), fontSize, false });
	}


void LabelWithTerm(WuiContext& ctx, const glm::vec2& pos, const std::string& text, const std::string& term, const WuiColor& color, float fontSize, const WuiTheme& theme){
		LabelWithTerm(ctx, pos, text, term, color, fontSize, theme, LabelDefaultWidth);
	}


void LabelWithTerm(WuiContext& ctx, const glm::vec2& pos, const std::string& text, const std::string& term, const WuiColor& color, float fontSize, const WuiTheme& theme, float width){
		const auto shown = DrawControlLabelWithTerm(ctx, { pos.x, pos.y, width, fontSize }, text, term,
			color, fontSize, theme);
		if (shown.Truncated)
			ControlTooltip(ctx, { pos.x, pos.y - 2.0f, width, fontSize + 4.0f }, shown.Full, true);
	}

float LabelWrapped(WuiContext& ctx, const glm::vec2& pos, const std::string& text, float maxWidth,
	const WuiColor& color, float fontSize, const WuiTheme& theme, float lineSpacing,
	WuiFontFamily family)
{
	(void)theme;
	const std::string localized = LocalizeLiteral(text);
	const auto lines = Wui::WrapTextLines(localized, fontSize, maxWidth, family, false);
	if (lines.empty())
		return 0.0f;
	const float lineHeight = fontSize + lineSpacing;
	float curY = pos.y;
	for (const auto& line : lines)
	{
		ctx.Commands().push_back({ WuiDrawKind::Text, { pos.x, curY, 0, 0 }, color, 0, 1.0f,
			line, fontSize, false, 0, { 0, 0, 1, 1 }, -1, -1, -1,
			{ glm::vec2 { 0, 0 }, glm::vec2 { 0, 0 }, glm::vec2 { 0, 0 }, glm::vec2 { 0, 0 } }, family });
		curY += lineHeight;
	}
	return static_cast<float>(lines.size()) * lineHeight;
}

float MeasureWrappedTextHeight(const std::string& text, float maxWidth, float fontSize,
	float lineSpacing, WuiFontFamily family)
{
	return Wui::MeasureWrappedTextHeight(LocalizeLiteral(text), fontSize, maxWidth, family, lineSpacing);
}

namespace WuiWidgetsDetail
{
std::vector<std::string> WrapTooltipText(WuiContext& ctx, const std::string& text, float fontSize, float maxWidth){
			(void)ctx;
			return Wui::WrapTextLines(text, fontSize, maxWidth, WuiFontFamily::Ui, /*keepEmptyLines*/ false);
		}

bool IntNumberFieldCore(WuiContext& ctx, WuiId id, const WuiRect& rect, int64_t& value, int64_t min, int64_t max, const WuiTheme& theme, const WuiNumberStyle& style, bool steppers, const char* kind){
			if (rect.W <= 2.0f || rect.H <= 2.0f)
				return false;
			const bool focused = ctx.Focus() == id;
			const int64_t lo = min < max ? min : INT64_MIN;
			const int64_t hi = min < max ? max : INT64_MAX;
			const float stepW = steppers ? std::max(18.0f, std::min(24.0f, rect.W * 0.18f)) : 0.0f;
			const float gap = steppers ? 3.0f : 0.0f;
			const WuiRect decRect { rect.X, rect.Y, stepW, rect.H };
			const WuiRect incRect { rect.X + rect.W - stepW, rect.Y, stepW, rect.H };
			const WuiRect fieldRect { rect.X + (steppers ? stepW + gap : 0.0f), rect.Y,
				std::max(1.0f, rect.W - (steppers ? (stepW + gap) * 2.0f : 0.0f)), rect.H };
			const std::string unit = style.Unit != nullptr ? style.Unit : std::string();
			WuiNumericSession<WuiNumericState> session(ctx, id, kind);
			auto& state = session.State;
			const bool wasEditing = state.Editing;
			if (state.ErrorFrames > 0)
				--state.ErrorFrames;
			bool changed = false;
			ctx.RegisterFocusable(id, rect);
			if (steppers)
			{
				RegisterAccessNode(DerivedChildId(id, ".dec", 0), "stepper-button", decRect, "-", "", true, true, false);
				RegisterAccessNode(DerivedChildId(id, ".inc", 0), "stepper-button", incRect, "+", "", true, true, false);
			}
			const float fontSize = 14.0f;
			const float unitW = unit.empty() ? 0.0f : ctx.MeasureTextWidth(unit, fontSize) + 4.0f;
			const WuiRect textRect { fieldRect.X + 4.0f, fieldRect.Y,
				std::max(1.0f, fieldRect.W - 8.0f - unitW), fieldRect.H };
			const bool hovered = ctx.IsHovered(fieldRect);

			const auto gesture = ctx.RouteTarget(id, fieldRect, kind, WuiTargetIntent::Text);
			if (steppers)
			{
				const auto dec = ctx.RouteTarget(DerivedChildId(id, ".dec", 0), decRect,
					"stepper-button", WuiTargetIntent::Activate, value > lo);
				const auto inc = ctx.RouteTarget(DerivedChildId(id, ".inc", 0), incRect,
					"stepper-button", WuiTargetIntent::Activate, value < hi);
				// Commit the draft and the step together on a matching release.
				// A cancelled gesture or an incomplete number must keep its draft.
				if (dec.Activated || inc.Activated)
				{
					int64_t next = value;
					if (state.Editing && !ParseIntText(state.Buffer, &next))
					{
						state.ErrorFrames = 90;
						ctx.SetFocus(id);
					}
					else
					{
						next = std::clamp(next, lo, hi);
						if (dec.Activated && next > lo) --next;
						if (inc.Activated && next < hi) ++next;
						changed = next != value;
						value = next;
						if (state.Editing) EndNumericEdit(state);
					}
				}
				if (ctx.IsHovered(decRect) || ctx.IsHovered(incRect))
					ctx.SetCursor(WuiCursor::Hand);
			}

			if (state.Editing && (ctx.Focus() == id || gesture.Pressed))
			{
				if (!focused)
					ctx.SetFocus(id);
				ctx.SetTextInputActive(true, /*releaseOnTab=*/true);
				const float fullWidthBefore = ctx.MeasureTextWidth(state.Buffer, fontSize);
				const float prevScrollX = (fullWidthBefore <= textRect.W)
					? 0.0f
					: std::clamp(state.ScrollX, 0.0f, std::max(0.0f, fullWidthBefore - textRect.W));
				const float prevOriginX = ComputeTextBoxOriginX(ctx, state.Buffer, textRect.X, textRect.W,
					fontSize, prevScrollX, true);
				if (!session.Resuming)
				{
					WuiTargetPointerScope pointer(ctx, gesture);
					HandleTextBoxMouse(ctx, fieldRect, prevOriginX, fontSize, true, state.Buffer,
						state.Cursor, state.SelStart, state.SelEnd, state.DragAnchor, state.MouseSelecting, true);
				}
				bool submitted = false, cancelled = false;
				if (EditUpdate(ctx, state.Buffer, state.Cursor, state.SelStart, state.SelEnd, submitted, cancelled))
				{
					if (submitted)
					{
						int64_t parsed = 0;
						if (ParseIntText(state.Buffer, &parsed))
						{
							const int64_t next = std::max(lo, std::min(hi, parsed));
							changed = changed || next != value;
							value = next;
							EndNumericEdit(state);
						}
						else
							state.ErrorFrames = 90;
					}
					else
						EndNumericEdit(state);
				}
				else if (ctx.Input().MouseClicked[0] && !ctx.IsHovered(rect))
				{
					int64_t parsed = 0;
					if (ParseIntText(state.Buffer, &parsed))
					{
						const int64_t next = std::max(lo, std::min(hi, parsed));
						changed = changed || next != value;
						value = next;
						EndNumericEdit(state);
					}
					else
						state.ErrorFrames = 90;
					ctx.SetFocus(0);
				}
				if (state.Editing)
					state.ScrollX = UpdateTextBoxScrollX(ctx, state.Buffer, textRect.W, fontSize,
						prevScrollX, state.Cursor, true, true);
				else if (ctx.Focus() == id)
					ctx.SetTextInputActive(false);
				if (ctx.IsHovered(fieldRect))
					ctx.SetCursor(WuiCursor::IBeam);
			}
			else if (!state.Editing)
			{
				if (gesture.Pressed)
				{
					state.Pressed = true;
					ctx.SetFocus(id);
					state.PressX = ctx.Input().MousePos.x;
					state.PressValue = static_cast<double>(value);
				}
				if (state.Pressed)
				{
					if (gesture.Released || !gesture.Held || gesture.Cancelled)
					{
						if (gesture.Activated && !gesture.Cancelled)
							BeginNumericEdit(ctx, state, id, std::to_string(value));
						state.Pressed = false;
					}
					else
						ctx.SetTextInputActive(true);
				}
				else if (hovered)
					ctx.SetCursor(WuiCursor::IBeam);
			}
			if (focused && !wasEditing && !state.Editing && !state.Pressed)
			{
				if (value > lo && (ctx.WasKeyPressed(KeyCodes::Left) || ctx.WasKeyPressed(KeyCodes::Down)))
				{
					value = std::max(lo, value - 1);
					changed = true;
				}
				if (value < hi && (ctx.WasKeyPressed(KeyCodes::Right) || ctx.WasKeyPressed(KeyCodes::Up)))
				{
					value = std::min(hi, value + 1);
					changed = true;
				}
			}

			RegisterAccessNode(id, state.Editing ? "text-field" : kind, rect, std::string(),
				(state.Editing ? state.Buffer : std::to_string(value)) + unit, true, true, ctx.Focus() == id);
			const bool error = state.ErrorFrames > 0;
			ctx.Commands().push_back({ WuiDrawKind::Rect, fieldRect, theme.ButtonBg, 3.0f });
			ctx.Commands().push_back({ WuiDrawKind::RectOutline, fieldRect,
				error ? theme.Danger : ((state.Editing || focused) ? theme.Accent : theme.Border),
				3.0f, state.Editing ? 1.5f : 1.0f });
			PushNumericTextCommand(ctx, fieldRect, textRect, state.Editing ? state.Buffer : std::to_string(value),
				theme, state.Cursor, state.SelStart, state.SelEnd, state.ScrollX, state.Editing && ctx.Focus() == id, true,
				error ? theme.Danger : theme.Text);
			if (!unit.empty())
			{
				ctx.Commands().push_back({ WuiDrawKind::Text,
					{ fieldRect.X + fieldRect.W - 4.0f - ctx.MeasureTextWidth(unit, fontSize),
						fieldRect.Y + (fieldRect.H - fontSize) * 0.5f, 0, 0 },
					theme.TextMuted, 0, 1.0f, unit, fontSize, false });
			}
			if (steppers)
			{
				const bool decHover = ctx.IsHovered(decRect);
				const bool incHover = ctx.IsHovered(incRect);
				ctx.Commands().push_back({ WuiDrawKind::Rect, decRect, decHover ? theme.ButtonHover : theme.ButtonBg, 3.0f });
				ctx.Commands().push_back({ WuiDrawKind::RectOutline, decRect, theme.Border, 3.0f, 1.0f });
				ctx.Commands().push_back({ WuiDrawKind::Rect, incRect, incHover ? theme.ButtonHover : theme.ButtonBg, 3.0f });
				ctx.Commands().push_back({ WuiDrawKind::RectOutline, incRect, theme.Border, 3.0f, 1.0f });
				const float glyphSize = 15.0f;
				ctx.Commands().push_back({ WuiDrawKind::Text,
					{ decRect.X + (decRect.W - ctx.MeasureTextWidth("-", glyphSize)) * 0.5f,
						decRect.Y + (decRect.H - glyphSize) * 0.5f, 0, 0 },
					theme.Text, 0, 1.0f, "-", glyphSize, false });
				ctx.Commands().push_back({ WuiDrawKind::Text,
					{ incRect.X + (incRect.W - ctx.MeasureTextWidth("+", glyphSize)) * 0.5f,
						incRect.Y + (incRect.H - glyphSize) * 0.5f, 0, 0 },
					theme.Text, 0, 1.0f, "+", glyphSize, false });
			}
			DrawFocusRing(ctx, rect, id, theme);
			return changed;
		}

}

bool NumberFieldInt(WuiContext& ctx, WuiId id, const WuiRect& rect, int64_t& value, int64_t min, int64_t max, const WuiTheme& theme, const WuiNumberStyle& style){
		return IntNumberFieldCore(ctx, id, rect, value, min, max, theme, style,
			style.Steppers, "number-field");
	}


bool StepperInt(WuiContext& ctx, WuiId id, const WuiRect& rect, int& value, int min, int max, const WuiTheme& theme, const WuiNumberStyle& style){
		int64_t wide = static_cast<int64_t>(value);
		const bool changed = IntNumberFieldCore(ctx, id, rect, wide, static_cast<int64_t>(min),
			static_cast<int64_t>(max), theme, style, true, "stepper");
		value = static_cast<int>(wide);
		return changed;
	}


namespace
{
	void DrawResetArrow(WuiContext& ctx, const WuiRect& face, const WuiColor& color)
	{
		// The artwork uses a 16-unit view box inside a 14-unit icon.
		const float unit = std::min({ face.W, face.H, 14.0f }) / 16.0f;
		const glm::vec2 center { face.X + face.W * 0.5f, face.Y + face.H * 0.5f };
		const auto point = [&](float x, float y) { return center + glm::vec2 { x - 8.0f, y - 8.0f } * unit; };
		const float stroke = std::clamp(1.0f / UiScale(), 1.45f * unit, 2.0f * unit);
		const float half = stroke * 0.5f;
		const auto quad = [&](glm::vec2 a, glm::vec2 b, glm::vec2 c, glm::vec2 d)
		{
			WuiDrawCommand command;
			command.Kind = WuiDrawKind::Quad;
			command.Color = color;
			command.Vertices = { a, b, c, d };
			ctx.Commands().push_back(std::move(command));
		};
		// A short bevel rounds each exposed end at this scale.
		const auto cap = [&](glm::vec2 end, glm::vec2 direction)
		{
			const glm::vec2 normal = glm::vec2 { -direction.y, direction.x } * half;
			const glm::vec2 tip = end + direction * half;
			const glm::vec2 bevel = normal * 0.41421356f; // tan(22.5 degrees)
			quad(end + normal, tip + bevel, tip - bevel, end - normal);
		};
		const glm::vec2 top = point(2.0f, 3.4f), bottom = point(2.0f, 12.6f);
		PushLineQuad(ctx, top, bottom, stroke, color);
		cap(top, { 0.0f, -1.0f });
		cap(bottom, { 0.0f, 1.0f });

		const glm::vec2 tip = point(4.5f, 6.5f);
		for (float side : { -1.0f, 1.0f })
		{
			const glm::vec2 end = point(7.8f, 6.5f + side * 3.3f);
			PushLineQuad(ctx, tip, end, stroke, color);
			cap(end, glm::normalize(end - tip));
		}
		cap(tip, { -1.0f, 0.0f });
		PushLineQuad(ctx, point(5.0f, 6.5f), point(10.2f, 6.5f), stroke, color);

		// Share the inner and outer vertices of the return bend so adjacent
		// segments cannot leave cracks at fractional UI scales.
		const glm::vec2 bend = point(10.2f, 9.85f);
		const float radius = 3.35f * unit;
		glm::vec2 inner = bend - glm::vec2 { 0.0f, radius - half };
		glm::vec2 outer = bend - glm::vec2 { 0.0f, radius + half };
		constexpr int segments = 10;
		constexpr float pi = 3.14159265358979323846f;
		for (int i = 1; i <= segments; ++i)
		{
			const float angle = pi * static_cast<float>(i) / segments;
			const glm::vec2 direction { std::sin(angle), -std::cos(angle) };
			const glm::vec2 nextInner = bend + direction * (radius - half);
			const glm::vec2 nextOuter = bend + direction * (radius + half);
			quad(inner, nextInner, nextOuter, outer);
			inner = nextInner;
			outer = nextOuter;
		}
		const glm::vec2 tail = point(8.5f, 13.2f);
		PushLineQuad(ctx, point(10.2f, 13.2f), tail, stroke, color);
		cap(tail, { -1.0f, 0.0f });
	}

	void DrawResetFieldFrame(WuiContext& ctx, const WuiRect& suffix, const WuiTheme& theme)
	{
		const float radius = std::min({ 3.0f, suffix.W * 0.5f, suffix.H * 0.5f });
		auto& commands = ctx.Commands();
		commands.push_back({ WuiDrawKind::Rect, suffix, theme.ButtonBg, radius });
		commands.push_back({ WuiDrawKind::RectOutline, suffix, theme.Border, radius, 1.0f });
		// Continue the input's top and bottom edges through both adjoining
		// corners. Only the background overlaps the input, never the target.
		const float overlap = std::min(4.0f, suffix.W * 0.5f);
		const float x = suffix.X - overlap;
		const float width = overlap + radius;
		commands.push_back({ WuiDrawKind::Rect, { x, suffix.Y, width, 1.0f }, theme.Border });
		commands.push_back({ WuiDrawKind::Rect, { x, suffix.Y + 1.0f, width, suffix.H - 2.0f }, theme.ButtonBg });
		commands.push_back({ WuiDrawKind::Rect, { x, suffix.Y + suffix.H - 1.0f, width, 1.0f }, theme.Border });
	}
}

void DiscardResetDraft(WuiContext& ctx, WuiId field)
{
	WuiNumericSession<WuiNumericState>::DiscardField(ctx, field);
}

bool ResetFieldEnd(WuiContext& ctx, WuiId id, const WuiRect& suffix, bool modified, bool enabled,
	const WuiTheme& theme, const std::string& label, const std::string& tooltip, bool framed)
{
	if (suffix.W <= 2.0f || suffix.H <= 2.0f)
		return false;
	if (framed)
		DrawResetFieldFrame(ctx, suffix, theme);
	if (!modified)
		return false;

	WuiColor divider = theme.TextMuted;
	divider.A *= 0.28f;
	ctx.Commands().push_back({ WuiDrawKind::Rect,
		{ suffix.X, suffix.Y + suffix.H * 0.25f, 1.0f, suffix.H * 0.5f }, divider });
	return ResetDefaultButton(ctx, id, suffix, enabled, theme, label, tooltip);
}

bool ResetDefaultButton(WuiContext& ctx, WuiId id, const WuiRect& rect, bool modified, const WuiTheme& theme, const std::string& label, const std::string& tooltip){
		if (rect.W <= 2.0f || rect.H <= 2.0f)
			return false;
		const float box = std::min(std::min(rect.W, rect.H), 20.0f);
		const WuiRect face { rect.X + (rect.W - box) * 0.5f, rect.Y + (rect.H - box) * 0.5f, box, box };
		const bool hoveredAny = ctx.IsHovered(rect);
		const bool hovered = modified && hoveredAny;
		const bool focused = modified && ctx.Focus() == id;
		const bool pressed = hovered && ctx.Input().MouseDown[0];
		const WuiColor color = !modified ? theme.TextDisabled
			: (pressed ? theme.Text : (hovered || focused ? theme.Accent : theme.TextMuted));
		if (hovered)
			ctx.Commands().push_back({ WuiDrawKind::Rect, face, pressed ? theme.Selection : theme.ButtonHover,
				theme.Radius });

		DrawResetArrow(ctx, face, color);
		RegisterAccessNode(id, "button", rect, label.empty() ? Tr("wui.prop.reset.name", "Reset") : label,
			modified ? "modified" : "default", modified, modified, focused, tooltip);
		if (modified)
			ctx.RegisterFocusable(id, rect);
		if (hovered)
			ctx.SetCursor(WuiCursor::Hand);
		if (focused)
			DrawFocusRing(ctx, face, id, theme);
		if (hoveredAny && !tooltip.empty())
			Tooltip(ctx, rect, tooltip);
		return ctx.ActivateButton(id, rect, modified);
	}

namespace WuiWidgetsDetail
{

glm::vec3 ColorToHsv(const glm::vec3& rgb){
			const float maxChannel = std::max(rgb.x, std::max(rgb.y, rgb.z));
			const float minChannel = std::min(rgb.x, std::min(rgb.y, rgb.z));
			const float delta = maxChannel - minChannel;
			float hue = 0.0f;
			if (delta > 1e-6f)
			{
				if (maxChannel == rgb.x) hue = 60.0f * std::fmod((rgb.y - rgb.z) / delta, 6.0f);
				else if (maxChannel == rgb.y) hue = 60.0f * ((rgb.z - rgb.x) / delta + 2.0f);
				else hue = 60.0f * ((rgb.x - rgb.y) / delta + 4.0f);
			}
			if (hue < 0.0f) hue += 360.0f;
			const float saturation = maxChannel <= 1e-6f ? 0.0f : delta / maxChannel;
			return { hue, saturation, maxChannel };
		}


glm::vec3 HsvToColor(const glm::vec3& hsv){
			const float hue = std::fmod(std::fmod(hsv.x, 360.0f) + 360.0f, 360.0f);
			const float saturation = std::clamp(hsv.y, 0.0f, 1.0f);
			const float value = std::clamp(hsv.z, 0.0f, 1.0f);
			const float c = value * saturation;
			const float x = c * (1.0f - std::fabs(std::fmod(hue / 60.0f, 2.0f) - 1.0f));
			const float m = value - c;
			glm::vec3 rgb { 0.0f };
			if (hue < 60.0f) rgb = { c, x, 0.0f };
			else if (hue < 120.0f) rgb = { x, c, 0.0f };
			else if (hue < 180.0f) rgb = { 0.0f, c, x };
			else if (hue < 240.0f) rgb = { 0.0f, x, c };
			else if (hue < 300.0f) rgb = { x, 0.0f, c };
			else rgb = { c, 0.0f, x };
			return rgb + glm::vec3 { m };
		}


WuiColor ToWuiColor(const glm::vec3& rgb, float alpha ){
			return { std::clamp(rgb.x, 0.0f, 1.0f), std::clamp(rgb.y, 0.0f, 1.0f),
				std::clamp(rgb.z, 0.0f, 1.0f), std::clamp(alpha, 0.0f, 1.0f) };
		}


std::string FormatColorHex(const glm::vec4& rgba){
			const auto channel = [](float value)
			{
				return static_cast<unsigned>(std::lround(std::clamp(value, 0.0f, 1.0f) * 255.0f));
			};
			char buffer[16] = {};
			const bool opaque = rgba.a >= 0.999f;
			std::snprintf(buffer, sizeof(buffer), opaque ? "#%02X%02X%02X" : "#%02X%02X%02X%02X",
				channel(rgba.r), channel(rgba.g), channel(rgba.b), channel(rgba.a));
			return buffer;
		}


bool ParseColorHex(std::string_view text, glm::vec4& out){
			size_t begin = 0;
			size_t end = text.size();
			while (begin < end && (text[begin] == ' ' || text[begin] == '\t'))
				++begin;
			while (end > begin && (text[end - 1] == ' ' || text[end - 1] == '\t'))
				--end;
			if (begin < end && text[begin] == '#')
				++begin;
			const size_t digits = end - begin;
			if (digits != 6 && digits != 8)
				return false;
			for (size_t i = begin; i < end; ++i)
			{
				const char c = text[i];
				const bool hexDigit = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
				if (!hexDigit)
					return false;
			}
			const auto byteAt = [&text, begin](size_t offset)
			{
				const char pair[3] = { text[begin + offset], text[begin + offset + 1], 0 };
				return static_cast<float>(std::strtoul(pair, nullptr, 16)) / 255.0f;
			};
			out = glm::vec4 { byteAt(0), byteAt(2), byteAt(4), digits == 8 ? byteAt(6) : 1.0f };
			return true;
		}


bool SameColor(const glm::vec4& a, const glm::vec4& b){
			return a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a;
		}

}

bool TableHeader(WuiContext& ctx, WuiId id, const WuiRect& table, const std::vector<std::string>& columns, const std::vector<float>& columnWidths, int& sortColumn, bool& ascending, const WuiTheme& theme){
		ctx.Commands().push_back({ WuiDrawKind::Rect, table, theme.PanelHeader, 0.0f });
		ctx.Commands().push_back({ WuiDrawKind::Rect,
			{ table.X, table.Y + std::max(0.0f, table.H - 1.0f), table.W, 1.0f }, theme.BorderStrong, 0.0f });
		{
			std::string sortInfo;
			if (sortColumn >= 0 && sortColumn < static_cast<int>(columns.size()))
				sortInfo = "sort=" + columns[static_cast<size_t>(sortColumn)] + (ascending ? " asc" : " desc");
			// Even before sorting, the row needs a name for assistive clients.
			std::string heading;
			for (const auto& column : columns)
			{
				if (!heading.empty()) heading += " · ";
				heading += column;
			}
			RegisterAccessNode(id, "table-header-row", table, heading, sortInfo, true, true);
		}

		const float fontSize = theme.FontSizeBody;
		const float arrowSize = theme.FontSizeCaption;
		const float textPad = theme.PadSmall * 1.5f;
		bool changed = false;
		const size_t count = std::min(columns.size(), columnWidths.size());
		for (size_t i = 0; i < count; ++i)
		{
			const WuiRect cell = TableCell(table, columnWidths, 0, i, table.H);
			const WuiId columnId = DerivedChildId(id, ".col.", i);
			const bool sorted = sortColumn == static_cast<int>(i);
			const bool focused = ctx.Focus() == columnId;
			RegisterAccessNode(columnId, "table-header", cell, columns[i],
				sorted ? (ascending ? "asc" : "desc") : std::string(), true, true, focused);
			ctx.RegisterFocusable(columnId, cell);
			const bool hovered = ctx.IsHovered(cell);
			if (hovered)
			{
				ctx.Commands().push_back({ WuiDrawKind::Rect,
					{ cell.X, cell.Y, cell.W, std::max(0.0f, cell.H - 1.0f) }, theme.HoverBg, 0.0f });
				ctx.SetCursor(WuiCursor::Hand);
			}
			const float labelBudget = std::max(0.0f, cell.W - textPad - kTableSortArrowReserve);
			const std::string label = EllipsizeToWidth(ctx, columns[i], labelBudget, fontSize);
			ctx.Commands().push_back({ WuiDrawKind::Text,
				{ cell.X + textPad, cell.Y + (cell.H - fontSize) * 0.5f, 0, 0 },
				sorted ? theme.Text : theme.TextMuted, 0, 1.0f, label, fontSize, false });
			if (sorted)
			{
				const std::string arrow = ascending ? "▲" : "▼";
				const float arrowWidth = ctx.MeasureTextWidth(arrow, arrowSize);
				ctx.Commands().push_back({ WuiDrawKind::Text,
					{ cell.X + cell.W - kTableSortArrowReserve + std::max(0.0f, (kTableSortArrowReserve - arrowWidth) * 0.5f),
					  cell.Y + (cell.H - arrowSize) * 0.5f, 0, 0 },
					theme.Text, 0, 1.0f, arrow, arrowSize, false });
			}
			DrawFocusRing(ctx, cell, columnId, theme);
			const bool activated = ctx.RouteTarget(columnId, cell, "table-header", WuiTargetIntent::Activate,
				true, HashId(columns[i].c_str())).Activated;
			if (activated)
			{
				if (sorted)
					ascending = !ascending;
				else
					sortColumn = static_cast<int>(i);
				changed = true;
			}
		}
		return changed;
	}


bool ColorField(WuiContext& ctx, WuiId id, const WuiRect& rect, glm::vec4& rgba, const WuiTheme& theme){
		WuiColorFieldState& state = ctx.Persist<WuiColorFieldState>(id, {});
		if (!state.Initialized)
		{
			state.Hex = FormatColorHex(rgba);
			state.Initialized = true;
		}
		const WuiId hexId = DerivedChildId(id, ".hex.", 0);
		const bool focused = ctx.Focus() == id;
		const bool hovered = ctx.IsHovered(rect);
		const bool open = ctx.IsPopupOpen(id);
		const std::string canonical = FormatColorHex(rgba);
		RegisterAccessNode(id, "color-field", rect, std::string(), canonical, true, true, focused);
		ctx.RegisterFocusable(id, rect);
		ctx.Commands().push_back({ WuiDrawKind::Rect, rect,
			(hovered || open) ? theme.ButtonHover : theme.ButtonBg, 3.0f });
		ctx.Commands().push_back({ WuiDrawKind::RectOutline, rect,
			focused ? theme.Accent : theme.Border, 3.0f, focused ? 1.5f : 1.0f });

		const float swatchH = std::max(0.0f, rect.H - kColorSwatchInset * 2.0f);
		const float swatchRoom = rect.W - kColorSwatchInset - 2.f * theme.PadSmall
			- ctx.MeasureTextWidth(canonical, theme.FontSizeBody);
		const WuiRect swatch { rect.X + kColorSwatchInset, rect.Y + kColorSwatchInset,
			std::max(kColorSwatchWidth, std::min(swatchH, swatchRoom)), swatchH };
		ctx.Commands().push_back({ WuiDrawKind::Rect, swatch, theme.ButtonBg, theme.Radius });
		for (int cx = 0; kColorCheckerSize * static_cast<float>(cx) < swatch.W; ++cx)
		{
			for (int cy = 0; kColorCheckerSize * static_cast<float>(cy) < swatch.H; ++cy)
			{
				if (((cx + cy) & 1) == 0)
					continue;
				const float offsetX = kColorCheckerSize * static_cast<float>(cx);
				const float offsetY = kColorCheckerSize * static_cast<float>(cy);
				const WuiRect square { swatch.X + offsetX, swatch.Y + offsetY,
					std::min(kColorCheckerSize, swatch.W - offsetX), std::min(kColorCheckerSize, swatch.H - offsetY) };
				ctx.Commands().push_back({ WuiDrawKind::Rect, square, theme.ButtonHover, 0.0f });
			}
		}
		ctx.Commands().push_back({ WuiDrawKind::Rect, swatch,
			WuiColor { std::clamp(rgba.r, 0.0f, 1.0f), std::clamp(rgba.g, 0.0f, 1.0f),
				std::clamp(rgba.b, 0.0f, 1.0f), std::clamp(rgba.a, 0.0f, 1.0f) }, theme.Radius });

		const float textX = swatch.X + swatch.W + theme.PadSmall;
		const float room = std::max(0.0f, rect.X + rect.W - textX - theme.PadSmall);
		const auto shown = EllipsizeToWidth(ctx, canonical, room, theme.FontSizeBody);
		if (!shown.empty())
			ctx.Commands().push_back({ WuiDrawKind::Text,
				{ textX, rect.Y + (rect.H - theme.FontSizeBody) * 0.5f, 0, 0 },
				theme.Text, 0, 1.0f, shown, theme.FontSizeBody, false });
		if (hovered && !open && shown != canonical) Tooltip(ctx, rect, canonical);
		DrawFocusRing(ctx, rect, id, theme);

		bool changed = false;
		const bool keyToggle = focused && (ctx.WasKeyPressed(KeyCodes::Enter) || ctx.WasKeyPressed(KeyCodes::Space));
		if (ctx.RouteTarget(id, rect, "color-field", WuiTargetIntent::Press).Pressed || keyToggle)
		{
			if (open)
				ctx.ClosePopup(id);
			else
			{
				state.Hex = canonical;
				ctx.OpenPopup(id);
			}
		}
		if (!ctx.IsPopupOpen(id))
		{
			state.DragTarget = kColorDragNone;
			return false;
		}

		// The picker may extend outside the scroll area that owns the field.
		// Use window coordinates for both visual and input clipping.
		WuiDeferredPopupScope popup(ctx);
		const float viewportHeight = ctx.Input().ViewportSize.y;
		const float height = std::clamp(viewportHeight - theme.Pad,
			kColorPopupHeight - kColorSvHeight + 48.f, kColorPopupHeight);
		WuiRect panel { rect.X, rect.Y + rect.H + 2.0f, kColorPopupWidth, height };
		if (panel.Y + panel.H > viewportHeight)
			panel.Y = rect.Y - panel.H - 2.0f;
		panel.Y = std::max(4.0f, std::min(panel.Y, std::max(4.0f, viewportHeight - panel.H - 4.0f)));
		panel.X = std::max(4.0f, std::min(panel.X, std::max(4.0f, ctx.Input().ViewportSize.x - panel.W - 4.0f)));
		DrawPanelSurface(ctx, panel, theme);

		if (!state.HsvValid)
		{
			const glm::vec3 hsv = ColorToHsv(glm::vec3 { rgba });
			state.H = hsv.x;
			state.S = hsv.y;
			state.V = hsv.z;
			state.HsvValid = true;
		}
		else
		{
			const glm::vec3 derived = HsvToColor({ state.H, state.S, state.V });
			if (std::fabs(derived.x - rgba.r) > 1.0f / 255.0f || std::fabs(derived.y - rgba.g) > 1.0f / 255.0f
				|| std::fabs(derived.z - rgba.b) > 1.0f / 255.0f)
			{
				const glm::vec3 hsv = ColorToHsv(glm::vec3 { rgba });
				state.H = hsv.x;
				state.S = hsv.y;
				state.V = hsv.z;
			}
		}
		const glm::vec3 hueColor = HsvToColor({ state.H, 1.0f, 1.0f });
		const WuiRect svRect { panel.X + theme.Pad, panel.Y + theme.Pad,
			panel.W - theme.Pad * 2.0f, kColorSvHeight - (kColorPopupHeight - height) };
		{
			WuiDrawCommand gradient;
			gradient.Kind = WuiDrawKind::Gradient;
			gradient.Rect = svRect;
			gradient.Corners = { ToWuiColor({ 1.0f, 1.0f, 1.0f }), ToWuiColor(hueColor),
				ToWuiColor({ 0.0f, 0.0f, 0.0f }), ToWuiColor({ 0.0f, 0.0f, 0.0f }) };
			ctx.Commands().push_back(gradient);
			ctx.Commands().push_back({ WuiDrawKind::RectOutline, svRect, theme.Border, 3.0f, 1.0f });
			const glm::vec2 marker { svRect.X + state.S * svRect.W, svRect.Y + (1.0f - state.V) * svRect.H };
			const WuiRect markerRect { marker.x - 5.0f, marker.y - 5.0f, 10.0f, 10.0f };
			ctx.Commands().push_back({ WuiDrawKind::RectOutline, markerRect, { 0, 0, 0, 1 }, 5.0f, 1.0f });
			ctx.Commands().push_back({ WuiDrawKind::RectOutline,
				{ markerRect.X + 1.0f, markerRect.Y + 1.0f, 8.0f, 8.0f }, { 1, 1, 1, 1 }, 4.0f, 1.0f });
			RegisterAccessNode(DerivedChildId(id, ".sv.", 0), "color-area", svRect,
				Wui::Tr("wui.color.saturation_value", "Saturation / Value"),
				FloatToText(state.S) + "," + FloatToText(state.V), true, true, false);
			const auto gesture = ctx.RouteTarget(DerivedChildId(id, ".sv.", 0), svRect,
				"color-area", WuiTargetIntent::Drag);
			if (!gesture.Cancelled && (gesture.Pressed || gesture.Held || gesture.Released))
			{
				state.S = std::clamp((ctx.Input().MousePos.x - svRect.X) / std::max(1.0f, svRect.W), 0.0f, 1.0f);
				state.V = 1.0f - std::clamp((ctx.Input().MousePos.y - svRect.Y) / std::max(1.0f, svRect.H), 0.0f, 1.0f);
				ctx.SetCursor(WuiCursor::Hand);

			}
			else if (ctx.IsHovered(svRect))
				ctx.SetCursor(WuiCursor::Hand);
		}

		const WuiRect hueRect { panel.X + theme.Pad, svRect.Y + svRect.H + 8.0f,
			panel.W - theme.Pad * 2.0f, kColorBarHeight };
		for (int segment = 0; segment < 6; ++segment)
		{
			const float left = static_cast<float>(segment) / 6.0f;
			const float right = static_cast<float>(segment + 1) / 6.0f;
			const WuiRect band { hueRect.X + hueRect.W * left, hueRect.Y, hueRect.W * (right - left) + 0.5f, hueRect.H };
			WuiDrawCommand gradient;
			gradient.Kind = WuiDrawKind::Gradient;
			gradient.Rect = band;
			const WuiColor from = ToWuiColor(HsvToColor({ left * 360.0f, 1.0f, 1.0f }));
			const WuiColor to = ToWuiColor(HsvToColor({ right * 360.0f, 1.0f, 1.0f }));
			gradient.Corners = { from, to, to, from };
			ctx.Commands().push_back(gradient);
		}
		ctx.Commands().push_back({ WuiDrawKind::RectOutline, hueRect, theme.Border, 3.0f, 1.0f });
		{
			const float hueX = hueRect.X + (state.H / 360.0f) * hueRect.W;
			const WuiRect thumb { hueX - 2.0f, hueRect.Y - 2.0f, 4.0f, hueRect.H + 4.0f };
			ctx.Commands().push_back({ WuiDrawKind::RectOutline, thumb, { 1, 1, 1, 1 }, 2.0f, 2.0f });
			RegisterAccessNode(DerivedChildId(id, ".hue.", 0), "slider", hueRect,
				Wui::Tr("wui.color.hue", "Hue"), FloatToText(state.H) + "°", true, true, false);
			const auto gesture = ctx.RouteTarget(DerivedChildId(id, ".hue.", 0), hueRect,
				"slider", WuiTargetIntent::Drag);
			if (!gesture.Cancelled && (gesture.Pressed || gesture.Held || gesture.Released))
			{
				state.H = std::clamp((ctx.Input().MousePos.x - hueRect.X) / std::max(1.0f, hueRect.W), 0.0f, 1.0f) * 360.0f;
				ctx.SetCursor(WuiCursor::Hand);

			}
			else if (ctx.IsHovered(hueRect))
				ctx.SetCursor(WuiCursor::Hand);
		}

		const WuiRect alphaRect { panel.X + theme.Pad, hueRect.Y + hueRect.H + 6.0f,
			panel.W - theme.Pad * 2.0f, kColorBarHeight };
		ctx.Commands().push_back({ WuiDrawKind::Rect, alphaRect, theme.ButtonBg, 2.0f });
		for (int cx = 0; kColorCheckerSize * static_cast<float>(cx) < alphaRect.W; ++cx)
		{
			for (int cy = 0; kColorCheckerSize * static_cast<float>(cy) < alphaRect.H; ++cy)
			{
				if (((cx + cy) & 1) == 0)
					continue;
				ctx.Commands().push_back({ WuiDrawKind::Rect,
					{ alphaRect.X + kColorCheckerSize * static_cast<float>(cx),
					  alphaRect.Y + kColorCheckerSize * static_cast<float>(cy),
					  kColorCheckerSize, kColorCheckerSize }, theme.ButtonHover, 0.0f });
			}
		}
		{
			const glm::vec3 rgb { rgba };
			WuiDrawCommand gradient;
			gradient.Kind = WuiDrawKind::Gradient;
			gradient.Rect = alphaRect;
			gradient.Corners = { ToWuiColor(rgb, 1.0f), ToWuiColor(rgb, 0.0f),
				ToWuiColor(rgb, 0.0f), ToWuiColor(rgb, 1.0f) };
			ctx.Commands().push_back(gradient);
			ctx.Commands().push_back({ WuiDrawKind::RectOutline, alphaRect, theme.Border, 3.0f, 1.0f });
			const WuiRect thumb { alphaRect.X + rgba.a * alphaRect.W - 2.0f, alphaRect.Y - 2.0f, 4.0f, alphaRect.H + 4.0f };
			ctx.Commands().push_back({ WuiDrawKind::RectOutline, thumb, { 1, 1, 1, 1 }, 2.0f, 2.0f });
			RegisterAccessNode(DerivedChildId(id, ".alpha.", 0), "slider", alphaRect,
				Wui::Tr("wui.color.alpha", "Alpha"), FloatToText(rgba.a), true, true, false);
			const auto gesture = ctx.RouteTarget(DerivedChildId(id, ".alpha.", 0), alphaRect,
				"slider", WuiTargetIntent::Drag);
			if (!gesture.Cancelled && (gesture.Pressed || gesture.Held || gesture.Released))
			{
				rgba.a = std::clamp((ctx.Input().MousePos.x - alphaRect.X) / std::max(1.0f, alphaRect.W), 0.0f, 1.0f);
				changed = true;
				ctx.SetCursor(WuiCursor::Hand);

			}
			else if (ctx.IsHovered(alphaRect))
				ctx.SetCursor(WuiCursor::Hand);
		}

		{
			const glm::vec3 rgb = HsvToColor({ state.H, state.S, state.V });
			if (std::fabs(rgb.x - rgba.r) > 1.0f / 255.0f || std::fabs(rgb.y - rgba.g) > 1.0f / 255.0f
				|| std::fabs(rgb.z - rgba.b) > 1.0f / 255.0f)
			{
				rgba.r = rgb.x;
				rgba.g = rgb.y;
				rgba.b = rgb.z;
				changed = true;
			}
		}

		const WuiRect hexRect { panel.X + theme.Pad, alphaRect.Y + alphaRect.H + 8.0f,
			panel.W - theme.Pad * 2.0f, kColorHexRowHeight };
		const bool hexFocused = ctx.Focus() == hexId;
		if (!hexFocused)
			state.Hex = FormatColorHex(rgba);
		glm::vec4 parsed = rgba;
		const bool validBeforeInput = ParseColorHex(state.Hex, parsed);
		TextFieldEx(ctx, hexId, hexRect, state.Hex, theme,
			validBeforeInput ? std::string() : std::string("Invalid hex (use #RRGGBB or #RRGGBBAA)"));
		if (hexFocused && ParseColorHex(state.Hex, parsed) && !SameColor(parsed, rgba))
		{
			rgba = parsed;
			changed = true;
		}

		float rowY = hexRect.Y + hexRect.H + theme.FontSizeCaption + 3.0f;
		for (int i = 0; i < 4; ++i)
		{
			const WuiRect row { panel.X + theme.Pad, rowY,
				panel.W - theme.Pad * 2.0f, kColorChannelRowHeight };
			const std::string channel(1, "RGBA"[i]);
			ctx.Commands().push_back({ WuiDrawKind::Text,
				{ row.X, row.Y + (row.H - theme.FontSizeCaption) * 0.5f, 0, 0 },
				theme.TextMuted, 0, 1.0f, channel, theme.FontSizeCaption, false });
			const WuiRect sliderRect { row.X + kColorChannelLabelWidth, row.Y,
				std::max(20.0f, row.W - kColorChannelLabelWidth - kColorChannelValueWidth), row.H };
			const float before = rgba[i];
			SliderFloat(ctx, DerivedChildId(id, ".slider.", static_cast<size_t>(i)), sliderRect,
				rgba[i], 0.0f, 1.0f, theme);
			if (rgba[i] != before)
				changed = true;
			char valueText[16] = {};
			std::snprintf(valueText, sizeof(valueText), "%.2f", rgba[i]);
			ctx.Commands().push_back({ WuiDrawKind::Text,
				{ row.X + row.W - kColorChannelValueWidth + theme.PadSmall,
				  row.Y + (row.H - theme.FontSizeCaption) * 0.5f, 0, 0 },
				theme.Text, 0, 1.0f, valueText, theme.FontSizeCaption, false });
			rowY += row.H;
		}

		rowY += 6.0f;
		const float presetCell = kColorPresetCell;
		const float presetGap = std::max(1.0f, (panel.W - theme.Pad * 2.0f
			- presetCell * static_cast<float>(kColorPresetColumns)) / static_cast<float>(kColorPresetColumns - 1));
		for (int preset = 0; preset < kColorPresetColumns * kColorPresetRows; ++preset)
		{
			const int column = preset % kColorPresetColumns;
			const int rowIndex = preset / kColorPresetColumns;
			const WuiRect cell { panel.X + theme.Pad + (presetCell + presetGap) * static_cast<float>(column),
				rowY + (presetCell + 4.0f) * static_cast<float>(rowIndex), presetCell, presetCell };
			const glm::vec3 presetRgb = kColorPresets[preset];
			const bool hovered = ctx.IsHovered(cell);
			ctx.Commands().push_back({ WuiDrawKind::Rect, cell, ToWuiColor(presetRgb), 3.0f });
			ctx.Commands().push_back({ WuiDrawKind::RectOutline, cell,
				hovered ? theme.Accent : theme.Border, 3.0f, hovered ? 2.0f : 1.0f });
			RegisterAccessNode(DerivedChildId(id, ".preset.", static_cast<size_t>(preset)), "color-swatch",
				cell, FormatColorHex(glm::vec4 { presetRgb, 1.0f }), std::string(), true, true, false);
			if (hovered)
				ctx.SetCursor(WuiCursor::Hand);
			if (ctx.RouteTarget(DerivedChildId(id, ".preset.", static_cast<size_t>(preset)),
				cell, "color-swatch", WuiTargetIntent::Activate).Activated)
			{
				rgba = glm::vec4 { presetRgb, rgba.a };
				const glm::vec3 hsv = ColorToHsv(presetRgb);
				state.H = hsv.x;
				state.S = hsv.y;
				state.V = hsv.z;
				changed = true;
				ctx.ConsumePointerClick();
			}
		}

		ctx.ClosePopupsOnOutsideClick({ id }, panel);
		if (ctx.WasKeyPressed(KeyCodes::Escape) && !hexFocused)
			ctx.ClosePopup(id);
		if (ctx.IsPopupOpen(id))
		{
			ctx.PushHoverBlocker(panel);
			ctx.RegisterOverlayRect(panel);
		}
		return changed;
	}


bool Splitter(WuiContext& ctx, WuiId id, const WuiRect& rect, bool vertical, float& value, float minValue, float maxValue, const WuiTheme& theme, bool reverse){
		return Splitter(ctx, id, rect, vertical, value, minValue, maxValue, theme, reverse, nullptr);
	}

bool Splitter(WuiContext& ctx, WuiId id, const WuiRect& rect, bool vertical, float& value,
	float minValue, float maxValue, const WuiTheme& theme, bool reverse, bool* doubleClicked){
		const float lo = std::min(minValue, maxValue);
		const float hi = std::max(minValue, maxValue);
		const float centerX = rect.X + rect.W * 0.5f;
		const float centerY = rect.Y + rect.H * 0.5f;
		const WuiRect band = vertical
			? WuiRect { centerX - kSplitterHitWidth * 0.5f, rect.Y, kSplitterHitWidth, rect.H }
			: WuiRect { rect.X, centerY - kSplitterHitWidth * 0.5f, rect.W, kSplitterHitWidth };

		WuiSplitterState& state = ctx.Persist<WuiSplitterState>(id, {});
		const bool focused = ctx.Focus() == id;
		RegisterAccessNode(id, "splitter", band, std::string(), FloatToText(value), true, true, focused);
		ctx.RegisterFocusable(id, band);

		const bool hovered = ctx.IsHovered(band);
		bool changed = false;
		const auto gesture = ctx.RouteTarget(id, band, "splitter", WuiTargetIntent::Drag, true, vertical ? 1 : 2);
		if (doubleClicked) *doubleClicked = gesture.Activated && gesture.DoubleClicked && !gesture.Cancelled;
		if (!gesture.Held && !gesture.Released) state.Dragging = false;
		if (gesture.Pressed && !gesture.Cancelled)
		{
			state.Dragging = true;
			state.PressValue = value;
			state.PressAxis = vertical ? gesture.PressPosition.x : gesture.PressPosition.y;
			ctx.SetFocus(id);
		}
		if (state.Dragging)
		{
			const float axis = vertical ? ctx.Input().MousePos.x : ctx.Input().MousePos.y;
			const float travel = (axis - state.PressAxis) * (reverse ? -1.0f : 1.0f);
			const float next = std::clamp(state.PressValue + travel, lo, hi);
			if (next != value)
			{
				value = next;
				changed = true;
			}
			if (gesture.Released || gesture.Cancelled)
				state.Dragging = false;
		}
		if (focused && !state.Dragging)
		{
			const float step = theme.Pad;
			const float sign = reverse ? -1.0f : 1.0f;
			const float delta = sign * (vertical
				? ((ctx.WasKeyPressed(KeyCodes::Left) ? -step : 0.0f) + (ctx.WasKeyPressed(KeyCodes::Right) ? step : 0.0f))
				: ((ctx.WasKeyPressed(KeyCodes::Up) ? -step : 0.0f) + (ctx.WasKeyPressed(KeyCodes::Down) ? step : 0.0f)));
			if (delta != 0.0f)
			{
				const float next = std::clamp(value + delta, lo, hi);
				if (next != value)
				{
					value = next;
					changed = true;
				}
			}
		}

		const WuiColor color = state.Dragging ? theme.TextMuted
			: (hovered ? theme.BorderStrong : theme.Border);
		const WuiRect line = vertical
			? WuiRect { centerX - kSplitterLineWidth * 0.5f, rect.Y, kSplitterLineWidth, rect.H }
			: WuiRect { rect.X, centerY - kSplitterLineWidth * 0.5f, rect.W, kSplitterLineWidth };
		ctx.Commands().push_back({ WuiDrawKind::Rect, line, color, 0.0f });
		if (hovered || state.Dragging)
		{
			ctx.SetCursor(vertical ? WuiCursor::ResizeEW : WuiCursor::ResizeNS);
			const WuiColor grip = state.Dragging ? theme.TextMuted : theme.BorderStrong;
			constexpr float kGripDot = 2.0f;
			constexpr float kGripStep = 4.0f;
			for (int index = -1; index <= 1; ++index)
			{
				const float offset = kGripStep * static_cast<float>(index);
				const WuiRect dot = vertical
					? WuiRect { centerX - kGripDot * 0.5f, centerY + offset - kGripDot * 0.5f,
						kGripDot, kGripDot }
					: WuiRect { centerX + offset - kGripDot * 0.5f, centerY - kGripDot * 0.5f,
						kGripDot, kGripDot };
				ctx.Commands().push_back({ WuiDrawKind::Rect, dot, grip, 1.0f });
			}
		}
		return changed;
	}

namespace WuiWidgetsDetail
{

std::string VecAxisText(float value){
			char buffer[32] = {};
			std::snprintf(buffer, sizeof(buffer), "%.2f", value);
			return buffer;
		}


std::string VecFieldText(const float* value, int count){
			std::string text;
			for (int axis = 0; axis < count; ++axis)
				text += (axis == 0 ? "" : ",") + VecAxisText(value[axis]);
			return text;
		}

}

bool VecFieldCore(WuiContext& ctx, WuiId id, const WuiRect& rect, float* value, int count, int columns, const char* roleKind, const char* axisKind, const char* const* axisLabels, float speed, float minValue, float maxValue, const WuiTheme& theme, int layout){
		const bool focused = ctx.Focus() == id;
		WuiNumericSession<WuiVecFieldState> session(ctx, id, roleKind);
		auto& state = session.State;
		const bool wasEditing = state.Editing;
		if (state.Axis < 0 || state.Axis >= count)
			state.Axis = 0;
		const float lo = minValue < maxValue ? minValue : -1e30f;
		const float hi = minValue < maxValue ? maxValue : 1e30f;
		const float keyboardStep = std::fabs(speed) > 0.0f ? std::fabs(speed) : 1.0f;
		const bool vertical = layout == 1;
		RegisterAccessNode(id, roleKind, rect, std::string(), VecFieldText(value, count), true, true, focused);
		ctx.RegisterFocusable(id, rect);
		bool changed = false;

		const float axisGap = vertical ? 0.0f : theme.PadSmall;
		const auto slotRect = [&](int axis) -> WuiRect
		{
			if (vertical)
			{
				const float rowH = rect.H / static_cast<float>(count);
				return { rect.X, rect.Y + rowH * static_cast<float>(axis), rect.W, rowH };
			}
			const float rows = static_cast<float>((count + columns - 1) / columns);
			const float rowsClamped = std::max(1.0f, rows);
			const float slotW = std::max(0.0f,
				(rect.W - axisGap * static_cast<float>(columns - 1)) / static_cast<float>(columns));
			const float slotH = rect.H / rowsClamped;
			const int row = axis / columns;
			const int column = axis % columns;
			const float slotY = row == 0 ? rect.Y : rect.Y + slotH * static_cast<float>(row);
			return { rect.X + (slotW + axisGap) * static_cast<float>(column),
				slotY, slotW, slotH };
		};
		const auto fieldRect = [&](const WuiRect& slot) -> WuiRect
		{
			const float labelW = std::min(kVecAxisLabelWidth, slot.W);
			return { slot.X + labelW, slot.Y, std::max(0.0f, slot.W - labelW), slot.H };
		};

		const float modifier = ctx.Input().Shift ? 0.1f : (ctx.Input().Ctrl ? 10.0f : 1.0f);
		int pressedAxis = -1;
		WuiTargetInput axisGesture;
		for (int axis = 0; axis < count; ++axis)
		{
			const WuiId key = DerivedChildId(id, ".axis.", static_cast<size_t>(axis));
			const auto gesture = ctx.RouteTarget(key, slotRect(axis), axisKind, WuiTargetIntent::Drag);
			if (gesture.Pressed) pressedAxis = axis;
			if (gesture.Pressed || (pressedAxis < 0 && axis == state.Axis)) axisGesture = gesture;
		}
		const bool activeHovered = ctx.IsHovered(slotRect(state.Axis));
		const WuiRect activeField = fieldRect(slotRect(state.Axis));
		const WuiRect activeTextArea { activeField.X + 5.0f, activeField.Y,
			std::max(1.0f, activeField.W - 10.0f), activeField.H };
		const auto stopVecEdit = [&]()
		{
			state.Editing = false;
			state.Cursor = -1;
			state.SelStart = -1;
			state.SelEnd = -1;
			state.DragAnchor = -1;
			state.ScrollX = 0.0f;
			state.MouseSelecting = false;
		};
		if (state.Editing && pressedAxis == state.Axis) ctx.SetFocus(id);
		if (state.Editing && ctx.Focus() == id)
		{
			ctx.SetTextInputActive(true, /*releaseOnTab=*/true);
			constexpr float kVecFontSize = 14.0f;
			const float fullWidthBefore = ctx.MeasureTextWidth(state.Buffer, kVecFontSize);
			const float prevScrollX = std::clamp(state.ScrollX, 0.0f, std::max(0.0f, fullWidthBefore - activeTextArea.W));
			const float prevOriginX = ComputeTextBoxOriginX(ctx, state.Buffer, activeTextArea.X, activeTextArea.W,
				kVecFontSize, prevScrollX, false);
			if (!session.Resuming)
			{
				WuiTargetPointerScope pointer(ctx, axisGesture);
				HandleTextBoxMouse(ctx, activeField, prevOriginX, kVecFontSize, true, state.Buffer,
					state.Cursor, state.SelStart, state.SelEnd, state.DragAnchor, state.MouseSelecting, true);
			}
			bool submitted = false, cancelled = false;
			if (EditUpdate(ctx, state.Buffer, state.Cursor, state.SelStart, state.SelEnd, submitted, cancelled))
			{
				if (submitted)
				{
					float parsed = 0;
					if (ParseFloatText(state.Buffer, &parsed))
					{
						const float next = std::max(lo, std::min(hi, parsed));
						if (next != value[state.Axis])
						{
							value[state.Axis] = next;
							changed = true;
						}
						stopVecEdit();
					}
				}
				else stopVecEdit();
			}
			else if (ctx.Input().MouseClicked[0] && !activeHovered)
			{
				float parsed = 0;
				if (ParseFloatText(state.Buffer, &parsed))
				{
					const float next = std::max(lo, std::min(hi, parsed));
					if (next != value[state.Axis])
					{
						value[state.Axis] = next;
						changed = true;
					}
					stopVecEdit();
				}
				ctx.SetFocus(0);
			}
			if (state.Editing)
				state.ScrollX = UpdateTextBoxScrollX(ctx, state.Buffer, activeTextArea.W, kVecFontSize,
					prevScrollX, state.Cursor, true, false);
		}
		else if (!state.Editing)
		{
			if (pressedAxis >= 0)
			{
				state.Pressed = true;
				state.Axis = pressedAxis;
				state.PressX = axisGesture.PressPosition.x;
				state.PressValue = value[pressedAxis];
				ctx.SetFocus(id);
			}
			if (axisGesture.Cancelled || (!axisGesture.Held && !axisGesture.Released))
				state.Pressed = state.Dragging = false;
			if (state.Pressed)
			{
				if (axisGesture.Held) ctx.SetTextInputActive(true);
				const float dx = ctx.Input().MousePos.x - state.PressX;
				if (std::fabs(dx) > 1.5f)
					state.Dragging = true;
				if (state.Dragging)
				{
					const float next = std::max(lo, std::min(hi,
						static_cast<float>(state.PressValue + dx * speed * modifier)));
					if (next != value[state.Axis])
					{
						value[state.Axis] = next;
						changed = true;
					}
					ctx.SetCursor(WuiCursor::ResizeEW);
				}
				if (axisGesture.Released)
				{
					if (!state.Dragging && axisGesture.Activated)
					{
						state.Editing = true;
						state.Buffer = VecAxisText(value[state.Axis]);
						state.Cursor = -1;
						state.SelStart = 0;
						state.SelEnd = Utf8Count(state.Buffer);
						state.DragAnchor = -1;
						state.ScrollX = 0.0f;
						state.MouseSelecting = false;
						ctx.SetFocus(id);
						ctx.SetTextInputActive(true, /*releaseOnTab=*/true);
					}
					state.Pressed = false;
					state.Dragging = false;
				}
			}
		}

		if (wasEditing && !state.Editing && ctx.Focus() == id) ctx.SetTextInputActive(false);
		if (focused && !wasEditing && !state.Editing && !state.Pressed)
		{
			const float step = keyboardStep * modifier;
			const float delta = (ctx.WasKeyPressed(KeyCodes::Up) ? step : 0.0f)
				+ (ctx.WasKeyPressed(KeyCodes::Down) ? -step : 0.0f);
			if (delta != 0.0f)
			{
				const float next = std::clamp(value[state.Axis] + delta, lo, hi);
				if (next != value[state.Axis])
				{
					value[state.Axis] = next;
					changed = true;
				}
			}
		}

		for (int axis = 0; axis < count; ++axis)
		{
			const WuiRect slot = slotRect(axis);
			const WuiRect field = fieldRect(slot);
			const WuiRect axisTextArea { field.X + 5.0f, field.Y, std::max(1.0f, field.W - 10.0f), field.H };
			const bool axisCurrent = state.Axis == axis;
			const bool axisDragging = state.Dragging && axisCurrent;
			const bool axisEditing = state.Editing && axisCurrent;
			const bool hovered = ctx.IsHovered(slot);
			RegisterAccessNode(DerivedChildId(id, ".axis.", static_cast<size_t>(axis)), axisKind, slot,
				axisLabels[axis], VecAxisText(value[axis]));
			if (hovered)
				ctx.SetCursor(axisEditing ? WuiCursor::IBeam : WuiCursor::ResizeEW);
			ctx.Commands().push_back({ WuiDrawKind::Text,
				{ slot.X, slot.Y + (slot.H - theme.FontSizeCaption) * 0.5f, 0, 0 },
				axisDragging ? theme.Accent : theme.TextMuted, 0, 1.0f, axisLabels[axis],
				theme.FontSizeCaption, false });
			ctx.Commands().push_back({ WuiDrawKind::Rect, field,
				axisEditing ? theme.ButtonHover : theme.ButtonBg, theme.Radius });
			ctx.Commands().push_back({ WuiDrawKind::RectOutline, field,
				(axisEditing || hovered || axisDragging) ? theme.Accent : theme.Border, theme.Radius, 1.0f });
			const std::string text = axisEditing ? state.Buffer : VecAxisText(value[axis]);
			PushNumericTextCommand(ctx, field, axisTextArea, text, theme,
				state.Cursor, state.SelStart, state.SelEnd, state.ScrollX,
				axisEditing && ctx.Focus() == id, false, axisDragging ? theme.Accent : theme.Text);
		}
		DrawFocusRing(ctx, rect, id, theme);
		return changed;
	}


bool Vec2Field(WuiContext& ctx, WuiId id, const WuiRect& rect, glm::vec2& value, float speed, float minValue, float maxValue, const WuiTheme& theme, int layout){
		return VecFieldCore(ctx, id, rect, &value[0], 2, 2, "vec2-field", "vec2-axis",
			kVec2AxisLabels, speed, minValue, maxValue, theme, layout);
	}


bool Vec3Field(WuiContext& ctx, WuiId id, const WuiRect& rect, glm::vec3& value, float speed, float minValue, float maxValue, const WuiTheme& theme, int layout){
		return VecFieldCore(ctx, id, rect, &value[0], 3, 3, "vec3-field", "vec3-axis",
			kVec3AxisLabels, speed, minValue, maxValue, theme, layout);
	}


bool ColorChannels(WuiContext& ctx, WuiId id, const WuiRect& rect, glm::vec3& value,
	float step, float upper, const WuiTheme& theme)
{
	// Keep the vector editing session (including uncommitted text) and the
	// component IDs stable. Linear emission can exceed 1.0.
	static const char* const channels[] = { "R", "G", "B" };
	return VecFieldCore(ctx, id, rect, &value[0], 3, 3, "vec3-field", "vec3-axis",
		channels, step, 0.f, upper, theme, 0);
}

bool Vec4Field(WuiContext& ctx, WuiId id, const WuiRect& rect, glm::vec4& value, float speed, float minValue, float maxValue, const WuiTheme& theme, int layout){
		return VecFieldCore(ctx, id, rect, &value[0], 4, 2, "vec4-field", "vec4-axis",
			kVec4AxisLabels, speed, minValue, maxValue, theme, layout);
	}


bool EmptyState(WuiContext& ctx, const WuiRect& rect, const std::string& glyph, const std::string& title, const std::string& hint, const std::string& actionLabel, WuiId actionId, const WuiTheme& theme){
		const float margin = std::min(kEmptyStateSideMargin, std::max(0.0f, rect.W * 0.5f));
		const float contentX = rect.X + margin;
		const float contentW = std::max(0.0f, rect.W - margin * 2.0f);
		const auto centered = [&](float width) { return contentX + std::max(0.0f, (contentW - width) * 0.5f); };

		const WuiId nodeId = actionId != 0
			? DerivedChildId(actionId, ".empty-state.", 0)
			: HashId(("empty-state:" + title).c_str());
		RegisterAccessNode(nodeId, "empty-state", rect, title, hint, true, false);

		std::vector<std::string> hintLines;
		if (!hint.empty() && contentW > 0.0f)
		{
			hintLines = WrapTooltipText(ctx, hint, theme.FontSizeSmall, contentW);
			const bool clipped = hintLines.size() > 2;
			if (clipped)
				hintLines.resize(2);
			for (size_t i = 0; i < hintLines.size(); ++i)
			{
				const bool last = i + 1 == hintLines.size();
				const std::string source = (clipped && last) ? (hintLines[i] + "…") : hintLines[i];
				hintLines[i] = EllipsizeToWidth(ctx, source, contentW, theme.FontSizeSmall);
			}
		}

		const std::string shownTitle = EllipsizeToWidth(ctx, title, contentW, theme.FontSizeTitle);
		const float blockGap = theme.Pad;
		const float glyphH = glyph.empty() ? 0.0f : theme.FontSizeHeading + theme.PadSmall;
		const float titleH = title.empty() ? 0.0f : theme.FontSizeTitle + theme.PadSmall;
		const float hintH = static_cast<float>(hintLines.size()) * (theme.FontSizeSmall + theme.PadSmall);
		float buttonW = 0.0f;
		float buttonH = 0.0f;
		if (!actionLabel.empty())
		{
			buttonW = std::min(contentW, ctx.MeasureTextWidth(actionLabel, theme.FontSizeBody) + kEmptyStateButtonPad);
			buttonH = theme.ControlHeight;
		}
		const int blocks = (glyphH > 0.0f ? 1 : 0) + (titleH > 0.0f ? 1 : 0)
			+ (hintH > 0.0f ? 1 : 0) + (buttonH > 0.0f ? 1 : 0);
		const float totalH = glyphH + titleH + hintH + buttonH
			+ blockGap * static_cast<float>(std::max(0, blocks - 1));
		float y = rect.Y + std::max(0.0f, (rect.H - totalH) * 0.5f);

		if (glyphH > 0.0f)
		{
			const float width = ctx.MeasureTextWidth(glyph, theme.FontSizeHeading);
			ctx.Commands().push_back({ WuiDrawKind::Text,
				{ centered(width), y + (glyphH - theme.FontSizeHeading) * 0.5f, 0, 0 },
				theme.TextMuted, 0, 1.0f, glyph, theme.FontSizeHeading, false });
			y += glyphH + blockGap;
		}
		if (titleH > 0.0f)
		{
			const float width = ctx.MeasureTextWidth(shownTitle, theme.FontSizeTitle);
			ctx.Commands().push_back({ WuiDrawKind::Text,
				{ centered(width), y + (titleH - theme.FontSizeTitle) * 0.5f, 0, 0 },
				theme.Text, 0, 1.0f, shownTitle, theme.FontSizeTitle, false });
			y += titleH + blockGap;
		}
		for (const std::string& line : hintLines)
		{
			if (!line.empty())
			{
				const float width = ctx.MeasureTextWidth(line, theme.FontSizeSmall);
				ctx.Commands().push_back({ WuiDrawKind::Text,
					{ centered(width), y + theme.PadSmall * 0.5f, 0, 0 },
					theme.TextMuted, 0, 1.0f, line, theme.FontSizeSmall, false });
			}
			y += theme.FontSizeSmall + theme.PadSmall;
		}

		bool activated = false;
		if (buttonH > 0.0f && buttonW > 0.0f)
		{
			if (hintH > 0.0f)
				y += blockGap;
			const WuiRect button { centered(buttonW), y, buttonW, buttonH };
			activated = Button(ctx, actionId, button, actionLabel, theme);
		}
		return activated;
	}


WindowControl WindowControls(WuiContext& ctx, const WuiRect& bar, const WuiTheme& theme, bool maximized){
		constexpr float buttonW = 34.0f;
		const float x0 = bar.X + bar.W - buttonW * 3.0f;
		const auto buttonRect = [&](int index)
		{
			return WuiRect { x0 + buttonW * static_cast<float>(index), bar.Y, buttonW, bar.H };
		};

		const WuiRect minimize = buttonRect(0);
		const WuiRect maximize = buttonRect(1);
		const WuiRect close = buttonRect(2);
		for (const WuiRect* rect : { &minimize, &maximize, &close })
		{
			if (ctx.IsHovered(*rect))
			{
				const WuiColor bg = rect == &close ? theme.Danger : theme.ButtonHover;
				ctx.Commands().push_back({ WuiDrawKind::Rect, *rect, bg, 0.0f });
				ctx.SetCursor(WuiCursor::Hand);
			}
		}

		ctx.Commands().push_back({ WuiDrawKind::Rect,
			{ minimize.X + 11.0f, minimize.Y + minimize.H * 0.5f, 12.0f, 1.0f }, theme.Text, 0.0f });
		ctx.Commands().push_back({ WuiDrawKind::RectOutline,
			{ maximize.X + 11.0f, maximize.Y + maximize.H * 0.5f - 6.0f, 12.0f, 12.0f }, theme.Text, 0.0f, 1.0f });
		if (maximized)
			ctx.Commands().push_back({ WuiDrawKind::RectOutline,
				{ maximize.X + 9.0f, maximize.Y + maximize.H * 0.5f - 3.0f, 12.0f, 12.0f }, theme.Text, 0.0f, 1.0f });
		const WuiColor closeText = ctx.IsHovered(close) ? theme.TextBright : theme.Text;
		ctx.Commands().push_back({ WuiDrawKind::Text,
			{ close.X + 10.0f, close.Y + close.H * 0.5f - 8.0f, 0, 0 }, closeText, 0, 1.0f, "x", 14.0f, false });

		const bool minimizeClicked = ctx.ActivateButton(HashId("wui.window.minimize"), minimize);
		const bool maximizeClicked = ctx.ActivateButton(HashId("wui.window.maximize"), maximize);
		const bool closeClicked = ctx.ActivateButton(HashId("wui.window.close"), close);
		if (minimizeClicked) return WindowControl::Minimize;
		if (maximizeClicked) return WindowControl::Maximize;
		if (closeClicked) return WindowControl::Close;
		return WindowControl::None;
	}

	void ProgressBar(WuiContext& ctx, const WuiRect& rect, float fraction, const WuiTheme& theme, float radius)
	{
		WuiProgress progress;
		progress.Fraction = fraction;
		progress.Radius = radius;
		progress.TrackColor = theme.ContentBg;
		progress.FillColor = theme.Accent;
		progress.BorderColor = theme.Border;
		progress.Arrange(rect);
		WuiPaintContext paint(ctx);
		progress.Paint(paint);
	}

	void LoadingSpinner(WuiContext& ctx, const WuiRect& rect, const WuiTheme& theme,
		float speed, float strokeWidth, bool autoAdvance, float phaseRadians)
	{
		WuiSpinner spinner;
		spinner.Speed = speed;
		spinner.StrokeWidth = strokeWidth;
		spinner.AutoAdvance = autoAdvance;
		spinner.PhaseRadians = phaseRadians;
		spinner.TrackColor = { theme.Border.R, theme.Border.G, theme.Border.B, 0.55f };
		spinner.Color = theme.Accent;
		spinner.Arrange(rect);
		WuiPaintContext paint(ctx);
		spinner.Paint(paint);
	}

}
