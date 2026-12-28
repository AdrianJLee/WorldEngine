#include "EditorShell_Internal.h"
#include "WUI/Shell/WindowPlacement.h"

#include <cmath>
#include <cstdlib>

namespace World
{
	using namespace EditorShellDetail;

	namespace
	{
		Wui::WuiRect PhysicalRect(const RECT& rect)
		{
			return { static_cast<float>(rect.left), static_cast<float>(rect.top),
				static_cast<float>(rect.right - rect.left), static_cast<float>(rect.bottom - rect.top) };
		}

		BOOL CALLBACK CollectWorkAreas(HMONITOR monitor, HDC, LPRECT, LPARAM data)
		{
			MONITORINFO info {};
			info.cbSize = sizeof(info);
			if (!GetMonitorInfoW(monitor, &info)) return FALSE;
			const auto work = PhysicalRect(info.rcWork);
			if (work.W > 0 && work.H > 0)
				reinterpret_cast<std::vector<Wui::WuiRect>*>(data)->push_back(work);
			return TRUE;
		}
	}

	std::string EditorShell::PanelWindowAtScreen(float x, float y) const
	{
		if (!Application::HasInstance()) return {};
		const auto main = static_cast<HWND>(Application::Get().GetWindow().GetPlatformWindowHandle());
		const POINT point{ static_cast<LONG>(std::floor(x)), static_cast<LONG>(std::floor(y)) };
		if (main && !IsWindowVisible(main))
		{
			// A hidden host receives directed pointer events without participating
			// in desktop hit testing. Use its own client areas, not another app.
			const auto contains = [point](HWND handle) {
				POINT client = point;
				RECT rect{};
				return handle && !IsIconic(handle) && ScreenToClient(handle, &client) &&
					GetClientRect(handle, &rect) && PtInRect(&rect, client);
			};
			std::string front;
			for (const auto& host : m_FloatHosts)
			{
				if (!host || host->IsHidden() || host->Empty() || !host->NativeWindow() ||
					!contains(static_cast<HWND>(host->NativeWindow()->GetPlatformWindowHandle()))) continue;
				if (!front.empty()) return {}; // No native z-order for overlapping hidden windows.
				front = host->NativeWindow()->GetWindowKey();
			}
			if (!front.empty()) return front;
			return contains(main) ? "main" : "";
		}
		// During capture the mouse events still belong to the source window.
		// Resolve the actual window under the release point, including occlusion.
		const HWND hit = WindowFromPoint(point);
		const HWND top = hit ? GetAncestor(hit, GA_ROOT) : nullptr;
		if (!top) return {};
		if (main == top) return "main";
		for (const auto& host : m_FloatHosts)
			if (host && !host->IsHidden() && !host->Empty() && host->NativeWindow() &&
				host->NativeWindow()->GetPlatformWindowHandle() == top)
				return host->NativeWindow()->GetWindowKey();
		return {};
	}

	Wui::WuiRect EditorShell::VisibleWindowRect(Wui::WuiRect rect)
	{
		const float scale = Wui::UiScale();
		rect = WindowPlacement::Sanitize(rect, scale);
		const RECT bounds { static_cast<LONG>(rect.X), static_cast<LONG>(rect.Y),
			static_cast<LONG>(rect.X + rect.W), static_cast<LONG>(rect.Y + rect.H) };
		MONITORINFO monitor {};
		monitor.cbSize = sizeof(monitor);
		if (!GetMonitorInfoW(MonitorFromRect(&bounds, MONITOR_DEFAULTTONEAREST), &monitor) &&
			!SystemParametersInfoW(SPI_GETWORKAREA, 0, &monitor.rcWork, 0)) return rect;
		return WindowPlacement::Fit(rect, PhysicalRect(monitor.rcWork), scale);
	}

	void EditorShell::RecoverWindowPositions()
	{
		// GLFW handles WM_DPICHANGED. Check the resulting physical bounds after
		// display/work-area changes, and again after a drag or minimize ends.
		const double now = ShellNowSeconds();
		if (now < m_NextPlacementCheck) return;
		m_NextPlacementCheck = now + 0.5;
		if (!m_DragPanel.empty() || !m_AttachTagDrag.empty() || GetCapture() ||
			(GetAsyncKeyState(VK_LBUTTON) & 0x8000)) return;

		std::vector<Wui::WuiRect> areas;
		if (!EnumDisplayMonitors(nullptr, nullptr, CollectWorkAreas, reinterpret_cast<LPARAM>(&areas)) ||
			areas.empty()) return;
		std::sort(areas.begin(), areas.end(), [](const auto& a, const auto& b) {
			return std::tie(a.X, a.Y, a.W, a.H) < std::tie(b.X, b.Y, b.W, b.H);
		});
		const auto same = [](const auto& a, const auto& b) {
			return a.X == b.X && a.Y == b.Y && a.W == b.W && a.H == b.H;
		};
		const bool changed = !m_MonitorWorkAreas.empty() && !std::equal(areas.begin(), areas.end(),
			m_MonitorWorkAreas.begin(), m_MonitorWorkAreas.end(), same);
		m_MonitorWorkAreas = std::move(areas);

		const auto recover = [&](Window& window, bool main) {
			const auto hwnd = static_cast<HWND>(window.GetPlatformWindowHandle());
			if (!hwnd || window.IsMinimized() || window.IsMaximized() || window.IsFullscreen() ||
				(main && !IsWindowVisible(hwnd))) return false;
			RECT bounds {};
			if (!GetWindowRect(hwnd, &bounds)) return false;
			const auto rect = PhysicalRect(bounds);
			if (rect.W <= 0 || rect.H <= 0) return false;
			const auto gripScale = std::max(Wui::UiScale(), GetDpiForWindow(hwnd) / 96.0f);
			if (!changed && std::any_of(m_MonitorWorkAreas.begin(), m_MonitorWorkAreas.end(),
				[&](const auto& work) { return WindowPlacement::CanGrab(rect, work, gripScale); })) return false;
			const auto next = VisibleWindowRect(rect);
			if (same(rect, next)) return false;
			return SetWindowPos(hwnd, nullptr, static_cast<int>(next.X), static_cast<int>(next.Y),
				static_cast<int>(next.W), static_cast<int>(next.H),
				SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOOWNERZORDER) != FALSE;
		};

		if (Application::HasInstance()) recover(Application::Get().GetWindow(), true);
		bool moved = false;
		for (const auto& host : m_FloatHosts)
		{
			if (!host || host->IsHidden() || host->Empty() || !host->NativeWindow() ||
				!recover(*host->NativeWindow(), false)) continue;
			const auto rect = host->ScreenRect();
			for (const auto& panel : host->Panels())
			{
				m_LastFloatRects[panel] = rect;
				if (auto* entry = m_Layout.FindFloat(panel))
				{
					entry->Rect = rect;
					m_Layout.RememberFloat(*entry);
				}
			}
			moved = true;
		}
		if (moved) SaveLayout();
	}

	void EditorShell::MovePanelState(const std::string& panel, Wui::WuiContext& target)
	{
		const auto instance = m_PanelRegistry.find(panel);
		if (instance == m_PanelRegistry.end()) return;
		const auto scope = m_PanelScopes.find(instance->second.get());
		if (scope == m_PanelScopes.end()) return;
		if (m_Ctx && m_Ctx != &target && m_Ctx->MoveBindingScopeTo(scope->second, target)) return;
		for (const auto& host : m_FloatHosts)
			if (host && &host->Context() != &target && host->Context().MoveBindingScopeTo(scope->second, target))
				return;
	}

	void EditorShell::ForgetPanelState(EditorPanel* panel)
	{
		const auto scope = m_PanelScopes.find(panel);
		if (scope == m_PanelScopes.end()) return;
		if (m_Ctx) m_Ctx->ForgetBindingScope(scope->second);
		for (const auto& host : m_FloatHosts)
			if (host) host->Context().ForgetBindingScope(scope->second);
		m_PanelScopes.erase(scope);
	}

	void EditorShell::ApplyWorkspace(Wui::DockLayout layout)
	{
		StripIndependentPanelsFromTree(layout);
		RestoreDockedPanelsFromFloat(layout);
		if (layout.FirstPanel().empty())
		{
			PushNotice(Wui::Tr("panel.workspace.unavailable", "This workspace has no available panels."));
			return;
		}
		m_DragSplitNode = nullptr;
		m_SplitterDragging = false;
		m_PendingPanelCloses.clear();
		m_LastDockAnchors.clear();
		if (m_Ctx) EndPanelDrag(*m_Ctx);
		m_Layout.ApplyWorkspace(layout);
		m_ActiveWindowTag.clear();
		m_LastEditingPanel = m_Layout.IsActive("view") ? "view" : "";
		if (m_Ctx) m_Ctx->RecordOp("dock", "workspace", m_Layout.FirstPanel(), "");
		SaveLayout();
	}

	void EditorShell::SelectWorkspace(Wui::WorkspacePreset preset)
	{
		std::vector<Wui::PanelId> panels;
		for (const auto& spec : kPanelSpecs)
			if (spec.Form == PanelForm::Docked && IsDeclaredPanel(spec.Id)) panels.push_back(spec.Id);
		ApplyWorkspace(Wui::DockLayout::Workspace(panels, preset));
	}

	void EditorShell::RestoreLegacyWorkspace()
	{
		Wui::DockLayout layout;
		std::string error;
		if (m_LegacyLayoutPath.empty() || !Wui::WuiLayoutStore::Load(m_LegacyLayoutPath, {}, &layout, &error))
		{
			PushNotice(Wui::Tr("panel.workspace.legacy_failed", "Could not read the previous layout."));
			WLD_CORE_WARN("Cannot read previous layout: {0}", error);
			return;
		}
		ApplyWorkspace(std::move(layout));
	}

	void EditorShell::OpenWorkspaceDialog(Wui::WuiContext& ctx, WorkspaceDialog dialog)
	{
		m_WorkspaceNames = Wui::WuiLayoutStore::ListPresets(m_WorkspacePresetDir);
		const auto selected = std::find(m_WorkspaceNames.begin(), m_WorkspaceNames.end(), m_WorkspaceName);
		m_WorkspaceChoice = selected == m_WorkspaceNames.end() ? 0 : static_cast<int>(selected - m_WorkspaceNames.begin());
		m_WorkspaceError.clear();
		m_WorkspaceDialog = dialog;
		ctx.SetModal(Wui::HashId("workspace.dialog"));
		if (dialog == WorkspaceDialog::SaveAs)
		{
			m_WorkspaceName.clear();
			ctx.SetFocus(Wui::HashId("workspace.name"));
		}
	}

	void EditorShell::DrawWorkspaceDialog(Wui::WuiContext& ctx)
	{
		if (m_WorkspaceDialog == WorkspaceDialog::None) return;
		const bool create = m_WorkspaceDialog == WorkspaceDialog::SaveAs;
		const bool load = m_WorkspaceDialog == WorkspaceDialog::Load;
		Wui::ModalFrameDesc desc;
		desc.Id = Wui::HashId("workspace.dialog");
		if (!ctx.Modal()) ctx.SetModal(desc.Id);
		desc.Title = create ? Wui::Tr("panel.workspace.save_as", "Save as personal workspace")
			: load ? Wui::Tr("panel.workspace.load", "Open personal workspace")
			: Wui::Tr("panel.workspace.update", "Update personal workspace");
		desc.Size = { std::clamp(ctx.ViewportSize().x - 32.0f, 240.0f, 520.0f), 196.0f };
		Wui::WuiRect panel;
		bool escape = false;
		if (!Wui::BeginModalFrame(ctx, desc, &panel, &escape, m_Theme)) return;
		const float width = panel.W - 32.0f;
		const Wui::WuiRect field { panel.X + 16, panel.Y + 76, width, 24 };
		const auto hint = create ? Wui::Tr("panel.workspace.name_hint", "Name the layout to use it across projects.")
			: load ? Wui::Tr("panel.workspace.load_hint", "Open documents and drafts will stay open.")
			: Wui::Tr("panel.workspace.update_hint", "Replace this personal workspace with the current layout.");
		Label(ctx, { field.X, panel.Y + 44 }, Wui::EllipsizeMiddleToWidth(ctx, hint, width, m_Theme.FontSizeBody),
			m_Theme.Text, m_Theme.FontSizeBody);
		if (create)
		{
			const auto id = Wui::HashId("workspace.name");
			const Wui::TextFieldA11y a11y { Wui::Tr("panel.workspace.name", "Workspace name"), {} };
			if (Wui::TextFieldEx(ctx, id, field, m_WorkspaceName, m_Theme, {}, &a11y)) m_WorkspaceError.clear();
			if (ctx.Focus() == id) ctx.SetTextInputActive(true);
		}
		else if (m_WorkspaceNames.empty())
			Label(ctx, { field.X, field.Y + 4 }, Wui::Tr("panel.workspace.empty", "Save a personal workspace first."),
				m_Theme.TextMuted, m_Theme.FontSizeBody);
		else if (Wui::SearchableCombo(ctx, Wui::HashId("workspace.select"), field,
			Wui::Tr("panel.workspace.name", "Workspace name"), m_WorkspaceNames, m_WorkspaceChoice, m_Theme))
			m_WorkspaceError.clear();

		if (!m_WorkspaceError.empty())
		{
			Label(ctx, { field.X, panel.Y + 112 },
				Wui::EllipsizeMiddleToWidth(ctx, m_WorkspaceError, width, m_Theme.FontSizeBody),
				m_Theme.TextBright, m_Theme.FontSizeBody);
			Wui::Tooltip(ctx, { field.X, panel.Y + 108, width, 24 }, m_WorkspaceError);
		}
		const bool valid = create ? !TrimProjectNameText(m_WorkspaceName).empty()
			: m_WorkspaceChoice >= 0 && static_cast<size_t>(m_WorkspaceChoice) < m_WorkspaceNames.size();
		const auto result = Wui::ModalFooter(ctx, panel,
			create ? Wui::Tr("panel.workspace.confirm_save", "Save") : load ? Wui::Tr("panel.workspace.confirm_load", "Apply")
				: Wui::Tr("panel.workspace.confirm_update", "Replace"),
			Wui::Tr("panel.workspace.cancel", "Cancel"), Wui::HashId("workspace.confirm"),
			Wui::HashId("workspace.cancel"), valid, m_Theme);
		Wui::EndModalFrame(ctx);
		if (!escape && result == Wui::ModalResult::None) return;
		if (!escape && result == Wui::ModalResult::Confirm && valid)
		{
			const auto name = create ? TrimProjectNameText(m_WorkspaceName) : m_WorkspaceNames[m_WorkspaceChoice];
			std::string error;
			Wui::DockLayout preset;
			const auto* isolated = std::getenv("WLD_WUI_LAYOUT_PATH");
			const bool canWrite = !std::getenv("WLD_HEADLESS") || (isolated && *isolated);
			const bool ok = load ? Wui::WuiLayoutStore::LoadPreset(m_WorkspacePresetDir, name, &preset, &error)
				: canWrite && Wui::WuiLayoutStore::SavePreset(m_WorkspacePresetDir, name, LayoutForSave(), !create, &error);
			if (!ok)
			{
				m_WorkspaceError = load ? Wui::Tr("panel.workspace.open_failed", "Unable to open this personal workspace.")
					: Wui::Tr("panel.workspace.preset_failed", "Could not save. Check the name, duplicates and write access.");
				WLD_CORE_WARN("Personal workspace operation failed: {0}", error);
				return;
			}
			m_WorkspaceName = name;
			if (load) ApplyWorkspace(std::move(preset));
			else PushNotice(Wui::Tr("panel.workspace.saved", "Personal workspace saved."));
		}
		m_WorkspaceDialog = WorkspaceDialog::None;
		ctx.CloseAllPopups();
		ctx.ClearModal();
	}
}
