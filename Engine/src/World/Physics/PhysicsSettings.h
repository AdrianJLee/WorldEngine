#pragma once

#include "World/Asset/ProjectManifest.h"
#include "World/Core/Export.h"

namespace World
{
	class WLD_API PhysicsSettings
	{
	public:
		static void Apply(const Asset::ProjectManifest& manifest);
		static void Set(const Asset::PhysicsSettingsData& settings);
		static const Asset::PhysicsSettingsData& Get();
		static void ResetToDefaults();
		static uint64_t Generation();

		static const Asset::CollisionChannelConfig& GetChannels();
		static Asset::CollisionChannelConfig& MutableChannels();
		static std::string_view GetChannelName(uint8_t index);
		static bool SetChannelName(uint8_t index, std::string_view name);
		static bool GetChannelCollision(uint8_t channelA, uint8_t channelB);
		static void SetChannelCollision(uint8_t channelA, uint8_t channelB, bool collide);
		static uint32_t GetMaskForChannel(uint8_t channel);
		static uint64_t GetMask64ForChannel(uint8_t channel);
		static int FindChannelIndex(std::string_view name);

		static Asset::CollisionResponse GetCollisionResponse(uint8_t channelA, uint8_t channelB);
		static void SetCollisionResponse(uint8_t channelA, uint8_t channelB, Asset::CollisionResponse response);
		static Asset::CollisionResponse EvaluateInteraction(uint8_t channelA, uint8_t channelB);
		static const Asset::CollisionProfile* FindProfile(std::string_view name);
		static bool LoadFromProject(const std::filesystem::path& workingDirectory);
	};
}
