#pragma once

//
//

#include "World/Core/Export.h"
#include "World/Scene/Components.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace World
{
	struct ScriptSourceFingerprint
	{
		uint64_t Value = 0;
		bool FromContent = false;
		bool Exists = false;

		bool operator==(const ScriptSourceFingerprint& other) const
		{
			return Exists == other.Exists && Value == other.Value;
		}
		bool operator!=(const ScriptSourceFingerprint& other) const { return !(*this == other); }
	};

	WLD_API uint64_t FingerprintScriptBytes(const void* data, std::size_t size);
	WLD_API uint64_t FingerprintScriptText(const std::string& text);

	WLD_API ScriptSourceFingerprint FingerprintScriptSource(const std::string& logicalPath,
		std::string* error = nullptr);

	WLD_API bool ResolveScriptSourceBytes(const std::string& logicalPath, std::vector<uint8_t>& out,
		std::string* error = nullptr);

	WLD_API bool ResolveScriptSource(const std::string& logicalPath, std::string& source,
		std::string* error = nullptr);

	WLD_API bool ResolveScriptDiskPath(std::string_view logicalPath, std::filesystem::path& out,
		std::string* error = nullptr);

	WLD_API bool EnsureScriptEditorScaffold(const std::filesystem::path& contentRoot,
		std::string* error = nullptr);
}
