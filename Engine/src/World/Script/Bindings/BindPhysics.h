#pragma once

#include "World/Core/Export.h"
#include <cstddef>
#include <string>

namespace World
{
	class ScriptBindingContext;
	struct ScriptServiceBinding;

	WLD_API bool RegisterPhysicsBindings(ScriptBindingContext& bindings, std::string* error = nullptr);

	WLD_API const ScriptServiceBinding* PhysicsServiceBindings(std::size_t* count);
}
