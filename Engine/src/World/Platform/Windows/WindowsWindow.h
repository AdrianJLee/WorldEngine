#pragma once
#include "World/Core/Window.h"

#include <GLFW/glfw3.h>
#include <optional>

namespace World
{
	class WindowsWindow :public Window
	{
	public:
		WindowsWindow(const WindowProps& props);
		WindowsWindow(const WindowProps& props, GLFWwindow* shareWindow, bool auxiliary);
		virtual ~WindowsWindow();

		void OnUpdate() override;


		inline uint32_t GetWidth() const override
		{
			if (m_Window && glfwGetWindowAttrib(m_Window, GLFW_ICONIFIED))
				return 0;
			return m_Data.Width;
		}
		inline uint32_t GetHeight() const override
		{
			if (m_Window && glfwGetWindowAttrib(m_Window, GLFW_ICONIFIED))
				return 0;
			return m_Data.Height;
		}

		//Window attributtes
		inline void SetEventCallback(const EventCallbackFn& callback) override { m_Data.EventCallback = callback; }
		void SetVsync(bool enabled) override;
		bool IsVsync() const override;

		inline virtual void* GetNativeWindow() const override { return m_Window; };
		void* GetPlatformWindowHandle() const override;

		void MakeCurrent() override;
		void SwapBuffers() override;
		void SetPosition(int x, int y) override;
		void GetPosition(int* x, int* y) const override;
		void SetSize(uint32_t width, uint32_t height) override;
		void SetTitle(const std::string& title) override;
		std::string GetTitle() const override;
		void SetResizable(bool resizable) override;
		bool IsResizable() const override;
		void SetFullscreen(bool fullscreen) override;
		bool IsFullscreen() const override;
		bool ShouldClose() const override;
		void SetShouldClose(bool shouldClose) override;
		void Focus() override;
		void SetVisible(bool visible) override;
		void SetVisibleNoActivate(bool visible) override;
		void BeginSystemDrag() override;
		void SetSystemDragDropHint(const glm::vec4& zoneScreenRect) override;
		void SetFrameless(bool frameless) override;
		bool IsFrameless() const override;
		void Minimize() override;
		void MaximizeOrRestore() override;
		bool IsMaximized() const override;
		bool IsMinimized() const override;
		bool CanPresent() const override;

		std::string GetClipboardText() const override;
		void SetClipboardText(const std::string& text) override;
		bool IsFocused() const override;
		bool IsForegroundApp() const override;
		void SetCursorLocked(bool locked) override;
		bool IsCursorLocked() const override { return m_CursorLocked; }
		void SetCursorPosition(double x, double y) override;
		void SetCursorVisible(bool visible) override;
		bool IsCursorVisible() const override { return m_CursorVisible; }
		void SyncCursorState() override;

		void SetImeEnabled(bool enabled) override;
		bool IsImeEnabled() const override;
		void SyncImeState() override;
		void SetWindowKey(std::string key) override { m_WindowKey = std::move(key); }
		const std::string& GetWindowKey() const override { return m_WindowKey; }

		static void SyncAllImeStates();

		std::vector<std::string> ConsumeDroppedFiles() override;
		std::vector<std::string> TakeFileDrops(const std::function<bool(int, int)>& accepts);

	private:
		virtual void Init(const WindowProps& props);
		virtual void Shutdown();
	private:
		std::string m_WindowKey = "main";
		GLFWwindow* m_Window = nullptr;
		bool m_CursorLocked = false;
		bool m_CursorVisible = true;
		class GraphicsContext* m_Context = nullptr;
		bool m_Auxiliary = false;
		bool m_HasGLContext = true;
		bool m_ForceHidden = false;
		bool m_PresentationEnabled = true;
		bool m_Resizable = true;
		bool m_Fullscreen = false;
		int m_WindowedX = 0;
		int m_WindowedY = 0;
		uint32_t m_WindowedWidth = 1280;
		uint32_t m_WindowedHeight = 720;
		bool m_HasWindowedBounds = false;
		GLFWwindow* m_ShareWindow = nullptr;
		WNDPROC m_PrevWndProc = nullptr;
		struct FileDrop
		{
			POINT Point {};
			std::vector<std::string> Paths;
		};
		std::vector<FileDrop> m_DroppedFiles;
		bool m_Frameless = false;
		glm::vec4 m_DragDropZone { 0.0f, 0.0f, 0.0f, 0.0f };
		HWND m_DropHint = nullptr;
		void ShowDropHint(const glm::vec4& screenRect);
		void HideDropHint();
		static LRESULT CALLBACK StaticWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
		LRESULT HitTestNc(LPARAM lParam);
		int ResizeBorderPixels() const override;
		void EnsureFramelessResizableStyle();
		void UpdateCursorClip();
		LRESULT HandleDroppedFiles(WPARAM wParam);

		struct WindowData
		{
			std::string Title;
			unsigned int Width, Height;
			bool VSync = false;
			bool Auxiliary = false;
			std::optional<glm::vec2> ButtonPosition;

			EventCallbackFn EventCallback;
		};

		WindowData m_Data;
	};
}
