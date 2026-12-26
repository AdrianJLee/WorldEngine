#include "wldpch.h"

#include "World/Plugins/PluginManager.h"

#include "World/Core/WorldContext.h"
#include "World/Network/OnlineProvider.h"
#include "World/Scene/Components.h"
#include "World/Scene/Scene.h"
#include "World/Schema/SchemaRegistry.h"

#include <algorithm>
#include <cstdio>
#include <set>
#include <system_error>
#include <utility>

namespace World::Plugins
{
	namespace
	{
		std::filesystem::path RollbackPathFor(const std::filesystem::path& libraryPath)
		{
			const std::string name = libraryPath.stem().string() + ".rollback-"
				+ std::to_string(WE_PLUGIN_ABI_VERSION) + libraryPath.extension().string();
			return libraryPath.parent_path() / name;
		}

		std::string Hex32(uint32_t value)
		{
			char buffer[16] = {};
			std::snprintf(buffer, sizeof(buffer), "0x%08X", value);
			return buffer;
		}

		constexpr std::size_t kMaxReloadDiagnostics = 16;

		void PushDiagnostic(PluginReloadResult& result, const std::string& text)
		{
			if (result.Diagnostics.size() < kMaxReloadDiagnostics)
				result.Diagnostics.push_back(text);
		}

		std::size_t CountInstancesInScene(const Scene& scene, uint32_t componentId)
		{
			const entt::registry& registry = scene.GetRegistry();
			const auto* storage = registry.storage(componentId);
			return storage ? storage->size() : 0;
		}

		const World::Schema::FieldSchema* FindRestoreField(const World::Schema::TypeSchema& schema,
			uint64_t fieldId, const std::string& name)
		{
			const World::Schema::FieldSchema* byName = nullptr;
			for (const World::Schema::FieldSchema& field : schema.Fields)
			{
				if (field.Id.Value == fieldId)
					return &field;
				if (byName == nullptr && field.Name == name)
					byName = &field;
			}
			return byName;
		}
	}


	PluginLedgerCounts PluginManager::LedgerCounts(const std::string& id) const
	{
		PluginLedgerCounts counts;
		const Record* record = FindRecord(id);
		if (!record)
			return counts;
		counts.AssetTypes = record->RegisteredAssetTypes.size();
		counts.Importers = record->RegisteredImporters.size();
		counts.Components = record->RegisteredComponents.size();
		counts.EditorCommands = record->RegisteredEditorCommands.size();
		counts.EditorPanels = record->RegisteredEditorPanels.size();
		counts.ScriptFunctions = record->RegisteredScriptFunctions.size();
		return counts;
	}

	PluginLedgerCounts PluginManager::LedgerTotals() const
	{
		PluginLedgerCounts counts;
		for (const Record& record : m_Records)
		{
			counts.AssetTypes += record.RegisteredAssetTypes.size();
			counts.Importers += record.RegisteredImporters.size();
			counts.Components += record.RegisteredComponents.size();
			counts.EditorCommands += record.RegisteredEditorCommands.size();
			counts.EditorPanels += record.RegisteredEditorPanels.size();
			counts.ScriptFunctions += record.RegisteredScriptFunctions.size();
		}
		return counts;
	}

	std::size_t PluginManager::LiveComponentInstances(const std::string& id,
		const WorldContext* context) const
	{
		const Record* record = FindRecord(id);
		if (!record)
			return 0;
		std::size_t total = 0;
		for (const RegisteredComponent& item : record->RegisteredComponents)
			if (item.Schema.Storage)
				total += World::Scene::CountLiveComponentInstances(item.Schema.Storage->ComponentId, context);
		return total;
	}

	bool PluginManager::HasPendingReload(const std::string& id) const
	{
		return m_PendingReloads.find(id) != m_PendingReloads.end();
	}

	std::string PluginManager::LoadedLibraryPath(const std::string& id) const
	{
		const Record* record = FindRecord(id);
		return record && record->Entry.State == PluginState::Loaded
			? record->LoadedLibraryPath.string() : std::string();
	}


	void PluginManager::RequestReload(const std::string& id)
	{
		if (id.empty())
			return;
		if (std::find(m_ReloadRequests.begin(), m_ReloadRequests.end(), id) == m_ReloadRequests.end())
			m_ReloadRequests.push_back(id);
	}

	std::vector<std::string> PluginManager::ConsumeReloadRequests()
	{
		std::vector<std::string> requests = std::move(m_ReloadRequests);
		m_ReloadRequests.clear();
		return requests;
	}

	void PluginManager::DiscardPendingReload(const std::string& id)
	{
		m_PendingReloads.erase(id);
	}


	bool PluginManager::RefreshManifest(Record& record, std::string* error)
	{
		const PluginManifest& current = record.Entry.Manifest;
		const std::filesystem::path manifestPath = current.ManifestPath;
		std::error_code ec;
		if (manifestPath.empty() || !std::filesystem::is_regular_file(manifestPath, ec))
		{
			if (error)
				*error = "plugin manifest not found: " + manifestPath.string();
			return false;
		}

		PluginManifest parsed;
		std::string parseError;
		if (!PluginManifest::Load(manifestPath, current.Scope, &parsed, &parseError))
		{
			if (error)
				*error = parseError.empty() ? ("plugin manifest rejected: " + manifestPath.string())
					: parseError;
			return false;
		}
		if (parsed.Id != current.Id)
		{
			if (error)
				*error = "plugin id changed in manifest ('" + current.Id + "' -> '" + parsed.Id
					+ "'); reload refused (unload and rediscover instead)";
			return false;
		}

		if (!std::filesystem::is_regular_file(parsed.LibraryPath, ec))
		{
			for (const std::filesystem::path& devRoot : m_DevBinaryRoots)
			{
				const std::filesystem::path candidate =
					devRoot / (parsed.Root.filename().string() + kPluginLibraryExtension);
				if (std::filesystem::is_regular_file(candidate, ec))
				{
					parsed.LibraryPath = candidate;
					break;
				}
			}
		}

		record.Entry.Manifest = std::move(parsed);
		if (record.Entry.State == PluginState::Rejected)
		{
			record.Entry.State = PluginState::Discovered;
			record.Entry.Diagnostic.clear();
		}
		return true;
	}

	PluginManager::Status PluginManager::LoadFrom(const std::string& id,
		const std::filesystem::path& libraryPath, WorldContext& context, std::string* error)
	{
		Record* record = FindRecord(id);
		if (!record)
		{
			if (error) *error = "plugin not found: " + id;
			return Status::NotFound;
		}
		const std::filesystem::path target = record->Entry.Manifest.LibraryPath;
		record->Entry.Manifest.LibraryPath = libraryPath;
		const Status status = Load(id, context, error);
		record->Entry.Manifest.LibraryPath = target;
		return status;
	}


	PluginManager::Status PluginManager::SnapshotAndDrainInstances(Record& record,
		WorldContext& context, Scene* scene, PendingReload& pending, PluginReloadResult& result)
	{
		const std::string id = record.Entry.Manifest.Id;

		if (scene)
		{
			std::size_t outside = 0;
			std::string report;
			for (const RegisteredComponent& item : record.RegisteredComponents)
			{
				if (!item.Schema.Storage)
					continue;
				const std::size_t total = World::Scene::CountLiveComponentInstances(
					item.Schema.Storage->ComponentId, &context);
				const std::size_t inside = CountInstancesInScene(*scene, item.Schema.Storage->ComponentId);
				if (total > inside)
				{
					outside += total - inside;
					if (!report.empty()) report += ", ";
					report += item.Id + " x" + std::to_string(total - inside);
				}
			}
			if (outside > 0)
			{
				result.Message = "plugin '" + id + "' has " + std::to_string(outside)
					+ " live component instance(s) outside the target scene (" + report
					+ "); destroy those scenes or stop Play before reloading";
				Log(WePluginLogWarn, result.Message);
				return Status::HasLiveInstances;
			}
		}

		for (const RegisteredComponent& item : record.RegisteredComponents)
		{
			if (!item.Schema.Storage || !scene)
				continue;

			const uint32_t componentId = item.Schema.Storage->ComponentId;
			const entt::registry& registry = static_cast<const Scene&>(*scene).GetRegistry();
			const auto* storage = registry.storage(componentId);
			if (!storage || storage->size() == 0)
				continue;

			std::vector<entt::entity> handles;
			handles.reserve(storage->size());
			for (const entt::entity handle : *storage)
				handles.push_back(handle);

			for (const entt::entity handle : handles)
			{
				PluginComponentInstanceSnapshot shot;
				shot.ComponentId = componentId;
				shot.ComponentType = item.Id;
				if (const auto* identity = registry.try_get<World::UUIDComponent>(handle))
					shot.EntityId = identity->ID;
				else
					PushDiagnostic(result, "entity " + std::to_string(static_cast<uint32_t>(handle))
						+ " has no UUIDComponent; its " + item.Id + " value cannot be restored");
				const void* blob = storage->value(handle);
				for (const World::Schema::FieldSchema& field : item.Schema.Fields)
				{
					if (!field.Get)
						continue;
					PluginComponentFieldSnapshot fieldShot;
					fieldShot.FieldId = field.Id.Value;
					fieldShot.Name = field.Name;
					fieldShot.Value = field.Get(blob);
					shot.Fields.push_back(std::move(fieldShot));
				}
				pending.Instances.push_back(std::move(shot));
			}

			entt::registry& writable = scene->GetRegistry();
			for (const entt::entity handle : handles)
				RemovePluginComponentInstance(writable, componentId, handle);
		}

		pending.InstancesSnapshotted = static_cast<std::uint32_t>(pending.Instances.size());
		result.InstancesSnapshotted = pending.InstancesSnapshotted;
		return Status::Ok;
	}

	PluginManager::Status PluginManager::UnloadForReload(const std::string& id,
		WorldContext& context, Scene* scene, PluginReloadResult* result)
	{
		PluginReloadResult local;
		PluginReloadResult& out = result ? *result : local;
		out = PluginReloadResult {};
		out.PluginId = id;

		Record* record = FindRecord(id);
		if (!record)
		{
			out.Message = "plugin not found: " + id;
			return Status::NotFound;
		}
		if (record->Entry.State != PluginState::Loaded)
		{
			out.Message = "plugin is not loaded: " + id;
			return Status::NotLoaded;
		}
		if (scene && !scene->CanApplyModuleReload())
		{
			out.Message = "not at a script reload safe point (inside a callback, structural commit or stop); try again at the frame boundary";
			return Status::NotSafePoint;
		}
		{
			std::string dependents;
			for (const Record& other : m_Records)
			{
				if (&other == record || other.Entry.State != PluginState::Loaded)
					continue;
				const std::vector<std::string>& depends = other.Entry.Manifest.Depends;
				if (std::find(depends.begin(), depends.end(), id) == depends.end())
					continue;
				if (!dependents.empty()) dependents += ", ";
				dependents += other.Entry.Manifest.Id;
			}
			if (!dependents.empty())
			{
				out.Message = "plugin '" + id + "' is still required by loaded plugin(s): " + dependents;
				return Status::HasLoadedDependents;
			}
		}

		// Avoid a rollback copy or draining live components when the provider
		// is busy. UnloadRecord rechecks after all snapshot callbacks.
		if (!Network::ProviderModules::CanUnload(record->Library.get(), &out.Message))
			return Status::NotSafePoint;

		const std::filesystem::path loadedPath = record->LoadedLibraryPath.empty()
			? record->Entry.Manifest.LibraryPath : record->LoadedLibraryPath;
		const std::filesystem::path targetPath = record->Entry.Manifest.LibraryPath.empty()
			? loadedPath : record->Entry.Manifest.LibraryPath;
		std::error_code ec;
		if (!std::filesystem::is_regular_file(loadedPath, ec))
		{
			out.Message = "plugin library not found: " + loadedPath.string();
			return Status::LoadFailed;
		}
		out.LibraryPath = targetPath.string();

		const std::filesystem::path rollbackPath = RollbackPathFor(loadedPath);
		if (rollbackPath != loadedPath)
		{
			std::error_code copyError;
			std::filesystem::copy_file(loadedPath, rollbackPath,
				std::filesystem::copy_options::overwrite_existing, copyError);
			if (copyError)
				PushDiagnostic(out, "rollback copy failed: " + copyError.message());
			else
				out.RollbackPath = rollbackPath.string();
		}
		else
		{
			out.RollbackPath = rollbackPath.string();
		}

		PendingReload pending;
		pending.TargetPath = targetPath;
		pending.RollbackPath = rollbackPath;
		const Status snapshot = SnapshotAndDrainInstances(*record, context, scene, pending, out);
		if (snapshot != Status::Ok)
			return snapshot;

		std::string error;
		const Status status = UnloadRecord(*record, context, &error, true);
		if (status != Status::Ok)
		{
			PluginReloadResult restore;
			RestoreInstances(*record, context, scene, pending, restore);
			out.Message = "unload for reload failed: " + error;
			out.Diagnostics.insert(out.Diagnostics.end(), restore.Diagnostics.begin(),
				restore.Diagnostics.end());
			out.InstancesRestored = restore.InstancesRestored;
			out.InstancesSkipped = restore.InstancesSkipped;
			return status;
		}

		if (m_PendingReloads.find(id) != m_PendingReloads.end())
			Log(WePluginLogWarn, "reload overwrote an unfinished pending snapshot id=" + id);
		m_PendingReloads[id] = std::move(pending);

		out.Unloaded = true;
		out.Ok = true;
		out.ResultPhase = PluginReloadResult::Phase::Unloaded;
		out.Message = "plugin '" + id + "' unloaded (" + std::to_string(out.InstancesSnapshotted)
			+ " component instance(s) snapshotted); rebuild " + targetPath.string()
			+ " and run reload again";
		Log(WePluginLogInfo, "reload phase 1 id=" + id + " target=" + targetPath.string()
			+ " rollback=" + out.RollbackPath + " instances="
			+ std::to_string(out.InstancesSnapshotted));
		return Status::Ok;
	}


	void PluginManager::RestoreInstances(const Record& record, WorldContext& context, Scene* scene,
		const PendingReload& pending, PluginReloadResult& result)
	{
		if (pending.Instances.empty())
			return;

		for (const PluginComponentInstanceSnapshot& shot : pending.Instances)
		{
			Scene* foundScene = nullptr;
			entt::entity entity = entt::null;
			if (!World::Scene::FindLiveEntity(shot.EntityId, &context, scene, &foundScene, &entity)
				|| foundScene == nullptr)
			{
				++result.InstancesSkipped;
				PushDiagnostic(result, "entity " + std::to_string(static_cast<uint64_t>(shot.EntityId))
					+ " no longer exists; its " + shot.ComponentType + " instance was not restored");
				continue;
			}
			const RegisteredComponent* target = nullptr;
			for (const RegisteredComponent& item : record.RegisteredComponents)
				if (item.Id == shot.ComponentType)
				{
					target = &item;
					break;
				}
			if (!target || !target->Schema.Storage)
			{
				++result.InstancesSkipped;
				PushDiagnostic(result, "component type '" + shot.ComponentType
					+ "' is no longer registered with storage; instance not restored");
				continue;
			}

			entt::registry& registry = foundScene->GetRegistry();
			const uint32_t componentId = target->Schema.Storage->ComponentId;
			AddPluginComponentInstance(registry, componentId, entity);
			void* blob = PluginComponentInstancePointer(registry, componentId, entity);
			if (!blob)
			{
				++result.InstancesSkipped;
				PushDiagnostic(result, "could not attach component " + shot.ComponentType + " ("
					+ Hex32(componentId) + ") to entity "
					+ std::to_string(static_cast<uint64_t>(shot.EntityId)));
				continue;
			}
			++result.InstancesRestored;
			for (const PluginComponentFieldSnapshot& fieldShot : shot.Fields)
			{
				const World::Schema::FieldSchema* field = FindRestoreField(target->Schema,
					fieldShot.FieldId, fieldShot.Name);
				if (!field || !field->Set)
				{
					++result.InstancesSkipped;
					PushDiagnostic(result, "field '" + fieldShot.Name + "' of " + shot.ComponentType
						+ " no longer exists; value not restored");
					continue;
				}
				if (fieldShot.Value.index() != static_cast<std::size_t>(field->K))
				{
					++result.InstancesSkipped;
					PushDiagnostic(result, "field '" + fieldShot.Name + "' of " + shot.ComponentType
						+ " changed kind; value not restored");
					continue;
				}
				field->Set(blob, fieldShot.Value);
			}
		}
	}

	PluginManager::Status PluginManager::LoadForReload(const std::string& id, WorldContext& context,
		Scene* scene, PluginReloadResult* result)
	{
		PluginReloadResult local;
		PluginReloadResult& out = result ? *result : local;
		out = PluginReloadResult {};
		out.PluginId = id;

		Record* record = FindRecord(id);
		if (!record)
		{
			out.Message = "plugin not found: " + id;
			return Status::NotFound;
		}
		if (record->Entry.State == PluginState::Loaded)
		{
			out.Message = "plugin is already loaded: " + id
				+ " (run reload again to unload it first)";
			return Status::AlreadyLoaded;
		}
		if (scene && !scene->CanApplyModuleReload())
		{
			out.Message = "not at a script reload safe point (inside a callback, structural commit or stop); try again at the frame boundary";
			return Status::NotSafePoint;
		}

		const auto pendingIt = m_PendingReloads.find(id);
		const bool hasPending = pendingIt != m_PendingReloads.end();

		std::string manifestError;
		const bool manifestOk = RefreshManifest(*record, &manifestError);
		if (!manifestOk)
			PushDiagnostic(out, "manifest reload: " + manifestError);

		std::filesystem::path targetPath = hasPending ? pendingIt->second.TargetPath
			: record->Entry.Manifest.LibraryPath;
		if (targetPath.empty())
			targetPath = record->Entry.Manifest.LibraryPath;
		if (!targetPath.empty() && std::filesystem::exists(targetPath))
			record->Entry.Manifest.LibraryPath = targetPath;
		out.LibraryPath = record->Entry.Manifest.LibraryPath.string();

		std::string error;
		Status status = Status::Rejected;
		if (manifestOk)
			status = Load(id, context, &error);
		else
			error = manifestError;

		if (status == Status::Ok)
		{
			if (hasPending)
			{
				RestoreInstances(*record, context, scene, pendingIt->second, out);
				out.RollbackPath = pendingIt->second.RollbackPath.string();
				DiscardPendingReload(id);
			}
			out.Ok = true;
			out.ResultPhase = PluginReloadResult::Phase::Loaded;
			out.Message = "plugin '" + id + "' loaded ("
				+ std::to_string(out.InstancesRestored) + " component instance(s) restored"
				+ (out.InstancesSkipped ? ", " + std::to_string(out.InstancesSkipped) + " skipped" : "")
				+ ")";
			Log(WePluginLogInfo, "reload phase 2 id=" + id + " path=" + out.LibraryPath
				+ " restored=" + std::to_string(out.InstancesRestored)
				+ " skipped=" + std::to_string(out.InstancesSkipped));
			return Status::Ok;
		}

		out.Message = "load failed: " + error;
		PushDiagnostic(out, "new library load failed: " + error);
		if (!hasPending)
		{
			out.ResultPhase = PluginReloadResult::Phase::Failed;
			return status;
		}

		const std::filesystem::path rollbackPath = pendingIt->second.RollbackPath;
		std::error_code ec;
		if (rollbackPath.empty() || !std::filesystem::is_regular_file(rollbackPath, ec))
		{
			PushDiagnostic(out, "no rollback copy at " + rollbackPath.string());
			out.ResultPhase = PluginReloadResult::Phase::Failed;
			return status;
		}
		std::string rollbackError;
		const Status rolled = LoadFrom(id, rollbackPath, context, &rollbackError);
		if (rolled != Status::Ok)
		{
			PushDiagnostic(out, "rollback load failed: " + rollbackError);
			out.Message += "; rollback load failed";
			out.ResultPhase = PluginReloadResult::Phase::Failed;
			return status;
		}

		RestoreInstances(*record, context, scene, pendingIt->second, out);
		out.RollbackPath = rollbackPath.string();
		out.RolledBack = true;
		out.ResultPhase = PluginReloadResult::Phase::RolledBack;
		out.Message += "; rolled back to the previous DLL copy ("
			+ std::to_string(out.InstancesRestored) + " instance(s) restored)";
		DiscardPendingReload(id);
		Log(WePluginLogWarn, "reload rolled back id=" + id + " path=" + rollbackPath.string());
		return status;
	}
}
