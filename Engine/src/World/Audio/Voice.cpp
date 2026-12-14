#include "Voice.h"
#include <cmath>

namespace World::Audio
{
	void Voice::Reset() noexcept
	{
		m_Handle = kInvalidVoiceHandle;
		m_BusId = 0;
		m_State = VoiceState::Free;
		m_Buffer.reset();
		m_CursorFrame = 0.0;
		m_BaseVolume = 1.0f;
		m_Pitch = 1.0f;
		m_Looping = false;
		m_Priority = 128;
		m_SpatialMode = SpatialMode::None;
		m_IsSpatial = false;
		m_Spatial2DWorldPos = glm::vec2(0.0f);
		m_Spatial2DListenerPos = glm::vec2(0.0f);
		m_Spatial2DHalfViewWidth = 10.0f;
		m_Spatial2DMaxPan = 0.75f;
		m_LeftPanGain = 0.7071f;
		m_RightPanGain = 0.7071f;
		m_LeftGain = 0.7071f;
		m_RightGain = 0.7071f;
		m_CurrentAudibility = 1.0f;
		m_Occlusion = 0.0f;
		m_FilterLeft.Reset();
		m_FilterRight.Reset();
		m_EnableBitcrusher = false;
		m_Bitcrusher.Reset();
		m_FadeRemainingFrames = 0;
		m_FadeTotalFrames = 0;
		m_VolumetricRadius = 0.0f;
		m_Velocity = glm::vec3(0.0f);
		m_DopplerPitch = 1.0f;
		m_AirAbsorptionCutoff = 20000.0f;
		m_HrtfCutoff = 20000.0f;
		m_ElevationFactor = 0.0f;
		m_RearGain = 1.0f;
		m_OcclusionCutoff = 0.0f;
		m_ResampleCutoff = 0.0f;
		m_AntiAliasActive = false;
		m_ResampleFilterLeft.Reset();
		m_ResampleFilterRight.Reset();
		m_SmoothedLeftGain = 0.7071f;
		m_SmoothedRightGain = 0.7071f;
		m_StopFadeSeconds = 0.05f;
		m_DeclickTotalFrames = 0;
		m_DeclickRemainingFrames = 0;
		m_DeclickInitialized = false;
	}

	void Voice::Setup(
		VoiceHandle handle,
		const std::shared_ptr<AudioBuffer>& buffer,
		BusId busId,
		float volume,
		float pitch,
		bool loop,
		uint8_t priority) noexcept
	{
		Reset();
		m_Handle = handle;
		m_Buffer = buffer;
		m_BusId = busId;
		m_BaseVolume = std::clamp(volume, 0.0f, 4.0f);
		m_Pitch = std::clamp(pitch, 0.1f, 4.0f);
		m_Looping = loop;
		m_Priority = priority;
		m_State = (buffer && buffer->GetFrameCount() > 0) ? VoiceState::Playing : VoiceState::Free;
		m_CurrentAudibility = m_BaseVolume;
	}

	void Voice::Stop(float fadeOutSeconds) noexcept
	{
		if (m_State == VoiceState::Free) return;
		if (fadeOutSeconds <= 0.001f)
		{
			Reset();
			return;
		}

		m_State = VoiceState::Stopping;
		m_StopFadeSeconds = fadeOutSeconds;
		m_FadeTotalFrames = 0;
		m_FadeRemainingFrames = 0;
	}

	void Voice::Pause() noexcept
	{
		if (m_State == VoiceState::Playing) m_State = VoiceState::Paused;
	}

	void Voice::Resume() noexcept
	{
		if (m_State == VoiceState::Paused) m_State = VoiceState::Playing;
	}

	void Voice::SetSpatialParameters(
		const glm::vec3& position,
		const glm::vec3& forward,
		float minDistance,
		float maxDistance,
		AttenuationModel model,
		float innerAngle,
		float outerAngle,
		float outerGain) noexcept
	{
		m_SpatialMode = SpatialMode::Spatial3D;
		m_IsSpatial = true;
		m_Position = position;
		m_Forward = forward;
		m_MinDistance = std::max(0.1f, minDistance);
		m_MaxDistance = std::max(m_MinDistance + 0.1f, maxDistance);
		m_AttenuationModel = model;
		m_InnerAngle = innerAngle;
		m_OuterAngle = outerAngle;
		m_OuterGain = outerGain;
	}

	void Voice::SetSpatial2DParameters(
		const glm::vec2& worldPos,
		const glm::vec2& listenerPos,
		float halfViewWidth,
		float minDistance,
		float maxDistance,
		float maxPan) noexcept
	{
		m_SpatialMode = SpatialMode::Spatial2D;
		m_IsSpatial = true;
		m_Spatial2DWorldPos = worldPos;
		m_Spatial2DListenerPos = listenerPos;
		m_Spatial2DHalfViewWidth = std::max(0.001f, halfViewWidth);
		m_MinDistance = std::max(0.01f, minDistance);
		m_MaxDistance = std::max(m_MinDistance + 0.1f, maxDistance);
		m_Spatial2DMaxPan = std::clamp(maxPan, 0.0f, 1.0f);

		UpdateSpatial(glm::vec3(listenerPos.x, listenerPos.y, 0.0f), glm::vec3(1.0f, 0.0f, 0.0f), static_cast<float>(kDefaultSampleRate));
	}

	void Voice::SetBitcrusher(bool enable, int bitDepth, int downsampleFactor) noexcept
	{
		m_EnableBitcrusher = enable;
		if (enable)
		{
			m_Bitcrusher.Configure(bitDepth, downsampleFactor);
		}
		else
		{
			m_Bitcrusher.Reset();
		}
	}

	void Voice::SetOcclusion(float occlusion01) noexcept
	{
		m_Occlusion = std::clamp(occlusion01, 0.0f, 1.0f);
	}

	void Voice::SetPitch(float pitch) noexcept
	{
		m_Pitch = std::clamp(pitch, 0.1f, 4.0f);
	}

	void Voice::SetVolume(float volume) noexcept
	{
		m_BaseVolume = std::clamp(volume, 0.0f, 4.0f);
	}

	static glm::vec3 s_GlobalListenerForward { 0.0f, 0.0f, -1.0f };
	static glm::vec3 s_GlobalListenerVelocity { 0.0f, 0.0f, 0.0f };

	void Voice::SetListenerContext(const glm::vec3& forward, const glm::vec3& velocity) noexcept
	{
		s_GlobalListenerForward = forward;
		s_GlobalListenerVelocity = velocity;
	}

	void Voice::UpdateSpatial(
		const glm::vec3& listenerPos,
		const glm::vec3& listenerRight,
		float sampleRate,
		bool spatialEnabled,
		float dopplerScale) noexcept
	{
		UpdateSpatial(listenerPos, listenerRight, s_GlobalListenerForward, s_GlobalListenerVelocity, sampleRate,
			spatialEnabled, dopplerScale);
	}

	void Voice::UpdateSpatial(
		const glm::vec3& listenerPos,
		const glm::vec3& listenerRight,
		const glm::vec3& listenerForward,
		const glm::vec3& listenerVelocity,
		float sampleRate,
		bool spatialEnabled,
		float dopplerScale) noexcept
	{
		if (!spatialEnabled)
		{
			m_LeftPanGain = 0.7071f;
			m_RightPanGain = 0.7071f;
			m_LeftGain = m_BaseVolume * 0.7071f;
			m_RightGain = m_BaseVolume * 0.7071f;
			m_DopplerPitch = 1.0f;
			m_CurrentAudibility = m_BaseVolume;
			if (m_CurrentAudibility >= 0.001f && m_State == VoiceState::Virtual)
			{
				m_State = VoiceState::Playing;
			}
			return;
		}

		if (m_SpatialMode == SpatialMode::Spatial2D)
		{
			m_Spatial2DListenerPos = glm::vec2(listenerPos.x, listenerPos.y);

			float normalizedOffset = std::clamp((m_Spatial2DWorldPos.x - m_Spatial2DListenerPos.x) / m_Spatial2DHalfViewWidth, -1.0f, 1.0f) * m_Spatial2DMaxPan;
			constexpr float kPi = 3.14159265358979323846f;
			float angle = (normalizedOffset + 1.0f) * 0.25f * kPi;
			m_LeftPanGain = std::cos(angle);
			m_RightPanGain = std::sin(angle);

			float dist = glm::length(glm::vec2(m_Spatial2DWorldPos.x - m_Spatial2DListenerPos.x, m_Spatial2DWorldPos.y - m_Spatial2DListenerPos.y));
			float distAtten = SpatialCalculator::CalculateDistanceAttenuation(
				dist, m_MinDistance, m_MaxDistance, m_AttenuationModel);

			float totalGain = m_BaseVolume * distAtten;
			m_LeftGain = m_LeftPanGain * totalGain;
			m_RightGain = m_RightPanGain * totalGain;
			m_CurrentAudibility = totalGain;

			if (m_CurrentAudibility < 0.001f && m_State == VoiceState::Playing)
			{
				m_State = VoiceState::Virtual;
			}
			else if (m_CurrentAudibility >= 0.001f && m_State == VoiceState::Virtual)
			{
				m_State = VoiceState::Playing;
			}
			return;
		}

		if (!m_IsSpatial)
		{
			m_LeftPanGain = 0.7071f;
			m_RightPanGain = 0.7071f;
			m_LeftGain = m_BaseVolume * 0.7071f;
			m_RightGain = m_BaseVolume * 0.7071f;
			m_CurrentAudibility = m_BaseVolume;
			return;
		}

		float dist = glm::distance(m_Position, listenerPos);
		float distAtten = SpatialCalculator::CalculateDistanceAttenuation(
			dist, m_MinDistance, m_MaxDistance, m_AttenuationModel);

		float coneAtten = SpatialCalculator::CalculateConeAttenuation(
			m_Position, m_Forward, listenerPos, m_InnerAngle, m_OuterAngle, m_OuterGain);

		// Binaural HRTF Cues (Front/Back pinna shadowing and elevation)
		BinauralCues cues = SpatialCalculator::CalculateBinauralCues(
			m_Position, listenerPos, listenerRight, listenerForward);
		float panLeft = cues.leftGain;
		float panRight = cues.rightGain;
		m_HrtfCutoff = cues.rearFilterCutoff;
		m_RearGain = cues.rearGain;
		m_ElevationFactor = cues.elevationFactor;

		// Volumetric Near-Field Spread
		SpatialCalculator::ApplyVolumetricSpread(dist, m_VolumetricRadius, panLeft, panRight);
		m_LeftPanGain = panLeft;
		m_RightPanGain = panRight;

		// Doppler Pitch Shift
		m_DopplerPitch = SpatialCalculator::CalculateDopplerPitch(
			m_Position, m_Velocity, listenerPos, listenerVelocity, 343.0f, dopplerScale);

		// Air Absorption Cutoff
		m_AirAbsorptionCutoff = SpatialCalculator::CalculateAirAbsorptionCutoff(dist);

		// Occlusion low-pass filter cutoff frequency: drops from 20000Hz to 600Hz as occlusion goes 0 -> 1
		float occlusionCutoff = 20000.0f * (1.0f - m_Occlusion * 0.95f) + 400.0f;

		// Serialized lowest low-pass cutoff filter
		float finalCutoff = std::min({ m_AirAbsorptionCutoff, occlusionCutoff, m_HrtfCutoff });
		if (std::abs(finalCutoff - m_OcclusionCutoff) > std::max(1.0f, m_OcclusionCutoff * 0.01f))
		{
			m_FilterLeft.Configure(FilterType::LowPass, finalCutoff, sampleRate);
			m_FilterRight.Configure(FilterType::LowPass, finalCutoff, sampleRate);
			m_OcclusionCutoff = finalCutoff;
		}

		float occlusionGain = 1.0f - m_Occlusion * 0.4f; // 40% volume reduction on full occlusion
		float totalGain = m_BaseVolume * distAtten * coneAtten * occlusionGain * m_RearGain;

		m_LeftGain = panLeft * totalGain;
		m_RightGain = panRight * totalGain;
		m_CurrentAudibility = totalGain;

		// Voice virtualization trigger: if totalGain is inaudible (<-60dB), demote to Virtual
		if (m_CurrentAudibility < 0.001f && m_State == VoiceState::Playing)
		{
			m_State = VoiceState::Virtual;
		}
		else if (m_CurrentAudibility >= 0.001f && m_State == VoiceState::Virtual)
		{
			m_State = VoiceState::Playing;
		}
	}

	bool Voice::RenderBlock(
		float* outLeft,
		float* outRight,
		uint32_t frameCount,
		float sampleRate) noexcept
	{
		if (m_State != VoiceState::Playing && m_State != VoiceState::Stopping)
		{
			return m_State != VoiceState::Free;
		}
		if (!m_Buffer)
		{
			m_State = VoiceState::Free;
			return false;
		}

		const uint32_t bufFrames = m_Buffer->GetFrameCount();
		const uint32_t bufChannels = m_Buffer->GetChannels();
		if (bufFrames == 0 || sampleRate <= 0.0f)
		{
			m_State = VoiceState::Free;
			return false;
		}

		const double bufferRate = static_cast<double>(m_Buffer->GetSampleRate());
		const double outputRate = static_cast<double>(sampleRate);
		const float effectivePitch = m_Pitch * m_DopplerPitch;
		const double step = (bufferRate / outputRate) * static_cast<double>(effectivePitch);

		uint32_t loopStart = m_Buffer->GetLoopStartFrame();
		uint32_t loopEnd = m_Buffer->HasLoopPoints() ? m_Buffer->GetLoopEndFrame() : bufFrames;
		if (m_Looping && loopEnd <= loopStart)
		{
			loopStart = 0;
			loopEnd = bufFrames;
		}
		const double loopLength = static_cast<double>(loopEnd - loopStart);

		// Downsampling needs a low-pass before interpolation to avoid aliasing.
		const float antiAliasCutoff = (step > 1.01)
			? static_cast<float>(0.45 * outputRate / step)
			: 0.0f;
		const bool antiAliasActive = antiAliasCutoff > 0.0f && antiAliasCutoff < sampleRate * 0.49f;
		if (antiAliasActive)
		{
			if (std::abs(antiAliasCutoff - m_ResampleCutoff) > std::max(1.0f, m_ResampleCutoff * 0.01f))
			{
				m_ResampleFilterLeft.Configure(FilterType::LowPass, antiAliasCutoff, sampleRate, 0.707f);
				m_ResampleFilterRight.Configure(FilterType::LowPass, antiAliasCutoff, sampleRate, 0.707f);
				m_ResampleCutoff = antiAliasCutoff;
			}
		}
		else if (m_AntiAliasActive)
		{
			m_ResampleFilterLeft.Reset();
			m_ResampleFilterRight.Reset();
			m_ResampleCutoff = 0.0f;
		}
		m_AntiAliasActive = antiAliasActive;

		if (!m_DeclickInitialized)
		{
			m_DeclickTotalFrames = std::max(1u, static_cast<uint32_t>(0.005f * sampleRate));
			m_DeclickRemainingFrames = m_DeclickTotalFrames;
			m_DeclickInitialized = true;
			m_SmoothedLeftGain = m_LeftGain;
			m_SmoothedRightGain = m_RightGain;
		}

		if (m_State == VoiceState::Stopping && m_FadeTotalFrames == 0)
		{
			m_FadeTotalFrames = std::max(1u, static_cast<uint32_t>(std::max(0.0f, m_StopFadeSeconds) * sampleRate));
			m_FadeRemainingFrames = m_FadeTotalFrames;
		}

		const uint32_t naturalFadeFrames = std::max(1u, std::min(static_cast<uint32_t>(0.005f * sampleRate), bufFrames / 4));
		const float gainSmoothCoeff = std::exp(-1.0f / (0.008f * sampleRate));

		auto readSample = [&](uint32_t channel, int64_t frame) noexcept -> float
		{
			if (m_Looping && loopLength > 0.0)
			{
				int64_t relative = frame - static_cast<int64_t>(loopStart);
				relative %= static_cast<int64_t>(loopLength);
				if (relative < 0)
				{
					relative += static_cast<int64_t>(loopLength);
				}
				frame = static_cast<int64_t>(loopStart) + relative;
			}
			frame = std::clamp<int64_t>(frame, 0, static_cast<int64_t>(bufFrames) - 1);
			return m_Buffer->GetSample(channel, static_cast<uint32_t>(frame));
		};

		for (uint32_t i = 0; i < frameCount; ++i)
		{
			if (!m_Looping && m_CursorFrame >= static_cast<double>(bufFrames))
			{
				m_State = VoiceState::Free;
				return false;
			}
			if (m_Looping && loopLength > 0.0 && m_CursorFrame >= static_cast<double>(loopEnd))
			{
				m_CursorFrame = static_cast<double>(loopStart) +
					std::fmod(m_CursorFrame - static_cast<double>(loopStart), loopLength);
			}

			const int64_t frame0 = static_cast<int64_t>(std::floor(m_CursorFrame));
			const float frac = static_cast<float>(m_CursorFrame - static_cast<double>(frame0));

			const float l0 = readSample(0, frame0 - 1);
			const float l1 = readSample(0, frame0);
			const float l2 = readSample(0, frame0 + 1);
			const float l3 = readSample(0, frame0 + 2);
			const float aL = -0.5f * l0 + 1.5f * l1 - 1.5f * l2 + 0.5f * l3;
			const float bL = l0 - 2.5f * l1 + 2.0f * l2 - 0.5f * l3;
			const float cL = -0.5f * l0 + 0.5f * l2;
			float inL = ((aL * frac + bL) * frac + cL) * frac + l1;

			float inR = inL;
			if (bufChannels > 1)
			{
				const float r0 = readSample(1, frame0 - 1);
				const float r1 = readSample(1, frame0);
				const float r2 = readSample(1, frame0 + 1);
				const float r3 = readSample(1, frame0 + 2);
				const float aR = -0.5f * r0 + 1.5f * r1 - 1.5f * r2 + 0.5f * r3;
				const float bR = r0 - 2.5f * r1 + 2.0f * r2 - 0.5f * r3;
				const float cR = -0.5f * r0 + 0.5f * r2;
				inR = ((aR * frac + bR) * frac + cR) * frac + r1;
			}

			if (antiAliasActive)
			{
				inL = m_ResampleFilterLeft.Process(inL);
				inR = m_ResampleFilterRight.Process(inR);
			}
			inL = m_FilterLeft.Process(inL);
			inR = m_FilterRight.Process(inR);

			float fadeMultiplier = 1.0f;
			if (m_DeclickRemainingFrames > 0)
			{
				const float elapsed = static_cast<float>(m_DeclickTotalFrames - m_DeclickRemainingFrames + 1);
				fadeMultiplier *= std::clamp(elapsed / static_cast<float>(m_DeclickTotalFrames), 0.0f, 1.0f);
				--m_DeclickRemainingFrames;
			}

			if (!m_Looping)
			{
				const double remaining = static_cast<double>(bufFrames) - m_CursorFrame;
				if (remaining < static_cast<double>(naturalFadeFrames))
				{
					fadeMultiplier *= static_cast<float>(std::max(0.0, remaining) / static_cast<double>(naturalFadeFrames));
				}
			}

			if (m_State == VoiceState::Stopping && m_FadeTotalFrames > 0)
			{
				fadeMultiplier *= static_cast<float>(m_FadeRemainingFrames) / static_cast<float>(m_FadeTotalFrames);
				if (m_FadeRemainingFrames > 0)
				{
					--m_FadeRemainingFrames;
				}
				else
				{
					m_State = VoiceState::Free;
				}
			}

			m_SmoothedLeftGain = m_LeftGain + (m_SmoothedLeftGain - m_LeftGain) * gainSmoothCoeff;
			m_SmoothedRightGain = m_RightGain + (m_SmoothedRightGain - m_RightGain) * gainSmoothCoeff;

			if (m_EnableBitcrusher)
			{
				m_Bitcrusher.ProcessSample(inL, inR);
			}

			outLeft[i] += inL * m_SmoothedLeftGain * fadeMultiplier;
			outRight[i] += inR * m_SmoothedRightGain * fadeMultiplier;

			m_CursorFrame += step;
			if (m_State == VoiceState::Free)
			{
				return false;
			}
		}

		return true;
	}

	void Voice::DemoteToVirtual() noexcept
	{
		if (m_State == VoiceState::Playing || m_State == VoiceState::Stopping)
		{
			m_State = VoiceState::Virtual;
		}
	}

	void Voice::PromoteToPhysical() noexcept
	{
		if (m_State == VoiceState::Virtual)
		{
			m_State = VoiceState::Playing;
		}
	}

	bool Voice::AdvanceVirtual(uint32_t frameCount, float sampleRate) noexcept
	{
		if (m_State != VoiceState::Virtual) return m_State != VoiceState::Free;
		if (!m_Buffer || sampleRate <= 0.0f) { m_State = VoiceState::Free; return false; }

		const uint32_t bufFrames = m_Buffer->GetFrameCount();
		if (bufFrames == 0) { m_State = VoiceState::Free; return false; }

		const double step = (static_cast<double>(m_Buffer->GetSampleRate()) / static_cast<double>(sampleRate)) *
			static_cast<double>(m_Pitch * m_DopplerPitch);
		m_CursorFrame += step * static_cast<double>(frameCount);

		if (m_Looping)
		{
			uint32_t loopStart = m_Buffer->GetLoopStartFrame();
			uint32_t loopEnd = m_Buffer->HasLoopPoints() ? m_Buffer->GetLoopEndFrame() : bufFrames;
			if (loopEnd > loopStart)
			{
				const double length = static_cast<double>(loopEnd - loopStart);
				m_CursorFrame = static_cast<double>(loopStart) +
					std::fmod(m_CursorFrame - static_cast<double>(loopStart), length);
			}
			else
			{
				m_CursorFrame = std::fmod(m_CursorFrame, static_cast<double>(bufFrames));
			}
		}
		else if (m_CursorFrame >= static_cast<double>(bufFrames))
		{
			m_State = VoiceState::Free;
			return false;
		}

		return true;
	}

	float Voice::CalculateStealScore() const noexcept
	{
		if (m_State == VoiceState::Free) return 0.0f;
		float timeRemaining = 100.0f;
		if (m_Buffer && m_Buffer->GetFrameCount() > 0)
		{
			const double remainingFrames = static_cast<double>(m_Buffer->GetFrameCount()) - m_CursorFrame;
			const double rate = static_cast<double>(m_Buffer->GetSampleRate()) * std::max(0.1f, m_Pitch * m_DopplerPitch);
			timeRemaining = static_cast<float>(std::max(0.0, remainingFrames) / std::max(1.0, rate));
		}
		return static_cast<float>(m_Priority) * 1000.0f + m_CurrentAudibility * 100.0f + timeRemaining * 10.0f;
	}
}
