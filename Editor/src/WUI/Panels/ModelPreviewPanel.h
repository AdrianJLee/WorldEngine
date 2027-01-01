#pragma once

#include "WUI/Common/EditorPanel.h"
#include "WUI/Panels/AssetBindingHistory.h"
#include "World/Asset/ModelImportSettings.h"
#include "World/Asset/WModelIO.h"
#include "World/Asset/WAnimationClipIO.h"
#include "World/Asset/WSkeletonIO.h"
#include "World/Animation/PoseSpaceDeformer.h"
#include "World/Animation/SkeletonRetargeter.h"
#include "World/Physics/ConvexDecomposition.h"
#include "World/Renderer/AssetHotReload.h"
#include "World/Renderer/Material.h"
#include "World/Renderer/Mesh.h"
#include "World/Renderer/MeshLODGenerator.h"
#include "World/Renderer/Renderer.h"
#include "World/RHI/Rhi.h"

#include <glm/glm.hpp>

#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <future>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace World
{
	class ModelPreviewPanel final : public EditorPanel
	{
		friend class EditorDocumentSession;
		void BindDocumentView(class EditorViewState& view);

	public:
		enum class Tab : int
		{
			Overview = 0,
			Materials = 1,
			Skeleton = 2,
			ImportSettings = 3,
			Clips = 4,
			LOD = 5,
			Collision = 6,
			Count = 7
		};

		enum class Domain : int
		{
			Mesh = 0,
			Animation = 1,
			Physics = 2,
			Count = 3
		};

		static int GetDomainForTab(int tab)
		{
			if (tab == 2 || tab == 4) return 1;
			if (tab == 6) return 2;
			return 0;
		}
		explicit ModelPreviewPanel(std::string logicalPath);
		~ModelPreviewPanel() override;

		const char* Id() const override { return m_PanelId.c_str(); }
		const char* Title() const override;
		void OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host) override;
		bool CanDocumentHistory(bool redo) const override { return m_AssetHistory.Can(redo); }
		bool HandleDocumentHistory(bool redo) override { return m_AssetHistory.Replay(redo); }
		bool OnShortcut(uint32_t keyCode, bool ctrl, bool shift, bool alt) override
		{
			return m_AssetHistory.OnShortcut(keyCode, ctrl, shift, alt);
		}

		const std::string& LogicalPath() const { return m_LogicalPath; }
		void Reload();
		void CollectDrafts(PanelHost& host, std::vector<EditorDraft>& out) override;
		bool RestoreDraft(PanelHost&, const std::string& key, const std::string& bytes, std::string& error) override;
		bool Reimport(std::string* message = nullptr);
		const std::string& StatusText() const { return m_Status; }
		void RequestPreviewCapture(const std::string& path) { m_PendingPreviewCapture = path; }

	private:
		void EnsureGpuResources();
		void ReleaseGpuResources(bool defer = false);
		void UpdatePreviewTargetSize(const Wui::WuiRect& previewRect);
		uint64_t RenderPreview(const Wui::WuiTheme& theme);
		void CapturePreviewTextureSequence();
		MeshBounds ComputeWorldBounds() const;
		void ResolveSource();
		void RefreshSyncState();
		void PollAsyncSyncCheck();
		void PollAsyncModelLoad();
		void FinalizeModelLoad(Ref<Mesh> mesh, Asset::WModelData metaData,
			bool metaLoaded, const std::string& error);
		void EvaluateSyncStatus(const AssetFingerprint* fingerprint);
		void InvalidatePoseAndBoundsCache();
		void ApplyPsdSample(int sampleIndex);
		void EvaluatePsdPreviewMorphs(const Ref<Mesh>& activeMesh);

		struct PreviewLineVertex
		{
			glm::vec3 Position { 0.0f };
			glm::vec4 Color { 1.0f };
		};

		float DrawTopToolbar(Wui::WuiContext& ctx, const Wui::WuiRect& bar, PanelHost& host,
			const Wui::WuiTheme& theme);
		void DrawViewportOverlay(Wui::WuiContext& ctx, const Wui::WuiRect& previewRect,
			const Wui::WuiTheme& theme);
		void AppendGroundGridLines(std::vector<PreviewLineVertex>& outVertices,
			const Wui::WuiTheme& theme) const;
		void AppendBoundsWireframeLines(std::vector<PreviewLineVertex>& outVertices,
			const glm::vec3& eye, const Wui::WuiTheme& theme) const;
		void AppendCollisionWireframeLines(std::vector<PreviewLineVertex>& outVertices) const;
		void RebuildCollisionEdgeCache();
		bool EnsureFullModelDataLoaded();
		static void PrefetchMaterialTextures(const Ref<Material>& material);

		float DrawTransportBar(Wui::WuiContext& ctx, float x, float y, float width,
			const Wui::WuiTheme& theme, bool measureOnly = false);

		void DrawModuleTabs(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host,
			const Wui::WuiTheme& theme);
		float DrawTabOverview(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host,
			const Wui::WuiTheme& theme);
		float DrawTabMaterials(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host,
			const Wui::WuiTheme& theme);
		float DrawTabSkeleton(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host,
			const Wui::WuiTheme& theme);
		float DrawTabImportSettings(Wui::WuiContext& ctx, const Wui::WuiRect& rect,
			const Wui::WuiTheme& theme);
		float DrawTabClips(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host,
			const Wui::WuiTheme& theme);
		float DrawTabLOD(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host,
			const Wui::WuiTheme& theme);
		float DrawTabCollision(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host,
			const Wui::WuiTheme& theme);

		bool SaveMaterialSlots(const std::vector<std::string>& slots);
		bool ApplySlotChange(size_t index, const std::string& newPath, bool recordUndo = true);
		void CreateAndAssignMaterial(size_t index);
		void DrawNodeInspector(Wui::WuiContext& ctx, const Wui::WuiRect& bounds, const Wui::WuiTheme& theme);
		void RecordKeyframeForNode(uint32_t nodeIndex, float time);
		void RecordKeyframeForAllNodes(float time);
		void SaveCurrentClipToFile();
		enum ModelChange : unsigned { Hierarchy = 1, Animations = 2, Collision = 4 };
		unsigned m_ModelChanges = 0;
		uint64_t m_EditRevision = 1;
		std::string m_ModelDigest;
		std::string m_AnimationBaseline;
		Asset::WSkeletonData m_SkeletonSource;
		Asset::WAnimationClipData m_ClipSource;
		std::unordered_set<uint32_t> m_EditedClipNodes;
		bool m_RenumberedNodes = false;
		std::vector<int32_t> m_BoneToNode;
		std::vector<int32_t> m_NodeToBone;
		std::vector<std::string> m_UnmappedBones;
		bool m_UseAnimationDraft = false;
		void ChangeModel(unsigned fields);
		void MapSkeleton();
		bool CaptureSkeleton(Asset::WSkeletonData& result, std::string& error) const;
		bool CaptureClip(Asset::WAnimationClipData& result) const;
		void ChangePreviewMesh();
		bool SaveSkeleton(std::string& error);
		void MergeModelEdits(Asset::WModelData& full, unsigned fields) const;
		bool SaveModelEdits(unsigned fields, std::string& error,
			const std::vector<std::string>* slots = nullptr);
		void CaptureCollision();
		std::string SnapshotModel() const;
		void ExportActiveClipToWClip(PanelHost& host);
		void ExportModelDialog(PanelHost& host);
		void DrawClipNotifiesAndMarkersCard(Wui::WuiContext& ctx, float x, float& y, float width, PanelHost& host, const Wui::WuiTheme& theme);
		void DrawSkeletonRetargetCard(Wui::WuiContext& ctx, float x, float& y, float width, PanelHost& host, const Wui::WuiTheme& theme);
		void CreateNewClipAsset(PanelHost& host);

		float DrawImportSettings(Wui::WuiContext& ctx, const Wui::WuiRect& rect, const Wui::WuiTheme& theme)
		{
			return DrawTabImportSettings(ctx, rect, theme);
		}
		float DrawStatsAndDependencies(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host)
		{
			return DrawTabOverview(ctx, rect, host, host.Theme());
		}
		float DrawAnimationControls(Wui::WuiContext& ctx, float x, float y, float width,
			const Wui::WuiTheme& theme)
		{
			return DrawTransportBar(ctx, x, y, width, theme);
		}

		void FramePreview();
		const Asset::WModelAnimation* ActiveClip() const;
		bool HasSkinnedMesh() const;
		float AnimationClipDuration() const;

		std::string m_PendingPreviewCapture;
		std::string m_PanelId = "model:";
		std::string m_ViewId;
		uint64_t m_ViewRevision = 0;
		struct NameEdit { std::string Baseline, Text; };
		// Node indices are compacted after deleting a socket. Keep an editor-only
		// key with each surviving node and never reuse the key of a removed one.
		std::vector<uint64_t> m_NodeKeys;
		uint64_t m_LastNodeKey = 0, m_NodeLayout = 0, m_ViewNodeLayout = 0;
		std::unordered_map<std::string, std::unordered_map<uint64_t, NameEdit>> m_NodeNames;
		mutable std::string m_PanelTitle;
		mutable uint32_t m_TitleGeneration = 0;
		Editor::AssetBindingHistory m_AssetHistory;
		std::string m_LogicalPath;
		std::string m_Status;
		bool m_StatusIsError = false;
		Ref<Mesh> m_Mesh;
		std::vector<Ref<Material>> m_SlotMaterials;
		Asset::WModelData m_Data;
		bool m_DataValid = false;
		std::string m_SourceLogical;
		bool m_SourceExists = false;
		bool m_NeedsReimport = false;
		std::string m_SyncDetail;
		Asset::ModelImportSettings m_Settings;
		bool m_SettingsLoaded = false;
		bool m_SettingsFromAsset = false;
		bool m_SettingsDirty = false;
		double m_NextSyncCheck = 0.0;
		struct AsyncSyncCheckResult
		{
			std::string SourceLogical;
			std::uintmax_t DiskSize = 0;
			std::filesystem::file_time_type DiskMtime {};
			bool HasDiskStamp = false;
			AssetFingerprint Fingerprint {};
		};
		std::future<AsyncSyncCheckResult> m_AsyncSyncFuture;
		bool m_AsyncSyncRunning = false;
		struct AsyncModelLoadResult
		{
			uint64_t Revision = 0;
			std::string LogicalPath;
			Ref<Mesh> LoadedMesh;
			Asset::WModelData Metadata;
			bool MetadataLoaded = false;
			std::string Digest;
			std::string Error;
		};
		std::future<AsyncModelLoadResult> m_AsyncLoadFuture;
		bool m_AsyncLoadRunning = false;
		uint64_t m_AsyncLoadRevision = 0;
		std::uintmax_t m_LastSourceDiskSize = 0;
		std::filesystem::file_time_type m_LastSourceDiskMtime {};
		bool m_HasSourceDiskStamp = false;
		AssetFingerprint m_CachedSourceFingerprint {};
		bool m_HasSourceFingerprint = false;

		uint32_t m_PreviewWidth = 0;
		uint32_t m_PreviewHeight = 0;
		void* m_PreviewTextureHandle = nullptr;
		uint64_t m_PreviewTextureId = 0;
		uint32_t m_UiTextureGeneration = 0;
		uint64_t m_RegisteredThumbnailTexId = 0;
		uint32_t m_RegisteredThumbnailW = 0;
		uint32_t m_RegisteredThumbnailH = 0;
		std::string m_RegisteredThumbnailPath;
		int m_PreviewCaptureFrame = 0;
		int m_PreviewCaptureWritten = 0;
		void* m_GpuDevice = nullptr;
		bool m_Orbiting = false;
		float m_OrbitYaw = 0.6f;
		float m_OrbitPitch = 0.25f;
		float m_CameraDistance = 4.0f;
		float m_MinDistance = 0.5f;
		float m_MaxDistance = 200.0f;
		glm::vec3 m_Focus { 0.0f };
		glm::vec2 m_LastMouse { 0.0f };

		bool m_ShowGrid = true;
		bool m_ShowWireframe = false;
		bool m_ShowMesh = true;
		std::string m_PreviewMeshPath;
		bool m_ShowGizmo = true;
		bool m_ShowBounds = false;
		glm::mat4 m_LastCameraView { 1.0f };
		glm::mat4 m_LastCameraProj { 1.0f };

		bool m_AnimPlaying = false;
		bool m_AnimLoop = true;
		float m_AnimSpeed = 1.0f;
		float m_AnimTime = 0.0f;
		double m_LastAnimClock = 0.0;
		bool m_AnimClockValid = false;
		int m_AnimClipIndex = 0;
		bool m_Scrubbing = false;
		bool m_TimelineShowFrames = false;

		// 0: Overview, 1: Materials, 2: Skeleton, 3: Import Settings, 4: Clips, 5: LOD, 6: Collision
		int m_ActiveTab = 0;
		float m_TabScroll[7] = { 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f };
		float m_TabContentHeight[7] = { 400.0f, 400.0f, 400.0f, 400.0f, 400.0f, 400.0f, 400.0f };
		float m_RightPanelWidth = 440.0f;
		int m_ActiveDomain = 0;
		int m_DomainSubTabs[3] = { 0, 2, 6 };
		std::string m_SkeletonFilter;
		std::unordered_set<std::string> m_SkeletonCollapsed;
		std::unordered_set<int> m_SkeletonCollapsedNodes;
		float m_SkeletonTreeScroll = 0.0f;
		float m_SkeletonTreeContentHeight = 0.0f;
		float m_NodeInspectorScroll = 0.0f;

		struct LODConfigItem
		{
			float Ratio = 0.5f;
			float Distance = 25.0f;
		};

		struct AsyncLODGenResult
		{
			bool Success = false;
			std::string Error;
			std::vector<GeneratedLODAsset> Assets;
		};

		struct AsyncLODSaveResult
		{
			bool Success = false;
			std::string Error;
			std::vector<std::string> SavedPaths;
		};

		std::vector<LODConfigItem> m_LODConfigs {
			{ 0.50f, 25.0f },
			{ 0.25f, 60.0f }
		};
		bool m_LODPreserveBorders = true;
		int m_PreviewLODIndex = 0; // 0 = Base (LOD0), 1 ~ 8 = LOD 1 ~ 8
		std::vector<GeneratedLODAsset> m_GeneratedLODs;
		Ref<Mesh> m_LODMeshes[9]; // [0]=unused, [1..8]=LOD1..8
		std::string m_LODStatusMessage;
		bool m_LODStatusIsError = false;

		std::future<AsyncLODGenResult> m_AsyncGenFuture;
		bool m_AsyncGenRunning = false;
		std::chrono::high_resolution_clock::time_point m_AsyncGenStartTime {};

		std::future<AsyncLODSaveResult> m_AsyncSaveFuture;
		bool m_AsyncSaveRunning = false;
		std::chrono::high_resolution_clock::time_point m_AsyncSaveStartTime {};

		void PollAsyncLODTasks(PanelHost& host);

		int m_SelectedNode = -1;
		int32_t m_SelectedNodeParent = -1;
		glm::vec3 m_SelectedNodeTranslation { 0.0f };
		glm::vec3 m_SelectedNodeRotationEuler { 0.0f };
		glm::vec3 m_SelectedNodeScale { 1.0f };

		bool m_ShowBones = true;
		bool m_ShowBoneNames = false;
		bool m_ShowJointAxes = false;
		bool m_OccludeBackBounds = true;
		bool m_ToolbarCollapsed = false;
		bool m_DisplayModesOpen = false;
		bool m_CameraMenuOpen = false;

		bool m_NewClipOpen = false;
		std::string m_NewClipNameBuffer = "NewClip";
		float m_NewClipDurationBuffer = 1.0f;
		bool m_SplitClipOpen = false;
		float m_SplitStart = 0.0f;
		float m_SplitEnd = 1.0f;
		std::string m_ClipRenameBuffer;
		int m_ClipRenameIndex = -1;
		bool m_ShowAnimatedChannels = false;

		bool m_IsWClipMode = false;
		bool m_IsWPsdMode = false;
		PoseSpaceDeformerData m_PsdData;
		PoseSpaceDeformerSolver m_PsdSolver;
		int m_SelectedPsdSample = -1;
		std::vector<Asset::AnimationNotifyState> m_EditingNotifyStates;
		std::vector<Asset::AnimationSyncMarker> m_EditingSyncMarkers;
		std::string m_NewNotifyName { "AttackWindow" };
		std::string m_NewNotifyPayload { "hitbox" };
		std::string m_NewMarkerName { "FootL" };
		bool m_ClipMetaDirty = false;

		std::string m_RetargetTargetSkelPath { "engine/models/characters/mannequin.wskeleton" };
		SkeletonRetargetMap m_RetargetMap;
		bool m_RetargetMapComputed = false;
		std::string m_RetargetStatus;
		bool m_RetargetStatusError = false;
		std::string m_LastRetargetedClipPath;

		bool m_TransparentSkipWarned = false;
		bool m_SkinnedSubmitWarned = false;
		struct LineEdge
		{
			glm::vec3 p0 { 0.0f };
			glm::vec3 p1 { 0.0f };
			int32_t JointIndex = -1;
		};
		bool m_ShowCollisionWireframe = true;
		bool m_PreviewRestPose = false;
		uint8_t m_PreviewSkinningMode = 0; // 0=LBS, 1=DQS
		std::vector<float> m_PreviewMorphWeights;
		std::unordered_map<int32_t, glm::vec3> m_PreviewNodeEulerOffsets;
		bool m_HasPreviewPoseOffsetsCache = false;
		uint8_t m_SelectedCollisionChannel = 0;
		uint32_t m_BakeHullCount = 4;
		float m_BakeConcavityThreshold = 0.05f;
		uint32_t m_BakeMaxVerticesPerHull = 32;
		uint8_t m_SelectedCollisionType = 1; // 0=None, 1=AutoConvex, 2=BoundingBox
		std::string m_SelectedCollisionProfile = "Default";
		std::vector<ConvexHull> m_CollisionHulls;
		std::vector<LineEdge> m_CachedCollisionEdges;
		std::vector<std::pair<glm::vec3, int32_t>> m_CachedCollisionPoints;
		double m_CollisionBakeTimeMs = 0.0;
		std::string m_CollisionStatusMessage;
		bool m_CollisionStatusIsError = false;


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
		Rhi::Handle<Rhi::DescriptorSet> m_PreviewCameraSet;
		Rhi::Handle<Rhi::Shader> m_PreviewLineShader;
		Rhi::Handle<Rhi::Pipeline> m_PreviewLinePipeline;
		std::array<Rhi::Handle<Rhi::Buffer>, Renderer::FramesInFlight> m_PreviewLineBuffers {};
		std::array<uint32_t, Renderer::FramesInFlight> m_PreviewLineCapacities {};
		std::array<uint64_t, Renderer::FramesInFlight> m_PreviewGridUploadedGen {};
		std::array<uint32_t, Renderer::FramesInFlight> m_PreviewGridUploadedVerts {};

		mutable MeshBounds m_CachedWorldBounds {};
		mutable bool m_WorldBoundsValid = false;

		mutable std::vector<PreviewLineVertex> m_CachedGridLines;
		mutable bool m_GridCacheValid = false;
		mutable glm::vec3 m_CachedGridFocus { 0.0f };
		mutable float m_CachedGridDist = -1.0f;
		mutable glm::vec3 m_CachedGridAxisX { 0.0f };
		mutable glm::vec3 m_CachedGridAxisZ { 0.0f };
		mutable uint64_t m_GridCacheGen = 1;

		std::vector<std::vector<glm::mat4>> m_CachedSkinPalettes;
		std::vector<glm::mat4> m_CachedNodeWorld;
		bool m_PoseCacheValid = false;
		int m_PoseCacheClipIndex = -1;
		float m_PoseCacheAnimTime = -1.0f;
		bool m_PoseCacheRestPose = false;
		uint64_t m_PoseRevision = 1;
		uint64_t m_PoseCacheRevision = 0;
	};
}
