#include "wldpch.h"
#include "World/Gameplay/Prefab/Prefab.h"

#include "World/Core/Log.h"
#include "World/Schema/Schema.h"
#include "World/Schema/SchemaRegistry.h"
#include "World/Scene/Components.h"
#include "World/Scene/Hierarchy.h"
#include "World/Scene/MaterialSlotOverrides.h"

#include <memory>
#include <unordered_set>

namespace World::Gameplay
{
	namespace
	{
		void Flatten(const entt::registry& registry, entt::entity root, std::vector<entt::entity>& out)
		{
			std::vector<entt::entity> stack { root };
			std::unordered_set<entt::entity> visited;
			while (!stack.empty())
			{
				const entt::entity current = stack.back();
				stack.pop_back();
				if (!registry.valid(current) || !visited.insert(current).second)
					continue;
				out.push_back(current);
				if (!registry.any_of<HierarchyComponent>(current))
					continue;
				const auto& children = Hierarchy::ChildrenOf(registry, current);
				for (auto it = children.rbegin(); it != children.rend(); ++it)
					stack.push_back(*it);
			}
		}

		template <typename T>
		void RestoreComponentIfPresent(const entt::registry& source, entt::registry& destination,
			entt::entity from, entt::entity to)
		{
			if (const auto* component = source.try_get<T>(from))
				destination.emplace_or_replace<T>(to, *component);
		}

		void RestoreBuiltinComponents(const entt::registry& source, entt::registry& destination,
			entt::entity from, entt::entity to)
		{
			RestoreComponentIfPresent<TagComponent>(source, destination, from, to);
			RestoreComponentIfPresent<TransformComponent>(source, destination, from, to);
			RestoreComponentIfPresent<SpriteComponent>(source, destination, from, to);
			RestoreComponentIfPresent<CircleRendererComponent>(source, destination, from, to);
			RestoreComponentIfPresent<MeshRendererComponent>(source, destination, from, to);
			RestoreComponentIfPresent<SkinnedMeshRendererComponent>(source, destination, from, to);
			RestoreComponentIfPresent<CameraComponent>(source, destination, from, to);
			RestoreComponentIfPresent<RigidBody2DComponent>(source, destination, from, to);
			RestoreComponentIfPresent<BoxCollider2DComponent>(source, destination, from, to);
			RestoreComponentIfPresent<CircleCollider2DComponent>(source, destination, from, to);
			RestoreComponentIfPresent<CapsuleCollider2DComponent>(source, destination, from, to);
			RestoreComponentIfPresent<PolygonCollider2DComponent>(source, destination, from, to);
			RestoreComponentIfPresent<ChainCollider2DComponent>(source, destination, from, to);
			RestoreComponentIfPresent<PlatformEffector2DComponent>(source, destination, from, to);
		}


		void SplitOverrideField(const std::string& entry, std::string& typeName, std::string& fieldName)
		{
			const size_t separator = entry.find('.');
			if (separator == std::string::npos)
			{
				typeName = entry;
				fieldName.clear();
				return;
			}
			typeName = entry.substr(0, separator);
			fieldName = entry.substr(separator + 1);
		}

		const Schema::TypeSchema* FindOverrideComponentSchema(const Schema::SchemaRegistry& schemas,
			const std::string& name)
		{
			const Schema::TypeSchema* exact = schemas.Find(name);
			if (exact && exact->Category == Schema::TypeCategory::Component && exact->Storage)
				return exact;
			for (const Schema::TypeSchema* candidate : schemas.List(Schema::TypeCategory::Component))
				if (candidate && candidate->Storage && candidate->DisplayName == name)
					return candidate;
			return nullptr;
		}

		const Schema::FieldSchema* FindOverrideField(const Schema::TypeSchema& schema, const std::string& name)
		{
			for (const Schema::FieldSchema& field : schema.Fields)
				if (field.Name == name || (!field.Meta.DisplayName.empty() && field.Meta.DisplayName == name))
					return &field;
			return nullptr;
		}

		void* ComponentInstance(entt::registry& registry, uint32_t componentId, entt::entity entity)
		{
			auto* storage = registry.storage(componentId);
			return storage && storage->contains(entity) ? storage->value(entity) : nullptr;
		}

		constexpr size_t kNoOrderIndex = static_cast<size_t>(-1);

		bool MatchTemplateEntities(const PrefabInstanceRecord& record, Scene& scene, Scene& staging,
			const std::vector<entt::entity>& sourceOrder, std::vector<entt::entity>& instanceOrder)
		{
			std::unordered_map<uint64_t, PrefabLocalId> placedIds;
			for (const auto& [local, placed] : record.EntityMapping)
				placedIds.emplace(placed, local);
			std::unordered_map<PrefabLocalId, entt::entity> byId;
			for (const auto handle : instanceOrder)
			{
				Entity instance(&scene, handle);
				if (!instance.HasComponent<UUIDComponent>())
					return false;
				const auto found = placedIds.find(static_cast<uint64_t>(instance.GetComponent<UUIDComponent>().ID));
				const auto local = found == placedIds.end() ? MaterialSlotStorage::TemplateId(instance) : found->second;
				if (local && !byId.emplace(local, handle).second)
					return false;
			}
			if (byId.empty())
				return record.EntityMapping.empty(); // V1 dense instances only had a traversal order.
			for (size_t i = 0; i < sourceOrder.size(); ++i)
			{
				const auto local = MaterialSlotStorage::TemplateId(Entity(&staging, sourceOrder[i]));
				const auto found = byId.find(local);
				if (found == byId.end() || (i == 0 && found->second != record.Root))
					return false;
				instanceOrder[i] = found->second;
			}
			return true;
		}

		void RestoreMaterialSlots(Entity source, Entity instance)
		{
			SetMaterialSlots(instance, GetMaterialSlots(source));
			MaterialSlotStorage::CopyTemplate(instance, source);
		}

		size_t ParentOrderIndex(const entt::registry& registry, entt::entity entity,
			const std::unordered_map<entt::entity, size_t>& order)
		{
			const auto* hierarchy = registry.try_get<HierarchyComponent>(entity);
			if (!hierarchy || hierarchy->Parent == entt::null || !registry.valid(hierarchy->Parent))
				return kNoOrderIndex;
			const auto it = order.find(hierarchy->Parent);
			return it == order.end() ? kNoOrderIndex : it->second;
		}
	}

	void MarkOverride(PrefabInstanceRecord& record, entt::entity entity, const std::string& field)
	{
		if (entity == entt::null || field.empty())
			return;
		auto& fields = record.Overrides[static_cast<uint32_t>(entity)];
		if (std::find(fields.begin(), fields.end(), field) == fields.end())
			fields.push_back(field);
	}

	bool HasOverride(const PrefabInstanceRecord& record, entt::entity entity)
	{
		const auto it = record.Overrides.find(static_cast<uint32_t>(entity));
		return it != record.Overrides.end() && !it->second.empty();
	}

	size_t GetOverrideCount(const PrefabInstanceRecord& record)
	{
		size_t count = 0;
		for (const auto& [entity, fields] : record.Overrides)
			count += fields.size();
		return count;
	}

	void ClearOverrides(PrefabInstanceRecord& record)
	{
		record.Overrides.clear();
		record.PropertyOverrides.clear();
	}

	bool CanRevert(const PrefabInstanceRecord& record, const Scene& scene)
	{
		return record.IsValid() && !record.PrefabPath.empty() && scene.GetRegistry().valid(record.Root);
	}

	bool UnpackInstance(PrefabInstanceRecord& record)
	{
		if (!record.IsValid())
			return false;
		ClearOverrides(record);
		record.EntityMapping.clear();
		record.StructuralOverrides = {};
		record.SparsePlacement = false;
		record.PrefabPath.clear();
		WLD_CORE_INFO("Prefab::UnpackInstance: subtree at entity {0} is no longer a prefab instance",
			static_cast<uint32_t>(record.Root));
		return true;
	}

	bool RevertInstance(PrefabInstanceRecord& record, Scene& scene)
	{
		if (!record.IsValid() || record.PrefabPath.empty())
		{
			WLD_CORE_WARN("Prefab::RevertInstance: record has no prefab source");
			return false;
		}
		if (!scene.GetRegistry().valid(record.Root))
		{
			WLD_CORE_WARN("Prefab::RevertInstance: instance root is no longer valid");
			return false;
		}

		const Ref<Scene> fresh = CreateRef<Scene>(scene.GetContext());
		const PrefabInstanceResult staged = InstantiateFromFile(
			std::filesystem::path(record.PrefabPath).is_absolute() ? std::filesystem::path(record.PrefabPath)
				: ResolvePrefabPath(record.PrefabPath), *fresh);
		if (!staged.IsValid())
			return false;

		std::vector<entt::entity> sourceOrder;
		std::vector<entt::entity> instanceOrder;
		const entt::registry& sourceRegistry = fresh->GetRegistry();
		entt::registry& instanceRegistry = scene.GetRegistry();
		Flatten(sourceRegistry, static_cast<entt::entity>(staged.Root), sourceOrder);
		Flatten(instanceRegistry, record.Root, instanceOrder);
		if (sourceOrder.size() != instanceOrder.size())
		{
			WLD_CORE_WARN("Prefab::RevertInstance: instance structure differs from prefab ({0} vs {1} entities)",
				instanceOrder.size(), sourceOrder.size());
			return false;
		}

		if (!MatchTemplateEntities(record, scene, *fresh, sourceOrder, instanceOrder))
			return false;
		for (size_t i = 0; i < sourceOrder.size(); ++i)
		{
			RestoreBuiltinComponents(sourceRegistry, instanceRegistry, sourceOrder[i], instanceOrder[i]);
			RestoreMaterialSlots(Entity(fresh.get(), sourceOrder[i]), Entity(&scene, instanceOrder[i]));
		}

		ClearOverrides(record);
		WLD_CORE_INFO("Prefab::RevertInstance: {0} entities restored from '{1}'",
			instanceOrder.size(), record.PrefabPath);
		return true;
	}

	bool ApplyPrefabChanges(PrefabInstanceRecord& record, Scene& scene, std::string* error)
	{
		const auto fail = [error](const std::string& message)
		{
			if (error) *error = message;
			return false;
		};
		if (error)
			error->clear();

		if (!record.IsValid() || record.PrefabPath.empty())
			return fail("prefab instance record has no source (PrefabPath is empty)");
		entt::registry& instanceRegistry = scene.GetRegistry();
		if (!instanceRegistry.valid(record.Root))
			return fail("prefab instance root is no longer valid in the scene");

		const Ref<Scene> fresh = CreateRef<Scene>(scene.GetContext());
		const PrefabInstanceResult staged = InstantiateFromFile(
			std::filesystem::path(record.PrefabPath).is_absolute() ? std::filesystem::path(record.PrefabPath)
				: ResolvePrefabPath(record.PrefabPath), *fresh);
		if (!staged.IsValid())
			return fail("failed to read prefab '" + record.PrefabPath
				+ "' (missing file, invalid content or no root entity)");

		const entt::registry& sourceRegistry = fresh->GetRegistry();
		std::vector<entt::entity> sourceOrder;
		std::vector<entt::entity> instanceOrder;
		Flatten(sourceRegistry, static_cast<entt::entity>(staged.Root), sourceOrder);
		Flatten(instanceRegistry, record.Root, instanceOrder);
		if (sourceOrder.size() != instanceOrder.size())
			return fail("instance structure differs from prefab ("
				+ std::to_string(instanceOrder.size()) + " vs " + std::to_string(sourceOrder.size())
				+ " entities)");
		if (!MatchTemplateEntities(record, scene, *fresh, sourceOrder, instanceOrder))
			return fail("template entity identities no longer match the placed instance");

		{
			std::unordered_map<entt::entity, size_t> sourceIndex;
			sourceIndex.reserve(sourceOrder.size());
			for (size_t i = 0; i < sourceOrder.size(); ++i)
				sourceIndex.emplace(sourceOrder[i], i);
			std::unordered_map<entt::entity, size_t> instanceIndex;
			instanceIndex.reserve(instanceOrder.size());
			for (size_t i = 0; i < instanceOrder.size(); ++i)
				instanceIndex.emplace(instanceOrder[i], i);

			for (size_t i = 1; i < sourceOrder.size(); ++i)
			{
				const size_t sourceParent = ParentOrderIndex(sourceRegistry, sourceOrder[i], sourceIndex);
				const size_t instanceParent = ParentOrderIndex(instanceRegistry, instanceOrder[i], instanceIndex);
				if (sourceParent != instanceParent)
					return fail("instance hierarchy differs from prefab at entity #" + std::to_string(i));
			}
		}

		struct OverrideSnapshot
		{
			entt::entity Entity = entt::null;
			const Schema::FieldSchema* Field = nullptr;
			uint32_t ComponentId = 0;
			Schema::Value Value;
		};
		const Schema::SchemaRegistry& schemas = scene.GetContext().Schemas();
		std::vector<OverrideSnapshot> snapshots;
		std::string skipped;
		const auto noteSkipped = [&skipped](const std::string& reason)
		{
			if (!skipped.empty())
				skipped += "; ";
			skipped += reason;
		};
		for (const auto& [rawEntity, fields] : record.Overrides)
		{
			const entt::entity entity = static_cast<entt::entity>(rawEntity);
			if (!instanceRegistry.valid(entity))
			{
				noteSkipped("override entity " + std::to_string(rawEntity) + " no longer exists");
				continue;
			}
			for (const std::string& entry : fields)
			{
				std::string typeName;
				std::string fieldName;
				SplitOverrideField(entry, typeName, fieldName);
				// Whole-array snapshots would pin every inherited field. Slot deltas
				// below are computed against the original template per entity.
				if (typeName == "MaterialSlotOverridesComponent" || typeName == "World::MaterialSlotOverridesComponent")
					continue;
				const Schema::TypeSchema* schema = typeName.empty()
					? nullptr : FindOverrideComponentSchema(schemas, typeName);
				const Schema::FieldSchema* field = (schema && !fieldName.empty())
					? FindOverrideField(*schema, fieldName) : nullptr;
				if (!field)
				{
					noteSkipped("override '" + entry + "' has no matching schema field");
					continue;
				}
				void* instance = ComponentInstance(instanceRegistry, schema->Storage->ComponentId, entity);
				if (!instance)
				{
					noteSkipped("component '" + schema->Id.Name + "' is not on the override entity ("
						+ entry + ")");
					continue;
				}
				Schema::Value value = Schema::ReadSchemaField(*field, instance);
				if (std::holds_alternative<std::monostate>(value))
				{
					noteSkipped("override '" + entry + "' has no readable value (transient or missing accessor)");
					continue;
				}
				snapshots.push_back(OverrideSnapshot {
					entity, field, schema->Storage->ComponentId, std::move(value) });
			}
		}

		// Apply to the staging scene first so a malformed override cannot partially
		// update the live instance. The staging table retains the unmodified baseline.
		for (size_t i = 0; i < sourceOrder.size(); ++i)
		{
			const Entity current(&scene, instanceOrder[i]);
			const Entity source(fresh.get(), sourceOrder[i]);
			auto delta = MaterialSlotStorage::LocalChanges(current);
			if (!MaterialSlotStorage::TemplateId(current))
			{
				const auto entry = record.PropertyOverrides.find(MaterialSlotStorage::TemplateId(source));
				if (entry != record.PropertyOverrides.end())
				{
					const auto found = entry->second.find("World::MaterialSlotOverridesComponent");
					if (found != entry->second.end())
						delta = found->second;
				}
			}
			if (!delta.empty() && !MaterialSlotStorage::ApplyDiff(source, delta, error))
				return false;
		}
		for (size_t i = 0; i < sourceOrder.size(); ++i)
		{
			RestoreBuiltinComponents(sourceRegistry, instanceRegistry, sourceOrder[i], instanceOrder[i]);
			RestoreMaterialSlots(Entity(fresh.get(), sourceOrder[i]), Entity(&scene, instanceOrder[i]));
		}

		const uint32_t transformComponentId =
			static_cast<uint32_t>(entt::type_id<TransformComponent>().hash());
		std::unordered_set<uint32_t> transformsTouched;
		for (const OverrideSnapshot& snapshot : snapshots)
		{
			void* instance = ComponentInstance(instanceRegistry, snapshot.ComponentId, snapshot.Entity);
			if (!instance || !Schema::WriteSchemaField(*snapshot.Field, instance, snapshot.Value))
			{
				noteSkipped("override '" + snapshot.Field->Name + "' could not be written back to entity "
					+ std::to_string(static_cast<uint32_t>(snapshot.Entity)));
				continue;
			}
			if (snapshot.ComponentId == transformComponentId)
				transformsTouched.insert(static_cast<uint32_t>(snapshot.Entity));
		}

		for (const uint32_t rawEntity : transformsTouched)
		{
			if (auto* transform = instanceRegistry.try_get<TransformComponent>(
				static_cast<entt::entity>(rawEntity)))
				transform->SetTransform(transform->Location, transform->Rotation, transform->Scale);
		}

		if (error)
			*error = skipped;
		WLD_CORE_INFO("Prefab::ApplyPrefabChanges: {0} entities followed '{1}' ({2} override field(s) kept)",
			instanceOrder.size(), record.PrefabPath, snapshots.size());
		if (!skipped.empty())
			WLD_CORE_WARN("Prefab::ApplyPrefabChanges: skipped override field(s): {0}", skipped);
		return true;
	}
}
