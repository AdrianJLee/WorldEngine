#include "wldpch.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "World/Core/Input.h"
#include "World/Core/Application.h"

#include <GLFW/glfw3.h>
#include <array>
#include <unordered_map>

namespace World
{
	namespace
	{
		float s_ScrollX = 0.0f;
		float s_ScrollY = 0.0f;
		float s_MouseDeltaX = 0.0f;
		float s_MouseDeltaY = 0.0f;

		std::unordered_map<int, bool> s_SimulatedKeys;
		std::unordered_map<int, bool> s_CurrentKeyStates;
		std::unordered_map<int, bool> s_PreviousKeyStates;
		std::array<bool, GLFW_MOUSE_BUTTON_LAST + 1> s_CurrentMouseStates {};
		std::array<bool, GLFW_MOUSE_BUTTON_LAST + 1> s_PreviousMouseStates {};

		bool QueryRawPhysicalKey(int keycode)
		{
			auto it = s_SimulatedKeys.find(keycode);
			if (it != s_SimulatedKeys.end() && it->second)
				return true;

			if (Application::HasInstance())
			{
				const auto& host = Application::Get().GetWindow();
				// GLFW's cached focus bit can lag activation or remain set for a
				// hidden main window. Only the foreground app owns physical input.
				if (!host.IsForegroundApp()) return false;
				auto window = static_cast<GLFWwindow*>(host.GetNativeWindow());
				if (window && keycode >= GLFW_KEY_SPACE && keycode <= GLFW_KEY_LAST
					&& glfwGetKey(window, keycode) == GLFW_PRESS)
					return true;

				if (Application::Get().GetWindow().IsFocused())
				{
					int vk = -1;
					if (keycode >= 65 && keycode <= 90) vk = keycode;
					else if (keycode >= 48 && keycode <= 57) vk = keycode;
					else if (keycode == 32) vk = VK_SPACE;
					else if (keycode == 256) vk = VK_ESCAPE;
					else if (keycode == 257) vk = VK_RETURN;
					else if (keycode == 258) vk = VK_TAB;
					if (vk >= 0 && (::GetAsyncKeyState(vk) & 0x8000))
						return true;
				}
			}
			return false;
		}
	}

	bool Input::IsKeyPressed(int keycode)
	{
		const bool pressed = QueryRawPhysicalKey(keycode);
		s_CurrentKeyStates[keycode] = pressed;
		return pressed;
	}

	bool Input::IsKeyJustPressed(int keycode)
	{
		const bool current = IsKeyPressed(keycode);
		const auto prevIt = s_PreviousKeyStates.find(keycode);
		const bool prev = (prevIt != s_PreviousKeyStates.end()) ? prevIt->second : false;
		return current && !prev;
	}

	bool Input::IsKeyJustReleased(int keycode)
	{
		const bool current = IsKeyPressed(keycode);
		const auto prevIt = s_PreviousKeyStates.find(keycode);
		const bool prev = (prevIt != s_PreviousKeyStates.end()) ? prevIt->second : false;
		return !current && prev;
	}

	void Input::SetSimulatedKeyState(int keycode, bool pressed)
	{
		if (pressed)
			s_SimulatedKeys[keycode] = true;
		else
			s_SimulatedKeys.erase(keycode);
		s_CurrentKeyStates[keycode] = pressed;
	}

	void Input::ClearSimulatedKeys()
	{
		s_SimulatedKeys.clear();
		s_CurrentKeyStates.clear();
		s_PreviousKeyStates.clear();
		s_CurrentMouseStates.fill(false);
		s_PreviousMouseStates.fill(false);
	}

	void Input::UpdateFrameInputState()
	{
		std::unordered_map<int, bool> nextPreviousKeys;
		for (const auto& kv : s_CurrentKeyStates)
		{
			if (kv.second)
				nextPreviousKeys[kv.first] = true;
		}
		if (Application::HasInstance())
		{
			if (auto* window = static_cast<GLFWwindow*>(Application::Get().GetWindow().GetNativeWindow()))
			{
				for (int key = GLFW_KEY_SPACE; key <= GLFW_KEY_LAST; ++key)
				{
					if (s_CurrentKeyStates.find(key) == s_CurrentKeyStates.end()
						&& glfwGetKey(window, key) == GLFW_PRESS)
					{
						nextPreviousKeys[key] = true;
					}
				}
				for (int button = 0; button <= GLFW_MOUSE_BUTTON_LAST; ++button)
				{
					s_PreviousMouseStates[button] = (glfwGetMouseButton(window, button) == GLFW_PRESS)
						|| s_CurrentMouseStates[button];
				}
			}
			else
			{
				s_PreviousMouseStates = s_CurrentMouseStates;
			}
		}
		else
		{
			s_PreviousMouseStates = s_CurrentMouseStates;
		}
		for (const auto& kv : s_SimulatedKeys)
		{
			if (kv.second)
				nextPreviousKeys[kv.first] = true;
		}
		s_PreviousKeyStates = std::move(nextPreviousKeys);
		s_CurrentKeyStates.clear();
		s_CurrentMouseStates.fill(false);
	}

	bool Input::IsMouseButtonPressed(int button)
	{
		if (button < 0 || button > GLFW_MOUSE_BUTTON_LAST || !Application::HasInstance())
			return false;
		auto window = static_cast<GLFWwindow*>(Application::Get().GetWindow().GetNativeWindow());
		const bool pressed = window && glfwGetMouseButton(window, button) == GLFW_PRESS;
		s_CurrentMouseStates[button] = pressed;
		return pressed;
	}

	bool Input::IsMouseButtonJustPressed(int button)
	{
		if (button < 0 || button > GLFW_MOUSE_BUTTON_LAST)
			return false;
		const bool current = IsMouseButtonPressed(button);
		return current && !s_PreviousMouseStates[button];
	}

	bool Input::IsMouseButtonJustReleased(int button)
	{
		if (button < 0 || button > GLFW_MOUSE_BUTTON_LAST)
			return false;
		const bool current = IsMouseButtonPressed(button);
		return !current && s_PreviousMouseStates[button];
	}
	std::pair<float, float> Input::GetMousePosition()
	{
		// A hidden host has no client area under the pointer. Avoid a
		// synchronous desktop query for another application's cursor.
		// Replay and WUI scripted positions are applied independently.
		if (!Application::HasInstance()) return {-1.f,-1.f};
		auto window = static_cast<GLFWwindow*>(Application::Get().GetWindow().GetNativeWindow());
		if (!window || glfwGetWindowAttrib(window, GLFW_VISIBLE) == GLFW_FALSE)
			return {-1.f,-1.f};
		double xpos, ypos;
		glfwGetCursorPos(window, &xpos, &ypos);
		return { (float)xpos,(float)ypos };
	}
	float Input::GetMouseX()
	{
		auto [x, y] = GetMousePosition();
		return x;
	}
	float Input::GetMouseY()
	{
		auto [x, y] = GetMousePosition();
		return y;
	}


	void Input::AccumulateScroll(float xOffset, float yOffset)
	{
		s_ScrollX += xOffset;
		s_ScrollY += yOffset;
	}

	std::pair<float, float> Input::GetScrollDelta()
	{
		return { s_ScrollX, s_ScrollY };
	}

	void Input::ResetScrollDelta()
	{
		s_ScrollX = 0.0f;
		s_ScrollY = 0.0f;
	}

	void Input::AccumulateMouseDelta(float dx, float dy)
	{
		s_MouseDeltaX += dx;
		s_MouseDeltaY += dy;
	}

	std::pair<float, float> Input::ConsumeMouseDelta()
	{
		const std::pair<float, float> delta { s_MouseDeltaX, s_MouseDeltaY };
		s_MouseDeltaX = 0.0f;
		s_MouseDeltaY = 0.0f;
		return delta;
	}
}
