#include "EditorLayer_Internal.h"
#include "WUI/Panels/PhysicsPainterPanel.h"

namespace World
{

using namespace EditorLayerDetail;

namespace EditorLayerDetail
{

LayerTiming& LayerTimingState(){
			static LayerTiming timing = [] {
				LayerTiming out;
				const char* env = std::getenv("WLD_FRAME_TIMING");
				out.Enabled = env && env[0] != '\0' && env[0] != '0';
				return out;
			}();
			return timing;
		}


double LayerTimingNowMs(){
			return std::chrono::duration<double, std::milli>(
				std::chrono::steady_clock::now().time_since_epoch()).count();
		}


void LayerTimingFlush(){
			LayerTiming& timing = LayerTimingState();
			if (!timing.Enabled || ++timing.Frames < 120)
				return;
			const double frames = static_cast<double>(timing.Frames);
			WLD_CORE_INFO("[layer-timing] update={0:.2f} (sceneTick={5:.2f} sceneRender={6:.2f}) "
				"uiFrame={1:.2f} (begin={2:.2f} shell={3:.2f} wuiRender={4:.2f}) ms/frame, n={7}",
				timing.Update / frames, timing.UiFrame / frames, timing.Begin / frames,
				timing.Shell / frames, timing.WuiRender / frames,
				timing.SceneTick / frames, timing.SceneRender / frames, timing.Frames);
			timing.Update = timing.SceneTick = timing.SceneRender = timing.UiFrame = timing.Begin = timing.Shell = timing.WuiRender = 0.0;
			timing.Frames = 0;
		}


bool IsModelPreviewPanelOpen(const EditorShell& shell, const std::string& assetLogical){
			return shell.IsModelPreviewPanelOpen(assetLogical);
		}


bool AssetHotReloadEnabled(){
			if (const char* switchValue = std::getenv("WLD_ASSET_HOTRELOAD"))
				return std::string(switchValue) != "0";
			return Editor::EditorPreferences::Get().Data().AssetHotReload;
		}


		//
		//
bool LoadGameModuleForEditor(WorldContext& context, std::string* error){
			std::string projectNote;
			{
				std::string buildType(WLD_BUILD_TYPE);
				while (!buildType.empty() && (buildType.back() == '/' || buildType.back() == '\\'))
					buildType.pop_back();
				const std::filesystem::path projectRoot = World::Paths::ProjectDir();
				if (!projectRoot.empty() && !buildType.empty())
				{
					const std::filesystem::path projectGameDll = projectRoot / "build" / ("x64-" + buildType)
						/ "bin" / buildType / "Game" / buildType / "Game.dll";
					std::error_code existsError;
					if (std::filesystem::is_regular_file(projectGameDll, existsError))
					{
						std::string projectError;
						if (context.Modules().Load(projectGameDll, context, &projectError) == Modules::ModuleManager::Status::Ok)
						{
							WLD_CORE_INFO("[game-module] loaded the project build: {0}", projectGameDll.string());
							return true;
						}
						WLD_CORE_WARN("[game-module] project build rejected: {0} ({1})",
							projectGameDll.string(), projectError);
						projectNote = "project build " + projectGameDll.string() + ": " + projectError + "; ";
					}
					else
					{
						WLD_CORE_INFO("[game-module] no project build at {0}; falling back to the engine build",
							projectGameDll.string());
					}
				}
			}

			std::string primaryError;
			if (Modules::GameModuleHost::LoadDefault(context, &primaryError))
				return true;

			const std::filesystem::path repoRoot = std::filesystem::path(WLD_REPO_ROOT);
			const std::filesystem::path anchored =
				repoRoot / WLD_OUTPUT_DIR / "bin" / WLD_BUILD_TYPE / "Game" / WLD_BUILD_TYPE / "Game.dll";
			std::string anchoredError;
			if (context.Modules().Load(anchored, context, &anchoredError) == Modules::ModuleManager::Status::Ok)
			{
				WLD_CORE_INFO("[game-module] loaded through the workspace-anchored path: {0}", anchored.string());
				return true;
			}

			if (error)
				*error = projectNote + primaryError + "; fallback " + anchored.string() + ": " + anchoredError;
			return false;
		}


bool PanTraceEnabled(){
			static const bool enabled = std::getenv("WLD_PAN_TRACE") != nullptr;
			return enabled;
		}


std::string JsonEscape(const std::string& text){
			std::string escaped;
			escaped.reserve(text.size() + 8);
			for (char c : text)
			{
				switch (c)
				{
					case '"': escaped += "\\\""; break;
					case '\\': escaped += "\\\\"; break;
					case '\n': escaped += "\\n"; break;
					case '\r': escaped += "\\r"; break;
					case '\t': escaped += "\\t"; break;
					default: escaped += c; break;
				}
			}
			return escaped;
		}

}

LauncherBootScope::LauncherBootScope(){
		World::Paths::SetProjectDirOverride(std::filesystem::path(WLD_LOCAL_DIR) / "launcher-stub");

		std::error_code ec;
		m_PreviousWorkingDirectory = std::filesystem::current_path(ec);
		if (ec || m_PreviousWorkingDirectory.empty())
		{
			m_PreviousWorkingDirectory.clear();
			return;
		}
		wchar_t exeBuffer[MAX_PATH] = {};
		const DWORD length = GetModuleFileNameW(nullptr, exeBuffer, MAX_PATH);
		if (length == 0 || length >= MAX_PATH)
		{
			m_PreviousWorkingDirectory.clear();
			return;
		}
		std::error_code changeError;
		std::filesystem::current_path(std::filesystem::path(exeBuffer).parent_path(), changeError);
		if (changeError)
			m_PreviousWorkingDirectory.clear();
	}


LauncherBootScope::~LauncherBootScope(){
		if (m_PreviousWorkingDirectory.empty())
			return;
		std::error_code ignored;
		std::filesystem::current_path(m_PreviousWorkingDirectory, ignored);
	}


EditorLayer::EditorLayer(bool projectExplicit, bool launcherMode) : Layer("EditorLayer"), m_Document(Application::Get().GetContext()), m_Shell(*this, launcherMode){
		m_ProjectExplicit = projectExplicit;
		m_LauncherMode = launcherMode;
		m_Commands.Register({ Wui::HashId("cmd.new"), "New", KeyCodes::N, true, false, [this] { m_CommandHistory.Clear(); NewScene(); } });
		m_Commands.Register({ Wui::HashId("cmd.open"), "Open", KeyCodes::O, true, false, [this] { m_CommandHistory.Clear(); OpenScene(); } });
		m_Commands.Register({ Wui::HashId("cmd.save"), "Save", KeyCodes::S, true, false, [this] { SaveScene(); } });
		m_Commands.Register({ Wui::HashId("cmd.undo"), "Undo", KeyCodes::Z, true, false, [this] {
			if (m_CommandHistory.CanUndo())
			{
				std::string name(m_CommandHistory.GetUndoName());
				if (m_CommandHistory.Undo())
				{
					MarkDocumentDirty();
					WLD_CORE_INFO("Undo: {0}", name);
				}
			}
		} });
		m_Commands.Register({ Wui::HashId("cmd.redo"), "Redo", KeyCodes::Y, true, false, [this] {
			if (m_CommandHistory.CanRedo())
			{
				std::string name(m_CommandHistory.GetRedoName());
				if (m_CommandHistory.Redo())
				{
					MarkDocumentDirty();
					WLD_CORE_INFO("Redo: {0}", name);
				}
			}
		} });
		m_Commands.Register({ Wui::HashId("cmd.duplicate"), "Duplicate", KeyCodes::D, true, false, [this] { DuplicateSelectedEntity(); } });
		m_Commands.Register({ Wui::HashId("cmd.gizmo_none"), "Gizmo None", KeyCodes::Q, false, false, [this] { SetGizmoOperation(Wui::GizmoOperation::None); } });
		m_Commands.Register({ Wui::HashId("cmd.gizmo_move"), "Gizmo Move", KeyCodes::W, false, false, [this] { SetGizmoOperation(Wui::GizmoOperation::Translate); } });
		m_Commands.Register({ Wui::HashId("cmd.gizmo_rotate"), "Gizmo Rotate", KeyCodes::E, false, false, [this] { SetGizmoOperation(Wui::GizmoOperation::Rotate); } });
		m_Commands.Register({ Wui::HashId("cmd.gizmo_scale"), "Gizmo Scale", KeyCodes::R, false, false, [this] { SetGizmoOperation(Wui::GizmoOperation::Scale); } });
		m_Commands.Register({ Wui::HashId("cmd.gizmo_rect"), "Gizmo Rect", KeyCodes::T, false, false, [this] { SetGizmoOperation(Wui::GizmoOperation::Rect); } });
		m_Commands.Register({ Wui::HashId("cmd.mode_select"), "Mode Select (Shift+1)", KeyCodes::D1, false, true, [this] { SetEditorToolMode(EditorToolMode::Select); } });
		m_Commands.Register({ Wui::HashId("cmd.mode_landscape"), "Mode Landscape (Shift+2)", KeyCodes::D2, false, true, [this] { SetEditorToolMode(EditorToolMode::Landscape); } });
		m_Commands.Register({ Wui::HashId("cmd.mode_foliage"), "Mode Foliage (Shift+3)", KeyCodes::D3, false, true, [this] { SetEditorToolMode(EditorToolMode::Foliage); } });
		m_Commands.Register({ Wui::HashId("cmd.mode_painter"), "Mode Physics Painter (Shift+4)", KeyCodes::D4, false, true, [this] { SetEditorToolMode(EditorToolMode::PhysicsPainter); } });
		m_Commands.Register({ Wui::HashId("cmd.toggle_2d_mode"), "Toggle 2D Mode", KeyCodes::D8, false, true, [this] { Set2DMode(!Is2DMode()); } });
		m_Commands.Register({ Wui::HashId("cmd.focus"), "Focus", KeyCodes::F, false, false, [this] { FocusOnSelectedEntity(); } });
		m_Commands.Register({ Wui::HashId("cmd.view_top"), "View Top", KeyCodes::D7, true, false, [this] { SetViewportViewpoint(World::ViewportViewpoint::Top); } });
		m_Commands.Register({ Wui::HashId("cmd.view_front"), "View Front", KeyCodes::D1, true, false, [this] { SetViewportViewpoint(World::ViewportViewpoint::Front); } });
		m_Commands.Register({ Wui::HashId("cmd.view_right"), "View Right", KeyCodes::D3, true, false, [this] { SetViewportViewpoint(World::ViewportViewpoint::Right); } });
		m_Commands.Register({ Wui::HashId("cmd.toggle_projection"), "Toggle Projection", KeyCodes::D5, true, false, [this] { ToggleViewportCamera3D(); } });
		m_Commands.Register({ Wui::HashId("cmd.play"), "Play", KeyCodes::F5, false, false, [this] { TogglePlay(); } });
		m_Commands.Register({ Wui::HashId("cmd.simulate"), "Simulate", KeyCodes::F6, false, false, [this] { ToggleSimulate(); } });
		m_Commands.Register({ Wui::HashId("cmd.pause"), "Pause", KeyCodes::F7, false, false, [this] { TogglePause(); } });
		m_HotReloadHost.SetModelSkipProbe([this](const std::string& assetLogical)
		{
			return IsModelPreviewPanelOpen(m_Shell, assetLogical);
		});
		m_SceneWatch.SetMetadataFastPath(true);
		m_PrefabWatch.SetMetadataFastPath(true);
	}


EditorLayer::~EditorLayer()
{
	if (m_SceneLoad.Thread.joinable())
		m_SceneLoad.Thread.join();
	if (m_SceneLoad.MeshletFuture.valid())
		m_SceneLoad.MeshletFuture.wait();
}


void EditorLayer::LoadDisabledPluginList(){
		m_DisabledPlugins.clear();
		m_PluginDisabledListPath = std::filesystem::path(WLD_LOCAL_DIR) / "plugins.json";
		std::error_code error;
		if (!std::filesystem::is_regular_file(m_PluginDisabledListPath, error))
			return;
		std::ifstream stream(m_PluginDisabledListPath, std::ios::binary);
		if (!stream)
			return;
		const std::string text((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
		std::string parseError;
		const auto parsed = Wui::JsonValue::Parse(text, &parseError);
		if (!parsed)
		{
			WLD_CORE_WARN("[plugin] local/plugins.json parse failed ({0}); treating the list as empty",
				parseError);
			return;
		}
		if (const Wui::JsonValue* disabled = parsed->Find("disabled"))
			for (const Wui::JsonValue& item : disabled->Array)
			{
				const std::string id = item.AsString("");
				if (!id.empty())
					m_DisabledPlugins.insert(id);
			}
		WLD_CORE_INFO("[plugin] local disabled list: {0} plugin(s) [local/plugins.json]",
			m_DisabledPlugins.size());
	}


bool EditorLayer::SaveDisabledPluginList(std::string* error) const{
		try
		{
			Wui::JsonValue root;
			root.type = Wui::JsonValue::Type::Object;
			root.Object.push_back({ "version", Wui::JsonValue::MakeNumber(1) });
			Wui::JsonValue disabled;
			disabled.type = Wui::JsonValue::Type::Array;
			for (const std::string& id : m_DisabledPlugins)
				disabled.Array.push_back(Wui::JsonValue::MakeString(id));
			root.Object.push_back({ "disabled", std::move(disabled) });
			const std::filesystem::path directory = m_PluginDisabledListPath.parent_path();
			std::error_code directoryError;
			if (!directory.empty())
				std::filesystem::create_directories(directory, directoryError);
			std::ofstream stream(m_PluginDisabledListPath, std::ios::binary | std::ios::trunc);
			if (!stream)
			{
				if (error)
					*error = "cannot write " + m_PluginDisabledListPath.generic_string();
				return false;
			}
			stream << root.Dump();
			return true;
		}
		catch (const std::exception& exception)
		{
			if (error)
				*error = exception.what();
			return false;
		}
	}


void EditorLayer::InitPlugins(){
		m_PluginManager = std::make_unique<Plugins::PluginManager>();
		m_PluginManager->SetEditorHost(m_Shell.GetPluginEditorHost());
		LoadDisabledPluginList();
		m_DisabledPluginsAtLoad = m_DisabledPlugins;
		m_PluginLoadErrors.clear();

		const std::filesystem::path engineRoot = std::filesystem::path(WLD_REPO_ROOT) / "plugins";
		const std::filesystem::path projectRoot = World::Paths::ProjectDir() / "plugins";
		// <repo>/<WLD_OUTPUT_DIR>bin/<WLD_BUILD_TYPE>plugins/<WLD_BUILD_TYPE>
		const std::filesystem::path devEnginePluginBinRoot = std::filesystem::path(WLD_REPO_ROOT)
			/ WLD_OUTPUT_DIR / "bin" / WLD_BUILD_TYPE / "plugins" / WLD_BUILD_TYPE;
		std::string buildConfiguration = WLD_BUILD_TYPE;
		while (!buildConfiguration.empty()
			&& (buildConfiguration.back() == '/' || buildConfiguration.back() == '\\'))
			buildConfiguration.pop_back();
		const std::filesystem::path devProjectPluginBinRoot = World::Paths::ProjectDir()
			/ "build" / ("x64-" + buildConfiguration) / "bin" / buildConfiguration
			/ "plugins" / buildConfiguration;
		std::string discoverError;
		if (!m_PluginManager->Discover(engineRoot, projectRoot,
				{ devEnginePluginBinRoot, devProjectPluginBinRoot }))
			WLD_CORE_ERROR("[plugin] discover failed: {0}", discoverError);

		Asset::PluginPackageSettings pluginSettings;
		bool hasPluginAllowlist = false;
		{
			std::filesystem::path manifestPath;
			if (Asset::ProjectManifest::Locate(std::filesystem::current_path(), &manifestPath))
			{
				Asset::ProjectManifest manifest;
				std::string manifestError;
				if (Asset::ProjectManifest::Load(manifestPath, &manifest, &manifestError))
				{
					pluginSettings = manifest.Plugins;
					hasPluginAllowlist = !pluginSettings.Enabled.empty();
				}
				else
				{
					WLD_CORE_WARN("[plugin] failed to load project manifest '{0}': {1}",
						manifestPath.string(), manifestError);
				}
			}
		}

		const std::set<std::string> enabledSet(pluginSettings.Enabled.begin(), pluginSettings.Enabled.end());
		const std::set<std::string> tolerateMissingSet(
			pluginSettings.TolerateMissing.begin(), pluginSettings.TolerateMissing.end());
		if (hasPluginAllowlist)
		{
			for (const std::string& id : pluginSettings.Enabled)
			{
				if (m_PluginManager->Find(id) != nullptr)
					continue;
				if (tolerateMissingSet.count(id) > 0)
				{
					WLD_CORE_WARN("[plugin] enabled plugin '{0}' is missing (tolerated by plugins.tolerate_missing)", id);
				}
				else
				{
					const std::string reason = "enabled in project.we.yaml (plugins.enabled) but not discovered";
					m_PluginLoadErrors.emplace(id, reason);
					WLD_CORE_ERROR("[plugin] missing required plugin id={0}: {1}", id, reason);
				}
			}
		}

		WorldContext& context = Application::Get().GetContext();
		std::set<std::string> pending;
		for (const Plugins::PluginEntry& entry : m_PluginManager->Entries())
		{
			if (entry.State == Plugins::PluginState::Rejected)
				continue;
			if (m_DisabledPlugins.count(entry.Manifest.Id) > 0)
				continue;
			// Optional storefront SDKs are never an implicit dependency of an offline project.
			const bool requiresSelection = std::any_of(entry.Manifest.Provides.begin(), entry.Manifest.Provides.end(),
				[](const std::string& capability) { return capability == "online.steam" || capability == "online.eos"; });
			if (entry.Manifest.Scope == Plugins::PluginScope::Engine && (hasPluginAllowlist || requiresSelection) &&
				enabledSet.count(entry.Manifest.Id) == 0)
			{
				WLD_CORE_INFO("[plugin] skipping engine plugin id={0} (not in plugins.enabled)",
					entry.Manifest.Id);
				continue;
			}
			pending.insert(entry.Manifest.Id);
		}
		bool progress = true;
		while (progress && !pending.empty())
		{
			progress = false;
			for (auto iterator = pending.begin(); iterator != pending.end();)
			{
				std::string loadError;
				const Plugins::PluginManager::Status status =
					m_PluginManager->Load(*iterator, context, &loadError);
				if (status == Plugins::PluginManager::Status::Ok)
				{
					iterator = pending.erase(iterator);
					progress = true;
				}
				else if (status == Plugins::PluginManager::Status::DependencyNotLoaded)
				{
					++iterator;
				}
				else
				{
					const std::string reason = loadError.empty()
						? Plugins::PluginManager::StatusName(status) : loadError;
					m_PluginLoadErrors.emplace(*iterator, reason);
					WLD_CORE_ERROR("[plugin] load failed id={0}: {1}", *iterator, reason);
					iterator = pending.erase(iterator);
					progress = true;
				}
			}
		}
		for (const std::string& id : pending)
		{
			m_PluginLoadErrors.emplace(id, "dependency is not loaded (or dependency cycle)");
			WLD_CORE_ERROR("[plugin] load failed id={0}: dependency is not loaded", id);
		}

		size_t rejected = 0;
		for (const Plugins::PluginEntry& entry : m_PluginManager->Entries())
			if (entry.State == Plugins::PluginState::Rejected)
				++rejected;
		WLD_CORE_INFO("[plugin] summary: discovered={0} loaded={1} rejected={2} disabled={3} "
			"(engine-root={4}, project-root={5})", m_PluginManager->Count(),
			m_PluginManager->LoadedCount(), rejected, m_DisabledPlugins.size(),
			engineRoot.generic_string(), projectRoot.generic_string());
		m_Shell.EnsurePluginPanelsFromRegistry();
	}


void EditorLayer::ShutdownPlugins(){
		if (!m_PluginManager)
			return;
		m_Shell.ClosePluginPanelsNotInRegistry();
		m_PluginManager->UnloadAll(Application::Get().GetContext());
		m_PluginManager->SetEditorHost(nullptr);
		m_PluginManager.reset();
		m_PluginLoadErrors.clear();
	}


bool EditorLayer::IsPluginDisabled(const std::string& id) const{
		return m_DisabledPlugins.count(id) > 0;
	}


bool EditorLayer::PluginRestartPending(const std::string& id) const{
		return IsPluginDisabled(id) != (m_DisabledPluginsAtLoad.count(id) > 0);
	}


std::string EditorLayer::PluginLoadError(const std::string& id) const{
		const auto found = m_PluginLoadErrors.find(id);
		return found == m_PluginLoadErrors.end() ? std::string() : found->second;
	}


bool EditorLayer::SetPluginEnabled(const std::string& id, bool enabled, std::string* message){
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
			return fail(Wui::TrFormat("panel.plugins.notice.not_found", "No plugin with id '{id}'.",
				{ { "id", id } }));
		if (entry->Manifest.Scope != Plugins::PluginScope::Engine)
		{
			return fail(Wui::Tr("panel.plugins.notice.project_plugin_toggle",
				"Project plugins are loaded with the project — enable/disable them in the project manifest."));
		}
		const bool changed = enabled ? (m_DisabledPlugins.erase(id) > 0)
			: (m_DisabledPlugins.insert(id).second);
		if (changed)
		{
			std::string saveError;
			if (!SaveDisabledPluginList(&saveError))
				return fail(Wui::TrFormat("panel.plugins.notice.save_failed",
					"Could not write local/plugins.json: {reason}", { { "reason", saveError } }));
			WLD_CORE_INFO("[plugin] set_enabled id={0} enabled={1} (local/plugins.json; takes effect "
				"on the next editor start)", id, enabled ? 1 : 0);
		}
		if (message)
			*message = Wui::Tr("panel.plugins.notice.restart_required",
				"Saved to local/plugins.json — restart the editor to apply.");
		return true;
	}

void EditorLayer::SetEditorToolMode(EditorToolMode mode)
{
	if (m_SceneState != SceneState::Edit)
		return;
	m_EditorToolMode = mode;
	if (mode == EditorToolMode::Landscape)
	{
		PhysicsPainterPanel::SetActive(false);
		if (m_EditorCamera3D.Is2DMode())
		{
			m_EditorCamera3D.Set2DMode(false);
			m_EditorCamera.SetOrthographic(false);
		}
		m_Viewport3D = true;
		m_Shell.AiActivatePanel("terrain_editor", nullptr);
		if (m_ActiveScene)
		{
			auto terrainView = static_cast<const Scene*>(m_ActiveScene.get())->GetRegistry().view<TerrainComponent>();
			if (!terrainView.empty())
			{
				m_SelectedEntity = Entity(m_ActiveScene.get(), *terrainView.begin());
				FocusOnSelectedEntity();
			}
		}
	}
	else if (mode == EditorToolMode::Foliage)
	{
		PhysicsPainterPanel::SetActive(false);
		if (m_EditorCamera3D.Is2DMode())
		{
			m_EditorCamera3D.Set2DMode(false);
			m_EditorCamera.SetOrthographic(false);
		}
		m_Viewport3D = true;
		m_Shell.AiActivatePanel("foliage_editor", nullptr);
	}
	else if (mode == EditorToolMode::PhysicsPainter)
	{
		if (m_EditorCamera3D.Is2DMode())
		{
			m_EditorCamera3D.Set2DMode(false);
			m_EditorCamera.SetOrthographic(false);
		}
		m_Viewport3D = true;
		PhysicsPainterPanel::SetActive(true);
		m_Shell.AiActivatePanel("physicspainter", nullptr);
	}
	else if (mode == EditorToolMode::Select)
	{
		PhysicsPainterPanel::SetActive(false);
		m_Shell.AiActivatePanel("hierarchy", nullptr);
	}
}

}
