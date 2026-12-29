#include "Document/EditorDocument.h"

#include "World/Core/Application.h"
#include "World/Core/Log.h"
#include "World/Level/Authoring/LevelCatalog.h"
#include "World/Gameplay/Prefab/Prefab.h"
#include "World/Core/StringPool.h"
#include <map>
#include <set>
#include <yaml-cpp/yaml.h>
#include "World/Scene/Components.h"
#include "World/Scene/Entity.h"
#include "World/Scene/Scene.h"
#include "World/Scene/SceneSerializer.h"

#include <unordered_map>
#include <chrono>

namespace World
{
	EditorDocument::EditorDocument(WorldContext& context)
		: m_Context(&context), m_Scene(CreateRef<Scene>(context))
	{
	}

	std::string EditorDocument::DiskVersion() const
	{
		return HasPath() ? Level::LevelPackage::DiskVersion(m_Path, m_LevelId) : std::string();
	}

	bool EditorDocument::DiskChanged() const
	{
		return HasPath() && !m_BaselineVersion.empty() && DiskVersion() != m_BaselineVersion;
	}

	bool EditorDocument::PollDiskChange()
	{
		if (!HasPath() || m_BaselineVersion.empty()) return false;
		// Never walk a whole level on the UI thread while the user is editing.
		// The worker holds only immutable path/version data, never a scene or this.
		if (m_DiskCheck.valid())
		{
			if (m_DiskCheck.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return false;
			const auto result = m_DiskCheck.get();
			if (result.Path == m_Path && result.Id == m_LevelId && result.Baseline == m_BaselineVersion
				&& result.Observed != m_BaselineVersion) return true;
		}
		VersionCheck request { m_Path, m_LevelId, m_BaselineVersion, {} };
		try
		{
			m_DiskCheck = std::async(std::launch::async, [check = std::move(request)]() mutable
			{
				check.Observed = Level::LevelPackage::DiskVersion(check.Path, check.Id);
				return check;
			});
		}
		catch (const std::system_error&) { return DiskChanged(); }
		return false;
	}

	bool EditorDocument::AcceptDiskVersion(const std::string& expected)
	{
		m_OverwriteVersion.clear();
		if (expected.empty() || expected == "unreadable" || expected != DiskVersion())
		{
			m_LastError = "The disk version changed again. Compare before overwriting.";
			return false;
		}
		m_OverwriteVersion = expected;
		return true;
	}

	void EditorDocument::MarkSaved(const std::string& version)
	{
		m_BaselineVersion = version;
		m_OverwriteVersion.clear();
		m_Dirty = false;
		++m_Revision;
		m_LastError.clear();
	}

	void EditorDocument::AttachPrefab(const Ref<Scene>& scene, const std::filesystem::path& path,
		const std::string& version, bool dirty)
	{
		m_Scene = scene;
		m_Path = path;
		m_LevelPackagePath.clear();
		m_ChunkIds.clear();
		m_LevelId.clear();
		m_LevelName.clear();
		m_DataLayers.clear();
		m_PartitionSettings = {};
		MarkSaved(version);
		m_Dirty = dirty;
	}

	bool EditorDocument::AdoptLoadedLevel(const std::filesystem::path& path,
		const Level::LevelPackage& package, const Ref<Scene>& scene)
	{
		if (!scene || path.empty())
		{
			m_LastError = "Cannot adopt empty level or scene.";
			return false;
		}
		if (package.LoadedVersion().empty() ||
			Level::LevelPackage::DiskVersion(path, package.GetId()) != package.LoadedVersion())
		{
			m_LastError = "Level changed while opening. Retry to load the latest version.";
			return false;
		}
		m_Scene = scene;
		m_Path = path;
		m_LevelPackagePath = path;
		m_LevelId = package.GetId();
		m_LevelName = package.GetName();
		m_ChunkIds.clear();
		for (size_t i = 0; i < package.GetEntityCount(); ++i)
			m_ChunkIds.emplace(package.GetEntity(i).EntityUUID, package.GetEntity(i).ChunkID);
		m_DataLayers = package.GetDataLayers();
		m_PartitionSettings = package.GetPartitionSettings();
		MarkSaved(package.LoadedVersion());
		WLD_CORE_INFO("[level] Level loaded: {0} ({1} entities, {2} data layers)",
			path.u8string(), package.GetEntityCount(), m_DataLayers.size());
		return true;
	}

	bool EditorDocument::LoadFromFile(const std::filesystem::path& path)
	{
		if (path.empty())
		{
			m_LastError = "Cannot load: empty path.";
			return false;
		}

		if (path.extension() == Level::LevelPackage::EntryExtension)
		{
			Level::LevelPackage package;
			std::string err;
			if (package.Load(path, &err))
			{
				return AdoptLoadedLevel(path, package, package.Instantiate(*m_Context));
			}
			m_LastError = err;
			WLD_CORE_WARN("Level entry '{0}' rejected: {1}", path.u8string(), err);
			return false;
		}

		const auto version = Level::LevelPackage::DiskVersion(path);
		Ref<Scene> newScene = CreateRef<Scene>(*m_Context);
		SceneSerializer serializer(newScene);
		try
		{
			if (serializer.Deserialize(path.string()) && version != "unreadable"
				&& version == Level::LevelPackage::DiskVersion(path))
			{
				AttachPrefab(newScene, path, version, false);
				return true;
			}
		}
		catch (const std::exception& exception)
		{
			m_LastError = exception.what();
			return false;
		}
		m_LastError = serializer.GetLastError().empty()
			? "Failed to load: " + path.string() : serializer.GetLastError();
		return false;
	}

	std::vector<EditorDocument::Difference> EditorDocument::Compare(const EditorDocument& disk) const
	{
		using Values = std::map<std::string, std::string>;
		struct Object { std::string Title, Yaml; uint64_t ParentId = 0, ChunkId = 0; };
		using Objects = std::map<uint64_t, Object>;
		auto collect = [](const EditorDocument& document)
		{
			Objects objects;
			const auto& scene = document.GetScene();
			const auto& registry = scene->GetRegistry();
			for (const auto handle : registry.view<UUIDComponent>())
			{
				const auto uuid = static_cast<uint64_t>(registry.get<UUIDComponent>(handle).ID);
				auto& object = objects[uuid];
				if (const auto it = document.m_ChunkIds.find(uuid); it != document.m_ChunkIds.end()) object.ChunkId = it->second;
				const auto* link = registry.try_get<HierarchyComponent>(handle);
				if (link && registry.valid(link->Parent))
					if (const auto* parent = registry.try_get<UUIDComponent>(link->Parent))
						object.ParentId = static_cast<uint64_t>(parent->ID);
				if (const auto* tag = registry.try_get<TagComponent>(handle))
					object.Title = StringPool::Get().NameOf(tag->Tag);
				std::string error;
				if (!SceneSerializer::SerializeEntityDocumentToYaml(Entity(scene.get(), handle), &object.Yaml, &error))
					throw std::runtime_error(error);
			}
			return objects;
		};
		auto fields = [](const Object& object)
		{
			Values values;
			const auto entity = YAML::Load(object.Yaml)["Entities"][0];
			for (const auto& component : entity)
			{
				const auto type = component.first.as<std::string>();
				const auto prefix = type.rfind("World::", 0) == 0 ? type.substr(7) : type;
				if (!component.second.IsMap() || component.second.size() == 0)
					values[prefix] = YAML::Dump(component.second);
				else
					for (const auto& item : component.second)
						values[prefix + "." + item.first.as<std::string>()] = YAML::Dump(item.second);
			}
			values["HierarchyComponent.Parent"] = std::to_string(object.ParentId);
			values["ChunkID"] = std::to_string(object.ChunkId);
			return values;
		};
		auto metadata = [](const EditorDocument& document)
		{
			Values values;
			values["Level.Id"] = document.m_LevelId;
			values["Level.Name"] = document.m_LevelName;
			const auto& world = document.GetScene()->GetWorldSettings();
			values["World.Gravity"] = world.HasGravityOverride() ? std::to_string(world.Gravity) : "default";
			values["World.PhysicsDebug"] = world.PhysicsDebug ? "true" : "false";
			values["World.Script"] = world.LevelScript;
			values["World.UI"] = world.UiEntry;
			const auto& partition = document.GetPartitionSettings();
			values["Partition.CellSize"] = std::to_string(partition.GridCellSize);
			values["Partition.GridPlane"] = std::to_string(static_cast<int>(partition.GridPlane));
			values["Partition.StreamingRadius"] = std::to_string(partition.StreamingRadius);
			for (const auto& layer : document.GetDataLayers())
				values["Layer " + std::to_string(layer.LayerMask)] = layer.Name + (layer.DefaultActive ? " (on)" : " (off)");
			return values;
		};
		std::vector<Difference> result;
		auto append = [&](const std::string& prefix, const Values& left, const Values& right)
		{
			std::set<std::string> names;
			for (const auto& value : left) names.insert(value.first);
			for (const auto& value : right) names.insert(value.first);
			for (const auto& name : names)
			{
				const auto local = left.find(name), remote = right.find(name);
				if (local == left.end() || remote == right.end() || local->second != remote->second)
					result.push_back({ prefix + name, local == left.end() ? "—" : local->second,
						remote == right.end() ? "—" : remote->second });
			}
		};
		append({}, metadata(*this), metadata(disk));
		const auto local = collect(*this);
		const auto remote = collect(disk);
		for (const auto& [id, object] : local)
		{
			const auto found = remote.find(id);
			const auto label = object.Title + " [" + std::to_string(id) + "]";
			if (found == remote.end()) result.push_back({ label, object.Title, "—" });
			else if (found->second.Yaml != object.Yaml || found->second.ParentId != object.ParentId
				|| found->second.ChunkId != object.ChunkId)
				append(label + "  /  ", fields(object), fields(found->second));
		}
		for (const auto& [id, object] : remote)
			if (!local.count(id)) result.push_back({ object.Title + " [" + std::to_string(id) + "]", "—", object.Title });
		return result;
	}

	bool EditorDocument::SaveLocalCopy(const std::filesystem::path& path, std::string& error) const
	{
		if (!HasPath() || path.empty() || path.extension() != m_Path.extension()
			|| Level::LevelPackage::DiskVersion(path) != "missing")
		{
			error = "Choose a new file with the same extension. Existing files are kept.";
			return false;
		}
		if (IsLevelPackage())
		{
			EditorDocument copy(*m_Context);
			copy.m_Scene = m_Scene;
			copy.m_ChunkIds = m_ChunkIds;
			copy.m_DataLayers = m_DataLayers;
			copy.m_PartitionSettings = m_PartitionSettings;
			if (copy.SaveTo(path, true)) return true;
			error = copy.GetLastError();
			return false;
		}
		const auto& registry = m_Scene->GetRegistry();
		entt::entity root = entt::null;
		for (auto handle : registry.view<UUIDComponent>())
		{
			const auto* parent = registry.try_get<HierarchyComponent>(handle);
			if (parent && registry.valid(parent->Parent)) continue;
			if (root != entt::null) { error = "A prefab must have a single root."; return false; }
			root = handle;
		}
		if (m_Path.extension() != ".wprefab" || root == entt::null)
		{
			error = "Cannot save this document as a prefab.";
			return false;
		}
		return Gameplay::SaveFromScene(*m_Scene, Entity(m_Scene.get(), root), path, &error, "missing");
	}

	bool EditorDocument::SaveTo(const std::filesystem::path& path, bool createNewOnly)
	{
		if (path.empty())
		{
			m_LastError = "Cannot save: empty path.";
			return false;
		}

		std::error_code pathError;
		const bool inPlace = HasPath() && (path.lexically_normal() == m_Path.lexically_normal()
			|| std::filesystem::equivalent(path, m_Path, pathError));
		const std::string expected = createNewOnly ? "missing" : inPlace
			? (m_OverwriteVersion.empty() ? m_BaselineVersion : m_OverwriteVersion)
			: Level::LevelPackage::DiskVersion(path,
				path.extension() == Level::LevelPackage::EntryExtension ? path.stem().u8string() : std::string());
		m_OverwriteVersion.clear(); // consent applies to one attempt and one exact disk version.
		if (expected == "unreadable" || (inPlace && expected != DiskVersion()))
		{
			m_LastError = "External changes detected. Compare versions or save a copy: " + path.u8string();
			return false;
		}
		const bool wantsLevel = (path.extension() == Level::LevelPackage::EntryExtension)
			|| IsLevelPackage();

		if (wantsLevel)
		{
			const std::filesystem::path entryPath = path;

			auto chunkIds = m_ChunkIds;
			Level::LevelPackage package;
			package.SetId(inPlace && !m_LevelId.empty() ? m_LevelId : entryPath.stem().u8string());
			std::string displayName = package.GetId();
			if (std::filesystem::exists(entryPath, pathError))
			{
				if (createNewOnly)
				{
					m_LastError = "Target already exists: " + entryPath.u8string();
					return false;
				}
				Level::LevelPackage existing;
				std::string existingError;
				if (!existing.Load(entryPath, &existingError))
				{
					m_LastError = "Cannot overwrite unreadable level: " + existingError;
					return false;
				}
				{
					// An in-place save keeps the catalog title. Save As starts with the new stem.
					std::error_code ec;
					if (IsLevelPackage() && std::filesystem::equivalent(m_LevelPackagePath, entryPath, ec))
						displayName = m_LevelName.empty() ? existing.GetName() : m_LevelName;
					if (!inPlace)
						for (size_t i = 0; i < existing.GetEntityCount(); ++i)
							chunkIds.try_emplace(existing.GetEntity(i).EntityUUID, existing.GetEntity(i).ChunkID);
				}
			}

			package.SetEntryPath(entryPath);
			package.SetPartitionSettings(m_PartitionSettings);
			package.CaptureFromScene(*m_Scene, displayName, m_PartitionSettings.GridCellSize);
			if (!m_DataLayers.empty())
				package.GetDataLayers() = m_DataLayers;
			else
				package.GetDataLayers().push_back({ 1u, "Base_World", true });

			for (size_t i = 0; i < package.GetEntityCount(); ++i)
			{
				Level::EntityDescriptor& descriptor = package.GetMutableEntity(i);
				if (const auto it = chunkIds.find(descriptor.EntityUUID); it != chunkIds.end())
					descriptor.ChunkID = it->second;
			}

			std::string err;
			if (!package.Save(entryPath, &err, expected))
			{
				m_LastError = "Failed to save level: " + err;
				return false;
			}

			m_Path = entryPath;
			m_LevelPackagePath = entryPath;
			m_DataLayers = package.GetDataLayers();
			m_LevelId = package.GetId();
			m_LevelName = package.GetName();
			m_ChunkIds.clear();
			for (size_t i = 0; i < package.GetEntityCount(); ++i)
				m_ChunkIds.emplace(package.GetEntity(i).EntityUUID, package.GetEntity(i).ChunkID);
			MarkSaved(package.LoadedVersion());
			WLD_CORE_INFO("[level] Level saved: {0} ({1} entities)", entryPath.u8string(), package.GetEntityCount());
			return true;
		}

		SceneSerializer serializer(m_Scene);
		if (!serializer.Serialize(path.string()))
		{
			m_LastError = serializer.GetLastError().empty()
				? "Failed to save: " + path.string()
				: serializer.GetLastError();
			return false;
		}

		m_Path = path;
		MarkSaved(DiskVersion());
		return true;
	}

	bool EditorDocument::SaveDataLayers(std::string* error)
	{
		if (!IsLevelPackage())
		{
			if (error) *error = "the open document is not a level (no data layers to save)";
			return false;
		}

		if (DiskChanged())
		{
			if (error) *error = "Level changed on disk. Compare versions before editing its manifest.";
			return false;
		}
		Level::LevelPackage package;
		std::string packageError;
		if (!package.LoadEntry(m_LevelPackagePath, &packageError))
		{
			if (error) *error = "level manifest could not be reopened: " + packageError;
			return false;
		}
		package.GetDataLayers() = m_DataLayers;
		if (!package.SaveEntry(&packageError))
		{
			if (error) *error = "level manifest could not be written: " + packageError;
			return false;
		}

		m_DataLayers = package.GetDataLayers();
		m_BaselineVersion = DiskVersion();
		++m_Revision;
		return true;
	}

	bool EditorDocument::SavePartitionSettings(std::string* error)
	{
		if (!IsLevelPackage())
		{
			if (error) *error = "current document is not a level package.";
			return false;
		}

		if (DiskChanged())
		{
			if (error) *error = "Level changed on disk. Compare versions before editing its manifest.";
			return false;
		}
		Level::LevelPackage package;
		std::string packageError;
		if (!package.LoadEntry(m_LevelPackagePath, &packageError))
		{
			if (error) *error = "level manifest could not be reopened: " + packageError;
			return false;
		}
		package.SetPartitionSettings(m_PartitionSettings);
		if (!package.SaveEntry(&packageError))
		{
			if (error) *error = "level manifest could not be written: " + packageError;
			return false;
		}
		m_BaselineVersion = DiskVersion();
		++m_Revision;
		WLD_CORE_INFO("[level] Spatial partition settings saved to manifest: {0} (CellSize={1}, Plane={2})",
			m_LevelPackagePath.u8string(), m_PartitionSettings.GridCellSize,
			m_PartitionSettings.GridPlane == Level::PartitionGridPlane::VerticalXY ? "VerticalXY" : "HorizontalXZ");
		return true;
	}

	void EditorDocument::New()
	{
		m_Scene = CreateRef<Scene>(*m_Context);
		m_Path.clear();
		m_LevelPackagePath.clear();
		m_ChunkIds.clear();
		m_DataLayers.clear();
		m_PartitionSettings = Level::LevelPartitionSettings{};
		m_LevelId.clear();
		m_LevelName.clear();
		MarkSaved({});
	}
}
