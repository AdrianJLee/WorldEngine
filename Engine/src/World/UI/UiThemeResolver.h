#pragma once
#include "World/UI/UiDocument.h"
#include "World/WUI/WuiWidgets.h"

namespace World::UI
{
	// Resolve only the private screen copy. Never serialize inherited values into the draft.
	Wui::WuiTheme ResolveGameTheme(UiDocument& instance, std::string& diagnostic);
}
