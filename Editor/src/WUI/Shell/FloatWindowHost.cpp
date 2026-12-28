#include "wldpch.h"
#include "WUI/Shell/FloatWindowHost.h"
#include "WUI/Common/AssetReferenceField.h"

#include "World/Core/Application.h"
#include "World/Events/ApplicationEvent.h"
#include "World/Events/KeyEvent.h"
#include "World/Events/MouseEvent.h"
#include "World/WUI/Widgets/WuiChrome.h"
#include "World/WUI/WuiAccessibility.h"
#include "World/WUI/WuiScriptedInput.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>

namespace World
{
	FloatWindowHost::FloatWindowHost(std::string panel, std::string title, const Wui::WuiRect& screenRect, Callbacks callbacks)
		: m_Panel(std::move(panel)), m_Title(std::move(title)), m_Callbacks(std::move(callbacks))
	{
		m_Context.SetDeferredPresentation(true);
		m_Panels.push_back(m_Panel);
		m_Active = 0;
		// The shell has already applied the usable minimum and the work-area
		// ceiling. A very small remote desktop may be smaller than the minimum.
		WindowProps props(m_Title,
			static_cast<uint32_t>(std::max(1.0f, screenRect.W)),
			static_cast<uint32_t>(std::max(1.0f, screenRect.H)),
			true /* Borderless: the title bar is drawn by WUI; the top strip is the tab/attachment area. */);
		Window* main = Application::HasInstance() ? &Application::Get().GetWindow() : nullptr;
		m_Window = Window::CreateAuxiliary(props, main);
		if (!m_Window)
			return;
		m_Window->SetWindowKey("float:" + m_Panel);
		m_Window->SetPosition(static_cast<int>(screenRect.X), static_cast<int>(screenRect.Y));
		m_Window->SetVsync(false);
		m_Window->SetEventCallback(WLD_BIND_EVENT_FN(FloatWindowHost::OnEvent));
		WLD_CORE_INFO("[float] independent window created: {0} ({1}x{2})", m_Panel,
			m_Window->GetWidth(), m_Window->GetHeight());
		if (main)
			main->MakeCurrent();

		m_Backend.UseLocalInput({ static_cast<float>(m_Window->GetWidth()), static_cast<float>(m_Window->GetHeight()) });
		m_Backend.SetCursorWindow(m_Window->GetNativeWindow());
		m_Context.GetClipboard = [this](std::string& out)
		{
			if (!m_Window)
				return false;
			out = m_Window->GetClipboardText();
			return !out.empty();
		};
		m_Context.SetClipboard = [this](std::string_view text)
		{
			if (!m_Window)
				return false;
			m_Window->SetClipboardText(std::string(text));
			return true;
		};
		const bool skipTarget = std::getenv("WLD_FLOAT_NO_TARGET") != nullptr;
		// OpenGL windows also need a distinct presentation identity. A null
		// target means the main window to both receipt and capture routing.
		if (!skipTarget)
		{
			PresentTargetDesc desc;
			desc.NativeWindow = m_Window->GetNativeWindow();
			desc.Width = m_Window->GetWidth();
			desc.Height = m_Window->GetHeight();
			desc.DebugName = "Float:" + m_Panel;
			m_Target = Renderer::CreatePresentTarget(desc);
		}
	}

	void FloatWindowHost::RenamePanel(const std::string& oldId, const std::string& newId)
	{
		if (oldId == newId || !Contains(oldId)) return;
		const std::string oldKey = "float:" + m_Panel;
		Wui::WuiScriptedInput::Get().ClearWindow(oldKey);
		Wui::WuiAccessibility::Get().ClearPanel(oldKey, oldId);
		std::replace(m_Panels.begin(), m_Panels.end(), oldId, newId);
		for (auto* key : { &m_CloseRequest, &m_PendingTabDrag, &m_PressedTab })
			if (*key == oldId) *key = newId;
		if (m_Panel == oldId)
		{
			m_Panel = newId;
			const auto windowKey = "float:" + newId;
			m_Context.SetWindowKey(windowKey);
			if (m_Window) m_Window->SetWindowKey(windowKey);
		}
		m_Title = TitleOf(ActivePanel());
		if (m_Window) m_Window->SetTitle(m_Title);
	}

	FloatWindowHost::~FloatWindowHost()
	{
		Wui::WuiScriptedInput::Get().ClearWindow("float:" + m_Panel);
		if (m_Window)
			m_Window->SetEventCallback(Window::EventCallbackFn {});
		if (m_Window)
		{
			m_Window->MakeCurrent();
			m_Backend.ReleaseDeviceResources();
		}
		if (m_Target && !std::getenv("WLD_FLOAT_LEAK_TARGET"))
			Renderer::DestroyPresentTarget(m_Target);
		m_Target = nullptr;
		delete m_Window;
		m_Window = nullptr;
		if (Application::HasInstance())
			Application::Get().GetWindow().MakeCurrent();
	}

	bool FloatWindowHost::Render()
	{
		if (!m_Window)
			return false;
		if (m_Hidden)
			return true;
		if (std::getenv("WLD_FLOAT_NO_RENDER"))
			return true;
		if (m_Window->ShouldClose())
			return false;
		const glm::vec2 size { static_cast<float>(m_Window->GetWidth()), static_cast<float>(m_Window->GetHeight()) };
		if (size.x < 8.0f || size.y < 8.0f)
			return true;
		if (!(GetAsyncKeyState(VK_LBUTTON) & 0x8000))
			m_PressSeenInWindow = false;

		Window* mainWindow = Application::HasInstance() ? &Application::Get().GetWindow() : nullptr;
		if (mainWindow && mainWindow != m_Window)
			mainWindow->MakeCurrent();

		m_Backend.SetViewportSize(size);
		Wui::WuiInputState input;
		if (!m_Backend.BeginFrame(input))
			return true;
		const std::string windowKey = "float:" + m_Panel;
		const glm::vec2 designSize = input.ViewportSize;
		m_Context.SetWindowKey(windowKey);
		Wui::WuiScriptedInput::Get().Apply(windowKey, input);
		m_Context.BeginFrame(input);
		RenderTabBar(m_Context, { 0.0f, 0.0f, designSize.x, designSize.y });
		Editor::FinishAssetFields(m_Context);
		Wui::DrawTooltip(m_Context, m_Callbacks.Theme);
		m_Context.EndFrame();

		if (m_Target)
			Renderer::ResizePresentTarget(m_Target, static_cast<uint32_t>(size.x), static_cast<uint32_t>(size.y));
		m_Window->MakeCurrent();
		const bool vulkan = Renderer::GetBackendName() == "vulkan";
		const auto before = Renderer::PresentedUiCount(m_Target);
		bool rendered = false;
		if ((!vulkan || m_Target) && Renderer::BeginFramePresent(m_Target))
		{
			m_Backend.Render(m_Context.Commands(), m_Context.OverlayCommands());
			rendered = m_Backend.Submitted();
			Renderer::FlushPresentCaptures();
			Renderer::EndFramePresent(m_Target);
		}
		m_Backend.EndFrame(m_Context.Cursor());
		if (const char* capturePrefix = std::getenv("WLD_CAPTURE_FLOAT"))
		{
			static int frameCount = 0;
			if (++frameCount == 120)
				Renderer::CaptureDefaultFramebuffer(std::string(capturePrefix) + m_Panel + ".ppm",
					static_cast<uint32_t>(size.x), static_cast<uint32_t>(size.y));
		}
		CaptureScreenSequence(size.x, size.y);
		if (rendered) m_Window->SwapBuffers();
		m_Context.PresentFrame(rendered && (!vulkan || Renderer::PresentedUiCount(m_Target) != before));
		return true;
	}

	void FloatWindowHost::SetClientSize(uint32_t width, uint32_t height)
	{
		if (!m_Window)
			return;
		m_Window->SetSize(width, height);
	}

	void FloatWindowHost::CaptureScreenSequence(float width, float height)
	{
		static const char* dir = std::getenv("WLD_SCREEN_CAPTURE_DIR");
		if (!dir || !*dir)
			return;
		static int every = std::getenv("WLD_SCREEN_CAPTURE_EVERY") ? std::atoi(std::getenv("WLD_SCREEN_CAPTURE_EVERY")) : 1;
		static int start = std::getenv("WLD_SCREEN_CAPTURE_START") ? std::atoi(std::getenv("WLD_SCREEN_CAPTURE_START")) : 0;
		static int count = std::getenv("WLD_SCREEN_CAPTURE_COUNT") ? std::atoi(std::getenv("WLD_SCREEN_CAPTURE_COUNT")) : 60;
		if (every <= 0)
			every = 1;
		++m_CaptureFrame;
		if (m_CaptureFrame < start || m_CaptureWritten >= count || (m_CaptureFrame - start) % every != 0)
			return;
		std::string stem;
		stem.reserve(m_Panel.size());
		for (char c : m_Panel)
			stem += (std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_') ? c : '_';
		const std::string path = std::string(dir) + "/float-" + stem + "-" + std::to_string(m_CaptureWritten) + ".ppm";
		Renderer::CaptureDefaultFramebuffer(path, static_cast<uint32_t>(width), static_cast<uint32_t>(height));
		++m_CaptureWritten;
	}

	Wui::WuiRect FloatWindowHost::ScreenRect() const
	{
		Wui::WuiRect rect { 0, 0, 480, 320 };
		if (!m_Window)
			return rect;
		// Do not persist an icon's (-32000,-32000) or zero-size bounds when
		// another panel saves the workspace while this window is minimized.
		if (m_Window->IsMinimized())
		{
			const auto hwnd = static_cast<HWND>(m_Window->GetPlatformWindowHandle());
			WINDOWPLACEMENT placement {};
			placement.length = sizeof(placement);
			if (!hwnd || !GetWindowPlacement(hwnd, &placement)) return rect;
			auto normal = placement.rcNormalPosition;
			if (!(GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_TOOLWINDOW))
			{
				MONITORINFO info {};
				info.cbSize = sizeof(info);
				if (GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &info))
					OffsetRect(&normal, info.rcWork.left - info.rcMonitor.left, info.rcWork.top - info.rcMonitor.top);
			}
			if (normal.right > normal.left && normal.bottom > normal.top)
				return { static_cast<float>(normal.left), static_cast<float>(normal.top),
					static_cast<float>(normal.right - normal.left), static_cast<float>(normal.bottom - normal.top) };
			return rect;
		}
		int x = 0, y = 0;
		m_Window->GetPosition(&x, &y);
		rect.X = static_cast<float>(x);
		rect.Y = static_cast<float>(y);
		rect.W = static_cast<float>(m_Window->GetWidth());
		rect.H = static_cast<float>(m_Window->GetHeight());
		return rect;
	}

	void FloatWindowHost::SetScreenPosition(float x, float y)
	{
		if (m_Window)
			m_Window->SetPosition(static_cast<int>(x), static_cast<int>(y));
	}

	void FloatWindowHost::RecreateWindow()
	{
		Wui::WuiScriptedInput::Get().ClearWindow("float:" + m_Panel);
		m_Context.SetWindowKey({});
		if (!m_Window)
			return;

		const auto bounds = ScreenRect();
		const auto x = static_cast<int>(bounds.X), y = static_cast<int>(bounds.Y);
		const auto width = static_cast<uint32_t>(std::max(1.0f, bounds.W));
		const auto height = static_cast<uint32_t>(std::max(1.0f, bounds.H));
		const bool visible = !m_Hidden;

		if (m_Target)
		{
			Renderer::DestroyPresentTarget(m_Target);
			m_Target = nullptr;
		}
		m_Window->MakeCurrent();
		m_Backend.ReleaseDeviceResources();
		m_Window->SetEventCallback(Window::EventCallbackFn {});
		delete m_Window;
		m_Window = nullptr;

		WindowProps props(m_Title, width, height, true);
		Window* main = Application::HasInstance() ? &Application::Get().GetWindow() : nullptr;
		m_Window = Window::CreateAuxiliary(props, main);
		if (!m_Window)
			return;
		m_Window->SetWindowKey("float:" + m_Panel);
		m_Window->SetPosition(x, y);
		m_Window->SetVsync(false);
		m_Window->SetEventCallback(WLD_BIND_EVENT_FN(FloatWindowHost::OnEvent));
		if (!visible)
			m_Window->SetVisible(false);
		if (main)
			main->MakeCurrent();

		m_Backend.SetCursorWindow(m_Window->GetNativeWindow());
		m_Backend.SetViewportSize({ static_cast<float>(m_Window->GetWidth()),
			static_cast<float>(m_Window->GetHeight()) });
		if (std::getenv("WLD_FLOAT_NO_TARGET") == nullptr)
		{
			PresentTargetDesc desc;
			desc.NativeWindow = m_Window->GetNativeWindow();
			desc.Width = m_Window->GetWidth();
			desc.Height = m_Window->GetHeight();
			desc.DebugName = "Float:" + m_Panel;
			m_Target = Renderer::CreatePresentTarget(desc);
		}
		WLD_CORE_INFO("[float] independent window recreated for backend '{0}': {1}",
			Renderer::GetBackendName(), m_Panel);
	}

	void FloatWindowHost::SetHidden(bool hidden)
	{
		m_Hidden = hidden;
		if (hidden)
		{
			Wui::WuiTextFocus::Get().BeginContextFrame(&m_Context);
			Wui::WuiAccessibility::Get().ClearWindow("float:" + m_Panel);
			Wui::WuiScriptedInput::Get().ClearWindow("float:" + m_Panel);
		}
		if (!m_Window)
			return;
		m_PressSeenInWindow = false;
		m_TabPressArmed = false;
		m_PressedTab.clear();
		if (hidden)
		{
			m_Window->SetVisible(false);
		}
		else
		{
			m_Window->SetShouldClose(false);
			m_Window->SetVisible(true);
		}
	}

	void FloatWindowHost::Focus()
	{
		if (m_Window)
			m_Window->Focus();
	}

	void FloatWindowHost::ShowWithoutActivation()
	{
		m_Hidden = false;
		if (!m_Window)
			return;
		m_Window->SetShouldClose(false);
		m_Window->SetVisibleNoActivate(true);
	}

	bool FloatWindowHost::IsFocused() const
	{
		if (!m_Window || m_Hidden)
			return false;
		return m_Window->IsFocused();
	}


	const std::string& FloatWindowHost::ActivePanel() const
	{
		static const std::string empty;
		return m_Active < m_Panels.size() ? m_Panels[m_Active] : empty;
	}

	bool FloatWindowHost::Contains(const std::string& panel) const
	{
		return std::find(m_Panels.begin(), m_Panels.end(), panel) != m_Panels.end();
	}

	bool FloatWindowHost::AddPanel(const std::string& panel, bool activate)
	{
		if (panel.empty() || Contains(panel))
			return false;
		if (m_Panels.empty())
		{
			// The shell has already moved the old panel scopes out of this host.
			// Reuse the native window, but remount input even if the same panel returns.
			const auto oldKey = "float:" + m_Panel;
			Wui::WuiScriptedInput::Get().ClearWindow(oldKey);
			Wui::WuiAccessibility::Get().ClearWindow(oldKey);
			m_Context.SetWindowKey({});
			m_Panel = panel;
			m_Title = TitleOf(panel);
			m_MenuOpen = m_TabPressArmed = m_TabDragActive = m_TabDropHighlight = false;
			m_CloseRequest.clear();
			m_PendingTabDrag.clear();
			m_PressedTab.clear();
			m_PendingCapture.clear();
			const auto key = "float:" + m_Panel;
			m_Context.SetWindowKey(key);
			if (m_Window)
			{
				m_Window->SetWindowKey(key);
				m_Window->SetTitle(m_Title);
			}
		}
		m_Panels.push_back(panel);
		if (activate)
			m_Active = m_Panels.size() - 1;
		WLD_CORE_INFO("[float] panel '{0}' added to independent window '{1}' ({2} tabs)",
			panel, m_Panel, m_Panels.size());
		return true;
	}

	bool FloatWindowHost::RemovePanel(const std::string& panel)
	{
		auto it = std::find(m_Panels.begin(), m_Panels.end(), panel);
		if (it == m_Panels.end())
			return false;
		const size_t index = static_cast<size_t>(it - m_Panels.begin());
		const bool ownerRemoved = panel == m_Panel;
		m_Panels.erase(it);
		if (m_Panels.empty())
			m_Active = 0;
		else if (index < m_Active)
			--m_Active;
		else if (m_Active >= m_Panels.size())
			m_Active = m_Panels.size() - 1;
		if (ownerRemoved && !m_Panels.empty())
		{
			const auto oldKey = "float:" + m_Panel;
			Wui::WuiScriptedInput::Get().ClearWindow(oldKey);
			Wui::WuiAccessibility::Get().ClearWindow(oldKey);
			m_Panel = m_Panels.front();
			const auto key = "float:" + m_Panel;
			m_Context.SetWindowKey(key);
			m_Title = TitleOf(ActivePanel());
			if (m_Window)
			{
				m_Window->SetWindowKey(key);
				m_Window->SetTitle(m_Title);
			}
		}
		WLD_CORE_INFO("[float] panel '{0}' removed from independent window '{1}' ({2} tabs left)",
			panel, m_Panel, m_Panels.size());
		return true;
	}

	bool FloatWindowHost::MovePanelTo(const std::string& panel, size_t index)
	{
		auto it = std::find(m_Panels.begin(), m_Panels.end(), panel);
		if (it == m_Panels.end() || m_Panels.empty())
			return false;
		const bool wasActive = ActivePanel() == panel;
		const size_t from = static_cast<size_t>(it - m_Panels.begin());
		const size_t target = std::min(index, m_Panels.size() - 1);
		if (from == target)
			return true;
		m_Panels.erase(it);
		m_Panels.insert(m_Panels.begin() + static_cast<std::ptrdiff_t>(target), panel);
		if (wasActive)
			m_Active = target;
		else if (from < m_Active && target >= m_Active)
			--m_Active;
		else if (from > m_Active && target <= m_Active)
			++m_Active;
		return true;
	}

	bool FloatWindowHost::ActivatePanel(const std::string& panel)
	{
		auto it = std::find(m_Panels.begin(), m_Panels.end(), panel);
		if (it == m_Panels.end())
			return false;
		m_Active = static_cast<size_t>(it - m_Panels.begin());
		return true;
	}

	std::string FloatWindowHost::TakeCloseRequest()
	{
		std::string request = std::move(m_CloseRequest);
		m_CloseRequest.clear();
		return request;
	}

	std::string FloatWindowHost::TakePendingTabDrag()
	{
		std::string request = std::move(m_PendingTabDrag);
		m_PendingTabDrag.clear();
		return request;
	}

	glm::vec2 FloatWindowHost::TakePendingTabDragGrab() const
	{
		return m_TabDragGrab * Wui::UiScale();
	}

	std::string FloatWindowHost::TitleOf(const std::string& panel) const
	{
		return m_Callbacks.Title ? m_Callbacks.Title(panel) : panel;
	}

	void FloatWindowHost::RenderWindowMenu(Wui::WuiContext& ctx, const Wui::WuiRect& bar)
	{
		const Wui::WuiTheme& theme = m_Callbacks.Theme;
		const Wui::WuiId menuId = Wui::HashId("float.window.menu");
		const std::string panel = ActivePanel();
		Wui::Label(ctx, { bar.X + 6.0f, bar.Y + 4.0f }, "M",
			m_MenuOpen || ctx.IsHovered(bar) ? theme.Text : theme.TextMuted, 13.0f);
		if (ctx.IsClicked(bar))
		{
			m_MenuOpen = !m_MenuOpen;
			if (m_MenuOpen)
				ctx.OpenPopup(menuId);
			else
				ctx.ClosePopup(menuId);
		}
		if (!m_MenuOpen)
			return;

		const Wui::WuiRect panelRect { bar.X, bar.Y + bar.H + 2.0f, 160.0f, 2 * 22.0f + 8.0f };
		ctx.PushOverlay();
		Wui::DrawPanelSurface(ctx, panelRect, theme);
		ctx.RegisterOverlayRect(panelRect);
		const bool canAttach = !m_Callbacks.CanAttach || m_Callbacks.CanAttach(panel);
		if (Wui::MenuItem(ctx, Wui::HashId("float.window.menu.dock"),
			{ panelRect.X + 4.0f, panelRect.Y + 4.0f, panelRect.W - 8.0f, 22.0f }, "Attach to Top Bar", canAttach, theme))
		{
			m_MenuOpen = false;
			ctx.CloseAllPopups();
			if (m_Callbacks.DockToMain)
				m_Callbacks.DockToMain(panel);
		}
		if (Wui::MenuItem(ctx, Wui::HashId("float.window.menu.close"),
			{ panelRect.X + 4.0f, panelRect.Y + 26.0f, panelRect.W - 8.0f, 22.0f }, "Close Window", true, theme))
		{
			m_MenuOpen = false;
			ctx.CloseAllPopups();
			if (m_Callbacks.CloseWindow)
				m_Callbacks.CloseWindow(panel);
		}
		ctx.ClosePopupsOnOutsideClick({ menuId }, panelRect);
		ctx.PopOverlay();
	}

	void FloatWindowHost::RenderTabBar(Wui::WuiContext& ctx, const Wui::WuiRect& area)
	{
		const Wui::WuiTheme& theme = m_Callbacks.Theme;
		constexpr float tabH = 24.0f;

		const float tabTop = area.Y;
		Wui::PanelBackground(ctx, { area.X, tabTop, area.W, tabH }, theme.PanelHeader);
		if (m_TabDropHighlight)
			Wui::PanelBackground(ctx, { area.X, tabTop, area.W, tabH }, { 0.3f, 0.5f, 0.9f, 0.55f });

		std::string closeRequest;
		float lastTabEnd = area.X + 4.0f;
		if (!m_Panels.empty())
		{
			std::vector<Wui::DockTab> tabs;
			tabs.reserve(m_Panels.size());
			for (size_t i = 0; i < m_Panels.size(); ++i)
				tabs.push_back({ Wui::HashId(("float.tab." + m_Panels[i]).c_str()), TitleOf(m_Panels[i]), i == m_Active });
			const Wui::DockTabBarResult bar = Wui::DockTabBar(ctx,
				{ area.X, tabTop, std::max(0.0f, area.W - 102.0f), tabH }, tabs, theme);
			if (bar.Clicked >= 0)
				m_Active = static_cast<size_t>(bar.Clicked);
			if (bar.Closed >= 0)
				closeRequest = m_Panels[static_cast<size_t>(bar.Closed)];
			if (!m_TabDragActive && m_PressSeenInWindow && bar.DragStart >= 0
				&& ctx.Input().MouseClicked[0])
			{
				m_TabPressArmed = true;
				m_PressedTab = m_Panels[static_cast<size_t>(bar.DragStart)];
				m_TabPressPos = ctx.Input().MousePos;
				m_TabDragGrab = ctx.Input().MousePos;
				POINT global { 0, 0 };
				GetCursorPos(&global);
				m_TabPressGlobal = { static_cast<float>(global.x), static_cast<float>(global.y) };
				m_TabPressGlobalValid = true;
			}
			const float width = std::min(150.0f,
				std::max(1.0f, (area.W - 8.0f) / static_cast<float>(m_Panels.size())));
			lastTabEnd = area.X + 4.0f + width * static_cast<float>(m_Panels.size());
		}

		const Wui::WindowControl control = Wui::WindowControls(ctx,
			{ area.X + area.W - 102.0f, tabTop, 102.0f, tabH }, theme, m_Window->IsMaximized());
		if (control == Wui::WindowControl::Minimize)
			m_Window->Minimize();
		else if (control == Wui::WindowControl::Maximize)
			m_Window->MaximizeOrRestore();
		else if (control == Wui::WindowControl::Close)
			m_Window->SetShouldClose(true);
		else if (!m_TabDragActive && ctx.Input().MouseClicked[0] && m_PressSeenInWindow
			&& ctx.IsHovered({ lastTabEnd, tabTop,
				std::max(0.0f, area.W - lastTabEnd - 110.0f), tabH }))
		{
			m_PressedTab = m_Panels.empty() ? std::string() : m_Panels.front();
			m_TabPressArmed = true;
			m_TabPressPos = ctx.Input().MousePos;
			m_TabDragGrab = ctx.Input().MousePos;
			POINT global { 0, 0 };
			GetCursorPos(&global);
			m_TabPressGlobal = { static_cast<float>(global.x), static_cast<float>(global.y) };
			m_TabPressGlobalValid = true;
		}

		if (m_TabPressArmed)
		{
			if (!ctx.Input().MouseDown[0])
			{
				m_TabPressArmed = false;
				m_PressedTab.clear();
			}
			else
			{
				float moved = glm::length(ctx.Input().MousePos - m_TabPressPos);
				if (m_TabPressGlobalValid)
				{
					POINT global { 0, 0 };
					GetCursorPos(&global);
					moved = std::max(moved, glm::length(glm::vec2(
						static_cast<float>(global.x), static_cast<float>(global.y)) - m_TabPressGlobal));
				}
				if (moved > 3.0f)
				{
					m_TabPressArmed = false;
					m_PendingTabDrag = m_PressedTab;
					if (m_Callbacks.TabDragStart)
						m_Callbacks.TabDragStart(m_PressedTab);
					m_PressedTab.clear();
				}
			}
		}

		const Wui::WuiRect content { area.X, tabTop + tabH, area.W, std::max(0.0f, area.H - tabH) };
		if (!m_Panels.empty() && m_Callbacks.Content)
			m_Callbacks.Content(ctx, content, ActivePanel());

		if (m_Window && !m_Window->IsMaximized())
		{
			const float gripSize = 14.0f;
			const Wui::WuiRect grip { area.X + area.W - gripSize, area.Y + area.H - gripSize, gripSize, gripSize };
			const bool gripHovered = ctx.IsHovered(grip);
			if (gripHovered || m_CornerResizing)
			{
				ctx.SetCursor(Wui::WuiCursor::ResizeNWSE);
				ctx.Commands().push_back({ Wui::WuiDrawKind::Rect, grip, theme.ButtonHover, 2.0f });
			}
			const Wui::WuiColor gripCol = (gripHovered || m_CornerResizing) ? theme.Text : theme.BorderStrong;
			Wui::LineSegment(ctx, { grip.X + 9.0f, grip.Y + 12.0f }, { grip.X + 12.0f, grip.Y + 9.0f }, gripCol, 1.2f);
			Wui::LineSegment(ctx, { grip.X + 5.0f, grip.Y + 12.0f }, { grip.X + 12.0f, grip.Y + 5.0f }, gripCol, 1.2f);
			Wui::LineSegment(ctx, { grip.X + 1.0f, grip.Y + 12.0f }, { grip.X + 12.0f, grip.Y + 1.0f }, gripCol, 1.2f);

			if (ctx.Input().MouseClicked[0] && gripHovered)
			{
				m_CornerResizing = true;
				POINT global { 0, 0 };
				GetCursorPos(&global);
				m_CornerResizeStartMouse = { static_cast<float>(global.x), static_cast<float>(global.y) };
				m_CornerResizeStartSize = { static_cast<float>(m_Window->GetWidth()), static_cast<float>(m_Window->GetHeight()) };
			}
			if (m_CornerResizing && (GetAsyncKeyState(VK_LBUTTON) & 0x8000))
			{
				POINT global { 0, 0 };
				GetCursorPos(&global);
				const glm::vec2 curMouse { static_cast<float>(global.x), static_cast<float>(global.y) };
				const glm::vec2 delta = curMouse - m_CornerResizeStartMouse;
				const uint32_t newW = static_cast<uint32_t>(std::max(240.0f, m_CornerResizeStartSize.x + delta.x));
				const uint32_t newH = static_cast<uint32_t>(std::max(160.0f, m_CornerResizeStartSize.y + delta.y));
				SetClientSize(newW, newH);
			}
			if (m_CornerResizing && !(GetAsyncKeyState(VK_LBUTTON) & 0x8000))
			{
				m_CornerResizing = false;
			}
		}

		if (!closeRequest.empty())
			m_CloseRequest = closeRequest;
	}

	void FloatWindowHost::OnEvent(Event& e)
	{
		EventDispatcher dispatcher(e);
		dispatcher.Dispatch<KeyPressedEvent>([&](KeyPressedEvent& ev)
			{ m_Backend.LocalKey(static_cast<uint32_t>(ev.GetKeyCode()), true, ev.GetRepeatCount() > 0); return false; });
		dispatcher.Dispatch<KeyReleasedEvent>([&](KeyReleasedEvent& ev)
			{ m_Backend.LocalKey(static_cast<uint32_t>(ev.GetKeyCode()), false, false); return false; });
		dispatcher.Dispatch<KeyTypedEvent>([&](KeyTypedEvent& ev)
			{ m_Backend.LocalChar(static_cast<uint32_t>(ev.GetKeyCode())); return false; });
		dispatcher.Dispatch<MouseButtonPressedEvent>([&](MouseButtonPressedEvent& ev)
			{ m_PressSeenInWindow = true; m_Backend.LocalMouseButton(ev.GetMouseButton(), true); return false; });
		dispatcher.Dispatch<MouseButtonReleasedEvent>([&](MouseButtonReleasedEvent& ev)
			{ m_Backend.LocalMouseButton(ev.GetMouseButton(), false); m_PressSeenInWindow = false; return false; });
		dispatcher.Dispatch<MouseMovedEvent>([&](MouseMovedEvent& ev)
			{ m_Backend.LocalMouseMove(ev.GetX(), ev.GetY()); return false; });
		dispatcher.Dispatch<MouseScrolledEvent>([&](MouseScrolledEvent& ev)
			{ m_Backend.LocalMouseScroll(ev.GetXOffset(), ev.GetYOffset()); return false; });
	}
}
