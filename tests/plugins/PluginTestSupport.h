#pragma once

//

#include "World/Plugins/WePluginApi.h"

#include <cstddef>
#include <cstdint>

#if defined(_WIN32)
#  define WE_TEST_PLUGIN_EXPORT extern "C" __declspec(dllexport)
#else
#  define WE_TEST_PLUGIN_EXPORT extern "C" __attribute__((visibility("default")))
#endif

namespace WeTestPlugin
{
	using World::Plugins::WeHostApi;
	using World::Plugins::WePlugin;
	using World::Plugins::WePluginLogInfo;

	inline WeHostApi& Host()
	{
		static WeHostApi host;
		return host;
	}

	inline bool HostApiIsCompatible(const WeHostApi& host)
	{
		return host.StructSize >= sizeof(WeHostApi)
			&& host.AbiVersion == World::Plugins::WE_PLUGIN_ABI_VERSION
			&& host.Log != nullptr;
	}

	inline bool HostApiHasRegistrationSurface(const WeHostApi& host)
	{
		return host.StructSize >= offsetof(WeHostApi, LookupExport) + sizeof(host.LookupExport)
			&& host.RegisterAssetType != nullptr
			&& host.UnregisterAssetType != nullptr
			&& host.RegisterAssetImporter != nullptr
			&& host.UnregisterAssetImporter != nullptr
			&& host.LookupExport != nullptr;
	}

	inline bool HostApiHasComponentSurface(const WeHostApi& host)
	{
		return host.StructSize >= offsetof(WeHostApi, UnregisterComponent)
				+ sizeof(host.UnregisterComponent)
			&& host.RegisterComponent != nullptr
			&& host.UnregisterComponent != nullptr;
	}

	inline bool HostApiHasScriptFunctionSurface(const WeHostApi& host)
	{
		return host.StructSize >= offsetof(WeHostApi, UnregisterScriptFunction)
				+ sizeof(host.UnregisterScriptFunction)
			&& host.RegisterScriptFunction != nullptr
			&& host.UnregisterScriptFunction != nullptr;
	}

	inline void Log(const char* message, int level = WePluginLogInfo)
	{
		const WeHostApi& host = Host();
		if (host.Log && host.UserData)
			host.Log(host.UserData, level, message);
	}

	template <typename MakePlugin>
	const WePlugin* Query(uint32_t hostAbiVersion, MakePlugin makePlugin)
	{
		if (hostAbiVersion != World::Plugins::WE_PLUGIN_ABI_VERSION)
			return nullptr;
		static const WePlugin plugin = makePlugin();
		return &plugin;
	}
}
