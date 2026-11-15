#include "World/Asset/AssetThumbnailCache.h"
#include "World/Utils/Paths.h"
#include <fstream>
#include "WuiWidgets_Internal.h"
#include "World/WUI/Widgets/WuiChrome.h"

namespace World::Wui
{

using namespace WuiWidgetsDetail;

namespace WuiWidgetsDetail
{

void RegisterRowNode(WuiId id, const char* kind, const WuiRect& rect, const std::string& label, const std::string& value, bool enabled, bool interactive, bool focused, const std::string& tooltip){
			if (id == 0)
				return;
			WuiAccessNode node;
			node.Id = id;
			node.Window = WuiAccessibility::Get().CurrentWindow();
			node.Panel = WuiAccessibility::Get().CurrentPanel();
			node.Kind = kind;
			node.Label = label;
			node.Value = value;
			node.Tooltip = tooltip;
			node.Rect = rect;
			node.Enabled = enabled;
			node.Interactive = interactive;
			node.Focused = focused;
			WuiAccessibility::Get().Register(node);
		}


float RowLabelWidth(const WuiRect& row, float requested){
			const float available = std::max(0.0f, row.W - kPropertyFieldGutter - kPropertyActionWidth);
			if (requested > 0.0f)
				return std::min(requested, available);
			return std::min(kPropertyLabelMaxWidth, std::max(0.0f, std::min(row.W * 0.45f, available)));
		}


WuiRect InsideActionRect(const WuiRect& row, int index){
			const float step = kPropertyActionWidth + kPropertyActionGap;
			const float x = row.X + row.W - kPropertyActionGap - (static_cast<float>(index) + 1.0f) * step;
			return WuiRect { x, row.Y + (row.H - kPropertyActionWidth) * 0.5f, kPropertyActionWidth,
				kPropertyActionWidth };
		}


WuiRect OutsideActionRect(const WuiRect& row, int index){
			const float step = kPropertyActionWidth + kPropertyActionGap;
			return WuiRect { row.X + row.W + kPropertyActionGap + static_cast<float>(index) * step,
				row.Y + (row.H - kPropertyActionWidth) * 0.5f, kPropertyActionWidth, kPropertyActionWidth };
		}


const char* RowExpandMarker(bool open){
			return open ? "\u25BC " : "\u25B6 ";
		}


void DrawRowIndentGuide(WuiContext& ctx, const WuiRect& row, float labelIndent, const WuiTheme& theme){
			if (labelIndent <= 0.0f)
				return;
			const float x = row.X + kPropertyLabelTextX + labelIndent - kPropertyIndentStep;
			ctx.Commands().push_back({ WuiDrawKind::Rect,
				{ x, row.Y + 2.0f, 1.0f, std::max(0.0f, row.H - 4.0f) }, theme.Border, 0.0f });
		}


void DrawRowLabel(WuiContext& ctx, const WuiRect& row, const std::string& label, const std::string& term, bool open, bool expandable, const WuiColor& color, float labelWidth, const WuiTheme& theme, float labelIndent ){
			if (label.empty())
				return;
			const float size = kPropertyLabelSize;
			const float indent = std::max(0.0f, labelIndent);
			const float y = row.Y + (row.H - size) * 0.5f - 2.0f;
			float x = row.X + kPropertyLabelTextX + indent;
			float budget = std::max(16.0f, labelWidth - kPropertyLabelTextX - indent - kPropertyFieldGutter);
			if (expandable)
			{
				Wui::Label(ctx, { x, y }, RowExpandMarker(open), color, size);
				x += kPropertyExpandMarkerAdvance;
				budget = std::max(16.0f, budget - kPropertyExpandMarkerAdvance);
			}
			Wui::LabelWithTerm(ctx,
				{ x, y }, label, term, color, size, theme, budget);
		}


void DrawModifiedDot(WuiContext& ctx, const WuiRect& row, const WuiTheme& theme){
			const float size = kPropertyDotSize;
			ctx.Commands().push_back({ WuiDrawKind::Rect,
				{ row.X + kPropertyActionGap, row.Y + (row.H - size) * 0.5f, size, size }, theme.Accent,
				size * 0.5f });
		}


void RowHoverBackdrop(WuiContext& ctx, const WuiRect& row, bool hovered, bool enabled, const WuiTheme& theme){
			if (!hovered || !enabled)
				return;
			ctx.Commands().push_back({ WuiDrawKind::Rect, row, theme.HoverBg, 3.0f });
		}


bool RowActionButton(WuiContext& ctx, WuiId id, const WuiRect& rect, const std::string& glyph, const std::string& a11yLabel, const std::string& tooltip, bool enabled, const WuiTheme& theme, bool danger){
			const bool hoveredAny = ctx.IsHovered(rect);
			const bool hovered = enabled && hoveredAny;
			const bool focused = enabled && ctx.Focus() == id;
			const bool pressed = hovered && ctx.Input().MouseDown[0];
			WuiColor fill = enabled ? (pressed ? theme.ActiveBg : (hovered ? theme.ButtonHover : theme.ButtonBg))
				: theme.PanelBg;
			if (pressed && danger)
			{
				fill = theme.Danger;
				fill.A = 0.30f;
			}
			else if (hovered && danger)
			{
				fill = theme.Danger;
				fill.A = 0.22f;
			}
			ctx.Commands().push_back({ WuiDrawKind::Rect, rect, fill, 3.0f });
			ctx.Commands().push_back({ WuiDrawKind::RectOutline, rect,
				enabled ? (hovered ? (danger ? theme.Danger : theme.Accent) : theme.Border) : theme.Border,
				3.0f, 1.0f });
			const float size = kPropertyActionGlyphSize;
			const float textWidth = ctx.MeasureTextWidth(glyph, size);
			ctx.Commands().push_back({ WuiDrawKind::Text,
				{ rect.X + (rect.W - textWidth) * 0.5f, rect.Y + (rect.H - size) * 0.5f - 1.0f, 0, 0 },
				enabled ? (danger && hovered ? theme.Danger : theme.Text) : theme.TextDisabled, 0, 1.0f, glyph, size,
				false });
			RegisterRowNode(id, "button", rect, a11yLabel.empty() ? glyph : a11yLabel, tooltip, enabled, enabled,
				focused, tooltip);
			if (enabled)
				ctx.RegisterFocusable(id, rect);
			DrawFocusRing(ctx, rect, id, theme);
			if (hoveredAny)
			{
				if (enabled)
					ctx.SetCursor(WuiCursor::Hand);
				if (!tooltip.empty())
					Tooltip(ctx, rect, tooltip);
			}
			const bool keyActivated = focused
				&& (ctx.WasKeyPressed(KeyCodes::Enter) || ctx.WasKeyPressed(KeyCodes::Space));
			return enabled && (ctx.IsClicked(rect) || keyActivated);
		}

}

float PropertyRowLabelWidth(const WuiRect& row){
		return RowLabelWidth(row, 0.0f);
	}


float PropertyRowHeight(){
		return kPropertyRowHeight;
	}


PropertyRowLayout MeasurePropertyRow(const WuiRect& row, float labelWidth, bool showReset,
		float trailingReserve){
		PropertyRowLayout layout;
		layout.LabelWidth = RowLabelWidth(row, labelWidth);
		const float resetReserve = showReset ? kPropertyActionWidth + kPropertyActionGap : 0.0f;
		const float extraReserve = std::max(0.0f, trailingReserve);
		layout.Field = { row.X + layout.LabelWidth, row.Y + (row.H - kPropertyFieldHeight) * 0.5f,
			std::max(24.0f, row.W - layout.LabelWidth - kPropertyFieldGutter - resetReserve - extraReserve),
			kPropertyFieldHeight };
		if (showReset)
			layout.Reset = InsideActionRect(row, 0);
		return layout;
	}


float CollectionActionColumnWidth(){
		return kPropertyActionWidth + kPropertyActionGap;
	}


PropertyRowResult PropertyRow(WuiContext& ctx, WuiId id, const WuiRect& row, const PropertyRowDesc& desc, const WuiTheme& theme){
		PropertyRowResult result;
		const PropertyRowLayout layout = MeasurePropertyRow(row, desc.LabelWidth, desc.ShowReset,
			desc.TrailingReserve);
		const float labelWidth = layout.LabelWidth;
		result.FieldRect = layout.Field;
		result.ResetRect = layout.Reset;
		if (desc.FieldHeight > 0.0f)
		{
			result.FieldRect.H = desc.FieldHeight;
			result.FieldRect.Y = row.Y + (row.H - desc.FieldHeight) * 0.5f;
		}
		const bool hovered = ctx.IsHovered(row);
		RowHoverBackdrop(ctx, row, hovered, desc.Enabled, theme);
		if (desc.Modified)
			DrawModifiedDot(ctx, row, theme);
		DrawRowIndentGuide(ctx, row, desc.LabelIndent, theme);
		if (desc.InlineValue)
		{
			const std::string text = desc.Label.empty() ? desc.InlineValueText
				: (desc.InlineValueText.empty() ? desc.Label : desc.Label + ": " + desc.InlineValueText);
			Wui::LabelWithTerm(ctx,
				{ row.X + kPropertyLabelTextX, row.Y + (row.H - kPropertyLabelSize) * 0.5f - 2.0f }, text,
				desc.Term, desc.Enabled ? theme.TextMuted : theme.TextDisabled, kPropertyLabelSize, theme,
				std::max(16.0f, row.W - kPropertyLabelTextX - kPropertyFieldGutter));
		}
		else
		{
			DrawRowLabel(ctx, row, desc.Label, desc.Term, false, false,
				desc.Enabled ? theme.Text : theme.TextDisabled, labelWidth, theme, desc.LabelIndent);
		}
		if (!desc.FieldPlaceholder.empty() && !desc.InlineValue)
		{
			Wui::Label(ctx,
				{ result.FieldRect.X + kPropertyPlaceholderPadX,
					result.FieldRect.Y + (result.FieldRect.H - kPropertyLabelSize) * 0.5f - 1.0f },
				desc.FieldPlaceholder, desc.Enabled ? theme.TextMuted : theme.TextDisabled, kPropertyLabelSize);
		}
		RegisterRowNode(id, desc.A11yKind, row, desc.A11yLabel.empty() ? desc.Label : desc.A11yLabel,
			desc.A11yValue, desc.A11yEnabled, desc.A11yEnabled, false, desc.Tooltip);
		if (hovered && !desc.Tooltip.empty())
			Tooltip(ctx, row, desc.Tooltip);
		if (desc.ShowReset && desc.ResetModified)
		{
			result.ResetClicked = ResetDefaultButton(ctx, desc.ResetId, result.ResetRect, desc.ResetEnabled, theme,
				desc.ResetLabel, desc.ResetTooltip);
		}
		return result;
	}


PropertyGroupHeaderResult PropertyGroupHeader(WuiContext& ctx, WuiId id, const WuiRect& row, const PropertyGroupHeaderDesc& desc, const WuiTheme& theme){
		PropertyGroupHeaderResult result;
		int actionIndex = 0;
		float actionReserve = 0.0f;
		if (desc.ShowRemove)
		{
			result.RemoveRect = InsideActionRect(row, actionIndex++);
			actionReserve += kPropertyActionWidth + kPropertyActionGap;
		}
		if (desc.ShowReset)
		{
			result.ResetRect = InsideActionRect(row, actionIndex++);
			actionReserve += kPropertyActionWidth + kPropertyActionGap;
		}
		const float trailingWidth = desc.Trailing.empty() ? 0.0f
			: ctx.MeasureTextWidth(desc.Trailing, theme.FontSizeSmall);
		const float labelWidth = desc.LabelWidth > 0.0f
			? RowLabelWidth(row, desc.LabelWidth)
			: std::max(0.0f, row.W - actionReserve - kPropertyFieldGutter
				- (desc.Trailing.empty() ? 0.0f : trailingWidth + kPropertyActionGap));
		const bool focused = id != 0 && ctx.Focus() == id;
		const bool hovered = ctx.IsHovered(row);
		const WuiColor fill = hovered && desc.Enabled ? theme.HoverBg : (desc.Open ? theme.ActiveBg : theme.PanelHeader);
		ctx.Commands().push_back({ WuiDrawKind::Rect, row, fill, 2.0f });
		if (desc.Modified)
			DrawModifiedDot(ctx, row, theme);
		DrawRowIndentGuide(ctx, row, desc.LabelIndent, theme);
		DrawRowLabel(ctx, row, desc.Label, desc.Term, desc.Open, true,
			desc.Enabled ? theme.Text : theme.TextDisabled, labelWidth, theme, desc.LabelIndent);
		if (!desc.Trailing.empty())
		{
			const float size = theme.FontSizeSmall;
			const float width = ctx.MeasureTextWidth(desc.Trailing, size);
			ctx.Commands().push_back({ WuiDrawKind::Text,
				{ row.X + row.W - actionReserve - kPropertyActionGap - width, row.Y + (row.H - size) * 0.5f, 0, 0 },
				theme.TextMuted, 0, 1.0f, desc.Trailing, size, false });
		}
		const float toggleWidth = desc.ToggleWidth >= 0.0f ? desc.ToggleWidth
			: std::max(0.0f, row.W - actionReserve);
		const bool keyActivated = focused
			&& (ctx.WasKeyPressed(KeyCodes::Enter) || ctx.WasKeyPressed(KeyCodes::Space));
		result.Toggled = desc.Enabled && (ctx.IsClicked({ row.X, row.Y, toggleWidth, row.H }) || keyActivated);
		RegisterRowNode(id, "button", row, desc.A11yLabel.empty() ? desc.Label : desc.A11yLabel,
			desc.A11yValue.empty() ? (desc.Open ? "open" : "closed") : desc.A11yValue, desc.Enabled, true, focused,
			desc.Tooltip);
		ctx.RegisterFocusable(id, row);
		DrawFocusRing(ctx, row, id, theme);
		if (hovered)
		{
			if (desc.Enabled && ctx.Input().MousePos.x <= row.X + toggleWidth)
				ctx.SetCursor(WuiCursor::Hand);
			if (!desc.Tooltip.empty())
				Tooltip(ctx, row, desc.Tooltip);
		}
		if (desc.ShowReset && desc.ResetModified)
			result.ResetClicked = ResetDefaultButton(ctx, desc.ResetId, result.ResetRect, desc.ResetEnabled, theme,
				desc.ResetLabel, desc.ResetTooltip);
		if (desc.ShowRemove)
			result.RemoveClicked = RowActionButton(ctx, desc.RemoveId, result.RemoveRect, "x", desc.RemoveLabel,
				desc.RemoveTooltip, desc.RemoveEnabled, theme, true);
		return result;
	}


CollectionRowResult CollectionRow(WuiContext& ctx, WuiId id, const WuiRect& row, const CollectionRowDesc& desc, const WuiTheme& theme){
		CollectionRowResult result;
		const float indent = std::max(0.0f, desc.Indent);
		const WuiRect content { row.X + indent, row.Y, std::max(0.0f, row.W - indent), row.H };
		int insideIndex = 0;
		int outsideIndex = 0;
		float actionReserve = 0.0f;
		if (desc.ShowReset)
		{
			result.ResetRect = InsideActionRect(content, insideIndex++);
			actionReserve += kPropertyActionWidth + kPropertyActionGap;
		}
		if (desc.ShowRemove)
		{
			result.RemoveRect = desc.ActionsOutside ? OutsideActionRect(content, outsideIndex++)
				: InsideActionRect(content, insideIndex++);
			if (!desc.ActionsOutside)
				actionReserve += kPropertyActionWidth + kPropertyActionGap;
		}
		if (desc.ShowAdd)
		{
			result.AddRect = desc.ActionsOutside ? OutsideActionRect(content, outsideIndex++)
				: InsideActionRect(content, insideIndex++);
			if (!desc.ActionsOutside)
				actionReserve += kPropertyActionWidth + kPropertyActionGap;
		}
		const float labelWidth = RowLabelWidth(content, desc.LabelWidth);
		result.FieldRect = { content.X + labelWidth, content.Y + (content.H - kPropertyFieldHeight) * 0.5f,
			std::max(24.0f, content.W - labelWidth - kPropertyFieldGutter - actionReserve), kPropertyFieldHeight };
		if (desc.FieldHeight > 0.0f)
		{
			result.FieldRect.H = desc.FieldHeight;
			result.FieldRect.Y = content.Y + (content.H - desc.FieldHeight) * 0.5f;
		}
		const bool hovered = ctx.IsHovered(content);
		RowHoverBackdrop(ctx, content, hovered, desc.Enabled, theme);
		if (desc.Modified)
			DrawModifiedDot(ctx, content, theme);
		DrawRowIndentGuide(ctx, content, desc.LabelIndent, theme);
		DrawRowLabel(ctx, content, desc.Label, desc.Term, false, false,
			desc.Enabled ? theme.Text : theme.TextDisabled, labelWidth, theme, desc.LabelIndent);
		if (!desc.FieldPlaceholder.empty())
		{
			Wui::Label(ctx,
				{ result.FieldRect.X + kPropertyPlaceholderPadX,
					result.FieldRect.Y + (result.FieldRect.H - kPropertyLabelSize) * 0.5f - 1.0f },
				desc.FieldPlaceholder, desc.Enabled ? theme.TextMuted : theme.TextDisabled, kPropertyLabelSize);
		}
		RegisterRowNode(id, desc.A11yKind, content, desc.A11yLabel.empty() ? desc.Label : desc.A11yLabel,
			desc.A11yValue, desc.A11yEnabled, desc.A11yEnabled, false, desc.Tooltip);
		if (hovered && !desc.Tooltip.empty())
			Tooltip(ctx, content, desc.Tooltip);
		if (desc.ShowReset && desc.ResetModified)
			result.ResetClicked = ResetDefaultButton(ctx, desc.ResetId, result.ResetRect, desc.ResetEnabled, theme,
				desc.ResetLabel, desc.ResetTooltip);
		if (desc.ShowRemove)
			result.RemoveClicked = RowActionButton(ctx, desc.RemoveId, result.RemoveRect, "-", std::string(),
				desc.RemoveTooltip, desc.RemoveEnabled, theme, true);
		if (desc.ShowAdd)
			result.AddClicked = RowActionButton(ctx, desc.AddId, result.AddRect, "+", std::string(), desc.AddTooltip,
				desc.AddEnabled, theme, false);
		return result;
	}


bool CollectionActionButton(WuiContext& ctx, WuiId id, const WuiRect& rect, const std::string& glyph, const std::string& tooltip, bool enabled, const WuiTheme& theme, bool danger){
		return RowActionButton(ctx, id, rect, glyph, std::string(), tooltip, enabled, theme, danger);
	}


bool ActionButton(WuiContext& ctx, WuiId id, const WuiRect& rect, const std::string& label, const WuiTheme& theme, bool enabled, const std::string& tooltip, bool danger){
		const bool hoveredAny = ctx.IsHovered(rect);
		const bool hovered = enabled && hoveredAny;
		const bool focused = enabled && ctx.Focus() == id;
		const WuiColor fill = enabled ? (hovered ? theme.ButtonHover : theme.ButtonBg) : theme.PanelBg;
		ctx.Commands().push_back({ WuiDrawKind::Rect, rect, fill, 3.0f });
		ctx.Commands().push_back({ WuiDrawKind::RectOutline, rect,
			enabled ? (hovered ? (danger ? theme.Danger : theme.Accent) : theme.Border) : theme.Border, 3.0f, 1.0f });
		const float size = kPropertyLabelSize;
		ctx.Commands().push_back({ WuiDrawKind::Text,
			{ rect.X + 8.0f, rect.Y + (rect.H - size) * 0.5f - 1.0f, 0, 0 },
			enabled ? (danger && hovered ? theme.Danger : theme.Text) : theme.TextDisabled, 0, 1.0f, label, size,
			false });
		RegisterRowNode(id, "button", rect, label, tooltip, enabled, enabled, focused, tooltip);
		if (enabled)
			ctx.RegisterFocusable(id, rect);
		DrawFocusRing(ctx, rect, id, theme);
		if (hoveredAny)
		{
			if (enabled)
				ctx.SetCursor(WuiCursor::Hand);
			if (!tooltip.empty())
				Tooltip(ctx, rect, tooltip);
		}
		const bool keyActivated = focused
			&& (ctx.WasKeyPressed(KeyCodes::Enter) || ctx.WasKeyPressed(KeyCodes::Space));
		return enabled && (ctx.IsClicked(rect) || keyActivated);
	}


bool OpenInEditorButton(WuiContext& ctx, WuiId id, const WuiRect& rect, const WuiTheme& theme, bool enabled, const std::string& label, const std::string& tooltip){
		if (rect.W <= 2.0f || rect.H <= 2.0f)
			return false;
		const bool hoveredAny = ctx.IsHovered(rect);
		const bool hovered = enabled && hoveredAny;
		const bool focused = enabled && ctx.Focus() == id;
		const bool pressed = hovered && ctx.Input().MouseDown[0];
		const WuiColor fill = enabled
			? (pressed ? theme.ActiveBg : (hovered ? theme.ButtonHover : theme.ButtonBg)) : theme.PanelBg;
		ctx.Commands().push_back({ WuiDrawKind::Rect, rect, fill, 3.0f });
		ctx.Commands().push_back({ WuiDrawKind::RectOutline, rect,
			enabled ? (hovered ? theme.Accent : theme.Border) : theme.Border, 3.0f, 1.0f });
		const WuiColor color = enabled ? theme.Text : theme.TextDisabled;
		const float cx = rect.X + rect.W * 0.5f;
		const float cy = rect.Y + rect.H * 0.5f;
		const float side = std::min(rect.W, rect.H);
		const float half = std::max(3.0f, side * 0.28f);
		const float reach = std::max(2.4f, side * 0.14f);
		const float gap = std::max(3.4f, side * 0.21f);
		const float slashX = std::max(1.4f, side * 0.09f);
		const float slashY = std::max(2.6f, side * 0.17f);
		constexpr float kStroke = 1.6f;
		PushLineQuad(ctx, { cx - gap, cy - half }, { cx - gap - reach, cy }, kStroke, color);
		PushLineQuad(ctx, { cx - gap - reach, cy }, { cx - gap, cy + half }, kStroke, color);
		PushLineQuad(ctx, { cx + gap, cy - half }, { cx + gap + reach, cy }, kStroke, color);
		PushLineQuad(ctx, { cx + gap + reach, cy }, { cx + gap, cy + half }, kStroke, color);
		PushLineQuad(ctx, { cx - slashX, cy + slashY }, { cx + slashX, cy - slashY }, kStroke, color);
		RegisterRowNode(id, "button", rect, label.empty() ? std::string("Open in editor") : label, tooltip,
			enabled, enabled, focused, tooltip);
		if (enabled)
			ctx.RegisterFocusable(id, rect);
		DrawFocusRing(ctx, rect, id, theme);
		if (hoveredAny)
		{
			if (enabled)
				ctx.SetCursor(WuiCursor::Hand);
			if (!tooltip.empty())
				Tooltip(ctx, rect, tooltip);
		}
		const bool keyActivated = focused
			&& (ctx.WasKeyPressed(KeyCodes::Enter) || ctx.WasKeyPressed(KeyCodes::Space));
		return enabled && (ctx.IsClicked(rect) || keyActivated);
	}

namespace WuiWidgetsDetail
{
bool TextFieldCore(WuiContext& ctx, WuiId id, const WuiRect& rect, std::string& buffer, const WuiTheme& theme, bool* cancelledOut, const std::string& error, const TextFieldA11y* a11y ){
			std::string accessValue = error.empty() ? buffer : (buffer + " error=" + error);
			if (accessValue.empty() && a11y)
				accessValue = a11y->Placeholder;
			RegisterAccessNode(id, "text-field", rect, a11y ? a11y->Label : std::string(),
				accessValue, true, true, ctx.Focus() == id);
			ctx.RegisterFocusable(id, rect);
			WuiEditState& state = ctx.Persist<WuiEditState>(id, {});
			const bool clickedInField = ctx.Input().MouseClicked[0] && ctx.IsHovered(rect);
			if (clickedInField)
			{
				ctx.SetFocus(id);
				const int clicked = CursorAtX(buffer, ctx.Input().MousePos.x - (rect.X + 6.0f), 15.0f);
				state.Cursor = clicked;
				state.DragAnchor = clicked;
				state.MouseSelecting = true;
				state.SelStart = -1;
				state.SelEnd = -1;
			}
			if (state.MouseSelecting && ctx.Input().MouseDown[0])
			{
				const int current = CursorAtX(buffer, ctx.Input().MousePos.x - (rect.X + 6.0f), 15.0f);
				state.Cursor = current;
				if (current != state.DragAnchor)
				{
					state.SelStart = std::min(state.DragAnchor, current);
					state.SelEnd = std::max(state.DragAnchor, current);
				}
				else
				{
					state.SelStart = -1;
					state.SelEnd = -1;
				}
			}
			if (state.MouseSelecting && ctx.Input().MouseReleased[0])
				state.MouseSelecting = false;
			const bool focused = ctx.Focus() == id;
			if (focused)
			{
				if (!clickedInField && !state.WasFocused)
				{
					state.Cursor = Utf8Count(buffer);
					state.SelStart = -1;
					state.SelEnd = -1;
					state.DragAnchor = -1;
					state.MouseSelecting = false;
				}
			}
			else
			{
				state.SelStart = -1;
				state.SelEnd = -1;
				state.MouseSelecting = false;
			}
			state.WasFocused = focused;
			if (focused) ctx.SetTextInputActive(true, /*releaseOnTab=*/true);
			bool submitted = false;
			if (focused)
			{
				bool cancelled = false;
				if (EditUpdate(ctx, buffer, state.Cursor, state.SelStart, state.SelEnd, submitted, cancelled))
					ctx.SetFocus(0);
				else if (ctx.Input().MouseClicked[0] && !ctx.IsHovered(rect))
					ctx.SetFocus(0);
				if (cancelledOut)
					*cancelledOut = cancelled;
				if (ctx.IsHovered(rect))
					ctx.SetCursor(WuiCursor::IBeam);
			}
			else if (cancelledOut)
				*cancelledOut = false;
			else if (ctx.IsHovered(rect))
				ctx.SetCursor(WuiCursor::IBeam);
			const bool hasSelection = focused && state.SelStart >= 0 && state.SelEnd > state.SelStart;
			const std::string text = buffer;
		constexpr float kTextInsetX = 6.0f;
		const float visibleWidth = std::max(8.0f, rect.W - kTextInsetX * 2.0f);
		float textShift = 0.0f;
		const float fullWidth = ctx.MeasureTextWidth(text, 15.0f);
		if (fullWidth > visibleWidth)
		{
			if (focused)
			{
				const std::size_t caretByte = Utf8Offset(buffer, state.Cursor < 0 ? 0 : state.Cursor);
				const float caretWidth = ctx.MeasureTextWidth(
					std::string_view(buffer).substr(0, std::min(caretByte, buffer.size())), 15.0f);
				textShift = std::min(0.0f, visibleWidth - caretWidth);
			}
			else
				textShift = 0.0f;
		}
		WuiDrawCommand command { WuiDrawKind::Text, { rect.X + kTextInsetX + textShift,
			rect.Y + (rect.H - 15.0f) * 0.5f, 0, 0 }, theme.Text, 0, 1.0f, text, 15.0f, false };
			if (hasSelection)
			{
				command.TextSelStart = static_cast<int>(Utf8Offset(buffer, state.SelStart));
				command.TextSelEnd = static_cast<int>(Utf8Offset(buffer, state.SelEnd));
			}
			else if (focused)
				command.TextCursorByte = static_cast<int>(Utf8Offset(buffer, state.Cursor));
			ctx.Commands().push_back({ WuiDrawKind::Rect, rect, theme.ButtonBg, 3.0f });
			ctx.Commands().push_back({ WuiDrawKind::RectOutline, rect,
				error.empty() ? (focused ? theme.Accent : theme.Border) : theme.Danger, 3.0f, focused ? 1.5f : 1.0f });
		{
			Wui::ClipScope textClip(ctx, rect);
			ctx.Commands().push_back(std::move(command));
		}
			DrawFocusRing(ctx, rect, id, theme);
			return submitted;
		}

}

bool TextField(WuiContext& ctx, WuiId id, const WuiRect& rect, std::string& buffer, const WuiTheme& theme, bool* cancelledOut, const TextFieldA11y* a11y){
		return TextFieldCore(ctx, id, rect, buffer, theme, cancelledOut, std::string(), a11y);
	}


bool TextFieldEx(WuiContext& ctx, WuiId id, const WuiRect& rect, std::string& buffer, const WuiTheme& theme, const std::string& error, const TextFieldA11y* a11y){
		const bool submitted = TextFieldCore(ctx, id, rect, buffer, theme, nullptr, error, a11y);
		if (!error.empty())
		{
			const std::string shown = EllipsizeToWidth(ctx, error, rect.W, theme.FontSizeCaption);
			if (!shown.empty())
				ctx.Commands().push_back({ WuiDrawKind::Text, { rect.X, rect.Y + rect.H + 2.0f, 0, 0 },
					theme.Danger, 0, 1.0f, shown, theme.FontSizeCaption, false });
		}
		return submitted;
	}


void Image(WuiContext& ctx, const WuiRect& rect, uint64_t textureId, const WuiRect& uv, const WuiTheme& theme){
		ctx.Commands().push_back({ WuiDrawKind::Image, rect, theme.Text, 0, 1.0f, "", 15.0f, false, textureId, uv });
	}


void GradientFill(WuiContext& ctx, const WuiRect& rect, const WuiColor& topLeft, const WuiColor& topRight, const WuiColor& bottomRight, const WuiColor& bottomLeft){
		WuiDrawCommand command;
		command.Kind = WuiDrawKind::Gradient;
		command.Rect = rect;
		command.Corners = { topLeft, topRight, bottomRight, bottomLeft };
		ctx.Commands().push_back(std::move(command));
	}


void GradientFill(WuiContext& ctx, const WuiRect& rect, const WuiColor& from, const WuiColor& to, bool vertical){
		if (vertical)
			GradientFill(ctx, rect, from, from, to, to);
		else
			GradientFill(ctx, rect, from, to, to, from);
	}


void LineSegment(WuiContext& ctx, const glm::vec2& from, const glm::vec2& to, const WuiColor& color, float thickness){
		const glm::vec2 delta = to - from;
		const float length = glm::length(delta);
		if (length < 0.5f)
			return;
		const glm::vec2 normal { -delta.y / length, delta.x / length };
		const glm::vec2 offset = normal * (thickness * 0.5f);
		WuiDrawCommand command;
		command.Kind = WuiDrawKind::Quad;
		command.Color = color;
		command.Vertices = { from + offset, to + offset, to - offset, from - offset };
		ctx.Commands().push_back(std::move(command));
	}

	void ConvexQuad(WuiContext& ctx, const std::array<glm::vec2, 4>& vertices, const WuiColor& color){
		WuiDrawCommand command;
		command.Kind = WuiDrawKind::Quad;
		command.Color = color;
		command.Vertices = vertices;
		ctx.Commands().push_back(std::move(command));
	}


std::string EllipsizeMiddleToWidth(const WuiContext& ctx, std::string_view text, float width, float fontSize){
		if (text.empty() || width <= 0.0f)
			return {};
		if (ctx.MeasureTextWidth(text, fontSize) <= width)
			return std::string(text);
		const std::string dots = "…";
		std::vector<size_t> boundaries;
		boundaries.reserve(text.size());
		for (size_t index = 0; index < text.size(); ++index)
			if ((static_cast<unsigned char>(text[index]) & 0xC0) != 0x80)
				boundaries.push_back(index);
		for (size_t tail = boundaries.size(); tail > 0; --tail)
		{
			for (size_t head = tail; head > 0; --head)
			{
				std::string candidate(text.substr(0, boundaries[head - 1]));
				candidate += dots;
				candidate.append(text.substr(boundaries[tail - 1]));
				if (ctx.MeasureTextWidth(candidate, fontSize) <= width)
					return candidate;
			}
		}
		return dots;
	}


namespace
{
	struct AssetIconSpec
	{
		const char* Tag = nullptr;
		WuiColor Color {};
	};

	AssetIconSpec GetAssetIconSpec(std::string_view path, const WuiTheme& theme)
	{
		if (path.empty())
			return { nullptr, {} };
		const AssetCategory cat = AssetThumbnailCache::DetectCategory(path);
		switch (cat)
		{
		case AssetCategory::Texture:
			return { "TEX", theme.Info };
		case AssetCategory::Material:
			return { "MAT", theme.Accent };
		case AssetCategory::Mesh:
			return { "3D", theme.Warning };
		case AssetCategory::Prefab:
			return { "PFB", theme.Success };
		case AssetCategory::Script:
			return { "LUA", theme.Accent };
		case AssetCategory::Audio:
			return { "AUD", theme.Warning };
		case AssetCategory::Level:
			return { "LVL", theme.Success };
		case AssetCategory::Curve:
			return { "CRV", theme.Info };
		case AssetCategory::Shader:
			return { "SHD", theme.Danger };
		case AssetCategory::VFX:
			return { "VFX", theme.Danger };
		case AssetCategory::UI:
			return { "UI", theme.Info };
		default:
			return { nullptr, {} };
		}
	}

	void DrawAssetMiniThumbnail(WuiContext& ctx, const WuiRect& rect, std::string_view path,
		const AssetIconSpec& spec, const WuiTheme& theme)
	{
		if (path.empty() || !spec.Tag)
			return;

		const std::string pathStr(path);
		uint64_t texId = AssetThumbnailCache::Get().GetOrCreateTextureId(pathStr);
		if (texId != 0)
		{
			const ThumbnailInfo* thumb = AssetThumbnailCache::Get().GetThumbnail(pathStr);
			const WuiRect uv = (thumb && thumb->IsOffscreenRender)
				? WuiRect { 0.0f, 1.0f, 1.0f, -1.0f }
				: WuiRect { 0.0f, 0.0f, 1.0f, 1.0f };

			ctx.Commands().push_back({ WuiDrawKind::Rect, rect, theme.ContentBg, 2.0f });
			Image(ctx, rect, texId, uv, theme);
			ctx.Commands().push_back({ WuiDrawKind::RectOutline, rect, theme.BorderStrong, 2.0f, 1.0f });
			return;
		}

		const AssetCategory cat = AssetThumbnailCache::DetectCategory(path);
		if (cat == AssetCategory::Material)
		{
			WuiColor ballCol = spec.Color;
			std::filesystem::path fullPath = Paths::AssetRoot() / pathStr;
			std::ifstream file(fullPath);
			if (file.is_open())
			{
				std::string line;
				while (std::getline(file, line))
				{
					if (line.rfind("BaseColor:", 0) == 0 || line.find("tint:") != std::string::npos)
					{
						size_t pos = line.find(':');
						std::string nums = line.substr(pos + 1);
						float r = 0, g = 0, b = 0, a = 1;
						if (std::sscanf(nums.c_str(), " [%f,%f,%f,%f]", &r, &g, &b, &a) >= 3 ||
						    std::sscanf(nums.c_str(), "%f,%f,%f,%f", &r, &g, &b, &a) >= 3 ||
						    std::sscanf(nums.c_str(), " [%f %f %f %f]", &r, &g, &b, &a) >= 3 ||
						    std::sscanf(nums.c_str(), "%f %f %f %f", &r, &g, &b, &a) >= 3)
						{
							ballCol = { r, g, b, a };
						}
						break;
					}
				}
			}

			const float cx = rect.X + rect.W * 0.5f;
			const float cy = rect.Y + rect.H * 0.5f;
			const float r = rect.W * 0.44f;
			const WuiRect sphereRect { cx - r, cy - r, r * 2.0f, r * 2.0f };
			ctx.Commands().push_back({ WuiDrawKind::Rect, sphereRect, ballCol, r });
			const float hr = r * 0.38f;
			const WuiRect hlRect { cx - r * 0.45f, cy - r * 0.45f, hr, hr };
			ctx.Commands().push_back({ WuiDrawKind::Rect, hlRect, theme.TextBright, hr * 0.5f });
			ctx.Commands().push_back({ WuiDrawKind::RectOutline, sphereRect, theme.BorderStrong, r, 1.0f });
			return;
		}

		if (cat == AssetCategory::Mesh)
		{
			ctx.Commands().push_back({ WuiDrawKind::Rect, rect, theme.ContentBg, 2.0f });
			const float cx = rect.X + rect.W * 0.5f;
			const float cy = rect.Y + rect.H * 0.5f;
			const float r = rect.W * 0.38f;
			const glm::vec2 top { cx, cy - r };
			const glm::vec2 bLeft { cx - r * 0.85f, cy + r * 0.5f };
			const glm::vec2 bRight { cx + r * 0.85f, cy + r * 0.5f };
			const glm::vec2 center { cx, cy };
			LineSegment(ctx, top, bRight, theme.Warning, 1.2f);
			LineSegment(ctx, bRight, bLeft, theme.Warning, 1.2f);
			LineSegment(ctx, bLeft, top, theme.Warning, 1.2f);
			LineSegment(ctx, center, top, theme.AxisZ, 1.0f);
			LineSegment(ctx, center, bLeft, theme.AxisZ, 1.0f);
			LineSegment(ctx, center, bRight, theme.AxisZ, 1.0f);
			ctx.Commands().push_back({ WuiDrawKind::RectOutline, rect, theme.BorderStrong, 2.0f, 1.0f });
			return;
		}

		Badge(ctx, rect, spec.Tag, spec.Color, theme.TextBright, theme, 9.0f);
	}
}

bool Combo(WuiContext& ctx, WuiId id, const WuiRect& rect, const std::string& label, const std::vector<std::string>& options, int& selected, const WuiTheme& theme, const std::string& displayText, bool showAssetIcons){
		const bool focused = ctx.Focus() == id;
		const std::string current = (selected >= 0 && selected < static_cast<int>(options.size()))
			? options[selected] : std::string();
		RegisterAccessNode(id, "combo", rect, LocalizeLiteral(label), LocalizeLiteral(current), true, true, focused);
		ctx.RegisterFocusable(id, rect);
		const bool hovered = ctx.IsHovered(rect);
		ctx.Commands().push_back({ WuiDrawKind::Rect, rect, hovered ? theme.ButtonHover : theme.ButtonBg, 3.0f });
		ctx.Commands().push_back({ WuiDrawKind::RectOutline, rect, theme.Border, 3.0f, 1.0f });
		const float caretX = rect.X + rect.W - 12.0f;
		const float caretY = rect.Y + rect.H * 0.5f - 3.0f;
		float valueBudget = caretX - (rect.X + 6.0f) - 4.0f;
		const std::string triggerText = LocalizeLiteral(displayText.empty() ? current : displayText);
		bool renderAssetIcons = showAssetIcons;
		if (!renderAssetIcons)
		{
			if (GetAssetIconSpec(triggerText, theme).Tag != nullptr)
				renderAssetIcons = true;
			else
			{
				for (const auto& opt : options)
				{
					if (GetAssetIconSpec(opt, theme).Tag != nullptr)
					{
						renderAssetIcons = true;
						break;
					}
				}
			}
		}

		float textOffset = 6.0f;
		const bool hasLocateBtn = renderAssetIcons && !current.empty() && current != "(none)";
		const float locateBtnW = hasLocateBtn ? 18.0f : 0.0f;
		if (renderAssetIcons)
		{
			const AssetIconSpec spec = GetAssetIconSpec(triggerText, theme);
			if (spec.Tag)
			{
				constexpr float thumbSize = 16.0f;
				DrawAssetMiniThumbnail(ctx, { rect.X + 4.0f, rect.Y + (rect.H - thumbSize) * 0.5f, thumbSize, thumbSize },
					triggerText, spec, theme);
				textOffset = thumbSize + 8.0f;
			}
		}
		valueBudget = std::max(10.0f, (caretX - locateBtnW - 4.0f) - (rect.X + textOffset));
		ctx.Commands().push_back({ WuiDrawKind::Text, { rect.X + textOffset, rect.Y + (rect.H - 15.0f) * 0.5f, 0, 0 },
			theme.Text, 0, 1.0f, EllipsizeMiddleToWidth(ctx, triggerText, valueBudget, 15.0f), 15.0f, false });
		if (hasLocateBtn)
		{
			const WuiRect locateRect { caretX - 18.0f, rect.Y + (rect.H - 16.0f) * 0.5f, 16.0f, 16.0f };
			const bool locHover = ctx.IsHovered(locateRect);
			if (locHover)
			{
				ctx.Commands().push_back({ WuiDrawKind::Rect, locateRect, theme.HoverBg, 2.0f });
				ctx.SetCursor(WuiCursor::Hand);
			}
			const float lcx = locateRect.X + 6.0f;
			const float lcy = locateRect.Y + 6.0f;
			const float lr = 3.2f;
			const WuiColor iconCol = locHover ? theme.Accent : theme.TextMuted;
			ctx.Commands().push_back({ WuiDrawKind::RectOutline, { lcx - lr, lcy - lr, lr * 2.0f, lr * 2.0f }, iconCol, lr, 1.2f });
			LineSegment(ctx, { lcx + 2.2f, lcy + 2.2f }, { locateRect.X + 13.5f, locateRect.Y + 13.5f }, iconCol, 1.4f);
			Tooltip(ctx, locateRect, "(Locate in Content Browser)");
			if (ctx.IsClicked(locateRect))
			{
				LocateAssetWithHook(current);
				ctx.ConsumePointerClick();
			}
		}
		ctx.Commands().push_back({ WuiDrawKind::Rect, { caretX, caretY, 7.0f, 1.5f }, theme.TextMuted, 1.0f });
		ctx.Commands().push_back({ WuiDrawKind::Rect, { caretX + 1.5f, caretY + 3.0f, 4.0f, 1.5f }, theme.TextMuted, 1.0f });
		DrawFocusRing(ctx, rect, id, theme);

		const bool keyToggle = focused && (ctx.WasKeyPressed(KeyCodes::Enter) || ctx.WasKeyPressed(KeyCodes::Space));
		if (ctx.IsClicked(rect) || keyToggle)
		{
			if (ctx.IsPopupOpen(id))
				ctx.ClosePopup(id);
			else
				ctx.OpenPopup(id);
		}

		bool changed = false;
		if (ctx.IsPopupOpen(id))
		{
			WuiDeferredPopupScope deferred(ctx);
			const float itemH = 22.0f;
			const float panelH = itemH * static_cast<float>(options.size()) + 8.0f;
			const bool flipUp = (rect.Y + rect.H + panelH > ctx.Input().ViewportSize.y) && (rect.Y - panelH > 0.0f);
			const WuiRect panel { rect.X, flipUp ? rect.Y - panelH - 2.0f : rect.Y + rect.H + 2.0f, rect.W, panelH };
			DrawPanelSurface(ctx, panel, theme);
			for (size_t i = 0; i < options.size(); ++i)
			{
				const WuiRect item { panel.X + 4.0f, panel.Y + 4.0f + itemH * static_cast<float>(i), panel.W - 8.0f, itemH };
				const std::string localizedOption = LocalizeLiteral(options[i]);
				RegisterAccessNode(ComboOptionId(id, i), "combo-option", item,
					localizedOption, (selected >= 0 && i == static_cast<size_t>(selected)) ? "true" : "false");
				if (ctx.IsHovered(item))
				{
					ctx.Commands().push_back({ WuiDrawKind::Rect, item, theme.ButtonHover, 2.0f });
					ctx.SetCursor(WuiCursor::Hand);
				}
				if (ctx.IsClickCompleted(ComboOptionId(id, i), item))
				{
					selected = static_cast<int>(i);
					changed = true;
					ctx.ConsumePointerClick();
					ctx.ClosePopup(id);
				}
				float itemTextOffset = 6.0f;
				const bool itemCanLocate = renderAssetIcons && !options[i].empty() && options[i] != "(none)";
				const float itemLocateW = itemCanLocate ? 18.0f : 0.0f;
				float itemBudget = item.W - 12.0f - itemLocateW;
				if (renderAssetIcons)
				{
					const AssetIconSpec spec = GetAssetIconSpec(options[i], theme);
					if (spec.Tag)
					{
						constexpr float thumbSize = 16.0f;
						DrawAssetMiniThumbnail(ctx, { item.X + 4.0f, item.Y + (item.H - thumbSize) * 0.5f, thumbSize, thumbSize },
							options[i], spec, theme);
						itemTextOffset = thumbSize + 8.0f;
						itemBudget = std::max(10.0f, item.W - itemTextOffset - 6.0f - itemLocateW);
					}
				}
				ctx.Commands().push_back({ WuiDrawKind::Text, { item.X + itemTextOffset, item.Y + 3.0f, 0, 0 }, theme.Text, 0, 1.0f,
					EllipsizeMiddleToWidth(ctx, localizedOption, itemBudget, 15.0f), 15.0f, false });
				if (itemCanLocate && ctx.IsHovered(item))
				{
					const WuiRect locRect { item.X + item.W - 18.0f, item.Y + (item.H - 16.0f) * 0.5f, 16.0f, 16.0f };
					const bool locHov = ctx.IsHovered(locRect);
					if (locHov)
					{
						ctx.Commands().push_back({ WuiDrawKind::Rect, locRect, theme.HoverBg, 2.0f });
						ctx.SetCursor(WuiCursor::Hand);
					}
					const float lcx = locRect.X + 6.0f;
					const float lcy = locRect.Y + 6.0f;
					const float lr = 3.0f;
					const WuiColor iconCol = locHov ? theme.Accent : theme.TextMuted;
					ctx.Commands().push_back({ WuiDrawKind::RectOutline, { lcx - lr, lcy - lr, lr * 2.0f, lr * 2.0f }, iconCol, lr, 1.0f });
					LineSegment(ctx, { lcx + 2.0f, lcy + 2.0f }, { locRect.X + 12.0f, locRect.Y + 12.0f }, iconCol, 1.2f);
					Tooltip(ctx, locRect, "(Locate in Content Browser)");
					if (ctx.IsClicked(locRect))
					{
						LocateAssetWithHook(options[i]);
						ctx.ConsumePointerClick();
					}
				}
			}
			ctx.ClosePopupsOnOutsideClick({ id }, panel);
			if (ctx.IsKeyPressed(KeyCodes::Escape))
				ctx.ClosePopup(id);
			if (ctx.IsPopupOpen(id))
			{
				ctx.PushHoverBlocker(panel);
				ctx.RegisterOverlayRect(panel);
			}
		}
		return changed;
	}


bool SearchableCombo(WuiContext& ctx, WuiId id, const WuiRect& rect, const std::string& label, const std::vector<std::string>& options, int& selected, const WuiTheme& theme, const std::string& displayText, bool showAssetIcons){
		const bool focused = ctx.Focus() == id;
		const std::string current = (selected >= 0 && selected < static_cast<int>(options.size()))
			? options[selected] : std::string();
		RegisterAccessNode(id, "search-combo", rect, LocalizeLiteral(label), LocalizeLiteral(current), true, true, focused);
		ctx.RegisterFocusable(id, rect);
		const WuiId filterId = id ^ 0x5A17u;
		const WuiId editId = id ^ 0x5A19u;
		std::string& filter = ctx.Persist<std::string>(filterId, std::string());
		const bool open = ctx.IsPopupOpen(id);
		const bool hovered = ctx.IsHovered(rect);
		ctx.Commands().push_back({ WuiDrawKind::Rect, rect, hovered || open ? theme.ButtonHover : theme.ButtonBg, 3.0f });
		ctx.Commands().push_back({ WuiDrawKind::RectOutline, rect, theme.Border, 3.0f, 1.0f });

		const WuiRect fieldRect { rect.X + 1.0f, rect.Y + 1.0f, rect.W - 24.0f, rect.H - 2.0f };
		if (!open)
		{
			float valueBudget = (rect.X + rect.W - 22.0f) - (fieldRect.X + 6.0f);
			const std::string triggerText = LocalizeLiteral(displayText.empty() ? current : displayText);
			bool renderAssetIcons = showAssetIcons;
			if (!renderAssetIcons)
			{
				if (GetAssetIconSpec(triggerText, theme).Tag != nullptr)
					renderAssetIcons = true;
				else
				{
					for (const auto& opt : options)
					{
						if (GetAssetIconSpec(opt, theme).Tag != nullptr)
						{
							renderAssetIcons = true;
							break;
						}
					}
				}
			}

			float textOffset = 6.0f;
			const bool hasLocateBtn = renderAssetIcons && !current.empty() && current != "(none)";
			const float locateBtnW = hasLocateBtn ? 18.0f : 0.0f;
			if (renderAssetIcons)
			{
				const AssetIconSpec spec = GetAssetIconSpec(triggerText, theme);
				if (spec.Tag)
				{
					constexpr float thumbSize = 16.0f;
					DrawAssetMiniThumbnail(ctx, { fieldRect.X + 4.0f, rect.Y + (rect.H - thumbSize) * 0.5f, thumbSize, thumbSize },
						triggerText, spec, theme);
					textOffset = thumbSize + 8.0f;
				}
			}
			valueBudget = std::max(10.0f, (rect.X + rect.W - 22.0f - locateBtnW) - (fieldRect.X + textOffset));
			ctx.Commands().push_back({ WuiDrawKind::Text, { fieldRect.X + textOffset, rect.Y + (rect.H - 15.0f) * 0.5f, 0, 0 },
				theme.Text, 0, 1.0f, EllipsizeMiddleToWidth(ctx, triggerText, valueBudget, 15.0f), 15.0f, false });
			if (hasLocateBtn)
			{
				const WuiRect locateRect { rect.X + rect.W - 36.0f, rect.Y + (rect.H - 16.0f) * 0.5f, 16.0f, 16.0f };
				const bool locHover = ctx.IsHovered(locateRect);
				if (locHover)
				{
					ctx.Commands().push_back({ WuiDrawKind::Rect, locateRect, theme.HoverBg, 2.0f });
					ctx.SetCursor(WuiCursor::Hand);
				}
				const float lcx = locateRect.X + 6.0f;
				const float lcy = locateRect.Y + 6.0f;
				const float lr = 3.2f;
				const WuiColor iconCol = locHover ? theme.Accent : theme.TextMuted;
				ctx.Commands().push_back({ WuiDrawKind::RectOutline, { lcx - lr, lcy - lr, lr * 2.0f, lr * 2.0f }, iconCol, lr, 1.2f });
				LineSegment(ctx, { lcx + 2.2f, lcy + 2.2f }, { locateRect.X + 13.5f, locateRect.Y + 13.5f }, iconCol, 1.4f);
				Tooltip(ctx, locateRect, "(Locate in Content Browser)");
				if (ctx.IsClicked(locateRect))
				{
					LocateAssetWithHook(current);
					ctx.ConsumePointerClick();
				}
			}
		}
		ctx.Commands().push_back({ WuiDrawKind::Text, { rect.X + rect.W - 18.0f, rect.Y + (rect.H - 15.0f) * 0.5f, 0, 0 },
			theme.TextMuted, 0, 1.0f, open ? "^" : "v", 14.0f, false });
		DrawFocusRing(ctx, rect, id, theme);
		if (ctx.IsClicked(rect) && !open)
		{
			filter.clear();
			ctx.OpenPopup(id);
			ctx.SetFocus(editId);
		}
		else if (focused && !open && (ctx.WasKeyPressed(KeyCodes::Enter) || ctx.WasKeyPressed(KeyCodes::Space)))
		{
			filter.clear();
			ctx.OpenPopup(id);
			ctx.SetFocus(editId);
		}

		bool changed = false;
		if (!open)
			return false;

		WuiDeferredPopupScope deferred(ctx);
		const float rowH = 22.0f;
		constexpr size_t kMaxVisible = 8;
		std::string needle = filter;
		std::transform(needle.begin(), needle.end(), needle.begin(),
			[](unsigned char c) { return static_cast<char>(std::tolower(c)); });
		std::vector<int> matches;
		matches.reserve(options.size());
		for (int i = 0; i < static_cast<int>(options.size()); ++i)
		{
			if (needle.empty())
			{
				matches.push_back(i);
				continue;
			}
			std::string haystack = options[i];
			std::transform(haystack.begin(), haystack.end(), haystack.begin(),
				[](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			if (haystack.find(needle) != std::string::npos)
				matches.push_back(i);
		}

		const size_t visible = std::min(matches.size(), kMaxVisible);
		const float panelH = 30.0f + rowH * static_cast<float>(visible) + 6.0f;
		const bool flipUp = rect.Y + rect.H + panelH > ctx.Input().ViewportSize.y;
		const WuiRect panel { rect.X, flipUp ? rect.Y - panelH - 2.0f : rect.Y + rect.H + 2.0f, rect.W, panelH };
		DrawPanelSurface(ctx, panel, theme);

		const WuiRect searchRect { panel.X + 4.0f, panel.Y + 4.0f, panel.W - 8.0f, 22.0f };
		const bool searchFocused = ctx.Focus() == static_cast<WuiId>(editId);
		TextField(ctx, editId, searchRect, filter, theme);
		const bool submitted = searchFocused && ctx.IsKeyPressed(KeyCodes::Enter);

		float& scroll = ctx.Persist<float>(id ^ 0x5A1Bu, 0.0f);
		const WuiRect listRect { panel.X + 4.0f, panel.Y + 30.0f, panel.W - 8.0f, rowH * static_cast<float>(visible) };
		if (std::getenv("WLD_TRACE_UI") && ctx.IsHovered(panel))
			WLD_CORE_INFO("[ui] search-combo id={0} panel=({1},{2},{3},{4}) flip={5} scroll={6} visible={7} matches={8} mouse=({9},{10})",
				id, static_cast<int>(panel.X), static_cast<int>(panel.Y),
				static_cast<int>(panel.W), static_cast<int>(panel.H), flipUp ? 1 : 0, scroll, visible, matches.size(),
				static_cast<int>(ctx.Input().MousePos.x), static_cast<int>(ctx.Input().MousePos.y));
		if (ctx.IsHovered(listRect) && ctx.Input().Wheel != 0.0f)
			scroll = std::clamp(scroll - ctx.Input().Wheel * 24.0f, 0.0f,
				std::max(0.0f, rowH * static_cast<float>(matches.size()) - listRect.H));

		const size_t first = static_cast<size_t>(scroll / rowH);
		for (size_t row = 0; row < visible; ++row)
		{
			const size_t matchIndex = first + row;
			if (matchIndex >= matches.size())
				break;
			const int optionIndex = matches[matchIndex];
			const WuiRect item { listRect.X, listRect.Y + rowH * static_cast<float>(row), listRect.W, rowH };
			const std::string localizedOption = LocalizeLiteral(options[optionIndex]);
			RegisterAccessNode(ComboOptionId(id, static_cast<size_t>(optionIndex)), "combo-option", item,
				localizedOption, (selected == optionIndex) ? "true" : "false");
			const std::string itemKey = "combo-item:" + std::to_string(id) + ":" + std::to_string(optionIndex);
			RegisterAccessNode(HashId(itemKey.c_str()),
				"combo-item", item, localizedOption, std::string());
			ctx.Commands().push_back({ WuiDrawKind::ClipPush, listRect });
			if (ctx.IsHovered(item))
			{
				ctx.Commands().push_back({ WuiDrawKind::Rect, item, theme.ButtonHover, 2.0f });
				ctx.SetCursor(WuiCursor::Hand);
			}
			float itemTextOffset = 6.0f;
			bool renderAssetIcons = showAssetIcons;
			if (!renderAssetIcons)
			{
				for (const auto& opt : options)
				{
					if (GetAssetIconSpec(opt, theme).Tag != nullptr)
					{
						renderAssetIcons = true;
						break;
					}
				}
			}
			const bool itemCanLocate = renderAssetIcons && !options[optionIndex].empty() && options[optionIndex] != "(none)";
			const float itemLocateW = itemCanLocate ? 18.0f : 0.0f;
			float itemBudget = item.W - 12.0f - itemLocateW;
			if (renderAssetIcons)
			{
				const AssetIconSpec spec = GetAssetIconSpec(options[optionIndex], theme);
				if (spec.Tag)
				{
					constexpr float thumbSize = 16.0f;
					DrawAssetMiniThumbnail(ctx, { item.X + 4.0f, item.Y + (item.H - thumbSize) * 0.5f, thumbSize, thumbSize },
						options[optionIndex], spec, theme);
					itemTextOffset = thumbSize + 8.0f;
					itemBudget = std::max(10.0f, item.W - itemTextOffset - 6.0f - itemLocateW);
				}
			}
			ctx.Commands().push_back({ WuiDrawKind::Text, { item.X + itemTextOffset, item.Y + 3.0f, 0, 0 },
				theme.Text, 0, 1.0f, EllipsizeMiddleToWidth(ctx, localizedOption, itemBudget, 15.0f),
				15.0f, false });
			if (itemCanLocate && ctx.IsHovered(item))
			{
				const WuiRect locRect { item.X + item.W - 18.0f, item.Y + (item.H - 16.0f) * 0.5f, 16.0f, 16.0f };
				const bool locHov = ctx.IsHovered(locRect);
				if (locHov)
				{
					ctx.Commands().push_back({ WuiDrawKind::Rect, locRect, theme.HoverBg, 2.0f });
					ctx.SetCursor(WuiCursor::Hand);
				}
				const float lcx = locRect.X + 6.0f;
				const float lcy = locRect.Y + 6.0f;
				const float lr = 3.0f;
				const WuiColor iconCol = locHov ? theme.Accent : theme.TextMuted;
				ctx.Commands().push_back({ WuiDrawKind::RectOutline, { lcx - lr, lcy - lr, lr * 2.0f, lr * 2.0f }, iconCol, lr, 1.0f });
				LineSegment(ctx, { lcx + 2.0f, lcy + 2.0f }, { locRect.X + 12.0f, locRect.Y + 12.0f }, iconCol, 1.2f);
				Tooltip(ctx, locRect, "(Locate in Content Browser)");
				if (ctx.IsClicked(locRect))
				{
					LocateAssetWithHook(options[optionIndex]);
					ctx.ConsumePointerClick();
				}
			}
			ctx.Commands().push_back({ WuiDrawKind::ClipPop });
			if (ctx.IsClickCompleted(ComboOptionId(id, static_cast<size_t>(optionIndex)), item))
			{
				if (std::getenv("WLD_TRACE_UI"))
					WLD_CORE_INFO("[ui] search-combo row clicked: id={0} option={1} label='{2}'",
						id, optionIndex, options[optionIndex]);
				selected = optionIndex;
				changed = true;
				ctx.ConsumePointerClick();
				ctx.ClosePopup(id);
				break;
			}
		}
		if (submitted && !matches.empty())
		{
			selected = matches.front();
			changed = true;
			ctx.ClosePopup(id);
		}
		else if (submitted)
		{
			ctx.ClosePopup(id);
		}
		if (visible < matches.size() && !changed)
			ctx.Commands().push_back({ WuiDrawKind::Text,
				{ panel.X + 6.0f, panel.Y + panel.H - 16.0f, 0, 0 }, theme.TextMuted, 0, 1.0f,
				"Showing first " + std::to_string(visible) + " / " + std::to_string(matches.size()) + " items (keep typing to narrow)",
				12.0f, false });
		if (matches.empty())
			ctx.Commands().push_back({ WuiDrawKind::Text, { panel.X + 6.0f, panel.Y + 34.0f, 0, 0 },
				theme.TextMuted, 0, 1.0f, "(no matches)", 13.0f, false });

		ctx.ClosePopupsOnOutsideClick({ id }, panel);
		if (ctx.IsKeyPressed(KeyCodes::Escape))
			ctx.ClosePopup(id);
		if (ctx.IsPopupOpen(id))
		{
			ctx.PushHoverBlocker(panel);
			ctx.RegisterOverlayRect(panel);
		}
		return changed;
	}


bool TreeNode(WuiContext& ctx, WuiId id, const WuiRect& rect, const std::string& label, bool leaf, const WuiTheme& theme){
		const std::string localizedLabel = LocalizeLiteral(label);
		bool& open = ctx.Persist<bool>(id, false);
		const bool focused = ctx.Focus() == id;
		const bool keyToggle = focused && !leaf
			&& (ctx.WasKeyPressed(KeyCodes::Enter) || ctx.WasKeyPressed(KeyCodes::Space));
		if (ctx.IsClicked(rect) || keyToggle)
			open = !leaf && !open;
		RegisterAccessNode(id, "tree-node", rect, localizedLabel, open ? "open" : "closed", true, !leaf, focused);
		if (!leaf)
			ctx.RegisterFocusable(id, rect);
		const std::string marker = leaf ? "  " : (open ? "- " : "+ ");
		ctx.Commands().push_back({ WuiDrawKind::Text, { rect.X + 4.0f, rect.Y + 2.0f, 0, 0 }, theme.TextMuted, 0, 1.0f, marker, 14.0f, false });
		ctx.Commands().push_back({ WuiDrawKind::Text, { rect.X + 22.0f, rect.Y + 2.0f, 0, 0 }, theme.Text, 0, 1.0f, localizedLabel, 14.0f, false });
		DrawFocusRing(ctx, rect, id, theme);
		return open;
	}


bool BeginMenuBar(WuiContext& ctx, const WuiRect& rect, const WuiTheme& theme){
		ctx.Commands().push_back({ WuiDrawKind::Rect, rect, theme.PanelHeader, 0.0f });
		return true;
	}


void EndMenuBar(WuiContext& ctx){
		(void)ctx;
	}


bool BeginMenu(WuiContext& ctx, WuiId id, const WuiRect& rect, const std::string& label, const WuiTheme& theme){
		const std::string localizedLabel = LocalizeLiteral(label);
		const bool open = ctx.IsPopupOpen(id);
		if (ctx.IsHovered(rect) || open)
			ctx.Commands().push_back({ WuiDrawKind::Rect, rect, theme.ButtonHover, 0.0f });
		if (ctx.IsClicked(rect))
		{
			if (open)
				ctx.ClosePopup(id);
			else
			{
				ctx.CloseAllPopups();
				ctx.OpenPopup(id);
			}
		}
		ctx.Commands().push_back({ WuiDrawKind::Text, { rect.X + 8.0f, rect.Y + (rect.H - 15.0f) * 0.5f, 0, 0 }, theme.Text, 0, 1.0f, localizedLabel, 15.0f, false });
		return ctx.IsPopupOpen(id);
	}


void EndMenu(WuiContext& ctx, WuiId id, const WuiRect& panel, const WuiTheme& theme){
		ctx.ClosePopupsOnOutsideClick({ id }, panel);
		if (ctx.IsKeyPressed(KeyCodes::Escape))
			ctx.ClosePopup(id);
	}


bool MenuItem(WuiContext& ctx, WuiId id, const WuiRect& rect, const std::string& label, bool enabled, const WuiTheme& theme){
		const std::string localizedLabel = LocalizeLiteral(label);
		const bool focused = ctx.Focus() == id;
		RegisterAccessNode(id, "menu-item", rect, localizedLabel, std::string(), enabled, true, focused);
		if (enabled)
			ctx.RegisterFocusable(id, rect);
		if (ctx.IsHovered(rect) && enabled)
			ctx.Commands().push_back({ WuiDrawKind::Rect, rect, theme.ButtonHover, 0.0f });
		ctx.Commands().push_back({ WuiDrawKind::Text, { rect.X + 8.0f, rect.Y + (rect.H - 15.0f) * 0.5f, 0, 0 }, enabled ? theme.Text : theme.TextMuted, 0, 1.0f, localizedLabel, 15.0f, false });
		DrawFocusRing(ctx, rect, id, theme);
		if (enabled)
			ctx.RecordMenuPress(id, rect);
		return enabled && (ctx.IsMenuRelease(id, rect)
			|| (focused && (ctx.WasKeyPressed(KeyCodes::Enter) || ctx.WasKeyPressed(KeyCodes::Space))));
	}


bool MenuItem(WuiContext& ctx, WuiId id, const WuiRect& rect, const std::string& label, bool checked, bool enabled, const WuiTheme& theme){
		const std::string localizedLabel = LocalizeLiteral(label);
		const bool focused = ctx.Focus() == id;
		RegisterAccessNode(id, "menu-item", rect, localizedLabel, checked ? "checked" : "unchecked", enabled, true, focused);
		if (enabled)
			ctx.RegisterFocusable(id, rect);
		if (ctx.IsHovered(rect) && enabled)
			ctx.Commands().push_back({ WuiDrawKind::Rect, rect, theme.ButtonHover, 0.0f });
		const std::string text = std::string(checked ? "[x] " : "[ ] ") + localizedLabel;
		ctx.Commands().push_back({ WuiDrawKind::Text, { rect.X + 8.0f, rect.Y + (rect.H - 15.0f) * 0.5f, 0, 0 }, enabled ? theme.Text : theme.TextMuted, 0, 1.0f, text, 15.0f, false });
		DrawFocusRing(ctx, rect, id, theme);
		if (enabled)
			ctx.RecordMenuPress(id, rect);
		return enabled && (ctx.IsMenuRelease(id, rect)
			|| (focused && (ctx.WasKeyPressed(KeyCodes::Enter) || ctx.WasKeyPressed(KeyCodes::Space))));
	}


bool BeginModal(WuiContext& ctx, WuiId id, const std::string& title, const glm::vec2& size, WuiRect* panel, const WuiTheme& theme){
		if (ctx.Modal() != id)
			return false;
		ctx.PushOverlay();
		const glm::vec2 viewport = ctx.ViewportSize();
		ctx.RegisterOverlayRect({ 0.0f, 0.0f, viewport.x, viewport.y });
		const WuiRect centered { (viewport.x - size.x) * 0.5f, (viewport.y - size.y) * 0.5f, size.x, size.y };
		if (panel)
			*panel = centered;
		ctx.Commands().push_back({ WuiDrawKind::Rect, { 0, 0, viewport.x, viewport.y }, { 0, 0, 0, 0.5f }, 0.0f });
		ctx.Commands().push_back({ WuiDrawKind::Rect, centered, theme.PanelBg, 5.0f });
		ctx.Commands().push_back({ WuiDrawKind::RectOutline, centered, theme.Border, 5.0f, 1.0f });
		ctx.Commands().push_back({ WuiDrawKind::Text, { centered.X + 14.0f, centered.Y + 10.0f, 0, 0 }, theme.Text, 0, 1.0f, LocalizeLiteral(title), 16.0f, true });
		return true;
	}


void EndModal(WuiContext& ctx, WuiId id){
		(void)ctx;
		(void)id;
		ctx.PopOverlay();
	}


bool BeginScrollArea(WuiContext& ctx, const WuiRect& viewport, float contentHeight, float& scrollY, const WuiTheme& theme, WuiId id){
		if (ctx.IsHovered(viewport))
			scrollY -= ctx.Input().Wheel * 40.0f;
		const bool focused = id != 0 && ctx.Focus() == id;
		if (id != 0)
		{
			ctx.RegisterFocusable(id, viewport);
			if (focused)
			{
				const float page = std::max(40.0f, viewport.H * 0.9f);
				if (ctx.WasKeyPressed(KeyCodes::Down))
					scrollY += 40.0f;
				else if (ctx.WasKeyPressed(KeyCodes::Up))
					scrollY -= 40.0f;
				else if (ctx.WasKeyPressed(KeyCodes::PageDown) || ctx.WasKeyPressed(KeyCodes::Space))
					scrollY += page;
				else if (ctx.WasKeyPressed(KeyCodes::PageUp))
					scrollY -= page;
				else if (ctx.WasKeyPressed(KeyCodes::Home))
					scrollY = 0.0f;
				else if (ctx.WasKeyPressed(KeyCodes::End))
					scrollY = contentHeight;
			}
		}
		scrollY = std::max(0.0f, std::min(scrollY, std::max(0.0f, contentHeight - viewport.H)));
		ctx.Commands().push_back({ WuiDrawKind::ClipPush, viewport, theme.PanelBg });
		ctx.PushClipRect(viewport);
		if (id != 0)
		{
			char buffer[64] = {};
			std::snprintf(buffer, sizeof(buffer), "scroll=%.0f/%.0f", scrollY,
				std::max(0.0f, contentHeight - viewport.H));
			WuiAccessNode node;
			node.Id = id;
			node.Window = WuiAccessibility::Get().CurrentWindow();
			node.Panel = WuiAccessibility::Get().CurrentPanel();
			node.Kind = "scroll-area";
			node.Value = buffer;
			node.Rect = viewport;
			node.Enabled = true;
			node.Interactive = false;
			node.Focused = focused;
			WuiAccessibility::Get().Register(node);
			DrawFocusRing(ctx, viewport, id, theme);
		}
		return true;
	}


void EndScrollArea(WuiContext& ctx){
		ctx.Commands().push_back({ WuiDrawKind::ClipPop });
		ctx.PopClipRect();
	}


bool ScrollBar(WuiContext& ctx, WuiId id, const WuiRect& rect, float contentHeight, float viewportHeight, float& scrollY, const WuiTheme& theme, bool pageButtons){
		if (rect.W <= 0.0f || rect.H <= 0.0f || viewportHeight <= 0.0f)
			return false;
		const float maxScroll = std::max(0.0f, contentHeight - viewportHeight);
		const bool enabled = maxScroll > 0.001f;
		const float before = scrollY;
		scrollY = std::max(0.0f, std::min(scrollY, maxScroll));

		const float buttonHeight = (pageButtons && rect.H >= 72.0f) ? 24.0f : 0.0f;
		const WuiRect track { rect.X, rect.Y + buttonHeight, rect.W,
			std::max(2.0f, rect.H - buttonHeight * 2.0f) };
		const float trackInner = track.H;
		const float thumbLength = enabled
			? std::min(trackInner, std::max(24.0f,
				viewportHeight * viewportHeight / std::max(viewportHeight, contentHeight)))
			: trackInner;
		const float travel = std::max(0.0f, trackInner - thumbLength);
		const float fraction = maxScroll > 0.0f ? std::max(0.0f, std::min(scrollY / maxScroll, 1.0f)) : 0.0f;
		const WuiRect thumb { track.X, track.Y + travel * fraction, track.W, thumbLength };
		const WuiRect upButton { rect.X, rect.Y, rect.W, buttonHeight };
		const WuiRect downButton { rect.X, rect.Y + rect.H - buttonHeight, rect.W, buttonHeight };
		const float page = std::max(40.0f, viewportHeight * 0.9f);

		const bool focused = ctx.Focus() == id;
		WuiScrollBarState& state = ctx.Persist<WuiScrollBarState>(id, {});
		const bool hovered = ctx.IsHovered(rect);
		const bool hoveredThumb = enabled && ctx.IsHovered(thumb);
		const glm::vec2 mouse = ctx.Input().MousePos;

		if (enabled && ctx.Input().MouseClicked[0] && hovered)
		{
			ctx.SetFocus(id);
			state.Dragging = true;
			if (hoveredThumb)
				state.GrabOffset = mouse.y - thumb.Y;
			else
			{
				state.GrabOffset = thumbLength * 0.5f;
				scrollY = travel > 0.0f
					? std::max(0.0f, std::min((mouse.y - track.Y - state.GrabOffset) / travel, 1.0f)) * maxScroll
					: 0.0f;
			}
		}
		if (state.Dragging)
		{
			if (ctx.Input().MouseReleased[0] || !ctx.Input().MouseDown[0])
				state.Dragging = false;
			else if (travel > 0.0f)
				scrollY = std::max(0.0f,
					std::min((mouse.y - track.Y - state.GrabOffset) / travel, 1.0f)) * maxScroll;
		}

		if (enabled && buttonHeight > 0.0f)
		{
			if (scrollY > 0.001f && ctx.IsClicked(upButton))
				scrollY = std::max(0.0f, scrollY - page);
			if (scrollY < maxScroll - 0.001f && ctx.IsClicked(downButton))
				scrollY = std::min(maxScroll, scrollY + page);
		}

		if (enabled && focused && !state.Dragging)
		{
			if (ctx.WasKeyPressed(KeyCodes::Down))
				scrollY += 40.0f;
			else if (ctx.WasKeyPressed(KeyCodes::Up))
				scrollY -= 40.0f;
			else if (ctx.WasKeyPressed(KeyCodes::PageDown) || ctx.WasKeyPressed(KeyCodes::Space))
				scrollY += page;
			else if (ctx.WasKeyPressed(KeyCodes::PageUp))
				scrollY -= page;
			else if (ctx.WasKeyPressed(KeyCodes::Home))
				scrollY = 0.0f;
			else if (ctx.WasKeyPressed(KeyCodes::End))
				scrollY = maxScroll;
		}
		scrollY = std::max(0.0f, std::min(scrollY, maxScroll));

		const auto fill = [&ctx](const WuiRect& area, const WuiColor& color)
		{
			ctx.Commands().push_back({ WuiDrawKind::Rect, area, color, 2.0f });
		};
		fill(track, theme.PanelHeader);
		if (buttonHeight > 0.0f)
		{
			const bool upActive = enabled && scrollY > 0.001f;
			const bool downActive = enabled && scrollY < maxScroll - 0.001f;
			fill(upButton, ctx.IsHovered(upButton) ? theme.ButtonHover : theme.ButtonBg);
			fill(downButton, ctx.IsHovered(downButton) ? theme.ButtonHover : theme.ButtonBg);
			ctx.Commands().push_back({ WuiDrawKind::Text, { upButton.X + 1.0f, upButton.Y + 4.0f, 0, 0 },
				upActive ? theme.Text : theme.TextDisabled, 0, 1.0f, "^", 13.0f, false });
			ctx.Commands().push_back({ WuiDrawKind::Text, { downButton.X + 1.0f, downButton.Y + 4.0f, 0, 0 },
				downActive ? theme.Text : theme.TextDisabled, 0, 1.0f, "v", 13.0f, false });
		}
		fill(thumb, enabled ? (hoveredThumb || state.Dragging ? theme.Accent : theme.BorderStrong) : theme.Border);
		DrawFocusRing(ctx, rect, id, theme);

		if (id != 0)
		{
			const float ratio = maxScroll > 0.0f ? scrollY / maxScroll : 0.0f;
			char buffer[64] = {};
			std::snprintf(buffer, sizeof(buffer), "scroll=%.0f/%.0f ratio=%.2f", scrollY, maxScroll, ratio);
			WuiAccessNode node;
			node.Id = id;
			node.Window = WuiAccessibility::Get().CurrentWindow();
			node.Panel = WuiAccessibility::Get().CurrentPanel();
			node.Kind = "scrollbar";
			node.Value = buffer;
			node.Rect = rect;
			node.Enabled = enabled;
			node.Interactive = enabled;
			node.Focused = focused;
			WuiAccessibility::Get().Register(node);
		}
		if (enabled)
			ctx.RegisterFocusable(id, rect);
		return scrollY != before;
	}


WuiRect TableCell(const WuiRect& table, const std::vector<float>& columns, size_t row, size_t column, float rowHeight){
		float x = table.X;
		for (size_t i = 0; i < column && i < columns.size(); ++i)
			x += columns[i];
		const float width = column < columns.size() ? columns[column] : table.W;
		return { x, table.Y + rowHeight * static_cast<float>(row), width, rowHeight };
	}

}
