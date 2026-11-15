#include "World/Core/WorldContext.h"
#include "World/Gameplay/Framework/Behavior.h"
#include "World/Scene/Components.h"
#include "World/Scene/Entity.h"
#include "World/Scene/Scene.h"

#include <cmath>
#include <cstdio>
#include <stdexcept>
#include <string>

namespace
{
	void Check(bool condition, const char* expression, int line)
	{
		if (!condition)
			throw std::runtime_error(std::string("line ") + std::to_string(line) + ": " + expression);
	}
#define CHECK(expression) Check(static_cast<bool>(expression), #expression, __LINE__)

	class FloatExampleBehavior final : public World::Gameplay::IBehavior
	{
	public:
		static constexpr float Amplitude = 0.5f;
		static constexpr float AngularSpeed = 2.0f;

		const World::Gameplay::BehaviorDesc& GetDesc() const override
		{
			static const World::Gameplay::BehaviorDesc desc {
				"game", "example.float", 1
			};
			return desc;
		}

		void OnCreate(World::Entity self) override
		{
			(void)self;
			m_Time = 0.0f;
			++CreateCount;
		}

		void OnFixedUpdate(World::Entity self, World::Timestep dt) override
		{
			m_Time += static_cast<float>(dt.GetSeconds());
			if (!self.HasComponent<World::TransformComponent>())
				return;
			World::TransformComponent& transform = self.GetComponent<World::TransformComponent>();
			transform.Location.y = std::sin(m_Time * AngularSpeed) * Amplitude;
			transform.RecalculateTransform();
		}

		void OnDestroy(World::Entity self) override
		{
			(void)self;
			++DestroyCount;
		}

		float Time() const { return m_Time; }
		int CreateCount = 0;
		int DestroyCount = 0;

	private:
		float m_Time = 0.0f;
	};
}

int main()
{
	try
	{
		using namespace World;

		WorldContext context;
		Scene scene(context);

		entt::registry& registry = scene.GetRegistry();
		const entt::entity handle = registry.create();
		registry.emplace<UUIDComponent>(handle, UUID());
		registry.emplace<TransformComponent>(handle);
		Entity entity { &scene, handle };

		FloatExampleBehavior behavior;
		CHECK(behavior.GetDesc().StableId == "example.float");
		CHECK(behavior.GetDesc().ModuleId == "game");
		CHECK(behavior.GetDesc().SchemaVersion == 1);

		behavior.OnCreate(entity);
		CHECK(behavior.CreateCount == 1);
		CHECK(std::fabs(registry.get<TransformComponent>(handle).Location.y) < 1e-6f);

		const Timestep step(1.0 / 60.0);
		for (int i = 0; i < 60; ++i)
			behavior.OnFixedUpdate(entity, step);

		CHECK(std::fabs(behavior.Time() - 1.0f) < 1e-5f);
		CHECK(std::fabs(registry.get<TransformComponent>(handle).Location.y
			- std::sin(FloatExampleBehavior::AngularSpeed * 1.0f) * FloatExampleBehavior::Amplitude) < 1e-5f);

		behavior.OnCreate(entity);
		float peak = 0.0f;
		for (int i = 0; i < 30; ++i)
		{
			behavior.OnFixedUpdate(entity, step);
			peak = std::max(peak, std::fabs(registry.get<TransformComponent>(handle).Location.y));
		}
		CHECK(peak > 0.4f && peak <= FloatExampleBehavior::Amplitude + 1e-4f);

		behavior.OnDestroy(entity);
		CHECK(behavior.DestroyCount == 1);

		std::printf("World.Behavior: all checks passed\n");
		return 0;
	}
	catch (const std::exception& error)
	{
		std::fprintf(stderr, "World.Behavior FAILED: %s\n", error.what());
		return 1;
	}
}
