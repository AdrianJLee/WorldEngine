//
#include "wldpch.h"

#include "World/Asset/BuiltinImporters.h"
#include "World/Asset/CookPipeline.h"
#include "World/Asset/GltfImporter.h"
#include "World/Asset/ObjImporter.h"
#include "World/Asset/ModelImportSettings.h"
#include "World/Asset/ProjectManifest.h"
#include "World/Asset/WModelIO.h"
#include "World/Asset/ModelExporter.h"
#include "World/Core/WorldContext.h"
#include "World/Gameplay/Prefab/ModelInstance.h"
#include "World/Renderer/Material.h"
#include "World/Renderer/Texture/TextureImportSettings.h"
#include "World/Renderer/MaterialLibrary.h"
#include "World/Utils/Paths.h"
#include "World/Renderer/Mesh.h"
#include "World/Renderer/AnimationSystem.h"
#include "World/Scene/Entity.h"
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
		CHECK(result.TexturePaths[0] == "models/textures/D5Fixture_0.wtex");
		bool hasNormalWarning = false;
		for (const std::string& warning : result.Warnings)
			if (Contains(warning, "NORMAL"))
				hasNormalWarning = true;
		CHECK(hasNormalWarning);

		const fs::path textureFile = root / result.TexturePaths[0];
		CHECK(fs::exists(textureFile));
		TextureAssetFile texAsset;
		std::string texError;
		CHECK(LoadTextureAssetFile(textureFile, texAsset, texError));
		CHECK(texAsset.Settings.Usage == TextureUsage::Color);
		CHECK(texAsset.Settings.Identity.IsValid());
		CHECK(texAsset.Payload.size() == 69u);
		const uint8_t pngSignature[8] = { 0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A };
		CHECK(std::memcmp(texAsset.Payload.data(), pngSignature, sizeof(pngSignature)) == 0);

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
		CHECK(fs::exists(cooked / "models" / "tests" / "textures" / "D5Fixture_0.wtex"));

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
			CHECK(desc.AlbedoTexture == "models/tests/textures/D5Fixture_0.wtex");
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
		CHECK(first.TexturePaths[0] == "models/props/textures/D5Fixture_0.wtex");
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
			tooManyJoints[jointCountOffset] = 1;
			tooManyJoints[jointCountOffset + 1u] = 1; // 257 > 256
			tooManyJoints[jointCountOffset + 2u] = 0;
			tooManyJoints[jointCountOffset + 3u] = 0;
			const std::string error = parseFailure(tooManyJoints);
			CHECK(Contains(error, "jointCount"));
			CHECK(Contains(error, "256"));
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

	void RealMannequinReadMetadataMatchesReadFile()
	{
		const fs::path mannequinPath = fs::path("Engine/content/models/characters/mannequin.wmodel");
		CHECK(fs::exists(mannequinPath));
		Asset::WModelData full;
		Asset::WModelData meta;
		std::string fullErr;
		std::string metaErr;
		CHECK(Asset::WModelIO::ReadFile(mannequinPath.string(), full, &fullErr));
		CHECK(Asset::WModelIO::ReadMetadata(mannequinPath.string(), meta, &metaErr));
		CHECK(meta.Vertices.empty());
		CHECK(meta.SkinVertices.empty());
		CHECK(meta.Indices.empty());
		CHECK(meta.Bounds.Min == full.Bounds.Min);
		CHECK(meta.Bounds.Max == full.Bounds.Max);
		CHECK(meta.MaterialSlots == full.MaterialSlots);
		CHECK(meta.Submeshes.size() == full.Submeshes.size());
		CHECK(meta.Meshes.size() == full.Meshes.size());
		CHECK(meta.Nodes.size() == full.Nodes.size());
		CHECK(meta.Skins.size() == full.Skins.size());
		CHECK(meta.Animations.size() == full.Animations.size());
		CHECK(meta.Meta.Identity == full.Meta.Identity);
		CHECK(meta.Meta.SourcePath == full.Meta.SourcePath);
		CHECK(meta.HasUv1 == full.HasUv1);
		CHECK(meta.HasColors == full.HasColors);
		CHECK(meta.HasSkin8 == full.HasSkin8);
		CHECK(meta.Collision.CollisionType == full.Collision.CollisionType);
		CHECK(meta.Collision.ConvexHulls.size() == full.Collision.ConvexHulls.size());
	}

	void RealMannequinV6LoadsAndGeneratesOrthogonalTangents()
	{
		// Verify historical v6 real engine character asset loads seamlessly and generates orthogonal MikkTSpace tangents.
		const fs::path mannequinPath = fs::path("Engine/content/models/characters/mannequin.wmodel");
		CHECK(fs::exists(mannequinPath));
		Asset::WModelData data;
		std::string error;
		CHECK(Asset::WModelIO::ReadFile(mannequinPath.string(), data, &error));
		CHECK(!data.Vertices.empty());
		CHECK(!data.Skins.empty());

		const Ref<Mesh> mesh = Mesh::BuildFromWModel(data, mannequinPath.string(), &error);
		CHECK(mesh != nullptr);
		CHECK(mesh->HasVertexExt());
		const auto& ext = mesh->GetVertexExt();
		CHECK(ext.size() == data.Vertices.size());
		for (size_t i = 0; i < ext.size(); ++i)
		{
			const glm::vec3 t(ext[i].Tangent);
			const float w = ext[i].Tangent.w;
			const glm::vec3 n = glm::normalize(data.Vertices[i].Normal);
			CHECK(std::fabs(glm::length(t) - 1.0f) < 1e-3f);
			CHECK(std::fabs(glm::dot(n, t)) < 1e-2f);
			CHECK(std::fabs(std::fabs(w) - 1.0f) < 1e-5f);
		}

		// Verify mirrored UV flips tangent handedness sign
		Asset::WModelVertex quadPos[4] = {
			{ { 0, 0, 0 }, { 0, 0, 1 }, { 0, 0 } },
			{ { 1, 0, 0 }, { 0, 0, 1 }, { 1, 0 } },
			{ { 1, 1, 0 }, { 0, 0, 1 }, { 1, 1 } },
			{ { 0, 1, 0 }, { 0, 0, 1 }, { 0, 1 } },
		};
		Asset::WModelVertex quadMir[4] = {
			{ { 0, 0, 0 }, { 0, 0, 1 }, { 1, 0 } },
			{ { 1, 0, 0 }, { 0, 0, 1 }, { 0, 0 } },
			{ { 1, 1, 0 }, { 0, 0, 1 }, { 0, 1 } },
			{ { 0, 1, 0 }, { 0, 0, 1 }, { 1, 1 } },
		};
		const uint32_t idx[6] = { 0, 1, 2, 0, 2, 3 };
		const auto tanPos = Asset::WModelIO::ComputeTangentsFromArrays(quadPos, 4, idx, 6);
		const auto tanMir = Asset::WModelIO::ComputeTangentsFromArrays(quadMir, 4, idx, 6);
		CHECK(tanPos[0].w * tanMir[0].w < -0.5f);
	}

	void WModelV7ExtendedStreams200BonesAndMorphTargetsRoundTrip()
	{
		Asset::WModelData data = MakeSkinnedModel();
		// Expand skin to 200 joints (proving breach of legacy 128-bone ceiling)
		const uint32_t jointCount = 200u;
		data.Nodes.resize(jointCount + 1u);
		for (uint32_t i = 0; i <= jointCount; ++i)
		{
			data.Nodes[i].Name = "Bone_" + std::to_string(i);
			data.Nodes[i].Parent = (i == 0u) ? -1 : static_cast<int32_t>(i - 1u);
			data.Nodes[i].MeshIndex = (i == 0u) ? 0 : -1;
		}
		Asset::WModelSkin& skin = data.Skins[0];
		skin.JointNames.resize(jointCount);
		skin.JointNodes.resize(jointCount);
		skin.JointParents.resize(jointCount);
		skin.InverseBindMatrices.assign(jointCount, glm::mat4(1.0f));
		skin.BindTranslations.assign(jointCount, glm::vec3(0.0f));
		skin.BindRotations.assign(jointCount, glm::quat(1.0f, 0.0f, 0.0f, 0.0f));
		skin.BindScales.assign(jointCount, glm::vec3(1.0f));
		for (uint32_t j = 0; j < jointCount; ++j)
		{
			skin.JointNames[j] = "Bone_" + std::to_string(j + 1u);
			skin.JointNodes[j] = j + 1u;
			skin.JointParents[j] = (j == 0u) ? -1 : static_cast<int32_t>(j - 1u);
		}

		// Populate EXTV streams (Tangents, UV1, VertexColors, 8-bone SkinVertices1 referencing bone #199)
		const size_t vCount = data.Vertices.size();
		Asset::WModelIO::ComputeTangents(data);
		data.TexCoords1.resize(vCount);
		data.Colors.resize(vCount);
		data.SkinVertices1.resize(vCount);
		for (size_t v = 0; v < vCount; ++v)
		{
			data.TexCoords1[v] = glm::vec2(0.25f * static_cast<float>(v), 0.75f);
			data.Colors[v] = glm::vec4(0.8f, 0.4f, 0.2f, 1.0f);
			data.SkinVertices[v].Weights = glm::vec4(0.5f, 0.0f, 0.0f, 0.0f);
			data.SkinVertices1[v].Joints = glm::vec4(199.0f, 150.0f, 0.0f, 0.0f);
			data.SkinVertices1[v].Weights = glm::vec4(0.3f, 0.2f, 0.0f, 0.0f);
		}

		// Populate 3 Morph Targets + Morph Weight Animation track
		data.DefaultMorphWeights = { 0.15f, 0.0f, 0.4f };
		const char* morphNames[3] = { "Smile", "Blink_L", "JawOpen" };
		for (int t = 0; t < 3; ++t)
		{
			Asset::WModelMorphTarget mt;
			mt.Name = morphNames[t];
			mt.PositionDeltas.assign(vCount, glm::vec3(0.01f * (t + 1), 0.02f * (t + 1), 0.0f));
			mt.NormalDeltas.assign(vCount, glm::vec3(0.0f, 0.05f, 0.0f));
			mt.TangentDeltas.assign(vCount, glm::vec3(0.03f, 0.0f, 0.0f));
			data.MorphTargets.push_back(std::move(mt));
		}
		Asset::WModelMorphAnimationChannel mc;
		mc.TargetNode = 0u;
		mc.TargetCount = 3u;
		mc.Times = { 0.0f, 1.0f };
		mc.Weights = { 0.0f, 0.0f, 0.0f, 1.0f, 0.5f, 0.75f };
		data.Animations[0].MorphChannels.push_back(mc);

		const fs::path filePath = TestRoot() / "v7_200bones_skin8_morph.wmodel";
		std::string error;
		CHECK(Asset::WModelIO::WriteFile(filePath.string(), data, &error));

		// Independent reload round-trip verification
		Asset::WModelData reloaded;
		CHECK(Asset::WModelIO::ReadFile(filePath.string(), reloaded, &error));
		CHECK(reloaded.Skins.size() == 1u);
		CHECK(reloaded.Skins[0].JointNodes.size() == 200u);
		CHECK(reloaded.Tangents.size() == vCount);
		CHECK(reloaded.TexCoords1.size() == vCount);
		CHECK(reloaded.Colors.size() == vCount);
		CHECK(reloaded.SkinVertices1.size() == vCount);
		CHECK(std::fabs(reloaded.SkinVertices1[0].Joints.x - 199.0f) < 1e-5f);
		CHECK(std::fabs(reloaded.SkinVertices1[0].Weights.x - 0.3f) < 1e-5f);
		CHECK(reloaded.MorphTargets.size() == 3u);
		CHECK(reloaded.MorphTargets[0].Name == "Smile");
		CHECK(std::fabs(reloaded.DefaultMorphWeights[2] - 0.4f) < 1e-5f);
		CHECK(reloaded.Animations[0].MorphChannels.size() == 1u);
		CHECK(std::fabs(reloaded.Animations[0].MorphChannels[0].Weights[5] - 0.75f) < 1e-5f);

		const Ref<Mesh> mesh = Mesh::BuildFromWModel(reloaded, filePath.string(), &error);
		CHECK(mesh != nullptr);
		CHECK(mesh->HasSkin8());
		CHECK(mesh->HasMorphTargets());
		CHECK(mesh->GetMorphTargetCount() == 3u);
		CHECK(mesh->FindMorphTargetIndex("JawOpen") == 2);
		CHECK(mesh->GetPackedMorphDeltas().size() == 3u * vCount);

		// Also verify MaterialDesc v3 extended PBR channels round-trip
		MaterialDesc mat;
		mat.Name = "AAA_CharacterSkin";
		mat.AlbedoTexture = "textures/skin_albedo.wtex";
		mat.NormalTexture = "textures/skin_normal.wtex";
		mat.MetallicRoughnessTexture = "textures/skin_orm.wtex";
		mat.OcclusionTexture = "textures/skin_ao.wtex";
		mat.EmissiveTexture = "textures/skin_emissive.wtex";
		mat.HeightTexture = "textures/skin_height.wtex";
		mat.OcclusionStrength = 0.85f;
		mat.BlendMode = MaterialBlendMode::Masked;
		mat.AlphaCutoff = 0.35f;
		mat.HeightScale = 0.04f;
		mat.Subsurface = 0.65f;
		mat.SubsurfaceColor = { 0.95f, 0.42f, 0.31f };
		mat.Anisotropy = -0.45f;
		mat.Sheen = 0.25f;
		mat.ClearCoat = 0.40f;
		mat.ClearCoatRoughness = 0.12f;
		const AssetId matId { 0x123456789ABCDEF0ull };
		const std::string matYaml = MaterialIO::Serialize(mat, matId);
		MaterialDesc matReloaded;
		CHECK(MaterialIO::Parse(matYaml, matReloaded, &error).Success);
		CHECK(matReloaded == mat);

		// Verify MorphTargetComponent + AnimationSystem multi-frame convergence invariant
		WorldContext ctx;
		Scene scene(ctx);
		const entt::entity ent = scene.GetRegistry().create();
		MeshRendererComponent mr;
		mr.Mesh = AssetRef { StringPool::Get().InternPath(filePath.string()), AssetId {} };
		scene.GetRegistry().emplace<MeshRendererComponent>(ent, mr);
		MorphTargetComponent mcComp;
		mcComp.OverrideAnimation = 1;
		mcComp.BlendSpeed = 10.0f;
		mcComp.GlobalWeightScale = 1.0f;
		mcComp.SetChannelWeight(0, 0.8f);
		mcComp.SetChannelWeight(2, 0.5f);
		scene.GetRegistry().emplace<MorphTargetComponent>(ent, mcComp);

		AnimationSystem::ClearCache();
		for (int frame = 0; frame < 30; ++frame)
			AnimationSystem::Update(scene, 1.0f / 60.0f);
		const auto* liveWeights = AnimationSystem::GetMorphWeights(ent);
		CHECK(liveWeights != nullptr);
		CHECK(liveWeights->size() == 3u);
		CHECK(std::fabs((*liveWeights)[0] - 0.8f) < 0.02f);
		CHECK(std::fabs((*liveWeights)[2] - 0.5f) < 0.02f);
		CHECK(scene.GetRegistry().get<MorphTargetComponent>(ent).ActiveChannelCount == 2u);
	}


	void DefaultMannequinMaterialSlotsResolveInExternalProject()
	{
		const fs::path emptyProjectAssets = fs::temp_directory_path() / "we_mannequin_mat_verify";
		std::error_code ec;
		fs::remove_all(emptyProjectAssets, ec);
		fs::create_directories(emptyProjectAssets, ec);

		const fs::path prevAssetRoot = Paths::AssetRoot();
		Paths::SetAssetRootOverride(emptyProjectAssets);
		Mesh::EvictWModel(StringPool::Get().InternPath("engine/models/characters/mannequin.wmodel"));

		std::string err;
		Ref<Mesh> mesh = Mesh::LoadWModel("engine/models/characters/mannequin.wmodel", &err);
		CHECK(mesh != nullptr);
		const auto& slots = mesh->GetMaterialSlots();
		CHECK(slots.size() == 5u);

		int nonDefaultColors = 0;
		for (const std::string& slotPath : slots)
		{
			CHECK(slotPath.rfind("engine/models/characters/materials/mannequin_Mannequin_", 0) == 0);
			std::string matErr;
			Ref<Material> mat = MaterialLibrary::Get().Load(slotPath, &matErr);
			CHECK(mat != nullptr);
			const MaterialDesc& desc = mat->GetDesc();
			if (desc.BaseColor.r < 0.95f || desc.BaseColor.g < 0.95f || desc.BaseColor.b < 0.95f || glm::length(desc.Emissive) > 0.05f)
				++nonDefaultColors;
		}
		CHECK(nonDefaultColors == 5);

		// Also verify legacy unprefixed slot path resolves via EngineContentRoot fallback
		std::string legacyErr;
		Ref<Material> legacyMat = MaterialLibrary::Get().Load("models/characters/materials/mannequin_Mannequin_Armor.wmat", &legacyErr);
		CHECK(legacyMat != nullptr && legacyMat->GetDesc().Name == "Mannequin Armor");

		Paths::SetAssetRootOverride(prevAssetRoot);
		fs::remove_all(emptyProjectAssets, ec);
	}

	void BotanicalFoliageGltfImportsWithEmbeddedPbrTextures()
	{
		const fs::path tempOut = fs::temp_directory_path() / "we_foliage_gltf_mat_test";
		std::error_code ec;
		fs::remove_all(tempOut, ec);
		fs::create_directories(tempOut, ec);

		const char* kFoliageGltfs[] = {
			"bush_cluster",
			"fern_cluster",
			"grass_cluster",
			"wild_flower",
		};
		const fs::path fixtureFoliageDir = fs::path(WLD_TEST_ASSETPATH) / "models" / "foliage";
		for (const char* stem : kFoliageGltfs)
		{
			const fs::path srcGltf = fixtureFoliageDir / (std::string(stem) + ".gltf");
			CHECK(fs::exists(srcGltf, ec));
			const fs::path outDir = tempOut / stem;
			fs::create_directories(outDir, ec);

			Asset::GltfImportResult res;
			std::string err;
			CHECK(Asset::ImportFile(srcGltf, outDir, &res, &err, "models/foliage"));
			CHECK(res.MaterialPaths.size() == 1u);
			CHECK(res.TexturePaths.size() == 3u);
			for (const std::string& texRel : res.TexturePaths)
			{
				CHECK(IsTextureAssetPath(texRel));
				CHECK(fs::exists(outDir / texRel, ec));
				CHECK(fs::file_size(outDir / texRel, ec) > 1024u);
			}

			const fs::path matDisk = outDir / res.MaterialPaths[0];
			CHECK(fs::exists(matDisk, ec));
			std::ifstream stream(matDisk, std::ios::binary);
			CHECK(stream.is_open());
			const std::string matText((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
			MaterialDesc desc;
			CHECK(MaterialIO::Parse(matText, desc, &err).Success);
			CHECK(desc.DoubleSided);
			CHECK(desc.BlendMode == MaterialBlendMode::Masked);
			CHECK(desc.Subsurface > 0.2f);
			CHECK(IsTextureAssetPath(desc.AlbedoTexture));
			CHECK(IsTextureAssetPath(desc.NormalTexture));
			CHECK(IsTextureAssetPath(desc.MetallicRoughnessTexture));
			CHECK(IsTextureAssetPath(desc.OcclusionTexture));

			TextureAssetFile albAsset, normAsset, ormAsset;
			CHECK(LoadTextureAssetFile(outDir / desc.AlbedoTexture, albAsset, err));
			CHECK(albAsset.Settings.Usage == TextureUsage::Color);
			CHECK(LoadTextureAssetFile(outDir / desc.NormalTexture, normAsset, err));
			CHECK(normAsset.Settings.Usage == TextureUsage::Normal);
			CHECK(LoadTextureAssetFile(outDir / desc.MetallicRoughnessTexture, ormAsset, err));
			CHECK(ormAsset.Settings.Usage == TextureUsage::Data);
			CHECK(ormAsset.Settings.EffectiveCompression() == TextureCompression::BC7);
		}

		fs::remove_all(tempOut, ec);
	}

	void ObjWithMtlImportsMultiSubmeshAndOrthogonalTangents()
	{
		const fs::path root = TestRoot() / "obj_import";
		fs::create_directories(root);
		const fs::path mtlPath = root / "props.mtl";
		const fs::path objPath = root / "crate.obj";
		{
			std::ofstream mf(mtlPath);
			mf << "newmtl Wood\nKd 0.6 0.4 0.2\nPr 0.65\nPm 0.0\n"
			   << "newmtl Steel\nKd 0.8 0.8 0.85\nPr 0.25\nPm 1.0\n";
		}
		{
			std::ofstream of(objPath);
			of << "mtllib props.mtl\n"
			   << "v 0 0 0\nv 1 0 0\nv 1 1 0\nv 0 1 0\nv 1 0 1\nv 1 1 1\n"
			   << "vt 0 0\nvt 1 0\nvt 1 1\nvt 0 1\n"
			   << "usemtl Wood\nf 1/1 2/2 3/3 4/4\n"
			   << "usemtl Steel\nf 2/1 5/2 6/3 3/4\n";
		}
		Asset::GltfImportResult res;
		std::string err;
		const Asset::ModelImportSettings settings = Asset::ModelImportSettings::Default();
		CHECK(Asset::ObjImporter::ImportFile(objPath.string(), (root / "out").string(), settings, &res, &err, "models/props"));
		CHECK(res.SubmeshCount == 2u);
		CHECK(res.MaterialPaths.size() == 2u);
		CHECK(res.IndexCount == 12u); // 2 quads triangulated -> 4 tris -> 12 indices

		// Reload .wmodel v7 & .wmat v3 independently from disk
		Asset::WModelData loaded;
		CHECK(Asset::WModelIO::ReadFile((root / "out" / res.WModelPath).string(), loaded, &err));
		CHECK(loaded.Submeshes.size() == 2u);
		CHECK(loaded.Tangents.size() == loaded.Vertices.size());
		for (size_t i = 0; i < loaded.Tangents.size(); ++i)
			CHECK(std::fabs(glm::length(glm::vec3(loaded.Tangents[i])) - 1.0f) < 1e-3f);

		MaterialDesc steelMat;
		std::ifstream sf(root / "out" / res.MaterialPaths[1]);
		std::ostringstream ss; ss << sf.rdbuf();
		CHECK(MaterialIO::Parse(ss.str(), steelMat, &err).Success);
		CHECK(std::fabs(steelMat.Metallic - 1.0f) < 1e-4f);
		CHECK(std::fabs(steelMat.Roughness - 0.25f) < 1e-4f);
	}

	void ParseHeaderAndBoundsAndFindCachedWModelContract()
	{
		const fs::path mannequinPath = fs::path(WLD_REPO_ROOT) / "Engine" / "content" / "models" / "characters" / "mannequin.wmodel";
		if (!fs::exists(mannequinPath))
			return;
		std::vector<uint8_t> raw;
		std::string err;
		CHECK(Asset::WModelIO::ReadRawBytes(mannequinPath.string(), raw, &err));
		Asset::WModelBounds bounds {};
		Asset::WModelData::MetaData meta {};
		CHECK(Asset::WModelIO::ParseHeaderAndBounds(raw.data(), raw.size(), bounds, &meta, &err));
		CHECK(meta.Valid);
		CHECK(meta.ImporterVersion == 1u);
		CHECK(bounds.Max.y > bounds.Min.y);
		const std::string cacheKey = "engine/models/characters/mannequin.wmodel";
		Mesh::ClearWModelCache();
		CHECK(Mesh::FindCachedWModel(cacheKey) == nullptr);
		Ref<Mesh> loaded = Mesh::LoadWModel(mannequinPath.string(), &err);
		CHECK(loaded != nullptr);
		const PathId keyId = StringPool::Get().InternPath(cacheKey);
		CHECK(Mesh::AdoptWModel(keyId, loaded));
		CHECK(Mesh::FindCachedWModel(cacheKey) == loaded);
		Mesh::ClearWModelCache();
	}

	void ExportModelGlbAndGltfRoundTripFromRealFixtures()
	{
		const fs::path root = TestRoot() / "export-roundtrip-fixtures";
		std::error_code ec;
		fs::remove_all(root, ec);

		const fs::path staticSrc = fs::path(WLD_REPO_ROOT) / "tests" / "fixtures" / "content" / "models" / "tests" / "D5Fixture.gltf";
		CHECK(fs::exists(staticSrc));
		Asset::GltfImportResult staticImp;
		std::string err;
		const fs::path staticProj = root / "static_proj";
		CHECK(Asset::GltfImporter::ImportFile(staticSrc.string(), staticProj.string(), &staticImp, &err));
		const fs::path staticWmodel = staticProj / staticImp.WModelPath;
		Asset::WModelData staticOrig;
		CHECK(Asset::WModelIO::ReadFile(staticWmodel.string(), staticOrig, &err));

		const fs::path outGlb = root / "exported" / "D5Fixture.glb";
		Asset::ModelExportResult glbRes;
		CHECK(Asset::ExportModelFile(staticWmodel.string(), outGlb, {}, &glbRes, &err));
		CHECK(fs::exists(outGlb));
		CHECK(glbRes.Format == Asset::ModelExportFormat::Glb);
		CHECK(glbRes.MaterialCount == staticOrig.MaterialSlots.size());
		CHECK(glbRes.TextureCount > 0u);
		const std::vector<uint8_t> glbBytes = ReadBytes(outGlb);
		CHECK(glbBytes.size() >= 20u);
		CHECK(glbBytes[0] == 'g' && glbBytes[1] == 'l' && glbBytes[2] == 'T' && glbBytes[3] == 'F');

		Asset::GltfImportResult glbReimp;
		const fs::path glbReimpProj = root / "reimp_glb";
		CHECK(Asset::GltfImporter::ImportFile(outGlb.string(), glbReimpProj.string(), &glbReimp, &err));
		Asset::WModelData glbData;
		CHECK(Asset::WModelIO::ReadFile((glbReimpProj / glbReimp.WModelPath).string(), glbData, &err));
		CHECK(glbData.Submeshes.size() == staticOrig.Submeshes.size());
		CHECK(glbData.Indices.size() == staticOrig.Indices.size());
		CHECK(glbData.Nodes.size() == staticOrig.Nodes.size());
		CHECK(glbData.MaterialSlots.size() == staticOrig.MaterialSlots.size());
		CHECK(!glbReimp.TexturePaths.empty());

		const fs::path outGltf = root / "exported_gltf" / "D5Fixture.gltf";
		Asset::ModelExportResult gltfRes;
		CHECK(Asset::ExportModelFile(staticWmodel.string(), outGltf, {}, &gltfRes, &err));
		CHECK(fs::exists(outGltf));
		CHECK(fs::exists(root / "exported_gltf" / "D5Fixture.bin"));
		CHECK(gltfRes.WrittenFiles.size() >= 3u);
		Asset::GltfImportResult gltfReimp;
		const fs::path gltfReimpProj = root / "reimp_gltf";
		CHECK(Asset::GltfImporter::ImportFile(outGltf.string(), gltfReimpProj.string(), &gltfReimp, &err));
		Asset::WModelData gltfData;
		CHECK(Asset::WModelIO::ReadFile((gltfReimpProj / gltfReimp.WModelPath).string(), gltfData, &err));
		CHECK(gltfData.Submeshes.size() == staticOrig.Submeshes.size());
		CHECK(gltfData.Indices.size() == staticOrig.Indices.size());

		const fs::path skinSrc = fs::path(WLD_REPO_ROOT) / "tests" / "fixtures" / "content" / "models" / "tests" / "D5SkinFixture.gltf";
		CHECK(fs::exists(skinSrc));
		Asset::GltfImportResult skinImp;
		const fs::path skinProj = root / "skin_proj";
		CHECK(Asset::GltfImporter::ImportFile(skinSrc.string(), skinProj.string(), &skinImp, &err));
		const fs::path skinWmodel = skinProj / skinImp.WModelPath;
		Asset::WModelData skinOrig;
		CHECK(Asset::WModelIO::ReadFile(skinWmodel.string(), skinOrig, &err));

		const fs::path outSkinGlb = root / "exported" / "D5SkinFixture.glb";
		Asset::ModelExportResult skinExpRes;
		CHECK(Asset::ExportModelFile(skinWmodel.string(), outSkinGlb, {}, &skinExpRes, &err));
		CHECK(skinExpRes.SkinCount == skinOrig.Skins.size());
		CHECK(skinExpRes.AnimationCount == skinOrig.Animations.size());

		Asset::GltfImportResult skinReimp;
		const fs::path skinReimpProj = root / "reimp_skin";
		CHECK(Asset::GltfImporter::ImportFile(outSkinGlb.string(), skinReimpProj.string(), &skinReimp, &err));
		Asset::WModelData skinData;
		CHECK(Asset::WModelIO::ReadFile((skinReimpProj / skinReimp.WModelPath).string(), skinData, &err));
		CHECK(skinData.Skins.size() == skinOrig.Skins.size());
		CHECK(skinData.Skins[0].JointNodes.size() == skinOrig.Skins[0].JointNodes.size());
		CHECK(skinData.Animations.size() == skinOrig.Animations.size());
		CHECK(skinData.Animations[0].Channels.size() == skinOrig.Animations[0].Channels.size());
		CHECK(skinData.Animations[0].Duration > 0.0f);
	}

	void ExportModelExtendedStreamsMorphAndObjRoundTrip()
	{
		const fs::path root = TestRoot() / "export-morph-obj";
		std::error_code ec;
		fs::remove_all(root, ec);

		Asset::WModelData model = MakeSmallModel();
		model.Meta.Valid = true;
		model.HasUv1 = true;
		model.HasColors = true;
		model.TexCoords1.assign(model.Vertices.size(), glm::vec2(0.25f, 0.75f));
		model.Colors.assign(model.Vertices.size(), glm::vec4(0.8f, 0.4f, 0.2f, 1.0f));
		Asset::WModelIO::ComputeTangents(model);
		Asset::WModelMorphTarget morph;
		morph.Name = "Smile";
		morph.PositionDeltas.assign(model.Vertices.size(), glm::vec3(0.0f, 0.15f, 0.0f));
		morph.NormalDeltas.assign(model.Vertices.size(), glm::vec3(0.0f));
		model.MorphTargets.push_back(std::move(morph));
		model.DefaultMorphWeights = { 0.35f };
		Asset::WModelNode rootNode;
		rootNode.Name = "MorphRoot";
		rootNode.MeshIndex = 0;
		model.Nodes.push_back(rootNode);
		Asset::WModelMeshRange range;
		range.FirstSubmesh = 0;
		range.SubmeshCount = static_cast<uint32_t>(model.Submeshes.size());
		model.Meshes = { range };

		const fs::path glbPath = root / "MorphBox.glb";
		std::string err;
		CHECK(Asset::ExportWModelData(model, glbPath, {}, nullptr, &err));
		Asset::GltfImportResult glbImp;
		CHECK(Asset::GltfImporter::ImportFile(glbPath.string(), (root / "reimp").string(), &glbImp, &err));
		Asset::WModelData reloaded;
		CHECK(Asset::WModelIO::ReadFile((root / "reimp" / glbImp.WModelPath).string(), reloaded, &err));
		CHECK(reloaded.HasUv1);
		CHECK(reloaded.HasColors);
		CHECK(reloaded.MorphTargets.size() == 1u);
		CHECK(reloaded.MorphTargets[0].Name == "Smile");
		CHECK(Nearly(reloaded.DefaultMorphWeights[0], 0.35f, 1e-4f));

		const fs::path staticSrc = fs::path(WLD_REPO_ROOT) / "tests" / "fixtures" / "content" / "models" / "tests" / "D5Fixture.gltf";
		Asset::GltfImportResult staticImp;
		const fs::path staticProj = root / "obj_src";
		CHECK(Asset::GltfImporter::ImportFile(staticSrc.string(), staticProj.string(), &staticImp, &err));
		const fs::path objOut = root / "exported_obj" / "D5Fixture.obj";
		Asset::ModelExportResult objRes;
		CHECK(Asset::ExportModelFile((staticProj / staticImp.WModelPath).string(), objOut, {}, &objRes, &err));
		CHECK(fs::exists(objOut));
		CHECK(fs::exists(root / "exported_obj" / "D5Fixture.mtl"));
		CHECK(objRes.TextureCount > 0u);

		CHECK(objRes.MeshCount == 2u);
		Asset::GltfImportResult objReimp;
		CHECK(Asset::ObjImporter::ImportFile(objOut.string(), (root / "obj_reimp").string(), {}, &objReimp, &err));
		CHECK(objReimp.IndexCount == staticImp.IndexCount * 2u);
		CHECK(objReimp.MaterialSlotCount == staticImp.MaterialSlotCount);
	}

	void ExportRealMannequinWModelToGlbAndObj()
	{
		const fs::path mannequinPath = fs::path(WLD_REPO_ROOT) / "Engine" / "content" / "models" / "characters" / "mannequin.wmodel";
		CHECK(fs::exists(mannequinPath));
		const fs::path root = TestRoot() / "export-real-mannequin";
		std::error_code ec;
		fs::remove_all(root, ec);

		Asset::ModelExportOptions opts;
		opts.SearchRoots = { fs::path(WLD_REPO_ROOT) / "Engine" / "content" };
		Asset::ModelExportResult glbRes;
		std::string err;
		const fs::path outGlb = root / "mannequin.glb";
		CHECK(Asset::ExportModelFile(mannequinPath.string(), outGlb, opts, &glbRes, &err));
		CHECK(fs::exists(outGlb));
		CHECK(glbRes.MaterialCount == 5u);
		CHECK(glbRes.TextureCount > 0u);
		CHECK(glbRes.SkinCount == 1u);

		Asset::GltfImportResult glbImp;
		const fs::path reimpProj = root / "reimp";
		CHECK(Asset::GltfImporter::ImportFile(outGlb.string(), reimpProj.string(), &glbImp, &err));
		CHECK(glbImp.MaterialSlotCount == 5u);
		CHECK(!glbImp.TexturePaths.empty());
		const Ref<Mesh> mesh = Mesh::LoadWModel((reimpProj / glbImp.WModelPath).string(), &err);
		CHECK(mesh != nullptr);
		CHECK(mesh->GetVertexCount() > 0u);

		const fs::path outObj = root / "obj" / "mannequin.obj";
		Asset::ModelExportResult objRes;
		CHECK(Asset::ExportModelFile(mannequinPath.string(), outObj, opts, &objRes, &err));
		CHECK(fs::exists(outObj));
		CHECK(fs::exists(root / "obj" / "mannequin.mtl"));
		CHECK(objRes.MaterialCount == 5u);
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
			{ "Real mannequin.wmodel ReadMetadata matches ReadFile without geometry allocations", RealMannequinReadMetadataMatchesReadFile },
			{ "Real mannequin.wmodel v6 loads backward-compatibly with orthogonal MikkTSpace tangents", RealMannequinV6LoadsAndGeneratesOrthogonalTangents },
			{ "WModel v7 200-bone + 8-weight + MorphTargets + Material PBR + MorphTargetComponent round-trip", WModelV7ExtendedStreams200BonesAndMorphTargetsRoundTrip },
			{ "Wavefront OBJ + MTL imports multi-submesh PBR materials & MikkTSpace tangents round-trip", ObjWithMtlImportsMultiSubmeshAndOrthogonalTangents },
			{ "Default mannequin.wmodel 5 material slots resolve in external project without fallback", DefaultMannequinMaterialSlotsResolveInExternalProject },
			{ "Botanical foliage .gltf files embed & export all 3 PBR textures cleanly", BotanicalFoliageGltfImportsWithEmbeddedPbrTextures },
			{ "ParseHeaderAndBounds + Mesh::FindCachedWModel contract on real mannequin.wmodel", ParseHeaderAndBoundsAndFindCachedWModelContract },
			{ "ModelExporter .glb and .gltf round-trip on real static & skinned fixtures", ExportModelGlbAndGltfRoundTripFromRealFixtures },
			{ "ModelExporter extended streams (UV1/Color/Morph) & OBJ+MTL round-trip", ExportModelExtendedStreamsMorphAndObjRoundTrip },
			{ "ModelExporter real Engine/content mannequin.wmodel -> .glb & .obj round-trip", ExportRealMannequinWModelToGlbAndObj },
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
