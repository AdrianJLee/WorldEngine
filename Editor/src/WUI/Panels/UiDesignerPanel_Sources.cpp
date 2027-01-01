#include "WUI/Panels/UiDesignerPanel.h"
#include "WUI/Common/UiCreationChoices.h"
#include "World/UI/UiNodeRemap.h"
#include "World/UI/UiComponents.h"
#include "World/Core/KeyCodes.h"
#include "WUI/Panels/ScriptEditorPanel.h"
#include "World/UI/UiHost.h"
#include "World/UI/UiLuauDocument.h"
#include "World/WUI/WuiAccessibility.h"
#include "World/WUI/WuiLocalization.h"
#include "World/WUI/WuiWidgets.h"

#include <algorithm>
#include <cmath>
#include <set>

namespace World
{
	void UiDesignerPanel::SyncSession()
	{
		if (!m_Session) return;
		if (m_Session->File() != m_Path)
		{
			m_Path = m_Session->File();
			m_RecentScanned = false;
		}
		if (m_SessionRevision == m_Session->Revision()) return;
		// Node keys are scoped to one document. An independently opened copy
		// can carry the same alias and keys as the previous panel selection.
		const auto* old = m_SessionRevision == 0 ? nullptr : SelectedNode();
		const std::string key = old ? old->NodeKey : std::string();
		RestoreDocument(m_Session->Document());
		if (!key.empty())
		{
			m_Document.ForEachNode([&](const UI::UiNode& node, const std::string&)
			{
				if (node.NodeKey == key) m_SelectedId = node.Id;
			});
		}
		m_SelectedIds.erase(std::remove_if(m_SelectedIds.begin(), m_SelectedIds.end(),
			[this](const auto& id) { return !m_Document.FindNode(id); }), m_SelectedIds.end());
		m_IdRowNodeId.clear();
		++m_RowBufferGen;
		m_HasDocument = !m_Document.Screen.empty();
		m_Dirty = m_Session->Dirty();
		m_SessionRevision = m_Session->Revision();
		m_Choices.clear();
		m_ConversionPath.clear();
		m_ReviewConflicts = m_Session->HasConflicts() && m_Session->Valid();
		if (m_ReviewConflicts) m_ConflictScroll = 0;
		m_ConfirmUpgrade = false;
		if (m_HasDocument && m_Session->Valid()) RebuildScreen();
	}

	float UiDesignerPanel::RenderSourceBar(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host)
	{
		const auto& theme = host.Theme();
		if (rect.H < 24 || rect.W < 24 || (!m_Session && !m_ChoosingTemplate)) return 0;
		Wui::ClipScope clip(ctx, rect);
		if (m_ChoosingTemplate)
		{
			namespace Creation = Editor::UiCreation;
			struct TemplateState
			{
				uint64_t Frame = 0;
				float Scroll = 0;
				Creation::Hint Hint;
			};
			auto& state = ctx.Persist<TemplateState>(Wui::HashId("ui_designer.new.state"), {});
			const bool opening = !state.Frame || state.Frame + 1 < ctx.Frame();
			state.Frame = ctx.Frame();
			state.Hint.Update(ctx);
			if (opening) state.Scroll = 0;
			const auto cancel = Wui::Tr("panel.ui_designer.new.cancel", "Cancel");
			const auto cancelId = Wui::HashId("ui_designer.new.cancel");
			const float cancelWidth = std::min(rect.W - 16, std::max(64.0f, ctx.MeasureTextWidth(cancel, theme.FontSizeTitle) + 16));
			const float hintWidth = rect.W - cancelWidth - 24;
			const int columns = rect.W >= 840 ? 4 : rect.W >= 424 ? 2 : 1;
			const int rows = static_cast<int>(Creation::Layouts.size()) / columns;
			std::vector<Creation::Choice> choices;
			std::vector<Wui::WuiId> ids;
			const auto prompt = Wui::Tr("panel.ui_designer.new.tip",
				"Choose a template and file format before creating a layout");
			float hintHeight = hintWidth >= 124 ? std::max(24.0f, Wui::MeasureWrappedTextHeight(prompt, hintWidth, theme.FontSizeSmall, 4)) : 24.0f;
			for (const auto& layout : Creation::Layouts)
			{
				ids.push_back(Wui::HashId(layout.Button));
				choices.push_back(Creation::Describe(layout));
				if (hintWidth >= 124)
					hintHeight = std::max(hintHeight, Wui::MeasureWrappedTextHeight(choices.back().Example, hintWidth, theme.FontSizeSmall, 4));
			}
			const bool showHint = hintWidth >= 124 && rect.H >= hintHeight + 60;
			const float footer = showHint ? hintHeight + 8 : 32;
			const bool footerFits = rect.H >= footer + 24;
			const float available = std::max(1.0f, rect.H - 4 - (footerFits ? footer : 0));
			float width = std::floor((rect.W - 16 - (columns - 1) * 4) / columns);
			const auto measure = [&] {
				float height = 0;
				for (const auto& choice : choices)
					height = std::max(height, Creation::ChoiceHeight(ctx, choice, width, theme, false));
				return height;
			};
			float rowHeight = measure();
			const bool scrollable = (rowHeight + 4) * rows > available;
			if (scrollable)
			{
				width = std::max(1.0f, width - 12.0f / columns);
				rowHeight = measure();
			}
			const float content = (rowHeight + 4) * rows;
			const float listHeight = std::min(content, available);
			const float height = 4 + listHeight + (footerFits ? footer : 0);
			Wui::PanelBackground(ctx, {rect.X, rect.Y, rect.W, height}, theme.PanelBg);
			const Wui::WuiRect list { rect.X + 8, rect.Y + 4, rect.W - 16, listHeight };
			if (Creation::Navigate(ctx, ids, columns))
			{
				const auto index = static_cast<int>(std::find(ids.begin(), ids.end(), ctx.Focus()) - ids.begin());
				Creation::Reveal((index / columns) * (rowHeight + 4), rowHeight, listHeight, state.Scroll);
			}
			std::string example;
			Wui::BeginScrollArea(ctx, list, content, state.Scroll, theme);
			for (int i = 0; i < static_cast<int>(choices.size()); ++i)
			{
				const Wui::WuiRect box { list.X + (i % columns) * (width + 4),
					list.Y + (i / columns) * (rowHeight + 4) - state.Scroll, width, rowHeight };
				if (!ctx.ClipAllows(box)) continue;
				if (state.Hint.Active(ctx, ids[i], box)) example = choices[i].Example;
				if (Creation::Draw(ctx, ids[i], box, choices[i], theme, false, !host.IsReadOnlyMode()))
				{
					CreateNewDocument(host, Creation::Layouts[i].Menu, Creation::Layouts[i].Luau);
					break;
				}
			}
			Wui::EndScrollArea(ctx);
			if (scrollable)
				Wui::ScrollBar(ctx, Wui::HashId("ui_designer.new.scroll"), {list.X + list.W - 8, list.Y, 8, list.H},
					content, listHeight, state.Scroll, theme, false);
			if (showHint)
				Wui::LabelWrapped(ctx, {list.X, list.Y + list.H + 4}, example.empty() ? prompt : example, hintWidth,
					theme.TextMuted, theme.FontSizeSmall, theme, 4);
			else if (!example.empty()) ctx.SetTooltip(example);
			if (footerFits && Wui::ButtonEx(ctx, cancelId,
				{list.X + list.W - cancelWidth, list.Y + list.H + 4, cancelWidth, 24},
				cancel, theme, true, false, cancel + " (Esc)"))
			{
				m_ChoosingTemplate = false;
				ctx.SetFocus(Wui::HashId("ui_designer.new"));
			}
			// Transfer focus after drawing so Enter on New cannot also create a file.
			if (opening && m_ChoosingTemplate) ctx.SetFocus(ids.front());
			return height;
		}
		float x = rect.X + 8, y = rect.Y + 4;
		float height = 0;
		auto button = [&](const char* id, const std::string& name, float width, bool selected, const std::string& hint,
			bool enabled = true)
		{
			width = std::min(width, rect.W - 16);
			if (x + width > rect.X + rect.W - 8) { x = rect.X + 8; y += 28; }
			if (x == rect.X + 8)
			{
				height = std::min(rect.H, y - rect.Y + 28);
				Wui::PanelBackground(ctx, {rect.X, y - 4, rect.W, 32}, theme.PanelBg);
			}
			const Wui::WuiRect box { x, y, width, 24 };
			x += width + 4;
			return Wui::ButtonEx(ctx, Wui::HashId(id), box, name, theme, enabled, selected, hint);
		};
		if (m_Session && m_Session->HasConflicts())
		{
			const auto label = Wui::Tr("panel.ui_designer.conflicts", "Conflicts") +
				" (" + std::to_string(m_Session->Conflicts().size()) + ")";
			if (button("ui_designer.conflicts", label, 112, m_ReviewConflicts,
				Wui::Tr("panel.ui_designer.conflicts.tip", "Compare the shared draft with the incoming changes")))
				m_ReviewConflicts = !m_ReviewConflicts;
		}
		if (m_Session && m_HasDocument && !m_ReviewConflicts)
		{
			if (button("ui_designer.sim.design", Wui::Tr("panel.ui_designer.sim.design", "Design"), 64,
				!m_SimulationTab, Wui::Tr("panel.ui_designer.sim.design.tip", "Edit this layout without losing the running UI")))
			{
				m_SimulationTab = false;
				if (m_Simulation) { m_Simulation->Host.CancelInput(); m_Simulation->Keyboard = false; m_Simulation->LastPaint = {}; }
			}
			if (button("ui_designer.sim.run", Wui::Tr("panel.ui_designer.sim.run", "Simulate"), 88, m_SimulationTab,
				Wui::Tr("panel.ui_designer.sim.run.tip", "Interact with the draft. Gameplay requests are recorded locally."),
				m_Simulation || (m_Session->Valid() && !m_Session->HasConflicts())))
			{
				if (!m_Simulation) StartSimulation(host);
				m_SimulationTab = m_Simulation != nullptr;
			}
			if (m_Simulation)
			{
				if (button("ui_designer.sim.restart", Wui::Tr("panel.ui_designer.sim.restart", "Restart"), 88,
					m_Simulation->RestartRequired, Wui::Tr("panel.ui_designer.sim.restart.tip", "Rebuild from the draft. Keep the running version if validation fails.")))
					StartSimulation(host);
				if (button("ui_designer.sim.stop", Wui::Tr("panel.ui_designer.sim.stop", "Stop"), 64, false,
					Wui::Tr("panel.ui_designer.sim.stop.tip", "Discard simulation state and return to layout editing")))
				{
					m_Simulation.reset();
					m_SimulationTab = false;
					m_Status.clear();
				}
			}
			if (m_SimulationTab && m_Simulation)
			{
				auto& sim = *m_Simulation;
				auto* live = UiHost::GetActive();
				if (button("ui_designer.sim.capture", sim.Captured ? Wui::Tr("panel.ui_designer.sim.reset", "Clear values") :
					Wui::Tr("panel.ui_designer.sim.capture", "Capture Play"), 112, sim.Captured,
					Wui::Tr("panel.ui_designer.sim.capture.tip", "Use visible values from this page in Play for this session only"),
					sim.Captured || (live && live->Enabled() && !live->IsSimulation())))
				{
					if (sim.Captured) { sim.Host.ClearPresentation(); sim.Captured = false; }
					else if (live)
					{
						UI::UiPresentationSnapshot snapshot;
						sim.Captured = live->CapturePresentation(0, snapshot, &m_Status) && sim.Host.ApplyPresentation(snapshot, &m_Status);
					}
				}
				if (!sim.Requests.empty() && !sim.Requests.back().BehaviorPath.empty() &&
					button("ui_designer.sim.script", Wui::Tr("panel.ui_designer.sim.script", "Open script"), 100, false,
						sim.Requests.back().BehaviorPath + " / " + sim.Requests.back().BehaviorFunction))
					host.OpenScriptEditor(sim.Requests.back().BehaviorPath);
				if (!sim.Requests.empty() && button("ui_designer.sim.locate", Wui::Tr("panel.ui_designer.sim.locate", "Go to source"), 104, false,
					Wui::Tr("panel.ui_designer.sim.locate.tip", "Select the control that sent the last recorded request")))
					ShowSimulationSource();
			}
		}
		return height;
	}

	void UiDesignerPanel::RenderDocumentMenu(Wui::WuiContext& ctx, const Wui::WuiRect& anchor, PanelHost& host)
	{
		const auto menu = Wui::HashId("ui_designer.document.menu");
		if (m_RequestUpgrade)
		{
			m_RequestUpgrade = false;
			if (m_Session && !m_ReadOnly && m_Document.FormatVersion == 1)
			{
				m_ShowDocumentInfo = false;
				m_ConversionPath.clear();
				m_ConfirmUpgrade = true;
				m_DocumentMenuScroll = 0;
				ctx.OpenPopup(menu);
			}
		}
		if (!ctx.IsPopupOpen(menu)) return;
		if (!m_Session || ctx.WasKeyPressed(KeyCodes::Escape))
		{
			ctx.ClosePopup(menu);
			return;
		}
		const auto& theme = host.Theme();
		const bool luau = UiDocumentSession::IsLuau(m_Path);
		const bool editable = m_HasDocument && !m_ReadOnly && m_Session->Valid() && !m_Session->HasConflicts();
		const auto viewport = ctx.ViewportSize();
		const float width = std::clamp(viewport.x - 8, 80.0f, 352.0f);
		const float textWidth = width - 40;
		enum class Action { None, Info, Code, Copy, ConfirmCopy, Upgrade, ConfirmUpgrade };
		struct Entry
		{
			Action Command;
			const char* Key;
			std::string Label, Value;
			bool Enabled;
			float Height;
		};
		std::vector<Entry> entries;
		auto detail = [&](const char* key, const std::string& label, const std::string& value) {
			const float h = Wui::MeasureWrappedTextHeight(value, textWidth, theme.FontSizeSmall);
			entries.push_back({Action::None, key, label, value, false, h + 32});
		};
		entries.push_back({Action::Info, "ui_designer.source",
			Wui::Tr("panel.ui_designer.document.info", "Source and document information"), {}, true, 28});
		if (m_ShowDocumentInfo)
		{
			detail("ui_designer.source.file", Wui::Tr("panel.ui_designer.source.file", "Source"), m_Path.generic_u8string());
			if (!m_Session->Valid())
				detail("ui_designer.source.issue", Wui::Tr("panel.ui_designer.source.issue", "Diagnostic"), m_Session->Diagnostic());
			detail("ui_designer.source.document", Wui::Tr("panel.ui_designer.source.document", "Document"), m_Document.DocumentKey);
			detail("ui_designer.source.theme", Wui::Tr("panel.ui_designer.source.theme", "Theme"), m_Document.Theme);
		}
		if (luau) entries.push_back({Action::Code, "ui_designer.source.jump", Wui::Tr("panel.ui_designer.source.jump", "Edit code"),
			Wui::Tr("panel.ui_designer.source.jump.tip", "Open the selected declaration in the script editor"), true, 28});
		if (m_HasDocument)
			entries.push_back({Action::Copy, "ui_designer.source.convert",
				Wui::Tr("panel.ui_designer.document.save_copy", "Save a copy as") + (luau ? " .wui" : " .ui.luau"),
				Wui::Tr("panel.ui_designer.source.convert.tip", "Review a separate layout in the other format. The original stays unchanged."), editable, 28});
		if (!m_ConversionPath.empty())
		{
			detail("ui_designer.source.preview", m_ConversionPath.filename().u8string(),
				Wui::Tr("panel.ui_designer.source.copy.detail", "New document and node keys. Keep aliases, bindings and actions. Handwritten code stays in the original."));
			entries.push_back({Action::ConfirmCopy, "ui_designer.source.convert.confirm",
				Wui::Tr("panel.ui_designer.source.copy", "Create copy"), m_ConversionPath.generic_u8string(), editable, 28});
		}
		if (m_HasDocument && m_Document.FormatVersion == 1)
		{
			entries.push_back({Action::Upgrade, "ui_designer.upgrade", Wui::Tr("panel.ui_designer.upgrade", "Upgrade v2"),
				Wui::Tr("panel.ui_designer.upgrade.tip", "Preview stable keys before applying the upgrade"), editable, 28});
			if (m_ConfirmUpgrade)
			{
				detail("ui_designer.upgrade.preview", Wui::Tr("panel.ui_designer.upgrade", "Upgrade v2"),
					Wui::Tr("panel.ui_designer.upgrade.detail", "Add document and node keys. Save keeps the original as .bak."));
				entries.push_back({Action::ConfirmUpgrade, "ui_designer.upgrade.confirm",
					Wui::Tr("panel.ui_designer.upgrade.confirm", "Add keys"), {}, editable, 28});
			}
		}

		float total = 0;
		for (const auto& entry : entries) total += entry.Height;
		const float height = std::min(total + 8, std::max(32.0f, viewport.y - 8));
		const float x = std::clamp(anchor.X, 4.0f, std::max(4.0f, viewport.x - width - 4));
		const float y = std::clamp(anchor.Y + anchor.H + 4, 4.0f, std::max(4.0f, viewport.y - height - 4));
		const Wui::WuiRect panel {x, y, width, height};
		const Wui::WuiRect content {x + 4, y + 4, width - 8, height - 8};
		using namespace Wui;
		WuiWidgetsDetail::WuiDeferredPopupScope popup(ctx);
		ctx.RegisterOverlayRect(panel);
		Wui::DrawPanelSurface(ctx, panel, theme);
		Wui::BeginScrollArea(ctx, content, total, m_DocumentMenuScroll, theme, Wui::HashId("ui_designer.document.scroll"));
		float top = content.Y - m_DocumentMenuScroll;
		Action picked = Action::None;
		for (const auto& entry : entries)
		{
			const Wui::WuiRect row {content.X, top, content.W - 12, entry.Height};
			const auto id = Wui::HashId(entry.Key);
			if (entry.Command == Action::None)
			{
				Wui::Label(ctx, {row.X + 8, top + 4}, Wui::EllipsizeMiddleToWidth(ctx, entry.Label, textWidth, theme.FontSizeSmall),
					theme.TextMuted, theme.FontSizeSmall);
				Wui::LabelWrapped(ctx, {row.X + 8, top + 24}, entry.Value, textWidth, theme.Text, theme.FontSizeSmall, theme);
				Wui::WuiAccessNode info;
				info.Id = id; info.Kind = "property"; info.Label = entry.Label; info.Value = entry.Value;
				info.Rect = row; info.Interactive = false;
				Wui::WuiAccessibility::Get().Register(info);
				Wui::Tooltip(ctx, row, entry.Label + "\n" + entry.Value);
			}
			else
			{
				if (Wui::MenuItem(ctx, id, row, Wui::EllipsizeMiddleToWidth(ctx, entry.Label, textWidth, theme.FontSizeBody),
					entry.Enabled, theme)) picked = entry.Command;
				Wui::Tooltip(ctx, row, entry.Value.empty() ? entry.Label : entry.Value);
			}
			top += row.H;
		}
		Wui::EndScrollArea(ctx);
		ctx.PushHoverBlocker(panel);
		popup.Collect();
		if (!ctx.HitTestRaw(anchor, ctx.Input().MousePos)) ctx.ClosePopupsOnOutsideClick({menu}, panel);

		switch (picked)
		{
		case Action::None: return;
		case Action::Info:
			m_ShowDocumentInfo = !m_ShowDocumentInfo;
			m_DocumentMenuScroll = 0;
			return;
		case Action::Code:
		{
			std::error_code ec;
			const auto logical = std::filesystem::relative(m_Path, ContentRoot(), ec).generic_u8string();
			if (ec || logical.empty() || logical.find("../") == 0)
				m_Status = Wui::Tr("panel.ui_designer.source.outside", "The source is outside the project content folder");
			else
			{
				const auto* node = SelectedNode();
				const auto offset = node ? UI::UiLuauDocument::NodeOffset(m_Session->Source(),
					node->NodeKey.empty() ? node->Id : node->NodeKey) : 0;
				ScriptEditorPanel::RequestSourceLocation(logical, offset == std::string::npos ? 0 : offset);
				host.OpenScriptEditor(logical);
			}
			break;
		}
		case Action::Copy:
		{
			m_ConfirmUpgrade = false;
			if (!m_ConversionPath.empty()) { m_ConversionPath.clear(); return; }
			const auto stem = luau ? m_Path.stem().stem() : m_Path.stem();
			const std::string extension = luau ? ".wui" : ".ui.luau";
			auto candidate = m_Path.parent_path() / stem;
			candidate += extension;
			std::error_code ec;
			for (int i = 1; i < 10000 && std::filesystem::exists(candidate, ec); ++i)
			{
				candidate = m_Path.parent_path() / stem;
				candidate += "-" + std::to_string(i) + extension;
			}
			m_ConversionPath = std::move(candidate);
			return;
		}
		case Action::ConfirmCopy:
		{
			CommitNodeEdit();
			const auto path = m_ConversionPath;
			auto copy = m_Document;
			std::string error;
			auto created = UI::RekeyUiDocument(copy, &error) ? UiDocumentSession::Create(path, copy, &error) : nullptr;
			if (!created) m_Status = error;
			else
			{
				m_RecentScanned = false;
				m_ConversionPath.clear();
				host.OpenAsset(path.lexically_relative(ContentRoot()).generic_u8string());
			}
			break;
		}
		case Action::Upgrade:
			m_ConversionPath.clear();
			m_ConfirmUpgrade = !m_ConfirmUpgrade;
			return;
		case Action::ConfirmUpgrade:
		{
			CommitNodeEdit();
			const auto before = m_Document;
			UI::EnsureUiDocumentIdentity(m_Document);
			PushDocumentUndo(Wui::Tr("panel.ui_designer.upgrade", "Upgrade v2"), before);
			m_ScreenDirty = true;
			break;
		}
		}
		ctx.ClosePopup(menu);
	}

	void UiDesignerPanel::DrawSelectionDetails(Wui::WuiContext& ctx, const Wui::WuiRect& rect,
		PanelHost& host, float& y, bool readOnly)
	{
		const auto& theme = host.Theme();
		const auto* node = SelectedNode();
		const float width = std::max(16.0f, rect.W - 16);
		const auto note = [&](const std::string& message, const Wui::WuiColor& color) {
			y += Wui::LabelWrapped(ctx, {rect.X + 4, y + 4}, message, width, color, theme.FontSizeSmall, theme) + 12;
		};
		if (readOnly && m_Session && !m_Session->Valid()) note(m_Session->Diagnostic(), theme.Warning);
		if (!node)
		{
			note(Wui::Tr("panel.ui_designer.inspect_hint", "Select a control in the outline to inspect it."), theme.TextMuted);
			return;
		}
		if (UI::IsUiComponentInstance(*node))
			if (const auto* expanded = m_Screen.Document().FindNode(node->Id)) node = expanded;
		const auto owner = "ui_designer.details." + LayoutIdentity() + (node->NodeKey.empty() ? node->Id : node->NodeKey) + ".";
		const auto group = [&](const char* key, const std::string& label, bool& open) {
			Wui::PropertyGroupHeaderDesc desc;
			desc.Label = desc.A11yLabel = label;
			desc.Open = open;
			if (Wui::PropertyGroupHeader(ctx, Wui::HashId(key), {rect.X, y, width, 24}, desc, theme).Toggled) open = !open;
			y += 28;
			return open;
		};
		const auto field = [&](const std::string& key, const std::string& label, const std::string& value) {
			const float labelW = std::floor(width * 0.36f);
			const float valueW = std::max(8.0f, width - labelW - 8);
			const float h = std::max(24.0f, Wui::MeasureWrappedTextHeight(value, valueW, theme.FontSizeSmall) + 8);
			const Wui::WuiRect row {rect.X + 4, y, width, h};
			Wui::Label(ctx, {row.X, y + 4}, Wui::EllipsizeMiddleToWidth(ctx, label, labelW, theme.FontSizeSmall),
				theme.TextMuted, theme.FontSizeSmall);
			Wui::LabelWrapped(ctx, {row.X + labelW + 8, y + 4}, value, valueW, theme.Text, theme.FontSizeSmall, theme);
			Wui::WuiAccessNode item;
			item.Id = Wui::HashId((owner + key).c_str());
			item.Kind = "property"; item.Label = label; item.Value = value; item.Rect = row; item.Interactive = false;
			item.Tooltip = label + "\n" + value;
			Wui::WuiAccessibility::Get().Register(item);
			Wui::Tooltip(ctx, row, item.Tooltip);
			y += h;
		};
		if (readOnly)
		{
			field("id", Wui::Tr("panel.ui_designer.node.id", "Id"), node->Id);
			if (!node->NodeKey.empty()) field("key", Wui::Tr("panel.ui_designer.node_key", "Node key"), node->NodeKey);
			if (group("panel.ui_designer.section.bind", Wui::Tr("panel.ui_designer.section.bind", "Bind"), m_ShowBindSection))
			{
				if (node->Bind.empty()) note(Wui::Tr("panel.ui_designer.bind.empty", "No bindings."), theme.TextMuted);
				for (size_t i = 0; i < node->Bind.size(); ++i)
					field("bind." + std::to_string(i), node->Bind[i].Target, node->Bind[i].Source);
			}
			if (group("panel.ui_designer.section.on", Wui::Tr("panel.ui_designer.section.on", "On"), m_ShowOnSection))
			{
				if (node->On.empty()) note(Wui::Tr("panel.ui_designer.on.empty", "No commands."), theme.TextMuted);
				for (size_t i = 0; i < node->On.size(); ++i)
					field("on." + std::to_string(i), node->On[i].Event, node->On[i].Command);
			}
		}
		if (!group("ui_designer.runtime", Wui::Tr("panel.ui_designer.runtime", "Live values"), m_ShowRuntime)) return;

		// A simulation can navigate to another document. Match the file and stable
		// identities before exposing any overrides, even if the aliases coincide.
		const auto* live = m_SimulationTab && m_Simulation ? &m_Simulation->Host : UiHost::GetActive();
		std::error_code ec;
		const bool same = live && live->Enabled() && live->Screen().Document().DocumentKey == m_Document.DocumentKey &&
			(m_Path.u8string() == live->DocumentPath() ||
				std::filesystem::equivalent(m_Path, std::filesystem::u8path(live->DocumentPath()), ec));
		const auto* active = same ? live->Screen().Document().FindNode(node->Id) : nullptr;
		if (active && active->NodeKey != node->NodeKey) active = nullptr;
		if (!active) note(Wui::Tr("panel.ui_designer.runtime.inactive",
			"Showing authored values. Run this page in Play or Simulate to compare live values."), theme.TextMuted);

		std::set<std::string> properties;
		for (const auto& prop : node->Props) properties.insert(prop.Name);
		for (const auto& binding : node->Bind) properties.insert(binding.Target);
		if (active)
		{
			for (const auto& prop : active->Props) properties.insert(prop.Name);
			for (const auto& entry : live->PropertyOverrides().Entries())
				if (entry.NodeId == node->Id) properties.insert(entry.Property);
		}
		if (properties.empty()) note(Wui::Tr("panel.ui_designer.no_props", "No properties are declared for this type."), theme.TextMuted);
		const auto inherited = Wui::Tr("panel.ui_designer.source.inherited", "Inherited");
		const auto liveLabel = Wui::Tr("panel.ui_designer.source.live", "Live");
		for (const auto& key : properties)
		{
			const auto* prop = node->FindProp(key);
			std::string value = prop ? prop->Value : inherited;
			if (prop && UI::IsUiTokenRef(prop->Value))
			{
				const auto resolved = UI::ResolveUiToken(m_Document, key, prop->Value);
				if (resolved.Ok) value += " → " + resolved.Value;
			}
			if (active)
			{
				const auto* runtime = live->PropertyOverrides().Find(node->Id, key);
				const auto* base = active->FindProp(key);
				std::string actual = runtime ? *runtime : base ? base->Value : inherited;
				if (UI::IsUiTokenRef(actual))
				{
					const auto resolved = UI::ResolveUiToken(live->Screen().Document(), key, actual);
					if (resolved.Ok) actual = resolved.Value;
				}
				value += "\n" + liveLabel + "  " + actual;
			}
			field("prop." + key, key, value);
		}
	}
}
