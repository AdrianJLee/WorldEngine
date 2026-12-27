#pragma once

#include "World/Core/Export.h"
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>
#include <cstdint>

namespace World::UI
{
	bool ReadUiBytes(const std::filesystem::path& path, std::vector<uint8_t>& bytes);
	bool UiPackageOnly();
	bool UiResourceExists(const std::filesystem::path& path);
	bool IsUiLayoutModule(const std::filesystem::path& path);
	bool CompileUiLayout(std::string_view source, std::string& cooked, std::string& error);
	WLD_API void StageUiResources(const std::filesystem::path& cookedRoot, bool copyEngineAssets = true);
	uint64_t ResolveUiTexture(const std::string& path);
}
