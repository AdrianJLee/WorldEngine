#include "wldpch.h"
#include "World/Renderer/CSM.h"

#include <glm/gtc/matrix_transform.hpp>
#include <algorithm>
#include <cmath>

namespace World
{
	void CSM::CalculateSplits(float nearClip, float shadowDistance, float lambda,
		uint32_t count, float* outSplits)
	{
		if (!outSplits || count == 0)
			return;

		const float clipRange = shadowDistance - nearClip;
		const float ratio = shadowDistance / std::max(nearClip, 0.001f);

		for (uint32_t i = 1; i <= count; ++i)
		{
			const float p = static_cast<float>(i) / static_cast<float>(count);
			const float logSplit = nearClip * std::pow(ratio, p);
			const float uniformSplit = nearClip + clipRange * p;
			outSplits[i - 1] = lambda * logSplit + (1.0f - lambda) * uniformSplit;
		}
	}

	void CSM::GetFrustumCornersWorldSpace(
		const glm::mat4&, const glm::mat4& view,
		float splitNear, float splitFar,
		glm::vec3 outCorners[8])
	{
		const glm::mat4 sliceProj = glm::perspective(glm::radians(60.0f), 16.0f / 9.0f, splitNear, splitFar);
		const glm::mat4 invSlice = glm::inverse(sliceProj * view);

		int idx = 0;
		for (int x = 0; x < 2; ++x)
		{
			for (int y = 0; y < 2; ++y)
			{
				for (int z = 0; z < 2; ++z)
				{
					const glm::vec4 pt = invSlice * glm::vec4(
						2.0f * x - 1.0f,
						2.0f * y - 1.0f,
						2.0f * z - 1.0f,
						1.0f
					);
					outCorners[idx++] = glm::vec3(pt) / pt.w;
				}
			}
		}
	}

	void CSM::BuildCascades(
		float fovYRad, float aspectRatio, float nearClip,
		const glm::mat4& cameraTransform,
		const glm::vec3& lightDirection,
		const CSMConfig& config,
		std::array<CSMCascade, kMaxShadowCascades>& outCascades)
	{
		const uint32_t count = std::min(config.CascadeCount, kMaxShadowCascades);
		const float safeNear = std::max(nearClip, 0.01f);
		const float safeMaxDist = std::max(config.MaxShadowDistance, safeNear + 1.0f);
		const float safeFov = std::clamp(fovYRad, 0.05f, 2.80f);
		const float safeAspect = std::clamp(aspectRatio, 0.05f, 20.0f);
		float splits[kMaxShadowCascades] = { 0.0f };
		CalculateSplits(safeNear, safeMaxDist, config.SplitLambda, count, splits);

		const float lightLen = glm::length(lightDirection);
		const glm::vec3 lightDir = (lightLen > 1e-6f) ? (lightDirection / lightLen) : glm::vec3(0.0f, -1.0f, 0.0f);
		const glm::vec3 safeUp = (std::abs(lightDir.y) > 0.99f) ? glm::vec3(0.0f, 0.0f, 1.0f) : glm::vec3(0.0f, 1.0f, 0.0f);

		// World-origin-anchored light rotation basis (zero floating-point cancellation under camera motion)
		const glm::mat4 lightRot = glm::lookAt(glm::vec3(0.0f), lightDir, safeUp);
		const uint32_t safeRes = std::max(config.ShadowResolution, 64u);
		const float tanHalfFov = std::tan(safeFov * 0.5f);

		for (uint32_t i = 0; i < count; ++i)
		{
			const float prevSplit = (i == 0) ? safeNear : splits[i - 1];
			const float curSplit = splits[i];

			outCascades[i].SplitDistance = curSplit;

			// Compute bounding sphere radius analytically in camera-local space so radius is 100% invariant
			// to camera world translation and 3D rotation (eliminating cascade scale shimmering).
			const float farH = tanHalfFov * curSplit;
			const float farW = farH * aspectRatio;
			const float halfSliceDepth = 0.5f * (curSplit - prevSplit);
			const float midZ = -0.5f * (prevSplit + curSplit);

			float sphereRadius = std::sqrt(halfSliceDepth * halfSliceDepth + farW * farW + farH * farH);
			sphereRadius = std::max(std::ceil(sphereRadius * 16.0f) / 16.0f, 0.0625f);

			const glm::vec3 frustumCenter = glm::vec3(cameraTransform * glm::vec4(0.0f, 0.0f, midZ, 1.0f));
			outCascades[i].FrustumSphere = glm::vec4(frustumCenter, sphereRadius);

			// Transform frustum sphere center into fixed light-rotation space and quantize to exact shadow texel grid
			const float worldUnitsPerTexel = std::max((sphereRadius * 2.0f) / static_cast<float>(safeRes), 1e-5f);
			const glm::vec3 centerLightSpace = glm::vec3(lightRot * glm::vec4(frustumCenter, 1.0f));
			const float snappedX = std::round(centerLightSpace.x / worldUnitsPerTexel) * worldUnitsPerTexel;
			const float snappedY = std::round(centerLightSpace.y / worldUnitsPerTexel) * worldUnitsPerTexel;
			const float snappedZ = std::round(centerLightSpace.z / worldUnitsPerTexel) * worldUnitsPerTexel;

			glm::mat4 lightView = lightRot;
			lightView[3][0] = -snappedX;
			lightView[3][1] = -snappedY;
			lightView[3][2] = -snappedZ - (sphereRadius + 100.0f);

			const glm::mat4 lightOrtho = glm::ortho(
				-sphereRadius, sphereRadius,
				-sphereRadius, sphereRadius,
				0.0f, sphereRadius * 2.0f + 200.0f
			);

			outCascades[i].ViewProjection = lightOrtho * lightView;
		}
	}
}

