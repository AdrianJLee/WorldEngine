#pragma once

#include "World/Core/Export.h"
#include <filesystem>
#include <string>
#include <string_view>

namespace World::UI
{
	enum class UiLaunchMode { Game, Dedicated };
	enum class UiEntryOrigin { Legacy, Project, Level };
	enum class UiEntryMode { Legacy, Document, Script, Disabled, Invalid };

	struct UiEntryDecision
	{
		UiEntryOrigin Origin = UiEntryOrigin::Legacy;
		UiEntryMode Mode = UiEntryMode::Legacy;
		std::string Target;
		std::string Error;
	};

	WLD_API UiEntryDecision ResolveUiEntry(std::string_view project, std::string_view level,
		UiLaunchMode launch = UiLaunchMode::Game);

	// Absolute authoring paths must belong to the same project. Unsaved drafts are valid.
	WLD_API bool UiDocumentLogicalPath(const std::filesystem::path& contentRoot,
		const std::filesystem::path& path, std::filesystem::path& logical, std::string* error = nullptr);
}
