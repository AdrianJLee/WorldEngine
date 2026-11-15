#pragma once

#include <filesystem>
#include <string>

namespace World
{
	//
	inline std::string EditorResourcePath(const char* relativePath)
	{
		return (std::filesystem::path(std::string(WLD_EDITOR_DIR)) / relativePath).string();
	}
}
