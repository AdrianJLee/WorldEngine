#include "WUI/Panels/UiDesignerPanel.h"
#include "WUI/Panels/ScriptEditorPanel.h"
#include "World/UI/UiHost.h"
#include "World/UI/UiLuauDocument.h"
#include "World/WUI/WuiAccessibility.h"
#include "World/WUI/WuiLocalization.h"
#include "World/WUI/WuiWidgets.h"

#include <algorithm>
#include <set>

namespace World
{
	void UiDesignerPanel::SyncSession()
	{
		if (!m_Session || m_SessionRevision == m_Session->Revision()) return;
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

	void UiDesignerPanel::RenderInspectorTabs(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host)
	{
		if (!m_HasDocument || rect.H < 64 || rect.W < 192)
		{
			RenderProperties(ctx, rect, host);
			return;
		}
		const auto& theme = host.Theme();
		const std::string names[] = { Wui::Tr("panel.ui_designer.tab.properties", "Properties"),
			Wui::Tr("panel.ui_designer.tab.game", "Game style"), Wui::Tr("panel.ui_designer.tab.art", "AI art") };
		const float width = (rect.W - 8.0f) / 3.0f;
		for (int index = 0; index < 3; ++index)
		{
			if (Wui::ButtonEx(ctx, Wui::HashId(("ui_designer.tab." + std::to_string(index)).c_str()),
				{ rect.X + index * (width + 4.0f), rect.Y, width, 24 }, names[index], theme,
				true, index == m_InspectorTab, names[index]))
			{
				CommitNodeEdit();
				m_InspectorTab = index;
			}
		}
		const Wui::WuiRect area { rect.X, rect.Y + 28, rect.W, rect.H - 28 };
		if (m_InspectorTab == 1) DrawGameTools(ctx, area, host);
		else if (m_InspectorTab == 2) DrawArtTools(ctx, area, host);
		else RenderProperties(ctx, area, host);
	}

	void UiDesignerPanel::RenderSourceBar(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host)
	{
		const auto& theme = host.Theme();
		Wui::PanelBackground(ctx, rect, theme.PanelBg);
		Wui::ClipScope clip(ctx, rect);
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
					copy.DocumentKey.clear();
					copy.ForEachNode([](UI::UiNode& node, const std::string&) { node.NodeKey.clear(); });
					UI::EnsureUiDocumentIdentity(copy);
					std::string error;
					auto created = UiDocumentSession::Create(path, copy, &error);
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
		if (button("ui_designer.new.kind", m_NewMenu ? Wui::Tr("panel.ui_designer.new.menu", "Menu") : "HUD", 72,
			m_NewMenu, Wui::Tr("panel.ui_designer.new.kind", "New template: switch between HUD and menu")))
			m_NewMenu = !m_NewMenu;
		if (button("ui_designer.new.format", m_NewLuau ? ".ui.luau" : ".wui", 84, m_NewLuau,
			Wui::Tr("panel.ui_designer.new.format", "New layout format. A typed file extension takes priority.")))
			m_NewLuau = !m_NewLuau;
		if (m_Session)
		{
			const std::string status = m_Path.filename().string() + "    r" + std::to_string(m_SessionRevision)
				+ (m_Session->Dirty() ? "  *" : "");
			Wui::Label(ctx, { x + 8, rect.Y + 8 }, status, theme.TextMuted, theme.FontSizeSmall);
		}
	}

	void UiDesignerPanel::RenderSourceDetails(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host)
	{
		const auto& theme = host.Theme();
		if (rect.W < 80 || rect.H < 24) return;
		std::vector<std::pair<std::string, std::string>> entries;
		entries.emplace_back(Wui::Tr("panel.ui_designer.source.file", "Source"), m_Path.string());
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
			const bool same = live && live->Enabled() && std::filesystem::equivalent(m_Path, live->DocumentPath(), ec)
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
