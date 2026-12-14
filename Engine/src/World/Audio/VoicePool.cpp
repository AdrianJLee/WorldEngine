#include "VoicePool.h"

namespace World::Audio
{
	VoicePool::VoicePool()
	{
		Reset();
	}

	void VoicePool::Reset()
	{
		for (auto& v : m_PhysicalVoices) v.Reset();
		for (auto& v : m_VirtualVoices) v.Reset();
		m_NextHandle = 1;
		m_MaxPhysicalVoices = kMaxPhysicalVoices;
	}

	void VoicePool::SetMaxPhysicalVoices(uint32_t maxVoices) noexcept
	{
		const uint32_t clamped = std::clamp(maxVoices, 1u, kMaxPhysicalVoices);
		if (clamped < m_MaxPhysicalVoices)
		{
			for (size_t i = clamped; i < kMaxPhysicalVoices; ++i)
			{
				Voice& pv = m_PhysicalVoices[i];
				if (!pv.IsActive())
					continue;

				bool movedToVirtual = false;
				for (auto& vv : m_VirtualVoices)
				{
					if (!vv.IsActive())
					{
						vv = pv;
						vv.DemoteToVirtual();
						pv.Reset();
						movedToVirtual = true;
						break;
					}
				}
				if (!movedToVirtual)
				{
					pv.Stop(0.0f);
				}
			}
		}
		m_MaxPhysicalVoices = clamped;
	}

	VoiceHandle VoicePool::AllocateVoice(
		const std::shared_ptr<AudioBuffer>& buffer,
		BusId busId,
		float volume,
		float pitch,
		bool loop,
		uint8_t priority,
		StealPolicy stealPolicy)
	{
		if (!buffer || buffer->GetFrameCount() == 0) return kInvalidVoiceHandle;

		VoiceHandle handle = m_NextHandle++;
		if (m_NextHandle == kInvalidVoiceHandle) m_NextHandle = 1;

		// 1. Search for a free physical voice slot
		const size_t maxPhysical = std::clamp(m_MaxPhysicalVoices, 1u, kMaxPhysicalVoices);
		for (size_t i = 0; i < maxPhysical; ++i)
		{
			Voice& v = m_PhysicalVoices[i];
			if (!v.IsActive())
			{
				v.Setup(handle, buffer, busId, volume, pitch, loop, priority);
				return handle;
			}
		}

		// 2. Physical voices are full! Apply stealing policy
		if (stealPolicy != StealPolicy::StealReject)
		{
			size_t victimIndex = 0;
			float lowestScore = 1e9f;

			for (size_t i = 0; i < maxPhysical; ++i)
			{
				float score = m_PhysicalVoices[i].CalculateStealScore();
				if (score < lowestScore)
				{
					lowestScore = score;
					victimIndex = i;
				}
			}

			// Demote victim into an inactive virtual voice slot
			for (auto& vv : m_VirtualVoices)
			{
				if (!vv.IsActive())
				{
					vv = m_PhysicalVoices[victimIndex];
					vv.DemoteToVirtual();
					break;
				}
			}

			// Steal victim: allocate new voice into its slot
			m_PhysicalVoices[victimIndex].Setup(handle, buffer, busId, volume, pitch, loop, priority);
			return handle;
		}

		// 3. Fallback: Allocate into virtual voice tracker
		for (auto& v : m_VirtualVoices)
		{
			if (!v.IsActive())
			{
				v.Setup(handle, buffer, busId, volume, pitch, loop, priority);
				v.DemoteToVirtual();
				return handle;
			}
		}

		return kInvalidVoiceHandle;
	}

	void VoicePool::StopVoice(VoiceHandle handle, float fadeOutSeconds)
	{
		if (auto* v = FindVoice(handle))
		{
			v->Stop(fadeOutSeconds);
		}
	}

	void VoicePool::PauseVoice(VoiceHandle handle)
	{
		if (auto* v = FindVoice(handle))
		{
			v->Pause();
		}
	}

	void VoicePool::SetVoiceLooping(VoiceHandle handle, bool loop)
	{
		if (auto* v = FindVoice(handle))
		{
			v->SetLooping(loop);
		}
	}

	void VoicePool::ResumeVoice(VoiceHandle handle)
	{
		if (auto* v = FindVoice(handle))
		{
			v->Resume();
		}
	}

	void VoicePool::StopAllVoices(float fadeOutSeconds)
	{
		for (auto& v : m_PhysicalVoices) v.Stop(fadeOutSeconds);
		for (auto& v : m_VirtualVoices) v.Stop(fadeOutSeconds);
	}

	Voice* VoicePool::FindVoice(VoiceHandle handle)
	{
		if (handle == kInvalidVoiceHandle) return nullptr;
		for (auto& v : m_PhysicalVoices)
		{
			if (v.GetHandle() == handle) return &v;
		}
		for (auto& v : m_VirtualVoices)
		{
			if (v.GetHandle() == handle) return &v;
		}
		return nullptr;
	}

	void VoicePool::UpdateSpatialAll(
		const glm::vec3& listenerPos,
		const glm::vec3& listenerRight,
		float sampleRate,
		bool spatialEnabled,
		float dopplerScale)
	{
		const size_t maxPhysical = std::clamp(m_MaxPhysicalVoices, 1u, kMaxPhysicalVoices);
		for (size_t i = 0; i < maxPhysical; ++i)
		{
			Voice& v = m_PhysicalVoices[i];
			if (v.IsActive())
				v.UpdateSpatial(listenerPos, listenerRight, sampleRate, spatialEnabled, dopplerScale);
		}
		for (auto& v : m_VirtualVoices)
		{
			if (v.IsActive())
				v.UpdateSpatial(listenerPos, listenerRight, sampleRate, spatialEnabled, dopplerScale);
		}
	}

	void VoicePool::MixVoicesIntoBuses(
		std::unordered_map<BusId, std::pair<std::vector<float>, std::vector<float>>>& busBuffers,
		uint32_t frameCount,
		float sampleRate)
	{
		const size_t maxPhysical = std::clamp(m_MaxPhysicalVoices, 1u, kMaxPhysicalVoices);

		// Render physical voices
		for (size_t i = 0; i < maxPhysical; ++i)
		{
			Voice& v = m_PhysicalVoices[i];
			if (v.IsPlaying() || v.GetState() == VoiceState::Stopping)
			{
				BusId bid = v.GetBusId();
				auto& entry = busBuffers[bid];
				if (entry.first.size() < frameCount)
				{
					entry.first.assign(frameCount, 0.0f);
					entry.second.assign(frameCount, 0.0f);
				}

				v.RenderBlock(entry.first.data(), entry.second.data(), frameCount, sampleRate);
			}
		}

		// Advance virtual voices without DSP cost
		for (auto& v : m_VirtualVoices)
		{
			if (v.IsVirtual() || v.IsActive())
			{
				v.AdvanceVirtual(frameCount, sampleRate);
			}
		}

		// Check for promotion of virtual voices into empty physical voice slots
		for (size_t i = 0; i < maxPhysical; ++i)
		{
			Voice& pv = m_PhysicalVoices[i];
			if (!pv.IsActive())
			{
				size_t bestVvIdx = static_cast<size_t>(-1);
				float bestAudibility = 0.001f;
				for (size_t vi = 0; vi < m_VirtualVoices.size(); ++vi)
				{
					if (m_VirtualVoices[vi].IsActive() && m_VirtualVoices[vi].GetAudibility() > bestAudibility)
					{
						bestAudibility = m_VirtualVoices[vi].GetAudibility();
						bestVvIdx = vi;
					}
				}
				if (bestVvIdx != static_cast<size_t>(-1))
				{
					pv = m_VirtualVoices[bestVvIdx];
					pv.PromoteToPhysical();
					m_VirtualVoices[bestVvIdx].Reset();
				}
			}
		}
	}

	uint32_t VoicePool::GetActivePhysicalVoiceCount() const noexcept
	{
		const size_t maxPhysical = std::clamp(m_MaxPhysicalVoices, 1u, kMaxPhysicalVoices);
		uint32_t count = 0;
		for (size_t i = 0; i < maxPhysical; ++i)
		{
			if (m_PhysicalVoices[i].IsActive()) ++count;
		}
		return count;
	}

	uint32_t VoicePool::GetActiveVirtualVoiceCount() const noexcept
	{
		uint32_t count = 0;
		for (const auto& v : m_VirtualVoices)
		{
			if (v.IsActive()) ++count;
		}
		return count;
	}
}
