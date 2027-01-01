#include "EditorShell_Internal.h"
#include "WUI/Shell/WindowPlacement.h"

#include <cmath>
#include <cstdlib>

namespace World
{
	using namespace EditorShellDetail;

	namespace
	{
		// The source already converted its local pointer to desktop pixels.
		// Never apply a second (possibly different) window's scale to that point.
		bool ContainsClientPoint(HWND handle, POINT screen)
		{
			RECT rect {};
			return handle && !IsIconic(handle) && ScreenToClient(handle, &screen) &&
				GetClientRect(handle, &rect) && PtInRect(&rect, screen);
		}

		std::vector<WorkspaceDisplays::Target> DisplayTargets(const std::vector<std::unique_ptr<FloatWindowHost>>& hosts)
		{
			std::vector<WorkspaceDisplays::Target> targets;
			if (Application::HasInstance() && !Application::Get().IsMainWindowDormant())
			{
				auto& main = Application::Get().GetWindow();
				const auto hwnd = static_cast<HWND>(main.GetPlatformWindowHandle());
				// The explicit offscreen capture size is independent of the desktop.
				const bool overrideSize = hwnd && !IsWindowVisible(hwnd) && std::getenv("WLD_WINDOW_SIZE");
				targets.push_back({ "main", overrideSize ? nullptr : &main, 0 });
			}
			for (const auto& host : hosts)
			{
				if (!host || host->Empty()) continue;
				auto* window = host->IsHidden() ? nullptr : host->NativeWindow();
				targets.push_back({ host->Key(), window, host->Generation() });
			}
			return targets;
		}
	}

	std::string EditorShell::PanelWindowAtScreen(float x, float y) const
	{
		if (!Application::HasInstance() || !std::isfinite(x) || !std::isfinite(y) ||
			std::abs(x) > 1.0e6f || std::abs(y) > 1.0e6f) return {};
		auto& app = Application::Get();
		const auto main = app.IsMainWindowDormant() ? nullptr :
			static_cast<HWND>(app.GetWindow().GetPlatformWindowHandle());
		const POINT point { static_cast<LONG>(std::floor(x)), static_cast<LONG>(std::floor(y)) };
		const auto visible = [](const auto& host) {
			return host && !host->IsHidden() && !host->Empty() && host->NativeWindow() &&
				IsWindowVisible(static_cast<HWND>(host->NativeWindow()->GetPlatformWindowHandle()));
		};
		// Only a fully offscreen automation session bypasses native occlusion.
		// A parked initial window may coexist with several visible workspaces.
		if ((!main || !IsWindowVisible(main)) && std::none_of(m_FloatHosts.begin(), m_FloatHosts.end(), visible))
		{
			std::string front;
			for (const auto& host : m_FloatHosts)
			{
				if (!host || host->IsHidden() || host->Empty() || !host->NativeWindow() ||
					!ContainsClientPoint(static_cast<HWND>(host->NativeWindow()->GetPlatformWindowHandle()), point))
					continue;
				if (!front.empty()) return {}; // hidden floats do not have a usable native z-order
				front = host->Key();
			}
			if (!front.empty()) return front;
			return ContainsClientPoint(main, point) ? "main" : "";
		}
		const HWND hit = WindowFromPoint(point);
		const HWND top = hit ? GetAncestor(hit, GA_ROOT) : nullptr;
		if (!ContainsClientPoint(top, point)) return {};
		if (main == top) return "main";
		for (const auto& host : m_FloatHosts)
			if (visible(host) && host->NativeWindow()->GetPlatformWindowHandle() == top)
				return host->Key();
		return {};
	}

	Wui::WuiRect EditorShell::VisibleWindowRect(Wui::WuiRect rect)
	{
		return WorkspaceDisplays::FitToDesktop(rect, Wui::WindowUiScale(nullptr));
	}

	void EditorShell::CaptureDisplayPositions()
	{
		if (m_LauncherMode || m_StartupRestorePending || m_RestoringSession) return;
		m_WorkspaceDisplays.Sync(DisplayTargets(m_FloatHosts), WorkspaceDisplays::Mode::Capture);
		for (const auto& host : m_FloatHosts)
		{
			if (!host || host->IsHidden() || host->Empty() || !host->NativeWindow() ||
				host->NativeWindow()->IsMinimized()) continue;
			const auto* record = m_WorkspaceDisplays.Find(host->Key());
			if (!record) continue;
			for (const auto& panel : host->Panels())
			{
				m_LastFloatRects[panel] = record->Current.Normal;
				if (auto* entry = m_Layout.FindFloat(panel))
				{
					entry->Rect = record->Current.Normal;
					m_Layout.RememberFloat(*entry);
				}
			}
		}
	}

	void EditorShell::RestoreDisplayPositions()
	{
		if (m_LauncherMode || m_StartupRestorePending || m_RestoringSession) return;
		if (m_WorkspaceDisplays.Sync(DisplayTargets(m_FloatHosts), WorkspaceDisplays::Mode::Restore))
			SaveLayout();
		else
			PushNotice(Wui::Tr("panel.workspace.displays_unchanged",
				"No windows need moving on the connected displays."));
	}

	void EditorShell::RecoverWindowPositions()
	{
		const double now = ShellNowSeconds();
		if (m_LauncherMode || m_StartupRestorePending || m_RestoringSession || now < m_NextPlacementCheck) return;
		if (!m_DragPanel.empty() || !m_AttachTagDrag.empty() || GetCapture() ||
			(GetAsyncKeyState(VK_LBUTTON) & 0x8000)) return;
		m_NextPlacementCheck = now + 0.5;
		if (m_WorkspaceDisplays.Sync(DisplayTargets(m_FloatHosts), WorkspaceDisplays::Mode::Recover))
			SaveLayout();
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
		// A personal preset cannot take a mounted view away from another
		// window or close a project-specific document by replacing the root.
		std::vector<std::string> original, requested;
		m_Layout.AllPanels(&original);
		layout.AllPanels(&requested);
		for (const auto& id : requested)
			if (FindFloatHost(id) || std::find(m_AttachedPanels.begin(), m_AttachedPanels.end(), id) != m_AttachedPanels.end())
				layout.RemoveTab(id);
		for (const auto& id : original)
			if ((IsIndependentPanel(id) || id.find('#') != std::string::npos) && !layout.Contains(id))
			{
				if (layout.FirstPanel().empty()) layout.Root.Panels.push_back(id);
				else layout.AddTab(id, layout.Contains("view") ? "view" : layout.FirstPanel(), Wui::DropZone::Center);
			}
		if (layout.FirstPanel().empty()) return;
		m_Layout.ApplyWorkspace(layout);
		EnsureWorkspaceGroups();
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
