#include "wldpch.h"
#include "WUI/Shell/FloatWindowHost.h"
#include "WUI/Common/AssetReferenceField.h"
#include "WUI/Common/PanelTargets.h"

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
		for (auto& page : m_Layout.Floating) page.Group = m_Key;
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
		const std::string previous = oldId;
		if (auto* page = m_Layout.FindFloat(previous)) page->Panel = newId;
		else if (auto* group = TabGroup(m_Layout.Root, previous))
			std::replace(group->Panels.begin(), group->Panels.end(), previous, newId);
		else return;
		Wui::WuiAccessibility::Get().ClearPanel(m_Key, previous);
		if (m_CloseRequest == previous) m_CloseRequest = newId;
		if (m_LastRootPanel == previous) m_LastRootPanel = newId;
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
				m_CornerResizing = false;
			}
			RenderTabBar(m_Context, { 0, 0, viewport.x, viewport.y });
			Editor::FinishAssetFields(m_Context);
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
		m_CornerResizing = m_PressSeenInWindow = false;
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
		const auto rootCount = m_Panels.size();
		m_Active = 0;
		// Each leaf keeps its own selection. Remember which leaf had keyboard
		// focus while an independent page is covering the whole workspace.
		if (const auto* group = TabGroup(m_Layout.Root, preferred))
			m_LastRootPanel = group->Panels[group->Active];
		if (!m_Layout.IsActive(m_LastRootPanel))
		{
			const auto first = std::find_if(m_Panels.begin(), m_Panels.end(),
				[&](const auto& id) { return m_Layout.IsActive(id); });
			m_LastRootPanel = first == m_Panels.end() ? std::string() : *first;
		}
		if (rootCount)
			m_Active = static_cast<size_t>(std::find(m_Panels.begin(), m_Panels.end(), m_LastRootPanel) - m_Panels.begin());

		for (auto& page : m_Layout.Floating)
		{
			page.Attached = true;
			page.Group = m_Key;
			if (page.GroupActive) m_Active = m_Panels.size();
			m_Panels.push_back(page.Panel);
		}
		if (!rootCount && !m_Layout.Floating.empty())
			m_Layout.Floating[m_Active].GroupActive = true;
	}

	void FloatWindowHost::ForgetPanel(const std::string& panel)
	{
		if (m_CloseRequest == panel) m_CloseRequest.clear();
		if (m_LastRootPanel == panel) m_LastRootPanel.clear();
		Wui::WuiAccessibility::Get().ClearPanel(m_Key, panel);
	}

	void FloatWindowHost::SetLayout(Wui::DockLayout layout)
	{
		std::unordered_set<std::string> seen;
		const bool emptyRoot = layout.Root.IsTabs() && layout.Root.Panels.empty() && layout.Root.Children.empty();
		if (!emptyRoot && !CheckGroups(layout.Root, seen))
		{
			WLD_CORE_WARN("[float] ignoring invalid dock tree for '{0}'", m_Key);
			return;
		}
		bool active = false;
		for (const auto& page : layout.Floating)
		{
			if (page.Panel.empty() || !seen.insert(page.Panel).second || (page.GroupActive && active))
			{
				WLD_CORE_WARN("[float] ignoring invalid top tabs for '{0}'", m_Key);
				return;
			}
			active |= page.GroupActive;
		}
		if (Empty() && !seen.empty())
		{
			// The previous window's panel scopes were transferred before it
			// was parked. Expire even a request for the same short ID on reuse.
			ResetInteraction();
			Wui::WuiScriptedInput::Get().ClearWindow(m_Key);
			m_Context.SetWindowKey({});
			m_Key = "float:" + (emptyRoot ? layout.Floating.front().Panel : layout.FirstPanel());
			m_Context.SetWindowKey(m_Key);
			++m_Generation;
			m_CloseRequest.clear();
			m_LastRootPanel.clear();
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
		if (m_Layout.IsFloating(previous) && (!m_Callbacks.CanAttach || m_Callbacks.CanAttach(panel)))
		{
			m_Layout.Floating.push_back({ panel, ScreenRect(), true, m_Key, false });
		}
		else if (m_Layout.FirstPanel().empty())
			m_Layout.Root.Panels.push_back(panel);
		else
		{
			const auto anchor = m_Layout.Contains(previous) ? previous : m_LastRootPanel;
			if (!m_Layout.AddTab(panel, anchor, Wui::DropZone::Center)) return false;
			if (!activate) m_Layout.Activate(anchor);
		}
		SyncPanels(previous);
		return !activate || ActivatePanel(panel);
	}

	bool FloatWindowHost::RemovePanel(const std::string& panel)
	{
		const std::string id = panel;
		std::string preferred = ActivePanel();
		if (m_Layout.IsFloating(id))
		{
			auto& pages = m_Layout.Floating;
			const auto it = std::find_if(pages.begin(), pages.end(), [&](const auto& entry) { return entry.Panel == id; });
			const auto next = pages.erase(it);
			if (preferred == id && !pages.empty())
				(next == pages.end() ? pages.back() : *next).GroupActive = true;
		}
		else
		{
			if (preferred == id) preferred = m_Layout.FindSibling(id);
			if (!RemoveFromGroup(m_Layout, id)) return false;
		}
		ForgetPanel(id);
		SyncPanels(preferred);
		UpdateTitle();
		return true;
	}

	bool FloatWindowHost::MovePanelTo(const std::string& panel, size_t index)
	{
		const auto it = std::find(m_Panels.begin(), m_Panels.end(), panel);
		if (it == m_Panels.end()) return false;
		const size_t from = static_cast<size_t>(it - m_Panels.begin());
		const size_t to = std::min(index, m_Panels.size() - 1);
		if (from == to) return true;
		const size_t rootCount = m_Panels.size() - m_Layout.Floating.size();
		if ((from < rootCount) != (to < rootCount)) return false;
		if (from >= rootCount)
		{
			auto& pages = m_Layout.Floating;
			auto moving = std::move(pages[from - rootCount]);
			pages.erase(pages.begin() + (from - rootCount));
			pages.insert(pages.begin() + (to - rootCount), std::move(moving));
			SyncPanels(ActivePanel());
			return true;
		}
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
		if (m_Layout.IsFloating(anchor))
		{
			if (zone != Wui::DropZone::Center || (m_Callbacks.CanAttach && !m_Callbacks.CanAttach(id))) return false;
			if (id == anchor) return ActivatePanel(id);
			auto next = m_Layout;
			if (next.Contains(id) && !RemoveFromGroup(next, id)) return false;
			auto& pages = next.Floating;
			pages.erase(std::remove_if(pages.begin(), pages.end(), [&](const auto& p) { return p.Panel == id; }), pages.end());
			auto it = std::find_if(pages.begin(), pages.end(), [&](const auto& p) { return p.Panel == anchor; });
			if (it == pages.end()) return false;
			pages.insert(it + 1, Wui::DockFloat{ id, ScreenRect(), true, m_Key, false });
			m_Layout = std::move(next);
			SyncPanels(anchor);
			return ActivatePanel(id);
		}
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
		auto& pages = next.Floating;
		pages.erase(std::remove_if(pages.begin(), pages.end(), [&](const auto& page) { return page.Panel == id; }), pages.end());
		if (!next.AddTab(id, anchor, zone)) return false;
		m_Layout = std::move(next);
		SyncPanels(id);
		return ActivatePanel(id);
	}

	bool FloatWindowHost::ActivatePanel(const std::string& panel)
	{
		const auto it = std::find(m_Panels.begin(), m_Panels.end(), panel);
		if (it == m_Panels.end()) return false;
		if (!m_Layout.IsFloating(panel))
		{
			if (!m_Layout.Activate(panel)) return false;
			m_LastRootPanel = panel;
		}
		for (auto& page : m_Layout.Floating) page.GroupActive = page.Panel == panel;
		m_Active = static_cast<size_t>(it - m_Panels.begin());
		return true;
	}

	std::string FloatWindowHost::TakeCloseRequest()
	{
		std::string request = std::move(m_CloseRequest);
		m_CloseRequest.clear();
		return request;
	}

	std::string FloatWindowHost::TitleOf(const std::string& panel) const
	{
		return m_Callbacks.Title ? m_Callbacks.Title(panel) : panel;
	}

	void FloatWindowHost::RenderTabBar(Wui::WuiContext& ctx, const Wui::WuiRect& area)
	{
		const Wui::WuiTheme& theme = m_Callbacks.Theme;
		constexpr float tabH = 24.0f;
		constexpr float controlsW = 102.0f; // WindowControls has three 34-unit buttons.
		constexpr float captionReserve = 32.0f;
		const float tabTop = area.Y;
		const Wui::WuiRect title { area.X, tabTop, std::max(0.0f, area.W - controlsW), tabH };
		Wui::PanelBackground(ctx, { area.X, tabTop, area.W, tabH }, theme.PanelHeader);

		const bool compact = m_Layout.Root.IsTabs() && m_Layout.Floating.empty();
		const bool hasWorkspace = !m_Layout.FirstPanel().empty();
		const bool canOpen = !m_CornerResizing && !ctx.IsDragActive(nullptr) && !ctx.Input().MouseDown[0]
			&& !ctx.Modal() && !ctx.HasOpenPopup();
		const bool keyboard = canOpen && !ctx.IsTextInputActive() && ctx.Input().Shift && ctx.WasKeyPressed(KeyCodes::F10);
		auto open = [&](const std::string& panel, glm::vec2 position, bool byKey) {
			if (!m_Callbacks.TabMenu || ctx.HasOpenPopup()) return;
			ctx.SetTooltip({});
			const auto mouse = ctx.Input().MousePos;
			ctx.Input().MousePos = position;
			m_Callbacks.TabMenu(ctx, panel, byKey);
			ctx.Input().MousePos = mouse;
		};
		auto context = [&](Wui::WuiId id, const Wui::WuiRect& rect, const std::string& panel) {
			const auto right = ctx.RouteActionTarget(id, rect, "context-release", true, 0, 1);
			if (canOpen && right.Held && ctx.IsHovered(rect))
				Wui::HighlightOutline(ctx, rect, theme.FocusRing, theme.Radius, 1);
			if (canOpen && right.Activated) open(panel, right.ReleasePosition, false);
			else if (keyboard && ctx.Focus() == id) open(panel, { rect.X, rect.Y + rect.H }, true);
		};
		auto select = [&](const std::string& panel) {
			if (panel != ActivePanel() && ActivatePanel(panel) && m_Callbacks.SelectionChanged)
				m_Callbacks.SelectionChanged();
		};

		float stripX = title.X;
		const float titleEnd = title.X + title.W;
		if (!compact && hasWorkspace)
		{
			const auto label = Wui::Tr("workspace.workspace", "Workspace");
			const float available = std::max(0.0f, title.W - captionReserve - (m_Layout.Floating.empty() ? 8.0f : 40.0f));
			const auto width = std::min(available, std::max(64.0f, std::ceil(ctx.MeasureTextWidth(label, 12.5f)) + 16.0f));
			if (width > 0.0f)
			{
				const Wui::WuiRect fixed { title.X + 4.0f, title.Y + 2.0f, width, title.H - 4.0f };
				const auto id = Wui::HashId("float.window.workspace");
				const bool active = !m_Layout.IsFloating(ActivePanel());
				Wui::AttachTag(ctx, fixed, label, active, false, theme);
				ctx.RegisterFocusable(id, fixed);
				const auto workspace = ctx.RouteActionTarget(id, fixed, "attach-tag");
				if (Wui::TrackDockPress(ctx, workspace) == Wui::DockMotion::Still && workspace.Activated)
				{
					ctx.SetFocus(id);
					select(m_LastRootPanel);
				}
				Wui::DrawFocusRing(ctx, fixed, id, theme);
				PanelTargets::Access(id, fixed, "attach-tag", label, true, active ? "active" : "inactive");
				context(id, fixed, {});
				stripX = fixed.X + fixed.W + 4.0f;
			}
		}

		// A single unsplit group can share the title strip. Once an independent
		// page is added, the dock tree (including a single leaf) lives below it.
		std::vector<Wui::DockTab> tabs;
		const auto count = compact ? m_Layout.Root.Panels.size() : m_Layout.Floating.size();
		auto panelAt = [&](size_t i) -> const std::string& {
			return compact ? m_Layout.Root.Panels[i] : m_Layout.Floating[i].Panel;
		};
		tabs.reserve(count);
		for (size_t i = 0; i < count; ++i)
		{
			const auto& panel = panelAt(i);
			tabs.push_back({ Wui::HashId(("float.tab." + panel).c_str()), TitleOf(panel), panel == ActivePanel() });
		}
		constexpr float minimum = 68.0f;
		const float tabWidth = std::max(0.0f, titleEnd - stripX - captionReserve);
		// In overflow the menu must remain outside the contiguous drop strip.
		// Put the move handle before the tabs, leaving the menu at the far end.
		const bool leadingCaption = tabs.size() > 1 && tabWidth < 8.0f + minimum * static_cast<float>(tabs.size());
		const Wui::WuiRect tabArea { leadingCaption ? titleEnd - tabWidth : stripX, title.Y, tabWidth, tabH };
		const auto bar = Wui::DockTabBar(ctx, tabArea, tabs, theme, tabH, 150.0f, minimum);
		std::vector<std::pair<std::string, Wui::WuiRect>> visible;
		float captionX = stripX;
		for (size_t i = 0; i < bar.TabRects.size(); ++i)
		{
			const auto& rect = bar.TabRects[i];
			if (rect.W <= 0 || rect.H <= 0) continue;
			const auto& panel = panelAt(i);
			visible.emplace_back(panel, rect);
			captionX = std::max(captionX, rect.X + rect.W);
			if (compact && m_Callbacks.TabRect) m_Callbacks.TabRect(m_Key, panel, rect);
			context(tabs[i].Id, rect, panel);
			if (bar.Hovered == static_cast<int>(i) && !ctx.HasOpenPopup() && !ctx.Input().MouseDown[0]
				&& ctx.Input().MousePos.x < rect.X + rect.W - 20.0f && m_Callbacks.CanDuplicate)
			{
				const auto hint = m_Callbacks.CanDuplicate(panel)
					? Wui::Tr("workspace.drag.copy_hint", "Drag to move. Ctrl+drag to open another view or tool.")
					: Wui::Tr("workspace.drag.single_hint", "Drag to move. Only one instance is available.");
				Wui::Tooltip(ctx, rect, tabs[i].Title + "\n" + hint);
			}
		}
		if (bar.DragStart >= 0 && m_Callbacks.TabDragStart)
			m_Callbacks.TabDragStart(ctx, panelAt(static_cast<size_t>(bar.DragStart)), bar.PressPosition);
		if (bar.Clicked >= 0) select(panelAt(static_cast<size_t>(bar.Clicked)));
		std::string closeRequest;
		if (bar.Closed >= 0) closeRequest = panelAt(static_cast<size_t>(bar.Closed));

		float stripEnd = titleEnd;
		if (bar.OverflowRect.W > 0)
		{
			if (leadingCaption) stripEnd = bar.OverflowRect.X;
			else stripX = captionX = bar.OverflowRect.X + bar.OverflowRect.W;
		}
		if (m_Callbacks.Strip)
			m_Callbacks.Strip(ctx, { stripX, title.Y, std::max(0.0f, stripEnd - stripX), tabH }, visible);

		if (leadingCaption) captionX = stripX;
		const float captionEnd = leadingCaption ? tabArea.X : titleEnd;
		const Wui::WuiRect caption { captionX, title.Y, std::max(0.0f, captionEnd - captionX), title.H };
		const auto moveId = Wui::HashId("float.window.move");
		ctx.RegisterFocusable(moveId, caption);
		const auto move = ctx.RouteDragTarget(moveId, caption, "window-move");
		Wui::DrawFocusRing(ctx, caption, moveId, theme);
		PanelTargets::Access(moveId, caption, "window-move", m_Title, true);
		context(moveId, caption, {});
		if (keyboard && !ctx.Focus() && (compact || m_Layout.IsFloating(ActivePanel())))
			open(ActivePanel(), { stripX, title.Y + title.H }, true);
		const auto control = Wui::WindowControls(ctx,
			{ area.X + area.W - controlsW, tabTop, controlsW, tabH }, theme, m_Window->IsMaximized());
		if (control == Wui::WindowControl::Minimize)
			m_Window->Minimize();
		else if (control == Wui::WindowControl::Maximize)
			m_Window->MaximizeOrRestore();
		else if (control == Wui::WindowControl::Close)
			m_Window->SetShouldClose(true);
		else if (move.Pressed && move.Held && m_PressSeenInWindow && !m_CornerResizing &&
			!ctx.Modal() && !ctx.HasOpenPopup() && !ctx.IsDragActive(nullptr) && m_Callbacks.DragCaption)
		{
			ctx.ConsumePointerClick();
			m_Callbacks.DragCaption(ctx, move.PressPosition);
			m_Backend.LocalCancelHeldButtons();
			m_PressSeenInWindow = false;
		}

		const Wui::WuiRect content { area.X, tabTop + tabH, area.W, std::max(0.0f, area.H - tabH) };
		if (!compact && hasWorkspace && !m_Layout.IsFloating(ActivePanel()) && m_Callbacks.SplitContent)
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

			const auto resize = ctx.RouteDragTarget(Wui::HashId("float.window.resize"), grip, "window-resize");
			if (!ctx.HasOpenPopup() && resize.Pressed && resize.Held)
			{
				m_CornerResizing = true;
				POINT global { 0, 0 };
				GetCursorPos(&global);
				m_CornerResizeStartMouse = { static_cast<float>(global.x), static_cast<float>(global.y) };
				m_CornerResizeStartSize = { static_cast<float>(m_Window->GetWidth()), static_cast<float>(m_Window->GetHeight()) };
			}
			if (resize.Cancelled || resize.Released || ctx.WasKeyPressed(KeyCodes::Escape)) m_CornerResizing = false;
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
