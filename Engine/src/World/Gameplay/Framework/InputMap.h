namespace World { class Event; }
#include <functional>
#pragma once

#include "World/Core/Export.h"
#include "World/Gameplay/Framework/InputTypes.h"
#include "World/Gameplay/Framework/InputContext.h"
#include "World/Gameplay/Framework/InputFrame.h"
#include "World/Gameplay/Framework/InputSource.h"
#include <memory>


#include <cstdint>
#include <filesystem>
#include <string>
#include <unordered_map>
#include <vector>

namespace World::Gameplay
{
	enum class DevicePairingMode : uint8_t
	{
		AutoClaim = 0,
		Explicit
	};

	struct VibrationState
	{
		float LeftMotor = 0.0f;
		float RightMotor = 0.0f;
		float RemainingDuration = 0.0f;
	};

	class WLD_API InputMap
	{
	public:
		static bool Load(const std::filesystem::path& path, InputMap* out, std::string* error = nullptr);
		static bool Decode(const std::string& bytes, InputMap* out, std::string* error = nullptr,
			const std::filesystem::path& path = {});
		static bool Encode(const InputMap& map, std::string& bytes, std::string* error = nullptr);
		static bool Save(const std::filesystem::path& path, const InputMap& map, std::string* error = nullptr);
		// The guard runs after the staged map has been written and independently
		// decoded, immediately before replacing the destination.
		static bool SaveChecked(const std::filesystem::path& path, const InputMap& map,
			const std::function<bool(std::string&)>& beforeReplace, std::string* error = nullptr);

		const std::vector<InputAction>& Actions() const { EnsureIndices(); return m_Actions; }
		std::vector<InputAction>& Actions() { m_IndicesDirty = true; return m_Actions; }
		const std::vector<InputAxis>& Axes() const { EnsureIndices(); return m_Axes; }
		const std::vector<InputMappingContext>& Contexts() const { return m_Contexts; }
		std::vector<InputMappingContext>& Contexts() { return m_Contexts; }

		std::vector<InputAxis>& Axes() { m_IndicesDirty = true; return m_Axes; }

		const InputAction* FindAction(NameId id) const;
		const InputAction* FindAction(const std::string& name) const;
		const InputAxis* FindAxis(NameId id) const;
		const InputAxis* FindAxis(const std::string& name) const;

		void RebuildIndices() const;

	private:
		void EnsureIndices() const { if (m_IndicesDirty) RebuildIndices(); }

		mutable std::vector<InputAction> m_Actions;
		mutable std::vector<InputAxis> m_Axes;
		std::vector<InputMappingContext> m_Contexts;

		mutable std::unordered_map<uint32_t, std::size_t> m_ActionIdToIndex;
		mutable std::unordered_map<std::string, std::size_t> m_ActionNameToIndex;
		mutable std::unordered_map<uint32_t, std::size_t> m_AxisIdToIndex;
		mutable std::unordered_map<std::string, std::size_t> m_AxisNameToIndex;
		mutable bool m_IndicesDirty = true;
	};

	struct ActionInjection
	{
		float Value = 1.0f;
		uint32_t RemainingFrames = 1;
		bool Fresh = true;
		bool Observed = false;
	};

	struct WLD_API InputSnapshot
	{
		std::unordered_map<std::string, bool> Down;
		std::unordered_map<std::string, bool> Pressed;
		std::unordered_map<std::string, bool> Released;
		std::unordered_map<std::string, float> Axes;

		std::unordered_map<uint32_t, bool> DownById;
		std::unordered_map<uint32_t, bool> PressedById;
		std::unordered_map<uint32_t, bool> ReleasedById;
		std::unordered_map<uint32_t, float> AxesById;

		bool IsDown(NameId action) const;
		bool IsDown(const std::string& action) const;
		bool WasPressed(NameId action) const;
		bool WasPressed(const std::string& action) const;
		bool WasReleased(NameId action) const;
		bool WasReleased(const std::string& action) const;
		float GetAxis(NameId axis) const;
		float GetAxis(const std::string& axis) const;
	};

	class WLD_API InputService
	{
	public:
		InputService();
	public:
		void SetInputSource(std::shared_ptr<IInputSource> source);
		IInputSource* GetInputSource() const { return m_InputSource.get(); }
		void Poll(float dt, bool pointerCaptured = false);
		// Drop the departing window's keyboard and mouse history before the
		// next Poll. Does not advance the frame, injections or replay input.
		void CancelWindowInput();

		InputFrame CaptureFrame(uint32_t player, uint32_t frameIndex) const;
		void ApplyFrame(const InputFrame& frame);
		void InvalidateResolve() { ++m_ResolveRevision; }

		void SetMap(InputMap map);
		const InputMap& GetMap() const { return m_Map; }

		void SetPlayerCount(uint32_t count);
		uint32_t GetPlayerCount() const { return static_cast<uint32_t>(m_Players.size()); }

		void SetKeyState(uint32_t player, InputDevice device, int code, bool down);
		void SetGamepadAxis(uint32_t player, const std::string& axis, float value);
		void SetGamepadAxis(uint32_t player, uint32_t axisIndex, float value);

		void EndFrame();

		void BuildSnapshot(uint32_t player = 0);
		const InputSnapshot& GetSnapshot() const { return m_Snapshot; }
		void Clear();

		bool ActionDown(NameId action, uint32_t player = 0) const;
		bool ActionDown(const std::string& action, uint32_t player = 0) const;
		bool ActionPressed(NameId action, uint32_t player = 0) const;
		bool ActionPressed(const std::string& action, uint32_t player = 0) const;
		bool ActionReleased(NameId action, uint32_t player = 0) const;
		bool ActionReleased(const std::string& action, uint32_t player = 0) const;
		float Axis(NameId axis, uint32_t player = 0) const;
		float Axis(const std::string& axis, uint32_t player = 0) const;

		uint64_t GetEndFrameCount() const { return m_EndFrameCount; }

		const RawInputState* GetRawState(uint32_t player = 0) const;

		void SetPairingMode(DevicePairingMode mode) { m_PairingMode = mode; }
		DevicePairingMode GetPairingMode() const { return m_PairingMode; }

		void SetMouseSensitivity(float sensitivity);
		float GetMouseSensitivity() const { return m_MouseSensitivity; }

		void SetInvertMouseY(bool invert) { m_InvertMouseY = invert; }
		bool IsInvertMouseY() const { return m_InvertMouseY; }

		void SetDefaultDeadZone(float deadZone);
		float GetDefaultDeadZone() const { return m_DefaultDeadZone; }

		void SetGamepadEnabled(bool enabled);
		bool IsGamepadEnabled() const { return m_GamepadEnabled; }

		void BindPlayerDevice(uint32_t player, DeviceId device);
		DeviceId GetPlayerDevice(uint32_t player) const;
		int32_t FindPlayerForDevice(DeviceId device) const;

		void SetVibration(uint32_t player, float leftMotor, float rightMotor, float durationSec = 0.0f);
		void GetVibration(uint32_t player, float* outLeft, float* outRight) const;
		void UpdateVibration(float dt);

		void PollDevices();

		void PushContext(InputMappingContext context, int32_t priority = 0);
		void PopContext(NameId contextId);
		void PopContext(const std::string& contextName);
		bool HasContext(NameId contextId) const;
		void ClearContexts();
		const std::vector<InputMappingContext>& GetContextStack() const { return m_ContextStack; }
		ActionState EvaluateActionState(NameId action, uint32_t player, float dt = 0.0f) const;

		void SetFrameDelta(float dt) { m_FrameDelta = dt > 0.0f ? dt : (1.0f / 60.0f); }
		float GetFrameDelta() const { return m_FrameDelta; }

		void InjectAction(uint32_t player, NameId action, float value, uint32_t frames = 1);
		void ClearInjection(uint32_t player);
		void SetEventCallback(const std::function<void(World::Event&)>& callback) { m_EventCallback = callback; }


	private:
		struct PlayerState
		{
			RawInputState Current;
			RawInputState Previous;
			std::unordered_map<std::string, float> NamedGamepadAxes;
			DeviceId BoundDevice = { InputDevice::Key, 0 };
			VibrationState Vibration;

			mutable std::unordered_map<uint64_t, TriggerState> TriggerStates;
		
		mutable std::unordered_map<uint32_t, ActionInjection> Injected;

			mutable std::vector<ActionState> Resolved;
			mutable std::vector<uint8_t> PrevDown;
			mutable std::vector<uint8_t> PrevTriggered;
			mutable uint64_t ResolvedEpoch = ~0ull;

		};

		const PlayerState* GetPlayer(uint32_t player) const;
		PlayerState* GetOrCreatePlayer(uint32_t player);

		bool RawBindingDown(const PlayerState& player, const InputBinding& binding) const;
		std::size_t ActionSlotOf(NameId action) const;
		ActionState EvaluateActionOnStack(const PlayerState& player, NameId action, float dt) const;
		
		void EnsurePlayerCaches(const PlayerState& player) const;
		const ActionState* ResolvedAction(NameId action, uint32_t player) const;
		void ResolvePlayerIfStale(const PlayerState& player) const;

		InputMap m_Map;
		std::vector<PlayerState> m_Players;
		InputSnapshot m_Snapshot;
		uint64_t m_EndFrameCount = 0;
		DevicePairingMode m_PairingMode = DevicePairingMode::AutoClaim;
		float m_MouseSensitivity = 1.0f;
		bool m_InvertMouseY = false;
		float m_DefaultDeadZone = 0.15f;
		bool m_GamepadEnabled = true;
		std::function<void(World::Event&)> m_EventCallback;
		bool m_PrevGamepadConnected[4] = { false };
		std::vector<InputMappingContext> m_ContextStack;
		std::shared_ptr<IInputSource> m_InputSource;
		float m_FrameDelta = 1.0f / 60.0f;
		uint64_t m_ResolveRevision = 1;

	};
}
