#pragma once

#include "World/Renderer/Texture/TextureArtifact.h"
#include "World/Renderer/Texture/TextureImportSettings.h"

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace World
{
	namespace Editor
	{
		//
		//

		//
		bool BakeTextureArtifactNow(const std::filesystem::path& contentRoot,
			const std::string& sourceLogical, const TextureImportSettings& settings, std::string& outError);

		//
		bool CommitTextureArtifact(const std::filesystem::path& contentRoot, const std::string& sourceLogical,
			const std::filesystem::path& byteSourceFile, const std::vector<uint8_t>& artifactBytes,
			const TextureArtifactHeader& header, std::string& outError);
	}
}
