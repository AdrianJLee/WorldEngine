//

#include "World/Core/Core.h"
#include "World/Core/Log.h"
#include "World/Script/Vm/LuauVm.h"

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

		CHECK(vm.RunString(R"(
			local values = { 1, 2, 3 }
			local sum = 0
			for _, value in values do sum += value end
			local floor = math.floor(3.7)
			local text = string.format("%d-%d", sum, floor)
			assert(text == "6-3", "unexpected text: " .. text)
		)", "=pure", &error));

		CHECK(vm.RunString(R"(
			local forbidden = { "io", "os", "debug", "package", "require",
				"dofile", "loadfile", "loadstring", "load", "getfenv", "setfenv" }
			for _, name in forbidden do
				assert(_G[name] == nil, "global must be nil: " .. name)
			end
		)", "=sandbox-globals", &error));

		CHECK(vm.RunString(R"(
			local ok = pcall(function() math.floor = function() return 0 end end)
			assert(not ok, "math table must be read-only")
			local ok2 = pcall(function() string.format = nil end)
			assert(not ok2, "string table must be read-only")
		)", "=sandbox-library-write", &error));

		{
			std::size_t libCount = 0;
			const char* const* libs = World::LuauVm::AllowedLibraries(&libCount);
			CHECK(libs != nullptr && libCount >= 8);
			bool hasVectorLib = false;
			for (std::size_t i = 0; i < libCount; ++i)
			{
				if (std::string(libs[i]) == "vector")
					hasVectorLib = true;
			}
			CHECK(hasVectorLib);
		}

		CHECK(vm.RunString(R"(
			assert(type(vector) == "table", "vector standard library must be open")
			local v = vector.create(3, 4, 0)
			assert(typeof(v) == "vector", "vector.create must produce native vector")
			assert(math.abs(vector.magnitude(v) - 5.0) < 1e-5, "vector.magnitude must work")
			local okMutLib = pcall(function() vector.create = nil end)
			assert(not okMutLib, "vector library table must be read-only")
		)", "=sandbox-vector-lib", &error));

		error.clear();
		CHECK(!vm.RunString("local x = \n", "=compile-error", &error));
		CHECK(Contains(error, "compile-error"));
		CHECK(Contains(error, "2"));

		error.clear();
		CHECK(!vm.RunString("error(\"boom\")", "=runtime-error", &error));
		CHECK(Contains(error, "runtime-error"));
		CHECK(Contains(error, "boom"));

		vm.Shutdown();
		CHECK(!vm.IsInitialized());
		std::printf("World.LuauVm: all checks passed\n");
		return 0;
	}
	catch (const std::exception& exception)
	{
		std::fprintf(stderr, "World.LuauVm: FAILED: %s\n", exception.what());
		return 1;
	}
}
