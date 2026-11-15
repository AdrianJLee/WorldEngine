#pragma once

#include "World/Core/Export.h"
#include <cstddef>
#include <glm/glm.hpp>
#include <string>

namespace World
{
	class Scene;
	class ScriptBindingContext;
	struct ScriptServiceBinding;

	WLD_API bool RegisterCameraBindings(ScriptBindingContext& bindings, std::string* error = nullptr);

	WLD_API const ScriptServiceBinding* CameraServiceBindings(std::size_t* count);

	WLD_API bool ProjectWorldToScreen(Scene& scene, const glm::vec3& worldPos, bool is2D, glm::vec2& outScreenPx);
}
