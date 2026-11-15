#pragma once

#include "World/Core/Export.h"
#include "World/Scene/Components.h"
#include "World/Scene/Entity.h"
#include "World/Scene/Scene.h"

#include <glm/glm.hpp>

namespace World
{
	namespace VirtualCameraFlags
	{
		constexpr uint16_t Active  = 1 << 0;
		constexpr uint16_t Confine = 1 << 1;
		constexpr uint16_t LockZ   = 1 << 2;
	}

	class WLD_API VirtualCameraSystem
	{
	public:
		static void Update(Scene& scene, float dt);

		static void AddTrauma(VirtualCameraComponent& vcam, float trauma);

		static glm::vec3 SmoothDamp(const glm::vec3& current, const glm::vec3& target,
		                            glm::vec3& currentVelocity, float smoothTime, float dt);

		static glm::vec3 EvaluateShakeOffset(const VirtualCameraComponent& vcam, float time);

		static glm::vec2 ApplyDeadZone(const glm::vec2& currentOffset, const glm::vec2& deadZoneHalfExtents);
	};
}
