#include "wldpch.h"
#include "World/WUI/LocalizationSettings.h"
#include "World/Core/EngineHostMode.h"
#include "World/WUI/WuiLocalization.h"

#include <atomic>
#include <cstdlib>
#include <filesystem>

namespace World
{
	namespace
	{
		Asset::LocalizationSettingsData& Store()
		{
			static Asset::LocalizationSettingsData settings;
			return settings;
		}

		std::atomic<uint64_t>& GenerationStore()
		{
			static std::atomic<uint64_t> generation{ 0 };
			return generation;
		}

		void SyncToRuntime(const Asset::LocalizationSettingsData& settings)
		{
			Wui::SetFallbackLanguage(settings.FallbackLocale);
			if (EngineEnvironment::IsEditor())
				return;
			const char* envLang = std::getenv("WLD_LANG");
			if ((envLang == nullptr || envLang[0] == '\0') && !settings.DefaultLocale.empty())
			{
				if (Wui::GetLanguage() != settings.DefaultLocale)
					Wui::SetLanguage(settings.DefaultLocale);
			}
		}
	}

	void LocalizationSettings::Apply(const Asset::ProjectManifest& manifest)
	{
		Store() = manifest.Localization;
		GenerationStore().fetch_add(1, std::memory_order_relaxed);
		SyncToRuntime(Store());
	}

	bool LocalizationSettings::LoadFromProject(const std::filesystem::path& workingDirectory)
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
			WLD_CORE_WARN("LocalizationSettings: Failed to load project manifest, using defaults ({0}): {1}",
				manifestPath.string(), error);
			ResetToDefaults();
			return false;
		}
		Apply(manifest);
		return true;
	}

	void LocalizationSettings::Set(const Asset::LocalizationSettingsData& settings)
	{
		Store() = settings;
		GenerationStore().fetch_add(1, std::memory_order_relaxed);
		SyncToRuntime(Store());
	}

	const Asset::LocalizationSettingsData& LocalizationSettings::Get()
	{
		return Store();
	}

	void LocalizationSettings::ResetToDefaults()
	{
		Store() = Asset::LocalizationSettingsData {};
		GenerationStore().fetch_add(1, std::memory_order_relaxed);
		SyncToRuntime(Store());
	}

	uint64_t LocalizationSettings::Generation()
	{
		return GenerationStore().load(std::memory_order_relaxed);
	}
}
