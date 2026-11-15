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
		ImeState s_CurrentState;

#ifdef WLD_PLATFORM_WINDOWS
		struct WindowImeData
		{
			HIMC SavedHimc = nullptr;
			bool Enabled = true;
		};

		static std::unordered_map<HWND, WindowImeData> s_WindowStates;
#endif
	}

	const ImeState& WindowsIme::GetCurrentState()
	{
		return s_CurrentState;
	}

#ifdef WLD_PLATFORM_WINDOWS
	bool WindowsIme::HandleMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam, ImeState& outState)
	{
		(void)wParam;
		switch (msg)
		{
		case WM_IME_STARTCOMPOSITION:
			s_CurrentState.Active = true;
			s_CurrentState.CompositionString.clear();
			outState = s_CurrentState;
			return true;

		case WM_IME_COMPOSITION:
		{
			HIMC himc = ImmGetContext(hwnd);
			if (himc)
			{
				if (lParam & GCS_COMPSTR)
				{
					LONG bytes = ImmGetCompositionStringW(himc, GCS_COMPSTR, nullptr, 0);
					if (bytes > 0)
					{
						s_CurrentState.CompositionString.resize(bytes / sizeof(wchar_t));
						ImmGetCompositionStringW(himc, GCS_COMPSTR, s_CurrentState.CompositionString.data(), bytes);
					}
					else
					{
						s_CurrentState.CompositionString.clear();
					}
				}
				if (lParam & GCS_CURSORPOS)
				{
					s_CurrentState.CursorPosition = ImmGetCompositionStringW(himc, GCS_CURSORPOS, nullptr, 0);
				}
				ImmReleaseContext(hwnd, himc);
			}
			outState = s_CurrentState;
			return true;
		}

		case WM_IME_ENDCOMPOSITION:
			s_CurrentState.Active = false;
			s_CurrentState.CompositionString.clear();
			outState = s_CurrentState;
			return true;
		}
		return false;
	}

	void WindowsIme::SetImeEnabled(HWND hwnd, bool enabled)
	{
		if (!hwnd)
			return;

		auto& data = s_WindowStates[hwnd];

		if (!enabled)
		{
			if (!data.Enabled)
			{
				HIMC current = ImmGetContext(hwnd);
				if (!current)
					return;
				ImmNotifyIME(current, NI_COMPOSITIONSTR, CPS_CANCEL, 0);
				ImmSetOpenStatus(current, FALSE);
				ImmReleaseContext(hwnd, current);
			}
			else
			{
				HIMC current = ImmGetContext(hwnd);
				if (current)
				{
					ImmNotifyIME(current, NI_COMPOSITIONSTR, CPS_CANCEL, 0);
					ImmSetOpenStatus(current, FALSE);
					ImmReleaseContext(hwnd, current);
				}
			}

			HIMC oldHimc = ImmAssociateContext(hwnd, nullptr);
			if (oldHimc)
			{
				data.SavedHimc = oldHimc;
			}
			data.Enabled = false;
		}
		else
		{
			if (data.Enabled)
			{
				HIMC current = ImmGetContext(hwnd);
				if (current)
				{
					ImmSetOpenStatus(current, TRUE);
					ImmReleaseContext(hwnd, current);
				}
				return;
			}

			if (data.SavedHimc)
			{
				ImmAssociateContext(hwnd, data.SavedHimc);
			}
			else
			{
				ImmAssociateContextEx(hwnd, nullptr, IACE_DEFAULT);
			}

			HIMC himc = ImmGetContext(hwnd);
			if (himc)
			{
				ImmSetOpenStatus(himc, TRUE);
				ImmReleaseContext(hwnd, himc);
			}
			data.Enabled = true;
		}
	}

	bool WindowsIme::IsImeEnabled(HWND hwnd)
	{
		if (!hwnd)
			return false;

		auto it = s_WindowStates.find(hwnd);
		if (it != s_WindowStates.end())
			return it->second.Enabled;

		HIMC current = ImmGetContext(hwnd);
		if (current)
		{
			ImmReleaseContext(hwnd, current);
			return true;
		}
		return false;
	}

	void WindowsIme::OnWindowDestroyed(HWND hwnd)
	{
		if (!hwnd)
			return;

		auto it = s_WindowStates.find(hwnd);
		if (it != s_WindowStates.end())
		{
			if (it->second.SavedHimc)
			{
				ImmAssociateContext(hwnd, it->second.SavedHimc);
			}
			s_WindowStates.erase(it);
		}
	}
#endif
}