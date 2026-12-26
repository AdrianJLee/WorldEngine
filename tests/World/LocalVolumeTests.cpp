#include "World/Asset/WModelIO.h"
#include "World/Core/WorldContext.h"
#include "World/Level/Authoring/LevelPackage.h"
#include "World/Physics/Deformation/LocalVolume.h"
#include "World/Scene/Components.h"
#include "World/Scene/Entity.h"
#include "World/Scene/Scene.h"
#include "World/Utils/Paths.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <glm/glm.hpp>

namespace
{
	using namespace World;
	namespace fs = std::filesystem;
	using Volume = LocalVolumeSystem;
	constexpr float Dt = 1.f/60;
	constexpr uint64_t Owner = 986150000000000004ull;

#define CHECK(expr) do { if (!(expr)) throw std::runtime_error(std::to_string(__LINE__) + ": " #expr); } while(false)

	struct Project
	{
		fs::path Root = fs::temp_directory_path() / ("we-volume-" + FormatAssetId(GenerateAssetId()));
		Project()
		{
			fs::create_directories(Root / "assets/scenes");
			Paths::SetProjectDirOverride(Root);
			Paths::SetAssetRootOverride(Root / "assets");
			Paths::SetEngineContentRootOverride(fs::absolute("Engine/content"));
		}
		~Project()
		{
			Paths::SetProjectDirOverride({});
			Paths::SetAssetRootOverride({});
			Paths::SetEngineContentRootOverride({});
			std::error_code ec;
			fs::remove_all(Root,ec);
		}
	};

	Ref<Scene> RoundTrip(WorldContext& context)
	{
		auto scene = CreateRef<Scene>(context);
		Entity actor = Entity::CreateEntity(scene.get(),"Bind pose",Owner);
		actor.AddComponent<TransformComponent>();
		auto& mesh = actor.AddComponent<SkinnedMeshRendererComponent>();
		mesh.Mesh = AssetRef::FromPath("engine/models/characters/mannequin.wmodel");
		auto& c = actor.AddComponent<DeformableComponent>();
		CHECK(!c.Enabled && !Volume::GetFrame(*scene,actor));
		c.Enabled = 1;
		c.GravityScale = 0;
		c.Damping = 20;
		c.Center = {.1f,1.4f,.11f};
		c.HalfExtents = {.1f,.13f,.1f};
		c.Pressure = 1500;
		c.Falloff = .375f;
		c.Density = 980;
		c.ShearModulus = 6400;
		c.BulkModulus = 62000;
		c.Iterations = 5;
		c.Substeps = 3;
		auto& layer = actor.AddComponent<LevelEntityComponent>();
		layer.DataLayerMask = 2;
		Level::LevelPackage saved;
		saved.SetId("LocalVolume");
		saved.CaptureFromScene(*scene,"LocalVolume",64);
		saved.GetDataLayers() = {{1u,"Stage",true},{2u,"Subject",true}};
		auto path = Paths::AssetRoot() / "scenes/LocalVolume.wlevel";
		std::string error;
		CHECK(saved.Save(path,&error) && fs::is_regular_file(path));
		CHECK(fs::is_regular_file(Paths::AssetRoot() / "levels/LocalVolume/entities" / (std::to_string(Owner)+".entity")));
		Ref<Scene> loaded;
		for (int i=0; i<2; ++i)
		{
			Level::LevelPackage read;
			if (!read.Load(path,&error)) throw std::runtime_error(error);
			loaded = read.Instantiate(context);
			auto clone = loaded->GetEntityByUUID(Owner);
			CHECK(clone.IsValid() && clone.HasComponent<DeformableComponent>());
			CHECK(!std::memcmp(&clone.GetComponent<DeformableComponent>(),&c,sizeof(c)));
			CHECK(!Volume::GetFrame(*loaded,clone));
		}
		return loaded;
	}

	void Exercise(WorldContext& context)
	{
		Asset::WModelData model;
		std::string error;
		CHECK(Asset::WModelIO::ReadFile("Engine/content/models/characters/mannequin.wmodel",model,&error));
		auto scene = RoundTrip(context);
		auto actor = scene->GetEntityByUUID(Owner);
		auto& c = actor.GetComponent<DeformableComponent>();
		auto& t = actor.GetComponent<TransformComponent>();
		Volume::Preview(*scene,Dt);
		CHECK(Volume::GetFrame(*scene,actor));
		auto copy = CreateRef<Scene>(context);
		Scene::CopyScene(scene,copy);
		auto clone = copy->GetEntityByUUID(Owner);
		CHECK(clone.HasComponent<DeformableComponent>() && !Volume::GetFrame(*copy,clone));
		scene->OnRuntimeStart();
		CHECK(!Volume::GetFrame(*scene,actor));
		auto sample = [&]() -> const LocalVolumeFrame&
		{
			const auto* f = Volume::GetFrame(*scene,actor);
			CHECK(f && std::isfinite(f->VolumeRatio) && f->VolumeRatio > .90f && f->VolumeRatio < 1.1f);
			CHECK(f->PeakDisplacementM < glm::length(c.HalfExtents));
			return *f;
		};
		auto tick = [&]()
		{
			scene->OnFixedUpdate(Timestep(Dt));
			scene->OnUpdateRuntime(Timestep(Dt));
		};
		c.Pressure = 0;
		tick();
		CHECK(sample().PeakDisplacementM < 1.e-6f);
		c.Pressure = 1500;
		for (int i=0; i<24; ++i) tick();
		const auto held = sample();
		CHECK(held.PeakDisplacementM > .001f && held.VolumeRatio < 1);
		glm::vec3 point{};
		float compression = 0;
		size_t moved = 0, opposite = 0;
		for (auto i : model.Indices)
		{
			CHECK(i < model.Vertices.size());
			const glm::vec3 p(model.Vertices[i].Position);
			const auto delta = Volume::SampleOffset(held,p);
			if (p.x < 0) { CHECK(delta == glm::vec3(0)); ++opposite; }
			if (delta.z < -.001f) ++moved;
			if (-delta.z > compression) { point = p; compression = -delta.z; }
		}
		CHECK(moved && opposite && compression > .001f);
		CHECK(Volume::SampleOffset(held,c.Center + c.HalfExtents) == glm::vec3(0));
		c.Pressure = 0;
		float after = 0, rebound = 0;
		for (int i=0; i<55; ++i)
		{
			tick();
			after = Volume::SampleOffset(sample(),point).z;
			rebound = std::max(rebound,after);
		}
		std::cout << "mannequin point " << point.x << "," << point.y << "," << point.z
			<< " compression=" << compression << " m, rebound=" << rebound
			<< " m, residual=" << after << " m, V/V0=" << held.VolumeRatio << std::endl;
		CHECK(rebound > 0 && std::abs(after) < compression*.05f);
		const auto start = t.Location;
		t.Location.x += .005f;
		tick();
		CHECK(Volume::SampleOffset(sample(),c.Center).x < 0);
		t.Location = start + glm::vec3(5,0,0);
		tick();
		CHECK(sample().PeakDisplacementM < 1.e-6f);
		scene->SetActiveDataLayers(1);
		tick();
		CHECK(!Volume::GetFrame(*scene,actor));
		scene->SetActiveDataLayers(3);
		c.Enabled = 0;
		tick();
		CHECK(!Volume::GetFrame(*scene,actor));
		c.Enabled = 1;
		c.GravityScale = 1;
		t.Scale = {-1.2f,.9f,1.1f};
		tick();
		CHECK(Volume::SampleOffset(sample(),c.Center).y < 0);
		t.Scale.y = 0;
		tick();
		CHECK(!Volume::GetFrame(*scene,actor));
		t.Scale = glm::vec3(1);
		c.GravityScale = 0;
		c.Pressure = 1500;
		for (uint8_t face=0; face<6; ++face)
		{
			c.AnchorFace = face;
			tick();
			const auto d = Volume::SampleOffset(sample(),c.Center);
			CHECK(d[face/2] * (face%2 ? 1.f : -1.f) > 0);
		}
		scene->OnRuntimeStop();
		CHECK(!Volume::GetFrame(*scene,actor));
		Volume::Preview(*scene,Dt);
		CHECK(Volume::GetFrame(*scene,actor));
		actor.RemoveComponent<DeformableComponent>();
		actor.AddComponent<DeformableComponent>().Enabled = 1;
		CHECK(!Volume::GetFrame(*scene,actor));
		actor.RemoveComponent<SkinnedMeshRendererComponent>();
		actor.AddComponent<MeshRendererComponent>();
		Volume::Preview(*scene,Dt);
		CHECK(Volume::GetFrame(*scene,actor));
		const entt::entity old = actor;
		Entity::DestroyEntity(scene.get(),actor);
		CHECK(!Volume::GetFrame(*scene,old));
	}
}

int main()
{
	try
	{
		Project project;
		World::WorldContext context;
		Exercise(context);
		std::cout << "Local volume scene, binding and disk round trip passed.\n";
		return 0;
	}
	catch (const std::exception& ex) { std::cerr << ex.what() << '\n'; return 1; }
}
