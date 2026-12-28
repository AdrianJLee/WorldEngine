#pragma once

#include "World/Utils/Paths.h"
#include <algorithm>
#include <filesystem>

namespace World::Editor
{
	// The engine theme library and versioned installs are immutable from
	// authoring tools. A standalone project .wuitheme remains editable.
	inline bool IsProtectedThemeAsset(const std::filesystem::path& physicalPath)
	{
		namespace fs = std::filesystem;
		if (physicalPath.empty()) return false;
		const auto under = [](const fs::path& file, const fs::path& base) {
			const auto fold = [](fs::path path) {
				auto s = path.lexically_normal().generic_u8string();
				std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
					return static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
				});
				return s;
			};
			const auto prefix = fold(base), name = fold(file);
			return name == prefix || (name.size() > prefix.size() && name[prefix.size()] == '/'
				&& name.compare(0, prefix.size(), prefix) == 0);
		};
		const auto protectedRoot = [&](const fs::path& mount, const char* directory) {
			if (mount.empty()) return false;
			const auto base = mount / directory;
			if (under(physicalPath, base)) return true;
			std::error_code ec;
			const auto file = fs::weakly_canonical(physicalPath, ec);
			if (ec) return true;
			const auto root = fs::weakly_canonical(base, ec);
			return ec || under(file, root);
		};
		return protectedRoot(Paths::EngineContentRoot(), "ui/themes") ||
			protectedRoot(Paths::AssetRoot(), "ui/theme-packs");
	}

	// Moving or deleting a directory also affects every installed descendant.
	// Ordinary edits beside the protected directory remain permitted.
	inline bool ContainsProtectedThemeAssets(const std::filesystem::path& path)
	{
		namespace fs = std::filesystem;
		if (IsProtectedThemeAsset(path)) return true;
		std::error_code ec;
		if (!fs::is_directory(path, ec)) return bool(ec);
		const auto contains = [&](const fs::path& mount, const char* subdir) {
			if (mount.empty()) return false;
			const auto root = mount / subdir;
			if (!fs::exists(root, ec)) return bool(ec);
			for (auto parent = root.parent_path(); !parent.empty(); parent = parent.parent_path())
			{
				if (fs::equivalent(path, parent, ec) || ec) return true;
				if (parent == parent.root_path()) break;
			}
			return false;
		};
		return contains(Paths::EngineContentRoot(), "ui/themes") ||
			contains(Paths::AssetRoot(), "ui/theme-packs");
	}
}
