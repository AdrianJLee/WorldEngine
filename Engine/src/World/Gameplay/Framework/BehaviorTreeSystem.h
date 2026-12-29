#pragma once

#include "World/Core/Export.h"
#include "World/Gameplay/Framework/BehaviorTree.h"
#include <cstdint>
#include <memory>
#include <string>

namespace World
{
	class Scene;
}

namespace World::Gameplay
{
	class WLD_API BehaviorTreeSystem
	{
	public:
		static void RegisterTree(uint32_t assetId, std::shared_ptr<BehaviorNode> root);
		static void UnregisterTree(uint32_t assetId);
		static std::shared_ptr<BehaviorNode> GetTree(uint32_t assetId);
		static void ClearTrees();
		static void ClearEntityRunners();

		static std::shared_ptr<BehaviorNode> GetOrCreateTree(const std::string& assetPath);

		struct ExecutionInfo
		{
			std::string TreePath;
			std::string Error;
			uint32_t RunningNode = 0;
			BehaviorStatus Status = BehaviorStatus::Inactive;
			bool Loaded = false;
		};
		static ExecutionInfo Inspect(const Scene& scene, entt::entity entity);
		static void Stop(Scene& scene);
		static void Update(Scene& scene, float dt);
	};
}
