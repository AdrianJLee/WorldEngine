#include "Document/EditorDocument.h"

#include "World/Core/Application.h"
#include "World/Core/Log.h"
#include "World/Level/Authoring/LevelCatalog.h"
#include "World/Scene/Components.h"
#include "World/Scene/Entity.h"
#include "World/Scene/Scene.h"
#include "World/Scene/SceneSerializer.h"

#include <unordered_map>

namespace World
{
	EditorDocument::EditorDocument(WorldContext& context)
		: m_Context(&context), m_Scene(CreateRef<Scene>(context))
	{
	}

	bool EditorDocument::AdoptLoadedLevel(const std::filesystem::path& path,
		const Level::LevelPackage& package, const Ref<Scene>& scene)
	{
		if (!scene || path.empty())
		{
			m_LastError = "Cannot adopt empty level or scene.";
			return false;
		}
		m_Scene = scene;
		m_Path = path;
		m_LevelPackagePath = path;
		m_DataLayers = package.GetDataLayers();
		m_PartitionSettings = package.GetPartitionSettings();
		m_Dirty = false;
		m_LastError.clear();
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
				Ref<Scene> newScene = package.Instantiate(*m_Context);

				m_Scene = newScene;
				m_Path = path;
				m_LevelPackagePath = path;
				m_DataLayers = package.GetDataLayers();
				m_PartitionSettings = package.GetPartitionSettings();
				m_Dirty = false;
				m_LastError.clear();
				WLD_CORE_INFO("[level] Level loaded: {0} ({1} entities, {2} data layers)",
					path.u8string(), package.GetEntityCount(), m_DataLayers.size());
				return true;
			}
			m_LastError = err;
			WLD_CORE_WARN("Level entry '{0}' rejected: {1}", path.u8string(), err);
			return false;
		}

		Ref<Scene> newScene = CreateRef<Scene>(*m_Context);
		SceneSerializer serializer(newScene);
		if (!serializer.Deserialize(path.string()))
		{
			m_LastError = serializer.GetLastError().empty()
				? "Failed to load: " + path.string()
				: serializer.GetLastError();
			return false;
		}

		m_Scene = newScene;
		m_Path = path;
		m_LevelPackagePath.clear();
		m_DataLayers.clear();
		m_PartitionSettings = Level::LevelPartitionSettings{};
		m_Dirty = false;
		m_LastError.clear();
		return true;
	}

	bool EditorDocument::SaveTo(const std::filesystem::path& path)
	{
		if (path.empty())
		{
			m_LastError = "Cannot save: empty path.";
			return false;
		}

		const bool wantsLevel = (path.extension() == Level::LevelPackage::EntryExtension)
			|| IsLevelPackage();

		if (wantsLevel)
		{
			const std::filesystem::path entryPath = path;

			std::unordered_map<uint64_t, uint64_t> chunkIds;
			Level::LevelPackage package;
			package.SetId(entryPath.stem().string());
			std::string displayName = package.GetId();
			if (std::filesystem::exists(entryPath))
			{
				Level::LevelPackage existing;
				std::string existingError;
				if (existing.Load(entryPath, &existingError))
				{
					// An in-place save keeps the catalog title. Save As starts with the new stem.
					std::error_code ec;
					if (IsLevelPackage() && std::filesystem::equivalent(m_LevelPackagePath, entryPath, ec))
						displayName = existing.GetName();
					for (size_t i = 0; i < existing.GetEntityCount(); ++i)
						chunkIds[existing.GetEntity(i).EntityUUID] = existing.GetEntity(i).ChunkID;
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
			if (!package.Save(entryPath, &err))
			{
				m_LastError = "Failed to save level: " + err;
				return false;
			}

			m_Path = entryPath;
			m_LevelPackagePath = entryPath;
			m_DataLayers = package.GetDataLayers();
			m_Dirty = false;
			m_LastError.clear();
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
		m_Dirty = false;
		m_LastError.clear();
		return true;
	}

	bool EditorDocument::SaveDataLayers(std::string* error)
	{
		if (!IsLevelPackage())
		{
			if (error) *error = "the open document is not a level (no data layers to save)";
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
		return true;
	}

	bool EditorDocument::SavePartitionSettings(std::string* error)
	{
		if (!IsLevelPackage())
		{
			if (error) *error = "current document is not a level package.";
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
		m_DataLayers.clear();
		m_PartitionSettings = Level::LevelPartitionSettings{};
		m_Dirty = false;
		m_LastError.clear();
	}
}
