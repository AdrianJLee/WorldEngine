#pragma once
#include "World/Script/Bindings/BindServices.h"

namespace World
{
    WLD_API const ScriptServiceBinding* NetworkServiceBindings(std::size_t* count);
    bool RegisterNetworkBindings(ScriptBindingContext& bindings, std::string* error);
    void ShutdownNetworkBindings();
}
