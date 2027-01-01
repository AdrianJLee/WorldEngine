#include "wldpch.h"
#include <glad/glad.h>
#include "World/Platform/Windows/WindowsWindow.h"
#include "World/Core/Application.h"
#include "World/Core/EngineHostMode.h"
#include "World/Core/WindowFileDrop.h"

#include "World/Events/KeyEvent.h"
#include "World/Events/MouseEvent.h"
#include "World/Events/ApplicationEvent.h"

#include "World/Renderer/Legacy/OpenGL/OpenGLContext.h"
#include "World/Renderer/Renderer.h"
#include "World/Renderer/HostPresentation.h"

#ifdef WLD_PLATFORM_WINDOWS
#include "World/Platform/Windows/WindowsRawInput.h"
#include "World/Platform/Windows/WindowsIme.h"
#include "World/WUI/WuiContext.h"
#include <algorithm>
#include <vector>
#endif

#define GLFW_EXPOSE_NATIVE_WIN32
#include <GLFW/glfw3native.h>
#include <imm.h>
#include <dwmapi.h>
#include <shellapi.h>

#pragma comment(lib, "shell32.lib")

namespace World
{
	static bool s_GLFWInitialized = false;

	static void GLFWErrorCallback(int error, const char* description)
	{
		WLD_CORE_ERROR("GLFW Error ({0}): {1}", error, description);
	}

	static std::string WideToUtf8(const std::wstring& wide)
	{
		if (wide.empty())
			return std::string();
		const int sourceLength = static_cast<int>(wide.size());
		const int length = WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), sourceLength,
			nullptr, 0, nullptr, nullptr);
		if (length <= 0)
			return std::string();
		std::string result(static_cast<size_t>(length), '\0');
		WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), sourceLength,
			result.data(), length, nullptr, nullptr);
		return result;
	}

	Window* Window::Create(const WindowProps& props)
	{
		auto window = std::make_unique<WindowsWindow>(props);
		return window->GetNativeWindow() ? window.release() : nullptr;
	}

	Window* Window::CreateAuxiliary(const WindowProps& props, Window* share)
	{
		GLFWwindow* shareWindow = share ? static_cast<GLFWwindow*>(share->GetNativeWindow()) : nullptr;
		auto window = std::make_unique<WindowsWindow>(props, shareWindow, true);
		return window->GetNativeWindow() ? window.release() : nullptr;
	}

	static std::vector<WindowsWindow*> s_ActiveWindows;

	Window* HostPresentation::FindWindowOwner(void* nativeWindow)
	{
		if (nativeWindow)
			for (WindowsWindow* window : s_ActiveWindows)
				if (window->GetNativeWindow() == nativeWindow)
					return window;
		return nullptr;
	}

	WindowsWindow::WindowsWindow(const WindowProps& props)
	{
		s_ActiveWindows.push_back(this);
		Init(props);
	}

	WindowsWindow::WindowsWindow(const WindowProps& props, GLFWwindow* shareWindow, bool auxiliary)
		: m_Auxiliary(auxiliary), m_ShareWindow(shareWindow)
	{
		s_ActiveWindows.push_back(this);
		m_HasGLContext = Renderer::GetBackendName() != "vulkan";
		Init(props);
	}

	WindowsWindow::~WindowsWindow()
	{
		auto it = std::find(s_ActiveWindows.begin(), s_ActiveWindows.end(), this);
		if (it != s_ActiveWindows.end())
			s_ActiveWindows.erase(it);
		if (m_DropHint)
		{
			DestroyWindow(m_DropHint);
			m_DropHint = nullptr;
		}
		Shutdown();
	}

	void WindowsWindow::Init(const WindowProps& props)
	{
		WLD_TRACE_FUNCTION();

		m_Data.Title = props.Title;
		m_Data.Auxiliary = m_Auxiliary;
		m_Data.Width = props.Widdth;
		m_Data.Height = props.Height;
		m_WindowedWidth = props.Widdth;
		m_WindowedHeight = props.Height;

		WLD_CORE_INFO("Creating window {0} ({1}, {2})", props.Title, props.Widdth, props.Height);

		if (!s_GLFWInitialized)
		{
			// In a deliberately hidden runtime no window will accept typed
			// input. Opt this thread out before GLFW creates its helper HWND:
			// a late disassociation can still leave an IME loaded at DLL detach.
			const char* hidden = std::getenv("WLD_WINDOW_HIDDEN");
			if (hidden && std::strcmp(hidden, "1") == 0 && !m_Auxiliary &&
				(EngineEnvironment::IsPureGameRuntime() || EngineEnvironment::IsHeadless()))
				ImmDisableIME(GetCurrentThreadId());
			{
				WLD_TRACE_SCOPE("glfwInit");
				//TODO: glfwTerminate on shutdown
				int success = glfwInit();

				WLD_CORE_ASSERT(success, "Could not initialize GLFW!");
			}
			glfwSetErrorCallback(GLFWErrorCallback);
			if (!m_Auxiliary)
				s_GLFWInitialized = true;
		}

		{
			WLD_TRACE_SCOPE("glfwCreateWindow");
			bool hidden = false;
			if (const char* env = std::getenv("WLD_WINDOW_HIDDEN"))
				hidden = env[0] != '0';
			if (!hidden)
			{
				STARTUPINFOW startupInfo{};
				GetStartupInfoW(&startupInfo);
				hidden = (startupInfo.dwFlags & STARTF_USESHOWWINDOW) != 0
					&& startupInfo.wShowWindow == SW_HIDE;
			}
			m_ForceHidden = hidden;
			m_PresentationEnabled = m_Auxiliary || !Application::HasInstance() ||
				!Application::Get().IsMainWindowDormant();
			glfwWindowHint(GLFW_VISIBLE, (!hidden && m_PresentationEnabled) ? GLFW_TRUE : GLFW_FALSE);
			if (props.Frameless)
				glfwWindowHint(GLFW_DECORATED, GLFW_FALSE);
			GLFWwindow* shareWindow = (m_Auxiliary && m_HasGLContext) ? m_ShareWindow : nullptr;
			if (m_Auxiliary && !m_HasGLContext)
				glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
			else
			{
				glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 4);
				glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 6);
				glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
			}
			m_Window = glfwCreateWindow((int)props.Widdth, (int)props.Height, m_Data.Title.c_str(), nullptr, shareWindow);
			glfwWindowHint(GLFW_VISIBLE, GLFW_TRUE);
			if (props.Frameless)
				glfwWindowHint(GLFW_DECORATED, GLFW_TRUE);
			if (m_Auxiliary && !m_HasGLContext)
				glfwWindowHint(GLFW_CLIENT_API, GLFW_OPENGL_API);
		}
		if (!m_Window)
		{
			WLD_CORE_ERROR("Could not create window '{0}'", m_Data.Title);
			return;
		}
		if (const HWND hwnd = glfwGetWin32Window(m_Window))
		{
			const BOOL dark = TRUE;
			DwmSetWindowAttribute(hwnd, 20 /*DWMWA_USE_IMMERSIVE_DARK_MODE*/, &dark, sizeof(dark));
		}
		if (const HWND hwnd = glfwGetWin32Window(m_Window))
		{
			m_Frameless = props.Frameless;
			m_DroppedFiles.clear();
			SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
			m_PrevWndProc = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(
				hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&WindowsWindow::StaticWndProc)));
			DragAcceptFiles(hwnd, TRUE);
#ifdef WLD_PLATFORM_WINDOWS
			if (!m_Auxiliary)
				Platform::WindowsRawInput::RegisterDevice(hwnd);
			Platform::WindowsIme::SetImeEnabled(hwnd, false);
#endif
			if (m_Frameless)
				EnsureFramelessResizableStyle();
		}
		if (m_HasGLContext)
		{
			m_Context = new OpenGLContext(m_Window, !m_Auxiliary);
			m_Context->Init();
		}

		// Set the user pointer to our window data
		glfwSetWindowUserPointer(m_Window, &m_Data);
		SetVsync(false);

		// Set GLFW callbacks here (not implemented in this snippet)
		glfwSetWindowSizeCallback(m_Window, [](GLFWwindow* window, int width, int height)
			{
				WindowData& data = *(WindowData*)glfwGetWindowUserPointer(window);
				data.Width = width;
				data.Height = height;
				if (data.Auxiliary && width > 0 && height > 0 && Application::HasInstance())
					Application::Get().m_WindowEventPending = true;

				WindowResizeEvent event(width, height);
				if (data.EventCallback) data.EventCallback(event);
			});

		glfwSetWindowIconifyCallback(m_Window, [](GLFWwindow* window, int iconified)
			{
				WindowData& data = *(WindowData*)glfwGetWindowUserPointer(window);
				if (iconified)
				{
					WindowResizeEvent event(0, 0);
					if (data.EventCallback) data.EventCallback(event);
				}
				else
				{
					int w = 0, h = 0;
					glfwGetWindowSize(window, &w, &h);
					data.Width = w;
					data.Height = h;
					if (data.Auxiliary && Application::HasInstance())
						Application::Get().m_WindowEventPending = true;
					WindowResizeEvent event(w, h);
					if (data.EventCallback) data.EventCallback(event);
				}
			});

		glfwSetWindowCloseCallback(m_Window, [](GLFWwindow* window)
			{
				WindowData& data = *(WindowData*)glfwGetWindowUserPointer(window);
				if (data.Auxiliary && Application::HasInstance())
					Application::Get().m_WindowEventPending = true;
				WindowCloseEvent event;
				if (data.EventCallback) data.EventCallback(event);
			});

		glfwSetKeyCallback(m_Window, [](GLFWwindow* window, int key, int scancode, int action, int mods)
			{
				WindowData& data = *(WindowData*)glfwGetWindowUserPointer(window);
				switch (action)
				{
					case GLFW_PRESS:
					{
						KeyPressedEvent event(key, 0);
						if (data.EventCallback) data.EventCallback(event);
						break;
					}
					case GLFW_RELEASE:
					{
						KeyReleasedEvent event(key);
						if (data.EventCallback) data.EventCallback(event);
						break;
					}
					case GLFW_REPEAT:
					{
						KeyPressedEvent event(key, 1);
						if (data.EventCallback) data.EventCallback(event);
						break;
					}
				}
			});

		glfwSetCharCallback(m_Window, [](GLFWwindow* window, unsigned int keycode)
			{
				WindowData& data = *(WindowData*)glfwGetWindowUserPointer(window);
				KeyTypedEvent event(keycode);
				if (data.EventCallback) data.EventCallback(event);
			});

		glfwSetMouseButtonCallback(m_Window, [](GLFWwindow* window, int button, int action, int mods)
			{
				WindowData& data = *(WindowData*)glfwGetWindowUserPointer(window);
				const auto position = std::exchange(data.ButtonPosition, std::nullopt);
				switch (action)
				{
					case GLFW_PRESS:
					{
						MouseButtonPressedEvent event(button, position);
						if (data.EventCallback) data.EventCallback(event);
						break;
					}
					case GLFW_RELEASE:
					{
						MouseButtonReleasedEvent event(button, position);
						if (data.EventCallback) data.EventCallback(event);
						break;
					}
				}
			});

		glfwSetScrollCallback(m_Window, [](GLFWwindow* window, double xOffset, double yOffset)
			{
				WindowData& data = *(WindowData*)glfwGetWindowUserPointer(window);
				MouseScrolledEvent event((float)xOffset, (float)yOffset);
				if (data.EventCallback) data.EventCallback(event);
			});

		glfwSetCursorPosCallback(m_Window, [](GLFWwindow* window, double xPos, double yPos)
			{
				WindowData& data = *(WindowData*)glfwGetWindowUserPointer(window);
				MouseMovedEvent event((float)xPos, (float)yPos);
				if (data.EventCallback) data.EventCallback(event);
			});

		glfwSetWindowFocusCallback(m_Window, [](GLFWwindow* window, int focused)
			{
				if (!focused)
				{
					auto& data = *static_cast<WindowData*>(glfwGetWindowUserPointer(window));
					// GLFW synthesizes releases after this callback. They must not click.
					data.ButtonPosition.reset();
					WindowLostFocusEvent event;
					if (data.EventCallback) data.EventCallback(event);
				}
				if (const HWND hwnd = glfwGetWin32Window(window))
				{
					if (auto* self = reinterpret_cast<WindowsWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA)))
					{
						self->UpdateCursorClip();
					}
				}
			});

	}

	void WindowsWindow::Shutdown()
	{
		WLD_TRACE_FUNCTION();
		if (!m_Window) return;

		// Releasing capture, disconnecting the IME and draining the queue can
		// all re-enter GLFW. The owner may already have reset its window.
		m_Data.EventCallback = {};
		if (m_CursorLocked && !m_ForceHidden)
		{
			::ClipCursor(nullptr);
			if (const HWND hwnd = glfwGetWin32Window(m_Window))
			{
				if (::GetCapture() == hwnd)
					::ReleaseCapture();
			}
			m_CursorLocked = false;
		}

		// A retired share root must not disable IME for the new windows,
		// consume WM_QUIT, or run another window's callbacks during teardown.
		const bool finalRoot = !m_Auxiliary && s_ActiveWindows.empty();
		const bool skipIme = std::getenv("WLD_SKIP_IME_SHUTDOWN") != nullptr;
		if (!skipIme && !m_Auxiliary)
		{
			if (const HWND hwnd = glfwGetWin32Window(m_Window))
			{
				Platform::WindowsIme::SetImeEnabled(hwnd, false);
				if (finalRoot) ImmDisableIME(GetCurrentThreadId());
			}
		}
		MSG message {};
		if (finalRoot)
			while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE))
			{
				TranslateMessage(&message);
				DispatchMessageW(&message);
			}

		delete m_Context;
		m_Context = nullptr;

		if (m_PrevWndProc)
		{
			if (const HWND hwnd = glfwGetWin32Window(m_Window))
			{
				DragAcceptFiles(hwnd, FALSE);
#ifdef WLD_PLATFORM_WINDOWS
				Platform::WindowsIme::OnWindowDestroyed(hwnd);
#endif
				if (GetWindowLongPtrW(hwnd, GWLP_WNDPROC) == reinterpret_cast<LONG_PTR>(&WindowsWindow::StaticWndProc))
				{
					SetWindowLongPtrW(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(m_PrevWndProc));
				}
				SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
			}
			m_PrevWndProc = nullptr;
		}

		glfwDestroyWindow(m_Window);
		m_Window = nullptr;
	}

	void WindowsWindow::OnUpdate()
	{
		WLD_TRACE_FUNCTION();

		if (m_Frameless)
			EnsureFramelessResizableStyle();

		// Poll for and process events
		{
			WLD_TRACE_SCOPE("Platform.PollEvents");
#ifdef WLD_PLATFORM_WINDOWS
			SyncAllImeStates();
			// Poll the thread queue, including sent messages and auxiliary
			// windows. Leave queued input and WM_QUIT to GLFW in original
			// order. On an empty queue its Win32 backend still synchronizes
			// with the active window to repair missing modifier releases.
			// Avoid that wait only when no window needs either repair or
			// disabled-cursor recentering. Never consume a sticky key here.
			MSG message {};
			if (::PeekMessageW(&message, nullptr, 0, 0, PM_NOREMOVE) ||
				std::any_of(s_ActiveWindows.begin(), s_ActiveWindows.end(), [](const WindowsWindow* win)
				{
					GLFWwindow* window = win->m_Window;
					return !window || glfwGetInputMode(window, GLFW_CURSOR) == GLFW_CURSOR_DISABLED ||
						glfwGetInputMode(window, GLFW_STICKY_KEYS) ||
						glfwGetKey(window, GLFW_KEY_LEFT_SHIFT) == GLFW_PRESS ||
						glfwGetKey(window, GLFW_KEY_RIGHT_SHIFT) == GLFW_PRESS ||
						glfwGetKey(window, GLFW_KEY_LEFT_SUPER) == GLFW_PRESS ||
						glfwGetKey(window, GLFW_KEY_RIGHT_SUPER) == GLFW_PRESS;
				}))
				glfwPollEvents();
#else
			glfwPollEvents();
#endif
		}

		if (m_CursorLocked && !m_ForceHidden)
		{
			const HWND hwnd = glfwGetWin32Window(m_Window);
			const bool isFg = hwnd && (::GetForegroundWindow() == hwnd) && IsFocused() && IsForegroundApp();
			if (!isFg)
			{
				::ClipCursor(nullptr);
				if (hwnd && ::GetCapture() == hwnd)
					::ReleaseCapture();
			}
		}
	}

	void WindowsWindow::SetVsync(bool enabled)
	{
		WLD_TRACE_FUNCTION();
		if (!m_HasGLContext)
		{
			m_Data.VSync = false;
			return;
		}

		const auto previous = glfwGetCurrentContext();
		MakeCurrent();
		glfwSwapInterval(enabled ? 1 : 0);
		if (previous != m_Window)
			glfwMakeContextCurrent(previous);

		m_Data.VSync = enabled;
	}

	void* WindowsWindow::GetPlatformWindowHandle() const
	{
		return static_cast<void*>(glfwGetWin32Window(m_Window));
	}

	void WindowsWindow::MakeCurrent()
	{
		if (!m_HasGLContext || !m_Window)
			return;
		const auto current = glfwGetCurrentContext();
		if (current == m_Window)
			return;
		// Contexts share textures, but have independent command streams.
		// Order writes and subsequent samples on the GPU in both directions.
		GLsync ready = nullptr;
		if (current && Renderer::GetAPI() == RendererAPI::API::OpenGL)
		{
			const auto* previous = static_cast<WindowsWindow*>(HostPresentation::FindWindowOwner(current));
			if (previous && (m_ShareWindow ? m_ShareWindow : m_Window) ==
				(previous->m_ShareWindow ? previous->m_ShareWindow : current))
			{
				ready = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
				if (ready) glFlush();
				else glFinish();
			}
		}
		glfwMakeContextCurrent(m_Window);
		if (ready)
		{
			glWaitSync(ready, 0, GL_TIMEOUT_IGNORED);
			glDeleteSync(ready);
		}
	}

	void WindowsWindow::SwapBuffers()
	{
		if (!m_Context || !CanPresent() || Renderer::GetAPI() != RendererAPI::API::OpenGL)
			return;
		WLD_TRACE_SCOPE("Window.SwapBuffers");
		MakeCurrent();
		m_Context->SwapBuffers();
		Renderer::WindowSwapped(m_Window);
	}

	void WindowsWindow::SetPosition(int x, int y)
	{
		glfwSetWindowPos(m_Window, x, y);
	}

	void WindowsWindow::GetPosition(int* x, int* y) const
	{
		int px = 0, py = 0;
		glfwGetWindowPos(m_Window, &px, &py);
		if (x) *x = px;
		if (y) *y = py;
	}

	void WindowsWindow::SetSize(uint32_t width, uint32_t height)
	{
		if (width == 0 || height == 0)
			return;
		if (!m_Fullscreen)
		{
			m_WindowedWidth = width;
			m_WindowedHeight = height;
		}
		if (m_Window)
			glfwSetWindowSize(m_Window, static_cast<int>(width), static_cast<int>(height));
		m_Data.Width = width;
		m_Data.Height = height;
	}

	void WindowsWindow::SetTitle(const std::string& title)
	{
		m_Data.Title = title;
		if (m_Window)
			glfwSetWindowTitle(m_Window, m_Data.Title.c_str());
	}

	std::string WindowsWindow::GetTitle() const
	{
		return m_Data.Title;
	}

	void WindowsWindow::SetResizable(bool resizable)
	{
		m_Resizable = resizable;
		if (m_Window)
			glfwSetWindowAttrib(m_Window, GLFW_RESIZABLE, resizable ? GLFW_TRUE : GLFW_FALSE);
	}

	bool WindowsWindow::IsResizable() const
	{
		if (m_Window)
			return glfwGetWindowAttrib(m_Window, GLFW_RESIZABLE) != 0;
		return m_Resizable;
	}

	void WindowsWindow::SetFullscreen(bool fullscreen)
	{
		if (!m_Window || m_Fullscreen == fullscreen)
			return;

		if (fullscreen)
		{
			int px = 0;
			int py = 0;
			glfwGetWindowPos(m_Window, &px, &py);
			int pw = 0;
			int ph = 0;
			glfwGetWindowSize(m_Window, &pw, &ph);
			m_WindowedX = px;
			m_WindowedY = py;
			m_WindowedWidth = pw > 0 ? static_cast<uint32_t>(pw) : m_Data.Width;
			m_WindowedHeight = ph > 0 ? static_cast<uint32_t>(ph) : m_Data.Height;
			m_HasWindowedBounds = true;

			GLFWmonitor* monitor = glfwGetWindowMonitor(m_Window);
			if (!monitor)
				monitor = glfwGetPrimaryMonitor();
			if (!monitor)
				return;

			const GLFWvidmode* mode = glfwGetVideoMode(monitor);
			if (!mode)
				return;

			glfwSetWindowMonitor(m_Window, monitor, 0, 0, mode->width, mode->height, mode->refreshRate);
			m_Fullscreen = true;
			m_Data.Width = static_cast<unsigned int>(mode->width);
			m_Data.Height = static_cast<unsigned int>(mode->height);
		}
		else
		{
			const int x = m_HasWindowedBounds ? m_WindowedX : 100;
			const int y = m_HasWindowedBounds ? m_WindowedY : 100;
			const int w = static_cast<int>(m_HasWindowedBounds && m_WindowedWidth > 0 ? m_WindowedWidth : 1280u);
			const int h = static_cast<int>(m_HasWindowedBounds && m_WindowedHeight > 0 ? m_WindowedHeight : 720u);

			glfwSetWindowMonitor(m_Window, nullptr, x, y, w, h, 0);
			m_Fullscreen = false;
			m_Data.Width = static_cast<unsigned int>(w);
			m_Data.Height = static_cast<unsigned int>(h);
			glfwSetWindowAttrib(m_Window, GLFW_RESIZABLE, m_Resizable ? GLFW_TRUE : GLFW_FALSE);
		}

		if (m_ForceHidden)
		{
			glfwHideWindow(m_Window);
			if (const HWND hwnd = glfwGetWin32Window(m_Window))
				ShowWindow(hwnd, SW_HIDE);
		}
	}

	bool WindowsWindow::IsFullscreen() const
	{
		if (m_Window && glfwGetWindowMonitor(m_Window) != nullptr)
			return true;
		return m_Fullscreen;
	}

	bool WindowsWindow::ShouldClose() const
	{
		return glfwWindowShouldClose(m_Window) != 0;
	}

	void WindowsWindow::SetShouldClose(bool shouldClose)
	{
		glfwSetWindowShouldClose(m_Window, shouldClose ? GLFW_TRUE : GLFW_FALSE);
	}

	void WindowsWindow::Focus()
	{
		if (!m_Window || m_ForceHidden) return;
		glfwFocusWindow(m_Window);
	}

	void WindowsWindow::SetVisible(bool visible)
	{
		if (!m_Window)
			return;
		m_PresentationEnabled = visible;
		if (m_ForceHidden && visible)
			return;
		if (visible)
			glfwShowWindow(m_Window);
		else
			glfwHideWindow(m_Window);
	}

	void WindowsWindow::SetVisibleNoActivate(bool visible)
	{
		if (!m_Window)
			return;
		m_PresentationEnabled = visible;
		if (m_ForceHidden && visible)
			return;
		if (const HWND hwnd = glfwGetWin32Window(m_Window))
			ShowWindow(hwnd, visible ? SW_SHOWNOACTIVATE : SW_HIDE);
	}

	void WindowsWindow::BeginSystemDrag()
	{
		if (const HWND hwnd = glfwGetWin32Window(m_Window))
		{
			ReleaseCapture();
			SendMessageW(hwnd, WM_SYSCOMMAND, SC_MOVE | HTCAPTION, 0);
			// The system move loop can consume the release. GLFW would then
			// see the next down as a second press and skip SetCapture.
			const int primary = GetSystemMetrics(SM_SWAPBUTTON) ? VK_RBUTTON : VK_LBUTTON;
			if (IsWindow(hwnd) && !(GetAsyncKeyState(primary) & 0x8000)
				&& glfwGetMouseButton(m_Window, GLFW_MOUSE_BUTTON_LEFT) == GLFW_PRESS)
			{
				const DWORD pos = GetMessagePos();
				POINT cursor { static_cast<short>(LOWORD(pos)), static_cast<short>(HIWORD(pos)) };
				ScreenToClient(hwnd, &cursor);
				SendMessageW(hwnd, WM_LBUTTONUP, 0, MAKELPARAM(cursor.x, cursor.y));
			}
		}
	}

	namespace
	{
		constexpr wchar_t kDropHintClass[] = L"WorldEngineDropHint";

		LRESULT CALLBACK DropHintWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
		{
			switch (msg)
			{
				case WM_ERASEBKGND:
					return 1;
				case WM_PAINT:
				{
					PAINTSTRUCT ps {};
					HDC dc = BeginPaint(hwnd, &ps);
					RECT rect {};
					GetClientRect(hwnd, &rect);
					HBRUSH fill = CreateSolidBrush(RGB(76, 141, 255));   // Accent #4C8DFF
					FillRect(dc, &rect, fill);
					DeleteObject(fill);
					RECT inner = rect;
					InflateRect(&inner, -1, -1);
					HBRUSH border = CreateSolidBrush(RGB(176, 212, 255));
					FrameRect(dc, &inner, border);
					DeleteObject(border);
					EndPaint(hwnd, &ps);
					return 0;
				}
				default:
					break;
			}
			return DefWindowProcW(hwnd, msg, wParam, lParam);
		}
	}

	void WindowsWindow::ShowDropHint(const glm::vec4& screenRect)
	{
		static bool registered = false;
		if (!registered)
		{
			WNDCLASSEXW wc {};
			wc.cbSize = sizeof(wc);
			wc.style = CS_HREDRAW | CS_VREDRAW;
			wc.lpfnWndProc = DropHintWndProc;
			wc.hInstance = GetModuleHandleW(nullptr);
			wc.hCursor = LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_ARROW));
			wc.lpszClassName = kDropHintClass;
			RegisterClassExW(&wc);
			registered = true;
		}
		if (!m_DropHint)
		{
			m_DropHint = CreateWindowExW(
				WS_EX_TOPMOST | WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
				kDropHintClass, L"", WS_POPUP, 0, 0, 16, 16, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
			if (!m_DropHint)
				return;
			SetLayeredWindowAttributes(m_DropHint, 0, 150, LWA_ALPHA);
		}
		SetWindowPos(m_DropHint, HWND_TOPMOST, static_cast<int>(screenRect.x), static_cast<int>(screenRect.y),
			static_cast<int>(screenRect.z), static_cast<int>(screenRect.w),
			SWP_NOACTIVATE | SWP_SHOWWINDOW);
	}

	void WindowsWindow::HideDropHint()
	{
		if (m_DropHint)
			ShowWindow(m_DropHint, SW_HIDE);
	}

	void WindowsWindow::SetSystemDragDropHint(const glm::vec4& zoneScreenRect)
	{
		m_DragDropZone = zoneScreenRect;
		if (zoneScreenRect.z <= 0.0f)
			HideDropHint();
	}

	void WindowsWindow::SetFrameless(bool frameless)
	{
		if (!m_Window)
			return;
		const auto width = m_Data.Width;
		const auto height = m_Data.Height;
		glfwSetWindowAttrib(m_Window, GLFW_DECORATED, frameless ? GLFW_FALSE : GLFW_TRUE);
		m_Frameless = frameless;
		if (frameless)
			EnsureFramelessResizableStyle();

		// Win32 can clamp a decorated window to the desktop before GLFW has
		// installed our size callback. Once the frame is gone, restore the
		// requested client extent for explicit offscreen renders. Do not move
		// or resize the artist's windows, including hidden floating panels.
		const char* hidden = std::getenv("WLD_WINDOW_HIDDEN");
		if (!frameless || !m_ForceHidden || m_Auxiliary || m_Fullscreen || !width || !height ||
			!hidden || std::strcmp(hidden, "1") != 0)
			return;
		const HWND hwnd = glfwGetWin32Window(m_Window);
		RECT client {};
		if (!hwnd || IsWindowVisible(hwnd) || IsIconic(hwnd) || !GetClientRect(hwnd, &client))
			return;
		if (static_cast<uint32_t>(client.right) != width || static_cast<uint32_t>(client.bottom) != height)
		{
			glfwSetWindowSize(m_Window, static_cast<int>(width), static_cast<int>(height));
			if (!GetClientRect(hwnd, &client))
				return;
			// DefWindowProc caps resizable windows at the desktop tracking
			// limits. Offscreen editor captures need room for the docks in
			// addition to the requested scene resolution. The frameless
			// WM_NCCALCSIZE handler makes the entire rectangle client area.
			if (client.right < static_cast<LONG>(width) || client.bottom < static_cast<LONG>(height))
			{
				SetWindowPos(hwnd, nullptr, 0, 0, static_cast<int>(width), static_cast<int>(height),
					SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOSENDCHANGING);
				if (!GetClientRect(hwnd, &client)) return;
			}
		}
		m_Data.Width = static_cast<uint32_t>(client.right);
		m_Data.Height = static_cast<uint32_t>(client.bottom);
		WLD_CORE_INFO("[window] hidden client {0}x{1} (requested {2}x{3})", m_Data.Width, m_Data.Height, width, height);
	}

	void WindowsWindow::EnsureFramelessResizableStyle()
	{
		if (!m_Window)
			return;
		const HWND hwnd = glfwGetWin32Window(m_Window);
		if (!hwnd)
			return;
		LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_STYLE);
		const LONG_PTR wanted = WS_THICKFRAME | WS_MAXIMIZEBOX | WS_MINIMIZEBOX | WS_SYSMENU;
		if ((style & wanted) == wanted)
			return;
		style |= wanted;
		SetWindowLongPtrW(hwnd, GWL_STYLE, style);
		SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
			SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
	}

	bool WindowsWindow::IsFrameless() const
	{
		if (!m_Window)
			return false;
		return glfwGetWindowAttrib(m_Window, GLFW_DECORATED) == GLFW_FALSE;
	}

	void WindowsWindow::Minimize()
	{
		if (m_Window)
		{
			glfwIconifyWindow(m_Window);
			WindowResizeEvent event(0, 0);
			if (m_Data.EventCallback) m_Data.EventCallback(event);
		}
	}

	bool WindowsWindow::IsMinimized() const
	{
		return (m_Window && glfwGetWindowAttrib(m_Window, GLFW_ICONIFIED)) || m_Data.Width == 0 || m_Data.Height == 0;
	}

	bool WindowsWindow::CanPresent() const
	{
		// An automation host is hidden by the OS from creation. It still
		// renders until the workspace explicitly parks this particular window.
		return m_Window && m_PresentationEnabled && !IsMinimized() &&
			(m_ForceHidden || glfwGetWindowAttrib(m_Window, GLFW_VISIBLE));
	}

	void WindowsWindow::MaximizeOrRestore()
	{
		if (!m_Window)
			return;
		if (glfwGetWindowAttrib(m_Window, GLFW_MAXIMIZED))
			glfwRestoreWindow(m_Window);
		else
			glfwMaximizeWindow(m_Window);
	}

	bool WindowsWindow::IsMaximized() const
	{
		return m_Window && glfwGetWindowAttrib(m_Window, GLFW_MAXIMIZED);
	}

	std::string WindowsWindow::GetClipboardText() const
	{
		if (!m_Window)
			return std::string();
		const char* text = glfwGetClipboardString(m_Window);
		return text ? std::string(text) : std::string();
	}

	void WindowsWindow::SetClipboardText(const std::string& text)
	{
		if (!m_Window)
			return;
		glfwSetClipboardString(m_Window, text.c_str());
	}

	bool WindowsWindow::IsFocused() const
	{
		if (!m_Window)
			return false;
		return glfwGetWindowAttrib(m_Window, GLFW_FOCUSED) != 0;
	}

	bool WindowsWindow::IsForegroundApp() const
	{
		if (!m_Window || m_ForceHidden)
			return false;
		const HWND foreground = ::GetForegroundWindow();
		if (!foreground)
			return IsFocused();
		DWORD processId = 0;
		::GetWindowThreadProcessId(foreground, &processId);
		return processId == ::GetCurrentProcessId();
	}

	std::vector<std::string> WindowsWindow::ConsumeDroppedFiles()
	{
		return TakeFileDrops({});
	}

	std::vector<std::string> ConsumeFileDropsAt(Window& window, const std::function<bool(int, int)>& accepts)
	{
		if (auto* native = dynamic_cast<WindowsWindow*>(&window); native && accepts)
			return native->TakeFileDrops(accepts);
		return {};
	}

	std::vector<std::string> WindowsWindow::TakeFileDrops(const std::function<bool(int, int)>& accepts)
	{
		std::vector<std::string> files;
		for (auto it = m_DroppedFiles.begin(); it != m_DroppedFiles.end(); )
		{
			if (accepts && !accepts(it->Point.x, it->Point.y)) { ++it; continue; }
			if (files.empty()) files.swap(it->Paths);
			else files.insert(files.end(), std::make_move_iterator(it->Paths.begin()), std::make_move_iterator(it->Paths.end()));
			it = m_DroppedFiles.erase(it);
		}
		return files;
	}

	LRESULT WindowsWindow::HandleDroppedFiles(WPARAM wParam)
	{
		HDROP drop = reinterpret_cast<HDROP>(wParam);
		if (!drop)
			return 0;
		FileDrop batch;
		if (!DragQueryPoint(drop, &batch.Point))
		{
			DragFinish(drop);
			return 0;
		}
		const UINT count = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
		for (UINT index = 0; index < count; ++index)
		{
			const UINT length = DragQueryFileW(drop, index, nullptr, 0);
			if (length == 0)
				continue;
			std::wstring wide(static_cast<size_t>(length) + 1, L'\0');
			const UINT copied = DragQueryFileW(drop, index, wide.data(), length + 1);
			if (copied == 0)
				continue;
			wide.resize(copied);
			batch.Paths.push_back(WideToUtf8(wide));
		}
		DragFinish(drop);
		if (!batch.Paths.empty()) m_DroppedFiles.push_back(std::move(batch));
		return 0;
	}

	LRESULT CALLBACK WindowsWindow::StaticWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
	{
		WindowsWindow* self = reinterpret_cast<WindowsWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
		if (self)
		{
			#ifdef WLD_PLATFORM_WINDOWS
			// GLFW's button callback omits coordinates. A preceding WM_MOUSEMOVE
			// is not guaranteed, and a live cursor query can see a later event.
			if (msg == WM_LBUTTONDOWN || msg == WM_LBUTTONUP || msg == WM_RBUTTONDOWN ||
				msg == WM_RBUTTONUP || msg == WM_MBUTTONDOWN || msg == WM_MBUTTONUP)
			{
				self->m_Data.ButtonPosition = glm::vec2(static_cast<short>(LOWORD(lParam)),
					static_cast<short>(HIWORD(lParam)));
			}
			else if (msg == WM_INPUT)
			{
				int dx = 0, dy = 0;
				Platform::WindowsRawInput::ProcessMessage(lParam, dx, dy);
			}
			else if (msg == WM_IME_CHAR)
			{
				// The native IME window supplies UTF-16 units. Send each one
				// through GLFW's WM_CHAR decoder exactly once, including pairs.
				if (::GetFocus() != hwnd || !Platform::WindowsIme::IsImeEnabled(hwnd)) return 0;
				msg = WM_CHAR;
			}
			else if (msg == WM_IME_STARTCOMPOSITION || msg == WM_IME_COMPOSITION ||
				msg == WM_IME_ENDCOMPOSITION || (msg == WM_IME_NOTIFY && wParam == IMN_OPENCANDIDATE))
			{
				if (msg != WM_IME_ENDCOMPOSITION && (::GetFocus() != hwnd || !Platform::WindowsIme::IsImeEnabled(hwnd)))
					return 0;
				Platform::ImeState state;
				Platform::WindowsIme::HandleMessage(hwnd, msg, wParam, lParam, state);
				// Forward preedit and result notifications to the system IME UI.
			}
			else if (msg == WM_KEYDOWN && Platform::ImeDetail::Composing(hwnd))
			{
				// IME navigation and confirmation must not submit the field,
				// edit the document, or fire a viewport command as well.
				if (wParam == VK_RETURN || wParam == VK_ESCAPE || wParam == VK_BACK || wParam == VK_TAB ||
					wParam == VK_DELETE || wParam == VK_SPACE || (wParam >= VK_PRIOR && wParam <= VK_DOWN) ||
					(wParam >= VK_NUMPAD0 && wParam <= VK_NUMPAD9))
					return 0;
			}
			else if (msg == WM_CHAR && Platform::ImeDetail::Composing(hwnd) && (lParam & 0xff0000) &&
				(wParam == L' ' || (wParam >= L'0' && wParam <= L'9')))
			{
				// TranslateMessage may already have queued a candidate-selection
				// keystroke. A converted digit takes the WM_IME_CHAR branch above.
				return 0;
			}
#endif
			if (msg == WM_ACTIVATE || msg == WM_KILLFOCUS || msg == WM_SETFOCUS)
			{
				self->UpdateCursorClip();
#ifdef WLD_PLATFORM_WINDOWS
				if (msg == WM_KILLFOCUS || (msg == WM_ACTIVATE && LOWORD(wParam) == WA_INACTIVE))
					Platform::WindowsIme::SetImeEnabled(hwnd, false);
				else
					self->SyncImeState();
#endif
			}
			else if (msg == WM_WINDOWPOSCHANGED && self->m_CursorLocked)
			{
				self->UpdateCursorClip();
			}

			if (msg == WM_DROPFILES)
				return self->HandleDroppedFiles(wParam);
			if (msg == WM_NCHITTEST && self->m_Frameless)
				return self->HitTestNc(lParam);
			if (msg == WM_NCCALCSIZE && self->m_Frameless && wParam)
				return 0;
			if (msg == WM_MOVING && self->m_DragDropZone.z > 0.0f)
			{
				POINT cursor { 0, 0 };
				GetCursorPos(&cursor);
				const bool overZone = static_cast<float>(cursor.x) >= self->m_DragDropZone.x
					&& static_cast<float>(cursor.x) <= self->m_DragDropZone.x + self->m_DragDropZone.z
					&& static_cast<float>(cursor.y) >= self->m_DragDropZone.y
					&& static_cast<float>(cursor.y) <= self->m_DragDropZone.y + self->m_DragDropZone.w;
				if (overZone)
					self->ShowDropHint(self->m_DragDropZone);
				else
					self->HideDropHint();
			}
		}
		const WNDPROC previous = self ? self->m_PrevWndProc : nullptr;
		return previous ? CallWindowProcW(previous, hwnd, msg, wParam, lParam)
			: DefWindowProcW(hwnd, msg, wParam, lParam);
	}

	LRESULT WindowsWindow::HitTestNc(LPARAM lParam)
	{
		const HWND hwnd = glfwGetWin32Window(m_Window);
		if (!hwnd || IsZoomed(hwnd))
			return HTCLIENT;

		const int x = static_cast<int>(static_cast<short>(LOWORD(lParam)));
		const int y = static_cast<int>(static_cast<short>(HIWORD(lParam)));
		RECT rect {};
		GetWindowRect(hwnd, &rect);

		const float scale = EngineEnvironment::IsEditor() ? Wui::WindowUiScale(hwnd) : 1.f;
		if (x >= rect.right - 102.f * scale && y < rect.top + 24.f * scale)
			return HTCLIENT;

		const int border = ResizeBorderPixels();
		const bool left = x < rect.left + border;
		const bool right = x >= rect.right - border;
		const bool top = y < rect.top + border;
		const bool bottom = y >= rect.bottom - border;
		if (left && top) return HTTOPLEFT;
		if (right && top) return HTTOPRIGHT;
		if (left && bottom) return HTBOTTOMLEFT;
		if (right && bottom) return HTBOTTOMRIGHT;
		if (left) return HTLEFT;
		if (right) return HTRIGHT;
		if (top) return HTTOP;
		if (bottom) return HTBOTTOM;
		return HTCLIENT;
	}

	int WindowsWindow::ResizeBorderPixels() const
	{
		const int frame = GetSystemMetrics(SM_CXSIZEFRAME) + GetSystemMetrics(SM_CXPADDEDBORDER);
		return frame > 8 ? frame : 8;
	}

	bool WindowsWindow::IsVsync() const
	{
		return m_Data.VSync;
	}
	void WindowsWindow::UpdateCursorClip()
	{
		// An offscreen play session still needs the logical cursor state for
		// scripts. Even ClipCursor(nullptr) would change the foreground app.
		if (!m_Window || m_ForceHidden)
			return;

		const HWND hwnd = glfwGetWin32Window(m_Window);
		const bool isForeground = hwnd && (::GetForegroundWindow() == hwnd) && IsFocused() && IsForegroundApp();

		if (m_CursorLocked && isForeground)
		{
			glfwSetInputMode(m_Window, GLFW_CURSOR, GLFW_CURSOR_DISABLED);
			::SetCursor(nullptr);
			if (glfwRawMouseMotionSupported())
				glfwSetInputMode(m_Window, GLFW_RAW_MOUSE_MOTION, GLFW_TRUE);

			if (hwnd)
			{
				RECT clientRect;
				if (GetClientRect(hwnd, &clientRect))
				{
					POINT ul { clientRect.left, clientRect.top };
					POINT lr { clientRect.right, clientRect.bottom };
					ClientToScreen(hwnd, &ul);
					ClientToScreen(hwnd, &lr);
					RECT clipRect { ul.x, ul.y, lr.x, lr.y };
					::ClipCursor(&clipRect);
				}
				if (::GetCapture() != hwnd)
					::SetCapture(hwnd);
			}
			Platform::WindowsRawInput::ResetAccumulated();
		}
		else
		{
			if (hwnd)
			{
				::ClipCursor(nullptr);
				if (::GetCapture() == hwnd)
					::ReleaseCapture();
			}

			if (m_CursorLocked)
			{
				glfwSetInputMode(m_Window, GLFW_CURSOR, GLFW_CURSOR_NORMAL);
			}
			else
			{
				glfwSetInputMode(m_Window, GLFW_CURSOR,
					m_CursorVisible ? GLFW_CURSOR_NORMAL : GLFW_CURSOR_HIDDEN);
			}
		}
	}

	void WindowsWindow::SetCursorPosition(double x, double y)
	{
		if (!m_Window || m_ForceHidden)
			return;
		glfwSetCursorPos(m_Window, x, y);
	}

	void WindowsWindow::SetCursorLocked(bool locked)
	{
		if (!m_Window)
			return;
		if (m_CursorLocked == locked)
			return;

		m_CursorLocked = locked;
		UpdateCursorClip();

		WLD_CORE_INFO("[cursor] locked={0} focused={1} fg={2}",
			m_CursorLocked ? 1 : 0, IsFocused() ? 1 : 0, IsForegroundApp() ? 1 : 0);
	}

	void WindowsWindow::SetCursorVisible(bool visible)
	{
		if (m_CursorVisible == visible)
			return;
		m_CursorVisible = visible;
		WLD_CORE_INFO("[cursor] visible={0}", visible ? 1 : 0);
		if (!m_Window || m_ForceHidden || m_CursorLocked)
			return;
		glfwSetInputMode(m_Window, GLFW_CURSOR,
			visible ? GLFW_CURSOR_NORMAL : GLFW_CURSOR_HIDDEN);
		if (!visible)
			::SetCursor(nullptr);
	}

	void WindowsWindow::SyncCursorState()
	{
		if (!m_Window || m_ForceHidden || (!m_CursorLocked && m_CursorVisible))
			return;
		const HWND hwnd = glfwGetWin32Window(m_Window);
		const bool isForeground = hwnd && (::GetForegroundWindow() == hwnd) && IsFocused();
		if (!isForeground)
			return;
		::SetCursor(nullptr);
	}


	void WindowsWindow::SyncAllImeStates()
	{
#ifdef WLD_PLATFORM_WINDOWS
		for (WindowsWindow* win : s_ActiveWindows)
		{
			if (win)
				win->SyncImeState();
		}
#endif
	}

	void WindowsWindow::SyncImeState()
	{
#ifdef WLD_PLATFORM_WINDOWS
		if (!m_Window)
			return;
		HWND hwnd = glfwGetWin32Window(m_Window);
		if (!hwnd)
			return;

		const auto& text = Wui::WuiTextFocus::Get();
		const bool requested = text.Active() && (text.Window().empty() || text.Window() == m_WindowKey);
		Platform::ImeDetail::SyncFocus(hwnd, m_WindowKey, ::GetFocus() == hwnd, requested);
#endif
	}

	void WindowsWindow::SetImeEnabled(bool enabled)
	{
#ifdef WLD_PLATFORM_WINDOWS
		if (!m_Window)
			return;
		HWND hwnd = glfwGetWin32Window(m_Window);
		if (!hwnd)
			return;
		Platform::WindowsIme::SetImeEnabled(hwnd, enabled);
#else
		(void)enabled;
#endif
	}

	bool WindowsWindow::IsImeEnabled() const
	{
#ifdef WLD_PLATFORM_WINDOWS
		if (!m_Window)
			return false;
		HWND hwnd = glfwGetWin32Window(m_Window);
		if (!hwnd)
			return false;
		return Platform::WindowsIme::IsImeEnabled(hwnd);
#else
		return false;
#endif
	}

}
