//
//

#include "World/Core/Core.h"
#include "World/Core/WorldContext.h"
#include "World/Core/KeyCodes.h"
#include "World/Gameplay/Framework/InputMap.h"
#include "World/Gameplay/Framework/InputSystem.h"
#include "World/Gameplay/Runtime/GameApp.h"
#include "World/Gameplay/Runtime/GameHost.h"
#include "World/Scene/Scene.h"
#include "World/UI/UiHost.h"
#include "World/UI/UiInputRouter.h"
#include "World/WUI/WuiContext.h"
#include "World/WUI/WuiInputCollector.h"
#include "World/WUI/WuiAccessibility.h"

#include <cstdio>
#include <filesystem>
#include <stdexcept>
#include <string>

#include <glm/glm.hpp>

namespace
{
	using namespace World;
	using namespace World::Gameplay;

	void Check(bool condition, const char* expression, int line)
	{
		if (!condition)
			throw std::runtime_error(std::string("line ") + std::to_string(line) + ": " + expression);
	}
#define CHECK(expression) Check(static_cast<bool>(expression), #expression, __LINE__)

	InputMap MakePointerProbeMap()
	{
		InputMap map;
		InputAction fire;
		fire.Name = "Fire";
		fire.Bindings = { { InputDevice::Mouse, 0 } };
		InputAction jump;
		jump.Name = "Jump";
		jump.Bindings = { { InputDevice::Key, 32 } };
		map.Actions() = { fire, jump };
		return map;
	}


	void TestHostPointerCapture()
	{
		WorldContext context;
		Ref<Scene> scene = CreateRef<Scene>(context);
		scene->EnsureDefaultFrameSystems();

		GameHost host;
		GameAppDesc desc;
		desc.ProjectId = "worldengine-test-ui-pointer-gate";
		desc.FixedStepHz = 60;
		host.Init(desc);
		host.SetScene(scene, /*startRuntime=*/true);
		CHECK(host.IsRuntimeStarted());

		InputService& input = GameApp::Get().Input();
		input.SetMap(MakePointerProbeMap());
		input.SetPlayerCount(1);

		const Timestep frame(1.0f / 60.0f);

		input.SetKeyState(0, InputDevice::Mouse, 0, true);
		host.Tick(frame, false);
		CHECK(InputSystem::IsDown(*scene, "Fire"));
		CHECK(InputSystem::WasPressed(*scene, "Fire"));

		host.SetPointerCaptured(true);
		host.Tick(frame, false);
		CHECK(!host.IsPointerCaptured());
		CHECK(!InputSystem::IsDown(*scene, "Fire"));
		CHECK(!InputSystem::WasPressed(*scene, "Fire"));
		CHECK(!InputSystem::IsDown(*scene, "Jump"));

		input.SetKeyState(0, InputDevice::Key, 32, true);
		host.SetPointerCaptured(true);
		host.Tick(frame, false);
		CHECK(InputSystem::IsDown(*scene, "Jump"));
		CHECK(!InputSystem::IsDown(*scene, "Fire"));

		input.SetKeyState(0, InputDevice::Mouse, 0, true);
		host.Tick(frame, false);
		CHECK(InputSystem::IsDown(*scene, "Fire"));

		host.StopRuntime();
		host.Shutdown();
		CHECK(!GameApp::Exists());
	}


	void TestRouteInputDisabled()
	{
		UiHost host;
		CHECK(!host.Enabled());
		CHECK(host.DocumentPath().empty());
		CHECK(host.Commands().Empty());

		Wui::WuiInputState click;
		click.MousePos = { 40.0f, 30.0f };
		click.MouseDown[0] = true;
		click.MouseClicked[0] = true;
		click.Wheel = -1.0f;
		click.ViewportSize = { 1280.0f, 720.0f };

		CHECK(!host.RouteInput(click));
		CHECK(host.Commands().Empty());
		CHECK(host.Commands().Size() == 0);

		host.ClearCommands();
		CHECK(host.Commands().Empty());
		CHECK(!host.RouteInput(click));
		CHECK(host.Commands().Empty());
	}


	void TestSamplerHeadlessFallback()
	{
		UiPlatformInputSampler sampler;
		const Wui::WuiInputState state = sampler.Sample(glm::vec2 { 1280.0f, 720.0f });
		CHECK(state.MousePos.x == 0.0f && state.MousePos.y == 0.0f);
		CHECK(!state.MouseDown[0] && !state.MouseDown[1] && !state.MouseDown[2]);
		CHECK(!state.MouseClicked[0] && !state.MouseClicked[1] && !state.MouseClicked[2]);
		CHECK(state.Wheel == 0.0f);
		CHECK(state.ViewportSize.x == 1280.0f && state.ViewportSize.y == 720.0f);
	}

	void Present(UiHost& host, Wui::WuiContext& context, const Wui::WuiInputState& input)
	{
		Wui::WuiAccessibility::Get().BeginFrame("main", input.ViewportSize);
		context.BeginFrame(input);
		host.DrawFrame(context, input);
		context.EndFrame();
	}

	glm::vec2 Center(const UI::UiScreen& screen, std::string_view alias)
	{
		const auto box = screen.Viewport().DesignRectToPhysical(screen.RectOf(alias));
		CHECK(box.W > 0 && box.H > 0);
		return { box.X + box.W * 0.5f, box.Y + box.H * 0.5f };
	}

	void TestVaultDisabledBinding()
	{
		UiHost host;
		host.Initialize(std::filesystem::absolute("templates/network/cpp/assets"));
		CHECK(host.OpenDocument("ui/Vault.wui"));
		Wui::WuiContext ctx;
		Wui::WuiInputState input;
		input.ViewportSize = host.Screen().Document().Design.Resolution;
		Present(host, ctx, input);
		input.MousePos = Center(host.Screen(), "ready");
		CHECK(!host.RouteInput(input));
		CHECK(host.InputRouter().LastFrame().HitId == "ready");
		input.MouseClicked[0] = input.MouseDown[0] = true;
		CHECK(host.RouteInput(input));
		CHECK(host.Commands().Empty() && host.InputRouter().PressedId() == "ready");
		input.MouseClicked[0] = input.MouseDown[0] = false;
		input.MouseReleased[0] = true;
		CHECK(host.RouteInput(input));
		CHECK(host.Commands().Size() == 1);
		CHECK(host.Commands().Commands().front().Command == "vault.ready");
		CHECK(host.InputRouter().FocusedId() == "ready");
		input.MouseReleased[0] = false;
		input.MouseClicked[0] = input.MouseDown[0] = true;
		CHECK(host.RouteInput(input) && host.Commands().Empty());
		host.SetProperty("ready", "disabled", "true");
		input.MouseClicked[0] = input.MouseDown[0] = false;
		input.MouseReleased[0] = true;
		host.RouteInput(input);
		CHECK(host.Commands().Empty() && host.InputRouter().FocusedId().empty());
		Present(host, ctx, input);
		const auto* disabled = Wui::WuiAccessibility::Get().FindByLabel("Ready");
		CHECK(disabled && !disabled->Interactive && !disabled->Enabled && !disabled->Focused);
		input.MouseReleased[0] = false;
		input.MouseClicked[0] = input.MouseDown[0] = true;
		host.RouteInput(input);
		CHECK(host.Commands().Empty() && host.InputRouter().LastFrame().HitId.empty());
		host.ClearScriptOverrides();
		Present(host, ctx, input);
		const auto* enabled = Wui::WuiAccessibility::Get().FindByLabel("Ready");
		CHECK(enabled && enabled->Interactive && enabled->Enabled);
		CHECK(host.RouteInput(input) && host.Commands().Empty());
		input.MouseClicked[0] = input.MouseDown[0] = false;
		input.MouseReleased[0] = true;
		CHECK(host.RouteInput(input) && host.Commands().Size() == 1);
		CHECK(host.Commands().Commands().front().Command == "vault.ready");
		host.Shutdown();
	}

	void TestDeferredPresentation()
	{
		UiHost host;
		const auto root = std::filesystem::absolute("templates/project-example/assets");
		host.InitializeForLevels(root);
		CHECK(host.OpenDocument("ui/showcase_actions.wui"));
		const auto& button = host.Screen().Document().Nodes.front();
		const auto instance = host.PageInstance(host.Screen());
		CHECK(host.SetPageProperty(instance, button.NodeKey, "label", "Ready for presentation"));
		Wui::WuiContext ctx;
		ctx.SetWindowKey("main");
		ctx.SetDeferredPresentation(true);
		Wui::WuiInputState input;
		input.ViewportSize = host.Screen().Document().Design.Resolution;
		Present(host, ctx, input);
		UI::UiPresentationSnapshot display;
		auto press = input, release = input;
		press.MousePos = release.MousePos = Center(host.Screen(), button.Id);
		press.MouseClicked[0] = press.MouseDown[0] = release.MouseReleased[0] = true;
		press.SourceMount = release.SourceMount = ctx.Mount();
		host.EndFrame(); // A host hook cannot substitute for the swapchain.
		CHECK(!host.CapturePresentation(instance, display));
		host.RouteInput(press);
		CHECK(!host.InputRouter().HasCapture() && host.Commands().Empty());
		ctx.PresentFrame(false);
		CHECK(!host.CapturePresentation(instance, display));
		Present(host, ctx, input);
		ctx.PresentFrame(true);
		CHECK(host.CapturePresentation(instance, display));
		CHECK(display.Fields.size() == 1 && display.Fields.front().Value == "Ready for presentation");
		CHECK(host.RouteInput(press) && host.InputRouter().HasCapture());
		Present(host, ctx, press);
		ctx.PresentFrame(false);
		CHECK(!host.InputRouter().HasCapture());
		Present(host, ctx, input);
		ctx.PresentFrame(true);
		host.RouteInput(release);
		CHECK(host.Commands().Empty());
		CHECK(host.RouteInput(press));
		Wui::WuiContext other;
		auto foreign = release;
		foreign.SourceMount = other.Mount();
		CHECK(host.RouteInput(foreign) && !host.InputRouter().HasCapture() && host.Commands().Empty());
		host.RouteInput(release);
		CHECK(host.Commands().Empty());
		CHECK(host.RouteInput(press) && host.RouteInput(release) && host.Commands().Size() == 1);

		// A late receipt must not publish a new page or a newer surface.
		Present(host, ctx, input);
		host.SetOrigin(press.MousePos);
		ctx.PresentFrame(true);
		CHECK(!host.CapturePresentation(instance, display));
		host.SetOrigin({});
		Present(host, ctx, input);
		CHECK(host.Navigator().PushModal(UI::MakeUiPage(host.Screen())));
		ctx.PresentFrame(true);
		CHECK(host.RouteInput(press) && host.Commands().Empty() && !host.InputRouter().HasCapture());
		CHECK(host.Navigator().PopModal());
		Present(host, ctx, input);
		ctx.PresentFrame(true);
		CHECK(host.RouteInput(press) && host.InputRouter().HasCapture());
		Present(host, ctx, press);
		host.CloseDocument();
		CHECK(host.OpenDocument("ui/showcase_actions.wui"));
		ctx.PresentFrame(true);
		host.RouteInput(press);
		CHECK(host.Commands().Empty() && !host.InputRouter().HasCapture());
		host.Shutdown();
		// A context can outlive the simulation panel that submitted a candidate.
		{
			UiHost temporary;
			temporary.InitializeSimulation(root);
			CHECK(temporary.OpenDocument("ui/showcase_actions.wui"));
			Present(temporary, ctx, input);
		}
		ctx.PresentFrame(true);
		CHECK(ctx.PresentedFrame() == ctx.Frame());
	}

	void TestSingleSampleTextOwnership()
	{
		const auto root = std::filesystem::absolute("templates/project-example/assets");
		UI::UiDocument source;
		CHECK(UI::UiDocumentIO::LoadFile(root / "ui/showcase_actions.wui", source));
		auto& field = source.Nodes.front();
		field.Type = "TextField";
		field.Props = { { "value", "" } };
		field.On.front().Event = "Commit";
		UiHost simulation;
		simulation.InitializeSimulation(root);
		CHECK(simulation.OpenDraft(source, "ui/showcase_actions.wui"));
		Wui::WuiContext ctx;
		Wui::WuiInputState input;
		input.ViewportSize = source.Design.Resolution;
		Present(simulation, ctx, input);
		const auto point = Center(simulation.Screen(), field.Id) * Wui::UiScale();
		Wui::WuiInputCollector collector;
		collector.SetMount(ctx.Mount());
		collector.OnMouseMove(point.x, point.y);
		collector.OnMouseButton(0, true);
		collector.OnMouseButton(0, false);
		collector.OnChar('a');
		collector.OnChar(0x95f8);
		collector.OnKey(World::Backspace, true, false);
		collector.OnKey(World::Backspace, false, false);
		collector.OnKey(World::W, true, false);
		collector.OnChar('w');
		collector.OnKey(World::KPEnter, true, false);
		collector.BeginFrame(input, source.Design.Resolution, 0);
		CHECK(simulation.RouteInput(input));
		CHECK(!simulation.InputRouter().IsEditing() && simulation.InputRouter().LastFrame().TextConsumed);
		CHECK(simulation.BlocksGameplayKey(World::W) && simulation.BlocksGameplayKey(World::KP1));
		CHECK(simulation.Commands().Size() == 1);
		const auto& commit = simulation.Commands().Commands().front();
		CHECK(commit.Event == "Commit" && commit.Value == "aw" && commit.NodeKey == field.NodeKey);
		simulation.FilterUnderlyingInput(input);
		CHECK(input.Events.empty() && input.KeyPressed.empty() && input.KeyDown.empty() && input.TextInput.empty());
		collector.EndFrame();
		collector.OnKey(World::W, false, false);
		collector.OnKey(World::KPEnter, false, false);
		collector.BeginFrame(input, source.Design.Resolution, 0);
		simulation.RouteInput(input);
		CHECK(!simulation.BlocksGameplayKey(World::W) && simulation.Commands().Empty());
	}

	void TestShowcasePointerOwnership()
	{
		UiHost host;
		host.Initialize(std::filesystem::absolute("templates/project-example/assets"));
		CHECK(host.OpenDocument("ui/showcase_actions.wui"));
		Wui::WuiContext ctx;
		Wui::WuiInputState idle;
		idle.ViewportSize = host.Screen().Document().Design.Resolution;
		Present(host, ctx, idle);
		const auto& screen = host.Screen();
		const auto* button = screen.Document().FindNode("showcase_activate");
		CHECK(button && !button->NodeKey.empty());
		const auto instance = host.PageInstance(screen);
		CHECK(instance != 0 && host.FindPage(instance) == &screen);
		idle.MousePos = Center(screen, button->Id);
		CHECK(!host.RouteInput(idle));
		CHECK(host.InputRouter().LastFrame().HitId == button->Id);
		CHECK(host.Commands().Empty() && host.InputRouter().FocusedId().empty());

		auto press = idle;
		press.MouseClicked[0] = press.MouseDown[0] = true;
		auto release = idle;
		release.MouseReleased[0] = true;
		CHECK(host.RouteInput(press) && host.Commands().Empty());
		CHECK(host.InputRouter().PressedId() == button->Id);
		auto lower = press;
		host.FilterUnderlyingInput(lower);
		CHECK(!lower.MouseClicked[0] && !lower.MouseDown[0] && lower.MousePos != press.MousePos);
		auto outside = idle;
		outside.MousePos = screen.Viewport().PhysicalOrigin;
		outside.MouseDown[0] = true;
		CHECK(host.RouteInput(outside));
		CHECK(host.InputRouter().LastFrame().HitId.empty());
		CHECK(host.InputRouter().PressCancelled());
		CHECK(host.RouteInput(release) && host.Commands().Empty());

		CHECK(host.RouteInput(press));
		CHECK(host.RouteInput(release));
		CHECK(host.Commands().Size() == 1);
		const auto click = host.Commands().Commands().front();
		CHECK(click.Command == "ShowcaseActivateSwitch" && click.NodeKey == button->NodeKey);
		CHECK(click.DocumentKey == screen.Document().DocumentKey && click.PageInstance == instance);
		host.RouteInput(release);
		CHECK(host.Commands().Empty());
		auto activate = idle;
		activate.KeyPressed.push_back(World::Enter);
		host.RouteInput(activate);
		CHECK(host.Commands().Size() == 1 && host.Commands().Commands().front().Command == click.Command);
		CHECK(host.BlocksGameplayKey(World::Enter) && !host.BlocksGameplayKey(World::W));
		host.FilterUnderlyingInput(activate);
		CHECK(activate.KeyPressed.empty());

		host.RouteInput(press);
		CHECK(host.SetPageProperty(instance, button->NodeKey, "disabled", "true"));
		host.RouteInput(release);
		CHECK(host.Commands().Empty() && host.InputRouter().FocusedId().empty());
		host.ClearScriptOverrides();
		host.RouteInput(press);
		host.CancelInput();
		host.RouteInput(release);
		CHECK(host.Commands().Empty() && !host.InputRouter().HasCapture());
		host.RouteInput(press);
		host.SetSurface({ idle.ViewportSize * 0.75f, 1.0f });
		host.RouteInput(release);
		CHECK(host.Commands().Empty() && !host.InputRouter().HasCapture());
		host.ClearSurface();
		Present(host, ctx, idle);

		host.RouteInput(press);
		CHECK(host.Navigator().PushModal(UI::MakeUiPage(screen)));
		const auto modal = host.Navigator().TopModal()->Instance;
		CHECK(modal != instance);
		Present(host, ctx, idle);
		host.RouteInput(release);
		CHECK(host.Commands().Empty());
		CHECK(host.SetPageProperty(modal, button->NodeKey, "disabled", "true"));
		Present(host, ctx, idle);
		std::string value;
		CHECK(host.GetPageProperty(instance, button->NodeKey, "disabled", value) && value == "false");
		CHECK(host.GetPageProperty(modal, button->NodeKey, "disabled", value) && value == "true");
		CHECK(host.RouteInput(press) && host.Commands().Empty());
		CHECK(host.BlocksGameplayKey(World::W));
		CHECK(host.Navigator().PopModal() && !host.FindPage(modal));
		CHECK(!host.SetPageProperty(modal, button->NodeKey, "disabled", "false"));
		Present(host, ctx, idle);
		host.RouteInput(release);
		CHECK(host.Commands().Empty());
		host.CloseDocument();
		CHECK(!host.FindPage(instance) && !host.BlocksGameplayKey(World::W));
		host.Shutdown();
	}
}

int main()
{
	try
	{
		TestHostPointerCapture();
		TestRouteInputDisabled();
		TestSamplerHeadlessFallback();
		TestVaultDisabledBinding();
		TestDeferredPresentation();
		TestSingleSampleTextOwnership();
		TestShowcasePointerOwnership();
	}
	catch (const std::exception& error)
	{
		std::fprintf(stderr, "World.UiPointerGate FAILED: %s\n", error.what());
		return 1;
	}
	std::printf("World.UiPointerGate OK\n");
	return 0;
}
