#pragma once

//
//
//

#include "World/Core/Export.h"
#include "World/UI/UiScreen.h"
#include "World/UI/UiTypes.h"

#include <cstddef>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include <glm/glm.hpp>

namespace World::UI
{
	struct UiWorldCamera
	{
		glm::mat4 ViewProjection { 1.0f };
		glm::vec2 ScreenSize { 1920.0f, 1080.0f };
	};

	using UiWorldPositionResolver = std::function<bool(std::string_view target, glm::vec3& outWorld)>;

	struct UiWorldResult
	{
		std::size_t Anchored = 0;
		std::size_t Hidden = 0;
		std::vector<std::string> Warnings;
	};

	WLD_API bool ProjectWorldToScreen(const UiWorldCamera& camera, const glm::vec3& world, glm::vec2& outScreen);

	WLD_API UiWorldResult ApplyWorldAnchors(UiScreen& screen, const UiViewport& viewport,
		const UiWorldCamera& camera, const UiWorldPositionResolver& resolve);
}
