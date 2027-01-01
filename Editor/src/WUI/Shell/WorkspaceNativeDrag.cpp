#include "wldpch.h"
#include "WUI/Shell/WorkspaceNativeDrag.h"

#include "World/Core/Window.h"
#include "World/WUI/WuiWidgets.h"

#include <CommCtrl.h>
#include <dwmapi.h>

#include <algorithm>
#include <cmath>

#pragma comment(lib, "Comctl32.lib")
#pragma comment(lib, "Dwmapi.lib")

namespace World
{
	namespace
	{
		constexpr UINT MoveFlags = SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOOWNERZORDER;
		constexpr wchar_t HintClass[] = L"WorldEngine.WorkspaceDragHint";

		LONG Pixels(float value, float scale)
		{
			return std::lround(value * scale);
		}

		COLORREF Color(const Wui::WuiColor& color)
		{
			return RGB(Pixels(color.R, 255), Pixels(color.G, 255), Pixels(color.B, 255));
		}

		struct Destination
		{
			const WorkspaceNativeStrip* Strip = nullptr;
			const std::string* Anchor = nullptr;
			bool After = false;
			LONG Seam = 0;
			RECT Band {};
			float Scale = 1;

			bool Matches(const Destination& other) const
			{
				return Strip && Strip == other.Strip && Anchor == other.Anchor && After == other.After &&
					Seam == other.Seam && EqualRect(&Band, &other.Band) && Scale == other.Scale;
			}
		};

		// The editor cannot submit another frame while tracking a caption.
		// A single non-activating, click-through native popup shows the seam
		// above the moving source and the localized hint outside the tab row.
		class DragHint
		{
		public:
			explicit DragHint(const std::string& text)
			{
				const int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.c_str(), -1, nullptr, 0);
				if (n > 1)
				{
					m_Text.resize(n);
					MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.c_str(), -1, m_Text.data(), n);
					m_Text.pop_back();
				}
			}

			~DragHint()
			{
				if (m_Window) DestroyWindow(m_Window);
				if (m_Font) DeleteObject(m_Font);
			}

			HWND Handle() const { return m_Window; }
			void Hide()
			{
				if (m_Window && IsWindowVisible(m_Window)) ShowWindow(m_Window, SW_HIDE);
				m_Painted = false;
			}

			bool Visible() const
			{
				RECT bounds {};
				return m_Painted && IsWindowVisible(m_Window) && GetWindowRect(m_Window, &bounds) &&
					EqualRect(&bounds, &m_Bounds);
			}

			bool Show(const Destination& dest)
			{
				if (!Create() || m_Text.empty()) return false;
				const auto& theme = Wui::CurrentTheme();
				const auto px = [&](float value) { return std::max(1L, Pixels(value, dest.Scale)); };
				if (!m_Font || m_Scale != dest.Scale)
				{
					if (m_Font) DeleteObject(m_Font);
					m_Scale = dest.Scale;
					m_Font = CreateFontW(-px(theme.FontSizeBody), 0, 0, 0, FW_MEDIUM, FALSE, FALSE, FALSE,
						DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY,
						DEFAULT_PITCH, L"Segoe UI");
					if (!m_Font) return false;
				}

				SIZE text {};
				const HDC dc = GetDC(m_Window);
				if (!dc) return false;
				const auto old = SelectObject(dc, m_Font);
				const bool measured = GetTextExtentPoint32W(dc, m_Text.c_str(), static_cast<int>(m_Text.size()), &text) != FALSE;
				SelectObject(dc, old);
				ReleaseDC(m_Window, dc);
				MONITORINFO monitor { sizeof(monitor) };
				if (!measured || !GetMonitorInfoW(MonitorFromPoint({ dest.Seam, dest.Band.top },
					MONITOR_DEFAULTTONEAREST), &monitor)) return false;
				const auto& work = monitor.rcWork;
				const LONG gap = px(theme.PadSmall);
				const LONG width = std::min(text.cx + 2 * px(theme.Pad), work.right - work.left);
				const LONG height = std::max(text.cy + 2 * gap, px(theme.ControlHeight));
				if (width < text.cx || height > work.bottom - work.top) return false;
				const LONG x = std::clamp(dest.Seam - width / 2, work.left, work.right - width);
				const LONG y = dest.Band.bottom + gap + height > work.bottom ?
					dest.Band.top - gap - height : dest.Band.bottom + gap;
				const RECT label { x, y, x + width, y + height };
				const LONG line = px(theme.PadSmall);
				const LONG left = std::clamp(dest.Seam - line / 2, dest.Band.left,
					std::max(dest.Band.left, dest.Band.right - line));
				const RECT seam { left, dest.Band.top, left + line, dest.Band.bottom };
				RECT bounds {};
				UnionRect(&bounds, &seam, &label);
				m_Label = label;
				OffsetRect(&m_Label, -bounds.left, -bounds.top);
				const auto shape = CreateRectRgnIndirect(&m_Label);
				const auto marker = CreateRectRgn(seam.left - bounds.left, seam.top - bounds.top,
					seam.right - bounds.left, seam.bottom - bounds.top);
				const bool combined = shape && marker && CombineRgn(shape, shape, marker, RGN_OR) != ERROR;
				if (marker) DeleteObject(marker);
				return Present(bounds, shape, combined, static_cast<BYTE>(Pixels(theme.PanelBg.A, 255)));
			}

			bool ShowSnap(const RECT& bounds)
			{
				if (!Create()) return false;
				m_Label = {};
				return Present(bounds, CreateRectRgn(0, 0, bounds.right - bounds.left, bounds.bottom - bounds.top),
					true, static_cast<BYTE>(Pixels(Wui::CurrentTheme().Selection.A, 255)));
			}

		private:
			bool Create()
			{
				if (m_Window) return IsWindow(m_Window) != FALSE;
				const auto module = GetModuleHandleW(nullptr);
				static const ATOM registered = [module] {
					WNDCLASSW wc {};
					wc.hInstance = module;
					wc.lpszClassName = HintClass;
					wc.lpfnWndProc = Proc;
					return RegisterClassW(&wc);
				}();
				if (!registered) return false;
				m_Window = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT | WS_EX_LAYERED,
					HintClass, m_Text.c_str(), WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, module, this);
				return m_Window != nullptr;
			}

			bool Present(const RECT& bounds, HRGN shape, bool valid, BYTE opacity)
			{
				m_Painted = false;
				if (!valid || !shape || !SetWindowRgn(m_Window, shape, FALSE))
				{
					if (shape) DeleteObject(shape);
					return false;
				}
				// Successful SetWindowRgn transfers ownership to the system.
				m_Bounds = bounds;
				return SetLayeredWindowAttributes(m_Window, 0, opacity, LWA_ALPHA) &&
					SetWindowPos(m_Window, HWND_TOPMOST, bounds.left, bounds.top, bounds.right - bounds.left,
						bounds.bottom - bounds.top, SWP_NOACTIVATE | SWP_SHOWWINDOW | SWP_NOOWNERZORDER) &&
					RedrawWindow(m_Window, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW) && Visible();
			}

			static LRESULT CALLBACK Proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
			{
				if (msg == WM_NCCREATE)
					SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(
						reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams));
				if (msg == WM_NCHITTEST) return HTTRANSPARENT;
				if (msg == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
				if (msg == WM_ERASEBKGND) return 1;
				auto* self = reinterpret_cast<DragHint*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
				if ((msg == WM_PAINT || msg == WM_PRINTCLIENT) && self)
				{
					PAINTSTRUCT ps {};
					const HDC dc = msg == WM_PAINT ? BeginPaint(hwnd, &ps) : reinterpret_cast<HDC>(wp);
					bool painted = false;
					if (dc)
					{
						const int saved = SaveDC(dc);
						if (msg == WM_PRINTCLIENT && saved)
						{
							const auto shape = CreateRectRgn(0, 0, 0, 0);
							if (shape && GetWindowRgn(hwnd, shape) != ERROR) ExtSelectClipRgn(dc, shape, RGN_AND);
							if (shape) DeleteObject(shape);
						}
						const auto& theme = Wui::CurrentTheme();
						RECT client {};
						GetClientRect(hwnd, &client);
						const auto brush = static_cast<HBRUSH>(GetStockObject(DC_BRUSH));
						SetDCBrushColor(dc, Color(theme.Accent));
						painted = FillRect(dc, &client, brush) != 0;
						if (!IsRectEmpty(&self->m_Label))
						{
							auto label = self->m_Label;
							InflateRect(&label, -1, -1);
							SetDCBrushColor(dc, Color(theme.PanelBg));
							SelectObject(dc, self->m_Font);
							SetBkMode(dc, TRANSPARENT);
							SetTextColor(dc, Color(theme.Text));
							painted = painted && FillRect(dc, &label, brush) &&
								DrawTextW(dc, self->m_Text.c_str(), -1, &label,
									DT_CENTER | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
						}
						if (saved) RestoreDC(dc, saved);
					}
					// Rendering into a print DC is never evidence of an on-screen preview.
					if (msg == WM_PAINT)
					{
						self->m_Painted = painted;
						EndPaint(hwnd, &ps);
					}
					return 0;
				}
				return DefWindowProcW(hwnd, msg, wp, lp);
			}

			HWND m_Window = nullptr;
			HFONT m_Font = nullptr;
			float m_Scale = 0;
			std::wstring m_Text;
			RECT m_Bounds {}, m_Label {};
			bool m_Painted = false;
		};

		// WindowFromPoint would always return the moving window. Walk the
		// actual desktop z order, stopping even on an unrelated application.
		HWND FirstWindowAt(POINT point, HWND source, HWND hint)
		{
			struct Query { POINT Point; HWND Source, Hint, Found; } query { point, source, hint, nullptr };
			EnumDesktopWindows(GetThreadDesktop(GetCurrentThreadId()), [](HWND hwnd, LPARAM data) -> BOOL {
				auto& q = *reinterpret_cast<Query*>(data);
				RECT rect {};
				if (hwnd == q.Source || hwnd == q.Hint || !IsWindowVisible(hwnd) || IsIconic(hwnd) ||
					!GetWindowRect(hwnd, &rect) || !PtInRect(&rect, q.Point)) return TRUE;
				DWORD cloaked = 0;
				if (SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked)
					return TRUE;
				const auto region = CreateRectRgn(0, 0, 0, 0);
				if (region)
				{
					const bool outside = GetWindowRgn(hwnd, region) != ERROR &&
						!PtInRegion(region, q.Point.x - rect.left, q.Point.y - rect.top);
					DeleteObject(region);
					if (outside) return TRUE;
				}
				q.Found = hwnd;
				return FALSE;
			}, reinterpret_cast<LPARAM>(&query));
			return query.Found;
		}

		Destination Locate(const WorkspaceNativeStrip& strip, POINT point)
		{
			const auto hwnd = static_cast<HWND>(strip.Handle);
			RECT client {};
			POINT origin {};
			if (!IsWindowEnabled(hwnd) || !GetClientRect(hwnd, &client) || !ClientToScreen(hwnd, &origin) ||
				SendMessageW(hwnd, WM_NCHITTEST, 0, MAKELPARAM(point.x, point.y)) != HTCLIENT) return {};
			const float scale = Wui::WindowUiScale(hwnd);
			const auto& r = strip.Rect;
			if (!(scale > 0 && r.W > 0 && r.H > 0)) return {};
			RECT band { Pixels(r.X, scale), Pixels(r.Y, scale), Pixels(r.X + r.W, scale), Pixels(r.Y + r.H, scale) };
			if (!IntersectRect(&band, &band, &client)) return {};
			OffsetRect(&band, origin.x, origin.y);
			MONITORINFO info { sizeof(info) };
			if (!GetMonitorInfoW(MonitorFromPoint(point, MONITOR_DEFAULTTONULL), &info) ||
				!IntersectRect(&band, &band, &info.rcMonitor)) return {};
			if (!PtInRect(&band, point)) return {};
			Destination hit { &strip, nullptr, false, band.left, band, scale };
			for (const auto& [page, tab] : strip.Tabs)
			{
				if (page.empty() || tab.W <= 0 || tab.H <= 0) continue;
				const LONG left = std::max(band.left, origin.x + Pixels(tab.X, scale));
				const LONG right = std::min(band.right, origin.x + Pixels(tab.X + tab.W, scale));
				if (right <= left) continue;
				hit.Anchor = &page;
				hit.After = point.x >= left + (right - left) / 2;
				hit.Seam = hit.After ? right : left;
				if (point.x < right) break;
			}
			return hit;
		}

		enum class Snap { None, Tile, Maximize };

		Snap SnapAt(POINT point, RECT& requested)
		{
			MONITORINFO info { sizeof(info) };
			if (!GetMonitorInfoW(MonitorFromPoint(point, MONITOR_DEFAULTTONULL), &info)) return Snap::None;
			const auto& work = info.rcWork;
			const auto& screen = info.rcMonitor;
			const LONG edge = std::max(1, GetSystemMetrics(SM_CXDRAG) / 2);
			const bool left = point.x < screen.left + edge;
			const bool right = point.x >= screen.right - edge;
			const bool top = point.y < screen.top + edge;
			const bool bottom = point.y >= screen.bottom - edge;
			requested = work;
			if (!left && !right) return top ? Snap::Maximize : Snap::None;
			if (left) requested.right = (work.left + work.right) / 2;
			else requested.left = (work.left + work.right) / 2;
			if (top) requested.bottom = (work.top + work.bottom) / 2;
			if (bottom) requested.top = (work.top + work.bottom) / 2;
			return Snap::Tile;
		}

		class CaptionDrag
		{
		public:
			CaptionDrag(HWND source, const std::vector<WorkspaceNativeStrip>& targets, const std::string& text)
				: m_Source(source), m_Targets(targets), m_Hint(text) {}

			~CaptionDrag()
			{
				m_Hint.Hide();
				if (!m_Watching) return;
				for (auto& strip : m_Targets)
					if (strip.Handle) RemoveWindowSubclass(static_cast<HWND>(strip.Handle), Watch, Id());
				RemoveWindowSubclass(m_Source, Watch, Id());
				if (GetCapture() == m_Source)
				{
					// Clear GLFW's cached press on Escape. This synchronous repair
					// can never pass the queued-release test in Run.
					if (!m_Released)
					{
						auto local = m_Point;
						ScreenToClient(m_Source, &local);
						SendMessageW(m_Source, WM_LBUTTONUP, 0, MAKELPARAM(local.x, local.y));
					}
					if (GetCapture() == m_Source) ReleaseCapture();
				}
				if (m_Moved && IsWindow(m_Source))
				{
					SendMessageW(m_Source, WM_EXITSIZEMOVE, 0, 0);
					if (!m_DesktopChanged)
						NotifyWinEvent(EVENT_SYSTEM_MOVESIZEEND, m_Source, OBJID_WINDOW, CHILDID_SELF);
				}
			}

			WorkspaceNativeDrop Run(glm::vec2 press)
			{
				m_Original.length = sizeof(m_Original);
				if (!m_Source || GetActiveWindow() != m_Source || !IsWindowVisible(m_Source) || IsIconic(m_Source) ||
					(GetCapture() && GetCapture() != m_Source) ||
					!GetWindowPlacement(m_Source, &m_Original) || !GetWindowRect(m_Source, &m_Start)) return {};
				POINT cursor {};
				const bool readable = GetCursorPos(&cursor) != FALSE;
				if (press.x >= 0 && press.y >= 0)
				{
					m_Press = { std::lround(press.x), std::lround(press.y) };
					if (!ClientToScreen(m_Source, &m_Press)) return {};
				}
				else if (readable) m_Press = cursor;
				else return {};
				m_Point = m_Press;
				m_Dpi = GetDpiForWindow(m_Source);
				if (!m_Dpi || !SetWindowSubclass(m_Source, Watch, Id(), 0)) return {};
				m_Watching = true;
				for (auto& strip : m_Targets)
				{
					const auto hwnd = static_cast<HWND>(strip.Handle);
					if (!hwnd || hwnd == m_Source || strip.Key.empty() ||
						GetWindowThreadProcessId(hwnd, nullptr) != GetCurrentThreadId() ||
						!SetWindowSubclass(hwnd, Watch, Id(), 0)) strip.Handle = nullptr;
				}
				if (GetCapture() != m_Source) SetCapture(m_Source);
				if (readable && Held() && PrimaryDown()) Move(cursor);

				// A nested OS move loop can consume the real release and synthesize
				// another afterwards. Own the queue boundary instead. Sent messages,
				// capture loss, a key-up poll or a stale preview cannot commit.
				ULONGLONG checkAt = GetTickCount64();
				bool missingRelease = false;
				while (Held())
				{
					MSG msg {};
					if (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE))
					{
						if (msg.message == WM_QUIT)
						{
							PostQuitMessage(static_cast<int>(msg.wParam));
							break;
						}
						if ((msg.message == WM_KEYDOWN || msg.message == WM_SYSKEYDOWN) && msg.wParam == VK_ESCAPE)
							break;
						if (msg.hwnd == m_Source && (msg.message == WM_MOUSEMOVE || msg.message == WM_LBUTTONUP))
						{
							POINT next { static_cast<short>(LOWORD(msg.lParam)), static_cast<short>(HIWORD(msg.lParam)) };
							if (!ClientToScreen(m_Source, &next) || !Held()) break;
							if (msg.message == WM_LBUTTONUP)
							{
								auto result = Finish(next);
								m_Released = true;
								DispatchMessageW(&msg);
								return result;
							}
							if (!(msg.wParam & MK_LBUTTON)) break;
							Move(next);
							continue;
						}
						TranslateMessage(&msg);
						DispatchMessageW(&msg);
					}
					else
					{
						const auto wait = MsgWaitForMultipleObjectsEx(0, nullptr, 32, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
						if (wait == WAIT_FAILED) break;
						// Leave one more pump interval for a release racing the timeout.
						// A missing edge can only cancel, never authorize a drop.
						const bool lost = wait == WAIT_TIMEOUT && readable && !PrimaryDown();
						if (lost && missingRelease) break;
						missingRelease = lost;
					}
					const auto now = GetTickCount64();
					if (now >= checkAt && m_Moved && Held())
					{
						Refresh();
						checkAt = now + 32;
					}
				}

				m_Hint.Hide();
				if (m_Moved && !m_DesktopChanged && IsWindowVisible(m_Source) && !IsIconic(m_Source))
				{
					if (m_Original.showCmd == SW_SHOWMAXIMIZED && GetActiveWindow() == m_Source)
						SetWindowPlacement(m_Source, &m_Original);
					else if (m_Original.showCmd != SW_SHOWMAXIMIZED)
						Place(m_Start);
				}
				return {};
			}

		private:
			UINT_PTR Id() const { return reinterpret_cast<UINT_PTR>(this); }

			static bool PrimaryDown()
			{
				return (GetAsyncKeyState(GetSystemMetrics(SM_SWAPBUTTON) ? VK_RBUTTON : VK_LBUTTON) & 0x8000) != 0;
			}

			bool Held() const
			{
				return !m_Cancel && GetCapture() == m_Source && GetActiveWindow() == m_Source &&
					IsWindowVisible(m_Source) && !IsIconic(m_Source);
			}

			static LRESULT CALLBACK Watch(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR)
			{
				auto& self = *reinterpret_cast<CaptionDrag*>(id);
				if (msg == WM_DISPLAYCHANGE || (msg == WM_SETTINGCHANGE && wp == SPI_SETWORKAREA))
				{
					// All recorded coordinates may now be stale. Let display
					// recovery place the window, never restore an off-screen rect.
					self.m_DesktopChanged = true;
					self.m_Cancel = true;
				}
				const bool gone = msg == WM_CLOSE || msg == WM_NCDESTROY || (msg == WM_SHOWWINDOW && !wp);
				if (hwnd == self.m_Source)
				{
					if (gone || msg == WM_CANCELMODE || msg == WM_CAPTURECHANGED || msg == WM_KILLFOCUS ||
						msg == WM_LBUTTONUP || (msg == WM_ACTIVATE && LOWORD(wp) == WA_INACTIVE) ||
						(msg == WM_ACTIVATEAPP && !wp) || (msg == WM_KEYDOWN && wp == VK_ESCAPE))
						self.m_Cancel = true;
					if (msg == WM_NCDESTROY) RemoveWindowSubclass(hwnd, Watch, id);
				}
				else if (gone || msg == WM_SIZE || msg == WM_DPICHANGED)
				{
					// Slot geometry belongs to the previous frame. Never bind a
					// resized, closed or recycled HWND to that old snapshot.
					for (auto& target : self.m_Targets)
						if (target.Handle == hwnd) target.Handle = nullptr;
					RemoveWindowSubclass(hwnd, Watch, id);
				}
				return DefSubclassProc(hwnd, msg, wp, lp);
			}

			bool Place(const RECT& bounds)
			{
				return SetWindowPos(m_Source, nullptr, bounds.left, bounds.top, bounds.right - bounds.left,
					bounds.bottom - bounds.top, MoveFlags) != FALSE;
			}

			void Move(POINT point, bool preview = true)
			{
				m_Point = point;
				if (!m_Moved)
				{
					const LONG threshold = std::max(1L, Pixels(Wui::CurrentTheme().PadSmall, Wui::WindowUiScale(m_Source)));
					if (std::abs(point.x - m_Press.x) < threshold && std::abs(point.y - m_Press.y) < threshold) return;
					m_Moved = true;
					NotifyWinEvent(EVENT_SYSTEM_MOVESIZESTART, m_Source, OBJID_WINDOW, CHILDID_SELF);
					SendMessageW(m_Source, WM_ENTERSIZEMOVE, 0, 0);
					if (IsZoomed(m_Source)) ShowWindow(m_Source, SW_RESTORE);
				}
				// Preserve the horizontal grab fraction on restore. A DPI change
				// may resize the frame synchronously, so re-read its actual bounds.
				const auto offset = m_Press.x - m_Start.left;
				for (int attempt = 0; attempt < 2 && Held(); ++attempt)
				{
					RECT now {};
					const UINT dpi = GetDpiForWindow(m_Source);
					if (!dpi || !GetWindowRect(m_Source, &now)) { m_Cancel = true; return; }
					const LONG x = point.x - MulDiv(offset, now.right - now.left, m_Start.right - m_Start.left);
					const LONG y = point.y - MulDiv(m_Press.y - m_Start.top, dpi, m_Dpi);
					if (x == now.left && y == now.top) break;
					if (!SetWindowPos(m_Source, nullptr, x, y, 0, 0, MoveFlags | SWP_NOSIZE))
					{
						m_Cancel = true;
						return;
					}
					if (GetDpiForWindow(m_Source) == dpi) break;
				}
				if (preview && Held()) Refresh();
			}

			Destination Hit(POINT point) const
			{
				const auto front = FirstWindowAt(point, m_Source, m_Hint.Handle());
				if (front)
					for (const auto& strip : m_Targets)
						if (strip.Handle == front) return Locate(strip, point);
				return {};
			}

			void Refresh()
			{
				const auto dest = Hit(m_Point);
				if (dest.Strip)
				{
					if (dest.Matches(m_Preview) && m_Hint.Visible()) return;
					m_Snap = Snap::None;
					if (m_Hint.Show(dest)) { m_Preview = dest; return; }
				}
				else
				{
					RECT bounds {};
					const auto snap = SnapAt(m_Point, bounds);
					if (snap != Snap::None)
					{
						if (snap == m_Snap && EqualRect(&bounds, &m_Tile) && m_Hint.Visible()) return;
						if (m_Hint.ShowSnap(bounds))
						{
							m_Preview = {};
							m_Snap = snap;
							m_Tile = bounds;
							return;
						}
					}
				}
				m_Preview = {};
				m_Snap = Snap::None;
				m_Hint.Hide();
			}

			WorkspaceNativeDrop Finish(POINT point)
			{
				if (!m_Moved) return {};
				const auto final = Hit(point);
				if (final.Matches(m_Preview) && m_Hint.Visible() && Held())
					return { final.Strip->Key, final.Strip->Generation, final.Anchor ? *final.Anchor : "", final.After };
				RECT bounds {};
				if (!final.Strip && m_Snap != Snap::None && SnapAt(point, bounds) == m_Snap &&
					EqualRect(&bounds, &m_Tile) && m_Hint.Visible() && Held())
				{
					if (m_Snap == Snap::Maximize) ShowWindow(m_Source, SW_MAXIMIZE);
					else Place(bounds);
				}
				else if (point.x != m_Point.x || point.y != m_Point.y)
					Move(point, false); // A coalesced final move must not create a new preview.
				return {};
			}

			HWND m_Source;
			std::vector<WorkspaceNativeStrip> m_Targets;
			DragHint m_Hint;
			Destination m_Preview;
			Snap m_Snap = Snap::None;
			RECT m_Start {}, m_Tile {};
			WINDOWPLACEMENT m_Original {};
			POINT m_Press {}, m_Point {};
			UINT m_Dpi = 0;
			bool m_Watching = false, m_Moved = false, m_Released = false, m_Cancel = false;
			bool m_DesktopChanged = false;
		};
	}

	WorkspaceNativeDrop DragWorkspaceWindow(Window& source, const std::vector<WorkspaceNativeStrip>& targets,
		const std::string& hint, glm::vec2 pressClientPixels)
	{
		CaptionDrag drag(static_cast<HWND>(source.GetPlatformWindowHandle()), targets, hint);
		return drag.Run(pressClientPixels);
	}
}
