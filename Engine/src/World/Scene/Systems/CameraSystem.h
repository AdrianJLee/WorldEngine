#pragma once

#include "World/Core/Export.h"
#include "World/Renderer/Camera.h"

#include <entt.hpp>
#include <cstdint>
#include <glm/glm.hpp>

namespace World
{
	struct CameraComponent;
	struct CameraSettings;

	class WLD_API CameraSystem
	{
	public:
		static void ClampSettings(CameraSettings& settings, float aspectRatio);

		static const Camera& EnsureView(entt::registry& registry, entt::entity entity,
		                                uint32_t viewportWidth, uint32_t viewportHeight);

		static void UpdateAllCameras(entt::registry& registry, uint32_t width, uint32_t height);

		static entt::entity FindPrimaryCameraEntity(const entt::registry& registry);

		static glm::mat4 ComputeProjection(const CameraSettings& settings, float aspectRatio);

		static uint64_t ProjectionRebuildCount();
	};
}
