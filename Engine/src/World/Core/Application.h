#pragma once
#include "World/Core/Export.h"
#include "World/Core/Window.h"
#include "World/Core/WorldContext.h"
#include "World/Core/LayerStack.h"
#include "World/Events/ApplicationEvent.h"
#include "World/Events/Event.h"
#include "World/Core/Memory/DualTrackAllocator.h"

namespace World
{
	class WLD_API Application
	{
	public:
		Application(const std::string& name, WorldContext& context);
		virtual ~Application();
		static void SetInstance(Application* instance) { s_Instance = instance; }
		static bool HasInstance() { return s_Instance != nullptr; }
		void Run();

		void OnEvent(Event& e);

		void PushLayer(Layer* layer);
		void PushOverlay(Layer* layer);

		static Application& Get();
		WorldContext& GetContext() { return m_Context; }
		const WorldContext& GetContext() const { return m_Context; }
		inline Window& GetWindow() { return *m_Window; };
		bool IsMinimized() const { return m_Minimized || (m_Window && m_Window->IsMinimized()); }
		// Application owns the native event pump and GL share root for its
		// entire lifetime. The workspace owns the set of drawable windows.
		void SetAuxiliaryWindowsActive(bool active) { m_AuxiliaryWindowsActive = active; }
		void SetMainWindowDormant(bool dormant) { m_MainWindowDormant = dormant; }
		bool IsMainWindowDormant() const { return m_MainWindowDormant; }
		bool ShouldUpdateLayers() const
		{
			return m_AuxiliaryWindowsActive || m_WindowEventPending || m_ServingWindowEvent ||
				(!m_MainWindowDormant && !m_Minimized && m_Window && m_Window->CanPresent());
		}

		void Close();

		DualTrackAllocator& GetEngineAllocator() { return *m_EngineAllocator; }
		void RecreateWindow();
	private:
		friend class WindowsWindow;
		void Shutdown();
		bool OnWindowClose(WindowCloseEvent& e);
		bool OnWindowResize(WindowResizeEvent& e);
	private:
		WorldContext& m_Context;
		std::string m_Title;
		std::unique_ptr<DualTrackAllocator> m_EngineAllocator;

		std::unique_ptr<Window> m_Window;
		std::unique_ptr<Window> m_RetiringRoot;

		float m_LastFrameTime = 0.0f;

		bool m_Running = true;
		bool m_Minimized = false;
		bool m_Shutdown = false;
		bool m_MainWindowDormant = false;
		bool m_AuxiliaryWindowsActive = false;
		bool m_WindowEventPending = false;
		bool m_ServingWindowEvent = false;

		LayerStack m_LayerStack;

		static Application* s_Instance;


	};

	// To be defined in CLIENT
	Application* CreateApplication(WorldContext& context);
}
