#pragma once

#include "World/Core/Export.h"
#include "World/Gameplay/Framework/InputTypes.h"

#include <cstdint>
#include <string>

namespace World::Gameplay
{
	struct GamepadState
	{
		bool Connected = false;
		uint16_t Buttons = 0;
		float Axes[6] = { 0.0f }; // LX, LY, RX, RY, LT, RT
	};

	class WLD_API GamepadBackend
	{
	public:
		static GamepadBackend& Get();

		void Init();
		void Shutdown();
		bool Poll(uint32_t slot, GamepadState& outState);

		bool SetVibration(uint32_t slot, float leftMotor, float rightMotor);

		void SetMockConnected(uint32_t slot, bool connected);
		void SetMockState(uint32_t slot, uint16_t buttons, const float axes[6]);
		void ClearMock();
		bool IsMockActive() const { return m_MockActive; }
		void GetLastVibration(uint32_t slot, float* outLeft, float* outRight) const;

	private:
		GamepadBackend();
		~GamepadBackend();
		GamepadBackend(const GamepadBackend&) = delete;
		GamepadBackend& operator=(const GamepadBackend&) = delete;

		void LoadXInput();

		bool m_Initialized = false;
		bool m_MockActive = false;
		GamepadState m_MockStates[4];
		float m_LastVibrationLeft[4] = { 0.0f };
		float m_LastVibrationRight[4] = { 0.0f };

		void* m_XInputModule = nullptr;
		void* m_XInputGetState = nullptr;
		void* m_XInputSetState = nullptr;
	};
}
