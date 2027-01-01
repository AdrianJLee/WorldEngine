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
		if (m_Layout.Contains(panel) || std::find(m_AttachedPanels.begin(), m_AttachedPanels.end(), panel) != m_AttachedPanels.end())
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
				VisitGroups(item.Layout.Root, [&](const auto& group) { deferred |= group.GroupId == choice->second; });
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
			VisitGroups(m_Layout.Root, prefer);
			for (auto& host : m_FloatHosts) if (!host->IsHidden()) VisitGroups(host->Layout().Root, prefer);
		}
		if (!best.empty()) return ActivateWorkspacePanel(best);
		if (target.empty() && !key.empty() && key != "main") target = source;
		if (target.empty() && Application::Get().IsMainWindowDormant())
			for (const auto& host : m_FloatHosts)
				if (!host->IsHidden() && !host->Empty() && (target.empty() || host->IsFocused())) target = host->ActivePanel();
		if (target.empty()) return false;
		// A panel may open an asset while its dock tree is being walked.
		// Resolve the group again after all surfaces have finished rendering.
		m_WorkspaceActions.push_back([this, panel, source, target] {
			if (!FindEditorPanel(panel) || ActivateWorkspacePanel(panel)) return;
			auto dest = WorkspaceOf(target).empty() ? source : target;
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
		if (panel.empty() || panel == destination || !FindEditorPanel(panel)) return false;
		const auto source = WorkspaceOf(panel);
		auto dest = WorkspaceOf(destination);
		if (destination == "main" && WorkspaceNativeWindow("main")) dest = "main";
		if (dest.empty() && !destination.empty()) return false;
		auto* target = WorkspaceHost(dest);
		auto* from = WorkspaceHost(source);
		const auto rect = position ? *position : FloatRectFor(panel);
		if (destination.empty())
		{
			if (from && from->Panels().size() == 1)
			{
				if (position) from->SetScreenPosition(rect.X, rect.Y);
				return true;
			}
			// Create first. A failed platform or device allocation leaves the old tree intact.
			AddFloatWindow(panel, rect, "workspace", true, true);
			for (auto& window : m_FloatHosts)
				if (window.get() != from && window->IsHidden() && window->Contains(panel)) { target = window.get(); break; }
			if (!target || !target->NativeWindow()) return false;
			if (!source.empty())
			{
				// The just-created host is hidden and must not be considered as the old owner.
				if (from) { if (m_Ctx) MovePanelState(panel, *m_Ctx); from->RemovePanel(panel); }
				m_Layout.RemoveTab(panel);
				m_AttachedPanels.erase(std::remove(m_AttachedPanels.begin(), m_AttachedPanels.end(), panel), m_AttachedPanels.end());
				if (m_ActiveWindowTag == panel) m_ActiveWindowTag.clear();
			}
			target->SetHidden(false);
			dest = target->Key();
		}
		else if (target)
		{
			if (!target->DockPanel(panel, destination, zone)) return false;
			if (target != from)
			{
				if (from) { from->RemovePanel(panel); if (from->Empty()) from->SetHidden(true); }
				m_Layout.RemoveTab(panel);
				m_AttachedPanels.erase(std::remove(m_AttachedPanels.begin(), m_AttachedPanels.end(), panel), m_AttachedPanels.end());
				if (m_ActiveWindowTag == panel) m_ActiveWindowTag.clear();
			}
		}
		else
		{
			auto layout = m_Layout;
			layout.CloseFloating(panel);
			auto anchor = destination == "main" ? layout.FirstPanel() : destination;
			if (!anchor.empty() && !layout.Contains(anchor))
			{
				// Convert an attached document into a dock group beside the existing workspace.
				if (WorkspaceOf(anchor) != "main") return false;
				layout.CloseFloating(anchor);
				if (layout.FirstPanel().empty()) layout.Root.Panels.push_back(anchor);
				else if (!layout.AddTab(anchor, layout.Contains("view") ? "view" : layout.FirstPanel(), Wui::DropZone::Center)) return false;
			}
			if (anchor.empty()) layout.Root.Panels.push_back(panel);
			else if (layout.Contains(panel))
			{
				bool reordered = false;
				if (zone == Wui::DropZone::Center)
					VisitGroups(layout.Root, [&](auto& group) {
						auto& tabs = group.Panels;
						auto a = std::find(tabs.begin(), tabs.end(), panel);
						auto b = std::find(tabs.begin(), tabs.end(), anchor);
						if (a == tabs.end() || b == tabs.end()) return;
						if (a < b) std::rotate(a, a + 1, b + 1);
						else std::rotate(b, a, a + 1);
						reordered = true;
					});
				if (!reordered && !layout.MoveTab(panel, anchor, zone)) return false;
			}
			else if (!layout.AddTab(panel, anchor, zone)) return false;
			if (from) { from->RemovePanel(panel); if (from->Empty()) from->SetHidden(true); }
			m_Layout = std::move(layout);
			for (const auto& id : { panel, anchor })
				m_AttachedPanels.erase(std::remove(m_AttachedPanels.begin(), m_AttachedPanels.end(), id), m_AttachedPanels.end());
			m_ActiveWindowTag.clear();
		}
		if (target)
		{
			if (!m_Layout.IsFloating(panel)) m_Layout.Floating.push_back({panel, target->ScreenRect()});
			MovePanelState(panel, target->Context());
		}
		else if (m_Ctx) MovePanelState(panel, *m_Ctx);
		m_DragSplitNode = nullptr;
		ActivateWorkspacePanel(panel);
		UpdateWorkspaceActivity();
		SaveLayout();
		return true;
	}

	bool EditorShell::MergeWorkspace(const std::string& source, const std::string& target)
	{
		if (source == target || !WorkspaceNativeWindow(source) || !WorkspaceNativeWindow(target)) return false;
		auto* src = WorkspaceHost(source);
		auto* dst = WorkspaceHost(target);
		auto incoming = src ? src->Layout() : m_Layout;
		incoming.Floating.clear();
		if (!src)
		{
			for (const auto& panel : m_AttachedPanels)
			{
				if (incoming.FirstPanel().empty()) incoming.Root.Panels.push_back(panel);
				else incoming.AddTab(panel, incoming.FirstPanel(), Wui::DropZone::Center);
			}
			incoming.Activate(m_ActiveWindowTag);
		}
		auto merged = dst ? dst->Layout() : m_Layout;
		std::vector<std::string> ids;
		incoming.AllPanels(&ids);
		if (ids.empty()) return false;
		for (const auto& id : ids) if (merged.Contains(id)) return false;
		if (merged.FirstPanel().empty()) merged.Root = std::move(incoming.Root);
		else
		{
			Wui::DockNode split;
			split.Type = Wui::DockNode::Type::Split;
			split.Children.push_back(std::move(merged.Root));
			split.Children.push_back(std::move(incoming.Root));
			merged.Root = std::move(split);
		}
		if (dst) dst->SetLayout(std::move(merged));
		else { m_Layout = std::move(merged); m_ActiveWindowTag.clear(); }
		for (const auto& id : ids)
		{
			MovePanelState(id, dst ? dst->Context() : *m_Ctx);
			if (dst)
			{
				if (!m_Layout.IsFloating(id)) m_Layout.Floating.push_back({id, dst->ScreenRect()});
			}
			else m_Layout.CloseFloating(id);
		}
		if (src) { src->SetLayout({}); src->SetHidden(true); }
		else
		{
			m_Layout.Root = {};
			m_AttachedPanels.clear();
			m_ActiveWindowTag.clear();
			Application::Get().SetMainWindowDormant(true);
			Application::Get().GetWindow().SetVisible(false);
		}
		m_DragSplitNode = nullptr;
		WorkspaceNativeWindow(target)->Focus();
		UpdateWorkspaceActivity();
		SaveLayout();
		return true;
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
		m_WorkspaceActions.push_back([this] { RequestWorkspaceClose("main"); });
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
		if (op != "new-view" && op != "view-right" && op != "view-window") return false;
		const auto original = DocumentOf(panel);
		const auto base = original.substr(0, original.find('#'));
		const auto id = NextWorkspaceId(IsTool(original) ? base : "docview");
		if (!EnsureWorkspaceTool(id))
		{
			auto* owner = FindEditorPanel(original);
			if (!owner) return false;
			auto view = CreateEditorDocumentView(*owner, id);
			if (!view) return false;
			m_ViewSources.emplace(id, original);
			m_PanelRegistry.emplace(id, std::move(view));
		}
		const auto anchor = op == "view-window" ? "" : destination.empty() ? panel : destination;
		if (!MoveWorkspacePage(id, anchor, op == "view-right" ? Wui::DropZone::Right : Wui::DropZone::Center))
		{
			m_ViewSources.erase(id);
			m_PanelRegistry.erase(id);
			return false;
		}
		if (result) *result = id;
		return true;
	}

	void EditorShell::QueueWindowRestore(std::vector<PendingFloatRestore> items)
	{
		// A deferred page has no live owner. Leaving it in Floating makes a
		// newly opened tool behave like a click on an already visible window.
		for (auto& item : items)
		{
			for (const auto& id : item.Panels) m_Layout.CloseFloating(id);
			if (item.Attached) continue;
			// v2 only stored a flat group, with no window identity or split tree.
			if (item.Key.empty()) item.Key = NextWorkspaceId("float:window");
			if (item.Layout.FirstPanel().empty())
			{
				item.Layout.Root.Panels = item.Panels;
				item.Layout.Activate(item.Active);
			}
		}
		m_PendingFloatRestore = std::move(items);
		m_RestoreDismissed = false;
	}

	bool EditorShell::SaveWorkspaceSession(std::string& error)
	{
		if (m_SessionReadOnly) { error = "Workspace uses a newer version"; return false; }
		// Allow legacy automation to export its fixture to the explicit v2 path.
		// Project layouts never rewrite the v2 input during migration.
		const auto* isolated = std::getenv("WLD_WUI_LAYOUT_PATH");
		if (isolated && *isolated && m_WriteLegacyFixture)
			Wui::WuiLayoutStore::Save(m_LayoutPath, LayoutForSave(), &error);
		// Once the user opens a deferred page, its live location wins permanently,
		// even if it is closed again before this session ends.
		for (auto& item : m_PendingFloatRestore)
		{
			auto& pages = item.Panels;
			pages.erase(std::remove_if(pages.begin(), pages.end(), [&](const auto& id) {
				if (WorkspaceOf(id).empty() && !m_Layout.IsFloating(id)) return false;
				if (!item.Attached) item.Layout.RemoveTab(id);
				return true;
			}), pages.end());
			if (!pages.empty() && std::find(pages.begin(), pages.end(), item.Active) == pages.end())
				item.Active = item.Attached ? std::string{} : pages.front();
		}
		m_PendingFloatRestore.erase(std::remove_if(m_PendingFloatRestore.begin(), m_PendingFloatRestore.end(),
			[](const auto& item) { return item.Panels.empty(); }), m_PendingFloatRestore.end());
		EnsureWorkspaceGroups();
		CaptureDisplayPositions();
		WorkspaceSnapshot snapshot;
		snapshot.MainClosed = Application::Get().IsMainWindowDormant();
		snapshot.NextId = m_NextWorkspaceId;
		snapshot.Displays = m_WorkspaceDisplays.Serialize();
		snapshot.Main = m_Layout;
		snapshot.Main.Floating.clear();
		// A file picker inside an editor may switch files without going through
		// RouteFileAsset. Save the live identity, including when its only visible
		// tab is a secondary view. Do not mutate the tree being painted.
		std::map<std::string, std::string> renamed;
		auto record = [&](const std::string& id) {
			const auto doc = DocumentOf(id);
			if (doc.rfind("material-local:", 0) == 0) return false;
			if (doc != id) snapshot.Sources.emplace(id, doc);
			if (doc.rfind("assetpage:", 0) == 0)
			{
				const auto separator = doc.find(':', sizeof("assetpage:") - 1);
				auto* owner = FindEditorPanel(doc);
				if (owner && separator != std::string::npos)
				{
					const auto path = EditorDocumentAssetPath(*owner);
					if (!path.empty() && doc.substr(separator + 1) != path)
						renamed.emplace(doc, doc.substr(0, separator + 1) + path);
				}
			}
			if (doc.find(':') == std::string::npos)
				if (auto* owner = FindEditorPanel(doc))
				{
					auto path = EditorDocumentAssetPath(*owner);
					if (!path.empty()) snapshot.Assets.emplace(doc, std::move(path));
				}
			return true;
		};
		auto clean = [&](Wui::DockLayout& tree) {
			std::vector<std::string> panels;
			tree.AllPanels(&panels);
			for (const auto& id : panels) if (!record(id)) tree.RemoveTab(id);
			tree.ContentCollapsed &= tree.HasContentStrip();
		};
		clean(snapshot.Main);
		for (const auto& panel : m_AttachedPanels)
		{
			if (!record(panel)) continue;
			const auto* entry = m_Layout.FindFloat(panel);
			const auto rect = entry ? entry->Rect : FloatRectFor(panel);
			snapshot.Main.Floating.push_back({panel, rect, true, "main", panel == m_ActiveWindowTag});
			if (panel == m_ActiveWindowTag) snapshot.Active = panel;
		}
		for (const auto& host : m_FloatHosts)
		{
			if (!host || host->Empty() || host->IsHidden()) continue;
			WorkspaceWindowSnapshot window {host->Key(), host->ActivePanel(), host->Layout(), host->ScreenRect()};
			if (const auto* memory = m_WorkspaceDisplays.Find(host->Key())) window.Rect = memory->Current.Normal;
			clean(window.Layout);
			if (window.Layout.FirstPanel().empty()) continue;
			if (!window.Layout.Contains(window.Active)) window.Active = window.Layout.FirstPanel();
			snapshot.Windows.push_back(std::move(window));
		}
		std::set<std::string> deferredPages, deferredGroups;
		for (const auto& item : m_PendingFloatRestore)
		{
			deferredPages.insert(item.Panels.begin(), item.Panels.end());
			if (item.Attached)
			{
				if (snapshot.Active.empty()) snapshot.Active = item.Active;
				for (const auto& id : item.Panels)
					if (record(id)) snapshot.Main.Floating.push_back({id, item.Rect, true, "main", id == snapshot.Active});
				continue;
			}
			WorkspaceWindowSnapshot window {item.Key, item.Active, item.Layout, item.Rect};
			clean(window.Layout);
			if (window.Layout.FirstPanel().empty()) continue;
			if (!window.Layout.Contains(window.Active)) window.Active = window.Layout.FirstPanel();
			VisitGroups(window.Layout.Root, [&](const auto& group) { deferredGroups.insert(group.GroupId); });
			snapshot.Windows.push_back(std::move(window));
		}
		for (const auto& pair : m_BrowserTargets)
			if ((!WorkspaceOf(pair.first).empty() || deferredPages.count(pair.first)) &&
				(!FindGroupTarget(pair.second).empty() || deferredGroups.count(pair.second))) snapshot.Targets.insert(pair);
		if (!renamed.empty())
		{
			auto rename = [&](std::string& id) {
				if (auto it = renamed.find(id); it != renamed.end()) id = it->second;
			};
			auto update = [&](Wui::DockLayout& tree) {
				VisitGroups(tree.Root, [&](auto& group) { for (auto& id : group.Panels) rename(id); });
				for (auto& entry : tree.Floating) rename(entry.Panel);
				for (auto& entry : tree.FloatMemory) rename(entry.Panel);
			};
			update(snapshot.Main);
			rename(snapshot.Active);
			for (auto& item : snapshot.Windows) { update(item.Layout); rename(item.Active); }
			for (auto& item : snapshot.Sources) rename(item.second);
		}
		auto path = m_LayoutPath;
		path += ".v3";
		const bool saved = WorkspaceStore::Save(path, snapshot, &error);
		return saved;
	}

	bool EditorShell::RestoreWorkspaceSession()
	{
		auto path = m_LayoutPath;
		path += ".v3";
		std::error_code ec;
		if (!std::filesystem::exists(path, ec) && !std::filesystem::exists(std::filesystem::path(path).concat(".bak"), ec)) return false;
		WorkspaceSnapshot snapshot;
		std::string error;
		if (!WorkspaceStore::Load(path, &snapshot, &error))
		{
			m_SessionReadOnly = error.rfind("version", 0) == 0;
			if (!m_SessionReadOnly && std::filesystem::exists(path, ec))
			{
				auto backup = path;
				backup += ".invalid-" + std::to_string(std::chrono::system_clock::now().time_since_epoch().count());
				m_SessionReadOnly = !std::filesystem::copy_file(path, backup, ec);
			}
			WLD_CORE_WARN("Workspace recovery: {0}", error);
			PushNotice(Wui::Tr("panel.workspace.invalid", "Could not load the workspace. The original file was preserved."));
			return false;
		}
		m_RestoringSession = true;
		m_NextWorkspaceId = std::max<uint64_t>(1, snapshot.NextId);
		if (!snapshot.Displays.empty() && !m_WorkspaceDisplays.Deserialize(snapshot.Displays))
			WLD_CORE_WARN("Display memory skipped: invalid data");
		bool skipped = !error.empty();
		std::set<std::string> restored;
		auto prepare = [&](const auto& id) {
			auto found = snapshot.Sources.find(id);
			const auto& canonical = found == snapshot.Sources.end() ? id : found->second;
			if (canonical.rfind("docview#", 0) == 0 || !EnsurePanelInstance(canonical)) return false;
			auto* panel = FindEditorPanel(canonical);
			if (!panel) return false;
			if (restored.insert(canonical).second)
			{
				const auto asset = snapshot.Assets.find(canonical);
				if (asset != snapshot.Assets.end() && !RestoreEditorDocumentAsset(*panel, asset->second))
					skipped = true;
			}
			if (found == snapshot.Sources.end()) return true;
			if (id.rfind("docview#", 0) != 0 || m_PanelRegistry.count(id)) return false;
			auto view = CreateEditorDocumentView(*panel, id);
			if (!view) return false;
			m_PanelRegistry.emplace(id, std::move(view));
			m_ViewSources.emplace(id, canonical);
			return true;
		};
		auto validate = [&](Wui::DockLayout& layout) {
			std::vector<std::string> ids;
			layout.AllPanels(&ids);
			for (const auto& id : ids) if (!prepare(id)) { layout.RemoveTab(id); skipped = true; }
		};
		validate(snapshot.Main);
		std::vector<PendingFloatRestore> pending;
		PendingFloatRestore attached;
		attached.Attached = true;
		attached.Active = snapshot.Active;
		for (const auto& entry : snapshot.Main.Floating)
			if (prepare(entry.Panel))
			{
				attached.Panels.push_back(entry.Panel);
				attached.Rect = entry.Rect;
			}
			else skipped = true;
		if (!attached.Panels.empty()) pending.push_back(std::move(attached));
		for (auto& item : snapshot.Windows)
		{
			validate(item.Layout);
			if (item.Layout.FirstPanel().empty()) continue;
			PendingFloatRestore next;
			item.Layout.AllPanels(&next.Panels);
			next.Key = item.Key;
			next.Rect = item.Rect;
			next.Active = item.Active;
			next.Layout = std::move(item.Layout);
			pending.push_back(std::move(next));
		}
		if (pending.empty() && snapshot.Main.FirstPanel().empty())
		{
			m_RestoringSession = false;
			return false;
		}
		auto fallback = m_Layout;
		m_Layout = std::move(snapshot.Main);
		m_Layout.Floating.clear();
		for (const auto& item : pending)
			for (const auto& page : item.Panels)
				m_Layout.Floating.push_back({page, item.Rect, item.Attached, item.Key, item.Active == page});
		m_BrowserTargets = std::move(snapshot.Targets);
		auto mode = Editor::EditorPreferences::Get().Data().RestoreWindows;
		if (snapshot.MainClosed || m_Layout.FirstPanel().empty()) mode = Editor::RestoreWindowsMode::Layout;
		if (mode == Editor::RestoreWindowsMode::None) m_Layout.Floating.clear();
		else if (mode == Editor::RestoreWindowsMode::Ask) QueueWindowRestore(std::move(pending));
		else RestoreIndependentWindows(pending, mode == Editor::RestoreWindowsMode::Tabs);
		if (snapshot.MainClosed && IndependentWindowCount())
		{
			Application::Get().SetMainWindowDormant(true);
			Application::Get().GetWindow().SetVisible(false);
		}
		else if (m_Layout.FirstPanel().empty() && m_AttachedPanels.empty() && !IndependentWindowCount())
			m_Layout.Root = std::move(fallback.Root);
		m_RestoringSession = false;
		UpdateWorkspaceActivity();
		if (skipped) PushNotice(Wui::Tr("workspace.partial", "Some pages could not be restored. Check assets and plug-ins."));
		return true;
	}

	void EditorShell::BeginWorkspaceDrag(Wui::WuiContext& ctx, const std::string& panel, bool started)
	{
		if (!m_DragView.empty() || WorkspaceModalOpen() || !m_PanelModalOwner.empty() || ctx.HasOpenPopup()) return;
		m_DragView = panel;
		m_DragOrigin = ctx.WindowKey();
		m_DragAnchor = ctx.Input().MousePos;
		m_DragStarted = started;
		auto* from = WorkspaceHost(m_DragOrigin);
		m_DragSourceGeneration = from ? from->Generation() : 0;
	}

	void EditorShell::UpdateWorkspaceDrag(Wui::WuiContext& ctx)
	{
		if (m_DragOrigin != ctx.WindowKey() || m_DragView.empty()) return;
		auto reset = [&] {
			m_DragView.clear();
			m_DragOrigin.clear();
			m_DropWindow.clear();
			m_DragStarted = false;
			m_AttachTagDrag.clear();
			m_AttachTagPress.clear();
		};
		const auto* host = WorkspaceHost(m_DragOrigin);
		auto* native = WorkspaceNativeWindow(m_DragOrigin);
		const auto& input = ctx.Input();
		if (!native || (host && host->Generation() != m_DragSourceGeneration) ||
			WorkspaceOf(m_DragView) != m_DragOrigin || ctx.WasKeyPressed(KeyCodes::Escape) ||
			WorkspaceModalOpen() || (!input.MouseDown[0] && !input.MouseReleased[0]) ||
			std::any_of(input.Events.begin(), input.Events.end(), [](const auto& event) {
				return event.Kind == Wui::WuiEventKind::PointerCancel && event.Code == 0;
			}))
		{ reset(); return; }
		m_DragStarted |= glm::length(input.MousePos - m_DragAnchor) >= 4.0f;
		if (!m_DragStarted) { if (!input.MouseDown[0]) reset(); return; }
		int x = 0, y = 0;
		native->GetPosition(&x, &y);
		const auto screen = glm::vec2(x, y) + input.MousePos * Wui::WindowUiScale(native->GetPlatformWindowHandle());
		m_DropWindow = PanelWindowAtScreen(screen.x, screen.y);
		m_WorkspacePreview = {};
		std::string destination;
		auto zone = Wui::DropZone::Center;
		if (auto* window = WorkspaceNativeWindow(m_DropWindow))
		{
			window->GetPosition(&x, &y);
			const auto local = (screen - glm::vec2(x, y)) / Wui::WindowUiScale(window->GetPlatformWindowHandle());
			for (const auto& hit : m_PreviousDockHits)
			{
				if (hit.Window != m_DropWindow || !hit.Rect.Contains(local) || hit.Rect.W <= 0 || hit.Rect.H <= 0) continue;
				auto& r = m_WorkspacePreview;
				r = hit.Rect;
				destination = hit.Panel;
				const auto lx = (local.x - r.X) / r.W, ly = (local.y - r.Y) / r.H;
				if (local.y - r.Y < 24.f) r.H = std::min(r.H, 24.f);
				else if (lx < .25f) { zone = Wui::DropZone::Left; r.W *= .5f; }
				else if (lx > .75f) { zone = Wui::DropZone::Right; r.W *= .5f; r.X += r.W; }
				else if (ly < .25f) { zone = Wui::DropZone::Top; r.H *= .5f; }
				else if (ly > .75f) { zone = Wui::DropZone::Bottom; r.H *= .5f; r.Y += r.H; }
				break;
			}
			if (destination.empty())
			{
				if (auto* dst = WorkspaceHost(m_DropWindow)) destination = dst->ActivePanel();
				else if (local.y <= m_AttachBarHeight) destination = "main";
			}
		}
		if (input.MouseReleased[0])
		{
			auto page = m_DragView, source = m_DragOrigin, target = m_DropWindow;
			if (source == "main" && target == "main" && destination == "main" &&
				std::find(m_AttachedPanels.begin(), m_AttachedPanels.end(), page) != m_AttachedPanels.end())
			{ reset(); return; }
			auto rect = FloatRectFor(page);
			rect.X = screen.x - 48.f;
			rect.Y = screen.y - 12.f;
			const bool outside = target.empty();
			if (outside)
			{
				// A covered editor window is not an invitation to detach a tab.
				for (auto& mounted : m_FloatHosts)
					if (!mounted->IsHidden() && mounted->ScreenRect().Contains(screen)) { reset(); return; }
				if (auto* main = WorkspaceNativeWindow("main"))
				{
					main->GetPosition(&x, &y);
					if (screen.x >= x && screen.y >= y && screen.x < x + main->GetWidth() && screen.y < y + main->GetHeight())
					{ reset(); return; }
				}
			}
			if ((outside || !destination.empty()) && destination != page)
				m_WorkspaceActions.push_back([this, page, source, target, destination, zone, rect] {
					if (WorkspaceOf(page) != source || (destination != "main" && WorkspaceOf(destination) != target)) return;
					MoveWorkspacePage(page, destination, zone, &rect);
				});
			reset();
		}
	}

	void EditorShell::OpenWorkspaceMenu(Wui::WuiContext& ctx, const std::string& panel)
	{
		if (WorkspaceInputBlocked() || panel.empty()) return;
		m_WorkspaceMenuPanel = panel;
		m_WorkspaceMenuWindow = ctx.WindowKey();
		m_WorkspaceMenuPos = ctx.Input().MousePos;
		m_MenuSource.clear();
		m_MenuPage = 0;
		ctx.OpenPopup(Wui::HashId("workspace.menu"));
	}

	void EditorShell::DrawWorkspaceOverlay(Wui::WuiContext& ctx)
	{
		const auto key = ctx.WindowKey();
		UpdateWorkspaceDrag(ctx);
		if (key == m_DropWindow && !m_DragView.empty() && m_WorkspacePreview.W > 0)
			Wui::DropZoneOverlay(ctx, m_WorkspacePreview, .30f, m_Theme.Radius);
		if (WorkspaceModalOpen() && m_ModalWindow.empty()) m_ModalWindow = DialogWindow();
		if (key == DialogWindow())
		{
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
		const auto popup = Wui::HashId("workspace.menu");
		if (!ctx.IsPopupOpen(popup)) return;
		const auto page = m_WorkspaceMenuPanel;
		if (key != m_WorkspaceMenuWindow || WorkspaceOf(page) != key) { ctx.ClosePopup(popup); return; }
		struct Action { std::string Label, Op, Source, Target; };
		std::vector<Action> commands;
		auto push = [&](std::string label, const std::string& op, const std::string& src, std::string target = {}) {
			commands.push_back({std::move(label), op, src, std::move(target)});
		};
		if (m_MenuSource.empty())
		{
			auto* owner = FindEditorPanel(DocumentOf(page));
			if (IsTool(page) || (owner && SupportsEditorDocumentView(*owner)))
			{
				push(IsTool(page) ? Wui::Tr("workspace.duplicate", "New instance") :
					Wui::Tr("workspace.new_view", "New editable view"), "new-view", page);
				push(Wui::Tr("workspace.right", "Open another view to the right"), "view-right", page);
				push(Wui::Tr("workspace.window", "Open another view in a window"), "view-window", page);
			}
			if (page.rfind("content_browser", 0) == 0)
				push(Wui::Tr("workspace.target", "Open assets in…"), "list", "target");
			push(Wui::Tr("workspace.move", "Move tab to…"), "list", "move");
			push(Wui::Tr("workspace.detach", "Move tab to new window"), "detach", page);
			push(Wui::Tr("workspace.tools", "Add tool…"), "list", "tools");
			push(Wui::Tr("workspace.new_window", "New workspace window"), "new-window", {});
			if (IndependentWindowCount() + (WorkspaceNativeWindow("main") ? 1u : 0u) > 1)
				push(Wui::Tr("workspace.merge", "Merge window into…"), "list", "merge");
			push(Wui::Tr("workspace.restore", "Restore display positions"), "restore", {});
			push(Wui::Tr("workspace.close", "Close tab"), "close", page);
			push(Wui::Tr("workspace.close_window", "Close this window"), "close-window", key);
			push(Wui::Tr("workspace.exit", "Exit project"), "exit", {});
		}
		else
		{
			push(Wui::Tr("workspace.back", "‹ Back"), "list", "");
			if (m_MenuSource == "tools")
			{
				for (const auto* tool : {"view", "content_browser", "properties", "hierarchy", "workspace_log"})
					push(PanelTitle(tool), "tool", tool, page);
			}
			else if (m_MenuSource == "merge")
			{
				if (key != "main" && WorkspaceNativeWindow("main"))
					push(Wui::Tr("workspace.initial", "Scene workspace"), "merge", key, "main");
				for (auto& host : m_FloatHosts)
					if (!host->IsHidden() && host->Key() != key)
						push(PanelTitle(host->ActivePanel()), "merge", key, host->Key());
			}
			else
			{
				const bool setting = m_MenuSource == "target";
				if (setting) push(Wui::Tr("workspace.follow", "Follow this browser"), "target", page);
				auto groups = [&](const Wui::DockNode& group) {
					auto id = ActiveIn(group);
					if (id.empty() || (!setting && id == page)) return;
					std::string label = PanelTitle(id) + "  ·  " + Wui::Tr("workspace.group", "Group") + " " +
						group.GroupId.substr(group.GroupId.find('#') + 1);
					if (setting && m_BrowserTargets.count(page) && m_BrowserTargets.at(page) == group.GroupId)
						label = "✓ " + label;
					push(std::move(label), m_MenuSource, page, setting ? group.GroupId : id);
				};
				VisitGroups(m_Layout.Root, groups);
				for (auto& host : m_FloatHosts)
					if (!host->IsHidden()) VisitGroups(host->Layout().Root, groups);
			}
		}
		const int maxRows = std::max(3, static_cast<int>((ctx.ViewportSize().y - 24.f) / 24.f));
		const int step = std::max(1, maxRows - 2);
		const int pages = static_cast<int>(commands.size()) <= maxRows ? 1 :
			(static_cast<int>(commands.size()) + step - 1) / step;
		m_MenuPage = std::clamp(m_MenuPage, 0, pages - 1);
		const int start = m_MenuPage * step;
		const int end = pages == 1 ? static_cast<int>(commands.size()) : std::min(start + step, static_cast<int>(commands.size()));
		Wui::WuiRect rect;
		std::optional<Action> picked;
		if (Wui::BeginContextMenu(ctx, popup, m_WorkspaceMenuPos, std::min(252.f, ctx.ViewportSize().x - 8.f),
			end - start + (pages > 1 ? 2 : 0), &rect, m_Theme))
		{
			auto row = [&](const std::string& id, const std::string& label, bool enabled = true) {
				auto bounds = Wui::ContextMenuNextItem(ctx);
				const auto display = Wui::EllipsizeMiddleToWidth(ctx, label, std::max(1.f, bounds.W - 40), m_Theme.FontSizeBody);
				if (label != display) Wui::Tooltip(ctx, bounds, label);
				return Wui::ContextMenuItem(ctx, Wui::HashId(id.c_str()), bounds, display, m_Theme, enabled);
			};
			if (pages > 1 && row("workspace.prev", Wui::Tr("workspace.prev", "Previous"), m_MenuPage > 0)) --m_MenuPage;
			for (int i = start; i < end; ++i)
			{
				const auto& item = commands[i];
				if (row("workspace." + item.Op + "." + item.Source + "." + item.Target, item.Label)) picked = item;
			}
			if (pages > 1 && row("workspace.next", Wui::Tr("workspace.next", "Next"), m_MenuPage + 1 < pages)) ++m_MenuPage;
			Wui::EndContextMenu(ctx, popup, rect, m_Theme);
		}
		if (!picked) return;
		if (picked->Op == "list") { m_MenuSource = picked->Source; m_MenuPage = 0; return; }
		ctx.ClosePopup(popup);
		m_WorkspaceActions.push_back([this, command = *picked, key, page] {
			if (WorkspaceOf(page) == key && !WorkspaceCommand(command.Op, command.Source, command.Target))
				PushNotice(Wui::Tr("workspace.failed", "The workspace changed. Choose the destination again."));
		});
	}
}
