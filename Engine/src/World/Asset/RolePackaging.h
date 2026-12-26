#pragma once

#include "World/Core/Export.h"

#include <filesystem>
#include <string>

namespace World { class WorldContext; }

namespace World::Asset
{
	// A partially copied package must not be mistaken for a development project.
	WLD_API bool HasNetworkPackage(const std::filesystem::path& root);

	// Creates the content of a new, empty staging directory. The publisher
	// supplies the matching host, runtime and game binaries separately.
	WLD_API bool CookNetworkRole(const std::filesystem::path& project, const std::filesystem::path& output,
		const std::string& role, const std::string& startScene, std::string* error);

	// A null role accepts client/host. Ordinary development projects pass through.
	WLD_API bool ValidateNetworkRole(WorldContext& context, const std::filesystem::path& project,
		const char* role, std::string* error);
}
