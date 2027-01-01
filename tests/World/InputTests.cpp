#include "World/Gameplay/Framework/InputFrame.h"
#include "World/Gameplay/Framework/InputSource.h"
#include "World/Gameplay/Framework/InputReplay.h"
#include "World/Gameplay/Framework/InputRemap.h"
#include "World/Gameplay/Framework/InputGlyphs.h"
#include "World/Gameplay/Framework/InputTouch.h"
#include "World/Platform/Windows/WindowsIme.h"
#include "World/Platform/Windows/WindowsRawInput.h"
#include "World/Gameplay/Framework/InputModifier.h"
#include "World/Gameplay/Framework/InputTrigger.h"
#include "World/Gameplay/Framework/InputContext.h"
#include "World/Gameplay/Framework/InputMap.h"
#include "../../Editor/src/WUI/Common/GameplayDraft.h"
#include "World/Core/Input.h"
#include "World/Core/KeyCodes.h"
#include "World/Core/StringPool.h"
#include "World/Gameplay/Framework/GamepadBackend.h"
#include "World/Events/DeviceEvent.h"


#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <string>

namespace
{
	void Check(bool condition, const char* expression, int line)
	{
		if (!condition)
			throw std::runtime_error(std::string("line ") + std::to_string(line) + ": " + expression);
	}
#define CHECK(expression) Check(static_cast<bool>(expression), #expression, __LINE__)

	void CheckWindowInputTransfer(const World::Gameplay::InputMap& project)
	{
		using namespace World::Gameplay;
		InputService service;
		service.SetMap(project);
		const auto& map = service.GetMap();
		const auto binding = [&](const char* name, InputDevice device)
		{
			const auto* action = map.FindAction(name);
			CHECK(action);
			for (const auto& item : action->Bindings)
				if (item.Device == device) return item.Code;
			throw std::runtime_error(std::string("missing project binding: ") + name);
		};
		const int right = binding("MoveRight", InputDevice::Key);
		const int tap = binding("Interact", InputDevice::Key);
		const int fire = binding("Fire", InputDevice::Mouse);
		const int jump = binding("Jump", InputDevice::Gamepad);
		CHECK(map.FindAction("Sprint"));
		const auto sprint = map.FindAction("Sprint")->Id;
		service.SetKeyState(0, InputDevice::Key, right, true);
		service.SetKeyState(0, InputDevice::Key, tap, true);
		service.SetKeyState(0, InputDevice::Mouse, fire, true);
		service.SetKeyState(0, InputDevice::Gamepad, jump, true);
		service.SetKeyState(1, InputDevice::Key, right, true);
		service.InjectAction(0, sprint, 1.0f, 2);
		service.BuildSnapshot();
		const auto& input = service.GetSnapshot();
		CHECK(input.GetAxis("Move") == 1.0f && input.IsDown("Fire"));
		CHECK(input.IsDown("Interact") && !input.WasPressed("Interact"));
		CHECK(input.WasPressed("Jump") && input.WasPressed(sprint));
		CHECK(service.ActionPressed("MoveRight", 1));
		const auto recorded = service.CaptureFrame(0, 0);
		service.EndFrame();

		// Moving a held gesture to another HWND is neither a release nor
		// completion of the project's Walking/Interact tap trigger.
		service.CancelWindowInput();
		CHECK(service.GetEndFrameCount() == 1 && service.GetPlayerCount() == 2);
		CHECK(service.HasContext(map.Contexts().front().GetId()));
		service.BuildSnapshot();
		CHECK(input.GetAxis("Move") == 0.0f);
		for (const char* name : { "MoveRight", "Fire", "Interact" })
			CHECK(!input.IsDown(name) && !input.WasReleased(name) && !input.WasPressed(name));
		CHECK(input.IsDown("Jump") && !input.WasPressed("Jump"));
		CHECK(input.IsDown(sprint) && !input.WasPressed(sprint));
		CHECK(service.ActionDown("MoveRight", 1) && !service.ActionPressed("MoveRight", 1));
		service.EndFrame();

		// Normal input in the new window still has both edges. The
		// two-frame injection expires exactly once on the third frame.
		service.SetKeyState(0, InputDevice::Key, right, true);
		service.SetKeyState(0, InputDevice::Key, tap, true);
		service.SetKeyState(0, InputDevice::Mouse, fire, true);
		service.BuildSnapshot();
		CHECK(input.WasPressed("MoveRight") && input.WasPressed("Fire") && input.WasReleased(sprint));
		service.EndFrame();
		service.SetKeyState(0, InputDevice::Key, right, false);
		service.SetKeyState(0, InputDevice::Key, tap, false);
		service.SetKeyState(0, InputDevice::Mouse, fire, false);
		service.BuildSnapshot();
		CHECK(input.WasReleased("MoveRight") && input.WasReleased("Fire"));
		CHECK(input.WasPressed("Interact") && !input.WasReleased(sprint));

		auto replay = std::make_shared<ReplayInputSource>(std::vector<InputFrame>{ recorded });
		service.SetInputSource(replay);
		service.SetKeyState(0, InputDevice::Key, right, true);
		service.CancelWindowInput();
		CHECK(replay->GetCurrentFrame() == 0 && service.GetRawState()->IsKey(right));
	}

	class OneShotMouseDeltaSource final : public World::Gameplay::IInputSource
	{
	public:
		void Poll(uint32_t player, World::Gameplay::RawInputState& outState, float dt) override
		{
			(void)player;
			(void)dt;
			++Polls;
			if (Polls == 1)
			{
				outState.MouseDelta = glm::vec2(17.0f, -9.0f);
				outState.ScrollDelta = glm::vec2(0.0f, 3.0f);
			}
		}

		int Polls = 0;
	};
}

int main()
{
	try
	{
		using namespace World::Gameplay;

		const std::filesystem::path path =
			std::filesystem::temp_directory_path() / "worldengine-input-test.weinput";

		{
			InputMap project, reopened;
			std::string error, encoded;
			CHECK(InputMap::Load("templates/project-example/assets/input.weinput", &project, &error));
			CHECK(!project.Contexts().empty() && project.Contexts().front().IsAutoPush());
			CheckWindowInputTransfer(project);
			const auto mappings = project.Contexts().front().GetMappings().size();
			CHECK(project.FindAction("Jump") != nullptr);
			for (auto& action : project.Actions())
				if (action.Name == "Jump") action.Bindings.push_back({ InputDevice::Key, 74 });
			InputAction direction;
			direction.Name = "Direction";
			direction.ValueType = InputActionValueType::Axis2D;
			project.Actions().push_back(direction);
			CHECK(InputMap::Save(path, project, &error));
			CHECK(InputMap::Load(path, &reopened, &error));
			CHECK(reopened.FindAction("Direction")->ValueType == InputActionValueType::Axis2D);
			CHECK(reopened.FindAction("Jump")->Bindings.back().Code == 74);
			CHECK(reopened.Contexts().front().IsAutoPush() && reopened.Contexts().front().GetMappings().size() == mappings);
			CHECK(InputMap::Encode(reopened, encoded, &error));

			// Emulate an outside save in the staging window without scheduler timing.
			World::GameplayDraft::Baseline opened, disk;
			CHECK(opened.Capture(path) && opened.Exists && opened.Bytes == encoded);
			const auto originalTime = std::filesystem::last_write_time(path);
			auto external = opened.Bytes;
			const auto key = external.find("code: 74");
			CHECK(key != std::string::npos);
			external.replace(key, 8, "code: 75");
			const auto unchanged = [&](std::string& reason) { return opened.Matches(path, reason); };
			CHECK(unchanged(error));
			CHECK(!InputMap::SaveChecked(path, project, [&](std::string& reason) {
				std::ofstream stream(path, std::ios::binary | std::ios::trunc);
				stream.write(external.data(), static_cast<std::streamsize>(external.size()));
				stream.close();
				CHECK(stream.good());
				std::filesystem::last_write_time(path, originalTime);
				return unchanged(reason);
			}, &error));
			CHECK(!error.empty() && disk.Capture(path) && disk.Bytes == external);
			CHECK(project.FindAction("Jump")->Bindings.back().Code == 74);
			CHECK(InputMap::Load(path, &reopened, &error) && reopened.FindAction("Jump")->Bindings.back().Code == 75);
			CHECK(opened.Capture(path) && InputMap::SaveChecked(path, project, unchanged, &error));
			CHECK(disk.Capture(path) && disk.Bytes == encoded);

			const auto type = encoded.find("axis2d");
			CHECK(type != std::string::npos);
			encoded.replace(type, 6, "2");
			CHECK(InputMap::Decode(encoded, &reopened, &error));
			CHECK(reopened.FindAction("Direction")->ValueType == InputActionValueType::Axis2D);
			encoded.replace(type, 1, "42");
			CHECK(!InputMap::Decode(encoded, &reopened, &error));
			CHECK(reopened.FindAction("Direction")->ValueType == InputActionValueType::Axis2D);
		}

		{
			InputMap map;
			InputAction jump;
			jump.Name = "Jump";
			jump.Bindings = { { InputDevice::Key, 32 }, { InputDevice::Gamepad, 0 } };
			InputAction right;
			right.Name = "MoveRight";
			right.Bindings = { { InputDevice::Key, 68 } };
			InputAction left;
			left.Name = "MoveLeft";
			left.Bindings = { { InputDevice::Key, 65 } };
			map.Actions() = { jump, right, left };
			InputAxis move;
			move.Name = "Move";
			move.PositiveAction = "MoveRight";
			move.NegativeAction = "MoveLeft";
			move.GamepadAxis = "LX";
			map.Axes() = { move };

			std::string error;
			CHECK(InputMap::Save(path, map, &error));
			CHECK(error.empty());

			InputMap loaded;
			CHECK(InputMap::Load(path, &loaded, &error));
			CHECK(loaded.Actions().size() == 3);
			CHECK(loaded.Axes().size() == 1);
			const InputAction* loadedJump = loaded.FindAction("Jump");
			CHECK(loadedJump != nullptr && loadedJump->Bindings.size() == 2);
			CHECK(loadedJump->Bindings[1].Device == InputDevice::Gamepad);
			const InputAxis* loadedMove = loaded.FindAxis("Move");
			CHECK(loadedMove != nullptr && loadedMove->PositiveAction == "MoveRight");
			CHECK(loadedMove->GamepadAxis == "LX");
			CHECK(loaded.FindAction("Missing") == nullptr);

			World::NameId jumpId = World::StringPool::Get().InternName("Jump");
			World::NameId moveId = World::StringPool::Get().InternName("Move");
			CHECK(loadedJump->Id == jumpId);
			CHECK(loadedMove->Id == moveId);
			CHECK(loaded.FindAction(jumpId) == loadedJump);
			CHECK(loaded.FindAxis(moveId) == loadedMove);

			{
				InputMap contextual;
				InputMappingContext walking("Walking", 0, false);
				ActionBindingConfig holdCfg;
				holdCfg.ActionName = "Sprint";
				holdCfg.Binding = { InputDevice::Key, 340 };
				holdCfg.Triggers.push_back(InputTrigger::MakeHold(0.3f));
				holdCfg.Modifiers.push_back(InputModifier::MakeDeadZone(0.1f, 0.9f, true));
				walking.AddMapping(holdCfg);
				ActionBindingConfig tapCfg;
				tapCfg.ActionName = "Interact";
				tapCfg.Binding = { InputDevice::Key, 70 };
				tapCfg.Triggers.push_back(InputTrigger::MakeTap(0.25f));
				tapCfg.Triggers.push_back(InputTrigger::MakeDoubleTap(0.3f, 0.2f));
				tapCfg.Triggers.push_back(InputTrigger::MakePulse(0.12f));
				walking.AddMapping(tapCfg);
				contextual.Contexts() = { walking };

				CHECK(InputMap::Save(path, contextual, &error));
				InputMap reloaded;
				CHECK(InputMap::Load(path, &reloaded, &error));
				CHECK(reloaded.Contexts().size() == 1);
				const InputMappingContext& reloadedCtx = reloaded.Contexts().front();
				CHECK(reloadedCtx.GetName() == "Walking");
				CHECK(reloadedCtx.GetMappings().size() == 2);

				const ActionBindingConfig& hold = reloadedCtx.GetMappings()[0];
				CHECK(hold.ActionName == "Sprint");
				CHECK(hold.Triggers.size() == 1);
				CHECK(hold.Triggers[0].Type == TriggerType::Hold);
				CHECK(std::fabs(hold.Triggers[0].Duration - 0.3f) < 1e-4f);
				CHECK(hold.Modifiers.size() == 1);
				CHECK(hold.Modifiers[0].Type == ModifierType::DeadZone);
				CHECK(std::fabs(hold.Modifiers[0].LowerThreshold - 0.1f) < 1e-4f);
				CHECK(std::fabs(hold.Modifiers[0].UpperThreshold - 0.9f) < 1e-4f);
				CHECK(hold.Modifiers[0].Radial);

				const ActionBindingConfig& tap = reloadedCtx.GetMappings()[1];
				CHECK(tap.ActionName == "Interact");
				CHECK(tap.Triggers.size() == 3);
				CHECK(tap.Triggers[0].Type == TriggerType::Tap);
				CHECK(std::fabs(tap.Triggers[0].Duration - 0.25f) < 1e-4f);
				CHECK(tap.Triggers[1].Type == TriggerType::DoubleTap);
				CHECK(std::fabs(tap.Triggers[1].Interval - 0.3f) < 1e-4f);
				CHECK(std::fabs(tap.Triggers[1].Duration - 0.2f) < 1e-4f);
				CHECK(tap.Triggers[2].Type == TriggerType::Pulse);
				CHECK(std::fabs(tap.Triggers[2].Interval - 0.12f) < 1e-4f);
			}

			InputService input;
			input.SetMap(loaded);
			input.SetPlayerCount(2);
			CHECK(input.GetPlayerCount() == 2);

			input.SetKeyState(0, InputDevice::Key, 32, true);
			CHECK(input.ActionDown("Jump", 0));
			CHECK(input.ActionPressed("Jump", 0));
			CHECK(input.ActionDown(jumpId, 0));
			CHECK(input.ActionPressed(jumpId, 0));
			CHECK(!input.ActionDown("Jump", 1));
			CHECK(!input.ActionDown(jumpId, 1));

			input.EndFrame();
			CHECK(input.ActionDown("Jump", 0));
			CHECK(input.ActionDown(jumpId, 0));
			CHECK(!input.ActionPressed("Jump", 0));
			CHECK(!input.ActionPressed(jumpId, 0));

			input.SetKeyState(0, InputDevice::Key, 32, false);
			CHECK(input.ActionReleased("Jump", 0));
			CHECK(input.ActionReleased(jumpId, 0));
			input.EndFrame();
			CHECK(!input.ActionReleased("Jump", 0));
			CHECK(!input.ActionReleased(jumpId, 0));

			input.SetKeyState(0, InputDevice::Key, 68, true);   // MoveRight
			CHECK(std::fabs(input.Axis("Move", 0) - 1.0f) < 1e-5f);
			CHECK(std::fabs(input.Axis(moveId, 0) - 1.0f) < 1e-5f);
			input.SetKeyState(0, InputDevice::Key, 68, false);
			input.SetKeyState(0, InputDevice::Key, 65, true);   // MoveLeft
			CHECK(std::fabs(input.Axis("Move", 0) + 1.0f) < 1e-5f);
			CHECK(std::fabs(input.Axis(moveId, 0) + 1.0f) < 1e-5f);
			input.SetKeyState(0, InputDevice::Key, 65, false);
			CHECK(std::fabs(input.Axis("Move", 0)) < 1e-5f);
			CHECK(std::fabs(input.Axis(moveId, 0)) < 1e-5f);

			input.SetGamepadAxis(0, "LX", 0.05f);
			CHECK(std::fabs(input.Axis("Move", 0)) < 1e-5f);
			CHECK(std::fabs(input.Axis(moveId, 0)) < 1e-5f);
			input.SetGamepadAxis(0, "LX", 0.8f);
			CHECK(std::fabs(input.Axis("Move", 0) - 0.8f) < 1e-5f);
			CHECK(std::fabs(input.Axis(moveId, 0) - 0.8f) < 1e-5f);

			World::NameId ghostId = World::StringPool::Get().InternName("Ghost");
			CHECK(!input.ActionDown("Ghost", 0));
			CHECK(!input.ActionDown(ghostId, 0));
			CHECK(!input.ActionPressed("Ghost", 0));
			CHECK(!input.ActionPressed(ghostId, 0));
			CHECK(std::fabs(input.Axis("Ghost", 0)) < 1e-5f);
			CHECK(std::fabs(input.Axis(ghostId, 0)) < 1e-5f);
			CHECK(!input.ActionDown("Jump", 7));
			CHECK(!input.ActionDown(jumpId, 7));
			CHECK(std::fabs(input.Axis("Move", 7)) < 1e-5f);
			CHECK(std::fabs(input.Axis(moveId, 7)) < 1e-5f);

			input.SetKeyState(0, InputDevice::Key, 32, true);
			input.SetGamepadAxis(0, "LX", 0.6f);
			input.BuildSnapshot(0);
			const InputSnapshot& snapshot = input.GetSnapshot();
			CHECK(snapshot.IsDown("Jump"));
			CHECK(snapshot.IsDown(jumpId));
			CHECK(snapshot.WasPressed("Jump"));
			CHECK(snapshot.WasPressed(jumpId));
			CHECK(!snapshot.WasReleased("Jump"));
			CHECK(!snapshot.WasReleased(jumpId));
			CHECK(std::fabs(snapshot.GetAxis("Move") - 0.6f) < 1e-5f);
			CHECK(std::fabs(snapshot.GetAxis(moveId) - 0.6f) < 1e-5f);
			CHECK(!snapshot.IsDown("Ghost"));
			CHECK(!snapshot.IsDown(ghostId));
			CHECK(std::fabs(snapshot.GetAxis("Ghost")) < 1e-5f);
			CHECK(std::fabs(snapshot.GetAxis(ghostId)) < 1e-5f);

			input.SetKeyState(0, InputDevice::Key, 32, false);
			CHECK(snapshot.IsDown("Jump"));
			CHECK(snapshot.IsDown(jumpId));

			for (int i = 0; i < 50000; ++i)
			{
				volatile bool down = input.ActionDown(jumpId, 0);
				volatile float ax = input.Axis(moveId, 0);
				(void)down;
				(void)ax;
			}

			input.Clear();
			CHECK(input.GetPlayerCount() == 0);
			std::filesystem::remove(path);
		}

		
			{
				InputService m1Input;
				m1Input.SetPlayerCount(2);

				int connectEvents = 0;
				int disconnectEvents = 0;
				m1Input.SetEventCallback([&](World::Event& ev) {
					if (ev.GetEventType() == World::EventType::DeviceConnected)
						++connectEvents;
					else if (ev.GetEventType() == World::EventType::DeviceDisconnected)
						++disconnectEvents;
				});

			{
				GamepadBackend::Get().ClearMock();
				float probeAxes[6] = { 0.25f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f };
				GamepadBackend::Get().SetMockConnected(0, true);
				GamepadBackend::Get().SetMockState(0, 0x0002, probeAxes);
				CHECK(GamepadBackend::Get().IsMockActive());
				GamepadBackend::Get().Init();
				CHECK(GamepadBackend::Get().IsMockActive());
				GamepadState probeState;
				CHECK(GamepadBackend::Get().Poll(0, probeState));
				CHECK(probeState.Buttons == 0x0002);
				CHECK(std::fabs(probeState.Axes[0] - 0.25f) < 1e-4f);
				GamepadBackend::Get().ClearMock();
			}

				GamepadBackend::Get().ClearMock();
				GamepadBackend::Get().SetMockConnected(0, true);
				m1Input.PollDevices();
				CHECK(connectEvents == 1);
				CHECK(disconnectEvents == 0);

				GamepadBackend::Get().SetMockConnected(0, false);
				m1Input.PollDevices();
				CHECK(connectEvents == 1);
				CHECK(disconnectEvents == 1);

				GamepadBackend::Get().SetMockConnected(0, true);
				float mockAxes[6] = { 0.75f, -0.5f, 0.0f, 0.0f, 1.0f, 0.0f };
				GamepadBackend::Get().SetMockState(0, 0x0001 /* A key */, mockAxes);
				m1Input.PollDevices();
				CHECK(connectEvents == 2);

				const RawInputState* raw = m1Input.GetRawState(0);
				CHECK(raw != nullptr);
				CHECK(raw->GamepadConnected[0]);
				CHECK(raw->GamepadButtons[0] == 0x0001);
				CHECK(std::fabs(raw->GamepadAxes[0][0] - 0.75f) < 1e-4f);
				CHECK(std::fabs(raw->GamepadAxes[0][1] - (-0.5f)) < 1e-4f);

				DeviceId pad1{ InputDevice::Gamepad, 1 };
				m1Input.BindPlayerDevice(1, pad1);
				CHECK(m1Input.GetPlayerDevice(1) == pad1);
				CHECK(m1Input.FindPlayerForDevice(pad1) == 1);
				CHECK(m1Input.FindPlayerForDevice(DeviceId{ InputDevice::Gamepad, 3 }) == -1);

				m1Input.SetVibration(0, 0.5f, 0.8f, 1.0f /* 1 second */);
				float leftVib = 0.0f, rightVib = 0.0f;
				m1Input.GetVibration(0, &leftVib, &rightVib);
				CHECK(std::fabs(leftVib - 0.5f) < 1e-4f);
				CHECK(std::fabs(rightVib - 0.8f) < 1e-4f);

				float backendLeft = 0.0f, backendRight = 0.0f;
				GamepadBackend::Get().GetLastVibration(0, &backendLeft, &backendRight);
				CHECK(std::fabs(backendLeft - 0.5f) < 1e-4f);
				CHECK(std::fabs(backendRight - 0.8f) < 1e-4f);

				m1Input.UpdateVibration(0.5f);
				m1Input.GetVibration(0, &leftVib, &rightVib);
				CHECK(std::fabs(leftVib - 0.5f) < 1e-4f);

				m1Input.UpdateVibration(0.6f);
				m1Input.GetVibration(0, &leftVib, &rightVib);
				CHECK(leftVib == 0.0f);
				CHECK(rightVib == 0.0f);
				GamepadBackend::Get().GetLastVibration(0, &backendLeft, &backendRight);
				CHECK(backendLeft == 0.0f);
				CHECK(backendRight == 0.0f);

				GamepadBackend::Get().ClearMock();
			}

			
			{
				// DeadZone
				auto dzAxial = InputModifier::MakeDeadZone(0.2f, 1.0f, false);
				CHECK(std::fabs(dzAxial.Apply(glm::vec3(0.1f, 0.0f, 0.0f)).x) < 1e-5f);
				CHECK(dzAxial.Apply(glm::vec3(0.6f, 0.0f, 0.0f)).x > 0.0f);

				auto dzRadial = InputModifier::MakeDeadZone(0.3f, 1.0f, true);
				CHECK(glm::length(dzRadial.Apply(glm::vec3(0.2f, 0.2f, 0.0f))) < 1e-5f); // length ~0.28 < 0.3
				CHECK(glm::length(dzRadial.Apply(glm::vec3(0.5f, 0.5f, 0.0f))) > 0.0f);

				// Invert & Scale
				auto inv = InputModifier::MakeInvert(true, false, false);
				CHECK(std::fabs(inv.Apply(glm::vec3(1.0f, 2.0f, 0.0f)).x - (-1.0f)) < 1e-5f);
				CHECK(std::fabs(inv.Apply(glm::vec3(1.0f, 2.0f, 0.0f)).y - 2.0f) < 1e-5f);

				auto sc = InputModifier::MakeScale(2.5f);
				CHECK(std::fabs(sc.Apply(glm::vec3(2.0f, 0.0f, 0.0f)).x - 5.0f) < 1e-5f);

				// Swizzle (WASD -> Vec2 XY)
				auto swz = InputModifier::MakeSwizzle(1, 0, 2);
				glm::vec3 swzRes = swz.Apply(glm::vec3(1.0f, 3.0f, 5.0f));
				CHECK(std::fabs(swzRes.x - 3.0f) < 1e-5f);
				CHECK(std::fabs(swzRes.y - 1.0f) < 1e-5f);

				// Normalize
				auto norm = InputModifier::MakeNormalize(1.0f);
				glm::vec3 normRes = norm.Apply(glm::vec3(3.0f, 4.0f, 0.0f)); // len 5 -> clamped to 1
				CHECK(std::fabs(glm::length(normRes) - 1.0f) < 1e-4f);

				auto curve = InputModifier::MakeResponseCurve(2.0f);
				CHECK(std::fabs(curve.Apply(glm::vec3(0.5f, 0.0f, 0.0f)).x - 0.25f) < 1e-5f);

				TriggerState tState;

				// Hold Trigger
				auto hold = InputTrigger::MakeHold(0.5f);
				CHECK(hold.Evaluate(true, 0.2f, tState) == TriggerPhase::Ongoing);
				CHECK(hold.Evaluate(true, 0.35f, tState) == TriggerPhase::Triggered); // 0.2 + 0.35 = 0.55 >= 0.5
				CHECK(hold.Evaluate(false, 0.1f, tState) == TriggerPhase::None);
				tState.Reset();

				// Tap Trigger
				auto tap = InputTrigger::MakeTap(0.2f);
				CHECK(tap.Evaluate(true, 0.1f, tState) == TriggerPhase::Ongoing);
				CHECK(tap.Evaluate(false, 0.05f, tState) == TriggerPhase::Triggered);
				tState.Reset();

				// Pulse Trigger
				auto pulse = InputTrigger::MakePulse(0.1f);
				CHECK(pulse.Evaluate(true, 0.05f, tState) == TriggerPhase::Triggered);
				CHECK(pulse.Evaluate(true, 0.05f, tState) == TriggerPhase::Ongoing);
				CHECK(pulse.Evaluate(true, 0.06f, tState) == TriggerPhase::Triggered);
				tState.Reset();

				auto chord = InputTrigger::MakeChord(World::StringPool::Get().InternName("Ctrl"));
				CHECK(chord.Evaluate(true, 0.1f, tState, false /* chord inactive */) == TriggerPhase::None);
				CHECK(chord.Evaluate(true, 0.1f, tState, true  /* chord active */) == TriggerPhase::Triggered);
				tState.Reset();

				InputService m2Input;
				m2Input.SetPlayerCount(1);

				World::NameId fireAction = World::StringPool::Get().InternName("Fire");

				InputMappingContext defaultCtx("Default", 0, true);
				ActionBindingConfig baseFire;
				baseFire.Action = fireAction;
				baseFire.Binding = { InputDevice::Key, 32 };
				defaultCtx.AddMapping(baseFire);

				InputMappingContext vehicleCtx("Vehicle", 10, true);
				ActionBindingConfig vehFire;
				vehFire.Action = fireAction;
				vehFire.Binding = { InputDevice::Key, 70 };
				vehFire.Modifiers.push_back(InputModifier::MakeScale(2.0f));
				vehicleCtx.AddMapping(vehFire);

				m2Input.PushContext(defaultCtx, 0);
				CHECK(m2Input.HasContext(defaultCtx.GetId()));

				m2Input.SetKeyState(0, InputDevice::Key, 32, true);
				ActionState evalState = m2Input.EvaluateActionState(fireAction, 0, 0.1f);
				CHECK(evalState.Triggered);
				CHECK(std::fabs(evalState.Value.x - 1.0f) < 1e-5f);

				m2Input.PushContext(vehicleCtx, 10);
				CHECK(m2Input.GetContextStack().size() == 2);
				CHECK(m2Input.GetContextStack()[0].GetPriority() == 10);

				evalState = m2Input.EvaluateActionState(fireAction, 0, 0.1f);
				CHECK(!evalState.Triggered);

				m2Input.SetKeyState(0, InputDevice::Key, 70, true);
				evalState = m2Input.EvaluateActionState(fireAction, 0, 0.1f);
				CHECK(evalState.Triggered);
				CHECK(std::fabs(evalState.Value.x - 2.0f) < 1e-5f);

				m2Input.PopContext(vehicleCtx.GetId());
				CHECK(!m2Input.HasContext(vehicleCtx.GetId()));
				CHECK(m2Input.GetContextStack().size() == 1);

				evalState = m2Input.EvaluateActionState(fireAction, 0, 0.1f);
				CHECK(evalState.Down);

				m2Input.SetKeyState(0, InputDevice::Key, 32, false);
				m2Input.EvaluateActionState(fireAction, 0, 0.1f);
				m2Input.SetKeyState(0, InputDevice::Key, 32, true);
				evalState = m2Input.EvaluateActionState(fireAction, 0, 0.1f);
				CHECK(evalState.Triggered);
			}

			
			{
				InputService injected;
				InputMap map;
				InputAction fire;
				fire.Name = "Fire";
				fire.Bindings = { { InputDevice::Key, 32 } };
				map.Actions() = { fire };
				injected.SetMap(map);
				injected.SetPlayerCount(1);
				const World::NameId fireId = World::StringPool::Get().InternName("Fire");

				CHECK(!injected.ActionDown(fireId, 0));
				CHECK(!injected.ActionPressed(fireId, 0));

				injected.InjectAction(0, fireId, 1.0f, 2);
				CHECK(injected.ActionDown(fireId, 0));
				CHECK(injected.ActionPressed(fireId, 0));
				CHECK(injected.ActionPressed(fireId, 0));

				injected.SetKeyState(0, InputDevice::Key, 32, false);
				CHECK(injected.ActionDown(fireId, 0));

				injected.EndFrame();
				CHECK(injected.ActionDown(fireId, 0));
				CHECK(!injected.ActionPressed(fireId, 0));

				injected.EndFrame();
				CHECK(!injected.ActionDown(fireId, 0));
				CHECK(injected.ActionReleased(fireId, 0));
				injected.EndFrame();
				CHECK(!injected.ActionReleased(fireId, 0));

				injected.InjectAction(0, fireId, 1.0f, 10);
				CHECK(injected.ActionDown(fireId, 0));
				injected.ClearInjection(0);
				CHECK(!injected.ActionDown(fireId, 0));
			}

			{
				InputService svc;
				InputMap map;
				InputAction jumpAction;
				jumpAction.Name = "Jump";
				jumpAction.Bindings = { { InputDevice::Key, 32 } };
				InputAction fireAction;
				fireAction.Name = "Fire";
				fireAction.Bindings = { { InputDevice::Key, 70 } };
				map.Actions() = { jumpAction, fireAction };

				InputAxis moveAxis;
				moveAxis.Name = "Move";
				moveAxis.PositiveAction = "Fire";
				map.Axes() = { moveAxis };

				svc.SetMap(map);
				svc.SetPlayerCount(1);
				const World::NameId jumpId = World::StringPool::Get().InternName("Jump");
				const World::NameId fireId = World::StringPool::Get().InternName("Fire");

				svc.SetKeyState(0, InputDevice::Key, 32, true);
				CHECK(svc.ActionDown(jumpId, 0));
				InputFrame captured = svc.CaptureFrame(0, 42);
				CHECK(captured.FrameIndex == 42);
				CHECK(captured.PlayerIndex == 0);
				CHECK((captured.ActionButtons & 1ULL) != 0);
				CHECK((captured.ActionButtons & 2ULL) == 0);

				svc.SetKeyState(0, InputDevice::Key, 32, false);
				CHECK(!svc.ActionDown(jumpId, 0));
				svc.ApplyFrame(captured);
				CHECK(svc.ActionDown(jumpId, 0));
				CHECK(svc.ActionPressed(jumpId, 0));

				InputRemapManager& remap = InputRemapManager::Get();
				remap.ClearAllOverrides();
				remap.SetOverride(fireId, { { InputDevice::Key, 32 } });
				svc.ClearInjection(0);
				svc.SetKeyState(0, InputDevice::Key, 32, true);
				svc.SetKeyState(0, InputDevice::Key, 70, false);
				CHECK(svc.ActionDown(fireId, 0));
				remap.ClearAllOverrides();
				svc.InvalidateResolve();
				CHECK(!svc.ActionDown(fireId, 0));
				svc.SetKeyState(0, InputDevice::Key, 70, true);
				CHECK(svc.ActionDown(fireId, 0));
				remap.ClearAllOverrides();
			}

			{
				CHECK(sizeof(InputFrame) == 64);

				const std::filesystem::path replayPath =
					std::filesystem::temp_directory_path() / "worldengine-test.wreplay";

				ReplayHeader header;
				header.RandomSeed = 123456789ULL;
				header.FixedDelta = 1.0f / 60.0f;

				std::vector<InputFrame> recordFrames;
				for (uint32_t f = 0; f < 10; ++f)
				{
					InputFrame frame;
					frame.FrameIndex = f;
					frame.PlayerIndex = 0;
					frame.ActionButtons = (1ULL << (f % 64));
					frame.MouseX = static_cast<int16_t>(100 + f * 5);
					frame.MouseY = static_cast<int16_t>(200 + f * 3);
					recordFrames.push_back(frame);
				}

				header.FinalStateHash = InputReplay::ComputeStateHash(recordFrames);
				CHECK(header.FinalStateHash != 0);

				std::string repErr;
				CHECK(InputReplay::Save(replayPath, header, recordFrames, &repErr));
				CHECK(repErr.empty());

				ReplayHeader loadedHeader;
				std::vector<InputFrame> loadedFrames;
				CHECK(InputReplay::Load(replayPath, &loadedHeader, &loadedFrames, &repErr));
				CHECK(loadedHeader.RandomSeed == 123456789ULL);
				CHECK(loadedHeader.FrameCount == 10);
				CHECK(loadedFrames.size() == 10);
				CHECK(InputReplay::ComputeStateHash(loadedFrames) == header.FinalStateHash);
				std::filesystem::remove(replayPath);

				ReplayInputSource replaySource(loadedFrames);
				CHECK(!replaySource.IsFinished());
				RawInputState repRaw;
				replaySource.Poll(0, repRaw, 1.0f / 60.0f);
				CHECK(std::fabs(repRaw.MousePosition.x - 100.0f) < 1e-4f);

				AiInjectionInputSource aiSource;
				World::NameId jumpId = World::StringPool::Get().InternName("Jump");
				aiSource.InjectAction(0, jumpId, 1.0f, 3 /* 3 frames */);
				CHECK(aiSource.HasPendingInjections(0));
				RawInputState aiRaw;
				aiSource.Poll(0, aiRaw, 1.0f / 60.0f);
				aiSource.Poll(0, aiRaw, 1.0f / 60.0f);
				aiSource.Poll(0, aiRaw, 1.0f / 60.0f);
				aiSource.Poll(0, aiRaw, 1.0f / 60.0f);
				CHECK(!aiSource.HasPendingInjections(0));
			}

			{
				InputRemapManager& remap = InputRemapManager::Get();
				remap.ClearAllOverrides();

				World::NameId fire = World::StringPool::Get().InternName("Fire");
				World::NameId jump = World::StringPool::Get().InternName("Jump");

				remap.SetOverride(fire, { { InputDevice::Key, 32 } });
				CHECK(remap.GetOverride(fire) != nullptr);

				RemapConflict conflict;
				bool hasConflict = remap.HasConflict({ InputDevice::Key, 32 }, jump, &conflict);
				CHECK(hasConflict);
				CHECK(conflict.ConflictingAction == fire);

				const std::filesystem::path overridesPath =
					std::filesystem::temp_directory_path() / "input.overrides.yaml";
				std::string remapErr;
				CHECK(remap.SaveOverrides(overridesPath, &remapErr));
				remap.ClearAllOverrides();
				CHECK(remap.GetOverride(fire) == nullptr);

				CHECK(remap.LoadOverrides(overridesPath, &remapErr));
				CHECK(remap.GetOverride(fire) != nullptr);
				std::filesystem::remove(overridesPath);

				CHECK(InputGlyphs::GetGlyphText(InputDevice::Key, 32) == "Space");
				CHECK(InputGlyphs::GetGlyphText(InputDevice::Gamepad, 0) == "A");
				CHECK(InputGlyphs::GetGlyphText(InputDevice::Mouse, 0) == "LMB");
			}

			{
				World::Platform::WindowsRawInput::ResetAccumulated();
				CHECK(World::Platform::WindowsRawInput::GetAccumulatedRawX() == 0);

#ifdef WLD_PLATFORM_WINDOWS
				const auto& ime = World::Platform::WindowsIme::GetCurrentState();
				CHECK(!ime.Active);

				HWND testHwnd = CreateWindowExW(0, L"STATIC", L"ImeUnitTest", 0, 0, 0, 0, 0, HWND_MESSAGE, NULL, NULL, NULL);
				if (testHwnd)
				{
					World::Platform::WindowsIme::SetImeEnabled(testHwnd, false);
					CHECK(!World::Platform::WindowsIme::IsImeEnabled(testHwnd));

					World::Platform::WindowsIme::SetImeEnabled(testHwnd, false);
					CHECK(!World::Platform::WindowsIme::IsImeEnabled(testHwnd));

					World::Platform::WindowsIme::SetImeEnabled(testHwnd, true);
					CHECK(World::Platform::WindowsIme::IsImeEnabled(testHwnd));

					World::Platform::WindowsIme::SetImeEnabled(testHwnd, false);
					CHECK(!World::Platform::WindowsIme::IsImeEnabled(testHwnd));

					World::Platform::WindowsIme::OnWindowDestroyed(testHwnd);
					DestroyWindow(testHwnd);
				}
#else
				const auto& ime = World::Platform::WindowsIme::GetCurrentState();
				CHECK(!ime.Active);
#endif

				TouchPoint touch;
				touch.FingerId = 1;
				touch.Position = glm::vec2(100.0f, 200.0f);
				touch.Phase = TouchPhase::Began;
				CHECK(touch.Phase == TouchPhase::Began);
			}

		{
			RawInputState state;
			SampleRawMouseButtons(state, false, [](int button) { return button == 1; });
			CHECK(state.IsMouseButton(0) == false);
			CHECK(state.IsMouseButton(1) == true);
			CHECK(state.IsMouseButton(2) == false);

			SampleRawMouseButtons(state, false, [](int) { return false; });
			CHECK(state.IsMouseButton(1) == false);

			RawInputState captured;
			SampleRawMouseButtons(captured, true, [](int) { return true; });
			CHECK(captured.MouseButtons == 0);

			RawInputState extra;
			SampleRawMouseButtons(extra, false, [](int button) { return button == 4; });
			CHECK(extra.IsMouseButton(4) == true);
			CHECK(extra.IsMouseButton(3) == false);
		}

		{
			InputService service;
			service.SetInputSource(std::make_shared<OneShotMouseDeltaSource>());

			service.Poll(1.0f / 60.0f);
			const RawInputState* first = service.GetRawState();
			CHECK(first != nullptr);
			CHECK(std::fabs(first->MouseDelta.x - 17.0f) < 1e-4f);
			CHECK(std::fabs(first->MouseDelta.y + 9.0f) < 1e-4f);
			CHECK(std::fabs(first->ScrollDelta.y - 3.0f) < 1e-4f);

			service.Poll(1.0f / 60.0f);
			const RawInputState* second = service.GetRawState();
			CHECK(second != nullptr);
			CHECK(second->MouseDelta == glm::vec2(0.0f));
			CHECK(second->ScrollDelta == glm::vec2(0.0f));
		}

		{
			// Multi-binding TriggerState isolation:
			// 1) An unpressed primary binding must not wipe a secondary binding's TriggerState (e.g. Hold / Pressed).
			// 2) Releasing the primary binding while keeping the secondary binding held must not re-fire Pressed.
			InputMap multiMap;
			InputAction pour;
			pour.Name = "PourRed";
			pour.Bindings = {
				{ InputDevice::Key, World::KeyCodes::R },
				{ InputDevice::Key, World::KeyCodes::D1 }
			};
			InputAction charge;
			charge.Name = "Charge";
			multiMap.Actions() = { pour, charge };

			InputMappingContext ctx("Game", 0, false);
			ctx.SetAutoPush(true);
			ActionBindingConfig pourR;
			pourR.ActionName = "PourRed";
			pourR.Binding = { InputDevice::Key, World::KeyCodes::R };
			ctx.AddMapping(pourR);

			ActionBindingConfig pour1;
			pour1.ActionName = "PourRed";
			pour1.Binding = { InputDevice::Key, World::KeyCodes::D1 };
			ctx.AddMapping(pour1);

			ActionBindingConfig holdPrimary;
			holdPrimary.ActionName = "Charge";
			holdPrimary.Binding = { InputDevice::Key, World::KeyCodes::Q };
			holdPrimary.Triggers.push_back(InputTrigger::MakeHold(0.2f));
			ctx.AddMapping(holdPrimary);

			ActionBindingConfig holdSecondary;
			holdSecondary.ActionName = "Charge";
			holdSecondary.Binding = { InputDevice::Key, World::KeyCodes::E };
			holdSecondary.Triggers.push_back(InputTrigger::MakeHold(0.2f));
			ctx.AddMapping(holdSecondary);
			multiMap.Contexts() = { ctx };

			InputService multi;
			multi.SetMap(multiMap);
			multi.SetPlayerCount(1);
			multi.SetFrameDelta(0.1f);

			// Hold secondary key '1' across 3 frames while 'R' is unpressed.
			multi.SetKeyState(0, InputDevice::Key, World::KeyCodes::D1, true);
			CHECK(multi.ActionDown("PourRed", 0));
			CHECK(multi.ActionPressed("PourRed", 0));
			multi.EndFrame();
			CHECK(multi.ActionDown("PourRed", 0));
			CHECK(!multi.ActionPressed("PourRed", 0));
			multi.EndFrame();

			// Now press primary key 'R' too, then release 'R' while keeping '1' held.
			multi.SetKeyState(0, InputDevice::Key, World::KeyCodes::R, true);
			CHECK(multi.ActionDown("PourRed", 0));
			multi.EndFrame();
			multi.SetKeyState(0, InputDevice::Key, World::KeyCodes::R, false);
			CHECK(multi.ActionDown("PourRed", 0));
			CHECK(!multi.ActionPressed("PourRed", 0));
			CHECK(!multi.ActionReleased("PourRed", 0));
			multi.EndFrame();

			// Hold trigger on secondary binding 'E' while primary 'Q' is unpressed.
			multi.SetKeyState(0, InputDevice::Key, World::KeyCodes::E, true);
			CHECK(!multi.ActionPressed("Charge", 0));
			multi.EndFrame();
			CHECK(multi.ActionPressed("Charge", 0));
			multi.EndFrame();
			CHECK(multi.ActionDown("Charge", 0));
			CHECK(!multi.ActionPressed("Charge", 0));
		}

		{
			// Input::IsKeyJustPressed / IsKeyJustReleased edge stability even when Frame 1 did not query the key.
			World::Input::ClearSimulatedKeys();
			World::Input::SetSimulatedKeyState(World::KeyCodes::R, true);
			// Intentionally skip IsKeyJustPressed on frame 1 (simulating short-circuit `or`).
			CHECK(World::Input::IsKeyPressed(World::KeyCodes::R));
			World::Input::UpdateFrameInputState();

			// Frame 2: key is still held; must NOT re-trigger JustPressed.
			CHECK(World::Input::IsKeyPressed(World::KeyCodes::R));
			CHECK(!World::Input::IsKeyJustPressed(World::KeyCodes::R));
			World::Input::UpdateFrameInputState();

			// Frame 3: release key; JustReleased triggers once.
			World::Input::SetSimulatedKeyState(World::KeyCodes::R, false);
			CHECK(!World::Input::IsKeyPressed(World::KeyCodes::R));
			CHECK(World::Input::IsKeyJustReleased(World::KeyCodes::R));
			World::Input::UpdateFrameInputState();
			CHECK(!World::Input::IsKeyJustReleased(World::KeyCodes::R));
			World::Input::ClearSimulatedKeys();
		}

			std::printf("World.Input: all checks passed (including M0 NameId enhancements)\n");
		return 0;
	}
	catch (const std::exception& error)
	{
		std::fprintf(stderr, "World.Input FAILED: %s\n", error.what());
		return 1;
	}
}
