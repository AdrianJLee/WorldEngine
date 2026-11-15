#pragma once

#include <glm/glm.hpp>

namespace World
{
	//
	//
	inline glm::mat4 AdaptViewProjectionToBackend(const glm::mat4& viewProjection, bool vulkan)
	{
		if (!vulkan)
			return viewProjection;

		glm::mat4 adapted = viewProjection;
		adapted[0][1] = -adapted[0][1];
		adapted[1][1] = -adapted[1][1];
		adapted[2][1] = -adapted[2][1];
		adapted[3][1] = -adapted[3][1];
		for (int column = 0; column < 4; ++column)
			adapted[column][2] = 0.5f * adapted[column][2] + 0.5f * adapted[column][3];
		return adapted;
	}

	//
	inline glm::mat4 AdaptViewProjectionForOffscreen(const glm::mat4& viewProjection, bool vulkan)
	{
		if (!vulkan)
			return viewProjection;

		glm::mat4 adapted = viewProjection;
		for (int column = 0; column < 4; ++column)
			adapted[column][2] = 0.5f * adapted[column][2] + 0.5f * adapted[column][3];
		return adapted;
	}
}
