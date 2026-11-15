#pragma once

#include "World/Core/Export.h"
#include "World/Gameplay/Prefab/PrefabTypes.h"
#include "World/Scene/Entity.h"
#include "World/Scene/Scene.h"
#include "World/Schema/Schema.h"

#include <string>
#include <unordered_map>

namespace World::Gameplay
{
	class WLD_API PrefabDiffSerializer
	{
	public:
		static bool DiffEntityComponents(
			const Entity& instanceEntity,
			const Entity& templateEntity,
			const Schema::SchemaRegistry& schemas,
			std::unordered_map<std::string, std::string>& outOverrides);
	};
}
