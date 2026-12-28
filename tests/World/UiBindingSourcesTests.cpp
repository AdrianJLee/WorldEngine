//
//

#include "World/Core/Log.h"
#include "World/Core/KeyCodes.h"
#include "World/Core/Timestep.h"
#include "World/Core/WorldContext.h"
#include "World/Gameplay/Framework/EventBus.h"
#include "World/Gameplay/Runtime/GameApp.h"
#include "World/Gameplay/Runtime/GameHost.h"
#include "World/Level/Authoring/LevelPackage.h"
#include "World/Scene/Components.h"
#include "World/Scene/Entity.h"
#include "World/Scene/Scene.h"
#include "World/Schema/SchemaRegistry.h"
#include "World/Script/Runtime/ScriptComponentRegistry.h"
#include "World/Script/Runtime/ScriptEngine.h"
#include "World/Script/Vm/LuauVm.h"
#include "World/UI/UiBinding.h"
#include "World/UI/UiBindingSources.h"
#include "World/UI/UiCommandRouter.h"
#include "World/UI/UiDocument.h"
#include "World/UI/UiHost.h"
#include "World/UI/UiNavigator.h"
#include "World/UI/UiNodeRegistry.h"
#include "World/UI/UiPainter.h"
#include "World/UI/UiScreen.h"
#include "World/Utils/Paths.h"
#include "World/WUI/WuiContext.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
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

	void CheckStr(const std::string& actual, const std::string& expected, const char* expression, int line)
	{
		if (actual != expected)
		{
			throw std::runtime_error(std::string("line ") + std::to_string(line) + ": " + expression +
				" (actual '" + actual + "', expected '" + expected + "')");
		}
	}
#define CHECK_STR(actual, expected) CheckStr((actual), (expected), #actual " == " #expected, __LINE__)

	void CheckContains(const std::string& text, const std::string& needle, const char* expression, int line)
	{
		if (text.find(needle) == std::string::npos)
		{
			throw std::runtime_error(std::string("line ") + std::to_string(line) + ": " + expression +
				" ('" + text + "' does not contain '" + needle + "')");
		}
	}
#define CHECK_CONTAINS(text, needle) CheckContains((text), (needle), #text " contains " #needle, __LINE__)


	UiNode MakeNode(std::string id, std::string type)
	{
		UiNode node;
		node.Id = std::move(id);
		node.Type = std::move(type);
		return node;
	}

	UiDocument MakeDoc(std::vector<UiNode> roots, std::string screen = "HUD")
	{
		UiDocument doc;
		doc.Screen = std::move(screen);
		doc.Nodes = std::move(roots);
		return doc;
	}

	UiScreen BuildScreen(const UiDocument& doc)
	{
		UiScreen screen;
		std::string error;
		Check(screen.Build(doc, &error), ("screen build: " + error).c_str(), __LINE__);
		return screen;
	}

	std::string ResolveSingle(const std::string& source, UiBindingContext* context, bool& ok)
	{
		UiNode node = MakeNode("n", "Label");
		node.Bind.push_back(UiBindingDecl { "text", source });
		const UiScreen screen = BuildScreen(MakeDoc({ std::move(node) }));

		UiBindingTable table;
		table.Attach(screen);
		table.Refresh(UiBindingDataSource { 1, context });

		std::string value;
		ok = table.Value("n", "text", value);
		if (ok)
			return value;
		return table.Warnings().empty() ? std::string("(no warning)") : table.Warnings().front().Message;
	}


	void TestEcsResolverReadsRealComponentFields()
	{
		WorldContext context;
		Scene scene(context);
		Entity player = Entity::CreateEntity(&scene, "Player");
		player.AddComponent<TransformComponent>();
		player.GetComponent<TransformComponent>().Location = glm::vec3 { 1.5f, -2.0f, 3.0f };

		RegisterEcsBindingResolver();
		UiBindingContext bindingContext { &scene, nullptr };

		bool ok = false;
		CHECK_STR(ResolveSingle("ecs:Player/World::TransformComponent/Location", &bindingContext, ok), "1.5,-2,3");
		CHECK(ok);
		CHECK_STR(ResolveSingle("ecs:Player/TransformComponent/Location", &bindingContext, ok), "1.5,-2,3");
		CHECK(ok);
		CHECK_STR(ResolveSingle("ecs:World::TransformComponent/Location", &bindingContext, ok), "1.5,-2,3");
		CHECK(ok);
		CHECK_STR(ResolveSingle("ecs:Player/World::TagComponent/Tag", &bindingContext, ok), "Player");
		CHECK(ok);
		const std::string handleSource =
			"ecs:" + std::to_string(static_cast<uint32_t>(player)) + "/World::TransformComponent/Location";
		CHECK_STR(ResolveSingle(handleSource, &bindingContext, ok), "1.5,-2,3");
		CHECK(ok);
	}

	void TestEcsResolverFailuresAreReadable()
	{
		WorldContext context;
		Scene scene(context);
		Entity player = Entity::CreateEntity(&scene, "Player");
		player.AddComponent<TransformComponent>();
		Entity::CreateEntity(&scene, "NoTransform");

		RegisterEcsBindingResolver();
		UiBindingContext bindingContext { &scene, nullptr };

		bool ok = true;
		std::string message;

		message = ResolveSingle("ecs:Missing/World::TransformComponent/Location", &bindingContext, ok);
		CHECK(!ok);
		CHECK_CONTAINS(message, "no entity named 'Missing'");

		message = ResolveSingle("ecs:Player/NopeComponent/Location", &bindingContext, ok);
		CHECK(!ok);
		CHECK_CONTAINS(message, "no component type 'NopeComponent'");

		message = ResolveSingle("ecs:Player/World::TransformComponent/Nope", &bindingContext, ok);
		CHECK(!ok);
		CHECK_CONTAINS(message, "has no field 'Nope'");

		message = ResolveSingle("ecs:NoTransform/World::TransformComponent/Location", &bindingContext, ok);
		CHECK(!ok);
		CHECK_CONTAINS(message, "has no component 'World::TransformComponent'");

		message = ResolveSingle("ecs:World::MeshRendererComponent/MeshIndex", &bindingContext, ok);
		CHECK(!ok);
		CHECK_CONTAINS(message, "no entity has component");

		message = ResolveSingle("ecs:Player/World::TransformComponent/Location", nullptr, ok);
		CHECK(!ok);
		CHECK_CONTAINS(message, "needs a scene");
	}

	void TestChangeDetectionUsesVersion()
	{
		WorldContext context;
		Scene scene(context);
		Entity player = Entity::CreateEntity(&scene, "Player");
		player.AddComponent<TransformComponent>();
		player.GetComponent<TransformComponent>().Location = glm::vec3 { 1.0f, 0.0f, 0.0f };

		UiNode node = MakeNode("hp", "Label");
		node.Bind.push_back(UiBindingDecl { "text", "ecs:Player/World::TransformComponent/Location" });
		const UiScreen screen = BuildScreen(MakeDoc({ std::move(node) }));

		UiBindingTable table;
		table.Attach(screen);
		UiBindingContext bindingContext { &scene, nullptr };

		CHECK(table.Refresh(UiBindingDataSource { 7, &bindingContext }) == 1);
		std::string value;
		CHECK(table.Value("hp", "text", value));
		CHECK_STR(value, "1,0,0");

		CHECK(table.Refresh(UiBindingDataSource { 7, &bindingContext }) == 0);

		player.GetComponent<TransformComponent>().Location = glm::vec3 { 9.0f, 0.0f, 0.0f };
		CHECK(table.Refresh(UiBindingDataSource { 7, &bindingContext }) == 0);
		CHECK(table.Value("hp", "text", value));
		CHECK_STR(value, "1,0,0");

		CHECK(table.Refresh(UiBindingDataSource { 8, &bindingContext }) == 1);
		CHECK(table.Value("hp", "text", value));
		CHECK_STR(value, "9,0,0");
		// Domain is part of the cache key even if the clock and runtime pointer are identical.
		CHECK(table.Refresh(UiBindingDataSource { 8, &bindingContext, true }) == 0);
		CHECK(!table.HasValue("hp", "text"));
		CHECK(table.Refresh(UiBindingDataSource { 8, &bindingContext }) == 1);
	}


	void TestServiceResolverWithoutSessionIsReadable()
	{
		Gameplay::GameApp::Shutdown();
		RegisterBuiltinBindingSources(nullptr);

		bool ok = true;
		const std::string message = ResolveSingle("service:level.state", nullptr, ok);
		CHECK(!ok);
		CHECK_CONTAINS(message, "needs an active GameApp session");
	}

	void TestServiceResolverReadsSession()
	{
		Gameplay::GameApp::Shutdown();
		Gameplay::GameAppDesc desc;
		desc.ProjectId = "we-ui-binding-sources-test";
		Gameplay::GameApp::Create(desc);
		Gameplay::GameApp& app = Gameplay::GameApp::Get();

		RegisterBuiltinBindingSources(&app);
		UiBindingContext bindingContext { nullptr, &app };

		bool ok = false;
		CHECK_STR(ResolveSingle("service:level.state", &bindingContext, ok), "Idle");
		CHECK(ok);
		CHECK_STR(ResolveSingle("service:level.loading", &bindingContext, ok), "0");
		CHECK(ok);
		CHECK_STR(ResolveSingle("service:input.players", &bindingContext, ok), "0");
		CHECK(ok);
		CHECK_STR(ResolveSingle("service:input.jump", &bindingContext, ok), "0");
		CHECK(ok);
		CHECK_STR(ResolveSingle("service:save.exists", &bindingContext, ok), "0");
		CHECK(ok);

		const std::string message = ResolveSingle("service:nope.query", &bindingContext, ok);
		CHECK(!ok);
		CHECK_CONTAINS(message, "unknown service query 'service:nope.query'");

		UiBindingContext fallbackOnly { nullptr, nullptr };
		CHECK_STR(ResolveSingle("service:level.primary", &fallbackOnly, ok), "");
		CHECK(ok);

		Gameplay::GameApp::Shutdown();
		RegisterBuiltinBindingSources(nullptr);
	}


	void TestOverrideTableSemantics()
	{
		UiPropertyOverrideTable overrides;
		CHECK(overrides.Empty());
		CHECK(overrides.Find("hp", "text") == nullptr);

		CHECK(overrides.Find("", "") == nullptr);
		overrides.Set("", "text", "x");
		overrides.Set("hp", "", "x");
		CHECK(overrides.Count() == 0);

		overrides.Set("hp", "text", "50");
		CHECK(overrides.Count() == 1);
		const std::string* value = overrides.Find("hp", "text");
		CHECK(value != nullptr && *value == "50");

		overrides.Set("hp", "text", "60");
		CHECK(overrides.Count() == 1);
		value = overrides.Find("hp", "text");
		CHECK(value != nullptr && *value == "60");

		overrides.Set("hp", "color", "#FF0000");
		CHECK(overrides.Count() == 2);
		CHECK(overrides.Find("hp", "text") != nullptr);
		CHECK(overrides.Find("hp", "color") != nullptr);

		overrides.Clear();
		CHECK(overrides.Empty());
		CHECK(overrides.Find("hp", "text") == nullptr);
	}

	void TestPainterPrefersOverrideValue()
	{
		UiNode node = MakeNode("lbl", "Label");
		node.Props.push_back(UiProp { "text", "document" });
		UiDocument doc = MakeDoc({ std::move(node) });
		UiScreen screen = BuildScreen(doc);

		UiSurface surface;
		surface.PhysicalSize = glm::vec2 { 1280.0f, 720.0f };
		surface.DpiScale = 1.0f;
		CHECK(screen.Layout(ComputeUiViewport(doc.Design, doc.SafeArea, surface)));

		Wui::WuiInputState input;
		input.ViewportSize = surface.PhysicalSize;

		{
			Wui::WuiContext ctx;
			ctx.BeginFrame(input);
			const UiPaintResult result = UiPainter::Paint(ctx, screen);
			CHECK(result.Ok());
			bool sawDocument = false;
			for (const Wui::WuiDrawCommand& command : ctx.Commands())
				if (command.Kind == Wui::WuiDrawKind::Text && command.Text == "document")
					sawDocument = true;
			CHECK(sawDocument);
		}

		{
			UiPropertyOverrideTable overrides;
			overrides.Set("lbl", "text", "bound");
			UiPaintOptions options;
			options.RegisterAccessibility = false;
			options.Overrides = &overrides;

			Wui::WuiContext ctx;
			ctx.BeginFrame(input);
			const UiPaintResult result = UiPainter::Paint(ctx, screen, options);
			CHECK(result.Ok());
			bool sawOverride = false;
			bool sawDocument = false;
			for (const Wui::WuiDrawCommand& command : ctx.Commands())
			{
				if (command.Kind != Wui::WuiDrawKind::Text)
					continue;
				if (command.Text == "bound")
					sawOverride = true;
				if (command.Text == "document")
					sawDocument = true;
			}
			CHECK(sawOverride);
			CHECK(!sawDocument);
			const UiProp* prop = screen.Document().FindNode("lbl")->FindProp("text");
			CHECK(prop != nullptr && prop->Value == "document");
		}
	}


	void TestCommandRouterEmitsEvents()
	{
		Gameplay::EventBus events;
		std::vector<UiCommandEvent> received;
		events.Subscribe<UiCommandEvent>([&received](const UiCommandEvent& event)
		{
			received.push_back(event);
		});

		UiCommandQueue queue;
		queue.Push(UiInputCommand { "btn.start", "Click", "game.start", std::string() });
		queue.Push(UiInputCommand { "hp.bar", "Change", std::string(), std::string() });

		const UiCommandDispatchResult result = UiCommandRouter::Dispatch(queue, events);
		CHECK(result.Dispatched == 2);
		CHECK(result.Navigations == 0);
		CHECK(events.GetPendingCount() == 2);
		CHECK(received.empty());
		CHECK(events.DispatchPending() == 2);
		CHECK(received.size() == 2);
		CHECK_STR(std::string(received[0].NodeId), "btn.start");
		CHECK_STR(std::string(received[0].Event), "Click");
		CHECK_STR(std::string(received[0].Command), "game.start");
		CHECK_STR(std::string(received[1].Command), "");

		const std::string longId(200, 'n');
		UiCommandQueue truncating;
		truncating.Push(UiInputCommand { longId, "Click", longId, std::string() });
		truncating.Push({ "btn", "Click", std::string("game.start\0suffix", 17), {} });
		CHECK(UiCommandRouter::Dispatch(truncating, events).Dispatched == 0);
		CHECK(events.GetPendingCount() == 0 && events.DispatchPending() == 0);
		CHECK(received.size() == 2);
	}

	void TestDeferredLevelBoundary()
	{
		Gameplay::EventBus events;
		UiDocument hud;
		CHECK(UiDocumentIO::LoadFile(std::filesystem::absolute("templates/project-example/assets/ui/hud.wui"), hud));
		const auto* button = hud.FindNode("heal_button");
		CHECK(button && !button->On.empty());
		UiCommandQueue queue;
		queue.Push({ button->Id, button->On.front().Event, button->On.front().Command, {} });
		const auto type = Gameplay::EventBus::TypeIdOf<UiCommandEvent>();
		int first = 0, second = 0, unrelated = 0;
		events.Subscribe<int>([&](int value) { unrelated += value; });
		CHECK(UiCommandRouter::Dispatch(queue, events).Dispatched == 1);
		events.EmitDeferred(7);
		events.CancelPending(type);
		CHECK(events.GetPendingCount() == 1 && events.DispatchPending() == 1 && unrelated == 7);

		// Simulate a primary-level change from inside an existing subscriber. The
		// detached batch must skip the old UI events but retain non-UI events.
		auto old = events.Subscribe<UiCommandEvent>([&](const UiCommandEvent&) {
			++first;
			events.CancelPending(type);
			events.Subscribe<UiCommandEvent>([&](const UiCommandEvent&) { ++second; });
			events.EmitDeferred(UiCommandEvent {});
		});
		events.Subscribe<UiCommandEvent>([&](const UiCommandEvent&) { ++second; });
		CHECK(UiCommandRouter::Dispatch(queue, events).Dispatched == 1);
		CHECK(UiCommandRouter::Dispatch(queue, events).Dispatched == 1);
		events.EmitDeferred(11);
		CHECK(events.DispatchPending() == 2);
		CHECK(first == 1 && second == 0 && unrelated == 18);
		events.Unsubscribe(old);
		CHECK(events.DispatchPending() == 1 && second == 2);
	}

	void TestPrimaryLevelUiLifetime()
	{
		const auto assets = std::filesystem::absolute("templates/project-example/assets");
		WorldContext context;
		UiHost ui;
		Gameplay::GameHost host;
		Gameplay::GameAppDesc desc;
		desc.ProjectId = "we-test-primary-ui";
		desc.ContentRoot = assets;
		host.Init(desc, context);
		ui.InitializeForLevels(assets);
		host.SetUiHost(ui, "ui/showcase_actions.wui");
		auto& app = Gameplay::GameApp::Get();
		auto& events = app.Events();
		Level::LevelPackage level;
		std::string error;
		CHECK(level.Load(assets / "scenes/GameUiShowcase.wlevel", &error));
		auto play = level.Instantiate(context);
		CHECK(play);
		play->GetWorldSettings().UiEntry = "ui/hud.wui";
		host.SetScene(play, true);
		const auto initial = ui.PageInstance(ui.Screen());
		CHECK(initial && ui.Screen().Document().Screen == "HUD");
		const auto* button = ui.Screen().Document().FindNode("heal_button");
		CHECK(button && !button->On.empty());
		UiCommandQueue queue;
		queue.Push({ button->Id, button->On.front().Event, button->On.front().Command, {},
			ui.Screen().Document().DocumentKey, button->NodeKey, initial });
		host.SetScene(play, true);
		CHECK(ui.PageInstance(ui.Screen()) == initial);
		int delivered = 0;
		events.Subscribe<UiCommandEvent>([&](const UiCommandEvent&) { ++delivered; });
		CHECK(UiCommandRouter::Dispatch(queue, events, &ui.Navigator()).Dispatched == 1);
		CHECK(!host.LoadLevelById("unknown-level"));
		CHECK(host.LoadLevelById("InputAndUiShowcase", true));
		app.Levels().Pump();
		CHECK(app.Levels().FindScene("InputAndUiShowcase"));
		CHECK(host.GetScene() == play && ui.PageInstance(ui.Screen()) == initial);
		events.DispatchPending();
		CHECK(delivered == 1);
		CHECK(UiCommandRouter::Dispatch(queue, events, &ui.Navigator()).Dispatched == 1);
		CHECK(host.LoadLevelById("GameUiShowcase"));
		CHECK(host.GetScene() == play && ui.PageInstance(ui.Screen()) == initial);
		app.Levels().Pump();
		CHECK(host.GetScene() != play && ui.PageInstance(ui.Screen()) != initial);
		CHECK_STR(ui.Screen().Document().Screen, "ShowcaseActions");
		CHECK(UiCommandRouter::Dispatch(queue, events, &ui.Navigator()).Dispatched == 0);
		events.DispatchPending();
		CHECK(delivered == 1);
		auto managed = level.Instantiate(context);
		CHECK(managed);
		managed->GetWorldSettings().UiEntry = "script";
		host.SetScene(managed, true);
		CHECK(!ui.Enabled());
		host.Shutdown();
		ui.Shutdown();
		RegisterBuiltinBindingSources(nullptr);
	}

	void TestSimulationCannotReadGameplay()
	{
		const auto assets = std::filesystem::absolute("templates/project-example/assets");
		UiDocument draft;
		CHECK(UiDocumentIO::LoadFile(assets / "ui/showcase_actions.wui", draft));
		auto& control = draft.Nodes.front();
		control.Bind = { { "label", "script:scripts/levels/ScriptingShowcase.luau.value" },
			{ "disabled", "service:level.loading" }, { "visible", "ecs:Player/TransformComponent/Location" },
			{ "fontSize", "const:18" } };
		UiHost game, simulation;
		simulation.InitializeSimulation(assets);
		CHECK(UiHost::GetActive() == nullptr);
		game.InitializeForLevels(assets);
		CHECK(UiHost::GetActive() == &game);
		CHECK(simulation.OpenDraft(draft, "ui/showcase_actions.wui"));
		const auto script = UiBinding::FindResolver("script");
		const auto service = UiBinding::FindResolver("service");
		const auto ecs = UiBinding::FindResolver("ecs");
		const auto literal = UiBinding::FindResolver("const");
		CHECK(script && service && ecs && literal);
		static int calls = 0;
		const auto probe = +[](const UiBindingSource&, void*, std::string& out, std::string*) {
			++calls;
			out = "unexpected";
			return true;
		};
		for (const auto* name : { "script", "service", "ecs", "const" })
			CHECK(UiBinding::RegisterResolver(name, probe));
		Wui::WuiContext ctx;
		Wui::WuiInputState input;
		input.ViewportSize = draft.Design.Resolution;
		ctx.BeginFrame(input);
		simulation.SetBindingRuntime({}, 42);
		simulation.DrawFrame(ctx, input);
		ctx.EndFrame();
		CHECK(calls == 0);
		CHECK(simulation.Bindings().Warnings().size() == 3);
		CHECK_STR(simulation.GetProperty(control.Id, "fontSize"), "18");
		CHECK_STR(simulation.GetProperty(control.Id, "label"), control.FindProp("label")->Value);
		CHECK(UiBinding::RegisterResolver("script", script));
		CHECK(UiBinding::RegisterResolver("service", service));
		CHECK(UiBinding::RegisterResolver("ecs", ecs));
		CHECK(UiBinding::RegisterResolver("const", literal));
		simulation.Shutdown();
		CHECK(UiHost::GetActive() == &game);
		game.Shutdown();
	}

	void TestHostNavigationBatch()
	{
		const auto assets = std::filesystem::absolute("templates/project-example/assets");
		UiHost game, simulation;
		game.InitializeForLevels(assets);
		CHECK(game.OpenDocument("ui/hud.wui"));
		simulation.InitializeSimulation(assets);
		const auto& hud = game.Screen().Document();
		const auto* button = hud.FindNode("inventory_button");
		CHECK(button && !button->On.empty());
		const auto root = game.PageInstance(game.Screen());
		Wui::WuiContext ctx;
		Wui::WuiInputState input;
		input.ViewportSize = hud.Design.Resolution;
		const auto draw = [&] {
			ctx.BeginFrame(input);
			game.DrawFrame(ctx, input);
			ctx.EndFrame();
		};
		draw();
		const auto box = game.Screen().Viewport().DesignRectToPhysical(game.Screen().RectOf(button->Id));
		CHECK(box.W > 0 && box.H > 0);
		input.MousePos = { box.X + box.W / 2, box.Y + box.H / 2 };
		input.MouseDown[0] = input.MouseClicked[0] = true;
		CHECK(game.RouteInput(input) && game.InputRouter().HasCapture());
		UiInputCommand open { button->Id, button->On.front().Event, "ui.open:ui/inventory.wui", {},
			hud.DocumentKey, button->NodeKey, root };
		UiCommandQueue batch;
		batch.Push(open);
		batch.Push({ button->Id, open.Event, button->On.front().Command, {} });
		Gameplay::EventBus events;
		auto& nav = game.Navigator();
		UiPageCallbacks callbacks;
		uint64_t first = 0;
		callbacks.OnEnter = [&](const UiPage& page) {
			first = page.Instance;
			CHECK(UiCommandRouter::Dispatch(batch, events, &nav).Dispatched == 0);
			game.CloseDocument();
			CHECK(page.Instance == first && page.Name == "Inventory");
		};
		nav.SetPageCallbacks(callbacks);
		const auto interrupted = UiCommandRouter::Dispatch(batch, events, &nav);
		CHECK(first && !game.Enabled() && !game.FindPage(first) && nav.Layers().empty());
		CHECK(interrupted.Dispatched == 0 && events.GetPendingCount() == 0);
		nav.SetPageCallbacks({});
		CHECK(game.OpenDocument("ui/hud.wui"));
		CHECK(game.PageInstance(game.Screen()) != root);
		input.MouseClicked[0] = false;
		draw();
		input.MouseDown[0] = false;
		input.MouseReleased[0] = true;
		game.RouteInput(input);
		CHECK(game.Commands().Empty() && !game.InputRouter().HasCapture());
		UiCommandQueue retired;
		retired.Push(open);
		CHECK(UiCommandRouter::Dispatch(retired, events, &nav).Dispatched == 0);

		// The entry callback may write through the public page API, which
		// materializes a hosted frame before LoadPageDocument returns.
		callbacks.OnEnter = [&](const UiPage& page) {
			const auto* title = page.Screen->Document().FindNode("stock_label");
			CHECK(title && game.SetPageProperty(page.Instance, title->NodeKey, "text", "Entering"));
		};
		nav.SetPageCallbacks(callbacks);
		open.PageInstance = game.PageInstance(game.Screen());
		batch.Clear();
		batch.Push(open);
		batch.Push({ open.NodeId, open.Event, "ui.close", {} });
		CHECK(UiCommandRouter::Dispatch(batch, events, &nav).Dispatched == 1);
		CHECK(nav.Count() == 1 && game.FindPage(nav.Top()->Instance) == nav.Top()->Screen);
		const auto bag = nav.Top()->Instance;
		const auto* title = nav.Top()->Screen->Document().FindNode("stock_label");
		std::string value;
		CHECK(title && game.GetPageProperty(bag, title->NodeKey, "text", value) && value == "Entering");
		UiCommandQueue close;
		close.Push({ "close_button", "Click", "ui.close", {}, {}, {}, bag });
		close.Push(open); // The now-exposed HUD did not receive this gesture.
		CHECK(UiCommandRouter::Dispatch(close, events, &simulation.Navigator()).Dispatched == 0);
		CHECK(nav.Count() == 1 && simulation.Navigator().Empty());
		CHECK(UiCommandRouter::Dispatch(close, events, &nav).Dispatched == 1);
		CHECK(nav.Empty() && !game.FindPage(bag) && game.Enabled());
		CHECK(events.GetPendingCount() == 0 && UiHost::GetActive() == &game);
		nav.SetPageCallbacks({});
		game.Shutdown();
	}

	void TestCommandRouterNavigation()
	{
		const UiScreen pageA = BuildScreen(MakeDoc({ MakeNode("a", "Panel") }, "PageA"));
		const UiScreen pageB = BuildScreen(MakeDoc({ MakeNode("b", "Panel") }, "PageB"));

		UiNavigator navigator;
		CHECK(navigator.Push(MakeUiPage(pageA)));
		CHECK(navigator.PushModal(MakeUiPage(pageB)));
		CHECK(navigator.ModalCount() == 1);

		Gameplay::EventBus events;
		std::size_t received = 0;
		events.Subscribe<UiCommandEvent>([&received](const UiCommandEvent&) { ++received; });

		UiCommandQueue close;
		close.Push(UiInputCommand { "pause.close", "Click", " ui.close ", std::string() });
		const UiCommandDispatchResult closed = UiCommandRouter::Dispatch(close, events, &navigator);
		CHECK(closed.Dispatched == 1);
		CHECK(closed.Navigations == 1);
		CHECK(navigator.ModalCount() == 0);
		CHECK(navigator.Count() == 1);

		UiCommandQueue back;
		back.Push(UiInputCommand { "hud.back", "Click", "ui.back", std::string() });
		const UiCommandDispatchResult wentBack = UiCommandRouter::Dispatch(back, events, &navigator);
		CHECK(wentBack.Navigations == 1);
		CHECK(navigator.Count() == 0);

		CHECK(events.GetPendingCount() == 0);
		CHECK(events.DispatchPending() == 0);
		CHECK(received == 0);
		CHECK(UiCommandRouter::IsLocalCommand("ui.open:ui/inventory.wui"));
		CHECK(!UiCommandRouter::CanBindAction("ui.open:ui/inventory.wui"));

		CHECK(navigator.Push(MakeUiPage(pageA)));
		UiCommandQueue noNavigator;
		noNavigator.Push(UiInputCommand { "hud.close", "Click", "ui.close", std::string() });
		const UiCommandDispatchResult passive = UiCommandRouter::Dispatch(noNavigator, events, nullptr);
		CHECK(passive.Dispatched == 0);
		CHECK(passive.Navigations == 0);
		CHECK(navigator.Count() == 1);
		CHECK(events.DispatchPending() == 0);
	}


	void TestUiHostBindingPipeline()
	{
		WorldContext context;
		Scene scene(context);
		Entity player = Entity::CreateEntity(&scene, "Player");
		player.AddComponent<TransformComponent>();
		player.GetComponent<TransformComponent>().Location = glm::vec3 { 12.5f, 0.0f, 0.0f };

		const std::string document =
			"FormatVersion: 1\n"
			"Screen: BindHost\n"
			"Design:\n"
			"  Resolution: [1920, 1080]\n"
			"  ScaleMode: ScaleWithScreenSize\n"
			"  Match: 0.5\n"
			"Nodes:\n"
			"  - Id: hp\n"
			"    Type: Label\n"
			"    Bind:\n"
			"      text: \"ecs:Player/World::TransformComponent/Location\"\n"
			"    Anchor: { Min: [0, 0], Max: [0, 0], Pivot: [0, 0], Offset: [0, 0], Size: [200, 20] }\n";

		const std::filesystem::path path =
			std::filesystem::temp_directory_path() / "we-ui-binding-sources-test.wui";
		{
			std::ofstream file(path, std::ios::binary | std::ios::trunc);
			file << document;
			CHECK(file.good());
		}

		_putenv_s("WLD_UI_DOC", path.string().c_str());
		UiHost host;
		host.SetAccessibilityMode(UiHostAccessibilityMode::SharedChannel);
		host.Initialize(std::filesystem::path {});
		CHECK(host.Enabled());
		CHECK(host.Bindings().Count() == 1);
		CHECK(host.PropertyOverrides().Empty());

		host.SetBindingRuntime(UiBindingContext { &scene, Gameplay::GameApp::TryGet() },
			scene.CurrentWorldTick());

		Wui::WuiContext ctx;
		Wui::WuiInputState input;
		input.ViewportSize = glm::vec2 { 1280.0f, 720.0f };
		ctx.BeginFrame(input);
		host.DrawFrame(ctx, input);

		ctx.EndFrame();
		std::string value;
		CHECK(host.Bindings().Value("hp", "text", value));
		CHECK_STR(value, "12.5,0,0");
		const std::string* override = host.PropertyOverrides().Find("hp", "text");
		CHECK(override != nullptr && *override == "12.5,0,0");

		bool sawBoundText = false;
		for (const Wui::WuiDrawCommand& command : ctx.Commands())
			if (command.Kind == Wui::WuiDrawKind::Text && command.Text == "12.5,0,0")
				sawBoundText = true;
		CHECK(sawBoundText);

		host.Shutdown();
		_putenv_s("WLD_UI_DOC", "");
		std::filesystem::remove(path);
	}


	void TestScriptResolver()
	{
		World::ScriptEngine::Shutdown();
		RegisterScriptBindingResolver();
		bool ok = false;
		const std::string noVm = ResolveSingle("script:scripts/ui/hud_state.title", nullptr, ok);
		CHECK(!ok);
		CHECK_CONTAINS(noVm, "Luau VM");
		CHECK_CONTAINS(noVm, "hud_state.title");

		const std::filesystem::path root =
			std::filesystem::temp_directory_path() / "we-ui-binding-script-test";
		std::error_code cleanupError;
		std::filesystem::remove_all(root, cleanupError);
		std::filesystem::create_directories(root / "scripts" / "ui");
		{
			std::ofstream file(root / "scripts" / "ui" / "hud_state.luau",
				std::ios::binary | std::ios::trunc);
			file << "return { title = 'Hello', count = 3, ratio = 1.5, flag = true, nested = { x = 1 } }\n";
			CHECK(file.good());
		}

		struct Guard
		{
			std::filesystem::path Root;
			~Guard()
			{
				World::ScriptEngine::Shutdown();
				World::Paths::SetAssetRootOverride(std::filesystem::path());
				std::error_code error;
				std::filesystem::remove_all(Root, error);
			}
		} guard { root };

		World::Paths::SetAssetRootOverride(root);
		World::ScriptEngine::Init();
		RegisterScriptBindingResolver();

		CHECK_STR(ResolveSingle("script:scripts/ui/hud_state.title", nullptr, ok), "Hello");
		CHECK(ok);
		CHECK_STR(ResolveSingle("script:scripts/ui/hud_state.count", nullptr, ok), "3");
		CHECK(ok);
		CHECK_STR(ResolveSingle("script:scripts/ui/hud_state.ratio", nullptr, ok), "1.5");
		CHECK(ok);
		CHECK_STR(ResolveSingle("script:scripts/ui/hud_state.flag", nullptr, ok), "true");
		CHECK(ok);

		const std::string missingField = ResolveSingle("script:scripts/ui/hud_state.nope", nullptr, ok);
		CHECK(!ok);
		CHECK_CONTAINS(missingField, "hud_state");
		CHECK_CONTAINS(missingField, "nope");

		const std::string missingScript =
			ResolveSingle("script:scripts/ui/not_there.title", nullptr, ok);
		CHECK(!ok);
		CHECK_CONTAINS(missingScript, "not_there");

		const std::string nestedValue = ResolveSingle("script:scripts/ui/hud_state.nested", nullptr, ok);
		CHECK(!ok);
		CHECK_CONTAINS(nestedValue, "nested");
	}


	void TestCommandEventCarriesValue()
	{
		Gameplay::EventBus events;
		std::vector<UiCommandEvent> received;
		events.Subscribe<UiCommandEvent>([&received](const UiCommandEvent& event)
		{
			received.push_back(event);
		});

		UiCommandQueue queue;
		queue.Push(UiInputCommand { "volume.slider", "Change", "audio.volume", "0.750" });
		queue.Push(UiInputCommand { "name.field", "Commit", "profile.rename", "Ada" });
		CHECK(UiCommandRouter::Dispatch(queue, events).Dispatched == 2);
		CHECK(events.DispatchPending() == 2);
		CHECK(received.size() == 2);
		CHECK_STR(std::string(received[0].Value), "0.750");
		CHECK_STR(std::string(received[1].Value), "Ada");
		CHECK_STR(std::string(received[0].Command), "audio.volume");
		CHECK_STR(std::string(received[0].Event), "Change");

		UiCommandQueue clickOnly;
		clickOnly.Push(UiInputCommand { "btn", "Click", "duel.hide", std::string() });
		CHECK(UiCommandRouter::Dispatch(clickOnly, events).Dispatched == 1);
		CHECK(events.DispatchPending() == 1);
		CHECK(received.size() == 3);
		CHECK_STR(std::string(received[2].Value), "");

		const std::string longValue(200, 'v');
		UiCommandQueue truncating;
		truncating.Push(UiInputCommand { "n", "Click", "c", longValue });
		CHECK(UiCommandRouter::Dispatch(truncating, events).Dispatched == 0);
		CHECK(events.DispatchPending() == 0 && received.size() == 3);
	}

	Schema::Value ReadSwitchField(WorldContext& context, Entity plate, const std::string& name)
	{
		const auto* type = context.Schemas().Find("Script::SwitchMechanism");
		CHECK(type && type->Storage && plate.HasComponent(type->Storage->ComponentId));
		for (const auto& field : type->Fields)
			if (field.Name == name)
				return Schema::ReadSchemaField(field, plate.GetComponent(type->Storage->ComponentId));
		throw std::runtime_error("missing SwitchMechanism field " + name);
	}

	void TestShowcaseDocumentAction()
	{
		// CTest runs this executable at the repository root. Source assets stay read-only.
		const auto assets = std::filesystem::current_path() / "templates" / "project-example" / "assets";
		const auto documentPath = assets / "ui" / "showcase_actions.wui";
		CHECK(std::filesystem::is_regular_file(documentPath));
		WorldContext context;
		UiHost host;
		Ref<Scene> scene;
		struct Guard
		{
			WorldContext& Context;
			UiHost& Host;
			Ref<Scene>& Active;
			std::filesystem::path PreviousRoot;
			~Guard()
			{
				if (Active && Active->IsActive())
					Active->OnRuntimeStop();
				Host.Shutdown();
				ScriptEngine::SetActiveScene(nullptr);
				ScriptEngine::Shutdown();
				Active.reset();
				ScriptComponentRegistry::UnregisterAll(Context);
				Paths::SetAssetRootOverride(PreviousRoot);
			}
		} guard { context, host, scene, Paths::AssetRoot() };
		Paths::SetAssetRootOverride(assets);
		ScriptEngine::Init();
		ScriptEngine::Init(context);
		ScriptEngine::ClearScriptErrors();
		std::vector<std::string> diagnostics;
		CHECK(ScriptComponentRegistry::SyncProjectComponents(context, assets / "scripts" / "components", &diagnostics) >= 2);
		CHECK(diagnostics.empty());
		Level::LevelPackage level;
		std::string error;
		CHECK(level.Load(assets / "scenes" / "ScriptingShowcase.wlevel", &error));
		scene = level.Instantiate(context);
		CHECK(scene);
		host.SetAccessibilityMode(UiHostAccessibilityMode::SharedChannel);
		host.Initialize(assets);
		scene->OnRuntimeStart();
		CHECK(host.Enabled() && host.Screen().Document().Screen == "ShowcaseActions");
		const auto script = scene->GetWorldSettings().LevelScript;
		CHECK(script == "scripts/levels/ScriptingShowcase.luau");
		const auto* button = host.Screen().Document().FindNode("showcase_activate");
		CHECK(button && !button->NodeKey.empty() && button->FindProp("label"));
		const auto nodeKey = button->NodeKey;
		const auto idleLabel = button->FindProp("label")->Value;
		const auto mainId = host.PageInstance(host.Screen());
		CHECK(mainId != 0);
		const auto lua = [&](const std::string& source) {
			if (!ScriptEngine::GetState().RunString(source, "=showcase-action", &error))
				throw std::runtime_error(error);
		};

		// Identical document, control alias and key in two instances must not share overrides.
		CHECK(host.Navigator().PushModal(MakeUiPage(host.Screen())));
		const auto modalId = host.Navigator().TopModal()->Instance;
		CHECK(modalId != 0 && modalId != mainId);
		const std::string bindings = "local page, key = '" + std::to_string(modalId) + "', '" + nodeKey + "'\n";
		lua("assert(ui.pageInstance() == '" + std::to_string(mainId) + "')");
		lua(bindings + R"luau(
			local original = ui.get("showcase_activate", "label")
			assert(original and ui.getPage(page, key, "label") == original)
			assert(ui.setPage(page, key, "label", "Modal action"))
			assert(ui.getPage(page, key, "label") == "Modal action")
			assert(ui.get("showcase_activate", "label") == original)
			assert(not ui.setPage(page, "showcase_activate", "label", "alias is not a v2 key"))
			assert(not ui.setPage(page .. "junk", key, "label", "bad instance"))
			assert(not ui.setPage("18446744073709551616", key, "label", "overflow"))
			assert(not ui.setPage(page, key, "disabled", "invalid"))
			assert(not ui.set("showcase_activate", "fontSize", "nan"))
			assert(not ui.set("showcase_activate", "fontSize", "12px"))
			assert(not ui.set("showcase_activate", "bg", "#QQQQQQ"))
			assert(not ui.set("showcase_activate", "label", 42))
			assert(not ui.set("showcase_activate", "label", "bad", "extra"))
			assert(not ui.set("missing", "label", "bad"))
			assert(not ui.set("showcase_activate", "unknownProperty", "bad"))
			assert(ui.get("showcase_activate", "unknownProperty") == nil)
			assert(ui.set("showcase_activate", "label", ""))
			assert(ui.get("showcase_activate", "label") == "")
			assert(ui.set("showcase_activate", "label", original))
		)luau");
		CHECK(host.Navigator().PopModal());
		lua(bindings + R"luau(
			assert(ui.getPage(page, key, "label") == nil)
			assert(not ui.setPage(page, key, "label", "closed page"))
		)luau");

		Entity door = scene->GetEntityByUUID(995000000000000004ull);
		Entity alpha = scene->GetEntityByUUID(995000000000000005ull);
		Entity beta = scene->GetEntityByUUID(995000000000000006ull);
		CHECK(door.IsValid() && alpha.IsValid() && beta.IsValid());
		const float baseY = door.GetComponent<TransformComponent>().Location.y;
		const float height = std::get<float>(ReadSwitchField(context, alpha, "OpenHeight"));
		const float duration = std::get<float>(ReadSwitchField(context, alpha, "LiftDuration"));
		const float delay = std::get<float>(ReadSwitchField(context, alpha, "TriggerDelay"));
		CHECK(height > 0 && duration > 0 && delay >= 0);
		CHECK(height == std::get<float>(ReadSwitchField(context, beta, "OpenHeight")));
		const auto checkPlates = [&](bool expected) {
			CHECK(std::get<bool>(ReadSwitchField(context, alpha, "IsActivated")) == expected);
			CHECK(std::get<bool>(ReadSwitchField(context, beta, "IsActivated")) == expected);
		};
		checkPlates(false);

		Wui::WuiContext ctx;
		Wui::WuiInputState input;
		input.ViewportSize = host.Screen().Document().Design.Resolution;
		const auto draw = [&](const std::string& label) {
			ctx.BeginFrame(input);
			// A docked Play viewport is offset from the main window. Immediate
			// labels and panels must stay together when the viewport moves.
			const glm::vec2 origin{461, 76};
			ctx.SetScriptUiOrigin(origin);
			CHECK(ScriptEngine::DrawScriptUi(*scene, ctx) == 0);
			ctx.SetScriptUiOrigin({});
			const auto phase = std::find_if(ctx.Commands().begin(), ctx.Commands().end(), [](const auto& command) {
				return command.Kind == Wui::WuiDrawKind::Text && command.Text.rfind("Phase: ", 0) == 0;
			});
			CHECK(phase != ctx.Commands().end());
			CHECK(phase->Rect.X == origin.x + 28 && phase->Rect.Y == origin.y + 48);
			host.DrawFrame(ctx, input);
			CHECK(std::count_if(ctx.Commands().begin(), ctx.Commands().end(), [&](const auto& command) {
				return command.Kind == Wui::WuiDrawKind::Text && command.Text == label;
			}) == 1);
			ctx.EndFrame();
		};
		draw(idleLabel);
		const auto rect = host.Screen().RectOf("showcase_activate");
		CHECK(rect.W > 0 && rect.H > 0);
		input.MousePos = host.Screen().Viewport().DesignToPhysical({ rect.X + rect.W / 2, rect.Y + rect.H / 2 });
		input.MouseDown[0] = input.MouseClicked[0] = true;
		CHECK(host.RouteInput(input));
		CHECK(host.Commands().Empty());
		checkPlates(false);
		draw(idleLabel);
		input.MouseDown[0] = input.MouseClicked[0] = false;
		input.MouseReleased[0] = true;
		CHECK(host.RouteInput(input));
		CHECK(host.Commands().Size() == 1);
		const auto& action = host.Commands().Commands().front();
		CHECK(action.Command == "ShowcaseActivateSwitch" && action.PageInstance == mainId);
		CHECK(action.NodeKey == nodeKey && action.DocumentKey == host.Screen().Document().DocumentKey);
		Gameplay::EventBus events;
		CHECK(UiCommandRouter::Dispatch(host.Commands(), events, &host.Navigator()).Dispatched == 1);
		CHECK(events.GetPendingCount() == 0);
		host.ClearCommands();
		input.MouseReleased[0] = false;
		checkPlates(true);
		CHECK_STR(host.GetProperty("showcase_activate", "disabled"), "true");
		draw("Opening Gate...");
		input.KeyPressed = { KeyCodes::Enter };
		host.RouteInput(input);
		CHECK(host.Commands().Empty());
		input.KeyPressed.clear();

		// A scope reload must resume the in-flight lift without adding the height twice.
		constexpr float dt = 1.0f / 60.0f;
		float previous = baseY;
		bool reloaded = false;
		const int frames = static_cast<int>(std::ceil((duration + delay) / dt)) + 8;
		for (int i = 0; i < frames; ++i)
		{
			scene->OnUpdateRuntime(Timestep(dt));
			const float y = door.GetComponent<TransformComponent>().Location.y;
			CHECK(y >= previous - 0.0001f && y <= baseY + height + 0.01f);
			if (!reloaded && y > baseY + height * 0.25f && y < baseY + height * 0.75f)
			{
				CHECK(ScriptEngine::LoadLevelScript(*scene, script));
				CHECK(ScriptEngine::LoadLevelScript(*scene, script));
				CHECK(host.PageInstance(host.Screen()) == mainId);
				reloaded = true;
			}
			previous = y;
		}
		CHECK(reloaded && std::abs(previous - baseY - height) < 0.01f);
		draw("Gate Open");
		lua("events.emit('ShowcaseResetArena')");
		checkPlates(false);
		CHECK(std::abs(door.GetComponent<TransformComponent>().Location.y - baseY) < 0.01f);
		draw(idleLabel);
		input.KeyPressed = { KeyCodes::Tab };
		host.RouteInput(input);
		CHECK(host.InputRouter().FocusedId() == "showcase_activate");
		input.KeyPressed = { KeyCodes::Enter };
		host.RouteInput(input);
		CHECK(host.Commands().Size() == 1);
		CHECK(UiCommandRouter::Dispatch(host.Commands(), events, &host.Navigator()).Dispatched == 1);
		CHECK(events.GetPendingCount() == 0 && ScriptEngine::GetScriptErrorCount() == 0);
		checkPlates(true);

		// The input tutorial registers duel.hide in its real startup system.
		// Closing the HUD synchronously clears the very queue being dispatched.
		const auto previousCommands = host.Commands();
		scene->OnRuntimeStop();
		host.CloseDocument();
		Level::LevelPackage tutorial;
		CHECK(tutorial.Load(assets / "scenes/InputAndUiShowcase.wlevel", &error));
		scene = tutorial.Instantiate(context);
		CHECK(scene);
		scene->OnRuntimeStart();
		CHECK(host.Enabled() && host.Screen().Document().Screen == "HUD");
		CHECK(UiCommandRouter::Dispatch(previousCommands, events, &host.Navigator()).Dispatched == 0);
		auto player = scene->GetEntityByUUID(984000000000000006ull);
		auto warden = scene->GetEntityByUUID(984000000000000007ull);
		CHECK(player.IsValid() && warden.IsValid());
		CHECK(player.HasComponent<HealthComponent>() && warden.HasComponent<HealthComponent>());
		const auto& hero = player.GetComponent<HealthComponent>();
		const auto& enemy = warden.GetComponent<HealthComponent>();
		const auto hp = hero.CurrentHealth, targetHp = enemy.CurrentHealth;
		input = {};
		input.ViewportSize = host.Screen().Document().Design.Resolution;
		ctx.BeginFrame(input);
		host.DrawFrame(ctx, input);
		ctx.EndFrame();
		for (const auto* id : { "close", "attack_button" })
		{
			const auto box = host.Screen().Viewport().DesignRectToPhysical(host.Screen().RectOf(id));
			CHECK(box.W > 0 && box.H > 0);
			for (auto kind : { Wui::WuiEventKind::PointerDown, Wui::WuiEventKind::PointerUp })
			{
				auto& edge = input.Events.emplace_back();
				edge.Kind = kind;
				edge.Position = { box.X + box.W / 2, box.Y + box.H / 2 };
			}
		}
		CHECK(host.RouteInput(input) && host.Commands().Size() == 2);
		CHECK(host.Commands().Commands()[0].Command == "duel.hide");
		CHECK(host.Commands().Commands()[1].Command == "duel.attack");
		CHECK(UiCommandRouter::Dispatch(host.Commands(), events, &host.Navigator()).Dispatched == 1);
		CHECK(!host.Enabled() && host.Commands().Empty());
		CHECK(hero.CurrentHealth == hp && enemy.CurrentHealth == targetHp);
		CHECK(events.GetPendingCount() == 0 && ScriptEngine::GetScriptErrorCount() == 0);
	}


	void TestUiHostRejectsUnknownNodeType()
	{
		const std::filesystem::path path =
			std::filesystem::temp_directory_path() / "we-ui-host-type-guard-test.wui";
		const std::string goodDocument =
			"FormatVersion: 1\n"
			"Screen: TypeGuard\n"
			"Nodes:\n"
			"  - Id: ok\n"
			"    Type: Label\n"
			"    Props:\n"
			"      text: \"still-here\"\n"
			"    Anchor: { Min: [0, 0], Max: [0, 0], Pivot: [0, 0], Offset: [0, 0], Size: [200, 20] }\n";
		{
			std::ofstream file(path, std::ios::binary | std::ios::trunc);
			file << goodDocument;
			CHECK(file.good());
		}

		_putenv_s("WLD_UI_DOC", path.string().c_str());
		UiHost host;
		host.SetAccessibilityMode(UiHostAccessibilityMode::SharedChannel);
		host.Initialize(std::filesystem::path {});
		CHECK(host.Enabled());
		CHECK_STR(host.DocumentPath(), path.string());

		const std::string badDocument =
			"FormatVersion: 1\n"
			"Screen: TypeGuard\n"
			"Nodes:\n"
			"  - Id: root\n"
			"    Type: Label\n"
			"    Children:\n"
			"      - Id: a\n"
			"        Type: NoSuchA\n"
			"      - Id: b\n"
			"        Type: NoSuchB\n"
			"      - Id: c\n"
			"        Type: NoSuchC\n"
			"      - Id: d\n"
			"        Type: NoSuchD\n";
		{
			std::ofstream file(path, std::ios::binary | std::ios::trunc);
			file << badDocument;
			CHECK(file.good());
		}

		UI::UiDocument parsed;
		std::string parseError;
		CHECK(UI::UiDocumentIO::Parse(badDocument, parsed, &parseError));
		std::vector<UI::UiValidationIssue> issues;
		CHECK(UI::ValidateUiDocument(parsed, &issues));

		std::string reloadError;
		CHECK(!host.Reload(&reloadError));
		CHECK_CONTAINS(reloadError, "NoSuchA");
		CHECK_CONTAINS(reloadError, "root.a");
		CHECK_CONTAINS(reloadError, "NoSuchB");
		CHECK_CONTAINS(reloadError, "root.b");
		CHECK_CONTAINS(reloadError, "NoSuchC");
		CHECK_CONTAINS(reloadError, "root.c");
		CHECK(reloadError.find("NoSuchD") == std::string::npos);
		CHECK_CONTAINS(host.LastReloadError(), "NoSuchA");

		CHECK(host.Enabled());
		Wui::WuiContext ctx;
		Wui::WuiInputState input;
		input.ViewportSize = glm::vec2 { 1280.0f, 720.0f };
		ctx.BeginFrame(input);
		host.DrawFrame(ctx, input);
		ctx.EndFrame();
		bool sawOldText = false;
		for (const Wui::WuiDrawCommand& command : ctx.Commands())
			if (command.Kind == Wui::WuiDrawKind::Text && command.Text == "still-here")
				sawOldText = true;
		CHECK(sawOldText);

		host.Shutdown();
		_putenv_s("WLD_UI_DOC", "");
		std::filesystem::remove(path);
	}
}

int main()
{
	try
	{
		World::Log::Init();

		TestEcsResolverReadsRealComponentFields();
		TestEcsResolverFailuresAreReadable();
		TestChangeDetectionUsesVersion();
		TestServiceResolverWithoutSessionIsReadable();
		TestServiceResolverReadsSession();
		TestOverrideTableSemantics();
		TestPainterPrefersOverrideValue();
		TestCommandRouterEmitsEvents();
		TestDeferredLevelBoundary();
		TestPrimaryLevelUiLifetime();
		TestSimulationCannotReadGameplay();
		TestHostNavigationBatch();
		TestCommandRouterNavigation();
		TestUiHostBindingPipeline();
		TestScriptResolver();
		TestCommandEventCarriesValue();
		TestUiHostRejectsUnknownNodeType();
		TestShowcaseDocumentAction();
	}
	catch (const std::exception& e)
	{
		std::fprintf(stderr, "World.UiBindingSources FAILED: %s\n", e.what());
		return 1;
	}
	std::printf("World.UiBindingSources OK\n");
	return 0;
}
