//

#include "World/Core/Core.h"
#include "World/Core/Log.h"
#include "World/Script/Vm/LuauVm.h"
#include "World/Script/Vm/Sandbox.h"
#include "World/Script/Vm/ScriptBindingContext.h"
#include "World/Script/Vm/ScriptValue.h"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <stdexcept>
#include <string>

namespace
{
	void Check(bool condition, const char* expression, int line)
	{
		if (!condition)
			throw std::runtime_error(std::string("line ") + std::to_string(line) + ": " + expression);
	}
#define CHECK(expression) Check(static_cast<bool>(expression), #expression, __LINE__)

	bool Contains(const std::string& haystack, const std::string& needle)
	{
		return haystack.find(needle) != std::string::npos;
	}

	std::uint64_t ElapsedMs(std::chrono::steady_clock::time_point start)
	{
		return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
			std::chrono::steady_clock::now() - start).count());
	}

	std::uint64_t ParseUsed(const std::string& text)
	{
		const std::string key = "used=";
		const std::size_t at = text.find(key);
		if (at == std::string::npos)
			return 0;
		std::uint64_t value = 0;
		for (std::size_t index = at + key.size(); index < text.size(); ++index)
		{
			const char digit = text[index];
			if (digit < '0' || digit > '9')
				break;
			value = value * 10 + static_cast<std::uint64_t>(digit - '0');
		}
		return value;
	}

	int s_Recorded = -1;

	constexpr std::uint64_t kFrameBudget = 50000;
	constexpr int kFrameIterations = 20000;

	constexpr std::uint64_t kSpinBudget = 100000;
}

int main()
{
	World::Log::Init();
	try
	{
		World::LuauVm vm;
		std::string error;
		CHECK(vm.Init(&error));
		CHECK(vm.IsInitialized());

		{
			const World::Sandbox::Policy defaults = World::Sandbox::GetDefaultPolicy(vm.State());
			CHECK(defaults.Instructions == 0 && defaults.TimeMs == 0);
			const auto start = std::chrono::steady_clock::now();
			CHECK(vm.RunString("for i = 1, 2000000 do local x = i end", "=sandbox-default-unlimited", &error));
			std::printf("[W6] (6) default policy unlimited: 2000000-step loop completed in %llu ms\n",
				static_cast<unsigned long long>(ElapsedMs(start)));
		}

		World::Sandbox::SetDefaultPolicy(vm.State(), World::Sandbox::Policy{ kSpinBudget, 0 });
		CHECK(World::Sandbox::GetDefaultPolicy(vm.State()).Instructions == kSpinBudget);

		{
			error.clear();
			const auto start = std::chrono::steady_clock::now();
			CHECK(!vm.RunString("while true do end", "scripts/tests/BudgetSpinLoop.lua", &error));
			const auto elapsed = ElapsedMs(start);
			CHECK(elapsed < 5000);
			CHECK(Contains(error, "script budget exceeded"));
			CHECK(Contains(error, "instructions"));
			CHECK(Contains(error, "used="));
			CHECK(Contains(error, "limit="));
			CHECK(Contains(error, "BudgetSpinLoop.lua"));
			CHECK(Contains(error, "stack traceback"));
			CHECK(ParseUsed(error) == kSpinBudget + 1);
			std::printf("[W6] (1) spin interrupted after %llu ms, used=%llu limit=%llu\n",
				static_cast<unsigned long long>(elapsed),
				static_cast<unsigned long long>(ParseUsed(error)),
				static_cast<unsigned long long>(kSpinBudget));
			std::printf("[W6] (1) diagnostic first line: %s\n", error.substr(0, error.find('\n')).c_str());
		}

		{
			error.clear();
			CHECK(vm.RunString("assert(1 + 1 == 2 and type(pcall) == 'function')", "=sandbox-after-interrupt", &error));
			std::printf("[W6] (2) same VM still usable after an interrupted call\n");
		}

		{
			World::ScriptBindingContext bindings(vm);
			CHECK(bindings.IsValid());
			s_Recorded = -1;
			CHECK(vm.SetGlobal("W6Record", bindings.CreateFunction("W6Record",
				[](const World::ScriptValue* args, std::size_t count) -> World::ScriptValue {
					if (count < 1)
						throw std::runtime_error("W6Record expects one number");
					double value = 0.0;
					if (!args[0].AsNumber(&value))
						throw std::runtime_error("W6Record expects one number");
					s_Recorded = static_cast<int>(value);
					return World::ScriptValue::Nil();
				})));

			error.clear();
			CHECK(!vm.RunString("while true do end", "=sandbox-other-bad", &error));
			CHECK(Contains(error, "script budget exceeded"));
			error.clear();
			CHECK(vm.RunString("W6Record(42)", "=sandbox-other-good", &error));
			CHECK(s_Recorded == 42);
			CHECK(vm.ClearGlobal("W6Record"));
			std::printf("[W6] (3) other script on the same VM succeeded, side effect=%d\n", s_Recorded);
		}

		{
			error.clear();
			const auto start = std::chrono::steady_clock::now();
			CHECK(!vm.RunString("while true do pcall(function() while true do end end) end",
				"=sandbox-sticky", &error));
			const auto elapsed = ElapsedMs(start);
			CHECK(elapsed < 5000);
			CHECK(Contains(error, "script budget exceeded"));
			CHECK(Contains(error, "instructions"));
			CHECK(ParseUsed(error) == kSpinBudget + 1);
			std::printf("[W6] (4) sticky: pcall-wrapped spin still failed after %llu ms, used=%llu\n",
				static_cast<unsigned long long>(elapsed),
				static_cast<unsigned long long>(ParseUsed(error)));
			std::printf("[W6] (4) diagnostic first line: %s\n", error.substr(0, error.find('\n')).c_str());
			error.clear();
			CHECK(vm.RunString("assert(type(pcall) == 'function')", "=sandbox-after-sticky", &error));
		}

		{
			std::uint64_t totalHits = 0;
			for (int call = 0; call < 3; ++call)
			{
				World::Sandbox::Scope frame(vm.State(), World::Sandbox::Policy{ kFrameBudget, 0 });
				error.clear();
				CHECK(vm.RunString("for i = 1, 20000 do local x = i + 1 end", "=sandbox-frame", &error));
				CHECK(!frame.Exceeded());
				totalHits += frame.Result().Used;
			}
			CHECK(totalHits > kFrameBudget);
			std::printf("[W6] (5) 3 x %d-iteration calls under a %llu-hit per-call budget: total hits=%llu (no cross-call accumulation)\n",
				kFrameIterations,
				static_cast<unsigned long long>(kFrameBudget),
				static_cast<unsigned long long>(totalHits));
		}

		{
			World::Sandbox::SetDefaultPolicy(vm.State(), World::Sandbox::Policy{ 0, 30 });
			error.clear();
			const auto start = std::chrono::steady_clock::now();
			CHECK(!vm.RunString("while true do end", "=sandbox-time", &error));
			const auto elapsed = ElapsedMs(start);
			CHECK(elapsed >= 30);
			CHECK(elapsed < 2000);
			CHECK(Contains(error, "script budget exceeded"));
			CHECK(Contains(error, "time"));
			CHECK(ParseUsed(error) >= 30);
			std::printf("[W6] (7) time budget: spin returned after %llu ms, used=%llu limit=30\n",
				static_cast<unsigned long long>(elapsed),
				static_cast<unsigned long long>(ParseUsed(error)));
			World::Sandbox::SetDefaultPolicy(vm.State(), World::Sandbox::Policy{});
		}

		vm.Shutdown();
		CHECK(!vm.IsInitialized());
		std::printf("World.LuauSandbox: all checks passed\n");
		return 0;
	}
	catch (const std::exception& exception)
	{
		std::fprintf(stderr, "World.LuauSandbox: FAILED: %s\n", exception.what());
		return 1;
	}
}
