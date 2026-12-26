#pragma once

#include "World/Core/Export.h"
#include <entt.hpp>
#include <glm/vec3.hpp>
#include <array>
#include <cstddef>
#include <cstdint>

namespace World
{
	class Scene;

	// Offsets in the same bind space as the original vertex stream. Index x + 3y + 9z.
	// This is a borrowed, read-only fixed-step snapshot. Do not retain it across ticks.
	struct LocalVolumeFrame
	{
		uint64_t Revision = 0;
		glm::vec3 Center {};
		float Falloff = 0;
		glm::vec3 HalfExtents {};
		float VolumeRatio = 1;
		std::array<glm::vec3, 27> Offsets {};
		float PeakDisplacementM = 0;
	};
	static_assert(sizeof(LocalVolumeFrame) == 368 && offsetof(LocalVolumeFrame, Revision) == 0
		&& offsetof(LocalVolumeFrame, Center) == 8 && offsetof(LocalVolumeFrame, Falloff) == 20
		&& offsetof(LocalVolumeFrame, HalfExtents) == 24 && offsetof(LocalVolumeFrame, VolumeRatio) == 36
		&& offsetof(LocalVolumeFrame, Offsets) == 40 && offsetof(LocalVolumeFrame, PeakDisplacementM) == 364);

	class WLD_API LocalVolumeSystem
	{
	public:
		static const LocalVolumeFrame* GetFrame(const Scene& scene, entt::entity owner);
		static glm::vec3 SampleOffset(const LocalVolumeFrame& frame, const glm::vec3& bindPoint);
		static void FixedUpdate(Scene& scene, float dt);
		static void Preview(Scene& scene, float dt);
		static void Remove(Scene& scene, entt::entity owner);
		static void Clear(Scene& scene);
	};
}
