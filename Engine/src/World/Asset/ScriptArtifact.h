#pragma once

#include "World/Core/Export.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace World::Asset
{
	//
	//
	//   0     4     magic "WSL1"
	//   20    4     payloadCrc32
	//
	//   "script container is truncated (...)"
	//   "script container version X is not supported"
	//   "script container bytecode version X is not supported"
	//   "script container header checksum mismatch"
	//   "script container payload checksum mismatch"
	class WLD_API ScriptArtifact
	{
	public:
		static bool Pack(std::string_view logicalPath, std::string_view source,
			std::vector<uint8_t>& out, std::string* error = nullptr);

		static bool Unpack(std::string_view logicalPath, const uint8_t* data, size_t size,
			std::vector<uint8_t>& outPayload, std::string* error = nullptr);

		static bool IsArtifactBytes(const void* data, size_t size);

		static uint16_t LuauBytecodeVersion();
	};
}
