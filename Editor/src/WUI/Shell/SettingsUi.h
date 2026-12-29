#pragma once

#include "World/Settings/SettingsRegistry.h"
#include "World/WUI/WuiWidgets.h"

#include <string>
#include <vector>

namespace World { class PanelHost; }

namespace World::Editor
{
	//
	struct SettingsPageState
	{
		std::string Search;
		bool OnlyModified = false;
		float ScrollY = 0.0f;
		PanelHost* Host = nullptr;
		bool ChangedRestart = false;
	};

	bool DrawSettingsPage(Wui::WuiContext& ctx, const Wui::WuiRect& rect, const Wui::WuiTheme& theme,
		Settings::SettingScope scope, const std::vector<std::string>& groups, SettingsPageState& state);

	bool SettingsScopeModified(Settings::SettingScope scope);
	bool ResetSettingsScope(Settings::SettingScope scope, std::string* error);
}
