#pragma once

#include "World/WUI/WuiContext.h"
#include "World/WUI/WuiWidgets.h"
#include "World/WUI/WuiGizmo.h"
#include "World/Renderer/EditorCamera3D.h"
#include "World/Asset/ProjectManifest.h"
#include "World/Level/Authoring/LevelPackage.h"
#include "World/Scene/Entity.h"
#include "World/Scene/Scene.h"
#include "World/Command/CommandHistory.h"
#include "World/Scene/SelectionFilter.h"
#include "World/Asset/AssetThumbnailCache.h"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace World
{
	enum class EditorToolMode : uint8_t
	{
		Select = 0,
		Landscape = 1,
		Foliage = 2,
		PhysicsPainter = 3
	};

	class EditorLayer;
	class TerrainPanel;
	class FoliagePanel;
	class PCGEditorPanel;
	class SequencerPanel;
	namespace Gameplay { class SaveService; }

	//
	//
	namespace Editor
	{
		class AssetDropBridge
		{
		public:
			struct Target
			{
				std::string Owner;
				std::string Sink;
				std::string Key;
				std::string PayloadPrefix;
				float X = 0.0f, Y = 0.0f, W = 0.0f, H = 0.0f;
				uint64_t Frame = 0;
				std::string Window;
				bool Contains(float x, float y) const
				{
					return x >= X && x < X + W && y >= Y && y < Y + H;
				}
			};
			struct Drop
			{
				std::string Owner;
				std::string Sink;
				std::string Key;
				std::string Payload;
				uint64_t Frame = 0;
				std::string Window;
				float X = 0.0f, Y = 0.0f;
			};

			static AssetDropBridge& Get();

			void BeginFrame(uint64_t frame);
			void Register(const std::string& window, Target target);
			bool DeliverFromScreen(const std::string& window, float screenX, float screenY, const std::string& payload);
			bool TakeDrop(const std::string& owner, const std::string& sink, const std::string& key, Drop* out);
			size_t TargetCount() const { return m_Targets.size(); }
			size_t PendingCount() const { return m_Pending.size(); }

			static constexpr uint64_t kTargetLifetimeFrames = 1;

		private:
			std::vector<Target> m_Targets;
			std::vector<Drop> m_Pending;
			uint64_t m_Frame = 0;
		};
	}

	class PanelHost
	{
	public:
		virtual ~PanelHost() = default;
		virtual bool HasAssetDraft(const std::string&) const { return false; }
		virtual uint64_t SceneDocumentRevision() const { return 0; }
		virtual bool IsSceneDirty() const { return false; }
		virtual bool SaveOpenScene() { return false; }
		virtual Ref<Scene> GetActiveScene() = 0;
		virtual Entity GetSelectedEntity() = 0;
		virtual void SetSelectedEntity(Entity entity) = 0;
		virtual void MarkDocumentDirty() = 0;
		virtual void DuplicateSelectedEntity() = 0;
		virtual void OpenScene(const std::filesystem::path& path) = 0;
		virtual std::string GetOpenDocumentPath() const { return {}; }
		virtual std::string GetOpenLevelPath() const { return GetOpenDocumentPath(); }
		virtual CommandHistory& GetCommandHistory() = 0;
		virtual SelectionFilter& GetSelectionFilter() = 0;
		virtual void PushCommand(std::unique_ptr<IEditorCommand> cmd) = 0;
		virtual Wui::WuiTheme& Theme() = 0;
		virtual uint64_t GetIconId(int index) const = 0;
		virtual uint32_t TextureEpoch() const = 0;
		virtual bool IsEditingCollider() const { return false; }
		virtual void SetEditingCollider(bool editing) {}
		virtual size_t IndependentWindowCount() const = 0;
		virtual std::string IndependentWindowPanel(size_t index) const = 0;
		virtual std::string IndependentWindowLabel(size_t index) const = 0;
		virtual void FocusIndependentWindow(const std::string& panel) = 0;
		virtual void ActivatePanel(const std::string& panel) { (void)panel; }
		virtual void DockBackIndependentWindow(const std::string& panel) = 0;
		virtual bool AttachSlotHighlighted() const = 0;
		virtual void AttachIndependentWindowToSlot(const std::string& panel) = 0;
		virtual Gameplay::SaveService* GetSaveService() { return nullptr; }
		virtual bool IsReadOnlyMode() const { return false; }
		virtual bool IsViewportCamera3D() const { return true; }
		virtual void ToggleViewportCamera3D() {}
		virtual EditorToolMode GetEditorToolMode() const { return EditorToolMode::Select; }
		virtual void SetEditorToolMode(EditorToolMode mode) { (void)mode; }
		virtual TerrainPanel* GetTerrainPanel() { return nullptr; }
		virtual FoliagePanel* GetFoliagePanel() { return nullptr; }
		virtual PCGEditorPanel* GetPcgEditorPanel() { return nullptr; }
		virtual SequencerPanel* GetSequencerPanel() { return nullptr; }
		virtual bool IsReferenceGridEnabled() const { return true; }
		virtual void SetReferenceGridEnabled(bool enabled) {}
		virtual World::ViewportProjection GetViewportProjection() const { return World::ViewportProjection::Perspective; }
		virtual void SetViewportProjection(World::ViewportProjection proj) {}
		virtual World::ViewportViewpoint GetViewportViewpoint() const { return World::ViewportViewpoint::Free; }
		virtual void SetViewportViewpoint(World::ViewportViewpoint vp) {}
		virtual void ResetViewportCamera() {}
		virtual Wui::GizmoCamera GetGizmoCamera() const { return Wui::GizmoCamera {}; }
		virtual void OpenMaterialEditor(const std::string& path) {}
		virtual void OpenLocalMaterial(Entity, bool, int32_t) {}
		virtual void OpenAtlasEditor(const std::string& logicalPath) { (void)logicalPath; }
		virtual void OpenAnimationEditor(const std::string& logicalPath) { (void)logicalPath; }
		virtual void OpenTilemapEditor(const std::string& logicalPath) { (void)logicalPath; }
		virtual void OpenRuleTileEditor(const std::string& logicalPath) { (void)logicalPath; }
		virtual void OpenPhysicsMaterialEditor(const std::string& logicalPath) { (void)logicalPath; }
		virtual void OpenSequencer(const std::string& logicalPath) { (void)logicalPath; }
		virtual void OpenParticleEditor(const std::string& logicalPath) { (void)logicalPath; }
		virtual void OpenSoundEventEditor(const std::string& logicalPath = "") { (void)logicalPath; }
		virtual void OpenCurveEditor(const std::string& logicalPath) { (void)logicalPath; }
		virtual void OpenPcgEditor(const std::string& logicalPath = "") { (void)logicalPath; }
		virtual void OpenPcgEditorForEntity(Entity entity, const std::string& logicalPath = "") { (void)entity; (void)logicalPath; }
		virtual void OpenAssetPicker(std::string_view title, AssetCategory category, std::function<void(const std::string&)> onSelect) { (void)title; (void)category; (void)onSelect; }
		virtual void OpenAsset(const std::string& path) { (void)path; }
		virtual void OpenTextureSettings(const std::string& path, bool reset) { (void)reset; OpenAsset(path); }
		virtual void OpenUiEntry(bool world) { (void)world; }
		virtual bool PanelHasEditingFocus(const char* id) const { (void)id; return false; }
		virtual bool RevealAssetInContentBrowser(const std::string& path) { (void)path; return false; }
		virtual void OpenPrefabEditor(const std::string& logicalPath) { (void)logicalPath; }
		virtual void OpenPrefabWindow(const std::string& logicalPath) { (void)logicalPath; }
		virtual bool RequestPrefabPlacement(const std::string& path, uint64_t parentId, std::string* message)
		{
			return !parentId && InstantiatePrefabAsset(path, message);
		}
		virtual bool InstantiatePrefabAsset(const std::string& logicalPath, std::string* message = nullptr)
		{
			(void)logicalPath;
			if (message) *message = "prefab instantiate is not wired to a host";
			return false;
		}
		virtual bool CreatePrefabFromSelection(Entity root, const std::string& logicalPath, bool overwrite,
			std::string* message = nullptr)
		{
			(void)root;
			(void)logicalPath;
			(void)overwrite;
			if (message) *message = "prefab create is not wired to a host";
			return false;
		}
		virtual bool PrefabInstanceInfo(Entity entity, std::string* sourcePath, size_t* overrideCount,
			Entity* root)
		{
			(void)entity;
			(void)sourcePath;
			(void)overrideCount;
			(void)root;
			return false;
		}
		virtual bool PrefabInstanceRevert(Entity root, std::string* message = nullptr)
		{
			(void)root;
			if (message) *message = "prefab revert is not wired to a host";
			return false;
		}
		virtual bool PrefabInstanceApply(Entity root, std::string* message = nullptr)
		{
			(void)root;
			if (message) *message = "prefab apply is not wired to a host";
			return false;
		}
		virtual bool PrefabInstanceUnpack(Entity root, std::string* message = nullptr)
		{
			(void)root;
			if (message) *message = "prefab unpack is not wired to a host";
			return false;
		}
		virtual bool ScriptsReloadInstance(entt::entity handle, std::string* message = nullptr)
		{
			(void)handle;
			if (message) *message = "scripts panel reload is not wired to a host";
			return false;
		}
		virtual bool ScriptsOpenExternal(const std::string& logicalPath, std::string* message = nullptr)
		{
			(void)logicalPath;
			if (message) *message = "scripts panel open is not wired to a host";
			return false;
		}
		virtual bool ScriptsCreateFromTemplate(std::string& outLogicalPath, std::string* message = nullptr)
		{
			(void)outLogicalPath;
			if (message) *message = "scripts panel create is not wired to a host";
			return false;
		}
		virtual bool SaveProjectRenderSettings(const Asset::RenderingSettings& settings, std::string* message = nullptr)
		{
			(void)settings;
			if (message) *message = "settings panel is not wired to a host";
			return false;
		}
		virtual bool SaveProjectPhysicsSettings(const Asset::PhysicsSettingsData& settings, std::string* message = nullptr)
		{
			(void)settings;
			if (message) *message = "settings panel is not wired to a host";
			return false;
		}
		virtual bool SaveProjectStreamingSettings(const Asset::StreamingSettings& settings, std::string* message = nullptr)
		{
			(void)settings;
			if (message) *message = "settings panel is not wired to a host";
			return false;
		}
		virtual bool SaveProjectStartupSettings(const std::string& renderer, const std::string& startScene,
			const std::string& contentRoot, std::string* message = nullptr)
		{
			(void)renderer; (void)startScene; (void)contentRoot;
			if (message) *message = "settings panel is not wired to a host";
			return false;
		}
		virtual std::vector<std::string> ListProjectScenes() { return {}; }
		virtual bool GetEditableDataLayers(std::vector<Level::DataLayerDefinition>* out)
		{
			(void)out;
			return false;
		}
		virtual bool ApplyDataLayers(const std::vector<Level::DataLayerDefinition>& layers,
			std::string* message = nullptr)
		{
			(void)layers;
			if (message) *message = "data-layer editing is not wired to a host";
			return false;
		}
		virtual bool AssignMaterialToSelection(const std::string& logicalPath, Entity* outEntity,
			std::string* outPreviousPath, std::string* message = nullptr)
		{
			(void)logicalPath; (void)outEntity; (void)outPreviousPath;
			if (message) *message = "material assign is not wired to a host";
			return false;
		}
		virtual void RefreshAssetCatalog(const std::string& logicalPath) { (void)logicalPath; }

		virtual bool SetEntityMaterialPath(Entity entity, const std::string& materialPath,
			std::string* message = nullptr)
		{
			(void)entity; (void)materialPath;
			if (message) *message = "material write-back is not wired to a host";
			return false;
		}
		virtual bool SelectContentAsset(const std::string& logicalPath, const char* op = nullptr)
		{
			(void)logicalPath; (void)op;
			return false;
		}
		virtual bool OpenNewMaterialWizard(bool fromSelection, std::string* message = nullptr)
		{
			(void)fromSelection;
			if (message) *message = "new-material wizard is not wired to a host";
			return false;
		}
		virtual std::string PanelWindowAtScreen(float, float) const { return {}; }
		virtual bool PanelWindowScreenOrigin(const Wui::WuiContext& ctx, float* outX, float* outY)
		{
			(void)ctx; (void)outX; (void)outY;
			return false;
		}
		virtual bool SaveProjectPackages(const std::vector<std::string>& packages, std::string* message = nullptr)
		{
			(void)packages;
			if (message) *message = "settings panel is not wired to a host";
			return false;
		}
		struct DiscoveredPluginSummary
		{
			std::string Id;
			std::string Name;
			bool IsEngineScope = false;
		};
		virtual std::vector<DiscoveredPluginSummary> ListDiscoveredPlugins() const { return {}; }
		virtual bool LoadProjectManifest(Asset::ProjectManifest* out, std::string* message = nullptr)
		{
			(void)out;
			if (message) *message = "settings panel is not wired to a host";
			return false;
		}
		virtual bool SaveProjectSettingsSnapshot(const Asset::ProjectManifest& settings, std::string* message = nullptr)
		{
			(void)settings;
			if (message) *message = "settings panel is not wired to a host";
			return false;
		}
		virtual void ApplyProjectRendererChange(const std::string& renderer) { (void)renderer; }
		virtual bool SaveProjectImportDefaults(const Asset::ModelImportSettings& settings,
			std::string* message = nullptr)
		{
			(void)settings;
			if (message) *message = "settings panel is not wired to a host";
			return false;
		}
		virtual void OpenScriptEditor(const std::string& logicalPath) { (void)logicalPath; }
		// True means an open tab owns a draft. A non-empty error then blocks
		// simulation instead of silently picking a different version on disk.
		virtual bool ReadUiScriptDraft(const std::filesystem::path&, std::string&, std::string&) const { return false; }
		virtual bool FocusContentBrowserProjectSources() { return false; }
		virtual bool RequestNewCppScript() { return false; }
		virtual void CloseEditorPanel(const std::string& panelId) { (void)panelId; }
		virtual bool ExternalSceneChanged() const { return false; }
		virtual void ReopenExternalScene() {}
		virtual bool InstantiateModelFile(const std::string& logicalPath, std::string* message = nullptr)
		{
			(void)logicalPath;
			if (message) *message = "model instantiation is not wired to a host";
			return false;
		}
		virtual bool ImportModelFile(const std::string& sourcePath, std::string* message = nullptr,
			std::string* outLogicalModel = nullptr)
		{
			(void)sourcePath;
			(void)outLogicalModel;
			if (message) *message = "glTF import is not wired to a host";
			return false;
		}
		virtual bool ImportModelFileTo(const std::string& sourcePath, const std::string& destinationLogicalDir,
			std::string* message = nullptr, std::string* outLogicalModel = nullptr)
		{
			(void)destinationLogicalDir;
			return ImportModelFile(sourcePath, message, outLogicalModel);
		}
		virtual bool RequestImportModelFileToAsync(const std::string& sourcePath,
			const std::string& destinationLogicalDir,
			const std::filesystem::path& outputRoot = std::filesystem::path(),
			bool engineContent = false,
			std::string* message = nullptr,
			bool removeSourceOnSuccess = false)
		{
			(void)outputRoot;
			(void)engineContent;
			(void)removeSourceOnSuccess;
			std::string logicalModel;
			return ImportModelFileTo(sourcePath, destinationLogicalDir, message, &logicalModel);
		}
		virtual void OpenModelPreview(const std::string& logicalPath) { (void)logicalPath; }
		virtual void OpenAnimGraph(const std::string& logicalPath) { (void)logicalPath; }
		virtual void OpenBehaviorTreeEditor(const std::string& logicalPath) { (void)logicalPath; }
		virtual void RequestImportDestination(const std::string& sourcePath) { (void)sourcePath; }
		virtual void Notify(const std::string& message) { (void)message; }
		virtual void SetPanelModalOwner(const std::string& panelId) { (void)panelId; }
	};

	// Callbacks only describe the current frame. The shell resolves key and revision
	// again before any action, including when a panel changes window or document.
	struct EditorDraft
	{
		std::string Key, Label;
		uint64_t Revision = 0;
		std::function<bool(std::string&)> Save;
		std::function<void()> Discard;
		std::function<std::string()> Snapshot;
	};

	class EditorPanel
	{
	public:
		virtual ~EditorPanel() = default;
		virtual void CollectDrafts(PanelHost&, std::vector<EditorDraft>&) {}
		virtual bool RestoreDraft(PanelHost&, const std::string&, const std::string&, std::string&) { return false; }
		virtual const char* Id() const = 0;
		virtual const char* Title() const = 0;
		virtual void OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host) = 0;
		virtual bool CanDocumentHistory(bool redo) const { (void)redo; return false; }
		virtual bool HandleDocumentHistory(bool redo) { (void)redo; return false; }
		virtual bool HasPanelMenuBar() const { return false; }
		virtual void DrawPanelMenuBar(Wui::WuiContext& ctx, const Wui::WuiRect& barRect, PanelHost& host)
		{
			(void)ctx; (void)barRect; (void)host;
		}
		virtual bool OnShortcut(uint32_t keyCode, bool ctrl, bool shift, bool alt)
		{
			(void)keyCode;
			(void)ctrl;
			(void)shift;
			(void)alt;
			return false;
		}
	};
}
