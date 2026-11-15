//
#include "PluginComponentFixture.h"
#include "PluginTestSupport.h"

#include <cstddef>
#include <cstdint>

using namespace World::Plugins;
using WePluginComponentFixture::HealthFixture;
using WePluginComponentFixture::ShieldFixture;

namespace
{
	constexpr const char* kHealthId = "test.component.Health";
	constexpr const char* kShieldId = "test.component.Shield";

	const char* const kTierChoices[] = { "light", "heavy" };

	const WeComponentFieldDesc* HealthFields()
	{
		static const WeComponentFieldDesc fields[] =
		{
			{ sizeof(WeComponentFieldDesc), WE_PLUGIN_ABI_VERSION, "Enabled", WeComponentKindBool,
				static_cast<uint32_t>(offsetof(HealthFixture, Enabled)), sizeof(bool),
				WeComponentFieldFlagReadOnly, nullptr, 0, "Read-only switch for the test fixture." },
			{ sizeof(WeComponentFieldDesc), WE_PLUGIN_ABI_VERSION, "Charges", WeComponentKindInt32,
				static_cast<uint32_t>(offsetof(HealthFixture, Charges)), sizeof(int32_t),
				WeComponentFieldFlagNone, nullptr, 0, nullptr },
			{ sizeof(WeComponentFieldDesc), WE_PLUGIN_ABI_VERSION, "Health", WeComponentKindFloat,
				static_cast<uint32_t>(offsetof(HealthFixture, Health)), sizeof(float),
				WeComponentFieldFlagNone, nullptr, 0, "Hit points." },
			{ sizeof(WeComponentFieldDesc), WE_PLUGIN_ABI_VERSION, "Offset", WeComponentKindVec3,
				static_cast<uint32_t>(offsetof(HealthFixture, Offset)), sizeof(float) * 3,
				WeComponentFieldFlagColor, nullptr, 0, nullptr },
			{ sizeof(WeComponentFieldDesc), WE_PLUGIN_ABI_VERSION, "Tier", WeComponentKindUInt8,
				static_cast<uint32_t>(offsetof(HealthFixture, Tier)), sizeof(uint8_t),
				WeComponentFieldFlagNone, kTierChoices, 2, nullptr },
		};
		return fields;
	}

	bool RegisterBadDescriptors(const WeHostApi& host)
	{
		const WeComponentFieldDesc unsupported[] =
		{
			{ sizeof(WeComponentFieldDesc), WE_PLUGIN_ABI_VERSION, "Label", WeComponentKindString,
				0, static_cast<uint32_t>(sizeof(const char*)), WeComponentFieldFlagNone, nullptr, 0, nullptr },
		};
		WeComponentDesc unsupportedDesc;
		unsupportedDesc.Id = "test.component.Unsupported";
		unsupportedDesc.Fields = unsupported;
		unsupportedDesc.FieldCount = 1;
		const bool unsupportedOk = host.RegisterComponent(host.UserData, &unsupportedDesc);
		WeTestPlugin::Log(unsupportedOk ? "unsupported-kind-accepted" : "unsupported-kind-rejected",
			unsupportedOk ? WePluginLogError : WePluginLogInfo);

		const WeComponentFieldDesc sizeMismatch[] =
		{
			{ sizeof(WeComponentFieldDesc), WE_PLUGIN_ABI_VERSION, "Health", WeComponentKindFloat,
				0, static_cast<uint32_t>(sizeof(double)), WeComponentFieldFlagNone, nullptr, 0, nullptr },
		};
		WeComponentDesc sizeDesc;
		sizeDesc.Id = "test.component.SizeMismatch";
		sizeDesc.Fields = sizeMismatch;
		sizeDesc.FieldCount = 1;
		const bool sizeOk = host.RegisterComponent(host.UserData, &sizeDesc);
		WeTestPlugin::Log(sizeOk ? "size-mismatch-accepted" : "size-mismatch-rejected",
			sizeOk ? WePluginLogError : WePluginLogInfo);

		WeComponentDesc storageDesc;
		storageDesc.Id = "test.component.Storage";
		storageDesc.ComponentId = 0x1234;
		storageDesc.Fields = HealthFields();
		storageDesc.FieldCount = 5;
		const bool storageOk = host.RegisterComponent(host.UserData, &storageDesc);
		WeTestPlugin::Log(storageOk ? "component-id-accepted" : "component-id-rejected",
			storageOk ? WePluginLogError : WePluginLogInfo);

		return !unsupportedOk && !sizeOk && !storageOk;
	}

	const WeComponentFieldDesc* ShieldFields()
	{
		static const WeComponentFieldDesc fields[] =
		{
			{ sizeof(WeComponentFieldDesc), WE_PLUGIN_ABI_VERSION, "Shield", WeComponentKindFloat,
				static_cast<uint32_t>(offsetof(ShieldFixture, Shield)), sizeof(float),
				WeComponentFieldFlagNone, nullptr, 0, nullptr },
		};
		return fields;
	}

	bool UnregisterComponentById(const char* id)
	{
		const WeHostApi& host = WeTestPlugin::Host();
		if (!id || !host.UserData || !host.UnregisterComponent)
			return false;
		const bool ok = host.UnregisterComponent(host.UserData, id);
		WeTestPlugin::Log(ok ? "component-export-unregister-ok" : "component-export-unregister-failed",
			ok ? WePluginLogInfo : WePluginLogError);
		return ok;
	}

	const WePluginExport kExports[] =
	{
		{ "component.unregister", 1, reinterpret_cast<void*>(&UnregisterComponentById) },
	};

	bool Register(World::WorldContext&, const WeHostApi& host)
	{
		if (!WeTestPlugin::HostApiIsCompatible(host)
			|| !WeTestPlugin::HostApiHasComponentSurface(host))
		{
			WeTestPlugin::Log("host component surface missing; rejected", WePluginLogError);
			return false;
		}
		WeTestPlugin::Host() = host;

		if (!RegisterBadDescriptors(host))
		{
			WeTestPlugin::Log("bad component descriptors were not rejected", WePluginLogError);
			return false;
		}

		WeComponentDesc health;
		health.Id = kHealthId;
		health.DisplayName = "Plugin Health";
		health.Fields = HealthFields();
		health.FieldCount = 5;
		const bool healthOk = host.RegisterComponent(host.UserData, &health);
		const bool healthDuplicate = host.RegisterComponent(host.UserData, &health);
		WeTestPlugin::Log(healthOk ? "component-registered" : "component-register-failed",
			healthOk ? WePluginLogInfo : WePluginLogError);
		WeTestPlugin::Log(healthDuplicate ? "component-duplicate-accepted"
			: "component-duplicate-rejected", WePluginLogInfo);

		WeComponentDesc shield;
		shield.Id = kShieldId;
		shield.DisplayName = "Plugin Shield";
		shield.Fields = ShieldFields();
		shield.FieldCount = 1;
		const bool shieldOk = host.RegisterComponent(host.UserData, &shield);
		WeTestPlugin::Log(shieldOk ? "shield-registered" : "shield-register-failed",
			shieldOk ? WePluginLogInfo : WePluginLogError);

		if (!healthOk || !shieldOk)
			return false;
		WeTestPlugin::Log("registered");
		return true;
	}

	void Unregister(World::WorldContext&)
	{
		const WeHostApi& host = WeTestPlugin::Host();
		if (!host.UserData || !host.UnregisterComponent)
		{
			WeTestPlugin::Log("component unregister surface missing", WePluginLogError);
			return;
		}
		const bool healthFirst = host.UnregisterComponent(host.UserData, kHealthId);
		const bool healthSecond = host.UnregisterComponent(host.UserData, kHealthId);
		const bool shieldFirst = host.UnregisterComponent(host.UserData, kShieldId);
		const bool shieldSecond = host.UnregisterComponent(host.UserData, kShieldId);
		const bool ok = healthFirst && healthSecond && shieldFirst && shieldSecond;
		WeTestPlugin::Log(ok ? "component-unregistered idempotent" : "component-unregister-failed",
			ok ? WePluginLogInfo : WePluginLogError);
		WeTestPlugin::Log("unregistered");
	}

	WePlugin MakePlugin()
	{
		WePlugin plugin;
		plugin.Id = "test.component";
		plugin.Name = "Test Component Schema";
		plugin.Version = "1.0.0";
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
