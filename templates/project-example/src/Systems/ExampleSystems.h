#pragma once

#include "World/Core/Log.h"
#include "World/Core/Timestep.h"
#include "World/Scene/Components.h"
#include "World/Scene/ISystem.h"
#include "World/Scene/Query.h"
#include "World/Scene/Scene.h"
#include "World/Scene/Systems/TransformSystem.h"

#include <cstddef>
#include <string_view>

namespace World::Game
{
	// ============================================================================
	//
	//
	//      Update(Scene&, Timestep);
	// ============================================================================

	class ExampleSpinSystem : public ISystem
	{
	public:
		std::string_view Name() const override { return "ExampleSpinSystem"; }
		Gameplay::SystemPhase Phase() const override { return Gameplay::SystemPhase::Update; }
		bool ParallelSafe() const override { return false; }

		void Update(Scene& scene, Timestep dt) override
		{
			const float delta = dt.GetSeconds();
			if (delta <= 0.0f)
				return;

			scene.Query<TransformComponent, const VelocityComponent>()
				.Each([delta](TransformComponent& transform, const VelocityComponent& velocity) {
					if (velocity.Linear == glm::vec3(0.0f) && velocity.Angular == glm::vec3(0.0f))
						return;
					transform.Rotation.z += kSpinRadiansPerSecond * delta;
					TransformSystem::Recalculate(transform);
				});
		}

	private:
		static constexpr float kSpinRadiansPerSecond = 0.75f;
	};

	class ExampleEntityCountSystem : public ISystem
	{
	public:
		std::string_view Name() const override { return "ExampleEntityCountSystem"; }
		Gameplay::SystemPhase Phase() const override { return Gameplay::SystemPhase::Update; }
		bool ParallelSafe() const override { return false; }

		void Update(Scene& scene, Timestep dt) override
		{
			(void)dt;
			const std::size_t count = scene.Query<UUIDComponent>().Count();
			if (m_HasLogged && count == m_LastCount)
				return;
			m_HasLogged = true;
			m_LastCount = count;
			WLD_INFO("[ExampleEntityCountSystem] entity count: {}", count);
		}

	private:
		bool m_HasLogged = false;
		std::size_t m_LastCount = 0;
	};
}
