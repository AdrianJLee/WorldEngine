#pragma once

#include "World/Core/Export.h"

#include <glm/glm.hpp>

namespace World
{
	struct Ray
	{
		glm::vec3 Origin { 0.0f };
		glm::vec3 Direction { 0.0f, 0.0f, -1.0f };

		glm::vec3 At(float t) const { return Origin + Direction * t; }
	};

	WLD_API Ray ScreenPointToRay(const glm::vec2& ndc, const glm::mat4& invViewProjection);

	WLD_API glm::vec2 WorldToNdc(const glm::vec3& world, const glm::mat4& viewProjection,
		bool* outVisible = nullptr);

	WLD_API bool IntersectPlane(const Ray& ray, const glm::vec3& planePoint,
		const glm::vec3& planeNormal, float* outT);
}
