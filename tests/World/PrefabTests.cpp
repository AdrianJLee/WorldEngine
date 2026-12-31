#include "World/Core/Core.h"
#include "World/Core/StringPool.h"
#include "World/Core/WorldContext.h"
#include "World/Core/Vfs/DirectoryProvider.h"
#include "World/Asset/WModelIO.h"
#include "World/Gameplay/Prefab/Prefab.h"
#include "World/Level/Authoring/LevelPackage.h"
#include "World/Utils/Paths.h"
#include "World/Scene/Components.h"
#include "World/Scene/Hierarchy.h"
#include "World/Scene/Scene.h"
#include "World/Scene/SceneSerializer.h"
#include "World/Scene/MaterialSlotOverrides.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <unordered_set>
#include <algorithm>

namespace
{
	void Check(bool condition, const char* expression, int line)
	{
		if (!condition)
			throw std::runtime_error(std::string("line ") + std::to_string(line) + ": " + expression);
	}
#define CHECK(expression) Check(static_cast<bool>(expression), #expression, __LINE__)

	std::string ReadTextFile(const std::filesystem::path& path)
	{
		std::ifstream stream(path, std::ios::binary);
		std::stringstream buffer;
		buffer << stream.rdbuf();
		return buffer.str();
	}

	void WriteTextFile(const std::filesystem::path& path, const std::string& text)
	{
		std::ofstream stream(path, std::ios::binary | std::ios::trunc);
		stream << text;
	}
}

int main()
{
	try
	{
		using namespace World;
		using namespace World::Gameplay;

		WorldContext context;
		{
			namespace fs = std::filesystem;
			const auto assets = fs::temp_directory_path() /
				("worldengine-prefab-slots-" + std::to_string(static_cast<uint64_t>(UUID())));
			const auto mounted = assets / "mounted";
			const std::string logical = "prefabs/SlotPair.wprefab";
			const auto file = assets / logical;
			const auto entry = assets / "scenes" / "SlotPair.wlevel";
			const fs::path example = "templates/project-example/assets/prefabs/ExampleCube.wprefab";
			fs::create_directories(file.parent_path());
			std::string error;
			Asset::WModelData model;
			CHECK(Asset::WModelIO::ReadFile("tests/fixtures/content/models/tests/D5Fixture.wmodel", model, &error));
			CHECK(model.MaterialSlots.size() == 2);
			Scene original(context);
			auto root = InstantiateFromFile(example, original).Root;
			CHECK(root);
			auto child = InstantiateFromFile(example, original, root).Root;
			CHECK(child);
			const std::string modelPath = "models/tests/D5Fixture.wmodel";
			child.GetComponent<MeshRendererComponent>().Mesh = AssetRef::FromPath(modelPath);
			MaterialSlotOverride entire;
			entire.Patch.Overridden.Set(MaterialField::Roughness);
			entire.Patch.Values.Roughness = 0.34f;
			entire.Patch.Overridden.Set(MaterialField::Metallic);
			entire.Patch.Values.Metallic = 0.92f;
			CHECK(SetMaterialSlots(root, {entire}));
			CHECK(FindMaterialSlot(root, false, 0, -1, "", {}));
			MaterialSlotOverride first = entire;
			first.ModelPath = modelPath;
			BindMaterialSlot(first, 0, model.MaterialSlots);
			first.Patch.Overridden.Set(MaterialField::AlbedoTexture);
			first.Patch.Values.AlbedoTexture = "models/tests/textures/D5Fixture_0.wtex";
			CHECK(SetMaterialSlots(child, {first}));
			CHECK(SaveFromScene(original, root, file, &error));
			Scene placed(context);
			auto instance = InstantiateFromFile(file, placed);
			CHECK(instance.IsValid() && instance.EntityCount == 2);
			auto placedRoot = instance.Root;
			auto placedChild = Entity(&placed, Hierarchy::ChildrenOf(placed.GetRegistry(), placedRoot).at(0));
			const auto rootId = static_cast<uint64_t>(placedRoot.GetComponent<UUIDComponent>().ID);
			const auto childId = static_cast<uint64_t>(placedChild.GetComponent<UUIDComponent>().ID);
			auto& record = placed.AddPrefabInstance(logical, placedRoot);
			auto rootLayer = GetMaterialSlots(placedRoot).at(0);
			rootLayer.Patch.Overridden.Clear(MaterialField::Metallic);
			CHECK(SetMaterialSlots(placedRoot, {rootLayer}));
			auto childLayer = GetMaterialSlots(placedChild).at(0);
			childLayer.Patch.Values.AlbedoTexture.clear();
			MaterialSlotOverride added;
			added.ModelPath = modelPath;
			BindMaterialSlot(added, 1, model.MaterialSlots);
			added.MaterialPath = "materials/examples/ShowcaseMaterial.wmat";
			added.Patch.Params.push_back({"uvScale", "2, 3"});
			added.Patch.ParamBindings["uvScale"] = {"shaders/examples/ShowcaseMaterial.slang", ParamType::Vec2};
			CHECK(SetMaterialSlots(placedChild, {childLayer, added}));
			Level::LevelPackage saved;
			saved.SetEntryPath(entry);
			saved.CaptureFromScene(placed, "SlotPair", 64);
			CHECK(saved.GetEntityCount() == 1 && record.SparsePlacement && record.EntityMapping.size() == 2);
			const auto& document = saved.GetEntity(0).DocumentYaml;
			CHECK(document.find("Roughness") == std::string::npos);
			CHECK(document.find("RemovedFields") != std::string::npos && document.find("uvScale") != std::string::npos);
			CHECK(saved.Save(entry, &error));

			// Apply independent edits to the template. The instance must inherit
			// both changed roughness values while keeping the clear and removals.
			entire.Patch.Values.Roughness = 0.60f;
			first.Patch.Values.Roughness = 0.60f;
			CHECK(SetMaterialSlots(root, {entire}));
			CHECK(SetMaterialSlots(child, {first}));
			CHECK(SaveFromScene(original, root, file, &error));
			const auto previousRoot = Paths::AssetRoot();
			Paths::SetAssetRootOverride(assets);
			CHECK(ApplyPrefabChanges(record, placed, &error));
			CHECK(GetMaterialSlots(placedRoot).at(0).Patch.Values.Roughness == 0.60f);
			CHECK(!GetMaterialSlots(placedRoot).at(0).Patch.Overridden.Has(MaterialField::Metallic));
			CHECK(GetMaterialSlots(placedChild).size() == 2);
			CHECK(RevertInstance(record, placed));
			CHECK(GetMaterialSlots(placedRoot).at(0).Patch.Overridden.Has(MaterialField::Metallic));
			CHECK(GetMaterialSlots(placedChild).size() == 1);
			Paths::SetAssetRootOverride(previousRoot);

			// Only the VFS mount can supply the prefab on this independent load.
			fs::create_directories((mounted / logical).parent_path());
			fs::rename(file, mounted / logical);
			WorldContext reloadContext;
			const auto mount = reloadContext.Vfs().Mount("slot-template", std::make_shared<Vfs::DirectoryProvider>(mounted), 10);
			Level::LevelPackage reloaded;
			CHECK(reloaded.Load(entry, &error));
			auto restored = reloaded.Instantiate(reloadContext);
			CHECK(restored && restored->PrefabInstances().size() == 1);
			auto restoredRoot = restored->GetEntityByUUID(rootId);
			auto restoredChild = restored->GetEntityByUUID(childId);
			CHECK(restoredRoot && restoredChild);
			const auto local = GetMaterialSlots(restoredRoot).at(0);
			CHECK(local.Patch.Values.Roughness == 0.60f && !local.Patch.Overridden.Has(MaterialField::Metallic));
			const auto* clear = FindMaterialSlot(restoredChild, false, 0, 0, modelPath, model.MaterialSlots);
			CHECK(clear && clear->Patch.Values.Roughness == 0.60f && clear->Patch.Overridden.Has(MaterialField::AlbedoTexture));
			CHECK(clear->Patch.Values.AlbedoTexture.empty());
			const auto* extra = FindMaterialSlot(restoredChild, false, 0, 1, modelPath, model.MaterialSlots);
			CHECK(extra && extra->MaterialPath == added.MaterialPath && extra->Patch.Params == added.Patch.Params);
			CHECK(extra->Patch.ParamBindings == added.Patch.ParamBindings);
			CHECK(SetMaterialSlots(restoredChild, {}));
			reloaded.CaptureFromScene(*restored, "SlotPair", 64);
			CHECK(reloaded.GetEntityCount() == 1 && reloaded.Save(entry, &error));
			Level::LevelPackage deleted;
			CHECK(deleted.Load(entry, &error));
			auto afterDelete = deleted.Instantiate(reloadContext);
			CHECK(afterDelete && afterDelete->GetEntityByUUID(childId));
			CHECK(GetMaterialSlots(afterDelete->GetEntityByUUID(childId)).empty());
			CHECK(UnpackInstance(afterDelete->PrefabInstances().at(0)));
			CHECK(GetMaterialSlots(afterDelete->GetEntityByUUID(rootId)).at(0).Patch.Values.Roughness == 0.60f);
			CHECK(reloadContext.Vfs().Unmount(mount));
			Scene missing(reloadContext);
			CHECK(!StagePrefabDocument(missing, document, assets, &error));
			CHECK(error.find(logical) != std::string::npos && missing.GetRegistry().view<UUIDComponent>().empty());
			fs::remove_all(assets);
		}
		{
			namespace fs = std::filesystem;
			const auto assets = fs::temp_directory_path() /
				("worldengine-prefab-apply-" + std::to_string(static_cast<uint64_t>(UUID())));
			const std::string logical = "prefabs/ExampleCube.wprefab";
			fs::create_directories(assets / "prefabs");
			const auto file = assets / logical;
			fs::copy_file(fs::path("templates/project-example/assets") / logical, file);
			const auto originalRoot = Paths::AssetRoot();
			Paths::SetAssetRootOverride(assets);
			CHECK(fs::equivalent(ResolvePrefabPath(logical), file));
			CHECK(ResolvePrefabPath("../ExampleCube.wprefab").empty());
			const auto version = Level::LevelPackage::DiskVersion(file);
			auto templateScene = CreateRef<Scene>(context);
			CHECK(SceneSerializer(templateScene).Deserialize(file.string()));
			const auto templateEntity = *templateScene->GetRegistry().view<UUIDComponent>().begin();
			const auto id = templateScene->GetRegistry().get<UUIDComponent>(templateEntity).ID;
			Scene placed(context);
			auto instance = InstantiateFromFile(ResolvePrefabPath(logical), placed);
			CHECK(instance.IsValid());
			CHECK(instance.Root.GetComponent<TransformComponent>().Scale.x == 1.0f);
			instance.Root.GetComponent<TransformComponent>().SetScale({ 2.0f, 1.0f, 1.0f });
			std::string error;
			const auto permissions = fs::status(file).permissions();
			// Windows maps all three write bits to one FILE_ATTRIBUTE_READONLY flag.
			constexpr auto writes = fs::perms::owner_write | fs::perms::group_write | fs::perms::others_write;
			fs::permissions(file, writes, fs::perm_options::remove);
			CHECK((fs::status(file).permissions() & writes) == fs::perms::none);
			const bool wroteReadOnly = SaveFromScene(placed, instance.Root, file, &error, version, true);
			fs::permissions(file, permissions);
			CHECK(!wroteReadOnly);
			CHECK(error.find("Read-only prefab: " + file.u8string()) != std::string::npos);
			CHECK(Level::LevelPackage::DiskVersion(file) == version);
			CHECK(SaveFromScene(placed, instance.Root, file, &error, version, true));
			auto independent = CreateRef<Scene>(context);
			CHECK(SceneSerializer(independent).Deserialize(file.string()));
			const auto loaded = *independent->GetRegistry().view<UUIDComponent>().begin();
			CHECK(independent->GetRegistry().get<UUIDComponent>(loaded).ID == id);
			CHECK(independent->GetRegistry().get<TransformComponent>(loaded).Scale.x == 2.0f);
			const auto saved = ReadTextFile(file);
			CHECK(!SaveFromScene(placed, instance.Root, file, &error, version, true));
			CHECK(ReadTextFile(file) == saved);
			auto& record = placed.AddPrefabInstance(logical, static_cast<entt::entity>(instance.Root));
			instance.Root.GetComponent<TransformComponent>().SetScale({ 3.0f, 1.0f, 1.0f });
			CHECK(RevertInstance(record, placed));
			CHECK(instance.Root.GetComponent<TransformComponent>().Scale.x == 2.0f);
			Paths::SetAssetRootOverride(originalRoot);
			fs::remove_all(assets);
		}
		Scene source(context);
		Scene destination(context);

		auto& sourceRegistry = source.GetRegistry();
		const entt::entity root = sourceRegistry.create();
		sourceRegistry.emplace<UUIDComponent>(root, UUID());
		sourceRegistry.emplace<TagComponent>(root, "Prefab Root");
		sourceRegistry.emplace<TransformComponent>(root, TransformComponent(glm::vec3(1.0f, 2.0f, 3.0f)));
		MeshRendererComponent mesh;
		mesh.Primitive = MeshRendererComponent::PrimitiveShape::Cube;
		mesh.Color = { 0.2f, 0.6f, 0.9f, 1.0f };
		sourceRegistry.emplace<MeshRendererComponent>(root, mesh);

		const entt::entity child = sourceRegistry.create();
		sourceRegistry.emplace<UUIDComponent>(child, UUID());
		sourceRegistry.emplace<TagComponent>(child, "Prefab Child");
		sourceRegistry.emplace<TransformComponent>(child, TransformComponent(glm::vec3(0.0f, 1.0f, 0.0f)));
		CHECK(Hierarchy::SetParent(sourceRegistry, child, root));

		const entt::entity unrelated = sourceRegistry.create();
		sourceRegistry.emplace<UUIDComponent>(unrelated, UUID());
		sourceRegistry.emplace<TagComponent>(unrelated, "Not In Prefab");

		auto& destinationRegistry = destination.GetRegistry();
		const entt::entity host = destinationRegistry.create();
		destinationRegistry.emplace<UUIDComponent>(host, UUID());
		destinationRegistry.emplace<TagComponent>(host, "Host");
		destinationRegistry.emplace<TransformComponent>(host, TransformComponent(glm::vec3(10.0f, 0.0f, 0.0f)));

		const PrefabInstanceResult instance =
			Instantiate(source, Entity(&source, root), destination, host);
		CHECK(instance.IsValid());
		CHECK(instance.EntityCount == 2);
		CHECK(instance.Root.IsValid());
		CHECK(instance.Root.GetScene() == &destination);

		const auto instanceMesh = destinationRegistry.get<MeshRendererComponent>(
			static_cast<entt::entity>(instance.Root));
		CHECK(instanceMesh.Primitive == MeshRendererComponent::PrimitiveShape::Cube);
		CHECK(std::fabs(instanceMesh.Color.z - 0.9f) < 1e-5f);
		const UUID sourceUuid = sourceRegistry.get<UUIDComponent>(root).ID;
		const UUID instanceUuid = destinationRegistry.get<UUIDComponent>(static_cast<entt::entity>(instance.Root)).ID;
		CHECK(!(sourceUuid == instanceUuid));

		const entt::entity instanceRootHandle = static_cast<entt::entity>(instance.Root);
		CHECK(destinationRegistry.get<HierarchyComponent>(instanceRootHandle).Parent == host);
		const auto& instanceChildren = Hierarchy::ChildrenOf(destinationRegistry, instanceRootHandle);
		CHECK(instanceChildren.size() == 1);
		const entt::entity instanceChild = instanceChildren[0];
		CHECK(destinationRegistry.get<HierarchyComponent>(instanceChild).Parent == instanceRootHandle);
		CHECK(StringPool::Get().NameOf(destinationRegistry.get<TagComponent>(instanceChild).Tag) == "Prefab Child");
		const glm::vec3 childWorld =
			glm::vec3(destinationRegistry.get<WorldTransformComponent>(instanceChild).Matrix[3]);
		CHECK(glm::length(childWorld - glm::vec3(11.0f, 3.0f, 3.0f)) < 1e-3f);

		size_t notInPrefab = 0;
		for (const auto entity : destinationRegistry.view<TagComponent>())
			if (StringPool::Get().NameOf(destinationRegistry.get<TagComponent>(entity).Tag) == "Not In Prefab")
				notInPrefab++;
		CHECK(notInPrefab == 0);

		const PrefabInstanceResult second =
			Instantiate(source, Entity(&source, root), destination, entt::null);
		CHECK(second.IsValid());
		std::unordered_set<uint64_t> uuids;
		for (const auto entity : destinationRegistry.view<UUIDComponent>())
			uuids.insert(static_cast<uint64_t>(destinationRegistry.get<UUIDComponent>(entity).ID));
		CHECK(uuids.size() == static_cast<size_t>(destinationRegistry.view<UUIDComponent>().size()));

		{
			const std::filesystem::path prefabPath =
				std::filesystem::temp_directory_path() / "worldengine-prefab-test.wprefab";
			std::string error;
			CHECK(SaveFromScene(source, Entity(&source, root), prefabPath, &error));
			CHECK(error.empty());
			CHECK(std::filesystem::exists(prefabPath));

			Scene loaded(context);
			auto& loadedRegistry = loaded.GetRegistry();
			const entt::entity host2 = loadedRegistry.create();
			loadedRegistry.emplace<UUIDComponent>(host2, UUID());
			loadedRegistry.emplace<TagComponent>(host2, "Host2");
			loadedRegistry.emplace<TransformComponent>(host2, TransformComponent(glm::vec3(-5.0f, 0.0f, 0.0f)));

			const PrefabInstanceResult fromFile = InstantiateFromFile(prefabPath, loaded, host2);
			CHECK(fromFile.IsValid());
			CHECK(fromFile.EntityCount == 2);

			const entt::entity fileRoot = static_cast<entt::entity>(fromFile.Root);
			CHECK(StringPool::Get().NameOf(loadedRegistry.get<TagComponent>(fileRoot).Tag) == "Prefab Root");
			CHECK(loadedRegistry.get<HierarchyComponent>(fileRoot).Parent == host2);
			const auto& fileChildren = Hierarchy::ChildrenOf(loadedRegistry, fileRoot);
			CHECK(fileChildren.size() == 1);
			CHECK(StringPool::Get().NameOf(loadedRegistry.get<TagComponent>(fileChildren[0]).Tag) == "Prefab Child");
			// Host2(-5,0,0) + Root(1,2,3) + Child(0,1,0) = (-4,3,3)
			const glm::vec3 fileChildWorld =
				glm::vec3(loadedRegistry.get<WorldTransformComponent>(fileChildren[0]).Matrix[3]);
			CHECK(glm::length(fileChildWorld - glm::vec3(-4.0f, 3.0f, 3.0f)) < 1e-3f);

			CHECK(!InstantiateFromFile(std::filesystem::temp_directory_path() / "missing.wprefab", loaded).IsValid());
			std::filesystem::remove(prefabPath);
		}
		{
			const std::filesystem::path prefabPath =
				std::filesystem::temp_directory_path() / "worldengine-prefab-override.wprefab";
			std::string error;
			CHECK(SaveFromScene(source, Entity(&source, root), prefabPath, &error));

			Scene target(context);
			const PrefabInstanceResult instance = InstantiateFromFile(prefabPath, target);
			CHECK(instance.IsValid());
			const entt::entity instanceRoot = static_cast<entt::entity>(instance.Root);
			auto& targetRegistry = target.GetRegistry();

			PrefabInstanceRecord record;
			record.PrefabPath = prefabPath.string();
			record.Root = instanceRoot;
			CHECK(record.IsValid());
			CHECK(!HasOverride(record, instanceRoot));

			targetRegistry.get<TagComponent>(instanceRoot).Tag = StringPool::Get().InternName("Edited Tag");
			targetRegistry.get<MeshRendererComponent>(instanceRoot).Color = { 1.0f, 0.0f, 0.0f, 1.0f };
			MarkOverride(record, instanceRoot, "TagComponent.Tag");
			MarkOverride(record, instanceRoot, "MeshRendererComponent.Color");
			MarkOverride(record, instanceRoot, "TagComponent.Tag");
			CHECK(HasOverride(record, instanceRoot));
			CHECK(GetOverrideCount(record) == 2);

			CHECK(RevertInstance(record, target));
			CHECK(StringPool::Get().NameOf(targetRegistry.get<TagComponent>(instanceRoot).Tag) == "Prefab Root");
			CHECK(std::fabs(targetRegistry.get<MeshRendererComponent>(instanceRoot).Color.z - 0.9f) < 1e-5f);
			CHECK(!HasOverride(record, instanceRoot));
			CHECK(GetOverrideCount(record) == 0);

			PrefabInstanceRecord empty;
			CHECK(!RevertInstance(empty, target));
			std::filesystem::remove(prefabPath);
		}
		{
			const std::filesystem::path prefabPath =
				std::filesystem::temp_directory_path() / "worldengine-prefab-unpack.wprefab";
			std::string error;
			CHECK(SaveFromScene(source, Entity(&source, root), prefabPath, &error));

			Scene target(context);
			const PrefabInstanceResult instance = InstantiateFromFile(prefabPath, target);
			CHECK(instance.IsValid());
			const entt::entity instanceRoot = static_cast<entt::entity>(instance.Root);
			auto& targetRegistry = target.GetRegistry();

			PrefabInstanceRecord record;
			record.PrefabPath = prefabPath.string();
			record.Root = instanceRoot;
			CHECK(CanRevert(record, target));

			targetRegistry.get<TagComponent>(instanceRoot).Tag = StringPool::Get().InternName("Edited Before Unpack");
			MarkOverride(record, instanceRoot, "TagComponent.Tag");
			CHECK(GetOverrideCount(record) == 1);

			CHECK(UnpackInstance(record));
			CHECK(record.PrefabPath.empty());
			CHECK(GetOverrideCount(record) == 0);
			CHECK(!CanRevert(record, target));
			CHECK(!RevertInstance(record, target));
			CHECK(StringPool::Get().NameOf(targetRegistry.get<TagComponent>(instanceRoot).Tag) == "Edited Before Unpack");
			CHECK(Hierarchy::ChildrenOf(targetRegistry, instanceRoot).size() == 1);

			PrefabInstanceRecord empty;
			CHECK(!UnpackInstance(empty));
			std::filesystem::remove(prefabPath);
		}
		{
			const std::filesystem::path prefabPath =
				std::filesystem::temp_directory_path() / "worldengine-prefab-persist.wprefab";
			const std::filesystem::path scenePath =
				std::filesystem::temp_directory_path() / "worldengine-prefab-persist.wprefab";
			const std::filesystem::path emptyScenePath =
				std::filesystem::temp_directory_path() / "worldengine-prefab-empty.wprefab";
			const std::filesystem::path orphanScenePath =
				std::filesystem::temp_directory_path() / "worldengine-prefab-orphan.wprefab";

			std::string error;
			CHECK(SaveFromScene(source, Entity(&source, root), prefabPath, &error));

			auto sceneA = CreateRef<Scene>(context);
			const PrefabInstanceResult instance = InstantiateFromFile(prefabPath, *sceneA);
			CHECK(instance.IsValid());
			const entt::entity instanceRoot = static_cast<entt::entity>(instance.Root);
			const UUID instanceUuid = sceneA->GetRegistry().get<UUIDComponent>(instanceRoot).ID;

			PrefabInstanceRecord& record = sceneA->AddPrefabInstance("prefabs/X.wprefab", instanceRoot);
			CHECK(record.IsValid());
			CHECK(record.Root == instanceRoot);
			CHECK(sceneA->PrefabInstances().size() == 1);
			CHECK(sceneA->FindPrefabInstance(instanceRoot) == &record);
			CHECK(sceneA->FindPrefabInstance(entt::null) == nullptr);
			MarkOverride(record, instanceRoot, "TransformComponent.Location");
			CHECK(GetOverrideCount(record) == 1);

			PrefabInstanceRecord& updated = sceneA->AddPrefabInstance("prefabs/X.wprefab", instanceRoot);
			CHECK(sceneA->PrefabInstances().size() == 1);
			CHECK(&updated == &record);
			CHECK(GetOverrideCount(updated) == 1);

			{
				SceneSerializer serializer(sceneA);
				CHECK(serializer.Serialize(scenePath.string()));
			}
			{
				const std::string text = ReadTextFile(scenePath);
				CHECK(text.find("Prefabs:") != std::string::npos);
				CHECK(text.find("prefabs/X.wprefab") != std::string::npos);
				CHECK(text.find("TransformComponent.Location") != std::string::npos);
				CHECK(text.find("Fields: [TransformComponent.Location]") != std::string::npos);
				CHECK(text.find(std::to_string(static_cast<uint64_t>(instanceUuid))) != std::string::npos);
			}

			auto sceneB = CreateRef<Scene>(context);
			{
				SceneSerializer serializer(sceneB);
				CHECK(serializer.Deserialize(scenePath.string()));
				CHECK(serializer.GetLastError().empty());
			}
			CHECK(sceneB->PrefabInstances().size() == 1);
			const PrefabInstanceRecord& restored = sceneB->PrefabInstances()[0];
			CHECK(restored.IsValid());
			CHECK(restored.PrefabPath == "prefabs/X.wprefab");
			CHECK(sceneB->GetRegistry().valid(restored.Root));
			CHECK(sceneB->FindPrefabInstance(restored.Root) == &restored);
			CHECK(static_cast<uint64_t>(sceneB->GetRegistry().get<UUIDComponent>(restored.Root).ID) ==
				static_cast<uint64_t>(instanceUuid));
			CHECK(GetOverrideCount(restored) == 1);
			CHECK(HasOverride(restored, restored.Root));
			CHECK(CanRevert(restored, *sceneB));
			const auto restoredFields = restored.Overrides.find(static_cast<uint32_t>(restored.Root));
			CHECK(restoredFields != restored.Overrides.end());
			CHECK(restoredFields->second.size() == 1);
			CHECK(restoredFields->second[0] == "TransformComponent.Location");

			sceneB->PrefabInstances().clear();
			{
				SceneSerializer serializer(sceneB);
				CHECK(serializer.Serialize(emptyScenePath.string()));
			}
			CHECK(ReadTextFile(emptyScenePath).find("Prefabs:") == std::string::npos);

			CHECK(sceneA->RemovePrefabInstance(instanceRoot));
			CHECK(sceneA->FindPrefabInstance(instanceRoot) == nullptr);
			CHECK(!sceneA->RemovePrefabInstance(instanceRoot));

			WriteTextFile(orphanScenePath,
				"FormatVersion: 2\n"
				"Scene: Untitled\n"
				"Entities:\n"
				"  - World::UUIDComponent:\n"
				"      ID:\n"
				"        m_UUID: 111\n"
				"    World::TagComponent:\n"
				"      Tag: Ghost Host\n"
				"Prefabs:\n"
				"  - Path: prefabs/Host.wprefab\n"
				"    Root: 111\n"
				"    Overrides:\n"
				"      - Entity: 222\n"
				"        Fields: [TransformComponent.Location]\n"
				"      - Entity: 111\n"
				"        Fields: [TagComponent.Tag]\n"
				"  - Path: prefabs/Orphan.wprefab\n"
				"    Root: 333\n"
				"    Overrides:\n"
				"      - Entity: 333\n"
				"        Fields: [TransformComponent.Location]\n");
			auto orphanScene = CreateRef<Scene>(context);
			{
				SceneSerializer serializer(orphanScene);
				CHECK(serializer.Deserialize(orphanScenePath.string()));
				CHECK(serializer.GetLastError().empty());
			}
			CHECK(orphanScene->GetRegistry().view<UUIDComponent>().size() == 1);
			CHECK(orphanScene->PrefabInstances().size() == 1);
			const PrefabInstanceRecord& hostRecord = orphanScene->PrefabInstances()[0];
			CHECK(hostRecord.PrefabPath == "prefabs/Host.wprefab");
			CHECK(CanRevert(hostRecord, *orphanScene));
			CHECK(GetOverrideCount(hostRecord) == 1);
			CHECK(hostRecord.Overrides.size() == 1);
			CHECK(hostRecord.Overrides.begin()->first == static_cast<uint32_t>(hostRecord.Root));
			CHECK(hostRecord.Overrides.begin()->second[0] == "TagComponent.Tag");

			std::filesystem::remove(prefabPath);
			std::filesystem::remove(scenePath);
			std::filesystem::remove(emptyScenePath);
			std::filesystem::remove(orphanScenePath);
		}
		{
			const std::filesystem::path prefabPath =
				std::filesystem::temp_directory_path() / "worldengine-prefab-follow.wprefab";
			const std::filesystem::path mismatchPath =
				std::filesystem::temp_directory_path() / "worldengine-prefab-follow-mismatch.wprefab";
			const std::filesystem::path treePath =
				std::filesystem::temp_directory_path() / "worldengine-prefab-follow-tree.wprefab";
			std::string error;
			CHECK(SaveFromScene(source, Entity(&source, root), prefabPath, &error));
			CHECK(error.empty());

			Scene target(context);
			const PrefabInstanceResult instance = InstantiateFromFile(prefabPath, target);
			CHECK(instance.IsValid());
			const entt::entity instanceRoot = static_cast<entt::entity>(instance.Root);
			auto& targetRegistry = target.GetRegistry();
			const entt::entity instanceChild = Hierarchy::ChildrenOf(targetRegistry, instanceRoot)[0];

			PrefabInstanceRecord record;
			record.PrefabPath = prefabPath.string();
			record.Root = instanceRoot;
			CHECK(record.IsValid());

			targetRegistry.get<TagComponent>(instanceRoot).Tag = StringPool::Get().InternName("Instance Tag");
			targetRegistry.get<TransformComponent>(instanceRoot).SetLocation(glm::vec3(7.0f, 0.0f, 0.0f));
			MarkOverride(record, instanceRoot, "TagComponent.Tag");
			MarkOverride(record, instanceRoot, "TransformComponent.Location");

			sourceRegistry.get<TagComponent>(root).Tag = StringPool::Get().InternName("Prefab Tag v2");
			sourceRegistry.get<TransformComponent>(root).SetLocation(glm::vec3(4.0f, 5.0f, 6.0f));
			sourceRegistry.get<MeshRendererComponent>(root).Color = { 0.1f, 0.2f, 0.3f, 1.0f };
			sourceRegistry.get<TransformComponent>(child).SetLocation(glm::vec3(0.0f, 5.0f, 0.0f));
			CHECK(SaveFromScene(source, Entity(&source, root), prefabPath, &error));
			if (!error.empty()) throw std::runtime_error("SaveFromScene: " + error);

			CHECK(ApplyPrefabChanges(record, target, &error));
			if (!error.empty()) throw std::runtime_error("ApplyPrefabChanges: " + error);
			CHECK(StringPool::Get().NameOf(targetRegistry.get<TagComponent>(instanceRoot).Tag) == "Instance Tag");
			const auto& followedTransform = targetRegistry.get<TransformComponent>(instanceRoot);
			CHECK(glm::length(followedTransform.Location - glm::vec3(7.0f, 0.0f, 0.0f)) < 1e-5f);
			CHECK(glm::length(glm::vec3(followedTransform.GetLocalMatrix()[3]) - glm::vec3(7.0f, 0.0f, 0.0f)) < 1e-4f);
			CHECK(GetOverrideCount(record) == 2);
			CHECK(HasOverride(record, instanceRoot));
			CHECK(record.Root == instanceRoot);
			CHECK(Hierarchy::ChildrenOf(targetRegistry, instanceRoot).size() == 1);
			const auto& followedMesh = targetRegistry.get<MeshRendererComponent>(instanceRoot);
			CHECK(std::fabs(followedMesh.Color.r - 0.1f) < 1e-5f);
			CHECK(std::fabs(followedMesh.Color.g - 0.2f) < 1e-5f);
			CHECK(std::fabs(followedMesh.Color.b - 0.3f) < 1e-5f);
			CHECK(glm::length(targetRegistry.get<TransformComponent>(instanceChild).Location
				- glm::vec3(0.0f, 5.0f, 0.0f)) < 1e-5f);
			CHECK(glm::length(targetRegistry.get<TransformComponent>(instanceRoot).Scale
				- glm::vec3(1.0f)) < 1e-5f);

			MarkOverride(record, instanceRoot, "TransformComponent.NoSuchField");
			targetRegistry.get<TagComponent>(instanceRoot).Tag = StringPool::Get().InternName("Instance Tag 2");
			CHECK(ApplyPrefabChanges(record, target, &error));
			CHECK(!error.empty());
			CHECK(StringPool::Get().NameOf(targetRegistry.get<TagComponent>(instanceRoot).Tag) == "Instance Tag 2");
			CHECK(glm::length(targetRegistry.get<TransformComponent>(instanceRoot).Location
				- glm::vec3(7.0f, 0.0f, 0.0f)) < 1e-5f);
			CHECK(std::fabs(targetRegistry.get<MeshRendererComponent>(instanceRoot).Color.g - 0.2f) < 1e-5f);
			CHECK(GetOverrideCount(record) == 3);

			CHECK(SaveFromScene(source, Entity(&source, unrelated), mismatchPath, &error));
			CHECK(error.empty());
			PrefabInstanceRecord mismatch = record;
			mismatch.PrefabPath = mismatchPath.string();
			CHECK(!ApplyPrefabChanges(mismatch, target, &error));
			CHECK(!error.empty());
			CHECK(GetOverrideCount(mismatch) == 3);
			CHECK(StringPool::Get().NameOf(targetRegistry.get<TagComponent>(instanceRoot).Tag) == "Instance Tag 2");
			CHECK(glm::length(targetRegistry.get<TransformComponent>(instanceRoot).Location
				- glm::vec3(7.0f, 0.0f, 0.0f)) < 1e-5f);
			CHECK(std::fabs(targetRegistry.get<MeshRendererComponent>(instanceRoot).Color.g - 0.2f) < 1e-5f);
			CHECK(Hierarchy::ChildrenOf(targetRegistry, instanceRoot).size() == 1);

			PrefabInstanceRecord empty;
			CHECK(!ApplyPrefabChanges(empty, target, &error));
			CHECK(!error.empty());

			Scene treeSource(context);
			auto& treeSourceRegistry = treeSource.GetRegistry();
			const entt::entity treeRoot = treeSourceRegistry.create();
			treeSourceRegistry.emplace<UUIDComponent>(treeRoot, UUID());
			treeSourceRegistry.emplace<TagComponent>(treeRoot, "Tree Root");
			treeSourceRegistry.emplace<TransformComponent>(treeRoot, TransformComponent(glm::vec3(0.0f)));
			const entt::entity treeA = treeSourceRegistry.create();
			treeSourceRegistry.emplace<UUIDComponent>(treeA, UUID());
			treeSourceRegistry.emplace<TagComponent>(treeA, "Tree A");
			treeSourceRegistry.emplace<TransformComponent>(treeA, TransformComponent(glm::vec3(1.0f, 0.0f, 0.0f)));
			const entt::entity treeB = treeSourceRegistry.create();
			treeSourceRegistry.emplace<UUIDComponent>(treeB, UUID());
			treeSourceRegistry.emplace<TagComponent>(treeB, "Tree B");
			treeSourceRegistry.emplace<TransformComponent>(treeB, TransformComponent(glm::vec3(2.0f, 0.0f, 0.0f)));
			CHECK(Hierarchy::SetParent(treeSourceRegistry, treeA, treeRoot));
			CHECK(Hierarchy::SetParent(treeSourceRegistry, treeB, treeRoot));
			CHECK(SaveFromScene(treeSource, Entity(&treeSource, treeRoot), treePath, &error));
			CHECK(error.empty());

			Scene treeTarget(context);
			const PrefabInstanceResult treeInstance = InstantiateFromFile(treePath, treeTarget);
			CHECK(treeInstance.IsValid());
			CHECK(treeInstance.EntityCount == 3);
			const entt::entity treeInstanceRoot = static_cast<entt::entity>(treeInstance.Root);
			auto& treeTargetRegistry = treeTarget.GetRegistry();
			const auto& treeChildren = Hierarchy::ChildrenOf(treeTargetRegistry, treeInstanceRoot);
			CHECK(treeChildren.size() == 2);
			entt::entity instanceA = entt::null;
			entt::entity instanceB = entt::null;
			for (const entt::entity childEntity : treeChildren)
			{
				const std::string& tag = StringPool::Get().NameOf(treeTargetRegistry.get<TagComponent>(childEntity).Tag);
				if (tag == "Tree A")
					instanceA = childEntity;
				else if (tag == "Tree B")
					instanceB = childEntity;
			}
			CHECK(instanceA != entt::null);
			CHECK(instanceB != entt::null);
			CHECK(StringPool::Get().NameOf(treeTargetRegistry.get<TagComponent>(instanceA).Tag) == "Tree A");
			CHECK(Hierarchy::SetParent(treeTargetRegistry, instanceA, instanceB));

			PrefabInstanceRecord treeRecord;
			treeRecord.PrefabPath = treePath.string();
			treeRecord.Root = treeInstanceRoot;
			CHECK(!ApplyPrefabChanges(treeRecord, treeTarget, &error));
			CHECK(!error.empty());
			CHECK(treeTargetRegistry.get<HierarchyComponent>(instanceA).Parent == instanceB);
			CHECK(StringPool::Get().NameOf(treeTargetRegistry.get<TagComponent>(instanceA).Tag) == "Tree A");
			CHECK(StringPool::Get().NameOf(treeTargetRegistry.get<TagComponent>(instanceB).Tag) == "Tree B");
			CHECK(StringPool::Get().NameOf(treeTargetRegistry.get<TagComponent>(treeInstanceRoot).Tag) == "Tree Root");

			sourceRegistry.get<TagComponent>(root).Tag = StringPool::Get().InternName("Prefab Root");
			sourceRegistry.get<TransformComponent>(root).SetLocation(glm::vec3(1.0f, 2.0f, 3.0f));
			sourceRegistry.get<MeshRendererComponent>(root).Color = { 0.2f, 0.6f, 0.9f, 1.0f };
			sourceRegistry.get<TransformComponent>(child).SetLocation(glm::vec3(0.0f, 1.0f, 0.0f));
			std::filesystem::remove(prefabPath);
			std::filesystem::remove(mismatchPath);
			std::filesystem::remove(treePath);
		}
		{
			const std::filesystem::path templatePath =
				std::filesystem::temp_directory_path() / "worldengine-prefab-v2-m0.wprefab";
			const std::filesystem::path evolvedPath =
				std::filesystem::temp_directory_path() / "worldengine-prefab-v2-evolved.wprefab";

			std::string error;
			CHECK(SaveFromScene(source, Entity(&source, root), templatePath, &error));
			CHECK(error.empty());

			auto loadedTemplate = CreateRef<Scene>(context);
			{
				SceneSerializer serializer(loadedTemplate);
				CHECK(serializer.Deserialize(templatePath.string()));
			}
			entt::entity loadedRoot = entt::null;
			for (const auto e : loadedTemplate->GetRegistry().view<UUIDComponent>())
			{
				const auto* h = loadedTemplate->GetRegistry().try_get<HierarchyComponent>(e);
				if (!h || h->Parent == entt::null || !loadedTemplate->GetRegistry().valid(h->Parent))
				{
					loadedRoot = e;
					break;
				}
			}
			std::vector<entt::entity> templateOrder;
			FlattenInstanceSubtree(loadedTemplate->GetRegistry(), loadedRoot, templateOrder);
			std::vector<PrefabLocalId> templateLocalIds;
			templateLocalIds.reserve(templateOrder.size());
			for (const entt::entity e : templateOrder)
				templateLocalIds.push_back(static_cast<uint64_t>(loadedTemplate->GetRegistry().get<UUIDComponent>(e).ID));

			CHECK(templateLocalIds.size() == 2);
						const PrefabLocalId rootLocalId = templateLocalIds[0];
			
			const PrefabLocalId childLocalId = templateLocalIds[1];
			CHECK(rootLocalId != 0);
			CHECK(childLocalId != 0);
			CHECK(rootLocalId != childLocalId);

			Scene destA(context);
			std::unordered_map<PrefabLocalId, uint64_t> mapping;
			const PrefabInstanceResult resA = InstantiateFromFileWithMapping(templatePath, destA, entt::null, mapping);
			CHECK(resA.IsValid());
			CHECK(resA.EntityCount == 2);
			CHECK(mapping.size() == 2);
			CHECK(mapping.count(rootLocalId) == 1);
			CHECK(mapping.count(childLocalId) == 1);
			const uint64_t rootLevelUuid = mapping[rootLocalId];
			const uint64_t childLevelUuid = mapping[childLocalId];
			CHECK(destA.GetRegistry().get<UUIDComponent>(static_cast<entt::entity>(resA.Root)).ID == UUID(rootLevelUuid));

			Scene destB(context);
			std::unordered_map<PrefabLocalId, uint64_t> mappingCopy = mapping;
			const PrefabInstanceResult resB = InstantiateFromFileWithMapping(templatePath, destB, entt::null, mappingCopy);
			CHECK(resB.IsValid());
			CHECK(resB.EntityCount == 2);
			CHECK(destB.GetRegistry().get<UUIDComponent>(static_cast<entt::entity>(resB.Root)).ID == UUID(rootLevelUuid));
			const auto childrenB = Hierarchy::ChildrenOf(destB.GetRegistry(), static_cast<entt::entity>(resB.Root));
			CHECK(childrenB.size() == 1);
			CHECK(destB.GetRegistry().get<UUIDComponent>(childrenB[0]).ID == UUID(childLevelUuid));

			Scene evolvedSource(context);
			auto& evolvedReg = evolvedSource.GetRegistry();
			const entt::entity evoRoot = evolvedReg.create();
			evolvedReg.emplace<UUIDComponent>(evoRoot, UUID(rootLocalId));
			evolvedReg.emplace<TagComponent>(evoRoot, "Evo Root");
			evolvedReg.emplace<TransformComponent>(evoRoot);

			const entt::entity evoChildOld = evolvedReg.create();
			evolvedReg.emplace<UUIDComponent>(evoChildOld, UUID(childLocalId));
			evolvedReg.emplace<TagComponent>(evoChildOld, "Evo Child Old");
			evolvedReg.emplace<TransformComponent>(evoChildOld);
			CHECK(Hierarchy::SetParent(evolvedReg, evoChildOld, evoRoot));

			const entt::entity evoChildNew = evolvedReg.create();
			const PrefabLocalId newChildLocalId = 999988887777ull;
			evolvedReg.emplace<UUIDComponent>(evoChildNew, UUID(newChildLocalId));
			evolvedReg.emplace<TagComponent>(evoChildNew, "Evo Child New");
			evolvedReg.emplace<TransformComponent>(evoChildNew);
			CHECK(Hierarchy::SetParent(evolvedReg, evoChildNew, evoRoot));

			CHECK(SaveFromScene(evolvedSource, Entity(&evolvedSource, evoRoot), evolvedPath, &error));

			Scene destC(context);
			std::unordered_map<PrefabLocalId, uint64_t> mappingC = mapping;
			const PrefabInstanceResult resC = InstantiateFromFileWithMapping(evolvedPath, destC, entt::null, mappingC);
			CHECK(resC.IsValid());
			CHECK(resC.EntityCount == 3);
						
			CHECK(mappingC.size() == 3);
			CHECK(mappingC[rootLocalId] == rootLevelUuid);
			CHECK(mappingC[childLocalId] == childLevelUuid);
			CHECK(mappingC.count(newChildLocalId) == 1);

			Scene destD(context);
			std::unordered_map<PrefabLocalId, uint64_t> mappingD = mapping;
			const std::vector<PrefabLocalId> tombstones = { childLocalId };
			const PrefabInstanceResult resD = InstantiateFromFileWithMapping(templatePath, destD, entt::null, mappingD, tombstones);
			CHECK(resD.IsValid());
			CHECK(resD.EntityCount == 1);
			CHECK(Hierarchy::ChildrenOf(destD.GetRegistry(), static_cast<entt::entity>(resD.Root)).empty());

			std::filesystem::remove(templatePath);
			std::filesystem::remove(evolvedPath);
		}
		std::printf("World.Prefab: all checks passed\n");
		return 0;
	}
	catch (const std::exception& error)
	{
		std::fprintf(stderr, "World.Prefab FAILED: %s\n", error.what());
		return 1;
	}
}
