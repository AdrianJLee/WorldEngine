#include "wldpch.h"
#include "Core/EditorCooker.h"

#include "World/Asset/BuiltinImporters.h"
#include "World/Asset/CookPipeline.h"
#include "World/Level/Authoring/LevelCatalog.h"
#include "World/Level/Authoring/LevelPackage.h"
#include "World/Level/Cooking/LevelCooker.h"
#include "World/Asset/ProjectManifest.h"
#include "World/Core/Vfs/PackageProvider.h"
#include "World/Plugins/PluginPackaging.h"
#include "World/Renderer/MaterialLibrary.h"
#include "World/Renderer/MaterialSurface.h"
#include "World/Renderer/ShaderUtils.h"
#include "World/Renderer/Texture/TextureCompiler.h"
#include "World/Utils/Paths.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <fstream>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <vector>

namespace World::Editor
{
	namespace fs = std::filesystem;

	namespace
	{
		//   <…>.VSMain|VSMainInstanced|VSMainSkinned.spv | .gl.spv
		//   <…>.PSMain.reflection.json | .gl.reflection.json
		//  `MaterialLibrary::SurfaceArtifactLogicalPath` / `SurfaceReflectionLogicalPath`,
		void StageEngineContent(const fs::path& cookedContentDir, const fs::path& textureCacheDir,
			size_t& outFilesCopied, bool stripSourceTextures)
		{
			outFilesCopied = 0;
			const fs::path engineRoot = World::Paths::EngineContentRoot();
			std::error_code ec;
			if (engineRoot.empty() || !fs::is_directory(engineRoot, ec))
				return;

			const fs::path targetBase = cookedContentDir / "engine";
			const World::TextureBakeStats engineTextures = World::TextureCompiler::BakeDirectory(
				engineRoot, targetBase, textureCacheDir, World::TextureBakeOptions {});
			WLD_CORE_INFO("[tex-engine] baked={0} uptodate={1} skipped={2} failed={3}",
				engineTextures.Baked, engineTextures.UpToDate, engineTextures.Skipped, engineTextures.Failed);
			for (const std::string& textureError : engineTextures.Errors)
				WLD_CORE_ERROR("[tex-engine] {0}", textureError);
			if (engineTextures.Failed)
				throw std::runtime_error("Engine content texture baking failed ("
					+ std::to_string(engineTextures.Failed) + " failed)");

			for (const fs::directory_entry& entry : fs::recursive_directory_iterator(
				engineRoot, fs::directory_options::skip_permission_denied, ec))
			{
				if (ec || !entry.is_regular_file(ec))
					continue;
				const fs::path relative = fs::relative(entry.path(), engineRoot, ec);
				if (ec || relative.empty())
					continue;
				const std::string filenameLower = [&]()
				{
					std::string name = entry.path().filename().string();
					for (char& ch : name)
						ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
					return name;
				}();
				std::string ext = entry.path().extension().string();
				for (char& ch : ext)
					ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));

				if (ext == ".gltf" || ext == ".glb" || ext == ".obj" || ext == ".fbx" || filenameLower == ".gitkeep")
					continue;
				if (World::TextureCompiler::IsTextureSourceExtension(ext))
					continue;
				if (stripSourceTextures && ext == ".wtex")
					continue;
				if (filenameLower.size() > 11 && filenameLower.compare(filenameLower.size() - 11, 11, ".wmodel.png") == 0)
					continue;
				if (filenameLower.size() > 9 && filenameLower.compare(filenameLower.size() - 9, 9, ".wmat.png") == 0)
					continue;

				const fs::path dst = targetBase / relative;
				fs::create_directories(dst.parent_path(), ec);
				fs::copy_file(entry.path(), dst, fs::copy_options::overwrite_existing, ec);
				if (!ec)
					++outFilesCopied;
			}
		}

		struct SurfaceBakeResult
		{
			size_t Shaders = 0;
			size_t Artifacts = 0;
			size_t Failed = 0;
			size_t Libraries = 0;
			std::string Error;
		};

		bool IsMaterialLibraryShader(const fs::path& relativePath)
		{
			const std::string normalized = relativePath.generic_string();
			const std::string marker = "shaders/lib/";
			size_t at = normalized.find(marker);
			while (at != std::string::npos)
			{
				if (at == 0 || normalized[at - 1] == '/')
					return true;
				at = normalized.find(marker, at + 1);
			}
			return false;
		}

		std::vector<fs::path> SurfaceIncludeRoots(const fs::path& contentRoot, const fs::path& shaderFile)
		{
			std::vector<fs::path> roots;
			const auto add = [&roots](const fs::path& candidate)
			{
				if (candidate.empty())
					return;
				std::error_code ec;
				if (!fs::is_directory(candidate, ec))
					return;
				const fs::path absolute = fs::absolute(candidate, ec);
				if (ec || absolute.empty())
					return;
				const fs::path normalized = absolute.lexically_normal();
				if (std::find(roots.begin(), roots.end(), normalized) == roots.end())
					roots.push_back(normalized);
			};
			add(shaderFile.parent_path());
			add(contentRoot / "shaders");
			return roots;
		}

		bool WriteFileBytes(const fs::path& path, const std::vector<uint8_t>& bytes, std::string& error)
		{
			std::error_code dirEc;
			fs::create_directories(path.parent_path(), dirEc);
			std::ofstream stream(path, std::ios::binary | std::ios::trunc);
			if (!stream)
			{
				error = "cannot write " + path.string();
				return false;
			}
			if (!bytes.empty())
				stream.write(reinterpret_cast<const char*>(bytes.data()),
					static_cast<std::streamsize>(bytes.size()));
			return static_cast<bool>(stream);
		}

		//
		std::string FormatSurfaceFailure(const World::SurfaceCompileResult& compiled,
			const std::string& shaderPath)
		{
			std::string message;
			std::string fallbackMessage;
			std::string location;
			const auto pointsAtUserSource = [](const World::SurfaceDiagnostic& diagnostic)
			{
				return diagnostic.InUserSource
					|| diagnostic.File.find("surface_user.slang") != std::string::npos;
			};
			for (const World::SurfaceDiagnostic& diagnostic : compiled.Diagnostics)
			{
				if (diagnostic.Severity != "error")
					continue;
				if (message.empty() && diagnostic.Message.find("error[") != std::string::npos)
					message = diagnostic.Message;
				if (fallbackMessage.empty() && !diagnostic.Message.empty())
					fallbackMessage = diagnostic.Message;
				if (location.empty() && pointsAtUserSource(diagnostic))
				{
					const uint32_t line = diagnostic.InUserSource && diagnostic.UserLine != 0
						? diagnostic.UserLine : diagnostic.Line;
					const uint32_t column = diagnostic.InUserSource && diagnostic.UserColumn != 0
						? diagnostic.UserColumn : diagnostic.Column;
					if (line != 0)
					{
						location = " at " + shaderPath + ":" + std::to_string(line)
							+ ":" + std::to_string(column);
					}
				}
			}
			if (location.empty())
			{
				for (const World::SurfaceDiagnostic& diagnostic : compiled.Diagnostics)
				{
					if (diagnostic.Severity != "error" || diagnostic.File.empty() || diagnostic.Line == 0)
						continue;
					location = " (engine wrapper " + diagnostic.File + ":"
						+ std::to_string(diagnostic.Line) + ":" + std::to_string(diagnostic.Column) + ")";
					break;
				}
			}
			if (message.empty() && !fallbackMessage.empty())
				message = fallbackMessage;
			if (message.empty())
			{
				std::string firstLine = compiled.RawToolOutput;
				const size_t newline = firstLine.find('\n');
				if (newline != std::string::npos)
					firstLine.erase(newline);
				if (!firstLine.empty() && firstLine.back() == '\r')
					firstLine.pop_back();
				message = firstLine.empty() ? std::string("Slang reported no diagnostics") : firstLine;
			}
			if (message.empty())
				message = fallbackMessage;
			return message + location;
		}

		SurfaceBakeResult BakeSurfaceMaterials(const fs::path& contentRoot, const fs::path& outputDir)
		{
			SurfaceBakeResult result;
			std::error_code ec;
			if (!fs::is_directory(contentRoot, ec))
				return result;

			for (const fs::directory_entry& entry : fs::recursive_directory_iterator(
				contentRoot, fs::directory_options::skip_permission_denied, ec))
			{
				const std::string extension = entry.path().extension().string();
				if (!entry.is_regular_file(ec) || extension != ".slang")
					continue;

				std::ifstream stream(entry.path(), std::ios::binary);
				if (!stream)
				{
					++result.Failed;
					if (result.Error.empty())
						result.Error = "cannot read surface shader: " + entry.path().string();
					continue;
				}
				std::ostringstream buffer;
				buffer << stream.rdbuf();
				const std::string source = buffer.str();
				if (source.empty())
					continue;

				std::error_code relEc;
				fs::path relative = fs::relative(entry.path(), contentRoot, relEc);
				if (relEc || relative.empty())
					relative = entry.path().filename();
				const std::string shaderPath = relative.generic_string();

				if (IsMaterialLibraryShader(relative))
				{
					++result.Libraries;
					continue;
				}
				++result.Shaders;

				const std::vector<fs::path> includeRoots = SurfaceIncludeRoots(contentRoot, entry.path());
				for (const World::SurfaceShaderBackend backend :
					{ World::SurfaceShaderBackend::VulkanSpirV, World::SurfaceShaderBackend::OpenGLSpirV })
				{
					const bool gl = backend == World::SurfaceShaderBackend::OpenGLSpirV;
					const World::SurfaceCompileResult compiled =
						World::MaterialSurfaceCompiler::CompileSurface(source, shaderPath, backend, includeRoots);
					if (!compiled.Success)
					{
						++result.Failed;
						if (result.Error.empty())
							result.Error = "surface shader '" + shaderPath + "' ("
								+ World::MaterialSurfaceCompiler::BackendName(backend) + ") failed: "
								+ FormatSurfaceFailure(compiled, shaderPath);
						continue;
					}

					std::string writeError;
					const fs::path pixelOut = outputDir / World::MaterialLibrary::SurfaceArtifactLogicalPath(
						shaderPath, "PSMain", gl);
					if (!WriteFileBytes(pixelOut, compiled.Artifact.Bytecode, writeError))
					{
						++result.Failed;
						if (result.Error.empty())
							result.Error = writeError;
						continue;
					}
					++result.Artifacts;

					for (const World::SurfaceVertexStage& stage : compiled.Artifact.VertexStages)
					{
						const fs::path vertexOut = outputDir / World::MaterialLibrary::SurfaceArtifactLogicalPath(
							shaderPath, stage.EntryPoint, gl);
						if (!WriteFileBytes(vertexOut, stage.Bytecode, writeError))
						{
							++result.Failed;
							if (result.Error.empty())
								result.Error = writeError;
							break;
						}
						++result.Artifacts;
					}

					const std::string reflectionPath =
						World::MaterialSurfaceCompiler::ReflectionPath(compiled.Artifact);
					std::ifstream reflectionStream(reflectionPath, std::ios::binary);
					if (reflectionPath.empty() || !reflectionStream)
					{
						++result.Failed;
						if (result.Error.empty())
							result.Error = "surface shader '" + shaderPath
								+ "' has no Slang reflection JSON (-reflection-json)";
						continue;
					}
					std::ostringstream reflectionBuffer;
					reflectionBuffer << reflectionStream.rdbuf();
					const std::string reflectionText = reflectionBuffer.str();
					const std::vector<uint8_t> reflectionBytes(reflectionText.begin(), reflectionText.end());
					const fs::path reflectionOut = outputDir /
						World::MaterialLibrary::SurfaceReflectionLogicalPath(shaderPath, gl);
					if (!WriteFileBytes(reflectionOut, reflectionBytes, writeError))
					{
						++result.Failed;
						if (result.Error.empty())
							result.Error = writeError;
						continue;
					}
					++result.Artifacts;
				}
			}
			return result;
		}

		std::string LowercaseExtension(const fs::path& path)
		{
			std::string extension = path.extension().string();
			std::transform(extension.begin(), extension.end(), extension.begin(),
				[](unsigned char character) { return static_cast<char>(std::tolower(character)); });
			return extension;
		}

		//
		struct CookedSourceCopyResult
		{
			size_t Sources = 0;
			size_t Assets = 0;
			size_t Failed = 0;
			std::string Error;
		};

		CookedSourceCopyResult EnsureCookedSourceCopies(const fs::path& contentRoot,
			const fs::path& cookedContentDir)
		{
			CookedSourceCopyResult result;
			std::error_code walkEc;
			for (const fs::directory_entry& entry : fs::recursive_directory_iterator(contentRoot,
				fs::directory_options::skip_permission_denied, walkEc))
			{
				if (walkEc)
					break;
				std::error_code fileEc;
				if (!entry.is_regular_file(fileEc))
					continue;
				const std::string extension = LowercaseExtension(entry.path());
				const bool isSource = World::TextureCompiler::IsTextureSourceExtension(extension);
				const bool isSidecar = extension == ".wtex";
				if (!isSource && !isSidecar)
					continue;
				std::error_code relativeEc;
				const fs::path relative = fs::relative(entry.path(), contentRoot, relativeEc);
				if (relativeEc || relative.empty())
					continue;
				const fs::path target = cookedContentDir / relative;
				std::error_code existsEc;
				if (fs::is_regular_file(target, existsEc))
					continue;
				std::error_code copyEc;
				fs::create_directories(target.parent_path(), copyEc);
				if (!copyEc)
					fs::copy_file(entry.path(), target, fs::copy_options::none, copyEc);
				if (copyEc)
				{
					++result.Failed;
					if (result.Error.empty())
						result.Error = "cannot restore " + target.string() + ": " + copyEc.message();
					continue;
				}
				if (isSource)
					++result.Sources;
				else
					++result.Assets;
			}
			return result;
		}

		//
		struct TextureStripResult
		{
			size_t Sources = 0;
			size_t Artifacts = 0;
			size_t Stripped = 0;
			size_t Orphans = 0;
			size_t Unattributed = 0;
			size_t Failed = 0;
			std::string Error;
		};

		TextureStripResult StripSourceTextures(const fs::path& contentRoot, const fs::path& cookedContentDir)
		{
			TextureStripResult result;
			std::error_code rootEc;
			if (!fs::is_directory(contentRoot, rootEc))
			{
				++result.Failed;
				result.Error = "content root is not a directory: " + contentRoot.string();
				return result;
			}

			const auto removePair = [&result](const fs::path& sourcePath, const fs::path& assetPath) -> size_t
			{
				size_t removed = 0;
				for (const fs::path& target : { sourcePath, assetPath })
				{
					std::error_code removeEc;
					if (fs::remove(target, removeEc))
						++removed;
					else if (removeEc && result.Error.empty())
						result.Error = "cannot remove " + target.string() + ": " + removeEc.message();
				}
				return removed;
			};

			std::error_code walkEc;
			for (const fs::directory_entry& entry : fs::recursive_directory_iterator(contentRoot,
				fs::directory_options::skip_permission_denied, walkEc))
			{
				if (walkEc)
					break;
				std::error_code fileEc;
				if (!entry.is_regular_file(fileEc))
					continue;
				const std::string extension = LowercaseExtension(entry.path());
				const bool isSource = World::TextureCompiler::IsTextureSourceExtension(extension);
				const bool isAsset = (extension == ".wtex");
				if (!isSource && !isAsset)
					continue;
				++result.Sources;

				std::error_code relativeEc;
				const fs::path relative = fs::relative(entry.path(), contentRoot, relativeEc);
				if (relativeEc || relative.empty())
				{
					++result.Failed;
					if (result.Error.empty())
						result.Error = "cannot relativize " + entry.path().string();
					continue;
				}
				const std::string logical = relative.generic_string();
				const fs::path artifactPath = cookedContentDir / relative.parent_path()
					/ (relative.stem().generic_string() + ".wtexc");
				const fs::path legacyArtifactPath = cookedContentDir / (logical + ".wtexc");
				std::error_code existsEc;
				if (!fs::is_regular_file(artifactPath, existsEc)
					&& !fs::is_regular_file(legacyArtifactPath, existsEc))
				{
					++result.Failed;
					if (result.Error.empty())
						result.Error = "texture has no baked artifact: " + logical
							+ " (expected " + artifactPath.string() + ")";
					continue;
				}
				++result.Artifacts;
				if (isAsset)
					result.Stripped += removePair(fs::path(), cookedContentDir / logical);
				else
					result.Stripped += removePair(cookedContentDir / logical, cookedContentDir / World::TextureAssetPathForSource(logical));
			}

			std::error_code bakedWalkEc;
			for (const fs::directory_entry& entry : fs::recursive_directory_iterator(cookedContentDir,
				fs::directory_options::skip_permission_denied, bakedWalkEc))
			{
				if (bakedWalkEc)
					break;
				std::error_code fileEc;
				if (!entry.is_regular_file(fileEc) || entry.path().extension() != ".wtexc")
					continue;
				const fs::path directory = entry.path().parent_path();
				const std::string stem = entry.path().filename().stem().string();
				const fs::path assetPath = directory / (stem + ".wtex");
				size_t removed = 0;
				const auto removeOne = [&removed](const fs::path& target)
				{
					std::error_code removeEc;
					if (fs::remove(target, removeEc))
						++removed;
				};
				for (const char* extension : { ".png", ".jpg", ".jpeg", ".tga", ".bmp" })
					removeOne(directory / (stem + extension));
				removeOne(assetPath);
				result.Stripped += removed;
				result.Orphans += removed;
			}

			const fs::path engineAssetRoot = fs::path(WLD_WORLD_DIR) / "assets";
			std::string unattributedSample;
			std::error_code sweepEc;
			for (const fs::directory_entry& entry : fs::recursive_directory_iterator(cookedContentDir,
				fs::directory_options::skip_permission_denied, sweepEc))
			{
				if (sweepEc)
					break;
				std::error_code fileEc;
				if (!entry.is_regular_file(fileEc))
					continue;
				const std::string extension = LowercaseExtension(entry.path());
				if (extension != ".wtex" && !World::TextureCompiler::IsTextureSourceExtension(extension))
					continue;
				std::error_code relativeEc;
				const fs::path relative = fs::relative(entry.path(), cookedContentDir, relativeEc);
				if (relativeEc || relative.empty())
					continue;
				std::error_code existsEc;
				if (fs::is_regular_file(contentRoot / relative, existsEc)
					|| fs::is_regular_file(engineAssetRoot / relative, existsEc))
					continue;
				++result.Unattributed;
				if (result.Unattributed <= 5)
					unattributedSample += (unattributedSample.empty() ? "" : ", ") + relative.generic_string();
			}
			if (result.Unattributed)
			{
				WLD_CORE_WARN("[tex] {0} file(s) with texture-source extensions are importer outputs, not "
					"content sources (kept): {1}", result.Unattributed, unattributedSample);
			}
			return result;
		}

		class CookCheckScratch
		{
		public:
			CookCheckScratch()
			{
				const fs::path tempRoot = fs::temp_directory_path();
				for (int attempt = 0; attempt < 64; ++attempt)
				{
					const auto tick = std::chrono::steady_clock::now().time_since_epoch().count();
					const fs::path candidate = tempRoot
						/ ("wld-cook-check-" + std::to_string(::GetCurrentProcessId()) + "-"
							+ std::to_string(tick) + "-" + std::to_string(attempt));
					std::error_code createEc;
					if (fs::create_directory(candidate, createEc) && !createEc)
					{
						m_Path = candidate;
						return;
					}
				}
				throw std::runtime_error("cannot create cook check scratch directory under "
					+ tempRoot.string());
			}

			~CookCheckScratch()
			{
				std::error_code removeEc;
				fs::remove_all(m_Path, removeEc);
			}

			CookCheckScratch(const CookCheckScratch&) = delete;
			CookCheckScratch& operator=(const CookCheckScratch&) = delete;

			const fs::path& Path() const { return m_Path; }

		private:
			fs::path m_Path;
		};

		//
		struct LocalizationCopyResult
		{
			std::string Error;
			std::vector<std::string> Languages;
			std::vector<std::string> Skipped;
			size_t Files = 0;
		};

		std::vector<std::string> ScanLocalizationLanguages(const fs::path& layerDirectory)
		{
			std::vector<std::string> languages;
			std::error_code ec;
			if (!fs::is_directory(layerDirectory, ec))
				return languages;
			for (const fs::directory_entry& entry : fs::directory_iterator(layerDirectory,
				fs::directory_options::skip_permission_denied, ec))
			{
				std::error_code entryEc;
				if (entry.is_directory(entryEc))
					languages.push_back(entry.path().filename().string());
			}
			std::sort(languages.begin(), languages.end());
			languages.erase(std::unique(languages.begin(), languages.end()), languages.end());
			return languages;
		}

		size_t CopyLocalizationLanguage(const fs::path& layerDirectory, const std::string& language,
			const fs::path& destination, std::string& error)
		{
			const fs::path source = layerDirectory / language;
			std::error_code ec;
			const bool sourcePresent = fs::is_directory(source, ec);
			size_t copied = 0;
			if (sourcePresent)
			{
				for (const fs::directory_entry& entry : fs::recursive_directory_iterator(source,
					fs::directory_options::skip_permission_denied, ec))
				{
					std::error_code entryEc;
					if (!entry.is_regular_file(entryEc) || entry.path().extension() != ".json")
						continue;
					const fs::path target = destination / entry.path().lexically_relative(source);
					std::error_code directoryEc;
					fs::create_directories(target.parent_path(), directoryEc);
					if (directoryEc)
					{
						error = "cannot create " + target.parent_path().string() + ": " + directoryEc.message();
						return copied;
					}
					std::error_code copyEc;
					fs::copy_file(entry.path(), target, fs::copy_options::overwrite_existing, copyEc);
					if (copyEc)
					{
						error = "cannot copy " + entry.path().string() + ": " + copyEc.message();
						return copied;
					}
					++copied;
				}
				if (ec && error.empty())
					error = "cannot scan " + source.string() + ": " + ec.message();
			}

			const fs::path literal = layerDirectory / "literals" / (language + ".json");
			std::error_code literalEc;
			if (fs::is_regular_file(literal, literalEc))
			{
				const fs::path target = destination.parent_path() / "literals" / (language + ".json");
				std::error_code directoryEc;
				fs::create_directories(target.parent_path(), directoryEc);
				if (directoryEc)
				{
					error = "cannot create " + target.parent_path().string() + ": " + directoryEc.message();
					return copied;
				}
				std::error_code copyEc;
				fs::copy_file(literal, target, fs::copy_options::overwrite_existing, copyEc);
				if (copyEc)
				{
					error = "cannot copy " + literal.string() + ": " + copyEc.message();
					return copied;
				}
				++copied;
			}
			return copied;
		}

		LocalizationCopyResult CopyLocalizationSubset(const CookOptions& options,
			const World::Asset::ProjectManifest& manifest)
		{
			LocalizationCopyResult result;
			const fs::path engineLayer = fs::path(WLD_WORLD_DIR) / "assets" / "localization";
			const fs::path projectLayer = World::Paths::AssetRoot() / "localization";

			std::vector<std::string> languages = options.Languages;
			if (languages.empty() && !manifest.Localization.SupportedLocales.empty())
			{
				const auto addUnique = [&languages](const std::string& locale)
				{
					if (!locale.empty() &&
						std::find(languages.begin(), languages.end(), locale) == languages.end())
					{
						languages.push_back(locale);
					}
				};
				for (const std::string& locale : manifest.Localization.SupportedLocales)
					addUnique(locale);
				addUnique(manifest.Localization.DefaultLocale);
				addUnique(manifest.Localization.FallbackLocale);
			}
			if (languages.empty())
			{
				languages = ScanLocalizationLanguages(engineLayer);
				for (const std::string& language : ScanLocalizationLanguages(projectLayer))
					languages.push_back(language);
				std::sort(languages.begin(), languages.end());
				languages.erase(std::unique(languages.begin(), languages.end()), languages.end());
			}

			for (const std::string& language : languages)
			{
				if (language.empty())
					continue;
				const size_t engineFiles = CopyLocalizationLanguage(engineLayer, language,
					options.PublishDir / "localization" / "engine" / language, result.Error);
				const size_t projectFiles = CopyLocalizationLanguage(projectLayer, language,
					options.PublishDir / "localization" / "project" / language, result.Error);
				if (!result.Error.empty())
					return result;
				if (engineFiles == 0 && projectFiles == 0)
					result.Skipped.push_back(language);
				else
					result.Languages.push_back(language);
				result.Files += engineFiles + projectFiles;
			}
			return result;
		}
	}

	CookResult CookProject(const CookOptions& options)
	{
		CookResult result;
		try
		{
			if (options.CheckOnly)
				WLD_CORE_INFO("Check-only cook: shader bake, package, runtime copy and release manifest are skipped");
			else
				fs::create_directories(options.PublishDir);

			const fs::path projectManifestPath = World::Paths::ProjectFile("project.we.yaml");
			World::Asset::ProjectManifest manifest;
			std::string manifestError;
			if (!World::Asset::ProjectManifest::Load(projectManifestPath, &manifest, &manifestError))
				throw std::runtime_error("Project manifest load failed: " + manifestError);
			if (manifest.Packages.empty())
			{
				const std::string defaultPackage =
					(manifest.Id.empty() ? std::string("content") : manifest.Id) + ".wpak";
				manifest.Packages.push_back(defaultPackage);
				WLD_CORE_INFO("[cook] packages; '{0}'", defaultPackage);
			}

			if (!options.StartSceneOverride.empty())
				manifest.StartScene = options.StartSceneOverride.generic_string();

			fs::path cookedDir = fs::absolute(std::string(WLD_OUTPUT_DIR) + "cooked");
			std::unique_ptr<CookCheckScratch> checkScratch;
			if (options.CheckOnly)
			{
				checkScratch = std::make_unique<CookCheckScratch>();
				cookedDir = checkScratch->Path();
				WLD_CORE_INFO("Check-only cook: artifacts go to scratch directory {0} (removed on exit)",
					cookedDir.string());
			}
			World::Asset::CookPipeline pipeline(World::Asset::DefaultImporters());
			World::Asset::CookSummary summary;
			const std::vector<World::Asset::CookEntryResult> results =
				pipeline.Cook(manifest, projectManifestPath, cookedDir, false, &summary);
			std::string failedList;
			for (const World::Asset::CookEntryResult& entry : results)
				if (entry.Failed)
				{
					WLD_CORE_ERROR("Cook failed: {0}: {1}", entry.Path, entry.Error);
					if (!failedList.empty())
						failedList += "; ";
					failedList += entry.Path + ": " + entry.Error;
				}
			WLD_CORE_INFO("Cooked {0} assets ({1} changed, {2} skipped, {3} failed)",
				summary.Total, summary.Changed, summary.Skipped, summary.Failed);
			if (summary.Failed)
				throw std::runtime_error("Asset cooking failed (" + std::to_string(summary.Failed)
					+ " failed): " + failedList);
			result.AssetsTotal = summary.Total;
			result.AssetsChanged = summary.Changed;
			result.AssetsSkipped = summary.Skipped;

			{
				World::Plugins::PluginPackRequest packRequest;
				packRequest.EnginePluginsRoot = std::filesystem::path(WLD_REPO_ROOT) / "plugins";
				packRequest.ProjectPluginsRoot = World::Paths::ProjectDir() / "plugins";
				std::string buildConfiguration(WLD_BUILD_TYPE);
				while (!buildConfiguration.empty()
					&& (buildConfiguration.back() == '/' || buildConfiguration.back() == '\\'))
					buildConfiguration.pop_back();
				packRequest.DevBinaryRoots = {
					std::filesystem::path(WLD_REPO_ROOT) / WLD_OUTPUT_DIR / "bin"
						/ WLD_BUILD_TYPE / "plugins" / WLD_BUILD_TYPE,
					World::Paths::ProjectDir() / "build" / ("x64-" + buildConfiguration)
						/ "bin" / buildConfiguration / "plugins" / buildConfiguration,
				};
				packRequest.ContentRoot = manifest.ResolveContentRoot(projectManifestPath);
				packRequest.PublishDir = options.PublishDir;
				packRequest.CopyLibraries = !options.CheckOnly;
				packRequest.Enabled = manifest.Plugins.Enabled;
				packRequest.TolerateMissing = manifest.Plugins.TolerateMissing;

				const World::Plugins::PluginPackResult plugins =
					World::Plugins::PackagePlugins(packRequest);
				result.PluginsShipped = plugins.Shipped.size();
				result.PluginsSkipped = plugins.Skipped.size();
				result.PluginMissingReferences = plugins.MissingReferences;
				result.PluginDiagnostics = plugins.Diagnostics;
				if (!plugins.Ok)
					throw std::runtime_error("Plugin packaging failed: " + plugins.Error);
				manifest.Plugins.Shipped = plugins.Shipped;
			}

			if (options.CheckOnly)
			{
				result.Ok = true;
				return result;
			}

			const fs::path engineShaderDir = fs::absolute(std::string(WLD_WORLD_DIR) + "assets/shaders");
			const fs::path cookedContentDir = cookedDir / "cooked";
			const World::ShaderCompiler::BakeResult baked =
				World::ShaderCompiler::BakeDirectory(engineShaderDir, cookedContentDir);
			WLD_CORE_INFO("Baked {0} shaders ({1} artifacts, {2} failed)",
				baked.Shaders, baked.Artifacts, baked.Failed);
			if (baked.Failed)
				throw std::runtime_error("Shader baking failed: " + baked.Error);

			const World::ShaderCompiler::BakeResult distribution =
				World::ShaderCompiler::BakeDistributionTargets(engineShaderDir, cookedContentDir);
			WLD_CORE_INFO("Baked distribution shader targets: {0} shaders, {1} SPIR-V artifacts, "
				"{2} failed", distribution.Shaders, distribution.Artifacts, distribution.Failed);
			if (distribution.Failed)
				throw std::runtime_error("Distribution shader baking failed: " + distribution.Error);

			const fs::path surfaceContentRoot = manifest.ResolveContentRoot(projectManifestPath);
			const SurfaceBakeResult surfaces = BakeSurfaceMaterials(surfaceContentRoot, cookedContentDir);
			WLD_CORE_INFO("Baked surface materials: {0} shaders, {1} artifacts ({2} failed, "
				"{3} material functions skipped)",
				surfaces.Shaders, surfaces.Artifacts, surfaces.Failed, surfaces.Libraries);
			if (surfaces.Failed)
				throw std::runtime_error("Surface material baking failed: " + surfaces.Error);

			result.DistributionArtifacts = distribution.Artifacts;
			result.SurfaceShaders = surfaces.Shaders;
			result.SurfaceArtifacts = surfaces.Artifacts;
			result.ShaderArtifacts = baked.Artifacts + distribution.Artifacts + surfaces.Artifacts;

			const fs::path textureCacheDir = fs::absolute(std::string(WLD_OUTPUT_DIR) + "texture-cache");
			const World::TextureBakeStats textures = World::TextureCompiler::BakeDirectory(
				surfaceContentRoot, cookedContentDir, textureCacheDir, World::TextureBakeOptions {});
			WLD_CORE_INFO("[tex] baked={0} uptodate={1} skipped={2} failed={3}",
				textures.Baked, textures.UpToDate, textures.Skipped, textures.Failed);
			for (const std::string& textureError : textures.Errors)
				WLD_CORE_ERROR("[tex] {0}", textureError);
			if (textures.Failed)
				throw std::runtime_error("Texture baking failed (" + std::to_string(textures.Failed)
					+ " failed): "
					+ (textures.Errors.empty() ? std::string("unknown error") : textures.Errors.front()));
			result.TextureBaked = textures.Baked;
			result.TextureUpToDate = textures.UpToDate;
			result.TextureSkipped = textures.Skipped;

			const CookedSourceCopyResult restored =
				EnsureCookedSourceCopies(surfaceContentRoot, cookedContentDir);
			WLD_CORE_INFO("[tex] restored source copies: sources={0} assets={1} failed={2}",
				restored.Sources, restored.Assets, restored.Failed);
			if (restored.Failed)
				throw std::runtime_error("Restoring cooked source copies failed: " + restored.Error);
			result.RestoredSourceCopies = restored.Sources + restored.Assets;

			if (options.StripSourceTextures)
			{
				const TextureStripResult stripped = StripSourceTextures(surfaceContentRoot, cookedContentDir);
				WLD_CORE_INFO("[tex] strip-source-textures: sources={0} artifacts={1} removed={2} "
					"(orphans={3}) unattributed={4} failed={5}",
					stripped.Sources, stripped.Artifacts, stripped.Stripped, stripped.Orphans,
					stripped.Unattributed, stripped.Failed);
				if (!stripped.Error.empty())
					WLD_CORE_ERROR("[tex] {0}", stripped.Error);
				if (stripped.Failed)
					throw std::runtime_error("Source texture stripping failed ("
						+ std::to_string(stripped.Failed) + " failed): " + stripped.Error);
				result.StrippedSourceTextures = stripped.Stripped;
			}

			{
				const fs::path levelContentRoot = manifest.ResolveContentRoot(projectManifestPath);
				for (const World::Level::LevelInfo& level : World::Level::LevelCatalog::Discover(levelContentRoot))
				{
					World::Level::LevelPackage levelPackage;
					std::string levelError;
					if (!levelPackage.Load(level.EntryPath, &levelError))
						throw std::runtime_error("Level '" + level.Id + "' rejected: " + levelError);

					World::Level::CookSettings cookSettings;
					cookSettings.GridCellSize = levelPackage.GetGridCellSize();
					const World::Level::CookResult cooked = World::Level::LevelCooker::CookPackage(
						levelPackage, cookedContentDir / "levels" / level.Id / "cooked", cookSettings);
					if (!cooked.Success)
						throw std::runtime_error("Level '" + level.Id + "' cooking failed: "
							+ cooked.ErrorMessage);

					result.LevelChunksCooked += cooked.ChunksCooked;
					result.LevelEntitiesCooked += cooked.TotalEntitiesCooked;
					WLD_CORE_INFO("[level] cooked '{0}': {1} chunk(s), {2} entities",
						level.Id, cooked.ChunksCooked, cooked.TotalEntitiesCooked);
				}
			}

						{
				size_t engineFilesCopied = 0;
				StageEngineContent(cookedContentDir, textureCacheDir, engineFilesCopied, options.StripSourceTextures);
				WLD_CORE_INFO("[cook] staged {0} built-in engine content file(s) under engine/", engineFilesCopied);
			}

			const fs::path outPakFile = options.PublishDir / manifest.Packages[0];
			fs::create_directories(outPakFile.parent_path());
			std::error_code pakEc;
			if (!World::Vfs::PackageProvider::BuildFromDirectory(cookedDir / "cooked", outPakFile, pakEc))
				throw std::runtime_error("Package build failed: " +
					(pakEc ? pakEc.message() : outPakFile.string()));

			const fs::path srcRuntimeOutputDir = fs::absolute(std::string(WLD_OUTPUT_DIR) + "Runtime/" + WLD_BUILD_TYPE);
			const fs::path srcRuntimeExe = srcRuntimeOutputDir / "Runtime.exe";
			if (!fs::is_regular_file(srcRuntimeExe))
				throw std::runtime_error("Runtime.exe could not be located: " + srcRuntimeExe.string());
			fs::copy_file(srcRuntimeExe, options.PublishDir / "Runtime.exe", fs::copy_options::overwrite_existing);
			WLD_CORE_INFO("Copied Runtime executable from: {0}", srcRuntimeExe.string());

			const fs::path srcRuntimeDll = srcRuntimeOutputDir / "WorldRuntime.dll";
			if (!fs::is_regular_file(srcRuntimeDll))
				throw std::runtime_error("WorldRuntime.dll could not be located: " + srcRuntimeDll.string());
			fs::copy_file(srcRuntimeDll, options.PublishDir / "WorldRuntime.dll", fs::copy_options::overwrite_existing);
			WLD_CORE_INFO("Copied WorldRuntime.dll from: {0}", srcRuntimeDll.string());

			fs::path srcGameDll;
			{
				std::string buildType(WLD_BUILD_TYPE);
				while (!buildType.empty() && (buildType.back() == '/' || buildType.back() == '\\'))
					buildType.pop_back();
				const fs::path projectRoot = World::Paths::ProjectDir();
				if (!projectRoot.empty() && !buildType.empty())
				{
					const fs::path projectGameDll = projectRoot / "build" / ("x64-" + buildType)
						/ "bin" / buildType / "Game" / buildType / "Game.dll";
					if (fs::is_regular_file(projectGameDll))
					{
						srcGameDll = projectGameDll;
						WLD_CORE_INFO("[cook] Game.dll source: project build {0}", projectGameDll.string());
					}
					else
					{
						WLD_CORE_INFO("[cook] no project Game.dll at {0}; falling back to the engine build",
							projectGameDll.string());
					}
				}
			}
			if (srcGameDll.empty())
			{
				srcGameDll = fs::absolute(std::string(WLD_OUTPUT_DIR) +
					"bin/" + WLD_BUILD_TYPE + "/Game/" + WLD_BUILD_TYPE + "/Game.dll");
				WLD_CORE_INFO("[cook] Game.dll source: engine build {0}", srcGameDll.string());
			}
			if (!fs::is_regular_file(srcGameDll))
				throw std::runtime_error("Game.dll could not be located: " + srcGameDll.string());
			fs::create_directories(options.PublishDir / "bin");
			fs::copy_file(srcGameDll, options.PublishDir / "bin" / "Game.dll",
				fs::copy_options::overwrite_existing);
			WLD_CORE_INFO("Copied Game.dll into bin/ from {0}", srcGameDll.string());

			const LocalizationCopyResult localization = CopyLocalizationSubset(options, manifest);
			if (!localization.Error.empty())
				throw std::runtime_error("Localization copy failed: " + localization.Error);
			for (const std::string& language : localization.Skipped)
				WLD_CORE_WARN("Localization subset skipped: language {0} has no content in engine or project", language);
			{
				std::string languagesText;
				for (const std::string& language : localization.Languages)
				{
					if (!languagesText.empty())
						languagesText += ", ";
					languagesText += language;
				}
				WLD_CORE_INFO("Copied localization: {0} languages ({1}), {2} files",
					localization.Languages.size(), languagesText, localization.Files);
			}
			result.LocalizationLanguages = localization.Languages.size();
			result.LocalizationFiles = localization.Files;

			std::string saveError;
			if (!World::Asset::ProjectManifest::Save(options.PublishDir / "project.we.yaml", manifest, &saveError))
				throw std::runtime_error("Project manifest save failed: " + saveError);

			WLD_CORE_INFO("Game Cooked Successfully to {0}", options.PublishDir.string());
			result.Ok = true;
		}
		catch (const std::exception& error)
		{
			result.Error = error.what();
			WLD_CORE_ERROR("Game cooking failed: {0}", result.Error);
		}
		catch (...)
		{
			result.Error = "Unknown background cooking error.";
			WLD_CORE_ERROR("{0}", result.Error);
		}
		return result;
	}
}
