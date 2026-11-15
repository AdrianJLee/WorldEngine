#include "WuiComponentRegistry_Internal.h"

namespace World::Wui
{

using namespace WuiComponentRegistryDetail;

namespace WuiComponentRegistryDetail
{


void PaintRetained(const WuiComponentDraw& draw, const WuiWidgetPtr& root, const WuiRect& rect){
			LayoutWidgetTree(root, rect);
			WuiPaintContext paint(*draw.Context);
			root->Paint(paint);
		}


WuiWidgetPtr RetainedLabel(const std::string& text, float fontSize, const WuiColor& color, bool bold ){
			auto label = std::make_shared<WuiLabel>();
			label->Text = text;
			label->FontSize = fontSize;
			label->Color = color;
			label->Bold = bold;
			return label;
		}


void ShowSeparator(const WuiComponentDraw& draw){
			WuiContext& ctx = *draw.Context;
			const Slot slot = Canvas(draw, *draw.Theme, 220.0f, 12.0f);
			const WuiId id = BeginShowcase(draw, "separator", "Separator", slot.Rect);
			(void)id;
			auto separator = std::make_shared<WuiSeparator>();
			separator->Thickness = DrivenFloat(ctx, "showcase.separator.thickness", draw, "thickness",
				1.0f, 0.5f, 6.0f) * slot.Scale;
			separator->Theme = draw.Theme;
			PaintRetained(draw, separator, slot.Rect);
		}


void ShowLabel(const WuiComponentDraw& draw){
			WuiContext& ctx = *draw.Context;
			const WuiTheme& theme = *draw.Theme;
			const Slot slot = Canvas(draw, theme, 220.0f, 20.0f);
			const WuiId id = BeginShowcase(draw, "label", "Label", slot.Rect);
			(void)id;
			auto label = std::make_shared<WuiLabel>();
			label->Text = MaybeLongText(draw, LocalizedText(draw, "text", "Player Name", "Player Name"));
			label->FontSize = DrivenFloat(ctx, "showcase.label.fontSize", draw, "fontSize", 15.0f, 8.0f, 32.0f) * slot.Scale;
			label->Bold = BoolProperty(draw, "bold", false);
			label->Color = theme.Text;
			PaintRetained(draw, label, slot.Rect);
		}


void ShowImage(const WuiComponentDraw& draw){
			WuiContext& ctx = *draw.Context;
			const WuiTheme& theme = *draw.Theme;
			const Slot slot = Canvas(draw, theme, 96.0f, 96.0f);
			const WuiId id = BeginShowcase(draw, "image", "Image", slot.Rect);
			(void)id;
			auto image = std::make_shared<WuiImage>();
			image->TextureId = static_cast<uint64_t>(DrivenInt(ctx, "showcase.image.textureId", draw, "textureId", 0, 0, 100000));
			image->Uv = { 0.0f, 0.0f, 1.0f, 1.0f };
			const glm::vec4 tint = DrivenColor(ctx, "showcase.image.tint", draw, "tint", glm::vec4 { 1.0f, 1.0f, 1.0f, 1.0f });
			image->Tint = WuiColor { tint.r, tint.g, tint.b, tint.a };
			PaintRetained(draw, image, slot.Rect);
		}


void ShowBadge(const WuiComponentDraw& draw){
			WuiContext& ctx = *draw.Context;
			const WuiTheme& theme = *draw.Theme;
			const Slot slot = Canvas(draw, theme, 168.0f, 18.0f);
			const WuiId id = BeginShowcase(draw, "badge", "Badge", slot.Rect);
			(void)id;
			const float fontSize = DrivenFloat(ctx, "showcase.badge.fontSize", draw, "fontSize",
				theme.FontSizeCaption, 8.0f, 20.0f) * slot.Scale;
			const bool bold = BoolProperty(draw, "bold", true);
			const std::string text = MaybeLongText(draw, LocalizedText(draw, "text", "Material Shader", "Shader"));
			const glm::vec4 fill = DrivenColor(ctx, "showcase.badge.fill", draw, "fill",
				glm::vec4 { theme.ActiveBg.R, theme.ActiveBg.G, theme.ActiveBg.B, theme.ActiveBg.A });
			const glm::vec4 textColor = DrivenColor(ctx, "showcase.badge.textColor", draw, "textColor",
				glm::vec4 { theme.Text.R, theme.Text.G, theme.Text.B, theme.Text.A });
			const float corner = slot.Rect.H * 0.5f;
			const float width = std::min(slot.Rect.W, 96.0f * slot.Scale);
			Badge(ctx, { slot.Rect.X, slot.Rect.Y, width, slot.Rect.H }, text,
				WuiColor { fill.r, fill.g, fill.b, fill.a },
				WuiColor { textColor.r, textColor.g, textColor.b, textColor.a }, theme, fontSize, bold, corner);
			const float accentX = slot.Rect.X + width + 8.0f * slot.Scale;
			const float accentWidth = std::min(56.0f * slot.Scale,
				std::max(0.0f, slot.Rect.X + slot.Rect.W - accentX));
			if (accentWidth > 8.0f)
				Badge(ctx, { accentX, slot.Rect.Y, accentWidth, slot.Rect.H },
					LocalizedText(draw, "accentText", "Prefab", "Prefab"),
					theme.Accent, theme.TextBright, theme, fontSize, bold, corner);
		}


void ShowIcon(const WuiComponentDraw& draw){
			WuiContext& ctx = *draw.Context;
			const WuiTheme& theme = *draw.Theme;
			const Slot slot = Canvas(draw, theme, 32.0f, 32.0f);
			const WuiId id = BeginShowcase(draw, "icon", "Icon", slot.Rect);
			(void)id;
			const uint64_t textureId = static_cast<uint64_t>(
				DrivenInt(ctx, "showcase.icon.textureId", draw, "textureId", 0, 0, 100000));
			const glm::vec4 tint = DrivenColor(ctx, "showcase.icon.tint", draw, "tint",
				glm::vec4 { 1.0f, 1.0f, 1.0f, 1.0f });
			Icon(ctx, slot.Rect, textureId, { 0.0f, 0.0f, 1.0f, 1.0f },
				WuiColor { tint.r, tint.g, tint.b, tint.a }, theme);
		}


void ShowBox(const WuiComponentDraw& draw){
			WuiContext& ctx = *draw.Context;
			const WuiTheme& theme = *draw.Theme;
			const Slot slot = Canvas(draw, theme, 240.0f, 84.0f);
			const WuiId id = BeginShowcase(draw, "box", "Box (Layout)", slot.Rect);
			(void)id;
			auto box = std::make_shared<WuiBox>();
			box->Direction = (draw.State == "row" || TrimmedLower(TextProperty(draw, "direction", "column")) == "row")
				? WuiDirection::Row
				: WuiDirection::Column;
			box->Gap = DrivenFloat(ctx, "showcase.box.gap", draw, "gap", 6.0f, 0.0f, 24.0f) * slot.Scale;
			box->AlignCross = WuiAlign::Stretch;
			box->Add(RetainedLabel(LocalizedText(draw, "first", "Header row", "Header Row"), 15.0f * slot.Scale, theme.Text));
			box->Add(RetainedLabel(MaybeLongText(draw, LocalizedText(draw, "second", "Body text", "Body")),
				14.0f * slot.Scale, theme.TextMuted));
			box->Add(RetainedLabel(LocalizedText(draw, "third", "Footer row", "Footer Row"), 13.0f * slot.Scale, theme.TextMuted));
			PaintRetained(draw, box, slot.Rect);
		}


void ShowSpacer(const WuiComponentDraw& draw){
			WuiContext& ctx = *draw.Context;
			const WuiTheme& theme = *draw.Theme;
			const Slot slot = Canvas(draw, theme, 220.0f, 20.0f);
			const WuiId id = BeginShowcase(draw, "spacer", "Spacer", slot.Rect);
			(void)id;
			auto row = std::make_shared<WuiBox>();
			row->Direction = WuiDirection::Row;
			row->AlignCross = WuiAlign::Center;
			row->Add(RetainedLabel(LocalizedText(draw, "left", "Left", "Left"), 15.0f * slot.Scale, theme.Text));
			auto spacer = std::make_shared<WuiSpacer>();
			spacer->Width = DrivenFloat(ctx, "showcase.spacer.width", draw, "width", 48.0f, 0.0f, 240.0f) * slot.Scale;
			spacer->Height = 1.0f;
			row->Add(spacer);
			row->Add(RetainedLabel(LocalizedText(draw, "right", "Right", "Right"), 15.0f * slot.Scale, theme.Text));
			PaintRetained(draw, row, slot.Rect);
		}


void ShowListRow(const WuiComponentDraw& draw){
			WuiContext& ctx = *draw.Context;
			const WuiTheme& theme = *draw.Theme;
			const Slot slot = Canvas(draw, theme, 224.0f, 72.0f);
			const WuiId id = BeginShowcase(draw, "listrow", "List Row", slot.Rect);
			bool& selectedState = BoolState(ctx, "showcase.listrow.selected", false);
			auto column = std::make_shared<WuiBox>();
			column->Direction = WuiDirection::Column;
			column->Gap = 2.0f * slot.Scale;
			column->Add(RetainedLabel(LocalizedText(draw, "root", "Assets", "Asset"), 13.0f * slot.Scale, theme.TextMuted));

			auto row = std::make_shared<WuiListRow>();
			row->SetId(id);
			row->Text = MaybeLongText(draw, LocalizedText(draw, "label", "Textures/Icon.png", "textures/Icon.png"));
			row->FontSize = 14.0f * slot.Scale;
			row->Indent = DrivenFloat(ctx, "showcase.listrow.indent", draw, "indent", 14.0f, 0.0f, 32.0f) * slot.Scale;
			if (const std::optional<bool> forced = BoolOverride(draw, "selected"))
				selectedState = *forced;
			row->Selected = draw.State == "selected" || selectedState;
			row->AccessValue = row->Selected ? "depth=1 selected=true" : "depth=1 selected=false";
			row->OnClick = [&selectedState]() { selectedState = !selectedState; };
			column->Add(row);

			column->Add(RetainedLabel(LocalizedText(draw, "sibling", "Scenes", "Scene"), 13.0f * slot.Scale, theme.TextMuted));
			PseudoState pseudo(draw, id, slot.Rect);
			PaintRetained(draw, column, slot.Rect);
		}


void ShowGradient(const WuiComponentDraw& draw){
			WuiContext& ctx = *draw.Context;
			const WuiTheme& theme = *draw.Theme;
			const Slot slot = Canvas(draw, theme, 220.0f, 64.0f);
			const WuiId id = BeginShowcase(draw, "gradient", "Gradient Fill", slot.Rect);
			(void)id;
			glm::vec4& top = DrivenColor(ctx, "showcase.gradient.top", draw, "top", { 0.24f, 0.27f, 0.33f, 1.0f });
			glm::vec4& bottom = DrivenColor(ctx, "showcase.gradient.bottom", draw, "bottom", { 0.05f, 0.06f, 0.08f, 1.0f });
			const WuiColor from { top.r, top.g, top.b, top.a };
			const WuiColor to { bottom.r, bottom.g, bottom.b, bottom.a };
			GradientFill(ctx, slot.Rect, from, to, draw.State != "horizontal");
		}


void ShowLineSegment(const WuiComponentDraw& draw){
			WuiContext& ctx = *draw.Context;
			const WuiTheme& theme = *draw.Theme;
			const Slot slot = Canvas(draw, theme, 220.0f, 64.0f);
			const WuiId id = BeginShowcase(draw, "line-segment", "Line Segment", slot.Rect);
			(void)id;
			const float thickness = DrivenFloat(ctx, "showcase.line-segment.thickness", draw, "thickness",
				2.0f, 0.5f, 16.0f);
			glm::vec4& tint = DrivenColor(ctx, "showcase.line-segment.color", draw, "color",
				{ 0.894f, 0.753f, 0.541f, 1.0f });   // #E4C08A
			const WuiColor stroke { tint.r, tint.g, tint.b, tint.a };
			const float inset = 8.0f;
			if (draw.State == "diagonal")
				LineSegment(ctx, { slot.Rect.X + inset, slot.Rect.Y + slot.Rect.H - inset },
					{ slot.Rect.X + slot.Rect.W - inset, slot.Rect.Y + inset }, stroke, thickness * 2.0f);
			else
				LineSegment(ctx, { slot.Rect.X + inset, slot.Rect.Y + slot.Rect.H * 0.5f },
					{ slot.Rect.X + slot.Rect.W - inset, slot.Rect.Y + slot.Rect.H * 0.5f }, stroke, thickness);
		}


void ShowCollapsibleHeader(const WuiComponentDraw& draw){
			WuiContext& ctx = *draw.Context;
			const WuiTheme& theme = *draw.Theme;
			const Slot slot = Canvas(draw, theme, 260.0f, 24.0f);
			const WuiId id = BeginShowcase(draw, "collapsible", "Section Header (Collapsible)", slot.Rect);
			bool& openState = BoolState(ctx, "showcase.collapsible.open", true);
			const std::optional<bool> forcedOpen = BoolOverride(draw, "open");
			const bool overridden = draw.State == "collapsed" || forcedOpen.has_value();
			bool open = forcedOpen.value_or(draw.State == "collapsed" ? false : openState);
			PseudoState pseudo(draw, id, slot.Rect);
			CollapsibleHeader(ctx, id, slot.Rect,
				LocalizedText(draw, "title", "Shader Parameters", "Shader Parameters"), open, theme,
				LocalizedText(draw, "term", "", ""),
				LocalizedText(draw, "trailing", "12 items", "12 items"),
				LocalizedText(draw, "tooltip", "Parameters declared by the shader this material references.",
					"Parameters declared by the material shader."),
				14.0f * slot.Scale);
			if (!overridden)
				openState = open;
		}


void ShowButtonEx(const WuiComponentDraw& draw){
			WuiContext& ctx = *draw.Context;
			const WuiTheme& theme = *draw.Theme;
			const Slot slot = Canvas(draw, theme, 148.0f);
			const WuiId id = BeginShowcase(draw, "button.disabled", "Button (Disabled + Reason)", slot.Rect);
			const bool enabled = draw.State != "disabled" && !BoolProperty(draw, "disabled", false);
			const bool primary = draw.State == "primary" || BoolProperty(draw, "primary", false);
			PseudoState pseudo(draw, id, slot.Rect, true);
			ButtonEx(ctx, id, slot.Rect,
				MaybeLongText(draw, LocalizedText(draw, "label", "Assign", "Specify")), theme, enabled, primary,
				LocalizedText(draw, "reason", "Select a material instance first", "Select a material instance first"));
		}


std::string FloatText3(float value){
			char buffer[32] = {};
			std::snprintf(buffer, sizeof(buffer), "%.3f", value);
			return buffer;
		}


void ShowPropertyRow(const WuiComponentDraw& draw){
			WuiContext& ctx = *draw.Context;
			const WuiTheme theme = ThemedFor(draw, *draw.Theme);
			const Slot slot = Canvas(draw, *draw.Theme, 280.0f, PropertyRowHeight());
			const WuiId id = BeginShowcase(draw, "property-row", "Property Row", slot.Rect);
			PseudoState pseudo(draw, id, slot.Rect);
			float& value = DrivenFloat(ctx, "showcase.propertyrow.value", draw, "value", 5.0f, 0.0f, 20.0f);
			PropertyRowDesc desc;
			desc.Label = LocalizedText(draw, "label", "Move Speed", "Move Speed");
			desc.Term = LocalizedText(draw, "term", "", "Move Speed");
			desc.Tooltip = LocalizedText(draw, "tooltip", "Movement speed in units per second (default 5).",
				"Movement units per second (default 5).");
			desc.A11yLabel = desc.Label;
			desc.A11yValue = FloatText3(value);
			const bool mixed = StateIs(draw, { "mixed" }) || BoolProperty(draw, "mixed", false);
			desc.LabelIndent = FloatOverride(draw, "indent").value_or(0.0f);
			if (mixed)
			{
				desc.FieldPlaceholder = LocalizedText(draw, "mixedText", "—", "—");
				desc.A11yValue = "mixed";
				desc.Tooltip = LocalizedText(draw, "mixedTooltip",
					"Multiple selected objects have different values here; editing writes one value to all of them",
					"Selected objects have different values here; editing writes the same value to all");
			}
			desc.Enabled = !StateIs(draw, { "disabled" }) && !BoolProperty(draw, "disabled", false);
			desc.Modified = StateIs(draw, { "modified" }) || BoolProperty(draw, "modified", false);
			desc.ShowReset = BoolProperty(draw, "reset", true);
			desc.ResetEnabled = desc.ShowReset && desc.Enabled;
			desc.ResetId = ShellId("property-row.reset");
			desc.ResetLabel = LocalizedText(draw, "resetLabel", "Reset", "Restore Default");
			desc.ResetTooltip = LocalizedText(draw, "resetTooltip", "Restore the default value (5)",
				"Restore the default value (5)");
			const PropertyRowResult row = PropertyRow(ctx, id, slot.Rect, desc, theme);
			if (!mixed)
				DragFloat(ctx, ShellId("property-row.field"), row.FieldRect, value, 0.01f, -1.0f, -1.0f, theme);
		}


void ShowPropertyGroupHeader(const WuiComponentDraw& draw){
			WuiContext& ctx = *draw.Context;
			const WuiTheme theme = ThemedFor(draw, *draw.Theme);
			const Slot slot = Canvas(draw, *draw.Theme, 280.0f, PropertyRowHeight());
			const WuiId id = BeginShowcase(draw, "property-group-header", "Property Group Header", slot.Rect);
			bool& openState = BoolState(ctx, "showcase.propertygroupheader.open", true);
			const std::optional<bool> forcedOpen = BoolOverride(draw, "open");
			const bool overridden = StateIs(draw, { "collapsed" }) || forcedOpen.has_value();
			bool open = forcedOpen.value_or(StateIs(draw, { "collapsed" }) ? false : openState);
			PseudoState pseudo(draw, id, slot.Rect);
			PropertyGroupHeaderDesc desc;
			desc.Label = LocalizedText(draw, "label", "Scores", "Score Table");
			desc.Term = LocalizedText(draw, "term", "", "Scores");
			desc.Tooltip = LocalizedText(draw, "tooltip", "Per-level score entries (default 1.5, 2.5, 3.5).",
				"Per-level scores (defaults 1.5, 2.5, 3.5).");
			desc.Trailing = LocalizedText(draw, "trailing", "3 items", "3 items");
			desc.A11yLabel = desc.Label;
			desc.Open = open;
			desc.Enabled = !StateIs(draw, { "disabled" }) && !BoolProperty(draw, "disabled", false);
			desc.Modified = StateIs(draw, { "modified" }) || BoolProperty(draw, "modified", false);
			desc.ShowReset = BoolProperty(draw, "reset", true) || StateIs(draw, { "modified" });
			desc.ResetEnabled = desc.ShowReset && desc.Enabled;
			desc.ResetId = ShellId("property-group-header.reset");
			desc.ResetLabel = LocalizedText(draw, "resetLabel", "Reset", "Restore Default");
			desc.ResetTooltip = LocalizedText(draw, "resetTooltip",
				"Restore the whole collection (asks for confirmation)", "Restore the entire collection (asks for confirmation first)");
			const PropertyGroupHeaderResult header = PropertyGroupHeader(ctx, id, slot.Rect, desc, theme);
			if (header.Toggled)
				open = !open;
			if (!overridden)
				openState = open;
		}


void ShowCollectionRow(const WuiComponentDraw& draw){
			WuiContext& ctx = *draw.Context;
			const WuiTheme theme = ThemedFor(draw, *draw.Theme);
			const Slot slot = Canvas(draw, *draw.Theme, 280.0f, PropertyRowHeight());
			const WuiId id = BeginShowcase(draw, "collection-row", "Collection Row", slot.Rect);
			PseudoState pseudo(draw, id, slot.Rect);
			float& value = DrivenFloat(ctx, "showcase.collectionrow.value", draw, "value", 1.5f, 0.0f, 20.0f);
			CollectionRowDesc desc;
			desc.Label = TextProperty(draw, "label", "1");
			desc.Tooltip = LocalizedText(draw, "tooltip", "Element 1 of Scores (default 1.5).",
				"First element of the score table (default 1.5).");
			desc.A11yLabel = desc.Label;
			desc.A11yValue = FloatText3(value);
			desc.Enabled = !StateIs(draw, { "disabled" }) && !BoolProperty(draw, "disabled", false);
			desc.ShowReset = BoolProperty(draw, "reset", true);
			desc.ResetEnabled = desc.ShowReset && desc.Enabled;
			desc.ResetId = ShellId("collection-row.reset");
			desc.ResetLabel = LocalizedText(draw, "resetLabel", "Reset", "Restore Default");
			desc.ResetTooltip = LocalizedText(draw, "resetTooltip",
				"Restore this element to the script default", "Restore this element to the script default");
			desc.ShowRemove = BoolProperty(draw, "remove", true);
			desc.RemoveEnabled = desc.ShowRemove && desc.Enabled;
			desc.RemoveId = ShellId("collection-row.remove");
			desc.RemoveTooltip = LocalizedText(draw, "removeTooltip",
				"Remove this element from the collection (the scene stores the list)",
				"Remove this element from the collection (the scene will save the list)");
			desc.ShowAdd = StateIs(draw, { "add" }) || BoolProperty(draw, "add", false);
			desc.AddEnabled = desc.ShowAdd && desc.Enabled;
			desc.AddId = ShellId("collection-row.add");
			desc.AddTooltip = LocalizedText(draw, "addTooltip", "Append one element to the list",
				"Append an element to the list");
			const CollectionRowResult row = CollectionRow(ctx, id, slot.Rect, desc, theme);
			DragFloat(ctx, ShellId("collection-row.field"), row.FieldRect, value, 0.01f, -1.0f, -1.0f, theme);
		}


void ShowCollectionActionButton(const WuiComponentDraw& draw){
			WuiContext& ctx = *draw.Context;
			const WuiTheme theme = ThemedFor(draw, *draw.Theme);
			const Slot slot = Canvas(draw, *draw.Theme, 24.0f, 24.0f);
			const WuiId id = BeginShowcase(draw, "collection-action-button", "Collection Action Button", slot.Rect);
			PseudoState pseudo(draw, id, slot.Rect);
			const bool enabled = !StateIs(draw, { "disabled" }) && !BoolProperty(draw, "disabled", false);
			CollectionActionButton(ctx, id, slot.Rect, TextProperty(draw, "glyph", "-"),
				LocalizedText(draw, "tooltip", "Remove this element from the collection",
					"Remove this element from the collection"),
				enabled, theme, BoolProperty(draw, "danger", true));
		}


void ShowScrollBar(const WuiComponentDraw& draw){
			WuiContext& ctx = *draw.Context;
			const WuiTheme& theme = *draw.Theme;
			const Slot slot = Canvas(draw, theme, 14.0f, 168.0f);
			const WuiId id = BeginShowcase(draw, "scrollbar", "Scroll Bar", slot.Rect);
			PseudoState pseudo(draw, id, slot.Rect);
			float& scroll = DrivenFloat(ctx, "showcase.scrollbar.scroll", draw, "scroll", 60.0f, 0.0f, 400.0f);
			const float viewport = 200.0f;
			const float content = draw.State == "disabled" ? 160.0f : 400.0f;
			const bool overridden = draw.State == "top" || draw.State == "bottom" || draw.State == "disabled";
			float value = scroll;
			if (draw.State == "top")
				value = 0.0f;
			else if (draw.State == "bottom")
				value = content - viewport;
			if (!overridden)
				scroll = value;
			ScrollBar(ctx, id, slot.Rect, content, viewport, value, theme);
			if (!overridden)
				scroll = value;
		}

}
}
