#pragma once

#include "World/Core/Export.h"
#include "World/Scene/Components.h"
#include "World/Scene/Entity.h"
#include "World/Scene/Scene.h"

#include <glm/glm.hpp>

namespace World
{
	namespace CharacterCollisionFlags
	{
		constexpr uint8_t None  = 0;
		constexpr uint8_t Sides = 1 << 0;
		constexpr uint8_t Above = 1 << 1;
		constexpr uint8_t Below = 1 << 2;
	}

	class WLD_API CharacterControllerSystem
	{
	public:
		static void Update(Scene& scene, float dt);

		static glm::vec3 MoveAndSlide(Scene& scene, entt::entity entity, const glm::vec3& displacement, float dt);

		static bool TryJump(CharacterControllerComponent& kcc, float jumpSpeed);

		static bool CanJump(const CharacterControllerComponent& kcc);

		static void ForceJump(CharacterControllerComponent& kcc, float jumpSpeed);

		static glm::vec3 ProjectTangent(const glm::vec3& vector, const glm::vec3& normal);

		static glm::vec3 ProjectCrease(const glm::vec3& vector, const glm::vec3& n1, const glm::vec3& n2);
	};
}
