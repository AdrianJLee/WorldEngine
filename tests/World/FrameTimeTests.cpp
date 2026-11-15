//
#include "wldpch.h"
#include "World/Core/Core.h"
#include "World/Core/WorldContext.h"
#include "World/Gameplay/Framework/InputMap.h"
#include "World/Gameplay/Framework/InputSystem.h"
#include "World/Gameplay/Framework/TimerSystem.h"
#include "World/Gameplay/Runtime/GameHost.h"
#include "World/Gameplay/Runtime/GameApp.h"
#include "World/Scene/Scene.h"
#include "World/Script/Runtime/ScriptEngine.h"
#include "World/Script/Vm/LuauVm.h"
#include "World/Script/Vm/ScriptValue.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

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

	constexpr float kFixedStep = 1.0f / 60.0f;

	uint32_t Bits(float value)
	{
		uint32_t bits = 0;
		std::memcpy(&bits, &value, sizeof(bits));
		return bits;
	}

	std::string SnapshotDigest(const Scene::InputSnapshot& snapshot)
	{
		std::vector<std::pair<std::string, bool>> buttons(snapshot.Buttons.begin(), snapshot.Buttons.end());
		std::sort(buttons.begin(), buttons.end(),
			[](const auto& left, const auto& right) { return left.first < right.first; });
		std::vector<std::pair<std::string, float>> axes(snapshot.Axes.begin(), snapshot.Axes.end());
		std::sort(axes.begin(), axes.end(),
			[](const auto& left, const auto& right) { return left.first < right.first; });

		std::string digest = "buttons:";
		for (const auto& entry : buttons)
			digest += entry.first + (entry.second ? "=1;" : "=0;");
		digest += "|axes:";
		for (const auto& entry : axes)
			digest += entry.first + "=" + std::to_string(Bits(entry.second)) + ";";
		digest += "|mouse:" + std::to_string(Bits(snapshot.MousePosition.x)) + "," +
			std::to_string(Bits(snapshot.MousePosition.y));
		digest += "|mdelta:" + std::to_string(Bits(snapshot.MouseDelta.x)) + "," +
			std::to_string(Bits(snapshot.MouseDelta.y));
		digest += "|scroll:" + std::to_string(Bits(snapshot.ScrollDelta));
		digest += "|frame:" + std::to_string(snapshot.SampledFrame);
		digest += "|valid:" + std::to_string(snapshot.Valid ? 1 : 0);
		return digest;
	}

	InputMap MakeProbeMap()
	{
		InputMap map;
		InputAction jump; jump.Name = "Jump"; jump.Bindings = { { InputDevice::Key, 32 } };
		InputAction right; right.Name = "MoveRight"; right.Bindings = { { InputDevice::Key, 68 } };
		InputAction left; left.Name = "MoveLeft"; left.Bindings = { { InputDevice::Key, 65 } };
		map.Actions() = { jump, right, left };
		InputAxis move; move.Name = "Move"; move.PositiveAction = "MoveRight"; move.NegativeAction = "MoveLeft";
		map.Axes() = { move };
		return map;
	}

	void RunLua(const char* source, const char* chunk)
	{
		std::string error;
		if (!ScriptEngine::GetState().RunString(source, chunk, &error))
			throw std::runtime_error(std::string(chunk) + " failed: " + error);
	}

	double NumberGlobal(const char* name)
	{
		double number = 0.0;
		if (!ScriptEngine::GetState().GetGlobal(name).AsNumber(&number))
			throw std::runtime_error(std::string("global ") + name + " is not a number");
		return number;
	}

	bool BoolGlobal(const char* name)
	{
		bool value = false;
		if (!ScriptEngine::GetState().GetGlobal(name).AsBool(&value))
			throw std::runtime_error(std::string("global ") + name + " is not a boolean");
		return value;
	}
}

int main()
{
	try
	{
		WorldContext context;

		// =====================================================================
		// =====================================================================
		{
			Scene scene(context);
			scene.EnsureDefaultFrameSystems();

			InputService input;
			input.SetMap(MakeProbeMap());
			input.SetPlayerCount(1);
			input.SetKeyState(0, InputDevice::Key, 32, true);   // Jump
			input.SetKeyState(0, InputDevice::Key, 68, true);   // MoveRight
			input.BuildSnapshot(0);
			InputSystem::Sample(scene, input, glm::vec2(10.0f, 20.0f), glm::vec2(0.0f, 3.5f));
			CHECK(InputSystem::GetSampleCount(scene) == 1);
			CHECK(scene.GetInputSnapshot().ScrollDelta == 3.5f);

			std::vector<std::string> digests;
			std::vector<bool> pressedPerStep;
			std::vector<uint64_t> stepCounts;
			scene.RegisterFrameSystem({
				"wp5-prefixed-probe", false,
				[&](Timestep) {
					digests.push_back(SnapshotDigest(scene.GetInputSnapshot()));
					pressedPerStep.push_back(InputSystem::WasPressed(scene, "Jump"));
					stepCounts.push_back(scene.GetTime().FixedStepCount);
				},
				SystemPhase::PreFixed, {} });

			constexpr int kSteps = 3;
			for (int step = 0; step < kSteps; ++step)
				scene.OnFixedUpdate(Timestep(kFixedStep));

			CHECK(digests.size() == static_cast<std::size_t>(kSteps));
			for (int step = 1; step < kSteps; ++step)
				CHECK(digests[step] == digests[0]);
			CHECK(InputSystem::GetSampleCount(scene) == 1);
			CHECK(digests[0] == SnapshotDigest(scene.GetInputSnapshot()));
			CHECK(InputSystem::IsDown(scene, "Jump"));
			CHECK(InputSystem::IsDown(scene, "MoveRight"));
			CHECK(!InputSystem::IsDown(scene, "Ghost"));
			CHECK(InputSystem::WasPressed(scene, "Jump"));
			CHECK(!InputSystem::WasReleased(scene, "Jump"));
			CHECK(pressedPerStep.size() == static_cast<std::size_t>(kSteps));
			for (bool pressed : pressedPerStep)
				CHECK(pressed);
			CHECK(std::fabs(InputSystem::GetAxis(scene, "Move") - 1.0f) < 1e-6f);
			CHECK(InputSystem::GetAxis(scene, "Ghost") == 0.0f);
			CHECK((stepCounts == std::vector<uint64_t>{ 1, 2, 3 }));

			InputSystem::Forget(scene);
			CHECK(InputSystem::GetSampleCount(scene) == 0);
			CHECK(!InputSystem::WasPressed(scene, "Jump"));
			CHECK(!InputSystem::IsDown(scene, "Jump"));
			CHECK(!scene.GetInputSnapshot().Valid);
		}

		// =====================================================================
		// =====================================================================
		{
			WorldContext hostContext;
			Ref<Scene> scene = CreateRef<Scene>(hostContext);
			scene->EnsureDefaultFrameSystems();
			std::vector<std::string> digests;
			scene->RegisterFrameSystem({
				"wp5-host-probe", false,
				[&](Timestep) { digests.push_back(SnapshotDigest(scene->GetInputSnapshot())); },
				SystemPhase::PreFixed, {} });

			GameHost host;
			GameAppDesc hostDesc;
			hostDesc.FixedStepHz = 60;
			hostDesc.MaxFixedStepsPerFrame = 8;
			host.Init(hostDesc);
			host.SetScene(scene, true);
			CHECK(host.IsRuntimeStarted());
			CHECK(std::fabs(scene->GetTime().FixedDeltaSeconds - kFixedStep) < 1e-9f);

			InputService& injected = GameApp::Get().Input();
			injected.SetMap(MakeProbeMap());
			injected.SetPlayerCount(1);
			injected.SetKeyState(0, InputDevice::Key, 32, true);   // Jump
			injected.BuildSnapshot(0);

			host.Tick(Timestep(0.05f), false);
			CHECK(digests.size() == 3);
			CHECK(digests[1] == digests[0] && digests[2] == digests[0]);
			CHECK(InputSystem::GetSampleCount(*scene) == 1);
			CHECK(InputSystem::IsDown(*scene, "Jump"));
			CHECK(scene->GetTime().FixedStepCount == 3);

			host.StopRuntime();
			CHECK(InputSystem::GetSampleCount(*scene) == 0);
			CHECK(!scene->GetInputSnapshot().Valid);
			host.Shutdown();
			CHECK(!GameApp::Exists());
		}

		// =====================================================================
		// =====================================================================
		{
			Scene scene(context);
			scene.EnsureDefaultFrameSystems();

			InputService input;
			input.SetMap(MakeProbeMap());
			input.SetPlayerCount(1);
			input.SetKeyState(0, InputDevice::Key, 32, true);
			input.BuildSnapshot(0);
			InputSystem::Sample(scene, input, glm::vec2(1.0f, 1.0f));
			CHECK(InputSystem::GetSampleCount(scene) == 1);
			CHECK(InputSystem::WasPressed(scene, "Jump"));
			CHECK(scene.GetInputSnapshot().MouseDelta == glm::vec2(0.0f));

			scene.OnFixedUpdate(Timestep(kFixedStep));
			CHECK(InputSystem::WasPressed(scene, "Jump"));
			CHECK(InputSystem::GetSampleCount(scene) == 1);
			scene.OnUpdateRuntime(Timestep(kFixedStep));
			CHECK(InputSystem::GetLastSampledFrame(scene) == scene.GetTime().FrameCount - 1);

			input.EndFrame();
			input.BuildSnapshot(0);
			InputSystem::Sample(scene, input, glm::vec2(2.0f, 2.0f));
			CHECK(InputSystem::GetSampleCount(scene) == 2);
			CHECK(InputSystem::IsDown(scene, "Jump"));
			CHECK(!InputSystem::WasPressed(scene, "Jump"));
			CHECK(scene.GetInputSnapshot().MouseDelta == glm::vec2(1.0f, 1.0f));
			scene.OnUpdateRuntime(Timestep(kFixedStep));

			input.EndFrame();
			input.SetKeyState(0, InputDevice::Key, 32, false);
			input.BuildSnapshot(0);
			InputSystem::Sample(scene, input, glm::vec2(2.0f, 2.0f));
			CHECK(!InputSystem::IsDown(scene, "Jump"));
			CHECK(InputSystem::WasReleased(scene, "Jump"));
			CHECK(!InputSystem::WasPressed(scene, "Jump"));
			CHECK(scene.GetInputSnapshot().MouseDelta == glm::vec2(0.0f));
			CHECK(InputSystem::GetSampleCount(scene) == 3);
		}

		// =====================================================================
		// =====================================================================
		{
			Scene scene(context);
			scene.EnsureDefaultFrameSystems();
			CHECK(scene.GetTime().FixedStepCount == 0);
			for (uint64_t step = 1; step <= 5; ++step)
			{
				scene.OnFixedUpdate(Timestep(kFixedStep));
				CHECK(scene.GetTime().FixedStepCount == step);
				CHECK(scene.GetTime().FixedDeltaSeconds == kFixedStep);
			}

			scene.MutableTime().TimeScale = 0.5f;
			const float fixedBefore = scene.GetTime().FixedDeltaSeconds;
			scene.OnUpdateRuntime(Timestep(0.02f));
			CHECK(scene.GetTime().UnscaledDeltaSeconds == 0.02f);
			CHECK(std::fabs(scene.GetTime().DeltaSeconds - 0.01f) < 1e-7f);
			CHECK(scene.GetTime().FixedDeltaSeconds == fixedBefore);
			CHECK(scene.GetTime().FrameCount == 1);

			const double elapsed = scene.GetTime().ElapsedSeconds;
			scene.OnUpdateRuntime(Timestep(0.02f));
			CHECK(scene.GetTime().ElapsedSeconds > elapsed);
			CHECK(scene.GetTime().FrameCount == 2);
			CHECK(std::fabs(scene.GetTime().ElapsedSeconds - 0.02) < 1e-6);
			CHECK(scene.GetTime().FixedStepCount == 5);
		}

		// =====================================================================
		// =====================================================================
		{
			Scene scene(context);
			GameAppDesc desc;
			desc.FixedStepHz = 60;
			desc.MaxFixedStepsPerFrame = 8;
			desc.RunFixedWhenPaused = false;
			GameApp::Create(desc);
			GameApp& app = GameApp::Get();
			app.SetPhaseCallbacks(
				[&scene](Timestep ts) { scene.OnFixedUpdate(ts); },
				[&scene](Timestep ts) { scene.OnUpdateRuntime(ts); },
				GameApp::PhaseCallback());

			app.Tick(Timestep(0.05f));
			const double elapsedRunning = scene.GetTime().ElapsedSeconds;
			const uint64_t stepsRunning = scene.GetTime().FixedStepCount;
			CHECK(elapsedRunning > 0.0);
			CHECK(stepsRunning == 3);

			app.SetPaused(true);
			app.Tick(Timestep(0.05f));
			CHECK(scene.GetTime().ElapsedSeconds == elapsedRunning);
			CHECK(scene.GetTime().FixedStepCount == stepsRunning);

			app.SetPaused(false);
			app.Tick(Timestep(0.05f));
			CHECK(scene.GetTime().ElapsedSeconds > elapsedRunning);
			CHECK(scene.GetTime().FixedStepCount > stepsRunning);
			GameApp::Shutdown();
		}

		// =====================================================================
		// =====================================================================
		{
			ScriptEngine::Init();
			Scene scene(context);
			ScriptEngine::SetActiveScene(&scene);
			Scene::FrameTimeService& time = scene.MutableTime();
			time.ElapsedSeconds = 12.5;
			time.DeltaSeconds = 0.0166666675f;   // 1/60f
			time.FixedDeltaSeconds = kFixedStep;
			time.FrameCount = 42;
			time.FixedStepCount = 7;
			time.TimeScale = 0.75f;

			RunLua(R"(
				PROBE_ELAPSED = Time.Elapsed()
				PROBE_DELTA = Time.Delta()
				PROBE_FIXED = Time.FixedDelta()
				PROBE_FRAMES = Time.FrameCount()
				PROBE_STEPS = Time.FixedStepCount()
				PROBE_SCALE = Time.TimeScale()
				PROBE_SHAPE = type(Time.Elapsed) == "function" and type(Time.Delta) == "function"
					and type(Time.FixedDelta) == "function" and type(Time.FrameCount) == "function"
					and type(Time.FixedStepCount) == "function" and type(Time.TimeScale) == "function"
				-- 服务表用 __newindex 锁住"新键"(与既有 Input/Level/Save 同一口径)。
				PROBE_WRITE = pcall(function() Time.GhostField = 1 end)
			)", "TimeServiceProbe");

			CHECK(NumberGlobal("PROBE_ELAPSED") == time.ElapsedSeconds);
			CHECK(NumberGlobal("PROBE_DELTA") == static_cast<double>(time.DeltaSeconds));
			CHECK(NumberGlobal("PROBE_FIXED") == static_cast<double>(time.FixedDeltaSeconds));
			CHECK(NumberGlobal("PROBE_FRAMES") == static_cast<double>(time.FrameCount));
			CHECK(NumberGlobal("PROBE_STEPS") == static_cast<double>(time.FixedStepCount));
			CHECK(NumberGlobal("PROBE_SCALE") == static_cast<double>(time.TimeScale));
			CHECK(!BoolGlobal("PROBE_WRITE"));
			CHECK(BoolGlobal("PROBE_SHAPE"));

			ScriptEngine::SetActiveScene(nullptr);
			ScriptEngine::Shutdown();
		}

		std::printf("[World.FrameTime] WP5 input sampling + frame time service checks passed\n");
		return 0;
	}
	catch (const std::exception& error)
	{
		std::fprintf(stderr, "[World.FrameTime] failed: %s\n", error.what());
		if (ScriptEngine::IsInitialized())
			ScriptEngine::Shutdown();
		return 1;
	}
}
