#include "World/Script/Vm/Sandbox.h"

#include "World/Script/Vm/LuauHeaders.h"

#include <chrono>
#include <cstdint>

namespace World
{
	namespace
	{
		constexpr std::uint64_t kTimeSampleInterval = 64;

		struct BudgetState
		{
			Sandbox::Policy Default{};
			Sandbox::Policy Active{};
			std::uint64_t Hits = 0;
			std::chrono::steady_clock::time_point Start{};
			bool Started = false;
			bool Sticky = false;
			int Depth = 0;
			Sandbox::Status Last{};
			void (*PreviousInterrupt)(lua_State*, int) = nullptr;
			void* PreviousUserdata = nullptr;
		};

		void SandboxInterrupt(lua_State* state, int gc);

		BudgetState* StateFrom(lua_State* state)
		{
			if (!state)
				return nullptr;
			lua_Callbacks* callbacks = lua_callbacks(state);
			if (!callbacks || callbacks->interrupt != &SandboxInterrupt)
				return nullptr;
			return static_cast<BudgetState*>(callbacks->userdata);
		}

		[[noreturn]] void RaiseBudgetError(lua_State* state, const BudgetState& budget)
		{
			lua_Debug info{};
			const char* source = "?";
			int line = 0;
			if (lua_getinfo(state, 0, "sl", &info) != 0)
			{
				source = info.short_src ? info.short_src : "?";
				line = info.currentline;
			}
			const char* kind = (budget.Last.Kind && budget.Last.Kind[0]) ? budget.Last.Kind : "instructions";
			lua_pushfstring(state, "script budget exceeded (%s): used=%llu limit=%llu at %s:%d",
				kind,
				static_cast<unsigned long long>(budget.Last.Used),
				static_cast<unsigned long long>(budget.Last.Limit),
				source,
				line);
			lua_error(state);
		}

		void SandboxInterrupt(lua_State* state, int gc)
		{
			BudgetState* budget = StateFrom(state);
			if (!budget)
				return;

			if (budget->PreviousInterrupt)
				budget->PreviousInterrupt(state, gc);

			if (gc >= 0)
				return;

			if (budget->Depth <= 0 || !budget->Started)
				return;

			if (budget->Sticky)
				RaiseBudgetError(state, *budget);

			++budget->Hits;

			const std::uint64_t instructionLimit = budget->Active.Instructions;
			if (instructionLimit != 0 && budget->Hits > instructionLimit)
			{
				budget->Sticky = true;
				budget->Last = Sandbox::Status{ true, "instructions", budget->Hits, instructionLimit };
				RaiseBudgetError(state, *budget);
			}

			const std::uint64_t timeLimitMs = budget->Active.TimeMs;
			if (timeLimitMs != 0 && (budget->Hits % kTimeSampleInterval) == 0)
			{
				const auto elapsed = std::chrono::steady_clock::now() - budget->Start;
				const auto elapsedMs = static_cast<std::uint64_t>(
					std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count());
				if (elapsedMs >= timeLimitMs)
				{
					budget->Sticky = true;
					budget->Last = Sandbox::Status{ true, "time", elapsedMs, timeLimitMs };
					RaiseBudgetError(state, *budget);
				}
			}
		}
	}

	void Sandbox::InstallHook(lua_State* state)
	{
		if (!state)
			return;
		lua_Callbacks* callbacks = lua_callbacks(state);
		if (!callbacks || callbacks->interrupt == &SandboxInterrupt)
			return;

		auto* budget = new BudgetState();
		budget->PreviousInterrupt = callbacks->interrupt;
		budget->PreviousUserdata = callbacks->userdata;
		callbacks->userdata = budget;
		callbacks->interrupt = &SandboxInterrupt;
	}

	void Sandbox::DetachHook(lua_State* state)
	{
		if (!state)
			return;
		lua_Callbacks* callbacks = lua_callbacks(state);
		if (!callbacks || callbacks->interrupt != &SandboxInterrupt)
			return;
		auto* budget = static_cast<BudgetState*>(callbacks->userdata);
		callbacks->interrupt = budget ? budget->PreviousInterrupt : nullptr;
		callbacks->userdata = budget ? budget->PreviousUserdata : nullptr;
		delete budget;
	}

	void Sandbox::SetDefaultPolicy(lua_State* state, const Policy& policy)
	{
		if (BudgetState* budget = StateFrom(state))
			budget->Default = policy;
	}

	Sandbox::Policy Sandbox::GetDefaultPolicy(lua_State* state)
	{
		if (BudgetState* budget = StateFrom(state))
			return budget->Default;
		return Policy{};
	}

	Sandbox::Scope::Scope(lua_State* state, const Policy& policy)
		: m_State(state)
	{
		BudgetState* budget = StateFrom(state);
		if (!budget)
		{
			m_State = nullptr;
			return;
		}
		if (budget->Depth == 0)
		{
			budget->Active = policy;
			budget->Hits = 0;
			budget->Sticky = false;
			budget->Last = Status{};
			budget->Start = std::chrono::steady_clock::now();
			budget->Started = true;
			m_Outermost = true;
		}
		++budget->Depth;
	}

	Sandbox::Scope::~Scope()
	{
		BudgetState* budget = StateFrom(m_State);
		if (!budget)
			return;
		if (budget->Depth > 0)
			--budget->Depth;
		if (m_Outermost && budget->Depth == 0)
		{
			budget->Sticky = false;
			budget->Started = false;
		}
	}

	bool Sandbox::Scope::Exceeded() const
	{
		const BudgetState* budget = StateFrom(m_State);
		return budget && budget->Last.Exceeded;
	}

	Sandbox::Status Sandbox::Scope::Result() const
	{
		Status status;
		const BudgetState* budget = StateFrom(m_State);
		if (!budget)
			return status;
		if (budget->Last.Exceeded)
			return budget->Last;
		status.Used = budget->Hits;
		status.Limit = budget->Active.Instructions;
		return status;
	}
}
