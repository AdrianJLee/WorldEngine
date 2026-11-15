#pragma once

#include "World/Core/Export.h"
#include <glm/glm.hpp>
#include <cstdint>
#include <vector>

namespace World::Gameplay
{
	enum class ModifierType : uint8_t
	{
		DeadZone = 0,
		Invert,
		Scale,
		ResponseCurve,
		Swizzle,
		Normalize
	};

	struct WLD_API InputModifier
	{
		ModifierType Type = ModifierType::DeadZone;

		float LowerThreshold = 0.15f;
		float UpperThreshold = 1.0f;
		bool Radial = false;

		bool InvertX = false;
		bool InvertY = false;
		bool InvertZ = false;

		glm::vec3 Scalar{ 1.0f, 1.0f, 1.0f };

		float Exponent = 1.0f;

		int SwizzleOrder[3] = { 0, 1, 2 };

		float MaxLength = 1.0f;

		glm::vec3 Apply(const glm::vec3& inValue, float dt = 0.0f) const;

		static InputModifier MakeDeadZone(float lower = 0.15f, float upper = 1.0f, bool radial = false);
		static InputModifier MakeInvert(bool x = true, bool y = true, bool z = false);
		static InputModifier MakeScale(float uniformScale);
		static InputModifier MakeScale(glm::vec3 scale);
		static InputModifier MakeResponseCurve(float exponent);
		static InputModifier MakeSwizzle(int x, int y, int z = 2);
		static InputModifier MakeNormalize(float maxLength = 1.0f);
	};
}
