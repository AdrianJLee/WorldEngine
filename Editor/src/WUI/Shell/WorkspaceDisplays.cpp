#include "wldpch.h"
#include "WUI/Shell/WorkspaceDisplays.h"

#include "World/Core/Window.h"
#include "World/WUI/WuiContext.h"

#include <ShellScalingApi.h>
#include <filesystem>
#include <set>
#include <tuple>

#pragma comment(lib, "Shcore.lib")

namespace World
{
	namespace
	{
		using namespace EditorShellDetail::WindowPlacement;

		WuiRect PhysicalRect(const RECT& rect)
		{
			return { static_cast<float>(rect.left), static_cast<float>(rect.top),
				static_cast<float>(rect.right - rect.left), static_cast<float>(rect.bottom - rect.top) };
		}

		unsigned EffectiveDpi(HMONITOR monitor)
		{
			UINT x = 96, y = 96;
			return monitor && SUCCEEDED(GetDpiForMonitor(monitor, MDT_EFFECTIVE_DPI, &x, &y)) &&
				x >= 48 && x <= 960 ? x : 96;
		}

		std::string DevicePath(const wchar_t* source)
		{
			std::string path;
			DISPLAY_DEVICEW device {};
			device.cb = sizeof(device);
			for (DWORD i = 0; EnumDisplayDevicesW(source, i, &device, EDD_GET_DEVICE_INTERFACE_NAME); ++i)
			{
				if (!(device.StateFlags & DISPLAY_DEVICE_ACTIVE)) continue;
				// A clone group has no unique target. Never fall back to its
				// ordinal, friendly model name, connector position or resolution.
				if (!path.empty() || !device.DeviceID[0]) return {};
				path = std::filesystem::path(device.DeviceID).u8string();
			}
			return path;
		}

		BOOL CALLBACK CollectMonitors(HMONITOR monitor, HDC, LPRECT, LPARAM data)
		{
			MONITORINFOEXW info {};
			info.cbSize = sizeof(info);
			if (!GetMonitorInfoW(monitor, &info)) return FALSE;
			const auto work = PhysicalRect(info.rcWork);
			if (work.W <= 0 || work.H <= 0) return FALSE;
			reinterpret_cast<Desktop*>(data)->push_back({ DevicePath(info.szDevice), work, EffectiveDpi(monitor) });
			return TRUE;
		}

		// System drags can run a modal message loop spanning an entire topology
		// change. Track the native completion even if no UI frame ran in between.
		// The hook is restricted to this process's UI thread and owns no HWND.
		thread_local std::set<HWND> s_Moved;

		void CALLBACK OnMoveEnd(HWINEVENTHOOK, DWORD, HWND hwnd, LONG object, LONG, DWORD, DWORD)
		{
			if (hwnd && object == OBJID_WINDOW) s_Moved.insert(hwnd);
		}

		struct MoveTracker
		{
			HWINEVENTHOOK Hook = SetWinEventHook(EVENT_SYSTEM_MOVESIZEEND, EVENT_SYSTEM_MOVESIZEEND,
				nullptr, OnMoveEnd, GetCurrentProcessId(), GetCurrentThreadId(), WINEVENT_OUTOFCONTEXT);
			~MoveTracker() { if (Hook) UnhookWinEvent(Hook); }
		};

		bool ReadNativePosition(HWND hwnd, const Desktop& desktop, Position& position)
		{
			MONITORINFO info {};
			info.cbSize = sizeof(info);
			if (!GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &info)) return false;
			const auto work = PhysicalRect(info.rcWork);
			const auto screen = std::find_if(desktop.begin(), desktop.end(),
				[&](const Display& display) { return Same(display.Work, work); });
			if (screen == desktop.end()) return false; // desktop changed during enumeration
			RECT rect {};
			const bool maximized = IsZoomed(hwnd) != FALSE;
			if (maximized)
			{
				WINDOWPLACEMENT state {};
				state.length = sizeof(state);
				if (!GetWindowPlacement(hwnd, &state)) return false;
				rect = state.rcNormalPosition;
				if (!(GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_TOOLWINDOW))
					OffsetRect(&rect, info.rcWork.left - info.rcMonitor.left, info.rcWork.top - info.rcMonitor.top);
			}
			else if (!GetWindowRect(hwnd, &rect)) return false;
			position = { *screen, PhysicalRect(rect), maximized };
			return position.Normal.W > 0 && position.Normal.H > 0;
		}

		bool MoveWithoutActivation(HWND hwnd, const Position& target)
		{
			const auto place = [hwnd](const WuiRect& rect, UINT flags) {
				return SetWindowPos(hwnd, nullptr, static_cast<int>(rect.X), static_cast<int>(rect.Y),
					static_cast<int>(rect.W), static_cast<int>(rect.H),
					flags | SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOOWNERZORDER) != FALSE;
			};
			// Restoring a normal rectangle first lets Windows remember the right
			// unzoom bounds after a monitor switch. Never show a hidden test host.
			if (IsZoomed(hwnd))
			{
				if (!IsWindowVisible(hwnd)) return false;
				ShowWindow(hwnd, SW_SHOWNOACTIVATE);
				if (IsZoomed(hwnd)) return false;
			}
			if (!place(target.Normal, 0)) return false;
			if (!target.Maximized || !IsWindowVisible(hwnd)) return true;
			// SW_SHOWMAXIMIZED activates the window. Our frameless hosts cover
			// exactly rcWork; update the zoom state and frame without raising it.
			const auto style = GetWindowLongPtrW(hwnd, GWL_STYLE);
			if (!SetWindowLongPtrW(hwnd, GWL_STYLE, style | WS_MAXIMIZE)) return false;
			if (place(target.Screen.Work, SWP_FRAMECHANGED)) return true;
			SetWindowLongPtrW(hwnd, GWL_STYLE, style);
			place(target.Normal, SWP_FRAMECHANGED);
			return false;
		}
	}

	Wui::WuiRect WorkspaceDisplays::FitToDesktop(Wui::WuiRect rect, float userScale)
	{
		using namespace EditorShellDetail::WindowPlacement;
		rect = Sanitize(rect, userScale);
		const RECT bounds { static_cast<LONG>(rect.X), static_cast<LONG>(rect.Y),
			static_cast<LONG>(rect.X + rect.W), static_cast<LONG>(rect.Y + rect.H) };
		const auto monitor = MonitorFromRect(&bounds, MONITOR_DEFAULTTONEAREST);
		MONITORINFO info {};
		info.cbSize = sizeof(info);
		if (!GetMonitorInfoW(monitor, &info) &&
			!SystemParametersInfoW(SPI_GETWORKAREA, 0, &info.rcWork, 0)) return rect;
		return Fit(rect, PhysicalRect(info.rcWork), userScale * EffectiveDpi(monitor) / 96.0f);
	}

	bool WorkspaceDisplays::Sync(const std::vector<Target>& targets, Mode mode)
	{
		using namespace EditorShellDetail::WindowPlacement;
		static thread_local MoveTracker tracker;
		// A rendering scope may currently belong to a different display.
		const float userScale = Wui::WindowUiScale(nullptr);
		Desktop desktop;
		if (!EnumDisplayMonitors(nullptr, nullptr, CollectMonitors, reinterpret_cast<LPARAM>(&desktop)) ||
			desktop.empty()) return false;
		std::sort(desktop.begin(), desktop.end(), [](const auto& a, const auto& b) {
			return std::tie(a.Id, a.Work.X, a.Work.Y) < std::tie(b.Id, b.Work.X, b.Work.Y);
		});

		bool dirty = false;
		// Retire only previously mounted windows. Unanswered startup prompts
		// have records but no HWND yet; restoring display positions cannot open them.
		for (auto it = m_Mounts.begin(); it != m_Mounts.end(); )
		{
			const auto live = std::find_if(targets.begin(), targets.end(),
				[&](const Target& target) { return target.Key == it->first; });
			if (live == targets.end())
			{
				if (it->first != "main") dirty = m_Records.erase(it->first) != 0 || dirty;
				it = m_Mounts.erase(it);
			}
			else ++it;
		}
		for (const auto& target : targets)
		{
			if (!target.Native || target.Key.empty()) continue;
			const auto hwnd = static_cast<HWND>(target.Native->GetPlatformWindowHandle());
			if (!hwnd) continue;
			auto& mount = m_Mounts[target.Key];
			const auto* saved = Find(target.Key);
			if (target.Native->IsMinimized() || target.Native->IsFullscreen() || IsIconic(hwnd))
			{
				// Even if the exact same desktop returns before the window does,
				// the OS may have changed its normal rectangle in the meantime.
				if (mount.Screens != desktop) mount.Screens.clear();
				if (mode == Mode::Restore && saved && UniqueDisplay(desktop, saved->Home.Screen.Id))
				{
					mount.RestoreOnResume = true;
					dirty = true;
				}
				continue;
			}
			Position observed;
			if (!ReadNativePosition(hwnd, desktop, observed)) continue;
			const bool fresh = mount.Handle != hwnd || mount.Generation != target.Generation;
			const bool changed = mount.Screens != desktop;
			// A save during startup or WM_DISPLAYCHANGE must never overwrite an
			// unapplied record with a default or OS-selected temporary rectangle.
			if (mode == Mode::Capture && saved && (fresh || changed || mount.RestoreOnResume)) continue;
			Memory next = saved ? *saved : Memory {};
			const Observation event { fresh, changed, s_Moved.erase(hwnd) != 0,
				mode == Mode::Restore || mount.RestoreOnResume };
			const auto desired = Resolve(next, observed, desktop, event, userScale);
			const bool move = !Same(desired.Normal, observed.Normal) || desired.Maximized != observed.Maximized ||
				(desired.Maximized && !Same(desired.Screen.Work, observed.Screen.Work));
			if (move)
			{
				if (mode == Mode::Capture || !MoveWithoutActivation(hwnd, desired) ||
					!ReadNativePosition(hwnd, desktop, observed)) continue;
				dirty = true;
			}
			next.Current = observed;
			if (!saved || !(next == *saved))
			{
				Remember(target.Key, std::move(next));
				dirty = true;
			}
			if (fresh || changed || mount.RestoreOnResume) mount = { hwnd, target.Generation, desktop };
		}
		if (mode != Mode::Capture) s_Moved.clear();
		return dirty;
	}
}
