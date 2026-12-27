#include "wldpch.h"
#include "World/WUI/WuiInputCollector.h"

#include "World/Core/KeyCodes.h"

#include <GLFW/glfw3.h>

namespace World::Wui
{
	namespace
	{
		bool IsSystemButtonDown(int button)
		{
			switch (button)
			{
				case 0: return (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
				case 1: return (GetAsyncKeyState(VK_RBUTTON) & 0x8000) != 0;
				default: return (GetAsyncKeyState(VK_MBUTTON) & 0x8000) != 0;
			}
		}
	}

	void WuiInputCollector::SyncButtonsWithSystem()
	{
		const double now = glfwGetTime();
		for (int button = 0; button < 3; ++button)
		{
			if (!m_MouseDown[button])
				continue;
			if (IsSystemButtonDown(button))
			{
				m_PressFromSystem[button] = true;
				continue;
			}
			if (m_PressFromSystem[button])
			{
				m_MouseDown[button] = false;
				m_MouseReleased[button] = true;
				m_PressFromSystem[button] = false;
				m_PressTime[button] = -1.0;
				continue;
			}
			if (m_PressTime[button] >= 0.0 && now - m_PressTime[button] < kInjectedHoldTimeoutSeconds)
				continue;
			m_MouseDown[button] = false;
			m_MouseReleased[button] = true;
			m_PressTime[button] = -1.0;
		}
	}

	namespace
	{
		bool Has(const std::unordered_set<uint32_t>& set, uint32_t key) { return set.find(key) != set.end(); }
	}

	void WuiInputCollector::OnKey(uint32_t keyCode, bool down, bool repeat)
	{
		if (keyCode == KeyCodes::KPEnter)
			keyCode = KeyCodes::Enter;
		if (down)
		{
			if (m_Down.insert(keyCode).second)
				m_Pressed.push_back(keyCode);
			else if (repeat)
				m_Repeated.push_back(keyCode);
		}
		else m_Down.erase(keyCode);
	}

	void WuiInputCollector::OnChar(uint32_t codepoint)
	{
		if (codepoint)
			m_Chars.push_back(codepoint);
	}

	void WuiInputCollector::OnMouseButton(int button, bool down)
	{
		if (button < 0 || button > 2)
			return;
		if (down != m_MouseDown[button])
		{
			if (down) m_MouseClicked[button] = true;
			else m_MouseReleased[button] = true;
		}
		m_MouseDown[button] = down;
		if (down)
		{
			m_PressFromSystem[button] = IsSystemButtonDown(button);
			m_PressTime[button] = glfwGetTime();
			const double now = glfwGetTime();
			const glm::vec2 delta = m_MousePos - m_LastClickPos[button];
			if (now - m_LastClickTime[button] < 0.35 && glm::dot(delta, delta) < 36.0f)
				m_MouseDoubleClicked[button] = true;
			m_LastClickTime[button] = now;
			m_LastClickPos[button] = m_MousePos;
		}
		else
		{
			m_PressFromSystem[button] = false;
			m_PressTime[button] = -1.0;
		}
	}

	void WuiInputCollector::OnMouseMove(float x, float y)
	{
		const float scale = UiScale() > 0.0f ? UiScale() : 1.0f;
		m_MousePos = { x / scale, y / scale };
	}

	void WuiInputCollector::OnMouseScroll(float dx, float dy)
	{
		m_Wheel += dy;
		(void)dx;
	}

	void WuiInputCollector::ResetMouseState()
	{
		for (int i = 0; i < 3; ++i)
		{
			m_MouseDown[i] = false;
			m_PrevMouseDown[i] = false;
			m_MouseClicked[i] = false;
			m_MouseReleased[i] = false;
			m_MouseDoubleClicked[i] = false;
			m_PressFromSystem[i] = false;
			m_PressTime[i] = -1.0;
		}
		m_Wheel = 0.0f;
	}

	void WuiInputCollector::Reset()
	{
		m_SnapshotRead = false;
		ResetMouseState();
		m_Down.clear();
		m_Pressed.clear();
		m_Repeated.clear();
		m_Chars.clear();
		for (double& time : m_LastClickTime)
			time = -1.0;
	}

	void WuiInputCollector::PeekFrame(WuiInputState& out, glm::vec2 viewport, float fps)
	{
		if (!m_SnapshotRead)
		{
			SyncButtonsWithSystem();
			m_SnapshotRead = true;
		}
		out.MousePos = m_MousePos;
		out.ViewportSize = viewport;
		out.FPS = fps;
		out.Wheel = m_Wheel;
		for (int i = 0; i < 3; ++i)
		{
			out.MouseDown[i] = m_MouseDown[i];
			out.MouseClicked[i] = m_MouseClicked[i] || (m_MouseDown[i] && !m_PrevMouseDown[i]);
			out.MouseReleased[i] = m_MouseReleased[i] || (!m_MouseDown[i] && m_PrevMouseDown[i]);
			out.MouseDoubleClicked[i] = m_MouseDoubleClicked[i];
		}
		out.KeyDown.assign(m_Down.begin(), m_Down.end());
		out.KeyPressed = m_Pressed;
		out.KeyRepeated = m_Repeated;
		out.TextInput = m_Chars;
		out.Ctrl = Has(m_Down, KeyCodes::LeftControl) || Has(m_Down, KeyCodes::RightControl);
		out.Shift = Has(m_Down, KeyCodes::LeftShift) || Has(m_Down, KeyCodes::RightShift);
		out.Alt = Has(m_Down, KeyCodes::LeftAlt) || Has(m_Down, KeyCodes::RightAlt);
		out.WantKeyboard = false;
	}

	void WuiInputCollector::BeginFrame(WuiInputState& out, glm::vec2 viewport, float fps)
	{
		PeekFrame(out, viewport, fps);
		for (int i = 0; i < 3; ++i)
		{
			m_MouseClicked[i] = false;
			m_MouseReleased[i] = false;
		}
		m_Pressed.clear();
		m_Repeated.clear();
	}

	void WuiInputCollector::EndFrame()
	{
		m_SnapshotRead = false;
		for (int i = 0; i < 3; ++i)
		{
			m_PrevMouseDown[i] = m_MouseDown[i];
			m_MouseDoubleClicked[i] = false;
		}
		m_Wheel = 0;
		m_Chars.clear();
	}
}
