#pragma once

#include "World/Core/AssetId.h"
#include "World/Core/Export.h"

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cmath>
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

	struct SeqBonePoseKey
	{
		float Time = 0.0f;
		glm::vec3 LocalTranslation { 0.0f };
		glm::quat LocalRotation { 1.0f, 0.0f, 0.0f, 0.0f };
		glm::vec3 LocalScale { 1.0f };
	};

	struct SeqBonePoseTrack
	{
		std::string TargetEntityName;
		std::string BoneName;
		std::vector<SeqBonePoseKey> Keys;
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
		std::vector<SeqBonePoseTrack> BonePoseTracks;

		uint32_t TotalTrackCount() const
		{
			return static_cast<uint32_t>(
				TransformTracks.size() + MorphTracks.size() + AnimationSpans.size()
				+ CameraTracks.size() + LightTracks.size() + BonePoseTracks.size()
				+ (Events.empty() ? 0u : 1u));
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
		static void SetEditorControlScene(const Scene* scene, bool active);
		static bool IsEditorControlActive(const Scene* scene);
	};

	namespace SequencerTimeline
	{
		struct ToolbarLayoutPlan
		{
			bool ShowSequencePicker = false;
			bool CompactSequencePicker = false;
			bool ShowFullReadout = false;
			bool ShowShortReadout = false;
			bool ShowTrackActions = false;
			bool ShowScrubber = false;
			bool CompactTrackLabels = false;
			float SequencePickerX = 0.0f;
			float SequencePickerW = 0.0f;
			float TransportX = 0.0f;
			float ReadoutX = 0.0f;
			float ReadoutW = 0.0f;
			float TrackActionsX = 0.0f;
			float ScrubberX = 0.0f;
			float ScrubberW = 0.0f;
			float RightClusterX = 0.0f;
			float LeftMaxX = 0.0f;
		};

		inline void NormalizeViewRange(float duration, float& viewStart, float& viewEnd)
		{
			const float safeDuration = std::max(0.1f, duration);
			const float minSpan = std::min(safeDuration, 0.2f);
			float span = viewEnd - viewStart;
			if (!std::isfinite(span) || span <= 0.0f)
				span = safeDuration;
			span = std::clamp(span, minSpan, safeDuration);
			if (!std::isfinite(viewStart))
				viewStart = 0.0f;
			viewStart = std::clamp(viewStart, 0.0f, std::max(0.0f, safeDuration - span));
			viewEnd = viewStart + span;
		}

		inline float TimeToLaneX(float timeSec, float viewStart, float viewEnd, float laneX, float laneWidth)
		{
			const float span = std::max(1e-4f, viewEnd - viewStart);
			const float normalized = (timeSec - viewStart) / span;
			return laneX + normalized * laneWidth;
		}

		inline float LaneXToTime(float posX, float viewStart, float viewEnd, float laneX, float laneWidth, float duration)
		{
			const float safeDuration = std::max(0.1f, duration);
			const float safeWidth = std::max(1.0f, laneWidth);
			const float span = std::max(1e-4f, viewEnd - viewStart);
			const float normalized = (posX - laneX) / safeWidth;
			return std::clamp(viewStart + normalized * span, 0.0f, safeDuration);
		}

		inline void ZoomViewAtTime(float duration, float anchorTime, float zoomFactor, float& viewStart, float& viewEnd)
		{
			const float safeDuration = std::max(0.1f, duration);
			NormalizeViewRange(safeDuration, viewStart, viewEnd);
			const float oldSpan = std::max(1e-4f, viewEnd - viewStart);
			const float minSpan = std::min(safeDuration, 0.2f);
			const float newSpan = std::clamp(oldSpan * std::clamp(zoomFactor, 0.2f, 5.0f), minSpan, safeDuration);
			const float clampedAnchor = std::clamp(anchorTime, viewStart, viewEnd);
			const float anchorFraction = (clampedAnchor - viewStart) / oldSpan;
			viewStart = clampedAnchor - anchorFraction * newSpan;
			viewEnd = viewStart + newSpan;
			NormalizeViewRange(safeDuration, viewStart, viewEnd);
		}

		inline void PanViewByDelta(float duration, float deltaSeconds, float& viewStart, float& viewEnd)
		{
			const float safeDuration = std::max(0.1f, duration);
			NormalizeViewRange(safeDuration, viewStart, viewEnd);
			const float span = viewEnd - viewStart;
			viewStart = std::clamp(viewStart + deltaSeconds, 0.0f, std::max(0.0f, safeDuration - span));
			viewEnd = viewStart + span;
		}

		inline float SnapTimeToFrame(float timeSec, float frameRate, float duration)
		{
			const float safeDuration = std::max(0.1f, duration);
			const float safeFps = std::max(1.0f, frameRate);
			const float step = 1.0f / safeFps;
			const float snapped = std::round(timeSec / step) * step;
			return std::clamp(snapped, 0.0f, safeDuration);
		}

		inline void MoveClipSpan(SeqAnimClipSpan& span, float deltaSeconds, float duration)
		{
			const float safeDuration = std::max(0.1f, duration);
			const float minLength = std::min(safeDuration, 0.05f);
			const float spanLength = std::clamp(span.EndTime - span.StartTime, minLength, safeDuration);
			const float newStart = std::clamp(span.StartTime + deltaSeconds, 0.0f, std::max(0.0f, safeDuration - spanLength));
			span.StartTime = newStart;
			span.EndTime = std::min(safeDuration, newStart + spanLength);
		}

		inline void ResizeClipSpanStart(SeqAnimClipSpan& span, float newStart, float duration)
		{
			const float safeDuration = std::max(0.1f, duration);
			const float minLength = std::min(safeDuration, 0.05f);
			const float clampedEnd = std::clamp(span.EndTime, minLength, safeDuration);
			span.EndTime = clampedEnd;
			span.StartTime = std::clamp(newStart, 0.0f, std::max(0.0f, clampedEnd - minLength));
		}

		inline void ResizeClipSpanEnd(SeqAnimClipSpan& span, float newEnd, float duration)
		{
			const float safeDuration = std::max(0.1f, duration);
			const float minLength = std::min(safeDuration, 0.05f);
			const float clampedStart = std::clamp(span.StartTime, 0.0f, std::max(0.0f, safeDuration - minLength));
			span.StartTime = clampedStart;
			span.EndTime = std::clamp(newEnd, std::min(safeDuration, clampedStart + minLength), safeDuration);
		}

		inline ToolbarLayoutPlan ComputeToolbarLayout(
			float toolbarX,
			float toolbarWidth,
			float paddingX,
			float gap,
			float seqPickerFullWidth,
			float seqPickerCompactWidth,
			float transportWidth,
			float fullReadoutWidth,
			float shortReadoutWidth,
			float fullTrackActionsWidth,
			float compactTrackActionsWidth,
			float rightClusterWidth,
			float minScrubberWidth = 64.0f)
		{
			ToolbarLayoutPlan plan;
			const float innerLeft = toolbarX + paddingX;
			const float innerRight = toolbarX + std::max(paddingX * 2.0f, toolbarWidth) - paddingX;
			plan.RightClusterX = std::max(innerLeft, innerRight - rightClusterWidth);

			const float safeRightLimit = std::max(innerLeft, plan.RightClusterX - gap);
			const float availTotal = std::max(0.0f, safeRightLimit - innerLeft);
			const float coreIdealWidth = transportWidth + gap + fullReadoutWidth + gap + fullTrackActionsWidth + gap + minScrubberWidth;
			const float coreBalancedWidth = transportWidth + gap + shortReadoutWidth + gap + fullTrackActionsWidth + gap + minScrubberWidth;

			float cursorX = innerLeft;
			if (seqPickerCompactWidth > 0.0f && availTotal >= seqPickerCompactWidth + gap + transportWidth)
			{
				plan.ShowSequencePicker = true;
				plan.SequencePickerX = innerLeft;
				if (availTotal >= seqPickerFullWidth + gap + coreIdealWidth)
				{
					plan.SequencePickerW = seqPickerFullWidth;
					plan.CompactSequencePicker = false;
				}
				else if (availTotal >= seqPickerCompactWidth + gap + coreIdealWidth)
				{
					plan.SequencePickerW = std::clamp(availTotal - gap - coreIdealWidth, seqPickerCompactWidth, seqPickerFullWidth);
					plan.CompactSequencePicker = (plan.SequencePickerW + 8.0f < seqPickerFullWidth);
				}
				else if (availTotal >= seqPickerCompactWidth + gap + coreBalancedWidth)
				{
					plan.SequencePickerW = std::clamp(availTotal - gap - coreBalancedWidth, seqPickerCompactWidth, seqPickerFullWidth);
					plan.CompactSequencePicker = (plan.SequencePickerW + 8.0f < seqPickerFullWidth);
				}
				else if (availTotal >= seqPickerFullWidth + gap + transportWidth + gap + fullTrackActionsWidth)
				{
					plan.SequencePickerW = seqPickerFullWidth;
					plan.CompactSequencePicker = false;
				}
				else
				{
					plan.SequencePickerW = std::min(seqPickerCompactWidth, std::max(0.0f, availTotal - gap - transportWidth));
					plan.CompactSequencePicker = true;
				}
				plan.TransportX = plan.SequencePickerX + plan.SequencePickerW + gap;
			}
			else
			{
				plan.TransportX = innerLeft;
			}

			cursorX = plan.TransportX + transportWidth;
			plan.LeftMaxX = std::min(cursorX, safeRightLimit);

			const float availAfterTransport = safeRightLimit - cursorX;
			if (availAfterTransport >= fullTrackActionsWidth + gap)
			{
				plan.ShowTrackActions = true;
				plan.CompactTrackLabels = false;
			}
			else if (availAfterTransport >= compactTrackActionsWidth + gap)
			{
				plan.ShowTrackActions = true;
				plan.CompactTrackLabels = true;
			}

			const float activeTrackWidth = plan.ShowTrackActions
				? (plan.CompactTrackLabels ? compactTrackActionsWidth : fullTrackActionsWidth)
				: 0.0f;
			const float readoutReserve = plan.ShowTrackActions ? (activeTrackWidth + gap) : 0.0f;
			const float availForReadout = safeRightLimit - cursorX - readoutReserve;

			if (availForReadout >= fullReadoutWidth + gap)
			{
				plan.ShowFullReadout = true;
				plan.ReadoutX = cursorX + gap;
				plan.ReadoutW = fullReadoutWidth;
				cursorX = plan.ReadoutX + fullReadoutWidth;
			}
			else if (availForReadout >= shortReadoutWidth + gap)
			{
				plan.ShowShortReadout = true;
				plan.ReadoutX = cursorX + gap;
				plan.ReadoutW = shortReadoutWidth;
				cursorX = plan.ReadoutX + shortReadoutWidth;
			}

			if (plan.ShowTrackActions)
			{
				plan.TrackActionsX = cursorX + gap;
				cursorX = plan.TrackActionsX + activeTrackWidth;
			}

			const float availForScrubber = safeRightLimit - cursorX - gap;
			if (availForScrubber >= minScrubberWidth)
			{
				plan.ShowScrubber = true;
				plan.ScrubberX = cursorX + gap;
				plan.ScrubberW = std::min(220.0f, availForScrubber);
				cursorX = plan.ScrubberX + plan.ScrubberW;
			}

			plan.LeftMaxX = cursorX;
			return plan;
		}
	}
}
