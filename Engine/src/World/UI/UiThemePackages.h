#pragma once

#include "World/UI/UiDocument.h"
#include <set>

namespace World::UI
{
	struct UiThemePackagePreview
	{
		std::string Name, Version, Source, Digest, Theme;
		std::vector<std::string> Files;
		// Original .wuitheme for a read-only preview. Theme is the installed path.
		std::string SourceTheme;
	};

	// root is the project's asset root. Accept a logical .wuipackage path
	// (including engine/...) or a legacy name under engine/ui/themes/.
	WLD_API bool PreviewUiThemePackage(const std::string& package, const std::filesystem::path& root,
		const UiDocument* page, UiThemePackagePreview& preview, std::string& error);
	WLD_API bool VerifyInstalledUiTheme(const std::string& logical, const std::filesystem::path& root, std::string& error);
	WLD_API bool InstallUiThemePackage(const std::string& package, const std::filesystem::path& root,
		std::string& logical, std::string& error, const UiDocument* page = nullptr,
		const std::string& expectedDigest = {});
	// Repair only the version identified by the validated source digest. The
	// original directory remains available at backup after a successful repair.
	WLD_API bool RepairUiThemePackage(const std::string& package, const std::filesystem::path& root,
		const std::string& expectedDigest, std::filesystem::path& backup, std::string& error);
	WLD_API bool CopyUiThemeAsset(const std::string& source, const std::filesystem::path& root,
		const std::filesystem::path& target, std::string& error);
	WLD_API bool IsManagedUiThemeAsset(const std::string& logical);
	WLD_API bool CollectUiThemeDependencies(const std::filesystem::path& root,
		const std::filesystem::path& cooked, const std::set<std::string>& current,
		std::set<std::string>& included, std::string& error);
}
