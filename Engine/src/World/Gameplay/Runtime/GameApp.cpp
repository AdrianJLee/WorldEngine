#include "World/Gameplay/Runtime/GameApp.h"

#include "World/Asset/ProjectManifest.h"
#include "World/Core/Log.h"
#include "World/Core/EngineHostMode.h"
#include "World/Network/NetSession.h"
#include "World/Script/Bindings/BindServicesNetwork.h"
#include "World/Gameplay/Framework/GamepadBackend.h"
#include "World/Gameplay/Framework/InputSettings.h"
#include "World/Utils/Paths.h"

#include <algorithm>
#include <chrono>
#include <memory>
#include <stdexcept>
#include <system_error>
#include <utility>

namespace World::Gameplay
{
	namespace
	{
		std::unique_ptr<GameApp> s_Instance;
		uint64_t s_NextSessionId = 0;

		constexpr double kMaxFrameSeconds = 0.25;

		using Clock = std::chrono::steady_clock;

		double ElapsedMilliseconds(Clock::time_point start)
		{
			return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
		}

		void LoadInputMapForSession(InputService& input, const std::filesystem::path& contentRoot,
			const std::string& relativeMapPath)
		{
			const std::filesystem::path root = contentRoot.empty() ? Paths::AssetRoot() : contentRoot;
			const std::filesystem::path rel = relativeMapPath.empty()
				? std::filesystem::path("input.weinput")
				: std::filesystem::u8path(relativeMapPath);
			if (root.empty())
			{
				WLD_CORE_WARN("[input] no content root: '<content root>/{0}' was not loaded, "
					"so every Input.Down/Pressed/Released/Axis read returns false/0",
					rel.generic_string());
				return;
			}
			const std::filesystem::path mapPath = root / rel;
			std::error_code existsError;
			if (!std::filesystem::exists(mapPath, existsError))
			{
				WLD_CORE_WARN("[input] '{0}' not found: every Input.Down/Pressed/Released/Axis read "
					"returns false/0 (add the file or check the project content root)",
					mapPath.string());
				return;
			}
			InputMap map;
			std::string error;
			if (!InputMap::Load(mapPath, &map, &error))
			{
				WLD_CORE_ERROR("[input] cannot load '{0}': {1}", mapPath.string(), error);
				return;
			}
			input.SetMap(std::move(map));
			WLD_CORE_INFO("[input] input map loaded from '{0}' ({1} action(s), {2} axis/axes)",
				mapPath.string(), input.GetMap().Actions().size(), input.GetMap().Axes().size());
		}
	}

	GameApp::GameApp(const GameAppDesc& desc)
		: m_Desc(desc)
	{
		m_Desc.FixedStepHz = m_Desc.FixedStepHz == 0 ? 60u : std::clamp(m_Desc.FixedStepHz, 1u, 240u);
		if (m_Desc.MaxFixedStepsPerFrame == 0)
			m_Desc.MaxFixedStepsPerFrame = 1;

		m_FixedStepSeconds = 1.0 / static_cast<double>(m_Desc.FixedStepHz);
		m_FramePhases.reserve(4);
	}

	void GameApp::CreateSaveService(SaveService::SceneProvider sceneProvider)
	{
		m_Saves = std::make_unique<SaveService>(m_Desc.ProjectId, std::move(sceneProvider));
	}

	void GameApp::Create(const GameAppDesc& desc)
	{
		if (s_Instance)
		{
			WLD_CORE_WARN("GameApp::Create ignored: session for project '{0}' already exists",
				s_Instance->m_Desc.ProjectId);
			return;
		}

		s_Instance = std::unique_ptr<GameApp>(new GameApp(desc));
		s_Instance->m_SessionId = ++s_NextSessionId;
		if (!desc.ContentRoot.empty() &&
			!Network::NetSession::Get().ConfigureProject(desc.ContentRoot.parent_path().u8string().c_str()))
			WLD_CORE_ERROR("[network] {0}", Network::NetSession::Get().Error());

		if (!EngineEnvironment::IsHeadless())
		{
			if (InputSettings::Generation() == 0)
			{
				std::filesystem::path manifestPath;
				if (Asset::ProjectManifest::Locate(std::filesystem::current_path(), &manifestPath))
					InputSettings::LoadFromProject(std::filesystem::current_path());
			}

			const Asset::InputSettingsData& inputSettings = InputSettings::Get();
			LoadInputMapForSession(s_Instance->m_Input, desc.ContentRoot, inputSettings.MapPath);
			s_Instance->m_Input.SetPairingMode(inputSettings.PairingMode == "explicit"
				? DevicePairingMode::Explicit
				: DevicePairingMode::AutoClaim);
			s_Instance->m_Input.SetMouseSensitivity(inputSettings.MouseSensitivity);
			s_Instance->m_Input.SetInvertMouseY(inputSettings.InvertMouseY);
			s_Instance->m_Input.SetDefaultDeadZone(inputSettings.DefaultDeadZone);
			s_Instance->m_Input.SetGamepadEnabled(inputSettings.EnableGamepad);

			GamepadBackend::Get().Init();
		}
		s_Instance->m_Flow.Start(FlowState::Boot, 0);

		WLD_CORE_INFO("GameApp session created: project '{0}', {1} Hz fixed step, content root '{2}'",
			s_Instance->m_Desc.ProjectId, s_Instance->m_Desc.FixedStepHz,
			s_Instance->m_Desc.ContentRoot.generic_string());
	}

	void GameApp::Shutdown()
	{
		if (!s_Instance)
			return;

		WLD_CORE_INFO("GameApp session shutdown after {0} frame(s)", s_Instance->m_FrameNumber);
		Network::NetSession::Get().Shutdown();
		ShutdownServiceNetwork();
		if (!EngineEnvironment::IsHeadless())
			GamepadBackend::Get().Shutdown();
		s_Instance.reset();
	}

	bool GameApp::Exists()
	{
		return s_Instance != nullptr;
	}

	GameApp& GameApp::Get()
	{
		WLD_CORE_ASSERT(s_Instance != nullptr, "GameApp::Get() without an active session; call Create() first");
		if (!s_Instance)
			throw std::logic_error("World::Gameplay::GameApp session does not exist");
		return *s_Instance;
	}

	GameApp* GameApp::TryGet()
	{
		return s_Instance.get();
	}

	void GameApp::SetPhaseCallbacks(PhaseCallback fixedUpdate, PhaseCallback update, PhaseCallback lateUpdate)
	{
		m_FixedUpdate = std::move(fixedUpdate);
		m_Update = std::move(update);
		m_LateUpdate = std::move(lateUpdate);
	}

	void GameApp::Tick(Timestep frameTime)
	{
		m_FramePhases.clear();
		++m_FrameNumber;
		Network::NetSession::Get().Pump();
		const bool levelReady = Network::NetSession::Get().AdvanceTravel();
		PumpServiceNetwork();

		{
			const Clock::time_point start = Clock::now();
			m_Flow.ApplyPending(m_FrameNumber);
			m_FramePhases.push_back({ "Flow", ElapsedMilliseconds(start) });
		}

		double frameSeconds = static_cast<double>(frameTime.GetSeconds());
		if (!(frameSeconds > 0.0))
			frameSeconds = 0.0;
		else if (frameSeconds > kMaxFrameSeconds)
			frameSeconds = kMaxFrameSeconds;

		const bool fixedRuns = levelReady && (!m_Paused || m_Desc.RunFixedWhenPaused);
		const bool variableRuns = levelReady && !m_Paused;

		m_LastFixedSteps = 0;
		if (fixedRuns)
		{
			const Clock::time_point start = Clock::now();
			m_Accumulator += frameSeconds;
			while (m_Accumulator >= m_FixedStepSeconds && m_LastFixedSteps < m_Desc.MaxFixedStepsPerFrame)
			{
				auto& net = Network::NetSession::Get();
				const bool timing = net.IsAuthority();
				const auto stepStart = timing ? Clock::now() : Clock::time_point{};
				net.FixedStep();
				m_Timers.Advance(m_FixedStepSeconds);
				if (m_FixedUpdate)
					m_FixedUpdate(Timestep(static_cast<float>(m_FixedStepSeconds)));
				m_Systems.RunPhase(SystemPhase::PreFixed, Timestep(static_cast<float>(m_FixedStepSeconds)));
				m_Systems.RunPhase(SystemPhase::Fixed, Timestep(static_cast<float>(m_FixedStepSeconds)));
				if (timing)
					net.RecordFixedStep(static_cast<uint32_t>(std::chrono::duration_cast<std::chrono::microseconds>(
						Clock::now() - stepStart).count()));

				m_Accumulator -= m_FixedStepSeconds;
				++m_LastFixedSteps;
			}
			if (m_LastFixedSteps >= m_Desc.MaxFixedStepsPerFrame)
				m_Accumulator = std::min(m_Accumulator, m_FixedStepSeconds);
			m_FramePhases.push_back({ "FixedUpdate", ElapsedMilliseconds(start) });
		}
		m_LastFixedStepAlpha = (fixedRuns && m_FixedStepSeconds > 0.0)
			? static_cast<float>(std::clamp(m_Accumulator / m_FixedStepSeconds, 0.0, 1.0))
			: 0.0f;

		if (variableRuns)
		{
			if (m_Update)
			{
				const Clock::time_point start = Clock::now();
				m_Update(frameTime);
				m_Systems.RunPhase(SystemPhase::Update, frameTime);
				m_FramePhases.push_back({ "Update", ElapsedMilliseconds(start) });
			}

			if (m_LateUpdate)
			{
				const Clock::time_point start = Clock::now();
				m_LateUpdate(frameTime);
				m_Systems.RunPhase(SystemPhase::Late, frameTime);
				m_FramePhases.push_back({ "LateUpdate", ElapsedMilliseconds(start) });
			}
		}

		{
			const Clock::time_point start = Clock::now();
			m_Events.DispatchPending();
			m_FramePhases.push_back({ "Events", ElapsedMilliseconds(start) });
		}
	}
}
