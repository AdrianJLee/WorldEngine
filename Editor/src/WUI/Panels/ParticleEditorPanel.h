#pragma once

#include "WUI/Common/EditorPanel.h"
#include "WUI/Panels/SoundEventEditorPanel_Drafts.h"
#include "World/Renderer/ParticleAsset.h"
#include "World/Renderer/VfxModule.h"
#include "World/Renderer/VfxComputeGenerator.h"
#include "World/Renderer/ParticleSystem.h"
#include "World/Renderer/SceneRenderer.h"
#include "World/Scene/Scene.h"
#include "World/Scene/Entity.h"
#include "World/WUI/WuiTextureRegistry.h"
#include "World/WUI/WuiTextBuffer.h"
#include "World/WUI/WuiCodeEditor.h"
#include "World/Math/Curve/ColorGradient.h"
#include "World/Math/Curve/CubicBezierCurve.h"

#include <glm/glm.hpp>
#include <string>
#include <vector>
#include <memory>

namespace World
{
	enum class ParticleEditorViewMode : uint8_t
	{
		Visual = 0,
		CustomModule = 1,
		SlangShader = 2,
		DataManifest = 3
	};

	enum class ParticleViewportDisplayMode : uint8_t
	{
		Lit = 0,
		Unlit = 1,
		Heatmap = 2,
		Bounds = 3
	};

	enum class CurveTarget : uint8_t
	{
		Size = 0,
		Alpha = 1,
		Speed = 2,
		Rotation = 3,
		Shockwave = 4
	};

	enum class ParticleGizmoHandleId : int
	{
		None = -1,
		ConeBaseRadius = 1,
		ConeTopAngle = 2,
		ConeHeight = 3,
		SphereRadiusX = 10,
		SphereRadiusY = 11,
		SphereRadiusZ = 12,
		BoxExtentPosX = 20,
		BoxExtentNegX = 21,
		BoxExtentPosY = 22,
		BoxExtentNegY = 23,
		BoxExtentPosZ = 24,
		BoxExtentNegZ = 25
	};

	struct EmitterExtendedState
	{
		float LifetimeVariance = 0.2f;

		float ConeAngle = 30.0f;
		float ConeRadius = 0.5f;
		float ConeHeight = 1.5f;
		float SphereRadius = 1.0f;
		glm::vec3 BoxExtents { 1.0f, 1.0f, 1.0f };

		float CurlNoiseStrength = 0.0f;
		float CurlNoiseFrequency = 1.0f;
		uint32_t CurlNoiseOctaves = 1;

		glm::vec3 PointAttractorCenter { 0.0f, 1.0f, 0.0f };
		float PointAttractorStrength = 0.0f;
		float PointAttractorRadius = 5.0f;

		float InitialRotationDeg = 0.0f;
		float AngularVelocityDeg = 0.0f;

		bool RibbonEnabled = false;
		float RibbonLength = 1.0f;
		float RibbonWidth = 0.1f;

		bool MeshEnabled = false;
		int MeshType = 0; // 0=Cube, 1=Pyramid, 2=Sphere

		bool LightEnabled = false;
		float LightRadius = 3.0f;
		float LightIntensity = 1.0f;

		bool ModuleBurstEnabled = true;
		bool ModuleCurlNoiseEnabled = false;
		bool ModuleAttractorEnabled = false;
		bool ModuleRibbonEnabled = false;
		bool ModuleMeshEnabled = false;
		bool ModuleLightEnabled = false;
		bool OutlinerModulesExpanded = false;
	};

	class ParticleEditorPanel final : public EditorPanel
	{
		friend class EditorDocumentSession;
		void BindDocumentView(class EditorViewState& view);

	public:
		ParticleEditorPanel();
		~ParticleEditorPanel() override;

		const char* Id() const override { return "particle_editor"; }
		const char* Title() const override { return m_PanelTitle.c_str(); }

		void OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host) override;
		void RequestPreviewCapture(const std::string& path) { m_PendingPreviewCapture = path; }
		void CollectDrafts(PanelHost& host, std::vector<EditorDraft>& out) override;
		bool RestoreDraft(PanelHost& host, const std::string& key, const std::string& bytes, std::string& error) override;
		bool OnShortcut(uint32_t keyCode, bool ctrl, bool shift, bool alt) override;

		static void RequestOpenAsset(const std::string& path);
		void LoadAsset(const std::string& path);
		void SaveAsset();
		void NewAsset();

		void PushUndoSnapshot();
		void Undo();
		void Redo();
		bool CanDocumentHistory(bool redo) const override { return !m_ReadOnly && (redo ? CanRedo() : CanUndo()); }
		bool HandleDocumentHistory(bool redo) override
		{
			if (CanDocumentHistory(redo)) { if (redo) Redo(); else Undo(); }
			return true;
		}
		bool CanUndo() const noexcept { return !m_UndoStack.empty(); }
		bool CanRedo() const noexcept { return !m_RedoStack.empty(); }

		void AddModuleToSelectedEmitter(const VfxModule& module);
		void RemoveModuleFromSelectedEmitter(size_t moduleIndex);
		void MoveModuleUp(size_t moduleIndex);
		void MoveModuleDown(size_t moduleIndex);
		void CompileAndApplySlangShader();
		void SyncSlangShaderFromModules();

		void RenderSlangShaderView(Wui::WuiContext& ctx, const Wui::WuiRect& rect, const Wui::WuiTheme& theme, PanelHost& host);
		void RenderDataView(Wui::WuiContext& ctx, const Wui::WuiRect& rect, const Wui::WuiTheme& theme, PanelHost& host);
		float GetModuleCardHeight(const VfxModule& mod, size_t modIdx) const;
		void RenderModuleCard(Wui::WuiContext& ctx, VfxModule& mod, size_t modIdx, float cardX, float& curY, float cardW, const Wui::WuiTheme& theme, PanelHost& host);

		void AddEmitterFromTemplate(const std::string& templateType);
		void CloneSelectedEmitter();
		void DeleteSelectedEmitter();
		void MoveEmitterUp();
		void MoveEmitterDown();

		void ResetCamera();
		void FocusSelectedEmitter();

		void ApplyCodeToAsset();
		void SyncCodeFromAsset();

		const std::string& GetLoadedPath() const noexcept { return m_LoadedPath; }
		const ParticleAsset& GetAsset() const noexcept { return m_Asset; }
		bool IsDirty() const noexcept { return m_Dirty; }
		ParticleEditorViewMode GetViewMode() const noexcept { return m_ViewMode; }

	private:
		struct EffectDocument : WorkbenchDraft::Document
		{
			std::vector<ParticleAsset> UndoAssets, RedoAssets;
			std::unique_ptr<ParticleAsset> InactiveAsset;
			std::vector<std::vector<EmitterExtendedState>> UndoExtended, RedoExtended;
			std::vector<EmitterExtendedState> Extended;
			std::vector<bool> Solo, Mute, Locked;
			size_t Selected = 0;
			float Time = 0;
			bool Playing = true;
		};
		std::map<std::string, EffectDocument> m_Documents;
		std::string m_Key;
		bool m_Changed = false, m_UndoPushed = false, m_ReadOnly = false, m_CatalogRefresh = false;
		ParticleSystem m_PreviewParticles;
		ParticleAssetRegistry m_PreviewAssets;
		std::string m_PreviewPath;
		void Stash();
		void Capture(bool dragging = false);
		void Activate(const std::string& key, ParticleAsset next);
		bool SaveDocument(std::string key, std::string& error, std::string selected = {});
		void DrawSaveDialog(Wui::WuiContext& ctx, PanelHost& host);
		std::string m_SaveKey, m_SaveFolder, m_SaveName, m_SaveError;
		void MarkChanged() { m_Changed = m_Dirty = true; }
		std::string m_PanelTitle { "粒子特效编辑器 (WorldVFX 2.0)" };
		void SyncSimulationFromAsset();
		void StepSimulation(float dt);
		void EnsurePerEmitterState();
		bool IsEmitterActive(size_t index) const;
		bool IsEmitterLocked(size_t index) const;
		void ScrubToTime(float time);

		void RenderTopBar(Wui::WuiContext& ctx, const Wui::WuiRect& barRect, const Wui::WuiTheme& theme, PanelHost& host);
		void RenderOutliner(Wui::WuiContext& ctx, const Wui::WuiRect& outlinerRect, const Wui::WuiTheme& theme);
		void RenderViewport(Wui::WuiContext& ctx, const Wui::WuiRect& vpRect, const Wui::WuiTheme& theme, PanelHost& host);
		void RenderTimeline(Wui::WuiContext& ctx, const Wui::WuiRect& timelineRect, const Wui::WuiTheme& theme, PanelHost& host);
		void RenderInspector(Wui::WuiContext& ctx, const Wui::WuiRect& inspectorRect, const Wui::WuiTheme& theme, PanelHost& host);
		void RenderContextMenu(Wui::WuiContext& ctx, const Wui::WuiTheme& theme);
		void RenderCustomModuleMenu(Wui::WuiContext& ctx, const Wui::WuiTheme& theme);

		void RenderOrientationGimbal(Wui::WuiContext& ctx, const Wui::WuiRect& vpRect, const glm::mat4& viewMat, const Wui::WuiTheme& theme);
		void RenderInteractiveCurveWorkbench(Wui::WuiContext& ctx, const Wui::WuiRect& canvasRect, const Wui::WuiTheme& theme);
		void RenderEmbeddedCurveEditor(Wui::WuiContext& ctx, VfxModuleParam& param, size_t modIdx, size_t pIdx, const Wui::WuiRect& areaRect, const Wui::WuiTheme& theme);
		void RenderEmbeddedCurveEditor(Wui::WuiContext& ctx, CubicBezierCurve& curve, size_t modIdx, size_t pIdx, size_t subIdx, const Wui::WuiRect& areaRect, const Wui::WuiTheme& theme);
		void RenderMultiCurveEditor(Wui::WuiContext& ctx, CubicBezierCurve* curves, int curveCount, int& activeChannel, const std::vector<std::string>& channelNames, const std::vector<Wui::WuiColor>& channelColors, size_t modIdx, size_t pIdx, const Wui::WuiRect& areaRect, const Wui::WuiTheme& theme);

		static std::string s_PendingOpenPath;
		std::string m_LoadedPath;
		ParticleAsset m_Asset;
		bool m_Dirty = false;
		std::string m_StatusFeedback;
		std::string m_PendingPreviewCapture;
		// Emitter indices can be reused after a load, reorder, undo or removal.
		uint64_t m_AssetBindingRevision = 0;
		uint64_t m_ViewRevision = 0;
		size_t m_SelectedEmitterIndex = 0;

		std::vector<ParticleAsset> m_UndoStack;
		std::vector<ParticleAsset> m_RedoStack;
		std::vector<std::vector<EmitterExtendedState>> m_UndoExtendedStack;
		std::vector<std::vector<EmitterExtendedState>> m_RedoExtendedStack;

		ParticleEditorViewMode m_ViewMode = ParticleEditorViewMode::Visual;
		std::string m_CodeBuffer;
		float m_CodeScrollY = 0.0f;
		float m_SlangScrollY = 0.0f;
		int m_SelectedCodeLine = -1;

		std::string m_SlangShaderBuffer;
		std::string m_SlangCompileError;
		bool m_SlangCompileSuccess = false;
		bool m_AddModuleMenuOpen = false;
		std::unordered_map<std::string, bool> m_ModuleSourceExpanded;

		bool m_CustomModuleMenuOpen = false;
		glm::vec2 m_CustomModuleMenuPos { 0.0f };
		std::vector<VfxModule> m_ProjectCustomModules;
		int m_SelectedProjectModuleIndex = -1;
		VfxModule m_EditingCustomModule;
		std::string m_NewParamNameBuffer;
		int m_NewParamTypeIndex = 0; // 0=Float, 1=Vec3, 2=Color
		float m_NewParamDefaultFloat = 1.0f;
		std::string m_CustomModuleCompileError;
		bool m_CustomModuleCompileSuccess = false;
		float m_CustomModuleListScrollY = 0.0f;
		float m_CustomModuleEditorScrollY = 0.0f;
		Wui::WuiTextBuffer m_CustomModuleCodeBuffer;
		int m_CustomModuleErrorLine = -1;
		float m_CustomModuleParamsScrollY = 0.0f;
		bool m_TemplateMenuOpen = false;

		void RefreshProjectCustomModules();
		void OpenCustomModuleEditor(const std::string& defaultName = "");
		void OpenExistingCustomModule(size_t index);
		void LoadCustomModuleTemplate(int templateIndex);
		static std::vector<std::pair<std::string, VfxModule>> GetBuiltinModuleTemplates();
		void RenderCustomModuleWorkspace(Wui::WuiContext& ctx, const Wui::WuiRect& workRect, const Wui::WuiTheme& theme, PanelHost& host);

		float m_OutlinerWidth = 270.0f;
		float m_TimelineHeight = 220.0f;
		float m_InspectorWidth = 340.0f;

		std::string m_FilterText;
		float m_OutlinerScrollY = 0.0f;

		int m_RenamingEmitterIndex = -1;
		char m_RenameBuffer[64] = {};
		bool m_NewEmitterMenuOpen = false;

		float m_CameraDistance = 6.0f;
		float m_OrbitYaw = 0.785f;
		float m_OrbitPitch = 0.45f;
		glm::vec3 m_CameraFocus { 0.0f, 1.0f, 0.0f };
		glm::vec3 m_TargetCameraFocus { 0.0f, 1.0f, 0.0f };
		bool m_IsOrbiting = false;
		bool m_IsPanning = false;
		glm::vec2 m_LastMousePos { 0.0f };

		ParticleViewportDisplayMode m_DisplayMode = ParticleViewportDisplayMode::Lit;
		bool m_HeatmapMode = false;
		bool m_BoundsMode = false;
		bool m_ShowSpawnGizmo = true;
		int m_HoveredGizmoHandle = -1;
		int m_ActiveGizmoHandle = -1;
		bool m_IsDraggingGizmo = false;
		float m_GizmoDragInitialParam = 0.0f;
		glm::vec2 m_GizmoDragStartPos { 0.0f };

		bool m_IsPlaying = true;
		float m_PlaybackSpeed = 1.0f;
		float m_SimTime = 0.0f;
		float m_TimelineDuration = 5.0f;
		bool m_IsScrubbing = false;
		bool m_TimelineCurvesExpanded = true;

		CurveTarget m_ActiveCurveTarget = CurveTarget::Size;
		int m_SelectedKeyframeIndex = 0;
		bool m_IsDraggingKeyframe = false;
		int m_InlineCurveModIdx = -1;
		int m_InlineCurveParamIdx = -1;
		int m_InlineCurveKfIdx = -1;
		bool m_IsDraggingInlineKf = false;
		bool m_IsDraggingInlineInHandle = false;
		bool m_IsDraggingInlineOutHandle = false;
		bool m_IsDraggingInHandle = false;
		bool m_IsDraggingOutHandle = false;
		glm::vec2 m_DragStartMouse { 0.0f };
		float m_DragKeyframeStartTime = 0.0f;
		float m_DragKeyframeStartVal = 0.0f;
		bool m_HoveredInHandle = false;
		bool m_HoveredOutHandle = false;
		int m_HoveredKeyframeIndex = -1;

		void EnsurePreviewResources();
		void ReleasePreviewResources();

		Ref<SceneRenderer> m_PreviewRenderer;
		Rhi::Device* m_PreviewGpuDevice = nullptr;
		Ref<Scene> m_PreviewScene;
		Entity m_PreviewEntity;
		uint32_t m_PreviewTextureId = 0;
		uint32_t m_UiTextureGeneration = ~0u;
		Rhi::Handle<Rhi::Texture> m_CurrentRenderedTexture;

		std::vector<std::unique_ptr<ParticlePool>> m_LivePools;

		std::vector<bool> m_EmitterSolo;
		std::vector<bool> m_EmitterMute;
		std::vector<bool> m_EmitterLocked;
		std::vector<ColorGradient> m_EmitterGradients;
		std::vector<CubicBezierCurve> m_EmitterSizeCurves;
		std::vector<CubicBezierCurve> m_EmitterAlphaCurves;
		std::vector<CubicBezierCurve> m_EmitterSpeedCurves;
		std::vector<CubicBezierCurve> m_EmitterRotationCurves;
		std::vector<CubicBezierCurve> m_EmitterShockwaveCurves;
		std::vector<std::string> m_EmitterCurveType;
		std::vector<EmitterExtendedState> m_EmitterExtended;

		bool m_ContextMenuOpen = false;
		glm::vec2 m_ContextMenuPos { 0.0f };
		size_t m_ContextMenuTargetEmitter = 0;
		int m_ContextMenuTargetCard = -1;
		ParticleEmitterLayer m_CopiedEmitter;
		bool m_HasCopiedEmitter = false;

		float m_InspectorScrollY = 0.0f;
		bool m_CardSpawningExpanded = true;
		bool m_CardShapeExpanded = true;
		bool m_CardForcesExpanded = true;
		bool m_CardSizeRotationExpanded = true;
		bool m_CardColorAlphaExpanded = true;
		bool m_CardRenderersExpanded = true;
		bool m_StageExpanded[4] = { true, true, true, true };
		int m_AddModuleStageTarget = -1;
		bool m_CardCollisionExpanded = true;
		bool m_AddModulePopupOpen = false;

		int m_CurvingModuleIndex = -1;
		void RenderSystemInspector(Wui::WuiContext& ctx, const Wui::WuiRect& inspectorRect, const Wui::WuiTheme& theme);
		void UpdateLiveSimulationSettings();
	};
}
