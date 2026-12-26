#pragma once

#include "World/Script/Bindings/BindServices.h"
#include <cstdint>

namespace World
{
    WLD_API const ScriptServiceBinding* SimulationServiceBindings(std::size_t* count);
    bool RegisterSimulationBindings(ScriptBindingContext& bindings, std::string* error);
    void StepSimulationBindings(std::uint64_t tick);
    void ResetSimulationBindings();
}
