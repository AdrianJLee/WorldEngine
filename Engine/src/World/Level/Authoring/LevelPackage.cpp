#include "wldpch.h"
#include "World/Level/Authoring/LevelPackage.h"

#include "World/Core/Log.h"
#include "World/Core/WorldContext.h"
#include "World/Renderer/EditorCamera.h"
#include "World/Scene/Components.h"
#include "World/Scene/Entity.h"
#include "World/Scene/MaterialSlotOverrides.h"
#include "World/Scene/Scene.h"
#include "World/Scene/SceneSerializer.h"
#include "World/Gameplay/Prefab/Prefab.h"
#include "World/Gameplay/Prefab/PrefabDiffSerializer.h"
#include "World/Schema/SchemaWriter.h"

#include <algorithm>
#include <chrono>
#include <fstream>
#include <map>
#include <mutex>
#include <stdexcept>
#include <array>
#ifdef _WIN32
#include <share.h>
#endif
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
		std::string Version;
		std::string ManifestVersion;
		std::string CaptureError;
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

		std::filesystem::path PrefabSource(Scene& scene, const std::string& logical,
			const std::filesystem::path& contentRoot)
		{
			namespace fs = std::filesystem;
			const auto relative = fs::u8path(logical).lexically_normal();
			if (relative.empty() || relative.has_root_path() || *relative.begin() == ".."
				|| logical.find(':') != std::string::npos)
				return {};
			if (scene.GetContext().Vfs().Exists(relative.generic_u8string()))
				return relative;
			if (contentRoot.empty())
				return {};
			std::error_code ec;
			const auto root = fs::weakly_canonical(contentRoot, ec);
			if (ec || root.empty())
				return {};
			const auto file = fs::weakly_canonical(root / relative, ec);
			const auto inside = file.lexically_relative(root);
			if (ec || inside.empty() || inside.has_root_path() || *inside.begin() == ".." || !fs::is_regular_file(file, ec))
				return {};
			return file;
		}

		bool ApplyInlinePropertyOverrides(Scene& scene,
			const Gameplay::PendingPrefabInstanceRecord& block,
			const std::unordered_map<Gameplay::PrefabLocalId, uint64_t>& mapping,
			const std::vector<entt::entity>& subtree, std::string* error)
		{
			const Schema::SchemaRegistry& schemas = scene.GetContext().Schemas();
			entt::registry& registry = scene.GetRegistry();
			std::unordered_map<uint64_t, entt::entity> handlesByUuid;
			for (const entt::entity handle : subtree)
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

					if (schema->Id.Name == "World::MaterialSlotOverridesComponent")
					{
						if (!MaterialSlotStorage::ApplyDiff(entity, yamlFields, error))
							return false;
						continue;
					}
					if (!entity.HasComponent(schema->Storage->ComponentId))
					{
						if (!schema->Storage->Add || schema->NotInPrefab)
							continue;
						schema->Storage->Add(&entity);
					}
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
						if (error) *error = "Invalid prefab component '" + compName + "': " + e.what();
						return false;
					}
				}
			}
			return true;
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

	bool LevelPackage::WriteEntry(const std::filesystem::path& path, std::string* outError) const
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
			fout.close();
			if (!fout || !out.good())
			{
				if (outError) *outError = "incomplete level entry: " + path.u8string();
				return false;
			}
			return true;
		}
		catch (const std::exception& e)
		{
			if (outError) *outError = e.what();
			return false;
		}
	}

	namespace
	{
		namespace fs = std::filesystem;
		// Serialize publication and recovery in this process. Other editor processes
		// also take an exclusive handle on the journal while publishing on Windows.
		std::recursive_mutex s_LevelFiles;
		using Versions = std::map<std::string, std::string>;
		constexpr const char* kManifest = "@entry";

		void Require(bool ok, const std::string& detail)
		{
			if (!ok) throw std::runtime_error(detail);
		}

		bool SingleName(const std::string& name)
		{
			return !name.empty() && name != "." && name != ".."
				&& name.find_first_of("/\\:\r\n") == std::string::npos
				&& name.find('\0') == std::string::npos && name.back() != '.' && name.back() != ' ';
		}

		void HashBytes(uint64_t& hash, const char* bytes, size_t count)
		{
			for (size_t i = 0; i != count; ++i)
			{
				hash ^= static_cast<unsigned char>(bytes[i]);
				hash *= 1099511628211ull;
			}
		}

		std::string FileVersion(const fs::path& file)
		{
			if (!fs::exists(file)) return {};
			Require(fs::is_regular_file(file) && !fs::is_symlink(file), "Invalid file: " + file.u8string());
			std::ifstream input(file, std::ios::binary);
			Require(input.is_open(), "Cannot read: " + file.u8string());
			uint64_t hash = 14695981039346656037ull;
			std::array<char, 16384> buffer;
			while (input)
			{
				input.read(buffer.data(), buffer.size());
				HashBytes(hash, buffer.data(), static_cast<size_t>(input.gcount()));
			}
			Require(input.eof() && !input.bad(), "Incomplete read: " + file.u8string());
			return std::to_string(hash);
		}

		fs::path EntityFolder(const fs::path& entry, const std::string& id)
		{
			Require(SingleName(id), "Invalid level identifier: " + id);
			const auto levels = entry.parent_path().parent_path() / LevelPackage::LevelsDirName;
			const auto content = levels / fs::u8path(id);
			const auto entities = content / kEntitiesDirName;
			Require(!fs::is_symlink(levels) && !fs::is_symlink(content) && !fs::is_symlink(entities),
				"Refusing linked level directory: " + entities.u8string());
			return entities;
		}

		Versions FilesOnDisk(const fs::path& entry, const std::string& id)
		{
			Versions files;
			const auto manifest = FileVersion(entry);
			if (!manifest.empty()) files.emplace(kManifest, manifest);
			if (!id.empty())
			{
				const fs::path folder = EntityFolder(entry, id);
				if (fs::exists(folder))
					for (const auto& item : fs::directory_iterator(folder))
						if (item.path().extension() == kEntityExtension)
							files.emplace(item.path().filename().u8string(), FileVersion(item.path()));
			}
			return files;
		}

		std::string VersionOf(const Versions& files)
		{
			if (files.empty()) return "missing";
			uint64_t hash = 14695981039346656037ull;
			for (const auto& [name, version] : files)
			{
				HashBytes(hash, name.c_str(), name.size() + 1);
				HashBytes(hash, version.c_str(), version.size() + 1);
			}
			return std::to_string(hash);
		}

		struct Journal
		{
			fs::path Entry, Work;
			std::string Id;
			Versions Before, After;
			std::unique_ptr<FILE, decltype(&std::fclose)> Lock { nullptr, &std::fclose };

			explicit Journal(const fs::path& entry) : Entry(entry), Work(entry)
			{
				Work += ".saving";
			}

			void Acquire()
			{
				Require(!fs::is_symlink(Work), "Invalid transaction location: " + Work.u8string());
				const auto path = Work / "lock";
#ifdef _WIN32
				Lock.reset(_wfsopen(path.c_str(), L"a+b", _SH_DENYRW));
#else
				Lock.reset(std::fopen(path.c_str(), "a+b"));
#endif
				Require(!!Lock, "Level save in progress: " + Work.u8string());
			}

			fs::path Target(const std::string& name) const
			{
				if (name == kManifest) return Entry;
				Require(SingleName(name) && fs::u8path(name).extension() == kEntityExtension,
					"Invalid level journal member: " + name);
				return EntityFolder(Entry, Id) / fs::u8path(name);
			}

			void PublishPlan()
			{
				YAML::Emitter plan;
				plan << YAML::BeginMap << YAML::Key << "entry" << YAML::Value << Entry.filename().u8string()
					<< YAML::Key << "id" << YAML::Value << Id;
				auto write = [&](const char* label, const Versions& files)
				{
					plan << YAML::Key << label << YAML::Value << YAML::BeginMap;
					for (const auto& [key, value] : files)
						plan << YAML::Key << key << YAML::Value << value;
					plan << YAML::EndMap;
				};
				write("before", Before);
				write("after", After);
				plan << YAML::EndMap;
				std::ofstream stream(Work / "plan.tmp", std::ios::binary);
				stream << plan.c_str();
				stream.close();
				Require(plan.good() && stream.good(), "Could not write the level transaction plan");
				fs::rename(Work / "plan.tmp", Work / "plan.yaml");
			}

			void Record(const char* phase, const std::string& name)
			{
				std::ofstream stream(Work / "progress", std::ios::app | std::ios::binary);
				stream << phase << '\t' << name << '\n';
				stream.close();
				Require(stream.good(), "Could not record level transaction progress");
			}

			void Finish()
			{
				Lock.reset();
				// A completed journal can safely be cleaned up again on the next open.
				std::error_code ec;
				fs::remove_all(Work, ec);
			}

			void Rollback()
			{
				// Only reclaim files this transaction published. A third version
				// belongs to a concurrent writer, so leave both it and our backup.
				std::set<std::string> names;
				for (const auto& file : Before) names.insert(file.first);
				for (const auto& file : After) names.insert(file.first);
				for (const std::string& name : names)
				{
					const auto target = Target(name);
					const auto backup = Work / "old" / fs::u8path(name);
					const auto staged = Work / "new" / fs::u8path(name);
					const bool backedUp = fs::exists(backup);
					if (!backedUp && Before.count(name)) continue;
					const bool published = After.count(name) && !fs::exists(staged);
					if (!backedUp && !published) continue;
					if (backedUp)
						Require(Before.count(name) && FileVersion(backup) == Before.at(name),
							"Backup changed, kept both versions: " + backup.u8string());
					if (fs::exists(target))
					{
						Require(published && FileVersion(target) == After.at(name),
							"External change detected, kept both versions: " + target.u8string());
						fs::rename(target, staged);
					}
					if (backedUp) fs::rename(backup, target);
					Record("restored", name);
				}
			}

			void Recover()
			{
				if (!fs::exists(Work)) return;
				Acquire();
				std::string marker;
				{
					std::ifstream input(Work / "staging", std::ios::binary);
					std::getline(input, marker);
				}
				Require(marker == "WorldEngine LevelPackage v1" && !fs::is_symlink(Work / "new")
					&& !fs::is_symlink(Work / "old"), "Unrecognized save workspace: " + Work.u8string());
				if (fs::exists(Work / "plan.yaml") && !fs::exists(Work / "committed"))
				{
					std::ifstream input(Work / "plan.yaml", std::ios::binary);
					const auto plan = YAML::Load(input);
					Require(plan["entry"].as<std::string>() == Entry.filename().u8string(),
						"Level transaction entry mismatch");
					Id = plan["id"].as<std::string>();
					Before = plan["before"].as<Versions>();
					After = plan["after"].as<Versions>();
					Require(After.count(kManifest) != 0, "Incomplete transaction plan");
					Rollback();
				}
				Finish();
			}
		};
	}

	const std::string& LevelPackage::LoadedVersion() const { return m_Impl->Version; }

	std::string LevelPackage::DiskVersion(const std::filesystem::path& entryPath, const std::string& id)
	{
		try
		{
			std::lock_guard<std::recursive_mutex> guard(s_LevelFiles);
			return VersionOf(FilesOnDisk(entryPath, id));
		}
		catch (const std::exception&) { return "unreadable"; }
	}

	bool LevelPackage::SaveFiles(const std::filesystem::path& entry, bool entryOnly,
		const std::string& expectedVersion, std::string* outError) const
	{
		std::lock_guard<std::recursive_mutex> guard(s_LevelFiles);
		Journal journal(entry);
		bool ownsWorkspace = false, publishing = false;
		try
		{
			Require(!entry.empty() && SingleName(m_Impl->Id), "Invalid level path or identifier");
			Require(entryOnly || m_Impl->CaptureError.empty(), m_Impl->CaptureError);
			journal.Recover();
			journal.After.clear();
			journal.Id = entryOnly ? std::string() : m_Impl->Id;
			journal.Before = FilesOnDisk(entry, journal.Id);
			const auto before = VersionOf(journal.Before);
			Require(expectedVersion.empty() || before == expectedVersion,
				"Level changed on disk. Compare or save a copy: " + entry.u8string());
			if (!entryOnly)
			{
				Require(journal.Before.empty() || journal.Before.count(kManifest),
					"An existing entity folder has no matching level entry: " + entry.u8string());
				if (journal.Before.count(kManifest))
				{
					LevelPackage existing;
					std::string error;
					if (!existing.Load(entry, &error)) throw std::runtime_error("Cannot replace invalid level: " + error);
					Require(existing.GetId() == m_Impl->Id, "Target level identifier differs from its entry");
				}
			}

			if (entry.has_parent_path()) fs::create_directories(entry.parent_path());
			Require(fs::create_directory(journal.Work), "Cannot reserve level transaction workspace");
			ownsWorkspace = true;
			journal.Acquire();
			std::ofstream marker(journal.Work / "staging", std::ios::binary);
			marker << "WorldEngine LevelPackage v1";
			marker.close();
			Require(marker.good(), "Cannot write level transaction marker");
			const auto next = journal.Work / "new";
			fs::create_directories(next);
			fs::create_directories(journal.Work / "old");
			std::string error;
			if (!WriteEntry(next / kManifest, &error)) throw std::runtime_error(error);
			LevelPackage check;
			if (!check.LoadEntry(next / kManifest, &error)) throw std::runtime_error(error);
			Require(check.GetId() == m_Impl->Id && check.GetDataLayers().size() == m_Impl->DataLayers.size(),
				"Staged level manifest did not round trip");
			journal.After.emplace(kManifest, FileVersion(next / kManifest));
			if (!entryOnly)
			{
				for (const auto& entity : m_Impl->Entities)
				{
					EntityDescriptor descriptor = entity;
					descriptor.RefreshDerivedFromDocument();
					Require(descriptor.EntityUUID && (!entity.EntityUUID || descriptor.EntityUUID == entity.EntityUUID),
						"Missing or inconsistent entity UUID");
					const auto name = std::to_string(descriptor.EntityUUID) + kEntityExtension;
					Require(!journal.After.count(name), "Duplicate entity UUID: " + name);
					const auto staged = next / name;
					if (!descriptor.Save(staged, &error)) throw std::runtime_error(error);
					EntityDescriptor loaded;
					if (!loaded.Load(staged, &error)) throw std::runtime_error(error);
					const auto stagedEntity = YAML::Load(loaded.DocumentYaml)["Entities"][0];
					const auto sourceEntity = YAML::Load(descriptor.DocumentYaml)["Entities"][0];
					Require(loaded.EntityUUID == descriptor.EntityUUID && loaded.ChunkID == descriptor.ChunkID
						&& loaded.DataLayerMask == descriptor.DataLayerMask && loaded.Name == descriptor.Name
						&& YAML::Dump(stagedEntity) == YAML::Dump(sourceEntity), "Entity verification failed: " + name);
					journal.After.emplace(name, FileVersion(staged));
				}
				fs::create_directories(EntityFolder(entry, journal.Id));
			}
			Require(FilesOnDisk(entry, journal.Id) == journal.Before, "Level changed while staging: " + entry.u8string());
			journal.PublishPlan();
			publishing = true;
			std::set<std::string> entities;
			for (const auto& pair : journal.Before) entities.insert(pair.first);
			for (const auto& pair : journal.After) entities.insert(pair.first);
			entities.erase(kManifest);
			auto publish = [&](const std::string& name)
			{
				const auto target = journal.Target(name);
				const auto backup = journal.Work / "old" / fs::u8path(name);
				if (journal.Before.count(name))
				{
					const bool unchanged = journal.After.count(name) && journal.After.at(name) == journal.Before.at(name);
					// A read-only level also protects entity-only edits when its manifest is unchanged.
					if (unchanged && name != kManifest) return;
					Require(FileVersion(target) == journal.Before.at(name), "External change: " + target.u8string());
					const auto permissions = fs::status(target).permissions();
					Require(permissions != fs::perms::unknown && (permissions & fs::perms::owner_write) != fs::perms::none,
						"Read-only: " + target.u8string());
					if (unchanged) return;
					fs::rename(target, backup);
					journal.Record("backed-up", name);
					Require(FileVersion(backup) == journal.Before.at(name), "External change: " + target.u8string());
				}
				if (journal.After.count(name))
				{
					Require(!fs::exists(target), "Target already exists: " + target.u8string());
					fs::rename(next / fs::u8path(name), target);
					journal.Record("published", name);
				}
			};
			for (const auto& name : entities) publish(name);
			publish(kManifest);
			Require(FilesOnDisk(entry, journal.Id) == journal.After, "Level changed during publication");
			std::ofstream commit(journal.Work / "committed", std::ios::binary);
			commit.close();
			Require(commit.good(), "Could not commit level transaction");
			publishing = false;
			journal.Finish();
			m_Impl->ManifestVersion = VersionOf({ { kManifest, journal.After.at(kManifest) } });
			m_Impl->Version = entryOnly ? std::string() : VersionOf(journal.After);
			if (outError) outError->clear();
			return true;
		}
		catch (const std::exception& failure)
		{
			std::string detail = failure.what();
			if (ownsWorkspace)
			{
				try
				{
					if (publishing) journal.Rollback();
					journal.Finish();
				}
				catch (const std::exception& restore)
				{
					detail += ". Recovery pending in " + journal.Work.u8string() + ": " + restore.what();
				}
			}
			if (outError) *outError = detail;
			return false;
		}
	}

	bool LevelPackage::SaveEntry(std::string* outError) const
	{
		return SaveFiles(m_EntryPath, true, m_Impl->ManifestVersion, outError);
	}

	bool LevelPackage::Save(const std::filesystem::path& entryPath, std::string* outError,
		const std::string& expectedVersion)
	{
		if (m_Impl->Id.empty()) m_Impl->Id = entryPath.stem().u8string();
		const auto& expected = expectedVersion.empty() && m_EntryPath == entryPath ? m_Impl->Version : expectedVersion;
		if (!SaveFiles(entryPath, false, expected, outError)) return false;
		m_EntryPath = entryPath;
		return true;
	}

	bool LevelPackage::LoadEntry(const std::filesystem::path& entryPath, std::string* outError)
	{
		std::lock_guard<std::recursive_mutex> guard(s_LevelFiles);
		try
		{
			Journal(entryPath).Recover();
			Require(fs::is_regular_file(entryPath), "Level entry not found: " + entryPath.u8string());
			const auto manifestVersion = VersionOf(FilesOnDisk(entryPath, {}));
			std::ifstream input(entryPath, std::ios::binary);
			YAML::Node root = YAML::Load(input);
			if (!root || !root.IsMap())
			{
				if (outError) *outError = "level entry is not a map: " + entryPath.u8string();
				return false;
			}

			m_EntryPath = entryPath;
			m_Impl->Id = root["Id"] ? root["Id"].as<std::string>("") : std::string();
			if (m_Impl->Id.empty())
				m_Impl->Id = entryPath.stem().string();
			Require(SingleName(m_Impl->Id), "Invalid level identifier: " + m_Impl->Id);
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
			m_Impl->CaptureError.clear();
			m_Impl->Version.clear();
			Require(manifestVersion == VersionOf(FilesOnDisk(entryPath, {})), "Level entry changed while loading");
			m_Impl->ManifestVersion = manifestVersion;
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
		std::lock_guard<std::recursive_mutex> guard(s_LevelFiles);
		if (outDone) outDone->store(0, std::memory_order_relaxed);
		if (outTotal) outTotal->store(0, std::memory_order_relaxed);
		if (!LoadEntry(entryPath, outError))
			return false;

		try
		{
			const auto version = FilesOnDisk(entryPath, GetId());
			Require(version.count(kManifest) && VersionOf({ { kManifest, version.at(kManifest) } }) == m_Impl->ManifestVersion,
				"Level changed while loading");
			const std::filesystem::path entitiesDir = EntityFolder(entryPath, GetId());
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
				std::unordered_set<uint64_t> ids;
				m_Impl->Entities.reserve(entityFiles.size());
				for (size_t i = 0; i < entityFiles.size(); ++i)
				{
					EntityDescriptor entity;
					if (!entity.Load(entityFiles[i], outError))
						return false;
					Require(entity.EntityUUID && ids.insert(entity.EntityUUID).second, "Missing or duplicate UUID: " + entityFiles[i].u8string());
					m_Impl->Entities.push_back(std::move(entity));
					if (outDone)
						outDone->store(i + 1, std::memory_order_release);
				}
			}
			Require(version == FilesOnDisk(entryPath, GetId()), "Level changed while loading");
			m_Impl->Version = VersionOf(version);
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
		m_Impl->CaptureError.clear();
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
			if (!record.IsValid() || record.PrefabPath.empty())
				continue;
			if (!registry.valid(record.Root))
				continue;

			TemplateCache& cache = templates[record.PrefabPath];
			if (!cache.Loaded)
			{
				cache.Loaded = true;
				const auto prefabPath = PrefabSource(scene, record.PrefabPath, contentRoot);
				if (prefabPath.empty())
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
					if (!serializer.Deserialize(prefabPath.generic_u8string()))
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
			// Use local identities before comparing shape. Sibling order can change
			// during a reload without changing any parent/child relationship.
			std::unordered_map<uint64_t, uint64_t> placedToLocal;
			for (const auto& [local, placed] : record.EntityMapping)
				placedToLocal.emplace(placed, local);
			std::unordered_map<uint64_t, entt::entity> byLocalId;
			for (const auto placed : order)
			{
				const auto* uuid = registry.try_get<UUIDComponent>(placed);
				const auto mapped = uuid ? placedToLocal.find(static_cast<uint64_t>(uuid->ID)) : placedToLocal.end();
				const auto local = mapped == placedToLocal.end()
					? MaterialSlotStorage::TemplateId(Entity(&scene, placed)) : mapped->second;
				if (local)
					byLocalId.emplace(local, placed);
			}
			if (!byLocalId.empty())
			{
				std::vector<entt::entity> matched;
				for (const auto handle : cache.Order)
				{
					const auto& uuid = cache.StagingScene->GetRegistry().get<UUIDComponent>(handle);
					const auto it = byLocalId.find(static_cast<uint64_t>(uuid.ID));
					if (it != byLocalId.end())
						matched.push_back(it->second);
				}
				if (matched.size() != order.size() || matched.front() != record.Root)
				{
					WLD_CORE_WARN("LevelPackage: prefab '{0}' no longer has a unique entity mapping; writing dense", record.PrefabPath);
					continue;
				}
				order = std::move(matched);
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
			{
				m_Impl->CaptureError = "Could not capture an entity: " + documentError;
				return;
			}
			// Only the package omits the dense root copy. Command/undo snapshots
			// must still contain complete entity values outside template staging.
			if (const auto* prefab = scene.FindPrefabInstance(handle); prefab && prefab->SparsePlacement
				&& entity.HasComponent<MaterialSlotOverridesComponent>())
			{
				auto root = YAML::Load(descriptor.DocumentYaml);
				root["Entities"][0].remove("World::MaterialSlotOverridesComponent");
				descriptor.DocumentYaml = YAML::Dump(root);
			}
			descriptor.RefreshDerivedFromDocument();
			m_Impl->Entities.push_back(std::move(descriptor));
		}
	}

	bool LevelPackage::BeginInstantiate(WorldContext& context, InstantiateState& outState) const
	{
		outState = InstantiateState {};
		outState.TargetScene = CreateRef<Scene>(context);
		outState.ContentRoot = ContentDir().parent_path().parent_path();
		outState.PrefabsDone = m_Impl->Entities.empty();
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
			std::string error;
			if (!Gameplay::StagePrefabDocument(scene, descriptor.DocumentYaml, state.ContentRoot, &error))
			{
				WLD_CORE_ERROR("LevelPackage '{0}': {1}", m_Impl->Id, error);
				state.TargetScene.reset();
				state.Finalized = true;
				return true;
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
					if (mergeError == "Invalid component data: World::MaterialSlotOverridesComponent")
					{
						WLD_CORE_ERROR("LevelPackage '{0}': {1}", m_Impl->Name, mergeError);
						state.TargetScene.reset();
						state.Finalized = true;
						return true;
					}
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

namespace World::Gameplay
{
	bool StagePrefabDocument(Scene& destination, const std::string& documentYaml,
		const std::filesystem::path& contentRoot, std::string* error)
	{
		if (error) error->clear();
		if (documentYaml.find("Prefab") == std::string::npos)
			return true;
		PendingPrefabInstanceRecord block;
		std::vector<entt::entity> subtree;
		try
		{
			if (!SceneSerializer::ReadPrefabBlock(documentYaml, &block)
				|| (block.EntityMapping.empty() && block.EntityUuids.empty()))
				return true;
			const auto path = Level::PrefabSource(destination, block.PrefabPath, contentRoot);
			if (path.empty())
				throw std::runtime_error("template not found in mounted content or the level content root");
			auto mapping = block.EntityMapping;
			std::unordered_set<uint64_t> placedIds;
			for (const auto& [local, placed] : mapping)
				if (!local || !placed || !placedIds.insert(placed).second)
					throw std::runtime_error("invalid or duplicate template mapping");
			if (!mapping.empty() && !placedIds.count(block.RootUuid))
				throw std::runtime_error("root UUID missing from template mapping");
			auto staged = !mapping.empty()
				? InstantiateFromFileWithMapping(path, destination, entt::null, mapping, block.StructuralOverrides.Tombstones)
				: InstantiateFromFileWithIds(path, destination, entt::null, block.EntityUuids);
			if (!staged.IsValid())
				throw std::runtime_error("could not instantiate template");
			FlattenInstanceSubtree(destination.GetRegistry(), staged.Root, subtree);
			if (static_cast<uint64_t>(staged.Root.GetComponent<UUIDComponent>().ID) != block.RootUuid)
				throw std::runtime_error("template root no longer matches the instance root");
			std::string detail;
			if (!Level::ApplyInlinePropertyOverrides(destination, block, mapping, subtree, &detail))
				throw std::runtime_error(detail);
			return true;
		}
		catch (const std::exception& exception)
		{
			auto& registry = destination.GetRegistry();
			for (auto it = subtree.rbegin(); it != subtree.rend(); ++it)
				if (registry.valid(*it))
					registry.destroy(*it);
			if (error) *error = "Sparse prefab '" + block.PrefabPath + "': " + exception.what();
			return false;
		}
	}
}


