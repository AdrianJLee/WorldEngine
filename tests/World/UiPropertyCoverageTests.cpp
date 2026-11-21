//
//

#include "World/UI/UiNodeRegistry.h"
#include "World/WUI/WuiComponentRegistry.h"
#include "World/WUI/WuiLocalization.h"

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace
{
	using World::UI::UiNodeRegistry;
	using World::Wui::ParseComponentColor;
	using World::Wui::ParseComponentSize;
	using World::Wui::WuiColor;
	using World::Wui::WuiComponentDesc;
	using World::Wui::WuiComponentProperty;
	using World::Wui::WuiComponentRegistry;

	void Check(bool condition, const char* expression, int line, const std::string& detail = std::string())
	{
		if (condition)
			return;
		std::string message = std::string("line ") + std::to_string(line) + ": " + expression;
		if (!detail.empty())
			message += " — " + detail;
		throw std::runtime_error(message);
	}
#define CHECK(expression) Check(static_cast<bool>(expression), #expression, __LINE__)
#define CHECK_MSG(expression, detail) Check(static_cast<bool>(expression), #expression, __LINE__, (detail))

	using Kind = WuiComponentProperty::Kind;

	struct ExpectedProp
	{
		const char* Name;
		Kind Type;
	};

	struct ExpectedType
	{
		const char* WuiType;
		const char* ComponentId;
		std::vector<ExpectedProp> Props;
	};

	std::vector<ExpectedType> ExpectedTable()
	{
		return {
			{ "Panel", "box",
				{ { "bg", Kind::Color }, { "border", Kind::Color }, { "radius", Kind::Float },
					{ "title", Kind::Text }, { "shadowSize", Kind::Float }, { "shadowColor", Kind::Color },
					{ "bevel", Kind::Float } } },
			{ "Label", "label",
				{ { "label", Kind::Text }, { "text", Kind::Text }, { "fontSize", Kind::Float },
					{ "color", Kind::Color }, { "bold", Kind::Bool }, { "shadow", Kind::Bool },
					{ "shadowColor", Kind::Color }, { "outlineSize", Kind::Float },
					{ "outlineColor", Kind::Color } } },
			{ "Button", "button",
				{ { "bg", Kind::Color }, { "bg.default", Kind::Color }, { "bg.hover", Kind::Color },
					{ "bg.pressed", Kind::Color }, { "bg.focus", Kind::Color }, { "bg.disabled", Kind::Color },
					{ "border", Kind::Color }, { "border.default", Kind::Color }, { "border.hover", Kind::Color },
					{ "border.pressed", Kind::Color }, { "border.focus", Kind::Color }, { "border.disabled", Kind::Color },
					{ "text", Kind::Color }, { "text.default", Kind::Color }, { "text.hover", Kind::Color },
					{ "text.pressed", Kind::Color }, { "text.focus", Kind::Color }, { "text.disabled", Kind::Color },
					{ "label", Kind::Text }, { "fontSize", Kind::Float }, { "bold", Kind::Bool },
					{ "padding", Kind::Float }, { "radius", Kind::Float }, { "shadowSize", Kind::Float },
					{ "bevel", Kind::Float }, { "disabled", Kind::Bool } } },
			{ "Image", "image",
				{ { "label", Kind::Text }, { "radius", Kind::Float }, { "textureId", Kind::Int },
					{ "tint", Kind::Color }, { "sliceLeft", Kind::Float }, { "sliceTop", Kind::Float },
					{ "sliceRight", Kind::Float }, { "sliceBottom", Kind::Float } } },
			{ "ProgressBar", "progress",
				{ { "disabled", Kind::Bool }, { "fillColor", Kind::Color }, { "border", Kind::Color },
					{ "bevel", Kind::Float }, { "label", Kind::Text },
					{ "radius", Kind::Float }, { "trackColor", Kind::Color }, { "value", Kind::Float } } },
			{ "Toggle", "toggle",
				{ { "boxSize", Kind::Float }, { "color", Kind::Color }, { "disabled", Kind::Bool },
					{ "fontSize", Kind::Float }, { "label", Kind::Text }, { "value", Kind::Bool } } },
			{ "Slider", "slider.float",
				{ { "disabled", Kind::Bool }, { "fillColor", Kind::Color }, { "fontSize", Kind::Float },
					{ "knobColor", Kind::Color }, { "knobSize", Kind::Float }, { "label", Kind::Text },
					{ "max", Kind::Float }, { "min", Kind::Float }, { "radius", Kind::Float },
					{ "trackColor", Kind::Color }, { "trackHeight", Kind::Float }, { "value", Kind::Float } } },
			{ "Checkbox", "checkbox",
				{ { "boxSize", Kind::Float }, { "checked", Kind::Bool }, { "color", Kind::Color },
					{ "disabled", Kind::Bool }, { "fontSize", Kind::Float }, { "label", Kind::Text },
					{ "value", Kind::Bool } } },
			{ "TextField", "textfield",
				{ { "bg", Kind::Color }, { "border", Kind::Color }, { "color", Kind::Color },
					{ "disabled", Kind::Bool }, { "fontSize", Kind::Float }, { "label", Kind::Text },
					{ "padding", Kind::Float }, { "placeholder", Kind::Text }, { "radius", Kind::Float },
					{ "value", Kind::Text } } },
			{ "List", "listview",
				{ { "bg", Kind::Color }, { "disabled", Kind::Bool }, { "fontSize", Kind::Float },
					{ "label", Kind::Text }, { "padding", Kind::Float }, { "radius", Kind::Float },
					{ "rowColor", Kind::Color }, { "rowColorAlt", Kind::Color }, { "rowCount", Kind::Int },
					{ "rowHeight", Kind::Float }, { "rowPrefix", Kind::Text } } },
			{ "Grid", "listview",
				{ { "bg", Kind::Color }, { "cellColor", Kind::Color }, { "cellH", Kind::Float },
					{ "cellW", Kind::Float }, { "columns", Kind::Int }, { "disabled", Kind::Bool },
					{ "fontSize", Kind::Float }, { "gap", Kind::Float }, { "label", Kind::Text },
					{ "radius", Kind::Float }, { "rowCount", Kind::Int } } },
		};
	}

	const WuiComponentProperty* FindDeclared(const WuiComponentDesc& desc, const char* name)
	{
		for (const WuiComponentProperty& property : desc.Properties)
			if (property.Name == name)
				return &property;
		return nullptr;
	}

	bool IsBoolLiteral(const std::string& text)
	{
		return text == "0" || text == "1" || text == "true" || text == "false"
			|| text == "True" || text == "False" || text == "yes" || text == "no"
			|| text == "on" || text == "off";
	}

	bool IsNumberLiteral(const std::string& text)
	{
		if (text.empty())
			return false;
		char* end = nullptr;
		(void)std::strtod(text.c_str(), &end);
		if (end == text.c_str())
			return false;
		while (*end != '\0' && std::isspace(static_cast<unsigned char>(*end)) != 0)
			++end;
		return *end == '\0';
	}

	void TestPainterPropertiesAreDeclared()
	{
		for (const ExpectedType& expected : ExpectedTable())
		{
			const World::UI::UiNodeTypeDesc* type = UiNodeRegistry::Find(expected.WuiType);
			CHECK_MSG(type != nullptr, std::string("missing .wui type '") + expected.WuiType + "'");
			if (type == nullptr)
				continue;
			CHECK_MSG(type->ComponentId == expected.ComponentId,
				std::string(expected.WuiType) + " maps to '" + type->ComponentId
					+ "' but the contract says '" + expected.ComponentId + "'");
			const WuiComponentDesc* component = WuiComponentRegistry::Find(expected.ComponentId);
			CHECK_MSG(component != nullptr,
				std::string("component '") + expected.ComponentId + "' is not registered");
			if (component == nullptr)
				continue;
			for (const ExpectedProp& prop : expected.Props)
			{
				const WuiComponentProperty* declared = FindDeclared(*component, prop.Name);
				CHECK_MSG(declared != nullptr,
					std::string(expected.WuiType) + " paints property '" + prop.Name
						+ "' but component '" + expected.ComponentId + "' does not declare it");
				if (declared == nullptr)
					continue;
				CHECK_MSG(declared->Type == prop.Type,
					std::string(expected.ComponentId) + "." + prop.Name + " has the wrong Kind");
			}
		}
	}

	void TestDeclaredKindsMatchEncoding()
	{
		for (const WuiComponentDesc& desc : WuiComponentRegistry::All())
		{
			for (const WuiComponentProperty& property : desc.Properties)
			{
				const std::string label = desc.Id + "." + property.Name + " ('" + property.DefaultText + "')";
				if (property.Type == Kind::Color)
				{
					WuiColor parsed {};
					CHECK_MSG(ParseComponentColor(property.DefaultText, parsed),
						"Color default is not #RRGGBB[AA]: " + label);
				}
				else if (property.Type == Kind::Size2)
				{
					float width = 0.0f;
					float height = 0.0f;
					CHECK_MSG(ParseComponentSize(property.DefaultText, width, height),
						"Size2 default is not WxH: " + label);
				}
				else if (property.Type == Kind::Bool && !property.DefaultText.empty())
				{
					CHECK_MSG(IsBoolLiteral(property.DefaultText),
						"Bool default is not 0/1/true/false: " + label);
				}
				else if ((property.Type == Kind::Int || property.Type == Kind::Float)
					&& !property.DefaultText.empty())
				{
					CHECK_MSG(IsNumberLiteral(property.DefaultText),
						"numeric default is not a number: " + label);
				}
			}
		}
	}

	void TestStateScopedContract()
	{
		const auto isStateChannel = [](const std::string& name)
		{
			return name.rfind("bg.", 0) == 0 || name.rfind("border.", 0) == 0 || name.rfind("text.", 0) == 0;
		};
		for (const WuiComponentDesc& desc : WuiComponentRegistry::All())
		{
			for (const WuiComponentProperty& property : desc.Properties)
			{
				if (isStateChannel(property.Name))
					CHECK_MSG(property.StateScoped,
						desc.Id + "." + property.Name
							+ " uses a channel.state name but is not marked StateScoped");
				if (property.StateScoped)
					CHECK_MSG(property.Name.find('.') != std::string::npos,
						desc.Id + "." + property.Name
							+ " is StateScoped but its name has no state suffix");
			}
		}
	}

	void WriteTextFile(const std::filesystem::path& path, const std::string& text)
	{
		std::filesystem::create_directories(path.parent_path());
		std::ofstream stream(path, std::ios::binary | std::ios::trunc);
		CHECK(static_cast<bool>(stream));
		stream << text;
	}

	void TestLocalizationQueries()
	{
		const std::filesystem::path root =
			std::filesystem::temp_directory_path() / "wld-ui-property-coverage";
		std::error_code ec;
		std::filesystem::remove_all(root, ec);
		WriteTextFile(root / "layer" / "zh-CN" / "ui.json",
			"{ \"ui.panel.title\": \"panel-title\", \"ui.generic\": \"generic\" }");
		WriteTextFile(root / "layer" / "literals" / "zh-CN.json",
			"{ \"Brush radius (m):\": \"\u7b14\u5237\u534a\u5f84\uff08\u7c73\uff09\uff1a\", "
			"\"Open in Tilemap Workbench: \": \"\u5728\u74e6\u7247\u5730\u56fe\u5de5\u4f5c\u53f0\u4e2d\u6253\u5f00\uff1a\", "
			"\"(Base Color)\": \"\uff08\u57fa\u7840\u989c\u8272\uff09\" }");

		World::Wui::ClearLocalizationLayers();
		World::Wui::RegisterLocalizationLayer("probe", root / "layer", 0);

		World::Wui::SetLanguage("zh-CN");
		World::Wui::ReloadLocalization();
		CHECK(World::Wui::Tr("ui.panel.title", "fallback") == "panel-title");
		CHECK(World::Wui::HasLocalizationKey("ui.panel.title"));
		CHECK(World::Wui::HasLocalizationKey("ui.generic"));
		CHECK(!World::Wui::HasLocalizationKey("ui.no.such.key"));
		CHECK(World::Wui::Tr("ui.no.such.key", "fallback") == "fallback");
		CHECK(World::Wui::LocalizeLiteral("Brush radius (m):") == "\u7b14\u5237\u534a\u5f84\uff08\u7c73\uff09\uff1a");
		CHECK(World::Wui::LocalizeLiteral("  Brush radius (m):  ") == "\u7b14\u5237\u534a\u5f84\uff08\u7c73\uff09\uff1a");
		CHECK(World::Wui::LocalizeLiteral("Open in Tilemap Workbench: assets/levels/Main.wtilemap") ==
			"\u5728\u74e6\u7247\u5730\u56fe\u5de5\u4f5c\u53f0\u4e2d\u6253\u5f00\uff1aassets/levels/Main.wtilemap");
		CHECK(World::Wui::LocalizeLiteral("Player(Base Color)") == "Player\uff08\u57fa\u7840\u989c\u8272\uff09");
		CHECK(World::Wui::LocalizeLiteral("Unknown literal") == "Unknown literal");

		World::Wui::SetLanguage("en");
		World::Wui::ReloadLocalization();
		CHECK(World::Wui::LocalizeLiteral("Brush radius (m):") == "Brush radius (m):");
		CHECK(World::Wui::LocalizeLiteral("Open in Tilemap Workbench: assets/levels/Main.wtilemap") ==
			"Open in Tilemap Workbench: assets/levels/Main.wtilemap");
		CHECK(World::Wui::LocalizeLiteral("Player(Base Color)") == "Player(Base Color)");
		CHECK(!World::Wui::HasLocalizationKey("ui.panel.title"));
		CHECK(!World::Wui::HasLocalizationKey("ui.no.such.key"));
		CHECK(World::Wui::Tr("ui.no.such.key", "inline") == "inline");
		WriteTextFile(root / "layer" / "en" / "ui.json", "{ \"ui.panel.title\": \"Panel\" }");
		World::Wui::ReloadLocalization();
		CHECK(World::Wui::HasLocalizationKey("ui.panel.title"));
		CHECK(World::Wui::Tr("ui.panel.title", "fallback") == "Panel");
		CHECK(!World::Wui::HasLocalizationKey("ui.generic"));
		World::Wui::SetLanguage("zh-CN");
		World::Wui::SetShowTermHints(true);
		CHECK(World::Wui::TrLabel("ui.panel.title", "Panel Title").Term == "Panel Title");
		World::Wui::SetShowTermHints(false);
		CHECK(World::Wui::TrLabel("ui.panel.title", "Panel Title").Term.empty());

		WriteTextFile(root / "layer" / "zh-CN" / "legacy.json", "{ \"ui.legacy\": \"\u5b9a\u5411\u5149 (Directional Light)\" }");
		World::Wui::ReloadLocalization();
		World::Wui::SetShowTermHints(true);
		const auto leg1 = World::Wui::TrLabel("ui.legacy", "Directional Light");
		CHECK(leg1.Text == "\u5b9a\u5411\u5149");
		CHECK(leg1.Term == "Directional Light");
		World::Wui::SetShowTermHints(false);
		const auto leg2 = World::Wui::TrLabel("ui.legacy", "Directional Light");
		CHECK(leg2.Text == "\u5b9a\u5411\u5149");
		CHECK(leg2.Term.empty());
		World::Wui::SetShowTermHints(true);

		WriteTextFile(root / "layer" / "zh" / "ui.json", "{ \"ui.generic\": \"generic\" }");
		WriteTextFile(root / "layer" / "glossary" / "terms.json", "{ \"ui.generic\": \"x\" }");
		World::Wui::ReloadLocalization();
		const std::vector<std::string> languages = World::Wui::LocalizationLanguages();
		CHECK(languages == std::vector<std::string>({ "en", "zh", "zh-CN" }));

		World::Wui::ClearLocalizationLayers();
		World::Wui::SetLanguage("en");
		std::filesystem::remove_all(root, ec);
	}
}

int main()
{
	try
	{
		TestPainterPropertiesAreDeclared();
		TestDeclaredKindsMatchEncoding();
		TestStateScopedContract();
		TestLocalizationQueries();
	}
	catch (const std::exception& e)
	{
		std::fprintf(stderr, "World.UiPropertyCoverage FAILED: %s\n", e.what());
		return 1;
	}
	std::printf("World.UiPropertyCoverage OK\n");
	return 0;
}
