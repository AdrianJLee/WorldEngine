#pragma once

//

#include "World/Asset/WModelIO.h"
#include "World/Asset/WSkeletonIO.h"
#include "World/Core/Export.h"

#include <entt.hpp>

#include <glm/glm.hpp>

#include <cstdint>
#include <vector>

namespace World
{
	class Scene;

	class WLD_API AnimationSystem
	{
	public:
		static void Update(Scene& scene, float deltaSeconds);
		static void UpdateMorphTargets(Scene& scene, float deltaSeconds);

		static const std::vector<glm::mat4>* GetPalette(entt::entity entity);

		static std::vector<glm::mat4> ComputePalette(const Asset::WModelData& model,
			uint32_t skinIndex, const Asset::WModelAnimation& animation, float time);

		static std::vector<glm::mat4> ComputePaletteAndNodeWorld(const Asset::WModelData& model,
			uint32_t skinIndex, const Asset::WModelAnimation& animation, float time,
			std::vector<glm::mat4>& outNodeWorld);

		//   - next = time + deltaSeconds * Speed;
		static float AdvanceTime(float time, float deltaSeconds, float speed, bool playing,
			bool loop, float duration);


		static void SetPalette(entt::entity entity, std::vector<glm::mat4> palette);

		static const std::vector<float>* GetMorphWeights(entt::entity entity);
		static float GetBaseMorphWeight(entt::entity entity, uint32_t targetIndex);
		static void SetMorphWeights(entt::entity entity, std::vector<float> weights);
		static void SetMorphWeight(entt::entity entity, uint32_t targetIndex, float weight);

		static void SetEditorPoseOverride(entt::entity entity, bool active);
		static bool HasEditorPoseOverride(entt::entity entity);
		static void ClearEditorPoseOverrides();

		static void SetBoneModelMatrices(entt::entity entity, std::vector<glm::mat4> nodeModelMatrices);
		static const std::vector<glm::mat4>* GetBoneModelMatrices(entt::entity entity);
		static bool TryGetBoneOrSocketWorldMatrix(const Scene& scene, entt::entity targetEntity,
			const std::string& boneOrSocketName, glm::mat4& outWorldMatrix,
			const Asset::WSkeletonData* optionalSkeleton = nullptr);
		static void UpdateSocketAttachments(Scene& scene);

		static void ClearCache();
	};
}
