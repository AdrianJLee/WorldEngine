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

	// 游戏会话(P2a §3.1):Editor 的 Play/Simulate 与 Runtime 走同一条 Tick 路径。
	//
	// Tick 内的固定顺序(对外契约,不得随意调整):
	//   Flow 安全点 -> FixedUpdate(0..MaxSteps) -> Update -> LateUpdate -> (宿主渲染) -> 阶段计时归集
	// 阶段回调由宿主/子系统注册;W5 起由 SystemRegistry 托管,但顺序不变。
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
		// P2 W4:事件总线与计时器服务(会话级;脚本事件桥与 C++ 宿主共用同一个实例)。
		//   - Timers().Advance 在每个固定步内、FixedUpdate/Systems 之前调用(暂停即冻结);
		//   - Events().DispatchPending 在帧末(Update+Late 之后)调用,且**暂停时也投递**。
		EventBus& Events() { return m_Events; }
		const EventBus& Events() const { return m_Events; }
		TimerService& Timers() { return m_Timers; }
		const TimerService& Timers() const { return m_Timers; }
		// 会话身份:GameApp(含其 EventBus/TimerService)重建后必然变化。
		// 脚本事件桥用它判断"绑定的总线是否还是同一个会话",不能只比较对象指针(地址可能被复用)。
		uint64_t SessionId() const { return m_SessionId; }
		// W8:存档服务。场景来源由宿主注入(GameHost 持有当前场景):
		// 未注入前 Saves() 返回 nullptr,宿主可在拿到场景后调用 CreateSaveService。
		void CreateSaveService(SaveService::SceneProvider sceneProvider);
		SaveService* Saves() { return m_Saves.get(); }
		const SaveService* Saves() const { return m_Saves.get(); }

		// 阶段回调:未设置时该阶段为空转。fixed 可能在一帧内被调用 0..MaxFixedStepsPerFrame 次。
		void SetPhaseCallbacks(PhaseCallback fixedUpdate, PhaseCallback update, PhaseCallback lateUpdate);
		// Fixed delta time in seconds, used by physics and deterministic gameplay simulation.
		double FixedStepSeconds() const { return m_FixedStepSeconds; }
		uint32_t LastFixedSteps() const { return m_LastFixedSteps; }
		// P6:本帧"余量 / 固定步" = 固定步长插值系数(0..1)。表现层用它在上一个固定步位姿与
		// 本帧位姿之间插值,**affects presentation interpolation only, without modifying authoritative simulation data**。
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
		// P6:见 LastFixedStepAlpha()。
		float m_LastFixedStepAlpha = 0.0f;
		uint64_t m_FrameNumber = 0;
		bool m_Paused = false;
		PhaseCallback m_FixedUpdate;
		PhaseCallback m_Update;
		PhaseCallback m_LateUpdate;
		std::vector<FramePhaseTiming> m_FramePhases;
	};
}
