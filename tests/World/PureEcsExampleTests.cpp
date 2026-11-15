//

#include "wldpch.h"
#include "World/Core/Log.h"
#include "World/Core/WorldContext.h"
#include "World/Scene/Components.h"
#include "World/Scene/Entity.h"
#include "World/Scene/ISystem.h"
#include "World/Scene/Query.h"
#include "World/Scene/Scene.h"
#include "World/Script/Runtime/ScriptEngine.h"
#include "World/Script/Vm/LuauVm.h"

#include <cmath>
#include <cstdio>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <vector>

namespace
{
	using namespace World;

	void Check(bool condition, const char* expression, int line)
	{
		if (!condition)
			throw std::runtime_error(std::string("line ") + std::to_string(line) + ": " + expression);
	}
#define CHECK(...) Check(static_cast<bool>(__VA_ARGS__), #__VA_ARGS__, __LINE__)

	bool ApproxEqual(float a, float b, float eps = 0.001f)
	{
		return std::fabs(a - b) <= eps;
	}

	// =========================================================================
	// =========================================================================
	struct Position2D
	{
		float X = 0.0f;
		float Y = 0.0f;
	};

	struct Velocity2D
	{
		float Vx = 0.0f;
		float Vy = 0.0f;
	};

	struct Health
	{
		float Current = 100.0f;
		float Max = 100.0f;
	};

	struct DamageEvent
	{
		float Amount = 0.0f;
	};

	struct HeroTag {};
	struct MonsterTag {};
	struct DeadTag {};

	// =========================================================================
	// =========================================================================

	class DamageProcessingSystem : public World::ISystem
	{
	public:
		std::string_view Name() const override { return "DamageProcessingSystem"; }

		void Update(World::Scene& scene, World::Timestep dt) override
		{
			(void)dt;
			std::vector<entt::entity> deadEntities;
			std::vector<entt::entity> processedEntities;

			scene.Query<Health, DamageEvent>()
				.Each([&deadEntities, &processedEntities](entt::entity e, Health& health, const DamageEvent& dmg) {
					health.Current -= dmg.Amount;
					if (health.Current <= 0.0f)
					{
						health.Current = 0.0f;
						deadEntities.push_back(e);
					}
					processedEntities.push_back(e);
				});

			for (entt::entity e : deadEntities)
			{
				Entity entity(&scene, e);
				entity.Set<DeadTag>();
				scene.NotifyComponentAdded(entity, entt::type_id<DeadTag>().hash());
			}

			for (entt::entity e : processedEntities)
			{
				Entity entity(&scene, e);
				entity.Without<DamageEvent>();
			}
		}
	};

	class MovementSystem : public World::ISystem
	{
	public:
		std::string_view Name() const override { return "MovementSystem"; }

		void Update(World::Scene& scene, World::Timestep dt) override
		{
			const float delta = dt.GetSeconds();
			scene.Query<Position2D, const Velocity2D>()
				.Without<DeadTag>()
				.Each([delta](Position2D& pos, const Velocity2D& vel) {
					pos.X += vel.Vx * delta;
					pos.Y += vel.Vy * delta;
				});
		}
	};
}

int main()
{
	try
	{
		using namespace World;

		// -----------------------------------------------------------------
		// -----------------------------------------------------------------
		static_assert(std::is_standard_layout_v<Position2D>, "Position2D must be standard layout");
		static_assert(std::is_standard_layout_v<Velocity2D>, "Velocity2D must be standard layout");
		static_assert(std::is_standard_layout_v<Health>, "Health must be standard layout");
		static_assert(std::is_standard_layout_v<DamageEvent>, "DamageEvent must be standard layout");
		static_assert(std::is_empty_v<HeroTag>, "HeroTag must be a zero-byte tag");
		static_assert(std::is_empty_v<MonsterTag>, "MonsterTag must be a zero-byte tag");
		static_assert(std::is_empty_v<DeadTag>, "DeadTag must be a zero-byte tag");

		ScriptEngine::Init();
		WorldContext context;
		Scene scene(context);
		ScriptEngine::SetActiveScene(&scene);

		// -----------------------------------------------------------------
		// -----------------------------------------------------------------
		std::vector<Entity> deadEntityLog;
		uint64_t deathObserverHandle = scene.OnAdd<DeadTag>([&deadEntityLog](Entity deadEntity) {
			deadEntityLog.push_back(deadEntity);
		});
		CHECK(deathObserverHandle > 0);

		// -----------------------------------------------------------------
		// -----------------------------------------------------------------
		Entity hero = scene.CreateEntityShell("Hero")
			.Set<Position2D>(0.0f, 0.0f)
			.With<Velocity2D>(10.0f, 0.0f)
			.With<Health>(200.0f, 200.0f)
			.With<HeroTag>();

		auto& heroTransform = hero.AddComponent<TransformComponent>();
		heroTransform.Location = glm::vec3(0.0f, 0.0f, 0.0f);

		Entity goblin = scene.CreateEntityShell("Goblin")
			.Set<Position2D>(10.0f, 0.0f)
			.With<Velocity2D>(-2.0f, 0.0f)
			.With<Health>(30.0f, 30.0f)
			.With<MonsterTag>();

		Entity orc = scene.CreateEntityShell("Orc")
			.Set<Position2D>(25.0f, 10.0f)
			.With<Velocity2D>(0.0f, -1.0f)
			.With<Health>(150.0f, 150.0f)
			.With<MonsterTag>();

		CHECK(hero.IsValid());
		CHECK(goblin.IsValid());
		CHECK(orc.IsValid());
		CHECK(hero.HasComponent<HeroTag>());
		CHECK(goblin.HasComponent<MonsterTag>());
		CHECK(orc.HasComponent<MonsterTag>());
		CHECK(!goblin.HasComponent<DeadTag>());

		// -----------------------------------------------------------------
		// -----------------------------------------------------------------
		auto& dmgSys = scene.RegisterSystem<DamageProcessingSystem>();
		auto& moveSys = scene.RegisterSystem<MovementSystem>();
		CHECK(dmgSys.Name() == "DamageProcessingSystem");
		CHECK(moveSys.Name() == "MovementSystem");

		std::string runErr;
		bool luauOk = ScriptEngine::GetState().RunString(R"(
			ecs:AddSystem("LuauCombatEffectSystem", "Update", function(dt)
				local q = ecs:Query({"TransformComponent"})
				q:Each(function(e, t)
					t.Location = t.Location + vec3.new(0.0, 5.0 * dt, 0.0)
				end)
			end)
		)", "LuauCombatSystem", &runErr);
		CHECK(luauOk);

		// -----------------------------------------------------------------
		// -----------------------------------------------------------------

		goblin.Set<DamageEvent>(10.0f);
		orc.Set<DamageEvent>(25.0f);

		scene.OnUpdateRuntime(Timestep(1.0f));

		CHECK(ApproxEqual(goblin.GetComponent<Health>().Current, 20.0f));
		CHECK(ApproxEqual(orc.GetComponent<Health>().Current, 125.0f));
		CHECK(!goblin.HasComponent<DamageEvent>());
		CHECK(!orc.HasComponent<DamageEvent>());
		CHECK(!goblin.HasComponent<DeadTag>());
		CHECK(deadEntityLog.empty());

		CHECK(ApproxEqual(hero.GetComponent<Position2D>().X, 10.0f));
		CHECK(ApproxEqual(goblin.GetComponent<Position2D>().X, 8.0f));
		CHECK(ApproxEqual(orc.GetComponent<Position2D>().Y, 9.0f));

		CHECK(ApproxEqual(hero.GetComponent<TransformComponent>().Location.y, 5.0f));

		goblin.Set<DamageEvent>(50.0f);
		orc.Set<DamageEvent>(15.0f);

		scene.OnUpdateRuntime(Timestep(1.0f));

		CHECK(ApproxEqual(goblin.GetComponent<Health>().Current, 0.0f));
		CHECK(goblin.HasComponent<DeadTag>());
		CHECK(!goblin.HasComponent<DamageEvent>());
		CHECK(deadEntityLog.size() == 1);
		CHECK(deadEntityLog[0] == goblin);

		CHECK(ApproxEqual(orc.GetComponent<Health>().Current, 110.0f));
		CHECK(!orc.HasComponent<DeadTag>());

		CHECK(ApproxEqual(goblin.GetComponent<Position2D>().X, 8.0f));
		CHECK(ApproxEqual(hero.GetComponent<Position2D>().X, 20.0f));
		CHECK(ApproxEqual(orc.GetComponent<Position2D>().Y, 8.0f));

		CHECK(ApproxEqual(hero.GetComponent<TransformComponent>().Location.y, 10.0f));

		scene.OnUpdateRuntime(Timestep(1.0f));

		CHECK(ApproxEqual(goblin.GetComponent<Position2D>().X, 8.0f));
		CHECK(ApproxEqual(hero.GetComponent<Position2D>().X, 30.0f));
		CHECK(ApproxEqual(orc.GetComponent<Position2D>().Y, 7.0f));
		CHECK(deadEntityLog.size() == 1);

		CHECK(ApproxEqual(hero.GetComponent<TransformComponent>().Location.y, 15.0f));

		// -----------------------------------------------------------------
		// -----------------------------------------------------------------
		CHECK(scene.Query<Position2D>().Count() == 3);
		CHECK(scene.Query<MonsterTag>().Count() == 2);
		CHECK((scene.Query<MonsterTag, DeadTag>().Count() == 1));
		CHECK(scene.Query<MonsterTag>().Without<DeadTag>().Count() == 1);

		std::size_t aliveCombatantCount = 0;
		scene.Query<Health, Position2D>()
			.Without<DeadTag>()
			.Each([&aliveCombatantCount, goblin](entt::entity e, const Health& h, const Position2D& p) {
				(void)p;
				CHECK(e != static_cast<entt::entity>(goblin));
				CHECK(h.Current > 0.0f);
				++aliveCombatantCount;
			});
		CHECK(aliveCombatantCount == 2);

		const auto& timings = scene.GetFrameSystemTimings();
		CHECK(timings.size() >= 7);

		std::printf("[World.PureEcsExample] All Pure ECS end-to-end example assertions passed successfully!\n");
		return 0;
	}
	catch (const std::exception& e)
	{
		std::fprintf(stderr, "[World.PureEcsExample] Test failed with exception: %s\n", e.what());
		return 1;
	}
}
