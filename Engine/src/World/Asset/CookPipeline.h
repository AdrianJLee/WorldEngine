#pragma once

#include "World/Asset/AssetImporter.h"
#include "World/Asset/ProjectManifest.h"
#include "World/Core/Export.h"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace World::Asset
{
	struct CookEntryResult
	{
		std::string Path;
		bool Changed = false;
		bool Failed = false;
		std::string Error;
		std::vector<std::string> Warnings;
	};

	struct CookSummary
	{
		size_t Total = 0;
		size_t Changed = 0;
		size_t Skipped = 0;
		size_t Failed = 0;
		size_t Warnings = 0;
		size_t WarningMessages = 0;
	};

	class WLD_API CookPipeline
	{
	public:
		explicit CookPipeline(std::vector<std::shared_ptr<IAssetImporter>> importers);

		std::vector<CookEntryResult> Cook(const ProjectManifest& manifest,
			const std::filesystem::path& manifestPath,
			const std::filesystem::path& outputDir,
			bool force,
			CookSummary* summary);

	private:
		std::vector<std::shared_ptr<IAssetImporter>> m_Importers;
	};
}
