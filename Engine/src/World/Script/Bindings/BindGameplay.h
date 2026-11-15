#pragma once

#include "World/Core/Export.h"
#include <cstddef>
#include <string>

namespace World
{
	class Scene;
	class ScriptBindingContext;
	struct ScriptServiceBinding;

	WLD_API bool RegisterGameplayBindings(ScriptBindingContext& bindings, std::string* error = nullptr);

	WLD_API const ScriptServiceBinding* GameplayCoreServiceBindings(std::size_t* count);

	WLD_API void TickGameplayScriptKits(Scene& scene, float dt);

	WLD_API void ClearGameplayScriptKits();
}
