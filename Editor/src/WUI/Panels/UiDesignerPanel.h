#pragma once

#include "WUI/Common/EditorPanel.h"

#include "World/UI/UiDocument.h"
#include "World/UI/UiScreen.h"
#include "World/UI/UiPainter.h"
#include "World/UI/UiInputRouter.h"
#include "World/UI/UiHost.h"

#include "World/WUI/Widgets/WuiChrome.h"
#include "World/WUI/WuiComponentRegistry.h"
#include "WUI/UiDocumentSession.h"

#include <chrono>
#include <filesystem>
#include <functional>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace World
{
	//
	//
	//
	//
	class UiDesignerPanel final : public EditorPanel
	{
		friend class EditorDocumentSession;
		void BindDocumentView(class EditorViewState& view);
		std::string DocumentAssetPath() const;

	public:
		const char* Id() const override { return "ui_designer"; }
		const char* Title() const override { return m_PanelTitle.c_str(); }
		void OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host) override;

		bool CanDocumentHistory(bool redo) const override
		{
			return !m_ReadOnly && m_Session && !m_Session->HasConflicts() && (redo ? m_Session->CanRedo() : m_Session->CanUndo());
		}
		bool HandleDocumentHistory(bool redo) override
		{
			if (!m_ReadOnly && m_Session && !m_Session->HasConflicts())
			{
				if (redo) RedoDocument(); else UndoDocument();
			}
			return true;
		}
		static void RequestOpenPath(const std::string& logicalPath);
		bool OpenDocumentPath(const std::string& logicalPath);
		size_t PendingPropertyFields() const { return m_FieldDrafts.size(); }
		void DiscardPropertyFields() { m_FieldDrafts.clear(); m_SaveWarningRevision = 0; }
		static bool CreateThemeAsset(const std::string& source, const std::filesystem::path& target, std::string* error);

	private:
		std::string m_PanelTitle { "UI 设计器" };
		void ConsumeOpenRequest();
		bool LoadFrom(const std::filesystem::path& path);
		bool SaveTo(const std::filesystem::path& path);
		std::filesystem::path ResolveInputPath(const std::string& text);
		const std::filesystem::path& ContentRoot();
		void RebuildScreen();
		World::UI::UiNode* MutableSelectedNode();
		const World::UI::UiNode* SelectedNode() const;
		bool IsCollapsed(const std::string& nodeId) const;

		void RenderToolbar(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host);
		void RenderOutline(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host);
		void RenderNodePalette(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host);
		void RenderCanvas(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host);
		void RenderProperties(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host);
		void AppendOutlineItems(const std::vector<World::UI::UiNode>& nodes, int depth,
			std::vector<Wui::TreeViewItem>& out);
		float PropertyContentHeight(const World::UI::UiNode* node) const;

		void BeginOutlineRename(const std::string& nodeId);
		void CancelOutlineRename();
		std::string OutlineRenameError(const std::string& oldId, const std::string& newId) const;
		bool RenameNode(const std::string& oldId, const std::string& newId, std::string* error);
		bool CommitOutlineRename(const std::string& newId);

		void LayoutCanvas(const Wui::WuiRect& rect);
		void HandleCanvasInput(Wui::WuiContext& ctx, const Wui::WuiRect& rect);
		void DrawCanvas(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host);
		void DrawAnchorMarkers(Wui::WuiContext& ctx, const Wui::WuiTheme& theme,
			const Wui::WuiRect& canvasRect, const World::UI::UiNodeInstance& node, bool allowPresets);

		void HandleShortcuts(Wui::WuiContext& ctx);
		void NudgeSelected(int axis, float amount);
		float CanvasFitScale(const Wui::WuiRect& rect) const;
		glm::vec2 SnapDesign(glm::vec2 value) const;
		void DrawAlignmentGuides(Wui::WuiContext& ctx, const Wui::WuiTheme& theme,
			const Wui::WuiRect& box);
		void UndoDocument();
		void RedoDocument();
		void PushDocumentUndo(const std::string& name, const World::UI::UiDocument& before);
		void RestoreDocument(const World::UI::UiDocument& document);
		void NoteNodeEdit(const std::string& name, bool batchEdit = false);
		void CommitNodeEdit();
		void CancelNodeEdit();
		void CancelDrag();
		void MoveSelectedNode(int direction);
		bool CanIndentSelected() const;
		bool CanOutdentSelected() const;
		void IndentSelectedNode();
		void OutdentSelectedNode();
		struct PropertyRowRef
		{
			std::string Name;
			const Wui::WuiComponentProperty* Meta = nullptr;
		};
		std::vector<PropertyRowRef> CollectPropertyRows(const World::UI::UiNode& node) const;
		void ReparentSelected(const std::string& newParentId);
		bool IsSelected(const std::string& nodeId) const;
		void ToggleSelected(const std::string& nodeId);
		void ClearSelection();
		std::vector<std::string> EffectiveSelection() const;
		std::vector<World::UI::UiNode*> SelectedNodesMutable();
		bool SelectionMixedTypes() const;
		bool BatchEditActive() const;
		bool CanMoveSelected(int direction) const;
		bool SelectedNodeBox(Wui::WuiRect& out) const;
		void DrawResizeHandles(Wui::WuiContext& ctx, const Wui::WuiTheme& theme,
			const Wui::WuiRect& box);

		void ScanRecentDocuments();
		void RenderDocumentBrowser(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host);
		bool CreateNewDocument(PanelHost& host, bool menu, bool luau);
		bool AddNode(const std::string& type);
		void DeleteSelectedNode();
		void DuplicateSelectedNode();
		bool CanDeleteSelected() const;
		bool CanDuplicateSelected() const;

		World::UI::UiDocument m_Document;
		World::UI::UiScreen m_Screen;
		World::UI::UiViewport m_Viewport;
		bool m_HasDocument = false;
		bool m_ScreenDirty = false;
		std::string m_CanvasError;

		std::filesystem::path m_Path;
		std::string m_Status;
		std::string m_SelectedId;
		std::vector<std::string> m_SelectedIds;
		std::string m_PaletteSearch;
		float m_PaletteScroll = 0.0f;
		bool m_OutlineDragActive = false;
		std::string m_OutlineDragId;
		glm::vec2 m_OutlineDragStart { 0.0f, 0.0f };
		std::string m_BufferNodeId;

		std::unordered_map<std::string, bool> m_Collapsed;
		std::vector<std::string> m_OutlineIds;
		float m_OutlineScroll = 0.0f;
		bool m_OutlineRenameActive = false;
		std::string m_OutlineRenameNodeId;
		std::string m_OutlineRenameBuffer;
		bool m_OutlineRenameFocusPending = false;
		std::string m_IdRowNodeId;
		std::string m_IdRowBuffer;
		bool m_OutlineRenameHadFocus = false;
		int m_OutlineRenameFocusTries = 0;

		UiDocumentSession::Ptr m_Session;
		struct ComponentState;
		std::shared_ptr<ComponentState> m_Components;
		bool ExpandComponentPreview(UI::UiDocument& preview, std::string* error);
		void RefreshComponentPreview();
		uint64_t m_SessionRevision = 0;
		uint64_t m_LastDiskCheck = 0;
		UiMergeChoices m_Choices;
		float m_ConflictScroll = 0.0f;
		bool m_ReviewConflicts = false;
		bool m_ShowDocumentInfo = false;
		bool m_ShowRuntime = false;
		float m_DocumentMenuScroll = 0;
		void RenderDocumentMenu(Wui::WuiContext&, const Wui::WuiRect& anchor, PanelHost&);
		void DrawSelectionDetails(Wui::WuiContext&, const Wui::WuiRect&, PanelHost&, float& y, bool readOnly);
		bool m_ConfirmUpgrade = false;
		bool m_RequestUpgrade = false;
		std::filesystem::path m_ConversionPath;
		bool m_ChoosingTemplate = false;
		bool m_ReadOnly = false;
		int m_GamePreviewState = 0;
		UI::UiMotionState m_GameMotion;
		struct Simulation
		{
			UiHost Host;
			UiDocumentSession::Ptr Draft;
			std::chrono::steady_clock::time_point NextDependencyCheck {};
			std::chrono::steady_clock::time_point LastPaint {};
			uint64_t Revision = 0, Presented = 0, Mount = 0;
			bool RestartRequired = false, Keyboard = false, Captured = false;
			std::vector<UI::UiInputCommand> Requests;
			std::filesystem::path RequestFile;
			std::string Error;
		};
		std::unique_ptr<Simulation> m_Simulation;
		bool m_SimulationTab = false;
		void StartSimulation(PanelHost& host);
		void RenderSimulation(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host);
		void ShowSimulationSource();
		void UpdateSimulation();
		std::chrono::steady_clock::time_point m_LastPreviewTime {};
		Wui::WuiRect m_DeviceBox {};
		glm::vec2 m_PreviewPixels { 0, 0 };
		float m_DeviceDpi = 1.0f;
		bool m_ShowSafeArea = true;
		bool m_ShowClickAreas = false;
		bool m_ShowOverflow = true;
		bool m_PreviewReducedMotion = false;
		bool m_GameDeviceOpen = true;
		bool m_GameThemeOpen = true;
		bool m_GameMotionOpen = true;
		bool m_GameSkinOpen = true;
		bool m_GameSliceOpen = false;
		bool m_GameLayoutOpen = false;
		std::vector<std::string> m_GameDiagnostics;
		std::string m_GameSampleText;
		std::string m_GameSampleId;
		float m_GameSampleValue = 0.65f;
		bool m_GameSampleActive = false;
		bool m_ShowImages = false;
		std::string m_ArtJob, m_ArtMessage;

		void SyncSession();
		float RenderSourceBar(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host);
		void RenderConflicts(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host);
		void DrawEffectProperties(Wui::WuiContext&, const Wui::WuiRect&, PanelHost&, float& y);
		void DrawTimelineProperties(Wui::WuiContext&, const Wui::WuiRect&, PanelHost&, float& y);
		void DrawTimelineShortcut(Wui::WuiContext&, Wui::WuiRect&, PanelHost&, const std::string&, const std::string&);
		float DrawTimeline(Wui::WuiContext&, const Wui::WuiRect&, PanelHost&);
		void ApplyTimelinePreview(UI::UiDocument&);
		struct TimelineEditor;
		std::shared_ptr<TimelineEditor> m_Timeline;
		void DrawBehaviorProperties(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host, float& y);
		void DrawComponentProperties(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host, float& y);
		void DrawThemePackages(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host, float& y, const std::function<void()>& edit);
		void DrawGameTools(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host, float& y);
		void PublishArtSelection();
		glm::vec2 PreviewResolution() const;
		void DrawGameDiagnostics(Wui::WuiContext& ctx, const Wui::WuiRect& canvas, PanelHost& host,
			const UI::UiPaintResult& paint);
		void GameAssetTarget(Wui::WuiContext& ctx, PanelHost& host, const std::string& nodeId,
			const Wui::WuiRect& box, const std::string& sink);
		void DrawArtworkField(Wui::WuiContext&, const Wui::WuiRect&, PanelHost&,
			const std::vector<UI::UiNode*>& targets, const std::string& selectionKey);
		bool SetGameAsset(UI::UiNode& node, const std::string& path, const std::string& selectedSprite = {},
			bool batch = false);
		void DrawImageProperties(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host, float& y);
		bool m_TextFocusLatched = false;

		bool m_PendingEditValid = false;
		std::string m_PendingEditNodeId;
		std::string m_PendingEditName;
		World::UI::UiNode m_PendingEditBefore;
		bool m_PendingEditBatch = false;
		World::UI::UiDocument m_PendingEditBeforeDoc;
		World::UI::UiNode m_FrameNodeBefore;
		uint64_t m_RowBufferGen = 0;
		std::string m_PropState = "default";

		enum class CanvasDrag { None, Move, Reorder, Resize, DragAnchorMin, DragAnchorMax };
		bool m_ReorderCompact = false;
		CanvasDrag m_Drag = CanvasDrag::None;
		int m_DragHandle = 0;
		int m_HoverHandle = 0;
		std::string m_DragNodeId;
		glm::vec2 m_DragStartDesign { 0.0f, 0.0f };
		glm::vec2 m_DragStartOffset { 0.0f, 0.0f };
		glm::vec2 m_DragStartSize { 0.0f, 0.0f };
		float m_CanvasZoom = 1.0f;
		glm::vec2 m_CanvasPan { 0.0f, 0.0f };
		bool m_CanvasPanning = false;
		glm::vec2 m_CanvasPanStart { 0.0f, 0.0f };
		glm::vec2 m_CanvasPanMouse { 0.0f, 0.0f };
		World::UI::UiDocument m_DragBefore;
		bool m_DragBeforeValid = false;

		float m_LeftWidth = 210.0f;
		float m_RightWidth = 320.0f;
		float m_PropertyScroll = 0.0f;
		float m_ActualPropertyContentHeight = 0.0f;

		bool m_ShowNodeSection = true;
		bool m_ShowAnchorSection = true;
		void DrawResponsiveProperties(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host, float& y);
		bool m_EditCompact = false;
		std::string m_ResponsiveOwner;
		float m_PreviewTextScale = 1.0f;
		bool m_ShowWorldSection = false;
		bool m_ShowBindSection = false;
		bool m_ShowOnSection = false;
		bool m_ShowLayoutSection = true;

		std::filesystem::path m_ContentRoot;
		bool m_ContentRootResolved = false;

		struct RecentDocument
		{
			std::string RelativePath;
			std::filesystem::path Path;
		};
		std::vector<RecentDocument> m_RecentDocuments;
		bool m_RecentScanned = false;
		uint64_t m_RecentScanFrame = 0;
		float m_RecentScroll = 0.0f;
		bool m_Dirty = false;
		bool m_PendingSave = false;
		bool m_PendingNumbers = false;
		struct FieldDraft
		{
			std::string Text;
			std::vector<std::pair<std::string, std::string>> Baseline;
			bool Invalid = false;
			bool NeedsConfirmation = false;
		};
		std::unordered_map<std::string, FieldDraft> m_FieldDrafts;
		uint64_t m_SaveWarningRevision = 0;
		std::string LayoutIdentity() const;
	};
}
