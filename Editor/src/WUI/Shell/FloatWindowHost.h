#pragma once

#include "World/Core/Window.h"
#include "World/Renderer/Renderer.h"
#include "World/WUI/WuiContext.h"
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
		};

		FloatWindowHost(std::string panel, std::string title, const Wui::WuiRect& screenRect, Callbacks callbacks);
		~FloatWindowHost();

		FloatWindowHost(const FloatWindowHost&) = delete;
		FloatWindowHost& operator=(const FloatWindowHost&) = delete;

		Wui::WuiContext& Context() { return m_Context; }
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
		void RecreateWindow();
		bool IsFocused() const;

		bool Render();
		Wui::WuiRect ScreenRect() const;
		void SetScreenPosition(float x, float y);
		Window* NativeWindow() const { return m_Window; }
		void Focus();

	private:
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

		std::string m_Panel;
		std::string m_Title;
		std::vector<std::string> m_Panels;
		size_t m_Active = 0;
		std::string m_CloseRequest;
		std::string m_AttachRequest;
		std::string m_PendingTabDrag;
		std::string m_PressedTab;
		bool m_TabPressArmed = false;
		glm::vec2 m_TabPressPos { 0, 0 };
		glm::vec2 m_TabDragGrab { 0, 0 };
		glm::vec2 m_TabPressGlobal { 0, 0 };
		bool m_TabPressGlobalValid = false;
		bool m_TabDropHighlight = false;
		bool m_PressSeenInWindow = false;
		bool m_TabDragActive = false;
		bool m_Hidden = false;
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
