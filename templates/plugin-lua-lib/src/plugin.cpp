// {{PluginName}} - Lua library plugin (Lua Library Plugin template, {{PluginScope}} scope).
//
// Registers a global Luau function through WeHostApi::RegisterScriptFunction and removes it in
// Unregister. Depends only on the public plugin ABI.
#include "World/Plugins/WePluginApi.h"

#include <cstddef>
#include <cstdint>
#include <string>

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

	WeHostApi g_Host;
	std::string g_FunctionName;

	void Log(const char* message, int level = WePluginLogInfo)
	{
		if (g_Host.Log && g_Host.UserData)
			g_Host.Log(g_Host.UserData, level, message);
	}

	bool HostApiIsCompatible(const WeHostApi& host)
	{
		return host.StructSize >= offsetof(WeHostApi, UnregisterScriptFunction)
				+ sizeof(host.UnregisterScriptFunction)
			&& host.AbiVersion == WE_PLUGIN_ABI_VERSION
			&& host.Log != nullptr
			&& host.RegisterScriptFunction != nullptr
			&& host.UnregisterScriptFunction != nullptr;
	}

	bool IsIdentifierChar(char c)
	{
		return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')
			|| (c >= '0' && c <= '9') || c == '_';
	}

	std::string LuaNamespace()
	{
		std::string text = kPluginId;
		const std::size_t dot = text.find_last_of('.');
		if (dot != std::string::npos)
			text = text.substr(dot + 1);
		for (char& c : text)
			if (!IsIdentifierChar(c)) c = '_';
		if (text.empty() || (text[0] >= '0' && text[0] <= '9'))
			text = "plugin_" + text;
		return text;
	}

	void Ping(void* userData, const WeScriptCallApi* call)
	{
		if (!call || !call->PushString) return;
		const char* who = nullptr;
		if (call->GetArgString && call->ArgCount > 0)
			call->GetArgString(call->UserData, 0, &who);
		const std::string from = static_cast<const char*>(userData);
		const std::string message = from + ": pong"
			+ ((who && who[0]) ? std::string(" from ") + who : std::string());
		call->PushString(call->UserData, message.c_str());
	}

	bool Register(World::WorldContext&, const WeHostApi& host)
	{
		if (!HostApiIsCompatible(host))
		{
			if (host.Log && host.UserData)
				host.Log(host.UserData, WePluginLogError,
					"host script function surface missing; plugin rejected");
			return false;
		}
		g_Host = host;

		g_FunctionName = LuaNamespace() + ".ping";
		WeScriptFunctionDesc desc;
		desc.Name = g_FunctionName.c_str();
		desc.Signature = "(name: string?): string";
		desc.Doc = "Returns a greeting from this generated Lua library plugin.";
		desc.Callback = &Ping;
		desc.UserData = const_cast<char*>(kPluginName);
		if (!host.RegisterScriptFunction(host.UserData, &desc))
		{
			Log("script function registration rejected", WePluginLogError);
			g_FunctionName.clear();
			return false;
		}
		Log("lua library registered");
		return true;
	}

	void Unregister(World::WorldContext&)
	{
		if (!g_FunctionName.empty() && g_Host.UnregisterScriptFunction && g_Host.UserData)
			g_Host.UnregisterScriptFunction(g_Host.UserData, g_FunctionName.c_str());
		g_FunctionName.clear();
		Log("lua library unregistered");
	}
}

WE_PLUGIN_EXPORT const WePlugin* WePluginQuery(uint32_t hostAbiVersion)
{
	if (hostAbiVersion != WE_PLUGIN_ABI_VERSION)
		return nullptr;
	static const WePlugin plugin = []
	{
		WePlugin value;
		value.Id = kPluginId;
		value.Name = kPluginName;
		value.Version = "1.0.0";
		value.MinEngineVersion = ">=2.0";
		static const char* const provides[] = { "script.library" };
		value.Provides = provides;
		value.ProvidesCount = 1;
		value.Register = &Register;
		value.Unregister = &Unregister;
		return value;
	}();
	return &plugin;
}
