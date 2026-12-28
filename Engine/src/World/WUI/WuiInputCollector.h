#pragma once

#include "World/Core/Export.h"

#include "World/WUI/WuiContext.h"

#include <unordered_set>

namespace World { class MouseButtonEvent; }

namespace World::Wui
{
	// Surround synchronous native message dispatch only. Ownership follows
	// the down edge on the receiving collector until release or cancellation.
	class WLD_API WuiScopedMouseInjection
	{
	public:
		WuiScopedMouseInjection();
		~WuiScopedMouseInjection();
		WuiScopedMouseInjection(const WuiScopedMouseInjection&) = delete;
		WuiScopedMouseInjection& operator=(const WuiScopedMouseInjection&) = delete;
	};

	class WLD_API WuiInputCollector
	{
	public:
		void SetMount(uint64_t mount);
		void OnKey(uint32_t keyCode, bool down, bool repeat);
		void OnChar(uint32_t codepoint);
		void OnMouseButton(int button, bool down);
		void OnMouseButton(const MouseButtonEvent& event, bool down);
		void CancelHeldButtons();
		void OnMouseMove(float x, float y);
		void OnMouseScroll(float dx, float dy);
		void ResetMouseState();
		void Reset();

		// Preview the same edges and Unicode input that BeginFrame will drain.
		void PeekFrame(WuiInputState& out, glm::vec2 viewport, float fps);
		void BeginFrame(WuiInputState& out, glm::vec2 viewport, float fps);
		void EndFrame();
		//
		void SyncButtonsWithSystem();

	private:
		friend struct WuiInputCollectorProbe;
		enum class PressSource : uint8_t { Pending, Physical, AwaitingRelease, Injected };
		void SyncButton(int button, bool hardwareDown, double now);
		void CancelButton(int button);
		void Append(WuiEventKind kind, uint32_t code = 0, glm::vec2 scroll = {});
		std::vector<WuiInputEvent> m_Events;
		uint64_t m_Mount = 0;
		static constexpr double kInjectedHoldTimeoutSeconds = 5.0;

		std::unordered_set<uint32_t> m_Down;
		bool m_SnapshotRead = false;
		bool m_PrevMouseDown[3] = { false, false, false };
		bool m_MouseDown[3] = { false, false, false };
		bool m_MouseClicked[3] = { false, false, false };
		bool m_MouseReleased[3] = { false, false, false };
		bool m_MouseDoubleClicked[3] = { false, false, false };
		PressSource m_PressSource[3] {};
		double m_PressTime[3] = { -1.0, -1.0, -1.0 };
		double m_LastClickTime[3] = { -1, -1, -1 };
		glm::vec2 m_LastClickPos[3] = {};
		glm::vec2 m_MousePos {};
		float m_Wheel = 0;
		std::vector<uint32_t> m_Chars;
		std::vector<uint32_t> m_Pressed;
		std::vector<uint32_t> m_Repeated;
	};
}
