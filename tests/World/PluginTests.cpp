//
#include "World/Asset/AssetTypeRegistry.h"
#include "World/Asset/BuiltinImporters.h"
#include "World/Asset/CookPipeline.h"
#include "World/Asset/ProjectManifest.h"
#include "World/Core/Log.h"
#include "World/Core/WorldContext.h"
#include "World/Network/OnlineProvider.h"
#include "World/Plugins/PluginManager.h"
#include "World/Plugins/PluginPackaging.h"
#include "World/UI/UiPainter.h"
#include "World/Schema/Schema.h"
#include "World/Schema/SchemaRegistry.h"
#include "World/Scene/Components.h"
#include "World/Scene/Entity.h"
#include "World/Scene/Scene.h"
#include "World/Scene/SceneSerializer.h"
#include "World/Script/Runtime/LuaStubGenerator.h"
#include "World/Script/Runtime/ScriptEngine.h"
#include "World/Script/Bindings/BindServices.h"
#include "World/Script/Vm/LuauVm.h"
#include "World/Script/Runtime/PluginScriptLibrary.h"
#include "World/Script/Vm/ScriptValue.h"

#include "../plugins/PluginComponentFixture.h"

#include <algorithm>
#include <cstdio>
#include <cstddef>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace
{
	using namespace World::Plugins;
	using World::WorldContext;
	namespace Schema = World::Schema;
	namespace UI = World::UI;
	namespace Wui = World::Wui;
	namespace fs = std::filesystem;

	void Check(bool condition, const char* expression, int line)
	{
		if (!condition)
			throw std::runtime_error(std::string("line ") + std::to_string(line) + ": " + expression);
	}
#define CHECK(expression) Check(static_cast<bool>(expression), #expression, __LINE__)

#if defined(_WIN32)
	constexpr const char* kLibraryExtension = ".dll";
#else
	constexpr const char* kLibraryExtension = ".so";
#endif


	std::string LogMarker(size_t mark)
	{
		return "[plugin-test:mark=" + std::to_string(mark) + "]";
	}

	size_t LogMark()
	{
		// RecentLines is a ring. Once full, its size cannot distinguish a new
		// unload warning from an older, identical warning in a previous case.
		static size_t next = 0;
		const size_t mark = ++next;
		World::Log::GetCoreLogger()->info("{}", LogMarker(mark));
		return mark;
	}

	std::vector<std::string> LogSince(size_t mark)
	{
		const std::vector<std::string> lines = World::Log::RecentLines(100000);
		const auto marker = LogMarker(mark);
		const auto start = std::find_if(lines.begin(), lines.end(), [&](const std::string& line) {
			return line.find(marker) != std::string::npos;
		});
		if (start == lines.end())
			throw std::runtime_error("Plugin test log marker was not retained: " + marker);
		return std::vector<std::string>(std::next(start), lines.end());
	}

	bool LogContains(const std::vector<std::string>& lines, const std::string& text)
	{
		for (const std::string& line : lines)
			if (line.find(text) != std::string::npos)
				return true;
		return false;
	}

	size_t LogCount(const std::vector<std::string>& lines, const std::string& text)
	{
		size_t count = 0;
		for (const std::string& line : lines)
			if (line.find(text) != std::string::npos)
				++count;
		return count;
	}

	std::string ReadFileText(const fs::path& path)
	{
		std::ifstream in(path, std::ios::binary);
		CHECK(in.is_open());
		return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
	}

	void WriteFileText(const fs::path& path, const std::string& text)
	{
		std::ofstream out(path, std::ios::binary | std::ios::trunc);
		CHECK(out.is_open());
		out << text;
		CHECK(out.good());
	}


	fs::path FreshRoot(const std::string& name)
	{
		const fs::path root = fs::temp_directory_path() / "worldengine-plugin-tests" / name;
		std::error_code ec;
		fs::remove_all(root, ec);
		fs::create_directories(root);
		return root;
	}

	fs::path DllDirectory()
	{
		return fs::path(WE_PLUGIN_TEST_DLL_DIR);
	}

	std::string CoreLogFileText()
	{
		for (fs::path directory = DllDirectory(); !directory.empty(); directory = directory.parent_path())
		{
			const fs::path candidate = directory / "WorldPluginTests.log";
			std::error_code ec;
			if (fs::is_regular_file(candidate, ec))
			{
				std::ifstream in(candidate, std::ios::binary);
				if (in.is_open())
					return std::string((std::istreambuf_iterator<char>(in)),
						std::istreambuf_iterator<char>());
			}
			if (directory.parent_path() == directory)
				break;
		}
		return {};
	}

	struct ManifestFields
	{
		std::string Id;
		std::string Name;
		std::string Version = "1.0.0";
		std::string Abi;
		std::string Entry;
		std::string Engine;
		std::string Scope;
		std::string Ship;
		std::vector<std::string> Depends;
		std::vector<std::string> Provides;
		std::vector<std::string> Contributes;
	};

	std::string BuildYaml(const ManifestFields& fields)
	{
		std::string text = "id: " + fields.Id + "\n";
		text += "name: " + (fields.Name.empty() ? fields.Id : fields.Name) + "\n";
		text += "version: " + fields.Version + "\n";
		if (!fields.Abi.empty())
			text += "abi: " + fields.Abi + "\n";
		if (!fields.Entry.empty())
			text += "entry: " + fields.Entry + "\n";
		if (!fields.Engine.empty())
			text += "engine: \"" + fields.Engine + "\"\n";
		if (!fields.Scope.empty())
			text += "scope: " + fields.Scope + "\n";
		if (!fields.Ship.empty())
			text += "ship: " + fields.Ship + "\n";
		if (!fields.Depends.empty())
		{
			text += "depends:\n";
			for (const std::string& dependency : fields.Depends)
				text += "  - " + dependency + "\n";
		}
		if (!fields.Provides.empty())
		{
			text += "provides:\n";
			for (const std::string& provide : fields.Provides)
				text += "  - " + provide + "\n";
		}
		if (!fields.Contributes.empty())
		{
			text += "contributes:\n";
			for (const std::string& line : fields.Contributes)
				text += line + "\n";
		}
		return text;
	}

	void WritePlugin(const fs::path& root, const std::string& directory, const std::string& dllTarget,
		const std::string& yaml)
	{
		const fs::path pluginDirectory = root / directory;
		fs::create_directories(pluginDirectory / "bin");
		{
			std::ofstream out(pluginDirectory / "plugin.we.yaml", std::ios::binary | std::ios::trunc);
			CHECK(out.is_open());
			out << yaml;
		}
		std::error_code ec;
		fs::copy_file(DllDirectory() / (dllTarget + kLibraryExtension),
			pluginDirectory / "bin" / (directory + kLibraryExtension),
			fs::copy_options::overwrite_existing, ec);
		CHECK(!ec);
	}

	void WritePluginManifestOnly(const fs::path& root, const std::string& directory, const std::string& yaml)
	{
		const fs::path pluginDirectory = root / directory;
		fs::create_directories(pluginDirectory);
		std::ofstream out(pluginDirectory / "plugin.we.yaml", std::ios::binary | std::ios::trunc);
		CHECK(out.is_open());
		out << yaml;
	}

	void ExpectRejected(const PluginManager& manager, const std::string& id, const std::string& needle)
	{
		const PluginEntry* entry = manager.Find(id);
		if (!entry)
			throw std::runtime_error("plugin not found: " + id);
		if (entry->State != PluginState::Rejected)
			throw std::runtime_error("plugin " + id + " state = " + PluginStateName(entry->State)
				+ " (expected rejected)");
		if (entry->Diagnostic.find(needle) == std::string::npos)
			throw std::runtime_error("plugin " + id + " diagnostic '" + entry->Diagnostic
				+ "' does not contain '" + needle + "'");
	}


	void CaseOnlineProviderLifetime()
	{
		using namespace World::Network;
		using ModuleStatus = World::Modules::ModuleManager::Status;
		using PluginStatus = PluginManager::Status;
		const auto root = FreshRoot("online-provider");
		const std::string dll = "WePluginTestOnlineProvider";
		const auto gamePath = DllDirectory() / (dll + kLibraryExtension);
		ManifestFields fields;
		fields.Id = "test.online";
		WritePlugin(root / "engine", fields.Id, dll, BuildYaml(fields));
		fields.Entry = "WeOnlineFailQuery";
		WritePlugin(root / "failed", fields.Id, dll, BuildYaml(fields));

		WorldContext context;
		std::string error;
		{
			PluginManager rejected;
			CHECK(rejected.Discover(root / "failed", root / "project"));
			const auto mark = LogMark();
			CHECK(rejected.LoadAll(context, &error) == PluginStatus::Rejected);
			CHECK(LogContains(LogSince(mark), "online: provisional provider unavailable"));
			CHECK(LogCount(LogSince(mark), "online: managed cleanup") == 1);
			CHECK(!OnlineCapabilities("pluginDirectory"));
			CHECK(!LogContains(LogSince(mark), "online: cleanup registered another provider"));
		}

		struct Reply
		{
			NetOperation Id = 0;
			ServiceError Error = ServiceError::Internal;
			std::string Body;
		};
		ServiceClient client;
		auto start = [&](const char* service, Reply& reply, const char* json = R"({"wait":true})") {
			ServiceRequest request{};
			request.Kind = ServiceKind::Online;
			request.Service = service;
			request.Target = "Guest";
			request.Data = json;
			request.Size = static_cast<uint32_t>(std::strlen(json));
			return client.Start(request, [](const ServiceEvent& event, void* user) {
				auto& result = *static_cast<Reply*>(user);
				CHECK(event.Notice == ServiceNotice::Finished && !result.Id);
				result = {event.Id, event.Error, std::string(event.Data, event.Size)};
			}, &reply);
		};
		const char* pluginService = "platform:pluginDirectory";
		const char* gameService = "platform:gameDirectory";
		const char* guest = R"({"name":"player-1"})";
		auto& modules = context.Modules();
		CHECK(modules.Load(gamePath, context, &error) == ModuleStatus::Ok);
		CHECK(OnlineCapabilities("gameDirectory") == Identity);
		Reply cancelled, abandoned, independent;
		NetOperation abandonedId = 0;
		NetOperation independentId = 0;
		size_t shutdownMark = 0;
		{
			PluginManager manager;
			CHECK(manager.Discover(root / "engine", root / "project"));
			CHECK(manager.LoadAll(context, &error) == PluginStatus::Ok);
			CHECK(OnlineCapabilities("pluginDirectory") == Identity && OnlineCapabilities("forgotten") == Identity);
			auto pending = reinterpret_cast<bool (*)(NetOperation)>(manager.LookupExport(fields.Id, "online.pending", 1));
			auto late = reinterpret_cast<bool (*)()>(manager.LookupExport(fields.Id, "online.registerLate", 1));
			CHECK(pending && late && !late() && !OnlineCapabilities("late"));
			const auto id = start(pluginService, cancelled);
			CHECK(id && pending(id));
			client.Pump();
			CHECK(!cancelled.Id && pending(id));
			CHECK(manager.Unload(fields.Id, context, &error) == PluginStatus::NotSafePoint);
			CHECK(error.find("pluginDirectory") != std::string::npos && manager.LoadedCount() == 1);
			PluginReloadResult reload;
			CHECK(manager.UnloadForReload(fields.Id, context, nullptr, &reload) == PluginStatus::NotSafePoint);
			CHECK(!reload.Unloaded && !manager.HasPendingReload(fields.Id) && reload.RollbackPath.empty());
			CHECK(client.Cancel(id));
			CHECK(manager.Unload(fields.Id, context, &error) == PluginStatus::NotSafePoint && pending(id));
			client.Pump();
			CHECK(cancelled.Id == id && cancelled.Error == ServiceError::Cancelled && !pending(id));
			const auto mark = LogMark();
			CHECK(manager.Unload(fields.Id, context, &error) == PluginStatus::Ok);
			CHECK(LogContains(LogSince(mark), "online: provider unregistered"));
			CHECK(LogCount(LogSince(mark), "online: managed cleanup") == 1);
			CHECK(!OnlineCapabilities("pluginDirectory") && !OnlineCapabilities("forgotten"));
			CHECK(!start(pluginService, cancelled) && client.LastError() == ServiceError::Denied);
			// Windows won't overwrite an image still mapped by the loader.
			const auto pluginPath = root / "engine" / fields.Id / "bin" / (fields.Id + kLibraryExtension);
			CHECK(fs::copy_file(gamePath, pluginPath, fs::copy_options::overwrite_existing));
			CHECK(manager.Load(fields.Id, context, &error) == PluginStatus::Ok);
			Reply reloaded;
			const auto fresh = start(pluginService, reloaded, guest);
			client.Pump();
			CHECK(fresh && reloaded.Id == fresh && reloaded.Error == ServiceError::None && reloaded.Body == guest);

			auto& session = NetSession::Get();
			struct StopSession { ~StopSession() { NetSession::Get().Shutdown(); } } stop;
			CHECK(session.Operation(session.Host(0, 2)) == OperationState::Succeeded);
			CHECK(manager.Unload(fields.Id, context, &error) == PluginStatus::NotSafePoint);
			CHECK(error.find("session") != std::string::npos);
			CHECK(modules.Unload("game", context, &error) == ModuleStatus::NotSafePoint);
			CHECK(modules.FindById("game") && OnlineCapabilities("gameDirectory") == Identity);
			session.Leave();

			abandonedId = start(pluginService, abandoned);
			independentId = start(gameService, independent, guest);
			CHECK(abandonedId && independentId);
			shutdownMark = LogMark();
			manager.UnloadAll(context);
			CHECK(manager.LoadedCount() == 1);
		}
		CHECK(LogCount(LogSince(shutdownMark), "online: cancelled SDK request") == 1);
		CHECK(LogCount(LogSince(shutdownMark), "online: managed cleanup") == 1);
		CHECK(!OnlineCapabilities("pluginDirectory") && !client.Cancel(abandonedId));
		client.Pump();
		CHECK(!abandoned.Id && independent.Id == independentId &&
			independent.Error == ServiceError::None && independent.Body == guest);

		Reply gameCancelled;
		const auto gameId = start(gameService, gameCancelled);
		CHECK(gameId && modules.UnloadAt(0, context, &error) == ModuleStatus::NotSafePoint);
		modules.UnloadAll(context);
		CHECK(modules.Count() == 1 && modules.PathOf("game") == gamePath);
		CHECK(client.Cancel(gameId));
		client.Pump();
		CHECK(gameCancelled.Id == gameId && gameCancelled.Error == ServiceError::Cancelled);
		CHECK(modules.Unload("game", context, &error) == ModuleStatus::Ok && !OnlineCapabilities("gameDirectory"));
		CHECK(modules.Load(gamePath, context, &error) == ModuleStatus::Ok);
		CHECK(start(gameService, abandoned));
		client.Shutdown();
		CHECK(modules.Unload("game", context, &error) == ModuleStatus::Ok && !abandoned.Id);
		{
			WorldContext another;
			CHECK(another.Modules().Load(gamePath, another, &error) == ModuleStatus::Ok);
			abandonedId = start(gameService, abandoned);
			CHECK(abandonedId);
		}
		CHECK(!OnlineCapabilities("gameDirectory") && !client.Cancel(abandonedId));
		client.Pump();
		CHECK(!abandoned.Id);
	}

	void CaseDiscoveryTopologyAndUnload()
	{
		const fs::path root = FreshRoot("topology");
		ManifestFields alpha;
		alpha.Id = "test.alpha";
		alpha.Name = "Test Alpha";
		alpha.Engine = ">=2.0";
		alpha.Provides = { "cxx.exports", "test.extra" };
		WritePlugin(root / "engine", "test.alpha", "WePluginTestAlpha", BuildYaml(alpha));
		ManifestFields beta;
		beta.Id = "test.beta";
		beta.Depends = { "test.alpha" };
		beta.Provides = { "asset.type" };
		WritePlugin(root / "project", "test.beta", "WePluginTestBeta", BuildYaml(beta));

		WorldContext context;
		PluginManager manager;
		const size_t mark = LogMark();
		CHECK(manager.Discover(root / "engine", root / "project"));
		CHECK(manager.Count() == 2);
		CHECK(manager.LoadedCount() == 0);
		CHECK(manager.HostApi().StructSize == sizeof(WeHostApi));
		CHECK(manager.HostApi().AbiVersion == WE_PLUGIN_ABI_VERSION);

		CHECK(manager.LoadAll(context) == PluginManager::Status::Ok);
		CHECK(manager.LoadedCount() == 2);
		CHECK(manager.LoadOrder() == (std::vector<std::string>{ "test.alpha", "test.beta" }));

		const PluginEntry* alphaEntry = manager.Find("test.alpha");
		CHECK(alphaEntry != nullptr);
		CHECK(alphaEntry->State == PluginState::Loaded);
		CHECK(alphaEntry->EngineSatisfied);
		CHECK(alphaEntry->Order == 0);
		CHECK(alphaEntry->Manifest.Scope == PluginScope::Engine);
		CHECK(alphaEntry->Manifest.HasScopeField == false);
		CHECK(alphaEntry->Manifest.LibraryPath
			== alphaEntry->Manifest.Root / "bin" / ("test.alpha" + std::string(kLibraryExtension)));

		const PluginEntry* betaEntry = manager.Find("test.beta");
		CHECK(betaEntry != nullptr);
		CHECK(betaEntry->State == PluginState::Loaded);
		CHECK(betaEntry->Order == 1);
		CHECK(betaEntry->Manifest.Scope == PluginScope::Project);
		CHECK(betaEntry->Manifest.Depends.size() == 1);
		CHECK(betaEntry->Manifest.Depends[0] == "test.alpha");
		CHECK(betaEntry->Manifest.Ship == PluginShipPolicy::Auto);

		const std::vector<std::string> lines = LogSince(mark);
		CHECK(LogContains(lines, "[plugin] loaded id=test.alpha scope=engine order=0"));
		CHECK(LogContains(lines, "[plugin] loaded id=test.beta scope=project order=1"));
		CHECK(LogContains(lines, "[plugin] test.alpha: registered"));
		CHECK(LogContains(lines, "[plugin] test.beta: registered"));

		CHECK(!manager.Discover(root / "engine", root / "project"));
		CHECK(manager.LoadedCount() == 2);

		std::string error;
		CHECK(manager.Unload("test.alpha", context, &error) == PluginManager::Status::HasLoadedDependents);
		CHECK(error.find("test.beta") != std::string::npos);
		const size_t unloadMark = LogMark();
		CHECK(manager.Unload("test.beta", context, &error) == PluginManager::Status::Ok);
		CHECK(manager.Load("test.beta", context, &error) == PluginManager::Status::Ok);
		CHECK(manager.Unload("test.beta", context, &error) == PluginManager::Status::Ok);
		CHECK(manager.Unload("test.alpha", context, &error) == PluginManager::Status::Ok);
		CHECK(manager.LoadedCount() == 0);
		CHECK(manager.LoadOrder().empty());
		const PluginEntry* unloaded = manager.Find("test.alpha");
		CHECK(unloaded != nullptr && unloaded->State == PluginState::Unloaded && unloaded->Order == -1);

		const std::vector<std::string> unloadLines = LogSince(unloadMark);
		CHECK(LogCount(unloadLines, "[plugin] test.alpha: unregistered") == 1);
		CHECK(LogCount(unloadLines, "[plugin] test.beta: unregistered") == 2);
		CHECK(LogCount(unloadLines, "[plugin] unloaded id=test.alpha") == 1);
		CHECK(manager.Unload("test.alpha", context, &error) == PluginManager::Status::NotLoaded);
		CHECK(manager.Unload("test.missing", context, &error) == PluginManager::Status::NotFound);
		CHECK(manager.Load("test.missing", context, &error) == PluginManager::Status::NotFound);
	}

	void CaseManifestAbiMismatch()
	{
		const fs::path root = FreshRoot("manifest-abi");
		ManifestFields alpha;
		alpha.Id = "test.alpha";
		alpha.Abi = "2";
		WritePlugin(root / "engine", "test.alpha", "WePluginTestAlpha", BuildYaml(alpha));

		WorldContext context;
		PluginManager manager;
		const size_t mark = LogMark();
		CHECK(manager.Discover(root / "engine", root / "project"));
		ExpectRejected(manager, "test.alpha", "abi");
		std::string error;
		CHECK(manager.LoadAll(context, &error) == PluginManager::Status::Rejected);
		CHECK(manager.LoadedCount() == 0);
		CHECK(error.find("abi") != std::string::npos);
		CHECK(LogContains(LogSince(mark), "[plugin] rejected id=test.alpha"));
		CHECK(!LogContains(LogSince(mark), "[plugin] test.alpha: registered"));
	}

	void CaseEngineRequirementRejected()
	{
		const fs::path root = FreshRoot("engine-gate");
		ManifestFields old;
		old.Id = "test.oldengine";
		old.Engine = ">=99.0";
		WritePlugin(root / "engine", "test.oldengine", "WePluginTestAlpha", BuildYaml(old));
		ManifestFields dependent;
		dependent.Id = "test.dependent";
		dependent.Depends = { "test.oldengine" };
		WritePlugin(root / "project", "test.dependent", "WePluginTestBeta", BuildYaml(dependent));

		WorldContext context;
		PluginManager manager;
		const size_t mark = LogMark();
		CHECK(manager.Discover(root / "engine", root / "project"));
		const PluginEntry* entry = manager.Find("test.oldengine");
		CHECK(entry != nullptr);
		CHECK(entry->EngineSatisfied == false);
		ExpectRejected(manager, "test.oldengine", "engine requirement");
		ExpectRejected(manager, "test.oldengine", ">=99.0");
		ExpectRejected(manager, "test.oldengine",
			std::string("host engine ") + HostEngineVersion());
		ExpectRejected(manager, "test.dependent", "could not be loaded");
		CHECK(manager.LoadedCount() == 0);
		std::string error;
		CHECK(manager.LoadAll(context, &error) == PluginManager::Status::Rejected);
		CHECK(manager.LoadedCount() == 0);
		CHECK(error.find("engine requirement") != std::string::npos);
		CHECK(LogContains(LogSince(mark), "[plugin] rejected id=test.oldengine"));
		CHECK(!LogContains(LogSince(mark), "[plugin] test.oldengine: registered"));
	}

	void CasePluginAbiMismatch()
	{
		const fs::path root = FreshRoot("plugin-abi");
		ManifestFields fields;
		fields.Id = "test.abi";
		WritePlugin(root / "engine", "test.abi", "WePluginTestAbiBad", BuildYaml(fields));

		WorldContext context;
		PluginManager manager;
		const size_t mark = LogMark();
		CHECK(manager.Discover(root / "engine", root / "project"));
		std::string error;
		CHECK(manager.LoadAll(context, &error) == PluginManager::Status::Rejected);
		ExpectRejected(manager, "test.abi", "ABI version mismatch");
		const PluginEntry* entry = manager.Find("test.abi");
		CHECK(entry != nullptr && entry->PluginAbi == WE_PLUGIN_ABI_VERSION + 1);
		CHECK(!LogContains(LogSince(mark), "[plugin] test.abi: registered"));
	}

	void CaseStructSizeMismatch()
	{
		const fs::path root = FreshRoot("struct-size");
		ManifestFields fields;
		fields.Id = "test.size";
		WritePlugin(root / "engine", "test.size", "WePluginTestSizeBad", BuildYaml(fields));

		WorldContext context;
		PluginManager manager;
		CHECK(manager.Discover(root / "engine", root / "project"));
		std::string error;
		CHECK(manager.LoadAll(context, &error) == PluginManager::Status::Rejected);
		ExpectRejected(manager, "test.size", "struct too small");
	}

	void CaseStructSizeLargerAccepted()
	{
		const fs::path root = FreshRoot("struct-size-large");
		ManifestFields fields;
		fields.Id = "test.size.large";
		WritePlugin(root / "engine", "test.size.large", "WePluginTestSizeLarge", BuildYaml(fields));

		WorldContext context;
		PluginManager manager;
		const size_t mark = LogMark();
		CHECK(manager.Discover(root / "engine", root / "project"));
		std::string error;
		CHECK(manager.LoadAll(context, &error) == PluginManager::Status::Ok);
		const PluginEntry* entry = manager.Find("test.size.large");
		CHECK(entry != nullptr && entry->State == PluginState::Loaded);
		CHECK(entry != nullptr && entry->PluginStructSize == sizeof(WePlugin) + 32);
		CHECK(LogContains(LogSince(mark), "[plugin] test.size.large: registered (larger struct accepted)"));
		manager.UnloadAll(context);
		CHECK(entry != nullptr && entry->State == PluginState::Unloaded);
	}

	void CaseDevBinaryRootResolution()
	{
		const fs::path root = FreshRoot("dev-bin-root");
		const fs::path devRoot = root / "dev-build" / "plugins" / "Debug";
		fs::create_directories(devRoot);
		ManifestFields fields;
		fields.Id = "test.alpha";
		WritePluginManifestOnly(root / "engine", "test.alpha", BuildYaml(fields));
		const std::string fileName = "test.alpha" + std::string(kLibraryExtension);
		std::error_code copyError;
		fs::copy_file(DllDirectory() / (std::string("WePluginTestAlpha") + kLibraryExtension),
			devRoot / fileName, fs::copy_options::overwrite_existing, copyError);
		CHECK(!copyError);

		WorldContext context;
		PluginManager manager;
		CHECK(manager.Discover(root / "engine", root / "project", { devRoot }));
		const PluginEntry* entry = manager.Find("test.alpha");
		CHECK(entry != nullptr && entry->Manifest.LibraryPath == devRoot / fileName);
		std::string error;
		CHECK(manager.LoadAll(context, &error) == PluginManager::Status::Ok);
		CHECK(entry != nullptr && entry->State == PluginState::Loaded);
		CHECK(entry != nullptr
			&& std::find(entry->ExportNames.begin(), entry->ExportNames.end(), "alpha.ping")
				!= entry->ExportNames.end());
		manager.UnloadAll(context);
	}

	void CaseDuplicateId()
	{
		const fs::path root = FreshRoot("duplicate-id");
		ManifestFields fields;
		fields.Id = "test.dup";
		WritePlugin(root / "engine", "test.dup-a", "WePluginTestAlpha", BuildYaml(fields));
		WritePlugin(root / "engine", "test.dup-b", "WePluginTestAlpha", BuildYaml(fields));

		PluginManager manager;
		CHECK(manager.Discover(root / "engine", root / "project"));
		CHECK(manager.Count() == 2);
		const PluginEntry* first = manager.Find("test.dup");
		CHECK(first != nullptr && first->State == PluginState::Discovered);
		CHECK(first->Manifest.Root.filename() == "test.dup-a");

		size_t rejected = 0;
		std::string diagnostic;
		for (const PluginEntry& entry : manager.Entries())
		{
			if (entry.State != PluginState::Rejected)
				continue;
			++rejected;
			diagnostic = entry.Diagnostic;
			CHECK(entry.Manifest.Root.filename() == "test.dup-b");
		}
		CHECK(rejected == 1);
		CHECK(diagnostic.find("duplicate plugin id 'test.dup'") != std::string::npos);
	}

	void CaseMissingDependency()
	{
		const fs::path root = FreshRoot("missing-dependency");
		ManifestFields alpha;
		alpha.Id = "test.alpha";
		alpha.Depends = { "test.absent" };
		WritePlugin(root / "engine", "test.alpha", "WePluginTestAlpha", BuildYaml(alpha));
		ManifestFields beta;
		beta.Id = "test.beta";
		beta.Depends = { "test.alpha" };
		WritePlugin(root / "engine", "test.beta", "WePluginTestBeta", BuildYaml(beta));

		WorldContext context;
		PluginManager manager;
		CHECK(manager.Discover(root / "engine", root / "project"));
		ExpectRejected(manager, "test.alpha", "missing dependency 'test.absent'");
		ExpectRejected(manager, "test.beta", "dependency 'test.alpha' could not be loaded");
		std::string error;
		CHECK(manager.LoadAll(context, &error) == PluginManager::Status::Rejected);
		CHECK(manager.LoadedCount() == 0);
	}

	void CaseDependencyCycle()
	{
		const fs::path root = FreshRoot("cycle");
		ManifestFields alpha;
		alpha.Id = "test.alpha";
		alpha.Depends = { "test.beta" };
		WritePlugin(root / "engine", "test.alpha", "WePluginTestAlpha", BuildYaml(alpha));
		ManifestFields beta;
		beta.Id = "test.beta";
		beta.Depends = { "test.alpha" };
		WritePlugin(root / "engine", "test.beta", "WePluginTestBeta", BuildYaml(beta));

		WorldContext context;
		PluginManager manager;
		CHECK(manager.Discover(root / "engine", root / "project"));
		ExpectRejected(manager, "test.alpha", "dependency cycle");
		ExpectRejected(manager, "test.beta", "dependency cycle");
		const PluginEntry* entry = manager.Find("test.alpha");
		CHECK(entry != nullptr);
		CHECK(entry->Diagnostic.find("test.alpha") != std::string::npos);
		CHECK(entry->Diagnostic.find("test.beta") != std::string::npos);
		CHECK(entry->Diagnostic.find("->") != std::string::npos);
		std::string error;
		CHECK(manager.LoadAll(context, &error) == PluginManager::Status::Rejected);
		CHECK(manager.LoadedCount() == 0);
	}

	void CaseScopeMismatch()
	{
		const fs::path root = FreshRoot("scope");
		ManifestFields alpha;
		alpha.Id = "test.alpha";
		alpha.Scope = "project";
		WritePlugin(root / "engine", "test.alpha", "WePluginTestAlpha", BuildYaml(alpha));
		ManifestFields beta;
		beta.Id = "test.beta";
		beta.Scope = "engine";
		WritePlugin(root / "project", "test.beta", "WePluginTestBeta", BuildYaml(beta));

		WorldContext context;
		PluginManager manager;
		CHECK(manager.Discover(root / "engine", root / "project"));
		ExpectRejected(manager, "test.alpha", "does not match its location");
		ExpectRejected(manager, "test.beta", "does not match its location");
		std::string error;
		CHECK(manager.LoadAll(context, &error) == PluginManager::Status::Rejected);
		CHECK(manager.LoadedCount() == 0);
	}

	void CaseMissingEntrySymbol()
	{
		const fs::path root = FreshRoot("missing-entry");
		ManifestFields alpha;
		alpha.Id = "test.alpha";
		alpha.Entry = "WePluginQueryMissing";
		WritePlugin(root / "engine", "test.alpha", "WePluginTestAlpha", BuildYaml(alpha));

		WorldContext context;
		PluginManager manager;
		CHECK(manager.Discover(root / "engine", root / "project"));
		std::string error;
		CHECK(manager.LoadAll(context, &error) == PluginManager::Status::Rejected);
		ExpectRejected(manager, "test.alpha", "missing entry symbol");
	}

	void CaseNoRegister()
	{
		const fs::path root = FreshRoot("no-register");
		ManifestFields fields;
		fields.Id = "test.noregister";
		WritePlugin(root / "engine", "test.noregister", "WePluginTestNoRegister", BuildYaml(fields));

		WorldContext context;
		PluginManager manager;
		CHECK(manager.Discover(root / "engine", root / "project"));
		std::string error;
		CHECK(manager.LoadAll(context, &error) == PluginManager::Status::Rejected);
		ExpectRejected(manager, "test.noregister", "no Register entry");
	}

	void CaseIdMismatch()
	{
		const fs::path root = FreshRoot("id-mismatch");
		ManifestFields fields;
		fields.Id = "test.idmismatch";
		WritePlugin(root / "engine", "test.idmismatch", "WePluginTestIdMismatch", BuildYaml(fields));

		WorldContext context;
		PluginManager manager;
		CHECK(manager.Discover(root / "engine", root / "project"));
		std::string error;
		CHECK(manager.LoadAll(context, &error) == PluginManager::Status::Rejected);
		ExpectRejected(manager, "test.idmismatch", "does not match manifest id");
	}

	void CaseFailureIsolation()
	{
		const fs::path root = FreshRoot("failure-isolation");
		ManifestFields alpha;
		alpha.Id = "test.alpha";
		WritePlugin(root / "engine", "test.alpha", "WePluginTestAlpha", BuildYaml(alpha));
		ManifestFields fail;
		fail.Id = "test.fail";
		WritePlugin(root / "engine", "test.fail", "WePluginTestFailRegister", BuildYaml(fail));
		ManifestFields throwing;
		throwing.Id = "test.throw";
		WritePlugin(root / "engine", "test.throw", "WePluginTestThrowRegister", BuildYaml(throwing));
		ManifestFields beta;
		beta.Id = "test.beta";
		beta.Depends = { "test.alpha" };
		beta.Provides = { "asset.type" };
		WritePlugin(root / "project", "test.beta", "WePluginTestBeta", BuildYaml(beta));

		WorldContext context;
		PluginManager manager;
		const size_t mark = LogMark();
		CHECK(manager.Discover(root / "engine", root / "project"));
		std::string error;
		CHECK(manager.LoadAll(context, &error) == PluginManager::Status::Rejected);
		ExpectRejected(manager, "test.fail", "Register returned false");
		ExpectRejected(manager, "test.throw", "exception");

		const PluginEntry* alphaEntry = manager.Find("test.alpha");
		CHECK(alphaEntry != nullptr && alphaEntry->State == PluginState::Loaded && alphaEntry->Order == 0);
		const PluginEntry* betaEntry = manager.Find("test.beta");
		CHECK(betaEntry != nullptr && betaEntry->State == PluginState::Loaded && betaEntry->Order == 1);
		CHECK(manager.LoadedCount() == 2);

		const std::vector<std::string> lines = LogSince(mark);
		CHECK(LogContains(lines, "[plugin] test.fail: register-attempted"));
		CHECK(!LogContains(lines, "[plugin] test.fail: unregister-called"));
		CHECK(LogContains(lines, "[plugin] test.throw: register-throw"));
		CHECK(LogContains(lines, "[plugin] test.throw: unregister-after-throw"));

		manager.UnloadAll(context);
		CHECK(manager.LoadedCount() == 0);
	}

	void CaseDeclarationWarnings()
	{
		const fs::path root = FreshRoot("warnings");
		ManifestFields alpha;
		alpha.Id = "test.alpha";
		alpha.Provides = { "cxx.exports" };
		WritePlugin(root / "engine", "test.alpha", "WePluginTestAlpha", BuildYaml(alpha));

		WorldContext context;
		PluginManager manager;
		const size_t mark = LogMark();
		CHECK(manager.Discover(root / "engine", root / "project"));
		CHECK(manager.LoadAll(context) == PluginManager::Status::Ok);
		CHECK(manager.LoadedCount() == 1);
		const std::vector<std::string> lines = LogSince(mark);
		CHECK(LogContains(lines, "provides mismatch"));
		CHECK(LogContains(lines, "engine mismatch"));
		manager.UnloadAll(context);
	}

	void CaseEmptyRoots()
	{
		const fs::path root = FreshRoot("empty");
		WorldContext context;
		PluginManager manager;
		CHECK(manager.Discover(root / "no-such-engine-root", root / "no-such-project-root"));
		CHECK(manager.Count() == 0);
		CHECK(manager.Entries().empty());
		CHECK(manager.LoadAll(context) == PluginManager::Status::Ok);
		CHECK(manager.LoadedCount() == 0);
		CHECK(manager.LoadOrder().empty());
	}

	void CaseHostApiRegistrationSurface()
	{
		const fs::path root = FreshRoot("host-api");
		ManifestFields fields;
		fields.Id = "test.hostapi";
		WritePlugin(root / "engine", "test.hostapi", "WePluginTestHostApi", BuildYaml(fields));

		WorldContext context;
		PluginManager manager;
		const size_t mark = LogMark();
		CHECK(manager.Discover(root / "engine", root / "project"));
		std::string error;
		CHECK(manager.LoadAll(context, &error) == PluginManager::Status::Ok);
		CHECK(manager.LoadedCount() == 1);

		const std::vector<std::string> lines = LogSince(mark);
		CHECK(LogContains(lines, "[plugin] test.hostapi: registered asset type 'test.hostapi.type'"));
		CHECK(LogContains(lines, "already registered"));
		CHECK(LogContains(lines, "asset-type-duplicate-rejected"));
		CHECK(LogContains(lines, "[plugin] test.hostapi: registered importer 'test.hostapi.importer'"));
		CHECK(LogContains(lines, "importer-duplicate-rejected"));

		World::AssetTypeRegistry& registry = World::AssetTypeRegistry::Get();
		const World::AssetTypeDesc* type = registry.Find("test.hostapi.type");
		CHECK(type != nullptr);
		CHECK(type->Label == "Host API Test Type");
		CHECK(type->Extension == ".whostapi");
		CHECK(type->SortOrder == 77);
		CHECK(static_cast<bool>(type->Create));
		const fs::path createDir = FreshRoot("host-api-create");
		std::string createError;
		CHECK(type->Create(createDir, &createError));
		CHECK(fs::is_regular_file(createDir / "hostapi.created"));
		CHECK(ReadFileText(createDir / "hostapi.created") == "created-by-test.hostapi");

		std::vector<std::shared_ptr<World::Asset::IAssetImporter>> importers = manager.PluginImporters();
		CHECK(importers.size() == 1);
		const std::shared_ptr<World::Asset::IAssetImporter>& importer = importers.front();
		CHECK(importer->Name() == "test.hostapi.importer");
		CHECK(importer->Version() == 3);
		const fs::path source = createDir / "sample.whostapi";
		WriteFileText(source, "payload");
		CHECK(importer->Matches(source));
		CHECK(!importer->Matches(createDir / "sample.txt"));
		CHECK(importer->SettingsFingerprint(source) == 7);
		World::Asset::ImportRequest request;
		request.LogicalPath = "sample.whostapi";
		request.Source = source;
		std::error_code importError;
		const World::Asset::ImportResult imported = importer->Import(request, importError);
		CHECK(imported.Ok);
		CHECK(!importError);
		CHECK(imported.Error.empty());
		CHECK(std::string(imported.Data.begin(), imported.Data.end()) == "IMPORTED:payload");
		CHECK(imported.Outputs.empty());

		{
			const fs::path cookRoot = FreshRoot("host-api-cook");
			const fs::path content = cookRoot / "content";
			fs::create_directories(content);
			WriteFileText(content / "note.whostapi", "cook-me");
			fs::create_directories(content / "plain");
			WriteFileText(content / "plain" / "note.txt", "untouched");

			World::Asset::ProjectManifest manifest;
			manifest.Id = "test.hostapi.cook";
			manifest.ContentRoot = "content";
			manifest.StartScene = "note.whostapi";
			const fs::path manifestPath = cookRoot / "project.we.yaml";
			std::string manifestError;
			CHECK(World::Asset::ProjectManifest::Save(manifestPath, manifest, &manifestError));

			std::vector<std::shared_ptr<World::Asset::IAssetImporter>> composition =
				World::Asset::DefaultImporters();
			const auto passThrough = std::find_if(composition.begin(), composition.end(),
				[](const std::shared_ptr<World::Asset::IAssetImporter>& item)
				{
					return item && item->Name() == "PassThrough";
				});
			CHECK(passThrough != composition.end());
			const std::vector<std::shared_ptr<World::Asset::IAssetImporter>> pluginImporters =
				manager.PluginImporters();
			composition.insert(passThrough, pluginImporters.begin(), pluginImporters.end());

			World::Asset::CookPipeline pipeline(std::move(composition));
			World::Asset::CookSummary summary;
			const fs::path outputDir = cookRoot / "cooked-output";
			pipeline.Cook(manifest, manifestPath, outputDir, false, &summary);
			CHECK(summary.Total == 2);
			CHECK(summary.Failed == 0);
			CHECK(summary.Changed == 2);
			CHECK(ReadFileText(outputDir / "cooked" / "note.whostapi") == "IMPORTED:cook-me");
			CHECK(ReadFileText(outputDir / "cooked" / "plain" / "note.txt") == "untouched");
		}

		const size_t unloadMark = LogMark();
		CHECK(manager.Unload("test.hostapi", context, &error) == PluginManager::Status::Ok);
		CHECK(registry.Find("test.hostapi.type") == nullptr);
		CHECK(manager.PluginImporters().empty());
		const std::vector<std::string> unloadLines = LogSince(unloadMark);
		CHECK(LogContains(unloadLines, "asset-type-unregistered idempotent"));
		CHECK(LogContains(unloadLines, "importer-unregistered idempotent"));
		CHECK(!LogContains(unloadLines, "force-removed"));
	}

	void CaseLeakedRegistrationSweep()
	{
		const fs::path root = FreshRoot("leaky");
		ManifestFields fields;
		fields.Id = "test.leaky";
		WritePlugin(root / "engine", "test.leaky", "WePluginTestLeaky", BuildYaml(fields));

		WorldContext context;
		PluginManager manager;
		CHECK(manager.Discover(root / "engine", root / "project"));
		std::string error;
		CHECK(manager.LoadAll(context, &error) == PluginManager::Status::Ok);

		World::AssetTypeRegistry& registry = World::AssetTypeRegistry::Get();
		CHECK(registry.Find("test.leaky.type") != nullptr);
		CHECK(manager.PluginImporters().size() == 1);

		const size_t unloadMark = LogMark();
		CHECK(manager.Unload("test.leaky", context, &error) == PluginManager::Status::Ok);
		CHECK(registry.Find("test.leaky.type") == nullptr);
		CHECK(manager.PluginImporters().empty());
		const std::vector<std::string> unloadLines = LogSince(unloadMark);
		CHECK(LogContains(unloadLines,
			"asset type 'test.leaky.type' was not unregistered by the plugin; force-removed"));
		CHECK(LogContains(unloadLines,
			"importer 'test.leaky.importer' was not unregistered by the plugin; force-removed"));

		CHECK(manager.Load("test.leaky", context, &error) == PluginManager::Status::Ok);
		CHECK(registry.Find("test.leaky.type") != nullptr);
		manager.UnloadAll(context);
		CHECK(registry.Find("test.leaky.type") == nullptr);
		CHECK(manager.PluginImporters().empty());
	}

	void CaseLookupExport()
	{
		const fs::path root = FreshRoot("lookup");
		ManifestFields alpha;
		alpha.Id = "test.alpha";
		WritePlugin(root / "engine", "test.alpha", "WePluginTestAlpha", BuildYaml(alpha));
		ManifestFields lookup;
		lookup.Id = "test.lookup";
		lookup.Depends = { "test.alpha" };
		WritePlugin(root / "engine", "test.lookup", "WePluginTestLookup", BuildYaml(lookup));

		WorldContext context;
		PluginManager manager;
		const size_t mark = LogMark();
		CHECK(manager.Discover(root / "engine", root / "project"));
		std::string error;
		CHECK(manager.LoadAll(context, &error) == PluginManager::Status::Ok);
		CHECK(manager.LoadOrder() == (std::vector<std::string>{ "test.alpha", "test.lookup" }));

		void* ping = manager.LookupExport("test.alpha", "alpha.ping", 1);
		CHECK(ping != nullptr);
		CHECK(manager.LookupExport("test.alpha", "alpha.ping", 2) == nullptr);
		CHECK(manager.LookupExport("test.alpha", "alpha.absent", 1) == nullptr);
		CHECK(manager.LookupExport("test.missing", "alpha.ping", 1) == nullptr);
		const auto pingFn = reinterpret_cast<int (*)()>(ping);
		CHECK(pingFn != nullptr && pingFn() == 42);

		const std::vector<std::string> lines = LogSince(mark);
		CHECK(LogContains(lines, "test.lookup: lookup alpha.ping v1 hit"));
		CHECK(LogContains(lines, "test.lookup: lookup alpha.ping v2 miss (min version)"));
		CHECK(LogContains(lines, "test.lookup: lookup alpha.absent miss"));
		CHECK(LogContains(lines, "test.lookup: lookup test.absent miss"));

		manager.UnloadAll(context);
		CHECK(manager.LookupExport("test.alpha", "alpha.ping", 1) == nullptr);
	}

	void CaseExamplePluginDiscoverable()
	{
		const fs::path example = fs::path(WE_PLUGIN_EXAMPLE_DIR);
		CHECK(fs::is_regular_file(example / "plugin.we.yaml"));
		CHECK(fs::is_regular_file(example / "src" / "HelloImport.cpp"));
		CHECK(fs::is_regular_file(example / "CMakeLists.txt"));

		const fs::path root = FreshRoot("example-plugin");
		fs::create_directories(root / "engine" / "hello-import");
		std::error_code copyError;
		fs::copy_file(example / "plugin.we.yaml",
			root / "engine" / "hello-import" / "plugin.we.yaml",
			fs::copy_options::overwrite_existing, copyError);
		CHECK(!copyError);

		PluginManager manager;
		CHECK(manager.Discover(root / "engine", root / "project"));
		CHECK(manager.Count() == 1);
		const PluginEntry* entry = manager.Find("engine.hello-import");
		CHECK(entry != nullptr);
		CHECK(entry->State == PluginState::Discovered);
		CHECK(entry->Manifest.Name == "Hello Import");
		CHECK(entry->Manifest.Abi == WE_PLUGIN_ABI_VERSION);
		CHECK(entry->Manifest.Entry == "WePluginQuery");
		CHECK(entry->Manifest.Scope == PluginScope::Engine);
		CHECK(entry->Manifest.Ship == PluginShipPolicy::Auto);
		CHECK(entry->Manifest.Provides == (std::vector<std::string>{
			"asset.type", "asset.importer", "cxx.exports" }));
		CHECK(entry->Manifest.LibraryPath
			== entry->Manifest.Root / "bin" / ("hello-import" + std::string(kLibraryExtension)));

#if defined(WE_PLUGIN_EXAMPLE_DLL)
		const fs::path exampleDll = fs::path(WE_PLUGIN_EXAMPLE_DLL);
		CHECK(fs::is_regular_file(exampleDll));
		fs::create_directories(root / "engine" / "hello-import" / "bin");
		fs::copy_file(exampleDll,
			root / "engine" / "hello-import" / "bin" / ("hello-import" + std::string(kLibraryExtension)),
			fs::copy_options::overwrite_existing, copyError);
		CHECK(!copyError);

		WorldContext context;
		std::string error;
		CHECK(manager.LoadAll(context, &error) == PluginManager::Status::Ok);
		CHECK(manager.LoadOrder() == (std::vector<std::string>{ "engine.hello-import" }));
		const PluginEntry* loaded = manager.Find("engine.hello-import");
		CHECK(loaded != nullptr && loaded->State == PluginState::Loaded);

		World::AssetTypeRegistry& registry = World::AssetTypeRegistry::Get();
		const World::AssetTypeDesc* type = registry.Find("hello");
		CHECK(type != nullptr);
		CHECK(type->Extension == ".whello");
		CHECK(static_cast<bool>(type->Create));
		const fs::path createDir = FreshRoot("example-plugin-create");
		std::string createError;
		CHECK(type->Create(createDir, &createError));
		CHECK(fs::is_regular_file(createDir / "hello.whello"));
		CHECK(ReadFileText(createDir / "hello.whello").find("engine.hello-import") != std::string::npos);

		const std::vector<std::shared_ptr<World::Asset::IAssetImporter>> pluginImporters =
			manager.PluginImporters();
		CHECK(pluginImporters.size() == 1);
		CHECK(pluginImporters.front()->Name() == "hello.whello");
		CHECK(pluginImporters.front()->Version() == 1);
		const fs::path source = createDir / "sample.whello";
		WriteFileText(source, "abc");
		CHECK(pluginImporters.front()->Matches(source));
		World::Asset::ImportRequest request;
		request.LogicalPath = "sample.whello";
		request.Source = source;
		std::error_code importError;
		const World::Asset::ImportResult imported = pluginImporters.front()->Import(request, importError);
		CHECK(imported.Ok);
		CHECK(std::string(imported.Data.begin(), imported.Data.end()) == "WHELLO1\nabc");

		void* version = manager.LookupExport("engine.hello-import", "hello.version", 1);
		CHECK(version != nullptr);
		CHECK(manager.LookupExport("engine.hello-import", "hello.version", 2) == nullptr);
		const auto versionFn = reinterpret_cast<uint32_t (*)()>(version);
		CHECK(versionFn != nullptr && versionFn() == 1);

		manager.UnloadAll(context);
		CHECK(registry.Find("hello") == nullptr);
		CHECK(manager.PluginImporters().empty());
		CHECK(manager.LookupExport("engine.hello-import", "hello.version", 1) == nullptr);
#else
		CHECK(manager.LoadOrder().empty());
#endif
	}

	void CaseComponentSchemaRegistration()
	{
		const fs::path root = FreshRoot("component-schema");
		ManifestFields fields;
		fields.Id = "test.component";
		WritePlugin(root / "engine", "test.component", "WePluginTestComponent", BuildYaml(fields));

		WorldContext context;
		Schema::SchemaRegistry& schemas = context.Schemas();
		PluginManager manager;
		const size_t mark = LogMark();
		CHECK(manager.Discover(root / "engine", root / "project"));
		std::string error;
		CHECK(manager.LoadAll(context, &error) == PluginManager::Status::Ok);
		CHECK(manager.LoadedCount() == 1);

		const std::vector<std::string> lines = LogSince(mark);
		CHECK(LogContains(lines, "unsupported kind"));
		CHECK(LogContains(lines, "does not match its kind"));
		CHECK(LogContains(lines, "no storage bridge"));
		CHECK(LogContains(lines, "unsupported-kind-rejected"));
		CHECK(LogContains(lines, "size-mismatch-rejected"));
		CHECK(LogContains(lines, "component-id-rejected"));
		CHECK(LogContains(lines,
			"[plugin] test.component: registered component 'test.component.Health' (5 field(s))"));
		CHECK(LogContains(lines,
			"[plugin] test.component: registered component 'test.component.Shield' (1 field(s))"));
		CHECK(LogContains(lines, "already registered by this plugin; registration ignored"));
		CHECK(LogContains(lines, "component-duplicate-rejected"));

		const Schema::TypeSchema* health = schemas.Find("test.component.Health");
		CHECK(health != nullptr);
		CHECK(health->Category == Schema::TypeCategory::Component);
		CHECK(health->DisplayName == "Plugin Health");
		CHECK(health->Storage == nullptr);
		const Schema::TypeSchema* shield = schemas.Find("test.component.Shield");
		CHECK(shield != nullptr && shield->Category == Schema::TypeCategory::Component);
		CHECK(schemas.ListByModule("test.component").size() == 2);
		CHECK(schemas.List(Schema::TypeCategory::Component).size() >= 2);

		CHECK(health->Fields.size() == 5);
		CHECK(health->Fields[0].Name == "Enabled");
		CHECK(health->Fields[0].K == Schema::Kind::Bool);
		CHECK(health->Fields[0].Id.Value == Schema::Fnv1a64("Enabled"));
		CHECK(health->Fields[0].Meta.ReadOnly == true);
		CHECK(health->Fields[0].Meta.Color == false);
		CHECK(health->Fields[1].Name == "Charges");
		CHECK(health->Fields[1].K == Schema::Kind::Int32);
		CHECK(health->Fields[2].Name == "Health");
		CHECK(health->Fields[2].K == Schema::Kind::Float);
		CHECK(health->Fields[2].Meta.Doc == "Hit points.");
		CHECK(health->Fields[3].Name == "Offset");
		CHECK(health->Fields[3].K == Schema::Kind::Vec3);
		CHECK(health->Fields[3].Meta.Color == true);
		CHECK(health->Fields[4].Name == "Tier");
		CHECK(health->Fields[4].K == Schema::Kind::UInt8);
		CHECK(health->Fields[4].Meta.Choices == (std::vector<std::string>{ "light", "heavy" }));

		WePluginComponentFixture::HealthFixture source;
		source.Enabled = true;
		source.Charges = 7;
		source.Health = 42.5f;
		source.Offset = { 1.0f, 2.0f, 3.0f };
		source.Tier = 1;
		const Schema::Value written = Schema::ReadStructValue(*health, &source);
		const Schema::ValueMap* map = std::get_if<Schema::ValueMap>(&written);
		CHECK(map != nullptr);
		CHECK(std::get<bool>(map->at("Enabled")) == true);
		CHECK(std::get<int32_t>(map->at("Charges")) == 7);
		CHECK(std::get<float>(map->at("Health")) == 42.5f);
		CHECK(std::get<glm::vec3>(map->at("Offset")) == glm::vec3(1.0f, 2.0f, 3.0f));
		CHECK(std::get<uint8_t>(map->at("Tier")) == 1);

		WePluginComponentFixture::HealthFixture restored;
		CHECK(Schema::WriteStructValue(*health, &restored, written));
		CHECK(restored.Enabled == true && restored.Charges == 7);
		CHECK(restored.Health == 42.5f);
		CHECK(restored.Offset.X == 1.0f && restored.Offset.Y == 2.0f && restored.Offset.Z == 3.0f);
		CHECK(restored.Tier == 1);
		const auto* raw = reinterpret_cast<const uint8_t*>(&restored);
		float rawHealth = 0.0f;
		std::memcpy(&rawHealth, raw + offsetof(WePluginComponentFixture::HealthFixture, Health),
			sizeof(float));
		CHECK(rawHealth == 42.5f);
		int32_t rawCharges = 0;
		std::memcpy(&rawCharges, raw + offsetof(WePluginComponentFixture::HealthFixture, Charges),
			sizeof(int32_t));
		CHECK(rawCharges == 7);
		CHECK(raw[offsetof(WePluginComponentFixture::HealthFixture, Enabled)] == 1);
		CHECK(raw[offsetof(WePluginComponentFixture::HealthFixture, Tier)] == 1);

		WePluginComponentFixture::ShieldFixture shieldSource;
		shieldSource.Shield = 12.5f;
		const Schema::Value shieldValue = Schema::ReadStructValue(*shield, &shieldSource);
		WePluginComponentFixture::ShieldFixture shieldRestored;
		CHECK(Schema::WriteStructValue(*shield, &shieldRestored, shieldValue));
		CHECK(shieldRestored.Shield == 12.5f);

		const auto unregisterFn = reinterpret_cast<bool (*)(const char*)>(
			manager.LookupExport("test.component", "component.unregister", 1));
		CHECK(unregisterFn != nullptr);
		const size_t partialMark = LogMark();
		CHECK(unregisterFn("test.component.Health"));
		CHECK(schemas.Find("test.component.Health") == nullptr);
		CHECK(schemas.Find("test.component.Shield") != nullptr);
		CHECK(schemas.ListByModule("test.component").size() == 1);
		CHECK(LogContains(LogSince(partialMark),
			"[plugin] test.component: unregistered component 'test.component.Health'"));

		const size_t idempotentMark = LogMark();
		CHECK(unregisterFn("test.component.Health"));
		CHECK(!LogContains(LogSince(idempotentMark), "is not owned by this plugin"));

		const size_t unloadMark = LogMark();
		CHECK(manager.Unload("test.component", context, &error) == PluginManager::Status::Ok);
		CHECK(schemas.Find("test.component.Health") == nullptr);
		CHECK(schemas.Find("test.component.Shield") == nullptr);
		CHECK(schemas.ListByModule("test.component").empty());
		const std::vector<std::string> unloadLines = LogSince(unloadMark);
		CHECK(LogContains(unloadLines, "component-unregistered idempotent"));
		CHECK(!LogContains(unloadLines, "force-removed"));

		CHECK(manager.Load("test.component", context, &error) == PluginManager::Status::Ok);
		CHECK(schemas.Find("test.component.Health") != nullptr);
		CHECK(schemas.Find("test.component.Shield") != nullptr);
		CHECK(schemas.ListByModule("test.component").size() == 2);
		manager.UnloadAll(context);
		CHECK(schemas.ListByModule("test.component").empty());
	}

	void CaseLeakedComponentSweep()
	{
		const fs::path root = FreshRoot("leaky-component");
		ManifestFields component;
		component.Id = "test.component";
		WritePlugin(root / "engine", "test.component", "WePluginTestComponent", BuildYaml(component));
		ManifestFields leaky;
		leaky.Id = "test.leakycomponent";
		WritePlugin(root / "engine", "test.leakycomponent", "WePluginTestLeakyComponent", BuildYaml(leaky));

		WorldContext context;
		Schema::SchemaRegistry& schemas = context.Schemas();
		{
			PluginManager manager;
			CHECK(manager.Discover(root / "engine", root / "project"));
			std::string error;
			CHECK(manager.LoadAll(context, &error) == PluginManager::Status::Ok);
			CHECK(manager.LoadedCount() == 2);
			CHECK(schemas.Find("test.leakycomponent.Shield") != nullptr);

			const auto unregisterFn = reinterpret_cast<bool (*)(const char*)>(
				manager.LookupExport("test.component", "component.unregister", 1));
			CHECK(unregisterFn != nullptr);
			const size_t crossMark = LogMark();
			CHECK(!unregisterFn("test.leakycomponent.Shield"));
			CHECK(LogContains(LogSince(crossMark), "is not owned by this plugin; unregister ignored"));
			CHECK(schemas.Find("test.leakycomponent.Shield") != nullptr);

			const size_t unloadMark = LogMark();
			CHECK(manager.Unload("test.leakycomponent", context, &error) == PluginManager::Status::Ok);
			CHECK(schemas.Find("test.leakycomponent.Shield") == nullptr);
			CHECK(schemas.ListByModule("test.leakycomponent").empty());
			const std::vector<std::string> unloadLines = LogSince(unloadMark);
			CHECK(LogContains(unloadLines,
				"component 'test.leakycomponent.Shield' was not unregistered by the plugin; force-removed"));

			CHECK(manager.Load("test.leakycomponent", context, &error) == PluginManager::Status::Ok);
			CHECK(schemas.Find("test.leakycomponent.Shield") != nullptr);

		}
		CHECK(schemas.ListByModule("test.component").empty());
		CHECK(schemas.ListByModule("test.leakycomponent").empty());
		CHECK(schemas.Find("test.component.Health") == nullptr);
		CHECK(schemas.Find("test.leakycomponent.Shield") == nullptr);
	}

	//
	class CoreLogMute
	{
	public:
		CoreLogMute()
		{
			if (const std::shared_ptr<spdlog::logger>& logger = World::Log::GetCoreLogger())
			{
				m_Logger = logger;
				m_Level = logger->level();
				logger->set_level(spdlog::level::off);
			}
		}
		~CoreLogMute()
		{
			if (m_Logger)
				m_Logger->set_level(m_Level);
		}
		CoreLogMute(const CoreLogMute&) = delete;
		CoreLogMute& operator=(const CoreLogMute&) = delete;

	private:
		std::shared_ptr<spdlog::logger> m_Logger;
		spdlog::level::level_enum m_Level = spdlog::level::trace;
	};

	void CaseComponentStorageBridge()
	{
		const CoreLogMute mute;
		const fs::path root = FreshRoot("component-storage");
		ManifestFields storage;
		storage.Id = "test.storage";
		WritePlugin(root / "engine", "test.storage", "WePluginTestComponentStorage", BuildYaml(storage));

		WorldContext context;
		Schema::SchemaRegistry& schemas = context.Schemas();
		PluginManager manager;
		CHECK(manager.Discover(root / "engine", root / "project"));
		std::string error;
		CHECK(manager.LoadAll(context, &error) == PluginManager::Status::Ok);
		CHECK(manager.LoadedCount() == 1);
		CHECK(schemas.ListByModule("test.storage").size() == 3);

		const Schema::TypeSchema* health = schemas.Find("test.storage.Health");
		CHECK(health != nullptr);
		CHECK(health->Category == Schema::TypeCategory::Component);
		CHECK(health->Size == sizeof(WePluginComponentFixture::HealthFixture));
		CHECK(health->Storage != nullptr);
		CHECK(health->Storage->Add != nullptr && health->Storage->Copy != nullptr
			&& health->Storage->CopyAll != nullptr);
		CHECK((health->Storage->ComponentId & 0x80000000u) != 0);
		CHECK(schemas.FindByComponentId(health->Storage->ComponentId) == health);
		const Schema::TypeSchema* shield = schemas.Find("test.storage.Shield");
		CHECK(shield != nullptr && shield->Storage != nullptr);
		CHECK(shield->Size == sizeof(WePluginComponentFixture::ShieldFixture));
		CHECK(shield->Storage->ComponentId != health->Storage->ComponentId);
		const uint32_t healthId = health->Storage->ComponentId;

		const Schema::TypeSchema* legacySchema = schemas.Find("test.storage.Legacy");
		CHECK(legacySchema != nullptr);
		CHECK(legacySchema->Storage == nullptr);
		CHECK(legacySchema->Size == 0);
		CHECK(schemas.ListByModule("test.storage").size() == 3);

		World::Ref<World::Scene> scene = World::CreateRef<World::Scene>(context);
		World::Entity entity = World::Entity::CreateEntity(scene.get(), "Storage Probe");
		CHECK(!entity.HasComponent(healthId));
		entity.AddComponent(healthId);
		CHECK(entity.HasComponent(healthId));
		void* instance = entity.GetComponent(healthId);
		CHECK(instance != nullptr);
		const auto fieldValue = [&](uint32_t index)
		{
			return health->Fields[index].Get(instance);
		};
		CHECK(std::get<bool>(fieldValue(0)) == false);
		CHECK(std::get<int32_t>(fieldValue(1)) == 0);
		CHECK(std::get<float>(fieldValue(2)) == 0.0f);
		CHECK(std::get<uint8_t>(fieldValue(4)) == 0);

		WePluginComponentFixture::HealthFixture expected;
		expected.Enabled = true;
		expected.Charges = 7;
		expected.Health = 42.5f;
		expected.Offset = { 1.0f, 2.0f, 3.0f };
		expected.Tier = 1;
		health->Fields[0].Set(instance, Schema::Value(expected.Enabled));
		health->Fields[1].Set(instance, Schema::Value(expected.Charges));
		health->Fields[2].Set(instance, Schema::Value(expected.Health));
		health->Fields[3].Set(instance, Schema::Value(glm::vec3(1.0f, 2.0f, 3.0f)));
		health->Fields[4].Set(instance, Schema::Value(expected.Tier));
		CHECK(std::get<bool>(fieldValue(0)) == true);
		CHECK(std::get<int32_t>(fieldValue(1)) == 7);
		CHECK(std::get<float>(fieldValue(2)) == 42.5f);
		CHECK(std::get<glm::vec3>(fieldValue(3)) == glm::vec3(1.0f, 2.0f, 3.0f));
		CHECK(std::get<uint8_t>(fieldValue(4)) == 1);
		WePluginComponentFixture::HealthFixture raw;
		std::memcpy(&raw, instance, sizeof(raw));
		CHECK(raw.Enabled == true && raw.Charges == 7 && raw.Health == 42.5f && raw.Tier == 1);
		CHECK(raw.Offset.X == 1.0f && raw.Offset.Y == 2.0f && raw.Offset.Z == 3.0f);

		const fs::path scenePath = fs::temp_directory_path() / "worldengine-plugin-storage-test.wd";
		{
			World::SceneSerializer writer(scene);
			CHECK(writer.Serialize(scenePath.string()));
		}
		World::Ref<World::Scene> loaded = World::CreateRef<World::Scene>(context);
		{
			World::SceneSerializer reader(loaded);
			CHECK(reader.Deserialize(scenePath.string()));
			CHECK(reader.GetLastError().empty());
		}
		void* loadedInstance = nullptr;
		{
			const entt::registry& loadedRegistry = static_cast<const World::Scene&>(*loaded).GetRegistry();
			const auto* storage = loadedRegistry.storage(healthId);
			CHECK(storage != nullptr && storage->size() == 1);
			for (const entt::entity handle : loadedRegistry.view<World::UUIDComponent>())
				if (storage->contains(handle))
					loadedInstance = const_cast<void*>(storage->value(handle));
		}
		CHECK(loadedInstance != nullptr);
		CHECK(std::get<bool>(health->Fields[0].Get(loadedInstance)) == true);
		CHECK(std::get<int32_t>(health->Fields[1].Get(loadedInstance)) == 7);
		CHECK(std::get<float>(health->Fields[2].Get(loadedInstance)) == 42.5f);
		CHECK(std::get<glm::vec3>(health->Fields[3].Get(loadedInstance)) == glm::vec3(1.0f, 2.0f, 3.0f));
		CHECK(std::get<uint8_t>(health->Fields[4].Get(loadedInstance)) == 1);

		scene->DuplicateEntity(entity);                 // Storage->Copy
		World::Ref<World::Scene> cloned = World::CreateRef<World::Scene>(context);
		World::Scene::CopyScene(scene, cloned);         // Storage->CopyAll
		CHECK(World::Scene::CountLiveComponentInstances(healthId, &context) == 5);
		std::size_t copied = 0;
		{
			const entt::registry& sceneRegistry = static_cast<const World::Scene&>(*scene).GetRegistry();
			const auto* storage = sceneRegistry.storage(healthId);
			for (const entt::entity handle : sceneRegistry.view<World::UUIDComponent>())
			{
				if (!storage || !storage->contains(handle))
					continue;
				++copied;
				CHECK(std::get<float>(health->Fields[2].Get(storage->value(handle))) == 42.5f);
			}
		}
		CHECK(copied == 2);
		{
			const entt::registry& cloneRegistry = static_cast<const World::Scene&>(*cloned).GetRegistry();
			const auto* storage = cloneRegistry.storage(healthId);
			CHECK(storage != nullptr && storage->size() == 2);
		}

		CHECK(manager.Unload("test.storage", context, &error) == PluginManager::Status::HasLiveInstances);
		CHECK(error.find("live component instances") != std::string::npos);
		CHECK(error.find("test.storage.Health") != std::string::npos);
		CHECK(schemas.Find("test.storage.Health") != nullptr);
		CHECK(schemas.Find("test.storage.Shield") != nullptr);
		CHECK(manager.LoadedCount() == 1);

		entity.RemoveComponent(healthId);
		CHECK(!entity.HasComponent(healthId));
		CHECK(schemas.Find("test.storage.Health") != nullptr);
		CHECK(World::Scene::CountLiveComponentInstances(healthId, &context) == 4);

		cloned.reset();
		loaded.reset();
		{
			const entt::registry& sceneRegistry = static_cast<const World::Scene&>(*scene).GetRegistry();
			const auto* storage = sceneRegistry.storage(healthId);
			std::vector<entt::entity> withHealth;
			for (const entt::entity handle : sceneRegistry.view<World::UUIDComponent>())
				if (storage && storage->contains(handle))
					withHealth.push_back(handle);
			CHECK(withHealth.size() == 1);
			for (const entt::entity handle : withHealth)
				World::Entity::DestroyEntity(scene.get(), World::Entity(scene.get(), handle));
		}
		CHECK(World::Scene::CountLiveComponentInstances(healthId, &context) == 0);

		const auto unregisterFn = reinterpret_cast<bool (*)(const char*)>(
			manager.LookupExport("test.storage", "storage.unregister", 1));
		const auto registerFn = reinterpret_cast<bool (*)()>(
			manager.LookupExport("test.storage", "storage.register-health", 1));
		CHECK(unregisterFn != nullptr && registerFn != nullptr);
		CHECK(unregisterFn("test.storage.Health"));
		CHECK(schemas.Find("test.storage.Health") == nullptr);
		CHECK(schemas.ListByModule("test.storage").size() == 2);   // Shield + schema-only Legacy
		CHECK(registerFn());
		const Schema::TypeSchema* reloaded = schemas.Find("test.storage.Health");
		CHECK(reloaded != nullptr && reloaded->Storage != nullptr);
		CHECK(reloaded->Storage->ComponentId == healthId);
		World::Entity probe = World::Entity::CreateEntity(scene.get(), "Second Probe");
		probe.AddComponent(reloaded->Storage->ComponentId);
		CHECK(probe.HasComponent(reloaded->Storage->ComponentId));
		reloaded->Fields[2].Set(probe.GetComponent(reloaded->Storage->ComponentId), Schema::Value(1.5f));
		CHECK(std::get<float>(reloaded->Fields[2].Get(probe.GetComponent(reloaded->Storage->ComponentId)))
			== 1.5f);

		CHECK(unregisterFn("test.storage.Shield"));
		CHECK(schemas.Find("test.storage.Shield") == nullptr);
		const Schema::TypeSchema* remaining = schemas.Find("test.storage.Health");
		CHECK(remaining != nullptr && remaining->Storage != nullptr);
		CHECK(remaining->Storage->ComponentId == healthId);
		CHECK(schemas.ListByModule("test.storage").size() == 2);   // Health + schema-only Legacy
		remaining->Fields[2].Set(probe.GetComponent(remaining->Storage->ComponentId),
			Schema::Value(2.5f));
		CHECK(std::get<float>(remaining->Fields[2].Get(
			probe.GetComponent(remaining->Storage->ComponentId))) == 2.5f);

		World::Entity::DestroyEntity(scene.get(), probe);
		CHECK(World::Scene::CountLiveComponentInstances(healthId, &context) == 0);
		CHECK(manager.Unload("test.storage", context, &error) == PluginManager::Status::Ok);
		CHECK(schemas.Find("test.storage.Health") == nullptr);
		CHECK(schemas.Find("test.storage.Legacy") == nullptr);
		CHECK(schemas.ListByModule("test.storage").empty());
		CHECK(manager.LoadedCount() == 0);
		scene.reset();

		World::Ref<World::Scene> missing = World::CreateRef<World::Scene>(context);
		{
			World::SceneSerializer reader(missing);
			CHECK(reader.Deserialize(scenePath.string()));
		}
		const fs::path missingPath = fs::temp_directory_path() / "worldengine-plugin-storage-unknown.wd";
		{
			World::SceneSerializer writer(missing);
			CHECK(writer.Serialize(missingPath.string()));
		}
		CHECK(ReadFileText(missingPath).find("test.storage.Health") != std::string::npos);
		fs::remove(missingPath);
		missing.reset();
		fs::remove(scenePath);
	}

	//
	class TestEditorHost final : public PluginEditorHost
	{
	public:
		bool RegisterEditorCommand(const std::string& pluginId, const WeEditorCommandDesc& desc,
			WeEditorCommandCallback callback, void* userData) override
		{
			const std::string name = "plugin.command." + pluginId + "." + (desc.Id ? desc.Id : "");
			if (Commands.count(name) > 0)
				return false;
			Commands.emplace(name, TestCommand { pluginId, desc.Id ? desc.Id : "", callback, userData });
			return true;
		}
		bool UnregisterEditorCommand(const std::string& pluginId, const std::string& id) override
		{
			Commands.erase("plugin.command." + pluginId + "." + id);
			return true;
		}
		bool RegisterEditorPanel(const std::string& pluginId, const WeEditorPanelDesc& desc,
			PluginEditorPanelRenderFn render, void* userData) override
		{
			const std::string id = "plugin.panel." + pluginId + "." + (desc.Id ? desc.Id : "");
			if (Panels.count(id) > 0)
				return false;
			Panels.emplace(id, TestPanel { pluginId, desc.Id ? desc.Id : "", desc.Title ? desc.Title : "", render, userData });
			return true;
		}
		bool UnregisterEditorPanel(const std::string& pluginId, const std::string& id) override
		{
			Panels.erase("plugin.panel." + pluginId + "." + id);
			return true;
		}
		int RenderEditorPanelSurface(const PluginEditorPanel& panel, WeEditorPanelDrawFn draw,
			void* userData) override
		{
			if (!draw)
				return -1;
			WeEditorUiApi ui;
			ui.PluginId = panel.PluginId.c_str();
			ui.UserData = this;
			ui.Label = &TestEditorHost::UiLabel;
			ui.Separator = &TestEditorHost::UiSeparator;
			ui.Checkbox = &TestEditorHost::UiCheckbox;
			ui.Button = &TestEditorHost::UiButton;
			ui.InvokeCommand = &TestEditorHost::UiInvokeCommand;
			RenderedPanels.push_back(panel.DisplayId);
			return (draw)(userData, &ui, this);
		}

		struct TestCommand
		{
			std::string PluginId;
			std::string Id;
			WeEditorCommandCallback Callback = nullptr;
			void* UserData = nullptr;
		};
		struct TestPanel
		{
			std::string PluginId;
			std::string Id;
			std::string Title;
			PluginEditorPanelRenderFn Render = nullptr;
			void* UserData = nullptr;
		};

		std::map<std::string, TestCommand> Commands;
		std::map<std::string, TestPanel> Panels;
		std::vector<std::string> RenderedPanels;

	private:
		static void UiLabel(void*, const char*) {}
		static void UiSeparator(void*) {}
		static bool UiCheckbox(void*, const char*, const char*, bool*) { return false; }
		static bool UiButton(void*, const char*, const char*) { return false; }
		static bool UiInvokeCommand(void*, const char*) { return false; }
	};

	void CaseEditorExtensionRegistration()
	{
		const fs::path root = FreshRoot("editor-ui");
		constexpr auto nativeButton = "test.editorui.Accent";
		const auto layout = root / "native.wui";
		const auto paintNative = [&](const UI::UiDocument& doc) {
			UI::UiScreen screen;
			std::string error;
			CHECK(screen.Build(doc, &error));
			UI::UiSurface surface;
			surface.PhysicalSize = doc.Design.Resolution;
			CHECK(screen.Layout(UI::ComputeUiViewport(doc.Design, doc.SafeArea, surface)));
			Wui::WuiContext ui;
			Wui::WuiInputState input;
			input.ViewportSize = surface.PhysicalSize;
			ui.BeginFrame(input);
			const auto result = UI::UiPainter::Paint(ui, screen);
			CHECK(result.Ok());
			const auto box = screen.RectOf("showcase_activate");
			CHECK(std::count_if(ui.Commands().begin(), ui.Commands().end(), [&](const auto& cmd) {
				return cmd.Kind == Wui::WuiDrawKind::Rect && cmd.Color.R == 0.12f && cmd.Color.G == 0.46f &&
					cmd.Color.B == 0.81f && cmd.Rect.X == box.X && cmd.Rect.W == box.W * 0.125f;
			}) == 1);
			ui.EndFrame();
		};
		ManifestFields fields;
		fields.Id = "test.editorui";
		WritePlugin(root / "engine", "test.editorui", "WePluginTestEditorUi", BuildYaml(fields));

		WorldContext context;
		std::string error;
		TestEditorHost host;
		{
			PluginManager manager;
			{
				const size_t mark = LogMark();
				CHECK(manager.Discover(root / "engine", root / "project"));
				CHECK(manager.Load("test.editorui", context, &error) == PluginManager::Status::Rejected);
				CHECK(LogContains(LogSince(mark), "no editor host is wired"));
				CHECK(manager.EditorCommands().empty());
				CHECK(manager.EditorPanels().empty());
			}

			manager.SetEditorHost(&host);
			const size_t mark = LogMark();
			CHECK(manager.Load("test.editorui", context, &error) == PluginManager::Status::Ok);
			CHECK(manager.LoadedCount() == 1);
			CHECK(UI::UiNodeRegistry::Find(nativeButton) && UI::UiNodeRegistry::Find(nativeButton)->Interactive);
			UI::UiDocument doc;
			CHECK(UI::UiDocumentIO::LoadFile("templates/project-example/assets/ui/showcase_actions.wui", doc, &error));
			CHECK(doc.Nodes.size() == 1);
			doc.Nodes.front().Type = nativeButton;
			CHECK(UI::UiDocumentIO::SaveFile(layout, doc, &error));
			paintNative(doc);

			const std::vector<std::string> lines = LogSince(mark);
			CHECK(LogContains(lines, "editor-size-rejected"));
			CHECK(LogContains(lines, "editor-empty-rejected"));
			CHECK(LogContains(lines, "editor-nocallback-rejected"));
			CHECK(LogContains(lines, "editor-command-duplicate-rejected"));
			CHECK(LogContains(lines, "editor-panel-duplicate-rejected"));
			CHECK(LogContains(lines, "[plugin] test.editorui: registered editor command 'test.editorui.ping'"));
			CHECK(LogContains(lines, "[plugin] test.editorui: registered editor panel 'test.editorui.panel'"));

			const std::vector<PluginEditorCommand> commands = manager.EditorCommands();
			CHECK(commands.size() == 2);
			CHECK(commands[0].PluginId == "test.editorui");
			CHECK(commands[0].Id == "test.editorui.ping");
			CHECK(commands[0].Label == "Editor UI Test Ping");
			CHECK(commands[0].CommandName == "plugin.command.test.editorui.test.editorui.ping");
			CHECK(commands[0].InvokeCount == 0);
			const std::vector<PluginEditorPanel> panels = manager.EditorPanels();
			CHECK(panels.size() == 1);
			CHECK(panels[0].DisplayId == "plugin.panel.test.editorui.test.editorui.panel");
			CHECK(panels[0].Title == "Editor UI Test Panel");
			CHECK(host.Commands.size() == 2);
			CHECK(host.Panels.size() == 1);

			const size_t invokeMark = LogMark();
			CHECK(manager.InvokeEditorCommand("plugin.command.test.editorui.test.editorui.ping"));
			CHECK(manager.InvokeEditorCommand("test.editorui.ping"));
			const std::vector<std::string> invokeLines = LogSince(invokeMark);
			CHECK(LogContains(invokeLines, "plugin command invoked count=1"));
			CHECK(LogContains(invokeLines, "plugin command invoked count=2"));
			CHECK(LogContains(invokeLines,
				"[plugin] test.editorui: editor command 'test.editorui.ping' invoked (count=2)"));
			CHECK(manager.InvokeEditorCommand("no.such.command") == false);
			const std::vector<PluginEditorCommand> afterInvoke = manager.EditorCommands();
			CHECK(afterInvoke.size() == 2);
			CHECK(afterInvoke[0].InvokeCount == 2);

			CHECK(manager.RenderEditorPanel("plugin.panel.test.editorui.test.editorui.panel") == 0);
			CHECK(host.RenderedPanels.size() == 1);
			CHECK(manager.RenderEditorPanel("plugin.panel.test.editorui.nope") != 0);

			const auto unregisterFn = reinterpret_cast<bool (*)(const char*)>(
				manager.LookupExport("test.editorui", "editorui.unregister", 1));
			CHECK(unregisterFn != nullptr);
			CHECK(unregisterFn("test.editorui.ping"));
			CHECK(host.Commands.count("plugin.command.test.editorui.test.editorui.ping") == 0);
			CHECK(manager.EditorCommands().size() == 1);
			CHECK(unregisterFn("panel:test.editorui.panel"));
			CHECK(host.Panels.empty());
			CHECK(manager.EditorPanels().empty());

			const size_t unloadMark = LogMark();
			CHECK(manager.Unload("test.editorui", context, &error) == PluginManager::Status::Ok);
			CHECK(!UI::UiNodeRegistry::Find(nativeButton));
			CHECK(UI::UiNodeRegistry::Find("Button") && UI::UiNodeRegistry::Find("Button")->Type == "Button");
			UI::UiDocument offline;
			CHECK(UI::UiDocumentIO::LoadFile(layout, offline, &error));
			CHECK(UI::UiDocumentIO::Serialize(offline) == UI::UiDocumentIO::Serialize(doc));
			CHECK(manager.EditorCommands().empty());
			CHECK(manager.EditorPanels().empty());
			CHECK(host.Commands.empty());
			CHECK(host.Panels.empty());
			const std::vector<std::string> unloadLines = LogSince(unloadMark);
			CHECK(LogContains(unloadLines, "editor-unregistered idempotent"));

			CHECK(manager.Load("test.editorui", context, &error) == PluginManager::Status::Ok);
			paintNative(offline);
			CHECK(manager.EditorCommands().size() == 2);
			CHECK(manager.EditorPanels().size() == 1);
			manager.UnloadAll(context);
			CHECK(!UI::UiNodeRegistry::Find(nativeButton));
			manager.SetEditorHost(nullptr);
			CHECK(manager.EditorCommands().empty());
			CHECK(manager.EditorPanels().empty());
		}
		CHECK(host.Commands.empty());
		CHECK(host.Panels.empty());
	}

	void CaseLeakedEditorExtensionSweep()
	{
		const fs::path root = FreshRoot("leaky-editor-ui");
		ManifestFields leaky;
		leaky.Id = "test.leakyeditorui";
		WritePlugin(root / "engine", "test.leakyeditorui", "WePluginTestLeakyEditorUi", BuildYaml(leaky));
		ManifestFields throwing;
		throwing.Id = "test.throwingeditorui";
		WritePlugin(root / "engine", "test.throwingeditorui", "WePluginTestThrowEditorUi",
			BuildYaml(throwing));

		WorldContext context;
		PluginManager manager;
		TestEditorHost host;
		manager.SetEditorHost(&host);
		std::string error;
		CHECK(manager.Discover(root / "engine", root / "project"));

		const size_t throwMark = LogMark();
		CHECK(manager.Load("test.throwingeditorui", context, &error) == PluginManager::Status::Rejected);
		CHECK(error.find("exception") != std::string::npos);
		CHECK(host.Commands.empty());
		CHECK(host.Panels.empty());
		CHECK(manager.EditorCommands().empty());
		CHECK(manager.EditorPanels().empty());
		const std::vector<std::string> throwLines = LogSince(throwMark);
		CHECK(LogContains(throwLines, "registered then throwing"));
		CHECK(LogContains(throwLines, "unregister-after-editor-throw"));
		CHECK(LogContains(throwLines,
			"editor command 'test.throwingeditorui.ping' was not unregistered by the plugin; force-removed"));
		CHECK(LogContains(throwLines,
			"editor panel 'test.throwingeditorui.panel' was not unregistered by the plugin; force-removed"));

		CHECK(manager.Load("test.leakyeditorui", context, &error) == PluginManager::Status::Ok);
		CHECK(manager.EditorCommands().size() == 1);
		CHECK(manager.EditorPanels().size() == 1);
		const size_t unloadMark = LogMark();
		CHECK(manager.Unload("test.leakyeditorui", context, &error) == PluginManager::Status::Ok);
		const std::vector<std::string> unloadLines = LogSince(unloadMark);
		CHECK(LogContains(unloadLines,
			"editor command 'test.leakyeditorui.ping' was not unregistered by the plugin; force-removed"));
		CHECK(LogContains(unloadLines,
			"editor panel 'test.leakyeditorui.panel' was not unregistered by the plugin; force-removed"));
		CHECK(manager.EditorCommands().empty());
		CHECK(manager.EditorPanels().empty());
		CHECK(host.Commands.empty());
		CHECK(host.Panels.empty());

		{
			TestEditorHost scopedHost;
			PluginManager scoped;
			scoped.SetEditorHost(&scopedHost);
			CHECK(scoped.Discover(root / "engine", root / "project"));
			CHECK(scoped.Load("test.leakyeditorui", context, &error) == PluginManager::Status::Ok);
			CHECK(scoped.EditorCommands().size() == 1);
			CHECK(scoped.EditorPanels().size() == 1);
		}
		CHECK(host.Commands.empty());
		CHECK(host.Panels.empty());
	}

	//
	void CaseScriptLibraryRegistration()
	{
		using World::ScriptServiceBinding;
		const fs::path root = FreshRoot("script-library");
		ManifestFields lib;
		lib.Id = "test.scriptlib";
		WritePlugin(root / "engine", "zzz-scriptlib", "WePluginTestScriptLib", BuildYaml(lib));
		ManifestFields two;
		two.Id = "test.scripttwo";
		WritePlugin(root / "engine", "aaa-scripttwo", "WePluginTestScriptTwo", BuildYaml(two));

		WorldContext context;
		PluginManager manager;
		const size_t mark = LogMark();
		CHECK(manager.Discover(root / "engine", root / "project"));
		std::string error;
		CHECK(manager.LoadAll(context, &error) == PluginManager::Status::Ok);
		CHECK(manager.LoadOrder() == (std::vector<std::string>{ "test.scripttwo", "test.scriptlib" }));

		const std::vector<std::string> lines = LogSince(mark);
		CHECK(LogContains(lines, "scriptlib-size-rejected"));
		CHECK(LogContains(lines, "scriptlib-abi-rejected"));
		CHECK(LogContains(lines, "scriptlib-empty-rejected"));
		CHECK(LogContains(lines, "scriptlib-nonamespace-rejected"));
		CHECK(LogContains(lines, "scriptlib-badsig-rejected"));
		CHECK(LogContains(lines, "scriptlib-nocallback-rejected"));
		CHECK(LogContains(lines, "scriptlib-duplicate-rejected"));
		CHECK(LogContains(lines, "[plugin] test.scriptlib: registered script function 'hello.ping'"));
		CHECK(LogContains(lines, "[plugin] test.scriptlib: registered script function 'hello.echo'"));
		CHECK(LogContains(lines, "[plugin] test.scriptlib: registered script function 'hello.boom'"));
		CHECK(LogContains(lines, "[plugin] test.scripttwo: registered script function 'hello.two'"));
		CHECK(LogContains(lines, "[plugin] test.scripttwo: registered script function 'zeta.mul'"));

		CHECK(World::PluginScriptLibrary::Count() == 5);
		CHECK(World::PluginScriptLibrary::OwnerOf("hello.ping") == "test.scriptlib");
		CHECK(World::PluginScriptLibrary::OwnerOf("hello.two") == "test.scripttwo");
		CHECK(manager.ScriptFunctions().size() == 5);
		PluginManager::PluginScriptFunction info;
		CHECK(manager.FindScriptFunction("test.scriptlib", "hello.ping", &info));
		CHECK(info.Namespace == "hello" && info.Member == "ping");
		CHECK(info.Signature == "(left: number, right: number): number");
		CHECK(!info.Doc.empty());
		CHECK(!manager.FindScriptFunction("test.scriptlib", "hello.two", &info));
		const std::vector<World::PluginScriptFunctionInfo> snapshot = World::PluginScriptLibrary::Snapshot();
		CHECK(snapshot.size() == 5);
		CHECK(snapshot.front().PluginId == "test.scriptlib");
		CHECK(snapshot.front().Name == "hello.boom");

		std::vector<World::LuaTypeReflection> types;
		const std::vector<const Schema::TypeSchema*> noComponents;
		const std::vector<const ScriptServiceBinding*> noServices;
		std::string first;
		std::string second;
		CHECK(World::LuaStubGenerator::Render(types, noComponents, noServices, noServices,
			World::PluginScriptLibrary::StubTables(), first, error));
		CHECK(World::LuaStubGenerator::Render(types, noComponents, noServices, noServices,
			World::PluginScriptLibrary::StubTables(), second, error));
		CHECK(first == second);
		CHECK(first.find("---@class hello") != std::string::npos);
		CHECK(first.find("---@class zeta") != std::string::npos);
		CHECK(first.find("function hello.ping(left, right) end") != std::string::npos);
		CHECK(first.find("---@param left number") != std::string::npos);
		CHECK(first.find("---@return number") != std::string::npos);
		CHECK(first.find("function hello.two() end") != std::string::npos);
		CHECK(first.find("function zeta.mul(left, right) end") != std::string::npos);
		CHECK(first.find("function hello.boom") < first.find("function hello.echo"));
		CHECK(first.find("function hello.echo") < first.find("function hello.ping"));
		CHECK(first.find("function hello.ping") < first.find("function hello.two"));
		CHECK(first.find("function hello.two") < first.find("function zeta.mul"));

		World::ScriptEngine::Init();
		CHECK(World::ScriptEngine::IsInitialized());
		auto runLua = [](const std::string& source, const char* chunk)
		{
			std::string luaError;
			if (!World::ScriptEngine::GetState().RunString(source, chunk, &luaError))
				throw std::runtime_error(std::string(chunk) + ": " + luaError);
		};
		auto readNumber = [](const char* name)
		{
			double value = 0.0;
			CHECK(World::ScriptEngine::GetState().GetGlobal(name).AsNumber(&value));
			return value;
		};
		auto readBool = [](const char* name)
		{
			bool value = false;
			CHECK(World::ScriptEngine::GetState().GetGlobal(name).AsBool(&value));
			return value;
		};
		runLua(
			"plugin_ping = hello.ping(2, 3)\n"
			"plugin_echo = hello.echo(\"hi\")\n"
			"plugin_two = hello.two()\n"
			"plugin_mul = zeta.mul(6, 7)\n"
			"local ok, err = pcall(hello.boom)\n"
			"plugin_boom_ok = ok\n"
			"plugin_boom_error = err\n",
			"plugin-script-test");
		CHECK(readNumber("plugin_ping") == 5.0);
		std::string echoed;
		CHECK(World::ScriptEngine::GetState().GetGlobal("plugin_echo").AsString(&echoed));
		CHECK(echoed == "hi!");
		CHECK(readNumber("plugin_two") == 2.0);
		CHECK(readNumber("plugin_mul") == 42.0);
		CHECK(readBool("plugin_boom_ok") == false);
		std::string boomError;
		CHECK(World::ScriptEngine::GetState().GetGlobal("plugin_boom_error").AsString(&boomError));
		CHECK(boomError.find("boom from the script library plugin") != std::string::npos);

		const size_t unloadTwoMark = LogMark();
		CHECK(manager.Unload("test.scripttwo", context, &error) == PluginManager::Status::Ok);
		const std::vector<std::string> unloadTwoLines = LogSince(unloadTwoMark);
		CHECK(LogContains(unloadTwoLines, "scripttwo-leaves-its-functions-registered (contract violation test)"));
		CHECK(LogContains(unloadTwoLines,
			"script function 'hello.two' was not unregistered by the plugin; force-removed"));
		CHECK(LogContains(unloadTwoLines,
			"script function 'zeta.mul' was not unregistered by the plugin; force-removed"));
		CHECK(World::PluginScriptLibrary::Count() == 3);
		runLua(
			"plugin_ping_after = hello.ping(1, 1)\n"
			"plugin_two_gone = (hello.two == nil)\n"
			"plugin_zeta_gone = (zeta == nil)\n",
			"plugin-script-unload");
		CHECK(readNumber("plugin_ping_after") == 2.0);
		CHECK(readBool("plugin_two_gone"));
		CHECK(readBool("plugin_zeta_gone"));

		CHECK(manager.Load("test.scripttwo", context, &error) == PluginManager::Status::Ok);
		CHECK(manager.FindScriptFunction("test.scripttwo", "hello.two", &info));
		runLua(
			"plugin_two_reloaded = hello.two()\n"
			"plugin_mul_reloaded = zeta.mul(2, 5)\n",
			"plugin-script-reload");
		CHECK(readNumber("plugin_two_reloaded") == 2.0);
		CHECK(readNumber("plugin_mul_reloaded") == 10.0);

		const auto unregisterForeign = reinterpret_cast<bool (*)()>(
			manager.LookupExport("test.scripttwo", "scripttwo.unregister-foreign", 1));
		CHECK(unregisterForeign != nullptr);
		const size_t crossMark = LogMark();
		CHECK(unregisterForeign());
		CHECK(LogContains(LogSince(crossMark), "scripttwo-cross-owner-rejected"));
		CHECK(LogContains(LogSince(crossMark),
			"[plugin] test.scripttwo: script function 'hello.ping' is not owned by this plugin; unregister ignored"));
		CHECK(World::PluginScriptLibrary::OwnerOf("hello.ping") == "test.scriptlib");

		const auto unregisterEcho = reinterpret_cast<bool (*)(const char*)>(
			manager.LookupExport("test.scriptlib", "scriptlib.unregister", 1));
		CHECK(unregisterEcho != nullptr);
		const size_t echoMark = LogMark();
		CHECK(unregisterEcho("hello.echo"));
		CHECK(LogContains(LogSince(echoMark), "scriptlib.unregister hello.echo -> idempotent-ok"));
		CHECK(!manager.FindScriptFunction("test.scriptlib", "hello.echo", &info));
		runLua("plugin_echo_gone = (hello.echo == nil)\n", "plugin-script-unregister");
		CHECK(readBool("plugin_echo_gone"));

		CHECK(manager.Unload("test.scripttwo", context, &error) == PluginManager::Status::Ok);
		const size_t unloadLibMark = LogMark();
		CHECK(manager.Unload("test.scriptlib", context, &error) == PluginManager::Status::Ok);
		const std::vector<std::string> unloadLibLines = LogSince(unloadLibMark);
		CHECK(LogContains(unloadLibLines, "scriptlib-unregistered idempotent"));
		CHECK(!LogContains(unloadLibLines, "was not unregistered by the plugin"));
		CHECK(World::PluginScriptLibrary::Count() == 0);
		CHECK(manager.ScriptFunctions().empty());
		runLua(
			"plugin_hello_gone = (hello == nil)\n"
			"plugin_zeta_gone_final = (zeta == nil)\n",
			"plugin-script-final");
		CHECK(readBool("plugin_hello_gone"));
		CHECK(readBool("plugin_zeta_gone_final"));

		CHECK(World::PluginScriptLibrary::StubTables().empty());
		std::string withoutTables;
		std::string withEmptyTables;
		CHECK(World::LuaStubGenerator::Render(types, noComponents, noServices, noServices, withoutTables, error));
		CHECK(World::LuaStubGenerator::Render(types, noComponents, noServices, noServices,
			World::PluginScriptLibrary::StubTables(), withEmptyTables, error));
		CHECK(withoutTables == withEmptyTables);

		World::ScriptEngine::Shutdown();
		CHECK(!World::ScriptEngine::IsInitialized());
	}

	void CaseLeakedScriptFunctionSweep()
	{
		const fs::path root = FreshRoot("leaky-script-library");
		ManifestFields throwing;
		throwing.Id = "test.throwscript";
		WritePlugin(root / "engine", "test.throwscript", "WePluginTestThrowScriptLib", BuildYaml(throwing));
		ManifestFields leaky;
		leaky.Id = "test.scripttwo";
		WritePlugin(root / "engine", "aaa-scripttwo", "WePluginTestScriptTwo", BuildYaml(leaky));

		WorldContext context;
		{
			PluginManager manager;
			CHECK(manager.Discover(root / "engine", root / "project"));
			std::string error;
			const size_t throwMark = LogMark();
			CHECK(manager.Load("test.throwscript", context, &error) == PluginManager::Status::Rejected);
			CHECK(error.find("exception") != std::string::npos);
			const std::vector<std::string> throwLines = LogSince(throwMark);
			CHECK(LogContains(throwLines, "throw-scriptlib-registered"));
			CHECK(LogContains(throwLines, "unregister-after-script-throw"));
			CHECK(LogContains(throwLines,
				"script function 'throwlib.ping' was not unregistered by the plugin; force-removed"));
			CHECK(World::PluginScriptLibrary::Count() == 0);
			CHECK(manager.ScriptFunctions().empty());
		}
		CHECK(World::PluginScriptLibrary::Count() == 0);

		{
			PluginManager scoped;
			CHECK(scoped.Discover(root / "engine", root / "project"));
			std::string error;
			CHECK(scoped.Load("test.scripttwo", context, &error) == PluginManager::Status::Ok);
			CHECK(scoped.ScriptFunctions().size() == 2);
			CHECK(World::PluginScriptLibrary::Count() == 2);
		}
		CHECK(World::PluginScriptLibrary::Count() == 0);
		CHECK(World::PluginScriptLibrary::OwnerOf("hello.two").empty());
		CHECK(World::PluginScriptLibrary::OwnerOf("zeta.mul").empty());

		{
			PluginManager manager;
			CHECK(manager.Discover(root / "engine", root / "project"));
			std::string error;
			CHECK(manager.Load("test.scripttwo", context, &error) == PluginManager::Status::Ok);
			const size_t unloadMark = LogMark();
			CHECK(manager.Unload("test.scripttwo", context, &error) == PluginManager::Status::Ok);
			CHECK(LogContains(LogSince(unloadMark),
				"script function 'hello.two' was not unregistered by the plugin; force-removed"));
			CHECK(manager.Load("test.scripttwo", context, &error) == PluginManager::Status::Ok);
			CHECK(manager.ScriptFunctions().size() == 2);
			manager.UnloadAll(context);
			CHECK(World::PluginScriptLibrary::Count() == 0);
		}
	}


	void CasePluginPackagingClosure()
	{
		const fs::path root = FreshRoot("pack-closure");
		ManifestFields alpha;
		alpha.Id = "com.probe.alpha";
		alpha.Depends = { "com.probe.beta" };
		WritePluginManifestOnly(root / "engine", "alpha", BuildYaml(alpha));
		ManifestFields beta;
		beta.Id = "com.probe.beta";
		WritePluginManifestOnly(root / "engine", "beta", BuildYaml(beta));
		ManifestFields gamma;
		gamma.Id = "com.probe.gamma";
		WritePluginManifestOnly(root / "engine", "gamma", BuildYaml(gamma));
		ManifestFields delta;
		delta.Id = "com.probe.delta";
		WritePluginManifestOnly(root / "project", "delta", BuildYaml(delta));
		ManifestFields epsilon;
		epsilon.Id = "com.probe.epsilon";
		epsilon.Ship = "never";
		WritePluginManifestOnly(root / "project", "epsilon", BuildYaml(epsilon));

		World::Plugins::PluginPackRequest request;
		request.EnginePluginsRoot = root / "engine";
		request.ProjectPluginsRoot = root / "project";
		request.ContentRoot = root / "content";
		request.Enabled = { "com.probe.alpha" };
		request.CopyLibraries = false;

		const World::Plugins::PluginPackResult result = World::Plugins::PackagePlugins(request);
		CHECK(result.Ok);
		CHECK(result.Shipped == (std::vector<std::string>{
			"com.probe.beta", "com.probe.alpha", "com.probe.delta" }));
		CHECK(result.Skipped == (std::vector<std::string>{ "com.probe.gamma", "com.probe.epsilon" }));
		CHECK(result.MissingReferences == 0);
		CHECK(result.SummaryLine == "[plugins] shipped=com.probe.beta,com.probe.alpha,com.probe.delta"
			" skipped=com.probe.gamma,com.probe.epsilon missing-references=0");

		request.Enabled = { "com.probe.missing" };
		const World::Plugins::PluginPackResult missing = World::Plugins::PackagePlugins(request);
		CHECK(!missing.Ok);
		CHECK(missing.Error.find("com.probe.missing") != std::string::npos);
		CHECK(missing.MissingReferences == 1);

		request.TolerateMissing = { "com.probe.missing" };
		const World::Plugins::PluginPackResult tolerated = World::Plugins::PackagePlugins(request);
		CHECK(tolerated.Ok);
		CHECK(tolerated.MissingReferences == 1);

		request.Enabled = { "com.probe.alpha" };
		request.TolerateMissing.clear();
		fs::remove_all(root / "engine" / "beta");
		const World::Plugins::PluginPackResult missingDependency = World::Plugins::PackagePlugins(request);
		CHECK(!missingDependency.Ok);
		CHECK(missingDependency.Error.find("com.probe.beta") != std::string::npos);
		request.TolerateMissing = { "com.probe.beta" };
		const World::Plugins::PluginPackResult toleratedDependency = World::Plugins::PackagePlugins(request);
		CHECK(toleratedDependency.Ok);
		CHECK(toleratedDependency.MissingReferences == 1);
	}

	void CasePluginPackagingReferenceGate()
	{
		const fs::path root = FreshRoot("pack-gate");
		ManifestFields blocked;
		blocked.Id = "com.probe.blocked";
		blocked.Contributes = {
			"  components:",
			"    - com.probe.blocked.Health",
			"  asset_types:",
			"    - id: probe.asset",
			"      extensions: [.wprobe]",
			"  importers:",
			"    - id: probe.import",
			"      extensions: [.wprobesrc]",
			"  script_namespaces: [probe]",
		};
		WritePluginManifestOnly(root / "engine", "blocked", BuildYaml(blocked));

		const fs::path content = root / "content";
		fs::create_directories(content / "scenes");
		fs::create_directories(content / "scripts");
		WriteFileText(content / "scenes" / "probe.wd",
			"FormatVersion: 2\nScene: Probe\nEntities:\n  - World.UUID: 1\n"
			"    com.probe.blocked.Health: 3\n");
		WriteFileText(content / "probe.wprobe", "asset\n");
		WriteFileText(content / "probe.wprobesrc", "source\n");
		WriteFileText(content / "scripts" / "probe.luau",
			"-- probe.ping is only mentioned in a comment\nlocal value = probe.ping(1)\n");

		World::Plugins::PluginPackRequest request;
		request.EnginePluginsRoot = root / "engine";
		request.ProjectPluginsRoot = root / "project";
		request.ContentRoot = content;
		request.CopyLibraries = false;

		const World::Plugins::PluginPackResult blockedResult = World::Plugins::PackagePlugins(request);
		CHECK(!blockedResult.Ok);
		CHECK(blockedResult.MissingReferences == 4);
		CHECK(blockedResult.ComponentReferences == 1);
		CHECK(blockedResult.AssetTypeReferences == 1);
		CHECK(blockedResult.ImporterReferences == 1);
		CHECK(blockedResult.ScriptReferences == 1);
		CHECK(blockedResult.RenderHookReferences == 0);
		CHECK(blockedResult.Diagnostics.size() == 4);
		bool sawComponent = false;
		bool sawAssetType = false;
		bool sawImporter = false;
		bool sawScript = false;
		for (const std::string& diagnostic : blockedResult.Diagnostics)
		{
			CHECK(diagnostic.find(" → ") != std::string::npos);
			CHECK(diagnostic.find("enable plugin 'com.probe.blocked'") != std::string::npos);
			if (diagnostic.find("component 'com.probe.blocked.Health'") != std::string::npos)
				sawComponent = true;
			if (diagnostic.find("asset.type '.wprobe'") != std::string::npos)
				sawAssetType = true;
			if (diagnostic.find("asset.importer '.wprobesrc'") != std::string::npos)
				sawImporter = true;
			if (diagnostic.find("script.namespace 'probe'") != std::string::npos)
				sawScript = true;
		}
		CHECK(sawComponent && sawAssetType && sawImporter && sawScript);
		CHECK(blockedResult.Error.find("com.probe.blocked") != std::string::npos);

		request.Enabled = { "com.probe.blocked" };
		const World::Plugins::PluginPackResult enabled = World::Plugins::PackagePlugins(request);
		CHECK(enabled.Ok);
		CHECK(enabled.MissingReferences == 0);
		CHECK(enabled.Shipped == (std::vector<std::string>{ "com.probe.blocked" }));

		request.Enabled.clear();
		request.TolerateMissing = { "com.probe.blocked" };
		const World::Plugins::PluginPackResult tolerated = World::Plugins::PackagePlugins(request);
		CHECK(tolerated.Ok);
		CHECK(tolerated.MissingReferences == 4);

		WriteFileText(content / "scripts" / "probe.luau",
			"-- probe.ping is only mentioned in a comment\n");
		request.TolerateMissing.clear();
		const World::Plugins::PluginPackResult commentOnly = World::Plugins::PackagePlugins(request);
		CHECK(commentOnly.ScriptReferences == 0);
		CHECK(commentOnly.MissingReferences == 3);
	}

	void CasePluginPackagingCopiesAndPackagedLoad()
	{
		const fs::path root = FreshRoot("pack-copy");
		ManifestFields alpha;
		alpha.Id = "test.alpha";
		WritePlugin(root / "engine", "test.alpha", "WePluginTestAlpha", BuildYaml(alpha));
		ManifestFields beta;
		beta.Id = "test.beta";
		beta.Depends = { "test.alpha" };
		WritePlugin(root / "project", "test.beta", "WePluginTestBeta", BuildYaml(beta));

		const fs::path publish = root / "publish";
		World::Plugins::PluginPackRequest request;
		request.EnginePluginsRoot = root / "engine";
		request.ProjectPluginsRoot = root / "project";
		request.ContentRoot = root / "content";
		request.PublishDir = publish;
		request.Enabled = { "test.alpha" };

		const World::Plugins::PluginPackResult result = World::Plugins::PackagePlugins(request);
		CHECK(result.Ok);
		CHECK(result.Shipped == (std::vector<std::string>{ "test.alpha", "test.beta" }));
		CHECK(result.CopiedLibraries == 2);
		const fs::path plugbin = publish / "bin" / "plugins";
		CHECK(fs::is_regular_file(plugbin / ("test.alpha" + std::string(kLibraryExtension))));
		CHECK(fs::is_regular_file(plugbin / ("test.beta" + std::string(kLibraryExtension))));

		WorldContext context;
		{
			PluginManager manager;
			std::string error;
			CHECK(manager.LoadPackaged(plugbin, result.Shipped, context, &error) == PluginManager::Status::Ok);
			CHECK(manager.LoadedCount() == 2);
			CHECK(manager.LoadOrder() == result.Shipped);
			manager.UnloadAll(context);
		}

		{
			PluginManager manager;
			std::string error;
			CHECK(manager.LoadPackaged(plugbin, { "test.alpha", "test.missing" }, context, &error)
				== PluginManager::Status::Rejected);
			CHECK(error.find("test.missing") != std::string::npos);
			CHECK(CoreLogFileText().find("test.missing") != std::string::npos);
			CHECK(manager.LoadedCount() == 1);
			manager.UnloadAll(context);
		}

		{
			PluginManager manager;
			std::string error;
			CHECK(manager.LoadPackaged(plugbin, { "test.alpha" }, context, &error)
				== PluginManager::Status::Ok);
			CHECK(CoreLogFileText().find("is not listed in the release manifest; ignored") != std::string::npos);
			CHECK(manager.LoadedCount() == 1);
			CHECK(manager.Find("test.beta") == nullptr);
			manager.UnloadAll(context);
		}
	}

	void CasePackagingManifestContracts()
	{
		const fs::path root = FreshRoot("pack-manifest");
		std::string error;

		const fs::path plainPath = root / "plain" / "project.we.yaml";
		fs::create_directories(plainPath.parent_path());
		WriteFileText(plainPath, "id: com.probe.proj\nversion: 1.0.0\ncontent_root: assets\n"
			"start_scene: scenes/main.wd\nrenderer: opengl\npackages:\n  - content.wpak\n");
		World::Asset::ProjectManifest plain;
		CHECK(World::Asset::ProjectManifest::Load(plainPath, &plain, &error));
		CHECK(plain.Plugins.IsDefault());
		const fs::path plainOut = root / "plain-out" / "project.we.yaml";
		CHECK(World::Asset::ProjectManifest::Save(plainOut, plain, &error));
		CHECK(ReadFileText(plainOut).find("plugins:") == std::string::npos);

		const fs::path manifestPath = root / "with-plugins" / "project.we.yaml";
		fs::create_directories(manifestPath.parent_path());
		WriteFileText(manifestPath, "id: com.probe.proj\nversion: 1.0.0\ncontent_root: assets\n"
			"start_scene: scenes/main.wd\nrenderer: opengl\npackages:\n  - content.wpak\n"
			"# 随包插件设置(手写注释必须保留)\n"
			"plugins:\n  enabled:\n    - com.probe.alpha\n"
			"  tolerate_missing:\n    - com.probe.optional\n");
		World::Asset::ProjectManifest withPlugins;
		CHECK(World::Asset::ProjectManifest::Load(manifestPath, &withPlugins, &error));
		CHECK(withPlugins.Plugins.Enabled == (std::vector<std::string>{ "com.probe.alpha" }));
		CHECK(withPlugins.Plugins.TolerateMissing == (std::vector<std::string>{ "com.probe.optional" }));
		CHECK(withPlugins.Plugins.Shipped.empty());
		withPlugins.Plugins.Shipped = { "com.probe.beta", "com.probe.alpha" };
		CHECK(World::Asset::ProjectManifest::Save(manifestPath, withPlugins, &error));
		World::Asset::ProjectManifest reloaded;
		CHECK(World::Asset::ProjectManifest::Load(manifestPath, &reloaded, &error));
		CHECK(reloaded.Plugins.Shipped == (std::vector<std::string>{ "com.probe.beta", "com.probe.alpha" }));
		CHECK(reloaded.Plugins.Enabled == withPlugins.Plugins.Enabled);
		CHECK(reloaded.Plugins.TolerateMissing == withPlugins.Plugins.TolerateMissing);
		CHECK(ReadFileText(manifestPath).find("# 随包插件设置(手写注释必须保留)") != std::string::npos);

		const fs::path badPath = root / "bad" / "project.we.yaml";
		fs::create_directories(badPath.parent_path());
		WriteFileText(badPath, "id: com.probe.proj\nversion: 1.0.0\ncontent_root: assets\n"
			"start_scene: scenes/main.wd\nrenderer: opengl\npackages:\n  - content.wpak\n"
			"plugins:\n  enabled:\n    - \"\"\n");
		CHECK(!World::Asset::ProjectManifest::Load(badPath, &reloaded, &error));
		CHECK(error.find("plugins.enabled") != std::string::npos);

		const fs::path goodPlugin = root / "plugins" / "good" / "plugin.we.yaml";
		fs::create_directories(goodPlugin.parent_path());
		WriteFileText(goodPlugin, "id: com.probe.good\n"
			"contributes:\n  components: [com.probe.good.Health]\n"
			"  asset_types:\n    - id: probe.asset\n      extensions: [WPROBE]\n"
			"  importers:\n    - id: probe.import\n      extensions: [.wprobesrc]\n"
			"  script_namespaces: [probe]\n");
		PluginManifest manifest;
		CHECK(PluginManifest::Load(goodPlugin, PluginScope::Engine, &manifest, &error));
		CHECK(manifest.Contributions.size() == 4);
		CHECK(manifest.Contributions[1].Extensions == (std::vector<std::string>{ ".wprobe" }));

		const fs::path badPlugin = root / "plugins" / "bad" / "plugin.we.yaml";
		fs::create_directories(badPlugin.parent_path());
		WriteFileText(badPlugin, "id: com.probe.bad\ncontributes:\n  widgets: [x]\n");
		CHECK(!PluginManifest::Load(badPlugin, PluginScope::Engine, &manifest, &error));
		CHECK(error.find("widgets") != std::string::npos);
		WriteFileText(badPlugin, "id: com.probe.bad\n"
			"contributes:\n  components:\n    - id: com.probe.bad.Health\n      extensions: [.x]\n");
		CHECK(!PluginManifest::Load(badPlugin, PluginScope::Engine, &manifest, &error));
		CHECK(error.find("extensions") != std::string::npos);

		ManifestFields drift;
		drift.Id = "test.alpha";
		drift.Contributes = { "  components:", "    - test.alpha.NotRegistered" };
		WritePlugin(root / "drift" / "engine", "test.alpha", "WePluginTestAlpha", BuildYaml(drift));
		WorldContext context;
		PluginManager manager;
		CHECK(manager.Discover(root / "drift" / "engine", root / "drift" / "project"));
		std::string loadError;
		CHECK(manager.Load("test.alpha", context, &loadError) == PluginManager::Status::Ok);
		CHECK(CoreLogFileText().find("did not register it") != std::string::npos);
		manager.UnloadAll(context);
	}

	//
	void CasePluginHotReloadAndLedgerAudit()
	{
		const CoreLogMute mute;
		const fs::path root = FreshRoot("plugin-reload");
		ManifestFields storage;
		storage.Id = "test.storage";
		WritePlugin(root / "engine", "test.storage", "WePluginTestComponentStorage", BuildYaml(storage));

		WorldContext context;
		Schema::SchemaRegistry& schemas = context.Schemas();
		PluginManager manager;
		std::string error;
		CHECK(manager.Discover(root / "engine", root / "project"));
		CHECK(manager.LoadAll(context, &error) == PluginManager::Status::Ok);
		CHECK(manager.LoadedCount() == 1);

		const Schema::TypeSchema* health = schemas.Find("test.storage.Health");
		CHECK(health != nullptr && health->Storage != nullptr);
		const uint32_t healthId = health->Storage->ComponentId;

		const PluginLedgerCounts loadedLedgers = manager.LedgerCounts("test.storage");
		CHECK(loadedLedgers.Components == 3);       // Health + Shield + schema-only Legacy
		CHECK(loadedLedgers.AssetTypes == 0 && loadedLedgers.Importers == 0);
		CHECK(loadedLedgers.EditorCommands == 0 && loadedLedgers.EditorPanels == 0);
		CHECK(loadedLedgers.ScriptFunctions == 0);
		CHECK(loadedLedgers.Total() == 3);
		CHECK(manager.LedgerTotals().Total() == 3);
		CHECK(manager.LiveComponentInstances("test.storage", &context) == 0);

		World::Ref<World::Scene> scene = World::CreateRef<World::Scene>(context);
		World::Entity entity = World::Entity::CreateEntity(scene.get(), "Reload Probe");
		entity.AddComponent(healthId);
		void* instance = entity.GetComponent(healthId);
		CHECK(instance != nullptr);
		health->Fields[0].Set(instance, Schema::Value(true));
		health->Fields[1].Set(instance, Schema::Value(7));
		health->Fields[2].Set(instance, Schema::Value(42.5f));
		health->Fields[3].Set(instance, Schema::Value(glm::vec3(1.0f, 2.0f, 3.0f)));
		health->Fields[4].Set(instance, Schema::Value(static_cast<uint8_t>(1)));
		CHECK(manager.LiveComponentInstances("test.storage", &context) == 1);

		const auto unregisterFn = reinterpret_cast<bool (*)(const char*)>(
			manager.LookupExport("test.storage", "storage.unregister", 1));
		CHECK(unregisterFn != nullptr);
		CHECK(!unregisterFn("test.storage.Health"));
		CHECK(schemas.Find("test.storage.Health") != nullptr);
		CHECK(manager.LoadedCount() == 1);

		PluginReloadResult first;
		CHECK(manager.UnloadForReload("test.storage", context, scene.get(), &first)
			== PluginManager::Status::Ok);
		CHECK(first.ResultPhase == PluginReloadResult::Phase::Unloaded);
		CHECK(first.Ok && first.Unloaded);
		CHECK(first.InstancesSnapshotted == 1);
		CHECK(manager.HasPendingReload("test.storage"));
		CHECK(manager.LoadedCount() == 0);
		CHECK(schemas.Find("test.storage.Health") == nullptr);
		CHECK(manager.LedgerTotals().Total() == 0);
		CHECK(manager.LiveComponentInstances("test.storage", &context) == 0);
		CHECK(!entity.HasComponent(healthId));
		CHECK(!first.LibraryPath.empty() && !first.RollbackPath.empty());
		CHECK(fs::is_regular_file(first.RollbackPath));

		const fs::path library = first.LibraryPath;
		CHECK(fs::is_regular_file(library));
		std::error_code copyError;
		fs::copy_file(DllDirectory() / (std::string("WePluginTestComponentStorage") + kLibraryExtension),
			library, fs::copy_options::overwrite_existing, copyError);
		CHECK(!copyError);

		PluginReloadResult second;
		CHECK(manager.LoadForReload("test.storage", context, scene.get(), &second)
			== PluginManager::Status::Ok);
		CHECK(second.ResultPhase == PluginReloadResult::Phase::Loaded);
		CHECK(second.Ok && !second.RolledBack);
		CHECK(second.InstancesRestored == 1 && second.InstancesSkipped == 0);
		CHECK(!manager.HasPendingReload("test.storage"));
		CHECK(manager.LoadedCount() == 1);
		const Schema::TypeSchema* restored = schemas.Find("test.storage.Health");
		CHECK(restored != nullptr && restored->Storage != nullptr);
		CHECK(restored->Storage->ComponentId == healthId);
		CHECK(entity.HasComponent(healthId));
		void* restoredInstance = entity.GetComponent(healthId);
		CHECK(restoredInstance != nullptr);
		CHECK(std::get<bool>(restored->Fields[0].Get(restoredInstance)) == true);
		CHECK(std::get<int32_t>(restored->Fields[1].Get(restoredInstance)) == 7);
		CHECK(std::get<float>(restored->Fields[2].Get(restoredInstance)) == 42.5f);
		CHECK(std::get<glm::vec3>(restored->Fields[3].Get(restoredInstance))
			== glm::vec3(1.0f, 2.0f, 3.0f));
		CHECK(std::get<uint8_t>(restored->Fields[4].Get(restoredInstance)) == 1);
		CHECK(manager.LiveComponentInstances("test.storage", &context) == 1);
		CHECK(manager.LedgerCounts("test.storage").Components == 3);

		CHECK(manager.Unload("test.storage", context, &error)
			== PluginManager::Status::HasLiveInstances);
		CHECK(error.find("live component instances") != std::string::npos);
		CHECK(manager.LoadedCount() == 1);

		PluginReloadResult brokenFirst;
		CHECK(manager.UnloadForReload("test.storage", context, scene.get(), &brokenFirst)
			== PluginManager::Status::Ok);
		CHECK(brokenFirst.InstancesSnapshotted == 1);
		WriteFileText(brokenFirst.LibraryPath, "PLUG-T6 deliberately broken library");
		PluginReloadResult brokenSecond;
		const PluginManager::Status brokenStatus =
			manager.LoadForReload("test.storage", context, scene.get(), &brokenSecond);
		CHECK(brokenStatus != PluginManager::Status::Ok);
		CHECK(brokenSecond.RolledBack);
		CHECK(brokenSecond.ResultPhase == PluginReloadResult::Phase::RolledBack);
		CHECK(brokenSecond.InstancesRestored == 1);
		CHECK(brokenSecond.Message.find("rolled back") != std::string::npos);
		CHECK(!manager.HasPendingReload("test.storage"));
		CHECK(manager.LoadedCount() == 1);
		CHECK(manager.LoadedLibraryPath("test.storage") == brokenFirst.RollbackPath);
		const Schema::TypeSchema* rolledBack = schemas.Find("test.storage.Health");
		CHECK(rolledBack != nullptr && rolledBack->Storage != nullptr);
		CHECK(entity.HasComponent(rolledBack->Storage->ComponentId));
		void* rolledBackInstance = entity.GetComponent(rolledBack->Storage->ComponentId);
		CHECK(rolledBackInstance != nullptr);
		CHECK(std::get<float>(rolledBack->Fields[2].Get(rolledBackInstance)) == 42.5f);
		CHECK(std::get<int32_t>(rolledBack->Fields[1].Get(rolledBackInstance)) == 7);
		CHECK(manager.LedgerTotals().Total() == 3);

		fs::copy_file(DllDirectory() / (std::string("WePluginTestComponentStorage") + kLibraryExtension),
			brokenFirst.LibraryPath, fs::copy_options::overwrite_existing, copyError);
		CHECK(!copyError);

		entity.RemoveComponent(rolledBack->Storage->ComponentId);
		CHECK(manager.LiveComponentInstances("test.storage", &context) == 0);
		CHECK(manager.Unload("test.storage", context, &error) == PluginManager::Status::Ok);
		CHECK(manager.LedgerTotals().Total() == 0);
		CHECK(schemas.ListByModule("test.storage").empty());
		const size_t entriesAfterLoad = manager.Count();
		for (int round = 0; round < 5; ++round)
		{
			CHECK(manager.Load("test.storage", context, &error) == PluginManager::Status::Ok);
			CHECK(manager.LedgerTotals().Total() == 3);
			CHECK(manager.Unload("test.storage", context, &error) == PluginManager::Status::Ok);
			CHECK(manager.LedgerTotals().Total() == 0);
			CHECK(manager.LedgerCounts("test.storage").Total() == 0);
			CHECK(manager.Count() == entriesAfterLoad);
		}
		scene.reset();
	}
}

	int main()
{
	try
	{
		World::Log::Init();

		CaseDiscoveryTopologyAndUnload();
		CaseOnlineProviderLifetime();
		CaseManifestAbiMismatch();
		CaseEngineRequirementRejected();
		CasePluginAbiMismatch();
		CaseStructSizeMismatch();
		CaseStructSizeLargerAccepted();
		CaseDevBinaryRootResolution();
		CaseDuplicateId();
		CaseMissingDependency();
		CaseDependencyCycle();
		CaseScopeMismatch();
		CaseMissingEntrySymbol();
		CaseNoRegister();
		CaseIdMismatch();
		CaseFailureIsolation();
		CaseDeclarationWarnings();
		CaseEmptyRoots();
		CaseHostApiRegistrationSurface();
		CaseLeakedRegistrationSweep();
		CaseLookupExport();
		CaseExamplePluginDiscoverable();
		CaseComponentSchemaRegistration();
		CaseLeakedComponentSweep();
		CaseComponentStorageBridge();
		CaseEditorExtensionRegistration();
		CaseLeakedEditorExtensionSweep();
		CaseScriptLibraryRegistration();
		CaseLeakedScriptFunctionSweep();
		CasePluginPackagingClosure();
		CasePluginPackagingReferenceGate();
		CasePluginPackagingCopiesAndPackagedLoad();
		CasePackagingManifestContracts();
		CasePluginHotReloadAndLedgerAudit();

		std::error_code ec;
		fs::remove_all(fs::temp_directory_path() / "worldengine-plugin-tests", ec);
		std::printf("World.Plugins: all checks passed\n");
		return 0;
	}
	catch (const std::exception& error)
	{
		std::fprintf(stderr, "World.Plugins: FAILED: %s\n", error.what());
		return 1;
	}
}
