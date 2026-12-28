#include "WUI/Panels/UiDesignerPanel.h"
#include "World/UI/UiNodeRemap.h"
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
		if (m_Session->TextInvalid()) m_SourceDetails = true;
		if (m_HasDocument && m_Session->Valid()) RebuildScreen();
	}

	void UiDesignerPanel::RenderSourceBar(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host)
	{
		const auto& theme = host.Theme();
		Wui::PanelBackground(ctx, rect, theme.PanelBg);
		Wui::ClipScope clip(ctx, rect);
		if (m_ChoosingTemplate)
		{
			const bool wide = rect.W >= 568;
			const auto menu = Wui::Tr("panel.ui_designer.new.menu", "Menu");
			const auto cancel = Wui::Tr("panel.ui_designer.new.cancel", "Cancel");
			const float available = std::max(0.0f, rect.W - 16 - 64);
			const float width = std::min(128.0f, std::floor(available / (wide ? 4.0f : 2.0f)) - 4);
			const float origin = rect.X + 8;
			const auto option = [&](int index, const char* id, bool isMenu, bool luau) {
				const int col = wide ? index : index % 2;
				const int row = wide ? 0 : index / 2;
				const auto label = (isMenu ? menu : std::string("HUD")) + (luau ? "  .ui.luau" : "  .wui");
				const auto tooltip = (isMenu ? Wui::Tr("panel.ui_designer.new.menu.tip", "Create a menu layout") :
					Wui::Tr("panel.ui_designer.new.hud.tip", "Create an in-game overlay")) +
					(luau ? Wui::Tr("panel.ui_designer.new.luau.tip", " with editable Luau declarations") :
						Wui::Tr("panel.ui_designer.new.wui.tip", " as a layout asset"));
				if (Wui::ButtonEx(ctx, Wui::HashId(id), {origin + col * (width + 4), rect.Y + 4 + row * 28,
					std::max(0.0f, width), 24}, label, theme, !host.IsReadOnlyMode(), false, tooltip))
					CreateNewDocument(isMenu, luau);
			};
			option(0, "ui_designer.new.hud.wui", false, false);
			option(1, "ui_designer.new.hud.luau", false, true);
			option(2, "ui_designer.new.menu.wui", true, false);
			option(3, "ui_designer.new.menu.luau", true, true);
			if (Wui::ButtonEx(ctx, Wui::HashId("ui_designer.new.cancel"),
				{origin + (wide ? 4 : 2) * (width + 4), rect.Y + 4, 64, 24},
				cancel, theme, true, false, cancel + " (Esc)"))
				m_ChoosingTemplate = false;
			return;
		}
		float x = rect.X + 8;
		auto button = [&](const char* id, const std::string& name, float width, bool selected, const std::string& hint,
			bool enabled = true)
		{
			if (x + width > rect.X + rect.W - 4) return false;
			const Wui::WuiRect box { x, rect.Y + 4, width, 24 };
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
				m_SimulationTab = m_SourceDetails = false;
				if (m_Simulation) { m_Simulation->Host.CancelInput(); m_Simulation->Keyboard = false; m_Simulation->LastPaint = {}; }
			}
			if (button("ui_designer.sim.run", Wui::Tr("panel.ui_designer.sim.run", "Simulate"), 88, m_SimulationTab,
				Wui::Tr("panel.ui_designer.sim.run.tip", "Interact with the draft. Gameplay requests are recorded locally."),
				m_Simulation || (m_Session->Valid() && !m_Session->HasConflicts())))
			{
				if (!m_Simulation) StartSimulation(host);
				m_SimulationTab = m_Simulation != nullptr;
				m_SourceDetails = false;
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
				return;
			}
			if (button("ui_designer.entry.project", Wui::Tr("panel.ui_designer.entry.project", "Project UI"), 92, false,
				Wui::Tr("panel.ui_designer.entry.project.tip", "Choose a default UI for this project. Layout edits do not affect startup.")))
				host.OpenUiEntry(false);
			if (button("ui_designer.entry.level", Wui::Tr("panel.ui_designer.entry.level", "Level UI"), 84, false,
				Wui::Tr("panel.ui_designer.entry.level.tip", "Inherit the project setting, override this level or use script control")))
				host.OpenUiEntry(true);
		}
		if (m_Session)
		{
			const bool luau = UiDocumentSession::IsLuau(m_Path);
			const std::string source = (luau ? "Luau" : ".wui") + std::string("  v") + std::to_string(m_Document.FormatVersion);
			if (button("ui_designer.source", source, 84, m_SourceDetails,
				Wui::Tr("panel.ui_designer.source.tip", "Inspect the source, bindings and active game values")))
			{
				m_SourceDetails = !m_SourceDetails;
				m_ReviewConflicts = false;
			}
			if (luau && button("ui_designer.source.jump", Wui::Tr("panel.ui_designer.source.jump", "Edit code"),
				88, false, Wui::Tr("panel.ui_designer.source.jump.tip", "Open the selected declaration in the script editor")))
			{
				std::error_code ec;
				auto logical = std::filesystem::relative(m_Path, ContentRoot(), ec).generic_string();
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
			}
			if (m_HasDocument && !m_ConfirmUpgrade && button("ui_designer.source.convert",
				Wui::Tr("panel.ui_designer.source.convert", "Convert copy"), 108, !m_ConversionPath.empty(),
				Wui::Tr("panel.ui_designer.source.convert.tip", "Review a separate layout in the other format. The original stays unchanged."),
				!m_ReadOnly && m_Session->Valid() && !m_Session->HasConflicts()))
			{
				if (!m_ConversionPath.empty()) m_ConversionPath.clear();
				else
				{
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
				}
			}
			if (!m_ConversionPath.empty())
			{
				const auto preview = m_ConversionPath.filename().string() + "    " +
					Wui::Tr("panel.ui_designer.source.copy.detail",
						"New document and node keys. Keep aliases, bindings and actions. Handwritten code stays in the original.");
				if (button("ui_designer.source.convert.confirm", Wui::Tr("panel.ui_designer.source.copy", "Create copy"),
					100, true, preview, !m_ReadOnly && m_Session->Valid() && !m_Session->HasConflicts()))
				{
					const auto path = m_ConversionPath;
					auto copy = m_Document;
					std::string error;
					auto created = UI::RekeyUiDocument(copy, &error)
						? UiDocumentSession::Create(path, copy, &error) : nullptr;
					if (!created) m_Status = error;
					else
					{
						m_SourceDetails = false;
						m_RecentScanned = false;
						LoadFrom(path);
					}
				}
				Wui::Label(ctx, { x + 4, rect.Y + 8 }, preview, theme.Warning, theme.FontSizeSmall);
				return;
			}
			if (m_HasDocument && m_Document.FormatVersion == 1)
			{
				if (button("ui_designer.upgrade", Wui::Tr("panel.ui_designer.upgrade", "Upgrade v2"), 104,
					m_ConfirmUpgrade, Wui::Tr("panel.ui_designer.upgrade.tip", "Preview stable keys before applying the upgrade"), !m_ReadOnly))
					m_ConfirmUpgrade = !m_ConfirmUpgrade;
				if (m_ConfirmUpgrade)
				{
					if (button("ui_designer.upgrade.confirm", Wui::Tr("panel.ui_designer.upgrade.confirm", "Add keys"),
						88, true, Wui::Tr("panel.ui_designer.upgrade.detail", "Add document and node keys. Save keeps the original as .bak."), !m_ReadOnly))
					{
						auto before = m_Document;
						UI::EnsureUiDocumentIdentity(m_Document);
						PushDocumentUndo(Wui::Tr("panel.ui_designer.upgrade", "Upgrade v2"), before);
						m_ConfirmUpgrade = false;
					}
					Wui::Label(ctx, { x + 4, rect.Y + 8 }, Wui::Tr("panel.ui_designer.upgrade.detail",
						"Add document and node keys. Save keeps the original as .bak."), theme.Warning, theme.FontSizeSmall);
					return;
				}
			}
		}
		if (m_Session)
		{
			const std::string status = m_Path.filename().u8string() + "    r" + std::to_string(m_SessionRevision)
				+ (m_Session->Dirty() ? "  *" : "");
			Wui::Label(ctx, { x + 8, rect.Y + 8 }, status, theme.TextMuted, theme.FontSizeSmall);
		}
	}

	void UiDesignerPanel::RenderSourceDetails(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host)
	{
		const auto& theme = host.Theme();
		if (rect.W < 80 || rect.H < 24) return;
		std::vector<std::pair<std::string, std::string>> entries;
		entries.emplace_back(Wui::Tr("panel.ui_designer.source.file", "Source"), m_Path.u8string());
		if (!m_Session->Valid()) entries.emplace_back(Wui::Tr("panel.ui_designer.source.issue", "Diagnostic"), m_Session->Diagnostic());
		entries.emplace_back(Wui::Tr("panel.ui_designer.source.document", "Document"), m_Document.DocumentKey);
		entries.emplace_back(Wui::Tr("panel.ui_designer.source.theme", "Theme"), m_Document.Theme);
		if (const auto* node = SelectedNode())
		{
			entries.emplace_back(Wui::Tr("panel.ui_designer.node_key", "Node key"), node->NodeKey);
			entries.emplace_back(Wui::Tr("panel.ui_designer.node.id", "Id"), node->Id);
			for (const auto& binding : node->Bind) entries.emplace_back("Bind." + binding.Target, binding.Source);
			for (const auto& command : node->On) entries.emplace_back("On." + command.Event, command.Command);
			auto* live = UiHost::GetActive();
			std::error_code ec;
			const bool same = live && live->Enabled() && std::filesystem::equivalent(m_Path, std::filesystem::u8path(live->DocumentPath()), ec)
				&& live->Screen().Document().DocumentKey == m_Document.DocumentKey;
			std::set<std::string> properties;
			for (const auto& p : node->Props) properties.insert(p.Name);
			for (const auto& b : node->Bind) properties.insert(b.Target);
			for (const auto& key : properties)
			{
				const auto* prop = node->FindProp(key);
				const auto inherited = Wui::Tr("panel.ui_designer.source.inherited", "Inherited");
				std::string value = prop ? prop->Value : inherited;
				if (prop && UI::IsUiTokenRef(prop->Value))
				{
					const auto resolved = UI::ResolveUiToken(m_Document, key, prop->Value);
					if (resolved.Ok) value += " → " + resolved.Value;
				}
				if (same)
				{
					const auto* active = live->Screen().Document().FindNode(node->Id);
					if (active && active->NodeKey == node->NodeKey)
						if (const auto* runtime = live->PropertyOverrides().Find(node->Id, key))
							value += "    " + Wui::Tr("panel.ui_designer.source.live", "Live") + "  " + *runtime;
				}
				entries.emplace_back("Props." + key, std::move(value));
			}
		}
		const float labelWidth = std::min(192.0f, rect.W * 0.36f);
		const float width = std::max(24.0f, rect.W - labelWidth - 40.0f);
		std::vector<float> heights;
		float content = 8;
		for (const auto& entry : entries)
		{
			heights.push_back(std::max(28.0f, Wui::MeasureWrappedTextHeight(entry.second, width, theme.FontSizeBody) + 12.0f));
			content += heights.back();
		}
		Wui::BeginScrollArea(ctx, rect, content, m_SourceScroll, theme, Wui::HashId("ui_designer.sources.scroll"));
		float y = rect.Y + 4 - m_SourceScroll;
		for (size_t i = 0; i < entries.size(); ++i)
		{
			const auto& [name, value] = entries[i];
			const Wui::WuiRect row { rect.X + 8, y, rect.W - 24, heights[i] };
			Wui::LabelWithTerm(ctx, { row.X, y + 4 }, name, {}, theme.TextMuted, theme.FontSizeBody, theme, labelWidth - 4);
			Wui::LabelWrapped(ctx, { row.X + labelWidth, y + 4 }, value, width, theme.Text, theme.FontSizeBody, theme);
			Wui::WuiAccessNode item;
			item.Id = Wui::HashId(("ui_designer.source." + name).c_str());
			item.Window = Wui::WuiAccessibility::Get().CurrentWindow();
			item.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
			item.Kind = "property"; item.Label = name; item.Value = value; item.Rect = row;
			item.Interactive = false;
			Wui::WuiAccessibility::Get().Register(item);
			y += heights[i];
		}
		Wui::EndScrollArea(ctx);
	}
}
