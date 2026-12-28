#include "wldpch.h"
#include "World/Level/Authoring/LevelPackage.h"

#include "World/Core/Log.h"
#include "World/Core/WorldContext.h"
#include "World/Renderer/EditorCamera.h"
#include "World/Scene/Components.h"
#include "World/Scene/Entity.h"
#include "World/Scene/Scene.h"
#include "World/Scene/SceneSerializer.h"
#include "World/Gameplay/Prefab/Prefab.h"
#include "World/Gameplay/Prefab/PrefabDiffSerializer.h"
#include "World/Schema/SchemaWriter.h"

#include <algorithm>
#include <chrono>
#include <fstream>
#include <set>
#include <unordered_map>
#include <unordered_set>
#include <yaml-cpp/yaml.h>

namespace World::Level
{
	namespace
	{
		constexpr const char* kEntitiesDirName = "entities";

		//
		std::string SubtreeShape(const entt::registry& registry, const std::vector<entt::entity>& order)
		{
			std::unordered_map<entt::entity, size_t> indexOf;
			indexOf.reserve(order.size());
			for (size_t index = 0; index < order.size(); ++index)
				indexOf.emplace(order[index], index);

			std::string shape;
			shape.reserve(order.size() * 4);
			for (const entt::entity handle : order)
			{
				long long parent = -1;
				if (const auto* hierarchy = registry.try_get<HierarchyComponent>(handle))
				{
					if (hierarchy->Parent != entt::null)
					{
						const auto found = indexOf.find(hierarchy->Parent);
						if (found != indexOf.end())
							parent = static_cast<long long>(found->second);
					}
				}
				shape += std::to_string(parent);
				shape += ',';
			}
			return shape;
		}
		//
		std::string ComponentFingerprint(const std::string& documentYaml)
		{
			if (documentYaml.empty())
				return {};
			try
			{
				YAML::Node document = YAML::Load(documentYaml);
				YAML::Node entities = document["Entities"];
				if (!entities || !entities.IsSequence() || entities.size() == 0)
					return documentYaml;
				YAML::Node entity = entities[0];
				if (!entity || !entity.IsMap())
					return documentYaml;

				YAML::Emitter out;
				out << YAML::BeginMap;
				for (const auto& kv : entity)
				{
					const std::string key = kv.first.as<std::string>();
					if (key == "World::UUIDComponent" || key == "Prefab" || key == "World::HierarchyComponent")
						continue;
					out << YAML::Key << key << YAML::Value << kv.second;
				}
				out << YAML::EndMap;
				return out.c_str();
			}
			catch (const std::exception&)
			{
				return documentYaml;
			}
		}
		constexpr const char* kEntityExtension = ".entity";
	}

	struct LevelPackage::Impl
	{
		std::string Id;
		std::string Name;
		LevelPartitionSettings Partition;
		LevelWorldSettings World;
		std::vector<DataLayerDefinition> DataLayers;
		std::vector<EntityDescriptor> Entities;
	};

	namespace
	{
		bool IsSingleBit(uint32_t mask)
		{
			return mask != 0 && (mask & (mask - 1)) == 0;
		}

		uint32_t BitIndex(uint32_t singleBit)
		{
			uint32_t index = 0;
			while (singleBit > 1)
			{
				singleBit >>= 1;
				++index;
			}
			return index;
		}

		void ApplyInlinePropertyOverrides(Scene& scene,
			const Gameplay::PendingPrefabInstanceRecord& block,
			const std::unordered_map<Gameplay::PrefabLocalId, uint64_t>& mapping)
		{
			const Schema::SchemaRegistry& schemas = scene.GetContext().Schemas();
			entt::registry& registry = scene.GetRegistry();
			std::unordered_map<uint64_t, entt::entity> handlesByUuid;
			for (const entt::entity handle : registry.view<UUIDComponent>())
				handlesByUuid.emplace(static_cast<uint64_t>(registry.get<UUIDComponent>(handle).ID), handle);

			Schema::YamlSchemaReader reader;
			for (const auto& [localId, compOverrides] : block.PropertyOverrides)
			{
				auto mapIt = mapping.find(localId);
				if (mapIt == mapping.end())
					continue;
				auto handleIt = handlesByUuid.find(mapIt->second);
				if (handleIt == handlesByUuid.end())
					continue;

				Entity entity(&scene, handleIt->second);
				for (const auto& [compName, yamlFields] : compOverrides)
				{
					const Schema::TypeSchema* schema = schemas.Find(compName);
					if (!schema)
						schema = schemas.Find("World::" + compName);
					if (!schema || !schema->Storage)
						continue;

					if (!entity.HasComponent(schema->Storage->ComponentId))
						continue;
					void* rawInstance = entity.GetComponent(schema->Storage->ComponentId);
					if (!rawInstance)
						continue;

					try
					{
						YAML::Node node = YAML::Load(yamlFields);
						reader.ReadFields(*schema, rawInstance, node);
					}
					catch (const std::exception& e)
					{
						WLD_CORE_WARN("ApplyInlinePropertyOverrides: failed to parse '{0}': {1}", compName, e.what());
					}
				}
			}
		}
	}

	bool NormalizeDataLayers(std::vector<DataLayerDefinition>& layers)
	{
		std::vector<DataLayerDefinition> cleaned;
		cleaned.reserve(layers.size());
		for (const DataLayerDefinition& layer : layers)
		{
			if (!IsSingleBit(layer.LayerMask))
				continue;
			bool duplicate = false;
			for (const DataLayerDefinition& kept : cleaned)
				if (kept.LayerMask == layer.LayerMask)
				{
					duplicate = true;
					break;
				}
			if (duplicate)
				continue;
			cleaned.push_back(layer);
		}

		for (DataLayerDefinition& layer : cleaned)
			if (layer.Name.empty())
				layer.Name = "Layer" + std::to_string(BitIndex(layer.LayerMask) + 1);

		std::sort(cleaned.begin(), cleaned.end(),
			[](const DataLayerDefinition& a, const DataLayerDefinition& b) { return a.LayerMask < b.LayerMask; });

		if (cleaned.empty())
			cleaned.push_back({ 1u, "Base_World", true });

		const bool changed = cleaned.size() != layers.size() || [&]
		{
			for (size_t i = 0; i < cleaned.size(); ++i)
				if (cleaned[i].LayerMask != layers[i].LayerMask || cleaned[i].Name != layers[i].Name
					|| cleaned[i].DefaultActive != layers[i].DefaultActive)
					return true;
			return false;
		}();

		layers = std::move(cleaned);
		return changed;
	}

	uint32_t NextFreeLayerMask(const std::vector<DataLayerDefinition>& layers)
	{
		for (uint32_t bit = 0; bit < 32; ++bit)
		{
			const uint32_t candidate = 1u << bit;
			bool used = false;
			for (const DataLayerDefinition& layer : layers)
				if ((layer.LayerMask & candidate) != 0)
				{
					used = true;
					break;
				}
			if (!used)
				return candidate;
		}
		return 0;
	}

	bool IsMaskCoveredByLayers(uint32_t mask, const std::vector<DataLayerDefinition>& layers)
	{
		if (mask == 0)
			return true;
		uint32_t declared = 0;
		for (const DataLayerDefinition& layer : layers)
			declared |= layer.LayerMask;
		return (mask & ~declared) == 0;
	}

	LevelPackage::LevelPackage()
		: m_Impl(std::make_unique<Impl>())
	{
	}

	LevelPackage::~LevelPackage() = default;
	LevelPackage::LevelPackage(LevelPackage&& other) noexcept = default;
	LevelPackage& LevelPackage::operator=(LevelPackage&& other) noexcept = default;

	const std::string& LevelPackage::GetId() const { return m_Impl->Id; }
	void LevelPackage::SetId(const std::string& id) { m_Impl->Id = id; }

	const std::string& LevelPackage::GetName() const { return m_Impl->Name; }
	void LevelPackage::SetName(const std::string& name) { m_Impl->Name = name; }

	const LevelPartitionSettings& LevelPackage::GetPartitionSettings() const { return m_Impl->Partition; }
	void LevelPackage::SetPartitionSettings(const LevelPartitionSettings& settings) { m_Impl->Partition = settings; }

	uint32_t LevelPackage::GetGridCellSize() const { return m_Impl->Partition.GridCellSize; }
	void LevelPackage::SetGridCellSize(uint32_t size) { m_Impl->Partition.GridCellSize = size > 0 ? size : 64; }

	const LevelWorldSettings& LevelPackage::GetWorld() const { return m_Impl->World; }
	LevelWorldSettings& LevelPackage::GetWorld() { return m_Impl->World; }

	const std::vector<DataLayerDefinition>& LevelPackage::GetDataLayers() const { return m_Impl->DataLayers; }
	std::vector<DataLayerDefinition>& LevelPackage::GetDataLayers() { return m_Impl->DataLayers; }

	size_t LevelPackage::GetEntityCount() const { return m_Impl->Entities.size(); }
	const EntityDescriptor& LevelPackage::GetEntity(size_t index) const { return m_Impl->Entities[index]; }
	EntityDescriptor& LevelPackage::GetMutableEntity(size_t index) { return m_Impl->Entities[index]; }

	void LevelPackage::AddEntity(const EntityDescriptor& entity)
	{
		for (auto& existing : m_Impl->Entities)
			if (existing.EntityUUID == entity.EntityUUID)
			{
				existing = entity;
				return;
			}
		m_Impl->Entities.push_back(entity);
	}

	const EntityDescriptor* LevelPackage::FindEntity(uint64_t entityUuid) const
	{
		for (const auto& entity : m_Impl->Entities)
			if (entity.EntityUUID == entityUuid)
				return &entity;
		return nullptr;
	}

	std::filesystem::path LevelPackage::ContentDir() const
	{
		if (m_EntryPath.empty())
			return {};
		const std::filesystem::path contentRoot = m_EntryPath.parent_path().parent_path();
		const std::string id = m_Impl->Id.empty() ? m_EntryPath.stem().string() : m_Impl->Id;
		return contentRoot / LevelsDirName / id;
	}

	bool LevelPackage::SaveEntry(std::string* outError) const
	{
		try
		{
			YAML::Emitter out;
			out << YAML::BeginMap;
			out << YAML::Key << "Id" << YAML::Value << m_Impl->Id;
			out << YAML::Key << "Name" << YAML::Value << m_Impl->Name;
			if (!m_Impl->Partition.IsDefault())
			{
				out << YAML::Key << "Partition" << YAML::Value << YAML::BeginMap;
				out << YAML::Key << "GridCellSize" << YAML::Value << m_Impl->Partition.GridCellSize;
				std::string planeStr = "HorizontalXZ";
				switch (m_Impl->Partition.GridPlane)
				{
				case PartitionGridPlane::VerticalXY: planeStr = "VerticalXY"; break;
				case PartitionGridPlane::VerticalZY: planeStr = "VerticalZY"; break;
				case PartitionGridPlane::Isometric:  planeStr = "Isometric"; break;
				case PartitionGridPlane::Full3D:     planeStr = "Full3D"; break;
				default: planeStr = "HorizontalXZ"; break;
				}
				out << YAML::Key << "GridPlane" << YAML::Value << planeStr;
				out << YAML::Key << "StreamingRadius" << YAML::Value << m_Impl->Partition.StreamingRadius;
				out << YAML::EndMap;
			}
			else
			{
				out << YAML::Key << "GridCellSize" << YAML::Value << m_Impl->Partition.GridCellSize;
			}

			if (!m_Impl->World.IsDefault())
			{
				out << YAML::Key << "World" << YAML::Value << YAML::BeginMap;
				if (m_Impl->World.HasGravityOverride)
					out << YAML::Key << "gravity" << YAML::Value << m_Impl->World.Gravity;
				if (m_Impl->World.PhysicsDebug)
					out << YAML::Key << "physics_debug" << YAML::Value << true;
				if (!m_Impl->World.LevelScript.empty())
					out << YAML::Key << "level_script" << YAML::Value << m_Impl->World.LevelScript;
				if (!m_Impl->World.UiEntry.empty())
					out << YAML::Key << "ui_entry" << YAML::Value << m_Impl->World.UiEntry;
				out << YAML::EndMap;
			}

			NormalizeDataLayers(m_Impl->DataLayers);
			if (!m_Impl->DataLayers.empty())
			{
				out << YAML::Key << "DataLayers" << YAML::Value << YAML::BeginSeq;
				for (const auto& layer : m_Impl->DataLayers)
				{
					out << YAML::BeginMap;
					out << YAML::Key << "Mask" << YAML::Value << layer.LayerMask;
					out << YAML::Key << "Name" << YAML::Value << layer.Name;
					out << YAML::Key << "DefaultActive" << YAML::Value << layer.DefaultActive;
					out << YAML::EndMap;
				}
				out << YAML::EndSeq;
			}
			out << YAML::EndMap;

			const std::filesystem::path path = m_EntryPath;
			if (path.empty())
			{
				if (outError) *outError = "level entry path is empty";
				return false;
			}
			if (path.has_parent_path())
				std::filesystem::create_directories(path.parent_path());

			std::ofstream fout(path);
			if (!fout.is_open())
			{
				if (outError) *outError = "cannot write level entry: " + path.u8string();
				return false;
			}
			fout << out.c_str();
			return true;
		}
		catch (const std::exception& e)
		{
			if (outError) *outError = e.what();
			return false;
		}
	}

	bool LevelPackage::Save(const std::filesystem::path& entryPath, std::string* outError)
	{
		const std::filesystem::path previousEntry = m_EntryPath;
		m_EntryPath = entryPath;

		if (m_Impl->Id.empty())
			m_Impl->Id = entryPath.stem().string();

		if (!SaveEntry(outError))
		{
			m_EntryPath = previousEntry;
			return false;
		}

		try
		{
			const std::filesystem::path entitiesDir = ContentDir() / kEntitiesDirName;
			std::filesystem::create_directories(entitiesDir);

			std::set<std::string> liveFiles;
			for (const auto& entity : m_Impl->Entities)
			{
				const std::string filename = std::to_string(entity.EntityUUID) + kEntityExtension;
				liveFiles.insert(filename);
				const std::filesystem::path entityPath = entitiesDir / filename;
				if (!const_cast<EntityDescriptor&>(entity).Save(entityPath, outError))
					return false;
			}

			for (const auto& entry : std::filesystem::directory_iterator(entitiesDir))
			{
				if (!entry.is_regular_file() || entry.path().extension() != kEntityExtension)
					continue;
				if (liveFiles.count(entry.path().filename().string()) != 0)
					continue;
				std::error_code removeError;
				std::filesystem::remove(entry.path(), removeError);
			}
			return true;
		}
		catch (const std::exception& e)
		{
			if (outError) *outError = e.what();
			return false;
		}
	}

	bool LevelPackage::LoadEntry(const std::filesystem::path& entryPath, std::string* outError)
	{
		if (!std::filesystem::is_regular_file(entryPath))
		{
			if (outError) *outError = "level entry not found: " + entryPath.u8string();
			return false;
		}

		try
		{
			YAML::Node root = YAML::LoadFile(entryPath.string());
			if (!root || !root.IsMap())
			{
				if (outError) *outError = "level entry is not a map: " + entryPath.u8string();
				return false;
			}

			m_EntryPath = entryPath;
			m_Impl->Id = root["Id"] ? root["Id"].as<std::string>("") : std::string();
			if (m_Impl->Id.empty())
				m_Impl->Id = entryPath.stem().string();
			m_Impl->Name = root["Name"] ? root["Name"].as<std::string>("") : std::string();
			if (m_Impl->Name.empty())
				m_Impl->Name = m_Impl->Id;
			m_Impl->Partition = LevelPartitionSettings {};
			if (YAML::Node partition = root["Partition"])
			{
				m_Impl->Partition.GridCellSize = partition["GridCellSize"] ? partition["GridCellSize"].as<uint32_t>(64) : 64u;
				const std::string planeStr = partition["GridPlane"] ? partition["GridPlane"].as<std::string>("HorizontalXZ") : "HorizontalXZ";
				if (planeStr == "VerticalXY") m_Impl->Partition.GridPlane = PartitionGridPlane::VerticalXY;
				else if (planeStr == "VerticalZY") m_Impl->Partition.GridPlane = PartitionGridPlane::VerticalZY;
				else if (planeStr == "Isometric")  m_Impl->Partition.GridPlane = PartitionGridPlane::Isometric;
				else if (planeStr == "Full3D")     m_Impl->Partition.GridPlane = PartitionGridPlane::Full3D;
				else m_Impl->Partition.GridPlane = PartitionGridPlane::HorizontalXZ;
				m_Impl->Partition.StreamingRadius = partition["StreamingRadius"] ? partition["StreamingRadius"].as<float>(128.0f) : 128.0f;
			}
			else if (YAML::Node cellSize = root["GridCellSize"])
			{
				m_Impl->Partition.GridCellSize = cellSize.as<uint32_t>(64);
			}

			m_Impl->World = LevelWorldSettings {};
			if (YAML::Node world = root["World"])
			{
				if (world["gravity"])
				{
					m_Impl->World.Gravity = world["gravity"].as<float>(m_Impl->World.Gravity);
					m_Impl->World.HasGravityOverride = true;
				}
				if (world["physics_debug"])
					m_Impl->World.PhysicsDebug = world["physics_debug"].as<bool>(false);
				if (world["level_script"])
					m_Impl->World.LevelScript = world["level_script"].as<std::string>(std::string());
				if (world["ui_entry"])
					m_Impl->World.UiEntry = world["ui_entry"].as<std::string>();
			}

			m_Impl->DataLayers.clear();
			if (YAML::Node layers = root["DataLayers"])
			{
				for (const auto& layerNode : layers)
				{
					DataLayerDefinition def;
					if (layerNode["Mask"]) def.LayerMask = layerNode["Mask"].as<uint32_t>(1);
					if (layerNode["Name"]) def.Name = layerNode["Name"].as<std::string>();
					if (layerNode["DefaultActive"]) def.DefaultActive = layerNode["DefaultActive"].as<bool>(true);
					m_Impl->DataLayers.push_back(def);
				}
			}

			NormalizeDataLayers(m_Impl->DataLayers);

			m_Impl->Entities.clear();
			return true;
		}
		catch (const std::exception& error)
		{
			if (outError) *outError = error.what();
			return false;
		}
	}

	bool LevelPackage::Load(const std::filesystem::path& entryPath, std::string* outError)
	{
		return LoadWithProgress(entryPath, nullptr, nullptr, outError);
	}

	bool LevelPackage::LoadWithProgress(const std::filesystem::path& entryPath,
		std::atomic<size_t>* outDone, std::atomic<size_t>* outTotal, std::string* outError)
	{
		if (outDone) outDone->store(0, std::memory_order_relaxed);
		if (outTotal) outTotal->store(0, std::memory_order_relaxed);
		if (!LoadEntry(entryPath, outError))
			return false;

		try
		{
			const std::filesystem::path entitiesDir = ContentDir() / kEntitiesDirName;
			if (std::filesystem::exists(entitiesDir))
			{
				std::vector<std::filesystem::path> entityFiles;
				for (const auto& entry : std::filesystem::directory_iterator(entitiesDir))
				{
					if (entry.is_regular_file() && entry.path().extension() == kEntityExtension)
						entityFiles.push_back(entry.path());
				}
				if (outTotal)
					outTotal->store(entityFiles.size(), std::memory_order_release);
				m_Impl->Entities.reserve(entityFiles.size());
				for (size_t i = 0; i < entityFiles.size(); ++i)
				{
					EntityDescriptor entity;
					if (!entity.Load(entityFiles[i], outError))
						return false;
					m_Impl->Entities.push_back(std::move(entity));
					if (outDone)
						outDone->store(i + 1, std::memory_order_release);
				}
			}
			return true;
		}
		catch (const std::exception& error)
		{
			if (outError) *outError = error.what();
			return false;
		}
	}

	bool LevelPackage::CreateEmpty(WorldContext& context, const std::filesystem::path& entryPath,
		const std::string& id, std::string* error)
	{
		if (entryPath.empty() || id.empty())
		{
			if (error) *error = "level entry path or id is empty";
			return false;
		}

		std::error_code ec;
		if (std::filesystem::exists(entryPath, ec))
		{
			if (error) *error = "level entry already exists: " + entryPath.u8string();
			return false;
		}

		LevelPackage package;
		package.SetId(id);

		const std::filesystem::path contentDir = [&entryPath, &id]()
		{
			const std::filesystem::path contentRoot = entryPath.parent_path().parent_path();
			return contentRoot / LevelsDirName / id;
		}();
		if (std::filesystem::is_directory(contentDir, ec) && !std::filesystem::is_empty(contentDir, ec))
		{
			if (error) *error = "level content directory already exists and is not empty: "
				+ contentDir.u8string();
			return false;
		}

		//
		Scene scene(context);
		{
			Entity camera = Entity::CreateEntity(&scene, "Camera3D");
			camera.AddComponent<TransformComponent>(glm::vec3 { 0.0f, 1.0f, 5.0f });
			CameraComponent cameraComponent;
			cameraComponent.Camera.m_ProjectionType = CameraSettings::ProjectionType::Perspective;
			cameraComponent.Camera.m_PerspectiveFarClip = 200.0f;
			cameraComponent.Primary = true;
			camera.AddComponent<CameraComponent>(cameraComponent);
			camera.AddComponent<LevelEntityComponent>(LevelEntityComponent { 1u });

			Entity light = Entity::CreateEntity(&scene, "Directional Light");
			light.AddComponent<TransformComponent>();
			light.AddComponent<DirectionalLightComponent>();
			light.AddComponent<LevelEntityComponent>(LevelEntityComponent { 1u });

			Entity cube = Entity::CreateEntity(&scene, "Cube");
			cube.AddComponent<TransformComponent>(glm::vec3 { 0.0f, 0.0f, 0.0f });
			MeshRendererComponent renderer;
			renderer.Primitive = MeshRendererComponent::PrimitiveShape::Cube;
			renderer.Color = glm::vec4 { 0.82f, 0.82f, 0.86f, 1.0f };
			cube.AddComponent<MeshRendererComponent>(renderer);
			cube.AddComponent<LevelEntityComponent>(LevelEntityComponent { 1u });
		}

		package.CaptureFromScene(scene, id, 64);
		package.GetDataLayers().push_back({ 1u, "Base_World", true });
		return package.Save(entryPath, error);
	}

	void LevelPackage::CaptureFromScene(Scene& scene, const std::string& levelName, uint32_t gridCellSize)
	{
		m_Impl->Name = levelName;
		m_Impl->Partition.GridCellSize = gridCellSize > 0 ? gridCellSize : 64;
		m_Impl->Entities.clear();

		const Scene::WorldSettings& world = scene.GetWorldSettings();
		m_Impl->World = LevelWorldSettings {};
		if (world.HasGravityOverride())
		{
			m_Impl->World.Gravity = world.Gravity;
			m_Impl->World.HasGravityOverride = true;
		}
		m_Impl->World.PhysicsDebug = world.PhysicsDebug;
		m_Impl->World.LevelScript = world.LevelScript;
		m_Impl->World.UiEntry = world.UiEntry;

		entt::registry& registry = scene.GetRegistry();

		//
		//
		const std::filesystem::path contentRoot = ContentDir().parent_path().parent_path();
		std::unordered_set<entt::entity> sparseSkipped;

		struct TemplateCache
		{
			bool Loaded = false;
			bool Failed = false;
			Ref<Scene> StagingScene;
			std::vector<entt::entity> Order;
			std::vector<std::string> Docs;
			std::string Shape;
		};
		std::unordered_map<std::string, TemplateCache> templates;

		for (Gameplay::PrefabInstanceRecord& record : scene.PrefabInstances())
		{
			record.SparsePlacement = false;
			if (!record.IsValid() || record.PrefabPath.empty() || contentRoot.empty())
				continue;
			if (!registry.valid(record.Root))
				continue;

			TemplateCache& cache = templates[record.PrefabPath];
			if (!cache.Loaded)
			{
				cache.Loaded = true;
				const std::filesystem::path prefabPath =
					contentRoot / std::filesystem::u8path(record.PrefabPath);
				std::error_code ec;
				if (!std::filesystem::is_regular_file(prefabPath, ec))
				{
					cache.Failed = true;
					WLD_CORE_WARN("LevelPackage: prefab '{0}' cannot be resolved under '{1}'; "
						"writing every entity of its instances (dense)",
						record.PrefabPath, contentRoot.u8string());
				}
				else
				{
					const Ref<Scene> staging = CreateRef<Scene>(scene.GetContext());
					SceneSerializer serializer(staging);
					if (!serializer.Deserialize(prefabPath.string()))
					{
						cache.Failed = true;
					}
					else
					{
						entt::entity prefabRoot = entt::null;
						for (const auto entity : staging->GetRegistry().view<UUIDComponent>())
						{
							const auto* hierarchy = staging->GetRegistry().try_get<HierarchyComponent>(entity);
							if (!hierarchy || hierarchy->Parent == entt::null || !staging->GetRegistry().valid(hierarchy->Parent))
							{
								prefabRoot = entity;
								break;
							}
						}
						if (prefabRoot == entt::null)
						{
							cache.Failed = true;
						}
						else
						{
							cache.StagingScene = staging;
							Gameplay::FlattenInstanceSubtree(staging->GetRegistry(),
								prefabRoot, cache.Order);
							cache.Shape = SubtreeShape(staging->GetRegistry(), cache.Order);
						}
					}
				}
			}
			if (cache.Failed)
				continue;

			std::vector<entt::entity> order;
			Gameplay::FlattenInstanceSubtree(registry, record.Root, order);
			if (order.size() != cache.Order.size())
			{
				WLD_CORE_WARN("LevelPackage: prefab instance '{0}' has {1} entities but its template has {2}; "
					"writing every entity of the instance (dense)",
					record.PrefabPath, order.size(), cache.Order.size());
				continue;
			}
			if (SubtreeShape(registry, order) != cache.Shape)
			{
				WLD_CORE_WARN("LevelPackage: prefab instance '{0}' no longer matches its template's structure; "
					"writing every entity of the instance (dense)", record.PrefabPath);
				continue;
			}

			record.Version = 2;
			record.SparsePlacement = true;
			record.EntityMapping.clear();
			record.PropertyOverrides.clear();

			const size_t matchCount = std::min(cache.Order.size(), order.size());
			for (size_t i = 0; i < matchCount; ++i)
			{
				const entt::entity tmplHandle = cache.Order[i];
				const entt::entity instHandle = order[i];
				const auto* tmplUuid = cache.StagingScene->GetRegistry().try_get<UUIDComponent>(tmplHandle);
				const auto* instUuid = registry.try_get<UUIDComponent>(instHandle);
				if (!tmplUuid || !instUuid)
					continue;

				const Gameplay::PrefabLocalId localId = static_cast<uint64_t>(tmplUuid->ID);
				record.EntityMapping[localId] = static_cast<uint64_t>(instUuid->ID);

				std::unordered_map<std::string, std::string> overrides;
				const Entity instEntity(const_cast<Scene*>(&scene), instHandle);
				const Entity tmplEntity(cache.StagingScene.get(), tmplHandle);
				if (Gameplay::PrefabDiffSerializer::DiffEntityComponents(
					instEntity, tmplEntity, scene.GetContext().Schemas(), overrides))
				{
					record.PropertyOverrides[localId] = std::move(overrides);
				}
			}

			for (size_t index = 1; index < order.size(); ++index)
			{
				sparseSkipped.insert(order[index]);
			}
		}

		for (const entt::entity handle : registry.view<UUIDComponent>())
		{
			if (sparseSkipped.count(handle) != 0)
				continue;
			const Entity entity(&scene, handle);

			EntityDescriptor descriptor;
			std::string documentError;
			if (!SceneSerializer::SerializeEntityDocumentToYaml(entity, &descriptor.DocumentYaml, &documentError))
				continue;
			descriptor.RefreshDerivedFromDocument();
			m_Impl->Entities.push_back(std::move(descriptor));
		}
	}

	bool LevelPackage::BeginInstantiate(WorldContext& context, InstantiateState& outState) const
	{
		outState = InstantiateState {};
		outState.TargetScene = CreateRef<Scene>(context);
		outState.ContentRoot = ContentDir().parent_path().parent_path();
		outState.PrefabsDone = outState.ContentRoot.empty() || m_Impl->Entities.empty();
		outState.Finalized = false;
		return outState.TargetScene != nullptr;
	}

	bool LevelPackage::StepInstantiate(InstantiateState& state, size_t maxEntitiesPerStep, double maxMilliseconds) const
	{
		if (state.Finalized)
			return true;
		if (!state.TargetScene)
			return false;

		Scene& scene = *state.TargetScene;
		const auto startTime = std::chrono::steady_clock::now();
		const auto budgetExceeded = [&]() -> bool
		{
			if (maxMilliseconds <= 0.0)
				return false;
			const double elapsedMs = std::chrono::duration<double, std::milli>(
				std::chrono::steady_clock::now() - startTime).count();
			return elapsedMs >= maxMilliseconds;
		};

		while (!state.PrefabsDone && state.PrefabIndex < m_Impl->Entities.size())
		{
			const EntityDescriptor& descriptor = m_Impl->Entities[state.PrefabIndex++];
			if (!descriptor.DocumentYaml.empty())
			{
				Gameplay::PendingPrefabInstanceRecord block;
				if (SceneSerializer::ReadPrefabBlock(descriptor.DocumentYaml, &block) && !block.PrefabPath.empty())
				{
					const std::filesystem::path prefabPath =
						state.ContentRoot / std::filesystem::u8path(block.PrefabPath);
					std::error_code ec;
					if (!std::filesystem::is_regular_file(prefabPath, ec))
					{
						WLD_CORE_WARN("LevelPackage '{0}': sparse instance references missing prefab '{1}'; "
							"only the entities that have their own document will load",
							m_Impl->Id, block.PrefabPath);
					}
					else if (block.Version == 2 || !block.EntityMapping.empty())
					{
						std::unordered_map<Gameplay::PrefabLocalId, uint64_t> mapping = block.EntityMapping;
						const Gameplay::PrefabInstanceResult staged = Gameplay::InstantiateFromFileWithMapping(
							prefabPath, scene, entt::null, mapping, block.StructuralOverrides.Tombstones);
						if (staged.IsValid())
							ApplyInlinePropertyOverrides(scene, block, mapping);
						else
							WLD_CORE_WARN("LevelPackage '{0}': failed to rebuild sparse V2 instance from '{1}'",
								m_Impl->Id, block.PrefabPath);
					}
					else if (!block.EntityUuids.empty())
					{
						const Gameplay::PrefabInstanceResult staged = Gameplay::InstantiateFromFileWithIds(
							prefabPath, scene, entt::null, block.EntityUuids);
						if (!staged.IsValid())
							WLD_CORE_WARN("LevelPackage '{0}': failed to rebuild sparse instance from '{1}'",
								m_Impl->Id, block.PrefabPath);
					}
				}
			}
			if (state.PrefabIndex >= m_Impl->Entities.size())
				state.PrefabsDone = true;
			if (budgetExceeded())
				return false;
		}
		state.PrefabsDone = true;

		size_t stepCount = 0;
		const size_t limit = (maxEntitiesPerStep == 0) ? m_Impl->Entities.size() : maxEntitiesPerStep;
		std::vector<std::string> batchDocs;
		batchDocs.reserve(std::min<size_t>(limit, 32u));
		while (state.EntityIndex < m_Impl->Entities.size() && stepCount < limit)
		{
			const size_t chunk = (maxMilliseconds > 0.0) ? std::min<size_t>(limit - stepCount, 4u) : (limit - stepCount);
			batchDocs.clear();
			for (size_t k = 0; k < chunk && state.EntityIndex < m_Impl->Entities.size(); ++k)
			{
				const EntityDescriptor& descriptor = m_Impl->Entities[state.EntityIndex++];
				if (!descriptor.DocumentYaml.empty())
					batchDocs.push_back(descriptor.DocumentYaml);
				++stepCount;
			}
			if (!batchDocs.empty())
			{
				std::string mergeError;
				SceneSerializer::MergeEntityDocuments(scene, batchDocs, /*overwriteExisting*/ true, &mergeError);
				if (!mergeError.empty())
				{
					WLD_CORE_WARN("LevelPackage '{0}': Failed to merge partial entity documents: {1}", m_Impl->Name, mergeError);
				}
			}
			if (budgetExceeded())
				break;
		}

		if (state.EntityIndex < m_Impl->Entities.size())
			return false;

		SceneSerializer::FinalizeEntityImport(scene);
		// Defaults apply to both streamed and synchronous instantiation. Leave
		// undeclared bits untouched for legacy levels with sparse layer metadata.
		uint32_t initialLayers = ~uint32_t{0};
		for (const auto& layer : m_Impl->DataLayers)
			if (!layer.DefaultActive) initialLayers &= ~layer.LayerMask;
		scene.SetActiveDataLayers(initialLayers);
		Scene::WorldSettings& world = scene.GetWorldSettings();
		world = Scene::WorldSettings {};
		if (m_Impl->World.HasGravityOverride)
			world.Gravity = m_Impl->World.Gravity;
		if (m_Impl->World.PhysicsDebug)
			world.PhysicsDebug = true;
		world.LevelScript = m_Impl->World.LevelScript;
		world.UiEntry = m_Impl->World.UiEntry;
		state.Finalized = true;
		return true;
	}

	Ref<Scene> LevelPackage::Instantiate(WorldContext& context) const
	{
		InstantiateState state;
		if (!BeginInstantiate(context, state))
			return nullptr;
		StepInstantiate(state, 0u, 0.0);
		return state.TargetScene;
	}
}


