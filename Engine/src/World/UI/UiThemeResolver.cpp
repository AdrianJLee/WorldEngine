#include "wldpch.h"
#include "World/UI/UiThemeResolver.h"
#include "World/UI/UiPageSource.h"
#include "World/UI/UiResources.h"
#include "World/WUI/WuiComponentRegistry.h"
#include <yaml-cpp/yaml.h>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <set>
#include <stdexcept>

namespace World::UI
{
	namespace
	{
		constexpr auto contrastToken = "ui.accessibility.highContrast";
	}

	bool IsNeutralUiTheme(std::string_view name)
	{
		return name == "ui/soft" || name == "ui/flat" || name == "ui/contrast";
	}

	bool UiHighContrast(const UiDocument& document)
	{
		const auto* value = FindUiToken(document, contrastToken, "enabled");
		return document.Theme == "ui/contrast" || (value && (*value == "true" || *value == "1"));
	}

	std::string UiThemeAtlas(const std::string& theme)
	{
		if (theme.empty() || theme == "ui/default" || IsNeutralUiTheme(theme)) return {};
		try
		{
			auto path = std::filesystem::u8path(theme);
			if (!path.has_extension()) path = std::filesystem::path("engine/ui/themes") / (theme + ".wuitheme");
			std::vector<uint8_t> bytes;
			if (!ReadUiBytes(path, bytes)) return {};
			auto root = YAML::Load(std::string(bytes.begin(), bytes.end()));
			return root["Controls"]["Image"]["atlas"].as<std::string>("");
		}
		catch (const std::exception&) { return {}; } // ResolveGameTheme reports source diagnostics.
	}

	void SetUiHighContrast(UiDocument& document, bool enabled)
	{
		auto& tokens = document.Tokens;
		auto found = std::find_if(tokens.begin(), tokens.end(),
			[](const auto& item) { return item.Id == contrastToken; });
		auto extension = std::filesystem::u8path(document.Theme).extension().u8string();
		for (auto& ch : extension) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
		const bool explicitValue = document.Theme != "ui/contrast" && (enabled || extension == ".wuitheme");
		if (found == tokens.end())
		{
			if (explicitValue) tokens.push_back({ contrastToken, { { "enabled", enabled ? "true" : "false" } } });
			return;
		}
		auto& props = found->Props;
		const auto prop = std::find_if(props.begin(), props.end(), [](const auto& p) { return p.Name == "enabled"; });
		if (explicitValue)
		{
			if (prop == props.end()) props.push_back({ "enabled", enabled ? "true" : "false" });
			else prop->Value = enabled ? "true" : "false";
		}
		else if (prop != props.end())
		{
			props.erase(prop);
			if (props.empty()) tokens.erase(found);
		}
	}

	std::string NeutralUiThemeYaml(std::string_view name)
	{
		// These palettes and geometry have no file, atlas or project dependency.
		if (!IsNeutralUiTheme(name))
			throw std::invalid_argument("Unknown neutral UI appearance");
		const bool soft = name == "ui/soft", contrast = name == "ui/contrast";
		YAML::Node root;
		root["FormatVersion"] = 1;
		root["Name"] = std::string(name);
		root["Radius"] = soft ? 8 : (contrast ? 4 : 0);
		root["DurationMs"] = soft ? 140 : (contrast ? 0 : 80);
		if (!soft) root["FlatSurfaces"] = true;
		if (contrast) root["HighContrast"] = true;
		struct Swatch { const char* Name; const char* Soft; const char* Flat; const char* Contrast; };
		const Swatch palette[] {
			{ "Panel", "#252B38FA", "#20242AFF", "#060606FF" },
			{ "Surface", "#181C26FF", "#171A1FFF", "#000000FF" },
			{ "Button", "#394861FF", "#324960FF", "#101010FF" },
			{ "Hover", "#465E81FF", "#3D5E7CFF", "#354C67FF" },
			{ "Pressed", "#283B55FF", "#203C56FF", "#003A67FF" },
			{ "Border", "#485670FF", "#3C444EFF", "#FFFFFFFF" },
			{ "StrongBorder", "#8EB5EDFF", "#92C6F0FF", "#FFFF00FF" },
			{ "Text", "#F3F6FFFF", "#FAFBFCFF", "#FFFFFFFF" },
			{ "Muted", "#B9C6D9FF", "#C2CCD7FF", "#E8E8E8FF" },
			{ "Disabled", "#97A1B5FF", "#99A5B5FF", "#BEBEBEFF" },
			{ "Accent", "#84BEFFFF", "#6CC2FFFF", "#00E5FFFF" },
			{ "Focus", "#B9D9FFFF", "#B6DDFFFF", "#FFFF00FF" }
		};
		for (const auto& swatch : palette)
			root["Palette"][swatch.Name] = soft ? swatch.Soft : (contrast ? swatch.Contrast : swatch.Flat);
		for (const auto* type : { "Button", "Panel" })
		{
			root["Controls"][type]["shadowSize"] = soft ? 6 : 0;
			root["Controls"][type]["bevel"] = soft ? "0.18" : "0";
		}
		root["Controls"]["Button"]["fontSize"] = 16;
		root["Controls"]["Button"]["bold"] = contrast;
		root["Controls"]["Label"]["shadow"] = soft;
		root["Controls"]["ProgressBar"]["bevel"] = soft ? "0.12" : "0";
		root["Controls"]["ProgressBar"]["radius"] = soft ? 6 : (contrast ? 2 : 0);
		return YAML::Dump(root);
	}

	void Detail::ValidateUiTheme(const YAML::Node& theme)
	{
		const auto checkMap = [](const YAML::Node& map, const std::string& label)
		{
			if (!map.IsMap()) throw std::runtime_error("Expected UI theme mapping: " + label);
			std::set<std::string> keys;
			for (const auto& item : map)
			{
				const auto key = item.first.as<std::string>();
				if (!item.first.IsScalar() || key.empty() || !keys.insert(key).second)
					throw std::runtime_error("Invalid or duplicate UI theme key: " + label + "." + key);
			}
		};
		checkMap(theme, "theme");
		if (theme["FormatVersion"].as<int>(0) != 1) throw std::runtime_error("Unsupported UI theme version");
		checkMap(theme["Palette"], "Palette");
		for (const auto& entry : theme["Palette"])
		{
			Wui::WuiColor color;
			if (!entry.second.IsScalar() || !Wui::ParseComponentColor(entry.second.Scalar(), color))
				throw std::runtime_error("Invalid theme color: " + entry.first.Scalar());
		}
		for (const auto* key : { "Radius", "DurationMs" })
			if (theme[key])
			{
				const float number = theme[key].as<float>();
				if (!std::isfinite(number) || number < 0)
					throw std::runtime_error(std::string("Invalid theme ") + key);
			}
		for (const auto* key : { "HighContrast", "FlatSurfaces" })
			if (theme[key]) (void)theme[key].as<bool>();
		checkMap(theme["Controls"], "Controls");
		for (const auto& control : theme["Controls"])
		{
			checkMap(control.second, control.first.Scalar());
			for (const auto& prop : control.second)
				if (!prop.second.IsScalar())
					throw std::runtime_error("Invalid property for " + control.first.Scalar() + "." + prop.first.Scalar());
		}
	}

	namespace
	{
		struct ThemeDefaults
		{
			Wui::WuiTheme Theme;
			std::vector<UiStyleDef> Controls;
			bool HighContrast = false;
			bool FlatSurfaces = false;
		};

		std::shared_ptr<const ThemeDefaults> ParseThemeDefaults(const std::string& yaml)
		{
			const auto root = YAML::Load(yaml);
			Detail::ValidateUiTheme(root);
			auto result = std::make_shared<ThemeDefaults>();
			auto& theme = result->Theme;
			const auto palette = root["Palette"];
			auto color = [&](const char* name, Wui::WuiColor& out) {
				if (palette[name]) Wui::ParseComponentColor(palette[name].Scalar(), out);
			};
			color("Panel", theme.PanelBg);
			color("Surface", theme.ContentBg);
			color("Button", theme.ButtonBg);
			color("Hover", theme.ButtonHover);
			color("Pressed", theme.ActiveBg);
			color("Border", theme.Border);
			color("StrongBorder", theme.BorderStrong);
			color("Text", theme.Text);
			color("Muted", theme.TextMuted);
			color("Disabled", theme.TextDisabled);
			color("Accent", theme.Accent);
			color("Focus", theme.FocusRing);
			theme.Radius = std::clamp(root["Radius"].as<float>(4), 0.0f, 64.0f);
			theme.AnimFastMs = std::clamp(root["DurationMs"].as<float>(120), 0.0f, 2000.0f);
			for (const auto& item : root["Controls"])
			{
				UiStyleDef style;
				style.Id = item.first.as<std::string>();
				for (const auto& prop : item.second)
					style.Props.push_back({prop.first.as<std::string>(), prop.second.as<std::string>()});
				result->Controls.push_back(std::move(style));
			}
			result->HighContrast = root["HighContrast"].as<bool>(false);
			result->FlatSurfaces = root["FlatSurfaces"].as<bool>(false);
			return result;
		}

		std::shared_ptr<const ThemeDefaults> ReadThemeDefaults(const std::filesystem::path& path, bool neutral)
		{
			if (neutral) return ParseThemeDefaults(NeutralUiThemeYaml(path.generic_u8string()));
			std::vector<uint8_t> bytes;
			if (!ReadUiBytes(path, bytes)) throw std::runtime_error("file unavailable");
			const auto* project = Detail::PageOpenScope::Root();
			static thread_local Detail::PageSourceCache<ThemeDefaults, 2, 64 * 1024> themes;
			if (project)
				if (auto hit = themes.Find(*project, path, bytes)) return hit;
			auto result = ParseThemeDefaults(std::string(bytes.begin(), bytes.end()));
			if (project)
				themes.Remember(path, std::move(bytes), result, sizeof(*result) + Detail::StyleBytes(result->Controls));
			return result;
		}
	}

	static Wui::WuiTheme ApplyTheme(UiDocument& instance, const ThemeDefaults* defaults)
	{
		if (defaults)
		{
			// Explicit values on this instance always take precedence.
			if (defaults->HighContrast && !FindUiToken(instance, contrastToken, "enabled"))
				SetUiHighContrast(instance, true);
			if (defaults->FlatSurfaces && !FindUiToken(instance, "ui.appearance.flatSurfaces", "enabled"))
				instance.Tokens.push_back({ "ui.appearance.flatSurfaces", { { "enabled", "true" } } });
		}
		instance.ForEachNode([&](UiNode& node, const std::string&) {
			auto apply = [&](const std::vector<UiStyleDef>& styles, std::string name) {
				for (const auto& style : styles)
					if (style.Id == name)
						for (const auto& property : style.Props)
							if (!node.FindProp(property.Name)) node.Props.push_back(property);
			};
			if (const auto* named = node.FindProp("style")) apply(instance.Styles, named->Value);
			apply(instance.Styles, node.Type);
			if (node.Type == "Image" && (node.FindProp("texture") || !node.FindProp("sprite"))) return;
			if (const auto* skin = node.FindProp("skin"); skin && !node.FindProp("sprite"))
				node.Props.push_back({"sprite", ""});
			if (defaults) apply(defaults->Controls, node.Type);
		});
		return defaults ? defaults->Theme : Wui::WuiTheme {};
	}

	Wui::WuiTheme ResolveGameTheme(UiDocument& instance, std::string& diagnostic)
	{
		diagnostic.clear();
		std::shared_ptr<const ThemeDefaults> defaults;
		if (!instance.Theme.empty() && instance.Theme != "ui/default")
		{
			auto path = std::filesystem::u8path(instance.Theme);
			const bool neutral = IsNeutralUiTheme(instance.Theme);
			if (!neutral && !path.has_extension()) path = std::filesystem::path("engine/ui/themes") / (path.u8string() + ".wuitheme");
			try { defaults = ReadThemeDefaults(path, neutral); }
			catch (const std::exception& e) { diagnostic = path.generic_u8string() + ": " + e.what(); }
		}
		return ApplyTheme(instance, defaults.get());
	}

	Wui::WuiTheme ResolveGameThemeDraft(UiDocument& instance, const std::string& yaml, std::string& diagnostic)
	{
		diagnostic.clear();
		try { return ApplyTheme(instance, ParseThemeDefaults(yaml).get()); }
		catch (const std::exception& e)
		{
			diagnostic = std::string("UI theme draft: ") + e.what();
			return {};
		}
	}
}
