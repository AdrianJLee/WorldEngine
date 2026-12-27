#include "wldpch.h"
#include "World/UI/UiThemeResolver.h"
#include "World/UI/UiResources.h"
#include "World/WUI/WuiComponentRegistry.h"
#include <yaml-cpp/yaml.h>
#include <algorithm>

namespace World::UI
{
	Wui::WuiTheme ResolveGameTheme(UiDocument& instance, std::string& diagnostic)
	{
		diagnostic.clear();
		Wui::WuiTheme theme{};
		std::vector<UiStyleDef> defaults;
		if (!instance.Theme.empty() && instance.Theme != "ui/default")
		{
			auto path = std::filesystem::u8path(instance.Theme);
			if (!path.has_extension()) path = std::filesystem::path("engine/ui/themes") / (path.u8string() + ".wuitheme");
			try
			{
				std::vector<uint8_t> bytes;
				if (!ReadUiBytes(path, bytes)) throw std::runtime_error("file unavailable");
				const auto root = YAML::Load(std::string(bytes.begin(), bytes.end()));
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
					defaults.push_back(std::move(style));
				}
			}
			catch (const std::exception& e)
			{
				diagnostic = path.generic_u8string() + ": " + e.what();
				theme = Wui::WuiTheme{};
				defaults.clear();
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
			apply(defaults, node.Type);
		});
		return theme;
	}
}
