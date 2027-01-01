#include "wldpch.h"
#include "World/WUI/WuiInputCollector.h"

#include "World/Core/KeyCodes.h"
#include "World/Events/MouseEvent.h"

#include <GLFW/glfw3.h>

namespace World::Wui
{
	namespace
	{
		thread_local unsigned s_MouseInjectionDepth = 0;

		int ButtonKey(int button)
		{
			return button == 0 ? VK_LBUTTON : button == 1 ? VK_RBUTTON : VK_MBUTTON;
		}

		bool IsSystemButtonDown(int button)
		{
			// The window messages use logical buttons, GetAsyncKeyState uses physical ones.
			if (button < 2 && GetSystemMetrics(SM_SWAPBUTTON))
				button = 1 - button;
			return (GetAsyncKeyState(ButtonKey(button)) & 0x8000) != 0;
		}
	}

	WuiScopedMouseInjection::WuiScopedMouseInjection() { ++s_MouseInjectionDepth; }
	WuiScopedMouseInjection::~WuiScopedMouseInjection() { --s_MouseInjectionDepth; }

	void WuiInputCollector::SyncButtonsWithSystem()
	{
		const double now = glfwGetTime();
		for (int button = 0; button < 3; ++button)
			if (m_MouseDown[button])
			{
				const auto source = m_PressSource[button];
				const bool physical = source == PressSource::Physical || source == PressSource::AwaitingRelease;
				SyncButton(button, physical && IsSystemButtonDown(button), now);
			}
	}

	void WuiInputCollector::SyncButton(int button, bool hardwareDown, double now)
	{
		auto& source = m_PressSource[button];
		// Neither an injected gesture nor a posted message should be adopted
		// by a later physical click in another process.
		if (source == PressSource::Injected || source == PressSource::Pending)
		{
			if (now - m_PressTime[button] >= kInjectedHoldTimeoutSeconds)
				CancelButton(button);
			return;
		}
		if (hardwareDown)
		{
			source = PressSource::Physical;
			return;
		}
		// The hardware can be ahead of GLFW's queue. Keep the capture for
		// the next message pump so the actual up (and its position) wins.
		// PeekFrame and BeginFrame share a single poll per frame.
		if (source == PressSource::Physical)
		{
			source = PressSource::AwaitingRelease;
			return;
		}
		CancelButton(button);
	}

	void WuiInputCollector::CancelButton(int button)
	{
		Append(WuiEventKind::PointerCancel, button);
		m_MouseDown[button] = false;
		m_MouseReleased[button] = true;
		m_PressSource[button] = PressSource::Pending;
		m_PressTime[button] = -1.0;
		m_LastClickTime[button] = -1.0;
		m_MouseDoubleClicked[button] = false;
	}

	namespace
	{
		bool Has(const std::unordered_set<uint32_t>& set, uint32_t key) { return set.find(key) != set.end(); }
	}

	void WuiInputCollector::SetMount(uint64_t mount)
	{
		if (m_Mount == mount)
			return;
		Reset();
		m_Mount = mount;
	}

	void WuiInputCollector::Append(WuiEventKind kind, uint32_t code, glm::vec2 scroll)
	{
		m_Events.push_back({ m_Mount, m_MousePos, scroll, UiScale(), code, kind,
			Has(m_Down, KeyCodes::LeftControl) || Has(m_Down, KeyCodes::RightControl),
			Has(m_Down, KeyCodes::LeftShift) || Has(m_Down, KeyCodes::RightShift),
			Has(m_Down, KeyCodes::LeftAlt) || Has(m_Down, KeyCodes::RightAlt) });
	}

	void WuiInputCollector::OnKey(uint32_t keyCode, bool down, bool repeat)
	{
		if (keyCode == KeyCodes::KPEnter)
			keyCode = KeyCodes::Enter;
		if (down)
		{
			if (m_Down.insert(keyCode).second)
			{
				m_Pressed.push_back(keyCode);
				Append(WuiEventKind::KeyDown, keyCode);
			}
			else if (repeat)
			{
				m_Repeated.push_back(keyCode);
				Append(WuiEventKind::KeyRepeat, keyCode);
			}
		}
		else if (m_Down.erase(keyCode))
			Append(WuiEventKind::KeyUp, keyCode);
	}

	void WuiInputCollector::OnChar(uint32_t codepoint)
	{
		if (codepoint && codepoint <= 0x10ffff && (codepoint < 0xd800 || codepoint > 0xdfff))
		{
			m_Chars.push_back(codepoint);
			Append(WuiEventKind::Text, codepoint);
		}
	}

	void WuiInputCollector::OnMouseButton(const MouseButtonEvent& event, bool down)
	{
		if (const auto& position = event.GetPosition())
			m_MousePos = *position / (UiScale() > 0.0f ? UiScale() : 1.0f);
		OnMouseButton(event.GetMouseButton(), down);
	}

	void WuiInputCollector::CancelHeldButtons()
	{
		// Leave completed clicks in this batch intact when a window loses focus.
		for (int button = 0; button < 3; ++button)
			if (m_MouseDown[button]) CancelButton(button);
	}

	void WuiInputCollector::OnMouseButton(int button, bool down)
	{
		if (button < 0 || button > 2)
			return;
		if (down && m_PressSource[button] == PressSource::AwaitingRelease)
			CancelButton(button);
		const bool changed = down != m_MouseDown[button];
		if (changed)
		{
			Append(down ? WuiEventKind::PointerDown : WuiEventKind::PointerUp, button);
			if (down) m_MouseClicked[button] = true;
			else m_MouseReleased[button] = true;
		}
		m_MouseDown[button] = down;
		if (down)
		{
			// Classify once using this thread's dequeued button state. An
			// asynchronous hardware query here can belong to a different window.
			m_PressSource[button] = s_MouseInjectionDepth ? PressSource::Injected :
				((GetKeyState(ButtonKey(button)) & 0x8000) ? PressSource::Physical : PressSource::Pending);
			// Ctrl can already be held when this click activates the window. Use
			// the dequeued message's key state only for the physical down edge.
			// Do not invent a key-down in this collector or affect replay input.
			if (changed && m_PressSource[button] == PressSource::Physical && (GetKeyState(VK_CONTROL) & 0x8000))
				m_Events.back().Ctrl = true;
			const double now = glfwGetTime();
			m_PressTime[button] = now;
			const glm::vec2 delta = m_MousePos - m_LastClickPos[button];
			if (now - m_LastClickTime[button] < 0.35 && glm::dot(delta, delta) < 36.0f)
				m_MouseDoubleClicked[button] = true;
			m_LastClickTime[button] = now;
			m_LastClickPos[button] = m_MousePos;
		}
		else
		{
			m_PressSource[button] = PressSource::Pending;
			m_PressTime[button] = -1.0;
		}
	}

	void WuiInputCollector::OnMouseMove(float x, float y)
	{
		const float scale = UiScale() > 0.0f ? UiScale() : 1.0f;
		m_MousePos = { x / scale, y / scale };
		Append(WuiEventKind::PointerMove);
	}

	void WuiInputCollector::OnMouseScroll(float dx, float dy)
	{
		m_Wheel += dy;
		Append(WuiEventKind::Wheel, 0, { dx, dy });
	}

	void WuiInputCollector::ResetMouseState()
	{
		m_Events.erase(std::remove_if(m_Events.begin(), m_Events.end(),
			[](const auto& event) { return event.Kind <= WuiEventKind::Wheel; }), m_Events.end());
		for (int i = 0; i < 3; ++i)
		{
			if (m_MouseDown[i])
				Append(WuiEventKind::PointerCancel, i);
			m_MouseDown[i] = false;
			m_PrevMouseDown[i] = false;
			m_MouseClicked[i] = false;
			m_MouseReleased[i] = false;
			m_MouseDoubleClicked[i] = false;
			m_PressSource[i] = PressSource::Pending;
			m_PressTime[i] = -1.0;
		}
		m_Wheel = 0.0f;
	}

	void WuiInputCollector::Reset()
	{
		m_SnapshotRead = false;
		ResetMouseState();
		m_Events.clear();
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
		out.Events = m_Events;
		out.SourceMount = m_Mount;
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
		m_Events.clear();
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
