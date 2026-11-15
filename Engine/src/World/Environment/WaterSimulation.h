#pragma once

#include "World/Core/Export.h"
#include "World/Scene/Components.h"

#include <glm/glm.hpp>
#include <cstdint>
#include <vector>

namespace World
{
	struct WaterMeshVertex
	{
		glm::vec3 Position;
		glm::vec3 Normal;
		glm::vec2 TexCoord;
	};

	class WLD_API WaterSimulation
	{
	public:
		static float SampleWaveHeight(
			float worldX,
			float worldZ,
			float time,
			const WaterBodyComponent& comp);

		static glm::vec3 SampleWaveNormal(
			float worldX,
			float worldZ,
			float time,
			const WaterBodyComponent& comp);

		static float SampleWaveFoam(
			float worldX,
			float worldZ,
			float time,
			const WaterBodyComponent& comp);

		static void ComputeBuoyancy(
			const glm::vec3& bodyCenter,
			const glm::vec3& bodyHalfExtents,
			float bodyMass,
			float time,
			const WaterBodyComponent& comp,
			glm::vec3& outBuoyancyForce,
			glm::vec3& outTorque);

		static void GenerateWaterSurfaceMesh(
			const WaterBodyComponent& comp,
			const glm::vec2& extents,
			uint32_t subdivisions,
			float time,
			std::vector<WaterMeshVertex>& outVertices,
			std::vector<uint32_t>& outIndices);

		static void GenerateOceanCameraCenteredMesh(
			const WaterBodyComponent& comp,
			const glm::vec3& cameraPosition,
			float snapGridStep,
			float innerRadius,
			float outerRadius,
			uint32_t innerGridRes,
			uint32_t outerRings,
			uint32_t sectors,
			float time,
			std::vector<WaterMeshVertex>& outVertices,
			std::vector<uint32_t>& outIndices);
	};
}
