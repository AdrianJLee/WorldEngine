#pragma once

#include "World/Core/Export.h"

#include <glm/glm.hpp>

#include <cstdint>

namespace World::Math::Simd
{
	// ---------------------------------------------------------------------------
	//
	//
	WLD_API void MultiplyMat4ByVec4Batch4(const glm::mat4& transform, const glm::vec4* vertices,
		glm::vec3* outPositions);
}
