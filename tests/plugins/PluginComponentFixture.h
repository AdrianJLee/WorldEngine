#pragma once

//
//

#include <cstddef>
#include <cstdint>

namespace WePluginComponentFixture
{
	struct PodVec3
	{
		float X = 0.0f;
		float Y = 0.0f;
		float Z = 0.0f;
	};
	static_assert(sizeof(PodVec3) == 12, "Vec3 fixture must match the glm::vec3 layout");

	struct HealthFixture
	{
		bool Enabled = false;
		int32_t Charges = 0;
		float Health = 0.0f;
		PodVec3 Offset {};
		uint8_t Tier = 0;
	};

	struct ShieldFixture
	{
		float Shield = 0.0f;
	};
}
