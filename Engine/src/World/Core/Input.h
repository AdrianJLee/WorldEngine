#pragma once
#include "World/Core/Core.h"

#include <utility>

namespace World
{
	class Window;

	class WLD_API Input
	{
	public:
		// Editor supplies a resolver rather than retaining a native window
		// across close, reparent or renderer recreation. Runtime leaves it null.
		using WindowResolver = Window* (*)(void*);
		static void SetWorkspaceResolver(void* owner, WindowResolver resolver);
		static void SetWorkspaceInput(bool keyboard, bool pointer, float wheel, float scale);
		static Window* InputWindow();
		static bool ReadWindowPointer(const Window& window, int button, float& x, float& y);
		static bool AcceptsKeyboard();
		static bool AcceptsPointer();
		static float InputScale();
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
