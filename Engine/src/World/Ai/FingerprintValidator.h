#pragma once

#include "World/Core/Export.h"

#include <filesystem>
#include <string>
#include <vector>

namespace World::Ai
{
	class WLD_API FingerprintValidator
	{
	public:
		static std::string ComputeSha256(const void* data, size_t size);
		static std::string ComputeStringSha256(const std::string& text);

		static std::string ComputeFileSha256(const std::filesystem::path& path);

		static bool ValidateEngineTree(std::vector<std::string>& outViolations);
	};
}
