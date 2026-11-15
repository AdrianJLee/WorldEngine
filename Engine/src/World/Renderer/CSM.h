#pragma once

#include "World/Core/Export.h"
#include <glm/glm.hpp>
#include <array>
#include <cstdint>

namespace World
{
	constexpr uint32_t kMaxShadowCascades = 4;

	struct CSMConfig
	{
		uint32_t CascadeCount { 4 };
		float SplitLambda { 0.85f };
		float MaxShadowDistance { 200.0f };
		uint32_t ShadowResolution { 2048 };
		float CascadeBlendRange { 3.0f };
	};

	struct CSMCascade
	{
		float SplitDistance { 0.0f };
		glm::mat4 ViewProjection { 1.0f };
		glm::vec4 FrustumSphere { 0.0f };
	};

	class WLD_API CSM
	{
	public:
		static void CalculateSplits(float nearClip, float shadowDistance, float lambda,
			uint32_t count, float* outSplits);

		static void BuildCascades(
			float fovYRad, float aspectRatio, float nearClip,
			const glm::mat4& cameraTransform,
			const glm::vec3& lightDirection,
			const CSMConfig& config,
			std::array<CSMCascade, kMaxShadowCascades>& outCascades);

		static void GetFrustumCornersWorldSpace(
			const glm::mat4& proj, const glm::mat4& view,
			float splitNear, float splitFar,
			glm::vec3 outCorners[8]);
	};
}
