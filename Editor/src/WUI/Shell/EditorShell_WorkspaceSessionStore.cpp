#include "EditorShell_Internal.h"
#include "WorkspaceStore.h"
#include "WUI/Common/EditorDocumentSession.h"
#include "WUI/Common/AssetOpenService.h"

#include <cstdlib>
#include <set>

namespace World
{
	namespace
	{
		template<class Node, class Visitor> void VisitGroups(Node& node, const Visitor& visit)
		{
			if (node.IsTabs()) visit(node);
			else for (auto& child : node.Children) VisitGroups(child, visit);
		}

		// A top page covers the whole window. The dock groups underneath it
		// retain their own selections, including while restoration is deferred.
		void SyncSelection(Wui::DockLayout& layout, const std::string& key, std::string& active)
		{
			const bool main = key == "main";
			if (!layout.IsFloating(active) && (main || !layout.Contains(active)))
			{
				active.clear();
				if (!main)
					VisitGroups(layout.Root, [&](const auto& group) {
						if (active.empty() && group.Active < group.Panels.size()) active = group.Panels[group.Active];
					});
				if (active.empty() && layout.FirstPanel().empty() && !layout.Floating.empty())
					active = layout.Floating.front().Panel;
			}
			for (auto& page : layout.Floating)
			{
				page.Group = key;
				page.Attached = true;
				page.GroupActive = page.Panel == active;
			}
		}

		// Validate against the final snapshot, not just live native windows.
		// A browser and its chosen group may each be waiting for restoration.
		bool PruneTargets(WorkspaceSnapshot& snapshot)
		{
			if (snapshot.Targets.empty()) return false;
			std::set<std::string> groups, pages;
			auto collect = [&](const auto& layout, const auto& key) {
				groups.insert("top:" + key);
				VisitGroups(layout.Root, [&](const auto& group) {
					if (!group.Panels.empty() && !group.GroupId.empty()) groups.insert(group.GroupId);
					pages.insert(group.Panels.begin(), group.Panels.end());
				});
				for (const auto& page : layout.Floating) pages.insert(page.Panel);
			};
			if (!snapshot.MainClosed) collect(snapshot.Main, std::string("main"));
			for (const auto& window : snapshot.Windows) collect(window.Layout, window.Key);
			const auto count = snapshot.Targets.size();
			for (auto it = snapshot.Targets.begin(); it != snapshot.Targets.end(); )
				if (!pages.count(it->first) || !groups.count(it->second)) it = snapshot.Targets.erase(it);
				else ++it;
			return count != snapshot.Targets.size();
		}

		void MoveMainTargets(std::map<std::string, std::string>& targets, const std::string& key)
		{
			for (auto& entry : targets)
				if (entry.second == "top:main") entry.second = "top:" + key;
		}
	}

	void EditorShell::QueueWindowRestore(std::vector<PendingFloatRestore> items)
	{
		// A deferred page has no live owner. Leaving it in Floating makes a
		// newly opened tool behave like a click on an already visible window.
		for (auto& item : items)
		{
			for (const auto& id : item.Panels)
			{
				if (item.Attached && !item.Layout.IsFloating(id))
				{
					if (const auto* page = m_Layout.FindFloat(id)) item.Layout.Floating.push_back(*page);
					else item.Layout.Floating.push_back({id, item.Rect, true, "main", id == item.Active});
				}
				m_Layout.CloseFloating(id);
			}
			if (item.Attached) continue;
			// v2 only stored a flat group, with no window identity or split tree.
			if (item.Key.empty()) item.Key = NextWorkspaceId("float:window");
			if (item.Layout.FirstPanel().empty() && item.Layout.Floating.empty())
			{
				item.Layout.Root.Panels = item.Panels;
				item.Layout.Activate(item.Active);
			}
			SyncSelection(item.Layout, item.Key, item.Active);
		}
		m_PendingFloatRestore = std::move(items);
		m_RestoreDismissed = false;
	}

	bool EditorShell::SaveWorkspaceSession(std::string& error)
	{
		if (m_SessionReadOnly) { error = "Workspace could not be safely replaced"; return false; }
		const bool mainClosed = Application::Get().IsMainWindowDormant();
		// Once the user opens a deferred page, its live location wins permanently,
		// even if it is closed again before this session ends.
		for (auto& item : m_PendingFloatRestore)
		{
			auto& pages = item.Panels;
			pages.erase(std::remove_if(pages.begin(), pages.end(), [&](const auto& id) {
				if (WorkspaceOf(id).empty() && !m_Layout.IsFloating(id)) return false;
				if (!item.Layout.CloseFloating(id) && !item.Attached) item.Layout.RemoveTab(id);
				return true;
			}), pages.end());
			// Closing the initial window closes its live pages only. Give
			// unanswered top tabs a stable auxiliary owner, once, so a later
			// restore neither revives the main window nor hides those tabs.
			if (mainClosed && item.Attached && !pages.empty())
			{
				item.Key = NextWorkspaceId("float:window");
				item.Attached = false;
				MoveMainTargets(m_BrowserTargets, item.Key);
			}
			if (!item.Attached) SyncSelection(item.Layout, item.Key, item.Active);
			else if (!item.Layout.IsFloating(item.Active)) item.Active.clear();
		}
		m_PendingFloatRestore.erase(std::remove_if(m_PendingFloatRestore.begin(), m_PendingFloatRestore.end(),
			[](const auto& item) { return item.Panels.empty(); }), m_PendingFloatRestore.end());
		EnsureWorkspaceGroups();
		CaptureDisplayPositions();
		WorkspaceSnapshot snapshot;
		snapshot.MainClosed = mainClosed;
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
			tree.Floating.erase(std::remove_if(tree.Floating.begin(), tree.Floating.end(),
				[&](const auto& page) { return !record(page.Panel); }), tree.Floating.end());
			tree.FloatMemory.erase(std::remove_if(tree.FloatMemory.begin(), tree.FloatMemory.end(),
				[&](const auto& page) { return DocumentOf(page.Panel).rfind("material-local:", 0) == 0; }),
				tree.FloatMemory.end());
			tree.ContentCollapsed &= tree.HasContentStrip();
		};
		auto appendWindow = [&](WorkspaceWindowSnapshot window) {
			clean(window.Layout);
			if (window.Layout.FirstPanel().empty() && window.Layout.Floating.empty()) return;
			SyncSelection(window.Layout, window.Key, window.Active);
			snapshot.Windows.push_back(std::move(window));
		};
		snapshot.Active = m_ActiveWindowTag;
		for (const auto& panel : m_AttachedPanels)
		{
			const auto* entry = m_Layout.FindFloat(panel);
			const auto rect = entry ? entry->Rect : FloatRectFor(panel);
			snapshot.Main.Floating.push_back({panel, rect, true, "main", panel == m_ActiveWindowTag});
		}
		for (const auto& host : m_FloatHosts)
		{
			if (!host || host->Empty() || host->IsHidden()) continue;
			WorkspaceWindowSnapshot window {host->Key(), host->ActivePanel(), host->Layout(), host->ScreenRect()};
			if (const auto* memory = m_WorkspaceDisplays.Find(host->Key())) window.Rect = memory->Current.Normal;
			appendWindow(std::move(window));
		}
		for (const auto& item : m_PendingFloatRestore)
		{
			if (item.Attached)
			{
				if (snapshot.Active.empty()) snapshot.Active = item.Active;
				for (const auto& id : item.Panels)
				{
					const auto* entry = item.Layout.FindFloat(id);
					snapshot.Main.Floating.push_back({id, entry ? entry->Rect : item.Rect, true, "main", id == snapshot.Active});
				}
				continue;
			}
			appendWindow({item.Key, item.Active, item.Layout, item.Rect});
		}
		clean(snapshot.Main);
		SyncSelection(snapshot.Main, "main", snapshot.Active);
		snapshot.Targets = m_BrowserTargets;
		PruneTargets(snapshot);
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
		path += ".v4";
		if (!WorkspaceStore::Save(path, snapshot, &error)) return false;
		// Only export the explicit test fixture when no v2 input was supplied.
		const auto* isolated = std::getenv("WLD_WUI_LAYOUT_PATH");
		if (isolated && *isolated && m_WriteLegacyFixture)
			return Wui::WuiLayoutStore::Save(m_LayoutPath, LayoutForSave(), &error);
		return true;
	}

	bool EditorShell::RestoreWorkspaceSession()
	{
		namespace fs = std::filesystem;
		// An unreadable primary or a surviving backup still belongs to this
		// version. Do not silently replace it with an older workspace.
		const auto present = [](const fs::path& path) {
			std::error_code ec;
			if (fs::exists(path, ec) || ec) return true;
			return fs::exists(fs::path(path).concat(".bak"), ec) || ec;
		};
		auto path = fs::path(m_LayoutPath).concat(".v4");
		if (!present(path))
		{
			path = fs::path(m_LayoutPath).concat(".v3");
			if (!present(path)) return false; // Let the existing v2 importer run.
		}
		std::error_code ec;
		WorkspaceSnapshot snapshot;
		std::string error;
		if (!WorkspaceStore::Load(path, &snapshot, &error))
		{
			m_SessionReadOnly = error.rfind("version", 0) == 0;
			if (!m_SessionReadOnly && path.extension() == ".v4" && fs::exists(path, ec))
			{
				auto backup = path;
				backup += ".invalid-" + std::to_string(std::chrono::system_clock::now().time_since_epoch().count());
				m_SessionReadOnly = !fs::copy_file(path, backup, ec);
			}
			m_Layout.Floating.clear();
			WLD_CORE_WARN("Workspace recovery: {0}", error);
			PushNotice(Wui::Tr("panel.workspace.invalid", "Could not load the workspace. The original file was preserved."));
			return true;
		}
		m_RestoringSession = true;
		m_NextWorkspaceId = std::max<uint64_t>(1, snapshot.NextId);
		if (!snapshot.Displays.empty() && !m_WorkspaceDisplays.Deserialize(snapshot.Displays))
			WLD_CORE_WARN("Display memory skipped: invalid data");
		bool skipped = !error.empty();
		std::set<std::string> restored, unavailable;
		auto prepare = [&](const auto& id) {
			auto found = snapshot.Sources.find(id);
			const auto& canonical = found == snapshot.Sources.end() ? id : found->second;
			if (canonical.rfind("docview#", 0) == 0 || canonical.rfind("material-local:", 0) == 0 ||
				unavailable.count(canonical)) return false;
			if (found != snapshot.Sources.end() && (id.rfind("docview#", 0) != 0 || m_PanelRegistry.count(id))) return false;
			if (!restored.count(canonical))
			{
				// Some dynamic editors can construct a placeholder for a missing
				// file. A saved tab should instead be skipped along with its views.
				if (const auto* spec = DynamicPanel(canonical); spec && !IsPluginPanelId(canonical))
				{
					Editor::AssetOpenTarget target;
					std::string reason;
					if (!ResolveEditorDocumentTarget(canonical.substr(std::strlen(spec->Prefix)), target, reason))
					{
						unavailable.insert(canonical);
						return false;
					}
				}
				if (!EnsurePanelInstance(canonical)) return false;
				auto* owner = FindEditorPanel(canonical);
				if (!owner) return false;
				const auto asset = snapshot.Assets.find(canonical);
				if (asset != snapshot.Assets.end() && !RestoreEditorDocumentAsset(*owner, asset->second))
				{
					unavailable.insert(canonical);
					return false;
				}
				restored.insert(canonical);
			}
			if (found == snapshot.Sources.end()) return true;
			auto* panel = FindEditorPanel(canonical);
			if (!panel) return false;
			auto view = CreateEditorDocumentView(*panel, id);
			if (!view) return false;
			m_PanelRegistry.emplace(id, std::move(view));
			m_ViewSources.emplace(id, canonical);
			return true;
		};
		auto validate = [&](Wui::DockLayout& layout, const std::string& key, std::string& active) {
			std::vector<std::string> ids;
			layout.AllPanels(&ids);
			for (const auto& id : ids) if (!prepare(id)) { layout.RemoveTab(id); skipped = true; }
			for (auto it = layout.Floating.begin(); it != layout.Floating.end(); )
			{
				if (!prepare(it->Panel)) skipped = true;
				else if (IsIndependentPanel(it->Panel)) { ++it; continue; }
				else
				{
					// A plugin or tool can change its registered form between
					// versions. Keep the instance in this window's workspace.
					const auto anchor = layout.FirstPanel();
					if (anchor.empty()) layout.Root.Panels.push_back(it->Panel);
					else layout.AddTab(it->Panel, anchor, Wui::DropZone::Center);
					skipped = true;
				}
				it = layout.Floating.erase(it);
			}
			layout.ContentCollapsed &= layout.HasContentStrip();
			SyncSelection(layout, key, active);
		};
		validate(snapshot.Main, "main", snapshot.Active);
		for (auto& item : snapshot.Windows) validate(item.Layout, item.Key, item.Active);
		snapshot.Windows.erase(std::remove_if(snapshot.Windows.begin(), snapshot.Windows.end(), [](const auto& item) {
			return item.Layout.FirstPanel().empty() && item.Layout.Floating.empty();
		}), snapshot.Windows.end());
		// An older session may already contain deferred main tabs behind
		// a dormant initial window. Give them the same migration as above.
		if (snapshot.MainClosed && !snapshot.Main.Floating.empty())
		{
			WorkspaceWindowSnapshot extra;
			do { extra.Key = NextWorkspaceId("float:window"); }
			while (std::any_of(snapshot.Windows.begin(), snapshot.Windows.end(),
				[&](const auto& item) { return item.Key == extra.Key; }));
			extra.Rect = snapshot.Main.Floating.front().Rect;
			extra.Active.swap(snapshot.Active);
			extra.Layout.Floating.swap(snapshot.Main.Floating);
			SyncSelection(extra.Layout, extra.Key, extra.Active);
			MoveMainTargets(snapshot.Targets, extra.Key);
			snapshot.Windows.push_back(std::move(extra));
		}
		skipped |= PruneTargets(snapshot);
		std::vector<PendingFloatRestore> pending;
		PendingFloatRestore attached;
		attached.Attached = true;
		attached.Key = "main";
		attached.Active = snapshot.Active;
		for (const auto& entry : snapshot.Main.Floating)
		{
			attached.Panels.push_back(entry.Panel);
			attached.Rect = entry.Rect;
		}
		if (!attached.Panels.empty()) pending.push_back(std::move(attached));
		for (auto& item : snapshot.Windows)
		{
			PendingFloatRestore next;
			item.Layout.AllPanels(&next.Panels);
			for (const auto& entry : item.Layout.Floating) next.Panels.push_back(entry.Panel);
			next.Key = item.Key;
			next.Rect = item.Rect;
			next.Active = item.Active;
			next.Layout = std::move(item.Layout);
			pending.push_back(std::move(next));
		}
		if (pending.empty() && snapshot.Main.FirstPanel().empty())
		{
			m_Layout.Floating.clear();
			m_RestoringSession = false;
			PushNotice(Wui::Tr("workspace.partial", "Some pages could not be restored. Check assets and plug-ins."));
			return true;
		}
		auto fallback = m_Layout;
		m_Layout = std::move(snapshot.Main);
		m_LastFloatRects.clear();
		for (const auto& entry : m_Layout.FloatMemory) m_LastFloatRects[entry.Panel] = VisibleWindowRect(entry.Rect);
		// The main layout also tracks native placement for every auxiliary
		// page. Only the owning window's copy describes its actual top strip.
		for (const auto& item : pending)
		{
			if (item.Attached) continue;
			for (const auto& page : item.Panels)
				m_Layout.Floating.push_back({page, item.Rect, false, item.Key, item.Active == page});
		}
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
}
