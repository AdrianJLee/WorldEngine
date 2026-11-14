#pragma once

#include "World/Core/Export.h"
#include "World/Core/Timestep.h"
#include "World/Scene/Scene.h"

namespace World::Gameplay
{
	class WLD_API TimerSystem
	{
	public:
		static constexpr const char* kSystemName = "timer-system";

		static void BeginVariableFrame(Scene& scene, Timestep variableDt);
		static void AdvanceFixedStep(Scene& scene, Timestep fixedDt);
		static void SetFixedDeltaSeconds(Scene& scene, float seconds);
		static void SetTimeScale(Scene& scene, float scale);
		static void TriggerHitStop(Scene& scene, float durationSeconds, float slowScale = 0.05f);
		static Scene::FrameSystem MakePreFixedSystem(Scene& scene);
	};
}
