#pragma once

#include "World/Core/Core.h"
#include "World/Level/Authoring/LevelPackage.h"

#include <filesystem>
#include <future>
#include <unordered_map>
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
		void MarkDirty() { m_Dirty = true; ++m_Revision; }
		uint64_t Revision() const { return m_Revision; }
		const std::string& BaselineVersion() const { return m_BaselineVersion; }
		std::string DiskVersion() const;
		bool DiskChanged() const;
		bool PollDiskChange();
		bool AcceptDiskVersion(const std::string& expected);
		void AttachPrefab(const Ref<Scene>& scene, const std::filesystem::path& path,
			const std::string& version, bool dirty);
		void MarkSaved(const std::string& version);
		std::string TakeSaveVersion()
		{
			auto expected = m_OverwriteVersion.empty() ? m_BaselineVersion : m_OverwriteVersion;
			m_OverwriteVersion.clear();
			return expected;
		}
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
		struct Difference { std::string Field, Local, Disk; };
		std::vector<Difference> Compare(const EditorDocument& disk) const;
		bool SaveLocalCopy(const std::filesystem::path& path, std::string& error) const;
		bool SaveTo(const std::filesystem::path& path, bool createNewOnly = false);
		void New();

	private:
		WorldContext* m_Context = nullptr;
		Ref<Scene> m_Scene;
		std::filesystem::path m_Path;
		bool m_Dirty = false;
		uint64_t m_Revision = 0;
		std::string m_BaselineVersion, m_LevelId, m_LevelName, m_OverwriteVersion;
		struct VersionCheck
		{
			std::filesystem::path Path;
			std::string Id, Baseline, Observed;
		};
		std::future<VersionCheck> m_DiskCheck;
		std::string m_LastError;

		std::filesystem::path m_LevelPackagePath;
		std::unordered_map<uint64_t, uint64_t> m_ChunkIds;
		std::vector<Level::DataLayerDefinition> m_DataLayers;
		Level::LevelPartitionSettings m_PartitionSettings;
	};
}
