#pragma once

#include "World/Core/Export.h"
#include "World/Renderer/Texture/TextureArtifact.h"
#include "World/Renderer/Texture/TextureImportSettings.h"

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace World
{
	//
	struct WLD_API TextureBakeStats
	{
		size_t Baked = 0;
		size_t UpToDate = 0;
		size_t Skipped = 0;
		size_t Failed = 0;
		std::vector<std::string> Errors;
	};

	struct WLD_API TextureBakeOptions
	{
		bool Force = false;
		bool Verbose = false;
	};

	class WLD_API TextureCompiler
	{
	public:
		static bool BakeBytes(const std::vector<uint8_t>& sourceBytes,
			const TextureImportSettings& settings, std::vector<uint8_t>& outArtifact,
			TextureArtifactHeader& outHeader, std::string& error);

		static bool BakeFile(const std::filesystem::path& sourceFile,
			const TextureImportSettings& settings, std::vector<uint8_t>& outArtifact,
			TextureArtifactHeader& outHeader, std::string& error);

		static TextureBakeStats BakeDirectory(const std::filesystem::path& sourceRoot,
			const std::filesystem::path& outputRoot, const std::filesystem::path& cacheDir,
			const TextureBakeOptions& options);

		static bool IsTextureSourceExtension(const std::string& extension);
	};
}
