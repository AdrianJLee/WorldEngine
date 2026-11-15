#pragma once

#include "World/Core/Export.h"

#include <cstdint>
#include <string>

namespace World
{
	// ---------------------------------------------------------------------------
	//
	//
	//
	//
	// ---------------------------------------------------------------------------
	struct AssetId
	{
		uint64_t Value = 0;

		constexpr bool IsValid() const { return Value != 0; }
		constexpr bool operator==(const AssetId& other) const { return Value == other.Value; }
		constexpr bool operator!=(const AssetId& other) const { return Value != other.Value; }
		constexpr bool operator<(const AssetId& other) const { return Value < other.Value; }
	};

	WLD_API AssetId GenerateAssetId();

	WLD_API std::string FormatAssetId(AssetId id);
	WLD_API bool ParseAssetId(const std::string& text, AssetId* out);
}

namespace std
{
	template <> struct hash<World::AssetId>
	{
		std::size_t operator()(const World::AssetId& id) const noexcept { return hash<uint64_t>()(id.Value); }
	};
}