#include "World/Renderer/MeshletBuilder.h"
#include "World/Renderer/Mesh.h"
#include <cstring>
#include "World/Renderer/Material.h"
#include "World/Renderer/PostProcess/LightingPostProcess.h"
#include "World/Asset/WModelIO.h"
#include <glm/gtc/matrix_transform.hpp>
#include "World/Level/WhiteboxBuilder.h"
#include "World/Environment/WaterSimulation.h"
#include "World/Environment/WeatherSimulation.h"
#include "World/Scene/Components.h"

#include <cassert>
#include <cmath>
#include <iostream>
#include <algorithm>

using namespace World;

static void TestMeshletClustering()
{
	std::vector<glm::vec3> verts;
	std::vector<uint32_t> indices;

	for (int z = 0; z <= 16; ++z)
		for (int x = 0; x <= 16; ++x)
			verts.push_back(glm::vec3(x * 2.0f, std::sin(x * 0.5f) * 2.0f, z * 2.0f));

	for (int z = 0; z < 16; ++z)
	{
		for (int x = 0; x < 16; ++x)
		{
			uint32_t v0 = z * 17 + x;
			uint32_t v1 = z * 17 + (x + 1);
			uint32_t v2 = (z + 1) * 17 + (x + 1);
			uint32_t v3 = (z + 1) * 17 + x;

			indices.push_back(v0); indices.push_back(v1); indices.push_back(v2);
			indices.push_back(v0); indices.push_back(v2); indices.push_back(v3);
		}
	}

	std::vector<Meshlet> meshlets;
	std::vector<uint32_t> meshletVerts;
	std::vector<uint8_t> meshletTris;

	MeshletBuilder::BuildMeshlets(verts, indices, meshlets, meshletVerts, meshletTris, 64, 126);

	assert(!meshlets.empty());
	for (const auto& m : meshlets)
	{
		assert(m.VertexCount <= 64);
		assert(m.TriangleCount <= 126);
		assert(m.BoundingRadius > 0.0f);
		assert(m.ConeCutoff >= -1.0f && m.ConeCutoff <= 1.0f);
	}

	WhiteboxComponent wb;
	wb.Shape = static_cast<uint8_t>(WhiteboxComponent::ShapeType::Sphere);
	wb.Dimensions = glm::vec3(3.0f);
	wb.Subdivisions = 4;
	WhiteboxMesh wbMesh;
	WhiteboxBuilder::BuildMesh(wb, wbMesh);
	std::vector<Meshlet> sphereMeshlets;
	std::vector<uint32_t> sVerts;
	std::vector<uint8_t> sTris;
	MeshletBuilder::BuildMeshlets(wbMesh.Vertices, wbMesh.Indices, sphereMeshlets, sVerts, sTris, 64, 126);
	std::cout << "[INFO] Sphere meshlets produced: " << sphereMeshlets.size() << " (Vertices: " << wbMesh.Vertices.size() << ", Tris: " << wbMesh.Indices.size()/3 << ")\n";
	assert(sphereMeshlets.size() >= 10);
	std::cout << "[PASS] TestMeshletClustering (Meshlets: " << meshlets.size() << ")\n";
}

static void TestWaterSimulationAndBuoyancy()
{
	WaterBodyComponent water;
	water.WaveLength = 20.0f;
	water.WaveSpeed = 3.0f;
	water.WaveSteepness = 0.5f;

	float h0 = WaterSimulation::SampleWaveHeight(0.0f, 0.0f, 0.0f, water);
	float h1 = WaterSimulation::SampleWaveHeight(10.0f, 5.0f, 1.0f, water);
	assert(std::isfinite(h0));
	assert(std::isfinite(h1));

	glm::vec3 n = WaterSimulation::SampleWaveNormal(0.0f, 0.0f, 0.0f, water);
	assert(std::abs(glm::length(n) - 1.0f) < 1e-3f);
	assert(n.y > 0.5f);

	glm::vec3 force, torque;
	WaterSimulation::ComputeBuoyancy(glm::vec3(0.0f, -2.0f, 0.0f), glm::vec3(1.0f), 50.0f, 0.0f, water, force, torque);
	assert(force.y > 0.0f);

	WaterSimulation::ComputeBuoyancy(glm::vec3(0.0f, 50.0f, 0.0f), glm::vec3(1.0f), 50.0f, 0.0f, water, force, torque);
	assert(force.y == 0.0f);

	std::cout << "[PASS] TestWaterSimulationAndBuoyancy\n";
}

static void TestWaterSurfaceMeshGeneration()
{
	WaterBodyComponent water;
	water.WaveLength = 20.0f;
	water.WaveSpeed = 2.0f;
	water.WaveSteepness = 0.5f;

	std::vector<WaterMeshVertex> vertices;
	std::vector<uint32_t> indices;

	WaterSimulation::GenerateWaterSurfaceMesh(water, glm::vec2(50.0f, 50.0f), 16, 1.0f, vertices, indices);

	assert(vertices.size() == 289);
		assert(indices.size() == 3072);

	const glm::vec3& p0 = vertices[indices[0]].Position;
	const glm::vec3& p1 = vertices[indices[1]].Position;
	const glm::vec3& p2 = vertices[indices[2]].Position;
	const glm::vec3 topTriNormal = glm::cross(p1 - p0, p2 - p0);
	assert(topTriNormal.y > 0.0f);

	float minX = 1e9f, maxX = -1e9f;
	float minZ = 1e9f, maxZ = -1e9f;
	for (const auto& v : vertices)
	{
		minX = std::min(minX, v.Position.x);
		maxX = std::max(maxX, v.Position.x);
		minZ = std::min(minZ, v.Position.z);
		maxZ = std::max(maxZ, v.Position.z);

		assert(std::isfinite(v.Position.y));
		assert(std::abs(glm::length(v.Normal) - 1.0f) < 1e-3f);
		assert(v.Normal.y > 0.3f);
		assert(v.TexCoord.x >= 0.0f && v.TexCoord.x <= 1.0f);
		assert(v.TexCoord.y >= 0.0f && v.TexCoord.y <= 1.0f);
	}

	assert(std::abs(minX - (-25.0f)) < 1e-3f);
	assert(std::abs(maxX - 25.0f) < 1e-3f);
	assert(std::abs(minZ - (-25.0f)) < 1e-3f);
	assert(std::abs(maxZ - 25.0f) < 1e-3f);

	for (uint32_t idx : indices)
	{
		assert(idx < vertices.size());
	}

	std::cout << "[PASS] TestWaterSurfaceMeshGeneration (Verts: " << vertices.size() << ", Indices: " << indices.size() << ")\n";
}

static void TestWeatherSimulation()
{
	WeatherSystemComponent weather;
	weather.CurrentWeather = WeatherSystemComponent::WeatherType::Storm;

	for (int i = 0; i < 10; ++i)
		WeatherSimulation::Update(weather, 0.5f);

	assert(weather.PrecipitationIntensity > 0.5f);
	assert(weather.Wetness > 0.0f);

	weather.CurrentWeather = WeatherSystemComponent::WeatherType::Clear;
	weather.WindSpeed = 10.0f;
	for (int i = 0; i < 50; ++i)
		WeatherSimulation::Update(weather, 0.5f);

	assert(weather.PrecipitationIntensity < 0.1f);
	assert(weather.Wetness < 0.2f);

	std::cout << "[PASS] TestWeatherSimulation\n";
}

static void TestWeatherAtmosphereMapping()
{
	WeatherSystemComponent clearWeather;
	clearWeather.CurrentWeather = WeatherSystemComponent::WeatherType::Clear;
	auto clearParams = WeatherSimulation::ComputeAtmosphereParams(clearWeather);

	WeatherSystemComponent overcastWeather;
	overcastWeather.CurrentWeather = WeatherSystemComponent::WeatherType::Overcast;
	auto overcastParams = WeatherSimulation::ComputeAtmosphereParams(overcastWeather);

	WeatherSystemComponent rainWeather;
	rainWeather.CurrentWeather = WeatherSystemComponent::WeatherType::Rain;
	auto rainParams = WeatherSimulation::ComputeAtmosphereParams(rainWeather);

	WeatherSystemComponent stormWeather;
	stormWeather.CurrentWeather = WeatherSystemComponent::WeatherType::Storm;
	auto stormParams = WeatherSimulation::ComputeAtmosphereParams(stormWeather);

	WeatherSystemComponent snowWeather;
	snowWeather.CurrentWeather = WeatherSystemComponent::WeatherType::Snow;
	auto snowParams = WeatherSimulation::ComputeAtmosphereParams(snowWeather);

	assert(clearParams.SunLightIntensity > snowParams.SunLightIntensity);
	assert(snowParams.SunLightIntensity > overcastParams.SunLightIntensity);
	assert(overcastParams.SunLightIntensity > rainParams.SunLightIntensity);
	assert(rainParams.SunLightIntensity > stormParams.SunLightIntensity);

	assert(clearParams.FogDensity < overcastParams.FogDensity);
	assert(overcastParams.FogDensity < snowParams.FogDensity);
	assert(snowParams.FogDensity < rainParams.FogDensity);
	assert(rainParams.FogDensity < stormParams.FogDensity);

	for (const auto& p : { clearParams, overcastParams, rainParams, stormParams, snowParams })
	{
		assert(p.SkyClearColor.a == 1.0f);
		assert(p.SkyZenithColor.a == 1.0f);
		assert(p.SkyHorizonColor.a == 1.0f);
		assert(p.SkyGroundColor.a == 1.0f);
		assert(p.SunDiscSize > 0.01f);
		assert(p.MoonDiscSize > 0.01f);
		assert(p.CloudScale > 0.1f);
		assert(p.SkyClearColor.r >= 0.0f && p.SkyClearColor.r <= 1.0f);
		assert(p.SkyClearColor.g >= 0.0f && p.SkyClearColor.g <= 1.0f);
		assert(p.SkyClearColor.b >= 0.0f && p.SkyClearColor.b <= 1.0f);
		assert(p.SunLightColor.r >= 0.0f && p.SunLightColor.r <= 1.0f);
		assert(p.AmbientColor.r >= 0.0f && p.AmbientColor.r <= 1.0f);
	}

	std::cout << "[PASS] TestWeatherAtmosphereMapping\n";
}

static void TestGenericContinuousSolarArc()
{
	WeatherSystemComponent comp;

	comp.TimeOfDay = 12.0f;
	auto noon = WeatherSimulation::ComputeAtmosphereParams(comp);
	assert(noon.SunElevation > 50.0f);
	assert(noon.SunLightIntensity > 1.0f);
	assert(noon.SunDirection.y < -0.7f);
	assert(noon.SkyClearColor.b > noon.SkyClearColor.r);

	comp.TimeOfDay = 6.0f;
	auto sunrise = WeatherSimulation::ComputeAtmosphereParams(comp);
	assert(std::abs(sunrise.SunElevation) < 5.0f);
	assert(sunrise.SunLightColor.r > sunrise.SunLightColor.b);

	comp.TimeOfDay = 0.0f;
	auto midnight = WeatherSimulation::ComputeAtmosphereParams(comp);
	assert(midnight.SunElevation < -10.0f);
	assert(midnight.SunLightIntensity < 0.15f);
	assert(midnight.SkyClearColor.r < 0.15f && midnight.SkyClearColor.g < 0.15f);

	comp.AutoCycleTime = 1;
	comp.DayCycleSpeed = 1.0f;
	WeatherSimulation::Update(comp, 2.0f);
	assert(comp.TimeOfDay == 2.0f);

	std::cout << "[PASS] TestGenericContinuousSolarArc\n";
}

static void TestGenericMultiOctaveWater()
{
	WaterBodyComponent water;
	water.WaveLength = 25.0f;
	water.WaveSpeed = 3.0f;
	water.WaveSteepness = 0.6f;
	water.WaveOctaves = 4;
	water.WaveDirectionAngle = 45.0f;
	water.FluidDensity = 1000.0f;

	float h45 = WaterSimulation::SampleWaveHeight(10.0f, 0.0f, 1.0f, water);
	water.WaveDirectionAngle = 135.0f;
	float h135 = WaterSimulation::SampleWaveHeight(10.0f, 0.0f, 1.0f, water);
	assert(std::isfinite(h45) && std::isfinite(h135));

	glm::vec3 forceFresh, torqueFresh;
	water.FluidDensity = 1000.0f;
	WaterSimulation::ComputeBuoyancy(glm::vec3(0.0f, -1.0f, 0.0f), glm::vec3(1.0f), 100.0f, 0.0f, water, forceFresh, torqueFresh);

	glm::vec3 forceSea, torqueSea;
	water.FluidDensity = 1025.0f;
	WaterSimulation::ComputeBuoyancy(glm::vec3(0.0f, -1.0f, 0.0f), glm::vec3(1.0f), 100.0f, 0.0f, water, forceSea, torqueSea);

	assert(forceSea.y > forceFresh.y);
	assert(std::abs((forceSea.y / forceFresh.y) - 1.025f) < 1e-2f);

	std::cout << "[PASS] TestGenericMultiOctaveWater\n";
}

static void TestMeshletDebugColor()
{
	for (uint32_t i = 0; i < 100; ++i)
	{
		glm::vec4 c = MeshletBuilder::GetMeshletDebugColor(i);
		assert(c.r >= 0.0f && c.r <= 1.0f);
		assert(c.g >= 0.0f && c.g <= 1.0f);
		assert(c.b >= 0.0f && c.b <= 1.0f);
		assert(c.a == 1.0f);

		assert(glm::length(glm::vec3(c)) > 0.5f);

		glm::vec4 nextC = MeshletBuilder::GetMeshletDebugColor(i + 1);
		float diff = glm::distance(glm::vec3(c), glm::vec3(nextC));
		assert(diff > 0.3f);
	}

	std::cout << "[PASS] TestMeshletDebugColor\n";
}

static void TestInfiniteOceanCameraSnap()
{
	WaterBodyComponent water;
	water.Type = WaterBodyComponent::WaterType::Ocean;
	water.WaveLength = 30.0f;
	water.WaveSteepness = 0.6f;

	std::vector<WaterMeshVertex> verts0, verts1;
	std::vector<uint32_t> idx0, idx1;

	WaterSimulation::GenerateOceanCameraCenteredMesh(water, glm::vec3(0.0f), 2.0f, 100.0f, 2000.0f, 16, 8, 32, 1.0f, verts0, idx0);
	assert(!verts0.empty());
	assert(!idx0.empty());

	WaterSimulation::GenerateOceanCameraCenteredMesh(water, glm::vec3(0.8f, 0.0f, 0.4f), 2.0f, 100.0f, 2000.0f, 16, 8, 32, 1.0f, verts1, idx1);
	assert(verts0.size() == verts1.size());
	assert(std::abs(verts0[0].Position.x - verts1[0].Position.x) < 1e-4f);

	float maxRadius = 0.0f;
	for (const auto& v : verts0)
	{
		float r = std::hypot(v.Position.x, v.Position.z);
		maxRadius = std::max(maxRadius, r);
	}
	assert(maxRadius > 1800.0f);

	float foam = WaterSimulation::SampleWaveFoam(0.0f, 0.0f, 1.0f, water);
	assert(foam >= 0.0f && foam <= 1.0f);

	std::cout << "[PASS] TestInfiniteOceanCameraSnap\n";
}

static void TestWeatherVolumeBiomeBlending()
{
	WeatherSystemComponent globalWeather;
	globalWeather.CurrentWeather = WeatherSystemComponent::WeatherType::Clear;
	globalWeather.CloudCoverage = 0.1f;
	globalWeather.FogDensity = 0.0005f;

	std::vector<std::pair<glm::mat4, WeatherVolumeComponent>> volumes;
	WeatherVolumeComponent rainVol;
	rainVol.TargetWeather = WeatherSystemComponent::WeatherType::Rain;
	rainVol.Extents = glm::vec3(100.0f, 50.0f, 100.0f);
	rainVol.BlendDistance = 25.0f;
	rainVol.Weight = 1.0f;
	volumes.push_back({ glm::mat4(1.0f), rainVol });

	auto outside = WeatherSimulation::EvaluateLocalWeather(globalWeather, glm::vec3(300.0f, 0.0f, 0.0f), volumes, 0.0f);
	assert(outside.CloudCoverage < 0.2f);
	assert(outside.FogDensity < 0.001f);

	auto inside = WeatherSimulation::EvaluateLocalWeather(globalWeather, glm::vec3(0.0f, 0.0f, 0.0f), volumes, 0.0f);
	assert(inside.CloudCoverage > 0.6f);
	assert(inside.FogDensity > 0.003f);

	auto margin = WeatherSimulation::EvaluateLocalWeather(globalWeather, glm::vec3(115.0f, 0.0f, 0.0f), volumes, 0.0f);
	assert(margin.FogDensity > outside.FogDensity && margin.FogDensity < inside.FogDensity);

	assert(outside.PrecipitationIntensity < 0.05f);
	assert(outside.PrecipitationType == 0);
	assert(inside.PrecipitationIntensity > 0.5f);
	assert(inside.PrecipitationType == 1);
	assert(margin.PrecipitationIntensity > outside.PrecipitationIntensity && margin.PrecipitationIntensity < inside.PrecipitationIntensity);

	float shadowClear = WeatherSimulation::SampleCloudShadow(glm::vec3(0.0f), outside, 0.0f);
	float shadowRain = WeatherSimulation::SampleCloudShadow(glm::vec3(0.0f), inside, 0.0f);
	assert(shadowClear >= 0.95f);
	assert(shadowRain < shadowClear);

	std::cout << "[PASS] TestWeatherVolumeBiomeBlending\n";
}

static void TestNextGenComponentLayout()
{
	WaterBodyComponent water;
	assert(sizeof(water) == 48);
	assert(water.WaveSteepness == 0.5f);
	assert(water.WaveLength == 20.0f);

	WeatherSystemComponent weather;
	assert(sizeof(weather) == 48);
	assert(weather.CurrentWeather == WeatherSystemComponent::WeatherType::Clear);
	assert(weather.WindSpeed == 5.0f);

	WeatherVolumeComponent volume;
	assert(sizeof(volume) == 48);
	assert(volume.BlendDistance == 15.0f);
	assert(volume.TargetWeather == WeatherSystemComponent::WeatherType::Rain);

	std::cout << "[PASS] TestNextGenComponentLayout\n";
}

static void TestGpuMeshletFrustumAndConeCullingInvariants()
{
	// 1. High-resolution unit sphere via Mesh::CreateUnitSphere: prove backface cone culling culls 15%..65% with 0 frustum cull
	const Ref<Mesh> sphere = Mesh::CreateUnitSphere(2.0f, 32, 24);
	assert(sphere != nullptr);
	const auto& desc = sphere->GetDesc();
	const uint32_t vCount = sphere->GetVertexCount();
	const uint32_t stride = desc.Layout.GetStride(0);
	std::vector<glm::vec3> spherePos(vCount);
	for (uint32_t i = 0; i < vCount; ++i)
		std::memcpy(&spherePos[i], desc.VertexData.data() + i * stride, sizeof(glm::vec3));

	std::vector<GpuMeshlet> gpuMeshlets;
	std::vector<uint32_t> clusteredIndices;
	MeshletBuilder::BuildGpuMeshlets(spherePos, desc.Indices, gpuMeshlets, clusteredIndices, 64, 126);
	assert(!gpuMeshlets.empty());
	assert(clusteredIndices.size() == desc.Indices.size());

	const glm::vec3 camPos(0.0f, 0.0f, 10.0f);
	const glm::mat4 view = glm::lookAt(camPos, glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f));
	const glm::mat4 proj = glm::perspective(glm::radians(60.0f), 16.0f / 9.0f, 0.1f, 100.0f);
	const glm::mat4 vp = proj * view;

	auto extractPlanes = [](const glm::mat4& m, glm::vec4 out[6])
	{
		const glm::vec4 r0(m[0][0], m[1][0], m[2][0], m[3][0]);
		const glm::vec4 r1(m[0][1], m[1][1], m[2][1], m[3][1]);
		const glm::vec4 r2(m[0][2], m[1][2], m[2][2], m[3][2]);
		const glm::vec4 r3(m[0][3], m[1][3], m[2][3], m[3][3]);
		out[0] = r3 + r0;
		out[1] = r3 - r0;
		out[2] = r3 + r1;
		out[3] = r3 - r1;
		out[4] = r3 + r2;
		out[5] = r3 - r2;
		for (int i = 0; i < 6; ++i)
		{
			const float len = glm::length(glm::vec3(out[i]));
			if (len > 1e-6f) out[i] /= len;
		}
	};
	glm::vec4 planes[6];
	extractPlanes(vp, planes);

	std::vector<uint32_t> visible;
	const MeshletCullStats statsFront = MeshletBuilder::CullMeshletsCpu(
		gpuMeshlets, glm::mat4(1.0f), planes, camPos, visible, true, true);
	assert(statsFront.FrustumCulledClusters == 0u);
	assert(statsFront.ConeCulledClusters > 0u);
	assert(statsFront.VisibleClusters > 0u);
	assert(statsFront.VisibleClusters + statsFront.ConeCulledClusters == statsFront.TotalClusters);
	const float coneRatio = static_cast<float>(statsFront.ConeCulledClusters) / static_cast<float>(statsFront.TotalClusters);
	std::cout << "  [diag] sphere total=" << statsFront.TotalClusters << " vis=" << statsFront.VisibleClusters
	          << " coneCulled=" << statsFront.ConeCulledClusters << " ratio=" << coneRatio << "\n";
	if (!(coneRatio >= 0.15f && coneRatio <= 0.65f)) { std::cerr << "FAIL coneRatio=" << coneRatio << "\n"; std::exit(1); }

	// 2. Move sphere completely behind camera: prove 100% frustum culling
	const glm::mat4 behindModel = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.0f, 30.0f));
	const MeshletCullStats statsBehind = MeshletBuilder::CullMeshletsCpu(
		gpuMeshlets, behindModel, planes, camPos, visible, true, true);
	assert(statsBehind.VisibleClusters == 0u);
	assert(statsBehind.FrustumCulledClusters == statsBehind.TotalClusters);

	// 3. Real engine character asset (mannequin.wmodel): build GPU meshlets and verify lossless clustering + culling
	Asset::WModelData mannequin;
	std::string err;
	assert(Asset::WModelIO::ReadFile("Engine/content/models/characters/mannequin.wmodel", mannequin, &err));
	std::vector<glm::vec3> mPositions;
	mPositions.reserve(mannequin.Vertices.size());
	for (const auto& v : mannequin.Vertices) mPositions.push_back(v.Position);
	std::vector<GpuMeshlet> manMeshlets;
	std::vector<uint32_t> manClusterIdx;
	MeshletBuilder::BuildGpuMeshlets(mPositions, mannequin.Indices, manMeshlets, manClusterIdx, 64, 126);
	assert(manMeshlets.size() >= 10u);
	assert(manClusterIdx.size() == mannequin.Indices.size());
	const MeshletCullStats manStats = MeshletBuilder::CullMeshletsCpu(
		manMeshlets, glm::mat4(1.0f), planes, camPos, visible, true, true);
	assert(manStats.VisibleClusters > 0u && manStats.VisibleClusters < manStats.TotalClusters);
	std::cout << "[PASS] TestGpuMeshletFrustumAndConeCullingInvariants (sphere cone cull="
	          << (coneRatio * 100.0f) << "%, mannequin clusters=" << manMeshlets.size()
	          << ", culled=" << manStats.ConeCulledClusters << ")\n";
}

static void TestDynamicMotionVectorAndCharacterShadingRoundTrip()
{
	const glm::mat4 view = glm::lookAt(glm::vec3(0.0f, 1.5f, 6.0f), glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f));
	const glm::mat4 proj = glm::perspective(glm::radians(50.0f), 16.0f / 9.0f, 0.1f, 100.0f);
	const glm::mat4 vp = proj * view;

	const glm::vec3 pPrev(0.0f, 1.0f, 0.0f);
	const glm::vec2 zeroVel = LightingPostProcessMath::ComputeDynamicMotionVectorUV(pPrev, pPrev, vp, vp);
	assert(glm::length(zeroVel) < 1e-6f);

	const glm::vec3 pCurr(0.6f, 1.0f, 0.0f);
	const glm::vec2 dynVel = LightingPostProcessMath::ComputeDynamicMotionVectorUV(pCurr, pPrev, vp, vp);
	assert(dynVel.x > 0.02f && std::fabs(dynVel.y) < 1e-4f);

	const MaterialShadingModel models[4] = {
		MaterialShadingModel::DefaultLit,
		MaterialShadingModel::SubsurfaceSkin,
		MaterialShadingModel::Eye,
		MaterialShadingModel::Hair,
	};
	for (MaterialShadingModel sm : models)
	{
		MaterialDesc m;
		m.Name = "CharacterModelCheck";
		m.ShadingModel = sm;
		m.BlendMode = MaterialBlendMode::Masked;
		m.AlphaCutoff = 0.42f;
		const std::string yaml = MaterialIO::Serialize(m, AssetId { 0xCAFEBABE12345678ull });
		MaterialDesc reloaded;
		std::string err;
		assert(MaterialIO::Parse(yaml, reloaded, &err).Success);
		assert(reloaded.ShadingModel == sm);
		assert(reloaded.BlendMode == MaterialBlendMode::Masked);
		assert(std::fabs(reloaded.AlphaCutoff - 0.42f) < 1e-5f);
	}
	std::cout << "[PASS] TestDynamicMotionVectorAndCharacterShadingRoundTrip\n";
}

static void TestSceneMeshletComponentCullingTelemetry()
{
	WorldContext ctx;
	Scene scene(ctx);
	Entity e = Entity::CreateEntity(&scene, "MeshletMannequin");
	auto& xf = e.AddComponent<TransformComponent>();
	xf.SetLocation(glm::vec3(0.0f, 0.0f, 0.0f));
	auto& mr = e.AddComponent<MeshRendererComponent>();
	mr.Mesh = AssetRef::FromPath("Engine/content/models/characters/mannequin.wmodel");
	auto& mc = e.AddComponent<MeshletComponent>();
	mc.Enabled = 1;
	mc.UseGpuCulling = 1;
	mc.MaxVertices = 64;
	mc.MaxTriangles = 126;

	const glm::vec3 camPos(0.0f, 1.0f, 5.0f);
	const glm::mat4 view = glm::lookAt(camPos, glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f));
	const glm::mat4 proj = glm::perspective(glm::radians(55.0f), 16.0f / 9.0f, 0.1f, 100.0f);
	const glm::mat4 vp = proj * view;
	glm::vec4 planes[6];
	{
		const glm::vec4 r0(vp[0][0], vp[1][0], vp[2][0], vp[3][0]);
		const glm::vec4 r1(vp[0][1], vp[1][1], vp[2][1], vp[3][1]);
		const glm::vec4 r2(vp[0][2], vp[1][2], vp[2][2], vp[3][2]);
		const glm::vec4 r3(vp[0][3], vp[1][3], vp[2][3], vp[3][3]);
		planes[0] = r3 + r0; planes[1] = r3 - r0;
		planes[2] = r3 + r1; planes[3] = r3 - r1;
		planes[4] = r3 + r2; planes[5] = r3 - r2;
		for (int i = 0; i < 6; ++i)
		{
			const float len = glm::length(glm::vec3(planes[i]));
			if (len > 1e-6f) planes[i] /= len;
		}
	}

	const MeshletCullStats frontStats = MeshletBuilder::EvaluateSceneMeshlets(scene, planes, camPos);
	assert(frontStats.TotalClusters >= 10u);
	assert(frontStats.VisibleClusters > 0u && frontStats.VisibleClusters < frontStats.TotalClusters);
	const auto& liveMc = scene.GetRegistry().get<MeshletComponent>(e);
	assert(liveMc.ClusterCount == frontStats.TotalClusters);
	assert(liveMc.VisibleClusterCount == frontStats.VisibleClusters);
	assert(liveMc.CulledClusterCount == frontStats.FrustumCulledClusters + frontStats.ConeCulledClusters);

	xf.SetLocation(glm::vec3(0.0f, 0.0f, 35.0f));
	const MeshletCullStats behindStats = MeshletBuilder::EvaluateSceneMeshlets(scene, planes, camPos);
	assert(behindStats.VisibleClusters == 0u);
	assert(behindStats.FrustumCulledClusters == behindStats.TotalClusters);
	assert(liveMc.VisibleClusterCount == 0u && liveMc.CulledClusterCount == liveMc.ClusterCount);
	std::cout << "[PASS] TestSceneMeshletComponentCullingTelemetry (clusters=" << liveMc.ClusterCount << ")\n";
}

int main()
{
	std::cout << "Starting World.NextGen3D tests...\n";
	TestMeshletClustering();
	TestWaterSimulationAndBuoyancy();
	TestWaterSurfaceMeshGeneration();
	TestWeatherSimulation();
	TestWeatherAtmosphereMapping();
	TestGenericContinuousSolarArc();
	TestGenericMultiOctaveWater();
	TestMeshletDebugColor();
	TestInfiniteOceanCameraSnap();
	TestWeatherVolumeBiomeBlending();
	TestNextGenComponentLayout();
	TestGpuMeshletFrustumAndConeCullingInvariants();
	TestDynamicMotionVectorAndCharacterShadingRoundTrip();
	TestSceneMeshletComponentCullingTelemetry();
	std::cout << "All World.NextGen3D tests passed successfully!\n";
	return 0;
}


