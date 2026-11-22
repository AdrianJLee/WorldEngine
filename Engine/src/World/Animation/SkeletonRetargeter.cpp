#include "wldpch.h"
#include "World/Animation/SkeletonRetargeter.h"

#include "World/Core/StringPool.h"

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <unordered_set>

namespace World
{
	namespace
	{
		glm::quat SafeNorm(const glm::quat& q)
		{
			const float len = glm::length(q);
			if (!std::isfinite(len) || len <= 1e-8f)
				return glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
			return q / len;
		}

		std::string StripAndLower(const std::string& raw)
		{
			std::string s = raw;
			const size_t colon = s.find_last_of(':');
			if (colon != std::string::npos)
				s = s.substr(colon + 1);
			std::string clean;
			clean.reserve(s.size());
			for (char ch : s)
			{
				const unsigned char uc = static_cast<unsigned char>(ch);
				if (std::isalnum(uc))
					clean.push_back(static_cast<char>(std::tolower(uc)));
			}
			return clean;
		}

		float EstimatePelvisHeight(const Asset::WSkeletonData& skel)
		{
			const size_t count = skel.Bones.size();
			if (count == 0u) return 1.0f;
			std::vector<glm::mat4> world(count, glm::mat4(1.0f));
			for (size_t i = 0; i < count; ++i)
			{
				const glm::mat4 local = skel.Bones[i].BindPoseLocal.ToMatrix();
				const int32_t p = skel.Bones[i].ParentIndex;
				world[i] = (p >= 0 && static_cast<size_t>(p) < i) ? (world[static_cast<size_t>(p)] * local) : local;
			}
			float minY = 1e9f;
			float pelvisY = -1e9f;
			for (size_t i = 0; i < count; ++i)
			{
				const float y = world[i][3].y;
				minY = std::min(minY, y);
				const std::string canon = SkeletonRetargeter::CanonicalizeHumanoidBoneName(skel.Bones[i].NameStr);
				if (canon == "hips")
					pelvisY = y;
			}
			if (pelvisY <= -1e8f)
				pelvisY = world[0][3].y;
			const float h = pelvisY - minY;
			return (std::isfinite(h) && h > 0.05f) ? h : 1.0f;
		}
	}

	std::string SkeletonRetargeter::CanonicalizeHumanoidBoneName(const std::string& rawName)
	{
		const std::string c = StripAndLower(rawName);
		if (c.empty()) return {};

		if (c == "hips" || c == "pelvis" || c == "rootpelvis" || c == "bip01pelvis") return "hips";
		if (c == "spine" || c == "spine01" || c == "spine1") return "spine";
		if (c == "spine2" || c == "spine02" || c == "chest") return "chest";
		if (c == "spine3" || c == "spine03" || c == "upperchest") return "upperchest";
		if (c == "neck" || c == "neck01") return "neck";
		if (c == "head" || c == "head01") return "head";

		const bool isLeft = (c.rfind("left", 0) == 0) || (c.size() > 1 && c.back() == 'l' && c.find("pelv") == std::string::npos && c.find("ball") == std::string::npos)
			|| (c.find("l_") == 0) || (c.find("lthigh") != std::string::npos);
		const bool isRight = !isLeft && ((c.rfind("right", 0) == 0) || (c.size() > 1 && c.back() == 'r' && c.find("shoulder") == std::string::npos && c.find("upper") == std::string::npos && c.find("lower") == std::string::npos)
			|| (c.find("r_") == 0) || (c.find("rthigh") != std::string::npos));
		const std::string side = isLeft ? "_l" : (isRight ? "_r" : "");

		if (c.find("clavicle") != std::string::npos || c.find("shoulder") != std::string::npos) return "shoulder" + side;
		if (c.find("upperarm") != std::string::npos || c.find("arm") == 0 || c == "leftarm" || c == "rightarm") return "upperarm" + side;
		if (c.find("forearm") != std::string::npos || c.find("lowerarm") != std::string::npos) return "lowerarm" + side;
		if (c.find("hand") != std::string::npos && c.find("thumb") == std::string::npos && c.find("index") == std::string::npos) return "hand" + side;
		if (c.find("upleg") != std::string::npos || c.find("thigh") != std::string::npos) return "thigh" + side;
		if (c.find("shin") != std::string::npos || c.find("calf") != std::string::npos || c == "leftleg" || c == "rightleg" || c.find("lowerleg") != std::string::npos) return "shin" + side;
		if (c.find("foot") != std::string::npos) return "foot" + side;
		if (c.find("toe") != std::string::npos || c.find("ball") != std::string::npos) return "toe" + side;

		return c;
	}

	SkeletonRetargetMap SkeletonRetargeter::BuildAutoHumanoidMap(
		const Asset::WSkeletonData& sourceSkeleton,
		const Asset::WSkeletonData& targetSkeleton)
	{
		SkeletonRetargetMap map;
		std::unordered_map<std::string, int32_t> targetByExact;
		std::unordered_map<std::string, int32_t> targetByCanon;

		for (size_t i = 0; i < targetSkeleton.Bones.size(); ++i)
		{
			const std::string& name = targetSkeleton.Bones[i].NameStr;
			targetByExact[name] = static_cast<int32_t>(i);
			const std::string canon = CanonicalizeHumanoidBoneName(name);
			if (!canon.empty() && targetByCanon.find(canon) == targetByCanon.end())
				targetByCanon[canon] = static_cast<int32_t>(i);
		}

		std::unordered_set<int32_t> usedTargets;
		for (size_t s = 0; s < sourceSkeleton.Bones.size(); ++s)
		{
			const std::string& srcName = sourceSkeleton.Bones[s].NameStr;
			int32_t tgtIdx = -1;
			if (const auto it = targetByExact.find(srcName); it != targetByExact.end())
				tgtIdx = it->second;
			else
			{
				const std::string canon = CanonicalizeHumanoidBoneName(srcName);
				if (const auto itC = targetByCanon.find(canon); itC != targetByCanon.end())
					tgtIdx = itC->second;
			}
			if (tgtIdx < 0 || !usedTargets.insert(tgtIdx).second)
				continue;

			RetargetBoneMapping entry;
			entry.SourceBoneIndex = static_cast<int32_t>(s);
			entry.TargetBoneIndex = tgtIdx;
			entry.SourceBoneName = srcName;
			entry.TargetBoneName = targetSkeleton.Bones[static_cast<size_t>(tgtIdx)].NameStr;
			entry.IsRootTranslation = (CanonicalizeHumanoidBoneName(srcName) == "hips")
				|| (sourceSkeleton.Bones[s].ParentIndex < 0);
			map.Mappings.push_back(std::move(entry));
		}

		const float srcH = EstimatePelvisHeight(sourceSkeleton);
		const float dstH = EstimatePelvisHeight(targetSkeleton);
		map.RootHeightScale = (srcH > 1e-4f) ? std::clamp(dstH / srcH, 0.1f, 10.0f) : 1.0f;
		return map;
	}

	bool SkeletonRetargeter::RetargetPose(
		const Asset::WSkeletonData& sourceSkeleton,
		const Asset::WSkeletonData& targetSkeleton,
		const SkeletonRetargetMap& map,
		const std::vector<JointTransform>& sourceLocalPose,
		std::vector<JointTransform>& outTargetLocalPose)
	{
		if (targetSkeleton.Bones.empty() || sourceSkeleton.Bones.empty())
			return false;

		outTargetLocalPose.resize(targetSkeleton.Bones.size());
		for (size_t i = 0; i < targetSkeleton.Bones.size(); ++i)
			outTargetLocalPose[i] = targetSkeleton.Bones[i].BindPoseLocal;

		for (const RetargetBoneMapping& m : map.Mappings)
		{
			if (m.SourceBoneIndex < 0 || m.TargetBoneIndex < 0)
				continue;
			const size_t si = static_cast<size_t>(m.SourceBoneIndex);
			const size_t ti = static_cast<size_t>(m.TargetBoneIndex);
			if (si >= sourceLocalPose.size() || si >= sourceSkeleton.Bones.size() || ti >= outTargetLocalPose.size())
				continue;

			const JointTransform& srcBind = sourceSkeleton.Bones[si].BindPoseLocal;
			const JointTransform& dstBind = targetSkeleton.Bones[ti].BindPoseLocal;
			const JointTransform& srcPose = sourceLocalPose[si];

			// Local-space delta rotation retargeting: q_dst = q_dst_bind * (q_src_bind^-1 * q_src_pose)
			const glm::quat deltaRot = SafeNorm(glm::conjugate(SafeNorm(srcBind.Rotation)) * SafeNorm(srcPose.Rotation));
			outTargetLocalPose[ti].Rotation = SafeNorm(SafeNorm(dstBind.Rotation) * deltaRot);
			outTargetLocalPose[ti].Scale = dstBind.Scale;

			if (m.IsRootTranslation)
			{
				const glm::vec3 deltaTrans = srcPose.Translation - srcBind.Translation;
				outTargetLocalPose[ti].Translation = dstBind.Translation + deltaTrans * map.RootHeightScale;
			}
			else
			{
				outTargetLocalPose[ti].Translation = dstBind.Translation;
			}
		}
		return true;
	}

	bool SkeletonRetargeter::RetargetClip(
		const Asset::WAnimationClipData& sourceClip,
		const Asset::WSkeletonData& sourceSkeleton,
		const Asset::WSkeletonData& targetSkeleton,
		const SkeletonRetargetMap& map,
		Asset::WAnimationClipData& outTargetClip)
	{
		if (sourceClip.Duration < 0.0f || targetSkeleton.Bones.empty() || map.Mappings.empty())
			return false;

		outTargetClip = Asset::WAnimationClipData{};
		outTargetClip.Identity = sourceClip.Identity;
		outTargetClip.Name = sourceClip.Name + "_Retargeted";
		outTargetClip.Duration = sourceClip.Duration;
		outTargetClip.SampleRate = sourceClip.SampleRate > 1.0f ? sourceClip.SampleRate : 30.0f;
		outTargetClip.Loop = sourceClip.Loop;
		outTargetClip.HasRootMotion = sourceClip.HasRootMotion;
		outTargetClip.Events = sourceClip.Events;
		outTargetClip.NotifyStates = sourceClip.NotifyStates;
		outTargetClip.SyncMarkers = sourceClip.SyncMarkers;

		for (const auto& rk : sourceClip.RootTranslation)
			outTargetClip.RootTranslation.push_back({ rk.Time, rk.Value * map.RootHeightScale });
		outTargetClip.RootRotation = sourceClip.RootRotation;

		const uint32_t sampleCount = std::max<uint32_t>(2u,
			static_cast<uint32_t>(std::ceil(sourceClip.Duration * outTargetClip.SampleRate)) + 1u);

		outTargetClip.Channels.resize(map.Mappings.size());
		for (size_t mi = 0; mi < map.Mappings.size(); ++mi)
		{
			outTargetClip.Channels[mi].BoneNameStr = map.Mappings[mi].TargetBoneName;
			outTargetClip.Channels[mi].BoneName = StringPool::Get().InternName(map.Mappings[mi].TargetBoneName);
			outTargetClip.Channels[mi].PositionKeys.reserve(sampleCount);
			outTargetClip.Channels[mi].RotationKeys.reserve(sampleCount);
			outTargetClip.Channels[mi].ScaleKeys.reserve(sampleCount);
		}

		std::vector<JointTransform> srcPose;
		std::vector<JointTransform> dstPose;
		for (uint32_t s = 0; s < sampleCount; ++s)
		{
			const float t = (sampleCount > 1u)
				? (sourceClip.Duration * static_cast<float>(s) / static_cast<float>(sampleCount - 1u))
				: 0.0f;
			Asset::WAnimationClipIO::SampleAnimationClip(sourceClip, t, sourceClip.Loop, sourceSkeleton, srcPose);
			RetargetPose(sourceSkeleton, targetSkeleton, map, srcPose, dstPose);
			for (size_t mi = 0; mi < map.Mappings.size(); ++mi)
			{
				const size_t ti = static_cast<size_t>(map.Mappings[mi].TargetBoneIndex);
				const JointTransform& jt = dstPose[ti];
				outTargetClip.Channels[mi].PositionKeys.push_back({ t, jt.Translation });
				outTargetClip.Channels[mi].RotationKeys.push_back({ t, jt.Rotation });
				outTargetClip.Channels[mi].ScaleKeys.push_back({ t, jt.Scale });
			}
		}
		return true;
	}
}