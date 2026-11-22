#pragma once

#include "World/Animation/AnimGraph.h"
#include "World/Asset/WModelIO.h"
#include "World/Core/Export.h"

#include <entt.hpp>
#include <glm/glm.hpp>

#include <cstdint>
#include <vector>

namespace World
{
	class Scene;

	struct WLD_API IkChainRequest
	{
		int32_t Root = -1;
		int32_t Mid = -1;
		int32_t End = -1;
		glm::vec3 TargetModel { 0.0f };
		glm::vec3 PoleDirectionModel { 0.0f, 0.0f, 1.0f };
		float Weight = 1.0f;
	};

	class WLD_API IkSystem
	{
	public:
		static void BeginFrame(Scene& scene);

		static bool SolveTwoBone(const Asset::WModelData& model, AnimPose& pose, const IkChainRequest& request);

		// Multi-bone FABRIK (Forward And Backward Reaching Inverse Kinematics) solver for arbitrary N>=2 chains.
		static bool SolveFabrik(const Asset::WModelData& model, AnimPose& pose,
			const std::vector<int32_t>& chainNodes, const glm::vec3& targetModel,
			float weight = 1.0f, uint32_t maxIterations = 12u, float tolerance = 1e-3f);

		static void ApplyToPose(Scene& scene, entt::entity owner, const Asset::WModelData& model,
			const glm::mat4& characterWorld, AnimPose& pose, bool grounded,
			float deltaSeconds = 1.0f / 60.0f);

		static void ClearSpringBoneCache();
		static void EndFrame();
	};
}
