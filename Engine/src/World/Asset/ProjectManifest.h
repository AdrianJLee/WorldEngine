#pragma once

#include "World/Asset/ModelImportSettings.h"
#include "World/Physics/ClothQuality.h"
#include "World/Core/Export.h"

#include <filesystem>
#include <cstddef>
#include <string>
#include <array>
#include <cmath>
#include <vector>

namespace World::Asset
{
	//
	//
	struct RenderingSettings
	{
		bool Culling = true;
		bool Shadows = true;
		// The two optional waits occupy former padding. Keep existing offsets.
		uint8_t VulkanPresentWaitMs = 0;
		uint32_t ShadowMapSize = 2048;
		uint32_t MaxDirectionalLights = 1;
		uint32_t MaxPointLights = 7;
		bool GpuTiming = false;
		bool Vsync = true;
		bool Instancing = true;
		uint8_t OpenGLPresentWaitMs = 0;
		static constexpr uint8_t MaxPresentWaitMs = 8;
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
	static_assert(sizeof(RenderingSettings) == 32);
	static_assert(offsetof(RenderingSettings, Culling) == 0);
	static_assert(offsetof(RenderingSettings, Shadows) == 1);
	static_assert(offsetof(RenderingSettings, VulkanPresentWaitMs) == 2);
	static_assert(offsetof(RenderingSettings, ShadowMapSize) == 4);
	static_assert(offsetof(RenderingSettings, MaxDirectionalLights) == 8);
	static_assert(offsetof(RenderingSettings, MaxPointLights) == 12);
	static_assert(offsetof(RenderingSettings, GpuTiming) == 16);
	static_assert(offsetof(RenderingSettings, Vsync) == 17);
	static_assert(offsetof(RenderingSettings, Instancing) == 18);
	static_assert(offsetof(RenderingSettings, OpenGLPresentWaitMs) == 19);
	static_assert(offsetof(RenderingSettings, Anisotropy) == 20);
	static_assert(offsetof(RenderingSettings, Msaa) == 24);
	static_assert(offsetof(RenderingSettings, RenderScale) == 28);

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
		ClothQualitySettings Cloth;

		bool operator==(const PhysicsSettingsData& other) const
		{
			return FixedStepHz == other.FixedStepHz &&
			       std::fabs(Gravity - other.Gravity) < 1e-4f &&
			       Multithreaded == other.Multithreaded &&
			       Cloth == other.Cloth &&
			       Channels.ChannelNames == other.Channels.ChannelNames &&
			       Channels.ChannelTypes == other.Channels.ChannelTypes &&
			       Channels.Matrix == other.Channels.Matrix &&
			       Channels.Profiles == other.Channels.Profiles;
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
		uint32_t MaxConcurrentLoads = 4;

		bool IsDefault() const
		{
			return ViewDistance == 256.0f && UnloadDistance == 320.0f
				&& TimeBudgetMs == 2.0f && AsyncIO
				&& CellSize == 64 && Plane == "HorizontalXZ"
				&& MaxConcurrentLoads == 4;
		}
		bool operator==(const StreamingSettings& other) const
		{
			return std::fabs(ViewDistance - other.ViewDistance) < 1e-4f
				&& std::fabs(UnloadDistance - other.UnloadDistance) < 1e-4f
				&& std::fabs(TimeBudgetMs - other.TimeBudgetMs) < 1e-4f
				&& AsyncIO == other.AsyncIO
				&& CellSize == other.CellSize
				&& Plane == other.Plane
				&& MaxConcurrentLoads == other.MaxConcurrentLoads;
		}
		bool operator!=(const StreamingSettings& other) const { return !(*this == other); }
	};

	struct WindowSettings
	{
		std::string Title;
		uint32_t Width = 1280;
		uint32_t Height = 720;
		bool Fullscreen = false;
		bool Resizable = true;

		bool IsDefault() const
		{
			return Title.empty() && Width == 1280 && Height == 720 && !Fullscreen && Resizable;
		}
		bool operator==(const WindowSettings& other) const
		{
			return Title == other.Title
				&& Width == other.Width
				&& Height == other.Height
				&& Fullscreen == other.Fullscreen
				&& Resizable == other.Resizable;
		}
		bool operator!=(const WindowSettings& other) const { return !(*this == other); }
	};

	struct PackagingSettings
	{
		std::string DefaultProfile = "debug";
		bool StripSourceTextures = false;
		std::string OutputDir = "build/package";

		bool IsDefault() const
		{
			return DefaultProfile == "debug" && !StripSourceTextures && OutputDir == "build/package";
		}
		bool operator==(const PackagingSettings& other) const
		{
			return DefaultProfile == other.DefaultProfile
				&& StripSourceTextures == other.StripSourceTextures
				&& OutputDir == other.OutputDir;
		}
		bool operator!=(const PackagingSettings& other) const { return !(*this == other); }
	};

	struct InputSettingsData
	{
		std::string MapPath = "input.weinput";
		float DefaultDeadZone = 0.15f;
		float MouseSensitivity = 1.0f;
		bool InvertMouseY = false;
		std::string PairingMode = "auto_claim";
		bool EnableGamepad = true;

		bool IsDefault() const
		{
			return MapPath == "input.weinput"
				&& std::fabs(DefaultDeadZone - 0.15f) < 1e-4f
				&& std::fabs(MouseSensitivity - 1.0f) < 1e-4f
				&& !InvertMouseY
				&& PairingMode == "auto_claim"
				&& EnableGamepad;
		}
		bool operator==(const InputSettingsData& other) const
		{
			return MapPath == other.MapPath
				&& std::fabs(DefaultDeadZone - other.DefaultDeadZone) < 1e-4f
				&& std::fabs(MouseSensitivity - other.MouseSensitivity) < 1e-4f
				&& InvertMouseY == other.InvertMouseY
				&& PairingMode == other.PairingMode
				&& EnableGamepad == other.EnableGamepad;
		}
		bool operator!=(const InputSettingsData& other) const { return !(*this == other); }
	};

	struct AudioSettingsData
	{
		float MasterVolume = 1.0f;
		float MusicVolume = 1.0f;
		float SfxVolume = 1.0f;
		float VoiceVolume = 1.0f;
		float UiVolume = 1.0f;
		float AmbienceVolume = 1.0f;
		bool SpatialAudioEnabled = true;
		bool MultiRayOcclusion = true;
		uint32_t MaxPhysicalVoices = 64;
		float DopplerScale = 1.0f;

		bool IsDefault() const
		{
			return std::fabs(MasterVolume - 1.0f) < 1e-4f
				&& std::fabs(MusicVolume - 1.0f) < 1e-4f
				&& std::fabs(SfxVolume - 1.0f) < 1e-4f
				&& std::fabs(VoiceVolume - 1.0f) < 1e-4f
				&& std::fabs(UiVolume - 1.0f) < 1e-4f
				&& std::fabs(AmbienceVolume - 1.0f) < 1e-4f
				&& SpatialAudioEnabled
				&& MultiRayOcclusion
				&& MaxPhysicalVoices == 64
				&& std::fabs(DopplerScale - 1.0f) < 1e-4f;
		}
		bool operator==(const AudioSettingsData& other) const
		{
			return std::fabs(MasterVolume - other.MasterVolume) < 1e-4f
				&& std::fabs(MusicVolume - other.MusicVolume) < 1e-4f
				&& std::fabs(SfxVolume - other.SfxVolume) < 1e-4f
				&& std::fabs(VoiceVolume - other.VoiceVolume) < 1e-4f
				&& std::fabs(UiVolume - other.UiVolume) < 1e-4f
				&& std::fabs(AmbienceVolume - other.AmbienceVolume) < 1e-4f
				&& SpatialAudioEnabled == other.SpatialAudioEnabled
				&& MultiRayOcclusion == other.MultiRayOcclusion
				&& MaxPhysicalVoices == other.MaxPhysicalVoices
				&& std::fabs(DopplerScale - other.DopplerScale) < 1e-4f;
		}
		bool operator!=(const AudioSettingsData& other) const { return !(*this == other); }
	};

	struct NavigationSettingsData
	{
		float DefaultAgentRadius = 0.5f;
		float DefaultAgentHeight = 2.0f;
		float MaxClimbSlopeDeg = 45.0f;
		float StepHeight = 0.45f;
		float VoxelSize = 1.0f;
		bool AutoRebuildOnLoad = false;

		bool IsDefault() const
		{
			return std::fabs(DefaultAgentRadius - 0.5f) < 1e-4f
				&& std::fabs(DefaultAgentHeight - 2.0f) < 1e-4f
				&& std::fabs(MaxClimbSlopeDeg - 45.0f) < 1e-4f
				&& std::fabs(StepHeight - 0.45f) < 1e-4f
				&& std::fabs(VoxelSize - 1.0f) < 1e-4f
				&& !AutoRebuildOnLoad;
		}
		bool operator==(const NavigationSettingsData& other) const
		{
			return std::fabs(DefaultAgentRadius - other.DefaultAgentRadius) < 1e-4f
				&& std::fabs(DefaultAgentHeight - other.DefaultAgentHeight) < 1e-4f
				&& std::fabs(MaxClimbSlopeDeg - other.MaxClimbSlopeDeg) < 1e-4f
				&& std::fabs(StepHeight - other.StepHeight) < 1e-4f
				&& std::fabs(VoxelSize - other.VoxelSize) < 1e-4f
				&& AutoRebuildOnLoad == other.AutoRebuildOnLoad;
		}
		bool operator!=(const NavigationSettingsData& other) const { return !(*this == other); }
	};

	struct ScriptingSettingsData
	{
		bool HotReloadEnabled = true;
		uint32_t HotReloadPollIntervalMs = 50;
		uint64_t SandboxInstructionLimit = 0;
		uint64_t SandboxTimeLimitMs = 0;
		bool GenerateLuaStubsOnStart = true;

		bool IsDefault() const
		{
			return HotReloadEnabled
				&& HotReloadPollIntervalMs == 50
				&& SandboxInstructionLimit == 0
				&& SandboxTimeLimitMs == 0
				&& GenerateLuaStubsOnStart;
		}
		bool operator==(const ScriptingSettingsData& other) const
		{
			return HotReloadEnabled == other.HotReloadEnabled
				&& HotReloadPollIntervalMs == other.HotReloadPollIntervalMs
				&& SandboxInstructionLimit == other.SandboxInstructionLimit
				&& SandboxTimeLimitMs == other.SandboxTimeLimitMs
				&& GenerateLuaStubsOnStart == other.GenerateLuaStubsOnStart;
		}
		bool operator!=(const ScriptingSettingsData& other) const { return !(*this == other); }
	};

	struct LocalizationSettingsData
	{
		std::string DefaultLocale = "en";
		std::string FallbackLocale = "en";
		std::vector<std::string> SupportedLocales;

		bool IsDefault() const
		{
			return DefaultLocale == "en"
				&& FallbackLocale == "en"
				&& SupportedLocales.empty();
		}
		bool operator==(const LocalizationSettingsData& other) const
		{
			return DefaultLocale == other.DefaultLocale
				&& FallbackLocale == other.FallbackLocale
				&& SupportedLocales == other.SupportedLocales;
		}
		bool operator!=(const LocalizationSettingsData& other) const { return !(*this == other); }
	};

	class WLD_API ProjectManifest
	{
	public:
		std::string Id;
		std::string Version = "1.0.0";
		std::string DisplayName;
		std::filesystem::path ContentRoot = "assets";
		std::string StartScene;
		// Empty preserves legacy startup. "script" delegates to the game, otherwise content-relative.
		std::string UiEntry;
		std::string Renderer = "opengl";   // opengl | vulkan
		std::vector<std::string> Packages;
		RenderingSettings Rendering;
		PhysicsSettingsData Physics;
		ModelImportSettings ImportDefaults;
		PluginPackageSettings Plugins;
		StreamingSettings Streaming;
		WindowSettings Window;
		PackagingSettings Packaging;
		InputSettingsData Input;
		AudioSettingsData Audio;
		NavigationSettingsData Navigation;
		ScriptingSettingsData Scripting;
		LocalizationSettingsData Localization;

		static bool Load(const std::filesystem::path& path, ProjectManifest* out, std::string* error);
		static bool Save(const std::filesystem::path& path, const ProjectManifest& manifest, std::string* error);
		// The expected bytes must be the revision used to prepare the edit.
		// Empty means create only. An existing empty file is never overwritten.
		static bool SaveIfUnchanged(const std::filesystem::path& path, const ProjectManifest& manifest,
			const std::string& expectedBytes, std::string* error);

		std::filesystem::path ResolveContentRoot(const std::filesystem::path& manifestPath) const;
		static bool Locate(const std::filesystem::path& workingDirectory, std::filesystem::path* manifestPath);
	};
}
