#include "wldpch.h"
#include "World/Script/Runtime/ScriptTaskScheduler.h"

#include "World/Core/Log.h"
#include "World/Scene/Components.h"
#include "World/Scene/Entity.h"
#include "World/Scene/Scene.h"
#include "World/Script/Bindings/BindServices.h"
#include "World/Script/Runtime/ScriptEngine.h"
#include "World/Script/Vm/LuauHeaders.h"
#include "World/Script/Vm/LuauVm.h"
#include "World/Script/Vm/Sandbox.h"
#include "World/Script/Vm/ScriptBindingContext.h"
#include "World/Script/Vm/ScriptValue.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <new>
#include <optional>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace World
{
	namespace
	{
		enum class TaskState : std::uint8_t
		{
			PendingSpawn = 0,
			Running,
			WaitingTime,
			WaitingEvent,
			ReadyEvent,
			Completed,
			Cancelled,
		};

		struct TaskEntry
		{
			ScriptTaskHandle Handle = 0;
			ScriptScopeId ScopeId = kInvalidScriptScope;
			bool HasOwnerEntity = false;
			Entity OwnerEntity;
			std::uint64_t OwnerUuid = 0;
			lua_State* Co = nullptr;
			int ThreadRef = LUA_NOREF;
			int InitialArgCount = 0;
			TaskState State = TaskState::PendingSpawn;

			double WaitRemaining = 0.0;
			double WaitElapsed = 0.0;
			bool WaitOneFrame = false;
			bool HasTimeout = false;

			std::string WaitEventName;
			bool EventMatched = false;
			std::vector<ScriptValue> EventArgs;
		};

		struct RunningFrame
		{
			ScriptTaskHandle Handle = 0;
			lua_State* Co = nullptr;
			ScriptScopeId ScopeId = kInvalidScriptScope;
		};

		struct SchedulerState
		{
			ScriptTaskHandle NextHandle = 1;
			std::unordered_map<ScriptTaskHandle, std::unique_ptr<TaskEntry>> Tasks;
			std::vector<ScriptTaskHandle> Order;
			std::vector<RunningFrame> RunningStack;
		};

		SchedulerState& State()
		{
			static SchedulerState state;
			return state;
		}

		struct ActiveSceneGuard
		{
			Scene* Previous = nullptr;
			explicit ActiveSceneGuard(Scene* scene)
				: Previous(ScriptEngine::GetActiveScene())
			{
				ScriptEngine::SetActiveScene(scene);
			}
			~ActiveSceneGuard()
			{
				ScriptEngine::SetActiveScene(Previous);
			}
			ActiveSceneGuard(const ActiveSceneGuard&) = delete;
			ActiveSceneGuard& operator=(const ActiveSceneGuard&) = delete;
		};

		lua_State* MainVmState()
		{
			if (!ScriptEngine::IsInitialized())
				return nullptr;
			return ScriptEngine::GetState().State();
		}

		ScriptScopeId InheritedScopeId()
		{
			const ScriptScopeId loading = ScriptScopeManager::CurrentLoadingScope();
			if (loading != kInvalidScriptScope)
				return loading;
			const auto& stack = State().RunningStack;
			if (!stack.empty())
				return stack.back().ScopeId;
			return kInvalidScriptScope;
		}

		TaskEntry* FindTask(ScriptTaskHandle handle)
		{
			auto& tasks = State().Tasks;
			const auto it = tasks.find(handle);
			return (it != tasks.end()) ? it->second.get() : nullptr;
		}

		bool IsOnRunningStack(ScriptTaskHandle handle)
		{
			for (const RunningFrame& frame : State().RunningStack)
			{
				if (frame.Handle == handle)
					return true;
			}
			return false;
		}

		void ReleaseTaskThread(TaskEntry& task)
		{
			if (task.ThreadRef > 0)
			{
				if (lua_State* vmState = MainVmState())
					lua_unref(vmState, task.ThreadRef);
			}
			task.ThreadRef = LUA_NOREF;
			task.Co = nullptr;
			task.EventArgs.clear();
		}

		void EraseTaskNow(ScriptTaskHandle handle)
		{
			SchedulerState& state = State();
			if (const auto it = state.Tasks.find(handle); it != state.Tasks.end())
			{
				if (it->second)
					ReleaseTaskThread(*it->second);
				state.Tasks.erase(it);
			}
			state.Order.erase(std::remove(state.Order.begin(), state.Order.end(), handle), state.Order.end());
		}

		ScriptTaskHandle AllocateHandle()
		{
			SchedulerState& state = State();
			ScriptTaskHandle handle = state.NextHandle++;
			if (handle == 0)
				handle = state.NextHandle++;
			return handle;
		}

		std::unique_ptr<TaskEntry> CreateSandboxedTask(lua_State* vmState, ScriptScopeId scopeId, std::string* error)
		{
			if (!vmState)
			{
				if (error) *error = "task scheduler: Luau VM is not initialized";
				return nullptr;
			}

			lua_State* co = lua_newthread(vmState);
			if (!co)
			{
				if (error) *error = "task scheduler: lua_newthread failed";
				return nullptr;
			}
			const int ref = lua_ref(vmState, -1);
			lua_pop(vmState, 1);
			if (ref <= 0)
			{
				if (error) *error = "task scheduler: lua_ref failed to anchor coroutine";
				return nullptr;
			}

			luaL_sandboxthread(co);

			auto entry = std::make_unique<TaskEntry>();
			entry->Handle = AllocateHandle();
			entry->ScopeId = scopeId;
			entry->Co = co;
			entry->ThreadRef = ref;
			entry->State = TaskState::PendingSpawn;
			return entry;
		}

		std::string FormatCoroutineError(lua_State* vmState, lua_State* co)
		{
			const char* rawMessage = lua_tostring(co, -1);
			const std::string fallback = rawMessage ? std::string(rawMessage) : std::string("coroutine runtime error");
			if (!vmState)
				return fallback;

			luaL_traceback(vmState, co, fallback.c_str(), 0);
			const char* trace = lua_tostring(vmState, -1);
			std::string formatted = trace ? std::string(trace) : fallback;
			lua_pop(vmState, 1);
			return formatted;
		}

		void ResumeTask(ScriptTaskHandle handle, lua_State* from, int narg)
		{
			TaskEntry* task = FindTask(handle);
			if (!task || !task->Co || task->State == TaskState::Completed || task->State == TaskState::Cancelled)
				return;

			lua_State* vmState = MainVmState();
			if (!vmState)
				return;

			lua_State* co = task->Co;
			const ScriptScopeId scopeId = task->ScopeId;
			task->State = TaskState::Running;

			struct RunningStackGuard
			{
				explicit RunningStackGuard(RunningFrame frame)
				{
					State().RunningStack.push_back(frame);
				}
				~RunningStackGuard()
				{
					auto& stack = State().RunningStack;
					if (!stack.empty())
						stack.pop_back();
				}
			};

			int status = LUA_OK;
			{
				RunningStackGuard runningGuard(RunningFrame{ handle, co, scopeId });
				std::optional<ScriptScopeManager::CallbackScopeGuard> scopeGuard;
				if (scopeId != kInvalidScriptScope)
					scopeGuard.emplace(scopeId, std::string{});
				Sandbox::Scope budgetScope(vmState, ScriptEngine::GetSandboxPolicy());
				status = lua_resume(co, from, narg);
			}

			// Re-fetch in case Reset() or cancellation mutated the scheduler during resume.
			task = FindTask(handle);
			if (!task)
				return;

			if (status == LUA_YIELD)
			{
				if (task->State == TaskState::Cancelled)
				{
					EraseTaskNow(handle);
				}
				else if (task->State == TaskState::Running)
				{
					// Yielded via raw coroutine.yield(); schedule resume on the next frame.
					task->State = TaskState::WaitingTime;
					task->WaitRemaining = 0.0;
					task->WaitElapsed = 0.0;
					task->WaitOneFrame = true;
				}
				return;
			}

			if (status == LUA_OK)
			{
				task->State = TaskState::Completed;
				EraseTaskNow(handle);
				return;
			}

			const std::string formatted = FormatCoroutineError(vmState, co);
			if (Log::GetCoreLogger())
				WLD_CORE_ERROR("[Luau Task #{}] {}", handle, formatted);
			ScriptEngine::RecordScriptError("[Luau Task #" + std::to_string(handle) + "] " + formatted);

			task->State = TaskState::Completed;
			EraseTaskNow(handle);
		}

		int ArgStartIndex(lua_State* L)
		{
			if (lua_gettop(L) >= 1 && lua_istable(L, 1))
			{
				lua_getfield(L, LUA_GLOBALSINDEX, "task");
				const bool isTaskReceiver = lua_rawequal(L, 1, -1) != 0;
				lua_pop(L, 1);
				if (isTaskReceiver)
					return 2;
			}
			return 1;
		}

		void TransferFunctionAndArgs(lua_State* from, lua_State* to, int fnIndex, int top)
		{
			const int total = top - fnIndex + 1;
			lua_checkstack(from, total + 2);
			lua_checkstack(to, total + 2);
			for (int i = fnIndex; i <= top; ++i)
				lua_pushvalue(from, i);
			lua_xmove(from, to, total);
		}

		int TaskSpawnC(lua_State* L)
		{
			const int base = ArgStartIndex(L);
			const int top = lua_gettop(L);
			if (top < base || !lua_isfunction(L, base))
				luaL_error(L, "task.spawn expects a function as its first argument");

			lua_State* vmState = MainVmState();
			std::string error;
			auto entry = CreateSandboxedTask(vmState, InheritedScopeId(), &error);
			if (!entry)
				luaL_error(L, "%s", error.c_str());

			const int extraArgs = top - base;
			TransferFunctionAndArgs(L, entry->Co, base, top);

			const ScriptTaskHandle handle = entry->Handle;
			State().Tasks.emplace(handle, std::move(entry));
			State().Order.push_back(handle);

			ResumeTask(handle, L, extraArgs);
			lua_pushnumber(L, static_cast<double>(handle));
			return 1;
		}

		int TaskDeferC(lua_State* L)
		{
			const int base = ArgStartIndex(L);
			const int top = lua_gettop(L);
			if (top < base || !lua_isfunction(L, base))
				luaL_error(L, "task.defer expects a function as its first argument");

			lua_State* vmState = MainVmState();
			std::string error;
			auto entry = CreateSandboxedTask(vmState, InheritedScopeId(), &error);
			if (!entry)
				luaL_error(L, "%s", error.c_str());

			const int extraArgs = top - base;
			TransferFunctionAndArgs(L, entry->Co, base, top);
			entry->InitialArgCount = extraArgs;
			entry->WaitRemaining = 0.0;
			entry->WaitElapsed = 0.0;
			entry->State = TaskState::PendingSpawn;

			const ScriptTaskHandle handle = entry->Handle;
			State().Tasks.emplace(handle, std::move(entry));
			State().Order.push_back(handle);

			lua_pushnumber(L, static_cast<double>(handle));
			return 1;
		}

		int TaskDelayC(lua_State* L)
		{
			const int base = ArgStartIndex(L);
			const int top = lua_gettop(L);
			if (top < base + 1 || !lua_isnumber(L, base))
				luaL_error(L, "task.delay expects (seconds, fn, ...)");

			const double seconds = lua_tonumber(L, base);
			if (!std::isfinite(seconds) || seconds < 0.0)
				luaL_error(L, "task.delay expects seconds to be a finite number >= 0");
			if (!lua_isfunction(L, base + 1))
				luaL_error(L, "task.delay expects a function as its second argument");

			lua_State* vmState = MainVmState();
			std::string error;
			auto entry = CreateSandboxedTask(vmState, InheritedScopeId(), &error);
			if (!entry)
				luaL_error(L, "%s", error.c_str());

			const int extraArgs = top - (base + 1);
			TransferFunctionAndArgs(L, entry->Co, base + 1, top);
			entry->InitialArgCount = extraArgs;
			entry->WaitRemaining = seconds;
			entry->WaitElapsed = 0.0;
			entry->State = TaskState::PendingSpawn;

			const ScriptTaskHandle handle = entry->Handle;
			State().Tasks.emplace(handle, std::move(entry));
			State().Order.push_back(handle);

			lua_pushnumber(L, static_cast<double>(handle));
			return 1;
		}

		int TaskWaitC(lua_State* L)
		{
			const auto& stack = State().RunningStack;
			if (stack.empty() || stack.back().Co != L)
				luaL_error(L, "task.wait can only be called inside a task coroutine (use task.spawn or Entity:StartTask)");

			const int base = ArgStartIndex(L);
			const int top = lua_gettop(L);
			double seconds = 0.0;
			if (top >= base && !lua_isnil(L, base))
			{
				if (!lua_isnumber(L, base))
					luaL_error(L, "task.wait expects seconds to be a number");
				seconds = lua_tonumber(L, base);
				if (!std::isfinite(seconds))
					luaL_error(L, "task.wait expects a finite number of seconds");
				if (seconds < 0.0)
					seconds = 0.0;
			}

			TaskEntry* task = FindTask(stack.back().Handle);
			if (!task)
				luaL_error(L, "task.wait: active task handle is no longer valid");

			if (task->State != TaskState::Cancelled)
			{
				task->State = TaskState::WaitingTime;
				task->WaitRemaining = seconds;
				task->WaitElapsed = 0.0;
				task->WaitOneFrame = (seconds <= 0.0);
			}
			return lua_yield(L, 0);
		}

		int TaskWaitForEventC(lua_State* L)
		{
			const auto& stack = State().RunningStack;
			if (stack.empty() || stack.back().Co != L)
				luaL_error(L, "task.waitForEvent can only be called inside a task coroutine (use task.spawn or Entity:StartTask)");

			const int base = ArgStartIndex(L);
			const int top = lua_gettop(L);
			if (top < base || !lua_isstring(L, base))
				luaL_error(L, "task.waitForEvent expects an eventName string");

			size_t nameLen = 0;
			const char* namePtr = lua_tolstring(L, base, &nameLen);
			if (!namePtr || nameLen == 0)
				luaL_error(L, "task.waitForEvent expects a non-empty eventName string");
			std::string eventName(namePtr, nameLen);

			bool hasTimeout = false;
			double timeoutSeconds = 0.0;
			if (top >= base + 1 && !lua_isnil(L, base + 1))
			{
				if (!lua_isnumber(L, base + 1))
					luaL_error(L, "task.waitForEvent expects timeoutSeconds to be a number");
				timeoutSeconds = lua_tonumber(L, base + 1);
				if (!std::isfinite(timeoutSeconds) || timeoutSeconds < 0.0)
					luaL_error(L, "task.waitForEvent expects timeoutSeconds to be a finite number >= 0");
				hasTimeout = true;
			}

			TaskEntry* task = FindTask(stack.back().Handle);
			if (!task)
				luaL_error(L, "task.waitForEvent: active task handle is no longer valid");

			if (task->State != TaskState::Cancelled)
			{
				task->State = TaskState::WaitingEvent;
				task->WaitEventName = std::move(eventName);
				task->HasTimeout = hasTimeout;
				task->WaitRemaining = timeoutSeconds;
				task->WaitElapsed = 0.0;
				task->EventMatched = false;
				task->EventArgs.clear();
			}
			return lua_yield(L, 0);
		}

		int TaskCancelC(lua_State* L)
		{
			const int base = ArgStartIndex(L);
			const int top = lua_gettop(L);
			if (top < base || !lua_isnumber(L, base))
				luaL_error(L, "task.cancel expects a numeric task handle");

			const double raw = lua_tonumber(L, base);
			constexpr double kMaxExactInteger = 9007199254740992.0;
			if (!std::isfinite(raw) || raw <= 0.0 || raw != std::floor(raw) || raw > kMaxExactInteger)
			{
				lua_pushboolean(L, 0);
				return 1;
			}

			const bool cancelled = ScriptTaskScheduler::CancelTask(static_cast<ScriptTaskHandle>(raw));
			lua_pushboolean(L, cancelled ? 1 : 0);
			return 1;
		}

		int TaskReadOnlyNewIndexC(lua_State* L)
		{
			luaL_error(L, "task table is read-only; use the documented methods");
		}

		ScriptValue StubDescriptorMethod(const ScriptValue*, std::size_t)
		{
			throw std::logic_error("task methods are bound directly as Luau C functions");
		}
	}

	const ScriptServiceBinding* ScriptTaskScheduler::TaskServiceBindings(std::size_t* count)
	{
		static const ScriptServiceParam spawnParams[] = {
			{ "fn", "function", ScriptServiceArgType::None, true, "Coroutine function to execute immediately." },
		};
		static const ScriptServiceParam deferParams[] = {
			{ "fn", "function", ScriptServiceArgType::None, true, "Coroutine function to execute on the next scheduler tick." },
		};
		static const ScriptServiceParam delayParams[] = {
			{ "seconds", "number", ScriptServiceArgType::Number, true, "Delay in seconds before starting the coroutine." },
			{ "fn", "function", ScriptServiceArgType::None, true, "Coroutine function to execute after the delay." },
		};
		static const ScriptServiceParam waitParams[] = {
			{ "seconds", "number", ScriptServiceArgType::Number, false, "Seconds to wait (0 or omitted resumes on the next frame)." },
		};
		static const ScriptServiceParam waitForEventParams[] = {
			{ "eventName", "string", ScriptServiceArgType::String, true, "Script event name to wait for." },
			{ "timeoutSeconds", "number", ScriptServiceArgType::Number, false, "Optional timeout in seconds before returning false." },
		};
		static const ScriptServiceParam cancelParams[] = {
			{ "taskHandle", "number", ScriptServiceArgType::Number, true, "Handle returned by task.spawn, task.defer, task.delay, or Entity:StartTask." },
		};

		static const ScriptServiceMethod taskMethods[] = {
			{ "spawn", &StubDescriptorMethod, spawnParams, 1, 1, "number",
				"Create a sandboxed coroutine and start executing it immediately; extra arguments are forwarded to fn." },
			{ "defer", &StubDescriptorMethod, deferParams, 1, 1, "number",
				"Queue a sandboxed coroutine to start on the next frame tick; extra arguments are forwarded to fn." },
			{ "delay", &StubDescriptorMethod, delayParams, 2, 2, "number",
				"Schedule a sandboxed coroutine to start after seconds; extra arguments are forwarded to fn." },
			{ "wait", &StubDescriptorMethod, waitParams, 1, 0, "number",
				"Yield the current task coroutine for seconds (or one frame) and return the actual elapsed seconds." },
			{ "waitForEvent", &StubDescriptorMethod, waitForEventParams, 2, 1, "boolean",
				"Yield the current task coroutine until eventName fires (returning true and event args) or timeoutSeconds elapses (returning false)." },
			{ "cancel", &StubDescriptorMethod, cancelParams, 1, 1, "boolean",
				"Cancel a scheduled or suspended task coroutine; returns true if an active task was cancelled." },
		};

		static const ScriptServiceBinding binding[] = {
			{
				"task",
				"Frame-synchronized stackful coroutine scheduler (supports task.spawn, task.defer, task.delay, task.wait, task.waitForEvent, task.cancel).",
				taskMethods,
				sizeof(taskMethods) / sizeof(taskMethods[0])
			},
		};

		if (count)
			*count = sizeof(binding) / sizeof(binding[0]);
		return binding;
	}

	bool ScriptTaskScheduler::RegisterBindings(ScriptBindingContext& bindings, std::string* error)
	{
		if (error)
			error->clear();
		LuauVm* vm = bindings.Vm();
		if (!vm || !vm->State())
		{
			if (error) *error = "task scheduler: binding context has no initialized VM";
			return false;
		}
		if (vm->GetGlobal("task").Type() != ScriptValueType::Nil)
		{
			if (error) *error = "global name is already in use: task";
			return false;
		}

		lua_State* L = vm->State();
		const int base = lua_gettop(L);

		lua_newtable(L);
		lua_pushcfunction(L, &TaskSpawnC, "task.spawn");
		lua_setfield(L, -2, "spawn");
		lua_pushcfunction(L, &TaskDeferC, "task.defer");
		lua_setfield(L, -2, "defer");
		lua_pushcfunction(L, &TaskDelayC, "task.delay");
		lua_setfield(L, -2, "delay");
		lua_pushcfunction(L, &TaskWaitC, "task.wait");
		lua_setfield(L, -2, "wait");
		lua_pushcfunction(L, &TaskWaitForEventC, "task.waitForEvent");
		lua_setfield(L, -2, "waitForEvent");
		lua_pushcfunction(L, &TaskCancelC, "task.cancel");
		lua_setfield(L, -2, "cancel");

		lua_newtable(L);
		lua_pushcfunction(L, &TaskReadOnlyNewIndexC, "task.__newindex");
		lua_setfield(L, -2, "__newindex");
		lua_setreadonly(L, -1, true);
		lua_setmetatable(L, -2);
		lua_setreadonly(L, -1, true);

		lua_setfield(L, LUA_GLOBALSINDEX, "task");
		lua_settop(L, base);
		return true;
	}

	ScriptTaskHandle ScriptTaskScheduler::SpawnEntityTask(const Entity& owner, const ScriptValue& fn, std::string* error)
	{
		if (error)
			error->clear();
		if (!ScriptEngine::IsInitialized())
		{
			if (error) *error = "Entity:StartTask requires an initialized ScriptEngine";
			return 0;
		}
		Entity ownerCopy = owner;
		if (!ownerCopy.IsValid())
		{
			if (error) *error = "Entity:StartTask called on an invalid entity";
			return 0;
		}
		if (!fn.IsFunction())
		{
			if (error) *error = "Entity:StartTask expects a function";
			return 0;
		}

		lua_State* vmState = MainVmState();
		auto entry = CreateSandboxedTask(vmState, InheritedScopeId(), error);
		if (!entry)
			return 0;

		entry->HasOwnerEntity = true;
		entry->OwnerEntity = ownerCopy;
		if (ownerCopy.HasComponent<UUIDComponent>())
			entry->OwnerUuid = static_cast<std::uint64_t>(ownerCopy.GetComponent<UUIDComponent>().ID);

		std::string pushError;
		if (!LuauDetail::PushValueToStack(entry->Co, fn, &pushError))
		{
			ReleaseTaskThread(*entry);
			if (error) *error = "Entity:StartTask failed to push coroutine function: " + pushError;
			return 0;
		}

		ScriptBindingContext& bindings = ScriptEngine::GetBindingContext();
		ScriptValue ownerValue = bindings.NewUserdata("Entity");
		Entity* target = nullptr;
		if (!bindings.Unwrap<Entity>("Entity", ownerValue, &target) || !target)
		{
			ReleaseTaskThread(*entry);
			if (error) *error = "Entity:StartTask failed to box Entity userdata";
			return 0;
		}
		new (target) Entity(ownerCopy);

		if (!LuauDetail::PushValueToStack(entry->Co, ownerValue, &pushError))
		{
			ReleaseTaskThread(*entry);
			if (error) *error = "Entity:StartTask failed to push Entity argument: " + pushError;
			return 0;
		}

		const ScriptTaskHandle handle = entry->Handle;
		State().Tasks.emplace(handle, std::move(entry));
		State().Order.push_back(handle);

		std::optional<ActiveSceneGuard> sceneGuard;
		if (Scene* ownerScene = ownerCopy.GetScene())
			sceneGuard.emplace(ownerScene);
		ResumeTask(handle, vmState, 1);
		return handle;
	}

	std::size_t ScriptTaskScheduler::CancelEntityTasks(const Entity& owner)
	{
		std::uint64_t ownerUuid = 0;
		Entity ownerCopy = owner;
		if (ownerCopy.IsValid() && ownerCopy.HasComponent<UUIDComponent>())
			ownerUuid = static_cast<std::uint64_t>(ownerCopy.GetComponent<UUIDComponent>().ID);

		std::vector<ScriptTaskHandle> toCancel;
		for (const auto& [handle, entry] : State().Tasks)
		{
			if (!entry || !entry->HasOwnerEntity)
				continue;
			if (entry->OwnerEntity == owner || (ownerUuid != 0 && entry->OwnerUuid == ownerUuid))
				toCancel.push_back(handle);
		}

		std::size_t cancelled = 0;
		for (const ScriptTaskHandle handle : toCancel)
		{
			if (CancelTask(handle))
				++cancelled;
		}
		return cancelled;
	}

	std::size_t ScriptTaskScheduler::CancelEntityTasksByUuid(std::uint64_t entityUuid)
	{
		if (entityUuid == 0)
			return 0;

		std::vector<ScriptTaskHandle> toCancel;
		for (const auto& [handle, entry] : State().Tasks)
		{
			if (entry && entry->HasOwnerEntity && entry->OwnerUuid == entityUuid)
				toCancel.push_back(handle);
		}

		std::size_t cancelled = 0;
		for (const ScriptTaskHandle handle : toCancel)
		{
			if (CancelTask(handle))
				++cancelled;
		}
		return cancelled;
	}

	std::size_t ScriptTaskScheduler::CancelScopeTasks(ScriptScopeId scopeId)
	{
		if (scopeId == kInvalidScriptScope)
			return 0;

		std::vector<ScriptTaskHandle> toCancel;
		for (const auto& [handle, entry] : State().Tasks)
		{
			if (entry && entry->ScopeId == scopeId)
				toCancel.push_back(handle);
		}

		std::size_t cancelled = 0;
		for (const ScriptTaskHandle handle : toCancel)
		{
			if (CancelTask(handle))
				++cancelled;
		}
		return cancelled;
	}

	bool ScriptTaskScheduler::CancelTask(ScriptTaskHandle handle)
	{
		TaskEntry* task = FindTask(handle);
		if (!task || task->State == TaskState::Completed || task->State == TaskState::Cancelled)
			return false;

		task->State = TaskState::Cancelled;
		if (!IsOnRunningStack(handle))
			EraseTaskNow(handle);
		return true;
	}

	void ScriptTaskScheduler::NotifyEvent(const std::string& eventName, const ScriptValue* args, std::size_t argCount)
	{
		if (eventName.empty())
			return;

		for (auto& [handle, entry] : State().Tasks)
		{
			if (!entry || entry->State != TaskState::WaitingEvent)
				continue;
			if (entry->WaitEventName != eventName)
				continue;

			entry->State = TaskState::ReadyEvent;
			entry->EventMatched = true;
			entry->EventArgs.clear();
			if (args && argCount > 0)
			{
				entry->EventArgs.reserve(argCount);
				for (std::size_t i = 0; i < argCount; ++i)
					entry->EventArgs.push_back(args[i]);
			}
		}
	}

	void ScriptTaskScheduler::Tick(Scene& scene, float dt)
	{
		lua_State* vmState = MainVmState();
		if (!vmState)
			return;

		ActiveSceneGuard sceneGuard(&scene);
		const double step = (std::isfinite(dt) && dt > 0.0f) ? static_cast<double>(dt) : 0.0;
		const std::vector<ScriptTaskHandle> snapshot = State().Order;

		for (const ScriptTaskHandle handle : snapshot)
		{
			TaskEntry* task = FindTask(handle);
			if (!task || task->State == TaskState::Running ||
				task->State == TaskState::Completed || task->State == TaskState::Cancelled)
				continue;

			if (task->HasOwnerEntity)
			{
				if (!task->OwnerEntity.IsValid())
				{
					CancelTask(handle);
					continue;
				}
				Scene* ownerScene = task->OwnerEntity.GetScene();
				if (ownerScene != &scene)
					continue;
				if (ownerScene->IsPendingDestroy(static_cast<entt::entity>(task->OwnerEntity)))
				{
					CancelTask(handle);
					continue;
				}
			}

			switch (task->State)
			{
				case TaskState::PendingSpawn:
				{
					if (task->WaitRemaining > 0.0)
					{
						task->WaitRemaining -= step;
						task->WaitElapsed += step;
						if (task->WaitRemaining > 0.0)
							break;
					}
					const int narg = task->InitialArgCount;
					task->InitialArgCount = 0;
					ResumeTask(handle, vmState, narg);
					break;
				}
				case TaskState::WaitingTime:
				{
					task->WaitElapsed += step;
					if (task->WaitOneFrame)
					{
						const double elapsed = task->WaitElapsed;
						task->WaitOneFrame = false;
						lua_pushnumber(task->Co, elapsed);
						ResumeTask(handle, vmState, 1);
					}
					else
					{
						task->WaitRemaining -= step;
						if (task->WaitRemaining <= 0.0)
						{
							const double elapsed = task->WaitElapsed;
							lua_pushnumber(task->Co, elapsed);
							ResumeTask(handle, vmState, 1);
						}
					}
					break;
				}
				case TaskState::WaitingEvent:
				{
					task->WaitElapsed += step;
					if (task->HasTimeout)
					{
						task->WaitRemaining -= step;
						if (task->WaitRemaining <= 0.0)
						{
							task->WaitEventName.clear();
							task->HasTimeout = false;
							task->EventMatched = false;
							task->EventArgs.clear();
							lua_pushboolean(task->Co, 0);
							ResumeTask(handle, vmState, 1);
						}
					}
					break;
				}
				case TaskState::ReadyEvent:
				{
					const bool matched = task->EventMatched;
					std::vector<ScriptValue> payload = std::move(task->EventArgs);
					task->WaitEventName.clear();
					task->HasTimeout = false;
					task->EventMatched = false;
					task->EventArgs.clear();

					lua_checkstack(task->Co, static_cast<int>(payload.size()) + 4);
					lua_pushboolean(task->Co, matched ? 1 : 0);
					for (const ScriptValue& arg : payload)
					{
						std::string pushErr;
						if (!LuauDetail::PushValueToStack(task->Co, arg, &pushErr))
							lua_pushnil(task->Co);
					}
					ResumeTask(handle, vmState, 1 + static_cast<int>(payload.size()));
					break;
				}
				default:
					break;
			}
		}
	}

	std::size_t ScriptTaskScheduler::ActiveTaskCount()
	{
		std::size_t count = 0;
		for (const auto& [handle, entry] : State().Tasks)
		{
			if (entry && entry->State != TaskState::Completed && entry->State != TaskState::Cancelled)
				++count;
		}
		return count;
	}

	void ScriptTaskScheduler::Reset()
	{
		SchedulerState& state = State();
		for (auto& [handle, entry] : state.Tasks)
		{
			if (entry)
				ReleaseTaskThread(*entry);
		}
		state.Tasks.clear();
		state.Order.clear();
		state.RunningStack.clear();
	}
}