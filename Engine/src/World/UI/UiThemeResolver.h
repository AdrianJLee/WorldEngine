#pragma once
#include "World/UI/UiDocument.h"
#include "World/WUI/WuiWidgets.h"

namespace YAML { class Node; }

namespace World::UI
{
	WLD_API bool IsNeutralUiTheme(std::string_view name);
	WLD_API std::string NeutralUiThemeYaml(std::string_view name);
	WLD_API std::string UiThemeAtlas(const std::string& theme);
	WLD_API bool UiHighContrast(const UiDocument& document);
	WLD_API void SetUiHighContrast(UiDocument& document, bool enabled);
	// Resolve only the private screen copy. Never serialize inherited values into the draft.
	Wui::WuiTheme ResolveGameTheme(UiDocument& instance, std::string& diagnostic);
	// An unsaved theme does not enter the file cache. Invalid YAML leaves the instance intact.
	WLD_API Wui::WuiTheme ResolveGameThemeDraft(UiDocument& instance, const std::string& yaml,
		std::string& diagnostic);

	namespace Detail
	{
		// Internal schema checks shared by the runtime, draft and package readers.
		void ValidateUiTheme(const YAML::Node& theme);
	}
}
