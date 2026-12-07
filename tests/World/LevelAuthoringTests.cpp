#include "World/Level/Spline3D.h"
#include "World/Level/WhiteboxBuilder.h"
#include "World/Level/PhysicsPainter.h"
#include "World/Terrain/Terrain.h"
#include "World/Scene/Components.h"

#include <cassert>
#include <cmath>
#include <iostream>

using namespace World;

static void TestSpline3DAndRoadExtrusion()
{
	Spline3D spline;
	spline.AddPoint(glm::vec3(0.0f, 0.0f, 0.0f));
	spline.AddPoint(glm::vec3(10.0f, 0.0f, 0.0f));
	spline.AddPoint(glm::vec3(20.0f, 0.0f, 10.0f));
	spline.AddPoint(glm::vec3(30.0f, 0.0f, 10.0f));

	assert(spline.GetPointCount() == 4);

	glm::vec3 pos0, tan0;
	spline.SamplePoint(0.0f, pos0, tan0);
	assert(std::abs(pos0.x - 0.0f) < 1e-3f);

	glm::vec3 pos1, tan1;
	spline.SamplePoint(1.0f, pos1, tan1);
	assert(std::abs(pos1.x - 30.0f) < 1e-3f);

	float len = spline.GetTotalLength();
	assert(len > 30.0f);

	glm::vec3 dPos0, dTan0, dPosHalf, dTanHalf;
	spline.SampleAtDistance(0.0f, dPos0, dTan0);
	assert(std::abs(dPos0.x - 0.0f) < 1e-2f);

	spline.SampleAtDistance(len * 0.5f, dPosHalf, dTanHalf);
	assert(glm::length(dTanHalf) > 0.99f);

	std::vector<glm::vec3> verts, normals;
	std::vector<glm::vec2> uvs;
	std::vector<uint32_t> indices;
	spline.GenerateRoadMesh(4.0f, 2.0f, verts, normals, uvs, indices);

	assert(!verts.empty());
	assert(!indices.empty());
	assert(verts.size() == normals.size());
	assert(verts.size() == uvs.size());
	assert(indices.size() % 6 == 0);

	spline.SetClosedLoop(true);
	assert(spline.IsClosedLoop());
	std::vector<glm::vec3> cVerts, cNormals;
	std::vector<glm::vec2> cUVs;
	std::vector<uint32_t> cIndices;
	spline.GenerateRoadMesh(4.0f, 2.0f, cVerts, cNormals, cUVs, cIndices);
	assert(!cVerts.empty());
	assert(cIndices.size() % 6 == 0);

	spline.SetClosedLoop(false);
	spline.SetMode(SplineMode::Bezier);
	assert(spline.GetMode() == SplineMode::Bezier);
	glm::vec3 bPos0, bTan0;
	spline.SamplePoint(0.0f, bPos0, bTan0);
	assert(std::abs(bPos0.x - 0.0f) < 1e-3f);

	spline.SetPoint(1, glm::vec3(12.0f, 2.0f, 0.0f));
	assert(std::abs(spline.GetPoint(1).Position.x - 12.0f) < 1e-4f);
	spline.RemovePoint(3);
	assert(spline.GetPointCount() == 3);

	std::cout << "[PASS] TestSpline3DAndRoadExtrusion (Road Verts: " << verts.size() << ")\n";
}

static void TestWhiteboxBuilder()
{
	WhiteboxMesh box;
	WhiteboxBuilder::BuildBox(glm::vec3(2.0f, 4.0f, 6.0f), 0.0f, box);
	assert(box.Vertices.size() == 24);
	assert(box.Indices.size() == 36);

	WhiteboxMesh cylinder;
	WhiteboxBuilder::BuildCylinder(1.5f, 5.0f, 16, cylinder);
	assert(!cylinder.Vertices.empty());
	assert(!cylinder.Indices.empty());

	WhiteboxMesh sphere;
	WhiteboxBuilder::BuildSphere(2.0f, 16, 8, sphere);
	assert(!sphere.Vertices.empty());
	assert(!sphere.Indices.empty());
	for (const auto& n : sphere.Normals)
	{
		assert(std::abs(glm::length(n) - 1.0f) < 1e-4f);
	}

	WhiteboxMesh stairs;
	WhiteboxBuilder::BuildStairs(glm::vec3(2.0f, 3.0f, 6.0f), 6, stairs);
	assert(stairs.Vertices.size() == 6 * 8);
	assert(stairs.Indices.size() == 6 * 12);
	for (size_t i = 0; i < 6; ++i)
	{
		for (size_t k = 0; k < 4; ++k)
		{
			const auto& nT = stairs.Normals[i * 8 + k];
			assert(std::abs(nT.x) < 1e-4f && std::abs(nT.y - 1.0f) < 1e-4f && std::abs(nT.z) < 1e-4f);
		}
		for (size_t k = 4; k < 8; ++k)
		{
			const auto& nR = stairs.Normals[i * 8 + k];
			assert(std::abs(nR.x) < 1e-4f && std::abs(nR.y) < 1e-4f && std::abs(nR.z - (-1.0f)) < 1e-4f);
		}
	}

	WhiteboxMesh wedge;
	const glm::vec3 wedgeDim(4.0f, 3.0f, 8.0f);
	WhiteboxBuilder::BuildWedge(wedgeDim, wedge);
	assert(wedge.Vertices.size() == 18);
	assert(wedge.Indices.size() == 24);

	const glm::vec3 inclineDir = glm::normalize(glm::vec3(0.0f, wedgeDim.y, wedgeDim.z));
	for (size_t i = 8; i < 12; ++i)
	{
		const auto& n = wedge.Normals[i];
		assert(std::abs(glm::dot(n, inclineDir)) < 1e-5f);
		assert(n.y > 0.0f);
		assert(n.z < 0.0f);
	}

	WhiteboxMesh arch;
	WhiteboxBuilder::BuildArch(glm::vec3(4.0f, 6.0f, 2.0f), 1.0f, arch);
	assert(!arch.Vertices.empty());
	assert(!arch.Indices.empty());

	WhiteboxComponent comp;
	WhiteboxMesh outMesh;
	comp.SetShapeType(WhiteboxComponent::ShapeType::Box);
	WhiteboxBuilder::BuildMesh(comp, outMesh);
	assert(outMesh.Vertices.size() == 24);

	comp.SetShapeType(WhiteboxComponent::ShapeType::Cylinder);
	WhiteboxBuilder::BuildMesh(comp, outMesh);
	assert(!outMesh.Vertices.empty());

	comp.SetShapeType(WhiteboxComponent::ShapeType::Sphere);
	WhiteboxBuilder::BuildMesh(comp, outMesh);
	assert(!outMesh.Vertices.empty());

	comp.SetShapeType(WhiteboxComponent::ShapeType::Stairs);
	WhiteboxBuilder::BuildMesh(comp, outMesh);
	assert(!outMesh.Vertices.empty());

	comp.SetShapeType(WhiteboxComponent::ShapeType::Wedge);
	WhiteboxBuilder::BuildMesh(comp, outMesh);
	assert(!outMesh.Vertices.empty());

	comp.SetShapeType(WhiteboxComponent::ShapeType::Arch);
	WhiteboxBuilder::BuildMesh(comp, outMesh);
	assert(!outMesh.Vertices.empty());

	auto assertOutwardWinding = [](const WhiteboxMesh& m, const char* label)
	{
		assert(m.Indices.size() % 3 == 0);
		assert(m.Vertices.size() == m.Normals.size());
		for (size_t i = 0; i + 2 < m.Indices.size(); i += 3)
		{
			const uint32_t i0 = m.Indices[i + 0];
			const uint32_t i1 = m.Indices[i + 1];
			const uint32_t i2 = m.Indices[i + 2];
			const glm::vec3 e1 = m.Vertices[i1] - m.Vertices[i0];
			const glm::vec3 e2 = m.Vertices[i2] - m.Vertices[i0];
			const glm::vec3 crossN = glm::cross(e1, e2);
			if (glm::length(crossN) < 1e-8f)
				continue; // skip degenerate pole triangles
			const glm::vec3 avgN = m.Normals[i0] + m.Normals[i1] + m.Normals[i2];
			assert(glm::dot(crossN, avgN) > 0.0f && "Triangle winding must be CCW outward matching vertex normals");
		}
		(void)label;
	};
	assertOutwardWinding(box, "Box");
	assertOutwardWinding(cylinder, "Cylinder");
	assertOutwardWinding(sphere, "Sphere");
	assertOutwardWinding(stairs, "Stairs");
	assertOutwardWinding(wedge, "Wedge");
	assertOutwardWinding(arch, "Arch");

	std::cout << "[PASS] TestWhiteboxBuilder\n";
}

static void TestPhysicsPainterSettle()
{
	TerrainData terrain(32, 32, 1.0f, 1.0f);
	for (uint32_t z = 0; z < 32; ++z)
		for (uint32_t x = 0; x < 32; ++x)
			terrain.SetHeight(x, z, 15.0f);

	std::vector<glm::vec3> drops = {
		{ 10.0f, 50.0f, 10.0f },
		{ 20.0f, 60.0f, 20.0f }
	};
	const glm::vec3 halfExtents(1.0f, 1.0f, 1.0f);

	std::vector<glm::mat4> settled;
	PhysicsPainter::SettleOnTerrain(drops, halfExtents, terrain, settled);

	assert(settled.size() == 2);
	assert(std::abs(settled[0][3][1] - 16.0f) < 1e-4f);
	assert(std::abs(settled[1][3][1] - 16.0f) < 1e-4f);

	std::vector<glm::vec3> scatters = PhysicsPainter::ScatterPoints(
		glm::vec3(15.0f, 0.0f, 15.0f), 10.0f, 20, 1.0f, 2026);
	assert(!scatters.empty());
	for (const auto& pt : scatters)
	{
		const float distCenter = glm::distance(glm::vec2(pt.x, pt.z), glm::vec2(15.0f, 15.0f));
		assert(distCenter <= 10.05f);
	}

	std::cout << "[PASS] TestPhysicsPainterSettle\n";
}

static void TestLevelAuthoringComponentLayout()
{
	SplineComponent spline;
	assert(sizeof(spline) == 32);
	assert(spline.MeshSpacing == 2.0f);
	assert(spline.RoadWidth == 4.0f);
	assert(spline.ClosedLoop == 0);
	assert(spline.Mode == 0);

	WhiteboxComponent whitebox;
	assert(sizeof(whitebox) == 32);
	assert(whitebox.GetShapeType() == WhiteboxComponent::ShapeType::Box);
	assert(whitebox.Steps == 8);

	std::cout << "[PASS] TestLevelAuthoringComponentLayout\n";
}

int main()
{
	std::cout << "Starting World.LevelAuthoring tests...\n";
	TestSpline3DAndRoadExtrusion();
	TestWhiteboxBuilder();
	TestPhysicsPainterSettle();
	TestLevelAuthoringComponentLayout();
	std::cout << "All World.LevelAuthoring tests passed successfully!\n";
	return 0;
}
