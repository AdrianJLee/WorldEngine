#pragma once

#include "World/Core/Export.h"
#include <cstddef>
#include <string>

namespace World
{
	class ScriptBindingContext;
	struct ScriptServiceBinding;

	WLD_API bool RegisterStreamingBindings(ScriptBindingContext& bindings, std::string* error = nullptr);

	WLD_API const ScriptServiceBinding* StreamingServiceBindings(std::size_t* count);
}
