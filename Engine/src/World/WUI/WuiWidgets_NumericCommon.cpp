#include "WuiWidgets_Internal.h"
#include "World/WUI/WuiTree.h"
#include "World/WUI/Widgets/WuiChrome.h"
#include <cerrno>
#include <limits>

namespace World::Wui
{

using namespace WuiWidgetsDetail;

namespace WuiWidgetsDetail
{

std::string FormatFloatDisplay(float value, int decimals){
			if (!std::isfinite(value))
				return "--";
			char buffer[64] = {};
			const int places = std::max(0, std::min(9, decimals < 0 ? 3 : decimals));
			std::snprintf(buffer, sizeof(buffer), "%.*f", places, static_cast<double>(value));
			return TrimNumberText(buffer);
		}


bool ParseFloatText(const std::string& text, float* out){
			if (out == nullptr)
				return false;
			char* end = nullptr;
			const double parsed = std::strtod(text.c_str(), &end);
			if (end == text.c_str())
				return false;
			while (*end == ' ' || *end == '\t' || *end == '\r' || *end == '\n')
				++end;
			if (*end != 0 || !std::isfinite(parsed) || std::abs(parsed) > std::numeric_limits<float>::max())
				return false;
			*out = static_cast<float>(parsed);
			return true;
		}


bool ParseIntText(const std::string& text, int64_t* out){
			if (out == nullptr)
				return false;
			char* end = nullptr;
			errno = 0;
			const long long parsed = std::strtoll(text.c_str(), &end, 10);
			if (end == text.c_str() || errno == ERANGE)
				return false;
			while (*end == ' ' || *end == '\t' || *end == '\r' || *end == '\n')
				++end;
			if (*end != 0)
				return false;
			*out = static_cast<int64_t>(parsed);
			return true;
		}


void BeginNumericEdit(WuiContext& ctx, WuiNumericState& state, WuiId id, const std::string& text){
			state.Editing = true;
			state.Buffer = text;
			state.Cursor = -1;
			state.SelStart = 0;
			state.SelEnd = Utf8Count(text);
			state.DragAnchor = -1;
			state.ScrollX = 0.0f;
			state.MouseSelecting = false;
			state.ErrorFrames = 0;
			ctx.SetFocus(id);
			ctx.SetTextInputActive(true, /*releaseOnTab=*/true);
		}


void EndNumericEdit(WuiNumericState& state){
			state.Editing = false;
			state.Pressed = false;
			state.Dragging = false;
			state.Cursor = -1;
			state.SelStart = -1;
			state.SelEnd = -1;
			state.DragAnchor = -1;
			state.ScrollX = 0.0f;
			state.MouseSelecting = false;
		}


void PushNumericTextCommand(WuiContext& ctx, const WuiRect& outerRect, const WuiRect& textArea,
	const std::string& text, const WuiTheme& theme, int cursor, int selStart, int selEnd,
	float scrollX, bool editing, bool rightAlign, const WuiColor& color){
			(void)theme;
			constexpr float fontSize = 14.0f;
			const float drawX = ComputeTextBoxOriginX(ctx, text, textArea.X, textArea.W, fontSize,
				editing ? scrollX : 0.0f, rightAlign);
			WuiDrawCommand command { WuiDrawKind::Text,
				{ drawX, textArea.Y + (textArea.H - 15.0f) * 0.5f, 0, 0 }, color, 0, 1.0f, text, fontSize, false };
			if (editing)
			{
				if (selStart >= 0 && selEnd > selStart)
				{
					command.TextSelStart = static_cast<int>(Utf8Offset(text, selStart));
					command.TextSelEnd = static_cast<int>(Utf8Offset(text, selEnd));
				}
				else
					command.TextCursorByte = static_cast<int>(Utf8Offset(text, cursor));
			}
			const float clipLeft = std::max(outerRect.X, textArea.X - 1.0f);
			const float clipRight = std::min(outerRect.X + outerRect.W, textArea.X + textArea.W + 2.0f);
			const WuiRect clipRect { clipLeft, outerRect.Y, std::max(0.0f, clipRight - clipLeft), outerRect.H };
			Wui::ClipScope textClip(ctx, clipRect);
			ctx.Commands().push_back(std::move(command));
		}

}

bool DragFloat(WuiContext& ctx, WuiId id, const WuiRect& rect, float& value, float speed, float min, float max, const WuiTheme& theme){
		const float modifier = ctx.Input().Shift ? 0.1f : (ctx.Input().Ctrl ? 10.0f : 1.0f);
		const bool focused = ctx.Focus() == id;
		WuiNumericSession<WuiNumericState> session(ctx, id, "drag-float");
		auto& state = session.State;
		const bool wasEditing = state.Editing;
		const auto gesture = ctx.RouteTarget(id, rect, "drag-float", WuiTargetIntent::Drag);
		if (gesture.Pressed) ctx.SetFocus(id);
		if (gesture.Cancelled || (!gesture.Held && !gesture.Released)) state.Pressed = state.Dragging = false;
		ctx.RegisterFocusable(id, rect);
		bool changed = false;
		const bool hovered = ctx.IsHovered(rect);
		const float lo = min < max ? min : -1e30f;
		const float hi = min < max ? max : 1e30f;
		if (state.ErrorFrames > 0)
			--state.ErrorFrames;

		const WuiRect textArea { rect.X + 5.0f, rect.Y, std::max(1.0f, rect.W - 10.0f), rect.H };
		if (state.Editing && ctx.Focus() == id)
		{
			ctx.SetTextInputActive(true, /*releaseOnTab=*/true);
			constexpr float kNumFontSize = 14.0f;
			const float fullWidthBefore = ctx.MeasureTextWidth(state.Buffer, kNumFontSize);
			const float prevScrollX = std::clamp(state.ScrollX, 0.0f, std::max(0.0f, fullWidthBefore - textArea.W));
			const float prevOriginX = ComputeTextBoxOriginX(ctx, state.Buffer, textArea.X, textArea.W,
				kNumFontSize, prevScrollX, false);
			if (!session.Resuming)
			{
				WuiTargetPointerScope pointer(ctx, gesture);
				HandleTextBoxMouse(ctx, rect, prevOriginX, kNumFontSize, true, state.Buffer,
					state.Cursor, state.SelStart, state.SelEnd, state.DragAnchor, state.MouseSelecting, true);
			}
			bool submitted = false, cancelled = false;
			if (EditUpdate(ctx, state.Buffer, state.Cursor, state.SelStart, state.SelEnd, submitted, cancelled))
			{
				if (submitted)
				{
					float parsed = 0.0f;
					if (ParseFloatText(state.Buffer, &parsed))
					{
						const float next = std::max(lo, std::min(hi, parsed));
						changed = changed || next != value;
						value = next;
						EndNumericEdit(state);
					}
					else
					{
						state.ErrorFrames = 90;
					}
				}
				else
					EndNumericEdit(state);
			}
			else if (ctx.Input().MouseClicked[0] && !hovered)
			{
				float parsed = 0.0f;
				if (ParseFloatText(state.Buffer, &parsed))
				{
					const float next = std::max(lo, std::min(hi, parsed));
					changed = changed || next != value;
					value = next;
					EndNumericEdit(state);
				}
				else
					state.ErrorFrames = 90;
				ctx.SetFocus(0);
			}
			if (state.Editing)
				state.ScrollX = UpdateTextBoxScrollX(ctx, state.Buffer, textArea.W, kNumFontSize,
					prevScrollX, state.Cursor, true, false);
			if (hovered)
				ctx.SetCursor(WuiCursor::IBeam);
		}
		else if (!state.Editing)
		{
			if (gesture.Pressed && !gesture.Cancelled)
			{
				state.Pressed = true;
				state.PressX = gesture.PressPosition.x;
				state.PressValue = value;
			}
			if (state.Pressed)
			{
				if (gesture.Held) ctx.SetTextInputActive(true);
				const float dx = (gesture.Released ? gesture.ReleasePosition.x : ctx.Input().MousePos.x) - state.PressX;
				if (std::fabs(dx) > 1.5f)
				{
					state.Dragging = true;
					ctx.SetFocus(id);
				}
				if (state.Dragging)
				{
					value = std::max(lo, std::min(hi, static_cast<float>(state.PressValue + dx * speed * modifier)));
					changed = true;
					ctx.SetCursor(WuiCursor::ResizeEW);
				}
				if (gesture.Released)
				{
					if (!state.Dragging && gesture.Activated)
						BeginNumericEdit(ctx, state, id, FormatFloatDisplay(value, 3));
					state.Pressed = false;
					state.Dragging = false;
				}
			}
			else if (hovered)
				ctx.SetCursor(WuiCursor::ResizeEW);
		}

		// A caret movement batched with Enter/Escape belongs to the editor.
		if (focused && !wasEditing && !state.Editing && !state.Pressed)
		{
			const float step = (std::fabs(speed) > 0.0f ? std::fabs(speed) : 1.0f) * modifier;
			if (ctx.WasKeyPressed(KeyCodes::Left) || ctx.WasKeyPressed(KeyCodes::Down))
			{
				value = std::max(lo, value - step);
				changed = true;
			}
			if (ctx.WasKeyPressed(KeyCodes::Right) || ctx.WasKeyPressed(KeyCodes::Up))
			{
				value = std::min(hi, value + step);
				changed = true;
			}
		}

		if (wasEditing && !state.Editing && ctx.Focus() == id) ctx.SetTextInputActive(false);
		RegisterAccessNode(id, state.Editing ? "text-field" : "drag-float", rect, std::string(),
			state.Editing ? state.Buffer : FloatToText(value), true, true, ctx.Focus() == id);
		const bool error = state.ErrorFrames > 0;
		ctx.Commands().push_back({ WuiDrawKind::Rect, rect, state.Editing ? theme.ButtonHover : theme.ButtonBg, 3.0f });
		ctx.Commands().push_back({ WuiDrawKind::RectOutline, rect,
			error ? theme.Danger : ((state.Editing || hovered || state.Dragging) ? theme.Accent : theme.Border),
			3.0f, 1.0f });
		std::string text;
		if (state.Editing) text = state.Buffer;
		else text = FormatFloatDisplay(value, 3);
		PushNumericTextCommand(ctx, rect, textArea, text, theme, state.Cursor, state.SelStart, state.SelEnd,
			state.ScrollX, state.Editing && ctx.Focus() == id, false, error ? theme.Danger : theme.Text);
		DrawFocusRing(ctx, rect, id, theme);
		return changed;
	}


bool DragInt(WuiContext& ctx, WuiId id, const WuiRect& rect, int64_t& value, int64_t min, int64_t max, const WuiTheme& theme){
		const float modifier = ctx.Input().Shift ? 0.1f : (ctx.Input().Ctrl ? 10.0f : 1.0f);
		const int64_t keyStep = std::max<int64_t>(1, static_cast<int64_t>(std::llround(modifier)));
		const bool focused = ctx.Focus() == id;
		WuiNumericSession<WuiNumericState> session(ctx, id, "drag-int");
		auto& state = session.State;
		const bool wasEditing = state.Editing;
		const auto gesture = ctx.RouteTarget(id, rect, "drag-int", WuiTargetIntent::Drag);
		if (gesture.Pressed) ctx.SetFocus(id);
		if (gesture.Cancelled || (!gesture.Held && !gesture.Released)) state.Pressed = state.Dragging = false;
		ctx.RegisterFocusable(id, rect);
		bool changed = false;
		const bool hovered = ctx.IsHovered(rect);
		const int64_t lo = min < max ? min : INT64_MIN;
		const int64_t hi = min < max ? max : INT64_MAX;
		if (state.ErrorFrames > 0)
			--state.ErrorFrames;

		const WuiRect textArea { rect.X + 5.0f, rect.Y, std::max(1.0f, rect.W - 10.0f), rect.H };
		if (state.Editing && ctx.Focus() == id)
		{
			ctx.SetTextInputActive(true, /*releaseOnTab=*/true);
			constexpr float kNumFontSize = 14.0f;
			const float fullWidthBefore = ctx.MeasureTextWidth(state.Buffer, kNumFontSize);
			const float prevScrollX = std::clamp(state.ScrollX, 0.0f, std::max(0.0f, fullWidthBefore - textArea.W));
			const float prevOriginX = ComputeTextBoxOriginX(ctx, state.Buffer, textArea.X, textArea.W,
				kNumFontSize, prevScrollX, false);
			if (!session.Resuming)
			{
				WuiTargetPointerScope pointer(ctx, gesture);
				HandleTextBoxMouse(ctx, rect, prevOriginX, kNumFontSize, true, state.Buffer,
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
			else if (ctx.Input().MouseClicked[0] && !hovered)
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
				state.ScrollX = UpdateTextBoxScrollX(ctx, state.Buffer, textArea.W, kNumFontSize,
					prevScrollX, state.Cursor, true, false);
			if (hovered)
				ctx.SetCursor(WuiCursor::IBeam);
		}
		else if (!state.Editing)
		{
			if (gesture.Pressed && !gesture.Cancelled)
			{
				state.Pressed = true;
				state.PressX = gesture.PressPosition.x;
				state.PressValue = static_cast<double>(value);
			}
			if (state.Pressed)
			{
				if (gesture.Held) ctx.SetTextInputActive(true);
				const float dx = (gesture.Released ? gesture.ReleasePosition.x : ctx.Input().MousePos.x) - state.PressX;
				if (std::fabs(dx) > 1.5f)
				{
					state.Dragging = true;
					ctx.SetFocus(id);
				}
				if (state.Dragging)
				{
					value = std::max(lo, std::min(hi,
						static_cast<int64_t>(state.PressValue + static_cast<double>(dx) * static_cast<double>(modifier))));
					changed = true;
					ctx.SetCursor(WuiCursor::ResizeEW);
				}
				if (gesture.Released)
				{
					if (!state.Dragging && gesture.Activated)
						BeginNumericEdit(ctx, state, id, std::to_string(value));
					state.Pressed = false;
					state.Dragging = false;
				}
			}
			else if (hovered)
				ctx.SetCursor(WuiCursor::ResizeEW);
		}

		if (focused && !wasEditing && !state.Editing && !state.Pressed)
		{
			if (ctx.WasKeyPressed(KeyCodes::Left) || ctx.WasKeyPressed(KeyCodes::Down))
			{
				value = std::max(lo, value - keyStep);
				changed = true;
			}
			if (ctx.WasKeyPressed(KeyCodes::Right) || ctx.WasKeyPressed(KeyCodes::Up))
			{
				value = std::min(hi, value + keyStep);
				changed = true;
			}
		}

		if (wasEditing && !state.Editing && ctx.Focus() == id) ctx.SetTextInputActive(false);
		RegisterAccessNode(id, state.Editing ? "text-field" : "drag-int", rect, std::string(),
			state.Editing ? state.Buffer : std::to_string(value), true, true, ctx.Focus() == id);
		const bool error = state.ErrorFrames > 0;
		ctx.Commands().push_back({ WuiDrawKind::Rect, rect, state.Editing ? theme.ButtonHover : theme.ButtonBg, 3.0f });
		ctx.Commands().push_back({ WuiDrawKind::RectOutline, rect,
			error ? theme.Danger : ((state.Editing || hovered || state.Dragging) ? theme.Accent : theme.Border),
			3.0f, 1.0f });
		std::string text;
		if (state.Editing) text = state.Buffer;
		else text = std::to_string(value);
		PushNumericTextCommand(ctx, rect, textArea, text, theme, state.Cursor, state.SelStart, state.SelEnd,
			state.ScrollX, state.Editing && ctx.Focus() == id, false, error ? theme.Danger : theme.Text);
		DrawFocusRing(ctx, rect, id, theme);
		return changed;
	}


bool DragBarFloat(WuiContext& ctx, WuiId id, const WuiRect& rect, float& value, float min, float max, const WuiTheme& theme, const WuiNumberStyle& style){
		if (rect.W <= 2.0f || rect.H <= 2.0f)
			return false;
		const bool focused = ctx.Focus() == id;
		const float lo = min < max ? min : -1e30f;
		const float hi = min < max ? max : 1e30f;
		const float range = std::max(1e-6f, hi - lo);
		const float gap = 6.0f;
		const float valueW = std::max(40.0f, std::min(style.ValueWidth, rect.W * 0.45f));
		const WuiRect bar { rect.X, rect.Y, std::max(1.0f, rect.W - valueW - gap), rect.H };
		const WuiRect valueRect { bar.X + bar.W + gap, rect.Y, valueW, rect.H };
		const std::string unit = style.Unit != nullptr ? style.Unit : std::string();
		WuiNumericSession<WuiNumericState> session(ctx, id, "slider");
		auto& state = session.State;
		const bool wasEditing = state.Editing;
		if (state.ErrorFrames > 0)
			--state.ErrorFrames;
		bool changed = false;
		ctx.RegisterFocusable(id, rect);
		const float fontSize = 14.0f;
		const float unitW = unit.empty() ? 0.0f : ctx.MeasureTextWidth(unit, fontSize) + 4.0f;
		const WuiRect textRect { valueRect.X + 4.0f, valueRect.Y,
			std::max(1.0f, valueRect.W - 8.0f - unitW), valueRect.H };

		const bool hovered = ctx.IsHovered(rect);
		const bool hoverBarRaw = ctx.IsHovered(bar);
		const bool hoverValueRaw = ctx.IsHovered(valueRect);
		const auto gesture = ctx.RouteTarget(id, rect, "slider", WuiTargetIntent::Drag);
		if (gesture.Pressed) ctx.SetFocus(id);
		if (gesture.Cancelled || (!gesture.Held && !gesture.Released)) state.Pressed = false;
		if (state.Editing && gesture.Pressed && bar.Contains(gesture.PressPosition))
		{
			float parsed = 0.0f;
			if (ParseFloatText(state.Buffer, &parsed))
			{
				const float next = std::max(lo, std::min(hi, parsed));
				changed = changed || next != value;
				value = next;
			}
			else
				state.ErrorFrames = 90;
			EndNumericEdit(state);
		}
		const bool hoverBar = !state.Editing && hoverBarRaw;
		const bool hoverValue = !state.Editing && hoverValueRaw;
		if (state.Editing && ctx.Focus() == id)
		{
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
				HandleTextBoxMouse(ctx, valueRect, prevOriginX, fontSize, true, state.Buffer,
					state.Cursor, state.SelStart, state.SelEnd, state.DragAnchor, state.MouseSelecting, true);
			}
			bool submitted = false, cancelled = false;
			if (EditUpdate(ctx, state.Buffer, state.Cursor, state.SelStart, state.SelEnd, submitted, cancelled))
			{
				if (submitted)
				{
					float parsed = 0.0f;
					if (ParseFloatText(state.Buffer, &parsed))
					{
						const float next = std::max(lo, std::min(hi, parsed));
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
			else if (ctx.Input().MouseClicked[0] && !hovered)
			{
				float parsed = 0.0f;
				if (ParseFloatText(state.Buffer, &parsed))
				{
					const float next = std::max(lo, std::min(hi, parsed));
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
			if (ctx.IsHovered(valueRect))
				ctx.SetCursor(WuiCursor::IBeam);
		}
		else if (!state.Editing)
		{
			if (gesture.Pressed && !gesture.Cancelled && (bar.Contains(gesture.PressPosition) || valueRect.Contains(gesture.PressPosition)))
			{
				state.Pressed = true;
				state.PressOnValue = valueRect.Contains(gesture.PressPosition);
				state.PressX = gesture.PressPosition.x;
				state.PressValue = value;
			}
			if (state.Pressed)
			{
				if (gesture.Held) ctx.SetTextInputActive(true);
				if (state.PressOnValue)
				{
					if (gesture.Released)
					{
						if (gesture.Activated && valueRect.Contains(gesture.ReleasePosition))
							BeginNumericEdit(ctx, state, id, FormatFloatDisplay(value, style.Decimals));
						state.Pressed = false;
					}
				}
				else
				{
					ctx.SetFocus(id);
					const float fraction = std::max(0.0f, std::min(1.0f,
						(ctx.Input().MousePos.x - bar.X) / std::max(1.0f, bar.W)));
					const float next = lo + fraction * range;
					changed = changed || next != value;
					value = next;
					ctx.SetCursor(WuiCursor::ResizeEW);
					if (gesture.Released)
						state.Pressed = false;
				}
			}
			else if (hoverBar)
				ctx.SetCursor(WuiCursor::ResizeEW);
			else if (hoverValue)
				ctx.SetCursor(WuiCursor::IBeam);
		}

		if (focused && !wasEditing && !state.Editing && !state.Pressed)
		{
			const float step = range * 0.01f;
			if (ctx.WasKeyPressed(KeyCodes::Left) || ctx.WasKeyPressed(KeyCodes::Down))
			{
				value = std::max(lo, value - step);
				changed = true;
			}
			if (ctx.WasKeyPressed(KeyCodes::Right) || ctx.WasKeyPressed(KeyCodes::Up))
			{
				value = std::min(hi, value + step);
				changed = true;
			}
		}

		if (wasEditing && !state.Editing && !state.Pressed && ctx.Focus() == id) ctx.SetTextInputActive(false);
		RegisterAccessNode(id, state.Editing ? "text-field" : "slider", rect, std::string(),
			(state.Editing ? state.Buffer : FormatFloatDisplay(value, style.Decimals)) + unit,
			true, true, ctx.Focus() == id);
		const bool error = state.ErrorFrames > 0;
		const float trackH = 6.0f;
		const float trackY = bar.Y + bar.H * 0.5f - trackH * 0.5f;
		ctx.Commands().push_back({ WuiDrawKind::Rect, { bar.X, trackY, bar.W, trackH }, theme.ButtonBg, 3.0f });
		const float fraction = std::max(0.0f, std::min(1.0f, (value - lo) / range));
		if (fraction > 0.0f)
			ctx.Commands().push_back({ WuiDrawKind::Rect, { bar.X, trackY, bar.W * fraction, trackH }, theme.Accent, 3.0f });
		const float thumbW = 6.0f;
		ctx.Commands().push_back({ WuiDrawKind::Rect,
			{ bar.X + bar.W * fraction - thumbW * 0.5f, bar.Y + 2.0f, thumbW, std::max(2.0f, bar.H - 4.0f) },
			(hoverBar || state.Pressed || focused) ? theme.Text : theme.TextMuted, 3.0f });
		ctx.Commands().push_back({ WuiDrawKind::Rect, valueRect, theme.ButtonBg, 3.0f });
		ctx.Commands().push_back({ WuiDrawKind::RectOutline, valueRect,
			error ? theme.Danger : ((state.Editing || focused) ? theme.Accent : theme.Border),
			3.0f, state.Editing ? 1.5f : 1.0f });
		PushNumericTextCommand(ctx, valueRect, textRect, state.Editing ? state.Buffer : FormatFloatDisplay(value, style.Decimals),
			theme, state.Cursor, state.SelStart, state.SelEnd, state.ScrollX, state.Editing && ctx.Focus() == id, true,
			error ? theme.Danger : theme.Text);
		if (!unit.empty())
		{
			ctx.Commands().push_back({ WuiDrawKind::Text,
				{ valueRect.X + valueRect.W - 4.0f - ctx.MeasureTextWidth(unit, fontSize),
					valueRect.Y + (valueRect.H - fontSize) * 0.5f, 0, 0 },
				theme.TextMuted, 0, 1.0f, unit, fontSize, false });
		}
		DrawFocusRing(ctx, rect, id, theme);
		return changed;
	}

}
