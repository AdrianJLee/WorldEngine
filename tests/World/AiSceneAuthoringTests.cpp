#include "World/Ai/SceneAuthoring.h"
#include "World/Ai/ChangesetTracker.h"
#include "World/Ai/CommandRegistry.h"
#include "World/Physics/ClothSystem.h"
#include "World/Scene/Components.h"
#include "World/Scene/Entity.h"
#include "World/Utils/Paths.h"
#include "World/WUI/WuiJson.h"

#include <cstdio>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>

struct CheckFailure {};

#define CHECK(expr) \
	do { \
		if (!(expr)) { \
			std::fprintf(stderr, "[FAIL] %s:%d: %s\n", __FILE__, __LINE__, #expr); \
			throw CheckFailure{}; \
		} \
	} while (false)

namespace fs = std::filesystem;

static void TestClothCommands(const fs::path& project)
{
	using namespace World;
	using namespace World::Ai;
	using namespace World::Wui;
	using Args = std::map<std::string, std::string>;
	auto& registry = CommandRegistry::Get();
	for (const auto* command : { "cloth.stats", "cloth.raycast", "cloth.grab", "cloth.release",
		"cloth.cut", "cloth.pause", "cloth.step", "cloth.reset", "cloth.preview" })
	{
		const auto* desc = registry.GetDescriptor(command);
		CHECK(desc && JsonValue::Parse(desc->paramsSchema, nullptr).has_value());
		const bool read = desc->name == "cloth.stats" || desc->name == "cloth.raycast";
		CHECK(desc->effect == (read ? CommandEffect::Read : CommandEffect::Exec));
	}
	auto run = [&](const char* command, Args args = {}, bool expectSuccess = true)
	{
		args.emplace("name", "ControlCurtain");
		args.emplace("root", project.string());
		std::string out, error;
		const bool ok = registry.Dispatch(command, args, out, error);
		if (ok != expectSuccess) std::fprintf(stderr, "%s: %s\n", command, error.c_str());
		CHECK(ok == expectSuccess);
		if (!ok) CHECK(!error.empty());
		return out;
	};
	auto query = [&](const char* command, Args args = {})
	{
		auto json = JsonValue::Parse(run(command, std::move(args)), nullptr);
		CHECK(json && json->type == JsonValue::Type::Object);
		return *json;
	};
	auto field = [](const JsonValue& json, const char* key) -> const JsonValue&
	{
		const auto* value = json.Find(key);
		CHECK(value != nullptr);
		return *value;
	};
	const auto source = fs::absolute("templates/project-example/assets/cloth/curtain.wcloth");
	fs::create_directories(project / "assets" / "cloth");
	CHECK(fs::copy_file(source, project / "assets" / "cloth" / "curtain.wcloth"));
	Asset::ClothAsset asset;
	CHECK(Asset::ClothAssetIO::ReadFile(source.generic_u8string(), asset));

	run("scene.create_level", { { "path", "ClothControl" }, { "id", "ClothControl" } });
	run("scene.create_entity");
	run("scene.add_component", { { "component", "Cloth" } });
	run("scene.add_component", { { "component", "ClothInteraction" } });
	run("scene.add_component", { { "component", "ClothDamage" } });
	run("scene.set", { { "component", "ClothDamage" }, { "property", "GrabRadius" }, { "value", "0.081" } });
	run("scene.set", { { "component", "ClothDamage" }, { "property", "GrabResistance" }, { "value", "0" } }, false);
	auto setDamage = [&](const char* field, const char* value, bool valid = true)
	{
		run("scene.set", { { "component", "ClothDamage" }, { "property", field }, { "value", value } }, valid);
	};
	for (const auto* key : { "AutoPerformance", "FragmentSleep", "SimplifyMesh", "RecycleDust" })
	{
		setDamage(key, "0");
		setDamage(key, "2", false);
	}
	setDamage("FragmentSleep", "1");
	setDamage("WakeSensitivity", "5");
	setDamage("WakeSensitivity", "0.099", false);
	setDamage("MinCutDetail", "0.02");
	setDamage("MinCutDetail", "0.021", false);
	setDamage("DustDelay", "0");
	setDamage("DustDelay", "61", false);
	setDamage("InteractionPriority", "0.25");
	setDamage("InteractionPriority", "0", false);
	run("scene.set", { { "component", "ClothComponent" }, { "property", "Fabric" }, { "value", "cloth/curtain.wcloth" } });
	run("scene.set", { { "component", "ClothInteractionComponent" }, { "property", "Cutting" }, { "value", "1" } });
	run("scene.set", { { "component", "ClothInteraction" }, { "property", "Cutting" }, { "value", "256" } }, false);
	run("scene.set", { { "component", "ClothInteraction" }, { "property", "Substeps" }, { "value", "0" } }, false);
	run("scene.set", { { "component", "Cloth" }, { "property", "Width" }, { "value", "nan" } }, false);
	auto& authoring = SceneAuthoring::Get();
	auto owner = authoring.ResolveEntity({ { "name", "ControlCurtain" } }, nullptr);
	CHECK(owner.IsValid() && owner.GetComponent<ClothInteractionComponent>().Cutting == 1);
	CHECK(std::abs(owner.GetComponent<ClothDamageComponent>().GrabRadius - .081f) < 1e-6f);
	auto& damage = owner.GetComponent<ClothDamageComponent>();
	CHECK(!damage.AutoPerformance && damage.FragmentSleep && !damage.SimplifyMesh && !damage.RecycleDust);
	CHECK(damage.WakeSensitivity == 5.f && damage.MinCutDetail == .02f &&
		damage.DustDelay == 0.f && damage.InteractionPriority == .25f);
	damage.SimplifyMesh = 1;
	damage.DustDelay = 7.5f;
	CHECK(owner.GetComponent<ClothComponent>().Fabric.Path == AssetRef::FromPath("cloth/curtain.wcloth").Path);
	owner.GetComponent<ClothInteractionComponent>().Friction = 0.625f;
	const auto before = query("scene.get");
	const auto& components = field(before, "components");
	const auto& damageFields = field(components, "World::ClothDamageComponent");
	CHECK(field(damageFields, "SimplifyMesh").AsNumber() == 1 && field(damageFields, "DustDelay").AsNumber() == 7.5);
	CHECK(field(field(components, "World::ClothInteractionComponent"), "Friction").AsNumber() == 0.625);
	const auto uuid = field(before, "uuid").AsString();
	CHECK(!uuid.empty());
	run("scene.save");
	authoring.Close();
	std::string error;
	CHECK(authoring.Open("ClothControl", &error));
	const auto reloaded = query("scene.get");
	CHECK(field(reloaded, "uuid").AsString() == uuid);
	const auto& restored = field(reloaded, "components");
	for (const char* component : { "World::ClothComponent", "World::ClothInteractionComponent", "World::ClothDamageComponent" })
		CHECK(field(restored, component).Dump() == field(components, component).Dump());

	run("cloth.preview", { { "enabled", "true" } });
	run("cloth.pause", { { "paused", "1" } });
	const auto i = asset.Indices.size() / 6 * 3;
	const auto vertex = asset.Indices[i];
	const auto index = std::to_string(vertex);
	const auto p = asset.Vertices[vertex].Position;
	const auto q = asset.Vertices[asset.Indices[i + 1]].Position;
	const auto r = asset.Vertices[asset.Indices[i + 2]].Position;
	const auto travel = glm::distance(p, q);
	auto lo = p, hi = p;
	for (const auto& v : asset.Vertices) { lo = glm::min(lo, v.Position); hi = glm::max(hi, v.Position); }
	const auto reach = hi.z - lo.z + asset.Fabric.Thickness;
	auto position = [](const glm::vec3& v)
	{
		return std::to_string(v.x) + "," + std::to_string(v.y) + "," + std::to_string(v.z);
	};
	const auto sample = query("cloth.stats", { { "uuid", uuid }, { "vertex", index } });
	CHECK(field(sample, "ready").AsBool() && field(sample, "paused").AsBool());
	CHECK(field(sample, "vertices").AsNumber() == asset.Vertices.size());
	CHECK(field(sample, "pin").AsNumber() == 0.0);
	const auto rayOrigin = 0.75f * p + 0.125f * (q + r) + glm::vec3(0, 0, reach);
	const auto ray = query("cloth.raycast", { { "origin", position(rayOrigin) }, { "direction", "0,0,-1" } });
	CHECK(field(ray, "hit").AsBool() && field(ray, "vertex").AsNumber() == vertex);
	CHECK(std::abs(field(ray, "distance").AsNumber() - reach) < 1.e-4);
	run("cloth.grab", { { "vertex", index }, { "target", "0,nan,0" } }, false);
	run("cloth.stats", { { "handle", "invalid" } }, false);
	run("cloth.stats", { { "vertex", std::to_string(asset.Vertices.size()) } }, false);
	const auto target = p + glm::vec3(0.f, 0.f, travel);
	run("cloth.grab", { { "vertex", index }, { "target", position(target) } });
	run("cloth.step");
	const auto moved = query("cloth.stats", { { "vertex", index } });
	const auto& xyz = field(moved, "position").Array;
	// The pointer is a spring target, not a prescribed vertex position.
	// Compare the published command result with the solved scene, and
	// separately check that the patch moved in the requested direction.
	auto live = authoring.ResolveEntity({ { "name", "ControlCurtain" } }, nullptr);
	CHECK(live.IsValid());
	const auto* frame = ClothSystem::GetFrame(*authoring.GetScene(),live);
	CHECK(frame && frame->Positions.size() == asset.Vertices.size() && xyz.size() == 3);
	const auto& solved = frame->Positions[vertex];
	for (int axis = 0; axis < 3; ++axis)
		CHECK(std::abs(xyz[axis].AsNumber() - solved[axis]) < 1.e-5);
	CHECK(solved.z > p.z && std::abs(solved.z - target.z) < .5f * travel);
	CHECK(!field(moved,"gripSlipped").AsBool() && field(moved,"tornLength").AsNumber() == 0);
	CHECK(field(moved,"layerContacts").AsNumber() == 0);
	CHECK(field(moved, "paused").AsBool() && field(moved, "maxSpeed").AsNumber() > 0);
	run("cloth.release");
	run("cloth.reset");
	const float y = glm::mix(lo.y, hi.y, 0.463f), z = 0.5f * (lo.z + hi.z);
	const auto cut = query("cloth.cut", {
		{ "from", position({ lo.x - reach, y, z }) }, { "to", position({ hi.x + reach, y, z }) }, { "radius", std::to_string(reach) }
	});
	const auto split = query("cloth.stats");
	CHECK(field(cut, "segments").AsNumber() > 0);
	CHECK(field(split, "cutSegments").AsNumber() == field(cut, "segments").AsNumber());
	CHECK(field(split, "topologyRevision").AsNumber() > field(moved, "topologyRevision").AsNumber());
	CHECK(field(split, "triangles").AsNumber() > asset.Indices.size() / 3);
	run("cloth.reset");
	const auto reset = query("cloth.stats");
	CHECK(field(reset, "triangles").AsNumber() == asset.Indices.size() / 3 && field(reset, "cutSegments").AsNumber() == 0);
	CHECK(!authoring.IsDirty());
}

int main() try
{
	using namespace World;
	using namespace World::Ai;
	using namespace World::Wui;

	std::printf("Running WorldAiSceneAuthoringTests...\n");

	const fs::path tempProj = fs::current_path() / "build" / "tmp_test_ai_scene_authoring";
	std::error_code ec;
	fs::remove_all(tempProj, ec);
	fs::create_directories(tempProj / "assets" / "scenes", ec);
	fs::create_directories(tempProj / "assets" / "scripts" / "systems", ec);
	{
		std::ofstream f(tempProj / "project.we.yaml");
		f << "id: SceneAuthoringTest\nname: SceneAuthoringTest\nversion: 1.0.0\n"
		  << "content_root: assets\nstart_scene: scenes/AiAuthored.wlevel\n";
	}

	Paths::SetProjectDirOverride(tempProj);

	auto& registry = CommandRegistry::Get();
	CHECK(registry.HasCommand("scene.create_level"));
	CHECK(registry.HasCommand("scene.open"));
	CHECK(registry.HasCommand("scene.save"));
	CHECK(registry.HasCommand("scene.create_entity"));
	CHECK(registry.HasCommand("scene.get"));
	CHECK(registry.HasCommand("scene.set"));
	CHECK(registry.HasCommand("scene.add_component"));
	CHECK(registry.HasCommand("scene.delete_entity"));
	CHECK(registry.HasCommand("changeset.stage_write"));

	auto dispatch = [&](const std::string& cmd, std::map<std::string, std::string> args, std::string& out) -> bool
	{
		std::string error;
		args["root"] = tempProj.string();
		const bool ok = registry.Dispatch(cmd, args, out, error);
		if (!ok)
			std::fprintf(stderr, "[cmd] %s failed: %s\n", cmd.c_str(), error.c_str());
		return ok;
	};

	{
		std::string out;
		CHECK(dispatch("scene.create_level", { { "path", "AiAuthored" }, { "id", "AiAuthored" } }, out));
		CHECK(fs::exists(tempProj / "assets" / "scenes" / "AiAuthored.wlevel"));
		CHECK(fs::exists(tempProj / "assets" / "levels" / "AiAuthored" / "entities"));

		auto json = JsonValue::Parse(out, nullptr);
		CHECK(json.has_value());
		CHECK(json->Find("entity_count")->AsNumber() > 0);
	}

	std::string heroHandle;
	{
		std::string out;
		CHECK(dispatch("scene.create_entity",
			{ { "name", "Hero" }, { "location", "1,2,3" }, { "scale", "1,1,1" } }, out));
		auto json = JsonValue::Parse(out, nullptr);
		CHECK(json.has_value());
		heroHandle = std::to_string(static_cast<int>(json->Find("handle")->AsNumber()));
		CHECK(!heroHandle.empty());

		CHECK(dispatch("scene.add_component", { { "handle", heroHandle }, { "component", "HealthComponent" } }, out));
		CHECK(dispatch("scene.set",
			{ { "handle", heroHandle }, { "component", "HealthComponent" }, { "property", "CurrentHealth" }, { "value", "42" } }, out));
		CHECK(dispatch("scene.set",
			{ { "handle", heroHandle }, { "component", "HealthComponent" }, { "property", "MaxHealth" }, { "value", "120" } }, out));

		CHECK(dispatch("scene.get", { { "handle", heroHandle } }, out));
		auto got = JsonValue::Parse(out, nullptr);
		CHECK(got.has_value());
		const auto* components = got->Find("components");
		CHECK(components != nullptr);
		const auto* health = components->Find("World::HealthComponent");
		CHECK(health != nullptr);
		CHECK(health->Find("CurrentHealth")->AsNumber() == 42.0);
		CHECK(health->Find("MaxHealth")->AsNumber() == 120.0);
		const auto* transform = components->Find("World::TransformComponent");
		CHECK(transform != nullptr);
		const auto* location = transform->Find("Location");
		CHECK(location != nullptr && location->type == JsonValue::Type::Array && location->Array.size() == 3);
		CHECK(location->Array[0].AsNumber() == 1.0);
		CHECK(location->Array[1].AsNumber() == 2.0);
		CHECK(location->Array[2].AsNumber() == 3.0);
	}

	{
		std::string out;
		CHECK(dispatch("scene.save", {}, out));
		bool foundHeroFile = false;
		for (const auto& entry : fs::recursive_directory_iterator(tempProj / "assets" / "levels" / "AiAuthored"))
		{
			if (!entry.is_regular_file() || entry.path().extension() != ".entity")
				continue;
			std::ifstream f(entry.path());
			const std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
			if (text.find("Hero") != std::string::npos)
			{
				foundHeroFile = true;
				CHECK(text.find("HealthComponent") != std::string::npos);
				CHECK(text.find("42") != std::string::npos);
			}
		}
		CHECK(foundHeroFile);
	}

	{
		SceneAuthoring::Get().Close();
		std::string error;
		CHECK(SceneAuthoring::Get().Open("AiAuthored", &error));

		std::string out;
		CHECK(dispatch("scene.get", { { "name", "Hero" } }, out));
		auto got = JsonValue::Parse(out, nullptr);
		CHECK(got.has_value());
		const auto* components = got->Find("components");
		const auto* health = components->Find("World::HealthComponent");
		CHECK(health != nullptr);
		CHECK(health->Find("CurrentHealth")->AsNumber() == 42.0);
		CHECK(health->Find("MaxHealth")->AsNumber() == 120.0);
		const auto* location = components->Find("World::TransformComponent")->Find("Location");
		CHECK(location->Array[1].AsNumber() == 2.0);
	}

	{
		std::string out;
		CHECK(dispatch("scene.delete_entity", { { "name", "Hero" } }, out));
		CHECK(dispatch("scene.save", {}, out));
		SceneAuthoring::Get().Close();
		std::string error;
		CHECK(SceneAuthoring::Get().Open("AiAuthored", &error));
		CHECK(dispatch("scene.list", {}, out));
		CHECK(out.find("\"name\":\"Hero\"") == std::string::npos);
	}

	{
		auto& tracker = ChangesetTracker::Get();
		const std::string csId = tracker.BeginChangeset(tempProj.string(), "gameplay_programmer", "round-trip script");
		CHECK(!csId.empty());

		const std::string scriptPath = "assets/scripts/systems/RoundTrip.luau";
		const std::string scriptCode =
			"-- round trip\nlocal M = {}\nfunction M.Update(dt)\n  -- no-op\nend\nreturn M\n";

		std::string out;
		CHECK(dispatch("changeset.stage_write",
			{ { "id", csId }, { "path", scriptPath }, { "content", scriptCode } }, out));
		CHECK(fs::exists(tempProj / scriptPath));

		std::string diff;
		CHECK(dispatch("changeset.diff", { { "id", csId } }, diff));
		CHECK(diff.find("RoundTrip.luau") != std::string::npos);

		CHECK(dispatch("changeset.revert", { { "id", csId } }, out));
		CHECK(!fs::exists(tempProj / scriptPath));
	}

	{
		auto& tracker = ChangesetTracker::Get();
		const std::string csId = tracker.BeginChangeset(tempProj.string(), "gameplay_programmer", "escape attempt");
		std::map<std::string, std::string> args = {
			{ "id", csId }, { "path", "../../Windows/System32/evil.txt" }, { "content", "x" }
		};
		std::string out;
		CHECK(!dispatch("changeset.stage_write", args, out));
	}

	// 8. High-level scene.spawn_* authoring commands + round-trip save & reload
	{
		std::string out;
		CHECK(dispatch("scene.spawn_whitebox",
			{ { "name", "ArenaRamp" }, { "shape", "Wedge" }, { "location", "4,1,-2" }, { "scale", "6,2,4" }, { "color", "#38BDF8FF" }, { "collider", "true" } }, out));
		CHECK(dispatch("scene.spawn_sprite2d",
			{ { "name", "RogueBoss" }, { "texture", "textures/enemy.png" }, { "location", "-3,5,0" }, { "scale", "2,2,1" }, { "sorting_order", "15" }, { "collider", "dynamic" } }, out));
		CHECK(dispatch("scene.spawn_tilemap2d",
			{ { "name", "DungeonGrid" }, { "width", "12" }, { "height", "8" }, { "cell_size", "1.0" }, { "fill_tile", "1" }, { "border_tile", "2" } }, out));
		CHECK(dispatch("scene.spawn_light",
			{ { "name", "Torch2D" }, { "type", "point2d" }, { "location", "2,3,0" }, { "color", "#F59E0BFF" }, { "intensity", "2.5" }, { "radius", "8.0" } }, out));
		CHECK(dispatch("scene.spawn_light",
			{ { "name", "Sun3D" }, { "type", "directional" }, { "color", "#FFF8E7FF" }, { "intensity", "1.5" }, { "direction", "-0.4,-0.9,0.3" }, { "cast_shadow", "true" } }, out));
		CHECK(dispatch("scene.spawn_light",
			{ { "name", "StreetSpot" }, { "type", "spot" }, { "location", "0,6,2" }, { "color", "#FED7AAFF" }, { "intensity", "3.0" }, { "radius", "18.0" }, { "angles", "25,45" }, { "cast_shadow", "true" } }, out));
		CHECK(dispatch("scene.spawn_light",
			{ { "name", "WindowSoftbox" }, { "type", "area" }, { "location", "3,2,0" }, { "color", "#E0F2FEFF" }, { "intensity", "6.0" }, { "dimensions", "3.5,2.0" }, { "shape", "rect" }, { "cast_shadow", "true" } }, out));
		CHECK(dispatch("scene.spawn_light",
			{ { "name", "CourtyardReflection" }, { "type", "reflection_probe" }, { "location", "0,3,0" }, { "extents", "16,8,16" }, { "blend_distance", "3.0" }, { "intensity", "1.0" } }, out));
		CHECK(dispatch("scene.spawn_light",
			{ { "name", "IndoorGI" }, { "type", "gi_probe" }, { "location", "0,4,0" }, { "extents", "24,10,24" }, { "blend_distance", "4.0" }, { "grid", "8,4,8" }, { "intensity", "1.25" } }, out));
		CHECK(dispatch("scene.spawn_light",
			{ { "name", "AtmosphereFog" }, { "type", "volumetric_fog" }, { "location", "0,0,0" }, { "color", "#E2E8F0FF" }, { "density", "0.02" }, { "radius", "90.0" }, { "anisotropy", "0.65" } }, out));
		CHECK(dispatch("scene.spawn_light",
			{ { "name", "CinematicTone" }, { "type", "lighting_settings" }, { "exposure", "0.2" }, { "ao_intensity", "1.2" }, { "bloom_intensity", "0.08" } }, out));

		CHECK(dispatch("scene.save", {}, out));
		CHECK(fs::exists(tempProj / "assets" / "tilemaps" / "DungeonGrid.wtilemap"));

		SceneAuthoring::Get().Close();
		std::string error;
		CHECK(SceneAuthoring::Get().Open("AiAuthored", &error));

		CHECK(dispatch("scene.get", { { "name", "ArenaRamp" } }, out));
		CHECK(out.find("World::WhiteboxComponent") != std::string::npos);

		CHECK(dispatch("scene.get", { { "name", "RogueBoss" } }, out));
		CHECK(out.find("World::SpriteComponent") != std::string::npos);
		CHECK(out.find("World::RigidBody2DComponent") != std::string::npos);

		CHECK(dispatch("scene.get", { { "name", "DungeonGrid" } }, out));
		CHECK(out.find("World::TilemapComponent") != std::string::npos);

		CHECK(dispatch("scene.get", { { "name", "Torch2D" } }, out));
		CHECK(out.find("World::PointLight2DComponent") != std::string::npos);

		CHECK(dispatch("scene.get", { { "name", "Sun3D" } }, out));
		CHECK(out.find("World::DirectionalLightComponent") != std::string::npos);

		CHECK(dispatch("scene.get", { { "name", "StreetSpot" } }, out));
		CHECK(out.find("World::SpotLight3DComponent") != std::string::npos);

		CHECK(dispatch("scene.get", { { "name", "WindowSoftbox" } }, out));
		CHECK(out.find("World::AreaLightComponent") != std::string::npos);

		CHECK(dispatch("scene.get", { { "name", "CourtyardReflection" } }, out));
		CHECK(out.find("World::ReflectionProbeComponent") != std::string::npos);

		CHECK(dispatch("scene.get", { { "name", "IndoorGI" } }, out));
		CHECK(out.find("World::GIProbeVolumeComponent") != std::string::npos);

		CHECK(dispatch("scene.get", { { "name", "AtmosphereFog" } }, out));
		CHECK(out.find("World::VolumetricFogComponent") != std::string::npos);

		CHECK(dispatch("scene.get", { { "name", "CinematicTone" } }, out));
		CHECK(out.find("World::LightingSettingsComponent") != std::string::npos);
	}

	SceneAuthoring::Get().Close();
	TestClothCommands(tempProj);
	SceneAuthoring::Get().Close();
	fs::remove_all(tempProj, ec);

	std::printf("WorldAiSceneAuthoringTests PASSED.\n");
	return 0;
}
catch (const CheckFailure&)
{
	// Close the active preview while the scene services are still alive.
	// std::exit would leave the scene to the DLL's static destructors.
	World::Ai::SceneAuthoring::Get().Close();
	return 1;
}
