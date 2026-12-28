#include "EditorShell_Internal.h"

#include <cmath>
#include <cstdlib>

namespace World
{
	using namespace EditorShellDetail;

	Wui::WuiRect EditorShell::VisibleWindowRect(Wui::WuiRect rect)
	{
		// Saved coordinates are physical screen pixels and may be negative on a secondary monitor.
		const auto coordinate = [](float v) { return std::isfinite(v) ? std::clamp(v, -1.0e6f, 1.0e6f) : 0.0f; };
		rect.X = coordinate(rect.X);
		rect.Y = coordinate(rect.Y);
		rect.W = std::clamp(coordinate(rect.W), 240.0f, 32768.0f);
		rect.H = std::clamp(coordinate(rect.H), 160.0f, 32768.0f);
		const RECT bounds { static_cast<LONG>(rect.X), static_cast<LONG>(rect.Y),
			static_cast<LONG>(rect.X + rect.W), static_cast<LONG>(rect.Y + rect.H) };
		MONITORINFO monitor {};
		monitor.cbSize = sizeof(monitor);
		if (!GetMonitorInfoW(MonitorFromRect(&bounds, MONITOR_DEFAULTTONEAREST), &monitor)) return rect;
		const auto& work = monitor.rcWork;
		rect.W = std::min(rect.W, static_cast<float>(work.right - work.left));
		rect.H = std::min(rect.H, static_cast<float>(work.bottom - work.top));
		rect.X = std::clamp(rect.X, static_cast<float>(work.left), static_cast<float>(work.right) - rect.W);
		rect.Y = std::clamp(rect.Y, static_cast<float>(work.top), static_cast<float>(work.bottom) - rect.H);
		return rect;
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
