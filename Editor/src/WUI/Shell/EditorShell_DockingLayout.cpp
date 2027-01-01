#include "WUI/Common/AssetReferenceField.h"
#include "WUI/Common/PanelTargets.h"
#include "EditorShell_Internal.h"
#include "World/Renderer/GIProbeSolver.h"
#include "World/WUI/Widgets/WuiChrome.h"

namespace World
{

using namespace EditorShellDetail;

namespace
{
	bool WorkspaceMenuKey(Wui::WuiContext& ctx)
	{
		return ctx.Input().Shift && ctx.WasKeyPressed(KeyCodes::F10) && !ctx.IsTextInputActive()
			&& !ctx.Modal() && !ctx.HasOpenPopup() && !ctx.Input().MouseDown[0] && !ctx.IsDragActive(nullptr);
	}

	template<class Open>
	void RouteWorkspaceMenu(Wui::WuiContext& ctx, Wui::WuiId id, const Wui::WuiRect& rect,
		bool keyboard, Open&& open)
	{
		const auto right = ctx.RouteActionTarget(id, rect, "context-release", true, 0, 1);
		if ((!right.Activated && !keyboard) || ctx.Modal() || ctx.HasOpenPopup() ||
			ctx.Input().MouseDown[0] || ctx.IsDragActive(nullptr)) return;
		const auto mouse = ctx.Input().MousePos;
		ctx.Input().MousePos = right.Activated ? right.ReleasePosition : glm::vec2{ rect.X, rect.Y + rect.H };
		ctx.SetTooltip({});
		open(!right.Activated);
		ctx.Input().MousePos = mouse;
	}

	void WorkspaceTabHint(Wui::WuiContext& ctx, const Wui::WuiRect& rect, const std::string& title, bool duplicate)
	{
		const auto hint = duplicate
			? Wui::Tr("workspace.drag.copy_hint", "Drag to move. Ctrl+drag to open another view or tool.")
			: Wui::Tr("workspace.drag.single_hint", "Drag to move. Only one instance is available.");
		Wui::Tooltip(ctx, rect, title + "\n" + hint);
	}
}



// ----------------------------------------------------------------------------
void EditorShell::ClearPanelDragIdentity(){
		m_DragPanel.clear();
		m_LastDragPos = { 0.0f, 0.0f };
		m_TabDragPanel.clear();
		m_MovingFloat.clear();
		m_FloatGrabOffset = { 0.0f, 0.0f };
	}


void EditorShell::ClearPanelDragState(){
		ClearPanelDragIdentity();
		m_DropTargetPanel.clear();
		m_DropZone = Wui::DropZone::Center;
		m_EdgeDockActive = false;
		m_EdgeDropZone = Wui::DropZone::Center;
		m_LastDragTarget.clear();
		m_LastDragZone = Wui::DropZone::Center;
		m_DropPreviewActive = false;
	}


void EditorShell::EndPanelDrag(Wui::WuiContext& ctx){
		ClearPanelDragState();
		ctx.EndDrag();
	}


const char* EditorShell::PanelStateLabel(const std::string& panel) const{
		if (m_Layout.Contains(panel)) return "docked";
		if (auto* host = FindFloatHost(panel); host && !host->IsHidden()) return "floating";
		if (IsIndependentPanel(panel))
		{
			if (std::find(m_AttachedPanels.begin(), m_AttachedPanels.end(), panel) != m_AttachedPanels.end())
				return "attached";
			for (const std::unique_ptr<FloatWindowHost>& host : m_FloatHosts)
			{
				if (!host->Contains(panel))
					continue;
				if (!host->IsHidden())
					return "floating";
				for (const std::string& id : host->Panels())
					if (std::find(m_AttachedPanels.begin(), m_AttachedPanels.end(), id) != m_AttachedPanels.end())
						return "attached";
				break;
			}
			return "hidden";
		}
		if (m_Layout.Contains(panel))
			return "docked";
		if (m_Layout.IsFloating(panel))
			return "floating";
		return "hidden";
	}


void EditorShell::TogglePanel(Wui::WuiContext& ctx, const std::string& panel){
		if (const auto* host = FindFloatHost(panel); host && !host->IsHidden())
		{
			ActivateWorkspacePanel(panel);
			return;
		}
		if (IsIndependentPanel(panel) && m_Layout.Contains(panel))
		{
			ActivateWorkspacePanel(panel);
			return;
		}
		const std::string before = m_Layout.Serialize();
		const auto attached = std::find(m_AttachedPanels.begin(), m_AttachedPanels.end(), panel);
		if (attached != m_AttachedPanels.end())
		{
			m_PendingPanelCloses.push_back(panel);
			return;
		}
		if (IsIndependentPanel(panel))
		{
			const auto* window = FindFloatHost(panel);
			if (m_Layout.IsFloating(panel) || (window && !window->IsHidden()))
			{
				HideFloatPanel(panel, &ctx);
				return;
			}
			OpenPanelAttached(panel);
			RecordDockChange(ctx, "attach", panel, before);
			return;
		}
		if (m_Layout.IsFloating(panel))
		{
			if (DockPanelBackToTree(panel))
				RecordDockChange(ctx, "dock", panel, before);
			return;
		}
		if (m_Layout.Contains(panel))
		{
			if (m_ActiveWindowTag.empty() && m_Layout.IsActive(panel))
			{
				if (InterceptDrafts({panel}, [this, panel] { AiClosePanel(panel); })) return;
				if (m_Layout.RemoveTab(panel))
					RecordDockChange(ctx, "hide", panel, before);
			}
			else if (m_Layout.Activate(panel))
			{
				m_ActiveWindowTag.clear();
				m_LastEditingPanel = panel;
				RecordDockChange(ctx, "activate", panel, before);
				if (panel == "terrain_editor")
					SetEditorToolMode(EditorToolMode::Landscape);
				else if (panel == "foliage_editor")
					SetEditorToolMode(EditorToolMode::Foliage);
			}
			return;
		}
		{
			std::string anchor;
			Wui::DropZone dropZone = Wui::DropZone::Center;
			if (const auto remembered = m_LastDockAnchors.find(panel); remembered != m_LastDockAnchors.end() &&
				m_Layout.Contains(remembered->second))
			{
				anchor = remembered->second;
			}
			else if (panel == "sequencer_panel")
			{
				if (m_Layout.Contains("view"))
				{
					anchor = "view";
					dropZone = Wui::DropZone::Bottom;
				}
				else if (m_Layout.Contains("content_browser"))
				{
					anchor = "content_browser";
					dropZone = Wui::DropZone::Center;
				}
				else
					anchor = m_Layout.FirstPanel();
			}
			else
				anchor = m_Layout.FirstPanel();
			if (anchor.empty())
			{
				Wui::DockLayout fresh;
				fresh.Root.Panels.push_back(panel);
				fresh.Root.Active = 0;
				m_Layout.ApplyWorkspace(fresh);
				m_LastEditingPanel = panel;
				RecordDockChange(ctx, "show", panel, before);
				if (panel == "terrain_editor")
					SetEditorToolMode(EditorToolMode::Landscape);
				else if (panel == "foliage_editor")
					SetEditorToolMode(EditorToolMode::Foliage);
			}
			else if (m_Layout.AddTab(panel, anchor, dropZone))
			{
				m_LastDockAnchors[panel] = anchor;
				m_LastEditingPanel = panel;
				m_Layout.Activate(panel);
				RecordDockChange(ctx, "show", panel, before);
				if (panel == "terrain_editor")
					SetEditorToolMode(EditorToolMode::Landscape);
				else if (panel == "foliage_editor")
					SetEditorToolMode(EditorToolMode::Foliage);
			}
		}
	}


bool EditorShell::DockPanelBackToTree(const std::string& panel){
		if (auto* host = FindFloatHost(panel); host && !host->IsHidden()) return ActivateWorkspacePanel(panel);
		if (Application::HasInstance() && Application::Get().IsMainWindowDormant()) return RouteWorkspaceOpen(panel);
		if (IsIndependentPanel(panel))
			return false;
		bool changed = false;
		if (m_Layout.IsFloating(panel))
		{
			m_Layout.Floating.erase(std::remove_if(m_Layout.Floating.begin(), m_Layout.Floating.end(),
				[&](const Wui::DockFloat& entry) { return entry.Panel == panel; }), m_Layout.Floating.end());
			changed = true;
		}
		if (m_Layout.Contains(panel))
			return changed;
		Wui::PanelId anchor;
		Wui::DropZone zone = Wui::DropZone::Center;
		if (panel == "sequencer_panel" && m_Layout.Contains("view"))
		{
			anchor = "view";
			zone = Wui::DropZone::Bottom;
		}
		else
		{
			anchor = m_Layout.FirstPanel();
		}
		if (!anchor.empty())
			return m_Layout.AddTab(panel, anchor, zone) || changed;
		const std::vector<Wui::DockFloat> floating = std::move(m_Layout.Floating);
		const std::vector<Wui::DockFloat> memory = std::move(m_Layout.FloatMemory);
		Wui::DockLayout fresh;
		fresh.Root.Panels.push_back(panel);
		fresh.Root.Active = 0;
		fresh.Floating = floating;
		fresh.FloatMemory = memory;
		m_Layout = std::move(fresh);
		return true;
	}


void EditorShell::OpenIndependentPanel(const std::string& panel){
		const Wui::WuiRect rect = FloatRectFor(panel);
		if (!m_Layout.IsFloating(panel))
			m_Layout.Floating.push_back({ panel, rect });
		m_LastFloatRects[panel] = rect;
		AddFloatWindow(panel, rect, "open");
	}


void EditorShell::OpenPanelAttached(const std::string& panel){
		if (RouteWorkspaceOpen(panel)) return;
		if (std::find(m_AttachedPanels.begin(), m_AttachedPanels.end(), panel) != m_AttachedPanels.end())
		{
			m_ActiveWindowTag = panel;
			return;
		}
		if (FloatWindowHost* host = FindFloatHost(panel))
		{
			if (!host->IsHidden())
			{
				host->ActivatePanel(panel);
				FocusIndependentWindow(panel);
				return;
			}
			AttachIndependentWindowToSlot(panel);
			return;
		}
		const Wui::WuiRect rect = FloatRectFor(panel);
		if (!m_Layout.IsFloating(panel))
			m_Layout.Floating.push_back({ panel, rect, true });
		m_LastFloatRects[panel] = rect;
		m_AttachedPanels.push_back(panel);
		m_ActiveWindowTag = panel;
		m_AttachSlotHighlight = false;
		m_DragPanel.clear();
		m_MovingFloat.clear();
		m_TabDragPanel.clear();
		m_LastDragPos = { 0, 0 };
		m_AttachCooldownFrames = 45;
		SaveLayout();
	}


void EditorShell::ResetLayout(Wui::WuiContext& ctx){
		SelectWorkspace(Wui::WorkspacePreset::Scene);
		ctx.RecordOp("dock", "reset", "", "");
	}


void EditorShell::BeginWorkspaceFrame(Wui::WuiContext& ctx){
		if (!m_DragView.empty())
		{
			auto* native = WorkspaceNativeWindow(m_DragOrigin);
			auto* host = WorkspaceHost(m_DragOrigin);
			if (!native || !native->CanPresent() || WorkspaceOf(m_DragView) != m_DragOrigin ||
				(host && host->Generation() != m_DragSourceGeneration))
			{
				ResetWorkspaceDrag();
			}
		}
		m_PreviousDockHits = std::move(m_DockHits);
		m_DockHits.clear();
		BeginStripFrame();
		PollMcpSetup();
		{
			GIBakeStatus giStatus;
			if (GIProbeSolver::ConsumeCompletedManualNotification(giStatus))
			{
				char skyBuf[32] = {};
				char msBuf[32] = {};
				std::snprintf(skyBuf, sizeof(skyBuf), "%.1f", std::clamp(giStatus.AverageSkyVisibility, 0.0f, 1.0f) * 100.0f);
				std::snprintf(msBuf, sizeof(msBuf), "%.1f", giStatus.LastDurationMs);
				PushNotice(Wui::TrFormat(
					"notice.giprobe.rebuild_done",
					"GI probes rebuilt (#{gen}): {probes} probes ({rays} rays), sky visibility {sky}%, {ms} ms",
					{
						{ "gen", std::to_string(giStatus.Generation) },
						{ "probes", std::to_string(giStatus.ProbeCount) },
						{ "rays", std::to_string(giStatus.RaysPerProbe) },
						{ "sky", skyBuf },
						{ "ms", msBuf }
					}));
			}
		}
		m_Ctx = &ctx;
		if (auto* log = dynamic_cast<OperationsPanel*>(FindEditorPanel("operations")))
		{
			log->Collect(ctx, {});
			for (const auto& window : m_FloatHosts)
				log->Collect(window->Context(), window->Panel());
		}
		RestoreStartupWindows();
		RecoverWindowPositions();
		UpdateClothDocuments();
		TickDrafts();
		EnsureWorkspaceGroups();
		if (!WorkspaceModalOpen()) m_ModalWindow.clear();
		if (m_ThemeGeneration != Wui::ThemeGeneration())
		{
			m_Theme = Wui::CurrentTheme();
			m_ThemeGeneration = Wui::ThemeGeneration();
		}
		if (!m_PendingScriptOpen.empty())
		{
			std::vector<std::string> pending;
			pending.swap(m_PendingScriptOpen);
			for (const std::string& path : pending)
			{
				m_AssetOrigin = m_ScriptOrigins[path];
				m_ScriptOrigins.erase(path);
				OpenScriptEditorNow(path);
				m_AssetOrigin.clear();
			}
		}
		if (!WorkspaceModalOpen())
			for (const auto& [id, panel] : m_PanelRegistry)
				if (auto* browser = dynamic_cast<ContentBrowserPanel*>(panel.get());
					browser && browser->ConsumePendingLuaWizardRequest())
				{
					m_ModalWindow = WorkspaceOf(id);
					auto* host = WorkspaceHost(m_ModalWindow);
					OpenNewLuaSystemModal(host ? host->Context() : ctx);
					break;
				}
		if (!m_PendingOpenDocument.empty())
		{
			const std::filesystem::path pending = m_PendingOpenDocument;
			m_PendingOpenDocument.clear();
			m_Editor.OpenScene(pending);
		}		if (m_NewProjectBrowsePending)
		{
			m_NewProjectBrowsePending = false;
			RunNewProjectBrowse(ctx);
		}
		if (m_NewProjectOpenPending)
		{
			m_NewProjectOpenPending = false;
			OpenNewProjectModal(ctx, m_NewProjectOpenPreselect);
			m_NewProjectOpenPreselect.clear();
		}
		if (m_NewProjectCreatePending)
		{
			m_NewProjectCreatePending = false;
			RunNewProjectCreate(ctx);
		}
		if (m_NewPluginCreatePending)
		{
			m_NewPluginCreatePending = false;
			RunNewPluginCreate(ctx);
		}
		if (m_OpenProjectBrowsePending)
		{
			m_OpenProjectBrowsePending = false;
			RunOpenProjectBrowse(ctx);
		}
		if (m_LauncherMode)
		{
			RenderLauncherPage(ctx);
			return;
		}
		{
			std::string textureAsset;
			Editor::TextureSettingsRequests::Kind textureKind = Editor::TextureSettingsRequests::Kind::Open;
			while (Editor::TextureSettingsRequests::Get().Take(textureAsset, textureKind))
			{
				RouteFileAsset("texture_settings", textureAsset,
					textureKind == Editor::TextureSettingsRequests::Kind::ResetDefaults);
			}
		}
		m_ViewportRenderedThisFrame = false;
		Editor::AssetDropBridge::Get().BeginFrame(ctx.Frame());
	}

void EditorShell::RenderAuxiliaryWorkspaces(Wui::WuiContext& ctx){
		BeginWorkspaceFrame(ctx);
		RenderIndependentWindows(ctx);
		RunWorkspaceActions();
		ClosePluginPanelsNotInRegistry();
		UpdateMaterialPreviews();
		m_TextFocusLatched = Wui::WuiTextFocus::Get().Active();
		m_ViewportRenderedLastFrame = m_ViewportRenderedThisFrame;
		m_UiRenderedOnce = true;
	}

void EditorShell::OnRender(Wui::WuiContext& ctx){
		BeginWorkspaceFrame(ctx);
		if (m_LauncherMode) return;
		Wui::WuiAccessibility::Get().BeginFrame("main", ctx.ViewportSize());
		ctx.SetWindowKey("main");
		m_ViewportRect = {};
		m_ViewportRenderedThisFrame = false;
		ctx.ClearDropTarget();
		m_DropPreviewActive = false;
		EditorPanel* const focusPanelAtFrameStart = FocusedPanel();
		const bool keysAvailable = !m_TextFocusLatched && !ctx.IsTextInputActive() &&
			!Wui::WuiTextFocus::Get().BlocksShortcuts() && !ctx.Modal() && !m_OpenMenu &&
			m_PanelModalOwner.empty() && m_WorkspaceDialog == WorkspaceDialog::None &&
			!m_Editor.ShowUnsavedModal() && !m_Editor.ShowErrorModal() && !m_Editor.IsLoadingScene();
		auto* settings = dynamic_cast<SettingsPanel*>(focusPanelAtFrameStart);
		if (settings && settings->OwnsClothHistory() && keysAvailable) settings->HandleClothHistoryKeys(ctx);
		const bool sceneUndoAllowed = keysAvailable && !IsReadOnlyMode() && UsesSceneHistory(EditingPanelId());
		const bool undoKey = sceneUndoAllowed && ctx.Input().Ctrl && !ctx.Input().Shift
			&& ctx.WasKeyPressed(KeyCodes::Z);
		const bool redoKey = sceneUndoAllowed && ctx.Input().Ctrl
			&& (ctx.WasKeyPressed(KeyCodes::Y) || (ctx.Input().Shift && ctx.WasKeyPressed(KeyCodes::Z)));
		if (undoKey)
		{
			auto& cmdHistory = m_Editor.GetCommandHistory();
			if (cmdHistory.CanUndo())
			{
				const std::string name(cmdHistory.GetUndoName());
				if (cmdHistory.Undo())
				{
					m_Editor.MarkDocumentDirty();
					WLD_CORE_INFO("Undo: {0}", name);
					ctx.RecordOp("undo", "undo", name, "");
				}
			}
		}
		else if (redoKey)
		{
			auto& cmdHistory = m_Editor.GetCommandHistory();
			if (cmdHistory.CanRedo())
			{
				const std::string name(cmdHistory.GetRedoName());
				if (cmdHistory.Redo())
				{
					m_Editor.MarkDocumentDirty();
					WLD_CORE_INFO("Redo: {0}", name);
					ctx.RecordOp("undo", "redo", name, "");
				}
			}
		}
		const glm::vec2 viewport = ctx.ViewportSize();
		if (RestorePromptVisible())
		{
			const float statusBarHeight = 22.0f;
			const Wui::WuiRect statusBarRect { 0, viewport.y - statusBarHeight, viewport.x, statusBarHeight };
			ctx.PushHoverBlocker(RestorePromptRect(statusBarRect));
		}
		const bool shellModalOpen = WorkspaceModalOpen();
		const bool panelModalOpen = !m_PanelModalOwner.empty();
		if (shellModalOpen || panelModalOpen)
			Wui::BeginModalInputBlock(ctx);
		const bool prefabEditActive = m_Editor.IsEditingPrefab();
		const float prefabBarHeight = prefabEditActive ? kPrefabBarHeight : 0.0f;
		const float editorTop = CurrentMenuBarHeight() + m_AttachBarHeight + prefabBarHeight;
		constexpr float statusBarHeight = 22.0f;
		const Wui::WuiRect statusBar { 0, viewport.y - statusBarHeight, viewport.x, statusBarHeight };
		const Wui::WuiRect editorArea { 0, editorTop, viewport.x,
			viewport.y - editorTop - statusBarHeight };
		std::string edgePayload;
		const bool edgeDragActive = ctx.IsDragActive(&edgePayload) && edgePayload.rfind("panel:", 0) == 0;
		const bool edgeDragIndependent = edgeDragActive
			&& IsIndependentPanel(edgePayload.substr(6));
		if (edgeDragActive && !edgeDragIndependent)
		{
			m_EdgeDockActive = false;
			m_EdgeDropZone = Wui::DropZone::Center;
			if (ctx.IsHovered(editorArea))
			{
				constexpr float edgeBand = 64.0f;
				const glm::vec2 mouse = ctx.Input().MousePos;
				if (mouse.x - editorArea.X <= edgeBand) m_EdgeDropZone = Wui::DropZone::Left;
				else if (editorArea.X + editorArea.W - mouse.x <= edgeBand) m_EdgeDropZone = Wui::DropZone::Right;
				else if (mouse.y - editorArea.Y <= edgeBand) m_EdgeDropZone = Wui::DropZone::Top;
				else if (editorArea.Y + editorArea.H - mouse.y <= edgeBand) m_EdgeDropZone = Wui::DropZone::Bottom;
				m_EdgeDockActive = m_EdgeDropZone != Wui::DropZone::Center;
				if (m_EdgeDockActive)
				{
					ctx.DropTarget(editorArea, "panel:");
					m_DropTargetPanel.clear();
					m_DropZone = Wui::DropZone::Center;
				}
			}
		}
		for (const Wui::DockFloat& entry : m_Layout.Floating)
			if (!IsIndependentPanel(entry.Panel) && !FindFloatHost(entry.Panel) && entry.Panel != m_MovingFloat)
				ctx.PushHoverBlocker(entry.Rect);
		if (m_ActiveWindowTag.empty() && !m_AttachedPanels.empty() && m_Layout.FirstPanel().empty())
			m_ActiveWindowTag = m_AttachedPanels.front();
		if (!m_ActiveWindowTag.empty())
		{
			const auto attached = std::find(m_AttachedPanels.begin(), m_AttachedPanels.end(), m_ActiveWindowTag);
			if (attached != m_AttachedPanels.end())
			{
				const bool ownsPanelModal =
					!m_PanelModalOwner.empty() && m_PanelModalOwner == m_ActiveWindowTag;
				if (ownsPanelModal)
					Wui::EndModalInputBlock(ctx);
				m_DockHits.push_back({"main", m_ActiveWindowTag, editorArea});
				RenderPanelContent(ctx, m_ActiveWindowTag, editorArea);
				if (ownsPanelModal)
					Wui::BeginModalInputBlock(ctx);
			}
			else
				m_ActiveWindowTag.clear();
		}
		if (m_ActiveWindowTag.empty())
			RenderNode(ctx, m_Layout.Root, editorArea);

		if (m_EdgeDockActive)
		{
			Wui::WuiRect zone = editorArea;
			if (m_EdgeDropZone == Wui::DropZone::Left) zone.W = editorArea.W * 0.25f;
			else if (m_EdgeDropZone == Wui::DropZone::Right) { zone.X = editorArea.X + editorArea.W * 0.75f; zone.W = editorArea.W * 0.25f; }
			else if (m_EdgeDropZone == Wui::DropZone::Top) zone.H = editorArea.H * 0.25f;
			else if (m_EdgeDropZone == Wui::DropZone::Bottom) { zone.Y = editorArea.Y + editorArea.H * 0.75f; zone.H = editorArea.H * 0.25f; }
			m_DropPreviewRect = zone;
			m_DropPreviewActive = true;
		}
		// The dock tree may have added child blockers above the modal shield.
		// Rebuild the barrier for the next layer instead of popping a child
		// and leaving a stale full-window rectangle above the picker.
		ctx.ClearHoverBlockers();
		if (shellModalOpen)
			Wui::BeginModalInputBlock(ctx);

		std::string payload;
		bool dropConsumed = false;
		if (ctx.AcceptDrop(&payload, "panel:"))
		{
			dropConsumed = true;
			if (payload.rfind("panel:", 0) == 0)
			{
				const std::string panel = payload.substr(6);
				const bool floating = m_Layout.IsFloating(panel);
				if (IsIndependentPanel(panel))
				{
					m_DropTargetPanel.clear();
					m_DropZone = Wui::DropZone::Center;
					m_EdgeDockActive = false;
					m_EdgeDropZone = Wui::DropZone::Center;
					m_MovingFloat.clear();
				}
				else if (m_EdgeDockActive && (floating || m_Layout.Contains(panel)))
				{
					const std::string before = m_Layout.Serialize();
					const bool docked = floating
						? m_Layout.DockFloatingToRoot(panel, m_EdgeDropZone)
						: m_Layout.DockToRoot(panel, m_EdgeDropZone);
					if (docked)
						RecordDockChange(ctx, "drop", panel + " -> editor/" + ZoneName(m_EdgeDropZone), before);
				}
				else if (!m_DropTargetPanel.empty() && (floating || m_Layout.Contains(panel)))
				{
					const std::string before = m_Layout.Serialize();
					const bool docked = floating
						? m_Layout.DockFloating(panel, m_DropTargetPanel, m_DropZone)
						: m_Layout.MoveTab(panel, m_DropTargetPanel, m_DropZone);
					if (docked)
						RecordDockChange(ctx, "drop", panel + " -> " + m_DropTargetPanel + "/" + ZoneName(m_DropZone), before);
				}
			}
			EndPanelDrag(ctx);
		}
		if (!ctx.IsDragActive(nullptr))
		{
			m_EdgeDockActive = false;
			m_EdgeDropZone = Wui::DropZone::Center;
		}

// ----------------------------------------------------------------------------
		// Drag and drop are routed in this window's input frame. Hardware
		// polling can already see a later release or another window's press.
		const bool leftButtonDown = ctx.Input().MouseDown[0];
		{
			std::string escPayload;
			const bool panelDragInFlight = !m_DragPanel.empty()
				|| (ctx.IsDragActive(&escPayload) && escPayload.rfind("panel:", 0) == 0);
			if (panelDragInFlight && ctx.WasKeyPressed(KeyCodes::Escape))
				EndPanelDrag(ctx);
		}
		std::string activePayload;
		if (leftButtonDown && ctx.IsDragActive(&activePayload) && activePayload.rfind("panel:", 0) == 0)
		{
			m_DragPanel = activePayload.substr(6);
			m_LastDragPos = ctx.Input().MousePos;
			if (!dropConsumed && m_AttachCooldownFrames <= 0 && m_Layout.Contains(m_DragPanel)
				&& m_TabDragPanel == m_DragPanel)
			{
				Wui::WuiRect source { m_LastDragPos.x - 40.0f, m_LastDragPos.y - 12.0f, 480.0f, 320.0f };
				if (const auto remembered = m_LastFloatRects.find(m_DragPanel); remembered != m_LastFloatRects.end())
				{
					source.W = remembered->second.W;
					source.H = remembered->second.H;
				}
				else
				{
					std::vector<std::pair<Wui::PanelId, Wui::WuiRect>> rects;
					m_Layout.ComputeRects({ 0, 26, viewport.x, viewport.y - 26 }, &rects);
					for (const auto& entry : rects)
					{
						if (entry.first != m_DragPanel)
							continue;
						source.W = std::max(360.0f, entry.second.W * 0.75f);
						source.H = std::max(260.0f, entry.second.H * 0.75f);
						break;
					}
				}
				source.W = std::min(source.W, std::max(320.0f, viewport.x - 16.0f));
				source.H = std::min(source.H, std::max(240.0f, viewport.y - editorTop - 16.0f));
				source.X = std::max(8.0f, std::min(source.X, std::max(8.0f, viewport.x - source.W - 8.0f)));
				source.Y = std::max(editorTop, std::min(source.Y, std::max(editorTop, viewport.y - source.H - 8.0f)));
				const std::string before = m_Layout.Serialize();
				if (m_Layout.Float(m_DragPanel, source))
				{
					RecordDockChange(ctx, "float", m_DragPanel, before);
					m_MovingFloat = m_DragPanel;
					m_FloatGrabOffset = { 40.0f, 12.0f };
					m_LastFloatRects[m_DragPanel] = source;
					m_TabDragPanel.clear();
				}
				else if (std::getenv("WLD_TRACE_UI"))
				{
					WLD_CORE_WARN("[float] drag-out float() rejected for '{0}'", m_DragPanel);
				}
			}
			else if (std::getenv("WLD_TRACE_UI"))
			{
				static std::string lastSkipped;
				if (lastSkipped != m_DragPanel)
				{
					lastSkipped = m_DragPanel;
					WLD_CORE_INFO("[float] drag-out skipped: panel={0} consumed={1} cooldown={2} contained={3} tabDrag={4}",
						m_DragPanel, dropConsumed ? 1 : 0, m_AttachCooldownFrames,
						m_Layout.Contains(m_DragPanel) ? 1 : 0, m_TabDragPanel);
				}
			}
			else if (!m_DragPanel.empty() && m_Layout.Contains(m_DragPanel))
			{
			}
		}
		else if (leftButtonDown && ctx.IsDragActive(nullptr))
		{
			m_DragPanel.clear();
			m_TabDragPanel.clear();
		}
		else if (!leftButtonDown
			&& (!m_DragPanel.empty() || !m_MovingFloat.empty() || !m_TabDragPanel.empty()))
		{
			ClearPanelDragIdentity();
			if (!ctx.IsDragActive(nullptr))
				ctx.EndDrag();
		}

		RenderFloating(ctx);

		DrawMenuBar(ctx);
		DrawAttachBar(ctx);
		if (prefabEditActive)
			DrawPrefabBar(ctx, CurrentMenuBarHeight() + m_AttachBarHeight);

		// Nothing from the previous layer may occlude a shell modal.
		ctx.ClearHoverBlockers();
		DrawWorkspaceOverlay(ctx);
		ctx.ClearHoverBlockers();

		std::string dragPayload;
		if (ctx.IsDragActive(&dragPayload))
		{
			std::string label = dragPayload;
			if (dragPayload.rfind("panel:", 0) == 0) label = Wui::Tr("panel.dock_action", "Dock panel") + " · " + PanelTitle(dragPayload.substr(6));
			else if (dragPayload.rfind("file:", 0) == 0) label = Wui::Tr("panel.move_file", "Move file") + " · " + dragPayload.substr(5);
			ctx.PushOverlay();
			Label(ctx, ctx.Input().MousePos + glm::vec2 { 14, 14 }, label, m_Theme.Text, 13.0f);
			ctx.PopOverlay();
		}

		ClosePluginPanelsNotInRegistry();

		DrawStatusBar(ctx, statusBar);
		DrawRestorePrompt(ctx, statusBar);
		FlushDeferredMenuDraws(ctx);
		Editor::FinishAssetFields(ctx);
		Wui::DrawTooltip(ctx, m_Theme);
		RenderIndependentWindows(ctx);
	}

void EditorShell::FinishMainWorkspaceFrame(){
		if (m_LauncherMode) return;
		// Actions can destroy the last document view and release its image
		// registrations. Main commands are still being recorded in OnRender.
		RunWorkspaceActions();
		UpdateMaterialPreviews();
		m_TextFocusLatched = Wui::WuiTextFocus::Get().Active();
		m_ViewportRenderedLastFrame = m_ViewportRenderedThisFrame;
		m_UiRenderedOnce = true;
	}


void EditorShell::RenderLauncherPage(Wui::WuiContext& ctx){
		Wui::WuiAccessibility::Get().BeginFrame("main", ctx.ViewportSize());
		Editor::AssetDropBridge::Get().BeginFrame(ctx.Frame());
		ctx.SetWindowKey("main");
		ctx.ClearDropTarget();

		DrawModals(ctx);
		ctx.ClearHoverBlockers();

		const glm::vec2 viewport = ctx.ViewportSize();
		DrawStatusNotice(ctx, { 0.0f, viewport.y - 22.0f, viewport.x, 22.0f });
		Editor::FinishAssetFields(ctx);
		Wui::DrawTooltip(ctx, m_Theme);

		m_TextFocusLatched = Wui::WuiTextFocus::Get().Active();
	}


void EditorShell::FlushDeferredMenuDraws(Wui::WuiContext& ctx){
		if (m_DeferredMenuCommands.empty())
			return;
		ctx.PushOverlay();
		std::vector<Wui::WuiDrawCommand>& target = ctx.Commands();
		for (const Wui::WuiDrawCommand& command : m_DeferredMenuCommands)
			target.push_back(command);
		ctx.PopOverlay();
		m_DeferredMenuCommands.clear();
	}


void EditorShell::DrawStatusBar(Wui::WuiContext& ctx, const Wui::WuiRect& rect){
		ctx.Commands().push_back({ Wui::WuiDrawKind::Rect, rect, m_Theme.PanelHeader, 0.0f });
		ctx.Commands().push_back({ Wui::WuiDrawKind::Rect, { rect.X, rect.Y, rect.W, 1.0f },
			m_Theme.Border, 0.0f });

		EditorDocument& document = m_Editor.GetDocument();
		const std::string sceneName = document.HasPath()
			? document.GetPath().filename().u8string() : Wui::Tr("status.scene.untitled", "Untitled");
		std::string left = std::string(Wui::Tr("status.scene", "Scene")) + ": " + sceneName;
		if (document.IsDirty())
			left += " *";
		Entity selected = GetSelectedEntity();
		left += "   |   " + std::string(Wui::Tr("status.selection", "Selection")) + ": ";
		if (selected && selected.HasComponent<TagComponent>())
			left += StringPool::Get().NameOf(selected.GetComponent<TagComponent>().Tag);
		else
			left += Wui::Tr("status.selection.none", "none");
		if (!m_ActiveWindowTag.empty())
			left += "   |   " + std::string(Wui::Tr("status.view", "View")) + ": " + PanelTitle(m_ActiveWindowTag);

		const float fps = ctx.Input().FPS;
		char right[160] = {};
		std::snprintf(right, sizeof(right), "%s   %.1f FPS (%.1f ms)", Renderer::GetBackendName().c_str(),
			static_cast<double>(fps), fps > 0.0f ? 1000.0 / static_cast<double>(fps) : 0.0);
		std::string rightText = right;
		if (const std::size_t pending = m_Editor.PendingAssetLoads(); pending > 0)
			rightText = std::string(Wui::Tr("status.assets.loading", "loading assets")) + ": "
				+ std::to_string(pending) + "   " + rightText;
		// Keep the document, module and renderer in disjoint regions, including at high DPI.
		const float available = std::max(0.0f, rect.W - 16);
		const float rightWidth = std::min(available * 0.45f, std::ceil(ctx.MeasureTextWidth(rightText, 12.0f)));
		const Wui::WuiRect renderer { rect.X + rect.W - 8 - rightWidth, rect.Y, rightWidth, rect.H };

// ----------------------------------------------------------------------------
		{
			const EditorLayer::CppModuleStatus& module = m_Editor.GetCppModuleStatus();
			const std::string moduleTitle = std::string(Wui::Tr("status.cppmodule", "C++ module")) + ": "
				+ CppModuleStateText();
			const std::string moduleHint = CppModuleHintText();
			const float contentW = std::max(0.0f, available - rightWidth - 24);
			const float titleW = std::ceil(ctx.MeasureTextWidth(moduleTitle, 12.0f));
			const float leftWidth = std::min(std::ceil(ctx.MeasureTextWidth(left, 12.0f)),
				contentW - std::min(titleW, contentW * 0.45f));
			const Wui::WuiRect documentRect { rect.X + 8, rect.Y, leftWidth, rect.H };
			Wui::LiteralLabel(ctx, documentRect, left, m_Theme.TextMuted, 12.0f);
			const float chipX = documentRect.X + leftWidth + 12;
			const float chipWidth = contentW - leftWidth;
			const std::string fullText = moduleHint.empty() ? moduleTitle : moduleTitle + " — " + moduleHint;
			const bool fitsHint = ctx.MeasureTextWidth(fullText, 12.0f) <= chipWidth;
			const auto& chipText = fitsHint ? fullText : moduleTitle;
			const bool moduleLoaded = m_Editor.IsCppModuleLoaded();
			const Wui::WuiRect chip { chipX, rect.Y + 2, std::min(chipWidth,
				std::ceil(ctx.MeasureTextWidth(chipText, 12.0f))), rect.H - 4 };
			Wui::LiteralLabel(ctx, chip, chipText, moduleLoaded ? m_Theme.TextMuted : m_Theme.Warning, 12.0f);
			std::string moduleTooltip = titleW > chipWidth ? fullText : moduleHint;
			if (!module.Message.empty())
				moduleTooltip += (moduleTooltip.empty() ? "" : "\n") + module.Message;
			size_t shown = 0;
			for (const std::string& diagnostic : module.Diagnostics)
			{
				if (shown >= 10)
					break;
				++shown;
				moduleTooltip += "\n" + diagnostic;
			}
			if (module.Diagnostics.size() > shown)
			{
				moduleTooltip += "\n" + std::to_string(module.Diagnostics.size() - shown) + " "
					+ Wui::Tr("status.cppmodule.diagnostics.more",
						"more migration diagnostics (see the AI channel module.status)");
			}
			if (!moduleTooltip.empty()) Wui::Tooltip(ctx, chip, moduleTooltip);
			Wui::WuiAccessNode moduleNode;
			moduleNode.Id = Wui::HashId("cppmodule.status");
			moduleNode.Window = "main";
			moduleNode.Panel = "shell";
			moduleNode.Kind = "status";
			moduleNode.Label = Wui::Tr("status.cppmodule.label", "C++ module status");
			moduleNode.Value = m_Editor.CppModuleStateName();
			moduleNode.Tooltip = moduleTooltip;
			moduleNode.Rect = chip;
			moduleNode.Enabled = false;
			moduleNode.Interactive = false;
			moduleNode.Visible = true;
			Wui::WuiAccessibility::Get().Register(moduleNode);
			if (module.Sequence > 0)
			{
				std::string summary = std::string("ok=") + (module.Ok ? "true" : "false")
					+ " rolledBack=" + (module.RolledBack ? "true" : "false")
					+ " abi=" + std::to_string(module.AbiVersion)
					+ " drained=" + std::to_string(module.InstancesDrained)
					+ " restored=" + std::to_string(module.InstancesRestored)
					+ " diagnostics=" + std::to_string(module.Diagnostics.size());
				Wui::WuiAccessNode resultNode;
				resultNode.Id = Wui::HashId("cppmodule.result");
				resultNode.Window = "main";
				resultNode.Panel = "shell";
				resultNode.Kind = "status";
				resultNode.Label = Wui::Tr("status.cppmodule.result", "C++ module reload result");
				resultNode.Value = summary;
				resultNode.Tooltip = moduleTooltip;
				resultNode.Rect = chip;
				resultNode.Enabled = false;
				resultNode.Interactive = false;
				resultNode.Visible = true;
				Wui::WuiAccessibility::Get().Register(resultNode);
			}
		}
		Wui::LiteralLabel(ctx, renderer, rightText, m_Theme.TextMuted, 12.0f);
		Wui::WuiAccessNode node;
		node.Id = Wui::HashId("shell.status");
		node.Window = "main";
		node.Panel = "shell";
		node.Kind = "status";
		node.Label = Wui::Tr("status.bar.label", "Editor status bar");
		node.Value = left + "   |   " + rightText;
		node.Rect = rect;
		node.Enabled = false;
		node.Interactive = false;
		node.Visible = true;
		Wui::WuiAccessibility::Get().Register(node);
		DrawStatusNotice(ctx, rect);
	}


std::string EditorShell::CppModuleStateText() const{
		switch (m_Editor.GetCppModuleStatus().State)
		{
			case EditorLayer::CppModuleState::Loaded: return Wui::Tr("status.cppmodule.loaded", "loaded");
			case EditorLayer::CppModuleState::Unloaded: return Wui::Tr("status.cppmodule.unloaded", "unloaded");
			case EditorLayer::CppModuleState::Reloading: return Wui::Tr("status.cppmodule.reloading", "reloading");
			case EditorLayer::CppModuleState::RolledBack: return Wui::Tr("status.cppmodule.rolled_back", "rolled-back");
		}
		return Wui::Tr("status.cppmodule.unloaded", "unloaded");
	}


std::string EditorShell::CppModuleHintText() const{
		switch (m_Editor.GetCppModuleStatus().State)
		{
			case EditorLayer::CppModuleState::Unloaded:
				return Wui::Tr("status.cppmodule.hint.unloaded",
					"Game.dll is not loaded — use File ▶ Build & Reload C++ Module");
			case EditorLayer::CppModuleState::Reloading:
				return Wui::Tr("status.cppmodule.hint.reloading",
					"Game.dll unloaded for rebuild — use File ▶ Build & Reload C++ Module to build and load it");
			case EditorLayer::CppModuleState::RolledBack:
				return Wui::Tr("status.cppmodule.hint.rolled_back",
					"the new build was rejected; the previous Game.dll is loaded again (see diagnostics)");
			case EditorLayer::CppModuleState::Loaded:
			{
				const size_t diagnostics = m_Editor.GetCppModuleStatus().Diagnostics.size();
				if (diagnostics > 0)
					return std::to_string(diagnostics) + " " + Wui::Tr("status.cppmodule.hint.diagnostics",
						"field migration diagnostics — hover here for the details");
				break;
			}
		}
		return std::string();
	}


void EditorShell::NotifyCppModuleResult(){
		const EditorLayer::CppModuleStatus& module = m_Editor.GetCppModuleStatus();
		std::string text = CppModuleStateText();
		if (!module.Message.empty())
			text += " — " + module.Message;
		if (!module.Diagnostics.empty())
		{
			text += " — " + std::to_string(module.Diagnostics.size()) + " "
				+ Wui::Tr("notice.cppmodule.diagnostics", "field migration diagnostics") + ": "
				+ module.Diagnostics.front();
		}
		Notify(text);
	}


void EditorShell::RenderNode(Wui::WuiContext& ctx, Wui::DockNode& node, const Wui::WuiRect& area){
		if (node.IsTabs())
			RenderTabs(ctx, node, area);
		else
			RenderSplit(ctx, node, area);
	}


void EditorShell::DrawStatusNotice(Wui::WuiContext& ctx, const Wui::WuiRect& statusBar){
		if (!m_Notice.Active || m_Notice.Text.empty())
			return;
		if (ctx.WasKeyPressed(KeyCodes::Escape))
		{
			m_Notice.Active = false;
			return;
		}
		const double now = ShellNowSeconds();
		const auto display = Wui::EllipsizeMiddleToWidth(ctx, m_Notice.Text, std::max(0.f, statusBar.W - 40.f), 12.f);
		const float textWidth = ctx.MeasureTextWidth(display, 12.0f);
		const float reserve = ctx.WindowKey() == "main" ? 180.f : 4.f;
		const Wui::WuiRect chip { statusBar.X + std::max(4.f, statusBar.W - reserve - textWidth - 30.f), statusBar.Y + 2.0f,
			textWidth + 30.0f, statusBar.H - 4.0f };
		const bool hovered = ctx.IsHovered(chip);
		if (hovered)
			ctx.SetCursor(Wui::WuiCursor::Hand);
		if (!m_Notice.Timing.Update(now, hovered, 4.0, 1.2, 0.25))
		{
			m_Notice.Active = false;
			return;
		}
		const float alpha = m_Notice.Timing.Alpha;

		const Wui::WuiColor background { m_Theme.ActiveBg.R, m_Theme.ActiveBg.G, m_Theme.ActiveBg.B,
			(hovered ? 0.95f : 0.75f) * alpha };
		ctx.Commands().push_back({ Wui::WuiDrawKind::Rect, chip, background, 3.0f });
		ctx.Commands().push_back({ Wui::WuiDrawKind::RectOutline, chip,
			{m_Theme.Accent.R, m_Theme.Accent.G, m_Theme.Accent.B, alpha}, 3.0f, 1.0f });
		ctx.Commands().push_back({ Wui::WuiDrawKind::Text, { chip.X + 10.0f, chip.Y + 3.0f, 0, 0 },
			{m_Theme.Text.R, m_Theme.Text.G, m_Theme.Text.B, alpha}, 0.0f, 1.0f, display, 12.0f, false });
		if (hovered)
		{
			const Wui::WuiRect close { chip.X + chip.W - 18.0f, chip.Y + 2.0f, 14.0f, chip.H - 4.0f };
			ctx.Commands().push_back({ Wui::WuiDrawKind::Text, { close.X + 3.0f, close.Y + 2.0f, 0, 0 },
				m_Theme.TextMuted, 0.0f, 1.0f, "x", 12.0f, false });
			if (ctx.IsClicked(close) || ctx.IsClicked(chip))
			{
				m_Notice.Active = false;
				return;
			}
		}
		Wui::WuiAccessNode node;
		node.Id = Wui::HashId("shell.notice");
		node.Window = ctx.WindowKey();
		node.Panel = "shell";
		node.Kind = "notice";
		node.Label = Wui::Tr("notice.label", "Status notice");
		node.Value = m_Notice.Text;
		node.Rect = chip;
		node.Enabled = true;
		node.Interactive = true;
		node.Visible = true;
		node.Tooltip = Wui::Tr("notice.tooltip", "Click to dismiss (Esc). It stays while the pointer is on it.");
		Wui::WuiAccessibility::Get().Register(node);
	}


Wui::WuiRect EditorShell::RestorePromptRect(const Wui::WuiRect& statusBar) const{
		constexpr float width = 520.0f;
		constexpr float height = 84.0f;
		return { statusBar.X + statusBar.W - width - 12.0f, statusBar.Y - height - 8.0f, width, height };
	}


void EditorShell::DrawRestorePrompt(Wui::WuiContext& ctx, const Wui::WuiRect& statusBar){
		if (!RestorePromptVisible())
			return;

		const Wui::WuiRect panel = RestorePromptRect(statusBar);
		const float height = panel.H;
		const double now = ShellNowSeconds();
		if (m_RestorePromptTiming.ShownAt <= 0.0)
			m_RestorePromptTiming.ShownAt = now;
		const bool promptHovered = ctx.IsHovered(panel);
		if (!m_RestorePromptTiming.Update(now, promptHovered, 15.0, 1.5, 0.3))
		{
			m_RestoreDismissed = true;
			m_RestorePromptTiming = TimedNotice {};
			PushNotice(Wui::Tr("notice.restore.skipped", "Skipped restoring last session's windows"));
			WLD_CORE_INFO("[float] restore prompt timed out (windows kept in layout for next start)");
			return;
		}
		const float alpha = m_RestorePromptTiming.Alpha;
		Wui::WuiTheme promptTheme = m_Theme;
		if (alpha < 0.999f)
		{
			auto fade = [alpha](Wui::WuiColor& color) { color.A *= alpha; };
			fade(promptTheme.PanelBg); fade(promptTheme.PanelHeader); fade(promptTheme.Border);
			fade(promptTheme.Text); fade(promptTheme.TextMuted); fade(promptTheme.TextDisabled);
			fade(promptTheme.Accent); fade(promptTheme.ButtonBg); fade(promptTheme.ButtonHover);
			fade(promptTheme.ActiveBg);
		}
		ctx.PushOverlay();
		ctx.Commands().push_back({ Wui::WuiDrawKind::Rect, panel, promptTheme.PanelBg, 5.0f });
		ctx.Commands().push_back({ Wui::WuiDrawKind::RectOutline, panel, promptTheme.Border, 5.0f, 1.0f });
		ctx.Commands().push_back({ Wui::WuiDrawKind::Rect, { panel.X, panel.Y, panel.W, 3.0f },
			promptTheme.Accent, 2.0f });

		const size_t count = m_PendingFloatRestore.size();
		std::string names;
		for (size_t i = 0; i < count && i < 3; ++i)
			names += std::string(i == 0 ? "" : ", ") + std::string(PanelTitle(m_PendingFloatRestore[i].Panels.front()));
		if (count > 3)
			names += Wui::Tr("modal.restore.more", " …");
		Wui::Label(ctx, { panel.X + 12.0f, panel.Y + 10.0f },
			Wui::Tr("modal.restore.body", "Last session left these windows open:"), promptTheme.Text, 13.0f);
		Wui::Label(ctx, { panel.X + 12.0f, panel.Y + 28.0f }, names, promptTheme.TextMuted, 12.0f);

		const Wui::WuiRect closeRect { panel.X + panel.W - 20.0f, panel.Y + 6.0f, 14.0f, 14.0f };
		const bool closeHovered = ctx.IsHovered(closeRect);
		if (closeHovered)
			ctx.Commands().push_back({ Wui::WuiDrawKind::Rect, closeRect, promptTheme.ButtonHover, 2.0f });
		ctx.Commands().push_back({ Wui::WuiDrawKind::Text, { closeRect.X + 3.0f, closeRect.Y - 1.0f, 0, 0 },
			closeHovered ? promptTheme.Text : promptTheme.TextMuted, 0.0f, 1.0f, "x", 12.0f, false });

		const float rowY = panel.Y + height - 28.0f;
		const bool tabsClicked = Wui::Button(ctx, Wui::HashId("restore.prompt.tabs"),
			{ panel.X + 12.0f, rowY, 132.0f, 22.0f },
			Wui::Tr("modal.restore.tabs", "Restore as Tabs"), promptTheme);
		const bool layoutClicked = Wui::Button(ctx, Wui::HashId("restore.prompt.layout"),
			{ panel.X + 150.0f, rowY, 140.0f, 22.0f },
			Wui::Tr("modal.restore.layout", "Restore Layout"), promptTheme);
		const bool noneClicked = Wui::Button(ctx, Wui::HashId("restore.prompt.none"),
			{ panel.X + 296.0f, rowY, 104.0f, 22.0f },
			Wui::Tr("modal.restore.none", "Don't Restore"), promptTheme);
		const Wui::LocalizedLabel remember = Wui::TrLabel("modal.restore.remember", "Remember");
		Wui::Checkbox(ctx, Wui::HashId("restore.prompt.remember"),
			{ panel.X + panel.W - 112.0f, rowY + 1.0f, 104.0f, 20.0f },
			remember.Text, remember.Term, m_RestoreAskRemember, promptTheme);

		const bool escape = ctx.WasKeyPressed(KeyCodes::Escape);
		const bool dismiss = closeHovered && ctx.Input().MouseClicked[0];
		ctx.PopOverlay();

		Wui::WuiAccessNode node;
		node.Id = Wui::HashId("shell.restore.prompt");
		node.Window = "main";
		node.Panel = "shell";
		node.Kind = "notice";
		node.Label = Wui::Tr("modal.restore.title", "Restore Independent Windows");
		node.Value = names;
		node.Rect = panel;
		node.Enabled = true;
		node.Interactive = false;
		node.Visible = true;
		node.Tooltip = Wui::Tr("modal.restore.hint",
			"Top-bar tabs keep the desktop clean and never steal focus; floating windows come back without focus too.");
		Wui::WuiAccessibility::Get().Register(node);

		if (!(tabsClicked || layoutClicked || noneClicked || dismiss || escape))
			return;

		std::vector<PendingFloatRestore> pending = std::move(m_PendingFloatRestore);
		m_PendingFloatRestore.clear();
		Editor::EditorPreferences& preferences = Editor::EditorPreferences::Get();
		if (tabsClicked)
		{
			RestoreIndependentWindows(pending, true);
			if (m_RestoreAskRemember)
				preferences.SetRestoreWindows(Editor::RestoreWindowsMode::Tabs);
		}
		else if (layoutClicked)
		{
			RestoreIndependentWindows(pending, false);
			if (m_RestoreAskRemember)
				preferences.SetRestoreWindows(Editor::RestoreWindowsMode::Layout);
		}
		else
		{
			if (noneClicked && m_RestoreAskRemember)
			{
				preferences.SetRestoreWindows(Editor::RestoreWindowsMode::None);
				SaveLayout();
			}
			else
			{
				m_PendingFloatRestore = std::move(pending);
				m_RestoreDismissed = true;
			}
			PushNotice(Wui::Tr("notice.restore.skipped", "Skipped restoring last session's windows"));
			WLD_CORE_INFO("[float] restore declined ({0} windows kept in layout)", m_PendingFloatRestore.size());
		}
	}


void EditorShell::RenderSplit(Wui::WuiContext& ctx, Wui::DockNode& node, const Wui::WuiRect& area){
		const bool row = node.Direction == Wui::WuiDirection::Row;
		const size_t count = node.Children.size();
		if (count == 0)
			return;
		const float total = row ? area.W : area.H;
		const bool collapsed = ctx.WindowKey() == "main" && m_Layout.IsCollapsedSplit(node);
		const float firstSize = collapsed ? std::max(0.0f, total - 24.0f) : total * node.Ratio;
		float cursor = 0;
		for (size_t i = 0; i < count; ++i)
		{
			float size = 0;
			if (count == 1) size = total;
			else if (count == 2) size = i == 0 ? firstSize : total - firstSize;
			else size = total / static_cast<float>(count);

			Wui::WuiRect childArea = row
				? Wui::WuiRect { area.X + cursor, area.Y, size, area.H }
				: Wui::WuiRect { area.X, area.Y + cursor, area.W, size };
			RenderNode(ctx, node.Children[i], childArea);
			cursor += size;

			if (!collapsed && i + 1 < count)
			{
				const Wui::WuiRect splitterArea = row
					? Wui::WuiRect { area.X + cursor - 2, area.Y, 4, area.H }
					: Wui::WuiRect { area.X, area.Y + cursor - 2, area.W, 4 };
				const Wui::SplitterResult split = Wui::Splitter(ctx, splitterArea, row, m_Theme, m_DragSplitNode == &node);
				if (split.Hovered && ctx.IsClicked(splitterArea))
				{
					m_SplitterDragging = true;
					m_DragSplitNode = &node;
					m_DragSplitRow = row;
					m_SplitterBeforeJson = m_Layout.Serialize();
				}
			}
		}

		if (m_DragSplitNode == &node && m_SplitterDragging)
		{
			const float mouse = row ? ctx.Input().MousePos.x - area.X : ctx.Input().MousePos.y - area.Y;
			node.Ratio = std::max(0.05f, std::min(0.95f, mouse / std::max(1.0f, total)));
			if (ctx.Input().MouseReleased[0])
			{
				m_SplitterDragging = false;
				m_DragSplitNode = nullptr;
				RecordDockChange(ctx, "resize", "", m_SplitterBeforeJson);
			}
		}
	}


void EditorShell::RenderTabs(Wui::WuiContext& ctx, Wui::DockNode& node, const Wui::WuiRect& area){
		const float tabH = 24;
		if (!node.Panels.empty())
			for (const std::string& panel : node.Panels)
				m_LastDockAnchors[panel] = node.Panels.front();
		std::vector<Wui::DockTab> tabs;
		tabs.reserve(node.Panels.size());
		for (size_t i = 0; i < node.Panels.size(); ++i)
			tabs.push_back({ Wui::HashId(("tab." + node.Panels[i]).c_str()), PanelTitle(node.Panels[i]), i == node.Active });
		const Wui::DockTabBarResult tabResult = Wui::DockTabBar(ctx, { area.X, area.Y, area.W, tabH }, tabs, m_Theme);
		const bool keyboard = WorkspaceMenuKey(ctx);
		for (size_t i = 0; i < tabResult.TabRects.size(); ++i)
		{
			const auto& rect = tabResult.TabRects[i];
			if (rect.W <= 0.0f || rect.H <= 0.0f) continue;
			const auto& panel = node.Panels[i];
			m_DockHits.push_back({ ctx.WindowKey(), panel, rect });
			const bool menuKey = keyboard && (ctx.Focus() == tabs[i].Id ||
				(!ctx.Focus() && i == node.Active && EditingPanelId() == panel));
			RouteWorkspaceMenu(ctx, tabs[i].Id, rect, menuKey,
				[&](bool byKey) { OpenWorkspaceMenu(ctx, panel, byKey); });
			if (tabResult.Hovered == static_cast<int>(i) && ctx.Input().MousePos.x < rect.X + rect.W - 20.0f
				&& !ctx.Input().MouseDown[0] && !ctx.HasOpenPopup())
				WorkspaceTabHint(ctx, rect, tabs[i].Title, CanDuplicateWorkspacePage(panel));
		}
		if (node.Active < node.Panels.size()) m_DockHits.push_back({ctx.WindowKey(), node.Panels[node.Active], area});
		if (tabResult.DragStart >= 0 && static_cast<size_t>(tabResult.DragStart) < node.Panels.size())
			BeginWorkspaceDrag(ctx, node.Panels[tabResult.DragStart], false, tabResult.PressPosition);

		if (tabResult.Clicked >= 0 && static_cast<size_t>(tabResult.Clicked) < node.Panels.size())
		{
			const std::string clickedPanel = node.Panels[tabResult.Clicked];
			if (auto* host = WorkspaceHost(ctx.WindowKey())) host->ActivatePanel(clickedPanel);
			else { m_Layout.Activate(clickedPanel); m_LastEditingPanel = clickedPanel; }
			m_ViewUsage[clickedPanel] = ++m_UseSerial;
			SaveLayout();
			if (clickedPanel == "terrain_editor")
				SetEditorToolMode(EditorToolMode::Landscape);
			else if (clickedPanel == "foliage_editor")
				SetEditorToolMode(EditorToolMode::Foliage);
			m_TabDragPanel.clear();
		}
		if (tabResult.Closed >= 0 && static_cast<size_t>(tabResult.Closed) < node.Panels.size())
		{
			m_PendingPanelCloses.push_back(node.Panels[tabResult.Closed]);
		}

		const Wui::WuiRect content { area.X, area.Y + tabH, area.W, area.H - tabH };
		if (content.W > 0 && content.H > 0 && !node.Panels.empty())
		{
			const std::string& active = node.Panels[node.Active];
			const bool ownsPanelModal = !m_PanelModalOwner.empty() && m_PanelModalOwner == active;
			if (ownsPanelModal)
				Wui::EndModalInputBlock(ctx);
			RenderPanelContent(ctx, active, content);
			if (ownsPanelModal)
				Wui::BeginModalInputBlock(ctx);
		}

		std::string dragPayload;
		if (!m_EdgeDockActive && ctx.IsDragActive(&dragPayload) && dragPayload.rfind("panel:", 0) == 0
			&& !IsIndependentPanel(dragPayload.substr(6)) && ctx.IsHovered(area))
		{
			const glm::vec2 rel = ctx.Input().MousePos - glm::vec2 { area.X, area.Y };
			const float lx = area.W > 0 ? rel.x / area.W : 0;
			const float ly = area.H > 0 ? rel.y / area.H : 0;
			Wui::DropZone targetZone = Wui::DropZone::Center;
			if (lx < 0.25f) targetZone = Wui::DropZone::Left;
			else if (lx > 0.75f) targetZone = Wui::DropZone::Right;
			else if (ly < 0.25f) targetZone = Wui::DropZone::Top;
			else if (ly > 0.75f) targetZone = Wui::DropZone::Bottom;
			ctx.DropTarget(area, "panel:");
			m_DropZone = targetZone;
			Wui::WuiRect zone = area;
			if (m_DropZone == Wui::DropZone::Left) zone.W = area.W * 0.25f;
			else if (m_DropZone == Wui::DropZone::Right) { zone.X = area.X + area.W * 0.75f; zone.W = area.W * 0.25f; }
			else if (m_DropZone == Wui::DropZone::Top) zone.H = area.H * 0.25f;
			else if (m_DropZone == Wui::DropZone::Bottom) { zone.Y = area.Y + area.H * 0.75f; zone.H = area.H * 0.25f; }
			else zone.H = tabH;
			m_DropPreviewRect = zone;
			m_DropPreviewActive = true;
			if (!node.Panels.empty())
			{
				const std::string target = node.Panels[node.Active];
				if (target != m_LastDragTarget || m_DropZone != m_LastDragZone)
					ctx.RecordOp("drag", "hover", target, ZoneName(m_DropZone));
				m_LastDragTarget = target;
				m_LastDragZone = m_DropZone;
				m_DropTargetPanel = node.Panels[node.Active];
			}
		}
	}


void EditorShell::RenderPanelContent(Wui::WuiContext& ctx, const std::string& id, const Wui::WuiRect& rect){
		static const bool s_ShellTiming = []() {
			const char* env = std::getenv("WLD_FRAME_TIMING");
			return env && env[0] != '\0' && env[0] != '0';
		}();
		const auto pT0 = s_ShellTiming ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
		Wui::PanelBackground(ctx, rect, m_Theme.PanelBg);
		const auto oldPanel = ctx.PanelId();
		const auto oldScope = ctx.BindingScope();
		const auto oldAccessPanel = Wui::WuiAccessibility::Get().CurrentPanel();
		Wui::WuiAccessibility::Get().SetPanel(id);
		ctx.SetPanelId(id);
		const auto it = m_PanelRegistry.find(id);
		if (it != m_PanelRegistry.end())
		{
			auto* instance = it->second.get();
			auto [scope, created] = m_PanelScopes.try_emplace(instance, m_NextPanelScope);
			if (created) ++m_NextPanelScope;
			else MovePanelState(id, ctx);
			ctx.SetBindingScope(scope->second);
			if (ctx.KeyboardPanel() == scope->second && &ctx == m_Ctx && m_ActiveWindowTag.empty() && !m_OpenMenu && !ctx.Modal() &&
				ctx.IsHovered(rect) && (ctx.Input().MouseClicked[0] || ctx.Input().MouseClicked[1]))
				m_LastEditingPanel = id;
			Wui::WuiPanelInputScope inputScope(ctx, rect);
			const auto previous = std::exchange(m_DrawingPanel, id);
			const bool viewport = id == "view" || id.rfind("view#", 0) == 0;
			if (ctx.IsHovered(rect) && (ctx.Input().MouseClicked[0] || ctx.Input().MouseClicked[1]))
			{
				m_ViewUsage[id] = ++m_UseSerial;
				if (auto* host = WorkspaceHost(ctx.WindowKey())) host->ActivatePanel(id);
				else m_LastEditingPanel = id;
			}
			if (viewport) m_Editor.BeginWorkspaceViewport(id, ctx);
			const bool modalBefore = WorkspaceModalOpen();
			try { instance->OnRender(ctx, rect, *this); }
			catch (...)
			{
				if (viewport) m_Editor.EndWorkspaceViewport();
				m_DrawingPanel = previous;
				throw;
			}
			if (!modalBefore && WorkspaceModalOpen()) m_ModalWindow = ctx.WindowKey();
			if (viewport) m_Editor.EndWorkspaceViewport();
			m_DrawingPanel = previous;
		}
		else
			Label(ctx, { rect.X + 8, rect.Y + 8 }, PanelTitle(id), m_Theme.TextMuted, 14.0f);
		ctx.SetBindingScope(oldScope);
		ctx.SetPanelId(oldPanel);
		Wui::WuiAccessibility::Get().SetPanel(oldAccessPanel);
		if (s_ShellTiming)
		{
			const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - pT0).count();
			static std::unordered_map<std::string, double> s_PanelAccum;
			static uint32_t s_PanelLogTick = 0;
			s_PanelAccum[id] += ms;
			if (id == "view" && ++s_PanelLogTick >= 120)
			{
				std::string msg;
				for (const auto& [pid, totalMs] : s_PanelAccum)
				{
					char buf[64];
					std::snprintf(buf, sizeof(buf), "%s=%.2f ", pid.c_str(), totalMs / static_cast<double>(s_PanelLogTick));
					msg += buf;
				}
				WLD_CORE_INFO("[shell-panels] {0}(ms/frame, n={1})", msg, s_PanelLogTick);
				s_PanelAccum.clear();
				s_PanelLogTick = 0;
			}
		}
	}


void EditorShell::DrawAttachBar(Wui::WuiContext& ctx){
		const auto viewport = ctx.ViewportSize();
		const Wui::WuiRect bar { 0, 0, viewport.x, m_AttachBarHeight };
		constexpr float controlsW = 102.0f; // Three 34-unit window buttons.
		constexpr float captionReserve = 32.0f;
		constexpr float overflowBtnW = 28.0f;
		const float controlsX = std::max(bar.X, bar.X + bar.W - controlsW);
		const float maxRight = std::max(bar.X, controlsX - captionReserve);
		const bool keyboard = WorkspaceMenuKey(ctx);
		Wui::BarSurface(ctx, bar, m_AttachSlotHighlight ? m_Theme.Selection : m_Theme.PanelHeader, m_Theme.Border);

		auto select = [&](const std::string& panel) {
			if (m_ActiveWindowTag == panel) return;
			m_ActiveWindowTag = panel;
			if (!panel.empty()) m_ViewUsage[panel] = ++m_UseSerial;
			m_WorkspaceActions.push_back([this] { SaveLayout(); });
		};
		float x = bar.X + 4.0f;
		if (!m_Layout.FirstPanel().empty())
		{
			const auto mainTitle = Wui::Tr("panel.main_workspace", "Main");
			const float reserve = m_AttachedPanels.empty() ? 4.0f : overflowBtnW + 8.0f;
			const float mainW = std::min(std::max(64.0f, std::ceil(ctx.MeasureTextWidth(mainTitle, 12.5f)) + 16),
				std::max(0.0f, maxRight - x - reserve));
			if (mainW > 0.0f)
			{
				const Wui::WuiRect tab { x, bar.Y + 3.0f, mainW, bar.H - 6.0f };
				const bool active = m_ActiveWindowTag.empty();
				Wui::AttachTag(ctx, tab, mainTitle, active, false, m_Theme);
				const std::string previousPanel = ctx.PanelId();
				ctx.SetPanelId("main");
				const auto mainId = Wui::HashId("shell.attach.main");
				ctx.RegisterFocusable(mainId, tab);
				const auto main = ctx.RouteActionTarget(mainId, tab, "attach-tag");
				if (Wui::TrackDockPress(ctx, main) == Wui::DockMotion::Still && main.Activated)
				{
					ctx.SetFocus(mainId);
					select({});
				}
				Wui::DrawFocusRing(ctx, tab, mainId, m_Theme);
				RouteWorkspaceMenu(ctx, mainId, tab, keyboard && ctx.Focus() == mainId,
					[&](bool byKey) { OpenWorkspaceMenu(ctx, {}, byKey); });
				ctx.SetPanelId(previousPanel);
				RegisterAttachNode("main", tab, active ? "active" : "inactive", mainTitle, true);
				x += mainW + 4.0f;
			}
		}
		const float stripX = x;
		std::string closeRequest;
		std::vector<std::pair<std::string, Wui::WuiRect>> tagHits;

		struct PanelTabInfo
		{
			std::string Panel;
			std::string Title;
			float Width = 0.0f;
			bool Active = false;
		};

		std::vector<PanelTabInfo> allTabs;
		allTabs.reserve(m_AttachedPanels.size());
		float totalPanelsW = 0.0f;
		int activePanelIdx = -1;
		for (size_t i = 0; i < m_AttachedPanels.size(); ++i)
		{
			const std::string& p = m_AttachedPanels[i];
			const std::string title = PanelTitle(p);
			const float tw = ctx.MeasureTextWidth(title, 12.5f);
			const float w = std::clamp(std::ceil(tw) + 32.0f, 68.0f, 224.0f);
			const bool act = (m_ActiveWindowTag == p);
			if (act)
				activePanelIdx = static_cast<int>(i);
			allTabs.push_back({ p, title, w, act });
			totalPanelsW += w + 4.0f;
		}

		int startIdx = 0;
		int endIdx = static_cast<int>(allTabs.size());
		bool hasOverflow = false;

		if (x + totalPanelsW > maxRight && !allTabs.empty())
		{
			hasOverflow = true;
			const float availW = std::max(0.0f, maxRight - x - overflowBtnW - 4.0f);
			for (auto& tab : allTabs)
				tab.Width = std::min(tab.Width, std::max(0.0f, availW - 4));
			if (availW < 72)
				endIdx = 0;
			else if (activePanelIdx < 0)
			{
				startIdx = 0;
				float curW = 0.0f;
				endIdx = 0;
				for (size_t i = 0; i < allTabs.size(); ++i)
				{
					if (curW + allTabs[i].Width + 4.0f > availW && endIdx > 0)
						break;
					curW += allTabs[i].Width + 4.0f;
					endIdx = static_cast<int>(i) + 1;
				}
			}
			else
			{
				startIdx = activePanelIdx;
				endIdx = activePanelIdx + 1;
				float curW = allTabs[static_cast<size_t>(activePanelIdx)].Width + 4.0f;

				while (startIdx > 0)
				{
					const float prevW = allTabs[static_cast<size_t>(startIdx - 1)].Width + 4.0f;
					if (curW + prevW > availW)
						break;
					curW += prevW;
					--startIdx;
				}
				while (endIdx < static_cast<int>(allTabs.size()))
				{
					const float nextW = allTabs[static_cast<size_t>(endIdx)].Width + 4.0f;
					if (curW + nextW > availW)
						break;
					curW += nextW;
					++endIdx;
				}
			}
		}

		std::vector<size_t> overflowPanels;
		if (hasOverflow)
		{
			for (int i = 0; i < startIdx; ++i)
				overflowPanels.push_back(static_cast<size_t>(i));
			for (int i = endIdx; i < static_cast<int>(allTabs.size()); ++i)
				overflowPanels.push_back(static_cast<size_t>(i));
		}

		for (int i = startIdx; i < endIdx; ++i)
		{
			const PanelTabInfo& tabInfo = allTabs[static_cast<size_t>(i)];
			const Wui::WuiRect tab { x, bar.Y + 3.0f, tabInfo.Width, bar.H - 6.0f };
			const Wui::AttachTagResult tag = Wui::AttachTag(ctx, tab, tabInfo.Title, tabInfo.Active, true, m_Theme);
			RegisterAttachNode(tabInfo.Panel, tab, "attached", tabInfo.Title, true);
			const auto tabId = Wui::HashId(("shell.attach." + tabInfo.Panel).c_str());
			const std::string previousPanel = ctx.PanelId();
			ctx.SetPanelId(tabInfo.Panel);
			ctx.RegisterFocusable(tabId, tab);
			Wui::WuiRect body = tab;
			body.W = std::max(0.0f, tag.CloseRect.X - tab.X);
			const auto hit = ctx.RouteDragTarget(tabId, body, "attach-tag");
			const auto motion = Wui::TrackDockPress(ctx, hit);
			if (hit.Pressed && motion != Wui::DockMotion::Cancelled)
			{
				if (hit.Held || (hit.Released && motion == Wui::DockMotion::Dragged))
					BeginWorkspaceDrag(ctx, tabInfo.Panel, false, hit.PressPosition);
			}
			if (hit.Held) Wui::HighlightOutline(ctx, tab, m_Theme.Accent, m_Theme.Radius, 1.0f);
			Wui::DrawFocusRing(ctx, tab, tabId, m_Theme);
			const auto closeId = Wui::HashId(("shell.close." + tabInfo.Panel).c_str());
			ctx.RegisterFocusable(closeId, tag.CloseRect);
			const auto close = ctx.RouteActionTarget(closeId, tag.CloseRect, "attach-close");
			PanelTargets::Access(closeId, tag.CloseRect, "attach-close", Wui::Tr("asset.tab.close", "Close tab"), true);
			Wui::DrawFocusRing(ctx, tag.CloseRect, closeId, m_Theme);
			const auto middle = ctx.RouteActionTarget(tabId, tab, "tab-close-middle", true, 0, 2);
			const auto closeMotion = Wui::TrackDockPress(ctx, close);
			const auto middleMotion = Wui::TrackDockPress(ctx, middle, 2);
			const bool menuKey = keyboard && (ctx.Focus() == tabId || (!ctx.Focus() && tabInfo.Active));
			RouteWorkspaceMenu(ctx, tabId, tab, menuKey,
				[&](bool byKey) { OpenWorkspaceMenu(ctx, tabInfo.Panel, byKey); });
			const bool activateKey = ctx.Focus() == tabId && !ctx.IsTextInputActive() && !ctx.Modal() &&
				!ctx.HasOpenPopup() && (ctx.WasKeyPressed(KeyCodes::Enter) || ctx.WasKeyPressed(KeyCodes::Space));
			if ((closeMotion == Wui::DockMotion::Still && close.Activated) ||
				(middleMotion == Wui::DockMotion::Still && middle.Activated && !ctx.Input().MouseDown[0] && !ctx.IsDragActive(nullptr)))
				closeRequest = tabInfo.Panel;
			else if (((hit.Activated && motion == Wui::DockMotion::Still) || activateKey) &&
				!(m_DragView == tabInfo.Panel && m_DragStarted))
			{
				ctx.SetFocus(tabId);
				select(tabInfo.Panel);
			}
			if (ctx.IsHovered(body) && !ctx.Input().MouseDown[0] && !ctx.HasOpenPopup())
				WorkspaceTabHint(ctx, body, tabInfo.Title, CanDuplicateWorkspacePage(tabInfo.Panel));
			ctx.SetPanelId(previousPanel);
			tagHits.emplace_back(tabInfo.Panel, tab);
			x += tabInfo.Width + 4.0f;
		}

		float stripEnd = controlsX;
		const Wui::WuiId overflowPopupId = Wui::HashId("attachbar.overflow.menu");
		if (overflowPanels.empty())
		{
			if (ctx.IsPopupOpen(overflowPopupId)) ctx.ClosePopup(overflowPopupId);
		}
		else
		{
			stripEnd = std::max(stripX, controlsX - overflowBtnW - 4.0f);
			const Wui::WuiRect overflowBtnRect { stripEnd, bar.Y + 3.0f,
				std::min(overflowBtnW, std::max(0.0f, controlsX - stripEnd)), bar.H - 6.0f };
			const bool popupOpen = ctx.IsPopupOpen(overflowPopupId);
			const auto hint = Wui::Tr("panel.more_tabs", "More tabs…") + " (" + std::to_string(overflowPanels.size()) + ")";
			if (Wui::ButtonEx(ctx, overflowPopupId, overflowBtnRect, "...", m_Theme, true, popupOpen, hint))
			{
				if (popupOpen) ctx.ClosePopup(overflowPopupId);
				else ctx.OpenPopup(overflowPopupId);
			}

			for (size_t oIdx : overflowPanels)
			{
				RegisterAttachNode(allTabs[oIdx].Panel, overflowBtnRect, "overflow", allTabs[oIdx].Title, false);
			}

			if (popupOpen)
			{
				Wui::WuiRect menuPanel;
				float maxTextW = 100.0f;
				for (size_t oIdx : overflowPanels)
				{
					const float tw = ctx.MeasureTextWidth(allTabs[oIdx].Title, 13.0f);
					maxTextW = std::max(maxTextW, tw);
				}
				const float menuW = std::clamp(maxTextW + 54.0f, 160.0f, 320.0f);
				const glm::vec2 pinnedPos { overflowBtnRect.X + overflowBtnRect.W - menuW, overflowBtnRect.Y + overflowBtnRect.H + 2.0f };

				if (Wui::BeginContextMenu(ctx, overflowPopupId, pinnedPos, menuW, overflowPanels.size(), &menuPanel, m_Theme))
				{
					for (size_t oIdx : overflowPanels)
					{
						const PanelTabInfo& oTab = allTabs[oIdx];
						const Wui::WuiRect itemRect = Wui::ContextMenuNextItem(ctx, 24.0f);
						const Wui::WuiRect itemCloseRect { itemRect.X + itemRect.W - 20.0f, itemRect.Y + 4.0f, 16.0f, 16.0f };
						const auto selectId = Wui::HashId(("shell.overflow.tab." + oTab.Panel).c_str());
						const auto closeId = Wui::HashId(("shell.overflow.close." + oTab.Panel).c_str());
						const Wui::WuiRect nameRect {itemRect.X, itemRect.Y, itemRect.W - 24, itemRect.H};
						const bool choose = Wui::ContextMenuToggleItem(ctx, selectId, nameRect,
							Wui::EllipsizeMiddleToWidth(ctx, oTab.Title, nameRect.W - 32, 15), oTab.Active, m_Theme);
						if (Wui::ButtonEx(ctx, closeId, {itemCloseRect.X - 4, itemRect.Y, 24, itemRect.H},
							"×", m_Theme, true, false, Wui::Tr("asset.tab.close", "Close tab"), Wui::ButtonTone::Muted))
						{
							closeRequest = oTab.Panel;
							ctx.CloseAllPopups();
						}
						else if (choose)
						{
							select(oTab.Panel);
							ctx.CloseAllPopups();
						}
					}
					Wui::EndContextMenu(ctx, overflowPopupId, menuPanel, m_Theme);
				}
			}
		}

		for (const auto& [id, rect] : tagHits)
		{
			FloatWindowHost* host = FindFloatHost(id);
			if (!host)
				continue;
			for (const std::string& panel : host->Panels())
			{
				if (panel == id)
					continue;
				RegisterAttachNode(panel, rect, "attached-tab", PanelTitle(panel), false);
			}
		}

		{
			int mainX = 0, mainY = 0;
			if (Application::HasInstance())
				Application::Get().GetWindow().GetPosition(&mainX, &mainY);
			for (const std::unique_ptr<FloatWindowHost>& host : m_FloatHosts)
			{
				if (host->IsHidden())
					continue;
				const Wui::WuiRect screen = host->ScreenRect();
				const Wui::WuiRect local { screen.X - static_cast<float>(mainX),
					screen.Y - static_cast<float>(mainY), screen.W, screen.H };
				for (const std::string& panel : host->Panels())
					RegisterAttachNode(panel, local, "floating", PanelTitle(panel), false);
			}
		}

		if (!closeRequest.empty()) m_PendingPanelCloses.push_back(closeRequest);
		// The overflow button sits at the far end, beyond the reserved title
		// space. The drop region is contiguous and never includes window chrome.
		RegisterWorkspaceStrip(ctx, { stripX, bar.Y, std::max(0.0f, stripEnd - stripX), bar.H }, tagHits);
		const Wui::WuiRect caption { x, bar.Y, std::max(0.0f, stripEnd - x), bar.H };
		const auto moveId = Wui::HashId("shell.window.move");
		ctx.RegisterFocusable(moveId, caption);
		const auto move = ctx.RouteDragTarget(moveId, caption, "window-move");
		Wui::DrawFocusRing(ctx, caption, moveId, m_Theme);
		PanelTargets::Access(moveId, caption, "window-move", Wui::Tr("workspace.workspace", "Workspace"), true);
		RouteWorkspaceMenu(ctx, moveId, caption, keyboard && ctx.Focus() == moveId,
			[&](bool byKey) { OpenWorkspaceMenu(ctx, {}, byKey); });

		const auto control = Wui::WindowControls(ctx, { controlsX, bar.Y, controlsW, bar.H }, m_Theme,
			Application::HasInstance() && Application::Get().GetWindow().IsMaximized());
		if (control == Wui::WindowControl::Minimize && Application::HasInstance())
			Application::Get().GetWindow().Minimize();
		else if (control == Wui::WindowControl::Maximize && Application::HasInstance())
			Application::Get().GetWindow().MaximizeOrRestore();
		else if (control == Wui::WindowControl::Close)
		{
			if (!CloseInitialWorkspace()) m_Editor.CloseAction();
		}
		else if (move.Pressed && move.Held && m_DragView.empty() &&
			!ctx.Modal() && !ctx.HasOpenPopup() && !ctx.IsDragActive(nullptr))
		{
			ctx.ConsumePointerClick();
			DragWorkspaceCaption(ctx, move.PressPosition);
		}
	}


void EditorShell::RenderFloating(Wui::WuiContext& ctx){
		if (m_AttachCooldownFrames > 0)
			--m_AttachCooldownFrames;
		m_AttachSlotHighlight = false;

		const glm::vec2 viewport = ctx.ViewportSize();
		const float uiScale = Wui::UiScale();
		m_AttachSlotScreenRect = { 0, 0.0f, viewport.x * uiScale, m_AttachBarHeight * uiScale };
		int windowX = 0, windowY = 0;
		if (Application::HasInstance())
			Application::Get().GetWindow().GetPosition(&windowX, &windowY);
		m_AttachSlotScreenRect.X += static_cast<float>(windowX);
		m_AttachSlotScreenRect.Y += static_cast<float>(windowY);

		for (size_t i = 0; i < m_Layout.Floating.size(); ++i)
		{
			const std::string panel = m_Layout.Floating[i].Panel;
			if (IsIndependentPanel(panel) || FindFloatHost(panel))
				continue;
			bool closed = false;
			RenderFloatWindow(ctx, m_Layout.Floating[i], &closed);
			if (closed)
			{
				HideFloatPanel(panel, &ctx);
				break;
			}
		}
		if (!m_BringFloatFront.empty())
		{
			m_Layout.BringFloatToFront(m_BringFloatFront);
			m_BringFloatFront.clear();
		}
		if (m_DropPreviewActive)
			Wui::DropZoneOverlay(ctx, m_DropPreviewRect, 0.30f, 3.0f);
	}


	//
void EditorShell::RenderIndependentWindows(Wui::WuiContext& ctx){
		const auto count = m_FloatHosts.size();
		for (size_t i = 0; i < count && i < m_FloatHosts.size(); ++i)
		{
			auto& host = *m_FloatHosts[i];
			if (host.IsHidden() || host.Empty()) continue;
			const auto key = host.Key();
			const auto generation = host.Generation();
			bool alive = true;
			try { alive = host.Render(); }
			catch (const std::exception& error)
			{
				WLD_CORE_ERROR("[workspace] presentation failed for {0}: {1}", key, error.what());
				if (Application::HasInstance()) Application::Get().GetWindow().MakeCurrent();
				continue;
			}
			// Close requests take precedence over a drop queued by an earlier
			// surface. Its captured source/target stamps will then fail validation.
			if (!alive) m_WorkspaceActions.insert(m_WorkspaceActions.begin(), [this, key, generation] {
				if (auto* host = WorkspaceHost(key); host && host->Generation() == generation) RequestWorkspaceClose(key);
			});
			else if (auto closing = host.TakeCloseRequest(); !closing.empty())
				m_PendingPanelCloses.push_back(closing);
			const auto rect = host.ScreenRect();
			for (const auto& panel : host.Panels())
				if (auto* entry = m_Layout.FindFloat(panel)) entry->Rect = rect;
			m_LastFloatScreenRects[key] = rect;
		}
		if (Application::HasInstance()) Application::Get().GetWindow().MakeCurrent();
		for (const auto& panel : m_PendingPanelCloses)
			m_WorkspaceActions.insert(m_WorkspaceActions.begin(), [this, panel, key = WorkspaceOf(panel)] {
				if (!key.empty() && WorkspaceOf(panel) == key) RequestWorkspaceClose(key, panel);
			});
		m_PendingPanelCloses.clear();
	}

void EditorShell::RenderFloatWindow(Wui::WuiContext& ctx, Wui::DockFloat& window, bool* closed){
		const float titleH = 24.0f;
		const glm::vec2 viewport = ctx.ViewportSize();
		const float topLimit = CurrentMenuBarHeight() + m_AttachBarHeight;
		Wui::WuiRect& rect = window.Rect;

		rect.W = std::max(240.0f, std::min(rect.W, std::max(240.0f, viewport.x - 16.0f)));
		rect.H = std::max(160.0f, std::min(rect.H, std::max(160.0f, viewport.y - topLimit - 16.0f)));
		rect.X = std::max(8.0f, std::min(rect.X, std::max(8.0f, viewport.x - rect.W - 8.0f)));
		rect.Y = std::max(topLimit, std::min(rect.Y, std::max(topLimit, viewport.y - rect.H - 8.0f)));
		if (std::getenv("WLD_TRACE_UI"))
		{
			static int traced = 0;
			if (traced < 60)
			{
				++traced;
				WLD_CORE_INFO("[float] in-window '{0}' rect=({1},{2},{3},{4})",
					window.Panel, rect.X, rect.Y, rect.W, rect.H);
			}
		}

		ctx.PushOverlay();
		ctx.Commands().push_back({ Wui::WuiDrawKind::Rect, rect, m_Theme.PanelBg, 5.0f });
		ctx.Commands().push_back({ Wui::WuiDrawKind::RectOutline, rect, m_Theme.Border, 5.0f, 1.0f });
		const Wui::WuiRect title { rect.X, rect.Y, rect.W, titleH };
		ctx.Commands().push_back({ Wui::WuiDrawKind::Rect, title, m_Theme.PanelHeader, 5.0f });
		Wui::LiteralLabel(ctx, { title.X + 8, title.Y, title.W - 36, title.H }, PanelTitle(window.Panel), m_Theme.Text, 14);

		const Wui::WuiRect close { title.X + title.W - 22.0f, title.Y + 5.0f, 14.0f, 14.0f };
		const bool overClose = ctx.IsHovered(close);
		if (overClose)
			ctx.Commands().push_back({ Wui::WuiDrawKind::Rect, close, m_Theme.ButtonHover, 2.0f });
		Label(ctx, { close.X + 3.0f, close.Y - 2.0f }, "x", m_Theme.TextMuted, 13.0f);
		const bool closeClicked = ctx.IsClicked(close);

		if (!closeClicked && !overClose && ctx.IsClicked(title))
		{
			m_BringFloatFront = window.Panel;
			m_MovingFloat = window.Panel;
			m_FloatGrabOffset = ctx.Input().MousePos - glm::vec2 { rect.X, rect.Y };
			m_FloatChangeBefore = m_Layout.Serialize();
			ctx.BeginDrag(Wui::HashId(("float." + window.Panel).c_str()), "panel:" + window.Panel);
		}
		if (m_MovingFloat == window.Panel && ctx.IsDragActive(nullptr))
		{
			rect.X = std::max(8.0f, std::min(ctx.Input().MousePos.x - m_FloatGrabOffset.x,
				std::max(8.0f, viewport.x - rect.W - 8.0f)));
			rect.Y = std::max(topLimit, std::min(ctx.Input().MousePos.y - m_FloatGrabOffset.y,
				std::max(topLimit, viewport.y - rect.H - 8.0f)));
			ctx.SetCursor(Wui::WuiCursor::Hand);
		}

		const Wui::WuiRect grip { rect.X + rect.W - 16.0f, rect.Y + rect.H - 16.0f, 16.0f, 16.0f };
		const Wui::WuiRect rightEdge { rect.X + rect.W - 5.0f, rect.Y + titleH, 5.0f, std::max(0.0f, rect.H - titleH - 16.0f) };
		const Wui::WuiRect bottomEdge { rect.X, rect.Y + rect.H - 5.0f, std::max(0.0f, rect.W - 16.0f), 5.0f };
		const bool gripHover = ctx.IsHovered(grip);
		const bool rightHover = !gripHover && ctx.IsHovered(rightEdge);
		const bool bottomHover = !gripHover && !rightHover && ctx.IsHovered(bottomEdge);

		if (gripHover)
		{
			ctx.Commands().push_back({ Wui::WuiDrawKind::Rect, grip, m_Theme.ButtonHover, 3.0f });
			ctx.SetCursor(Wui::WuiCursor::ResizeNWSE);
		}
		else if (rightHover)
		{
			ctx.SetCursor(Wui::WuiCursor::ResizeEW);
		}
		else if (bottomHover)
		{
			ctx.SetCursor(Wui::WuiCursor::ResizeNS);
		}

		if (ctx.IsClicked(grip))
		{
			m_BringFloatFront = window.Panel;
			m_FloatResize = window.Panel;
			m_FloatResizeAxis = 0;
			m_FloatResizeStart = ctx.Input().MousePos;
			m_FloatResizeRect = rect;
			m_FloatChangeBefore = m_Layout.Serialize();
		}
		else if (ctx.IsClicked(rightEdge))
		{
			m_BringFloatFront = window.Panel;
			m_FloatResize = window.Panel;
			m_FloatResizeAxis = 1;
			m_FloatResizeStart = ctx.Input().MousePos;
			m_FloatResizeRect = rect;
			m_FloatChangeBefore = m_Layout.Serialize();
		}
		else if (ctx.IsClicked(bottomEdge))
		{
			m_BringFloatFront = window.Panel;
			m_FloatResize = window.Panel;
			m_FloatResizeAxis = 2;
			m_FloatResizeStart = ctx.Input().MousePos;
			m_FloatResizeRect = rect;
			m_FloatChangeBefore = m_Layout.Serialize();
		}

		if (m_FloatResize == window.Panel && ctx.Input().MouseDown[0])
		{
			const glm::vec2 delta = ctx.Input().MousePos - m_FloatResizeStart;
			if (m_FloatResizeAxis == 0 || m_FloatResizeAxis == 1)
				rect.W = std::max(240.0f, m_FloatResizeRect.W + delta.x);
			if (m_FloatResizeAxis == 0 || m_FloatResizeAxis == 2)
				rect.H = std::max(160.0f, m_FloatResizeRect.H + delta.y);
		}
		if (m_FloatResize == window.Panel && ctx.Input().MouseReleased[0])
		{
			m_FloatResize.clear();
			if (!m_FloatChangeBefore.empty())
			{
				RecordDockChange(ctx, "float-resize", window.Panel, m_FloatChangeBefore);
				m_FloatChangeBefore.clear();
			}
		}
		m_LastFloatRects[window.Panel] = { 0.0f, 0.0f, rect.W, rect.H };

		if (const char* rectFile = std::getenv("WLD_FLOAT_RECT_FILE"))
		{
			char buffer[192];
			std::snprintf(buffer, sizeof(buffer), "panel=%s\nx=%.1f\ny=%.1f\nw=%.1f\nh=%.1f\n",
				window.Panel.c_str(), rect.X, rect.Y, rect.W, rect.H);
			static std::string lastWritten;
			if (lastWritten != buffer)
			{
				lastWritten = buffer;
				std::ofstream(rectFile, std::ios::trunc) << buffer;
			}
		}

		const Wui::WuiRect body { rect.X + 1.0f, rect.Y + titleH, rect.W - 2.0f, rect.H - titleH - 1.0f };
		RenderPanelContent(ctx, window.Panel, body);
		ctx.PopOverlay();

		if (closeClicked && closed)
			*closed = true;
	}


	//
void EditorShell::AddFloatWindow(const std::string& panel, const Wui::WuiRect& screenRect, const char* origin, bool startHidden, bool fresh){
		const auto visibleRect = VisibleWindowRect(screenRect);
		WLD_CORE_INFO("[float] AddFloatWindow panel={0} origin={1} rect=({2},{3},{4},{5})",
			panel, origin, screenRect.X, screenRect.Y, screenRect.W, screenRect.H);
		if (!fresh) if (FloatWindowHost* existing = FindFloatHost(panel))
		{
			existing->SetScreenPosition(visibleRect.X, visibleRect.Y);
			if (existing->IsHidden())
				existing->SetClientSize(static_cast<uint32_t>(visibleRect.W), static_cast<uint32_t>(visibleRect.H));
			existing->ActivatePanel(panel);
			existing->SetHidden(startHidden);
			WLD_CORE_INFO("[float] reused existing window for panel={0}", panel);
			return;
		}
		for (const std::unique_ptr<FloatWindowHost>& host : m_FloatHosts)
		{
			if (!host->IsHidden() || !host->Panels().empty() || !host->NativeWindow())
				continue;
			host->SetScreenPosition(visibleRect.X, visibleRect.Y);
			host->SetClientSize(static_cast<uint32_t>(visibleRect.W), static_cast<uint32_t>(visibleRect.H));
			host->AddPanel(panel, true);
			host->SetHidden(startHidden);
			SetupWorkspaceHost(*host);
			WLD_CORE_INFO("[float] reused hidden window for panel={0}", panel);
			return;
		}
		FloatWindowHost::Callbacks callbacks;
		callbacks.Theme = m_Theme;
		callbacks.Title = [this](const std::string& id) { return std::string(PanelTitle(id)); };
		callbacks.Content = [this](Wui::WuiContext& ctx, const Wui::WuiRect& rect, const std::string& id)
		{
			m_DockHits.push_back({ ctx.WindowKey(), id, rect });
			RenderPanelContent(ctx, id, rect);
		};
		callbacks.SplitContent = [this](Wui::WuiContext& ctx, const Wui::WuiRect& rect, Wui::DockLayout& layout) {
			RenderNode(ctx, layout.Root, rect);
		};
		callbacks.Overlay = [this](Wui::WuiContext& ctx) { DrawWorkspaceOverlay(ctx); };
		callbacks.Strip = [this](Wui::WuiContext& ctx, const auto& rect, const auto& tabs) {
			RegisterWorkspaceStrip(ctx, rect, tabs);
		};
		callbacks.DragCaption = [this](Wui::WuiContext& ctx, const glm::vec2& press) {
			DragWorkspaceCaption(ctx, press);
		};
		callbacks.TabDragStart = [this](Wui::WuiContext& ctx, const std::string& panel, const glm::vec2& press) {
			BeginWorkspaceDrag(ctx, panel, false, press);
		};
		callbacks.CanDuplicate = [this](const std::string& id) { return CanDuplicateWorkspacePage(id); };
		callbacks.SelectionChanged = [this] { m_WorkspaceActions.push_back([this] { SaveLayout(); }); };
		callbacks.TabRect = [this](const auto& key, const auto& id, const auto& rect) {
			m_DockHits.push_back({key, id, rect});
		};
		callbacks.TabMenu = [this](Wui::WuiContext& ctx, const std::string& id, bool keyboard) {
			OpenWorkspaceMenu(ctx, id, keyboard);
		};
		callbacks.SuppressKeyboard = [this](const std::string& key) { return m_Editor.GameOwnsWorkspaceKeyboard(key); };
		callbacks.BlockInput = [this] { return WorkspaceModalOpen(); };
		callbacks.CanAttach = [this](const std::string& id) { return IsIndependentPanel(id); };
		try
		{
			m_FloatHosts.push_back(std::make_unique<FloatWindowHost>(panel, PanelTitle(panel), visibleRect, std::move(callbacks)));
			if (!m_FloatHosts.back()->NativeWindow()) { m_FloatHosts.pop_back(); return; }
			if (startHidden) m_FloatHosts.back()->SetHidden(true);
			SetupWorkspaceHost(*m_FloatHosts.back());
		}
		catch (const std::exception& error)
		{
			WLD_CORE_ERROR("[float] create failed for '{0}': {1}", panel, error.what());
			if (!fresh) m_Layout.CloseFloating(panel);
		}
	}


void EditorShell::RestoreIndependentWindows(const std::vector<PendingFloatRestore>& items, bool forceTabs){
		uint32_t restored = 0;
		uint32_t asTabs = 0;
		for (const PendingFloatRestore& item : items)
		{
			std::vector<std::string> available;
			for (const auto& panel : item.Panels)
			{
				if (!EnsurePanelInstance(panel))
				{
					m_Layout.CloseFloating(panel);
					WLD_CORE_WARN("[float] unavailable panel skipped: {0}", panel);
					continue;
				}
				if (m_Layout.Contains(panel) || std::find(m_AttachedPanels.begin(), m_AttachedPanels.end(), panel) != m_AttachedPanels.end() ||
					FindFloatHost(panel)) continue;
				available.push_back(panel);
			}
			if (available.empty()) continue;
			const bool attach = forceTabs || item.Attached;
			const auto rect = VisibleWindowRect(item.Rect);
			for (const auto& panel : available)
			{
				if (const auto* entry = m_Layout.FindFloat(panel))
					m_LastFloatRects[panel] = VisibleWindowRect(entry->Rect);
				else
				{
					m_Layout.Floating.push_back({ panel, rect, attach });
					m_LastFloatRects[panel] = rect;
				}
			}
			if (attach)
			{
				if (forceTabs && !item.Attached)
				{
					// A browser may target another window. Redirect only disappearing
					// document groups from this restore, never a surviving group.
					const auto redirect = [&](const std::string& group) {
						if (group.empty() || !FindGroupTarget(group).empty()) return;
						for (auto& [browser, target] : m_BrowserTargets)
							if (target == group) target = "top:main";
					};
					if (!item.Key.empty()) redirect("top:" + item.Key);
					const auto visit = [&](const auto& self, const Wui::DockNode& group) -> void {
						if (group.IsTabs() && std::any_of(group.Panels.begin(), group.Panels.end(),
							[&](const auto& id) { return IsIndependentPanel(id) &&
								std::find(available.begin(), available.end(), id) != available.end(); }))
							redirect(group.GroupId);
						for (const auto& child : group.Children) self(self, child);
					};
					visit(visit, item.Layout.Root);
				}
				for (const auto& id : available)
				{
					if (IsIndependentPanel(id))
					{
						m_AttachedPanels.push_back(id);
						if (auto* entry = m_Layout.FindFloat(id))
						{
							entry->Attached = true;
							entry->Group = "main";
							entry->GroupActive = id == item.Active;
						}
					}
					else
					{
						m_Layout.CloseFloating(id);
						if (m_Layout.FirstPanel().empty()) m_Layout.Root.Panels.push_back(id);
						else if (!m_Layout.Contains(id)) m_Layout.AddTab(id, m_Layout.FirstPanel(), Wui::DropZone::Center);
					}
				}
				if (std::find(m_AttachedPanels.begin(), m_AttachedPanels.end(), item.Active) != m_AttachedPanels.end())
					m_ActiveWindowTag = item.Active;
				else if (forceTabs && m_ActiveWindowTag.empty() && !m_AttachedPanels.empty())
					m_ActiveWindowTag = m_AttachedPanels.front();
				++asTabs;
			}
			else
			{
				AddFloatWindow(available.front(), rect, "restore", true);
				auto* host = FindFloatHost(available.front());
				if (!host)
				{
					for (const auto& panel : available) m_Layout.CloseFloating(panel);
					continue;
				}
				for (size_t i = 1; i < available.size(); ++i) host->AddPanel(available[i], false);
				if (!item.Key.empty() && !WorkspaceHost(item.Key)) host->SetKey(item.Key);
				if (!item.Layout.FirstPanel().empty() || !item.Layout.Floating.empty())
				{
					auto tree = item.Layout;
					const auto missing = [&](const auto& page) {
						return std::find(available.begin(), available.end(), page) == available.end();
					};
					std::vector<std::string> rootPages;
					tree.AllPanels(&rootPages);
					for (const auto& page : rootPages)
						if (missing(page)) tree.RemoveTab(page);
					auto& pages = tree.Floating;
					pages.erase(std::remove_if(pages.begin(), pages.end(),
						[&](const auto& page) { return missing(page.Panel); }), pages.end());
					host->SetLayout(std::move(tree));
				}
				if (!item.Active.empty()) host->ActivatePanel(item.Active);
				host->ShowWithoutActivation();
			}
			++restored;
		}
		for (const auto& id : m_AttachedPanels)
			if (auto* page = m_Layout.FindFloat(id)) page->GroupActive = id == m_ActiveWindowTag;
		SaveLayout();
		if (restored > 0)
		{
			std::string text = Wui::Tr("notice.restore", "Restored last session's windows") + ": "
				+ std::to_string(restored);
			if (asTabs == restored)
				text += "  ·  " + Wui::Tr("notice.restore.tabs", "they are in the top bar");
			PushNotice(text);
		}
	}


void EditorShell::PushNotice(const std::string& text){
		m_Notice.Text = text;
		m_Notice.Active = true;
		m_Notice.Timing = TimedNotice {};
		m_Notice.Timing.ShownAt = ShellNowSeconds();
		WLD_CORE_INFO("[notice] {0}", text);
	}


bool EditorShell::TimedNotice::Update(double now, bool hovered, double staySeconds, double graceSeconds, double fadeSeconds){
		if (hovered)
		{
			ShownAt = now;
			LeaveAt = 0.0;
		}
		else if (Hovered)
		{
			LeaveAt = now;
		}
		Hovered = hovered;
		if (hovered)
		{
			Alpha = 1.0f;
			return true;
		}
		const bool leaving = LeaveAt > 0.0;
		const double elapsed = now - (leaving ? LeaveAt : ShownAt);
		const double limit = leaving ? graceSeconds : staySeconds;
		if (elapsed >= limit + fadeSeconds)
			return false;
		Alpha = elapsed <= limit ? 1.0f
			: 1.0f - static_cast<float>((elapsed - limit) / fadeSeconds);
		Alpha = std::clamp(Alpha, 0.0f, 1.0f);
		return true;
	}

}
