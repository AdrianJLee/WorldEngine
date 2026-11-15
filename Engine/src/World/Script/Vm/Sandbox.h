#pragma once

#include "World/Core/Export.h"

#include <cstdint>

struct lua_State;

namespace World
{
	//
	//
	namespace Sandbox
	{
		struct Policy
		{
			std::uint64_t Instructions = 0;
			std::uint64_t TimeMs = 0;
		};

		struct Status
		{
			bool Exceeded = false;
			const char* Kind = "";
			std::uint64_t Used = 0;
			std::uint64_t Limit = 0;
		};

		WLD_API void InstallHook(lua_State* state);
		WLD_API void DetachHook(lua_State* state);

		WLD_API void SetDefaultPolicy(lua_State* state, const Policy& policy);
		WLD_API Policy GetDefaultPolicy(lua_State* state);

		class WLD_API Scope
		{
		public:
			Scope(lua_State* state, const Policy& policy);
			~Scope();
			Scope(const Scope&) = delete;
			Scope& operator=(const Scope&) = delete;

			bool Exceeded() const;
			Status Result() const;

		private:
			lua_State* m_State = nullptr;
			bool m_Outermost = false;
		};
	}
}
