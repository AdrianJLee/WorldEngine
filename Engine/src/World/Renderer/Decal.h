#pragma once

#include "World/Core/Export.h"
#include "World/RHI/Rhi.h"
#include <glm/glm.hpp>

namespace World
{
	class WLD_API DecalProjector
	{
	public:
		static bool ProjectWorldPoint(
			const glm::mat4& invDecalTransform,
			const glm::vec3& worldPos,
			const glm::vec3& surfaceNormal,
			const glm::vec3& decalDirection,
			float normalCutoffDegrees,
			glm::vec2& outUV,
			float& outFade);

		static bool ProjectToPlane(
			const glm::mat4& decalTransform,
			const glm::mat4& invDecalTransform,
			const glm::vec3& planePoint,
			const glm::vec3& planeNormal,
			const glm::vec3& decalDirection,
			float normalCutoffDegrees,
			glm::vec3 outPositions[4],
			glm::vec2 outUVs[4],
			float& outFade);
	};

	class WLD_API DecalRenderer
	{
	public:
		static Rhi::Handle<Rhi::Texture> GetDefaultDecalTexture();

		static void Shutdown();
	};
}