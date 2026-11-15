// {{PluginName}} - empty plugin skeleton ({{PluginScope}} scope).
//
// Exports WePluginQuery, WePluginRegister, and WePluginUnregister. Add host API calls here and
// keep the plugin dependent only on the public ABI header.
#include "World/Plugins/WePluginApi.h"

#include <cstdint>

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

	bool Register(World::WorldContext&, const WeHostApi& host)
	{
		if (host.Log && host.UserData)
			host.Log(host.UserData, WePluginLogInfo, "loaded (empty template)");
		return true;
	}

	void Unregister(World::WorldContext&)
	{
	}

	WePlugin MakePlugin()
	{
		WePlugin plugin;
		plugin.Id = kPluginId;
		plugin.Name = kPluginName;
		plugin.Version = "1.0.0";
		plugin.MinEngineVersion = ">=2.0";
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
