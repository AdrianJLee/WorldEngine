#pragma once

#include <cstddef>
#include "World.h"
#include "World/Gameplay/Runtime/GameHost.h"
#include "World/Events/KeyEvent.h"
#include "World/Events/ApplicationEvent.h"
#include "World/Renderer/SceneRenderer.h"
#include "World/Asset/ScenePrefetch.h"
#include "World/Renderer/EditorCamera3D.h"
#include "World/Renderer/AssetHotReload.h"
#include "World/Script/Runtime/ScriptFileWatch.h"
#include "World/Modules/GameModuleReload.h"
#include "Document/EditorDocument.h"
#include "Core/EditorCooker.h"
#include "World/UI/UiHost.h"
#include "World/Command/CommandHistory.h"
#include "World/Scene/SelectionFilter.h"
#include "World/WUI/WuiCommand.h"
#include "World/WUI/WuiGizmo.h"
#include "WUI/Shell/EditorShell.h"
#include "WUI/Common/EditorViewportState.h"
#include <map>
#include "WUI/UiDocumentSession.h"
#include "App/NetworkPlaySession.h"
#include "AiControl/AiControlServer.h"
#include "Build/ProjectBuildRunner.h"
#include "HotReload/EditorHotReloadHost.h"
#include <atomic>
#include <chrono>
#include <filesystem>
#include <functional>
#include <future>
#include <string>
#include <thread>
#include <unordered_set>
#include <vector>
namespace World
{
	// Script hot reload operates on components by reference (defined in Scene/Components.h).
	namespace Plugins { class PluginManager; }
	// Two-phase plugin hot reload result contract (defined in World/Plugins/PluginReload.h).
	namespace Plugins { struct PluginReloadResult; }

	class LauncherBootScope
	{
	public:
		LauncherBootScope();
		~LauncherBootScope();
		LauncherBootScope(const LauncherBootScope&) = delete;
		LauncherBootScope& operator=(const LauncherBootScope&) = delete;
	private:
		std::filesystem::path m_PreviousWorkingDirectory;
	};

	class EditorLayer : public Layer, private EditorViewportState
	{
	public:
		explicit EditorLayer(bool projectExplicit = false, bool launcherMode = false);
		virtual ~EditorLayer();
		virtual void OnAttach() override;
		virtual void OnDetach() override;
		virtual void OnUpdate(Timestep ts) override;
		virtual void OnUiFrame() override;
		virtual void OnEvent(Event& event) override;
		NetworkPlaySession& NetworkPlay() { return m_NetworkPlay; }

		void NewScene();
		void OpenScene();
		void OpenScene(const std::filesystem::path& path);
		bool SaveScene();
// ----------------------------------------------------------------------------
		void OpenPrefab(const std::string& logicalPath);
		void OpenPrefabWindow(const std::string& logicalPath);
		bool SavePrefab();
		void ClosePrefab();
		bool IsEditingPrefab() const { return !m_PrefabEditLogical.empty(); }
		const std::string& PrefabEditLogical() const { return m_PrefabEditLogical; }
		// Instantiates prefab into current scene at origin; selects root and marks dirty on success.
		bool InstantiatePrefabAsset(const std::string& logicalPath, std::string* message = nullptr, uint64_t parentId = 0);
// ----------------------------------------------------------------------------
		struct PrefabCreateResult
		{
			std::string LogicalPath;
			uint32_t EntityCount = 0;
			bool Overwrote = false;
		};
		bool CreatePrefabFromSelection(Entity root, const std::string& logicalPath, bool overwrite,
			std::string* message = nullptr, PrefabCreateResult* result = nullptr);
// ----------------------------------------------------------------------------
		bool PrefabInstanceInfo(Entity entity, std::string* sourcePath, size_t* overrideCount, Entity* root);
		bool PrefabInstanceRevert(Entity root, std::string* message = nullptr);
		bool PrefabInstanceApply(Entity root, std::string* message = nullptr);
		bool PrefabInstanceUnpack(Entity root, std::string* message = nullptr);
// ----------------------------------------------------------------------------
		bool AssignMaterialToEntity(Entity entity, const std::string& logicalPath,
			std::string* message = nullptr, std::string* outPreviousPath = nullptr);
		bool AssignMaterialToSelection(const std::string& logicalPath, Entity* outEntity,
			std::string* outPreviousPath, std::string* message = nullptr);
		void StartCookingAction();
		Editor::CookPreview& PendingCook() { return m_CookPreview; }
		void ConfirmCooking();
		void GenerateLuaStubsAction();
		void CloseAction();
		void DuplicateSelectedEntity();
		// Requests RHI backend switch; rebuilds GPU resources safely at start of next frame.
		void ApplyRendererChange(const std::string& name);
		void RelaunchWithProject(const std::filesystem::path& projectRoot);

// ----------------------------------------------------------------------------
		bool ShowProjectLauncher() const { return m_ShowProjectLauncher; }
		bool IsLauncherMode() const { return m_LauncherMode; }
		bool IsAiControlListening(int port) const
		{
			return m_AiServer && m_AiServer->Running() && m_AiServer->Port() == port;
		}
		void RequestLauncherExit();
		void DismissProjectLauncher();
		void LaunchProjectRuntime(const std::filesystem::path& projectRoot);

// ----------------------------------------------------------------------------
		Ref<Scene> GetActiveScene() const { return m_ActiveScene; }
		std::size_t PendingAssetLoads() const;
		std::string DescribeAssetLoads() const;
		EditorDocument& GetDocument() { return m_Document; }
		std::string OpenDocumentLogicalPath() const { return CurrentDocumentLogicalPath(); }
		std::string OpenLevelPath() const
		{
			return m_SuspendedSceneDocument ? m_SuspendedSceneDocument->GetPath().generic_u8string() : CurrentDocumentLogicalPath();
		}

// ----------------------------------------------------------------------------
		bool GetEditableDataLayers(std::vector<Level::DataLayerDefinition>* out) const;
		bool ApplyDataLayers(const std::vector<Level::DataLayerDefinition>& layers, std::string* message);
		Entity GetSelectedEntity() const { return m_SelectedEntity; }
		void SetSelectedEntity(Entity entity) { m_SelectedEntity = entity; }
		EditorCamera& GetEditorCamera() { return m_EditorCamera; }
		EditorCamera3D& GetEditorCamera3D() { return m_EditorCamera3D; }
		World::ViewportProjection GetViewportProjection() const { return m_EditorCamera3D.GetProjection(); }
		void SetViewportProjection(World::ViewportProjection proj) { m_EditorCamera3D.SetProjection(proj); }
		World::ViewportViewpoint GetViewportViewpoint() const { return m_EditorCamera3D.GetViewpoint(); }
		void SetViewportViewpoint(World::ViewportViewpoint vp) { m_EditorCamera3D.SetViewpoint(vp); }
		bool IsViewportCamera3D() const { return m_EditorCamera3D.GetProjection() == World::ViewportProjection::Perspective; }
		void ToggleViewportCamera3D();
		void FocusOnSelectedEntity();
		float GetFlySpeedScale() const { return m_FlySpeedScale; }
		float GetFlySpeedTimer() const { return m_FlySpeedFeedbackTimer; }
		bool IsFlyNavigating() const { return m_Viewport3DDragging == Viewport3DDrag::Orbit; }
		bool IsReferenceGridEnabled() const { return m_ShowReferenceGrid; }
		void SetReferenceGridEnabled(bool enabled) { m_ShowReferenceGrid = enabled; }
		Ref<SceneRenderer>& GetSceneRenderer() { return m_SceneRenderer; }
		uint64_t GetCameraPreviewTextureId() const { return m_PreviewTextureId; }
		bool IsCameraPreviewEnabled() const { return m_CameraPreviewEnabled; }
		void ToggleCameraPreview() { m_CameraPreviewEnabled = !m_CameraPreviewEnabled; }
		std::string CameraPreviewLabel() const;
		Gameplay::SaveService* GetSaveService() { return m_SaveService.get(); }
		bool IsPlaying() const { return m_SceneState == SceneState::Play; }
		bool IsSimulating() const { return m_SceneState == SceneState::Simulate; }
		bool IsPaused() const { return m_ScenePaused; }
		void BeginWorkspaceViewport(const std::string& id, Wui::WuiContext& ctx);
		void EndWorkspaceViewport();
		// Call once for committed cross-window moves, before retiring the
		// source hosts. The view IDs, renderers and Play session stay live.
		void PrepareWorkspaceTransfer(const std::vector<std::string>& ids);
		void ForgetWorkspaceViewport(const std::string& id);
		bool IsPlayInputViewport(const std::string& id) const;
		bool IsCurrentGameViewport() const;
		bool IsWorkspaceGameView(const std::string& id) const
		{ return (IsPlaying() || IsSimulating()) && !id.empty() && m_GameViewport == id; }
		bool GameOwnsWorkspaceKeyboard(const std::string& key) const
		{ return m_GameUiRouted && m_GameUiOwnsKeyboard && m_UiHost.WindowKey() == key; }
		void TransferPlayInput(const std::string& id);
		void StopWorkspacePlay();
		void TogglePlay();
		void ToggleSimulate();
		void TogglePause();
		void SetGizmoOperation(Wui::GizmoOperation operation) { m_CurrentGizmoOperation = operation; }
		bool Is2DMode() const { return m_EditorCamera3D.Is2DMode(); }
		void Set2DMode(bool enabled) { m_EditorCamera3D.Set2DMode(enabled); }
		bool IsEditingCollider() const { return m_IsEditingCollider; }
		void SetEditingCollider(bool editing) { m_IsEditingCollider = editing; }
		Wui::GizmoOperation GetGizmoOperation() const { return m_CurrentGizmoOperation; }
		EditorToolMode GetEditorToolMode() const { return m_EditorToolMode; }
		void SetEditorToolMode(EditorToolMode mode);
		bool IsPixelSnapEnabled() const { return m_PixelSnapEnabled; }
		void SetPixelSnapEnabled(bool enabled) { m_PixelSnapEnabled = enabled; }
		float GetPixelSnapPpu() const { return m_PixelSnapPpu; }
		void SetPixelSnapPpu(float ppu) { m_PixelSnapPpu = ppu > 0.0f ? ppu : 16.0f; }
		Entity PickEntityAt(glm::vec2 viewportLocal) { return GetEntityAtMousePosition(viewportLocal); }
		uint64_t GetIconId(int index) const;
		uint32_t TextureEpoch() const { return m_TextureEpoch; }
		uint64_t GetSceneTextureId() const { return m_SceneTextureId; }
		void SetViewportState(bool focused, bool hovered, glm::vec2 size, glm::vec2 bounds[2]);
		glm::vec2 GetViewportSize() const { return m_ViewportSize; }
		void MarkDocumentDirty() { if (m_SceneState == SceneState::Edit && m_ActiveScene == m_Document.GetScene()) m_Document.MarkDirty(); }

// ----------------------------------------------------------------------------
		bool& ShowUnsavedModal() { return m_ShowUnsavedModal; }
		bool ConfirmUiDocumentClose(const UiDocumentSession::Ptr& draft, std::function<void()> resume);
		const UiDocumentSession* PendingUiDraft() const { return m_PendingUiDraft.get(); }
		bool ReviewingFields() const { return m_FieldDecision != FieldDecision::None; }
		bool SavingAppliedFields() const { return m_FieldDecision == FieldDecision::Save; }
		bool& ShowErrorModal() { return m_ShowErrorModal; }
		std::string& ErrorText() { return m_ErrorText; }
		enum class SceneLoadPhase : uint8_t
		{
			Idle = 0,
			ReadingFiles,
			InstantiatingEntities,
			PrefetchingAssets
		};
		struct SceneLoadStatus
		{
			bool Active = false;
			SceneLoadPhase Phase = SceneLoadPhase::Idle;
			std::string LevelName;
			std::string StageText;
			float Progress = 0.0f;
			size_t DoneCount = 0;
			size_t TotalCount = 0;
		};
		bool IsLoadingScene() const { return m_SceneLoad.Active; }
		const SceneLoadStatus& GetSceneLoadStatus() const { return m_SceneLoadStatus; }
		bool& ShowCookingProgress() { return m_ShowCookingProgress; }
		bool CookingFinished() const { return m_CookingFinished.load(std::memory_order_acquire); }
		bool CookingSucceeded() const { return m_CookingSucceeded; }
		const std::string& CookingError() const { return m_CookingError; }
		void ResolveUnsavedModal(bool save);
		void CancelUnsavedModal();
		bool HasRenderedScene() const { return m_HasRenderedScene; }
		void ExportOperationLog();
		void CaptureScreenSequence();
		void DrawPlayModeGameUi(Wui::WuiContext& ctx, const Wui::WuiInputState& input);
		Wui::WuiCommandRegistry& Commands() { return m_Commands; }
		CommandHistory& GetCommandHistory() { return m_CommandHistory; }
		const CommandHistory& GetCommandHistory() const { return m_CommandHistory; }
		SelectionFilter& GetSelectionFilter() { return m_SelectionFilter; }
		const SelectionFilter& GetSelectionFilter() const { return m_SelectionFilter; }

// ----------------------------------------------------------------------------


// ----------------------------------------------------------------------------
		bool ScriptsReloadInstance(entt::entity handle, std::string* message = nullptr);
		bool ScriptsOpenExternal(const std::string& logicalPath, std::string* message = nullptr);
// ----------------------------------------------------------------------------
		// `[vsopen] file=<abs> devenv=<abs> mode=<dte|dte-match|cmake|solution|file|shell>`
		bool OpenInVisualStudio(const std::filesystem::path& absPath, std::string* message = nullptr);
		bool ScriptsCreateFromTemplate(std::string& outLogicalPath, std::string* message = nullptr);

// ----------------------------------------------------------------------------
		//
		//   File ▸ Reload C++ Module / AI `module.reload`:
		enum class CppModuleState
		{
			Loaded,
			Unloaded,
			Reloading,
			RolledBack,
		};
		struct CppModuleStatus
		{
			CppModuleState State = CppModuleState::Unloaded;
			bool Ok = false;
			bool RolledBack = false;
			uint32_t AbiVersion = 0;
			size_t InstancesDrained = 0;
			size_t InstancesRestored = 0;
			std::string ModulePath;
			std::string Message;
			std::vector<std::string> Diagnostics;
			uint64_t Sequence = 0;
		};
		const CppModuleStatus& GetCppModuleStatus() const { return m_CppModuleStatus; }
		const char* CppModuleStateName() const;
		std::string CppModuleStatusJson() const;
		bool ReloadCppModule(std::string* message = nullptr);
		bool UnloadCppModule(std::string* message = nullptr);
		// ---- HOTR-P3-T7(P3-a):File ▸ Build & Reload C++ Module / AI `module.build_reload` ----
		bool BuildAndReloadCppModule(std::string* message = nullptr);
		const Editor::ProjectBuildRunner& ProjectBuild() const { return m_ProjectBuildRunner; }
		bool IsCppModuleLoaded() const;

// ----------------------------------------------------------------------------
		Plugins::PluginManager* GetPluginManager() const { return m_PluginManager.get(); }
		bool IsPluginDisabled(const std::string& id) const;
		bool PluginRestartPending(const std::string& id) const;
		bool SetPluginEnabled(const std::string& id, bool enabled, std::string* message = nullptr);
		std::string PluginLoadError(const std::string& id) const;
// ----------------------------------------------------------------------------
		bool UnloadPlugin(const std::string& id, std::string* message = nullptr);
		bool ReloadPlugin(const std::string& id, Plugins::PluginReloadResult* result = nullptr,
			std::string* message = nullptr);

// ----------------------------------------------------------------------------
		bool StartPluginBuildAndReload(const std::string& id, std::string* message = nullptr);

// ----------------------------------------------------------------------------
		bool ExternalSceneChanged() const { return m_ExternalSceneChanged; }
		bool ExternalConflictOpen() const { return m_Conflict.Open; }
		void ReopenExternalScene();
		bool DrawExternalConflict(Wui::WuiContext& ctx, const Wui::WuiTheme& theme);

// ----------------------------------------------------------------------------
		bool InstantiateModelFile(const std::string& logicalPath, std::string* message = nullptr);
		bool ImportModelFile(const std::string& sourcePath, std::string* message = nullptr,
			std::string* outLogicalModel = nullptr, const std::string& destinationLogicalDir = std::string());
		bool StartImportModelFileAsync(const std::string& sourcePath,
			const std::string& destinationLogicalDir = std::string(),
			const std::filesystem::path& outputRoot = std::filesystem::path(),
			bool engineContent = false,
			std::string* message = nullptr,
			bool removeSourceOnSuccess = false);
		void ImportModelDialog();

		bool OnKeyPressed(KeyPressedEvent& e);
		bool OnWindowClose(WindowCloseEvent& e);

	private:
		enum class SceneState
		{
			Edit = 0, Play = 1, Simulate = 2
		};
	private:
		EditorViewportState* FindViewportState(const std::string& id);
		void BindViewportState(const std::string& id);
		void PrepareWorkspaceViewports(Timestep ts);
		void RenderWorkspaceViewports();
		bool RenderBoundViewport(const SceneRenderer* source);
		void ReleaseViewportResources(EditorViewportState& state);
		void ReleaseRetiredViewports();
		void ResizeSceneForViewport(const EditorViewportState& state);
		void NavigateViewport(Wui::WuiContext& ctx);
		void CancelViewportNavigation(EditorViewportState& state);
		void ReleasePlayCapture();
		void UpdatePlayInput();
		void ResetViewportScene();
		Entity GetEntityAtMousePosition(glm::vec2 viewportLocal);
		glm::vec2 PhysicalViewportSize(glm::vec2 designSize) const;
		Entity GetPreviewCameraEntity() const;
		void RenderCameraPreview();
		static glm::mat4 EntityWorldMatrix(Entity entity);

		struct ViewportSceneCamera
		{
			const Camera* CameraPtr = nullptr;
			glm::mat4 Transform { 1.0f };
		};
		ViewportSceneCamera ResolveViewportSceneCamera();

		void SetSceneState(SceneState state);
		void UpdateSceneContext(Ref<Scene> scene);
		void PollScriptHotReload(float deltaSeconds);
		void PollAssetHotReload(float deltaSeconds);
		void PollPrefabHotReload(float deltaSeconds);
		void PollAsyncModelImports();
		void WaitForPendingModelImports();
		void ApplyPendingPrefabChanges();
		void RebaselineExternalSceneWatch();
		void MaybeAutoReloadExternalScene();
		void CaptureSceneReopenSnapshot();
		void RestoreSceneReopenSnapshot();
		bool SceneAutoReloadEnabled() const;
		std::string CurrentDocumentLogicalPath() const;
		void DoNewScene();
		void DoOpenScene(const std::filesystem::path& path);
		void BeginAsyncOpenScene(const std::filesystem::path& path);
		void TickAsyncOpenScene();
		void FocusCameraOnLoadedScene(bool wasPendingReopen);
		void DoOpenPrefab(const std::string& logicalPath);
		bool TrySave();
		bool ConfirmPendingFields(uint64_t document, bool save, std::function<void()> action);
		void RequestAction(std::function<void()> action);
		void RequestProjectExit(std::function<void()> action);
		void ReviewUiDraft(const UiDocumentSession& draft);
		void ProcessPendingRendererChange();
		void RestartForRendererChange();
		void DoRelaunchWithProject(const std::filesystem::path& projectRoot);
		void RegisterUiTextures();
		void LoadIconTextures();
		void ShowError(const std::string& message);
		void StartCooking(const std::string& target);
		void PublishCppModuleResult(const Modules::GameModuleReloadResult& result,
			CppModuleState state, bool ok);
		void PollCppModuleBuild();
		void PollPluginBuild();
		void CaptureFrameIfRequested();
		void RunHierarchyClickCheck();
		void RunPickCheck();
	private:
		// The bound view occupies the inherited state. Its map slot stays empty
		// while bound so the single-view API and all command clients see one state.
		std::map<std::string, EditorViewportState> m_WorkspaceViewports;
		std::vector<EditorViewportState> m_RetiredViewports;
		std::string m_BoundViewport = "view";
		std::string m_CommandViewport = "view";
		std::string m_GameViewport;
		std::string m_PlayInputViewport;
		std::string m_PlayCaptureWindow;
		Wui::WuiContext* m_DrawingViewportContext = nullptr;
		Entity m_LinkedSelection;
		bool m_PlayInputEnabled = false;
		bool m_PlayPointerEnabled = false;
		bool m_GameUiDrawn = false;
		std::unique_ptr<Gameplay::SaveService> m_SaveService;
		SceneRendererOptions m_RendererOptions;
		bool m_GameModuleLoaded = false;
		CppModuleStatus m_CppModuleStatus;
		Editor::ProjectBuildRunner m_ProjectBuildRunner;
		bool m_CppBuildReloadPending = false;
		bool m_PluginBuildPending = false;
		std::string m_PluginBuildPluginId;

// ----------------------------------------------------------------------------
		std::unique_ptr<Plugins::PluginManager> m_PluginManager;
		std::set<std::string> m_DisabledPlugins;
		std::set<std::string> m_DisabledPluginsAtLoad;
		std::filesystem::path m_PluginDisabledListPath;
		std::map<std::string, std::string> m_PluginLoadErrors;
		void InitPlugins();
		void ShutdownPlugins();
		void LoadDisabledPluginList();
		bool SaveDisabledPluginList(std::string* error) const;
		void ProcessPluginReloadRequests();

		Ref<Scene> m_ActiveScene;
		Ref<Scene> m_RuntimeScene;
		Gameplay::GameHost m_PlayHost;
		EditorDocument m_Document;

		bool m_PendingViewportFocus = false;
		bool m_PlayPointerEscHeld = false;
		double m_AssetHotReloadAccum = 0.0;
		float m_LastDeltaSeconds = 0.0f;

		EditorToolMode m_EditorToolMode = EditorToolMode::Select;
		EditorToolMode m_ToolModeBeforePlay = EditorToolMode::Select;


		Rhi::Handle<Rhi::Texture> m_IconPlay, m_IconStop;
		Rhi::Handle<Rhi::Texture> m_IconPause, m_IconContinue;


		SceneState m_SceneState = SceneState::Edit;
		bool m_ScenePaused = false;

		Rhi::Handle<Rhi::Texture> m_IconSimulate, m_IconSimulateStop;
		Rhi::Handle<Rhi::Texture> m_IconSimulatePause, m_IconSimulateContinue;

		struct SceneLoadTask
		{
			bool Active = false;
			bool IsSingleFile = false;
			SceneLoadPhase Phase = SceneLoadPhase::Idle;
			std::filesystem::path Path;
			std::shared_ptr<Level::LevelPackage> Package;
			Level::LevelPackage::InstantiateState InstState;
			std::thread Thread;
			std::atomic<bool> ReadFinished { false };
			bool ReadOk = false;
			std::string ReadError;
			std::atomic<size_t> FilesDone { 0 };
			std::atomic<size_t> FilesTotal { 0 };
			std::vector<PathId> WarmupMeshes;
			size_t WarmupCursor = 0;
			std::vector<PathId> WarmupMaterials;
			size_t MaterialCursor = 0;
			std::unordered_set<uint32_t> SeenMaterials;
			std::unordered_set<std::string> SeenTextures;
			std::vector<SceneMeshletPrefetchTarget> WarmupMeshlets;
			size_t MeshletCursor = 0;
			std::future<void> MeshletFuture;
			bool MeshletBuildRunning = false;
			bool RendererWarmedUp = false;
			size_t InitialAssetTotal = 0;
		};
		SceneLoadTask m_SceneLoad;
		SceneLoadStatus m_SceneLoadStatus;

		bool m_ShowCookingProgress = false;    // Whether cooking progress modal is visible
		struct AsyncModelImportResult
		{
			bool Success = false;
			bool EngineContent = false;
			bool RemoveSourceOnSuccess = false;
			std::filesystem::path SourceFile;
			std::filesystem::path OutputRoot;
			std::string LogicalModel;
			std::vector<std::string> MaterialPaths;
			std::vector<std::string> TexturePaths;
			std::string Message;
		};
		struct PendingModelImport
		{
			std::string Key;
			std::future<AsyncModelImportResult> Future;
		};
		std::vector<PendingModelImport> m_PendingModelImports;
		std::atomic<bool> m_CookingFinished = false; // Cooking completion flag
		std::thread m_CookingThread;
		// Published by m_CookingFinished; the UI reads these only after completion.
		bool m_CookingSucceeded = false;
		std::string m_CookingError;

		// Unsaved changes confirmation and error notices
		std::function<void()> m_PendingAction;
		UiDocumentSession::Ptr m_PendingUiDraft;
		enum class FieldDecision { None, Save, Leave };
		FieldDecision m_FieldDecision = FieldDecision::None;
		uint64_t m_FieldDocument = 0;
		size_t m_FieldCount = 0;
		uint64_t m_PendingUiRevision = 0;
		bool m_ShowUnsavedModal = false;
		bool m_ShowErrorModal = false;
		std::string m_ErrorText;

		// Gizmo drag snapshot used for marking document dirty.
		bool m_GizmoDragging = false;
		TransformComponent m_GizmoDragBefore;

		CommandHistory m_CommandHistory;
		Wui::WuiCommandRegistry m_Commands;
		NetworkPlaySession m_NetworkPlay;
		EditorShell m_Shell;
		UiHost m_UiHost;
		UiPlatformInputSampler m_UiInputSampler;
		Wui::WuiInputState m_GameUiInput;
		Wui::WuiInputState m_UnclaimedUiInput;
		bool m_GameUiRouted = false;
		bool m_GameUiOwnsKeyboard = false;
		bool m_ProjectExplicit = false;
		bool m_LauncherMode = false;
		bool m_LauncherExitLogged = false;
		// Launcher modal visibility (dismissed via DismissProjectLauncher).
		bool m_ShowProjectLauncher = false;
		bool m_PendingAutoOpenRecent = false;
		std::filesystem::path m_PendingAutoOpenProject;
		std::unique_ptr<Editor::AiControlServer> m_AiServer;
		// Command dispatch: executes on main thread, returning text output or error.
		bool ExecuteAiCommand(const std::string& cmd, const std::map<std::string, std::string>& args,
			std::string& result, std::string& error);
		void EnsureAiCommandsRegistered();
		std::string DescribeAiScene() const;
		void StartAiRecording(const std::string& path);
		size_t StopAiRecording();
		void AiRecordCommand(const std::string& cmd, const std::map<std::string, std::string>& args);
		std::string m_AiRecordPath;
		size_t m_AiRecordCount = 0;
		ScriptFileWatch m_ScriptWatch;
		std::vector<std::string> m_WatchedScriptPaths;
		std::vector<std::string> m_PendingScriptReloads;
		Scene* m_ScriptWatchScene = nullptr;
		AssetFileWatch m_SceneWatch;
		std::string m_WatchedSceneLogicalPath;
		struct LogicalPathCache
		{
			std::filesystem::path Document, AssetRoot;
			std::string Logical;
			std::chrono::steady_clock::time_point NextCheck {};
		};
		mutable LogicalPathCache m_LogicalPathCache;
		AssetFileWatch m_PrefabWatch;
		std::vector<std::string> m_PendingPrefabReloads;
		std::string m_PrefabEditLogical;
		std::unique_ptr<EditorDocument> m_SuspendedSceneDocument;
		CommandHistory m_SuspendedSceneHistory;
		Entity m_SuspendedSceneSelection;
		Editor::CookPreview m_CookPreview;
		std::filesystem::path m_SceneBeforePrefab;
		bool m_HadSceneBeforePrefab = false;
		bool m_ExternalSceneChanged = false;
		struct ExternalConflict
		{
			enum class Decision { Compare, Load, Overwrite } Confirm = Decision::Compare;
			std::unique_ptr<EditorDocument> Disk;
			std::filesystem::path Path;
			std::string Version, Status;
			std::vector<EditorDocument::Difference> Rows;
			std::function<void()> Resume;
			uint64_t Revision = 0;
			float Scroll = 0;
			bool Open = false;
		};
		ExternalConflict m_Conflict;
		struct SceneReopenSnapshot
		{
			bool Pending = false;
			bool HasSelection = false;
			UUID SelectionUUID {};
			bool Viewport3D = false;
			glm::vec3 CameraTarget { 0.0f };
			float CameraDistance = 0.0f;
			float CameraYaw = 0.0f;
			float CameraPitch = 0.0f;
			float Camera2DDistance = 0.0f;
		};
		SceneReopenSnapshot m_PendingSceneReopen;
		Editor::EditorHotReloadHost m_HotReloadHost;
		Wui::WuiContext m_WuiContext;
		uint64_t m_WuiPresentationCount = 0;
		bool m_WuiAwaitingPresent = false;
		bool m_RendererChangePending = false;
		std::string m_RendererChangeName;
		uint64_t m_IconIds[8] = {};
		uint32_t m_TextureEpoch = 0;
		uint32_t m_UiTextureGeneration = 0;
		int m_DevClickFramesAfterPlay = -1;
		int m_DevClickPlayFrames = 0;
		int m_DevClickVerifyCountdown = -1;
		int m_DevPickFrames = -1;
		int m_DevPickFrameCount = 0;
		bool m_DevPickSelfTest = false;
		std::vector<glm::vec2> m_DevPickPoints;
	};

}
