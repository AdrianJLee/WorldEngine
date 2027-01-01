#include "EditorShell_Internal.h"
#include "WorkspaceStore.h"
#include "WUI/Common/EditorDocumentSession.h"
#include "WUI/Panels/WorkspaceLogPanel.h"

#include <cstdlib>

namespace World
{
	namespace
	{
		bool IsTool(const std::string& id)
		{
			const auto base = id.substr(0, id.find('#'));
			return base == "view" || base == "properties" || base == "content_browser" ||
				base == "hierarchy" || base == "workspace_log";
		}

		template<class Node, class Visitor> void VisitGroups(Node& node, const Visitor& visit)
		{
			if (node.IsTabs()) visit(node);
			else for (auto& child : node.Children) VisitGroups(child, visit);
		}

		std::string ActiveIn(const Wui::DockNode& node)
		{
			return node.Active < node.Panels.size() ? node.Panels[node.Active] : std::string{};
		}

		class ToolInstance final : public EditorPanel
		{
		public:
			ToolInstance(std::string id, std::unique_ptr<EditorPanel> panel)
				: m_Id(std::move(id)), m_Panel(std::move(panel)) {}
			const char* Id() const override { return m_Id.c_str(); }
			const char* Title() const override { return m_Panel->Title(); }
			void OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host) override
			{ m_Panel->OnRender(ctx, rect, host); }
			bool OnShortcut(uint32_t key, bool ctrl, bool shift, bool alt) override
			{ return m_Panel->OnShortcut(key, ctrl, shift, alt); }
		private:
			std::string m_Id;
			std::unique_ptr<EditorPanel> m_Panel;
		};
	}

	FloatWindowHost* EditorShell::WorkspaceHost(const std::string& key) const
	{
		for (const auto& host : m_FloatHosts)
			if (host && !host->IsHidden() && !host->Empty() && host->Key() == key) return host.get();
		return nullptr;
	}

	Window* EditorShell::WorkspaceNativeWindow(const std::string& key) const
	{
		if (!Application::HasInstance()) return nullptr;
		if (key == "main") return Application::Get().IsMainWindowDormant() ? nullptr : &Application::Get().GetWindow();
		if (auto* host = WorkspaceHost(key)) return host->NativeWindow();
		return nullptr;
	}

	bool EditorShell::PeekWorkspaceInput(const std::string& key, Wui::WuiInputState& out, glm::vec2 size, bool focused)
	{
		auto* host = WorkspaceHost(key);
		if (!host || !host->NativeWindow() || !host->NativeWindow()->CanPresent()) return false;
		host->PeekWindowInput(out, size, focused);
		return true;
	}

	bool EditorShell::MatchesWindowGeneration(const std::string& key, const std::string& generation) const
	{
		if (generation.empty()) return true;
		if (key == "main") return generation == "1" && WorkspaceNativeWindow(key);
		auto* host = WorkspaceHost(key);
		return host && std::to_string(host->Generation()) == generation;
	}

	void EditorShell::ReleaseWorkspacePresentation()
	{
		for (auto& host : m_FloatHosts) if (host) host->ReleasePresentation();
	}

	void EditorShell::UpdateWorkspaceActivity()
	{
		bool active = false;
		for (const auto& host : m_FloatHosts)
			if (host && !host->Empty() && !host->IsHidden() && host->NativeWindow() && host->NativeWindow()->CanPresent())
			{ active = true; break; }
		Application::Get().SetAuxiliaryWindowsActive(active || !m_WorkspaceActions.empty());
	}

	std::string EditorShell::WorkspaceOf(const std::string& panel) const
	{
		if (panel.empty()) return {};
		if (const auto* host = FindFloatHost(panel); host && !host->IsHidden()) return host->Key();
		if (WorkspaceNativeWindow("main") && (m_Layout.Contains(panel) || std::find(m_AttachedPanels.begin(), m_AttachedPanels.end(), panel) != m_AttachedPanels.end()))
			return "main";
		return {};
	}

	std::string EditorShell::DocumentOf(const std::string& panel) const
	{
		auto found = m_ViewSources.find(panel);
		return found == m_ViewSources.end() ? panel : found->second;
	}

	std::string EditorShell::NextWorkspaceId(const std::string& prefix)
	{
		for (;;)
		{
			const auto key = prefix + "#" + std::to_string(m_NextWorkspaceId++);
			if (!m_PanelRegistry.count(key) && !WorkspaceHost(key) &&
				std::none_of(m_PendingFloatRestore.begin(), m_PendingFloatRestore.end(),
					[&](const auto& item) { return item.Key == key; })) return key;
		}
	}

	void EditorShell::SetupWorkspaceHost(FloatWindowHost& host)
	{
		auto key = host.Key();
		for (const auto& item : m_PendingFloatRestore)
			if (item.Key == key) { host.SetKey(NextWorkspaceId("float:window")); break; }
		for (const auto& other : m_FloatHosts)
			if (other.get() != &host && other->Key() == key)
			{ host.SetKey(NextWorkspaceId("float:window")); break; }
		UpdateWorkspaceActivity();
	}

	bool EditorShell::EnsureWorkspaceTool(const std::string& id)
	{
		if (!IsTool(id)) return false;
		if (m_PanelRegistry.count(id)) return true;
		auto base = id.substr(0, id.find('#'));
		if (id != "workspace_log" && (base.size() + 1 >= id.size() ||
			id.find_first_not_of("0123456789", base.size() + 1) != std::string::npos)) return false;
		std::unique_ptr<EditorPanel> tool;
		if (base == "view") tool = std::make_unique<ViewportPanel>(*this, id);
		else if (base == "content_browser") tool = std::make_unique<ContentBrowserPanel>(*this, id);
		else
		{
			if (base == "hierarchy") tool = std::make_unique<HierarchyPanel>();
			if (base == "properties") tool = std::make_unique<PropertiesPanel>(*this, &m_Editor.NetworkPlay());
			if (base == "workspace_log") tool = std::make_unique<WorkspaceLogPanel>();
			if (!tool) return false;
			tool = std::make_unique<ToolInstance>(id, std::move(tool));
		}
		m_PanelRegistry.emplace(id, std::move(tool));
		return true;
	}

	void EditorShell::EnsureWorkspaceGroups()
	{
		std::set<std::string> seen;
		auto identify = [&](Wui::DockNode& group) {
			while (group.GroupId.empty() || !seen.insert(group.GroupId).second)
				group.GroupId = NextWorkspaceId("group");
		};
		VisitGroups(m_Layout.Root, identify);
		for (auto& host : m_FloatHosts)
			if (!host->IsHidden()) VisitGroups(host->Layout().Root, identify);
		for (auto& item : m_PendingFloatRestore)
			if (!item.Attached) VisitGroups(item.Layout.Root, identify);
	}

	std::string EditorShell::FindGroupTarget(const std::string& group) const
	{
		if (group.empty()) return {};
		if (group.rfind("top:", 0) == 0) return WorkspaceNativeWindow(group.substr(4)) ? group : std::string{};
		std::string panel;
		auto match = [&](const Wui::DockNode& node) { if (node.GroupId == group) panel = ActiveIn(node); };
		VisitGroups(m_Layout.Root, match);
		for (auto& host : m_FloatHosts)
			if (!host->IsHidden()) VisitGroups(host->Layout().Root, match);
		return panel;
	}

	bool EditorShell::ActivateWorkspacePanel(const std::string& id)
	{
		const auto key = WorkspaceOf(id);
		if (key.empty()) return false;
		if (auto* host = WorkspaceHost(key)) host->ActivatePanel(id);
		else if (m_Layout.Activate(id)) { m_ActiveWindowTag.clear(); m_LastEditingPanel = id; }
		else m_ActiveWindowTag = id;
		m_ViewUsage[id] = ++m_UseSerial;
		if (auto* window = WorkspaceNativeWindow(key); window && !window->IsFocused()) window->Focus();
		return true;
	}

	bool EditorShell::RouteWorkspaceOpen(const std::string& panel)
	{
		if (m_RestoringSession) return false;
		auto source = m_DrawingPanel.empty() ? m_AssetOrigin : m_DrawingPanel;
		auto key = WorkspaceOf(source);
		const auto choice = m_BrowserTargets.find(source);
		std::string target = choice == m_BrowserTargets.end() ? "" : FindGroupTarget(choice->second);
		if (choice != m_BrowserTargets.end() && target.empty())
		{
			bool deferred = false;
			for (const auto& item : m_PendingFloatRestore)
				{
					deferred |= !item.Key.empty() && choice->second == "top:" + item.Key;
					VisitGroups(item.Layout.Root, [&](const auto& group) { deferred |= group.GroupId == choice->second; });
				}
			if (deferred)
				PushNotice(Wui::Tr("workspace.target.deferred", "The target group is waiting for restore. Opening here this time."));
			else
			{
				m_BrowserTargets.erase(choice);
				PushNotice(Wui::Tr("workspace.target.gone", "The target group closed. Opening here."));
			}
		}
		std::string best;
		uint64_t last = 0;
		auto consider = [&](const std::string& id) {
			if (WorkspaceOf(id).empty()) return;
			const auto use = m_ViewUsage[id];
			if (best.empty() || use > last) { best = id; last = use; }
		};
		const auto doc = DocumentOf(panel);
		consider(doc);
		for (const auto& [id, original] : m_ViewSources) if (original == doc) consider(id);
		if (!target.empty())
		{
			auto prefer = [&](const Wui::DockNode& group) {
				if (group.GroupId == choice->second)
					for (const auto& id : group.Panels) if (DocumentOf(id) == doc) best = id;
			};
			if (target == "top:main")
			{
				for (const auto& id : m_AttachedPanels) if (DocumentOf(id) == doc) best = id;
			}
			else if (target.rfind("top:", 0) == 0)
			{
				if (auto* host = WorkspaceHost(target.substr(4)))
					for (const auto& page : host->Layout().Floating) if (DocumentOf(page.Panel) == doc) best = page.Panel;
			}
			else
			{
				VisitGroups(m_Layout.Root, prefer);
				for (auto& host : m_FloatHosts) if (!host->IsHidden()) VisitGroups(host->Layout().Root, prefer);
			}
		}
		if (!best.empty()) return ActivateWorkspacePanel(best);
		if (target.empty() && !key.empty() && key != "main")
		{
			const auto* owner = WorkspaceHost(key);
			target = owner && owner->Layout().IsFloating(source) ? "top:" + key : source;
		}
		if (target.empty() && Application::Get().IsMainWindowDormant())
			for (const auto& host : m_FloatHosts)
				if (!host->IsHidden() && !host->Empty() && (target.empty() || host->IsFocused())) target = host->ActivePanel();
		if (target.empty()) return false;
		// A panel may open an asset while its dock tree is being walked.
		// Resolve the group again after all surfaces have finished rendering.
		m_WorkspaceActions.push_back([this, panel, source, target] {
			if (!FindEditorPanel(panel) || ActivateWorkspacePanel(panel)) return;
			const bool available = target.rfind("top:", 0) == 0 ? !FindGroupTarget(target).empty() : !WorkspaceOf(target).empty();
			auto dest = available ? target : source;
			if (!MoveWorkspacePage(panel, dest, Wui::DropZone::Center))
				MoveWorkspacePage(panel, {}, Wui::DropZone::Center);
		});
		return true;
	}

	void EditorShell::RemoveWorkspacePage(const std::string& id)
	{
		if (auto* host = FindFloatHost(id))
		{
			if (m_Ctx) MovePanelState(id, *m_Ctx);
			host->RemovePanel(id);
			if (host->Empty()) host->SetHidden(true);
		}
		m_AttachedPanels.erase(std::remove(m_AttachedPanels.begin(), m_AttachedPanels.end(), id), m_AttachedPanels.end());
		if (m_ActiveWindowTag == id) m_ActiveWindowTag.clear();
		if (m_Layout.Contains(id)) m_Layout.RemoveTab(id);
		m_Layout.CloseFloating(id);
		if (m_LastEditingPanel == id) m_LastEditingPanel.clear();
	}

	bool EditorShell::MoveWorkspacePage(const std::string& panel, const std::string& destination,
		Wui::DropZone zone, const Wui::WuiRect* position)
	{
		WorkspaceLanding drop;
		drop.Zone = zone;
		if (destination.empty())
		{
			drop.Type = WorkspaceLanding::Kind::Desktop;
			if (position) drop.Bounds = *position;
		}
		else if (destination.rfind("top:", 0) == 0)
			return PlaceWorkspaceTab(panel, destination.substr(4), {}, false, false);
		else
		{
			drop.Type = WorkspaceLanding::Kind::Group;
			drop.Window = destination == "main" ? "main" : WorkspaceOf(destination);
			if (destination != "main") drop.Anchor = destination;
		}
		return TransferWorkspace(panel, drop, false);
	}

	bool EditorShell::MergeWorkspace(const std::string& source, const std::string& target)
	{
		WorkspaceLanding drop;
		drop.Type = WorkspaceLanding::Kind::Preserve;
		drop.Window = target;
		return TransferWorkspace(source, drop, true);
	}

	std::vector<std::string> EditorShell::LastDocumentViews(const std::vector<std::string>& closing) const
	{
		std::set<std::string> result;
		const auto survives = [&](const std::string& id) {
			return !WorkspaceOf(id).empty() && std::find(closing.begin(), closing.end(), id) == closing.end();
		};
		for (const auto& id : closing)
		{
			const auto doc = DocumentOf(id);
			if (survives(doc)) continue;
			if (std::none_of(m_ViewSources.begin(), m_ViewSources.end(), [&](const auto& entry) {
				return entry.second == doc && survives(entry.first);
			})) result.insert(doc);
		}
		return {result.begin(), result.end()};
	}

	bool EditorShell::CloseInitialWorkspace()
	{
		if (m_LauncherMode || !Application::HasInstance()) return false;
		if (Application::Get().IsMainWindowDormant()) return true;
		if (!IndependentWindowCount()) return false;
		Application::Get().GetWindow().SetShouldClose(false);
		m_WorkspaceActions.insert(m_WorkspaceActions.begin(), [this] { RequestWorkspaceClose("main"); });
		return true;
	}

	void EditorShell::RequestWorkspaceClose(std::string key, std::string single)
	{
		if (key.empty() || !WorkspaceNativeWindow(key) || (!single.empty() && WorkspaceOf(single) != key)) return;
		if (WorkspaceModalOpen() || !m_PanelModalOwner.empty()) return;
		std::vector<std::string> ids;
		auto* window = WorkspaceHost(key);
		if (window) ids = window->Panels();
		else
		{
			m_Layout.AllPanels(&ids);
			ids.insert(ids.end(), m_AttachedPanels.begin(), m_AttachedPanels.end());
		}
		const bool whole = single.empty() || ids.size() == 1;
		const auto windows = IndependentWindowCount() + (WorkspaceNativeWindow("main") ? 1u : 0u);
		m_ModalWindow = key;
		if (whole && windows == 1)
		{
			m_Editor.CloseAction();
			return;
		}
		if (!whole) ids = { single };
		const bool closingPlayer = std::any_of(ids.begin(), ids.end(), [this](const auto& id) {
			return m_Editor.IsWorkspaceGameView(id);
		});
		size_t unfinished = 0;
		auto& ctx = window ? window->Context() : *m_Ctx;
		for (const auto& id : ids)
			if (auto* view = FindEditorPanel(id))
			{
				if (const auto it = m_PanelScopes.find(view); it != m_PanelScopes.end())
					unfinished += ctx.PendingScopeDrafts(it->second);
				unfinished += PendingEditorViewFields(*view);
			}
		const bool approved = std::exchange(m_CloseApproved, false);
		if (!approved && (closingPlayer || unfinished))
		{
			m_CloseWindow = key;
			m_ClosePage = single;
			m_CloseError = closingPlayer && unfinished ? Wui::Tr("workspace.close.both", "Stop Play and discard unfinished input?")
				: closingPlayer ? Wui::Tr("workspace.close.play", "Closing this viewport will stop Play. Continue?")
				: Wui::Tr("workspace.close.input", "Discard unfinished fields in the closing views?");
			return;
		}
		// Saving is allowed to fail or be cancelled without detaching any page.
		const auto generation = window ? window->Generation() : 0;
		auto resume = [this, key, single, generation, approved] {
			m_WorkspaceActions.push_back([this, key, single, generation, approved] {
				if (generation && (!WorkspaceHost(key) || WorkspaceHost(key)->Generation() != generation)) return;
				m_CloseApproved = approved;
				RequestWorkspaceClose(key, single);
				m_CloseApproved = false;
			});
		};
		if (!ids.empty() && InterceptDrafts(ids, resume)) return;
		auto uiSession = [&](const std::string& id) -> UiDocumentSession::Ptr {
			auto* view = FindEditorPanel(id);
			if (!view) return {};
			const auto path = EditorDocumentAssetPath(*view);
			if (path.empty()) return {};
			auto file = std::filesystem::u8path(path);
			if (!UiDocumentSession::IsLayout(file) && !UiDocumentSession::IsLuau(file)) return {};
			return UiDocumentSession::Find(file.is_absolute() ? file : Paths::AssetRoot() / file);
		};
		const auto lastDocuments = LastDocumentViews(ids);
		for (const auto& doc : lastDocuments)
		{
			if (auto session = uiSession(doc))
			{
				bool survives = false;
				for (const auto& [page, instance] : m_PanelRegistry)
					if (instance && !WorkspaceOf(page).empty() && std::find(ids.begin(), ids.end(), page) == ids.end()
						&& uiSession(page) == session) { survives = true; break; }
				if (!survives && m_Editor.ConfirmUiDocumentClose(session, resume)) return;
			}
			if (InterceptClothClose(doc, false, resume) || InterceptPrefabUnsaved(doc, PrefabPendingAction::Close)) return;
		}
		if (closingPlayer) m_Editor.StopWorkspacePlay();
		m_DragSplitNode = nullptr;
		for (const auto& id : ids)
		{
			auto* view = FindEditorPanel(id);
			if (view)
			{
				if (approved) DiscardEditorViewFields(*view);
				ForgetPanelState(view);
			}
			if (id == "view" || id.rfind("view#", 0) == 0) m_Editor.ForgetWorkspaceViewport(id);
			RemoveWorkspacePage(id);
			m_ViewUsage.erase(id);
			m_BrowserTargets.erase(id);
			if (m_ViewSources.erase(id) || (IsTool(id) && id.find('#') != std::string::npos))
				m_PanelRegistry.erase(id);
		}
		for (const auto& doc : lastDocuments)
		{
			if (doc.rfind("assetpage:", 0) != 0) continue;
			if (auto* owner = FindEditorPanel(doc)) ForgetPanelState(owner);
			m_PanelRegistry.erase(doc);
			m_Panels.erase(std::remove(m_Panels.begin(), m_Panels.end(), doc), m_Panels.end());
		}
		if (whole && !window)
		{
			Application::Get().SetMainWindowDormant(true);
			Application::Get().GetWindow().SetVisible(false);
		}
		if (whole)
		{
			if (auto* main = WorkspaceNativeWindow("main")) main->Focus();
			else for (auto& host : m_FloatHosts)
				if (!host->IsHidden() && !host->Empty()) { host->Focus(); break; }
		}
		m_ModalWindow.clear();
		UpdateWorkspaceActivity();
		SaveLayout();
	}

	bool EditorShell::WorkspaceModalOpen() const
	{
		return !m_CloseWindow.empty() || DraftModalOpen() || m_Editor.ExternalConflictOpen() ||
			m_WorkspaceDialog != WorkspaceDialog::None || !m_ThemePendingClose.empty() || m_ImportModalOpen ||
			m_Editor.ShowUnsavedModal() || m_Editor.ShowErrorModal() || m_Editor.ShowCookingProgress() ||
			m_Editor.IsLoadingScene() || m_PrefabPendingAction != PrefabPendingAction::None || m_BuildEntryOpen ||
			m_NewCppScriptOpen || m_NewLuaSystemOpen || m_NewProjectOpen || m_NewPluginOpen ||
			m_Editor.ShowProjectLauncher() || m_AssetPickerModal.IsOpen();
	}

	bool EditorShell::WorkspaceInputBlocked() const
	{
		if (WorkspaceModalOpen() || m_OpenMenu || !m_PanelModalOwner.empty() || !m_DragView.empty()) return true;
		if (m_Ctx && m_Ctx->Modal()) return true;
		for (const auto& host : m_FloatHosts)
			if (!host->IsHidden() && host->Context().Modal()) return true;
		return false;
	}

	std::string EditorShell::DialogWindow() const
	{
		if (auto* window = WorkspaceNativeWindow(m_ModalWindow); window && window->CanPresent()) return m_ModalWindow;
		for (const auto& host : m_FloatHosts)
			if (!host->IsHidden() && host->IsFocused() && host->NativeWindow()->CanPresent()) return host->Key();
		if (auto* main = WorkspaceNativeWindow("main"); main && main->CanPresent()) return "main";
		for (const auto& host : m_FloatHosts)
			if (!host->IsHidden() && !host->Empty() && host->NativeWindow()->CanPresent()) return host->Key();
		return {};
	}

	void EditorShell::RunWorkspaceActions()
	{
		// Every visible browser has now seen the drop. A release over a
		// viewport, a blocked group or an inactive tab must not be replayed
		// after an activation, a move or a native window reuse.
		Application::Get().GetWindow().ConsumeDroppedFiles();
		for (const auto& host : m_FloatHosts)
			if (host && host->NativeWindow()) host->NativeWindow()->ConsumeDroppedFiles();
		auto actions = std::move(m_WorkspaceActions);
		m_WorkspaceActions.clear();
		for (auto& action : actions) action();
		if (!WorkspaceModalOpen()) m_ModalWindow.clear();
		UpdateWorkspaceActivity();
	}

	bool EditorShell::WorkspaceCommand(const std::string& op, const std::string& panel,
		const std::string& destination, std::string* result)
	{
		if (WorkspaceModalOpen() || !m_PanelModalOwner.empty() || m_LauncherMode) return false;
		if (op == "restore") { RestoreDisplayPositions(); return true; }
		if (op == "exit") { m_Editor.CloseAction(); return true; }
		if (op == "merge") return MergeWorkspace(panel, destination);
		if (op == "merge-top")
		{
			WorkspaceLanding drop;
			drop.Type = WorkspaceLanding::Kind::Strip;
			drop.Window = destination;
			return TransferWorkspace(panel, drop, true);
		}
		if (op == "copy-top" || (op == "top" && WorkspaceNativeWindow(destination)))
			return !WorkspaceOf(panel).empty() && PlaceWorkspaceTab(panel, destination, {}, false, op == "copy-top", result);
		if (op == "close-window")
		{
			if (!WorkspaceNativeWindow(panel)) return false;
			RequestWorkspaceClose(panel);
			return true;
		}
		if (op == "new-window")
		{
			auto id = NextWorkspaceId("view");
			if (!EnsureWorkspaceTool(id)) return false;
			if (MoveWorkspacePage(id, {}, Wui::DropZone::Center))
			{ if (result) *result = id; return true; }
			m_PanelRegistry.erase(id);
			return false;
		}
		if (op == "tool" && IsTool(panel))
		{
			auto id = NextWorkspaceId(panel.substr(0, panel.find('#')));
			if (!EnsureWorkspaceTool(id)) return false;
			if (MoveWorkspacePage(id, destination, Wui::DropZone::Center))
			{ if (result) *result = id; return true; }
			m_PanelRegistry.erase(id);
			return false;
		}
		if (WorkspaceOf(panel).empty()) return false;
		if (op == "close") { RequestWorkspaceClose(WorkspaceOf(panel), panel); return true; }
		if (op == "target" && panel.rfind("content_browser", 0) == 0)
		{
			if (!destination.empty() && FindGroupTarget(destination).empty()) return false;
			if (destination.empty()) m_BrowserTargets.erase(panel);
			else m_BrowserTargets[panel] = destination;
			SaveLayout();
			return true;
		}
		if (op == "detach" || op == "move" || op == "left" || op == "right" || op == "top" || op == "bottom")
		{
			const auto zone = op == "left" ? Wui::DropZone::Left : op == "right" ? Wui::DropZone::Right :
				op == "top" ? Wui::DropZone::Top : op == "bottom" ? Wui::DropZone::Bottom : Wui::DropZone::Center;
			return MoveWorkspacePage(panel, op == "detach" ? "" : destination, zone);
		}
		if (op != "new-view" && op != "view-right" && op != "view-left" &&
			op != "view-top" && op != "view-bottom" && op != "view-window") return false;
		WorkspaceLanding drop;
		drop.Type = op == "view-window" ? WorkspaceLanding::Kind::Desktop : WorkspaceLanding::Kind::Group;
		drop.Anchor = destination.empty() ? panel : destination;
		drop.Window = WorkspaceOf(drop.Anchor);
		drop.Zone = op == "view-right" ? Wui::DropZone::Right : op == "view-left" ? Wui::DropZone::Left :
			op == "view-top" ? Wui::DropZone::Top : op == "view-bottom" ? Wui::DropZone::Bottom : Wui::DropZone::Center;
		return TransferWorkspace(panel, drop, false, true, result);
	}

	void EditorShell::DrawWorkspaceOverlay(Wui::WuiContext& ctx)
	{
		const auto key = ctx.WindowKey();
		UpdateWorkspaceDrag(ctx);
		DrawWorkspaceDrag(ctx);
		if (WorkspaceModalOpen() && m_ModalWindow.empty()) m_ModalWindow = DialogWindow();
		if (key == DialogWindow())
		{
			// A dormant initial HWND has no status bar to report failed
			// transfers or unsaved layouts. Use the active workspace instead.
			auto* main = WorkspaceNativeWindow("main");
			if (key != "main" && m_Notice.Active && (!main || !main->CanPresent() || main->IsMinimized()))
			{
				const auto size = ctx.ViewportSize();
				ctx.PushOverlay();
				DrawStatusNotice(ctx, {0, std::max(0.f, size.y - 28.f), size.x, 24.f});
				ctx.PopOverlay();
			}
			if (!m_CloseWindow.empty())
			{
				const auto id = Wui::HashId("workspace.close.confirm");
				ctx.SetModal(id);
				Wui::WuiRect box;
				bool cancel = false;
				if (Wui::BeginModalFrame(ctx, {id, Wui::Tr("workspace.confirm", "Close views"), {416, 156}}, &box, &cancel, m_Theme))
				{
					Wui::LiteralLabel(ctx, {box.X + 16, box.Y + 48, box.W - 32, 28}, m_CloseError, m_Theme.Text, m_Theme.FontSizeBody);
					auto action = Wui::ModalFooter(ctx, box, Wui::Tr("workspace.continue", "Continue"),
						Wui::Tr("workspace.cancel", "Cancel"), Wui::HashId("workspace.accept"), Wui::HashId("workspace.cancel"), true, m_Theme);
					Wui::EndModalFrame(ctx);
					if (action != Wui::ModalResult::None || cancel)
					{
						if (!cancel && action == Wui::ModalResult::Confirm)
							m_WorkspaceActions.push_back([this, window = m_CloseWindow, page = m_ClosePage] {
								m_CloseApproved = true;
								RequestWorkspaceClose(window, page);
								m_CloseApproved = false;
							});
						m_CloseWindow.clear();
						m_ClosePage.clear();
						ctx.ClearModal();
					}
				}
			}
			else if (WorkspaceModalOpen() || ctx.Modal() || key == "main") DrawModals(ctx);
		}
		if (WorkspaceModalOpen()) return;
		if (auto* window = WorkspaceHost(key); window && window->IsFocused() && !IsReadOnlyMode() && !ctx.IsTextInputActive() &&
			!Wui::WuiTextFocus::Get().BlocksShortcuts() && !ctx.Modal() && !ctx.HasOpenPopup() && ctx.Input().Ctrl)
		{
			for (auto code : { KeyCodes::Z, KeyCodes::Y, KeyCodes::S })
			{
				if (!ctx.WasKeyPressed(code)) continue;
				const auto active = window->ActivePanel();
				if (auto* panel = FindEditorPanel(active); panel && panel->OnShortcut(code, true, ctx.Input().Shift, false)) continue;
				const bool redo = code == KeyCodes::Y || ctx.Input().Shift;
				if (UsesSceneHistory(active))
				{
					auto& history = m_Editor.GetCommandHistory();
					if (code == KeyCodes::S) SaveOpenScene();
					else if (redo ? history.Redo() : history.Undo()) m_Editor.MarkDocumentDirty();
				}
				else if (auto* panel = FindEditorPanel(active); panel && code != KeyCodes::S && panel->CanDocumentHistory(redo))
					panel->HandleDocumentHistory(redo);
			}
		}
		DrawWorkspaceMenu(ctx);
	}
}
