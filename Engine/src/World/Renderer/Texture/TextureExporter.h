#pragma once

#include "World/Core/Export.h"
#include "World/Renderer/Texture/TextureData.h"

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace World
{
	enum class TextureExportFormat : uint8_t
	{
		Auto = 0,
		Png,
		Tga,
		Jpg,
		Bmp,
	};

	struct WLD_API TextureExportOptions
	{
		TextureExportFormat Format = TextureExportFormat::Auto;
		int JpegQuality = 92;
		bool PreserveRawPayloadWhenMatching = true;
		std::vector<std::filesystem::path> SearchRoots;
	};

	struct WLD_API TextureExportResult
	{
		std::filesystem::path OutputPath;
		TextureExportFormat Format = TextureExportFormat::Png;
		uint32_t Width = 0;
		uint32_t Height = 0;
		int Channels = 0;
		bool PreservedOriginalBytes = false;
		bool FromArtifactFallback = false;
		std::vector<std::string> Warnings;
	};

	WLD_API TextureExportFormat InferTextureExportFormat(const std::filesystem::path& outputPath,
		TextureExportFormat fallback = TextureExportFormat::Png);

	WLD_API const char* TextureExportFormatExtension(TextureExportFormat format);

	WLD_API bool EncodeTextureDataToMemory(const TextureData& data, TextureExportFormat format,
		int jpegQuality, std::vector<uint8_t>& outBytes, std::string* error = nullptr);

	WLD_API bool ExportTextureData(const TextureData& data, const std::filesystem::path& outputPath,
		const TextureExportOptions& options = {}, TextureExportResult* result = nullptr,
		std::string* error = nullptr);

	WLD_API bool ExportTextureFile(const std::string& sourcePathOrLogical,
		const std::filesystem::path& outputPath,
		const TextureExportOptions& options = {}, TextureExportResult* result = nullptr,
		std::string* error = nullptr);

	WLD_API bool ReadTextureExportBytes(const std::string& sourcePathOrLogical,
		TextureExportFormat targetFormat, int jpegQuality,
		std::vector<uint8_t>& outBytes, TextureExportFormat* outFormat = nullptr,
		uint32_t* outWidth = nullptr, uint32_t* outHeight = nullptr,
		std::string* error = nullptr,
		const std::vector<std::filesystem::path>& extraSearchRoots = {});
}
