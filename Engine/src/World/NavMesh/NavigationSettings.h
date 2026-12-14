#pragma once

#include "World/Asset/ProjectManifest.h"
#include "World/Core/Export.h"
#include "World/NavMesh/NavMesh.h"

#include <cstdint>
#include <filesystem>

namespace World
{
	class WLD_API NavigationSettings
	{
	public:
		static void Apply(const Asset::ProjectManifest& manifest);
		static bool LoadFromProject(const std::filesystem::path& workingDirectory);
		static void Set(const Asset::NavigationSettingsData& settings);
		static const Asset::NavigationSettingsData& Get();
		static void ResetToDefaults();
		static uint64_t Generation();
		static NavMeshBakeSettings ToBakeSettings();
	};
}
