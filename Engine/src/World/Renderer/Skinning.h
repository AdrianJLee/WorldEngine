#pragma once

#include "World/Asset/WModelIO.h"
#include "World/Core/Export.h"

#include <glm/glm.hpp>

#include <cstddef>
#include <cstdint>
#include <vector>

namespace World
{
	namespace WModelIO = Asset::WModelIO;

	// std430 GPU bone entry supporting 256-bone SSBO, Dual Quaternion Skinning (DQS),
	// and previous-frame bone matrices for skinned velocity / TAA reprojection.
	struct GpuSkinBone
	{
		glm::mat4 CurrentMatrix { 1.0f };
		glm::vec4 DqReal { 0.0f, 0.0f, 0.0f, 1.0f };       // xyzw unit quaternion
		glm::vec4 DqDual { 0.0f, 0.0f, 0.0f, 0.0f };       // xyzw dual part
		glm::vec4 ScaleAndValid { 1.0f, 1.0f, 1.0f, 1.0f };// xyz=scale, w=1 if valid
		glm::mat4 PrevMatrix { 1.0f };
	};
	static_assert(sizeof(GpuSkinBone) == 176, "GpuSkinBone must be 176 bytes (std430 SSBO parity)");
	static_assert(offsetof(GpuSkinBone, CurrentMatrix) == 0, "GpuSkinBone.CurrentMatrix at 0");
	static_assert(offsetof(GpuSkinBone, DqReal) == 64, "GpuSkinBone.DqReal at 64");
	static_assert(offsetof(GpuSkinBone, DqDual) == 80, "GpuSkinBone.DqDual at 80");
	static_assert(offsetof(GpuSkinBone, ScaleAndValid) == 96, "GpuSkinBone.ScaleAndValid at 96");
	static_assert(offsetof(GpuSkinBone, PrevMatrix) == 112, "GpuSkinBone.PrevMatrix at 112");

	struct AnimationSample { uint32_t Node = 0; WModelIO::WModelAnimationPath Path; glm::vec4 Value; };

	WLD_API std::vector<AnimationSample> SampleAnimation(
		const Asset::WModelAnimation& animation, float time);

	WLD_API std::vector<float> SampleMorphWeights(
		const Asset::WModelAnimation& animation, float time, uint32_t targetCount,
		const std::vector<float>* fallbackDefaults = nullptr);

	WLD_API std::vector<glm::mat4> BuildJointMatrices(const Asset::WModelSkin& skin,
		const std::vector<glm::mat4>& jointWorld, const glm::mat4& meshWorld);

	WLD_API void MatrixToDualQuaternion(const glm::mat4& matrix,
		glm::vec4& outRealXYZW, glm::vec4& outDualXYZW, glm::vec3& outScale);

	WLD_API GpuSkinBone BuildGpuSkinBone(const glm::mat4& currentMatrix, const glm::mat4& prevMatrix);

	WLD_API glm::vec3 SkinPointDualQuaternion(
		const glm::vec3& position,
		const GpuSkinBone* bones, uint32_t boneCount,
		const uint32_t* jointIndices, const float* weights, uint32_t influenceCount);
}
