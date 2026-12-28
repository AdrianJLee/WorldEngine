#include "wldpch.h"
#include "World/Platform/Windows/WindowsIme.h"

#ifdef WLD_PLATFORM_WINDOWS
#include <imm.h>
#include <unordered_map>
#endif

namespace World::Platform
{
	namespace
	{
		thread_local ImeState s_CurrentState;

#ifdef WLD_PLATFORM_WINDOWS
		struct WindowImeData
		{
			HIMC SavedHimc = nullptr;
			bool Enabled = true;
			ImeDetail::Caret Target;
		};

		// A thread can have several native hosts, but only its focus window
		// can own the active composition. Late messages must match that HWND.
		thread_local HWND s_ComposingWindow = nullptr;
		thread_local std::unordered_map<HWND, WindowImeData> s_WindowStates;
		thread_local std::unordered_map<std::string, ImeDetail::Caret> s_Carets;

		bool TraceIme()
		{
			static const bool trace = std::getenv("WLD_TRACE_IME") != nullptr;
			return trace;
		}

		void EndComposition(HWND hwnd)
		{
			if (s_ComposingWindow != hwnd) return;
			s_ComposingWindow = nullptr;
			s_CurrentState = {};
		}

		struct InputContext
		{
			HWND Window;
			HIMC Handle;
			explicit InputContext(HWND hwnd) : Window(hwnd), Handle(ImmGetContext(hwnd)) {}
			~InputContext() { if (Handle) ImmReleaseContext(Window, Handle); }
		};

		void PositionWindows(HWND hwnd, DWORD candidates = 1)
		{
			const auto found = s_WindowStates.find(hwnd);
			if (found == s_WindowStates.end() || !found->second.Enabled) return;
			const auto target = found->second.Target;
			const RECT bounds = target.Bounds;
			if (!target.Field || IsRectEmpty(&bounds)) return;
			InputContext context(hwnd);
			if (!context.Handle) return;
			COMPOSITIONFORM composition {};
			composition.dwStyle = CFS_POINT;
			composition.ptCurrentPos = { bounds.left, bounds.top };
			ImmSetCompositionWindow(context.Handle, &composition);
			for (DWORD index = 0; index < 4; ++index)
			{
				if (!(candidates & (1u << index))) continue;
				CANDIDATEFORM form {};
				form.dwIndex = index;
				form.dwStyle = CFS_EXCLUDE;
				form.ptCurrentPos = { bounds.left, bounds.bottom };
				form.rcArea = bounds;
				ImmSetCandidateWindow(context.Handle, &form);
			}
			if (TraceIme())
			{
				// Log geometry only. Never log the user's preedit or result text.
				COMPOSITIONFORM actual {};
				CANDIDATEFORM list {};
				const bool positioned = ImmGetCompositionWindow(context.Handle, &actual)
					&& actual.dwStyle == CFS_POINT && actual.ptCurrentPos.x == bounds.left
					&& actual.ptCurrentPos.y == bounds.top;
				const bool excluded = ImmGetCandidateWindow(context.Handle, 0, &list)
					&& list.dwStyle == CFS_EXCLUDE && EqualRect(&list.rcArea, &bounds);
				WLD_CORE_INFO("[wui-ime] caret field={0} x={1} y={2} h={3} composition={4} candidate={5}",
					target.Field, bounds.left, bounds.top, bounds.bottom - bounds.top, int(positioned), int(excluded));
			}
		}
#endif
	}

	const ImeState& WindowsIme::GetCurrentState()
	{
		return s_CurrentState;
	}

#ifdef WLD_PLATFORM_WINDOWS
	void ImeDetail::PublishCaret(const std::string& window, const Caret& caret)
	{
		s_Carets[window.empty() ? "main" : window] = caret;
	}

	void ImeDetail::ForgetCaret(uint64_t mount)
	{
		for (auto it = s_Carets.begin(); it != s_Carets.end(); )
			if (!mount || it->second.Mount == mount) it = s_Carets.erase(it);
			else ++it;
	}

	bool ImeDetail::Composing(HWND hwnd)
	{
		return s_ComposingWindow == hwnd && s_CurrentState.Active;
	}

	void ImeDetail::SyncFocus(HWND hwnd, const std::string& window, bool focused, bool requested)
	{
		const auto it = s_Carets.find(window);
		const bool hasCaret = it != s_Carets.end();
		if (!focused || (!hasCaret && !requested))
		{
			WindowsIme::SetImeEnabled(hwnd, false);
			return;
		}
		const Caret next = hasCaret ? it->second : Caret {};
		auto& data = s_WindowStates[hwnd];
		const auto& old = data.Target;
		const bool changed = old.Mount != next.Mount || old.Field != next.Field ||
			old.Scope != next.Scope || old.Binding != next.Binding;
		const bool reposition = changed || !data.Enabled || !EqualRect(&old.Bounds, &next.Bounds);
		// WUI can acquire focus before the first successful present. Receiving
		// that field's initial geometry must not cancel its first keystroke.
		if (changed && old.Field && Composing(hwnd))
			WindowsIme::SetImeEnabled(hwnd, false);
		data.Target = next;
		WindowsIme::SetImeEnabled(hwnd, true);
		if (reposition) PositionWindows(hwnd);
	}

	bool WindowsIme::HandleMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam, ImeState& outState)
	{
		switch (msg)
		{
		case WM_IME_STARTCOMPOSITION:
			s_ComposingWindow = hwnd;
			s_CurrentState = {};
			s_CurrentState.Active = true;
			PositionWindows(hwnd);
			if (TraceIme()) WLD_CORE_INFO("[wui-ime] start");
			break;
		case WM_IME_COMPOSITION:
		{
			// The default IME window owns preedit rendering and conversion.
			// Reading GCS_RESULTSTR into the edit buffer here would also insert
			// the WM_IME_CHAR result delivered to GLFW by the window procedure.
			if (TraceIme() && (lParam & GCS_RESULTSTR))
			{
				InputContext context(hwnd);
				if (context.Handle)
				{
					const LONG bytes = ImmGetCompositionStringW(context.Handle, GCS_RESULTSTR, nullptr, 0);
					if (bytes > 0) WLD_CORE_INFO("[wui-ime] result units={0}", bytes / sizeof(wchar_t));
				}
			}
			if (!lParam || (lParam & GCS_RESULTSTR)) EndComposition(hwnd);
			if (!(lParam & (GCS_COMPSTR | GCS_CURSORPOS))) break;
			InputContext context(hwnd);
			if (!context.Handle) break;
			if (s_ComposingWindow != hwnd)
			{
				s_ComposingWindow = hwnd;
				s_CurrentState = {};
			}
			s_CurrentState.Active = true;
			auto& text = s_CurrentState.CompositionString;
			if (lParam & GCS_COMPSTR)
			{
				const LONG bytes = ImmGetCompositionStringW(context.Handle, GCS_COMPSTR, nullptr, 0);
				text.clear();
				if (bytes > 0 && bytes % sizeof(wchar_t) == 0)
				{
					text.resize(bytes / sizeof(wchar_t));
					const LONG copied = ImmGetCompositionStringW(context.Handle, GCS_COMPSTR, text.data(), bytes);
					text.resize(copied > 0 && copied <= bytes ? copied / sizeof(wchar_t) : 0);
				}
			}
			if (lParam & GCS_CURSORPOS)
				s_CurrentState.CursorPosition = ImmGetCompositionStringW(context.Handle, GCS_CURSORPOS, nullptr, 0);
			s_CurrentState.CursorPosition = std::clamp(s_CurrentState.CursorPosition, 0, static_cast<int>(text.size()));
			if (TraceIme()) WLD_CORE_INFO("[wui-ime] preedit units={0}", text.size());
			if ((lParam & GCS_RESULTSTR) && text.empty()) EndComposition(hwnd);
			break;
		}
		case WM_IME_ENDCOMPOSITION:
			EndComposition(hwnd);
			break;
		case WM_IME_NOTIFY:
			if (wParam != IMN_OPENCANDIDATE) return false;
			PositionWindows(hwnd, static_cast<DWORD>(lParam));
			break;
		default:
			return false;
		}
		outState = s_CurrentState;
		return true;
	}

	void WindowsIme::SetImeEnabled(HWND hwnd, bool enabled)
	{
		if (!hwnd) return;
		auto& data = s_WindowStates[hwnd];
		if (data.Enabled == enabled) return;
		// Set the guard before IMM calls, which can synchronously re-enter
		// the window procedure. Never override the user's open/conversion mode.
		data.Enabled = enabled;
		if (!enabled)
		{
			data.Target = {};
			if (ImeDetail::Composing(hwnd))
			{
				EndComposition(hwnd);
				InputContext context(hwnd);
				if (context.Handle) ImmNotifyIME(context.Handle, NI_COMPOSITIONSTR, CPS_CANCEL, 0);
				if (TraceIme()) WLD_CORE_INFO("[wui-ime] cancel");
			}
			if (HIMC previous = ImmAssociateContext(hwnd, nullptr))
				data.SavedHimc = previous;
		}
		else if (data.SavedHimc)
			ImmAssociateContext(hwnd, data.SavedHimc);
		else
			ImmAssociateContextEx(hwnd, nullptr, IACE_DEFAULT);
	}

	bool WindowsIme::IsImeEnabled(HWND hwnd)
	{
		if (!hwnd) return false;
		const auto it = s_WindowStates.find(hwnd);
		if (it != s_WindowStates.end()) return it->second.Enabled;
		return InputContext(hwnd).Handle != nullptr;
	}

	void WindowsIme::OnWindowDestroyed(HWND hwnd)
	{
		if (!hwnd) return;
		EndComposition(hwnd);
		const auto it = s_WindowStates.find(hwnd);
		if (it == s_WindowStates.end()) return;
		if (!it->second.Enabled && it->second.SavedHimc)
			ImmAssociateContext(hwnd, it->second.SavedHimc);
		s_WindowStates.erase(it);
	}
#endif
}
