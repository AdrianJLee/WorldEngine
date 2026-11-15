#pragma once

//

#include "World/Asset/WModelIO.h"
#include "World/Core/Export.h"

#include <entt.hpp>

#include <glm/glm.hpp>

#include <cstdint>
#include <vector>

namespace World
{
	class Scene;

	class WLD_API AnimationSystem
	{
	public:
		static void Update(Scene& scene, float deltaSeconds);

		static const std::vector<glm::mat4>* GetPalette(entt::entity entity);

		static std::vector<glm::mat4> ComputePalette(const Asset::WModelData& model,
			uint32_t skinIndex, const Asset::WModelAnimation& animation, float time);

		//   - next = time + deltaSeconds * Speed;
		static float AdvanceTime(float time, float deltaSeconds, float speed, bool playing,
			bool loop, float duration);


		static void SetPalette(entt::entity entity, std::vector<glm::mat4> palette);

		static void ClearCache();
	};
}
