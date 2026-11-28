#include "wldpch.h"

#include "World/Renderer/Texture/TextureExporter.h"

#include "World/Core/Application.h"
#include "World/Renderer/Texture/TextureArtifact.h"
#include "World/Renderer/Texture/TextureImportSettings.h"
#include "World/Utils/Paths.h"

#include <rgbcx.h>
#include <stb_image.h>
#include <stb_image_write.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstring>
#include <fstream>

namespace World
{
	namespace
	{
		std::string ToLowerAscii(std::string text)
		{
			for (char& ch : text)
				ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
			return text;
		}

		std::string NormalizeSlashes(std::string path)
		{
			std::replace(path.begin(), path.end(), '\\', '/');
			return path;
		}

		bool TryStripEnginePrefix(const std::string& path, std::string& outSubpath)
		{
			const std::string norm = NormalizeSlashes(path);
			if (norm.rfind("engine/content/", 0) == 0 || norm.rfind("Engine/content/", 0) == 0)
			{
				outSubpath = norm.substr(15);
				return !outSubpath.empty();
			}
			if (norm.rfind("engine/", 0) == 0 || norm.rfind("Engine/", 0) == 0)
			{
				outSubpath = norm.substr(7);
				return !outSubpath.empty();
			}
			return false;
		}

		bool ReadDiskFileBytes(const std::filesystem::path& path, std::vector<uint8_t>& outBytes)
		{
			outBytes.clear();
			std::error_code existsEc;
			if (path.empty() || !std::filesystem::is_regular_file(path, existsEc))
				return false;
			std::ifstream stream(path, std::ios::binary | std::ios::ate);
			if (!stream)
				return false;
			const std::streamoff fileSize = stream.tellg();
			if (fileSize <= 0)
				return false;
			outBytes.resize(static_cast<size_t>(fileSize));
			stream.seekg(0, std::ios::beg);
			if (!stream.read(reinterpret_cast<char*>(outBytes.data()), fileSize))
			{
				outBytes.clear();
				return false;
			}
			return !outBytes.empty();
		}

		bool WriteAtomicBytes(const std::filesystem::path& targetPath, const std::vector<uint8_t>& bytes,
			std::string* error)
		{
			if (targetPath.empty())
			{
				if (error) *error = "output path is empty";
				return false;
			}
			std::error_code dirEc;
			if (!targetPath.parent_path().empty())
				std::filesystem::create_directories(targetPath.parent_path(), dirEc);

			const std::filesystem::path temporaryPath = targetPath.string() + ".tmp";
			{
				std::ofstream output(temporaryPath, std::ios::binary | std::ios::trunc);
				if (!output)
				{
					if (error) *error = "cannot write " + temporaryPath.generic_string();
					return false;
				}
				if (!bytes.empty())
					output.write(reinterpret_cast<const char*>(bytes.data()),
						static_cast<std::streamsize>(bytes.size()));
				if (!output)
				{
					if (error) *error = "failed writing " + temporaryPath.generic_string();
					return false;
				}
			}

			std::error_code renameEc;
			std::filesystem::rename(temporaryPath, targetPath, renameEc);
			if (renameEc)
			{
				std::error_code removeEc;
				std::filesystem::remove(targetPath, removeEc);
				renameEc.clear();
				std::filesystem::rename(temporaryPath, targetPath, renameEc);
			}
			if (renameEc)
			{
				std::error_code cleanupEc;
				std::filesystem::remove(temporaryPath, cleanupEc);
				if (error) *error = "cannot replace " + targetPath.generic_string() + ": " + renameEc.message();
				return false;
			}
			return true;
		}

		bool ReadCandidateBytes(const std::string& logicalOrDiskPath,
			const std::vector<std::filesystem::path>& extraSearchRoots,
			std::vector<uint8_t>& outBytes,
			std::filesystem::path* outDiskPath = nullptr)
		{
			outBytes.clear();
			if (outDiskPath)
				outDiskPath->clear();
			if (logicalOrDiskPath.empty())
				return false;

			const std::filesystem::path directPath(logicalOrDiskPath);
			if (ReadDiskFileBytes(directPath, outBytes))
			{
				if (outDiskPath) *outDiskPath = directPath;
				return true;
			}

			const std::string norm = NormalizeSlashes(logicalOrDiskPath);
			std::string engineSubpath;
			const bool hasEnginePrefix = TryStripEnginePrefix(norm, engineSubpath);

			for (const std::filesystem::path& root : extraSearchRoots)
			{
				if (root.empty())
					continue;
				const std::filesystem::path candidate = root / norm;
				if (ReadDiskFileBytes(candidate, outBytes))
				{
					if (outDiskPath) *outDiskPath = candidate;
					return true;
				}
			}

			if (Application::HasInstance())
			{
				std::error_code vfsEc;
				auto& vfs = Application::Get().GetContext().Vfs();
				if (vfs.Read(norm, outBytes, vfsEc) && !outBytes.empty())
					return true;
				if (!hasEnginePrefix)
				{
					outBytes.clear();
					if (vfs.Read("engine/" + norm, outBytes, vfsEc) && !outBytes.empty())
						return true;
				}
			}

			if (hasEnginePrefix)
			{
				const std::filesystem::path engCand = Paths::EngineContentRoot() / engineSubpath;
				if (ReadDiskFileBytes(engCand, outBytes))
				{
					if (outDiskPath) *outDiskPath = engCand;
					return true;
				}
			}
			else
			{
				if (!Paths::AssetRoot().empty())
				{
					const std::filesystem::path assetCand = Paths::AssetRoot() / norm;
					if (ReadDiskFileBytes(assetCand, outBytes))
					{
						if (outDiskPath) *outDiskPath = assetCand;
						return true;
					}
				}
				if (!Paths::EngineContentRoot().empty())
				{
					const std::filesystem::path engFallback = Paths::EngineContentRoot() / norm;
					if (ReadDiskFileBytes(engFallback, outBytes))
					{
						if (outDiskPath) *outDiskPath = engFallback;
						return true;
					}
				}
			}
			return false;
		}

		bool DetectEncodedImageFormat(const std::vector<uint8_t>& bytes, TextureExportFormat& outFormat)
		{
			if (bytes.size() >= 8
				&& bytes[0] == 0x89 && bytes[1] == 0x50 && bytes[2] == 0x4E && bytes[3] == 0x47
				&& bytes[4] == 0x0D && bytes[5] == 0x0A && bytes[6] == 0x1A && bytes[7] == 0x0A)
			{
				outFormat = TextureExportFormat::Png;
				return true;
			}
			if (bytes.size() >= 3
				&& bytes[0] == 0xFF && bytes[1] == 0xD8 && bytes[2] == 0xFF)
			{
				outFormat = TextureExportFormat::Jpg;
				return true;
			}
			if (bytes.size() >= 26 && bytes[0] == 'B' && bytes[1] == 'M')
			{
				outFormat = TextureExportFormat::Bmp;
				return true;
			}
			return false;
		}

		void StbWriteCallback(void* context, void* data, int size)
		{
			if (!context || !data || size <= 0)
				return;
			auto* outBytes = static_cast<std::vector<uint8_t>*>(context);
			const auto* begin = static_cast<const uint8_t*>(data);
			outBytes->insert(outBytes->end(), begin, begin + size);
		}

		bool DecodeRawImagePreservingChannels(const std::vector<uint8_t>& encodedBytes, TextureData& outData,
			std::string* error)
		{
			if (encodedBytes.empty())
			{
				if (error) *error = "encoded image buffer is empty";
				return false;
			}
			stbi_set_flip_vertically_on_load_thread(0);
			int width = 0;
			int height = 0;
			int channels = 0;
			stbi_uc* pixels = stbi_load_from_memory(encodedBytes.data(),
				static_cast<int>(encodedBytes.size()), &width, &height, &channels, 0);
			if (!pixels || width <= 0 || height <= 0 || channels <= 0)
			{
				if (pixels) stbi_image_free(pixels);
				if (error) *error = "cannot decode image bytes";
				return false;
			}
			outData.Width = static_cast<uint32_t>(width);
			outData.Height = static_cast<uint32_t>(height);
			outData.Channels = channels;
			outData.Valid = true;
			const size_t totalBytes = static_cast<size_t>(width) * static_cast<size_t>(height)
				* static_cast<size_t>(channels);
			outData.Pixels.assign(pixels, pixels + totalBytes);
			stbi_image_free(pixels);
			return true;
		}

		std::vector<std::string> ArtifactCandidatesFor(const std::string& path)
		{
			std::vector<std::string> candidates;
			const std::string norm = NormalizeSlashes(path);
			if (norm.size() >= 6 && norm.compare(norm.size() - 6, 6, ".wtexc") == 0)
			{
				candidates.push_back(norm);
				return candidates;
			}
			const size_t slash = norm.find_last_of('/');
			const size_t dot = norm.find_last_of('.');
			if (dot != std::string::npos && (slash == std::string::npos || dot > slash))
				candidates.push_back(norm.substr(0, dot) + ".wtexc");
			candidates.push_back(norm + ".wtexc");
			return candidates;
		}

		bool DecodeArtifactToTextureData(const std::vector<uint8_t>& artifactBytes, TextureData& outData,
			std::string* error)
		{
			TextureArtifactHeader header {};
			std::string parseError;
			if (!ParseTextureArtifact(artifactBytes, header, parseError))
			{
				if (error) *error = "invalid .wtexc artifact: " + parseError;
				return false;
			}
			if (header.Width == 0 || header.Height == 0 || header.MipCount == 0)
			{
				if (error) *error = ".wtexc artifact has zero extent";
				return false;
			}
			const uint64_t mip0Offset = static_cast<uint64_t>(kTextureArtifactHeaderSize) + header.Mips[0].Offset;
			const uint64_t mip0Size = header.Mips[0].Size;
			if (mip0Offset + mip0Size > artifactBytes.size())
			{
				if (error) *error = ".wtexc mip 0 payload truncated";
				return false;
			}
			const uint8_t* mip0 = artifactBytes.data() + mip0Offset;
			if (header.Format == TextureBlockFormat::Rgba8)
			{
				const uint64_t expected = static_cast<uint64_t>(header.Width) * header.Height * 4ull;
				if (mip0Size < expected)
				{
					if (error) *error = ".wtexc RGBA8 payload too small";
					return false;
				}
				outData.Width = header.Width;
				outData.Height = header.Height;
				outData.Channels = 4;
				outData.Valid = true;
				outData.Pixels.assign(mip0, mip0 + expected);
				return true;
			}

			if (header.Format == TextureBlockFormat::Bc1
				|| header.Format == TextureBlockFormat::Bc3
				|| header.Format == TextureBlockFormat::Bc4
				|| header.Format == TextureBlockFormat::Bc5)
			{
				rgbcx::init();
				const uint32_t blocksX = (header.Width + 3u) / 4u;
				const uint32_t blocksY = (header.Height + 3u) / 4u;
				const uint32_t blockBytes = TextureBlockBytes(header.Format);
				if (mip0Size < static_cast<uint64_t>(blocksX) * blocksY * blockBytes)
				{
					if (error) *error = ".wtexc BCn payload truncated";
					return false;
				}
				outData.Width = header.Width;
				outData.Height = header.Height;
				outData.Channels = 4;
				outData.Valid = true;
				outData.Pixels.assign(static_cast<size_t>(header.Width) * header.Height * 4u, 255u);

				for (uint32_t blockY = 0; blockY < blocksY; ++blockY)
				{
					for (uint32_t blockX = 0; blockX < blocksX; ++blockX)
					{
						const uint8_t* blockPtr = mip0 + (static_cast<size_t>(blockY) * blocksX + blockX) * blockBytes;
						std::array<uint8_t, 64> decodedBlock {};
						if (header.Format == TextureBlockFormat::Bc1)
						{
							rgbcx::unpack_bc1(blockPtr, decodedBlock.data(), true);
						}
						else if (header.Format == TextureBlockFormat::Bc3)
						{
							rgbcx::unpack_bc3(blockPtr, decodedBlock.data());
						}
						else if (header.Format == TextureBlockFormat::Bc4)
						{
							std::array<uint8_t, 16> gray {};
							rgbcx::unpack_bc4(blockPtr, gray.data(), 1);
							for (size_t px = 0; px < 16; ++px)
							{
								decodedBlock[px * 4 + 0] = gray[px];
								decodedBlock[px * 4 + 1] = gray[px];
								decodedBlock[px * 4 + 2] = gray[px];
								decodedBlock[px * 4 + 3] = 255u;
							}
						}
						else
						{
							for (size_t px = 0; px < 16; ++px)
							{
								decodedBlock[px * 4 + 2] = 255u;
								decodedBlock[px * 4 + 3] = 255u;
							}
							rgbcx::unpack_bc5(blockPtr, decodedBlock.data(), 0, 1, 4);
						}

						for (uint32_t localY = 0; localY < 4u; ++localY)
						{
							const uint32_t pixelY = blockY * 4u + localY;
							if (pixelY >= header.Height)
								continue;
							for (uint32_t localX = 0; localX < 4u; ++localX)
							{
								const uint32_t pixelX = blockX * 4u + localX;
								if (pixelX >= header.Width)
									continue;
								const size_t srcOffset = (static_cast<size_t>(localY) * 4u + localX) * 4u;
								const size_t dstOffset = (static_cast<size_t>(pixelY) * header.Width + pixelX) * 4u;
								std::memcpy(outData.Pixels.data() + dstOffset, decodedBlock.data() + srcOffset, 4u);
							}
						}
					}
				}
				return true;
			}

			if (error)
				*error = std::string("cannot decode ") + TextureBlockFormatName(header.Format)
					+ " .wtexc without embedded source payload in .wtex";
			return false;
		}

		bool LoadRawOrDecodedTexture(const std::string& sourcePathOrLogical,
			const TextureExportOptions& options,
			std::vector<uint8_t>& outRawBytes,
			TextureExportFormat& outRawFormat,
			bool& outHasRawFormat,
			TextureData& outDecoded,
			bool& outFromArtifactFallback,
			std::string* error)
		{
			outRawBytes.clear();
			outHasRawFormat = false;
			outDecoded = TextureData {};
			outDecoded.Valid = false;
			outFromArtifactFallback = false;

			std::vector<uint8_t> fileBytes;
			std::filesystem::path resolvedDisk;
			if (ReadCandidateBytes(sourcePathOrLogical, options.SearchRoots, fileBytes, &resolvedDisk))
			{
				if (IsTextureAssetPath(NormalizeSlashes(sourcePathOrLogical)))
				{
					TextureAssetFile assetFile;
					std::string parseError;
					if (!ParseTextureAssetBytes(fileBytes, assetFile, parseError))
					{
						if (error) *error = "invalid .wtex asset '" + sourcePathOrLogical + "': " + parseError;
						return false;
					}
					if (!assetFile.Payload.empty())
					{
						outRawBytes = std::move(assetFile.Payload);
						outHasRawFormat = DetectEncodedImageFormat(outRawBytes, outRawFormat);
						return true;
					}

					std::vector<std::string> fallbackCandidates;
					if (!assetFile.Settings.Source.empty())
						fallbackCandidates.push_back(assetFile.Settings.Source);
					const std::filesystem::path baseStem = resolvedDisk.empty()
						? std::filesystem::path(NormalizeSlashes(sourcePathOrLogical)) : resolvedDisk;
					for (const char* ext : { ".png", ".jpg", ".jpeg", ".tga", ".bmp" })
					{
						std::filesystem::path cand = baseStem;
						cand.replace_extension(ext);
						fallbackCandidates.push_back(cand.generic_string());
					}
					for (const std::string& cand : fallbackCandidates)
					{
						if (ReadCandidateBytes(cand, options.SearchRoots, outRawBytes))
						{
							outHasRawFormat = DetectEncodedImageFormat(outRawBytes, outRawFormat);
							return true;
						}
					}
				}
				else
				{
					const std::string lowerSrc = ToLowerAscii(NormalizeSlashes(sourcePathOrLogical));
					const bool isArtifactMagic = fileBytes.size() >= 4u
						&& fileBytes[0] == 'W' && fileBytes[1] == 'L' && fileBytes[2] == 'T' && fileBytes[3] == 'X';
					if (isArtifactMagic || (lowerSrc.size() >= 6u && lowerSrc.compare(lowerSrc.size() - 6u, 6u, ".wtexc") == 0))
					{
						if (DecodeArtifactToTextureData(fileBytes, outDecoded, error))
						{
							outFromArtifactFallback = true;
							return true;
						}
						return false;
					}
					outRawBytes = std::move(fileBytes);
					outHasRawFormat = DetectEncodedImageFormat(outRawBytes, outRawFormat);
					return true;
				}
			}
			else if (!IsTextureAssetPath(NormalizeSlashes(sourcePathOrLogical)))
			{
				const std::string wtexCand = TextureAssetPathForSource(NormalizeSlashes(sourcePathOrLogical));
				if (wtexCand != NormalizeSlashes(sourcePathOrLogical)
					&& ReadCandidateBytes(wtexCand, options.SearchRoots, fileBytes, &resolvedDisk))
				{
					TextureAssetFile assetFile;
					std::string parseError;
					if (ParseTextureAssetBytes(fileBytes, assetFile, parseError) && !assetFile.Payload.empty())
					{
						outRawBytes = std::move(assetFile.Payload);
						outHasRawFormat = DetectEncodedImageFormat(outRawBytes, outRawFormat);
						return true;
					}
				}
			}

			std::string lastArtifactError;
			for (const std::string& artCand : ArtifactCandidatesFor(sourcePathOrLogical))
			{
				std::vector<uint8_t> artifactBytes;
				if (!ReadCandidateBytes(artCand, options.SearchRoots, artifactBytes))
					continue;
				if (DecodeArtifactToTextureData(artifactBytes, outDecoded, &lastArtifactError))
				{
					outFromArtifactFallback = true;
					return true;
				}
			}

			if (error)
			{
				*error = lastArtifactError.empty()
					? ("cannot locate readable texture payload or source image for '" + sourcePathOrLogical + "'")
					: lastArtifactError;
			}
			return false;
		}
	}

	TextureExportFormat InferTextureExportFormat(const std::filesystem::path& outputPath,
		TextureExportFormat fallback)
	{
		const std::string ext = ToLowerAscii(outputPath.extension().string());
		if (ext == ".png") return TextureExportFormat::Png;
		if (ext == ".tga") return TextureExportFormat::Tga;
		if (ext == ".jpg" || ext == ".jpeg") return TextureExportFormat::Jpg;
		if (ext == ".bmp") return TextureExportFormat::Bmp;
		return fallback == TextureExportFormat::Auto ? TextureExportFormat::Png : fallback;
	}

	const char* TextureExportFormatExtension(TextureExportFormat format)
	{
		switch (format)
		{
			case TextureExportFormat::Tga: return ".tga";
			case TextureExportFormat::Jpg: return ".jpg";
			case TextureExportFormat::Bmp: return ".bmp";
			case TextureExportFormat::Auto:
			case TextureExportFormat::Png:
			default:
				return ".png";
		}
	}

	bool EncodeTextureDataToMemory(const TextureData& data, TextureExportFormat format,
		int jpegQuality, std::vector<uint8_t>& outBytes, std::string* error)
	{
		outBytes.clear();
		if (!data.Valid || data.Width == 0 || data.Height == 0 || data.Pixels.empty())
		{
			if (error) *error = "texture data is invalid or empty";
			return false;
		}
		const size_t pixelCount = static_cast<size_t>(data.Width) * static_cast<size_t>(data.Height);
		int channels = data.Channels;
		if (channels <= 0 || data.Pixels.size() < pixelCount * static_cast<size_t>(channels))
		{
			if (data.Pixels.size() == pixelCount * 4u)
				channels = 4;
			else if (data.Pixels.size() == pixelCount * 3u)
				channels = 3;
			else if (data.Pixels.size() == pixelCount)
				channels = 1;
			else
			{
				if (error) *error = "texture pixel buffer size does not match dimensions/channels";
				return false;
			}
		}

		const TextureExportFormat resolvedFormat =
			format == TextureExportFormat::Auto ? TextureExportFormat::Png : format;
		int ok = 0;
		const int pixelWidth = static_cast<int>(data.Width);
		const int pixelHeight = static_cast<int>(data.Height);
		stbi_flip_vertically_on_write(0);
		switch (resolvedFormat)
		{
			case TextureExportFormat::Png:
				ok = stbi_write_png_to_func(StbWriteCallback, &outBytes, pixelWidth, pixelHeight, channels,
					data.Pixels.data(), pixelWidth * channels);
				break;
			case TextureExportFormat::Tga:
				ok = stbi_write_tga_to_func(StbWriteCallback, &outBytes, pixelWidth, pixelHeight, channels,
					data.Pixels.data());
				break;
			case TextureExportFormat::Jpg:
			{
				const int clampedQuality = std::clamp(jpegQuality, 1, 100);
				if (channels == 2)
				{
					std::vector<uint8_t> rgb(pixelCount * 3u, 0u);
					for (size_t index = 0; index < pixelCount; ++index)
					{
						const uint8_t luma = data.Pixels[index * 2u];
						rgb[index * 3u + 0] = luma;
						rgb[index * 3u + 1] = luma;
						rgb[index * 3u + 2] = luma;
					}
					ok = stbi_write_jpg_to_func(StbWriteCallback, &outBytes, pixelWidth, pixelHeight, 3,
						rgb.data(), clampedQuality);
				}
				else
				{
					ok = stbi_write_jpg_to_func(StbWriteCallback, &outBytes, pixelWidth, pixelHeight, channels,
						data.Pixels.data(), clampedQuality);
				}
				break;
			}
			case TextureExportFormat::Bmp:
			{
				if (channels == 2)
				{
					std::vector<uint8_t> rgb(pixelCount * 3u, 0u);
					for (size_t index = 0; index < pixelCount; ++index)
					{
						const uint8_t luma = data.Pixels[index * 2u];
						rgb[index * 3u + 0] = luma;
						rgb[index * 3u + 1] = luma;
						rgb[index * 3u + 2] = luma;
					}
					ok = stbi_write_bmp_to_func(StbWriteCallback, &outBytes, pixelWidth, pixelHeight, 3, rgb.data());
				}
				else
				{
					ok = stbi_write_bmp_to_func(StbWriteCallback, &outBytes, pixelWidth, pixelHeight, channels,
						data.Pixels.data());
				}
				break;
			}
			default:
				break;
		}
		if (!ok || outBytes.empty())
		{
			outBytes.clear();
			if (error) *error = "image encoder failed";
			return false;
		}
		return true;
	}

	bool ExportTextureData(const TextureData& data, const std::filesystem::path& outputPath,
		const TextureExportOptions& options, TextureExportResult* result, std::string* error)
	{
		const TextureExportFormat format = options.Format == TextureExportFormat::Auto
			? InferTextureExportFormat(outputPath, TextureExportFormat::Png)
			: options.Format;
		std::vector<uint8_t> encoded;
		if (!EncodeTextureDataToMemory(data, format, options.JpegQuality, encoded, error))
			return false;
		if (!WriteAtomicBytes(outputPath, encoded, error))
			return false;
		if (result)
		{
			result->OutputPath = outputPath;
			result->Format = format;
			result->Width = data.Width;
			result->Height = data.Height;
			result->Channels = data.Channels;
			result->PreservedOriginalBytes = false;
			result->FromArtifactFallback = false;
			result->Warnings.clear();
		}
		return true;
	}

	bool ExportTextureFile(const std::string& sourcePathOrLogical,
		const std::filesystem::path& outputPath,
		const TextureExportOptions& options, TextureExportResult* result, std::string* error)
	{
		const TextureExportFormat targetFormat = options.Format == TextureExportFormat::Auto
			? InferTextureExportFormat(outputPath, TextureExportFormat::Png)
			: options.Format;

		std::vector<uint8_t> rawBytes;
		TextureExportFormat rawFormat = TextureExportFormat::Png;
		bool hasRawFormat = false;
		TextureData decoded;
		bool fromArtifactFallback = false;
		if (!LoadRawOrDecodedTexture(sourcePathOrLogical, options, rawBytes, rawFormat,
			hasRawFormat, decoded, fromArtifactFallback, error))
		{
			return false;
		}

		std::vector<uint8_t> finalBytes;
		bool preserved = false;
		uint32_t width = 0;
		uint32_t height = 0;
		int channels = 0;

		if (!rawBytes.empty())
		{
			if (options.PreserveRawPayloadWhenMatching && hasRawFormat && rawFormat == targetFormat)
			{
				int infoW = 0;
				int infoH = 0;
				int infoC = 0;
				if (stbi_info_from_memory(rawBytes.data(), static_cast<int>(rawBytes.size()),
					&infoW, &infoH, &infoC))
				{
					width = static_cast<uint32_t>(infoW);
					height = static_cast<uint32_t>(infoH);
					channels = infoC;
				}
				finalBytes = std::move(rawBytes);
				preserved = true;
			}
			else
			{
				if (!DecodeRawImagePreservingChannels(rawBytes, decoded, error))
					return false;
			}
		}

		if (!preserved)
		{
			if (!EncodeTextureDataToMemory(decoded, targetFormat, options.JpegQuality, finalBytes, error))
				return false;
			width = decoded.Width;
			height = decoded.Height;
			channels = decoded.Channels;
		}

		if (!WriteAtomicBytes(outputPath, finalBytes, error))
			return false;

		if (result)
		{
			result->OutputPath = outputPath;
			result->Format = targetFormat;
			result->Width = width;
			result->Height = height;
			result->Channels = channels;
			result->PreservedOriginalBytes = preserved;
			result->FromArtifactFallback = fromArtifactFallback;
			result->Warnings.clear();
			if (fromArtifactFallback)
				result->Warnings.push_back("exported from cooked .wtexc fallback (no embedded source payload)");
		}
		return true;
	}

	bool ReadTextureExportBytes(const std::string& sourcePathOrLogical,
		TextureExportFormat targetFormat, int jpegQuality,
		std::vector<uint8_t>& outBytes, TextureExportFormat* outFormat,
		uint32_t* outWidth, uint32_t* outHeight, std::string* error,
		const std::vector<std::filesystem::path>& extraSearchRoots)
	{
		outBytes.clear();
		TextureExportOptions opts;
		opts.Format = targetFormat;
		opts.JpegQuality = jpegQuality;
		opts.SearchRoots = extraSearchRoots;

		std::vector<uint8_t> rawBytes;
		TextureExportFormat rawFormat = TextureExportFormat::Png;
		bool hasRawFormat = false;
		TextureData decoded;
		bool fromArtifactFallback = false;
		if (!LoadRawOrDecodedTexture(sourcePathOrLogical, opts, rawBytes, rawFormat,
			hasRawFormat, decoded, fromArtifactFallback, error))
		{
			return false;
		}

		TextureExportFormat finalFormat = targetFormat;
		if (targetFormat == TextureExportFormat::Auto)
		{
			if (hasRawFormat && (rawFormat == TextureExportFormat::Png || rawFormat == TextureExportFormat::Jpg))
				finalFormat = rawFormat;
			else
				finalFormat = TextureExportFormat::Png;
		}

		if (!rawBytes.empty() && hasRawFormat && rawFormat == finalFormat)
		{
			int infoW = 0;
			int infoH = 0;
			int infoC = 0;
			if (stbi_info_from_memory(rawBytes.data(), static_cast<int>(rawBytes.size()),
				&infoW, &infoH, &infoC))
			{
				if (outWidth) *outWidth = static_cast<uint32_t>(infoW);
				if (outHeight) *outHeight = static_cast<uint32_t>(infoH);
			}
			outBytes = std::move(rawBytes);
			if (outFormat) *outFormat = finalFormat;
			return true;
		}

		if (!rawBytes.empty() && !DecodeRawImagePreservingChannels(rawBytes, decoded, error))
			return false;

		if (!EncodeTextureDataToMemory(decoded, finalFormat, jpegQuality, outBytes, error))
			return false;
		if (outFormat) *outFormat = finalFormat;
		if (outWidth) *outWidth = decoded.Width;
		if (outHeight) *outHeight = decoded.Height;
		return true;
	}
}
