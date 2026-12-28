#include "World/Core/EngineHostMode.h"
#if defined(_WIN32)
#  include <winsock2.h>
#  include <ws2tcpip.h>
#  pragma comment(lib, "ws2_32.lib")
#endif

#include "RuntimeLayer.h"
#include "World/Gameplay/Framework/InputSystem.h"
#include "World/Events/KeyEvent.h"
#include "World/Core/KeyCodes.h"
#include "World/Core/Input.h"
#include "GameHud.h"
#include "World/Agent/WeAgentCore.h"
#include "World/Ai/CommandRegistry.h"
#include "World/Ai/PlaytestRunner.h"
#include "World/Asset/ProjectManifest.h"
#include "World/Audio/AudioSettings.h"
#include "World/Core/Log.h"
#include "World/Core/StringPool.h"
#include "World/Core/WorldContext.h"
#include "World/Gameplay/Framework/InputSettings.h"
#include "World/Gameplay/Runtime/GameApp.h"
#include "World/Level/Runtime/StreamingSettings.h"
#include "World/NavMesh/NavigationSettings.h"
#include "World/Plugins/PluginManager.h"
#include "World/Profiling/Telemetry.h"
#include "World/Renderer/Renderer.h"
#include "World/Renderer/HostPresentation.h"
#include "World/Renderer/RenderSettings.h"
#include "World/Modules/GameModuleHost.h"
#include "World/Modules/ModuleManager.h"
#include "World/Core/WorldContext.h"
#include "World/Asset/RolePackaging.h"
#include "World/Script/Runtime/ScriptComponentRegistry.h"
#include "World/Network/NetSession.h"
#include "World/WUI/WuiWidgets.h"
#include "World/Renderer/SceneRenderer.h"
#include "World/Scene/Components.h"
#include "World/Script/Runtime/ScriptEngine.h"
#include "World/Script/Runtime/ScriptingSettings.h"
#include "World/UI/UiCommandRouter.h"
#include "World/Utils/Paths.h"
#include "World/WUI/LocalizationSettings.h"
#include "World/WUI/WuiJson.h"
#include "World/WUI/WuiLocalization.h"
#include "World/WUI/WuiRhiBackend.h"
#include "World/WUI/WuiScriptedInput.h"
#include "World/WUI/WuiTextureRegistry.h"

#include <algorithm>
#include <atomic>
#include <charconv>
#include <cmath>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>

namespace World
{
	namespace
	{
		std::string EscapeJsonString(const std::string& text);
#if defined(_WIN32)
		// Win32 can clamp the outer window during creation, before GLFW's size callback
		// is installed. Keep the hidden render surface and capture extent in agreement.
		void FitHiddenRuntimeWindow(Window& window)
		{
			const char* hidden = std::getenv("WLD_WINDOW_HIDDEN");
			if (!hidden || std::strcmp(hidden, "1") != 0 || window.IsFullscreen() || window.IsMinimized())
				return;
			const HWND hwnd = static_cast<HWND>(window.GetPlatformWindowHandle());
			RECT client{};
			if (!hwnd || IsWindowVisible(hwnd) || !GetClientRect(hwnd, &client)
				|| client.right <= 0 || client.bottom <= 0)
				return;

			const uint32_t width = window.GetWidth();
			const uint32_t height = window.GetHeight();
			if (!width || !height || (static_cast<uint32_t>(client.right) == width
				&& static_cast<uint32_t>(client.bottom) == height))
				return;

			// Drop non-client chrome only when it prevents the requested client size.
			const RECT before = client;
			window.SetFrameless(true);
			window.SetSize(width, height);
			if (!GetClientRect(hwnd, &client) || client.right <= 0 || client.bottom <= 0)
				return;
			WLD_CORE_INFO("[runtime] hidden client {0}x{1} -> {2}x{3} (requested {4}x{5})",
				before.right, before.bottom, client.right, client.bottom, width, height);
			const auto actualWidth = static_cast<uint32_t>(client.right);
			const auto actualHeight = static_cast<uint32_t>(client.bottom);
			if (actualWidth != width || actualHeight != height)
			{
				// Even a frameless window can exceed the desktop's maximum tracking size.
				window.SetSize(actualWidth, actualHeight);
				WLD_CORE_WARN("[runtime] using constrained hidden client size {0}x{1}", actualWidth, actualHeight);
			}
		}
#endif

		// PLUG-T5: release plugin directory = `bin/plugins` next to the executable (matches cook output
		// `<publish>/bin/plugins/<name>.dll`; resolved from the module path, independent of process CWD —
		// same anchoring rule as the RuntimeApp language layers).
		std::filesystem::path ExecutableDirectory()
		{
			char executablePathBuffer[MAX_PATH] = {};
			if (!GetModuleFileNameA(nullptr, executablePathBuffer, MAX_PATH))
				return {};
			return std::filesystem::path(executablePathBuffer).parent_path();
		}
	}

	RuntimeLayer::RuntimeLayer()
		:Layer("RuntimeLayer")
	{

	}
	// PLUG-T5: destructor is defined in .cpp (unique_ptr<Plugins::PluginManager> needs a complete type).
	RuntimeLayer::~RuntimeLayer() = default;

	void RuntimeLayer::OnAttach()
	{
		WLD_TRACE_FUNCTION();
		m_WuiContext.SetWindowKey("main");
		m_WuiContext.SetDeferredPresentation(true);

		std::string moduleError;
		auto& context = Application::Get().GetContext();
		const auto project = Paths::ProjectDir();
		const bool networkPackage = std::filesystem::is_regular_file(project / "network.role");
		const bool ordinaryPackage = std::filesystem::is_regular_file(project / "runtime.package");
		const bool published = networkPackage || ordinaryPackage;
		if (ordinaryPackage)
		{
			Vfs::StatInfo entry;
			std::error_code ec;
			if (!context.Vfs().Resolve("scripts/runtime.index", entry, ec) || entry.source != Vfs::Source::Package)
				throw std::runtime_error("Missing scripts/runtime.index in published runtime archive");
			WLD_CORE_INFO("[package] script index source={0}", entry.mountId);
		}
		if (!Asset::ValidateNetworkRole(context, project, nullptr, &moduleError))
			throw std::runtime_error("Network package rejected: " + moduleError);
		if (published)
		{
			if (context.Modules().Load(project / "bin" / "Game.dll", context, &moduleError)
				!= Modules::ModuleManager::Status::Ok || !context.Modules().FindById("game"))
				throw std::runtime_error("Missing packaged Game module: " + moduleError);
			WLD_CORE_INFO("[runtime] packaged module={0}", (project / "bin" / "Game.dll").u8string());
		}
		else if (!Modules::GameModuleHost::LoadDefault(context, &moduleError))
			WLD_CORE_ERROR("Failed to load Game module: {0}", moduleError);
		// Loose projects need their script schemas before deserializing any
		// entity, just like a mounted package. Level-script startup is too late.
		{
			std::vector<std::string> diagnostics;
			ScriptComponentRegistry::SyncProjectComponents(context, &diagnostics);
			if (published && !diagnostics.empty()) throw std::runtime_error(diagnostics.front());
			for (const auto& diagnostic : diagnostics)
				WLD_CORE_WARN("[Luau Component Registry] {}", diagnostic);
		}

		// Session description: the project manifest is the single source of truth (content root/start scene/backend) and locates the level directory (assets/levels/).
		Gameplay::GameAppDesc desc;
		desc.ProjectId = "worldengine-runtime";
		desc.FixedStepHz = 60;
		// The start scene comes only from the manifest start_scene (Level 2.0 entry file, e.g.
		// `scenes/3DTest.wlevel`). There is no hard-coded fallback scene: a missing manifest produces a readable warning,
		// and LoadLevel reports "no start scene" instead of silently running a stale path.
		std::string scenePath;
		std::string projectUiEntry;
		std::filesystem::path manifestPath;
		// PLUG-T5: packaged plugin ids from the release manifest (dependency topology order written by cook).
		std::vector<std::string> shippedPlugins;
		if (Asset::ProjectManifest::Locate(std::filesystem::current_path(), &manifestPath))
		{
			std::string manifestError;
			Asset::ProjectManifest manifest;
			if (Asset::ProjectManifest::Load(manifestPath, &manifest, &manifestError))
			{
				if (!manifest.Id.empty())
					desc.ProjectId = manifest.Id;
				desc.ContentRoot = manifest.ResolveContentRoot(manifestPath);
				desc.StartLevel = manifest.StartScene;
				scenePath = manifest.StartScene;
				projectUiEntry = manifest.UiEntry;
				World::Renderer::SetRequestedRenderer(manifest.Renderer);
				// D8a2: project render settings (rendering.*) also apply to packaged runs — packaged builds have no
				// environment variables, so users configure them through the manifest; this path must Apply explicitly.
				World::RenderSettings::Apply(manifest);
				World::AudioSettings::Apply(manifest);
				World::StreamingSettings::Apply(manifest);
				World::InputSettings::Apply(manifest);
				World::NavigationSettings::Apply(manifest);
				World::ScriptingSettings::Apply(manifest);
				World::LocalizationSettings::Apply(manifest);

				const char* langEnv = std::getenv("WLD_LANG");
				if ((!langEnv || !langEnv[0]) && !manifest.Localization.DefaultLocale.empty())
					Wui::SetLanguage(manifest.Localization.DefaultLocale);

				if (Application::HasInstance())
				{
					Window& window = Application::Get().GetWindow();
					std::string title = manifest.Window.Title;
					if (title.empty())
						title = manifest.DisplayName;
					if (title.empty())
						title = manifest.Id;
					if (title.empty())
						title = "Runtime";
					window.SetTitle(title);

					const char* sizeEnv = std::getenv("WLD_WINDOW_SIZE");
					const bool hasWindowSizeEnv = sizeEnv && sizeEnv[0];
					if (!hasWindowSizeEnv && manifest.Window.Width > 0 && manifest.Window.Height > 0)
						window.SetSize(manifest.Window.Width, manifest.Window.Height);

					window.SetResizable(manifest.Window.Resizable);

					const char* headlessEnv = std::getenv("WLD_HEADLESS");
					const bool isHeadless = EngineEnvironment::IsHeadless()
						|| (headlessEnv && headlessEnv[0] && std::strcmp(headlessEnv, "0") != 0);
					if (!isHeadless)
						window.SetFullscreen(manifest.Window.Fullscreen);
#if defined(_WIN32)
					FitHiddenRuntimeWindow(window);
#endif
				}

				shippedPlugins = manifest.Plugins.Shipped;
			}
			// Startup resolution result: which manifest/content root/start scene was selected — the first step when diagnosing "it runs but shows nothing".
			WLD_CORE_INFO("[runtime] manifest '{0}' contentRoot '{1}' startScene '{2}'",
				manifestPath.string(), desc.ContentRoot.string(), scenePath);
		}
		else
		{
			WLD_CORE_ERROR("[runtime] no project.we.yaml found from cwd '{0}'; no start scene to load",
				std::filesystem::current_path().string());
		}
		// Development/verification hook: WLD_START_SCENE overrides the start scene (same switch as the editor).
		// End-to-end verification (verify-play-vs-runtime.ps1) uses it to run a specific test level;
		// previously Runtime only honored the manifest start_scene, so passing 2DTest still ran 3DTest.
		if (const char* fromEnvironment = std::getenv("WLD_START_SCENE"))
			if (fromEnvironment[0])
			{
				scenePath = fromEnvironment;
				desc.StartLevel = scenePath;
				WLD_CORE_INFO("[runtime] WLD_START_SCENE override: {0}", scenePath);
			}

		// PLUG-T5: load `<exe>/bin/plugins/*.dll` from the release manifest (closed set; order = dependency
		// topology written by cook). Loading must precede the scene/GameHost — plugin-registered schema components, asset types, and
		// script functions must be ready before the level loads.
		//
		// A network package requires all shipped plugins before a session can start.
		// Other projects keep their existing log-and-continue policy.
		m_PluginManager = std::make_unique<Plugins::PluginManager>();
		if (shippedPlugins.empty())
		{
			WLD_CORE_INFO("[plugin] release manifest ships no plugins; bin/plugins is not consulted");
		}
		else
		{
			const std::filesystem::path pluginLibraryDir = (published ? project : ExecutableDirectory()) / "bin" / "plugins";
			std::string pluginError;
			const Plugins::PluginManager::Status pluginStatus = m_PluginManager->LoadPackaged(
				pluginLibraryDir, shippedPlugins, Application::Get().GetContext(), &pluginError);
			if (networkPackage && pluginStatus != Plugins::PluginManager::Status::Ok)
			{
				m_PluginManager->UnloadAll(context);
				throw std::runtime_error("Missing required packaged plugin: " + pluginError);
			}
			if (pluginStatus != Plugins::PluginManager::Status::Ok)
				WLD_CORE_ERROR("[plugin] {0} of {1} shipped plugin(s) failed to load from {2}: {3}",
					shippedPlugins.size() - m_PluginManager->LoadedCount(), shippedPlugins.size(),
					pluginLibraryDir.string(), pluginError);
			else
				WLD_CORE_INFO("[plugin] loaded {0} plugin(s) from {1} (release manifest order)",
					m_PluginManager->LoadedCount(), pluginLibraryDir.string());
		}
		// Plugin load results are flushed immediately: core logging flushes only at WARN and above by default (see Log::Init flush_on),
		// and "which plugins are in the release package" is a fact that must be checked after startup — if we do not force a flush,
		// this INFO line can be lost in the stdio buffer when the process is killed (window close/automation).
		if (const std::shared_ptr<spdlog::logger>& logger = Log::GetCoreLogger())
			logger->flush();

		m_SceneRenderer = CreateRef<SceneRenderer>();

		m_SceneRenderer->Init();
		// Scene target follows window size: SceneRenderer defaults to 1280x720; when WLD_WINDOW_SIZE or user
		// scaling changes it, the target must follow, otherwise the image stretches and pixel comparison with editor Play fails.
		{
			const uint32_t width = Application::Get().GetWindow().GetWidth();
			const uint32_t height = Application::Get().GetWindow().GetHeight();
			if (width > 0 && height > 0)
				m_SceneRenderer->OnResize(width, height);
		}
		m_SceneTextureId = Wui::WuiTextureRegistry::Get().Register(m_SceneRenderer->GetColorTexture());

		for (int index = 1; index + 1 < __argc; ++index)
			if (std::strcmp(__argv[index], "--net-scene") == 0)
				desc.StartLevel = scenePath = __argv[index + 1];
		m_Host.Init(desc);
		auto& net = Network::NetSession::Get();
		if (!net.StartArguments(__argc, __argv, false))
			WLD_CORE_ERROR("[network] {0}", net.Error());
		m_Host.SetRenderer(m_SceneRenderer);

		// Defer all entry decisions until the primary level's settings are available.
		m_UiHost.InitializeForLevels(desc.ContentRoot);
		m_UiHost.SetPresentationBarrier([this] { SettleUiPresentation(); });
		m_Host.SetUiHost(m_UiHost, projectUiEntry);
		// GameUI(M11): world-space UI default position resolver (entity name -> world position) is set **once** here —
		// it is a `std::function`; rebuilding it every frame allocates. The resolver caches entity names per tick and invalidates on scene change.
		// The startup system can open a page later, during LoadLevel.
		m_UiHost.SetWorldPositionResolver(m_Host.GetWorldPositionResolver());

		// Debug HUD is off by default to show the game as authored; enable it with WLD_RUNTIME_HUD or --hud.
		if (const char* hudEnv = std::getenv("WLD_RUNTIME_HUD"))
		{
			m_ShowGameHud = (std::strcmp(hudEnv, "1") == 0 || std::strcmp(hudEnv, "true") == 0);
		}
		for (int index = 1; index < __argc; ++index)
		{
			if (__argv[index] && (std::strcmp(__argv[index], "--hud") == 0 || std::strcmp(__argv[index], "--show-hud") == 0))
			{
				m_ShowGameHud = true;
				break;
			}
		}

		// Play cursor policy: match editor Play (F5) defaults; capture and hide the cursor when entering the game.
		// If a project needs the mouse visible at start (main menu, click-driven UI), the game script/system can call Input:SetCursorLocked(false).
		if (Application::HasInstance())
		{
			auto& window = Application::Get().GetWindow();
			window.Focus();
			window.SetCursorVisible(false);
			window.SetCursorLocked(true);
		}

		// Apply defaults before either synchronous or asynchronous level startup sets its cursor policy.
		if (!m_Host.LoadLevel(scenePath, true) && ordinaryPackage)
			throw std::runtime_error("Unable to load the published start level: " + scenePath);

		World::Agent::WeAgentCore::Get().SetProjectRoot(World::Paths::ProjectDir().string());
		if (GetRuntimeAiControlPort() > 0)
		{
			StartAiControlServer();
		}
	}
	void RuntimeLayer::OnDetach()
	{
		WLD_TRACE_FUNCTION();
		m_UiHost.SetPresentationBarrier({});
		m_WuiContext.PresentFrame(false);
		m_UiSubmission.reset();
		StopAiControlServer();
		// Order is unchanged: stop the runtime and release the scene first, then shut down the renderer.
		m_Host.StopRuntime();
		m_Host.Shutdown();
		m_UiHost.Shutdown();
		// A level teardown can restore its previous mouse-look mode. Ensure
		// final window cleanup runs after all script cursor requests.
		if (Application::HasInstance())
		{
			auto& window = Application::Get().GetWindow();
			window.SetCursorLocked(false);
			window.SetCursorVisible(true);
		}
		m_SceneTextureId = 0;
		// PLUG-T5: destroy the scene first (Unload cleanly rejects while plugin components still have live instances), then unload plugins —
		// so plugin callbacks/component storage are reclaimed before the manager destructor.
		if (m_PluginManager)
		{
			m_PluginManager->UnloadAll(Application::Get().GetContext());
			m_PluginManager.reset();
		}
		if (m_SceneRenderer)
			m_SceneRenderer->Shutdown();
		m_SceneRenderer.reset();
	}
	void RuntimeLayer::SettleUiPresentation()
	{
		if (!m_UiSubmission) return;
		WLD_TRACE_FUNCTION();
		const auto before = *m_UiSubmission;
		m_UiSubmission.reset();
		if (Renderer::PresentedUiCount() == before) HostPresentation::Drain();
		const bool shown = Renderer::PresentedUiCount() != before;
		m_WuiContext.PresentFrame(shown);
		if (shown) FinishDevUiFrame();
	}

	void RuntimeLayer::OnUpdate(Timestep ts)
	{
		WLD_TRACE_FUNCTION();
		// Let the renderer overlap Vulkan presentation with simulation only
		// when the input sample is empty. All other windows/backends settle
		// immediately, and no input is dispatched against unconfirmed geometry.
		if (!m_UiHost.Enabled() || !HostPresentation::CanDrain() || m_DevUiCapturePending)
			SettleUiPresentation();
		++m_UpdateFrame;
		ApplyDevKeyScript();
		// contract.ui-runtime §5: the script/AI injection snapshot window for this frame starts here (game UI sampling and UI frame
		// read the same snapshot; the phase advances once per frame). With no pending events this is a pure counter with zero side effects.
		Wui::WuiScriptedInput::Get().BeginFrame();
		m_GameUiRouted = false;
		// Window resize: wait for the size to settle (~0.1s) before rebuilding render targets (per-frame rebuilds during drag would
		// contend with in-flight frames under Vulkan; same throttle strategy as the editor).
		if (m_SceneRenderer)
		{
			const uint32_t width = Application::Get().GetWindow().GetWidth();
			const uint32_t height = Application::Get().GetWindow().GetHeight();
			// P4-3: compare **requested size**, not render-target size — the target size is affected by rendering.render_scale,
			// so GetWidth/GetHeight would always report a changing window when scale != 1 and re-enter the throttle path every frame.
			if (width > 0 && height > 0
				&& (m_SceneRenderer->GetRequestedWidth() != width || m_SceneRenderer->GetRequestedHeight() != height))
			{
				if (m_PendingWidth != width || m_PendingHeight != height)
				{
					m_PendingWidth = width;
					m_PendingHeight = height;
					m_ResizeDelay = 0.1f;
				}
				else
				{
					m_ResizeDelay -= ts.GetSeconds();
					if (m_ResizeDelay <= 0.0f)
					{
						m_SceneRenderer->OnResize(width, height);
						if (m_SceneTextureId)
							Wui::WuiTextureRegistry::Get().Update(m_SceneTextureId, m_SceneRenderer->GetColorTexture());
					}
				}
			}
		}
		Renderer2D::ResetStats();
		// Snapshot the main event collector before gameplay. The lower script
		// layer receives only events not claimed by the last presented UI.
		if (m_UiHost.Enabled())
		{
			const uint32_t windowWidth = Application::Get().GetWindow().GetWidth();
			const uint32_t windowHeight = Application::Get().GetWindow().GetHeight();
			// When gameplay captures the pointer, the device mouse no longer drives game HUD hover/click (script and AI injection still work).
			const bool pointerCaptured = Application::Get().GetWindow().IsCursorLocked();
			const auto previousPointer = m_GameUiInput.MousePos;
			m_GameUiInput = m_UiInputSampler.Sample(
				glm::vec2(static_cast<float>(windowWidth), static_cast<float>(windowHeight)),
				m_UiHost.WindowKey(), /*applyScriptedInput=*/true, pointerCaptured);
			// Restoring focus or unlocking the cursor can restore a saved
			// position without generating a PointerMove event.
			const bool idle = m_UiSubmission && !m_UiInputSampler.LostFocus() && previousPointer == m_GameUiInput.MousePos &&
				m_UiHost.CanDeferIdleInput(m_GameUiInput);
			if (!idle) SettleUiPresentation();
			if (m_UiInputSampler.LostFocus())
				m_UiHost.CancelInput();
			m_UiHost.SetSurface({ m_GameUiInput.ViewportSize, 1.0f });
			const Scene* source = m_Host.GetScene().get();
			m_UiHost.SetBindingRuntime({ source, Gameplay::GameApp::TryGet() },
				source ? source->CurrentWorldTick() : 0);
			m_UiHost.PollDocumentChanges();
			m_Host.SetPointerCaptured(!idle && m_UiHost.RouteInput(m_GameUiInput));
			m_UnclaimedUiInput = m_GameUiInput;
			m_UiHost.FilterUnderlyingInput(m_UnclaimedUiInput);
			m_GameUiRouted = true;
			// GameUI(M26): command outlet = `UiCommandRouter` -> `EventBus` (`UiCommandEvent`) —
			// project Lua/C++ systems subscribe to it to respond (this is the "UI -> logic" outlet); the engine does not invent gameplay semantics.
			// M39: hand the host's `UiNavigator` to the router => `ui.close` (close modal first, otherwise pop the page stack)
			// and `ui.back` actually navigate (not just emit an event); an empty stack is a pure no-op.
			if (Gameplay::GameApp* app = Gameplay::GameApp::TryGet())
			{
				const UI::UiCommandDispatchResult dispatched =
					UI::UiCommandRouter::Dispatch(m_UiHost.Commands(), app->Events(), &m_UiHost.Navigator());
				// Keep one debug log (only when a command exists) to avoid per-frame spam.
				if (dispatched.Dispatched > 0)
					WLD_CORE_TRACE("[ui] {0} command(s) -> UiCommandEvent on the EventBus ({1} navigation)",
						dispatched.Dispatched, dispatched.Navigations);
			}
			else if (!m_UiHost.Commands().Empty())
			{
				// No session (should not happen after GameHost::Init): keep the readable legacy log and do not silently swallow commands.
				for (const UI::UiInputCommand& command : m_UiHost.Commands().Commands())
					WLD_CORE_INFO("[ui] command (no GameApp session) node={0} event={1} cmd={2}",
						command.NodeId, command.Event,
						command.Command.empty() ? std::string("(none)") : command.Command);
			}
			m_UiHost.ClearCommands();
		}
		m_LastFrameDeltaSeconds = ts.GetSeconds();
		// Scene update (OnUpdateRuntime) and main-camera render submission both happen inside GameHost; order is unchanged.
		if (const auto gameScene = m_Host.GetScene())
		{
			const auto& window = Application::Get().GetWindow();
			Gameplay::InputSystem::SetViewport(*gameScene, glm::vec2(0.f),
				{float(window.GetWidth()),float(window.GetHeight())}, !m_Host.IsPointerCaptured());
		}
		m_Host.Tick(ts, true);
		SettleUiPresentation();
		if (Network::NetSession::Get().StopRequested())
			Application::Get().Close();

		// Runtime AI control channel: pump queued requests on the main thread every frame.
		PumpAiControlRequests();

		// Render baseline capture (development verification only): WLD_CAPTURE_FRAMES=N reads the default framebuffer and writes PPM.
		CaptureFrameIfRequested();
	}

	void RuntimeLayer::CaptureFrameIfRequested()
	{
		static int countdown = -1;
		if (countdown == -1)
		{
			const char* frames = std::getenv("WLD_CAPTURE_FRAMES");
			countdown = frames ? std::atoi(frames) : -2;
		}
		// Frame count is not time: wait until the level has actually loaded a scene before counting down (otherwise with GL without VSync
		// it may capture a "clear-color only" frame before the scene is ready).
		if (countdown > 0 && !m_Host.GetScene())
			return;
		if (countdown > 0)
		{
			--countdown;
			return;
		}
		if (countdown != 0)
			return;
		countdown = -2;

		const char* pathEnv = std::getenv("WLD_CAPTURE_PATH");
		if (!pathEnv || !pathEnv[0])
			return;
		if (m_SceneRenderer)
		{
			// Diagnostic: confirm the SceneRenderer used for capture is the same instance GameHost actually renders with.
			WLD_CORE_INFO("[capture] runtime renderer={0} target={1}x{2}",
				static_cast<const void*>(m_SceneRenderer.get()),
				m_SceneRenderer->GetWidth(), m_SceneRenderer->GetHeight());
			m_SceneRenderer->CaptureFrame(pathEnv);
		}
	}
	void RuntimeLayer::OnUiFrame()
	{
		auto& wuiContext = m_WuiContext;
		static Wui::WuiRhiBackend wuiBackend;
		++m_UiFrame;
		Wui::WuiInputState input;
		if (wuiBackend.BeginFrame(input))
		{
			// BeginFrame drains the collector peeked before Tick. Reuse that
			// snapshot even when the action closed/replaced its source document.
			ApplyDevUiActions();
			if (m_GameUiRouted)
			{
				const float fps = input.FPS;
				input = m_UnclaimedUiInput;
				input.FPS = fps;
			}
			else
			{
				if (Application::Get().GetWindow().IsCursorLocked())
					UiPlatformInputSampler::SuppressPointer(input);
				Wui::WuiScriptedInput::Get().Apply(m_UiHost.WindowKey(), input);
			}
			wuiContext.BeginFrame(input);
			if (Wui::WuiAccessibility::Get().Enabled())
				Wui::WuiAccessibility::Get().BeginFrame(m_UiHost.WindowKey(), input.ViewportSize);
			// Full-screen scene display: the offscreen color attachment is drawn into the present target as an image, then HUD overlays.
			if (m_SceneTextureId)
				wuiContext.Commands().push_back({ Wui::WuiDrawKind::Image,
					{ 0, 0, input.ViewportSize.x, input.ViewportSize.y },
					{ 1, 1, 1, 1 }, 0, 1.0f, "", 15.0f, false,
					m_SceneTextureId, { 0, 1, 1, -1 }, -1, -1, -1 });
			// Script UI (W3c): draw after the scene texture and before the game HUD; HUD is the topmost overlay,
			// matching the editor's "scene -> panels -> overlays" layering. A script error stops only that script.
			if (Scene* activeScene = m_Host.GetScene().get())
			{
				const std::size_t commandCountBefore = wuiContext.Commands().size();
				const std::size_t scriptUiFailures = ScriptEngine::DrawScriptUi(*activeScene, wuiContext);
				// Count as drawn only when the script actually submitted widgets without errors (used for reports/automation).
				if (wuiContext.Commands().size() > commandCountBefore && scriptUiFailures == 0)
					m_ScriptUiDrawn = true;
			}
			// GameUI(M4): real .wui-driven drawing after scene texture/script UI and before DrawGameHud (same slot as the existing script UI).
			// When disabled: no commands, no accessibility, HUD and loading overlay order unchanged.
			// GameUI(M11): feed world-space UI parameters — camera is the main camera for this frame's render submission
			// (same camera selection as GameHost::GetMainCameraViewProjection and SubmitSceneRender),
			// and render-surface size is passed with `SetWorldCamera`. If camera/surface is unavailable => disable world space:
			// screen-space-only behavior matches f5b7da1. The resolver is not reset here (see OnAttach).
			if (m_UiHost.Enabled())
			{
				// GameUI(M26): bind runtime data sources — scene = current running scene, version = scene tick
				// The tick version avoids re-evaluating bindings before layout when gameplay has not advanced.
				const Scene* bindingScene = m_Host.GetScene().get();
				m_UiHost.SetBindingRuntime(
					UI::UiBindingContext { bindingScene, Gameplay::GameApp::TryGet() },
					bindingScene != nullptr ? bindingScene->CurrentWorldTick() : 0);
				glm::mat4 worldViewProjection(1.0f);
				glm::vec2 worldScreenSize(0.0f);
				if (m_Host.GetMainCameraViewProjection(worldViewProjection, worldScreenSize))
				{
					m_UiHost.SetWorldSpace(true);
					m_UiHost.SetWorldCamera({ worldViewProjection, worldScreenSize });
				}
				else
				{
					m_UiHost.SetWorldSpace(false);
				}
			}
			m_UiHost.DrawFrame(wuiContext, m_GameUiRouted ? m_GameUiInput : input);
			// Game as authored: the top-left sample debug HUD is off by default; show it only when enabled (F3 or --hud/WLD_RUNTIME_HUD).
			if (m_ShowGameHud)
			{
				// Read-only queries must use the const path: non-const GetRegistry() on a Running scene
				// triggers a structural-write assertion and throws.
				const Scene* activeScene = m_Host.GetScene().get();
				const size_t entityCount = activeScene ? activeScene->GetRegistry().view<UUIDComponent>().size() : 0;
				DrawGameHud(wuiContext, entityCount);
			}
			// T5c streaming loading screen: overlay on top while assets are still loading in the background (real progress, not a fake animation).
			// Ordered after HUD = covers HUD while loading and disappears naturally when done — no "hide loading screen" state machine needed.
			auto& net = Network::NetSession::Get();
			if (net.State() != Network::Phase::Offline)
			{
				const Wui::WuiTheme theme;
				const auto x = std::max(8.0f, input.ViewportSize.x - 304.0f);
				const bool failed = net.State() == Network::Phase::Failed;
				const bool ready = net.Ready(net.LocalId());
				const char* title = failed ? "Connection failed" : net.State() == Network::Phase::Connecting
					? "Connecting" : net.State() == Network::Phase::Playing ? "Playing" : "Waiting for players";
				Panel(wuiContext, {x, 8, 296, 104}, title, theme);
				std::string members = "Players";
				for (uint32_t i = 0; i < net.PlayerCount() && i < 6; ++i)
				{
					auto player = net.PlayerAt(i);
					members += "  " + std::to_string(player) + (net.Ready(player) ? "+" : "-");
				}
				Label(wuiContext, {x + 12, 44}, failed ? std::string(net.Error()) : members, theme.Text, 14);
				if (net.LocalId() && Button(wuiContext, Wui::HashId("net.ready"), {x + 12, 72, 128, 28},
					ready ? "Not ready" : "Ready", theme))
					net.SetReady(!ready);
				if (Button(wuiContext, Wui::HashId("net.leave"), {x + 152, 72, 128, 28}, "Leave", theme))
					net.Leave();
			}
			if (const std::size_t pending = m_Host.PendingAssetLoads(); pending > 0)
				DrawLoadingOverlay(wuiContext, pending, 0, m_Host.DescribeAssetLoads());
			if (m_AiServer)
			{
				// Expose only successfully presented text to the loopback channel.
				const auto size = input.ViewportSize;
				std::string text = "[";
				auto readText = [&](const auto& list) {
					for (const auto& draw : list)
					{
						if (draw.Kind != Wui::WuiDrawKind::Text || draw.Text.empty() ||
							draw.Rect.X >= size.x || draw.Rect.Y >= size.y) continue;
						if (draw.Text.size() > 8192) continue;
						auto escaped = EscapeJsonString(draw.Text);
						if (text.size() + escaped.size() > 60000) break;
						if (text.size() > 1) text += ',';
						text += '"' + escaped + '"';
					}
				};
				readText(wuiContext.MainCommands());
				readText(wuiContext.OverlayCommands());
				text += ']';
				wuiContext.OnFramePresented([this, size, text = std::move(text)](bool shown) mutable {
					if (!shown) return;
					m_AiUiSize = size;
					m_AiUiText = std::move(text);
				});
			}
			wuiContext.EndFrame();
			const auto before = Renderer::PresentedUiCount();
			wuiBackend.Render(wuiContext.Commands(), wuiContext.OverlayCommands());
			if (wuiBackend.Submitted()) m_UiSubmission = before;
			else wuiContext.PresentFrame(false);
			// Full-window capture: UI commands have been submitted and ->Present has not run — same call site as EditorLayer
			// (see Renderer::FlushPresentCaptures; capturing earlier yields a blank frame and breaks layout).
			Renderer::FlushPresentCaptures();
		}
		else if (m_UiHost.Enabled())
		{
			m_UiHost.CancelInput();
			m_UiHost.ClearSurface();
		}
		wuiBackend.EndFrame(wuiContext.Cursor());
	}

	namespace
	{
		// W3c host wiring: development-only switches (named after editor conventions); release path defaults to all off.
		//   WLD_UI_CLICK="x,y"            inject one script click (press + release over two frames, same as editor)
		//   WLD_UI_CLICK_FRAME=<n>        click on UI frame n (1-based; first UI frame = 1)
		//   WLD_UI_CLICK_QUIT=<n>         quit automatically n UI frames after the click
		//   WLD_CAPTURE_PRESENT=<path>    write a full-window capture as PPM (absolute or relative to CWD)
		//   WLD_CAPTURE_PRESENT_FRAME=<n> capture on UI frame n
		//   WLD_CAPTURE_PRESENT_QUIT=<n>  quit n UI frames after the capture is written (0 = quit immediately)
		struct ScriptedKeyAction
		{
			uint32_t StartFrame = 10;
			uint32_t Duration = 5;
			int KeyCode = -1;
			std::string Name;
			bool Active = false;
			bool Finished = false;
		};

		static int ParseDevKeyString(const std::string& keyStr)
		{
			std::string s = keyStr;
			for (char& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
			if (s == "SPACE") return KeyCodes::Space;
			if (s == "ENTER" || s == "RETURN") return KeyCodes::Enter;
			if (s == "ESCAPE" || s == "ESC") return KeyCodes::Escape;
			if (s == "W") return KeyCodes::W;
			if (s == "A") return KeyCodes::A;
			if (s == "S") return KeyCodes::S;
			if (s == "D") return KeyCodes::D;
			if (s == "UP") return KeyCodes::Up;
			if (s == "DOWN") return KeyCodes::Down;
			if (s == "LEFT") return KeyCodes::Left;
			if (s == "RIGHT") return KeyCodes::Right;
			if (s == "SHIFT" || s == "LSHIFT") return KeyCodes::LeftShift;
			if (s == "RSHIFT") return KeyCodes::RightShift;
			if (s == "CTRL" || s == "LCTRL") return KeyCodes::LeftControl;
			if (s == "ALT" || s == "LALT") return KeyCodes::LeftAlt;
			if (s.length() == 1 && s[0] >= 'A' && s[0] <= 'Z') return KeyCodes::A + (s[0] - 'A');
			if (s.length() == 1 && s[0] >= '0' && s[0] <= '9') return KeyCodes::D0 + (s[0] - '0');
			try { return std::stoi(s); } catch (...) { return -1; }
		}

		struct DevUiConfig
		{
			glm::vec2 ClickPosition { 0, 0 };
			bool HasClick = false;
			int ClickFrame = 30;
			int ClickQuit = 0;
			std::string CapturePath;
			int CaptureFrame = 40;
			int CaptureQuit = 0;
			std::vector<ScriptedKeyAction> KeyScript;
		};

		struct DevUiState
		{
			DevUiConfig Config;
			bool ClickInjected = false;
			bool CaptureRequested = false;
		};

		// Process-wide singleton: Runtime has one RuntimeLayer and environment variables do not change during the process.
		DevUiState& DevUi()
		{
			static DevUiState state = []()
			{
				DevUiState fresh;
				DevUiConfig& config = fresh.Config;
				if (const char* click = std::getenv("WLD_UI_CLICK"))
				{
					float x = 0.0f;
					float y = 0.0f;
					if (std::sscanf(click, "%f,%f", &x, &y) == 2)
					{
						config.ClickPosition = { x, y };
						config.HasClick = true;
					}
					else
					{
						WLD_CORE_WARN("[dev-ui] WLD_UI_CLICK='{0}' is not \"x,y\"; click injection disabled", click);
					}
				}
				if (const char* frame = std::getenv("WLD_UI_CLICK_FRAME"))
					config.ClickFrame = std::atoi(frame);
				if (const char* quit = std::getenv("WLD_UI_CLICK_QUIT"))
					config.ClickQuit = std::atoi(quit);
				if (const char* capture = std::getenv("WLD_CAPTURE_PRESENT"))
					config.CapturePath = capture;
				if (const char* frame = std::getenv("WLD_CAPTURE_PRESENT_FRAME"))
					config.CaptureFrame = std::atoi(frame);
				if (const char* quit = std::getenv("WLD_CAPTURE_PRESENT_QUIT"))
					config.CaptureQuit = std::atoi(quit);

				if (const char* script = std::getenv("WLD_INPUT_SCRIPT"))
				{
					std::string raw(script);
					std::istringstream stream(raw);
					std::string token;
					uint32_t defaultFrame = 10;
					while (std::getline(stream, token, ','))
					{
						while (!token.empty() && (token.front() == ' ' || token.front() == '	')) token.erase(token.begin());
						while (!token.empty() && (token.back() == ' ' || token.back() == '	')) token.pop_back();
						if (token.empty()) continue;

						std::vector<std::string> parts;
						std::istringstream tokenStream(token);
						std::string sub;
						while (std::getline(tokenStream, sub, ':')) parts.push_back(sub);

						ScriptedKeyAction action;
						if (parts.size() >= 3)
						{
							action.StartFrame = static_cast<uint32_t>(std::max(1, std::atoi(parts[0].c_str())));
							action.Name = parts[1];
							action.Duration = static_cast<uint32_t>(std::max(1, std::atoi(parts[2].c_str())));
						}
						else if (parts.size() == 2)
						{
							action.StartFrame = static_cast<uint32_t>(std::max(1, std::atoi(parts[0].c_str())));
							action.Name = parts[1];
							action.Duration = 5;
						}
						else
						{
							action.StartFrame = defaultFrame;
							action.Name = parts[0];
							action.Duration = 5;
							defaultFrame += 15;
						}
						action.KeyCode = ParseDevKeyString(action.Name);
						if (action.KeyCode >= 0 || !action.Name.empty())
						{
							config.KeyScript.push_back(action);
							WLD_CORE_INFO("[dev-ui] scheduled key injection '{0}' (code {1}) at frame {2} (duration {3})",
								action.Name, action.KeyCode, action.StartFrame, action.Duration);
						}
					}
				}

				if (config.HasClick)
					WLD_CORE_INFO("[dev-ui] click ({0},{1}) queued at UI frame {2} (quit +{3})",
						config.ClickPosition.x, config.ClickPosition.y, config.ClickFrame, config.ClickQuit);
				if (!config.CapturePath.empty())
					WLD_CORE_INFO("[dev-ui] present capture '{0}' requested at UI frame {1} (quit +{2})",
						config.CapturePath, config.CaptureFrame, config.CaptureQuit);
				return fresh;
			}();
			return state;
		}
	}

	void RuntimeLayer::ApplyDevKeyScript()
	{
		DevUiState& devUi = DevUi();
		for (auto& act : devUi.Config.KeyScript)
		{
			if (!act.Active && !act.Finished && m_UpdateFrame >= act.StartFrame && m_UpdateFrame < act.StartFrame + act.Duration)
			{
				act.Active = true;
				if (act.KeyCode >= 0)
				{
					Input::SetSimulatedKeyState(act.KeyCode, true);
					KeyPressedEvent e(act.KeyCode, 0);
					Application::Get().OnEvent(e);
				}
				if (Gameplay::GameApp* app = Gameplay::GameApp::TryGet())
				{
					app->Input().InjectAction(0, StringPool::Get().InternName(act.Name), 1.0f, act.Duration);
				}
				WLD_CORE_INFO("[dev-ui] Injected key press '{0}' (code {1}) on frame {2}", act.Name, act.KeyCode, m_UpdateFrame);
			}
			else if (act.Active && m_UpdateFrame >= act.StartFrame + act.Duration)
			{
				act.Active = false;
				act.Finished = true;
				if (act.KeyCode >= 0)
				{
					Input::SetSimulatedKeyState(act.KeyCode, false);
					KeyReleasedEvent e(act.KeyCode);
					Application::Get().OnEvent(e);
				}
				WLD_CORE_INFO("[dev-ui] Injected key release '{0}' (code {1}) on frame {2}", act.Name, act.KeyCode, m_UpdateFrame);
			}
		}
	}

	void RuntimeLayer::ApplyDevUiActions()
	{
		DevUiState& devUi = DevUi();

		if (devUi.Config.HasClick && !devUi.ClickInjected &&
			static_cast<int>(m_UiFrame) >= devUi.Config.ClickFrame)
		{
			Wui::WuiScriptedInput::Get().QueueClick("main", devUi.Config.ClickPosition);
			devUi.ClickInjected = true;
			// Schedule auto-quit enough frames after the click is consumed (default 0 -> next UI frame) so script state can persist first.
			m_DevUiArmedFrame = m_UiFrame + 1 + static_cast<uint32_t>(std::max(devUi.Config.ClickQuit, 0));
			WLD_CORE_INFO("[dev-ui] injected scripted UI click at ({0},{1}) on UI frame {2}",
				devUi.Config.ClickPosition.x, devUi.Config.ClickPosition.y, m_UiFrame);
		}

		// Capture request: same "register + flush at end of frame" two-step as the editor; do not read pixels here.
		if (!devUi.Config.CapturePath.empty() && !devUi.CaptureRequested &&
			static_cast<int>(m_UiFrame) >= devUi.Config.CaptureFrame)
		{
			devUi.CaptureRequested = true;
			m_DevUiCapturePending = true;
			m_DevUiArmedFrame = m_UiFrame + 1 + static_cast<uint32_t>(std::max(devUi.Config.CaptureQuit, 0));
			Renderer::RequestPresentCapture(nullptr, devUi.Config.CapturePath,
				Application::Get().GetWindow().GetWidth(), Application::Get().GetWindow().GetHeight());
			WLD_CORE_INFO("[dev-ui] present capture queued on UI frame {0}: {1}", m_UiFrame, devUi.Config.CapturePath);
		}
	}

	void RuntimeLayer::FinishDevUiFrame()
	{
		if (!m_DevUiCapturePending || m_UiFrame < m_DevUiArmedFrame)
			return;

		const std::string& capturePath = DevUi().Config.CapturePath;
		std::error_code fileError;
		const uintmax_t size = std::filesystem::file_size(capturePath, fileError);
		if (fileError || size == 0)
		{
			// If the capture was not written (e.g., Vulkan present target not ready), do not silently quit: leave evidence and
			// keep pending for the next frame; the verification script treats "no PPM" as failure.
			WLD_CORE_ERROR("[dev-ui] present capture '{0}' was not written (ui frame {1})", capturePath, m_UiFrame);
			m_DevUiArmedFrame = m_UiFrame + 1;
			return;
		}
		WLD_CORE_INFO("[dev-ui] present capture written (ui frame {0}, {1} bytes): {2}",
			m_UiFrame, size, capturePath);
		m_DevUiCapturePending = false;
		if (m_UiHost.Enabled())
			m_UiHost.WriteAccessibilityDump();
		Application::Get().Close();
	}
	void RuntimeLayer::OnEvent(Event& event)
	{
		EventDispatcher dispatcher(event);
		// Intercept window Resize events to update the camera projection matrix dynamically.
		dispatcher.Dispatch<WindowResizeEvent>(WLD_BIND_EVENT_FN(RuntimeLayer::OnWindowResize));
		if (event.IsInCategory(EventCategoryKeyboard) && m_UiHost.InputRouter().IsEditing())
		{
			event.m_Handled = true;
			return;
		}
		dispatcher.Dispatch<KeyPressedEvent>(WLD_BIND_EVENT_FN(RuntimeLayer::OnKeyPressed));
	}
	bool RuntimeLayer::OnWindowResize(WindowResizeEvent& e)
	{
		// When the standalone game window resizes, the Scene camera aspect ratio must scale with it.
		if (e.GetWidth() == 0 || e.GetHeight() == 0)
			return false; // skip while minimized

		if (const Ref<Scene> scene = m_Host.GetScene())
			scene->OnViewportResize(e.GetWidth(), e.GetHeight());
		return false;
	}
	bool RuntimeLayer::OnKeyPressed(KeyPressedEvent& e)
	{
		// F3 toggles the debug HUD; only in non-release builds; release builds do not show the internal debug HUD.
		if (e.GetRepeatCount() == 0 && e.GetKeyCode() == KeyCodes::F3)
		{
			if (EngineEnvironment::IsPackaged())
				return false;

			m_ShowGameHud = !m_ShowGameHud;
			WLD_CORE_INFO("[runtime] Debug HUD {0}", m_ShowGameHud ? "enabled" : "disabled");
			return true;
		}
		return false;
	}

	namespace
	{
		int& RuntimeAiPortStorage()
		{
			static int s_Port = 0;
			return s_Port;
		}

		std::string EscapeJsonString(const std::string& text)
		{
			std::string escaped;
			escaped.reserve(text.size() + 8);
			for (char c : text)
			{
				switch (c)
				{
				case '"': escaped += "\\\""; break;
				case '\\': escaped += "\\\\"; break;
				case '\n': escaped += "\\n"; break;
				case '\r': escaped += "\\r"; break;
				case '\t': escaped += "\\t"; break;
				default: escaped += c; break;
				}
			}
			return escaped;
		}

#if defined(_WIN32)
		void EnsureRuntimeWinsock()
		{
			static bool s_Initialized = false;
			if (!s_Initialized)
			{
				WSADATA data {};
				WSAStartup(MAKEWORD(2, 2), &data);
				s_Initialized = true;
			}
		}

		int WaitSocketSlice(SOCKET sock, bool readable, bool writable)
		{
			fd_set readSet;
			fd_set writeSet;
			FD_ZERO(&readSet);
			FD_ZERO(&writeSet);
			if (readable)
				FD_SET(sock, &readSet);
			if (writable)
				FD_SET(sock, &writeSet);
			timeval timeout { 0, 100 * 1000 };
			return select(0, readable ? &readSet : nullptr, writable ? &writeSet : nullptr, nullptr, &timeout);
		}

		bool SendAllSlice(SOCKET client, const std::atomic<bool>& running, const std::string& payload)
		{
			size_t sent = 0;
			int stopSlices = 0;
			while (sent < payload.size())
			{
				const bool stopping = !running.load();
				if (stopping && stopSlices >= 2)
					return false;
				const int writable = WaitSocketSlice(client, false, true);
				if (stopping)
					++stopSlices;
				if (writable < 0)
					return false;
				if (writable == 0)
					continue;
				const int written = send(client, payload.data() + sent, static_cast<int>(payload.size() - sent), 0);
				if (written <= 0)
					return false;
				sent += static_cast<size_t>(written);
			}
			return true;
		}
#endif
	}

	void SetRuntimeAiControlPort(int port)
	{
		RuntimeAiPortStorage() = port;
	}

	int GetRuntimeAiControlPort()
	{
		if (RuntimeAiPortStorage() <= 0)
		{
			if (const char* envPort = std::getenv("WLD_RUNTIME_AI_PORT"))
			{
				const int parsed = std::atoi(envPort);
				if (parsed > 0)
					RuntimeAiPortStorage() = parsed;
			}
		}
		return RuntimeAiPortStorage();
	}

	struct RuntimeLayer::RuntimeAiServerState
	{
		struct PendingRequest
		{
			uint64_t Id = 0;
			std::string Command;
			std::map<std::string, std::string> Args;
			std::string Response;
			bool Done = false;
			std::mutex Mutex;
			std::condition_variable Cv;
		};

		std::atomic<bool> Running { false };
		uint16_t Port = 0;
		uintptr_t ListenSocket = static_cast<uintptr_t>(~0ull);
		std::thread ListenThread;
		std::mutex QueueMutex;
		std::deque<std::shared_ptr<PendingRequest>> Queue;
	};

	void RuntimeLayer::StartAiControlServer()
	{
#if defined(_WIN32)
		const int port = GetRuntimeAiControlPort();
		if (port <= 0)
			return;
		if (m_AiServer && m_AiServer->Running.load())
			return;

		EnsureRuntimeWinsock();
		const SOCKET listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
		if (listener == INVALID_SOCKET)
		{
			WLD_CORE_ERROR("[runtime-ai] socket() failed: {0}", WSAGetLastError());
			return;
		}

		BOOL reuseAddr = TRUE;
		setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&reuseAddr), sizeof(reuseAddr));

		sockaddr_in address {};
		address.sin_family = AF_INET;
		address.sin_port = htons(static_cast<uint16_t>(port));
		address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
		if (bind(listener, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0)
		{
			WLD_CORE_ERROR("[runtime-ai] bind 127.0.0.1:{0} failed: {1}", port, WSAGetLastError());
			closesocket(listener);
			return;
		}
		if (listen(listener, 4) != 0)
		{
			WLD_CORE_ERROR("[runtime-ai] listen failed: {0}", WSAGetLastError());
			closesocket(listener);
			return;
		}

		m_AiServer = std::make_unique<RuntimeAiServerState>();
		m_AiServer->Port = static_cast<uint16_t>(port);
		m_AiServer->ListenSocket = static_cast<uintptr_t>(listener);
		m_AiServer->Running.store(true);

		RuntimeAiServerState* server = m_AiServer.get();
		m_AiServer->ListenThread = std::thread([server]()
		{
			while (server->Running.load())
			{
				const SOCKET listenSock = static_cast<SOCKET>(server->ListenSocket);
				if (listenSock == INVALID_SOCKET)
					break;
				const int readable = WaitSocketSlice(listenSock, true, false);
				if (readable <= 0)
				{
					if (readable < 0)
						break;
					continue;
				}
				if (!server->Running.load())
					break;
				const SOCKET client = accept(listenSock, nullptr, nullptr);
				if (client == INVALID_SOCKET)
					continue;

				std::string buffer;
				char chunk[4096];
				bool alive = true;
				while (alive && server->Running.load())
				{
					const int clientReady = WaitSocketSlice(client, true, false);
					if (clientReady < 0)
						break;
					if (clientReady == 0)
						continue;
					const int received = recv(client, chunk, sizeof(chunk), 0);
					if (received <= 0)
						break;
					buffer.append(chunk, static_cast<size_t>(received));

					size_t newline = 0;
					while ((newline = buffer.find('\n')) != std::string::npos)
					{
						std::string line = buffer.substr(0, newline);
						buffer.erase(0, newline + 1);
						while (!line.empty() && (line.back() == '\r' || line.back() == ' '))
							line.pop_back();
						if (line.empty())
							continue;

						std::string parseError;
						auto parsedOpt = Wui::JsonValue::Parse(line, &parseError);
						std::string response;
						if (!parsedOpt || parsedOpt->type != Wui::JsonValue::Type::Object)
						{
							response = "{\"id\":0,\"seq\":0,\"ok\":false,\"error\":\"bad json: " + EscapeJsonString(parseError) + "\"}\n";
						}
						else
						{
							auto req = std::make_shared<RuntimeAiServerState::PendingRequest>();
							for (const auto& kv : parsedOpt->Object)
							{
								if (kv.first == "id" || kv.first == "seq")
								{
									req->Id = static_cast<uint64_t>(kv.second.AsNumber(std::strtod(kv.second.AsString().c_str(), nullptr)));
								}
								else if (kv.first == "cmd")
								{
									req->Command = kv.second.AsString();
								}
								else if (kv.first == "args" && kv.second.type == Wui::JsonValue::Type::Object)
								{
									for (const auto& argKv : kv.second.Object)
									{
										req->Args[argKv.first] = (argKv.second.type == Wui::JsonValue::Type::String)
											? argKv.second.AsString()
											: argKv.second.Dump();
									}
								}
								else
								{
									req->Args[kv.first] = (kv.second.type == Wui::JsonValue::Type::String)
										? kv.second.AsString()
										: kv.second.Dump();
								}
							}

							bool stopping = false;
							{
								std::lock_guard<std::mutex> lock(server->QueueMutex);
								stopping = !server->Running.load();
								if (!stopping)
									server->Queue.push_back(req);
							}
							if (stopping)
							{
								response = "{\"id\":" + std::to_string(req->Id) + ",\"seq\":" + std::to_string(req->Id)
									+ ",\"ok\":false,\"error\":\"server stopping\"}\n";
							}
							else
							{
								std::unique_lock<std::mutex> lock(req->Mutex);
								if (!req->Cv.wait_for(lock, std::chrono::seconds(10), [&] { return req->Done; }))
								{
									response = "{\"id\":" + std::to_string(req->Id) + ",\"seq\":" + std::to_string(req->Id)
										+ ",\"ok\":false,\"error\":\"timeout waiting for runtime main thread\"}\n";
								}
								else
								{
									response = req->Response + "\n";
								}
							}
						}

						if (!SendAllSlice(client, server->Running, response))
						{
							alive = false;
							break;
						}
					}
				}
				closesocket(client);
			}
		});

		WLD_CORE_INFO("[runtime-ai] control channel listening on 127.0.0.1:{0}", port);
#endif
	}

	void RuntimeLayer::StopAiControlServer()
	{
#if defined(_WIN32)
		if (!m_AiServer)
			return;
		if (m_AiServer->Running.exchange(false))
		{
			std::deque<std::shared_ptr<RuntimeAiServerState::PendingRequest>> pending;
			{
				std::lock_guard<std::mutex> lock(m_AiServer->QueueMutex);
				pending.swap(m_AiServer->Queue);
			}
			for (const auto& req : pending)
			{
				{
					std::lock_guard<std::mutex> lock(req->Mutex);
					if (!req->Done)
					{
						req->Done = true;
						req->Response = "{\"id\":" + std::to_string(req->Id) + ",\"seq\":" + std::to_string(req->Id)
							+ ",\"ok\":false,\"error\":\"server stopping\"}";
					}
				}
				req->Cv.notify_all();
			}
			if (m_AiServer->ListenThread.joinable())
				m_AiServer->ListenThread.join();
			if (m_AiServer->ListenSocket != static_cast<uintptr_t>(~0ull))
			{
				closesocket(static_cast<SOCKET>(m_AiServer->ListenSocket));
				m_AiServer->ListenSocket = static_cast<uintptr_t>(~0ull);
			}
		}
		m_AiServer.reset();
#endif
	}

	void RuntimeLayer::PumpAiControlRequests()
	{
		if (!m_AiServer || !m_AiServer->Running.load())
			return;

		for (;;)
		{
			std::shared_ptr<RuntimeAiServerState::PendingRequest> req;
			{
				std::lock_guard<std::mutex> lock(m_AiServer->QueueMutex);
				if (m_AiServer->Queue.empty())
					break;
				req = m_AiServer->Queue.front();
				m_AiServer->Queue.pop_front();
			}

			std::string result;
			std::string error;
			bool ok = false;
			try
			{
				ok = ExecuteRuntimeAiCommand(req->Command, req->Args, result, error);
			}
			catch (const std::exception& ex)
			{
				ok = false;
				error = std::string("runtime command threw: ") + ex.what();
			}
			catch (...)
			{
				ok = false;
				error = "runtime command threw an unknown exception";
			}

			std::ostringstream out;
			out << "{\"id\":" << req->Id << ",\"seq\":" << req->Id << ",\"ok\":" << (ok ? "true" : "false");
			if (ok)
				out << ",\"result\":\"" << EscapeJsonString(result) << "\"";
			else
				out << ",\"error\":\"" << EscapeJsonString(error) << "\"";
			out << "}";

			{
				std::lock_guard<std::mutex> lock(req->Mutex);
				req->Response = out.str();
				req->Done = true;
			}
			req->Cv.notify_all();
		}
	}

	bool RuntimeLayer::ExecuteRuntimeAiCommand(const std::string& cmd,
		const std::map<std::string, std::string>& args,
		std::string& result,
		std::string& error)
	{
		auto arg = [&](const char* key, const std::string& fallback = std::string()) -> std::string
		{
			const auto it = args.find(key);
			return it != args.end() ? it->second : fallback;
		};

		if (cmd == "ui.text")
		{
			result = m_AiUiText;
			return true;
		}
		if (cmd == "ui.click")
		{
			auto coordinate = [](const std::string& value, float limit, float& out) {
				const auto end = value.data() + value.size();
				const auto parsed = std::from_chars(value.data(), end, out);
				return parsed.ec == std::errc{} && parsed.ptr == end && std::isfinite(out) && out >= 0 && out < limit;
			};
			glm::vec2 pos{};
			if (!coordinate(arg("x"), m_AiUiSize.x, pos.x) || !coordinate(arg("y"), m_AiUiSize.y, pos.y))
			{
				error = "click outside viewport";
				return false;
			}
			Wui::WuiScriptedInput::Get().QueueClick(m_UiHost.WindowKey(), pos);
			result = "queued";
			return true;
		}
		if (cmd == "net.rehostLocal")
		{
			auto& net = Network::NetSession::Get();
			const uint16_t port = net.Port();
			if (net.GetRole() != Network::Role::Host || !port)
			{
				error = "a local listen host is required";
				return false;
			}
			net.Leave();
			auto operation = net.Host(port);
			if (!operation || net.Operation(operation) == Network::OperationState::Failed)
			{
				error = "local restart failed";
				return false;
			}
			result = "restarted";
			return true;
		}
		if (cmd == "net.travel")
		{
			if (!Network::NetSession::Get().Travel(arg("level").c_str()))
			{
				error = "level change not accepted";
				return false;
			}
			result = "queued";
			return true;
		}
		if (cmd == "net.status")
		{
			result = Network::NetSession::Get().Status();
			return true;
		}
		if (cmd == "net.send")
		{
			const auto body = arg("data");
			const auto id = std::strtoul(arg("message").c_str(), nullptr, 10);
			const auto object = std::strtoull(arg("object", "0").c_str(), nullptr, 10);
			const auto seq = std::strtoull(arg("sequence", "0").c_str(), nullptr, 10);
			if (!Network::NetSession::Get().Send(id, body.data(), static_cast<uint32_t>(body.size()), 0, object, seq))
			{
				error = "request not accepted"; return false;
			}
			result = "accepted";
			return true;
		}
		if (cmd == "net.suspend" || cmd == "net.resume")
		{
			auto& net = Network::NetSession::Get();
			if (cmd == "net.suspend" ? !net.Suspend() : !net.Resume())
			{
				error = "session cannot change connection state";
				return false;
			}
			result = "accepted";
			return true;
		}
		if (cmd == "net.ready")
		{
			if (!Network::NetSession::Get().SetReady(arg("ready") == "true"))
			{
				error = "no local participant"; return false;
			}
			result = "accepted";
			return true;
		}
		if (cmd == "scene.list")
		{
			std::ostringstream out;
			out << "[";
			bool first = true;
			if (const Ref<Scene> scenePtr = m_Host.GetScene())
			{
				const Scene& scene = *scenePtr;
				const entt::registry& registry = scene.GetRegistry();
				for (auto handle : registry.view<TagComponent>())
				{
					if (!first)
						out << ",";
					first = false;
					const std::string& tag = StringPool::Get().NameOf(registry.get<TagComponent>(handle).Tag);
					out << "{\"handle\":" << static_cast<uint32_t>(handle)
						<< ",\"name\":\"" << EscapeJsonString(tag) << "\"";
					if (const auto* tr = registry.try_get<TransformComponent>(handle))
					{
						out << ",\"location\":[" << tr->Location.x << "," << tr->Location.y << "," << tr->Location.z << "]";
					}
					out << "}";
				}
			}
			out << "]";
			result = out.str();
			return true;
		}

		if (cmd == "scene.get")
		{
			const Ref<Scene> scenePtr = m_Host.GetScene();
			if (!scenePtr)
			{
				error = "no active runtime scene";
				return false;
			}
			const Scene& scene = *scenePtr;
			const entt::registry& registry = scene.GetRegistry();
			entt::entity target = entt::null;

			if (!arg("handle").empty())
			{
				const auto candidate = static_cast<entt::entity>(std::strtoul(arg("handle").c_str(), nullptr, 10));
				if (registry.valid(candidate))
					target = candidate;
			}
			else if (!arg("name").empty())
			{
				const std::string wanted = arg("name");
				for (auto handle : registry.view<TagComponent>())
				{
					if (StringPool::Get().NameOf(registry.get<TagComponent>(handle).Tag) == wanted)
					{
						target = handle;
						break;
					}
				}
			}

			if (target == entt::null || !registry.valid(target))
			{
				error = "entity not found (specify handle or name)";
				return false;
			}

			std::ostringstream out;
			out << "{\"handle\":" << static_cast<uint32_t>(target);
			if (const auto* tag = registry.try_get<TagComponent>(target))
				out << ",\"name\":\"" << EscapeJsonString(StringPool::Get().NameOf(tag->Tag)) << "\"";
			if (const auto* tr = registry.try_get<TransformComponent>(target))
			{
				const glm::vec3 loc = tr->Location;
				const glm::vec3 rot = tr->GetEulerAngles();
				const glm::vec3 scl = tr->Scale;
				out << ",\"location\":[" << loc.x << "," << loc.y << "," << loc.z << "]"
					<< ",\"rotation\":[" << rot.x << "," << rot.y << "," << rot.z << "]"
					<< ",\"scale\":[" << scl.x << "," << scl.y << "," << scl.z << "]";
			}
			out << "}";
			result = out.str();
			return true;
		}

		if (cmd == "scene.query")
		{
			const std::string filterName = arg("name");
			const std::string filterComp = arg("component");
			std::ostringstream out;
			out << "[";
			bool first = true;
			if (const Ref<Scene> scenePtr = m_Host.GetScene())
			{
				const Scene& scene = *scenePtr;
				const entt::registry& registry = scene.GetRegistry();
				for (auto handle : registry.view<TagComponent>())
				{
					const std::string& tag = StringPool::Get().NameOf(registry.get<TagComponent>(handle).Tag);
					if (!filterName.empty() && tag.find(filterName) == std::string::npos)
						continue;
					if (!filterComp.empty())
					{
						bool hasComp = false;
						if (filterComp == "TagComponent" || filterComp == "Tag")
							hasComp = registry.all_of<TagComponent>(handle);
						else if (filterComp == "TransformComponent" || filterComp == "Transform")
							hasComp = registry.all_of<TransformComponent>(handle);
						else if (filterComp == "MeshRendererComponent" || filterComp == "MeshRenderer")
							hasComp = registry.all_of<MeshRendererComponent>(handle);
						else if (filterComp == "CameraComponent" || filterComp == "Camera")
							hasComp = registry.all_of<CameraComponent>(handle);
						else
							hasComp = true;
						if (!hasComp)
							continue;
					}
					if (!first)
						out << ",";
					first = false;
					out << "{\"handle\":" << static_cast<uint32_t>(handle)
						<< ",\"name\":\"" << EscapeJsonString(tag) << "\"";
					if (const auto* tr = registry.try_get<TransformComponent>(handle))
					{
						out << ",\"location\":[" << tr->Location.x << "," << tr->Location.y << "," << tr->Location.z << "]";
					}
					out << "}";
				}
			}
			out << "]";
			result = out.str();
			return true;
		}

		if (cmd == "prof.stats")
		{
			const float dt = std::max(0.0001f, m_LastFrameDeltaSeconds);
			const float fps = 1.0f / dt;
			const float frameMs = dt * 1000.0f;
			size_t entityCount = 0;
			if (const Ref<Scene> scenePtr = m_Host.GetScene())
			{
				const Scene& scene = *scenePtr;
				entityCount = scene.GetRegistry().view<TagComponent>().size();
			}
			const auto telemetry = Profiling::Telemetry::GetStats();
			std::ostringstream out;
			out << "{\"fps\":" << fps
				<< ",\"frameMs\":" << frameMs
				<< ",\"entityCount\":" << entityCount
				<< ",\"frameIndex\":" << telemetry.FrameIndex
				<< ",\"p50Ms\":" << telemetry.Frame.P50Ms
				<< ",\"p95Ms\":" << telemetry.Frame.P95Ms
				<< ",\"jankCount\":" << telemetry.Frame.JankCount
				<< "}";
			result = out.str();
			return true;
		}

		if (cmd == "capture.frame" || cmd == "capture.screen" || cmd == "capture.scene")
		{
			const std::string rawPath = arg("path", "runtime_capture.ppm");
			if (rawPath.empty())
			{
				error = "missing path parameter";
				return false;
			}
			const std::filesystem::path capturePath = std::filesystem::u8path(rawPath);
			if (capturePath.has_parent_path())
			{
				std::error_code ec;
				std::filesystem::create_directories(capturePath.parent_path(), ec);
			}
			Renderer::RequestPresentCapture(nullptr, capturePath,
				Application::Get().GetWindow().GetWidth(), Application::Get().GetWindow().GetHeight());
			result = "{\"status\":\"queued\",\"path\":\"" + EscapeJsonString(capturePath.string()) + "\"}";
			return true;
		}

		if (cmd == "playtest.run")
		{
			const World::Ai::PlaytestConfig cfg = World::Ai::PlaytestRunner::ParseConfig(args);
			const World::Ai::PlaytestResult playRes = World::Ai::PlaytestRunner::Run(cfg, m_Host.GetScene().get());
			result = playRes.ToJson();
			if (!playRes.pass && !playRes.failures.empty())
				error = playRes.failures.front();
			return playRes.pass;
		}

		if (cmd == "state.dump")
		{
			size_t entityCount = 0;
			if (const Ref<Scene> scenePtr = m_Host.GetScene())
			{
				const Scene& scene = *scenePtr;
				entityCount = scene.GetRegistry().view<TagComponent>().size();
			}
			const float dt = std::max(0.0001f, m_LastFrameDeltaSeconds);
			std::ostringstream out;
			out << "{\"host\":\"runtime\",\"entityCount\":" << entityCount
				<< ",\"fps\":" << (1.0f / dt)
				<< ",\"window\":[" << Application::Get().GetWindow().GetWidth() << ","
				<< Application::Get().GetWindow().GetHeight() << "]}";
			result = out.str();
			return true;
		}

		if (cmd == "quit")
		{
			Application::Get().Close();
			result = "closing";
			return true;
		}

		if (World::Ai::CommandRegistry::Get().HasCommand(cmd))
		{
			return World::Ai::CommandRegistry::Get().Dispatch(cmd, args, result, error);
		}

		error = "unknown runtime command '" + cmd + "'";
		return false;
	}

}
