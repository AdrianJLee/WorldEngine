#include "EditorShell_Internal.h"

namespace World
{
	namespace
	{
		// Every page of the chooser uses the same WUI popup. Keep its navigation
		// local to the host rather than to a panel that can migrate between hosts.
		enum class MenuLevel { Tab, Window, Tools, Merge, Targets, Destinations, Slots, Dock };

		struct MenuLocation
		{
			MenuLevel Level;
			bool Copy = false;
			std::string Destination;
			int Page = 0;
			Wui::WuiId Focus = 0;
		};

		struct MenuWindow
		{
			std::string Key;
			std::vector<std::string> Top;
			using Group = std::tuple<std::string, std::vector<std::string>, size_t>;
			std::vector<Group> Groups;

			void Collect(const Wui::DockNode& node)
			{
				if (node.IsTabs())
				{
					if (!node.Panels.empty()) Groups.emplace_back(node.GroupId, node.Panels, node.Active);
					return;
				}
				for (const auto& child : node.Children) Collect(child);
			}
		};

		struct MenuState
		{
			std::vector<MenuWindow> Windows;
			std::map<std::string, std::string> Stamps;
			std::vector<MenuLocation> Path;
			Wui::WuiId ReturnFocus = 0;
			bool FocusRow = false;
		};

		MenuState& WindowMenuState(Wui::WuiContext& ctx)
		{
			const auto scope = ctx.BindingScope();
			ctx.SetBindingScope(0);
			auto& state = ctx.Persist<MenuState>(Wui::HashId("workspace.menu.navigation"), {});
			ctx.SetBindingScope(scope);
			return state;
		}

		bool BrowserTab(const std::string& panel)
		{
			return panel == "content_browser" || panel.rfind("content_browser#", 0) == 0;
		}

		struct MenuRow
		{
			Wui::WuiId Id;
			std::string Label;
			std::optional<MenuLocation> Next;
			std::function<bool()> Run;
			std::optional<bool> Checked;
		};
	}

	void EditorShell::OpenWorkspaceMenu(Wui::WuiContext& ctx, const std::string& panel, bool keyboard)
	{
		const auto key = ctx.WindowKey();
		const auto popup = Wui::HashId("workspace.menu");
		if (WorkspaceInputBlocked() || !WorkspaceNativeWindow(key) || ctx.Modal() ||
			(keyboard && (ctx.IsTextInputActive() || Wui::WuiTextFocus::Get().BlocksShortcuts())) ||
			(!panel.empty() && WorkspaceOf(panel) != key)) return;
		if (!keyboard && !panel.empty() && !BrowserTab(panel))
		{
			ctx.ClosePopup(popup);
			return;
		}
		auto& state = WindowMenuState(ctx);
		state = {};
		state.Path.push_back({panel.empty() ? MenuLevel::Window : MenuLevel::Tab});
		state.ReturnFocus = ctx.Focus();
		state.FocusRow = keyboard;
		const auto* host = WorkspaceHost(key);
		m_WorkspaceMenuGeneration = host ? host->Generation() : 1;
		m_WorkspaceMenuKeyboard = keyboard;
		m_WorkspaceMenuWindow = key;
		m_WorkspaceMenuPanel = panel;
		// The bar supplies the release point or the focused tab's lower edge.
		m_WorkspaceMenuPos = ctx.Input().MousePos;
		ctx.OpenPopup(popup);
	}

	void EditorShell::DrawWorkspaceMenu(Wui::WuiContext& ctx)
	{
		const auto popup = Wui::HashId("workspace.menu");
		if (!ctx.IsPopupOpen(popup)) return;
		const auto key = ctx.WindowKey();
		const auto page = m_WorkspaceMenuPanel;
		auto& state = WindowMenuState(ctx);
		if (key != m_WorkspaceMenuWindow || state.Path.empty() ||
			!MatchesWindowGeneration(key, std::to_string(m_WorkspaceMenuGeneration)) ||
			(!page.empty() && WorkspaceOf(page) != key) || WorkspaceInputBlocked())
		{
			ctx.ClosePopup(popup);
			return;
		}

		// A label being pressed must keep referring to the same window, group,
		// tab and neighbours through release and the deferred frame-end action.
		const auto stamps = [this] {
			std::map<std::string, std::string> result;
			if (WorkspaceNativeWindow("main")) result.emplace("main", WorkspaceStamp("main"));
			for (const auto& host : m_FloatHosts)
				if (host && !host->IsHidden() && !host->Empty() && host->NativeWindow())
					result.emplace(host->Key(), WorkspaceStamp(host->Key()));
			return result;
		};
		if (state.Windows.empty())
		{
			state.Stamps = stamps();
			if (WorkspaceNativeWindow("main"))
			{
				MenuWindow main {"main", m_AttachedPanels};
				main.Collect(m_Layout.Root);
				state.Windows.push_back(std::move(main));
			}
			for (const auto& host : m_FloatHosts)
			{
				if (!host || host->IsHidden() || host->Empty() || !host->NativeWindow()) continue;
				MenuWindow window {host->Key()};
				for (const auto& tab : host->Layout().Floating) window.Top.push_back(tab.Panel);
				window.Collect(host->Layout().Root);
				state.Windows.push_back(std::move(window));
			}
		}
		else if (state.Stamps != stamps())
		{
			ctx.ClosePopup(popup);
			PushNotice(Wui::Tr("workspace.failed", "The workspace changed. Choose the destination again."));
			return;
		}

		auto& location = state.Path.back();
		const bool copy = location.Copy;
		std::vector<MenuRow> rows;
		auto branch = [&](const std::string& id, std::string label, MenuLevel level,
			bool duplicate = false, const std::string& destination = {}) {
			rows.push_back({Wui::HashId(id.c_str()), std::move(label), MenuLocation{level, duplicate, destination}, {}, {}});
		};
		auto command = [&](const std::string& id, std::string label, std::string op,
			std::string source = {}, std::string destination = {}, std::optional<bool> checked = {}) {
			rows.push_back({Wui::HashId(id.c_str()), std::move(label), {},
				[this, op, source, destination] { return WorkspaceCommand(op, source, destination); }, checked});
		};
		auto place = [&](const std::string& id, std::string label, const std::string& target,
			const std::string& anchor = {}, bool after = false) {
			rows.push_back({Wui::HashId(id.c_str()), std::move(label), {},
				[this, page, target, anchor, after, copy] { return PlaceWorkspaceTab(page, target, anchor, after, copy); }, {}});
		};
		auto windowName = [&](const MenuWindow& window) {
			if (window.Key == "main") return Wui::Tr("workspace.initial", "Initial workspace window");
			const auto number = std::to_string(&window - state.Windows.data() + 1);
			const auto title = PanelTitle(WorkspaceHost(window.Key)->ActivePanel());
			return Wui::TrFormat("workspace.window_name", "Window {number} · {title}", {{"number", number}, {"title", title}});
		};

		switch (location.Level)
		{
		case MenuLevel::Tab:
			if (BrowserTab(page))
				branch("workspace.list.target", Wui::Tr("workspace.target", "Open assets in…"), MenuLevel::Targets);
			if (m_WorkspaceMenuKeyboard)
			{
				branch("workspace.list.move", Wui::Tr("workspace.move", "Move tab to…"), MenuLevel::Destinations);
				if (CanDuplicateWorkspacePage(page))
					branch("workspace.list.copy", IsIndependentPanel(page)
						? Wui::Tr("workspace.copy_view", "Open another view in…")
						: Wui::Tr("workspace.copy_tool", "Open another instance in…"), MenuLevel::Destinations, true);
				branch("workspace.list.window", Wui::Tr("workspace.window_actions", "This window…"), MenuLevel::Window);
				command("workspace.close", Wui::Tr("workspace.close", "Close tab"), "close", page);
			}
			break;
		case MenuLevel::Window:
			branch("workspace.list.tools", Wui::Tr("workspace.tools", "Add tool…"), MenuLevel::Tools);
			command("workspace.new-window", Wui::Tr("workspace.new_window", "New workspace window"), "new-window");
			if (state.Windows.size() > 1)
				branch("workspace.list.merge", Wui::Tr("workspace.merge", "Merge into another window, keeping splits…"), MenuLevel::Merge);
			command("workspace.restore", Wui::Tr("workspace.restore", "Restore display positions"), "restore");
			if (m_WorkspaceMenuKeyboard)
				command("workspace.close-window", Wui::Tr("workspace.close_window", "Close this window"), "close-window", key);
			command("workspace.exit", Wui::Tr("workspace.exit", "Exit project"), "exit");
			break;
		case MenuLevel::Tools:
			for (const auto* tool : {"view", "content_browser", "properties", "hierarchy", "workspace_log"})
				command("workspace.tool." + std::string(tool), PanelTitle(tool), "tool", tool, "top:" + key);
			break;
		case MenuLevel::Merge:
			for (const auto& window : state.Windows)
				if (window.Key != key) command("workspace.merge." + window.Key, windowName(window), "merge", key, window.Key);
			break;
		case MenuLevel::Targets:
		case MenuLevel::Destinations:
		{
			const bool setting = location.Level == MenuLevel::Targets;
			const auto selected = m_BrowserTargets.find(page);
			const auto current = selected == m_BrowserTargets.end() ? std::string{} : selected->second;
			if (setting)
				command("workspace.target.follow", Wui::Tr("workspace.follow", "Follow this browser"), "target", page, {}, current.empty());
			else
				command("workspace.destination.new", Wui::Tr("workspace.destination.new", "New window"),
					copy ? "view-window" : "detach", page);
			for (const auto& window : state.Windows)
			{
				const auto name = windowName(window) + " · ";
				const auto top = "top:" + window.Key;
				const auto label = name + Wui::Tr("workspace.top_bar", "Tab bar");
				if (setting)
					command("workspace.target." + top, label, "target", page, top, current == top);
				else if (!IsIndependentPanel(page))
					place("workspace.destination." + top, name + Wui::Tr("workspace.workspace", "Workspace"), window.Key);
				else if (window.Top.empty())
					place("workspace.destination." + top, label, window.Key);
				else if (copy || window.Top.size() > 1 || window.Top.front() != page)
					branch("workspace.destination." + top, label + "…", MenuLevel::Slots, copy, window.Key);
				for (const auto& [group, tabs, active] : window.Groups)
				{
					if (group.empty() || active >= tabs.size()) continue;
					auto anchor = tabs[active];
					if (!setting && !copy && anchor == page)
					{
						if (tabs.size() == 1) continue;
						anchor = tabs[active == 0 ? 1 : active - 1];
					}
					const auto groupName = name + Wui::Tr("workspace.group", "Group") + " " +
						group.substr(group.find('#') + 1) + " · " + PanelTitle(anchor);
					if (setting)
						command("workspace.target." + group, groupName, "target", page, group, current == group);
					else
						branch("workspace.destination." + group, groupName + "…", MenuLevel::Dock, copy, anchor);
				}
			}
			break;
		}
		case MenuLevel::Slots:
			for (const auto& window : state.Windows)
			{
				if (location.Destination != window.Key) continue;
				bool first = true;
				for (const auto& anchor : window.Top)
				{
					if (!copy && anchor == page) continue;
					const auto title = PanelTitle(anchor);
					if (first)
						place("workspace.before." + anchor, Wui::TrFormat("workspace.before", "Before {title}", {{"title", title}}),
							window.Key, anchor);
					first = false;
					place("workspace.after." + anchor, Wui::TrFormat("workspace.after", "After {title}", {{"title", title}}),
						window.Key, anchor, true);
				}
			}
			break;
		case MenuLevel::Dock:
		{
			auto dock = [&](const std::string& zone, const std::string& label) {
				command("workspace.dock." + zone, label, copy ? (zone == "move" ? "new-view" : "view-" + zone) : zone,
					page, location.Destination);
			};
			dock("move", Wui::Tr("workspace.center", "In this group"));
			dock("left", Wui::Tr("workspace.split_left", "Split left"));
			dock("right", Wui::Tr("workspace.split_right", "Split right"));
			dock("top", Wui::Tr("workspace.split_top", "Split above"));
			dock("bottom", Wui::Tr("workspace.split_bottom", "Split below"));
			break;
		}
		}

		const bool canBack = state.Path.size() > 1;
		if (rows.empty() && !canBack) { ctx.ClosePopup(popup); return; }
		const auto viewport = ctx.ViewportSize();
		if (viewport.x < 24.f || viewport.y < 32.f) { ctx.ClosePopup(popup); return; }
		constexpr float rowHeight = 24.f;
		const int available = std::max(3, static_cast<int>((viewport.y - 16.f) / rowHeight) - int(canBack));
		const int count = static_cast<int>(rows.size());
		const int capacity = count > available ? available - 2 : available;
		const int lastPage = std::max(0, count - 1) / capacity;
		location.Page = std::clamp(location.Page, 0, lastPage);
		auto turn = [&](int delta) {
			location.Page = std::clamp(location.Page + delta, 0, lastPage);
			state.FocusRow = true;
			location.Focus = 0;
		};
		auto back = [&] {
			state.Path.pop_back();
			state.FocusRow = true;
		};
		if (ctx.WasKeyTriggered(KeyCodes::PageUp)) turn(-1);
		if (ctx.WasKeyTriggered(KeyCodes::PageDown)) turn(1);
		const int start = location.Page * capacity;
		const int end = std::min(start + capacity, count);
		const auto previous = ctx.PanelId();
		ctx.SetPanelId(page.empty() ? key : page);
		Wui::WuiRect rect;
		const MenuRow* picked = nullptr;
		bool goBack = canBack && (ctx.WasKeyPressed(KeyCodes::Left) || ctx.WasKeyPressed(KeyCodes::Backspace));
		int step = 0;
		if (Wui::BeginContextMenu(ctx, popup, m_WorkspaceMenuPos, std::min(272.f, viewport.x - 8.f),
			end - start + int(canBack) + (lastPage ? 2 : 0), &rect, m_Theme))
		{
			if (state.FocusRow)
			{
				ctx.SetFocus(location.Focus ? location.Focus : count ? rows[start].Id : Wui::HashId("workspace.back"));
				state.FocusRow = false;
			}
			auto bounds = [&] { return Wui::ContextMenuNextItem(ctx, rowHeight); };
			if (canBack)
				goBack |= Wui::ContextMenuItem(ctx, Wui::HashId("workspace.back"), bounds(), Wui::Tr("workspace.back", "‹ Back"), m_Theme);
			if (lastPage && Wui::ContextMenuItem(ctx, Wui::HashId("workspace.prev"), bounds(),
				Wui::Tr("workspace.prev", "Previous page"), m_Theme, location.Page > 0)) step = -1;
			for (int i = start; i < end; ++i)
			{
				const auto& row = rows[i];
				const auto area = bounds();
				const bool clicked = row.Checked
					? Wui::ContextMenuToggleItem(ctx, row.Id, area, row.Label, *row.Checked, m_Theme)
					: Wui::ContextMenuItem(ctx, row.Id, area, row.Label, m_Theme);
				if (clicked || (row.Next && ctx.Focus() == row.Id && ctx.WasKeyPressed(KeyCodes::Right))) picked = &row;
			}
			if (lastPage && Wui::ContextMenuItem(ctx, Wui::HashId("workspace.next"), bounds(),
				Wui::Tr("workspace.next", "Next page"), m_Theme, location.Page < lastPage)) step = 1;
			Wui::EndContextMenu(ctx, popup, rect, m_Theme);
		}
		ctx.SetPanelId(previous);
		if (!ctx.IsPopupOpen(popup))
		{
			if (m_WorkspaceMenuKeyboard && ctx.WasKeyPressed(KeyCodes::Escape)) ctx.SetFocus(state.ReturnFocus);
			return;
		}
		if (goBack) { back(); return; }
		if (step) { turn(step); return; }
		if (!picked) return;
		if (picked->Next)
		{
			location.Focus = picked->Id;
			state.Path.push_back(*picked->Next);
			state.FocusRow = true;
			return;
		}
		ctx.ClosePopup(popup);
		m_WorkspaceActions.push_back([this, stamps, snapshot = state.Stamps, run = picked->Run, key, page] {
			if (WorkspaceInputBlocked() || (!page.empty() && WorkspaceOf(page) != key) ||
				snapshot != stamps() || !run())
				PushNotice(Wui::Tr("workspace.failed", "The workspace changed. Choose the destination again."));
		});
	}
}
