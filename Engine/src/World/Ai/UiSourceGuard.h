#pragma once

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <string>
#ifdef WLD_PLATFORM_WINDOWS
#include <windows.h>
#include <vector>
#endif

namespace World::Ai
{
	// Generic changesets may run outside the editor process. They have no way
	// to prove a UI source has no live draft, so route those writes to the editor.
	inline bool IsUiSourceTarget(const std::filesystem::path& target)
	{
		const auto layout = [](const std::filesystem::path& path) {
			auto name = path.filename().u8string();
			const auto stream = name.find_first_of(":\0", 0, 2);
			if (stream != std::string::npos)
				name.resize(stream);
			while (!name.empty() && (name.back() == ' ' || name.back() == '.'))
				name.pop_back();
			std::transform(name.begin(), name.end(), name.begin(),
				[](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			return (name.size() >= 4 && name.compare(name.size() - 4, 4, ".wui") == 0) ||
				(name.size() >= 8 && name.compare(name.size() - 8, 8, ".ui.luau") == 0);
		};
		if (layout(target))
			return true;
		std::error_code ec;
		const auto resolved = std::filesystem::weakly_canonical(target, ec);
		if (!ec && layout(resolved))
			return true;
		// Truncation through a second hard link also mutates the original.
		if (!std::filesystem::is_regular_file(target, ec))
			return false;
		const auto count = std::filesystem::hard_link_count(target, ec);
		if (ec || count <= 1)
			return false;
#ifdef WLD_PLATFORM_WINDOWS
		std::vector<wchar_t> names(32768);
		DWORD length = DWORD(names.size());
		const HANDLE links = FindFirstFileNameW(target.c_str(), 0, &length, names.data());
		if (links == INVALID_HANDLE_VALUE)
			return true;
		bool protectedLink = false;
		do
		{
			if (layout(std::filesystem::path(names.data())))
			{
				protectedLink = true;
				break;
			}
			length = DWORD(names.size());
		} while (FindNextFileNameW(links, &length, names.data()));
		const bool complete = GetLastError() == ERROR_HANDLE_EOF;
		FindClose(links);
		return protectedLink || !complete;
#else
		return true;
#endif
	}

	inline constexpr const char* UiSourceWriteDiagnostic =
		"Generic writes cannot replace UI layouts or unverified aliases. Use ui.authoring.snapshot and ui.authoring.propose for UI drafts.";
}
