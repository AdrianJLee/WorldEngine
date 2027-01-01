#pragma once

#include "WUI/Common/EditorPanel.h"
#include "World/Animation/AnimGraph.h"
#include "World/Asset/WModelIO.h"
#include "World/Renderer/Material.h"
#include "World/Renderer/Mesh.h"
#include "World/Renderer/Renderer.h"
#include "World/RHI/Rhi.h"

#include <array>
#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace World
{
	// ---------------------------------------------------------------------------
	//
	//
	// ---------------------------------------------------------------------------
	struct AnimGraphEditSession
	{
		std::string m_DiskText;
		uint64_t m_EditRevision = 1;
		AnimGraph m_Graph;
		std::string m_LoadedPath;
		std::string m_InitialStateHint;
		bool m_Dirty = false;
		std::string m_Status;
		bool m_StatusError = false;
		float m_StatusAge = 0.0f;
		bool m_OpenRowVisible = false;
		std::string m_OpenPathBuffer;
		std::vector<AnimGraph> m_UndoStack;
		std::vector<AnimGraph> m_RedoStack;
		std::string m_UndoInitialState;

		std::string m_SelectedState;
		int m_SelectedSample = -1;
		std::string m_SelectedLayer;
		int m_SelectedTransition = -1;
		float m_StateScroll = 0.0f;
		float m_LayerScroll = 0.0f;
		float m_CenterScroll = 0.0f;
		float m_LayerCardScroll = 0.0f;
		int m_CenterTab = 0;
		Wui::WuiRect m_CanvasRect { 0, 0, 0, 0 };
		int m_HoverSample = -1;
		int m_DragSample = -1;
		int m_DragPending = -1;
		glm::vec2 m_DragStartPos { 0.0f, 0.0f };
		glm::vec2 m_DragGrabOffset { 0.0f, 0.0f };
		float m_DragMinX = 0.0f;
		float m_DragMaxX = 1.0f;
		float m_DragMinY = -1.0f;
		float m_DragMaxY = 1.0f;
		bool m_DragChanged = false;
		std::string m_DeleteArmState;
		float m_DeleteArmAge = 0.0f;
		std::string m_EditTransactionKey;

		std::string m_NameBuffer;
		std::string m_NameBufferKey;
		std::string m_ConditionBuffer;
		std::string m_ConditionKey;
		bool m_NameFieldWasFocused = false;
		std::string m_ConditionFocusKey;
		Wui::WuiRect m_NameFieldRect { 0.0f, 0.0f, 0.0f, 0.0f };
		Wui::WuiRect m_ConditionFieldRect { 0.0f, 0.0f, 0.0f, 0.0f };

		bool m_NewStateMenuOpen = false;
		glm::vec2 m_NewStateMenuPos { 0.0f, 0.0f };

		std::vector<std::array<int, 3>> m_Triangles;
		bool m_TrianglesDirty = true;

		// Live Preview
		std::unordered_map<std::string, float> m_ParamValues;
		float m_ParamScroll = 0.0f;
		bool m_ParamsInitialized = false;
		bool m_ParameterEditorOpen = false;
		std::string m_ParameterNameBuffer;
		int m_ParameterTypeIndex = 0;
		float m_ParameterDefaultBuffer = 0.0f;
		float m_ParameterMinBuffer = 0.0f;
		float m_ParameterMaxBuffer = 1.0f;
		std::string m_ParameterUnitBuffer;
		std::string m_ParameterError;

		bool m_Simulate = true;
		bool m_SimGraphReady = false;
		AnimGraph m_SimGraph;

		std::string m_SyncGroupBuffer;
		std::string m_SyncGroupKey;
		std::string m_MontageClipBuffer { "engine/animation/mannequin_aim.wclip" };
		float m_MontageBlendIn = 0.12f;
		float m_MontageBlendOut = 0.18f;
		bool m_MontageAdditive = true;

		std::string m_TransitionEditKey;
		std::string m_TransitionExprBuffer;
		std::string m_TransitionValueBuffer;
		int m_TransitionParamIndex = 0;
		int m_TransitionOpIndex = 0;
		bool m_TransitionAdvancedOpen = false;
		std::string m_TransitionError;

		std::unordered_map<std::string, glm::vec2> m_StateGraphPositions;
		std::string m_StateGraphDragPending;
		std::string m_StateGraphDragNode;
		glm::vec2 m_StateGraphDragStart { 0.0f, 0.0f };
		glm::vec2 m_StateGraphDragOffset { 0.0f, 0.0f };
		glm::vec2 m_StateGraphPan { 0.0f, 0.0f };
		float m_StateGraphZoom = 1.0f;
		float m_CanvasWheel = 0.0f;
		bool m_StateGraphPanning = false;
		glm::vec2 m_StateGraphPanStart { 0.0f, 0.0f };
		glm::vec2 m_StateGraphPanOrigin { 0.0f, 0.0f };
		bool m_StateGraphFitRequested = false;
		bool m_RevealTransitionRow = false;

		bool m_NewParameterRowVisible = false;
		std::string m_NewParameterBuffer;
		bool m_LayerMaskAdvancedOpen = false;
		float m_LayerMaskScroll = 0.0f;
		std::string m_LayerMaskTextKey;
		std::string m_LayerMaskTextBuffer;
		std::unordered_set<std::string> m_MaskCollapsed;
		std::string m_MaskSelectedBone;


		std::string m_TargetModelPath;
		std::string m_ClipEditBuffer;
		std::string m_ClipEditBufferKey;
	};

	class AnimGraphPanel final : public EditorPanel, private AnimGraphEditSession
	{
		friend class EditorDocumentSession;
		void BindDocumentView(class EditorViewState& view);

	public:
		AnimGraphPanel();
		~AnimGraphPanel() override;

		const char* Id() const override { return "animgraph"; }
		const char* Title() const override { return m_PanelTitle.c_str(); }
		void OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host) override;
		bool CanDocumentHistory(bool redo) const override { return redo ? !m_RedoStack.empty() : !m_UndoStack.empty(); }
		bool HandleDocumentHistory(bool redo) override { return redo ? Redo() : Undo(); }
		bool OnShortcut(uint32_t keyCode, bool ctrl, bool shift, bool alt) override;

		static void RequestOpenPath(const std::string& logicalPath);

		void LoadAsset(const std::string& logicalPath);
		void CollectDrafts(PanelHost& host, std::vector<EditorDraft>& out) override;
		bool RestoreDraft(PanelHost&, const std::string& key, const std::string& bytes, std::string& error) override;
		bool SaveAsset();
		bool ReloadAsset();
		bool ApplyToSelected(PanelHost& host);
		bool IsDirty() const { return m_Dirty; }
		const std::string& GetLoadedPath() const { return m_LoadedPath; }

	private:
		std::string m_PanelTitle { "动画图" };
		std::filesystem::path ResolvePhysicalPath(const std::string& logicalPath) const;
		std::string ToLogicalPath(const std::filesystem::path& physical) const;
		void MakeDefaultGraph();
		void ConsumeOpenRequest();
		void MarkDirty();
		void SetStatus(const std::string& text, bool error);
		void PushUndo();
		bool Undo();
		bool Redo();
		void RestoreHistorySnapshot(AnimGraph snapshot, const std::string& initialStateHint);
		bool BeginContinuousEdit(const std::string& key, bool continuous);

		bool ReplaceState(const std::string& originalName, const AnimState& state, bool recordUndo = true);
		void AddStateOfKind(AnimStateKind kind);
		void DeleteSelectedState();
		void RenameSelectedState(const std::string& newName);
		void CommitPendingCondition();
		const AnimState* SelectedState() const;

		void RenderToolbar(Wui::WuiContext& ctx, const Wui::WuiRect& bar, PanelHost& host,
			const Wui::WuiTheme& theme);
		void RenderOpenRow(Wui::WuiContext& ctx, const Wui::WuiRect& row, PanelHost& host,
			const Wui::WuiTheme& theme);
		void RenderModelPickerRow(Wui::WuiContext& ctx, const Wui::WuiRect& row, PanelHost& host,
			const Wui::WuiTheme& theme);
		void RenderLeftColumn(Wui::WuiContext& ctx, const Wui::WuiRect& area, PanelHost& host,
			const Wui::WuiTheme& theme);
		void RenderCenterColumn(Wui::WuiContext& ctx, const Wui::WuiRect& area, PanelHost& host,
			const Wui::WuiTheme& theme);
		void RenderLivePanel(Wui::WuiContext& ctx, const Wui::WuiRect& area, PanelHost& host,
			const Wui::WuiTheme& theme);
		void RenderStateCard(Wui::WuiContext& ctx, const Wui::WuiRect& area, PanelHost& host,
			const Wui::WuiTheme& theme);
		void RenderBlendSpaceCard(Wui::WuiContext& ctx, const Wui::WuiRect& area, PanelHost& host,
			const Wui::WuiTheme& theme);
		void RenderSamplesCard(Wui::WuiContext& ctx, const Wui::WuiRect& area, PanelHost& host,
			const Wui::WuiTheme& theme);
		void RenderTransitionsCard(Wui::WuiContext& ctx, const Wui::WuiRect& area, PanelHost& host,
			const Wui::WuiTheme& theme);
		void RenderLayersCard(Wui::WuiContext& ctx, const Wui::WuiRect& area, PanelHost& host,
			const Wui::WuiTheme& theme);
		void RenderLayerCard(Wui::WuiContext& ctx, const Wui::WuiRect& area, PanelHost& host,
			const Wui::WuiTheme& theme);
		void RenderStateGraph(Wui::WuiContext& ctx, const Wui::WuiRect& area, PanelHost& host,
			const Wui::WuiTheme& theme);

		void RenderStatusBar(Wui::WuiContext& ctx, const Wui::WuiRect& bar,
			const Wui::WuiTheme& theme);

		void RebuildTriangulation();
		void DrawBlendCanvas(Wui::WuiContext& ctx, const Wui::WuiRect& canvas, PanelHost& host,
			const Wui::WuiTheme& theme, const AnimState& state, bool blend2d);
		void UpdateBlendDrag(Wui::WuiContext& ctx, const Wui::WuiRect& canvas, const std::string& stateName,
			bool blend2d);

		// ---- Live Preview ----
		void RefreshLiveBinding(PanelHost& host);
		void PushParameters(PanelHost& host);
		void UpdateSimulation(float dt);
		void ResetSimulation();
		void EnsureSimulationGraph();

		float ParamValue(const std::string& name) const;
		void SetParamValue(const std::string& name, float value);
		void SyncParameterValues();
		std::vector<std::string> CollectReferencedParameters() const;

		void RefreshModel(PanelHost& host);
		std::string ModelLogicalPathForSelected(PanelHost& host) const;
		bool RenderClipField(Wui::WuiContext& ctx, PanelHost& host, const Wui::WuiRect& rect,
			const std::string& key, const std::string& label, std::string& clip, const std::string& tooltip) const;

		void EnsurePreviewMesh(const std::string& logicalPath);
		void EnsurePreviewGpuResources();
		void ReleasePreviewGpuResources();
		void FramePreview3D();
		void UpdatePreviewTargetSize(const Wui::WuiRect& viewRect);
		uint64_t RenderPreview3D(PanelHost& host);
		float DrawEmbeddedPreview3D(Wui::WuiContext& ctx, const Wui::WuiRect& area, PanelHost& host,
			const Wui::WuiTheme& theme);


	private:
		entt::entity m_BoundEntity = entt::null;
		Scene* m_BoundScene = nullptr;
		std::string m_BoundName;

		std::map<std::string, AnimGraphEditSession> m_Inactive;
		void AdoptGraphSession(AnimGraphEditSession session, bool replace);
		bool LoadGraph(const std::string& path, bool replace);
		bool SaveGraph(AnimGraphEditSession& session, std::string& error);
		std::string m_ModelKey;
		std::string m_ModelError;
		bool m_ModelValid = false;
		Asset::WModelData m_Model;


		bool m_BlendShowGrid = true;
		bool m_BlendCrosshairGuides = true;

		bool m_Narrow = false;

		// Embedded 3D AnimGraph Preview
		bool m_ShowPreview3D = true;
		uint64_t m_ViewRevision = 0;
		std::string m_ViewId;
		bool m_PreviewPlaying = true;
		float m_PreviewSpeed = 1.0f;
		bool m_Orbiting = false;
		float m_OrbitYaw = 0.42f;
		float m_OrbitPitch = 0.22f;
		float m_CameraDistance = 3.1f;
		float m_MinDistance = 0.5f;
		float m_MaxDistance = 40.0f;
		glm::vec3 m_Focus { 0.0f, 0.9f, 0.0f };
		glm::vec2 m_LastMouse { 0.0f };

		std::string m_PreviewMeshPath;
		Ref<Mesh> m_PreviewMesh;
		std::vector<Ref<Material>> m_PreviewSlotMaterials;
		Ref<Mesh> m_PreviewFloorMesh;
		Ref<Material> m_PreviewFloorMaterial;

		uint32_t m_PreviewTargetW = 0;
		uint32_t m_PreviewTargetH = 0;
		void* m_GpuDevice = nullptr;
		uint64_t m_PreviewTextureId = 0;
		void* m_PreviewTextureHandle = nullptr;
		uint32_t m_UiTextureGeneration = 0;
		Rhi::Handle<Rhi::RenderPass> m_PreviewPass;
		Rhi::Handle<Rhi::Framebuffer> m_PreviewFramebuffer;
		Rhi::Handle<Rhi::Texture> m_PreviewColor;
		Rhi::Handle<Rhi::Texture> m_PreviewEntityId;
		Rhi::Handle<Rhi::Texture> m_PreviewGBuffer;
		Rhi::Handle<Rhi::Texture> m_PreviewAlbedo;
		Rhi::Handle<Rhi::Texture> m_PreviewDepth;
		Rhi::Handle<Rhi::Texture> m_PreviewColorMsaa;
		Rhi::Handle<Rhi::Texture> m_PreviewEntityMsaa;
		Rhi::Handle<Rhi::Texture> m_PreviewGBufferMsaa;
		Rhi::Handle<Rhi::Texture> m_PreviewAlbedoMsaa;
		Rhi::Handle<Rhi::Texture> m_PreviewDepthMsaa;
		Rhi::Handle<Rhi::CommandBuffer> m_PreviewCommands[Renderer::FramesInFlight];
		Rhi::Handle<Rhi::Buffer> m_PreviewCameraBuffer;
		Rhi::Handle<Rhi::Buffer> m_PreviewLightBuffer;
		Rhi::Handle<Rhi::DescriptorSet> m_PreviewCameraSet;
	};
}

