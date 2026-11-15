#pragma once

//

#include <entt.hpp>

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace World::Gameplay
{
	using PrefabLocalId = uint64_t;

	struct PrefabReparentRecord
	{
		PrefabLocalId TargetLocalId = 0;
		uint64_t NewParentUuid = 0;
	};

	struct PrefabStructuralOverrides
	{
		std::vector<PrefabLocalId> Tombstones;
		std::vector<PrefabReparentRecord> Reparented;
		std::vector<uint64_t> AddedEntities;
	};

	struct PrefabInstanceRecord
	{
		uint32_t Version = 1;
		std::string PrefabPath;
		entt::entity Root = entt::null;
		std::unordered_map<uint32_t, std::vector<std::string>> Overrides;
		bool SparsePlacement = false;

		std::unordered_map<PrefabLocalId, uint64_t> EntityMapping;
		std::unordered_map<PrefabLocalId, std::unordered_map<std::string, std::string>> PropertyOverrides;
		PrefabStructuralOverrides StructuralOverrides;

		bool IsValid() const { return Root != entt::null; }
	};

	struct PendingPrefabInstanceRecord
	{
		uint32_t Version = 1;
		std::string PrefabPath;
		uint64_t RootUuid = 0;
		std::vector<std::pair<uint64_t, std::vector<std::string>>> Overrides;
		std::vector<uint64_t> EntityUuids;

		std::unordered_map<PrefabLocalId, uint64_t> EntityMapping;
		std::unordered_map<PrefabLocalId, std::unordered_map<std::string, std::string>> PropertyOverrides;
		PrefabStructuralOverrides StructuralOverrides;
	};
}
