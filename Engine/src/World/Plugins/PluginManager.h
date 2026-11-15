#pragma once

#include "World/Core/Export.h"

#include "World/Asset/AssetImporter.h"
#include "World/Plugins/PluginManifest.h"
#include "World/Plugins/PluginHostServices.h"
#include "World/Plugins/PluginComponentStorage.h"
#include "World/Plugins/PluginReload.h"
#include "World/Schema/Schema.h"
#include "World/Utils/DynamicLibrary.h"

#include <array>
#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace World
{
	class WorldContext;
	class Scene;

	namespace Schema
	{
		class SchemaRegistry;
	}
}

namespace World::Plugins
{
	struct PluginEntry
	{
		PluginManifest Manifest;
		PluginState State = PluginState::Discovered;
		std::string Diagnostic;
		int Order = -1;
		uint32_t PluginAbi = 0;
		uint32_t PluginStructSize = 0;
		bool EngineSatisfied = true;
		std::vector<std::string> ExportNames;
	};

	struct PluginLedgerCounts
	{
		std::size_t AssetTypes = 0;
		std::size_t Importers = 0;
		std::size_t Components = 0;
		std::size_t EditorCommands = 0;
		std::size_t EditorPanels = 0;
		std::size_t ScriptFunctions = 0;

		std::size_t Total() const
		{
			return AssetTypes + Importers + Components + EditorCommands + EditorPanels
				+ ScriptFunctions;
		}
	};

	//
	//
	class WLD_API PluginManager
	{
	public:
		enum class Status : uint8_t
		{
			Ok = 0,
			NotFound,
			LoadFailed,
			Rejected,
			AlreadyLoaded,
			DependencyNotLoaded,
			HasLoadedDependents,
			NotLoaded,
			HasLiveInstances,
			NotSafePoint,
		};
		static const char* StatusName(Status status);

		PluginManager();
		~PluginManager();
		PluginManager(const PluginManager&) = delete;
		PluginManager& operator=(const PluginManager&) = delete;

		//
		bool Discover(const std::filesystem::path& enginePluginsRoot,
			const std::filesystem::path& projectPluginsRoot,
			const std::vector<std::filesystem::path>& devBinaryRoots = {});

		Status LoadAll(WorldContext& context, std::string* error = nullptr);

// ----------------------------------------------------------------------------
		//
		Status LoadPackaged(const std::filesystem::path& libraryDir,
			const std::vector<std::string>& orderedIds, WorldContext& context,
			std::string* error = nullptr);

		Status Load(const std::string& id, WorldContext& context, std::string* error = nullptr);
		Status Unload(const std::string& id, WorldContext& context, std::string* error = nullptr);
		void UnloadAll(WorldContext& context);

		size_t Count() const { return m_Records.size(); }
		size_t LoadedCount() const;
		std::vector<PluginEntry> Entries() const;
		const PluginEntry* Find(const std::string& id) const;
		std::vector<std::string> LoadOrder() const;
		const WeHostApi& HostApi() const { return m_HostApi; }

// ----------------------------------------------------------------------------

// ----------------------------------------------------------------------------
		//
		//
		void SetEditorHost(PluginEditorHost* host) { m_EditorHost = host; }
		PluginEditorHost* EditorHost() const { return m_EditorHost; }

		std::vector<PluginEditorCommand> EditorCommands() const;
		bool FindEditorCommand(const std::string& pluginId, const std::string& id,
			PluginEditorCommand* out) const;
		bool InvokeEditorCommand(const std::string& command, std::string* error = nullptr);
		std::vector<PluginEditorPanel> EditorPanels() const;
		bool FindEditorPanel(const std::string& panelId, PluginEditorPanel* out) const;
		int RenderEditorPanel(const std::string& panelId) const;

// ----------------------------------------------------------------------------
		struct PluginScriptFunction
		{
			std::string PluginId;
			std::string Name;
			std::string Namespace;
			std::string Member;
			std::string Signature;
			std::string Doc;
		};
		std::vector<PluginScriptFunction> ScriptFunctions() const;
		bool FindScriptFunction(const std::string& pluginId, const std::string& name,
			PluginScriptFunction* out) const;

		void* LookupExport(const std::string& pluginId, const std::string& name,
			uint32_t minVersion) const;

		std::vector<std::shared_ptr<World::Asset::IAssetImporter>> PluginImporters() const;

// ----------------------------------------------------------------------------
		PluginLedgerCounts LedgerCounts(const std::string& id) const;
		PluginLedgerCounts LedgerTotals() const;
		std::size_t LiveComponentInstances(const std::string& id,
			const WorldContext* context = nullptr) const;

// ----------------------------------------------------------------------------
		Status UnloadForReload(const std::string& id, WorldContext& context, Scene* scene,
			PluginReloadResult* result = nullptr);
		Status LoadForReload(const std::string& id, WorldContext& context, Scene* scene,
			PluginReloadResult* result = nullptr);
		bool HasPendingReload(const std::string& id) const;
		std::string LoadedLibraryPath(const std::string& id) const;

// ----------------------------------------------------------------------------
		void RequestReload(const std::string& id);
		std::vector<std::string> ConsumeReloadRequests();

// ----------------------------------------------------------------------------
		//
		//
		struct PluginReloadRequest
		{
			std::string Id;
			bool Build = false;
		};
		void RequestReloadWithBuild(const std::string& id);
		std::vector<PluginReloadRequest> ConsumeReloadRequestsDetailed();
		std::filesystem::path PluginSourceDir(const std::string& id) const;
		std::string PluginBuildTarget(const std::string& id) const;

		struct PluginBuildProgress
		{
			bool Running = false;
			int ExitCode = -1;
			std::string Output;
		};
		void BeginPluginBuild(const std::string& id);
		void CompletePluginBuild(const std::string& id, int exitCode, const std::string& output);
		PluginBuildProgress PluginBuildState(const std::string& id) const;
		bool PluginBuildRunning() const;

	private:
		struct HostApiBox
		{
			std::string PluginId;
			PluginManager* Manager = nullptr;
			WeHostApi Api;
			World::Schema::SchemaRegistry* Schemas = nullptr;
			WorldContext* Context = nullptr;
		};
		struct RegisteredImporter
		{
			std::string Id;
			std::shared_ptr<World::Asset::IAssetImporter> Importer;
		};
		struct RegisteredComponent
		{
			std::string Id;
			World::Schema::TypeSchema Schema;
			std::vector<uint32_t> Slots;
// ----------------------------------------------------------------------------
			std::unique_ptr<World::Schema::StorageBinding> Storage;
			uint32_t ComponentSlot = 0;
			uint32_t DeclaredSize = 0;
		};
		struct RegisteredEditorCommand
		{
			std::string Id;
			std::string Label;
			std::string Tooltip;
			WeEditorCommandCallback Callback = nullptr;
			void* UserData = nullptr;
			uint64_t InvokeCount = 0;
		};
		struct RegisteredEditorPanel
		{
			std::string Id;
			std::string Title;
			WeEditorPanelDrawFn Draw = nullptr;
			void* UserData = nullptr;
		};
		struct Record
		{
			PluginEntry Entry;
			std::unique_ptr<World::DynamicLibrary> Library;
			const WePlugin* Plugin = nullptr;
			std::unique_ptr<HostApiBox> Host;
			std::vector<std::string> RegisteredAssetTypes;
			std::vector<RegisteredImporter> RegisteredImporters;
			std::vector<RegisteredComponent> RegisteredComponents;
			std::vector<RegisteredEditorCommand> RegisteredEditorCommands;
			std::vector<RegisteredEditorPanel> RegisteredEditorPanels;
			std::vector<std::string> RegisteredScriptFunctions;
			std::filesystem::path LoadedLibraryPath;
		};

		struct PendingReload
		{
			std::vector<PluginComponentInstanceSnapshot> Instances;
			std::filesystem::path TargetPath;
			std::filesystem::path RollbackPath;
			std::uint32_t InstancesSnapshotted = 0;
		};

		Record* FindRecord(const std::string& id);
		const Record* FindRecord(const std::string& id) const;
		void ScanRoot(const std::filesystem::path& root, PluginScope scope);
		void ValidateDependencies();
		static std::string CycleChain(const std::vector<Record>& records, const std::vector<size_t>& nodes);
		Status LoadRecord(size_t index, WorldContext& context, std::string* error);
		Status UnloadRecord(Record& record, WorldContext& context, std::string* error, bool enforceDependents);
		void Reject(Record& record, std::string reason);
		Record* ResolveHostRecord(HostApiBox& box);
		bool RegisterAssetType(Record& record, const WeAssetTypeDesc& desc);
		bool UnregisterAssetType(Record& record, const char* id);
		bool RegisterAssetImporter(Record& record, const WeAssetImporterDesc& desc);
		bool UnregisterAssetImporter(Record& record, const char* id);
		bool RegisterComponent(Record& record, World::Schema::SchemaRegistry* registry,
			const WeComponentDesc& desc);
		bool UnregisterComponent(Record& record, World::Schema::SchemaRegistry* registry,
			const char* id, WorldContext* context);
		bool RegisterEditorCommand(Record& record, const WeEditorCommandDesc& desc);
		bool UnregisterEditorCommand(Record& record, const char* id);
		bool RegisterEditorPanel(Record& record, const WeEditorPanelDesc& desc);
		bool UnregisterEditorPanel(Record& record, const char* id);
		bool RegisterScriptFunction(Record& record, const WeScriptFunctionDesc& desc);
		bool UnregisterScriptFunction(Record& record, const char* name);
		void ReclaimPluginRegistrations(Record& record,
			World::Schema::SchemaRegistry* schemas = nullptr);
		void WarnContributionDrift(const Record& record);
		bool RefreshManifest(Record& record, std::string* error);
		Status LoadFrom(const std::string& id, const std::filesystem::path& libraryPath,
			WorldContext& context, std::string* error = nullptr);
		Status SnapshotAndDrainInstances(Record& record, WorldContext& context, Scene* scene,
			PendingReload& pending, PluginReloadResult& result);
		void RestoreInstances(const Record& record, WorldContext& context, Scene* scene,
			const PendingReload& pending, PluginReloadResult& result);
		void DiscardPendingReload(const std::string& id);
		void ReclaimComponentTypes(Record& record, World::Schema::SchemaRegistry* schemas);
		uint32_t AllocateComponentSlot();
		void ReleaseComponentSlot(uint32_t slot);
		void ReclaimEditorExtensions(Record& record);
		static bool BridgeRegisterAssetType(void* userData, const WeAssetTypeDesc* desc);
		static bool BridgeUnregisterAssetType(void* userData, const char* id);
		static bool BridgeRegisterAssetImporter(void* userData, const WeAssetImporterDesc* desc);
		static bool BridgeUnregisterAssetImporter(void* userData, const char* id);
		static void* BridgeLookupExport(void* userData, const char* pluginId, const char* name,
			uint32_t minVersion);
		static bool BridgeRegisterComponent(void* userData, const WeComponentDesc* desc);
		static bool BridgeUnregisterComponent(void* userData, const char* id);
		static bool BridgeRegisterEditorCommand(void* userData, const WeEditorCommandDesc* desc);
		static bool BridgeUnregisterEditorCommand(void* userData, const char* id);
		static bool BridgeRegisterEditorPanel(void* userData, const WeEditorPanelDesc* desc);
		static bool BridgeUnregisterEditorPanel(void* userData, const char* id);
		static bool BridgeRegisterScriptFunction(void* userData, const WeScriptFunctionDesc* desc);
		static bool BridgeUnregisterScriptFunction(void* userData, const char* name);
		static int RenderPanelEntry(void* host, const PluginEditorPanel& panel,
			WeEditorUiApi* ui, void* uiContext, void* userData);
		static void LogBridge(void* userData, int level, const char* message);
		static void Log(int level, const std::string& text);

		std::vector<Record> m_Records;
		std::vector<size_t> m_LoadSequence;
		std::vector<std::filesystem::path> m_DevBinaryRoots;
		std::map<std::string, PendingReload> m_PendingReloads;
		std::vector<std::string> m_ReloadRequests;
		std::vector<std::string> m_ReloadBuildRequests;
		std::map<std::string, PluginBuildProgress> m_PluginBuilds;
		std::array<bool, kPluginComponentSlotCount> m_ComponentSlots {};
		WeHostApi m_HostApi;
		int m_NextOrder = 0;
		HostApiBox* m_ActiveBox = nullptr;
		PluginEditorHost* m_EditorHost = nullptr;
	};
}
