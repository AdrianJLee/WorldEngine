#pragma once

#include "World/Core/Export.h"

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace World
{
	// Direct content-relative references only. Does not touch a Scene, the VFS
	// or renderer caches, so an editor indexing worker can use it independently.
	WLD_API bool ReadMaterialDependencies(const std::filesystem::path& file,
		std::vector<std::string>& paths, std::string& error);

	namespace MaterialDependencies
	{
		bool Supports(const std::filesystem::path& file);
		bool Parse(const std::filesystem::path& file, std::string_view bytes,
			std::vector<std::string>& paths, std::string& error);
	}
}
