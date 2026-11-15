#pragma once

#include "World/Core/Export.h"

#include <entt.hpp>
#include <glm/glm.hpp>

#include <cstdint>

namespace World::Physics
{
	//
	//
	enum class ContactPhase : std::uint8_t
	{
		Begin = 0,
		Persist,
		End
	};

	constexpr uint8_t kMaxContactPoints = 4;

	struct ContactPoint
	{
		glm::vec3 Position { 0.0f };
		glm::vec3 Normal { 0.0f };
		float PenetrationDepth = 0.0f;
		uint8_t ColliderIndexA = 0;
		uint8_t ColliderIndexB = 0;
		uint32_t SubShapeIdA = 0;
		uint32_t SubShapeIdB = 0;
	};

	struct ContactEvent
	{
		entt::entity EntityA = entt::null;
		entt::entity EntityB = entt::null;
		ContactPhase Phase = ContactPhase::Begin;
		glm::vec3 Point { 0.0f };
		glm::vec3 Normal { 0.0f };
		float PenetrationDepth = 0.0f;

		ContactPoint Points[kMaxContactPoints] = {};
		uint8_t PointCount = 0;
	};

	struct TriggerEvent
	{
		entt::entity SensorEntity = entt::null;
		entt::entity OtherEntity = entt::null;
		ContactPhase Phase = ContactPhase::Begin;
	};

	inline void* PackEntityUserData(entt::entity entity)
	{
		return reinterpret_cast<void*>(static_cast<std::uintptr_t>(entt::to_integral(entity)) + 1u);
	}

	inline entt::entity UnpackEntityUserData(const void* userData)
	{
		if (userData == nullptr)
			return entt::null;
		return static_cast<entt::entity>(reinterpret_cast<std::uintptr_t>(userData) - 1u);
	}
}
