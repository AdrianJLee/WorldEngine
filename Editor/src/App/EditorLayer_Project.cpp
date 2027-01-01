#include "EditorLayer_Internal.h"
#include "World/Terrain/TerrainRenderer.h"
#include "World/WUI/WuiLocalization.h"

namespace World
{

using namespace EditorLayerDetail;


	//

bool EditorLayer::GetEditableDataLayers(std::vector<Level::DataLayerDefinition>* out) const{
		if (!out)
			return false;
		out->clear();
		if (!m_Document.IsLevelPackage())
			return false;
		*out = m_Document.GetDataLayers();
		return true;
	}


bool EditorLayer::ApplyDataLayers(const std::vector<Level::DataLayerDefinition>& layers, std::string* message){
		if (!m_Document.IsLevelPackage())
		{
			if (message) *message = "no level is open";
			return false;
		}

		m_Document.MutableDataLayers() = layers;
		std::string error;
		if (!m_Document.SaveDataLayers(&error))
		{
			if (message) *message = error;
			WLD_CORE_ERROR("[level] data layers were not saved: {0}", error);
			return false;
		}

		const std::vector<Level::DataLayerDefinition>& saved = m_Document.GetDataLayers();
		if (message)
			*message = "data layers saved (" + std::to_string(saved.size()) + " layer(s))";
		WLD_CORE_INFO("[level] data layers saved: {0} layer(s) on '{1}'",
			saved.size(), m_Document.GetPath().filename().u8string());
		return true;
	}


const char* EditorLayer::CppModuleStateName() const{
		switch (m_CppModuleStatus.State)
		{
			case CppModuleState::Loaded: return "loaded";
			case CppModuleState::Unloaded: return "unloaded";
			case CppModuleState::Reloading: return "reloading";
			case CppModuleState::RolledBack: return "rolled-back";
		}
		return "unloaded";
	}


bool EditorLayer::IsCppModuleLoaded() const{
		return !Modules::GameModuleReload::IsUnloaded(Application::Get().GetContext());
	}


void EditorLayer::PublishCppModuleResult(const Modules::GameModuleReloadResult& result, CppModuleState state, bool ok){
		CppModuleStatus& status = m_CppModuleStatus;
		status.State = state;
		status.Ok = ok;
		status.RolledBack = result.RolledBack;
		status.AbiVersion = result.AbiVersion;
		status.InstancesDrained = result.InstancesDrained;
		status.InstancesRestored = result.InstancesRestored;
		status.ModulePath = result.ModulePath;
		status.Message = result.Message;
		status.Diagnostics = result.Diagnostics;
		++status.Sequence;
		m_GameModuleLoaded = IsCppModuleLoaded();
	}


bool EditorLayer::UnloadCppModule(std::string* message){
		WorldContext& context = Application::Get().GetContext();
		if (Modules::GameModuleReload::IsUnloaded(context))
		{
			m_CppModuleStatus.State = CppModuleState::Unloaded;
			m_CppModuleStatus.Ok = true;
			m_CppModuleStatus.RolledBack = false;
			m_CppModuleStatus.Message = "Game module is not loaded";
			++m_CppModuleStatus.Sequence;
			m_GameModuleLoaded = false;
			if (message)
				*message = m_CppModuleStatus.Message;
			return true;
		}
		Modules::GameModuleReloadResult result;
		const bool ok = Modules::GameModuleReload::Unload(context, m_ActiveScene.get(), &result);
		PublishCppModuleResult(result, ok ? CppModuleState::Unloaded : CppModuleState::Loaded, ok);
		WLD_CORE_INFO("[cppmodule] unload ok={0} drained={1} message='{2}'",
			ok ? "true" : "false", result.InstancesDrained, result.Message);
		if (message)
			*message = result.Message;
		return ok;
	}


bool EditorLayer::ReloadCppModule(std::string* message){
		if (m_ProjectBuildRunner.IsRunning())
		{
			const std::string error = "a project build is running — wait for it to finish";
			if (message)
				*message = error;
			WLD_CORE_WARN("[cppmodule] reload rejected: {0}", error);
			m_CppModuleStatus.Message = error;
			m_Shell.NotifyCppModuleResult();
			return false;
		}
		WorldContext& context = Application::Get().GetContext();
		Modules::GameModuleReloadResult result;
		if (Modules::GameModuleReload::IsUnloaded(context))
		{
			const bool ok = Modules::GameModuleReload::Load(context, m_ActiveScene.get(), &result);
			const CppModuleState state = ok ? CppModuleState::Loaded
				: (result.RolledBack ? CppModuleState::RolledBack : CppModuleState::Unloaded);
			PublishCppModuleResult(result, state, ok);
			m_Shell.NotifyCppModuleResult();
			WLD_CORE_INFO("[cppmodule] load ok={0} rolledBack={1} abi={2} restored={3} message='{4}'",
				ok ? "true" : "false", result.RolledBack ? "true" : "false", result.AbiVersion,
				result.InstancesRestored, result.Message);
		}
		else
		{
			const bool ok = Modules::GameModuleReload::Unload(context, m_ActiveScene.get(), &result);
			PublishCppModuleResult(result, ok ? CppModuleState::Reloading : CppModuleState::Loaded, ok);
			m_Shell.NotifyCppModuleResult();
			WLD_CORE_INFO("[cppmodule] reload segment 1 (unload) ok={0} drained={1} message='{2}'",
				ok ? "true" : "false", result.InstancesDrained, result.Message);
		}
		if (message)
			*message = m_CppModuleStatus.Message;
		return m_CppModuleStatus.State == CppModuleState::Reloading || m_CppModuleStatus.Ok;
	}


bool EditorLayer::BuildAndReloadCppModule(std::string* message){
		const auto reject = [message](const std::string& text)
		{
			if (message)
				*message = text;
			WLD_CORE_WARN("[cppbuild] rejected: {0}", text);
			return false;
		};

		if (m_ProjectBuildRunner.IsRunning())
			return reject("a project build is already running — wait for it to finish");

		const std::filesystem::path projectRoot = World::Paths::ProjectDir();
		if (projectRoot.empty())
			return reject("no project is open — Build & Reload C++ Module needs a project with its own build.cmd");
		std::error_code scriptError;
		if (!std::filesystem::is_regular_file(projectRoot / "build.cmd", scriptError))
		{
			return reject("no build.cmd in " + projectRoot.generic_string()
				+ " — generate the project build entry points first (File ▶ Generate Build Entry Points)");
		}

		WorldContext& context = Application::Get().GetContext();
		const bool wasLoaded = !Modules::GameModuleReload::IsUnloaded(context);
		if (wasLoaded)
		{
			std::string unloadMessage;
			if (!UnloadCppModule(&unloadMessage))
				return reject(unloadMessage.empty() ? "cannot unload the Game module" : unloadMessage);
		}

		std::string configuration(WLD_BUILD_TYPE);
		while (!configuration.empty()
			&& (configuration.back() == '/' || configuration.back() == '\\'))
			configuration.pop_back();

		std::string startError;
		if (!m_ProjectBuildRunner.Start(projectRoot, WLD_REPO_ROOT, configuration, &startError))
		{
			if (wasLoaded && Modules::GameModuleReload::IsUnloaded(context))
				ReloadCppModule();
			return reject(startError.empty() ? "cannot start the project build" : startError);
		}
		m_CppBuildReloadPending = true;
		WLD_CORE_INFO("[cppbuild] building '{0}' (engine '{1}', config {2}, moduleWasLoaded={3})",
			projectRoot.generic_string(), std::string(WLD_REPO_ROOT), configuration,
			wasLoaded ? "true" : "false");
		if (message)
			*message = "building " + projectRoot.generic_string();
		return true;
	}


void EditorLayer::PollCppModuleBuild(){
		m_ProjectBuildRunner.Poll();
		if (!m_CppBuildReloadPending || m_ProjectBuildRunner.IsRunning())
			return;
		m_CppBuildReloadPending = false;

		const int exitCode = m_ProjectBuildRunner.ExitCode();
		if (exitCode != 0)
		{
			WLD_CORE_ERROR("[cppbuild] project build failed (exit {0}); Game module stays unloaded", exitCode);
			if (!m_ProjectBuildRunner.OutputTail().empty())
				WLD_CORE_ERROR("[cppbuild] output tail:\n{0}", m_ProjectBuildRunner.OutputTail());
			m_CppModuleStatus.State = CppModuleState::Unloaded;
			m_CppModuleStatus.Ok = false;
			m_CppModuleStatus.Message = "project build failed (exit code " + std::to_string(exitCode)
				+ "); see the [cppbuild] log lines or module.status buildOutput";
			++m_CppModuleStatus.Sequence;
			m_Shell.NotifyCppModuleResult();
			return;
		}

		WorldContext& context = Application::Get().GetContext();
		if (!Modules::GameModuleReload::IsUnloaded(context))
		{
			WLD_CORE_WARN("[cppbuild] build finished (exit 0) but the Game module is loaded again; "
				"use Build & Reload C++ Module again to swap in the new build");
			m_CppModuleStatus.Message = "project build finished — use Build & Reload C++ Module to load the new build";
			m_Shell.NotifyCppModuleResult();
			return;
		}
		// A successful build command alone does not guarantee a project module.
		// Never report the engine fallback as the result of this project build.
		const auto expected = Paths::ProjectDir() / WLD_OUTPUT_DIR / "bin" / WLD_BUILD_TYPE / "Game" / WLD_BUILD_TYPE / "Game.dll";
		std::error_code ec;
		if (!std::filesystem::is_regular_file(expected, ec)
			|| !std::filesystem::equivalent(expected, Modules::GameModuleHost::ResolveDefaultPath(), ec))
		{
			m_CppModuleStatus.State = CppModuleState::Unloaded;
			m_CppModuleStatus.Ok = false;
			m_CppModuleStatus.RolledBack = false;
			m_CppModuleStatus.ModulePath.clear();
			m_CppModuleStatus.Message = Wui::Tr("notice.build_entry.no_module", "Project module unavailable after build") + " · " + expected.u8string();
			++m_CppModuleStatus.Sequence;
			m_Shell.NotifyCppModuleResult();
			return;
		}
		WLD_CORE_INFO("[cppbuild] project build finished (exit 0); loading {}", expected.u8string());
		ReloadCppModule();
	}


void EditorLayer::PollPluginBuild(){
		m_ProjectBuildRunner.Poll();
		if (!m_PluginBuildPending || m_ProjectBuildRunner.IsRunning())
			return;
		m_PluginBuildPending = false;
		const std::string id = m_PluginBuildPluginId;
		m_PluginBuildPluginId.clear();

		const int exitCode = m_ProjectBuildRunner.ExitCode();
		const std::string output = m_ProjectBuildRunner.OutputTail();
		if (m_PluginManager)
			m_PluginManager->CompletePluginBuild(id, exitCode, output);
		if (exitCode != 0)
		{
			WLD_CORE_ERROR("[pluginbuild] build failed (exit {0}); plugin '{1}' stays unloaded",
				exitCode, id);
			if (!output.empty())
				WLD_CORE_ERROR("[pluginbuild] output tail:\n{0}", output);
			m_Shell.Notify(Wui::TrFormat("panel.plugins.notice.reload_failed",
				"Plugin reload failed: {id}", { { "id", id } }));
			return;
		}

		WLD_CORE_INFO("[pluginbuild] build finished (exit 0); loading the new plugin DLL id={0}", id);
		Plugins::PluginReloadResult result;
		std::string message;
		const bool ok = ReloadPlugin(id, &result, &message);
		WLD_CORE_INFO("[pluginbuild] reload after build id={0} ok={1} phase={2} rolledBack={3}",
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


std::string EditorLayer::CppModuleStatusJson() const{
		const CppModuleStatus& status = m_CppModuleStatus;
		std::ostringstream out;
		out << "{\"command\":\"module.status\""
			<< ",\"state\":\"" << CppModuleStateName() << "\""
			<< ",\"moduleLoaded\":" << (IsCppModuleLoaded() ? "true" : "false")
			<< ",\"ok\":" << (status.Ok ? "true" : "false")
			<< ",\"rolledBack\":" << (status.RolledBack ? "true" : "false")
			<< ",\"abiVersion\":" << status.AbiVersion
			<< ",\"instancesDrained\":" << status.InstancesDrained
			<< ",\"instancesRestored\":" << status.InstancesRestored
			<< ",\"sequence\":" << status.Sequence
			<< ",\"modulePath\":\"" << JsonEscape(Application::Get().GetContext().Modules().PathOf(Modules::GameModuleReload::GameModuleId).u8string()) << "\""
			<< ",\"message\":\"" << JsonEscape(status.Message) << "\""
			<< ",\"diagnostics\":[";
		for (size_t index = 0; index < status.Diagnostics.size(); ++index)
		{
			if (index)
				out << ",";
			out << "\"" << JsonEscape(status.Diagnostics[index]) << "\"";
		}
		out << "],\"buildRunning\":" << (m_ProjectBuildRunner.IsRunning() ? "true" : "false")
			<< ",\"buildExitCode\":" << m_ProjectBuildRunner.ExitCode()
			<< ",\"buildOutput\":\"" << JsonEscape(m_ProjectBuildRunner.OutputTail()) << "\"}";
		return out.str();
	}


bool EditorLayer::ConfirmPendingFields(uint64_t document, bool save, std::function<void()> action)
{
		if (m_ShowUnsavedModal) return true;
		const auto count = m_Shell.PendingFields(document);
		if (!count) return false;
		m_FieldCount = count;
		m_FieldDocument = document;
		m_FieldDecision = save ? FieldDecision::Save : FieldDecision::Leave;
		m_PendingAction = std::move(action);
		m_ShowUnsavedModal = true;
		return true;
}

void EditorLayer::RequestProjectExit(std::function<void()> action){
		if (m_ShowUnsavedModal) return;
		// Re-enumerate after every decision. Closed panels retain their draft,
		// and a proposal can arrive while a scene or cloth prompt is open.
		auto resume = [this, action] { RequestProjectExit(action); };
		if (m_Shell.InterceptClothExit(resume)) return;
		auto drafts = UiDocumentSession::PendingForProject(Paths::ProjectDir());
		if (drafts.empty()) drafts = UiDocumentSession::PendingForProject(Paths::AssetRoot());
		if (drafts.empty())
		{
			if (ConfirmPendingFields(0, false, resume)) return;
			action();
			return;
		}
		m_PendingUiDraft = drafts.front();
		m_PendingUiRevision = m_PendingUiDraft->Revision();
		m_PendingAction = std::move(resume);
		m_ShowUnsavedModal = true;
	}


bool EditorLayer::ConfirmUiDocumentClose(const UiDocumentSession::Ptr& draft, std::function<void()> resume)
{
	if (!draft || (!draft->Dirty() && !draft->HasConflicts())) return false;
	if (!m_ShowUnsavedModal)
	{
		m_PendingUiDraft = draft;
		m_PendingUiRevision = draft->Revision();
		m_PendingAction = std::move(resume);
		m_ShowUnsavedModal = true;
	}
	return true;
}

void EditorLayer::ReviewUiDraft(const UiDocumentSession& draft){
		const auto& file = draft.File();
		if (draft.TextInvalid() && UiDocumentSession::IsLuau(file))
		{
			std::error_code ec;
			const auto relative = std::filesystem::relative(file, Paths::AssetRoot(), ec);
			if (!ec && !relative.empty() && *relative.begin() != "..")
			{
				m_Shell.OpenScriptEditor(relative.generic_string());
				return;
			}
		}
		m_Shell.OpenAsset(file.generic_u8string());
	}


void EditorLayer::CloseAction(){
		if (m_ShowUnsavedModal || m_Shell.InterceptClothExit()) return;
		RequestAction([this] { RequestProjectExit([] { World::Application::Get().Close(); }); });
	}


void EditorLayer::RequestLauncherExit(){
		if (!m_LauncherExitLogged)
		{
			m_LauncherExitLogged = true;
			WLD_CORE_INFO("[launcher] closed; exiting");
		}
		World::Application::Get().Close();
	}


void EditorLayer::DuplicateSelectedEntity(){
		if (IsPlaying() || IsSimulating() || Wui::WuiTextFocus::Get().BlocksShortcuts()) return;
		Entity selectedEntity = m_SelectedEntity;
		if (!m_ActiveScene || !selectedEntity.IsValid() || selectedEntity.GetScene() != m_ActiveScene.get() ||
			m_ActiveScene->IsPendingDestroy(selectedEntity))
		{
			m_SelectedEntity = {};
			return;
		}
		try
		{
			if (m_SelectionFilter.IsLayerLocked(SelectionFilter::ClassifyEntityLayer(selectedEntity, *m_ActiveScene))) return;
			if (m_ActiveScene->IsActive() &&
				(selectedEntity.HasComponent<RigidBody2DComponent>() || selectedEntity.HasComponent<BoxCollider2DComponent>() ||
					selectedEntity.HasComponent<CircleCollider2DComponent>()))
			{
				WLD_CORE_WARN("Cannot duplicate physics entities while the scene is active. Stop the scene first.");
				return;
			}
			const entt::entity handle = selectedEntity;
			if (m_ActiveScene->DeferStructuralChange([handle](Scene& scene)
			{
				Entity source(&scene, handle);
				if (source.IsValid() && !scene.IsPendingDestroy(handle))
					scene.DuplicateEntity(source);
			}))
			{
				MarkDocumentDirty();
			}
			else
				WLD_CORE_WARN("Duplicate entity request was rejected by the scene.");
		}
		catch (const std::exception& error)
		{
			WLD_CORE_ERROR("Unable to duplicate entity: {0}", error.what());
		}
		catch (...)
		{
			WLD_CORE_ERROR("Unable to duplicate entity: unknown error.");
		}
	}


void EditorLayer::ApplyRendererChange(const std::string& name){
		// Restart must pass the same scene, pending field and asset guards as Exit.
		RequestAction([this, name]
		{
			RequestProjectExit([this, name]
			{
				if (Renderer::SetRequestedRenderer(name)) RestartForRendererChange();
			});
		});
	}


void EditorLayer::RestartForRendererChange(){
#ifdef WLD_PLATFORM_WINDOWS
		wchar_t exeBuffer[MAX_PATH] = {};
		if (GetModuleFileNameW(nullptr, exeBuffer, MAX_PATH) == 0)
		{
			WLD_CORE_ERROR("Renderer change requires restart, but the executable path is unknown.");
			return;
		}
		const std::filesystem::path exePath(exeBuffer);

		std::string arguments;
		if (m_Document.HasPath())
			arguments = " -scene \"" + m_Document.GetPath().string() + "\"";
		std::wstring wideArguments;
		if (!arguments.empty())
		{
			const int wideLength = MultiByteToWideChar(CP_UTF8, 0, arguments.c_str(),
				static_cast<int>(arguments.size()), nullptr, 0);
			wideArguments.resize(static_cast<size_t>(std::max(0, wideLength)));
			if (wideLength > 0)
				MultiByteToWideChar(CP_UTF8, 0, arguments.c_str(), static_cast<int>(arguments.size()),
					wideArguments.data(), wideLength);
		}
		std::wstring commandLine = L"\"" + exePath.wstring() + L"\"" + wideArguments;

		std::wstring environmentBlock;
		if (m_Document.HasPath())
		{
			const std::wstring sceneWide = m_Document.GetPath().wstring();
			if (LPWCH current = GetEnvironmentStringsW())
			{
				for (const wchar_t* entry = current; *entry; entry += std::wcslen(entry) + 1)
				{
					if (std::wcsncmp(entry, L"WLD_START_SCENE=", 16) == 0)
						continue;
					environmentBlock.append(entry);
					environmentBlock.push_back(L'\0');
				}
				FreeEnvironmentStringsW(current);
			}
			environmentBlock.append(L"WLD_START_SCENE=");
			environmentBlock.append(sceneWide);
			environmentBlock.push_back(L'\0');
			environmentBlock.push_back(L'\0');
		}

		DWORD lastError = 0;
		const auto tryLaunch = [&](LPVOID environment)
		{
			STARTUPINFOW startup {};
			startup.cb = sizeof(startup);
			PROCESS_INFORMATION process {};
			std::wstring writableCommandLine = commandLine;
			const DWORD flags = (environment != nullptr) ? CREATE_UNICODE_ENVIRONMENT : 0;
			const BOOL ok = CreateProcessW(exePath.wstring().c_str(), writableCommandLine.data(),
				nullptr, nullptr, FALSE, flags, environment, nullptr, &startup, &process);
			if (ok)
			{
				CloseHandle(process.hThread);
				CloseHandle(process.hProcess);
				return true;
			}
			lastError = GetLastError();
			return false;
		};

		bool launched = tryLaunch(nullptr);
		if (!launched && !environmentBlock.empty())
			launched = tryLaunch(environmentBlock.data());
		if (!launched)
		{
			const HINSTANCE shellResult = ShellExecuteW(nullptr, L"open", exePath.wstring().c_str(),
				wideArguments.empty() ? nullptr : wideArguments.c_str(), nullptr, SW_SHOWNORMAL);
			if (reinterpret_cast<INT_PTR>(shellResult) <= 32)
			{
				const std::string message = "Renderer change requires a restart, but relaunching the editor failed"
					" (CreateProcess error " + std::to_string(lastError) + ", ShellExecute error " +
					std::to_string(static_cast<int>(reinterpret_cast<INT_PTR>(shellResult))) + ")."
					" The renderer setting has been saved; please restart the editor manually.";
				WLD_CORE_ERROR("{0}", message);
				ShowError(message);
				return;
			}
			WLD_CORE_INFO("Editor relaunched via ShellExecute (CreateProcess error {0})", lastError);
		}
		WLD_CORE_INFO("Editor restarted for renderer change (scene kept: {0})",
			m_Document.HasPath() ? m_Document.GetPath().string() : "(new scene)");
		Application::Get().Close();
#else
		WLD_CORE_WARN("Renderer change requires an editor restart on this platform.");
#endif
	}


	//
void EditorLayer::RelaunchWithProject(const std::filesystem::path& projectRoot){
		if (projectRoot.empty())
			return;
		RequestAction([this, projectRoot]
		{
			RequestProjectExit([this, projectRoot] { DoRelaunchWithProject(projectRoot); });
		});
	}


void EditorLayer::DoRelaunchWithProject(const std::filesystem::path& projectRoot){
#ifdef WLD_PLATFORM_WINDOWS
		std::error_code absoluteError;
		const std::filesystem::path root = std::filesystem::absolute(projectRoot, absoluteError);
		if (absoluteError || !std::filesystem::is_directory(root))
		{
			const std::string message = "Cannot open the project: the directory does not exist: "
				+ projectRoot.u8string();
			WLD_CORE_ERROR("{0}", message);
			ShowError(message);
			return;
		}

		if (m_LauncherMode)
			WLD_CORE_INFO("[launcher] launching editor with --project {0}", root.u8string());

		{
			std::string recentError;
			if (Editor::ProjectLauncher::AddRecent(root, &recentError))
				WLD_CORE_INFO("[project] recent: recorded '{0}' (opening)", root.u8string());
			else
				WLD_CORE_WARN("[project] recent: could not record '{0}': {1}", root.u8string(), recentError);
		}

		wchar_t exeBuffer[MAX_PATH] = {};
		if (GetModuleFileNameW(nullptr, exeBuffer, MAX_PATH) == 0)
		{
			ShowError("Cannot open the project: the executable path is unknown.");
			return;
		}
		const std::filesystem::path exePath(exeBuffer);

		const std::string arguments = " --project \"" + root.u8string() + "\"";
		std::wstring wideArguments;
		{
			const int wideLength = MultiByteToWideChar(CP_UTF8, 0, arguments.c_str(),
				static_cast<int>(arguments.size()), nullptr, 0);
			wideArguments.resize(static_cast<size_t>(std::max(0, wideLength)));
			if (wideLength > 0)
				MultiByteToWideChar(CP_UTF8, 0, arguments.c_str(), static_cast<int>(arguments.size()),
					wideArguments.data(), wideLength);
		}
		const std::wstring commandLine = L"\"" + exePath.wstring() + L"\"" + wideArguments;
		const std::wstring rootWide = root.wstring();

		std::wstring environmentBlock;
		if (LPWCH current = GetEnvironmentStringsW())
		{
			for (const wchar_t* entry = current; *entry; entry += std::wcslen(entry) + 1)
			{
				if (std::wcsncmp(entry, L"WLD_PROJECT_DIR=", 16) == 0)
					continue;
				if (std::wcsncmp(entry, L"WLD_START_SCENE=", 16) == 0)
					continue;
				environmentBlock.append(entry);
				environmentBlock.push_back(L'\0');
			}
			FreeEnvironmentStringsW(current);
		}
		environmentBlock.append(L"WLD_PROJECT_DIR=");
		environmentBlock.append(rootWide);
		environmentBlock.push_back(L'\0');
		environmentBlock.push_back(L'\0');

		DWORD lastError = 0;
		STARTUPINFOW startup {};
		startup.cb = sizeof(startup);
		PROCESS_INFORMATION process {};
		std::wstring writableCommandLine = commandLine;
		const DWORD creationFlags = environmentBlock.empty() ? 0 : CREATE_UNICODE_ENVIRONMENT;
		const BOOL spawned = CreateProcessW(exePath.wstring().c_str(), writableCommandLine.data(),
			nullptr, nullptr, FALSE, creationFlags, environmentBlock.empty() ? nullptr : environmentBlock.data(), rootWide.c_str(), &startup, &process);
		bool launched = spawned != FALSE;
		if (launched)
		{
			CloseHandle(process.hThread);
			CloseHandle(process.hProcess);
		}
		else
		{
			lastError = GetLastError();
			const HINSTANCE shellResult = ShellExecuteW(nullptr, L"open", exePath.wstring().c_str(),
				wideArguments.empty() ? nullptr : wideArguments.c_str(), rootWide.c_str(), SW_SHOWNORMAL);
			if (reinterpret_cast<INT_PTR>(shellResult) <= 32)
			{
				const std::string message = "Opening the project requires an editor restart, but relaunching "
					"the editor failed (CreateProcess error " + std::to_string(lastError)
					+ ", ShellExecute error "
					+ std::to_string(static_cast<int>(reinterpret_cast<INT_PTR>(shellResult))) + ")."
					" The project was created; start the editor with --project \"" + root.u8string()
					+ "\" manually.";
				WLD_CORE_ERROR("{0}", message);
				ShowError(message);
				return;
			}
			launched = true;
			WLD_CORE_INFO("Editor relaunched via ShellExecute (CreateProcess error {0})", lastError);
		}

		WLD_CORE_INFO("Editor restarted into project '{0}'", root.u8string());
		Application::Get().Close();
#else
		const std::string message = "Opening another project requires an editor restart on this platform ("
			+ projectRoot.u8string() + ").";
		WLD_CORE_WARN("{0}", message);
		ShowError(message);
#endif
	}


void EditorLayer::DismissProjectLauncher(){
		if (m_LauncherMode)
			return;
		if (!m_ShowProjectLauncher)
			return;
		m_ShowProjectLauncher = false;
		WLD_CORE_INFO("[project] launcher closed; staying in the current project '{0}'",
			World::Paths::ProjectDir().u8string());
	}


void EditorLayer::LaunchProjectRuntime(const std::filesystem::path& projectRoot){
#ifdef WLD_PLATFORM_WINDOWS
		std::error_code absoluteError;
		const std::filesystem::path root = std::filesystem::absolute(projectRoot, absoluteError)
			.lexically_normal();
		if (absoluteError || !std::filesystem::is_directory(root))
		{
			ShowError("Cannot launch the project: the directory does not exist: " + projectRoot.u8string());
			return;
		}

		//   <WLD_REPO_ROOT>/<WLD_OUTPUT_DIR>Runtime/<WLD_BUILD_TYPE>/Runtime.exe
		const std::filesystem::path runtimeDirectory =
			std::filesystem::path(WLD_REPO_ROOT) / WLD_OUTPUT_DIR / "Runtime" / WLD_BUILD_TYPE;
		const std::filesystem::path runtimeExe = runtimeDirectory / "Runtime.exe";
		const std::filesystem::path runtimeDll = runtimeDirectory / "WorldRuntime.dll";
		std::error_code exeError;
		std::error_code dllError;
		const bool runtimePresent = std::filesystem::is_regular_file(runtimeExe, exeError) &&
			std::filesystem::is_regular_file(runtimeDll, dllError);

		const std::string exeText = runtimeExe.lexically_normal().u8string();
		const std::string projectText = root.u8string();
		if (!runtimePresent)
		{
			std::string buildDirectory = std::string(WLD_OUTPUT_DIR);
			while (!buildDirectory.empty() && (buildDirectory.back() == '/' || buildDirectory.back() == '\\'))
				buildDirectory.pop_back();
			std::string configuration = std::string(WLD_BUILD_TYPE);
			while (!configuration.empty() && (configuration.back() == '/' || configuration.back() == '\\'))
				configuration.pop_back();
			const std::string command = "cmake --build " + buildDirectory + " --config " + configuration
				+ " --target Runtime";
			WLD_CORE_ERROR("[project] launch runtime: exe={0} project={1} mode=missing", exeText, projectText);
			WLD_CORE_ERROR("[project] launch runtime: Runtime build is missing — {0}", command);
			m_Shell.Notify(Wui::TrFormat("notice.project.runtime_missing",
				"Runtime is not built yet ({exe}). Build it first: {command}",
				{ { "exe", exeText }, { "command", command } }));
			m_WuiContext.RecordOp("project", "run-failed", Editor::ProjectLauncher::DisplayName(root), projectText);
			return;
		}

		const std::string arguments = " --project \"" + projectText + "\"";
		std::wstring wideArguments;
		{
			const int wideLength = MultiByteToWideChar(CP_UTF8, 0, arguments.c_str(),
				static_cast<int>(arguments.size()), nullptr, 0);
			wideArguments.resize(static_cast<size_t>(std::max(0, wideLength)));
			if (wideLength > 0)
				MultiByteToWideChar(CP_UTF8, 0, arguments.c_str(), static_cast<int>(arguments.size()),
					wideArguments.data(), wideLength);
		}
		const std::wstring commandLine = L"\"" + runtimeExe.wstring() + L"\"" + wideArguments;
		const std::wstring workingDirectory = root.wstring();

		DWORD lastError = 0;
		std::string mode;
		STARTUPINFOW startup {};
		startup.cb = sizeof(startup);
		PROCESS_INFORMATION process {};
		std::wstring writableCommandLine = commandLine;
		const BOOL spawned = CreateProcessW(runtimeExe.wstring().c_str(), writableCommandLine.data(),
			nullptr, nullptr, FALSE, 0, nullptr, workingDirectory.c_str(), &startup, &process);
		if (spawned)
		{
			CloseHandle(process.hThread);
			CloseHandle(process.hProcess);
			mode = "launch";
		}
		else
		{
			lastError = GetLastError();
			const HINSTANCE shellResult = ShellExecuteW(nullptr, L"open", runtimeExe.wstring().c_str(),
				wideArguments.empty() ? nullptr : wideArguments.c_str(), workingDirectory.c_str(),
				SW_SHOWNORMAL);
			if (reinterpret_cast<INT_PTR>(shellResult) <= 32)
			{
				const std::string message = "Launching the project runtime failed (CreateProcess error "
					+ std::to_string(static_cast<unsigned long>(lastError)) + ", ShellExecute error "
					+ std::to_string(static_cast<int>(reinterpret_cast<INT_PTR>(shellResult))) + "): "
					+ exeText;
				WLD_CORE_ERROR("[project] launch runtime: exe={0} project={1} launch-failed", exeText, projectText);
				WLD_CORE_ERROR("{0}", message);
				ShowError(message);
				m_WuiContext.RecordOp("project", "run-failed", Editor::ProjectLauncher::DisplayName(root), projectText);
				return;
			}
			mode = "shell";
		}

		WLD_CORE_INFO("[project] launch runtime: exe={0} project={1} mode={2}", exeText, projectText, mode);
		m_WuiContext.RecordOp("project", "run", Editor::ProjectLauncher::DisplayName(root), projectText);
		m_Shell.Notify(Wui::TrFormat("notice.project.runtime_launched",
			"Started the project runtime: {path}", { { "path", projectText } }));
#else
		WLD_CORE_WARN("Launching the project runtime is not supported on this platform ({0}).",
			projectRoot.u8string());
		ShowError("Launching the project runtime is not supported on this platform.");
#endif
	}


void EditorLayer::ToggleViewportCamera3D()
{
	m_EditorCamera3D.SetProjection(m_EditorCamera3D.IsOrthographic()
		? World::ViewportProjection::Perspective
		: World::ViewportProjection::Orthographic);
}


void EditorLayer::ProcessPendingRendererChange(){
		if (!m_RendererChangePending)
			return;
		m_RendererChangePending = false;

		ReleasePlayCapture();
		Renderer::WaitForGpu();
		m_Shell.ReleaseWorkspacePresentation();
		ReleaseRetiredViewports();
		for (auto& [id, unused] : m_WorkspaceViewports)
		{
			auto& state = *FindViewportState(id);
			CancelViewportNavigation(state);
			ReleaseViewportResources(state);
			state.m_PendingViewportSize = state.m_ViewportSize;
		}
		m_PlayHost.SetRenderer({});
		m_IconPlay = m_IconStop = m_IconPause = m_IconContinue = nullptr;
		m_IconSimulate = m_IconSimulateStop = m_IconSimulatePause = m_IconSimulateContinue = nullptr;
		Renderer::Shutdown();
		Application::Get().RecreateWindow();
		Renderer::Init(m_RendererChangeName);
		m_Shell.RecreateIndependentWindows();
		++m_TextureEpoch;
		LoadIconTextures();
		m_SceneRenderer = CreateRef<SceneRenderer>();
		m_SceneRenderer->Init();
		WLD_CORE_INFO("[switch] scene renderer rebuilt for {0}", Renderer::GetBackendName());
		RegisterUiTextures();
		WLD_CORE_INFO("[switch] ui textures registered");

		m_ViewportSize = { 0, 0 };
		WLD_CORE_INFO("Editor renderer switched to {0}", Renderer::GetBackendName());
	}


void EditorLayer::RegisterUiTextures(){
		auto& registry = Wui::WuiTextureRegistry::Get();
		m_UiTextureGeneration = m_ViewportTextureGeneration = registry.Generation();
		if (m_SceneRenderer && m_SceneRenderer->GetColorTexture())
			m_SceneTextureId = registry.Register(m_SceneRenderer->GetColorTexture());
		if (m_PreviewRenderer && m_PreviewRenderer->GetColorTexture())
			m_PreviewTextureId = registry.Register(m_PreviewRenderer->GetColorTexture());
		const Rhi::Handle<Rhi::Texture> icons[8] = {
			m_IconPlay, m_IconStop, m_IconPause, m_IconContinue,
			m_IconSimulate, m_IconSimulateStop, m_IconSimulatePause, m_IconSimulateContinue,
		};
		for (int i = 0; i < 8; ++i)
			m_IconIds[i] = registry.Register(icons[i]);
		Wui::SetTextureResolveHook(this, [](std::string_view logicalPath) -> uint64_t {
			if (logicalPath.empty())
				return 0;
			const Rhi::Handle<Rhi::Texture> texture =
				World::TextureLibrary::Get().Get(std::string(logicalPath), /*srgb*/ true);
			if (!texture)
				return 0;
			return Wui::WuiTextureRegistry::Get().Register(texture);
		});

		Wui::SetTextureThumbnailResolveHook(this, [](std::string_view logicalPath, bool* outFailed) -> uint64_t {
			if (logicalPath.empty())
			{
				if (outFailed) *outFailed = true;
				return 0;
			}
			const Rhi::Handle<Rhi::Texture> texture =
				World::TextureLibrary::Get().TryGetOrRequestThumbnailAsync(
					std::string(logicalPath), 128u, outFailed);
			if (!texture)
				return 0;
			return Wui::WuiTextureRegistry::Get().Register(texture);
		});

		Wui::SetLocateAssetHook(this, [this](std::string_view logicalPath) -> bool {
			if (logicalPath.empty())
				return false;
			return m_Shell.RevealAsset(std::string(logicalPath));
		});
	}


uint64_t EditorLayer::GetIconId(int index) const{
		if (index < 0 || index >= 8)
			return 0;
		return m_IconIds[index];
	}


EditorViewportState* EditorLayer::FindViewportState(const std::string& id)
{
	if (id == m_BoundViewport) return this;
	const auto it = m_WorkspaceViewports.find(id);
	return it == m_WorkspaceViewports.end() ? nullptr : &it->second;
}

void EditorLayer::BindViewportState(const std::string& id)
{
	if (id == m_BoundViewport) return;
	auto next = m_WorkspaceViewports.find(id);
	if (next == m_WorkspaceViewports.end()) return;
	if (m_SelectionLinked) m_LinkedSelection = m_SelectedEntity;
	auto& bound = static_cast<EditorViewportState&>(*this);
	m_WorkspaceViewports.at(m_BoundViewport) = std::move(bound);
	bound = std::move(next->second);
	next->second = {};
	m_BoundViewport = id;
	if (m_SelectionLinked) m_SelectedEntity = m_LinkedSelection;
	if (!m_SelectedEntity.IsValid() || m_SelectedEntity.GetScene() != m_ActiveScene.get() ||
		(m_ActiveScene && m_ActiveScene->IsPendingDestroy(m_SelectedEntity)))
		m_SelectedEntity = {};
}

void EditorLayer::BeginWorkspaceViewport(const std::string& id, Wui::WuiContext& ctx)
{
	auto [it, added] = m_WorkspaceViewports.try_emplace(id);
	if (added)
	{
		auto& state = it->second;
		state.m_EditorCamera = m_EditorCamera;
		state.m_EditorCamera3D = m_EditorCamera3D;
		state.m_Viewport3D = m_Viewport3D;
		state.m_ShowReferenceGrid = m_ShowReferenceGrid;
		state.m_CameraPreviewEnabled = m_CameraPreviewEnabled;
		state.m_SelectionFilter = m_SelectionFilter;
		state.m_CurrentGizmoOperation = m_CurrentGizmoOperation;
		state.m_PixelSnapEnabled = m_PixelSnapEnabled;
		state.m_PixelSnapPpu = m_PixelSnapPpu;
	}
	BindViewportState(id);
	m_DrawingViewportContext = &ctx;
	if (m_ViewportWindow != ctx.WindowKey())
	{
		CancelViewportNavigation(*this);
		if (!m_ViewportWindow.empty() && IsWorkspaceGameView(id)) ReleasePlayCapture();
		m_ViewportWindow = ctx.WindowKey();
		// A manually released game view still draws its HUD. It has no
		// input target, so UpdatePlayInput cannot rebind this surface.
		if (IsWorkspaceGameView(id)) m_UiHost.SetWindowKey(m_ViewportWindow);
	}
	const float scale = std::max(0.01f, Wui::UiScale());
	if (m_ViewportScale != scale)
	{
		m_ViewportScale = scale;
		m_PendingViewportSize = m_ViewportSize;
		m_ViewportResizeDelay = 0.0f;
	}
	if (m_PendingViewportFocus && id == m_GameViewport)
	{
		m_PendingViewportFocus = false;
		if (!ctx.IsTextInputActive() && !ctx.Modal() && !ctx.HasOpenPopup() &&
			!Wui::WuiTextFocus::Get().BlocksShortcuts() && !m_Shell.WorkspaceInputBlocked())
			ctx.SetFocus(Wui::HashId("viewport"));
	}
	auto& controls = m_Shell.WorkspaceViewportControls();
	controls = {};
	controls.Id = id;
	controls.SelectionLinked = m_SelectionLinked;
	controls.GameView = IsCurrentGameViewport();
	controls.InputTarget = IsPlayInputViewport(id);
	controls.InputEnabled = controls.InputTarget && m_PlayInputEnabled;
	auto& textures = Wui::WuiTextureRegistry::Get();
	if (m_ViewportTextureGeneration != textures.Generation())
	{
		m_SceneTextureId = m_PreviewTextureId = 0;
		m_ViewportTextureGeneration = textures.Generation();
	}
	auto publish = [&](const Ref<SceneRenderer>& renderer, uint64_t& texture)
	{
		if (!renderer || !renderer->GetColorTexture()) return;
		if (!texture) texture = textures.Register(renderer->GetColorTexture());
		else textures.Update(texture, renderer->GetColorTexture());
	};
	publish(m_SceneRenderer, m_SceneTextureId);
	if (m_CameraPreviewEnabled) publish(m_PreviewRenderer, m_PreviewTextureId);
}

void EditorLayer::EndWorkspaceViewport()
{
	if (!m_DrawingViewportContext) return;
	auto& ctx = *m_DrawingViewportContext;
	const auto& controls = m_Shell.WorkspaceViewportControls();
	if (controls.Activate || controls.ToggleLink || controls.ToggleInput)
		m_CommandViewport = m_BoundViewport;
	if (controls.ToggleLink)
	{
		if (m_SelectionLinked) m_LinkedSelection = m_SelectedEntity;
		else
		{
			m_SelectedEntity = m_LinkedSelection;
			if (!m_SelectedEntity.IsValid() || m_SelectedEntity.GetScene() != m_ActiveScene.get() ||
				m_ActiveScene->IsPendingDestroy(m_SelectedEntity)) m_SelectedEntity = {};
		}
		m_SelectionLinked = !m_SelectionLinked;
	}
	if (controls.ToggleInput && IsPlaying())
		TransferPlayInput(controls.InputTarget ? std::string{} : m_BoundViewport);
	m_ViewportToolbar = controls.Toolbar;
	m_ViewportInputButton = controls.InputButton;
	m_ViewportTextActive = ctx.IsTextInputActive();
	m_ViewportPopupOpen = ctx.HasOpenPopup();
	if (m_ViewportVisible) NavigateViewport(ctx);
	// The main HWND already dispatched native key events through OnKeyPressed.
	// Floating windows have their own WUI collector. Document shortcuts belong
	// to the shell, while this scope owns camera, tool and runtime commands.
	if ((m_ViewportWindow != "main" || ctx.Input().WantKeyboard) && ctx.KeyboardPanel() == ctx.BindingScope() &&
		!m_ViewportTextActive && !m_ViewportPopupOpen && !ctx.Modal() && !m_Shell.WorkspaceInputBlocked() &&
		!Wui::WuiTextFocus::Get().BlocksShortcuts() && !IsFlyNavigating())
	{
		const auto& keys = ctx.Input();
		for (const uint32_t key : keys.KeyPressed)
		{
			if (key == KeyCodes::Delete || (keys.Ctrl && (key == KeyCodes::Z || key == KeyCodes::Y || key == KeyCodes::S)))
				continue;
			if (IsPlaying() && key != KeyCodes::F5 && key != KeyCodes::F7) continue;
			if (Wui::WuiTextFocus::Get().BlocksKey(key)) continue;
			m_CommandViewport = m_BoundViewport;
			auto* panel = m_Shell.FindEditorPanel(m_BoundViewport);
			if (panel && panel->OnShortcut(key, keys.Ctrl, keys.Shift, keys.Alt)) continue;
			if (!keys.Alt && (!keys.Ctrl || key == KeyCodes::D || key == KeyCodes::D1 || key == KeyCodes::D3 ||
				key == KeyCodes::D5 || key == KeyCodes::D7))
				m_Commands.HandleKey(key, keys.Ctrl, keys.Shift);
		}
	}
	if (IsCurrentGameViewport() && m_ViewportVisible && !m_GameUiDrawn)
	{
		m_GameUiDrawn = true;
		DrawPlayModeGameUi(ctx, ctx.Input());
	}
	m_DrawingViewportContext = nullptr;
	BindViewportState(m_CommandViewport);
}

void EditorLayer::PrepareWorkspaceTransfer(const std::vector<std::string>& ids)
{
	for (const auto& id : ids)
	{
		auto* state = FindViewportState(id);
		if (!state || state->m_ViewportWindow.empty()) continue;
		CancelViewportNavigation(*state);
		if (IsWorkspaceGameView(id))
		{
			// Release while the old HWND is still addressable. Keep the
			// explicit input grant (or its absence), never the old capture.
			ReleasePlayCapture();
			if (id == m_PlayInputViewport)
				if (auto* app = Gameplay::GameApp::TryGet()) app->Input().CancelWindowInput();
			m_PendingViewportFocus = id == m_PlayInputViewport && id == m_CommandViewport;
		}
		// Input's resolver also reads this key between the layout commit
		// and the first draw in the new host. A hidden tab can stay here
		// indefinitely and must not poll a retired or reused HWND.
		state->m_ViewportWindow.clear();
		state->m_ViewportVisible = state->m_ViewportFocused = state->m_ViewportHovered = false;
		state->m_ViewportTextActive = state->m_ViewportPopupOpen = false;
	}
}

void EditorLayer::ForgetWorkspaceViewport(const std::string& id)
{
	const auto found = m_WorkspaceViewports.find(id);
	if (found == m_WorkspaceViewports.end()) return;
	if (id == m_GameViewport && (IsPlaying() || IsSimulating()))
		StopWorkspacePlay();
	CancelViewportNavigation(*FindViewportState(id));
	if (m_WorkspaceViewports.size() == 1)
	{
		// Keep the editor scene service available between closing the last view
		// and opening a new one (hot reload, automation and asset previews).
		m_ViewportVisible = m_ViewportHovered = m_ViewportFocused = false;
		m_HasRenderedScene = false;
		m_SelectionLinked = true;
		m_SelectedEntity = m_LinkedSelection = {};
		return;
	}
	if (m_CommandViewport == id)
	{
		const auto first = m_WorkspaceViewports.begin();
		m_CommandViewport = (first == found ? std::next(first) : first)->first;
	}
	if (m_BoundViewport == id) BindViewportState(m_CommandViewport);
	m_RetiredViewports.emplace_back(std::move(found->second));
	m_WorkspaceViewports.erase(found);
}

void EditorLayer::ReleaseViewportResources(EditorViewportState& state)
{
	auto& registry = Wui::WuiTextureRegistry::Get();
	if (state.m_ViewportTextureGeneration == registry.Generation())
	{
		registry.Update(state.m_SceneTextureId, {});
		registry.Update(state.m_PreviewTextureId, {});
	}
	state.m_SceneTextureId = state.m_PreviewTextureId = 0;
	for (auto* renderer : { &state.m_SceneRenderer, &state.m_PreviewRenderer })
	{
		if (*renderer) (*renderer)->Shutdown();
		renderer->reset();
	}
	state.m_HasRenderedScene = state.m_HasValidSceneImage = false;
}

void EditorLayer::ReleaseRetiredViewports()
{
	if (m_RetiredViewports.empty()) return;
	// A close may be requested during the UI pass, before another presentation
	// referencing this texture is submitted. Retire on the next update instead.
	if (Renderer::GetDevice()) Renderer::WaitForGpu();
	for (auto& state : m_RetiredViewports) ReleaseViewportResources(state);
	m_RetiredViewports.clear();
}

void EditorLayer::ResetViewportScene()
{
	m_LinkedSelection = {};
	for (auto& [id, unused] : m_WorkspaceViewports)
	{
		auto& state = *FindViewportState(id);
		state.m_HasRenderedScene = state.m_HasValidSceneImage = false;
		if (!state.m_SelectedEntity.IsValid() || state.m_SelectedEntity.GetScene() != m_ActiveScene.get())
			state.m_SelectedEntity = {};
		CancelViewportNavigation(state);
	}
	if (m_SelectionLinked) m_LinkedSelection = m_SelectedEntity;
}

void EditorLayer::ResizeSceneForViewport(const EditorViewportState& state)
{
	if (!m_ActiveScene || state.m_ViewportSize.x <= 0 || state.m_ViewportSize.y <= 0) return;
	const uint32_t width = std::max(1u, static_cast<uint32_t>(state.m_ViewportSize.x * state.m_ViewportScale));
	const uint32_t height = std::max(1u, static_cast<uint32_t>(state.m_ViewportSize.y * state.m_ViewportScale));
	if (m_ActiveScene->GetViewportWidth() != width || m_ActiveScene->GetViewportHeight() != height)
		m_ActiveScene->OnViewportResize(width, height);
}

void EditorLayer::PrepareWorkspaceViewports(Timestep ts)
{
	ReleaseRetiredViewports();
	for (auto& [id, unused] : m_WorkspaceViewports)
	{
		auto& state = *FindViewportState(id);
		state.m_HasRenderedScene = false;
		state.m_FlySpeedFeedbackTimer = std::max(0.0f, state.m_FlySpeedFeedbackTimer - ts.GetSeconds());
		if (!state.m_ViewportVisible)
		{
			CancelViewportNavigation(state);
			state.m_ViewportHovered = state.m_ViewportFocused = false;
			if (id != m_CommandViewport && id != m_GameViewport) continue;
		}
		if (!state.m_SceneRenderer)
		{
			state.m_SceneRenderer = CreateRef<SceneRenderer>();
			state.m_SceneRenderer->Init();
			state.m_ViewportResizeDelay = 0.0f;
		}
		if (state.m_PendingViewportSize.x > 0 && state.m_PendingViewportSize.y > 0 &&
			(state.m_ViewportResizeDelay -= ts.GetSeconds()) <= 0.0f)
		{
			state.m_ViewportSize = state.m_PendingViewportSize;
			state.m_PendingViewportSize = {};
			const glm::vec2 pixels = state.m_ViewportSize * state.m_ViewportScale;
			state.m_SceneRenderer->OnResize(static_cast<uint32_t>(pixels.x), static_cast<uint32_t>(pixels.y));
			state.m_HasValidSceneImage = false;
		}
	}
	auto* authority = FindViewportState(m_GameViewport.empty() ? m_CommandViewport : m_GameViewport);
	if (authority)
	{
		ResizeSceneForViewport(*authority);
		if (!m_GameViewport.empty()) m_PlayHost.SetRenderer(authority->m_SceneRenderer);
	}
}

bool EditorLayer::IsPlayInputViewport(const std::string& id) const
{
	return IsPlaying() && !id.empty() && m_PlayInputViewport == id;
}

bool EditorLayer::IsCurrentGameViewport() const
{
	return (IsPlaying() || IsSimulating()) && m_GameViewport == m_BoundViewport;
}

void EditorLayer::ReleasePlayCapture()
{
	if (!m_PlayCaptureWindow.empty())
	{
		if (auto* window = m_Shell.WorkspaceNativeWindow(m_PlayCaptureWindow))
		{
			window->SetCursorLocked(false);
			window->SetCursorVisible(true);
		}
	}
	m_PlayCaptureWindow.clear();
	m_PlayInputEnabled = m_PlayPointerEnabled = m_PlayPointerEscHeld = false;
	m_GameUiRouted = m_GameUiOwnsKeyboard = false;
	m_GameUiInput = {};
	UiPlatformInputSampler::SuppressPointer(m_GameUiInput);
	m_UiHost.CancelInput();
	m_UiHost.ClearSurface();
	m_PlayHost.SetPointerCaptured(false);
	Input::SetWorkspaceInput(false, false, 0.0f, 1.0f);
}

void EditorLayer::TransferPlayInput(const std::string& id)
{
	if (!IsPlaying() && !IsSimulating()) return;
	auto* state = id.empty() ? nullptr : FindViewportState(id);
	if (!id.empty() && !state) return;
	ReleasePlayCapture();
	m_PlayInputViewport = id;
	m_PendingViewportFocus = state != nullptr;
	if (!state) return;
	m_GameViewport = id;
	m_CommandViewport = id;
	CancelViewportNavigation(*state);
	m_PlayHost.SetRenderer(state->m_SceneRenderer);
	ResizeSceneForViewport(*state);
	m_UiHost.SetWindowKey(state->m_ViewportWindow);
	if (auto* window = m_Shell.WorkspaceNativeWindow(state->m_ViewportWindow))
	{
		window->Focus();
		if (IsPlaying() && !m_Shell.WorkspaceInputBlocked() && !Wui::WuiTextFocus::Get().Active())
		{
			window->SetCursorVisible(false);
			window->SetCursorLocked(true);
			m_PlayCaptureWindow = state->m_ViewportWindow;
			m_PlayInputEnabled = m_PlayPointerEnabled = true;
			Input::SetWorkspaceInput(true, true, 0.0f, state->m_ViewportScale);
		}
	}
}

void EditorLayer::UpdatePlayInput()
{
	m_GameUiInput = {};
	m_GameUiOwnsKeyboard = false;
	auto* state = FindViewportState(m_PlayInputViewport);
	auto* window = state ? m_Shell.WorkspaceNativeWindow(state->m_ViewportWindow) : nullptr;
	const bool editingGameUi = m_UiHost.InputRouter().IsEditing();
	const bool hiddenAutomation = std::getenv("WLD_WINDOW_HIDDEN") != nullptr;
	const bool focused = window && !window->IsMinimized() &&
		((window->IsFocused() && window->IsForegroundApp()) || hiddenAutomation);
	const bool blocked = !focused || !state->m_ViewportVisible || state->m_ViewportPopupOpen ||
		m_Shell.WorkspaceInputBlocked() || (!editingGameUi &&
			(state->m_ViewportTextActive || Wui::WuiTextFocus::Get().BlocksShortcuts()));
	if (blocked)
	{
		if (m_PlayInputEnabled || !m_PlayCaptureWindow.empty() || editingGameUi) ReleasePlayCapture();
		Input::SetWorkspaceInput(false, false, 0.0f, state ? state->m_ViewportScale : 1.0f);
		UiPlatformInputSampler::SuppressPointer(m_GameUiInput);
		return;
	}

	m_UiHost.SetWindowKey(state->m_ViewportWindow);
	Wui::ScopedWindowDpi dpi(window->GetPlatformWindowHandle());
	const glm::vec2 size = glm::vec2(window->GetWidth(), window->GetHeight()) / state->m_ViewportScale;
	if (window == &Application::Get().GetWindow())
		Wui::WuiRhiBackend::PeekMainInput(m_GameUiInput, size, focused);
	else if (!m_Shell.PeekWorkspaceInput(state->m_ViewportWindow, m_GameUiInput, size, focused))
	{
		ReleasePlayCapture();
		UiPlatformInputSampler::SuppressPointer(m_GameUiInput);
		return;
	}
	const bool locked = window->IsCursorLocked();
	if (locked) UiPlatformInputSampler::SuppressPointer(m_GameUiInput);
	Wui::WuiScriptedInput::Get().Apply(state->m_ViewportWindow, m_GameUiInput);
	const auto& input = m_GameUiInput;
	const bool inside = !state->m_ViewportToolbar.Contains(input.MousePos) &&
		!state->m_ViewportInputButton.Contains(input.MousePos) && input.MousePos.x >= state->m_ViewportBounds[0].x &&
		input.MousePos.y >= state->m_ViewportBounds[0].y &&
		input.MousePos.x < state->m_ViewportBounds[1].x && input.MousePos.y < state->m_ViewportBounds[1].y;
	const bool pressed = input.MouseClicked[0] || input.MouseClicked[1] || input.MouseClicked[2];
	if (!locked && pressed && !inside)
	{
		state->m_ViewportFocused = false;
		ReleasePlayCapture();
		UiPlatformInputSampler::SuppressKeyboard(m_GameUiInput);
		UiPlatformInputSampler::SuppressPointer(m_GameUiInput);
		return;
	}
	m_PlayInputEnabled = locked || editingGameUi || m_PendingViewportFocus ||
		(m_CommandViewport == m_PlayInputViewport && state->m_ViewportFocused) || (inside && pressed);
	m_PlayPointerEnabled = m_PlayInputEnabled && (locked || inside);
	if (!m_PlayInputEnabled) UiPlatformInputSampler::SuppressKeyboard(m_GameUiInput);
	if (!m_PlayPointerEnabled && !m_UiHost.InputRouter().HasCapture())
		UiPlatformInputSampler::SuppressPointer(m_GameUiInput);
	Input::SetWorkspaceInput(m_PlayInputEnabled && !editingGameUi, m_PlayPointerEnabled && !editingGameUi,
		m_GameUiInput.Wheel, state->m_ViewportScale);

	const bool escape = m_PlayInputEnabled && Input::IsKeyPressed(KeyCodes::Escape);
	if (IsPlaying() && escape && !m_PlayPointerEscHeld && !Wui::WuiTextFocus::Get().BlocksKey(KeyCodes::Escape) &&
		!m_UiHost.BlocksGameplayKey(KeyCodes::Escape))
	{
		window->SetCursorLocked(!locked);
		window->SetCursorVisible(locked);
		m_PendingViewportFocus = true;
	}
	m_PlayPointerEscHeld = escape;
	m_PlayCaptureWindow = state->m_ViewportWindow;
}

void EditorLayer::CancelViewportNavigation(EditorViewportState& state)
{
	if (state.m_Viewport3DDragging == Viewport3DDrag::Orbit)
	{
		if (auto* window = m_Shell.WorkspaceNativeWindow(state.m_ViewportWindow); window && window->IsCursorLocked())
		{
			window->SetCursorLocked(false);
			if (window->IsFocused())
				window->SetCursorPosition(state.m_FlyAnchorMousePos.x, state.m_FlyAnchorMousePos.y);
			if (window == &Application::Get().GetWindow())
			{
				Wui::WuiRhiBackend::FeedMouseMove(state.m_FlyAnchorMousePos.x, state.m_FlyAnchorMousePos.y);
				Wui::WuiRhiBackend::ResetMouseState();
			}
		}
	}
	state.m_Viewport3DDragging = Viewport3DDrag::None;
	state.m_NavigationButton = -1;
}

void EditorLayer::NavigateViewport(Wui::WuiContext& ctx)
{
	auto* window = m_Shell.WorkspaceNativeWindow(m_ViewportWindow);
	if (!window || (IsPlaying() && IsCurrentGameViewport()) || m_ViewportTextActive ||
		m_ViewportPopupOpen || m_Shell.WorkspaceInputBlocked() || Wui::WuiTextFocus::Get().BlocksShortcuts() ||
		(!window->IsFocused() && !std::getenv("WLD_WINDOW_HIDDEN")))
	{
		CancelViewportNavigation(*this);
		return;
	}
	const auto& input = ctx.Input();
	if (m_Viewport3DDragging == Viewport3DDrag::None && m_ViewportHovered && !window->IsCursorLocked())
	{
		const bool space = ctx.IsKeyPressed(KeyCodes::Space);
		if (input.MouseClicked[1]) m_NavigationButton = 1;
		else if (input.MouseClicked[2]) m_NavigationButton = 2;
		else if (input.MouseClicked[0] && (space || input.Alt)) m_NavigationButton = 0;
		if (m_NavigationButton >= 0)
		{
			m_CommandViewport = m_BoundViewport;
			m_ViewportFocused = true;
			ctx.SetFocus(Wui::HashId("viewport"));
			const bool pan = m_NavigationButton == 2 || (m_NavigationButton == 0 && space) || m_EditorCamera3D.Is2DMode();
			m_Viewport3DDragging = pan ? Viewport3DDrag::Pan : Viewport3DDrag::Orbit;
			m_Viewport3DLastMouse = m_FlyAnchorMousePos = input.MousePos * m_ViewportScale;
			if (!pan)
			{
				window->SetCursorLocked(true);
				if (window == &Application::Get().GetWindow()) Wui::WuiRhiBackend::ResetMouseState();
			}
		}
	}
	const bool orbit = m_Viewport3DDragging == Viewport3DDrag::Orbit;
	if (input.Wheel != 0.0f && (m_ViewportHovered || orbit))
	{
		if (orbit)
		{
			m_FlySpeedScale = std::clamp(m_FlySpeedScale * (1.0f + input.Wheel * 0.15f), 0.1f, 10.0f);
			m_FlySpeedFeedbackTimer = 2.5f;
		}
		else m_EditorCamera3D.Dolly(-input.Wheel * 0.6f);
	}
	if (m_Viewport3DDragging == Viewport3DDrag::None) return;
	glm::vec2 pointer = input.MousePos * m_ViewportScale;
	const bool down = orbit ? Input::ReadWindowPointer(*window, m_NavigationButton, pointer.x, pointer.y)
		: input.MouseDown[m_NavigationButton];
	if (!down || m_CommandViewport != m_BoundViewport)
	{
		CancelViewportNavigation(*this);
		return;
	}
	const glm::vec2 delta = pointer - m_Viewport3DLastMouse;
	m_Viewport3DLastMouse = pointer;
	if (orbit)
	{
		constexpr float sensitivity = 0.18f;
		if (input.Alt) m_EditorCamera3D.Orbit(delta.x * sensitivity, delta.y * sensitivity);
		else m_EditorCamera3D.RotateInPlace(delta.x * sensitivity, delta.y * sensitivity);
	}
	else
	{
		const float height = std::max(1.0f, m_ViewportBounds[1].y - m_ViewportBounds[0].y);
		const float world = m_EditorCamera3D.IsOrthographic() ? m_EditorCamera3D.GetOrthographicSize()
			: 2.0f * m_EditorCamera3D.GetDistance() * std::tan(glm::radians(m_EditorCamera3D.GetFOV()) * 0.5f);
		const float units = kPanUnitsPerViewportHeight * world / (height * m_ViewportScale);
		m_EditorCamera3D.Pan(-delta.x * units, -delta.y * units);
	}
	const float step = 12.0f * m_FlySpeedScale * (input.Shift ? 2.5f : 1.0f) * m_LastDeltaSeconds;
	const float forward = (int(ctx.IsKeyPressed(KeyCodes::W)) - int(ctx.IsKeyPressed(KeyCodes::S))) * step;
	const float right = (int(ctx.IsKeyPressed(KeyCodes::D)) - int(ctx.IsKeyPressed(KeyCodes::A))) * step;
	const float up = (int(ctx.IsKeyPressed(KeyCodes::E)) - int(ctx.IsKeyPressed(KeyCodes::Q))) * step;
	if (orbit) m_EditorCamera3D.Fly(forward, right, up);
	else if (m_EditorCamera3D.Is2DMode()) m_EditorCamera3D.Pan(right, forward);
}

void EditorLayer::StopWorkspacePlay()
{
	if (IsPlaying() || IsSimulating()) SetSceneState(SceneState::Edit);
}

void EditorLayer::TogglePlay(){
		SetSceneState(m_SceneState == SceneState::Play ? SceneState::Edit : SceneState::Play);
	}


void EditorLayer::ToggleSimulate(){
		SetSceneState(m_SceneState == SceneState::Simulate ? SceneState::Edit : SceneState::Simulate);
	}


void EditorLayer::TogglePause(){
		if (m_SceneState == SceneState::Play || m_SceneState == SceneState::Simulate)
		{
			m_ScenePaused = !m_ScenePaused;
			if (Gameplay::GameApp* app = Gameplay::GameApp::TryGet())
				app->SetPaused(m_ScenePaused);
		}
	}

glm::vec2 EditorLayer::PhysicalViewportSize(glm::vec2 designSize) const{
	return designSize * m_ViewportScale;
}


void EditorLayer::SetViewportState(bool focused, bool hovered, glm::vec2 size, glm::vec2 bounds[2]){
		m_ViewportVisible = size.x > 0 && size.y > 0;
		m_ViewportFocused = focused;
		m_ViewportHovered = hovered;
		m_ViewportBounds[0] = bounds[0];
		m_ViewportBounds[1] = bounds[1];
		if (size.x > 0 && size.y > 0 && (m_ViewportSize.x != size.x || m_ViewportSize.y != size.y))
		{
			if (m_PendingViewportSize != size)
			{
				m_PendingViewportSize = size;
				m_ViewportResizeDelay = m_ViewportSize.x > 0 ? 0.1f : 0.0f;
			}
		}
		else if (m_PendingViewportSize != size && m_ViewportSize == size)
			m_PendingViewportSize = {};
		if (m_ViewportVisible)
		{
			m_EditorCamera.SetViewportSize(size.x, size.y);
			m_EditorCamera3D.SetViewportSize(static_cast<uint32_t>(size.x), static_cast<uint32_t>(size.y));
		}

	}


void EditorLayer::ResolveUnsavedModal(bool save){
		std::function<void()> action = std::move(m_PendingAction);
		m_PendingAction = nullptr;
		m_ShowUnsavedModal = false;
		if (ReviewingFields())
		{
			const bool saving = SavingAppliedFields();
			m_FieldDecision = FieldDecision::None;
			if (!save || m_FieldCount != m_Shell.PendingFields(m_FieldDocument)) return;
			if (saving)
			{
				if (m_FieldDocument == EditorShell::SceneEditKey(m_Document.GetScene().get()) &&
					!TrySave() && !m_Document.GetLastError().empty())
					ShowError(m_Document.GetLastError());
				return;
			}
			m_Shell.DiscardPendingFields(m_FieldDocument);
			if (action) action();
			return;
		}
		if (auto draft = std::move(m_PendingUiDraft))
		{
			std::string detail;
			const bool stale = draft->Revision() != m_PendingUiRevision;
			if (stale || !(save ? draft->Save(&detail) : draft->Discard(m_PendingUiRevision, &detail)))
			{
				ReviewUiDraft(*draft);
				if (!detail.empty()) WLD_CORE_WARN("[ui] {0}", detail);
				ShowError(stale ? Wui::Tr("panel.ui_designer.exit.stale", "The UI draft changed. Review it before closing.")
					: draft->HasConflicts() ? Wui::Tr("panel.ui_designer.exit.conflict", "Resolve the UI conflicts before closing.")
					: Wui::Tr("panel.ui_designer.exit.failed", "Could not save the UI draft. Review the source and file access."));
				return;
			}
		}
		else if (save && !TrySave())
		{
			if (m_Conflict.Open) m_Conflict.Resume = std::move(action);
			if (!m_Document.GetLastError().empty())
				WLD_CORE_ERROR("{0}", m_Document.GetLastError());
			return;
		}
		if (action)
			action();
	}


void EditorLayer::CancelUnsavedModal(){
		m_PendingAction = nullptr;
		m_ShowUnsavedModal = false;
		m_FieldDecision = FieldDecision::None;
		if (auto draft = std::move(m_PendingUiDraft)) ReviewUiDraft(*draft);
	}


bool EditorLayer::TrySave(){
		m_Document.ClearError();
		if (IsEditingPrefab()) return SavePrefab();
		if (m_Document.DiskChanged())
		{
			ReopenExternalScene();
			return false;
		}
		if (!m_Document.HasPath())
		{
			std::string path = FileDialogs::SaveFile("Level (*.wlevel)\0*.wlevel\0", {}, "wlevel");
			if (path.empty())
				return false;
			const bool saved = m_Document.SaveTo(std::filesystem::u8path(path));
			if (saved)
				RebaselineExternalSceneWatch();
			return saved;
		}
		const bool saved = m_Document.SaveTo(m_Document.GetPath());
		if (saved)
			RebaselineExternalSceneWatch();
		return saved;
	}

bool EditorLayer::OnKeyPressed(KeyPressedEvent& e){
		if (m_LauncherMode || m_Shell.WorkspaceInputBlocked() || m_WuiContext.IsTextInputActive())
			return false;
		if (IsPlaying() && e.GetKeyCode() != KeyCodes::F5 && e.GetKeyCode() != KeyCodes::F7) return false;
		if (IsFlyNavigating()) return false;
		if (e.GetRepeatCount() > 0)
			return false;

		bool control = Input::IsKeyPressed(KeyCodes::LeftControl) || Input::IsKeyPressed(KeyCodes::RightControl);
		bool shift = Input::IsKeyPressed(KeyCodes::LeftShift) || Input::IsKeyPressed(KeyCodes::RightShift);
		bool alt = Input::IsKeyPressed(KeyCodes::LeftAlt) || Input::IsKeyPressed(KeyCodes::RightAlt);

		if (Wui::WuiTextFocus::Get().Active())
		{
			if (control)
			{
				if (EditorPanel* panel = m_Shell.FocusedPanel())
				{
					if (panel->OnShortcut(e.GetKeyCode(), control, shift, alt))
						return true;
				}
			}
			return false;
		}
		if (Wui::WuiTextFocus::Get().BlocksKey(static_cast<uint32_t>(e.GetKeyCode())))
			return false;
		if (EditorPanel* panel = m_Shell.FocusedPanel())
		{
			if (dynamic_cast<ViewportPanel*>(panel) && FindViewportState(panel->Id()))
			{
				m_CommandViewport = panel->Id();
				BindViewportState(m_CommandViewport);
			}
			if (panel->OnShortcut(e.GetKeyCode(), control, shift, alt))
				return true;
		}

		if (!control && !shift && !alt)
		{
			if (e.GetKeyCode() == KeyCodes::KP7) { SetViewportViewpoint(World::ViewportViewpoint::Top); return true; }
			if (e.GetKeyCode() == KeyCodes::KP1) { SetViewportViewpoint(World::ViewportViewpoint::Front); return true; }
			if (e.GetKeyCode() == KeyCodes::KP3) { SetViewportViewpoint(World::ViewportViewpoint::Right); return true; }
			if (e.GetKeyCode() == KeyCodes::KP5) { ToggleViewportCamera3D(); return true; }
		}

		// The WUI frame dispatches scene history once to the surface which
		// owned the key edge. Never dispatch a second copy via native commands.
		if (control && (e.GetKeyCode() == KeyCodes::Z || e.GetKeyCode() == KeyCodes::Y)) return true;
		return m_Commands.HandleKey(e.GetKeyCode(), control, shift);
	}


glm::mat4 EditorLayer::EntityWorldMatrix(Entity entity){
		glm::mat4 world = entity.GetComponent<TransformComponent>().GetLocalMatrix();
		if (entity.HasComponent<WorldTransformComponent>())
			world = entity.GetComponent<WorldTransformComponent>().Matrix;
		return world;
	}


Entity EditorLayer::GetPreviewCameraEntity() const{
		if (!m_ActiveScene)
			return {};
		Entity selected = m_SelectedEntity;
		if (selected.IsValid() && selected.GetScene() == m_ActiveScene.get() &&
			selected.HasComponent<CameraComponent>() && selected.HasComponent<TransformComponent>())
			return selected;
		return {};
	}


void EditorLayer::RenderCameraPreview(){
		if (!m_ActiveScene || !m_SceneRenderer)
			return;
		Entity cameraEntity = GetPreviewCameraEntity();
		if (!cameraEntity.IsValid())
			return;
		if (!m_PreviewRenderer)
		{
			m_PreviewRenderer = CreateRef<SceneRenderer>();
			m_PreviewRenderer->Init();
			m_PreviewRenderer->OnResize(480, 270);
		}
		const Camera& camera = m_ActiveScene->GetCameraView(static_cast<entt::entity>(cameraEntity));
		const glm::mat4 world = EntityWorldMatrix(cameraEntity);
		SceneRendererOptions previewOptions = m_RendererOptions;
		previewOptions.ShowGrid = false;
		previewOptions.ShowSelectionOutline = false;
		previewOptions.ShowDebugColliders = false;
		previewOptions.ShowDebugLights = false;
		previewOptions.ShowNavMesh = false;
		previewOptions.ShowEditorWireframes = false;
		previewOptions.ShowWorldPartition = false;
		previewOptions.ShowOctreeBounds = false;
		previewOptions.ShowMeshletClusters = false;
		previewOptions.ShowPhysicsDebug = false;
		m_PreviewRenderer->BeginSecondaryScene(m_ActiveScene.get(), previewOptions, *m_SceneRenderer);
		m_PreviewRenderer->SubmitScene(camera, world);
		m_PreviewRenderer->EndScene();
	}


std::string EditorLayer::CameraPreviewLabel() const{
		Entity cameraEntity = GetPreviewCameraEntity();
		if (!cameraEntity.IsValid())
			return {};
		if (cameraEntity.HasComponent<TagComponent>())
		{
			const std::string& tag = StringPool::Get().NameOf(cameraEntity.GetComponent<TagComponent>().Tag);
			if (!tag.empty())
				return tag;
		}
		if (m_ActiveScene && cameraEntity == m_ActiveScene->GetPrimaryCameraEntity())
			return "(primary camera)";
		return "(camera)";
	}


Entity EditorLayer::GetEntityAtMousePosition(glm::vec2 viewportLocal){
		if (!m_HasRenderedScene || !m_ActiveScene || !m_SceneRenderer)
			return {};

		glm::vec2 viewportSizeAvail = { m_ViewportBounds[1].x - m_ViewportBounds[0].x, m_ViewportBounds[1].y - m_ViewportBounds[0].y };
		if (viewportSizeAvail.x <= 0.0f || viewportSizeAvail.y <= 0.0f)
			return {};

		const float scaleX = static_cast<float>(m_SceneRenderer->GetWidth()) / viewportSizeAvail.x;
		const float scaleY = static_cast<float>(m_SceneRenderer->GetHeight()) / viewportSizeAvail.y;
		const int mouseX = static_cast<int>(viewportLocal.x * scaleX);
		const int mouseY = static_cast<int>(viewportLocal.y * scaleY);

		int pixelData = -1;
		if (mouseX >= 0 && mouseY >= 0 && mouseX < (int)m_SceneRenderer->GetWidth() && mouseY < (int)m_SceneRenderer->GetHeight())
			pixelData = m_SceneRenderer->ReadEntityIdAt(mouseX, mouseY);
		if (std::getenv("WLD_TRACE_UI"))
			WLD_CORE_INFO("[ui] pick viewport=({0},{1}) texel=({2},{3}) -> id={4}",
				viewportLocal.x, viewportLocal.y, mouseX, mouseY, pixelData);

		Entity result = pixelData == -1 ? Entity() : Entity(m_ActiveScene.get(), (entt::entity)pixelData);

		if (result.IsValid() && !m_ActiveScene->IsPendingDestroy(result))
		{
			if (!m_SelectionFilter.CanSelectEntity(result, *m_ActiveScene))
			{
				if (std::getenv("WLD_TRACE_UI"))
					WLD_CORE_INFO("[ui] pick filtered out entity={0}", static_cast<uint32_t>(static_cast<entt::entity>(result)));
				return Entity{};
			}
			return result;
		}
		return Entity{};
	}


void EditorLayer::FocusOnSelectedEntity()
{
	glm::vec3 targetPos { 0.0f, 0.0f, 0.0f };
	float targetDistance = 10.0f;

	if (m_SelectedEntity.IsValid() && m_SelectedEntity.HasComponent<TransformComponent>())
	{
		targetPos = glm::vec3(EntityWorldMatrix(m_SelectedEntity)[3]);

		if (m_SelectedEntity.HasComponent<TerrainComponent>())
		{
			const auto& comp = m_SelectedEntity.GetComponent<TerrainComponent>();
			auto terrainData = TerrainRenderer::GetOrCreateTerrainData(comp.TerrainAsset, comp.CellSize, comp.HeightScale);
			const float widthWorld = terrainData && terrainData->GetWidth() > 1
				? static_cast<float>(terrainData->GetWidth() - 1) * comp.CellSize
				: static_cast<float>(std::max(16u, comp.ChunkResolution)) * comp.CellSize;
			const float heightWorld = terrainData && terrainData->GetHeight() > 1
				? static_cast<float>(terrainData->GetHeight() - 1) * comp.CellSize
				: widthWorld;
			const float extent = std::max(widthWorld, heightWorld);
			targetPos += glm::vec3(widthWorld * 0.5f, std::min(12.0f, extent * 0.15f), heightWorld * 0.5f);
			targetDistance = std::clamp(extent * 0.72f, 18.0f, 180.0f);
			m_EditorCamera3D.SetYawPitch(180.0f, 26.0f);
		}
		else if (m_SelectedEntity.HasComponent<MeshRendererComponent>())
			targetDistance = 5.0f;
		else if (m_SelectedEntity.HasComponent<CameraComponent>())
			targetDistance = 6.0f;
		else
			targetDistance = 4.0f;
	}

	m_EditorCamera3D.FocusOn(targetPos, targetDistance);
	m_EditorCamera.SetFocalPoint(targetPos);
	m_EditorCamera.SetOrthographicSize(targetDistance * 1.5f);
}

}
