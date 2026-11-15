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
	constexpr const char* kHealthId = "test.storage.Health";
	constexpr const char* kShieldId = "test.storage.Shield";

	const char* const kTierChoices[] = { "light", "heavy" };
	constexpr const char* kLegacyId = "test.storage.Legacy";

	const WeComponentFieldDesc* HealthFields()
	{
		static const WeComponentFieldDesc fields[] =
		{
			{ sizeof(WeComponentFieldDesc), WE_PLUGIN_ABI_VERSION, "Enabled", WeComponentKindBool,
				static_cast<uint32_t>(offsetof(HealthFixture, Enabled)), sizeof(bool),
				WeComponentFieldFlagNone, nullptr, 0, "Storage-backed switch." },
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

	bool RegisterBadDescriptors(const WeHostApi& host)
	{
		WeComponentDesc tooBig;
		tooBig.Id = "test.storage.TooBig";
		tooBig.Size = 4096;
		tooBig.Alignment = 16;
		tooBig.Fields = ShieldFields();
		tooBig.FieldCount = 1;
		const bool tooBigOk = host.RegisterComponent(host.UserData, &tooBig);

		WeComponentDesc badAlignment;
		badAlignment.Id = "test.storage.BadAlignment";
		badAlignment.Size = 48;
		badAlignment.Alignment = 24;
		badAlignment.Fields = ShieldFields();
		badAlignment.FieldCount = 1;
		const bool badAlignmentOk = host.RegisterComponent(host.UserData, &badAlignment);

		WeComponentDesc hugeAlignment;
		hugeAlignment.Id = "test.storage.HugeAlignment";
		hugeAlignment.Size = 64;
		hugeAlignment.Alignment = 32;
		hugeAlignment.Fields = ShieldFields();
		hugeAlignment.FieldCount = 1;
		const bool hugeAlignmentOk = host.RegisterComponent(host.UserData, &hugeAlignment);

		WeComponentDesc shortSize;
		shortSize.Id = "test.storage.ShortSize";
		shortSize.Size = 8;
		shortSize.Alignment = 4;
		shortSize.Fields = HealthFields();
		shortSize.FieldCount = 5;
		const bool shortSizeOk = host.RegisterComponent(host.UserData, &shortSize);

		WeComponentDesc alignmentWithoutSize;
		alignmentWithoutSize.Id = "test.storage.AlignmentWithoutSize";
		alignmentWithoutSize.Alignment = 4;
		alignmentWithoutSize.Fields = ShieldFields();
		alignmentWithoutSize.FieldCount = 1;
		const bool alignmentWithoutSizeOk = host.RegisterComponent(host.UserData, &alignmentWithoutSize);

		return !tooBigOk && !badAlignmentOk && !hugeAlignmentOk && !shortSizeOk
			&& !alignmentWithoutSizeOk;
	}

	bool UnregisterComponentById(const char* id)
	{
		const WeHostApi& host = WeTestPlugin::Host();
		if (!id || !host.UserData || !host.UnregisterComponent)
			return false;
		const bool ok = host.UnregisterComponent(host.UserData, id);
		WeTestPlugin::Log(ok ? "storage-export-unregister-ok" : "storage-export-unregister-failed",
			ok ? WePluginLogInfo : WePluginLogError);
		return ok;
	}

	bool RegisterHealth(const WeHostApi& host)
	{
		WeComponentDesc health;
		health.Id = kHealthId;
		health.DisplayName = "Plugin Storage Health";
		health.Fields = HealthFields();
		health.FieldCount = 5;
		health.Size = static_cast<uint32_t>(sizeof(HealthFixture));
		health.Alignment = static_cast<uint32_t>(alignof(HealthFixture));
		const bool ok = host.RegisterComponent(host.UserData, &health);
		WeTestPlugin::Log(ok ? "storage-health-registered" : "storage-health-register-failed",
			ok ? WePluginLogInfo : WePluginLogError);
		return ok;
	}

	bool RegisterHealthAgain()
	{
		const WeHostApi& host = WeTestPlugin::Host();
		if (!host.UserData || !host.RegisterComponent)
			return false;
		const bool ok = RegisterHealth(host);
		WeTestPlugin::Log(ok ? "storage-export-register-ok" : "storage-export-register-failed",
			ok ? WePluginLogInfo : WePluginLogError);
		return ok;
	}

	const WePluginExport kExports[] =
	{
		{ "storage.unregister", 1, reinterpret_cast<void*>(&UnregisterComponentById) },
		{ "storage.register-health", 1, reinterpret_cast<void*>(&RegisterHealthAgain) },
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
			WeTestPlugin::Log("bad storage descriptors were not rejected", WePluginLogError);
			return false;
		}

		const bool healthOk = RegisterHealth(host);

		WeComponentDesc shield;
		shield.Id = kShieldId;
		shield.DisplayName = "Plugin Storage Shield";
		shield.Fields = ShieldFields();
		shield.FieldCount = 1;
		shield.Size = static_cast<uint32_t>(sizeof(ShieldFixture));
		shield.Alignment = static_cast<uint32_t>(alignof(ShieldFixture));
		const bool shieldOk = host.RegisterComponent(host.UserData, &shield);
		WeTestPlugin::Log(shieldOk ? "storage-shield-registered" : "storage-shield-register-failed",
			shieldOk ? WePluginLogInfo : WePluginLogError);

		WeComponentDesc legacy;
		legacy.Id = kLegacyId;
		legacy.DisplayName = "Plugin Legacy Schema";
		legacy.Fields = ShieldFields();
		legacy.FieldCount = 1;
		legacy.Size = 0;
		legacy.Alignment = 0;
		const bool legacyOk = host.RegisterComponent(host.UserData, &legacy);
		WeTestPlugin::Log(legacyOk ? "storage-legacy-registered" : "storage-legacy-register-failed",
			legacyOk ? WePluginLogInfo : WePluginLogError);

		if (!healthOk || !shieldOk || !legacyOk)
			return false;
		WeTestPlugin::Log("registered");
		return true;
	}

	void Unregister(World::WorldContext&)
	{
		const WeHostApi& host = WeTestPlugin::Host();
		if (!host.UserData || !host.UnregisterComponent)
		{
			WeTestPlugin::Log("storage unregister surface missing", WePluginLogError);
			return;
		}
		const bool healthFirst = host.UnregisterComponent(host.UserData, kHealthId);
		const bool healthSecond = host.UnregisterComponent(host.UserData, kHealthId);
		const bool shieldFirst = host.UnregisterComponent(host.UserData, kShieldId);
		const bool shieldSecond = host.UnregisterComponent(host.UserData, kShieldId);
		const bool legacyFirst = host.UnregisterComponent(host.UserData, kLegacyId);
		const bool legacySecond = host.UnregisterComponent(host.UserData, kLegacyId);
		const bool ok = healthFirst && healthSecond && shieldFirst && shieldSecond
			&& legacyFirst && legacySecond;
		WeTestPlugin::Log(ok ? "storage-unregistered idempotent" : "storage-unregister-failed",
			ok ? WePluginLogInfo : WePluginLogError);
		WeTestPlugin::Log("unregistered");
	}

	WePlugin MakePlugin()
	{
		WePlugin plugin;
		plugin.Id = "test.storage";
		plugin.Name = "Test Component Storage Bridge";
		plugin.Version = "1.0.0";
		plugin.Exports = kExports;
		plugin.ExportCount = 2;
		plugin.Register = &Register;
		plugin.Unregister = &Unregister;
		return plugin;
	}
}

WE_TEST_PLUGIN_EXPORT const WePlugin* WePluginQuery(uint32_t hostAbiVersion)
{
	return WeTestPlugin::Query(hostAbiVersion, &MakePlugin);
}
