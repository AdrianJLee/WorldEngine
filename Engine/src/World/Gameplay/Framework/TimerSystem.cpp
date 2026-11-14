#include "wldpch.h"
#include "World/Gameplay/Framework/TimerSystem.h"

#include <algorithm>
#include <utility>

namespace World::Gameplay
{
	namespace
	{
		constexpr bool kTimerSystemParallelSafe = false;
		float s_HitStopRemaining = 0.0f;
		float s_BaseTimeScale = 1.0f;
		bool s_HitStopActive = false;
	}

	void TimerSystem::BeginVariableFrame(Scene& scene, Timestep variableDt)
	{
		Scene::FrameTimeService& time = scene.MutableTime();
		const float unscaled = variableDt.GetSeconds();
		if (s_HitStopActive)
		{
			s_HitStopRemaining -= unscaled;
			if (s_HitStopRemaining <= 0.0f)
			{
				s_HitStopRemaining = 0.0f;
				s_HitStopActive = false;
				time.TimeScale = s_BaseTimeScale;
			}
		}
		time.UnscaledDeltaSeconds = unscaled;
		time.DeltaSeconds = unscaled * time.TimeScale;
		time.ElapsedSeconds += static_cast<double>(time.DeltaSeconds);
		++time.FrameCount;
	}

	void TimerSystem::AdvanceFixedStep(Scene& scene, Timestep fixedDt)
	{
		Scene::FrameTimeService& time = scene.MutableTime();
		time.FixedDeltaSeconds = fixedDt.GetSeconds();
		++time.FixedStepCount;
	}

	void TimerSystem::SetFixedDeltaSeconds(Scene& scene, float seconds)
	{
		if (seconds > 0.0f)
			scene.MutableTime().FixedDeltaSeconds = seconds;
	}

	void TimerSystem::SetTimeScale(Scene& scene, float scale)
	{
		const float clamped = std::clamp(scale, 0.0f, 100.0f);
		s_BaseTimeScale = clamped;
		s_HitStopActive = false;
		s_HitStopRemaining = 0.0f;
		scene.MutableTime().TimeScale = clamped;
	}

	void TimerSystem::TriggerHitStop(Scene& scene, float durationSeconds, float slowScale)
	{
		if (durationSeconds <= 0.0f)
			return;
		Scene::FrameTimeService& time = scene.MutableTime();
		if (!s_HitStopActive)
			s_BaseTimeScale = time.TimeScale > 0.0f ? time.TimeScale : 1.0f;
		s_HitStopActive = true;
		s_HitStopRemaining = std::max(s_HitStopRemaining, durationSeconds);
		time.TimeScale = std::clamp(slowScale, 0.0f, 1.0f);
	}

	Scene::FrameSystem TimerSystem::MakePreFixedSystem(Scene& scene)
	{
		Scene::FrameSystem system;
		system.Name = kSystemName;
		system.ParallelSafe = kTimerSystemParallelSafe;
		system.Phase = SystemPhase::PreFixed;
		system.Owner = "Builtin";
		system.Update = [&scene](Timestep fixedDt) { AdvanceFixedStep(scene, fixedDt); };
		return system;
	}
}
