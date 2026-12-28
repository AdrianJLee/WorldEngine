//
//

#include "World/UI/UiDocument.h"
#include "World/UI/UiNodeRegistry.h"
#include "World/UI/UiPainter.h"
#include "World/UI/UiScreen.h"
#include "World/UI/UiThemeResolver.h"
#include "World/UI/UiTypes.h"
#include "World/WUI/WuiAccessibility.h"
#include "World/WUI/WuiContext.h"
#include "World/WUI/WuiWidgets.h"

#include <cmath>
#include <cstdio>
#include <map>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <glm/glm.hpp>

namespace
{
	using namespace World;
	using namespace World::UI;


	void Check(bool condition, const char* expression, int line)
	{
		if (!condition)
			throw std::runtime_error(std::string("line ") + std::to_string(line) + ": " + expression);
	}
#define CHECK(expression) Check(static_cast<bool>(expression), #expression, __LINE__)

	void CheckNear(float actual, float expected, float tolerance, const char* expression, int line)
	{
		if (std::fabs(actual - expected) > tolerance)
		{
			throw std::runtime_error(std::string("line ") + std::to_string(line) + ": " + expression +
				" (actual " + std::to_string(actual) + ", expected " + std::to_string(expected) + ")");
		}
	}
#define CHECK_NEAR(actual, expected, tolerance) \
	CheckNear(static_cast<float>(actual), static_cast<float>(expected), static_cast<float>(tolerance), #actual " ~= " #expected, __LINE__)

	void CheckContains(const std::string& text, const char* needle, const char* expression, int line)
	{
		if (text.find(needle) == std::string::npos)
		{
			throw std::runtime_error(std::string("line ") + std::to_string(line) + ": " + expression +
				" (missing '" + needle + "'; actual: " + text + ")");
		}
	}
#define CHECK_CONTAINS(text, needle) CheckContains((text), (needle), #text " contains " #needle, __LINE__)

	bool ColorEq(const Wui::WuiColor& a, const Wui::WuiColor& b)
	{
		return std::fabs(a.R - b.R) <= 1.0e-4f && std::fabs(a.G - b.G) <= 1.0e-4f &&
			std::fabs(a.B - b.B) <= 1.0e-4f && std::fabs(a.A - b.A) <= 1.0e-4f;
	}

	Wui::WuiColor ParsedColor(const char* text)
	{
		Wui::WuiColor color;
		Check(Wui::ParseComponentColor(text, color), text, __LINE__);
		return color;
	}

	constexpr float kDesignW = 1920.0f;
	constexpr float kDesignH = 1080.0f;
	constexpr float kPhysicalW = 1280.0f;
	constexpr float kPhysicalH = 720.0f;
	constexpr float kScale = 2.0f / 3.0f;

	UiAnchor FullStretch()
	{
		UiAnchor anchor;
		anchor.Min = { 0.0f, 0.0f };
		anchor.Max = { 1.0f, 1.0f };
		anchor.Pivot = { 0.5f, 0.5f };
		return anchor;
	}

	UiAnchor PointAnchor(float x, float y, float w, float h)
	{
		UiAnchor anchor;
		anchor.Min = { 0.0f, 0.0f };
		anchor.Max = { 0.0f, 0.0f };
		anchor.Pivot = { 0.0f, 0.0f };
		anchor.Offset = { x, y };
		anchor.Size = { w, h };
		return anchor;
	}

	UiNode MakeNode(std::string id, std::string type)
	{
		UiNode node;
		node.Id = std::move(id);
		node.Type = std::move(type);
		return node;
	}

	void SetProp(UiNode& node, std::string name, std::string value)
	{
		node.Props.push_back(UiProp { std::move(name), std::move(value) });
	}

	UiDocument BaseDocument(std::vector<UiNode> roots)
	{
		UiDocument doc;
		doc.FormatVersion = kUiDocumentFormatVersion;
		doc.Screen = "HUD";
		doc.Design.Resolution = glm::vec2 { kDesignW, kDesignH };
		doc.Design.ScaleMode = UiScaleMode::ScaleWithScreenSize;
		doc.Design.Match = 0.5f;
		doc.Nodes = std::move(roots);
		return doc;
	}

	UiScreen BuildAndLayout(const UiDocument& doc)
	{
		UiScreen screen;
		std::string error;
		Check(screen.Build(doc, &error), ("screen build: " + error).c_str(), __LINE__);
		UiSurface surface;
		surface.PhysicalSize = glm::vec2 { kPhysicalW, kPhysicalH };
		surface.DpiScale = 1.0f;
		Check(screen.Layout(ComputeUiViewport(doc.Design, doc.SafeArea, surface)), "screen layout", __LINE__);
		return screen;
	}

	void BeginContext(Wui::WuiContext& ctx)
	{
		Wui::WuiInputState input;
		input.ViewportSize = glm::vec2 { kPhysicalW, kPhysicalH };
		ctx.BeginFrame(input);
	}

	UiStyleDef TokenDef(std::string id, std::string propName, std::string value)
	{
		UiStyleDef def;
		def.Id = std::move(id);
		def.Props.push_back(UiProp { std::move(propName), std::move(value) });
		return def;
	}

	UiStyleDef SingleValueToken(std::string id, std::string value)
	{
		return TokenDef(std::move(id), "value", std::move(value));
	}

	UiTokenFinder SingleValueFinder(const std::map<std::string, std::string>& values)
	{
		return [values](std::string_view id, std::string_view) -> const std::string*
		{
			const auto it = values.find(std::string(id));
			return it != values.end() ? &it->second : nullptr;
		};
	}

	Wui::WuiDrawCommand* FindCommand(Wui::WuiContext& ctx, Wui::WuiDrawKind kind)
	{
		for (Wui::WuiDrawCommand& command : ctx.Commands())
		{
			if (command.Kind == kind)
				return &command;
		}
		return nullptr;
	}

	bool AnyCommandColorEquals(Wui::WuiContext& ctx, const Wui::WuiColor& color)
	{
		for (const Wui::WuiDrawCommand& command : ctx.Commands())
		{
			if (ColorEq(command.Color, color))
				return true;
		}
		return false;
	}

	bool AnyCommandTextContains(Wui::WuiContext& ctx, const char* needle)
	{
		for (const Wui::WuiDrawCommand& command : ctx.Commands())
		{
			if (command.Text.find(needle) != std::string::npos)
				return true;
		}
		return false;
	}


	void TestTokenReferenceSyntax()
	{
		CHECK(!IsUiTokenRef(""));
		CHECK(!IsUiTokenRef("$"));
		CHECK(!IsUiTokenRef("$   "));
		CHECK(!IsUiTokenRef("primary"));
		CHECK(!IsUiTokenRef("@ui.hud.title"));
		CHECK(!IsUiTokenRef("#RRGGBB"));
		CHECK(IsUiTokenRef("$primary"));
		CHECK(IsUiTokenRef("$ surface "));

		CHECK(UiTokenRefId("$primary") == "primary");
		CHECK(UiTokenRefId("$ surface ") == "surface");
		CHECK(UiTokenRefId("primary").empty());
		CHECK(UiTokenRefId("$").empty());

		const std::vector<std::string> chain { "a", "b" };
		CHECK(FormatUiTokenChain(chain) == "$a -> $b");
		CHECK(FormatUiTokenChain({}).empty());
	}

	void TestResolveLiteralChainsAndMissing()
	{
		const std::map<std::string, std::string> table {
			{ "primary", "#FF0000FF" },
			{ "a", "$b" },
			{ "b", "$c" },
			{ "c", "#123456FF" },
		};
		const UiTokenFinder find = SingleValueFinder(table);

		const UiTokenResult literal = ResolveUiTokenValue("#AABBCC", "bg", find);
		CHECK(literal.Ok);
		CHECK(!literal.WasToken);
		CHECK(literal.Value == "#AABBCC");
		CHECK(literal.Error.empty());

		const UiTokenResult one = ResolveUiTokenValue("$primary", "bg", find);
		CHECK(one.Ok);
		CHECK(one.WasToken);
		CHECK(one.Value == "#FF0000FF");
		CHECK(one.Chain == "$primary");

		const UiTokenResult many = ResolveUiTokenValue("$a", "color", find);
		CHECK(many.Ok);
		CHECK(many.Value == "#123456FF");
		CHECK(many.Chain == "$a -> $b -> $c");

		const UiTokenResult missing = ResolveUiTokenValue("$missing", "bg", find);
		CHECK(!missing.Ok);
		CHECK(missing.Value.empty());
		CHECK_CONTAINS(missing.Error, "undefined UI token '$missing'");
		CHECK_CONTAINS(missing.Error, "property 'bg'");
	}

	void TestResolveCyclesAndDepthGuard()
	{
		const std::map<std::string, std::string> two { { "a", "$b" }, { "b", "$a" } };
		const UiTokenResult cycle = ResolveUiTokenValue("$a", "value", SingleValueFinder(two));
		CHECK(!cycle.Ok);
		CHECK(cycle.Value.empty());
		CHECK(cycle.Error == "token cycle: $a -> $b -> $a");

		const std::map<std::string, std::string> self { { "a", "$a" } };
		const UiTokenResult selfCycle = ResolveUiTokenValue("$a", "value", SingleValueFinder(self));
		CHECK(!selfCycle.Ok);
		CHECK(selfCycle.Error == "token cycle: $a -> $a");

		std::map<std::string, std::string> deep;
		for (int i = 0; i < 40; ++i)
			deep["t" + std::to_string(i)] = "$t" + std::to_string(i + 1);
		deep["t40"] = "#000000FF";
		const UiTokenResult tooDeep = ResolveUiTokenValue("$t0", "value", SingleValueFinder(deep));
		CHECK(!tooDeep.Ok);
		CHECK_CONTAINS(tooDeep.Error, "too deep");
	}

	void TestDocumentTokenLookup()
	{
		UiDocument doc = BaseDocument({});
		UiStyleDef surface = TokenDef("surface", "bg", "#111111FF");
		surface.Props.push_back(UiProp { "border", "#222222FF" });
		doc.Tokens.push_back(std::move(surface));
		doc.Tokens.push_back(SingleValueToken("primary", "#FF0000FF"));
		doc.Styles.push_back(SingleValueToken("primary", "#00FF00FF"));
		doc.Styles.push_back(SingleValueToken("legacy", "#0000FFFF"));

		const std::string* bg = FindUiToken(doc, "surface", "bg");
		const std::string* border = FindUiToken(doc, "surface", "border");
		CHECK(bg != nullptr && *bg == "#111111FF");
		CHECK(border != nullptr && *border == "#222222FF");
		CHECK(FindUiToken(doc, "surface", "radius") == nullptr);
		const std::string* primary = FindUiToken(doc, "primary", "bg");
		CHECK(primary != nullptr && *primary == "#FF0000FF");
		const std::string* legacy = FindUiToken(doc, "legacy", "bg");
		CHECK(legacy != nullptr && *legacy == "#0000FFFF");
		CHECK(FindUiToken(doc, "nope", "bg") == nullptr);

		CHECK(ResolveUiToken(doc, "bg", "$surface").Value == "#111111FF");
		CHECK(ResolveUiToken(doc, "bg", "$primary").Value == "#FF0000FF");
		CHECK(ResolveUiToken(doc, "bg", "$legacy").Value == "#0000FFFF");
		CHECK(!ResolveUiToken(doc, "bg", "$nope").Ok);
		CHECK(ValidateUiTokens(doc, nullptr));
	}

	void TestTokensDrivePaintAndAccessibility()
	{
		Wui::WuiAccessibility& accessibility = Wui::WuiAccessibility::Get();
		accessibility.SetEnabled(true);
		accessibility.BeginFrame("main", glm::vec2 { kPhysicalW, kPhysicalH });

		UiStyleDef surface;
		surface.Id = "surface";
		surface.Props.push_back(UiProp { "bg", "#204060FF" });
		surface.Props.push_back(UiProp { "border", "#808890FF" });

		UiDocument doc = BaseDocument({});
		doc.Tokens.push_back(std::move(surface));
		doc.Tokens.push_back(SingleValueToken("accent", "#00FF00FF"));
		doc.Tokens.push_back(SingleValueToken("playText", "Play"));
		UiStyleDef localSurface;
		localSurface.Id = "surface";
		localSurface.Props.push_back(UiProp { "bg", "#FF0000FF" });
		localSurface.Props.push_back(UiProp { "border", "#FF0000FF" });
		doc.Styles.push_back(std::move(localSurface));

		UiNode root = MakeNode("root", "Panel");
		root.Anchor = FullStretch();
		SetProp(root, "bg", "$surface");
		SetProp(root, "border", "$surface");

		UiNode play = MakeNode("play", "Button");
		play.Anchor = PointAnchor(32.0f, 32.0f, 160.0f, 40.0f);
		SetProp(play, "label", "$playText");
		SetProp(play, "bg", "$accent");
		root.Children.push_back(std::move(play));
		doc.Nodes.push_back(std::move(root));

		const UiScreen screen = BuildAndLayout(doc);
		CHECK(screen.Count() == 2);

		Wui::WuiContext ctx;
		BeginContext(ctx);
		const UiPaintResult result = UiPainter::Paint(ctx, screen);

		CHECK(result.Ok());
		CHECK(result.Errors.empty());
		CHECK(result.Warnings.empty());
		CHECK(result.DrawnNodes == 2);
		CHECK(result.AccessNodes == 2);

		const Wui::WuiColor bg = ParsedColor("#204060FF");
		const Wui::WuiColor border = ParsedColor("#808890FF");
		const Wui::WuiColor accent = ParsedColor("#00FF00FF");
		CHECK(ctx.Commands().size() >= 2);
		CHECK(ColorEq(ctx.Commands()[0].Color, bg));
		CHECK(ColorEq(ctx.Commands()[1].Color, border));
		CHECK(AnyCommandColorEquals(ctx, accent));
		Wui::WuiDrawCommand* text = FindCommand(ctx, Wui::WuiDrawKind::Text);
		CHECK(text != nullptr);
		CHECK(text->Text == "Play");
		CHECK(!AnyCommandTextContains(ctx, "$"));

		const Wui::WuiAccessNode* playNode = accessibility.Find(Wui::HashId("play"));
		const Wui::WuiAccessNode* rootNode = accessibility.Find(Wui::HashId("root"));
		CHECK(playNode != nullptr);
		CHECK(rootNode != nullptr);
		CHECK(playNode->Label == "Play");
		CHECK(playNode->Label.find('$') == std::string::npos);
		CHECK(rootNode->Label.find('$') == std::string::npos);

		accessibility.SetEnabled(false);
	}

	void TestUndefinedTokenIsReadableErrorAndUnset()
	{
		UiNode title = MakeNode("title", "Label");
		title.Anchor = PointAnchor(16.0f, 16.0f, 300.0f, 32.0f);
		SetProp(title, "text", "Health");
		SetProp(title, "color", "$missingColor");
		SetProp(title, "fontSize", "$missingSize");
		const UiDocument doc = BaseDocument({ std::move(title) });

		const UiScreen screen = BuildAndLayout(doc);
		Wui::WuiContext ctx;
		BeginContext(ctx);
		const UiPaintResult result = UiPainter::Paint(ctx, screen);

		CHECK(!result.Ok());
		CHECK(result.DrawnNodes == 1);
		CHECK(result.Errors.size() == 2);
		CHECK(result.Errors[0].Path == "title");
		CHECK(result.Errors[0].Type == "Label");
		std::string joined;
		for (const UiPaintError& error : result.Errors)
			joined += error.Message + "\n";
		CHECK_CONTAINS(joined, "undefined UI token '$missingColor'");
		CHECK_CONTAINS(joined, "undefined UI token '$missingSize'");
		CHECK_CONTAINS(joined, "treated as unset");

		Wui::WuiDrawCommand* text = FindCommand(ctx, Wui::WuiDrawKind::Text);
		CHECK(text != nullptr);
		CHECK(text->Text == "Health");
		CHECK(ColorEq(text->Color, Wui::CurrentTheme().Text));
		CHECK_NEAR(text->FontSize, 15.0f * kScale, 0.01f);
	}

	void TestCycleIsReportedAtPaintAndByValidation()
	{
		UiDocument doc = BaseDocument({});
		doc.Tokens.push_back(SingleValueToken("a", "$b"));
		doc.Tokens.push_back(SingleValueToken("b", "$a"));

		UiNode title = MakeNode("title", "Label");
		title.Anchor = PointAnchor(16.0f, 16.0f, 300.0f, 32.0f);
		SetProp(title, "text", "Health");
		SetProp(title, "color", "$a");
		doc.Nodes.push_back(std::move(title));

		const UiScreen screen = BuildAndLayout(doc);

		Wui::WuiContext ctx;
		BeginContext(ctx);
		const UiPaintResult result = UiPainter::Paint(ctx, screen);
		CHECK(!result.Ok());
		CHECK(result.DrawnNodes == 1);
		CHECK(result.Errors.size() == 1);
		CHECK(result.Errors[0].Path == "title");
		CHECK_CONTAINS(result.Errors[0].Message, "token cycle: $a -> $b -> $a");
		CHECK_CONTAINS(result.Errors[0].Message, "treated as unset");

		Wui::WuiDrawCommand* text = FindCommand(ctx, Wui::WuiDrawKind::Text);
		CHECK(text != nullptr);
		CHECK(ColorEq(text->Color, Wui::CurrentTheme().Text));

		std::vector<UiValidationIssue> issues;
		CHECK(!ValidateUiTokens(doc, &issues));
		CHECK(!issues.empty());
		CHECK_CONTAINS(issues[0].Message, "token cycle");
	}

	void TestLegacyDocumentWithoutTokensIsUnchanged()
	{
		UiNode title = MakeNode("title", "Label");
		title.Anchor = PointAnchor(16.0f, 16.0f, 300.0f, 32.0f);
		SetProp(title, "text", "Health");
		const UiDocument doc = BaseDocument({ std::move(title) });

		const std::string text = UiDocumentIO::Serialize(doc);
		CHECK(text.find("Tokens") == std::string::npos);

		UiDocument parsed;
		std::string error;
		CHECK(UiDocumentIO::Parse(text, parsed, &error));
		CHECK(error.empty());
		CHECK(UiDocumentsEquivalent(doc, parsed));

		const UiScreen screen = BuildAndLayout(parsed);
		Wui::WuiContext ctx;
		BeginContext(ctx);
		const UiPaintResult result = UiPainter::Paint(ctx, screen);
		CHECK(result.Ok());
		CHECK(result.Errors.empty());
		CHECK(result.Warnings.empty());
		CHECK(result.DrawnNodes == 1);
	}

	const char* const kTokenDocument = R"YAML(FormatVersion: 1
Screen: HUD
Design:
  Resolution: [1920, 1080]
  ScaleMode: ScaleWithScreenSize
  Match: 0.5
Tokens:
  - Id: primary
    Props:
      value: "$base"
  - Id: base
    Props:
      value: "#112233FF"
Styles:
  - Id: primary
    Props:
      bg: "#FFFFFFFF"
Nodes:
  - Id: root
    Type: Panel
    Props:
      bg: "$primary"
    Anchor:
      Min: [0, 0]
      Max: [1, 1]
      Pivot: [0.5, 0.5]
      Offset: [0, 0]
      Size: [0, 0]
)YAML";

	void TestDocumentIORoundTripWithTokens()
	{
		UiDocument doc;
		std::string error;
		CHECK(UiDocumentIO::Parse(kTokenDocument, doc, &error));
		CHECK(error.empty());
		CHECK(doc.Tokens.size() == 2);
		CHECK(doc.Styles.size() == 1);

		const UiTokenResult resolved = ResolveUiToken(doc, "bg", "$primary");
		CHECK(resolved.Ok);
		CHECK(resolved.Value == "#112233FF");
		CHECK(resolved.Chain == "$primary -> $base");
		CHECK(ValidateUiTokens(doc, nullptr));

		const UiScreen screen = BuildAndLayout(doc);
		Wui::WuiContext ctx;
		BeginContext(ctx);
		const UiPaintResult result = UiPainter::Paint(ctx, screen);
		CHECK(result.Ok());
		CHECK(!ctx.Commands().empty());
		CHECK(ColorEq(ctx.Commands()[0].Color, ParsedColor("#112233FF")));

		const std::string text = UiDocumentIO::Serialize(doc);
		CHECK(text.find("Tokens") != std::string::npos);
		UiDocument reparsed;
		CHECK(UiDocumentIO::Parse(text, reparsed, &error));
		CHECK(error.empty());
		CHECK(UiDocumentsEquivalent(doc, reparsed));
	}

	void TestNeutralAppearances()
	{
		auto button = MakeNode("action", "Button");
		button.Anchor = PointAnchor(32, 32, 224, 48);
		SetProp(button, "label", "Action");
		auto doc = BaseDocument({ button });
		struct Appearance { const char* Name; float Radius; bool Shadow, Enhanced; };
		const Appearance appearances[] {
			{ "ui/soft", 8, true, false }, { "ui/flat", 0, false, false }, { "ui/contrast", 4, false, true }
		};
		for (const auto& expected : appearances)
		{
			doc.Theme = expected.Name;
			const auto source = UiDocumentIO::Serialize(doc);
			const auto screen = BuildAndLayout(doc);
			CHECK(screen.ThemeDiagnostic().empty() && UiDocumentIO::Serialize(doc) == source);
			CHECK(UiHighContrast(screen.Document()) == expected.Enhanced);
			CHECK_NEAR(screen.GameTheme().Radius, expected.Radius, 0.001f);
			CHECK(UiThemeAtlas(doc.Theme).empty() && !screen.Find("action")->Source->FindProp("skin"));
			Wui::WuiContext ctx;
			BeginContext(ctx);
			UiPaintOptions paint;
			paint.RegisterAccessibility = false;
			paint.FocusedNodeId = "action";
			const auto result = UiPainter::Paint(ctx, screen, paint);
			CHECK(result.Ok() && result.Warnings.empty());
			CHECK(ctx.Focus() == Wui::HashId("action"));
			CHECK(!FindCommand(ctx, Wui::WuiDrawKind::Image));
			const auto* rect = FindCommand(ctx, Wui::WuiDrawKind::Rect);
			CHECK(rect && (rect->ShadowSize > 0) == expected.Shadow && (rect->BevelStrength > 0) == expected.Shadow);
			CHECK_NEAR(rect->Rounding, expected.Radius * kScale, 0.001f);
			const auto* text = FindCommand(ctx, Wui::WuiDrawKind::Text);
			CHECK(text && text->Text == "Action" && (text->TextOutlineSize > 0) == expected.Enhanced);
			ctx.EndFrame();
		}

		doc.Theme = "ui/flat";
		doc.Styles.push_back(TokenDef("Button", "bg", "#2F4F5FFF"));
		SetProp(doc.Nodes.front(), "bg", "#A06010FF");
		const auto checkBackground = [&](const char* color)
		{
			const auto screen = BuildAndLayout(doc);
			Wui::WuiContext ctx;
			BeginContext(ctx);
			CHECK(UiPainter::Paint(ctx, screen).Ok());
			const auto* rect = FindCommand(ctx, Wui::WuiDrawKind::Rect);
			CHECK(rect && ColorEq(rect->Color, ParsedColor(color)));
			ctx.EndFrame();
		};
		checkBackground("#A06010FF");
		doc.Nodes.front().Props.pop_back();
		checkBackground("#2F4F5FFF");
		doc.Styles.clear();
		checkBackground("#324960FF");

		const auto before = BuildAndLayout(doc);
		SetUiHighContrast(doc, true);
		std::string error;
		UiDocument reloaded;
		CHECK(UiDocumentIO::Parse(UiDocumentIO::Serialize(doc), reloaded, &error));
		CHECK(UiHighContrast(reloaded) && UiDocumentsEquivalent(doc, reloaded));
		const auto after = BuildAndLayout(reloaded);
		const auto original = before.Viewport().DesignRectToPhysical(before.RectOf("action"));
		const auto box = after.Viewport().DesignRectToPhysical(after.RectOf("action"));
		CHECK(box.X == original.X && box.Y == original.Y && box.W == original.W && box.H == original.H);
		CHECK(after.HitTest({ box.X + box.W / 2, box.Y + box.H / 2 }) == after.Find("action"));
		Wui::WuiContext ctx;
		BeginContext(ctx);
		UiPaintOptions paint;
		paint.FocusedNodeId = "action";
		paint.RegisterAccessibility = false;
		CHECK(UiPainter::Paint(ctx, after, paint).Ok());
		const auto& commands = ctx.Commands();
		const auto* text = FindCommand(ctx, Wui::WuiDrawKind::Text);
		CHECK(text && text != commands.data() && text->TextOutlineSize > 0);
		const auto& backing = *(text - 1);
		CHECK(backing.Kind == Wui::WuiDrawKind::Rect && ColorEq(backing.Color, ParsedColor("#000000FF")));
		CHECK(backing.Rect.W > 0 && backing.Rect.W < box.W && backing.Rect.H <= box.H);
		CHECK(commands.size() >= 2);
		const auto& outer = commands[commands.size() - 2];
		const auto& inner = commands.back();
		CHECK(outer.Kind == Wui::WuiDrawKind::RectOutline && ColorEq(outer.Color, ParsedColor("#000000FF")));
		CHECK(inner.Kind == Wui::WuiDrawKind::RectOutline && ColorEq(inner.Color, ParsedColor("#FFFFFFFF")));
		CHECK(outer.Rect.W == box.W && inner.Rect.W < outer.Rect.W && inner.Rect.X > outer.Rect.X);
		ctx.EndFrame();
		SetUiHighContrast(reloaded, false);
		CHECK(!UiHighContrast(reloaded) && reloaded.Tokens.empty() && reloaded.Theme == "ui/flat");
		auto toggle = MakeNode("option", "Toggle");
		toggle.Anchor = button.Anchor;
		SetProp(toggle, "value", "true");
		auto options = BaseDocument({ toggle });
		options.Theme = "ui/flat";
		SetUiHighContrast(options, true);
		for (const bool checked : { true, false })
		{
			options.Nodes.front().Props.front().Value = checked ? "true" : "false";
			const auto screen = BuildAndLayout(options);
			Wui::WuiContext toggleContext;
			BeginContext(toggleContext);
			CHECK(UiPainter::Paint(toggleContext, screen).Ok());
			int strokes = 0;
			for (const auto& command : toggleContext.Commands())
			{
				CHECK(command.ShadowSize == 0 && command.BevelStrength == 0);
				if (command.Kind != Wui::WuiDrawKind::Quad) continue;
				CHECK(ColorEq(command.Color, ParsedColor("#FFFFFFFF")));
				for (const auto& point : command.Vertices)
					CHECK(point.x > box.X + box.W * 0.5f && point.x < box.X + box.W &&
						point.y >= box.Y && point.y <= box.Y + box.H);
				++strokes;
			}
			CHECK(strokes == (checked ? 2 : 0));
			toggleContext.EndFrame();
		}
	}

	void TestApplyTokenOverrides()
	{
		UiDocument doc = BaseDocument({});
		UiStyleDef primary;
		primary.Id = "primary";
		primary.Props.push_back(UiProp { "bg", "#FF0000FF" });
		primary.Props.push_back(UiProp { "border", "#FF0000FF" });
		doc.Tokens.push_back(std::move(primary));

		doc.ApplyTokenOverrides({ { "primary", "#00FF00FF" }, { "accent", "#0000FFFF" } });

		CHECK(doc.Tokens.size() == 2);
		const std::string* primaryBg = FindUiToken(doc, "primary", "bg");
		const std::string* primaryBorder = FindUiToken(doc, "primary", "border");
		const std::string* accent = FindUiToken(doc, "accent", "bg");
		CHECK(primaryBg != nullptr && *primaryBg == "#00FF00FF");
		CHECK(primaryBorder != nullptr && *primaryBorder == "#00FF00FF");
		CHECK(accent != nullptr && *accent == "#0000FFFF");
		CHECK(ResolveUiToken(doc, "bg", "$accent").Value == "#0000FFFF");
	}
}

int main()
{
	try
	{
		TestTokenReferenceSyntax();
		TestResolveLiteralChainsAndMissing();
		TestResolveCyclesAndDepthGuard();
		TestDocumentTokenLookup();
		TestTokensDrivePaintAndAccessibility();
		TestUndefinedTokenIsReadableErrorAndUnset();
		TestCycleIsReportedAtPaintAndByValidation();
		TestLegacyDocumentWithoutTokensIsUnchanged();
		TestDocumentIORoundTripWithTokens();
		TestNeutralAppearances();
		TestApplyTokenOverrides();
	}
	catch (const std::exception& e)
	{
		std::fprintf(stderr, "World.UiTheme FAILED: %s\n", e.what());
		return 1;
	}
	std::printf("World.UiTheme OK\n");
	return 0;
}
