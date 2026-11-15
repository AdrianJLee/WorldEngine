#pragma once

#include "World/Core/Export.h"

#include "World/WUI/WuiDock.h"

#include <filesystem>
#include <string>

namespace World::Wui
{
	class WLD_API WuiLayoutStore
	{
	public:
		static bool Save(const std::filesystem::path& path, const DockLayout& layout, std::string* error);
		static bool Load(const std::filesystem::path& path, const DockLayout& fallback, DockLayout* out, std::string* error);
	};
}
