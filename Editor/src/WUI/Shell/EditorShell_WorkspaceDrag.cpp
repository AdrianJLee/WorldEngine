#include "EditorShell_Internal.h"

#include <cmath>

namespace World
{
	namespace
	{
		using PointerEvent = Wui::WuiEventKind;
		using Rect = Wui::WuiRect;

		bool BareDesktop(POINT point)
		{
			if (!MonitorFromPoint(point, MONITOR_DEFAULTTONULL)) return false;
			const auto hit = WindowFromPoint(point);
			if (!hit || hit == GetDesktopWindow()) return true;
			const auto root = GetAncestor(hit, GA_ROOT);
			wchar_t name[64] {};
			GetClassNameW(root, name, 64);
			return root == GetShellWindow() || wcscmp(name, L"Progman") == 0 || wcscmp(name, L"WorkerW") == 0;
		}

		Rect DetachTarget(const glm::vec2& size)
		{
			return {std::max(0.f, (size.x - 40.f) * .5f), std::max(0.f, (size.y - 32.f) * .5f), 40, 32};
		}

		void AppendNode(std::string& stamp, const Wui::DockNode& node)
		{
			if (!node.IsTabs())
			{
				stamp += node.Direction == Wui::WuiDirection::Row ? '(' : '[';
				stamp += std::to_string(node.Ratio);
				for (const auto& child : node.Children) AppendNode(stamp, child);
				stamp += ')';
				return;
			}
			stamp += '{' + node.GroupId + ':' + std::to_string(node.Active);
			for (const auto& id : node.Panels) stamp += '|' + std::to_string(id.size()) + ':' + id;
			stamp += '}';
		}

		std::string Geometry(Window* native)
		{
			if (!native) return {};
			const auto hwnd = static_cast<HWND>(native->GetPlatformWindowHandle());
			RECT client {};
			POINT position {};
			if (!GetClientRect(hwnd, &client) || !ClientToScreen(hwnd, &position)) return {};
			return "@" + std::to_string(reinterpret_cast<uintptr_t>(hwnd)) + ":" + std::to_string(position.x) +
				":" + std::to_string(position.y) + ":" + std::to_string(client.right) + ":" +
				std::to_string(client.bottom) + ":" + std::to_string(Wui::WindowUiScale(hwnd));
		}

		bool Usable(Window* native)
		{
			return native && native->CanPresent() && !native->ShouldClose() && !native->IsMinimized();
		}
	}

	// Derived from layout identity, not mutable node addresses or a global
	// frame number. Moving a caption must not invalidate its own transaction.
	std::string EditorShell::WorkspaceStamp(const std::string& key) const
	{
		auto* native = WorkspaceNativeWindow(key);
		if (!native) return {};
		auto* host = WorkspaceHost(key);
		const auto& layout = host ? host->Layout() : m_Layout;
		std::string out = std::to_string(host ? host->Generation() : 1);
		out += layout.ContentCollapsed ? '-' : '+';
		AppendNode(out, layout.Root);
		auto tab = [&](const std::string& id) { out += '|' + std::to_string(id.size()) + ':' + id; };
		if (host)
		{
			for (const auto& page : layout.Floating) tab(page.Panel);
			tab(host->ActivePanel());
		}
		else
		{
			for (const auto& page : m_AttachedPanels) tab(page);
			tab(m_ActiveWindowTag);
		}
		return out;
	}

	void EditorShell::BeginStripFrame()
	{
		m_PresentedStrips.swap(m_Strips);
		m_Strips.clear();
		m_PresentedStamps.clear();
		// The main surface presents after drawing the auxiliaries. A failed
		// present must not publish either its tab strip or that frame's groups.
		for (auto it = m_PresentedStrips.begin(); it != m_PresentedStrips.end(); )
		{
			const auto& key = it->first;
			const auto stamp = WorkspaceStamp(key) + Geometry(WorkspaceNativeWindow(key));
			auto* host = WorkspaceHost(key);
			const auto* context = host ? &host->Context() : m_Ctx;
			if (!context || stamp.empty() || m_StripStamps.at(key) != stamp + "/" + std::to_string(context->PresentedFrame()))
				it = m_PresentedStrips.erase(it);
			else
			{
				m_PresentedStamps.emplace(key, stamp);
				++it;
			}
		}
		m_StripStamps.clear();
	}

	void EditorShell::RegisterWorkspaceStrip(Wui::WuiContext& ctx, const Rect& rect,
		const std::vector<std::pair<std::string, Rect>>& tabs)
	{
		const auto& key = ctx.WindowKey();
		auto* native = WorkspaceNativeWindow(key);
		if (!Usable(native)) return;
		auto* host = WorkspaceHost(key);
		m_Strips[key] = {key, host ? host->Generation() : 1, native->GetPlatformWindowHandle(), rect, tabs};
		m_StripStamps[key] = WorkspaceStamp(key) + Geometry(native) + "/" + std::to_string(ctx.Frame());
	}

	void EditorShell::DragWorkspaceCaption(Wui::WuiContext& ctx, const glm::vec2& press)
	{
		const auto origin = ctx.WindowKey();
		auto* native = WorkspaceNativeWindow(origin);
		if (!Usable(native) || WorkspaceInputBlocked() || ctx.HasOpenPopup() || ctx.IsDragActive(nullptr)) return;
		std::vector<WorkspaceNativeStrip> targets;
		for (const auto& [key, strip] : m_PresentedStrips)
		{
			if (origin == key || !Usable(WorkspaceNativeWindow(key)) || m_PresentedStamps.at(key) != WorkspaceStamp(key) + Geometry(WorkspaceNativeWindow(key))) continue;
			auto* host = WorkspaceHost(key);
			auto* target = host ? &host->Context() : m_Ctx;
			if (target && !target->Modal() && !target->HasOpenPopup()) targets.push_back(strip);
		}
		std::vector<std::string> pages;
		if (auto* host = WorkspaceHost(origin)) pages = host->Panels();
		else
		{
			m_Layout.AllPanels(&pages);
			pages.insert(pages.end(), m_AttachedPanels.begin(), m_AttachedPanels.end());
		}
		const auto count = std::count_if(pages.begin(), pages.end(), [this](const auto& id) { return IsIndependentPanel(id); });
		const auto tools = std::to_string(pages.size() - count);
		const auto hint = count ? Wui::TrFormat("workspace.drag.tabs", "Tabs to insert · {0}    Workspace tools · {1}",
			{{"0", std::to_string(count)}, {"1", tools}}) :
			Wui::TrFormat("workspace.drag.tools", "Workspace tools · {0}", {{"0", tools}});
		const auto stamp = WorkspaceStamp(origin);
		float scale = Wui::WindowUiScale(native->GetPlatformWindowHandle());
		for (const auto& ev : ctx.Input().Events)
			if (ev.Kind == PointerEvent::PointerDown && !ev.Code && ev.Position == press && ev.Scale > 0) scale = ev.Scale;
		const auto hit = DragWorkspaceWindow(*native, targets, hint, press * scale);
		if (hit.Key.empty()) return;
		m_WorkspaceActions.push_back([this, origin, stamp, hit, dest = m_PresentedStamps.at(hit.Key)] {
			WorkspaceLanding drop;
			drop.Type = WorkspaceLanding::Kind::Strip;
			drop.Window = hit.Key;
			drop.Anchor = hit.Anchor;
			drop.After = hit.After;
			auto* target = WorkspaceHost(hit.Key);
			auto* context = target ? &target->Context() : m_Ctx;
			if (WorkspaceInputBlocked() || !context || context->HasOpenPopup() ||
				!Usable(WorkspaceNativeWindow(origin)) || !Usable(WorkspaceNativeWindow(hit.Key)) ||
				!MatchesWindowGeneration(hit.Key, std::to_string(hit.Generation)) ||
				WorkspaceStamp(origin) != stamp || WorkspaceStamp(hit.Key) + Geometry(WorkspaceNativeWindow(hit.Key)) != dest || !TransferWorkspace(origin, drop, true))
				PushNotice(Wui::Tr("workspace.drag.cancelled", "Layout changed. Drag cancelled."));
		});
	}

	void EditorShell::BeginWorkspaceDrag(Wui::WuiContext& ctx, const std::string& panel, bool started, const glm::vec2& press)
	{
		const auto& key = ctx.WindowKey();
		auto* native = WorkspaceNativeWindow(key);
		if (!Usable(native) || WorkspaceOf(panel) != key || WorkspaceInputBlocked() || ctx.HasOpenPopup() ||
			ctx.IsDragActive(nullptr) || m_DragSplitNode || !m_DragPanel.empty()) return;
		m_DragView = panel;
		m_DragOrigin = key;
		m_DragAnchor = press;
		m_DragStarted = started;
		m_DragCopy = ctx.Input().Ctrl;
		m_DragFrame = ctx.Frame();
		m_DragMount = ctx.Mount();
		m_DragScale = Wui::WindowUiScale(native->GetPlatformWindowHandle());
		for (const auto& ev : ctx.Input().Events)
			if (ev.Kind == PointerEvent::PointerDown && !ev.Code && ev.Position == press)
			{
				m_DragCopy = ev.Ctrl;
				if (ev.Scale > 0) m_DragScale = ev.Scale;
			}
		auto* host = WorkspaceHost(key);
		m_DragSourceGeneration = host ? host->Generation() : 1;
		m_DragSourceStamp = WorkspaceStamp(key) + Geometry(native);
		m_DragWindowStamps = m_PresentedStamps;
		m_DragWindowStamps[key] = m_DragSourceStamp;
	}

	void EditorShell::ResetWorkspaceDrag()
	{
		m_DragView.clear();
		m_DragOrigin.clear();
		m_DropWindow.clear();
		m_DragHint.clear();
		m_DragStarted = m_DragCopy = false;
		m_DragWindowStamps.clear();
		m_WorkspacePreview = {};
		m_DetachButton = {};
	}

	void EditorShell::UpdateWorkspaceDrag(Wui::WuiContext& ctx)
	{
		if (m_DragView.empty() || m_DragOrigin != ctx.WindowKey()) return;
		const auto& input = ctx.Input();
		auto* native = WorkspaceNativeWindow(m_DragOrigin);
		if (!Usable(native) || m_DragMount != ctx.Mount() || WorkspaceOf(m_DragView) != m_DragOrigin ||
			WorkspaceStamp(m_DragOrigin) + Geometry(native) != m_DragSourceStamp || ctx.WasKeyPressed(KeyCodes::Escape) ||
			WorkspaceModalOpen() || ctx.Modal() || ctx.HasOpenPopup() || !m_PanelModalOwner.empty() ||
			ctx.IsDragActive(nullptr) || (!input.MouseDown[0] && !input.MouseReleased[0]))
		{ ResetWorkspaceDrag(); return; }

		// Only motion after this press and through its first up belongs to
		// the gesture. A later move in the same frame must not change the drop.
		glm::vec2 point = input.MousePos;
		float scale = Wui::WindowUiScale(native->GetPlatformWindowHandle());
		bool held = m_DragFrame != ctx.Frame(), released = false;
		auto sample = [&](glm::vec2 p, float factor) {
			point = p;
			if (factor > 0) scale = factor;
			const auto d = point * scale - m_DragAnchor * m_DragScale;
			m_DragStarted |= glm::dot(d, d) >= 16.f * m_DragScale * m_DragScale;
		};
		for (const auto& ev : input.Events)
		{
			if (!ev.Code && ev.Kind == PointerEvent::PointerDown && !held && ev.Position == m_DragAnchor)
			{ held = true; continue; }
			if (!held) continue;
			if (ev.Kind == PointerEvent::PointerCancel && !ev.Code) { ResetWorkspaceDrag(); return; }
			if (ev.Kind == PointerEvent::PointerMove) sample(ev.Position, ev.Scale);
			if (ev.Kind == PointerEvent::PointerUp && !ev.Code) { sample(ev.Position, ev.Scale); released = true; break; }
		}
		if (!released)
		{
			sample(input.MousePos, scale);
			released = input.Events.empty() && input.MouseReleased[0];
			if (!released && !input.MouseDown[0]) { ResetWorkspaceDrag(); return; }
		}
		if (!m_DragStarted) { if (released) ResetWorkspaceDrag(); return; }
		WorkspaceLanding drop;
		using Kind = WorkspaceLanding::Kind;
		using Zone = Wui::DropZone;
		m_DropWindow.clear();
		m_WorkspacePreview = {};
		m_DragHint.clear();
		m_DetachButton = DetachTarget(input.ViewportSize);
		const bool blocked = m_DragCopy && !CanDuplicateWorkspacePage(m_DragView);
		const bool doc = IsIndependentPanel(m_DragView);
		POINT screen {static_cast<LONG>(std::lround(point.x * scale)), static_cast<LONG>(std::lround(point.y * scale))};
		if (!ClientToScreen(static_cast<HWND>(native->GetPlatformWindowHandle()), &screen)) { ResetWorkspaceDrag(); return; }
		const auto key = PanelWindowAtScreen(static_cast<float>(screen.x), static_cast<float>(screen.y));
		const auto locked = m_DragWindowStamps.find(key);
		auto* target = WorkspaceNativeWindow(key);
		auto* host = WorkspaceHost(key);
		auto* surface = host ? &host->Context() : m_Ctx;
		const auto strip = m_PresentedStrips.find(key);
		const bool detach = key == m_DragOrigin && m_DetachButton.Contains(point);
		if (blocked)
		{
			m_DropWindow = m_DragOrigin;
			m_DragHint = Wui::Tr("workspace.drag.unsupported", "This page cannot be duplicated");
		}
		else if (detach || (key.empty() && BareDesktop(screen)))
		{
			drop.Type = Kind::Desktop;
			drop.Bounds = FloatRectFor(m_DragView);
			drop.Bounds.X = screen.x - 64 * scale;
			drop.Bounds.Y = screen.y - 12 * scale;
			m_DropWindow = m_DragOrigin;
			m_DragHint = Wui::Tr("workspace.drag.detach", "Move to new window");
		}
		else if (Usable(target) && locked != m_DragWindowStamps.end() && locked->second == WorkspaceStamp(key) + Geometry(target) &&
			strip != m_PresentedStrips.end() && m_PresentedStamps.at(key) == locked->second &&
			surface && !surface->Modal() && !surface->HasOpenPopup())
		{
			const auto hwnd = static_cast<HWND>(target->GetPlatformWindowHandle());
			POINT pixel = screen;
			if (!ScreenToClient(hwnd, &pixel) || SendMessageW(hwnd, WM_NCHITTEST, 0, MAKELPARAM(screen.x, screen.y)) != HTCLIENT)
			{
				if (released) ResetWorkspaceDrag();
				return;
			}
			const auto local = glm::vec2(pixel.x, pixel.y) / Wui::WindowUiScale(hwnd);
			const auto& bar = strip->second;
			drop.Window = key;
			if (bar.Rect.W > 0 && bar.Rect.Contains(local))
			{
				drop.Type = Kind::Strip;
				float seam = bar.Rect.X;
				for (const auto& [page, tab] : bar.Tabs)
				{
					if (tab.W <= 0 || (!m_DragCopy && page == m_DragView)) continue;
					drop.Anchor = page;
					drop.After = local.x >= tab.X + tab.W * .5f;
					seam = drop.After ? tab.X + tab.W : tab.X;
					if (local.x < tab.X + tab.W) break;
				}
				// With only the moving tab visible, there is no new gap to
				// resolve. Appending would silently jump past hidden neighbours.
				if (!m_DragCopy && key == m_DragOrigin && drop.Anchor.empty() &&
					std::any_of(bar.Tabs.begin(), bar.Tabs.end(), [&](const auto& tab) { return tab.first == m_DragView; }))
				{
					if (released) ResetWorkspaceDrag();
					return;
				}
				if (!doc) drop.Anchor.clear();
				m_WorkspacePreview = doc ? Rect{seam - 2, bar.Rect.Y + 2, 4, bar.Rect.H - 4} : bar.Rect;
				m_DragHint = doc ? Wui::Tr("workspace.drag.attach", "Insert on tab bar") :
					Wui::Tr("workspace.drag.tool", "Return to workspace");
			}
			else if (local.y >= bar.Rect.Y + bar.Rect.H)
			{
				for (const auto& hit : m_PreviousDockHits)
				{
					if (hit.Window != key || !hit.Rect.Contains(local) || hit.Rect.W <= 0 || hit.Rect.H <= 0) continue;
					auto& r = m_WorkspacePreview;
					r = hit.Rect;
					drop.Type = Kind::Group;
					drop.Anchor = hit.Panel;
					const auto x = (local.x - r.X) / r.W, y = (local.y - r.Y) / r.H;
					if (r.H <= 28)
					{
						drop.AtTab = true;
						drop.After = x >= .5f;
						r.X += (drop.After ? r.W : 0) - 2;
						r.W = 4;
					}
					else if (x < .25f) { drop.Zone = Zone::Left; r.W *= .5f; }
					else if (x > .75f) { drop.Zone = Zone::Right; r.W *= .5f; r.X += r.W; }
					else if (y < .25f) { drop.Zone = Zone::Top; r.H *= .5f; }
					else if (y > .75f) { drop.Zone = Zone::Bottom; r.H *= .5f; r.Y += r.H; }
					if (!m_DragCopy && drop.Anchor == m_DragView)
					{
						// Dragging the selected page to its own edge splits it
						// from its siblings. Anchor the surviving group, not the
						// page that will have been removed by the transaction.
						const auto& layout = host ? host->Layout() : m_Layout;
						drop.Anchor = drop.Zone == Zone::Center ? std::string{} : layout.FindSibling(m_DragView);
						if (drop.Anchor.empty()) { drop.Type = Kind::None; r = {}; }
					}
					break;
				}
			}
			if (drop.Type != Kind::None) m_DropWindow = key;
		}
		if (m_DragCopy && !blocked)
			m_DragHint = "+ " + (doc ? Wui::Tr("workspace.drag.copy", "New view") :
				Wui::Tr("workspace.drag.instance", "New tool instance"));
		if (!released) return;
		if (drop.Type != Kind::None)
		{
			m_WorkspaceActions.push_back([this, drop, page = m_DragView, origin = m_DragOrigin, copy = m_DragCopy,
				before = m_DragSourceStamp, dest = locked == m_DragWindowStamps.end() ? std::string{} : locked->second] {
				auto* host = WorkspaceHost(drop.Window);
				auto* surface = host ? &host->Context() : m_Ctx;
				if (WorkspaceOf(page) != origin || WorkspaceStamp(origin) + Geometry(WorkspaceNativeWindow(origin)) != before || !Usable(WorkspaceNativeWindow(origin)) ||
					WorkspaceInputBlocked() || (drop.Type != WorkspaceLanding::Kind::Desktop &&
					(!Usable(WorkspaceNativeWindow(drop.Window)) || WorkspaceStamp(drop.Window) + Geometry(WorkspaceNativeWindow(drop.Window)) != dest ||
					 !surface || surface->HasOpenPopup())) || !TransferWorkspace(page, drop, false, copy))
					PushNotice(Wui::Tr("workspace.drag.cancelled", "Layout changed. Drag cancelled."));
			});
		}
		ResetWorkspaceDrag();
	}

	void EditorShell::DrawWorkspaceDrag(Wui::WuiContext& ctx)
	{
		if (!m_DragStarted || m_DragView.empty()) return;
		ctx.PushOverlay();
		auto describe = [&ctx](const char* id, const char* kind, const Rect& rect, const std::string& label) {
			auto& tree = Wui::WuiAccessibility::Get();
			if (!tree.Enabled()) return;
			Wui::WuiAccessNode node;
			node.Window = node.Panel = ctx.WindowKey();
			node.Id = Wui::HashId(id);
			node.Kind = kind;
			node.Label = label;
			node.Rect = rect;
			node.Enabled = true;
			node.Interactive = false;
			tree.Register(node);
		};
		if (ctx.WindowKey() == m_DragOrigin && m_DetachButton.W > 0 && (!m_DragCopy || CanDuplicateWorkspacePage(m_DragView)))
		{
			auto r = m_DetachButton;
			describe("workspace.drag.detach", "drop-target", r, Wui::Tr("workspace.drag.detach", "Move to new window"));
			const bool hot = r.Contains(ctx.Input().MousePos);
			Wui::BarSurface(ctx, r, hot ? m_Theme.ActiveBg : m_Theme.PanelBg, hot ? m_Theme.Accent : m_Theme.BorderStrong);
			const auto ink = hot ? m_Theme.Accent : m_Theme.Text;
			Wui::HighlightOutline(ctx, {r.X + 10, r.Y + 10, 16, 14}, ink, 2, 1);
			Wui::PanelBackground(ctx, {r.X + 14, r.Y + 6, 16, 14}, m_Theme.PanelHeader, 2);
			Wui::HighlightOutline(ctx, {r.X + 14, r.Y + 6, 16, 14}, ink, 2, 1);
		}
		if (ctx.WindowKey() == m_DropWindow)
		{
			const auto& r = m_WorkspacePreview;
			if (r.W > 0 && r.H > 0)
			{
				if (r.W <= 4) Wui::PanelBackground(ctx, r, m_Theme.Accent, 1);
				else Wui::DropZoneOverlay(ctx, r, .3f, m_Theme.Radius);
			}
			if (!m_DragHint.empty())
			{
				const auto size = ctx.Input().ViewportSize;
				const float width = std::min(size.x, ctx.MeasureTextWidth(m_DragHint, m_Theme.FontSizeBody) + 24);
				const auto pin = r.W > 0 ? r : m_DetachButton;
				Rect label {std::clamp(pin.X + pin.W * .5f - width * .5f, 0.f, std::max(0.f, size.x - width)),
					std::min(pin.Y + pin.H + 4, std::max(0.f, size.y - 28)), width, 24};
				describe("workspace.drag.hint", "status", label, m_DragHint);
				Wui::BarSurface(ctx, label, m_Theme.PanelBg, m_Theme.Accent);
				label.X += 12;
				label.W -= 24;
				Wui::LiteralLabel(ctx, label, m_DragHint, m_Theme.Text, m_Theme.FontSizeBody);
			}
		}
		ctx.PopOverlay();
	}
}
