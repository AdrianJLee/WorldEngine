#include "PluginTestSupport.h"
#include "World/Modules/WeModule.h"
#include "World/Network/OnlineProvider.h"

#include <map>
#include <string>
#include <utility>

using namespace World::Network;
using namespace World::Plugins;

namespace
{
	// A real DLL boundary with local request storage, independent of a platform SDK.
	struct Directory
	{
		std::map<NetOperation, std::string> Waiting;
		std::string Reply;
	};
	Directory PluginDirectory, GameDirectory, ExtraDirectory;

	bool Start(void* context, NetOperation id, const char* method, const char* data, uint32_t size)
	{
		auto& directory = *static_cast<Directory*>(context);
		return std::string(method) == "Guest" &&
			directory.Waiting.emplace(id, std::string(data, size)).second;
	}

	bool Poll(void* context, NetOperation id, const char** data, uint32_t* size, uint32_t* status)
	{
		auto& directory = *static_cast<Directory*>(context);
		auto it = directory.Waiting.find(id);
		if (it == directory.Waiting.end() || it->second == R"({"wait":true})") return false;
		directory.Reply = std::move(it->second);
		directory.Waiting.erase(it);
		*data = directory.Reply.data();
		*size = static_cast<uint32_t>(directory.Reply.size());
		*status = 200;
		return true;
	}

	void Cancel(void* context, NetOperation id)
	{
		if (static_cast<Directory*>(context)->Waiting.erase(id) && context == &PluginDirectory)
			WeTestPlugin::Log("online: cancelled SDK request");
	}

	bool Install(const char* name, Directory& directory)
	{
		const OnlineProviderV1 api{sizeof(OnlineProviderV1), 1, &directory,
			Start, Poll, Cancel, Identity, 0};
		if (&directory != &PluginDirectory) return RegisterOnlineProvider(name, api);
		return RegisterManagedOnlineProvider(name, api, [](void* value) {
			auto& directory = *static_cast<Directory*>(value);
			const OnlineProviderV1 retry{sizeof(OnlineProviderV1), 1, &directory, Start, Poll, Cancel, Identity, 0};
			if (RegisterOnlineProvider("duringCleanup", retry)) WeTestPlugin::Log("online: cleanup registered another provider");
			WeTestPlugin::Log(directory.Waiting.empty() ? "online: managed cleanup" : "online: pending during cleanup");
		});
	}

	bool RegisterPlugin(World::WorldContext&, const WeHostApi& host)
	{
		if (!WeTestPlugin::HostApiIsCompatible(host)) return false;
		WeTestPlugin::Host() = host;
		// The second registration deliberately exercises the loader's leak sweep.
		return Install("pluginDirectory", PluginDirectory) && Install("forgotten", ExtraDirectory);
	}

	void UnregisterPlugin(World::WorldContext&)
	{
		if (UnregisterOnlineProvider("pluginDirectory", &PluginDirectory))
			WeTestPlugin::Log("online: provider unregistered");
	}

	bool FailRegistration(World::WorldContext&, const WeHostApi& host)
	{
		WeTestPlugin::Host() = host;
		if (Install("pluginDirectory", PluginDirectory))
		{
			ServiceClient client;
			ServiceRequest request{};
			request.Service = "platform:pluginDirectory";
			request.Kind = ServiceKind::Online;
			request.Target = "Guest";
			request.Data = "{}";
			request.Size = 2;
			if (!client.Start(request, [](const ServiceEvent&, void*) {}) &&
				client.LastError() == ServiceError::Denied)
				WeTestPlugin::Log("online: provisional provider unavailable");
		}
		return false;
	}

	bool RegisterLate() { return Install("late", PluginDirectory); }
	bool IsPending(NetOperation id) { return PluginDirectory.Waiting.count(id) != 0; }
	const WePluginExport Exports[] = {
		{"online.pending", 1, reinterpret_cast<void*>(&IsPending)},
		{"online.registerLate", 1, reinterpret_cast<void*>(&RegisterLate)}
	};

	WePlugin MakePlugin()
	{
		WePlugin plugin;
		plugin.Id = "test.online";
		plugin.Name = "Test Online Provider";
		plugin.Version = "1.0.0";
		plugin.Register = RegisterPlugin;
		plugin.Unregister = UnregisterPlugin;
		plugin.Exports = Exports;
		plugin.ExportCount = 2;
		return plugin;
	}

	bool RegisterGame(World::WorldContext&) { return Install("gameDirectory", GameDirectory); }
	void UnregisterGame(World::WorldContext&) { UnregisterOnlineProvider("gameDirectory", &GameDirectory); }
}

WE_TEST_PLUGIN_EXPORT const WePlugin* WePluginQuery(uint32_t abi)
{
	return WeTestPlugin::Query(abi, &MakePlugin);
}

WE_TEST_PLUGIN_EXPORT const WePlugin* WeOnlineFailQuery(uint32_t abi)
{
	return WeTestPlugin::Query(abi, [] {
		WePlugin plugin = MakePlugin();
		plugin.Register = FailRegistration;
		return plugin;
	});
}

WE_TEST_PLUGIN_EXPORT const World::Modules::WeModule* WeGameModuleQuery(uint32_t abi)
{
	using namespace World::Modules;
	static const WeModule module{sizeof(WeModule), WE_MODULE_ABI_VERSION,
		"game", "Test Game Provider", 1, RegisterGame, UnregisterGame};
	return abi == WE_MODULE_ABI_VERSION ? &module : nullptr;
}
