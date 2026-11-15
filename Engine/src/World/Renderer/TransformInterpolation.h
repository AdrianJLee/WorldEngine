#pragma once

//
//
// Transform interpolation between physics simulation states for smooth presentation:

#include "World/Core/Export.h"
#include "World/Scene/Systems/TransformSystem.h"

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

namespace World
{
	inline glm::vec3 NormalizedMatrixColumn(const glm::mat4& matrix, int index)
	{
		const glm::vec3 column(matrix[index]);
		const float length = glm::length(column);
		if (length > 1e-8f) return column / length;
		return glm::vec3(index == 0 ? 1.0f : 0.0f, index == 1 ? 1.0f : 0.0f, index == 2 ? 1.0f : 0.0f);
	}

	//
	//
	inline glm::mat4 InterpolateRigidTransform(const glm::vec3& previousLocation,
		const glm::quat& previousRotation, const glm::vec3& previousScale,
		const glm::vec3& currentLocation, const glm::quat& currentRotation,
		const glm::vec3& currentScale, float alpha)
	{
		if (alpha <= 0.0f)
			return TransformSystem::Compose(previousLocation, previousRotation, previousScale);
		if (alpha >= 1.0f)
			return TransformSystem::Compose(currentLocation, currentRotation, currentScale);

		const glm::quat rotation = glm::slerp(previousRotation, currentRotation, alpha);
		const glm::vec3 position = glm::mix(previousLocation, currentLocation, alpha);

		glm::mat4 result = glm::translate(glm::mat4(1.0f), position) * glm::mat4_cast(rotation);
		result[0] *= currentScale.x;
		result[1] *= currentScale.y;
		result[2] *= currentScale.z;
		return result;
	}

	inline glm::mat4 InterpolateRigidTransform(const glm::mat4& previous, const glm::mat4& current, float alpha)
	{
		// Clamp alpha parameter to [0, 1].
		if (alpha <= 0.0f) return previous;
		if (alpha >= 1.0f) return current;

		const glm::vec3 previousPosition(previous[3]);
		const glm::vec3 currentPosition(current[3]);
		const glm::mat3 previousRotation(NormalizedMatrixColumn(previous, 0),
			NormalizedMatrixColumn(previous, 1), NormalizedMatrixColumn(previous, 2));
		const glm::mat3 currentRotation(NormalizedMatrixColumn(current, 0),
			NormalizedMatrixColumn(current, 1), NormalizedMatrixColumn(current, 2));
		const glm::quat rotation = glm::slerp(glm::quat_cast(previousRotation), glm::quat_cast(currentRotation), alpha);
		const glm::vec3 scale(glm::length(glm::vec3(current[0])), glm::length(glm::vec3(current[1])),
			glm::length(glm::vec3(current[2])));

		glm::mat4 result = glm::translate(glm::mat4(1.0f), glm::mix(previousPosition, currentPosition, alpha))
			* glm::mat4_cast(rotation);
		result[0] *= scale.x;
		result[1] *= scale.y;
		result[2] *= scale.z;
		return result;
	}
}
