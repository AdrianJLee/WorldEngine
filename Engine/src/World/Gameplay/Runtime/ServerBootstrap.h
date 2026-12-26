#pragma once

#include "World/Core/Export.h"

namespace World::Gameplay
{
	// One authoritative simulation per process. All paths and argv are UTF-8.
	WLD_API int RunDedicatedServer(int argc, char** argv, const char* executableDirectory);
	WLD_API void RequestServerStop() noexcept;
}
