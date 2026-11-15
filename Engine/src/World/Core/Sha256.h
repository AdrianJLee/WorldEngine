#pragma once

#include "World/Core/Export.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace World::Crypto
{
	struct Sha256Digest
	{
		uint8_t Bytes[32] = {};
	};

	WLD_API Sha256Digest Sha256(const uint8_t* data, size_t size);
	WLD_API Sha256Digest Sha256(const std::vector<uint8_t>& bytes);
	WLD_API std::string Sha256Hex(const Sha256Digest& digest);
	WLD_API std::string Sha256Hex(const std::vector<uint8_t>& bytes);
}
