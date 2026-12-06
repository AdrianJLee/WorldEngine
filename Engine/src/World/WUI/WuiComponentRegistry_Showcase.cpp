#include "WuiComponentRegistry_Internal.h"

#include "World/WUI/Widgets/WuiPlot.h"

namespace World::Wui
{

using namespace WuiComponentRegistryDetail;

namespace WuiComponentRegistryDetail
{

std::optional<WuiColor> ColorOverride(const WuiComponentDraw& draw, const char* channel, const char* state){
			const std::string name = std::string(channel) + "." + state;
			const std::string* text = FindProperty(draw, name.c_str());
			if (text == nullptr || text->empty())
				return std::nullopt;
			WuiColor parsed {};
			return ParseComponentColor(*text, parsed) ? std::optional<WuiColor>(parsed) : std::nullopt;
		}


WuiButtonStyle ButtonStyle(const WuiComponentDraw& draw){
			WuiButtonStyle style;
			if (const std::optional<float> padding = FloatOverride(draw, "padding"))
				if (*padding >= 0.0f && *padding <= 64.0f)
					style.PaddingX = *padding;
			if (const std::optional<float> fontSize = FloatOverride(draw, "fontSize"))
				if (*fontSize >= 6.0f && *fontSize <= 48.0f)
					style.FontSize = *fontSize;
			style.Bold = BoolProperty(draw, "bold", false);
			style.Disabled = DisabledFor(draw);
			for (size_t index = 0; index < WuiButtonStyle::StateCount; ++index)
			{
				WuiButtonStateColors& colors = style.Colors[index];
				colors.Bg = ColorOverride(draw, "bg", kButtonStateSuffix[index]);
				colors.Border = ColorOverride(draw, "border", kButtonStateSuffix[index]);
				colors.Text = ColorOverride(draw, "text", kButtonStateSuffix[index]);
			}
			return style;
		}


void PreferredSizeOverride(const WuiComponentDraw& draw, float& width, float& height){
			const std::string* text = FindProperty(draw, "preferred");
			if (text == nullptr || text->empty())
				return;
			float parsedWidth = 0.0f;
			float parsedHeight = 0.0f;
			if (!ParseComponentSize(*text, parsedWidth, parsedHeight) || parsedWidth <= 0.0f)
				return;
			width = parsedWidth;
			height = parsedHeight > 0.0f ? parsedHeight : 0.0f;
		}


void ShowButton(const WuiComponentDraw& draw){
			WuiContext& ctx = *draw.Context;
			const WuiTheme themed = ThemedFor(draw, *draw.Theme);
			float preferredWidth = 128.0f;
			float preferredHeight = 0.0f;
			PreferredSizeOverride(draw, preferredWidth, preferredHeight);
			const Slot slot = Canvas(draw, *draw.Theme, preferredWidth, preferredHeight);
			const WuiId id = BeginShowcase(draw, "button", "Button", slot.Rect);
			PseudoState pseudo(draw, id, slot.Rect, true);
			const WuiButtonStyle style = ButtonStyle(draw);
			Button(ctx, id, slot.Rect, MaybeLongText(draw, LocalizedText(draw, "label", "Apply", "应用")), themed, &style);
		}


void ShowIconButton(const WuiComponentDraw& draw){
			WuiContext& ctx = *draw.Context;
			const WuiTheme themed = ThemedFor(draw, *draw.Theme);
			const Slot slot = Canvas(draw, *draw.Theme, 32.0f);
			const WuiId id = BeginShowcase(draw, "button.icon", "Icon Button", slot.Rect);
			PseudoState pseudo(draw, id, slot.Rect);
			ToolbarIconButton(ctx, id, slot.Rect, 0, WuiRect { 0.0f, 0.0f, 1.0f, 1.0f },
				MaybeLongText(draw, LocalizedText(draw, "label", "Save", "保存")), themed, !DisabledFor(draw));
		}


void ShowResetDefaultButton(const WuiComponentDraw& draw){
			WuiContext& ctx = *draw.Context;
			const WuiTheme themed = ThemedFor(draw, *draw.Theme);
			const Slot slot = Canvas(draw, *draw.Theme, 24.0f);
			const WuiId id = BeginShowcase(draw, "button.reset-default", "Reset Default", slot.Rect);
			PseudoState pseudo(draw, id, slot.Rect, true);
			const bool modified = StateIs(draw, { "modified" }) || BoolProperty(draw, "modified", true);
			ResetDefaultButton(ctx, id, slot.Rect, !DisabledFor(draw) && modified, themed,
				LocalizedText(draw, "label", "Reset", "重置"),
				LocalizedText(draw, "tooltip", "Restore the default value", "恢复默认值"));
		}


void ShowOpenInEditorButton(const WuiComponentDraw& draw){
			WuiContext& ctx = *draw.Context;
			const WuiTheme themed = ThemedFor(draw, *draw.Theme);
			const Slot slot = Canvas(draw, *draw.Theme, 24.0f);
			const WuiId id = BeginShowcase(draw, "button.open-in-editor", "Open In Editor", slot.Rect);
			PseudoState pseudo(draw, id, slot.Rect);
			OpenInEditorButton(ctx, id, slot.Rect, themed, !DisabledFor(draw),
				LocalizedText(draw, "label", "Open in Editor", "在编辑器中打开"),
				MaybeLongText(draw, LocalizedText(draw, "tooltip",
					"Open this script asset in the built-in script editor",
					"在内置脚本编辑器中打开此脚本资产")));
		}


void ShowToggle(const WuiComponentDraw& draw){
			WuiContext& ctx = *draw.Context;
			const WuiTheme themed = ThemedFor(draw, *draw.Theme);
			const Slot slot = Canvas(draw, *draw.Theme, 148.0f);
			const WuiId id = BeginShowcase(draw, "toggle", "Toggle", slot.Rect);
			PseudoState pseudo(draw, id, slot.Rect);
			bool& value = ctx.Persist<bool>(id, true);
			if (StateIs(draw, { "on", "checked" }))
				value = true;
			else if (StateIs(draw, { "off", "unchecked" }))
				value = false;
			else if (const std::optional<bool> forced = BoolOverride(draw, "value"))
				value = *forced;
			Toggle(ctx, id, slot.Rect, MaybeLongText(draw, LocalizedText(draw, "label", "Enabled", "启用")), themed);
		}


void ShowSegmented(const WuiComponentDraw& draw){
			WuiContext& ctx = *draw.Context;
			const WuiTheme themed = ThemedFor(draw, *draw.Theme);
			const Slot slot = Canvas(draw, *draw.Theme, 210.0f);
			const WuiId id = BeginShowcase(draw, "segmented", "Segmented", slot.Rect);
			PseudoState pseudo(draw, id, slot.Rect);
			const std::vector<std::string> options = OptionList(draw, "options", { "Light", "Medium", "Heavy" });
			int64_t& selectedState = DrivenInt(ctx, "showcase.segmented.selected", draw, "selected", 1, 0,
				static_cast<int64_t>(options.size()) - 1);
			int selected = static_cast<int>(selectedState);
			Segmented(ctx, id, slot.Rect, options, selected, themed);
			selectedState = selected;
		}


void ShowCheckbox(const WuiComponentDraw& draw){
			WuiContext& ctx = *draw.Context;
			const WuiTheme themed = ThemedFor(draw, *draw.Theme);
			const Slot slot = Canvas(draw, *draw.Theme, 168.0f);
			const WuiId id = BeginShowcase(draw, "checkbox", "Checkbox", slot.Rect);
			PseudoState pseudo(draw, id, slot.Rect);
			bool& value = BoolState(ctx, "showcase.checkbox.value", true);
			if (StateIs(draw, { "checked", "on" }))
				value = true;
			else if (StateIs(draw, { "unchecked", "off" }))
				value = false;
			else if (const std::optional<bool> forced = BoolOverride(draw, "checked"))
				value = *forced;
			Checkbox(ctx, id, slot.Rect, MaybeLongText(draw, LocalizedText(draw, "label", "Enabled", "启用")), value, themed);
		}


void ShowCheckboxMixed(const WuiComponentDraw& draw){
			WuiContext& ctx = *draw.Context;
			const WuiTheme themed = ThemedFor(draw, *draw.Theme);
			const Slot slot = Canvas(draw, *draw.Theme, 168.0f);
			const WuiId id = BeginShowcase(draw, "checkbox.mixed", "Checkbox Mixed", slot.Rect);
			PseudoState pseudo(draw, id, slot.Rect);
			bool& value = BoolState(ctx, "showcase.checkbox-mixed.value", true);
			const bool mixed = !StateIs(draw, { "checked", "unchecked" }) && BoolProperty(draw, "mixed", true);
			CheckboxMixed(ctx, id, slot.Rect, MaybeLongText(draw, LocalizedText(draw, "label", "Select all", "全选")),
				value, mixed, themed);
		}


void ShowSliderFloat(const WuiComponentDraw& draw){
			WuiContext& ctx = *draw.Context;
			const WuiTheme themed = ThemedFor(draw, *draw.Theme);
			const Slot slot = Canvas(draw, *draw.Theme, 190.0f);
			const WuiId id = BeginShowcase(draw, "slider.float", "Slider", slot.Rect);
			PseudoState pseudo(draw, id, slot.Rect);
			const float min = FloatOverride(draw, "min").value_or(0.0f);
			const float max = FloatOverride(draw, "max").value_or(1.0f);
			float& value = DrivenFloat(ctx, "showcase.slider.value", draw, "value", 0.35f, min, max);
			SliderFloat(ctx, id, slot.Rect, value, min, max, themed);
		}


void ShowDragFloat(const WuiComponentDraw& draw){
			WuiContext& ctx = *draw.Context;
			const WuiTheme themed = ThemedFor(draw, *draw.Theme);
			const Slot slot = Canvas(draw, *draw.Theme, 150.0f);
			const WuiId id = BeginShowcase(draw, "dragfloat", "Drag Float", slot.Rect);
			PseudoState pseudo(draw, id, slot.Rect);
			const float min = FloatOverride(draw, "min").value_or(0.0f);
			const float max = FloatOverride(draw, "max").value_or(10.0f);
			const float speed = FloatOverride(draw, "speed").value_or(0.1f);
			float& value = DrivenFloat(ctx, "showcase.dragfloat.value", draw, "value", 2.5f, min, max);
			DragFloat(ctx, id, slot.Rect, value, speed, min, max, themed);
		}


void ShowDragBarFloat(const WuiComponentDraw& draw){
			WuiContext& ctx = *draw.Context;
			const WuiTheme themed = ThemedFor(draw, *draw.Theme);
			const Slot slot = Canvas(draw, *draw.Theme, 200.0f);
			const WuiId id = BeginShowcase(draw, "dragbar.float", "Drag Bar", slot.Rect);
			PseudoState pseudo(draw, id, slot.Rect);
			const float min = FloatOverride(draw, "min").value_or(0.0f);
			const float max = FloatOverride(draw, "max").value_or(1.0f);
			float& value = DrivenFloat(ctx, "showcase.dragbar.value", draw, "value", 0.45f, min, max);
			WuiNumberStyle style;
			const std::string unit = TextProperty(draw, "unit", "%");
			style.Unit = unit.c_str();
			style.Decimals = 0;
			DragBarFloat(ctx, id, slot.Rect, value, min, max, themed, style);
		}


void ShowNumberFieldInt(const WuiComponentDraw& draw){
			WuiContext& ctx = *draw.Context;
			const WuiTheme themed = ThemedFor(draw, *draw.Theme);
			const Slot slot = Canvas(draw, *draw.Theme, 128.0f);
			const WuiId id = BeginShowcase(draw, "numberfield.int", "Number Field", slot.Rect);
			PseudoState pseudo(draw, id, slot.Rect);
			int64_t& value = DrivenInt(ctx, "showcase.numberfield.value", draw, "value", 2048, 1, 16384);
			WuiNumberStyle style;
			const std::string unit = TextProperty(draw, "unit", "px");
			style.Unit = unit.c_str();
			style.Decimals = 0;
			style.Steppers = BoolProperty(draw, "steppers", true);
			NumberFieldInt(ctx, id, slot.Rect, value, 1, 16384, themed, style);
		}


void ShowStepperInt(const WuiComponentDraw& draw){
			WuiContext& ctx = *draw.Context;
			const WuiTheme themed = ThemedFor(draw, *draw.Theme);
			const Slot slot = Canvas(draw, *draw.Theme, 132.0f);
			const WuiId id = BeginShowcase(draw, "stepper.int", "Stepper", slot.Rect);
			PseudoState pseudo(draw, id, slot.Rect);
			int64_t& valueState = DrivenInt(ctx, "showcase.stepper.value", draw, "value", 4, 1, 16);
			int value = static_cast<int>(valueState);
			WuiNumberStyle style;
			style.Decimals = 0;
			StepperInt(ctx, id, slot.Rect, value, 1, 16, themed, style);
			valueState = value;
		}


void ShowTextField(const WuiComponentDraw& draw){
			WuiContext& ctx = *draw.Context;
			const WuiTheme themed = ThemedFor(draw, *draw.Theme);
			const Slot slot = Canvas(draw, *draw.Theme, 210.0f);
			const WuiId id = BeginShowcase(draw, "textfield", "Text Field", slot.Rect);
			PseudoState pseudo(draw, id, slot.Rect);
			TextFieldA11y a11y;
			a11y.Label = LocalizedText(draw, "label", "Name", "名称");
			a11y.Placeholder = LocalizedText(draw, "placeholder", "Enter a name", "请输入名称");
			std::string& buffer = DrivenText(ctx, "showcase.textfield.value", draw, "value",
				LocalizedText(draw, "text", "Player", "玩家"));
			if (draw.State == "long-text")
			{
				std::string longText = MaybeLongText(draw, buffer);
				TextField(ctx, id, slot.Rect, longText, themed, nullptr, &a11y);
			}
			else
			{
				TextField(ctx, id, slot.Rect, buffer, themed, nullptr, &a11y);
			}
		}


void ShowTextFieldError(const WuiComponentDraw& draw){
			WuiContext& ctx = *draw.Context;
			const WuiTheme themed = ThemedFor(draw, *draw.Theme);
			const Slot slot = Canvas(draw, *draw.Theme, 210.0f);
			const WuiId id = BeginShowcase(draw, "textfield.error", "Text Field (Error)", slot.Rect);
			PseudoState pseudo(draw, id, slot.Rect);
			TextFieldA11y a11y;
			a11y.Label = LocalizedText(draw, "label", "Mass", "质量");
			a11y.Placeholder = LocalizedText(draw, "placeholder", "Positive number", "正数");
			std::string& buffer = DrivenText(ctx, "showcase.textfield-error.value", draw, "value", "0.0");
			const std::string error = draw.State == "valid"
				? std::string()
				: LocalizedText(draw, "error", "Must be greater than zero", "必须大于零");
			TextFieldEx(ctx, id, slot.Rect, buffer, themed, error, &a11y);
		}


void ShowComboImpl(const WuiComponentDraw& draw, const char* componentId, const char* displayName, bool searchable){
			WuiContext& ctx = *draw.Context;
			const WuiTheme themed = ThemedFor(draw, *draw.Theme);
			const Slot slot = Canvas(draw, *draw.Theme, 190.0f);
			const WuiId id = BeginShowcase(draw, componentId, displayName, slot.Rect);
			PseudoState pseudo(draw, id, slot.Rect);
			const std::vector<std::string> options = OptionList(draw, "options", { "Low", "Medium", "High", "Ultra" });
			const std::string slotKey = std::string("showcase.") + componentId + ".selected";
			int64_t& selectedState = DrivenInt(ctx, slotKey.c_str(), draw, "selected", 1, 0,
				static_cast<int64_t>(options.size()) - 1);
			int selected = static_cast<int>(selectedState);
			if (!draw.RouteRealInput)
			{
				if (draw.State == "open" && !ctx.IsPopupOpen(id))
					ctx.OpenPopup(id);
				else if (draw.State != "open" && ctx.IsPopupOpen(id))
					ctx.ClosePopup(id);
			}
			if (searchable)
				SearchableCombo(ctx, id, slot.Rect, LocalizedText(draw, "label", "Material", "材质"), options, selected, themed);
			else
				Combo(ctx, id, slot.Rect, LocalizedText(draw, "label", "Quality", "渲染品质"), options, selected, themed);
			selectedState = selected;
		}


void ShowCombo(const WuiComponentDraw& draw){
			ShowComboImpl(draw, "combo", "Combo", false);
		}


void ShowSearchableCombo(const WuiComponentDraw& draw){
			ShowComboImpl(draw, "combo.searchable", "Searchable Combo", true);
		}


WuiTexturePickerState TexturePickerState(const std::string& text){
			const std::string lower = TrimmedLower(text);
			if (lower == "empty") return WuiTexturePickerState::Empty;
			if (lower == "set") return WuiTexturePickerState::Set;
			if (lower == "missing") return WuiTexturePickerState::Missing;
			if (lower == "missing-source") return WuiTexturePickerState::MissingSource;
			if (lower == "stale") return WuiTexturePickerState::Stale;
			if (lower == "unbaked") return WuiTexturePickerState::Unbaked;
			if (lower == "legacy") return WuiTexturePickerState::Legacy;
			if (lower == "container") return WuiTexturePickerState::Container;
			return WuiTexturePickerState::Auto;
		}


void ShowTexturePicker(const WuiComponentDraw& draw){
			WuiContext& ctx = *draw.Context;
			const WuiTheme themed = ThemedFor(draw, *draw.Theme);
			float preferredWidth = 300.0f;
			float preferredHeight = 0.0f;
			PreferredSizeOverride(draw, preferredWidth, preferredHeight);
			const Slot slot = Canvas(draw, *draw.Theme, preferredWidth, preferredHeight);
			const WuiId id = BeginShowcase(draw, "wui.texture-picker", "Texture Picker", slot.Rect);
			PseudoState pseudo(draw, id, slot.Rect);

			std::string value = "textures/Icon.wtex";
			std::string badges = "asset,container,baked";
			if (StateIs(draw, { "empty" }))
			{
				value.clear();
				badges.clear();
			}
			else if (StateIs(draw, { "missing" }))
				badges = "asset,missing";
			else if (StateIs(draw, { "missing-source" }))
				badges = "asset,missing-source";
			else if (StateIs(draw, { "stale" }))
				badges = "asset,stale";
			else if (StateIs(draw, { "unbaked" }))
				badges = "asset,unbaked";
			else if (StateIs(draw, { "legacy" }))
				badges = "legacy";
			else if (StateIs(draw, { "container" }))
				badges = "asset,container,baked";
			else if (StateIs(draw, { "long-text" }))
				value = "textures/environment/props/studio_scan/Icon_from_artist_v12_final.wtex";
			else if (StateIs(draw, { "external" }))
				value = "C:/external/textures/Icon.png";

			WuiTexturePickerOptions options;
			options.Label = LocalizedText(draw, "label", "Albedo", "基础贴图");
			options.IdPrefix = "showcase.wui.texture-picker";
			options.ImportSourceName = TextProperty(draw, "ImportSourceName", "Icon.png");
			options.Entries = {
				{ "textures/Icon.wtex", "textures/Icon.wtex (Icon.png)", "asset,container,baked" },
				{ "textures/quadrants.wtex", "textures/quadrants.wtex (quadrants.png)", "asset,baked" },
				{ "textures/Icon.png", "textures/Icon.png", "source" },
			};
			value = TextProperty(draw, "Value", value);
			options.Badges = TextProperty(draw, "Badges", badges);
			options.AllowClear = BoolProperty(draw, "AllowClear", true);
			options.AllowReveal = BoolProperty(draw, "AllowReveal", true);
			options.AllowPick = BoolProperty(draw, "AllowPick", true);
			options.ReadOnly = StateIs(draw, { "disabled" }) || BoolProperty(draw, "ReadOnly", false);
			options.State = TexturePickerState(TextProperty(draw, "State", "auto"));
			if (const std::optional<float> fontSize = FloatOverride(draw, "badgeFontSize"))
				options.BadgeFontSize = *fontSize;
			if (const std::optional<float> fillAlpha = FloatOverride(draw, "badgeFillAlpha"))
				options.BadgeFillAlpha = *fillAlpha;
			if (!draw.RouteRealInput)
			{
				if (draw.State == "open" && !ctx.IsPopupOpen(id))
					ctx.OpenPopup(id);
				else if (draw.State != "open" && ctx.IsPopupOpen(id))
					ctx.ClosePopup(id);
			}
			bool revealRequested = false;
			options.RevealRequested = &revealRequested;
			const bool changed = WuiTexturePicker(ctx, id, slot.Rect, value, options, themed);
			(void)changed;
		}


void ShowColorField(const WuiComponentDraw& draw){
			WuiContext& ctx = *draw.Context;
			const WuiTheme themed = ThemedFor(draw, *draw.Theme);
			const Slot slot = Canvas(draw, *draw.Theme, 190.0f);
			const WuiId id = BeginShowcase(draw, "colorfield", "Color Field", slot.Rect);
			PseudoState pseudo(draw, id, slot.Rect);
			if (!draw.RouteRealInput)
			{
				if (draw.State == "open" && !ctx.IsPopupOpen(id))
					ctx.OpenPopup(id);
				else if (draw.State != "open" && ctx.IsPopupOpen(id))
					ctx.ClosePopup(id);
			}
			glm::vec4& color = DrivenColor(ctx, "showcase.colorfield.value", draw, "color", { 0.30f, 0.55f, 1.00f, 1.00f });
			ColorField(ctx, id, slot.Rect, color, themed);
		}


void ShowVec3Field(const WuiComponentDraw& draw){
			WuiContext& ctx = *draw.Context;
			const WuiTheme themed = ThemedFor(draw, *draw.Theme);
			const Slot slot = Canvas(draw, *draw.Theme, 220.0f);
			const WuiId id = BeginShowcase(draw, "vec3field", "Vec3 Field", slot.Rect);
			PseudoState pseudo(draw, id, slot.Rect);
			glm::vec3& value = DrivenVec3(ctx, "showcase.vec3.value", draw, "value", { 0.0f, 1.0f, 0.0f });
			const float speed = FloatOverride(draw, "speed").value_or(0.01f);
			Vec3Field(ctx, id, slot.Rect, value, speed, -100.0f, 100.0f, themed,
				draw.State == "vertical" ? 1 : 0);
		}


void ShowVec2Field(const WuiComponentDraw& draw){
			WuiContext& ctx = *draw.Context;
			const WuiTheme themed = ThemedFor(draw, *draw.Theme);
			const Slot slot = Canvas(draw, *draw.Theme, 220.0f);
			const WuiId id = BeginShowcase(draw, "vec2field", "Vec2 Field", slot.Rect);
			PseudoState pseudo(draw, id, slot.Rect);
			glm::vec4& driven = DrivenVecN(ctx, "showcase.vec2.value", draw, "value", 2,
				{ 0.0f, 1.0f, 0.0f, 0.0f });
			glm::vec2 value { driven.x, driven.y };
			const float speed = FloatOverride(draw, "speed").value_or(0.01f);
			Vec2Field(ctx, id, slot.Rect, value, speed, -100.0f, 100.0f, themed,
				draw.State == "vertical" ? 1 : 0);
			driven.x = value.x;
			driven.y = value.y;
		}


void ShowVec4Field(const WuiComponentDraw& draw){
			WuiContext& ctx = *draw.Context;
			const WuiTheme themed = ThemedFor(draw, *draw.Theme);
			const Slot slot = Canvas(draw, *draw.Theme, 220.0f, 52.0f);
			const WuiId id = BeginShowcase(draw, "vec4field", "Vec4 Field", slot.Rect);
			PseudoState pseudo(draw, id, slot.Rect);
			glm::vec4& value = DrivenVecN(ctx, "showcase.vec4.value", draw, "value", 4,
				{ 0.0f, 1.0f, 0.0f, 1.0f });
			const float speed = FloatOverride(draw, "speed").value_or(0.01f);
			Vec4Field(ctx, id, slot.Rect, value, speed, -100.0f, 100.0f, themed,
				draw.State == "vertical" ? 1 : 0);
		}


void ShowSearchField(const WuiComponentDraw& draw){
			WuiContext& ctx = *draw.Context;
			const WuiTheme themed = ThemedFor(draw, *draw.Theme);
			const Slot slot = Canvas(draw, *draw.Theme, 200.0f);
			const WuiId id = BeginShowcase(draw, "searchfield", "Search Field", slot.Rect);
			PseudoState pseudo(draw, id, slot.Rect);
			std::string& buffer = DrivenText(ctx, "showcase.searchfield.value", draw, "value", std::string());
			SearchField(ctx, id, slot.Rect, buffer,
				LocalizedText(draw, "placeholder", "Search assets", "搜索资产..."), themed);
		}


void ShowSplitter(const WuiComponentDraw& draw){
			WuiContext& ctx = *draw.Context;
			const WuiTheme& theme = *draw.Theme;
			const Slot slot = Canvas(draw, *draw.Theme, 200.0f, 72.0f);
			const WuiId id = BeginShowcase(draw, "splitter", "Splitter", slot.Rect);
			PseudoState pseudo(draw, id, slot.Rect);
			float& split = DrivenFloat(ctx, "showcase.splitter.value", draw, "value",
				slot.Rect.W * 0.45f, 24.0f, std::max(24.0f, slot.Rect.W - 24.0f));
			PanelBackground(ctx, { slot.Rect.X, slot.Rect.Y, split, slot.Rect.H }, theme.PanelBg, 3.0f);
			PanelBackground(ctx, { slot.Rect.X + split, slot.Rect.Y, std::max(0.0f, slot.Rect.W - split), slot.Rect.H },
				theme.ContentBg, 3.0f);
			Label(ctx, { slot.Rect.X + 8.0f, slot.Rect.Y + 6.0f }, LocalizedText(draw, "left", "Left", "左列"),
				theme.Text, theme.FontSizeSmall);
			Label(ctx, { slot.Rect.X + split + 8.0f, slot.Rect.Y + 6.0f }, LocalizedText(draw, "right", "Right", "右列"),
				theme.TextMuted, theme.FontSizeSmall);
			Splitter(ctx, id, { slot.Rect.X + split - 3.0f, slot.Rect.Y, 6.0f, slot.Rect.H }, true, split,
				24.0f, std::max(24.0f, slot.Rect.W - 24.0f), theme);
		}


void ShowTabs(const WuiComponentDraw& draw){
			WuiContext& ctx = *draw.Context;
			const WuiTheme themed = ThemedFor(draw, *draw.Theme);
			const Slot slot = Canvas(draw, *draw.Theme, 240.0f);
			const WuiId id = BeginShowcase(draw, "tabs", "Tabs", slot.Rect);
			PseudoState pseudo(draw, id, slot.Rect);
			const std::vector<std::string> tabs = OptionList(draw, "tabs", { "General", "Rendering", "Physics" });
			int64_t& activeState = DrivenInt(ctx, "showcase.tabs.active", draw, "active", 0, 0,
				static_cast<int64_t>(tabs.size()) - 1);
			int active = static_cast<int>(activeState);
			TabBar(ctx, id, slot.Rect, tabs, active, themed, nullptr);
			activeState = active;
		}


void ShowTreeNode(const WuiComponentDraw& draw){
			WuiContext& ctx = *draw.Context;
			const WuiTheme themed = ThemedFor(draw, *draw.Theme);
			const Slot slot = Canvas(draw, *draw.Theme, 190.0f);
			const WuiId id = BeginShowcase(draw, "treenode", "Tree Node", slot.Rect);
			PseudoState pseudo(draw, id, slot.Rect);
			const bool leaf = BoolProperty(draw, "leaf", false);
			bool& open = ctx.Persist<bool>(id, true);
			if (StateIs(draw, { "open", "expanded" }))
				open = true;
			else if (StateIs(draw, { "closed", "collapsed" }))
				open = false;
			TreeNode(ctx, id, slot.Rect, LocalizedText(draw, "label", "Materials", "材质清单"), leaf, themed);
		}


void ShowTreeView(const WuiComponentDraw& draw){
			WuiContext& ctx = *draw.Context;
			const WuiTheme& theme = *draw.Theme;
			const Slot slot = Canvas(draw, *draw.Theme, 230.0f, 96.0f);
			const WuiId id = BeginShowcase(draw, "treeview", "Tree View", slot.Rect);
			PseudoState pseudo(draw, id, slot.Rect);
			int64_t& cursorState = DrivenInt(ctx, "showcase.treeview.cursor", draw, "cursor", 1, 0, 3);
			bool& rootOpen = BoolState(ctx, "showcase.treeview.open", true);
			std::vector<TreeViewItem> items;
			items.push_back({ ShellId("treeview.item.0"), LocalizedText(draw, "label", "Assets", "资产清单"),
				0, true, rootOpen, cursorState == 0, false });
			items.push_back({ ShellId("treeview.item.1"), "Textures", 1, false, false, cursorState == 1, false });
			items.push_back({ ShellId("treeview.item.2"), "Materials", 1, false, false, cursorState == 2, false });
			items.push_back({ ShellId("treeview.item.3"), LocalizedText(draw, "disabled", "Locked", "已锁定"),
				1, false, false, cursorState == 3, true });
			float& scroll = DrivenFloat(ctx, "showcase.treeview.scroll", draw, "scroll", 0.0f, 0.0f, 200.0f);
			const TreeViewResult tree = TreeView(ctx, slot.Rect, items,
				22.0f * slot.Scale * slot.Density, scroll, theme, id);
			if (tree.KeyMoveTo >= 0)
				cursorState = tree.KeyMoveTo;
			if (tree.KeyToggleExpand >= 0 || tree.KeyActivate == 0)
				rootOpen = !rootOpen;
		}


void ShowListView(const WuiComponentDraw& draw){
			WuiContext& ctx = *draw.Context;
			const WuiTheme& theme = *draw.Theme;
			const Slot slot = Canvas(draw, *draw.Theme, 230.0f, 96.0f);
			const WuiId id = BeginShowcase(draw, "listview", "List View", slot.Rect);
			PseudoState pseudo(draw, id, slot.Rect);
			int64_t& activeState = DrivenInt(ctx, "showcase.listview.active", draw, "active", 0, 0, 2);
			std::vector<ListViewItem> items;
			ListViewItem assets;
			assets.Id = ShellId("listview.item.0");
			assets.Label = LocalizedText(draw, "label", "Textures", "贴图列表");
			assets.SubLabel = "12";
			assets.Selected = activeState == 0;
			items.push_back(assets);
			ListViewItem materials = assets;
			materials.Id = ShellId("listview.item.1");
			materials.Label = "Materials";
			materials.SubLabel = "4";
			materials.Selected = activeState == 1;
			items.push_back(materials);
			ListViewItem locked = assets;
			locked.Id = ShellId("listview.item.2");
			locked.Label = LocalizedText(draw, "disabled", "Locked", "已锁定");
			locked.SubLabel.clear();
			locked.Selected = activeState == 2;
			locked.Disabled = true;
			items.push_back(locked);
			float& scroll = DrivenFloat(ctx, "showcase.listview.scroll", draw, "scroll", 0.0f, 0.0f, 200.0f);
			const ListViewResult list = ListView(ctx, slot.Rect, items,
				24.0f * slot.Scale * slot.Density, scroll, theme, id);
			if (list.KeyMoveTo >= 0)
				activeState = list.KeyMoveTo;
		}


void ShowGridView(const WuiComponentDraw& draw){
			WuiContext& ctx = *draw.Context;
			const WuiTheme& theme = *draw.Theme;
			const Slot slot = Canvas(draw, *draw.Theme, 230.0f, 96.0f);
			const WuiId id = BeginShowcase(draw, "gridview", "Grid View", slot.Rect);
			PseudoState pseudo(draw, id, slot.Rect);
			const bool disabled = DisabledFor(draw);
			int64_t& activeState = DrivenInt(ctx, "showcase.gridview.active", draw, "active", 0, 0, 63);
			const int rowCount = static_cast<int>(std::max<int64_t>(0,
				DrivenInt(ctx, "showcase.gridview.count", draw, "rowCount", 6, 0, 1000)));
			std::vector<GridViewItem> items;
			items.reserve(static_cast<size_t>(rowCount));
			for (int i = 0; i < rowCount; ++i)
			{
				GridViewItem item;
				item.Id = HashId((std::string("showcase.gridview.item.") + std::to_string(i)).c_str());
				item.Label = LocalizedText(draw, "label", "Icon", "图标") + std::to_string(i + 1);
				item.Selected = activeState == i;
				item.Disabled = disabled || (rowCount > 1 && i == rowCount - 1);
				items.push_back(std::move(item));
			}
			float& scroll = DrivenFloat(ctx, "showcase.gridview.scroll", draw, "scroll", 0.0f, 0.0f, 400.0f);
			if (draw.State == "scrolled")
				scroll = 24.0f;
			const float cellW = DrivenFloat(ctx, "showcase.gridview.cellW", draw, "cellW", 60.0f, 8.0f, 512.0f)
				* slot.Scale;
			const float cellH = DrivenFloat(ctx, "showcase.gridview.cellH", draw, "cellH", 24.0f, 8.0f, 256.0f)
				* slot.Scale;
			const GridViewResult grid = GridView(ctx, slot.Rect, items, cellW, cellH, scroll, theme);
			if (grid.Clicked >= 0)
				activeState = grid.Clicked;
		}


void ShowTableHeader(const WuiComponentDraw& draw){
			WuiContext& ctx = *draw.Context;
			const WuiTheme& theme = *draw.Theme;
			const Slot slot = Canvas(draw, *draw.Theme, 260.0f);
			const WuiId id = BeginShowcase(draw, "table.header", "Table Header", slot.Rect);
			PseudoState pseudo(draw, id, slot.Rect);
			const std::vector<std::string> columns = OptionList(draw, "columns", { "Name", "Type", "Size" });
			std::vector<float> widths;
			widths.reserve(columns.size());
			for (size_t i = 0; i < columns.size(); ++i)
				widths.push_back(slot.Rect.W / static_cast<float>(columns.size()));
			int64_t& sortState = DrivenInt(ctx, "showcase.table.sort", draw, "sort", 0, 0,
				static_cast<int64_t>(columns.size()) - 1);
			int sortColumn = static_cast<int>(sortState);
			bool ascending = BoolProperty(draw, "ascending", true);
			TableHeader(ctx, id, slot.Rect, columns, widths, sortColumn, ascending, theme);
			sortState = sortColumn;
			const float rowHeight = 22.0f * slot.Scale;
			const WuiRect row { slot.Rect.X, slot.Rect.Y + slot.Rect.H, slot.Rect.W, rowHeight };
			if (row.Y + row.H <= draw.Rect.Y + draw.Rect.H)
			{
				PanelBackground(ctx, row, theme.PanelBg, 0.0f);
				for (size_t i = 0; i < columns.size(); ++i)
				{
					const WuiRect cell = TableCell(row, widths, 0, i, rowHeight);
					Label(ctx, { cell.X + 6.0f, cell.Y + 4.0f },
						i == 0 ? LocalizedText(draw, "row", "Icon.png", "图标.png") : std::string("-"),
						theme.TextMuted, theme.FontSizeSmall);
				}
			}
		}


void ShowScrollArea(const WuiComponentDraw& draw){
			WuiContext& ctx = *draw.Context;
			const WuiTheme& theme = *draw.Theme;
			const Slot slot = Canvas(draw, *draw.Theme, 220.0f, 96.0f);
			const WuiId id = BeginShowcase(draw, "scrollarea", "Scroll Area", slot.Rect);
			PseudoState pseudo(draw, id, slot.Rect);
			const float rowHeight = 24.0f * slot.Scale;
			const float contentHeight = rowHeight * 8.0f + 8.0f;
			float& scroll = DrivenFloat(ctx, "showcase.scrollarea.scroll", draw, "scroll", 0.0f, 0.0f, 400.0f);
			if (draw.State == "scrolled")
				scroll = rowHeight * 3.0f;
			if (BeginScrollArea(ctx, slot.Rect, contentHeight, scroll, theme, id))
			{
				for (int i = 0; i < 8; ++i)
				{
					const WuiRect row { slot.Rect.X + 4.0f, slot.Rect.Y + 4.0f + rowHeight * static_cast<float>(i) - scroll,
						std::max(0.0f, slot.Rect.W - 8.0f), rowHeight };
					if (row.Y + row.H < slot.Rect.Y || row.Y > slot.Rect.Y + slot.Rect.H)
						continue;
					HoverRow(ctx, row, ctx.IsHovered(row), i == 2, theme, 3.0f);
					Label(ctx, { row.X + 8.0f, row.Y + 4.0f },
						LocalizedText(draw, "rowPrefix", "Row ", "行号 ") + std::to_string(i + 1),
						theme.Text, theme.FontSizeSmall);
				}
				EndScrollArea(ctx);
			}
		}


void ShowModal(const WuiComponentDraw& draw){
			WuiContext& ctx = *draw.Context;
			const WuiTheme& theme = *draw.Theme;
			const Slot slot = Canvas(draw, *draw.Theme, 360.0f, 160.0f);
			const WuiId id = BeginShowcase(draw, "modal", "Modal Dialog", slot.Rect);
			PseudoState pseudo(draw, id, slot.Rect);

			const WuiRect frame = slot.Rect;

			// 绘制自包含模态对话框卡片（展示态，不劫持全屏遮罩）
			PanelBackground(ctx, frame, theme.PanelBg, 6.0f);
			HighlightOutline(ctx, frame, theme.Border, 6.0f, 1.0f);

			// 标题栏
			std::string title = LocalizedText(draw, "title", "Delete entity?", "确定删除此实体？");
			if (title == "Delete entity?" || title == "Delete Entity?")
				if (IsChinese(draw)) title = "确定删除此实体？";
			Label(ctx, { frame.X + 16.0f, frame.Y + 14.0f }, title, theme.Text, 15.0f);

			// 正文说明
			std::string message = LocalizedText(draw, "message", "This action cannot be undone.", "此操作无法撤销，确定要继续吗？");
			if (message == "This action cannot be undone." || message == "This cannot be undone.")
				if (IsChinese(draw)) message = "此操作无法撤销，确定要继续吗？";
			Label(ctx, { frame.X + 16.0f, frame.Y + 50.0f }, message, theme.TextMuted, theme.FontSizeSmall);

			// 底部操作按钮
			const float buttonWidth = std::min(88.0f, (frame.W - 48.0f) * 0.5f);
			const float buttonH = 26.0f;
			const float buttonY = frame.Y + frame.H - buttonH - 14.0f;

			std::string cancelText = LocalizedText(draw, "cancel", "Cancel", "取消");
			if (cancelText == "Cancel" && IsChinese(draw)) cancelText = "取消";
			const WuiRect cancelRect { frame.X + frame.W - 14.0f - buttonWidth * 2.0f - 8.0f, buttonY, buttonWidth, buttonH };
			if (Button(ctx, ShellId("modal.cancel"), cancelRect, cancelText, theme))
			{
				ctx.RecordOp("gallery", "showcase", "modal.cancel", "clicked");
			}

			std::string confirmText = LocalizedText(draw, "confirm", "Confirm", "确定");
			if (confirmText == "Confirm" && IsChinese(draw)) confirmText = "确定";
			const WuiRect confirmRect { frame.X + frame.W - 14.0f - buttonWidth, buttonY, buttonWidth, buttonH };
			if (Button(ctx, ShellId("modal.confirm"), confirmRect, confirmText, theme))
			{
				ctx.RecordOp("gallery", "showcase", "modal.confirm", "clicked");
			}
		}


void ShowSectionHeader(const WuiComponentDraw& draw){
			WuiContext& ctx = *draw.Context;
			const WuiTheme themed = ThemedFor(draw, *draw.Theme);
			const Slot slot = Canvas(draw, *draw.Theme, 220.0f);
			const WuiId id = BeginShowcase(draw, "sectionheader", "Section Header", slot.Rect);
			(void)id;
			SectionHeader(ctx, slot.Rect, MaybeLongText(draw, LocalizedText(draw, "title", "Transform", "空间变换")),
				themed.Text, themed, 15.0f * slot.Scale);
		}


void ShowTooltip(const WuiComponentDraw& draw){
			WuiContext& ctx = *draw.Context;
			const WuiTheme& theme = *draw.Theme;
			const Slot slot = Canvas(draw, *draw.Theme, 150.0f);
			const WuiId id = BeginShowcase(draw, "tooltip", "Tooltip", slot.Rect);
			(void)id;
			const WuiInputState saved = ctx.Input();
			ctx.Input().MousePos = { slot.Rect.X + slot.Rect.W * 0.5f, slot.Rect.Y + slot.Rect.H * 0.5f };
			Label(ctx, { slot.Rect.X + 6.0f, slot.Rect.Y + 4.0f },
				LocalizedText(draw, "label", "Hover me", "悬停预览"), theme.Text, theme.FontSizeSmall);
			Tooltip(ctx, slot.Rect, LocalizedText(draw, "tooltip",
				"Adds a new entity to the current scene.", "在当前场景中添加一个新实体"));
			DrawTooltip(ctx, theme);
			ctx.Input() = saved;
		}


void ShowBreadcrumb(const WuiComponentDraw& draw){
			WuiContext& ctx = *draw.Context;
			const WuiTheme themed = ThemedFor(draw, *draw.Theme);
			const Slot slot = Canvas(draw, *draw.Theme, 230.0f);
			const WuiId id = BeginShowcase(draw, "breadcrumb", "Breadcrumb", slot.Rect);
			const std::string path = TextProperty(draw, "path", "assets/textures/icon.png");
			Breadcrumb(ctx, slot.Rect, path, themed, id);
		}


void ShowContextMenu(const WuiComponentDraw& draw){
			WuiContext& ctx = *draw.Context;
			const WuiTheme& theme = *draw.Theme;
			const Slot slot = Canvas(draw, *draw.Theme, 172.0f, 96.0f);
			const WuiId id = BeginShowcase(draw, "contextmenu", "Context Menu", slot.Rect);
			if (!ctx.IsPopupOpen(id))
				ctx.OpenPopup(id);
			WuiRect panel {};
			if (BeginContextMenu(ctx, id, { slot.Rect.X, slot.Rect.Y }, slot.Rect.W, 4, &panel, theme))
			{
				const float itemHeight = 22.0f;
				float y = panel.Y + 4.0f;
				ContextMenuItem(ctx, ShellId("contextmenu.copy"), { panel.X + 4.0f, y, panel.W - 8.0f, itemHeight },
					LocalizedText(draw, "copy", "Copy", "Copy"), theme);
				y += itemHeight;
				ContextMenuToggleItem(ctx, ShellId("contextmenu.visible"), { panel.X + 4.0f, y, panel.W - 8.0f, itemHeight },
					LocalizedText(draw, "visible", "Visible", "Visible"), true, theme);
				y += itemHeight;
				ContextMenuSeparator(ctx, { panel.X + 4.0f, y, panel.W - 8.0f, itemHeight * 0.5f }, theme);
				y += itemHeight * 0.5f;
				ContextMenuItem(ctx, ShellId("contextmenu.delete"), { panel.X + 4.0f, y, panel.W - 8.0f, itemHeight },
					LocalizedText(draw, "delete", "Delete", "Delete"), theme, !DisabledFor(draw));
				EndContextMenu(ctx, id, panel, theme);
			}
		}


void ShowEmptyState(const WuiComponentDraw& draw){
			WuiContext& ctx = *draw.Context;
			const WuiTheme& theme = *draw.Theme;
			const WuiRect rect { draw.Rect.X, draw.Rect.Y, std::min(draw.Rect.W, 280.0f), std::min(draw.Rect.H, 120.0f) };
			const WuiId id = BeginShowcase(draw, "empty.state", "Empty State", rect);
			(void)id;
			const bool bare = draw.State == "empty";
			EmptyState(ctx, rect,
				bare ? std::string() : std::string("*"),
				LocalizedText(draw, "title", "No assets yet", "No assets yet"),
				LocalizedText(draw, "hint", "Import a texture or a model to get started.", "Import a texture or model to get started."),
				bare ? std::string() : LocalizedText(draw, "action", "Import", "Import"),
				ShellId("empty.state.action"), theme);
		}


void ShowProgress(const WuiComponentDraw& draw){
			WuiContext& ctx = *draw.Context;
			const WuiTheme& theme = *draw.Theme;
			const Slot slot = Canvas(draw, *draw.Theme, 200.0f, 12.0f);
			const WuiId id = BeginShowcase(draw, "progress", "Progress Bar", slot.Rect);
			(void)id;
			auto progress = std::make_shared<WuiProgress>();
			progress->Fraction = DrivenFloat(ctx, "showcase.progress.value", draw, "value", 0.45f, 0.0f, 1.0f);
			progress->TrackColor = theme.ContentBg;
			progress->FillColor = DisabledFor(draw) ? theme.TextDisabled : theme.Accent;
			LayoutWidgetTree(progress, slot.Rect);
			WuiPaintContext paint(ctx);
			progress->Paint(paint);
		}


void ShowSpinner(const WuiComponentDraw& draw){
			WuiContext& ctx = *draw.Context;
			const WuiTheme& theme = *draw.Theme;
			const Slot slot = Canvas(draw, theme, 32.0f, 32.0f);
			const WuiId id = BeginShowcase(draw, "spinner", "Spinner", slot.Rect);
			(void)id;
			auto spinner = std::make_shared<WuiSpinner>();
			spinner->Speed = DrivenFloat(ctx, "showcase.spinner.speed", draw, "speed", 5.5f, 0.5f, 20.0f);
			spinner->StrokeWidth = DrivenFloat(ctx, "showcase.spinner.strokeWidth", draw, "strokeWidth", 2.8f, 1.0f, 8.0f);
			spinner->TrackColor = { theme.Border.R, theme.Border.G, theme.Border.B, 0.55f };
			spinner->Color = DisabledFor(draw) ? theme.TextDisabled : theme.Accent;
			LayoutWidgetTree(spinner, slot.Rect);
			WuiPaintContext paint(ctx);
			spinner->Paint(paint);
		}


void ShowPlot(const WuiComponentDraw& draw){
			WuiContext& ctx = *draw.Context;
			const WuiTheme& theme = *draw.Theme;
			const Slot slot = Canvas(draw, theme, 240.0f, 96.0f);
			const WuiId id = BeginShowcase(draw, "plot", "Plot", slot.Rect);
			(void)id;
			static const float kFrameMs[] = {
				8.1f, 7.6f, 8.4f, 9.0f, 8.2f, 7.9f, 8.8f, 9.6f, 10.2f, 9.1f, 8.5f, 8.0f,
				7.7f, 8.3f, 9.4f, 10.8f, 12.1f, 11.4f, 9.9f, 8.9f, 8.1f, 7.8f, 8.6f, 9.2f,
				10.5f, 13.7f, 16.4f, 14.2f, 11.8f, 10.1f, 9.3f, 8.7f, 8.2f, 7.9f, 8.5f, 9.8f,
				11.2f, 10.6f, 9.4f, 8.8f, 8.3f, 8.0f, 8.6f, 9.1f, 9.9f, 10.4f, 9.6f, 8.9f };
			static const float kSecond[] = {
				5.2f, 5.5f, 5.9f, 6.4f, 7.0f, 7.7f, 8.5f, 9.4f, 10.4f, 11.5f, 12.7f, 12.1f,
				11.4f, 10.8f, 10.3f, 9.9f, 9.6f, 9.4f, 9.3f, 9.3f, 9.4f, 9.6f, 9.9f, 10.3f,
				10.8f, 11.4f, 12.1f, 11.6f, 11.0f, 10.5f, 10.1f, 9.8f, 9.6f, 9.5f, 9.5f, 9.6f,
				9.8f, 10.1f, 10.5f, 11.0f, 11.6f, 12.3f, 11.7f, 11.2f, 10.8f, 10.5f, 10.3f, 10.2f };
			auto plot = std::make_shared<WuiPlot>();
			plot->Samples = kFrameMs;
			plot->SampleCount = sizeof(kFrameMs) / sizeof(kFrameMs[0]);
			plot->Samples2 = kSecond;
			plot->SampleCount2 = sizeof(kSecond) / sizeof(kSecond[0]);
			plot->Style = (draw.State == "bars"
				|| TrimmedLower(TextProperty(draw, "style", "Line")) == "bars")
				? WuiPlot::Kind::Bars : WuiPlot::Kind::Line;
			plot->MinValue = DrivenFloat(ctx, "showcase.plot.minValue", draw, "minValue", 0.0f, 0.0f, 1000.0f);
			plot->MaxValue = DrivenFloat(ctx, "showcase.plot.maxValue", draw, "maxValue", 0.0f, 0.0f, 1000.0f);
			plot->WarnThreshold = DrivenFloat(ctx, "showcase.plot.warnThreshold", draw, "warnThreshold",
				16.0f, -1.0f, 1000.0f);
			plot->MinHeight = DrivenFloat(ctx, "showcase.plot.minHeight", draw, "minHeight",
				96.0f, 40.0f, 320.0f) * slot.Scale;
			const glm::vec4 line = DrivenColor(ctx, "showcase.plot.lineColor", draw, "lineColor",
				{ 0.30f, 0.70f, 1.00f, 1.00f });
			plot->LineColor = WuiColor { line.r, line.g, line.b, line.a };
			const glm::vec4 fill = DrivenColor(ctx, "showcase.plot.fillColor", draw, "fillColor",
				{ 0.30f, 0.70f, 1.00f, 0.18f });
			plot->FillColor = WuiColor { fill.r, fill.g, fill.b, fill.a };
			const glm::vec4 grid = DrivenColor(ctx, "showcase.plot.gridColor", draw, "gridColor",
				{ 1.00f, 1.00f, 1.00f, 0.08f });
			plot->GridColor = WuiColor { grid.r, grid.g, grid.b, grid.a };
			const glm::vec4 warn = DrivenColor(ctx, "showcase.plot.thresholdColor", draw, "thresholdColor",
				{ 1.00f, 0.45f, 0.35f, 0.90f });
			plot->ThresholdColor = WuiColor { warn.r, warn.g, warn.b, warn.a };
			plot->Guides[0] = { 10.0f, { 0.45f, 0.85f, 0.45f, 0.55f } };
			plot->Guides[1] = { 14.0f, { 0.95f, 0.80f, 0.45f, 0.55f } };
			plot->GuideCount = 2;
			PaintRetained(draw, plot, slot.Rect);
		}


void ShowCodeEditor(const WuiComponentDraw& draw){
			WuiContext& ctx = *draw.Context;
			const Slot slot = Canvas(draw, *draw.Theme, 280.0f, 104.0f);
			const WuiId id = BeginShowcase(draw, "codeeditor", "Code Editor", slot.Rect);
			PseudoState pseudo(draw, id, slot.Rect);
			WuiTextBuffer& buffer = ctx.Persist<WuiTextBuffer>(HashId("showcase.codeeditor.buffer"), WuiTextBuffer {});
			if (buffer.Text().empty())
				buffer.SetText("local player = World.Entity('Player')\nplayer:SetPosition(0, 1, 0)\n");
			WuiCodeEditorOptions options;
			options.FontSize = 13.0f * slot.Scale;
			options.LineHeight = 19.0f * slot.Scale;
			options.ReadOnly = DisabledFor(draw, "readonly");
			options.ErrorLine = draw.State == "error" ? 1 : -1;
			options.CompletionIdPrefix = "showcase.codeeditor.suggest";
			CodeEditor(ctx, id, slot.Rect, buffer, options);
		}

}
}
