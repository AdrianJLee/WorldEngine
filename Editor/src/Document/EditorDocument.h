#pragma once

#include "World/Core/Core.h"
#include "World/Level/Authoring/LevelPackage.h"

#include <filesystem>
#include <string>
#include <vector>

namespace World
{
	class Scene;
	class WorldContext;

	//
	class EditorDocument
	{
	public:
		explicit EditorDocument(WorldContext& context);

		const Ref<Scene>& GetScene() const { return m_Scene; }
		const std::filesystem::path& GetPath() const { return m_Path; }
		bool HasPath() const { return !m_Path.empty(); }
		bool IsDirty() const { return m_Dirty; }
		void MarkDirty() { m_Dirty = true; }
		const std::string& GetLastError() const { return m_LastError; }
		void ClearError() { m_LastError.clear(); }

		bool IsLevelPackage() const { return !m_LevelPackagePath.empty(); }
		const Level::LevelPartitionSettings& GetPartitionSettings() const { return m_PartitionSettings; }
		Level::LevelPartitionSettings& MutablePartitionSettings() { return m_PartitionSettings; }
		bool SavePartitionSettings(std::string* error = nullptr);

		const std::vector<Level::DataLayerDefinition>& GetDataLayers() const { return m_DataLayers; }
		std::vector<Level::DataLayerDefinition>& MutableDataLayers() { return m_DataLayers; }
		bool SaveDataLayers(std::string* error = nullptr);

		bool LoadFromFile(const std::filesystem::path& path);
		bool AdoptLoadedLevel(const std::filesystem::path& path, const Level::LevelPackage& package, const Ref<Scene>& scene);
		bool SaveTo(const std::filesystem::path& path);
		void New();

	private:
		WorldContext* m_Context = nullptr;
		Ref<Scene> m_Scene;
		std::filesystem::path m_Path;
		bool m_Dirty = false;
		std::string m_LastError;

		std::filesystem::path m_LevelPackagePath;
		std::vector<Level::DataLayerDefinition> m_DataLayers;
		Level::LevelPartitionSettings m_PartitionSettings;
	};
}
