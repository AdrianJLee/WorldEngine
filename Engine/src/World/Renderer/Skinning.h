#pragma once


#include "World/Asset/WModelIO.h"
#include "World/Core/Export.h"

#include <glm/glm.hpp>

#include <cstdint>
#include <vector>

namespace World
{
	namespace WModelIO = Asset::WModelIO;

	struct AnimationSample { uint32_t Node = 0; WModelIO::WModelAnimationPath Path; glm::vec4 Value; };
	WLD_API std::vector<AnimationSample> SampleAnimation(
		const Asset::WModelAnimation& animation, float time);

	WLD_API std::vector<glm::mat4> BuildJointMatrices(const Asset::WModelSkin& skin,
		const std::vector<glm::mat4>& jointWorld, const glm::mat4& meshWorld);
}
