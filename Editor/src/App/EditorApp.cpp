#include "World/Core/EngineHostMode.h"
#include "World.h"
#include "Core/EditorCooker.h"
#include "App/EditorStartup.h"
#include "App/EditorLayer.h"
#include "Core/EditorPreferences.h"
#include "Project/ProjectLauncher.h"
#include "World/WUI/WuiLocalization.h"
#include "World/Asset/GltfImporter.h"
#include "World/Utils/Paths.h"

#include "World/Core/EntryPoint.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <future>
#include <memory>
#include <string>
#include <vector>

namespace World
{
	namespace
	{
		//
		class LocalizationHotReloadLayer : public Layer
		{
		public:
			LocalizationHotReloadLayer()
				:Layer("LocalizationHotReload")
			{
			}

			~LocalizationHotReloadLayer() override
			{
				if (m_CheckFuture.valid())
					m_CheckFuture.wait();
			}

			void OnUpdate(Timestep ts) override
			{
				if (m_CheckRunning && m_CheckFuture.valid()
					&& m_CheckFuture.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready)
				{
					const bool changed = m_CheckFuture.get();
					m_CheckRunning = false;
					if (changed)
					{
						const std::string& language = Wui::GetLanguage();
						if (!language.empty() && language != "en" && language != "en-US")
						{
							Wui::ReloadLocalization();
							WLD_CORE_INFO("[i18n] Language pack changed; hot reload complete (language {0}; generation {1})",
								language, Wui::LocalizationGeneration());
						}
					}
				}

				m_Elapsed += ts.GetSeconds();
				if (m_Elapsed < kInterval)
					return;
				m_Elapsed = 0.0f;
				const std::string& language = Wui::GetLanguage();
				if (language.empty() || language == "en" || language == "en-US")
					return;
				if (!m_CheckRunning)
				{
					m_CheckRunning = true;
					m_CheckFuture = std::async(std::launch::async, []() {
						return Wui::LocalizationFilesChanged();
					});
				}
			}

		private:
			static constexpr float kInterval = 2.0f;
			float m_Elapsed = kInterval;
			std::future<bool> m_CheckFuture;
			bool m_CheckRunning = false;
		};
	}

	class EditorApp : public Application
	{
	public:
		EditorApp(World::WorldContext& context, bool projectExplicit, bool launcherMode)
			:Application("Editor", context)
		{
			PushLayer(WLD_ENGINE_NEW(EditorLayer, projectExplicit, launcherMode));
			PushLayer(WLD_ENGINE_NEW(LocalizationHotReloadLayer));
		}
		~EditorApp()
		{

		}
	};

	Application* CreateApplication(World::WorldContext& context)
	{
		std::vector<std::string> arguments;
		for (int i = 1; i < __argc; ++i)
			arguments.emplace_back(__argv[i] ? __argv[i] : "");

		bool isCook = false;
		for (const auto& arg : arguments)
		{
			if (arg == "--cook" || arg.rfind("--cook=", 0) == 0)
			{
				isCook = true;
				break;
			}
		}
		EngineEnvironment::SetHostMode(isCook ? EngineHostMode::Tool : EngineHostMode::Editor);
		bool projectExplicit = false;
		for (size_t i = 0; i + 1 < arguments.size(); ++i)
		{
			if (arguments[i] == "--project")
			{
				World::Paths::SetProjectDirOverride(arguments[i + 1]);
				projectExplicit = true;
				break;
			}
		}
		if (!projectExplicit)
		{
			const char* environmentProject = std::getenv("WLD_PROJECT_DIR");
			projectExplicit = environmentProject != nullptr && environmentProject[0] != '\0';
		}
		bool launcherFlag = false;
		bool editorIntent = false;
		bool headlessMode = false;
		for (const std::string& argument : arguments)
		{
			if (argument == "--launcher")
			{
				launcherFlag = true;
				continue;
			}
			if (argument == "--headless")
			{
				headlessMode = true;
				editorIntent = true;
				continue;
			}
			if (argument.rfind("--ai-control=", 0) == 0 || argument == "--ai-control")
				continue;
			editorIntent = true;
		}
		if (headlessMode)
		{
			_putenv_s("WLD_HEADLESS", "1");
		}
		const bool launcherMode = !projectExplicit && !headlessMode && (launcherFlag || !editorIntent);
		for (size_t i = 0; i < arguments.size(); ++i)
		{
			if (arguments[i] == "--headless")
			{
				_putenv_s("WLD_HEADLESS", "1");
				continue;
			}
			if (arguments[i] == "-scene" && i + 1 < arguments.size())
			{
				World::Editor::SetStartupScenePath(arguments[++i]);
				continue;
			}
			if (arguments[i].rfind("--ai-control=", 0) == 0)
			{
				World::Editor::SetAiControlPort(std::atoi(arguments[i].c_str() + std::strlen("--ai-control=")));
				continue;
			}
			if (arguments[i] == "--ai-control")
			{
				if (i + 1 < arguments.size() && !arguments[i + 1].empty() && arguments[i + 1][0] >= '0' && arguments[i + 1][0] <= '9')
					World::Editor::SetAiControlPort(std::atoi(arguments[++i].c_str()));
				else
					World::Editor::SetAiControlPort(8089);
				continue;
			}
			if (arguments[i] == "--import-gltf" && i + 1 < arguments.size())
			{
				const std::filesystem::path source = arguments[i + 1];
				std::filesystem::path outputRoot = World::Paths::AssetRoot();
				std::string destinationLogicalDir;
				if (i + 2 < arguments.size() && arguments[i + 2] == "--out" && i + 3 < arguments.size())
					outputRoot = arguments[i + 3];
				for (size_t extra = i + 2; extra + 1 < arguments.size(); ++extra)
					if (arguments[extra] == "--logical")
						destinationLogicalDir = arguments[extra + 1];

				World::Asset::GltfImportResult imported;
				std::string importError;
				if (!World::Asset::ImportFile(source, outputRoot, &imported, &importError,
					destinationLogicalDir))
				{
					std::fprintf(stderr, "[import-gltf] FAILED: %s\n", importError.c_str());
					std::exit(1);
				}
				std::printf("[import-gltf] OK: %s (meshes=%u submeshes=%u nodes=%u, materials=%zu, textures=%zu)\n",
					imported.WModelPath.c_str(), imported.MeshCount, imported.SubmeshCount, imported.NodeCount,
					imported.MaterialPaths.size(), imported.TexturePaths.size());
				for (const std::string& material : imported.MaterialPaths)
					std::printf("[import-gltf]   material: %s\n", material.c_str());
				for (const std::string& texture : imported.TexturePaths)
					std::printf("[import-gltf]   texture:  %s\n", texture.c_str());
				std::exit(0);
			}
			if (arguments[i] != "--cook" || i + 1 >= arguments.size())
				continue;
			World::Editor::CookOptions options;
			options.PublishDir = arguments[i + 1];
			for (size_t next = i + 2; next < arguments.size(); )
			{
				if (arguments[next] == "--scene" && next + 1 < arguments.size())
				{
					options.StartSceneOverride = arguments[next + 1];
					next += 2;
					continue;
				}
				if (arguments[next] == "--check")
				{
					options.CheckOnly = true;
					++next;
					continue;
				}
				if (arguments[next] == "--strip-source-textures")
				{
					options.StripSourceTextures = true;
					++next;
					continue;
				}
				if (arguments[next].rfind("--languages=", 0) == 0)
				{
					const std::string list = arguments[next].substr(std::strlen("--languages="));
					size_t start = 0;
					for (;;)
					{
						const size_t comma = list.find(',', start);
						std::string language = list.substr(start,
							comma == std::string::npos ? std::string::npos : comma - start);
						const size_t first = language.find_first_not_of(" \t");
						const size_t last = language.find_last_not_of(" \t");
						language = first == std::string::npos ? std::string()
							: language.substr(first, last - first + 1);
						if (!language.empty())
							options.Languages.push_back(language);
						if (comma == std::string::npos)
							break;
						start = comma + 1;
					}
					++next;
					continue;
				}
				break;
			}

			std::string languageList;
			for (const std::string& language : options.Languages)
			{
				if (!languageList.empty())
					languageList += ",";
				languageList += language;
			}
			std::printf("[cook] publish dir: %s (languages: %s, strip source textures: %s)\n",
				options.PublishDir.string().c_str(), languageList.empty() ? "(all)" : languageList.c_str(),
				options.StripSourceTextures ? "yes" : "no");
			const World::Editor::CookResult cooked = World::Editor::CookProject(options);
			if (cooked.Ok)
			{
				std::printf("[cook] OK: %zu assets (%zu changed), %zu shader artifacts, "
					"%zu textures (%zu baked, %zu uptodate, %zu stripped), "
					"%zu localization files (%zu languages), "
					"%zu level chunk(s) (%zu entities)\n",
					cooked.AssetsTotal, cooked.AssetsChanged, cooked.ShaderArtifacts,
					cooked.TextureBaked + cooked.TextureUpToDate + cooked.TextureSkipped,
					cooked.TextureBaked, cooked.TextureUpToDate, cooked.StrippedSourceTextures,
					cooked.LocalizationFiles, cooked.LocalizationLanguages,
					cooked.LevelChunksCooked, cooked.LevelEntitiesCooked);
				std::exit(0);
			}
			std::fprintf(stderr, "[cook] FAILED: %s\n", cooked.Error.c_str());
			std::exit(1);
		}

		if (headlessMode && World::Editor::AiControlPort() <= 0)
		{
			World::Editor::SetAiControlPort(8089);
		}

		World::Wui::ClearLocalizationLayers();
		World::Wui::RegisterLocalizationLayer("engine",
			std::filesystem::path(WLD_WORLD_DIR) / "assets" / "localization", 0);
		World::Wui::RegisterLocalizationLayer("editor",
			std::filesystem::path(WLD_EDITOR_DIR) / "assets" / "localization", 100);

		std::filesystem::path foundManifest;
		if (World::Asset::ProjectManifest::Locate(std::filesystem::current_path(), &foundManifest))
		{
			World::Asset::ProjectManifest manifest;
			std::string error;
			if (World::Asset::ProjectManifest::Load(foundManifest, &manifest, &error))
			{
				const auto projLocDir = manifest.ResolveContentRoot(foundManifest) / "localization";
				if (std::filesystem::is_directory(projLocDir))
				{
					World::Wui::RegisterLocalizationLayer("project", projLocDir, 200);
				}
			}
		}
		// Keep startup preferences and recent projects in the same profile.
		// StorePath isolates both when a headless session supplies a layout.
		const auto preferenceRoot = World::Editor::ProjectLauncher::StorePath().parent_path();
		std::filesystem::create_directories(preferenceRoot);
		World::Editor::EditorPreferences::Get().Load(preferenceRoot / "editor-prefs.json");
		World::Editor::EditorPreferences::Get().Apply();
		if (World::Editor::AiControlPort() <= 0)
		{
			const int preferencePort = World::Editor::EditorPreferences::Get().Data().AiControlPort;
			if (preferencePort > 0)
			{
				World::Editor::SetAiControlPort(preferencePort);
				WLD_CORE_INFO("AI channel port from editor preferences: {0}", preferencePort);
			}
		}
		std::unique_ptr<World::LauncherBootScope> launcherBoot;
		if (launcherMode)
			launcherBoot = std::make_unique<World::LauncherBootScope>();
		Application* editor = new EditorApp(context, projectExplicit, launcherMode);
		launcherBoot.reset();
		return editor;
	}
}
