#pragma once

#include "World/Asset/ProjectManifest.h"
#include "World/Core/Export.h"

#include <cstdint>
#include <filesystem>

namespace World
{
	class WLD_API StreamingSettings
	{
	public:
		static void Apply(const Asset::ProjectManifest& manifest);
		static bool LoadFromProject(const std::filesystem::path& workingDirectory);
		static void Set(const Asset::StreamingSettings& settings);
		static const Asset::StreamingSettings& Get();
		static void ResetToDefaults();
		static uint64_t Generation();
	};
}
