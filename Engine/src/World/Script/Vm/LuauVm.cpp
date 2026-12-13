#include "World/Script/Vm/LuauVm.h"

#include "World/Asset/ScriptArtifact.h"
#include "World/Core/Log.h"

#include "World/Script/Vm/LuauHeaders.h"
#include "World/Script/Vm/Sandbox.h"
#include "World/Script/Vm/ScriptRef.h"
#include "World/Script/Vm/ScriptValue.h"

#include <Luau/Common.h>
#include <Luau/Compiler.h>

#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <mutex>

namespace World
{
	namespace
	{
		char kStateTokenKey = 0;
		constexpr int kStateTokenTag = 1;

		int LuauAssertHandler(const char* expression, const char* file, int line, const char* function)
		{
			WLD_CORE_ERROR("[luau] assert failed: {0} at {1}:{2} ({3})",
				expression ? expression : "?", file ? file : "?", line, function ? function : "?");
			return true;
		}

		struct LibraryEntry
		{
			const char* Name;
			int (*Open)(lua_State*);
		};
		const LibraryEntry kAllowedLibraries[] = {
			{ "", luaopen_base },
			{ "math", luaopen_math },
			{ "string", luaopen_string },
			{ "table", luaopen_table },
			{ "bit32", luaopen_bit32 },
			{ "coroutine", luaopen_coroutine },
			{ "utf8", luaopen_utf8 },
			{ "vector", luaopen_vector },
		};

		const char* const kAllowedLibraryNames[] = {
			"base", "math", "string", "table", "bit32", "coroutine", "utf8", "vector",
		};
		static_assert(sizeof(kAllowedLibraries) / sizeof(kAllowedLibraries[0]) ==
			sizeof(kAllowedLibraryNames) / sizeof(kAllowedLibraryNames[0]),
			"kAllowedLibraries and kAllowedLibraryNames must stay in sync");

		const char* const kForbiddenGlobals[] = {
			"io",
			"os",
			"debug",
			"package",
			"require",
			"dofile",
			"loadfile",
			"loadstring",
			"load",
			"getfenv",
			"setfenv",
			"rawget",
			"rawset",
			"rawequal",
			"rawlen",
			"newproxy",
		};

		bool ValidateEnvironment(lua_State* state, const ScriptTableRef& environment, std::string* error)
		{
			if (environment.Payload() && !environment.IsValid())
			{
				if (error)
					*error = "environment reference is no longer valid";
				return false;
			}
			if (environment.IsValid())
			{
				if (environment.State() != state)
				{
					if (error)
						*error = "environment belongs to a different vm";
					return false;
				}
				if (environment.Type() != ScriptValueType::Table)
				{
					if (error)
						*error = "environment must be a table";
					return false;
				}
			}
			return true;
		}

		ScriptFunctionRef LoadBytecodeFunction(lua_State* state, const ScriptTableRef& environment,
			const uint8_t* bytecode, size_t bytecodeSize, const char* chunkName, std::string* error)
		{
			ScriptFunctionRef function;
			const int base = lua_gettop(state);
			int environmentIndex = 0;
			if (environment.IsValid())
			{
				if (!environment.Push(state))
				{
					if (error)
						*error = "failed to push environment";
					lua_settop(state, base);
					return function;
				}
				environmentIndex = lua_gettop(state);
			}

			const char* name = chunkName ? chunkName : "chunk";
			const int loadResult = luau_load(state, name,
				reinterpret_cast<const char*>(bytecode), bytecodeSize, environmentIndex);
			if (loadResult != 0 || lua_type(state, -1) != LUA_TFUNCTION)
			{
				if (error)
				{
					const char* message = lua_tostring(state, -1);
					*error = message ? message : "compile error";
				}
				lua_settop(state, base);
				return function;
			}

			ScriptValue value = ScriptValue::FromStack(state, -1);
			lua_settop(state, base);
			if (!value.AsFunction(&function) && error)
				*error = "compiled chunk is not a function";
			return function;
		}
	}

	namespace LuauDetail
	{
		std::shared_ptr<LuauVmState> VmStateFromLuaState(lua_State* state)
		{
			if (!state)
				return nullptr;
			if (lua_rawgetptagged(state, LUA_REGISTRYINDEX, &kStateTokenKey, kStateTokenTag) != LUA_TLIGHTUSERDATA)
			{
				lua_pop(state, 1);
				return nullptr;
			}
			auto* token = static_cast<LuauVmState*>(lua_tolightuserdatatagged(state, -1, kStateTokenTag));
			lua_pop(state, 1);
			if (!token)
				return nullptr;
			return token->Self.lock();
		}
	}

	LuauVm::~LuauVm()
	{
		Shutdown();
	}

	const char* const* LuauVm::AllowedLibraries(size_t* count)
	{
		if (count)
			*count = sizeof(kAllowedLibraries) / sizeof(kAllowedLibraries[0]);
		return kAllowedLibraryNames;
	}

	const char* const* LuauVm::ForbiddenGlobals(size_t* count)
	{
		if (count)
			*count = sizeof(kForbiddenGlobals) / sizeof(kForbiddenGlobals[0]);
		return kForbiddenGlobals;
	}

	std::int16_t LuauVm::InternAtom(std::string_view text)
	{
		constexpr std::int16_t kMaxAtomId = 32766;
		static std::mutex s_AtomMutex;
		static std::map<std::string, std::int16_t, std::less<>> s_AtomTable;
		static std::int32_t s_NextAtom = 1;

		std::lock_guard<std::mutex> lock(s_AtomMutex);
		const auto it = s_AtomTable.find(text);
		if (it != s_AtomTable.end())
			return it->second;
		if (s_NextAtom > kMaxAtomId)
			return -1;
		const std::int16_t atom = static_cast<std::int16_t>(s_NextAtom++);
		s_AtomTable.emplace(std::string(text), atom);
		return atom;
	}

	bool LuauVm::Init(std::string* error)
	{
		if (m_State)
			return true;
		Luau::assertHandler() = &LuauAssertHandler;
		lua_State* state = luaL_newstate();
		if (!state)
		{
			if (error)
				*error = "luaL_newstate failed";
			return false;
		}

		m_State = state;
		m_Token = std::make_shared<LuauDetail::LuauVmState>();
		m_Token->State = state;
		m_Token->Self = m_Token;
		lua_pushlightuserdatatagged(state, m_Token.get(), kStateTokenTag);
		lua_rawsetptagged(state, LUA_REGISTRYINDEX, &kStateTokenKey, kStateTokenTag);

		Sandbox::InstallHook(m_State);
		lua_callbacks(m_State)->useratom = [](lua_State*, const char* s, size_t l) -> int16_t
		{
			return LuauVm::InternAtom(std::string_view(s, l));
		};

		OpenAllowedLibraries();
		const auto scriptPrint = [](lua_State* state) -> int
		{
			const int count = lua_gettop(state);
			std::string text;
			for (int index = 1; index <= count; ++index)
			{
				size_t length = 0;
				const char* chunk = luaL_tolstring(state, index, &length);
				if (index > 1)
					text.push_back('\t');
				text.append(chunk ? std::string(chunk, length) : std::string("nil"));
				lua_pop(state, 1);
			}
			WLD_CORE_INFO("[script] {0}", text);
			return 0;
		};
		lua_pushcfunction(m_State, scriptPrint, "print");
		lua_setglobal(m_State, "print");
		ApplySandbox();
		WLD_CORE_INFO("[luau] vm initialized (libs=base/math/string/table/bit32/coroutine/utf8/vector)");
		return true;
	}

	void LuauVm::Shutdown()
	{
		if (!m_State)
			return;
		lua_State* state = m_State;
		m_State = nullptr;
		Sandbox::DetachHook(state);
		if (m_Token)
			m_Token->State = nullptr;
		lua_close(state);
		WLD_CORE_INFO("[luau] vm shutdown");
	}

	void LuauVm::OpenAllowedLibraries()
	{
		for (const LibraryEntry& library : kAllowedLibraries)
		{
			const char* name = library.Name[0] ? library.Name : "base";
			lua_pushcfunction(m_State, library.Open, name);
			lua_pushstring(m_State, name);
			lua_call(m_State, 1, 0);
		}
	}

	void LuauVm::ApplySandbox()
	{
		for (const char* name : kForbiddenGlobals)
		{
			lua_pushnil(m_State);
			lua_setglobal(m_State, name);
		}

		luaL_sandbox(m_State);
		luaL_sandboxthread(m_State);
	}

	bool LuauVm::RunString(const std::string& source, const char* chunkName, std::string* error)
	{
		ScriptFunctionRef function = LoadChunk(std::string_view(source), chunkName, ScriptTableRef(), error);
		if (!function.IsValid())
			return false;
		return function.Call(nullptr, 0, nullptr, error);
	}

	bool LuauVm::SetGlobal(const char* name, const ScriptValue& value)
	{
		if (!m_State || !name || !name[0])
			return false;
		std::string pushError;
		if (!LuauDetail::PushValueToStack(m_State, value, &pushError))
		{
			WLD_CORE_WARN("[luau] SetGlobal('{0}') failed: {1}", name, pushError);
			return false;
		}
		lua_setfield(m_State, LUA_GLOBALSINDEX, name);
		return true;
	}

	bool LuauVm::ClearGlobal(const char* name)
	{
		if (!m_State || !name || !name[0])
			return false;
		lua_pushnil(m_State);
		lua_setfield(m_State, LUA_GLOBALSINDEX, name);
		return true;
	}

	ScriptValue LuauVm::GetGlobal(const char* name) const
	{
		if (!m_State || !name)
			return ScriptValue();
		lua_State* state = m_State;
		lua_getfield(state, LUA_GLOBALSINDEX, name);
		ScriptValue value = ScriptValue::FromStack(state, -1);
		lua_pop(state, 1);
		return value;
	}

	ScriptTableRef LuauVm::CreateTable()
	{
		ScriptTableRef table;
		if (!m_State)
			return table;
		lua_State* state = m_State;
		lua_createtable(state, 0, 0);
		ScriptValue value = ScriptValue::FromStack(state, -1);
		lua_pop(state, 1);
		value.AsTable(&table);
		return table;
	}

	ScriptTableRef LuauVm::CreateEnvironment()
	{
		ScriptTableRef environment;
		if (!m_State)
			return environment;

		lua_State* state = m_State;
		const int base = lua_gettop(state);

		lua_newtable(state);
		lua_newtable(state);                // metatable
		lua_pushvalue(state, LUA_GLOBALSINDEX);
		lua_setfield(state, -2, "__index");
		lua_setreadonly(state, -1, true);
		lua_setmetatable(state, -2);

		ScriptValue value = ScriptValue::FromStack(state, -1);
		lua_settop(state, base);
		value.AsTable(&environment);
		return environment;
	}

	ScriptFunctionRef LuauVm::CompileFunction(const std::string& source, const char* chunkName,
		const ScriptTableRef& environment, std::string* error)
	{
		return LoadChunk(std::string_view(source), chunkName, environment, error);
	}

	ScriptFunctionRef LuauVm::LoadChunk(std::string_view source, const char* chunkName,
		const ScriptTableRef& environment, std::string* error)
	{
		ScriptFunctionRef function;
		if (!m_State)
		{
			if (error)
				*error = "vm not initialized";
			return function;
		}
		if (!ValidateEnvironment(m_State, environment, error))
			return function;

		std::string bytecode;
		try
		{
			bytecode = Luau::compile(std::string(source), {});
		}
		catch (const std::exception& exception)
		{
			if (error)
				*error = std::string("compile error: ") + exception.what();
			return function;
		}
		return LoadBytecodeFunction(m_State, environment,
			reinterpret_cast<const uint8_t*>(bytecode.data()), bytecode.size(), chunkName, error);
	}

	ScriptFunctionRef LuauVm::LoadChunk(const std::vector<uint8_t>& bytes, const char* chunkName,
		const ScriptTableRef& environment, std::string* error)
	{
		ScriptFunctionRef function;
		if (!m_State)
		{
			if (error)
				*error = "vm not initialized";
			return function;
		}
		if (!ValidateEnvironment(m_State, environment, error))
			return function;

		const char* name = chunkName ? chunkName : "chunk";
		if (Asset::ScriptArtifact::IsArtifactBytes(bytes.data(), bytes.size()))
		{
			std::vector<uint8_t> payload;
			if (!Asset::ScriptArtifact::Unpack(name, bytes.data(), bytes.size(), payload, error))
				return function;
			return LoadBytecodeFunction(m_State, environment, payload.data(), payload.size(), name, error);
		}

		const char* data = bytes.empty() ? "" : reinterpret_cast<const char*>(bytes.data());
		return LoadChunk(std::string_view(data, bytes.size()), name, environment, error);
	}

	bool LuauVm::RunStringInEnvironment(const std::string& source, const char* chunkName,
		const ScriptTableRef& environment, std::string* error)
	{
		ScriptFunctionRef function = CompileFunction(source, chunkName, environment, error);
		if (!function.IsValid())
			return false;
		return function.Call(nullptr, 0, nullptr, error);
	}
}
