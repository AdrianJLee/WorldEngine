#include "wldpch.h"
#include "World/Asset/BuiltinImporters.h"
#include "World/UI/UiResources.h"
#include "World/Asset/ClothAsset.h"

#include "World/Asset/FbxImporter.h"
#include "World/Asset/GltfImporter.h"
#include "World/Asset/ObjImporter.h"
#include "World/Asset/ModelImportSettings.h"
#include "World/Asset/ScriptArtifact.h"
#include "World/Asset/WModelIO.h"
#include "World/Core/Log.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <fstream>
#include <string_view>
#include <utility>

namespace World::Asset
{
	namespace
	{
		std::string LowerExtensionOf(const std::filesystem::path& path)
		{
			std::string ext = path.extension().string();
			std::transform(ext.begin(), ext.end(), ext.begin(),
				[](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
			return ext;
		}

		bool ReadSourceBytes(const ImportRequest& request, std::vector<uint8_t>& out,
			std::string& error, std::error_code& ec)
		{
			std::ifstream stream(request.Source, std::ios::binary);
			if (!stream.is_open())
			{
				ec = std::make_error_code(std::errc::no_such_file_or_directory);
				error = "cannot open source: " + request.Source.string();
				return false;
			}
			stream.seekg(0, std::ios::end);
			const std::streamoff size = stream.tellg();
			if (size < 0)
			{
				ec = std::make_error_code(std::errc::io_error);
				error = "cannot size source: " + request.Source.string();
				return false;
			}
			stream.seekg(0, std::ios::beg);
			out.resize(static_cast<size_t>(size));
			if (out.empty())
				return true;
			stream.read(reinterpret_cast<char*>(out.data()), static_cast<std::streamsize>(out.size()));
			if (!stream)
			{
				ec = std::make_error_code(std::errc::io_error);
				out.clear();
				error = "failed to read source: " + request.Source.string();
				return false;
			}
			return true;
		}

		ImportResult CopySource(const ImportRequest& request, std::error_code& ec)
		{
			ImportResult result;
			if (ReadSourceBytes(request, result.Data, result.Error, ec))
				result.Ok = true;
			return result;
		}

		// Keep the authoring format in the package, but validate the exact bytes
		// being shipped so a broken asset fails the cook with a useful diagnostic.
		class ClothImporter final : public IAssetImporter
		{
		public:
			std::string Name() const override { return "Cloth"; }
			uint32_t Version() const override { return 1; }
			bool Matches(const std::filesystem::path& source) const override
			{
				return LowerExtensionOf(source) == ".wcloth";
			}
			ImportResult Import(const ImportRequest& request, std::error_code& ec) const override
			{
				auto result = CopySource(request,ec);
				ClothAsset asset;
				if (result.Ok && !ClothAssetIO::ReadBytes(result.Data,asset,&result.Error))
				{
					result.Ok = false;
					result.Data.clear();
					ec = std::make_error_code(std::errc::invalid_argument);
				}
				return result;
			}
		};

		class PassThroughImporter final : public IAssetImporter
		{
		public:
			std::string Name() const override { return "PassThrough"; }
			uint32_t Version() const override { return 1; }
			bool Matches(const std::filesystem::path&) const override { return true; }
			ImportResult Import(const ImportRequest& request, std::error_code& ec) const override
			{
				return CopySource(request, ec);
			}
		};

		class ExtensionImporter : public IAssetImporter
		{
		public:
			ExtensionImporter(std::string name, uint32_t version, std::vector<std::string> extensions)
				: m_Name(std::move(name)), m_Version(version), m_Extensions(std::move(extensions))
			{
			}

			std::string Name() const override { return m_Name; }
			uint32_t Version() const override { return m_Version; }
			bool Matches(const std::filesystem::path& source) const override
			{
				const std::filesystem::path extension = source.extension();
				for (const std::string& candidate : m_Extensions)
					if (extension == candidate)
						return true;
				return false;
			}
			ImportResult Import(const ImportRequest& request, std::error_code& ec) const override
			{
				return CopySource(request, ec);
			}

		private:
			std::string m_Name;
			uint32_t m_Version;
			std::vector<std::string> m_Extensions;
		};

		class ScriptImporter final : public ExtensionImporter
		{
		public:
			ScriptImporter()
				: ExtensionImporter("Script", 2, { ".lua", ".luau" })
			{
			}

			bool Matches(const std::filesystem::path& source) const override
			{
				return UI::IsUiLayoutModule(source) || ExtensionImporter::Matches(source);
			}

			// Only layout modules changed representation. Preserve warm bytecode caches
			// for unrelated scripts when the UI layout compiler changes.
			uint64_t SettingsFingerprint(const std::filesystem::path& source) const override
			{
				return UI::IsUiLayoutModule(source) ? 1u : 0u;
			}

			ImportResult Import(const ImportRequest& request, std::error_code& ec) const override
			{
				ImportResult result;
				std::vector<uint8_t> source;
				if (!ReadSourceBytes(request, source, result.Error, ec))
					return result;

				std::string_view sourceView;
				if (!source.empty())
					sourceView = std::string_view(reinterpret_cast<const char*>(source.data()), source.size());
				std::string packError;
				if (UI::IsUiLayoutModule(std::filesystem::u8path(request.LogicalPath)))
				{
					std::string cooked;
					result.Ok = UI::CompileUiLayout(sourceView, cooked, result.Error);
					if (result.Ok) result.Data.assign(cooked.begin(), cooked.end());
					else ec = std::make_error_code(std::errc::invalid_argument);
					return result;
				}
				if (!ScriptArtifact::Pack(request.LogicalPath, sourceView, result.Data, &packError))
				{
					result.Error = packError;
					ec = std::make_error_code(std::errc::invalid_argument);
					return result;
				}
				result.Ok = true;
				return result;
			}
		};

		class ModelImporter final : public IAssetImporter
		{
		public:
			std::string Name() const override { return "Model"; }
			uint32_t Version() const override { return 1; }
			bool Matches(const std::filesystem::path& source) const override
			{
				const std::string ext = LowerExtensionOf(source);
				return ext == ".gltf" || ext == ".glb" || ext == ".obj" || ext == ".fbx";
			}

			uint64_t SettingsFingerprint(const std::filesystem::path& source) const override
			{
				std::string logical = source.filename().generic_string();
				const std::string existing = ModelImportSettings::FindProducedModel(
					source.parent_path().string(), logical);
				return ModelImportSettings::Hash(ModelImportSettings::ResolveForImport(existing));
			}

			ImportResult Import(const ImportRequest& request, std::error_code& ec) const override
			{
				ImportResult result;

				std::string settingsWarning;
				const std::string existingModel = ModelImportSettings::FindProducedModel(
					request.Source.parent_path().string(), request.LogicalPath);
				bool settingsFromAsset = false;
				const ModelImportSettings settings = ModelImportSettings::ResolveForImport(
					existingModel, &settingsWarning, &settingsFromAsset);
				if (!settingsWarning.empty())
					result.Warnings.push_back(settingsWarning);

				const std::string ext = LowerExtensionOf(request.Source);
				if (ext == ".fbx")
				{
					static std::atomic<uint64_t> s_FbxStageSeq{ 0u };
					const uint64_t seq = ++s_FbxStageSeq;
					const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
					const std::filesystem::path stageDir = std::filesystem::temp_directory_path()
						/ ("we_cook_fbx_" + std::to_string(stamp) + "_" + std::to_string(seq));
					struct StageCleanup
					{
						std::filesystem::path Dir;
						~StageCleanup()
						{
							std::error_code rmEc;
							std::filesystem::remove_all(Dir, rmEc);
						}
					} stageGuard{ stageDir };

					std::error_code dirEc;
					std::filesystem::create_directories(stageDir, dirEc);
					if (dirEc)
					{
						result.Error = "cannot create FBX staging directory: " + dirEc.message();
						ec = dirEc;
						return result;
					}

					const std::string destDir = std::filesystem::path(request.LogicalPath).parent_path().generic_string();
					FbxImportResult fbxRes;
					std::string importError;
					if (!FbxImporter::ImportFileWithSettings(request.Source.string(), stageDir.string(),
							settings, &fbxRes, &importError, destDir))
					{
						result.Error = importError.empty() ? "FBX import failed" : importError;
						ec = std::make_error_code(std::errc::invalid_argument);
						return result;
					}

					std::vector<std::filesystem::path> stagedFiles;
					std::error_code walkEc;
					for (std::filesystem::recursive_directory_iterator it(stageDir, walkEc), end;
						!walkEc && it != end; it.increment(walkEc))
					{
						std::error_code fileEc;
						if (it->is_regular_file(fileEc))
							stagedFiles.push_back(it->path());
					}
					std::sort(stagedFiles.begin(), stagedFiles.end());

					for (const std::filesystem::path& filePath : stagedFiles)
					{
						std::error_code relEc;
						const std::filesystem::path rel = std::filesystem::relative(filePath, stageDir, relEc);
						if (relEc || rel.empty())
							continue;
						std::ifstream in(filePath, std::ios::binary | std::ios::ate);
						if (!in.is_open())
						{
							result.Error = "cannot read staged FBX output: " + rel.generic_string();
							ec = std::make_error_code(std::errc::io_error);
							return result;
						}
						const std::streamoff sz = in.tellg();
						if (sz < 0)
							continue;
						in.seekg(0, std::ios::beg);
						ImportOutput outItem;
						outItem.LogicalPath = rel.generic_string();
						outItem.Data.resize(static_cast<size_t>(sz));
						if (sz > 0 && !in.read(reinterpret_cast<char*>(outItem.Data.data()), sz))
						{
							result.Error = "failed reading staged FBX output: " + outItem.LogicalPath;
							ec = std::make_error_code(std::errc::io_error);
							return result;
						}
						if (outItem.LogicalPath == fbxRes.WModelPath)
						{
							WModelBounds bounds;
							WModelData::MetaData meta;
							std::string metaErr;
							if (WModelIO::ParseHeaderAndBounds(outItem.Data.data(), outItem.Data.size(),
									bounds, &meta, &metaErr) && meta.Valid)
							{
								result.Fingerprint = meta.SourceFingerprint;
							}
						}
						result.Outputs.push_back(std::move(outItem));
					}

					if (result.Outputs.empty())
					{
						result.Error = "FBX import produced no outputs: " + request.LogicalPath;
						ec = std::make_error_code(std::errc::invalid_argument);
						return result;
					}
					for (const std::string& warning : fbxRes.Warnings)
						result.Warnings.push_back(warning);
					result.Ok = true;
					return result;
				}

				GltfImportMetadata metadata;
				metadata.ImporterVersion = Version();
				metadata.SettingsHash = ModelImportSettings::Hash(settings);
				metadata.UpAxis = settings.UpAxis;
				metadata.Scale = settings.Scale;
				metadata.LogicalModelPath.clear();
				metadata.SourceLogicalPath = request.LogicalPath;
				{
					std::filesystem::path root = request.Source;
					for (const std::filesystem::path& part : std::filesystem::path(request.LogicalPath))
						root = root.parent_path();
					metadata.ContentRootAbsolute = root.string();
				}

				GltfImportBytesResult bytes;
				std::string importError;
				const bool isObj = (ext == ".obj");
				const bool imported = isObj
					? ObjImporter::ImportAsBytes(request.Source.string(), settings, metadata, &bytes, &importError)
					: GltfImporter::ImportAsBytes(request.Source.string(), settings, metadata, &bytes, &importError);
				if (!imported)
				{
					result.Error = importError.empty() ? "glTF import failed" : importError;
					ec = std::make_error_code(std::errc::invalid_argument);
					return result;
				}
				if (bytes.Outputs.empty())
				{
					result.Error = "model import produced no outputs: " + request.LogicalPath;
					ec = std::make_error_code(std::errc::invalid_argument);
					return result;
				}
				for (const std::string& warning : bytes.Summary.Warnings)
					result.Warnings.push_back(warning);
				result.Fingerprint = bytes.Summary.SourceFingerprint;
				result.Outputs.reserve(bytes.Outputs.size());
				for (GltfInMemoryOutput& output : bytes.Outputs)
					result.Outputs.push_back({ std::move(output.LogicalPath), std::move(output.Data) });
				result.Ok = true;
				return result;
			}
		};

		//
		class MaterialShaderImporter final : public IAssetImporter
		{
		public:
			static constexpr const char* kCanonicalExtension = ".slang";

			std::string Name() const override { return "MaterialShader"; }
			uint32_t Version() const override { return 3; }
			bool Matches(const std::filesystem::path& source) const override
			{
				return source.extension() == kCanonicalExtension;
			}

			ImportResult Import(const ImportRequest& request, std::error_code& ec) const override
			{
				return CopySource(request, ec);
			}
		};
	}

	std::vector<std::shared_ptr<IAssetImporter>> DefaultImporters()
	{
		return {
			std::make_shared<ExtensionImporter>("Scene", 1, std::vector<std::string>{ ".wd" }),
			std::make_shared<ScriptImporter>(),
			std::make_shared<ModelImporter>(),
			std::make_shared<MaterialShaderImporter>(),
			std::make_shared<ClothImporter>(),
			std::make_shared<PassThroughImporter>(),
		};
	}
}
