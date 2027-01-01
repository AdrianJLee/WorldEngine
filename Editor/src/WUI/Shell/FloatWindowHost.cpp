#include "wldpch.h"
#include "WUI/Shell/FloatWindowHost.h"
#include "WUI/Common/AssetReferenceField.h"

#include "World/Core/Application.h"
#include "World/Core/KeyCodes.h"
#include "World/Events/ApplicationEvent.h"
#include "World/Events/KeyEvent.h"
#include "World/Events/MouseEvent.h"
#include "World/UI/UiHost.h"
#include "World/WUI/Widgets/WuiChrome.h"
#include "World/WUI/Widgets/WuiModal.h"
#include "World/WUI/WuiAccessibility.h"
#include "World/WUI/WuiLocalization.h"
#include "World/WUI/WuiScriptedInput.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <memory>
#include <stdexcept>
#include <unordered_set>

namespace World
{
	namespace
	{
		// Material workspaces need room for the document commands, page
		// selector, tools, and one usable image or a scrollable settings page.
		void FitMaterialClient(const std::string& panel, uint32_t& width, uint32_t& height)
		{
			if (panel.rfind("material:", 0) != 0 && panel.rfind("material-local:", 0) != 0) return;
			const float scale = std::max(1.f, Wui::UiScale());
			width = std::max(width, static_cast<uint32_t>(std::ceil(288.f * scale)));
			height = std::max(height, static_cast<uint32_t>(std::ceil(304.f * scale)));
		}

		const auto kWindowMenu = Wui::HashId("float.window.menu");
		const auto kWindowAttach = Wui::HashId("float.window.menu.dock");
		const auto kWindowClose = Wui::HashId("float.window.menu.close");

		struct MainContextScope
		{
			Window* Main = Application::HasInstance() ? &Application::Get().GetWindow() : nullptr;
			~MainContextScope() { if (Main) Main->MakeCurrent(); }
		};

		Wui::DockNode* TabGroup(Wui::DockNode& node, const std::string& panel)
		{
			if (node.IsTabs())
				return std::find(node.Panels.begin(), node.Panels.end(), panel) != node.Panels.end() ? &node : nullptr;
			for (auto& child : node.Children)
				if (auto* group = TabGroup(child, panel)) return group;
			return nullptr;
		}

		bool CheckGroups(Wui::DockNode& node, std::unordered_set<std::string>& seen)
		{
			if (node.IsTabs())
			{
				if (node.Panels.empty() || !node.Children.empty()) return false;
				for (const auto& panel : node.Panels)
					if (panel.empty() || !seen.insert(panel).second) return false;
				node.Active = std::min(node.Active, node.Panels.size() - 1);
				return true;
			}
			if (node.Children.size() < 2 || !node.Panels.empty() ||
				!std::isfinite(node.Ratio) || node.Ratio <= 0 || node.Ratio >= 1) return false;
			for (auto& child : node.Children)
				if (!CheckGroups(child, seen)) return false;
			return true;
		}

		// Removing an earlier sibling must not change the group's visible tab.
		bool RemoveFromGroup(Wui::DockLayout& layout, const std::string& panel)
		{
			const auto* group = TabGroup(layout.Root, panel);
			if (!group || group->Active >= group->Panels.size()) return false;
			const std::string active = group->Panels[group->Active];
			if (!layout.RemoveTab(panel)) return false;
			if (active != panel) layout.Activate(active);
			return true;
		}
	}

	FloatWindowHost::FloatWindowHost(std::string panel, std::string title, const Wui::WuiRect& screenRect, Callbacks callbacks)
		: m_Key("float:" + panel), m_Title(std::move(title)), m_Callbacks(std::move(callbacks))
	{
		m_Context.SetDeferredPresentation(true);
		m_Context.SetWindowKey(m_Key);
		if (!panel.empty())
		{
			m_Layout.Root.Panels.push_back(panel);
			m_Panels.push_back(std::move(panel));
		}
		m_Context.GetClipboard = [this](std::string& out)
		{
			if (!m_Window) return false;
			out = m_Window->GetClipboardText();
			return !out.empty();
		};
		m_Context.SetClipboard = [this](std::string_view text)
		{
			if (!m_Window) return false;
			m_Window->SetClipboardText(std::string(text));
			return true;
		};
		MountWindow(screenRect);
	}

	void FloatWindowHost::MountWindow(const Wui::WuiRect& bounds)
	{
		MainContextScope restore;
		const WindowProps props(m_Title, static_cast<uint32_t>(std::max(1.0f, bounds.W)),
			static_cast<uint32_t>(std::max(1.0f, bounds.H)), true);
		auto window = std::unique_ptr<Window>(Window::CreateAuxiliary(props, restore.Main));
		if (!window) throw std::runtime_error("Could not create workspace window " + m_Key);
		window->SetWindowKey(m_Key);
		window->SetPosition(static_cast<int>(bounds.X), static_cast<int>(bounds.Y));
		window->SetVsync(false);
		if (m_Hidden) window->SetVisible(false);
		window->SetEventCallback(WLD_BIND_EVENT_FN(FloatWindowHost::OnEvent));
		if (restore.Main) restore.Main->MakeCurrent();

		PresentTarget* target = nullptr;
		if (!std::getenv("WLD_FLOAT_NO_TARGET"))
		{
			PresentTargetDesc desc;
			desc.NativeWindow = window->GetNativeWindow();
			desc.Width = window->GetWidth();
			desc.Height = window->GetHeight();
			desc.DebugName = m_Key;
			target = Renderer::CreatePresentTarget(desc);
			if (!target) throw std::runtime_error("Could not create presentation target for " + m_Key);
		}
		// Stage the replacement first. A failed native allocation must leave
		// a valid window for the shell to recover or close.
		if (m_Window)
		{
			m_Window->SetEventCallback({});
			delete m_Window;
		}
		m_Window = window.release();
		m_Target = target;
		Wui::ScopedWindowDpi dpi(m_Window->GetPlatformWindowHandle());
		m_Backend.UseLocalInput({ static_cast<float>(m_Window->GetWidth()), static_cast<float>(m_Window->GetHeight()) });
		m_Backend.SetCursorWindow(m_Window->GetNativeWindow());
		WLD_CORE_INFO("[float] mounted '{0}' ({1}x{2})", m_Key, m_Window->GetWidth(), m_Window->GetHeight());
	}

	void FloatWindowHost::SetKey(const std::string& key)
	{
		if (key.empty() || key == m_Key) return;
		// Until first presentation a new host's provisional short key may
		// still belong to another live window. Never flush that window's queue.
		if (m_Context.PresentedFrame()) Wui::WuiScriptedInput::Get().ClearWindow(m_Key);
		m_Key = key;
		m_Context.SetWindowKey(m_Key);
		if (m_Window) m_Window->SetWindowKey(m_Key);
	}

	void FloatWindowHost::UpdateTitle()
	{
		if (Empty()) return;
		const auto title = TitleOf(ActivePanel());
		if (title == m_Title) return;
		m_Title = title;
		if (m_Window) m_Window->SetTitle(m_Title);
	}

	void FloatWindowHost::RenamePanel(const std::string& oldId, const std::string& newId)
	{
		if (newId.empty() || Contains(newId)) return;
		auto* group = TabGroup(m_Layout.Root, oldId);
		if (!group) return;
		const std::string previous = oldId;
		Wui::WuiAccessibility::Get().ClearPanel(m_Key, previous);
		for (auto* id : { &m_CloseRequest, &m_AttachRequest, &m_PendingTabDrag, &m_PressedTab, &m_MenuPanel })
			if (*id == previous) *id = newId;
		std::replace(group->Panels.begin(), group->Panels.end(), previous, newId);
		std::replace(m_Panels.begin(), m_Panels.end(), previous, newId);
		UpdateTitle();
	}

	void FloatWindowHost::ReleasePresentation()
	{
		MainContextScope restore;
		if (m_Window) m_Window->MakeCurrent();
		m_Context.PresentFrame(false);
		if (m_Target)
		{
			Renderer::DestroyPresentTarget(m_Target);
			m_Target = nullptr;
		}
		m_Backend.ReleaseDeviceResources();
	}

	FloatWindowHost::~FloatWindowHost()
	{
		if (m_Window) m_Window->SetEventCallback({});
		Wui::WuiScriptedInput::Get().ClearWindow(m_Key);
		ReleasePresentation();
		delete m_Window;
		m_Window = nullptr;
	}

	bool FloatWindowHost::Render()
	{
		if (!m_Window) return true;
		auto takeClose = [&]() {
			if (!m_Window->ShouldClose()) return false;
			// The shell owns save/cancel and the eventual teardown. Do not
			// issue another native close while that decision is pending.
			m_Window->SetShouldClose(false);
			m_CloseRequest.clear();
			m_AttachRequest.clear();
			m_PendingTabDrag.clear();
			return true;
		};
		if (takeClose()) return false;
		if (m_Hidden) return true;
		if (!m_Window->CanPresent())
		{
			if (!m_Suspended)
			{
				ResetInteraction();
				Wui::WuiAccessibility::Get().ClearWindow(m_Key);
				Wui::WuiScriptedInput::Get().ClearWindow(m_Key);
				m_Suspended = true;
			}
			return true;
		}
		m_Suspended = false;
		if (m_RetryWindowAt && GetTickCount64() >= m_RetryWindowAt) RecreateWindow();
		if (!m_Target || std::getenv("WLD_FLOAT_NO_RENDER")) return true;

		Wui::ScopedWindowDpi dpi(m_Window->GetPlatformWindowHandle());
		MainContextScope restore;
		bool backendFrame = false, building = false, presenting = false;
		try
		{
			UpdateTitle();
			auto width = m_Window->GetWidth(), height = m_Window->GetHeight();
			if (width < 8 || height < 8) return true;
			FitMaterialClient(ActivePanel(), width, height);
			if (!m_Window->IsMaximized() && (width > m_Window->GetWidth() || height > m_Window->GetHeight()))
				m_Window->SetSize(width, height);
			if (restore.Main) restore.Main->MakeCurrent();

			const glm::vec2 size { static_cast<float>(m_Window->GetWidth()), static_cast<float>(m_Window->GetHeight()) };
			m_Backend.SetViewportSize(size);
			Wui::WuiInputState input;
			if (!m_Backend.BeginFrame(input)) return true;
			backendFrame = true;
			if (m_Window->IsCursorLocked()) UiPlatformInputSampler::SuppressPointer(input);
			if (!m_Window->IsFocused()) UiPlatformInputSampler::SuppressKeyboard(input);
			Wui::WuiScriptedInput::Get().Apply(m_Key, input);
			if (m_Callbacks.SuppressKeyboard && m_Callbacks.SuppressKeyboard(m_Key))
				UiPlatformInputSampler::SuppressKeyboard(input);
			if (!input.MouseDown[0]) m_PressSeenInWindow = false;
			const auto viewport = input.ViewportSize;
			m_Context.BeginFrame(input);
			building = true;
			// BeginFrame opened a deferred accessibility candidate for this
			// mount. Only PresentFrame(true) may replace its last published tree.
			Wui::WuiAccessibility::Get().BeginFrame(m_Key, viewport);
			const bool block = m_Callbacks.BlockInput && m_Callbacks.BlockInput();
			Wui::WuiInputState overlayInput;
			if (block)
			{
				Wui::BeginModalInputBlock(m_Context);
				overlayInput = std::move(m_Context.Input());
				m_Context.Input() = {};
				m_Context.Input().ViewportSize = viewport;
				m_Context.Input().SourceMount = overlayInput.SourceMount;
				m_Context.Input().FPS = overlayInput.FPS;
				m_TabPressArmed = m_CornerResizing = false;
				m_PressedTab.clear();
			}
			RenderTabBar(m_Context, { 0, 0, viewport.x, viewport.y });
			Editor::FinishAssetFields(m_Context);
			RenderWindowMenu(m_Context);
			if (block)
			{
				Wui::EndModalInputBlock(m_Context);
				m_Context.Input() = std::move(overlayInput);
			}
			if (m_Callbacks.Overlay) m_Callbacks.Overlay(m_Context);
			Wui::DrawTooltip(m_Context, m_Callbacks.Theme);
			building = false;
			m_Context.EndFrame();

			const auto before = Renderer::PresentedUiCount(m_Target);
			bool submitted = false;
			if (!m_Window->ShouldClose() && m_Window->CanPresent() && !m_Hidden)
			{
				Renderer::ResizePresentTarget(m_Target, m_Window->GetWidth(), m_Window->GetHeight());
				m_Window->MakeCurrent();
				if (Renderer::BeginFramePresent(m_Target))
				{
					presenting = true;
					m_Backend.Render(m_Context.Commands(), m_Context.OverlayCommands());
					submitted = m_Backend.Submitted();
					if (submitted)
					{
						if (!m_PendingCapture.empty())
						{
							Renderer::RequestPresentCapture(m_Target, m_PendingCapture, m_Window->GetWidth(), m_Window->GetHeight());
							m_PendingCapture.clear();
						}
						Renderer::FlushPresentCaptures();
					}
					presenting = false;
					Renderer::EndFramePresent(m_Target);
				}
			}
			backendFrame = false;
			m_Backend.EndFrame(m_Context.Cursor());
			if (submitted)
			{
				if (const char* capturePrefix = std::getenv("WLD_CAPTURE_FLOAT"))
				{
					static int frameCount = 0;
					if (++frameCount == 120)
						Renderer::CaptureDefaultFramebuffer(std::string(capturePrefix) + ActivePanel() + ".ppm",
							static_cast<uint32_t>(size.x), static_cast<uint32_t>(size.y));
				}
				CaptureScreenSequence(size.x, size.y);
				m_Window->SwapBuffers();
			}
			m_Context.PresentFrame(submitted && Renderer::PresentedUiCount(m_Target) != before);
			m_Window->SyncImeState();
		}
		catch (const std::exception& error)
		{
			WLD_CORE_ERROR("[float] frame failed for '{0}': {1}", m_Key, error.what());
			if (presenting) Renderer::EndFramePresent(m_Target);
			if (building)
			{
				m_Context.SetBindingScope(0);
				m_Context.SetEditBinding({});
				m_Context.SetPanelId({});
				try { m_Context.EndFrame(); }
				catch (const std::exception& endError)
				{
					WLD_CORE_ERROR("[float] frame cleanup failed for '{0}': {1}", m_Key, endError.what());
				}
			}
			if (backendFrame) m_Backend.EndFrame();
			m_Context.PresentFrame(false);
		}
		return !takeClose();
	}

	void FloatWindowHost::SetClientSize(uint32_t width, uint32_t height)
	{
		if (!m_Window)
			return;
		Wui::ScopedWindowDpi dpi(m_Window->GetPlatformWindowHandle());
		FitMaterialClient(ActivePanel(), width, height);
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
		stem.reserve(ActivePanel().size());
		for (char c : ActivePanel())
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

	void FloatWindowHost::ResetInteraction()
	{
		m_TabPressArmed = m_TabDragActive = m_TabDropHighlight = m_CornerResizing = m_PressSeenInWindow = false;
		m_PressedTab.clear();
		m_PendingTabDrag.clear();
		m_MenuPanel.clear();
		m_Context.EndDrag();
		m_Context.CloseAllPopups();
		m_Context.SetFocus(0);
		m_Context.SetTextInputActive(false);
		Wui::WuiTextFocus::Get().ReleaseContext(&m_Context);
		m_Backend.LocalCancelHeldButtons();
		if (m_Window)
		{
			if (m_Window->IsCursorLocked()) m_Window->SetCursorLocked(false);
			if (!m_Window->IsCursorVisible()) m_Window->SetCursorVisible(true);
			const auto hwnd = static_cast<HWND>(m_Window->GetPlatformWindowHandle());
			if (hwnd && GetCapture() == hwnd) ReleaseCapture();
			m_Window->SyncImeState();
		}
	}

	void FloatWindowHost::RecreateWindow()
	{
		const auto bounds = ScreenRect();
		const bool minimized = m_Window && m_Window->IsMinimized();
		const bool maximized = m_Window && m_Window->IsMaximized();
		ResetInteraction();
		Wui::WuiScriptedInput::Get().ClearWindow(m_Key);
		// The shell transfers panel scopes out before the old mount is retired.
		if (m_Target) ReleasePresentation();
		try
		{
			MountWindow(bounds);
			m_RetryWindowAt = 0;
		}
		catch (const std::exception& error)
		{
			// Keep the old HWND, its close path and the workspace alive. Other
			// windows must still remount even if this display is unavailable.
			if (!m_RetryWindowAt)
				WLD_CORE_ERROR("[float] could not remount '{0}', will retry: {1}", m_Key, error.what());
			m_RetryWindowAt = GetTickCount64() + 1000;
			return;
		}
		++m_Generation;
		m_Context.SetWindowKey({});
		m_Context.SetWindowKey(m_Key);
		Wui::WuiInputState discard;
		m_Backend.PeekWindowInput(discard, {}, false);
		if (!m_Hidden)
		{
			if (maximized && !m_Window->IsMaximized()) m_Window->MaximizeOrRestore();
			if (minimized) m_Window->Minimize();
		}
	}

	void FloatWindowHost::SetHidden(bool hidden)
	{
		m_Hidden = hidden;
		if (hidden)
		{
			ResetInteraction();
			m_CloseRequest.clear();
			m_AttachRequest.clear();
			m_PendingCapture.clear();
			m_Context.PresentFrame(false);
			if (m_Context.PresentedFrame())
			{
				Wui::WuiAccessibility::Get().ClearWindow(m_Key);
				Wui::WuiScriptedInput::Get().ClearWindow(m_Key);
			}
		}
		if (!m_Window) return;
		m_Window->SetShouldClose(false);
		m_Window->SetVisible(!hidden);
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

	void FloatWindowHost::SyncPanels(std::string preferred)
	{
		m_Layout.AllPanels(&m_Panels);
		m_Active = 0;
		if (Empty()) return;
		// The tree owns the active tab of each leaf. The host only chooses
		// which leaf supplies the title and the default command destination.
		if (const auto* group = TabGroup(m_Layout.Root, preferred))
			preferred = group->Panels[std::min(group->Active, group->Panels.size() - 1)];
		if (!m_Layout.IsActive(preferred))
		{
			const auto first = std::find_if(m_Panels.begin(), m_Panels.end(),
				[&](const auto& id) { return m_Layout.IsActive(id); });
			if (first != m_Panels.end()) m_Active = static_cast<size_t>(first - m_Panels.begin());
		}
		else
			m_Active = static_cast<size_t>(std::find(m_Panels.begin(), m_Panels.end(), preferred) - m_Panels.begin());
	}

	void FloatWindowHost::ForgetPanel(const std::string& panel)
	{
		if (m_MenuPanel == panel) DismissWindowMenu();
		if (m_AttachRequest == panel) m_AttachRequest.clear();
		if (m_CloseRequest == panel) m_CloseRequest.clear();
		if (m_PendingTabDrag == panel) m_PendingTabDrag.clear();
		if (m_PressedTab == panel)
		{
			m_PressedTab.clear();
			m_TabPressArmed = false;
		}
		Wui::WuiAccessibility::Get().ClearPanel(m_Key, panel);
	}

	void FloatWindowHost::SetLayout(Wui::DockLayout layout)
	{
		std::unordered_set<std::string> seen;
		const bool empty = layout.Root.IsTabs() && layout.Root.Panels.empty() && layout.Root.Children.empty();
		if (!empty && !CheckGroups(layout.Root, seen))
		{
			WLD_CORE_WARN("[float] ignoring invalid dock tree for '{0}'", m_Key);
			return;
		}
		if (Empty() && !empty)
		{
			// The previous window's panel scopes were transferred before it
			// was parked. Expire even a request for the same short ID on reuse.
			ResetInteraction();
			Wui::WuiScriptedInput::Get().ClearWindow(m_Key);
			m_Context.SetWindowKey({});
			m_Key = "float:" + layout.FirstPanel();
			m_Context.SetWindowKey(m_Key);
			++m_Generation;
			m_CloseRequest.clear();
			m_AttachRequest.clear();
			m_PendingCapture.clear();
			Wui::WuiInputState discard;
			m_Backend.PeekWindowInput(discard, {}, false);
			if (m_Window)
			{
				m_Window->SetShouldClose(false);
				m_Window->SetWindowKey(m_Key);
			}
		}
		for (const auto& panel : m_Panels)
			if (seen.find(panel) == seen.end()) ForgetPanel(panel);
		m_Layout = std::move(layout);
		SyncPanels(ActivePanel());
		UpdateTitle();
	}

	bool FloatWindowHost::AddPanel(const std::string& panel, bool activate)
	{
		if (panel.empty() || Contains(panel)) return false;
		if (Empty())
		{
			Wui::DockLayout layout;
			layout.Root.Panels.push_back(panel);
			SetLayout(std::move(layout));
			return true;
		}
		const auto previous = ActivePanel();
		if (!m_Layout.AddTab(panel, previous, Wui::DropZone::Center)) return false;
		if (!activate) m_Layout.Activate(previous);
		SyncPanels(activate ? panel : previous);
		return true;
	}

	bool FloatWindowHost::RemovePanel(const std::string& panel)
	{
		const std::string id = panel;
		const std::string preferred = ActivePanel() == id ? m_Layout.FindSibling(id) : ActivePanel();
		if (!RemoveFromGroup(m_Layout, id)) return false;
		ForgetPanel(id);
		SyncPanels(preferred);
		return true;
	}

	bool FloatWindowHost::MovePanelTo(const std::string& panel, size_t index)
	{
		const auto it = std::find(m_Panels.begin(), m_Panels.end(), panel);
		if (it == m_Panels.end()) return false;
		const size_t from = static_cast<size_t>(it - m_Panels.begin());
		const size_t to = std::min(index, m_Panels.size() - 1);
		if (from == to) return true;
		auto next = m_Layout;
		const auto& anchor = m_Panels[to];
		const auto* destination = TabGroup(next.Root, anchor);
		if (!destination || destination->Active >= destination->Panels.size()) return false;
		const std::string selected = ActivePanel() == panel ? panel : destination->Panels[destination->Active];
		if (!RemoveFromGroup(next, panel)) return false;
		auto* group = TabGroup(next.Root, anchor);
		if (!group) return false;
		auto pos = std::find(group->Panels.begin(), group->Panels.end(), anchor);
		if (from < to) ++pos;
		group->Panels.insert(pos, panel);
		next.Activate(selected);
		m_Layout = std::move(next);
		SyncPanels(ActivePanel());
		return true;
	}

	bool FloatWindowHost::DockPanel(const std::string& panel, const std::string& target, Wui::DropZone zone)
	{
		if (panel.empty()) return false;
		if (Empty()) return target.empty() && AddPanel(panel);
		const std::string id = panel;
		std::string anchor = target.empty() ? ActivePanel() : target;
		auto* destination = TabGroup(m_Layout.Root, anchor);
		if (!destination) return false;
		if (zone == Wui::DropZone::Center && destination == TabGroup(m_Layout.Root, id))
		{
			const auto it = std::find(m_Panels.begin(), m_Panels.end(), anchor);
			return MovePanelTo(id, static_cast<size_t>(it - m_Panels.begin())) && ActivatePanel(id);
		}
		if (anchor == id)
		{
			anchor = m_Layout.FindSibling(id);
			if (anchor.empty()) return false;
		}
		// Removing the last tab collapses a split. Work on a copy so any
		// failed target lookup leaves the source layout and focus untouched.
		auto next = m_Layout;
		if (next.Contains(id) && !RemoveFromGroup(next, id)) return false;
		if (!next.AddTab(id, anchor, zone)) return false;
		m_Layout = std::move(next);
		SyncPanels(id);
		return true;
	}

	bool FloatWindowHost::ActivatePanel(const std::string& panel)
	{
		const auto it = std::find(m_Panels.begin(), m_Panels.end(), panel);
		if (it == m_Panels.end() || !m_Layout.Activate(panel)) return false;
		m_Active = static_cast<size_t>(it - m_Panels.begin());
		return true;
	}

	std::string FloatWindowHost::TakeCloseRequest()
	{
		std::string request = std::move(m_CloseRequest);
		m_CloseRequest.clear();
		return request;
	}

	std::string FloatWindowHost::TakeAttachRequest()
	{
		std::string request = std::move(m_AttachRequest);
		m_AttachRequest.clear();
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
		return m_TabDragGrab;
	}

	std::string FloatWindowHost::TitleOf(const std::string& panel) const
	{
		return m_Callbacks.Title ? m_Callbacks.Title(panel) : panel;
	}

	void FloatWindowHost::DismissWindowMenu()
	{
		if (m_Context.IsPopupOpen(kWindowMenu)) m_Context.ClosePopup(kWindowMenu);
		m_MenuPanel.clear();
	}

	void FloatWindowHost::RenderWindowMenu(Wui::WuiContext& ctx)
	{
		if (m_MenuPanel.empty()) return;
		if (!ctx.IsPopupOpen(kWindowMenu) || ctx.Modal() || !Contains(m_MenuPanel))
		{
			DismissWindowMenu();
			return;
		}
		const auto& theme = m_Callbacks.Theme;
		const bool canAttach = !m_Callbacks.CanAttach || m_Callbacks.CanAttach(m_MenuPanel);
		const auto panelBefore = ctx.PanelId();
		ctx.SetPanelId(m_MenuPanel);
		Wui::WuiRect frame;
		if (Wui::BeginContextMenu(ctx, kWindowMenu, m_MenuPosition, 224, 4, &frame, theme))
		{
			auto title = Wui::ContextMenuNextItem(ctx, theme.ControlHeight);
			title.X += theme.Pad;
			title.W = std::max(0.0f, title.W - 2 * theme.Pad);
			Wui::LiteralLabel(ctx, title, TitleOf(m_MenuPanel), theme.TextMuted, theme.FontSizeSmall);
			Wui::AutoPopupSeparator(ctx, theme, 8);
			const auto attachRow = Wui::ContextMenuNextItem(ctx, theme.ControlHeight);
			const bool attach = Wui::MenuCommand(ctx, kWindowAttach, attachRow,
				Wui::Tr("menu.float.attach", "Attach window to top bar"), theme, "locate", {}, canAttach);
			if (!canAttach)
				Wui::Tooltip(ctx, attachRow, Wui::Tr("menu.float.attach_disabled", "Only independent panels can be attached to the top bar."));
			const bool close = Wui::MenuCommand(ctx, kWindowClose, Wui::ContextMenuNextItem(ctx, theme.ControlHeight),
				m_Panels.size() > 1 ? Wui::Tr("menu.float.close_tab", "Close tab") :
					Wui::Tr("menu.float.close_window", "Close window"), theme, "clear");
			// Both operations can remove this host. Only the shell, after
			// Render() has returned, may mutate the floating-window list.
			if (attach || close)
			{
				if (attach) m_AttachRequest = m_MenuPanel;
				else m_CloseRequest = m_MenuPanel;
				ctx.ClosePopup(kWindowMenu);
			}
			Wui::EndContextMenu(ctx, kWindowMenu, frame, theme);
		}
		ctx.SetPanelId(panelBefore);
		if (!ctx.IsPopupOpen(kWindowMenu)) m_MenuPanel.clear();
	}

	void FloatWindowHost::RenderTabBar(Wui::WuiContext& ctx, const Wui::WuiRect& area)
	{
		const Wui::WuiTheme& theme = m_Callbacks.Theme;
		constexpr float tabH = 24.0f;
		constexpr float controlsW = 102.0f; // WindowControls has three 34-unit buttons.
		constexpr float maxTabW = 150.0f, minTabW = 68.0f;
		const bool split = !m_Layout.Root.IsTabs();
		const float tabTop = area.Y;
		const Wui::WuiRect title { area.X, tabTop, std::max(0.0f, area.W - controlsW), tabH };
		Wui::PanelBackground(ctx, { area.X, tabTop, area.W, tabH }, theme.PanelHeader);
		const bool canOpen = !m_TabPressArmed && !m_TabDragActive && !m_CornerResizing &&
			!ctx.IsDragActive(nullptr) && !ctx.Input().MouseDown[0] && !ctx.Modal() && !ctx.HasOpenPopup();
		const bool keyboard = canOpen && !ctx.IsTextInputActive() && ctx.Input().Shift && ctx.WasKeyPressed(KeyCodes::F10);
		auto open = [&](const std::string& panel, glm::vec2 position, bool byKey) {
			ctx.SetTooltip({});
			if (m_Callbacks.TabMenu)
			{
				const auto mouse = ctx.Input().MousePos;
				ctx.Input().MousePos = position;
				m_Callbacks.TabMenu(panel);
				ctx.Input().MousePos = mouse;
				return;
			}
			m_MenuPanel = panel;
			m_MenuPosition = position;
			ctx.OpenPopup(kWindowMenu);
			ctx.SetFocus(byKey ? (!m_Callbacks.CanAttach || m_Callbacks.CanAttach(panel) ? kWindowAttach : kWindowClose) : 0);
		};

		std::string closeRequest;
		float lastTabEnd = area.X;
		if (split)
			Wui::LiteralLabel(ctx, { title.X + 8, title.Y, std::max(0.0f, title.W - 16), title.H },
				m_Title, theme.Text, theme.FontSizeBody);
		else if (!Empty() && title.W > 0)
		{
			std::vector<Wui::DockTab> tabs;
			tabs.reserve(m_Panels.size());
			for (size_t i = 0; i < m_Panels.size(); ++i)
				tabs.push_back({ Wui::HashId(("float.tab." + m_Panels[i]).c_str()), TitleOf(m_Panels[i]), i == m_Active });

			// Keep a draggable caption even when the overflow menu is visible.
			const float tabWidth = std::max(0.0f, title.W - 24.0f);
			const float minimum = std::min(minTabW, std::max(1.0f, tabWidth - 36.0f));
			const Wui::WuiRect tabArea { area.X, tabTop, tabWidth, tabH };
			const auto bar = Wui::DockTabBar(ctx, tabArea, tabs, theme, tabH, maxTabW, minimum);
			// Mirror the visible slots for the right-button targets. DockTabBar
			// retains exclusive ownership of left-button select and close.
			const size_t visible = tabs.size() - static_cast<size_t>(bar.OverflowCount);
			const size_t start = m_Active >= visible ? m_Active + 1 - visible : 0;
			const float slots = static_cast<float>(visible);
			const float width = std::min(maxTabW, bar.OverflowCount ?
				std::max(minimum, tabArea.W - 36.0f) / slots : std::max(1.0f, (tabArea.W - 8.0f) / slots));
			lastTabEnd = bar.OverflowCount ? tabArea.X + tabArea.W : tabArea.X + 4 + slots * width;
			for (size_t slot = 0; slot < visible; ++slot)
			{
				const size_t index = start + slot;
				const Wui::WuiRect tab = Wui::IntersectRect(tabArea,
					{ tabArea.X + 4 + static_cast<float>(slot) * width, tabTop + 2, width, tabH - 2 });
				if (m_Callbacks.TabRect && tab.W > 0 && tab.H > 0)
					m_Callbacks.TabRect(m_Key, m_Panels[index], tab);
				const auto hit = ctx.RouteActionTarget(tabs[index].Id, tab, "context-release", true, 0, 1);
				if (canOpen && hit.Held && ctx.IsHovered(tab))
					Wui::HighlightOutline(ctx, tab, theme.FocusRing, theme.Radius, 1);
				if (canOpen && hit.Activated)
					open(m_Panels[index], hit.ReleasePosition, false);
				else if (keyboard && ctx.Focus() == tabs[index].Id)
					open(m_Panels[index], { tab.X, tab.Y + tab.H }, true);
			}
			if (bar.Clicked >= 0) ActivatePanel(m_Panels[static_cast<size_t>(bar.Clicked)]);
			if (bar.Closed >= 0) closeRequest = m_Panels[static_cast<size_t>(bar.Closed)];
			if (!m_TabDragActive && bar.DragStart >= 0 && !ctx.Modal() && !ctx.HasOpenPopup())
			{
				m_TabPressArmed = true;
				m_PressedTab = m_Panels[static_cast<size_t>(bar.DragStart)];
				m_TabPressPos = ctx.Input().MousePos;
				float pressScale = Wui::UiScale();
				for (const auto& event : ctx.Input().Events)
					if (event.Kind == Wui::WuiEventKind::PointerDown && event.Code == 0)
					{
						m_TabPressPos = event.Position;
						pressScale = event.Scale;
					}
				// The shell may consume the drag after another window restored
				// its own scale. Save the grab point in physical pixels now.
				m_TabDragGrab = m_TabPressPos * pressScale;
			}
		}

		const Wui::WuiRect caption { lastTabEnd, title.Y, std::max(0.0f, title.X + title.W - lastTabEnd), title.H };
		const auto background = ctx.RouteActionTarget(Wui::HashId("float.window.title"), caption,
			"context-release", !Empty(), Wui::HashId(ActivePanel().c_str()), 1);
		if (canOpen && background.Activated) open(ActivePanel(), background.ReleasePosition, false);
		const auto move = ctx.RouteDragTarget(Wui::HashId("float.window.move"), caption, "window-move");
		const auto control = Wui::WindowControls(ctx,
			{ area.X + area.W - controlsW, tabTop, controlsW, tabH }, theme, m_Window->IsMaximized());
		if (control == Wui::WindowControl::Minimize)
			m_Window->Minimize();
		else if (control == Wui::WindowControl::Maximize)
			m_Window->MaximizeOrRestore();
		else if (control == Wui::WindowControl::Close)
			m_Window->SetShouldClose(true);
		else if (move.Pressed && move.Held && m_PressSeenInWindow && !m_TabDragActive && !m_TabPressArmed &&
			!ctx.Modal() && !ctx.HasOpenPopup() && !ctx.IsDragActive(nullptr))
		{
			ctx.ConsumePointerClick();
			m_Window->BeginSystemDrag();
			m_Backend.LocalCancelHeldButtons();
			m_PressSeenInWindow = false;
		}

		if (m_TabPressArmed)
		{
			if (split || !ctx.Input().MouseDown[0] || ctx.WasKeyPressed(KeyCodes::Escape) || ctx.Modal() ||
				ctx.HasOpenPopup() || !Contains(m_PressedTab))
			{
				m_TabPressArmed = false;
				m_PressedTab.clear();
			}
			else if (glm::length(ctx.Input().MousePos - m_TabPressPos) > 4.0f)
			{
				m_TabPressArmed = false;
				m_PendingTabDrag = std::move(m_PressedTab);
				m_PressedTab.clear();
				ctx.ConsumePointerClick();
				if (m_Callbacks.TabDragStart) m_Callbacks.TabDragStart(m_PendingTabDrag);
			}
		}
		if (m_TabDropHighlight) Wui::DropZoneOverlay(ctx, title, 0.30f, theme.Radius);

		const Wui::WuiRect content { area.X, tabTop + tabH, area.W, std::max(0.0f, area.H - tabH) };
		if (split && m_Callbacks.SplitContent)
		{
			m_Callbacks.SplitContent(ctx, content, m_Layout);
			if (!m_Layout.IsActive(ActivePanel())) SyncPanels(ActivePanel());
		}
		else if (!Empty() && m_Callbacks.Content)
			m_Callbacks.Content(ctx, content, ActivePanel());

		if (m_Window && !m_Window->IsMaximized())
		{
			const float gripSize = 14.0f;
			const Wui::WuiRect grip { area.X + area.W - gripSize, area.Y + area.H - gripSize, gripSize, gripSize };
			const bool gripHovered = ctx.IsHovered(grip);
			if (gripHovered || m_CornerResizing)
			{
				ctx.SetCursor(Wui::WuiCursor::ResizeNWSE);
				Wui::PanelBackground(ctx, grip, theme.ButtonHover, theme.Radius);
			}
			const Wui::WuiColor gripCol = (gripHovered || m_CornerResizing) ? theme.Text : theme.BorderStrong;
			Wui::LineSegment(ctx, { grip.X + 9.0f, grip.Y + 12.0f }, { grip.X + 12.0f, grip.Y + 9.0f }, gripCol, 1.2f);
			Wui::LineSegment(ctx, { grip.X + 5.0f, grip.Y + 12.0f }, { grip.X + 12.0f, grip.Y + 5.0f }, gripCol, 1.2f);
			Wui::LineSegment(ctx, { grip.X + 1.0f, grip.Y + 12.0f }, { grip.X + 12.0f, grip.Y + 1.0f }, gripCol, 1.2f);

			if (!ctx.HasOpenPopup() && ctx.Input().MouseClicked[0] && gripHovered)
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
				const float scale = std::max(1.0f, Wui::UiScale());
				const uint32_t newW = static_cast<uint32_t>(std::max(std::ceil(240.0f * scale), m_CornerResizeStartSize.x + delta.x));
				const uint32_t newH = static_cast<uint32_t>(std::max(std::ceil(160.0f * scale), m_CornerResizeStartSize.y + delta.y));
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
		Wui::ScopedWindowDpi dpi(m_Window ? m_Window->GetPlatformWindowHandle() : nullptr);
		EventDispatcher dispatcher(e);
		dispatcher.Dispatch<KeyPressedEvent>([&](KeyPressedEvent& ev)
			{ m_Backend.LocalKey(static_cast<uint32_t>(ev.GetKeyCode()), true, ev.GetRepeatCount() > 0); return false; });
		dispatcher.Dispatch<KeyReleasedEvent>([&](KeyReleasedEvent& ev)
			{ m_Backend.LocalKey(static_cast<uint32_t>(ev.GetKeyCode()), false, false); return false; });
		dispatcher.Dispatch<KeyTypedEvent>([&](KeyTypedEvent& ev)
			{ m_Backend.LocalChar(static_cast<uint32_t>(ev.GetKeyCode())); return false; });
		dispatcher.Dispatch<WindowLostFocusEvent>([&](WindowLostFocusEvent&)
			{
				ResetInteraction();
				return false;
			});
		dispatcher.Dispatch<MouseButtonPressedEvent>([&](MouseButtonPressedEvent& ev)
			{
				if (ev.GetMouseButton() == 0) m_PressSeenInWindow = true;
				m_Backend.LocalMouseButton(ev, true);
				return false;
			});
		dispatcher.Dispatch<MouseButtonReleasedEvent>([&](MouseButtonReleasedEvent& ev)
			{
				m_Backend.LocalMouseButton(ev, false);
				if (ev.GetMouseButton() == 0) m_PressSeenInWindow = false;
				return false;
			});
		dispatcher.Dispatch<MouseMovedEvent>([&](MouseMovedEvent& ev)
			{ m_Backend.LocalMouseMove(ev.GetX(), ev.GetY()); return false; });
		dispatcher.Dispatch<MouseScrolledEvent>([&](MouseScrolledEvent& ev)
			{ m_Backend.LocalMouseScroll(ev.GetXOffset(), ev.GetYOffset()); return false; });
	}
}
