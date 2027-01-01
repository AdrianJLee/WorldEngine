#include "wldpch.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "World/Core/Input.h"
#include "World/Core/Application.h"
#include "World/Platform/Windows/WindowsRawInput.h"
#include "World/WUI/WuiContext.h"

#include <GLFW/glfw3.h>
#include <array>
#include <unordered_map>

namespace World
{
	namespace
	{
		void* s_WorkspaceOwner = nullptr;
		Input::WindowResolver s_Resolver = nullptr;
		bool s_Keyboard = true, s_Pointer = true;
		float s_WorkspaceWheel = 0.0f, s_WorkspaceScale = 1.0f;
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

			if (auto* target = Input::InputWindow())
			{
				const auto& host = *target;
				// GLFW's cached focus bit can lag activation or remain set for a
				// hidden main window. Only the foreground app owns physical input.
				if (!host.IsForegroundApp()) return false;
				auto window = static_cast<GLFWwindow*>(host.GetNativeWindow());
				if (window && keycode >= GLFW_KEY_SPACE && keycode <= GLFW_KEY_LAST
					&& glfwGetKey(window, keycode) == GLFW_PRESS)
					return true;

				if (host.IsFocused())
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

	void Input::SetWorkspaceResolver(void* owner, WindowResolver resolver)
	{
		s_WorkspaceOwner = owner;
		s_Resolver = resolver;
		s_Keyboard = s_Pointer = !resolver;
		s_WorkspaceWheel = 0.0f;
		s_CurrentKeyStates.clear();
		s_PreviousKeyStates.clear();
		s_CurrentMouseStates.fill(false);
		s_PreviousMouseStates.fill(false);
		s_MouseDeltaX = s_MouseDeltaY = 0.0f;
		Platform::WindowsRawInput::ResetAccumulated();
	}

	void Input::SetWorkspaceInput(bool keyboard, bool pointer, float wheel, float scale)
	{
		if (s_Pointer != pointer)
		{
			s_CurrentMouseStates.fill(false);
			s_PreviousMouseStates.fill(false);
			s_MouseDeltaX = s_MouseDeltaY = 0.0f;
			Platform::WindowsRawInput::ResetAccumulated();
		}
		if (s_Keyboard != keyboard)
		{
			s_CurrentKeyStates.clear();
			s_PreviousKeyStates.clear();
		}
		s_Keyboard = keyboard;
		s_Pointer = pointer;
		s_WorkspaceWheel = pointer ? wheel : 0.0f;
		s_WorkspaceScale = scale > 0.0f ? scale : 1.0f;
	}

	Window* Input::InputWindow()
	{
		if (s_Resolver) return s_Resolver(s_WorkspaceOwner);
		return Application::HasInstance() ? &Application::Get().GetWindow() : nullptr;
	}

	bool Input::ReadWindowPointer(const Window& window, int button, float& x, float& y)
	{
		auto* native = static_cast<GLFWwindow*>(window.GetNativeWindow());
		if (!native || !window.IsFocused() || button < 0 || button > GLFW_MOUSE_BUTTON_LAST)
			return false;
		double px, py;
		glfwGetCursorPos(native, &px, &py);
		x = static_cast<float>(px);
		y = static_cast<float>(py);
		return glfwGetMouseButton(native, button) == GLFW_PRESS;
	}

	bool Input::AcceptsKeyboard() { return !s_Resolver || s_Keyboard; }
	bool Input::AcceptsPointer() { return !s_Resolver || s_Pointer; }
	float Input::InputScale() { return s_Resolver ? s_WorkspaceScale : Wui::UiScale(); }

	bool Input::IsKeyPressed(int keycode)
	{
		const bool pressed = AcceptsKeyboard() && QueryRawPhysicalKey(keycode);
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
		if (auto* target = InputWindow())
		{
			if (auto* window = static_cast<GLFWwindow*>(target->GetNativeWindow()))
			{
				for (int key = GLFW_KEY_SPACE; key <= GLFW_KEY_LAST; ++key)
				{
					if (AcceptsKeyboard() && s_CurrentKeyStates.find(key) == s_CurrentKeyStates.end()
						&& glfwGetKey(window, key) == GLFW_PRESS)
					{
						nextPreviousKeys[key] = true;
					}
				}
				for (int button = 0; button <= GLFW_MOUSE_BUTTON_LAST; ++button)
				{
					s_PreviousMouseStates[button] = (AcceptsPointer() && glfwGetMouseButton(window, button) == GLFW_PRESS)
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
		auto* target = InputWindow();
		auto window = target && AcceptsPointer() ? static_cast<GLFWwindow*>(target->GetNativeWindow()) : nullptr;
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
		auto* target = InputWindow();
		auto window = target && AcceptsPointer() ? static_cast<GLFWwindow*>(target->GetNativeWindow()) : nullptr;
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
		return s_Resolver ? std::make_pair(0.0f, s_WorkspaceWheel) : std::make_pair(s_ScrollX, s_ScrollY);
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
		const auto* target = InputWindow();
		const bool useMainDelta = !s_Resolver || (s_Pointer && target && target == &Application::Get().GetWindow());
		const std::pair<float, float> delta { useMainDelta ? s_MouseDeltaX : 0.0f, useMainDelta ? s_MouseDeltaY : 0.0f };
		s_MouseDeltaX = 0.0f;
		s_MouseDeltaY = 0.0f;
		return delta;
	}
}
