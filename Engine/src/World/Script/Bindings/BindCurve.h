#pragma once

#include "World/Core/Export.h"
#include <cstddef>
#include <string>

struct lua_State;

namespace World
{
	class Scene;
	class ScriptBindingContext;
	struct ScriptServiceBinding;

	WLD_API bool RegisterCurveBindings(ScriptBindingContext& bindings, std::string* error = nullptr);

	WLD_API const ScriptServiceBinding* CurveServiceBindings(std::size_t* count);

	WLD_API bool BindCurve(lua_State* L, Scene* scene = nullptr);
}
