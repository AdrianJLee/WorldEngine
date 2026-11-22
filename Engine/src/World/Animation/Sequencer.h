#pragma once

#include "World/Core/AssetId.h"
#include "World/Core/Export.h"

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <cstdint>
#include <string>
#include <vector>

namespace World
{
	class Scene;

	struct SeqTransformKey
	{
		float Time = 0.0f;
		glm::vec3 Location { 0.0f };
		glm::vec3 RotationEulerDeg { 0.0f };
		glm::vec3 Scale { 1.0f };
	};

	struct SeqTransformTrack
	{
		std::string TargetEntityName;
		std::vector<SeqTransformKey> Keys;
	};

	struct SeqMorphKey
	{
		float Time = 0.0f;
		float Weight = 0.0f;
	};

	struct SeqMorphTrack
	{
		std::string TargetEntityName;
		uint32_t ChannelSlot = 0;
		std::vector<SeqMorphKey> Keys;
	};

	struct SeqAnimClipSpan
	{
		std::string TargetEntityName;
		std::string ClipPath;
		float StartTime = 0.0f;
		float EndTime = 1.0f;
		float PlaybackSpeed = 1.0f;
	};

	struct SeqCameraKey
	{
		float Time = 0.0f;
		float FovDeg = 60.0f;
	};

	struct SeqCameraTrack
	{
		std::string TargetEntityName;
		std::vector<SeqCameraKey> Keys;
	};

	struct SeqLightKey
	{
		float Time = 0.0f;
		float Intensity = 1.0f;
		glm::vec3 Color { 1.0f };
	};

	struct SeqLightTrack
	{
		std::string TargetEntityName;
		std::vector<SeqLightKey> Keys;
	};

	struct SeqEventKey
	{
		float Time = 0.0f;
		std::string EventName;
		std::string Payload;
	};

	struct SequenceAssetData
	{
		AssetId Identity;
		std::string Name = "Sequence";
		float Duration = 5.0f;
		float FrameRate = 30.0f;
		bool Loop = false;

		std::vector<SeqTransformTrack> TransformTracks;
		std::vector<SeqMorphTrack> MorphTracks;
		std::vector<SeqAnimClipSpan> AnimationSpans;
		std::vector<SeqCameraTrack> CameraTracks;
		std::vector<SeqLightTrack> LightTracks;
		std::vector<SeqEventKey> Events;

		uint32_t TotalTrackCount() const
		{
			return static_cast<uint32_t>(
				TransformTracks.size() + MorphTracks.size() + AnimationSpans.size()
				+ CameraTracks.size() + LightTracks.size() + (Events.empty() ? 0u : 1u));
		}
	};

	namespace SequenceIO
	{
		WLD_API std::string Serialize(const SequenceAssetData& data);
		WLD_API bool Parse(const std::string& yamlText, SequenceAssetData& out, std::string* error = nullptr);
		WLD_API bool WriteFile(const std::string& path, const SequenceAssetData& data, std::string* error = nullptr);
		WLD_API bool ReadFile(const std::string& path, SequenceAssetData& out, std::string* error = nullptr);
	}

	class WLD_API SequencerSystem
	{
	public:
		static void Update(Scene& scene, float deltaSeconds);
		static void EvaluateAtTime(Scene& scene, const SequenceAssetData& seq, float prevTime, float currTime, bool fireEvents);
		static void ClearCache();
	};
}