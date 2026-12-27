#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace World
{
	struct UiArtImage
	{
		std::vector<uint8_t> Bytes;
		std::string Extension;
		uint32_t Width = 0;
		uint32_t Height = 0;
		std::string Error;
	};

	class UiArtProvider final
	{
	public:
		static constexpr std::size_t MaxImageBytes = 16 * 1024 * 1024;
		static bool Configured();
		static bool Validate(UiArtImage& image);
		static UiArtImage Fetch(const std::string& prompt, const std::string& scope,
			const std::atomic<bool>& cancelled, bool probe);
	};
}
