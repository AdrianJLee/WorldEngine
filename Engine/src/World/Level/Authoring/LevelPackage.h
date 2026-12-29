#pragma once

#include "World/Core/Core.h"
#include "World/Core/Export.h"
#include "World/Level/Authoring/EntityDescriptor.h"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace World
{
	class Scene;
	class WorldContext;
}

namespace World::Level
{
	struct DataLayerDefinition
	{
		uint32_t LayerMask{ 1 };
		std::string Name;
		bool DefaultActive{ true };
	};

	//
	//
	WLD_API bool NormalizeDataLayers(std::vector<DataLayerDefinition>& layers);

	WLD_API uint32_t NextFreeLayerMask(const std::vector<DataLayerDefinition>& layers);

	WLD_API bool IsMaskCoveredByLayers(uint32_t mask, const std::vector<DataLayerDefinition>& layers);

	//
	enum class PartitionGridPlane : uint8_t
	{
		HorizontalXZ = 0,
		VerticalXY = 1,
		VerticalZY = 2,
		Isometric = 3,
		Full3D = 4,
	};

	struct LevelPartitionSettings
	{
		uint32_t GridCellSize{ 64 };
		PartitionGridPlane GridPlane{ PartitionGridPlane::HorizontalXZ };
		float StreamingRadius{ 128.0f };

		bool IsDefault() const
		{
			return GridCellSize == 64 &&
			       GridPlane == PartitionGridPlane::HorizontalXZ &&
			       std::abs(StreamingRadius - 128.0f) < 1e-3f;
		}
	};

	struct LevelWorldSettings
	{
		bool HasGravityOverride{ false };
		float Gravity{ -9.81f };
		bool PhysicsDebug{ false };
		std::string LevelScript;
		std::string UiEntry;

		bool IsDefault() const { return !HasGravityOverride && !PhysicsDebug && LevelScript.empty() && UiEntry.empty(); }
	};

	//
	//
	class WLD_API LevelPackage
	{
	public:
		static constexpr const char* EntryExtension = ".wlevel";
		static constexpr const char* LevelsDirName = "levels";
		static constexpr const char* ScenesDirName = "scenes";

		LevelPackage();
		~LevelPackage();

		LevelPackage(LevelPackage&& other) noexcept;
		LevelPackage& operator=(LevelPackage&& other) noexcept;
		LevelPackage(const LevelPackage&) = delete;
		LevelPackage& operator=(const LevelPackage&) = delete;

		const std::string& GetId() const;
		void SetId(const std::string& id);

		const std::string& GetName() const;
		void SetName(const std::string& name);

		const LevelPartitionSettings& GetPartitionSettings() const;
		void SetPartitionSettings(const LevelPartitionSettings& settings);

		uint32_t GetGridCellSize() const;
		void SetGridCellSize(uint32_t size);

		const LevelWorldSettings& GetWorld() const;
		LevelWorldSettings& GetWorld();

		const std::vector<DataLayerDefinition>& GetDataLayers() const;
		std::vector<DataLayerDefinition>& GetDataLayers();

		size_t GetEntityCount() const;
		const EntityDescriptor& GetEntity(size_t index) const;
		EntityDescriptor& GetMutableEntity(size_t index);
		void AddEntity(const EntityDescriptor& entity);
		const EntityDescriptor* FindEntity(uint64_t entityUuid) const;

		const std::filesystem::path& GetEntryPath() const { return m_EntryPath; }
		void SetEntryPath(const std::filesystem::path& entryPath) { m_EntryPath = entryPath; }
		std::filesystem::path ContentDir() const;

		bool Save(const std::filesystem::path& entryPath, std::string* outError = nullptr,
			const std::string& expectedVersion = {});
		// Content versions include sorted entity names and bytes, independent of timestamps.
		static std::string DiskVersion(const std::filesystem::path& entryPath, const std::string& id = {});
		const std::string& LoadedVersion() const;
		bool SaveEntry(std::string* outError = nullptr) const;
		bool LoadEntry(const std::filesystem::path& entryPath, std::string* outError = nullptr);
		bool Load(const std::filesystem::path& entryPath, std::string* outError = nullptr);
		bool LoadWithProgress(const std::filesystem::path& entryPath,
			std::atomic<size_t>* outDone, std::atomic<size_t>* outTotal,
			std::string* outError = nullptr);

		static bool CreateEmpty(WorldContext& context, const std::filesystem::path& entryPath,
			const std::string& id, std::string* error = nullptr);

		void CaptureFromScene(Scene& scene, const std::string& levelName, uint32_t gridCellSize);

		struct InstantiateState
		{
			Ref<Scene> TargetScene;
			std::filesystem::path ContentRoot;
			size_t PrefabIndex = 0;
			size_t EntityIndex = 0;
			bool PrefabsDone = false;
			bool Finalized = false;
		};

		bool BeginInstantiate(WorldContext& context, InstantiateState& outState) const;
		bool StepInstantiate(InstantiateState& state, size_t maxEntitiesPerStep, double maxMilliseconds) const;
		Ref<Scene> Instantiate(WorldContext& context) const;

	private:
		bool WriteEntry(const std::filesystem::path& path, std::string* outError) const;
		bool SaveFiles(const std::filesystem::path& entry, bool entryOnly,
			const std::string& expectedVersion, std::string* outError) const;
		struct Impl;
		std::unique_ptr<Impl> m_Impl;
		std::filesystem::path m_EntryPath;
	};
}
