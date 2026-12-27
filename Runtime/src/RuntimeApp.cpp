#include "World/Core/EngineHostMode.h"
#include "wldpch.h"
#include "World.h"
#include "RuntimeLayer.h"
// Entry point of the Runtime executable: defines RuntimeApp and implements CreateApplication.
#include "World/Core/EntryPoint.h"
#include "World/Utils/Paths.h"
#include "World/Asset/ProjectManifest.h"
#include "World/Asset/RolePackaging.h"
#include "World/WUI/LocalizationSettings.h"
#include "World/WUI/WuiLocalization.h"
#include "World/Audio/AudioSystem.h"

#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <stdexcept>

namespace World
{
	namespace
	{
		// WLD-L10N-S2: packaged language layers live next to the executable: `<exe>/localization/{engine,project}/<language>/**`.
		// Resolve the module path independent of process CWD so double-click and shortcuts both work.
		// the same anchoring rule as the packaged Game.dll lookup (GameModuleHost.cpp).
		std::filesystem::path ExecutableDirectory()
		{
			wchar_t executablePathBuffer[32768];
			const DWORD length = GetModuleFileNameW(nullptr, executablePathBuffer, 32768);
			if (!length || length >= 32768)
				return {};
			return std::filesystem::path(executablePathBuffer).parent_path();
		}

		// PROJ-1 P4: startup options `--project <dir>` (also `--project=<dir>`), `--ai-control=<port>`, and `--headless`.
		// Must take effect **before** the Application constructor: the base constructor calls MountProjectContent()
		// to locate the project manifest, so doing it in the RuntimeApp constructor body is too late. It takes precedence over WLD_PROJECT_DIR.
		// (guaranteed inside Paths) and matches the editor-side --project semantics.
		bool ApplyCommandLineProject()
		{
			bool explicitProject = false;
			if (const char* envPort = std::getenv("WLD_RUNTIME_AI_PORT"))
			{
				const int parsed = std::atoi(envPort);
				if (parsed > 0)
					SetRuntimeAiControlPort(parsed);
			}

			bool headless = false;
			for (int index = 1; index < __argc; ++index)
			{
				const char* argument = __argv[index];
				if (!argument)
					continue;
				if (std::strcmp(argument, "--headless") == 0)
				{
					headless = true;
					_putenv_s("WLD_HEADLESS", "1");
					continue;
				}
				if (std::strncmp(argument, "--ai-control=", 13) == 0)
				{
					const int port = std::atoi(argument + 13);
					if (port > 0)
						SetRuntimeAiControlPort(port);
					continue;
				}
				if (std::strcmp(argument, "--ai-control") == 0)
				{
					if (index + 1 < __argc && __argv[index + 1] && __argv[index + 1][0] >= '0' && __argv[index + 1][0] <= '9')
					{
						SetRuntimeAiControlPort(std::atoi(__argv[++index]));
					}
					else
					{
						SetRuntimeAiControlPort(8089);
					}
					continue;
				}
				if (std::strcmp(argument, "--project") == 0)
				{
					if (index + 1 >= __argc || !__argv[index + 1] || !__argv[index + 1][0])
					{
						WLD_CORE_WARN("[runtime] --project is missing a directory argument; ignoring");
						continue;
					}
					World::Paths::SetProjectDirOverride(__argv[++index]);
					explicitProject = true;
					WLD_CORE_INFO("[runtime] --project override: {0}", World::Paths::ProjectDir().string());
					continue;
				}
				if (std::strncmp(argument, "--project=", 10) == 0)
				{
					World::Paths::SetProjectDirOverride(argument + 10);
					explicitProject = true;
					WLD_CORE_INFO("[runtime] --project override: {0}", World::Paths::ProjectDir().string());
					continue;
				}
				if (std::strncmp(argument, "--keys=", 7) == 0)
				{
					_putenv_s("WLD_INPUT_SCRIPT", argument + 7);
					continue;
				}
				if (std::strcmp(argument, "--keys") == 0)
				{
					if (index + 1 < __argc && __argv[index + 1])
					{
						_putenv_s("WLD_INPUT_SCRIPT", __argv[++index]);
					}
					continue;
				}
			}

			if (headless && GetRuntimeAiControlPort() <= 0)
			{
				SetRuntimeAiControlPort(8089);
			}
			return explicitProject;
		}

		// Do this before Application mounts content or initializes a window.
		// Keep the caller's cwd intact for relative status and stop paths.
		bool SelectPublishedProject(bool explicitProject)
		{
			namespace fs = std::filesystem;
			const auto root = ExecutableDirectory();
			const bool packaged = Asset::HasNetworkPackage(root);
			const auto& selected = Paths::ProjectDir();
			std::error_code ec;
			const auto ordinary = explicitProject || !fs::is_regular_file(root / "runtime.package", ec) ? selected : root;
			if (!packaged && !ordinary.empty() && fs::is_regular_file(ordinary / "runtime.package", ec))
			{
				Asset::ProjectManifest manifest;
				std::string error, header;
				std::ifstream marker(ordinary / "runtime.package", std::ios::binary);
				if (!std::getline(marker, header) || header != "WorldRuntime/1" ||
					!Asset::ProjectManifest::Load(ordinary / "project.we.yaml", &manifest, &error) ||
					manifest.ContentRoot != "assets" || manifest.Packages.size() != 1 ||
					!fs::is_regular_file(ordinary / "bin/Game.dll") || Asset::HasNetworkPackage(ordinary))
					throw std::runtime_error("invalid runtime package: " + error);
				const auto archive = fs::u8path(manifest.Packages.front()).lexically_normal();
				if (archive.empty() || archive.has_root_path() || *archive.begin() == ".." ||
					!fs::is_regular_file(ordinary / archive))
					throw std::runtime_error("missing or invalid runtime archive");
				for (std::string line; std::getline(marker, line);)
				{
					const auto file = fs::u8path(line).lexically_normal();
					if (file.empty() || file.has_root_path() || *file.begin() == ".." ||
						!fs::is_regular_file(ordinary / "assets" / file))
						throw std::runtime_error("missing or invalid runtime boot file: " + line);
				}
				if (marker.bad()) throw std::runtime_error("unable to read the runtime boot manifest");
				Paths::SetProjectDirOverride(ordinary);
				Paths::SetAssetRootOverride(ordinary / "assets");
				Paths::SetEngineContentRootOverride(ordinary / "Engine/content");
				WLD_CORE_INFO("[runtime] published project={0} archive={1}", ordinary.u8string(), archive.u8string());
				return true;
			}
			if ((packaged && explicitProject && !fs::equivalent(root, selected, ec)) ||
				(!packaged && (Asset::HasNetworkPackage(selected) ||
					(fs::exists("project.we.yaml") && Asset::HasNetworkPackage(fs::current_path())))))
			{
				throw std::runtime_error("a published runtime must use its own project and Game.dll");
			}
			if (packaged)
			{
				if (!fs::is_regular_file(root / "project.we.yaml") || !fs::is_regular_file(root / "network.role") ||
					!fs::is_regular_file(root / "network.wpak"))
				{
					throw std::runtime_error("incomplete network package beside Runtime.exe");
				}
				Paths::SetProjectDirOverride(root);
				Paths::SetEngineContentRootOverride(root / "Engine/content");
			}
			return packaged;
		}

		// Two packaged layers: engine (library content/engine keys, priority 0) -> project (project overrides and text, 100).
		// Do not register missing directories; missing translations always fall back to inline English.
		// Neither layer exists = development tree layout (exe under build/x64-<cfg>/Runtime/<cfg>/) -> keep legacy behavior:
		// a single project language directory (`<current project root>/assets/localization`).
		void RegisterRuntimeLocalizationLayers()
		{
			const bool ordinary = std::filesystem::is_regular_file(Paths::ProjectFile("runtime.package"));
			const std::filesystem::path executableDirectory = ordinary ? Paths::ProjectDir() : ExecutableDirectory();
			std::error_code ec;
			const std::filesystem::path engineLayer = executableDirectory / "localization" / "engine";
			// Role packages keep the project layer under their own assets root.
			// Never pick up localization from the caller's working directory.
			const bool network = !ordinary && Asset::HasNetworkPackage(executableDirectory);
			const auto projectLayer = network ? executableDirectory / "assets" / "localization"
				: executableDirectory / "localization" / "project";
			const bool enginePresent = !executableDirectory.empty()
				&& std::filesystem::is_directory(engineLayer, ec);
			const bool projectPresent = !executableDirectory.empty()
				&& std::filesystem::is_directory(projectLayer, ec);
			const bool developerOverride = !ordinary && std::filesystem::is_regular_file(executableDirectory / "runtime.package", ec);
			if (developerOverride || (!enginePresent && !projectPresent && !ordinary && !network))
			{
				const std::filesystem::path sourceEngine =
					std::filesystem::path(WLD_WORLD_DIR) / "assets" / "localization";
				const std::filesystem::path sourceProject = World::Paths::AssetRoot() / "localization";
				const bool sourceEnginePresent = std::filesystem::is_directory(sourceEngine, ec);
				const bool sourceProjectPresent = std::filesystem::is_directory(sourceProject, ec);
				Wui::ClearLocalizationLayers();
				if (sourceEnginePresent)
					Wui::RegisterLocalizationLayer("engine", sourceEngine, 0);
				if (sourceProjectPresent)
					Wui::RegisterLocalizationLayer("project", sourceProject, 100);
				if (!sourceEnginePresent && !sourceProjectPresent)
					Wui::SetLocalizationDirectory(sourceProject);
				WLD_CORE_INFO("[runtime] development language layers: engine={0} project={1}",
					sourceEnginePresent ? sourceEngine.string() : std::string("(missing)"),
					sourceProjectPresent ? sourceProject.string() : std::string("(missing)"));
				return;
			}
			Wui::ClearLocalizationLayers();
			if (enginePresent)
				Wui::RegisterLocalizationLayer("engine", engineLayer, 0);
			if (projectPresent)
				Wui::RegisterLocalizationLayer("project", projectLayer, 100);
			WLD_CORE_INFO("[runtime] packaged language layers: engine={0} project={1}",
				enginePresent ? engineLayer.string() : std::string("(missing)"),
				projectPresent ? projectLayer.string() : std::string("(missing)"));
		}
	}

	class RuntimeApp : public Application
	{
	public:
		RuntimeApp(World::WorldContext& context)
			:Application("Runtime", context)
		{
			RegisterRuntimeLocalizationLayers();
			{
				std::filesystem::path manifestPath;
				if (Asset::ProjectManifest::Locate(std::filesystem::current_path(), &manifestPath))
					LocalizationSettings::LoadFromProject(std::filesystem::current_path());
			}
			Audio::AudioSystem::Get().Initialize(false);
			try { PushLayer(WLD_ENGINE_NEW(RuntimeLayer)); }
			catch (...)
			{
				Audio::AudioSystem::Get().Shutdown();
				throw;
			}
		}

		~RuntimeApp()
		{
			Audio::AudioSystem::Get().Shutdown();
		}
	};

	Application* CreateApplication(World::WorldContext& context) try
	{
		const bool published = SelectPublishedProject(ApplyCommandLineProject());

		const bool headless = (std::getenv("WLD_HEADLESS") != nullptr && std::strcmp(std::getenv("WLD_HEADLESS"), "1") == 0);
		if (headless)
		{
			EngineEnvironment::SetHostMode(EngineHostMode::Headless);
		}
		else
		{
			const std::filesystem::path exeDir = ExecutableDirectory();
			std::error_code ec;
			const bool hasLocalManifest = !exeDir.empty() && std::filesystem::is_regular_file(exeDir / "project.we.yaml", ec);
			const bool hasDevBuildRoot = std::filesystem::is_directory(exeDir / "../../../Engine", ec);
			if (published || (hasLocalManifest && !hasDevBuildRoot && !std::filesystem::is_regular_file(exeDir / "runtime.package", ec)))
				EngineEnvironment::SetHostMode(EngineHostMode::Packaged);
			else
				EngineEnvironment::SetHostMode(EngineHostMode::Runtime);
		}

		return new RuntimeApp(context);
	}
	catch (const std::exception& error)
	{
		// Let the partially initialized host unwind before its WorldContext.
		std::fprintf(stderr, "[runtime] %s\n", error.what());
		return nullptr;
	}
}
