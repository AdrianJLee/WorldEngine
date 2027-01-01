#include "World/Asset/AssetThumbnailCache.h"
#include "World/Utils/Paths.h"
#include <cctype>
#include <fstream>
#include "WuiWidgets_Internal.h"
#include "World/WUI/WuiResetField.h"
#include "World/WUI/WuiTree.h"
#include "World/WUI/WuiLocalization.h"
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


static WuiRect ResetBefore(const WuiRect& row, float right){
			const float width = std::clamp(right - row.X, 0.0f, ResetFieldWidth);
			const float height = std::clamp(row.H, 0.0f, kPropertyActionWidth);
			return { std::max(row.X, right - width), row.Y + (row.H - height) * 0.5f, width, height };
		}


static void DrawFieldPlaceholder(WuiContext& ctx, const WuiRect& field, const std::string& text,
		bool enabled, const WuiTheme& theme){
			if (text.empty())
				return;
			Wui::LabelWithTerm(ctx,
				{ field.X + kPropertyPlaceholderPadX, field.Y + (field.H - kPropertyLabelSize) * 0.5f - 1.0f },
				text, {}, enabled ? theme.TextMuted : theme.TextDisabled, kPropertyLabelSize, theme,
				std::max(0.0f, field.W - kPropertyPlaceholderPadX));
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
			const float available = std::max(0.0f, labelWidth - kPropertyLabelTextX - kPropertyFieldGutter);
			const float marker = expandable ? kPropertyExpandMarkerAdvance : 0.0f;
			const float indent = std::clamp(labelIndent, 0.0f, std::max(0.0f, available - marker - 16.0f));
			if (indent >= kPropertyIndentStep)
				DrawRowIndentGuide(ctx, row, indent, theme);
			const float y = row.Y + (row.H - size) * 0.5f - 2.0f;
			float x = row.X + kPropertyLabelTextX + indent;
			float budget = available - indent;
			if (expandable)
			{
				if (budget < marker)
					return;
				Wui::Label(ctx, { x, y }, RowExpandMarker(open), color, size);
				x += marker;
				budget -= marker;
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
			return ctx.ActivateButton(id, rect, enabled);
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
		const float contentWidth = std::max(0.0f, row.W - std::max(0.0f, trailingReserve));
		const float fieldEnd = std::max(0.0f, contentWidth - kPropertyFieldGutter);
		const float fieldY = row.Y + (row.H - kPropertyFieldHeight) * 0.5f;
		// Stacked inspectors request a full-width label and put the field on the next row.
		if (labelWidth == row.W && labelWidth > 0.0f)
		{
			layout.LabelWidth = contentWidth;
			layout.Field = { row.X + contentWidth, fieldY, 0.0f, kPropertyFieldHeight };
			if (showReset)
				layout.Reset = ResetBefore(row, row.X + fieldEnd);
			return layout;
		}
		// Keep the editing surface stable through the first change, reset and undo.
		const float minWidth = kPropertyActionWidth + (showReset ? ResetFieldWidth + 1.0f : 0.0f);
		layout.LabelWidth = std::min(RowLabelWidth(row, labelWidth), std::max(0.0f, fieldEnd - minWidth));
		layout.Field = { row.X + layout.LabelWidth, fieldY, fieldEnd - layout.LabelWidth, kPropertyFieldHeight };
		if (showReset)
		{
			const auto split = SplitResetField(layout.Field);
			layout.Field = split.Field;
			layout.Reset = split.Reset;
		}
		return layout;
	}


float CollectionActionColumnWidth(){
		return kPropertyActionWidth + kPropertyActionGap;
	}


PropertyRowResult PropertyRow(WuiContext& ctx, WuiId id, const WuiRect& row, const PropertyRowDesc& desc, const WuiTheme& theme){
		PropertyRowResult result;
		const PropertyRowLayout layout = MeasurePropertyRow(row, desc.InlineValue ? row.W : desc.LabelWidth, desc.ShowReset,
			desc.TrailingReserve);
		result.FieldRect = layout.Field;
		result.ResetRect = layout.Reset;
		const bool drawReset = desc.ShowReset && desc.ResetModified;
		if (desc.FieldHeight > 0.0f)
		{
			result.FieldRect.H = desc.FieldHeight;
			result.FieldRect.Y = row.Y + (row.H - desc.FieldHeight) * 0.5f;
			if (desc.ShowReset && result.FieldRect.W > 0.0f)
			{
				result.ResetRect.H = std::min(desc.FieldHeight, 28.0f);
				result.ResetRect.Y = row.Y + (row.H - result.ResetRect.H) * 0.5f;
			}
		}
		const bool hovered = ctx.IsHovered(row);
		RowHoverBackdrop(ctx, row, hovered, desc.Enabled, theme);
		if (desc.Modified && !drawReset)
			DrawModifiedDot(ctx, row, theme);
		const float labelWidth = drawReset ? std::min(layout.LabelWidth, result.ResetRect.X - row.X)
			: layout.LabelWidth;
		if (desc.InlineValue)
		{
			const std::string text = desc.Label.empty() ? desc.InlineValueText
				: (desc.InlineValueText.empty() ? desc.Label : desc.Label + ": " + desc.InlineValueText);
			DrawRowLabel(ctx, row, text, desc.Term, false, false,
				desc.Enabled ? theme.TextMuted : theme.TextDisabled, labelWidth, theme, desc.LabelIndent);
		}
		else
		{
			DrawRowLabel(ctx, row, desc.Label, desc.Term, false, false,
				desc.Enabled ? theme.Text : theme.TextDisabled, labelWidth, theme, desc.LabelIndent);
			DrawFieldPlaceholder(ctx, result.FieldRect, desc.FieldPlaceholder, desc.Enabled, theme);
		}
		RegisterRowNode(id, desc.A11yKind, row, desc.A11yLabel.empty() ? desc.Label : desc.A11yLabel,
			desc.A11yValue, desc.A11yEnabled, desc.A11yEnabled, false, desc.Tooltip);
		if (hovered && !desc.Tooltip.empty())
			Tooltip(ctx, row, desc.Tooltip);
		if (drawReset)
		{
			result.ResetClicked = ResetFieldEnd(ctx, desc.ResetId, result.ResetRect, drawReset, desc.ResetEnabled, theme,
				desc.ResetLabel, desc.ResetTooltip, false);
		}
		return result;
	}


PropertyGroupHeaderResult PropertyGroupHeader(WuiContext& ctx, WuiId id, const WuiRect& row, const PropertyGroupHeaderDesc& desc, const WuiTheme& theme){
		PropertyGroupHeaderResult result;
		const bool drawReset = desc.ShowReset && desc.ResetModified;
		float actionReserve = 0.0f;
		if (desc.ShowRemove)
		{
			result.RemoveRect = InsideActionRect(row, 0);
			actionReserve += kPropertyActionWidth + kPropertyActionGap;
		}
		if (desc.ShowReset)
		{
			result.ResetRect = ResetBefore(row, row.X + row.W - actionReserve - kPropertyFieldGutter);
			actionReserve = row.X + row.W - result.ResetRect.X + kPropertyActionGap;
		}
		const float contentWidth = std::max(0.0f, row.W - actionReserve);
		const std::string trailing = desc.ShowReset ? EllipsizeToWidth(ctx, desc.Trailing,
			contentWidth - kPropertyLabelTextX - kPropertyExpandMarkerAdvance - kPropertyFieldGutter * 2.0f,
			theme.FontSizeSmall) : desc.Trailing;
		const float trailingWidth = trailing.empty() ? 0.0f : ctx.MeasureTextWidth(trailing, theme.FontSizeSmall);
		const float labelBudget = std::max(0.0f, contentWidth - kPropertyFieldGutter
			- (trailing.empty() ? 0.0f : trailingWidth + kPropertyActionGap));
		const float labelWidth = desc.LabelWidth > 0.0f
			? std::min(RowLabelWidth(row, desc.LabelWidth), labelBudget) : labelBudget;
		const bool focused = id != 0 && ctx.Focus() == id;
		const bool hovered = ctx.IsHovered(row);
		const WuiColor fill = hovered && desc.Enabled ? theme.HoverBg : (desc.Open ? theme.ActiveBg : theme.PanelHeader);
		ctx.Commands().push_back({ WuiDrawKind::Rect, row, fill, 2.0f });
		if (desc.Modified && !drawReset)
			DrawModifiedDot(ctx, row, theme);
		DrawRowLabel(ctx, row, desc.Label, desc.Term, desc.Open, true,
			desc.Enabled ? theme.Text : theme.TextDisabled, labelWidth, theme, desc.LabelIndent);
		if (!trailing.empty())
		{
			const float size = theme.FontSizeSmall;
			ctx.Commands().push_back({ WuiDrawKind::Text,
				{ row.X + contentWidth - kPropertyActionGap - trailingWidth, row.Y + (row.H - size) * 0.5f, 0, 0 },
				theme.TextMuted, 0, 1.0f, trailing, size, false });
		}
		const float toggleWidth = desc.ToggleWidth >= 0.0f ? std::min(desc.ToggleWidth, contentWidth) : contentWidth;
		result.Toggled = ctx.RouteTarget(id, { row.X, row.Y, toggleWidth, row.H },
			"button", WuiTargetIntent::Activate, desc.Enabled).Activated;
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
		if (drawReset)
			result.ResetClicked = ResetFieldEnd(ctx, desc.ResetId, result.ResetRect, drawReset, desc.ResetEnabled, theme,
				desc.ResetLabel, desc.ResetTooltip, false);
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
		if (desc.ShowRemove)
		{
			result.RemoveRect = desc.ActionsOutside ? OutsideActionRect(content, outsideIndex++)
				: InsideActionRect(content, insideIndex++);
		}
		if (desc.ShowAdd)
		{
			result.AddRect = desc.ActionsOutside ? OutsideActionRect(content, outsideIndex++)
				: InsideActionRect(content, insideIndex++);
		}
		const PropertyRowLayout layout = MeasurePropertyRow(content, desc.LabelWidth, desc.ShowReset,
			insideIndex * CollectionActionColumnWidth());
		const bool drawReset = desc.ShowReset && desc.ResetModified;
		const float labelWidth = drawReset ? std::min(layout.LabelWidth, layout.Reset.X - content.X)
			: layout.LabelWidth;
		result.ResetRect = layout.Reset;
		result.FieldRect = layout.Field;
		if (desc.FieldHeight > 0.0f)
		{
			result.FieldRect.H = desc.FieldHeight;
			result.FieldRect.Y = content.Y + (content.H - desc.FieldHeight) * 0.5f;
			if (desc.ShowReset && result.FieldRect.W > 0.0f)
			{
				result.ResetRect.H = std::min(desc.FieldHeight, 28.0f);
				result.ResetRect.Y = content.Y + (content.H - result.ResetRect.H) * 0.5f;
			}
		}
		const bool hovered = ctx.IsHovered(content);
		RowHoverBackdrop(ctx, content, hovered, desc.Enabled, theme);
		if (desc.Modified && !drawReset)
			DrawModifiedDot(ctx, content, theme);
		DrawRowLabel(ctx, content, desc.Label, desc.Term, false, false,
			desc.Enabled ? theme.Text : theme.TextDisabled, labelWidth, theme, desc.LabelIndent);
		DrawFieldPlaceholder(ctx, result.FieldRect, desc.FieldPlaceholder, desc.Enabled, theme);
		RegisterRowNode(id, desc.A11yKind, content, desc.A11yLabel.empty() ? desc.Label : desc.A11yLabel,
			desc.A11yValue, desc.A11yEnabled, desc.A11yEnabled, false, desc.Tooltip);
		if (hovered && !desc.Tooltip.empty())
			Tooltip(ctx, content, desc.Tooltip);
		if (drawReset)
			result.ResetClicked = ResetFieldEnd(ctx, desc.ResetId, result.ResetRect, drawReset, desc.ResetEnabled, theme,
				desc.ResetLabel, desc.ResetTooltip, false);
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
		const std::string localizedLabel = LocalizeLiteral(label);
		const bool truncated = DrawControlLabel(ctx, rect, localizedLabel,
			enabled ? (danger && hovered ? theme.Danger : theme.Text) : theme.TextDisabled,
			kPropertyLabelSize, theme.Pad, false, false, -1.0f);
		const std::string tip = ControlTooltip(ctx, rect, localizedLabel, truncated, tooltip);
		RegisterAccessNode(id, "button", rect, localizedLabel, tooltip.empty() ? tooltip : tip,
			enabled, enabled, focused, tip, true);
		if (enabled)
			ctx.RegisterFocusable(id, rect);
		DrawFocusRing(ctx, rect, id, theme);
		if (hovered)
			ctx.SetCursor(WuiCursor::Hand);
		return ctx.ActivateButton(id, rect, enabled);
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
		return ctx.ActivateButton(id, rect, enabled);
	}

namespace WuiWidgetsDetail
{
bool TextFieldCore(WuiContext& ctx, WuiId id, const WuiRect& rect, std::string& buffer, const WuiTheme& theme, bool* cancelledOut, const std::string& error, const TextFieldA11y* a11y, bool activationKey){
			ctx.RegisterFocusable(id, rect);
			WuiEditState& state = ctx.Persist<WuiEditState>(id, {});
			constexpr float kTextInsetX = 6.0f;
			constexpr float kTextFontSize = 15.0f;
			const float visibleWidth = std::max(8.0f, rect.W - kTextInsetX * 2.0f);
			const float fullWidthBefore = ctx.MeasureTextWidth(buffer, kTextFontSize);
			const float maxScrollBefore = std::max(0.0f, fullWidthBefore - visibleWidth);
			const float prevScrollX = state.WasFocused
				? std::clamp(state.ScrollX, 0.0f, maxScrollBefore)
				: 0.0f;
			const float prevOriginX = ComputeTextBoxOriginX(ctx, buffer, rect.X + kTextInsetX, visibleWidth,
				kTextFontSize, prevScrollX, false);
			const auto gesture = ctx.RouteTarget(id, rect, "text-field", WuiTargetIntent::Text);
			const bool clickedInField = gesture.Pressed;
			if (clickedInField)
				ctx.SetFocus(id);
			{
				WuiTargetPointerScope pointer(ctx, gesture);
				HandleTextBoxMouse(ctx, rect, prevOriginX, kTextFontSize, false, buffer,
					state.Cursor, state.SelStart, state.SelEnd, state.DragAnchor, state.MouseSelecting,
					state.WasFocused);
			}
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
				state.DragAnchor = -1;
				state.MouseSelecting = false;
			}
			bool submitted = false;
			if (focused)
			{
				// A press, text and Enter can arrive together before the first
				// paint. Claim the keyboard before EditUpdate can end the edit.
				ctx.SetTextInputActive(true, /*releaseOnTab=*/true);
				bool cancelled = false;
				if (!activationKey && EditUpdate(ctx, buffer, state.Cursor, state.SelStart, state.SelEnd, submitted, cancelled))
					ctx.SetFocus(0);
				else if (!ctx.IsPointerClickConsumed() && ctx.Input().MouseClicked[0] && !ctx.IsHovered(rect))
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
			const bool stillFocused = focused && ctx.Focus() == id;
			std::string accessValue = error.empty() ? buffer : (buffer + " error=" + error);
			if (accessValue.empty() && a11y)
				accessValue = a11y->Placeholder;
			RegisterAccessNode(id, "text-field", rect, a11y ? a11y->Label : std::string(),
				accessValue, true, true, stillFocused);
			if (!stillFocused)
			{
				state.SelStart = -1;
				state.SelEnd = -1;
				state.DragAnchor = -1;
				state.MouseSelecting = false;
			}
			state.WasFocused = stillFocused;
			state.ScrollX = UpdateTextBoxScrollX(ctx, buffer, visibleWidth, kTextFontSize,
				prevScrollX, state.Cursor, stillFocused, false);
			const bool hasSelection = stillFocused && state.SelStart >= 0 && state.SelEnd > state.SelStart;
			const std::string text = buffer;
			const float drawOriginX = ComputeTextBoxOriginX(ctx, text, rect.X + kTextInsetX, visibleWidth,
				kTextFontSize, state.ScrollX, false);
			WuiDrawCommand command { WuiDrawKind::Text, { drawOriginX,
				rect.Y + (rect.H - kTextFontSize) * 0.5f, 0, 0 }, theme.Text, 0, 1.0f, text, kTextFontSize, false };
			if (hasSelection)
			{
				command.TextSelStart = static_cast<int>(Utf8Offset(buffer, state.SelStart));
				command.TextSelEnd = static_cast<int>(Utf8Offset(buffer, state.SelEnd));
			}
			else if (stillFocused)
				command.TextCursorByte = static_cast<int>(Utf8Offset(buffer, state.Cursor));
			ctx.Commands().push_back({ WuiDrawKind::Rect, rect, theme.ButtonBg, 3.0f });
			ctx.Commands().push_back({ WuiDrawKind::RectOutline, rect,
				error.empty() ? (stillFocused ? theme.Accent : theme.Border) : theme.Danger, 3.0f, stillFocused ? 1.5f : 1.0f });
			{
				const float clipLeft = std::max(rect.X, rect.X + kTextInsetX - 1.0f);
				const float clipRight = std::min(rect.X + rect.W, rect.X + rect.W - kTextInsetX + 1.0f);
				const WuiRect clipRect { clipLeft, rect.Y, std::max(0.0f, clipRight - clipLeft), rect.H };
				Wui::ClipScope textClip(ctx, clipRect);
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
		boundaries.reserve(text.size() + 1);
		for (size_t index = 0; index < text.size(); ++index)
			if ((static_cast<unsigned char>(text[index]) & 0xC0) != 0x80)
				boundaries.push_back(index);
		const size_t n = boundaries.size();
		if (n <= 2)
			return dots;
		boundaries.push_back(text.size());
		std::string best = dots;
		for (size_t totalKeep = n - 1; totalKeep >= 2; --totalKeep)
		{
			size_t headCount = totalKeep / 2;
			size_t tailCount = totalKeep - headCount;
			if (headCount == 0) { headCount = 1; tailCount = totalKeep - 1; }
			if (tailCount == 0) { tailCount = 1; headCount = totalKeep - 1; }
			std::string candidate(text.substr(0, boundaries[headCount]));
			candidate += dots;
			candidate.append(text.substr(boundaries[n - tailCount]));
			if (ctx.MeasureTextWidth(candidate, fontSize) <= width)
			{
				best = std::move(candidate);
				break;
			}
		}
		return best;
	}


namespace WuiWidgetsDetail
{
	// An option can commit in the middle of painting the list. Retire only
	// this popup's work, so a partial list cannot survive into the next pick.
	class WuiComboPopupScope
	{
	public:
		WuiComboPopupScope(WuiContext& ctx, WuiId id)
			: m_Context(ctx), m_Id(id), m_Popup(ctx), m_Commands(ctx.Commands().size()),
			  m_Focusables(ctx.m_Focusables.size()), m_Nodes(ctx.m_Tree->Candidate.Nodes.size()),
			  m_Access(ctx.m_Tree->Candidate.AccessBindings.size()) {}

		~WuiComboPopupScope()
		{
			if (m_Context.IsPopupOpen(m_Id)) return;
			m_Context.Commands().resize(m_Commands);
			m_Context.m_Focusables.resize(m_Focusables);
			m_Context.SetTooltip({});
			auto& frame = m_Context.m_Tree->Candidate;
			for (size_t i = m_Nodes; i < frame.Nodes.size(); ++i)
				frame.Nodes[i].HitRect = {};
			for (size_t i = m_Access; i < frame.AccessBindings.size(); ++i)
				frame.Access[i].Visible = frame.Access[i].Interactive = false;
		}

	private:
		WuiContext& m_Context;
		WuiId m_Id;
		WuiDeferredPopupScope m_Popup;
		size_t m_Commands, m_Focusables, m_Nodes, m_Access;
	};
}

namespace
{
	struct AssetIconSpec
	{
		const char* Tag = nullptr;
		WuiColor Color {};
	};

	std::string_view StripAssetDisplaySuffix(std::string_view raw)
	{
		if (raw.size() >= 4 && raw.back() == ')')
		{
			const size_t open = raw.rfind(" (");
			if (open != std::string_view::npos && open > 0)
				return raw.substr(0, open);
		}
		return raw;
	}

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
			static std::unordered_map<std::string, WuiColor> s_MiniMatColorCache;
			WuiColor ballCol = spec.Color;
			if (const auto cached = s_MiniMatColorCache.find(pathStr); cached != s_MiniMatColorCache.end())
			{
				ballCol = cached->second;
			}
			else
			{
				std::filesystem::path fullPath = Paths::AssetRoot() / pathStr;
				if ((pathStr.rfind("engine/", 0) == 0 || pathStr.rfind("Engine/", 0) == 0)
					&& !Paths::EngineContentRoot().empty())
				{
					fullPath = Paths::EngineContentRoot() / pathStr.substr(7);
				}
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
				s_MiniMatColorCache.emplace(pathStr, ballCol);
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

	std::string EllipsizeTailToWidth(const WuiContext& ctx, std::string_view text, float width, float fontSize)
	{
		if (text.empty() || width <= 0.0f) return {};
		if (ctx.MeasureTextWidth(text, fontSize) <= width) return std::string(text);
		const std::string dots = "…";
		std::vector<size_t> b;
		b.reserve(text.size() + 1);
		for (size_t i = 0; i < text.size(); ++i)
			if ((static_cast<unsigned char>(text[i]) & 0xC0) != 0x80) b.push_back(i);
		b.push_back(text.size());
		size_t lo = 0, hi = b.size() - 1;
		std::string best = dots;
		while (lo <= hi)
		{
			const size_t mid = lo + (hi - lo) / 2;
			std::string cand(text.substr(0, b[mid]));
			cand += dots;
			if (ctx.MeasureTextWidth(cand, fontSize) <= width) { best = std::move(cand); lo = mid + 1; }
			else { if (mid == 0) break; hi = mid - 1; }
		}
		return best;
	}

	std::string EllipsizeLeadingToWidth(const WuiContext& ctx, std::string_view text, float width, float fontSize)
	{
		if (text.empty() || width <= 0.0f) return {};
		if (ctx.MeasureTextWidth(text, fontSize) <= width) return std::string(text);
		const std::string dots = "…";
		std::vector<size_t> b;
		b.reserve(text.size() + 1);
		for (size_t i = 0; i < text.size(); ++i)
			if ((static_cast<unsigned char>(text[i]) & 0xC0) != 0x80) b.push_back(i);
		const size_t n = b.size();
		b.push_back(text.size());
		size_t lo = 0, hi = n;
		std::string best = dots;
		while (lo <= hi)
		{
			const size_t mid = lo + (hi - lo) / 2;
			std::string cand = dots;
			cand.append(text.substr(b[mid]));
			if (ctx.MeasureTextWidth(cand, fontSize) <= width) { best = std::move(cand); if (mid == 0) break; hi = mid - 1; }
			else { lo = mid + 1; }
		}
		return best;
	}

	bool SplitAssetDisplayPath(std::string_view raw, std::string& outName, std::string& outDir)
	{
		outName.clear();
		outDir.clear();
		if (raw.empty() || raw.front() == '(') return false;
		// A slash in a label (R/G, On/Off, m/s) is not evidence of a file.
		// Look for an extension on the path itself, before any source hint.
		const auto path = StripAssetDisplaySuffix(raw);
		const size_t slash = path.find_last_of("/\\");
		const size_t dot = path.find_last_of('.');
		if (dot == std::string_view::npos || dot + 1 == path.size()
			|| (slash != std::string_view::npos && dot <= slash + 1)) return false;
		if (slash == std::string_view::npos)
		{
			std::string ext(path.substr(dot));
			std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			const bool hasExt = (ext == ".wmodel" || ext == ".wmat" || ext == ".wtex" || ext == ".wclip"
				|| ext == ".wanimgraph" || ext == ".wskeleton" || ext == ".wsound" || ext == ".wprefab"
				|| ext == ".wlevel" || ext == ".weqs" || ext == ".wbt" || ext == ".wbb"
				|| ext == ".wcurve" || ext == ".wvfx" || ext == ".wvfxmod" || ext == ".watlas"
				|| ext == ".wtilemap" || ext == ".wruletile" || ext == ".wphysmat" || ext == ".wfoliage"
				|| ext == ".wpcg" || ext == ".wui" || ext == ".wanim" || ext == ".slang"
				|| ext == ".lua" || ext == ".luau" || ext == ".png" || ext == ".jpg" || ext == ".jpeg"
				|| ext == ".tga" || ext == ".bmp" || ext == ".gltf" || ext == ".glb"
				|| ext == ".wav" || ext == ".ogg" || ext == ".mp3");
			if (!hasExt) return false;
			outName = std::string(raw);
			return true;
		}
		if (!std::isalpha(static_cast<unsigned char>(path[dot + 1]))
			|| (slash > 0 && path[slash - 1] == ' ' && path[slash + 1] == ' '))
			return false;
		outDir = std::string(path.substr(0, slash));
		outName = std::string(raw.substr(slash + 1));
		return true;
	}

	std::string SelectorText(const WuiContext& ctx, const std::string& text, float width, float size)
	{
		if (width <= 0.f) return {};
		auto shown = EllipsizeMiddleToWidth(ctx, text, width, size);
		if (shown == "…" && ctx.MeasureTextWidth(shown, size) > width) return {};
		return shown;
	}

	std::string SelectorAssetName(const WuiContext& ctx, const std::string& name, float width, float size)
	{
		// An import source is a secondary hint. Keep the asset extension
		// visible before spending space on the parenthesized source name.
		const auto asset = StripAssetDisplaySuffix(name);
		if (asset.size() == name.size()) return SelectorText(ctx, name, width, size);
		if (ctx.MeasureTextWidth(name, size) <= width) return name;
		const std::string primary(asset);
		const std::string collapsed = primary + " (…)";
		if (ctx.MeasureTextWidth(collapsed, size) <= width) return collapsed;
		const std::string marked = primary + "…";
		if (ctx.MeasureTextWidth(marked, size) <= width) return marked;
		return SelectorText(ctx, primary, width, size);
	}

	void DrawComboOptionText(WuiContext& ctx, const WuiRect& textRect, const std::string& rawOption,
		const std::string& localizedOption, const WuiTheme& theme, bool isSelected)
	{
		std::string fileName, folderPath;
		if (!SplitAssetDisplayPath(rawOption, fileName, folderPath))
		{
			ctx.Commands().push_back({ WuiDrawKind::Text, { textRect.X, textRect.Y + 3.0f, 0, 0 },
				isSelected ? theme.TextBright : theme.Text, 0, 1.0f,
				SelectorText(ctx, localizedOption, textRect.W, 15.0f), 15.0f, isSelected });
			return;
		}
		const float nameFont = 14.0f, dirFont = 12.0f;
		const float nameW = ctx.MeasureTextWidth(fileName, nameFont);
		if (folderPath.empty() || textRect.W < 110.0f)
		{
			ctx.Commands().push_back({ WuiDrawKind::Text, { textRect.X, textRect.Y + (textRect.H - nameFont) * 0.5f, 0, 0 },
				isSelected ? theme.TextBright : theme.Text, 0, 1.0f,
				SelectorAssetName(ctx, fileName, textRect.W, nameFont), nameFont, isSelected });
			return;
		}
		const float gap = 12.0f;
		const float dirW = ctx.MeasureTextWidth(folderPath, dirFont);
		float nameBudget = (nameW + gap + 48.0f <= textRect.W)
			? std::min(nameW, textRect.W - gap - std::min(dirW, std::max(48.0f, textRect.W * 0.45f)))
			: std::max(60.0f, textRect.W * 0.62f);
		const std::string drawnName = SelectorAssetName(ctx, fileName, nameBudget, nameFont);
		const float actualNameW = ctx.MeasureTextWidth(drawnName, nameFont);
		ctx.Commands().push_back({ WuiDrawKind::Text, { textRect.X, textRect.Y + (textRect.H - nameFont) * 0.5f, 0, 0 },
			isSelected ? theme.TextBright : theme.Text, 0, 1.0f, drawnName, nameFont, isSelected });
		const float dirBudget = textRect.W - actualNameW - gap;
		if (dirBudget >= 28.0f)
		{
			const std::string drawnDir = EllipsizeLeadingToWidth(ctx, folderPath, dirBudget, dirFont);
			const float drawnDirW = ctx.MeasureTextWidth(drawnDir, dirFont);
			const float dirX = std::max(textRect.X + actualNameW + gap, textRect.X + textRect.W - drawnDirW);
			ctx.Commands().push_back({ WuiDrawKind::Text, { dirX, textRect.Y + (textRect.H - dirFont) * 0.5f, 0, 0 },
				theme.TextMuted, 0, 1.0f, drawnDir, dirFont, false });
		}
	}

	float ComputeDropdownWidth(const WuiContext& ctx, const std::vector<std::string>& options,
		bool renderAssetIcons, bool hasLocate, bool hasScrollbar, bool searchable)
	{
		// A long form column must not stretch a two-item list. Conversely a
		// compact trigger can still open a usable search field and path list.
		float maxRowW = searchable ? 240.f : 160.f;
		const size_t limit = std::min<size_t>(options.size(), 256);
		for (size_t i = 0; i < limit; ++i)
		{
			std::string name, dir;
			float w = 0.0f;
			if (SplitAssetDisplayPath(options[i], name, dir))
			{
				w = ctx.MeasureTextWidth(name, 14.0f);
				if (!dir.empty()) w += 14.0f + ctx.MeasureTextWidth(dir, 12.0f);
			}
			else
			{
				w = ctx.MeasureTextWidth(LocalizeLiteral(options[i]), 15.0f);
			}
			const float extra = (renderAssetIcons ? 28.0f : 14.0f) + (hasLocate ? 20.0f : 0.0f) + (hasScrollbar ? 10.0f : 0.0f) + 12.0f;
			maxRowW = std::max(maxRowW, w + extra);
		}
		return std::min(maxRowW, 560.f);
	}

	struct ComboPopupLayout
	{
		WuiRect Panel;
		size_t Capacity;
	};

	ComboPopupLayout LayoutComboPopup(const WuiContext& ctx, const WuiRect& rect,
		const std::vector<std::string>& options, float rowH, bool icons, bool locate, bool searchable)
	{
		// Reserve the search results region before editing. Filtering must not
		// move the search field under the pointer or delay matches by one frame.
		const glm::vec2 vp = ctx.ViewportSize();
		const float above = rect.Y - 6.0f;
		const float below = vp.y - rect.Y - rect.H - 6.0f;
		size_t capacity = std::min<size_t>(options.size(), 10);
		const auto height = [&] {
			const float rows = rowH * static_cast<float>(capacity);
			if (!searchable) return std::max(28.0f, rows + 8.0f);
			return 36.0f + rows + ((options.size() > capacity || options.empty()) ? 20.0f : 0.0f);
		};
		while (capacity > 1 && height() > std::max(above, below)) --capacity;
		const float h = std::min(height(), vp.y - 8.f);
		const float w = std::min(vp.x - 8.f, ComputeDropdownWidth(ctx, options, icons, locate,
			options.size() > capacity, searchable));
		// The last resort is to overlap the trigger and omit the optional
		// count. Never expose a cropped row as a selectable target.
		const float minH = (searchable ? 36.f : 8.f) + (options.empty() ? 20.f : rowH);
		if (w < 32.f || h < minH) return {};
		const float x = std::clamp(rect.X, 4.0f, std::max(4.0f, vp.x - w - 4.0f));
		float y = below < h && above > below ? rect.Y - h - 2.0f : rect.Y + rect.H + 2.0f;
		y = std::clamp(y, 4.0f, std::max(4.0f, vp.y - h - 4.0f));
		return { { x, y, w, h }, capacity };
	}

	bool DrawComboTriggerCommon(WuiContext& ctx, WuiId id, const WuiRect& rect, const std::vector<std::string>& options,
		int selected, const WuiTheme& theme, const std::string& displayText, bool showAssetIcons,
		bool isSearchable, bool& outRenderAssetIcons, bool& outHasAssetPaths, bool& triggerPressed)
	{
		const std::string current = (selected >= 0 && selected < static_cast<int>(options.size())) ? options[selected] : std::string();
		const bool open = ctx.IsPopupOpen(id);
		const bool hovered = ctx.IsHovered(rect);
		ctx.Commands().push_back({ WuiDrawKind::Rect, rect, (hovered || open) ? theme.ButtonHover : theme.ButtonBg, 3.0f });
		ctx.Commands().push_back({ WuiDrawKind::RectOutline, rect, open ? theme.Accent : theme.Border, 3.0f, 1.0f });

		const std::string rawTrigger = displayText.empty() ? current : displayText;
		const std::string triggerText = LocalizeLiteral(rawTrigger);
		outRenderAssetIcons = showAssetIcons;
		outHasAssetPaths = false;
		for (const auto& opt : options)
		{
			std::string n, d;
			if (SplitAssetDisplayPath(opt, n, d)) outHasAssetPaths = true;
			if (!outRenderAssetIcons && GetAssetIconSpec(opt, theme).Tag != nullptr) outRenderAssetIcons = true;
			if (outHasAssetPaths && outRenderAssetIcons) break;
		}
		if (!outRenderAssetIcons && GetAssetIconSpec(rawTrigger, theme).Tag != nullptr) outRenderAssetIcons = true;

		const float rightInset = isSearchable ? 22.0f : 16.0f;
		const float locateX = isSearchable ? (rect.X + rect.W - 36.0f) : (rect.X + rect.W - 30.0f);
		std::string cleanName, cleanDir;
		const std::string_view strippedCurrent = StripAssetDisplaySuffix(current);
		const bool currentLooksAsset = SplitAssetDisplayPath(strippedCurrent, cleanName, cleanDir)
			|| GetAssetIconSpec(strippedCurrent, theme).Tag != nullptr;
		const bool hasLocateBtn = rect.W >= 72.f && rect.H >= 16.f && currentLooksAsset && !current.empty() && current != "(none)";
		const float locateBtnW = hasLocateBtn ? 18.0f : 0.0f;
		const float triggerW = hasLocateBtn ? std::max(0.0f, locateX - rect.X) : rect.W;
		triggerPressed = ctx.RouteTarget(id, { rect.X, rect.Y, triggerW, rect.H },
			isSearchable ? "search-combo" : "combo", WuiTargetIntent::Press).Pressed;
		if (hasLocateBtn)
			triggerPressed |= ctx.RouteTarget(DerivedChildId(id, ".arrow.", 0),
				{ locateX + 16.0f, rect.Y, rect.X + rect.W - locateX - 16.0f, rect.H },
				"combo-arrow", WuiTargetIntent::Press).Pressed;
		float textOffset = isSearchable ? 7.0f : 6.0f;
		// The text takes priority over a decorative thumbnail. A narrow
		// trigger must still leave room for both ends of an elided name.
		constexpr float iconInset = 24.f;
		const bool roomForIcon = outRenderAssetIcons && rect.H >= 16.f &&
			rect.W - rightInset - locateBtnW - iconInset >= ctx.MeasureTextWidth("M…M", 15.f);
		if (roomForIcon)
		{
			const std::string& iconPath = current.empty() ? rawTrigger : current;
			const AssetIconSpec spec = GetAssetIconSpec(iconPath, theme);
			if (spec.Tag)
			{
				constexpr float thumbSize = 16.0f;
				DrawAssetMiniThumbnail(ctx, { rect.X + 4.0f, rect.Y + (rect.H - thumbSize) * 0.5f, thumbSize, thumbSize },
					iconPath, spec, theme);
				textOffset = iconInset;
			}
		}
		const float valueBudget = std::max(0.f, rect.W - rightInset - locateBtnW - textOffset);
		std::string fName, fDir;
		const bool assetLabel = SplitAssetDisplayPath(rawTrigger, fName, fDir);
		const std::string& shortName = assetLabel ? fName : triggerText;
		const std::string shownTrigger = assetLabel ? SelectorAssetName(ctx, shortName, valueBudget, 15.f)
			: SelectorText(ctx, shortName, valueBudget, 15.f);
		if (valueBudget > 0.f && rect.H >= 15.f)
			ctx.Commands().push_back({ WuiDrawKind::Text, { rect.X + textOffset, rect.Y + (rect.H - 15.0f) * 0.5f, 0, 0 },
				theme.Text, 0, 1.0f, shownTrigger, 15.0f, false });

		bool locateClicked = false;
		if (!open && !triggerPressed && hovered && (currentLooksAsset || shortName != shownTrigger || !fDir.empty()))
			Tooltip(ctx, rect, currentLooksAsset ? current : triggerText);
		if (hasLocateBtn)
		{
			const WuiRect locateRect { locateX, rect.Y + (rect.H - 16.0f) * 0.5f, 16.0f, 16.0f };
			const bool locHover = ctx.IsHovered(locateRect);
			if (locHover) { ctx.Commands().push_back({ WuiDrawKind::Rect, locateRect, theme.HoverBg, 2.0f }); ctx.SetCursor(WuiCursor::Hand); }
			const float lcx = locateRect.X + 6.0f, lcy = locateRect.Y + 6.0f, lr = 3.2f;
			const WuiColor iconCol = locHover ? theme.Accent : theme.TextMuted;
			ctx.Commands().push_back({ WuiDrawKind::RectOutline, { lcx - lr, lcy - lr, lr * 2.0f, lr * 2.0f }, iconCol, lr, 1.2f });
			LineSegment(ctx, { lcx + 2.2f, lcy + 2.2f }, { locateRect.X + 13.5f, locateRect.Y + 13.5f }, iconCol, 1.4f);
			const auto locateId = DerivedChildId(id, ".locate.", 0);
			const auto locateTip = LocalizeLiteral("Locate in Content Browser");
			RegisterAccessNode(locateId, "button", locateRect, locateTip, current, true, true, false, locateTip);
			if (!open && locHover) Tooltip(ctx, locateRect, locateTip);
			const auto locate = ctx.RouteTarget(locateId, locateRect,
				"locate", WuiTargetIntent::Press, true, HashId(current.c_str()));
			if (locate.Pressed) { locateClicked = true; LocateAssetWithHook(StripAssetDisplaySuffix(current)); ctx.ConsumePointerClick(); }
		}
		if (isSearchable && rect.W >= 20.f && rect.H >= 15.f)
		{
			ctx.Commands().push_back({ WuiDrawKind::Text, { rect.X + rect.W - 18.0f, rect.Y + (rect.H - 15.0f) * 0.5f, 0, 0 },
				theme.TextMuted, 0, 1.0f, open ? "^" : "v", 14.0f, false });
		}
		else if (rect.W >= 14.f && rect.H >= 8.f)
		{
			const float cx = rect.X + rect.W - 12.0f, cy = rect.Y + rect.H * 0.5f - 3.0f;
			ctx.Commands().push_back({ WuiDrawKind::Rect, { cx, cy, 7.0f, 1.5f }, theme.TextMuted, 1.0f });
			ctx.Commands().push_back({ WuiDrawKind::Rect, { cx + 1.5f, cy + 3.0f, 4.0f, 1.5f }, theme.TextMuted, 1.0f });
		}
		DrawFocusRing(ctx, rect, id, theme);
		return locateClicked;
	}

	// Keep the uncommitted keyboard choice separate from the bound selection.
	// The search edit retains keyboard focus while the highlight moves.
	int ComboCursor(WuiContext& ctx, WuiId id, bool reset, bool focused, int initial,
		size_t count, size_t visible, float rowH, float& scroll)
	{
		auto& cursor = ctx.Persist<int>(id ^ 0x5A21u, -1);
		if (reset || cursor >= static_cast<int>(count)) cursor = -1;
		const int delta = focused ? int(ctx.WasKeyTriggered(KeyCodes::Down)) - int(ctx.WasKeyTriggered(KeyCodes::Up)) : 0;
		if (!delta || !count || !visible) return cursor;
		if (cursor < 0) cursor = initial;
		if (cursor < 0 || cursor >= static_cast<int>(count))
			cursor = delta > 0 ? 0 : static_cast<int>(count) - 1;
		else cursor = std::clamp(cursor + delta, 0, static_cast<int>(count) - 1);
		const float rowY = static_cast<float>(cursor) * rowH;
		scroll = std::clamp(scroll, std::max(0.f, rowY - static_cast<float>(visible - 1) * rowH), rowY);
		return cursor;
	}

	bool DrawComboPopupList(WuiContext& ctx, WuiId id, const WuiRect& panel, const WuiRect& listRect,
		const std::vector<std::string>& options, const std::vector<int>& matches, int& selected,
		float rowH, size_t visible, float& scroll, bool renderAssetIcons, int cursor,
		bool registerItemA11y, const WuiTheme& theme)
	{
		bool changed = false;
		const bool scrollable = matches.size() > visible;
		const float maxScroll = std::max(0.0f, rowH * static_cast<float>(matches.size()) - rowH * static_cast<float>(visible));
		scroll = std::clamp(scroll, 0.0f, maxScroll);
		if (scrollable && ctx.IsHovered(panel) && ctx.Input().Wheel != 0.0f)
			scroll = std::clamp(scroll - ctx.Input().Wheel * rowH * 2.0f, 0.0f, maxScroll);

		const size_t first = static_cast<size_t>(scroll / rowH);
		ctx.Commands().push_back({ WuiDrawKind::ClipPush, listRect });
		ctx.PushClipRect(listRect);
		for (size_t row = 0; row < visible; ++row)
		{
			const size_t matchIndex = first + row;
			if (matchIndex >= matches.size()) break;
			const int optionIndex = matches[matchIndex];
			const WuiRect item { listRect.X, listRect.Y + rowH * static_cast<float>(row), listRect.W, rowH };
			const std::string localizedOption = LocalizeLiteral(options[optionIndex]);
			const bool isSelected = (selected == optionIndex);
			const bool highlighted = static_cast<int>(matchIndex) == cursor;
			RegisterAccessNode(ComboOptionId(id, static_cast<size_t>(optionIndex)), "combo-option", item,
				options[optionIndex], isSelected ? "true" : "false");
			if (registerItemA11y)
			{
				const std::string itemKey = "combo-item:" + std::to_string(id) + ":" + std::to_string(optionIndex);
				RegisterAccessNode(HashId(itemKey.c_str()), "combo-item", item, options[optionIndex], std::string());
			}
			const bool rowHover = ctx.IsHovered(item);
			if (rowHover) { ctx.Commands().push_back({ WuiDrawKind::Rect, item, theme.ButtonHover, 2.0f }); ctx.SetCursor(WuiCursor::Hand); }
			else if (isSelected)
			{
				WuiColor selCol = theme.Accent; selCol.A = 0.22f;
				ctx.Commands().push_back({ WuiDrawKind::Rect, item, selCol, 2.0f });
			}
			if (highlighted) ctx.Commands().push_back({ WuiDrawKind::RectOutline, item, theme.FocusRing, 2.f, 1.f });
			float itemTextOffset = 6.0f;
			std::string optName, optDir;
			const bool isAssetOpt = SplitAssetDisplayPath(options[optionIndex], optName, optDir);
			std::string cleanOptName, cleanOptDir;
			const std::string_view strippedOpt = StripAssetDisplaySuffix(options[optionIndex]);
			const bool optLooksAsset = isAssetOpt || SplitAssetDisplayPath(strippedOpt, cleanOptName, cleanOptDir)
				|| GetAssetIconSpec(strippedOpt, theme).Tag != nullptr;
			const bool itemCanLocate = item.W >= 72.f && optLooksAsset && !options[optionIndex].empty() && options[optionIndex] != "(none)";
			const float itemLocateW = itemCanLocate ? 18.0f : 0.0f;
			if (renderAssetIcons && item.W >= 64.f)
			{
				const AssetIconSpec spec = GetAssetIconSpec(options[optionIndex], theme);
				if (spec.Tag)
				{
					constexpr float thumbSize = 16.0f;
					DrawAssetMiniThumbnail(ctx, { item.X + 4.0f, item.Y + (item.H - thumbSize) * 0.5f, thumbSize, thumbSize },
						options[optionIndex], spec, theme);
					itemTextOffset = thumbSize + 8.0f;
				}
			}
			const WuiRect textRect { item.X + itemTextOffset, item.Y,
				std::max(0.f, item.W - itemTextOffset - 6.0f - itemLocateW), item.H };
			DrawComboOptionText(ctx, textRect, options[optionIndex], localizedOption, theme, isSelected);
			if (rowHover && (isAssetOpt || ctx.MeasureTextWidth(localizedOption, 15.f) > textRect.W))
				Tooltip(ctx, item, isAssetOpt ? options[optionIndex] : localizedOption);
			const auto option = ctx.RouteTarget(ComboOptionId(id, static_cast<size_t>(optionIndex)), item,
				"combo-option", WuiTargetIntent::Activate, true, HashId(options[optionIndex].c_str()));
			bool locHovered = false;
			if (itemCanLocate && rowHover)
			{
				const WuiRect locRect { item.X + item.W - 18.0f, item.Y + (item.H - 16.0f) * 0.5f, 16.0f, 16.0f };
				locHovered = ctx.IsHovered(locRect);
				if (locHovered) { ctx.Commands().push_back({ WuiDrawKind::Rect, locRect, theme.HoverBg, 2.0f }); ctx.SetCursor(WuiCursor::Hand); }
				const float lcx = locRect.X + 6.0f, lcy = locRect.Y + 6.0f, lr = 3.0f;
				const WuiColor iconCol = locHovered ? theme.Accent : theme.TextMuted;
				ctx.Commands().push_back({ WuiDrawKind::RectOutline, { lcx - lr, lcy - lr, lr * 2.0f, lr * 2.0f }, iconCol, lr, 1.0f });
				LineSegment(ctx, { lcx + 2.0f, lcy + 2.0f }, { locRect.X + 12.0f, locRect.Y + 12.0f }, iconCol, 1.2f);
				if (locHovered) Tooltip(ctx, locRect, LocalizeLiteral("Locate in Content Browser"));
				const auto locate = ctx.RouteTarget(DerivedChildId(id, ".locate-item.", static_cast<size_t>(optionIndex)),
					locRect, "locate", WuiTargetIntent::Press, true, HashId(options[optionIndex].c_str()));
				if (locate.Pressed) { LocateAssetWithHook(StripAssetDisplaySuffix(options[optionIndex])); ctx.ConsumePointerClick(); }
			}
			if (!locHovered && option.Activated)
			{
				selected = optionIndex;
				changed = true;
				ctx.ConsumePointerClick();
				ctx.ClosePopup(id);
				ctx.SetFocus(id);
				break;
			}
		}
		ctx.Commands().push_back({ WuiDrawKind::ClipPop });
		ctx.PopClipRect();
		if (scrollable && maxScroll > 0.0f)
		{
			const WuiRect track { panel.X + panel.W - 6.0f, listRect.Y, 3.0f, listRect.H };
			ctx.Commands().push_back({ WuiDrawKind::Rect, track, theme.TrackBg, 1.5f });
			const float thumbH = std::max(14.0f, track.H * (static_cast<float>(visible) / static_cast<float>(matches.size())));
			const float thumbY = track.Y + (track.H - thumbH) * (scroll / maxScroll);
			ctx.Commands().push_back({ WuiDrawKind::Rect, { track.X, thumbY, track.W, thumbH }, theme.BorderStrong, 1.5f });
		}
		return changed;
	}
}

bool Combo(WuiContext& ctx, WuiId id, const WuiRect& rect, const std::string& label, const std::vector<std::string>& options, int& selected, const WuiTheme& theme, const std::string& displayText, bool showAssetIcons){
		return Combo(ctx, id, rect, label, options, selected, theme, displayText, showAssetIcons, SelectorUse::Property);
	}

bool Combo(WuiContext& ctx, WuiId id, const WuiRect& bounds, const std::string& label,
	const std::vector<std::string>& options, int& selected, const WuiTheme& theme,
	const std::string& displayText, bool showAssetIcons, SelectorUse use){
		const WuiRect rect = SelectorRect(bounds, use);
		if (rect.W <= 0.f || rect.H <= 0.f)
		{
			if (ctx.IsPopupOpen(id)) ctx.ClosePopup(id);
			if (ctx.Focus() == id) ctx.SetFocus(0);
			return false;
		}
		const bool focused = ctx.Focus() == id;
		const std::string current = (selected >= 0 && selected < static_cast<int>(options.size())) ? options[selected] : std::string();
		RegisterAccessNode(id, "combo", rect, label, current, true, true, focused);
		ctx.RegisterFocusable(id, rect);
		bool renderAssetIcons = false, hasAssetPaths = false;
		bool triggerPressed = false;
		const bool locateClicked = DrawComboTriggerCommon(ctx, id, rect, options, selected, theme, displayText, showAssetIcons, false, renderAssetIcons, hasAssetPaths, triggerPressed);

		const bool open = ctx.IsPopupOpen(id);
		const bool confirm = focused && open && ctx.WasKeyPressed(KeyCodes::Enter);
		const bool keyToggle = focused && ((!open && ctx.WasKeyPressed(KeyCodes::Enter)) || ctx.WasKeyPressed(KeyCodes::Space));
		if ((!locateClicked && triggerPressed) || keyToggle)
		{
			ctx.SetFocus(id);
			if (ctx.IsPopupOpen(id))
			{
				if (triggerPressed) ctx.ConsumePointerClick();
				ctx.ClosePopup(id);
			}
			else ctx.OpenPopup(id);
		}

		bool changed = false;
		if (ctx.IsPopupOpen(id))
		{
			WuiComboPopupScope deferred(ctx, id);
			const float rowH = hasAssetPaths ? 24.0f : 22.0f;
			const auto [panel, visible] = LayoutComboPopup(ctx, rect, options, rowH,
				renderAssetIcons, renderAssetIcons || hasAssetPaths, false);
			ctx.ClosePopupsOnOutsideClick({ id }, panel);
			if (panel.W <= 0.f || ctx.WasKeyPressed(KeyCodes::Escape))
			{
				ctx.ClosePopup(id);
				ctx.SetFocus(id);
			}
			if (!ctx.IsPopupOpen(id)) return false;
			std::vector<int> allMatches(options.size());
			for (size_t i = 0; i < options.size(); ++i) allMatches[i] = static_cast<int>(i);
			const bool scrollable = options.size() > visible;
			DrawPanelSurface(ctx, panel, theme);

			float& scroll = ctx.Persist<float>(id ^ 0x5A1Du, 0.0f);
			const int cursor = ComboCursor(ctx, id, !open, focused, selected, options.size(), visible, rowH, scroll);
			if (confirm)
			{
				ctx.ClosePopup(id);
				ctx.SetFocus(id);
				if (cursor < 0 || selected == cursor) return false;
				selected = cursor;
				return true;
			}
			const WuiRect listRect { panel.X + 4.0f, panel.Y + 4.0f, panel.W - 8.0f - (scrollable ? 6.0f : 0.0f), rowH * static_cast<float>(visible) };
			changed = DrawComboPopupList(ctx, id, panel, listRect, options, allMatches, selected, rowH, visible, scroll,
				renderAssetIcons, cursor, false, theme);

			if (ctx.IsPopupOpen(id)) { ctx.PushHoverBlocker(panel); ctx.RegisterOverlayRect(panel); }
		}
		return changed;
	}


bool SearchableCombo(WuiContext& ctx, WuiId id, const WuiRect& rect, const std::string& label, const std::vector<std::string>& options, int& selected, const WuiTheme& theme, const std::string& displayText, bool showAssetIcons){
		return SearchableCombo(ctx, id, rect, label, options, selected, theme, displayText, showAssetIcons, SelectorUse::Property);
	}

bool SearchableCombo(WuiContext& ctx, WuiId id, const WuiRect& bounds, const std::string& label,
	const std::vector<std::string>& options, int& selected, const WuiTheme& theme,
	const std::string& displayText, bool showAssetIcons, SelectorUse use){
		const WuiRect rect = SelectorRect(bounds, use);
		const WuiId editId = id ^ 0x5A19u;
		if (rect.W <= 0.f || rect.H <= 0.f)
		{
			if (ctx.IsPopupOpen(id)) ctx.ClosePopup(id);
			if (ctx.Focus() == id || ctx.Focus() == editId) ctx.SetFocus(0);
			return false;
		}
		const bool focused = ctx.Focus() == id;
		const std::string current = (selected >= 0 && selected < static_cast<int>(options.size())) ? options[selected] : std::string();
		RegisterAccessNode(id, "search-combo", rect, label, current, true, true, focused);
		ctx.RegisterFocusable(id, rect);
		const WuiId filterId = id ^ 0x5A17u;
		const bool open = ctx.IsPopupOpen(id);
		bool renderAssetIcons = false, hasAssetPaths = false;
		bool triggerPressed = false;
		const bool locateClicked = DrawComboTriggerCommon(ctx, id, rect, options, selected, theme, displayText, showAssetIcons, true, renderAssetIcons, hasAssetPaths, triggerPressed);

		const bool keyToggle = focused && (ctx.WasKeyPressed(KeyCodes::Enter) || ctx.WasKeyPressed(KeyCodes::Space));
		const bool toggle = (!locateClicked && triggerPressed) || keyToggle;
		if (!toggle && !open) return false;
		if (toggle && open)
		{
			if (triggerPressed) ctx.ConsumePointerClick();
			ctx.ClosePopup(id);
			ctx.SetFocus(id);
			return false;
		}
		std::string& filter = ctx.Persist<std::string>(filterId, {});
		float& scroll = ctx.Persist<float>(id ^ 0x5A1Bu, 0.0f);
		if (!open)
		{
			filter.clear();
			scroll = 0;
			ctx.ErasePersist(editId);
			ctx.OpenPopup(id);
			ctx.SetFocus(editId);
		}

		WuiComboPopupScope deferred(ctx, id);
		const float rowH = hasAssetPaths ? 24.0f : 22.0f;
		const auto [panel, capacity] = LayoutComboPopup(ctx, rect, options, rowH,
			renderAssetIcons, renderAssetIcons || hasAssetPaths, true);
		ctx.ClosePopupsOnOutsideClick({ id }, panel);
		if (panel.W <= 0.f || ctx.WasKeyPressed(KeyCodes::Escape))
		{
			ctx.ClosePopup(id);
			ctx.SetFocus(id);
		}
		if (!ctx.IsPopupOpen(id))
		{
			if (ctx.Focus() == editId) ctx.SetFocus(0);
			return false;
		}
		DrawPanelSurface(ctx, panel, theme);
		const WuiRect searchRect { panel.X + 4.0f, panel.Y + 4.0f, panel.W - 8.0f, 22.0f };
		TextFieldA11y searchA11y;
		searchA11y.Label = label.empty() ? "Filter" : label;
		searchA11y.Placeholder = Tr("wui.combo.search_hint", "Search path or name...");
		// Snapshot-only hosts may deliver just KeyDown. Holding the key that
		// opened the popup must not immediately select the first item.
		bool& enterHeld = ctx.Persist<bool>(id ^ 0x5A1Fu, false);
		const bool enterDown = ctx.IsKeyPressed(KeyCodes::Enter);
		const bool snapshotSubmit = open && ctx.Focus() == editId && enterDown && !enterHeld && ctx.Input().Events.empty();
		enterHeld = enterDown;
		const std::string previousFilter = filter;
		const bool submitted = TextFieldCore(ctx, editId, searchRect, filter, theme, nullptr, {}, &searchA11y, keyToggle)
			|| snapshotSubmit;
		if (previousFilter != filter) scroll = 0;

		std::string needle = filter;
		std::transform(needle.begin(), needle.end(), needle.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
		std::vector<int> matches;
		matches.reserve(options.size());
		for (int i = 0; i < static_cast<int>(options.size()); ++i)
		{
			if (needle.empty()) { matches.push_back(i); continue; }
			std::string haystack = options[i];
			std::transform(haystack.begin(), haystack.end(), haystack.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			if (haystack.find(needle) != std::string::npos) matches.push_back(i);
		}

		const size_t visible = std::min(matches.size(), capacity);
		const int cursor = ComboCursor(ctx, id, !open || previousFilter != filter, ctx.Focus() == editId,
			0, matches.size(), visible, rowH, scroll);
		if (submitted)
		{
			ctx.ClosePopup(id);
			ctx.SetFocus(id);
			if (matches.empty()) return false;
			selected = matches[static_cast<size_t>(std::max(0, cursor))];
			return true;
		}
		const bool scrollable = matches.size() > visible;
		const WuiRect listRect { panel.X + 4.0f, panel.Y + 30.0f, panel.W - 8.0f - (scrollable ? 6.0f : 0.0f), rowH * static_cast<float>(visible) };
		const bool changed = DrawComboPopupList(ctx, id, panel, listRect, options, matches, selected, rowH, visible, scroll,
			renderAssetIcons, cursor, true, theme);

		if (visible < matches.size() && !changed && panel.H >= listRect.H + 56.f)
		{
			const std::string countMsg = TrFormat("wui.combo.showing_count",
				"Showing {shown} / {total} (wheel or type to filter)",
				{ { "shown", std::to_string(visible) }, { "total", std::to_string(matches.size()) } });
			ctx.Commands().push_back({ WuiDrawKind::Text, { panel.X + 6.0f, panel.Y + panel.H - 17.0f, 0, 0 },
				theme.TextMuted, 0, 1.0f, EllipsizeTailToWidth(ctx, countMsg, panel.W - 12.0f, 12.0f), 12.0f, false });
		}
		if (matches.empty())
			ctx.Commands().push_back({ WuiDrawKind::Text, { panel.X + 6.0f, panel.Y + 34.0f, 0, 0 },
				theme.TextMuted, 0, 1.0f, SelectorText(ctx, Tr("wui.combo.no_matches", "(no matches)"), panel.W - 12.f, 13.f), 13.0f, false });

		if (ctx.IsPopupOpen(id)) { ctx.PushHoverBlocker(panel); ctx.RegisterOverlayRect(panel); }
		return changed;
	}


bool TreeNode(WuiContext& ctx, WuiId id, const WuiRect& rect, const std::string& label, bool leaf, const WuiTheme& theme){
		const std::string localizedLabel = LocalizeLiteral(label);
		bool& open = ctx.Persist<bool>(id, false);
		const bool focused = ctx.Focus() == id;
		if (ctx.RouteTarget(id, rect, "tree-node", WuiTargetIntent::Activate, !leaf).Activated)
			open = !leaf && !open;
		RegisterAccessNode(id, "tree-node", rect, label, open ? "open" : "closed", true, !leaf, focused);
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
		ctx.RegisterFocusable(id, rect);
		RegisterAccessNode(id, "menu-header", rect, label, open ? "open" : "closed", true, true, ctx.Focus() == id);
		if (ctx.IsHovered(rect) || open)
			ctx.Commands().push_back({ WuiDrawKind::Rect, rect, theme.ButtonHover, 0.0f });
		if (ctx.RouteTarget(id, rect, "menu-header", WuiTargetIntent::Press).Pressed ||
			(ctx.Focus() == id && !ctx.IsTextInputActive() && (ctx.WasKeyPressed(KeyCodes::Enter) || ctx.WasKeyPressed(KeyCodes::Space))))
		{
			ctx.SetFocus(id);
			if (open)
				ctx.ClosePopup(id);
			else
			{
				ctx.CloseAllPopups();
				ctx.OpenPopup(id);
			}
		}
		ctx.Commands().push_back({ WuiDrawKind::Text, { rect.X + 8.0f, rect.Y + (rect.H - 15.0f) * 0.5f, 0, 0 }, theme.Text, 0, 1.0f, localizedLabel, 15.0f, false });
		DrawFocusRing(ctx, rect, id, theme);
		return ctx.IsPopupOpen(id);
	}


void EndMenu(WuiContext& ctx, WuiId id, const WuiRect& panel, const WuiTheme& theme){
		ctx.ClosePopupsOnOutsideClick({ id }, panel);
		if (ctx.WasKeyPressed(KeyCodes::Escape))
			ctx.ClosePopup(id);
	}


bool MenuItem(WuiContext& ctx, WuiId id, const WuiRect& rect, const std::string& label, bool enabled, const WuiTheme& theme){
		return MenuCommand(ctx, id, rect, label, theme, {}, {}, enabled);
	}


bool MenuItem(WuiContext& ctx, WuiId id, const WuiRect& rect, const std::string& label, bool checked, bool enabled, const WuiTheme& theme){
		return MenuCommand(ctx, id, rect, label, theme, checked ? "checked" : "unchecked", {}, enabled);
	}


bool BeginModal(WuiContext& ctx, WuiId id, const std::string& title, const glm::vec2& size, WuiRect* panel, const WuiTheme& theme){
		if (ctx.Modal() != id)
			return false;
		ctx.PushOverlay();
		const glm::vec2 viewport = ctx.ViewportSize();
		const WuiRect centered { (viewport.x - size.x) * 0.5f, (viewport.y - size.y) * 0.5f, size.x, size.y };
		if (panel)
			*panel = centered;
		ctx.RegisterOverlayRect(centered);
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
		const bool hoveredThumb = enabled && ctx.IsHovered(thumb);
		const glm::vec2 mouse = ctx.Input().MousePos;

		const auto gesture = ctx.RouteTarget(id, track, "scrollbar", WuiTargetIntent::Drag, enabled);
		if (gesture.Pressed)
		{
			ctx.SetFocus(id);
			state.Dragging = true;
			if (thumb.Contains(gesture.PressPosition))
				state.GrabOffset = gesture.PressPosition.y - thumb.Y;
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
			if (!gesture.Held || gesture.Cancelled)
				state.Dragging = false;
			else if (travel > 0.0f)
				scrollY = std::max(0.0f,
					std::min((mouse.y - track.Y - state.GrabOffset) / travel, 1.0f)) * maxScroll;
		}

		if (enabled && buttonHeight > 0.0f)
		{
			if (ctx.RouteTarget(DerivedChildId(id, ".page-up.", 0), upButton,
				"scroll-page", WuiTargetIntent::Press, scrollY > 0.001f).Pressed)
				scrollY = std::max(0.0f, scrollY - page);
			if (ctx.RouteTarget(DerivedChildId(id, ".page-down.", 0), downButton,
				"scroll-page", WuiTargetIntent::Press, scrollY < maxScroll - 0.001f).Pressed)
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
