#pragma once

#include "World/Core/Export.h"

#include <cstdint>
#include <filesystem>
#include <glm/glm.hpp>
#include <string>

namespace World::Level
{
	//
	//
	struct WLD_API EntityDescriptor
	{
		uint64_t EntityUUID{ 0 };
		uint64_t ChunkID{ 0 };
		uint32_t DataLayerMask{ 1 };
		std::string DocumentYaml;

		glm::vec3 Position{ 0.0f };
		glm::vec3 RotationEuler{ 0.0f };
		glm::vec3 Scale{ 1.0f };
		std::string Name;

		void RefreshDerivedFromDocument();

		bool Save(const std::filesystem::path& filepath, std::string* outError = nullptr) const;
		bool Load(const std::filesystem::path& filepath, std::string* outError = nullptr);
	};
}
