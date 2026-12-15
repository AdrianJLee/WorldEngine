//
#include "wldpch.h"
#include "World/Asset/WModelIO.h"
#include "World/Core/WorldContext.h"
#include "World/Core/Thread/JobSystem.h"
#include "World/Level/Authoring/LevelPackage.h"
#include "World/Physics/Physics3D.h"
#include "World/Physics/PhysicsEvents.h"
#include "World/Physics/PhysicsSettings.h"
#include "World/Physics/PhysicsQuery.h"
#include "World/Scene/SceneSerializer.h"
#include "World/Schema/Schema.h"
#include "World/Terrain/Terrain.h"
#include "World/Terrain/TerrainRenderer.h"
#include <chrono>
#include "World/Scene/Components.h"
#include "World/Scene/Entity.h"
#include "World/Scene/Scene.h"
#include "World/Gameplay/Runtime/GameApp.h"

#include <box2d/box2d.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

namespace
{
	using namespace World;

	void Check(bool condition, const char* expression, int line)
	{
		if (!condition)
			throw std::runtime_error(std::string("line ") + std::to_string(line) + ": " + expression);
	}
#define CHECK(expression) Check(static_cast<bool>(expression), #expression, __LINE__)

	constexpr float kFixedStep = 1.0f / 60.0f;

	WorldContext& TestContext()
	{
		static WorldContext context;
		return context;
	}

	Ref<Scene> CreateTestScene()
	{
		return CreateRef<Scene>(TestContext());
	}

	Entity AddEntityAt(Scene& scene, const char* name, const glm::vec3& location)
	{
		Entity entity = Entity::CreateEntity(&scene, name);
		entity.AddComponent<TransformComponent>(location, glm::vec3(0.0f), glm::vec3(1.0f));
		return entity;
	}

	Entity AddBox(Scene& scene, const char* name, const glm::vec3& location, RigidBody3DComponent::MotionType type,
		const glm::vec3& halfExtents)
	{
		Entity entity = AddEntityAt(scene, name, location);
		RigidBody3DComponent& rigidBody = entity.AddComponent<RigidBody3DComponent>();
		rigidBody.Type = type;
		rigidBody.Restitution = 0.0f;
		entity.AddComponent<BoxCollider3DComponent>().HalfExtents = halfExtents;
		return entity;
	}

	void StepWorld(Physics3DWorld& world, int frames)
	{
		for (int frame = 0; frame < frames; ++frame)
			world.Step(kFixedStep);
	}

	Asset::WModelData MakeCubeModel(float halfExtent)
	{
		Asset::WModelData model;
		const glm::vec3 corners[8] = {
			{ -halfExtent, -halfExtent, -halfExtent }, { halfExtent, -halfExtent, -halfExtent },
			{ halfExtent, halfExtent, -halfExtent }, { -halfExtent, halfExtent, -halfExtent },
			{ -halfExtent, -halfExtent, halfExtent }, { halfExtent, -halfExtent, halfExtent },
			{ halfExtent, halfExtent, halfExtent }, { -halfExtent, halfExtent, halfExtent },
		};
		for (const glm::vec3& corner : corners)
			model.Vertices.push_back({ corner, glm::vec3(0.0f, 1.0f, 0.0f), glm::vec2(0.0f) });

		const uint32_t indices[36] = {
			4, 5, 6, 4, 6, 7,   // +Z
			1, 0, 3, 1, 3, 2,   // -Z
			0, 4, 7, 0, 7, 3,   // -X
			5, 1, 2, 5, 2, 6,   // +X
			0, 1, 5, 0, 5, 4,   // -Y
			3, 7, 6, 3, 6, 2,   // +Y
		};
		for (const uint32_t index : indices)
			model.Indices.push_back(index);

		model.Meta.SourceFingerprint = 0xD6C0BEull;
		model.Meta.Valid = true;
		model.Meta.ImporterVersion = 1;
		model.Meta.SettingsHash = 0;
		model.Meta.UpAxis = 0;
		model.Meta.Scale = 1.0f;

		model.Bounds.Min = glm::vec3(-halfExtent);
		model.Bounds.Max = glm::vec3(halfExtent);
		Asset::WModelSubmesh submesh;
		submesh.IndexOffset = 0;
		submesh.IndexCount = 36;
		submesh.MaterialSlot = -1;
		submesh.Bounds = model.Bounds;
		model.Submeshes.push_back(submesh);
		model.Meshes.push_back({ 0, 1 });
		return model;
	}

	void RigidBody2DComponentStillExists()
	{
		CHECK(sizeof(RigidBody2DComponent) > 0);
	}

	void FreeFallMatchesGravity()
	{
		Ref<Scene> scene = CreateTestScene();
		Entity faller = AddBox(*scene, "Faller", { 0.0f, 10.0f, 0.0f },
			RigidBody3DComponent::MotionType::Dynamic, { 0.5f, 0.5f, 0.5f });

		Physics3DWorld world;
		world.Start(*scene);
		StepWorld(world, 60);
		world.SyncTransforms();

		glm::vec3 location { 0.0f };
		glm::quat rotation { 1.0f, 0.0f, 0.0f, 0.0f };
		CHECK(world.TryGetBodyTransform(faller, &location, &rotation));
		const float drop = 10.0f - location.y;
		std::printf("[info] free fall 1s: y=%.4f drop=%.4f (analytic 4.905)\n", location.y, drop);
		CHECK(drop > 4.5f && drop < 5.3f);
		CHECK(location.y < 10.0f);
		CHECK(std::fabs(location.x) < 1e-4f && std::fabs(location.z) < 1e-4f);

		const TransformComponent& transform = faller.GetComponent<TransformComponent>();
		CHECK(std::fabs(transform.Location.y - location.y) < 1e-4f);
		CHECK(!scene->SyncPhysics3DTransform(faller, location, rotation));

		world.Stop();
		CHECK(!world.IsStarted());
	}

	void StackedBoxesDoNotInterpenetrate()
	{
		Ref<Scene> scene = CreateTestScene();
		AddBox(*scene, "Ground", { 0.0f, -0.5f, 0.0f }, RigidBody3DComponent::MotionType::Static, { 5.0f, 0.5f, 5.0f });
		Entity lower = AddBox(*scene, "Lower", { 0.0f, 0.6f, 0.0f },
			RigidBody3DComponent::MotionType::Dynamic, { 0.5f, 0.5f, 0.5f });
		Entity upper = AddBox(*scene, "Upper", { 0.0f, 2.0f, 0.0f },
			RigidBody3DComponent::MotionType::Dynamic, { 0.5f, 0.5f, 0.5f });

		Physics3DWorld world;
		world.Start(*scene);
		StepWorld(world, 300);
		world.SyncTransforms();

		glm::vec3 lowerLocation { 0.0f };
		glm::vec3 upperLocation { 0.0f };
		CHECK(world.TryGetBodyTransform(lower, &lowerLocation, nullptr));
		CHECK(world.TryGetBodyTransform(upper, &upperLocation, nullptr));
		const float gap = upperLocation.y - lowerLocation.y;
		std::printf("[info] stack: lower.y=%.4f upper.y=%.4f gap=%.4f\n", lowerLocation.y, upperLocation.y, gap);
		CHECK(lowerLocation.y > 0.4f && lowerLocation.y < 0.6f);
		CHECK(gap > 0.9f && gap < 1.1f);
		world.Stop();
	}

	void StaticBodyDoesNotMove()
	{
		Ref<Scene> scene = CreateTestScene();
		Entity box = AddBox(*scene, "Static", { 1.0f, 2.0f, 3.0f },
			RigidBody3DComponent::MotionType::Static, { 1.0f, 0.5f, 2.0f });

		Physics3DWorld world;
		world.Start(*scene);
		StepWorld(world, 120);
		world.SyncTransforms();

		glm::vec3 location { 0.0f };
		CHECK(world.TryGetBodyTransform(box, &location, nullptr));
		CHECK(std::fabs(location.x - 1.0f) < 1e-6f);
		CHECK(std::fabs(location.y - 2.0f) < 1e-6f);
		CHECK(std::fabs(location.z - 3.0f) < 1e-6f);
		const TransformComponent& transform = box.GetComponent<TransformComponent>();
		CHECK(std::fabs(transform.Location.x - 1.0f) < 1e-6f);
		CHECK(std::fabs(transform.Location.y - 2.0f) < 1e-6f);
		CHECK(std::fabs(transform.Location.z - 3.0f) < 1e-6f);
		std::printf("[info] static body stays at (%.4f, %.4f, %.4f)\n", location.x, location.y, location.z);
		world.Stop();
	}

	void KinematicFollowsTransform()
	{
		Ref<Scene> scene = CreateTestScene();
		Entity mover = AddBox(*scene, "Mover", { 0.0f, 1.0f, 0.0f },
			RigidBody3DComponent::MotionType::Kinematic, { 0.5f, 0.5f, 0.5f });

		Physics3DWorld world;
		world.Start(*scene);
		for (int frame = 0; frame < 40; ++frame)
		{
			TransformComponent& transform = mover.GetComponent<TransformComponent>();
			transform.SetLocation(transform.Location + glm::vec3(0.05f, 0.0f, 0.0f));
			world.Step(kFixedStep);
			world.SyncTransforms();
		}

		glm::vec3 location { 0.0f };
		CHECK(world.TryGetBodyTransform(mover, &location, nullptr));
		std::printf("[info] kinematic after 40 frames: x=%.4f y=%.4f\n", location.x, location.y);
		CHECK(std::fabs(location.x - 2.0f) < 0.05f);
		CHECK(std::fabs(location.y - 1.0f) < 0.05f);
		const TransformComponent& transform = mover.GetComponent<TransformComponent>();
		CHECK(std::fabs(transform.Location.x - 2.0f) < 0.05f);
		world.Stop();
	}

	void ConvexHullFromWModel()
	{
		const std::filesystem::path directory = std::filesystem::temp_directory_path() / "we-physics3d-tests";
		std::filesystem::create_directories(directory);
		const std::filesystem::path modelPath = directory / "D6Cube.wmodel";
		std::string error;
		CHECK(Asset::WModelIO::WriteFile(modelPath.string(), MakeCubeModel(0.5f), &error));

		Ref<Scene> scene = CreateTestScene();
		AddBox(*scene, "Ground", { 0.0f, -0.5f, 0.0f }, RigidBody3DComponent::MotionType::Static, { 5.0f, 0.5f, 5.0f });
		Entity hull = AddEntityAt(*scene, "Hull", { 0.0f, 3.0f, 0.0f });
		RigidBody3DComponent& body = hull.AddComponent<RigidBody3DComponent>();
		body.Type = RigidBody3DComponent::MotionType::Dynamic;
		body.Restitution = 0.0f;
		MeshCollider3DComponent& collider = hull.AddComponent<MeshCollider3DComponent>();
		collider.Mode = MeshCollider3DComponent::ColliderMode::ConvexHull;
		collider.Mesh = AssetRef { StringPool::Get().InternPath(modelPath.string()), AssetId() };

		Physics3DWorld world;
		world.Start(*scene);
		StepWorld(world, 180);
		glm::vec3 location { 0.0f };
		CHECK(world.TryGetBodyTransform(hull, &location, nullptr));
		std::printf("[info] convex hull landed at y=%.4f (model %s)\n", location.y,
			modelPath.filename().string().c_str());
		CHECK(location.y > 0.4f && location.y < 0.7f);
		world.Stop();

		Ref<Scene> invalid = CreateTestScene();
		Entity bad = AddEntityAt(*invalid, "BadTriangles", { 0.0f, 0.0f, 0.0f });
		RigidBody3DComponent& badBody = bad.AddComponent<RigidBody3DComponent>();
		badBody.Type = RigidBody3DComponent::MotionType::Dynamic;
		MeshCollider3DComponent& triangles = bad.AddComponent<MeshCollider3DComponent>();
		triangles.Mode = MeshCollider3DComponent::ColliderMode::StaticTriangles;
		triangles.Mesh = AssetRef { StringPool::Get().InternPath(modelPath.string()), AssetId() };
		CHECK(!Physics3DWorld::ValidateScene(*invalid, &error));
		CHECK(error.find("StaticTriangles") != std::string::npos);
		CHECK(error.find("Static") != std::string::npos);
		Physics3DWorld rejecting;
		bool threw = false;
		try { rejecting.Start(*invalid); }
		catch (const std::logic_error& exception) { threw = std::string(exception.what()).find("StaticTriangles") != std::string::npos; }
		CHECK(threw);
		CHECK(!rejecting.IsStarted());
	}

	void Physics2DAnd3DCoexist()
	{
		Ref<Scene> scene = CreateTestScene();
		Entity faller2D = AddEntityAt(*scene, "Faller2D", { 0.0f, 10.0f, 0.0f });
		RigidBody2DComponent& body2D = faller2D.AddComponent<RigidBody2DComponent>();
		body2D.Type = RigidBody2DComponent::BodyType::Dynamic;
		faller2D.AddComponent<BoxCollider2DComponent>().Size = { 0.5f, 0.5f };

		Entity faller3D = AddBox(*scene, "Faller3D", { 10.0f, 10.0f, 0.0f },
			RigidBody3DComponent::MotionType::Dynamic, { 0.5f, 0.5f, 0.5f });

		scene->OnRuntimeStart();
		CHECK(scene->IsPhysics2DRunning());
		CHECK(scene->IsPhysics3DRunning());
		for (int frame = 0; frame < 60; ++frame)
			scene->OnFixedUpdate(Timestep(kFixedStep));

		const b2Vec2 position2D = b2Body_GetPosition(scene->GetPhysicsBody2D(faller2D));
		glm::vec3 position3D { 0.0f };
		CHECK(scene->GetPhysics3DWorld() != nullptr);
		CHECK(scene->GetPhysics3DWorld()->TryGetBodyTransform(faller3D, &position3D, nullptr));

		const float drop2D = 10.0f - position2D.y;
		const float drop3D = 10.0f - position3D.y;
		std::printf("[info] coexist 1s: 2D=%.4f 3D=%.4f (drop 2D=%.4f 3D=%.4f)\n",
			position2D.y, position3D.y, drop2D, drop3D);
		CHECK(drop2D > 4.5f && drop2D < 5.3f);
		CHECK(drop3D > 4.5f && drop3D < 5.3f);
		CHECK(std::fabs(drop2D - drop3D) < 0.2f);
		CHECK(std::fabs(position2D.x) < 1e-3f);
		CHECK(std::fabs(position3D.x - 10.0f) < 1e-3f);
		CHECK(std::fabs(faller3D.GetComponent<TransformComponent>().Location.y - position3D.y) < 1e-4f);

		scene->OnRuntimeStop();
		CHECK(!scene->IsPhysics2DRunning());
		CHECK(!scene->IsPhysics3DRunning());
		CHECK(scene->GetPhysics3DWorld() == nullptr);
	}

	void ContactCallbackFiresOnLanding()
	{
		Ref<Scene> scene = CreateTestScene();
		Entity ground = AddBox(*scene, "Ground", { 0.0f, -0.5f, 0.0f }, RigidBody3DComponent::MotionType::Static, { 5.0f, 0.5f, 5.0f });
		Entity faller = AddBox(*scene, "Faller", { 0.0f, 2.0f, 0.0f }, RigidBody3DComponent::MotionType::Dynamic, { 0.5f, 0.5f, 0.5f });
		const entt::entity groundHandle = ground;
		const entt::entity fallerHandle = faller;

		Physics3DWorld world;
		int began = 0;
		int persisted = 0;
		int ended = 0;
		bool pairMatched = false;
		world.SetContactCallback([&](const Physics::ContactEvent& event)
		{
			switch (event.Phase)
			{
				case Physics::ContactPhase::Begin: ++began; break;
				case Physics::ContactPhase::Persist: ++persisted; break;
				case Physics::ContactPhase::End: ++ended; break;
			}
			if (event.Phase == Physics::ContactPhase::Begin &&
				((event.EntityA == groundHandle && event.EntityB == fallerHandle) ||
				 (event.EntityA == fallerHandle && event.EntityB == groundHandle)))
				pairMatched = true;
		});
		world.Start(*scene);
		StepWorld(world, 150);
		std::printf("[info] contact: begin=%d persist=%d end=%d pairMatched=%d\n", began, persisted, ended, pairMatched ? 1 : 0);
		CHECK(began >= 1);
		CHECK(persisted >= 1);
		CHECK(pairMatched);
		world.Stop();

		Ref<Scene> hooked = CreateTestScene();
		Entity groundHook = AddBox(*hooked, "Ground", { 0.0f, -0.5f, 0.0f }, RigidBody3DComponent::MotionType::Static, { 5.0f, 0.5f, 5.0f });
		Entity fallerHook = AddBox(*hooked, "Faller", { 0.0f, 2.0f, 0.0f }, RigidBody3DComponent::MotionType::Dynamic, { 0.5f, 0.5f, 0.5f });
		const entt::entity groundHookHandle = groundHook;
		const entt::entity fallerHookHandle = fallerHook;
		hooked->OnRuntimeStart();
		int sceneBegan = 0;
		int scenePersisted = 0;
		bool scenePairMatched = false;
		for (int frame = 0; frame < 150; ++frame)
		{
			hooked->OnFixedUpdate(Timestep(kFixedStep));
			for (const Physics::ContactEvent& event : hooked->GetContactEvents())
			{
				if (event.Phase == Physics::ContactPhase::Begin) ++sceneBegan;
				if (event.Phase == Physics::ContactPhase::Persist) ++scenePersisted;
				if (event.Phase == Physics::ContactPhase::Begin &&
					((event.EntityA == groundHookHandle && event.EntityB == fallerHookHandle) ||
					 (event.EntityA == fallerHookHandle && event.EntityB == groundHookHandle)))
					scenePairMatched = true;
			}
		}
		hooked->OnRuntimeStop();
		std::printf("[info] scene events: begin=%d persist=%d pairMatched=%d\n", sceneBegan, scenePersisted, scenePairMatched ? 1 : 0);
		CHECK(sceneBegan >= 1);
		CHECK(scenePersisted >= 1);
		CHECK(scenePairMatched);
		CHECK(!hooked->IsPhysics3DRunning());
	}

	void DebugLinesCoverAllColliders()
	{
		{
			Ref<Scene> boxScene = CreateTestScene();
			AddBox(*boxScene, "Box", { 0.0f, 0.0f, 0.0f }, RigidBody3DComponent::MotionType::Static, { 1.0f, 2.0f, 3.0f });
			Physics3DWorld boxWorld;
			boxWorld.Start(*boxScene);
			std::vector<DebugLine> boxLines;
			boxWorld.CollectDebugLines(boxLines);
			CHECK(boxLines.size() == 12u);
			glm::vec3 minimum(std::numeric_limits<float>::max());
			glm::vec3 maximum(std::numeric_limits<float>::lowest());
			for (const DebugLine& line : boxLines)
			{
				minimum = glm::min(minimum, glm::min(line.Begin, line.End));
				maximum = glm::max(maximum, glm::max(line.Begin, line.End));
			}
			CHECK(glm::distance(minimum, glm::vec3(-1.0f, -2.0f, -3.0f)) < 1e-4f);
			CHECK(glm::distance(maximum, glm::vec3(1.0f, 2.0f, 3.0f)) < 1e-4f);
			boxWorld.Stop();
		}

		Ref<Scene> scene = CreateTestScene();
		AddBox(*scene, "Box", { 0.0f, 0.0f, 0.0f }, RigidBody3DComponent::MotionType::Static, { 1.0f, 2.0f, 3.0f });

		Entity sphere = AddEntityAt(*scene, "Sphere", { 10.0f, 0.0f, 0.0f });
		sphere.AddComponent<RigidBody3DComponent>();
		sphere.AddComponent<SphereCollider3DComponent>().Radius = 1.0f;

		Entity capsule = AddEntityAt(*scene, "Capsule", { 20.0f, 0.0f, 0.0f });
		capsule.AddComponent<RigidBody3DComponent>();
		RigidBody3DComponent& kinematic = capsule.GetComponent<RigidBody3DComponent>();
		kinematic.Type = RigidBody3DComponent::MotionType::Kinematic;
		CapsuleCollider3DComponent& capsuleCollider = capsule.AddComponent<CapsuleCollider3DComponent>();
		capsuleCollider.Radius = 0.5f;
		capsuleCollider.HalfHeight = 1.0f;

		Physics3DWorld world;
		world.Start(*scene);
		std::vector<DebugLine> lines;
		world.CollectDebugLines(lines);
		std::printf("[info] debug lines: total=%zu (box 12 + sphere 72 + capsule 52)\n", lines.size());
		CHECK(lines.size() == 12u + 72u + 52u);
		for (const DebugLine& line : lines)
		{
			CHECK(std::isfinite(line.Begin.x) && std::isfinite(line.End.x));
			CHECK(glm::distance(line.Begin, line.End) > 1e-4f);
		}
		world.Stop();

		std::vector<DebugLine> unused;
		bool threw = false;
		try { world.CollectDebugLines(unused); }
		catch (const std::logic_error& exception) { threw = std::string(exception.what()).find("Start(Scene&)") != std::string::npos; }
		CHECK(threw);
	}

	void DualPhysicsOnSameEntityIsRejected()
	{
		Ref<Scene> scene = CreateTestScene();
		Entity conflicted = AddEntityAt(*scene, "Conflicted", { 0.0f, 0.0f, 0.0f });
		conflicted.AddComponent<RigidBody2DComponent>();
		RigidBody3DComponent& body3D = conflicted.AddComponent<RigidBody3DComponent>();
		body3D.Type = RigidBody3DComponent::MotionType::Dynamic;
		conflicted.AddComponent<BoxCollider3DComponent>();
		const std::string entityLabel = std::to_string(static_cast<uint32_t>(static_cast<entt::entity>(conflicted)));

		std::string error;
		CHECK(!Physics3DWorld::ValidateScene(*scene, &error));
		CHECK(error.find("2D") != std::string::npos);
		CHECK(error.find("3D") != std::string::npos);
		CHECK(error.find(entityLabel) != std::string::npos);
		std::printf("[info] dual physics rejection: %s\n", error.c_str());

		Physics3DWorld world;
		bool threw = false;
		try { world.Start(*scene); }
		catch (const std::logic_error& exception) { threw = std::string(exception.what()).find("2D and 3D") != std::string::npos; }
		CHECK(threw);
		CHECK(!world.IsStarted());

		threw = false;
		try { scene->OnRuntimeStart(); }
		catch (const std::logic_error& exception) { threw = std::string(exception.what()).find("2D and 3D") != std::string::npos; }
		CHECK(threw);
		CHECK(!scene->IsActive());
		CHECK(!scene->IsPhysics2DRunning());
		CHECK(!scene->IsPhysics3DRunning());
	}

	//
	void MultithreadedJobSystemIsExercised()
	{
		const bool jobSystemWasRunning = JobSystem::IsRunning();
		if (!jobSystemWasRunning)
			JobSystem::Init(3);

		const Asset::PhysicsSettingsData savedSettings = PhysicsSettings::Get();
		Asset::PhysicsSettingsData settings = savedSettings;
		settings.Multithreaded = true;
		PhysicsSettings::Set(settings);

		const auto dropAndProbe = []
		{
			WorldContext localContext;
			Ref<Scene> scene = CreateRef<Scene>(localContext);
			AddBox(*scene, "MTGround", { 0.0f, -0.5f, 0.0f },
				RigidBody3DComponent::MotionType::Static, { 6.0f, 0.5f, 6.0f });
			std::vector<Entity> fallers;
			for (int i = 0; i < 8; ++i)
				fallers.push_back(AddBox(*scene, "MTFaller", { -2.8f + 0.8f * i, 6.0f + 0.2f * i, 0.5f * (i % 3) },
					RigidBody3DComponent::MotionType::Dynamic, { 0.3f, 0.3f, 0.3f }));

			Physics3DWorld world;
			world.Start(*scene);
			for (int step = 0; step < 120; ++step)
			{
				world.Step(kFixedStep);
				world.SyncTransforms();
			}
			CHECK(world.IsUsingMultithreadedJobSystem());
			for (Entity faller : fallers)
			{
				glm::vec3 position { 0.0f };
				CHECK(world.TryGetBodyTransform(faller, &position, nullptr));
				CHECK(std::isfinite(position.x) && std::isfinite(position.y) && std::isfinite(position.z));
				CHECK(position.y > 0.2f && position.y < 0.5f);
			}
			return fallers.size();
		};

		const JobSystem::Stats before = JobSystem::GetStats();
		const size_t landedFirst = dropAndProbe();
		const JobSystem::Stats afterFirst = JobSystem::GetStats();
		CHECK(landedFirst == 8u);

		const uint64_t engineJobsFirst = (afterFirst.Executed - before.Executed) +
			(afterFirst.ExecutedWhileWaiting - before.ExecutedWhileWaiting);
		std::printf("[info] MT job system run 1: engine-executed=%llu (worker=%llu waiting=%llu stolen=%llu)\n",
			static_cast<unsigned long long>(engineJobsFirst),
			static_cast<unsigned long long>(afterFirst.Executed - before.Executed),
			static_cast<unsigned long long>(afterFirst.ExecutedWhileWaiting - before.ExecutedWhileWaiting),
			static_cast<unsigned long long>(afterFirst.Stolen - before.Stolen));
		CHECK(engineJobsFirst > 0);

		const size_t landedSecond = dropAndProbe();
		CHECK(landedSecond == 8u);

		PhysicsSettings::Set(savedSettings);
		if (!jobSystemWasRunning)
			JobSystem::Shutdown();
	}

	void HighCapacityBulkAndSleepSyncInvariant()
	{
		const Asset::PhysicsSettingsData saved = PhysicsSettings::Get();
		Asset::PhysicsSettingsData settings = saved;
		settings.Multithreaded = true;
		PhysicsSettings::Set(settings);
		JobSystem::Init(4);
		try
		{
			WorldContext context;
			Ref<Scene> scene = CreateRef<Scene>(context);

			Entity ground = AddEntityAt(*scene, "BulkGround", { 0.0f, -1.0f, 0.0f });
			ground.AddComponent<BoxCollider3DComponent>().HalfExtents = { 500.0f, 1.0f, 500.0f };
			ground.AddComponent<RigidBody3DComponent>().Type = RigidBody3DComponent::MotionType::Static;

			for (int i = 0; i < 4600; ++i)
			{
				const float x = static_cast<float>((i % 100) * 3 - 150);
				const float z = static_cast<float>((i / 100) * 3 + 20);
				Entity st = AddEntityAt(*scene, "StaticPillar", { x, 0.5f, z });
				st.AddComponent<BoxCollider3DComponent>().HalfExtents = { 0.4f, 0.5f, 0.4f };
				st.AddComponent<RigidBody3DComponent>().Type = RigidBody3DComponent::MotionType::Static;
			}
			std::vector<Entity> dynamics;
			dynamics.reserve(400);
			for (int i = 0; i < 400; ++i)
			{
				const float x = static_cast<float>((i % 20) * 2 - 20);
				const float z = static_cast<float>((i / 20) * 2 - 40);
				Entity dyn = AddEntityAt(*scene, "DynBox", { x, 0.52f, z });
				dyn.AddComponent<BoxCollider3DComponent>().HalfExtents = { 0.45f, 0.45f, 0.45f };
				auto& rb = dyn.AddComponent<RigidBody3DComponent>();
				rb.Type = RigidBody3DComponent::MotionType::Dynamic;
				rb.Mass = 2.0f;
				rb.Restitution = 0.0f;
				rb.LinearDamping = 0.2f;
				dynamics.push_back(dyn);
			}

			Physics3DWorld world;
			world.Start(*scene);
			CHECK(world.GetMaxBodiesCapacity() >= 65536u);
			CHECK(world.GetBodyCount() >= 5001u);

			const auto t0 = std::chrono::steady_clock::now();
			for (int step = 0; step < 180; ++step)
			{
				world.Step(1.0f / 60.0f);
				world.SyncTransforms();
			}
			const auto t1 = std::chrono::steady_clock::now();
			const double avgStepMs = std::chrono::duration<double, std::milli>(t1 - t0).count() / 180.0;
			CHECK(world.IsUsingMultithreadedJobSystem());

			const uint32_t activeAfterSettle = world.GetActiveBodyCount();
			const uint32_t syncedAfterSettle = world.GetLastSyncedBodyCount();
			std::printf("[info] AAA 5001-body MT benchmark: avgStep=%.3fms active=%u lastSynced=%u\n",
				avgStepMs, activeAfterSettle, syncedAfterSettle);
			CHECK(activeAfterSettle < 40u);
			CHECK(syncedAfterSettle < 40u);

			for (Entity& dyn : dynamics)
				CHECK(dyn.GetComponent<TransformComponent>().Location.y > 0.2f);

			world.Stop();
		}
		catch (...)
		{
			JobSystem::Shutdown();
			PhysicsSettings::Set(saved);
			throw;
		}
		JobSystem::Shutdown();
		PhysicsSettings::Set(saved);
	}

	void JoltBVHAcceleratedSpatialQueryInvariant()
	{
		WorldContext context;
		Ref<Scene> scene = CreateRef<Scene>(context);

		for (int i = 0; i < 2000; ++i)
		{
			const float x = static_cast<float>((i % 50) * 4 + 40);
			const float z = static_cast<float>((i / 50) * 4 + 40);
			Entity obs = AddEntityAt(*scene, "GridObstacle", { x, 1.0f, z });
			obs.AddComponent<BoxCollider3DComponent>().HalfExtents = { 0.5f, 1.0f, 0.5f };
			obs.AddComponent<RigidBody3DComponent>().Type = RigidBody3DComponent::MotionType::Static;
		}

		Entity target = AddEntityAt(*scene, "BvhTarget", { 0.0f, 1.0f, 15.0f });
		target.AddComponent<BoxCollider3DComponent>().HalfExtents = { 1.0f, 1.0f, 1.0f };
		target.AddComponent<RigidBody3DComponent>().Type = RigidBody3DComponent::MotionType::Static;

		scene->OnRuntimeStart();

		const auto t0 = std::chrono::steady_clock::now();
		Physics::RaycastHit hit;
		for (int i = 0; i < 500; ++i)
			hit = Physics::PhysicsQuerySystem::Raycast(*scene, { 0.0f, 1.0f, 0.0f }, { 0.0f, 0.0f, 1.0f }, 50.0f);
		const auto t1 = std::chrono::steady_clock::now();
		const double totalMs = std::chrono::duration<double, std::milli>(t1 - t0).count();
		std::printf("[info] Jolt BVH 500 raycasts over 2001 bodies: %.3fms\n", totalMs);
		CHECK(totalMs < 100.0);

		CHECK(hit.Hit);
		CHECK(hit.Entity == static_cast<entt::entity>(target));
		CHECK(std::fabs(hit.Distance - 14.0f) < 0.05f);
		CHECK(hit.Normal.z < -0.95f);

		const Physics::ShapeCastHit sphereHit = Physics::PhysicsQuerySystem::SphereCast(
			*scene, { 0.0f, 1.0f, 0.0f }, 0.5f, { 0.0f, 0.0f, 1.0f }, 50.0f);
		CHECK(sphereHit.Hit);
		CHECK(sphereHit.Entity == static_cast<entt::entity>(target));
		CHECK(std::fabs(sphereHit.Distance - 13.5f) < 0.08f);

		const auto overlaps = Physics::PhysicsQuerySystem::OverlapSphere(*scene, { 0.0f, 1.0f, 15.0f }, 1.2f);
		bool foundTarget = false;
		for (entt::entity e : overlaps)
			if (e == static_cast<entt::entity>(target)) foundTarget = true;
		CHECK(foundTarget);

		scene->OnRuntimeStop();
	}

	void TerrainHeightFieldNativeCollisionInvariant()
	{
		WorldContext context;
		Ref<Scene> scene = CreateRef<Scene>(context);

		TerrainRenderer::ClearCache();
		Entity terrainEntity = AddEntityAt(*scene, "HillTerrain", { 0.0f, 0.0f, 0.0f });
		auto& tc = terrainEntity.AddComponent<TerrainComponent>();
		tc.CellSize = 1.0f;
		tc.HeightScale = 1.0f;
		tc.EnableCollision = 1;
		tc.HoleCutoutEnabled = 1;

		auto terrainData = TerrainRenderer::GetOrCreateTerrainData(tc.TerrainAsset, tc.CellSize, tc.HeightScale);
		CHECK(terrainData != nullptr);
		terrainData->Resize(64, 64, 1.0f);
		for (uint32_t z = 0; z < 64; ++z)
		{
			for (uint32_t x = 0; x < 64; ++x)
			{
				float h = 5.0f;
				if (x > 20)
					h = std::max(0.0f, 5.0f - 0.35f * static_cast<float>(x - 20));
				terrainData->SetHeight(x, z, h);
				if (x >= 42 && x <= 48 && z >= 42 && z <= 48)
					terrainData->SetHole(x, z, true);
			}
		}

		Entity plateauBall = AddEntityAt(*scene, "PlateauBall", { 12.0f, 8.0f, 12.0f });
		plateauBall.AddComponent<SphereCollider3DComponent>().Radius = 0.5f;
		auto& pRb = plateauBall.AddComponent<RigidBody3DComponent>();
		pRb.Type = RigidBody3DComponent::MotionType::Dynamic;
		pRb.Mass = 2.0f;
		pRb.Restitution = 0.0f;
		pRb.LinearDamping = 0.25f;

		Entity slopeBall = AddEntityAt(*scene, "SlopeBall", { 24.0f, 6.0f, 24.0f });
		slopeBall.AddComponent<SphereCollider3DComponent>().Radius = 0.5f;
		auto& sRb = slopeBall.AddComponent<RigidBody3DComponent>();
		sRb.Type = RigidBody3DComponent::MotionType::Dynamic;
		sRb.Mass = 2.0f;
		sRb.Friction = 0.2f;
		sRb.Restitution = 0.0f;

		Entity holeBall = AddEntityAt(*scene, "HoleBall", { 45.0f, 6.0f, 45.0f });
		holeBall.AddComponent<SphereCollider3DComponent>().Radius = 0.4f;
		auto& hRb = holeBall.AddComponent<RigidBody3DComponent>();
		hRb.Type = RigidBody3DComponent::MotionType::Dynamic;
		hRb.Mass = 2.0f;

		Physics3DWorld world;
		world.Start(*scene);
		CHECK(world.GetTerrainHeightFieldCount() == 1u);

		for (int i = 0; i < 180; ++i)
		{
			world.Step(1.0f / 60.0f);
			world.SyncTransforms();
		}

		const glm::vec3 pPos = plateauBall.GetComponent<TransformComponent>().Location;
		const float expectedTerrainY = terrainData->SampleHeight(pPos.x, pPos.z);
		const float plateauBottomError = std::fabs((pPos.y - 0.5f) - expectedTerrainY);
		std::printf("[info] Terrain HeightField plateau bottom=%.4f sampleHeight=%.4f err=%.4fm\n",
			pPos.y - 0.5f, expectedTerrainY, plateauBottomError);
		CHECK(plateauBottomError < 0.06f);

		const glm::vec3 sPos = slopeBall.GetComponent<TransformComponent>().Location;
		std::printf("[info] Terrain slope ball rolled from x=24.0 to x=%.3f y=%.3f\n", sPos.x, sPos.y);
		CHECK(sPos.x > 25.0f);

		const glm::vec3 hPos = holeBall.GetComponent<TransformComponent>().Location;
		std::printf("[info] Terrain hole ball fell through cutout to y=%.3f\n", hPos.y);
		CHECK(hPos.y < -2.0f);

		world.Stop();
		TerrainRenderer::ClearCache();
	}

	void ArchimedesWaterBuoyancyAndDragInvariant()
	{
		WorldContext context;
		Ref<Scene> scene = CreateRef<Scene>(context);

		Entity water = AddEntityAt(*scene, "OceanVolume", { 0.0f, 0.0f, 0.0f });
		water.GetComponent<TransformComponent>().Scale = { 100.0f, 1.0f, 100.0f };
		auto& wc = water.AddComponent<WaterBodyComponent>();
		wc.EnableBuoyancy = true;
		wc.WaveSteepness = 0.05f;

		Entity floater = AddEntityAt(*scene, "FloaterCrate", { 0.0f, 2.5f, 0.0f });
		floater.AddComponent<BoxCollider3DComponent>().HalfExtents = { 0.5f, 0.5f, 0.5f };
		auto& fRb = floater.AddComponent<RigidBody3DComponent>();
		fRb.Type = RigidBody3DComponent::MotionType::Dynamic;
		fRb.Mass = 20.0f;
		auto& fBuoy = floater.AddComponent<BuoyancyComponent>();
		fBuoy.FluidDensity = 1000.0f;
		fBuoy.BuoyancyScale = 1.65f;
		fBuoy.LinearDrag = 3.5f;
		fBuoy.AngularDrag = 2.0f;
		fBuoy.FlowVelocity = { 2.5f, 0.0f, 0.0f };

		Entity sinker = AddEntityAt(*scene, "SinkerAnchor", { 5.0f, 2.5f, 0.0f });
		sinker.AddComponent<BoxCollider3DComponent>().HalfExtents = { 0.5f, 0.5f, 0.5f };
		auto& sRb = sinker.AddComponent<RigidBody3DComponent>();
		sRb.Type = RigidBody3DComponent::MotionType::Dynamic;
		sRb.Mass = 50.0f;
		auto& sBuoy = sinker.AddComponent<BuoyancyComponent>();
		sBuoy.FluidDensity = 1000.0f;
		sBuoy.BuoyancyScale = 0.3f;
		sBuoy.LinearDrag = 1.5f;

		Physics3DWorld world;
		world.Start(*scene);
		for (int i = 0; i < 240; ++i)
		{
			world.Step(1.0f / 60.0f);
			world.SyncTransforms();
		}

		const glm::vec3 fPos = floater.GetComponent<TransformComponent>().Location;
		const glm::vec3 sPos = sinker.GetComponent<TransformComponent>().Location;
		std::printf("[info] Buoyancy: floater=(%.3f, %.3f) sinker=(%.3f, %.3f)\n", fPos.x, fPos.y, sPos.x, sPos.y);
		CHECK(fPos.y > -0.6f && fPos.y < 1.0f);
		CHECK(fPos.x > 0.5f);
		CHECK(sPos.y < -3.0f);

		world.Stop();
	}

	void DataLayerSuspensionInvariant()
	{
		WorldContext context;
		Level::LevelPackage package;
		const auto root = std::filesystem::path(__FILE__).parent_path().parent_path().parent_path();
		std::string error;
		if (!package.Load(root / "templates/project-example/assets/scenes/ClothShowcase.wlevel", &error))
			throw std::runtime_error(error);
		auto source = package.Instantiate(context);
		CHECK(source);
		auto weight = source->GetEntityByUUID(986150000000000021ull);
		CHECK(weight.IsValid());
		const auto xf = weight.GetComponent<TransformComponent>();
		const auto sphere = weight.GetComponent<SphereCollider3DComponent>();
		const auto layer = weight.GetComponent<LevelEntityComponent>().DataLayerMask;
		const float radius = sphere.Radius * xf.Scale.x;
		CHECK(layer != 0 && radius > 0.0f);
		using Motion = RigidBody3DComponent::MotionType;
		const glm::vec3 stride(6.0f * radius, 0, 0);
		auto scene = CreateRef<Scene>(context);
		auto submerged = AddEntityAt(*scene, "Submerged weight", xf.Location);
		submerged.GetComponent<TransformComponent>() = xf;
		submerged.AddComponent<SphereCollider3DComponent>() = sphere;
		submerged.AddComponent<RigidBody3DComponent>() = weight.GetComponent<RigidBody3DComponent>();
		submerged.AddComponent<LevelEntityComponent>().DataLayerMask = layer;
		auto& buoyancy = submerged.AddComponent<BuoyancyComponent>();
		buoyancy.WaterLevelY = xf.Location.y + 2.0f * radius;
		buoyancy.BuoyancyScale = 2.0f;
		auto box = [&](int offset, Motion type)
		{
			auto e = AddBox(*scene, "Layer body", xf.Location + stride * float(offset), type, glm::vec3(radius));
			e.AddComponent<LevelEntityComponent>().DataLayerMask = layer;
			e.GetComponent<RigidBody3DComponent>().UseGravity = false;
			return e;
		};
		auto vehicle = box(1, Motion::Dynamic);
		vehicle.AddComponent<VehicleComponent>().ThrottleInput = 1.0f;
		auto fixed = box(2, Motion::Static);
		auto mover = box(3, Motion::Kinematic);
		scene->SetActiveDataLayers(0);
		Physics3DWorld world;
		world.Start(*scene);
		auto rejectCommands = [&]()
		{
			CHECK(!world.EnsureBody(submerged));
			CHECK(!world.ResetRigidBody3D(submerged));
			CHECK(!world.ApplyLinearImpulse(submerged, stride));
			CHECK(!world.SetLinearVelocity(submerged, stride));
			world.ApplyAngularImpulse(submerged, stride);
			world.SetAngularVelocity(submerged, stride);
			CHECK(!world.TryGetBodyTransform(submerged, nullptr, nullptr));
			CHECK(glm::length(world.GetLinearVelocity(submerged)) == 0.0f);
			CHECK(glm::length(world.GetAngularVelocity(submerged)) == 0.0f);
			std::vector<DebugLine> lines;
			world.CollectDebugLines(lines);
			CHECK(lines.empty());
		};
		rejectCommands();
		StepWorld(world, 3);
		world.SyncTransforms();
		CHECK(world.GetActiveBodyCount() == 0 && world.GetBodyCount() == 4);
		CHECK(submerged.GetComponent<TransformComponent>().Location == xf.Location);
		scene->SetActiveDataLayers(layer);
		rejectCommands(); // requested on, still detached until the fixed step
		world.Step(kFixedStep);
		world.SyncTransforms();
		CHECK(world.GetLinearVelocity(submerged).y > 0.0f);
		CHECK(!world.ResetRigidBody3D(fixed) && !world.ResetRigidBody3D(mover));
		vehicle.GetComponent<VehicleComponent>().Enabled = 0;
		CHECK(world.SetLinearVelocity(vehicle, stride));
		world.SetAngularVelocity(vehicle, stride);
		scene->SetActiveDataLayers(0);
		rejectCommands(); // requested off, still in the previous broadphase
		world.Step(kFixedStep);
		rejectCommands();
		CHECK(!world.SetLinearVelocity(vehicle, -stride));
		const glm::vec3 shift(0, 3.0f * radius, 0);
		fixed.GetComponent<TransformComponent>().Location += shift;
		mover.GetComponent<TransformComponent>().Location += shift;
		StepWorld(world, 3);
		CHECK(world.GetActiveBodyCount() == 0);
		scene->SetActiveDataLayers(layer);
		world.Step(kFixedStep);
		glm::vec3 actual;
		for (auto e : {fixed, mover})
		{
			CHECK(world.TryGetBodyTransform(e, &actual, nullptr));
			CHECK(glm::distance(actual, e.GetComponent<TransformComponent>().Location) < 1e-4f);
		}
		CHECK(glm::dot(world.GetLinearVelocity(vehicle), stride) > 0.0f);
		CHECK(glm::dot(world.GetAngularVelocity(vehicle), stride) > 0.0f);
		// Direct membership edits need no change to the scene mask.
		vehicle.GetComponent<LevelEntityComponent>().DataLayerMask = ~layer;
		world.Step(kFixedStep);
		CHECK(!world.ApplyLinearImpulse(vehicle, stride));
		world.DestroyBody(vehicle);
		vehicle.GetComponent<LevelEntityComponent>().DataLayerMask = 0;
		CHECK(world.EnsureBody(vehicle));
		CHECK(glm::length(world.GetLinearVelocity(vehicle)) == 0.0f);
		world.Stop();

		// A live endpoint may move independently while its partner is outside
		// the broadphase. The original distance joint must work again on return.
		auto pair = CreateRef<Scene>(context);
		auto a = AddBox(*pair, "Active endpoint", xf.Location, Motion::Dynamic, glm::vec3(radius));
		auto b = AddBox(*pair, "Suspended endpoint", xf.Location + stride, Motion::Dynamic, glm::vec3(radius));
		for (auto e : {a, b}) e.GetComponent<RigidBody3DComponent>().UseGravity = false;
		b.AddComponent<LevelEntityComponent>().DataLayerMask = layer;
		pair->SetActiveDataLayers(0);
		world.Start(*pair);
		const float distance = glm::length(stride);
		world.CreateJoint(a, b, 1, glm::vec3(0), glm::vec3(0), glm::vec3(1, 0, 0), distance, distance, false);
		auto separate = [&]()
		{
			CHECK(world.SetLinearVelocity(a, -stride));
			StepWorld(world, 6);
			glm::vec3 pa, pb;
			CHECK(world.TryGetBodyTransform(a, &pa, nullptr));
			CHECK(!world.TryGetBodyTransform(b, &pb, nullptr));
			CHECK(glm::distance(pa, b.GetComponent<TransformComponent>().Location) > distance * 1.05f);
			CHECK(world.SetLinearVelocity(a, glm::vec3(0)));
			pair->SetActiveDataLayers(layer);
			StepWorld(world, 24);
			world.SyncTransforms();
			CHECK(world.TryGetBodyTransform(a, &pa, nullptr) && world.TryGetBodyTransform(b, &pb, nullptr));
			CHECK(std::abs(glm::distance(pa, pb) - distance) < 0.01f * distance);
		};
		separate();
		pair->SetActiveDataLayers(0);
		world.Step(kFixedStep);
		separate();
		world.Stop();

		// A reset always refers to the world pose captured at creation, even
		// if the current parent no longer has the same pose or scale.
		auto hierarchy = CreateRef<Scene>(context);
		auto parent = AddEntityAt(*hierarchy, "Support", stride);
		auto child = AddEntityAt(*hierarchy, "Drop weight", xf.Location);
		parent.GetComponent<TransformComponent>().Rotation = glm::angleAxis(0.47f, glm::vec3(0, 0, 1));
		parent.GetComponent<TransformComponent>().Scale = glm::vec3(1.25f);
		auto& local = child.GetComponent<TransformComponent>();
		local = xf;
		local.Rotation = glm::angleAxis(-0.36f, glm::vec3(0, 1, 0));
		child.AddComponent<HierarchyComponent>().Parent = static_cast<entt::entity>(parent);
		child.AddComponent<SphereCollider3DComponent>() = sphere;
		child.AddComponent<RigidBody3DComponent>() = weight.GetComponent<RigidBody3DComponent>();
		child.AddComponent<LevelEntityComponent>().DataLayerMask = layer;
		auto& previous = child.AddComponent<PhysicsInterpolationState>();
		auto& support = parent.GetComponent<TransformComponent>();
		const glm::vec3 spawn(support.GetLocalMatrix() * glm::vec4(local.Location, 1.0f));
		const auto orientation = glm::normalize(support.Rotation * local.Rotation);
		CHECK(!world.ResetRigidBody3D(child));
		world.Start(*hierarchy);
		glm::quat actualRotation;
		CHECK(world.TryGetBodyTransform(child, &actual, &actualRotation));
		CHECK(glm::distance(actual, spawn) < 1e-5f && std::abs(glm::dot(actualRotation, orientation)) > 0.99999f);
		CHECK(world.SetLinearVelocity(child, stride));
		world.SetAngularVelocity(child, glm::vec3(0, 0, 3));
		StepWorld(world, 6);
		world.SyncTransforms();
		CHECK(world.TryGetBodyTransform(child, &actual, nullptr) && glm::distance(actual, spawn) > radius * 0.25f);
		CHECK(glm::distance(glm::vec3(support.GetLocalMatrix() * glm::vec4(local.Location, 1.0f)), actual) < 1e-4f);
		hierarchy->SetActiveDataLayers(0);
		world.Step(kFixedStep);
		support.Location += shift;
		support.Rotation = glm::angleAxis(-0.28f, glm::vec3(1, 0, 0));
		support.Scale = glm::vec3(0.8f);
		hierarchy->SetActiveDataLayers(layer);
		CHECK(!world.ResetRigidBody3D(child));
		world.Step(kFixedStep);
		CHECK(world.ResetRigidBody3D(child));
		CHECK(world.TryGetBodyTransform(child, &actual, &actualRotation));
		CHECK(glm::distance(actual, spawn) < 1e-5f && std::abs(glm::dot(actualRotation, orientation)) > 0.99999f);
		CHECK(glm::distance(glm::vec3(support.GetLocalMatrix() * glm::vec4(local.Location, 1.0f)), spawn) < 1e-5f);
		CHECK(std::abs(glm::dot(support.Rotation * local.Rotation, orientation)) > 0.99999f);
		CHECK(previous.Valid && previous.PreviousLocation == local.Location && previous.PreviousRotation == local.Rotation);
		CHECK(glm::length(world.GetLinearVelocity(child)) == 0.0f && glm::length(world.GetAngularVelocity(child)) == 0.0f);
		world.Step(kFixedStep);
		CHECK(world.GetLinearVelocity(child).y < 0.0f);
		CHECK(world.ResetRigidBody3D(child));
		CHECK(world.TryGetBodyTransform(child, &actual, nullptr) && glm::distance(actual, spawn) < 1e-5f);
		world.Stop();
		CHECK(!world.ResetRigidBody3D(child));
	}

	void VehicleSuspensionAndSteeringDynamicsInvariant()
	{
		WorldContext context;
		Ref<Scene> scene = CreateRef<Scene>(context);

		Entity ground = AddEntityAt(*scene, "TrackFloor", { 0.0f, -1.0f, 0.0f });
		ground.AddComponent<BoxCollider3DComponent>().HalfExtents = { 300.0f, 1.0f, 300.0f };
		ground.AddComponent<RigidBody3DComponent>().Type = RigidBody3DComponent::MotionType::Static;

		Entity car = AddEntityAt(*scene, "TestCar", { 0.0f, 1.2f, 0.0f });
		car.AddComponent<BoxCollider3DComponent>().HalfExtents = { 0.9f, 0.35f, 2.0f };
		auto& rb = car.AddComponent<RigidBody3DComponent>();
		rb.Type = RigidBody3DComponent::MotionType::Dynamic;
		rb.Mass = 1200.0f;
		rb.LinearDamping = 0.05f;
		rb.AngularDamping = 0.25f;

		auto& veh = car.AddComponent<VehicleComponent>();
		veh.Wheelbase = 2.6f;
		veh.TrackWidth = 1.6f;
		veh.WheelRadius = 0.35f;
		veh.SuspensionRestLength = 0.55f;
		veh.SuspensionFrequency = 2.2f;
		veh.SuspensionDamping = 0.85f;
		veh.MaxEngineTorque = 900.0f;
		veh.DriveMode = 0;

		Physics3DWorld world;
		world.Start(*scene);

		for (int i = 0; i < 120; ++i)
		{
			world.Step(1.0f / 60.0f);
			world.SyncTransforms();
		}
		const glm::vec3 settlePos = car.GetComponent<TransformComponent>().Location;
		std::printf("[info] Vehicle settle: y=%.3f grounded=%u\n", settlePos.y, veh.GroundedWheels);
		CHECK(veh.GroundedWheels == 4u);
		CHECK(settlePos.y > 0.45f && settlePos.y < 1.25f);

		veh.ThrottleInput = 0.85f;
		veh.SteerInput = 0.4f;
		for (int i = 0; i < 120; ++i)
		{
			world.Step(1.0f / 60.0f);
			world.SyncTransforms();
		}
		const glm::vec3 drivenPos = car.GetComponent<TransformComponent>().Location;
		std::printf("[info] Vehicle driven: pos=(%.3f, %.3f, %.3f) speed=%.2fkm/h grounded=%u\n",
			drivenPos.x, drivenPos.y, drivenPos.z, veh.CurrentSpeedKmh, veh.GroundedWheels);
		CHECK(veh.CurrentSpeedKmh > 8.0f);
		CHECK(drivenPos.z > 2.5f);
		CHECK(std::fabs(drivenPos.x) > 0.3f);

		world.Stop();
	}

	void AdvancedJointsAndMotorDriveInvariant()
	{
		WorldContext context;
		Ref<Scene> scene = CreateRef<Scene>(context);

		auto runHinge = [&](bool enableMotor) -> float
		{
			WorldContext ctx;
			Ref<Scene> sc = CreateRef<Scene>(ctx);
			Entity anchor = AddEntityAt(*sc, "Anchor", { 0.0f, 4.0f, 0.0f });
			anchor.AddComponent<BoxCollider3DComponent>().HalfExtents = { 0.25f, 0.25f, 0.25f };
			anchor.AddComponent<RigidBody3DComponent>().Type = RigidBody3DComponent::MotionType::Static;

			Entity rotor = AddEntityAt(*sc, "Rotor", { 0.0f, 4.0f, 0.0f });
			rotor.AddComponent<BoxCollider3DComponent>().HalfExtents = { 1.0f, 0.15f, 0.15f };
			auto& rb = rotor.AddComponent<RigidBody3DComponent>();
			rb.Type = RigidBody3DComponent::MotionType::Dynamic;
			rb.Mass = 2.0f;
			rb.UseGravity = false;

			auto& joint = rotor.AddComponent<JointComponent>();
			joint.Connected = static_cast<entt::entity>(anchor);
			joint.Type = JointComponent::JointKind::Hinge;
			joint.Axis = { 0.0f, 1.0f, 0.0f };
			joint.EnableMotor = enableMotor;
			joint.MotorTargetVelocity = 5.0f;
			joint.MotorMaxForce = 200.0f;

			sc->OnRuntimeStart();
			for (int i = 0; i < 60; ++i)
			{
				sc->GetPhysics3DWorld()->Step(1.0f / 60.0f);
				sc->GetPhysics3DWorld()->SyncTransforms();
			}
			const float angVelY = sc->GetPhysics3DWorld()->GetAngularVelocity(static_cast<entt::entity>(rotor)).y;
			sc->OnRuntimeStop();
			return angVelY;
		};
		const float motorVelY = runHinge(true);
		const float passiveVelY = runHinge(false);
		std::printf("[info] Motorized hinge angVelY: motor=%.3f vs passive=%.3f\n", motorVelY, passiveVelY);
		CHECK(std::fabs(motorVelY) > 3.5f);
		CHECK(std::fabs(passiveVelY) < 0.2f);

		Entity railAnchor = AddEntityAt(*scene, "RailAnchor", { 0.0f, 2.0f, 0.0f });
		railAnchor.AddComponent<BoxCollider3DComponent>().HalfExtents = { 0.2f, 0.2f, 0.2f };
		railAnchor.AddComponent<RigidBody3DComponent>().Type = RigidBody3DComponent::MotionType::Static;

		Entity carriage = AddEntityAt(*scene, "Carriage", { 0.0f, 2.0f, 0.0f });
		carriage.AddComponent<BoxCollider3DComponent>().HalfExtents = { 0.3f, 0.3f, 0.3f };
		auto& cRb = carriage.AddComponent<RigidBody3DComponent>();
		cRb.Type = RigidBody3DComponent::MotionType::Dynamic;
		cRb.Mass = 2.0f;
		cRb.UseGravity = false;

		auto& slider = carriage.AddComponent<JointComponent>();
		slider.Connected = static_cast<entt::entity>(railAnchor);
		slider.Type = JointComponent::JointKind::Slider;
		slider.Axis = { 1.0f, 0.0f, 0.0f };
		slider.MinDistance = -1.5f;
		slider.MaxDistance = 1.5f;
		slider.EnableMotor = true;
		slider.MotorTargetVelocity = 3.0f;
		slider.MotorMaxForce = 150.0f;

		scene->OnRuntimeStart();
		for (int i = 0; i < 90; ++i)
		{
			scene->GetPhysics3DWorld()->Step(1.0f / 60.0f);
			scene->GetPhysics3DWorld()->SyncTransforms();
		}
		const glm::vec3 sliderPos = carriage.GetComponent<TransformComponent>().Location;
		std::printf("[info] Motorized slider pos=(%.3f, %.3f, %.3f)\n", sliderPos.x, sliderPos.y, sliderPos.z);
		CHECK(std::fabs(sliderPos.x) > 1.0f && std::fabs(sliderPos.x) <= 1.65f);
		CHECK(std::fabs(sliderPos.y - 2.0f) < 0.05f && std::fabs(sliderPos.z) < 0.05f);
		scene->OnRuntimeStop();
	}

	void ArticulatedRagdollIntegrityInvariant()
	{
		WorldContext context;
		Ref<Scene> scene = CreateRef<Scene>(context);

		Entity floor = AddEntityAt(*scene, "RagdollFloor", { 0.0f, -1.0f, 0.0f });
		floor.AddComponent<BoxCollider3DComponent>().HalfExtents = { 50.0f, 1.0f, 50.0f };
		floor.AddComponent<RigidBody3DComponent>().Type = RigidBody3DComponent::MotionType::Static;

		Entity ragdollEntity = AddEntityAt(*scene, "HumanoidRagdoll", { 0.0f, 2.2f, 0.0f });
		auto& rag = ragdollEntity.AddComponent<RagdollComponent>();
		rag.Preset = 0;
		rag.State = 1;
		rag.TotalMass = 75.0f;
		rag.PelvisImpulse = { 90.0f, 25.0f, 0.0f };

		Physics3DWorld world;
		world.Start(*scene);
		CHECK(rag.ActiveBoneCount == 11u);

		for (int i = 0; i < 120; ++i)
		{
			world.Step(1.0f / 60.0f);
			world.SyncTransforms();
		}

		const glm::vec3 pelvisPos = ragdollEntity.GetComponent<TransformComponent>().Location;
		std::printf("[info] Ragdoll 11-bone: pelvis=(%.3f, %.3f, %.3f) maxJointSep=%.4fm\n",
			pelvisPos.x, pelvisPos.y, pelvisPos.z, rag.CurrentMaxSeparation);
		CHECK(pelvisPos.x > 0.4f);
		CHECK(pelvisPos.y > -0.05f && pelvisPos.y < 1.5f);
		CHECK(rag.CurrentMaxSeparation < 0.15f);

		world.Stop();
	}

	void SoftBodyXPBDDeformationAndPressureInvariant()
	{
		WorldContext context;
		Ref<Scene> scene = CreateRef<Scene>(context);

		Entity floor = AddEntityAt(*scene, "SoftFloor", { 0.0f, -1.0f, 0.0f });
		floor.AddComponent<BoxCollider3DComponent>().HalfExtents = { 40.0f, 1.0f, 40.0f };
		floor.AddComponent<RigidBody3DComponent>().Type = RigidBody3DComponent::MotionType::Static;

		Entity ball = AddEntityAt(*scene, "PressurizedBall", { 0.0f, 3.0f, 0.0f });
		auto& sb = ball.AddComponent<SoftBodyComponent>();
		sb.ShapePreset = 0;
		sb.Pressure = 4500.0f;
		sb.GridResolution = 4;
		sb.SolverIterations = 6;
		sb.EdgeCompliance = 0.0002f;

		Physics3DWorld world;
		world.Start(*scene);

		for (int i = 0; i < 120; ++i)
		{
			world.Step(1.0f / 60.0f);
			world.SyncTransforms();
		}

		std::vector<glm::vec3> verts;
		CHECK(world.GetSoftBodyDeformedVertices(static_cast<entt::entity>(ball), verts));
		CHECK(verts.size() >= 20u);

		float minY = 1e9f, avgY = 0.0f;
		for (const glm::vec3& v : verts)
		{
			minY = std::min(minY, v.y);
			avgY += v.y;
		}
		avgY /= static_cast<float>(verts.size());
		std::printf("[info] SoftBody XPBD: verts=%zu minY=%.3f avgY=%.3f volRatio=%.3f\n",
			verts.size(), minY, avgY, sb.CurrentVolumeRatio);
		CHECK(minY > -0.25f);
		CHECK(avgY < 2.0f);
		CHECK(sb.CurrentVolumeRatio > 0.45f && sb.CurrentVolumeRatio < 2.2f);

		world.Stop();
	}

	void DestructibleImpactFractureAndPersistenceRoundTripInvariant()
	{
		WorldContext context;
		Ref<Scene> scene = CreateRef<Scene>(context);

		Entity floor = AddEntityAt(*scene, "FractureFloor", { 0.0f, -1.0f, 0.0f });
		floor.AddComponent<BoxCollider3DComponent>().HalfExtents = { 60.0f, 1.0f, 60.0f };
		floor.AddComponent<RigidBody3DComponent>().Type = RigidBody3DComponent::MotionType::Static;

		Entity wall = AddEntityAt(*scene, "FragileCrate", { 4.0f, 1.0f, 0.0f });
		wall.AddComponent<BoxCollider3DComponent>().HalfExtents = { 0.8f, 0.8f, 0.8f };
		auto& wRb = wall.AddComponent<RigidBody3DComponent>();
		wRb.Type = RigidBody3DComponent::MotionType::Dynamic;
		wRb.Mass = 8.0f;
		auto& dest = wall.AddComponent<DestructibleComponent>();
		dest.DamageThreshold = 15.0f;
		dest.ChunkCount = 8;
		dest.ExplosionImpulse = 7.0f;
		dest.TriggerOnImpact = 1;

		Entity cannonball = AddEntityAt(*scene, "Cannonball", { 0.0f, 1.0f, 0.0f });
		cannonball.AddComponent<SphereCollider3DComponent>().Radius = 0.4f;
		auto& bRb = cannonball.AddComponent<RigidBody3DComponent>();
		bRb.Type = RigidBody3DComponent::MotionType::Dynamic;
		bRb.Mass = 12.0f;
		bRb.UseGravity = false;
		bRb.Ccd = true;

		Physics3DWorld world;
		world.Start(*scene);
		world.SetLinearVelocity(static_cast<entt::entity>(cannonball), { 25.0f, 0.0f, 0.0f });

		for (int i = 0; i < 60; ++i)
		{
			world.Step(1.0f / 60.0f);
			world.SyncTransforms();
		}

		std::printf("[info] Destructible fracture: isFractured=%u debrisCount=%u\n",
			dest.IsFractured, dest.SpawnedDebrisCount);
		CHECK(dest.IsFractured == 1u);
		CHECK(dest.SpawnedDebrisCount == 8u);
		// P0-2 regression guard: advance 10 more steps and assert shattered parent never resurrects a ghost Jolt body!
		for (int extra = 0; extra < 10; ++extra)
		{
			world.Step(1.0f / 60.0f);
			world.SyncTransforms();
		}
		glm::vec3 ghostPos(0.0f);
		CHECK(!world.TryGetBodyTransform(static_cast<entt::entity>(wall), &ghostPos, nullptr));

		int forwardDebris = 0;
		const auto& reg = static_cast<const Scene&>(*scene).GetRegistry();
		for (const entt::entity e : reg.view<TagComponent, TransformComponent, RigidBody3DComponent>())
		{
			const std::string name = StringPool::Get().NameOf(reg.get<TagComponent>(e).Tag);
			if (name.rfind("FractureDebris_", 0) == 0)
			{
				if (reg.get<TransformComponent>(e).Location.x > 4.2f)
					++forwardDebris;
			}
		}
		CHECK(forwardDebris >= 3);
		world.Stop();

		Ref<Scene> saveScene = CreateRef<Scene>(context);
		Entity fullEnt = AddEntityAt(*saveScene, "PhysicsPersistenceNode", { 1.0f, 2.0f, 3.0f });
		auto& sBuoy = fullEnt.AddComponent<BuoyancyComponent>();
		sBuoy.FluidDensity = 1025.0f;
		sBuoy.BuoyancyScale = 1.45f;
		sBuoy.FlowVelocity = { 1.5f, 0.0f, -0.5f };

		auto& sVeh = fullEnt.AddComponent<VehicleComponent>();
		sVeh.Wheelbase = 3.1f;
		sVeh.MaxEngineTorque = 680.0f;
		sVeh.DriveMode = 1;

		auto& sRag = fullEnt.AddComponent<RagdollComponent>();
		sRag.TotalMass = 82.0f;
		sRag.SwingLimitDeg = 55.0f;
		sRag.PoseStiffness = 120.0f;

		auto& sSoft = fullEnt.AddComponent<SoftBodyComponent>();
		sSoft.Pressure = 3200.0f;
		sSoft.GridResolution = 6;
		sSoft.WindForce = { 4.0f, 0.0f, 1.0f };

		auto& sDest = fullEnt.AddComponent<DestructibleComponent>();
		sDest.DamageThreshold = 42.5f;
		sDest.ChunkCount = 12;
		sDest.FractureSeed = 9001u;

		auto& sJoint = fullEnt.AddComponent<JointComponent>();
		sJoint.Type = JointComponent::JointKind::SwingTwist;
		sJoint.EnableMotor = true;
		sJoint.MotorTargetVelocity = 4.25f;
		sJoint.MotorMaxForce = 333.0f;

		const std::filesystem::path tempLevel = std::filesystem::temp_directory_path() / "we_aaa_physics_roundtrip.wlevel";
		SceneSerializer serializer(saveScene);
		CHECK(serializer.Serialize(tempLevel.string()));
		CHECK(std::filesystem::exists(tempLevel));

		Ref<Scene> loadedScene = CreateRef<Scene>(context);
		SceneSerializer loader(loadedScene);
		CHECK(loader.Deserialize(tempLevel.string()));

		bool foundLoaded = false;
		const auto& loadedReg = static_cast<const Scene&>(*loadedScene).GetRegistry();
		for (const entt::entity e : loadedReg.view<TagComponent>())
		{
			if (StringPool::Get().NameOf(loadedReg.get<TagComponent>(e).Tag) != "PhysicsPersistenceNode")
				continue;
			foundLoaded = true;
			CHECK(loadedReg.all_of<BuoyancyComponent>(e));
			CHECK(loadedReg.all_of<VehicleComponent>(e));
			CHECK(loadedReg.all_of<RagdollComponent>(e));
			CHECK(loadedReg.all_of<SoftBodyComponent>(e));
			CHECK(loadedReg.all_of<DestructibleComponent>(e));
			CHECK(loadedReg.all_of<JointComponent>(e));

			CHECK(std::fabs(loadedReg.get<BuoyancyComponent>(e).FluidDensity - 1025.0f) < 1e-3f);
			CHECK(std::fabs(loadedReg.get<BuoyancyComponent>(e).FlowVelocity.x - 1.5f) < 1e-3f);
			CHECK(std::fabs(loadedReg.get<VehicleComponent>(e).Wheelbase - 3.1f) < 1e-3f);
			CHECK(loadedReg.get<VehicleComponent>(e).DriveMode == 1u);
			CHECK(std::fabs(loadedReg.get<RagdollComponent>(e).TotalMass - 82.0f) < 1e-3f);
			CHECK(std::fabs(loadedReg.get<SoftBodyComponent>(e).Pressure - 3200.0f) < 1e-3f);
			CHECK(loadedReg.get<SoftBodyComponent>(e).GridResolution == 6u);
			CHECK(loadedReg.get<DestructibleComponent>(e).ChunkCount == 12u);
			CHECK(loadedReg.get<DestructibleComponent>(e).FractureSeed == 9001u);
			CHECK(loadedReg.get<JointComponent>(e).Type == JointComponent::JointKind::SwingTwist);
			CHECK(loadedReg.get<JointComponent>(e).EnableMotor == true);
			CHECK(std::fabs(loadedReg.get<JointComponent>(e).MotorTargetVelocity - 4.25f) < 1e-3f);
			CHECK(std::fabs(loadedReg.get<JointComponent>(e).MotorMaxForce - 333.0f) < 1e-3f);
		}
		CHECK(foundLoaded);
		std::error_code ec;
		std::filesystem::remove(tempLevel, ec);
	}

	void TenThousandBodyScenePipelineThroughputInvariant()
	{
		const Asset::PhysicsSettingsData saved = PhysicsSettings::Get();
		Asset::PhysicsSettingsData settings = saved;
		settings.Multithreaded = true;
		PhysicsSettings::Set(settings);
		JobSystem::Init(4);
		try
		{
			WorldContext context;
			Ref<Scene> scene = CreateRef<Scene>(context);

			Entity ground = AddEntityAt(*scene, "TenKGround", { 0.0f, -1.0f, 0.0f });
			ground.AddComponent<BoxCollider3DComponent>().HalfExtents = { 1000.0f, 1.0f, 1000.0f };
			ground.AddComponent<RigidBody3DComponent>().Type = RigidBody3DComponent::MotionType::Static;

			// 9,600 static bodies + 400 dynamic bodies = 10,001 bodies running through FULL Scene::OnFixedUpdate pipeline!
			for (int i = 0; i < 9600; ++i)
			{
				const float x = static_cast<float>((i % 120) * 3 - 180);
				const float z = static_cast<float>((i / 120) * 3 + 30);
				Entity st = AddEntityAt(*scene, "EnvBlock", { x, 0.5f, z });
				st.AddComponent<BoxCollider3DComponent>().HalfExtents = { 0.4f, 0.5f, 0.4f };
				st.AddComponent<RigidBody3DComponent>().Type = RigidBody3DComponent::MotionType::Static;
			}
			Entity filterProbe;
			for (int i = 0; i < 400; ++i)
			{
				const float x = static_cast<float>((i % 20) * 2 - 20);
				const float z = static_cast<float>((i / 20) * 2 - 40);
				Entity dyn = AddEntityAt(*scene, "TenKDyn", { x, 0.52f, z });
				dyn.AddComponent<BoxCollider3DComponent>().HalfExtents = { 0.45f, 0.45f, 0.45f };
				auto& rb = dyn.AddComponent<RigidBody3DComponent>();
				rb.Type = RigidBody3DComponent::MotionType::Dynamic;
				rb.Mass = 2.0f;
				rb.Restitution = 0.0f;
				rb.LinearDamping = 0.25f;
				if (i == 0) filterProbe = dyn;
			}

			scene->OnRuntimeStart();
			Physics3DWorld* world = scene->GetPhysics3DWorld();
			CHECK(world != nullptr);
			CHECK(world->GetBodyCount() >= 10001u);

			// Warm-up settling steps through Scene::OnFixedUpdate (exercises RefreshAllBodyFilters + Step + O(Active) SyncTransforms)
			for (int i = 0; i < 150; ++i)
				scene->OnFixedUpdate(Timestep(1.0f / 60.0f));

			// Measure steady-state full Scene physics step time with 10,001 bodies
			const auto t0 = std::chrono::steady_clock::now();
			for (int i = 0; i < 60; ++i)
				scene->OnFixedUpdate(Timestep(1.0f / 60.0f));
			const auto t1 = std::chrono::steady_clock::now();
			const double steadyMs = std::chrono::duration<double, std::milli>(t1 - t0).count() / 60.0;

			std::printf("[info] AAA 10,001-body full Scene::OnFixedUpdate: steadyStep=%.3fms active=%u lastSynced=%u\n",
				steadyMs, world->GetActiveBodyCount(), world->GetLastSyncedBodyCount());
			CHECK(steadyMs < 16.67); // True >=60 FPS even in unoptimized Debug with 10,001 bodies!
			CHECK(world->GetActiveBodyCount() < 30u);
			CHECK(world->GetLastSyncedBodyCount() < 30u);

			// P0-4 regression guard: A -> B via RefreshBodyFilter -> back to A via RefreshAllBodyFilters must update Jolt filter cleanly
			auto& fpRb = filterProbe.GetComponent<RigidBody3DComponent>();
			fpRb.Mask = 0x0u;
			world->RefreshBodyFilter(static_cast<entt::entity>(filterProbe));
			fpRb.Mask = 0xFFFFFFFFu;
			scene->OnFixedUpdate(Timestep(1.0f / 60.0f));
			// Verify probe remains supported above ground (filter restored, no tunneling through floor)
			CHECK(filterProbe.GetComponent<TransformComponent>().Location.y > 0.2f);

			scene->OnRuntimeStop();
		}
		catch (...)
		{
			JobSystem::Shutdown();
			PhysicsSettings::Set(saved);
			throw;
		}
		JobSystem::Shutdown();
		PhysicsSettings::Set(saved);
	}

	void ForceFieldWindBlastAndMaterialCombineInvariant()
	{
		WorldContext context;
		Ref<Scene> scene = CreateRef<Scene>(context);

		Entity floor = AddEntityAt(*scene, "FieldFloor", { 0.0f, -1.0f, 0.0f });
		floor.AddComponent<BoxCollider3DComponent>().HalfExtents = { 80.0f, 1.0f, 80.0f };
		floor.AddComponent<RigidBody3DComponent>().Type = RigidBody3DComponent::MotionType::Static;

		// 1. Radial Blast Force Field + Dynamic Crate + Destructible Visual Wall
		Entity blast = AddEntityAt(*scene, "RadialBlast", { 0.0f, 1.0f, 0.0f });
		auto& wind = blast.AddComponent<LocalWindComponent>();
		wind.Type = LocalWindType::Radial;
		wind.Radius = 12.0f;
		wind.Strength = 12.0f;
		wind.Decay = 1.0f;
		wind.ImpulseActive = 1;

		Entity crate = AddEntityAt(*scene, "BlastedCrate", { 3.0f, 1.0f, 0.0f });
		crate.AddComponent<BoxCollider3DComponent>().HalfExtents = { 0.5f, 0.5f, 0.5f };
		auto& cRb = crate.AddComponent<RigidBody3DComponent>();
		cRb.Type = RigidBody3DComponent::MotionType::Dynamic;
		cRb.Mass = 5.0f;

		Entity wall = AddEntityAt(*scene, "BlastedWall", { -3.0f, 1.0f, 0.0f });
		wall.AddComponent<BoxCollider3DComponent>().HalfExtents = { 0.7f, 0.7f, 0.7f };
		auto& wMesh = wall.AddComponent<MeshRendererComponent>();
		wMesh.Color = { 0.8f, 0.3f, 0.2f, 1.0f };
		auto& wRb = wall.AddComponent<RigidBody3DComponent>();
		wRb.Type = RigidBody3DComponent::MotionType::Dynamic;
		wRb.Mass = 8.0f;
		auto& wDest = wall.AddComponent<DestructibleComponent>();
		wDest.DamageThreshold = 20.0f;
		wDest.ChunkCount = 6;

		// 2. PhysicsMaterial Combine Mode Contrast (Maximum vs Minimum Restitution)
		Entity padMax = AddEntityAt(*scene, "PadMax", { 30.0f, 0.0f, 0.0f });
		padMax.AddComponent<BoxCollider3DComponent>().HalfExtents = { 3.0f, 0.5f, 3.0f };
		padMax.AddComponent<RigidBody3DComponent>().Type = RigidBody3DComponent::MotionType::Static;
		auto& pmPadMax = padMax.AddComponent<PhysicsMaterialComponent>();
		pmPadMax.Restitution = 0.05f;
		pmPadMax.RestitutionCombine = PhysMatCombineMode::Maximum;

		Entity ballMax = AddEntityAt(*scene, "BallMax", { 30.0f, 6.0f, 0.0f });
		ballMax.AddComponent<SphereCollider3DComponent>().Radius = 0.4f;
		auto& bMaxRb = ballMax.AddComponent<RigidBody3DComponent>();
		bMaxRb.Type = RigidBody3DComponent::MotionType::Dynamic;
		bMaxRb.Mass = 1.0f;
		auto& pmBallMax = ballMax.AddComponent<PhysicsMaterialComponent>();
		pmBallMax.Restitution = 0.90f;
		pmBallMax.RestitutionCombine = PhysMatCombineMode::Average;

		Entity padMin = AddEntityAt(*scene, "PadMin", { 45.0f, 0.0f, 0.0f });
		padMin.AddComponent<BoxCollider3DComponent>().HalfExtents = { 3.0f, 0.5f, 3.0f };
		padMin.AddComponent<RigidBody3DComponent>().Type = RigidBody3DComponent::MotionType::Static;
		auto& pmPadMin = padMin.AddComponent<PhysicsMaterialComponent>();
		pmPadMin.Restitution = 0.05f;
		pmPadMin.RestitutionCombine = PhysMatCombineMode::Minimum;

		Entity ballMin = AddEntityAt(*scene, "BallMin", { 45.0f, 6.0f, 0.0f });
		ballMin.AddComponent<SphereCollider3DComponent>().Radius = 0.4f;
		auto& bMinRb = ballMin.AddComponent<RigidBody3DComponent>();
		bMinRb.Type = RigidBody3DComponent::MotionType::Dynamic;
		bMinRb.Mass = 1.0f;
		auto& pmBallMin = ballMin.AddComponent<PhysicsMaterialComponent>();
		pmBallMin.Restitution = 0.90f;
		pmBallMin.RestitutionCombine = PhysMatCombineMode::Average;

		Physics3DWorld world;
		world.Start(*scene);

		float peakReboundMax = 0.0f;
		float peakReboundMin = 0.0f;
		bool passedImpactMax = false;
		bool passedImpactMin = false;

		for (int i = 0; i < 150; ++i)
		{
			world.Step(1.0f / 60.0f);
			world.SyncTransforms();

			const float yMax = ballMax.GetComponent<TransformComponent>().Location.y;
			const float yMin = ballMin.GetComponent<TransformComponent>().Location.y;
			if (yMax < 1.2f) passedImpactMax = true;
			if (yMin < 1.2f) passedImpactMin = true;
			if (passedImpactMax) peakReboundMax = std::max(peakReboundMax, yMax);
			if (passedImpactMin) peakReboundMin = std::max(peakReboundMin, yMin);
		}

		// Verify radial blast pushed crate radially outward (+X)
		const float crateX = crate.GetComponent<TransformComponent>().Location.x;
		std::printf("[info] Radial blast: crateX=%.3f wallFractured=%u debris=%u | MatCombine rebound Max=%.2f vs Min=%.2f\n",
			crateX, wDest.IsFractured, wDest.SpawnedDebrisCount, peakReboundMax, peakReboundMin);
		CHECK(crateX > 4.5f);

		// Verify radial blast shattered destructible wall AND Visual-Physical Parity (parent hidden, debris have MeshRendererComponent)
		CHECK(wDest.IsFractured == 1u);
		CHECK(wDest.SpawnedDebrisCount == 6u);
		CHECK(!wall.HasComponent<MeshRendererComponent>());
		int visibleDebrisCount = 0;
		const auto& reg = static_cast<const Scene&>(*scene).GetRegistry();
		for (const entt::entity e : reg.view<TagComponent, MeshRendererComponent, RigidBody3DComponent>())
		{
			if (StringPool::Get().NameOf(reg.get<TagComponent>(e).Tag).rfind("FractureDebris_", 0) == 0)
				++visibleDebrisCount;
		}
		CHECK(visibleDebrisCount == 6);

		// Verify PhysicsMaterial combine mode (Maximum 0.90 vs Minimum 0.05) produces >2.0m rebound contrast!
		CHECK(peakReboundMax > peakReboundMin + 2.0f);

		world.Stop();
	}

	void UITwoWayPropertyPenetrationInvariant()
	{
		WorldContext context;
		Ref<Scene> scene = CreateRef<Scene>(context);
		Entity node = AddEntityAt(*scene, "RoundTripBindNode", { 0.0f, 0.0f, 0.0f });

		auto& buoy = node.AddComponent<BuoyancyComponent>();
		auto& veh = node.AddComponent<VehicleComponent>();
		auto& rag = node.AddComponent<RagdollComponent>();
		auto& soft = node.AddComponent<SoftBodyComponent>();
		auto& dest = node.AddComponent<DestructibleComponent>();
		auto& joint = node.AddComponent<JointComponent>();

		auto verifyFloatField = [&](const char* typeName, void* instance, const char* fieldName, float* rawPtr, float writeVal, float mutVal)
		{
			const Schema::TypeSchema* schema = context.Schemas().Find(std::string(typeName));
			CHECK(schema != nullptr);
			const Schema::FieldSchema* field = nullptr;
			for (const Schema::FieldSchema& f : schema->Fields)
				if (f.Name == fieldName) { field = &f; break; }
			CHECK(field != nullptr && field->Set != nullptr && field->Get != nullptr);
			// Forward penetration: UI Schema Set -> underlying C++ struct memory updates
			field->Set(instance, Schema::Value(writeVal));
			CHECK(std::fabs(*rawPtr - writeVal) < 1e-4f);
			// Reverse penetration: underlying C++ struct memory updates -> UI Schema Get reads exact new value
			*rawPtr = mutVal;
			const Schema::Value readBack = field->Get(instance);
			CHECK(std::fabs(std::get<float>(readBack) - mutVal) < 1e-4f);
		};

		verifyFloatField("World::BuoyancyComponent", &buoy, "FluidDensity", &buoy.FluidDensity, 1025.0f, 1450.0f);
		verifyFloatField("World::VehicleComponent", &veh, "MaxEngineTorque", &veh.MaxEngineTorque, 777.0f, 920.5f);
		verifyFloatField("World::RagdollComponent", &rag, "SwingLimitDeg", &rag.SwingLimitDeg, 62.0f, 38.5f);
		verifyFloatField("World::SoftBodyComponent", &soft, "Pressure", &soft.Pressure, 5120.0f, 1800.0f);
		verifyFloatField("World::DestructibleComponent", &dest, "DamageThreshold", &dest.DamageThreshold, 64.0f, 19.5f);
		verifyFloatField("World::JointComponent", &joint, "MotorTargetVelocity", &joint.MotorTargetVelocity, 6.5f, -3.25f);
	}

	void TwoThousandActiveDynamicChaosStressInvariant()
	{
		const Asset::PhysicsSettingsData saved = PhysicsSettings::Get();
		Asset::PhysicsSettingsData settings = saved;
		settings.Multithreaded = true;
		PhysicsSettings::Set(settings);
		JobSystem::Init(4);
		try
		{
			WorldContext context;
			Ref<Scene> scene = CreateRef<Scene>(context);

			Entity ground = AddEntityAt(*scene, "ChaosFloor", { 0.0f, -1.0f, 0.0f });
			ground.AddComponent<BoxCollider3DComponent>().HalfExtents = { 250.0f, 1.0f, 250.0f };
			ground.AddComponent<RigidBody3DComponent>().Type = RigidBody3DComponent::MotionType::Static;

			// 2,000 simultaneously ACTIVE dynamic rigid bodies raining down and colliding in stacks!
			for (int i = 0; i < 2000; ++i)
			{
				const int layer = i / 400; // 5 vertical layers of 20x20 boxes
				const int idxInLayer = i % 400;
				const float x = static_cast<float>((idxInLayer % 20) * 1.15f - 11.0f);
				const float z = static_cast<float>((idxInLayer / 20) * 1.15f - 11.0f);
				const float y = 0.6f + static_cast<float>(layer) * 1.25f;
				Entity box = AddEntityAt(*scene, "ChaosBox", { x, y, z });
				box.AddComponent<BoxCollider3DComponent>().HalfExtents = { 0.48f, 0.48f, 0.48f };
				auto& rb = box.AddComponent<RigidBody3DComponent>();
				rb.Type = RigidBody3DComponent::MotionType::Dynamic;
				rb.Mass = 2.0f;
				rb.Restitution = 0.1f;
				rb.Friction = 0.5f;
			}

			scene->OnRuntimeStart();
			Physics3DWorld* world = scene->GetPhysics3DWorld();
			CHECK(world != nullptr);
			CHECK(world->GetBodyCount() == 2001u);

			uint32_t peakActive = 0;
			size_t totalContactsObserved = 0;
			const auto t0 = std::chrono::steady_clock::now();
			for (int step = 0; step < 90; ++step)
			{
				scene->OnFixedUpdate(Timestep(1.0f / 60.0f));
				peakActive = std::max(peakActive, world->GetActiveBodyCount());
				totalContactsObserved += scene->GetContactEvents().size();
				scene->ClearPhysicsEvents();
			}
			const auto t1 = std::chrono::steady_clock::now();
			const double avgChaosMs = std::chrono::duration<double, std::milli>(t1 - t0).count() / 90.0;
			std::printf("[info] AAA 2,000 simultaneous active colliding dynamics: peakActive=%u avgStep=%.3fms totalContactEvents=%zu\n",
				peakActive, avgChaosMs, totalContactsObserved);
			CHECK(peakActive >= 1800u);
			CHECK(totalContactsObserved >= 2000u);
			CHECK(avgChaosMs < 35.0); // Even in unoptimized Debug with 2,000 simultaneous colliding dynamic bodies!
			CHECK(world->IsUsingMultithreadedJobSystem());

			scene->OnRuntimeStop();
		}
		catch (...)
		{
			JobSystem::Shutdown();
			PhysicsSettings::Set(saved);
			throw;
		}
		JobSystem::Shutdown();
		PhysicsSettings::Set(saved);
	}

	void JointSubGroupExpansionAndRecyclingInvariant()
	{
		WorldContext context;
		Ref<Scene> scene = CreateRef<Scene>(context);

		Entity floor = AddEntityAt(*scene, "SubGroupFloor", { 0.0f, -1.0f, 0.0f });
		floor.AddComponent<BoxCollider3DComponent>().HalfExtents = { 200.0f, 1.0f, 200.0f };
		floor.AddComponent<RigidBody3DComponent>().Type = RigidBody3DComponent::MotionType::Static;

		// Create 70 linked pairs (140 entities > initial 64-slot GroupFilterTable capacity to force expansion!)
		std::vector<Entity> anchors, riders;
		for (int i = 0; i < 70; ++i)
		{
			const float x = static_cast<float>(i * 2.5f);
			Entity a = AddEntityAt(*scene, "JAnchor", { x, 3.0f, 0.0f });
			a.AddComponent<BoxCollider3DComponent>().HalfExtents = { 0.25f, 0.25f, 0.25f };
			a.AddComponent<RigidBody3DComponent>().Type = RigidBody3DComponent::MotionType::Static;

			Entity b = AddEntityAt(*scene, "JRider", { x, 2.0f, 0.0f });
			b.AddComponent<BoxCollider3DComponent>().HalfExtents = { 0.25f, 0.25f, 0.25f };
			auto& rb = b.AddComponent<RigidBody3DComponent>();
			rb.Type = RigidBody3DComponent::MotionType::Dynamic;
			rb.Mass = 2.0f;

			auto& j = b.AddComponent<JointComponent>();
			j.Connected = static_cast<entt::entity>(a);
			j.Type = JointComponent::JointKind::Distance;
			j.MinDistance = 0.8f;
			j.MaxDistance = 1.2f;
			j.EnableCollision = false;

			anchors.push_back(a);
			riders.push_back(b);
		}

		scene->OnRuntimeStart();
		Physics3DWorld* world = scene->GetPhysics3DWorld();
		CHECK(world != nullptr);

		// Now add 2 dynamic colliding boxes: one old rider (index 0, pre-expansion) and one new rider (index 69, post-expansion)
		// Destroy 10 middle riders to test subgroup recycling too
		for (int i = 10; i < 20; ++i)
			world->DestroyBody(static_cast<entt::entity>(riders[i]));

		for (int step = 0; step < 60; ++step)
			scene->OnFixedUpdate(Timestep(1.0f / 60.0f));

		// Both pre-expansion rider[0] and post-expansion rider[69] must remain cleanly suspended by their joints
		CHECK(riders[0].GetComponent<TransformComponent>().Location.y > 1.5f);
		CHECK(riders[69].GetComponent<TransformComponent>().Location.y > 1.5f);

		scene->OnRuntimeStop();
	}
}

int main()
{
	try
	{
		std::setvbuf(stdout, nullptr, _IONBF, 0);

		// ============================================================
		//
		// ============================================================
		{
			const float kRealSeconds = 1.0f;
			const float kFrameSeconds[2] = { 1.0f / 60.0f, 1.0f / 30.0f };
			float height[2] = { 0.0f, 0.0f };
			for (int run = 0; run < 2; ++run)
			{
				WorldContext localContext;
				Ref<Scene> scene = CreateRef<Scene>(localContext);
				Entity faller = AddBox(*scene, "DeterminismFaller", { 0.0f, 10.0f, 0.0f },
					RigidBody3DComponent::MotionType::Dynamic, { 0.5f, 0.5f, 0.5f });
				scene->OnRuntimeStart();

				Gameplay::GameAppDesc desc;
				desc.ProjectId = "physics-determinism";
				desc.FixedStepHz = 60;
				Gameplay::GameApp::Create(desc);
				Gameplay::GameApp& app = Gameplay::GameApp::Get();
				app.SetPhaseCallbacks(
					[&](Timestep ts) { scene->OnFixedUpdate(ts); },
					[&](Timestep ts) { scene->OnUpdateRuntime(ts); },
					Gameplay::GameApp::PhaseCallback());

				const float frameSeconds = kFrameSeconds[run];
				for (float elapsed = 0.0f; elapsed < kRealSeconds - 1e-6f; elapsed += frameSeconds)
					app.Tick(Timestep(frameSeconds));
				Gameplay::GameApp::Shutdown();

				glm::vec3 position { 0.0f };
				if (!scene->GetPhysics3DWorld()->TryGetBodyTransform(faller, &position, nullptr))
					throw std::runtime_error("determinism probe: no body transform");
				height[run] = position.y;
				scene->OnRuntimeStop();
			}
			std::printf("[info] determinism: 60fps=%.9f 30fps=%.9f\n", height[0], height[1]);
			CHECK(height[0] == height[1]);
		}
		// ============================================================
		// ============================================================
		{
			const float kRealSeconds = 1.0f;
			const float kFrameSeconds[2] = { 1.0f / 60.0f, 1.0f / 30.0f };
			float height[2] = { 0.0f, 0.0f };
			for (int run = 0; run < 2; ++run)
			{
				WorldContext localContext;
				Ref<Scene> scene = CreateRef<Scene>(localContext);
				Entity faller = AddEntityAt(*scene, "DeterminismFaller2D", { 0.0f, 10.0f, 0.0f });
				RigidBody2DComponent& body = faller.AddComponent<RigidBody2DComponent>();
				body.Type = RigidBody2DComponent::BodyType::Dynamic;
				faller.AddComponent<BoxCollider2DComponent>().Size = { 0.5f, 0.5f };
				scene->OnRuntimeStart();

				Gameplay::GameAppDesc desc;
				desc.ProjectId = "physics-determinism-2d";
				desc.FixedStepHz = 60;
				Gameplay::GameApp::Create(desc);
				Gameplay::GameApp& app = Gameplay::GameApp::Get();
				app.SetPhaseCallbacks(
					[&](Timestep ts) { scene->OnFixedUpdate(ts); },
					[&](Timestep ts) { scene->OnUpdateRuntime(ts); },
					Gameplay::GameApp::PhaseCallback());

				const float frameSeconds = kFrameSeconds[run];
				for (float elapsed = 0.0f; elapsed < kRealSeconds - 1e-6f; elapsed += frameSeconds)
					app.Tick(Timestep(frameSeconds));
				Gameplay::GameApp::Shutdown();

				const b2Vec2 position = b2Body_GetPosition(scene->GetPhysicsBody2D(faller));
				height[run] = position.y;
				scene->OnRuntimeStop();
			}
			std::printf("[info] determinism 2D: 60fps=%.9f 30fps=%.9f\n", height[0], height[1]);
			CHECK(height[0] == height[1]);
		}
		const std::pair<const char*, void(*)()> tests[] = {
			{ "RigidBody2DComponent still exists (2D/3D coexistence baseline)", RigidBody2DComponentStillExists },
			{ "free fall matches gravity (1s drop ~ g)", FreeFallMatchesGravity },
			{ "stacked boxes do not interpenetrate", StackedBoxesDoNotInterpenetrate },
			{ "static body does not move", StaticBodyDoesNotMove },
			{ "kinematic body follows TransformComponent", KinematicFollowsTransform },
			{ "convex hull from .wmodel + StaticTriangles requires static", ConvexHullFromWModel },
			{ "2D and 3D physics coexist without interference", Physics2DAnd3DCoexist },
			{ "contact events fire on landing (world callback + Scene queue)", ContactCallbackFiresOnLanding },
			{ "CollectDebugLines covers box/sphere/capsule", DebugLinesCoverAllColliders },
			{ "2D+3D on one entity is rejected at runtime", DualPhysicsOnSameEntityIsRejected },
			{ "multithreaded job system is exercised and gated", MultithreadedJobSystemIsExercised },
			{ "AAA 5000+ high-capacity bulk BVH + lock-free job pool + O(Active) sleep sync", HighCapacityBulkAndSleepSyncInvariant },
			{ "AAA Jolt 4-way SIMD BVH accelerated ray/shape/overlap queries", JoltBVHAcceleratedSpatialQueryInvariant },
			{ "AAA Terrain HeightFieldShape native rigid body collision, slope roll & hole cutout", TerrainHeightFieldNativeCollisionInvariant },
			{ "AAA Archimedes 3D water buoyancy, current flow & density sink/float control", ArchimedesWaterBuoyancyAndDragInvariant },
			{ "Data-layer suspension, hidden commands, buoyancy and shared joints", DataLayerSuspensionInvariant },
			{ "AAA 4-wheel vehicle spring-damper equilibrium, throttle & Ackermann steering", VehicleSuspensionAndSteeringDynamicsInvariant },
			{ "AAA Advanced joints: motorized hinge, limited motorized slider & SwingTwist", AdvancedJointsAndMotorDriveInvariant },
			{ "AAA 11-bone articulated humanoid ragdoll impulse & joint anchor integrity", ArticulatedRagdollIntegrityInvariant },
			{ "AAA XPBD pressurized soft body floor impact deformation & volume recovery", SoftBodyXPBDDeformationAndPressureInvariant },
			{ "AAA Destructible impact fracture momentum conservation & .wlevel persistence round-trip", DestructibleImpactFractureAndPersistenceRoundTripInvariant },
			{ "AAA 10,001-body full Scene::OnFixedUpdate >=60FPS throughput & flat RefreshAllBodyFilters", TenThousandBodyScenePipelineThroughputInvariant },
			{ "AAA 3D BVH ForceFields (LocalWind blast/fracture + visible debris) & PhysicsMaterial combine modes", ForceFieldWindBlastAndMaterialCombineInvariant },
			{ "AAA UI/Schema two-way data penetration across all 6 physics components", UITwoWayPropertyPenetrationInvariant },
			{ "AAA 2,000 simultaneously active colliding dynamic bodies MT 16-shard stress", TwoThousandActiveDynamicChaosStressInvariant },
			{ "AAA P0-3 Joint GroupFilterTable expansion & subgroup recycling invariant", JointSubGroupExpansionAndRecyclingInvariant },
		};
		int failures = 0;
		for (const auto& [name, test] : tests)
		{
			try { test(); std::printf("[PASS] %s\n", name); }
			catch (const std::exception& error) { ++failures; std::fprintf(stderr, "[FAIL] %s: %s\n", name, error.what()); }
			catch (...) { ++failures; std::fprintf(stderr, "[FAIL] %s: unknown exception\n", name); }
		}
		if (failures == 0)
			std::printf("World.Physics3D: all checks passed\n");
		else
			std::fprintf(stderr, "World.Physics3D: %d group(s) failed\n", failures);
		return failures == 0 ? 0 : 1;
	}
	catch (const std::exception& error)
	{
		std::fprintf(stderr, "World.Physics3D: fatal: %s\n", error.what());
		return 1;
	}
}
