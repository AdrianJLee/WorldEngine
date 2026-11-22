#pragma once

#include "World/Asset/WAnimationClipIO.h"
#include "World/Asset/WSkeletonIO.h"
#include "World/Core/Export.h"

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace World
{
	struct RetargetBoneMapping
	{
		int32_t SourceBoneIndex = -1;
		int32_t TargetBoneIndex = -1;
		std::string SourceBoneName;
		std::string TargetBoneName;
		bool IsRootTranslation = false;
	};

	struct SkeletonRetargetMap
	{
		std::vector<RetargetBoneMapping> Mappings;
		float RootHeightScale = 1.0f;

		size_t MappedBoneCount() const { return Mappings.size(); }
	};

	class WLD_API SkeletonRetargeter
	{
	public:
		// Canonicalizes common humanoid rig naming conventions (Mixamo, UE Mannequin, Blender, WorldEngine).
		static std::string CanonicalizeHumanoidBoneName(const std::string& rawName);

		static SkeletonRetargetMap BuildAutoHumanoidMap(
			const Asset::WSkeletonData& sourceSkeleton,
			const Asset::WSkeletonData& targetSkeleton);

		static bool RetargetPose(
			const Asset::WSkeletonData& sourceSkeleton,
			const Asset::WSkeletonData& targetSkeleton,
			const SkeletonRetargetMap& map,
			const std::vector<JointTransform>& sourceLocalPose,
			std::vector<JointTransform>& outTargetLocalPose);

		static bool RetargetClip(
			const Asset::WAnimationClipData& sourceClip,
			const Asset::WSkeletonData& sourceSkeleton,
			const Asset::WSkeletonData& targetSkeleton,
			const SkeletonRetargetMap& map,
			Asset::WAnimationClipData& outTargetClip);
	};
}