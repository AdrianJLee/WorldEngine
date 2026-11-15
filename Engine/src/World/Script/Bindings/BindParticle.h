#pragma once

#include "World/Core/Export.h"
#include <cstddef>
#include <string>

struct lua_State;

namespace World
{
	class Scene;
	class ScriptBindingContext;
	class ParticleSystem;
	struct ScriptServiceBinding;

	WLD_API bool RegisterParticleBindings(ScriptBindingContext& bindings, std::string* error = nullptr);

	WLD_API const ScriptServiceBinding* ParticleServiceBindings(std::size_t* count);

	WLD_API const ScriptServiceBinding* VfxServiceBindings(std::size_t* count);

	WLD_API ParticleSystem& GetGlobalParticleSystem();

	WLD_API bool BindParticle(lua_State* L, Scene* scene = nullptr);
}
