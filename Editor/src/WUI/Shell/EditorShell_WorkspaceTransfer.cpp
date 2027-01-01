#include "EditorShell_Internal.h"
#include "WorkspaceBindingTransfer.h"
#include "WUI/Common/EditorDocumentSession.h"

#include <set>

namespace World
{
	namespace
	{
		using Tree = Wui::DockLayout;
		using Node = Wui::DockNode;
		using Zone = Wui::DropZone;

		Node* GroupOf(Node& node, const std::string& panel)
		{
			if (node.IsTabs())
				return std::find(node.Panels.begin(), node.Panels.end(), panel) == node.Panels.end() ? nullptr : &node;
			for (auto& child : node.Children)
				if (auto* group = GroupOf(child, panel)) return group;
			return nullptr;
		}

		std::vector<std::string> OrderedPages(const Tree& tree)
		{
			std::vector<std::string> pages, inside;
			for (const auto& tab : tree.Floating) pages.push_back(tab.Panel);
			tree.AllPanels(&inside);
			pages.insert(pages.end(), inside.begin(), inside.end());
			return pages;
		}

		bool RemovePage(Tree& tree, const std::string& id)
		{
			if (tree.CloseFloating(id)) return true;
			auto* group = GroupOf(tree.Root, id);
			if (!group || group->Active >= group->Panels.size()) return false;
			const auto selected = group->Panels[group->Active];
			if (!tree.RemoveTab(id)) return false;
			if (id != selected) tree.Activate(selected);
			tree.ContentCollapsed &= tree.HasContentStrip();
			return true;
		}

		bool AddInside(Tree& tree, const std::string& page, const std::string& anchor, Zone zone)
		{
			if (tree.Contains(page) || tree.IsFloating(page)) return false;
			if (tree.FirstPanel().empty())
			{
				tree.Root = {};
				tree.Root.Panels.push_back(page);
				return true;
			}
			return tree.AddTab(page, anchor.empty() ? tree.FirstPanel() : anchor, zone);
		}

		std::string ToolKind(const std::string& id) { return id.substr(0, id.find('#')); }

		// Removing the only central viewport collapses its split. Recreate
		// that one branch beside the inspector without resetting user groups.
		bool RestoreViewport(Tree& tree, const std::string& id, const std::vector<std::string>& docked)
		{
			auto find = [&](const char* kind) {
				for (const auto& panel : docked) if (ToolKind(panel) == kind) return panel;
				return std::string{};
			};
			auto right = find("properties");
			auto left = find("hierarchy");
			auto bottom = find("content_browser");
			const auto anchor = !right.empty() ? right : !left.empty() ? left : bottom;
			if (anchor.empty()) return AddInside(tree, id, {}, Zone::Center);
			auto* branch = GroupOf(tree.Root, anchor);
			if (!branch) return false;
			Node split, center;
			split.Type = Node::Type::Split;
			center.Panels.push_back(id);
			if (right.empty() && left.empty())
			{
				split.Direction = Wui::WuiDirection::Column;
				split.Ratio = .72f;
			}
			else
			{
				split.Direction = Wui::WuiDirection::Row;
				split.Ratio = right.empty() ? .20f : .70f;
			}
			split.Children.reserve(2);
			split.Children.push_back(std::move(center));
			split.Children.push_back(std::move(*branch));
			if (right.empty() && !left.empty()) std::swap(split.Children.front(), split.Children.back());
			*branch = std::move(split);
			return true;
		}

		bool RepeatableTool(const std::string& id)
		{
			const auto type = ToolKind(id);
			return type == "view" || type == "hierarchy" || type == "properties" ||
				type == "content_browser" || type == "workspace_log";
		}

		// An uncommitted view never enters the dock tree. Unwind it (and any
		// reserved native host) on every rejected placement, including exceptions.
		struct Reservation
		{
			std::function<void()> Cancel;
			~Reservation() { if (Cancel) Cancel(); }
		};
	}

	bool EditorShell::CanDuplicateWorkspacePage(const std::string& id) const
	{
		const auto doc = DocumentOf(id);
		auto* owner = FindEditorPanel(doc);
		return owner && (RepeatableTool(doc) || SupportsEditorDocumentView(*owner));
	}

	bool EditorShell::PlaceWorkspaceTab(const std::string& page, const std::string& key,
		const std::string& anchor, bool after, bool copy, std::string* result)
	{
		WorkspaceLanding drop;
		drop.Type = WorkspaceLanding::Kind::Strip;
		drop.Window = key;
		drop.Anchor = anchor;
		drop.After = after;
		return TransferWorkspace(page, drop, false, copy, result);
	}

	bool EditorShell::TransferWorkspace(const std::string& source, const WorkspaceLanding& drop,
		bool whole, bool copy, std::string* result)
	{
		using Kind = WorkspaceLanding::Kind;
		if (source.empty() || m_LauncherMode || WorkspaceModalOpen() || !m_PanelModalOwner.empty() ||
			drop.Type == Kind::None || !m_Ctx) return false;
		const bool desktop = drop.Type == Kind::Desktop;
		const auto origin = whole ? source : WorkspaceOf(source);
		auto key = drop.Window;
		if (whole && (copy || (drop.Type != Kind::Strip && drop.Type != Kind::Preserve) ||
			!WorkspaceNativeWindow(origin) || origin == key)) return false;
		if (!desktop && !WorkspaceNativeWindow(key)) return false;
		if (!whole && (!FindEditorPanel(source) || (copy && (origin.empty() || !CanDuplicateWorkspacePage(source))))) return false;
		if (!desktop && !drop.Anchor.empty() && WorkspaceOf(drop.Anchor) != key) return false;
		auto* from = WorkspaceHost(origin);
		auto* to = desktop ? nullptr : WorkspaceHost(key);
		if (!copy && !whole && desktop && from && from->Panels().size() == 1)
		{
			if (drop.Bounds.W > 0) { from->SetScreenPosition(drop.Bounds.X, drop.Bounds.Y); SaveLayout(); }
			return true;
		}
		if (!copy && !whole && !desktop && drop.Anchor == source) return false;

		// Main also holds the legacy index of *other* windows. Only include
		// pages actually mounted in this window in a placement plan.
		auto snapshot = [&](FloatWindowHost* host) {
			if (host) return host->Layout();
			auto tree = m_Layout;
			tree.Floating.clear();
			for (const auto& id : m_AttachedPanels)
				tree.Floating.push_back({id, FloatRectFor(id), true, "main", id == m_ActiveWindowTag});
			return tree;
		};
		const bool same = !desktop && origin == key;
		auto old = origin.empty() ? Tree{} : snapshot(from);
		auto next = desktop ? Tree{} : same ? old : snapshot(to);
		auto pages = whole ? OrderedPages(old) : std::vector<std::string>{source};
		if (pages.empty()) return false;
		std::string active = whole ? (from ? from->ActivePanel() :
			!m_ActiveWindowTag.empty() ? m_ActiveWindowTag : m_LastEditingPanel) : source;
		if (whole && !from && m_ActiveWindowTag.empty() && !old.IsActive(active))
		{
			active.clear();
			for (const auto& id : pages)
				if (old.IsActive(id)) { active = id; break; }
		}
		if (std::find(pages.begin(), pages.end(), active) == pages.end()) active = pages.front();
		std::set<std::string> previousGroups;
		for (const auto& id : pages)
		{
			if (!FindEditorPanel(id) || WorkspaceOf(id) != origin) return false;
			if (auto* group = GroupOf(old.Root, id)) previousGroups.insert(group->GroupId);
		}

		std::string created;
		FloatWindowHost* reserved = nullptr;
		Reservation guard {[&] {
			if (reserved) { reserved->SetLayout({}); reserved->SetHidden(true); }
			if (created.empty()) return;
			m_ViewSources.erase(created);
			m_PanelRegistry.erase(created);
		}};
		if (copy)
		{
			const auto doc = DocumentOf(source);
			created = NextWorkspaceId(RepeatableTool(doc) ? ToolKind(doc) : "docview");
			if (RepeatableTool(doc))
			{
				if (!EnsureWorkspaceTool(created)) return false;
			}
			else
			{
				auto view = CreateEditorDocumentView(*FindEditorPanel(doc), created);
				if (!view) return false;
				m_PanelRegistry.emplace(created, std::move(view));
				m_ViewSources.emplace(created, doc);
			}
			active = pages.front() = created;
		}
		else if (!origin.empty() && !whole && !RemovePage(same ? next : old, source)) return false;

		auto addTool = [&](const std::string& id) {
			const auto kind = ToolKind(id);
			std::vector<std::string> docked;
			next.AllPanels(&docked);
			std::string anchor;
			for (const auto& tab : docked) if (ToolKind(tab) == kind) { anchor = tab; break; }
			if (anchor.empty())
				if (const auto it = m_LastDockAnchors.find(id); it != m_LastDockAnchors.end() && next.Contains(it->second))
					anchor = it->second;
			if (anchor.empty() && kind == "view") return RestoreViewport(next, id, docked);
			Zone zone = Zone::Center;
			if (anchor.empty() && !docked.empty())
			{
				anchor = next.Contains("view") ? "view" : next.FirstPanel();
				zone = kind == "hierarchy" ? Zone::Left : kind == "properties" ? Zone::Right :
					Zone::Bottom;
			}
			if (kind == "content_browser") next.ContentCollapsed = false;
			return AddInside(next, id, anchor, zone);
		};
		if (desktop)
		{
			auto rect = drop.Bounds.W > 0 ? drop.Bounds : FloatRectFor(active);
			AddFloatWindow(active, rect, "workspace", true, true);
			for (auto& host : m_FloatHosts)
				if (host.get() != from && host->IsHidden() && host->Contains(active) && host->NativeWindow())
				{ reserved = to = host.get(); break; }
			if (!to) return false;
			key = to->Key();
			next = to->Layout();
		}
		else if (drop.Type == Kind::Preserve)
		{
			if (!old.FirstPanel().empty())
			{
				if (next.FirstPanel().empty()) next.Root = old.Root;
				else
				{
					Node split;
					split.Type = Node::Type::Split;
					split.Children.push_back(std::move(next.Root));
					split.Children.push_back(old.Root);
					next.Root = std::move(split);
				}
			}
			next.Floating.insert(next.Floating.end(), old.Floating.begin(), old.Floating.end());
		}
		else if (drop.Type == Kind::Strip)
		{
			// A compact one-group window uses its root bar as its caption.
			// If dropping between those tabs, promote the visible documents in
			// the same order. A split tree is never flattened on the target.
			std::string anchor = drop.Anchor;
			if (!anchor.empty() && !next.IsFloating(anchor))
			{
				if (!to || !next.Root.IsTabs() || !next.Contains(anchor) || !next.Floating.empty()) return false;
				const auto compact = next.Root.Panels;
				previousGroups.insert(next.Root.GroupId);
				for (const auto& id : compact)
					if (IsIndependentPanel(id))
					{
						if (!RemovePage(next, id)) return false;
						next.Floating.push_back({id, FloatRectFor(id), true, key, false});
					}
				if (!next.IsFloating(anchor)) anchor.clear();
			}
			auto pos = next.Floating.end();
			if (!anchor.empty())
			{
				pos = std::find_if(next.Floating.begin(), next.Floating.end(), [&](const auto& tab) { return tab.Panel == anchor; });
				if (pos == next.Floating.end()) return false;
				if (drop.After) ++pos;
			}
			for (const auto& id : pages)
				if (IsIndependentPanel(id))
					pos = next.Floating.insert(pos, {id, FloatRectFor(id), true, key, false}) + 1;
				else if (!addTool(id)) return false;
		}
		else
		{
			auto anchor = drop.Anchor;
			if (!anchor.empty() && next.IsFloating(anchor))
			{
				if (!RemovePage(next, anchor) || !AddInside(next, anchor, next.Contains("view") ? "view" : "", Zone::Center))
					return false;
			}
			if (!AddInside(next, active, anchor, drop.Zone)) return false;
			if (drop.AtTab && drop.Zone == Zone::Center)
			{
				auto* group = GroupOf(next.Root, anchor);
				if (!group) return false;
				auto& tabs = group->Panels;
				auto pos = std::find(tabs.begin(), tabs.end(), anchor);
				if (drop.After) ++pos;
				std::rotate(pos, tabs.end() - 1, tabs.end());
			}
		}
		if (whole) old = {};
		if (next.Contains(active)) next.Activate(active);
		for (auto& tab : next.Floating)
		{
			tab.GroupActive = tab.Panel == active;
			tab.Group = key;
		}
		const auto placed = OrderedPages(next);
		const std::set<std::string> unique(placed.begin(), placed.end());
		if (placed.size() != unique.size() || !unique.count(active)) return false;
		for (const auto& id : pages) if (!unique.count(id)) return false;
		if (!same)
			for (const auto& id : OrderedPages(old)) if (unique.count(id)) return false;

		// Preflight *all* scopes, including focus-only and numeric drafts.
		// No source context is hidden, cleared or remounted during this pass.
		auto* target = to ? &to->Context() : m_Ctx;
		auto* original = from ? &from->Context() : m_Ctx;
		std::vector<uint64_t> scopes;
		if (!copy && original != target)
		{
			for (const auto& id : pages)
			{
				const auto it = m_PanelScopes.find(FindEditorPanel(id));
				if (it != m_PanelScopes.end()) scopes.push_back(it->second);
			}
			if (!TransferWorkspaceBindings(*original, *target, std::move(scopes))) return false;
			m_Editor.PrepareWorkspaceTransfer(pages);
		}
		guard.Cancel = {};
		m_DragSplitNode = nullptr;
		const bool retire = !same && !copy && !origin.empty() && old.FirstPanel().empty() && old.Floating.empty();
		auto publish = [&](FloatWindowHost* host, Tree tree) {
			if (host) { host->SetLayout(std::move(tree)); return; }
			m_Layout.Root = std::move(tree.Root);
			m_Layout.ContentCollapsed = tree.ContentCollapsed;
			m_AttachedPanels.clear();
			m_ActiveWindowTag.clear();
			for (const auto& tab : tree.Floating)
			{
				m_AttachedPanels.push_back(tab.Panel);
				if (tab.GroupActive) m_ActiveWindowTag = tab.Panel;
			}
			if (m_ActiveWindowTag.empty() && m_Layout.FirstPanel().empty() && !m_AttachedPanels.empty())
				m_ActiveWindowTag = m_AttachedPanels.front();
			if (!m_Layout.Contains(m_LastEditingPanel)) m_LastEditingPanel.clear();
		};
		if (!same && !copy && !origin.empty()) publish(from, std::move(old));
		publish(to, std::move(next));
		if (reserved) reserved->SetHidden(false);
		for (const auto& id : pages) m_Layout.CloseFloating(id);
		// A split beside a covering main tab also moved the anchor into
		// the root. Remove its obsolete entry in the legacy floating index.
		if (!to && m_Layout.Contains(drop.Anchor)) m_Layout.CloseFloating(drop.Anchor);
		if (to)
			for (const auto& id : pages)
				m_Layout.Floating.push_back({id, to->ScreenRect(), false, key, id == active});
		for (const auto& id : m_AttachedPanels)
			if (!m_Layout.IsFloating(id)) m_Layout.Floating.push_back({id, FloatRectFor(id), true, "main", id == m_ActiveWindowTag});
		if (retire)
		{
			if (from) from->SetHidden(true);
			else
			{
				Application::Get().SetMainWindowDormant(true);
				Application::Get().GetWindow().SetVisible(false);
			}
		}
		EnsureWorkspaceGroups();
		ActivateWorkspacePanel(active);
		auto group = "top:" + key;
		if (auto* inside = GroupOf(to ? to->Layout().Root : m_Layout.Root, active)) group = inside->GroupId;
		for (auto& [browser, binding] : m_BrowserTargets)
		{
			if (retire && binding == "top:" + origin) binding = "top:" + key;
			else if (previousGroups.count(binding) && FindGroupTarget(binding).empty())
				binding = drop.Type == Kind::Strip ? "top:" + key : group;
		}
		if (result) *result = active;
		UpdateWorkspaceActivity();
		SaveLayout();
		return true;
	}
}
