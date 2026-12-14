#include <chrono>
#include <cstring>
#include "AudioSystem.h"
#include "World/Audio/AudioSettings.h"
#include <random>
#include "AudioCooker.h"
#include <algorithm>
#include <filesystem>
#include <unordered_set>
#include "AudioNullBackend.h"
#include "WaveOutBackend.h"
#include "WasapiBackend.h"
#include "AudioComponents.h"
#include "World/Core/StringPool.h"
#include "World/Scene/Scene.h"
#include "World/Scene/Components.h"
#include "World/Utils/Paths.h"
#include "World/Core/Log.h"

namespace World::Audio
{
	static AudioSystem* s_AudioInstance = nullptr;

	AudioSystem& AudioSystem::Get()
	{
		static AudioSystem instance;
		return instance;
	}

	AudioSystem::AudioSystem()
	{
		s_AudioInstance = this;
	}

	AudioSystem::~AudioSystem()
	{
		Shutdown();
		if (s_AudioInstance == this) s_AudioInstance = nullptr;
	}

	bool AudioSystem::Initialize(bool useNullBackend, uint32_t sampleRate, uint32_t bufferFrames)
	{
		if (m_Initialized) return true;

		m_SampleRate = (sampleRate > 0) ? sampleRate : kDefaultSampleRate;
		m_BufferFrames = (bufferFrames > 0) ? bufferFrames : kDefaultMixBlockFrames;

		if (useNullBackend)
		{
			m_Backend = std::make_unique<AudioNullBackend>();
			if (!m_Backend->Initialize(m_SampleRate, m_BufferFrames))
			{
				return false;
			}
		}
		else
		{
			auto wasapi = std::make_unique<WasapiBackend>();
			if (wasapi->Initialize(m_SampleRate, m_BufferFrames))
			{
				m_Backend = std::move(wasapi);
			}
			else
			{
				WLD_CORE_WARN("[audio] WASAPI is unavailable; falling back to WinMM output");
				auto waveOut = std::make_unique<WaveOutBackend>();
				if (!waveOut->Initialize(m_SampleRate, m_BufferFrames))
				{
					WLD_CORE_ERROR("[audio] no audio output device is available");
					return false;
				}
				m_Backend = std::move(waveOut);
			}
		}
		m_BufferFrames = m_Backend->GetBufferFrames();
		m_SampleRate = m_Backend->GetSampleRate();
		WLD_CORE_INFO("[audio] backend ready: {0}, {1} Hz, {2} frames per mix block",
			m_Backend->GetName(), m_SampleRate, m_BufferFrames);

		m_Backend->SetRenderCallback([this](float* outL, float* outR, uint32_t frames) {
			this->AudioRenderCallback(outL, outR, frames);
		});

		m_VoicePool.Reset();
		m_Mixer.ResetToDefaults(static_cast<float>(m_SampleRate));
		m_CommandQueue.Clear();
		m_EntityVoiceMap.clear();
		m_EntityLastPosition.clear();
		m_ActiveZoneSnapshotId = 0;
		m_ActiveZoneReverbSend = 0.0f;
		m_CurrentZoneReverbSend = 0.0f;
		m_ListenerVelocity = glm::vec3(0.0f);
		m_LastListenerPosition = glm::vec3(0.0f);
		m_HasLastListenerPos = false;
		m_TotalRenderedFrames.store(0, std::memory_order_relaxed);
		m_TotalTimeSeconds = 0.0f;
		m_ComboEscalators.clear();
		m_RapidFireTrackers.clear();
		m_FftAnalyzer.Reset();
		m_BeatDetector.Reset();
		m_PerceptionBridge.ClearHistory();
		m_Profiler.Reset();
		m_PerceptionConfigs.clear();

		// Default sound events are loaded from project assets. Never synthesize placeholder audio here.

		// Load default mixer configuration from disk
		std::filesystem::path mixerPath = World::Paths::AssetRoot() / "audio/main.wmixer";
		if (std::filesystem::exists(mixerPath))
		{
			std::ifstream in(mixerPath);
			if (in.is_open())
			{
				std::stringstream ss;
				ss << in.rdbuf();
				m_Mixer.DeserializeYaml(ss.str());
				WLD_CORE_INFO("[audio] mixer loaded: {0}", mixerPath.string());
			}
		}

		// Load sound event definitions from the project, with a development fallback.
		std::size_t loadedEventCount = 0;
		auto loadEventDirectory = [this, &loadedEventCount](const std::filesystem::path& directory)
		{
			std::error_code directoryError;
			if (!std::filesystem::exists(directory, directoryError)) return;
			for (const auto& entry : std::filesystem::directory_iterator(directory, directoryError))
			{
				if (directoryError) break;
				if (!entry.is_regular_file() || entry.path().extension() != ".wsound") continue;
				std::ifstream in(entry.path());
				if (!in.is_open()) continue;
				std::stringstream ss;
				ss << in.rdbuf();
				SoundEvent event;
				if (event.DeserializeYaml(ss.str()))
				{
					RegisterSoundEvent(event);
					++loadedEventCount;
				}
			}
		};
		loadEventDirectory(World::Paths::AssetRoot() / "audio/events");
		loadEventDirectory(World::Paths::AssetRoot() / "audio/sfx");
		WLD_CORE_INFO("[audio] loaded {0} sound event definitions", loadedEventCount);

		const Asset::AudioSettingsData& audioSettings = AudioSettings::Get();
		m_Mixer.SetBusVolume(kBusMaster, audioSettings.MasterVolume);
		m_Mixer.SetBusVolume(kBusMusic, audioSettings.MusicVolume);
		m_Mixer.SetBusVolume(kBusSfx, audioSettings.SfxVolume);
		m_Mixer.SetBusVolume(kBusVoice, audioSettings.VoiceVolume);
		m_Mixer.SetBusVolume(kBusUi, audioSettings.UiVolume);
		m_Mixer.SetBusVolume(kBusAmbience, audioSettings.AmbienceVolume);
		SetSpatialAudioEnabled(audioSettings.SpatialAudioEnabled);
		SetMultiRayOcclusionEnabled(audioSettings.MultiRayOcclusion);
		SetMaxPhysicalVoices(audioSettings.MaxPhysicalVoices);
		SetDopplerScale(audioSettings.DopplerScale);

		// Pre-allocate fixed-capacity scratch buffers for zero-allocation mixing callback
		m_BusMixBuffers.clear();
		const uint32_t allocFrames = std::max(m_BufferFrames, kDefaultMixBlockFrames);
		const BusId standardBuses[] = { kBusMaster, kBusMusic, kBusSfx, kBusVoice, kBusUi, kBusAmbience };
		for (BusId bid : standardBuses)
		{
			m_BusMixBuffers[bid].first.assign(allocFrames, 0.0f);
			m_BusMixBuffers[bid].second.assign(allocFrames, 0.0f);
		}
		for (const auto& [bid, bus] : m_Mixer.GetBuses())
		{
			m_BusMixBuffers[bid].first.assign(allocFrames, 0.0f);
			m_BusMixBuffers[bid].second.assign(allocFrames, 0.0f);
		}

		if (!m_Backend->Start())
		{
			WLD_CORE_ERROR("[audio] backend failed to start: {0}", m_Backend->GetName());
			m_Backend->Shutdown();
			m_Backend.reset();
			return false;
		}
		m_Initialized = true;
		return true;
	}

	void AudioSystem::Shutdown()
	{
		if (!m_Initialized) return;

		if (m_Backend)
		{
			m_Backend->Stop();
			m_Backend->Shutdown();
			m_Backend.reset();
		}
		m_SoundEvents.clear();
		m_AudioBuffers.clear();

		m_VoicePool.Reset();
		m_EntityVoiceMap.clear();
		m_EntityLastPosition.clear();
		m_CommandQueue.Clear();
		m_TotalTimeSeconds = 0.0f;
		m_ComboEscalators.clear();
		m_RapidFireTrackers.clear();
				m_FftAnalyzer.Reset();
		m_BeatDetector.Reset();
		m_PerceptionBridge.ClearStimulusCallback();
		m_PerceptionBridge.ClearHistory();
		m_Profiler.Reset();
		m_PerceptionConfigs.clear();
		m_Initialized = false;
	}

	void AudioSystem::ProcessCommandQueue()
	{
		AudioCommand cmd;
		while (m_CommandQueue.Pop(cmd))
		{
			ExecuteCommand(cmd);
		}
	}

	void AudioSystem::ExecuteCommand(const AudioCommand& cmd)
	{
		switch (cmd.type)
		{
		case AudioCommandType::StopVoice:
			m_VoicePool.StopVoice(cmd.voiceHandle, cmd.floatParam0);
			break;
		case AudioCommandType::PauseVoice:
			m_VoicePool.PauseVoice(cmd.voiceHandle);
			break;
		case AudioCommandType::ResumeVoice:
			m_VoicePool.ResumeVoice(cmd.voiceHandle);
			break;
		case AudioCommandType::SetVoiceVolume:
			if (auto* v = m_VoicePool.FindVoice(cmd.voiceHandle))
				v->SetVolume(cmd.floatParam0);
			break;
		case AudioCommandType::SetVoicePitch:
			if (auto* v = m_VoicePool.FindVoice(cmd.voiceHandle))
				v->SetPitch(cmd.floatParam0);
			break;
		case AudioCommandType::SetVoiceSpatialPosition:
			if (auto* v = m_VoicePool.FindVoice(cmd.voiceHandle))
			{
				v->SetSpatialParameters(
					cmd.vecParam,
					glm::vec3(0.0f, 0.0f, -1.0f),
					cmd.floatParam0 > 0.0f ? cmd.floatParam0 : 1.0f,
					cmd.floatParam1 > 0.0f ? cmd.floatParam1 : 25.0f,
					AttenuationModel::InverseSquare);
			}
			break;
		case AudioCommandType::SetVoiceSpatial2DPosition:
			if (auto* v = m_VoicePool.FindVoice(cmd.voiceHandle))
			{
				v->SetSpatial2DParameters(
					glm::vec2(cmd.vecParam.x, cmd.vecParam.y),
					glm::vec2(m_ListenerPosition.x, m_ListenerPosition.y),
					cmd.floatParam0 > 0.0f ? cmd.floatParam0 : 10.0f,
					cmd.floatParam1 > 0.0f ? cmd.floatParam1 : 1.0f,
					cmd.floatParam2 > 0.0f ? cmd.floatParam2 : 25.0f);
			}
			break;
		case AudioCommandType::SetVoiceOcclusion:
			if (auto* v = m_VoicePool.FindVoice(cmd.voiceHandle))
				v->SetOcclusion(cmd.floatParam0);
			break;
		case AudioCommandType::SetVoiceVolumetricRadius:
			if (auto* v = m_VoicePool.FindVoice(cmd.voiceHandle))
				v->SetVolumetricRadius(cmd.floatParam0);
			break;
		case AudioCommandType::SetVoiceVelocity:
			if (auto* v = m_VoicePool.FindVoice(cmd.voiceHandle))
				v->SetVelocity(cmd.vecParam);
			break;
		case AudioCommandType::SetBusVolume:
			m_Mixer.SetBusVolume(cmd.busId, cmd.floatParam0);
			break;
		case AudioCommandType::SetBusMute:
			m_Mixer.SetBusMute(cmd.busId, cmd.flags != 0);
			break;
		case AudioCommandType::SetBusSolo:
			m_Mixer.SetBusSolo(cmd.busId, cmd.flags != 0);
			break;
		case AudioCommandType::ClearSnapshot:
			m_Mixer.ClearSnapshot(cmd.floatParam0);
			break;
		case AudioCommandType::StopAll:
			m_VoicePool.StopAllVoices(cmd.floatParam0);
			break;
		default:
			break;
		}
	}

	bool AudioSystem::EnqueueCommand(const AudioCommand& cmd)
	{
		if (m_CommandQueue.Push(cmd))
		{
			return true;
		}
		// If queue is full, fallback execute immediately to avoid command drop
		ExecuteCommand(cmd);
		return false;
	}

	void AudioSystem::AudioRenderCallback(float* outLeft, float* outRight, uint32_t frameCount)
	{
		auto startTime = std::chrono::high_resolution_clock::now();

		// 0. Drain command queue from main thread
		ProcessCommandQueue();
		m_TotalRenderedFrames.fetch_add(frameCount, std::memory_order_relaxed);

		// 1. Clear scratch bus buffers (zero-allocation when capacity matches frameCount)
		for (auto& [bid, bufPair] : m_BusMixBuffers)
		{
			if (bufPair.first.size() < frameCount)
			{
				bufPair.first.assign(frameCount, 0.0f);
				bufPair.second.assign(frameCount, 0.0f);
			}
			uint32_t count = std::min(static_cast<uint32_t>(bufPair.first.size()), frameCount);
			std::fill(bufPair.first.begin(), bufPair.first.begin() + count, 0.0f);
			std::fill(bufPair.second.begin(), bufPair.second.begin() + count, 0.0f);
		}

		// 2. Mix physical voices into their corresponding bus buffers
		m_VoicePool.MixVoicesIntoBuses(m_BusMixBuffers, frameCount, static_cast<float>(m_SampleRate));

		// 3. Process mixer bus graph, DSP chains, snapshots, and true-peak limiting
		m_Mixer.ProcessGraph(m_BusMixBuffers, outLeft, outRight, frameCount, static_cast<float>(m_SampleRate));

		// 4. Advance DSP sample clock for interactive music
		m_Music.AdvanceDspClock(frameCount, m_SampleRate);

		// 5. Send master output samples to FFT analyzer
		m_FftAnalyzer.FeedSamplesStereo(outLeft, outRight, frameCount);

		// 6. Record bus metrics and profiler stats
		bool masterClip = false;
		float masterPeak = 0.0f;
		float masterSumSq = 0.0f;
		for (uint32_t i = 0; i < frameCount; ++i)
		{
			float mL = std::abs(outLeft[i]);
			float mR = std::abs(outRight[i]);
			if (mL > 1.0f || mR > 1.0f) masterClip = true;
			masterPeak = std::max(masterPeak, std::max(mL, mR));
			masterSumSq += (mL * mL + mR * mR) * 0.5f;
		}
		float masterPeakDb = LinearToDb(masterPeak);
		float masterRmsDb = LinearToDb(std::sqrt(masterSumSq / std::max(1u, frameCount)));
		m_Profiler.RecordBusMetric(kBusMaster, "Master", masterPeakDb, masterRmsDb, masterRmsDb - 3.0f, masterClip);

		const BusId childBuses[] = { kBusMusic, kBusSfx, kBusVoice, kBusUi, kBusAmbience };
		const char* childNames[] = { "Music", "Sfx", "Voice", "Ui", "Ambience" };
		for (size_t b = 0; b < 5; ++b)
		{
			BusId bid = childBuses[b];
			auto it = m_BusMixBuffers.find(bid);
			if (it != m_BusMixBuffers.end())
			{
				const auto& lBuf = it->second.first;
				const auto& rBuf = it->second.second;
				float peak = 0.0f;
				float sumSq = 0.0f;
				bool busClip = false;
				for (uint32_t i = 0; i < frameCount && i < lBuf.size(); ++i)
				{
					float mL = std::abs(lBuf[i]);
					float mR = std::abs(rBuf[i]);
					if (mL > 1.0f || mR > 1.0f) busClip = true;
					peak = std::max(peak, std::max(mL, mR));
					sumSq += (mL * mL + mR * mR) * 0.5f;
				}
				float peakDb = LinearToDb(peak);
				float rmsDb = LinearToDb(std::sqrt(sumSq / std::max(1u, frameCount)));
				m_Profiler.RecordBusMetric(bid, childNames[b], peakDb, rmsDb, rmsDb - 3.0f, busClip);
			}
		}

		auto endTime = std::chrono::high_resolution_clock::now();
		uint64_t cpuTimeUs = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(endTime - startTime).count());
		m_Profiler.RecordMixBlock(
			cpuTimeUs,
			m_VoicePool.GetActivePhysicalVoiceCount(),
			m_VoicePool.GetActiveVirtualVoiceCount(),
			m_TotalRenderedFrames.load(std::memory_order_relaxed),
			GetDspTime(),
			masterClip);
	}

	void AudioSystem::Update(float deltaSeconds, Scene* activeScene)
	{
		if (!m_Initialized) return;

		m_TotalTimeSeconds += deltaSeconds;

		m_Music.Update(deltaSeconds);

		// Sync ECS Listener, Source, and Zone components if scene is provided
		if (activeScene)
		{
			const auto& reg = static_cast<const Scene*>(activeScene)->GetRegistry();

			// 1. Find active AudioListenerComponent
			auto listenerView = reg.view<AudioListenerComponent, TransformComponent>();
			for (auto entity : listenerView)
			{
				const auto& listener = listenerView.get<AudioListenerComponent>(entity);
				const auto& transform = listenerView.get<TransformComponent>(entity);
				if (listener.Active)
				{
					m_ListenerPosition = transform.Location;
					// Standard forward (-Z) and right (+X) rotated by transform rotation
					glm::mat4 rot = glm::mat4_cast(transform.Rotation);
					m_ListenerForward = glm::vec3(rot * glm::vec4(0.0f, 0.0f, -1.0f, 0.0f));
					m_ListenerRight = glm::vec3(rot * glm::vec4(1.0f, 0.0f, 0.0f, 0.0f));
					break;
				}
			}

			// Track listener velocity
			if (deltaSeconds > 0.0001f && m_HasLastListenerPos)
			{
				m_ListenerVelocity = (m_ListenerPosition - m_LastListenerPosition) / deltaSeconds;
			}
			else
			{
				m_ListenerVelocity = glm::vec3(0.0f);
			}
			m_LastListenerPosition = m_ListenerPosition;
			m_HasLastListenerPos = true;

			// 2. Process AudioSourceComponent lifecycle and 3D transform sync
			auto sourceView = reg.view<AudioSourceComponent, TransformComponent>();
			std::unordered_set<uint32_t> activeEntities;
			activeEntities.reserve(sourceView.size_hint());

			for (auto entity : sourceView)
			{
				uint32_t entityId = static_cast<uint32_t>(entity);
				activeEntities.insert(entityId);

				const auto& source = sourceView.get<AudioSourceComponent>(entity);
				const auto& transform = sourceView.get<TransformComponent>(entity);

				auto it = m_EntityVoiceMap.find(entityId);
				if (it == m_EntityVoiceMap.end())
				{
					// Not yet playing: check PlayOnAwake
					if (source.PlayOnAwake)
					{
						std::string soundPath;
						if (source.Sound.HasPath())
						{
							soundPath = StringPool::Get().PathOf(source.Sound.Path);
						}

						if (!soundPath.empty())
						{
							VoiceHandle handle = kInvalidVoiceHandle;
							if (source.Spatial3D)
							{
								handle = PostEvent(soundPath, transform.Location, source.Volume, source.Pitch, source.Looping);
							}
							else
							{
								handle = PostEvent2D(soundPath, source.Volume, source.Pitch, source.Looping);
							}

							if (handle != kInvalidVoiceHandle)
							{
								if (auto* voice = m_VoicePool.FindVoice(handle))
								{
									if (source.Spatial3D)
									{
										voice->SetSpatialParameters(
											transform.Location,
											glm::vec3(0.0f, 0.0f, -1.0f),
											source.MinDistance,
											source.MaxDistance,
											AttenuationModel::InverseSquare);
									}
								}
								m_EntityVoiceMap[entityId] = handle;
							}
						}
					}
				}
				else
				{
					// Voice exists: check if voice is still alive
					VoiceHandle handle = it->second;
					Voice* voice = m_VoicePool.FindVoice(handle);
					if (!voice || !voice->IsActive())
					{
						// Finished or stopped
						m_EntityVoiceMap.erase(it);
					}
					else if (source.Spatial3D)
					{
						// Still playing and 3D: sync transform position and velocity
						glm::vec3 sourceVel(0.0f);
						auto lastPosIt = m_EntityLastPosition.find(entityId);
						if (lastPosIt != m_EntityLastPosition.end() && deltaSeconds > 0.0001f)
						{
							sourceVel = (transform.Location - lastPosIt->second) / deltaSeconds;
						}
						m_EntityLastPosition[entityId] = transform.Location;

						voice->SetVelocity(sourceVel);

						if (m_OcclusionRaycastCallback)
						{
							float targetOcc = CalculateMultiRayOcclusion(m_ListenerPosition, transform.Location);
							float currentOcc = voice->GetOcclusion();
							float smoothRate = 12.0f;
							float alpha = (deltaSeconds > 0.0f) ? std::clamp(deltaSeconds * smoothRate, 0.0f, 1.0f) : 1.0f;
							float newOcc = currentOcc + (targetOcc - currentOcc) * alpha;
							voice->SetOcclusion(newOcc);
						}

						voice->SetSpatialParameters(
							transform.Location,
							glm::vec3(0.0f, 0.0f, -1.0f),
							source.MinDistance,
							source.MaxDistance,
							AttenuationModel::InverseSquare);

						AudioCommand cmd{};
						cmd.type = AudioCommandType::SetVoiceSpatialPosition;
						cmd.voiceHandle = handle;
						cmd.vecParam = transform.Location;
						cmd.floatParam0 = source.MinDistance;
						cmd.floatParam1 = source.MaxDistance;
						m_CommandQueue.Push(cmd);
					}
					else if (voice->GetSpatialMode() == SpatialMode::Spatial2D)
					{
						glm::vec2 entityPos2D(transform.Location.x, transform.Location.y);
						glm::vec2 listenerPos2D(m_ListenerPosition.x, m_ListenerPosition.y);
						voice->SetSpatial2DParameters(
							entityPos2D,
							listenerPos2D,
							10.0f,
							source.MinDistance,
							source.MaxDistance,
							0.75f);

						AudioCommand cmd{};
						cmd.type = AudioCommandType::SetVoiceSpatial2DPosition;
						cmd.voiceHandle = handle;
						cmd.vecParam = glm::vec3(entityPos2D.x, entityPos2D.y, 0.0f);
						cmd.floatParam0 = 10.0f;
						cmd.floatParam1 = source.MinDistance;
						cmd.floatParam2 = source.MaxDistance;
						m_CommandQueue.Push(cmd);
					}
				}
			}

			// Clean up entities removed from view or destroyed
			for (auto it = m_EntityVoiceMap.begin(); it != m_EntityVoiceMap.end(); )
			{
				if (activeEntities.find(it->first) == activeEntities.end())
				{
					StopVoice(it->second, 0.05f);
					m_EntityLastPosition.erase(it->first);
					it = m_EntityVoiceMap.erase(it);
				}
				else
				{
					++it;
				}
			}

			// 3. Process AudioZoneComponent
			auto zoneView = reg.view<AudioZoneComponent, TransformComponent>();
			bool inZone = false;
			float targetReverbSend = 0.0f;
			for (auto entity : zoneView)
			{
				const auto& zone = zoneView.get<AudioZoneComponent>(entity);
				const auto& transform = zoneView.get<TransformComponent>(entity);
				if (!zone.Active) continue;

				glm::vec3 zonePos = transform.Location;
				glm::vec3 halfExtents(zone.HalfExtents[0], zone.HalfExtents[1], zone.HalfExtents[2]);
				glm::vec3 diff = glm::abs(m_ListenerPosition - zonePos);

				if (diff.x <= halfExtents.x && diff.y <= halfExtents.y && diff.z <= halfExtents.z)
				{
					inZone = true;
					targetReverbSend = zone.ReverbSendLevel;
					if (zone.SnapshotId != 0 && zone.SnapshotId != m_ActiveZoneSnapshotId)
					{
						m_ActiveZoneSnapshotId = zone.SnapshotId;
						std::string snapName = "Snapshot_" + std::to_string(zone.SnapshotId);
						float snapTrans = (m_ZoneTransitionRate > 0.0f) ? (1.0f / m_ZoneTransitionRate) : 0.3f;
						TriggerSnapshot(snapName, snapTrans);
					}
					break;
				}
			}

			if (!inZone && m_ActiveZoneSnapshotId != 0)
			{
				m_ActiveZoneSnapshotId = 0;
				float snapTrans = (m_ZoneTransitionRate > 0.0f) ? (1.0f / m_ZoneTransitionRate) : 0.3f;
				ClearSnapshot(snapTrans);
			}

			m_ActiveZoneReverbSend = targetReverbSend;
			float blendFactor = std::clamp(deltaSeconds * m_ZoneTransitionRate, 0.0f, 1.0f);
			m_CurrentZoneReverbSend += (m_ActiveZoneReverbSend - m_CurrentZoneReverbSend) * blendFactor;

			// 4. Update all active voices spatial state relative to listener
			Voice::SetListenerContext(m_ListenerForward, m_ListenerVelocity);
			m_VoicePool.UpdateSpatialAll(m_ListenerPosition, m_ListenerRight, static_cast<float>(m_SampleRate),
				m_SpatialAudioEnabled, m_DopplerScale);
		}
		else
		{
			// If no active scene, smooth reverb send towards 0 and update listener velocity if position changed
			if (deltaSeconds > 0.0001f && m_HasLastListenerPos)
			{
				m_ListenerVelocity = (m_ListenerPosition - m_LastListenerPosition) / deltaSeconds;
			}
			else
			{
				m_ListenerVelocity = glm::vec3(0.0f);
			}
			m_LastListenerPosition = m_ListenerPosition;
			m_HasLastListenerPos = true;

			float blendFactor = std::clamp(deltaSeconds * m_ZoneTransitionRate, 0.0f, 1.0f);
			m_CurrentZoneReverbSend += (m_ActiveZoneReverbSend - m_CurrentZoneReverbSend) * blendFactor;

			Voice::SetListenerContext(m_ListenerForward, m_ListenerVelocity);
			m_VoicePool.UpdateSpatialAll(m_ListenerPosition, m_ListenerRight, static_cast<float>(m_SampleRate),
				m_SpatialAudioEnabled, m_DopplerScale);
		}
		// Update beat detector with low-frequency energy (20~200Hz)
		float bassEnergy = m_FftAnalyzer.CalculateBandEnergy(20.0f, 200.0f, static_cast<float>(m_SampleRate));
		m_BeatDetector.Process(bassEnergy, deltaSeconds);
	}

	VoiceHandle AudioSystem::PostEvent(
		const std::string& eventId,
		const glm::vec3& worldPos,
		float volumeScale,
		float pitchScale,
		bool looping,
		bool allowThrottling)
	{
		return PostEvent(eventId, worldPos, {}, {}, volumeScale, pitchScale, looping, allowThrottling);
	}

	VoiceHandle AudioSystem::PostEvent(
		const std::string& eventId,
		const glm::vec3& worldPos,
		const std::unordered_map<std::string, std::string>& switchParams,
		const std::unordered_map<std::string, float>& blendParams,
		float volumeScale,
		float pitchScale,
		bool looping,
		bool allowThrottling)
	{
		// 1. Rapid-fire throttling check
		if (allowThrottling && m_RapidFireThrottlingEnabled && !looping)
		{
			auto& tracker = m_RapidFireTrackers[eventId];
			if (tracker.lastTriggerTime >= 0.0f && (m_TotalTimeSeconds - tracker.lastTriggerTime) < m_RapidFireWindowSeconds)
			{
				tracker.triggerCountInWindow++;
				if (tracker.triggerCountInWindow > m_RapidFireThreshold)
				{
					if (tracker.lastVoiceHandle != kInvalidVoiceHandle)
					{
						if (auto* activeVoice = m_VoicePool.FindVoice(tracker.lastVoiceHandle))
						{
							if (activeVoice->IsActive())
							{
								float stackMultiplier = 1.0f + 0.3f * std::log10(static_cast<float>(tracker.triggerCountInWindow));
								activeVoice->SetVolume(std::min(4.0f, activeVoice->GetAudibility() * stackMultiplier));
								return tracker.lastVoiceHandle;
							}
						}
					}
				}
			}
			else
			{
				tracker.lastTriggerTime = m_TotalTimeSeconds;
				tracker.triggerCountInWindow = 1;
			}
		}

		const SoundEvent* evt = FindSoundEvent(eventId);
		if (!evt)
		{
			// Fallback: check if eventId is directly an audio buffer path
			auto buffer = FindAudioBuffer(eventId);
			if (buffer)
			{
				VoiceHandle h = m_VoicePool.AllocateVoice(
					buffer,
					kBusSfx,
					volumeScale,
					pitchScale,
					looping,
					128,
					StealPolicy::StealOldest);
				if (h != kInvalidVoiceHandle)
				{
					if (allowThrottling && m_RapidFireThrottlingEnabled && !looping)
					{
						m_RapidFireTrackers[eventId].lastVoiceHandle = h;
					}
					if (auto* v = m_VoicePool.FindVoice(h))
					{
						if (m_PhaseJitterEnabled && !looping && buffer->GetFrameCount() > 512)
						{
							static std::mt19937 s_JitterRng(1337);
							uint32_t maxJitter = std::min(256u, buffer->GetFrameCount() / 4);
							if (maxJitter > 0)
							{
								std::uniform_int_distribution<uint32_t> dist(0, maxJitter);
								v->SetCursorFrame(static_cast<double>(dist(s_JitterRng)));
							}
						}
						if (worldPos != glm::vec3(0.0f))
						{
							v->SetSpatialParameters(
								worldPos,
								glm::vec3(0.0f, 0.0f, -1.0f),
								1.0f,
								25.0f,
								AttenuationModel::InverseSquare);
						}
					}
				}
				return h;
			}
			return kInvalidVoiceHandle;
		}

		// 2. Cooldown check
		auto& instTracker = m_EventInstanceTrackers[eventId];
		if (!m_RapidFireThrottlingEnabled && allowThrottling && evt->GetCooldownSeconds() > 0.001f && instTracker.lastTriggerTime >= 0.0f)
		{
			if ((m_TotalTimeSeconds - instTracker.lastTriggerTime) < evt->GetCooldownSeconds())
			{
				return kInvalidVoiceHandle;
			}
		}

		// 3. Clean up finished voice instances
		instTracker.activeVoices.erase(
			std::remove_if(instTracker.activeVoices.begin(), instTracker.activeVoices.end(),
				[this](VoiceHandle h) {
					auto* v = m_VoicePool.FindVoice(h);
					return !v || !v->IsActive();
				}),
			instTracker.activeVoices.end());

		// 4. MaxInstances check & StealPolicy
		if (instTracker.activeVoices.size() >= evt->GetMaxInstances())
		{
			if (evt->GetStealPolicy() == StealPolicy::StealReject)
			{
				return kInvalidVoiceHandle;
			}
			else if (evt->GetStealPolicy() == StealPolicy::StealOldest)
			{
				VoiceHandle oldest = instTracker.activeVoices.front();
				m_VoicePool.StopVoice(oldest, 0.02f);
				instTracker.activeVoices.erase(instTracker.activeVoices.begin());
			}
			else if (evt->GetStealPolicy() == StealPolicy::StealQuiet)
			{
				size_t quietestIdx = 0;
				float lowestAud = 1e9f;
				for (size_t i = 0; i < instTracker.activeVoices.size(); ++i)
				{
					if (auto* v = m_VoicePool.FindVoice(instTracker.activeVoices[i]))
					{
						if (v->GetAudibility() < lowestAud)
						{
							lowestAud = v->GetAudibility();
							quietestIdx = i;
						}
					}
				}
				m_VoicePool.StopVoice(instTracker.activeVoices[quietestIdx], 0.02f);
				instTracker.activeVoices.erase(instTracker.activeVoices.begin() + quietestIdx);
			}
		}

		// 5. Multi-track container evaluation (Layer & Blend)
		auto tracks = evt->EvaluateTracks(switchParams, blendParams);
		if (tracks.empty()) return kInvalidVoiceHandle;

		float baseVol = evt->EvaluateRandomVolume() * volumeScale;
		float basePitch = evt->EvaluateRandomPitch() * pitchScale;

		// Time dilation pitch for SFX/Ambience
		if (evt->GetBusId() == kBusSfx || evt->GetBusId() == kBusAmbience)
		{
			basePitch *= m_TimeDilationPitch;
			baseVol *= m_HdrSystem.GetCurrentCompressionGain();
		}

		VoiceHandle primaryHandle = kInvalidVoiceHandle;

		for (const auto& trk : tracks)
		{
			auto buffer = FindAudioBuffer(trk.soundAssetPath);
			if (!buffer) continue;

			float trackVol = baseVol * trk.volumeScale;

			VoiceHandle h = m_VoicePool.AllocateVoice(
				buffer,
				evt->GetBusId(),
				trackVol,
				basePitch,
				looping,
				128,
				evt->GetStealPolicy());

			if (h == kInvalidVoiceHandle) continue;

			if (primaryHandle == kInvalidVoiceHandle)
			{
				primaryHandle = h;
			}

			instTracker.activeVoices.push_back(h);

			if (allowThrottling && m_RapidFireThrottlingEnabled && !looping)
			{
				m_RapidFireTrackers[eventId].lastVoiceHandle = h;
			}

			if (auto* v = m_VoicePool.FindVoice(h))
			{
				if (m_PhaseJitterEnabled && !looping && buffer->GetFrameCount() > 512)
				{
					static std::mt19937 s_JitterRng(1337);
					uint32_t maxJitter = std::min(256u, buffer->GetFrameCount() / 4);
					if (maxJitter > 0)
					{
						std::uniform_int_distribution<uint32_t> dist(0, maxJitter);
						v->SetCursorFrame(static_cast<double>(dist(s_JitterRng)));
					}
				}

				const auto& sp = evt->GetSpatial();
				if (sp.mode == SpatialMode::Spatial2D)
				{
					glm::vec2 listener2D(m_ListenerPosition.x, m_ListenerPosition.y);
					glm::vec2 emitter2D(worldPos.x, worldPos.y);
					v->SetSpatial2DParameters(
						emitter2D,
						listener2D,
						sp.halfViewWidth > 0.0f ? sp.halfViewWidth : 10.0f,
						sp.minDistance,
						sp.maxDistance,
						sp.maxPan);
				}
				else if (sp.is3D || sp.mode == SpatialMode::Spatial3D)
				{
					v->SetSpatialParameters(
						worldPos,
						glm::vec3(0.0f, 0.0f, -1.0f),
						sp.minDistance,
						sp.maxDistance,
						sp.model,
						sp.innerAngle,
						sp.outerAngle,
						sp.outerGain);
				}
			}
		}

		instTracker.lastTriggerTime = m_TotalTimeSeconds;

		if (primaryHandle != kInvalidVoiceHandle)
		{
			auto pIt = m_PerceptionConfigs.find(eventId);
			if (pIt != m_PerceptionConfigs.end())
			{
				SoundStimulus stim;
				stim.position = worldPos;
				stim.radius = pIt->second.radius * volumeScale;
				stim.loudness = volumeScale;
				stim.tag = pIt->second.tag;
				m_PerceptionBridge.BroadcastStimulus(stim);
			}
		}

		return primaryHandle;
	}

	VoiceHandle AudioSystem::PostEvent2D(
		const std::string& eventId,
		float volumeScale,
		float pitchScale,
		bool looping,
		bool allowThrottling)
	{
		return PostEvent(eventId, glm::vec3(0.0f), volumeScale, pitchScale, looping, allowThrottling);
	}

	VoiceHandle AudioSystem::PostEvent2D(
		const std::string& eventId,
		const glm::vec2& screenPos,
		float volumeScale,
		float pitchScale,
		bool looping,
		bool allowThrottling)
	{
		return PostEvent2D(eventId, screenPos, {}, {}, volumeScale, pitchScale, looping, allowThrottling);
	}

	VoiceHandle AudioSystem::PostEvent2D(
		const std::string& eventId,
		const glm::vec2& screenPos,
		const std::unordered_map<std::string, std::string>& switchParams,
		const std::unordered_map<std::string, float>& blendParams,
		float volumeScale,
		float pitchScale,
		bool looping,
		bool allowThrottling)
	{
		VoiceHandle h = PostEvent(eventId, glm::vec3(screenPos.x, screenPos.y, 0.0f), switchParams, blendParams, volumeScale, pitchScale, looping, allowThrottling);
		if (h != kInvalidVoiceHandle)
		{
			if (auto* v = m_VoicePool.FindVoice(h))
			{
				const SoundEvent* evt = FindSoundEvent(eventId);
				float halfViewWidth = 10.0f;
				float minDist = 1.0f;
				float maxDist = 25.0f;
				float maxPan = 0.75f;
				if (evt)
				{
					const auto& sp = evt->GetSpatial();
					if (sp.halfViewWidth > 0.0f) halfViewWidth = sp.halfViewWidth;
					minDist = sp.minDistance;
					maxDist = sp.maxDistance;
					maxPan = sp.maxPan;
				}
				glm::vec2 listener2D(m_ListenerPosition.x, m_ListenerPosition.y);
				v->SetSpatial2DParameters(screenPos, listener2D, halfViewWidth, minDist, maxDist, maxPan);
			}
		}
		return h;
	}
	VoiceHandle AudioSystem::PostComboEvent(
		const std::string& eventId,
		const std::string& comboGroup,
		const glm::vec2& screenPos,
		float volumeScale)
	{
		auto& escalator = m_ComboEscalators[comboGroup];
		if (escalator.currentCombo > 0 && (m_TotalTimeSeconds - escalator.lastTriggerTime) < escalator.timeoutSeconds)
		{
			escalator.currentCombo++;
		}
		else
		{
			escalator.currentCombo = 1;
		}

		escalator.lastTriggerTime = m_TotalTimeSeconds;

		float pitchScale = std::min(
			escalator.maxPitchRatio,
			std::pow(2.0f, (static_cast<float>(escalator.currentCombo) * escalator.stepSemitones) / 12.0f));

		if (screenPos != glm::vec2(0.0f))
		{
			return PostEvent2D(eventId, screenPos, volumeScale, pitchScale, false, false);
		}
		return PostEvent2D(eventId, volumeScale, pitchScale, false, false);
	}

	const ComboEscalator* AudioSystem::GetComboEscalator(const std::string& comboGroup) const
	{
		auto it = m_ComboEscalators.find(comboGroup);
		return (it != m_ComboEscalators.end()) ? &it->second : nullptr;
	}

	void AudioSystem::ResetComboEscalator(const std::string& comboGroup)
	{
		auto it = m_ComboEscalators.find(comboGroup);
		if (it != m_ComboEscalators.end())
		{
			it->second.currentCombo = 0;
			it->second.lastTriggerTime = -100.0f;
		}
	}

	void AudioSystem::ConfigureComboEscalator(
		const std::string& comboGroup,
		float stepSemitones,
		float maxPitchRatio,
		float timeoutSeconds)
	{
		auto& escalator = m_ComboEscalators[comboGroup];
		escalator.stepSemitones = stepSemitones;
		escalator.maxPitchRatio = maxPitchRatio;
		escalator.timeoutSeconds = timeoutSeconds;
	}

	void AudioSystem::SetVoiceVolume(VoiceHandle handle, float volume)
	{
		AudioCommand cmd{};
		cmd.type = AudioCommandType::SetVoiceVolume;
		cmd.voiceHandle = handle;
		cmd.floatParam0 = volume;
		if (!m_CommandQueue.Push(cmd))
		{
			if (auto* v = m_VoicePool.FindVoice(handle)) v->SetVolume(volume);
		}
	}

	void AudioSystem::SetVoicePitch(VoiceHandle handle, float pitch)
	{
		AudioCommand cmd{};
		cmd.type = AudioCommandType::SetVoicePitch;
		cmd.voiceHandle = handle;
		cmd.floatParam0 = pitch;
		if (!m_CommandQueue.Push(cmd))
		{
			if (auto* v = m_VoicePool.FindVoice(handle)) v->SetPitch(pitch);
		}
	}

	void AudioSystem::SetVoiceVolumetricRadius(VoiceHandle handle, float radius)
	{
		AudioCommand cmd{};
		cmd.type = AudioCommandType::SetVoiceVolumetricRadius;
		cmd.voiceHandle = handle;
		cmd.floatParam0 = radius;
		if (!m_CommandQueue.Push(cmd))
		{
			if (auto* v = m_VoicePool.FindVoice(handle))
				v->SetVolumetricRadius(radius);
		}
	}

	void AudioSystem::SetVoiceVelocity(VoiceHandle handle, const glm::vec3& velocity)
	{
		AudioCommand cmd{};
		cmd.type = AudioCommandType::SetVoiceVelocity;
		cmd.voiceHandle = handle;
		cmd.vecParam = velocity;
		if (!m_CommandQueue.Push(cmd))
		{
			if (auto* v = m_VoicePool.FindVoice(handle))
				v->SetVelocity(velocity);
		}
	}

	void AudioSystem::SetVoiceOcclusion(VoiceHandle handle, float occlusion01)
	{
		AudioCommand cmd{};
		cmd.type = AudioCommandType::SetVoiceOcclusion;
		cmd.voiceHandle = handle;
		cmd.floatParam0 = occlusion01;
		if (!m_CommandQueue.Push(cmd))
		{
			if (auto* v = m_VoicePool.FindVoice(handle))
				v->SetOcclusion(occlusion01);
		}
	}

	float AudioSystem::CalculateMultiRayOcclusion(const glm::vec3& listenerPos, const glm::vec3& sourcePos) const
	{
		if (!m_OcclusionRaycastCallback) return 0.0f;
		if (!m_MultiRayOcclusionEnabled)
		{
			return std::clamp(m_OcclusionRaycastCallback(listenerPos, sourcePos), 0.0f, 1.0f);
		}

		glm::vec3 dir = sourcePos - listenerPos;
		float dist = glm::length(dir);
		glm::vec3 up(0.0f, 1.0f, 0.0f);
		glm::vec3 side(1.0f, 0.0f, 0.0f);
		if (dist > 0.001f)
		{
			glm::vec3 normDir = dir / dist;
			glm::vec3 crossSide = glm::cross(normDir, up);
			if (glm::length(crossSide) > 0.001f)
			{
				side = glm::normalize(crossSide);
			}
		}

		glm::vec3 upBias = up * m_OcclusionUpOffset;
		glm::vec3 sideBias = side * m_OcclusionSideOffset;

		float occCenter = m_OcclusionRaycastCallback(listenerPos, sourcePos);
		float occUp = m_OcclusionRaycastCallback(listenerPos + upBias, sourcePos + upBias);
		float occSide = m_OcclusionRaycastCallback(listenerPos + sideBias, sourcePos + sideBias);

		return std::clamp((occCenter + occUp + occSide) / 3.0f, 0.0f, 1.0f);
	}

	double AudioSystem::GetDspTime() const noexcept
	{
		if (m_SampleRate == 0) return 0.0;
		return static_cast<double>(m_TotalRenderedFrames.load(std::memory_order_relaxed)) / static_cast<double>(m_SampleRate);
	}

	void AudioSystem::HandlePhysicsContact(
		const glm::vec3& contactPoint,
		float normalImpulse,
		const std::string& soundEvent)
	{
		if (normalImpulse < m_PhysicsContactThreshold)
		{
			return;
		}

		float excess = normalImpulse - m_PhysicsContactThreshold;
		float norm = excess / 20.0f;
		float volume = std::clamp(0.25f + 0.75f * std::log10(1.0f + 9.0f * std::min(norm, 1.0f)) + std::max(0.0f, norm - 1.0f) * 0.2f, 0.1f, 3.0f);
		float pitch = std::clamp(0.9f + 0.15f * std::min(norm, 1.0f), 0.7f, 1.4f);

		PostEvent(soundEvent, contactPoint, volume, pitch);
	}

	void AudioSystem::StopVoice(VoiceHandle handle, float fadeSeconds)
	{
		AudioCommand cmd{};
		cmd.type = AudioCommandType::StopVoice;
		cmd.voiceHandle = handle;
		cmd.floatParam0 = fadeSeconds;
		if (!m_CommandQueue.Push(cmd))
		{
			m_VoicePool.StopVoice(handle, fadeSeconds);
		}
	}

	void AudioSystem::PauseVoice(VoiceHandle handle)
	{
		AudioCommand cmd{};
		cmd.type = AudioCommandType::PauseVoice;
		cmd.voiceHandle = handle;
		if (!m_CommandQueue.Push(cmd))
		{
			m_VoicePool.PauseVoice(handle);
		}
	}

	void AudioSystem::SetVoiceLooping(VoiceHandle handle, bool loop)
	{
		m_VoicePool.SetVoiceLooping(handle, loop);
	}

	void AudioSystem::ResumeVoice(VoiceHandle handle)
	{
		AudioCommand cmd{};
		cmd.type = AudioCommandType::ResumeVoice;
		cmd.voiceHandle = handle;
		if (!m_CommandQueue.Push(cmd))
		{
			m_VoicePool.ResumeVoice(handle);
		}
	}

	void AudioSystem::StopAll(float fadeSeconds)
	{
		AudioCommand cmd{};
		cmd.type = AudioCommandType::StopAll;
		cmd.floatParam0 = fadeSeconds;
		if (!m_CommandQueue.Push(cmd))
		{
			m_VoicePool.StopAllVoices(fadeSeconds);
		}
		m_Music.Stop(fadeSeconds);
	}

	void AudioSystem::SetBusVolume(BusId busId, float volume)
	{
		m_Mixer.SetBusVolume(busId, volume);
		AudioCommand cmd{};
		cmd.type = AudioCommandType::SetBusVolume;
		cmd.busId = busId;
		cmd.floatParam0 = volume;
		m_CommandQueue.Push(cmd);
	}

	float AudioSystem::GetBusVolume(BusId busId) const noexcept
	{
		const MixerBus* bus = m_Mixer.FindBus(busId);
		return bus ? bus->GetVolume() : 0.0f;
	}

	void AudioSystem::SetBusMute(BusId busId, bool mute)
	{
		m_Mixer.SetBusMute(busId, mute);
		AudioCommand cmd{};
		cmd.type = AudioCommandType::SetBusMute;
		cmd.busId = busId;
		cmd.flags = mute ? 1 : 0;
		m_CommandQueue.Push(cmd);
	}

	void AudioSystem::SetBusSolo(BusId busId, bool solo)
	{
		m_Mixer.SetBusSolo(busId, solo);
		AudioCommand cmd{};
		cmd.type = AudioCommandType::SetBusSolo;
		cmd.busId = busId;
		cmd.flags = solo ? 1 : 0;
		m_CommandQueue.Push(cmd);
	}

	void AudioSystem::TriggerSnapshot(const std::string& snapshotName, float transitionSeconds)
	{
		m_Mixer.TriggerSnapshot(snapshotName, transitionSeconds);
	}

	void AudioSystem::ClearSnapshot(float transitionSeconds)
	{
		m_Mixer.ClearSnapshot(transitionSeconds);
		AudioCommand cmd{};
		cmd.type = AudioCommandType::ClearSnapshot;
		cmd.floatParam0 = transitionSeconds;
		m_CommandQueue.Push(cmd);
	}

	void AudioSystem::RegisterSoundEvent(const SoundEvent& soundEvent)
	{
		std::lock_guard<std::mutex> lock(m_RegistryMutex);
		m_SoundEvents[soundEvent.GetId()] = soundEvent;
	}

	static void LogMissingAudioAssetOnce(const std::string& path)
	{
		static std::mutex mutex;
		static std::unordered_set<std::string> reported;
		std::lock_guard<std::mutex> lock(mutex);
		if (reported.insert(path).second)
		{
			WLD_CORE_WARN("[audio] audio asset not found: {0}", path);
		}
	}

	const SoundEvent* AudioSystem::FindSoundEvent(const std::string& eventId) const
	{
		std::lock_guard<std::mutex> lock(m_RegistryMutex);
		auto it = m_SoundEvents.find(eventId);
		if (it != m_SoundEvents.end())
		{
			return &it->second;
		}

		std::string normalized = eventId;
		std::replace(normalized.begin(), normalized.end(), '\\', '/');
		while (!normalized.empty() && normalized.front() == '/')
		{
			normalized.erase(normalized.begin());
		}
		if (normalized.rfind("assets/", 0) == 0)
		{
			normalized = normalized.substr(7);
		}

		std::vector<std::filesystem::path> candidates;
		auto addCandidate = [&candidates](const std::filesystem::path& value)
		{
			if (value.empty()) return;
			for (const auto& existing : candidates)
			{
				if (existing.lexically_normal() == value.lexically_normal()) return;
			}
			candidates.push_back(value);
		};
		addCandidate(std::filesystem::path(eventId));
		addCandidate(World::Paths::ProjectDir() / "assets" / normalized);
		addCandidate(World::Paths::AssetRoot() / normalized);
		addCandidate(World::Paths::ProjectDir() / normalized);
		addCandidate(World::Paths::AssetRoot() / "audio/events" / normalized);
		addCandidate(World::Paths::ProjectDir() / "assets/audio/events" / normalized);
		addCandidate(World::Paths::AssetRoot() / "audio/sfx" / normalized);

		std::vector<std::filesystem::path> expanded;
		auto hasSoundEventExtension = [](const std::string& value)
		{
			std::string lower = value;
			std::transform(lower.begin(), lower.end(), lower.begin(), ::tolower);
			return lower.size() >= 7 && lower.compare(lower.size() - 7, 7, ".wsound") == 0;
		};
		for (const auto& candidate : candidates)
		{
			expanded.push_back(candidate);
			if (!hasSoundEventExtension(candidate.string()))
			{
				expanded.push_back(candidate.string() + ".wsound");
			}
		}

		auto isAudioBufferPath = [](const std::string& value)
		{
			std::string lower = value;
			std::transform(lower.begin(), lower.end(), lower.begin(), ::tolower);
			return (lower.size() >= 4 && lower.compare(lower.size() - 4, 4, ".wav") == 0) ||
				(lower.size() >= 4 && lower.compare(lower.size() - 4, 4, ".ogg") == 0) ||
				(lower.size() >= 4 && lower.compare(lower.size() - 4, 4, ".mp3") == 0) ||
				(lower.size() >= 7 && lower.compare(lower.size() - 7, 7, ".waudio") == 0) ||
				(lower.size() >= 8 && lower.compare(lower.size() - 8, 8, ".waudioc") == 0);
		};

		std::error_code error;
		for (const auto& candidate : expanded)
		{
			if (isAudioBufferPath(candidate.string()))
			{
				continue;
			}
			if (!std::filesystem::exists(candidate, error) || std::filesystem::is_directory(candidate, error))
			{
				continue;
			}
			std::ifstream in(candidate);
			if (!in.is_open()) continue;
			std::stringstream ss;
			ss << in.rdbuf();
			SoundEvent event;
			if (!event.DeserializeYaml(ss.str())) continue;
			m_SoundEvents[eventId] = event;
			m_SoundEvents[event.GetId()] = event;
			m_SoundEvents[normalized] = event;
			m_SoundEvents[candidate.generic_string()] = event;
			return &m_SoundEvents[eventId];
		}

		LogMissingAudioAssetOnce(eventId);
		return nullptr;
	}

	std::vector<std::string> AudioSystem::GetRegisteredSoundEventIds() const
	{
		std::lock_guard<std::mutex> lock(m_RegistryMutex);
		std::vector<std::string> ids;
		ids.reserve(m_SoundEvents.size());
		for (const auto& [id, _] : m_SoundEvents)
		{
			ids.push_back(id);
		}
		std::sort(ids.begin(), ids.end());
		return ids;
	}

	void AudioSystem::RegisterAudioBuffer(const std::string& path, std::shared_ptr<AudioBuffer> buffer)
	{
		std::lock_guard<std::mutex> lock(m_RegistryMutex);
		m_AudioBuffers[path] = std::move(buffer);
	}

	std::shared_ptr<AudioBuffer> AudioSystem::FindAudioBuffer(const std::string& path) const
	{
		{
			std::lock_guard<std::mutex> lock(m_RegistryMutex);
			auto it = m_AudioBuffers.find(path);
			if (it != m_AudioBuffers.end())
			{
				return it->second;
			}
		}

		std::string normalized = path;
		std::replace(normalized.begin(), normalized.end(), '\\', '/');
		while (!normalized.empty() && normalized.front() == '/')
		{
			normalized.erase(normalized.begin());
		}
		if (normalized.rfind("assets/", 0) == 0)
		{
			normalized = normalized.substr(7);
		}

		std::vector<std::filesystem::path> candidates;
		auto addCandidate = [&candidates](const std::filesystem::path& value)
		{
			if (value.empty()) return;
			for (const auto& existing : candidates)
			{
				if (existing.lexically_normal() == value.lexically_normal()) return;
			}
			candidates.push_back(value);
		};

		std::vector<std::filesystem::path> bases = {
			World::Paths::ProjectDir() / "assets" / normalized,
			World::Paths::AssetRoot() / normalized,
			World::Paths::ProjectDir() / normalized,
			World::Paths::AssetRoot() / "audio" / normalized
		};
		bases.push_back(World::Paths::AssetRoot() / "audio/sfx" / normalized);

		auto hasAudioExtension = [](const std::string& value)
		{
			std::string lower = value;
			std::transform(lower.begin(), lower.end(), lower.begin(), ::tolower);
			return lower.size() >= 4 && (
				lower.compare(lower.size() - 4, 4, ".wav") == 0 ||
				lower.compare(lower.size() - 5, 5, ".mp3") == 0 ||
				lower.compare(lower.size() - 4, 4, ".ogg") == 0 ||
				(lower.size() >= 7 && lower.compare(lower.size() - 7, 7, ".waudio") == 0));
		};
		const char* const extensions[] = { ".wav", ".mp3", ".ogg", ".waudio" };

		addCandidate(path);
		if (!hasAudioExtension(path))
		{
			for (const char* extension : extensions)
			{
				addCandidate(path + extension);
				addCandidate(normalized + extension);
			}
		}
		for (const auto& base : bases)
		{
			addCandidate(base);
			if (!hasAudioExtension(base.string()))
			{
				for (const char* extension : extensions)
				{
					addCandidate(base.string() + extension);
				}
			}
		}

		std::error_code error;
		for (const auto& candidate : candidates)
		{
			if (!std::filesystem::exists(candidate, error) || std::filesystem::is_directory(candidate, error))
			{
				continue;
			}

			std::shared_ptr<AudioBuffer> loaded;
			char magic[4] { 0, 0, 0, 0 };
			{
				std::ifstream probe(candidate, std::ios::binary);
				if (probe.is_open())
				{
					probe.read(magic, sizeof(magic));
				}
			}
			if (std::memcmp(magic, "WAUD", 4) == 0)
			{
				loaded = AudioCooker::LoadCookedFile(candidate.string());
			}
			else
			{
				AudioBuffer decoded;
				if (AudioCooker::LoadAudioFile(candidate.string(), decoded))
				{
					loaded = std::make_shared<AudioBuffer>(std::move(decoded));
				}
				else
				{
					loaded = AudioCooker::LoadCookedFile(candidate.string());
				}
			}

			if (loaded)
			{
				std::lock_guard<std::mutex> lock(m_RegistryMutex);
				m_AudioBuffers[path] = loaded;
				m_AudioBuffers[normalized] = loaded;
				m_AudioBuffers[candidate.generic_string()] = loaded;
				return loaded;
			}
		}

		LogMissingAudioAssetOnce(path);
		return nullptr;
	}

	void AudioSystem::GetSpectrum(std::vector<float>& outBands, uint32_t bandCount)
	{
		m_FftAnalyzer.GetSpectrum(outBands, bandCount);
	}

	bool AudioSystem::IsBeatDetected() const noexcept
	{
		return m_BeatDetector.IsBeat();
	}

	void AudioSystem::ConfigureEventPerception(const std::string& eventId, float radius, const std::string& tag)
	{
		m_PerceptionConfigs[eventId] = { radius, tag };
	}

	void AudioSystem::BroadcastSoundStimulus(const SoundStimulus& stimulus)
	{
		m_PerceptionBridge.BroadcastStimulus(stimulus);
	}

	void AudioSystem::SetGlobalParameter(const std::string& name, float value)
	{
		m_RtpcManager.SetGlobalParameter(name, value);
	}

	float AudioSystem::GetGlobalParameter(const std::string& name) const
	{
		return m_RtpcManager.GetGlobalParameter(name);
	}

	void AudioSystem::SetVoiceParameter(VoiceHandle handle, const std::string& name, float value)
	{
		m_RtpcManager.SetVoiceParameter(handle, name, value);
	}

	float AudioSystem::GetVoiceParameter(VoiceHandle handle, const std::string& name) const
	{
		return m_RtpcManager.GetVoiceParameter(handle, name);
	}

	void AudioSystem::SetPaused(bool paused) noexcept
	{
		m_IsPaused = paused;
		if (paused)
		{
			m_Mixer.SetBusMute(kBusSfx, true);
			m_Mixer.SetBusMute(kBusVoice, true);
			m_Mixer.SetBusMute(kBusAmbience, true);
		}
		else
		{
			m_Mixer.SetBusMute(kBusSfx, false);
			m_Mixer.SetBusMute(kBusVoice, false);
			m_Mixer.SetBusMute(kBusAmbience, false);
		}
	}

	void AudioSystem::SetTimeDilation(float timeScale, float pitchScale) noexcept
	{
		m_TimeDilation = std::clamp(timeScale, 0.05f, 4.0f);
		m_TimeDilationPitch = (pitchScale > 0.0f) ? std::clamp(pitchScale, 0.1f, 4.0f) : m_TimeDilation;
	}

	VoiceHandle AudioSystem::PlayTileFootstep(int tileX, int tileY, const std::string& surfaceTag, const glm::vec2& worldPos)
	{
		std::unordered_map<std::string, std::string> switches;
		switches["Surface"] = surfaceTag.empty() ? "Stone" : surfaceTag;
		std::unordered_map<std::string, float> blends;
		return PostEvent2D("footstep_player", worldPos, switches, blends, 1.0f, 1.0f, false, false);
	}

	void AudioSystem::AddAudioZone2D(const AudioZone2D& zone)
	{
		m_AudioZones2D.push_back(zone);
	}

	void AudioSystem::UpdateAudioZones2D(const glm::vec2& listenerPos)
	{
		float highestPriority = -1e9f;
		const AudioZone2D* bestZone = nullptr;
		float bestWeight = 0.0f;

		for (const auto& z : m_AudioZones2D)
		{
			float dist = 0.0f;
			if (z.isBox)
			{
				glm::vec2 clamped = glm::clamp(listenerPos, z.minBounds, z.maxBounds);
				dist = glm::length(listenerPos - clamped);
			}
			else
			{
				glm::vec2 center = (z.minBounds + z.maxBounds) * 0.5f;
				float d = glm::length(listenerPos - center);
				dist = std::max(0.0f, d - z.innerRadius);
			}

			if (dist <= z.outerBlendDistance)
			{
				float weight = 1.0f - (dist / std::max(1e-4f, z.outerBlendDistance));
				if (z.priority > highestPriority)
				{
					highestPriority = z.priority;
					bestZone = &z;
					bestWeight = weight;
				}
			}
		}

		if (bestZone && bestWeight > 0.01f)
		{
			m_ActiveZoneReverbSend = bestZone->reverbSend * bestWeight;
			if (!bestZone->snapshotName.empty())
			{
				m_Mixer.TriggerSnapshot(bestZone->snapshotName, 0.5f);
			}
		}
	}

	float AudioSystem::CalculateBox2DOcclusion(const glm::vec2& listenerPos, const glm::vec2& emitterPos, bool hasWallBlocking) const noexcept
	{
		if (!hasWallBlocking) return 0.0f;
		float dist = glm::length(listenerPos - emitterPos);
		return std::clamp(0.4f + 0.1f * std::log10(std::max(1.0f, dist)), 0.3f, 0.95f);
	}

	VoiceHandle AudioSystem::TriggerSpriteFrameAudio(const std::string& soundEvent, const glm::vec2& spriteWorldPos, float volumeScale)
	{
		return PostEvent2D(soundEvent, spriteWorldPos, volumeScale, 1.0f, false, false);
	}

	VoiceHandle AudioSystem::PlayFootstep(const std::string& surface, const glm::vec3& worldPos, float volume)
	{
		float pitch = 1.0f;
		float volScale = volume;

		std::string lowerSurf = surface;
		std::transform(lowerSurf.begin(), lowerSurf.end(), lowerSurf.begin(), ::tolower);

		if (lowerSurf == "stone" || lowerSurf == "rock" || lowerSurf == "concrete")
		{
			pitch = 1.25f;
			volScale *= 1.1f;
		}
		else if (lowerSurf == "wood" || lowerSurf == "bridge")
		{
			pitch = 0.85f;
			volScale *= 1.0f;
		}
		else if (lowerSurf == "metal" || lowerSurf == "grate")
		{
			pitch = 1.45f;
			volScale *= 1.15f;
		}
		else if (lowerSurf == "water" || lowerSurf == "puddle")
		{
			pitch = 0.70f;
			volScale *= 0.9f;
		}

		return PostEvent("footstep_player", worldPos, volScale, pitch, false, false);
	}
}
