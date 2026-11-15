
#include "World/Core/WorldContext.h"
#include "World/Core/StringPool.h"
#include "World/Scene/Components.h"
#include "World/Scene/Scene.h"
#include "World/Scene/Entity.h"
#include "World/Scene/ISystem.h"
#include "World/Scene/Query.h"
#include <cmath>

#include <algorithm>
#include <cstdio>
#include <stdexcept>
#include <string>
#include <vector>

namespace
{
	void Check(bool condition, const char* expression, int line)
	{
		if (!condition)
			throw std::runtime_error(std::string("line ") + std::to_string(line) + ": " + expression);
	}
#define CHECK(expression) Check(static_cast<bool>(expression), #expression, __LINE__)

	struct VelocityTestComponent
	{
		glm::vec3 Linear{ 0.0f, 0.0f, 0.0f };
	};

	struct DisabledTestTag
	{
	};

	class CustomTestSystem : public World::ISystem
	{
	public:
		std::string_view Name() const override { return "CustomTestSystem"; }
		void Update(World::Scene& scene, World::Timestep dt) override
		{
			++UpdateCount;
			LastDt = dt.GetSeconds();
			auto q = scene.Query<World::TransformComponent>();
			q.Each([](World::TransformComponent& t) {
				t.Location.x += 10.0f;
			});
		}

		int UpdateCount = 0;
		float LastDt = 0.0f;
	};

	class PhaseProbeSystem : public World::ISystem
	{
	public:
		PhaseProbeSystem(std::string name, World::Gameplay::SystemPhase phase,
			std::vector<std::string> after, std::vector<std::string>* log)
			: m_Name(std::move(name)), m_Phase(phase), m_After(std::move(after)), m_Log(log) {}
		std::string_view Name() const override { return m_Name; }
		World::Gameplay::SystemPhase Phase() const override { return m_Phase; }
		std::vector<std::string> After() const override { return m_After; }
		void Update(World::Scene&, World::Timestep) override { m_Log->push_back(m_Name); }
	private:
		std::string m_Name;
		World::Gameplay::SystemPhase m_Phase;
		std::vector<std::string> m_After;
		std::vector<std::string>* m_Log;
	};
}

int main()
{
	try
	{
		using namespace World;

		WorldContext context;
		Scene scene(context);
		auto& registry = scene.GetRegistry();

		// ========================================================
		// ========================================================
		{
			auto q = scene.Query<TransformComponent>();
			CHECK(q.Empty());
			CHECK(q.Count() == 0);
		}

		// E1: Transform
		const entt::entity e1 = registry.create();
		registry.emplace<TransformComponent>(e1, glm::vec3(1.0f, 2.0f, 3.0f));

		// E2: Transform + Tag
		const entt::entity e2 = registry.create();
		registry.emplace<TransformComponent>(e2, glm::vec3(4.0f, 5.0f, 6.0f));
		registry.emplace<TagComponent>(e2, "Entity2");

		// E3: Transform + Tag + VelocityTestComponent
		const entt::entity e3 = registry.create();
		registry.emplace<TransformComponent>(e3, glm::vec3(7.0f, 8.0f, 9.0f));
		registry.emplace<TagComponent>(e3, "Entity3");
		registry.emplace<VelocityTestComponent>(e3, VelocityTestComponent{ glm::vec3(10.0f, 0.0f, 0.0f) });

		// E4: Transform + DisabledTestTag
		const entt::entity e4 = registry.create();
		registry.emplace<TransformComponent>(e4, glm::vec3(10.0f, 20.0f, 30.0f));
		registry.emplace<DisabledTestTag>(e4);

		// ========================================================
		// ========================================================
		{
			auto q = scene.Query<TransformComponent>();
			CHECK(!q.Empty());
			CHECK(q.Count() == 4);

			std::size_t visited = 0;
			q.Each([&visited](TransformComponent& transform) {
				transform.Location += glm::vec3(1.0f, 1.0f, 1.0f);
				++visited;
			});
			CHECK(visited == 4);

			CHECK(registry.get<TransformComponent>(e1).Location == glm::vec3(2.0f, 3.0f, 4.0f));
			CHECK(registry.get<TransformComponent>(e2).Location == glm::vec3(5.0f, 6.0f, 7.0f));
		}

		// ========================================================
		// ========================================================
		{
			auto q = scene.Query<TransformComponent>();
			std::vector<entt::entity> entities;
			q.Each([&entities](entt::entity entity, TransformComponent& transform) {
				entities.push_back(entity);
				(void)transform;
			});
			CHECK(entities.size() == 4);
			CHECK(entities[0] == e1 || entities[0] == e2 || entities[0] == e3 || entities[0] == e4);
		}

		// ========================================================
		// ========================================================
		{
			auto q = scene.Query<TransformComponent, TagComponent>();
			CHECK(q.Count() == 2);

			std::size_t visitedCount = 0;
			q.Each([&visitedCount, e2, e3](entt::entity entity, TransformComponent& transform, TagComponent& tag) {
				(void)transform;
				CHECK(entity == e2 || entity == e3);
				CHECK(StringPool::Get().NameOf(tag.Tag) == "Entity2" || StringPool::Get().NameOf(tag.Tag) == "Entity3");
				++visitedCount;
			});
			CHECK(visitedCount == 2);
		}

		// ========================================================
		// ========================================================
		{
			auto q = scene.Query<TransformComponent>().Without<DisabledTestTag>();
			CHECK(q.Count() == 3);

			bool foundDisabled = false;
			q.Each([&foundDisabled, e4](entt::entity entity, TransformComponent& transform) {
				(void)transform;
				if (entity == e4)
					foundDisabled = true;
			});
			CHECK(!foundDisabled);
		}

		// ========================================================
		// ========================================================
		{
			auto q = scene.Query<TransformComponent>().With<VelocityTestComponent>();
			CHECK(q.Count() == 1);

			entt::entity visitedEntity = entt::null;
			q.Each([&visitedEntity](entt::entity entity, TransformComponent& transform) {
				visitedEntity = entity;
				CHECK(transform.Location == glm::vec3(8.0f, 9.0f, 10.0f));
			});
			CHECK(visitedEntity == e3);

			std::size_t count = 0;
			q.Each([&count](TransformComponent& transform) {
				(void)transform;
				++count;
			});
			CHECK(count == 1);
		}

		// ========================================================
		// ========================================================
		{
			auto q = scene.Query<TransformComponent>()
				.With<TagComponent>()
				.Without<DisabledTestTag>();
			CHECK(q.Count() == 2);

			auto q2 = q.Without<VelocityTestComponent>();
			CHECK(q2.Count() == 1);

			entt::entity resultEntity = entt::null;
			q2.Each([&resultEntity](entt::entity entity, TransformComponent&) {
				resultEntity = entity;
			});
			CHECK(resultEntity == e2);
		}

		// ========================================================
		// ========================================================
		{
			const Scene& constScene = scene;
			auto constQ = constScene.Query<TransformComponent>();
			CHECK(constQ.Count() == 4);

			std::size_t constVisited = 0;
			constQ.Each([&constVisited](const TransformComponent& transform) {
				(void)transform.Location;
				++constVisited;
			});
			CHECK(constVisited == 4);

			constQ.Each([](entt::entity entity, const TransformComponent& transform) {
				(void)entity;
				(void)transform.Scale;
			});

			World::Query<const TransformComponent> directConstQ(registry);
			CHECK(directConstQ.Count() == 4);
		}

		// ========================================================
		// ========================================================
		{
			Scene pipeScene(context);
			pipeScene.EnsureDefaultFrameSystems();
			pipeScene.OnFixedUpdate(0.016f);
			pipeScene.OnUpdateRuntime(0.016f);

			const auto& timings = pipeScene.GetFrameSystemTimings();
			CHECK(timings.size() == 18);
			CHECK(timings[0].Name == "timer-system");       // PreFixed
			CHECK(timings[1].Name == "physics-2d");
			CHECK(timings[2].Name == "physics-3d");
			CHECK(timings[3].Name == "movement-system");
			CHECK(timings[4].Name == "water-buoyancy-system");
			CHECK(timings[5].Name == "smart-object-system");
			CHECK(timings[6].Name == "behavior-tree-system");
			CHECK(timings[7].Name == "navmesh-system");
			CHECK(timings[8].Name == "weather-system");
			CHECK(timings[9].Name == "transform-system");
			CHECK(timings[10].Name == "eqs-tactical-system");
			CHECK(timings[11].Name == "virtual-camera-system");
			CHECK(timings[12].Name == "camera-system");
			CHECK(timings[13].Name == "post-process-system");
			CHECK(timings[14].Name == "sprite-animation-system");
			CHECK(timings[15].Name == "animation-system");
			CHECK(timings[16].Name == "foliage-interaction-system");
			CHECK(timings[17].Name == "render-extract");
		}

		// ========================================================
		// ========================================================
		{
			Entity fluentEntity = Entity::CreateEntity(&scene, "FluentEntity");
			CHECK(fluentEntity.IsValid());
			CHECK(fluentEntity.HasComponent<TagComponent>());

			fluentEntity.Set<TransformComponent>(glm::vec3(100.0f, 200.0f, 300.0f))
				.With<VelocityTestComponent>(VelocityTestComponent{ glm::vec3(1.0f, 2.0f, 3.0f) })
				.With<DisabledTestTag>();

			CHECK(fluentEntity.HasComponent<TransformComponent>());
			CHECK(fluentEntity.HasComponent<VelocityTestComponent>());
			CHECK(fluentEntity.HasComponent<DisabledTestTag>());
			CHECK(fluentEntity.GetComponent<TransformComponent>().Location == glm::vec3(100.0f, 200.0f, 300.0f));
			CHECK(fluentEntity.GetComponent<VelocityTestComponent>().Linear == glm::vec3(1.0f, 2.0f, 3.0f));

			fluentEntity.Set<VelocityTestComponent>(VelocityTestComponent{ glm::vec3(4.0f, 5.0f, 6.0f) });
			CHECK(fluentEntity.GetComponent<VelocityTestComponent>().Linear == glm::vec3(4.0f, 5.0f, 6.0f));

			fluentEntity.Without<DisabledTestTag>();
			CHECK(!fluentEntity.HasComponent<DisabledTestTag>());

			fluentEntity.Without<VelocityTestComponent>()
				.With<DisabledTestTag>();
			CHECK(!fluentEntity.HasComponent<VelocityTestComponent>());
			CHECK(fluentEntity.HasComponent<DisabledTestTag>());
		}

		// ========================================================
		// ========================================================
		{
			Scene systemScene(context);
			auto& sysRef = systemScene.RegisterSystem<CustomTestSystem>();
			CHECK(sysRef.Name() == "CustomTestSystem");
			CHECK(sysRef.UpdateCount == 0);

			const entt::entity testEnt = systemScene.GetRegistry().create();
			systemScene.GetRegistry().emplace<TransformComponent>(testEnt, glm::vec3(1.0f, 2.0f, 3.0f));

			systemScene.OnFixedUpdate(0.016f);
			systemScene.OnUpdateRuntime(0.016f);

			CHECK(sysRef.UpdateCount == 1);
			CHECK(std::fabs(sysRef.LastDt - 0.016f) < 0.001f);
			CHECK(systemScene.GetRegistry().get<TransformComponent>(testEnt).Location.x == 11.0f);

			const auto& timings = systemScene.GetFrameSystemTimings();
			CHECK(timings.size() == 19);
			CHECK(timings[10].Name == "eqs-tactical-system");
			CHECK(timings[11].Name == "CustomTestSystem");
		}

		// ========================================================
		// ========================================================
		{
			Scene phaseScene(context);
			std::vector<std::string> log;
			phaseScene.RegisterSystem<PhaseProbeSystem>("SecondSystem",
				Gameplay::SystemPhase::Update, std::vector<std::string> { "FirstSystem" }, &log);
			phaseScene.RegisterSystem<PhaseProbeSystem>("FirstSystem",
				Gameplay::SystemPhase::Update, std::vector<std::string> {}, &log);
			phaseScene.RegisterSystem<PhaseProbeSystem>("LateSystem",
				Gameplay::SystemPhase::Late, std::vector<std::string> {}, &log);
			phaseScene.RegisterSystem<PhaseProbeSystem>("PreFixedSystem",
				Gameplay::SystemPhase::PreFixed, std::vector<std::string> {}, &log);

			phaseScene.OnFixedUpdate(0.016f);
			phaseScene.OnUpdateRuntime(0.016f);

			CHECK(log.size() == 4);
			CHECK(log[0] == "PreFixedSystem");
			const auto firstAt = std::find(log.begin(), log.end(), "FirstSystem");
			const auto secondAt = std::find(log.begin(), log.end(), "SecondSystem");
			CHECK(firstAt != log.end() && secondAt != log.end() && firstAt < secondAt);
			CHECK(log[3] == "LateSystem");

			const auto& phaseTimings = phaseScene.GetFrameSystemTimings();
			CHECK(phaseTimings.size() == 4 + 18);
			bool sawLate = false;
			for (const auto& timing : phaseTimings)
				sawLate = sawLate || timing.Name == "LateSystem";
			CHECK(sawLate);
		}

		// ========================================================
		// ========================================================
		{
			Scene observerScene(context);

			int transformAddedCount = 0;
			Entity lastAddedEntity;
			uint64_t addHandle = observerScene.OnAdd<TransformComponent>([&](Entity e) {
				++transformAddedCount;
				lastAddedEntity = e;
			});
			CHECK(addHandle > 0);

			int tagRemovedCount = 0;
			Entity lastRemovedEntity;
			uint64_t removeHandle = observerScene.OnRemove<TagComponent>([&](Entity e) {
				++tagRemovedCount;
				lastRemovedEntity = e;
			});
			CHECK(removeHandle > 0);

			Entity testEnt = observerScene.CreateEntityShell("ObserverTestEntity");
			CHECK(testEnt.IsValid());
			CHECK(testEnt.HasComponent<TagComponent>());
			CHECK(transformAddedCount == 0);

			testEnt.AddComponent(entt::type_id<TransformComponent>().hash());
			CHECK(transformAddedCount == 1);
			CHECK(lastAddedEntity == testEnt);

			testEnt.RemoveComponent<TagComponent>();
			CHECK(tagRemovedCount == 1);
			CHECK(lastRemovedEntity == testEnt);

			observerScene.RemoveComponentObserver(addHandle);
			observerScene.RemoveComponentObserver(removeHandle);

			Entity testEnt2 = observerScene.CreateEntityShell("ObserverTestEntity2");
			testEnt2.AddComponent(entt::type_id<TransformComponent>().hash());
			CHECK(transformAddedCount == 1);

			testEnt2.RemoveComponent<TagComponent>();
			CHECK(tagRemovedCount == 1);
		}

		// ========================================================
		// ========================================================
		{
			Scene moveScene(context);
			Entity mover = Entity::CreateEntity(&moveScene, "Mover")
				.Set<TransformComponent>(glm::vec3(0.0f, 0.0f, 0.0f))
				.With<VelocityComponent>(glm::vec3(10.0f, 20.0f, 30.0f));

			moveScene.OnUpdateRuntime(0.1f);
			moveScene.OnFixedUpdate(0.1f);
			CHECK(mover.GetComponent<TransformComponent>().Location.x == 1.0f);
			CHECK(mover.GetComponent<TransformComponent>().Location.y == 2.0f);
			CHECK(mover.GetComponent<TransformComponent>().Location.z == 3.0f);
		}

		// ========================================================
		// ========================================================
		{
			static_assert(sizeof(Entity) == 16, "Entity must be exactly 16 bytes");
			static_assert(std::is_trivially_copyable_v<Entity>, "Entity must be trivially copyable");
			static_assert(std::is_trivially_destructible_v<Entity>, "Entity must be trivially destructible");

			Entity danglingEntity;
			{
				auto tempScene = std::make_unique<Scene>(context);
				Entity raw = Entity::CreateRaw(tempScene.get());
				CHECK(raw.IsValid());
				CHECK(!raw.HasComponent<TagComponent>());
				CHECK(!raw.HasComponent<UUIDComponent>());

				std::vector<Entity> batch;
				tempScene->CreateEntities(100, batch);
				CHECK(batch.size() == 100);
				for (const auto& e : batch)
				{
					CHECK(e.IsValid());
				}

				Entity raw2 = Entity::CreateRaw(tempScene.get());
				tempScene->DestroyEntity(raw2);
				CHECK(!raw2.IsValid());

				Entity live = Entity::CreateRaw(tempScene.get());
				tempScene->OnRuntimeStart();
				tempScene->DestroyEntity(live);
				CHECK(tempScene->IsPendingDestroy(live));
				tempScene->FlushStructuralChanges();
				CHECK(!live.IsValid());
				tempScene->OnRuntimeStop();

				danglingEntity = raw;
				CHECK(danglingEntity.IsValid());
			}

			CHECK(!danglingEntity.IsValid());
		}

		std::puts("WorldQueryTests passed all assertions!");
		return 0;
	}
	catch (const std::exception& e)
	{
		std::fprintf(stderr, "WorldQueryTests failed: %s\n", e.what());
		return 1;
	}
}


