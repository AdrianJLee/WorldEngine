#include "wldpch.h"
#include "World/Script/Runtime/ScriptEngine.h"
#include "World/Script/LuaType/LuaTypeHelpers.h"
#include "World/Script/Vm/LuauHeaders.h"
#include "World/Script/Vm/LuauVm.h"

#include <glm/glm.hpp>

#include <cmath>
#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <string>

namespace World
{
	namespace
	{
		inline void PushNativeVec3(lua_State* state, float x, float y, float z)
		{
#if LUA_VECTOR_SIZE == 4
			lua_pushvector(state, x, y, z, 0.0f);
#else
			lua_pushvector(state, x, y, z);
#endif
		}

		const float* RequireVectorArg(lua_State* state, int index, const char* what)
		{
			const float* vec = lua_tovector(state, index);
			if (!vec)
				luaL_error(state, "%s expects a vec3/vector", what);
			return vec;
		}

		int Vec3New(lua_State* state)
		{
			const int count = lua_gettop(state);
			if (count == 0)
			{
				PushNativeVec3(state, 0.0f, 0.0f, 0.0f);
				return 1;
			}
			if (count == 1)
			{
				if (lua_isnil(state, 1))
				{
					PushNativeVec3(state, 0.0f, 0.0f, 0.0f);
					return 1;
				}
				const float scalar = static_cast<float>(luaL_checknumber(state, 1));
				PushNativeVec3(state, scalar, scalar, scalar);
				return 1;
			}
			if (count == 2 || count == 3)
			{
				const float x = lua_isnil(state, 1) ? 0.0f : static_cast<float>(luaL_checknumber(state, 1));
				const float y = lua_isnil(state, 2) ? 0.0f : static_cast<float>(luaL_checknumber(state, 2));
				const float z = (count == 3 && !lua_isnil(state, 3)) ? static_cast<float>(luaL_checknumber(state, 3)) : 0.0f;
				PushNativeVec3(state, x, y, z);
				return 1;
			}
			luaL_error(state, "vec3.new expects 0, 1, 2 or 3 arguments");
		}

		int Vec3Length(lua_State* state)
		{
			const float* v = RequireVectorArg(state, 1, "vec3:length");
			const glm::vec3 vec(v[0], v[1], v[2]);
			lua_pushnumber(state, static_cast<double>(glm::length(vec)));
			return 1;
		}

		int Vec3Normalize(lua_State* state)
		{
			const float* v = RequireVectorArg(state, 1, "vec3:normalize");
			const glm::vec3 vec(v[0], v[1], v[2]);
			const float lenSq = glm::dot(vec, vec);
			const glm::vec3 norm = lenSq > 1e-12f ? (vec / std::sqrt(lenSq)) : glm::vec3(0.0f);
			PushNativeVec3(state, norm.x, norm.y, norm.z);
			return 1;
		}

		int Vec3Dot(lua_State* state)
		{
			const float* a = RequireVectorArg(state, 1, "vec3:dot");
			const float* b = RequireVectorArg(state, 2, "vec3:dot");
			const double dot = static_cast<double>(glm::dot(glm::vec3(a[0], a[1], a[2]), glm::vec3(b[0], b[1], b[2])));
			lua_pushnumber(state, dot);
			return 1;
		}

		int Vec3Cross(lua_State* state)
		{
			const float* a = RequireVectorArg(state, 1, "vec3:cross");
			const float* b = RequireVectorArg(state, 2, "vec3:cross");
			const glm::vec3 c = glm::cross(glm::vec3(a[0], a[1], a[2]), glm::vec3(b[0], b[1], b[2]));
			PushNativeVec3(state, c.x, c.y, c.z);
			return 1;
		}

		int Vec3Distance(lua_State* state)
		{
			const float* a = RequireVectorArg(state, 1, "vec3:distance");
			const float* b = RequireVectorArg(state, 2, "vec3:distance");
			const double dist = static_cast<double>(glm::distance(glm::vec3(a[0], a[1], a[2]), glm::vec3(b[0], b[1], b[2])));
			lua_pushnumber(state, dist);
			return 1;
		}

		int VectorIndex(lua_State* state)
		{
			const float* v = lua_tovector(state, 1);
			if (v && lua_type(state, 2) == LUA_TSTRING)
			{
				size_t len = 0;
				const char* name = lua_tolstring(state, 2, &len);
				if (name && len == 1)
				{
					const int ic = (name[0] | ' ') - 'x';
					if (static_cast<unsigned>(ic) < 3u)
					{
						lua_pushnumber(state, static_cast<double>(v[ic]));
						return 1;
					}
				}
			}
			lua_pushvalue(state, 2);
			lua_rawget(state, lua_upvalueindex(1));
			return 1;
		}

		int VectorNamecall(lua_State* state)
		{
			static const std::int16_t kLengthAtom = LuauVm::InternAtom("length");
			static const std::int16_t kNormalizeAtom = LuauVm::InternAtom("normalize");
			static const std::int16_t kDotAtom = LuauVm::InternAtom("dot");
			static const std::int16_t kCrossAtom = LuauVm::InternAtom("cross");
			static const std::int16_t kDistanceAtom = LuauVm::InternAtom("distance");

			int atom = -1;
			const char* name = lua_namecallatom(state, &atom);
			if (atom > 0)
			{
				if (atom == kLengthAtom) return Vec3Length(state);
				if (atom == kNormalizeAtom) return Vec3Normalize(state);
				if (atom == kDotAtom) return Vec3Dot(state);
				if (atom == kCrossAtom) return Vec3Cross(state);
				if (atom == kDistanceAtom) return Vec3Distance(state);
			}
			else if (name)
			{
				if (std::strcmp(name, "length") == 0) return Vec3Length(state);
				if (std::strcmp(name, "normalize") == 0) return Vec3Normalize(state);
				if (std::strcmp(name, "dot") == 0) return Vec3Dot(state);
				if (std::strcmp(name, "cross") == 0) return Vec3Cross(state);
				if (std::strcmp(name, "distance") == 0) return Vec3Distance(state);
			}
			luaL_error(state, "attempt to call missing method '%s' of vec3/vector", name ? name : "?");
		}

		int VectorNewIndex(lua_State* state)
		{
			const char* key = lua_tostring(state, 2);
			if (!key)
				key = luaL_typename(state, 2);
			luaL_error(state,
				"vec3/vector is an immutable value type: cannot assign component '%s' in-place; "
				"assign the whole vector property (e.g. transform.Location = transform.Location + delta) "
				"or use Entity:SetPosition / Entity:Translate",
				key ? key : "?");
		}
	}

	void RegisterBuiltinVec3Binding(ScriptBindingContext& bindings)
	{
		if (!bindings.IsValid() || !bindings.Vm())
			throw std::logic_error("vec3 registration failed: script vm is not initialized");

		lua_State* state = bindings.Vm()->State();
		const int base = lua_gettop(state);

		lua_getfield(state, LUA_GLOBALSINDEX, "vec3");
		const bool occupied = lua_type(state, -1) != LUA_TNIL;
		lua_pop(state, 1);
		if (occupied)
			throw std::logic_error("vec3 registration failed: global name is already in use: vec3");

		lua_createtable(state, 0, 8);
		const int vec3Index = lua_gettop(state);

		lua_pushcfunction(state, &Vec3New, "vec3.new");
		lua_setfield(state, vec3Index, "new");

		PushNativeVec3(state, 0.0f, 0.0f, 0.0f);
		lua_setfield(state, vec3Index, "zero");

		PushNativeVec3(state, 1.0f, 1.0f, 1.0f);
		lua_setfield(state, vec3Index, "one");

		lua_pushcfunction(state, &Vec3Length, "vec3.length");
		lua_setfield(state, vec3Index, "length");

		lua_pushcfunction(state, &Vec3Normalize, "vec3.normalize");
		lua_setfield(state, vec3Index, "normalize");

		lua_pushcfunction(state, &Vec3Dot, "vec3.dot");
		lua_setfield(state, vec3Index, "dot");

		lua_pushcfunction(state, &Vec3Cross, "vec3.cross");
		lua_setfield(state, vec3Index, "cross");

		lua_pushcfunction(state, &Vec3Distance, "vec3.distance");
		lua_setfield(state, vec3Index, "distance");

		lua_setreadonly(state, vec3Index, true);

		lua_pushvalue(state, vec3Index);
		lua_setfield(state, LUA_GLOBALSINDEX, "vec3");

		lua_createtable(state, 0, 3);
		const int metaIndex = lua_gettop(state);

		lua_pushvalue(state, vec3Index);
		lua_pushcclosurek(state, &VectorIndex, "vector.__index", 1, nullptr);
		lua_setfield(state, metaIndex, "__index");

		lua_pushcfunction(state, &VectorNamecall, "vector.__namecall");
		lua_setfield(state, metaIndex, "__namecall");

		lua_pushcfunction(state, &VectorNewIndex, "vector.__newindex");
		lua_setfield(state, metaIndex, "__newindex");

		lua_setreadonly(state, metaIndex, true);

		PushNativeVec3(state, 0.0f, 0.0f, 0.0f);
		lua_pushvalue(state, metaIndex);
		lua_setmetatable(state, -2);
		lua_pop(state, 1);

		lua_settop(state, base);
	}
}
