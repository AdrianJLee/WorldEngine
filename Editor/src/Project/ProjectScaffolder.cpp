#include "wldpch.h"
#include "Project/ProjectScaffolder.h"

#include "World/Asset/ProjectManifest.h"
#include "World/Core/Core.h"
#include "World/Core/WorldContext.h"
#include "World/Scene/Scene.h"
#include "World/Scene/Components.h"
#include "World/Scene/Entity.h"
#include "World/Scene/SceneSerializer.h"
#include "World/Script/Runtime/HotReload.h"
#include "World/WUI/WuiJson.h"
#include "World/WUI/WuiLocalization.h"

#include <cctype>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <iterator>
#include <optional>
#include "World/Level/Authoring/LevelCatalog.h"
#include "World/Level/Authoring/LevelPackage.h"

#include <random>
#include <system_error>

namespace World::Editor
{
	namespace
	{
		namespace fs = std::filesystem;

		constexpr const char* kStandardVersion = "1.0.0";
		constexpr const char* kStandardContentRoot = "assets";
		constexpr const char* kStandardStartScene = "scenes/Main.wlevel";

		constexpr const char* kManifestFileName = "project.we.yaml";
		constexpr const char* kMainSceneRelative = "assets/scenes/Main.wlevel";
		constexpr const char* kMainLevelId = "Main";

		constexpr const char* kTemplateManifestName = "template.json";
		constexpr const char* kTemplateDirectoryPrefix = "project-";

		constexpr const char* kRequiredTemplateEntries[] = {
			"assets/levels/",
			"assets/input.weinput",
			"assets/materials/",
			"assets/models/",
			"assets/prefabs/",
			"assets/scenes/",
			"assets/scripts/systems/",
			"assets/scripts/templates/WorldScript.lua",
			"assets/shaders/",
			"assets/textures/",
			"src/Components/",
			"src/Systems/",
			"src/README.md",
		};

		fs::path RepoRoot()
		{
			return fs::u8path(WLD_REPO_ROOT);
		}

		// A template.json may describe content, but can never supply an executable,
		// a script path or extra command-line arguments.
		struct NetworkExample
		{
			const char* Id;
			const char* Language;
			const char* Mode;
			const char* Name;
			const char* Description;
			bool BoundFields = false;
		};
		constexpr NetworkExample kNetworkExamples[] = {
			{ "network-luau-vault", "luau", "vault", "Co-op Vault (Luau)",
				"NetworkCoop: two players compete for one key and unlock the vault. All gameplay runs in Luau." },
			{ "network-luau-motion", "luau", "motion", "Co-op Motion (Luau)",
				"NetworkCoop: move two players with client prediction, server corrections and interpolation." },
			{ "network-luau-turn", "luau", "turn", "Co-op Turns (Luau)",
				"NetworkCoop: take turns playing cards to move the key. Each player sees only their own hand." },
			{ "network-luau-range", "luau", "range", "Co-op Range (Luau)",
				"NetworkCoop: push a crate across a shooting range and test hits against moving cover." },
			{ "network-cpp-vault", "cpp", "vault", "Co-op Vault (C++)",
				"NetworkCoop: C++ handles the key, vault and UI. Build the project's Game.dll before playing." },
			{ "network-mixed-vault", "mixed", "vault", "Co-op Vault (Mixed)",
				"NetworkCoop: C++ decides who gets the key. Luau runs the client UI. Build the project's Game.dll before playing." },
			{ "network-luau-fields", "luau", "vault", "Vault Color Sync (Luau)",
				"NetworkCoop automatically syncs the vault door color. Take the key to turn the door amber, then open it to turn it green.", true },
		};
		constexpr const char* kNetworkScene = "scenes/NetworkCoop.wlevel";

		const NetworkExample* FindNetworkExample(const std::string& id)
		{
			for (const auto& example : kNetworkExamples)
				if (id == example.Id)
					return &example;
			return nullptr;
		}

		std::string ResolveNetworkGenerator(fs::path& interpreter, fs::path& script)
		{
			std::error_code ec;
#if defined(WLD_PLATFORM_WINDOWS) && defined(WLD_PUBLISH_PYTHON)
			interpreter = fs::u8path(WLD_PUBLISH_PYTHON);
#endif
			if (!interpreter.is_absolute() || !fs::is_regular_file(interpreter, ec))
				return Wui::Tr("network.templates.python",
					"NetworkCoop requires Python 3.10 or later. Configure and rebuild the editor with Python installed.");
			// Resolve the engine root first. Reject links or junctions that redirect
			// the tool to another location, even if they use the expected file name.
			const auto root = fs::canonical(RepoRoot(), ec);
			script = root / "tools/network/CreateExample.py";
			if (ec || !script.is_absolute() || !fs::is_regular_file(script, ec) || fs::canonical(script, ec) != script)
				return Wui::Tr("network.templates.generator",
					"Restore tools/network/CreateExample.py in this editor's engine directory to create NetworkCoop projects.");
			return {};
		}

		ProjectScaffolder::TemplateInfo NetworkTemplateInfo(const NetworkExample& example)
		{
			ProjectScaffolder::TemplateInfo info;
			info.Id = example.Id;
			const std::string key = "network.templates." + info.Id;
			info.Name = Wui::Tr(key + ".name", example.Name);
			info.Description = Wui::Tr(key + ".description", example.Description);
			info.DefaultScene = kNetworkScene;
			info.Directory = ProjectScaffolder::TemplateDirectory("empty");
			info.NetworkExample = true;
			fs::path interpreter, script;
			info.Error = ResolveNetworkGenerator(interpreter, script);
			info.Valid = info.Error.empty();
			return info;
		}

		std::string Trimmed(const std::string& text)
		{
			size_t begin = 0;
			while (begin < text.size() && std::isspace(static_cast<unsigned char>(text[begin])))
				++begin;
			size_t end = text.size();
			while (end > begin && std::isspace(static_cast<unsigned char>(text[end - 1])))
				--end;
			return text.substr(begin, end - begin);
		}

		bool EqualsIgnoreCase(const std::string& text, const char* other)
		{
			size_t index = 0;
			for (; index < text.size() && other[index] != '\0'; ++index)
			{
				const unsigned char a = static_cast<unsigned char>(text[index]);
				const unsigned char b = static_cast<unsigned char>(other[index]);
				if (std::tolower(a) != std::tolower(b))
					return false;
			}
			return index == text.size() && other[index] == '\0';
		}

		bool IsReservedDeviceName(const std::string& name)
		{
			std::string stem = name;
			if (const size_t dot = stem.find('.'); dot != std::string::npos)
				stem = stem.substr(0, dot);
			static const char* const kReserved[] = {
				"CON", "PRN", "AUX", "NUL",
				"COM1", "COM2", "COM3", "COM4", "COM5", "COM6", "COM7", "COM8", "COM9",
				"LPT1", "LPT2", "LPT3", "LPT4", "LPT5", "LPT6", "LPT7", "LPT8", "LPT9",
			};
			for (const char* candidate : kReserved)
				if (EqualsIgnoreCase(stem, candidate))
					return true;
			return false;
		}

		bool IsValidTemplateId(const std::string& id)
		{
			if (id.empty() || id == "." || id == "..")
				return false;
			if (std::isalnum(static_cast<unsigned char>(id.front())) == 0)
				return false;
			for (const char character : id)
			{
				const unsigned char c = static_cast<unsigned char>(character);
				if (std::isalnum(c) == 0 && c != '.' && c != '_' && c != '-')
					return false;
			}
			return true;
		}

		bool IsTemplateDirectoryName(const std::string& name)
		{
			const size_t prefixLength = std::strlen(kTemplateDirectoryPrefix);
			return name.size() > prefixLength
				&& name.compare(0, prefixLength, kTemplateDirectoryPrefix) == 0;
		}

		bool LoadTemplateInfo(const fs::path& directory, const std::string& id,
			ProjectScaffolder::TemplateInfo* info, std::string* error)
		{
			info->Id = id;
			info->Name = id;
			info->Directory = directory;
			info->Valid = true;

			std::error_code ec;
			if (!fs::is_directory(directory, ec))
			{
				if (error)
					*error = Wui::TrFormat("modal.newproject.error.template_missing",
						"Project template is missing: {path}", { { "path", directory.u8string() } });
				return false;
			}
			const fs::path manifestPath = directory / kTemplateManifestName;
			if (!fs::is_regular_file(manifestPath, ec))
			{
				if (error)
					*error = Wui::TrFormat("modal.newproject.error.template_manifest_missing",
						"Project template has no template.json: {path}",
						{ { "path", manifestPath.u8string() } });
				return false;
			}
			const auto invalid = [&manifestPath, error](const std::string& reason)
			{
				if (error)
					*error = Wui::TrFormat("modal.newproject.error.template_invalid",
						"Cannot read the project template: {path} ({reason})",
						{ { "path", manifestPath.u8string() }, { "reason", reason } });
				return false;
			};

			std::ifstream stream(manifestPath, std::ios::binary);
			if (!stream)
				return invalid("cannot open the file");
			const std::string text((std::istreambuf_iterator<char>(stream)),
				std::istreambuf_iterator<char>());
			std::string parseError;
			const std::optional<Wui::JsonValue> root = Wui::JsonValue::Parse(text, &parseError);
			if (!root || root->type != Wui::JsonValue::Type::Object)
				return invalid(parseError.empty() ? std::string("not a JSON object") : parseError);
			if (const Wui::JsonValue* declaredId = root->Find("id"))
			{
				const std::string value = declaredId->AsString();
				if (!value.empty() && value != id)
					return invalid("id '" + value + "' does not match the directory name '"
						+ std::string(kTemplateDirectoryPrefix) + id + "'");
			}
			if (const Wui::JsonValue* name = root->Find("name"))
			{
				const std::string value = name->AsString();
				if (!value.empty())
					info->Name = value;
			}
			if (const Wui::JsonValue* description = root->Find("description"))
				info->Description = description->AsString();
			if (const Wui::JsonValue* scene = root->Find("defaultScene"))
				info->DefaultScene = scene->AsString();
			if (const Wui::JsonValue* order = root->Find("order"))
				if (order->type == Wui::JsonValue::Type::Number)
					info->Order = static_cast<int>(order->Number);
			std::error_code samplesError;
			info->HasSamples = fs::is_directory(directory / "assets" / "scripts" / "examples", samplesError);
			return true;
		}

		std::string RandomToken()
		{
			const uint64_t now = static_cast<uint64_t>(
				std::chrono::steady_clock::now().time_since_epoch().count());
			std::mt19937_64 generator(std::random_device{}() ^ now);
			char buffer[9] = {};
			std::snprintf(buffer, sizeof(buffer), "%08x", static_cast<unsigned int>(generator() & 0xffffffffu));
			return buffer;
		}

		std::string WriteFailedText(const std::string& detail)
		{
			return Wui::Tr("modal.newproject.error.write_failed", "Could not create the project: ") + detail;
		}

		bool CopyTemplateTree(const fs::path& source, const fs::path& destination, std::string* error)
		{
			std::error_code ec;
			if (!fs::is_directory(source, ec))
			{
				if (error)
					*error = "template directory is missing: " + source.u8string();
				return false;
			}
			fs::create_directories(destination, ec);
			if (ec)
			{
				if (error)
					*error = "cannot create " + destination.u8string() + " (" + ec.message() + ")";
				return false;
			}
			try
			{
				for (const fs::directory_entry& entry : fs::recursive_directory_iterator(source))
				{
					const fs::path relative = fs::relative(entry.path(), source, ec);
					if (ec || relative.empty())
					{
						if (error)
							*error = "cannot resolve template entry: " + entry.path().u8string();
						return false;
					}
					if (relative == kTemplateManifestName)
						continue;
					const fs::path target = destination / relative;
					if (entry.is_directory(ec))
					{
						fs::create_directories(target, ec);
						if (ec)
						{
							if (error)
								*error = "cannot create " + target.u8string() + " (" + ec.message() + ")";
							return false;
						}
						continue;
					}
					if (!entry.is_regular_file(ec))
						continue;
					fs::create_directories(target.parent_path(), ec);
					std::error_code copyError;
					fs::copy_file(entry.path(), target, fs::copy_options::none, copyError);
					if (copyError)
					{
						if (error)
							*error = "cannot write " + target.u8string() + " (" + copyError.message() + ")";
						return false;
					}
				}
			}
			catch (const std::exception& exception)
			{
				if (error)
					*error = std::string("template copy failed: ") + exception.what();
				return false;
			}
			return true;
		}

		//   renderer: opengl
		//   rendering: culling=true / shadows=true / shadow_map_size=2048 /
		//              max_directional_lights=1 / max_point_lights=7 / gpu_timing=false /
		//              vsync=true / instancing=true / anisotropy=1 / render_scale=1.0 / msaa=1
		//   physics:   fixed_step_hz=60 / gravity=-9.81
		void ApplyStandardSettingDefaults(Asset::ProjectManifest& manifest)
		{
			manifest.Renderer = "opengl";

			Asset::RenderingSettings rendering;
			rendering.Culling = true;
			rendering.Shadows = true;
			rendering.ShadowMapSize = 2048;
			rendering.MaxDirectionalLights = 1;
			rendering.MaxPointLights = 7;
			rendering.GpuTiming = false;
			rendering.Vsync = true;
			rendering.Instancing = true;
			rendering.Anisotropy = 1;
			rendering.RenderScale = 1.0f;
			rendering.Msaa = 1;
			manifest.Rendering = rendering;

			Asset::PhysicsSettingsData physics;
			physics.FixedStepHz = 60;
			physics.Gravity = -9.81f;
			manifest.Physics = physics;
		}

		bool WriteStandardManifest(const fs::path& projectRoot, const std::string& name,
			const std::string& startScene, std::string* error)
		{
			Asset::ProjectManifest manifest;
			manifest.Id = ProjectScaffolder::ManifestId(name);
			manifest.Version = kStandardVersion;
			manifest.ContentRoot = kStandardContentRoot;
			manifest.StartScene = startScene;
			ApplyStandardSettingDefaults(manifest);
			manifest.Packages.clear();
			return Asset::ProjectManifest::Save(projectRoot / kManifestFileName, manifest, error);
		}

		bool WriteMainScene(const fs::path& projectRoot, WorldContext& context, bool includeStarterScene,
			std::string* error)
		{
			const fs::path entryPath = projectRoot / kMainSceneRelative;
			std::error_code ec;
			fs::create_directories(entryPath.parent_path(), ec);
			if (ec)
			{
				if (error)
					*error = "cannot create " + entryPath.parent_path().u8string() + " (" + ec.message() + ")";
				return false;
			}
			const Ref<Scene> scene = CreateRef<Scene>(context);
			if (includeStarterScene)
			{
				try
				{
					Entity camera = Entity::CreateEntity(scene.get(), "Camera3D");
					camera.AddComponent<TransformComponent>(glm::vec3 { 0.0f, 1.0f, 5.0f });
					CameraComponent cameraComponent;
					cameraComponent.Camera.m_ProjectionType = CameraSettings::ProjectionType::Perspective;
					cameraComponent.Camera.m_PerspectiveFarClip = 200.0f;
					cameraComponent.Primary = true;
					camera.AddComponent<CameraComponent>(cameraComponent);

					Entity light = Entity::CreateEntity(scene.get(), "Directional Light");
					light.AddComponent<TransformComponent>();
					light.AddComponent<DirectionalLightComponent>();

					Entity cube = Entity::CreateEntity(scene.get(), "Cube");
					cube.AddComponent<TransformComponent>(glm::vec3 { 0.0f, 0.0f, 0.0f });
					MeshRendererComponent cubeRenderer;
					cubeRenderer.Primitive = MeshRendererComponent::PrimitiveShape::Cube;
					cubeRenderer.Color = glm::vec4 { 0.82f, 0.82f, 0.86f, 1.0f };
					cube.AddComponent<MeshRendererComponent>(cubeRenderer);
				}
				catch (const std::exception& exception)
				{
					if (error)
						*error = std::string("starter scene setup failed: ") + exception.what();
					return false;
				}
			}
			Level::LevelPackage package;
			package.SetId(kMainLevelId);
			package.SetName(kMainLevelId);
			package.CaptureFromScene(*scene, kMainLevelId, 64);
			package.GetDataLayers().push_back({ 1u, "Base_World", true });
			std::string levelError;
			if (!package.Save(entryPath, &levelError))
			{
				if (error)
					*error = "level creation failed: " + levelError;
				return false;
			}
			return true;
		}

		std::vector<std::string> CollectRelativeFiles(const fs::path& root)
		{
			std::vector<std::string> files;
			std::error_code ec;
			try
			{
				fs::recursive_directory_iterator iterator(root, ec);
				if (ec)
					return files;
				const fs::recursive_directory_iterator end;
				while (iterator != end)
				{
					const fs::directory_entry& entry = *iterator;
					std::error_code typeError;
					if (entry.is_regular_file(typeError))
						files.push_back(fs::relative(entry.path(), root).generic_u8string());
					iterator.increment(ec);
					if (ec)
						break;
				}
			}
			catch (const std::exception&)
			{
			}
			std::sort(files.begin(), files.end());
			return files;
		}

// ----------------------------------------------------------------------------
		//

		std::string TrimTrailingSeparators(std::string text)
		{
			while (!text.empty() && (text.back() == '/' || text.back() == '\\'))
				text.pop_back();
			return text;
		}

		std::string ToWindowsPath(const std::string& text)
		{
			std::string out = text;
			for (char& character : out)
				if (character == '/')
					character = '\\';
			return out;
		}

		std::string LocalBackupTimestamp()
		{
			const std::time_t now = std::time(nullptr);
			std::tm local {};
			localtime_s(&local, &now);
			char buffer[32] = {};
			if (std::strftime(buffer, sizeof(buffer), "%Y%m%d-%H%M%S", &local) == 0)
				return "00000000-000000";
			return buffer;
		}

		fs::path MakeFreshBackupPath(const fs::path& directory, const std::string& baseName,
			bool alwaysTimestamp)
		{
			std::error_code ec;
			if (!alwaysTimestamp && !fs::exists(directory / fs::u8path(baseName), ec))
				return directory / fs::u8path(baseName);
			const std::string first = baseName + "-" + LocalBackupTimestamp();
			if (!fs::exists(directory / fs::u8path(first), ec))
				return directory / fs::u8path(first);
			for (int suffix = 2; suffix < 1000; ++suffix)
			{
				const std::string candidate = first + "-" + std::to_string(suffix);
				if (!fs::exists(directory / fs::u8path(candidate), ec))
					return directory / fs::u8path(candidate);
			}
			return {};
		}

		fs::path FindLauncherArtifact(const std::string& fileName)
		{
			const fs::path outputRoot = RepoRoot() / TrimTrailingSeparators(WLD_OUTPUT_DIR);
			const std::string buildType = TrimTrailingSeparators(WLD_BUILD_TYPE);
			const fs::path name = fs::u8path(fileName);
			const fs::path candidates[] = {
				outputRoot / "Launcher" / buildType / name,
				outputRoot / "Launcher" / name,
				outputRoot / "bin" / buildType / "Launcher" / buildType / name,
				outputRoot / "bin" / buildType / "Launcher" / name,
			};
			for (const fs::path& candidate : candidates)
			{
				std::error_code sizeError;
				if (fs::is_regular_file(candidate)
					&& fs::file_size(candidate, sizeError) > 0)
					return candidate;
			}
			return {};
		}

		bool WriteTextFile(const fs::path& path, const std::string& text, std::string* error)
		{
			std::ofstream stream(path, std::ios::binary | std::ios::trunc);
			if (!stream)
			{
				if (error)
					*error = "cannot open " + path.u8string() + " for writing";
				return false;
			}
			stream.write(text.data(), static_cast<std::streamsize>(text.size()));
			if (!stream)
			{
				if (error)
					*error = "cannot write " + path.u8string();
				return false;
			}
			return true;
		}

		std::string ReadTextFile(const fs::path& path)
		{
			std::ifstream stream(path, std::ios::binary);
			if (!stream)
				return {};
			return std::string((std::istreambuf_iterator<char>(stream)),
				std::istreambuf_iterator<char>());
		}

		bool GenerateNetworkExample(const NetworkExample& example, const fs::path& output,
			const std::string& name, std::string& error)
		{
			fs::path python, script;
			error = ResolveNetworkGenerator(python, script);
			if (!error.empty())
				return false;
#ifdef WLD_PLATFORM_WINDOWS
			const auto launchFailed = [&error](DWORD code)
			{
				error = Wui::TrFormat("network.templates.launch",
					"Cannot run the NetworkCoop generator (Windows error {code}).", { { "code", std::to_string(code) } });
				return false;
			};
			// Capture argparse's diagnostic in the private staging directory. Only
			// this handle is inherited, even if a project build is running in parallel.
			const auto log = output.parent_path() / "generator.log";
			SECURITY_ATTRIBUTES attributes { sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE };
			HANDLE file = CreateFileW(log.c_str(), GENERIC_WRITE, FILE_SHARE_READ, &attributes,
				CREATE_NEW, FILE_ATTRIBUTE_TEMPORARY, nullptr);
			if (file == INVALID_HANDLE_VALUE)
				return launchFailed(GetLastError());
			using Handle = std::unique_ptr<void, decltype(&CloseHandle)>;
			Handle writer(file, CloseHandle);
			SIZE_T bytes = 0;
			InitializeProcThreadAttributeList(nullptr, 1, 0, &bytes);
			std::vector<unsigned char> buffer(bytes);
			STARTUPINFOEXW startup {};
			startup.StartupInfo.cb = sizeof(startup);
			startup.StartupInfo.dwFlags = STARTF_USESHOWWINDOW | STARTF_USESTDHANDLES;
			startup.StartupInfo.wShowWindow = SW_HIDE;
			startup.StartupInfo.hStdOutput = startup.StartupInfo.hStdError = file;
			startup.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(buffer.data());
			if (!InitializeProcThreadAttributeList(startup.lpAttributeList, 1, 0, &bytes))
				return launchFailed(GetLastError());
			const auto quote = [](const fs::path& path) { return L"\"" + path.native() + L"\""; };
			// Every path is absolute and ends in a file name or the literal "project".
			// The only other arguments come from the compiled table above.
			auto command = quote(python) + L" -I -B -S -X utf8 " + quote(script)
				+ L" --language " + fs::u8path(example.Language).native()
				+ L" --mode " + fs::u8path(example.Mode).native();
			if (example.BoundFields)
				command += L" --bound-fields";
			command += L" --output " + quote(output);
			PROCESS_INFORMATION process {};
			const bool started = UpdateProcThreadAttribute(startup.lpAttributeList, 0,
				PROC_THREAD_ATTRIBUTE_HANDLE_LIST, &file, sizeof(file), nullptr, nullptr)
				&& CreateProcessW(python.c_str(), command.data(), nullptr, nullptr, TRUE,
					CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT, nullptr, script.parent_path().c_str(),
					&startup.StartupInfo, &process);
			const DWORD launchError = GetLastError();
			DeleteProcThreadAttributeList(startup.lpAttributeList);
			writer.reset();
			if (!started)
				return launchFailed(launchError);
			CloseHandle(process.hThread);
			Handle child(process.hProcess, CloseHandle);
			// This tool only copies authored files. Never configure or build a game
			// from the wizard, and do not leave a hung generator writing into staging.
			const DWORD wait = WaitForSingleObject(child.get(), 10000);
			if (wait != WAIT_OBJECT_0)
			{
				const DWORD code = GetLastError();
				TerminateProcess(child.get(), 1);
				WaitForSingleObject(child.get(), INFINITE);
				if (wait != WAIT_TIMEOUT)
					return launchFailed(code);
				error = Wui::Tr("network.templates.timeout", "The NetworkCoop generator timed out. Check the destination drive.");
				return false;
			}
			DWORD code = 0;
			if (!GetExitCodeProcess(child.get(), &code))
				return launchFailed(GetLastError());
			if (code != 0)
			{
				const std::string diagnostic = Trimmed(ReadTextFile(log));
				const auto lastLine = diagnostic.find_last_of("\r\n");
				error = Wui::TrFormat("network.templates.failed", "NetworkCoop generation failed (exit {code}). {reason}",
					{ { "code", std::to_string(code) }, { "reason", diagnostic.substr(lastLine == std::string::npos ? 0 : lastLine + 1) } });
				return false;
			}

			// Retain the generator's language-specific settings, including disabled
			// script hot reload and stub generation for native-only projects.
			Asset::ProjectManifest manifest;
			const auto path = output / kManifestFileName;
			if (!Asset::ProjectManifest::Load(path, &manifest, &error))
				return false;
			std::error_code ec;
			if (manifest.ContentRoot != kStandardContentRoot || manifest.StartScene != kNetworkScene
				|| !fs::is_regular_file(output / kStandardContentRoot / kNetworkScene, ec))
			{
				error = Wui::Tr("network.templates.scene", "The generated project is missing its NetworkCoop start scene.");
				return false;
			}
			manifest.Id = ProjectScaffolder::ManifestId(name);
			return Asset::ProjectManifest::Save(path, manifest, &error);
#else
			return false;
#endif
		}

		std::string LauncherCmdText(const std::string& exeRelative, bool inWeDirectory)
		{
			const char* projectArgument = inWeDirectory ? "%~dp0.." : "%~dp0.";
			std::string text;
			text += "@echo off\r\n";
			text += "rem WorldEngine project launcher (generated by the project wizard).\r\n";
			text += "rem Opens this project with the engine that created it; WE_ROOT overrides the engine root.\r\n";
			text += "if not defined WE_ROOT set \"WE_ROOT="
				+ ToWindowsPath(TrimTrailingSeparators(WLD_REPO_ROOT)) + "\"\r\n";
			text += "\"%WE_ROOT%\\" + ToWindowsPath(exeRelative) + "\" --project \"" + projectArgument + "\"\r\n";
			return text;
		}

		std::vector<std::string> SplitLines(const std::string& text)
		{
			std::vector<std::string> lines;
			size_t start = 0;
			while (start <= text.size())
			{
				const size_t end = text.find('\n', start);
				std::string line = text.substr(start, end == std::string::npos ? std::string::npos : end - start);
				while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t'))
					line.pop_back();
				lines.push_back(std::move(line));
				if (end == std::string::npos)
					break;
				start = end + 1;
			}
			return lines;
		}

		bool EnsureGitignoreEntries(const fs::path& projectRoot, const std::vector<std::string>& entries,
			std::string* error)
		{
			const fs::path path = projectRoot / ".gitignore";
			std::string content;
			std::error_code ec;
			if (fs::is_regular_file(path, ec))
			{
				std::ifstream stream(path, std::ios::binary);
				if (stream)
					content.assign(std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>());
			}
			const std::vector<std::string> lines = SplitLines(content);
			std::string appended;
			for (const std::string& entry : entries)
			{
				if (std::find(lines.begin(), lines.end(), entry) != lines.end())
					continue;
				appended += entry;
				appended += "\r\n";
			}
			if (appended.empty())
				return true;
			if (content.empty())
				content += "# WorldEngine: local launch entry points + machine-local state (generated).\r\n";
			else if (content.back() != '\n')
				content += "\r\n";
			content += appended;
			return WriteTextFile(path, content, error);
		}

		std::string JoinNames(const std::vector<std::string>& names)
		{
			std::string text;
			for (const std::string& name : names)
			{
				if (!text.empty())
					text += ", ";
				text += name;
			}
			return text;
		}

		std::string SanitizeLauncherFileStem(const std::string& projectName)
		{
			std::string stem = projectName;
			for (char& character : stem)
			{
				const unsigned char c = static_cast<unsigned char>(character);
				if (c < 0x20 || c == '\\' || c == '/' || c == ':' || c == '*' || c == '?' ||
					c == '"' || c == '<' || c == '>' || c == '|')
					character = '_';
			}
			if (stem.empty())
				stem = "project";
			return stem;
		}

// ----------------------------------------------------------------------------

		struct LaunchPlacement
		{
			std::vector<std::string> EntryPoints;
			std::vector<std::string> Created;
			std::vector<std::string> Refreshed;
			std::vector<std::string> Skipped;
			std::vector<std::string> Removed;
			std::vector<std::string> Migrated;
			std::vector<std::string> Backups;
			std::vector<std::string> Warnings;
		};

		std::string JsonEscape(const std::string& text)
		{
			std::string out;
			out.reserve(text.size() + 8);
			for (const char character : text)
			{
				switch (character)
				{
				case '\\': out += "\\\\"; break;
				case '"': out += "\\\""; break;
				case '\n': out += "\\n"; break;
				case '\r': out += "\\r"; break;
				case '\t': out += "\\t"; break;
				default:
					if (static_cast<unsigned char>(character) < 0x20)
					{
						char buffer[8] = {};
						std::snprintf(buffer, sizeof(buffer), "\\u%04x",
							static_cast<unsigned int>(static_cast<unsigned char>(character)));
						out += buffer;
					}
					else
						out.push_back(character);
					break;
				}
			}
			return out;
		}

		std::string UsableEngineBuildDir(const std::string& engineRoot)
		{
			const std::string buildType = TrimTrailingSeparators(WLD_BUILD_TYPE);
			const fs::path directory = fs::u8path(engineRoot)
				/ fs::u8path(TrimTrailingSeparators(WLD_OUTPUT_DIR));
			std::error_code ec;
			const bool library = fs::is_regular_file(
				directory / "Engine" / fs::u8path(buildType) / "WorldRuntime.lib", ec);
			const bool runtime = fs::is_regular_file(
				directory / "Engine" / fs::u8path(buildType) / "WorldRuntime.dll", ec);
			const bool compiler = fs::is_regular_file(
				directory / "Engine" / "generators" / "schema-compiler" / fs::u8path(buildType)
					/ "schema-compiler.exe",
				ec);
			if (library && runtime && compiler)
				return ToWindowsPath(directory.u8string());
			return {};
		}

		std::string InjectLocalPreset(const std::string& portable, const std::string& engineRoot,
			const std::string& engineBuildDir)
		{
			const size_t keyPosition = portable.find("\"configurePresets\"");
			if (keyPosition == std::string::npos)
				return {};
			const size_t arrayPosition = portable.find('[', keyPosition);
			if (arrayPosition == std::string::npos)
				return {};

			const auto readStringValue = [](const std::string& text, size_t keyStart,
				std::string* value)
			{
				const size_t colon = text.find(':', keyStart);
				if (colon == std::string::npos)
					return false;
				const size_t openQuote = text.find('"', colon);
				if (openQuote == std::string::npos)
					return false;
				std::string parsed;
				for (size_t index = openQuote + 1; index < text.size(); ++index)
				{
					const char character = text[index];
					if (character == '\\' && index + 1 < text.size())
					{
						parsed.push_back(text[index + 1]);
						++index;
						continue;
					}
					if (character == '"')
					{
						*value = parsed;
						return true;
					}
					parsed.push_back(character);
				}
				return false;
			};

			std::string baseName;
			size_t search = arrayPosition + 1;
			while (baseName.empty())
			{
				const size_t namePosition = portable.find("\"name\"", search);
				if (namePosition == std::string::npos)
					break;
				const size_t nextName = portable.find("\"name\"", namePosition + 6);
				const size_t segmentEnd = nextName == std::string::npos ? portable.size() : nextName;
				std::string name;
				if (readStringValue(portable, namePosition, &name) && !name.empty())
				{
					if (name == "local")
						return {};
					const std::string segment = portable.substr(namePosition, segmentEnd - namePosition);
					const size_t hiddenPosition = segment.find("\"hidden\"");
					const bool hidden = hiddenPosition != std::string::npos
						&& segment.find("true", hiddenPosition) != std::string::npos;
					if (!hidden)
						baseName = name;
				}
				search = namePosition + 6;
			}
			if (baseName.empty())
				return {};

			std::string local = "\n    {\n";
			local += "      \"name\": \"local\",\n";
			local += "      \"displayName\": \"Local machine (generated)\",\n";
			local += "      \"inherits\": \"" + JsonEscape(baseName) + "\",\n";
			local += "      \"cacheVariables\": {\n";
			local += "        \"WE_ROOT\": \"" + JsonEscape(engineRoot) + "\"";
			if (!engineBuildDir.empty())
				local += ",\n        \"WE_ENGINE_BUILD_DIR\": \"" + JsonEscape(engineBuildDir) + "\"\n";
			else
				local += "\n";
			local += "      }\n    },\n";

			std::string output = portable;
			output.insert(arrayPosition + 1, local);
			return output;
		}

		constexpr const char* kLaunchItemName = "Open Editor (this project)";
		constexpr const char* kProjectSettingKey = "CurrentProjectSetting";

		std::string LaunchVsJsonText(const fs::path& projectRoot)
		{
			const std::string buildType = TrimTrailingSeparators(WLD_BUILD_TYPE);
			const std::string root = ToWindowsPath(projectRoot.u8string());
			const std::string runTarget = "ProjectRun.exe (bin\\" + buildType + "\\ProjectRun.exe)";

			std::string text;
			text += "{\n";
			text += "  \"version\": \"0.2.1\",\n";
			text += "  \"defaults\": {},\n";
			text += "  \"configurations\": [\n";
			text += "    {\n";
			text += "      \"type\": \"default\",\n";
			text += "      \"name\": \"" + JsonEscape(kLaunchItemName) + "\",\n";
			text += "      \"project\": \"CMakeLists.txt\",\n";
			text += "      \"projectTarget\": \"" + JsonEscape(runTarget) + "\",\n";
			text += "      \"args\": [\"--project\", \"" + JsonEscape(root) + "\"],\n";
			text += "      \"currentDir\": \"" + JsonEscape(root) + "\"\n";
			text += "    }\n";
			text += "  ]\n";
			text += "}\n";
			return text;
		}

		bool MergeCurrentProjectSetting(const fs::path& path, const std::string& value,
			bool* created, bool* changed, std::string* error)
		{
			std::error_code existsError;
			const bool existed = fs::is_regular_file(path, existsError);
			std::string text = existed ? ReadTextFile(path) : std::string();
			const std::string quotedValue = "\"" + JsonEscape(value) + "\"";
			const std::string entry = "\"" + std::string(kProjectSettingKey) + "\": " + quotedValue;

			if (!existed || text.empty())
			{
				text = "{\n  " + entry + "\n}\n";
			}
			else
			{
				std::string parseText = text;
				if (parseText.size() >= 3
					&& static_cast<unsigned char>(parseText[0]) == 0xEF
					&& static_cast<unsigned char>(parseText[1]) == 0xBB
					&& static_cast<unsigned char>(parseText[2]) == 0xBF)
					parseText.erase(0, 3);
				std::string parseError;
				const std::optional<Wui::JsonValue> root = Wui::JsonValue::Parse(parseText, &parseError);
				if (!root || root->type != Wui::JsonValue::Type::Object)
				{
					*error = "existing " + path.u8string() + " is not a JSON object";
					return false;
				}

				const std::string quotedKey = "\"" + std::string(kProjectSettingKey) + "\"";
				const size_t keyPosition = text.find(quotedKey);
				bool replaced = false;
				if (keyPosition != std::string::npos)
				{
					size_t cursor = keyPosition + quotedKey.size();
					while (cursor < text.size() && std::isspace(static_cast<unsigned char>(text[cursor])))
						++cursor;
					if (cursor < text.size() && text[cursor] == ':')
					{
						++cursor;
						while (cursor < text.size() && std::isspace(static_cast<unsigned char>(text[cursor])))
							++cursor;
						if (cursor < text.size() && text[cursor] == '"')
						{
							size_t end = cursor + 1;
							bool closed = false;
							while (end < text.size())
							{
								if (text[end] == '\\')
								{
									end += 2;
									continue;
								}
								if (text[end] == '"')
								{
									closed = true;
									break;
								}
								++end;
							}
							if (closed)
							{
								text.replace(cursor, end - cursor + 1, quotedValue);
								replaced = true;
							}
						}
					}
					if (!replaced)
					{
						*error = "existing " + path.u8string() + " has an unrecognized "
							+ kProjectSettingKey + " entry";
						return false;
					}
				}
				else
				{
					const size_t brace = text.find('{');
					if (brace == std::string::npos)
					{
						*error = "existing " + path.u8string() + " is not a JSON object";
						return false;
					}
					size_t next = brace + 1;
					while (next < text.size() && std::isspace(static_cast<unsigned char>(text[next])))
						++next;
					if (next < text.size() && text[next] == '}')
						text.insert(brace + 1, "\n  " + entry + "\n");
					else
						text.insert(brace + 1, "\n  " + entry + ",");
				}
			}

			if (existed && ReadTextFile(path) == text)
			{
				*created = false;
				*changed = false;
				return true;
			}
			std::error_code directoryError;
			fs::create_directories(path.parent_path(), directoryError);
			if (directoryError)
			{
				*error = "cannot create " + path.parent_path().u8string() + " ("
					+ directoryError.message() + ")";
				return false;
			}
			if (!WriteTextFile(path, text, error))
				return false;
			*created = !existed;
			*changed = true;
			return true;
		}

		bool WriteGeneratedFile(const fs::path& path, const std::string& content,
			bool* created, bool* changed, std::string* error)
		{
			std::error_code ec;
			const bool existed = fs::exists(path, ec);
			if (existed && ReadTextFile(path) == content)
			{
				*created = false;
				*changed = false;
				return true;
			}
			std::error_code directoryError;
			fs::create_directories(path.parent_path(), directoryError);
			if (directoryError)
			{
				*error = "cannot create " + path.parent_path().u8string() + " ("
					+ directoryError.message() + ")";
				return false;
			}
			if (!WriteTextFile(path, content, error))
				return false;
			*created = !existed;
			*changed = true;
			return true;
		}

		LaunchPlacement PlaceLaunchEntryPoints(const fs::path& projectRoot, const std::string& projectName,
			const fs::path& finalProjectRoot = {})
		{
			LaunchPlacement placement;
			const fs::path contentRoot = finalProjectRoot.empty() ? projectRoot : finalProjectRoot;
			const std::string engineRoot = ToWindowsPath(TrimTrailingSeparators(WLD_REPO_ROOT));
			const std::string buildType = TrimTrailingSeparators(WLD_BUILD_TYPE);
			const std::string outputDir = TrimTrailingSeparators(WLD_OUTPUT_DIR);
			const std::string editorExeRelative = outputDir + "/Editor/" + buildType + "/Editor.exe";
			const std::string runtimeExeRelative = outputDir + "/Runtime/" + buildType + "/Runtime.exe";
			const std::string stem = SanitizeLauncherFileStem(projectName);
			const fs::path weDirectory = projectRoot / ".we";

			{
				const fs::path target = weDirectory / "engine-root.txt";
				bool created = false;
				bool changed = false;
				std::string error;
				if (WriteGeneratedFile(target, engineRoot, &created, &changed, &error))
				{
					if (created)
						placement.Created.push_back(".we/engine-root.txt");
					else if (changed)
						placement.Refreshed.push_back(".we/engine-root.txt");
					else
						placement.Skipped.push_back(".we/engine-root.txt");
				}
				else
				{
					placement.Warnings.push_back("could not write .we/engine-root.txt: " + error);
					WLD_CORE_WARN("[project-scaffolder] could not write '{0}': {1}",
						target.u8string(), error);
				}
			}

			{
				const fs::path target = projectRoot / ".vs" / "launch.vs.json";
				bool created = false;
				bool changed = false;
				std::string error;
				if (WriteGeneratedFile(target, LaunchVsJsonText(contentRoot),
					&created, &changed, &error))
				{
					if (created)
						placement.Created.push_back(".vs/launch.vs.json");
					else if (changed)
						placement.Refreshed.push_back(".vs/launch.vs.json");
					else
						placement.Skipped.push_back(".vs/launch.vs.json");
				}
				else
				{
					placement.Warnings.push_back("could not write .vs/launch.vs.json: " + error);
					WLD_CORE_WARN("[project-scaffolder] could not write '{0}': {1}",
						target.u8string(), error);
				}
			}

			{
				const fs::path target = projectRoot / ".vs" / "ProjectSettings.json";
				const std::string currentSetting = std::string(kLaunchItemName) + " ("
					+ TrimTrailingSeparators(WLD_BUILD_TYPE) + ")";
				bool created = false;
				bool changed = false;
				std::string error;
				if (MergeCurrentProjectSetting(target, currentSetting, &created, &changed, &error))
				{
					if (created)
						placement.Created.push_back(".vs/ProjectSettings.json");
					else if (changed)
						placement.Refreshed.push_back(".vs/ProjectSettings.json");
					else
						placement.Skipped.push_back(".vs/ProjectSettings.json");
				}
				else
				{
					placement.Warnings.push_back("could not write .vs/ProjectSettings.json: " + error);
					WLD_CORE_WARN("[project-scaffolder] could not write '{0}': {1}",
						target.u8string(), error);
				}
			}

			{
				const fs::path legacy = projectRoot / "launch.vs.json";
				std::error_code existsError;
				if (fs::is_regular_file(legacy, existsError))
				{
					std::error_code removeError;
					if (fs::remove(legacy, removeError))
					{
						placement.Removed.push_back("launch.vs.json");
						WLD_CORE_INFO("[project-scaffolder] removed stale '{0}'",
							legacy.u8string());
					}
					else
						placement.Warnings.push_back("could not remove stale launch.vs.json: "
							+ removeError.message());
				}
			}

			struct EntryRequest
			{
				const char* SourceExeName;
				std::string ExeName;
				std::string CmdName;
				const std::string* TargetExeRelative;
			};
			const EntryRequest requests[2] = {
				{ "WeEdit.exe", stem + "-Edit.exe", stem + "-Edit.cmd", &editorExeRelative },
				{ "WePlay.exe", stem + "-Play.exe", stem + "-Play.cmd", &runtimeExeRelative },
			};

			for (const EntryRequest& request : requests)
			{
				const fs::path rootExe = projectRoot / fs::u8path(request.ExeName);
				const fs::path weCmd = weDirectory / fs::u8path(request.CmdName);
				const fs::path legacyRootCmd = projectRoot / fs::u8path(request.CmdName);

				bool launcherInPlace = false;
				const fs::path artifact = FindLauncherArtifact(request.SourceExeName);
				if (!artifact.empty())
				{
					std::error_code existsError;
					const bool existed = fs::exists(rootExe, existsError);
					std::error_code copyError;
					fs::copy_file(artifact, rootExe, fs::copy_options::overwrite_existing, copyError);
					if (!copyError)
					{
						launcherInPlace = true;
						if (existed)
							placement.Refreshed.push_back(request.ExeName);
						else
							placement.Created.push_back(request.ExeName);
						placement.EntryPoints.push_back(request.ExeName);
						WLD_CORE_INFO("[project-scaffolder] {0} launcher '{1}' from '{2}'",
							existed ? "refreshed" : "placed", rootExe.u8string(), artifact.u8string());
					}
					else
					{
						placement.Warnings.push_back("could not refresh " + request.ExeName + ": "
							+ copyError.message());
						WLD_CORE_WARN("[project-scaffolder] could not copy '{0}' -> '{1}': {2}",
							artifact.u8string(), rootExe.u8string(), copyError.message());
					}
				}

				if (!launcherInPlace)
				{
					bool created = false;
					bool changed = false;
					std::string error;
					if (WriteGeneratedFile(weCmd, LauncherCmdText(*request.TargetExeRelative, true),
						&created, &changed, &error))
					{
						const std::string relative = ".we/" + request.CmdName;
						if (created)
							placement.Created.push_back(relative);
						else if (changed)
							placement.Refreshed.push_back(relative);
						else
							placement.Skipped.push_back(relative);
						placement.EntryPoints.push_back(relative);
					}
					else
					{
						placement.Warnings.push_back("could not write " + request.CmdName
							+ " in .we/: " + error);
						WLD_CORE_WARN("[project-scaffolder] could not write '{0}': {1}",
							weCmd.u8string(), error);
					}
				}
				else
				{
					std::error_code existsError;
					if (fs::is_regular_file(weCmd, existsError))
					{
						std::error_code removeError;
						if (fs::remove(weCmd, removeError))
							placement.Removed.push_back(".we/" + request.CmdName);
						else
							placement.Warnings.push_back("could not remove stale .we/"
								+ request.CmdName + ": " + removeError.message());
					}
				}

				std::error_code legacyExistsError;
				if (fs::is_regular_file(legacyRootCmd, legacyExistsError))
				{
					if (!launcherInPlace)
					{
						placement.Warnings.push_back("kept " + request.CmdName
							+ " in the project root: the engine launcher '" + request.SourceExeName
							+ "' is missing from the build output, so removing the old script would "
							"leave no way to start the project (build the Launcher target, then run "
							"this action again)");
						WLD_CORE_WARN(
							"[project-scaffolder] kept legacy root launcher '{0}': engine launcher '{1}' is missing",
							legacyRootCmd.u8string(), request.SourceExeName);
					}
					else
					{
						std::error_code directoryError;
						fs::create_directories(weDirectory, directoryError);
						const fs::path legacyBackup = MakeFreshBackupPath(weDirectory,
							"legacy-" + request.CmdName + ".bak", /*alwaysTimestamp=*/false);
						std::error_code backupError;
						if (legacyBackup.empty())
							backupError = std::make_error_code(std::errc::file_exists);
						else
							fs::copy_file(legacyRootCmd, legacyBackup, fs::copy_options::none, backupError);
						if (backupError)
						{
							placement.Warnings.push_back("kept " + request.CmdName
								+ " in the project root: could not back it up into .we/ ("
								+ backupError.message() + ")");
							WLD_CORE_WARN("[project-scaffolder] kept legacy root launcher '{0}': {1}",
								legacyRootCmd.u8string(), backupError.message());
						}
						else
						{
							std::error_code removeError;
							if (fs::remove(legacyRootCmd, removeError))
							{
								placement.Migrated.push_back(request.CmdName);
								placement.Backups.push_back(".we/" + legacyBackup.filename().u8string());
								WLD_CORE_INFO(
									"[project-scaffolder] migrated legacy root launcher '{0}' -> '{1}'",
									legacyRootCmd.u8string(), legacyBackup.u8string());
							}
							else
								placement.Warnings.push_back("moved legacy " + request.CmdName
									+ " to .we/ but could not remove the root copy: "
									+ removeError.message());
						}
					}
				}
			}

			std::string gitignoreError;
			const std::vector<std::string> ignoreEntries = {
				"*-Edit.exe", "*-Play.exe", "*-Edit.cmd", "*-Play.cmd",
				"launch.vs.json",
				"/.we/engine-root.txt",
				"/.we/*.cmd",
				"/.we/*.bak*",
				"/.we/ai/changesets/",
				"/.we/ai/writes/",
				"/.vs/", "/build/", "/local/" };
			if (!EnsureGitignoreEntries(projectRoot, ignoreEntries, &gitignoreError))
				placement.Warnings.push_back("could not update .gitignore: " + gitignoreError);

			std::sort(placement.EntryPoints.begin(), placement.EntryPoints.end());
			std::sort(placement.Created.begin(), placement.Created.end());
			std::sort(placement.Refreshed.begin(), placement.Refreshed.end());
			std::sort(placement.Skipped.begin(), placement.Skipped.end());
			std::sort(placement.Removed.begin(), placement.Removed.end());
			return placement;
		}

// ----------------------------------------------------------------------------

		std::string DetectBuildTemplateId(const fs::path& projectRoot)
		{
			std::error_code ec;
			const fs::path manifestPath = projectRoot / kTemplateManifestName;
			if (fs::is_regular_file(manifestPath, ec))
			{
				std::ifstream stream(manifestPath, std::ios::binary);
				if (stream)
				{
					const std::string text((std::istreambuf_iterator<char>(stream)),
						std::istreambuf_iterator<char>());
					std::string parseError;
					const std::optional<Wui::JsonValue> root = Wui::JsonValue::Parse(text, &parseError);
					if (root && root->type == Wui::JsonValue::Type::Object)
					{
						if (const Wui::JsonValue* id = root->Find("id"))
						{
							const std::string value = id->AsString();
							if (IsValidTemplateId(value)
								&& fs::is_directory(ProjectScaffolder::TemplateDirectory(value), ec))
								return value;
						}
					}
				}
			}
			if (fs::is_directory(projectRoot / "assets" / "scripts" / "examples", ec)
				|| fs::is_regular_file(projectRoot / "assets" / "scenes" / "3DTest.wlevel", ec))
				return "example";
			return "empty";
		}

		struct UpgradeOutcome
		{
			bool Ok = false;
			bool Created = false;
			bool Changed = false;
			bool BackedUp = false;
			std::string BackupName;
			std::string Error;
		};

		UpgradeOutcome WriteUpgradableFile(const fs::path& target, const std::string& expectedContent,
			bool backupOnUpgrade)
		{
			UpgradeOutcome outcome;
			std::error_code ec;
			const bool existed = fs::exists(target, ec);
			if (existed && ReadTextFile(target) == expectedContent)
			{
				outcome.Ok = true;
				return outcome;
			}
			if (existed && backupOnUpgrade)
			{
				const fs::path backup = MakeFreshBackupPath(target.parent_path(),
					target.filename().u8string() + ".bak", /*alwaysTimestamp=*/true);
				std::error_code backupError;
				if (backup.empty())
					backupError = std::make_error_code(std::errc::file_exists);
				else
					fs::copy_file(target, backup, fs::copy_options::none, backupError);
				if (backupError)
				{
					outcome.Error = "cannot back up " + target.u8string() + " ("
						+ backupError.message() + ")";
					return outcome;
				}
				outcome.BackedUp = true;
				outcome.BackupName = backup.filename().u8string();
			}
			std::string writeError;
			if (!WriteTextFile(target, expectedContent, &writeError))
			{
				outcome.Error = writeError;
				return outcome;
			}
			outcome.Ok = true;
			outcome.Created = !existed;
			outcome.Changed = true;
			return outcome;
		}

		void EnsureLocalCMakePresets(const fs::path& templateDirectory, const fs::path& projectRoot,
			bool backupOnUpgrade, std::vector<std::string>* created,
			std::vector<std::string>* upgraded, std::vector<std::string>* skipped,
			std::vector<std::string>* backups, std::vector<std::string>* warnings)
		{
			const fs::path source = templateDirectory / "CMakePresets.json";
			std::error_code ec;
			if (!fs::is_regular_file(source, ec))
			{
				warnings->push_back(
					"project template has no CMakePresets.json yet; the VS presets were skipped");
				return;
			}
			const std::string portable = ReadTextFile(source);
			const std::string engineRoot = ToWindowsPath(TrimTrailingSeparators(WLD_REPO_ROOT));
			std::string expected = InjectLocalPreset(portable, engineRoot,
				UsableEngineBuildDir(engineRoot));
			if (expected.empty())
			{
				expected = portable;
				warnings->push_back(
					"CMakePresets.json template shape was not recognized; copied it without a local preset");
			}

			const fs::path target = projectRoot / "CMakePresets.json";
			const bool existed = fs::exists(target, ec);
			const bool userModified = existed && ReadTextFile(target) != portable;
			const UpgradeOutcome outcome = WriteUpgradableFile(target, expected,
				backupOnUpgrade && userModified);
			if (!outcome.Ok)
			{
				warnings->push_back("could not write CMakePresets.json: " + outcome.Error);
				WLD_CORE_WARN("[project-scaffolder] could not write '{0}': {1}",
					target.u8string(), outcome.Error);
				return;
			}
			if (outcome.Created)
				created->push_back("CMakePresets.json");
			else if (outcome.Changed)
				upgraded->push_back("CMakePresets.json");
			else
				skipped->push_back("CMakePresets.json");
			if (outcome.Changed)
				WLD_CORE_INFO("[project-scaffolder] wrote '{0}' ({1}local preset)",
					target.u8string(), outcome.BackedUp ? "backup + " : "");
			if (outcome.BackedUp)
				backups->push_back(outcome.BackupName);
		}
	}

	// Keep custom JSON values byte-for-byte, including numbers too precise for JsonValue::Dump.
	// Input has already been parsed. Locate only top-level keys and ignore delimiters in strings.
	static size_t BuildEntryArrayStart(const std::string& text, const std::string& key)
	{
		int depth = 0;
		for (size_t i = 0; i < text.size(); ++i)
		{
			if (text[i] == '{' || text[i] == '[') ++depth;
			else if (text[i] == '}' || text[i] == ']') --depth;
			else if (text[i] == '"')
			{
				const auto begin = i;
				while (++i < text.size() && text[i] != '"') if (text[i] == '\\') ++i;
				if (depth != 1 || i >= text.size()) continue;
				const auto colon = text.find_first_not_of(" \r\n\t", i + 1);
				if (colon == text.npos || text[colon] != ':') continue;
				const auto array = text.find_first_not_of(" \r\n\t", colon + 1);
				if (array == text.npos || text[array] != '[') continue;
				std::string error;
				auto decoded = Wui::JsonValue::Parse(text.substr(begin, i - begin + 1), &error);
				if (decoded && decoded->AsString() == key) return array + 1;
			}
		}
		return std::string::npos;
	}

	ProjectScaffolder::BuildEntryResult ProjectScaffolder::PreviewBuildEntryPoints(
		const std::filesystem::path& rawProjectRoot)
	{
		BuildEntryResult result;
		const auto fail = [&result](const std::string& text)
		{
			result.Error = text;
			return result;
		};

		std::error_code ec;
		if (rawProjectRoot.empty())
			return fail("no project root given");
		const fs::path projectRoot = fs::absolute(rawProjectRoot, ec).lexically_normal();
		if (ec)
			return fail("cannot resolve the project root " + rawProjectRoot.u8string()
				+ " (" + ec.message() + ")");
		if (!fs::is_directory(projectRoot, ec))
			return fail("project root is not a directory: " + projectRoot.u8string());
		if (!fs::is_regular_file(projectRoot / kManifestFileName, ec))
			return fail("not a WorldEngine project (project.we.yaml missing): "
				+ projectRoot.u8string());
		result.ProjectRoot = projectRoot;

		const std::string templateId = DetectBuildTemplateId(projectRoot);
		fs::path templateDirectory = TemplateDirectory(templateId);
		if (fs::is_directory(templateDirectory, ec))
		{
			result.TemplateId = templateId;
		}
		else
		{
			const std::string fallbackId = templateId == "empty" ? "example" : "empty";
			const fs::path fallback = TemplateDirectory(fallbackId);
			if (!fs::is_directory(fallback, ec))
				return fail("project template is missing: " + templateDirectory.u8string());
			templateDirectory = fallback;
			result.TemplateId = fallbackId;
		}

		const auto resolvedProject = fs::canonical(projectRoot, ec);
		if (ec) return fail("Cannot resolve project " + projectRoot.u8string() + " " + ec.message());
		result.Preview = true;
		using Json = Wui::JsonValue;
		const bool zh = Wui::GetLanguage().rfind("zh", 0) == 0;
		const auto plan = [&](const std::string& name, std::string bytes, bool remove = false)
		{
			const fs::path path = projectRoot / fs::u8path(name);
			const bool exists = fs::exists(path, ec);
			if (ec || (exists && !fs::is_regular_file(path, ec)) ||
				fs::weakly_canonical(path, ec) != resolvedProject / fs::u8path(name) || ec)
			{
				result.Error = (zh ? "无法安全访问 " : "Unsafe or inaccessible path ") + name;
				return;
			}
			if (!exists && remove) return;
			BuildEntryChange change { name, exists ? ReadTextFile(path) : "", std::move(bytes), exists, false, remove };
			if (exists && (fs::file_size(path, ec) != change.Before.size() || ec))
			{
				result.Error = (zh ? "无法读取 " : "Cannot read ") + name;
				return;
			}
			if (exists && !remove && change.Before == change.After) { result.Skipped.push_back(name); return; }
			if (exists && !remove && (name == ".vs/launch.vs.json" || name == ".vs/ProjectSettings.json" || name == "CMakePresets.json"))
			{
				std::string error;
				const size_t bom = change.Before.compare(0, 3, "\xef\xbb\xbf") == 0 ? 3 : 0;
				auto current = Json::Parse(change.Before.substr(bom), &error);
				const auto generated = Json::Parse(change.After, &error);
				bool merge = current && generated && current->type == Json::Type::Object && generated->type == Json::Type::Object;
				bool modified = false;
				std::string patched = change.Before;
				if (merge)
				{
					for (const auto& field : generated->Object)
					{
						auto found = std::find_if(current->Object.begin(), current->Object.end(),
							[&](const auto& item) { return item.first == field.first; });
						if (found == current->Object.end())
						{
							const auto pos = patched.find('{') + 1;
							patched.insert(pos, "\n  " + Json::MakeString(field.first).Dump() + ": " + field.second.Dump()
								+ (current->Object.empty() ? "\n" : ","));
							current->Object.push_back(field);
							modified = true;
							continue;
						}
						if (field.second.type != Json::Type::Array) continue; // Preserve defaults and the active user target.
						if (found->second.type != Json::Type::Array) { merge = false; break; }
						for (const auto& entry : field.second.Array)
						{
							const auto* key = entry.Find("name");
							if (!key) continue;
							auto& entries = found->second.Array;
							const auto match = std::find_if(entries.begin(), entries.end(), [&](const Json& existing)
							{
								return existing.Find("name") && existing.Find("name")->AsString() == key->AsString();
							});
							if (match == entries.end())
							{
								const auto pos = BuildEntryArrayStart(patched, field.first);
								if (pos == std::string::npos) { merge = false; break; }
								patched.insert(pos, "\n    " + entry.Dump() + (entries.empty() ? "\n" : ","));
								entries.push_back(entry);
								modified = true;
							}
							else if (match->Dump() != entry.Dump())
							{
								result.Warnings.push_back(name + " / " + key->AsString()
									+ (zh ? " — 保留已有同名配置" : " — kept the existing named configuration"));
							}
						}
					}
				}
				if (!merge || !Json::Parse(patched.substr(bom), &error))
				{
					result.Skipped.push_back(name);
					result.Warnings.push_back(name + (zh ? " — 无法安全合并，保留原件" : " — cannot merge safely, original kept"));
					return;
				}
				if (!modified) { result.Skipped.push_back(name); return; }
				change.After = std::move(patched);
				change.Merge = true;
			}
			(remove ? result.Removed : !exists ? result.Created : change.Merge ? result.Merged : result.Upgraded).push_back(name);
			result.Changes.push_back(std::move(change));
		};
		for (const char* name : { "CMakeLists.txt", "build.cmd", "CMakePresets.json" })
		{
			std::string data = ReadTextFile(templateDirectory / name);
			if (data.empty()) return fail("Missing or empty project template file: " + std::string(name));
			if (std::string(name) == "CMakePresets.json")
			{
				const std::string engineRoot = ToWindowsPath(TrimTrailingSeparators(WLD_REPO_ROOT));
				const auto local = InjectLocalPreset(data, engineRoot, UsableEngineBuildDir(engineRoot));
				if (!local.empty()) data = local;
			}
			plan(name, std::move(data));
		}
		const std::string build = TrimTrailingSeparators(WLD_BUILD_TYPE);
		plan(".we/engine-root.txt", ToWindowsPath(TrimTrailingSeparators(WLD_REPO_ROOT)));
		const auto launch = LaunchVsJsonText(projectRoot);
		plan(".vs/launch.vs.json", launch);
		plan(".vs/ProjectSettings.json", "{\n  \"CurrentProjectSetting\": \"" + JsonEscape(std::string(kLaunchItemName) + " (" + build + ")") + "\"\n}\n");
		if (fs::is_regular_file(projectRoot / "launch.vs.json", ec))
		{
			if (ReadTextFile(projectRoot / "launch.vs.json") == launch) plan("launch.vs.json", {}, true);
			else
			{
				result.Skipped.push_back("launch.vs.json");
				result.Warnings.push_back(zh ? "保留根目录的自定义 launch.vs.json" : "Kept custom launch.vs.json in the project root");
			}
		}
		const std::string stem = SanitizeLauncherFileStem(projectRoot.filename().u8string());
		for (const bool editor : { true, false })
		{
			const std::string base = stem + (editor ? "-Edit" : "-Play");
			const auto artifact = FindLauncherArtifact(editor ? "WeEdit.exe" : "WePlay.exe");
			if (!artifact.empty())
			{
				auto bytes = ReadTextFile(artifact);
				if (bytes.empty() || fs::file_size(artifact, ec) != bytes.size() || ec)
					return fail("Cannot read launcher " + artifact.u8string());
				plan(base + ".exe", std::move(bytes));
				plan(".we/" + base + ".cmd", {}, true);
				plan(base + ".cmd", {}, true);
			}
			else
			{
				const auto executable = TrimTrailingSeparators(WLD_OUTPUT_DIR) + (editor ? "/Editor/" : "/Runtime/")
					+ build + (editor ? "/Editor.exe" : "/Runtime.exe");
				plan(".we/" + base + ".cmd", LauncherCmdText(executable, true));
			}
		}
		result.Ok = result.Error.empty();
		return result;
	}

	ProjectScaffolder::BuildEntryResult ProjectScaffolder::ApplyBuildEntryPoints(
		const BuildEntryResult& plan, bool replaceConflicts)
	{
		BuildEntryResult result;
		result.ProjectRoot = plan.ProjectRoot;
		result.TemplateId = plan.TemplateId;
		result.Warnings = plan.Warnings;
		result.Skipped = plan.Skipped;
		const bool zh = Wui::GetLanguage().rfind("zh", 0) == 0;
		if (!plan.Ok || !plan.Preview || plan.ProjectRoot.empty()) { result.Error = plan.Error.empty() ? "Invalid build preview" : plan.Error; return result; }
		std::error_code ec;
		const auto unchanged = [&](const BuildEntryChange& change)
		{
			const auto path = result.ProjectRoot / fs::u8path(change.Name);
			const auto root = fs::canonical(result.ProjectRoot, ec);
			if (ec || fs::weakly_canonical(path, ec) != root / fs::u8path(change.Name) || ec) return false;
			if (fs::exists(path, ec) != change.Exists || ec) return false;
			return !change.Exists || (fs::file_size(path, ec) == change.Before.size() && !ec && ReadTextFile(path) == change.Before);
		};
		for (const auto& item : plan.Changes)
		{
			if (!unchanged(item))
			{
				result.Error = (zh ? "预览后文件已改变，请重新预览 " : "Changed since preview, review again ") + item.Name;
				return result;
			}
		}
		for (const auto& item : plan.Changes)
		{
			if (item.Exists && !item.Merge && !replaceConflicts) { result.Skipped.push_back(item.Name); continue; }
			const auto path = result.ProjectRoot / fs::u8path(item.Name);
			fs::create_directories(path.parent_path(), ec);
			if (ec || !unchanged(item)) { result.Error = "Cannot update " + item.Name + " " + ec.message(); return result; }
			if (item.Exists)
			{
				const auto backup = MakeFreshBackupPath(path.parent_path(), path.filename().u8string() + ".bak", true);
				if (backup.empty() || !fs::copy_file(path, backup, fs::copy_options::none, ec) || ec || ReadTextFile(backup) != item.Before)
				{
					result.Error = (zh ? "备份失败，原件保留 " : "Backup failed, original kept ") + item.Name;
					return result;
				}
				result.Backups.push_back(backup.lexically_relative(result.ProjectRoot).generic_u8string());
			}
			if (item.Remove)
			{
				if (!unchanged(item) || !fs::remove(path, ec)) { result.Error = "Cannot remove " + item.Name; return result; }
				result.Removed.push_back(item.Name);
				continue;
			}
			const auto temp = MakeFreshBackupPath(path.parent_path(), path.filename().u8string() + ".new", true);
			if (temp.empty() || !WriteTextFile(temp, item.After, &result.Error) || ReadTextFile(temp) != item.After || !unchanged(item))
				result.Error = (zh ? "无法安全更新 " : "Cannot safely update ") + item.Name;
			else if (item.Exists) fs::rename(temp, path, ec);
			else fs::copy_file(temp, path, fs::copy_options::none, ec);
			if (ec) result.Error = item.Name + " " + ec.message();
			std::error_code cleanup;
			if (!temp.empty()) fs::remove(temp, cleanup);
			if (!result.Error.empty()) return result;
			(!item.Exists ? result.Created : item.Merge ? result.Merged : result.Upgraded).push_back(item.Name);
		}
		result.Ok = true;
		return result;
	}

	ProjectScaffolder::BuildEntryResult ProjectScaffolder::EnsureBuildEntryPoints(const fs::path& projectRoot)
	{
		const auto preview = PreviewBuildEntryPoints(projectRoot);
		return preview.Ok ? ApplyBuildEntryPoints(preview, false) : preview;
	}

	fs::path ProjectScaffolder::TemplateRoot()
	{
		return RepoRoot() / "templates";
	}

	fs::path ProjectScaffolder::TemplateDirectory(const std::string& templateId)
	{
		if (!IsValidTemplateId(templateId))
			return {};
		return TemplateRoot() / (std::string(kTemplateDirectoryPrefix) + templateId);
	}

	std::vector<ProjectScaffolder::TemplateInfo> ProjectScaffolder::ListTemplates()
	{
		std::vector<TemplateInfo> templates;
		std::error_code ec;
		const fs::path root = TemplateRoot();
		fs::directory_iterator iterator(root, ec);
		if (ec)
			return templates;
		const fs::directory_iterator end;
		while (iterator != end)
		{
			const fs::directory_entry& entry = *iterator;
			std::error_code typeError;
			if (entry.is_directory(typeError))
			{
				const std::string directoryName = entry.path().filename().u8string();
				if (IsTemplateDirectoryName(directoryName)
					&& !FindNetworkExample(directoryName.substr(std::strlen(kTemplateDirectoryPrefix))))
				{
					TemplateInfo info;
					const std::string id = directoryName.substr(std::strlen(kTemplateDirectoryPrefix));
					std::string error;
					if (!IsValidTemplateId(id))
					{
						info.Id = id;
						info.Name = id;
						info.Directory = entry.path();
						info.Valid = false;
						info.Error = Wui::TrFormat("modal.newproject.error.template_id_invalid",
							"Invalid project template id (letters, digits, '.', '_' and '-' only): {id}",
							{ { "id", id } });
					}
					else if (!LoadTemplateInfo(entry.path(), id, &info, &error))
					{
						info.Valid = false;
						info.Error = error;
					}
					templates.push_back(std::move(info));
				}
			}
			iterator.increment(ec);
			if (ec)
				break;
		}
		int order = 10;
		for (const auto& example : kNetworkExamples)
		{
			TemplateInfo info = NetworkTemplateInfo(example);
			info.Order = order++;
			templates.push_back(std::move(info));
		}
		std::sort(templates.begin(), templates.end(),
			[](const TemplateInfo& a, const TemplateInfo& b)
			{
				if (a.Order != b.Order)
					return a.Order < b.Order;
				return a.Id < b.Id;
			});
		return templates;
	}

	fs::path ProjectScaffolder::DefaultProjectLocation()
	{
		if (const char* profile = std::getenv("USERPROFILE"))
		{
			std::error_code ec;
			const fs::path documents = fs::u8path(profile) / "Documents";
			if (fs::is_directory(documents, ec))
				return documents;
		}
		std::error_code ec;
		return fs::current_path(ec);
	}

	std::string ProjectScaffolder::ValidateProjectName(const std::string& rawName)
	{
		const std::string name = Trimmed(rawName);
		if (name.empty())
			return Wui::Tr("modal.newproject.name.empty", "Name cannot be empty");
		if (name == "." || name == "..")
			return Wui::Tr("modal.newproject.name.invalid",
				"Name cannot be used as a directory name: no \\ / : * ? \" < > | characters "
				"and no trailing dot or space");
		for (const char character : name)
		{
			const unsigned char c = static_cast<unsigned char>(character);
			if (c < 0x20 || c == '\\' || c == '/' || c == ':' || c == '*' || c == '?' ||
				c == '"' || c == '<' || c == '>' || c == '|')
				return Wui::Tr("modal.newproject.name.invalid",
					"Name cannot be used as a directory name: no \\ / : * ? \" < > | characters "
					"and no trailing dot or space");
		}
		if (name.back() == '.' || name.back() == ' ')
			return Wui::Tr("modal.newproject.name.invalid",
				"Name cannot be used as a directory name: no \\ / : * ? \" < > | characters "
				"and no trailing dot or space");
		if (IsReservedDeviceName(name))
			return Wui::Tr("modal.newproject.name.reserved",
				"This name is a reserved Windows device name (CON/NUL/COM1…); pick another one");
		return {};
	}

	std::string ProjectScaffolder::ValidateLocation(const fs::path& location, const std::string& rawName)
	{
		if (location.empty())
			return Wui::Tr("modal.newproject.error.location_empty", "Pick a location for the project");
		std::error_code ec;
		if (!fs::is_directory(location, ec))
			return Wui::TrFormat("modal.newproject.error.location_missing",
				"The location must be an existing directory: {path}", { { "path", location.u8string() } });

		const std::string name = Trimmed(rawName);
		if (!ValidateProjectName(name).empty())
			return {};
		const fs::path target = location / fs::u8path(name);
		std::error_code existsError;
		if (fs::exists(target, existsError))
		{
			if (!fs::is_directory(target, existsError) || !fs::is_empty(target, existsError))
				return Wui::TrFormat("modal.newproject.error.target_exists",
					"The target directory already exists and is not empty: {path}",
					{ { "path", target.u8string() } });
		}
		return {};
	}

	std::string ProjectScaffolder::ValidateTemplate(const std::string& templateId)
	{
		const fs::path root = TemplateRoot();
		std::error_code ec;
		if (!fs::is_directory(root, ec))
			return Wui::TrFormat("modal.newproject.error.template_missing",
				"Project template is missing: {path}", { { "path", root.u8string() } });
		if (templateId.empty())
			return Wui::TrFormat("modal.newproject.error.template_missing",
				"Project template is missing: {path}", { { "path", root.u8string() } });
		if (!IsValidTemplateId(templateId))
			return Wui::TrFormat("modal.newproject.error.template_id_invalid",
				"Invalid project template id (letters, digits, '.', '_' and '-' only): {id}",
				{ { "id", templateId } });

		if (FindNetworkExample(templateId))
		{
			fs::path interpreter, script;
			return ResolveNetworkGenerator(interpreter, script);
		}
		const fs::path directory = TemplateDirectory(templateId);
		TemplateInfo info;
		std::string reason;
		if (!LoadTemplateInfo(directory, templateId, &info, &reason))
			return reason;
		for (const char* entry : kRequiredTemplateEntries)
		{
			const bool wantsDirectory = entry[std::strlen(entry) - 1] == '/';
			const fs::path path = directory / fs::u8path(wantsDirectory ? std::string(entry, std::strlen(entry) - 1)
				: std::string(entry));
			std::error_code entryError;
			const bool present = wantsDirectory ? fs::is_directory(path, entryError)
				: fs::is_regular_file(path, entryError);
			if (!present)
				return Wui::TrFormat("modal.newproject.error.template_missing",
					"Project template is missing: {path}", { { "path", path.u8string() } });
		}
		if (!info.DefaultScene.empty())
		{
			const fs::path scenePath = directory / "assets" / fs::u8path(info.DefaultScene);
			std::error_code sceneError;
			if (!fs::is_regular_file(scenePath, sceneError) && !fs::is_directory(scenePath, sceneError))
				return Wui::TrFormat("modal.newproject.error.template_scene_missing",
					"Project template scene is missing: {scene}",
					{ { "scene", scenePath.u8string() } });
		}
		return {};
	}

	std::string ProjectScaffolder::ManifestId(const std::string& rawName)
	{
		const std::string name = Trimmed(rawName);
		std::string stem;
		for (const char character : name)
		{
			const unsigned char c = static_cast<unsigned char>(character);
			if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))
				stem.push_back(static_cast<char>(std::tolower(c)));
			else if (c == '_' || c == '-')
				stem.push_back(static_cast<char>(c));
			else if (!stem.empty() && stem.back() != '.')
				stem.push_back('.');
		}
		while (!stem.empty() && stem.back() == '.')
			stem.pop_back();
		if (stem.empty())
			stem = "project";
		return "com." + stem;
	}

	ProjectScaffolder::Result ProjectScaffolder::Create(const fs::path& location, const std::string& rawName,
		WorldContext& context, bool includeStarterScene, const std::string& templateId)
	{
		Result result;
		const auto fail = [&result](const std::string& message)
		{
			result.Ok = false;
			result.Error = message;
			return result;
		};
		const auto writeFailed = [](const std::string& detail)
		{
			return WriteFailedText(detail);
		};

		const std::string name = Trimmed(rawName);
		const std::string nameError = ValidateProjectName(name);
		if (!nameError.empty())
			return fail(nameError);
		const std::string locationError = ValidateLocation(location, name);
		if (!locationError.empty())
			return fail(locationError);
		const std::string templateError = ValidateTemplate(templateId);
		if (!templateError.empty())
			return fail(templateError);
		TemplateInfo templateInfo;
		std::string templateInfoError;
		const auto* network = FindNetworkExample(templateId);
		if (network)
			templateInfo = NetworkTemplateInfo(*network);
		else if (!LoadTemplateInfo(TemplateDirectory(templateId), templateId, &templateInfo, &templateInfoError))
			return fail(templateInfoError);
		const std::string startScene = templateInfo.DefaultScene.empty()
			? std::string(kStandardStartScene) : templateInfo.DefaultScene;
		const bool templateOwnsStartScene = !templateInfo.DefaultScene.empty();

		std::error_code ec;
		const fs::path locationAbs = fs::absolute(location, ec);
		if (ec)
			return fail(writeFailed("cannot resolve the location " + location.u8string()
				+ " (" + ec.message() + ")"));
		const fs::path target = (locationAbs / fs::u8path(name)).lexically_normal();

		bool targetExists = false;
		std::error_code existsError;
		if (fs::exists(target, existsError))
		{
			if (!fs::is_directory(target, existsError) || !fs::is_empty(target, existsError))
				return fail(Wui::TrFormat("modal.newproject.error.target_exists",
					"The target directory already exists and is not empty: {path}",
					{ { "path", target.u8string() } }));
			targetExists = true;
		}

		fs::path temporary;
		for (int attempt = 0; attempt < 16; ++attempt)
		{
			fs::path candidate = locationAbs / fs::u8path(name + ".tmp-" + RandomToken());
			std::error_code candidateError;
			if (fs::create_directory(candidate, candidateError))
			{
				temporary = candidate;
				break;
			}
			if (candidateError && candidateError != std::errc::file_exists)
				return fail(writeFailed("cannot create the temporary directory " + candidate.u8string()
					+ " (" + candidateError.message() + "); is the location writable?"));
		}
		if (temporary.empty())
			return fail(writeFailed("cannot find a free temporary directory next to " + target.u8string()));

		// CreateExample requires a fresh destination. Keep the scratch directory
		// exclusively ours and publish only its generated project, never the log.
		const fs::path staged = network ? temporary / "project" : temporary;
		std::string error;
		bool built = network ? GenerateNetworkExample(*network, staged, name, error)
			: CopyTemplateTree(templateInfo.Directory, staged, &error);
		if (built && !network)
			built = WriteStandardManifest(staged, name, startScene, &error);
		if (built && !templateOwnsStartScene)
			built = WriteMainScene(staged, context, includeStarterScene, &error);
		if (built)
		{
			built = World::EnsureScriptEditorScaffold(staged, &error);
		}
		std::vector<std::string> entryPoints;
		if (built)
		{
			std::vector<std::string> presetCreated;
			std::vector<std::string> presetUpgraded;
			std::vector<std::string> presetSkipped;
			std::vector<std::string> presetBackups;
			std::vector<std::string> presetWarnings;
			EnsureLocalCMakePresets(templateInfo.Directory, staged, /*backupOnUpgrade=*/false,
				&presetCreated, &presetUpgraded, &presetSkipped, &presetBackups, &presetWarnings);
			result.Warnings = presetWarnings;
			for (const std::string& warning : presetWarnings)
				WLD_CORE_WARN("[project-scaffolder] {0}", warning);

			const LaunchPlacement placement = PlaceLaunchEntryPoints(staged, name, target);
			entryPoints = placement.EntryPoints;
			result.Warnings.insert(result.Warnings.end(), placement.Warnings.begin(), placement.Warnings.end());
			for (const std::string& warning : placement.Warnings)
				WLD_CORE_WARN("[project-scaffolder] {0}", warning);
			if (!entryPoints.empty())
				WLD_CORE_INFO("[project-scaffolder] launch entry points: {0}", JoinNames(entryPoints));
		}
		if (built && targetExists)
		{
			std::error_code removeError;
			fs::remove(target, removeError);
			if (removeError)
			{
				built = false;
				error = "cannot replace the empty target directory " + target.u8string()
					+ " (" + removeError.message() + ")";
			}
		}
		if (built)
		{
			std::error_code renameError;
			fs::rename(staged, target, renameError);
			if (renameError)
			{
				built = false;
				error = "cannot move the scaffold into place (" + renameError.message() + ")";
			}
		}
		if (network || !built)
		{
			std::error_code cleanupError;
			fs::remove_all(temporary, cleanupError);
			if (cleanupError)
				WLD_CORE_WARN("[project-scaffolder] cannot clean up '{0}': {1}", temporary.u8string(), cleanupError.message());
		}
		if (!built)
		{
			WLD_CORE_WARN("[project-scaffolder] create failed at '{0}': {1}", target.u8string(), error);
			return fail(writeFailed(error));
		}

		result.Ok = true;
		result.ProjectRoot = target;
		// Entry-point generation reports paths before the staging directory
		// is published. The completion page must point at the files users can open.
		for (auto& warning : result.Warnings)
		{
			const auto rebase = [&](const std::string& from, const std::string& to)
			{
				size_t offset = 0;
				while ((offset = warning.find(from, offset)) != std::string::npos)
				{
					warning.replace(offset, from.size(), to);
					offset += to.size();
				}
			};
			rebase(staged.u8string(), target.u8string());
			rebase(staged.generic_u8string(), target.generic_u8string());
		}
		result.EntryPoints = entryPoints;
		result.Files = CollectRelativeFiles(target);
		WLD_CORE_INFO("[project-scaffolder] created '{0}' ({1} files, template '{2}')", target.u8string(),
			result.Files.size(), templateInfo.Id);
		WLD_CORE_INFO("[project-scaffolder] template '{0}'; start scene '{1}'{2}", templateInfo.Id, startScene,
			templateOwnsStartScene ? " (from the template)"
				: (includeStarterScene ? " (starter scene: Camera3D + Directional Light)" : " (empty scene)"));
		return result;
	}
}
