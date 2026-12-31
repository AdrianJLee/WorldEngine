#include "wldpch.h"
#include "Core/EditorCooker.h"

#include "World/Asset/BuiltinImporters.h"
#include "World/Asset/CookPipeline.h"
#include "World/Asset/MaterialDependencies.h"
#include "World/Level/Authoring/LevelCatalog.h"
#include "World/Level/Authoring/LevelPackage.h"
#include "World/Level/Cooking/LevelCooker.h"
#include "World/Asset/ProjectManifest.h"
#include "World/Asset/ScriptArtifact.h"
#include "World/Core/Sha256.h"
#include "World/Core/Vfs/PackageProvider.h"
#include "World/Core/Vfs/Crc32.h"
#include "World/WUI/WuiJson.h"
#include "World/Script/Runtime/ScriptComponentRegistry.h"
#include "World/UI/UiDependencies.h"
#include "World/UI/UiResources.h"
#include "World/UI/UiThemePackages.h"
#include "World/Plugins/PluginPackaging.h"
#include "World/Renderer/MaterialLibrary.h"
#include "World/Renderer/MaterialSurface.h"
#include "World/Renderer/ShaderUtils.h"
#include "World/Renderer/Texture/TextureCompiler.h"
#include "World/Utils/Paths.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <deque>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <tuple>
#include <vector>

namespace World::Editor
{
	namespace fs = std::filesystem;

	namespace
	{
		//   <…>.VSMain|VSMainInstanced|VSMainSkinned|PSMain|PSShadow.spv | .gl.spv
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
					const fs::path shadowOut = outputDir / World::MaterialLibrary::SurfaceArtifactLogicalPath(
						shaderPath, World::kSurfaceShadowEntryPoint, gl);
					if (!WriteFileBytes(pixelOut, compiled.Artifact.Bytecode, writeError)
						|| !WriteFileBytes(shadowOut, compiled.Artifact.ShadowBytecode, writeError))
					{
						++result.Failed;
						if (result.Error.empty())
							result.Error = writeError;
						continue;
					}
					result.Artifacts += 2;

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
			explicit CookCheckScratch(const fs::path& tempRoot = fs::temp_directory_path())
			{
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
				if (!m_Keep) fs::remove_all(m_Path, removeEc);
			}

			CookCheckScratch(const CookCheckScratch&) = delete;
			CookCheckScratch& operator=(const CookCheckScratch&) = delete;

			const fs::path& Path() const { return m_Path; }
			void Keep() { m_Keep = true; }

		private:
			fs::path m_Path;
			bool m_Keep = false;
		};

		void WriteReleaseText(const fs::path& path, const std::string& text)
		{
			fs::create_directories(path.parent_path());
			std::ofstream output(path, std::ios::binary | std::ios::trunc);
			output.write(text.data(), static_cast<std::streamsize>(text.size()));
			output.close();
			if (!output) throw std::runtime_error("Cannot write release file: " + path.u8string());
		}

		std::string ReleaseText(const fs::path& file)
		{
			std::ifstream in(file, std::ios::binary);
			if (!in) throw std::runtime_error("Missing release input: " + file.u8string());
			std::string text((std::istreambuf_iterator<char>(in)), {});
			if (in.bad()) throw std::runtime_error("Cannot read release input: " + file.u8string());
			return text;
		}

		std::string LowerAscii(std::string text)
		{
			for (auto& c : text) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
			return text;
		}

		bool IsAuthoringScratch(const fs::path& relative)
		{
			for (const auto& part : relative)
			{
				const auto name = LowerAscii(part.u8string());
				if (name.find(".wui.") != std::string::npos || name.find(".lua.") != std::string::npos ||
					name.find(".luau.") != std::string::npos) return true;
			}
			return false;
		}

		bool SameOrBelow(const fs::path& candidate, const fs::path& root)
		{
			auto it = candidate.begin();
			for (const auto& part : root)
			{
				if (it == candidate.end() ||
					::CompareStringOrdinal(it->c_str(), -1, part.c_str(), -1, TRUE) != CSTR_EQUAL) return false;
				++it;
			}
			return true;
		}

		bool Redirected(const fs::path& file)
		{
			const auto flags = ::GetFileAttributesW(file.c_str());
			return flags == INVALID_FILE_ATTRIBUTES || (flags & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
		}

		fs::path ValidateDestination(const fs::path& requested, const fs::path& manifest, const fs::path& content,
			const fs::path& cache)
		{
			if (requested.empty()) throw std::runtime_error("Empty publish directory");
			const auto absolute = fs::absolute(requested).lexically_normal();
			auto target = fs::weakly_canonical(absolute);
			while (!target.has_filename() && target != target.root_path()) target = target.parent_path();
			const auto project = fs::canonical(manifest).parent_path();
			const auto assets = fs::canonical(content);
			const auto staging = fs::weakly_canonical(fs::absolute(cache));
			const auto overlaps = [&](const fs::path& other) {
				return SameOrBelow(target, other) || SameOrBelow(other, target);
			};
			// A project's build/publish directory is a valid destination, but
			// never the project itself, an ancestor, or part of its content tree.
			if (target == target.root_path() || SameOrBelow(project, target) || overlaps(assets) || overlaps(staging) ||
				(SameOrBelow(absolute, project) && !SameOrBelow(target, project)) ||
				(fs::exists(absolute) && (Redirected(absolute) || !fs::is_directory(absolute))) ||
				(SameOrBelow(target, project) && !SameOrBelow(target, project / "build") &&
					!SameOrBelow(target, project / "publish")))
				throw std::runtime_error("Unsafe publish directory: " + requested.u8string());
			return target;
		}

		// File names in a previous marker never direct a copy, move or delete.
		// Recompute the inventory from actual entries before replacing a release.
		std::string ReleaseInventory(const fs::path& root)
		{
			std::map<std::string, std::string> rows;
			for (const auto& entry : fs::recursive_directory_iterator(root))
			{
				const auto path = entry.path();
				if (Redirected(path)) throw std::runtime_error("Linked release entry: " + path.u8string());
				const auto name = path.lexically_relative(root).generic_u8string();
				if (entry.is_directory())
				{
					rows[name] = "dir";
					continue;
				}
				if (!entry.is_regular_file() || fs::hard_link_count(path) != 1)
					throw std::runtime_error("Unmanaged release entry: " + path.u8string());
				if (name == "runtime.files") continue;
				std::ifstream input(path, std::ios::binary);
				std::array<char, 65536> block;
				Vfs::Crc32 crc;
				while (input)
				{
					input.read(block.data(), block.size());
					crc.Update(block.data(), static_cast<size_t>(input.gcount()));
				}
				if (!input.eof()) throw std::runtime_error("Cannot verify release entry: " + path.u8string());
				rows[name] = std::to_string(entry.file_size()) + "\t" + std::to_string(crc.Final());
			}
			std::string result = "WorldRelease/1\n";
			for (const auto& [name, value] : rows) result += value + "\t" + name + "\n";
			return result;
		}

		struct PriorRelease
		{
			bool Exists = false;
			bool Legacy = false;
			std::string Inventory;
		};

		PriorRelease InspectDestination(const fs::path& root)
		{
			if (!fs::exists(root)) return {};
			if (Redirected(root) || !fs::is_directory(root))
				throw std::runtime_error("Not a dedicated publish directory: " + root.u8string());
			if (fs::is_empty(root)) return { true, false, {} };
			const auto marker = root / "runtime.package";
			Asset::ProjectManifest manifest;
			std::string error;
			if (!fs::is_regular_file(marker) || Redirected(marker) || !fs::is_regular_file(root / "project.we.yaml") ||
				Redirected(root / "project.we.yaml") || !Asset::ProjectManifest::Load(root / "project.we.yaml", &manifest, &error) ||
				manifest.ContentRoot != "assets" || manifest.Packages.size() != 1 ||
				!fs::is_regular_file(root / "Runtime.exe") || !fs::is_regular_file(root / "WorldRuntime.dll") ||
				!fs::is_regular_file(root / "bin/Game.dll") || !fs::is_regular_file(root / manifest.Packages.front()))
				throw std::runtime_error("Unmanaged publish directory: " + root.u8string());
			std::istringstream managed(ReleaseText(marker));
			std::string version;
			if (!std::getline(managed, version) || version != "WorldRuntime/1")
				throw std::runtime_error("Unknown runtime package marker: " + root.u8string());
			const auto inventory = ReleaseInventory(root);
			if (fs::is_regular_file(root / "runtime.files"))
			{
				if (inventory != ReleaseText(root / "runtime.files"))
					throw std::runtime_error("Modified or unmanaged files in publish directory: " + root.u8string());
				return { true, false, inventory };
			}
			// Previous releases listed only boot files. Permit a one-time migration
			// of their known layout, retaining the original beside the new release.
			std::set<std::string> known { "runtime.package", "Runtime.exe", "WorldRuntime.dll", "bin/Game.dll",
				"project.we.yaml", manifest.Packages.front() };
			for (std::string line; std::getline(managed, line);) known.insert("assets/" + line);
			for (const auto& entry : fs::recursive_directory_iterator(root))
			{
				if (!entry.is_regular_file()) continue;
				const auto name = entry.path().lexically_relative(root).generic_u8string();
				if (known.count(name) || (name.rfind("bin/plugins/", 0) == 0 && entry.path().extension() == ".dll") ||
					((name.rfind("localization/engine/", 0) == 0 || name.rfind("localization/project/", 0) == 0) &&
						entry.path().extension() == ".json")) continue;
				throw std::runtime_error("Unmanaged legacy release file: " + name);
			}
			return { true, true, inventory };
		}

		void InstallRelease(CookCheckScratch& transaction, const fs::path& output, const PriorRelease& prior)
		{
			const auto next = transaction.Path() / "next";
			const auto backup = transaction.Path() / "previous";
			WriteReleaseText(next / "runtime.files", ReleaseInventory(next));
			if (prior.Exists) fs::rename(output, backup);
			try
			{
				if (prior.Exists)
				{
					const auto moved = InspectDestination(backup);
					if (prior.Legacy != moved.Legacy || prior.Inventory != moved.Inventory)
						throw std::runtime_error("Publish directory changed during cook");
				}
				fs::rename(next, output);
			}
			catch (...)
			{
				if (prior.Exists)
				{
					std::error_code ec;
					fs::rename(backup, output, ec);
					if (ec)
					{
						transaction.Keep();
						throw std::runtime_error("Could not restore the previous release. Original retained at " + backup.u8string());
					}
				}
				throw;
			}
			if (prior.Legacy)
			{
				transaction.Keep();
				WLD_CORE_WARN("[cook] retained pre-inventory release at {0}", backup.u8string());
			}
		}

		// Build all non-importer products (shaders, textures, levels and engine
		// content) in a fresh directory seeded only with this run's exact outputs.
		void SeedCookedContent(const fs::path& cache, const fs::path& current)
		{
			const auto db = Wui::JsonValue::Parse(ReleaseText(cache / "cook.db.json"), nullptr);
			const auto* entries = db ? db->Find("entries") : nullptr;
			if (!entries || entries->type != Wui::JsonValue::Type::Array)
				throw std::runtime_error("Missing current cook output list");
			fs::create_directories(current);
			const auto base = fs::canonical(cache) / "cooked";
			std::set<std::string> copied;
			for (const auto& entry : entries->Array)
			{
				const auto* outputs = entry.Find("outputs");
				if (!outputs || outputs->Array.empty()) throw std::runtime_error("Incomplete cook output list");
				for (const auto& item : outputs->Array)
				{
					const auto name = item.AsString("");
					Vfs::Path normalized;
					std::error_code ec;
					if (!Vfs::Normalize(name, normalized, ec) || normalized != name || name.find_first_of(":\r\n") != std::string::npos)
						throw std::runtime_error("Invalid cached output path");
					const auto relative = fs::u8path(name);
					if (IsAuthoringScratch(relative) || !copied.insert(name).second) continue;
					const auto input = base / relative;
					if (fs::canonical(input) != input || Redirected(input) || fs::hard_link_count(input) != 1)
						throw std::runtime_error("Redirected cook output: " + name);
					fs::create_directories((current / relative).parent_path());
					fs::copy_file(input, current / relative);
				}
			}
		}

		bool SameDeclaration(const ScriptComponentDecl& a, const ScriptComponentDecl& b)
		{
			if (std::tie(a.Name, a.QualifiedName, a.LogicalPath, a.CategoryPath, a.Doc, a.UsedBytes) !=
				std::tie(b.Name, b.QualifiedName, b.LogicalPath, b.CategoryPath, b.Doc, b.UsedBytes) ||
				a.Fields.size() != b.Fields.size()) return false;
			const auto metadata = [](const Schema::FieldMetadata& m) {
				return std::tie(m.DisplayName, m.Group, m.Min, m.Max, m.ReadOnly, m.Transient,
					m.Doc, m.Color, m.AssetType, m.Choices, m.Unit, m.Step);
			};
			for (size_t i = 0; i < a.Fields.size(); ++i)
			{
				const auto& left = a.Fields[i];
				const auto& right = b.Fields[i];
				if (std::tie(left.Name, left.Kind, left.IsEntityRef, left.Offset, left.ByteSize, left.Default) !=
					std::tie(right.Name, right.Kind, right.IsEntityRef, right.Offset, right.ByteSize, right.Default) ||
					metadata(left.Meta) != metadata(right.Meta)) return false;
			}
			return true;
		}

		void StageComponentDeclaration(const fs::path& source, const fs::path& archive, const std::string& logical)
		{
			const auto original = ReleaseText(source);
			ScriptComponentDecl before, after;
			std::vector<std::string> diagnostics;
			if (!ScriptComponentRegistry::ParseComponentDeclaration(original, logical, &before, &diagnostics))
				throw std::runtime_error(diagnostics.empty() ? "Invalid component: " + logical : diagnostics.front());
			// Match the registry's UTF-8 BOM, trimming, optional horizontal
			// whitespace after --- and case-insensitive directive tokens.
			std::istringstream input(original.compare(0, 3, "\xef\xbb\xbf") == 0 ? original.substr(3) : original);
			std::string metadata;
			for (std::string line; std::getline(input, line);)
			{
				std::string_view text(line);
				while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front()))) text.remove_prefix(1);
				while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back()))) text.remove_suffix(1);
				if (text.substr(0, 3) != "---") continue;
				text.remove_prefix(3);
				while (!text.empty() && (text.front() == ' ' || text.front() == '\t')) text.remove_prefix(1);
				size_t end = 0;
				while (end < text.size() && !std::isspace(static_cast<unsigned char>(text[end]))) ++end;
				const auto token = LowerAscii(std::string(text.substr(0, end)));
				if (token == "@component" || token == "@field")
					metadata += "---" + token + std::string(text.substr(end)) + "\n";
			}
			if (!ScriptComponentRegistry::ParseComponentDeclaration(metadata, logical, &after, &diagnostics) ||
				!SameDeclaration(before, after))
				throw std::runtime_error("Published component metadata differs from the source: " + logical);
			WriteReleaseText(archive / "metadata" / fs::u8path(logical), metadata);
		}

		// Walk the release view after filtering so a missing artifact cannot be
		// satisfied by a stale cache entry or a loose development file.
		void CollectPublishedMaterials(const fs::path& archive, const std::set<std::string>& inventory,
			bool stripTextures, std::set<std::string>& required)
		{
			std::deque<std::string> pending;
			for (const auto& path : inventory)
			{
				const auto ext = LowercaseExtension(fs::u8path(path));
				if (ext == ".wlevel" || ext == ".entity" || ext == ".wmodel" || ext == ".wprefab"
					|| ext == ".wmat" || ext == ".slang") pending.push_back(path);
			}
			std::set<std::string> visited;
			while (!pending.empty())
			{
				const auto path = std::move(pending.front());
				pending.pop_front();
				if (!visited.insert(path).second) continue;
				const auto relative = fs::u8path(path);
				const auto ext = LowercaseExtension(relative);
				const auto file = archive / relative;
				if (ext == ".wtex" || ext == ".wtexc" || TextureCompiler::IsTextureSourceExtension(ext))
				{
					auto baked = fs::path(relative).replace_extension(".wtexc").generic_u8string();
					if (!fs::is_regular_file(archive / fs::u8path(baked))) baked = path + ".wtexc";
					if (!fs::is_regular_file(archive / fs::u8path(baked)))
						throw std::runtime_error("Material texture has no runtime artifact: " + path);
					required.insert(baked);
					if (stripTextures && ext != ".wtexc" && fs::is_regular_file(file))
						throw std::runtime_error("Source texture survived stripping: " + path);
					if (!stripTextures && fs::is_regular_file(file)) required.insert(path);
					continue;
				}
				if (!fs::is_regular_file(file)) throw std::runtime_error("Missing packaged material dependency: " + path);
				required.insert(path);
				if (ext == ".slang" && !IsMaterialLibraryShader(relative))
				{
					for (const bool gl : {false, true})
					{
						for (const auto* entry : {"VSMain", "VSMainInstanced", "VSMainSkinned", "PSMain", kSurfaceShadowEntryPoint})
							required.insert(MaterialLibrary::SurfaceArtifactLogicalPath(path, entry, gl));
						required.insert(MaterialLibrary::SurfaceReflectionLogicalPath(path, gl));
					}
				}
				std::vector<std::string> refs;
				std::string error;
				if (!ReadMaterialDependencies(file, refs, error)) throw std::runtime_error(path + ": " + error);
				for (auto& ref : refs)
				{
					if (ext == ".wmodel" && path.rfind("engine/", 0) == 0 && ref.rfind("engine/", 0) != 0 &&
						fs::is_regular_file(archive / "engine" / fs::u8path(ref))) ref = "engine/" + ref;
					pending.push_back(std::move(ref));
				}
			}
			WLD_CORE_INFO("[cook] verified staging for {0} material and scene inputs", visited.size());
		}

		// Build a fresh archive view without changing the incremental cache. Hard
		// links keep large cooked assets on the same volume and avoid a second bake.
		std::set<std::string> StageRuntimeArchive(const fs::path& source, const fs::path& cooked, const fs::path& archive,
			const std::vector<Asset::CookEntryResult>& results, const std::string& projectEntry, bool stripTextures)
		{
			std::set<std::string> current, scripts;
			for (const auto& result : results)
			{
				const auto relative = fs::u8path(result.Path);
				if (relative.empty() || relative.has_root_path() || *relative.begin() == "..")
					throw std::runtime_error("Invalid asset path: " + result.Path);
				const auto logical = relative.generic_u8string();
				if (IsAuthoringScratch(relative) || logical.rfind("metadata/scripts/components/", 0) == 0 ||
					logical.rfind("scripts/intermediate/", 0) == 0 || logical.rfind("scripts/templates/", 0) == 0)
					continue;
				current.insert(logical);
			}
			UI::UiDeployment deployment;
			std::string diagnostic;
			if (!UI::CollectUiDependencies(source, current, projectEntry, deployment, diagnostic) ||
				!UI::StageUiLayouts(source, cooked, archive, deployment, stripTextures, diagnostic))
				throw std::runtime_error("UI publication: " + diagnostic);
			// Only this publisher bakes textures. A shared source can have the
			// same stem as a UI-only image that was excluded by the role filter.
			std::set<std::string> sharedArtifacts;
			for (const auto& path : deployment.Shared)
			{
				auto relative = fs::u8path(path);
				const auto ext = LowercaseExtension(relative);
				if (ext != ".wtex" && !TextureCompiler::IsTextureSourceExtension(ext)) continue;
				sharedArtifacts.insert(relative.replace_extension(".wtexc").generic_u8string());
				sharedArtifacts.insert(path + ".wtexc");
			}
			for (const auto& path : sharedArtifacts)
			{
				deployment.Excluded.erase(path);
				deployment.Shared.insert(path);
			}
			const auto& themeResources = deployment.Resources;
			for (const auto& entry : fs::recursive_directory_iterator(cooked))
			{
				if (entry.is_symlink()) throw std::runtime_error("Unexpected link in cooked assets: " + entry.path().u8string());
				if (!entry.is_regular_file()) continue;
				const auto relative = entry.path().lexically_relative(cooked);
				const auto path = relative.generic_u8string();
				const auto ext = LowercaseExtension(relative);
				if (deployment.Layouts.count(path) || deployment.Excluded.count(path) ||
					path.rfind("shaders/ui_fx_", 0) == 0) continue;
				if (UI::IsManagedUiThemeAsset(path) && !themeResources.count(path) && !deployment.Shared.count(path)) continue;
				if (IsAuthoringScratch(relative) || path == "scripts/runtime.index" || path == "ui/.wui-default" ||
					path.rfind("metadata/scripts/components/", 0) == 0 || path.rfind("scripts/intermediate/", 0) == 0 ||
					path.rfind("scripts/templates/", 0) == 0 || ext == ".bak" || ext == ".tmp" || ext == ".orig" ||
					ext == ".cpp" || ext == ".h" || ext == ".hpp" || ext == ".c" ||
					(stripTextures && ext == ".wtex"))
					continue;
				const bool lua = ext == ".luau" || ext == ".lua";
				if ((lua || ext == ".wui" || ext == ".entity" || ext == ".wlevel" || ext == ".weinput") &&
					!current.count(path)) continue;
				if (lua)
				{
					// Only .ui.luau is declarative. scripts/ui/**/*.luau stays
					// a WSL1 module; only scripts/systems/ auto-registers.
					const auto bytes = ReleaseText(entry.path());
					const auto lower = LowerAscii(path);
					if (lower.size() >= 8 && lower.compare(lower.size() - 8, 8, ".ui.luau") == 0)
					{
						if (bytes.rfind("# WLD-UI-COOKED-1\n", 0) != 0)
							throw std::runtime_error("Uncompiled UI layout: " + path);
					}
					else
					{
						std::vector<uint8_t> payload;
						std::string error;
						if (!Asset::ScriptArtifact::Unpack(path, reinterpret_cast<const uint8_t*>(bytes.data()),
							bytes.size(), payload, &error))
							throw std::runtime_error("Invalid runtime script: " + error);
						if (path.rfind("scripts/", 0) == 0) scripts.insert(path);
						if (path.rfind("scripts/components/", 0) == 0)
							StageComponentDeclaration(source / relative, archive, path);
					}
				}
				const auto target = archive / relative;
				fs::create_directories(target.parent_path());
				std::error_code ec;
				fs::create_hard_link(entry.path(), target, ec);
				if (ec) fs::copy_file(entry.path(), target);
			}
			std::set<std::string> required = deployment.Layouts;
			required.insert(deployment.Modules.begin(), deployment.Modules.end());
			required.insert(deployment.Programs.begin(), deployment.Programs.end());
			for (const auto& path : themeResources)
			{
				const auto relative = fs::u8path(path);
				const auto ext = LowercaseExtension(relative);
				if ((stripTextures && ext == ".wtex") || World::TextureCompiler::IsTextureSourceExtension(ext)) continue;
				if (!fs::is_regular_file(archive / relative))
					throw std::runtime_error("Missing published UI dependency: " + path);
				required.insert(path);
			}
			for (const auto& module : deployment.Modules)
				if (!scripts.count(module)) throw std::runtime_error("Missing published UI module: " + module);
			std::string index;
			for (const auto& path : scripts) index += path + "\n";
			WriteReleaseText(archive / "scripts/runtime.index", index);
			UI::StageUiResources(archive, false);
			CollectPublishedMaterials(archive, current, stripTextures, required);
			for (const auto& entry : fs::recursive_directory_iterator(archive))
				if (entry.is_regular_file() && (entry.path().extension() == ".wchunk" ||
					(entry.path().filename() == "index.yaml" && entry.path().parent_path().filename() == "cooked")))
					required.insert(entry.path().lexically_relative(archive).generic_u8string());
			WLD_CORE_INFO("[cook] staged {0} runtime scripts in scripts/runtime.index", scripts.size());
			return required;
		}

		void VerifyPublishedDependencies(const fs::path& package, const fs::path& staging, const std::set<std::string>& required)
		{
			std::error_code ec;
			const auto archive = Vfs::PackageProvider::Open(package, ec);
			if (!archive) throw std::runtime_error("Cannot reopen release package: " + ec.message());
			for (const auto& logical : required)
			{
				std::vector<uint8_t> bytes;
				if (!archive->Open(logical, bytes, ec))
					throw std::runtime_error("Cannot read or verify CRC of release dependency: " + logical);
				const auto expected = ReleaseText(staging / fs::u8path(logical));
				if (expected.size() != bytes.size() || !std::equal(bytes.begin(), bytes.end(),
					reinterpret_cast<const uint8_t*>(expected.data())))
					throw std::runtime_error("Changed dependency in release package: " + logical);
				const auto ext = LowercaseExtension(fs::u8path(logical));
				if (ext == ".wtexc")
				{
					TextureArtifactHeader header;
					std::string error;
					if (!ParseTextureArtifact(bytes, header, error))
						throw std::runtime_error("Invalid packaged texture " + logical + ": " + error);
				}
				if (logical.rfind("shaders/surface/", 0) == 0)
				{
					if (ext == ".spv" && (bytes.size() < 20 || bytes.size() % 4 || bytes[0] != 3 ||
						bytes[1] != 2 || bytes[2] != 35 || bytes[3] != 7))
						throw std::runtime_error("Invalid surface SPIR-V: " + logical);
					if (ext == ".json" && !Wui::JsonValue::Parse(expected, nullptr))
						throw std::runtime_error("Invalid surface reflection: " + logical);
				}
			}
			WLD_CORE_INFO("[cook] release package CRC and byte checks passed for {0} dependencies", required.size());
		}

		// Native readers enumerate scenes and entity files and open the input map
		// directly. Give them only those files. All UI and scripts stay in VFS.
		void PublishBootFiles(const fs::path& source, const fs::path& output,
			const Asset::ProjectManifest& manifest, const std::vector<Level::LevelInfo>& levels)
		{
			const auto marker = output / "runtime.package";
			const auto staged = output / "assets";
			fs::create_directories(staged);
			std::set<std::string> files;
			const auto copy = [&](const fs::path& relative) {
				const auto from = source / relative;
				if (relative.empty() || relative.has_root_path() || *relative.begin() == ".." ||
					fs::canonical(from) != fs::canonical(source) / relative)
					throw std::runtime_error("Invalid native asset: " + from.u8string());
				fs::create_directories((staged / relative).parent_path());
				fs::copy_file(from, staged / relative);
				files.insert(relative.generic_u8string());
			};
			for (const auto& level : levels)
			{
				copy(level.EntryPath.lexically_relative(source));
				const auto entities = level.ContentDir / "entities";
				fs::create_directories(staged / entities.lexically_relative(source));
				if (!fs::is_directory(entities)) continue;
				for (const auto& entry : fs::directory_iterator(entities))
					if (entry.is_regular_file() && entry.path().extension() == ".entity")
						copy(entry.path().lexically_relative(source));
			}
			const auto map = fs::u8path(manifest.Input.MapPath.empty() ? "input.weinput" : manifest.Input.MapPath).lexically_normal();
			if (map.has_root_path() || *map.begin() == ".." || LowercaseExtension(map) != ".weinput")
				throw std::runtime_error("Invalid runtime input map: " + map.u8string());
			if (fs::is_regular_file(source / map)) copy(map);
			const auto scene = fs::u8path(manifest.StartScene);
			std::string detail;
			if (scene.extension() == ".wlevel" && !Level::LevelCatalog::Resolve(staged, scene.stem().u8string(), nullptr, &detail))
				throw std::runtime_error("Missing published start level: " + detail);


			std::string list = "WorldRuntime/1\n";
			for (const auto& path : files) list += path + "\n";
			WriteReleaseText(marker, list);
			WLD_CORE_INFO("[cook] published {0} native boot files for {1} levels", files.size(), levels.size());
		}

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
			const fs::path projectLayer = manifest.ResolveContentRoot(World::Paths::ProjectFile("project.we.yaml")) / "localization";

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
				if (language == "." || language == ".." || language.find_first_of("/\\:") != std::string::npos)
					throw std::runtime_error("Invalid localization language directory");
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

	static fs::path ResolveCookModule(bool& fallback)
	{
		std::string config(WLD_COOK_CONFIG);
		while (!config.empty() && (config.back() == '/' || config.back() == '\\')) config.pop_back();
		const auto root = Paths::ProjectDir();
		const auto project = root / "build" / ("x64-" + config) / "bin" / config / "Game" / config / "Game.dll";
		std::error_code ec;
		fallback = root.empty() || config.empty() || !fs::is_regular_file(project, ec);
		return fallback ? fs::u8path(WLD_COOK_GAME_DLL) : project;
	}

	static std::string CookDigest(std::string_view bytes)
	{
		return Crypto::Sha256Hex(Crypto::Sha256(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size()));
	}

	// Pin the bytes and resolved destination as well as the selected level.
	// A replaced manifest or DLL can retain its original modification time.
	static std::string CookInputVersion(const CookOptions& approved, const fs::path& moduleBytes)
	{
		return CookDigest(ReleaseText(approved.ApprovedManifest)) + CookDigest(ReleaseText(moduleBytes))
			+ CookDigest(fs::weakly_canonical(fs::absolute(approved.PublishDir)).generic_u8string());
	}

	static std::string CookSceneVersion(const std::string& inputs, const fs::path& scene, const fs::path& root)
	{
		const auto version = Level::LevelPackage::DiskVersion(root / scene, scene.stem().u8string());
		if (version == "missing" || version == "unreadable") return {};
		return CookDigest(inputs + scene.generic_u8string() + "\n" + version);
	}

	CookPreview PreviewCook(const fs::path& output, const std::string& document, bool dirty)
	{
		CookPreview preview;
		preview.Open = true;
		preview.Dirty = dirty;
		auto& options = preview.Options;
		options.PublishDir = output;
		options.ApprovedManifest = Paths::ProjectFile("project.we.yaml");
		try
		{
			Asset::ProjectManifest manifest;
			options.ManifestTime = fs::last_write_time(options.ApprovedManifest);
			options.ApprovedModule = ResolveCookModule(preview.Fallback);
			options.ModuleTime = fs::last_write_time(options.ApprovedModule);
			const auto inputs = CookInputVersion(options, options.ApprovedModule);
			if (!Asset::ProjectManifest::Load(options.ApprovedManifest, &manifest, &preview.Error)) return preview;
			const auto root = manifest.ResolveContentRoot(options.ApprovedManifest);
			const auto scene = [&](const std::string& logical, std::string& version) -> fs::path
			{
				const auto path = fs::u8path(logical).lexically_normal();
				if (path.empty() || path.has_root_path() || *path.begin() == ".." || path.extension() != ".wlevel") return {};
				std::error_code ec;
				if (!fs::is_regular_file(root / path, ec) || fs::relative(root / path, root, ec) != path || ec) return {};
				version = CookSceneVersion(inputs, path, root);
				return version.empty() ? fs::path() : path;
			};
			preview.Startup = scene(manifest.StartScene, preview.StartupVersion);
			if (document == manifest.StartScene)
			{
				preview.Current = preview.Startup;
				preview.CurrentVersion = preview.StartupVersion;
			}
			else preview.Current = scene(document, preview.CurrentVersion);
			preview.Selection = preview.Startup.empty() && !preview.Current.empty() ? 1 : 0;
			options.StripSourceTextures = manifest.Packaging.StripSourceTextures;
		}
		catch (const std::exception& ex) { preview.Error = ex.what(); }
		return preview;
	}

	CookResult CookProject(const CookOptions& requested)
	{
		CookResult result;
		try
		{
			CookOptions options = requested;
			if (options.CheckOnly)
				WLD_CORE_INFO("Check-only cook: shader bake, package, runtime copy and release manifest are skipped");

			const fs::path projectManifestPath = World::Paths::ProjectFile("project.we.yaml");
			World::Asset::ProjectManifest manifest;
			std::string manifestError;
			if (!World::Asset::ProjectManifest::Load(projectManifestPath, &manifest, &manifestError))
				throw std::runtime_error("Project manifest load failed: " + manifestError);
			const auto checkApproval = [&]()
			{
				if (options.ApprovedModule.empty()) return;
				if (projectManifestPath != options.ApprovedManifest ||
					fs::last_write_time(projectManifestPath) != options.ManifestTime ||
					fs::last_write_time(options.ApprovedModule) != options.ModuleTime ||
					CookSceneVersion(CookInputVersion(requested, options.ApprovedModule), options.StartSceneOverride,
						manifest.ResolveContentRoot(projectManifestPath)) != options.SceneVersion)
					throw std::runtime_error("The approved project, scene, Game.dll or destination changed. Review the package again.");
			};
			checkApproval();
			if (manifest.Packages.empty())
			{
				const std::string defaultPackage =
					(manifest.Id.empty() ? std::string("content") : manifest.Id) + ".wpak";
				manifest.Packages.push_back(defaultPackage);
				WLD_CORE_INFO("[cook] packages; '{0}'", defaultPackage);
			}

			if (!options.StartSceneOverride.empty())
				manifest.StartScene = options.StartSceneOverride.generic_u8string();

			fs::path cookedDir = fs::absolute(std::string(WLD_OUTPUT_DIR) + "cooked");
			fs::path destination;
			PriorRelease prior;
			std::unique_ptr<CookCheckScratch> transaction;
			const auto relativePak = fs::u8path(manifest.Packages.front()).lexically_normal();
			if (!options.CheckOnly)
			{
				// No cache, plugin, package or manifest writes before validation.
				if (relativePak.empty() || relativePak.has_root_path() || *relativePak.begin() == ".." ||
					relativePak == "network.wpak" || relativePak.extension() != ".wpak")
					throw std::runtime_error("Invalid runtime archive name: " + relativePak.u8string());
				destination = ValidateDestination(requested.PublishDir, projectManifestPath,
					manifest.ResolveContentRoot(projectManifestPath), cookedDir);
				prior = InspectDestination(destination);
				fs::create_directories(destination.parent_path());
				transaction = std::make_unique<CookCheckScratch>(destination.parent_path());
				options.PublishDir = transaction->Path() / "next";
				fs::create_directory(options.PublishDir);
			}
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
			CookCheckScratch active(cookedDir);
			const fs::path cookedContentDir = active.Path();
			SeedCookedContent(cookedDir, cookedContentDir);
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

			const auto releaseLevels = World::Level::LevelCatalog::Discover(surfaceContentRoot);
			{
				for (const World::Level::LevelInfo& level : releaseLevels)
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

			const fs::path outPakFile = options.PublishDir / relativePak;
			fs::create_directories(outPakFile.parent_path());
			std::error_code pakEc;
			CookCheckScratch archive(cookedDir);
			const auto publishedDependencies = StageRuntimeArchive(surfaceContentRoot, cookedContentDir, archive.Path(), results, manifest.UiEntry,
				options.StripSourceTextures);
			if (!World::Vfs::PackageProvider::BuildFromDirectory(archive.Path(), outPakFile, pakEc))
				throw std::runtime_error("Package build failed: " +
					(pakEc ? pakEc.message() : outPakFile.string()));
			VerifyPublishedDependencies(outPakFile, archive.Path(), publishedDependencies);

			const fs::path srcRuntimeOutputDir = fs::u8path(WLD_COOK_RUNTIME_DIR);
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

			checkApproval();
			bool fallback = false;
			const auto srcGameDll = options.ApprovedModule.empty() ? ResolveCookModule(fallback) : options.ApprovedModule;
			WLD_CORE_INFO("[cook] Game.dll source: {0}", srcGameDll.string());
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

			PublishBootFiles(surfaceContentRoot, options.PublishDir, manifest, releaseLevels);
			manifest.ContentRoot = "assets";
			manifest.Packages = { relativePak.generic_u8string() };
			manifest.Packaging = {};
			manifest.Scripting.HotReloadEnabled = false;
			manifest.Scripting.GenerateLuaStubsOnStart = false;
			std::string saveError;
			if (!World::Asset::ProjectManifest::Save(options.PublishDir / "project.we.yaml", manifest, &saveError))
				throw std::runtime_error("Project manifest save failed: " + saveError);

			Asset::ProjectManifest published;
			if (!Asset::ProjectManifest::Load(options.PublishDir / "project.we.yaml", &published, &saveError)
				|| published.StartScene != manifest.StartScene || published.Packages != manifest.Packages)
				throw std::runtime_error("Published manifest reload failed: " + saveError);
			if (!options.ApprovedModule.empty() && CookSceneVersion(CookInputVersion(requested,
					options.PublishDir / "bin/Game.dll"), options.StartSceneOverride, options.PublishDir / "assets") != options.SceneVersion)
				throw std::runtime_error("Published content or destination differs from the approved version.");
			InstallRelease(*transaction, destination, prior);
			WLD_CORE_INFO("Game Cooked Successfully to {0}", destination.string());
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
