#pragma once

#include "World/Core/Export.h"
#include "World/Renderer/Texture/TextureArtifact.h"

#include <cstdint>
#include <string>
#include <vector>

namespace World
{
	struct WLD_API TextureData
	{
		std::vector<uint8_t> Pixels;
		uint32_t Width = 1;
		uint32_t Height = 1;
		int Channels = 4;
		bool Valid = true;
	};

	WLD_API TextureData LoadTextureData(const std::string& path, bool flipVertically = false);

	WLD_API TextureData LoadTextureDataFromMemory(const std::vector<uint8_t>& bytes,
		bool flipVertically = false);

	WLD_API std::string ResolveTextureSourcePath(const std::string& path);

	WLD_API TextureData DownsampleTextureData(const TextureData& source, uint32_t maxEdge);

	//
	struct WLD_API TextureAsset
	{
		bool FromArtifact = false;
		TextureArtifactHeader Header {};
		std::vector<uint8_t> Bytes;
		TextureData Source;

		const uint8_t* MipData(uint32_t mip) const;
		uint64_t MipSize(uint32_t mip) const;
	};

	WLD_API TextureAsset LoadTextureAsset(const std::string& path, bool flipVertically = false);
}
