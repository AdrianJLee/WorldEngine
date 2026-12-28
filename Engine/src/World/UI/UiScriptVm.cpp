#include "wldpch.h"
#include "World/UI/UiScriptVm.h"

#include "World/Asset/ScriptArtifact.h"
#include "World/Script/Vm/LuauHeaders.h"
#include "World/Script/Vm/Sandbox.h"

#include <Luau/Compiler.h>
#include <cmath>
#include <cstdlib>
#include <set>

namespace World::UI
{
	namespace
	{
		constexpr size_t kVmLimit = 8 * 1024 * 1024;
		constexpr size_t kMaxSource = 256 * 1024;
		constexpr size_t kMaxScalar = 4096;

		std::string ReadScalar(lua_State* state, int index)
		{
			if (lua_isboolean(state, index)) return lua_toboolean(state, index) ? "true" : "false";
			if (lua_type(state, index) == LUA_TNUMBER && !std::isfinite(lua_tonumber(state, index)))
				luaL_error(state, "expected a finite number");
			size_t length = 0;
			const auto* data = luaL_checklstring(state, index, &length);
			if (length > kMaxScalar || std::string_view(data, length).find('\0') != std::string_view::npos)
				luaL_error(state, "invalid UI string");
			return std::string(data, length);
		}

		void PushString(lua_State* state, const std::string& value)
		{
			lua_pushlstring(state, value.data(), value.size());
		}

		// A script may throw the user's input. Keep the location but never export
		// arbitrary runtime error strings to the console or the designer.
		std::string ErrorLocation(lua_State* state, const std::string& path)
		{
			if (!lua_gettop(state) || lua_type(state, -1) != LUA_TSTRING) return path;
			const std::string_view message(lua_tostring(state, -1));
			const auto prefix = path + ":";
			if (message.substr(0, prefix.size()) != prefix) return path;
			const auto end = message.find_first_not_of("0123456789", prefix.size());
			if (end == std::string_view::npos || end > prefix.size() + 8 || message[end] != ':') return path;
			return std::string(message.substr(0, end));
		}
	}

	struct UiScriptVm::Impl
	{
		lua_State* State = nullptr;
		size_t Allocated = 0;
		std::string Path;
		std::string Chunk;
		std::string Bytecode;
		std::set<std::string> Functions;
		int ModuleFactory = LUA_NOREF;
		UiScriptContext* Current = nullptr;
		const std::string* Handler = nullptr;

		~Impl()
		{
			if (!State) return;
			Sandbox::DetachHook(State);
			lua_close(State);
		}

		static void* Allocate(void* owner, void* memory, size_t oldSize, size_t newSize)
		{
			auto& vm = *static_cast<Impl*>(owner);
			const size_t released = memory ? oldSize : 0;
			if (!newSize)
			{
				vm.Allocated -= released;
				std::free(memory);
				return nullptr;
			}
			if (newSize > kVmLimit - (vm.Allocated - released)) return nullptr;
			void* result = std::realloc(memory, newSize);
			if (result) vm.Allocated = vm.Allocated - released + newSize;
			return result;
		}

		static Impl& Owner(lua_State* state)
		{
			void* owner = nullptr;
			lua_getallocf(state, &owner);
			return *static_cast<Impl*>(owner);
		}

		static UiScriptContext& Action(lua_State* state)
		{
			auto* action = Owner(state).Current;
			if (!action) luaL_error(state, "UI functions may only run inside a declared action");
			return *action;
		}

		static int Get(lua_State* state)
		{
			auto& action = Action(state);
			std::string value;
			if (action.Get(ReadScalar(state, 1), ReadScalar(state, 2), value)) PushString(state, value);
			else lua_pushnil(state);
			return 1;
		}

		static int Set(lua_State* state)
		{
			if (!Action(state).Set(ReadScalar(state, 1), ReadScalar(state, 2), ReadScalar(state, 3)))
				luaL_error(state, "invalid UI property");
			return 0;
		}

		static int GetState(lua_State* state)
		{
			std::string value;
			if (Action(state).GetState(ReadScalar(state, 1), value)) PushString(state, value);
			else lua_pushnil(state);
			return 1;
		}

		static int SetState(lua_State* state)
		{
			if (!Action(state).SetState(ReadScalar(state, 1), ReadScalar(state, 2)))
				luaL_error(state, "invalid UI state");
			return 0;
		}

		static int Request(lua_State* state)
		{
			if (!Action(state).Request(ReadScalar(state, 1), lua_gettop(state) >= 2 ? ReadScalar(state, 2) : std::string()))
				luaL_error(state, "invalid game request");
			return 0;
		}

		static int Open(lua_State* state)
		{
			if (!Action(state).Navigate("ui.open:" + ReadScalar(state, 1))) luaL_error(state, "invalid page");
			return 0;
		}

		static int Back(lua_State* state)
		{
			if (!Action(state).Navigate("ui.back")) luaL_error(state, "invalid navigation");
			return 0;
		}

		static int Close(lua_State* state)
		{
			if (!Action(state).Navigate("ui.close")) luaL_error(state, "invalid navigation");
			return 0;
		}

		static int After(lua_State* state)
		{
			if (!Action(state).After(luaL_checknumber(state, 1), ReadScalar(state, 2)))
				luaL_error(state, "invalid UI timer");
			return 0;
		}

		static int Control(lua_State* state, const char* command, float time = 0.f)
		{
			if (!Action(state).Control({ command, ReadScalar(state, 1), time }))
				luaL_error(state, "invalid UI animation or time");
			return 0;
		}

		static int Play(lua_State* state) { return Control(state, "play"); }
		static int Reverse(lua_State* state) { return Control(state, "reverse"); }
		static int Stop(lua_State* state) { return Control(state, "stop"); }
		static int Seek(lua_State* state)
		{
			return Control(state, "seek", static_cast<float>(luaL_checknumber(state, 2)));
		}

		static int Initialize(lua_State* state)
		{
			auto& vm = Owner(state);
			const luaL_Reg libraries[] = { { "base", luaopen_base }, { "math", luaopen_math },
				{ "string", luaopen_string }, { "table", luaopen_table }, { "utf8", luaopen_utf8 } };
			for (const auto& library : libraries)
			{
				lua_pushcfunction(state, library.func, library.name);
				lua_pushstring(state, library.name);
				lua_call(state, 1, 0);
			}
			for (const auto* key : { "print", "warn", "getfenv", "setfenv", "getmetatable", "setmetatable",
				"pcall", "xpcall", "rawget", "rawset", "rawequal", "rawlen", "newproxy", "collectgarbage",
				"gcinfo", "require", "load", "loadstring", "dofile", "loadfile", "os", "io", "debug", "coroutine" })
			{
				lua_pushnil(state);
				lua_setglobal(state, key);
			}
			const luaL_Reg api[] = { { "get", Get }, { "set", Set }, { "getState", GetState },
				{ "setState", SetState }, { "request", Request }, { "open", Open }, { "back", Back },
				{ "close", Close }, { "after", After }, { "play", Play }, { "reverse", Reverse },
				{ "stop", Stop }, { "seek", Seek } };
			lua_newtable(state);
			for (const auto& method : api)
			{
				lua_pushcfunction(state, method.func, method.name);
				lua_setfield(state, -2, method.name);
			}
			lua_setglobal(state, "ui");
			luaL_sandbox(state);
			if (luau_load(state, vm.Chunk.c_str(), vm.Bytecode.data(), vm.Bytecode.size(), 0) != 0)
				lua_error(state);
			vm.ModuleFactory = lua_ref(state, -1);
			lua_call(state, 0, 1);
			if (!lua_istable(state, -1)) luaL_error(state, "return a table of UI handlers");
			lua_pushnil(state);
			while (lua_next(state, -2))
			{
				if (lua_type(state, -2) != LUA_TSTRING || !lua_isfunction(state, -1) || vm.Functions.size() >= 256)
					luaL_error(state, "expected named UI handlers");
				vm.Functions.insert(ReadScalar(state, -2));
				lua_pop(state, 1);
			}
			return 0;
		}

		static int Run(lua_State* state)
		{
			auto& vm = Owner(state);
			// Always evaluate the immutable module factory in a clean local scope.
			// Only the explicit, transactional ui.setState store survives callbacks.
			auto* context = vm.Current;
			vm.Current = nullptr;
			lua_getref(state, vm.ModuleFactory);
			lua_call(state, 0, 1);
			if (!lua_istable(state, -1)) luaL_error(state, "invalid UI module");
			lua_rawgetfield(state, -1, vm.Handler->c_str());
			if (!lua_isfunction(state, -1)) luaL_error(state, "missing UI export");
			vm.Current = context;
			const auto& event = context->Event;
			lua_newtable(state);
			const auto put = [&](const char* name, const std::string& value) {
				PushString(state, value);
				lua_setfield(state, -2, name);
			};
			put("node", event.NodeId);
			put("key", event.NodeKey);
			put("event", event.Event);
			put("value", event.Value);
			lua_setreadonly(state, -1, true);
			lua_call(state, 1, 0);
			return 0;
		}

		bool Protected(lua_CFunction callback, std::string& error)
		{
			const Sandbox::Scope scope(State, Sandbox::Policy { 50000, 16 });
			const int status = lua_cpcall(State, callback, nullptr);
			Current = nullptr;
			if (status || scope.Exceeded())
			{
				error = ErrorLocation(State, Path) + (Handler ? " [" + *Handler + "]" : "") +
					(scope.Exceeded() ? " UI script exceeded its execution budget" :
						status == LUA_ERRMEM ? " UI script exceeded its memory budget" :
						Handler ? " UI handler failed, changes discarded" : " expected a table of UI handler functions");
				lua_settop(State, 0);
				return false;
			}
			return true;
		}
	};

	UiScriptVm::UiScriptVm() : m_Impl(std::make_unique<Impl>()) {}
	UiScriptVm::~UiScriptVm() = default;

	bool UiScriptVm::Load(const std::string& logicalPath, std::string_view source, bool packaged, std::string& error)
	{
		auto candidate = std::make_unique<Impl>();
		candidate->Path = logicalPath;
		candidate->Chunk = "@" + logicalPath;
		if (packaged)
		{
			std::vector<uint8_t> bytes;
			if (!Asset::ScriptArtifact::Unpack(logicalPath, reinterpret_cast<const uint8_t*>(source.data()),
				source.size(), bytes, &error)) return false;
			candidate->Bytecode.assign(bytes.begin(), bytes.end());
		}
		else
		{
			if (source.empty() || source.size() > kMaxSource || source.find('\0') != std::string_view::npos)
			{
				error = logicalPath + ": expected nonempty UI Luau source up to 256 KiB";
				return false;
			}
			if (source.substr(0, 3) == "\xef\xbb\xbf") source.remove_prefix(3);
			try { candidate->Bytecode = Luau::compile(std::string(source)); }
			catch (const std::exception& e) { error = logicalPath + ": " + e.what(); return false; }
			if (candidate->Bytecode.empty() || candidate->Bytecode.front() == '\0')
			{
				error = logicalPath + ": compile error" + (candidate->Bytecode.empty() ?
					std::string() : candidate->Bytecode.substr(1));
				return false;
			}
		}
		candidate->State = lua_newstate(Impl::Allocate, candidate.get());
		if (!candidate->State) { error = logicalPath + ": cannot allocate UI VM"; return false; }
		Sandbox::InstallHook(candidate->State);
		if (!candidate->Protected(Impl::Initialize, error)) return false;
		std::string().swap(candidate->Bytecode);
		m_Impl = std::move(candidate);
		return true;
	}

	bool UiScriptVm::Exports(const std::string& function) const
	{
		return m_Impl->Functions.count(function) != 0;
	}

	bool UiScriptVm::Invoke(const std::string& function, UiScriptContext& context, std::string& error)
	{
		if (!Exports(function)) { error = m_Impl->Path + ": missing UI handler " + function; return false; }
		m_Impl->Handler = &function;
		m_Impl->Current = &context;
		const bool result = m_Impl->Protected(Impl::Run, error);
		m_Impl->Handler = nullptr;
		return result;
	}
}
