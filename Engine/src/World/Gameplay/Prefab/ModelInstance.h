#pragma once

#include "World/Core/Export.h"
#include "World/Scene/Entity.h"
#include "World/Scene/Scene.h"

#include <cstdint>
#include <string>

namespace World::Gameplay
{
	struct ModelInstanceResult
	{
		Entity Root;
		uint32_t EntityCount = 0;
		bool IsValid() const { return Root.IsValid() && EntityCount > 0; }
	};

	WLD_API uint32_t InstantiateModel(const std::string& modelPath, Scene& scene,
		entt::entity parent = entt::null, std::string* error = nullptr);

	WLD_API ModelInstanceResult InstantiateModelDetailed(const std::string& modelPath, Scene& scene,
		entt::entity parent = entt::null, std::string* error = nullptr);
}
