//
//

#include "World/Core/Core.h"
#include "World/Core/WorldContext.h"
#include "World/Gameplay/Framework/InputMap.h"
#include "World/Gameplay/Framework/InputSystem.h"
#include "World/Gameplay/Runtime/GameApp.h"
#include "World/Gameplay/Runtime/GameHost.h"
#include "World/Scene/Scene.h"
#include "World/UI/UiHost.h"
#include "World/UI/UiInputRouter.h"
#include "World/WUI/WuiContext.h"

#include <cstdio>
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
}

int main()
{
	try
	{
		TestHostPointerCapture();
		TestRouteInputDisabled();
		TestSamplerHeadlessFallback();
	}
	catch (const std::exception& error)
	{
		std::fprintf(stderr, "World.UiPointerGate FAILED: %s\n", error.what());
		return 1;
	}
	std::printf("World.UiPointerGate OK\n");
	return 0;
}
