#include "WUI/Panels/UiDesignerPanel.h"

#include "World/WUI/WuiAccessibility.h"
#include "World/WUI/WuiLocalization.h"

#include <algorithm>
#include <array>

namespace World
{
	void UiDesignerPanel::RenderConflicts(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host)
	{
		if (!m_Session || rect.W < 120 || rect.H < 64) return;
		const auto& theme = host.Theme();
		Wui::PanelBackground(ctx, rect, theme.WindowBg);
		const auto& conflicts = m_Session->Conflicts();
		const std::array<std::string, 3> headers { Wui::Tr("panel.ui_designer.merge.base", "Original"),
			Wui::Tr("panel.ui_designer.merge.current", "Shared draft"), Wui::Tr("panel.ui_designer.merge.incoming", "Incoming") };
		const Wui::WuiRect content { rect.X + 8, rect.Y + 8, rect.W - 16, rect.H - 48 };
		const bool stacked = rect.W < 520;
		const float column = stacked ? content.W - 24 : (content.W - 40) / 3;
		const float textWidth = column - 16;
		struct Row
		{
			std::array<float, 3> Heights {};
			float Height = 0;
			float TitleHeight = 0;
		};
		std::vector<Row> rows;
		float total = 0;
		for (const auto& field : conflicts)
		{
			Row row;
			row.TitleHeight = std::max(24.0f, Wui::MeasureWrappedTextHeight(field.Path, content.W - 24, theme.FontSizeBody) + 8);
			const std::string* values[] = { &field.Base, &field.Current, &field.Candidate };
			for (int i = 0; i < 3; ++i)
			{
				row.Heights[i] = 64 + std::max(20.0f, Wui::MeasureWrappedTextHeight(*values[i], textWidth, theme.FontSizeBody));
				row.Height = stacked ? row.Height + row.Heights[i] + 4 : std::max(row.Height, row.Heights[i]);
			}
			total += row.TitleHeight + row.Height + 12;
			rows.push_back(row);
		}
		Wui::BeginScrollArea(ctx, content, total, m_ConflictScroll, theme, Wui::HashId("ui_designer.conflicts.scroll"));
		float y = content.Y - m_ConflictScroll;
		for (size_t index = 0; index < conflicts.size(); ++index)
		{
			const auto& field = conflicts[index];
			const auto& row = rows[index];
			const std::string* values[] = { &field.Base, &field.Current, &field.Candidate };
			Wui::LabelWrapped(ctx, { content.X + 4, y + 4 }, field.Path, content.W - 24, theme.TextBright, theme.FontSizeBody, theme);
			y += row.TitleHeight;
			float cellY = y;
			for (int i = 0; i < 3; ++i)
			{
				const auto choice = i == 1 ? UiMergeChoice::Current : UiMergeChoice::Candidate;
				const auto found = m_Choices.find(field.Path);
				const bool selected = i != 0 && found != m_Choices.end() && found->second == choice;
				const float x = content.X + 4 + (stacked ? 0 : i * (column + 8));
				const float height = stacked ? row.Heights[i] : row.Height;
				const Wui::WuiRect box { x, cellY, column, height };
				Wui::PanelBackground(ctx, box, selected ? theme.Selection : theme.PanelBg, theme.Radius);
				Wui::Label(ctx, { x + 8, cellY + 4 }, headers[i], selected ? theme.Accent : theme.TextMuted, theme.FontSizeSmall);
				Wui::LabelWrapped(ctx, { x + 8, cellY + 24 }, *values[i], textWidth, theme.Text, theme.FontSizeBody, theme);
				const auto id = "ui_designer.merge." + field.Path + "." + std::to_string(i);
				Wui::WuiAccessNode access;
				access.Id = Wui::HashId(id.c_str());
				access.Window = Wui::WuiAccessibility::Get().CurrentWindow();
				access.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
				access.Kind = "property"; access.Label = field.Path + " / " + headers[i];
				access.Value = *values[i]; access.Rect = box; access.Interactive = false;
				Wui::WuiAccessibility::Get().Register(access);
				if (i != 0 && !(field.RejectOnly && i == 2) && Wui::ButtonEx(ctx, Wui::HashId((id + ".choose").c_str()),
					{ x + 8, cellY + height - 32, textWidth, 24 },
					field.RejectOnly ? Wui::Tr("panel.ui_designer.merge.reject", "Reject all incoming changes") :
					i == 1 ? Wui::Tr("panel.ui_designer.merge.keep", "Keep draft") :
						Wui::Tr("panel.ui_designer.merge.take", "Use incoming"), theme, !m_ReadOnly, selected, field.Path))
					m_Choices[field.Path] = choice;
				if (stacked) cellY += height + 4;
			}
			y += row.Height + 12;
		}
		Wui::EndScrollArea(ctx);
		const bool ready = !conflicts.empty() && std::all_of(conflicts.begin(), conflicts.end(),
			[this](const auto& field) { return m_Choices.count(field.Path) > 0; });
		const Wui::WuiRect apply { rect.X + rect.W - 112, rect.Y + rect.H - 32, 104, 24 };
		if (rect.W > 232)
		{
			const auto summary = m_Session->ConflictSource() + "   " + std::to_string(m_Choices.size())
				+ " / " + std::to_string(conflicts.size());
			Wui::LabelWithTerm(ctx, { rect.X + 12, apply.Y + 4 }, summary, {}, theme.TextMuted,
				theme.FontSizeBody, theme, rect.W - 140);
		}
		if (Wui::ButtonEx(ctx, Wui::HashId("ui_designer.merge.apply"), apply,
			Wui::Tr("panel.ui_designer.merge.apply", "Apply"), theme, ready && !m_ReadOnly, ready,
			Wui::Tr("panel.ui_designer.merge.tip", "Resolve each conflict. Undo preserves unrelated external edits.")))
		{
			std::string error;
			const bool ok = m_Session->Resolve(m_Choices, m_SessionRevision, &error);
			SyncSession();
			m_Status = ok ? Wui::Tr("panel.ui_designer.merge.done", "Merged into the draft. Save to commit.") : error;
		}
	}
}
