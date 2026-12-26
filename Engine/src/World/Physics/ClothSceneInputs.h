#pragma once
#include "World/Physics/ClothSolver.h"
#include <functional>

namespace World::ClothDetail
{
	// Only the scene owns every writer of pose, wind and paint. Standalone
	// solvers allow direct particle edits and always inspect their inputs.
	struct SceneInputs
	{
		using WindSampler = std::function<glm::vec3(const glm::vec3&)>;
		const uint8_t* Frozen;
		float* WindSwing;
		// One-step view. The caller still queries colliders over the resting
		// bounds and supplies a bound on gusts at newly sampled sleepers.
		static SceneInputs Stage(ClothSolver& solver, const ClothStep& step, size_t unchanged,
			glm::vec3& low, glm::vec3& high, WindSampler sample);
	};
}
