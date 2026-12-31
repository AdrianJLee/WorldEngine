#include "World/Asset/BuiltinImporters.h"
#include "World/Asset/CookPipeline.h"
#include "World/Asset/MaterialDependencies.h"
#include "World/Core/Log.h"
#include "World/Core/Vfs/PackageProvider.h"
#include "World/Core/WorldContext.h"
#include "World/Gameplay/Prefab/Prefab.h"
#include "World/Level/Core/ChunkIndex.h"
#include "World/Level/Cooking/LevelCooker.h"
#include "World/Level/Runtime/StreamableChunk.h"
#include "World/Renderer/Texture/TextureImportSettings.h"
#include "World/Scene/Components.h"
#include "World/Scene/Hierarchy.h"
#include "World/Scene/MaterialSlotOverrides.h"
#include "World/Scene/SceneSerializer.h"
#include "World/Utils/Paths.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <stdexcept>

namespace
{
	namespace fs = std::filesystem;
	using namespace World;
	using namespace World::Asset;
	namespace Level = World::Level;
	constexpr auto Prefab = "prefabs/MaterialPackage.wprefab";
	constexpr auto Entry = "scenes/MaterialPackage.wlevel";
	constexpr auto ChildMaterial = "materials/MaterialPackage.wmat";
	constexpr auto BaseMaterial = "materials/examples/ShowcaseMaterial.wmat";
	constexpr auto LocalTexture = "textures/ui/MaterialPackage.wtex";
	constexpr auto Shader = "shaders/examples/ShowcaseMaterial.slang";
	constexpr auto Chunks = "levels/MaterialPackage/cooked/";

	void Require(bool ok, const std::string& message)
	{
		if (!ok) throw std::runtime_error(message);
	}

	struct TemporaryProject
	{
		fs::path Root = fs::temp_directory_path() / ("we-material-cook-" +
			std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
		TemporaryProject() { Require(fs::create_directory(Root), "Cannot create test project"); }
		~TemporaryProject() { std::error_code ec; fs::remove_all(Root, ec); }
	};

	void PrepareFixture(const fs::path& assets)
	{
		// Only create a new isolated overlay. The package smoke test copies the
		// overlay into its private template clone, never into the real template.
		Require(!fs::exists(assets) && fs::create_directories(assets), "Fixture output must not exist");
		const auto source = fs::absolute("templates/project-example/assets");
		WorldContext context;
		Level::LevelPackage original;
		std::string error;
		Require(original.Load(source / "scenes/GameUiShowcase.wlevel", &error), error);
		auto scene = original.Instantiate(context);
		Require(bool(scene), "Cannot load GameUiShowcase");
		const auto targetId = 985000000000000007ull; // GameUiShowcase's textured target cube.
		Entity cube = scene->GetEntityByUUID(targetId);
		Require(cube && cube.HasComponent<MeshRendererComponent>(), "Showcase target changed");
		Entity parent = Entity::CreateEntity(scene.get(), "Material Package Root");
		parent.AddComponent<TransformComponent>();
		Require(Hierarchy::SetParent(scene->GetRegistry(), cube, parent), "Cannot parent showcase target");
		fs::create_directories((assets / Prefab).parent_path());
		Require(Gameplay::SaveFromScene(*scene, parent, assets / Prefab, &error), error);
		Entity::DestroyEntity(scene.get(), cube);
		Entity::DestroyEntity(scene.get(), parent);
		const auto placed = Gameplay::InstantiateFromFile(assets / Prefab, *scene);
		Require(placed.IsValid() && placed.EntityCount == 2, "Prefab lost its target cube");
		std::vector<entt::entity> subtree;
		Gameplay::FlattenInstanceSubtree(scene->GetRegistry(), placed.Root, subtree);
		Require(subtree.size() == 2, "Invalid template subtree");
		scene->AddPrefabInstance(Prefab, placed.Root);
		TextureAssetFile texture;
		Require(LoadTextureAssetFile(source / "textures/quadrants.wtex", texture, error), error);
		texture.Settings.Identity = GenerateAssetId();
		Require(SaveTextureAssetFile(assets / LocalTexture, texture, error), error);
		MaterialDocument child;
		child.Identity = GenerateAssetId();
		child.ParentPath = BaseMaterial;
		fs::create_directories((assets / ChildMaterial).parent_path());
		{
			std::ofstream out(assets / ChildMaterial, std::ios::binary);
			out << MaterialIO::SerializeDocument(child);
			out.close();
			Require(bool(out), "Cannot write child material");
		}
		MaterialSlotOverride slot;
		slot.MaterialPath = ChildMaterial;
		slot.MaterialId = child.Identity;
		slot.Patch.Params.push_back({"albedoMap", LocalTexture});
		slot.Patch.ParamBindings.emplace("albedoMap", MaterialParamBinding{Shader, ParamType::Texture2D});
		Require(SetMaterialSlots(Entity(scene.get(), subtree[1]), {slot}), "Cannot author local texture override");
		scene->GetWorldSettings().LevelScript.clear();
		Level::LevelPackage package;
		package.SetId("MaterialPackage");
		package.SetEntryPath(assets / Entry);
		package.GetDataLayers() = original.GetDataLayers();
		package.CaptureFromScene(*scene, "MaterialPackage", original.GetGridCellSize());
		Require(package.GetEntityCount() == original.GetEntityCount(), "Expected a sparse prefab placement");
		Require(package.Save(assets / Entry, &error), error);
		Level::LevelPackage reload;
		Require(reload.Load(assets / Entry, &error), error);
		bool found = false;
		for (size_t i = 0; i < reload.GetEntityCount(); ++i)
		{
			const auto& descriptor = reload.GetEntity(i);
			Gameplay::PendingPrefabInstanceRecord record;
			if (!SceneSerializer::ReadPrefabBlock(descriptor.DocumentYaml, &record)) continue;
			const auto file = reload.ContentDir() / "entities" / (std::to_string(descriptor.EntityUUID) + ".entity");
			std::vector<std::string> refs;
			Require(ReadMaterialDependencies(file, refs, error), error);
			for (const auto* ref : {Prefab, ChildMaterial, LocalTexture})
				Require(std::find(refs.begin(), refs.end(), ref) != refs.end(), std::string("Missing sparse edge: ") + ref);
			found = true;
		}
		Require(found, "No sparse material instance in saved level");
	}

	uint64_t CheckPlacement(Scene& scene)
	{
		Require(scene.PrefabInstances().size() == 1, "Expected exactly one template instance");
		const auto& instance = scene.PrefabInstances().front();
		Require(instance.PrefabPath == Prefab && instance.EntityMapping.size() == 2, "Lost prefab instance IDs");
		std::vector<entt::entity> subtree;
		Gameplay::FlattenInstanceSubtree(scene.GetRegistry(), instance.Root, subtree);
		Require(subtree.size() == 2, "Sparse prefab child was not restored");
		Entity cube(&scene, subtree[1]);
		Require(cube.HasComponent<MeshRendererComponent>(), "Template mesh renderer missing");
		const auto* slot = FindMaterialSlot(cube, false, 0, -1, {}, {});
		Require(slot && slot->MaterialPath == ChildMaterial && slot->MaterialId.IsValid(), "Child replacement not bound");
		Require(slot->Patch.Params.size() == 1 && slot->Patch.Params.front().Name == "albedoMap" &&
			slot->Patch.Params.front().Value == LocalTexture && slot->ParamTypes.at("albedoMap") == ParamType::Texture2D &&
			slot->Patch.ParamBindings.at("albedoMap").ShaderPath == Shader, "Lost typed child texture override");
		return static_cast<uint64_t>(cube.GetComponent<UUIDComponent>().ID);
	}

	void VerifyPackage(const fs::path& boot, const fs::path& package)
	{
		Require(!fs::exists(boot / Prefab) && !fs::exists(boot / ChildMaterial), "Loose files hide missing package data");
		Paths::SetAssetRootOverride(boot);
		WorldContext context;
		std::error_code ec;
		auto provider = Vfs::PackageProvider::Open(package, ec);
		Require(provider && context.Vfs().Mount("material-cook", provider, 10), "Cannot mount test package");
		const auto read = [&](const std::string& path)
		{
			std::vector<uint8_t> bytes;
			Vfs::StatInfo stat;
			Require(context.Vfs().Resolve(path, stat, ec) && stat.source == Vfs::Source::Package &&
				context.Vfs().Read(path, bytes, ec) && !bytes.empty(), "Missing package input: " + path);
			return bytes;
		};
		std::string error;
		MaterialDocument child;
		const auto bytes = read(ChildMaterial);
		Require(MaterialIO::ParseDocument(std::string(bytes.begin(), bytes.end()), child, &error).Success &&
			child.ParentPath == BaseMaterial && child.Identity.IsValid(), "Invalid packaged child material");
		Level::LevelPackage level;
		Require(level.Load(boot / Entry, &error), error);
		auto ordinary = level.Instantiate(context);
		Require(bool(ordinary), "Boot-file instantiation failed");
		const auto childId = CheckPlacement(*ordinary);
		Level::ChunkIndex index;
		const auto indexBytes = read(std::string(Chunks) + Level::ChunkIndex::FileName);
		Require(Level::ChunkIndex::Parse(std::string(indexBytes.begin(), indexBytes.end()), &index, &error), error);
		Scene streamed(context);
		std::vector<std::unique_ptr<Level::StreamableChunk>> chunks;
		for (const auto& item : index.Entries())
		{
			auto chunk = std::make_unique<Level::StreamableChunk>();
			Require(chunk->LoadFromMemory(read(Chunks + item.File), item.File, &error), error);
			chunks.push_back(std::move(chunk));
		}
		for (int round = 0; round < 2; ++round)
		{
			for (auto& chunk : chunks)
			{
				chunk->OnActivate(streamed);
				Require(chunk->GetState() == Level::ChunkState::Active, "Chunk activation failed");
			}
			Require(CheckPlacement(streamed) == childId, "Chunk changed the prefab child UUID");
			for (auto& chunk : chunks) chunk->OnDeactivate(streamed);
			Require(streamed.PrefabInstances().empty() && streamed.GetRegistry().view<UUIDComponent>().size() == 0,
				"Chunk left template descendants or stale prefab state behind");
		}
		std::printf("Package-only prefab child %llu: boot + two activation cycles passed\n",
			static_cast<unsigned long long>(childId));
	}

	void CheckChunkRoundTrip()
	{
		TemporaryProject project;
		const auto assets = project.Root / "assets";
		const auto boot = project.Root / "boot";
		const auto pak = project.Root / "fixture.wpak";
		PrepareFixture(assets);
		Level::LevelPackage level;
		std::string error;
		Require(level.Load(assets / Entry, &error), error);
		const auto cooked = Level::LevelCooker::CookPackage(level, assets / Chunks);
		Require(cooked.Success && cooked.ChunksCooked, cooked.ErrorMessage);
		std::error_code ec;
		Require(Vfs::PackageProvider::BuildFromDirectory(assets, pak, ec), ec.message());
		fs::create_directories(boot / "scenes");
		fs::create_directories(boot / "levels/MaterialPackage");
		fs::copy_file(assets / Entry, boot / Entry);
		fs::copy(assets / "levels/MaterialPackage/entities", boot / "levels/MaterialPackage/entities",
			fs::copy_options::recursive);
		fs::rename(assets, project.Root / "offline");
		VerifyPackage(boot, pak);
	}

	void CheckMaterialCook()
	{
		TemporaryProject project;
		const auto source = fs::absolute("templates/project-example/assets");
		const auto content = project.Root / "assets";
		const auto output = project.Root / "cache";
		const std::string material = "materials/examples/ShowcaseMaterial.wmat";
		const std::string shader = "shaders/examples/ShowcaseMaterial.slang";
		const std::string texture = "textures/flat_normal.wtex";
		const std::string unrelated = "textures/Icon.wtex";
		for (const auto& path : { material, shader, texture, unrelated })
		{
			fs::create_directories((content / path).parent_path());
			fs::copy_file(source / path, content / path);
		}
		std::vector<std::string> refs;
		std::string error;
		Require(ReadMaterialDependencies(content / material, refs, error), error);
		Require(std::find(refs.begin(), refs.end(), shader) != refs.end(), "Missing material shader");
		Require(std::find(refs.begin(), refs.end(), unrelated) != refs.end(), "Missing parameter texture");
		Require(ReadMaterialDependencies(content / shader, refs, error), error);
		Require(std::find(refs.begin(), refs.end(), texture) != refs.end(), "Missing declaration texture");
		ProjectManifest manifest;
		manifest.ContentRoot = "assets";
		CookPipeline pipeline(DefaultImporters());
		CookSummary summary;
		const auto cook = [&]()
		{
			return pipeline.Cook(manifest, project.Root / "project.we.yaml", output, false, &summary);
		};
		const auto first = cook();
		for (const auto& entry : first) Require(!entry.Failed, entry.Path + ": " + entry.Error);
		Require(summary.Changed == 4, "Initial import did not emit all four template assets");
		cook();
		Require(summary.Skipped == 4 && !summary.Failed, "Unchanged inputs missed the cache");
		fs::remove(output / "cooked" / shader);
		cook();
		Require(summary.Changed == 1 && fs::is_regular_file(output / "cooked" / shader), "Missing shader was not restored");
		fs::copy_file(source / "textures/quadrants.wtex", content / texture, fs::copy_options::overwrite_existing);
		const auto changed = cook();
		for (const auto& entry : changed)
			Require(!entry.Failed && entry.Changed == (entry.Path != unrelated), "Wrong dependency invalidation: " + entry.Path);
		Require(summary.Changed == 3 && summary.Skipped == 1, "Expected texture, shader and material invalidation");
		fs::remove(content / texture);
		const auto missing = cook();
		Require(std::any_of(missing.begin(), missing.end(), [&](const auto& entry) {
			return entry.Path == material && entry.Failed && entry.Error.find(texture) != std::string::npos;
		}), "A stale artifact masked a deleted declaration texture");
	}
}

int main(int argc, char** argv)
{
	World::Log::Init();
	try
	{
		if (argc == 3 && std::string(argv[1]) == "--prepare")
		{
			PrepareFixture(fs::absolute(argv[2]));
			return 0;
		}
		if (argc == 4 && std::string(argv[1]) == "--verify")
		{
			VerifyPackage(fs::absolute(argv[2]), fs::absolute(argv[3]));
			return 0;
		}
		Require(argc == 1, "Expected --prepare <new-overlay> or --verify <boot-assets> <wpak>");
		CheckMaterialCook();
		CheckChunkRoundTrip();
		return 0;
	}
	catch (const std::exception& error)
	{
		std::fprintf(stderr, "World.MaterialCook failed: %s\n", error.what());
		return 1;
	}
}
