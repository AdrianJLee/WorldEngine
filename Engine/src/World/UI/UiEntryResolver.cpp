#include "wldpch.h"
#include "World/UI/UiEntryResolver.h"
#include "World/UI/UiDocument.h"
#include "World/UI/UiResources.h"

#include <algorithm>
#include <cctype>
#include <system_error>

namespace World::UI
{
	namespace
	{
		namespace fs = std::filesystem;

		bool IsLogicalPath(const fs::path& path)
		{
			if (path.empty() || path.has_root_path() || path.filename().empty())
				return false;
			for (const auto& part : path)
			{
				const auto name = part.u8string();
				if (name.empty() || name.back() == '.' || name.back() == ' ' ||
					name.find_first_of(":*?\"<>|") != std::string::npos ||
					std::any_of(name.begin(), name.end(), [](unsigned char c) { return c < 32; }))
					return false;
			}
			auto extension = path.extension().u8string();
			std::transform(extension.begin(), extension.end(), extension.begin(),
				[](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			return extension == kUiDocumentExtension || IsUiLayoutModule(path);
		}
	}

	UiEntryDecision ResolveUiEntry(std::string_view project, std::string_view level, UiLaunchMode launch)
	{
		UiEntryDecision result;
		if (launch == UiLaunchMode::Dedicated)
		{
			result.Mode = UiEntryMode::Disabled;
			return result;
		}
		if (project.empty() && level.empty())
			return result;
		result.Origin = level.empty() ? UiEntryOrigin::Project : UiEntryOrigin::Level;
		const auto selected = level.empty() ? project : level;
		if (selected == "script")
		{
			result.Mode = UiEntryMode::Script;
			return result;
		}
		try
		{
			const auto path = fs::u8path(selected.begin(), selected.end());
			if (IsLogicalPath(path))
			{
				result.Mode = UiEntryMode::Document;
				result.Target = path.generic_u8string();
				return result;
			}
		}
		catch (const std::exception&) {}
		result.Mode = UiEntryMode::Invalid;
		result.Error = "ui_entry must be empty, 'script', or a content-relative .wui or .ui.luau document";
		return result;
	}

	bool UiDocumentLogicalPath(const fs::path& contentRoot, const fs::path& path,
		fs::path& logical, std::string* error)
	{
		try
		{
			std::error_code ec;
			const auto root = fs::absolute(contentRoot, ec).lexically_normal();
			const auto relative = path.is_absolute() ? path.lexically_relative(root) : path;
			if (!contentRoot.empty() && !ec && IsLogicalPath(relative))
			{
				// Packages resolve through the VFS only. Loose projects must also reject
				// junctions or symlinks that leave the project.
				bool allowed = UiPackageOnly();
				if (!allowed)
				{
					const auto base = fs::weakly_canonical(root, ec);
					if (!ec)
					{
						const auto target = fs::weakly_canonical(root / relative, ec);
						allowed = !ec && IsLogicalPath(target.lexically_relative(base));
					}
				}
				if (allowed)
				{
					logical = relative;
					if (error) error->clear();
					return true;
				}
			}
		}
		catch (const std::exception&) {}
		if (error) *error = "expected a UI document inside the current content root";
		return false;
	}
}
