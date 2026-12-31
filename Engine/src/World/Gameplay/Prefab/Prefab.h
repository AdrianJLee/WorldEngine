#pragma once

#include "World/Core/Export.h"
#include "World/Gameplay/Prefab/PrefabTypes.h"
#include "World/Scene/Entity.h"
#include "World/Scene/Scene.h"

#include <cstdint>
#include <filesystem>
#include <string>
#include <unordered_map>
#include <vector>

namespace World::Gameplay
{
	struct PrefabInstanceResult
	{
		Entity Root;
		uint32_t EntityCount = 0;
		bool IsValid() const { return Root.IsValid() && EntityCount > 0; }
	};

	//
	WLD_API PrefabInstanceResult Instantiate(const Scene& source, Entity sourceRoot,
		Scene& destination, entt::entity parent = entt::null);

	// Resolve editor logical paths under their mounted content root. Reject escapes.
	WLD_API std::filesystem::path ResolvePrefabPath(const std::string& logical);
	WLD_API bool SaveFromScene(Scene& source, Entity root,
		const std::filesystem::path& path, std::string* error = nullptr,
		const std::string& expectedVersion = {}, bool retainTemplateIds = false);
	WLD_API PrefabInstanceResult InstantiateFromFile(const std::filesystem::path& path,
		Scene& destination, entt::entity parent = entt::null);

	//
	WLD_API PrefabInstanceResult InstantiateFromFileWithIds(const std::filesystem::path& path,
		Scene& destination, entt::entity parent, const std::vector<uint64_t>& entityUuids);
	WLD_API PrefabInstanceResult InstantiateFromFileWithMapping(const std::filesystem::path& path,
		Scene& destination, entt::entity parent,
		std::unordered_map<PrefabLocalId, uint64_t>& inOutMapping,
		const std::vector<PrefabLocalId>& tombstones = {});

	// Load a sparse template and apply its local-ID overrides before merging the root
	// entity document. Ordinary and dense documents need no staging and return true.
	WLD_API bool StagePrefabDocument(Scene& destination, const std::string& documentYaml,
		const std::filesystem::path& contentRoot, std::string* error = nullptr);

	WLD_API void CollectTemplateLocalIds(const entt::registry& registry, entt::entity root,
		std::vector<PrefabLocalId>& outIds);

	WLD_API void FlattenInstanceSubtree(const entt::registry& registry, entt::entity root,
		std::vector<entt::entity>& out);


	WLD_API void MarkOverride(PrefabInstanceRecord& record, entt::entity entity, const std::string& field);
	WLD_API bool HasOverride(const PrefabInstanceRecord& record, entt::entity entity);
	WLD_API size_t GetOverrideCount(const PrefabInstanceRecord& record);
	WLD_API void ClearOverrides(PrefabInstanceRecord& record);

	WLD_API bool RevertInstance(PrefabInstanceRecord& record, Scene& scene);

	WLD_API bool ApplyPrefabChanges(PrefabInstanceRecord& record, Scene& scene, std::string* error = nullptr);
	WLD_API bool UnpackInstance(PrefabInstanceRecord& record);
	WLD_API bool CanRevert(const PrefabInstanceRecord& record, const Scene& scene);
}

