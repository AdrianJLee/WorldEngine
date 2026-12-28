#include "World/Ai/CommandRegistry.h"
#include "wldpch.h"
#include "World/Core/Application.h"
#include "World/Network/NetSession.h"
#include "World/Gameplay/Runtime/GameApp.h"

#include "World/Core/Log.h"
#include "World/Core/Input.h"
#include "World/Core/Timestep.h"
#include "World/Asset/ProjectMount.h"
#include "World/Asset/ProjectManifest.h"
#include "World/Animation/AnimGraphSampling.h"
#include "World/Renderer/Renderer.h"
#include "World/Renderer/HostPresentation.h"
#include "World/Core/Thread/JobSystem.h"
#include "World/Core/Thread/FrameScheduling.h"
#include "World/Events/KeyEvent.h"
#include "World/Events/MouseEvent.h"
#include "World/Script/Runtime/ScriptEngine.h"
#include "World/Script/Runtime/ScriptingSettings.h"
#include "World/WUI/WuiRhiBackend.h"

#include <GLFW/glfw3.h>
#include <charconv>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <locale>


namespace World
{
	Application* Application::s_Instance = nullptr;

	namespace
	{
		const bool s_JobStatsEnabled = []
		{
			const char* value = std::getenv("WLD_JOB_STATS");
			return value != nullptr && value[0] != '\0' && value[0] != '0';
		}();
		uint64_t s_LastJobStatsStamp = ~0ull;

		// Capture complete start-to-start intervals, including the platform swap
		// and event pump. Defer disk IO until shutdown to keep it off the hot path.
		struct FrameTimingRecord
		{
			double Start, Update, Ui, Present, Window;
			int64_t WindowReturnUs = 0;
		};

		void SaveFrameTimings(const std::string& path, const std::vector<FrameTimingRecord>& frames, double last)
		{
			std::ofstream out(std::filesystem::u8path(path),std::ios::trunc);
			out.imbue(std::locale::classic());
			out << "frame,start_ms,interval_ms,begin_ms,update_ms,ui_ms,present_ms,window_ms,window_return_us\n"
				<< std::fixed << std::setprecision(6);
			for (size_t i = 0; i < frames.size(); ++i)
			{
				const auto& row = frames[i];
				const double end = i + 1 < frames.size() ? frames[i+1].Start : last;
				out << (i+1) << ',' << (row.Start - frames.front().Start)*1000. << ',' << (end - row.Start)*1000.
					<< ',' << (row.Update - row.Start)*1000. << ',' << (row.Ui - row.Update)*1000.
					<< ',' << (row.Present - row.Ui)*1000. << ',' << (row.Window - row.Present)*1000.
					<< ',' << (end - row.Window)*1000. << ',' << row.WindowReturnUs << '\n';
			}
			out.close();
			if (!out) WLD_CORE_WARN("[frame-timing] Failed to write {0}",path);
		}
	}

	Application& Application::Get()
	{
		return *s_Instance;
	}
	Application::Application(const std::string& name, WorldContext& context)
		: m_Context(context)
	{
		WLD_TRACE_FUNCTION();

		WLD_CORE_ASSERT(!s_Instance, "Appliicatiion already exists!");
		s_Instance = this;
		WLD_CORE_INFO("[build] engine compiled {0} {1}", __DATE__, __TIME__);
		m_EngineAllocator = std::unique_ptr<DualTrackAllocator>(new DualTrackAllocator("EngineAllocator", 1024 * 1024 * 50)); // 50 MB
		uint32_t windowWidth = 1280, windowHeight = 720;
		if (const char* sizeEnv = std::getenv("WLD_WINDOW_SIZE"))
		{
			unsigned int w = 0, h = 0;
			if (std::sscanf(sizeEnv, "%ux%u", &w, &h) == 2 && w >= 64 && h >= 64)
			{
				windowWidth = w;
				windowHeight = h;
			}
			else
				WLD_CORE_WARN("WLD_WINDOW_SIZE ignored (expected \"WxH\", got '{0}')", sizeEnv);
		}
		m_Window = std::unique_ptr<Window>(Window::Create(WindowProps(name, windowWidth, windowHeight)));
		m_Title = name;

		m_Window->SetEventCallback(WLD_BIND_EVENT_FN(Application::OnEvent));

		JobSystem::Init();

		Asset::MountProjectContent(m_Context);
		AnimGraphSampling::Invalidate();

		if (ScriptingSettings::Generation() == 0)
		{
			std::filesystem::path manifestPath;
			if (Asset::ProjectManifest::Locate(std::filesystem::current_path(), &manifestPath))
				ScriptingSettings::LoadFromProject(std::filesystem::current_path());
		}

		Renderer::Init();

		ScriptEngine::Init();
	}

	Application::~Application()
	{
		WLD_TRACE_FUNCTION();
		Shutdown();
	}

	void Application::RecreateWindow()
	{
		if (!m_Window)
			return;
		int x = 0, y = 0;
		m_Window->GetPosition(&x, &y);
		const uint32_t width = m_Window->GetWidth();
		const uint32_t height = m_Window->GetHeight();
		const bool frameless = m_Window->IsFrameless();
		const bool vsync = m_Window->IsVsync();

		m_Window.reset();
		m_Window = std::unique_ptr<Window>(Window::Create(
			WindowProps(m_Title, width, height, frameless)));
		m_Window->SetEventCallback(WLD_BIND_EVENT_FN(Application::OnEvent));
		m_Window->SetVsync(vsync);
		if (frameless)
			m_Window->SetFrameless(true);
		m_Window->SetPosition(x, y);
		m_Window->MakeCurrent();
		Renderer::OnWindowResize(width, height);
		WLD_CORE_INFO("Main window recreated for backend '{0}'", Renderer::GetBackendName());
	}

	void Application::Shutdown()
	{
		if (m_Shutdown) return;
		m_Shutdown = true;
		m_Running = false;
		Renderer::WaitForGpu();
		// OnDetach releases scene instances and joins layer-owned work first.
		m_LayerStack.DetachAll();
		// Run the allocator resets while their Lua state and graphics context
		// are still alive.
		if (m_EngineAllocator) m_EngineAllocator->Reset();
		FrameArena::Shutdown();
		Profiling::Telemetry::Shutdown();
		ScriptEngine::Shutdown();
		JobSystem::Shutdown();
		AnimGraphSampling::Invalidate();
		Ai::CommandRegistry::Shutdown();
		Renderer::Shutdown();
		m_Window.reset();
		s_Instance = nullptr;
	}

	void FrameScheduling::RunHost(Application& app)
	{
		FrameScheduling scheduling;
		app.Run();
	}

	void Application::Run()
	{
		WLD_TRACE_FUNCTION();
		if (m_Shutdown) return;
		if (!JobSystem::IsRunning())
			JobSystem::Init();
		Profiling::Telemetry::Init();
		const char* csv = std::getenv("WLD_FRAME_TIMING_CSV");
		const std::string timingPath = csv ? csv : "";
		std::vector<FrameTimingRecord> samples;
		size_t maxSamples = 65536;
		if (!timingPath.empty())
		{
			// Longer single-session traces still defer all CSV writes until shutdown.
			// Bound the optional reservation to 40 MiB of timing records.
			if (const char* cap = std::getenv("WLD_FRAME_TIMING_CAP"); cap && *cap)
			{
				const char* end = cap + std::strlen(cap);
				size_t requested = 0;
				const auto parsed = std::from_chars(cap, end, requested);
				if (parsed.ec == std::errc{} && parsed.ptr == end && requested > 0 && requested <= 1048576)
					maxSamples = requested;
				else
					WLD_CORE_WARN("[frame-timing] Invalid WLD_FRAME_TIMING_CAP, using {0}", maxSamples);
			}
			samples.reserve(maxSamples);
		}
		double endRecord = 0.;

		while (m_Running)
		{
			FrameTimingRecord* sample = nullptr;
			if (!timingPath.empty() && samples.size() < maxSamples)
			{
				const auto start = glfwGetTime();
				sample = &samples.emplace_back(FrameTimingRecord{start,start,start,start,start});
			}
			WLD_TRACE_SCOPE("RunLoop");
			Profiling::Telemetry::BeginFrame();

			float time = (float)glfwGetTime();
			Timestep timestep = time - m_LastFrameTime;

			m_LastFrameTime = time;

			if (!IsMinimized())
			{
				static const bool frameTrace = [] {
					const char* env = std::getenv("WLD_FRAME_TRACE");
					return env && env[0] != '\0' && env[0] != '0';
				}();
				const auto tracePhase = [](const char* phase) {
					if (frameTrace)
						WLD_CORE_INFO("[frame-trace] {0}", phase);
				};
				tracePhase("Renderer::BeginFrame");
				{
					WLD_TRACE_SCOPE("Renderer.BeginFrame");
					Renderer::BeginFrame();
				}
				tracePhase("Renderer::BeginFramePresent");
				{
					WLD_TRACE_SCOPE("Renderer.BeginFramePresent");
					HostPresentation::Begin();
				}
				{
					WLD_TRACE_SCOPE("LayerStack OnUpdate");
					if (sample) sample->Update = glfwGetTime();
					for (Layer* layer : m_LayerStack)
					{
						tracePhase(("OnUpdate " + std::string(layer->GetName())).c_str());
						layer->OnUpdate(timestep);
					}
				}

				{
					WLD_TRACE_SCOPE("LayerStack UiFrame");
					if (sample) sample->Ui = glfwGetTime();
					for (Layer* layer : m_LayerStack)
					{
						tracePhase(("OnUiFrame " + std::string(layer->GetName())).c_str());
						layer->OnUiFrame();
					}
				}
				Input::ResetScrollDelta();
				Input::UpdateFrameInputState();
				tracePhase("Renderer::EndFramePresent");
				if (sample) sample->Present = glfwGetTime();
				{
					WLD_TRACE_SCOPE("Renderer.EndFramePresent");
					HostPresentation::End();
				}
				tracePhase("Renderer::EndFrame");
				{
					WLD_TRACE_SCOPE("Renderer.EndFrame");
					Renderer::EndFrame();
				}
			}
			else
			{
				HostPresentation::Drain();
				// Keep the simulation and signalling alive without rendering a
				// zero-sized surface or sampling foreground input.
				auto& net = Network::NetSession::Get();
				if (net.GetRole() != Network::Role::Offline && Gameplay::GameApp::Exists())
				{
					Gameplay::GameApp::Get().Tick(timestep);
					if (net.StopRequested())
						Close();
				}
			}

			if (sample) sample->Window = glfwGetTime();
			m_Window->OnUpdate();
			// This delimits the main window pump (including a non-minimized
			// OpenGL swap). Vulkan may return from presentation on a later frame.
			if (sample) sample->WindowReturnUs = std::chrono::duration_cast<std::chrono::microseconds>(
				std::chrono::steady_clock::now().time_since_epoch()).count();
			m_Window->SyncCursorState();

			FrameArena::ResetAll();

			Profiling::Telemetry::EndFrame();
			FrameScheduling::EndFrame(IsMinimized());

			if (s_JobStatsEnabled)
			{
				const uint64_t stamp = static_cast<uint64_t>(time) / 2;
				if (stamp != s_LastJobStatsStamp)
				{
					s_LastJobStatsStamp = stamp;
					WLD_CORE_INFO("[jobs] {0}", JobSystem::DescribeStats());
				}
			}
			if (sample) endRecord = glfwGetTime();
		}
		HostPresentation::Drain();
		if (samples.size() < maxSamples) endRecord = glfwGetTime();
		if (!samples.empty()) SaveFrameTimings(timingPath,samples,endRecord);
		Shutdown();
	}

	void Application::OnEvent(Event& e)
	{
		// A native event can be delivered synchronously during shutdown or
		// while RecreateWindow is between the old and new native handles.
		if (m_Shutdown || !m_Window)
			return;
		WLD_TRACE_FUNCTION();
		EventDispatcher dispatcher(e);

		dispatcher.Dispatch<KeyPressedEvent>([](KeyPressedEvent& ev)
			{ Wui::WuiRhiBackend::FeedKey(static_cast<uint32_t>(ev.GetKeyCode()), true, ev.GetRepeatCount() > 0); return false; });
		dispatcher.Dispatch<KeyReleasedEvent>([](KeyReleasedEvent& ev)
			{ Wui::WuiRhiBackend::FeedKey(static_cast<uint32_t>(ev.GetKeyCode()), false, false); return false; });
		dispatcher.Dispatch<KeyTypedEvent>([](KeyTypedEvent& ev)
			{ Wui::WuiRhiBackend::FeedChar(static_cast<uint32_t>(ev.GetKeyCode())); return false; });
		dispatcher.Dispatch<WindowLostFocusEvent>([](WindowLostFocusEvent&)
			{ Wui::WuiRhiBackend::CancelHeldButtons(); return false; });
		dispatcher.Dispatch<MouseButtonPressedEvent>([](MouseButtonPressedEvent& ev)
			{
				const bool locked = Application::HasInstance() && Application::Get().GetWindow().IsCursorLocked();
				if (!locked)
					Wui::WuiRhiBackend::FeedMouseButton(ev, true);
				return false;
			});
		dispatcher.Dispatch<MouseButtonReleasedEvent>([](MouseButtonReleasedEvent& ev)
			{
				const bool locked = Application::HasInstance() && Application::Get().GetWindow().IsCursorLocked();
				if (!locked)
					Wui::WuiRhiBackend::FeedMouseButton(ev, false);
				return false;
			});
		dispatcher.Dispatch<MouseMovedEvent>([](MouseMovedEvent& ev)
			{
				const bool locked = Application::HasInstance()
					&& Application::Get().GetWindow().IsCursorLocked();
				if (!locked)
					Wui::WuiRhiBackend::FeedMouseMove(ev.GetX(), ev.GetY());
				static bool s_HadLock = false;
				static glm::vec2 s_Last { 0.0f };
				const glm::vec2 position { ev.GetX(), ev.GetY() };
				if (locked && s_HadLock)
					Input::AccumulateMouseDelta(position.x - s_Last.x, position.y - s_Last.y);
				s_Last = position;
				s_HadLock = locked;
				return false;
			});
		dispatcher.Dispatch<MouseScrolledEvent>([](MouseScrolledEvent& ev)
			{
				const bool locked = Application::HasInstance() && Application::Get().GetWindow().IsCursorLocked();
				if (!locked)
					Wui::WuiRhiBackend::FeedMouseScroll(ev.GetXOffset(), ev.GetYOffset());
				Input::AccumulateScroll(ev.GetXOffset(), ev.GetYOffset());
				return false;
			});

		dispatcher.Dispatch<WindowResizeEvent>(WLD_BIND_EVENT_FN(Application::OnWindowResize));
		for (auto it = m_LayerStack.end(); it != m_LayerStack.begin(); )
		{
			(*--it)->OnEvent(e);
			if (e.m_Handled)
				break;
		}

		if (e.GetEventType() == WindowCloseEvent::GetStaticType() && !e.m_Handled)
		{
			dispatcher.Dispatch<WindowCloseEvent>(WLD_BIND_EVENT_FN(Application::OnWindowClose));
		}

		//WLD_CORE_TRACE("{0}", e.ToString());
	}

	bool Application::OnWindowClose(WindowCloseEvent& e)
	{
		WLD_TRACE_FUNCTION();

		m_Running = false;
		return true;
	}

	bool Application::OnWindowResize(WindowResizeEvent& e)
	{
		WLD_TRACE_FUNCTION();

		if (e.GetWidth() == 0 || e.GetHeight() == 0)
		{
			m_Minimized = true;
			return false;
		}
		m_Minimized = false;
		Renderer::OnWindowResize(e.GetWidth(), e.GetHeight());
		return false;
	}

	void Application::PushLayer(Layer* layer)
	{
		WLD_TRACE_FUNCTION();

		m_LayerStack.PushLayer(layer);
	}
	void Application::PushOverlay(Layer* layer)
	{
		WLD_TRACE_FUNCTION();

		m_LayerStack.PushOverLay(layer);
	}
	void Application::Close()
	{
		m_Running = false;
	}

}
