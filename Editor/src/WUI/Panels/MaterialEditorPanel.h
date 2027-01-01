#pragma once

#include "WUI/Common/EditorPanel.h"
#include "WUI/Common/MaterialSlotEdit.h"
#include "World/Renderer/EditorCamera3D.h"
#include "WUI/Language/SlangCompletion.h"
#include "WUI/Language/SlangHighlight.h"
#include "World/Renderer/Material.h"
#include "World/Renderer/MaterialLibrary.h"
#include "World/Renderer/MaterialParams.h"
#include "World/Renderer/MaterialSurface.h"
#include "World/Renderer/Mesh.h"
#include "World/Renderer/Renderer.h"
#include "World/Renderer/Renderer3D.h"
#include "World/RHI/Rhi.h"
#include "World/WUI/WuiTextBuffer.h"

#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <future>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace World
{
	//
	//
	class MaterialEditorPanel final : public EditorPanel
	{
		friend class EditorDocumentSession;
		void BindDocumentView(class EditorViewState& view);

	public:
		MaterialEditorPanel();
		explicit MaterialEditorPanel(std::string materialPath);
		~MaterialEditorPanel() override;

		const char* Id() const override { return m_PanelId.c_str(); }
		const char* Title() const override;
		void OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host) override;
		bool CanDocumentHistory(bool redo) const override;
		bool HandleDocumentHistory(bool redo) override;
		bool OnShortcut(uint32_t keyCode, bool ctrl, bool shift, bool alt) override;

		void CollectDrafts(PanelHost& host, std::vector<EditorDraft>& out) override;
		bool RestoreDraft(PanelHost& host, const std::string& key, const std::string& bytes, std::string& error) override;
		void OpenMaterial(const std::string& path);
		void OpenShaderDocument(const std::string& path);
		bool IsShaderDocument() const { return m_ShaderMode; }
		const std::string& GetShaderPath() const { return m_ShaderPath; }
		bool HasMaterial() const { return m_Material != nullptr; }
		const std::string& GetMaterialPath() const { return m_Path; }
		void SetMaterialPathForPanel(const std::string& path);
		void RequestPreviewCapture(const std::string& path) { m_PendingPreviewCapture = path; }
		const Ref<Material>& GetMaterial() const { return m_Material; }

	private:
// ----------------------------------------------------------------------------
		enum class PreviewMesh : uint8_t { Sphere = 0, Cube = 1, Plane = 2 };
		enum class PreviewBackground : uint8_t { Solid = 0, Gradient = 1 };
		enum class PreviewLighting : uint8_t { ThreePoint = 0, Single = 1 };
		enum class PreviewDisplay : uint8_t { Lit, BaseColor, Emissive };

		struct ValidationEntry
		{
			std::string Field;
			std::string Text;
			std::string Severity; // "missing" / "range" / "unreferenced"
		};

		struct RowPlan
		{
			std::string Group;
			std::string Key;
			std::string ControlId;
			std::string Label;
			std::string Doc;
			std::string Value;
			bool ReadOnly = false;
			bool Modified = false;
			bool HasReset = false;
			float Height = 26.0f;
// ----------------------------------------------------------------------------
			bool HasField = false;
			MaterialField Field = MaterialField::Name;
			bool Override = false;
			int SpecIndex = -1;
			std::string InactiveReason;
			bool Stacked = false;
			bool Nested = false;
			bool TextureButton = false;
		};

// ----------------------------------------------------------------------------
		std::string m_PanelId = "material:";
		std::string m_ViewId;
		const std::string& ViewId() const { return m_ViewId.empty() ? m_PanelId : m_ViewId; }
		std::string m_TitleStem;
		mutable std::string m_PanelTitle;
		mutable uint32_t m_TitleGeneration = 0;
		Ref<Material> m_Material;
		std::string m_MaterialDiskText;
		bool ReloadMaterialDraft();
		void SetMaterialHistoryBaseline(bool clear);
		void RecordMaterialChange(bool mouseDown);
		MaterialDocument m_HistoryHead;
		std::vector<MaterialDocument> m_UndoMaterial, m_RedoMaterial;
		std::string m_SavedMaterial, m_HistoryText;
		uint64_t m_EditSerial = 0;
		uint32_t m_SeenMaterialRevision = 0;
		bool m_HistoryDrag = false;
		uint64_t m_HistoryDragSerial = 0;
		bool m_HistoryReadOnly = false;
		bool m_PendingMaterialSave = false;
		bool m_ShaderDiagnosticExpanded = false;
		int m_ShaderDiagnosticFirst = 0;

// ----------------------------------------------------------------------------
		bool m_ShaderMode = false;
		std::string m_ShaderPath;
		bool m_ShaderIsLibrary = false;
		bool m_ShaderParamsOpen = true;
		Wui::WuiTextBuffer m_ShaderBuffer;
		SlangHighlightCache m_ShaderHighlight;
		SlangCompletionIndex m_ShaderCompletion;
		uint64_t m_ShaderCompletionRevision = ~0ull;
		std::vector<MaterialParamDecl> m_ShaderParams;
		std::string m_ShaderParseError;
		int m_ShaderErrorLine = 0;
		std::string m_ShaderStatus;
		bool m_ShaderStatusIsError = false;
		bool m_PendingShaderSave = false;
		bool m_PendingShaderRevert = false;
		bool m_PendingShaderFormat = false;
		bool m_ShaderCompileScheduled = false;
		float m_ShaderCodeColumnWidth = 0.0f;
		float m_ShaderZoom = 1.0f;
		double m_ShaderZoomIndicatorUntil = 0.0;
// ----------------------------------------------------------------------------
		struct ShaderDiagnostic
		{
			std::string Severity;   // "error" / "warning"
			int Line = 0;
			int Column = 0;
			std::string Message;
			bool InUserSource = false;
		};
		enum class ShaderDiagnosticClass : uint8_t
		{
			Other = 0,
			Truncation,
			Syntax,
			MissingReturn,
			Sampler,
			Entry,
		};
		struct ShaderCompileRequest
		{
			uint64_t Serial = 0;
			std::string Source;
			std::string PermutationKey;
			SurfaceShaderBackend Target = SurfaceShaderBackend::VulkanSpirV;
			std::vector<std::filesystem::path> IncludeRoots;
		};
		struct ShaderCompileOutcome
		{
			uint64_t Serial = 0;
			bool Success = false;
			bool CacheHit = false;
			std::string Source;
			SurfaceArtifact Artifact;
			std::vector<ShaderDiagnostic> Diagnostics;
			std::string RawToolOutput;
			double ElapsedMs = 0.0;
		};
		static constexpr double kShaderCompileDebounceSeconds = 0.35;
		static constexpr double kShaderDiagnosticsSettleSeconds = 1.0;
		static constexpr double kShaderDiskPollSeconds = 0.75;
		std::string m_ShaderCompileStatus;
		bool m_ShaderCompileFailed = false;
		std::vector<ShaderDiagnostic> m_ShaderDiagnostics;
		std::thread m_ShaderCompileThread;
		std::mutex m_ShaderCompileMutex;
		std::condition_variable m_ShaderCompileCv;
		ShaderCompileRequest m_ShaderCompileRequest;
		bool m_ShaderCompileRequestPending = false;
		ShaderCompileOutcome m_ShaderCompileOutcome;
		bool m_ShaderCompileResultReady = false;
		bool m_ShaderCompileThreadStop = false;
		uint64_t m_ShaderCompileSerial = 0;
		bool m_ShaderCompileInFlight = false;
		uint64_t m_ShaderRequestedRevision = ~0ull;
		uint64_t m_ShaderSeenRevision = 0;
		double m_ShaderEditTime = 0.0;
		double m_ShaderLastEditTime = 0.0;
		double m_ShaderCompileDispatchedTime = 0.0;
		bool m_ShaderForceCompile = false;
		std::string m_ShaderDiskText;
		std::string m_ShaderInstalledKey;
		uint64_t m_ShaderInstalledVersion = 0;
		SurfaceArtifact m_ShaderLastArtifact;
		std::string m_ShaderLastArtifactSource;
		std::filesystem::file_time_type m_ShaderDiskWriteTime {};
		uintmax_t m_ShaderDiskSize = 0;
		bool m_ShaderDiskStampValid = false;
		double m_ShaderDiskPollTime = 0.0;
		bool m_ShaderDiskChangedNotice = false;
		std::map<std::string, bool> m_ShaderGroupOpen;
		std::map<std::string, std::string> m_ShaderParamTextBuffers;
		uint64_t m_ShaderPendingRevision = 0;
		std::string m_ShaderPendingParamName;
		std::string m_ShaderPendingParamValue;
// ----------------------------------------------------------------------------
		struct ShaderColorSwatch
		{
			int Line = -1;
			std::string Name;
			glm::vec4 Rgba { 1.0f };
			std::string Hex;
		};
		std::vector<ShaderColorSwatch> m_ShaderColorSwatches;
		uint64_t m_ShaderColorSwatchRevision = ~0ull;
		std::string m_Path;
		std::string m_NewPathBuffer;
		bool m_NewPathAttempted = false;
		std::string m_Status;
		bool m_StatusIsError = false;
		std::string m_LoadError;
		std::string m_TextureChoiceNote;

// ----------------------------------------------------------------------------
		std::string m_Search;
		float m_ScrollY = 0.0f;
		bool m_SectionOpen[6] = { true, true, true, true, false, false };
		std::string m_RevealField;
		int m_RevealFrames = 0;
		std::string m_NameBuffer;
		std::string m_NameBaseline;
		bool m_SyncNameBuffer = false;

// ----------------------------------------------------------------------------
		bool m_AssignUndoValid = false;
		Entity m_AssignUndoEntity;
		std::string m_AssignUndoPath;
		std::string m_AssignUndoTarget;
		struct RefEntry
		{
			std::string Path;
			std::string Type;   // scene / prefab / model
		};
		std::vector<RefEntry> m_Refs;
		std::string m_RefsPath;
		std::string m_RefsError;
		double m_RefsTime = 0.0;
		bool m_RefsOpen = false;
		bool m_SaveAsOpen = false;
		uint32_t m_SaveAsOpenedFrame = 0;
		std::string m_SaveAsName;
		std::vector<std::string> m_SaveAsFolders;
		int m_SaveAsFolderIndex = 0;
		std::string m_SaveAsFailure;
		std::string m_SaveAsFailureFor;
		bool m_TemplateModalOpen = false;
		uint32_t m_TemplateOpenedFrame = 0;
		int m_TemplateIndex = 0;
		bool m_TemplatePreserveAppearance = true;

// ----------------------------------------------------------------------------
		std::vector<ValidationEntry> m_Validation;
		uint32_t m_ValidationRevision = 0;
		std::string m_ValidationPath;
		double m_ValidationTime = 0.0;

// ----------------------------------------------------------------------------
		PreviewMesh m_PreviewMesh = PreviewMesh::Sphere;
		PreviewBackground m_PreviewBackground = PreviewBackground::Solid;
		PreviewLighting m_PreviewLighting = PreviewLighting::ThreePoint;
		float m_LightIntensity = 1.0f;
		float m_LightAzimuth = 35.0f;
		float m_LightElevation = 45.0f;
		bool m_ShowWireframe = false;
		bool m_ShowNormals = false;
		bool m_ShowUvChecker = false;
		Ref<Mesh> m_PreviewMeshes[3];
		Ref<Mesh> m_CheckLightMesh;
		Ref<Mesh> m_CheckDarkMesh;
		Ref<Mesh> m_WireMesh;
		Ref<Mesh> m_NormalMesh;
		int m_DerivedMeshFor = -1;
		Ref<Material> m_OverrideLight;
		Ref<Material> m_OverrideDark;
		Ref<Material> m_OverrideWire;
		Ref<Material> m_OverrideNormal;

		const Ref<Mesh>& PreviewMeshFor(PreviewMesh kind);
		void BuildDerivedMeshes();
		void EnsureOverrideMaterials();
		float DrawHeader(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host);
// ----------------------------------------------------------------------------
		float DrawShaderDocument(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host);
		float DrawShaderHeader(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host);
		void DrawShaderCode(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host);
		void EnsureShaderIndex();
		void DumpShaderTokens(const char* path);
		void RefreshShaderColorSwatches();
		void DrawShaderColorSwatch(Wui::WuiContext& ctx, const Wui::WuiTheme& theme,
			const ShaderColorSwatch& swatch, const Wui::WuiRect& lineRect, float textEndX);
		float DrawShaderParams(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host);
		void LoadShaderFromDisk();
		void SaveShaderDocument(bool overwrite = false);
		void SaveShaderCopy(PanelHost& host);
		void ApplyShaderFormat();
// ----------------------------------------------------------------------------
		void PumpShaderCompile(double now);
		void DispatchShaderCompile(const std::string& source);
		void ShaderCompileWorkerLoop();
		void ApplyShaderCompileOutcome(const ShaderCompileOutcome& outcome);
		bool PreviewParamTableMatchesMaterial() const;
		std::string ShaderPathKey() const;
		std::string ShaderPreviewKey() const;
		void PollShaderDiskChange(double now);
		void RecordShaderDiskStamp(const std::string& text);
		float DrawShaderDiagnostics(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host);
		static std::string FormatShaderDiagnostic(const ShaderDiagnostic& diagnostic);
// ----------------------------------------------------------------------------
		static std::string ShaderDiagnosticCode(const std::string& message);
		static ShaderDiagnosticClass ClassifyShaderDiagnostic(const ShaderDiagnostic& diagnostic);
		static std::string ShaderDiagnosticHelp(const ShaderDiagnostic& diagnostic);
		std::string ShaderCompileStatusLine() const;
		bool ShaderDiagnosticsUnsettled() const;
		void RefreshShaderParams();
		bool WriteShaderParamDefault(MaterialParamDecl decl, const std::string& valueText);
		void ApplyShaderDefaultsToPreview();
		void ApplyShaderParamLivePreview(const MaterialParamDecl& decl, const std::string& valueText);
		bool DrawShaderParamControl(Wui::WuiContext& ctx, PanelHost& host, const Wui::WuiTheme& theme,
			const MaterialParamDecl& decl, const Wui::WuiRect& controlRect, const std::string& current,
			std::string* outText);
		struct TextureRowLayout
		{
			bool StackLabel = false;
			float Height = 26.0f;
		};
		TextureRowLayout TextureRowLayoutFor(const Wui::WuiTheme& theme, float inlineControlWidth,
			float stackedControlWidth, bool withError) const;
		float ShaderTextureInlineControlWidth(float columnWidth, float labelWidthIn) const;
		float ShaderTextureStackedControlWidth(float columnWidth) const;
		float DrawParameters(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host);
// ----------------------------------------------------------------------------
		//
		void DrawParameterRow(Wui::WuiContext& ctx, PanelHost& host, const Wui::WuiTheme& theme, const RowPlan& row,
			float x, float y, float width, bool stacked, float labelWidthOverride = -1.0f,
			bool gridCell = false);
// ----------------------------------------------------------------------------
		float DrawPreview(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host);
		void FramePreview();
		void RevealMaterialOnDisk();
		// ---- U25-M2 ----
		void RefreshReferences(double now, bool force);
		void PollReferencesScan();
		struct AsyncRefScanResult
		{
			std::string Path;
			std::vector<RefEntry> Refs;
			std::string Error;
		};
		std::future<AsyncRefScanResult> m_RefsFuture;
		bool m_RefsRunning = false;
		std::string m_RefsScannedPath;
		float DrawReferences(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host);
		void AssignToSelection(PanelHost& host);
		void UndoAssign(PanelHost& host);
		void OpenSaveAsModal(Wui::WuiContext& ctx, PanelHost& host);
		void CloseSaveAsModal(Wui::WuiContext& ctx, PanelHost& host);
		void DrawSaveAsModal(Wui::WuiContext& ctx, PanelHost& host);
		std::string SaveAsTarget() const;
		std::string SaveAsNameError() const;
		bool DrawTextureReference(Wui::WuiContext& ctx, PanelHost& host, Wui::WuiId id,
			const Wui::WuiRect& rect, const std::string& label, const std::string& tooltip,
			const std::string& current, std::string& assigned);
		void RegisterHeaderDrop(const Wui::WuiContext& ctx, PanelHost& host, const Wui::WuiRect& rect);
		bool TakeHeaderDrop(Wui::WuiContext& ctx, PanelHost& host);
		void RequestOpenMaterial(Wui::WuiContext& ctx, const std::string& path, PanelHost& host);
		void OpenTemplateModal(Wui::WuiContext& ctx);
		void CloseTemplateModal(Wui::WuiContext& ctx);
		void DrawTemplateModal(Wui::WuiContext& ctx, PanelHost& host);
		bool HasPanelModal() const { return m_SaveAsOpen || m_TemplateModalOpen || m_ReloadOpen || m_ExtractOpen; }
		static bool PayloadToLogical(const std::string& payload, std::string* logical);
		bool FieldModified(const std::string& key) const;
// ----------------------------------------------------------------------------
		enum class FieldState : uint8_t { Override = 0, Inherited = 1, EngineDefault = 2 };
		FieldState StateOfField(MaterialField field) const;
		static const char* FieldStateName(FieldState state);
		std::string FieldStateDoc(const RowPlan& row, FieldState state) const;
		static bool FieldForKey(const std::string& key, MaterialField* field);
		int GroupOverrideCount(const std::string& groupKey) const;
		void OpenParentMaterial(Wui::WuiContext& ctx, PanelHost& host);
		void SetFieldToDefault(const std::string& key);
		void ResetAllMaterialFields();
		void RefreshValidation(double now);
		void SaveCurrent(PanelHost& host);
		bool TextureFieldHasIssue(const std::string& key) const;
		void ResetFocusAfterPanelBlankClick(Wui::WuiContext& ctx, const Wui::WuiRect& panelRect,
			Wui::WuiId focusAtFrameStart);
		void NoteFocusOwningRect(const Wui::WuiRect& rect) { m_FocusOwningRects.push_back(rect); }
		std::vector<Wui::WuiRect> m_FocusOwningRects;
#include "MaterialEditorPanel_AssetState.inl"
#include "MaterialEditorPanel_PreviewState.inl"
#include "MaterialEditorPanel_FieldState.inl"
#include "MaterialEditorPanel_LocalState.inl"
	};
}
