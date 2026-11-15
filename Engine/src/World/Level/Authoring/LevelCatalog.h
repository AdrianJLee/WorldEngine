#pragma once

#include "World/Core/Export.h"
#include "World/Level/Authoring/LevelPackage.h"

#include <filesystem>
#include <string>
#include <vector>

namespace World::Level
{
	//
	struct LevelInfo
	{
		std::string Id;
		std::string DisplayName;
		std::filesystem::path EntryPath;
		std::filesystem::path ContentDir;    // `levels/<Id>/`
		std::vector<DataLayerDefinition> DataLayers;
	};

	class WLD_API LevelCatalog
	{
	public:
		static std::vector<LevelInfo> Discover(const std::filesystem::path& contentRoot);

		static const LevelInfo* Find(const std::vector<LevelInfo>& levels, const std::string& id);
		static std::filesystem::path EntryPathFor(const std::filesystem::path& contentRoot,
			const std::string& id);

		static bool Resolve(const std::filesystem::path& contentRoot, const std::string& id,
			LevelInfo* out, std::string* error = nullptr);
	};
}
