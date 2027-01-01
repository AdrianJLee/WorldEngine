#include "wldpch.h"
#include "WUI/Panels/WorkspaceLogPanel.h"

#include "World/Core/Log.h"
#include "World/WUI/Widgets/WuiChrome.h"
#include "World/WUI/WuiAccessibility.h"
#include "World/WUI/WuiLocalization.h"

#include <algorithm>
#include <limits>

namespace World
{
	namespace
	{
		bool MatchesLogFilter(const std::string& line, const std::string& filter)
		{
			// Match non-ASCII UTF-8 bytes literally, without depending on the process locale.
			const auto fold = [](unsigned char c) { return c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c; };
			return filter.empty() || std::search(line.begin(), line.end(), filter.begin(), filter.end(),
				[fold](char a, char b) { return fold(a) == fold(b); }) != line.end();
		}
	}

	void WorkspaceLogPanel::OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host)
	{
		const auto& theme = host.Theme();
		constexpr float pad = 8.f, gap = 4.f, height = 24.f, rowHeight = 20.f;
		const float width = std::max(0.f, rect.W - pad * 2);
		if (width <= 0.f || rect.H < height + gap) return;
		const bool stacked = width < 200.f && rect.H >= 2 * height + 3 * gap;
		const float actionWidth = std::min(88.f, stacked ? width : width * 0.5f);
		const Wui::WuiRect field { rect.X + pad, rect.Y + gap,
			stacked ? width : std::max(0.f, width - actionWidth - gap), height };
		const Wui::WuiRect action { stacked ? field.X : field.X + width - actionWidth,
			field.Y + (stacked ? height + gap : 0.f), actionWidth, height };
		const auto searchLabel = Wui::Tr("panel.workspace_tools.log.filter", "Filter log");
		const Wui::TextFieldA11y search { searchLabel, searchLabel };
		const auto oldFilter = m_Filter;
		Wui::TextField(ctx, Wui::HashId("workspace_log.filter"), field, m_Filter, theme, nullptr, &search);
		const bool filterChanged = oldFilter != m_Filter;
		if (Wui::ButtonEx(ctx, Wui::HashId("workspace_log.live"), action,
			m_Live ? Wui::Tr("panel.workspace_tools.log.pause", "Pause")
				: Wui::Tr("panel.workspace_tools.log.resume", "Resume"),
			theme, true, !m_Live, m_Live
				? Wui::Tr("panel.workspace_tools.log.pause.tip", "Freeze this view. Logging continues in the background.")
				: Wui::Tr("panel.workspace_tools.log.resume.tip", "Show the latest messages and follow new entries.")))
			m_Live = !m_Live;

		// The source is a rolling buffer. Keep a stable local snapshot when
		// reading older lines, even if other views are following a busy log.
		bool refresh = filterChanged;
		if (m_Live)
		{
			auto latest = Log::RecentLines((std::numeric_limits<size_t>::max)());
			if (latest != m_Lines)
			{
				m_Lines = std::move(latest);
				refresh = true;
			}
		}
		if (refresh)
		{
			m_Matches.clear();
			for (size_t i = 0; i < m_Lines.size(); ++i)
				if (MatchesLogFilter(m_Lines[i], m_Filter)) m_Matches.push_back(i);
		}

		const float top = action.Y + action.H + gap;
		Wui::WuiRect viewport { field.X, top, width, std::max(0.f, rect.Y + rect.H - top - gap) };
		if (viewport.H <= 0.f) return;
		if (m_Matches.empty())
		{
			const auto message = m_Lines.empty() ? Wui::Tr("panel.workspace_tools.log.empty", "No messages yet")
				: Wui::Tr("panel.workspace_tools.log.no_match", "No matching messages");
			Wui::EmptyState(ctx, viewport, {}, message, {}, {}, 0, theme);
			return;
		}
		const float content = rowHeight * static_cast<float>(m_Matches.size());
		const float maxScroll = std::max(0.f, content - viewport.H);
		if (filterChanged) m_Scroll = 0.f;
		if (m_Live) m_Scroll = maxScroll;
		if (maxScroll > 0.f && width > 24.f)
		{
			viewport.W -= 16.f;
			Wui::ScrollBar(ctx, Wui::HashId("workspace_log.bar"),
				{ viewport.X + viewport.W + gap, top, 12.f, viewport.H }, content, viewport.H, m_Scroll, theme);
		}
		Wui::BeginScrollArea(ctx, viewport, content, m_Scroll, theme, Wui::HashId("workspace_log.scroll"));
		if (m_Scroll < maxScroll - 0.5f) m_Live = false;
		auto& tree = Wui::WuiAccessibility::Get();
		const auto first = static_cast<size_t>(m_Scroll / rowHeight);
		for (size_t i = first; i < m_Matches.size(); ++i)
		{
			const float y = top + static_cast<float>(i) * rowHeight - m_Scroll;
			if (y >= top + viewport.H) break;
			const Wui::WuiRect row { viewport.X, y, viewport.W, rowHeight };
			const auto& line = m_Lines[m_Matches[i]];
			Wui::LiteralLabel(ctx, row, line, theme.Text, theme.FontSizeBody);
			if (!tree.Enabled()) continue;
			Wui::WuiAccessNode node;
			node.Id = Wui::HashId(("workspace_log.line." + std::to_string(m_Matches[i])).c_str());
			node.Window = tree.CurrentWindow();
			node.Panel = tree.CurrentPanel();
			node.Kind = "text";
			node.Value = line;
			node.Rect = Wui::IntersectRect(viewport, row);
			node.Interactive = false;
			tree.Register(node);
		}
		Wui::EndScrollArea(ctx);
	}
}
