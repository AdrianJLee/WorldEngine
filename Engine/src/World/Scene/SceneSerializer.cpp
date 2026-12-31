#include "World/Core/EngineHostMode.h"
#include "wldpch.h"
#include "World/Scene/SceneSerializer.h"

#include "World/Scene/Entity.h"
#include "World/Scene/Components.h"
#include "World/Scene/MaterialSlotOverrides.h"
#include "World/Scene/Hierarchy.h"
#include "World/Script/Runtime/ScriptEngine.h"
#include "World/Core/UUID.h"
#include "World/Gameplay/Prefab/PrefabTypes.h"
#include "World/Gameplay/Prefab/Prefab.h"
#include "World/Schema/SchemaWriter.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <limits>
#include <sstream>
#include <unordered_map>
#include <unordered_set>
#include <yaml-cpp/yaml.h>

namespace World
{
	namespace
	{


		bool TryGetEntityUuid(const entt::registry& registry, entt::entity entity, uint64_t* outUuid)
		{
			if (entity == entt::null || !registry.valid(entity))
				return false;
			const auto* identity = registry.try_get<UUIDComponent>(entity);
			if (!identity)
				return false;
			if (outUuid)
				*outUuid = static_cast<uint64_t>(identity->ID);
			return true;
		}

		constexpr const char* kPrefabBlockKey = "Prefab";

		void RestoreMaterialOverrideMarkers(Gameplay::PrefabInstanceRecord& record,
			const std::unordered_map<UUID, entt::entity>& handles)
		{
			for (const auto& [local, overrides] : record.PropertyOverrides)
			{
				const auto mapped = record.EntityMapping.find(local);
				if (mapped == record.EntityMapping.end()) continue;
				const auto instance = handles.find(UUID(mapped->second));
				if (instance == handles.end()) continue;
				for (const auto& [name, fields] : overrides)
				{
					const auto type = name.rfind("World::", 0) == 0 ? name.substr(7) : name;
					if (type == "MaterialSlotOverridesComponent")
						Gameplay::MarkOverride(record, instance->second, type + ".Records");
					else if (type == "MeshRendererComponent" || type == "SkinnedMeshRendererComponent")
					{
						const auto node = YAML::Load(fields);
						if (node.IsMap() && node["Material"])
							Gameplay::MarkOverride(record, instance->second, type + ".Material");
					}
				}
			}
		}

		bool EmitPrefabInstanceRecord(YAML::Emitter& out, const entt::registry& registry,
			const Gameplay::PrefabInstanceRecord& record, bool includeReconstructionMap = false)
		{
			uint64_t rootUuid = 0;
			if (!TryGetEntityUuid(registry, record.Root, &rootUuid))
			{
				WLD_CORE_WARN("SceneSerializer: dropping prefab instance '{0}' — its root entity is gone",
					record.PrefabPath);
				return false;
			}

			out << YAML::BeginMap;
			out << YAML::Key << "Path" << YAML::Value << record.PrefabPath;
			out << YAML::Key << "Root" << YAML::Value << rootUuid;
			out << YAML::Key << "Sparse" << YAML::Value << includeReconstructionMap;

			if (record.Version == 2 || !record.EntityMapping.empty() || !record.PropertyOverrides.empty()
				|| !record.StructuralOverrides.Tombstones.empty())
			{
				out << YAML::Key << "Version" << YAML::Value << 2;
				if (!record.EntityMapping.empty())
				{
					out << YAML::Key << "EntityMapping" << YAML::Value << YAML::BeginMap;
					for (const auto& [localId, instUuid] : record.EntityMapping)
					{
						out << YAML::Key << localId << YAML::Value << instUuid;
					}
					out << YAML::EndMap;
				}
				if (!record.PropertyOverrides.empty())
				{
					out << YAML::Key << "PropertyOverrides" << YAML::Value << YAML::BeginMap;
					for (const auto& [localId, compMap] : record.PropertyOverrides)
					{
						if (compMap.empty())
							continue;
						out << YAML::Key << localId << YAML::Value << YAML::BeginMap;
						for (const auto& [compName, yamlSnippet] : compMap)
						{
							try
							{
								YAML::Node compNode = YAML::Load(yamlSnippet);
								out << YAML::Key << compName << YAML::Value << compNode;
							}
							catch (...)
							{
								out << YAML::Key << compName << YAML::Value << YAML::BeginMap << YAML::EndMap;
							}
						}
						out << YAML::EndMap;
					}
					out << YAML::EndMap;
				}
				if (!record.StructuralOverrides.Tombstones.empty() ||
					!record.StructuralOverrides.Reparented.empty() ||
					!record.StructuralOverrides.AddedEntities.empty())
				{
					out << YAML::Key << "StructuralOverrides" << YAML::Value << YAML::BeginMap;
					if (!record.StructuralOverrides.Tombstones.empty())
					{
						out << YAML::Key << "Tombstones" << YAML::Value << YAML::Flow << YAML::BeginSeq;
						for (const uint64_t t : record.StructuralOverrides.Tombstones)
							out << t;
						out << YAML::EndSeq;
					}
					if (!record.StructuralOverrides.Reparented.empty())
					{
						out << YAML::Key << "Reparented" << YAML::Value << YAML::BeginSeq;
						for (const auto& reparent : record.StructuralOverrides.Reparented)
						{
							out << YAML::BeginMap;
							out << YAML::Key << "Target" << YAML::Value << reparent.TargetLocalId;
							out << YAML::Key << "NewParent" << YAML::Value << reparent.NewParentUuid;
							out << YAML::EndMap;
						}
						out << YAML::EndSeq;
					}
					if (!record.StructuralOverrides.AddedEntities.empty())
					{
						out << YAML::Key << "AddedEntities" << YAML::Value << YAML::Flow << YAML::BeginSeq;
						for (const uint64_t a : record.StructuralOverrides.AddedEntities)
							out << a;
						out << YAML::EndSeq;
					}
					out << YAML::EndMap;
				}
			}
			else
			{
				if (includeReconstructionMap)
				{
					std::vector<entt::entity> subtree;
					Gameplay::FlattenInstanceSubtree(registry, record.Root, subtree);
					if (!subtree.empty())
					{
						out << YAML::Key << "Entities" << YAML::Value << YAML::Flow << YAML::BeginSeq;
						for (const entt::entity handle : subtree)
						{
							uint64_t uuid = 0;
							if (TryGetEntityUuid(registry, handle, &uuid))
								out << uuid;
						}
						out << YAML::EndSeq;
					}
				}
				if (!record.Overrides.empty())
				{
					out << YAML::Key << "Overrides" << YAML::Value << YAML::BeginSeq;
					for (const auto& [handle, fields] : record.Overrides)
					{
						if (fields.empty())
							continue;
						uint64_t entityUuid = 0;
						if (!TryGetEntityUuid(registry, static_cast<entt::entity>(handle), &entityUuid))
						{
							WLD_CORE_WARN("SceneSerializer: dropping an override entry of '{0}' — its entity is gone",
								record.PrefabPath);
							continue;
						}
						out << YAML::BeginMap;
						out << YAML::Key << "Entity" << YAML::Value << entityUuid;
						out << YAML::Key << "Fields" << YAML::Value << YAML::Flow << YAML::BeginSeq;
						for (const std::string& field : fields)
							out << field;
						out << YAML::EndSeq;
						out << YAML::EndMap;
					}
					out << YAML::EndSeq;
				}
			}
			out << YAML::EndMap;
			return true;
		}

		bool ParsePrefabBlockNode(const YAML::Node& prefabNode, uint64_t entityUuid,
			Gameplay::PendingPrefabInstanceRecord* out)
		{
			if (!out || !prefabNode || !prefabNode.IsMap() || !prefabNode["Root"])
			{
				if (prefabNode && entityUuid != 0)
					WLD_CORE_WARN("Level import: entity {0} has a malformed 'Prefab' block; ignored", entityUuid);
				return false;
			}

			out->PrefabPath = prefabNode["Path"] ? prefabNode["Path"].as<std::string>("") : std::string();
			out->RootUuid = prefabNode["Root"].as<uint64_t>(0);
			out->Version = prefabNode["Version"] ? prefabNode["Version"].as<uint32_t>(1) : 1;

			if (const YAML::Node mappingNode = prefabNode["EntityMapping"])
			{
				out->Version = 2;
				out->EntityMapping.clear();
				if (mappingNode.IsMap())
				{
					for (const auto& kv : mappingNode)
					{
						out->EntityMapping[kv.first.as<uint64_t>(0)] = kv.second.as<uint64_t>(0);
					}
				}
			}

			if (const YAML::Node propOverrides = prefabNode["PropertyOverrides"])
			{
				out->Version = 2;
				out->PropertyOverrides.clear();
				if (propOverrides.IsMap())
				{
					for (const auto& entityKv : propOverrides)
					{
						const uint64_t localId = entityKv.first.as<uint64_t>(0);
						if (entityKv.second.IsMap())
						{
							for (const auto& compKv : entityKv.second)
							{
								const std::string compName = compKv.first.as<std::string>();
								YAML::Emitter compEmitter;
								compEmitter << compKv.second;
								out->PropertyOverrides[localId][compName] = compEmitter.c_str();
							}
						}
					}
				}
			}

			if (const YAML::Node structOverrides = prefabNode["StructuralOverrides"])
			{
				out->Version = 2;
				if (const YAML::Node tombstones = structOverrides["Tombstones"])
				{
					if (tombstones.IsSequence())
						for (const YAML::Node& t : tombstones)
							out->StructuralOverrides.Tombstones.push_back(t.as<uint64_t>(0));
				}
				if (const YAML::Node reparented = structOverrides["Reparented"])
				{
					if (reparented.IsSequence())
					{
						for (const YAML::Node& r : reparented)
						{
							if (r.IsMap() && r["Target"] && r["NewParent"])
							{
								Gameplay::PrefabReparentRecord rep;
								rep.TargetLocalId = r["Target"].as<uint64_t>(0);
								rep.NewParentUuid = r["NewParent"].as<uint64_t>(0);
								out->StructuralOverrides.Reparented.push_back(rep);
							}
						}
					}
				}
				if (const YAML::Node added = structOverrides["AddedEntities"])
				{
					if (added.IsSequence())
						for (const YAML::Node& a : added)
							out->StructuralOverrides.AddedEntities.push_back(a.as<uint64_t>(0));
				}
			}

			out->EntityUuids.clear();
			if (const YAML::Node ids = prefabNode["Entities"])
			{
				if (ids.IsSequence())
					for (const YAML::Node& id : ids)
						out->EntityUuids.push_back(id.as<uint64_t>(0));
				else
					WLD_CORE_WARN("Level import: entity {0} has non-sequence 'Prefab.Entities'; ignored", entityUuid);
			}

			out->Overrides.clear();
			if (const YAML::Node overrides = prefabNode["Overrides"])
			{
				if (!overrides.IsSequence())
				{
					WLD_CORE_WARN("Level import: entity {0} has non-sequence 'Prefab.Overrides'; ignored", entityUuid);
				}
				else
				{
					for (const YAML::Node& entry : overrides)
					{
						if (!entry.IsMap() || !entry["Entity"] || !entry["Fields"])
							continue;
						std::vector<std::string> fields;
						for (const YAML::Node& field : entry["Fields"])
							fields.push_back(field.as<std::string>());
						if (!fields.empty())
							out->Overrides.emplace_back(entry["Entity"].as<uint64_t>(0), std::move(fields));
					}
				}
			}
			return true;
		}
		void CapturePreservedEntityData(Scene& scene, YAML::Node entityNode, uint64_t entityUuid)
		{
			if (entityUuid == 0 || !entityNode.IsMap())
				return;

			const Schema::SchemaRegistry& schemas = scene.GetContext().Schemas();

			YAML::Node unknownMap(YAML::NodeType::Map);
			bool hasUnknown = false;
			for (const auto& kv : entityNode)
			{
				const std::string key = kv.first.as<std::string>();
				if (key == kPrefabBlockKey)
					continue;
				const Schema::TypeSchema* keyType = schemas.Find(key);
				const bool known = keyType && keyType->Storage != nullptr;
				if (!known)
				{
					unknownMap[key] = kv.second;
					hasUnknown = true;
				}
			}
			if (hasUnknown)
				scene.SetUnknownComponentFragment(UUID(entityUuid), YAML::Dump(unknownMap));

			Gameplay::PendingPrefabInstanceRecord pending;
			if (ParsePrefabBlockNode(entityNode[kPrefabBlockKey], entityUuid, &pending))
				scene.AddPendingPrefabInstance(std::move(pending));
		}

		//   Properties:
		//     - { Name: Health, Type: Float, Value: 100 }


		void SerializeEntity(YAML::Emitter& out, Entity entity, const Schema::SchemaRegistry& schemas,
			const std::unordered_map<UUID, std::string>& unknownNodes, Schema::YamlSchemaWriter& writer,
			const Gameplay::PrefabInstanceRecord* prefabInstance = nullptr)
		{
			WLD_ASSERT(entity.HasComponent<UUIDComponent>(), "Entity does not have a UUIDComponent!");

			out << YAML::BeginMap;
			for (const Schema::TypeSchema* schema : schemas.List(Schema::TypeCategory::Component))
			{
				if (!schema || !schema->Storage)
					continue;
				if (!entity.HasComponent(schema->Storage->ComponentId))
					continue;

				void* instance = entity.GetComponent(schema->Storage->ComponentId);
				if (!instance)
					continue;

				out << YAML::Key << schema->Id.Name << YAML::Value;
				writer.BeginType(*schema, instance);
				for (const Schema::FieldSchema& field : schema->Fields)
					writer.WriteField(field, instance);

				writer.EndType(*schema);
			}

			const UUID entityUuid = entity.GetComponent<UUIDComponent>().ID;
			const auto unknownIt = unknownNodes.find(entityUuid);
			if (unknownIt != unknownNodes.end() && !unknownIt->second.empty())
			{
				try
				{
					const YAML::Node unknownMap = YAML::Load(unknownIt->second);
					for (const auto& kv : unknownMap)
						out << YAML::Key << kv.first.as<std::string>() << YAML::Value << kv.second;
				}
				catch (const std::exception& e)
				{
					WLD_CORE_WARN("Failed to re-emit preserved unknown component nodes: {0}", e.what());
				}
			}
			if (prefabInstance && prefabInstance->Root == static_cast<entt::entity>(entity))
			{
				Scene* owner = entity.GetScene();
				if (owner)
				{
					out << YAML::Key << kPrefabBlockKey << YAML::Value;
					EmitPrefabInstanceRecord(out, owner->GetRegistry(), *prefabInstance,
						prefabInstance->SparsePlacement);
				}
			}
			out << YAML::EndMap;
		}

		entt::entity ApplyEntityNode(Scene& scene, YAML::Node entity, const Schema::SchemaRegistry& schemas, std::string* error)
		{
			entt::registry& registry = scene.GetRegistry();
			const entt::entity handle = registry.create();
			Entity newEntity(&scene, handle);

			Schema::YamlSchemaReader reader;
			for (const Schema::TypeSchema* schema : schemas.List(Schema::TypeCategory::Component))
			{
				if (!schema || !schema->Storage || !schema->Storage->Add)
					continue;
				YAML::Node compNode = entity[schema->Id.Name];
				if (!compNode)
				{
					const size_t separator = schema->Id.Name.rfind("::");
					if (separator != std::string::npos)
						compNode = entity[schema->Id.Name.substr(separator + 2)];
				}
				if (!compNode)
					continue;

				schema->Storage->Add(static_cast<void*>(&newEntity));
				void* rawInstance = newEntity.GetComponent(schema->Storage->ComponentId);
				if (!rawInstance)
					continue;
				if (!reader.ReadFields(*schema, rawInstance, compNode))
				{
					if (error) *error = "Invalid component data: " + schema->Id.Name;
					registry.destroy(handle);
					return entt::null;
				}
			}
			return handle;
		}

		entt::entity ApplyEntityNodeIfNew(Scene& scene, YAML::Node node, const Schema::SchemaRegistry& schemas,
			std::unordered_set<uint64_t>& existing, std::string* error)
		{
			if (!node.IsMap())
				return entt::null;

			if (EngineEnvironment::IsPureGameRuntime())
			{
				if (node["World::EditorOnlyComponent"] || node["EditorOnlyComponent"])
					return entt::null;
			}

			uint64_t uuid = 0;
			if (YAML::Node identity = node["World::UUIDComponent"])
				if (YAML::Node id = identity["ID"])
					if (YAML::Node raw = id["m_UUID"])
						uuid = raw.as<uint64_t>(0);
			if (uuid != 0 && existing.count(uuid) != 0)
				return entt::null;

			const entt::entity handle = ApplyEntityNode(scene, node, schemas, error);
			if (handle != entt::null && uuid != 0)
				existing.insert(uuid);
			return handle;
		}

		size_t AppendEntityNodes(Scene& scene, YAML::Node document, std::string* error)
		{
			YAML::Node entities = document["Entities"];
			if (!entities || !entities.IsSequence())
			{
				if (error) *error = "entity document has no Entities sequence";
				return 0;
			}

			const Schema::SchemaRegistry& schemas = scene.GetContext().Schemas();
			entt::registry& registry = scene.GetRegistry();

			std::unordered_set<uint64_t> existing;
			for (const entt::entity handle : registry.view<UUIDComponent>())
				existing.insert(static_cast<uint64_t>(registry.get<UUIDComponent>(handle).ID));

			size_t applied = 0;
			for (YAML::Node node : entities)
			{
				const entt::entity handle = ApplyEntityNodeIfNew(scene, node, schemas, existing, error);
				if (handle == entt::null)
					continue;
				++applied;
				uint64_t entityUuid = 0;
				if (TryGetEntityUuid(registry, handle, &entityUuid))
					CapturePreservedEntityData(scene, node, entityUuid);
			}
			return applied;
		}
		void RebuildHierarchyIndex(entt::registry& registry)
		{
			for (const entt::entity handle : registry.view<HierarchyComponent>())
				registry.remove<HierarchyChildrenComponent>(handle);

			std::unordered_map<uint64_t, entt::entity> handlesByUuid;
			std::unordered_map<uint32_t, entt::entity> handlesByLow32;
			for (const entt::entity handle : registry.view<UUIDComponent>())
			{
				const uint64_t uuid = static_cast<uint64_t>(registry.get<UUIDComponent>(handle).ID);
				handlesByUuid.emplace(uuid, handle);
				handlesByLow32.emplace(static_cast<uint32_t>(uuid & 0xFFFFFFFFULL), handle);
			}

			for (const entt::entity handle : registry.view<HierarchyComponent>())
			{
				auto& hierarchy = registry.get<HierarchyComponent>(handle);
				if (hierarchy.Parent != entt::null && !registry.valid(hierarchy.Parent))
				{
					const uint64_t key64 = static_cast<uint64_t>(hierarchy.Parent);
					if (const auto it = handlesByUuid.find(key64); it != handlesByUuid.end() && registry.valid(it->second))
					{
						hierarchy.Parent = it->second;
					}
					else
					{
						const uint32_t low32 = static_cast<uint32_t>(hierarchy.Parent);
						if (const auto itLow = handlesByLow32.find(low32); itLow != handlesByLow32.end() && registry.valid(itLow->second))
						{
							hierarchy.Parent = itLow->second;
						}
					}
				}
			}

			std::vector<entt::entity> childrenToLink;
			for (const entt::entity handle : registry.view<HierarchyComponent>())
			{
				const auto& hierarchy = registry.get<HierarchyComponent>(handle);
				if (hierarchy.Parent != entt::null && registry.valid(hierarchy.Parent))
					childrenToLink.push_back(handle);
			}
			for (const entt::entity child : childrenToLink)
			{
				const entt::entity parent = registry.get<HierarchyComponent>(child).Parent;
				(void)registry.get_or_emplace<HierarchyComponent>(parent);
				Hierarchy::MutableChildren(registry, parent).push_back(child);
			}
			Hierarchy::UpdateWorldTransforms(registry);
		}
	}

	SceneSerializer::SceneSerializer(const Ref<Scene>& scene)
		: m_Scene(scene)
	{
	}

	bool SceneSerializer::Serialize(const std::string& filepath)
	{
		YAML::Emitter out;
		Schema::YamlSchemaWriter writer(out);
		out << YAML::BeginMap;
		{
			out << YAML::Key << "FormatVersion" << YAML::Value << 2;
			out << YAML::Key << "Scene" << YAML::Value << "Untitled";
			{
				const Scene::WorldSettings& world = m_Scene->GetWorldSettings();
				if (!world.IsDefault())
				{
					out << YAML::Key << "World" << YAML::Value << YAML::BeginMap;
					if (world.HasGravityOverride())
						out << YAML::Key << "physics_gravity" << YAML::Value << world.Gravity;
					if (world.PhysicsDebug)
						out << YAML::Key << "physics_debug" << YAML::Value << true;
					if (!world.LevelScript.empty())
						out << YAML::Key << "level_script" << YAML::Value << world.LevelScript;
					if (!world.UiEntry.empty())
						out << YAML::Key << "ui_entry" << YAML::Value << world.UiEntry;
					out << YAML::EndMap;
				}
			}
			out << YAML::Key << "Entities" << YAML::Value << YAML::BeginSeq;

			auto& entities = m_Scene->m_Registry.storage<entt::entity>();
			std::unordered_set<UUID> emitted;
			for (auto it = entities.rbegin(); it != entities.rend(); ++it)
			{
				Entity ent { m_Scene.get(), *it };
				if (!ent)
					return false;
				SerializeEntity(out, ent, m_Scene->GetContext().Schemas(), m_Scene->m_UnknownComponentNodes, writer);
				if (ent.HasComponent<UUIDComponent>())
					emitted.insert(ent.GetComponent<UUIDComponent>().ID);
			}
			out << YAML::EndSeq;

			for (const auto& [uuid, fragment] : m_Scene->m_UnknownComponentNodes)
			{
				if (emitted.find(uuid) == emitted.end())
				{
					m_LastError = "Cannot save scene: an entity with preserved unknown components no longer exists.";
					return false;
				}
			}

			const std::vector<Gameplay::PrefabInstanceRecord>& prefabs = m_Scene->PrefabInstances();
			if (!prefabs.empty())
			{
				out << YAML::Key << "Prefabs" << YAML::Value << YAML::BeginSeq;
				for (const Gameplay::PrefabInstanceRecord& record : prefabs)
					EmitPrefabInstanceRecord(out, m_Scene->m_Registry, record);
				out << YAML::EndSeq;
			}
		}
		out << YAML::EndMap;

		{
			std::filesystem::path path(filepath);
			std::filesystem::path parentPath = path.parent_path();
			if (!parentPath.empty() && !std::filesystem::exists(parentPath))
				std::filesystem::create_directories(parentPath);

			const std::string tempPath = path.string() + ".tmp";
			{
				std::ofstream fout(tempPath, std::ios::binary | std::ios::trunc);
				if (!fout.is_open())
				{
					m_LastError = "Could not open temporary file for writing: " + tempPath;
					return false;
				}
				fout << out.c_str();
				fout.flush();
				if (!fout)
				{
					fout.close();
					std::error_code ignored;
					std::filesystem::remove(tempPath, ignored);
					m_LastError = "Failed to write scene data to: " + tempPath;
					return false;
				}
				fout.close();
			}

			const std::string backupPath = path.string() + ".bak";
			const bool hadExisting = std::filesystem::exists(path);
			if (hadExisting)
			{
				std::error_code ec;
				if (std::filesystem::exists(backupPath))
					std::filesystem::remove(backupPath, ec);
				ec.clear();
				std::filesystem::rename(path, backupPath, ec);
				if (ec)
				{
					std::error_code ignored;
					std::filesystem::remove(tempPath, ignored);
					m_LastError = "Failed to back up existing scene file: " + ec.message();
					return false;
				}
			}

			{
				std::error_code ec;
				std::filesystem::rename(tempPath, path, ec);
				if (ec)
				{
					if (hadExisting)
					{
						std::error_code ignored;
						std::filesystem::rename(backupPath, path, ignored);
					}
					m_LastError = "Failed to replace scene file: " + ec.message();
					return false;
				}
			}

			if (hadExisting)
			{
				std::error_code ignored;
				std::filesystem::remove(backupPath, ignored);
			}
		}
		return true;
	}

	bool SceneSerializer::Deserialize(const std::string& filepath)
	{
		m_Scene->m_UnknownComponentNodes.clear();
		m_Scene->m_PendingPrefabRecords.clear();
		m_Scene->m_PrefabInstances.clear();

		std::string yamlData;
		const bool mounted = std::filesystem::u8path(filepath).is_relative() && m_Scene->GetContext().Vfs().Exists(filepath);
		if (!mounted && std::filesystem::exists(filepath))
		{
			std::ifstream stream(filepath);
			if (!stream.is_open())
			{
				WLD_CORE_ERROR("Could not open file '{0}'", filepath);
				m_LastError = "Could not open file '" + filepath + "'";
				return false;
			}
			std::stringstream strstream;
			strstream << stream.rdbuf();
			yamlData = strstream.str();
		}
		else
		{
			std::vector<uint8_t> data;
			std::error_code vfsEc;
			m_Scene->GetContext().Vfs().Read(filepath, data, vfsEc);
			if (data.empty())
			{
				WLD_CORE_ERROR("Could not load file '{0}' from VFS", filepath);
				m_LastError = "Could not load file '" + filepath + "' from VFS";
				return false;
			}
			yamlData = std::string(data.begin(), data.end());
		}

		YAML::Node data = YAML::Load(yamlData);
		const int formatVersion = data["FormatVersion"] ? data["FormatVersion"].as<int>() : 0;
		if (formatVersion != 2)
		{
			WLD_CORE_ERROR("Unsupported scene format version '{0}' in '{1}' (expected 2)", formatVersion, filepath);
			m_LastError = "Unsupported scene format version in '" + filepath + "' (expected 2)";
			return false;
		}
		if (!data["Scene"])
		{
			WLD_CORE_ERROR("Could not find 'Scene' node in '{0}'", filepath);
			m_LastError = "Could not find 'Scene' node in '" + filepath + "'";
			return false;
		}

		const std::string sceneName = data["Scene"].as<std::string>();
		WLD_CORE_TRACE("Deserializing scene '{0}'", sceneName);
		Schema::SchemaRegistry& schemas = m_Scene->GetContext().Schemas();

		m_Scene->GetWorldSettings() = Scene::WorldSettings {};
		if (const YAML::Node world = data["World"])
		{
			if (!world.IsMap())
			{
				WLD_CORE_WARN("Scene 'World' must be a map in '{0}'; ignored", filepath);
			}
			else
			{
				Scene::WorldSettings& settings = m_Scene->GetWorldSettings();
				if (world["physics_gravity"])
				{
					const float gravity = world["physics_gravity"].as<float>(
						std::numeric_limits<float>::quiet_NaN());
					if (std::isfinite(gravity))
						settings.Gravity = gravity;
					else
						WLD_CORE_WARN("Scene 'World.physics_gravity' must be finite in '{0}'; using project gravity",
							filepath);
				}
				if (world["physics_debug"])
					settings.PhysicsDebug = world["physics_debug"].as<bool>(false);
				if (world["level_script"])
					settings.LevelScript = world["level_script"].as<std::string>(std::string());
				if (world["ui_entry"])
					settings.UiEntry = world["ui_entry"].as<std::string>();
			}
		}

		auto entities = data["Entities"];
		if (entities)
		{
			std::vector<entt::entity> imported;
			for (auto entity : entities)
			{
				const entt::entity appliedHandle = ApplyEntityNode(*m_Scene, entity, schemas, &m_LastError);
				if (appliedHandle == entt::null)
				{
					for (const auto handle : imported)
						m_Scene->m_Registry.destroy(handle);
					return false;
				}
				imported.push_back(appliedHandle);
			}
			for (size_t index = 0; index < imported.size(); ++index)
			{
				Entity newEntity(m_Scene.get(), imported[index]);
				if (newEntity.HasComponent<UUIDComponent>())
					CapturePreservedEntityData(*m_Scene, entities[index],
						static_cast<uint64_t>(newEntity.GetComponent<UUIDComponent>().ID));
			}
		}

		auto& registry = m_Scene->m_Registry;
		for (const auto entity : registry.view<TransformComponent>())
			registry.get<TransformComponent>(entity).RecalculateTransform();

		RebuildHierarchyIndex(registry);

		if (const YAML::Node prefabs = data["Prefabs"])
		{
			if (!prefabs.IsSequence())
			{
				WLD_CORE_WARN("Scene 'Prefabs' must be a sequence in '{0}'; ignored", filepath);
			}
			else
			{
				std::unordered_map<UUID, entt::entity> handlesByUuid;
				for (const auto entity : registry.view<UUIDComponent>())
					handlesByUuid.emplace(registry.get<UUIDComponent>(entity).ID, entity);

				for (const YAML::Node& node : prefabs)
				{
					if (!node.IsMap() || !node["Root"])
					{
						WLD_CORE_WARN("Scene prefab instance without 'Root' in '{0}'; dropped", filepath);
						continue;
					}
					const uint64_t rootUuid = node["Root"].as<uint64_t>(0);
					const auto rootHandle = handlesByUuid.find(UUID(rootUuid));
					if (rootHandle == handlesByUuid.end() || !registry.valid(rootHandle->second))
					{
						WLD_CORE_WARN("Scene prefab instance references unknown root UUID {0} in '{1}'; dropped",
							rootUuid, filepath);
						continue;
					}

					Gameplay::PrefabInstanceRecord& record = m_Scene->AddPrefabInstance(
						node["Path"] ? node["Path"].as<std::string>("") : std::string(), rootHandle->second);
					Gameplay::PendingPrefabInstanceRecord metadata;
					if (ParsePrefabBlockNode(node, rootUuid, &metadata))
					{
						record.Version = metadata.Version;
						record.EntityMapping = std::move(metadata.EntityMapping);
						record.PropertyOverrides = std::move(metadata.PropertyOverrides);
						record.StructuralOverrides = std::move(metadata.StructuralOverrides);
						RestoreMaterialOverrideMarkers(record, handlesByUuid);
					}

					const YAML::Node overrides = node["Overrides"];
					if (!overrides || !overrides.IsSequence())
						continue;
					for (const YAML::Node& entry : overrides)
					{
						if (!entry.IsMap() || !entry["Entity"] || !entry["Fields"])
							continue;
						const uint64_t entityUuid = entry["Entity"].as<uint64_t>(0);
						const auto entityHandle = handlesByUuid.find(UUID(entityUuid));
						if (entityHandle == handlesByUuid.end() || !registry.valid(entityHandle->second))
						{
							WLD_CORE_WARN("Scene prefab override references unknown entity UUID {0} in '{1}'; dropped",
								entityUuid, filepath);
							continue;
						}
						std::vector<std::string> fields;
						for (const YAML::Node& field : entry["Fields"])
							fields.push_back(field.as<std::string>());
						if (!fields.empty())
							record.Overrides[static_cast<uint32_t>(entityHandle->second)] = std::move(fields);
					}
				}
			}
		}

		return true;
	}

	//

	bool SceneSerializer::SerializeEntityDocument(const Entity& entity, const std::filesystem::path& filepath,
		std::string* error)
	{
		if (!entity.IsValid())
		{
			if (error) *error = "entity is not valid";
			return false;
		}
		Scene* scene = entity.GetScene();
		if (!scene)
		{
			if (error) *error = "entity has no scene";
			return false;
		}

		try
		{
			std::string yaml;
			if (!SerializeEntityDocumentToYaml(entity, &yaml, error))
				return false;

			if (filepath.has_parent_path())
				std::filesystem::create_directories(filepath.parent_path());

			std::ofstream fout(filepath);
			if (!fout.is_open())
			{
				if (error) *error = "cannot open for write: " + filepath.string();
				return false;
			}
			fout << yaml;
			return true;
		}
		catch (const std::exception& e)
		{
			if (error) *error = e.what();
			return false;
		}
	}

	bool SceneSerializer::SerializeEntityDocumentToYaml(const Entity& entity, std::string* outYaml,
		std::string* error)
	{
		if (!outYaml)
		{
			if (error) *error = "no output buffer";
			return false;
		}
		if (!entity.IsValid())
		{
			if (error) *error = "entity is not valid";
			return false;
		}
		Scene* scene = entity.GetScene();
		if (!scene)
		{
			if (error) *error = "entity has no scene";
			return false;
		}

		try
		{
			YAML::Emitter out;
			out << YAML::BeginMap;
			out << YAML::Key << "Entities" << YAML::Value << YAML::BeginSeq;
			{
				Schema::YamlSchemaWriter writer(out);
				const Gameplay::PrefabInstanceRecord* prefabInstance = nullptr;
				if (const Gameplay::PrefabInstanceRecord* candidate = scene->FindPrefabInstance(entity))
					if (candidate->Root == static_cast<entt::entity>(entity))
						prefabInstance = candidate;
				SerializeEntity(out, entity, scene->GetContext().Schemas(),
					scene->m_UnknownComponentNodes, writer, prefabInstance);
			}
			out << YAML::EndSeq;
			out << YAML::EndMap;
			*outYaml = out.c_str();
			return true;
		}
		catch (const std::exception& e)
		{
			if (error) *error = e.what();
			return false;
		}
	}

	size_t SceneSerializer::AppendEntityDocuments(Scene& scene, const std::vector<std::string>& documents,
		const std::vector<uint8_t>* skip, std::vector<Entity>* outApplied, std::string* error)
	{
		const Schema::SchemaRegistry& schemas = scene.GetContext().Schemas();
		entt::registry& registry = scene.GetRegistry();

		std::unordered_set<uint64_t> existing;
		for (const entt::entity handle : registry.view<UUIDComponent>())
			existing.insert(static_cast<uint64_t>(registry.get<UUIDComponent>(handle).ID));

		size_t applied = 0;
		YAML::Node document;
		for (size_t i = 0; i < documents.size(); ++i)
		{
			if (skip && i < skip->size() && (*skip)[i] != 0)
				continue;
			if (documents[i].empty())
				continue;

			try
			{
				document = YAML::Load(documents[i]);
			}
			catch (const std::exception& e)
			{
				if (error) *error = e.what();
				continue;
			}

			YAML::Node entities = document["Entities"];
			if (!entities || !entities.IsSequence())
				continue;

			for (YAML::Node node : entities)
			{
				const entt::entity handle = ApplyEntityNodeIfNew(scene, node, schemas, existing, error);
				if (handle == entt::null)
					continue;
				++applied;
				if (outApplied)
					outApplied->emplace_back(&scene, handle);
				uint64_t entityUuid = 0;
				if (TryGetEntityUuid(registry, handle, &entityUuid))
					CapturePreservedEntityData(scene, node, entityUuid);
			}
		}
		return applied;
	}

	void SceneSerializer::FinalizeEntityImport(Scene& scene)
	{
		entt::registry& registry = scene.GetRegistry();

		for (const entt::entity handle : registry.view<TransformComponent>())
			registry.get<TransformComponent>(handle).RecalculateTransform();

		RebuildHierarchyIndex(registry);

		if (!scene.m_PendingPrefabRecords.empty())
		{
			std::unordered_map<UUID, entt::entity> handlesByUuid;
			for (const entt::entity handle : registry.view<UUIDComponent>())
				handlesByUuid.emplace(registry.get<UUIDComponent>(handle).ID, handle);

			for (const Gameplay::PendingPrefabInstanceRecord& pending : scene.m_PendingPrefabRecords)
			{
				const auto rootHandle = handlesByUuid.find(UUID(pending.RootUuid));
				if (rootHandle == handlesByUuid.end() || !registry.valid(rootHandle->second))
				{
					WLD_CORE_WARN("Level import: prefab instance references unknown root UUID {0}; dropped",
						pending.RootUuid);
					continue;
				}
				Gameplay::PrefabInstanceRecord& record =
					scene.AddPrefabInstance(pending.PrefabPath, rootHandle->second);
				record.Version = pending.Version;
				record.EntityMapping = pending.EntityMapping;
				record.PropertyOverrides = pending.PropertyOverrides;
				record.StructuralOverrides = pending.StructuralOverrides;
				RestoreMaterialOverrideMarkers(record, handlesByUuid);
				for (const auto& [entityUuid, fields] : pending.Overrides)
				{
					const auto entityHandle = handlesByUuid.find(UUID(entityUuid));
					if (entityHandle == handlesByUuid.end() || !registry.valid(entityHandle->second))
					{
						WLD_CORE_WARN("Level import: prefab override references unknown entity UUID {0}; dropped",
							entityUuid);
						continue;
					}
					record.Overrides[static_cast<uint32_t>(entityHandle->second)] = fields;
				}
			}
			scene.m_PendingPrefabRecords.clear();
		}
	}

	size_t SceneSerializer::AppendEntityDocument(Scene& scene, const std::filesystem::path& filepath,
		std::string* error)
	{
		if (!std::filesystem::is_regular_file(filepath))
		{
			if (error) *error = "entity document not found: " + filepath.string();
			return 0;
		}

		YAML::Node data;
		try
		{
			data = YAML::LoadFile(filepath.string());
		}
		catch (const std::exception& e)
		{
			if (error) *error = e.what();
			return 0;
		}

		return AppendEntityNodes(scene, data, error);
	}

	size_t SceneSerializer::AppendEntityYaml(Scene& scene, const std::string& documentYaml, std::string* error)
	{
		YAML::Node data;
		try
		{
			data = YAML::Load(documentYaml);
		}
		catch (const std::exception& e)
		{
			if (error) *error = e.what();
			return 0;
		}
		return AppendEntityNodes(scene, data, error);
	}

	//
	size_t SceneSerializer::MergeEntityDocuments(Scene& scene, const std::vector<std::string>& documents,
		bool overwriteExisting, std::string* error)
	{
		const Schema::SchemaRegistry& schemas = scene.GetContext().Schemas();
		entt::registry& registry = scene.GetRegistry();

		std::unordered_map<uint64_t, entt::entity> handlesByUuid;
		for (const entt::entity handle : registry.view<UUIDComponent>())
			handlesByUuid.emplace(static_cast<uint64_t>(registry.get<UUIDComponent>(handle).ID), handle);

		std::unordered_set<uint64_t> existing;
		for (const auto& [uuid, handle] : handlesByUuid)
		{
			(void)handle;
			existing.insert(uuid);
		}

		size_t applied = 0;
		for (const std::string& documentYaml : documents)
		{
			if (documentYaml.empty())
				continue;
			YAML::Node document;
			try
			{
				document = YAML::Load(documentYaml);
			}
			catch (const std::exception& e)
			{
				if (error) *error = e.what();
				continue;
			}

			YAML::Node entities = document["Entities"];
			if (!entities || !entities.IsSequence())
				continue;

			for (YAML::Node node : entities)
			{
				if (!node.IsMap())
					continue;

				uint64_t uuid = 0;
				if (YAML::Node identity = node["World::UUIDComponent"])
					if (YAML::Node id = identity["ID"])
						if (YAML::Node raw = id["m_UUID"])
							uuid = raw.as<uint64_t>(0);

				const auto target = uuid != 0 ? handlesByUuid.find(uuid) : handlesByUuid.end();
				if (overwriteExisting && target != handlesByUuid.end() && registry.valid(target->second))
				{
					const entt::entity staged = ApplyEntityNode(scene, node, schemas, error);
					if (staged == entt::null)
						return applied;
					Entity stagedEntity(&scene, staged);
					Entity targetEntity(&scene, target->second);
					// The sparse root has already been materialized from the template
					// and its field-level overrides. Its dense snapshot predates reimport.
					const auto prefab = node[kPrefabBlockKey];
					if (prefab && prefab.IsMap() && prefab["Sparse"].as<bool>(false)
						&& prefab["Version"].as<unsigned>(1) >= 2 && MaterialSlotStorage::TemplateId(targetEntity))
					{
						if (stagedEntity.HasComponent<MeshRendererComponent>() && targetEntity.HasComponent<MeshRendererComponent>())
							stagedEntity.GetComponent<MeshRendererComponent>().Material = targetEntity.GetComponent<MeshRendererComponent>().Material;
						if (stagedEntity.HasComponent<SkinnedMeshRendererComponent>() && targetEntity.HasComponent<SkinnedMeshRendererComponent>())
							stagedEntity.GetComponent<SkinnedMeshRendererComponent>().Material = targetEntity.GetComponent<SkinnedMeshRendererComponent>().Material;
					}
					for (const Schema::TypeSchema* schema : schemas.List(Schema::TypeCategory::Component))
					{
						if (!schema || !schema->Storage || !schema->Storage->Add)
							continue;
						const entt::id_type componentId = schema->Storage->ComponentId;
						if (!stagedEntity.HasComponent(componentId))
							continue;
						if (schema->Storage->Copy)
							schema->Storage->Copy(static_cast<void*>(&targetEntity),
								static_cast<void*>(&stagedEntity));
						else if (!targetEntity.HasComponent(componentId))
							schema->Storage->Add(static_cast<void*>(&targetEntity));
					}
					registry.destroy(staged);
					CapturePreservedEntityData(scene, node, uuid);
					++applied;
					continue;
				}

				std::string applyError;
				const entt::entity handle = ApplyEntityNodeIfNew(scene, node, schemas, existing, &applyError);
				if (!applyError.empty())
				{
					if (error) *error = applyError;
					return applied;
				}
				if (handle == entt::null)
					continue;
				++applied;
				if (uuid != 0)
					handlesByUuid.emplace(uuid, handle);
				uint64_t appliedUuid = 0;
				if (TryGetEntityUuid(registry, handle, &appliedUuid))
					CapturePreservedEntityData(scene, node, appliedUuid);
			}
		}
		return applied;
	}

	bool SceneSerializer::ReadPrefabBlock(const std::string& documentYaml,
		Gameplay::PendingPrefabInstanceRecord* out)
	{
		if (!out || documentYaml.empty())
			return false;
		if (documentYaml.find(kPrefabBlockKey) == std::string::npos)
			return false;
		YAML::Node document;
		try
		{
			document = YAML::Load(documentYaml);
		}
		catch (const std::exception&)
		{
			return false;
		}
		YAML::Node entities = document["Entities"];
		if (!entities || !entities.IsSequence() || entities.size() == 0)
			return false;
		YAML::Node entity = entities[0];
		if (!entity || !entity.IsMap())
			return false;
		const auto prefab = entity[kPrefabBlockKey];
		if (prefab && prefab.IsMap() && prefab["Sparse"] && !prefab["Sparse"].as<bool>(false))
			return false;
		return ParsePrefabBlockNode(prefab, 0, out);
	}
	bool SceneSerializer::SerializeRuntime(const std::string&)
	{
		return false;
	}

	bool SceneSerializer::DeserializeRuntime(const std::string&)
	{
		return false;
	}
}


