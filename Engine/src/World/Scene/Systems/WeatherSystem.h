#pragma once

#include "World/Core/Export.h"
#include "World/Core/Timestep.h"
#include "World/Scene/ISystem.h"
#include "World/Environment/WeatherSimulation.h"

namespace World
{
	class Scene;

	class WLD_API WeatherSystem : public ISystem
	{
	public:
		std::string_view Name() const override { return "WeatherSystem"; }
		Gameplay::SystemPhase Phase() const override { return Gameplay::SystemPhase::Update; }
		bool ParallelSafe() const override { return true; }
		void DeclareAccess(SystemAccess& access) override;
		void Update(Scene& scene, Timestep dt) override;

		static WeatherAtmosphereParams GetAtmosphere(const Scene& scene);
		static WeatherAtmosphereParams GetAtmosphereAt(const Scene& scene, const glm::vec3& worldPos);
		static void SetTimeOfDay(Scene& scene, float hours);
		static void TransitionTo(Scene& scene, const WeatherProfile& targetProfile, float durationSeconds);
	};
}