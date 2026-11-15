#pragma once

#include "World/Core/Export.h"
#include "World/Core/Timestep.h"
#include "World/Scene/ISystem.h"

namespace World
{
	class Scene;

	class WLD_API MovementSystem : public ISystem
	{
	public:
		std::string_view Name() const override { return "MovementSystem"; }
		Gameplay::SystemPhase Phase() const override { return Gameplay::SystemPhase::Update; }
		bool ParallelSafe() const override { return true; }
		void Update(Scene& scene, Timestep dt) override;
	};
}
