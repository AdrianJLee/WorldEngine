#include "wldpch.h"
#include "World/Audio/AudioSettings.h"
#include "World/Audio/AudioSystem.h"

#include <atomic>
#include <filesystem>

namespace World
{
	namespace
	{
		Asset::AudioSettingsData& Store()
		{
			static Asset::AudioSettingsData settings;
			return settings;
		}

		std::atomic<uint64_t>& GenerationStore()
		{
			static std::atomic<uint64_t> generation{ 0 };
			return generation;
		}

		void SyncToRuntime(const Asset::AudioSettingsData& settings)
		{
			Audio::AudioSystem& audio = Audio::AudioSystem::Get();
			if (!audio.IsInitialized())
				return;

			audio.SetBusVolume(Audio::kBusMaster, settings.MasterVolume);
			audio.SetBusVolume(Audio::kBusMusic, settings.MusicVolume);
			audio.SetBusVolume(Audio::kBusSfx, settings.SfxVolume);
			audio.SetBusVolume(Audio::kBusVoice, settings.VoiceVolume);
			audio.SetBusVolume(Audio::kBusUi, settings.UiVolume);
			audio.SetBusVolume(Audio::kBusAmbience, settings.AmbienceVolume);
			audio.SetMultiRayOcclusionEnabled(settings.MultiRayOcclusion);
			audio.SetSpatialAudioEnabled(settings.SpatialAudioEnabled);
			audio.SetDopplerScale(settings.DopplerScale);
			audio.SetMaxPhysicalVoices(settings.MaxPhysicalVoices);
		}
	}

	void AudioSettings::Apply(const Asset::ProjectManifest& manifest)
	{
		Store() = manifest.Audio;
		GenerationStore().fetch_add(1, std::memory_order_relaxed);
		SyncToRuntime(Store());
	}

	bool AudioSettings::LoadFromProject(const std::filesystem::path& workingDirectory)
	{
		std::filesystem::path manifestPath;
		if (!Asset::ProjectManifest::Locate(workingDirectory, &manifestPath))
		{
			ResetToDefaults();
			return false;
		}
		Asset::ProjectManifest manifest;
		std::string error;
		if (!Asset::ProjectManifest::Load(manifestPath, &manifest, &error))
		{
			WLD_CORE_WARN("AudioSettings: Failed to load project manifest, using defaults ({0}): {1}",
				manifestPath.string(), error);
			ResetToDefaults();
			return false;
		}
		Apply(manifest);
		return true;
	}

	void AudioSettings::Set(const Asset::AudioSettingsData& settings)
	{
		Store() = settings;
		GenerationStore().fetch_add(1, std::memory_order_relaxed);
		SyncToRuntime(Store());
	}

	const Asset::AudioSettingsData& AudioSettings::Get()
	{
		return Store();
	}

	void AudioSettings::ResetToDefaults()
	{
		Store() = Asset::AudioSettingsData {};
		GenerationStore().fetch_add(1, std::memory_order_relaxed);
		SyncToRuntime(Store());
	}

	uint64_t AudioSettings::Generation()
	{
		return GenerationStore().load(std::memory_order_relaxed);
	}
}
