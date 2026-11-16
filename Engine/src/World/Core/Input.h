#pragma once
#include "World/Core/Core.h"

#include <utility>

namespace World
{
	class WLD_API Input
	{
	public:
		static bool IsKeyPressed(int keycode);
		static bool IsKeyJustPressed(int keycode);
		static bool IsKeyJustReleased(int keycode);
		static bool IsMouseButtonPressed(int button);
		static bool IsMouseButtonJustPressed(int button);
		static bool IsMouseButtonJustReleased(int button);
		static std::pair<float, float> GetMousePosition();
		static float GetMouseX();
		static float GetMouseY();
		static void AccumulateScroll(float xOffset, float yOffset);
		static std::pair<float, float> GetScrollDelta();
		static void ResetScrollDelta();

		static void AccumulateMouseDelta(float dx, float dy);
		static std::pair<float, float> ConsumeMouseDelta();

		static void SetSimulatedKeyState(int keycode, bool pressed);
		static void ClearSimulatedKeys();

		static void UpdateFrameInputState();
	};
}
