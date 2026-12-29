#include "World/Command/CommandHistory.h"
#include "World/Core/WorldContext.h"
#include "World/Environment/PCGBiome.h"
#include "World/Foliage/Foliage.h"
#include "World/Level/Authoring/LevelPackage.h"
#include "World/Level/PhysicsPainter.h"
#include "World/NavMesh/NavMesh.h"
#include "World/Scene/Scene.h"
#include "World/Scene/SceneSerializer.h"
#include "World/Terrain/Terrain.h"
#include "World/Terrain/TerrainRenderer.h"
#include "World/Utils/Paths.h"

#include <glm/gtc/matrix_transform.hpp>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <iostream>
#include <stdexcept>
#include <vector>

namespace fs = std::filesystem;
using namespace World;

namespace
{
	void Require(bool condition, const char* message)
	{
		if (!condition) throw std::runtime_error(message);
	}

	void TestMaterials(const fs::path& assets, const fs::path& scratch)
	{
		TerrainData terrain;
		Require(terrain.LoadFromFile((assets / "terrains/default.wterrain").string()), "load default terrain");
		Require(terrain.GetLayerCount() == 4, "four material slots");
		const auto weights = terrain.GetSplatmapBuffer();
		const auto x = terrain.GetWorldWidth() * 0.5f;
		const auto z = terrain.GetWorldHeight() * 0.5f;
		const auto radius = terrain.GetCellSize() * 3.0f;
		auto replacement = terrain.GetLayer(2);
		replacement.Name = "Fourth slot test";
		Require(terrain.AddLayer(replacement) == TerrainData::InvalidLayer && !terrain.RemoveLayer(0), "fixed channels");
		terrain.PaintLayer(x, z, radius, 4, 1.0f, TerrainBrushFalloff::Smooth);
		terrain.SetLayer(3, replacement);
		Require(terrain.GetSplatmapBuffer() == weights, "replace and invalid paint leave weights unchanged");
		terrain.PaintLayer(x, z, radius, 3, 1.0f, TerrainBrushFalloff::Smooth);
		Require(terrain.GetSplatmapBuffer() != weights, "fourth channel receives paint");
		const auto path = scratch / "slots.wterrain";
		Require(terrain.SaveToFile(path.string()), "write material slots");
		std::stringstream recovery;
		TerrainData recovered;
		Require(terrain.WriteToStream(recovery) && recovered.ReadFromStream(recovery)
			&& recovered.GetSplatmapBuffer() == terrain.GetSplatmapBuffer()
			&& recovered.GetLayer(3).Name == replacement.Name, "terrain recovery image");
		TerrainData loaded;
		Require(loaded.LoadFromFile(path.string()) && loaded.GetSplatmapBuffer() == terrain.GetSplatmapBuffer(),
			"independent terrain readback");
		for (uint32_t i = 0; i < 4; ++i)
		{
			const auto& a = loaded.GetLayer(i);
			const auto& b = terrain.GetLayer(i);
			Require(a.Name == b.Name && a.AlbedoTexture.Path == b.AlbedoTexture.Path
				&& a.AlbedoTexture.Identity == b.AlbedoTexture.Identity && a.NormalTexture.Path == b.NormalTexture.Path
				&& a.NormalTexture.Identity == b.NormalTexture.Identity && a.Roughness == b.Roughness
				&& a.Metallic == b.Metallic && a.Tiling == b.Tiling, "material round trip");
		}
		terrain.GetLayer(2).Name.assign(257, 'x');
		Require(!terrain.SaveToFile(path.string()) && loaded.LoadFromFile(path.string()), "bad material must not truncate file");
		fs::resize_file(path, fs::file_size(path) - 1);
		Require(!loaded.LoadFromFile(path.string()) && loaded.GetSplatmapBuffer() == terrain.GetSplatmapBuffer(),
			"truncated file must not replace live data");
		Require(!TerrainRenderer::GetOrCreateTerrainData(AssetRef::FromPath(path.generic_u8string())),
			"corrupt terrain must not become an editable blank substitute");
	}

	std::vector<glm::mat4> Positions(const FoliageData& data, bool generated)
	{
		std::vector<glm::mat4> result;
		for (const auto& chunk : data.GetChunks())
			for (const auto& instance : chunk.Instances)
				if ((instance.Params.y >= 0.5f) == generated) result.push_back(instance.Transform);
		return result;
	}

	void TestWorldTools(const fs::path& assets, const fs::path& scratch)
	{
		WorldContext context;
		Scene scene(context);
		Level::LevelPackage package;
		std::string error;
		if (!package.Load(assets / "scenes/PCGLivingAIShowcase.wlevel", &error))
			throw std::runtime_error("load PCGLivingAIShowcase: " + error);
		const auto* descriptor = package.FindEntity(983000000000000002ULL);
		Require(descriptor != nullptr, "find alpine terrain in the project level");
		if (SceneSerializer::AppendEntityYaml(scene, descriptor->DocumentYaml, &error) != 1)
			throw std::runtime_error("import alpine terrain entity: " + error);
		SceneSerializer::FinalizeEntityImport(scene);
		auto hub = scene.GetEntityByUUID(983000000000000002ULL);
		Require(hub.IsValid() && hub.HasComponent<BiomePCGComponent>(), "alpine scene generator");
		const auto& generator = hub.GetComponent<BiomePCGComponent>();
		const auto& transform = hub.GetComponent<TransformComponent>();
		TerrainData terrain;
		Require(terrain.LoadFromFile((assets / StringPool::Get().PathOf(
			hub.GetComponent<TerrainComponent>().TerrainAsset.Path)).string()), "load alpine terrain");
		const auto world = transform.GetLocalMatrix();
		const float cs = terrain.GetCellSize();
		const float radius = cs * 2.0f;
		glm::vec3 center(0.0f);
		float best = 0.0f;
		for (uint32_t z = 4; z + 4 < terrain.GetHeight(); ++z)
			for (uint32_t x = 4; x + 4 < terrain.GetWidth(); ++x)
			{
				if (terrain.IsHole(x, z)) continue;
				const float slope = std::abs(terrain.SampleNormal(x * cs, z * cs).x);
				if (slope > best) { best = slope; center = { x * cs, terrain.GetHeight(x, z), z * cs }; }
			}
		Require(best > 0.001f, "real slope required");
		const auto worldCenter = glm::vec3(world * glm::vec4(center, 1.0f));
		const PhysicsPaintSurface surfaces(scene);
		const auto candidates = PhysicsPainter::ScatterPoints(worldCenter, radius, 30, 0.0f, generator.Seed);
		size_t accepted = 0;
		float elevationChange = 0.0f;
		for (const auto& sample : candidates)
		{
			TerrainRaycastHit hit;
			if (!surfaces.Project(sample, radius, hit)) continue;
			const auto local = glm::vec3(glm::inverse(world) * glm::vec4(hit.Point, 1.0f));
			Require(std::abs(local.y - terrain.SampleHeight(local.x, local.z)) < 0.01f, "each drop hits the terrain");
			Require(glm::dot(hit.Normal, terrain.SampleNormal(local.x, local.z)) > 0.999f, "each drop uses its own normal");
			elevationChange = std::max(elevationChange, std::abs(hit.Point.y - worldCenter.y));
			++accepted;
		}
		Require(accepted > 1 && elevationChange > 0.01f, "stroke must traverse a real slope");

		for (float xScale : { 0.5f, 2.0f })
		{
			const auto matrix = glm::scale(world, glm::vec3(xScale, 1.0f, 1.0f));
			const auto origin = glm::vec3(matrix * glm::vec4(center, 1.0f));
			FoliageData trial;
			auto& type = trial.GetType(0);
			type.LayerMask = ~0u;
			type.SlopeLimit = { 0.0f, 90.0f };
			Require(trial.PaintFoliage(origin, radius, type.Density, 0, &terrain, matrix) > 0, "scaled terrain painting");
			const auto inside = trial.GetTotalInstanceCount();
			for (const auto& instance : Positions(trial, false))
			{
				const glm::vec3 point(instance[3]);
				const glm::vec3 local(glm::inverse(matrix) * instance[3]);
				Require(std::hypot(point.x - origin.x, point.z - origin.z) <= radius + 0.001f, "world brush footprint");
				Require(std::abs(local.y - terrain.SampleHeight(local.x, local.z)) < 0.01f, "scaled foliage height");
			}
			const auto outside = origin + glm::vec3(0.0f, 0.0f,
				center.z < terrain.GetWorldHeight() * 0.5f ? radius * 3.0f : -radius * 3.0f);
			const auto extra = trial.PaintFoliage(outside, radius, type.Density, 0, &terrain, matrix);
			Require(extra > 0 && trial.EraseFoliage(origin, radius, 0) == inside
				&& trial.GetTotalInstanceCount() == extra, "erase matches world-space preview and protects neighbors");
		}

		PCGGraphAsset graph;
		Require(graph.LoadFromFile((assets / StringPool::Get().PathOf(generator.RuleAsset.Path)).string()), "alpine rule graph");
		const auto validGraph = graph.ToYamlString();
		auto invalidGraph = validGraph;
		const auto layerTag = invalidGraph.find("Layers:");
		Require(layerTag != std::string::npos, "real graph contains layers");
		invalidGraph.replace(layerTag, 7, "BrokenLayers:");
		Require(!graph.FromYamlString(invalidGraph) && graph.ToYamlString() == validGraph,
			"malformed graph preserves previous valid binding");
		const auto savedGraph = scratch / "roundtrip.wpcggraph";
		PCGGraphAsset reopened;
		Require(graph.SaveToFile(savedGraph.string()) && reopened.LoadFromFile(savedGraph.string())
			&& reopened.ToYamlString() == validGraph, "graph written and decoded independently");
		Require(!graph.SaveToFile(scratch.string()) && fs::is_directory(scratch),
			"failed graph replacement must be reported");
		PCGBiomeGenerator::GetMutableRuleGraph() = graph.RuleGraph;
		std::vector<PCGSpawnPoint> points;
		PCGBiomeGenerator::GenerateBiomePoints(terrain, generator, points, world, nullptr, 6.0f, &graph.RuleGraph);
		Require(points.size() > 16, "real graph must provide both sparse and dense previews");
		FoliageData foliage;
		Require(foliage.LoadFromFile((assets / StringPool::Get().PathOf(
			hub.GetComponent<FoliageComponent>().FoliageAsset.Path)).string()), "load authored foliage");
		const auto paletteFile = scratch / "palette.wfoliage";
		const auto format = [&]() {
			std::ifstream in(paletteFile, std::ios::binary);
			in.seekg(sizeof(uint32_t));
			uint32_t version = 0;
			in.read(reinterpret_cast<char*>(&version), sizeof(version));
			return in ? version : 0u;
		};
		Require(foliage.SaveToFile(paletteFile.string()) && format() == 2, "original palette remains v2");
		auto edited = foliage;
		auto& style = edited.GetType(0);
		style.BendingStiffness = style.BendingStiffness * 1.5f;
		style.BendingRecovery = style.BendingRecovery * 0.5f;
		style.EnablePhysicalInteraction = !style.EnablePhysicalInteraction;
		FoliageData decoded;
		Require(edited.SaveToFile(paletteFile.string()) && format() == 3 && decoded.LoadFromFile(paletteFile.string())
			&& decoded.GetType(0).BendingStiffness == style.BendingStiffness
			&& decoded.GetType(0).BendingRecovery == style.BendingRecovery
			&& decoded.GetType(0).EnablePhysicalInteraction == style.EnablePhysicalInteraction
			&& Positions(decoded, false) == Positions(foliage, false) && Positions(decoded, true) == Positions(foliage, true),
			"v3 retains authored interaction settings and every original instance");
		std::stringstream recovery;
		Require(edited.WriteToStream(recovery) && decoded.ReadFromStream(recovery)
			&& decoded.GetType(0).BendingRecovery == style.BendingRecovery, "foliage recovery image");
		auto& grass = foliage.GetType(0);
		grass.LayerMask = ~0u;
		grass.SlopeLimit = { 0.0f, 90.0f };
		foliage.PaintFoliage(worldCenter, radius, grass.Density, 0, &terrain, world);
		const auto manual = Positions(foliage, false);
		Require(!manual.empty(), "hand-painted control specimens");
		for (size_t n = 1; n <= 17; ++n)
		{
			const std::vector<PCGSpawnPoint> preview(points.begin(), points.begin() + n);
			Require(PCGBiomeGenerator::BakeFoliage(preview, foliage, 1.0f, PCGFoliageBakeMode::ReplaceGenerated) == n, "first bake");
			const auto first = Positions(foliage, true);
			Require(first.size() == n, "old generated instances replaced");
			Require(PCGBiomeGenerator::BakeFoliage(preview, foliage, 1.0f, PCGFoliageBakeMode::ReplaceGenerated) == n
				&& Positions(foliage, true) == first && Positions(foliage, false) == manual, "repeat must be idempotent");
			Require(PCGBiomeGenerator::BakeFoliage({}, foliage, 1.0f, PCGFoliageBakeMode::ReplaceGenerated) == 0
				&& Positions(foliage, true) == first, "empty preview cannot clear");
			Require(PCGBiomeGenerator::BakeFoliage(preview, foliage, 1.0f, PCGFoliageBakeMode::Append) == n
				&& foliage.GetPCGInstanceCount() == n * 2, "append must be explicit");
		}
		const auto saved = scratch / "independent.wfoliage";
		FoliageData reloaded;
		Require(foliage.SaveToFile(saved.string()) && reloaded.LoadFromFile(saved.string())
			&& Positions(reloaded, false) == manual && Positions(reloaded, true) == Positions(foliage, true),
			"foliage asset independent reload");

		auto painted = Entity::CreateEntity(&scene, "Renamed prop");
		const uint64_t id = painted.GetComponent<UUIDComponent>().ID;
		painted.AddComponent<TransformComponent>().SetLocation(worldCenter);
		painted.AddComponent<PhysicsPaintSourceComponent>().Batch = id;
		auto unrelated = Entity::CreateEntity(&scene, "Painted_HandBuilt");
		const auto origin = scratch / "painted.entity";
		Require(SceneSerializer::SerializeEntityDocument(painted, origin), "write physics source");
		Scene loaded(context);
		Require(SceneSerializer::AppendEntityDocument(loaded, origin) == 1, "load physics source");
		Require(loaded.GetEntityByUUID(id).GetComponent<PhysicsPaintSourceComponent>().Batch == id, "persistent batch");
		CompoundCommand clear("Clear Physics Brush Batch");
		clear.AddCommand(std::make_unique<EntityDestroyCommand>(painted));
		clear.Execute();
		Require(!scene.GetEntityByUUID(id).IsValid() && unrelated.IsValid(), "clear intended source only");
		clear.Undo();
		Require(scene.GetEntityByUUID(id).GetComponent<PhysicsPaintSourceComponent>().Batch == id
			&& unrelated.IsValid(), "undo restores complete source");
	}
}

int main(int argc, char** argv)
{
	try
	{
		const auto root = argc > 1 ? fs::path(argv[1]) : fs::path(__FILE__).parent_path().parent_path().parent_path() / "templates/project-example";
		const auto assets = root / "assets";
		Paths::SetProjectDirOverride(root);
		Paths::SetAssetRootOverride(assets);
		const auto scratch = fs::temp_directory_path() / ("we-world-authoring-" + std::to_string(static_cast<uint64_t>(UUID{})));
		Require(fs::create_directory(scratch), "isolated scratch directory");
		TestMaterials(assets, scratch);
		TestWorldTools(assets, scratch);
		NavMesh nav;
		Require(nav.LoadFromFile((assets / "scenes/3DTest.wnavmesh").string()), "load real navigation mesh");
		Require(!nav.SaveToFile(scratch.string()) && fs::is_directory(scratch), "failed nav write must be reported");
		const auto output = scratch / "scene.wnavmesh";
		NavMesh loaded;
		Require(nav.SaveToFile(output.string()) && loaded.LoadFromFile(output.string())
			&& loaded.GetPolygonCount() == nav.GetPolygonCount() && loaded.GetVertexCount() == nav.GetVertexCount(),
			"navigation mesh round trip");
		fs::remove_all(scratch);
		std::cout << "World authoring safety checks passed for " << root << '\n';
		return 0;
	}
	catch (const std::exception& error)
	{
		std::cerr << "World authoring test failed: " << error.what() << '\n';
		return 1;
	}
}
