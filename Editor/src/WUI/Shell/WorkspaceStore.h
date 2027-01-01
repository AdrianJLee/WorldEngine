#pragma once

#include "World/WUI/WuiDock.h"

#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace World
{
	struct WorkspaceWindowSnapshot
	{
		std::string Key;
		std::string Active;
		Wui::DockLayout Layout;
		Wui::WuiRect Rect {};
	};

	struct WorkspaceSnapshot
	{
		// The main tree may be empty. Its Floating list contains attached pages
		// only. Each other window owns its pages exclusively through its tree.
		Wui::DockLayout Main;
		bool MainClosed = false;
		std::string Active;
		std::string Displays;
		std::vector<WorkspaceWindowSnapshot> Windows;
		std::map<std::string, std::string> Sources;
		std::map<std::string, std::string> Targets;
		std::map<std::string, std::string> Assets;
		uint64_t NextId = 1;
	};

	class WorkspaceStore
	{
	public:
		// Pass the separate v3 project path. Never publish over another version.
		static bool Save(const std::filesystem::path& path, const WorkspaceSnapshot& snapshot, std::string* error);
		// Failure leaves the destination untouched. Successful recovery from a
		// backup or an invalid individual panel sets a diagnostic in error.
		static bool Load(const std::filesystem::path& path, WorkspaceSnapshot* out, std::string* error);
	};
}
