#pragma once

#include "World/Core/Export.h"
#include <cstdint>
#include <string_view>

namespace World
{
	enum class EngineHostMode : uint8_t
	{
		Editor = 0,
		Runtime = 1,
		Packaged = 2,
		Headless = 3,
		Tool = 4
	};

	class WLD_API EngineEnvironment
	{
	public:
		static void SetHostMode(EngineHostMode mode);
		static EngineHostMode GetHostMode();

		static bool IsEditor();
		static bool IsRuntime();
		static bool IsPackaged();
		static bool IsHeadless();
		static bool IsTool();

		static bool IsPureGameRuntime();

		static std::string_view GetHostModeName();
		static std::string_view HostModeToString(EngineHostMode mode);
	};
}
