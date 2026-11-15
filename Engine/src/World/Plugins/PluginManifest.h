#pragma once

#include "World/Core/Export.h"

#include "World/Plugins/PluginTypes.h"
#include "World/Plugins/WePluginApi.h"

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace World::Plugins
{
#if defined(_WIN32)
	constexpr const char* kPluginLibraryExtension = ".dll";
#else
	constexpr const char* kPluginLibraryExtension = ".so";
#endif

	//
	struct PluginContribution
	{
		PluginContributionFace Face = PluginContributionFace::Component;
		std::string Id;
		std::vector<std::string> Extensions;
	};

	//
	struct WLD_API PluginManifest
	{
		std::string Id;
		std::string Name;
		std::string Version = "1.0.0";
		std::string Publisher;
		std::string Signature;

		uint32_t Abi = WE_PLUGIN_ABI_VERSION;
		std::string Entry = WE_PLUGIN_QUERY_SYMBOL;

		std::string Engine;
		uint32_t EngineMinMajor = 0;
		uint32_t EngineMinMinor = 0;

		std::vector<std::string> Depends;
		std::vector<std::string> Provides;
		std::vector<std::string> Overrides;
		std::vector<PluginContribution> Contributions;
		PluginShipPolicy Ship = PluginShipPolicy::Auto;

		PluginScope Scope = PluginScope::Engine;
		bool HasScopeField = false;

		std::filesystem::path Root;          // <...>/plugins/<name>
		std::filesystem::path ManifestPath;  // <Root>/plugin.we.yaml
		std::filesystem::path LibraryPath;

		static bool Load(const std::filesystem::path& manifestPath, PluginScope locationScope,
			PluginManifest* out, std::string* error);
	};

	//
	WLD_API const char* HostEngineVersion();
	WLD_API bool HostEngineSatisfies(uint32_t minimumMajor, uint32_t minimumMinor);
}
