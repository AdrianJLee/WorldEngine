#include "WUI/Common/EditorViewState.h"
#include "WUI/Panels/UiThemeEditorPanel.h"
#include "WUI/Panels/UiThemeDocumentSession.h"
#include "WUI/Common/AssetReferenceField.h"
#include "World/Core/KeyCodes.h"
#include "World/Renderer/TextureAtlas.h"
#include "World/UI/UiNodeRegistry.h"
#include "World/UI/UiPainter.h"
#include "World/UI/UiResponsive.h"
#include "World/UI/UiThemePackages.h"
#include "World/Utils/Paths.h"
#include "World/WUI/Widgets/WuiChrome.h"
#include "World/WUI/WuiLocalization.h"
#include "World/WUI/WuiResetField.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cctype>
#include <set>
#include <sstream>

namespace World
{
	namespace
	{
		namespace fs = std::filesystem;
		using Rect = Wui::WuiRect;
		using Color = Wui::WuiColor;
		using Property = Wui::WuiComponentProperty;
		using Kind = Property::Kind;
		using Session = UiThemeDocumentSession;

		std::string Number(float n)
		{
			std::ostringstream out;
			out.imbue(std::locale::classic());
			out << n;
			return out.str();
		}

		std::string Extension(const std::string& path)
		{
			auto ext = fs::u8path(path).extension().u8string();
			for (auto& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
			return ext;
		}

		std::string Scalar(const YAML::Node& node, const std::string& key, const std::string& fallback = {})
		{
			return node && node.IsMap() && node[key] && node[key].IsScalar() ? node[key].Scalar() : fallback;
		}

		void Literal(Wui::WuiContext& ctx, const Rect& rect, const std::string& text, Color color, float size)
		{
			Wui::LiteralLabel(ctx, rect, text, color, size);
		}

		void Readout(Wui::WuiContext& ctx, Wui::WuiId id, Rect rect, const std::string& label, const std::string& value)
		{
			Wui::WuiAccessNode access;
			access.Id = id;
			access.Window = ctx.WindowKey();
			access.Panel = ctx.PanelId();
			access.Kind = "label";
			access.Label = label;
			access.Value = value;
			access.Rect = ctx.ClippedRect(rect);
			access.Visible = access.Rect.W > 0 && access.Rect.H > 0;
			access.Interactive = false;
			Wui::WuiAccessibility::Get().Register(access);
		}

		Property Numeric(const std::string& key, float value, float low, float high, float step, const char* unit)
		{
			Property prop;
			prop.Name = key;
			prop.Type = Kind::Float;
			prop.Min = low;
			prop.Max = high;
			prop.Step = step;
			prop.DefaultNumber = value;
			prop.Unit = unit;
			return prop;
		}

		Property Field(const std::string& key, Kind type, const std::string& fallback = {})
		{
			Property prop;
			prop.Name = key;
			prop.Type = type;
			prop.DefaultText = fallback;
			return prop;
		}

		// The component registry supplies names, types, units and ranges. Controls
		// that inherit a colour show the current game palette, not the editor skin.
		std::string DefaultValue(const Property& prop, const std::string& scope, const Wui::WuiTheme& game)
		{
			const auto& key = prop.Name;
			if (prop.Type == Kind::Float || prop.Type == Kind::Int)
			{
				if (key == "radius")
				{
					if (scope == "Panel" || scope == "Button" || scope == "TextField") return Number(game.Radius);
					if (scope == "Image") return "0";
					if (scope == "ProgressBar" || scope == "Slider") return "4";
				}
				return Number(prop.DefaultNumber);
			}
			if (prop.Type == Kind::Bool) return key == "shadow" && scope == "Label" ? "true" : "false";
			if (prop.Type == Kind::Enum && !prop.Options.empty()) return prop.Options.front();
			if (prop.Type != Kind::Color || scope == "Palette") return prop.DefaultText;
			if (key == "color" || key == "text" || key == "text.default" || key == "text.focus" || key == "knobColor")
				return Wui::FormatComponentColor(game.Text);
			if (key == "text.disabled") return Wui::FormatComponentColor(game.TextDisabled);
			if (key == "text.pressed" || key == "text.hover") return Wui::FormatComponentColor(game.TextBright);
			if (key == "border.hover") return Wui::FormatComponentColor(game.BorderStrong);
			if (key == "border.focus") return Wui::FormatComponentColor(game.FocusRing);
			if (key == "border" || key == "border.default") return Wui::FormatComponentColor(game.Border);
			if (key == "border.disabled") return Wui::FormatComponentColor({ game.Border.R, game.Border.G, game.Border.B, 0.6f });
			if (key == "fillColor" || key == "border.pressed") return Wui::FormatComponentColor(game.Accent);
			if (key == "bg.hover") return Wui::FormatComponentColor(game.ButtonHover);
			if (key == "bg.pressed") return Wui::FormatComponentColor(game.ActiveBg);
			if (key == "bg.disabled" || key == "trackColor") return Wui::FormatComponentColor(game.ContentBg);
			if (key == "bg" && scope != "Button") return Wui::FormatComponentColor(scope == "Panel" ? game.PanelBg : game.ContentBg);
			if (key == "bg" || key == "bg.default" || key == "bg.focus") return Wui::FormatComponentColor(game.ButtonBg);
			return prop.DefaultText;
		}

		std::string StyleLabel(const std::string& name)
		{
			const auto separator = name.find('.');
			const auto base = name.substr(0, separator);
			std::string suffix;
			if (separator != std::string::npos)
			{
				const auto state = name.substr(separator + 1);
				if (state == "default") suffix = Wui::Tr("panel.theme.default", "Default");
				else if (state == "hover") suffix = Wui::Tr("panel.theme.hover", "Hover");
				else if (state == "pressed") suffix = Wui::Tr("panel.theme.pressed", "Pressed");
				else if (state == "focus") suffix = Wui::Tr("panel.theme.focus", "Focus");
				else if (state == "disabled") suffix = Wui::Tr("panel.theme.disabled", "Disabled");
				else return name;
				suffix = " / " + suffix;
			}
			if (base == "bg") return Wui::Tr("panel.theme.background", "Background") + suffix;
			if (base == "border") return Wui::Tr("panel.theme.border", "Border") + suffix;
			if (base == "text") return Wui::Tr("panel.theme.text", "Text") + suffix;
			if (base == "radius") return Wui::Tr("panel.theme.radius", "Corner radius") + suffix;
			if (base == "durationMs") return Wui::Tr("panel.theme.duration", "Transition") + suffix;
			if (base == "fontSize") return Wui::Tr("panel.theme.font_size", "Font size") + suffix;
			if (base == "bold") return Wui::Tr("panel.theme.bold", "Bold") + suffix;
			if (base == "padding") return Wui::Tr("panel.theme.padding", "Padding") + suffix;
			if (base == "shadowSize") return Wui::Tr("panel.theme.shadow_size", "Shadow size") + suffix;
			if (base == "shadowColor") return Wui::Tr("panel.theme.shadow_color", "Shadow color") + suffix;
			if (base == "bevel") return Wui::Tr("panel.theme.bevel", "Bevel") + suffix;
			if (base == "color") return Wui::Tr("panel.theme.text", "Text") + suffix;
			if (base == "align") return Wui::Tr("panel.theme.align", "Alignment") + suffix;
			if (base == "wrap") return Wui::Tr("panel.theme.wrap", "Wrap text") + suffix;
			if (base == "lineHeight") return Wui::Tr("panel.theme.line_height", "Line height") + suffix;
			if (base == "shadow") return Wui::Tr("panel.theme.shadow", "Text shadow") + suffix;
			if (base == "outlineColor") return Wui::Tr("panel.theme.outline_color", "Outline color") + suffix;
			if (base == "outlineSize") return Wui::Tr("panel.theme.outline_size", "Outline width") + suffix;
			if (base == "trackColor") return Wui::Tr("panel.theme.track_color", "Track color") + suffix;
			if (base == "fillColor") return Wui::Tr("panel.theme.fill_color", "Fill color") + suffix;
			if (base == "knobColor") return Wui::Tr("panel.theme.knob_color", "Knob color") + suffix;
			if (base == "boxSize") return Wui::Tr("panel.theme.indicator", "Indicator size") + suffix;
			if (base == "knobSize") return Wui::Tr("panel.theme.knob_size", "Knob size") + suffix;
			if (base == "trackHeight") return Wui::Tr("panel.theme.track_height", "Track height") + suffix;
			if (base == "tint") return Wui::Tr("panel.theme.tint", "Tint") + suffix;
			if (base == "sliceLeft") return Wui::Tr("panel.theme.slice_left", "Left inset") + suffix;
			if (base == "sliceRight") return Wui::Tr("panel.theme.slice_right", "Right inset") + suffix;
			if (base == "sliceTop") return Wui::Tr("panel.theme.slice_top", "Top inset") + suffix;
			if (base == "sliceBottom") return Wui::Tr("panel.theme.slice_bottom", "Bottom inset") + suffix;
			if (base == "sourceLeft") return Wui::Tr("panel.theme.source_left", "Source left") + suffix;
			if (base == "sourceRight") return Wui::Tr("panel.theme.source_right", "Source right") + suffix;
			if (base == "sourceTop") return Wui::Tr("panel.theme.source_top", "Source top") + suffix;
			if (base == "sourceBottom") return Wui::Tr("panel.theme.source_bottom", "Source bottom") + suffix;
			return name;
		}

		struct Inspector
		{
			Wui::WuiContext& Ctx;
			PanelHost& Host;
			const Wui::WuiTheme& Theme;
			Session& Draft;
			const std::string& Owner;
			std::string& Error;
			Rect Body;
			float Y;
			bool Editable;

			Wui::WuiId Id(const std::string& key) const { return Wui::HashId((Owner + "." + key).c_str()); }
			Rect Row(float height = 24)
			{
				const Rect r { Body.X + 8, Y, Body.W - 16, height };
				Y += height + 4;
				return r;
			}
			void Note(const std::string& text, Color color)
			{
				if (!text.empty()) Y += Wui::LabelWrapped(Ctx, { Body.X + 8, Y + 4 }, text, Body.W - 16,
					color, Theme.FontSizeSmall, Theme, 4) + 12;
			}
			bool Action(const std::string& key, const std::string& label, bool enabled, const std::string& tip, bool primary = false)
			{
				return Wui::ButtonEx(Ctx, Id(key), Row(), label, Theme, enabled, primary, tip);
			}
			void Draw(const std::string& scope, const Property& prop, const std::string& label, const std::string& help = {})
			{
				const auto& root = Draft.Root();
				const auto fields = scope.empty() ? root : scope == "Palette" ? root["Palette"] : root["Controls"][scope];
				const bool set = fields && fields[prop.Name].IsDefined();
				const auto fallback = DefaultValue(prop, scope, Draft.Palette());
				auto value = Scalar(fields, prop.Name, fallback);
				const auto key = scope + "." + prop.Name;
				const auto id = Id(key);
				auto type = UI::IsUiTokenRef(value) ? Kind::Text : prop.Type;
				Wui::PropertyRowDesc desc;
				desc.Label = desc.A11yLabel = label;
				desc.A11yValue = value;
				desc.Enabled = desc.A11yEnabled = Editable;
				const auto preset = Draft.PresetValue(scope, prop.Name);
				const auto target = preset.value_or(fallback);
				const auto targetText = target.empty() ? std::string() : "  " + target + prop.Unit;
				const bool modified = Editable && Draft.DiffersFromPreset(scope, prop);
				desc.ResetId = Id(key + ".reset");
				desc.ResetLabel = (preset ? Wui::Tr("panel.theme.restore_preset", "Restore theme preset")
					: Wui::Tr("panel.theme.reset", "Restore inherited value")) + "  " + label;
				desc.ResetTooltip = desc.ResetLabel + targetText;
				if (modified)
					desc.ResetTooltip += "\n" + Wui::Tr("wui.prop.reset.current", "Current") + "  " + value + prop.Unit;
				desc.Tooltip = help.empty() ? key : help;
				if (!target.empty()) desc.Tooltip += "\n" + (preset ? Wui::Tr("panel.theme.preset", "Theme preset")
					: Wui::Tr("panel.theme.inherited", "Inherited")) + targetText;
				const bool stacked = Body.W < 272;
				desc.LabelWidth = stacked ? Body.W - 16 : std::min(132.0f, (Body.W - 16) * 0.40f);
				desc.FieldHeight = 24;
				auto row = Wui::PropertyRow(Ctx, Id(key + ".row"), Row(stacked ? 20 : 24), desc, Theme);
				if (stacked) row.FieldRect = Row();
				auto rect = row.FieldRect;
				Color color;
				if (type == Kind::Color && !Wui::ParseComponentColor(value, color)) type = Kind::Text;
				if (!Editable)
				{
					if (type == Kind::Color && rect.W > 24)
					{
						Wui::PanelBackground(Ctx, { rect.X, rect.Y + 4, 16, 16 }, color, Theme.Radius);
						rect.X += 20;
						rect.W -= 20;
					}
					Literal(Ctx, rect, value + prop.Unit, Theme.Text, Theme.FontSizeSmall);
					return;
				}
				const auto split = Wui::SplitResetField(rect);
				rect = split.Field;
				bool changed = false;
				if (type == Kind::Color)
				{
					glm::vec4 rgba { color.R, color.G, color.B, color.A };
					if (Wui::ColorField(Ctx, id, rect, rgba, Theme))
					{
						value = Wui::FormatComponentColor({ rgba.r, rgba.g, rgba.b, rgba.a });
						changed = true;
					}
				}
				else if (type == Kind::Bool)
				{
					bool flag = set ? fields[prop.Name].as<bool>(value == "1") : value == "true";
					if (Wui::Checkbox(Ctx, id, rect, "", flag, Theme))
					{
						value = flag ? "true" : "false";
						changed = true;
					}
				}
				else if ((type == Kind::Float || type == Kind::Int) && prop.Max > prop.Min)
				{
					const float step = type == Kind::Int ? 1.0f : std::max(prop.Step, 0.001f);
					float n = set ? fields[prop.Name].as<float>(prop.DefaultNumber) : std::stof(fallback);
					if (!std::isfinite(n)) n = prop.DefaultNumber;
					Wui::WuiNumberStyle style;
					style.Unit = prop.Unit.c_str();
					style.Decimals = step >= 1.0f ? 0 : 2;
					if (Wui::DragBarFloat(Ctx, id, rect, n, prop.Min, prop.Max, Theme, style) && std::isfinite(n))
					{
						value = Number(std::clamp(std::round(n / step) * step, prop.Min, prop.Max));
						changed = true;
					}
				}
				else if (type == Kind::Enum && !prop.Options.empty())
				{
					auto found = std::find(prop.Options.begin(), prop.Options.end(), value);
					int index = found == prop.Options.end() ? -1 : static_cast<int>(found - prop.Options.begin());
					if (Wui::Combo(Ctx, id, rect, label, prop.Options, index, Theme) &&
						index >= 0 && static_cast<size_t>(index) < prop.Options.size())
					{
						value = prop.Options[index];
						changed = true;
					}
				}
				else
				{
					const auto before = value;
					const Wui::TextFieldA11y info { label, fallback };
					bool cancelled = false;
					Wui::TextField(Ctx, id, rect, value, Theme, &cancelled, &info);
					if (Ctx.Focus() == id) Ctx.SetTextInputActive(true, true);
					if (cancelled) Draft.CancelGesture(id);
					changed = !cancelled && value != before;
				}
				// Draw the suffix after the input, so a pending focus-loss commit
				// cannot overwrite a simultaneous restore. Keep it on the value line.
				if (Wui::ResetFieldEnd(Ctx, desc.ResetId, split.Reset, modified, modified, Theme,
					desc.ResetLabel, desc.ResetTooltip, type != Kind::Bool))
				{
					if (Draft.RestorePreset(scope, prop, Error))
						Wui::DiscardResetDraft(Ctx, id);
					return;
				}
				if (modified && Ctx.IsHovered(split.Reset) && !target.empty())
					Wui::ResetValueTooltip(Ctx, split.Reset, desc.ResetLabel, value + prop.Unit,
						target + prop.Unit, type == Kind::Color);
				if (changed) Draft.EditField(scope, prop, value, id, Error);
			}

			void General()
			{
				Draw({}, Field("Name", Kind::Text), Wui::Tr("panel.theme.name", "Name"),
					Wui::Tr("panel.theme.name_tip", "Display name. Editing this leaves the path and identity unchanged."));
				Draw({}, Numeric("Radius", 4, 0, 64, 1, "px"), Wui::Tr("panel.theme.radius", "Corner radius"),
					Wui::Tr("panel.theme.radius_tip", "Default corner radius for panels and buttons."));
				Draw({}, Numeric("DurationMs", 120, 0, 2000, 1, "ms"), Wui::Tr("panel.theme.duration", "Transition"),
					Wui::Tr("panel.theme.duration_tip", "Time for a control to change state. Use 0 to disable motion."));
				Draw({}, Field("HighContrast", Kind::Bool), Wui::Tr("panel.theme.contrast", "High contrast"),
					Wui::Tr("panel.theme.contrast_tip", "Enhance text and focus outlines unless the page overrides this setting."));
				Draw({}, Field("FlatSurfaces", Kind::Bool), Wui::Tr("panel.theme.flat", "Flat surfaces"),
					Wui::Tr("panel.theme.flat_tip", "Remove decorative bevels and gradients."));
				const auto id = Scalar(Draft.Root(), "Id");
				if (!id.empty()) Literal(Ctx, Row(), id, Theme.TextMuted, Theme.FontSizeSmall);
			}

			void Palette()
			{
				const Wui::WuiTheme base;
				const auto swatch = [&](const char* name, const std::string& label, Color color) {
					Draw("Palette", Field(name, Kind::Color, Wui::FormatComponentColor(color)), label,
						Wui::Tr("panel.theme.color_tip", "Choose a color and opacity, or enter #RRGGBBAA.") + "  " + name);
				};
				swatch("Panel", Wui::Tr("panel.theme.panel", "Panel"), base.PanelBg);
				swatch("Surface", Wui::Tr("panel.theme.surface", "Surface"), base.ContentBg);
				swatch("Button", Wui::Tr("panel.theme.button", "Button"), base.ButtonBg);
				swatch("Hover", Wui::Tr("panel.theme.hover", "Hover"), base.ButtonHover);
				swatch("Pressed", Wui::Tr("panel.theme.pressed", "Pressed"), base.ActiveBg);
				swatch("Border", Wui::Tr("panel.theme.border", "Border"), base.Border);
				swatch("StrongBorder", Wui::Tr("panel.theme.strong", "Strong border"), base.BorderStrong);
				swatch("Text", Wui::Tr("panel.theme.text", "Text"), base.Text);
				swatch("Muted", Wui::Tr("panel.theme.muted", "Muted text"), base.TextMuted);
				swatch("Disabled", Wui::Tr("panel.theme.disabled", "Disabled"), base.TextDisabled);
				swatch("Accent", Wui::Tr("panel.theme.accent", "Accent"), base.Accent);
				swatch("Focus", Wui::Tr("panel.theme.focus", "Focus"), base.FocusRing);
			}

			void Art(const std::string& type)
			{
				const bool image = type == "Image";
				const auto props = Draft.Root()["Controls"][type];
				const std::string field = image ? "atlas" : "skin";
				auto asset = Scalar(props, field);
				auto sprite = Scalar(props, "sprite");
				const auto name = image ? Wui::Tr("panel.theme.atlas", "Default image atlas") : Wui::Tr("panel.theme.skin", "Artwork or atlas sprite");
				Editor::AssetFieldOptions options;
				options.Owner = Owner + "." + type + "." + field;
				options.Enabled = Editable;
				options.Extensions = image ? ".watlas" : ".wtex|.png|.jpg|.jpeg|.bmp|.tga|.watlas";
				options.Sprite = image ? nullptr : &sprite;
				options.Tooltip = image ? Wui::Tr("panel.theme.atlas_tip", "Image nodes choose a sprite by name from this atlas.")
					: Wui::Tr("panel.theme.skin_tip", "Select a texture or an atlas sprite. Clear to use the palette.");
				Literal(Ctx, Row(20), name, Theme.TextMuted, Theme.FontSizeSmall);
				if (Editor::AssetReferenceField(Ctx, Id(type + ".art"), Row(28), name, asset, options, Host) && Editable)
				{
					std::vector<Session::Change> changes { { field, asset.empty() ? std::nullopt : std::make_optional(asset) } };
					if (!image)
					{
						if (Extension(asset) == ".watlas")
						{
							const auto atlas = TextureAtlas::GetOrLoad(asset);
							if (atlas && sprite.empty() && atlas->GetSubTextureCount())
							{
								sprite = type == "Panel" ? "panel" : "button";
								if (!atlas->FindSubTexture(sprite)) sprite = atlas->GetAllSubTextures().front().Name;
							}
							if (!atlas || !atlas->FindSubTexture(sprite))
							{
								Error = Wui::Tr("panel.theme.bad_art", "Invalid artwork or sprite") + "  " + asset;
								return;
							}
						}
						else sprite.clear();
						changes.emplace_back("sprite", sprite.empty() ? std::nullopt : std::make_optional(sprite));
					}
					Draft.Edit(type, changes, 0, Error);
				}
				if (image) Note(options.Tooltip, Theme.TextMuted);
			}

			void Overrides(std::string& type)
			{
				std::vector<std::string> types { "Button", "Panel", "Label", "Image", "ProgressBar", "Slider", "Checkbox", "Toggle", "TextField" };
				for (const auto& item : Draft.Root()["Controls"])
				{
					const auto key = item.first.Scalar();
					if (std::find(types.begin(), types.end(), key) == types.end()) types.push_back(key);
				}
				const auto found = std::find(types.begin(), types.end(), type);
				int selected = found == types.end() ? 0 : static_cast<int>(found - types.begin());
				Wui::Combo(Ctx, Id("type"), Row(), Wui::Tr("panel.theme.control", "Control type"), types, selected, Theme);
				type = types.at(std::clamp(selected, 0, static_cast<int>(types.size()) - 1));
				const bool skin = type == "Button" || type == "Panel";
				if (skin || type == "Image") Art(type);
				const auto current = Draft.Root()["Controls"][type];
				std::set<std::string> shown;
				const auto draw = [&](const Property& prop) {
					if (!shown.insert(prop.Name).second) return;
					Draw(type, prop, StyleLabel(prop.Name), prop.Doc);
				};
				if (const auto* control = UI::UiNodeRegistry::Component(type))
					for (const auto& prop : control->Properties)
						if (prop.Group == Wui::WuiComponentPropertyGroup::Style && !prop.EditorHidden)
							draw(prop);
				if (skin || type == "Image")
				{
					if (skin) { shown.insert("skin"); shown.insert("sprite"); }
					else shown.insert("atlas");
					for (const auto* key : { "sliceLeft", "sliceRight", "sliceTop", "sliceBottom",
						"sourceLeft", "sourceRight", "sourceTop", "sourceBottom" })
						draw(Numeric(key, 0, 0, 4096, 1, "px"));
				}
				if (type == "Toggle" || type == "Checkbox" || type == "Slider")
					for (const auto* key : { "boxSize", "knobSize", "trackHeight" })
						if (const auto* prop = UI::UiNodeRegistry::FindProperty(type, key)) draw(*prop);
				if (type == "Button" || type == "ProgressBar")
					draw(Numeric("durationMs", Draft.Palette().AnimFastMs, 0, 2000, 1, "ms"));
				if (current && current.IsMap())
					for (const auto& entry : current)
					{
						const auto key = entry.first.Scalar();
						if (!shown.count(key)) draw(Field(key, Kind::Text));
					}
				Note(Wui::Tr("panel.theme.inheritance", "Reset restores the original preset or inheritance. Local page and node styles take priority."), Theme.TextMuted);
			}
		};

		// A real layout, with five simultaneous state samples. The public runtime
		// paint path controls typography, art, nine-slicing, motion and contrast.
		UI::UiDocument Showcase(const Session& draft)
		{
			UI::UiDocument doc;
			doc.Screen = "themePreview";
			doc.Design.Resolution = { 520, 348 };
			const auto add = [&](const std::string& type, const std::string& id, Rect box, std::vector<UI::UiProp> props) {
				UI::UiNode node;
				node.Id = id;
				node.Type = type;
				node.Anchor.Pivot = { 0, 0 };
				node.Anchor.Size = { box.W, box.H };
				node.Anchor.Offset = { box.X, box.Y };
				node.Props = std::move(props);
				doc.Nodes.push_back(std::move(node));
			};
			add("Panel", "panel", { 8, 8, 504, 332 }, {});
			add("Label", "title", { 32, 24, 456, 32 }, {
				{ "text", Wui::Tr("panel.theme.samples", "Control states") } });
			const auto button = [&](const char* id, float x, float y, std::string label, bool disabled = false) {
				add("Button", id, { x, y, 144, 44 }, { { "label", std::move(label) }, { "disabled", disabled ? "true" : "false" } });
			};
			button("normal", 32, 68, Wui::Tr("panel.theme.default", "Default"));
			button("hover", 188, 68, Wui::Tr("panel.theme.hover", "Hover"));
			button("pressed", 344, 68, Wui::Tr("panel.theme.pressed", "Pressed"));
			button("focus", 32, 124, Wui::Tr("panel.theme.focus", "Focus"));
			button("disabled", 188, 124, Wui::Tr("panel.theme.disabled", "Disabled"), true);
			const auto path = Scalar(draft.Root()["Controls"]["Image"], "atlas");
			if (!path.empty() && !UI::IsUiTokenRef(path))
			{
				const auto atlas = TextureAtlas::GetOrLoad(path);
				if (atlas && atlas->GetSubTextureCount())
				{
					const auto& sprites = atlas->GetAllSubTextures();
					const auto n = std::min<size_t>(sprites.size(), 3);
					for (size_t i = 0; i < n; ++i)
						add("Image", "icon" + std::to_string(i), { 348 + i * 48.0f, 128, 36, 36 },
							{ { "sprite", sprites[sprites.size() - n + i].Name } });
				}
			}
			add("ProgressBar", "progress", { 32, 192, 456, 20 }, { { "value", "0.64" } });
			add("Toggle", "toggle", { 32, 228, 208, 32 }, {
				{ "label", Wui::Tr("panel.theme.sound", "Sound effects") }, { "value", "true" } });
			add("Checkbox", "check", { 268, 228, 220, 32 }, {
				{ "label", Wui::Tr("panel.theme.hints", "Show hints") }, { "checked", "true" } });
			add("Slider", "volume", { 32, 276, 212, 32 }, { { "value", "0.4" } });
			add("TextField", "field", { 268, 276, 220, 32 }, {
				{ "placeholder", Wui::Tr("panel.theme.player", "Player name") } });
			return doc;
		}
	}

	struct UiThemeEditorPanel::State
	{
		explicit State(const std::string& path)
			: Logical(path), Panel("ui_theme:" + path), Title(fs::u8path(path).filename().u8string()),
			Package(Extension(path) == ".wuipackage"), Tab(Package ? 3 : 0)
		{
			Load(false);
		}

		std::string Logical, Panel, Title;
		bool Package = false, Valid = false, ReadOnlyHost = false, Installed = false;
		int Tab = 0, CompactView = 0;
		float Scroll = 0, Height = 0;
		uint64_t DiscardRevision = 0;
		std::string Type = "Button", CopyPath, Error, Status, InstallationError, Backup;
		Session Draft;
		UI::UiThemePackagePreview Info;
		std::string PagePath, PageError, PaintError;
		UiDocumentSession::Ptr Page;
		UI::UiScreen Screen;
		UI::UiMotionState Motion;
		uint64_t PreviewRevision = 0, PageRevision = 0;
		uint32_t Language = 0;
		bool Built = false;
		std::chrono::steady_clock::time_point LastPaint {};

		Wui::WuiId Id(const std::string& key) const { return Wui::HashId((Panel + "." + key).c_str()); }
		bool Editable() const { return Valid && !ReadOnlyHost && !Draft.ReadOnly(); }

		void RefreshInstallation()
		{
			Installed = false;
			InstallationError.clear();
			if (!Package) return;
			const auto directory = (Paths::AssetRoot() / fs::u8path(Info.Theme)).parent_path();
			std::error_code ec;
			if (fs::exists(directory, ec))
				Installed = UI::VerifyInstalledUiTheme(Info.Theme, Paths::AssetRoot(), InstallationError);
			else if (ec)
				InstallationError = directory.u8string() + "  " + ec.message();
		}

		void Load(bool discard)
		{
			Error.clear();
			Status.clear();
			DiscardRevision = 0;
			UI::UiThemePackagePreview next;
			if (Package && !UI::PreviewUiThemePackage(Logical, Paths::AssetRoot(), nullptr, next, Error))
			{
				Valid = false;
				return;
			}
			const auto source = Package ? next.SourceTheme : Logical;
			if (!Draft.Open(source, Package, Error, discard))
			{
				Valid = !Package && Draft.Loaded();
				return;
			}
			Valid = true;
			Info = std::move(next);
			RefreshInstallation();
			if (CopyPath.empty()) CopyPath = "ui/themes/" + fs::u8path(source).stem().u8string() + "-copy.wuitheme";
			PreviewRevision = 0;
			Scroll = 0;
		}

		void SelectPage()
		{
			PageError.clear();
			Error.clear();
			Status.clear();
			Page.reset();
			PageRevision = PreviewRevision = 0;
			Built = false;
			if (!PagePath.empty()) Page = Session::OpenPage(PagePath, PageError);
		}

		void Locate(PanelHost& host, const std::string& path)
		{
			Error.clear();
			if (!host.RevealAssetInContentBrowser(path))
				Error = Wui::Tr("panel.theme.locate_failed", "Could not locate asset") + "  " + path;
		}

		bool CheckPackage(const UI::UiDocument* page = nullptr)
		{
			if (!Package) return true;
			UI::UiThemePackagePreview current;
			if (!UI::PreviewUiThemePackage(Logical, Paths::AssetRoot(), page, current, Error)) return false;
			if (current.Digest == Info.Digest && current.SourceTheme == Info.SourceTheme && current.Theme == Info.Theme) return true;
			Error = Wui::Tr("panel.theme.package_changed", "The package changed. Validate it again.");
			return false;
		}

		void PackageDetails(Inspector& view)
		{
			auto& host = view.Host;
			const auto& t = view.Theme;
			const auto title = view.Row(28);
			Literal(view.Ctx, title, Info.Name + "   " + Info.Version, t.TextBright, t.FontSizeHeading);
			Readout(view.Ctx, Id("package.name"), title, Info.Name, Info.Version);
			view.Note(Wui::Tr("panel.theme.validated", "Manifest and dependencies verified"), t.Success);
			const auto path = [&](const std::string& key, const std::string& label, const std::string& value) {
				Literal(view.Ctx, view.Row(20), label, t.TextMuted, t.FontSizeSmall);
				const auto line = view.Row();
				Literal(view.Ctx, line, value, t.Text, t.FontSizeSmall);
				Readout(view.Ctx, Id(key), line, label, value);
			};
			path("package.source", Wui::Tr("panel.theme.source", "Source"), Info.Source);
			path("package.digest", Wui::Tr("panel.theme.digest", "Manifest digest"), Info.Digest);
			path("package.target", Wui::Tr("panel.theme.target", "Installation path"), Info.Theme);
			const bool broken = !InstallationError.empty();
			const auto state = broken ? Wui::Tr("panel.theme.broken", "Damaged installation")
				: Installed ? Wui::Tr("panel.theme.installed", "Installed and verified")
				: Wui::Tr("panel.theme.not_installed", "Not installed");
			const auto row = view.Row();
			Literal(view.Ctx, row, state, broken ? t.Danger : (Installed ? t.Success : t.TextMuted), t.FontSizeBody);
			Readout(view.Ctx, Id("package.state"), row, state, broken ? InstallationError : Info.Theme);
			if (broken) view.Note(InstallationError, t.Danger);
			if (!Backup.empty()) path("package.backup", Wui::Tr("panel.theme.backup", "Original directory"), Backup);
			const bool verify = Installed || broken;
			if (view.Action("install", verify ? Wui::Tr("panel.theme.verify_install", "Verify installation")
				: Wui::Tr("panel.theme.install", "Install package"), verify || !ReadOnlyHost,
				Wui::Tr("panel.theme.install_tip", "Check the digest and install a locked version. No pages change."), !verify))
			{
				Status.clear();
				std::string installed = Info.Theme;
				const bool done = verify ? CheckPackage() :
					UI::InstallUiThemePackage(Logical, Paths::AssetRoot(), installed, Error, nullptr, Info.Digest);
				RefreshInstallation();
				if (done && Installed)
				{
					if (!verify) host.RefreshAssetCatalog(installed);
					Status = Wui::Tr("panel.theme.installed", "Installed and verified") + "  " + installed;
				}
				else if (done) Error = InstallationError.empty()
					? Wui::Tr("panel.theme.not_installed", "Not installed") : InstallationError;
			}
			if (broken && view.Action("repair", Wui::Tr("panel.theme.repair", "Back up and repair this version"),
				!ReadOnlyHost, Wui::Tr("panel.theme.repair_tip",
					"Verify the source, keep the original directory and restore this version. Pages and other versions stay unchanged."), true))
			{
				Status.clear();
				fs::path backup;
				const bool repaired = CheckPackage() &&
					UI::RepairUiThemePackage(Logical, Paths::AssetRoot(), Info.Digest, backup, Error);
				if (!backup.empty()) Backup = backup.u8string();
				RefreshInstallation();
				if (repaired && Installed)
				{
					host.RefreshAssetCatalog(Info.Theme);
					Status = Wui::Tr("panel.theme.repaired", "Restored and verified. Original directory") + "  " + Backup;
				}
			}
			if (view.Action("locateInstalled", Wui::Tr("panel.theme.locate_install", "Locate installed theme"),
				Installed || broken, Info.Theme)) Locate(host, Info.Theme);
			if (view.Action("source", Wui::Tr("panel.theme.open_source", "Open source theme"), true, Info.SourceTheme))
				host.OpenAsset(Info.SourceTheme);
			view.Note(Wui::Tr("panel.theme.files", "Dependencies") + "  " + std::to_string(Info.Files.size()), t.TextMuted);
			for (const auto& file : Info.Files)
			{
				auto field = view.Row();
				const Rect button { field.X + field.W - 72, field.Y, 72, field.H };
				field.W -= 80;
				Literal(view.Ctx, field, file, t.Text, t.FontSizeSmall);
				if (Wui::ButtonEx(view.Ctx, Id("locate." + file), button, Wui::Tr("panel.theme.locate", "Locate"),
					t, true, false, file)) Locate(host, file);
			}
		}

		void CopySection(Inspector& view)
		{
			view.Note(Wui::Tr("panel.theme.copy_tip", "Create an editable project copy with its own artwork and IDs. Existing files are never replaced."), view.Theme.TextMuted);
			const Wui::TextFieldA11y label { Wui::Tr("panel.theme.copy_target", "New theme path"), "ui/themes/" };
			const auto id = Id("copyPath");
			Wui::TextField(view.Ctx, id, view.Row(), CopyPath, view.Theme, nullptr, &label);
			if (view.Ctx.Focus() == id) view.Ctx.SetTextInputActive(true, true);
			if (view.Action("copy", Wui::Tr("panel.theme.copy", "Create editable copy"), !ReadOnlyHost && !CopyPath.empty(),
				Wui::Tr("panel.theme.copy_path", "Choose a new project .wuitheme path."), true) && CheckPackage() && Draft.Copy(CopyPath, Error))
			{
				Status = Wui::Tr("panel.theme.copied", "Created and verified") + "  " + CopyPath;
				view.Host.RefreshAssetCatalog(CopyPath);
				view.Host.OpenAsset(CopyPath);
			}
			if (view.Action("locateSource", Wui::Tr("panel.theme.locate_source", "Locate source asset"), true, Logical))
				Locate(view.Host, Logical);
		}

		void Properties(Wui::WuiContext& ctx, const Rect& rect, PanelHost& host)
		{
			const auto& t = host.Theme();
			std::vector<std::string> tabs { Wui::Tr("panel.theme.palette", "Palette"),
				Wui::Tr("panel.theme.general", "General"), Wui::Tr("panel.theme.overrides", "Controls") };
			if (Package) tabs.push_back(Wui::Tr("panel.theme.package", "Package"));
			tabs.push_back(Wui::Tr("panel.theme.copy_tab", "Copy"));
			const Rect header { rect.X + 8, rect.Y + 4, rect.W - 16, 24 };
			const bool changed = header.W >= 73 * tabs.size()
				? Wui::Segmented(ctx, Id("tabs"), header, tabs, Tab, t)
				: Wui::Combo(ctx, Id("section"), header, Wui::Tr("panel.theme.section", "Theme section"), tabs, Tab, t);
			if (changed) Scroll = 0;
			const Rect body { rect.X, rect.Y + 36, rect.W - 12, rect.H - 36 };
			if (body.H <= 0) return;
			Wui::BeginScrollArea(ctx, body, Height, Scroll, t, Id("scroll"));
			Inspector view { ctx, host, t, Draft, Panel, Error, body, body.Y - Scroll, Editable() };
			if (Tab == 0) view.Palette();
			else if (Tab == 1) view.General();
			else if (Tab == 2) view.Overrides(Type);
			else if (Tab == 3 && Package) PackageDetails(view);
			else CopySection(view);
			Height = view.Y + Scroll - body.Y + 8;
			Wui::EndScrollArea(ctx);
			if (Height > body.H)
				Wui::ScrollBar(ctx, Id("bar"), { body.X + body.W, body.Y, 12, body.H }, Height, body.H, Scroll, t, false);
			if (!ctx.Input().MouseDown[0] && !ctx.IsTextInputActive() && !ctx.HasOpenPopup()) Draft.EndGesture();
		}

		void Build()
		{
			if (Page && !Page->Valid())
			{
				PageError = Page->Diagnostic();
				Built = false;
				PreviewRevision = 0;
				return;
			}
			if (!Page && !PagePath.empty()) { Built = false; return; }
			const auto pageRevision = Page ? Page->Revision() : 0;
			if (PreviewRevision == Draft.Revision() && pageRevision == PageRevision &&
				Language == Wui::LocalizationGeneration()) return;
			auto doc = Page ? Page->Document() : Showcase(Draft);
			doc.Theme = Draft.Logical();
			PageError.clear();
			PaintError.clear();
			Built = Screen.BuildThemePreview(doc, Draft.Source(), &PageError);
			PreviewRevision = Draft.Revision();
			PageRevision = pageRevision;
			Language = Wui::LocalizationGeneration();
			Motion.Reset();
		}

		void Apply(PanelHost& host)
		{
			if (!Page || Draft.Dirty() || !Built || !Draft.CheckSource(Error) ||
				!Session::CheckPage(PagePath, Page, PageRevision, Error)) return;
			auto theme = Draft.Logical();
			if (Package)
			{
				RefreshInstallation();
				if (!Installed)
				{
					Status.clear();
					Error = InstallationError.empty() ? Wui::Tr("panel.theme.install_first", "Install the package first.") : InstallationError;
					return;
				}
				if (!CheckPackage(&Page->Document())) return;
				theme = Info.Theme;
			}
			if (Session::ApplyToPage(PagePath, Page, PageRevision, theme, Error))
			{
				Status = Wui::Tr("panel.theme.applied", "Applied to the page draft. Undo or save in the UI Designer.");
				host.OpenAsset(PagePath);
			}
		}

		void Preview(Wui::WuiContext& ctx, const Rect& rect, PanelHost& host)
		{
			const auto& t = host.Theme();
			const auto label = Wui::Tr("panel.theme.preview", "Read-only preview");
			Editor::AssetFieldOptions field;
			field.Owner = Panel + ".preview";
			field.Extensions = ".wui|.ui.luau";
			field.AllowEngine = false;
			field.AcceptPath = [](const std::string& path) { return UiDocumentSession::IsLayout(fs::u8path(path)); };
			field.EmptyLabel = Wui::Tr("panel.theme.showcase", "Sample controls");
			field.Tooltip = Wui::Tr("panel.theme.preview_tip", "Preview a project page without running it. Clear to return to the sample controls.");
			const Rect picker { rect.X + 8, rect.Y + 4, rect.W - 16, 28 };
			if (Editor::AssetReferenceField(ctx, Id("preview"), picker, label, PagePath, field, host))
				SelectPage();

			Build();
			auto canvas = Rect { rect.X + 8, rect.Y + 40, rect.W - 16, rect.H - 80 };
			const Rect footer { canvas.X, rect.Y + rect.H - 32, canvas.W, 24 };
			if (PagePath.empty())
				Literal(ctx, footer, label, t.TextMuted, t.FontSizeSmall);
			else
			{
				const bool cleanPage = Page && Page->Valid() && !Page->Dirty() && !Page->HasConflicts();
				const auto target = Package ? Info.Theme : Draft.Logical();
				const bool active = Page && Page->Document().Theme == target;
				const auto reason = !cleanPage ? Wui::Tr("panel.theme.page_changed", "The page has edits or changed on disk. Review it in the UI Designer and preview again.")
					: Draft.Dirty() ? Wui::Tr("panel.theme.dirty", "Save or discard the theme draft first.")
					: Package && !InstallationError.empty() ? InstallationError
					: Package && !Installed ? Wui::Tr("panel.theme.install_first", "Install the package first.")
					: Wui::Tr("panel.theme.apply_tip", "Only change the selected page draft. You can undo in the UI Designer.");
				const bool enabled = !ReadOnlyHost && cleanPage && Built && !active && !Draft.Dirty() && (!Package || Installed);
				const float third = (footer.W - 8) / 3;
				if (Wui::ButtonEx(ctx, Id("pageReload"), { footer.X, footer.Y, third, 24 },
					Wui::Tr("panel.theme.refresh", "Refresh"), t, true, false, field.Tooltip)) SelectPage();
				if (Wui::ButtonEx(ctx, Id("openPage"), { footer.X + third + 4, footer.Y, third, 24 },
					Wui::Tr("panel.theme.open_page", "Open page"), t, true, false, PagePath)) host.OpenAsset(PagePath);
				if (Wui::ButtonEx(ctx, Id("apply"), { footer.X + (third + 4) * 2, footer.Y, third, 24 },
					active ? Wui::Tr("panel.theme.active", "In use") : Wui::Tr("panel.theme.apply", "Apply to page"),
					t, enabled, true, reason)) Apply(host);
			}
			if (canvas.H <= 0) return;
			Wui::PanelBackground(ctx, canvas, t.ContentBg, t.Radius);
			Wui::ClipScope clip(ctx, canvas);
			if (!PageError.empty() || !Built)
			{
				Wui::LabelWrapped(ctx, { canvas.X + 8, canvas.Y + 8 }, PageError, canvas.W - 16, t.Warning, t.FontSizeBody, t);
				return;
			}
			const auto pixels = Screen.Document().Design.Resolution;
			const float scale = std::min(canvas.W / pixels.x, canvas.H / pixels.y);
			auto viewport = UI::ComputeUiViewport(Screen.Document(), UI::UiSurface { pixels, 1, 1, scale });
			viewport.PhysicalOrigin = { canvas.X + (canvas.W - viewport.PhysicalSize.x) / 2,
				canvas.Y + (canvas.H - viewport.PhysicalSize.y) / 2 };
			Screen.Layout(viewport);
			const Rect device { viewport.PhysicalOrigin.x, viewport.PhysicalOrigin.y, viewport.PhysicalSize.x, viewport.PhysicalSize.y };
			Wui::PanelBackground(ctx, device, Screen.GameTheme().ContentBg);
			Wui::ClipScope deviceClip(ctx, device);
			UI::UiPaintOptions options;
			options.InteractivePage = false;
			options.WindowKey = ctx.WindowKey();
			options.PanelId = Panel;
			options.Page = Page ? PagePath : Screen.Document().Screen;
			options.PageInstance = Id("sample");
			const auto now = std::chrono::steady_clock::now();
			Motion.Advance(std::clamp(std::chrono::duration<float>(now - LastPaint).count(), 0.0f, 0.25f));
			LastPaint = now;
			options.Motion = &Motion;
			if (!Page)
			{
				options.HoveredNodeId = "hover";
				options.PressedNodeId = "pressed";
				options.FocusedNodeId = "focus";
			}
			else if (ctx.IsHovered(device) && !ctx.HasOpenPopup())
			{
				if (const auto* hit = Screen.HitTest(ctx.Input().MousePos)) options.HoveredNodeId = hit->Id;
			}
			const auto result = UI::UiPainter::Paint(ctx, Screen, options);
			PaintError.clear();
			if (!result.Errors.empty()) PaintError = result.Errors.front().Path + "  " + result.Errors.front().Message;
			else if (!result.Warnings.empty()) PaintError = result.Warnings.front().Path + "  " + result.Warnings.front().Message;
		}
	};

	UiThemeEditorPanel::UiThemeEditorPanel(const std::string& logicalPath)
		: m_State(std::make_unique<State>(logicalPath)) {}
	UiThemeEditorPanel::~UiThemeEditorPanel() = default;
	const char* UiThemeEditorPanel::Id() const { return m_State->Panel.c_str(); }
	std::string UiThemeEditorPanel::DocumentAssetPath() const { return m_State->Logical; }
	bool UiThemeEditorPanel::RelocateDocument(const std::string& path)
	{
		auto& state = *m_State;
		if (!state.Package && state.Draft.Loaded() && !state.Draft.Relocate(path, state.Error)) return false;
		state.Logical = path;
		state.Panel = "ui_theme:" + path;
		state.Title = fs::u8path(path).filename().u8string();
		state.Built = false;
		state.Status.clear();
		if (state.Package || !state.Draft.Loaded()) state.Load(false);
		return true;
	}
	const char* UiThemeEditorPanel::Title() const { return m_State->Title.c_str(); }
	bool UiThemeEditorPanel::HasUnsavedChanges() const { return m_State->Draft.Dirty(); }

	bool UiThemeEditorPanel::CanDocumentHistory(bool redo) const
	{
		return m_State->Editable() && m_State->Draft.CanNavigate(redo);
	}

	bool UiThemeEditorPanel::HandleDocumentHistory(bool redo)
	{
		auto& s = *m_State;
		s.Status.clear();
		return CanDocumentHistory(redo) && s.Draft.Navigate(redo, s.Error);
	}

	bool UiThemeEditorPanel::Save(std::string* error)
	{
		auto& s = *m_State;
		if (!s.Editable())
		{
			if (s.Valid) s.Error = Wui::Tr("panel.theme.read_only", "Read-only theme");
			if (error) *error = s.Error;
			return false;
		}
		const bool saved = s.Draft.Save(s.Error);
		if (error) *error = s.Error;
		if (saved)
		{
			s.DiscardRevision = 0;
			s.Status = Wui::Tr("panel.theme.saved", "Saved and verified") + "  " + s.Logical;
		}
		return saved;
	}

	bool UiThemeEditorPanel::OnShortcut(uint32_t keyCode, bool ctrl, bool shift, bool alt)
	{
		if (!ctrl || shift || alt || keyCode != KeyCodes::S) return false;
		Save();
		return true;
	}

	void UiThemeEditorPanel::DiscardUnsavedChanges()
	{
		m_State->Draft.Discard();
		m_State->DiscardRevision = 0;
		m_State->Status.clear();
		m_State->Error.clear();
	}

	void UiThemeEditorPanel::OnRender(Wui::WuiContext& ctx, const Rect& rect, PanelHost& host)
	{
		auto& s = *m_State;
		s.ReadOnlyHost = host.IsReadOnlyMode();
		const auto& t = host.Theme();
		Wui::PanelBackground(ctx, rect, t.PanelBg);
		Wui::ClipScope bounds(ctx, rect);
		if (rect.W < 240 || rect.H < 180)
		{
			Wui::LabelWrapped(ctx, { rect.X + 8, rect.Y + 8 }, Wui::Tr("panel.theme.space", "Enlarge the theme panel."),
				std::max(1.0f, rect.W - 16), t.TextMuted, t.FontSizeSmall, t);
			return;
		}

		const float width = rect.W - 16;
		const bool narrow = width < 560;
		const float actions = narrow ? width : 328;
		const float x = rect.X + rect.W - 8 - actions;
		const float y = rect.Y + (narrow ? 32 : 8);
		const auto action = [&](int index, int count) {
			const float w = (actions - (count - 1) * 4.0f) / count;
			return Rect { x + index * (w + 4), y, w, 24 };
		};
		const auto title = (s.Valid && !s.Editable() ? Wui::Tr("panel.theme.read_only", "Read-only theme") + "   " :
			HasUnsavedChanges() ? Wui::Tr("panel.theme.unsaved", "Unsaved") + "   " : "") + s.Logical;
		Literal(ctx, { rect.X + 8, rect.Y + 8, narrow ? width : width - actions - 8, 20 },
			title, HasUnsavedChanges() ? t.Warning : t.Text, t.FontSizeBody);

		if (s.DiscardRevision != s.Draft.Revision()) s.DiscardRevision = 0;
		if (s.DiscardRevision)
		{
			if (Wui::ButtonEx(ctx, s.Id("confirm"), action(0, 2), Wui::Tr("panel.theme.discard", "Discard and reload"), t,
				true, false, Wui::Tr("panel.theme.discard_tip", "Replace this draft only after the disk file passes validation.")))
				s.Load(true);
			if (Wui::Button(ctx, s.Id("cancel"), action(1, 2), Wui::Tr("panel.theme.cancel", "Cancel"), t))
				s.DiscardRevision = 0;
		}
		else
		{
			if (s.Editable())
			{
				if (Wui::ButtonEx(ctx, s.Id("save"), action(0, 4), Wui::Tr("panel.theme.save", "Save"), t,
					HasUnsavedChanges(), true, Wui::Tr("panel.theme.save_tip", "Verify and save the current draft (Ctrl+S).")))
					Save();
				if (Wui::ButtonEx(ctx, s.Id("undo"), action(1, 4), Wui::Tr("panel.theme.undo", "Undo"), t,
					CanDocumentHistory(false))) HandleDocumentHistory(false);
				if (Wui::ButtonEx(ctx, s.Id("redo"), action(2, 4), Wui::Tr("panel.theme.redo", "Redo"), t,
					CanDocumentHistory(true))) HandleDocumentHistory(true);
			}
			else if (Wui::ButtonEx(ctx, s.Id("locate"), action(0, 2), Wui::Tr("panel.theme.locate", "Locate"),
				t, true, false, s.Logical)) s.Locate(host, s.Logical);
			if (Wui::ButtonEx(ctx, s.Id("reload"), s.Editable() ? action(3, 4) : action(1, 2),
				s.Package ? Wui::Tr("panel.theme.validate", "Validate package") : Wui::Tr("panel.theme.reload", "Reload"), t,
				true, false, Wui::Tr("panel.theme.reload_tip", "Read and validate the file again. Unsaved edits require confirmation.")))
			{
				if (HasUnsavedChanges()) s.DiscardRevision = s.Draft.Revision();
				else s.Load(false);
			}
		}
		const float top = y + 32;
		const float bottom = rect.Y + rect.H;
		if (!s.Valid)
		{
			Wui::LabelWrapped(ctx, { rect.X + 8, top }, s.Error, width, t.Warning, t.FontSizeBody, t);
			Readout(ctx, s.Id("status"), { rect.X + 8, top, width, bottom - top },
				Wui::Tr("panel.theme.status", "Theme status"), s.Error);
			return;
		}

		const float available = bottom - top - 28;
		if (available < 64) return;
		const auto revision = s.Draft.Revision();
		if (rect.W >= 688 && available >= 176)
		{
			const float left = std::clamp(std::round(rect.W * 0.10f) * 4, 320.0f, 464.0f);
			s.Properties(ctx, { rect.X, top, left, available }, host);
			Wui::PanelBackground(ctx, { rect.X + left, top, 1, available }, t.Border);
			s.Preview(ctx, { rect.X + left + 4, top, rect.W - left - 4, available }, host);
		}
		else if (available >= 452 && rect.W >= 292)
		{
			const float preview = std::min(328.0f, available * 0.48f);
			s.Preview(ctx, { rect.X, top, rect.W, preview }, host);
			s.Properties(ctx, { rect.X, top + preview + 4, rect.W, available - preview - 4 }, host);
		}
		else
		{
			Wui::Segmented(ctx, s.Id("view"), { rect.X + 8, top, width, 24 },
				{ Wui::Tr("panel.theme.properties", "Properties"), Wui::Tr("panel.theme.preview_tab", "Preview") }, s.CompactView, t);
			const Rect body { rect.X, top + 28, rect.W, available - 28 };
			if (s.CompactView == 0) s.Properties(ctx, body, host);
			else s.Preview(ctx, body, host);
		}
		if (revision != s.Draft.Revision()) s.Status.clear();
		const bool warning = !s.Error.empty() || !s.PaintError.empty();
		const auto message = !s.Error.empty() ? s.Error : !s.PaintError.empty() ? s.PaintError :
			!s.Status.empty() ? s.Status : !s.Editable() ? Wui::Tr("panel.theme.read_only_tip", "Use Copy to edit this theme in your project.")
				: Wui::Tr("panel.theme.draft_tip", "Preview changes here. Save the theme before applying it to a page.");
		const Rect footer { rect.X + 8, bottom - 24, width, 20 };
		Literal(ctx, footer, message, warning ? t.Warning : t.TextMuted, t.FontSizeSmall);
		Readout(ctx, s.Id("status"), footer, Wui::Tr("panel.theme.status", "Theme status"), message);
	}
}

namespace World
{
	void UiThemeEditorPanel::BindDocumentView(EditorViewState& view)
	{
		auto& s = *m_State;
		view.Copy(s.Tab, s.CompactView, s.Scroll, s.Height, s.Type, s.CopyPath, s.PagePath, s.Page);
		view.Fresh(s.DiscardRevision, s.PageError, s.PaintError, s.Screen, s.Motion,
			s.PreviewRevision, s.PageRevision, s.Language, s.Built, s.LastPaint);
	}
}
