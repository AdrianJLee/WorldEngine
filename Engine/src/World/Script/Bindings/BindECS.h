#pragma once

#include "World/Core/Export.h"
#include <cstddef>
#include <string>

namespace World
{
	class ScriptBindingContext;

	struct ScriptServiceBinding;

	WLD_API bool RegisterEcsBindings(ScriptBindingContext& bindings, std::string* error = nullptr);

	WLD_API const ScriptServiceBinding* ScriptEcsBindings(std::size_t* count);
}
