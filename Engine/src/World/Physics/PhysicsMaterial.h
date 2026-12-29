#pragma once

#include "World/Core/Export.h"
#include "World/Scene/Components.h"

#include <cstdint>
#include <string>

namespace World
{
	struct WLD_API PhysicsMaterial
	{
		float Friction = 0.5f;
		float Restitution = 0.0f;
		PhysMatCombineMode FrictionCombine = PhysMatCombineMode::Average;
		PhysMatCombineMode RestitutionCombine = PhysMatCombineMode::Average;

		static float Combine(PhysMatCombineMode mode, float a, float b);

		std::string SerializeYaml() const;
		static bool DeserializeYaml(const std::string& yaml, PhysicsMaterial& outMaterial);
		bool SaveToFile(const std::string& filepath) const;
		static bool LoadFromFile(const std::string& filepath, PhysicsMaterial& outMaterial);
	};
}
