#pragma once

#include "World/Core/Export.h"
#include "World/Scene/Components.h"
#include "World/Scene/Scene.h"

#include <glm/glm.hpp>
#include <vector>

namespace World
{
	struct WLD_API PostProcessUniforms
	{
		float FlashWhiteIntensity = 0.0f;
		float OutlineWidth = 0.0f;
		glm::vec4 OutlineColor { 1.0f, 1.0f, 0.0f, 1.0f };
		float DissolveProgress = 0.0f;
		float BloomIntensity = 0.0f;
		float BloomThreshold = 1.0f;
		float VignetteIntensity = 0.0f;
		float ChromaticAberration = 0.0f;
		uint32_t Enabled = 1;
	};

	class WLD_API PostProcessPipeline
	{
	public:
		static void Update(Scene& scene, float dt);

		static void FlashWhite(Scene& scene, float intensity = 1.0f, float decay = 5.0f);

		static PostProcessUniforms GetActiveUniforms(const Scene& scene);

		static glm::vec3 ApplyFlashWhite(const glm::vec3& baseColor, float intensity);

		static float CalculateVignette(const glm::vec2& uv, float intensity);

		static void CalculateChromaticUVs(const glm::vec2& uv, float amount,
		                                  glm::vec2& outUvR, glm::vec2& outUvG, glm::vec2& outUvB);
	};
}
