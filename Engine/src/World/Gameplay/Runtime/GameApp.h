#pragma once

#include "World/Core/Export.h"
#include "World/Core/Timestep.h"
#include "World/Gameplay/Framework/EventBus.h"
#include "World/Gameplay/Runtime/GameFlow.h"
#include "World/Gameplay/Framework/LevelService.h"
#include "World/Gameplay/Runtime/SystemRegistry.h"
#include "World/Gameplay/Framework/InputMap.h"
#include "World/Gameplay/Framework/SaveService.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace World::Gameplay
{
	// Phase timing stats per frame (for profiling panels and telemetry).
	struct FramePhaseTiming
	{
		std::string Name;
		double Milliseconds = 0.0;
	};

	struct GameAppDesc
	{
		std::string ProjectId;
		std::filesystem::path ContentRoot;
		std::string StartLevel;                 // Path to starting level / scene
		uint32_t FixedStepHz = 60;              // Fixed update frequency in Hz
		uint32_t MaxFixedStepsPerFrame = 4;     // Maximum fixed sub-steps per frame (prevents spiral of death)
		bool RunFixedWhenPaused = false;
	};

	//
	class WLD_API GameApp
	{
	public:
		using PhaseCallback = std::function<void(Timestep)>;

		static void Create(const GameAppDesc& desc);
		static void Shutdown();
		static bool Exists();
		static GameApp& Get();
		static GameApp* TryGet();

		void Tick(Timestep frameTime);

		GameFlow& Flow() { return m_Flow; }
		const GameFlow& Flow() const { return m_Flow; }
		// Level service owned by the session; host injects SceneLoader.
		LevelService& Levels() { return m_Levels; }
		const LevelService& Levels() const { return m_Levels; }
		// System registry (phases, dependencies, parallelism, and telemetry profiling).
		// Input service (actions, axes, and frame snapshots).
		InputService& Input() { return m_Input; }
		const InputService& Input() const { return m_Input; }
		SystemRegistry& Systems() { return m_Systems; }
		const SystemRegistry& Systems() const { return m_Systems; }
		EventBus& Events() { return m_Events; }
		const EventBus& Events() const { return m_Events; }
		TimerService& Timers() { return m_Timers; }
		const TimerService& Timers() const { return m_Timers; }
		uint64_t SessionId() const { return m_SessionId; }
		void CreateSaveService(SaveService::SceneProvider sceneProvider);
		SaveService* Saves() { return m_Saves.get(); }
		const SaveService* Saves() const { return m_Saves.get(); }

		void SetPhaseCallbacks(PhaseCallback fixedUpdate, PhaseCallback update, PhaseCallback lateUpdate);
		// Fixed delta time in seconds, used by physics and deterministic gameplay simulation.
		double FixedStepSeconds() const { return m_FixedStepSeconds; }
		uint32_t LastFixedSteps() const { return m_LastFixedSteps; }
		float LastFixedStepAlpha() const { return m_LastFixedStepAlpha; }
		uint64_t FrameNumber() const { return m_FrameNumber; }

		void SetPaused(bool paused) { m_Paused = paused; }
		bool IsPaused() const { return m_Paused; }

		const std::vector<FramePhaseTiming>& LastFramePhases() const { return m_FramePhases; }
		const GameAppDesc& Desc() const { return m_Desc; }

	private:
		explicit GameApp(const GameAppDesc& desc);

		GameAppDesc m_Desc;
		GameFlow m_Flow;
		LevelService m_Levels;
		SystemRegistry m_Systems;
		EventBus m_Events;
		TimerService m_Timers;
		std::unique_ptr<SaveService> m_Saves;
		InputService m_Input;
		uint64_t m_SessionId = 0;
		double m_FixedStepSeconds = 1.0 / 60.0;
		double m_Accumulator = 0.0;
		uint32_t m_LastFixedSteps = 0;
		float m_LastFixedStepAlpha = 0.0f;
		uint64_t m_FrameNumber = 0;
		bool m_Paused = false;
		PhaseCallback m_FixedUpdate;
		PhaseCallback m_Update;
		PhaseCallback m_LateUpdate;
		std::vector<FramePhaseTiming> m_FramePhases;
	};
}
