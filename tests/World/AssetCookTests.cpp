#include "World/Asset/BuiltinImporters.h"
#include "World/Asset/CookPipeline.h"
#include "World/Asset/ProjectManifest.h"
#include "World/Asset/ScriptArtifact.h"
#include "World/Core/Log.h"
#include "World/Core/Vfs/PackageProvider.h"
#include "World/Script/Vm/LuauVm.h"
#include "World/Script/Vm/ScriptRef.h"
#include "World/Script/Vm/ScriptValue.h"

#include <chrono>
#include <cstring>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <stdexcept>
#include <string>
#include <system_error>
#include <vector>

namespace
{
	using namespace World::Asset;

	void Check(bool condition, const char* expression, int line)
	{
		if (!condition)
			throw std::runtime_error(std::string("line ") + std::to_string(line) + ": " + expression);
	}
#define CHECK(expression) Check(static_cast<bool>(expression), #expression, __LINE__)

	struct TempDir
	{
		std::filesystem::path path;

		TempDir()
		{
			std::error_code ec;
			const uint64_t unique =
				static_cast<uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count());
			path = std::filesystem::temp_directory_path(ec) / ("we-asset-" + std::to_string(unique));
			std::filesystem::create_directories(path, ec);
			if (ec)
				throw std::runtime_error("failed to create temp dir: " + ec.message());
		}

		~TempDir()
		{
			std::error_code ec;
			std::filesystem::remove_all(path, ec);
		}
	};

	void WriteBytes(const std::filesystem::path& path, const std::string& content)
	{
		std::error_code ec;
		std::filesystem::create_directories(path.parent_path(), ec);
		if (ec)
			throw std::runtime_error("create_directories failed: " + path.string());
		std::ofstream out(path, std::ios::binary | std::ios::trunc);
		out.write(content.data(), static_cast<std::streamsize>(content.size()));
		if (!out)
			throw std::runtime_error("failed to write " + path.string());
	}

	std::string ReadText(const std::filesystem::path& path)
	{
		std::ifstream in(path, std::ios::binary);
		std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
		return text;
	}

	std::vector<uint8_t> ReadBytes(const std::filesystem::path& path)
	{
		std::ifstream in(path, std::ios::binary);
		if (!in)
			throw std::runtime_error("failed to open " + path.string());
		std::vector<uint8_t> bytes;
		char buffer[4096];
		while (in.read(buffer, sizeof(buffer)) || in.gcount() > 0)
		{
			const size_t count = static_cast<size_t>(in.gcount());
			for (size_t index = 0; index < count; ++index)
				bytes.push_back(static_cast<uint8_t>(buffer[index]));
		}
		return bytes;
	}

	bool Contains(const std::string& haystack, const std::string& needle)
	{
		return haystack.find(needle) != std::string::npos;
	}

	std::shared_ptr<IAssetImporter> FindImporter(
		const std::vector<std::shared_ptr<IAssetImporter>>& importers, const std::string& name)
	{
		for (const std::shared_ptr<IAssetImporter>& candidate : importers)
			if (candidate && candidate->Name() == name)
				return candidate;
		return nullptr;
	}

	bool StartsWithWsl1(const std::vector<uint8_t>& bytes)
	{
		return bytes.size() > 28 && std::memcmp(bytes.data(), "WSL1", 4) == 0;
	}

	class VersionedCopyImporter final : public IAssetImporter
	{
	public:
		explicit VersionedCopyImporter(uint32_t version) : m_Version(version) {}

		std::string Name() const override { return "TestVersionedCopy"; }
		uint32_t Version() const override { return m_Version; }
		bool Matches(const std::filesystem::path& source) const override
		{
			return source.extension() == ".vsrc";
		}
		ImportResult Import(const ImportRequest& request, std::error_code& ec) const override
		{
			ImportResult result;
			std::ifstream stream(request.Source, std::ios::binary);
			if (!stream)
			{
				ec = std::make_error_code(std::errc::no_such_file_or_directory);
				result.Error = "cannot open " + request.Source.string();
				return result;
			}
			const std::string text((std::istreambuf_iterator<char>(stream)),
				std::istreambuf_iterator<char>());
			result.Data.assign(text.begin(), text.end());
			result.Ok = true;
			return result;
		}

	private:
		uint32_t m_Version = 1;
	};

	class WarningCopyImporter final : public IAssetImporter
	{
	public:
		std::string Name() const override { return "TestWarningCopy"; }
		uint32_t Version() const override { return 1; }
		bool Matches(const std::filesystem::path& source) const override
		{
			return source.extension() == ".vwarn";
		}
		ImportResult Import(const ImportRequest& request, std::error_code& ec) const override
		{
			ImportResult result;
			std::ifstream stream(request.Source, std::ios::binary);
			if (!stream)
			{
				ec = std::make_error_code(std::errc::no_such_file_or_directory);
				result.Error = "cannot open " + request.Source.string();
				return result;
			}
			const std::string text((std::istreambuf_iterator<char>(stream)),
				std::istreambuf_iterator<char>());
			result.Data.assign(text.begin(), text.end());
			result.Warnings.push_back("test import warning: " + request.LogicalPath);
			result.Ok = true;
			return result;
		}
	};
}

int main()
{
	World::Log::Init();
	try
	{
		TempDir temp;

		{
			std::string error;
			ProjectManifest manifest;
			manifest.Id = "com.test.game";
			manifest.ContentRoot = "content";
			manifest.StartScene = "scenes/a.wd";
			manifest.Packages = { "packages/Base.wpak" };
			const std::filesystem::path manifestPath = temp.path / "project.we.yaml";
			CHECK(ProjectManifest::Save(manifestPath, manifest, &error));
			CHECK(error.empty());

			ProjectManifest loaded;
			CHECK(ProjectManifest::Load(manifestPath, &loaded, &error));
			CHECK(loaded.Id == "com.test.game");
			CHECK(loaded.ContentRoot == "content");
			CHECK(loaded.StartScene == "scenes/a.wd");
			CHECK(loaded.Packages.size() == 1 && loaded.Packages[0] == "packages/Base.wpak");
			CHECK(loaded.ResolveContentRoot(manifestPath) ==
				(manifestPath.parent_path() / "content").lexically_normal());

			ProjectManifest bad = manifest;
			bad.Id.clear();
			CHECK(!ProjectManifest::Save(temp.path / "bad.yaml", bad, &error));
			CHECK(!error.empty());
			bad = manifest;
			bad.StartScene = "../evil";
			CHECK(!ProjectManifest::Save(temp.path / "bad2.yaml", bad, &error));
			CHECK(!error.empty());

			std::filesystem::path located;
			CHECK(ProjectManifest::Locate(temp.path, &located));
			CHECK(located == manifestPath);
		}

		{
			const std::filesystem::path content = temp.path / "content";
			WriteBytes(content / "scenes" / "a.wd", "scene-v1");
			WriteBytes(content / "textures" / "x.png", "tex-bytes");

			std::string error;
			ProjectManifest manifest;
			manifest.Id = "com.test.game";
			manifest.ContentRoot = "content";
			manifest.StartScene = "scenes/a.wd";
			manifest.Packages = { "packages/Base.wpak" };
			const std::filesystem::path manifestPath = temp.path / "project.we.yaml";
			CHECK(ProjectManifest::Save(manifestPath, manifest, &error));
			const std::filesystem::path outputDir = temp.path / "cooked-output";

			CookPipeline pipeline(DefaultImporters());
			CookSummary summary;
			std::vector<CookEntryResult> results =
				pipeline.Cook(manifest, manifestPath, outputDir, false, &summary);
			CHECK(summary.Total == 2 && summary.Changed == 2 && summary.Failed == 0);
			CHECK(ReadText(outputDir / "cooked" / "scenes" / "a.wd") == "scene-v1");
			CHECK(std::filesystem::is_regular_file(outputDir / "cook.db.json"));

			results = pipeline.Cook(manifest, manifestPath, outputDir, false, &summary);
			CHECK(summary.Total == 2 && summary.Skipped == 2 && summary.Changed == 0);

			WriteBytes(content / "scenes" / "a.wd", "scene-v2");
			results = pipeline.Cook(manifest, manifestPath, outputDir, false, &summary);
			CHECK(summary.Changed == 1 && summary.Skipped == 1);
			CHECK(ReadText(outputDir / "cooked" / "scenes" / "a.wd") == "scene-v2");

			CookPipeline second(DefaultImporters());
			results = second.Cook(manifest, manifestPath, outputDir, false, &summary);
			CHECK(summary.Changed == 0 && summary.Skipped == 2);

			const std::filesystem::path pakPath = temp.path / "out.wpak";
			std::error_code pakEc;
			CHECK(World::Vfs::PackageProvider::BuildFromDirectory(outputDir / "cooked", pakPath, pakEc));
			std::shared_ptr<World::Vfs::PackageProvider> provider =
				World::Vfs::PackageProvider::Open(pakPath, pakEc);
			CHECK(provider != nullptr);
			std::vector<uint8_t> bytes;
			CHECK(provider->Open("scenes/a.wd", bytes, pakEc));
			CHECK(std::string(bytes.begin(), bytes.end()) == "scene-v2");
		}

		{
			const std::vector<std::shared_ptr<IAssetImporter>> importers = DefaultImporters();
			CHECK(importers.size() == 6);
			CHECK(importers[0]->Name() == "Scene" && importers[0]->Version() == 1);
			CHECK(importers[2]->Name() == "Model" && importers[2]->Version() == 1);
			CHECK(importers[3]->Name() == "MaterialShader" && importers[3]->Version() == 3);
			CHECK(importers[4]->Name() == "Cloth" && importers[4]->Version() == 1);
			CHECK(importers[4]->Matches("cloth/sail.wcloth") && importers[4]->Matches("CAPE.WCLOTH"));
			CHECK(!importers[4]->Matches("materials/linen.wmat"));
			CHECK(importers.back()->Name() == "PassThrough");
			const std::shared_ptr<IAssetImporter> script = FindImporter(importers, "Script");
			CHECK(script != nullptr);
			CHECK(script->Version() == 2);
			CHECK(script->Matches("scripts/Test.lua"));
			CHECK(script->Matches("scripts/Typed.luau"));
			CHECK(!script->Matches("scenes/a.wd"));
			CHECK(!script->Matches("textures/x.png"));
			CHECK(!importers[0]->Matches("scripts/Typed.luau"));

			const std::filesystem::path content = temp.path / "script-content";
			const std::string luaSource = "local W7 = 41\nreturn W7 + 1\n";
			const std::string luauSource = "local n: number = 2\nreturn n * 3\n";
			WriteBytes(content / "scripts" / "Test.lua", luaSource);
			WriteBytes(content / "scripts" / "Typed.luau", luauSource);

			std::string error;
			ProjectManifest manifest;
			manifest.Id = "com.test.scripts";
			manifest.ContentRoot = "script-content";
			manifest.StartScene = "scripts/Test.lua";
			manifest.Packages = { "packages/Base.wpak" };
			const std::filesystem::path manifestPath = temp.path / "scripts.we.yaml";
			CHECK(ProjectManifest::Save(manifestPath, manifest, &error));
			const std::filesystem::path outputDir = temp.path / "script-cooked";

			CookPipeline pipeline(DefaultImporters());
			CookSummary summary;
			std::vector<CookEntryResult> results =
				pipeline.Cook(manifest, manifestPath, outputDir, false, &summary);
			CHECK(summary.Total == 2 && summary.Changed == 2 && summary.Skipped == 0 && summary.Failed == 0);
			CHECK(results.size() == 2 && !results[0].Failed && !results[1].Failed);

			const std::filesystem::path luaArtifact = outputDir / "cooked" / "scripts" / "Test.lua";
			const std::filesystem::path luauArtifact = outputDir / "cooked" / "scripts" / "Typed.luau";
			const std::vector<uint8_t> luaBytes = ReadBytes(luaArtifact);
			const std::vector<uint8_t> luauBytes = ReadBytes(luauArtifact);
			CHECK(StartsWithWsl1(luaBytes));
			CHECK(StartsWithWsl1(luauBytes));
			CHECK(luaBytes.size() != luaSource.size());
			CHECK(luauBytes.size() != luauSource.size());
			std::printf("[W7-2] (4) containers: Test.lua %zu bytes (source %zu), Typed.luau %zu bytes (source %zu)\n",
				luaBytes.size(), luaSource.size(), luauBytes.size(), luauSource.size());

			std::vector<uint8_t> payload;
			CHECK(ScriptArtifact::Unpack("scripts/Test.lua", luaBytes.data(), luaBytes.size(), payload, &error));
			CHECK(!payload.empty());
			CHECK(payload.size() == luaBytes.size() - 28);
			World::LuauVm vm;
			CHECK(vm.Init(&error));
			const World::ScriptTableRef environment = vm.CreateEnvironment();
			CHECK(environment.IsValid());
			World::ScriptFunctionRef function =
				vm.LoadChunk(luaBytes, "scripts/Test.lua", environment, &error);
			CHECK(function.IsValid());
			World::ScriptValue returned;
			CHECK(function.Call(nullptr, 0, &returned, &error));
			double value = 0.0;
			CHECK(returned.AsNumber(&value));
			CHECK(value == 42.0);
			vm.Shutdown();

			pipeline.Cook(manifest, manifestPath, outputDir, false, &summary);
			CHECK(summary.Changed == 0 && summary.Skipped == 2 && summary.Failed == 0);
			pipeline.Cook(manifest, manifestPath, outputDir, false, &summary);
			CHECK(summary.Changed == 0 && summary.Skipped == 2);
			WriteBytes(content / "scripts" / "Test.lua", "return 7\n");
			pipeline.Cook(manifest, manifestPath, outputDir, false, &summary);
			CHECK(summary.Changed == 1 && summary.Skipped == 1 && summary.Failed == 0);
			const std::vector<uint8_t> changedBytes = ReadBytes(luaArtifact);
			CHECK(StartsWithWsl1(changedBytes));
			CHECK(changedBytes != luaBytes);
			CHECK(ReadBytes(luauArtifact) == luauBytes);
			std::printf("[W7-2] (4) incremental: 2 changed -> 2 skipped -> 1 changed/1 skipped\n");
		}

		{
			const std::filesystem::path badSource = temp.path / "bad-content" / "scripts" / "Broken.lua";
			WriteBytes(badSource, "local x = \n");

			const std::shared_ptr<IAssetImporter> script = FindImporter(DefaultImporters(), "Script");
			CHECK(script != nullptr);
			ImportRequest request;
			request.LogicalPath = "scripts/Broken.lua";
			request.Source = badSource;
			std::error_code importEc;
			const ImportResult imported = script->Import(request, importEc);
			CHECK(!imported.Ok);
			CHECK(imported.Data.empty());
			CHECK(imported.Fingerprint == 0);
			CHECK(Contains(imported.Error, "compile error"));
			CHECK(Contains(imported.Error, "scripts/Broken.lua"));
			CHECK(importEc == std::make_error_code(std::errc::invalid_argument));
			std::printf("[W7-2] (5) bad script: ec=%s | error=%s\n",
				importEc.message().c_str(), imported.Error.c_str());

			std::string error;
			ProjectManifest manifest;
			manifest.Id = "com.test.badscripts";
			manifest.ContentRoot = "bad-content";
			manifest.StartScene = "scripts/Broken.lua";
			manifest.Packages = { "packages/Base.wpak" };
			const std::filesystem::path manifestPath = temp.path / "bad-scripts.we.yaml";
			CHECK(ProjectManifest::Save(manifestPath, manifest, &error));
			const std::filesystem::path outputDir = temp.path / "bad-script-cooked";

			CookPipeline pipeline(DefaultImporters());
			CookSummary summary;
			const std::vector<CookEntryResult> results =
				pipeline.Cook(manifest, manifestPath, outputDir, false, &summary);
			CHECK(summary.Total == 1 && summary.Failed == 1 && summary.Changed == 0);
			CHECK(results.size() == 1 && results[0].Failed);
			CHECK(Contains(results[0].Error, "compile error"));
			CHECK(!std::filesystem::exists(outputDir / "cooked" / "scripts" / "Broken.lua"));
			std::printf("[W7-2] (5) cook gate: 1/1 failed, no artifact written\n");
		}

		{
			const std::shared_ptr<IAssetImporter> shader = FindImporter(DefaultImporters(), "MaterialShader");
			CHECK(shader != nullptr);
			CHECK(shader->Version() == 3);
			CHECK(shader->Matches("shaders/Glow.slang"));
			CHECK(!shader->Matches("shaders/Glow.hlsl"));
			CHECK(!shader->Matches("materials/glass.wmat"));
			CHECK(!shader->Matches("scenes/a.wd"));
			CHECK(!shader->Matches("textures/x.png"));

			const std::filesystem::path content = temp.path / "shader-content";
			const std::filesystem::path source = content / "shaders" / "Glow.slang";
			const std::string firstSource =
				"//! param Float Roughness = 0.25 [0,1]\n"
				"Surface Evaluate(MaterialInputs input)\n"
				"{\n"
				"    Surface surface = MakeDefaultSurface();\n"
				"    surface.Roughness = Roughness;\n"
				"    return surface;\n"
				"}\n";
			WriteBytes(source, firstSource);

			std::string error;
			ProjectManifest manifest;
			manifest.Id = "com.test.shaders";
			manifest.ContentRoot = "shader-content";
			manifest.StartScene = "shaders/Glow.slang";
			manifest.Packages = { "packages/Base.wpak" };
			const std::filesystem::path manifestPath = temp.path / "shaders.we.yaml";
			CHECK(ProjectManifest::Save(manifestPath, manifest, &error));
			const std::filesystem::path outputDir = temp.path / "shader-cooked";

			CookPipeline pipeline(DefaultImporters());
			CookSummary summary;
			pipeline.Cook(manifest, manifestPath, outputDir, false, &summary);
			CHECK(summary.Total == 1 && summary.Changed == 1 && summary.Failed == 0);
			const std::filesystem::path artifact = outputDir / "cooked" / "shaders" / "Glow.slang";
			CHECK(ReadText(artifact) == firstSource);

			pipeline.Cook(manifest, manifestPath, outputDir, false, &summary);
			CHECK(summary.Changed == 0 && summary.Skipped == 1 && summary.Failed == 0);
			const std::string secondSource =
				"//! param Float Roughness = 0.5 [0,1]\n"
				"Surface Evaluate(MaterialInputs input)\n"
				"{\n"
				"    Surface surface = MakeDefaultSurface();\n"
				"    surface.Roughness = Roughness;\n"
				"    return surface;\n"
				"}\n";
			WriteBytes(source, secondSource);
			pipeline.Cook(manifest, manifestPath, outputDir, false, &summary);
			CHECK(summary.Changed == 1 && summary.Skipped == 0 && summary.Failed == 0);
			CHECK(ReadText(artifact) == secondSource);
			std::printf("[Slang-B1] (5b) .slang cook: 1 changed -> 1 skipped -> 1 changed (content hash)\n");
		}

		{
			const std::vector<std::shared_ptr<IAssetImporter>> importers = DefaultImporters();
			const std::shared_ptr<IAssetImporter> shader = FindImporter(importers, "MaterialShader");
			const std::shared_ptr<IAssetImporter> passThrough = importers.back();
			CHECK(shader != nullptr);
			CHECK(passThrough->Name() == "PassThrough");
			CHECK(!shader->Matches("shaders/Legacy.hlsl"));
			CHECK(passThrough->Matches("shaders/Legacy.hlsl"));

			const std::filesystem::path legacyContent = temp.path / "legacy-shader-content";
			const std::filesystem::path legacySource = legacyContent / "shaders" / "Legacy.hlsl";
			const std::string legacyText =
				"//! param Float Roughness = 0.25 [0,1]\n"
				"Surface Evaluate(MaterialInputs input)\n"
				"{\n"
				"    Surface surface = MakeDefaultSurface();\n"
				"    surface.Roughness = Roughness;\n"
				"    return surface;\n"
				"}\n";
			WriteBytes(legacySource, legacyText);

			ImportRequest request;
			request.LogicalPath = "shaders/Legacy.hlsl";
			request.Source = legacySource;
			std::error_code legacyEc;
			const ImportResult imported = passThrough->Import(request, legacyEc);
			CHECK(imported.Ok);
			CHECK(!legacyEc);
			CHECK(imported.Data.size() == legacyText.size());
			CHECK(imported.Warnings.empty());

			std::string error;
			ProjectManifest legacyManifest;
			legacyManifest.Id = "com.test.legacy.shaders";
			legacyManifest.ContentRoot = "legacy-shader-content";
			legacyManifest.StartScene = "shaders/Legacy.hlsl";
			legacyManifest.Packages = { "packages/Base.wpak" };
			const std::filesystem::path legacyManifestPath = temp.path / "legacy-shaders.we.yaml";
			CHECK(ProjectManifest::Save(legacyManifestPath, legacyManifest, &error));
			const std::filesystem::path legacyOutputDir = temp.path / "legacy-shader-cooked";

			CookPipeline legacyPipeline(importers);
			CookSummary legacySummary;
			const std::vector<CookEntryResult> legacyResults =
				legacyPipeline.Cook(legacyManifest, legacyManifestPath, legacyOutputDir, false, &legacySummary);
			CHECK(legacySummary.Total == 1 && legacySummary.Changed == 1 && legacySummary.Failed == 0);
			CHECK(legacySummary.Warnings == 0 && legacySummary.WarningMessages == 0);
			CHECK(legacyResults.size() == 1 && legacyResults[0].Path == "shaders/Legacy.hlsl");
			CHECK(legacyResults[0].Warnings.empty());
			const std::filesystem::path legacyArtifact =
				legacyOutputDir / "cooked" / "shaders" / "Legacy.hlsl";
			CHECK(ReadText(legacyArtifact) == legacyText);

			CookSummary legacySkipSummary;
			const std::vector<CookEntryResult> legacySkipResults = legacyPipeline.Cook(
				legacyManifest, legacyManifestPath, legacyOutputDir, false, &legacySkipSummary);
			CHECK(legacySkipSummary.Changed == 0 && legacySkipSummary.Skipped == 1);
			CHECK(legacySkipSummary.Warnings == 0 && legacySkipSummary.WarningMessages == 0);
			CHECK(legacySkipResults.size() == 1 && legacySkipResults[0].Warnings.empty());
			std::printf("[Slang-B1sk] (5c) .hlsl is not a MaterialShader type: PassThrough copy, "
				"0 import warnings\n");
		}

		{
			const std::filesystem::path content = temp.path / "rename-content";
			const std::filesystem::path oldSource = content / "shaders" / "Renamed.hlsl";
			const std::filesystem::path newSource = content / "shaders" / "Renamed.slang";
			const std::string shaderText =
				"// Slang-B1w rename fixture\n"
				"Surface Evaluate(MaterialInputs input)\n"
				"{\n"
				"    return MakeDefaultSurface();\n"
				"}\n";
			WriteBytes(oldSource, shaderText);

			std::string error;
			ProjectManifest manifest;
			manifest.Id = "com.test.rename";
			manifest.ContentRoot = "rename-content";
			manifest.StartScene = "shaders/Renamed.hlsl";
			manifest.Packages = { "packages/Base.wpak" };
			const std::filesystem::path manifestPath = temp.path / "rename.we.yaml";
			CHECK(ProjectManifest::Save(manifestPath, manifest, &error));
			const std::filesystem::path outputDir = temp.path / "rename-cooked";

			CookPipeline pipeline(DefaultImporters());
			CookSummary summary;
			pipeline.Cook(manifest, manifestPath, outputDir, false, &summary);
			CHECK(summary.Total == 1 && summary.Changed == 1 && summary.Failed == 0);
			CHECK(ReadText(outputDir / "cooked" / "shaders" / "Renamed.hlsl") == shaderText);
			CHECK(Contains(ReadText(outputDir / "cook.db.json"), "shaders/Renamed.hlsl"));

			pipeline.Cook(manifest, manifestPath, outputDir, false, &summary);
			CHECK(summary.Changed == 0 && summary.Skipped == 1 && summary.Failed == 0);

			std::error_code renameEc;
			std::filesystem::rename(oldSource, newSource, renameEc);
			CHECK(!renameEc);
			pipeline.Cook(manifest, manifestPath, outputDir, false, &summary);
			CHECK(summary.Total == 1 && summary.Changed == 1 && summary.Skipped == 0 && summary.Failed == 0);
			CHECK(ReadText(outputDir / "cooked" / "shaders" / "Renamed.slang") == shaderText);
			const std::string database = ReadText(outputDir / "cook.db.json");
			CHECK(Contains(database, "shaders/Renamed.slang"));
			CHECK(!Contains(database, "shaders/Renamed.hlsl"));
			std::printf("[Slang-B1w] (5d) .hlsl -> .slang rename: 1 skipped before, "
				"1 changed after (unknown type -> MaterialShader)\n");
		}

		{
			const std::filesystem::path content = temp.path / "version-content";
			WriteBytes(content / "assets" / "thing.vsrc", "version-payload");

			std::string error;
			ProjectManifest manifest;
			manifest.Id = "com.test.versioned";
			manifest.ContentRoot = "version-content";
			manifest.StartScene = "assets/thing.vsrc";
			manifest.Packages = { "packages/Base.wpak" };
			const std::filesystem::path manifestPath = temp.path / "versioned.we.yaml";
			CHECK(ProjectManifest::Save(manifestPath, manifest, &error));
			const std::filesystem::path outputDir = temp.path / "version-cooked";

			CookPipeline v1Pipeline({ std::make_shared<VersionedCopyImporter>(1) });
			CookSummary summary;
			v1Pipeline.Cook(manifest, manifestPath, outputDir, false, &summary);
			CHECK(summary.Total == 1 && summary.Changed == 1 && summary.Failed == 0);
			const std::string v1Database = ReadText(outputDir / "cook.db.json");

			v1Pipeline.Cook(manifest, manifestPath, outputDir, false, &summary);
			CHECK(summary.Changed == 0 && summary.Skipped == 1 && summary.Failed == 0);

			CookPipeline v2Pipeline({ std::make_shared<VersionedCopyImporter>(2) });
			v2Pipeline.Cook(manifest, manifestPath, outputDir, false, &summary);
			CHECK(summary.Changed == 1 && summary.Skipped == 0 && summary.Failed == 0);
			const std::string v2Database = ReadText(outputDir / "cook.db.json");
			CHECK(v2Database != v1Database);
			std::printf("[Slang-B1w] (5e) importer v1 -> v2: 1 skipped at v1, 1 changed at v2 (rebaked)\n");
		}

		{
			const std::filesystem::path content = temp.path / "warning-content";
			WriteBytes(content / "assets" / "thing.vwarn", "warning-payload");

			std::string error;
			ProjectManifest manifest;
			manifest.Id = "com.test.warning";
			manifest.ContentRoot = "warning-content";
			manifest.StartScene = "assets/thing.vwarn";
			manifest.Packages = { "packages/Base.wpak" };
			const std::filesystem::path manifestPath = temp.path / "warning.we.yaml";
			CHECK(ProjectManifest::Save(manifestPath, manifest, &error));
			const std::filesystem::path outputDir = temp.path / "warning-cooked";

			CookPipeline pipeline({ std::make_shared<WarningCopyImporter>() });
			CookSummary summary;
			const std::vector<CookEntryResult> results =
				pipeline.Cook(manifest, manifestPath, outputDir, false, &summary);
			CHECK(summary.Total == 1 && summary.Changed == 1 && summary.Failed == 0);
			CHECK(summary.Warnings == 1 && summary.WarningMessages == 1);
			CHECK(results.size() == 1 && results[0].Warnings.size() == 1);
			CHECK(Contains(results[0].Warnings[0], "test import warning"));

			CookSummary skipSummary;
			const std::vector<CookEntryResult> skipResults =
				pipeline.Cook(manifest, manifestPath, outputDir, false, &skipSummary);
			CHECK(skipSummary.Changed == 0 && skipSummary.Skipped == 1);
			CHECK(skipSummary.Warnings == 1 && skipSummary.WarningMessages == 1);
			CHECK(skipResults.size() == 1 && skipResults[0].Warnings == results[0].Warnings);
			CHECK(Contains(ReadText(outputDir / "cook.db.json"), "test import warning"));
			std::printf("[Slang-B1sk] (5f) import warnings forwarded + persisted: "
				"%zu/%zu changed, %zu/%zu skipped\n",
				summary.Warnings, summary.Total, skipSummary.WarningMessages, skipSummary.Total);
		}

		std::printf("World.Asset: all checks passed\n");
		return 0;
	}
	catch (const std::exception& error)
	{
		std::fprintf(stderr, "World.Asset: FAILED: %s\n", error.what());
		return 1;
	}
}
