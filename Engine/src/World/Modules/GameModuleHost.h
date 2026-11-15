#pragma once

#include "World/Core/Export.h"

#include <filesystem>
#include <string>

namespace World
{
	class WorldContext;
}

namespace World::Modules
{
	class WLD_API GameModuleHost
	{
	public:
		static bool LoadDefault(WorldContext& context, std::string* error = nullptr);
		static std::filesystem::path ResolveDefaultPath();
	};
}
