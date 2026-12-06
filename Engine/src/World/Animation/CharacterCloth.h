#pragma once

#include "World/Asset/WModelIO.h"
#include "World/Core/Export.h"

#include <entt.hpp>
#include <glm/glm.hpp>

#include <cstdint>
#include <vector>

namespace World
{
	class Scene;

	struct ClothBodyCapsule
	{
		glm::vec3 PointA { 0.0f };
		glm::vec3 PointB { 0.0f, 1.0f, 0.0f };
		float Radius = 0.09f;
	};

	struct CharacterClothMeshState
	{
		std::vector<glm::vec3> Positions;     // model-space simulated positions
		std::vector<glm::vec3> PrevPositions; // previous substep positions
		std::vector<glm::vec3> Velocities;    // model-space velocities
		std::vector<glm::vec3> Normals;       // area-weighted smooth model-space normals
		std::vector<glm::vec4> Tangents;      // recomputed model-space tangents (w = handedness)
		std::vector<glm::vec2> TexCoords;
		std::vector<uint32_t> Indices;
		std::vector<ClothBodyCapsule> WorldCapsules;
		int32_t SimulatedSubmesh = -1;
		float LastMaxPenetration = 0.0f;
		float LastAvgSpeed = 0.0f;
		uint64_t Revision = 0;
	};

	class WLD_API CharacterClothSystem
	{
	public:
		static void Update(Scene& scene, float deltaSeconds);
		static const CharacterClothMeshState* GetClothState(entt::entity entity);
		static void GatherCollisionCapsules(const Scene& scene, entt::entity entity, std::vector<ClothBodyCapsule>& outWorldCapsules);
		static float SignedDistanceToCapsule(const glm::vec3& point, const ClothBodyCapsule& capsule);
		static void ClearCache();
	};
}
