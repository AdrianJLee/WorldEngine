#include "wldpch.h"
#include "World/Gameplay/Prefab/Prefab.h"

#include "World/Core/Log.h"
#include "World/Utils/Paths.h"
#include "World/Level/Authoring/LevelPackage.h"
#include <stdexcept>
#include "World/Scene/Components.h"
#include "World/Scene/Hierarchy.h"
#include "World/Scene/MaterialSlotOverrides.h"
#include "World/Scene/SceneSerializer.h"

#include <memory>
#include <algorithm>
#include <unordered_set>

namespace World::Gameplay
{
	namespace
	{
		bool ReadPrefab(SceneSerializer& serializer, const std::filesystem::path& path)
		{
			if (path.empty()) return false;
			try { return serializer.Deserialize(path.generic_u8string()); }
			catch (const std::exception& exception)
			{
				WLD_CORE_ERROR("Invalid prefab '{0}': {1}", path.u8string(), exception.what());
				return false;
			}
		}

		entt::entity FindPrefabRoot(const Scene& scene)
		{
			const entt::registry& registry = scene.GetRegistry();
			for (const auto entity : registry.view<UUIDComponent>())
			{
				const auto* hierarchy = registry.try_get<HierarchyComponent>(entity);
				if (!hierarchy || hierarchy->Parent == entt::null || !registry.valid(hierarchy->Parent))
					return entity;
			}
			return entt::null;
		}
	}

	std::filesystem::path ResolvePrefabPath(const std::string& logical)
	{
		namespace fs = std::filesystem;
		if (logical.empty()) return {};
		try
		{
			const auto relative = fs::u8path(logical).lexically_normal();
			if (relative.has_root_path() || relative.empty() || *relative.begin() == ".."
				|| logical.find(':') != std::string::npos) return {};
			const auto name = relative.generic_u8string();
			const bool engine = name.rfind("engine/", 0) == 0 || name.rfind("Engine/", 0) == 0;
			const auto base = fs::weakly_canonical(engine ? Paths::EngineContentRoot() : Paths::AssetRoot());
			const auto target = fs::weakly_canonical(base / (engine ? fs::u8path(name.substr(7)) : relative));
			const auto inside = target.lexically_relative(base);
			if (base.empty() || inside.empty() || inside.has_root_path() || *inside.begin() == "..") return {};
			return target;
		}
		catch (const std::exception&) { return {}; }
	}

	bool SaveFromScene(Scene& source, Entity root, const std::filesystem::path& path,
		std::string* error, const std::string& expectedVersion, bool retainTemplateIds)
	{
		namespace fs = std::filesystem;
		fs::path stagedPath, backup;
		bool published = false, backedUp = false;
		std::string publishedVersion;
		try
		{
			if (!root.IsValid() || root.GetScene() != &source || path.empty())
				throw std::runtime_error("Invalid prefab root or path");
			const auto before = Level::LevelPackage::DiskVersion(path);
			if (before == "unreadable" || (!expectedVersion.empty() && before != expectedVersion))
				throw std::runtime_error("Prefab changed on disk. Reload or save a copy: " + path.u8string());
			const auto requireWritable = [&]()
			{
				const auto permissions = fs::status(path).permissions();
				if (permissions == fs::perms::unknown || (permissions & fs::perms::owner_write) == fs::perms::none)
					throw std::runtime_error("Read-only prefab: " + path.u8string());
			};
			if (before != "missing") requireWritable();

			const Ref<Scene> staging = CreateRef<Scene>(source.GetContext());
			const PrefabInstanceResult staged = Instantiate(source, root, *staging, entt::null);
			if (!staged.IsValid()) throw std::runtime_error("Failed to stage prefab subtree");
			std::vector<entt::entity> sourceOrder, stagingOrder;
			FlattenInstanceSubtree(source.GetRegistry(), static_cast<entt::entity>(root), sourceOrder);
			FlattenInstanceSubtree(staging->GetRegistry(), static_cast<entt::entity>(staged.Root), stagingOrder);
			if (sourceOrder.size() != stagingOrder.size()) throw std::runtime_error("Incomplete prefab subtree");
			// Sibling iteration order may differ after cloning. Match the actual
			// source UUID captured at the time each entity was copied.
			std::unordered_map<uint64_t, entt::entity> stagedBySource;
			for (auto handle : stagingOrder)
				stagedBySource.emplace(MaterialSlotStorage::TemplateId(Entity(staging.get(), handle)), handle);
			for (size_t i = 0; i < sourceOrder.size(); ++i)
			{
				const auto* uuid = source.GetRegistry().try_get<UUIDComponent>(sourceOrder[i]);
				if (!uuid || !stagedBySource.count(static_cast<uint64_t>(uuid->ID)))
					throw std::runtime_error("Incomplete prefab clone mapping");
				stagingOrder[i] = stagedBySource.at(static_cast<uint64_t>(uuid->ID));
			}

			// Applying an instance must retain the template-local IDs used by placed instances.
			std::vector<PrefabLocalId> ids;
			if (retainTemplateIds)
			{
				auto original = CreateRef<Scene>(source.GetContext());
				SceneSerializer reader(original);
				if (!reader.Deserialize(path.string())) throw std::runtime_error(reader.GetLastError());
				CollectTemplateLocalIds(original->GetRegistry(), FindPrefabRoot(*original), ids);
				if (ids.size() != sourceOrder.size())
					throw std::runtime_error("Prefab structure changed. Export this subtree as a separate asset.");
				if (const auto* instance = source.FindPrefabInstance(static_cast<entt::entity>(root));
					instance && !instance->EntityMapping.empty())
				{
					std::unordered_map<uint64_t, PrefabLocalId> byInstance;
					for (const auto& [local, placed] : instance->EntityMapping) byInstance.emplace(placed, local);
					const auto rootId = ids.front();
					const std::unordered_set<PrefabLocalId> existing(ids.begin(), ids.end());
					for (size_t i = 0; i < sourceOrder.size(); ++i)
					{
						const auto* uuid = source.GetRegistry().try_get<UUIDComponent>(sourceOrder[i]);
						const auto found = uuid ? byInstance.find(static_cast<uint64_t>(uuid->ID)) : byInstance.end();
						if (found == byInstance.end() || !existing.count(found->second) || (i == 0 && found->second != rootId))
							throw std::runtime_error("Prefab mapping changed. Resolve the instance structure before applying.");
						ids[i] = found->second;
					}
				}
			}
			else
				CollectTemplateLocalIds(source.GetRegistry(), static_cast<entt::entity>(root), ids);
			std::unordered_set<uint64_t> unique;
			for (size_t i = 0; i < stagingOrder.size(); ++i)
			{
				if (!ids[i] || !unique.insert(ids[i]).second) throw std::runtime_error("Missing or duplicate prefab UUID");
				staging->GetRegistry().emplace_or_replace<UUIDComponent>(stagingOrder[i], UUID(ids[i]));
			}
			staging->GetWorldSettings() = Scene::WorldSettings {};
			const auto suffix = ".save-" + std::to_string(static_cast<uint64_t>(UUID()));
			stagedPath = path;
			stagedPath += suffix;
			backup = stagedPath;
			backup += ".previous";
			SceneSerializer serializer(staging);
			if (!serializer.Serialize(stagedPath.string())) throw std::runtime_error(serializer.GetLastError());

			auto verify = [&](const fs::path& file)
			{
				auto check = CreateRef<Scene>(source.GetContext());
				SceneSerializer reader(check);
				if (!reader.Deserialize(file.string())) throw std::runtime_error(reader.GetLastError());
				std::vector<PrefabLocalId> actual;
				CollectTemplateLocalIds(check->GetRegistry(), FindPrefabRoot(*check), actual);
				// Sibling iteration order can change on import; the root and all IDs must survive.
				if (actual.empty() || ids.front() != actual.front() || actual.size() != ids.size()
					|| std::unordered_set<uint64_t>(actual.begin(), actual.end()) != unique)
					throw std::runtime_error("Prefab subtree failed independent reload: " + file.u8string());
				const auto& sourceRegistry = staging->GetRegistry();
				const auto& loadedRegistry = check->GetRegistry();
				std::unordered_map<uint64_t, entt::entity> handles;
				for (const auto handle : loadedRegistry.view<UUIDComponent>())
					handles.emplace(static_cast<uint64_t>(loadedRegistry.get<UUIDComponent>(handle).ID), handle);
				auto parentId = [](const entt::registry& registry, entt::entity handle) -> uint64_t
				{
					const auto* link = registry.try_get<HierarchyComponent>(handle);
					const auto* parent = link && registry.valid(link->Parent) ? registry.try_get<UUIDComponent>(link->Parent) : nullptr;
					return parent ? static_cast<uint64_t>(parent->ID) : 0;
				};
				for (size_t i = 0; i < ids.size(); ++i)
				{
					const auto from = stagingOrder[i], to = handles.at(ids[i]);
					if (!MaterialSlotStorage::Diff(Entity(staging.get(), from), Entity(check.get(), to)).empty())
						throw std::runtime_error("Prefab material slots changed during reload: " + file.u8string());
					const auto* lhs = sourceRegistry.try_get<TransformComponent>(from);
					const auto* rhs = loadedRegistry.try_get<TransformComponent>(to);
					if (parentId(sourceRegistry, from) != parentId(loadedRegistry, to)
						|| !!lhs != !!rhs || (lhs && (glm::distance(lhs->Location, rhs->Location) > 0.0001f
							|| glm::distance(lhs->Scale, rhs->Scale) > 0.0001f)))
						throw std::runtime_error("Prefab transform or parent changed during reload: " + file.u8string());
				}
			};
			verify(stagedPath);
			publishedVersion = Level::LevelPackage::DiskVersion(stagedPath);
			if (publishedVersion == "unreadable" || publishedVersion == "missing"
				|| Level::LevelPackage::DiskVersion(path) != before)
				throw std::runtime_error("Prefab changed while saving: " + path.u8string());
			if (before != "missing")
			{
				// File attributes can change during staging without affecting DiskVersion.
				requireWritable();
				fs::rename(path, backup);
				backedUp = true;
				if (Level::LevelPackage::DiskVersion(backup) != before)
					throw std::runtime_error("Prefab changed during replacement: " + path.u8string());
			}
			if (fs::exists(path)) throw std::runtime_error("A new prefab appeared while saving: " + path.u8string());
			fs::rename(stagedPath, path);
			published = true;
			verify(path);
			if (Level::LevelPackage::DiskVersion(path) != publishedVersion)
				throw std::runtime_error("Prefab changed during reload: " + path.u8string());
			if (retainTemplateIds)
			{
				for (size_t i = 0; i < ids.size(); ++i)
					MaterialSlotStorage::RememberTemplate(Entity(&source, sourceOrder[i]), Entity(staging.get(), stagingOrder[i]), ids[i]);
				if (auto* instance = source.FindPrefabInstance(root))
				{
					instance->PropertyOverrides.clear();
					for (size_t i = 0; i < ids.size(); ++i)
						instance->EntityMapping[ids[i]] = static_cast<uint64_t>(source.GetRegistry().get<UUIDComponent>(sourceOrder[i]).ID);
				}
			}
			std::error_code ignored;
			if (backedUp) fs::remove(backup, ignored);
			if (error) error->clear();
			WLD_CORE_INFO("Prefab saved: {0} ({1} entities)", path.generic_string(), staged.EntityCount);
			return true;
		}
		catch (const std::exception& exception)
		{
			std::error_code ec;
			if (published && Level::LevelPackage::DiskVersion(path) == publishedVersion)
				fs::rename(path, stagedPath, ec);
			if (backedUp && !fs::exists(path, ec) && !ec) fs::rename(backup, path, ec);
			if (!stagedPath.empty()) fs::remove(stagedPath, ec);
			if (error)
			{
				*error = exception.what();
				if (backedUp && fs::exists(backup, ec)) *error += ". Saved previous version: " + backup.u8string();
			}
			return false;
		}
	}

	PrefabInstanceResult InstantiateFromFile(const std::filesystem::path& path,
		Scene& destination, entt::entity parent)
	{
		PrefabInstanceResult result;
		const Ref<Scene> staging = CreateRef<Scene>(destination.GetContext());
		SceneSerializer serializer(staging);
		if (!ReadPrefab(serializer, path))
		{
			WLD_CORE_ERROR("Prefab::InstantiateFromFile: {0} ({1})", path.generic_string(),
				serializer.GetLastError());
			return result;
		}

		const entt::entity prefabRoot = FindPrefabRoot(*staging);
		if (prefabRoot == entt::null)
		{
			WLD_CORE_ERROR("Prefab::InstantiateFromFile: no root entity in {0}", path.generic_string());
			return result;
		}

		result = Instantiate(*staging, Entity(staging.get(), prefabRoot), destination, parent);
		if (result.IsValid())
			WLD_CORE_INFO("Prefab instantiated: {0} ({1} entities)", path.generic_string(), result.EntityCount);
		return result;
	}

	PrefabInstanceResult InstantiateFromFileWithIds(const std::filesystem::path& path,
		Scene& destination, entt::entity parent, const std::vector<uint64_t>& entityUuids)
	{
		PrefabInstanceResult result = InstantiateFromFile(path, destination, parent);
		if (!result.IsValid())
			return result;
		if (entityUuids.empty())
			return result;

		std::vector<entt::entity> subtree;
		FlattenInstanceSubtree(destination.GetRegistry(), static_cast<entt::entity>(result.Root), subtree);
		const size_t count = std::min(subtree.size(), entityUuids.size());
		for (size_t i = 0; i < count; ++i)
			destination.GetRegistry().emplace_or_replace<UUIDComponent>(subtree[i], UUID(entityUuids[i]));
		if (subtree.size() != entityUuids.size())
			WLD_CORE_WARN("Prefab::InstantiateFromFileWithIds: '{0}' has {1} entities but {2} recorded id(s); "
				"the extra entities keep freshly generated ids",
				path.generic_string(), subtree.size(), entityUuids.size());
		return result;
	}

	void CollectTemplateLocalIds(const entt::registry& registry, entt::entity root,
		std::vector<PrefabLocalId>& outIds)
	{
		outIds.clear();
		std::vector<entt::entity> subtree;
		FlattenInstanceSubtree(registry, root, subtree);
		outIds.reserve(subtree.size());
		for (const entt::entity handle : subtree)
		{
			if (const auto* uuid = registry.try_get<UUIDComponent>(handle))
				outIds.push_back(static_cast<uint64_t>(uuid->ID));
			else
				outIds.push_back(0);
		}
	}

	PrefabInstanceResult InstantiateFromFileWithMapping(const std::filesystem::path& path,
		Scene& destination, entt::entity parent,
		std::unordered_map<PrefabLocalId, uint64_t>& inOutMapping,
		const std::vector<PrefabLocalId>& tombstones)
	{
		PrefabInstanceResult result;
		const Ref<Scene> staging = CreateRef<Scene>(destination.GetContext());
		SceneSerializer serializer(staging);
		if (!ReadPrefab(serializer, path))
		{
			WLD_CORE_ERROR("Prefab::InstantiateFromFileWithMapping: {0} ({1})",
				path.generic_string(), serializer.GetLastError());
			return result;
		}

		const entt::entity prefabRoot = FindPrefabRoot(*staging);
		if (prefabRoot == entt::null)
		{
			WLD_CORE_ERROR("Prefab::InstantiateFromFileWithMapping: no root entity in {0}", path.generic_string());
			return result;
		}

		const auto* rootUuidComp = staging->GetRegistry().try_get<UUIDComponent>(prefabRoot);
		const uint64_t rootLocalId = rootUuidComp ? static_cast<uint64_t>(rootUuidComp->ID) : 0;
		if (std::find(tombstones.begin(), tombstones.end(), rootLocalId) != tombstones.end())
		{
			WLD_CORE_WARN("Prefab::InstantiateFromFileWithMapping: instance root {0} is in tombstones", rootLocalId);
			return result;
		}

		result = Instantiate(*staging, Entity(staging.get(), prefabRoot), destination, parent);
		if (!result.IsValid())
			return result;

		std::vector<entt::entity> destinationSubtree;
		FlattenInstanceSubtree(destination.GetRegistry(), static_cast<entt::entity>(result.Root), destinationSubtree);

		std::unordered_set<PrefabLocalId> tombstoneSet(tombstones.begin(), tombstones.end());

		std::vector<entt::entity> toRemove;
		for (const entt::entity destHandle : destinationSubtree)
		{
			const PrefabLocalId localId = MaterialSlotStorage::TemplateId(Entity(&destination, destHandle));

			if (tombstoneSet.count(localId) > 0)
			{
				toRemove.push_back(destHandle);
				continue;
			}

			const auto it = inOutMapping.find(localId);
			if (it != inOutMapping.end())
			{
				destination.GetRegistry().emplace_or_replace<UUIDComponent>(destHandle, UUID(it->second));
			}
			else
			{
				const uint64_t newUuid = static_cast<uint64_t>(destination.GetRegistry().get<UUIDComponent>(destHandle).ID);
				inOutMapping[localId] = newUuid;
			}
		}

		for (const entt::entity doomed : toRemove)
		{
			World::Hierarchy::ClearParent(destination.GetRegistry(), doomed);
			destination.GetRegistry().destroy(doomed);
			if (result.EntityCount > 0)
				--result.EntityCount;
		}

		World::Hierarchy::UpdateWorldTransforms(destination.GetRegistry());
		return result;
	}
}


