#include "World/UI/UiBehavior.h"
#include "World/UI/UiEffectStack.h"
#include "World/UI/UiHost.h"
#include "World/UI/UiLuauDocument.h"
#include "World/UI/UiTimeline.h"

#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>

namespace
{
	using namespace World;
	using namespace World::UI;
	namespace fs = std::filesystem;
	const auto kAssets = fs::absolute("templates/project-example/assets");

	void Check(bool success, int line, const char* expression)
	{
		if (!success) throw std::runtime_error("line " + std::to_string(line) + ": " + expression);
	}
#define CHECK(expression) Check(static_cast<bool>(expression), __LINE__, #expression)
	bool Near(float a, float b) { return std::abs(a - b) < 0.001f; }

	UiDocument Read(const std::string& name)
	{
		UiDocument source;
		CHECK(UiDocumentIO::LoadFile(kAssets / "ui" / name, source));
		return source;
	}

	UiNode& Node(UiDocument& document, const std::string& id)
	{
		UiNode* result = nullptr;
		document.ForEachNode([&](UiNode& node, const std::string&) { if (node.Id == id) result = &node; });
		CHECK(result);
		return *result;
	}

	void Draw(UiHost& host, Wui::WuiContext& ctx, float uiSeconds = 0, float gameSeconds = 0, bool finish = true)
	{
		Wui::WuiInputState input;
		input.ViewportSize = host.Screen().Document().Design.Resolution;
		ctx.BeginFrame(input);
		host.DrawFrame(ctx, input, uiSeconds, gameSeconds);
		if (finish) ctx.EndFrame();
	}

	float Display(const UiHost& host, const std::string& id, const std::string& property)
	{
		const auto* node = host.Screen().Find(id);
		CHECK(node && node->Source && node->Source->FindProp(property));
		return std::stof(node->Source->FindProp(property)->Value);
	}

	glm::vec2 Center(const UiHost& host, const std::string& id)
	{
		const auto& screen = host.Screen();
		const auto box = screen.Viewport().DesignRectToPhysical(screen.RectOf(id));
		CHECK(box.W > 0 && box.H > 0);
		return { box.X + box.W * 0.5f, box.Y + box.H * 0.5f };
	}

	void Click(UiHost& host, const std::string& id)
	{
		Wui::WuiInputState press, release;
		press.MousePos = release.MousePos = Center(host, id);
		press.MouseDown[0] = press.MouseClicked[0] = release.MouseReleased[0] = true;
		CHECK(host.RouteInput(press));
		CHECK(host.RouteInput(release));
	}

	void HealthRetarget()
	{
		auto hud = Read("hud.wui");
		auto& bar = Node(hud, "hp_bar");
		const float ms = std::stof(bar.FindProp("durationMs")->Value);
		const float full = std::stof(bar.FindProp("value")->Value);
		std::string error;
		CHECK(WriteUiTransition(bar, "value", { ms, "Linear", false }, error));
		UiHost host;
		host.InitializeSimulation(kAssets);
		CHECK(host.OpenDraft(hud, "ui/hud.wui", &error));
		Wui::WuiContext ctx;
		Draw(host, ctx);
		host.SetProperty(bar.Id, "value", "0");
		Draw(host, ctx);
		Draw(host, ctx, ms / 2000);
		const float half = Display(host, bar.Id, "value");
		CHECK(Near(half, full / 2));
		host.SetProperty(bar.Id, "value", std::to_string(full));
		Draw(host, ctx);
		CHECK(Near(Display(host, bar.Id, "value"), half));
		Draw(host, ctx, ms / 2000, 0, false);
		CHECK(Near(Display(host, bar.Id, "value"), (half + full) / 2));
		host.DrawFrame(ctx, {}, ms / 2000);
		ctx.EndFrame();
		CHECK(Near(Display(host, bar.Id, "value"), (half + full) / 2));
		host.SetReducedMotion(true);
		Draw(host, ctx);
		CHECK(Near(Display(host, bar.Id, "value"), full));
		CHECK(host.Commands().Empty());
	}

	UiDocument Bag(std::string& effectProperty, float& travel, float& duration)
	{
		auto doc = Read("inventory.wui");
		auto& root = Node(doc, "root");
		auto& bar = Node(doc, "capacity_bar");
		travel = root.Anchor.Size.x / 4;
		duration = std::stof(bar.FindProp("durationMs")->Value);
		auto effect = MakeUiEffect(UiEffectKind::Tint);
		effect.Strength = 0;
		std::string error;
		CHECK(WriteUiEffects(root, { effect }, &error));
		effectProperty = UiEffectProperty(effect.Key, "strength");
		UiTimelineField parameter;
		CHECK(DescribeUiTimelineField(root, effectProperty, parameter));
		CHECK(!DescribeUiTimelineField(root, UiEffectProperty(effect.Key, "speed"), parameter));
		UiTimelineTrack track;
		track.Clip = "Bag";
		track.GameClock = true;
		track.Curve = "Linear";
		track.Property = "layout.x";
		track.Keys = { { 0, "0" }, { duration, std::to_string(travel) } };
		CHECK(WriteUiTimelineTrack(root, track, error));
		auto duplicate = track;
		duplicate.Clip = "Second";
		CHECK(!WriteUiTimelineTrack(root, duplicate, error));
		duplicate.Relative = true;
		duplicate.Keys.back().Value = std::to_string(-travel / 2);
		CHECK(WriteUiTimelineTrack(root, duplicate, error));
		track.Property = effectProperty;
		track.Keys.back().Value = "1";
		CHECK(WriteUiTimelineTrack(root, track, error));
		track.Property = "value";
		CHECK(WriteUiTimelineTrack(bar, track, error));
		track.Keys[1].TimeMs = 0;
		CHECK(!WriteUiTimelineTrack(bar, track, error));
		auto& select = Node(doc, "tab_material");
		select.Props.push_back({ "uiScript", "scripts/ui/Bag.luau" });
		select.On = { { "Click", EncodeUiSteps({ { "call", "open" } }) } };
		Node(doc, "tab_weapon").On = { { "Click", EncodeUiSteps({ { "reverse", "Bag" } }) } };
		Node(doc, "drop_button").On = { { "Click", EncodeUiSteps({ { "call", "bad" } }) } };
		Node(doc, "drop_button").Props.push_back({ "uiScript", "scripts/ui/Bag.luau" });
		return doc;
	}

	void RoundTrip(const UiDocument& doc)
	{
		const auto dir = fs::temp_directory_path() / ("we-timeline-" + NewUiKey());
		CHECK(fs::create_directory(dir));
		struct Cleanup
		{
			fs::path Path;
			~Cleanup() { std::error_code ec; fs::remove_all(Path, ec); }
		} cleanup { dir };
		for (const auto* file : { "inventory.wui", "inventory.ui.luau" })
		{
			const auto path = dir / file;
			std::ofstream out(path, std::ios::binary);
			out << (path.extension() == ".wui" ? UiDocumentIO::Serialize(doc) : UiLuauDocument::Serialize(doc));
			out.close();
			CHECK(out);
			UiDocument loaded;
			CHECK(UiDocumentIO::LoadFile(path, loaded));
			CHECK(UiDocumentsEquivalent(doc, loaded));
			UiTimeline timeline;
			timeline.Attach(loaded);
			CHECK(timeline.Diagnostics().empty() && timeline.CanControl({ "play", "Bag" }));
		}
	}

	void MultiTrack()
	{
		std::string effect;
		float travel = 0, ms = 0;
		const auto doc = Bag(effect, travel, ms);
		RoundTrip(doc);
		UiHost host;
		host.InitializeSimulation(kAssets);
		host.SetBehaviorLoader([](const fs::path& logical, std::string& bytes, std::string&) {
			CHECK(logical == "scripts/ui/Bag.luau");
			bytes = R"(return {
				open = function() ui.play("Bag") ui.request("inventory.pick.3") end,
				bad = function() ui.stop("Bag") ui.seek("Missing", 1) end
			})";
			return true;
		});
		CHECK(host.OpenDraft(doc, "ui/inventory.wui"));
		Wui::WuiContext ctx;
		Draw(host, ctx);
		const auto instance = host.PageInstance(host.Screen());
		const auto origin = host.Screen().RectOf("root");
		const auto center = Center(host, "slot_1");
		Click(host, "tab_material");
		CHECK(host.Commands().Size() == 1 && host.Commands().Commands().front().Command == "inventory.pick.3");
		CHECK(host.Timeline().Playing("Bag"));
		host.ClearCommands();
		Draw(host, ctx, ms / 1000, 0);
		CHECK(Near(host.Timeline().TimeMs("Bag"), 0));
		Draw(host, ctx, 0, ms / 2000, false);
		CHECK(Near(host.Screen().RectOf("root").X, origin.X + travel / 2));
		CHECK(Near(Display(host, "capacity_bar", "value"), 0.5f));
		CHECK(Near(Display(host, "root", effect), 0.5f));
		auto moved = Center(host, "slot_1");
		CHECK(Near(moved.x - center.x, travel * host.Screen().Viewport().Scale / 2));
		CHECK(host.Screen().HitTest(moved) && host.Screen().HitTest(moved)->Id == "slot_1");
		host.DrawFrame(ctx, {}, 0, ms / 2000);
		ctx.EndFrame();
		CHECK(Near(host.Timeline().TimeMs("Bag"), ms / 2) && host.Commands().Empty());
		Click(host, "drop_button");
		CHECK(!host.LastBehaviorError().empty() && host.Timeline().Playing("Bag"));
		Click(host, "tab_weapon");
		Draw(host, ctx);
		CHECK(Near(host.Screen().RectOf("root").X, origin.X + travel / 2));
		Draw(host, ctx, 0, ms / 4000);
		CHECK(Near(host.Screen().RectOf("root").X, origin.X + travel / 4));
		host.SetProperty("capacity_bar", "value", "0.8");
		CHECK(host.ControlTimeline(instance, { "seek", "Bag", ms / 2 }));
		CHECK(host.ControlTimeline(instance, { "seek", "Second", ms / 2 }));
		Draw(host, ctx);
		CHECK(Near(host.Screen().RectOf("root").X, origin.X + travel / 4));
		CHECK(host.Commands().Empty());
		CHECK(host.ControlTimeline(instance, { "stop", "Second" }));
		CHECK(host.ControlTimeline(instance, { "stop", "Bag" }));
		Draw(host, ctx);
		CHECK(Near(Display(host, "capacity_bar", "value"), 0.8f));
		CHECK(Near(host.Screen().RectOf("root").X, origin.X) && host.Commands().Empty());
		CHECK(host.ControlTimeline(instance, { "play", "Bag" }));
		host.SetReducedMotion(true);
		Draw(host, ctx, 0, ms / 2000);
		CHECK(!host.Timeline().Playing("Bag") && Near(host.Screen().RectOf("root").X, origin.X));
		CHECK(host.Commands().Empty());

		auto preview = doc;
		PreviewUiTimeline(preview, "Bag", ms / 2, false);
		CHECK(Near(Node(preview, "root").Anchor.Offset.x, travel / 2));
		CHECK(Near(doc.FindNode("root")->Anchor.Offset.x, 0));
		auto broken = doc;
		Node(broken, "capacity_bar").Type = "Label";
		UiTimeline partial;
		partial.Attach(broken);
		CHECK(!partial.Diagnostics().empty());
		CHECK(partial.Control({ "seek", "Bag", ms / 2 }));
		UiPropertyOverrideTable values;
		partial.Compose(values);
		CHECK(!values.Find("capacity_bar", "value") && values.Find("root", effect));
		host.CloseDocument();
		CHECK(!host.ControlTimeline(instance, { "play", "Bag" }));
	}

	void LoopAndProjection()
	{
		auto doc = Read("showcase_actions.wui");
		auto& button = doc.Nodes.front();
		UiTimelineTrack loop;
		loop.Property = "layout.y";
		loop.Loop = loop.AutoPlay = true;
		loop.Curve = "Linear";
		const float top = button.Anchor.Offset.y;
		const float travel = 2 * button.Anchor.Size.y;
		const float duration = std::stof(Read("hud.wui").FindNode("hp_bar")->FindProp("durationMs")->Value);
		loop.Keys = { { 0, std::to_string(top) }, { duration, std::to_string(top + travel) } };
		std::string error;
		CHECK(WriteUiTimelineTrack(button, loop, error));
		UiHost host;
		host.InitializeSimulation(kAssets);
		CHECK(host.OpenDraft(doc, "ui/showcase_actions.wui"));
		Wui::WuiContext ctx;
		UiSurface surface { doc.Design.Resolution, 1, 1, 1 };
		host.SetSurface(surface);
		Draw(host, ctx);
		const auto before = Center(host, button.Id);
		Wui::WuiInputState press, release;
		press.MousePos = release.MousePos = before;
		press.MouseDown[0] = press.MouseClicked[0] = release.MouseReleased[0] = true;
		CHECK(host.RouteInput(press));
		Draw(host, ctx, 2.75f * duration / 1000);
		CHECK(Near(host.Timeline().TimeMs("Main"), 0.75f * duration));
		host.RouteInput(release);
		CHECK(host.Commands().Empty());
		const auto location = host.Screen().RectOf(button.Id);
		const auto scale = host.Screen().Viewport().LayoutScale;
		surface.Projection = 0.5f;
		surface.TextScale = 1.25f;
		surface.PhysicalOrigin = { surface.PhysicalSize.x / 8, surface.PhysicalSize.y / 8 };
		host.SetSurface(surface);
		Draw(host, ctx);
		CHECK(Near(host.Screen().Viewport().LayoutScale, scale));
		CHECK(Near(host.Screen().Viewport().Scale, scale * surface.Projection));
		CHECK(Near(host.Screen().Viewport().TextScale, surface.TextScale));
		CHECK(Near(host.Screen().RectOf(button.Id).Y, location.Y));
		const auto after = Center(host, button.Id);
		CHECK(host.Screen().HitTest(after) && host.Screen().HitTest(after)->Id == button.Id);
		CHECK(host.Commands().Empty());
	}
}

int main()
{
	try
	{
		HealthRetarget();
		MultiTrack();
		LoopAndProjection();
	}
	catch (const std::exception& e)
	{
		std::fprintf(stderr, "World.UiTimeline FAILED: %s\n", e.what());
		return 1;
	}
	std::puts("World.UiTimeline OK");
	return 0;
}
