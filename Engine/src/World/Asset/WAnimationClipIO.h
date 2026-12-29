#pragma once

#include "World/Core/AssetId.h"
#include "World/Core/AssetRef.h"
#include "World/Core/Export.h"
#include "World/Core/StringPool.h"
#include "World/Animation/AnimGraph.h"
#include "World/Asset/WSkeletonIO.h"

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace World::Asset
{
	namespace WAnimationClipIO
	{
		constexpr uint32_t kMagic = 0x504C4357; // 'WCLP' (little-endian: 'W' | ('C' << 8) | ('L' << 16) | ('P' << 24))
		constexpr uint32_t kFormatVersion = 2;
		constexpr uint32_t kMinSupportedVersion = 1;
	}

	struct WLD_API AnimationKeyVec3
	{
		float Time = 0.0f;
		glm::vec3 Value { 0.0f };
	};

	struct WLD_API AnimationKeyQuat
	{
		float Time = 0.0f;
		glm::quat Value { 1.0f, 0.0f, 0.0f, 0.0f };
	};

	struct WLD_API AnimationChannel
	{
		NameId BoneName;
		std::string BoneNameStr;
		std::vector<AnimationKeyVec3> PositionKeys;
		std::vector<AnimationKeyQuat> RotationKeys;
		std::vector<AnimationKeyVec3> ScaleKeys;

		glm::vec3 SamplePosition(float time, const glm::vec3& fallback = glm::vec3(0.0f)) const;
		glm::quat SampleRotation(float time, const glm::quat& fallback = glm::quat(1.0f, 0.0f, 0.0f, 0.0f)) const;
		glm::vec3 SampleScale(float time, const glm::vec3& fallback = glm::vec3(1.0f)) const;
	};

	struct WLD_API AnimationEvent
	{
		float Time = 0.0f;
		NameId Name;
		std::string NameStr;
		std::string Payload;
	};

	struct WLD_API AnimationNotifyState
	{
		float StartTime = 0.0f;
		float EndTime = 0.0f;
		NameId Name;
		std::string NameStr;
		std::string Payload;
	};

	struct WLD_API AnimationSyncMarker
	{
		float Time = 0.0f;
		NameId Name;
		std::string NameStr;
	};

	enum class NotifyStatePhase : uint8_t
	{
		Begin = 0,
		Tick = 1,
		End = 2,
	};

	struct WLD_API TriggeredNotifyState
	{
		const AnimationNotifyState* State = nullptr;
		NotifyStatePhase Phase = NotifyStatePhase::Tick;
		float NormalizedProgress = 0.0f;
	};

	struct WLD_API WAnimationClipData
	{
		AssetId Identity;
		std::string Name;
		AssetRef Skeleton;
		std::string SkeletonPath;
		float Duration = 0.0f;
		float SampleRate = 30.0f;
		bool Loop = true;
		bool HasRootMotion = false;
		std::vector<AnimationKeyVec3> RootTranslation;
		std::vector<AnimationKeyQuat> RootRotation;
		std::vector<AnimationChannel> Channels;
		std::vector<AnimationEvent> Events;
		std::vector<AnimationNotifyState> NotifyStates;
		std::vector<AnimationSyncMarker> SyncMarkers;

		const AnimationChannel* FindChannel(NameId boneName) const;
		const AnimationChannel* FindChannel(const std::string& boneName) const;
	};

	namespace WAnimationClipIO
	{
		WLD_API std::vector<uint8_t> Serialize(const WAnimationClipData& data, bool compress = true);
		// Preserve the source encoding of unmodified channels. Recompression can
		// otherwise decimate already quantized keys on each metadata-only save.
		WLD_API std::vector<uint8_t> SerializeEdits(const WAnimationClipData& data,
			const uint8_t* source, size_t sourceSize, std::string* error = nullptr);
		WLD_API bool Parse(const uint8_t* bytes, size_t size, WAnimationClipData& out, std::string* error = nullptr);
		WLD_API bool WriteFile(const std::string& path, const WAnimationClipData& data, std::string* error = nullptr);
		WLD_API bool ReadFile(const std::string& path, WAnimationClipData& out, std::string* error = nullptr);

		WLD_API bool SampleAnimationClip(const WAnimationClipData& clip,
			float time,
			bool loop,
			const WSkeletonData& skeleton,
			std::vector<JointTransform>& outPose,
			glm::vec3* outRootPos = nullptr,
			glm::quat* outRootRot = nullptr);

		WLD_API void CollectTriggeredEvents(const WAnimationClipData& clip,
			float prevTime, float currTime, bool loop,
			std::vector<const AnimationEvent*>& outEvents);

		WLD_API void CollectActiveNotifyStates(const WAnimationClipData& clip,
			float prevTime, float currTime, bool loop,
			std::vector<TriggeredNotifyState>& outStates);
	}
}
