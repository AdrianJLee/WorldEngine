#pragma once

#include <glm/glm.hpp>

#include <cfloat>

namespace World
{
	//
	//
	struct FrustumPlanes
	{
		glm::vec4 Planes[6];
	};

	inline FrustumPlanes ExtractFrustumPlanes(const glm::mat4& viewProjection)
	{
		const auto row = [&viewProjection](int index)
		{
			return glm::vec4(viewProjection[0][index], viewProjection[1][index],
				viewProjection[2][index], viewProjection[3][index]);
		};
		const glm::vec4 row0 = row(0);
		const glm::vec4 row1 = row(1);
		const glm::vec4 row2 = row(2);
		const glm::vec4 row3 = row(3);

		FrustumPlanes frustum;
		frustum.Planes[0] = row3 + row0;
		frustum.Planes[1] = row3 - row0;
		frustum.Planes[2] = row3 + row1;
		frustum.Planes[3] = row3 - row1;
		frustum.Planes[4] = row3 + row2;
		frustum.Planes[5] = row3 - row2;

		for (glm::vec4& plane : frustum.Planes)
		{
			const float length = glm::length(glm::vec3(plane));
			if (length > 1e-8f)
				plane /= length;
		}
		return frustum;
	}

	inline void TransformAabb(const glm::mat4& transform, const glm::vec3& localMin, const glm::vec3& localMax,
		glm::vec3& worldMin, glm::vec3& worldMax)
	{
		worldMin = glm::vec3(FLT_MAX);
		worldMax = glm::vec3(-FLT_MAX);
		for (uint32_t corner = 0; corner < 8; ++corner)
		{
			const glm::vec3 local {
				(corner & 1u) ? localMax.x : localMin.x,
				(corner & 2u) ? localMax.y : localMin.y,
				(corner & 4u) ? localMax.z : localMin.z };
			const glm::vec3 world = glm::vec3(transform * glm::vec4(local, 1.0f));
			worldMin = glm::min(worldMin, world);
			worldMax = glm::max(worldMax, world);
		}
	}

	inline bool AabbInFrustum(const FrustumPlanes& frustum, const glm::vec3& min, const glm::vec3& max)
	{
		for (const glm::vec4& plane : frustum.Planes)
		{
			const glm::vec3 positive {
				plane.x >= 0.0f ? max.x : min.x,
				plane.y >= 0.0f ? max.y : min.y,
				plane.z >= 0.0f ? max.z : min.z };
			if (glm::dot(glm::vec3(plane), positive) + plane.w < 0.0f)
				return false;
		}
		return true;
	}
}
