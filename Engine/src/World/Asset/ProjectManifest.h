#pragma once

#include "World/Asset/ModelImportSettings.h"
#include "World/Core/Export.h"

#include <filesystem>
#include <string>
#include <array>
#include <vector>

namespace World::Asset
{
	//
	//
	struct RenderingSettings
	{
		bool Culling = true;
		bool Shadows = true;
		uint32_t ShadowMapSize = 2048;
		uint32_t MaxDirectionalLights = 1;
		uint32_t MaxPointLights = 7;
		bool GpuTiming = false;
		bool Vsync = true;
		bool Instancing = true;
		uint32_t Anisotropy = 1;
		uint32_t Msaa = 1;
		static constexpr bool IsValidMsaa(uint32_t samples)
		{
			return samples == 1 || samples == 2 || samples == 4 || samples == 8;
		}
		float RenderScale = 1.0f;
		static constexpr float MinRenderScale = 0.25f;
		static constexpr float MaxRenderScale = 2.0f;
	};

	enum class CollisionResponse : uint8_t
	{
		Ignore  = 0,
		Overlap = 1,
		Block   = 2
	};

	enum class CollisionChannelType : uint8_t
	{
		Object = 0,
		Trace  = 1
	};

	struct WLD_API CollisionResponseContainer
	{
		uint64_t Low = 0;
		uint64_t High = 0;

		CollisionResponseContainer() = default;
		explicit CollisionResponseContainer(CollisionResponse defaultResponse);

		CollisionResponse GetResponse(uint8_t channel) const;
		void SetResponse(uint8_t channel, CollisionResponse response);
		void SetAll(CollisionResponse response);

		bool operator==(const CollisionResponseContainer& other) const
		{
			return Low == other.Low && High == other.High;
		}
		bool operator!=(const CollisionResponseContainer& other) const { return !(*this == other); }

		static CollisionResponse Combine(CollisionResponse a, CollisionResponse b)
		{
			return static_cast<CollisionResponse>(std::min(static_cast<uint8_t>(a), static_cast<uint8_t>(b)));
		}
	};

	struct WLD_API CollisionProfile
	{
		std::string Name;
		uint8_t ObjectType = 0;
		CollisionResponseContainer Responses;

		bool operator==(const CollisionProfile& other) const
		{
			return Name == other.Name && ObjectType == other.ObjectType && Responses == other.Responses;
		}
		bool operator!=(const CollisionProfile& other) const { return !(*this == other); }
	};

	struct WLD_API CollisionChannelConfig
	{
		static constexpr size_t kMaxChannels = 64;
		static constexpr size_t kTraceChannelStart = 48;

		std::array<std::string, kMaxChannels> ChannelNames {};
		std::array<CollisionChannelType, kMaxChannels> ChannelTypes {};
		std::array<CollisionResponseContainer, kMaxChannels> Matrix {};
		std::vector<CollisionProfile> Profiles;

		CollisionChannelConfig();
		static CollisionChannelConfig Default();
		bool IsDefault() const;

		bool SetChannelName(uint8_t index, std::string_view name);
		std::string_view GetChannelName(uint8_t index) const;

		bool SetChannelType(uint8_t index, CollisionChannelType type);
		CollisionChannelType GetChannelType(uint8_t index) const;

		void SetCollisionResponse(uint8_t channelA, uint8_t channelB, CollisionResponse response);
		CollisionResponse GetCollisionResponse(uint8_t channelA, uint8_t channelB) const;
		CollisionResponse EvaluateInteraction(uint8_t channelA, uint8_t channelB) const;

		void SetCollision(uint8_t channelA, uint8_t channelB, bool collide);
		bool GetCollision(uint8_t channelA, uint8_t channelB) const;
		uint32_t GetMask(uint8_t channel) const;
		uint64_t GetMask64(uint8_t channel) const;

		int FindChannelIndex(std::string_view name) const;
		const CollisionProfile* FindProfile(std::string_view name) const;
	};

	struct WLD_API PhysicsSettingsData
	{
		uint32_t FixedStepHz = 60;
		float Gravity = -9.81f;
		bool Multithreaded = false;
		CollisionChannelConfig Channels;

		bool operator==(const PhysicsSettingsData& other) const
		{
			return FixedStepHz == other.FixedStepHz &&
			       std::fabs(Gravity - other.Gravity) < 1e-4f &&
			       Multithreaded == other.Multithreaded &&
			       Channels.ChannelNames == other.Channels.ChannelNames &&
			       Channels.Matrix == other.Channels.Matrix;
		}
		bool operator!=(const PhysicsSettingsData& other) const { return !(*this == other); }
	};

	//
	struct PluginPackageSettings
	{
		std::vector<std::string> Enabled;
		std::vector<std::string> TolerateMissing;
		std::vector<std::string> Shipped;

		bool IsDefault() const
		{
			return Enabled.empty() && TolerateMissing.empty() && Shipped.empty();
		}
	};

	//
	struct StreamingSettings
	{
		float ViewDistance = 256.0f;
		float UnloadDistance = 320.0f;
		float TimeBudgetMs = 2.0f;
		bool AsyncIO = true;

		uint32_t CellSize = 64;
		std::string Plane = "HorizontalXZ";

		bool IsDefault() const
		{
			return ViewDistance == 256.0f && UnloadDistance == 320.0f
				&& TimeBudgetMs == 2.0f && AsyncIO
				&& CellSize == 64 && Plane == "HorizontalXZ";
		}
	};

	class WLD_API ProjectManifest
	{
	public:
		std::string Id;
		std::string Version = "1.0.0";
		std::filesystem::path ContentRoot = "assets";
		std::string StartScene;
		std::string Renderer = "opengl";   // opengl | vulkan
		std::vector<std::string> Packages;
		RenderingSettings Rendering;
		PhysicsSettingsData Physics;
		ModelImportSettings ImportDefaults;
		PluginPackageSettings Plugins;
		StreamingSettings Streaming;

		static bool Load(const std::filesystem::path& path, ProjectManifest* out, std::string* error);
		static bool Save(const std::filesystem::path& path, const ProjectManifest& manifest, std::string* error);

		std::filesystem::path ResolveContentRoot(const std::filesystem::path& manifestPath) const;
		static bool Locate(const std::filesystem::path& workingDirectory, std::filesystem::path* manifestPath);
	};
}
