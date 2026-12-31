#include "World/Renderer/HostPresentation.h"
#include "World/Ai/CommandRegistry.h"
#include "World/Audio/AudioSystem.h"
#include "World/Agent/WeAgentCore.h"
#include "EditorLayer_Internal.h"
#include "World/Script/Runtime/ScriptComponentRegistry.h"
#include "World/Terrain/TerrainRenderer.h"
#include "World/Platform/Windows/WindowsIme.h"

#include "World/Renderer/Texture/TextureLibrary.h"
#include "WUI/Panels/ViewportPanel.h"
#include "WUI/Panels/NavMeshPanel.h"
#include "Core/EditorPreferences.h"

#include "World/Asset/AsyncLoader.h"
#include "World/Asset/ScenePrefetch.h"
#include "World/Audio/AudioSettings.h"
#include "World/Gameplay/Framework/InputSettings.h"
#include "World/Gameplay/Framework/InputSystem.h"
#include "World/Gameplay/Runtime/GameApp.h"
#include "World/Level/Runtime/StreamingSettings.h"
#include "World/NavMesh/NavigationSettings.h"
#include "World/Script/Runtime/ScriptingSettings.h"
#include "World/UI/UiCommandRouter.h"
#include "World/WUI/LocalizationSettings.h"
#include "World/WUI/Widgets/WuiChrome.h"

namespace World
{

using namespace EditorLayerDetail;

namespace
{
	// A portrait camera can sit only a few metres from its subject. The general
	// landscape framing distance would put the edit pivot behind the studio wall.
	bool FrameCloseCloth(Scene& scene, EditorCamera3D& editorCamera)
	{
		const auto& reg = std::as_const(scene).GetRegistry();
		if (reg.view<ClothComponent>().empty()) return false;
		auto camera = scene.GetPrimaryCameraEntity();
		if (!camera.IsValid() || !camera.HasComponent<CameraComponent>() || !camera.HasComponent<TransformComponent>())
			return false;
		const auto& lens = camera.GetComponent<CameraComponent>().Camera;
		if (lens.m_ProjectionType != CameraSettings::ProjectionType::Perspective) return false;
		auto matrix = [&](entt::entity e) {
			glm::mat4 m(1.f);
			for (unsigned level = 0; level < 128 && reg.valid(e); ++level)
			{
				if (const auto* t = reg.try_get<TransformComponent>(e)) m = t->GetLocalMatrix() * m;
				const auto* h = reg.try_get<HierarchyComponent>(e);
				if (!h || !h->InheritTransform || h->Parent == e) break;
				e = h->Parent;
			}
			return m;
		};
		const glm::mat4 pose = matrix(camera);
		const glm::vec3 forward = -glm::normalize(glm::vec3(pose[2]));
		const glm::vec3 eye(pose[3]);
		const float halfAngle = glm::radians(std::clamp(lens.m_PerspectiveFOV, 1.f, 175.f)) * .5f;
		float depth = std::numeric_limits<float>::max();
		for (auto [owner, cloth, local] : reg.view<ClothComponent, TransformComponent>().each())
		{
			if (!cloth.Enabled || !scene.IsEntityInActiveDataLayers(owner)) continue;
			glm::mat4 root = matrix(owner);
			if (cloth.TargetEntityUuid)
			{
				auto target = scene.GetEntityByUUID(cloth.TargetEntityUuid);
				if (!target.IsValid()) continue;
				root = matrix(target) * local.GetLocalMatrix();
			}
			const float span = std::max(cloth.Width * glm::length(glm::vec3(root[0])),
				cloth.Length * std::max(glm::length(glm::vec3(root[1])), glm::length(glm::vec3(root[2]))));
			const glm::vec3 offset = glm::vec3(root[3]) - eye;
			const float d = glm::dot(offset, forward);
			if (!(d > lens.m_PerspectiveNearClip && d < lens.m_PerspectiveFarClip && d < span * 6.f)) continue;
			if (glm::length(offset - d * forward) > span + d * std::tan(halfAngle)) continue;
			depth = std::min(depth, d);
		}
		if (depth == std::numeric_limits<float>::max()) return false;
		editorCamera.Set2DMode(false);
		editorCamera.FocusOn(eye + depth * forward, depth);
		editorCamera.SetYawPitch(glm::degrees(std::atan2(-forward.x, forward.z)),
			glm::degrees(std::asin(std::clamp(-forward.y, -1.f, 1.f))));
		return true;
	}
}


// ----------------------------------------------------------------------------
bool EditorLayer::UnloadPlugin(const std::string& id, std::string* message){
		const auto fail = [message](const std::string& reason)
		{
			if (message)
				*message = reason;
			return false;
		};
		if (!m_PluginManager)
			return fail(Wui::Tr("panel.plugins.notice.need_project", "Open a project first."));
		std::string error;
		const Plugins::PluginManager::Status status =
			m_PluginManager->Unload(id, Application::Get().GetContext(), &error);
		if (status != Plugins::PluginManager::Status::Ok)
			return fail(error.empty() ? Plugins::PluginManager::StatusName(status) : error);
		m_Shell.ClosePluginPanelsNotInRegistry();
		WLD_CORE_INFO("[plugin] unloaded on request id={0}", id);
		if (message)
			*message = "plugin unloaded: " + id;
		return true;
	}


bool EditorLayer::ReloadPlugin(const std::string& id, Plugins::PluginReloadResult* result, std::string* message){
		const auto fail = [message](const std::string& reason)
		{
			if (message)
				*message = reason;
			return false;
		};
		if (!m_PluginManager)
			return fail(Wui::Tr("panel.plugins.notice.need_project", "Open a project first."));
		const Plugins::PluginEntry* entry = m_PluginManager->Find(id);
		if (!entry)
			return fail("no plugin with id '" + id + "'");

		Plugins::PluginReloadResult local;
		WorldContext& context = Application::Get().GetContext();
		bool ok = false;
		if (entry->State == Plugins::PluginState::Loaded)
		{
			ok = m_PluginManager->UnloadForReload(id, context, m_ActiveScene.get(), &local)
				== Plugins::PluginManager::Status::Ok;
			if (ok)
				m_Shell.ClosePluginPanelsNotInRegistry();
		}
		else
		{
			ok = m_PluginManager->LoadForReload(id, context, m_ActiveScene.get(), &local)
				== Plugins::PluginManager::Status::Ok;
			if (ok || local.RolledBack)
				m_Shell.EnsurePluginPanelsFromRegistry();
		}
		if (result)
			*result = local;
		if (message)
			*message = local.Message;
		return ok;
	}


bool EditorLayer::StartPluginBuildAndReload(const std::string& id, std::string* message){
		const auto reject = [message](const std::string& text)
		{
			if (message)
				*message = text;
			WLD_CORE_WARN("[pluginbuild] rejected: {0}", text);
			return false;
		};
		if (!m_PluginManager)
			return reject(Wui::Tr("panel.plugins.notice.need_project", "Open a project first."));
		const Plugins::PluginEntry* entry = m_PluginManager->Find(id);
		if (!entry)
			return reject(Wui::TrFormat("panel.plugins.notice.not_found", "No plugin with id '{id}'.",
				{ { "id", id } }));
		if (m_ProjectBuildRunner.IsRunning())
			return reject("a project build is already running — wait for it to finish");

		const std::filesystem::path packageDir = m_PluginManager->PluginSourceDir(id);
		const std::string target = m_PluginManager->PluginBuildTarget(id);
		if (packageDir.empty() || target.empty())
			return reject("cannot derive the plugin build target for '" + id + "'");

		std::string configuration(WLD_BUILD_TYPE);
		while (!configuration.empty()
			&& (configuration.back() == '/' || configuration.back() == '\\'))
			configuration.pop_back();
		if (configuration.empty())
			return reject("no build configuration (WLD_BUILD_TYPE) for the plugin build");

		std::filesystem::path cmakeSourceDir;
		if (entry->Manifest.Scope == Plugins::PluginScope::Project)
		{
			cmakeSourceDir = World::Paths::ProjectDir();
			if (cmakeSourceDir.empty())
				return reject("no project is open — the project plugin build needs the project root");
		}
		else
		{
			cmakeSourceDir = std::filesystem::path(WLD_REPO_ROOT);
		}
		const std::filesystem::path cmakeBuildDir = cmakeSourceDir / "build" / ("x64-" + configuration);

		bool wasLoaded = false;
		if (entry->State == Plugins::PluginState::Loaded)
		{
			wasLoaded = true;
			Plugins::PluginReloadResult unloadResult;
			std::string unloadMessage;
			if (!ReloadPlugin(id, &unloadResult, &unloadMessage))
				return reject(unloadMessage.empty()
					? "cannot unload the plugin before building" : unloadMessage);
		}

		std::string startError;
		if (!m_ProjectBuildRunner.StartCMakeTarget(cmakeSourceDir, cmakeBuildDir, target,
				configuration, WLD_REPO_ROOT, &startError))
		{
			if (wasLoaded)
				ReloadPlugin(id);
			return reject(startError.empty() ? "cannot start the plugin build" : startError);
		}
		m_PluginBuildPending = true;
		m_PluginBuildPluginId = id;
		m_PluginManager->BeginPluginBuild(id);
		WLD_CORE_INFO("[pluginbuild] building '{0}' for plugin '{1}' "
			"(source '{2}', build '{3}', config {4})", target, id,
			cmakeSourceDir.generic_string(), cmakeBuildDir.generic_string(), configuration);
		if (message)
			*message = "building " + target + " for plugin " + id;
		return true;
	}


void EditorLayer::ProcessPluginReloadRequests(){
		if (!m_PluginManager)
			return;
		const std::vector<Plugins::PluginManager::PluginReloadRequest> requests =
			m_PluginManager->ConsumeReloadRequestsDetailed();
		for (const Plugins::PluginManager::PluginReloadRequest& request : requests)
		{
			const std::string& id = request.Id;
			if (request.Build)
			{
				std::string message;
				const bool ok = StartPluginBuildAndReload(id, &message);
				WLD_CORE_INFO("[pluginbuild] panel request id={0} ok={1}", id, ok);
				if (message.empty())
				{
					message = ok
						? Wui::TrFormat("panel.plugins.notice.reload_requested",
							"Rebuild & reload requested for '{id}' — it runs at the next frame boundary.",
							{ { "id", id } })
						: Wui::TrFormat("panel.plugins.notice.reload_failed",
							"Plugin reload failed: {id}", { { "id", id } });
				}
				m_Shell.Notify(message);
				continue;
			}
			Plugins::PluginReloadResult result;
			std::string message;
			const bool ok = ReloadPlugin(id, &result, &message);
			WLD_CORE_INFO("[plugin] reload on panel request id={0} ok={1} phase={2} rolledBack={3}",
				id, ok, Plugins::PluginReloadPhaseName(result.ResultPhase), result.RolledBack);
			std::string notice = message;
			if (notice.empty())
			{
				notice = ok
					? Wui::TrFormat("panel.plugins.notice.reload_done", "Plugin reloaded: {id}",
						{ { "id", id } })
					: Wui::TrFormat("panel.plugins.notice.reload_failed", "Plugin reload failed: {id}",
						{ { "id", id } });
			}
			m_Shell.Notify(notice);
		}
	}


void EditorLayer::OnAttach(){
		WLD_TRACE_FUNCTION();
		World::Agent::WeAgentCore::Get().SetProjectRoot(Paths::ProjectDir().string());
		EnsureAiCommandsRegistered();
		if (const int aiPort = Editor::AiControlPort(); aiPort > 0)
		{
			m_AiServer = std::make_unique<Editor::AiControlServer>();
			if (!m_AiServer->Start(static_cast<uint16_t>(aiPort),
				[this](const std::string& cmd, const std::map<std::string, std::string>& args,
					std::string& result, std::string& error)
				{
					const bool ok = ExecuteAiCommand(cmd, args, result, error);
					if (ok)
						AiRecordCommand(cmd, args);
					return ok;
				}))
			{
				WLD_CORE_ERROR("[ai] failed to start control channel on port {0}", aiPort);
				m_AiServer.reset();
			}
			else
				Wui::WuiAccessibility::Get().SetEnabled(true);
		}
		m_UiHost.SetAccessibilityMode(UiHostAccessibilityMode::SharedChannel);
		Audio::AudioSystem::Get().Initialize(false);
		Application::Get().GetWindow().SetFrameless(true);
		m_WuiContext.SetWindowKey("main");
		m_WuiContext.SetDeferredPresentation(true);
		m_WuiContext.GetClipboard = [](std::string& out)
		{
			out = Application::Get().GetWindow().GetClipboardText();
			return !out.empty();
		};
		m_WuiContext.SetClipboard = [](std::string_view text)
		{
			Application::Get().GetWindow().SetClipboardText(std::string(text));
			return true;
		};

		if (const char* vsProbe = std::getenv("WLD_VSOPEN_PROBE"); vsProbe != nullptr && vsProbe[0] != '\0')
		{
			std::string probeMessage;
			const bool probeOk = OpenInVisualStudio(std::filesystem::path(vsProbe), &probeMessage);
			WLD_CORE_INFO("[vsopen-probe] path={0} ok={1} message={2}", vsProbe, probeOk ? 1 : 0,
				probeMessage);
		}

// ----------------------------------------------------------------------------
		if (m_LauncherMode)
		{
			WLD_CORE_INFO("[launcher] mode=launcher (no project mounted)");
			m_CppModuleStatus.State = CppModuleState::Unloaded;
			m_CppModuleStatus.Ok = false;
			m_CppModuleStatus.Message = "launcher mode: no project mounted";

			m_SceneRenderer = CreateRef<SceneRenderer>();
			m_SceneRenderer->Init();
			m_PreviewRenderer = CreateRef<SceneRenderer>();
			m_PreviewRenderer->Init();
			m_PreviewRenderer->OnResize(480, 270);

			LoadIconTextures();
			RegisterUiTextures();

			m_ShowProjectLauncher = true;
			if (Editor::EditorPreferences::Get().Data().StartupAutoOpenLastProject)
			{
				const std::vector<Editor::RecentProjectEntry> recent = Editor::ProjectLauncher::LoadRecent();
				if (!recent.empty() && recent.front().Valid)
				{
					m_PendingAutoOpenRecent = true;
					m_PendingAutoOpenProject = std::filesystem::u8path(recent.front().Path);
					WLD_CORE_INFO("[launcher] startup: auto-opening the last project '{0}' once "
						"(preference StartupAutoOpenLastProject is on)", m_PendingAutoOpenProject.u8string());
				}
			}
			return;
		}
		std::string moduleError;
		m_GameModuleLoaded = LoadGameModuleForEditor(Application::Get().GetContext(), &moduleError);
		if (!m_GameModuleLoaded)
			WLD_CORE_ERROR("Failed to load Game module: {0}", moduleError);
		m_CppModuleStatus.State = m_GameModuleLoaded ? CppModuleState::Loaded : CppModuleState::Unloaded;
		m_CppModuleStatus.Ok = m_GameModuleLoaded;
		m_CppModuleStatus.Message = m_GameModuleLoaded
			? std::string("Game module loaded") : moduleError;
		InitPlugins();
		{
			std::filesystem::path startupManifestPath;
			if (World::Asset::ProjectManifest::Locate(std::filesystem::current_path(), &startupManifestPath))
			{
				World::Asset::ProjectManifest manifest;
				std::string manifestError;
				if (World::Asset::ProjectManifest::Load(startupManifestPath, &manifest, &manifestError))
				{
					World::ScriptingSettings::Apply(manifest);
					World::AudioSettings::Apply(manifest);
					World::StreamingSettings::Apply(manifest);
					World::InputSettings::Apply(manifest);
					World::NavigationSettings::Apply(manifest);
					const std::string editorLangBefore = Wui::GetLanguage();
					World::LocalizationSettings::Apply(manifest);
					std::error_code prefsEc;
					if (!Editor::EditorPreferences::Get().Path().empty() &&
						std::filesystem::is_regular_file(Editor::EditorPreferences::Get().Path(), prefsEc) &&
						!editorLangBefore.empty() &&
						Wui::GetLanguage() != editorLangBefore)
					{
						Wui::SetLanguage(editorLangBefore);
					}
				}
			}
		}
		{
			std::vector<std::string> scriptComponentDiagnostics;
			const std::size_t syncedScriptComponents = ScriptComponentRegistry::SyncProjectComponents(
				Application::Get().GetContext(), &scriptComponentDiagnostics);
			if (syncedScriptComponents > 0 || !scriptComponentDiagnostics.empty())
			{
				WLD_CORE_INFO("[script-components] synced {0} declarative component(s) ({1} diagnostic(s))",
					syncedScriptComponents, scriptComponentDiagnostics.size());
				for (const std::string& diag : scriptComponentDiagnostics)
					WLD_CORE_WARN("[script-components] {0}", diag);
			}
		}


		// Application initialized Lua before attach; Game registration is now merged.
		if (!m_GameModuleLoaded)
		{
			WLD_CORE_WARN("[Lua] Game module is not registered; skipping the automatic Lua API stub "
				"generation so the committed stub keeps its Game component blocks.");
		}
		else if (!ScriptingSettings::Get().GenerateLuaStubsOnStart)
		{
			WLD_CORE_INFO("[Lua] Skipping automatic Lua API stub generation (scripting.generate_lua_stubs is false).");
		}
		else if (!ScriptEngine::GenerateLuaStubs())
			WLD_CORE_ERROR("Automatic Lua API stub generation failed; keeping the last valid declarations.");

		{
			std::filesystem::path scaffoldRoot = World::Paths::AssetRoot();
			std::filesystem::path manifestPath;
			if (World::Asset::ProjectManifest::Locate(std::filesystem::current_path(), &manifestPath))
				scaffoldRoot = manifestPath.parent_path();
			std::string scaffoldError;
			if (!EnsureScriptEditorScaffold(scaffoldRoot, &scaffoldError))
				WLD_CORE_ERROR("Luau LSP scaffold creation failed: {0}", scaffoldError);
		}

		m_SceneRenderer = CreateRef<SceneRenderer>();
		m_SceneRenderer->Init();
		{
			if (const char* previewEnv = std::getenv("WLD_CAMERA_PREVIEW"))
				m_CameraPreviewEnabled = std::atoi(previewEnv) != 0;
			uint32_t previewWidth = 480, previewHeight = 270;
			if (const char* sizeEnv = std::getenv("WLD_CAMERA_PREVIEW_SIZE"))
			{
				unsigned int w = 0, h = 0;
				if (std::sscanf(sizeEnv, "%ux%u", &w, &h) == 2 && w >= 32 && h >= 32)
				{
					previewWidth = w;
					previewHeight = h;
				}
			}
			m_PreviewRenderer = CreateRef<SceneRenderer>();
			m_PreviewRenderer->Init();
			m_PreviewRenderer->OnResize(previewWidth, previewHeight);
		}

		{
			std::string projectId = "worldengine-editor";
			std::filesystem::path manifestPath;
			if (World::Asset::ProjectManifest::Locate(std::filesystem::current_path(), &manifestPath))
			{
				World::Asset::ProjectManifest manifest;
				std::string manifestError;
				if (World::Asset::ProjectManifest::Load(manifestPath, &manifest, &manifestError) && !manifest.Id.empty())
				{
					projectId = manifest.Id;
					World::RenderSettings::Apply(manifest);
				}
			}
			m_SaveService = std::make_unique<Gameplay::SaveService>(projectId,
				[this] { return m_ActiveScene.get(); });
			m_SaveService->SetSourceProvider([this]() -> std::pair<std::string, std::string>
			{
				if (m_SceneLoad.Active || !m_ActiveScene) return {};
				return { CurrentDocumentLogicalPath(), IsPlaying() ? "play" : IsSimulating() ? "simulate" : "edit" };
			});
		}

		LoadIconTextures();
		RegisterUiTextures();

		std::string startScene = World::Editor::StartupScenePath();
		if (startScene.empty())
			if (const char* fromEnvironment = std::getenv("WLD_START_SCENE"))
				startScene = fromEnvironment;

		std::filesystem::path startupPath;
		if (!startScene.empty())
		{
			startupPath = std::filesystem::path(startScene);
		}
		else
		{
			std::filesystem::path manifestPath;
			if (World::Asset::ProjectManifest::Locate(std::filesystem::current_path(), &manifestPath))
			{
				World::Asset::ProjectManifest manifest;
				std::string manifestError;
				if (World::Asset::ProjectManifest::Load(manifestPath, &manifest, &manifestError)
					&& !manifest.StartScene.empty())
				{
					startupPath = manifest.ResolveContentRoot(manifestPath) / std::filesystem::u8path(manifest.StartScene);
				}
			}
		}

		if (!startupPath.empty())
		{
			WLD_CORE_INFO("Startup scene requested: {0}", startupPath.string());
			DoOpenScene(startupPath);
			if (!m_Document.HasPath())
				WLD_CORE_ERROR("Startup scene could not be opened: {0} ({1})",
					startupPath.string(), m_Document.GetLastError());
		}
		else
		{
			NewScene();
		}

		m_EditorCamera = EditorCamera(45.0f, 1.6f / 0.9f, 0.1f, 1000.0f);
		m_EditorCamera.SetOrthographic(true);
		m_EditorCamera.SetOrthographicSize(10.0f);
		const bool startupIsLevelPackage = !startupPath.empty() && (std::filesystem::is_directory(startupPath) || startupPath.extension() == ".wlevel" || startupPath.extension() == ".level");
		m_EditorCamera3D = EditorCamera3D(60.0f, 1.6f / 0.9f, 0.1f, 2000.0f, 12.0f);
		m_EditorCamera3D.SetViewportSize(1280, 720);
		m_Viewport3D = std::getenv("WLD_VIEWPORT_3D") != nullptr || startupIsLevelPackage;
		m_EditorCamera3D.SetYawPitch(180.0f, 0.0f);
		if (m_ActiveScene)
		{
			auto terrainView = static_cast<const Scene*>(m_ActiveScene.get())->GetRegistry().view<TerrainComponent>();
			if (!terrainView.empty())
			{
				m_Viewport3D = true;
				m_EditorCamera3D.Set2DMode(false);
				m_EditorCamera.SetOrthographic(false);
				m_SelectedEntity = Entity(m_ActiveScene.get(), *terrainView.begin());
				FocusOnSelectedEntity();
			}
			else if (FrameCloseCloth(*m_ActiveScene, m_EditorCamera3D))
			{
				m_Viewport3D = true;
				m_EditorCamera.SetOrthographic(false);
			}
		}

		if (std::getenv("WLD_HIERARCHY_DEMO") && m_ActiveScene)
		{
			Entity parent, child;
			const auto& registry = static_cast<const Scene*>(m_ActiveScene.get())->GetRegistry();
			for (const entt::entity handle : registry.view<TagComponent>())
			{
				const std::string& tag = StringPool::Get().NameOf(registry.get<TagComponent>(handle).Tag);
				if (tag == "Sprite A")
					parent = Entity(m_ActiveScene.get(), handle);
				else if (tag == "Sprite B")
					child = Entity(m_ActiveScene.get(), handle);
			}
			if (child.IsValid() && parent.IsValid())
			{
				m_ActiveScene->DeferStructuralChange([&child, &parent](Scene& scene)
				{
					Hierarchy::SetParent(scene.GetRegistry(), static_cast<entt::entity>(child),
						static_cast<entt::entity>(parent));
				});
				WLD_CORE_INFO("[dev] hierarchy demo: '{0}' (handle={1}) is now a child of '{2}' (handle={3})",
					"Sprite B", static_cast<uint32_t>(static_cast<entt::entity>(child)),
					"Sprite A", static_cast<uint32_t>(static_cast<entt::entity>(parent)));
			}
			else
			{
				int found = 0;
				for (const entt::entity handle : registry.view<SpriteComponent>())
				{
					if (found == 0)
						parent = Entity(m_ActiveScene.get(), handle);
					else if (found == 1)
						child = Entity(m_ActiveScene.get(), handle);
					if (++found >= 2)
						break;
				}
				if (child.IsValid() && parent.IsValid())
				{
					m_ActiveScene->DeferStructuralChange([&child, &parent](Scene& scene)
					{
						Hierarchy::SetParent(scene.GetRegistry(), static_cast<entt::entity>(child),
							static_cast<entt::entity>(parent));
					});
					WLD_CORE_INFO("[dev] hierarchy demo (by handle): child={0} -> parent={1}",
						static_cast<uint32_t>(static_cast<entt::entity>(child)),
						static_cast<uint32_t>(static_cast<entt::entity>(parent)));
				}
				else
					WLD_CORE_WARN("[dev] hierarchy demo: fewer than two sprites in the scene");
			}
		}

// ----------------------------------------------------------------------------
		//
		{
			const std::filesystem::path currentRoot = World::Paths::ProjectDir();
			if (m_ProjectExplicit)
			{
				std::string recentError;
				if (Editor::ProjectLauncher::AddRecent(currentRoot, &recentError))
					WLD_CORE_INFO("[project] recent: recorded '{0}'", currentRoot.u8string());
				else
					WLD_CORE_WARN("[project] recent: could not record '{0}': {1}",
						currentRoot.u8string(), recentError);
			}
			else
			{
				const bool autoOpen = Editor::EditorPreferences::Get().Data().StartupAutoOpenLastProject;
				const std::vector<Editor::RecentProjectEntry> recent = autoOpen
					? Editor::ProjectLauncher::LoadRecent() : std::vector<Editor::RecentProjectEntry>();
				if (!recent.empty() && recent.front().Valid)
				{
					const std::filesystem::path root = std::filesystem::u8path(recent.front().Path);
					if (!Editor::ProjectLauncher::SamePath(root, currentRoot))
					{
						m_PendingAutoOpenRecent = true;
						m_PendingAutoOpenProject = root;
						WLD_CORE_INFO("[project] startup: auto-opening the last project '{0}' once "
							"(preference StartupAutoOpenLastProject is on)", root.u8string());
					}
				}
				if (!m_PendingAutoOpenRecent)
				{
					m_ShowProjectLauncher = true;
					WLD_CORE_INFO("[project] startup: no explicit project — showing the project launcher "
						"(current project '{0}')", currentRoot.u8string());
				}
			}
		}
	}


void EditorLayer::LoadIconTextures(){
		m_IconPlay = TextureLibrary::Get().Get(EditorResourcePath("assets/icons/Icon_Play.wtex"), /*srgb*/ true);

		m_IconStop = TextureLibrary::Get().Get(EditorResourcePath("assets/icons/Icon_Stop.wtex"), /*srgb*/ true);

		m_IconPause = TextureLibrary::Get().Get(EditorResourcePath("assets/icons/Icon_Pause.wtex"), /*srgb*/ true);
		m_IconContinue = TextureLibrary::Get().Get(EditorResourcePath("assets/icons/Icon_Continue.wtex"), /*srgb*/ true);

		m_IconSimulate = TextureLibrary::Get().Get(EditorResourcePath("assets/icons/Icon_SimulateStart.wtex"), /*srgb*/ true);
		m_IconSimulateStop = TextureLibrary::Get().Get(EditorResourcePath("assets/icons/Icon_SimulateStop.wtex"), /*srgb*/ true);
		m_IconSimulatePause = TextureLibrary::Get().Get(EditorResourcePath("assets/icons/Icon_SimulatePause.wtex"), /*srgb*/ true);
		m_IconSimulateContinue = TextureLibrary::Get().Get(EditorResourcePath("assets/icons/Icon_SimulateContinue.wtex"), /*srgb*/ true);
	}


void EditorLayer::OnDetach(){
		WLD_TRACE_FUNCTION();
		m_NetworkPlay.Shutdown();
		Audio::AudioSystem::Get().Shutdown();
		World::Ai::CommandRegistry::Get().UnregisterByOwner("editor");
		if (m_AiServer)
		{
			m_AiServer->Stop();
			m_AiServer.reset();
		}
		WaitForPendingModelImports();
		if (m_SceneLoad.Thread.joinable())
			m_SceneLoad.Thread.join();
		m_SceneLoad.Active = false;
		m_SceneLoadStatus = SceneLoadStatus {};
		if (m_CookingThread.joinable())
			m_CookingThread.join();
		m_ShowCookingProgress = false;
		m_HasRenderedScene = false;
		m_HasValidSceneImage = false;
		m_ProjectBuildRunner.Shutdown();
		m_PluginBuildPending = false;
		m_PluginBuildPluginId.clear();

		m_HotReloadHost.Shutdown();

		SetSceneState(SceneState::Edit);

		ShutdownPlugins();

		m_ActiveScene.reset();
		m_RuntimeScene.reset();
		m_Document = EditorDocument(Application::Get().GetContext());
		ScriptComponentRegistry::UnregisterAll(Application::Get().GetContext());
		if (m_SceneRenderer)
		{
			m_SceneRenderer->Shutdown();
			m_SceneRenderer.reset();
		}
		if (m_PreviewRenderer)
		{
			m_PreviewRenderer->Shutdown();
			m_PreviewRenderer.reset();
		}
		m_Shell.ReleaseIndependentWindows();
		MaterialLibrary::Shutdown();
		ExportOperationLog();
	}


void EditorLayer::OnUpdate(Timestep ts){
		WLD_TRACE_FUNCTION();
		m_NetworkPlay.Tick();
		if (Application::HasInstance() && Application::Get().IsMinimized())
			return;
		LayerTimingScope updateScope(LayerTimingState().Update);
		if (m_WuiAwaitingPresent)
		{
			// A late Vulkan present can complete on demand on the next frame.
			if (Renderer::PresentedUiCount() == m_WuiPresentationCount) HostPresentation::Drain();
			m_WuiContext.PresentFrame(Renderer::PresentedUiCount() != m_WuiPresentationCount);
			m_WuiAwaitingPresent = false;
		}
		Wui::WuiScriptedInput::Get().BeginFrame();
		m_GameUiRouted = false;
		m_LastDeltaSeconds = ts.GetSeconds();
		ProcessPendingRendererChange();
		Audio::AudioSystem::Get().Update(ts.GetSeconds(), m_ActiveScene.get());
		if (m_PendingAutoOpenRecent)
		{
			m_PendingAutoOpenRecent = false;
			const std::filesystem::path root = m_PendingAutoOpenProject;
			m_PendingAutoOpenProject.clear();
			if (!root.empty())
				RelaunchWithProject(root);
		}
		if (m_FlySpeedFeedbackTimer > 0.0f)
			m_FlySpeedFeedbackTimer -= ts.GetSeconds();

		if (m_PendingViewportFocus)
		{
			m_PendingViewportFocus = false;
			m_WuiContext.SetFocus(Wui::HashId("viewport"));
			Wui::WuiTextFocus::Get().Clear();
			WLD_CORE_INFO("[play] viewport focused for runtime input");
		}

		if (m_SceneState == SceneState::Play)
		{
			const bool escapeHeld = Input::IsKeyPressed(KeyCodes::Escape);
			if (escapeHeld && !m_PlayPointerEscHeld && !Wui::WuiTextFocus::Get().BlocksKey(KeyCodes::Escape) &&
				!m_UiHost.BlocksGameplayKey(KeyCodes::Escape))
			{
				auto& window = Application::Get().GetWindow();
				if (window.IsCursorLocked())
				{
					window.SetCursorLocked(false);
					window.SetCursorVisible(true);
					WLD_CORE_INFO("[play] pointer released for UI (Esc)");
				}
				else
				{
					window.SetCursorVisible(false);
					window.SetCursorLocked(true);
					WLD_CORE_INFO("[play] pointer captured for gameplay (Esc)");
				}
				m_PendingViewportFocus = true;
			}
			m_PlayPointerEscHeld = escapeHeld;
		}

		if (m_SceneState != SceneState::Play && m_ViewportFocused && m_ViewportHovered && m_Viewport3DDragging == Viewport3DDrag::Pan && m_EditorCamera3D.Is2DMode())
		{
			float speed = 12.0f * m_FlySpeedScale;
			if (Input::IsKeyPressed(KeyCodes::LeftShift) || Input::IsKeyPressed(KeyCodes::RightShift))
				speed *= 2.5f;

			float right = 0.0f;
			float up = 0.0f;
			if (Input::IsKeyPressed(KeyCodes::D)) right += 1.0f;
			if (Input::IsKeyPressed(KeyCodes::A)) right -= 1.0f;
			if (Input::IsKeyPressed(KeyCodes::W)) up += 1.0f;
			if (Input::IsKeyPressed(KeyCodes::S)) up -= 1.0f;

			if (right != 0.0f || up != 0.0f)
			{
				const float moveDist = speed * ts.GetSeconds();
				m_EditorCamera3D.Pan(right * moveDist, up * moveDist);
			}
		}

		if (m_SceneState == SceneState::Edit
			&& Application::Get().GetWindow().IsCursorLocked()
			&& !Input::IsMouseButtonPressed(1))
		{
			auto& win = Application::Get().GetWindow();
			win.SetCursorLocked(false);
			win.SetCursorPosition(m_FlyAnchorMousePos.x, m_FlyAnchorMousePos.y);
			m_Viewport3DLastMouse = m_FlyAnchorMousePos;
			Wui::WuiRhiBackend::FeedMouseMove(m_FlyAnchorMousePos.x, m_FlyAnchorMousePos.y);
			Wui::WuiRhiBackend::ResetMouseState();
			m_Viewport3DDragging = Viewport3DDrag::None;
		}

		if (m_SceneState != SceneState::Play && m_Viewport3DDragging == Viewport3DDrag::Orbit)
		{
			float speed = 12.0f * m_FlySpeedScale;
			if (Input::IsKeyPressed(KeyCodes::LeftShift) || Input::IsKeyPressed(KeyCodes::RightShift))
				speed *= 2.5f;

			float forward = 0.0f;
			float right = 0.0f;
			float up = 0.0f;

			if (Input::IsKeyPressed(KeyCodes::W)) forward += 1.0f;
			if (Input::IsKeyPressed(KeyCodes::S)) forward -= 1.0f;
			if (Input::IsKeyPressed(KeyCodes::D)) right += 1.0f;
			if (Input::IsKeyPressed(KeyCodes::A)) right -= 1.0f;
			if (Input::IsKeyPressed(KeyCodes::E)) up += 1.0f;
			if (Input::IsKeyPressed(KeyCodes::Q)) up -= 1.0f;

			if (forward != 0.0f || right != 0.0f || up != 0.0f)
			{
				const float moveDist = speed * ts.GetSeconds();
				m_EditorCamera3D.Fly(forward * moveDist, right * moveDist, up * moveDist);
			}
		}


		m_HasRenderedScene = false;
		if (m_PendingViewportSize.x > 0 && m_PendingViewportSize.y > 0)
		{
			m_ViewportResizeDelay -= ts.GetSeconds();
			if (m_ViewportResizeDelay <= 0.0f)
			{
				const glm::vec2 size = m_PendingViewportSize;
				m_PendingViewportSize = { 0, 0 };
				if (m_ViewportSize != size)
				{
					m_ViewportSize = size;
					const glm::vec2 physical = PhysicalViewportSize(size);
					if (m_SceneRenderer)
						m_SceneRenderer->GetTargetFramebuffer()->Resize((uint32_t)physical.x, (uint32_t)physical.y);
					m_HasValidSceneImage = false;
					if (m_ActiveScene)
						m_ActiveScene->OnViewportResize((uint32_t)physical.x, (uint32_t)physical.y);
				}
			}
		}
		const bool assetHotReloadEnabled =
			m_ActiveScene != nullptr && m_SceneRenderer != nullptr && AssetHotReloadEnabled();
		{
			WLD_TRACE_SCOPE("HotReloadHost.Poll");
			m_HotReloadHost.Poll(assetHotReloadEnabled, ts.GetSeconds());
		}
		PollCppModuleBuild();
		PollPluginBuild();
		PollAsyncModelImports();
		TickAsyncOpenScene();
		if (m_SceneLoad.Active)
			return;
		if (!m_ActiveScene || !m_SceneRenderer)
			return;
		PollScriptHotReload(ts.GetSeconds());
		{
			WLD_TRACE_SCOPE("PollAssetHotReload");
			PollAssetHotReload(ts.GetSeconds());
		}
		if (const char* autoPlayFrames = std::getenv("WLD_AUTOPLAY"))
		{
			static int devFrame = 0;
			static bool devAutoPlayDone = false;
			const int target = std::atoi(autoPlayFrames);
			if (!devAutoPlayDone && target > 0 && ++devFrame >= target)
			{
				devAutoPlayDone = true;
				TogglePlay();
				WLD_CORE_INFO("[dev] WLD_AUTOPLAY: entered Play after {0} frames", devFrame);
			}
		}
		if (const char* autoSimulateFrames = std::getenv("WLD_AUTOSIMULATE"))
		{
			static int devSimulateFrame = 0;
			static bool devAutoSimulateDone = false;
			const int target = std::atoi(autoSimulateFrames);
			if (!devAutoSimulateDone && target > 0 && ++devSimulateFrame >= target)
			{
				devAutoSimulateDone = true;
				ToggleSimulate();
				WLD_CORE_INFO("[dev] WLD_AUTOSIMULATE: entered Simulate after {0} frames (scene state {1}, GameApp session {2})",
					devSimulateFrame, static_cast<int>(m_SceneState),
					Gameplay::GameApp::Exists() ? "active" : "missing");
			}
		}
		RunHierarchyClickCheck();
		if (const char* autoPauseFrames = std::getenv("WLD_AUTOPAUSE"))
		{
			static int devPauseCounter = 0;
			static bool devAutoPauseDone = false;
			const int target = std::atoi(autoPauseFrames);
			if (!devAutoPauseDone && m_SceneState == SceneState::Play && target > 0 && ++devPauseCounter >= target)
			{
				devAutoPauseDone = true;
				TogglePause();
				WLD_CORE_INFO("[dev] WLD_AUTOPAUSE: paused after {0} Play frames", devPauseCounter);
			}
		}
		//WLD_CORE_TRACE("Delta Time: {0} ({1} FPS)", ts.GetSeconds(), ts.GetFPS());

		{
			if (m_ViewportFocused && !m_Viewport3D)
			{
				m_EditorCamera.OnUpdate(ts);
			}
		}

		Renderer2D::ResetStats();


		WLD_TRACE_SCOPE("Renderer Clear");


		{
			WLD_TRACE_SCOPE("Renderer Draw");
			LayerTimingScope sceneTickScope(LayerTimingState().SceneTick);
			m_Shell.SyncSequencerSceneControl(m_Document.GetScene().get(), m_SceneState == SceneState::Edit);
			switch (m_SceneState)
			{
				case SceneState::Edit:
					m_ActiveScene->OnUpdateEditor(ts, m_EditorCamera);
					break;
				case SceneState::Play:
				case SceneState::Simulate:
				{
					if (m_UiHost.Enabled())
					{
						const uint32_t windowWidth = Application::Get().GetWindow().GetWidth();
						const uint32_t windowHeight = Application::Get().GetWindow().GetHeight();
						const bool pointerCaptured = m_SceneState == SceneState::Play
							&& Application::Get().GetWindow().IsCursorLocked();
						m_GameUiInput = m_UiInputSampler.Sample(
							glm::vec2(static_cast<float>(windowWidth), static_cast<float>(windowHeight)),
							m_UiHost.WindowKey(), true, pointerCaptured || IsFlyNavigating());
						if (m_UiInputSampler.LostFocus())
							m_UiHost.CancelInput();
						const bool editing = m_UiHost.InputRouter().IsEditing();
						const bool shellEditing = !editing && (Wui::WuiTextFocus::Get().BlocksShortcuts() ||
							m_Shell.WuiContextRef().IsTextInputActive());
						if (shellEditing || (!editing && !m_ViewportFocused && !m_ViewportHovered &&
							!m_GameUiInput.WantKeyboard))
							UiPlatformInputSampler::SuppressKeyboard(m_GameUiInput);
						const Scene* source = m_ActiveScene.get();
						m_UiHost.SetBindingRuntime({ source, Gameplay::GameApp::TryGet() },
							source ? source->CurrentWorldTick() : 0);
						m_UiHost.PollDocumentChanges();
						m_PlayHost.SetPointerCaptured(m_UiHost.RouteInput(m_GameUiInput));
						m_UnclaimedUiInput = m_GameUiInput;
						m_UiHost.FilterUnderlyingInput(m_UnclaimedUiInput);
						m_GameUiOwnsKeyboard = !shellEditing && m_UiHost.InputRouter().LastFrame().KeyboardConsumed;
						m_GameUiRouted = true;
						if (Gameplay::GameApp* app = Gameplay::GameApp::TryGet())
						{
							const UI::UiCommandDispatchResult dispatched =
								UI::UiCommandRouter::Dispatch(m_UiHost.Commands(), app->Events(), &m_UiHost.Navigator());
							if (dispatched.Dispatched > 0)
								WLD_CORE_TRACE("[ui] {0} command(s) -> UiCommandEvent on the EventBus ({1} navigation)",
									dispatched.Dispatched, dispatched.Navigations);
						}
						else if (!m_UiHost.Commands().Empty())
						{
							for (const UI::UiInputCommand& command : m_UiHost.Commands().Commands())
								WLD_CORE_INFO("[ui] command (no GameApp session) node={0} event={1} cmd={2}",
									command.NodeId, command.Event,
									command.Command.empty() ? std::string("(none)") : command.Command);
						}
						m_UiHost.ClearCommands();
					}
					if (const auto gameScene = m_PlayHost.GetScene())
					{
						// WUI bounds are design units. Camera picking uses physical client pixels.
						const bool interactive = m_SceneState == SceneState::Play && m_ViewportHovered &&
							!m_PlayHost.IsPointerCaptured() && !Wui::WuiTextFocus::Get().Active() &&
							!m_Shell.WuiContextRef().IsTextInputActive();
						Gameplay::InputSystem::SetViewport(*gameScene, PhysicalViewportSize(m_ViewportBounds[0]),
							PhysicalViewportSize(m_ViewportBounds[1] - m_ViewportBounds[0]), interactive);
					}
					m_PlayHost.Tick(ts, /*render=*/false);
					// Pump() may have committed a level change during Tick. Keep the
					// rendered scene and UI bindings in the same world as gameplay.
					if (const auto scene = m_PlayHost.GetScene(); scene && scene != m_RuntimeScene)
					{
						m_RuntimeScene = scene;
						UpdateSceneContext(scene);
					}
					if (m_ScenePaused)
						m_ActiveScene->FlushStructuralChanges();
					if (LayerTimingState().Enabled && m_ActiveScene)
					{
						static uint32_t s_SysTimingCounter = 0;
						if (++s_SysTimingCounter >= 120)
						{
							s_SysTimingCounter = 0;
							WLD_CORE_INFO("[scene-systems] {0}", Scene::GetFrameSystemStatsDescription(*m_ActiveScene));
						}
					}
					break;
				}
			}

		}

		Entity selectedEntity = m_SelectedEntity;
		if (!selectedEntity.IsValid() || selectedEntity.GetScene() != m_ActiveScene.get() ||
			m_ActiveScene->IsPendingDestroy(selectedEntity))
		{
			if (selectedEntity.IsValid() && std::getenv("WLD_TRACE_UI"))
			{
				static int traced = 0;
				if (traced < 12)
				{
					++traced;
					WLD_CORE_INFO("[ui] selection cleared: valid={0} entityScene={1} activeScene={2} pendingDestroy={3}",
						1,
						static_cast<const void*>(selectedEntity.GetScene()),
						static_cast<const void*>(m_ActiveScene.get()),
						m_ActiveScene->IsPendingDestroy(selectedEntity) ? 1 : 0);
				}
			}
			m_SelectedEntity = {};
			selectedEntity = {};
		}
		else if (!selectedEntity.HasComponent<TransformComponent>())
			selectedEntity = {}; // Keep Inspector selection, but omit the renderer's outline.

		const ViewportSceneCamera viewportCamera = ResolveViewportSceneCamera();
		if (viewportCamera.CameraPtr == nullptr)
			return;
		const Camera* renderCamera = viewportCamera.CameraPtr;
		const glm::mat4 renderCameraTransform = viewportCamera.Transform;

		m_RendererOptions.ShowGrid = (m_SceneState != SceneState::Play) && m_ShowReferenceGrid;
		m_RendererOptions.ShowSelectionOutline = (m_SceneState != SceneState::Play);
		m_RendererOptions.ShowDebugColliders = (m_SceneState != SceneState::Play);
		m_RendererOptions.ShowDebugLights = (m_SceneState != SceneState::Play);
		const bool anyNavRequested = (m_SceneState != SceneState::Play) && (
			ViewportPanel::IsNavMeshVisible() ||
			NavMeshPanel::ShowPolygons ||
			NavMeshPanel::ShowPaths ||
			NavMeshPanel::ShowObstacles ||
			NavMeshPanel::ShowOffMeshLinks ||
			NavMeshPanel::ShowAreaCosts);
		m_RendererOptions.ShowNavMesh = anyNavRequested;
		m_RendererOptions.ShowNavPolygons = NavMeshPanel::ShowPolygons;
		m_RendererOptions.ShowNavPaths = NavMeshPanel::ShowPaths;
		m_RendererOptions.ShowNavObstacles = NavMeshPanel::ShowObstacles;
		m_RendererOptions.ShowNavOffMeshLinks = NavMeshPanel::ShowOffMeshLinks;
		m_RendererOptions.ShowNavAreaCosts = NavMeshPanel::ShowAreaCosts;
		m_RendererOptions.FillNavPolygons = NavMeshPanel::FillPolygons;
		const Editor::EditorPreferencesData& prefs = Editor::EditorPreferences::Get().Data();
		m_RendererOptions.ShowEditorWireframes = (m_SceneState != SceneState::Play);
		m_RendererOptions.ShowColliderOutlines = prefs.ViewportColliderOutlinesEnabled;
		m_RendererOptions.ShowAllColliders = prefs.ViewportColliderOutlinesAll;
		m_RendererOptions.ShowAllLights = prefs.ViewportLightRangesAll;
		m_RendererOptions.ShowAllAudio = ViewportPanel::IsAllAudioGizmosVisible() || (std::getenv("WLD_AUDIO_DEBUG") != nullptr);
		m_RendererOptions.ShowLocalWindAll = (m_Shell.GetEditorToolMode() == EditorToolMode::Foliage);
		m_RendererOptions.ShowWorldPartition = ViewportPanel::IsWorldPartitionVisible();
		m_RendererOptions.ShowOctreeBounds = ViewportPanel::IsOctreeBoundsVisible();
		m_RendererOptions.ShowMeshletClusters = ViewportPanel::IsMeshletClustersVisible();
		m_RendererOptions.ShowPhysicsDebug = (std::getenv("WLD_PHYSICS_DEBUG") != nullptr)
			|| (m_ActiveScene && m_ActiveScene->GetWorldSettings().PhysicsDebug);
		const Level::LevelPartitionSettings partSettings = m_Shell.GetLevelPartitionSettings();
		m_RendererOptions.PartitionGridCellSize = partSettings.GridCellSize;
		m_RendererOptions.PartitionGridPlane = static_cast<uint8_t>(partSettings.GridPlane);
		m_RendererOptions.OverlayUiScale = Wui::UiScale();
		const Wui::WuiTheme& uiTheme = Wui::CurrentTheme();
		m_RendererOptions.OverlayPalette.Warning = { uiTheme.Warning.R, uiTheme.Warning.G, uiTheme.Warning.B, uiTheme.Warning.A };
		m_RendererOptions.OverlayPalette.Accent  = { uiTheme.Accent.R,  uiTheme.Accent.G,  uiTheme.Accent.B,  uiTheme.Accent.A };
		m_RendererOptions.OverlayPalette.Success = { uiTheme.Success.R, uiTheme.Success.G, uiTheme.Success.B, uiTheme.Success.A };
		m_RendererOptions.OverlayPalette.Info    = { uiTheme.Info.R,    uiTheme.Info.G,    uiTheme.Info.B,    uiTheme.Info.A };
		m_RendererOptions.OverlayPalette.Border  = { uiTheme.Border.R,  uiTheme.Border.G,  uiTheme.Border.B,  uiTheme.Border.A };

		static const bool hasAutomatedSceneCaptureOrPick =
			std::getenv("WLD_HEADLESS") != nullptr
			|| std::getenv("WLD_CAPTURE_PATH") != nullptr
			|| std::getenv("WLD_CAPTURE_PREVIEW") != nullptr
			|| std::getenv("WLD_PICK_AT") != nullptr
			|| std::getenv("WLD_PICK_SELFTEST") != nullptr
			|| std::getenv("WLD_SCREEN_CAPTURE_DIR") != nullptr;
		const bool skipHiddenViewportRender =
			m_SceneState == SceneState::Edit
			&& m_HasValidSceneImage
			&& m_Shell.HasUiRenderedOnce()
			&& !m_Shell.IsViewportRendered()
			&& !hasAutomatedSceneCaptureOrPick;
		if (!skipHiddenViewportRender)
		{
		LayerTimingScope sceneRenderScope(LayerTimingState().SceneRender);
		auto materialPreview = m_Shell.BeginFloatingMaterialPreview();
		m_SceneRenderer->BeginScene(m_ActiveScene.get(), m_RendererOptions);
		m_SceneRenderer->SetDeltaSeconds(m_LastDeltaSeconds);
		const Entity outlineEntity = (m_SceneState != SceneState::Play) ? selectedEntity : Entity {};
		m_SceneRenderer->SubmitScene(*renderCamera, renderCameraTransform, outlineEntity);
		m_SceneRenderer->EndScene();
		materialPreview.reset();
		if (m_CameraPreviewEnabled && m_SceneState != SceneState::Play)
			RenderCameraPreview();
		m_HasRenderedScene = true;
		m_HasValidSceneImage = true;
		}
		CaptureFrameIfRequested();
		RunPickCheck();
		if (const char* selectEnv = std::getenv("WLD_SELECT_HANDLE"))
		{
			static bool s_Selected = false;
			const bool waitForPlay = std::getenv("WLD_SELECT_IN_PLAY") != nullptr;
			const bool ready = waitForPlay ? (m_SceneState == SceneState::Play) : (m_SceneState == SceneState::Edit);
			if (!s_Selected && ready && m_ActiveScene)
			{
				s_Selected = true;
				Entity target;
				if (std::strcmp(selectEnv, "camera") == 0)
					target = m_ActiveScene->GetPrimaryCameraEntity();
				else
					target = Entity(m_ActiveScene.get(), static_cast<entt::entity>(std::atoi(selectEnv)));
				if (!target.IsValid() && std::strcmp(selectEnv, "camera") != 0)
				{
					const entt::registry& registry = static_cast<const Scene*>(m_ActiveScene.get())->GetRegistry();
					for (const entt::entity entity : registry.view<TransformComponent, MeshRendererComponent>())
					{
						target = Entity(m_ActiveScene.get(), entity);
						break;
					}
				}
				m_SelectedEntity = target;
				WLD_CORE_INFO("[dev] select handle={0} play={1} -> valid={2} handle={3}",
					std::atoi(selectEnv), m_SceneState == SceneState::Play ? 1 : 0,
					m_SelectedEntity.IsValid() ? 1 : 0,
					m_SelectedEntity.IsValid() ? static_cast<uint32_t>(static_cast<entt::entity>(m_SelectedEntity)) : 0u);
			}
		}
	}


void EditorLayer::CaptureFrameIfRequested(){
		static const auto startTime = std::chrono::steady_clock::now();
		static int countdown = -1;
		if (countdown == -1)
		{
			const char* frames = std::getenv("WLD_CAPTURE_FRAMES");
			countdown = frames ? std::atoi(frames) : -2;
		}
		if (countdown > 0)
		{
			const char* delayEnv = std::getenv("WLD_CAPTURE_DELAY_SECONDS");
			const double delay = delayEnv ? std::atof(delayEnv) : 2.0;
			const double elapsed = std::chrono::duration<double>(
				std::chrono::steady_clock::now() - startTime).count();
			if (elapsed < delay)
				return;
		}
		if (countdown > 0)
		{
			--countdown;
			return;
		}
		if (countdown != 0)
			return;
		countdown = -2;

		const char* pathEnv = std::getenv("WLD_CAPTURE_PATH");
		if (pathEnv && pathEnv[0] && m_SceneRenderer)
		{
			WLD_CORE_INFO("[capture] scene target {0}x{1}, viewport {2}x{3}",
				m_SceneRenderer->GetWidth(), m_SceneRenderer->GetHeight(),
				static_cast<uint32_t>(m_ViewportSize.x), static_cast<uint32_t>(m_ViewportSize.y));
			m_SceneRenderer->CaptureFrame(pathEnv);
		}
		if (const char* previewPath = std::getenv("WLD_CAPTURE_PREVIEW"))
		{
			if (previewPath[0] && m_PreviewRenderer && m_CameraPreviewEnabled &&
				GetPreviewCameraEntity().IsValid())
			{
				WLD_CORE_INFO("[capture] camera preview target {0}x{1}",
					m_PreviewRenderer->GetWidth(), m_PreviewRenderer->GetHeight());
				m_PreviewRenderer->CaptureFrame(previewPath);
			}
		}
	}


void EditorLayer::RunHierarchyClickCheck(){
		if (m_DevClickFramesAfterPlay == -1)
		{
			const char* requested = std::getenv("WLD_HIERARCHY_CLICK");
			if (!requested || !requested[0])
			{
				m_DevClickFramesAfterPlay = -2;
				return;
			}
			const int frames = std::atoi(requested);
			m_DevClickFramesAfterPlay = frames < 3 ? 3 : frames;
		}
		if (m_DevClickFramesAfterPlay == -2 || m_SceneState != SceneState::Play)
			return;

		if (m_DevClickVerifyCountdown >= 0)
		{
			if (--m_DevClickVerifyCountdown > 0)
				return;
			const bool selected = m_SelectedEntity.IsValid() && m_SelectedEntity.GetScene() == m_ActiveScene.get();
			if (selected)
				WLD_CORE_INFO("[dev] hierarchy-click check: PASS (handle={0}, scene={1})",
					static_cast<uint32_t>(static_cast<entt::entity>(m_SelectedEntity)),
					static_cast<const void*>(m_SelectedEntity.GetScene()));
			else
				WLD_CORE_ERROR("[dev] hierarchy-click check: FAIL (valid={0}, selectedScene={1}, activeScene={2})",
					m_SelectedEntity.IsValid() ? 1 : 0,
					m_SelectedEntity.IsValid() ? static_cast<const void*>(m_SelectedEntity.GetScene()) : nullptr,
					static_cast<const void*>(m_ActiveScene.get()));
			Application::Get().Close();
			return;
		}

		if (++m_DevClickPlayFrames < m_DevClickFramesAfterPlay)
			return;
		if (!m_Shell.DebugClickHierarchyRow(0))
		{
			WLD_CORE_ERROR("[dev] hierarchy-click check: FAIL (no hierarchy row available; panel hidden?)");
			Application::Get().Close();
			return;
		}
		WLD_CORE_INFO("[dev] hierarchy-click: invoked row 0 click after {0} Play frames", m_DevClickPlayFrames);
		m_DevClickVerifyCountdown = 3;
	}


void EditorLayer::RunPickCheck(){
		if (m_DevPickFrames == -1)
		{
			m_DevPickSelfTest = std::getenv("WLD_PICK_SELFTEST") != nullptr;
			const char* spec = m_DevPickSelfTest ? nullptr : std::getenv("WLD_PICK_AT");
			if ((!spec || !spec[0]) && !m_DevPickSelfTest)
			{
				m_DevPickFrames = -2;
				return;
			}
			const char* framesEnv = std::getenv("WLD_PICK_FRAMES");
			m_DevPickFrames = framesEnv ? std::atoi(framesEnv) : 30;
			if (m_DevPickFrames < 3)
				m_DevPickFrames = 3;
			if (m_DevPickSelfTest)
			{
				m_DevPickFrames = m_DevPickFrames < 3 ? 3 : m_DevPickFrames;
				return;
			}
			std::string text(spec);
			size_t start = 0;
			while (start <= text.size())
			{
				const size_t end = text.find(';', start);
				const std::string point = text.substr(start, end == std::string::npos ? std::string::npos : end - start);
				float x = 0.0f, y = 0.0f;
				if (std::sscanf(point.c_str(), "%f,%f", &x, &y) == 2)
					m_DevPickPoints.push_back({ x, y });
				if (end == std::string::npos)
					break;
				start = end + 1;
			}
			if (m_DevPickPoints.empty())
			{
				WLD_CORE_ERROR("[dev] WLD_PICK_AT has no valid 'x,y' point: {0}", text);
				m_DevPickFrames = -2;
				return;
			}
		}
		if (m_DevPickFrames == -2 || m_SceneState != SceneState::Edit)
			return;
		if (++m_DevPickFrameCount < m_DevPickFrames)
			return;
		{
			static const auto s_Start = std::chrono::steady_clock::now();
			const char* delayEnv = std::getenv("WLD_PICK_DELAY_SECONDS");
			const double delay = delayEnv ? std::atof(delayEnv) : 1.0;
			const double elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - s_Start).count();
			if (elapsed < delay)
				return;
		}

		if (m_DevPickSelfTest)
		{
			std::vector<int32_t> ids;
			if (!m_SceneRenderer->ReadEntityIdBuffer(ids))
			{
				WLD_CORE_ERROR("[dev] pick self-test: FAIL (entity attachment readback failed)");
				Application::Get().Close();
				return;
			}
			const int32_t width = static_cast<int32_t>(m_SceneRenderer->GetWidth());
			const int32_t height = static_cast<int32_t>(m_SceneRenderer->GetHeight());
			const glm::vec2 viewportSpan {
				m_ViewportBounds[1].x - m_ViewportBounds[0].x,
				m_ViewportBounds[1].y - m_ViewportBounds[0].y };
			const float texelToViewportX = viewportSpan.x / static_cast<float>(width);
			const float texelToViewportY = viewportSpan.y / static_cast<float>(height);
			std::map<int32_t, glm::ivec2> sample;
			for (int32_t y = 1; y < height - 1 && sample.size() < 64; ++y)
				for (int32_t x = 1; x < width - 1; ++x)
				{
					const int32_t id = ids[static_cast<size_t>(y) * width + x];
					if (id == -1 || sample.count(id))
						continue;
					if (ids[static_cast<size_t>(y) * width + x - 1] == id &&
						ids[static_cast<size_t>(y) * width + x + 1] == id &&
						ids[static_cast<size_t>(y - 1) * width + x] == id &&
						ids[static_cast<size_t>(y + 1) * width + x] == id)
						sample[id] = { x, y };
				}
			int checked = 0;
			int failed = 0;
			for (const auto& [id, point] : sample)
			{
				const Entity picked = GetEntityAtMousePosition({ static_cast<float>(point.x) * texelToViewportX,
					static_cast<float>(point.y) * texelToViewportY });
				const int32_t pickedId = picked.IsValid()
					? static_cast<int32_t>(static_cast<uint32_t>(static_cast<entt::entity>(picked))) : -1;
				const bool ok = pickedId == id;
				++checked;
				if (!ok)
					++failed;
				WLD_CORE_INFO("[dev] pick self-test: entity id={0} at ({1},{2}) -> picked={3} {4}",
					id, point.x, point.y, pickedId, ok ? "PASS" : "FAIL");
			}
			WLD_CORE_INFO("[dev] pick self-test: {0} (checked={1} failed={2})",
				failed == 0 && checked > 0 ? "PASS" : "FAIL", checked, failed);
			Application::Get().Close();
			return;
		}

		for (const glm::vec2& point : m_DevPickPoints)
		{
			static bool s_EnvLogged = false;
			if (!s_EnvLogged)
			{
				s_EnvLogged = true;
				WLD_CORE_INFO("[dev] pick env: backend={0} window={1}x{2} viewport={3}x{4} target={5}x{6} bounds=({7},{8})-({9},{10})",
					Renderer::GetBackendName(),
					Application::Get().GetWindow().GetWidth(), Application::Get().GetWindow().GetHeight(),
					static_cast<int>(m_ViewportSize.x), static_cast<int>(m_ViewportSize.y),
					m_SceneRenderer->GetWidth(), m_SceneRenderer->GetHeight(),
					static_cast<int>(m_ViewportBounds[0].x), static_cast<int>(m_ViewportBounds[0].y),
					static_cast<int>(m_ViewportBounds[1].x), static_cast<int>(m_ViewportBounds[1].y));
			}
			const Entity picked = GetEntityAtMousePosition(point);
			WLD_CORE_INFO("[dev] pick at ({0},{1}) -> handle={2} valid={3}",
				static_cast<int>(point.x), static_cast<int>(point.y),
				picked.IsValid() ? static_cast<uint32_t>(static_cast<entt::entity>(picked)) : 0u,
				picked.IsValid() ? 1 : 0);
		}
		Application::Get().Close();
	}



void EditorLayer::OnUiFrame(){
		WLD_TRACE_FUNCTION();
		LayerTimingScope uiFrameScope(LayerTimingState().UiFrame);
		const bool timingEnabled = LayerTimingState().Enabled;
		const double uiStart = timingEnabled ? LayerTimingNowMs() : 0.0;

		static Wui::WuiRhiBackend wuiBackend;

		if (Application::HasInstance() && Application::Get().IsMinimized())
			return;

		Application::Get().GetWindow().MakeCurrent();

		if (m_AiServer)
			m_AiServer->Pump();

		ProcessPluginReloadRequests();

		World::TextureLibrary::Get().PumpCompletions(6);

		Wui::WuiInputState input;
		if (wuiBackend.BeginFrame(input))
		{
			const bool cursorLocked = Application::HasInstance() && Application::Get().GetWindow().IsCursorLocked();
			const bool isNavigating = IsFlyNavigating();
			if (cursorLocked || isNavigating)
			{
				input.MousePos = { -10000.0f, -10000.0f };
				input.Wheel = 0.0f;
				for (int button = 0; button < 3; ++button)
				{
					input.MouseDown[button] = false;
					input.MouseClicked[button] = false;
					input.MouseReleased[button] = false;
					input.MouseDoubleClicked[button] = false;
				}
			}
			Wui::WuiScriptedInput::Get().Apply(m_UiHost.WindowKey(), input);
			if (m_GameUiRouted && m_GameUiOwnsKeyboard)
				UiPlatformInputSampler::SuppressKeyboard(input);
			m_WuiContext.BeginFrame(input);
			if (Wui::WuiTextureRegistry::Get().Generation() != m_UiTextureGeneration)
				RegisterUiTextures();
			if (m_SceneRenderer && m_SceneRenderer->GetColorTexture())
			{
				if (!m_SceneTextureId)
					m_SceneTextureId = Wui::WuiTextureRegistry::Get().Register(m_SceneRenderer->GetColorTexture());
				else
					Wui::WuiTextureRegistry::Get().Update(m_SceneTextureId, m_SceneRenderer->GetColorTexture());
			}
			if (m_CameraPreviewEnabled && m_PreviewRenderer && m_PreviewRenderer->GetColorTexture())
			{
				if (!m_PreviewTextureId)
					m_PreviewTextureId = Wui::WuiTextureRegistry::Get().Register(m_PreviewRenderer->GetColorTexture());
				else
					Wui::WuiTextureRegistry::Get().Update(m_PreviewTextureId, m_PreviewRenderer->GetColorTexture());
			}
			{
				static const char* openAt = std::getenv("WLD_OPEN_MATERIAL_AT");
				static const char* openPath = std::getenv("WLD_OPEN_MATERIAL_PATH");
				if (openAt && *openAt && openPath && *openPath)
				{
					static int openFrame = 0;
					if (++openFrame == std::atoi(openAt))
					{
						WLD_CORE_INFO("[diag] open material editor at frame {0}: {1}", openFrame, openPath);
						m_Shell.OpenMaterialEditor(openPath);
					}
				}
			}
			const double beginEnd = timingEnabled ? LayerTimingNowMs() : 0.0;
			m_Shell.OnRender(m_WuiContext);
			DrawPlayModeGameUi(m_WuiContext, input);
			m_WuiContext.EndFrame();
			const double shellEnd = timingEnabled ? LayerTimingNowMs() : 0.0;
			m_WuiPresentationCount = Renderer::PresentedUiCount();
			wuiBackend.Render(m_WuiContext.Commands(), m_WuiContext.OverlayCommands());
			m_WuiAwaitingPresent = wuiBackend.Submitted();
			if (!m_WuiAwaitingPresent) m_WuiContext.PresentFrame(false);
			CaptureScreenSequence();
			Renderer::FlushPresentCaptures();
			if (timingEnabled)
			{
				LayerTiming& timing = LayerTimingState();
				timing.Begin += beginEnd - uiStart;
				timing.Shell += shellEnd - beginEnd;
				timing.WuiRender += LayerTimingNowMs() - shellEnd;
			}
		}
		else if (m_UiHost.Enabled())
		{
			m_UiHost.CancelInput();
			m_UiHost.ClearSurface();
		}
		wuiBackend.EndFrame(m_WuiContext.Cursor());
		LayerTimingFlush();

		// WeMcp can keep an empty editor alive for an entire desktop session.
		// Yield between requests only in that host, never in a hidden benchmark,
		// an authored scene, or a running simulation. Waiting after the pump
		// lets the next edit tick consume idle wall time before a play command.
		static const bool idleHost = std::getenv("WLD_HEADLESS") != nullptr
			&& !std::getenv("WLD_AUTOPLAY") && !std::getenv("WLD_SCREEN_CAPTURE_DIR")
			&& !std::getenv("WLD_CAPTURE_PATH") && !std::getenv("WLD_CAPTURE_PREVIEW")
			&& !std::getenv("WLD_PICK_AT") && !std::getenv("WLD_PICK_SELFTEST");
		if (idleHost && m_AiServer && !m_ProjectExplicit && !m_LauncherMode &&
			m_SceneState == SceneState::Edit && !m_Document.HasPath() && !m_Document.IsDirty() &&
			!m_SceneLoad.Active && !m_PendingAction && m_PendingModelImports.empty() &&
			!m_ProjectBuildRunner.IsRunning() && m_AiRecordPath.empty() &&
			(!m_ActiveScene || static_cast<const Scene&>(*m_ActiveScene).GetRegistry().view<UUIDComponent>().empty()))
			m_AiServer->WaitForActivity();
	}


EditorLayer::ViewportSceneCamera EditorLayer::ResolveViewportSceneCamera(){
		ViewportSceneCamera result;
		m_ViewportCamera3D = Camera { m_EditorCamera3D.GetProjectionMatrix(false) };
		result.CameraPtr = &m_ViewportCamera3D;
		result.Transform = glm::inverse(m_EditorCamera3D.GetViewMatrix());

		if (m_SceneState == SceneState::Play && !m_ScenePaused && m_ActiveScene)
		{
			Entity cameraEntity = m_ActiveScene->GetPrimaryCameraEntity();
			if (!cameraEntity.IsValid() || m_ActiveScene->IsPendingDestroy(cameraEntity) ||
				!cameraEntity.HasComponent<CameraComponent>() || !cameraEntity.HasComponent<TransformComponent>())
				return {};
			result.CameraPtr = &m_ActiveScene->GetCameraView(static_cast<entt::entity>(cameraEntity));
			result.Transform = cameraEntity.GetComponent<TransformComponent>().GetLocalMatrix();
		}
		return result;
	}


void EditorLayer::DrawPlayModeGameUi(Wui::WuiContext& ctx, const Wui::WuiInputState& input){
		if (m_SceneState != SceneState::Play && m_SceneState != SceneState::Simulate)
			return;

		const Wui::WuiRect panelRect = m_Shell.ViewportRect();
		const glm::vec2 origin { m_ViewportBounds[0].x, m_ViewportBounds[0].y };
		const glm::vec2 size { m_ViewportBounds[1].x - m_ViewportBounds[0].x,
			m_ViewportBounds[1].y - m_ViewportBounds[0].y };
		if (!m_Shell.IsViewportRendered() || panelRect.W <= 0 || panelRect.H <= 0 || size.x <= 0 || size.y <= 0)
		{
			m_UiHost.CancelInput();
			m_UiHost.ClearSurface();
			return;
		}

		//
		const float uiScale = Wui::UiScale() > 0.0f ? Wui::UiScale() : 1.0f;
		UI::UiSurface surface;
		surface.PhysicalSize = size;
		surface.DpiScale = 1.0f;
		Wui::ClipScope clip(ctx, panelRect);
		if (m_ActiveScene)
		{
			// Immediate script UI is below the document. Its custom controls can
			// read raw input directly, so masking only Wui::IsClicked is insufficient.
			const auto saved = ctx.Input();
			if (m_GameUiRouted)
				ctx.Input() = m_UnclaimedUiInput;
			ctx.ClearPointerClickConsumed(0);
			ctx.SetScriptUiOrigin(origin);
			ScriptEngine::DrawScriptUi(*m_ActiveScene, ctx);
			ctx.SetScriptUiOrigin({ 0.0f, 0.0f });
			ctx.Input() = saved;
		}
		if (!m_UiHost.Enabled())
			return;
		m_UiHost.SetSurface(surface);
		m_UiHost.SetOrigin(origin);

		glm::mat4 worldViewProjection(1.0f);
		glm::vec2 worldScreenSize(0.0f);
		bool worldCameraReady = false;
		if (m_SceneState == SceneState::Play && !m_ScenePaused)
		{
			worldCameraReady = m_PlayHost.GetMainCameraViewProjection(worldViewProjection, worldScreenSize);
		}
		else
		{
			const ViewportSceneCamera viewportCamera = ResolveViewportSceneCamera();
			if (viewportCamera.CameraPtr != nullptr)
			{
				worldViewProjection = viewportCamera.CameraPtr->GetProjectionMatrix() *
					glm::inverse(viewportCamera.Transform);
				worldScreenSize = size * uiScale;
				worldCameraReady = worldScreenSize.x > 0.0f && worldScreenSize.y > 0.0f;
			}
		}
		if (worldCameraReady)
		{
			m_UiHost.SetWorldSpace(true);
			m_UiHost.SetWorldCamera({ worldViewProjection, worldScreenSize });
		}
		else
		{
			m_UiHost.SetWorldSpace(false);
		}

		{
			const Scene* bindingScene = m_ActiveScene.get();
			m_UiHost.SetBindingRuntime(
				UI::UiBindingContext { bindingScene, Gameplay::GameApp::TryGet() },
				bindingScene != nullptr ? bindingScene->CurrentWorldTick() : 0);
		}
		m_UiHost.DrawFrame(ctx, m_GameUiRouted ? m_GameUiInput : input);
	}


void EditorLayer::CaptureScreenSequence(){
		static const char* dir = std::getenv("WLD_SCREEN_CAPTURE_DIR");
		if (!dir || !*dir)
			return;
		static int every = std::getenv("WLD_SCREEN_CAPTURE_EVERY") ? std::atoi(std::getenv("WLD_SCREEN_CAPTURE_EVERY")) : 1;
		static int start = std::getenv("WLD_SCREEN_CAPTURE_START") ? std::atoi(std::getenv("WLD_SCREEN_CAPTURE_START")) : 0;
		static int count = std::getenv("WLD_SCREEN_CAPTURE_COUNT") ? std::atoi(std::getenv("WLD_SCREEN_CAPTURE_COUNT")) : 60;
		static int captured = 0;
		static int frame = 0;
		if (every <= 0)
			every = 1;
		++frame;
		if (frame < start || captured >= count || (frame - start) % every != 0)
			return;
		const std::string path = std::string(dir) + "/screen-" + std::to_string(captured) + ".ppm";
		const auto& window = Application::Get().GetWindow();
		Renderer::RequestPresentCapture(nullptr, path, window.GetWidth(), window.GetHeight());
		++captured;
	}


void EditorLayer::ExportOperationLog(){
		if (auto* log = dynamic_cast<OperationsPanel*>(m_Shell.FindEditorPanel("operations")))
			log->Export(m_Shell);
	}


void EditorLayer::OnEvent(Event& event){
		WLD_TRACE_FUNCTION();
		if (event.GetEventType() == EventType::WindowLostFocus)
		{
			auto& context = m_Shell.WuiContextRef();
			context.CloseAllPopups();
			context.SetFocus(0);
			Wui::WuiTextFocus::Get().BeginContextFrame(&context);
		}

		const bool isNavigating = (m_Viewport3DDragging != Viewport3DDrag::None);
		if (m_SceneState != SceneState::Play && (isNavigating || m_ViewportHovered))
		{
			EventDispatcher cameraDispatcher(event);
			cameraDispatcher.Dispatch<MouseButtonPressedEvent>([this](MouseButtonPressedEvent& e)
			{
				if (m_Viewport3DDragging == Viewport3DDrag::Orbit)
				{
					return true;
				}
				const bool spacePressed = Input::IsKeyPressed(KeyCodes::Space);
				const bool altPressed = Input::IsKeyPressed(KeyCodes::LeftAlt) || Input::IsKeyPressed(KeyCodes::RightAlt);
				if (e.GetMouseButton() == 0 && spacePressed)
				{
					m_Viewport3DDragging = Viewport3DDrag::Pan;
					return true;
				}
				if (m_EditorCamera3D.Is2DMode())
				{
					m_Viewport3DDragging = (e.GetMouseButton() == 1 || e.GetMouseButton() == 2)
						? Viewport3DDrag::Pan : Viewport3DDrag::None;
				}
				else
				{
					if (altPressed && e.GetMouseButton() == 0)
					{
						// Industry standard shortcut: Alt + Left Mouse Button for Orbit rotation
						m_Viewport3DDragging = Viewport3DDrag::Orbit;
					}
					else if (altPressed && e.GetMouseButton() == 2)
					{
						m_Viewport3DDragging = Viewport3DDrag::Pan;
					}
					else
					{
						m_Viewport3DDragging = e.GetMouseButton() == 1
							? Viewport3DDrag::Orbit
							: (e.GetMouseButton() == 2 ? Viewport3DDrag::Pan : Viewport3DDrag::None);
					}
				}
				if (m_Viewport3DDragging != Viewport3DDrag::None)
				{
					m_ViewportFocused = true;
				}
				if (m_Viewport3DDragging == Viewport3DDrag::Orbit)
				{
					auto& win = Application::Get().GetWindow();
					if (!win.IsCursorLocked())
					{
						m_FlyAnchorMousePos = { Input::GetMouseX(), Input::GetMouseY() };
						win.SetCursorLocked(true);
						m_Viewport3DLastMouse = m_FlyAnchorMousePos;
						Wui::WuiRhiBackend::ResetMouseState();
					}
					return true;
				}
				return false;
			});
			cameraDispatcher.Dispatch<MouseButtonReleasedEvent>([this](MouseButtonReleasedEvent& e)
			{
				if (e.GetMouseButton() == 1 || (e.GetMouseButton() == 0 && m_Viewport3DDragging == Viewport3DDrag::Orbit))
				{
					auto& win = Application::Get().GetWindow();
					if (win.IsCursorLocked())
					{
						win.SetCursorLocked(false);
						win.SetCursorPosition(m_FlyAnchorMousePos.x, m_FlyAnchorMousePos.y);
						m_Viewport3DLastMouse = m_FlyAnchorMousePos;
						Wui::WuiRhiBackend::FeedMouseMove(m_FlyAnchorMousePos.x, m_FlyAnchorMousePos.y);
						Wui::WuiRhiBackend::ResetMouseState();
					}
					m_Viewport3DDragging = Viewport3DDrag::None;
					return true;
				}
				if (m_Viewport3DDragging == Viewport3DDrag::Orbit)
				{
					return true;
				}
				if (m_Viewport3DDragging != Viewport3DDrag::None)
				{
					m_Viewport3DDragging = Viewport3DDrag::None;
					return true;
				}
				return false;
			});
			cameraDispatcher.Dispatch<MouseMovedEvent>([this](MouseMovedEvent& e)
			{
				const float dx = e.GetX() - m_Viewport3DLastMouse.x;
				const float dy = e.GetY() - m_Viewport3DLastMouse.y;
				m_Viewport3DLastMouse = { e.GetX(), e.GetY() };
				if (m_Viewport3DDragging == Viewport3DDrag::Orbit)
				{
					constexpr float kSensitivity = 0.18f;
					const bool altPressed = Input::IsKeyPressed(KeyCodes::LeftAlt) || Input::IsKeyPressed(KeyCodes::RightAlt);
					if (altPressed)
					{
						const float deltaYaw = dx * kSensitivity;
						const float deltaPitch = dy * kSensitivity;
						m_EditorCamera3D.Orbit(deltaYaw, deltaPitch);
					}
					else
					{
						const float deltaYaw = dx * kSensitivity;
						const float deltaPitch = dy * kSensitivity;
						m_EditorCamera3D.RotateInPlace(deltaYaw, deltaPitch);
					}
					return true;
				}
				else if (m_Viewport3DDragging == Viewport3DDrag::Pan)
				{
					const float uiScale = Wui::UiScale() > 0.0f ? Wui::UiScale() : 1.0f;
					const float viewportHeight = m_ViewportSize.y > 1.0f
						? m_ViewportSize.y
						: static_cast<float>(Application::Get().GetWindow().GetHeight()) / uiScale;
					const float viewportHeightWorld = m_EditorCamera3D.IsOrthographic()
						? m_EditorCamera3D.GetOrthographicSize()
						: (2.0f * m_EditorCamera3D.GetDistance() * std::tan(glm::radians(m_EditorCamera3D.GetFOV()) * 0.5f));
					const float unitsPerDesignUnit = kPanUnitsPerViewportHeight
						* viewportHeightWorld / std::max(viewportHeight, 1.0f);
					const float panDx = -dx / uiScale * unitsPerDesignUnit;
					const float panDy = -dy / uiScale * unitsPerDesignUnit;
					m_EditorCamera3D.Pan(panDx, panDy);
					return true;
				}
				return false;
			});
			cameraDispatcher.Dispatch<MouseScrolledEvent>([this](MouseScrolledEvent& e)
			{
				if (m_Viewport3DDragging == Viewport3DDrag::Orbit)
				{
					const float delta = e.GetYOffset();
					m_FlySpeedScale = std::clamp(m_FlySpeedScale * (1.0f + delta * 0.15f), 0.1f, 10.0f);
					m_FlySpeedFeedbackTimer = 2.5f;
					return true;
				}
				m_EditorCamera3D.Dolly(-e.GetYOffset() * 0.6f);
				return false;
			});
		}

		EventDispatcher dispatcher(event);

		dispatcher.Dispatch<WindowCloseEvent>(WLD_BIND_EVENT_FN(EditorLayer::OnWindowClose));
		// Application::OnEvent has already fed the WUI collector. Do not fan a
		// game text edit out to viewport tools or editor shortcuts as well.
		if (event.IsInCategory(EventCategoryKeyboard) && m_UiHost.InputRouter().IsEditing())
		{
			event.m_Handled = true;
			return;
		}
		dispatcher.Dispatch<KeyPressedEvent>(WLD_BIND_EVENT_FN(EditorLayer::OnKeyPressed));
	}

bool EditorLayer::OnWindowClose(WindowCloseEvent& e){
		if (m_LauncherMode)
		{
			RequestLauncherExit();
			e.m_Handled = true;
			return true;
		}
		CloseAction();
		e.m_Handled = true;
		return true;
	}

void EditorLayer::NewScene(){
		RequestAction([this]() { DoNewScene(); });
	}

void EditorLayer::DoNewScene(){
		SetSceneState(SceneState::Edit);

		m_Document.New();
		m_CommandHistory.Clear();
		m_SelectedEntity = {};
		UpdateSceneContext(m_Document.GetScene());
		RebaselineExternalSceneWatch();
	}

void EditorLayer::OpenScene(){
		std::string path = FileDialogs::OpenFile("Level (*.wlevel)\0*.wlevel\0");
		if (path.empty())
			return;
		OpenScene(std::filesystem::path(path));
	}

void EditorLayer::OpenScene(const std::filesystem::path& path){
		if (path.empty() || m_SceneLoad.Active)
			return;
		const bool headless = (std::getenv("WLD_HEADLESS") != nullptr);
		if (headless)
			RequestAction([this, path]() { DoOpenScene(path); });
		else
			RequestAction([this, path]() { BeginAsyncOpenScene(path); });
	}

void EditorLayer::FocusCameraOnLoadedScene(bool wasPendingReopen){
		if (wasPendingReopen || !m_ActiveScene)
			return;
		const entt::registry& registry = static_cast<const Scene*>(m_ActiveScene.get())->GetRegistry();
		bool focused = false;
		for (auto [h, tc] : registry.view<TerrainComponent>().each())
		{
			glm::vec3 terrainPos { 0.0f };
			if (const auto* xf = registry.try_get<TransformComponent>(h))
				terrainPos = xf->Location;
			auto terrainData = TerrainRenderer::GetOrCreateTerrainData(tc.TerrainAsset, tc.CellSize, tc.HeightScale);
			const float widthWorld = terrainData && terrainData->GetWidth() > 1
				? static_cast<float>(terrainData->GetWidth() - 1) * tc.CellSize
				: static_cast<float>(std::max(16u, tc.ChunkResolution)) * tc.CellSize;
			const float heightWorld = terrainData && terrainData->GetHeight() > 1
				? static_cast<float>(terrainData->GetHeight() - 1) * tc.CellSize
				: widthWorld;
			const float extent = std::max(widthWorld, heightWorld);
			const glm::vec3 targetPos = terrainPos + glm::vec3(widthWorld * 0.5f, std::min(12.0f, extent * 0.15f), heightWorld * 0.5f);
			const float targetDist = std::clamp(extent * 0.72f, 18.0f, 180.0f);
			m_Viewport3D = true;
			m_EditorCamera3D.Set2DMode(false);
			m_EditorCamera3D.FocusOn(targetPos, targetDist);
			m_EditorCamera3D.SetYawPitch(180.0f, 26.0f);
			m_EditorCamera.SetFocalPoint(targetPos);
			m_EditorCamera.SetOrthographicSize(targetDist * 1.5f);
			focused = true;
			break;
		}

		if (!focused && FrameCloseCloth(*m_ActiveScene, m_EditorCamera3D))
		{
			m_Viewport3D = true;
			m_EditorCamera.SetFocalPoint(m_EditorCamera3D.GetTarget());
			m_EditorCamera.SetOrthographicSize(m_EditorCamera3D.GetDistance() * 1.5f);
			return;
		}
		if (!focused)
		{
			Entity primaryCam = m_ActiveScene->GetPrimaryCameraEntity();
			if (primaryCam.IsValid() && primaryCam.HasComponent<CameraComponent>())
			{
				const auto& camComp = primaryCam.GetComponent<CameraComponent>();
				if (camComp.Camera.m_ProjectionType == CameraSettings::ProjectionType::Perspective)
				{
					glm::vec3 camPos { 0.0f, 5.0f, 15.0f };
					glm::vec3 targetPos { 0.0f, 1.5f, 0.0f };
					if (primaryCam.HasComponent<TransformComponent>())
					{
						const auto& trans = primaryCam.GetComponent<TransformComponent>();
						camPos = trans.Location;
						const glm::vec3 fwd = trans.Rotation * glm::vec3(0.0f, 0.0f, -1.0f);
						targetPos = trans.Location + fwd * 25.0f;
					}
					const float targetDist = std::clamp(glm::distance(camPos, targetPos), 15.0f, 60.0f);
					m_Viewport3D = true;
					m_EditorCamera3D.Set2DMode(false);
					m_EditorCamera3D.FocusOn(targetPos, targetDist);
					m_EditorCamera3D.SetYawPitch(180.0f, 22.0f);
					m_EditorCamera.SetFocalPoint(targetPos);
					m_EditorCamera.SetOrthographicSize(targetDist * 1.5f);
				}
			}
		}
	}

void EditorLayer::BeginAsyncOpenScene(const std::filesystem::path& path){
		if (m_SceneLoad.Thread.joinable())
			m_SceneLoad.Thread.join();
		if (m_SceneLoad.MeshletFuture.valid())
			m_SceneLoad.MeshletFuture.wait();

		WLD_CORE_INFO("Opening scene (async): {0}", path.string());
		m_SceneLoad.Active = true;
		m_SceneLoad.IsSingleFile = (path.extension() != Level::LevelPackage::EntryExtension);
		m_SceneLoad.Phase = SceneLoadPhase::ReadingFiles;
		m_SceneLoad.Path = path;
		m_SceneLoad.Package = std::make_shared<Level::LevelPackage>();
		m_SceneLoad.InstState = Level::LevelPackage::InstantiateState {};
		m_SceneLoad.ReadFinished.store(false, std::memory_order_relaxed);
		m_SceneLoad.ReadOk = false;
		m_SceneLoad.ReadError.clear();
		m_SceneLoad.FilesDone.store(0, std::memory_order_relaxed);
		m_SceneLoad.FilesTotal.store(0, std::memory_order_relaxed);
		m_SceneLoad.WarmupMeshes.clear();
		m_SceneLoad.WarmupCursor = 0;
		m_SceneLoad.WarmupMaterials.clear();
		m_SceneLoad.MaterialCursor = 0;
		m_SceneLoad.SeenMaterials.clear();
		m_SceneLoad.SeenTextures.clear();
		m_SceneLoad.WarmupMeshlets.clear();
		m_SceneLoad.MeshletCursor = 0;
		m_SceneLoad.MeshletBuildRunning = false;
		m_SceneLoad.RendererWarmedUp = false;
		m_SceneLoad.InitialAssetTotal = 0;

		m_SceneLoadStatus = SceneLoadStatus {};
		m_SceneLoadStatus.Active = true;
		m_SceneLoadStatus.Phase = SceneLoadPhase::ReadingFiles;
		m_SceneLoadStatus.LevelName = path.stem().string();
		m_SceneLoadStatus.StageText = Wui::Tr("modal.loading_level.stage.reading", "Reading level files...");
		m_SceneLoadStatus.Progress = 0.02f;

		if (m_SceneLoad.IsSingleFile)
		{
			m_SceneLoad.ReadOk = true;
			m_SceneLoad.ReadFinished.store(true, std::memory_order_release);
			return;
		}

		std::shared_ptr<Level::LevelPackage> pkg = m_SceneLoad.Package;
		m_SceneLoad.Thread = std::thread([this, pkg, path]()
		{
			std::string err;
			const bool ok = pkg->LoadWithProgress(path, &m_SceneLoad.FilesDone, &m_SceneLoad.FilesTotal, &err);
			m_SceneLoad.ReadOk = ok;
			m_SceneLoad.ReadError = std::move(err);
			m_SceneLoad.ReadFinished.store(true, std::memory_order_release);
		});
	}

void EditorLayer::TickAsyncOpenScene(){
		if (!m_SceneLoad.Active)
			return;

		if (m_SceneLoad.Phase == SceneLoadPhase::ReadingFiles)
		{
			const size_t done = m_SceneLoad.FilesDone.load(std::memory_order_acquire);
			const size_t total = m_SceneLoad.FilesTotal.load(std::memory_order_acquire);
			const float frac = (total > 0) ? static_cast<float>(done) / static_cast<float>(total) : 0.25f;
			m_SceneLoadStatus.Progress = std::max(m_SceneLoadStatus.Progress, 0.02f + 0.23f * std::clamp(frac, 0.0f, 1.0f));
			m_SceneLoadStatus.DoneCount = done;
			m_SceneLoadStatus.TotalCount = total;

			if (!m_SceneLoad.ReadFinished.load(std::memory_order_acquire))
				return;

			if (m_SceneLoad.Thread.joinable())
				m_SceneLoad.Thread.join();

			if (!m_SceneLoad.ReadOk)
			{
				const std::string err = m_SceneLoad.ReadError.empty()
					? ("Failed to load level: " + m_SceneLoad.Path.string())
					: m_SceneLoad.ReadError;
				m_SceneLoad.Active = false;
				m_SceneLoadStatus = SceneLoadStatus {};
				ShowError(err);
				if (m_PendingSceneReopen.Pending)
				{
					m_PendingSceneReopen = SceneReopenSnapshot {};
					WLD_CORE_ERROR("[asset-hot-reload] scene auto reopen failed: {0} (the current document is kept)", err);
					RebaselineExternalSceneWatch();
				}
				return;
			}

			if (!m_SceneLoad.IsSingleFile)
			{
				if (!m_SceneLoad.Package->GetName().empty())
					m_SceneLoadStatus.LevelName = m_SceneLoad.Package->GetName();
				if (!m_SceneLoad.Package->BeginInstantiate(Application::Get().GetContext(), m_SceneLoad.InstState))
				{
					m_SceneLoad.Active = false;
					m_SceneLoadStatus = {};
					m_PendingSceneReopen = {};
					ShowError((Wui::GetLanguage().rfind("zh", 0) == 0 ? "关卡实例化失败，已保留当前关卡。 " :
						"Level instantiation failed. Current level kept. ") + m_SceneLoad.Path.u8string());
					return;
				}
			}
			m_SceneLoad.Phase = SceneLoadPhase::InstantiatingEntities;
			m_SceneLoadStatus.Phase = SceneLoadPhase::InstantiatingEntities;
			m_SceneLoadStatus.StageText = Wui::Tr("modal.loading_level.stage.instantiating", "Instantiating scene entities...");
			m_SceneLoadStatus.Progress = std::max(m_SceneLoadStatus.Progress, 0.25f);
			m_SceneLoadStatus.DoneCount = 0;
			m_SceneLoadStatus.TotalCount = m_SceneLoad.IsSingleFile ? 1u : m_SceneLoad.Package->GetEntityCount();
			return;
		}

		if (m_SceneLoad.Phase == SceneLoadPhase::InstantiatingEntities)
		{
			bool instDone = false;
			if (m_SceneLoad.IsSingleFile)
			{
				if (!m_Document.LoadFromFile(m_SceneLoad.Path))
				{
					const std::string err = m_Document.GetLastError();
					m_SceneLoad.Active = false;
					m_SceneLoadStatus = SceneLoadStatus {};
					m_PendingSceneReopen = {};
					ShowError(err);
					return;
				}
				instDone = true;
			}
			else
			{
				instDone = m_SceneLoad.Package->StepInstantiate(m_SceneLoad.InstState, 8u, 5.0);
				const size_t totalEnts = m_SceneLoad.Package->GetEntityCount();
				const size_t doneEnts = std::min(m_SceneLoad.InstState.EntityIndex, totalEnts);
				const float frac = (totalEnts > 0) ? static_cast<float>(doneEnts) / static_cast<float>(totalEnts) : 1.0f;
				m_SceneLoadStatus.Progress = std::max(m_SceneLoadStatus.Progress, 0.25f + 0.25f * std::clamp(frac, 0.0f, 1.0f));
				m_SceneLoadStatus.DoneCount = doneEnts;
				m_SceneLoadStatus.TotalCount = totalEnts;
				if (instDone && !m_Document.AdoptLoadedLevel(m_SceneLoad.Path, *m_SceneLoad.Package, m_SceneLoad.InstState.TargetScene))
				{
					m_SceneLoad.Active = false;
					m_SceneLoadStatus = {};
					m_PendingSceneReopen = {};
					ShowError(m_Document.GetLastError());
					return;
				}
			}

			if (!instDone)
				return;

			m_CommandHistory.Clear();
			m_SelectedEntity = {};
			SetSceneState(SceneState::Edit);
			UpdateSceneContext(m_Document.GetScene());
			if (m_Document.GetScene())
				m_Document.GetScene()->SetScenePath(m_SceneLoad.Path.string());

			ScenePrefetchResult prefetch;
			if (m_Document.GetScene())
			{
				prefetch = PrefetchSceneAssets(
					m_Document.GetScene()->GetContext(), *m_Document.GetScene());
				WLD_CORE_INFO("[load] scene '{0}': assets prefetched={1} already-known={2} ({3})",
					m_SceneLoad.Path.string(), prefetch.Requested, prefetch.AlreadyKnown, DescribeAssetLoads());
			}
			RebaselineExternalSceneWatch();
			const bool wasPendingReopen = m_PendingSceneReopen.Pending;
			RestoreSceneReopenSnapshot();
			FocusCameraOnLoadedScene(wasPendingReopen);

			m_SceneLoad.WarmupMeshes = std::move(prefetch.MeshPaths);
			m_SceneLoad.WarmupCursor = 0;
			m_SceneLoad.WarmupMaterials = std::move(prefetch.MaterialPaths);
			m_SceneLoad.MaterialCursor = 0;
			m_SceneLoad.SeenMaterials.clear();
			m_SceneLoad.SeenTextures.clear();
			for (const PathId mp : m_SceneLoad.WarmupMaterials)
				m_SceneLoad.SeenMaterials.insert(mp.Value);
			m_SceneLoad.WarmupMeshlets = std::move(prefetch.Meshlets);
			m_SceneLoad.MeshletCursor = 0;
			m_SceneLoad.MeshletBuildRunning = false;
			m_SceneLoad.RendererWarmedUp = false;
			const size_t pendingMesh = PendingAssetLoads();
			const size_t pendingTex = TextureLibrary::Get().PendingCount();
			m_SceneLoad.InitialAssetTotal = std::max<size_t>(
				1u, pendingMesh + pendingTex + m_SceneLoad.WarmupMeshes.size() + m_SceneLoad.WarmupMaterials.size() + m_SceneLoad.WarmupMeshlets.size());

			m_SceneLoad.Phase = SceneLoadPhase::PrefetchingAssets;
			m_SceneLoadStatus.Phase = SceneLoadPhase::PrefetchingAssets;
			m_SceneLoadStatus.StageText = Wui::Tr("modal.loading_level.stage.prefetching", "Preloading meshes, LODs & textures...");
			m_SceneLoadStatus.Progress = std::max(m_SceneLoadStatus.Progress, 0.50f);
			return;
		}

		if (m_SceneLoad.Phase == SceneLoadPhase::PrefetchingAssets)
		{
			size_t loaderPending = 0;
			size_t loaderReady = 0;
			if (m_ActiveScene)
			{
				if (AsyncLoader* loader = m_ActiveScene->GetContext().Resources().TryGet<AsyncLoader>())
				{
					loader->PumpCompletions(nullptr, 6u);
					loaderPending = loader->PendingCount();
					loaderReady = loader->ReadyCount();
				}
			}
			TextureLibrary::Get().PumpCompletions(8u);
			const size_t texPending = TextureLibrary::Get().PendingCount();

			if (!m_SceneLoad.RendererWarmedUp && m_SceneRenderer)
			{
				m_SceneRenderer->WarmupSceneResources();
				m_SceneLoad.RendererWarmedUp = true;
			}

			const auto warmupStart = std::chrono::steady_clock::now();
			while (m_SceneLoad.MaterialCursor < m_SceneLoad.WarmupMaterials.size())
			{
				const PathId matPath = m_SceneLoad.WarmupMaterials[m_SceneLoad.MaterialCursor++];
				if (Ref<Material> mat = MaterialLibrary::Get().Load(matPath))
					MaterialLibrary::Get().EnsureCookedSurfacePipeline(*mat);
				const double elapsedMs = std::chrono::duration<double, std::milli>(
					std::chrono::steady_clock::now() - warmupStart).count();
				if (elapsedMs >= 5.0)
					break;
			}

			while (m_SceneLoad.WarmupCursor < m_SceneLoad.WarmupMeshes.size())
			{
				const PathId meshPath = m_SceneLoad.WarmupMeshes[m_SceneLoad.WarmupCursor];
				if (Ref<Mesh> cached = Mesh::FindCachedWModel(meshPath))
				{
					Renderer3D::WarmupMeshBuffers(cached);
					for (const std::string& slotMat : cached->GetMaterialSlots())
					{
						if (slotMat.empty()) continue;
						const PathId slotPid = StringPool::Get().InternPath(slotMat);
						if (!slotPid.IsValid() || !m_SceneLoad.SeenMaterials.insert(slotPid.Value).second)
							continue;
						m_SceneLoad.WarmupMaterials.push_back(slotPid);
						if (Ref<Material> mat = MaterialLibrary::Get().Load(slotPid))
						{
							const MaterialDesc& desc = mat->GetDesc();
							const auto reqSlotTex = [&](const std::string& texPath, bool srgb)
							{
								if (texPath.empty() || !m_SceneLoad.SeenTextures.insert(texPath + (srgb ? ":1" : ":0")).second)
									return;
								TextureLibrary::Get().RequestAsync(texPath, srgb);
							};
							reqSlotTex(desc.AlbedoTexture, true);
							reqSlotTex(desc.NormalTexture, false);
							reqSlotTex(desc.MetallicRoughnessTexture, false);
							reqSlotTex(desc.OcclusionTexture, false);
							reqSlotTex(desc.EmissiveTexture, true);
							reqSlotTex(desc.HeightTexture, false);
							reqSlotTex(desc.WrinkleNormalTexture, false);
							for (const MaterialParamDecl& decl : mat->Params())
							{
								if (IsTextureParamType(decl.Type))
									reqSlotTex(mat->ResolvedParamValue(decl.Name), true);
							}
						}
					}
					++m_SceneLoad.WarmupCursor;
				}
				else if (Mesh::IsWModelMissing(meshPath))
				{
					++m_SceneLoad.WarmupCursor;
				}
				else
				{
					if (loaderPending == 0 && loaderReady == 0)
					{
						++m_SceneLoad.WarmupCursor;
					}
					else
					{
						break;
					}
				}
				const double elapsedMs = std::chrono::duration<double, std::milli>(
					std::chrono::steady_clock::now() - warmupStart).count();
				if (elapsedMs >= 5.0)
					break;
			}

			if (m_SceneLoad.MeshletBuildRunning && m_SceneLoad.MeshletFuture.valid()
				&& m_SceneLoad.MeshletFuture.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready)
			{
				m_SceneLoad.MeshletFuture.get();
				m_SceneLoad.MeshletBuildRunning = false;
				if (m_SceneLoad.MeshletCursor < m_SceneLoad.WarmupMeshlets.size())
				{
					const SceneMeshletPrefetchTarget& tgt = m_SceneLoad.WarmupMeshlets[m_SceneLoad.MeshletCursor];
					if (m_SceneRenderer)
					{
						if (Ref<Mesh> cached = Mesh::FindCachedWModel(tgt.MeshPath))
						{
							const std::string& mp = StringPool::Get().PathOf(tgt.MeshPath);
							const std::string key = (tgt.MeshIndex > 0u)
								? ("wmodel:" + mp + ":" + std::to_string(tgt.MeshIndex))
								: ("wmodel:" + mp);
							m_SceneRenderer->WarmupMeshletCache(cached, key, tgt.MeshIndex, tgt.MaxV, tgt.MaxT);
						}
					}
					++m_SceneLoad.MeshletCursor;
				}
			}
			if (!m_SceneLoad.MeshletBuildRunning && m_SceneLoad.MeshletCursor < m_SceneLoad.WarmupMeshlets.size())
			{
				const SceneMeshletPrefetchTarget& tgt = m_SceneLoad.WarmupMeshlets[m_SceneLoad.MeshletCursor];
				if (Ref<Mesh> cached = Mesh::FindCachedWModel(tgt.MeshPath))
				{
					const std::string& mp = StringPool::Get().PathOf(tgt.MeshPath);
					const std::string key = (tgt.MeshIndex > 0u)
						? ("wmodel:" + mp + ":" + std::to_string(tgt.MeshIndex))
						: ("wmodel:" + mp);
					if (MeshletBuilder::FindCachedGpuMeshlets(key, tgt.MaxV, tgt.MaxT))
					{
						if (m_SceneRenderer)
							m_SceneRenderer->WarmupMeshletCache(cached, key, tgt.MeshIndex, tgt.MaxV, tgt.MaxT);
						++m_SceneLoad.MeshletCursor;
					}
					else
					{
						const uint32_t meshIdx = tgt.MeshIndex;
						const uint32_t maxV = tgt.MaxV;
						const uint32_t maxT = tgt.MaxT;
						m_SceneLoad.MeshletBuildRunning = true;
						m_SceneLoad.MeshletFuture = std::async(std::launch::async,
							[cached, key, meshIdx, maxV, maxT]()
							{
								const MeshDesc& srcDesc = cached->GetDesc();
								const uint32_t stride = srcDesc.Layout.GetStride(0);
								const uint32_t vCount = cached->GetVertexCount();
								if (stride < sizeof(glm::vec3) || srcDesc.VertexData.size() < static_cast<size_t>(vCount) * stride)
									return;
								std::vector<glm::vec3> verts(vCount);
								for (uint32_t vi = 0; vi < vCount; ++vi)
									std::memcpy(&verts[vi], srcDesc.VertexData.data() + static_cast<size_t>(vi) * stride, sizeof(glm::vec3));
								std::vector<uint32_t> idxs;
								if (cached->HasSubmeshes() && !cached->GetMeshes().empty())
								{
									const uint32_t mIdx = (meshIdx > 0u && static_cast<size_t>(meshIdx) < cached->GetMeshes().size()) ? meshIdx : 0u;
									const MeshRange& range = cached->GetMeshes()[mIdx];
									for (uint32_t off = 0; off < range.SubmeshCount; ++off)
									{
										const uint32_t smIdx = range.FirstSubmesh + off;
										if (smIdx >= cached->GetSubmeshes().size()) break;
										const MeshSubmesh& sm = cached->GetSubmeshes()[smIdx];
										for (uint32_t k = 0; k < sm.IndexCount && (sm.IndexOffset + k) < srcDesc.Indices.size(); ++k)
											idxs.push_back(srcDesc.Indices[sm.IndexOffset + k]);
									}
								}
								if (idxs.empty())
									idxs = srcDesc.Indices;
								if (!verts.empty() && idxs.size() >= 3u)
									MeshletBuilder::GetOrBuildCachedGpuMeshlets(key, verts, idxs, maxV, maxT);
							});
					}
				}
				else if (Mesh::IsWModelMissing(tgt.MeshPath) || (loaderPending == 0 && loaderReady == 0))
				{
					++m_SceneLoad.MeshletCursor;
				}
			}

			const size_t warmupRemain = ((m_SceneLoad.WarmupMeshes.size() > m_SceneLoad.WarmupCursor)
				? (m_SceneLoad.WarmupMeshes.size() - m_SceneLoad.WarmupCursor) : 0u)
				+ ((m_SceneLoad.WarmupMaterials.size() > m_SceneLoad.MaterialCursor)
				? (m_SceneLoad.WarmupMaterials.size() - m_SceneLoad.MaterialCursor) : 0u)
				+ ((m_SceneLoad.WarmupMeshlets.size() > m_SceneLoad.MeshletCursor)
				? (m_SceneLoad.WarmupMeshlets.size() - m_SceneLoad.MeshletCursor) : 0u);
			const size_t remaining = loaderPending + loaderReady + texPending + warmupRemain;
			const size_t total = std::max(m_SceneLoad.InitialAssetTotal, remaining);
			const size_t done = (total > remaining) ? (total - remaining) : 0u;
			const float frac = (total > 0) ? static_cast<float>(done) / static_cast<float>(total) : 1.0f;

			m_SceneLoadStatus.Progress = std::max(m_SceneLoadStatus.Progress, 0.50f + 0.50f * std::clamp(frac, 0.0f, 1.0f));
			m_SceneLoadStatus.DoneCount = done;
			m_SceneLoadStatus.TotalCount = total;

			if (remaining == 0)
			{
				m_SceneLoadStatus.Progress = 1.0f;
				m_HasValidSceneImage = false;
				m_SceneLoad.Active = false;
				m_SceneLoad.Package.reset();
				m_SceneLoad.WarmupMeshes.clear();
				m_SceneLoad.WarmupMaterials.clear();
				m_SceneLoad.WarmupMeshlets.clear();
				m_SceneLoadStatus.Active = false;
			}
		}
	}

void EditorLayer::DoOpenScene(const std::filesystem::path& path){
		WLD_CORE_INFO("Opening scene: {0}", path.string());
		if (!m_Document.LoadFromFile(path))
		{
			ShowError(m_Document.GetLastError());
			if (m_PendingSceneReopen.Pending)
			{
				m_PendingSceneReopen = SceneReopenSnapshot {};
				WLD_CORE_ERROR("[asset-hot-reload] scene auto reopen failed: {0} (the current document is kept)",
					m_Document.GetLastError());
				RebaselineExternalSceneWatch();
			}
			return;
		}
		m_CommandHistory.Clear();
		m_SelectedEntity = {};
		SetSceneState(SceneState::Edit);
		UpdateSceneContext(m_Document.GetScene());
		if (m_Document.GetScene())
			m_Document.GetScene()->SetScenePath(path.string());
		{
			const ScenePrefetchResult prefetch = PrefetchSceneAssets(
				m_Document.GetScene()->GetContext(), *m_Document.GetScene());
			WLD_CORE_INFO("[load] scene '{0}': assets prefetched={1} already-known={2} ({3})",
				path.string(), prefetch.Requested, prefetch.AlreadyKnown, DescribeAssetLoads());
		}
		RebaselineExternalSceneWatch();
		const bool wasPendingReopen = m_PendingSceneReopen.Pending;
		RestoreSceneReopenSnapshot();
		FocusCameraOnLoadedScene(wasPendingReopen);
	}

std::size_t EditorLayer::PendingAssetLoads() const{
	if (!m_ActiveScene)
		return 0;
	const AsyncLoader* loader = m_ActiveScene->GetContext().Resources().TryGet<AsyncLoader>();
	return loader ? loader->PendingCount() : 0;
}

std::string EditorLayer::DescribeAssetLoads() const{
	if (!m_ActiveScene)
		return {};
	const AsyncLoader* loader = m_ActiveScene->GetContext().Resources().TryGet<AsyncLoader>();
	return loader ? loader->Describe() : std::string();
}

bool EditorLayer::SaveScene(){
		const auto key = EditorShell::SceneEditKey(m_Document.GetScene().get());
		if (key && ConfirmPendingFields(key, true, {})) return false;
		if (TrySave())
			return true;
		if (!m_Document.GetLastError().empty())
			ShowError(m_Document.GetLastError());
		return false;
	}

}
