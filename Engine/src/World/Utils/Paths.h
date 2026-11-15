#pragma once

#include "World/Core/Export.h"

#include <filesystem>

namespace World
{
	//
	//
	namespace Paths
	{
		WLD_API const std::filesystem::path& ProjectDir();
		WLD_API void SetProjectDirOverride(const std::filesystem::path& dir);
		WLD_API std::filesystem::path ProjectFile(const std::filesystem::path& relative);
		WLD_API const std::filesystem::path& AssetRoot();
		WLD_API void SetAssetRootOverride(const std::filesystem::path& dir);
		WLD_API const std::filesystem::path& EngineContentRoot();
		WLD_API void SetEngineContentRootOverride(const std::filesystem::path& dir);
	}
}
