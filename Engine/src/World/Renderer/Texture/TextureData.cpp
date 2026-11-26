#include "wldpch.h"

#include "World/Renderer/Texture/TextureData.h"

#include "World/Core/Application.h"
#include "World/Core/Log.h"
#include "World/Renderer/Texture/TextureImportSettings.h"
#include "World/Utils/Paths.h"

#include <stb_image.h>

#include <cstring>
#include <filesystem>
#include <fstream>

namespace World
{
	namespace
	{
		TextureData MakeWhiteFallback()
		{
			TextureData data;
			data.Pixels = { 255, 255, 255, 255 };
			data.Width = 1;
			data.Height = 1;
			data.Channels = 4;
			data.Valid = false;
			return data;
		}

		
	static bool TryStripEngineContentPrefix(const std::string& path, std::string& outSubpath)
	{
		std::string norm = path;
		for (char& ch : norm)
		{
			if (ch == '\\')
				ch = '/';
		}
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

	static std::filesystem::path ResolveTextureDiskPath(const std::string& path)
	{
		const std::filesystem::path requested(path);
		if (requested.is_absolute())
			return requested;

		std::error_code ec;
		std::string engineSubpath;
		if (TryStripEngineContentPrefix(path, engineSubpath))
		{
			const auto& engRoot = World::Paths::EngineContentRoot();
			if (!engRoot.empty())
			{
				std::filesystem::path engPath = engRoot / engineSubpath;
				if (std::filesystem::exists(engPath, ec))
					return engPath;
				return engPath;
			}
			return requested;
		}

		std::filesystem::path diskPath = World::Paths::AssetRoot() / path;
		if (std::filesystem::exists(diskPath, ec))
			return diskPath;

		if (std::filesystem::exists(requested, ec))
			return requested;

		if (!World::Paths::EngineContentRoot().empty())
		{
			std::string normPath = path;
			for (char& ch : normPath)
			{
				if (ch == '\\')
					ch = '/';
			}
			const std::filesystem::path engFallback = World::Paths::EngineContentRoot() / normPath;
			if (std::filesystem::exists(engFallback, ec))
				return engFallback;
		}

		return diskPath;
	}

	static bool TryReadTextureVfsBytes(const std::string& path, std::vector<uint8_t>& out)
	{
		out.clear();
		if (!Application::HasInstance())
			return false;
		std::error_code vfsError;
		auto& vfs = Application::Get().GetContext().Vfs();
		if (vfs.Read(path, out, vfsError) && !out.empty())
			return true;
		std::string engineSubpath;
		if (!TryStripEngineContentPrefix(path, engineSubpath))
		{
			std::string normPath = path;
			for (char& ch : normPath)
			{
				if (ch == '\\')
					ch = '/';
			}
			out.clear();
			if (vfs.Read("engine/" + normPath, out, vfsError) && !out.empty())
				return true;
		}
		out.clear();
		return false;
	}

	stbi_uc* LoadPixels(const std::string& path, bool flipVertically, int desiredChannels,
			int& width, int& height, int& channels)
		{
			stbi_set_flip_vertically_on_load(flipVertically ? 1 : 0);

			std::vector<uint8_t> bytes;
			if (TryReadTextureVfsBytes(path, bytes))
			{
				stbi_uc* pixels = stbi_load_from_memory(bytes.data(), static_cast<int>(bytes.size()),
					&width, &height, &channels, desiredChannels);
				if (pixels)
					return pixels;
			}

			const std::filesystem::path requested(path);
			if (requested.is_absolute())
				return stbi_load(path.c_str(), &width, &height, &channels, desiredChannels);

			std::filesystem::path diskPath = ResolveTextureDiskPath(path);
			return stbi_load(diskPath.string().c_str(), &width, &height, &channels, desiredChannels);
		}

		bool ReadAssetBytes(const std::string& path, std::vector<uint8_t>& out)
		{
			if (TryReadTextureVfsBytes(path, out))
				return true;

			std::filesystem::path diskPath = ResolveTextureDiskPath(path);

			std::ifstream input(diskPath, std::ios::binary | std::ios::ate);
			if (!input)
				return false;
			const std::streamoff size = input.tellg();
			if (size <= 0)
				return false;
			out.resize(static_cast<size_t>(size));
			input.seekg(0);
			input.read(reinterpret_cast<char*>(out.data()), size);
			if (!input)
			{
				out.clear();
				return false;
			}
			return true;
		}

		bool EndsWith(const std::string& text, const char* suffix)
		{
			const size_t suffixLength = std::strlen(suffix);
			return text.size() >= suffixLength
				&& text.compare(text.size() - suffixLength, suffixLength, suffix) == 0;
		}

		std::vector<std::string> ArtifactPathCandidates(const std::string& path)
		{
			std::vector<std::string> candidates;
			if (EndsWith(path, ".wtexc"))
			{
				candidates.push_back(path);
				return candidates;
			}
			const size_t slash = path.find_last_of('/');
			const size_t dot = path.find_last_of('.');
			if (dot != std::string::npos && (slash == std::string::npos || dot > slash))
				candidates.push_back(path.substr(0, dot) + ".wtexc");
			candidates.push_back(path + ".wtexc");
			return candidates;
		}

		std::string SourcePathForFallback(const std::string& path)
		{
			if (!EndsWith(path, ".wtex"))
				return path;

			std::filesystem::path assetFile = ResolveTextureDiskPath(path);

		TextureImportSettings settings;
		std::string settingsError;
		const bool assetLoaded = LoadTextureImportSettings(assetFile, settings, settingsError);
		if (std::getenv("WLD_TRACE_TEX"))
			WLD_CORE_INFO("[tex-resolve] '{0}' assetFile='{1}' loaded={2} source='{3}' error='{4}'",
				path, assetFile.generic_string(), static_cast<int>(assetLoaded), settings.Source,
				settingsError);
		if (assetLoaded && !settings.Source.empty())
			return settings.Source;

			static const char* const kCandidates[] = { ".png", ".jpg", ".jpeg", ".tga", ".bmp" };
			for (const char* extension : kCandidates)
			{
				std::error_code existsError;
				const std::filesystem::path candidate =
					assetFile.parent_path() / (assetFile.stem().string() + extension);
				if (std::filesystem::is_regular_file(candidate, existsError))
				{
					return candidate.is_absolute() ? candidate.generic_string()
						: candidate.generic_string();
				}
			}
			if (!settingsError.empty())
				WLD_CORE_WARN("Texture asset '{0}': {1}", path, settingsError);
			return path;
		}
	}

	std::string ResolveTextureSourcePath(const std::string& path)
	{
		return SourcePathForFallback(path);
	}

	TextureData LoadTextureData(const std::string& path, bool flipVertically)
	{
		if (path.empty())
			return MakeWhiteFallback();

		if (IsTextureAssetPath(path))
		{
			std::vector<uint8_t> rawBytes;
			if (ReadAssetBytes(path, rawBytes) && !rawBytes.empty())
			{
				const std::string text(reinterpret_cast<const char*>(rawBytes.data()), rawBytes.size());
				const std::string marker = std::string(kTextureAssetPayloadMarker);
				size_t pos = 0;
				while (pos <= text.size())
				{
					const size_t lineEnd = text.find('\n', pos);
					const size_t end = lineEnd == std::string::npos ? text.size() : lineEnd;
					std::string_view line(text.data() + pos, end - pos);
					if (!line.empty() && line.back() == '\r')
						line.remove_suffix(1);
					if (line == marker)
					{
						const size_t payloadStart = lineEnd == std::string::npos ? text.size() : lineEnd + 1;
						if (payloadStart < rawBytes.size())
						{
							std::vector<uint8_t> payload(rawBytes.begin() + static_cast<std::ptrdiff_t>(payloadStart), rawBytes.end());
							return LoadTextureDataFromMemory(payload, flipVertically);
						}
						break;
					}
					if (lineEnd == std::string::npos)
						break;
					pos = lineEnd + 1;
				}
			}
			std::filesystem::path assetFile = ResolveTextureDiskPath(path);
			TextureAssetFile asset;
			std::string containerError;
			if (LoadTextureAssetFile(assetFile, asset, containerError) && !asset.Payload.empty())
				return LoadTextureDataFromMemory(asset.Payload, flipVertically);
		}

		int width = 1;
		int height = 1;
		int channels = 4;
		stbi_uc* pixels = LoadPixels(path, flipVertically, 4, width, height, channels);
		if (!pixels)
		{
			WLD_CORE_WARN("Failed to load image '{0}'; using 1x1 white fallback", path);
			return MakeWhiteFallback();
		}

		TextureData data;
		data.Width = static_cast<uint32_t>(width);
		data.Height = static_cast<uint32_t>(height);
		data.Channels = channels;
		data.Valid = true;

		data.Pixels.assign(pixels, pixels + static_cast<size_t>(width) * height * 4);
		stbi_image_free(pixels);
		return data;
	}

	TextureData LoadTextureDataFromMemory(const std::vector<uint8_t>& bytes, bool flipVertically)
	{
		if (bytes.empty())
			return MakeWhiteFallback();
		stbi_set_flip_vertically_on_load(flipVertically ? 1 : 0);
		int width = 1;
		int height = 1;
		int channels = 4;
		stbi_uc* pixels = stbi_load_from_memory(bytes.data(), static_cast<int>(bytes.size()),
			&width, &height, &channels, 4);
		if (!pixels)
		{
			WLD_CORE_WARN("Failed to decode embedded texture payload ({0} bytes); "
				"using 1x1 white fallback", bytes.size());
			return MakeWhiteFallback();
		}
		TextureData data;
		data.Width = static_cast<uint32_t>(width);
		data.Height = static_cast<uint32_t>(height);
		data.Channels = channels;
		data.Valid = true;
		data.Pixels.assign(pixels, pixels + static_cast<size_t>(width) * height * 4);
		stbi_image_free(pixels);
		return data;
	}

	const uint8_t* TextureAsset::MipData(uint32_t mip) const
	{
		if (!FromArtifact || mip >= Header.MipCount)
			return nullptr;
		const uint64_t start = static_cast<uint64_t>(kTextureArtifactHeaderSize) + Header.Mips[mip].Offset;
		if (start + Header.Mips[mip].Size > Bytes.size())
			return nullptr;
		return Bytes.data() + start;
	}

	uint64_t TextureAsset::MipSize(uint32_t mip) const
	{
		const uint8_t* data = MipData(mip);
		return data ? Header.Mips[mip].Size : 0;
	}

	TextureAsset LoadTextureAsset(const std::string& path, bool flipVertically)
	{
		TextureAsset asset;
		if (path.empty())
		{
			asset.Source = MakeWhiteFallback();
			return asset;
		}

		const std::vector<std::string> candidates = ArtifactPathCandidates(path);
		for (const std::string& artifactPath : candidates)
		{
			std::vector<uint8_t> bytes;
			if (!ReadAssetBytes(artifactPath, bytes))
				continue;
			TextureArtifactHeader header;
			std::string error;
			if (ParseTextureArtifact(bytes, header, error))
			{
				asset.FromArtifact = true;
				asset.Header = header;
				asset.Bytes = std::move(bytes);
				return asset;
			}
			WLD_CORE_WARN("Texture artifact '{0}' rejected: {1}; falling back to the source image",
				artifactPath, error);
		}

		if (IsTextureAssetPath(path))
		{
			std::vector<uint8_t> rawBytes;
			if (ReadAssetBytes(path, rawBytes) && !rawBytes.empty())
			{
				const std::string text(reinterpret_cast<const char*>(rawBytes.data()), rawBytes.size());
				if (text.find(kTextureAssetPayloadMarker) != std::string::npos)
				{
					TextureData decoded = LoadTextureData(path, flipVertically);
					if (decoded.Valid)
					{
						asset.Source = std::move(decoded);
						return asset;
					}
				}
			}
			const std::filesystem::path assetFile = ResolveTextureDiskPath(path);
			TextureAssetFile container;
			std::string containerError;
			if (LoadTextureAssetFile(assetFile, container, containerError) && !container.Payload.empty())
			{
				asset.Source = LoadTextureDataFromMemory(container.Payload, flipVertically);
				return asset;
			}
		}
		asset.Source = LoadTextureData(SourcePathForFallback(path), flipVertically);
		return asset;
	}
}
