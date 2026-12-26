#pragma once

#include "World/Plugins/PluginManifest.h"
#include "World/Core/Export.h"

#include <cstddef>
#include <filesystem>
#include <string>
#include <vector>

//
//

namespace World::Plugins
{
	struct PluginPackage
	{
		PluginManifest Manifest;
		std::filesystem::path LibraryPath;
		bool LibraryFound = false;
	};

	WLD_API bool DiscoverPluginPackages(const std::filesystem::path& enginePluginsRoot,
		const std::filesystem::path& projectPluginsRoot,
		const std::vector<std::filesystem::path>& devBinaryRoots,
		std::vector<PluginPackage>* out, std::vector<std::string>* diagnostics);

	struct PluginPackRequest
	{
		std::filesystem::path EnginePluginsRoot;
		std::filesystem::path ProjectPluginsRoot;
		std::vector<std::filesystem::path> DevBinaryRoots;
		std::filesystem::path ContentRoot;
		std::filesystem::path PublishDir;
		std::vector<std::string> Enabled;
		std::vector<std::string> TolerateMissing;
		bool CopyLibraries = true;
	};

	//   `[plugins] shipped=<id,id|none> skipped=<id,id|none> missing-references=<n>`
	struct PluginPackResult
	{
		bool Ok = false;
		std::string Error;
		std::vector<std::string> Shipped;
		std::vector<std::string> Skipped;
		std::vector<std::string> Diagnostics;
		std::vector<std::string> Warnings;
		size_t MissingReferences = 0;
		size_t CopiedLibraries = 0;
		size_t ComponentReferences = 0;
		size_t AssetTypeReferences = 0;
		size_t ImporterReferences = 0;
		size_t ScriptReferences = 0;
		size_t RenderHookReferences = 0;
		std::string SummaryLine;
	};

	WLD_API PluginPackResult PackagePlugins(const PluginPackRequest& request);

	// Engine-internal role cook. Only Enabled and their dependencies ship.
	// Check references against the original sources selected by this role.
	struct ExplicitPluginSelection
	{
		std::vector<std::filesystem::path> ContentFiles;
		std::string (*Validate)(const PluginPackage&) = nullptr;
	};

	PluginPackResult PackagePlugins(const PluginPackRequest& request, const ExplicitPluginSelection* selection);
}
