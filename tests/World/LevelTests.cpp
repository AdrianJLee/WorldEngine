//
#include "World/Core/WorldContext.h"
#include "World/Asset/WModelIO.h"
#include "World/Scene/MaterialSlotOverrides.h"
#include "World/Gameplay/Framework/LevelService.h"
#include "World/Level/Authoring/EntityDescriptor.h"
#include "World/Level/Authoring/LevelCatalog.h"
#include "World/Level/Authoring/LevelPackage.h"
#include "World/Scene/Components.h"
#include "World/Scene/Entity.h"
#include "World/Scene/Scene.h"
#include "World/Scene/Hierarchy.h"
#include "World/Scene/SceneSerializer.h"
#include "World/Gameplay/Prefab/Prefab.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace
{
	void Check(bool condition, const char* expression, int line)
	{
		if (!condition)
			throw std::runtime_error(std::string("line ") + std::to_string(line) + ": " + expression);
	}
#define CHECK(expression) Check(static_cast<bool>(expression), #expression, __LINE__)

	void WriteRawFile(const std::filesystem::path& path, const std::string& text)
	{
		std::filesystem::create_directories(path.parent_path());
		std::ofstream out(path, std::ios::binary | std::ios::trunc);
		if (!out.is_open())
			throw std::runtime_error("cannot write " + path.string());
		out << text;
	}

	void WriteLevel(const std::filesystem::path& contentRoot, const std::string& id,
		const std::string& displayName, uint64_t entityUuid)
	{
		World::Level::LevelPackage package;
		package.SetId(id);
		package.SetName(displayName);
		package.SetGridCellSize(64);
		package.GetDataLayers().push_back({ 1u, "Base_World", true });

		World::Level::EntityDescriptor descriptor;
		descriptor.DocumentYaml =
			"Entities:\n"
			"  - World::UUIDComponent:\n"
			"      ID:\n"
			"        m_UUID: " + std::to_string(entityUuid) + "\n"
			"    World::TagComponent:\n"
			"      Tag: Prop\n"
			"    World::TransformComponent:\n"
			"      Location: [1, 2, 3]\n"
			"      Rotation: [0, 0, 0]\n"
			"      Scale: [1, 1, 1]\n"
			"    World::MeshRendererComponent:\n"
			"      Primitive: 0\n"
			"      Color: [1, 1, 1, 1]\n"
			"      Mesh: \"\"\n"
			"    World::LevelEntityComponent:\n"
			"      DataLayerMask: 1\n";
		package.AddEntity(descriptor);

		std::string error;
		if (!package.Save(World::Level::LevelCatalog::EntryPathFor(contentRoot, id), &error))
			throw std::runtime_error("WriteLevel failed: " + error);
	}
}

int main()
{
	try
	{
		using namespace World;
		using namespace World::Level;


		const std::filesystem::path tempDir = std::filesystem::temp_directory_path() / "worldengine-level-tests";

		{
			// The real showcase has a five-slot skinned character, a three-slot
			// weapon and a second weapon with the legacy whole-mesh assignment.
			namespace fs = std::filesystem;
			const auto root = tempDir / ("slots-" + std::to_string(static_cast<uint64_t>(UUID())));
			const auto entry = LevelCatalog::EntryPathFor(root, "LocalSlots");
			WorldContext context;
			LevelPackage original;
			std::string error;
			CHECK(original.Load("templates/project-example/assets/scenes/ModelAnimationShowcase.wlevel", &error));
			auto scene = original.Instantiate(context);
			CHECK(scene);
			constexpr uint64_t weaponId = 983000000000000005ull, characterId = 983000000000000004ull;
			auto weapon = scene->GetEntityByUUID(weaponId);
			auto character = scene->GetEntityByUUID(characterId);
			auto legacy = scene->GetEntityByUUID(983000000000000022ull);
			CHECK(weapon && character && legacy);
			const auto weaponPath = StringPool::Get().PathOf(weapon.GetComponent<MeshRendererComponent>().Mesh.Path);
			const auto characterPath = StringPool::Get().PathOf(character.GetComponent<SkinnedMeshRendererComponent>().Mesh.Path);
			Asset::WModelData blade, mannequin;
			CHECK(Asset::WModelIO::ReadFile("Engine/content/models/weapons/energy_blade.wmodel", blade, &error));
			CHECK(Asset::WModelIO::ReadFile("Engine/content/models/characters/mannequin.wmodel", mannequin, &error));
			CHECK(blade.MaterialSlots.size() == 3 && mannequin.MaterialSlots.size() == 5);
			CHECK(blade.MaterialSlots[2].find("Plasma") != std::string::npos);
			CHECK(mannequin.MaterialSlots[1].find("Armor") != std::string::npos);
			MaterialSlotOverride plasma;
			plasma.ModelPath = weaponPath;
			BindMaterialSlot(plasma, 2, blade.MaterialSlots);
			plasma.Patch.Overridden.Set(MaterialField::Roughness);
			plasma.Patch.Values.Roughness = 0.34f;
			plasma.Patch.Overridden.Set(MaterialField::NormalTexture);
			plasma.Patch.Values.NormalTexture.clear();
			CHECK(SetMaterialSlots(weapon, {plasma}));
			CHECK(!SetMaterialSlots(weapon, {plasma, plasma}));
			CHECK(!FindMaterialSlot(weapon, true, 0, 2, weaponPath, blade.MaterialSlots));
			CHECK(!FindMaterialSlot(weapon, false, 1, 2, weaponPath, blade.MaterialSlots));
			auto reordered = blade.MaterialSlots;
			std::swap(reordered[0], reordered[2]);
			CHECK(FindMaterialSlot(weapon, false, 0, 0, weaponPath, reordered));
			CHECK(!FindMaterialSlot(weapon, false, 0, 2, weaponPath, reordered));
			reordered[1] = reordered[0];
			CHECK(!FindMaterialSlot(weapon, false, 0, 0, weaponPath, reordered));
			auto rebound = plasma;
			BindMaterialSlot(rebound, 1, reordered);
			CHECK(SetMaterialSlots(weapon, {rebound}));
			CHECK(FindMaterialSlot(weapon, false, 0, 1, weaponPath, reordered));
			CHECK(!FindMaterialSlot(weapon, false, 0, 0, weaponPath, reordered));
			reordered.pop_back();
			CHECK(!FindMaterialSlot(weapon, false, 0, 1, weaponPath, reordered));
			CHECK(SetMaterialSlots(weapon, {plasma}));

			MaterialSlotOverride armor;
			armor.ModelPath = characterPath;
			armor.Skinned = true;
			BindMaterialSlot(armor, 1, mannequin.MaterialSlots);
			armor.MaterialPath = "materials/examples/ShowcaseMaterial.wmat";
			std::string materialText;
			MaterialDocument material;
			CHECK(MaterialIO::ReadFileText((fs::current_path() / "templates/project-example/assets"
				/ armor.MaterialPath).generic_u8string(), materialText));
			CHECK(MaterialIO::ParseDocument(materialText, material, &error).Success);
			armor.MaterialId = material.Identity;
			armor.Patch.Params.push_back({"uvScale", "2, 3"});
			armor.Patch.ParamBindings["uvScale"] = {material.Values.ShaderPath, ParamType::Vec2};
			CHECK(SetMaterialSlots(character, {armor}));
			CHECK(GetMaterialSlots(legacy).empty());
			const auto* type = context.Schemas().Find("World::MaterialSlotOverridesComponent");
			CHECK(type && type->Fields.size() == 1 && type->Fields[0].Collection == Schema::CollectionKind::Array);
			auto& component = weapon.GetComponent<MaterialSlotOverridesComponent>();
			auto value = Schema::ReadSchemaField(type->Fields[0], &component);
			auto& fields = std::get<Schema::ValueMap>(std::get<Schema::ValueMap>(std::get<Schema::ValueList>(value).at(0)).at("Fields"));
			fields.at("Roughness") = Schema::Value(std::string("0.6"));
			CHECK(Schema::WriteSchemaField(type->Fields[0], &component, value));
			CHECK(GetMaterialSlots(weapon).at(0).Patch.Values.Roughness == 0.60f);
			CHECK(SetMaterialSlots(weapon, {plasma}));
			CHECK(Schema::ReadSchemaField(type->Fields[0], &component) != value);
			auto clone = CreateRef<Scene>(context);
			Scene::CopyScene(scene, clone);
			auto cloneWeapon = clone->GetEntityByUUID(weaponId);
			CHECK(GetMaterialSlots(cloneWeapon).at(0).Patch.Values.Roughness == 0.34f);
			clone->DuplicateEntity(cloneWeapon);
			Entity duplicate;
			for (auto handle : clone->GetRegistry().view<MaterialSlotOverridesComponent, MeshRendererComponent>())
				if (handle != static_cast<entt::entity>(cloneWeapon))
					duplicate = Entity(clone.get(), handle);
			CHECK(duplicate);
			clone->GetRegistry().destroy(cloneWeapon);
			CHECK(GetMaterialSlots(duplicate).at(0).Patch.Values.Roughness == 0.34f);
			CHECK(SetMaterialSlots(duplicate, {}));
			CHECK(!duplicate.HasComponent<MaterialSlotOverridesComponent>());
			CHECK(GetMaterialSlots(weapon).size() == 1);

			LevelPackage saved;
			saved.SetEntryPath(entry);
			saved.CaptureFromScene(*scene, "LocalSlots", original.GetGridCellSize());
			CHECK(saved.Save(entry, &error));
			LevelPackage reopened;
			CHECK(reopened.Load(entry, &error));
			auto loaded = reopened.Instantiate(context);
			CHECK(loaded);
			const auto* local = FindMaterialSlot(loaded->GetEntityByUUID(weaponId), false, 0, 2, weaponPath, blade.MaterialSlots);
			CHECK(local && local->Patch.Overridden == plasma.Patch.Overridden && local->Patch.Values.Roughness == 0.34f);
			CHECK(local->Patch.Values.NormalTexture.empty() && !local->Resolved && !local->BaseRevision);
			const auto* skin = FindMaterialSlot(loaded->GetEntityByUUID(characterId), true, 0, 1, characterPath, mannequin.MaterialSlots);
			CHECK(skin && skin->MaterialId == material.Identity && skin->MaterialPath == armor.MaterialPath);
			CHECK(skin->Patch.Params == armor.Patch.Params && skin->Patch.ParamBindings == armor.Patch.ParamBindings);
			CHECK(GetMaterialSlots(loaded->GetEntityByUUID(983000000000000022ull)).empty());
			fs::remove_all(root);
		}

		{
			// Exercise the real manifest and all 23 template entity documents, in isolation.
			namespace fs = std::filesystem;
			const fs::path assetRoot = "templates/project-example/assets";
			const std::string id = "ModelAnimationShowcase";
			const auto root = tempDir / ("transactions-" + std::to_string(static_cast<uint64_t>(UUID())));
			const auto entry = root / "scenes" / (id + ".wlevel");
			const auto entities = root / "levels" / id / "entities";
			fs::create_directories(entry.parent_path());
			fs::create_directories(entities);
			fs::copy_file(assetRoot / "scenes" / entry.filename(), entry);
			fs::copy(assetRoot / "levels" / id / "entities", entities, fs::copy_options::recursive);
			LevelPackage package;
			std::string error;
			CHECK(package.Load(entry, &error));
			CHECK(package.GetEntityCount() == 23);
			const auto original = package.LoadedVersion();
			CHECK(original == LevelPackage::DiskVersion(entry, id));
			const auto file = entities / (std::to_string(package.GetEntity(0).EntityUUID) + ".entity");
			const auto stamp = fs::last_write_time(file);
			{
				std::ofstream changed(file, std::ios::binary | std::ios::app);
				changed << "\n# external change\n";
			}
			fs::last_write_time(file, stamp);
			const auto external = LevelPackage::DiskVersion(entry, id);
			CHECK(external != original);
			package.SetName("Stale local title");
			CHECK(!package.Save(entry, &error));
			CHECK(!error.empty());
			CHECK(LevelPackage::DiskVersion(entry, id) == external);
			CHECK(package.Load(entry, &error));
			const auto externalName = package.GetName();
			const auto previousChunk = package.GetEntity(0).ChunkID;
			const auto changedUuid = package.GetEntity(0).EntityUUID;
			package.GetMutableEntity(0).ChunkID = previousChunk + 1;
			package.SetName("Transactional round trip");
			auto rejectReadOnly = [&](LevelPackage& modified, const fs::path& target)
			{
				// MSVC sets FILE_ATTRIBUTE_READONLY only if all write bits are removed.
				constexpr auto writes = fs::perms::owner_write | fs::perms::group_write | fs::perms::others_write;
				const auto oldPermissions = fs::status(target).permissions();
				fs::permissions(target, writes, fs::perm_options::remove);
				CHECK((fs::status(target).permissions() & writes) == fs::perms::none);
				const bool wroteReadOnly = modified.Save(entry, &error);
				fs::permissions(target, oldPermissions);
				CHECK(!wroteReadOnly);
				CHECK(error.find("Read-only: " + target.u8string()) != std::string::npos);
				CHECK(!fs::exists(entry.string() + ".saving"));
			};
			// Force the last publication step to fail after entity replacement.
			rejectReadOnly(package, entry);
			CHECK(LevelPackage::DiskVersion(entry, id) == external);
			LevelPackage rolledBack;
			CHECK(rolledBack.Load(entry, &error));
			CHECK(rolledBack.GetName() == externalName);
			CHECK(rolledBack.FindEntity(changedUuid)->ChunkID == previousChunk);
			CHECK(package.Save(entry, &error));
			LevelPackage reopened;
			CHECK(reopened.Load(entry, &error));
			CHECK(reopened.GetName() == package.GetName());
			CHECK(reopened.FindEntity(changedUuid)->ChunkID == previousChunk + 1);
			CHECK(reopened.GetEntityCount() == package.GetEntityCount());
			const auto committed = reopened.LoadedVersion();
			// Entity-only edits must respect both the member and the package read-only flag.
			reopened.GetMutableEntity(0).ChunkID += 1;
			const auto member = entities / (std::to_string(reopened.GetEntity(0).EntityUUID) + ".entity");
			rejectReadOnly(reopened, member);
			CHECK(LevelPackage::DiskVersion(entry, id) == committed);
			rejectReadOnly(reopened, entry);
			CHECK(LevelPackage::DiskVersion(entry, id) == committed);
			// Recreate an interrupted publication from the real on-disk bytes.
			const fs::path work = entry.string() + ".saving";
			const auto backup = work / "old" / file.filename();
			auto journalHash = [](const fs::path& path)
			{
				std::ifstream input(path, std::ios::binary);
				uint64_t hash = 14695981039346656037ull;
				char byte;
				while (input.get(byte)) { hash ^= static_cast<unsigned char>(byte); hash *= 1099511628211ull; }
				CHECK(input.eof());
				return std::to_string(hash);
			};
			const auto members = "{ '@entry': '" + journalHash(entry) + "', '" + file.filename().u8string()
				+ "': '" + journalHash(file) + "' }";
			fs::create_directories(work / "old");
			fs::create_directories(work / "new");
			WriteRawFile(work / "staging", "WorldEngine LevelPackage v1");
			WriteRawFile(work / "plan.yaml", "entry: " + entry.filename().u8string() + "\nid: " + id
				+ "\nbefore: " + members + "\nafter: " + members + "\n");
			fs::rename(file, backup);
			WriteRawFile(file, "# edit made after interruption\n");
			const auto newer = journalHash(file);
			LevelPackage recovering;
			CHECK(!recovering.Load(entry, &error));
			CHECK(fs::exists(backup));
			CHECK(journalHash(file) == newer);
			fs::rename(file, root / "kept-external-copy");
			CHECK(recovering.Load(entry, &error));
			CHECK(!fs::exists(work));
			CHECK(recovering.LoadedVersion() == committed);
			CHECK(recovering.GetEntityCount() == package.GetEntityCount());
			reopened.GetMutableEntity(1).DocumentYaml.clear();
			CHECK(!reopened.Save(entry, &error));
			CHECK(LevelPackage::DiskVersion(entry, id) == committed);
			CHECK(!fs::exists(entry.string() + ".saving"));
			fs::remove_all(root);
		}

		{
			// Verify ModelAnimationShowcase real project asset on disk
			const std::filesystem::path showcasePath = "templates/project-example/assets/scenes/ModelAnimationShowcase.wlevel";
			if (std::filesystem::exists(showcasePath))
			{
				std::string error;
				LevelPackage showcaseLevel;
				CHECK(showcaseLevel.Load(showcasePath, &error));
				CHECK(showcaseLevel.GetId() == "ModelAnimationShowcase");
				CHECK(showcaseLevel.GetDataLayers().size() == 4);
				CHECK(showcaseLevel.GetEntityCount() == 23);

				// Find Skinned Character and assert components
				const EntityDescriptor* charEnt = showcaseLevel.FindEntity(983000000000000004ull);
				CHECK(charEnt != nullptr);
				CHECK(charEnt->Name == "AAA Skinned Character");

				// Find Bone Socket Weapon
				const EntityDescriptor* weaponEnt = showcaseLevel.FindEntity(983000000000000005ull);
				CHECK(weaponEnt != nullptr);
				CHECK(weaponEnt->Name == "Energy Blade Prop");

				// Find Sequencer
				const EntityDescriptor* seqEnt = showcaseLevel.FindEntity(983000000000000021ull);
				CHECK(seqEnt != nullptr);
				CHECK(seqEnt->Name == "Cinematic Showcase Sequencer");

				LevelPackage metadataOnly;
				CHECK(metadataOnly.LoadEntry(showcasePath, &error));
				CHECK(metadataOnly.GetId() == "ModelAnimationShowcase");
				CHECK(metadataOnly.GetName() == showcaseLevel.GetName());
				CHECK(metadataOnly.GetDataLayers().size() == 4);
				CHECK(metadataOnly.GetEntityCount() == 0);

				const std::vector<LevelInfo> exampleLevels =
					LevelCatalog::Discover(showcasePath.parent_path().parent_path());
				CHECK(exampleLevels.size() >= 10);
			}
		}

		{
			const std::filesystem::path entryOnlyRoot = tempDir / "EntryOnlyRoot";
			WriteLevel(entryOnlyRoot, "FastDiscover", "Fast Discover", 9101);
			WriteRawFile(entryOnlyRoot / "levels" / "FastDiscover" / "entities" / "broken.entity",
				"not: [valid: yaml");

			std::string error;
			LevelPackage entryPkg;
			CHECK(entryPkg.LoadEntry(LevelCatalog::EntryPathFor(entryOnlyRoot, "FastDiscover"), &error));
			CHECK(entryPkg.GetId() == "FastDiscover");
			CHECK(entryPkg.GetName() == "Fast Discover");
			CHECK(entryPkg.GetEntityCount() == 0);
			CHECK(entryPkg.GetDataLayers().size() == 1);

			const std::vector<LevelInfo> discovered = LevelCatalog::Discover(entryOnlyRoot);
			CHECK(discovered.size() == 1);
			CHECK(discovered[0].Id == "FastDiscover");
			CHECK(discovered[0].DisplayName == "Fast Discover");

			LevelInfo resolvedInfo;
			CHECK(LevelCatalog::Resolve(entryOnlyRoot, "FastDiscover", &resolvedInfo, &error));
			CHECK(resolvedInfo.Id == "FastDiscover");

			LevelPackage fullPkg;
			CHECK(!fullPkg.Load(LevelCatalog::EntryPathFor(entryOnlyRoot, "FastDiscover"), &error));

			std::filesystem::remove(entryOnlyRoot / "levels" / "FastDiscover" / "entities" / "broken.entity");
			CHECK(fullPkg.Load(LevelCatalog::EntryPathFor(entryOnlyRoot, "FastDiscover"), &error));
			CHECK(fullPkg.GetEntityCount() == 1);
			const EntityDescriptor& ent = fullPkg.GetEntity(0);
			CHECK(ent.EntityUUID == 9101);
			CHECK(ent.Name == "Prop");
			CHECK(ent.DataLayerMask == 1);
			CHECK(std::fabs(ent.Position.x - 1.0f) < 1e-4f);
			CHECK(std::fabs(ent.Position.y - 2.0f) < 1e-4f);
			CHECK(std::fabs(ent.Position.z - 3.0f) < 1e-4f);

			EntityDescriptor derivedCheck;
			derivedCheck.DocumentYaml = ent.DocumentYaml;
			derivedCheck.RefreshDerivedFromDocument();
			CHECK(derivedCheck.EntityUUID == ent.EntityUUID);
			CHECK(derivedCheck.Name == ent.Name);
			CHECK(derivedCheck.DataLayerMask == ent.DataLayerMask);
			CHECK(glm::length(derivedCheck.Position - ent.Position) < 1e-4f);

			Gameplay::PendingPrefabInstanceRecord prefabBlock;
			CHECK(!SceneSerializer::ReadPrefabBlock(ent.DocumentYaml, &prefabBlock));
		}

		std::filesystem::remove_all(tempDir);
		std::filesystem::create_directories(tempDir);

		{
			WriteLevel(tempDir, "arena", "Arena", 5001);
			WriteLevel(tempDir, "menu", "Main Menu", 5002);

			const std::vector<LevelInfo> levels = LevelCatalog::Discover(tempDir);
			CHECK(levels.size() == 2);
			CHECK(levels[0].Id == "arena");
			CHECK(levels[0].DisplayName == "Arena");
			CHECK(levels[0].EntryPath == tempDir / "scenes" / "arena.wlevel");
			CHECK(levels[0].ContentDir == tempDir / "levels" / "arena");
			CHECK(levels[0].DataLayers.size() == 1);
			CHECK(levels[0].DataLayers[0].Name == "Base_World");
			CHECK(levels[1].Id == "menu");
			CHECK(levels[1].DisplayName == "Main Menu");

			CHECK(LevelCatalog::Discover(tempDir / "nowhere").empty());

			WriteRawFile(tempDir / "scenes" / "mismatch.wlevel", "Id: something-else\nName: Mismatch\n");
			WriteRawFile(tempDir / "scenes" / "orphan.wlevel", "Id: orphan\nName: Orphan\n");
			CHECK(LevelCatalog::Discover(tempDir).size() == 2);

			LevelInfo info;
			std::string resolveError;
			CHECK(!LevelCatalog::Resolve(tempDir, "orphan", &info, &resolveError));
			CHECK(!resolveError.empty());
			CHECK(!LevelCatalog::Resolve(tempDir, "mismatch", &info, &resolveError));
		}

		{
			LevelInfo info;
			std::string error;
			CHECK(LevelCatalog::Resolve(tempDir, "arena", &info, &error));
			CHECK(info.Id == "arena");
			CHECK(info.EntryPath == tempDir / "scenes" / "arena.wlevel");
			CHECK(info.ContentDir == tempDir / "levels" / "arena");

			CHECK(!LevelCatalog::Resolve(tempDir, "missing", &info, &error));
			CHECK(!error.empty());
			CHECK(!LevelCatalog::Resolve(tempDir, "../arena", &info, &error));
			CHECK(!LevelCatalog::Resolve(tempDir, "", &info, &error));
		}

		{
			WorldContext context;
			Gameplay::LevelService service;
			service.SetContentRoot(tempDir);
			CHECK(service.GetLevels().size() == 2);

			service.SetSceneLoader([&context](const std::filesystem::path& entryPath,
				std::string* error) -> Ref<Scene>
			{
				LevelPackage package;
				if (!package.Load(entryPath, error))
					return nullptr;
				return package.Instantiate(context);
			});

			CHECK(!service.RequestLoad("missing"));
			CHECK(service.GetState() == Gameplay::LevelLoadState::Failed);
			CHECK(!service.GetLastError().empty());

			CHECK(service.RequestLoad("arena"));
			CHECK(service.IsLoading());
			service.Pump();
			CHECK(service.GetState() == Gameplay::LevelLoadState::Idle);
			CHECK(service.GetPrimaryLevel() == "arena");
			CHECK(service.GetPrimaryScene() != nullptr);

			{
				entt::registry& registry = service.GetPrimaryScene()->GetRegistry();
				CHECK(registry.view<UUIDComponent>().size() == 1);
				CHECK(registry.view<MeshRendererComponent>().size() == 1);
			}

			CHECK(!service.RequestLoad("arena"));

			CHECK(service.RequestLoad("menu"));
			service.Pump();
			CHECK(service.GetActiveLevels().size() == 1);
			CHECK(service.GetPrimaryLevel() == "menu");

			service.UnloadAll();
			CHECK(service.GetPrimaryLevel().empty());
			CHECK(service.GetPrimaryScene() == nullptr);
		}

		{
			WorldContext context;
			Scene source(context);
			Scene::WorldSettings& settings = source.GetWorldSettings();
			settings.Gravity = -3.5f;
			settings.PhysicsDebug = true;
			Entity prop = Entity::CreateEntity(&source, "Prop");
			prop.AddComponent<TransformComponent>(glm::vec3 { 1.0f, 2.0f, 3.0f });

			LevelPackage package;
			package.CaptureFromScene(source, "GravityLevel", 64);
			CHECK(package.GetWorld().HasGravityOverride);
			CHECK(std::fabs(package.GetWorld().Gravity + 3.5f) < 1e-5f);
			CHECK(package.GetWorld().PhysicsDebug);

			const std::filesystem::path entry = LevelCatalog::EntryPathFor(tempDir / "WorldSettings", "GravityLevel");
			std::string error;
			CHECK(package.Save(entry, &error));
			CHECK(error.empty());

			LevelPackage reloaded;
			CHECK(reloaded.Load(entry, &error));
			CHECK(reloaded.GetWorld().HasGravityOverride);
			Ref<Scene> restored = reloaded.Instantiate(context);
			CHECK(std::fabs(restored->GetWorldSettings().Gravity + 3.5f) < 1e-5f);
			CHECK(restored->GetWorldSettings().PhysicsDebug);
		}

		{
			const std::filesystem::path root = tempDir / "UnknownRoot";
			std::filesystem::create_directories(root / "levels" / "Ghost" / "entities");
			WriteRawFile(LevelCatalog::EntryPathFor(root, "Ghost"),
				"Id: Ghost\nName: Ghost\nGridCellSize: 64\n");
			WriteRawFile(root / "levels" / "Ghost" / "entities" / "777.entity",
				"ChunkID: 0\n"
				"Entity:\n"
				"  World::UUIDComponent:\n"
				"    ID:\n"
				"      m_UUID: 777\n"
				"  World::TagComponent:\n"
				"    Tag: Ghost\n"
				"  Plugin::NotRegisteredComponent:\n"
				"    Health: 42\n");

			WorldContext context;
			LevelPackage package;
			std::string error;
			CHECK(package.Load(LevelCatalog::EntryPathFor(root, "Ghost"), &error));
			CHECK(error.empty());
			Ref<Scene> scene = package.Instantiate(context);
			CHECK(scene->GetRegistry().view<UUIDComponent>().size() == 1);

			entt::registry& registry = scene->GetRegistry();
			const entt::entity handle = *registry.view<UUIDComponent>().begin();
			Entity entity(scene.get(), handle);
			std::string document;
			CHECK(SceneSerializer::SerializeEntityDocumentToYaml(entity, &document, &error));
			CHECK(document.find("Plugin::NotRegisteredComponent") != std::string::npos);
			CHECK(document.find("Health") != std::string::npos);
		}

		{
			WorldContext context;
			Scene source(context);
			Entity root = Entity::CreateEntity(&source, "CrateA");
			root.AddComponent<TransformComponent>(glm::vec3 { 3.0f, 0.0f, 0.0f });
			Entity child = Entity::CreateEntity(&source, "CrateLid");
			child.AddComponent<TransformComponent>(glm::vec3 { 0.0f, 1.0f, 0.0f });

			const entt::entity rootHandle = static_cast<entt::entity>(root);
			Gameplay::PrefabInstanceRecord& record =
				source.AddPrefabInstance("assets/prefabs/Crate.wprefab", rootHandle);
			record.Overrides[static_cast<uint32_t>(static_cast<entt::entity>(child))] = { "Location" };

			LevelPackage package;
			package.CaptureFromScene(source, "CrateLevel", 64);
			const std::filesystem::path entry = LevelCatalog::EntryPathFor(tempDir / "PrefabRoot", "CrateLevel");
			std::string error;
			CHECK(package.Save(entry, &error));
			CHECK(error.empty());

			LevelPackage reloaded;
			CHECK(reloaded.Load(entry, &error));
			Ref<Scene> restored = reloaded.Instantiate(context);
			CHECK(restored->PrefabInstances().size() == 1);
			const Gameplay::PrefabInstanceRecord& restoredRecord = restored->PrefabInstances()[0];
			CHECK(restoredRecord.PrefabPath == "assets/prefabs/Crate.wprefab");
			CHECK(restoredRecord.Overrides.size() == 1);
			CHECK(restoredRecord.Overrides.begin()->second.size() == 1);
			CHECK(restoredRecord.Overrides.begin()->second[0] == "Location");
		}

		{
			const std::filesystem::path root = tempDir / "SparseRoot";
			std::filesystem::create_directories(root / "prefabs");
			WorldContext context;

			const std::filesystem::path prefabPath = root / "prefabs" / "Crate.wprefab";
			{
				Scene templateScene(context);
				Entity crateRoot = Entity::CreateEntity(&templateScene, "Crate");
				crateRoot.AddComponent<TransformComponent>(glm::vec3 { 0.0f, 0.0f, 0.0f });
				Entity lid = Entity::CreateEntity(&templateScene, "Lid");
				lid.AddComponent<TransformComponent>(glm::vec3 { 0.0f, 0.5f, 0.0f });
				Hierarchy::SetParent(templateScene.GetRegistry(), static_cast<entt::entity>(lid),
					static_cast<entt::entity>(crateRoot));
				Entity base = Entity::CreateEntity(&templateScene, "Base");
				base.AddComponent<TransformComponent>(glm::vec3 { 0.0f, -0.5f, 0.0f });
				Hierarchy::SetParent(templateScene.GetRegistry(), static_cast<entt::entity>(base),
					static_cast<entt::entity>(crateRoot));

				std::string prefabError;
				CHECK(Gameplay::SaveFromScene(templateScene, crateRoot, prefabPath, &prefabError));
				CHECK(prefabError.empty());
			}

			const std::filesystem::path entry = LevelCatalog::EntryPathFor(root, "Sparse");
			Scene levelScene(context);
			std::vector<entt::entity> placedRoots;
			for (int index = 0; index < 3; ++index)
			{
				const Gameplay::PrefabInstanceResult placed =
					Gameplay::InstantiateFromFile(prefabPath, levelScene, entt::null);
				CHECK(placed.IsValid());
				CHECK(placed.EntityCount == 3);
				Entity placedRoot = placed.Root;
				placedRoot.GetComponent<TransformComponent>().Location =
					glm::vec3 { static_cast<float>(index) * 4.0f, 0.0f, 0.0f };
				levelScene.AddPrefabInstance("prefabs/Crate.wprefab", static_cast<entt::entity>(placed.Root));
				placedRoots.push_back(static_cast<entt::entity>(placed.Root));
			}
			CHECK(levelScene.GetRegistry().view<UUIDComponent>().size() == 9);

			LevelPackage package;
			package.SetEntryPath(entry);
			package.CaptureFromScene(levelScene, "Sparse", 64);
			std::printf("[sparse] sparse=%d captured=%zu (expect 3)\n",
				static_cast<int>(levelScene.PrefabInstances().empty() ? -1 : levelScene.PrefabInstances()[0].SparsePlacement),
				package.GetEntityCount());
			CHECK(package.GetEntityCount() == 3);
			std::string error;
			CHECK(package.Save(entry, &error));
			CHECK(error.empty());
			{
				size_t entityFiles = 0;
				for (const auto& file : std::filesystem::directory_iterator(
					root / "levels" / "Sparse" / "entities"))
					if (file.path().extension() == ".entity")
						++entityFiles;
				CHECK(entityFiles == 3);
			}

			LevelPackage reloaded;
			CHECK(reloaded.Load(entry, &error));
			Ref<Scene> restored = reloaded.Instantiate(context);
			CHECK(restored->GetRegistry().view<UUIDComponent>().size() == 9);
			CHECK(restored->PrefabInstances().size() == 3);
			std::vector<float> rootXs;
			for (const Gameplay::PrefabInstanceRecord& record : restored->PrefabInstances())
			{
				CHECK(record.Root != entt::null);
				const auto* transform = restored->GetRegistry().try_get<TransformComponent>(record.Root);
				CHECK(transform != nullptr);
				rootXs.push_back(transform->Location.x);
			}
			std::sort(rootXs.begin(), rootXs.end());
			CHECK(rootXs.size() == 3);
			CHECK(std::fabs(rootXs[0] - 0.0f) < 1e-5f);
			CHECK(std::fabs(rootXs[1] - 4.0f) < 1e-5f);
			CHECK(std::fabs(rootXs[2] - 8.0f) < 1e-5f);

			{
				std::vector<entt::entity> subtree;
				Gameplay::FlattenInstanceSubtree(levelScene.GetRegistry(), placedRoots[1], subtree);
				CHECK(subtree.size() == 3);
				const entt::entity lid = subtree[1];
				levelScene.GetRegistry().get<TransformComponent>(lid).Location = glm::vec3 { 0.0f, 2.5f, 0.0f };
				Gameplay::PrefabInstanceRecord* record = levelScene.FindPrefabInstance(placedRoots[1]);
				CHECK(record != nullptr);
				Gameplay::MarkOverride(*record, lid, "TransformComponent.Location");

				LevelPackage repacked;
				repacked.SetEntryPath(entry);
				repacked.CaptureFromScene(levelScene, "Sparse", 64);
				CHECK(repacked.GetEntityCount() == 3);
				CHECK(repacked.Save(entry, &error));
				CHECK(error.empty());

				LevelPackage reopened;
				CHECK(reopened.Load(entry, &error));
				Ref<Scene> after = reopened.Instantiate(context);
				CHECK(after->GetRegistry().view<UUIDComponent>().size() == 9);
				bool overrideSurvived = false;
				for (const entt::entity handle : after->GetRegistry().view<TransformComponent>())
				{
					const TransformComponent& transform = after->GetRegistry().get<TransformComponent>(handle);
					if (std::fabs(transform.Location.y - 2.5f) < 1e-5f)
						overrideSurvived = true;
				}
				CHECK(overrideSurvived);
			}
		}
		{
			std::vector<DataLayerDefinition> messy;
			messy.push_back({ 4u, "", false });
			messy.push_back({ 0u, "Zero", true });
			messy.push_back({ 3u, "MultiBit", true });
			messy.push_back({ 4u, "Dup", true });
			messy.push_back({ 1u, "Base_World", true });
			CHECK(NormalizeDataLayers(messy));
			CHECK(messy.size() == 2);
			CHECK(messy[0].LayerMask == 1u);
			CHECK(messy[0].Name == "Base_World");
			CHECK(messy[1].LayerMask == 4u);
			CHECK(messy[1].Name == "Layer3");
			CHECK(messy[1].DefaultActive == false);
			CHECK(!NormalizeDataLayers(messy));

			std::vector<DataLayerDefinition> fallback;
			fallback.push_back({ 0u, "OnlyZero", true });
			CHECK(NormalizeDataLayers(fallback));
			CHECK(fallback.size() == 1);
			CHECK(fallback[0].LayerMask == 1u);
			CHECK(fallback[0].Name == "Base_World");

			std::vector<DataLayerDefinition> layers { { 1u, "Base_World", true }, { 2u, "Day", true } };
			CHECK(NextFreeLayerMask(layers) == 4u);
			layers.push_back({ 0x80000000u, "Last", false });
			CHECK(NextFreeLayerMask(layers) == 4u);
			std::vector<DataLayerDefinition> everyBit;
			for (uint32_t bit = 0; bit < 32; ++bit)
				everyBit.push_back({ 1u << bit, "L" + std::to_string(bit), true });
			CHECK(NextFreeLayerMask(everyBit) == 0u);

			CHECK(IsMaskCoveredByLayers(0u, layers));
			CHECK(IsMaskCoveredByLayers(1u | 2u, layers));
			CHECK(!IsMaskCoveredByLayers(1u | 8u, layers));

			const std::filesystem::path root = tempDir / "LayerRoot";
			const std::filesystem::path entry = LevelCatalog::EntryPathFor(root, "Layered");
			LevelPackage package;
			package.SetId("Layered");
			package.SetName("Layered");
			std::vector<DataLayerDefinition>& savedLayers = package.GetDataLayers();
			savedLayers.push_back({ 2u, "Day", true });
			savedLayers.push_back({ 1u, "Base_World", true });
			savedLayers.push_back({ 2u, "DayDup", true });
			std::string error;
			CHECK(package.Save(entry, &error));
			CHECK(error.empty());

			LevelPackage reloaded;
			CHECK(reloaded.Load(entry, &error));
			CHECK(reloaded.GetDataLayers().size() == 2);
			CHECK(reloaded.GetDataLayers()[0].Name == "Base_World");
			CHECK(reloaded.GetDataLayers()[1].Name == "Day");

			const std::vector<LevelInfo> found = LevelCatalog::Discover(root);
			CHECK(found.size() == 1);
			CHECK(found[0].DataLayers.size() == 2);
			CHECK(found[0].DataLayers[1].Name == "Day");
		}

		{
			using namespace World::Level;
			const std::filesystem::path root = tempDir / "PartitionRoot";
			const std::filesystem::path entry = LevelCatalog::EntryPathFor(root, "Partitioned");
			LevelPackage package;
			package.SetId("Partitioned");
			package.SetName("Partitioned Level");

			CHECK(package.GetPartitionSettings().IsDefault());
			CHECK(package.GetGridCellSize() == 64);
			CHECK(package.GetPartitionSettings().GridPlane == PartitionGridPlane::HorizontalXZ);

			LevelPartitionSettings customSettings;
			customSettings.GridCellSize = 32;
			customSettings.GridPlane = PartitionGridPlane::VerticalXY;
			customSettings.StreamingRadius = 96.0f;
			package.SetPartitionSettings(customSettings);
			CHECK(!package.GetPartitionSettings().IsDefault());

			std::string error;
			CHECK(package.Save(entry, &error));
			CHECK(error.empty());

			LevelPackage reloaded;
			CHECK(reloaded.Load(entry, &error));
			CHECK(reloaded.GetPartitionSettings().GridCellSize == 32);
			CHECK(reloaded.GetGridCellSize() == 32);
			CHECK(reloaded.GetPartitionSettings().GridPlane == PartitionGridPlane::VerticalXY);
			CHECK(std::fabs(reloaded.GetPartitionSettings().StreamingRadius - 96.0f) < 1e-3f);

			customSettings.GridPlane = PartitionGridPlane::VerticalZY;
			package.SetPartitionSettings(customSettings);
			CHECK(package.Save(entry, &error));
			CHECK(reloaded.Load(entry, &error));
			CHECK(reloaded.GetPartitionSettings().GridPlane == PartitionGridPlane::VerticalZY);

			customSettings.GridPlane = PartitionGridPlane::Isometric;
			package.SetPartitionSettings(customSettings);
			CHECK(package.Save(entry, &error));
			CHECK(reloaded.Load(entry, &error));
			CHECK(reloaded.GetPartitionSettings().GridPlane == PartitionGridPlane::Isometric);

			customSettings.GridPlane = PartitionGridPlane::Full3D;
			package.SetPartitionSettings(customSettings);
			CHECK(package.Save(entry, &error));
			CHECK(reloaded.Load(entry, &error));
			CHECK(reloaded.GetPartitionSettings().GridPlane == PartitionGridPlane::Full3D);

			PartitionVolumeComponent volume({ 100.0f, 50.0f, 100.0f }, 16, 64.0f);
			CHECK(volume.Contains({ 50.0f, 10.0f, 50.0f }, { 0.0f, 0.0f, 0.0f }));
			CHECK(!volume.Contains({ 150.0f, 10.0f, 50.0f }, { 0.0f, 0.0f, 0.0f }));
			volume.Active = false;
			CHECK(!volume.Contains({ 0.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, 0.0f }));

			const std::filesystem::path legacyEntry = root / "scenes" / "Legacy.wlevel";
			WriteRawFile(legacyEntry,
				"Id: Legacy\n"
				"Name: Legacy Level\n"
				"GridCellSize: 128\n"
				"DataLayers:\n"
				"  - Name: Base_World\n"
				"    LayerMask: 1\n"
				"    DefaultActive: true\n");

			LevelPackage legacyLoaded;
			CHECK(legacyLoaded.Load(legacyEntry, &error));
			CHECK(legacyLoaded.GetGridCellSize() == 128);
			CHECK(legacyLoaded.GetPartitionSettings().GridCellSize == 128);
			CHECK(legacyLoaded.GetPartitionSettings().GridPlane == PartitionGridPlane::HorizontalXZ);
		}


		{
			// Verify ModelAnimationShowcase real project asset on disk
			const std::filesystem::path showcasePath = "templates/project-example/assets/scenes/ModelAnimationShowcase.wlevel";
			if (std::filesystem::exists(showcasePath))
			{
				std::string error;
				LevelPackage showcaseLevel;
				CHECK(showcaseLevel.Load(showcasePath, &error));
				CHECK(showcaseLevel.GetId() == "ModelAnimationShowcase");
				CHECK(showcaseLevel.GetDataLayers().size() == 4);
				CHECK(showcaseLevel.GetEntityCount() == 23);

				// Find Skinned Character and assert components
				const EntityDescriptor* charEnt = showcaseLevel.FindEntity(983000000000000004ull);
				CHECK(charEnt != nullptr);
				CHECK(charEnt->Name == "AAA Skinned Character");

				// Find Bone Socket Weapon
				const EntityDescriptor* weaponEnt = showcaseLevel.FindEntity(983000000000000005ull);
				CHECK(weaponEnt != nullptr);
				CHECK(weaponEnt->Name == "Energy Blade Prop");

				// Find Sequencer
				const EntityDescriptor* seqEnt = showcaseLevel.FindEntity(983000000000000021ull);
				CHECK(seqEnt != nullptr);
				CHECK(seqEnt->Name == "Cinematic Showcase Sequencer");
			}
		}

		std::filesystem::remove_all(tempDir);
		std::printf("[LevelTests] Level 2.0 .wlevel catalog + service + scene-level round trip tests passed.\n");
		return 0;
	}
	catch (const std::exception& e)
	{
		std::fprintf(stderr, "[LevelTests] FAILED: %s\n", e.what());
		return 1;
	}
}

