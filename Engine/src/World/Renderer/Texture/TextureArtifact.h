#pragma once

#include "World/Core/Export.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace World
{
	//
	enum class TextureBlockFormat : uint16_t
	{
		Rgba8 = 0,
		Bc7 = 1,
		Bc5 = 2,
		Bc4 = 3,
		Bc1 = 4,
		Bc3 = 5,
		Rgba16f = 6,
	};

	WLD_API const char* TextureBlockFormatName(TextureBlockFormat format);
	WLD_API bool IsBlockCompressed(TextureBlockFormat format);
	WLD_API uint32_t TextureBlockBytes(TextureBlockFormat format);
	WLD_API uint32_t TextureBytesPerPixel(TextureBlockFormat format);

	constexpr uint32_t kTextureArtifactVersion = 1;
	constexpr uint32_t kTextureArtifactMagic = 0x58544C57u;   // 'WLTX'
	constexpr uint32_t kTextureArtifactHeaderSize = 336;
	constexpr uint32_t kTextureArtifactMaxMips = 16;

	struct TextureArtifactMip
	{
		uint64_t Offset = 0;
		uint64_t Size = 0;
	};

	struct WLD_API TextureArtifactHeader
	{
		TextureBlockFormat Format = TextureBlockFormat::Rgba8;
		bool Srgb = false;
		bool Premultiplied = false;
		uint32_t Width = 0;
		uint32_t Height = 0;
		uint32_t MipCount = 1;
		uint32_t Wrap = 0;
		uint32_t Filter = 0;
		uint32_t Anisotropy = 1;
		uint32_t Usage = 0;
		uint64_t SettingsHash = 0;
		uint8_t SourceSha256[32] = {};
		uint64_t DataSize = 0;
		TextureArtifactMip Mips[kTextureArtifactMaxMips] {};

		void MipExtent(uint32_t mip, uint32_t& outWidth, uint32_t& outHeight) const;
		uint64_t MipDataSize(uint32_t mip) const;
		static uint32_t MipCountFor(uint32_t width, uint32_t height);
	};

	WLD_API bool ParseTextureArtifactHeader(const uint8_t* bytes, size_t size,
		TextureArtifactHeader& out, std::string& error);
	WLD_API bool ParseTextureArtifact(const std::vector<uint8_t>& bytes,
		TextureArtifactHeader& out, std::string& error);
	WLD_API bool BuildTextureArtifact(const TextureArtifactHeader& header,
		const std::vector<uint8_t>& payload, std::vector<uint8_t>& outBytes, std::string& error);
}
