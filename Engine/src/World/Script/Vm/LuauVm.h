#pragma once

#include "World/Core/Export.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

struct lua_State;

namespace World
{
	class ScriptValue;
	class ScriptRef;
	class ScriptFunctionRef;
	class ScriptTableRef;
	class ScriptBindingContext;

	namespace LuauDetail
	{
		constexpr int kFirstScriptUserdataTag = 1;
		constexpr int kLastScriptUserdataTag = 127;

		class LuauVmState
		{
		public:
			lua_State* State = nullptr;
			int NextUserdataTag = kFirstScriptUserdataTag;
			std::weak_ptr<LuauVmState> Self;
		};

		std::shared_ptr<LuauVmState> VmStateFromLuaState(lua_State* state);
	}

	//
	//
	class WLD_API LuauVm
	{
	public:
		LuauVm() = default;
		~LuauVm();
		LuauVm(const LuauVm&) = delete;
		LuauVm& operator=(const LuauVm&) = delete;

		bool Init(std::string* error = nullptr);
		void Shutdown();
		bool IsInitialized() const { return m_State != nullptr; }
		lua_State* State() const { return m_State; }

		bool RunString(const std::string& source, const char* chunkName, std::string* error = nullptr);


		bool SetGlobal(const char* name, const ScriptValue& value);
		bool ClearGlobal(const char* name);
		ScriptValue GetGlobal(const char* name) const;

		ScriptTableRef CreateTable();

		ScriptTableRef CreateEnvironment();

		ScriptFunctionRef CompileFunction(const std::string& source, const char* chunkName,
			const ScriptTableRef& environment, std::string* error = nullptr);

		bool RunStringInEnvironment(const std::string& source, const char* chunkName,
			const ScriptTableRef& environment, std::string* error = nullptr);


		ScriptFunctionRef LoadChunk(const std::vector<uint8_t>& bytes, const char* chunkName,
			const ScriptTableRef& environment, std::string* error = nullptr);

		ScriptFunctionRef LoadChunk(std::string_view source, const char* chunkName,
			const ScriptTableRef& environment, std::string* error = nullptr);

		static const char* const* ForbiddenGlobals(size_t* count);
		static const char* const* AllowedLibraries(size_t* count);
		static std::int16_t InternAtom(std::string_view text);

	private:
		friend class ScriptBindingContext;

		void OpenAllowedLibraries();
		void ApplySandbox();
		const std::shared_ptr<LuauDetail::LuauVmState>& SharedState() const { return m_Token; }

		lua_State* m_State = nullptr;
		std::shared_ptr<LuauDetail::LuauVmState> m_Token;
	};
}
