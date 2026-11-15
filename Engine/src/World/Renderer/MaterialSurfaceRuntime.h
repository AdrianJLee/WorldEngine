#pragma once

#include "World/Core/Export.h"
#include "World/Renderer/MaterialSurface.h"

#include <cstddef>
#include <string>

namespace World
{
	//
	//
	//
	class WLD_API MaterialSurfaceRuntime
	{
	public:
		struct InstallResult
		{
			bool Success = false;
			size_t Pipelines = 0;
			bool ReplacedExisting = false;
			std::string Error;
		};

		static InstallResult Install(const std::string& key, const SurfaceArtifact& artifact);
		static bool Uninstall(const std::string& key);
		static bool HasPipeline(const std::string& key);
		static size_t PublishedVersion(const std::string& key);
		static size_t InstalledKeyCount();
		static size_t PublishCount();
		static void Shutdown();
	};
}
