//
#include "wldpch.h"

#include "World/Asset/BuiltinImporters.h"
#include "World/Asset/CookPipeline.h"
#include "World/Asset/GltfImporter.h"
#include "World/Asset/ModelImportSettings.h"
#include "World/Asset/ProjectManifest.h"
#include "World/Asset/WModelIO.h"
#include "World/Core/WorldContext.h"
#include "World/Gameplay/Prefab/ModelInstance.h"
#include "World/Renderer/Material.h"
#include "World/Renderer/Mesh.h"
#include "World/Scene/Components.h"
#include "World/Scene/Scene.h"
#include "World/Scene/SceneSerializer.h"
#include "World/WUI/WuiJson.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <vector>

namespace
{
	using namespace World;
	namespace fs = std::filesystem;

	void Check(bool condition, const char* expression, int line)
	{
		if (!condition)
			throw std::runtime_error(std::string("line ") + std::to_string(line) + ": " + expression);
	}
#define CHECK(expression) Check(static_cast<bool>(expression), #expression, __LINE__)

	bool Nearly(float left, float right, float epsilon = 1e-5f)
	{
		return std::fabs(left - right) <= epsilon;
	}

	bool NearlyVec3(const glm::vec3& left, const glm::vec3& right, float epsilon = 1e-5f)
	{
		return Nearly(left.x, right.x, epsilon) && Nearly(left.y, right.y, epsilon)
			&& Nearly(left.z, right.z, epsilon);
	}

	std::vector<uint8_t> ReadBytes(const fs::path& path)
	{
		std::ifstream file(path, std::ios::binary);
		return std::vector<uint8_t>((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
	}

	std::string ReadText(const fs::path& path)
	{
		const std::vector<uint8_t> bytes = ReadBytes(path);
		return std::string(bytes.begin(), bytes.end());
	}

	void WriteBytes(const fs::path& path, const std::vector<uint8_t>& bytes)
	{
		if (!path.parent_path().empty())
			fs::create_directories(path.parent_path());
		std::ofstream file(path, std::ios::binary | std::ios::trunc);
		file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
	}

	bool Contains(const std::string& text, const char* needle)
	{
		return text.find(needle) != std::string::npos;
	}

	const Schema::FieldSchema* FindField(const Schema::TypeSchema& schema, const char* name)
	{
		for (const Schema::FieldSchema& field : schema.Fields)
			if (field.Name == name)
				return &field;
		return nullptr;
	}

	fs::path TestRoot()
	{
		return fs::temp_directory_path() / "we-model-tests";
	}

	Asset::WModelData MakeSmallModel()
	{
		Asset::WModelData data;
		data.Vertices = {
			{ { 0.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, 1.0f }, { 0.0f, 0.0f } },
			{ { 1.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, 1.0f }, { 1.0f, 0.0f } },
			{ { 1.0f, 1.0f, 0.0f }, { 0.0f, 0.0f, 1.0f }, { 1.0f, 1.0f } },
			{ { 0.0f, 1.0f, 0.0f }, { 0.0f, 0.0f, 1.0f }, { 0.0f, 1.0f } },
		};
		data.Indices = { 0, 1, 2, 0, 2, 3 };
		data.Bounds = { { 0.0f, 0.0f, 0.0f }, { 1.0f, 1.0f, 0.0f } };
		Asset::WModelSubmesh first;
		first.IndexOffset = 0;
		first.IndexCount = 3;
		first.MaterialSlot = 0;
		first.Bounds = { { 0.0f, 0.0f, 0.0f }, { 1.0f, 1.0f, 0.0f } };
		Asset::WModelSubmesh second;
		second.IndexOffset = 3;
		second.IndexCount = 3;
		second.MaterialSlot = 1;
		second.Bounds = { { 0.0f, 0.5f, 0.0f }, { 0.5f, 1.0f, 0.0f } };
		data.Submeshes = { first, second };
		data.Meshes = { { 0, 2 } };
		Asset::WModelNode root;
		root.Name = "Root";
		root.Translation = { 1.0f, 2.0f, 3.0f };
		root.Rotation = glm::quat(0.70710678f, 0.0f, 0.70710678f, 0.0f);
		root.Scale = { 2.0f, 2.0f, 2.0f };
		Asset::WModelNode child;
		child.Parent = 0;
		child.MeshIndex = 0;
		child.Name = "Child";
		child.Translation = { 0.0f, 1.0f, 0.0f };
		data.Nodes = { root, child };
		data.MaterialSlots = { "materials/unit_a.wmat", "materials/unit_b.wmat" };
		data.Meta.Valid = true;
		data.Meta.SourceFingerprint = 0x1122334455667788ULL;
		data.Meta.ImporterVersion = 1;
		data.Meta.SettingsHash = 0x99AABBCCDDEEFF00ULL;
		data.Meta.UpAxis = 0;
		data.Meta.Scale = 1.0f;
		data.Meta.HasSettings = true;
		data.Meta.Settings.Scale = 1.5f;
		data.Meta.Settings.UpAxis = 1;
		data.Meta.Settings.ExportTextures = false;
		data.Meta.Settings.ImportSkins = false;
		data.Meta.Settings.AnimationSampleRate = 24.0f;
		data.Meta.Settings.ReuseTextures = false;
		data.Meta.Settings.SharedMaterialFolder = "materials/shared";
		return data;
	}

	void StandardLayoutIsStable()
	{
		const MeshVertexLayout layout = Mesh::MakeStandardLayout();
		CHECK(layout.GetStride() == 32u);
		CHECK(layout.Attributes.size() == 3u);
		CHECK(sizeof(Asset::WModelVertex) == 32u);
	}

	void WModelRoundTripIsDeterministic()
	{
		const fs::path root = TestRoot() / "roundtrip";
		fs::remove_all(root);
		fs::create_directories(root);

		const Asset::WModelData source = MakeSmallModel();
		const std::vector<uint8_t> first = Asset::WModelIO::Serialize(source);
		const std::vector<uint8_t> second = Asset::WModelIO::Serialize(source);
		CHECK(first == second);

		const fs::path file = root / "roundtrip.wmodel";
		std::string error = "not cleared";
		CHECK(Asset::WModelIO::WriteFile(file.string(), source, &error));
		CHECK(error.empty());
		CHECK(ReadBytes(file) == first);

		Asset::WModelData loaded;
		CHECK(Asset::WModelIO::ReadFile(file.string(), loaded, &error));
		CHECK(error.empty());
		CHECK(loaded.Meta.Valid);
		CHECK(loaded.Meta.SourceFingerprint == source.Meta.SourceFingerprint);
		CHECK(loaded.Meta.ImporterVersion == source.Meta.ImporterVersion);
		CHECK(loaded.Meta.SettingsHash == source.Meta.SettingsHash);
		CHECK(loaded.Meta.UpAxis == source.Meta.UpAxis);
		CHECK(Nearly(loaded.Meta.Scale, source.Meta.Scale));
		CHECK(loaded.Meta.HasSettings);
		CHECK(Nearly(loaded.Meta.Settings.Scale, source.Meta.Settings.Scale));
		CHECK(loaded.Meta.Settings.UpAxis == source.Meta.Settings.UpAxis);
		CHECK(loaded.Meta.Settings.ExportMaterials == source.Meta.Settings.ExportMaterials);
		CHECK(loaded.Meta.Settings.ExportTextures == source.Meta.Settings.ExportTextures);
		CHECK(loaded.Meta.Settings.ImportSkins == source.Meta.Settings.ImportSkins);
		CHECK(Nearly(loaded.Meta.Settings.AnimationSampleRate, source.Meta.Settings.AnimationSampleRate));
		CHECK(loaded.Meta.Settings.ReuseTextures == source.Meta.Settings.ReuseTextures);
		CHECK(loaded.Meta.Settings.SharedMaterialFolder == source.Meta.Settings.SharedMaterialFolder);
		CHECK(Asset::ModelImportSettings::Hash(loaded.Meta.Settings)
			== Asset::ModelImportSettings::Hash(source.Meta.Settings));
		Asset::WModelData::MetaData metaOnly;
		CHECK(Asset::WModelIO::ReadMeta(file.string(), metaOnly, &error));
		CHECK(error.empty());
		CHECK(metaOnly.HasSettings);
		CHECK(Nearly(metaOnly.Settings.Scale, source.Meta.Settings.Scale));
		CHECK(metaOnly.Settings.SharedMaterialFolder == source.Meta.Settings.SharedMaterialFolder);
		CHECK(loaded.Vertices.size() == source.Vertices.size());
		CHECK(loaded.Indices == source.Indices);
		for (size_t index = 0; index < loaded.Vertices.size(); ++index)
			CHECK(std::memcmp(&loaded.Vertices[index], &source.Vertices[index],
				sizeof(Asset::WModelVertex)) == 0);
		CHECK(NearlyVec3(loaded.Bounds.Min, source.Bounds.Min));
		CHECK(NearlyVec3(loaded.Bounds.Max, source.Bounds.Max));
		CHECK(loaded.Submeshes.size() == source.Submeshes.size());
		for (size_t index = 0; index < loaded.Submeshes.size(); ++index)
		{
			CHECK(loaded.Submeshes[index].IndexOffset == source.Submeshes[index].IndexOffset);
			CHECK(loaded.Submeshes[index].IndexCount == source.Submeshes[index].IndexCount);
			CHECK(loaded.Submeshes[index].MaterialSlot == source.Submeshes[index].MaterialSlot);
			CHECK(NearlyVec3(loaded.Submeshes[index].Bounds.Min, source.Submeshes[index].Bounds.Min));
			CHECK(NearlyVec3(loaded.Submeshes[index].Bounds.Max, source.Submeshes[index].Bounds.Max));
		}
		CHECK(loaded.Meshes.size() == source.Meshes.size());
		for (size_t index = 0; index < loaded.Meshes.size(); ++index)
		{
			CHECK(loaded.Meshes[index].FirstSubmesh == source.Meshes[index].FirstSubmesh);
			CHECK(loaded.Meshes[index].SubmeshCount == source.Meshes[index].SubmeshCount);
		}
		CHECK(loaded.Nodes.size() == source.Nodes.size());
		for (size_t index = 0; index < loaded.Nodes.size(); ++index)
		{
			const Asset::WModelNode& left = loaded.Nodes[index];
			const Asset::WModelNode& right = source.Nodes[index];
			CHECK(left.Parent == right.Parent);
			CHECK(left.MeshIndex == right.MeshIndex);
			CHECK(NearlyVec3(left.Translation, right.Translation));
			CHECK(Nearly(left.Rotation.x, right.Rotation.x));
			CHECK(Nearly(left.Rotation.y, right.Rotation.y));
			CHECK(Nearly(left.Rotation.z, right.Rotation.z));
			CHECK(Nearly(left.Rotation.w, right.Rotation.w));
			CHECK(NearlyVec3(left.Scale, right.Scale));
			CHECK(left.Name == right.Name);
		}
		CHECK(loaded.MaterialSlots == source.MaterialSlots);
		CHECK(Asset::WModelIO::Serialize(loaded) == first);
		fs::remove_all(root);
	}

	void WModelRejectsCorruptFiles()
	{
		const fs::path root = TestRoot() / "corrupt";
		fs::remove_all(root);
		fs::create_directories(root);

		const Asset::WModelData source = MakeSmallModel();
		const std::vector<uint8_t> bytes = Asset::WModelIO::Serialize(source);
		CHECK(bytes.size() > 64u);

		const auto readFailure = [&root](const std::vector<uint8_t>& content, const char* name)
		{
			const fs::path file = root / name;
			WriteBytes(file, content);
			Asset::WModelData loaded;
			std::string error;
			const bool ok = Asset::WModelIO::ReadFile(file.string(), loaded, &error);
			CHECK(!ok);
			CHECK(!error.empty());
			return error;
		};

		{
			std::vector<uint8_t> corrupt = bytes;
			corrupt[0] = 'X';
			CHECK(Contains(readFailure(corrupt, "bad-magic.wmodel"), "magic"));
		}
		{
			std::vector<uint8_t> corrupt = bytes;
			corrupt[4] = 99;
			corrupt[5] = 0;
			corrupt[6] = 0;
			corrupt[7] = 0;
			CHECK(Contains(readFailure(corrupt, "bad-version.wmodel"), "version"));
		}
		{
			std::vector<uint8_t> truncated(bytes.begin(), bytes.begin() + bytes.size() / 2);
			CHECK(Contains(readFailure(truncated, "truncated.wmodel"), "truncated"));
		}
		{
			Asset::WModelData invalid = MakeSmallModel();
			invalid.Submeshes[0].IndexCount = 999;
			std::string error;
			CHECK(!Asset::WModelIO::WriteFile((root / "invalid.wmodel").string(), invalid, &error));
			CHECK(Contains(error, "submesh"));
		}
		{
			std::vector<uint8_t> version1 = bytes;
			version1[4] = 1;
			version1[5] = 0;
			version1[6] = 0;
			version1[7] = 0;
			const std::string error = readFailure(version1, "version1.wmodel");
			CHECK(Contains(error, "version 1"));
			CHECK(Contains(error, "re-import"));
		}
		{
			Asset::WModelData noMeta = MakeSmallModel();
			noMeta.Meta = Asset::WModelData::MetaData {};
			std::string error;
			CHECK(!Asset::WModelIO::WriteFile((root / "no-meta.wmodel").string(), noMeta, &error));
			CHECK(Contains(error, "meta"));
		}
		fs::remove_all(root);
	}

	void GltfFixtureImportsAndLoadsBack()
	{
		const fs::path root = TestRoot() / "import";
		fs::remove_all(root);
		fs::create_directories(root);
		const fs::path fixture = fs::path(WLD_TEST_ASSETPATH) / "models" / "tests" / "D5Fixture.gltf";
		CHECK(fs::exists(fixture));

		Asset::GltfImportResult result;
		std::string error;
		CHECK(Asset::GltfImporter::ImportFile(fixture.string(), root.string(), &result, &error));
		CHECK(error.empty());
		CHECK(result.WModelPath == "models/D5Fixture.wmodel");
		CHECK(result.MeshCount == 1u);
		CHECK(result.SubmeshCount == 2u);
		CHECK(result.NodeCount == 3u);
		CHECK(result.MaterialSlotCount == 2u);
		CHECK(result.VertexCount == 7u);
		CHECK(result.IndexCount == 9u);
		CHECK(result.MaterialPaths.size() == 2u);
		CHECK(result.MaterialPaths[0] == "models/materials/D5Fixture_Tex.wmat");
		CHECK(result.MaterialPaths[1] == "models/materials/D5Fixture_Solid.wmat");
		CHECK(result.TexturePaths.size() == 1u);
		CHECK(result.TexturePaths[0] == "models/textures/D5Fixture_0.png");
		bool hasNormalWarning = false;
		for (const std::string& warning : result.Warnings)
			if (Contains(warning, "NORMAL"))
				hasNormalWarning = true;
		CHECK(hasNormalWarning);

		const fs::path textureFile = root / result.TexturePaths[0];
		CHECK(fs::exists(textureFile));
		const std::vector<uint8_t> texture = ReadBytes(textureFile);
		CHECK(texture.size() == 69u);
		const uint8_t pngSignature[8] = { 0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A };
		CHECK(std::memcmp(texture.data(), pngSignature, sizeof(pngSignature)) == 0);

		{
			MaterialDesc desc;
			std::string parseError;
			const MaterialLoadResult parsed = MaterialIO::Parse(ReadText(root / result.MaterialPaths[0]), desc, &parseError);
			CHECK(parsed.Success);
			CHECK(desc.Name == "Tex");
			CHECK(desc.AlbedoTexture == result.TexturePaths[0]);
			CHECK(Nearly(desc.Roughness, 0.8f));
			CHECK(desc.BlendMode == MaterialBlendMode::Opaque);
			CHECK(!desc.DoubleSided);
		}
		{
			MaterialDesc desc;
			std::string parseError;
			const MaterialLoadResult parsed = MaterialIO::Parse(ReadText(root / result.MaterialPaths[1]), desc, &parseError);
			CHECK(parsed.Success);
			CHECK(desc.Name == "Solid");
			CHECK(Nearly(desc.Metallic, 0.2f));
			CHECK(Nearly(desc.Roughness, 0.6f));
			const float expected = std::pow(0.5f, 1.0f / 2.2f);
			CHECK(Nearly(desc.BaseColor.g, expected, 1e-4f));
		}

		const std::string wmodelPath = (root / result.WModelPath).string();
		Ref<Mesh> mesh = Mesh::LoadWModel(wmodelPath, &error);
		CHECK(mesh != nullptr);
		CHECK(error.empty());
		CHECK(mesh->GetVertexCount() == 7u);
		CHECK(mesh->GetIndexCount() == 9u);
		CHECK(NearlyVec3(mesh->GetBounds().Min, glm::vec3(-1.0f, 0.0f, 0.0f)));
		CHECK(NearlyVec3(mesh->GetBounds().Max, glm::vec3(1.0f, 1.0f, 1.0f)));
		CHECK(mesh->HasSubmeshes());
		const std::vector<MeshSubmesh>& submeshes = mesh->GetSubmeshes();
		CHECK(submeshes.size() == 2u);
		CHECK(submeshes[0].IndexOffset == 0u && submeshes[0].IndexCount == 3u && submeshes[0].MaterialSlot == 0);
		CHECK(NearlyVec3(submeshes[0].Bounds.Min, glm::vec3(-1.0f, 0.0f, 0.0f)));
		CHECK(NearlyVec3(submeshes[0].Bounds.Max, glm::vec3(1.0f, 1.0f, 0.0f)));
		CHECK(submeshes[1].IndexOffset == 3u && submeshes[1].IndexCount == 6u && submeshes[1].MaterialSlot == 1);
		CHECK(NearlyVec3(submeshes[1].Bounds.Min, glm::vec3(-1.0f, 0.0f, 1.0f)));
		CHECK(NearlyVec3(submeshes[1].Bounds.Max, glm::vec3(1.0f, 1.0f, 1.0f)));
		CHECK(mesh->GetMeshes().size() == 1u);
		CHECK(mesh->GetMeshes()[0].FirstSubmesh == 0u && mesh->GetMeshes()[0].SubmeshCount == 2u);
		CHECK(mesh->GetMaterialSlots() == result.MaterialPaths);
		CHECK(mesh->GetNodes().size() == 3u);
		CHECK(mesh->GetNodes()[0].Parent == -1 && mesh->GetNodes()[0].MeshIndex == -1);
		CHECK(mesh->GetNodes()[0].Name == "Root");
		CHECK(NearlyVec3(mesh->GetNodes()[0].Translation, glm::vec3(1.0f, 2.0f, 3.0f)));
		CHECK(mesh->GetNodes()[1].Parent == 0 && mesh->GetNodes()[1].MeshIndex == 0);
		CHECK(mesh->GetNodes()[1].Name == "Child");
		CHECK(Nearly(mesh->GetNodes()[1].Rotation.y, 0.70710678f, 1e-4f));
		CHECK(Nearly(mesh->GetNodes()[1].Rotation.w, 0.70710678f, 1e-4f));
		CHECK(mesh->GetNodes()[2].Parent == 1 && mesh->GetNodes()[2].MeshIndex == 0);
		CHECK(NearlyVec3(mesh->GetNodes()[2].Scale, glm::vec3(0.5f)));
		struct FixtureVertex
		{
			glm::vec3 Position;
			glm::vec3 Normal;
			glm::vec2 TexCoord;
		};
		const MeshDesc& desc = mesh->GetDesc();
		CHECK(desc.VertexData.size() == sizeof(FixtureVertex) * 7u);
		const auto* vertices = reinterpret_cast<const FixtureVertex*>(desc.VertexData.data());
		CHECK(NearlyVec3(vertices[0].Position, glm::vec3(-1.0f, 0.0f, 0.0f)));
		CHECK(NearlyVec3(vertices[0].Normal, glm::vec3(0.0f, 0.0f, 1.0f)));
		for (size_t index = 3; index < 7; ++index)
			CHECK(NearlyVec3(vertices[index].Normal, glm::vec3(0.0f, 0.0f, 1.0f), 1e-4f));
		CHECK(Mesh::LoadWModel(wmodelPath) == mesh);
		fs::remove_all(root);
	}

	uint64_t Fnv1a64(const std::vector<uint8_t>& bytes)
	{
		uint64_t hash = 14695981039346656037ULL;
		for (const uint8_t byte : bytes)
		{
			hash ^= byte;
			hash *= 1099511628211ULL;
		}
		return hash;
	}

	void ModelImportSettingsResolve()
	{
		const fs::path root = TestRoot() / "settings";
		fs::remove_all(root);
		fs::create_directories(root);

		{
			Asset::ModelImportSettings::SetProjectDefaults(Asset::ModelImportSettings::Default());
			std::string reason = "not cleared";
			bool fromAsset = true;
			const Asset::ModelImportSettings settings =
				Asset::ModelImportSettings::ResolveForImport(std::string(), &reason, &fromAsset);
			CHECK(reason.empty());
			CHECK(!fromAsset);
			CHECK(Nearly(settings.Scale, 1.0f));
			CHECK(settings.UpAxis == 0u);
			CHECK(settings.ExportMaterials);
			CHECK(settings.ExportTextures);
			CHECK(settings.ImportAnimations);
			CHECK(settings.ImportSkins);
			CHECK(Nearly(settings.AnimationSampleRate, 30.0f));
			CHECK(settings.GenerateNormals);
		}
		{
			Asset::ModelImportSettings projectDefaults;
			projectDefaults.Scale = 2.5f;
			projectDefaults.UpAxis = 1;
			Asset::ModelImportSettings::SetProjectDefaults(projectDefaults);
			bool fromAsset = true;
			const Asset::ModelImportSettings settings =
				Asset::ModelImportSettings::ResolveForImport(std::string(), nullptr, &fromAsset);
			CHECK(!fromAsset);
			CHECK(Nearly(settings.Scale, 2.5f));
			CHECK(settings.UpAxis == 1u);
		}
		{
			Asset::ModelImportSettings settings;
			settings.Scale = 2.0f;
			settings.UpAxis = 1;
			settings.ExportTextures = false;
			settings.GenerateNormals = true;
			Asset::WModelData data;
			data.Meta.Valid = true;
			data.Meta.SourcePath = "models/tests/RoundTrip.gltf";
			data.Meta.HasSettings = true;
			data.Meta.Settings = settings;
			const fs::path model = root / "RoundTrip.wmodel";
			std::string error;
			CHECK(Asset::WModelIO::WriteFile(model.string(), data, &error));
			CHECK(error.empty());

			std::string reason = "not cleared";
			bool fromAsset = false;
			const Asset::ModelImportSettings resolved =
				Asset::ModelImportSettings::ResolveForImport(model.string(), &reason, &fromAsset);
			CHECK(reason.empty());
			CHECK(fromAsset);
			CHECK(Nearly(resolved.Scale, 2.0f));
			CHECK(resolved.UpAxis == 1u);
			CHECK(resolved.ExportMaterials);
			CHECK(!resolved.ExportTextures);
			CHECK(resolved.GenerateNormals);
			CHECK(resolved.ImportAnimations);
			CHECK(resolved.ImportSkins);
			CHECK(Nearly(resolved.AnimationSampleRate, 30.0f));
			CHECK(Asset::ModelImportSettings::Hash(resolved) == Asset::ModelImportSettings::Hash(settings));
			CHECK(Asset::ModelImportSettings::FindProducedModel(
				root.string(), "models/tests/RoundTrip.gltf") == model.string());
		}
		{
			Asset::ModelImportSettings projectDefaults;
			projectDefaults.Scale = 2.5f;
			Asset::ModelImportSettings::SetProjectDefaults(projectDefaults);
			const fs::path broken = root / "Broken.wmodel";
			WriteBytes(broken, std::vector<uint8_t> { 'W', 'L', 'D', 'M' });
			std::string reason;
			bool fromAsset = true;
			const Asset::ModelImportSettings settings =
				Asset::ModelImportSettings::ResolveForImport(broken.string(), &reason, &fromAsset);
			CHECK(!reason.empty());
			CHECK(!fromAsset);
			CHECK(Nearly(settings.Scale, 2.5f));

			Asset::ModelImportSettings changed = settings;
			changed.ExportTextures = !changed.ExportTextures;
			CHECK(Asset::ModelImportSettings::Hash(changed) != Asset::ModelImportSettings::Hash(settings));
			changed = settings;
			changed.ImportAnimations = !changed.ImportAnimations;
			CHECK(Asset::ModelImportSettings::Hash(changed) != Asset::ModelImportSettings::Hash(settings));
			changed = settings;
			changed.ImportSkins = !changed.ImportSkins;
			CHECK(Asset::ModelImportSettings::Hash(changed) != Asset::ModelImportSettings::Hash(settings));
			changed = settings;
			changed.AnimationSampleRate = changed.AnimationSampleRate + 1.0f;
			CHECK(Asset::ModelImportSettings::Hash(changed) != Asset::ModelImportSettings::Hash(settings));
			changed = settings;
			changed.UpAxis = changed.UpAxis == 0 ? 1 : 0;
			CHECK(Asset::ModelImportSettings::Hash(changed) != Asset::ModelImportSettings::Hash(settings));
		}
		Asset::ModelImportSettings::SetProjectDefaults(Asset::ModelImportSettings::Default());
		fs::remove_all(root);
	}

	void GltfImportKernelMatchesFileImport()
	{
		const fs::path root = TestRoot() / "kernel";
		fs::remove_all(root);
		fs::create_directories(root);
		const fs::path fixture = fs::path(WLD_TEST_ASSETPATH) / "models" / "tests" / "D5Fixture.gltf";
		CHECK(fs::exists(fixture));
		const Asset::ModelImportSettings settings = Asset::ModelImportSettings::Default();

		Asset::GltfImportResult fileResult;
		std::string error;
		CHECK(Asset::GltfImporter::ImportFileWithSettings(fixture.string(), root.string(), settings,
			&fileResult, &error));
		CHECK(error.empty());
		const std::vector<uint8_t> sourceBytes = ReadBytes(fixture);
		CHECK(fileResult.SourceFingerprint == Fnv1a64(sourceBytes));
		CHECK(fileResult.UpAxis == 0u);

		Asset::GltfImportMetadata metadata;
		metadata.ImporterVersion = 1;
		metadata.SettingsHash = Asset::ModelImportSettings::Hash(settings);
		metadata.UpAxis = settings.UpAxis;
		metadata.Scale = settings.Scale;
		{
			Asset::WModelData fileModel;
			CHECK(Asset::WModelIO::ReadFile((root / fileResult.WModelPath).string(), fileModel, &error));
			CHECK(error.empty());
			CHECK(fileModel.Meta.Valid);
			CHECK(!fileModel.Meta.SourcePath.empty());
			metadata.SourceLogicalPath = fileModel.Meta.SourcePath;
		}
		Asset::GltfImportBytesResult bytes;
		CHECK(Asset::GltfImporter::ImportAsBytes(fixture.string(), settings, metadata, &bytes, &error));
		CHECK(error.empty());
		CHECK(bytes.Summary.WModelPath == fileResult.WModelPath);
		CHECK(bytes.Summary.SourceFingerprint == fileResult.SourceFingerprint);
		CHECK(bytes.Summary.VertexCount == fileResult.VertexCount);
		CHECK(bytes.Summary.IndexCount == fileResult.IndexCount);
		CHECK(bytes.Metadata.SettingsHash == metadata.SettingsHash);
		CHECK(bytes.Metadata.ImporterVersion == 1u);
		CHECK(fileResult.WModelPath == "models/D5Fixture.wmodel");
		CHECK(fileResult.MaterialPaths[0] == "models/materials/D5Fixture_Tex.wmat");

		CHECK(!bytes.Outputs.empty());
		CHECK(bytes.Outputs.back().LogicalPath == fileResult.WModelPath);
		for (const Asset::GltfInMemoryOutput& output : bytes.Outputs)
			CHECK(ReadBytes(root / output.LogicalPath) == output.Data);

		Asset::WModelData model;
		CHECK(Asset::WModelIO::ReadFile((root / fileResult.WModelPath).string(), model, &error));
		CHECK(model.Meta.Valid);
		CHECK(model.Meta.SourceFingerprint == fileResult.SourceFingerprint);
		CHECK(model.Meta.ImporterVersion == metadata.ImporterVersion);
		CHECK(model.Meta.SettingsHash == metadata.SettingsHash);
		CHECK(model.Meta.UpAxis == metadata.UpAxis);
		CHECK(Nearly(model.Meta.Scale, metadata.Scale));
		CHECK(fileResult.MaterialPaths.size() == 2u);
		CHECK(fileResult.TexturePaths.size() == 1u);
		fs::remove_all(root);
	}

	void ModelInstanceBuildsNodeTree()
	{
		static WorldContext context;
		const fs::path root = TestRoot() / "instance";
		fs::remove_all(root);
		fs::create_directories(root);
		const fs::path fixture = fs::path(WLD_TEST_ASSETPATH) / "models" / "tests" / "D5Fixture.gltf";
		Asset::GltfImportResult imported;
		std::string error;
		CHECK(Asset::ImportFile(fixture, root, &imported, &error));
		const std::string wmodelPath = (root / imported.WModelPath).string();

		auto scene = CreateRef<Scene>(context);
		const uint32_t created = Gameplay::InstantiateModel(wmodelPath, *scene, entt::null, &error);
		CHECK(created == 3u);
		entt::registry& registry = scene->GetRegistry();
		entt::entity rootEntity = entt::null;
		entt::entity childEntity = entt::null;
		entt::entity grandchildEntity = entt::null;
		for (const entt::entity handle : registry.view<TagComponent>())
		{
			const std::string& name = StringPool::Get().NameOf(registry.get<TagComponent>(handle).Tag);
			if (name == "Root") rootEntity = handle;
			else if (name == "Child") childEntity = handle;
			else if (name == "Grandchild") grandchildEntity = handle;
		}
		CHECK(rootEntity != entt::null && childEntity != entt::null && grandchildEntity != entt::null);
		CHECK(!registry.all_of<MeshRendererComponent>(rootEntity));
		const MeshRendererComponent& childRenderer = registry.get<MeshRendererComponent>(childEntity);
		CHECK(StringPool::Get().PathOf(childRenderer.Mesh.Path) == StringPool::Get().NormalizePath(wmodelPath));
		CHECK(childRenderer.MeshIndex == 0);
		CHECK(registry.get<MeshRendererComponent>(grandchildEntity).MeshIndex == 0);
		CHECK(registry.get<HierarchyComponent>(rootEntity).Parent == entt::null);
		CHECK(registry.get<HierarchyComponent>(childEntity).Parent == rootEntity);
		CHECK(registry.get<HierarchyComponent>(grandchildEntity).Parent == childEntity);
		CHECK(NearlyVec3(registry.get<TransformComponent>(childEntity).Location, glm::vec3(0.0f, 1.0f, 0.0f)));
		CHECK(NearlyVec3(registry.get<TransformComponent>(grandchildEntity).Scale, glm::vec3(0.5f)));
		const glm::mat4& world = registry.get<WorldTransformComponent>(grandchildEntity).Matrix;
		CHECK(Nearly(world[3].x, 1.0f, 1e-4f));
		CHECK(Nearly(world[3].y, 3.0f, 1e-4f));
		CHECK(Nearly(world[3].z, 3.0f, 1e-4f));
		fs::remove_all(root);
	}

	void CopyFixture(const fs::path& content)
	{
		const fs::path source = fs::path(WLD_TEST_ASSETPATH) / "models" / "tests" / "D5Fixture.gltf";
		CHECK(fs::exists(source));
		fs::create_directories(content / "models" / "tests");
		fs::copy_file(source, content / "models" / "tests" / "D5Fixture.gltf",
			fs::copy_options::overwrite_existing);
	}

	Asset::CookSummary RunCook(const fs::path& content, const fs::path& project,
		const fs::path& output, const Asset::ModelImportSettings* importDefaults = nullptr)
	{
		(void)content;
		std::string error;
		Asset::ProjectManifest manifest;
		manifest.Id = "com.test.model";
		manifest.ContentRoot = "content";
		manifest.StartScene = "models/tests/D5Fixture.gltf";
		manifest.Packages = { "packages/Base.wpak" };
		manifest.ImportDefaults = importDefaults ? *importDefaults : Asset::ModelImportSettings::Default();
		CHECK(Asset::ProjectManifest::Save(project / "project.we.yaml", manifest, &error));
		CHECK(error.empty());
		CHECK(Asset::ModelImportSettings::LoadProjectDefaults((project / "project.we.yaml").string()));

		Asset::CookPipeline pipeline(Asset::DefaultImporters());
		Asset::CookSummary summary;
		pipeline.Cook(manifest, project / "project.we.yaml", output, false, &summary);
		return summary;
	}

	void CookFailsOnBrokenSource()
	{
		const fs::path root = TestRoot() / "cook-broken";
		fs::remove_all(root);
		fs::create_directories(root);
		const fs::path content = root / "content";
		fs::create_directories(content / "models");
		WriteBytes(content / "models" / "Broken.gltf", std::vector<uint8_t> { '{', ' ', '"' });

		Asset::CookPipeline pipeline(Asset::DefaultImporters());
		Asset::CookSummary summary;
		Asset::ProjectManifest manifest;
		manifest.Id = "com.test.broken";
		manifest.ContentRoot = "content";
		manifest.StartScene = "models/Broken.gltf";
		manifest.Packages = { "packages/Base.wpak" };
		const std::vector<Asset::CookEntryResult> results =
			pipeline.Cook(manifest, root / "project.we.yaml", root / "cooked-output", false, &summary);
		CHECK(summary.Failed == 1u);
		CHECK(results.size() == 1u && results[0].Failed);
		CHECK(Contains(results[0].Error, "glTF import failed"));
		CHECK(!fs::exists(root / "cooked-output" / "cooked" / "models" / "Broken.wmodel"));
		fs::remove_all(root);
	}

	void CookModelSourceProducesArtifacts()
	{
		const fs::path root = TestRoot() / "cook";
		fs::remove_all(root);
		fs::create_directories(root);
		const fs::path content = root / "content";
		CopyFixture(content);
		Asset::CookPipeline pipeline(Asset::DefaultImporters());
		Asset::CookSummary summary;
		Asset::ProjectManifest manifest;
		manifest.Id = "com.test.model";
		manifest.ContentRoot = "content";
		manifest.StartScene = "models/tests/D5Fixture.gltf";
		manifest.Packages = { "packages/Base.wpak" };
		const std::vector<Asset::CookEntryResult> results =
			pipeline.Cook(manifest, root / "project.we.yaml", root / "out", false, &summary);
		CHECK(summary.Total == 1u && summary.Changed == 1u && summary.Failed == 0u);
		CHECK(results.size() == 1u && !results[0].Failed);

		const fs::path cooked = root / "out" / "cooked";
		const fs::path modelFile = cooked / "models" / "tests" / "D5Fixture.wmodel";
		CHECK(fs::exists(modelFile));
		CHECK(fs::exists(cooked / "models" / "tests" / "materials" / "D5Fixture_Tex.wmat"));
		CHECK(fs::exists(cooked / "models" / "tests" / "materials" / "D5Fixture_Solid.wmat"));
		CHECK(fs::exists(cooked / "models" / "tests" / "textures" / "D5Fixture_0.png"));

		Asset::WModelData model;
		std::string error;
		CHECK(Asset::WModelIO::ReadFile(modelFile.string(), model, &error));
		CHECK(error.empty());
		CHECK(model.Meta.Valid);
		CHECK(model.Meta.ImporterVersion == 1u);
		CHECK(model.Meta.Scale == 1.0f);
		CHECK(model.Meta.SourceFingerprint == Fnv1a64(ReadBytes(content / "models" / "tests" / "D5Fixture.gltf")));
		CHECK(Nearly(model.Bounds.Min.x, -1.0f) && Nearly(model.Bounds.Min.y, 0.0f)
			&& Nearly(model.Bounds.Min.z, 0.0f));
		CHECK(Nearly(model.Bounds.Max.x, 1.0f) && Nearly(model.Bounds.Max.y, 1.0f)
			&& Nearly(model.Bounds.Max.z, 1.0f));
		CHECK(model.MaterialSlots.size() == 2u);
		CHECK(model.MaterialSlots[0] == "models/tests/materials/D5Fixture_Tex.wmat");
		CHECK(model.Meta.SourcePath == "models/tests/D5Fixture.gltf");
		{
			MaterialDesc desc;
			std::string parseError;
			const MaterialLoadResult parsed =
				MaterialIO::Parse(ReadText(cooked / "models" / "tests" / "materials" / "D5Fixture_Tex.wmat"),
					desc, &parseError);
			CHECK(parsed.Success);
			CHECK(desc.AlbedoTexture == "models/tests/textures/D5Fixture_0.png");
			CHECK(desc.NormalTexture.empty());
		}

		Asset::CookPipeline second(Asset::DefaultImporters());
		Asset::CookSummary secondSummary;
		second.Cook(manifest, root / "project.we.yaml", root / "out", false, &secondSummary);
		CHECK(secondSummary.Changed == 0u && secondSummary.Skipped == 1u && secondSummary.Failed == 0u);
		fs::remove_all(root);
	}

	void CookReactsToImportSettings()
	{
		const fs::path root = TestRoot() / "cook-settings";
		fs::remove_all(root);
		fs::create_directories(root);
		const fs::path content = root / "content";
		CopyFixture(content);
		const fs::path output = root / "out";
		const fs::path modelFile = output / "cooked" / "models" / "tests" / "D5Fixture.wmodel";

		const Asset::CookSummary first =
			RunCook(content, root, output);
		CHECK(first.Changed == 1u && first.Failed == 0u);

		Asset::ModelImportSettings changedDefaults;
		changedDefaults.Scale = 2.0f;
		changedDefaults.UpAxis = 1;
		changedDefaults.ExportTextures = false;
		const Asset::CookSummary second =
			RunCook(content, root, output, &changedDefaults);
		CHECK(second.Changed == 1u && second.Failed == 0u);
		std::string error;
		Asset::WModelData model;
		CHECK(Asset::WModelIO::ReadFile(modelFile.string(), model, &error));
		CHECK(error.empty());
		CHECK(model.Meta.UpAxis == 1u);
		CHECK(model.Meta.Scale == 2.0f);
		CHECK(model.Meta.HasSettings);
		CHECK(Asset::ModelImportSettings::Hash(model.Meta.Settings) == Asset::ModelImportSettings::Hash(changedDefaults));
		CHECK(Nearly(model.Bounds.Min.x, -2.0f) && Nearly(model.Bounds.Min.y, 0.0f)
			&& Nearly(model.Bounds.Min.z, -2.0f));
		CHECK(Nearly(model.Bounds.Max.x, 2.0f) && Nearly(model.Bounds.Max.y, 2.0f)
			&& Nearly(model.Bounds.Max.z, 0.0f));
		{
			MaterialDesc desc;
			std::string parseError;
			const MaterialLoadResult parsed = MaterialIO::Parse(
				ReadText(output / "cooked" / "models" / "tests" / "materials" / "D5Fixture_Tex.wmat"),
				desc, &parseError);
			CHECK(parsed.Success);
			CHECK(desc.AlbedoTexture.empty());
		}

		const Asset::CookSummary third =
			RunCook(content, root, output, &changedDefaults);
		CHECK(third.Changed == 0u && third.Skipped == 1u && third.Failed == 0u);
		fs::remove_all(root);
	}

	void CookWithoutMaterials()
	{
		const fs::path root = TestRoot() / "cook-nomat";
		fs::remove_all(root);
		fs::create_directories(root);
		const fs::path content = root / "content";
		CopyFixture(content);
		Asset::ModelImportSettings settings;
		settings.ExportMaterials = false;
		settings.ExportTextures = true;

		const fs::path output = root / "out";
		const Asset::CookSummary summary =
			RunCook(content, root, output, &settings);
		CHECK(summary.Changed == 1u && summary.Failed == 0u);
		const fs::path cooked = output / "cooked";
		CHECK(fs::exists(cooked / "models" / "tests" / "D5Fixture.wmodel"));
		CHECK(!fs::exists(cooked / "models" / "tests" / "materials" / "D5Fixture_Tex.wmat"));
		Asset::WModelData model;
		std::string error;
		CHECK(Asset::WModelIO::ReadFile((cooked / "models" / "tests" / "D5Fixture.wmodel").string(),
			model, &error));
		CHECK(model.Meta.SourcePath == "models/tests/D5Fixture.gltf");
		CHECK(model.MaterialSlots.size() == 2u);
		CHECK(model.MaterialSlots[0].empty() && model.MaterialSlots[1].empty());
		for (const Asset::WModelSubmesh& submesh : model.Submeshes)
			CHECK(submesh.MaterialSlot == -1);
		fs::remove_all(root);
	}

	void DestinationLayoutAndReuse()
	{
		const fs::path root = TestRoot() / "destination";
		fs::remove_all(root);
		fs::create_directories(root);
		const fs::path fixture = fs::path(WLD_TEST_ASSETPATH) / "models" / "tests" / "D5Fixture.gltf";
		CHECK(fs::exists(fixture));

		Asset::GltfImportResult first;
		std::string error;
		CHECK(Asset::GltfImporter::ImportFile(fixture.string(), root.string(), &first, &error,
			"models/props"));
		CHECK(error.empty());
		CHECK(first.WModelPath == "models/props/D5Fixture.wmodel");
		CHECK(fs::exists(root / first.WModelPath));
		CHECK(first.MaterialPaths[0] == "models/props/materials/D5Fixture_Tex.wmat");
		CHECK(first.TexturePaths[0] == "models/props/textures/D5Fixture_0.png");
		const size_t materialCountAfterFirst = static_cast<size_t>(
			std::distance(fs::directory_iterator(root / "models" / "props" / "materials"),
				fs::directory_iterator()));

		Asset::GltfImportResult second;
		CHECK(Asset::GltfImporter::ImportFile(fixture.string(), root.string(), &second, &error,
			"models/props"));
		CHECK(error.empty());
		CHECK(second.MaterialPaths == first.MaterialPaths);
		CHECK(second.TexturePaths == first.TexturePaths);
		const size_t materialCountAfterSecond = static_cast<size_t>(
			std::distance(fs::directory_iterator(root / "models" / "props" / "materials"),
				fs::directory_iterator()));
		CHECK(materialCountAfterSecond == materialCountAfterFirst);
		fs::remove_all(root);
	}

	void CookDatabaseTracksSettingsDependency()
	{
		const fs::path root = TestRoot() / "cook-db";
		fs::remove_all(root);
		fs::create_directories(root);
		const fs::path content = root / "content";
		CopyFixture(content);
		const fs::path output = root / "out";
		RunCook(content, root, output);

		{
			Asset::GltfImportBytesResult bytes;
			std::string importError;
			Asset::GltfImportMetadata metadata;
			metadata.ImporterVersion = 1;
			metadata.SettingsHash = Asset::ModelImportSettings::Hash(Asset::ModelImportSettings::Default());
			metadata.LogicalModelPath.clear();
			metadata.SourceLogicalPath = "models/tests/D5Fixture.gltf";
			CHECK(Asset::GltfImporter::ImportAsBytes(
				(content / "models" / "tests" / "D5Fixture.gltf").string(),
				Asset::ModelImportSettings::Default(), metadata, &bytes, &importError));
			CHECK(importError.empty());
			for (size_t index = 0; index + 1 < bytes.Outputs.size(); ++index)
			{
				const std::string& path = bytes.Outputs[index].LogicalPath;
				CHECK(path.rfind("models/tests/textures/", 0) == 0
					|| path.rfind("models/tests/materials/", 0) == 0);
			}
			CHECK(bytes.Outputs.back().LogicalPath == "models/tests/D5Fixture.wmodel");
		}

		std::string parseError;
		const std::optional<Wui::JsonValue> database =
			Wui::JsonValue::Parse(ReadText(output / "cook.db.json"), &parseError);
		CHECK(database.has_value());
		const Wui::JsonValue* entries = database->Find("entries");
		CHECK(entries != nullptr && entries->type == Wui::JsonValue::Type::Array);
		bool hasSource = false;
		for (const Wui::JsonValue& entry : entries->Array)
		{
			const Wui::JsonValue* path = entry.Find("path");
			CHECK(path != nullptr);
			if (path->AsString() == "models/tests/D5Fixture.gltf")
				hasSource = true;
			CHECK(path->AsString() != "models/tests/D5Fixture.wmodel");
		}
		CHECK(hasSource);
		fs::remove_all(root);
	}

	void UnsupportedRequiredExtensionHardFails()
	{
		const fs::path root = TestRoot() / "unsupported";
		fs::remove_all(root);
		fs::create_directories(root);
		const fs::path extensionPath = root / "draco.gltf";
		const std::string extensionJson =
			"{\"asset\":{\"version\":\"2.0\"},"
			"\"extensionsRequired\":[\"KHR_draco_mesh_compression\"],"
			"\"scene\":0,\"scenes\":[{\"nodes\":[0]}],"
			"\"nodes\":[{\"name\":\"Root\",\"mesh\":0}],"
			"\"meshes\":[{\"name\":\"M\",\"primitives\":[{\"attributes\":{\"POSITION\":0}}]}],"
			"\"accessors\":[{\"componentType\":5126,\"count\":3,\"type\":\"VEC3\"}],"
			"\"buffers\":[{\"byteLength\":36}]}";
		{
			std::ofstream file(extensionPath, std::ios::binary | std::ios::trunc);
			file << extensionJson;
		}
		Asset::GltfImportResult result;
		std::string error;
		CHECK(!Asset::GltfImporter::ImportFile(extensionPath.string(), root.string(), &result, &error));
		CHECK(Contains(error, "unsupported required extension"));
		CHECK(Contains(error, "KHR_draco_mesh_compression"));

		CHECK(!Asset::GltfImporter::ImportFile((root / "missing.gltf").string(), root.string(), &result, &error));
		CHECK(!error.empty());
		fs::remove_all(root);
	}

	void MeshIndexSchemaRoundTrip()
	{
		static WorldContext context;
		const Schema::TypeSchema* schema = context.Schemas().Find("World::MeshRendererComponent");
		CHECK(schema != nullptr);
		const Schema::FieldSchema* field = FindField(*schema, "MeshIndex");
		CHECK(field != nullptr);
		CHECK(field->K == Schema::Kind::Int32);
		CHECK(std::holds_alternative<int32_t>(field->Default));
		CHECK(std::get<int32_t>(field->Default) == 0);

		MeshRendererComponent component;
		field->Set(&component, Schema::Value(int32_t(7)));
		CHECK(component.MeshIndex == 7);
		CHECK(std::get<int32_t>(field->Get(&component)) == 7);

		const fs::path root = TestRoot() / "schema";
		fs::remove_all(root);
		fs::create_directories(root);
		const fs::path scenePath = root / "MeshIndexRoundTrip.wd";
		auto source = CreateRef<Scene>(context);
		{
			entt::registry& registry = source->GetRegistry();
			const entt::entity handle = registry.create();
			registry.emplace<UUIDComponent>(handle, UUID());
			registry.emplace<TagComponent>(handle, "Model");
			registry.emplace<TransformComponent>(handle);
			MeshRendererComponent renderer;
			renderer.Mesh = AssetRef { StringPool::Get().InternPath("models/D5Fixture.wmodel"), AssetId() };
			renderer.MeshIndex = 3;
			registry.emplace<MeshRendererComponent>(handle, renderer);
		}
		{
			SceneSerializer serializer(source);
			CHECK(serializer.Serialize(scenePath.string()));
		}
		auto loaded = CreateRef<Scene>(context);
		{
			SceneSerializer serializer(loaded);
			CHECK(serializer.Deserialize(scenePath.string()));
		}
		{
			entt::registry& registry = loaded->GetRegistry();
			const auto view = registry.view<MeshRendererComponent>();
			CHECK(view.size() == 1u);
			const MeshRendererComponent& restored = registry.get<MeshRendererComponent>(*view.begin());
			CHECK(restored.MeshIndex == 3);
			CHECK(StringPool::Get().PathOf(restored.Mesh.Path) == "models/D5Fixture.wmodel");
		}
		fs::remove_all(root);

		const fs::path stub = fs::path(WLD_TEST_ASSETPATH) / "scripts" / "intermediate" / "WorldEngineAPI.luau";
		CHECK(fs::exists(stub));
		const std::string stubText = ReadText(stub);
		CHECK(Contains(stubText, "MeshRenderer"));
		CHECK(Contains(stubText, "MeshIndex"));
	}

	// ---------------------------------------------------------------------------------------------
	// ---------------------------------------------------------------------------------------------

	size_t FindBytes(const std::vector<uint8_t>& bytes, const char* needle)
	{
		const size_t length = std::strlen(needle);
		if (length == 0u || bytes.size() < length)
			return std::string::npos;
		for (size_t offset = 0; offset + length <= bytes.size(); ++offset)
			if (std::memcmp(bytes.data() + offset, needle, length) == 0)
				return offset;
		return std::string::npos;
	}

	Asset::WModelData MakeSkinnedModel()
	{
		Asset::WModelData data = MakeSmallModel();
		data.VertexLayoutId = Asset::WModelIO::kVertexLayoutSkinned;
		data.SkinVertices = {
			{ { 0.0f, 1.0f, 0.0f, 0.0f }, { 1.0f, 0.0f, 0.0f, 0.0f } },
			{ { 0.0f, 1.0f, 0.0f, 0.0f }, { 0.5f, 0.5f, 0.0f, 0.0f } },
			{ { 1.0f, 0.0f, 0.0f, 0.0f }, { 0.0f, 1.0f, 0.0f, 0.0f } },
			{ { 1.0f, 1.0f, 0.0f, 0.0f }, { 0.25f, 0.75f, 0.0f, 0.0f } },
		};
		CHECK(data.SkinVertices.size() == data.Vertices.size());
		data.Meshes[0].SkinIndex = 0;

		Asset::WModelSkin skin;
		skin.Name = "SkinJointLimitProbe";
		skin.JointNames = { "Hips", "Spine" };
		skin.JointNodes = { 0u, 1u };
		skin.JointParents = { -1, 0 };
		glm::mat4 spineBind(1.0f);
		spineBind[3][1] = 1.0f;
		skin.InverseBindMatrices = { glm::mat4(1.0f), spineBind };
		skin.BindTranslations = { glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f) };
		skin.BindRotations = { glm::quat(1.0f, 0.0f, 0.0f, 0.0f),
			glm::quat(0.70710678f, 0.0f, 0.70710678f, 0.0f) };
		skin.BindScales = { glm::vec3(1.0f), glm::vec3(2.0f, 2.0f, 2.0f) };
		data.Skins = { skin };

		Asset::WModelAnimationChannel translation;
		translation.TargetNode = 1;
		translation.Path = Asset::WModelIO::WModelAnimationPath::Translation;
		translation.Keys = {
			{ 0.0f, { 0.0f, 0.0f, 0.0f, 0.0f } },
			{ 1.0f, { 0.0f, 1.0f, 0.0f, 0.0f } },
			{ 2.0f, { 0.0f, 2.0f, 0.0f, 0.0f } },
		};
		Asset::WModelAnimationChannel rotation;
		rotation.TargetNode = 0;
		rotation.Path = Asset::WModelIO::WModelAnimationPath::Rotation;
		rotation.Keys = {
			{ 0.0f, { 0.0f, 0.0f, 0.0f, 1.0f } },
			{ 0.5f, { 0.0f, 0.38268343f, 0.0f, 0.92387953f } },
			{ 1.0f, { 0.0f, 0.70710678f, 0.0f, 0.70710678f } },
		};
		Asset::WModelAnimation clip;
		clip.Name = "Wave";
		clip.Duration = 2.0f;
		clip.Channels = { translation, rotation };
		data.Animations = { clip };
		return data;
	}

	void WModelV4SkinnedRoundTripIsComplete()
	{
		const Asset::WModelData source = MakeSkinnedModel();
		CHECK(source.VertexLayoutId == Asset::WModelIO::kVertexLayoutSkinned);

		const std::vector<uint8_t> first = Asset::WModelIO::Serialize(source);
		const std::vector<uint8_t> second = Asset::WModelIO::Serialize(source);
		CHECK(first == second);
		CHECK(first.size() > 64u);
		CHECK(first[4] == static_cast<uint8_t>(Asset::WModelIO::kFormatVersion));
		CHECK(first[5] == 0u && first[6] == 0u && first[7] == 0u);

		Asset::WModelData loaded;
		std::string error = "not cleared";
		CHECK(Asset::WModelIO::Parse(first.data(), first.size(), loaded, &error));
		CHECK(error.empty());
		CHECK(loaded.VertexLayoutId == source.VertexLayoutId);
		CHECK(loaded.Meta.Valid);
		CHECK(loaded.Meta.SourceFingerprint == source.Meta.SourceFingerprint);
		CHECK(loaded.Meta.SettingsHash == source.Meta.SettingsHash);
		CHECK(loaded.Meta.SourcePath == source.Meta.SourcePath);
		CHECK(loaded.Vertices.size() == source.Vertices.size());
		CHECK(loaded.SkinVertices.size() == source.SkinVertices.size());
		for (size_t index = 0; index < source.Vertices.size(); ++index)
		{
			CHECK(std::memcmp(&loaded.Vertices[index], &source.Vertices[index],
				sizeof(Asset::WModelVertex)) == 0);
			CHECK(std::memcmp(&loaded.SkinVertices[index], &source.SkinVertices[index],
				sizeof(Asset::WModelSkinVertex)) == 0);
		}
		CHECK(loaded.Indices == source.Indices);
		CHECK(loaded.Meshes.size() == source.Meshes.size());
		for (size_t index = 0; index < source.Meshes.size(); ++index)
			CHECK(loaded.Meshes[index].SkinIndex == source.Meshes[index].SkinIndex);
		CHECK(loaded.MaterialSlots == source.MaterialSlots);

		CHECK(loaded.Skins.size() == 1u);
		const Asset::WModelSkin& skin = loaded.Skins[0];
		const Asset::WModelSkin& sourceSkin = source.Skins[0];
		CHECK(skin.Name == sourceSkin.Name);
		CHECK(skin.JointNames == sourceSkin.JointNames);
		CHECK(skin.JointNodes == sourceSkin.JointNodes);
		CHECK(skin.JointParents == sourceSkin.JointParents);
		CHECK(skin.InverseBindMatrices.size() == sourceSkin.InverseBindMatrices.size());
		CHECK(skin.BindTranslations.size() == sourceSkin.BindTranslations.size());
		CHECK(skin.BindRotations.size() == sourceSkin.BindRotations.size());
		CHECK(skin.BindScales.size() == sourceSkin.BindScales.size());
		for (size_t joint = 0; joint < sourceSkin.JointNames.size(); ++joint)
		{
			for (int column = 0; column < 4; ++column)
				for (int row = 0; row < 4; ++row)
					CHECK(Nearly(skin.InverseBindMatrices[joint][column][row],
						sourceSkin.InverseBindMatrices[joint][column][row]));
			CHECK(NearlyVec3(skin.BindTranslations[joint], sourceSkin.BindTranslations[joint]));
			CHECK(Nearly(skin.BindRotations[joint].x, sourceSkin.BindRotations[joint].x));
			CHECK(Nearly(skin.BindRotations[joint].y, sourceSkin.BindRotations[joint].y));
			CHECK(Nearly(skin.BindRotations[joint].z, sourceSkin.BindRotations[joint].z));
			CHECK(Nearly(skin.BindRotations[joint].w, sourceSkin.BindRotations[joint].w));
			CHECK(NearlyVec3(skin.BindScales[joint], sourceSkin.BindScales[joint]));
		}

		CHECK(loaded.Animations.size() == 1u);
		const Asset::WModelAnimation& clip = loaded.Animations[0];
		const Asset::WModelAnimation& sourceClip = source.Animations[0];
		CHECK(clip.Name == sourceClip.Name);
		CHECK(Nearly(clip.Duration, sourceClip.Duration));
		CHECK(clip.Channels.size() == sourceClip.Channels.size());
		for (size_t channelIndex = 0; channelIndex < sourceClip.Channels.size(); ++channelIndex)
		{
			const Asset::WModelAnimationChannel& channel = clip.Channels[channelIndex];
			const Asset::WModelAnimationChannel& sourceChannel = sourceClip.Channels[channelIndex];
			CHECK(channel.TargetNode == sourceChannel.TargetNode);
			CHECK(channel.Path == sourceChannel.Path);
			CHECK(channel.Keys.size() == sourceChannel.Keys.size());
			for (size_t keyIndex = 0; keyIndex < sourceChannel.Keys.size(); ++keyIndex)
			{
				CHECK(Nearly(channel.Keys[keyIndex].Time, sourceChannel.Keys[keyIndex].Time));
				for (int component = 0; component < 4; ++component)
					CHECK(Nearly(channel.Keys[keyIndex].Value[component],
						sourceChannel.Keys[keyIndex].Value[component]));
			}
		}
		CHECK(Asset::WModelIO::Serialize(loaded) == first);
	}

	void WModelV4VertexLayoutsAndSkinIndex()
	{
		CHECK(Asset::WModelIO::GetVertexStride(1u) == 32u);
		CHECK(Asset::WModelIO::GetVertexStride(2u) == 64u);
		CHECK(Asset::WModelIO::GetVertexStride(0u) == 0u);
		CHECK(Asset::WModelIO::GetVertexStride(3u) == 0u);

		const Asset::WModelData plain = MakeSmallModel();
		CHECK(plain.VertexLayoutId == Asset::WModelIO::kVertexLayoutStandard);
		CHECK(plain.SkinVertices.empty());
		const std::vector<uint8_t> plainBytes = Asset::WModelIO::Serialize(plain);
		Asset::WModelData plainLoaded;
		std::string error;
		CHECK(Asset::WModelIO::Parse(plainBytes.data(), plainBytes.size(), plainLoaded, &error));
		CHECK(error.empty());
		CHECK(plainLoaded.Meshes.size() == 1u);
		CHECK(plainLoaded.Meshes[0].SkinIndex == -1);
		CHECK(plainLoaded.SkinVertices.empty());
		CHECK(plainLoaded.Skins.empty());
		CHECK(plainLoaded.Animations.empty());

		Asset::WModelData skinned = MakeSmallModel();
		skinned.VertexLayoutId = Asset::WModelIO::kVertexLayoutSkinned;
		skinned.SkinVertices.assign(skinned.Vertices.size(), Asset::WModelSkinVertex {});
		const std::vector<uint8_t> skinnedBytes = Asset::WModelIO::Serialize(skinned);
		CHECK(skinnedBytes.size() == plainBytes.size() + skinned.Vertices.size() * 32u);

		const Asset::WModelData source = MakeSkinnedModel();
		const std::vector<uint8_t> bytes = Asset::WModelIO::Serialize(source);
		Asset::WModelData loaded;
		CHECK(Asset::WModelIO::Parse(bytes.data(), bytes.size(), loaded, &error));
		CHECK(error.empty());
		CHECK(loaded.Meshes.size() == 1u);
		CHECK(loaded.Meshes[0].SkinIndex == 0);
		CHECK(loaded.Skins.size() == 1u);
	}

	void WModelV4RejectsLegacyAndCorruptSkinData()
	{
		const Asset::WModelData source = MakeSkinnedModel();
		const std::vector<uint8_t> bytes = Asset::WModelIO::Serialize(source);
		CHECK(bytes.size() > 64u);

		const auto parseFailure = [](const std::vector<uint8_t>& content)
		{
			Asset::WModelData loaded;
			std::string error;
			const bool ok = Asset::WModelIO::Parse(content.data(), content.size(), loaded, &error);
			CHECK(!ok);
			CHECK(!error.empty());
			return error;
		};

		{
			std::vector<uint8_t> version3 = bytes;
			version3[4] = 3;
			version3[5] = 0;
			version3[6] = 0;
			version3[7] = 0;
			const std::string error = parseFailure(version3);
			CHECK(Contains(error, "version 3"));
			CHECK(Contains(error, "re-import"));
		}
		{
			std::vector<uint8_t> badLayout = bytes;
			badLayout[12] = 3;
			badLayout[13] = 0;
			badLayout[14] = 0;
			badLayout[15] = 0;
			const std::string error = parseFailure(badLayout);
			CHECK(Contains(error, "vertex layout id 3"));
		}
		{
			const size_t nameOffset = FindBytes(bytes, "SkinJointLimitProbe");
			CHECK(nameOffset != std::string::npos);
			CHECK(nameOffset >= 4u);
			const size_t skinBlockStart = nameOffset - 4u;
			std::vector<uint8_t> truncated(bytes.data(), bytes.data() + skinBlockStart + 40u);
			const std::string error = parseFailure(truncated);
			CHECK(Contains(error, "truncated"));
			CHECK(Contains(error, "skin"));
		}
		{
			const size_t nameOffset = FindBytes(bytes, "SkinJointLimitProbe");
			CHECK(nameOffset != std::string::npos);
			const size_t jointCountOffset = nameOffset + std::strlen("SkinJointLimitProbe");
			CHECK(jointCountOffset + 4u <= bytes.size());
			std::vector<uint8_t> tooManyJoints = bytes;
			tooManyJoints[jointCountOffset] = 129;
			tooManyJoints[jointCountOffset + 1u] = 0;
			tooManyJoints[jointCountOffset + 2u] = 0;
			tooManyJoints[jointCountOffset + 3u] = 0;
			const std::string error = parseFailure(tooManyJoints);
			CHECK(Contains(error, "jointCount"));
			CHECK(Contains(error, "128"));
		}
		{
			Asset::WModelData missingSkinVertices = MakeSkinnedModel();
			missingSkinVertices.SkinVertices.clear();
			std::string error;
			CHECK(!Asset::WModelIO::WriteFile((TestRoot() / "missing-skin-vertices.wmodel").string(),
				missingSkinVertices, &error));
			CHECK(Contains(error, "joints/weights"));

			Asset::WModelData straySkinVertices = MakeSmallModel();
			straySkinVertices.SkinVertices.assign(1u, Asset::WModelSkinVertex {});
			CHECK(!Asset::WModelIO::WriteFile((TestRoot() / "stray-skin-vertices.wmodel").string(),
				straySkinVertices, &error));
			CHECK(Contains(error, "does not carry joints/weights"));
		}
	}

	// ---------------------------------------------------------------------------------------------
	// ---------------------------------------------------------------------------------------------

	void WModelV4JointNodesMapJointSetToNodes()
	{
		const Asset::WModelData source = MakeSkinnedModel();
		const std::vector<uint8_t> bytes = Asset::WModelIO::Serialize(source);
		CHECK(bytes.size() > 64u);

		const size_t nameOffset = FindBytes(bytes, "SkinJointLimitProbe");
		CHECK(nameOffset != std::string::npos);
		const size_t jointCountOffset = nameOffset + std::strlen("SkinJointLimitProbe");
		const size_t jointNodesOffset = jointCountOffset + 4u + (4u + 4u) + (4u + 5u);
		CHECK(jointNodesOffset + 8u <= bytes.size());
		CHECK(bytes[jointNodesOffset] == 0u && bytes[jointNodesOffset + 1u] == 0u
			&& bytes[jointNodesOffset + 2u] == 0u && bytes[jointNodesOffset + 3u] == 0u);
		CHECK(bytes[jointNodesOffset + 4u] == 1u && bytes[jointNodesOffset + 5u] == 0u
			&& bytes[jointNodesOffset + 6u] == 0u && bytes[jointNodesOffset + 7u] == 0u);

		std::vector<uint8_t> swapped = bytes;
		swapped[jointNodesOffset] = 1u;
		swapped[jointNodesOffset + 4u] = 0u;
		Asset::WModelData swappedLoaded;
		std::string error;
		CHECK(Asset::WModelIO::Parse(swapped.data(), swapped.size(), swappedLoaded, &error));
		CHECK(error.empty());
		CHECK(swappedLoaded.Skins.size() == 1u);
		CHECK(swappedLoaded.Skins[0].JointNodes.size() == 2u);
		CHECK(swappedLoaded.Skins[0].JointNodes[0] == 1u);
		CHECK(swappedLoaded.Skins[0].JointNodes[1] == 0u);

		{
			Asset::WModelData shortJoints = MakeSkinnedModel();
			shortJoints.Skins[0].JointNodes.resize(1u);
			std::string writeError;
			CHECK(!Asset::WModelIO::WriteFile((TestRoot() / "joint-nodes-short.wmodel").string(),
				shortJoints, &writeError));
			CHECK(Contains(writeError, "JointNodes"));
		}
		{
			std::vector<uint8_t> badNode = bytes;
			badNode[jointNodesOffset + 4u] = 2u;
			Asset::WModelData rejected;
			std::string parseError;
			CHECK(!Asset::WModelIO::Parse(badNode.data(), badNode.size(), rejected, &parseError));
			CHECK(Contains(parseError, "node"));
			CHECK(Contains(parseError, "nodeCount"));
		}
	}

	// ---------------------------------------------------------------------------------------------
	// ---------------------------------------------------------------------------------------------

	bool ImportSkinFixture(const fs::path& root, const Asset::ModelImportSettings& settings,
		Asset::GltfImportBytesResult& bytes, Asset::WModelData& model, std::string& error)
	{
		const fs::path fixture = fs::path(WLD_TEST_ASSETPATH) / "models" / "tests" / "D5SkinFixture.gltf";
		if (!fs::exists(fixture))
		{
			error = "fixture not found: " + fixture.string();
			return false;
		}
		Asset::GltfImportMetadata metadata;
		metadata.ImporterVersion = 1;
		metadata.SettingsHash = Asset::ModelImportSettings::Hash(settings);
		metadata.UpAxis = settings.UpAxis;
		metadata.Scale = settings.Scale;
		metadata.DestinationLogicalDir = "models/tests";
		metadata.SourceLogicalPath = "models/tests/D5SkinFixture.gltf";
		if (!Asset::GltfImporter::ImportAsBytes(fixture.string(), settings, metadata, &bytes, &error))
			return false;
		CHECK(bytes.Outputs.size() == 1u);
		CHECK(bytes.Outputs.back().LogicalPath == "models/tests/D5SkinFixture.wmodel");
		(void)root;
		return Asset::WModelIO::Parse(bytes.Outputs.back().Data.data(),
			bytes.Outputs.back().Data.size(), model, &error);
	}

	void GltfSkinFixtureImports()
	{
		const fs::path root = TestRoot() / "skin-fixture";
		fs::remove_all(root);
		fs::create_directories(root);

		Asset::GltfImportBytesResult bytes;
		Asset::WModelData model;
		std::string error;
		const auto settings = Asset::ModelImportSettings::Default();
		CHECK(ImportSkinFixture(root, settings, bytes, model, error));
		CHECK(error.empty());
		for (const std::string& warning : bytes.Summary.Warnings)
			CHECK(!Contains(warning, "weights"));

		CHECK(model.VertexLayoutId == Asset::WModelIO::kVertexLayoutSkinned);
		CHECK(model.Vertices.size() == 3u);
		CHECK(model.SkinVertices.size() == model.Vertices.size());
		CHECK(NearlyVec3(glm::vec3(model.SkinVertices[0].Joints.x, model.SkinVertices[0].Joints.y,
			model.SkinVertices[0].Joints.z), glm::vec3(0.0f, 1.0f, 0.0f)));
		CHECK(Nearly(model.SkinVertices[0].Joints.w, 0.0f));
		CHECK(Nearly(model.SkinVertices[0].Weights.x, 191.0f / 255.0f, 1e-6f));
		CHECK(Nearly(model.SkinVertices[0].Weights.y, 64.0f / 255.0f, 1e-6f));
		CHECK(Nearly(model.SkinVertices[1].Joints.x, 1.0f));
		CHECK(Nearly(model.SkinVertices[1].Joints.y, 0.0f));
		CHECK(Nearly(model.SkinVertices[1].Weights.x, 64.0f / 255.0f, 1e-6f));
		CHECK(Nearly(model.SkinVertices[1].Weights.y, 191.0f / 255.0f, 1e-6f));
		CHECK(Nearly(model.SkinVertices[2].Joints.x, 0.0f));
		CHECK(Nearly(model.SkinVertices[2].Weights.x, 1.0f, 1e-6f));

		CHECK(model.Meshes.size() == 1u);
		CHECK(model.Meshes[0].SkinIndex == 0);

		CHECK(model.Skins.size() == 1u);
		const Asset::WModelSkin& skin = model.Skins[0];
		CHECK(skin.Name == "TwoBoneSkin");
		CHECK(skin.JointNames.size() == 2u);
		CHECK(skin.JointNames[0] == "UpperArm");
		CHECK(skin.JointNames[1] == "Forearm");
		CHECK(skin.JointParents.size() == 2u);
		CHECK(skin.JointParents[0] == -1);
		CHECK(skin.JointParents[1] == 0);
		CHECK(skin.JointNodes.size() == 2u);
		CHECK(skin.JointNodes[0] == 1u);
		CHECK(skin.JointNodes[1] == 2u);
		CHECK(skin.InverseBindMatrices.size() == 2u);
		const glm::mat4 identity(1.0f);
		for (int column = 0; column < 4; ++column)
			for (int row = 0; row < 4; ++row)
				CHECK(Nearly(skin.InverseBindMatrices[0][column][row],
					identity[column][row]));
		CHECK(Nearly(skin.InverseBindMatrices[1][3][1], 1.0f));
		CHECK(skin.BindTranslations.size() == 2u);
		CHECK(NearlyVec3(skin.BindTranslations[0], glm::vec3(0.0f, 1.0f, 0.0f)));
		CHECK(NearlyVec3(skin.BindTranslations[1], glm::vec3(0.0f, 0.5f, 0.0f)));
		CHECK(skin.BindRotations.size() == 2u);
		CHECK(skin.BindScales.size() == 2u);
		CHECK(NearlyVec3(skin.BindScales[0], glm::vec3(1.0f)));

		CHECK(model.Animations.size() == 1u);
		const Asset::WModelAnimation& clip = model.Animations[0];
		CHECK(clip.Name == "Move");
		CHECK(Nearly(clip.Duration, 1.0f, 1e-5f));
		CHECK(clip.Channels.size() == 2u);
		const Asset::WModelAnimationChannel& translation = clip.Channels[0];
		CHECK(translation.TargetNode == 1u);
		CHECK(translation.Path == Asset::WModelIO::WModelAnimationPath::Translation);
		CHECK(translation.Keys.size() == 31u);
		CHECK(Nearly(translation.Keys.front().Time, 0.0f));
		CHECK(Nearly(translation.Keys.back().Time, 1.0f, 1e-5f));
		CHECK(NearlyVec3(glm::vec3(translation.Keys.front().Value), glm::vec3(0.0f)));
		CHECK(Nearly(translation.Keys.back().Value.y, 1.0f, 1e-5f));
		const float oneThird = 1.0f / 3.0f;
		CHECK(Nearly(translation.Keys[10].Time, oneThird, 1e-5f));
		CHECK(Nearly(translation.Keys[10].Value.y, oneThird, 1e-5f));
		const Asset::WModelAnimationChannel& rotation = clip.Channels[1];
		CHECK(rotation.TargetNode == 2u);
		CHECK(rotation.Path == Asset::WModelIO::WModelAnimationPath::Rotation);
		CHECK(rotation.Keys.size() == 31u);
		CHECK(Nearly(rotation.Keys.front().Value.w, 1.0f, 1e-5f));
		CHECK(Nearly(rotation.Keys[15].Time, 0.5f, 1e-5f));
		CHECK(Nearly(rotation.Keys[15].Value.y, std::sin(glm::radians(45.0f) * 0.5f), 1e-4f));
		CHECK(Nearly(rotation.Keys[15].Value.w, std::cos(glm::radians(45.0f) * 0.5f), 1e-4f));
		CHECK(Nearly(rotation.Keys.back().Value.y, 0.70710678f, 1e-4f));
		CHECK(Nearly(rotation.Keys.back().Value.w, 0.70710678f, 1e-4f));

		fs::remove_all(root);
	}

	void GltfSkinImportCanBeDisabled()
	{
		const fs::path root = TestRoot() / "skin-disabled";
		fs::remove_all(root);
		fs::create_directories(root);

		Asset::ModelImportSettings settings = Asset::ModelImportSettings::Default();
		settings.ImportSkins = false;
		Asset::GltfImportBytesResult bytes;
		Asset::WModelData model;
		std::string error;
		CHECK(ImportSkinFixture(root, settings, bytes, model, error));
		CHECK(error.empty());

		CHECK(model.VertexLayoutId == Asset::WModelIO::kVertexLayoutStandard);
		CHECK(model.SkinVertices.empty());
		CHECK(model.Skins.empty());
		CHECK(model.Vertices.size() == 3u);
		CHECK(model.Meshes.size() == 1u);
		CHECK(model.Meshes[0].SkinIndex == -1);
		bool hasWarning = false;
		for (const std::string& warning : bytes.Summary.Warnings)
			if (Contains(warning, "importSkins")) hasWarning = true;
		CHECK(hasWarning);
		CHECK(model.Animations.size() == 1u);
		CHECK(model.Animations[0].Channels.size() == 2u);
		CHECK(model.Animations[0].Channels[0].Keys.size() == 31u);

		fs::remove_all(root);
	}

	void GltfAnimationSampleRateIsBaked()
	{
		const fs::path root = TestRoot() / "skin-sample-rate";
		fs::remove_all(root);
		fs::create_directories(root);

		Asset::ModelImportSettings slow = Asset::ModelImportSettings::Default();
		slow.AnimationSampleRate = 10.0f;
		CHECK(Asset::ModelImportSettings::Hash(slow)
			!= Asset::ModelImportSettings::Hash(Asset::ModelImportSettings::Default()));
		Asset::GltfImportBytesResult bytes;
		Asset::WModelData model;
		std::string error;
		CHECK(ImportSkinFixture(root, slow, bytes, model, error));
		CHECK(error.empty());
		CHECK(model.Animations.size() == 1u);
		CHECK(model.Animations[0].Channels.size() == 2u);
		CHECK(model.Animations[0].Channels[0].Keys.size() == 11u);
		CHECK(model.Animations[0].Channels[1].Keys.size() == 11u);
		CHECK(Nearly(model.Animations[0].Channels[0].Keys.back().Time, 1.0f, 1e-5f));
		CHECK(Nearly(model.Animations[0].Duration, 1.0f, 1e-5f));

		Asset::ModelImportSettings noAnimations = Asset::ModelImportSettings::Default();
		noAnimations.ImportAnimations = false;
		Asset::GltfImportBytesResult noAnimationBytes;
		Asset::WModelData noAnimationModel;
		CHECK(ImportSkinFixture(root, noAnimations, noAnimationBytes, noAnimationModel, error));
		CHECK(noAnimationModel.Animations.empty());
		CHECK(noAnimationModel.Skins.size() == 1u);

		fs::remove_all(root);
	}
}

int main(int argc, char** argv)
{
	try
	{
		std::setvbuf(stdout, nullptr, _IONBF, 0);
		std::error_code cleanupEc;
		std::filesystem::remove_all(TestRoot(), cleanupEc);

		// WorldModelTests --import <source.gltf> <outputRoot>
		if (argc == 4 && std::string(argv[1]) == "--import")
		{
			using namespace World;
			const std::string sourcePath = argv[2];
			const std::string outputRoot = argv[3];
			Asset::GltfImportResult result;
			std::string error;
			if (!Asset::GltfImporter::ImportFile(sourcePath, outputRoot, &result, &error))
			{
				std::fprintf(stderr, "[import] failed: %s\n", error.c_str());
				return 1;
			}
			std::printf("[import] source=%s output=%s\n", sourcePath.c_str(), outputRoot.c_str());
			std::printf("[import] model=%s vertices=%u indices=%u meshes=%u submeshes=%u nodes=%u materials=%u\n",
				result.WModelPath.c_str(), result.VertexCount, result.IndexCount, result.MeshCount,
				result.SubmeshCount, result.NodeCount, result.MaterialSlotCount);
			for (const std::string& material : result.MaterialPaths)
				std::printf("[import] material=%s\n", material.c_str());
			for (const std::string& texture : result.TexturePaths)
				std::printf("[import] texture=%s\n", texture.c_str());
			for (const std::string& warning : result.Warnings)
				std::printf("[import] warning=%s\n", warning.c_str());

			const std::string wmodelPath = (std::filesystem::path(outputRoot) / result.WModelPath).string();
			const Ref<Mesh> mesh = Mesh::LoadWModel(wmodelPath, &error);
			if (!mesh)
			{
				std::fprintf(stderr, "[import] readback failed: %s\n", error.c_str());
				return 1;
			}
			std::printf("[import] readback bounds min=(%.3f,%.3f,%.3f) max=(%.3f,%.3f,%.3f) "
				"vertices=%u indices=%u submeshes=%zu nodes=%zu\n",
				mesh->GetBounds().Min.x, mesh->GetBounds().Min.y, mesh->GetBounds().Min.z,
				mesh->GetBounds().Max.x, mesh->GetBounds().Max.y, mesh->GetBounds().Max.z,
				mesh->GetVertexCount(), mesh->GetIndexCount(),
				mesh->GetSubmeshes().size(), mesh->GetNodes().size());
			std::printf("[import] OK\n");
			return 0;
		}

		const std::pair<const char*, void(*)()> tests[] = {
			{ "standard vertex layout is stride-32 position/normal/uv", StandardLayoutIsStable },
			{ ".wmodel round trip is complete and deterministic", WModelRoundTripIsDeterministic },
			{ ".wmodel rejects bad magic / version / truncation / out-of-range refs", WModelRejectsCorruptFiles },
			{ "glTF fixture imports (2 submeshes, embedded texture, nested nodes, face normals)", GltfFixtureImportsAndLoadsBack },
			{ "D5b import settings resolve (asset meta > project defaults) + hash covers fields", ModelImportSettingsResolve },
			{ "D5b glTF kernel bytes match ImportFile output + v2 meta contract", GltfImportKernelMatchesFileImport },
			{ "model node tree instantiates as entities (TRS / MeshIndex / hierarchy)", ModelInstanceBuildsNodeTree },
			{ "D5b cook fails on broken source with a readable error", CookFailsOnBrokenSource },
			{ "D5b cook produces .wmodel/.wmat from source-only project + incremental 0 changed", CookModelSourceProducesArtifacts },
			{ "D5b cook reacts to import default scale/upAxis changes with baked geometry", CookReactsToImportSettings },
			{ "D5b cook without exported materials leaves empty slots", CookWithoutMaterials },
			{ "D5b derived outputs are enumerable and ordered (model last)", CookDatabaseTracksSettingsDependency },
			{ "D10 destination folder layout + content-hash material/texture reuse", DestinationLayoutAndReuse },
			{ "unsupported required glTF extension (Draco) fails hard", UnsupportedRequiredExtensionHardFails },
			{ "MeshIndex schema round trip + committed Lua stub", MeshIndexSchemaRoundTrip },
			{ "D5c .wmodel v4 skin/animation round trip is complete and deterministic", WModelV4SkinnedRoundTripIsComplete },
			{ "D5c .wmodel v4 vertex strides (32/64/0) + MeshRange.SkinIndex round trip", WModelV4VertexLayoutsAndSkinIndex },
			{ "D5c .wmodel v4 rejects v3 bytes / truncated skins / jointCount 129", WModelV4RejectsLegacyAndCorruptSkinData },
			{ "D5c-3a .wmodel v4 JointNodes map the joint set to Nodes[] (wire position + bounds)", WModelV4JointNodesMapJointSetToNodes },
			{ "D5c-2 glTF skin fixture imports (skin/joints/weights/inverse bind + baked animation)", GltfSkinFixtureImports },
			{ "D5c-2 importSkins=false keeps the static layout + 1 warning", GltfSkinImportCanBeDisabled },
			{ "D5c-2 animationSampleRate participates in settingsHash and drives baked keys", GltfAnimationSampleRateIsBaked },
		};
		int failures = 0;
		for (const auto& [name, test] : tests)
		{
			try { test(); std::printf("[PASS] %s\n", name); }
			catch (const std::exception& error) { ++failures; std::fprintf(stderr, "[FAIL] %s: %s\n", name, error.what()); }
			catch (...) { ++failures; std::fprintf(stderr, "[FAIL] %s: unknown exception\n", name); }
		}
		if (failures == 0)
			std::printf("World.Model: all checks passed\n");
		else
			std::fprintf(stderr, "World.Model: %d group(s) failed\n", failures);
		return failures == 0 ? 0 : 1;
	}
	catch (const std::exception& error)
	{
		std::fprintf(stderr, "World.Model: fatal: %s\n", error.what());
		return 1;
	}
}
