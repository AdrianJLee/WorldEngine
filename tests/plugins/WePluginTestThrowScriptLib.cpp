//
#include "PluginTestSupport.h"

#include <cstdint>
#include <stdexcept>

using namespace World::Plugins;

namespace
{
	constexpr const char* kFunctionName = "throwlib.ping";

	void Ping(void*, const WeScriptCallApi* call)
	{
		if (!call || !call->PushNumber) return;
		call->PushNumber(call->UserData, 1.0);
	}

	bool Register(World::WorldContext&, const WeHostApi& host)
	{
		if (!WeTestPlugin::HostApiIsCompatible(host) || !WeTestPlugin::HostApiHasScriptFunctionSurface(host))
		{
			WeTestPlugin::Log("host script function surface missing; rejected", WePluginLogError);
			return false;
		}
		WeTestPlugin::Host() = host;

		WeScriptFunctionDesc ping;
		ping.Name = kFunctionName;
		ping.Signature = "(): number";
		ping.Doc = "Registered before the throwing plugin fails.";
		ping.Callback = &Ping;
		const bool registered = host.RegisterScriptFunction(host.UserData, &ping);
		WeTestPlugin::Log(registered ? "throw-scriptlib-registered" : "throw-scriptlib-register-failed",
			registered ? WePluginLogInfo : WePluginLogError);
		WeTestPlugin::Log("throw-scriptlib throwing after registering");
		throw std::runtime_error("script library registration threw");
	}

	void Unregister(World::WorldContext&)
	{
		WeTestPlugin::Log("unregister-after-script-throw");
	}

	WePlugin MakePlugin()
	{
		WePlugin plugin;
		plugin.Id = "test.throwscript";
		plugin.Name = "Test Throw Script Library";
		plugin.Version = "1.0.0";
		plugin.Register = &Register;
		plugin.Unregister = &Unregister;
		return plugin;
	}
}

WE_TEST_PLUGIN_EXPORT const WePlugin* WePluginQuery(uint32_t hostAbiVersion)
{
	return WeTestPlugin::Query(hostAbiVersion, &MakePlugin);
}
