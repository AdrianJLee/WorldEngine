#include "wldpch.h"
#include "Texture/TextureArtifactBaker.h"
#include "WUI/Common/ThemeAssetProtection.h"

#include "WUI/Panels/TextureSettingsPanel.h"

#include "World/Renderer/Texture/TextureLibrary.h"
#include "World/Renderer/Texture/TextureCompiler.h"

#include <fstream>
#include <vector>

namespace World
{
	namespace
	{
		const char* const kSourceCandidates[] = { ".png", ".jpg", ".jpeg", ".tga", ".bmp" };

		bool WriteFileBytesAtomic(const std::filesystem::path& path, const std::vector<uint8_t>& bytes,
			std::string& error)
		{
			std::error_code directoryError;
			if (!path.parent_path().empty())
				std::filesystem::create_directories(path.parent_path(), directoryError);
			const std::filesystem::path temporary = path.string() + ".tmp-write";
			{
				std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
				if (!output.is_open())
				{
					error = "cannot write " + temporary.generic_string();
					return false;
				}
				output.write(reinterpret_cast<const char*>(bytes.data()),
					static_cast<std::streamsize>(bytes.size()));
			}
			std::error_code renameError;
			std::filesystem::rename(temporary, path, renameError);
			if (renameError)
			{
				std::error_code removeError;
				std::filesystem::remove(path, removeError);
				renameError.clear();
				std::filesystem::rename(temporary, path, renameError);
			}
			if (renameError)
			{
				error = "cannot replace " + path.generic_string() + ": " + renameError.message();
				std::error_code cleanupError;
				std::filesystem::remove(temporary, cleanupError);
				return false;
			}
			return true;
		}

		std::filesystem::path ArtifactPathForSource(const std::filesystem::path& sourceFile)
		{
			return sourceFile.parent_path() / (sourceFile.stem().string() + ".wtexc");
		}

		std::filesystem::path LegacyArtifactPathForSource(const std::filesystem::path& sourceFile)
		{
			return std::filesystem::path(sourceFile.string() + ".wtexc");
		}
	}

	namespace Editor
	{
		bool CommitTextureArtifact(const std::filesystem::path& contentRoot, const std::string& sourceLogical,
			const std::filesystem::path& byteSourceFile, const std::vector<uint8_t>& artifactBytes,
			const TextureArtifactHeader& header, std::string& outError)
		{
			outError.clear();
			const std::filesystem::path artifactFile = ArtifactPathForSource(byteSourceFile);
			if (IsProtectedThemeAsset(artifactFile))
			{
				outError = "Cannot overwrite a read-only theme artifact: " + artifactFile.u8string();
				return false;
			}
			std::string writeError;
			if (!WriteFileBytesAtomic(artifactFile, artifactBytes, writeError))
			{
				outError = writeError;
				return false;
			}
			const std::filesystem::path legacyArtifact = LegacyArtifactPathForSource(byteSourceFile);
			std::error_code legacyError;
			if (!IsProtectedThemeAsset(legacyArtifact) && std::filesystem::is_regular_file(legacyArtifact, legacyError)
				&& std::filesystem::remove(legacyArtifact, legacyError))
				WLD_CORE_INFO("[texture] removed legacy artifact copy: {0}",
					legacyArtifact.filename().generic_string());
			TextureLibrary::Get().Invalidate(sourceLogical);
			const std::string assetLogical = TextureAssetPathForSource(sourceLogical);
			if (assetLogical != sourceLogical)
				TextureLibrary::Get().Invalidate(assetLogical);
			else
			{
				const std::filesystem::path asset(sourceLogical);
				for (const char* extension : kSourceCandidates)
				{
					const std::string sibling =
						(asset.parent_path() / (asset.stem().string() + extension)).generic_string();
					std::error_code siblingError;
					if (std::filesystem::is_regular_file(ResolveTextureDiskPath(contentRoot, sibling), siblingError))
						TextureLibrary::Get().Invalidate(sibling);
				}
			}
			WLD_CORE_INFO("[texture] baked {0} -> {1} ({2}, {3}x{4}, {5} mips)", sourceLogical,
				artifactFile.filename().generic_string(), TextureBlockFormatName(header.Format),
				header.Width, header.Height, header.MipCount);
			return true;
		}

		bool BakeTextureArtifactNow(const std::filesystem::path& contentRoot,
			const std::string& sourceLogical, const TextureImportSettings& settings, std::string& outError)
		{
			outError.clear();
			if (sourceLogical.empty())
			{
				outError = "no source image";
				return false;
			}
			const std::filesystem::path sourceFile = ResolveTextureDiskPath(contentRoot, sourceLogical);
			std::vector<uint8_t> artifactBytes;
			TextureArtifactHeader header;
			std::string bakeError;
			bool baked = false;
			if (IsTextureAssetPath(sourceLogical))
			{
				const TextureAssetDocument document = LoadTextureAssetDocument(contentRoot, sourceLogical);
				if (!document.Valid)
				{
					outError = document.Error;
					return false;
				}
				if (!document.Container)
				{
					outError = "old-style settings file has no embedded source bytes "
						"(re-import it as a single file: double-click its source image in the Content Browser)";
					return false;
				}
				baked = TextureCompiler::BakeBytes(document.Payload, settings, artifactBytes, header,
					bakeError);
			}
			else
				baked = TextureCompiler::BakeFile(sourceFile, settings, artifactBytes, header, bakeError);
			if (!baked)
			{
				outError = bakeError;
				return false;
			}
			return CommitTextureArtifact(contentRoot, sourceLogical, sourceFile, artifactBytes, header,
				outError);
		}
	}
}
