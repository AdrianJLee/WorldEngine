#include "wldpch.h"
#include "World/Gameplay/Framework/InputSettings.h"
#include "World/Gameplay/Runtime/GameApp.h"

#include <atomic>
#include <filesystem>

namespace World
{
	namespace
	{
		Asset::InputSettingsData& Store()
		{
			static Asset::InputSettingsData settings;
			return settings;
		}

		std::atomic<uint64_t>& GenerationStore()
		{
			static std::atomic<uint64_t> generation{ 0 };
			return generation;
		}

		void SyncToRuntime(const Asset::InputSettingsData& settings)
		{
			if (Gameplay::GameApp* app = Gameplay::GameApp::TryGet())
			{
				auto& input = app->Input();
				input.SetPairingMode(settings.PairingMode == "explicit"
					? Gameplay::DevicePairingMode::Explicit
					: Gameplay::DevicePairingMode::AutoClaim);
				input.SetMouseSensitivity(settings.MouseSensitivity);
				input.SetInvertMouseY(settings.InvertMouseY);
				input.SetDefaultDeadZone(settings.DefaultDeadZone);
				input.SetGamepadEnabled(settings.EnableGamepad);
			}
		}
	}

	void InputSettings::Apply(const Asset::ProjectManifest& manifest)
	{
		Store() = manifest.Input;
		GenerationStore().fetch_add(1, std::memory_order_relaxed);
		SyncToRuntime(Store());
	}

	bool InputSettings::LoadFromProject(const std::filesystem::path& workingDirectory)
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
			WLD_CORE_WARN("InputSettings: Failed to load project manifest, using defaults ({0}): {1}",
				manifestPath.string(), error);
			ResetToDefaults();
			return false;
		}
		Apply(manifest);
		return true;
	}

	void InputSettings::Set(const Asset::InputSettingsData& settings)
	{
		Store() = settings;
		GenerationStore().fetch_add(1, std::memory_order_relaxed);
		SyncToRuntime(Store());
	}

	const Asset::InputSettingsData& InputSettings::Get()
	{
		return Store();
	}

	void InputSettings::ResetToDefaults()
	{
		Store() = Asset::InputSettingsData {};
		GenerationStore().fetch_add(1, std::memory_order_relaxed);
		SyncToRuntime(Store());
	}

	uint64_t InputSettings::Generation()
	{
		return GenerationStore().load(std::memory_order_relaxed);
	}
}
