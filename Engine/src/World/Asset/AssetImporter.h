#pragma once

#include "World/Core/Export.h"

#include <cstdint>
#include <filesystem>
#include <string>
#include <system_error>
#include <vector>

namespace World::Asset
{
	struct ImportRequest
	{
		std::string LogicalPath;
		std::filesystem::path Source;
	};

	struct ImportOutput
	{
		std::string LogicalPath;
		std::vector<uint8_t> Data;
	};

	struct ImportResult
	{
		bool Ok = false;
		std::string Error;
		std::vector<uint8_t> Data;
		uint64_t Fingerprint = 0;
		std::vector<ImportOutput> Outputs;
		std::vector<std::string> Warnings;
	};

	class WLD_API IAssetImporter
	{
	public:
		virtual ~IAssetImporter() = default;
		virtual std::string Name() const = 0;
		virtual uint32_t Version() const = 0;
		virtual bool Matches(const std::filesystem::path& source) const = 0;
		virtual uint64_t SettingsFingerprint(const std::filesystem::path& source) const
		{
			(void)source;
			return 0;
		}
		virtual ImportResult Import(const ImportRequest& request, std::error_code& ec) const = 0;
	};
}
