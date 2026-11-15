// {{PluginName}} - scene component plugin (Component Plugin template, {{PluginScope}} scope).
//
// Register() passes the component layout (field kind/offset/size via offsetof/sizeof) to
// WeHostApi::RegisterComponent. The host creates a TypeCategory::Component schema type and
// Unregister() removes it symmetrically.
//
// Declaring Size/Alignment lets the host allocate entt blob storage, so the component can be
// attached to scene entities (Add/Remove/Copy/serialization/Inspector all use the schema path).
// Size = 0 keeps the legacy schema-only behavior. This plugin depends only on the public ABI
// header and does not link World.
#include "World/Plugins/WePluginApi.h"

#include <cstddef>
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

	struct HealthComponent
	{
		float Health = 100.0f;
		int32_t Charges = 3;
	};

	const char* const kChargeChoices[] = { "low", "normal", "high" };

	const WeComponentFieldDesc* ComponentFields()
	{
		static const WeComponentFieldDesc fields[] =
		{
			{ sizeof(WeComponentFieldDesc), WE_PLUGIN_ABI_VERSION, "Health", WeComponentKindFloat,
				static_cast<uint32_t>(offsetof(HealthComponent, Health)), sizeof(float),
				WeComponentFieldFlagNone, nullptr, 0, "Hit points." },
			{ sizeof(WeComponentFieldDesc), WE_PLUGIN_ABI_VERSION, "Charges", WeComponentKindInt32,
				static_cast<uint32_t>(offsetof(HealthComponent, Charges)), sizeof(int32_t),
				WeComponentFieldFlagNone, kChargeChoices, 3, nullptr },
		};
		return fields;
	}

	WeHostApi& Host()
	{
		static WeHostApi host;
		return host;
	}

	bool Register(World::WorldContext&, const WeHostApi& host)
	{
		if (host.StructSize < offsetof(WeHostApi, UnregisterComponent) + sizeof(host.UnregisterComponent)
			|| host.AbiVersion != WE_PLUGIN_ABI_VERSION
			|| !host.Log || !host.RegisterComponent || !host.UnregisterComponent)
		{
			return false;
		}
		Host() = host;

		WeComponentDesc desc;
		desc.Id = "{{PluginId}}.Health";
		desc.DisplayName = "{{PluginName}} Health";
		desc.ComponentId = 0;
		desc.Fields = ComponentFields();
		desc.FieldCount = 2;
		desc.Size = static_cast<uint32_t>(sizeof(HealthComponent));
		desc.Alignment = static_cast<uint32_t>(alignof(HealthComponent));
		if (!host.RegisterComponent(host.UserData, &desc))
		{
			host.Log(host.UserData, WePluginLogError, "component registration failed");
			return false;
		}
		host.Log(host.UserData, WePluginLogInfo, "registered {{PluginId}}.Health");
		return true;
	}

	void Unregister(World::WorldContext&)
	{
		const WeHostApi& host = Host();
		if (!host.UserData || !host.UnregisterComponent)
			return;
		host.UnregisterComponent(host.UserData, "{{PluginId}}.Health");
	}

	const char* const kProvides[] = { "scene.component" };

	WePlugin MakePlugin()
	{
		WePlugin plugin;
		plugin.Id = kPluginId;
		plugin.Name = kPluginName;
		plugin.Version = "1.0.0";
		plugin.MinEngineVersion = ">=2.0";
		plugin.Provides = kProvides;
		plugin.ProvidesCount = 1;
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
