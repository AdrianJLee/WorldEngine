#pragma once

#include "World/Core/Export.h"

#include <cstddef>
#include <string>

namespace World
{
    class ScriptBindingContext;
    struct ScriptServiceBinding;

    WLD_API bool RegisterServiceNetworkBindings(ScriptBindingContext& bindings, std::string* error = nullptr);
    WLD_API const ScriptServiceBinding* ServiceNetworkBindings(std::size_t* count);
    WLD_API void PumpServiceNetwork();
    WLD_API void ShutdownServiceNetwork();
}
