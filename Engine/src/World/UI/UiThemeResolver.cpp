#include "wldpch.h"
#include "World/UI/UiThemeResolver.h"
#include "World/UI/UiPageSource.h"
#include "World/UI/UiResources.h"
#include "World/WUI/WuiComponentRegistry.h"
#include <yaml-cpp/yaml.h>
#include <algorithm>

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
		const bool explicitValue = document.Theme != "ui/contrast" &&
			(enabled || std::filesystem::u8path(document.Theme).extension() == ".wuitheme");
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

	namespace
	{
		struct ThemeDefaults
		{
			Wui::WuiTheme Theme;
			std::vector<UiStyleDef> Controls;
			bool HighContrast = false;
			bool FlatSurfaces = false;
		};

		std::shared_ptr<const ThemeDefaults> ReadThemeDefaults(const std::filesystem::path& path, bool neutral)
		{
			std::vector<uint8_t> bytes;
			if (!neutral && !ReadUiBytes(path, bytes)) throw std::runtime_error("file unavailable");
			const auto* project = neutral ? nullptr : Detail::PageOpenScope::Root();
			static thread_local Detail::PageSourceCache<ThemeDefaults, 2, 64 * 1024> themes;
			if (project)
				if (auto hit = themes.Find(*project, path, bytes)) return hit;

			auto result = std::make_shared<ThemeDefaults>();
			auto& theme = result->Theme;
			const auto root = YAML::Load(neutral ? NeutralUiThemeYaml(path.generic_u8string())
				: std::string(bytes.begin(), bytes.end()));
			if (root["FormatVersion"].as<int>() != 1) throw std::runtime_error("unsupported version");
			const auto palette = root["Palette"];
			auto color = [&](const char* name, Wui::WuiColor& out) {
				if (palette[name] && !Wui::ParseComponentColor(palette[name].as<std::string>(), out))
					throw std::runtime_error(std::string("invalid color ") + name);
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
			if (project)
				themes.Remember(path, std::move(bytes), result, sizeof(*result) + Detail::StyleBytes(result->Controls));
			return result;
		}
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
			try
			{
				defaults = ReadThemeDefaults(path, neutral);
				// Explicit values on this instance always take precedence.
				if (defaults->HighContrast && !FindUiToken(instance, contrastToken, "enabled"))
					SetUiHighContrast(instance, true);
				if (defaults->FlatSurfaces && !FindUiToken(instance, "ui.appearance.flatSurfaces", "enabled"))
					instance.Tokens.push_back({ "ui.appearance.flatSurfaces", { { "enabled", "true" } } });
			}
			catch (const std::exception& e)
			{
				diagnostic = path.generic_u8string() + ": " + e.what();
				defaults.reset();
			}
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
}
