#include "PluginTestSupport.h"

using namespace World::Plugins;

namespace
{
	int AlphaPing()
	{
		return 42;
	}

	const WePluginExport kExports[] =
	{
		{ "alpha.ping", 1, reinterpret_cast<void*>(&AlphaPing) },
	};

	const char* const kProvides[] = { "cxx.exports", "test.extra" };

	bool Register(World::WorldContext&, const WeHostApi& host)
	{
		if (!WeTestPlugin::HostApiIsCompatible(host))
			return false;
		WeTestPlugin::Host() = host;
		WeTestPlugin::Log("registered");
		return true;
	}

	void Unregister(World::WorldContext&)
	{
		WeTestPlugin::Log("unregistered");
	}

	WePlugin MakePlugin()
	{
		WePlugin plugin;
		plugin.Id = "test.alpha";
		plugin.Name = "Test Alpha";
		plugin.Version = "1.0.0";
		plugin.Publisher = "WorldEngine tests";
		plugin.MinEngineVersion = ">=2.0";
		plugin.Provides = kProvides;
		plugin.ProvidesCount = 2;
		plugin.Exports = kExports;
		plugin.ExportCount = 1;
		plugin.Register = &Register;
		plugin.Unregister = &Unregister;
		return plugin;
	}
}

WE_TEST_PLUGIN_EXPORT const WePlugin* WePluginQuery(uint32_t hostAbiVersion)
{
	return WeTestPlugin::Query(hostAbiVersion, &MakePlugin);
}
