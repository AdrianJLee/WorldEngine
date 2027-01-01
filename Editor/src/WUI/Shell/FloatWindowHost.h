#pragma once

#include "World/Core/Window.h"
#include "World/Renderer/Renderer.h"
#include "World/WUI/WuiContext.h"
#include "World/WUI/WuiDock.h"
#include "World/WUI/WuiRhiBackend.h"
#include "World/WUI/WuiWidgets.h"

#include <functional>
#include <string>
#include <vector>

namespace World
{
	class FloatWindowHost
	{
	public:
		struct Callbacks
		{
			Wui::WuiTheme Theme;
			std::function<std::string(const std::string&)> Title;
			std::function<void(Wui::WuiContext&, const Wui::WuiRect&, const std::string&)> Content;
			std::function<void(const std::string& panel)> TabDragStart;
			std::function<void(const std::string& panel)> DockToMain;
			std::function<void(const std::string& panel)> CloseWindow;
			std::function<bool(const std::string& panel)> CanAttach;
			std::function<void(Wui::WuiContext&, const Wui::WuiRect&, Wui::DockLayout&)> SplitContent;
			std::function<void(Wui::WuiContext&)> Overlay;
			std::function<void(const std::string& panel)> TabMenu;
			std::function<bool()> BlockInput;
			std::function<bool(const std::string& windowKey)> SuppressKeyboard;
			std::function<void(const std::string& key, const std::string& panel, const Wui::WuiRect& rect)> TabRect;
		};

		FloatWindowHost(std::string panel, std::string title, const Wui::WuiRect& screenRect, Callbacks callbacks);
		~FloatWindowHost();

		FloatWindowHost(const FloatWindowHost&) = delete;
		FloatWindowHost& operator=(const FloatWindowHost&) = delete;

		Wui::WuiContext& Context() { return m_Context; }
		std::string Key() const { return m_Key; }
		void SetKey(const std::string& key);
		uint64_t Generation() const { return m_Generation; }
		Wui::DockLayout& Layout() { return m_Layout; }
		const Wui::DockLayout& Layout() const { return m_Layout; }
		void SetLayout(Wui::DockLayout layout);
		bool DockPanel(const std::string& panel, const std::string& target, Wui::DropZone zone);
		const std::string& Panel() const { return ActivePanel(); }
		const std::string& ActivePanel() const;
		const std::vector<std::string>& Panels() const { return m_Panels; }
		void RequestCapture(const std::string& path) { m_PendingCapture = path; }
		void SetClientSize(uint32_t width, uint32_t height);
		PresentTarget* GetPresentTarget() const { return m_Target; }
		bool Contains(const std::string& panel) const;
		bool Empty() const { return m_Panels.empty(); }
		bool AddPanel(const std::string& panel, bool activate = true);
		bool RemovePanel(const std::string& panel);
		void RenamePanel(const std::string& oldId, const std::string& newId);
		bool MovePanelTo(const std::string& panel, size_t index);
		bool ActivatePanel(const std::string& panel);
		std::string TakeCloseRequest();
		std::string TakeAttachRequest();
		std::string TakePendingTabDrag();
		glm::vec2 TakePendingTabDragGrab() const;
		void SetTabDropHighlight(bool highlighted) { m_TabDropHighlight = highlighted; }
		void SetTabDragActive(bool active) { m_TabDragActive = active; }
		bool IsHidden() const { return m_Hidden; }
		void SetHidden(bool hidden);
		void ShowWithoutActivation();
		void ReleasePresentation();
		void RecreateWindow();
		bool IsFocused() const;

		bool Render();
		void PeekWindowInput(Wui::WuiInputState& out, glm::vec2 viewport, bool focused)
		{
			Wui::ScopedWindowDpi dpi(m_Window ? m_Window->GetPlatformWindowHandle() : nullptr);
			m_Backend.PeekWindowInput(out, viewport, focused);
		}
		Wui::WuiRect ScreenRect() const;
		void SetScreenPosition(float x, float y);
		Window* NativeWindow() const { return m_Window; }
		void Focus();

	private:
		void MountWindow(const Wui::WuiRect& bounds);
		void ResetInteraction();
		void SyncPanels(std::string preferred);
		void UpdateTitle();
		void ForgetPanel(const std::string& panel);
		void OnEvent(Event& e);
		void RenderTabBar(Wui::WuiContext& ctx, const Wui::WuiRect& area);
		void RenderWindowMenu(Wui::WuiContext& ctx);
		void DismissWindowMenu();
		void CaptureScreenSequence(float width, float height);
		int m_CaptureFrame = 0;
		int m_CaptureWritten = 0;
		std::string m_PendingCapture;
		std::string m_MenuPanel;
		glm::vec2 m_MenuPosition {};
		std::string TitleOf(const std::string& panel) const;

		std::string m_Key;
		uint64_t m_Generation = 1;
		uint64_t m_RetryWindowAt = 0;
		std::string m_Title;
		Wui::DockLayout m_Layout;
		std::vector<std::string> m_Panels;
		size_t m_Active = 0;
		std::string m_CloseRequest;
		std::string m_AttachRequest;
		std::string m_PendingTabDrag;
		std::string m_PressedTab;
		bool m_TabPressArmed = false;
		glm::vec2 m_TabPressPos { 0, 0 };
		glm::vec2 m_TabDragGrab { 0, 0 };
		bool m_TabDropHighlight = false;
		bool m_PressSeenInWindow = false;
		bool m_TabDragActive = false;
		bool m_Hidden = false;
		bool m_Suspended = false;
		bool m_CornerResizing = false;
		glm::vec2 m_CornerResizeStartMouse { 0, 0 };
		glm::vec2 m_CornerResizeStartSize { 0, 0 };
		Callbacks m_Callbacks;
		Window* m_Window = nullptr;
		PresentTarget* m_Target = nullptr;
		Wui::WuiContext m_Context;
		Wui::WuiRhiBackend m_Backend;
	};
}
