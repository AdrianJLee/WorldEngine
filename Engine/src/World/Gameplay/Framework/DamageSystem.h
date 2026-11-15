#pragma once

#include "World/Core/Export.h"
#include "World/Core/StringPool.h"
#include "World/Scene/Components.h"
#include "World/Scene/Entity.h"
#include "World/Scene/Scene.h"

#include <entt.hpp>
#include <glm/glm.hpp>
#include <cstdint>
#include <functional>

namespace World::Gameplay
{
	enum class MitigationMode : uint8_t
	{
		Hyperbolic = 0,
		Flat = 1,
		Percentage = 2,
		Custom = 3
	};

	struct DamageFlags
	{
		static constexpr uint32_t None = 0;
		static constexpr uint32_t IgnoreArmor = 1 << 0;
		static constexpr uint32_t IgnoreShield = 1 << 1;
		static constexpr uint32_t IgnoreInvulnerability = 1 << 2;
	};

	enum class DamageType : uint8_t
	{
		Physical = 0,
		Fire,
		TrueDamage,
		Custom
	};

	struct DamageEvent
	{
		entt::entity Source = entt::null;
		entt::entity Target = entt::null;
		float Amount = 0.0f;
		DamageType Type = DamageType::Physical;
		NameId Tag;
		glm::vec3 HitPoint { 0.0f };
		glm::vec3 HitNormal { 0.0f, 1.0f, 0.0f };
		uint32_t Flags = DamageFlags::None;
	};

	struct DamageTakenEvent
	{
		entt::entity Target = entt::null;
		entt::entity Source = entt::null;
		float RawDamage = 0.0f;
		float MitigatedDamage = 0.0f;
		float ShieldAbsorbed = 0.0f;
		float HealthDamage = 0.0f;
		DamageType Type = DamageType::Physical;
		NameId Tag;
		glm::vec3 HitPoint { 0.0f };
		glm::vec3 HitNormal { 0.0f, 1.0f, 0.0f };
		uint32_t Flags = DamageFlags::None;
	};

	struct DeathEvent
	{
		entt::entity Entity = entt::null;
		entt::entity Killer = entt::null;
	};

	using DamageCalculatorFn = std::function<float(const DamageEvent&, const HealthComponent&)>;

	class WLD_API DamageSystem
	{
	public:
		static float ApplyDamage(Scene& scene, const DamageEvent& event);
		static float Heal(HealthComponent& health, float amount);
		static void Update(Scene& scene, float dt);

		static void SetDamageCallback(std::function<void(const DamageTakenEvent&)> callback);
		static void SetDeathCallback(std::function<void(const DeathEvent&)> callback);

		static void SetDamageCalculator(DamageCalculatorFn calculator);
		static void ResetDamageCalculator();

		static float CalculateMitigatedDamage(float rawDamage, float armor, MitigationMode mode = MitigationMode::Hyperbolic);
		static float CalculateMitigatedDamage(float rawDamage, float armor, DamageType type);
	};
}