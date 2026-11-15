//
//

#include "World/Core/Log.h"
#include "World/Core/WorldContext.h"
#include "World/Gameplay/Framework/EventBus.h"
#include "World/Gameplay/Runtime/GameApp.h"
#include "World/Scene/Components.h"
#include "World/Scene/Entity.h"
#include "World/Scene/Scene.h"
#include "World/Script/Runtime/ScriptEngine.h"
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
		CHECK(UiCommandRouter::Dispatch(truncating, events).Dispatched == 1);
		CHECK(events.GetPendingCount() == 1);
		CHECK(events.DispatchPending() == 1);
		CHECK(received.size() == 3);
		CHECK(received[2].NodeId[kUiCommandEventNodeIdCapacity - 1] == '\0');
		CHECK_STR(std::string(received[2].NodeId), std::string(kUiCommandEventNodeIdCapacity - 1, 'n'));
		CHECK(received[2].Command[kUiCommandEventCommandCapacity - 1] == '\0');
		CHECK_STR(std::string(received[2].Command), std::string(kUiCommandEventCommandCapacity - 1, 'n'));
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

		CHECK(events.GetPendingCount() == 2);
		CHECK(events.DispatchPending() == 2);
		CHECK(received == 2);

		CHECK(navigator.Push(MakeUiPage(pageA)));
		UiCommandQueue noNavigator;
		noNavigator.Push(UiInputCommand { "hud.close", "Click", "ui.close", std::string() });
		const UiCommandDispatchResult passive = UiCommandRouter::Dispatch(noNavigator, events, nullptr);
		CHECK(passive.Dispatched == 1);
		CHECK(passive.Navigations == 0);
		CHECK(navigator.Count() == 1);
		CHECK(events.DispatchPending() == 1);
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
		clickOnly.Push(UiInputCommand { "btn", "Click", "ui.close", std::string() });
		CHECK(UiCommandRouter::Dispatch(clickOnly, events).Dispatched == 1);
		CHECK(events.DispatchPending() == 1);
		CHECK(received.size() == 3);
		CHECK_STR(std::string(received[2].Value), "");

		const std::string longValue(200, 'v');
		UiCommandQueue truncating;
		truncating.Push(UiInputCommand { "n", "Click", "c", longValue });
		CHECK(UiCommandRouter::Dispatch(truncating, events).Dispatched == 1);
		CHECK(events.DispatchPending() == 1);
		CHECK(received.size() == 4);
		CHECK(received[3].Value[kUiCommandEventValueCapacity - 1] == '\0');
		CHECK_STR(std::string(received[3].Value), std::string(kUiCommandEventValueCapacity - 1, 'v'));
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
		TestCommandRouterNavigation();
		TestUiHostBindingPipeline();
		TestScriptResolver();
		TestCommandEventCarriesValue();
		TestUiHostRejectsUnknownNodeType();
	}
	catch (const std::exception& e)
	{
		std::fprintf(stderr, "World.UiBindingSources FAILED: %s\n", e.what());
		return 1;
	}
	std::printf("World.UiBindingSources OK\n");
	return 0;
}
