#pragma once

#include "World/Core/Export.h"
#include "World/Scene/Scene.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <utility>

namespace World::Gameplay
{
	struct SaveHeader
	{
		std::string ProjectId;
		uint32_t Version = 1;
		std::string LevelId;
		uint64_t Timestamp = 0;
		std::string SceneMode;
	};

	struct SaveSlotInfo
	{
		uint32_t Slot = 0;
		SaveHeader Header;
		bool Valid = false;
		std::string Error;
	};

	struct SaveLoadReport
	{
		uint32_t EntitiesUpdated = 0;
		uint32_t EntitiesCreated = 0;
		uint32_t ComponentsApplied = 0;
		uint32_t ComponentsFailed = 0;
		uint32_t ReferencesMissing = 0;
	};

	class WLD_API SaveService
	{
	public:
		static constexpr uint32_t CurrentVersion = 1;

		using SceneProvider = std::function<Scene*()>;
		using MigrationFn = std::function<bool(uint32_t fromVersion, void* root)>;

		SaveService(std::string projectId, SceneProvider scene);
		SaveService(std::string projectId, SceneProvider scene, std::filesystem::path userRoot);

		// Authoring hosts opt into strict matching before any globals or entities are changed.
		using SourceProvider = std::function<std::pair<std::string, std::string>()>;
		void SetSourceProvider(SourceProvider provider) { m_Source = std::move(provider); }
		bool MatchesSource(const SaveHeader& header) const;
		bool Save(uint32_t slot, const std::string& levelId = {});
		bool Load(uint32_t slot);
		bool Delete(uint32_t slot);
		std::vector<SaveSlotInfo> ListSaves() const;

		void RegisterMigration(uint32_t fromVersion, MigrationFn fn);
		void RegisterSaveTrait(const std::string& schemaTypeName);
		bool IsSaveTrait(const std::string& schemaTypeName) const;

		struct GlobalValue
		{
			enum class Kind : uint8_t { Int, Float, Bool, String };
			Kind Type = Kind::Int;
			int64_t Int = 0;
			double Float = 0.0;
			bool Bool = false;
			std::string String;
		};
		void SetGlobal(const std::string& key, GlobalValue value);
		bool TryGetGlobal(const std::string& key, GlobalValue* out) const;
		void ClearGlobals() { m_Globals.clear(); }

		const std::filesystem::path& GetSaveRoot() const { return m_SaveRoot; }
		std::filesystem::path GetSlotPath(uint32_t slot) const;
		const std::string& GetLastError() const { return m_LastError; }
		const SaveLoadReport& GetLastLoadReport() const { return m_LastLoadReport; }

	private:
		bool WriteDocument(uint32_t slot, const std::string& levelId);
		bool ApplyDocument(uint32_t slot);

		std::string m_ProjectId;
		SceneProvider m_Scene;
		SourceProvider m_Source;
		std::filesystem::path m_SaveRoot;
		std::map<std::string, GlobalValue> m_Globals;
		std::unordered_map<uint32_t, MigrationFn> m_Migrations;
		std::unordered_set<std::string> m_SaveTraits;
		SaveLoadReport m_LastLoadReport;
		mutable std::string m_LastError;
	};
}
