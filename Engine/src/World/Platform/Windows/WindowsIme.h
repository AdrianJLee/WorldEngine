#pragma once

#include "World/Core/Export.h"
#include <string>
#include <vector>

#ifdef WLD_PLATFORM_WINDOWS
#include <array>
#include <cstdint>
#include <windows.h>
#endif

namespace World::Platform
{
	struct ImeState
	{
		std::wstring CompositionString;
		int CursorPosition = 0;
		std::vector<std::wstring> Candidates;
		bool Active = false;
	};

	class WLD_API WindowsIme
	{
	public:
#ifdef WLD_PLATFORM_WINDOWS
		static bool HandleMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam, ImeState& outState);
#endif
		static const ImeState& GetCurrentState();
#ifdef WLD_PLATFORM_WINDOWS
		static void SetImeEnabled(HWND hwnd, bool enabled);
		static bool IsImeEnabled(HWND hwnd);
		static void OnWindowDestroyed(HWND hwnd);
#endif
	};

#ifdef WLD_PLATFORM_WINDOWS
	// Internal to WorldRuntime. The binding distinguishes identical widget IDs
	// when a panel is rebound to a different document or selected entity.
	namespace ImeDetail
	{
		struct Caret
		{
			uint64_t Mount = 0;
			uint64_t Scope = 0;
			std::array<uint64_t, 3> Binding {};
			uint32_t Field = 0;
			RECT Bounds {};
		};

		void PublishCaret(const std::string& window, const Caret& caret);
		void ForgetCaret(uint64_t mount);
		void SyncFocus(HWND hwnd, const std::string& window, bool focused, bool requested);
		bool Composing(HWND hwnd);
	}
#endif
}
