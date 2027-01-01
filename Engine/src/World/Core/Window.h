#pragma once
#include "wldpch.h"

#include "World/Core/Core.h"
#include "World/Core/Export.h"
#include "World/Events/Event.h"

#include <glm/glm.hpp>

#include <string>
#include <vector>

namespace World
{
	struct WindowProps
	{
		std::string Title;
		uint32_t Widdth;
		uint32_t Height;
		bool Frameless = false;

		WindowProps(const std::string& title = "World Engine",
			uint32_t width = 1280, uint32_t height = 720, bool frameless = false)
			: Title(title), Widdth(width), Height(height), Frameless(frameless)
		{

		}
	};

	class WLD_API Window
	{
	public:
		using EventCallbackFn = std::function<void(Event&)>;

		virtual ~Window() {}

		// Pump the platform thread once, even when no surface is drawable.
		virtual void OnUpdate() = 0;

		virtual uint32_t GetWidth() const = 0;

		virtual uint32_t GetHeight() const = 0;

		// Window attributes

		// Sets the event callback function
		virtual void SetEventCallback(const EventCallbackFn& callback) = 0;
		// Sets the VSync state
		virtual void SetVsync(bool enabled) = 0;
		// Gets the VSync state
		virtual bool IsVsync() const = 0;


		virtual void* GetNativeWindow() const = 0;
		virtual void* GetPlatformWindowHandle() const { return nullptr; }
		virtual int ResizeBorderPixels() const { return 0; }

		virtual void MakeCurrent() = 0;
		virtual void SwapBuffers() = 0;
		virtual void SetPosition(int x, int y) = 0;
		virtual void GetPosition(int* x, int* y) const = 0;
		virtual void SetSize(uint32_t width, uint32_t height) = 0;
		virtual void SetTitle(const std::string& title) { (void)title; }
		virtual std::string GetTitle() const { return std::string(); }
		virtual void SetResizable(bool resizable) { (void)resizable; }
		virtual bool IsResizable() const { return true; }
		virtual void SetFullscreen(bool fullscreen) { (void)fullscreen; }
		virtual bool IsFullscreen() const { return false; }
		virtual bool ShouldClose() const = 0;
		virtual void SetShouldClose(bool shouldClose) = 0;
		virtual void Focus() = 0;
		virtual void SetVisible(bool visible) = 0;
		virtual void SetVisibleNoActivate(bool visible) { SetVisible(visible); }
		virtual void BeginSystemDrag() = 0;
		virtual void SetSystemDragDropHint(const glm::vec4& zoneScreenRect)
		{
			(void)zoneScreenRect;
		}
		virtual void SetFrameless(bool frameless) = 0;
		virtual bool IsFrameless() const = 0;
		virtual void Minimize() = 0;
		virtual void MaximizeOrRestore() = 0;
		virtual bool IsMaximized() const = 0;
		virtual bool IsMinimized() const { return false; }

		virtual std::string GetClipboardText() const { return std::string(); }
		virtual void SetClipboardText(const std::string& text) { (void)text; }
		virtual bool IsFocused() const { return false; }
		virtual bool IsForegroundApp() const { return true; }
		virtual void SetCursorLocked(bool locked) { (void)locked; }
		virtual bool IsCursorLocked() const { return false; }
		virtual void SetCursorPosition(double x, double y) { (void)x; (void)y; }
		virtual void SetCursorVisible(bool visible) { (void)visible; }
		virtual bool IsCursorVisible() const { return true; }
		virtual void SyncCursorState() {}

		virtual void SetImeEnabled(bool enabled) { (void)enabled; }
		virtual bool IsImeEnabled() const { return false; }
		virtual void SyncImeState() {}
		virtual void SetWindowKey(std::string key) { (void)key; }
		virtual const std::string& GetWindowKey() const { static const std::string def = "main"; return def; }

		virtual std::vector<std::string> ConsumeDroppedFiles() { return std::vector<std::string>(); }
		// Logical visibility includes offscreen automation surfaces.
		virtual bool CanPresent() const { return !IsMinimized() && GetWidth() && GetHeight(); }

		// Creates a window
		static Window* Create(const WindowProps& props = WindowProps());
		static Window* CreateAuxiliary(const WindowProps& props, Window* share);

	};
}
