#include "wldpch.h"
#include "World/Physics/PhysicsSettings.h"

#include <atomic>
#include <filesystem>

namespace World
{
	namespace
	{
		Asset::PhysicsSettingsData& Store()
		{
			static Asset::PhysicsSettingsData settings;
			return settings;
		}

		std::atomic<uint64_t>& GenerationStore()
		{
			static std::atomic<uint64_t> generation{ 0 };
			return generation;
		}
	}

	void PhysicsSettings::Apply(const Asset::ProjectManifest& manifest)
	{
		Store() = manifest.Physics;
		GenerationStore().fetch_add(1, std::memory_order_relaxed);
	}

	void PhysicsSettings::Set(const Asset::PhysicsSettingsData& settings)
	{
		Store() = settings;
		GenerationStore().fetch_add(1, std::memory_order_relaxed);
	}

	const Asset::PhysicsSettingsData& PhysicsSettings::Get()
	{
		return Store();
	}

	void PhysicsSettings::ResetToDefaults()
	{
		Store() = Asset::PhysicsSettingsData {};
		GenerationStore().fetch_add(1, std::memory_order_relaxed);
	}

	uint64_t PhysicsSettings::Generation()
	{
		return GenerationStore().load(std::memory_order_relaxed);
	}

	bool PhysicsSettings::LoadFromProject(const std::filesystem::path& workingDirectory)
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
			WLD_CORE_WARN("PhysicsSettings: Failed to load project manifest, using defaults ({0}): {1}", manifestPath.string(), error);
			ResetToDefaults();
			return false;
		}
		Apply(manifest);
		return true;
	}

	const Asset::CollisionChannelConfig& PhysicsSettings::GetChannels()
	{
		return Store().Channels;
	}

	Asset::CollisionChannelConfig& PhysicsSettings::MutableChannels()
	{
		return Store().Channels;
	}

	std::string_view PhysicsSettings::GetChannelName(uint8_t index)
	{
		return Store().Channels.GetChannelName(index);
	}

	bool PhysicsSettings::SetChannelName(uint8_t index, std::string_view name)
	{
		const bool updated = Store().Channels.SetChannelName(index, name);
		if (updated)
			GenerationStore().fetch_add(1, std::memory_order_relaxed);
		return updated;
	}

	bool PhysicsSettings::GetChannelCollision(uint8_t channelA, uint8_t channelB)
	{
		return Store().Channels.GetCollision(channelA, channelB);
	}

	void PhysicsSettings::SetChannelCollision(uint8_t channelA, uint8_t channelB, bool collide)
	{
		Store().Channels.SetCollision(channelA, channelB, collide);
		GenerationStore().fetch_add(1, std::memory_order_relaxed);
	}

	uint32_t PhysicsSettings::GetMaskForChannel(uint8_t channel)
	{
		return Store().Channels.GetMask(channel);
	}

	int PhysicsSettings::FindChannelIndex(std::string_view name)
	{
		return Store().Channels.FindChannelIndex(name);
	}

	uint64_t PhysicsSettings::GetMask64ForChannel(uint8_t channel)
	{
		return Store().Channels.GetMask64(channel);
	}

	Asset::CollisionResponse PhysicsSettings::GetCollisionResponse(uint8_t channelA, uint8_t channelB)
	{
		return Store().Channels.GetCollisionResponse(channelA, channelB);
	}

	void PhysicsSettings::SetCollisionResponse(uint8_t channelA, uint8_t channelB, Asset::CollisionResponse response)
	{
		Store().Channels.SetCollisionResponse(channelA, channelB, response);
		GenerationStore().fetch_add(1, std::memory_order_relaxed);
	}

	Asset::CollisionResponse PhysicsSettings::EvaluateInteraction(uint8_t channelA, uint8_t channelB)
	{
		return Store().Channels.EvaluateInteraction(channelA, channelB);
	}

	const Asset::CollisionProfile* PhysicsSettings::FindProfile(std::string_view name)
	{
		return Store().Channels.FindProfile(name);
	}
}
