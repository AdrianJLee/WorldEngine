#include "World/Core/WorldContext.h"
#include "World/NavMesh/NavMesh.h"
#include "World/Scene/SceneOcclusion.h"
#include "World/Renderer/Renderer2D.h"
#include "World/Terrain/Terrain.h"
#include "World/Scene/Scene.h"
#include "World/Scene/Components.h"
#include "World/Level/Authoring/LevelPackage.h"

#include <glm/gtc/matrix_transform.hpp>

#include <array>
#include <cassert>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <vector>

using namespace World;

static void TestNavMeshPolygonBuildingAndAdjacency()
{
	NavMesh nav;

	// (0,0)---(10,0)---(20,0)
	//   |        |        |
	// (0,10)--(10,10)--(20,10)
	//   |        |        |
	// (0,20)--(10,20)--(20,20)

	uint32_t v[3][3];
	for (int z = 0; z < 3; ++z)
		for (int x = 0; x < 3; ++x)
			v[z][x] = nav.AddVertex(glm::vec3(x * 10.0f, 0.0f, z * 10.0f));

	uint32_t p0 = nav.AddPolygon({ v[0][0], v[0][1], v[1][1], v[1][0] });
	uint32_t p1 = nav.AddPolygon({ v[0][1], v[0][2], v[1][2], v[1][1] });
	uint32_t p2 = nav.AddPolygon({ v[1][0], v[1][1], v[2][1], v[2][0] });
	uint32_t p3 = nav.AddPolygon({ v[1][1], v[1][2], v[2][2], v[2][1] });

	nav.BuildAdjacency();

	assert(nav.GetPolygonCount() == 4);
	const auto& poly0 = nav.GetPolygon(p0);
	bool foundP1 = false, foundP2 = false;
	for (int32_t n : poly0.Neighbors)
	{
		if (n == static_cast<int32_t>(p1)) foundP1 = true;
		if (n == static_cast<int32_t>(p2)) foundP2 = true;
	}
	assert(foundP1);
	assert(foundP2);

	std::cout << "[PASS] TestNavMeshPolygonBuildingAndAdjacency\n";
}

static void TestNavMeshSamplePosition()
{
	NavMesh nav;
	uint32_t v0 = nav.AddVertex(glm::vec3(0.0f, 0.0f, 0.0f));
	uint32_t v1 = nav.AddVertex(glm::vec3(10.0f, 0.0f, 0.0f));
	uint32_t v2 = nav.AddVertex(glm::vec3(10.0f, 0.0f, 10.0f));
	uint32_t v3 = nav.AddVertex(glm::vec3(0.0f, 0.0f, 10.0f));
	nav.AddPolygon({ v0, v1, v2, v3 });

	glm::vec3 navPt;
	uint32_t polyIdx = 0;
	bool ok = nav.SamplePosition(glm::vec3(5.0f, 5.0f, 5.0f), 20.0f, navPt, polyIdx);
	assert(ok);
	assert(polyIdx == 0);
	assert(std::abs(navPt.x - 5.0f) < 1e-4f);
	assert(std::abs(navPt.y - 0.0f) < 1e-4f);
	assert(std::abs(navPt.z - 5.0f) < 1e-4f);

	std::cout << "[PASS] TestNavMeshSamplePosition\n";
}

static void TestNavMeshFindPathAndFunnel()
{
	NavMesh nav;
	uint32_t v0 = nav.AddVertex(glm::vec3(0.0f, 0.0f, 0.0f));
	uint32_t v1 = nav.AddVertex(glm::vec3(10.0f, 0.0f, 0.0f));
	uint32_t v2 = nav.AddVertex(glm::vec3(20.0f, 0.0f, 0.0f));
	uint32_t v3 = nav.AddVertex(glm::vec3(30.0f, 0.0f, 0.0f));

	uint32_t v4 = nav.AddVertex(glm::vec3(0.0f, 0.0f, 10.0f));
	uint32_t v5 = nav.AddVertex(glm::vec3(10.0f, 0.0f, 10.0f));
	uint32_t v6 = nav.AddVertex(glm::vec3(20.0f, 0.0f, 10.0f));
	uint32_t v7 = nav.AddVertex(glm::vec3(30.0f, 0.0f, 10.0f));

	nav.AddPolygon({ v0, v1, v5, v4 });
	nav.AddPolygon({ v1, v2, v6, v5 });
	nav.AddPolygon({ v2, v3, v7, v6 });
	nav.BuildAdjacency();

	std::vector<glm::vec3> path;
	bool ok = nav.FindPath(glm::vec3(2.0f, 0.0f, 5.0f), glm::vec3(28.0f, 0.0f, 5.0f), path);
	assert(ok);
	assert(path.size() >= 2);
	assert(path.front().x <= 2.1f);
	assert(path.back().x >= 27.9f);

	std::cout << "[PASS] TestNavMeshFindPathAndFunnel (Waypoints: " << path.size() << ")\n";
}

static void TestNavMeshDynamicObstacleCarving()
{
	NavMesh nav;
	uint32_t v[8];
	v[0] = nav.AddVertex(glm::vec3(0.0f, 0.0f, 0.0f));
	v[1] = nav.AddVertex(glm::vec3(10.0f, 0.0f, 0.0f));
	v[2] = nav.AddVertex(glm::vec3(20.0f, 0.0f, 0.0f));
	v[3] = nav.AddVertex(glm::vec3(30.0f, 0.0f, 0.0f));

	v[4] = nav.AddVertex(glm::vec3(0.0f, 0.0f, 10.0f));
	v[5] = nav.AddVertex(glm::vec3(10.0f, 0.0f, 10.0f));
	v[6] = nav.AddVertex(glm::vec3(20.0f, 0.0f, 10.0f));
	v[7] = nav.AddVertex(glm::vec3(30.0f, 0.0f, 10.0f));

	nav.AddPolygon({ v[0], v[1], v[5], v[4] }); // 0
	nav.AddPolygon({ v[1], v[2], v[6], v[5] });
	nav.AddPolygon({ v[2], v[3], v[7], v[6] }); // 2
	nav.BuildAdjacency();

	nav.ApplyObstacle(glm::vec3(15.0f, 0.0f, 5.0f), glm::vec3(4.0f, 2.0f, 4.0f), true);

	std::vector<glm::vec3> path;
	bool blocked = nav.FindPath(glm::vec3(2.0f, 0.0f, 5.0f), glm::vec3(28.0f, 0.0f, 5.0f), path);
	assert(!blocked);

	nav.ClearObstacles();
	bool restored = nav.FindPath(glm::vec3(2.0f, 0.0f, 5.0f), glm::vec3(28.0f, 0.0f, 5.0f), path);
	assert(restored);

	std::cout << "[PASS] TestNavMeshDynamicObstacleCarving\n";
}

static void TestNavMeshTerrainBaking()
{
	TerrainData terrain(32, 32, 2.0f, 1.0f);
	for (uint32_t z = 0; z < 32; ++z)
	{
		for (uint32_t x = 0; x < 32; ++x)
		{
			if (x > 28 || z > 28)
				terrain.SetHeight(x, z, 50.0f);
			else
				terrain.SetHeight(x, z, 0.0f);
		}
	}

	NavMesh nav;
	nav.BakeFromTerrain(terrain, 45.0f, 4.0f);
	assert(nav.GetPolygonCount() > 0);
	assert(nav.GetVertexCount() > 0);

	std::vector<glm::vec3> path;
	bool ok = nav.FindPath(glm::vec3(4.0f, 0.0f, 4.0f), glm::vec3(20.0f, 0.0f, 20.0f), path);
	assert(ok);

	std::cout << "[PASS] TestNavMeshTerrainBaking (Polygons: " << nav.GetPolygonCount() << ")\n";
}

static void TestNavMeshAgentMovementAndArrival()
{
	NavMesh nav;
	uint32_t v0 = nav.AddVertex(glm::vec3(0.0f, 0.0f, 0.0f));
	uint32_t v1 = nav.AddVertex(glm::vec3(20.0f, 0.0f, 0.0f));
	uint32_t v2 = nav.AddVertex(glm::vec3(20.0f, 0.0f, 20.0f));
	uint32_t v3 = nav.AddVertex(glm::vec3(0.0f, 0.0f, 20.0f));
	nav.AddPolygon({ v0, v1, v2, v3 });
	nav.BuildAdjacency();

	WorldContext context;
	Scene scene(context);
	const entt::entity entity = scene.GetRegistry().create();
	auto& xform = scene.GetRegistry().emplace<TransformComponent>(entity);
	xform.Location = glm::vec3(2.0f, 0.0f, 2.0f);

	auto& agent = scene.GetRegistry().emplace<NavMeshAgentComponent>(entity);
	agent.Destination = glm::vec3(10.0f, 0.0f, 2.0f);
	agent.Speed = 5.0f;                               // 5m/s
	agent.StoppingDistance = 0.2f;

	NavMeshSystem::Update(scene, 1.0f, nav);
	assert(xform.Location.x > 6.0f);
	assert(agent.ReachedDestination == 0);

	NavMeshSystem::Update(scene, 1.0f, nav);
	assert(std::abs(xform.Location.x - 10.0f) <= agent.StoppingDistance + 0.1f);
	assert(agent.ReachedDestination == 1);

	std::cout << "[PASS] TestNavMeshAgentMovementAndArrival\n";
}


static void TestNavMeshGenericTrianglesBaking()
{
	NavMesh nav;
	std::vector<NavMeshTriangle> tris;

	// Ground plane: 2 CCW triangles (0,0) to (10,10) at Y=0
	tris.push_back({ {0.0f, 0.0f, 0.0f}, {10.0f, 0.0f, 10.0f}, {10.0f, 0.0f, 0.0f} });
	tris.push_back({ {0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 10.0f}, {10.0f, 0.0f, 10.0f} });

	// Raised platform: 2 CCW triangles (10,0) to (20,10) at Y=1.0
	tris.push_back({ {10.0f, 1.0f, 0.0f}, {20.0f, 1.0f, 10.0f}, {20.0f, 1.0f, 0.0f} });
	tris.push_back({ {10.0f, 1.0f, 0.0f}, {10.0f, 1.0f, 10.0f}, {20.0f, 1.0f, 10.0f} });

	NavMeshBakeSettings settings;
	settings.VoxelSize = 2.0f;
	settings.StepHeight = 1.2f;
	nav.BakeFromTriangles(tris, settings);

	assert(nav.GetPolygonCount() > 0);
	assert(nav.GetVertexCount() > 0);

	// Test path across height step
	std::vector<glm::vec3> path;
	const bool found = nav.FindPath(glm::vec3(2.0f, 0.0f, 5.0f), glm::vec3(18.0f, 1.0f, 5.0f), path);
	assert(found);
	assert(path.size() >= 2);

	std::cout << "[PASS] TestNavMeshGenericTrianglesBaking\n";
}

static void TestNavMeshAreaCostsAndPathfinding()
{
	NavMesh nav;
	// Two parallel paths:
	// Path A (Direct through Mud, Cost = 3.0)
	// Path B (Detour on Road, Cost = 0.5)
	const uint32_t v0 = nav.AddVertex(glm::vec3(0.0f, 0.0f, 0.0f));
	const uint32_t v1 = nav.AddVertex(glm::vec3(10.0f, 0.0f, 0.0f));
	const uint32_t v2 = nav.AddVertex(glm::vec3(10.0f, 0.0f, 4.0f));
	const uint32_t v3 = nav.AddVertex(glm::vec3(0.0f, 0.0f, 4.0f));
	const uint32_t pMud = nav.AddPolygon({ v0, v1, v2, v3 });

	const uint32_t v4 = nav.AddVertex(glm::vec3(10.0f, 0.0f, 8.0f));
	const uint32_t v5 = nav.AddVertex(glm::vec3(0.0f, 0.0f, 8.0f));
	const uint32_t pRoad = nav.AddPolygon({ v3, v2, v4, v5 });

	nav.BuildAdjacency();

	nav.GetPolygonMut(pMud).AreaType = 2; // Mud
	nav.GetPolygonMut(pMud).Cost = 3.0f;

	nav.GetPolygonMut(pRoad).AreaType = 1; // Road
	nav.GetPolygonMut(pRoad).Cost = 0.5f;

	std::vector<glm::vec3> path;
	const bool ok = nav.FindPath(glm::vec3(1.0f, 0.0f, 2.0f), glm::vec3(9.0f, 0.0f, 6.0f), path);
	assert(ok);
	assert(path.size() >= 2);

	std::cout << "[PASS] TestNavMeshAreaCostsAndPathfinding\n";
}

static void TestNavMeshRaycastLineOfSight()
{
	NavMesh nav;
	const uint32_t v0 = nav.AddVertex(glm::vec3(0.0f, 0.0f, 0.0f));
	const uint32_t v1 = nav.AddVertex(glm::vec3(10.0f, 0.0f, 0.0f));
	const uint32_t v2 = nav.AddVertex(glm::vec3(10.0f, 0.0f, 10.0f));
	const uint32_t v3 = nav.AddVertex(glm::vec3(0.0f, 0.0f, 10.0f));
	const uint32_t p0 = nav.AddPolygon({ v0, v1, v2, v3 });
	(void)p0;
	nav.BuildAdjacency();

	glm::vec3 hitPoint { 0.0f };
	// LoS within polygon bounds
	const bool clear = nav.Raycast(glm::vec3(2.0f, 0.0f, 2.0f), glm::vec3(8.0f, 0.0f, 8.0f), &hitPoint);
	assert(clear);

	// LoS crossing out of polygon bounds
	const bool blocked = nav.Raycast(glm::vec3(5.0f, 0.0f, 5.0f), glm::vec3(25.0f, 0.0f, 5.0f), &hitPoint);
	assert(!blocked);

	std::cout << "[PASS] TestNavMeshRaycastLineOfSight\n";
}

static void TestNavMeshRandomWanderSampling()
{
	NavMesh nav;
	const uint32_t v0 = nav.AddVertex(glm::vec3(0.0f, 0.0f, 0.0f));
	const uint32_t v1 = nav.AddVertex(glm::vec3(20.0f, 0.0f, 0.0f));
	const uint32_t v2 = nav.AddVertex(glm::vec3(20.0f, 0.0f, 20.0f));
	const uint32_t v3 = nav.AddVertex(glm::vec3(0.0f, 0.0f, 20.0f));
	nav.AddPolygon({ v0, v1, v2, v3 });
	nav.BuildAdjacency();

	glm::vec3 sample { 0.0f };
	const bool ok = nav.GetRandomPointAround(glm::vec3(10.0f, 0.0f, 10.0f), 5.0f, sample);
	assert(ok);
	assert(sample.x >= 0.0f && sample.x <= 20.0f);
	assert(sample.z >= 0.0f && sample.z <= 20.0f);

	std::cout << "[PASS] TestNavMeshRandomWanderSampling\n";
}

static void TestNavMeshBakeFromScene()
{
	WorldContext context;
	Scene scene(context);

	const entt::entity ground = scene.GetRegistry().create();
	auto& gt = scene.GetRegistry().emplace<TransformComponent>(ground);
	gt.Location = glm::vec3(10.0f, 0.0f, 10.0f);
	auto& box = scene.GetRegistry().emplace<BoxCollider3DComponent>(ground);
	box.HalfExtents = glm::vec3(10.0f, 0.5f, 10.0f);

	const entt::entity linkEnt = scene.GetRegistry().create();
	auto& lt = scene.GetRegistry().emplace<TransformComponent>(linkEnt);
	lt.Location = glm::vec3(5.0f, 0.5f, 5.0f);
	auto& linkComp = scene.GetRegistry().emplace<NavMeshOffMeshLinkComponent>(linkEnt);
	linkComp.TargetLocation = glm::vec3(15.0f, 0.5f, 15.0f);

	const entt::entity areaEnt = scene.GetRegistry().create();
	auto& at = scene.GetRegistry().emplace<TransformComponent>(areaEnt);
	at.Location = glm::vec3(10.0f, 0.5f, 10.0f);
	auto& areaComp = scene.GetRegistry().emplace<NavMeshAreaModifierComponent>(areaEnt);
	areaComp.Extents = glm::vec3(2.0f, 1.0f, 2.0f);
	areaComp.AreaType = 1;
	areaComp.CostMultiplier = 0.5f;

	NavMesh nav;
	NavMeshBakeSettings settings;
	settings.VoxelSize = 2.0f;
	settings.IncludeColliders = true;
	nav.BakeFromScene(scene, settings);

	assert(nav.GetPolygonCount() > 0);
	assert(nav.GetVertexCount() > 0);
	assert(nav.GetOffMeshLinks().size() == 1);
	assert(nav.GetAreaModifiers().size() == 1);

	std::vector<glm::vec3> path;
	const bool found = nav.FindPath(glm::vec3(2.0f, 0.5f, 2.0f), glm::vec3(18.0f, 0.5f, 18.0f), path);
	assert(found);
	assert(path.size() >= 2);

	std::cout << "[PASS] TestNavMeshBakeFromScene\n";
}

static void TestNavMeshAsyncBaking()
{
	WorldContext context;
	Scene scene(context);

	const entt::entity ground = scene.GetRegistry().create();
	auto& gt = scene.GetRegistry().emplace<TransformComponent>(ground);
	gt.Location = glm::vec3(10.0f, 0.0f, 10.0f);
	auto& box = scene.GetRegistry().emplace<BoxCollider3DComponent>(ground);
	box.HalfExtents = glm::vec3(10.0f, 0.5f, 10.0f);

	NavMeshBakeSettings settings;
	settings.VoxelSize = 2.0f;
	settings.IncludeColliders = true;

	auto fut = NavMesh::BakeSceneAsync(scene, settings);
	assert(fut.valid());
	fut.wait();
	auto nav = fut.get();
	assert(nav != nullptr);
	assert(nav->GetPolygonCount() > 0);

	std::cout << "[PASS] TestNavMeshAsyncBaking\n";
}

static void TestNavMeshMacroTilesLOD()
{
	NavMesh nav;

	nav.BuildMacroTiles(20.0f);
	assert(nav.GetMacroTiles().empty());

	const uint32_t v0 = nav.AddVertex(glm::vec3(0.0f, 2.0f, 0.0f));
	const uint32_t v1 = nav.AddVertex(glm::vec3(10.0f, 2.0f, 0.0f));
	const uint32_t v2 = nav.AddVertex(glm::vec3(10.0f, 2.0f, 10.0f));
	const uint32_t v3 = nav.AddVertex(glm::vec3(0.0f, 2.0f, 10.0f));

	const uint32_t v4 = nav.AddVertex(glm::vec3(10.0f, 2.0f, 0.0f));
	const uint32_t v5 = nav.AddVertex(glm::vec3(18.0f, 2.0f, 0.0f));
	const uint32_t v6 = nav.AddVertex(glm::vec3(18.0f, 2.0f, 10.0f));
	const uint32_t v7 = nav.AddVertex(glm::vec3(10.0f, 2.0f, 10.0f));

	nav.AddPolygon({ v0, v1, v2, v3 });
	nav.AddPolygon({ v4, v5, v6, v7 });

	const uint32_t v8 = nav.AddVertex(glm::vec3(22.0f, 5.0f, 2.0f));
	const uint32_t v9 = nav.AddVertex(glm::vec3(38.0f, 5.0f, 2.0f));
	const uint32_t v10 = nav.AddVertex(glm::vec3(38.0f, 5.0f, 18.0f));
	const uint32_t v11 = nav.AddVertex(glm::vec3(22.0f, 5.0f, 18.0f));

	const uint32_t p2 = nav.AddPolygon({ v8, v9, v10, v11 });
	nav.GetPolygonMut(p2).AreaType = 1; // Road

	nav.BuildMacroTiles(20.0f);
	const auto& macroTiles = nav.GetMacroTiles();
	assert(macroTiles.size() == 2);

	const auto& tile0 = macroTiles[0];
	assert(tile0.PolyCount == 2);
	assert(tile0.DominantAreaType == 0);
	assert(!tile0.Blocked);
	assert(std::abs(tile0.MinY - 2.0f) < 1e-4f);
	assert(std::abs(tile0.MaxY - 2.0f) < 1e-4f);
	assert(std::abs(tile0.Center.x - 10.0f) < 1e-4f);
	assert(std::abs(tile0.Center.y - 2.0f) < 1e-4f);
	assert(std::abs(tile0.Center.z - 10.0f) < 1e-4f);
	assert(std::abs(tile0.Corners[0].x - 0.0f) < 1e-4f && std::abs(tile0.Corners[0].z - 0.0f) < 1e-4f);
	assert(std::abs(tile0.Corners[1].x - 20.0f) < 1e-4f && std::abs(tile0.Corners[1].z - 0.0f) < 1e-4f);
	assert(std::abs(tile0.Corners[2].x - 20.0f) < 1e-4f && std::abs(tile0.Corners[2].z - 20.0f) < 1e-4f);
	assert(std::abs(tile0.Corners[3].x - 0.0f) < 1e-4f && std::abs(tile0.Corners[3].z - 20.0f) < 1e-4f);
	for (int i = 0; i < 4; ++i)
		assert(std::abs(tile0.Corners[i].y - 2.0f) < 1e-4f);

	const auto& tile1 = macroTiles[1];
	assert(tile1.PolyCount == 1);
	assert(tile1.DominantAreaType == 1);
	assert(!tile1.Blocked);
	assert(std::abs(tile1.MinY - 5.0f) < 1e-4f);
	assert(std::abs(tile1.MaxY - 5.0f) < 1e-4f);
	assert(std::abs(tile1.Center.x - 30.0f) < 1e-4f);
	assert(std::abs(tile1.Center.y - 5.0f) < 1e-4f);
	assert(std::abs(tile1.Center.z - 10.0f) < 1e-4f);
	assert(std::abs(tile1.Corners[0].x - 20.0f) < 1e-4f && std::abs(tile1.Corners[0].z - 0.0f) < 1e-4f);
	assert(std::abs(tile1.Corners[1].x - 40.0f) < 1e-4f && std::abs(tile1.Corners[1].z - 0.0f) < 1e-4f);
	assert(std::abs(tile1.Corners[2].x - 40.0f) < 1e-4f && std::abs(tile1.Corners[2].z - 20.0f) < 1e-4f);
	assert(std::abs(tile1.Corners[3].x - 20.0f) < 1e-4f && std::abs(tile1.Corners[3].z - 20.0f) < 1e-4f);

	nav.ApplyObstacle(glm::vec3(30.0f, 5.0f, 10.0f), glm::vec3(10.0f, 2.0f, 10.0f), true);
	assert(nav.GetMacroTiles().size() == 2);
	assert(nav.GetMacroTiles()[1].Blocked);
	assert(!nav.GetMacroTiles()[0].Blocked);

	nav.ClearObstacles();
	assert(nav.GetMacroTiles().size() == 2);
	assert(!nav.GetMacroTiles()[1].Blocked);

	NavMeshTriangle tri1 { {0.0f, 0.0f, 0.0f}, {10.0f, 0.0f, 10.0f}, {10.0f, 0.0f, 0.0f} };
	NavMeshTriangle tri2 { {0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 10.0f}, {10.0f, 0.0f, 10.0f} };
	nav.BakeFromTriangles({ tri1, tri2 });
	assert(!nav.GetMacroTiles().empty());
	assert(nav.GetMacroTiles()[0].PolyCount > 0);

	std::cout << "[PASS] TestNavMeshMacroTilesLOD\n";
}

static void TestNavMeshLowCeilingAndAgentHeightFiltering()
{
	NavMesh nav;
	uint32_t v[8];
	v[0] = nav.AddVertex(glm::vec3(0.0f, 0.0f, 0.0f));
	v[1] = nav.AddVertex(glm::vec3(10.0f, 0.0f, 0.0f));
	v[2] = nav.AddVertex(glm::vec3(20.0f, 0.0f, 0.0f));
	v[3] = nav.AddVertex(glm::vec3(30.0f, 0.0f, 0.0f));

	v[4] = nav.AddVertex(glm::vec3(0.0f, 0.0f, 10.0f));
	v[5] = nav.AddVertex(glm::vec3(10.0f, 0.0f, 10.0f));
	v[6] = nav.AddVertex(glm::vec3(20.0f, 0.0f, 10.0f));
	v[7] = nav.AddVertex(glm::vec3(30.0f, 0.0f, 10.0f));

	nav.AddPolygon({ v[0], v[1], v[5], v[4] }); // 0
	uint32_t pMid = nav.AddPolygon({ v[1], v[2], v[6], v[5] });
	nav.AddPolygon({ v[2], v[3], v[7], v[6] }); // 2
	nav.BuildAdjacency();

	nav.GetPolygonMut(pMid).AreaType = NavAreaType::LowCeiling;
	nav.GetPolygonMut(pMid).Clearance = 1.2f;

	const glm::vec3 startPt(2.0f, 0.0f, 5.0f);
	const glm::vec3 endPt(28.0f, 0.0f, 5.0f);

	{
		NavQueryFilter tallFilter;
		tallFilter.AgentHeight = 1.8f;
		tallFilter.RequireClearance = true;
		std::vector<glm::vec3> path;
		bool found = nav.FindPath(startPt, endPt, path, tallFilter);
		assert(!found);
	}

	{
		NavQueryFilter shortFilter;
		shortFilter.AgentHeight = 1.0f;
		shortFilter.RequireClearance = true;
		std::vector<glm::vec3> path;
		bool found = nav.FindPath(startPt, endPt, path, shortFilter);
		assert(found);
		assert(path.size() >= 2);
	}

	{
		NavMeshAgentComponent agent;
		agent.AgentHeight = 1.8f;
		agent.CrouchHeight = 0.9f;
		agent.Crouching = 1;

		NavQueryFilter crouchFilter;
		crouchFilter.AgentHeight = agent.GetEffectiveHeight();
		crouchFilter.RequireClearance = true;
		std::vector<glm::vec3> path;
		bool found = nav.FindPath(startPt, endPt, path, crouchFilter);
		assert(found);
		assert(path.size() >= 2);
	}

	{
		NavQueryFilter maskBlockedFilter;
		maskBlockedFilter.AgentHeight = 1.0f;
		maskBlockedFilter.AreaMask = ~(1u << NavAreaType::LowCeiling);
		std::vector<glm::vec3> path;
		bool found = nav.FindPath(startPt, endPt, path, maskBlockedFilter);
		assert(!found);
	}

	std::cout << "[PASS] TestNavMeshLowCeilingAndAgentHeightFiltering\n";
}


static void TestNavMeshMultiLayeredOverlappingSurfaces()
{
	NavMesh nav;
	std::vector<NavMeshTriangle> tris;

	auto addQuadTris = [&](float x0, float z0, float x1, float z1, float y) {
		// Tri 1 (CCW with upward normal)
		tris.push_back({ {x0, y, z0}, {x1, y, z1}, {x1, y, z0} });
		// Tri 2 (CCW with upward normal)
		tris.push_back({ {x0, y, z0}, {x0, y, z1}, {x1, y, z1} });
	};

	addQuadTris(0.0f, 0.0f, 10.0f, 10.0f, 0.0f);
	addQuadTris(10.0f, 0.0f, 20.0f, 10.0f, 0.0f);
	addQuadTris(20.0f, 0.0f, 30.0f, 10.0f, 0.0f);

	addQuadTris(10.0f, 0.0f, 20.0f, 10.0f, 4.0f);

	NavMeshBakeSettings settings;
	settings.VoxelSize = 2.0f;
	settings.StepHeight = 0.5f;
	nav.BakeFromTriangles(tris, settings);

	assert(nav.GetPolygonCount() > 0);

	uint32_t overlapLowerCount = 0;
	uint32_t overlapUpperCount = 0;
	for (size_t i = 0; i < nav.GetPolygonCount(); ++i)
	{
		const auto& poly = nav.GetPolygon(static_cast<uint32_t>(i));
		if (poly.Center.x >= 10.0f - 1e-3f && poly.Center.x <= 20.0f + 1e-3f)
		{
			if (std::abs(poly.Center.y - 0.0f) < 0.2f)
			{
				overlapLowerCount++;
				assert(std::abs(poly.Clearance - 4.0f) < 1e-3f);
				assert(std::abs(poly.BaseClearance - 4.0f) < 1e-3f);
			}
			else if (std::abs(poly.Center.y - 4.0f) < 0.2f)
			{
				overlapUpperCount++;
				assert(std::abs(poly.Clearance - 0.0f) < 1e-3f);
				assert(std::abs(poly.BaseClearance - 0.0f) < 1e-3f);
			}
		}
	}
	assert(overlapLowerCount > 0);
	assert(overlapUpperCount > 0);
	assert(overlapLowerCount == overlapUpperCount);

	NavQueryFilter shortFilter;
	shortFilter.AgentHeight = 1.0f;
	shortFilter.RequireClearance = true;

	glm::vec3 sampledPt;
	uint32_t sampledPoly = 0;
	bool canSampleShort = nav.SamplePosition(glm::vec3(15.0f, 0.0f, 5.0f), 1.0f, sampledPt, sampledPoly, shortFilter);
	assert(canSampleShort);
	assert(std::abs(nav.GetPolygon(sampledPoly).Clearance - 4.0f) < 1e-3f);

	NavQueryFilter tallFilter;
	tallFilter.AgentHeight = 5.0f;
	tallFilter.RequireClearance = true;
	bool canSampleTallLower = nav.SamplePosition(glm::vec3(15.0f, 0.0f, 5.0f), 1.0f, sampledPt, sampledPoly, tallFilter);
	assert(!canSampleTallLower);

	std::vector<glm::vec3> lowerShortPath;
	bool foundShort = nav.FindPath(glm::vec3(2.0f, 0.0f, 5.0f), glm::vec3(28.0f, 0.0f, 5.0f), lowerShortPath, shortFilter);
	assert(foundShort);
	assert(lowerShortPath.size() >= 2);
	assert(lowerShortPath.front().x <= 2.1f);
	assert(lowerShortPath.back().x >= 27.9f);

	std::vector<glm::vec3> lowerTallPath;
	bool foundTallLower = nav.FindPath(glm::vec3(2.0f, 0.0f, 5.0f), glm::vec3(28.0f, 0.0f, 5.0f), lowerTallPath, tallFilter);
	assert(!foundTallLower);

	std::vector<glm::vec3> upperTallPath;
	bool foundTallUpper = nav.FindPath(glm::vec3(12.0f, 4.0f, 5.0f), glm::vec3(18.0f, 4.0f, 5.0f), upperTallPath, tallFilter);
	assert(foundTallUpper);
	assert(upperTallPath.size() >= 2);
	assert(upperTallPath.front().x <= 12.1f);
	assert(upperTallPath.back().x >= 17.9f);

	std::cout << "[PASS] TestNavMeshMultiLayeredOverlappingSurfaces (Overlapped Quads: " << overlapLowerCount << "x2)\n";
}

static void TestNavMeshAreaModifierCenterYOffsetClearance()
{
	NavMesh nav;
	uint32_t v[8];
	v[0] = nav.AddVertex(glm::vec3(0.0f, 0.0f, 0.0f));
	v[1] = nav.AddVertex(glm::vec3(10.0f, 0.0f, 0.0f));
	v[2] = nav.AddVertex(glm::vec3(20.0f, 0.0f, 0.0f));
	v[3] = nav.AddVertex(glm::vec3(30.0f, 0.0f, 0.0f));

	v[4] = nav.AddVertex(glm::vec3(0.0f, 0.0f, 10.0f));
	v[5] = nav.AddVertex(glm::vec3(10.0f, 0.0f, 10.0f));
	v[6] = nav.AddVertex(glm::vec3(20.0f, 0.0f, 10.0f));
	v[7] = nav.AddVertex(glm::vec3(30.0f, 0.0f, 10.0f));

	nav.AddPolygon({ v[0], v[1], v[5], v[4] }); // 0
	uint32_t pMid = nav.AddPolygon({ v[1], v[2], v[6], v[5] });
	nav.AddPolygon({ v[2], v[3], v[7], v[6] }); // 2
	nav.BuildAdjacency();

	NavMeshAreaModifier mod;
	mod.Center = glm::vec3(15.0f, 0.6f, 5.0f);
	mod.Extents = glm::vec3(5.0f, 2.0f, 5.0f);
	mod.AreaType = NavAreaType::LowCeiling;
	mod.CostMultiplier = 1.0f;
	mod.ClearanceHeight = 1.3f;
	nav.AddAreaModifier(mod);

	const auto& midPoly = nav.GetPolygon(pMid);
	assert(std::abs(midPoly.Clearance - 1.3f) < 1e-4f);

	const glm::vec3 startPt(2.0f, 0.0f, 5.0f);
	const glm::vec3 endPt(28.0f, 0.0f, 5.0f);

	{
		NavQueryFilter tallFilter;
		tallFilter.AgentHeight = 1.8f;
		tallFilter.RequireClearance = true;
		std::vector<glm::vec3> path;
		bool found = nav.FindPath(startPt, endPt, path, tallFilter);
		assert(!found);
	}

	{
		NavQueryFilter shortFilter;
		shortFilter.AgentHeight = 1.0f;
		shortFilter.RequireClearance = true;
		std::vector<glm::vec3> path;
		bool found = nav.FindPath(startPt, endPt, path, shortFilter);
		assert(found);
		assert(path.size() >= 2);
	}

	std::cout << "[PASS] TestNavMeshAreaModifierCenterYOffsetClearance\n";
}

static void TestNavMeshOffMeshLinkCostAndChokepoint()
{
	NavMesh nav;

	// Poly 0: [0, 10] x [0, 10], Center (5, 0, 5)
	// Poly 1: [10, 20] x [0, 10], Center (15, 0, 5)
	// Poly 2: [20, 30] x [0, 10], Center (25, 0, 5)
	uint32_t v[8];
	v[0] = nav.AddVertex(glm::vec3(0.0f, 0.0f, 0.0f));
	v[1] = nav.AddVertex(glm::vec3(10.0f, 0.0f, 0.0f));
	v[2] = nav.AddVertex(glm::vec3(20.0f, 0.0f, 0.0f));
	v[3] = nav.AddVertex(glm::vec3(30.0f, 0.0f, 0.0f));

	v[4] = nav.AddVertex(glm::vec3(0.0f, 0.0f, 10.0f));
	v[5] = nav.AddVertex(glm::vec3(10.0f, 0.0f, 10.0f));
	v[6] = nav.AddVertex(glm::vec3(20.0f, 0.0f, 10.0f));
	v[7] = nav.AddVertex(glm::vec3(30.0f, 0.0f, 10.0f));

	uint32_t p0 = nav.AddPolygon({ v[0], v[1], v[5], v[4] }); // 0
	uint32_t p1 = nav.AddPolygon({ v[1], v[2], v[6], v[5] }); // 1
	uint32_t p2 = nav.AddPolygon({ v[2], v[3], v[7], v[6] }); // 2

	uint32_t vPlatform[4];
	vPlatform[0] = nav.AddVertex(glm::vec3(10.0f, 0.0f, 20.0f));
	vPlatform[1] = nav.AddVertex(glm::vec3(20.0f, 0.0f, 20.0f));
	vPlatform[2] = nav.AddVertex(glm::vec3(20.0f, 0.0f, 30.0f));
	vPlatform[3] = nav.AddVertex(glm::vec3(10.0f, 0.0f, 30.0f));
	uint32_t pPlatform = nav.AddPolygon({ vPlatform[0], vPlatform[1], vPlatform[2], vPlatform[3] }); // 3

	nav.BuildAdjacency();

	assert(nav.HasSharedBoundary(p0, p1));
	assert(nav.HasSharedBoundary(p1, p2));
	assert(!nav.HasSharedBoundary(p0, p2));
	assert(!nav.HasSharedBoundary(p1, pPlatform));

	NavMeshOffMeshLink linkSide1;
	linkSide1.Start = glm::vec3(5.0f, 0.0f, 8.0f);
	linkSide1.End = glm::vec3(15.0f, 0.0f, 22.0f);
	linkSide1.Cost = 2.0f;
	linkSide1.BiDirectional = false;
	nav.AddOffMeshLink(linkSide1);

	NavMeshOffMeshLink linkSide2;
	linkSide2.Start = glm::vec3(15.0f, 0.0f, 28.0f);
	linkSide2.End = glm::vec3(25.0f, 0.0f, 8.0f);
	linkSide2.Cost = 2.0f;
	linkSide2.BiDirectional = false;
	nav.AddOffMeshLink(linkSide2);

	const glm::vec3 startPt(2.0f, 0.0f, 5.0f);
	const glm::vec3 endPt(28.0f, 0.0f, 5.0f);

	{
		std::vector<glm::vec3> path;
		bool found = nav.FindPath(startPt, endPt, path);
		assert(found);
		assert(path.size() == 2);
		assert(std::abs(path[0].x - startPt.x) < 1e-3f && std::abs(path[0].z - startPt.z) < 1e-3f);
		assert(std::abs(path.back().x - endPt.x) < 1e-3f && std::abs(path.back().z - endPt.z) < 1e-3f);
		for (const auto& pt : path)
		{
			assert(pt.z < 15.0f);
		}
	}

	{
		nav.GetPolygonMut(p1).Blocked = true;
		std::vector<glm::vec3> path;
		bool found = nav.FindPath(startPt, endPt, path);
		assert(found);
		bool visitedPlatform = false;
		for (const auto& pt : path)
		{
			if (pt.z >= 20.0f)
			{
				visitedPlatform = true;
				break;
			}
		}
		assert(visitedPlatform);
		nav.GetPolygonMut(p1).Blocked = false;
	}

	{
		nav.GetPolygonMut(p1).Blocked = true;
		std::vector<glm::vec3> reversePath;
		bool reverseFound = nav.FindPath(endPt, startPt, reversePath);
		assert(!reverseFound);
		nav.GetPolygonMut(p1).Blocked = false;
	}

	std::cout << "[PASS] TestNavMeshOffMeshLinkCostAndChokepoint\n";
}

static void TestNavMeshAndGizmoOcclusionInvariants()
{
	WorldContext context;
	Scene scene(context);
	auto& registry = scene.GetRegistry();

	const entt::entity modelEnt = registry.create();
	auto& xfModel = registry.emplace<TransformComponent>(modelEnt);
	xfModel.Location = glm::vec3(0.0f, 1.0f, 0.0f);
	xfModel.Scale = glm::vec3(2.0f, 2.0f, 2.0f);
	auto& mr = registry.emplace<MeshRendererComponent>(modelEnt);
	mr.Primitive = MeshRendererComponent::PrimitiveShape::Cube;

	const entt::entity spriteEnt = registry.create();
	auto& xfSprite = registry.emplace<TransformComponent>(spriteEnt);
	xfSprite.Location = glm::vec3(10.0f, 1.0f, 0.0f);
	xfSprite.Scale = glm::vec3(3.0f, 3.0f, 1.0f);
	auto& spr = registry.emplace<SpriteComponent>(spriteEnt);
	spr.Pivot = glm::vec2(0.5f, 0.5f);

	const entt::entity obbEnt = registry.create();
	auto& xfObb = registry.emplace<TransformComponent>(obbEnt);
	xfObb.Location = glm::vec3(20.0f, 1.0f, 0.0f);
	xfObb.Scale = glm::vec3(4.0f, 2.0f, 1.0f);
	xfObb.Rotation = glm::vec3(0.0f, 45.0f, 0.0f);
	auto& mrObb = registry.emplace<MeshRendererComponent>(obbEnt);
	mrObb.Primitive = MeshRendererComponent::PrimitiveShape::Cube;

	const entt::entity floorEnt = registry.create();
	auto& xfFloor = registry.emplace<TransformComponent>(floorEnt);
	xfFloor.Location = glm::vec3(30.0f, 0.0f, 0.0f);
	xfFloor.Scale = glm::vec3(10.0f, 0.2f, 10.0f);
	auto& mrFloor = registry.emplace<MeshRendererComponent>(floorEnt);
	mrFloor.Primitive = MeshRendererComponent::PrimitiveShape::Cube;

	const entt::entity sphereEnt = registry.create();
	auto& xfSphere = registry.emplace<TransformComponent>(sphereEnt);
	xfSphere.Location = glm::vec3(50.0f, 1.0f, 0.0f);
	auto& sphereComp = registry.emplace<SphereCollider3DComponent>(sphereEnt);
	sphereComp.Radius = 1.0f;
	sphereComp.Offset = glm::vec3(0.0f, 0.5f, 0.0f);

	const entt::entity capsuleEnt = registry.create();
	auto& xfCap = registry.emplace<TransformComponent>(capsuleEnt);
	xfCap.Location = glm::vec3(60.0f, 1.0f, 0.0f);
	auto& capComp = registry.emplace<CapsuleCollider3DComponent>(capsuleEnt);
	capComp.Radius = 0.6f;
	capComp.HalfHeight = 1.0f;
	capComp.Offset = glm::vec3(0.0f, 0.0f, 0.0f);

	const entt::entity wbStairsEnt = registry.create();
	auto& xfWb = registry.emplace<TransformComponent>(wbStairsEnt);
	xfWb.Location = glm::vec3(70.0f, 1.5f, 0.0f);
	auto& wbComp = registry.emplace<WhiteboxComponent>(wbStairsEnt);
	wbComp.Shape = 2; // Stairs
	wbComp.Dimensions = glm::vec3(4.0f, 3.0f, 8.0f);
	auto& mrWb = registry.emplace<MeshRendererComponent>(wbStairsEnt);
	mrWb.Primitive = MeshRendererComponent::PrimitiveShape::Cube;

	const entt::entity bridgeEnt = registry.create();
	auto& xfBridge = registry.emplace<TransformComponent>(bridgeEnt);
	xfBridge.Location = glm::vec3(80.0f, 4.0f, 0.0f);
	xfBridge.Scale = glm::vec3(8.0f, 0.4f, 3.0f);
	auto& mrBridge = registry.emplace<MeshRendererComponent>(bridgeEnt);
	mrBridge.Primitive = MeshRendererComponent::PrimitiveShape::Cube;

	auto occluders = CollectSceneOccluders(registry);

	bool hasModel = false, hasSprite = false, hasObb = false, hasFloor = false;
	bool hasSphere = false, hasCapsule = false;
	bool hasWbStairs = false, hasBridge = false;
	for (const auto& occ : occluders)
	{
		if (occ.Owner == modelEnt) hasModel = true;
		if (occ.Owner == spriteEnt) hasSprite = true;
		if (occ.Owner == obbEnt) hasObb = true;
		if (occ.Owner == floorEnt) hasFloor = true;
		if (occ.Owner == sphereEnt) hasSphere = true;
		if (occ.Owner == capsuleEnt) hasCapsule = true;
		if (occ.Owner == wbStairsEnt) hasWbStairs = true;
		if (occ.Owner == bridgeEnt) hasBridge = true;
	}
	assert(hasModel && "Model must be collected in occluders");
	assert(hasSprite && "Sprite image must be collected in occluders");
	assert(hasObb && "Rotated OBB model must be collected in occluders");
	assert(!hasFloor && "Thin floor slab must be skipped from occluders");
	assert(hasSphere && "Sphere collider must be collected in occluders");
	assert(hasCapsule && "Capsule collider must be collected in occluders");
	assert(hasWbStairs && "Whitebox stairs must be collected in occluders with real dimensions");
	assert(hasBridge && "Elevated bridge obstacle must be collected in occluders");

	const glm::vec3 camPosModel(0.0f, 1.0f, 5.0f);
	const glm::vec3 ptBehindModel(0.0f, 1.0f, -3.0f);
	const glm::vec3 ptInFrontModel(0.0f, 1.0f, 2.5f);
	const glm::vec3 ptBesideModel(4.0f, 1.0f, -3.0f);

	auto testOccluded = [&](const glm::vec3& cam, const glm::vec3& target, entt::entity ign = entt::null) -> bool {
		const glm::vec3 toTarget = target - cam;
		const float dist = glm::length(toTarget);
		const glm::vec3 dir = toTarget / dist;
		return RayHitsSceneOccluders(occluders, cam, dir, dist, target, ign);
	};

	assert(testOccluded(camPosModel, ptBehindModel) == true && "Point behind 3D model must be occluded");
	assert(testOccluded(camPosModel, ptInFrontModel) == false && "Point in front of 3D model must not be occluded");
	assert(testOccluded(camPosModel, ptBesideModel) == false && "Point beside 3D model must not be occluded");
	assert(testOccluded(camPosModel, ptBehindModel, modelEnt) == false && "Point behind model must ignore model when modelEnt is ignored");

	const glm::vec3 camPosSprite(10.0f, 1.0f, 5.0f);
	const glm::vec3 ptBehindSprite(10.0f, 1.0f, -2.5f);
	const glm::vec3 ptInFrontSprite(10.0f, 1.0f, 2.0f);
	const glm::vec3 ptBesideSprite(14.0f, 1.0f, -2.5f);

	assert(testOccluded(camPosSprite, ptBehindSprite) == true && "Point behind 2D sprite image must be occluded");
	assert(testOccluded(camPosSprite, ptInFrontSprite) == false && "Point in front of 2D sprite image must not be occluded");
	assert(testOccluded(camPosSprite, ptBesideSprite) == false && "Point beside 2D sprite image must not be occluded");

	const glm::vec3 camPosObb(20.0f, 1.0f, 6.0f);
	const glm::vec3 ptDirectBehindObb(20.0f, 1.0f, -3.0f);
	assert(testOccluded(camPosObb, ptDirectBehindObb) == true && "Point directly behind rotated OBB must be occluded");

	const glm::vec3 camPosSphere(50.0f, 1.5f, 5.0f);
	const glm::vec3 ptBehindSphere(50.0f, 1.5f, -3.0f);
	const glm::vec3 ptInFrontSphere(50.0f, 1.5f, 2.5f);
	assert(testOccluded(camPosSphere, ptBehindSphere) == true && "Point behind SphereCollider3D must be occluded");
	assert(testOccluded(camPosSphere, ptInFrontSphere) == false && "Point in front of SphereCollider3D must not be occluded");
	assert(testOccluded(camPosSphere, ptBehindSphere, sphereEnt) == false && "SphereCollider3D wireframe must not self-occlude when ignoreEntity is handle");

	const glm::vec3 camPosCapsule(60.0f, 1.0f, 5.0f);
	const glm::vec3 ptBehindCapsule(60.0f, 1.0f, -3.0f);
	const glm::vec3 ptInFrontCapsule(60.0f, 1.0f, 2.5f);
	assert(testOccluded(camPosCapsule, ptBehindCapsule) == true && "Point behind CapsuleCollider3D must be occluded");
	assert(testOccluded(camPosCapsule, ptInFrontCapsule) == false && "Point in front of CapsuleCollider3D must not be occluded");
	assert(testOccluded(camPosCapsule, ptBehindCapsule, capsuleEnt) == false && "CapsuleCollider3D wireframe must not self-occlude when ignoreEntity is handle");

	const glm::vec3 camPosWb(70.0f, 1.5f, 6.0f);
	const glm::vec3 ptBehindWb(70.0f, 1.5f, -3.5f);
	const glm::vec3 ptInFrontWb(70.0f, 1.5f, 5.0f);
	assert(testOccluded(camPosWb, ptBehindWb) == true && "Point behind Whitebox stairs must be occluded by its 4x3x8 volume");
	assert(testOccluded(camPosWb, ptInFrontWb) == false && "Point in front of Whitebox stairs must not be occluded");

	const glm::vec3 camPosBridge(80.0f, 6.0f, 4.0f);
	const glm::vec3 ptUnderBridge(80.0f, 1.0f, -2.0f);
	const glm::vec3 ptAboveBridge(80.0f, 5.5f, 0.0f);
	assert(testOccluded(camPosBridge, ptUnderBridge) == true && "Point under/behind elevated bridge must be occluded");
	assert(testOccluded(camPosBridge, ptAboveBridge) == false && "Point above bridge must not be occluded");

	// Concave Whitebox Arch + NavMeshAreaModifier Clearance badge occlusion (Image #2 scenario)
	const entt::entity archEnt = registry.create();
	auto& xfArch = registry.emplace<TransformComponent>(archEnt);
	xfArch.Location = glm::vec3(90.0f, 1.5f, 0.0f);
	auto& wbArch = registry.emplace<WhiteboxComponent>(archEnt);
	wbArch.Shape = static_cast<uint8_t>(WhiteboxComponent::ShapeType::Arch);
	wbArch.Dimensions = glm::vec3(4.0f, 3.0f, 2.0f); // Opening |x-90| < 1.0, y in [0, 2.25); Lintel y in [2.25, 3.0]

	const entt::entity areaModEnt = registry.create();
	auto& xfArea = registry.emplace<TransformComponent>(areaModEnt);
	xfArea.Location = glm::vec3(90.0f, 1.1f, 0.0f);
	xfArea.Scale = glm::vec3(1.0f, 1.0f, 1.0f);
	auto& areaMod = registry.emplace<NavMeshAreaModifierComponent>(areaModEnt);
	areaMod.Extents = glm::vec3(0.8f, 1.1f, 0.8f);
	areaMod.ClearanceHeight = 1.3f;

	auto archOccluders = CollectSceneOccluders(registry);
	auto testArchOccluded = [&](const glm::vec3& cam, const glm::vec3& target, entt::entity ign = entt::null) -> bool {
		const glm::vec3 toTarget = target - cam;
		const float dist = glm::length(toTarget);
		const glm::vec3 dir = toTarget / dist;
		return RayHitsSceneOccluders(archOccluders, cam, dir, dist, target, ign);
	};

	const glm::mat4 areaWorld = xfArea.GetLocalMatrix();
	const glm::vec3 clearanceBadgeWorld = glm::vec3(areaWorld * glm::vec4(0.0f, areaMod.Extents.y, 0.0f, 1.0f))
		+ glm::vec3(0.0f, 0.35f, 0.0f); // y = 2.55, behind/inside the arch lintel (y in [2.25, 3.0])
	const glm::vec3 camAboveArch(90.0f, 3.8f, 5.0f);
	assert(testArchOccluded(camAboveArch, clearanceBadgeWorld) == true &&
		"Clearance badge behind/inside archway lintel must be occluded");

	const glm::vec3 camDoorway(90.0f, 1.1f, 5.0f);
	const glm::vec3 ptThroughDoorway(90.0f, 1.1f, -3.0f);
	assert(testArchOccluded(camDoorway, ptThroughDoorway) == false &&
		"Ray passing straight through hollow archway doorway must NOT be falsely occluded by coarse AABB");

	const glm::vec3 ptBehindLeftPillar(88.5f, 1.1f, -3.0f);
	assert(testArchOccluded(glm::vec3(88.5f, 1.1f, 5.0f), ptBehindLeftPillar) == true &&
		"Point behind solid left pillar of archway must be occluded");

	// Real shipped .wmodel (mannequin.wmodel) exact BVH triangle occlusion check
	std::string manErr;
	auto manMesh = Mesh::LoadWModel("engine/models/characters/mannequin.wmodel", &manErr);
	assert(manMesh && "mannequin.wmodel must load for BVH triangle occlusion test");
	{
		const entt::entity manEnt = registry.create();
		auto& xfMan = registry.emplace<TransformComponent>(manEnt);
		xfMan.Location = glm::vec3(110.0f, 0.0f, 0.0f);
		auto& smrMan = registry.emplace<SkinnedMeshRendererComponent>(manEnt);
		smrMan.Mesh = AssetRef::FromPath("engine/models/characters/mannequin.wmodel");

		auto manOccluders = CollectSceneOccluders(registry);
		auto testManOccluded = [&](const glm::vec3& cam, const glm::vec3& target) -> bool {
			const glm::vec3 toTarget = target - cam;
			const float dist = glm::length(toTarget);
			return RayHitsSceneOccluders(manOccluders, cam, toTarget / dist, dist, target, entt::null);
		};

		const MeshBounds mb = manMesh->GetBounds();
		const float midY = (mb.Min.y + mb.Max.y) * 0.55f;
		assert(testManOccluded(glm::vec3(110.0f, midY, 3.0f), glm::vec3(110.0f, midY, -2.0f)) == true &&
			"Point directly behind mannequin torso must be occluded by .wmodel triangles");
		// Point in upper corner of coarse AABB beside the head should NOT be occluded by concave silhouette
		const float sideHeadX = 110.0f + mb.Max.x * 0.92f;
		const float headY = mb.Min.y + (mb.Max.y - mb.Min.y) * 0.92f;
		assert(testManOccluded(glm::vec3(sideHeadX, headY, 3.0f), glm::vec3(sideHeadX, headY, -2.0f)) == false &&
			"Ray beside mannequin head inside coarse AABB corner must NOT be falsely occluded");
	}

	std::cout << "[PASS] TestNavMeshAndGizmoOcclusionInvariants\n";
}

static void TestWireframeBoxTopologyAndSurfaceOcclusion()
{
	auto verifyBoxAllEdges = [](const glm::mat4& world, const glm::vec3& localMin, const glm::vec3& localMax)
	{
		std::vector<Renderer2D::WireframeSegment3D> segs;
		Renderer2D::BuildWireframeBoxSegments(world, localMin, localMax, false,
			glm::vec3(0.0f, 0.0f, 10.0f), false, glm::vec3(0.0f, 0.0f, -1.0f), 0.0f, segs);
		assert(segs.size() == 12u && "Full wireframe box must contain exactly 12 edges");

		const glm::mat4 invWorld = glm::inverse(world);
		const glm::vec3 minP = glm::min(localMin, localMax);
		const glm::vec3 maxP = glm::max(localMin, localMax);
		const glm::vec3 expectedExt = maxP - minP;
		std::array<int, 3> axisCounts = { 0, 0, 0 };

		for (size_t i = 0; i < segs.size(); ++i)
		{
			const glm::vec3 aLocal = glm::vec3(invWorld * glm::vec4(segs[i].A, 1.0f));
			const glm::vec3 bLocal = glm::vec3(invWorld * glm::vec4(segs[i].B, 1.0f));
			const glm::vec3 d = glm::abs(bLocal - aLocal);
			int nonZeroAxes = 0;
			int activeAxis = -1;
			for (int axis = 0; axis < 3; ++axis)
			{
				if (d[axis] > 1e-3f)
				{
					++nonZeroAxes;
					activeAxis = axis;
					assert(std::abs(d[axis] - expectedExt[axis]) < 1e-3f &&
						"Box edge length must match local box extent along its single axis");
				}
			}
			assert(nonZeroAxes == 1 && "Wireframe box must never emit face or body diagonals");
			axisCounts[static_cast<size_t>(activeAxis)]++;

			for (size_t j = i + 1; j < segs.size(); ++j)
			{
				const bool sameFwd = glm::distance(segs[i].A, segs[j].A) < 1e-4f && glm::distance(segs[i].B, segs[j].B) < 1e-4f;
				const bool sameRev = glm::distance(segs[i].A, segs[j].B) < 1e-4f && glm::distance(segs[i].B, segs[j].A) < 1e-4f;
				assert(!sameFwd && !sameRev && "Wireframe box edges must all be unique");
			}
		}
		assert(axisCounts[0] == 4 && axisCounts[1] == 4 && axisCounts[2] == 4 &&
			"Wireframe box must contain exactly 4 edges along each local axis");
	};

	verifyBoxAllEdges(glm::mat4(1.0f), glm::vec3(-0.5f), glm::vec3(0.5f));
	const glm::mat4 rotScale =
		glm::translate(glm::mat4(1.0f), glm::vec3(3.0f, -2.0f, 5.0f))
		* glm::rotate(glm::mat4(1.0f), glm::radians(37.0f), glm::normalize(glm::vec3(1.0f, 2.0f, -0.5f)))
		* glm::scale(glm::mat4(1.0f), glm::vec3(-2.0f, 1.5f, 3.0f));
	verifyBoxAllEdges(rotScale, glm::vec3(-0.4f, -0.8f, -0.2f), glm::vec3(0.6f, 0.7f, 1.3f));

	{
		std::vector<Renderer2D::WireframeSegment3D> frontSegs;
		Renderer2D::BuildWireframeBoxSegments(glm::mat4(1.0f), glm::vec3(-0.5f), glm::vec3(0.5f), true,
			glm::vec3(0.0f, 0.0f, 5.0f), true, glm::vec3(0.0f, 0.0f, -1.0f), 0.005f, frontSegs);
		assert(frontSegs.size() == 4u && "Dead-on orthographic view must show 4 front face edges");
		for (const auto& s : frontSegs)
		{
			assert(std::abs(s.A.z - 0.505f) < 1e-4f && std::abs(s.B.z - 0.505f) < 1e-4f &&
				"Front face edges must be padded outward on +Z");
		}
	}

	{
		const glm::mat4 negScale = glm::scale(glm::mat4(1.0f), glm::vec3(-2.0f, 1.5f, 3.0f));
		std::vector<Renderer2D::WireframeSegment3D> frontNeg;
		Renderer2D::BuildWireframeBoxSegments(negScale, glm::vec3(-0.5f), glm::vec3(0.5f), true,
			glm::vec3(4.0f, 3.0f, 5.0f), false, glm::vec3(-1.0f, -1.0f, -1.0f), 0.0f, frontNeg);
		assert(frontNeg.size() == 9u && "Octant perspective view must show 9 edges even under negative scale");
		for (const auto& s : frontNeg)
		{
			const bool isHiddenBackCorner =
				(s.A.x < -0.99f && s.A.y < -0.74f && s.A.z < -1.49f) ||
				(s.B.x < -0.99f && s.B.y < -0.74f && s.B.z < -1.49f);
			assert(!isHiddenBackCorner && "Negative-scale normal matrix must cull edges connected only to back faces");
		}
	}

	entt::registry occReg;
	const entt::entity wallCube = occReg.create();
	occReg.emplace<TransformComponent>(wallCube).Location = glm::vec3(0.0f, 0.5f, 0.0f);
	occReg.emplace<MeshRendererComponent>(wallCube).Primitive = MeshRendererComponent::PrimitiveShape::Cube;

	const entt::entity wallPlane = occReg.create();
	auto& xfPlane = occReg.emplace<TransformComponent>(wallPlane);
	xfPlane.Location = glm::vec3(15.0f, 1.5f, 0.0f);
	xfPlane.Rotation = glm::angleAxis(glm::radians(90.0f), glm::vec3(1.0f, 0.0f, 0.0f));
	xfPlane.Scale = glm::vec3(3.0f, 1.0f, 3.0f);
	occReg.emplace<MeshRendererComponent>(wallPlane).Primitive = MeshRendererComponent::PrimitiveShape::Plane;

	const auto occluders = CollectSceneOccluders(occReg);
	bool foundPlane = false;
	for (const auto& o : occluders)
		if (o.Owner == wallPlane)
			foundPlane = true;
	assert(foundPlane && "Elevated/vertical PrimitiveShape::Plane must be collected as occluder");

	auto isHit = [&](const glm::vec3& cam, const glm::vec3& pt) -> bool
	{
		const glm::vec3 d = pt - cam;
		const float len = glm::length(d);
		return RayHitsSceneOccluders(occluders, cam, d / len, len, pt, entt::null);
	};

	assert(isHit(glm::vec3(0.0f, 0.5f, 5.0f), glm::vec3(0.0f, 0.5f, 0.5f)) == false &&
		"Front surface point on Cube must NOT self-occlude");
	assert(isHit(glm::vec3(0.0f, 0.5f, 5.0f), glm::vec3(0.0f, 0.5f, -1.0f)) == true &&
		"Point behind Cube must be occluded");
	assert(isHit(glm::vec3(15.0f, 1.5f, 5.0f), glm::vec3(15.0f, 1.5f, -2.0f)) == true &&
		"Point behind vertical Plane primitive must be occluded");
	assert(isHit(glm::vec3(15.0f, 1.5f, 5.0f), glm::vec3(15.0f, 1.5f, 0.5f)) == false &&
		"Point in front of vertical Plane primitive must NOT be occluded");

	{
		const glm::mat4 sphWorld =
			glm::translate(glm::mat4(1.0f), glm::vec3(1.0f, 2.0f, -3.0f))
			* glm::rotate(glm::mat4(1.0f), glm::radians(25.0f), glm::normalize(glm::vec3(0.3f, 1.0f, 0.2f)))
			* glm::scale(glm::mat4(1.0f), glm::vec3(2.0f, 1.5f, 1.0f));
		const glm::vec3 camWorld(4.0f, 5.0f, 6.0f);
		std::vector<Renderer2D::WireframeSegment3D> sphSegs;
		Renderer2D::BuildSphereSilhouetteSegments(sphWorld, glm::vec3(0.0f), 1.75f,
			camWorld, false, glm::vec3(0.0f, 0.0f, -1.0f), 0.004f, 64, sphSegs);
		assert(sphSegs.size() == 64u && "Sphere silhouette must emit requested smooth closed loop segments");
		const glm::mat4 invSph = glm::inverse(sphWorld);
		const glm::vec3 camLocal = glm::vec3(invSph * glm::vec4(camWorld, 1.0f));
		for (const auto& s : sphSegs)
		{
			const glm::vec3 pLoc = glm::vec3(invSph * glm::vec4(s.A, 1.0f));
			const float rLoc = glm::length(pLoc);
			assert(rLoc > 1.75f && "Outward pad must keep sphere silhouette strictly outside local sphere radius");
			const float tangDot = std::abs(glm::dot(glm::normalize(pLoc), glm::normalize(camLocal - pLoc)));
			assert(tangDot < 1e-2f && "Horizon silhouette points must closely match view-ray tangency in local space");
		}

		std::vector<Renderer2D::WireframeSegment3D> cylSegs;
		Renderer2D::BuildCylinderSilhouetteSegments(glm::mat4(1.0f), 1.0f, 2.0f,
			glm::vec3(0.0f, 1.0f, 6.0f), false, glm::vec3(0.0f, 0.0f, -1.0f), 0.003f, 48, cylSegs);
		assert(cylSegs.size() == 98u && "Cylinder silhouette must emit top(48) + bottom(48) + 2 tangent vertical edges");
	}

	std::cout << "[PASS] TestWireframeBoxTopologyAndSurfaceOcclusion\n";
}

int main()
{
	std::cout << "Starting World.NavMesh tests...\n";
	TestNavMeshPolygonBuildingAndAdjacency();
	TestNavMeshSamplePosition();
	TestNavMeshFindPathAndFunnel();
	TestNavMeshDynamicObstacleCarving();
	TestNavMeshTerrainBaking();
	TestNavMeshAgentMovementAndArrival();
	TestNavMeshGenericTrianglesBaking();
	TestNavMeshAreaCostsAndPathfinding();
	TestNavMeshRaycastLineOfSight();
	TestNavMeshRandomWanderSampling();
	TestNavMeshBakeFromScene();
	TestNavMeshAsyncBaking();
	TestNavMeshMacroTilesLOD();
	TestNavMeshLowCeilingAndAgentHeightFiltering();
	TestNavMeshMultiLayeredOverlappingSurfaces();
	TestNavMeshAreaModifierCenterYOffsetClearance();
	TestNavMeshOffMeshLinkCostAndChokepoint();
	TestNavMeshAndGizmoOcclusionInvariants();
	TestWireframeBoxTopologyAndSurfaceOcclusion();
	std::cout << "All 19 World.NavMesh tests passed successfully!\n";
	return 0;
}
