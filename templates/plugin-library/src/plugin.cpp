// {{PluginName}} - C++ library plugin ({{PluginScope}} scope).
//
// Exposes reusable C++ functions through the plugin ABI. Prefer POD signatures across the
// boundary; this plugin depends only on World/Plugins/WePluginApi.h and does not link World.
#include "World/Plugins/WePluginApi.h"

#include <cstdint>
#include <cstring>

#if defined(_WIN32)
#  define WE_PLUGIN_EXPORT extern "C" __declspec(dllexport)
#else
#  define WE_PLUGIN_EXPORT extern "C" __attribute__((visibility("default")))
#endif

namespace
{
	using namespace World::Plugins;

	constexpr const char* kPluginId = "{{PluginId}}";
	constexpr const char* kPluginName = "{{PluginName}}";
	constexpr const char* kExportName = "{{PluginDir}}.ping";

	uint32_t Ping()
	{
		return 1;
	}

	bool Register(World::WorldContext&, const WeHostApi& host)
	{
		if (host.Log && host.UserData)
			host.Log(host.UserData, WePluginLogInfo, "registered cxx.exports");
		return true;
	}

	void Unregister(World::WorldContext&)
	{
	}

	const char* const kProvides[] = { "cxx.exports" };
	const WePluginExport kExports[] =
	{
		{ kExportName, 1, reinterpret_cast<void*>(&Ping) },
	};

	WePlugin MakePlugin()
	{
		WePlugin plugin;
		plugin.Id = kPluginId;
		plugin.Name = kPluginName;
		plugin.Version = "1.0.0";
		plugin.MinEngineVersion = ">=2.0";
		plugin.Provides = kProvides;
		plugin.ProvidesCount = 1;
		plugin.Exports = kExports;
		plugin.ExportCount = 1;
		plugin.Register = &Register;
		plugin.Unregister = &Unregister;
		return plugin;
	}
}

WE_PLUGIN_EXPORT const WePlugin* WePluginQuery(uint32_t hostAbiVersion)
{
	if (hostAbiVersion != WE_PLUGIN_ABI_VERSION)
		return nullptr;
	static const WePlugin plugin = MakePlugin();
	return &plugin;
}
