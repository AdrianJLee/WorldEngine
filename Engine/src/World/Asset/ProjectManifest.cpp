#include "wldpch.h"
#include "World/Asset/ProjectManifest.h"
#include "World/Core/UUID.h"
#ifdef _WIN32
#include <Windows.h>
#elif defined(__linux__)
#include <fcntl.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif
#include "World/UI/UiEntryResolver.h"
#include "World/Utils/Paths.h"

#include <yaml-cpp/yaml.h>

#include <charconv>
#include <fstream>
#include <sstream>
#include <string_view>
#include <unordered_set>

namespace World::Asset
{
	CollisionResponseContainer::CollisionResponseContainer(CollisionResponse defaultResponse)
	{
		SetAll(defaultResponse);
	}

	CollisionResponse CollisionResponseContainer::GetResponse(uint8_t channel) const
	{
		if (channel >= 64) return CollisionResponse::Ignore;
		if (channel < 32)
		{
			uint64_t val = (Low >> (channel * 2)) & 0x3ull;
			return static_cast<CollisionResponse>(val);
		}
		else
		{
			uint8_t ch = channel - 32;
			uint64_t val = (High >> (ch * 2)) & 0x3ull;
			return static_cast<CollisionResponse>(val);
		}
	}

	void CollisionResponseContainer::SetResponse(uint8_t channel, CollisionResponse response)
	{
		if (channel >= 64) return;
		uint64_t respVal = static_cast<uint64_t>(response) & 0x3ull;
		if (channel < 32)
		{
			uint64_t shift = channel * 2;
			Low &= ~(0x3ull << shift);
			Low |= (respVal << shift);
		}
		else
		{
			uint64_t shift = (channel - 32) * 2;
			High &= ~(0x3ull << shift);
			High |= (respVal << shift);
		}
	}

	void CollisionResponseContainer::SetAll(CollisionResponse response)
	{
		uint64_t respVal = static_cast<uint64_t>(response) & 0x3ull;
		uint64_t pattern = 0;
		for (size_t i = 0; i < 32; ++i)
		{
			pattern |= (respVal << (i * 2));
		}
		Low = pattern;
		High = pattern;
	}

	CollisionChannelConfig::CollisionChannelConfig()
	{
		ChannelNames[0] = "Default";      ChannelTypes[0] = CollisionChannelType::Object;
		ChannelNames[1] = "Static";       ChannelTypes[1] = CollisionChannelType::Object;
		ChannelNames[2] = "Pawn";         ChannelTypes[2] = CollisionChannelType::Object;
		ChannelNames[3] = "Dynamic";      ChannelTypes[3] = CollisionChannelType::Object;
		ChannelNames[4] = "TriggerZone";  ChannelTypes[4] = CollisionChannelType::Object;
		ChannelNames[5] = "Water";        ChannelTypes[5] = CollisionChannelType::Object;
		ChannelNames[6] = "Destructible"; ChannelTypes[6] = CollisionChannelType::Object;
		ChannelNames[7] = "Vehicle";      ChannelTypes[7] = CollisionChannelType::Object;
		ChannelNames[8] = "Ragdoll";      ChannelTypes[8] = CollisionChannelType::Object;
		ChannelNames[9] = "Foliage";      ChannelTypes[9] = CollisionChannelType::Object;
		ChannelNames[10] = "Debris";      ChannelTypes[10] = CollisionChannelType::Object;
		ChannelNames[11] = "Shield";      ChannelTypes[11] = CollisionChannelType::Object;

		ChannelNames[48] = "Visibility";      ChannelTypes[48] = CollisionChannelType::Trace;
		ChannelNames[49] = "Camera";          ChannelTypes[49] = CollisionChannelType::Trace;
		ChannelNames[50] = "WeaponBullet";    ChannelTypes[50] = CollisionChannelType::Trace;
		ChannelNames[51] = "WeaponLaser";     ChannelTypes[51] = CollisionChannelType::Trace;
		ChannelNames[52] = "Interact";        ChannelTypes[52] = CollisionChannelType::Trace;
		ChannelNames[53] = "AiSight";         ChannelTypes[53] = CollisionChannelType::Trace;
		ChannelNames[54] = "AudioOcclusion";  ChannelTypes[54] = CollisionChannelType::Trace;
		ChannelNames[55] = "GroundSnap";      ChannelTypes[55] = CollisionChannelType::Trace;

		for (size_t i = 0; i < kMaxChannels; ++i)
		{
			Matrix[i].SetAll(CollisionResponse::Block);
		}

		SetCollisionResponse(4, 1, CollisionResponse::Ignore);
		SetCollisionResponse(4, 2, CollisionResponse::Overlap);
		SetCollisionResponse(4, 7, CollisionResponse::Overlap);

		SetCollisionResponse(9, 2, CollisionResponse::Overlap);

		SetCollisionResponse(5, 2, CollisionResponse::Overlap);
		SetCollisionResponse(5, 7, CollisionResponse::Overlap);

		SetCollisionResponse(10, 2, CollisionResponse::Ignore);

		SetCollisionResponse(48, 4, CollisionResponse::Ignore);
		SetCollisionResponse(48, 5, CollisionResponse::Ignore);
		SetCollisionResponse(48, 9, CollisionResponse::Ignore);
		SetCollisionResponse(48, 10, CollisionResponse::Ignore);

		SetCollisionResponse(49, 2, CollisionResponse::Ignore);
		SetCollisionResponse(49, 7, CollisionResponse::Ignore);
		SetCollisionResponse(49, 4, CollisionResponse::Ignore);
		SetCollisionResponse(49, 5, CollisionResponse::Ignore);
		SetCollisionResponse(49, 9, CollisionResponse::Ignore);
		SetCollisionResponse(49, 10, CollisionResponse::Ignore);

		SetCollisionResponse(50, 4, CollisionResponse::Ignore);
		SetCollisionResponse(50, 5, CollisionResponse::Ignore);
		SetCollisionResponse(50, 10, CollisionResponse::Ignore);

		CollisionProfile blockAll;
		blockAll.Name = "BlockAll";
		blockAll.ObjectType = 0;
		blockAll.Responses.SetAll(CollisionResponse::Block);
		Profiles.push_back(blockAll);

		CollisionProfile overlapAll;
		overlapAll.Name = "OverlapAll";
		overlapAll.ObjectType = 0;
		overlapAll.Responses.SetAll(CollisionResponse::Overlap);
		Profiles.push_back(overlapAll);

		CollisionProfile pawnProfile;
		pawnProfile.Name = "Pawn";
		pawnProfile.ObjectType = 2; // Pawn
		pawnProfile.Responses.SetAll(CollisionResponse::Block);
		pawnProfile.Responses.SetResponse(4, CollisionResponse::Overlap); // TriggerZone
		pawnProfile.Responses.SetResponse(9, CollisionResponse::Overlap); // Foliage
		pawnProfile.Responses.SetResponse(49, CollisionResponse::Ignore); // Camera
		Profiles.push_back(pawnProfile);

		CollisionProfile glass;
		glass.Name = "Glass";
		glass.ObjectType = 1; // Static
		glass.Responses.SetAll(CollisionResponse::Block);
		glass.Responses.SetResponse(48, CollisionResponse::Ignore);
		glass.Responses.SetResponse(49, CollisionResponse::Ignore);
		Profiles.push_back(glass);

		CollisionProfile invisibleWall;
		invisibleWall.Name = "InvisibleWall";
		invisibleWall.ObjectType = 1; // Static
		invisibleWall.Responses.SetAll(CollisionResponse::Ignore);
		invisibleWall.Responses.SetResponse(2, CollisionResponse::Block);
		invisibleWall.Responses.SetResponse(7, CollisionResponse::Block);
		Profiles.push_back(invisibleWall);

		CollisionProfile triggerOnly;
		triggerOnly.Name = "TriggerOnly";
		triggerOnly.ObjectType = 4; // TriggerZone
		triggerOnly.Responses.SetAll(CollisionResponse::Ignore);
		triggerOnly.Responses.SetResponse(2, CollisionResponse::Overlap); // Pawn Overlap
		triggerOnly.Responses.SetResponse(7, CollisionResponse::Overlap); // Vehicle Overlap
		Profiles.push_back(triggerOnly);

		CollisionProfile noCollision;
		noCollision.Name = "NoCollision";
		noCollision.ObjectType = 0;
		noCollision.Responses.SetAll(CollisionResponse::Ignore);
		Profiles.push_back(noCollision);
	}

	CollisionChannelConfig CollisionChannelConfig::Default()
	{
		return CollisionChannelConfig();
	}

	bool CollisionChannelConfig::IsDefault() const
	{
		const CollisionChannelConfig def = Default();
		return ChannelNames == def.ChannelNames && ChannelTypes == def.ChannelTypes &&
		       Matrix == def.Matrix && Profiles == def.Profiles;
	}

	bool CollisionChannelConfig::SetChannelName(uint8_t index, std::string_view name)
	{
		if (index >= kMaxChannels) return false;
		ChannelNames[index] = std::string(name);
		return true;
	}

	std::string_view CollisionChannelConfig::GetChannelName(uint8_t index) const
	{
		if (index >= kMaxChannels) return "";
		return ChannelNames[index];
	}

	bool CollisionChannelConfig::SetChannelType(uint8_t index, CollisionChannelType type)
	{
		if (index >= kMaxChannels) return false;
		ChannelTypes[index] = type;
		return true;
	}

	CollisionChannelType CollisionChannelConfig::GetChannelType(uint8_t index) const
	{
		if (index >= kMaxChannels) return CollisionChannelType::Object;
		return ChannelTypes[index];
	}

	void CollisionChannelConfig::SetCollisionResponse(uint8_t channelA, uint8_t channelB, CollisionResponse response)
	{
		if (channelA >= kMaxChannels || channelB >= kMaxChannels) return;
		Matrix[channelA].SetResponse(channelB, response);
		Matrix[channelB].SetResponse(channelA, response);
	}

	CollisionResponse CollisionChannelConfig::GetCollisionResponse(uint8_t channelA, uint8_t channelB) const
	{
		if (channelA >= kMaxChannels || channelB >= kMaxChannels) return CollisionResponse::Ignore;
		return Matrix[channelA].GetResponse(channelB);
	}

	CollisionResponse CollisionChannelConfig::EvaluateInteraction(uint8_t channelA, uint8_t channelB) const
	{
		if (channelA >= kMaxChannels || channelB >= kMaxChannels) return CollisionResponse::Ignore;
		CollisionResponse a_to_b = Matrix[channelA].GetResponse(channelB);
		CollisionResponse b_to_a = Matrix[channelB].GetResponse(channelA);
		return CollisionResponseContainer::Combine(a_to_b, b_to_a);
	}

	void CollisionChannelConfig::SetCollision(uint8_t channelA, uint8_t channelB, bool collide)
	{
		SetCollisionResponse(channelA, channelB, collide ? CollisionResponse::Block : CollisionResponse::Ignore);
	}

	bool CollisionChannelConfig::GetCollision(uint8_t channelA, uint8_t channelB) const
	{
		return EvaluateInteraction(channelA, channelB) == CollisionResponse::Block;
	}

	uint32_t CollisionChannelConfig::GetMask(uint8_t channel) const
	{
		return static_cast<uint32_t>(GetMask64(channel) & 0xFFFFFFFFull);
	}

	uint64_t CollisionChannelConfig::GetMask64(uint8_t channel) const
	{
		if (channel >= kMaxChannels) return 0xFFFFFFFFFFFFFFFFull;
		uint64_t mask = 0;
		for (size_t i = 0; i < kMaxChannels; ++i)
		{
			if (EvaluateInteraction(channel, static_cast<uint8_t>(i)) == CollisionResponse::Block)
			{
				mask |= (1ull << i);
			}
		}
		return mask;
	}

	int CollisionChannelConfig::FindChannelIndex(std::string_view name) const
	{
		if (name.empty()) return -1;
		for (size_t i = 0; i < kMaxChannels; ++i)
		{
			if (ChannelNames[i] == name)
				return static_cast<int>(i);
		}
		return -1;
	}

	const CollisionProfile* CollisionChannelConfig::FindProfile(std::string_view name) const
	{
		if (name.empty()) return nullptr;
		for (const auto& profile : Profiles)
		{
			if (profile.Name == name)
				return &profile;
		}
		return nullptr;
	}

	namespace
	{
		bool ValidateRelativePath(const std::string& raw, std::string* normalized, std::string* error)
		{
			if (raw.empty())
			{
				if (error) *error = "path must not be empty";
				return false;
			}
			if (raw.find('\\') != std::string::npos)
			{
				if (error) *error = "path must use '/' separators: " + raw;
				return false;
			}
			const std::filesystem::path path(raw);
			if (path.is_absolute() || path.has_root_name())
			{
				if (error) *error = "path must be relative: " + raw;
				return false;
			}
			for (const auto& part : path)
				if (part == "..")
				{
					if (error) *error = "path must not contain '..': " + raw;
					return false;
				}
			std::string cleaned;
			for (const auto& part : path)
			{
				if (!cleaned.empty() && cleaned.back() != '/')
					cleaned += '/';
				cleaned += part.string();
			}
			if (normalized)
				*normalized = cleaned.empty() ? raw : cleaned;
			return true;
		}

		bool ValidateManifest(ProjectManifest& manifest, std::string* error)
		{
			if (manifest.Id.empty())
			{
				if (error) *error = "manifest 'id' must not be empty";
				return false;
			}
			if (manifest.Version.empty())
			{
				if (error) *error = "manifest 'version' must not be empty";
				return false;
			}
			std::string contentRoot;
			if (!ValidateRelativePath(manifest.ContentRoot.generic_string(), &contentRoot, error))
				return false;
			manifest.ContentRoot = contentRoot;
			if (manifest.StartScene.empty() ||
				!ValidateRelativePath(manifest.StartScene, &manifest.StartScene, error))
				return false;
			const auto entry = UI::ResolveUiEntry(manifest.UiEntry, {});
			if (entry.Mode == UI::UiEntryMode::Invalid)
			{
				if (error) *error = entry.Error;
				return false;
			}
			if (entry.Mode == UI::UiEntryMode::Document)
				manifest.UiEntry = entry.Target;
			if (manifest.Renderer != "opengl" && manifest.Renderer != "vulkan")
			{
				if (error) *error = "renderer must be 'opengl' or 'vulkan': " + manifest.Renderer;
				return false;
			}
			const RenderingSettings& rendering = manifest.Rendering;
			if (rendering.OpenGLPresentWaitMs > RenderingSettings::MaxPresentWaitMs)
			{
				if (error) *error = "rendering.opengl_present_wait_ms must be in [0, 8]";
				return false;
			}
			if (rendering.VulkanPresentWaitMs > RenderingSettings::MaxPresentWaitMs)
			{
				if (error) *error = "rendering.vulkan_present_wait_ms must be in [0, 8]";
				return false;
			}
			const uint32_t shadowSize = rendering.ShadowMapSize;
			if (shadowSize < 256 || shadowSize > 4096 || (shadowSize & (shadowSize - 1)) != 0)
			{
				if (error) *error = "rendering.shadow_map_size must be a power of two in [256, 4096]: "
					+ std::to_string(shadowSize);
				return false;
			}
			if (rendering.MaxDirectionalLights < 1 || rendering.MaxDirectionalLights > 2)
			{
				if (error) *error = "rendering.max_directional_lights must be in [1, 2]: "
					+ std::to_string(rendering.MaxDirectionalLights);
				return false;
			}
			if (rendering.MaxPointLights > 7)
			{
				if (error) *error = "rendering.max_point_lights must be in [0, 7]: "
					+ std::to_string(rendering.MaxPointLights);
				return false;
			}
			if (rendering.MaxDirectionalLights + rendering.MaxPointLights > 8)
			{
				if (error) *error = "rendering light limits exceed the 8-light UBO capacity";
				return false;
			}
			if (rendering.Anisotropy < 1 || rendering.Anisotropy > 16)
			{
				if (error) *error = "rendering.anisotropy must be in [1, 16]: "
					+ std::to_string(rendering.Anisotropy);
				return false;
			}
			if (!RenderingSettings::IsValidMsaa(rendering.Msaa))
			{
				if (error) *error = "rendering.msaa must be 1, 2, 4 or 8: "
					+ std::to_string(rendering.Msaa);
				return false;
			}
			if (!std::isfinite(rendering.RenderScale) ||
				rendering.RenderScale < RenderingSettings::MinRenderScale ||
				rendering.RenderScale > RenderingSettings::MaxRenderScale)
			{
				if (error) *error = "rendering.render_scale must be in [0.25, 2.0]: "
					+ std::to_string(rendering.RenderScale);
				return false;
			}
			if (manifest.Physics.FixedStepHz < 1 || manifest.Physics.FixedStepHz > 240)
			{
				if (error) *error = "physics.fixed_step_hz must be in [1, 240]: "
					+ std::to_string(manifest.Physics.FixedStepHz);
				return false;
			}
			if (!std::isfinite(manifest.Physics.Gravity))
			{
				if (error) *error = "physics.gravity must be a finite number";
				return false;
			}
			std::unordered_set<std::string> profileNames;
			for (const auto& profile : manifest.Physics.Channels.Profiles)
			{
				if (profile.Name.empty() || !profileNames.insert(profile.Name).second ||
					profile.ObjectType >= CollisionChannelConfig::kMaxChannels)
				{
					if (error) *error = "invalid or duplicate physics.collision_profiles entry: " + profile.Name;
					return false;
				}
				for (uint8_t channel = 0; channel < CollisionChannelConfig::kMaxChannels; ++channel)
					if (profile.Responses.GetResponse(channel) > CollisionResponse::Block)
					{
						if (error) *error = "invalid collision profile response: " + profile.Name;
						return false;
					}
			}
			const auto& cloth = manifest.Physics.Cloth;
			if (cloth.Mode > ClothQualityMode::Budget)
			{
				if (error) *error = "physics.cloth_quality must be adaptive, full or budget";
				return false;
			}
			if (!std::isfinite(cloth.BudgetMs) || cloth.BudgetMs < .5f || cloth.BudgetMs > 16.f)
			{
				if (error) *error = "physics.cloth_budget_ms must be in [0.5, 16]";
				return false;
			}
			if (!std::isfinite(manifest.ImportDefaults.Scale) || manifest.ImportDefaults.Scale <= 0.0f)
			{
				if (error) *error = "imports.scale must be a positive finite number: "
					+ std::to_string(manifest.ImportDefaults.Scale);
				return false;
			}
			if (manifest.ImportDefaults.UpAxis > 1)
			{
				if (error) *error = "imports.up_axis must be 'Y' or 'Z'";
				return false;
			}
			if (!std::isfinite(manifest.ImportDefaults.AnimationSampleRate)
				|| manifest.ImportDefaults.AnimationSampleRate < 1.0f
				|| manifest.ImportDefaults.AnimationSampleRate > 120.0f)
			{
				if (error) *error = "imports.animation_sample_rate must be in [1, 120]: "
					+ std::to_string(manifest.ImportDefaults.AnimationSampleRate);
				return false;
			}
			for (std::string& package : manifest.Packages)
				if (!ValidateRelativePath(package, &package, error))
					return false;
			const auto validatePluginIds = [error](const char* key, const std::vector<std::string>& ids)
			{
				for (const std::string& id : ids)
				{
					if (id.empty())
					{
						if (error) *error = std::string("plugins.") + key + " must not contain empty ids";
						return false;
					}
				}
				return true;
			};
			if (!validatePluginIds("enabled", manifest.Plugins.Enabled)
				|| !validatePluginIds("tolerate_missing", manifest.Plugins.TolerateMissing)
				|| !validatePluginIds("shipped", manifest.Plugins.Shipped))
				return false;

			// Streaming
			if (!std::isfinite(manifest.Streaming.ViewDistance)
				|| manifest.Streaming.ViewDistance < 32.0f
				|| manifest.Streaming.ViewDistance > 4096.0f)
			{
				if (error) *error = "manifest 'streaming.view_distance' must be in [32, 4096]: "
					+ std::to_string(manifest.Streaming.ViewDistance);
				return false;
			}
			if (!std::isfinite(manifest.Streaming.UnloadDistance)
				|| manifest.Streaming.UnloadDistance < 64.0f
				|| manifest.Streaming.UnloadDistance > 8192.0f
				|| manifest.Streaming.UnloadDistance <= manifest.Streaming.ViewDistance)
			{
				if (error) *error = "manifest 'streaming.unload_distance' must be greater than "
					"'streaming.view_distance' and in [64, 8192]";
				return false;
			}
			if (!std::isfinite(manifest.Streaming.TimeBudgetMs)
				|| manifest.Streaming.TimeBudgetMs < 0.25f
				|| manifest.Streaming.TimeBudgetMs > 50.0f)
			{
				if (error) *error = "manifest 'streaming.time_budget_ms' must be in [0.25, 50]: "
					+ std::to_string(manifest.Streaming.TimeBudgetMs);
				return false;
			}
			if (manifest.Streaming.CellSize != 16 && manifest.Streaming.CellSize != 32
				&& manifest.Streaming.CellSize != 64 && manifest.Streaming.CellSize != 128
				&& manifest.Streaming.CellSize != 256)
			{
				if (error) *error = "manifest 'streaming.cell_size' must be 16, 32, 64, 128, or 256: "
					+ std::to_string(manifest.Streaming.CellSize);
				return false;
			}
			if (manifest.Streaming.Plane != "HorizontalXZ"
				&& manifest.Streaming.Plane != "VerticalXY"
				&& manifest.Streaming.Plane != "VerticalZY"
				&& manifest.Streaming.Plane != "Isometric"
				&& manifest.Streaming.Plane != "Full3D")
			{
				if (error) *error = "manifest 'streaming.plane' must be HorizontalXZ, VerticalXY, VerticalZY, Isometric, or Full3D: "
					+ manifest.Streaming.Plane;
				return false;
			}
			if (manifest.Streaming.MaxConcurrentLoads < 1 || manifest.Streaming.MaxConcurrentLoads > 32)
			{
				if (error) *error = "manifest 'streaming.max_concurrent_loads' must be in [1, 32]: "
					+ std::to_string(manifest.Streaming.MaxConcurrentLoads);
				return false;
			}

			// Window
			if (manifest.Window.Width < 320 || manifest.Window.Width > 7680)
			{
				if (error) *error = "window.width must be in [320, 7680]: "
					+ std::to_string(manifest.Window.Width);
				return false;
			}
			if (manifest.Window.Height < 240 || manifest.Window.Height > 4320)
			{
				if (error) *error = "window.height must be in [240, 4320]: "
					+ std::to_string(manifest.Window.Height);
				return false;
			}

			// Packaging
			if (manifest.Packaging.DefaultProfile != "debug" && manifest.Packaging.DefaultProfile != "shipping")
			{
				if (error) *error = "packaging.default_profile must be 'debug' or 'shipping': "
					+ manifest.Packaging.DefaultProfile;
				return false;
			}
			if (!ValidateRelativePath(manifest.Packaging.OutputDir, &manifest.Packaging.OutputDir, error))
				return false;

			// Input
			if (!ValidateRelativePath(manifest.Input.MapPath, &manifest.Input.MapPath, error))
				return false;
			if (!std::isfinite(manifest.Input.DefaultDeadZone)
				|| manifest.Input.DefaultDeadZone < 0.0f
				|| manifest.Input.DefaultDeadZone > 0.9f)
			{
				if (error) *error = "input.default_deadzone must be in [0.0, 0.9]: "
					+ std::to_string(manifest.Input.DefaultDeadZone);
				return false;
			}
			if (!std::isfinite(manifest.Input.MouseSensitivity)
				|| manifest.Input.MouseSensitivity < 0.05f
				|| manifest.Input.MouseSensitivity > 10.0f)
			{
				if (error) *error = "input.mouse_sensitivity must be in [0.05, 10.0]: "
					+ std::to_string(manifest.Input.MouseSensitivity);
				return false;
			}
			if (manifest.Input.PairingMode != "auto_claim" && manifest.Input.PairingMode != "explicit")
			{
				if (error) *error = "input.pairing_mode must be 'auto_claim' or 'explicit': "
					+ manifest.Input.PairingMode;
				return false;
			}

			// Audio
			const auto validateAudioVol = [error](const char* key, float value)
			{
				if (!std::isfinite(value) || value < 0.0f || value > 2.0f)
				{
					if (error) *error = std::string("audio.") + key + " must be in [0.0, 2.0]: "
						+ std::to_string(value);
					return false;
				}
				return true;
			};
			if (!validateAudioVol("master_volume", manifest.Audio.MasterVolume)
				|| !validateAudioVol("music_volume", manifest.Audio.MusicVolume)
				|| !validateAudioVol("sfx_volume", manifest.Audio.SfxVolume)
				|| !validateAudioVol("voice_volume", manifest.Audio.VoiceVolume)
				|| !validateAudioVol("ui_volume", manifest.Audio.UiVolume)
				|| !validateAudioVol("ambience_volume", manifest.Audio.AmbienceVolume))
				return false;
			if (manifest.Audio.MaxPhysicalVoices < 8 || manifest.Audio.MaxPhysicalVoices > 64)
			{
				if (error) *error = "audio.max_physical_voices must be in [8, 64]: "
					+ std::to_string(manifest.Audio.MaxPhysicalVoices);
				return false;
			}
			if (!std::isfinite(manifest.Audio.DopplerScale)
				|| manifest.Audio.DopplerScale < 0.0f
				|| manifest.Audio.DopplerScale > 4.0f)
			{
				if (error) *error = "audio.doppler_scale must be in [0.0, 4.0]: "
					+ std::to_string(manifest.Audio.DopplerScale);
				return false;
			}

			// Navigation
			const auto validateNavRange = [error](const char* key, float value, float minVal, float maxVal, const char* rangeStr)
			{
				if (!std::isfinite(value) || value < minVal || value > maxVal)
				{
					if (error) *error = std::string("navigation.") + key + " must be in " + rangeStr + ": "
						+ std::to_string(value);
					return false;
				}
				return true;
			};
			if (!validateNavRange("agent_radius", manifest.Navigation.DefaultAgentRadius, 0.1f, 10.0f, "[0.1, 10.0]")
				|| !validateNavRange("agent_height", manifest.Navigation.DefaultAgentHeight, 0.2f, 20.0f, "[0.2, 20.0]")
				|| !validateNavRange("max_slope_deg", manifest.Navigation.MaxClimbSlopeDeg, 5.0f, 85.0f, "[5.0, 85.0]")
				|| !validateNavRange("step_height", manifest.Navigation.StepHeight, 0.05f, 5.0f, "[0.05, 5.0]")
				|| !validateNavRange("voxel_size", manifest.Navigation.VoxelSize, 0.1f, 4.0f, "[0.1, 4.0]"))
				return false;

			// Scripting
			if (manifest.Scripting.HotReloadPollIntervalMs < 16 || manifest.Scripting.HotReloadPollIntervalMs > 5000)
			{
				if (error) *error = "scripting.hot_reload_poll_ms must be in [16, 5000]: "
					+ std::to_string(manifest.Scripting.HotReloadPollIntervalMs);
				return false;
			}
			if (manifest.Scripting.SandboxInstructionLimit > 100000000ULL)
			{
				if (error) *error = "scripting.sandbox_instruction_limit must be in [0, 100000000]: "
					+ std::to_string(manifest.Scripting.SandboxInstructionLimit);
				return false;
			}
			if (manifest.Scripting.SandboxTimeLimitMs > 10000ULL)
			{
				if (error) *error = "scripting.sandbox_time_limit_ms must be in [0, 10000]: "
					+ std::to_string(manifest.Scripting.SandboxTimeLimitMs);
				return false;
			}

			// Localization
			if (manifest.Localization.DefaultLocale.empty())
			{
				if (error) *error = "localization.default_locale must not be empty";
				return false;
			}
			if (manifest.Localization.FallbackLocale.empty())
			{
				if (error) *error = "localization.fallback_locale must not be empty";
				return false;
			}
			for (const std::string& locale : manifest.Localization.SupportedLocales)
			{
				if (locale.empty())
				{
					if (error) *error = "localization.supported_locales must not contain empty locale tags";
					return false;
				}
			}

			return true;
		}

		//

		constexpr size_t kNoLine = static_cast<size_t>(-1);

		bool IsBlankOrComment(const std::string& text)
		{
			size_t offset = 0;
			while (offset < text.size() && (text[offset] == ' ' || text[offset] == '\t'))
				++offset;
			return offset >= text.size() || text[offset] == '#';
		}

		struct TextLine
		{
			std::string Text;
			std::string Eol;
		};

		std::vector<TextLine> SplitLines(const std::string& text)
		{
			std::vector<TextLine> lines;
			size_t offset = 0;
			while (offset < text.size())
			{
				const size_t newline = text.find('\n', offset);
				if (newline == std::string::npos)
				{
					lines.push_back({ text.substr(offset), std::string() });
					break;
				}
				size_t end = newline;
				std::string eol = "\n";
				if (end > offset && text[end - 1] == '\r')
				{
					--end;
					eol = "\r\n";
				}
				lines.push_back({ text.substr(offset, end - offset), eol });
				offset = newline + 1;
			}
			return lines;
		}

		std::string JoinLines(const std::vector<TextLine>& lines)
		{
			std::string text;
			for (const TextLine& line : lines)
			{
				text += line.Text;
				text += line.Eol;
			}
			return text;
		}

		std::string FileEol(const std::vector<TextLine>& lines)
		{
			for (const TextLine& line : lines)
				if (!line.Eol.empty())
					return line.Eol;
			return "\n";
		}

		bool MatchKeyLine(const std::string& text, std::string_view key, size_t* indent,
			size_t* valueStart, size_t* commentStart)
		{
			size_t offset = 0;
			while (offset < text.size() && (text[offset] == ' ' || text[offset] == '\t'))
				++offset;
			if (text.compare(offset, key.size(), key) != 0)
				return false;
			const size_t colon = offset + key.size();
			if (colon >= text.size() || text[colon] != ':')
				return false;
			size_t value = colon + 1;
			while (value < text.size() && (text[value] == ' ' || text[value] == '\t'))
				++value;
			size_t comment = text.size();
			bool inSingle = false;
			bool inDouble = false;
			for (size_t i = value; i < text.size(); ++i)
			{
				const char c = text[i];
				if (c == '\'' && !inDouble)
					inSingle = !inSingle;
				else if (c == '"' && !inSingle)
					inDouble = !inDouble;
				else if (c == '#' && !inSingle && !inDouble &&
					(i == value || text[i - 1] == ' ' || text[i - 1] == '\t'))
				{
					comment = i;
					break;
				}
			}
			if (indent) *indent = offset;
			if (valueStart) *valueStart = value;
			if (commentStart) *commentStart = comment;
			return true;
		}

		std::string ReplaceKeyLineValue(const std::string& text, std::string_view key, const std::string& value)
		{
			size_t valueStart = 0;
			size_t commentStart = 0;
			if (!MatchKeyLine(text, key, nullptr, &valueStart, &commentStart))
				return text;
			size_t valueEnd = commentStart;
			while (valueEnd > valueStart && (text[valueEnd - 1] == ' ' || text[valueEnd - 1] == '\t'))
				--valueEnd;
			std::string updated = text.substr(0, valueStart);
			if (updated.empty() || (updated.back() != ' ' && updated.back() != '\t'))
				updated += ' ';
			updated += value;
			const std::string tail = text.substr(valueEnd);
			if (!tail.empty() && tail[0] == '#')
				updated += ' ';
			updated += tail;
			return updated;
		}

		std::string FormatBoolValue(bool value)
		{
			return value ? "true" : "false";
		}

		std::string FormatFloatValue(float value)
		{
			char buffer[64];
			const std::to_chars_result result = std::to_chars(buffer, buffer + sizeof(buffer), value);
			std::string text;
			if (result.ec == std::errc())
				text.assign(buffer, result.ptr);
			else
				text = std::to_string(value);
			if (text.find_first_of(".eE") == std::string::npos &&
				text.find("inf") == std::string::npos && text.find("nan") == std::string::npos)
				text += ".0";
			return text;
		}

		size_t FindTopLevelKey(const std::vector<TextLine>& lines, std::string_view key)
		{
			for (size_t i = 0; i < lines.size(); ++i)
			{
				size_t indent = 0;
				if (MatchKeyLine(lines[i].Text, key, &indent, nullptr, nullptr) && indent == 0)
					return i;
			}
			return kNoLine;
		}

		std::string BlockIndent(const std::vector<TextLine>& lines, size_t blockStart, size_t blockEnd)
		{
			for (size_t i = blockStart + 1; i < blockEnd; ++i)
			{
				const std::string& text = lines[i].Text;
				if (IsBlankOrComment(text))
					continue;
				size_t indent = 0;
				while (indent < text.size() && (text[indent] == ' ' || text[indent] == '\t'))
					++indent;
				if (indent > 0)
					return text.substr(0, indent);
				break;
			}
			return "  ";
		}

		size_t FindBlockKey(const std::vector<TextLine>& lines, size_t blockStart, size_t blockEnd,
			std::string_view key)
		{
			const auto childIndent = BlockIndent(lines, blockStart, blockEnd).size();
			for (size_t i = blockStart + 1; i < blockEnd; ++i)
			{
				size_t indent = 0;
				if (MatchKeyLine(lines[i].Text, key, &indent, nullptr, nullptr) && indent == childIndent)
					return i;
			}
			return kNoLine;
		}

		size_t BlockEnd(const std::vector<TextLine>& lines, size_t blockStart)
		{
			for (size_t i = blockStart + 1; i < lines.size(); ++i)
				if (!IsBlankOrComment(lines[i].Text) && lines[i].Text[0] != ' ' && lines[i].Text[0] != '\t')
					return i;
			return lines.size();
		}

		size_t BlockContentEnd(const std::vector<TextLine>& lines, size_t blockStart, size_t blockEnd)
		{
			size_t end = blockStart + 1;
			for (size_t i = blockStart + 1; i < blockEnd; ++i)
				if (!IsBlankOrComment(lines[i].Text))
					end = i + 1;
			return end;
		}

		size_t SubBlockEnd(const std::vector<TextLine>& lines, size_t subStart, size_t parentEnd)
		{
			size_t baseIndent = 0;
			const std::string& header = lines[subStart].Text;
			while (baseIndent < header.size() && (header[baseIndent] == ' ' || header[baseIndent] == '\t'))
				++baseIndent;
			for (size_t i = subStart + 1; i < parentEnd; ++i)
			{
				const std::string& text = lines[i].Text;
				if (IsBlankOrComment(text))
					continue;
				size_t indent = 0;
				while (indent < text.size() && (text[indent] == ' ' || text[indent] == '\t'))
					++indent;
				if (indent <= baseIndent)
					return i;
			}
			return parentEnd;
		}

		std::string FormatYamlScalar(const std::string& value)
		{
			if (value.empty())
				return "\"\"";

			auto isSpaceOrTab = [](char c) { return c == ' ' || c == '\t'; };
			bool needsQuotes = isSpaceOrTab(value.front()) || isSpaceOrTab(value.back());
			if (!needsQuotes)
			{
				const char first = value.front();
				if (first == '-' || first == '?' || first == ':' || first == ',' ||
					first == '[' || first == ']' || first == '{' || first == '}' ||
					first == '#' || first == '&' || first == '*' || first == '!' ||
					first == '|' || first == '>' || first == '\'' || first == '"' ||
					first == '%' || first == '@' || first == '`')
				{
					needsQuotes = true;
				}
			}
			if (!needsQuotes)
			{
				if (value == "true" || value == "false" || value == "True" || value == "False" ||
					value == "TRUE" || value == "FALSE" || value == "null" || value == "Null" ||
					value == "NULL" || value == "~")
				{
					needsQuotes = true;
				}
			}
			if (!needsQuotes)
			{
				for (size_t i = 0; i < value.size(); ++i)
				{
					const unsigned char uc = static_cast<unsigned char>(value[i]);
					if (uc < 0x20 || uc == 0x7F || value[i] == '\\' || value[i] == '"' || value[i] == '\'')
					{
						needsQuotes = true;
						break;
					}
					if (value[i] == ':' && (i + 1 == value.size() || value[i + 1] == ' ' || value[i + 1] == '\t'))
					{
						needsQuotes = true;
						break;
					}
					if (value[i] == '#' && (i == 0 || value[i - 1] == ' ' || value[i - 1] == '\t'))
					{
						needsQuotes = true;
						break;
					}
				}
			}
			if (!needsQuotes)
				return value;

			std::string quoted = "\"";
			for (const char c : value)
			{
				switch (c)
				{
					case '\\': quoted += "\\\\"; break;
					case '"':  quoted += "\\\""; break;
					case '\n': quoted += "\\n"; break;
					case '\r': quoted += "\\r"; break;
					case '\t': quoted += "\\t"; break;
					default:   quoted += c; break;
				}
			}
			quoted += '"';
			return quoted;
		}

		struct ManifestKeyValue
		{
			const char* Key;
			std::string Value;
		};

		std::vector<ManifestKeyValue> TopLevelKeyValues(const ProjectManifest& manifest)
		{
			return {
				{ "id", FormatYamlScalar(manifest.Id) },
				{ "version", FormatYamlScalar(manifest.Version) },
				{ "content_root", FormatYamlScalar(manifest.ContentRoot.generic_string()) },
				{ "start_scene", FormatYamlScalar(manifest.StartScene) },
				{ "renderer", FormatYamlScalar(manifest.Renderer) },
			};
		}

		std::vector<ManifestKeyValue> RenderingKeyValues(const ProjectManifest& manifest,
			bool includeGlWait, bool includeVkWait)
		{
			std::vector<ManifestKeyValue> values = {
				{ "culling", FormatBoolValue(manifest.Rendering.Culling) },
				{ "shadows", FormatBoolValue(manifest.Rendering.Shadows) },
				{ "shadow_map_size", std::to_string(manifest.Rendering.ShadowMapSize) },
				{ "max_directional_lights", std::to_string(manifest.Rendering.MaxDirectionalLights) },
				{ "max_point_lights", std::to_string(manifest.Rendering.MaxPointLights) },
				{ "gpu_timing", FormatBoolValue(manifest.Rendering.GpuTiming) },
				{ "vsync", FormatBoolValue(manifest.Rendering.Vsync) },
				{ "instancing", FormatBoolValue(manifest.Rendering.Instancing) },
				{ "anisotropy", std::to_string(manifest.Rendering.Anisotropy) },
				{ "msaa", std::to_string(manifest.Rendering.Msaa) },
				{ "render_scale", FormatFloatValue(manifest.Rendering.RenderScale) },
			};
			if (includeGlWait)
				values.push_back({ "opengl_present_wait_ms", std::to_string(manifest.Rendering.OpenGLPresentWaitMs) });
			if (includeVkWait)
				values.push_back({ "vulkan_present_wait_ms", std::to_string(manifest.Rendering.VulkanPresentWaitMs) });
			return values;
		}

		std::vector<ManifestKeyValue> PhysicsKeyValues(const ProjectManifest& manifest,
			bool includeMultithreaded, bool includeClothMode, bool includeClothBudget)
		{
			std::vector<ManifestKeyValue> values = {
				{ "fixed_step_hz", std::to_string(manifest.Physics.FixedStepHz) },
				{ "gravity", FormatFloatValue(manifest.Physics.Gravity) },
			};
			if (includeClothMode)
				values.push_back({ "cloth_quality", ClothQualityName(manifest.Physics.Cloth.Mode) });
			if (includeClothBudget)
				values.push_back({ "cloth_budget_ms", FormatFloatValue(manifest.Physics.Cloth.BudgetMs) });
			if (includeMultithreaded)
				values.push_back({ "multithreaded", FormatBoolValue(manifest.Physics.Multithreaded) });
			return values;
		}

		std::vector<ManifestKeyValue> StreamingKeyValues(const ProjectManifest& manifest)
		{
			return {
				{ "cell_size", std::to_string(manifest.Streaming.CellSize) },
				{ "plane", "\"" + manifest.Streaming.Plane + "\"" },
				{ "view_distance", FormatFloatValue(manifest.Streaming.ViewDistance) },
				{ "unload_distance", FormatFloatValue(manifest.Streaming.UnloadDistance) },
				{ "time_budget_ms", FormatFloatValue(manifest.Streaming.TimeBudgetMs) },
				{ "async_io", FormatBoolValue(manifest.Streaming.AsyncIO) },
				{ "max_concurrent_loads", std::to_string(manifest.Streaming.MaxConcurrentLoads) },
			};
		}

		std::vector<ManifestKeyValue> WindowKeyValues(const ProjectManifest& manifest)
		{
			return {
				{ "title", FormatYamlScalar(manifest.Window.Title) },
				{ "width", std::to_string(manifest.Window.Width) },
				{ "height", std::to_string(manifest.Window.Height) },
				{ "fullscreen", FormatBoolValue(manifest.Window.Fullscreen) },
				{ "resizable", FormatBoolValue(manifest.Window.Resizable) },
			};
		}

		std::vector<ManifestKeyValue> PackagingKeyValues(const ProjectManifest& manifest)
		{
			return {
				{ "default_profile", FormatYamlScalar(manifest.Packaging.DefaultProfile) },
				{ "strip_source_textures", FormatBoolValue(manifest.Packaging.StripSourceTextures) },
				{ "output_dir", FormatYamlScalar(manifest.Packaging.OutputDir) },
			};
		}

		std::vector<ManifestKeyValue> InputKeyValues(const ProjectManifest& manifest)
		{
			return {
				{ "map_path", FormatYamlScalar(manifest.Input.MapPath) },
				{ "default_deadzone", FormatFloatValue(manifest.Input.DefaultDeadZone) },
				{ "mouse_sensitivity", FormatFloatValue(manifest.Input.MouseSensitivity) },
				{ "invert_mouse_y", FormatBoolValue(manifest.Input.InvertMouseY) },
				{ "pairing_mode", FormatYamlScalar(manifest.Input.PairingMode) },
				{ "enable_gamepad", FormatBoolValue(manifest.Input.EnableGamepad) },
			};
		}

		std::vector<ManifestKeyValue> AudioKeyValues(const ProjectManifest& manifest)
		{
			return {
				{ "master_volume", FormatFloatValue(manifest.Audio.MasterVolume) },
				{ "music_volume", FormatFloatValue(manifest.Audio.MusicVolume) },
				{ "sfx_volume", FormatFloatValue(manifest.Audio.SfxVolume) },
				{ "voice_volume", FormatFloatValue(manifest.Audio.VoiceVolume) },
				{ "ui_volume", FormatFloatValue(manifest.Audio.UiVolume) },
				{ "ambience_volume", FormatFloatValue(manifest.Audio.AmbienceVolume) },
				{ "spatial_audio", FormatBoolValue(manifest.Audio.SpatialAudioEnabled) },
				{ "multi_ray_occlusion", FormatBoolValue(manifest.Audio.MultiRayOcclusion) },
				{ "max_physical_voices", std::to_string(manifest.Audio.MaxPhysicalVoices) },
				{ "doppler_scale", FormatFloatValue(manifest.Audio.DopplerScale) },
			};
		}

		std::vector<ManifestKeyValue> NavigationKeyValues(const ProjectManifest& manifest)
		{
			return {
				{ "agent_radius", FormatFloatValue(manifest.Navigation.DefaultAgentRadius) },
				{ "agent_height", FormatFloatValue(manifest.Navigation.DefaultAgentHeight) },
				{ "max_slope_deg", FormatFloatValue(manifest.Navigation.MaxClimbSlopeDeg) },
				{ "step_height", FormatFloatValue(manifest.Navigation.StepHeight) },
				{ "voxel_size", FormatFloatValue(manifest.Navigation.VoxelSize) },
				{ "auto_rebuild_on_load", FormatBoolValue(manifest.Navigation.AutoRebuildOnLoad) },
			};
		}

		std::vector<ManifestKeyValue> ScriptingKeyValues(const ProjectManifest& manifest)
		{
			return {
				{ "hot_reload", FormatBoolValue(manifest.Scripting.HotReloadEnabled) },
				{ "hot_reload_poll_ms", std::to_string(manifest.Scripting.HotReloadPollIntervalMs) },
				{ "sandbox_instruction_limit", std::to_string(manifest.Scripting.SandboxInstructionLimit) },
				{ "sandbox_time_limit_ms", std::to_string(manifest.Scripting.SandboxTimeLimitMs) },
				{ "generate_lua_stubs", FormatBoolValue(manifest.Scripting.GenerateLuaStubsOnStart) },
			};
		}

		std::vector<ManifestKeyValue> ImportsKeyValues(const ProjectManifest& manifest)
		{
			const ModelImportSettings& imports = manifest.ImportDefaults;
			return {
				{ "model.scale", FormatFloatValue(imports.Scale) },
				{ "model.up_axis", imports.UpAxis == 1 ? "\"Z\"" : "\"Y\"" },
				{ "model.export_materials", FormatBoolValue(imports.ExportMaterials) },
				{ "model.export_textures", FormatBoolValue(imports.ExportTextures) },
				{ "model.import_animations", FormatBoolValue(imports.ImportAnimations) },
				{ "model.import_skins", FormatBoolValue(imports.ImportSkins) },
				{ "model.generate_normals", FormatBoolValue(imports.GenerateNormals) },
				{ "model.reuse_materials", FormatBoolValue(imports.ReuseMaterials) },
				{ "model.reuse_textures", FormatBoolValue(imports.ReuseTextures) },
				{ "model.animation_sample_rate", FormatFloatValue(imports.AnimationSampleRate) },
				{ "model.shared_material_folder", FormatYamlScalar(imports.SharedMaterialFolder) },
			};
		}

		struct TextEdit
		{
			size_t Start = 0;
			size_t Count = 0;
			std::vector<TextLine> Replacement;
		};

		std::vector<std::string> BlockComments(std::string_view blockKey)
		{
			if (blockKey == "rendering")
				return {
					"Rendering settings: MSAA, shadows, and anisotropy.",
					"Read/written by Project Settings > Project; manual edits also take effect.",
				};
		if (blockKey == "physics")
			return {
					"Physics settings: fixed_step_hz (Hz) and gravity (m/s^2).",
					"multithreaded: true uses the Jolt JobSystem; false runs single-threaded.",
				};
			if (blockKey == "imports")
				return {
					"Import defaults: keys follow model.<field>.",
					"Model import metadata and defaults.",
					"Read/written by Project Settings > Import Defaults.",
				};
			if (blockKey == "streaming")
				return {
					"Level streaming: chunk size, load radius, and async reads.",
					"Main-thread per-frame instantiation time slice (ms) and whether chunks are read asynchronously on background threads.",
					"Default = engine defaults (256/320m, 2ms, async on); read/written by Project Settings > Level Streaming.",
				};
			if (blockKey == "plugins")
				return {
					"Project plugins: enabled, shipped (cook), tolerate_missing.",
					"Controls which plugins load and cook for this project.",
				};
			if (blockKey == "window")
				return {
					"Runtime window settings: title, resolution, fullscreen, and resizable.",
				};
			if (blockKey == "packaging")
				return {
					"Packaging defaults: default_profile, strip_source_textures, and output_dir.",
				};
			if (blockKey == "input")
				return {
					"Input settings: map_path, default_deadzone, mouse_sensitivity, invert_mouse_y, pairing_mode, enable_gamepad.",
				};
			if (blockKey == "audio")
				return {
					"Audio settings: mixer bus volumes, spatial audio, occlusion, voice limit, and doppler_scale.",
				};
			if (blockKey == "navigation")
				return {
					"Navigation settings: default NavMesh agent bake parameters and auto_rebuild_on_load.",
				};
			if (blockKey == "scripting")
				return {
					"Scripting settings: hot reload policy, Luau sandbox limits, and Lua stub generation.",
				};
			if (blockKey == "localization")
				return {
					"Localization settings: default_locale, fallback_locale, and supported_locales.",
				};
			return {};
		}

		void MergeManifestBlock(std::vector<TextLine>& lines, std::vector<TextEdit>& edits,
			std::vector<TextLine>& appended, std::string_view blockKey,
			const std::vector<ManifestKeyValue>& entries, const std::string& eol)
		{
			const size_t blockStart = FindTopLevelKey(lines, blockKey);
			if (blockStart == kNoLine)
			{
				for (const std::string& comment : BlockComments(blockKey))
					appended.push_back({ "# " + comment, eol });
				appended.push_back({ std::string(blockKey) + ":", eol });
				for (const ManifestKeyValue& entry : entries)
					appended.push_back({ "  " + std::string(entry.Key) + ": " + entry.Value, eol });
				return;
			}

			size_t headerValue = 0;
			size_t headerComment = 0;
			if (MatchKeyLine(lines[blockStart].Text, blockKey, nullptr, &headerValue, &headerComment))
			{
				size_t headerEnd = headerComment;
				while (headerEnd > headerValue &&
					(lines[blockStart].Text[headerEnd - 1] == ' ' || lines[blockStart].Text[headerEnd - 1] == '\t'))
					--headerEnd;
				if (headerEnd > headerValue)
					lines[blockStart].Text = std::string(blockKey) + ":" +
						(headerComment < lines[blockStart].Text.size()
							? " " + lines[blockStart].Text.substr(headerComment)
							: std::string());
			}

			const size_t blockEnd = BlockEnd(lines, blockStart);
			const size_t insertAt = BlockContentEnd(lines, blockStart, blockEnd);
			const std::string indent = BlockIndent(lines, blockStart, blockEnd);
			std::vector<TextLine> missing;
			for (const ManifestKeyValue& entry : entries)
			{
				const size_t index = FindBlockKey(lines, blockStart, blockEnd, entry.Key);
				if (index == kNoLine)
					missing.push_back({ indent + std::string(entry.Key) + ": " + entry.Value, eol });
				else
				{
					lines[index].Text = ReplaceKeyLineValue(lines[index].Text, entry.Key, entry.Value);
					// A string list may have used block syntax. Remove only its old
					// children, preserving sibling extension keys and comments.
					if (!entry.Value.empty() && entry.Value.front() == '[')
					{
						const auto end = BlockContentEnd(lines, index, SubBlockEnd(lines, index, blockEnd));
						if (end > index + 1) edits.push_back({ index + 1, end - index - 1, {} });
					}
				}
			}
			if (!missing.empty())
				edits.push_back({ insertAt, 0, std::move(missing) });
		}

		void EmitCollisionProfiles(YAML::Emitter& out, const std::vector<CollisionProfile>& profiles)
		{
			out << YAML::BeginSeq;
			for (const auto& profile : profiles)
				out << YAML::BeginMap
					<< YAML::Key << "name" << YAML::Value << profile.Name
					<< YAML::Key << "object_type" << YAML::Value << static_cast<unsigned>(profile.ObjectType)
					<< YAML::Key << "low" << YAML::Value << profile.Responses.Low
					<< YAML::Key << "high" << YAML::Value << profile.Responses.High << YAML::EndMap;
			out << YAML::EndSeq;
		}

		bool HasChannelData(const CollisionChannelConfig& channels, size_t i)
		{
			static const auto defaults = CollisionChannelConfig::Default();
			return !channels.ChannelNames[i].empty() || !defaults.ChannelNames[i].empty()
				|| channels.ChannelTypes[i] != defaults.ChannelTypes[i] || channels.Matrix[i] != defaults.Matrix[i];
		}

		std::string FormatStringList(const std::vector<std::string>& values)
		{
			YAML::Emitter out;
			out << YAML::Flow << YAML::BeginSeq;
			for (const auto& value : values) out << YAML::DoubleQuoted << value;
			out << YAML::EndSeq;
			return out.c_str();
		}

		std::string MergeManifestText(const std::string& original, const ProjectManifest& manifest)
		{
			std::vector<TextLine> lines = SplitLines(original);
			const std::string eol = FileEol(lines);
			std::vector<TextEdit> edits;
			std::vector<TextLine> appended;

			// Expand inline maps before gathering edit offsets. Dropping the
			// entire header value would also drop unrecognized extension fields.
			for (const auto* key : { "rendering", "physics", "imports", "window", "packaging", "streaming",
				"input", "audio", "navigation", "scripting", "localization", "plugins" })
			{
				const size_t index = FindTopLevelKey(lines, key);
				if (index == kNoLine) continue;
				size_t value = 0, comment = 0;
				MatchKeyLine(lines[index].Text, key, nullptr, &value, &comment);
				if (value >= comment || lines[index].Text[value] != '{') continue;
				auto map = YAML::Load(lines[index].Text.substr(value, comment - value));
				if (!map.IsMap() || map.size() == 0) continue;
				map.SetStyle(YAML::EmitterStyle::Block);
				std::vector<TextLine> children;
				for (const auto& line : SplitLines(YAML::Dump(map)))
					children.push_back({ "  " + line.Text, eol });
				lines[index].Text = ReplaceKeyLineValue(lines[index].Text, key, "");
				lines.insert(lines.begin() + static_cast<std::ptrdiff_t>(index + 1), children.begin(), children.end());
			}

			for (const ManifestKeyValue& entry : TopLevelKeyValues(manifest))
			{
				const size_t index = FindTopLevelKey(lines, entry.Key);
				if (index == kNoLine)
					appended.push_back({ std::string(entry.Key) + ": " + entry.Value, eol });
				else
					lines[index].Text = ReplaceKeyLineValue(lines[index].Text, entry.Key, entry.Value);
			}

			const size_t uiEntryIndex = FindTopLevelKey(lines, "ui_entry");
			if (uiEntryIndex != kNoLine)
				lines[uiEntryIndex].Text = ReplaceKeyLineValue(
					lines[uiEntryIndex].Text, "ui_entry", FormatYamlScalar(manifest.UiEntry));
			else if (!manifest.UiEntry.empty())
				appended.push_back({ "ui_entry: " + FormatYamlScalar(manifest.UiEntry), eol });

			const size_t displayNameIndex = FindTopLevelKey(lines, "display_name");
			if (displayNameIndex != kNoLine)
			{
				lines[displayNameIndex].Text = ReplaceKeyLineValue(
					lines[displayNameIndex].Text, "display_name", FormatYamlScalar(manifest.DisplayName));
			}
			else if (!manifest.DisplayName.empty())
			{
				appended.push_back({ "display_name: " + FormatYamlScalar(manifest.DisplayName), eol });
			}

			const size_t renderingBlockStart = FindTopLevelKey(lines, "rendering");
			const auto includeWait = [&](const char* key, uint8_t ms)
			{
				return ms != 0 || (renderingBlockStart != kNoLine &&
					FindBlockKey(lines, renderingBlockStart, BlockEnd(lines, renderingBlockStart), key) != kNoLine);
			};
			MergeManifestBlock(lines, edits, appended, "rendering", RenderingKeyValues(manifest,
				includeWait("opengl_present_wait_ms", manifest.Rendering.OpenGLPresentWaitMs),
				includeWait("vulkan_present_wait_ms", manifest.Rendering.VulkanPresentWaitMs)), eol);
			const size_t physicsBlockStart = FindTopLevelKey(lines, "physics");
			const auto hasPhysicsKey = [&](const char* key) {
				return physicsBlockStart != kNoLine &&
					FindBlockKey(lines, physicsBlockStart, BlockEnd(lines, physicsBlockStart), key) != kNoLine;
			};
			const ClothQualitySettings defaults{};
			MergeManifestBlock(lines, edits, appended, "physics",
				PhysicsKeyValues(manifest, hasPhysicsKey("multithreaded") || manifest.Physics.Multithreaded,
					hasPhysicsKey("cloth_quality") || manifest.Physics.Cloth.Mode != defaults.Mode,
					hasPhysicsKey("cloth_budget_ms") || manifest.Physics.Cloth.BudgetMs != defaults.BudgetMs), eol);
			if (physicsBlockStart != kNoLine)
			{
				const size_t physicsBlockEnd = BlockEnd(lines, physicsBlockStart);
				const std::string physicsIndent = BlockIndent(lines, physicsBlockStart, physicsBlockEnd);
				const size_t existingChannels = FindBlockKey(lines, physicsBlockStart, physicsBlockEnd, "channels");
				const size_t existingMatrix = FindBlockKey(lines, physicsBlockStart, physicsBlockEnd, "matrix");
				const bool channelsModified = !manifest.Physics.Channels.IsDefault();
				if (channelsModified || existingChannels != kNoLine || existingMatrix != kNoLine)
				{
					if (existingChannels != kNoLine)
					{
						const size_t subEnd = BlockContentEnd(lines, existingChannels,
							SubBlockEnd(lines, existingChannels, physicsBlockEnd));
						edits.push_back({ existingChannels, subEnd - existingChannels, {} });
					}
					if (existingMatrix != kNoLine)
					{
						const size_t subEnd = BlockContentEnd(lines, existingMatrix,
							SubBlockEnd(lines, existingMatrix, physicsBlockEnd));
						edits.push_back({ existingMatrix, subEnd - existingMatrix, {} });
					}
					if (channelsModified)
					{
						std::vector<TextLine> channelMatrixLines;
						const std::string childIndent = physicsIndent + "  ";
						const std::string leafIndent = childIndent + "  ";
						channelMatrixLines.push_back({ physicsIndent + "channels:", eol });
						for (size_t i = 0; i < CollisionChannelConfig::kMaxChannels; ++i)
						{
							if (!HasChannelData(manifest.Physics.Channels, i))
								continue;
							channelMatrixLines.push_back({ childIndent + std::to_string(i) + ":", eol });
							channelMatrixLines.push_back({ leafIndent + "name: " +
								FormatYamlScalar(manifest.Physics.Channels.ChannelNames[i]), eol });
							channelMatrixLines.push_back({ leafIndent + "type: " +
								(manifest.Physics.Channels.ChannelTypes[i] == CollisionChannelType::Trace
									? std::string("trace") : std::string("object")), eol });
						}
						channelMatrixLines.push_back({ physicsIndent + "matrix:", eol });
						for (size_t i = 0; i < CollisionChannelConfig::kMaxChannels; ++i)
						{
							if (!HasChannelData(manifest.Physics.Channels, i))
								continue;
							channelMatrixLines.push_back({ childIndent + std::to_string(i) + ":", eol });
							channelMatrixLines.push_back({ leafIndent + "low: " +
								std::to_string(manifest.Physics.Channels.Matrix[i].Low), eol });
							channelMatrixLines.push_back({ leafIndent + "high: " +
								std::to_string(manifest.Physics.Channels.Matrix[i].High), eol });
						}
						const size_t insertPos = BlockContentEnd(lines, physicsBlockStart, physicsBlockEnd);
						edits.push_back({ insertPos, 0, std::move(channelMatrixLines) });
					}
				}
			}
			else if (!manifest.Physics.Channels.IsDefault())
			{
				appended.push_back({ "  channels:", eol });
				for (size_t i = 0; i < CollisionChannelConfig::kMaxChannels; ++i)
				{
					if (!HasChannelData(manifest.Physics.Channels, i))
						continue;
					appended.push_back({ "    " + std::to_string(i) + ":", eol });
					appended.push_back({ "      name: " + FormatYamlScalar(manifest.Physics.Channels.ChannelNames[i]), eol });
					appended.push_back({ "      type: " +
						std::string(manifest.Physics.Channels.ChannelTypes[i] == CollisionChannelType::Trace
							? "trace" : "object"), eol });
				}
				appended.push_back({ "  matrix:", eol });
				for (size_t i = 0; i < CollisionChannelConfig::kMaxChannels; ++i)
				{
					if (!HasChannelData(manifest.Physics.Channels, i))
						continue;
					appended.push_back({ "    " + std::to_string(i) + ":", eol });
					appended.push_back({ "      low: " + std::to_string(manifest.Physics.Channels.Matrix[i].Low), eol });
					appended.push_back({ "      high: " + std::to_string(manifest.Physics.Channels.Matrix[i].High), eol });
				}
			}
			const bool customProfiles = manifest.Physics.Channels.Profiles != CollisionChannelConfig::Default().Profiles;
			if (customProfiles || hasPhysicsKey("collision_profiles"))
			{
				const size_t end = physicsBlockStart == kNoLine ? kNoLine : BlockEnd(lines, physicsBlockStart);
				const auto indent = end == kNoLine ? std::string("  ") : BlockIndent(lines, physicsBlockStart, end);
				std::vector<TextLine> replacement;
				if (customProfiles)
				{
					YAML::Emitter profiles;
					EmitCollisionProfiles(profiles, manifest.Physics.Channels.Profiles);
					replacement.push_back({ indent + "collision_profiles:", eol });
					for (const auto& line : SplitLines(profiles.c_str()))
						replacement.push_back({ indent + "  " + line.Text, eol });
				}
				if (end == kNoLine)
					appended.insert(appended.end(), replacement.begin(), replacement.end());
				else
				{
					const size_t prior = FindBlockKey(lines, physicsBlockStart, end, "collision_profiles");
					if (prior == kNoLine)
						edits.push_back({ BlockContentEnd(lines, physicsBlockStart, end), 0, std::move(replacement) });
					else
						edits.push_back({ prior, BlockContentEnd(lines, prior, SubBlockEnd(lines, prior, end)) - prior,
							std::move(replacement) });
				}
			}
			const bool streamingPresent = FindTopLevelKey(lines, "streaming") != kNoLine;
			if (streamingPresent || !manifest.Streaming.IsDefault())
				MergeManifestBlock(lines, edits, appended, "streaming", StreamingKeyValues(manifest), eol);

			const bool importsPresent = FindTopLevelKey(lines, "imports") != kNoLine;
			if (importsPresent || ModelImportSettings::Hash(manifest.ImportDefaults)
				!= ModelImportSettings::Hash(ModelImportSettings::Default()))
				MergeManifestBlock(lines, edits, appended, "imports", ImportsKeyValues(manifest), eol);

			if (FindTopLevelKey(lines, "window") != kNoLine || !manifest.Window.IsDefault())
				MergeManifestBlock(lines, edits, appended, "window", WindowKeyValues(manifest), eol);
			if (FindTopLevelKey(lines, "packaging") != kNoLine || !manifest.Packaging.IsDefault())
				MergeManifestBlock(lines, edits, appended, "packaging", PackagingKeyValues(manifest), eol);
			if (FindTopLevelKey(lines, "input") != kNoLine || !manifest.Input.IsDefault())
				MergeManifestBlock(lines, edits, appended, "input", InputKeyValues(manifest), eol);
			if (FindTopLevelKey(lines, "audio") != kNoLine || !manifest.Audio.IsDefault())
				MergeManifestBlock(lines, edits, appended, "audio", AudioKeyValues(manifest), eol);
			if (FindTopLevelKey(lines, "navigation") != kNoLine || !manifest.Navigation.IsDefault())
				MergeManifestBlock(lines, edits, appended, "navigation", NavigationKeyValues(manifest), eol);
			if (FindTopLevelKey(lines, "scripting") != kNoLine || !manifest.Scripting.IsDefault())
				MergeManifestBlock(lines, edits, appended, "scripting", ScriptingKeyValues(manifest), eol);

			if (FindTopLevelKey(lines, "localization") != kNoLine || !manifest.Localization.IsDefault())
				MergeManifestBlock(lines, edits, appended, "localization", {
					{ "default_locale", FormatYamlScalar(manifest.Localization.DefaultLocale) },
					{ "fallback_locale", FormatYamlScalar(manifest.Localization.FallbackLocale) },
					{ "supported_locales", FormatStringList(manifest.Localization.SupportedLocales) },
				}, eol);

			const size_t packagesIndex = FindTopLevelKey(lines, "packages");
			if (packagesIndex == kNoLine)
			{
				if (manifest.Packages.empty())
				{
					appended.push_back({ "packages: []", eol });
				}
				else
				{
					appended.push_back({ "packages:", eol });
					for (const std::string& package : manifest.Packages)
						appended.push_back({ "  - " + FormatYamlScalar(package), eol });
				}
			}
			else
			{
				const size_t contentEnd = BlockContentEnd(lines, packagesIndex, BlockEnd(lines, packagesIndex));
				size_t value = 0, comment = 0;
				MatchKeyLine(lines[packagesIndex].Text, "packages", nullptr, &value, &comment);
				bool existingEmpty = value >= comment || lines[packagesIndex].Text.compare(value, 2, "[]") == 0;
				for (size_t i = packagesIndex + 1; i < contentEnd; ++i)
				{
					if (!IsBlankOrComment(lines[i].Text))
					{
						const size_t firstNonWs = lines[i].Text.find_first_not_of(" \t");
						if (firstNonWs == std::string::npos || lines[i].Text.substr(firstNonWs) != "[]")
						{
							existingEmpty = false;
							break;
						}
					}
				}
				if (!(manifest.Packages.empty() && existingEmpty))
				{
					std::vector<TextLine> packages;
					if (manifest.Packages.empty())
					{
						packages.push_back({ "packages: []", eol });
					}
					else
					{
						packages.push_back({ "packages:", eol });
						for (const std::string& package : manifest.Packages)
							packages.push_back({ "  - " + FormatYamlScalar(package), eol });
					}
					edits.push_back({ packagesIndex, contentEnd - packagesIndex, std::move(packages) });
				}
			}

			if (FindTopLevelKey(lines, "plugins") != kNoLine || !manifest.Plugins.IsDefault())
				MergeManifestBlock(lines, edits, appended, "plugins", {
					{ "enabled", FormatStringList(manifest.Plugins.Enabled) },
					{ "shipped", FormatStringList(manifest.Plugins.Shipped) },
					{ "tolerate_missing", FormatStringList(manifest.Plugins.TolerateMissing) },
				}, eol);

			std::sort(edits.begin(), edits.end(), [](const TextEdit& left, const TextEdit& right)
			{
				if (left.Start != right.Start)
					return left.Start > right.Start;
				return left.Count > right.Count;
			});
			for (const TextEdit& edit : edits)
			{
				const auto begin = lines.begin() + static_cast<std::ptrdiff_t>(edit.Start);
				lines.erase(begin, begin + static_cast<std::ptrdiff_t>(edit.Count));
				lines.insert(lines.begin() + static_cast<std::ptrdiff_t>(edit.Start),
					edit.Replacement.begin(), edit.Replacement.end());
			}

			if (!appended.empty())
			{
				if (!lines.empty() && lines.back().Eol.empty())
					lines.back().Eol = eol;
				lines.insert(lines.end(), appended.begin(), appended.end());
			}
			for (size_t i = 0; i + 1 < lines.size(); ++i)
				if (lines[i].Eol.empty()) lines[i].Eol = eol;
			return JoinLines(lines);
		}

		bool ReadTextFile(const std::filesystem::path& path, std::string* out)
		{
			std::ifstream stream(path, std::ios::binary | std::ios::ate);
			const std::streamoff size = stream.tellg();
			if (size < 0 || static_cast<uint64_t>(size) > out->max_size()) return false;
			stream.seekg(0);
			std::string bytes(static_cast<size_t>(size), '\0');
			if (!stream.read(bytes.data(), size) || stream.peek() != std::char_traits<char>::eof() || stream.bad())
				return false;
			*out = std::move(bytes);
			return true;
		}

		bool WriteTextFile(const std::filesystem::path& path, const std::string& text,
			const std::string& expected, std::string* error)
		{
			namespace fs = std::filesystem;
			const auto fail = [&](const std::string& reason)
			{
				if (error) *error = reason + " · " + path.u8string();
				return false;
			};
			if (!path.parent_path().empty()) fs::create_directories(path.parent_path());
			// An exclusively created sibling directory gives the staged file and
			// any displaced original their own names on the destination volume.
			const auto folder = path.parent_path() / (".manifest-" + std::to_string(static_cast<uint64_t>(UUID())));
			if (!fs::create_directory(folder)) return fail("Cannot create manifest staging directory");
			struct Staging
			{
				fs::path Folder, File;
				~Staging()
				{
					std::error_code ec;
					fs::remove(File, ec);
					fs::remove(Folder, ec); // Keep a nonempty recovery directory.
				}
			} stage { folder, folder / "project.we.yaml" };
			const auto backup = folder / "original.yaml";
			const auto review = [&](const std::string& why)
			{
				return fail(why + ". Check retained original at " + backup.u8string());
			};
#ifdef _WIN32
			const HANDLE file = CreateFileW(stage.File.c_str(), GENERIC_WRITE, 0, nullptr,
				CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
			if (file == INVALID_HANDLE_VALUE) return fail("Cannot create staged manifest");
			DWORD written = 0;
			const bool complete = !text.empty() && text.size() <= MAXDWORD &&
				WriteFile(file, text.data(), static_cast<DWORD>(text.size()), &written, nullptr)
				&& written == text.size() && FlushFileBuffers(file);
			if (!CloseHandle(file) || !complete) return fail("Cannot flush staged manifest");
#else
			std::ofstream stream(stage.File, std::ios::binary);
			stream.write(text.data(), static_cast<std::streamsize>(text.size()));
			stream.close();
			if (!stream) return fail("Cannot flush staged manifest");
#endif
			std::string bytes, detail;
			ProjectManifest staged;
			if (!ReadTextFile(stage.File, &bytes) || bytes != text ||
				!ProjectManifest::Load(stage.File, &staged, &detail))
				return fail("Manifest read-back failed: " + detail);

			std::error_code ec;
			if (expected.empty())
			{
				// Even a creator that races this publication must keep its file.
#ifdef _WIN32
				if (!MoveFileExW(stage.File.c_str(), path.c_str(), MOVEFILE_WRITE_THROUGH))
					return fail("Cannot create manifest without replacing an existing file");
#else
				fs::create_hard_link(stage.File, path, ec);
				if (ec) return fail(ec.message());
#endif
				return true;
			}
			if (!ReadTextFile(path, &bytes) || bytes != expected)
				return fail("Manifest changed on disk during save. Draft retained");
#ifdef _WIN32
			const DWORD attributes = GetFileAttributesW(path.c_str());
			if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & (FILE_ATTRIBUTE_REPARSE_POINT |
				FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_READONLY)))
				return fail("Manifest is unavailable, linked or read-only");
			if (!ReplaceFileW(path.c_str(), stage.File.c_str(), backup.c_str(), 0, nullptr, nullptr))
			{
				const std::error_code reason(static_cast<int>(GetLastError()), std::system_category());
				// Windows can move the old name before a late replacement failure.
				// Restore only into an empty slot, never over a concurrent writer.
				if (fs::exists(backup, ec) && !MoveFileExW(backup.c_str(), path.c_str(), MOVEFILE_WRITE_THROUGH))
					return review("Manifest replacement failed: " + reason.message());
				return fail("Cannot replace manifest: " + reason.message());
			}
#elif defined(__linux__) && defined(SYS_renameat2)
			if (::syscall(SYS_renameat2, AT_FDCWD, stage.File.c_str(), AT_FDCWD, path.c_str(), 2) != 0)
				return fail("Cannot exchange manifest files");
			fs::rename(stage.File, backup, ec);
			if (ec)
			{
				const auto retained = stage.File;
				stage.File.clear();
				return fail("Check retained manifest at " + retained.u8string());
			}
#else
			return fail("This filesystem cannot safely replace a manifest");
#endif
			// Verify the actual displaced file, including an external save between
			// the last read and the atomic replacement. Never delete a racing edit.
			if (!ReadTextFile(backup, &bytes) || bytes != expected)
			{
#ifdef _WIN32
				if (ReadTextFile(path, &bytes) && bytes == text)
				{
					const auto displaced = folder / "uncommitted.yaml";
					if (ReplaceFileW(path.c_str(), backup.c_str(), displaced.c_str(), 0, nullptr, nullptr))
					{
						if (ReadTextFile(displaced, &bytes) && bytes == text)
							fs::remove(displaced, ec);
						else return fail("Review concurrent manifest at " + displaced.u8string());
						return fail("Manifest changed during replacement. External version restored");
					}
				}
#endif
				return review("Manifest changed during replacement");
			}
			if (!ReadTextFile(path, &bytes) || bytes != text)
				return review("Published manifest no longer matches the verified file");
			fs::remove(backup, ec);
			return true;
		}
	}

	bool ProjectManifest::Load(const std::filesystem::path& path, ProjectManifest* out, std::string* error)
	{
		if (!out)
		{
			if (error) *error = "null output manifest";
			return false;
		}
		try
		{
			std::string source;
			if (!ReadTextFile(path, &source))
			{
				if (error) *error = "cannot read manifest: " + path.u8string();
				return false;
			}
			const auto documents = YAML::LoadAll(source);
			if (documents.size() != 1)
			{
				if (error) *error = "expected one manifest document: " + path.u8string();
				return false;
			}
			const YAML::Node root = documents.front();
			if (!root || !root.IsMap())
			{
				if (error) *error = "manifest root must be a map: " + path.string();
				return false;
			}
			ProjectManifest manifest;
			manifest.Id = root["id"] ? root["id"].as<std::string>("") : "";
			manifest.Version = root["version"] ? root["version"].as<std::string>("1.0.0") : "1.0.0";
			manifest.DisplayName = root["display_name"] ? root["display_name"].as<std::string>("") : "";
			manifest.ContentRoot = root["content_root"] ? root["content_root"].as<std::string>("assets") : "assets";
			manifest.StartScene = root["start_scene"] ? root["start_scene"].as<std::string>("") : "";
			manifest.UiEntry = root["ui_entry"] ? root["ui_entry"].as<std::string>() : "";
			manifest.Renderer = root["renderer"] ? root["renderer"].as<std::string>("opengl") : "opengl";
			if (const YAML::Node packages = root["packages"])
			{
				if (packages.IsSequence())
				{
					for (const YAML::Node& item : packages)
						manifest.Packages.push_back(item.as<std::string>(""));
				}
			}
			if (const YAML::Node rendering = root["rendering"])
			{
				if (!rendering.IsMap())
				{
					if (error) *error = "manifest 'rendering' must be a map: " + path.string();
					return false;
				}
				auto readBool = [&rendering](const char* key, bool fallback)
				{
					return rendering[key] ? rendering[key].as<bool>(fallback) : fallback;
				};
				auto readU32 = [&rendering](const char* key, uint32_t fallback)
				{
					return rendering[key] ? rendering[key].as<uint32_t>(fallback) : fallback;
				};
				manifest.Rendering.Culling = readBool("culling", manifest.Rendering.Culling);
				manifest.Rendering.Shadows = readBool("shadows", manifest.Rendering.Shadows);
				manifest.Rendering.ShadowMapSize = readU32("shadow_map_size", manifest.Rendering.ShadowMapSize);
				manifest.Rendering.MaxDirectionalLights =
					readU32("max_directional_lights", manifest.Rendering.MaxDirectionalLights);
				manifest.Rendering.MaxPointLights =
					readU32("max_point_lights", manifest.Rendering.MaxPointLights);
				manifest.Rendering.GpuTiming = readBool("gpu_timing", manifest.Rendering.GpuTiming);
				manifest.Rendering.Vsync = readBool("vsync", manifest.Rendering.Vsync);
				const auto readWait = [&](const char* key, uint8_t& target)
				{
					const auto wait = rendering[key];
					if (!wait) return true;
					const uint32_t ms = wait.as<uint32_t>(UINT32_MAX);
					if (ms > RenderingSettings::MaxPresentWaitMs)
					{
						if (error) *error = std::string("rendering.") + key + " must be an integer in [0, 8]";
						return false;
					}
					target = static_cast<uint8_t>(ms);
					return true;
				};
				if (!readWait("opengl_present_wait_ms", manifest.Rendering.OpenGLPresentWaitMs) ||
					!readWait("vulkan_present_wait_ms", manifest.Rendering.VulkanPresentWaitMs))
					return false;
				manifest.Rendering.Instancing = readBool("instancing", manifest.Rendering.Instancing);
				manifest.Rendering.Anisotropy = readU32("anisotropy", manifest.Rendering.Anisotropy);
				manifest.Rendering.Msaa = readU32("msaa", manifest.Rendering.Msaa);
				if (rendering["render_scale"])
					manifest.Rendering.RenderScale =
						rendering["render_scale"].as<float>(manifest.Rendering.RenderScale);
			}
			if (const YAML::Node physics = root["physics"])
			{
				if (!physics.IsMap())
				{
					if (error) *error = "manifest 'physics' must be a map: " + path.string();
					return false;
				}
				if (physics["fixed_step_hz"])
					manifest.Physics.FixedStepHz = physics["fixed_step_hz"].as<uint32_t>(manifest.Physics.FixedStepHz);
				if (physics["gravity"])
					manifest.Physics.Gravity = physics["gravity"].as<float>(manifest.Physics.Gravity);
				if (physics["multithreaded"])
					manifest.Physics.Multithreaded = physics["multithreaded"].as<bool>(manifest.Physics.Multithreaded);
				if (const auto mode = physics["cloth_quality"])
				{
					const auto name = mode.as<std::string>("");
					if (name == "adaptive") manifest.Physics.Cloth.Mode = ClothQualityMode::Adaptive;
					else if (name == "full") manifest.Physics.Cloth.Mode = ClothQualityMode::Full;
					else if (name == "budget") manifest.Physics.Cloth.Mode = ClothQualityMode::Budget;
					else
					{
						if (error) *error = "physics.cloth_quality must be adaptive, full or budget";
						return false;
					}
				}
				if (physics["cloth_budget_ms"])
					manifest.Physics.Cloth.BudgetMs = physics["cloth_budget_ms"].as<float>(-1.f);

				if (const auto profiles = physics["collision_profiles"])
				{
					if (!profiles.IsSequence())
					{
						if (error) *error = "physics.collision_profiles must be a list";
						return false;
					}
					auto& target = manifest.Physics.Channels.Profiles;
					target.clear();
					for (const auto& item : profiles)
					{
						if (!item.IsMap() || item.size() != 4 || !item["name"] || !item["object_type"]
							|| !item["low"] || !item["high"])
						{
							if (error) *error = "expected collision profile name, object_type, low and high";
							return false;
						}
						const auto channel = item["object_type"].as<uint32_t>();
						if (channel >= CollisionChannelConfig::kMaxChannels)
						{
							if (error) *error = "collision profile object_type must be in [0, 63]";
							return false;
						}
						auto& profile = target.emplace_back();
						profile.Name = item["name"].as<std::string>();
						profile.ObjectType = static_cast<uint8_t>(channel);
						profile.Responses.Low = item["low"].as<uint64_t>();
						profile.Responses.High = item["high"].as<uint64_t>();
					}
				}
				if (const YAML::Node channelsNode = physics["channels"])
				{
					if (channelsNode.IsMap())
					{
						for (auto it = channelsNode.begin(); it != channelsNode.end(); ++it)
						{
							uint32_t idx = it->first.as<uint32_t>();
							if (idx < CollisionChannelConfig::kMaxChannels)
							{
								if (it->second.IsScalar())
								{
									manifest.Physics.Channels.SetChannelName(static_cast<uint8_t>(idx), it->second.as<std::string>());
								}
								else if (it->second.IsMap())
								{
									if (it->second["name"])
										manifest.Physics.Channels.SetChannelName(static_cast<uint8_t>(idx), it->second["name"].as<std::string>());
									if (it->second["type"])
									{
										std::string t = it->second["type"].as<std::string>();
										manifest.Physics.Channels.SetChannelType(static_cast<uint8_t>(idx),
											t == "trace" ? CollisionChannelType::Trace : CollisionChannelType::Object);
									}
								}
							}
						}
					}
				}
				if (const YAML::Node matrixNode = physics["matrix"])
				{
					if (matrixNode.IsMap())
					{
						for (auto it = matrixNode.begin(); it != matrixNode.end(); ++it)
						{
							uint32_t idx = it->first.as<uint32_t>();
							if (idx < CollisionChannelConfig::kMaxChannels)
							{
								if (it->second.IsMap())
								{
									if (it->second["low"])
										manifest.Physics.Channels.Matrix[idx].Low = it->second["low"].as<uint64_t>();
									if (it->second["high"])
										manifest.Physics.Channels.Matrix[idx].High = it->second["high"].as<uint64_t>();
								}
								else if (it->second.IsScalar())
								{
									uint32_t mask32 = it->second.as<uint32_t>();
									for (uint8_t b = 0; b < 32; ++b)
									{
										manifest.Physics.Channels.Matrix[idx].SetResponse(b,
											(mask32 & (1u << b)) ? CollisionResponse::Block : CollisionResponse::Ignore);
									}
								}
							}
						}
					}
				}
			}
			if (const YAML::Node streaming = root["streaming"])
			{
				if (!streaming.IsMap())
				{
					if (error) *error = "manifest 'streaming' must be a map: " + path.string();
					return false;
				}
				if (streaming["cell_size"])
					manifest.Streaming.CellSize = streaming["cell_size"].as<uint32_t>(manifest.Streaming.CellSize);
				if (streaming["plane"])
					manifest.Streaming.Plane = streaming["plane"].as<std::string>(manifest.Streaming.Plane);
				if (streaming["view_distance"])
					manifest.Streaming.ViewDistance = streaming["view_distance"].as<float>(manifest.Streaming.ViewDistance);
				if (streaming["unload_distance"])
					manifest.Streaming.UnloadDistance = streaming["unload_distance"].as<float>(manifest.Streaming.UnloadDistance);
				if (streaming["time_budget_ms"])
					manifest.Streaming.TimeBudgetMs = streaming["time_budget_ms"].as<float>(manifest.Streaming.TimeBudgetMs);
				if (streaming["async_io"])
					manifest.Streaming.AsyncIO = streaming["async_io"].as<bool>(manifest.Streaming.AsyncIO);
				if (streaming["max_concurrent_loads"])
					manifest.Streaming.MaxConcurrentLoads = streaming["max_concurrent_loads"].as<uint32_t>(manifest.Streaming.MaxConcurrentLoads);
			}
			if (const YAML::Node window = root["window"])
			{
				if (!window.IsMap())
				{
					if (error) *error = "manifest 'window' must be a map: " + path.string();
					return false;
				}
				if (window["title"])
					manifest.Window.Title = window["title"].as<std::string>(manifest.Window.Title);
				if (window["width"])
					manifest.Window.Width = window["width"].as<uint32_t>(manifest.Window.Width);
				if (window["height"])
					manifest.Window.Height = window["height"].as<uint32_t>(manifest.Window.Height);
				if (window["fullscreen"])
					manifest.Window.Fullscreen = window["fullscreen"].as<bool>(manifest.Window.Fullscreen);
				if (window["resizable"])
					manifest.Window.Resizable = window["resizable"].as<bool>(manifest.Window.Resizable);
			}
			if (const YAML::Node packaging = root["packaging"])
			{
				if (!packaging.IsMap())
				{
					if (error) *error = "manifest 'packaging' must be a map: " + path.string();
					return false;
				}
				if (packaging["default_profile"])
					manifest.Packaging.DefaultProfile = packaging["default_profile"].as<std::string>(manifest.Packaging.DefaultProfile);
				if (packaging["strip_source_textures"])
					manifest.Packaging.StripSourceTextures = packaging["strip_source_textures"].as<bool>(manifest.Packaging.StripSourceTextures);
				if (packaging["output_dir"])
					manifest.Packaging.OutputDir = packaging["output_dir"].as<std::string>(manifest.Packaging.OutputDir);
			}
			if (const YAML::Node input = root["input"])
			{
				if (!input.IsMap())
				{
					if (error) *error = "manifest 'input' must be a map: " + path.string();
					return false;
				}
				if (input["map_path"])
					manifest.Input.MapPath = input["map_path"].as<std::string>(manifest.Input.MapPath);
				if (input["default_deadzone"])
					manifest.Input.DefaultDeadZone = input["default_deadzone"].as<float>(manifest.Input.DefaultDeadZone);
				if (input["mouse_sensitivity"])
					manifest.Input.MouseSensitivity = input["mouse_sensitivity"].as<float>(manifest.Input.MouseSensitivity);
				if (input["invert_mouse_y"])
					manifest.Input.InvertMouseY = input["invert_mouse_y"].as<bool>(manifest.Input.InvertMouseY);
				if (input["pairing_mode"])
					manifest.Input.PairingMode = input["pairing_mode"].as<std::string>(manifest.Input.PairingMode);
				if (input["enable_gamepad"])
					manifest.Input.EnableGamepad = input["enable_gamepad"].as<bool>(manifest.Input.EnableGamepad);
			}
			if (const YAML::Node audio = root["audio"])
			{
				if (!audio.IsMap())
				{
					if (error) *error = "manifest 'audio' must be a map: " + path.string();
					return false;
				}
				if (audio["master_volume"])
					manifest.Audio.MasterVolume = audio["master_volume"].as<float>(manifest.Audio.MasterVolume);
				if (audio["music_volume"])
					manifest.Audio.MusicVolume = audio["music_volume"].as<float>(manifest.Audio.MusicVolume);
				if (audio["sfx_volume"])
					manifest.Audio.SfxVolume = audio["sfx_volume"].as<float>(manifest.Audio.SfxVolume);
				if (audio["voice_volume"])
					manifest.Audio.VoiceVolume = audio["voice_volume"].as<float>(manifest.Audio.VoiceVolume);
				if (audio["ui_volume"])
					manifest.Audio.UiVolume = audio["ui_volume"].as<float>(manifest.Audio.UiVolume);
				if (audio["ambience_volume"])
					manifest.Audio.AmbienceVolume = audio["ambience_volume"].as<float>(manifest.Audio.AmbienceVolume);
				if (audio["spatial_audio"])
					manifest.Audio.SpatialAudioEnabled = audio["spatial_audio"].as<bool>(manifest.Audio.SpatialAudioEnabled);
				if (audio["multi_ray_occlusion"])
					manifest.Audio.MultiRayOcclusion = audio["multi_ray_occlusion"].as<bool>(manifest.Audio.MultiRayOcclusion);
				if (audio["max_physical_voices"])
					manifest.Audio.MaxPhysicalVoices = audio["max_physical_voices"].as<uint32_t>(manifest.Audio.MaxPhysicalVoices);
				if (audio["doppler_scale"])
					manifest.Audio.DopplerScale = audio["doppler_scale"].as<float>(manifest.Audio.DopplerScale);
			}
			if (const YAML::Node navigation = root["navigation"])
			{
				if (!navigation.IsMap())
				{
					if (error) *error = "manifest 'navigation' must be a map: " + path.string();
					return false;
				}
				if (navigation["agent_radius"])
					manifest.Navigation.DefaultAgentRadius = navigation["agent_radius"].as<float>(manifest.Navigation.DefaultAgentRadius);
				if (navigation["agent_height"])
					manifest.Navigation.DefaultAgentHeight = navigation["agent_height"].as<float>(manifest.Navigation.DefaultAgentHeight);
				if (navigation["max_slope_deg"])
					manifest.Navigation.MaxClimbSlopeDeg = navigation["max_slope_deg"].as<float>(manifest.Navigation.MaxClimbSlopeDeg);
				if (navigation["step_height"])
					manifest.Navigation.StepHeight = navigation["step_height"].as<float>(manifest.Navigation.StepHeight);
				if (navigation["voxel_size"])
					manifest.Navigation.VoxelSize = navigation["voxel_size"].as<float>(manifest.Navigation.VoxelSize);
				if (navigation["auto_rebuild_on_load"])
					manifest.Navigation.AutoRebuildOnLoad = navigation["auto_rebuild_on_load"].as<bool>(manifest.Navigation.AutoRebuildOnLoad);
			}
			if (const YAML::Node scripting = root["scripting"])
			{
				if (!scripting.IsMap())
				{
					if (error) *error = "manifest 'scripting' must be a map: " + path.string();
					return false;
				}
				if (scripting["hot_reload"])
					manifest.Scripting.HotReloadEnabled = scripting["hot_reload"].as<bool>(manifest.Scripting.HotReloadEnabled);
				if (scripting["hot_reload_poll_ms"])
					manifest.Scripting.HotReloadPollIntervalMs = scripting["hot_reload_poll_ms"].as<uint32_t>(manifest.Scripting.HotReloadPollIntervalMs);
				if (scripting["sandbox_instruction_limit"])
					manifest.Scripting.SandboxInstructionLimit = scripting["sandbox_instruction_limit"].as<uint64_t>(manifest.Scripting.SandboxInstructionLimit);
				if (scripting["sandbox_time_limit_ms"])
					manifest.Scripting.SandboxTimeLimitMs = scripting["sandbox_time_limit_ms"].as<uint64_t>(manifest.Scripting.SandboxTimeLimitMs);
				if (scripting["generate_lua_stubs"])
					manifest.Scripting.GenerateLuaStubsOnStart = scripting["generate_lua_stubs"].as<bool>(manifest.Scripting.GenerateLuaStubsOnStart);
			}
			if (const YAML::Node localization = root["localization"])
			{
				if (!localization.IsMap())
				{
					if (error) *error = "manifest 'localization' must be a map: " + path.string();
					return false;
				}
				if (localization["default_locale"])
					manifest.Localization.DefaultLocale = localization["default_locale"].as<std::string>(manifest.Localization.DefaultLocale);
				if (localization["fallback_locale"])
					manifest.Localization.FallbackLocale = localization["fallback_locale"].as<std::string>(manifest.Localization.FallbackLocale);
				if (const YAML::Node locales = localization["supported_locales"])
				{
					if (!locales.IsSequence())
					{
						if (error) *error = "manifest 'localization.supported_locales' must be a list of strings: " + path.string();
						return false;
					}
					for (const YAML::Node& item : locales)
					{
						try
						{
							manifest.Localization.SupportedLocales.push_back(item.as<std::string>(""));
						}
						catch (const std::exception&)
						{
							if (error) *error = "manifest 'localization.supported_locales' must be a list of strings: " + path.string();
							return false;
						}
					}
				}
			}

			if (const YAML::Node imports = root["imports"])
			{
				if (!imports.IsMap())
				{
					if (error) *error = "manifest 'imports' must be a map: " + path.string();
					return false;
				}
				auto readBool = [&imports](const char* key, bool fallback)
				{
					return imports[key] ? imports[key].as<bool>(fallback) : fallback;
				};
				ModelImportSettings& target = manifest.ImportDefaults;
				if (imports["model.scale"])
					target.Scale = imports["model.scale"].as<float>(target.Scale);
				if (imports["model.up_axis"])
				{
					const std::string axis = imports["model.up_axis"].as<std::string>("Y");
					target.UpAxis = (axis == "Z" || axis == "z") ? 1 : 0;
					if (!(axis == "Z" || axis == "z" || axis == "Y" || axis == "y"))
						manifest.ImportDefaults.UpAxis = 2;
				}
				target.ExportMaterials = readBool("model.export_materials", target.ExportMaterials);
				target.ExportTextures = readBool("model.export_textures", target.ExportTextures);
				target.ImportAnimations = readBool("model.import_animations", target.ImportAnimations);
				target.ImportSkins = readBool("model.import_skins", target.ImportSkins);
				target.GenerateNormals = readBool("model.generate_normals", target.GenerateNormals);
				target.ReuseMaterials = readBool("model.reuse_materials", target.ReuseMaterials);
				target.ReuseTextures = readBool("model.reuse_textures", target.ReuseTextures);
				if (imports["model.animation_sample_rate"])
					target.AnimationSampleRate =
						imports["model.animation_sample_rate"].as<float>(target.AnimationSampleRate);
				if (imports["model.shared_material_folder"])
					target.SharedMaterialFolder =
						imports["model.shared_material_folder"].as<std::string>(target.SharedMaterialFolder);
			}
			if (const YAML::Node plugins = root["plugins"])
			{
				if (!plugins.IsMap())
				{
					if (error) *error = "manifest 'plugins' must be a map: " + path.string();
					return false;
				}
				const auto readIdList = [&plugins, &path](const char* key, std::vector<std::string>* out,
					std::string* listError) -> bool
				{
					const YAML::Node list = plugins[key];
					if (!list)
						return true;
					if (!list.IsSequence())
					{
						if (listError) *listError = std::string("manifest 'plugins.") + key
							+ "' must be a list of strings: " + path.string();
						return false;
					}
					for (const YAML::Node& item : list)
					{
						try
						{
							out->push_back(item.as<std::string>(""));
						}
						catch (const std::exception&)
						{
							if (listError) *listError = std::string("manifest 'plugins.") + key
								+ "' must be a list of strings: " + path.string();
							return false;
						}
					}
					return true;
				};
				if (!readIdList("enabled", &manifest.Plugins.Enabled, error)
					|| !readIdList("shipped", &manifest.Plugins.Shipped, error)
					|| !readIdList("tolerate_missing", &manifest.Plugins.TolerateMissing, error))
					return false;
			}
			if (!ValidateManifest(manifest, error))
				return false;
			*out = std::move(manifest);
			return true;
		}
		catch (const std::exception& exception)
		{
			if (error) *error = exception.what();
			return false;
		}
	}

	bool ProjectManifest::Save(const std::filesystem::path& path, const ProjectManifest& manifest, std::string* error)
	{
		try
		{
			std::string existing;
			if (std::filesystem::exists(path) && (!ReadTextFile(path, &existing) || existing.empty()))
			{
				if (error) *error = "cannot read existing manifest: " + path.u8string();
				return false;
			}
			return SaveIfUnchanged(path, manifest, existing, error);
		}
		catch (const std::exception& exception)
		{
			if (error) *error = exception.what();
			return false;
		}
	}

	bool ProjectManifest::SaveIfUnchanged(const std::filesystem::path& path, const ProjectManifest& manifest,
		const std::string& expectedBytes, std::string* error)
	{
		ProjectManifest copy = manifest;
		if (!ValidateManifest(copy, error)) return false;
		try
		{
			if (!expectedBytes.empty())
			{
				const auto documents = YAML::LoadAll(expectedBytes);
				if (documents.size() != 1 || !documents.front().IsMap())
				{
					if (error) *error = "existing manifest is not a single YAML map: " + path.u8string();
					return false;
				}
				const bool bom = expectedBytes.compare(0, 3, "\xEF\xBB\xBF") == 0;
				const auto prefix = bom ? expectedBytes.substr(0, 3) : std::string();
				const auto text = MergeManifestText(bom ? expectedBytes.substr(3) : expectedBytes, copy);
				return WriteTextFile(path, prefix + text, expectedBytes, error);
			}

			YAML::Emitter out;
			out << YAML::Comment("WorldEngine project manifest (project.we.yaml).");
			out << YAML::Comment("content_root: <directory>; start_scene: <level>.");
			out << YAML::Comment("renderer: opengl | vulkan.");
			out << YAML::Comment("physics: fixed_step_hz and related settings.");
			out << YAML::BeginMap;
			out << YAML::Key << "id" << YAML::Value << copy.Id;
			out << YAML::Key << "version" << YAML::Value << copy.Version;
			if (!copy.DisplayName.empty())
				out << YAML::Key << "display_name" << YAML::Value << copy.DisplayName;
			out << YAML::Key << "content_root" << YAML::Value << copy.ContentRoot.generic_string();
			out << YAML::Key << "start_scene" << YAML::Value << copy.StartScene;
			if (!copy.UiEntry.empty())
				out << YAML::Key << "ui_entry" << YAML::Value << copy.UiEntry;
			out << YAML::Key << "renderer" << YAML::Value << copy.Renderer;
			out << YAML::Key << "rendering" << YAML::Value << YAML::BeginMap;
			for (const std::string& comment : BlockComments("rendering"))
				out << YAML::Comment(comment);
			out << YAML::Key << "culling" << YAML::Value << copy.Rendering.Culling;
			out << YAML::Key << "shadows" << YAML::Value << copy.Rendering.Shadows;
			out << YAML::Key << "shadow_map_size" << YAML::Value << copy.Rendering.ShadowMapSize;
			out << YAML::Key << "max_directional_lights" << YAML::Value << copy.Rendering.MaxDirectionalLights;
			out << YAML::Key << "max_point_lights" << YAML::Value << copy.Rendering.MaxPointLights;
			out << YAML::Key << "gpu_timing" << YAML::Value << copy.Rendering.GpuTiming;
			out << YAML::Key << "vsync" << YAML::Value << copy.Rendering.Vsync;
			if (copy.Rendering.OpenGLPresentWaitMs)
				out << YAML::Key << "opengl_present_wait_ms" << YAML::Value << unsigned(copy.Rendering.OpenGLPresentWaitMs);
			if (copy.Rendering.VulkanPresentWaitMs)
				out << YAML::Key << "vulkan_present_wait_ms" << YAML::Value << unsigned(copy.Rendering.VulkanPresentWaitMs);
			out << YAML::Key << "instancing" << YAML::Value << copy.Rendering.Instancing;
			out << YAML::Key << "anisotropy" << YAML::Value << copy.Rendering.Anisotropy;
			out << YAML::Key << "msaa" << YAML::Value << copy.Rendering.Msaa;
			out << YAML::Key << "render_scale" << YAML::Value << copy.Rendering.RenderScale;
			out << YAML::EndMap;
			out << YAML::Key << "physics" << YAML::Value << YAML::BeginMap;
			for (const std::string& comment : BlockComments("physics"))
				out << YAML::Comment(comment);
			out << YAML::Key << "fixed_step_hz" << YAML::Value << copy.Physics.FixedStepHz;
			out << YAML::Key << "gravity" << YAML::Value << copy.Physics.Gravity;
			out << YAML::Key << "multithreaded" << YAML::Value << copy.Physics.Multithreaded;
			out << YAML::Key << "cloth_quality" << YAML::Value << ClothQualityName(copy.Physics.Cloth.Mode);
			out << YAML::Key << "cloth_budget_ms" << YAML::Value << copy.Physics.Cloth.BudgetMs;
			if (copy.Physics.Channels.Profiles != CollisionChannelConfig::Default().Profiles)
			{
				out << YAML::Key << "collision_profiles" << YAML::Value;
				EmitCollisionProfiles(out, copy.Physics.Channels.Profiles);
			}
			if (!copy.Physics.Channels.IsDefault())
			{
				out << YAML::Key << "channels" << YAML::Value << YAML::BeginMap;
				for (size_t i = 0; i < CollisionChannelConfig::kMaxChannels; ++i)
				{
					if (HasChannelData(copy.Physics.Channels, i))
					{
						out << YAML::Key << i << YAML::Value << YAML::BeginMap;
						out << YAML::Key << "name" << YAML::Value << copy.Physics.Channels.ChannelNames[i];
						out << YAML::Key << "type" << YAML::Value << (copy.Physics.Channels.ChannelTypes[i] == CollisionChannelType::Trace ? "trace" : "object");
						out << YAML::EndMap;
					}
				}
				out << YAML::EndMap;

				out << YAML::Key << "matrix" << YAML::Value << YAML::BeginMap;
				for (size_t i = 0; i < CollisionChannelConfig::kMaxChannels; ++i)
				{
					if (HasChannelData(copy.Physics.Channels, i))
					{
						out << YAML::Key << i << YAML::Value << YAML::BeginMap;
						out << YAML::Key << "low" << YAML::Value << copy.Physics.Channels.Matrix[i].Low;
						out << YAML::Key << "high" << YAML::Value << copy.Physics.Channels.Matrix[i].High;
						out << YAML::EndMap;
					}
				}
				out << YAML::EndMap;
			}
			out << YAML::EndMap;
			if (ModelImportSettings::Hash(copy.ImportDefaults)
				!= ModelImportSettings::Hash(ModelImportSettings::Default()))
			{
				out << YAML::Key << "imports" << YAML::Value << YAML::BeginMap;
				for (const std::string& comment : BlockComments("imports"))
					out << YAML::Comment(comment);
				const ModelImportSettings& imports = copy.ImportDefaults;
				out << YAML::Key << "model.scale" << YAML::Value << imports.Scale;
				out << YAML::Key << "model.up_axis" << YAML::Value << (imports.UpAxis == 1 ? "Z" : "Y");
				out << YAML::Key << "model.export_materials" << YAML::Value << imports.ExportMaterials;
				out << YAML::Key << "model.export_textures" << YAML::Value << imports.ExportTextures;
				out << YAML::Key << "model.import_animations" << YAML::Value << imports.ImportAnimations;
				out << YAML::Key << "model.import_skins" << YAML::Value << imports.ImportSkins;
				out << YAML::Key << "model.generate_normals" << YAML::Value << imports.GenerateNormals;
				out << YAML::Key << "model.reuse_materials" << YAML::Value << imports.ReuseMaterials;
				out << YAML::Key << "model.reuse_textures" << YAML::Value << imports.ReuseTextures;
				out << YAML::Key << "model.animation_sample_rate" << YAML::Value << imports.AnimationSampleRate;
				out << YAML::Key << "model.shared_material_folder" << YAML::Value << imports.SharedMaterialFolder;
				out << YAML::EndMap;
			}
			if (!copy.Streaming.IsDefault())
			{
				out << YAML::Key << "streaming" << YAML::Value << YAML::BeginMap;
				for (const std::string& comment : BlockComments("streaming"))
					out << YAML::Comment(comment);
				out << YAML::Key << "cell_size" << YAML::Value << copy.Streaming.CellSize;
				out << YAML::Key << "plane" << YAML::Value << copy.Streaming.Plane;
				out << YAML::Key << "view_distance" << YAML::Value << copy.Streaming.ViewDistance;
				out << YAML::Key << "unload_distance" << YAML::Value << copy.Streaming.UnloadDistance;
				out << YAML::Key << "time_budget_ms" << YAML::Value << copy.Streaming.TimeBudgetMs;
				out << YAML::Key << "async_io" << YAML::Value << copy.Streaming.AsyncIO;
				out << YAML::Key << "max_concurrent_loads" << YAML::Value << copy.Streaming.MaxConcurrentLoads;
				out << YAML::EndMap;
			}
			if (!copy.Window.IsDefault())
			{
				out << YAML::Key << "window" << YAML::Value << YAML::BeginMap;
				for (const std::string& comment : BlockComments("window"))
					out << YAML::Comment(comment);
				out << YAML::Key << "title" << YAML::Value << copy.Window.Title;
				out << YAML::Key << "width" << YAML::Value << copy.Window.Width;
				out << YAML::Key << "height" << YAML::Value << copy.Window.Height;
				out << YAML::Key << "fullscreen" << YAML::Value << copy.Window.Fullscreen;
				out << YAML::Key << "resizable" << YAML::Value << copy.Window.Resizable;
				out << YAML::EndMap;
			}
			if (!copy.Packaging.IsDefault())
			{
				out << YAML::Key << "packaging" << YAML::Value << YAML::BeginMap;
				for (const std::string& comment : BlockComments("packaging"))
					out << YAML::Comment(comment);
				out << YAML::Key << "default_profile" << YAML::Value << copy.Packaging.DefaultProfile;
				out << YAML::Key << "strip_source_textures" << YAML::Value << copy.Packaging.StripSourceTextures;
				out << YAML::Key << "output_dir" << YAML::Value << copy.Packaging.OutputDir;
				out << YAML::EndMap;
			}
			if (!copy.Input.IsDefault())
			{
				out << YAML::Key << "input" << YAML::Value << YAML::BeginMap;
				for (const std::string& comment : BlockComments("input"))
					out << YAML::Comment(comment);
				out << YAML::Key << "map_path" << YAML::Value << copy.Input.MapPath;
				out << YAML::Key << "default_deadzone" << YAML::Value << copy.Input.DefaultDeadZone;
				out << YAML::Key << "mouse_sensitivity" << YAML::Value << copy.Input.MouseSensitivity;
				out << YAML::Key << "invert_mouse_y" << YAML::Value << copy.Input.InvertMouseY;
				out << YAML::Key << "pairing_mode" << YAML::Value << copy.Input.PairingMode;
				out << YAML::Key << "enable_gamepad" << YAML::Value << copy.Input.EnableGamepad;
				out << YAML::EndMap;
			}
			if (!copy.Audio.IsDefault())
			{
				out << YAML::Key << "audio" << YAML::Value << YAML::BeginMap;
				for (const std::string& comment : BlockComments("audio"))
					out << YAML::Comment(comment);
				out << YAML::Key << "master_volume" << YAML::Value << copy.Audio.MasterVolume;
				out << YAML::Key << "music_volume" << YAML::Value << copy.Audio.MusicVolume;
				out << YAML::Key << "sfx_volume" << YAML::Value << copy.Audio.SfxVolume;
				out << YAML::Key << "voice_volume" << YAML::Value << copy.Audio.VoiceVolume;
				out << YAML::Key << "ui_volume" << YAML::Value << copy.Audio.UiVolume;
				out << YAML::Key << "ambience_volume" << YAML::Value << copy.Audio.AmbienceVolume;
				out << YAML::Key << "spatial_audio" << YAML::Value << copy.Audio.SpatialAudioEnabled;
				out << YAML::Key << "multi_ray_occlusion" << YAML::Value << copy.Audio.MultiRayOcclusion;
				out << YAML::Key << "max_physical_voices" << YAML::Value << copy.Audio.MaxPhysicalVoices;
				out << YAML::Key << "doppler_scale" << YAML::Value << copy.Audio.DopplerScale;
				out << YAML::EndMap;
			}
			if (!copy.Navigation.IsDefault())
			{
				out << YAML::Key << "navigation" << YAML::Value << YAML::BeginMap;
				for (const std::string& comment : BlockComments("navigation"))
					out << YAML::Comment(comment);
				out << YAML::Key << "agent_radius" << YAML::Value << copy.Navigation.DefaultAgentRadius;
				out << YAML::Key << "agent_height" << YAML::Value << copy.Navigation.DefaultAgentHeight;
				out << YAML::Key << "max_slope_deg" << YAML::Value << copy.Navigation.MaxClimbSlopeDeg;
				out << YAML::Key << "step_height" << YAML::Value << copy.Navigation.StepHeight;
				out << YAML::Key << "voxel_size" << YAML::Value << copy.Navigation.VoxelSize;
				out << YAML::Key << "auto_rebuild_on_load" << YAML::Value << copy.Navigation.AutoRebuildOnLoad;
				out << YAML::EndMap;
			}
			if (!copy.Scripting.IsDefault())
			{
				out << YAML::Key << "scripting" << YAML::Value << YAML::BeginMap;
				for (const std::string& comment : BlockComments("scripting"))
					out << YAML::Comment(comment);
				out << YAML::Key << "hot_reload" << YAML::Value << copy.Scripting.HotReloadEnabled;
				out << YAML::Key << "hot_reload_poll_ms" << YAML::Value << copy.Scripting.HotReloadPollIntervalMs;
				out << YAML::Key << "sandbox_instruction_limit" << YAML::Value << copy.Scripting.SandboxInstructionLimit;
				out << YAML::Key << "sandbox_time_limit_ms" << YAML::Value << copy.Scripting.SandboxTimeLimitMs;
				out << YAML::Key << "generate_lua_stubs" << YAML::Value << copy.Scripting.GenerateLuaStubsOnStart;
				out << YAML::EndMap;
			}
			if (!copy.Localization.IsDefault())
			{
				out << YAML::Key << "localization" << YAML::Value << YAML::BeginMap;
				for (const std::string& comment : BlockComments("localization"))
					out << YAML::Comment(comment);
				out << YAML::Key << "default_locale" << YAML::Value << copy.Localization.DefaultLocale;
				out << YAML::Key << "fallback_locale" << YAML::Value << copy.Localization.FallbackLocale;
				if (!copy.Localization.SupportedLocales.empty())
				{
					out << YAML::Key << "supported_locales" << YAML::Value << YAML::BeginSeq;
					for (const std::string& locale : copy.Localization.SupportedLocales)
						out << locale;
					out << YAML::EndSeq;
				}
				out << YAML::EndMap;
			}
			out << YAML::Key << "packages" << YAML::Value;
			if (copy.Packages.empty())
			{
				out << YAML::Flow << YAML::BeginSeq << YAML::EndSeq << YAML::Block;
			}
			else
			{
				out << YAML::BeginSeq;
				for (const std::string& package : copy.Packages)
					out << package;
				out << YAML::EndSeq;
			}
			if (!copy.Plugins.IsDefault())
			{
				out << YAML::Key << "plugins" << YAML::Value << YAML::BeginMap;
				for (const std::string& comment : BlockComments("plugins"))
					out << YAML::Comment(comment);
				const auto emitIdList = [&out](const char* key, const std::vector<std::string>& ids)
				{
					if (ids.empty())
						return;
					out << YAML::Key << key << YAML::Value << YAML::BeginSeq;
					for (const std::string& id : ids)
						out << id;
					out << YAML::EndSeq;
				};
				emitIdList("enabled", copy.Plugins.Enabled);
				emitIdList("shipped", copy.Plugins.Shipped);
				emitIdList("tolerate_missing", copy.Plugins.TolerateMissing);
				out << YAML::EndMap;
			}
			out << YAML::EndMap;

			return WriteTextFile(path, std::string(out.c_str()) + '\n', expectedBytes, error);
		}
		catch (const std::exception& exception)
		{
			if (error) *error = exception.what();
			return false;
		}
	}

	std::filesystem::path ProjectManifest::ResolveContentRoot(const std::filesystem::path& manifestPath) const
	{
		const std::filesystem::path base = std::filesystem::absolute(manifestPath).parent_path();
		return (base / ContentRoot).lexically_normal();
	}

	bool ProjectManifest::Locate(const std::filesystem::path& workingDirectory, std::filesystem::path* manifestPath)
	{
		std::error_code ec;
		const std::filesystem::path workingManifest = workingDirectory / "project.we.yaml";
		// A shortcut can supply an unrelated working directory. A published
		// game stays anchored to its own project. Conversely, an explicit dev
		// project must not inherit the release manifest from the launch cwd.
		if (std::filesystem::is_regular_file(workingManifest, ec) &&
			!std::filesystem::is_regular_file(World::Paths::ProjectFile("network.role"), ec) &&
			!std::filesystem::is_regular_file(World::Paths::ProjectFile("runtime.package"), ec) &&
			!std::filesystem::is_regular_file(workingDirectory / "runtime.package", ec))
		{
			if (manifestPath)
				*manifestPath = workingManifest;
			return true;
		}
		const std::filesystem::path projectManifest = World::Paths::ProjectFile("project.we.yaml");
		if (std::filesystem::is_regular_file(projectManifest, ec))
		{
			if (manifestPath)
				*manifestPath = projectManifest;
			return true;
		}
		return false;
	}
}
