#include "PluginTestSupport.h"

using namespace World::Plugins;

namespace
{
	WePlugin MakePlugin()
	{
		WePlugin plugin;
		plugin.Id = "test.size";
		plugin.Name = "Test Struct Size Mismatch";
		plugin.StructSize = static_cast<uint32_t>(sizeof(WePlugin) - 8);
		plugin.Register = nullptr;
		plugin.Unregister = nullptr;
		return plugin;
	}
}

WE_TEST_PLUGIN_EXPORT const WePlugin* WePluginQuery(uint32_t hostAbiVersion)
{
	return WeTestPlugin::Query(hostAbiVersion, &MakePlugin);
}
