#include "wldpch.h"
#include "World/Gameplay/Framework/Behavior.h"

namespace World::Gameplay
{
	IBehavior::IBehavior() = default;
	IBehavior::~IBehavior() = default;

	void IBehavior::OnCreate(Entity self) { (void)self; }
	void IBehavior::OnUpdate(Entity self, Timestep dt) { (void)self; (void)dt; }
	void IBehavior::OnFixedUpdate(Entity self, Timestep dt) { (void)self; (void)dt; }
	void IBehavior::OnEvent(Entity self, const EventValue& event) { (void)self; (void)event; }
	void IBehavior::OnDestroy(Entity self) { (void)self; }
}
