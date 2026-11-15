#pragma once

#include "World/Asset/ProjectManifest.h"

namespace World
{
	//
	//
	class WLD_API RenderSettings
	{
	public:
		static void Apply(const Asset::ProjectManifest& manifest);
		static bool LoadFromProject(const std::filesystem::path& workingDirectory);
		static void Set(const Asset::RenderingSettings& settings);
		static const Asset::RenderingSettings& Get();
		static void ResetToDefaults();

		static bool CullingEnabled();
		static bool ShadowsEnabled();
		static bool VsyncEnabled();
		static float RenderScale();
		//
		static uint32_t Msaa();
	};
}
