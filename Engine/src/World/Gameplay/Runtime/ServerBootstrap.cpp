#include "World/Gameplay/Runtime/ServerBootstrap.h"

#include "World/Asset/ProjectManifest.h"
#include "World/Asset/ProjectMount.h"
#include "World/Asset/RolePackaging.h"
#include "World/Core/EngineHostMode.h"
#include "World/Core/Log.h"
#include "World/Core/Memory/FrameArena.h"
#include "World/Core/Thread/JobSystem.h"
#include "World/Core/WorldContext.h"
#include "World/Gameplay/Runtime/GameHost.h"
#include "World/Level/Runtime/StreamingSettings.h"
#include "World/NavMesh/NavigationSettings.h"
#include "World/Network/NetSession.h"
#include "World/Physics/PhysicsSettings.h"
#include "World/Plugins/PluginManager.h"
#include "World/Scene/Components.h"
#include "World/Scene/Entity.h"
#include "World/Script/Runtime/ScriptComponentRegistry.h"
#include "World/Script/Runtime/ScriptEngine.h"
#include "World/Script/Runtime/ScriptingSettings.h"
#include "World/Utils/Paths.h"

#include <atomic>
#include <charconv>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <stdexcept>
#include <string_view>
#include <thread>

namespace World::Gameplay
{
	namespace
	{
		namespace fs = std::filesystem;
		using Clock = std::chrono::steady_clock;
		std::atomic<bool> s_Stop { false };

		struct Options
		{
			fs::path Project, Output;
			std::string Scene, CookRole;
			uint64_t Ticks = 0, Probe = 0;
		};

		uint64_t PositiveNumber(std::string_view name, std::string_view value)
		{
			uint64_t parsed = 0;
			const auto result = std::from_chars(value.data(), value.data() + value.size(), parsed);
			if (result.ec != std::errc() || result.ptr != value.data() + value.size() || !parsed)
				throw std::invalid_argument(std::string(name) + " requires a positive integer");
			return parsed;
		}

		Options Parse(int argc, char** argv, const fs::path& root)
		{
			Options options;
			options.Project = root;
			for (int i = 1; i < argc; ++i)
			{
				const std::string_view argument(argv[i]);
				const auto separator = argument.find('=');
				const auto name = argument.substr(0, separator);
				if (name != "--project" && name != "--net-scene" && name != "--ticks" &&
					name != "--probe-entity" && name != "--cook-role" && name != "--output")
					continue; // Network options belong to NetSession.
				const std::string value = separator != std::string_view::npos
					? std::string(argument.substr(separator + 1)) : (++i < argc ? argv[i] : "");
				if (value.empty() || value.rfind("--", 0) == 0)
					throw std::invalid_argument(std::string(name) + " requires a value");
				if (name == "--project") options.Project = fs::absolute(fs::u8path(value));
				else if (name == "--net-scene") options.Scene = value;
				else if (name == "--ticks") options.Ticks = PositiveNumber(name, value);
				else if (name == "--probe-entity") options.Probe = PositiveNumber(name, value);
				else if (name == "--cook-role") options.CookRole = value;
				else options.Output = fs::absolute(fs::u8path(value));
			}
			return options;
		}

		// Construct before the host. Scenes, their script callbacks and GameApp
		// are always released before the VM, job workers and module registry.
		struct Services
		{
			WorldContext Context;
			Plugins::PluginManager Plugins;
			~Services()
			{
				JobSystem::WaitAll();
				Plugins.UnloadAll(Context);
				FrameArena::Shutdown();
				ScriptEngine::Shutdown();
				ScriptComponentRegistry::UnregisterAll(Context);
				if (Context.Modules().FindById("game"))
					Context.Modules().Unload("game", Context);
				JobSystem::Shutdown();
			}
		};

		void Probe(Scene& scene, uint64_t uuid, uint64_t step)
		{
			if (!uuid)
				return;
			auto entity = scene.GetEntityByUUID(uuid);
			if (!entity || !entity.HasComponent<TransformComponent>())
				throw std::runtime_error("requested probe entity is missing its transform");
			const auto& location = entity.GetComponent<TransformComponent>().Location;
			WLD_CORE_INFO("[server-probe] step={0} uuid={1} position={2},{3},{4}",
				step, uuid, location.x, location.y, location.z);
		}

		void RunLoop(GameHost& host, const Options& options)
		{
			auto& app = GameApp::Get();
			auto& session = Network::NetSession::Get();
			const auto interval = app.FixedStepSeconds();
			const auto period = std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(interval));
			// GameApp accumulates a double, while Timestep transports a float.
			// Round up only when needed so a single frame produces exactly one step.
			float delta = static_cast<float>(interval);
			if (delta < interval)
				delta = std::nextafter(delta, 1.0f);
			Probe(*host.GetScene(), options.Probe, 0);
			uint64_t steps = 0;
			auto deadline = Clock::now();
			while (!s_Stop.load(std::memory_order_relaxed) && !session.StopRequested() &&
				(!options.Ticks || steps < options.Ticks))
			{
				host.Tick(Timestep(delta), false);
				steps += app.LastFixedSteps();
				FrameArena::ResetAll();
				if (session.State() == Network::Phase::Failed)
					throw std::runtime_error(std::string("network session failed: ") + session.Error());
				if (app.Levels().GetState() == LevelLoadState::Failed)
					throw std::runtime_error(app.Levels().GetLastError());
				if (options.Ticks && steps >= options.Ticks)
					break;
				deadline += period;
				const auto now = Clock::now();
				if (now - deadline > period * app.Desc().MaxFixedStepsPerFrame)
					deadline = now;
				std::this_thread::sleep_until(deadline);
			}
			Probe(*host.GetScene(), options.Probe, steps);
			WLD_CORE_INFO("[server] stopping fixed_steps={0} script_errors={1}", steps, ScriptEngine::GetScriptErrorCount());
		}
	}

	void RequestServerStop() noexcept
	{
		s_Stop.store(true, std::memory_order_relaxed);
	}

	int RunDedicatedServer(int argc, char** argv, const char* executableDirectory)
	{
		const fs::path root = fs::u8path(executableDirectory);
		Options options = Parse(argc, argv, root);
		std::string error;
		if (!options.CookRole.empty())
		{
			EngineEnvironment::SetHostMode(EngineHostMode::Tool);
			if (!Asset::CookNetworkRole(options.Project, options.Output, options.CookRole, options.Scene, &error))
				throw std::runtime_error("network cook failed: " + error);
			return 0;
		}

		EngineEnvironment::SetHostMode(EngineHostMode::Headless);
		if ((Asset::HasNetworkPackage(root) || Asset::HasNetworkPackage(options.Project)) &&
			!fs::equivalent(root, options.Project))
			throw std::runtime_error("a published server must use its own project and Game.dll");
		const fs::path manifestFile = options.Project / "project.we.yaml";
		Asset::ProjectManifest manifest;
		if (!Asset::ProjectManifest::Load(manifestFile, &manifest, &error))
			throw std::runtime_error("project manifest: " + error);
		const auto content = manifest.ResolveContentRoot(manifestFile);
		if (options.Scene.empty()) options.Scene = manifest.StartScene;
		const auto scenePath = fs::u8path(options.Scene);
		if (scenePath.parent_path() != "scenes" || scenePath.extension() != ".wlevel" ||
			!fs::is_regular_file(content / scenePath))
			throw std::runtime_error("expected an existing scenes/<name>.wlevel in the project: " + options.Scene);
		Paths::SetProjectDirOverride(options.Project);
		Paths::SetAssetRootOverride(content);
		Paths::SetEngineContentRootOverride(root / "Engine" / "content");
		manifest.Scripting.HotReloadEnabled = false;
		manifest.Scripting.GenerateLuaStubsOnStart = false;
		ScriptingSettings::Apply(manifest);
		StreamingSettings::Apply(manifest);
		NavigationSettings::Apply(manifest);
		PhysicsSettings::Apply(manifest);

		Services services;
		auto& context = services.Context;
		JobSystem::Init();
		// ProjectManifest::Locate checks the working directory first. Constrain
		// discovery to this project without changing relative control-file paths.
		const auto cwd = fs::current_path();
		fs::current_path(options.Project);
		try { Asset::MountProjectContent(context); }
		catch (...) { fs::current_path(cwd); throw; }
		fs::current_path(cwd);
		if (!Asset::ValidateNetworkRole(context, options.Project, "server", &error))
			throw std::runtime_error("server package: " + error);
		const auto module = root / "bin" / "Game.dll";
		if (context.Modules().Load(module, context, &error) != Modules::ModuleManager::Status::Ok ||
			!context.Modules().FindById("game"))
			throw std::runtime_error("cannot load the staged Game.dll: " + error);
		WLD_CORE_INFO("[server] module={0} project={1}", module.u8string(), options.Project.u8string());

		if (Asset::HasNetworkPackage(options.Project) && !manifest.Plugins.Shipped.empty())
		{
			const auto directory = root / "bin" / "plugins";
			if (services.Plugins.LoadPackaged(directory, manifest.Plugins.Shipped, context, &error)
				!= Plugins::PluginManager::Status::Ok)
				throw std::runtime_error("Missing required packaged plugin: " + error);
			WLD_CORE_INFO("[plugin] loaded {0} plugin(s) from {1} (release manifest order)",
				services.Plugins.LoadedCount(), directory.u8string());
		}
		ScriptEngine::Init(context);
		ScriptEngine::Init();
		std::vector<std::string> diagnostics;
		ScriptComponentRegistry::SyncProjectComponents(context, &diagnostics);
		if (!diagnostics.empty())
			throw std::runtime_error("script component registration: " + diagnostics.front());

		GameHost host;
		GameAppDesc desc;
		desc.ProjectId = manifest.Id;
		desc.ContentRoot = content;
		desc.StartLevel = options.Scene;
		host.Init(desc, context);
		auto& session = Network::NetSession::Get();
		if (!session.StartArguments(argc, argv, true))
			throw std::runtime_error(std::string("cannot start dedicated session: ") + session.Error());
		if (!host.LoadLevelById(scenePath.stem().u8string()))
			throw std::runtime_error("level rejected: " + GameApp::Get().Levels().GetLastError());
		GameApp::Get().Levels().Pump();
		if (!host.IsRuntimeStarted() || !host.GetScene() || &host.GetScene()->GetContext() != &context)
			throw std::runtime_error("level activation failed: " + GameApp::Get().Levels().GetLastError());
		if (ScriptEngine::GetScriptErrorCount())
			throw std::runtime_error("script startup failed: " + ScriptEngine::GetRecentScriptErrors().front());
		if (session.State() == Network::Phase::Failed)
			throw std::runtime_error(std::string("network activation failed: ") + session.Error());
		WLD_CORE_INFO("[server] loaded={0} fixed_hz={1} port={2}", options.Scene,
			GameApp::Get().Desc().FixedStepHz, session.Port());
		RunLoop(host, options);
		session.Leave();
		host.Shutdown();
		return 0;
	}
}
