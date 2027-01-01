#pragma once

#include "WUI/Panels/ContentBrowserPanel.h"
#include "WUI/Panels/HierarchyPanel.h"
#include "WUI/Panels/InputMapPanel.h"
#include "WUI/Panels/PropertiesPanel.h"
#include "WUI/Panels/ProfilerPanel.h"
#include "WUI/Panels/ReadoutPanels.h"
#include "WUI/Panels/SavePanel.h"
#include "WUI/Panels/LevelPanel.h"
#include "WUI/Panels/DataLayersPanel.h"
#include "WUI/Panels/MaterialEditorPanel.h"
#include "WUI/Panels/TextureSettingsPanel.h"
#include "WUI/Panels/ScriptEditorPanel.h"
#include "WUI/Panels/ScriptsPanel.h"
#include "WUI/Panels/ViewportPanel.h"
#include "WUI/Panels/WindowsPanel.h"
#include "WUI/Panels/AttachSlotPanel.h"
#include "WUI/Panels/PluginsPanel.h"
#include "WUI/Panels/PluginPanel.h"
#include "WUI/Panels/UiDesignerPanel.h"
#include "WUI/Panels/SpriteAtlasEditorPanel.h"
#include "WUI/Panels/SpriteAnimationEditorPanel.h"
#include "WUI/Panels/TilemapEditorPanel.h"
#include "WUI/Panels/RuleTileEditorPanel.h"
#include "WUI/Panels/PhysicsMaterialEditorPanel.h"
#include "WUI/Panels/ParticleEditorPanel.h"
#include "WUI/Panels/SoundEventEditorPanel.h"
#include "WUI/Panels/CurveEditorPanel.h"
#include "WUI/Panels/AnimGraphPanel.h"
#include "WUI/Panels/BehaviorTreeEditorPanel.h"
#include "WUI/Modals/AssetPickerModal.h"
#include "WUI/Shell/PluginEditorHost.h"
#include "WUI/Shell/FloatWindowHost.h"
#include "WUI/Shell/WorkspaceDisplays.h"
#include "WUI/Shell/WorkspaceNativeDrag.h"
#include <map>
#include "Project/ProjectLauncher.h"
#include "Project/ProjectScaffolder.h"
#include "Project/PluginScaffolder.h"

#include "World/WUI/WuiContext.h"
#include "World/WUI/WuiDock.h"
#include "World/WUI/WuiWidgets.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

namespace World
{
	class EditorLayer;
	class PrefabPanel;
	namespace Plugins { class PluginManager; }

	// Editor shell: docking layout, menu bar, modals, and panel registry.
	// Functional panels reside in Panels/; the shell drives rendering and host capabilities.
	class EditorShell : public ViewportHost
	{
	public:
		// Launcher mode: renders project launcher page without docking layout or menus.
		explicit EditorShell(EditorLayer& editor, bool launcherMode = false);
		~EditorShell();
		EditorPanel* FindEditorPanel(const std::string& id) const;
		PrefabPanel* PrefabPanelById(const std::string& panelId) const;
		bool HasAssetDraft(const std::string& path) const override;
		bool IsSceneDirty() const override;
		uint64_t SceneDocumentRevision() const override;
		bool SaveOpenScene() override;
		void DrawCookConfirmation(Wui::WuiContext& ctx);
		void OnRender(Wui::WuiContext& ctx);
		// After the main backend consumed all recorded image references.
		void FinishMainWorkspaceFrame();
		Window* WorkspaceNativeWindow(const std::string& windowKey) const;
		bool PeekWorkspaceInput(const std::string& windowKey, Wui::WuiInputState& out, glm::vec2 viewport, bool focused);
		bool WorkspaceInputBlocked() const;
		void RenderAuxiliaryWorkspaces(Wui::WuiContext& ctx);
		bool CloseInitialWorkspace();
		bool MatchesWindowGeneration(const std::string& key, const std::string& generation) const;
		void SetWorkspaceAssetOrigin(const std::string& panel) { m_AssetOrigin = panel; }
		void ReleaseWorkspacePresentation();
		bool WorkspaceCommand(const std::string& op, const std::string& panel, const std::string& destination,
			std::string* result = nullptr);
		// Releases floating windows before shutdown; must be called before RHI destruction.
		void ReleaseIndependentWindows();
// ----------------------------------------------------------------------------
		// Opens or closes a panel; reuses hidden windows where applicable.
		bool AiTogglePanel(const std::string& panel);
		bool AiClosePanel(const std::string& panel);
		bool AiDetachPanel(const std::string& panel, std::string* message);
		bool AiAttachPanel(const std::string& panel, std::string* message);
		// Captures a composited floating window frame.
		bool AiRequestFloatCapture(const std::string& panel, const std::string& path);
		// Captures preview texture buffer from material panel.
		bool AiRequestPreviewCapture(const std::string& panel, const std::string& path);
		// Resizes an independent window.
		bool AiResizeWindow(const std::string& panel, float width, float height);
		// Returns panel and window state JSON dump.
		std::string AiDescribeState() const;
		// Returns current docking layout JSON text.
		std::string AiLayoutJson() const { return m_Layout.Serialize(); }
		std::string AiWindowRectsJson() const;
		// Rebuilds all visible floating windows after RHI backend switch.
		void RecreateIndependentWindows();
		Wui::WuiRect ViewportRect() const { return m_ViewportRect; }
		bool HasUiRenderedOnce() const { return m_UiRenderedOnce; }
		bool IsViewportRendered() const { return m_ViewportRenderedLastFrame; }
		bool IsModelPreviewPanelOpen(const std::string& assetLogical) const;
		static uint64_t SceneEditKey(const Scene* scene);
		size_t PendingFields(uint64_t document = 0) const;
		void DiscardPendingFields(uint64_t document = 0);

		// ---- PanelHost ----
		Ref<Scene> GetActiveScene() override;
		Entity GetSelectedEntity() override;
		void SetSelectedEntity(Entity entity) override;
		void MarkDocumentDirty() override;
		void DuplicateSelectedEntity() override;
		void OpenScene(const std::filesystem::path& path) override;
		std::string GetOpenDocumentPath() const override;
		std::string GetOpenLevelPath() const override;
		CommandHistory& GetCommandHistory() override;
		SelectionFilter& GetSelectionFilter() override;
		void PushCommand(std::unique_ptr<IEditorCommand> cmd) override;
		// Enqueues document open request to be executed at frame boundary.
		std::filesystem::path m_PendingOpenDocument;
		Wui::WuiTheme& Theme() override { return m_Theme; }

		// ---- ViewportHost ----
		bool HasRenderedScene() const override;
		Ref<SceneRenderer>& GetSceneRenderer() override;
		void SetViewportState(bool focused, bool hovered, glm::vec2 size, glm::vec2 bounds[2]) override;
		void SetViewportRect(const Wui::WuiRect& rect) override;
		bool IsPlaying() const override;
		bool IsSimulating() const override;
		bool IsPaused() const override;
		void TogglePlay() override;
		void ToggleSimulate() override;
		void TogglePause() override;
		uint64_t GetIconId(int index) const override;
		uint32_t TextureEpoch() const override;
		uint64_t GetSceneTextureId() const override;
		// Camera visualization: PiP preview texture and toggles.
		uint64_t GetCameraPreviewTextureId() const override;
		bool IsCameraPreviewEnabled() const override;
		void ToggleCameraPreview() override;
		std::string CameraPreviewLabel() const override;
// ----------------------------------------------------------------------------
		// Counts and indexing are tracked per window (each window may host multiple tabbed panels).
		size_t IndependentWindowCount() const override;
		std::string IndependentWindowPanel(size_t index) const override;
		std::string IndependentWindowLabel(size_t index) const override;
		void FocusIndependentWindow(const std::string& panel) override;
		void ActivatePanel(const std::string& panel) override;
		void OpenUiEntry(bool world) override;
		bool PanelHasEditingFocus(const char* id) const override;
		void OpenOrFocusIndependentWindow(const std::string& panel);
		void DockBackIndependentWindow(const std::string& panel) override;
		void OpenMaterialEditor(const std::string& path) override;
		void OpenLocalMaterial(Entity entity, bool skinned, int32_t slot) override;
		bool ClaimMaterialPreview(const std::string& owner);
		void ReleaseMaterialPreview(const std::string& owner);
		void UpdateMaterialPreviews();
		std::unique_ptr<SlotPreviewScope> BeginFloatingMaterialPreview();
		EditorCamera3D MaterialCamera() const;
		void OpenAtlasEditor(const std::string& logicalPath) override;
		void OpenAnimationEditor(const std::string& logicalPath) override;
		bool EnsurePanelInstance(const std::string& panel);
		void EnsureAtlasPanelFromId(const std::string& panelId);
		void EnsureAnimationPanelFromId(const std::string& panelId);
		SpriteAtlasEditorPanel* FindAtlasPanel(const std::string& logicalPath);
		SpriteAnimationEditorPanel* FindAnimationPanel(const std::string& logicalPath);
		void OpenTilemapEditor(const std::string& logicalPath) override;
		void OpenRuleTileEditor(const std::string& logicalPath) override;
		void EnsureRuleTilePanelFromId(const std::string& panelId);
		RuleTileEditorPanel* FindRuleTilePanel(const std::string& logicalPath);
		void OpenPhysicsMaterialEditor(const std::string& logicalPath) override;
		void OpenSequencer(const std::string& logicalPath = "") override;
		void OpenParticleEditor(const std::string& logicalPath) override;
		void OpenSoundEventEditor(const std::string& logicalPath = "") override;
		void OpenCurveEditor(const std::string& logicalPath) override;
		void OpenAnimGraph(const std::string& logicalPath) override;
		void OpenBehaviorTreeEditor(const std::string& logicalPath) override;
		void OpenPcgEditor(const std::string& logicalPath = "") override;
		void OpenPcgEditorForEntity(Entity entity, const std::string& logicalPath = "") override;
		void OpenAssetPicker(std::string_view title, AssetCategory category, std::function<void(const std::string&)> onSelect) override;
		void OpenAsset(const std::string& path) override;
		void OpenTextureSettings(const std::string& path, bool reset) override
		{ RouteFileAsset("texture_settings", path, reset); }
		void OnUiAssetMoved(const std::filesystem::path& from, const std::filesystem::path& to);
		bool InterceptClothExit(std::function<void()> resume = {});
		bool RevealAssetInContentBrowser(const std::string& path) override { return RevealAsset(path); }
		bool RevealAsset(const std::string& path);
		void EnsureTilemapPanelFromId(const std::string& panelId);
		TilemapEditorPanel* FindTilemapPanel(const std::string& logicalPath);
		// Dynamic material panels (material:<path>) instantiated on restore.
		void EnsureMaterialPanelFromId(const std::string& panelId);
		void EnsureUiThemePanelFromId(const std::string& panelId);
		void EnsureAssetInfoPanelFromId(const std::string& panelId);
		void EnsureClothPanelFromId(const std::string& panelId);
		void EnsureModelPanelFromId(const std::string& panelId);
		void EnsurePrefabPanelFromId(const std::string& panelId);
		void OpenScriptEditor(const std::string& logicalPath) override;
		bool ReadUiScriptDraft(const std::filesystem::path& path, std::string& source, std::string& error) const override;
		void OpenScriptEditorNow(const std::string& logicalPath);
		bool FocusContentBrowserProjectSources() override;
		bool RequestNewCppScript() override;
// ----------------------------------------------------------------------------
		Plugins::PluginManager* GetPluginManager() const;
		bool PluginManagerAvailable() const;
		bool IsPluginDisabled(const std::string& id) const;
		bool PluginRestartPending(const std::string& id) const;
		std::string PluginLoadError(const std::string& id) const;
		// Enables or disables an engine plugin (persisted in local/plugins.json).
		// Project plugins load per-project; returns false if id is not found.
		bool SetPluginEnabled(const std::string& id, bool enabled, std::string* message = nullptr);
// ----------------------------------------------------------------------------
		PluginEditorHost* GetPluginEditorHost() const { return m_PluginEditorHost.get(); }
		static bool IsPluginPanelId(const std::string& panelId);
		void EnsurePluginPanelsFromRegistry();
		void EnsurePluginPanelFromId(const std::string& panelId);
		void ClosePluginPanelsNotInRegistry();
		void DrawPluginPanel(Wui::WuiContext& ctx, const Wui::WuiRect& rect, const std::string& panelId);
		bool InvokePluginEditorCommand(const std::string& commandName, std::string* message = nullptr);
		bool IsLauncherMode() const { return m_LauncherMode; }
		bool HasWuiContext() const { return m_CurrentPluginContext != nullptr && m_CurrentPluginPanelRect.W > 0.0f; }
		Wui::WuiContext& WuiContextRef() const { return m_CurrentPluginContext ? *m_CurrentPluginContext : *m_Ctx; }
		const Wui::WuiRect& CurrentPluginPanelRect() const { return m_CurrentPluginPanelRect; }
		bool LocatePluginInContentBrowser(const std::string& id, std::string* message = nullptr);
		void OpenNewPluginModal(Wui::WuiContext& ctx);
// ----------------------------------------------------------------------------
		std::filesystem::path CurrentProjectRoot() const;
		bool ResolveCppSourcePath(const std::string& path, std::filesystem::path& out,
			std::string* error) const;
		void OpenInVisualStudioNow(const std::filesystem::path& absolute);
		void EnsureScriptPanelFromId(const std::string& panelId);
		void CloseEditorPanel(const std::string& panelId) override;
// ----------------------------------------------------------------------------
		bool ExternalSceneChanged() const override;
		void ReopenExternalScene() override;
		bool InstantiateModelFile(const std::string& logicalPath, std::string* message = nullptr) override;
		bool SaveProjectRenderSettings(const Asset::RenderingSettings& settings,
			std::string* message = nullptr) override;
		bool SaveProjectPhysicsSettings(const Asset::PhysicsSettingsData& settings,
			std::string* message = nullptr) override;
		bool SaveProjectStreamingSettings(const Asset::StreamingSettings& settings,
			std::string* message = nullptr) override;
		bool SaveProjectImportDefaults(const Asset::ModelImportSettings& settings,
			std::string* message = nullptr) override;
		bool SaveProjectStartupSettings(const std::string& renderer, const std::string& startScene,
			const std::string& contentRoot, std::string* message = nullptr) override;
		std::vector<std::string> ListProjectScenes() override;
		bool SaveProjectPackages(const std::vector<std::string>& packages, std::string* message = nullptr) override;
		std::vector<DiscoveredPluginSummary> ListDiscoveredPlugins() const override;
		bool LoadProjectManifest(Asset::ProjectManifest* out, std::string* message = nullptr) override;
		bool SaveProjectSettingsSnapshot(const Asset::ProjectManifest& settings,
			std::string* message = nullptr) override;
		bool AiActivatePanel(const std::string& panel, std::string* message);
		bool AiOpenNewProjectWizard(const std::string& preselectTemplateId, std::string* message);
		void AiPrefillNewProject(const std::string& name, const std::string& location);
		bool AiCreateQueuedProject(std::string* message);
		void ApplyProjectRendererChange(const std::string& renderer) override;
		bool ImportModelFile(const std::string& sourcePath, std::string* message = nullptr,
			std::string* outLogicalModel = nullptr) override;
		bool ImportModelFileTo(const std::string& sourcePath, const std::string& destinationLogicalDir,
			std::string* message = nullptr, std::string* outLogicalModel = nullptr) override;
		bool RequestImportModelFileToAsync(const std::string& sourcePath,
			const std::string& destinationLogicalDir,
			const std::filesystem::path& outputRoot = std::filesystem::path(),
			bool engineContent = false,
			std::string* message = nullptr,
			bool removeSourceOnSuccess = false) override;
		void OnAsyncModelImportCompleted(bool success, const std::string& message,
			const std::filesystem::path& outputRoot, const std::string& logicalModel,
			bool engineContent);
		void OpenModelPreview(const std::string& logicalPath) override;
		void OpenPrefabEditor(const std::string& logicalPath) override;
		void OpenPrefabWindow(const std::string& logicalPath) override;
		bool OpenPrefabWindowChecked(const std::string& logicalPath, std::string* message = nullptr);
		bool SetPrefabPanelField(const std::string& panelId, const std::string& component,
			const std::string& field, const std::string& value, const std::string& axis,
			std::string* message = nullptr);
		bool InstantiatePrefabAsset(const std::string& logicalPath, std::string* message = nullptr) override;
		bool RequestPrefabPlacement(const std::string& path, uint64_t parentId, std::string* message) override;
		bool CreatePrefabFromSelection(Entity root, const std::string& logicalPath, bool overwrite,
			std::string* message = nullptr) override;
		bool SelectContentAsset(const std::string& logicalPath, const char* op) override;
// ----------------------------------------------------------------------------
		bool AssignMaterialToSelection(const std::string& logicalPath, Entity* outEntity,
			std::string* outPreviousPath, std::string* message = nullptr) override;
		void RefreshAssetCatalog(const std::string& logicalPath) override;
		bool SetEntityMaterialPath(Entity entity, const std::string& materialPath,
			std::string* message = nullptr) override;
		bool OpenNewMaterialWizard(bool fromSelection, std::string* message = nullptr) override;
		std::string PanelWindowAtScreen(float x, float y) const override;
		bool PanelWindowScreenOrigin(const Wui::WuiContext& ctx, float* outX, float* outY) override;
		bool PrefabInstanceInfo(Entity entity, std::string* sourcePath, size_t* overrideCount,
			Entity* root) override;
		bool PrefabInstanceRevert(Entity root, std::string* message = nullptr) override;
		bool PrefabInstanceApply(Entity root, std::string* message = nullptr) override;
		bool PrefabInstanceUnpack(Entity root, std::string* message = nullptr) override;
		bool IsEditingPrefabDocument() const;
		bool SavePrefabDocument(std::string* message = nullptr);
		bool ClosePrefabDocument();
		void RequestImportDestination(const std::string& sourcePath) override;
		void Notify(const std::string& message) override;
		void NotifyCppModuleResult();
		void SetPanelModalOwner(const std::string& panelId) override { m_PanelModalOwner = panelId; }
		EditorPanel* FocusedPanel();
		bool TextFocusLatched() const { return m_TextFocusLatched; }
// ----------------------------------------------------------------------------
		enum class PanelForm { Docked, Independent };
		PanelForm FormOf(const std::string& panel) const;
		bool IsDeclaredPanel(const std::string& panel) const;
		bool IsIndependentPanel(const std::string& panel) const { return FormOf(panel) == PanelForm::Independent; }
		bool AttachSlotHighlighted() const override { return m_AttachSlotHighlight; }
		Gameplay::SaveService* GetSaveService() override;
		bool ScriptsReloadInstance(entt::entity handle, std::string* message) override;
		bool ScriptsOpenExternal(const std::string& logicalPath, std::string* message) override;
		bool ScriptsCreateFromTemplate(std::string& outLogicalPath, std::string* message) override;
		bool IsReadOnlyMode() const override;
		bool IsViewportCamera3D() const override;
		void ToggleViewportCamera3D() override;
		bool IsReferenceGridEnabled() const override;
		void SetReferenceGridEnabled(bool enabled) override;
		World::ViewportProjection GetViewportProjection() const override;
		void SetViewportProjection(World::ViewportProjection proj) override;
		World::ViewportViewpoint GetViewportViewpoint() const override;
		void SetViewportViewpoint(World::ViewportViewpoint vp) override;
		void ResetViewportCamera() override;
		Wui::GizmoCamera GetGizmoCamera() const override;
		void AttachIndependentWindowToSlot(const std::string& panel) override;
		Entity PickEntityAt(glm::vec2 viewportLocal) override;
		EditorCamera& GetEditorCamera() override;
		Wui::GizmoOperation GetGizmoOperation() const override;
		void SetGizmoOperation(Wui::GizmoOperation op) override;
		EditorToolMode GetEditorToolMode() const override;
		void SetEditorToolMode(EditorToolMode mode) override;
		TerrainPanel* GetTerrainPanel() override;
		FoliagePanel* GetFoliagePanel() override;
		PCGEditorPanel* GetPcgEditorPanel() override;
		SequencerPanel* GetSequencerPanel() override;
		bool IsSequencerPanelOpen() const;
		void SyncSequencerSceneControl(const Scene* scene, bool isEditMode);
		bool Is2DMode() const override;
		void Set2DMode(bool enabled) override;
		bool IsPixelSnapEnabled() const override;
		void SetPixelSnapEnabled(bool enabled) override;
		float GetPixelSnapPpu() const override;
		void SetPixelSnapPpu(float ppu) override;
		bool IsEditingCollider() const override;
		void SetEditingCollider(bool editing) override;
		const std::vector<Level::DataLayerDefinition>& GetLevelDataLayers() const override;
		uint32_t GetActiveDataLayers() const override;
		void SetActiveDataLayers(uint32_t mask) override;
		Level::LevelPartitionSettings GetLevelPartitionSettings() const override;
		void SetLevelPartitionSettings(const Level::LevelPartitionSettings& settings) override;
		float GetFlySpeedScale() const override;
		float GetFlySpeedTimer() const override;
		bool IsFlyNavigating() const override;
		bool GetEditableDataLayers(std::vector<Level::DataLayerDefinition>* out) override;
		bool ApplyDataLayers(const std::vector<Level::DataLayerDefinition>& layers,
			std::string* message = nullptr) override;
		bool DebugClickHierarchyRow(size_t index);

	private:
		void RenderNode(Wui::WuiContext& ctx, Wui::DockNode& node, const Wui::WuiRect& area);
		void RenderTabs(Wui::WuiContext& ctx, Wui::DockNode& node, const Wui::WuiRect& area);
		void RenderSplit(Wui::WuiContext& ctx, Wui::DockNode& node, const Wui::WuiRect& area);
		void RenderPanelContent(Wui::WuiContext& ctx, const std::string& id, const Wui::WuiRect& rect);
		void RenderFloating(Wui::WuiContext& ctx);
		void RenderIndependentWindows(Wui::WuiContext& ctx);
		void RenderFloatWindow(Wui::WuiContext& ctx, Wui::DockFloat& window, bool* closed);
		void DrawAttachBar(Wui::WuiContext& ctx);
		void AddFloatWindow(const std::string& panel, const Wui::WuiRect& screenRect, const char* origin,
			bool startHidden = false, bool fresh = false);
		void CloseFloatWindow(const std::string& panel, bool recordChange, Wui::WuiContext* ctx);
		void HideFloatPanel(const std::string& panel, Wui::WuiContext* ctx);
		bool InterceptClothClose(const std::string& panel, bool wholeWindow, const std::function<void()>& resume = {});
		void UpdateClothDocuments();
		void DrawThemeCloseModal(Wui::WuiContext& ctx);
		struct DraftController;
		std::shared_ptr<DraftController> m_DraftController;
		void TickDrafts();
		void FinishDrafts();
		bool DraftModalOpen() const;
		bool InterceptDrafts(const std::vector<std::string>& panels, const std::function<void()>& resume);
		void DrawDraftModal(Wui::WuiContext& ctx);
		void ReviewRecovery();
		std::string m_ThemePendingClose, m_ThemeCloseError;
		std::function<void()> m_ThemeCloseResume;
// ----------------------------------------------------------------------------
		void StripIndependentPanelsFromTree(Wui::DockLayout& layout) const;
		void RestoreDockedPanelsFromFloat(Wui::DockLayout& layout) const;
		Wui::DockLayout LayoutForSave() const;
		bool DockPanelBackToTree(const std::string& panel);
		void OpenIndependentPanel(const std::string& panel);
		void OpenPanelAttached(const std::string& panel);
		Wui::WuiRect FloatRectFor(const std::string& panel) const;
		FloatWindowHost* FindFloatHost(const std::string& panel);
		const FloatWindowHost* FindFloatHost(const std::string& panel) const;
		void EraseFloatHost(FloatWindowHost* host);
		void SaveLayout();
		void ApplyWorkspace(Wui::DockLayout layout);
		void SelectWorkspace(Wui::WorkspacePreset preset);
		void RestoreLegacyWorkspace();
		enum class WorkspaceDialog { None, SaveAs, Load, Update };
		void OpenWorkspaceDialog(Wui::WuiContext& ctx, WorkspaceDialog dialog);
		void DrawWorkspaceDialog(Wui::WuiContext& ctx);
		void RestoreStartupWindows();
		void RecoverWindowPositions();
		static Wui::WuiRect VisibleWindowRect(Wui::WuiRect rect);
		std::string EditingPanelId() const;
		static bool UsesSceneHistory(const std::string& panel);
		void MovePanelState(const std::string& panel, Wui::WuiContext& target);
		void ForgetPanelState(EditorPanel* panel);

		float CurrentMenuBarHeight() const;
		void DrawMenuBar(Wui::WuiContext& ctx);
		void BeginMcpSetup(const std::string& targetClient, const std::string& action, bool onlyInstalled, const std::string& displayName);
		void PollMcpSetup();
		void OpenMcpLogFolder();
		void FlushDeferredMenuDraws(Wui::WuiContext& ctx);
		void DrawPrefabBar(Wui::WuiContext& ctx, float y);
		void DrawModals(Wui::WuiContext& ctx);
// ----------------------------------------------------------------------------
		enum class PrefabPendingAction { None, Close, OpenDocument };
		bool InterceptPrefabUnsaved(const std::string& panelId, PrefabPendingAction action,
			const std::string& logicalPath = std::string());
		void RunPendingPrefabAction(Wui::WuiContext& ctx);
		void DrawPrefabUnsavedModal(Wui::WuiContext& ctx);
		std::string m_PrefabPendingPanel;
		std::string m_PrefabPendingLogical;
		PrefabPendingAction m_PrefabPendingAction = PrefabPendingAction::None;
		bool m_PrefabGuardBypass = false;
		void RenderImportDestinationModal(Wui::WuiContext& ctx);
// ----------------------------------------------------------------------------
		void OpenNewCppScriptModal(Wui::WuiContext& ctx);
		void DrawNewCppScriptModal(Wui::WuiContext& ctx);
		std::string NewCppScriptNameError() const;
		void RefreshCppNameProbe() const;
		std::filesystem::path NewCppScriptTargetPath() const;
		bool NewCppScriptIsSystem() const;
		bool CreateNewCppScript(Wui::WuiContext& ctx);
		bool m_NewCppScriptOpen = false;
		uint32_t m_NewCppScriptOpenedFrame = 0;
		std::string m_NewCppScriptName;
		int m_NewCppScriptKind = 0;
		std::string m_NewCppScriptFailure;
		std::string m_NewCppScriptFailureFor;
		mutable std::string m_CppProbeRoot;
		mutable double m_CppProbeNextScan = 0.0;
		mutable std::vector<std::string> m_CppProbeTypes;
		mutable std::string m_CppProbeGameProject;

// ----------------------------------------------------------------------------
		void OpenNewLuaSystemModal(Wui::WuiContext& ctx);
		void DrawNewLuaSystemModal(Wui::WuiContext& ctx);
		std::string NewLuaSystemNameError() const;
		std::filesystem::path NewLuaSystemTargetPath() const;
		bool CreateNewLuaSystem(Wui::WuiContext& ctx);
		bool m_NewLuaSystemOpen = false;
		uint32_t m_NewLuaSystemOpenedFrame = 0;
		std::string m_NewLuaSystemName;
		int m_NewLuaSystemKind = 0;
		std::string m_NewLuaSystemFailure;
		std::string m_NewLuaSystemFailureFor;

// ----------------------------------------------------------------------------
		void OpenNewProjectModal(Wui::WuiContext& ctx, const std::string& preselectTemplateId = std::string());
		void DrawNewProjectModal(Wui::WuiContext& ctx);
		void RefreshNewProjectTemplates(bool force);
		const Editor::ProjectScaffolder::TemplateInfo* SelectedNewProjectTemplate() const;
		void RunNewProjectBrowse(Wui::WuiContext& ctx);
		void RunNewProjectCreate(Wui::WuiContext& ctx);
		std::string NewProjectNameError() const;
		std::string NewProjectLocationError() const;
		std::filesystem::path NewProjectTargetRoot() const;
		std::string NewProjectTrimmedName() const;
		bool m_NewProjectOpen = false;
		uint32_t m_NewProjectOpenedFrame = 0;
		bool m_NewProjectOpenPending = false;
		std::string m_NewProjectOpenPreselect;
		std::string m_NewProjectName;
		std::string m_NewProjectLocation;
		std::string m_NewProjectFailure;
		std::string m_NewProjectFailureFor;
		bool m_NewProjectBrowsePending = false;
		bool m_NewProjectCreatePending = false;
		bool m_NewProjectCreated = false;
		bool m_NewProjectDetails = false;
		std::vector<std::string> m_NewProjectWarnings, m_NewProjectGeneratedFiles;
		float m_NewProjectDetailsScroll = 0;
		std::filesystem::path m_NewProjectRoot;
		std::string m_NewProjectCreatedName;
		std::vector<Editor::ProjectScaffolder::TemplateInfo> m_NewProjectTemplates;
		double m_NewProjectTemplatesScannedAt = 0.0;
		std::string m_NewProjectTemplateId = "empty";
		std::string m_NewProjectCreatedTemplateName;
		std::string m_NewProjectCreatedStartScene;
		bool m_NewProjectStarterScene = true;
		bool m_NewProjectCreatedStarterScene = true;
		std::vector<std::string> m_NewProjectEntryPoints;

// ----------------------------------------------------------------------------
		void DrawNewPluginModal(Wui::WuiContext& ctx);
		void RefreshNewPluginTemplates(bool force);
		void EnsureNewPluginTemplateSelection();
		const Editor::PluginScaffolder::PluginTemplateInfo* SelectedNewPluginTemplate() const;
		void RunNewPluginCreate(Wui::WuiContext& ctx);
		std::string NewPluginNameError() const;
		std::string NewPluginIdError() const;
		std::string NewPluginTargetError() const;
		std::string NewPluginTemplateError() const;
		std::filesystem::path NewPluginPluginsRoot() const;
		std::filesystem::path NewPluginTargetRoot() const;
		std::string NewPluginTrimmedName() const;
		std::string NewPluginTrimmedId() const;
		bool m_NewPluginOpen = false;
		uint32_t m_NewPluginOpenedFrame = 0;
		Editor::PluginScaffolder::PluginTarget m_NewPluginTarget =
			Editor::PluginScaffolder::PluginTarget::Engine;
		std::string m_NewPluginTemplateId = "empty";
		std::string m_NewPluginName;
		std::string m_NewPluginId;
		bool m_NewPluginIdTouched = false;
		std::string m_NewPluginFailure;
		std::string m_NewPluginFailureFor;
		bool m_NewPluginCreatePending = false;
		bool m_NewPluginCreated = false;
		std::filesystem::path m_NewPluginRoot;
		std::vector<std::string> m_NewPluginFiles;
		std::string m_NewPluginCreatedId;
		std::string m_NewPluginCreatedTarget;
		std::vector<Editor::PluginScaffolder::PluginTemplateInfo> m_NewPluginTemplates;
		double m_NewPluginTemplatesScannedAt = 0.0;

		bool RevealPathInContentBrowserPanel(ContentBrowserPanel::RootScope scope,
			const std::filesystem::path& absolutePath, std::string* message);
		ContentBrowserPanel* ContentBrowserPanelInstance() const;

// ----------------------------------------------------------------------------
		void DrawBuildEntryModal(Wui::WuiContext& ctx);
		void DrawAssetPickerModal(Wui::WuiContext& ctx);
		AssetPickerModal m_AssetPickerModal;
		bool m_BuildEntryOpen = false;
		Editor::ProjectScaffolder::BuildEntryResult m_BuildEntryResult;

// ----------------------------------------------------------------------------
		void DrawProjectLauncherModal(Wui::WuiContext& ctx);
		void RenderLauncherPage(Wui::WuiContext& ctx);
		void RunOpenProjectBrowse(Wui::WuiContext& ctx);
		bool m_OpenProjectBrowsePending = false;
		void RefreshRecentProjectsIfStale(bool force = false);
		const std::vector<Editor::RecentProjectEntry>& RecentProjects();
		std::vector<Editor::RecentProjectEntry> m_RecentProjects;
		double m_RecentProjectsLoadedAt = -1.0e9;
		std::string m_LauncherSearch;
		float m_LauncherScrollY = 0.0f;
		bool m_LauncherDeleteOpen = false;
		std::string m_LauncherDeletePath;
		std::string m_LauncherDeleteName;
		std::string m_LauncherDeleteError;
		bool m_LauncherModalVisible = false;
		void DrawLauncherDeleteFlow(Wui::WuiContext& ctx, const Wui::WuiRect& frame, bool escapePressed);
		void LaunchCurrentProjectRuntime();
		void RequestOpenProjectBrowse(Wui::WuiContext& ctx);

		void ScanImportTree();
		void RestoreLayout(const std::string& json);
		void RecordDockChange(Wui::WuiContext& ctx, const std::string& action, const std::string& target, const std::string& before);
		void TogglePanel(Wui::WuiContext& ctx, const std::string& panel);
		void ResetLayout(Wui::WuiContext& ctx);
		std::string PanelTitle(const std::string& id) const;
		void DrawStatusBar(Wui::WuiContext& ctx, const Wui::WuiRect& rect);
		std::string CppModuleStateText() const;
		std::string CppModuleHintText() const;

		EditorLayer& m_Editor;
		std::string m_MaterialPreviewOwner;
		bool m_MaterialPreviewRequested = false;
		struct PartitionDefaults
		{
			std::filesystem::path Manifest;
			std::filesystem::file_time_type Modified {};
			Level::LevelPartitionSettings Settings;
		};
		mutable PartitionDefaults m_PartitionDefaults;
		bool m_LauncherMode = false;
		Wui::DockLayout m_Layout;
		std::filesystem::path m_LayoutPath;
		std::filesystem::path m_WorkspacePresetDir;
		std::filesystem::path m_LegacyLayoutPath;
		bool m_LayoutWriteBlocked = false;
		bool m_StartupRestorePending = false;
		double m_NextPlacementCheck = 0.0;
		WorkspaceDisplays m_WorkspaceDisplays;
		void CaptureDisplayPositions();
		void RestoreDisplayPositions();
		bool SaveWorkspaceSession(std::string& error);
		bool RestoreWorkspaceSession();
		bool m_RestoringSession = false, m_SessionReadOnly = false, m_WriteLegacyFixture = false;
		uint64_t m_NextWorkspaceId = 1;
		std::map<std::string, std::string> m_ViewSources, m_BrowserTargets;
		std::map<std::string, uint64_t> m_ViewUsage;
		uint64_t m_UseSerial = 0;
		std::string m_DrawingPanel, m_AssetOrigin, m_ModalWindow, m_WorkspaceMenuPanel, m_WorkspaceMenuWindow;
		glm::vec2 m_WorkspaceMenuPos {};
		std::vector<std::function<void()>> m_WorkspaceActions;
		struct DockHit {
			std::string Window, Panel;
			Wui::WuiRect Rect;
		};
		std::vector<DockHit> m_DockHits, m_PreviousDockHits;
		std::string m_DropWindow;
		Wui::WuiRect m_WorkspacePreview {};
		uint64_t m_WorkspaceMenuGeneration = 0;
		bool m_WorkspaceMenuKeyboard = false;
		struct WorkspaceLanding
		{
			enum class Kind { None, Strip, Group, Desktop, Preserve } Type = Kind::None;
			std::string Window, Anchor;
			bool After = false, AtTab = false;
			Wui::DropZone Zone = Wui::DropZone::Center;
			Wui::WuiRect Bounds {};
		};
		std::map<std::string, WorkspaceNativeStrip> m_Strips, m_PresentedStrips;
		void RegisterWorkspaceStrip(Wui::WuiContext& ctx, const Wui::WuiRect& rect,
			const std::vector<std::pair<std::string, Wui::WuiRect>>& tabs);
		void DragWorkspaceCaption(Wui::WuiContext& ctx, const glm::vec2& press);
		void BeginStripFrame();
		bool CanDuplicateWorkspacePage(const std::string& id) const;
		bool TransferWorkspace(const std::string& source, const WorkspaceLanding& landing, bool whole,
			bool copy = false, std::string* result = nullptr);
		bool PlaceWorkspaceTab(const std::string& page, const std::string& key, const std::string& anchor,
			bool after, bool copy, std::string* result = nullptr);
		std::string WorkspaceStamp(const std::string& key) const;
		void ResetWorkspaceDrag();
		void DrawWorkspaceDrag(Wui::WuiContext& ctx);
		std::string m_DragSourceStamp, m_DragHint;
		bool m_DragCopy = false;
		float m_DragScale = 1.0f;
		uint64_t m_DragMount = 0, m_DragFrame = 0;
		std::map<std::string, std::string> m_StripStamps, m_PresentedStamps;
		std::map<std::string, std::string> m_DragWindowStamps;
		Wui::WuiRect m_DetachButton {};
		std::string m_DragView, m_DragOrigin;
		glm::vec2 m_DragAnchor {};
		bool m_DragStarted = false;
		uint64_t m_DragSourceGeneration = 0;
		void BeginWorkspaceDrag(Wui::WuiContext& ctx, const std::string& panel, bool started, const glm::vec2& press);
		void UpdateWorkspaceDrag(Wui::WuiContext& ctx);
		FloatWindowHost* WorkspaceHost(const std::string& key) const;
		std::string WorkspaceOf(const std::string& panel) const;
		std::string DocumentOf(const std::string& panel) const;
		std::string NextWorkspaceId(const std::string& prefix);
		bool EnsureWorkspaceTool(const std::string& id);
		bool EnsureFilePage(const std::string& id);
		bool RestorePanelDraft(std::string& panel, const std::string& key, const std::string& bytes, std::string& error);
		bool RekeyFilePage(const std::string& oldId, const std::string& newId);
		bool RouteFileAsset(const std::string& base, const std::string& logical, bool resetTexture = false);
		bool ActivateWorkspacePanel(const std::string& panel);
		bool RouteWorkspaceOpen(const std::string& panel);
		void RemoveWorkspacePage(const std::string& panel);
		bool MoveWorkspacePage(const std::string& panel, const std::string& destination,
			Wui::DropZone zone, const Wui::WuiRect* position = nullptr);
		bool MergeWorkspace(const std::string& source, const std::string& target);
		void RequestWorkspaceClose(std::string key, std::string single = {});
		void OpenWorkspaceMenu(Wui::WuiContext& ctx, const std::string& panel, bool keyboard = false);
		void DrawWorkspaceMenu(Wui::WuiContext& ctx);
		void DrawWorkspaceOverlay(Wui::WuiContext& ctx);
		void RunWorkspaceActions();
		void UpdateWorkspaceActivity();
		bool WorkspaceModalOpen() const;
		std::string DialogWindow() const;
		void BeginWorkspaceFrame(Wui::WuiContext& ctx);
		void EnsureWorkspaceGroups();
		std::string FindGroupTarget(const std::string& group) const;
		std::vector<std::string> LastDocumentViews(const std::vector<std::string>& closing) const;
		void SetupWorkspaceHost(FloatWindowHost& host);
		std::string m_CloseWindow, m_ClosePage, m_CloseError;
		bool m_CloseApproved = false;
		WorkspaceDialog m_WorkspaceDialog = WorkspaceDialog::None;
		std::vector<std::string> m_WorkspaceNames;
		std::string m_WorkspaceName;
		std::string m_WorkspaceError;
		int m_WorkspaceChoice = 0;
		std::string m_LastEditingPanel = "view";
		std::string m_MenuEditingPanel;
		std::unordered_map<EditorPanel*, uint64_t> m_PanelScopes;
		uint64_t m_NextPanelScope = 1;
		Wui::WuiContext* m_CurrentPluginContext = nullptr;
		std::vector<std::string> m_Panels;
		Wui::WuiTheme m_Theme;
		uint32_t m_ThemeGeneration = 0;
		std::unordered_map<std::string, std::unique_ptr<EditorPanel>> m_PanelRegistry;
		Wui::WuiRect m_ViewportRect;
		bool m_ViewportRenderedThisFrame = false;
		bool m_ViewportRenderedLastFrame = false;
		bool m_UiRenderedOnce = false;
		std::unique_ptr<PluginEditorHost> m_PluginEditorHost;
		Wui::WuiRect m_CurrentPluginPanelRect { 0, 0, 0, 0 };

		bool m_SplitterDragging = false;
		Wui::DockNode* m_DragSplitNode = nullptr;
		bool m_DragSplitRow = true;
		std::string m_SplitterBeforeJson;
		std::string m_DropTargetPanel;
		Wui::DropZone m_DropZone = Wui::DropZone::Center;
		bool m_EdgeDockActive = false;
		Wui::DropZone m_EdgeDropZone = Wui::DropZone::Center;
		std::string m_LastDragTarget;
		Wui::DropZone m_LastDragZone = Wui::DropZone::Center;
		std::unordered_map<std::string, Wui::WuiRect> m_LastFloatRects;
		std::unordered_map<std::string, std::string> m_LastDockAnchors;
		Wui::WuiRect m_AttachSlotScreenRect;
		bool m_AttachSlotHighlight = false;
		float m_AttachBarHeight = 26.0f;
		Wui::WuiRect m_DropPreviewRect;
		bool m_DropPreviewActive = false;
		// Tab close requests: executed after traversal to prevent invalidating tree node references.
		std::vector<Wui::PanelId> m_PendingPanelCloses;
		std::vector<std::string> m_PendingScriptOpen;
		std::map<std::string, std::string> m_ScriptOrigins;
		// Attached floating window tracking ("" = main view).
		std::vector<std::string> m_AttachedPanels;
		std::string m_ActiveWindowTag;
		bool m_TextFocusLatched = false;
		int m_AttachCooldownFrames = 0; // Cooldown to prevent accidental detach after attaching
		std::string m_TabDragPanel;     // Tab panel identifier where drag started
// ----------------------------------------------------------------------------
		struct PendingFloatRestore
		{
			std::vector<std::string> Panels;
			Wui::WuiRect Rect { 0, 0, 0, 0 };
			bool Attached = false;
			std::string Active;
			std::string Key;
			Wui::DockLayout Layout;
		};
		void RestoreIndependentWindows(const std::vector<PendingFloatRestore>& items, bool forceTabs);
		void QueueWindowRestore(std::vector<PendingFloatRestore> items);
		bool RestorePromptVisible() const { return !m_RestoreDismissed && !m_PendingFloatRestore.empty(); }
		std::vector<PendingFloatRestore> m_PendingFloatRestore;
		bool m_RestoreDismissed = false;
		bool m_RestoreAskRemember = false;

		struct TimedNotice
		{
			double ShownAt = 0.0;
			double LeaveAt = 0.0;
			float Alpha = 1.0f;
			bool Hovered = false;
			bool Update(double now, bool hovered, double staySeconds, double graceSeconds, double fadeSeconds);
		};
		struct StatusNotice
		{
			std::string Text;
			TimedNotice Timing;
			bool Active = false;
		};
		StatusNotice m_Notice;
		TimedNotice m_RestorePromptTiming;
		void PushNotice(const std::string& text);
		void DrawStatusNotice(Wui::WuiContext& ctx, const Wui::WuiRect& statusBar);
		Wui::WuiRect RestorePromptRect(const Wui::WuiRect& statusBar) const;
		void DrawRestorePrompt(Wui::WuiContext& ctx, const Wui::WuiRect& statusBar);
		std::unordered_map<std::string, Wui::WuiRect> m_LastFloatScreenRects;

		std::string m_DragPanel;            // Panel currently being dragged
		glm::vec2 m_LastDragPos { 0, 0 };   // Last drag position (drop target location)
		std::string m_MovingFloat;          // Floating panel currently being moved
		glm::vec2 m_FloatGrabOffset { 0, 0 };
		std::string m_FloatResize;          // Floating panel currently being resized
		int m_FloatResizeAxis = 0;          // 0 = both, 1 = X only, 2 = Y only
		glm::vec2 m_FloatResizeStart { 0, 0 };
		Wui::WuiRect m_FloatResizeRect;
		std::string m_FloatChangeBefore;
		std::string m_BringFloatFront;      // Floating panel requested to be brought to front
		std::vector<std::unique_ptr<FloatWindowHost>> m_FloatHosts;

// ----------------------------------------------------------------------------
		void ClearPanelDragIdentity();
		void ClearPanelDragState();
		void EndPanelDrag(Wui::WuiContext& ctx);
		const char* PanelStateLabel(const std::string& panel) const;

		// Menu bar widget tree.
		std::shared_ptr<Wui::WuiBox> m_MenuBar;
		std::shared_ptr<Wui::WuiButton> m_FileButton;
		std::shared_ptr<Wui::WuiButton> m_EditButton;
		std::shared_ptr<Wui::WuiButton> m_WindowButton;
		std::shared_ptr<Wui::WuiButton> m_AudioButton;
		std::shared_ptr<Wui::WuiButton> m_ToolsButton;
		std::shared_ptr<Wui::WuiButton> m_RunButton;
		std::string m_PanelModalOwner;
		Wui::WuiId m_OpenMenu = 0;
		Wui::WuiRect m_MenuHeaderRect;
		std::string m_ActiveMenuSubmenu;
		float m_MenuScrollY = 0.0f;
		std::vector<Wui::WuiDrawCommand> m_DeferredMenuCommands;
		struct McpSetupJob
		{
			std::uintptr_t Process = 0;
			std::string DisplayName;
			double StartedAt = 0.0;
			bool Active = false;
		};
		McpSetupJob m_McpSetupJob;
		Wui::WuiContext* m_Ctx = nullptr;
		const Scene* m_LastSequencerControlScene = nullptr;

		struct ImportTreeRow
		{
			std::filesystem::path Path;
			int Depth = 0;
			bool HasChildren = false;
		};
		bool m_ImportModalOpen = false;
		std::filesystem::path m_ImportTreeRoot;   // Current asset content root
		std::filesystem::path m_ImportSourcePath; // Selected source file path for import
		std::filesystem::path m_ImportDestDir;    // Destination directory in project assets
		std::string m_ImportStatus;               // Status message text
		std::set<std::filesystem::path> m_ImportTreeOpen; // Directory tree expansion state
		std::vector<ImportTreeRow> m_ImportTree;
		float m_ImportTreeScroll = 0.0f;
	};
}




