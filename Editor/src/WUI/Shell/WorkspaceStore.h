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
		// The displayed top page, or a panel in the visible dock tree.
		std::string Active;
		// Floating is the ordered top strip. Its pages are attached to Key.
		Wui::DockLayout Layout;
		Wui::WuiRect Rect {};
	};

	struct WorkspaceSnapshot
	{
		// The main strip uses "main". An empty Active shows the dock tree.
		// Any window can consist entirely of top pages.
		Wui::DockLayout Main;
		bool MainClosed = false;
		std::string Active;
		std::string Displays;
		std::vector<WorkspaceWindowSnapshot> Windows;
		std::map<std::string, std::string> Sources;
		// Browser ID -> dock group ID or "top:" + live window key.
		std::map<std::string, std::string> Targets;
		std::map<std::string, std::string> Assets;
		uint64_t NextId = 1;
	};

	class WorkspaceStore
	{
	public:
		// Write the separate v4 project file. Never publish over another version.
		static bool Save(const std::filesystem::path& path, const WorkspaceSnapshot& snapshot, std::string* error);
		// Read v4 or import v3 from its own path. Failure leaves the destination
		// untouched. Backup and partial recovery return a diagnostic in error.
		static bool Load(const std::filesystem::path& path, WorkspaceSnapshot* out, std::string* error);
	};
}
