#pragma once

#include "World/Core/Export.h"

#include "World/WUI/WuiDock.h"

#include <filesystem>
#include <string>

namespace World::Wui
{
	struct WorkspacePaths
	{
		std::filesystem::path Layout, Browser, Personal, Legacy;
	};

	class WLD_API WuiLayoutStore
	{
	public:
		static bool Save(const std::filesystem::path& path, const DockLayout& layout, std::string* error);
		static bool Load(const std::filesystem::path& path, const DockLayout& fallback, DockLayout* out, std::string* error);
		static WorkspacePaths PathsFor(const std::filesystem::path& local, const std::filesystem::path& project,
			const std::filesystem::path& isolated = {});
		static bool SaveJson(const std::filesystem::path& path, const std::string& text, std::string* error,
			bool createOnly = false);
		static std::vector<std::string> ListPresets(const std::filesystem::path& directory);
		static bool SavePreset(const std::filesystem::path& directory, const std::string& name,
			const DockLayout& layout, bool update, std::string* error);
		static bool LoadPreset(const std::filesystem::path& directory, const std::string& name,
			DockLayout* out, std::string* error);
	};
}
