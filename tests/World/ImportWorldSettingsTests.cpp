//
#include "wldpch.h"
#include "World/Asset/ModelImportSettings.h"
#include "World/Asset/ProjectManifest.h"
#include "World/Asset/WModelIO.h"
#include "World/Core/WorldContext.h"
#include "World/Level/Authoring/LevelPackage.h"
#include "World/Scene/Scene.h"
#include "World/Scene/SceneSerializer.h"

#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>

namespace
{
	using namespace World;

	void Check(bool condition, const char* expression, int line)
	{
		if (!condition)
			throw std::runtime_error(std::string("line ") + std::to_string(line) + ": " + expression);
	}
#define CHECK(expression) Check(static_cast<bool>(expression), #expression, __LINE__)

	std::string ReadText(const std::filesystem::path& path)
	{
		std::ifstream stream(path, std::ios::binary);
		CHECK(static_cast<bool>(stream));
		return std::string(std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>());
	}

	void WriteText(const std::filesystem::path& path, const std::string& text)
	{
		std::ofstream stream(path, std::ios::binary | std::ios::trunc);
		CHECK(static_cast<bool>(stream));
		stream << text;
	}

	const char* kManifestText =
		"# 项目清单(注释必须活下来)\n"
		"id: u4-test\n"
		"version: \"1.0.0\"\n"
		"content_root: assets\n"
		"start_scene: scenes/3DTest.wlevel\n"
		"renderer: vulkan\n"
		"custom_key: keep-me\n"
		"physics:\n"
		"  fixed_step_hz: 60\n"
		"  gravity: -9.81   # 行尾注释\n"
		"packages:\n"
		"  - packages/Base.wpak\n";
}

int main()
{
	try
	{
		const std::filesystem::path root = std::filesystem::temp_directory_path() / "we-u4-settings-tests";
		std::error_code ignored;
		std::filesystem::remove_all(root, ignored);
		std::filesystem::create_directories(root, ignored);
		CHECK(std::filesystem::is_directory(root));

		const std::filesystem::path manifestPath = root / "project.we.yaml";
		WriteText(manifestPath, kManifestText);
		{
			World::Asset::ProjectManifest manifest;
			std::string error;
			CHECK(World::Asset::ProjectManifest::Load(manifestPath, &manifest, &error));
			CHECK(error.empty());
			CHECK(World::Asset::ModelImportSettings::Hash(manifest.ImportDefaults)
				== World::Asset::ModelImportSettings::Hash(World::Asset::ModelImportSettings::Default()));

			manifest.ImportDefaults.UpAxis = 1;
			manifest.ImportDefaults.Scale = 2.5f;
			CHECK(World::Asset::ProjectManifest::Save(manifestPath, manifest, &error));
			const std::string saved = ReadText(manifestPath);
			CHECK(saved.find("# 项目清单(注释必须活下来)") != std::string::npos);
			CHECK(saved.find("gravity: -9.81   # 行尾注释") != std::string::npos);
			CHECK(saved.find("custom_key: keep-me") != std::string::npos);
			CHECK(saved.find("imports:") != std::string::npos);
			CHECK(saved.find("model.up_axis: \"Z\"") != std::string::npos);
		}
		{
			World::Asset::ProjectManifest manifest;
			std::string error;
			CHECK(World::Asset::ProjectManifest::Load(manifestPath, &manifest, &error));
			CHECK(manifest.ImportDefaults.UpAxis == 1);
			CHECK(std::fabs(manifest.ImportDefaults.Scale - 2.5f) < 1e-4f);
			CHECK(manifest.ImportDefaults.ExportMaterials);
			CHECK(std::fabs(manifest.ImportDefaults.AnimationSampleRate - 30.0f) < 1e-4f);
		}
		{
			const std::filesystem::path badPath = root / "bad-axis.yaml";
			WriteText(badPath, std::string(kManifestText) + "imports:\n  model.up_axis: \"X\"\n");
			World::Asset::ProjectManifest manifest;
			std::string error;
			CHECK(!World::Asset::ProjectManifest::Load(badPath, &manifest, &error));
			CHECK(error.find("up_axis") != std::string::npos);
		}
		{
			const std::filesystem::path badRate = root / "bad-rate.yaml";
			WriteText(badRate, std::string(kManifestText) + "imports:\n  model.animation_sample_rate: 0\n");
			World::Asset::ProjectManifest manifest;
			std::string error;
			CHECK(!World::Asset::ProjectManifest::Load(badRate, &manifest, &error));
			CHECK(error.find("animation_sample_rate") != std::string::npos);
		}

		{
			CHECK(World::Asset::ModelImportSettings::LoadProjectDefaults(manifestPath.string()));
			CHECK(World::Asset::ModelImportSettings::ProjectDefaults().UpAxis == 1);
			CHECK(std::fabs(World::Asset::ModelImportSettings::ProjectDefaults().Scale - 2.5f) < 1e-4f);

			const std::filesystem::path source = root / "models" / "NoArtifact.gltf";
			std::filesystem::create_directories(source.parent_path(), ignored);
			WriteText(source, "{}");
			bool fromAsset = true;
			const World::Asset::ModelImportSettings loaded =
				World::Asset::ModelImportSettings::ResolveForImport(std::string(), nullptr, &fromAsset);
			CHECK(!fromAsset);
			CHECK(loaded.UpAxis == 1);
			CHECK(std::fabs(loaded.Scale - 2.5f) < 1e-4f);
		}
		{
			const std::filesystem::path models = root / "models";
			std::filesystem::create_directories(models);
			const std::filesystem::path source = models / "WithAsset.gltf";
			WriteText(source, "{}");
			World::Asset::WModelData data;
			data.Meta.Valid = true;
			data.Meta.SourcePath = "models/WithAsset.gltf";
			data.Meta.HasSettings = true;
			data.Meta.Settings.Scale = 7.0f;
			data.Meta.Settings.UpAxis = 1;
			const std::filesystem::path model = models / "WithAsset.wmodel";
			std::string writeError;
			CHECK(World::Asset::WModelIO::WriteFile(model.string(), data, &writeError));
			CHECK(writeError.empty());
			const std::string found = World::Asset::ModelImportSettings::FindProducedModel(
				models.string(), "models/WithAsset.gltf");
			CHECK(!found.empty());
			bool fromAsset = false;
			const World::Asset::ModelImportSettings resolved = World::Asset::ModelImportSettings::ResolveForImport(
				found, nullptr, &fromAsset);
			CHECK(fromAsset);
			CHECK(std::fabs(resolved.Scale - 7.0f) < 1e-4f);
			CHECK(resolved.UpAxis == 1);
			bool fallbackFromAsset = true;
			const World::Asset::ModelImportSettings fallback = World::Asset::ModelImportSettings::ResolveForImport(
				std::string(), nullptr, &fallbackFromAsset);
			CHECK(!fallbackFromAsset);
			CHECK(std::fabs(fallback.Scale - 2.5f) < 1e-4f);
			CHECK(fallback.UpAxis == 1);
		}
		{
			CHECK(!World::Asset::ModelImportSettings::LoadProjectDefaults((root / "nope.yaml").string()));
			CHECK(World::Asset::ModelImportSettings::Hash(World::Asset::ModelImportSettings::ProjectDefaults())
				== World::Asset::ModelImportSettings::Hash(World::Asset::ModelImportSettings::Default()));
		}

		{
			const std::filesystem::path freshPath = root / "fresh" / "project.we.yaml";
			std::filesystem::create_directories(freshPath.parent_path(), ignored);
			World::Asset::ProjectManifest manifest;
			manifest.Id = "fresh";
			manifest.StartScene = "scenes/3DTest.wlevel";
			std::string error;
			CHECK(World::Asset::ProjectManifest::Save(freshPath, manifest, &error));
			const std::string fresh = ReadText(freshPath);
			CHECK(fresh.find("# WorldEngine project manifest") != std::string::npos);
			CHECK(fresh.find("# renderer:") != std::string::npos);
			CHECK(fresh.find("# physics:") != std::string::npos);
		}
		{
			const std::filesystem::path mergedPath = root / "merged" / "project.we.yaml";
			std::filesystem::create_directories(mergedPath.parent_path(), ignored);
			WriteText(mergedPath, kManifestText);
			World::Asset::ProjectManifest manifest;
			std::string error;
			CHECK(World::Asset::ProjectManifest::Load(mergedPath, &manifest, &error));
			manifest.ImportDefaults.GenerateNormals = false;
			CHECK(World::Asset::ProjectManifest::Save(mergedPath, manifest, &error));
			const std::string merged = ReadText(mergedPath);
			CHECK(merged.find("# Import defaults:") != std::string::npos);
			CHECK(merged.find("model.generate_normals: false") != std::string::npos);
			CHECK(merged.find("# 项目清单(注释必须活下来)") != std::string::npos);
			CHECK(merged.find("custom_key: keep-me") != std::string::npos);
		}

		World::WorldContext context;
		{
			const auto assets = std::filesystem::absolute("templates/project-example/assets");
			Level::LevelPackage level;
			std::string error;
			CHECK(level.Load(assets / "scenes/GameUiShowcase.wlevel", &error));
			auto scene = level.Instantiate(context);
			CHECK(scene && !scene->GetWorldSettings().LevelScript.empty());
			const auto script = scene->GetWorldSettings().LevelScript;
			scene->GetWorldSettings().UiEntry = "ui/hud.wui";
			auto play = CreateRef<Scene>(context);
			Scene::CopyScene(scene, play);
			CHECK(play->GetWorldSettings().UiEntry == "ui/hud.wui");
			play->GetWorldSettings().UiEntry = "script";
			CHECK(scene->GetWorldSettings().UiEntry == "ui/hud.wui");
			const auto saved = root / "assets/scenes/GameUiShowcase.wlevel";
			Level::LevelPackage local;
			local.SetId(level.GetId());
			local.CaptureFromScene(*scene, level.GetName(), level.GetGridCellSize());
			CHECK(local.Save(saved, &error));
			Level::LevelPackage reloaded;
			CHECK(reloaded.Load(saved, &error));
			auto restored = reloaded.Instantiate(context);
			CHECK(restored && restored->GetWorldSettings().UiEntry == "ui/hud.wui");
			CHECK(restored->GetWorldSettings().LevelScript == script);
			reloaded.GetWorld().UiEntry = "script";
			CHECK(reloaded.SaveEntry(&error));
			Level::LevelPackage independent;
			CHECK(independent.LoadEntry(saved, &error) && independent.GetWorld().UiEntry == "script");
		}
		const std::filesystem::path scenePath = root / "WorldSettings.wd";
		{
			auto scene = CreateRef<Scene>(context);
			{
				SceneSerializer serializer(scene);
				CHECK(serializer.Serialize(scenePath.string()));
			}
			const std::string text = ReadText(scenePath);
			CHECK(text.find("World:") == std::string::npos);

			scene->GetWorldSettings().PhysicsDebug = true;
			scene->GetWorldSettings().Gravity = -3.5f;
			scene->GetWorldSettings().UiEntry = "ui/hud.wui";
			SceneSerializer serializer(scene);
			CHECK(serializer.Serialize(scenePath.string()));
			const std::string withWorld = ReadText(scenePath);
			CHECK(withWorld.find("World:") != std::string::npos);
			CHECK(withWorld.find("physics_debug: true") != std::string::npos);
			CHECK(withWorld.find("physics_gravity: -3.5") != std::string::npos);
		}
		{
			auto loaded = CreateRef<Scene>(context);
			SceneSerializer serializer(loaded);
			CHECK(serializer.Deserialize(scenePath.string()));
			const Scene::WorldSettings& settings = loaded->GetWorldSettings();
			CHECK(settings.PhysicsDebug);
			CHECK(settings.UiEntry == "ui/hud.wui");
			CHECK(settings.HasGravityOverride());
			CHECK(std::fabs(settings.Gravity - (-3.5f)) < 1e-4f);
			CHECK(!settings.IsDefault());
		}
		{
			const std::filesystem::path badScene = root / "BadWorld.wd";
			const std::string text =
				"FormatVersion: 2\n"
				"Scene: Untitled\n"
				"World:\n"
				"  physics_gravity: .nan\n"
				"  physics_debug: true\n"
				"Entities: []\n";
			WriteText(badScene, text);
			auto loaded = CreateRef<Scene>(context);
			SceneSerializer serializer(loaded);
			CHECK(serializer.Deserialize(badScene.string()));
			CHECK(!loaded->GetWorldSettings().HasGravityOverride());
			CHECK(loaded->GetWorldSettings().PhysicsDebug);
		}
		{
			const std::filesystem::path legacy = root / "Legacy.wd";
			WriteText(legacy, "FormatVersion: 2\nScene: Untitled\nEntities: []\n");
			auto loaded = CreateRef<Scene>(context);
			SceneSerializer serializer(loaded);
			CHECK(serializer.Deserialize(legacy.string()));
			CHECK(loaded->GetWorldSettings().IsDefault());
		}

		std::filesystem::remove_all(root, ignored);
		std::printf("World.ImportWorldSettings: all checks passed\n");
		return 0;
	}
	catch (const std::exception& error)
	{
		std::fprintf(stderr, "World.ImportWorldSettings: FAILED: %s\n", error.what());
		return 1;
	}
}
