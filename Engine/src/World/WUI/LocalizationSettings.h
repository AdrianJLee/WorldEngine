#pragma once

#include "World/Asset/ProjectManifest.h"
#include "World/Core/Export.h"

#include <cstdint>
#include <filesystem>

namespace World
{
	class WLD_API LocalizationSettings
	{
	public:
		static void Apply(const Asset::ProjectManifest& manifest);
		static bool LoadFromProject(const std::filesystem::path& workingDirectory);
		static void Set(const Asset::LocalizationSettingsData& settings);
		static const Asset::LocalizationSettingsData& Get();
		static void ResetToDefaults();
		static uint64_t Generation();
	};
}
