#if defined(_WIN32) && defined(_DEBUG)
#include <crtdbg.h>
#endif
#include "World/Renderer/MeshLOD.h"
#include "World/Renderer/MeshLODGenerator.h"
#include "World/Asset/AsyncLoader.h"
#include "World/Asset/ScenePrefetch.h"
#include "World/Level/Authoring/LevelPackage.h"
#include "World/Renderer/Mesh.h"
#include <atomic>
#include "World/Scene/SceneOctree.h"
#include "World/Scene/Components.h"
#include "World/Scene/Scene.h"
#include "World/Scene/Entity.h"
#include "World/Core/WorldContext.h"
#include "World/Renderer/FrustumCull.h"

#include <glm/gtc/matrix_transform.hpp>
#include <cstdlib>
#include <filesystem>
#include <iostream>

using namespace World;

// Loading the level, starting instantiation and checking the cache must also
// execute when NDEBUG is set. Report failures to CTest without a CRT dialog.
#define CHECK(condition) do { if (!(condition)) { \
	std::cerr << "[MeshLODTests] FAILED at line " << __LINE__ << ": " #condition << std::endl; \
	std::exit(EXIT_FAILURE); \
} } while (false)

static void TestMeshLODEvaluationAndHysteresis()
{
	const float lod1Dist = 30.0f;
	const float lod2Dist = 80.0f;
	const float cullDist = 180.0f;
	const float h = 2.0f;

	uint8_t lod = MeshLODEvaluator::EvaluateLOD(10.0f, lod1Dist, lod2Dist, cullDist, 0, h);
	CHECK(lod == 0);

	lod = MeshLODEvaluator::EvaluateLOD(31.0f, lod1Dist, lod2Dist, cullDist, 0, h);
	CHECK(lod == 0);

	lod = MeshLODEvaluator::EvaluateLOD(33.0f, lod1Dist, lod2Dist, cullDist, 0, h);
	CHECK(lod == 1);

	lod = MeshLODEvaluator::EvaluateLOD(29.0f, lod1Dist, lod2Dist, cullDist, 1, h);
	CHECK(lod == 1);

	lod = MeshLODEvaluator::EvaluateLOD(25.0f, lod1Dist, lod2Dist, cullDist, 1, h);
	CHECK(lod == 0);

	lod = MeshLODEvaluator::EvaluateLOD(90.0f, lod1Dist, lod2Dist, cullDist, 1, h);
	CHECK(lod == 2);

	lod = MeshLODEvaluator::EvaluateLOD(200.0f, lod1Dist, lod2Dist, cullDist, 2, h);
	CHECK(lod == MeshLODEvaluator::kCulled);

	std::cout << "[PASS] TestMeshLODEvaluationAndHysteresis\n";
}

static void TestSceneOctreeBuildAndQuery()
{
	SceneOctree octree;

	std::vector<OctreeElement> elements;
	for (int z = -2; z <= 2; ++z)
	{
		for (int y = -2; y <= 2; ++y)
		{
			for (int x = -2; x <= 2; ++x)
			{
				OctreeElement elem;
				elem.EntityId = static_cast<uint32_t>(elements.size() + 1);
				glm::vec3 pos(x * 30.0f, y * 30.0f, z * 30.0f);
				elem.BoundsMin = pos - glm::vec3(2.0f);
				elem.BoundsMax = pos + glm::vec3(2.0f);
				elements.push_back(elem);
			}
		}
	}

	octree.Build(elements, glm::vec3(0.0f), 150.0f, 4, 8);
	CHECK(octree.GetTotalElementCount() == elements.size());
	CHECK(octree.GetTotalNodeCount() > 1);

	std::vector<uint32_t> rayHits;
	octree.QueryRay(glm::vec3(-100.0f, 0.0f, 0.0f), glm::vec3(1.0f, 0.0f, 0.0f), 200.0f, rayHits);
	CHECK(!rayHits.empty());
	CHECK(rayHits.size() < elements.size());

	std::vector<uint32_t> sphereHits;
	octree.QuerySphere(glm::vec3(0.0f), 20.0f, sphereHits);
	CHECK(!sphereHits.empty());
	CHECK(sphereHits.size() < elements.size());

	std::cout << "[PASS] TestSceneOctreeBuildAndQuery (Nodes: "
		<< octree.GetTotalNodeCount() << ", Elements: " << octree.GetTotalElementCount() << ")\n";
}

static void TestMeshLODComponentLayout()
{
	MeshLODComponent comp;
	CHECK(sizeof(comp) == 64);
	CHECK(comp.LOD1Distance == 15.0f);
	CHECK(comp.LOD2Distance == 30.0f);
	CHECK(comp.LOD3Distance == 50.0f);
	CHECK(comp.LOD4Distance == 75.0f);
	CHECK(comp.LOD5Distance == 105.0f);
	CHECK(comp.LOD6Distance == 140.0f);
	CHECK(comp.LOD7Distance == 180.0f);
	CHECK(comp.CullDistance == 240.0f);
	CHECK(comp.Hysteresis == 2.0f);
	CHECK(comp.LODBias == 1.0f);
	CHECK(comp.ForcedLOD == -1);
	CHECK(comp.MaxLODLevel == 7);
	CHECK(comp.CurrentLOD == 0);
	CHECK(comp.EnableCrossFade == 1);

	const float dists[7] = { 10.0f, 20.0f, 30.0f, 40.0f, 50.0f, 60.0f, 70.0f };
	uint8_t dLOD = MeshLODEvaluator::EvaluateDynamicLOD(5.0f, dists, 7, 100.0f, 0, 1.0f);
	CHECK(dLOD == 0);
	dLOD = MeshLODEvaluator::EvaluateDynamicLOD(25.0f, dists, 7, 100.0f, 0, 1.0f);
	CHECK(dLOD == 2);
	dLOD = MeshLODEvaluator::EvaluateDynamicLOD(75.0f, dists, 7, 100.0f, 0, 1.0f);
	CHECK(dLOD == 7);
	dLOD = MeshLODEvaluator::EvaluateDynamicLOD(120.0f, dists, 7, 100.0f, 7, 1.0f);
	CHECK(dLOD == MeshLODEvaluator::kCulled);

	std::cout << "[PASS] TestMeshLODComponentLayout & Dynamic 8 Levels\n";
}

static void TestMeshLODManager()
{
	MeshLODManager& mgr = MeshLODManager::Get();
	mgr.ResetStats();
	mgr.SetForcedLOD(-1);
	mgr.SetGlobalDistanceScale(1.0f);
	mgr.SetLODColorationEnabled(false);

	CHECK(mgr.GetForcedLOD() == -1);
	CHECK(mgr.GetGlobalDistanceScale() == 1.0f);
	CHECK(!mgr.IsLODColorationEnabled());

	MeshLODComponent comp;
	comp.LOD1Distance = 30.0f;
	comp.LOD2Distance = 80.0f;
	comp.CullDistance = 180.0f;
	comp.Hysteresis = 2.0f;
	comp.MaxLODLevel = 2;

	// 1. Evaluate with component hysteresis
	uint8_t lod = mgr.EvaluateLOD(10.0f, comp, 0);
	CHECK(lod == 0);
	lod = mgr.EvaluateLOD(35.0f, comp, 0);
	CHECK(lod == 1);
	lod = mgr.EvaluateLOD(90.0f, comp, 1);
	CHECK(lod == 2);
	lod = mgr.EvaluateLOD(200.0f, comp, 2);
	CHECK(lod == MeshLODEvaluator::kCulled);

	// 2. 5% default hysteresis when comp.Hysteresis <= 0.0f
	comp.Hysteresis = 0.0f; // triggers 5% default
	// At 30m, 5% is 1.5m, so 30+1.5=31.5m threshold
	lod = mgr.EvaluateLOD(31.0f, comp, 0);
	CHECK(lod == 0); // within 5% band
	lod = mgr.EvaluateLOD(32.0f, comp, 0);
	CHECK(lod == 1); // exceeded 5% band

	// 3. Global distance scale
	comp.Hysteresis = 2.0f;
	mgr.SetGlobalDistanceScale(2.0f);
	CHECK(mgr.GetGlobalDistanceScale() == 2.0f);
	// 16m * 2.0 = 32m > 30+2=32m -> switch to LOD1
	lod = mgr.EvaluateLOD(17.0f, comp, 0);
	CHECK(lod == 1);
	mgr.SetGlobalDistanceScale(1.0f);

	// 4. Forced LOD override
	mgr.SetForcedLOD(2);
	CHECK(mgr.GetForcedLOD() == 2);
	CHECK(mgr.EvaluateLOD(5.0f, comp, 0) == 2);
	mgr.SetForcedLOD(0);
	CHECK(mgr.EvaluateLOD(500.0f, comp, 0) == 0);
	mgr.SetForcedLOD(-1); // restore Auto

	// 5. Statistics recording & reset
	mgr.ResetStats();
	CHECK(mgr.GetStats().TotalLODEntities == 0);
	mgr.RecordLODResult(0);
	mgr.RecordLODResult(1);
	mgr.RecordLODResult(2);
	mgr.RecordLODResult(MeshLODEvaluator::kCulled);

	const auto& stats = mgr.GetStats();
	CHECK(stats.TotalLODEntities == 4);
	CHECK(stats.LOD0Count == 1);
	CHECK(stats.LOD1Count == 1);
	CHECK(stats.LOD2Count == 1);
	CHECK(stats.CulledCount == 1);

	mgr.ResetStats();
	CHECK(mgr.GetStats().TotalLODEntities == 0);

	// 6. LOD coloration & colors
	mgr.SetLODColorationEnabled(true);
	CHECK(mgr.IsLODColorationEnabled());

	const glm::vec4 col0 = mgr.GetLODColor(0);
	const glm::vec4 col1 = mgr.GetLODColor(1);
	const glm::vec4 col2 = mgr.GetLODColor(2);
	const glm::vec4 colCulled = mgr.GetLODColor(MeshLODEvaluator::kCulled);

	CHECK(col0 == glm::vec4(0.2f, 0.9f, 0.2f, 1.0f));
	CHECK(col1 == glm::vec4(0.95f, 0.85f, 0.1f, 1.0f));
	CHECK(col2 == glm::vec4(0.95f, 0.45f, 0.1f, 1.0f));
	CHECK(colCulled == glm::vec4(0.8f, 0.15f, 0.15f, 1.0f));

	mgr.SetLODColorationEnabled(false);
	CHECK(!mgr.IsLODColorationEnabled());

	std::cout << "[PASS] TestMeshLODManager\n";
}

static void TestSceneOctreeExtensions()
{
	SceneOctree octree;

	std::vector<OctreeElement> elements;
	for (uint32_t i = 1; i <= 16; ++i)
	{
		OctreeElement elem;
		elem.EntityId = i;
		glm::vec3 pos(i * 10.0f, 0.0f, 0.0f);
		elem.BoundsMin = pos - glm::vec3(2.0f);
		elem.BoundsMax = pos + glm::vec3(2.0f);
		elements.push_back(elem);
	}

	octree.Build(elements, glm::vec3(85.0f, 0.0f, 0.0f), 100.0f, 4, 4);
	CHECK(octree.GetTotalElementCount() == 16);

	// 1. ForEachNode
	size_t nodeCount = 0;
	octree.ForEachNode([&](const SceneOctree::Node& node)
	{
		++nodeCount;
		CHECK(node.HalfSize > 0.0f);
	});
	CHECK(nodeCount == octree.GetTotalNodeCount());

	// 2. GetDebugBoxes
	std::vector<std::pair<glm::vec3, glm::vec3>> debugBoxes;
	octree.GetDebugBoxes(debugBoxes);
	CHECK(!debugBoxes.empty());
	for (const auto& box : debugBoxes)
	{
		CHECK(box.first.x <= box.second.x);
		CHECK(box.first.y <= box.second.y);
		CHECK(box.first.z <= box.second.z);
	}

	// 3. Remove
	bool removed = octree.Remove(5);
	CHECK(removed);
	CHECK(octree.GetTotalElementCount() == 15);

	// Removing already removed entity returns false
	CHECK(!octree.Remove(5));
	CHECK(octree.GetTotalElementCount() == 15);

	// Verify entity 5 is no longer hit by sphere query
	std::vector<uint32_t> sphereHits;
	octree.QuerySphere(glm::vec3(50.0f, 0.0f, 0.0f), 3.0f, sphereHits);
	for (uint32_t id : sphereHits)
	{
		CHECK(id != 5);
	}

	// 4. Update
	OctreeElement updatedElem;
	updatedElem.EntityId = 10;
	updatedElem.BoundsMin = glm::vec3(70.0f, 10.0f, 10.0f);
	updatedElem.BoundsMax = glm::vec3(74.0f, 14.0f, 14.0f);
	octree.Update(updatedElem);
	CHECK(octree.GetTotalElementCount() == 15); // replace, count stays 15

	sphereHits.clear();
	octree.QuerySphere(glm::vec3(72.0f, 12.0f, 12.0f), 5.0f, sphereHits);
	CHECK(!sphereHits.empty());
	CHECK(sphereHits[0] == 10);

	std::cout << "[PASS] TestSceneOctreeExtensions\n";
}

static void TestSceneOctreeIntegration()
{
	
	WorldContext context;
	Scene scene(context);

	CHECK(scene.GetOctree().GetTotalElementCount() == 0);
	scene.BuildOctree();
	CHECK(scene.GetOctree().GetTotalElementCount() == 0);

	Entity e1 = Entity::CreateEntity(&scene, "BoxActor");
	auto& tc = e1.AddComponent<TransformComponent>();
	tc.Location = glm::vec3(15.0f, 0.0f, 0.0f);
	auto& box = e1.AddComponent<BoxCollider3DComponent>();
	box.HalfExtents = glm::vec3(2.0f);

	scene.BuildOctree();
	CHECK(scene.GetOctree().GetTotalElementCount() == 1);

	// Frustum query containing entity 1
	glm::mat4 view = glm::lookAt(glm::vec3(15.0f, 0.0f, 50.0f), glm::vec3(15.0f, 0.0f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f));
	glm::mat4 proj = glm::perspective(glm::radians(60.0f), 16.0f / 9.0f, 0.1f, 1000.0f);
	FrustumPlanes frustum = ExtractFrustumPlanes(proj * view);

	std::vector<uint32_t> visible;
	scene.GetOctree().QueryFrustum(frustum, visible);
	CHECK(visible.size() == 1);
	CHECK(visible[0] == static_cast<uint32_t>(e1));

	// Frustum query pointing away (in opposite direction)
	glm::mat4 viewAway = glm::lookAt(glm::vec3(-100.0f, 0.0f, 0.0f), glm::vec3(-200.0f, 0.0f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f));
	FrustumPlanes frustumAway = ExtractFrustumPlanes(proj * viewAway);
	visible.clear();
	scene.GetOctree().QueryFrustum(frustumAway, visible);
	CHECK(visible.empty());

	std::cout << "[PASS] TestSceneOctreeIntegration\n";
}

int main()
{
#if defined(_WIN32) && defined(_DEBUG)
	_CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_FILE);
	_CrtSetReportFile(_CRT_ASSERT, _CRTDBG_FILE_STDERR);
	_CrtSetReportMode(_CRT_ERROR, _CRTDBG_MODE_FILE);
	_CrtSetReportFile(_CRT_ERROR, _CRTDBG_FILE_STDERR);
#endif
	std::cout << "Starting World.MeshLOD tests...\n";
	TestMeshLODEvaluationAndHysteresis();
	TestSceneOctreeBuildAndQuery();
	TestMeshLODComponentLayout();
	TestMeshLODManager();
	TestSceneOctreeExtensions();
	TestSceneOctreeIntegration();

	{
		const std::filesystem::path tmpLodDir = "build/tmp/meshlod-test";
		std::error_code ec;
		std::filesystem::remove_all(tmpLodDir, ec);
		std::filesystem::create_directories(tmpLodDir, ec);

		const std::filesystem::path sphereCopy = tmpLodDir / "sphere.wmodel";
		std::filesystem::copy_file("Engine/content/models/primitives/sphere.wmodel", sphereCopy,
			std::filesystem::copy_options::overwrite_existing, ec);
		std::vector<LODLevelConfig> configs = {
			{ 1, 0.70f, 15.0f },
			{ 2, 0.45f, 30.0f },
			{ 3, 0.28f, 50.0f },
			{ 4, 0.16f, 75.0f },
			{ 5, 0.09f, 105.0f },
			{ 6, 0.05f, 140.0f },
			{ 7, 0.025f, 180.0f }
		};
		std::vector<GeneratedLODAsset> generated;
		std::string err;
		bool ok = MeshLODGenerator::GenerateAndSaveLODFiles(sphereCopy.generic_string(), configs, generated, &err);
		CHECK(ok);
		CHECK(generated.size() == 7);
		for (size_t i = 1; i < generated.size(); ++i)
		{
			CHECK(generated[i].TriangleCount <= generated[i - 1].TriangleCount);
		}
		std::cout << "[PASS] TestGenerate8LevelLODAssets (Sphere LOD1..LOD7 generated and verified)\n";
	}

	{
		const std::filesystem::path tmpLodDir = "build/tmp/meshlod-test";
		std::error_code ec;
		const std::filesystem::path mannequinCopy = tmpLodDir / "mannequin.wmodel";
		std::filesystem::copy_file("Engine/content/models/characters/mannequin.wmodel", mannequinCopy,
			std::filesystem::copy_options::overwrite_existing, ec);
		std::vector<LODLevelConfig> configs = {
			{ 1, 0.60f, 20.0f },
			{ 2, 0.35f, 40.0f },
			{ 3, 0.20f, 65.0f },
			{ 4, 0.12f, 95.0f },
			{ 5, 0.07f, 130.0f }
		};
		std::vector<GeneratedLODAsset> genMannequin;
		std::string err;
		bool okMan = MeshLODGenerator::GenerateAndSaveLODFiles(mannequinCopy.generic_string(), configs, genMannequin, &err);
		CHECK(okMan && !genMannequin.empty());
		for (const auto& lod : genMannequin)
		{
			CHECK(lod.ModelData.VertexLayoutId == Asset::WModelIO::kVertexLayoutSkinned);
			CHECK(lod.ModelData.SkinVertices.size() == lod.ModelData.Vertices.size());
		}

		const std::filesystem::path pebbleCopy = tmpLodDir / "scatter_pebble.wmodel";
		std::filesystem::copy_file("Engine/content/models/foliage/scatter_pebble.wmodel", pebbleCopy,
			std::filesystem::copy_options::overwrite_existing, ec);
		std::vector<GeneratedLODAsset> genPebble;
		MeshLODGenerator::GenerateAndSaveLODFiles(pebbleCopy.generic_string(), configs, genPebble, &err);
	}
	{
		Mesh::ClearWModelCache();
		const std::filesystem::path showcaseLevel = "templates/project-example/assets/scenes/MeshLODShowcase.wlevel";
		CHECK(std::filesystem::is_regular_file(showcaseLevel));
		{
			Level::LevelPackage pkg;
			std::atomic<size_t> done { 0 };
			std::atomic<size_t> total { 0 };
			std::string loadErr;
			CHECK(pkg.LoadWithProgress(showcaseLevel, &done, &total, &loadErr));
			CHECK(total.load() > 0 && done.load() == total.load());

			WorldContext ctx;
			Level::LevelPackage::InstantiateState inst;
			CHECK(pkg.BeginInstantiate(ctx, inst));
			size_t steps = 0;
			while (!pkg.StepInstantiate(inst, 4u, 0.0))
			{
				++steps;
				CHECK(steps <= total.load() + 1);
			}
			CHECK(steps >= 1u);
			CHECK(inst.TargetScene != nullptr);

			const ScenePrefetchResult prefetch = PrefetchSceneAssets(ctx, *inst.TargetScene);
			CHECK(prefetch.Requested > 0u);
			CHECK(!prefetch.MeshPaths.empty());
			AsyncLoader* loader = ctx.Resources().TryGet<AsyncLoader>();
			CHECK(loader != nullptr);
			loader->PumpCompletions();
			CHECK(loader->PendingCount() == 0u);

			// Verify LOD1..LOD5 of mannequin & sphere were prefetched and adopted in memory
			CHECK(Mesh::FindCachedWModel("engine/models/characters/mannequin.wmodel") != nullptr);
			CHECK(Mesh::FindCachedWModel("engine/models/characters/mannequin_LOD1.wmodel") != nullptr);
			CHECK(Mesh::FindCachedWModel("engine/models/characters/mannequin_LOD5.wmodel") != nullptr);
			CHECK(Mesh::FindCachedWModel("engine/models/primitives/sphere_LOD1.wmodel") != nullptr);
			CHECK(Mesh::FindCachedWModel("engine/models/debris_shard_LOD2.wmodel") != nullptr);

			// Negative cache check for missing LOD file
			const std::string missingPath = "engine/models/nonexistent_lod_probe_LOD9.wmodel";
			CHECK(!Mesh::IsWModelMissing(missingPath));
			CHECK(Mesh::LoadWModel(missingPath, &loadErr) == nullptr);
			CHECK(Mesh::IsWModelMissing(missingPath));

			Mesh::ClearWModelCache();
			CHECK(!Mesh::IsWModelMissing(missingPath));
			std::cout << "[PASS] TestMeshLODShowcasePrefetchAndMissingCache (steps=" << steps
				<< ", prefetched=" << prefetch.Requested << ")\n";
		}
	}

	std::cout << "All World.MeshLOD tests passed successfully!\n";
	return 0;
}


