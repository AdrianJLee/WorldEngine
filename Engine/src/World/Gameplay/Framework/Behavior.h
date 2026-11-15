#pragma once

#include "World/Core/Export.h"
#include "World/Core/Timestep.h"
#include "World/Gameplay/Framework/EventBus.h"
#include "World/Scene/Entity.h"

#include <cstdint>
#include <string>

namespace World::Gameplay
{
	struct BehaviorDesc
	{
		std::string ModuleId;
		std::string StableId;
		uint32_t SchemaVersion = 1;
	};

	class WLD_API IBehavior
	{
	public:
		IBehavior();
		virtual ~IBehavior();

		virtual const BehaviorDesc& GetDesc() const = 0;
		virtual void OnCreate(Entity self);
		virtual void OnUpdate(Entity self, Timestep dt);
		virtual void OnFixedUpdate(Entity self, Timestep dt);
		virtual void OnEvent(Entity self, const EventValue& event);
		virtual void OnDestroy(Entity self);
	};
}
