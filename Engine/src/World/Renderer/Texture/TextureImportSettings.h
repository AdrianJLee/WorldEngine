#pragma once

#include "World/Core/AssetId.h"
#include "World/Core/Export.h"

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace World
{
	//
	enum class TextureUsage : uint8_t
	{
		Color = 0,
		Normal = 1,
		Data = 2,
		Hdr = 3,
		Ui = 4,
	};

	enum class TextureCompression : uint8_t
	{
		Auto = 0,
		None,
		BC7,
		BC5,
		BC4,
		BC1,
		BC3,
	};

	enum class TextureWrap : uint8_t { Repeat = 0, Clamp, Mirror };
	enum class TextureFilter : uint8_t { Point = 0, Bilinear, Trilinear };
	enum class TextureMipFilter : uint8_t
	{
		Box = 0,
		GammaCorrect,
	};

	struct WLD_API TextureImportSettings
	{
		std::string Source;
		TextureUsage Usage = TextureUsage::Color;
		bool Srgb = true;
		bool SrgbExplicit = false;
		TextureCompression Compression = TextureCompression::Auto;
		bool Mipmaps = true;
		bool MipmapsExplicit = false;
		TextureMipFilter MipFilter = TextureMipFilter::GammaCorrect;
		uint32_t MaxSize = 0;
		TextureWrap Wrap = TextureWrap::Repeat;
		TextureFilter Filter = TextureFilter::Trilinear;
		uint32_t Anisotropy = 4;
		bool PremultiplyAlpha = false;
		bool FlipY = false;
		AssetId Identity;

		static bool Parse(const std::string& text, TextureImportSettings& out, std::string& error);
		std::string Serialize() const;

		bool EffectiveSrgb() const;
		bool EffectiveMipmaps() const;
		TextureCompression EffectiveCompression() const;
		uint64_t Hash() const;
	};

	WLD_API const char* TextureUsageName(TextureUsage usage);
	WLD_API const char* TextureCompressionName(TextureCompression compression);
	WLD_API const char* TextureWrapName(TextureWrap wrap);
	WLD_API const char* TextureFilterName(TextureFilter filter);
	WLD_API const char* TextureMipFilterName(TextureMipFilter filter);

	WLD_API std::string TextureAssetPathForSource(const std::string& sourcePath);
	WLD_API bool IsTextureAssetPath(const std::string& path);

	//
	//
	//     ---payload
	//
	struct WLD_API TextureAssetFile
	{
		TextureImportSettings Settings;
		std::vector<uint8_t> Payload;
		std::string LegacySource;
	};

	constexpr const char* kTextureAssetPayloadMarker = "---payload";

	WLD_API bool ParseTextureAssetBytes(const std::vector<uint8_t>& bytes, TextureAssetFile& out,
		std::string& error);
	WLD_API bool SerializeTextureAssetBytes(const TextureImportSettings& settings,
		const std::vector<uint8_t>& payload, std::vector<uint8_t>& outBytes, std::string& error,
		AssetId* outIdentity = nullptr);

	WLD_API bool LoadTextureAssetFile(const std::filesystem::path& path, TextureAssetFile& out,
		std::string& error);
	WLD_API bool SaveTextureAssetFile(const std::filesystem::path& path, TextureAssetFile& asset,
		std::string& error);

	WLD_API bool LoadTextureImportSettings(const std::filesystem::path& sidecarPath,
		TextureImportSettings& out, std::string& error);
	WLD_API bool SaveTextureImportSettings(const std::filesystem::path& sidecarPath,
		const TextureImportSettings& settings, std::string& error);
}
