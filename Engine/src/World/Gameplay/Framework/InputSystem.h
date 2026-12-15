#pragma once

#include "World/Core/Export.h"
#include "World/Gameplay/Framework/InputMap.h"
#include "World/Scene/Scene.h"

#include <cstdint>
#include <glm/glm.hpp>
#include <string>

namespace World::Gameplay
{
	class WLD_API InputSystem
	{
	public:
		static const Scene::InputSnapshot& Sample(Scene& scene, const InputService& service,
			glm::vec2 mousePosition = glm::vec2(0.0f), glm::vec2 scrollDelta = glm::vec2(0.0f));

		static void Forget(Scene& scene);

		// Client coordinates remain unchanged in the snapshot. Hosts publish
		// their game view's client rectangle in physical pixels for picking.
		static void SetViewport(Scene& scene, glm::vec2 origin, glm::vec2 extent, bool acceptsPointer);
		static bool ViewportPointer(const Scene& scene, glm::vec2& position, glm::vec2& extent);

		static bool IsDown(const Scene& scene, NameId action);
		static bool IsDown(const Scene& scene, const std::string& action);
		static bool WasPressed(const Scene& scene, NameId action);
		static bool WasPressed(const Scene& scene, const std::string& action);
		static bool WasReleased(const Scene& scene, NameId action);
		static bool WasReleased(const Scene& scene, const std::string& action);
		static float GetAxis(const Scene& scene, NameId axis);
		static float GetAxis(const Scene& scene, const std::string& axis);

		static uint64_t GetLastSampledFrame(const Scene& scene);
		static uint64_t GetSampleCount(const Scene& scene);
	};
}
