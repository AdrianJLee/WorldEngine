#include "wldpch.h"
#include "World/Gameplay/Framework/DamageSystem.h"

#include <algorithm>

namespace World::Gameplay
{
	static std::function<void(const DeathEvent&)> s_DeathCallback = nullptr;
	static std::function<void(const DamageTakenEvent&)> s_DamageCallback = nullptr;
	static DamageCalculatorFn s_DamageCalculator = nullptr;

	void DamageSystem::SetDeathCallback(std::function<void(const DeathEvent&)> callback)
	{
		s_DeathCallback = std::move(callback);
	}

	void DamageSystem::SetDamageCallback(std::function<void(const DamageTakenEvent&)> callback)
	{
		s_DamageCallback = std::move(callback);
	}

	void DamageSystem::SetDamageCalculator(DamageCalculatorFn calculator)
	{
		s_DamageCalculator = std::move(calculator);
	}

	void DamageSystem::ResetDamageCalculator()
	{
		s_DamageCalculator = nullptr;
	}

	float DamageSystem::CalculateMitigatedDamage(float rawDamage, float armor, MitigationMode mode)
	{
		if (rawDamage <= 0.0f) return 0.0f;
		float safeArmor = std::max(0.0f, armor);

		switch (mode)
		{
		case MitigationMode::Flat:
			return std::max(1.0f, rawDamage - safeArmor);

		case MitigationMode::Percentage:
		{
			float pct = std::clamp(safeArmor, 0.0f, 100.0f) / 100.0f;
			return rawDamage * (1.0f - pct);
		}

		case MitigationMode::Hyperbolic:
		default:
			return rawDamage * (100.0f / (100.0f + safeArmor));
		}
	}

	float DamageSystem::CalculateMitigatedDamage(float rawDamage, float armor, DamageType type)
	{
		if (rawDamage <= 0.0f) return 0.0f;
		if (type == DamageType::TrueDamage) return rawDamage;
		return CalculateMitigatedDamage(rawDamage, armor, MitigationMode::Hyperbolic);
	}

	float DamageSystem::Heal(HealthComponent& health, float amount)
	{
		if (amount <= 0.0f || health.IsDead != 0) return 0.0f;
		float prev = health.CurrentHealth;
		health.CurrentHealth = std::min(health.MaxHealth, health.CurrentHealth + amount);
		return health.CurrentHealth - prev;
	}

	void DamageSystem::Update(Scene& scene, float dt)
	{
		auto& reg = const_cast<entt::registry&>(static_cast<const Scene&>(scene).GetRegistry());
		for (auto entity : reg.view<HealthComponent>())
		{
			auto& health = reg.get<HealthComponent>(entity);
			if (health.InvulnerableTimer > 0.0f)
			{
				health.InvulnerableTimer = std::max(0.0f, health.InvulnerableTimer - dt);
			}
		}
	}

	float DamageSystem::ApplyDamage(Scene& scene, const DamageEvent& event)
	{
		auto& reg = const_cast<entt::registry&>(static_cast<const Scene&>(scene).GetRegistry());
		if (!reg.valid(event.Target) || event.Amount <= 0.0f)
			return 0.0f;

		auto* health = reg.try_get<HealthComponent>(event.Target);
		if (!health || health->IsDead != 0)
			return 0.0f;

		const bool bypassInvuln = (event.Flags & DamageFlags::IgnoreInvulnerability) != 0;
		if (!bypassInvuln && health->InvulnerableTimer > 0.0f)
			return 0.0f;

		float effectiveDamage = 0.0f;
		const bool bypassArmor = (event.Flags & DamageFlags::IgnoreArmor) != 0 || event.Type == DamageType::TrueDamage;

		if (bypassArmor)
		{
			effectiveDamage = event.Amount;
		}
		else if (s_DamageCalculator)
		{
			effectiveDamage = s_DamageCalculator(event, *health);
		}
		else
		{
			auto mode = static_cast<MitigationMode>(health->MitigationMode);
			effectiveDamage = CalculateMitigatedDamage(event.Amount, health->Armor, mode);
		}

		effectiveDamage = std::max(0.0f, effectiveDamage);
		float damageRemaining = effectiveDamage;
		float shieldAbsorbed = 0.0f;

		const bool bypassShield = (event.Flags & DamageFlags::IgnoreShield) != 0;
		if (!bypassShield && health->Shield > 0.0f)
		{
			if (health->Shield >= damageRemaining)
			{
				health->Shield -= damageRemaining;
				shieldAbsorbed = damageRemaining;
				damageRemaining = 0.0f;
			}
			else
			{
				shieldAbsorbed = health->Shield;
				damageRemaining -= health->Shield;
				health->Shield = 0.0f;
			}
		}

		float healthDamage = damageRemaining;
		health->CurrentHealth = std::max(0.0f, health->CurrentHealth - healthDamage);

		if (health->InvulnerableDuration > 0.0f)
		{
			health->InvulnerableTimer = health->InvulnerableDuration;
		}

		if (s_DamageCallback)
		{
			DamageTakenEvent takenEv;
			takenEv.Target = event.Target;
			takenEv.Source = event.Source;
			takenEv.RawDamage = event.Amount;
			takenEv.MitigatedDamage = effectiveDamage;
			takenEv.ShieldAbsorbed = shieldAbsorbed;
			takenEv.HealthDamage = healthDamage;
			takenEv.Type = event.Type;
			takenEv.Tag = event.Tag;
			takenEv.HitPoint = event.HitPoint;
			takenEv.HitNormal = event.HitNormal;
			takenEv.Flags = event.Flags;
			s_DamageCallback(takenEv);
		}

		if (health->CurrentHealth <= 0.0f)
		{
			health->IsDead = 1;
			if (s_DeathCallback)
			{
				s_DeathCallback(DeathEvent{ event.Target, event.Source });
			}
		}

		return effectiveDamage;
	}
}