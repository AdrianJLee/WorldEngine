#include "wldpch.h"
#include "World/WUI/Widgets/WuiChrome.h"

#include "World/WUI/WuiAccessibility.h"
#include "World/WUI/WuiLocalization.h"
#include "World/WUI/WuiWidgets_Internal.h"
#include "World/Core/KeyCodes.h"

#include <algorithm>
#include <cmath>

namespace World::Wui
{
	namespace
	{
		void PushText(WuiContext& ctx, const glm::vec2& pos, const std::string& text,
			const WuiColor& color, float size, bool bold = false)
		{
			ctx.Commands().push_back({ WuiDrawKind::Text, { pos.x, pos.y, 0, 0 }, color, 0.0f, 1.0f, text, size, bold });
		}

		void PushAxisLine(WuiContext& ctx, const glm::vec2& from, const glm::vec2& to,
			const WuiColor& color, float thickness)
		{
			const glm::vec2 d = to - from;
			const float length = glm::length(d);
			if (length < 1e-3f)
				return;
			const glm::vec2 n { -d.y / length * thickness * 0.5f, d.x / length * thickness * 0.5f };
			WuiDrawCommand command;
			command.Kind = WuiDrawKind::Quad;
			command.Color = color;
			command.Vertices = { from + n, to + n, to - n, from - n };
			ctx.Commands().push_back(std::move(command));
		}

		WuiColor ShadeAxisColor(const WuiColor& base, float depth)
		{
			const float toward = std::max(0.0f, std::min(1.0f, depth));
			const float bright = 0.72f + 0.28f * toward;
			const float alpha = 0.55f + 0.41f * toward;
			return WuiColor { base.R * bright, base.G * bright, base.B * bright, alpha };
		}
	}


	void PanelBackground(WuiContext& ctx, const WuiRect& rect, const WuiColor& color, float radius)
	{
		ctx.Commands().push_back({ WuiDrawKind::Rect, rect, color, radius });
	}

	void BarSurface(WuiContext& ctx, const WuiRect& rect, const WuiColor& fill, const WuiColor& border)
	{
		ctx.Commands().push_back({ WuiDrawKind::Rect, rect, fill, 0.0f });
		ctx.Commands().push_back({ WuiDrawKind::Rect, { rect.X, rect.Y + rect.H - 1.0f, rect.W, 1.0f }, border, 0.0f });
	}

	bool HoverRow(WuiContext& ctx, const WuiRect& rect, bool hovered, bool selected, const WuiTheme& theme,
		float radius)
	{
		if (selected)
			ctx.Commands().push_back({ WuiDrawKind::Rect, rect, theme.ButtonBg, radius });
		else if (hovered)
			ctx.Commands().push_back({ WuiDrawKind::Rect, rect, theme.ButtonHover, radius });
		return hovered;
	}

	void HighlightOutline(WuiContext& ctx, const WuiRect& rect, const WuiColor& color, float radius, float thickness)
	{
		ctx.Commands().push_back({ WuiDrawKind::RectOutline, rect, color, radius, thickness });
	}

	void DropZoneOverlay(WuiContext& ctx, const WuiRect& rect, float alpha, float radius)
	{
		ctx.Commands().push_back({ WuiDrawKind::Rect, rect, { 0.30f, 0.50f, 0.90f, alpha }, radius });
		ctx.Commands().push_back({ WuiDrawKind::RectOutline, rect, { 0.45f, 0.65f, 1.0f, 1.0f }, radius, 2.0f });
	}

	void SectionHeader(WuiContext& ctx, const WuiRect& rect, const std::string& title, const WuiColor& color,
		const WuiTheme& theme, float fontSize)
	{
		PushText(ctx, { rect.X, rect.Y + 2.0f }, LocalizeLiteral(title), color, fontSize);
		ctx.Commands().push_back({ WuiDrawKind::Rect, { rect.X, rect.Y + rect.H - 1.0f, rect.W, 1.0f }, theme.Border, 0.0f });
	}


	bool CollapsibleHeader(WuiContext& ctx, WuiId id, const WuiRect& rect, const std::string& title, bool& open,
		const WuiTheme& theme, const std::string& term, const std::string& trailing,
		const std::string& tooltip, float fontSize)
	{
		const bool focused = id != 0 && ctx.Focus() == id;
		const bool hovered = ctx.IsHovered(rect);
		const WuiColor fill = hovered ? theme.HoverBg : (open ? theme.ActiveBg : theme.PanelHeader);
		ctx.Commands().push_back({ WuiDrawKind::Rect, rect, fill, 2.0f });

		const float textSize = fontSize > 0.0f ? fontSize : theme.FontSizeBody;
		const float trailingSize = std::max(theme.FontSizeCaption, textSize - 2.0f);
		const float trailingWidth = trailing.empty() ? 0.0f : ctx.MeasureTextWidth(trailing, trailingSize) + 12.0f;
		const float titleBudget = std::max(40.0f, rect.W - 12.0f - trailingWidth);
		Wui::LabelWithTerm(ctx, { rect.X + 6.0f, rect.Y + (rect.H - textSize) * 0.5f - 2.0f },
			(open ? "- " : "+ ") + LocalizeLiteral(title), term, theme.Text, textSize, theme, titleBudget);
		if (!trailing.empty())
			PushText(ctx, { rect.X + rect.W - trailingWidth + 4.0f, rect.Y + (rect.H - trailingSize) * 0.5f },
				LocalizeLiteral(trailing), theme.TextMuted, trailingSize);

		bool toggled = false;
		if ((ctx.IsClicked(rect)) || (focused
				&& (ctx.WasKeyPressed(KeyCodes::Enter) || ctx.WasKeyPressed(KeyCodes::Space))))
			toggled = true;
		if (hovered)
		{
			ctx.SetCursor(WuiCursor::Hand);
			if (!tooltip.empty())
				Tooltip(ctx, rect, tooltip);
		}
		if (toggled)
			open = !open;

		if (id != 0)
		{
			WuiAccessNode node;
			node.Id = id;
			node.Window = WuiAccessibility::Get().CurrentWindow();
			node.Panel = WuiAccessibility::Get().CurrentPanel();
			node.Kind = "button";
			node.Label = title;
			node.Value = open ? "open" : "closed";
			node.Tooltip = tooltip;
			node.Rect = rect;
			node.Enabled = true;
			node.Interactive = true;
			node.Focused = focused;
			WuiAccessibility::Get().Register(node);
		}
		ctx.RegisterFocusable(id, rect);
		DrawFocusRing(ctx, rect, id, theme);
		return toggled;
	}

	bool TreeChevron(WuiContext& ctx, WuiId id, const WuiRect& rect, bool expanded,
		const WuiTheme& theme, const std::string& tooltip)
	{
		const bool focused = id != 0 && ctx.Focus() == id;
		const bool hovered = ctx.IsHovered(rect);
		const bool pressed = hovered && ctx.Input().MouseDown[0];

		if (hovered)
		{
			ctx.SetCursor(WuiCursor::Hand);
			if (!tooltip.empty())
				Tooltip(ctx, rect, tooltip);
		}

		if (pressed)
		{
			ctx.Commands().push_back({ WuiDrawKind::Rect, rect, theme.ActiveBg, 3.0f });
		}
		else if (hovered)
		{
			ctx.Commands().push_back({ WuiDrawKind::Rect, rect, theme.HoverBg, 3.0f });
		}

		const float cx = std::round(rect.X + rect.W * 0.5f);
		const float cy = std::round(rect.Y + rect.H * 0.5f);
		const WuiColor iconColor = pressed ? theme.Accent : (hovered ? theme.Text : (expanded ? theme.Text : theme.TextMuted));

		WuiDrawCommand cmd;
		cmd.Kind = WuiDrawKind::Quad;
		cmd.Color = iconColor;

		if (expanded)
		{
			const float halfBase = 4.0f;
			cmd.Vertices[0] = { cx - halfBase, cy - 2.5f };
			cmd.Vertices[1] = { cx + halfBase, cy - 2.5f };
			cmd.Vertices[2] = { cx, cy + 2.5f };
			cmd.Vertices[3] = cmd.Vertices[2];
		}
		else
		{
			const float halfBase = 4.0f;
			cmd.Vertices[0] = { cx - 2.5f, cy - halfBase };
			cmd.Vertices[1] = { cx + 2.5f, cy };
			cmd.Vertices[2] = { cx - 2.5f, cy + halfBase };
			cmd.Vertices[3] = cmd.Vertices[2];
		}
		ctx.Commands().push_back(std::move(cmd));

		if (id != 0)
		{
			WuiAccessNode node;
			node.Id = id;
			node.Window = WuiAccessibility::Get().CurrentWindow();
			node.Panel = WuiAccessibility::Get().CurrentPanel();
			node.Kind = "button";
			node.Label = expanded ? "collapse" : "expand";
			node.Value = expanded ? "open" : "closed";
			node.Tooltip = tooltip;
			node.Rect = rect;
			node.Enabled = true;
			node.Interactive = true;
			node.Focused = focused;
			WuiAccessibility::Get().Register(node);

			ctx.RegisterFocusable(id, rect);
			DrawFocusRing(ctx, rect, id, theme);
		}

		const bool keyActivated = focused && (ctx.WasKeyPressed(KeyCodes::Enter) || ctx.WasKeyPressed(KeyCodes::Space));
		return (hovered && ctx.Input().MouseClicked[0]) || keyActivated;
	}


	void Badge(WuiContext& ctx, const WuiRect& rect, const std::string& text, const WuiColor& fill,
		const WuiColor& textColor, const WuiTheme& theme, float fontSize, bool bold, float radius)
	{
		const float size = fontSize > 0.0f ? fontSize : theme.FontSizeCaption;
		const float corner = radius >= 0.0f ? radius : std::min(rect.W, rect.H) * 0.5f;
		ctx.Commands().push_back({ WuiDrawKind::Rect, rect, fill, corner });
		const float textWidth = ctx.MeasureTextWidth(text, size);
		PushText(ctx, { rect.X + (rect.W - textWidth) * 0.5f, rect.Y + (rect.H - size) * 0.5f },
			text, textColor, size, bold);
	}

	void Icon(WuiContext& ctx, const WuiRect& rect, uint64_t textureId, const WuiRect& uv,
		const WuiColor& tint, const WuiTheme& theme, float radius)
	{
		if (textureId != 0)
		{
			ctx.Commands().push_back({ WuiDrawKind::Image, rect, tint, 0.0f, 1.0f, "", 15.0f, false, textureId, uv });
			return;
		}
		ctx.Commands().push_back({ WuiDrawKind::Rect, rect, theme.ContentBg, radius });
		const WuiRect cells[2] = {
			{ rect.X + rect.W * 0.5f, rect.Y, rect.W * 0.5f, rect.H * 0.5f },
			{ rect.X, rect.Y + rect.H * 0.5f, rect.W * 0.5f, rect.H * 0.5f } };
		for (const WuiRect& cell : cells)
			ctx.Commands().push_back({ WuiDrawKind::Rect, cell, theme.ButtonHover, 0.0f });
		ctx.Commands().push_back({ WuiDrawKind::RectOutline, rect, theme.Border, radius, 1.0f });
	}


	AttachTagResult AttachTag(WuiContext& ctx, const WuiRect& rect, const std::string& title, bool active,
		bool closable, const WuiTheme& theme, float fontSize)
	{
		AttachTagResult result;
		result.Rect = rect;
		const float closeSize = 13.0f;
		result.CloseRect = { rect.X + rect.W - closeSize - 5.0f, rect.Y + (rect.H - closeSize) * 0.5f, closeSize, closeSize };
		result.Hovered = ctx.IsHovered(rect);
		result.CloseHovered = closable && ctx.IsHovered(result.CloseRect);

		if (active)
		{
			ctx.Commands().push_back({ WuiDrawKind::Rect, rect, theme.ActiveBg, 3.0f });
			ctx.Commands().push_back({ WuiDrawKind::RectOutline, rect, theme.BorderStrong, 3.0f, 1.0f });
		}
		else if (result.Hovered)
		{
			ctx.Commands().push_back({ WuiDrawKind::Rect, rect, theme.HoverBg, 3.0f });
			ctx.Commands().push_back({ WuiDrawKind::RectOutline, rect, theme.Border, 3.0f, 1.0f });
		}
		else
		{
			ctx.Commands().push_back({ WuiDrawKind::Rect, rect,
				WuiColor { theme.PanelHeader.R * 0.75f, theme.PanelHeader.G * 0.75f, theme.PanelHeader.B * 0.75f, 0.45f }, 3.0f });
			ctx.Commands().push_back({ WuiDrawKind::RectOutline, rect,
				WuiColor { theme.Border.R, theme.Border.G, theme.Border.B, 0.65f }, 3.0f, 1.0f });
		}
		if (result.Hovered)
			ctx.SetCursor(WuiCursor::Hand);

		const float maxTextWidth = std::max(0.0f, rect.W - (closable ? (closeSize + 14.0f) : 12.0f));
		const float tagFontSize = (fontSize == 13.0f) ? 12.5f : fontSize;
		const std::string shownTitle = EllipsizeToWidth(ctx, title, maxTextWidth, tagFontSize);
		if (shownTitle != title && result.Hovered)
			Wui::Tooltip(ctx, rect, title);

		PushText(ctx, { rect.X + 7.0f, rect.Y + 4.0f }, shownTitle,
			active ? theme.Text : theme.TextMuted, tagFontSize);

		if (!closable)
		{
			result.Clicked = ctx.IsClicked(rect);
			return result;
		}

		const WuiColor closeBg = result.CloseHovered ? theme.Danger : theme.Transparent;
		ctx.Commands().push_back({ WuiDrawKind::Rect, result.CloseRect, closeBg, 2.5f });
		if (result.CloseHovered)
			ctx.SetCursor(WuiCursor::Hand);

		const WuiColor closeTextColor = result.CloseHovered ? theme.TextBright : theme.Text;
		PushText(ctx, { result.CloseRect.X + 2.5f, result.CloseRect.Y - 1.0f }, "x", closeTextColor, 11.5f);
		result.CloseClicked = ctx.IsClicked(result.CloseRect);
		result.Clicked = !result.CloseClicked && ctx.IsClicked(rect);
		return result;
	}


	DockTabBarResult DockTabBar(WuiContext& ctx, const WuiRect& area, const std::vector<DockTab>& tabs,
		const WuiTheme& theme, float tabHeight, float maxTabWidth, float minTabWidth)
	{
		DockTabBarResult result;
		ctx.Commands().push_back({ WuiDrawKind::Rect, { area.X, area.Y, area.W, tabHeight }, theme.PanelHeader, 0.0f });
		result.BarHovered = ctx.IsHovered(area);
		if (tabs.empty())
			return result;

		const float slot = std::max(1.0f, (area.W - 8.0f) / static_cast<float>(tabs.size()));
		if (tabs.size() == 1 || slot >= minTabWidth)
		{
			const float width = std::min(maxTabWidth, slot);
			float x = area.X + 4.0f;
			for (size_t i = 0; i < tabs.size(); ++i)
			{
				const DockTab& tab = tabs[i];
				const WuiRect tabRect { x, area.Y + 2.0f, width, tabHeight - 2.0f };
				const WuiRect closeRect { tabRect.X + tabRect.W - 18.0f, tabRect.Y + 4.0f, 14.0f, 14.0f };
				const bool hovered = ctx.IsHovered(tabRect);
				if (hovered)
					result.Hovered = static_cast<int>(i);

				if (tab.Active)
					ctx.Commands().push_back({ WuiDrawKind::Rect, tabRect, theme.PanelBg, 2.0f });
				else if (hovered)
					ctx.Commands().push_back({ WuiDrawKind::Rect, tabRect, theme.ButtonHover, 2.0f });
				if (hovered)
					ctx.SetCursor(WuiCursor::Hand);

				const float maxTabTitleWidth = std::max(0.0f, width - 26.0f);
				const std::string shownTabTitle = EllipsizeToWidth(ctx, tab.Title, maxTabTitleWidth, 14.0f);
				if (shownTabTitle != tab.Title && hovered)
					Wui::Tooltip(ctx, tabRect, tab.Title);

				PushText(ctx, { tabRect.X + 6.0f, tabRect.Y + 3.0f }, shownTabTitle, theme.Text, 14.0f, tab.Active);

				if (ctx.IsHovered(closeRect))
				{
					ctx.Commands().push_back({ WuiDrawKind::Rect, closeRect, theme.ButtonHover, 2.0f });
					ctx.SetCursor(WuiCursor::Hand);
				}
				PushText(ctx, { closeRect.X + 3.0f, closeRect.Y - 1.0f }, "x", theme.TextMuted, 13.0f);

				if (ctx.IsClicked(closeRect))
					result.Closed = static_cast<int>(i);
				else if (ctx.IsClicked(tabRect))
					result.Clicked = static_cast<int>(i);
				if (ctx.Input().MouseDown[0] && hovered && !ctx.IsHovered(closeRect))
					result.DragStart = static_cast<int>(i);
				x += width;
			}
			return result;
		}

		// Overflow handling
		const float overflowBtnW = 24.0f;
		const float availableForTabs = std::max(minTabWidth, area.W - 8.0f - overflowBtnW - 4.0f);
		const int maxVisible = std::max(1, static_cast<int>(availableForTabs / minTabWidth));
		const float width = std::min(maxTabWidth, availableForTabs / static_cast<float>(maxVisible));

		int activeIdx = 0;
		for (size_t i = 0; i < tabs.size(); ++i)
		{
			if (tabs[i].Active)
			{
				activeIdx = static_cast<int>(i);
				break;
			}
		}

		int startIdx = 0;
		if (activeIdx < maxVisible)
		{
			startIdx = 0;
		}
		else
		{
			startIdx = activeIdx - maxVisible + 1;
			if (startIdx + maxVisible > static_cast<int>(tabs.size()))
				startIdx = static_cast<int>(tabs.size()) - maxVisible;
			if (startIdx < 0)
				startIdx = 0;
		}
		const int endIdx = std::min(static_cast<int>(tabs.size()), startIdx + maxVisible);

		std::vector<int> overflowIndices;
		overflowIndices.reserve(tabs.size() - static_cast<size_t>(endIdx - startIdx));
		for (int i = 0; i < startIdx; ++i)
			overflowIndices.push_back(i);
		for (int i = endIdx; i < static_cast<int>(tabs.size()); ++i)
			overflowIndices.push_back(i);
		result.OverflowCount = static_cast<int>(overflowIndices.size());

		float x = area.X + 4.0f;
		for (int i = startIdx; i < endIdx; ++i)
		{
			const DockTab& tab = tabs[static_cast<size_t>(i)];
			const WuiRect tabRect { x, area.Y + 2.0f, width, tabHeight - 2.0f };
			const WuiRect closeRect { tabRect.X + tabRect.W - 18.0f, tabRect.Y + 4.0f, 14.0f, 14.0f };
			const bool hovered = ctx.IsHovered(tabRect);
			if (hovered)
				result.Hovered = i;

			if (tab.Active)
				ctx.Commands().push_back({ WuiDrawKind::Rect, tabRect, theme.PanelBg, 2.0f });
			else if (hovered)
				ctx.Commands().push_back({ WuiDrawKind::Rect, tabRect, theme.ButtonHover, 2.0f });
			if (hovered)
				ctx.SetCursor(WuiCursor::Hand);

			const float maxTabTitleWidth = std::max(0.0f, width - 26.0f);
			const std::string shownTabTitle = EllipsizeToWidth(ctx, tab.Title, maxTabTitleWidth, 14.0f);
			if (shownTabTitle != tab.Title && hovered)
				Wui::Tooltip(ctx, tabRect, tab.Title);

			PushText(ctx, { tabRect.X + 6.0f, tabRect.Y + 3.0f }, shownTabTitle, theme.Text, 14.0f, tab.Active);

			if (ctx.IsHovered(closeRect))
			{
				ctx.Commands().push_back({ WuiDrawKind::Rect, closeRect, theme.ButtonHover, 2.0f });
				ctx.SetCursor(WuiCursor::Hand);
			}
			PushText(ctx, { closeRect.X + 3.0f, closeRect.Y - 1.0f }, "x", theme.TextMuted, 13.0f);

			if (ctx.IsClicked(closeRect))
				result.Closed = i;
			else if (ctx.IsClicked(tabRect))
				result.Clicked = i;
			if (ctx.Input().MouseDown[0] && hovered && !ctx.IsHovered(closeRect))
				result.DragStart = i;
			x += width;
		}

		// Overflow "..." button
		const WuiRect overflowBtn { area.X + area.W - 4.0f - overflowBtnW, area.Y + 2.0f, overflowBtnW, tabHeight - 2.0f };
		const WuiId popupId = HashId("dock.tabbar.overflow") ^ (tabs.front().Id ? tabs.front().Id : 0x7A13u);
		const bool popupOpen = ctx.IsPopupOpen(popupId);
		const bool btnHovered = ctx.IsHovered(overflowBtn);

		if (popupOpen)
			ctx.Commands().push_back({ WuiDrawKind::Rect, overflowBtn, theme.ActiveBg, 2.0f });
		else if (btnHovered)
			ctx.Commands().push_back({ WuiDrawKind::Rect, overflowBtn, theme.ButtonHover, 2.0f });
		else
			ctx.Commands().push_back({ WuiDrawKind::Rect, overflowBtn,
				WuiColor { theme.PanelHeader.R * 0.75f, theme.PanelHeader.G * 0.75f, theme.PanelHeader.B * 0.75f, 0.45f }, 2.0f });
		ctx.Commands().push_back({ WuiDrawKind::RectOutline, overflowBtn,
			popupOpen ? theme.BorderStrong : theme.Border, 2.0f, 1.0f });

		if (btnHovered)
		{
			ctx.SetCursor(WuiCursor::Hand);
			Wui::Tooltip(ctx, overflowBtn, LocalizeLiteral("More tabs...") + " (" + std::to_string(overflowIndices.size()) + ")");
		}

		PushText(ctx, { overflowBtn.X + (overflowBtn.W - 12.0f) * 0.5f, overflowBtn.Y + 2.0f }, "...", theme.Text, 13.0f);

		if (ctx.IsClicked(overflowBtn))
		{
			if (popupOpen)
				ctx.CloseAllPopups();
			else
				ctx.OpenPopup(popupId);
		}

		if (popupOpen)
		{
			WuiRect menuPanel;
			float maxItemTextW = 100.0f;
			for (int origIdx : overflowIndices)
			{
				const float tw = ctx.MeasureTextWidth(tabs[static_cast<size_t>(origIdx)].Title, 13.0f);
				maxItemTextW = std::max(maxItemTextW, tw);
			}
			const float menuW = std::clamp(maxItemTextW + 54.0f, 160.0f, 320.0f);
			const glm::vec2 pinnedPos { overflowBtn.X + overflowBtn.W - menuW, overflowBtn.Y + overflowBtn.H + 2.0f };

			if (BeginContextMenu(ctx, popupId, pinnedPos, menuW, overflowIndices.size(), &menuPanel, theme))
			{
				for (int origIdx : overflowIndices)
				{
					const DockTab& oTab = tabs[static_cast<size_t>(origIdx)];
					const WuiRect itemRect = ContextMenuNextItem(ctx, 24.0f);
					const WuiRect itemCloseRect { itemRect.X + itemRect.W - 20.0f, itemRect.Y + 4.0f, 16.0f, 16.0f };
					const bool itemHovered = ctx.IsHovered(itemRect);
					const bool closeHovered = ctx.IsHovered(itemCloseRect);

					if (itemHovered && !closeHovered)
						ctx.Commands().push_back({ WuiDrawKind::Rect, itemRect, theme.HoverBg, 2.0f });

					if (oTab.Active)
					{
						const float boxSize = 12.0f;
						const WuiRect indicatorBox { itemRect.X + 6.0f, itemRect.Y + (itemRect.H - boxSize) * 0.5f, boxSize, boxSize };
						ctx.Commands().push_back({ WuiDrawKind::Rect, indicatorBox, theme.Accent, 2.0f });
						const WuiColor checkCol = theme.WindowBg;
						LineSegment(ctx, { indicatorBox.X + 2.5f, indicatorBox.Y + 6.0f },
							{ indicatorBox.X + 5.0f, indicatorBox.Y + 8.5f }, checkCol, 1.4f);
						LineSegment(ctx, { indicatorBox.X + 5.0f, indicatorBox.Y + 8.5f },
							{ indicatorBox.X + 9.5f, indicatorBox.Y + 3.0f }, checkCol, 1.4f);
					}

					const float textX = itemRect.X + (oTab.Active ? 22.0f : 8.0f);
					const float textMaxW = std::max(0.0f, itemCloseRect.X - textX - 4.0f);
					const std::string text = EllipsizeToWidth(ctx, oTab.Title, textMaxW, 13.0f);
					PushText(ctx, { textX, itemRect.Y + 4.0f }, text,
						oTab.Active ? theme.Text : theme.TextMuted, 13.0f);

					if (closeHovered)
					{
						ctx.Commands().push_back({ WuiDrawKind::Rect, itemCloseRect, theme.Danger, 2.0f });
						ctx.SetCursor(WuiCursor::Hand);
					}
					PushText(ctx, { itemCloseRect.X + 4.0f, itemCloseRect.Y + 1.0f }, "x",
						closeHovered ? theme.TextBright : theme.TextMuted, 12.0f);

					if (ctx.IsClicked(itemCloseRect))
					{
						result.Closed = origIdx;
						ctx.CloseAllPopups();
					}
					else if (ctx.IsClicked(itemRect))
					{
						result.Clicked = origIdx;
						ctx.CloseAllPopups();
					}
				}
				EndContextMenu(ctx, popupId, menuPanel, theme);
			}
		}

		return result;
	}

	SplitterResult Splitter(WuiContext& ctx, const WuiRect& area, bool row, const WuiTheme& theme,
		bool dragging, float thickness)
	{
		SplitterResult result;
		const WuiRect handle = row
			? WuiRect { area.X, area.Y, thickness, area.H }
			: WuiRect { area.X, area.Y, area.W, thickness };
		result.Hovered = ctx.IsHovered(handle);
		result.Active = dragging;
		if (result.Hovered || dragging)
			ctx.Commands().push_back({ WuiDrawKind::Rect, handle, theme.Border, 0.0f });
		if (result.Hovered)
			ctx.SetCursor(row ? WuiCursor::ResizeEW : WuiCursor::ResizeNS);
		result.Position = row ? ctx.Input().MousePos.x : ctx.Input().MousePos.y;
		return result;
	}


	WuiRect Toolbar(WuiContext& ctx, const WuiRect& area, const WuiTheme& theme, float rounding, float alpha)
	{
		WuiColor bg = theme.PanelHeader;
		bg.A = alpha;
		ctx.Commands().push_back({ WuiDrawKind::Rect, area, bg, rounding });
		ctx.Commands().push_back({ WuiDrawKind::RectOutline, area, theme.Border, rounding, 1.0f });
		return { area.X + 4.0f, area.Y + 4.0f, std::max(0.0f, area.W - 8.0f), std::max(0.0f, area.H - 8.0f) };
	}

	bool ToolbarIconButton(WuiContext& ctx, WuiId id, const WuiRect& rect, uint64_t textureId,
		const WuiRect& uv, const std::string& fallbackLabel, const WuiTheme& theme, bool enabled)
	{
		const bool hovered = ctx.IsHovered(rect);
		const bool focused = enabled && ctx.Focus() == id;
		if (enabled)
			ctx.RegisterFocusable(id, rect);
		if (hovered && enabled)
		{
			ctx.Commands().push_back({ WuiDrawKind::Rect, rect, theme.ButtonHover, 3.0f });
			ctx.SetCursor(WuiCursor::Hand);
		}
		if (textureId != 0)
			ctx.Commands().push_back({ WuiDrawKind::Image, rect,
				enabled ? theme.TextBright : theme.TextDisabled,
				0.0f, 1.0f, "", 15.0f, false, textureId, uv });
		else
			PushText(ctx, { rect.X + 4.0f, rect.Y + rect.H * 0.5f - 8.0f }, fallbackLabel,
				enabled ? theme.Text : theme.TextDisabled, 13.0f);
		if (id != 0)
		{
			WuiAccessNode node;
			node.Id = id;
			node.Window = WuiAccessibility::Get().CurrentWindow();
			node.Panel = WuiAccessibility::Get().CurrentPanel();
			node.Kind = "button";
			node.Label = fallbackLabel;
			node.Rect = rect;
			node.Enabled = enabled;
			node.Interactive = enabled;
			node.Focused = focused;
			WuiAccessibility::Get().Register(node);
		}
		DrawFocusRing(ctx, rect, id, theme);
		const bool keyActivated = focused
			&& (ctx.WasKeyPressed(KeyCodes::Enter) || ctx.WasKeyPressed(KeyCodes::Space));
		return enabled && (ctx.IsClicked(rect) || keyActivated);
	}

	void ToolbarSeparator(WuiContext& ctx, const WuiRect& rect, const WuiTheme& theme)
	{
		ctx.Commands().push_back({ WuiDrawKind::Rect,
			{ rect.X + rect.W * 0.5f, rect.Y + 4.0f, 1.0f, std::max(0.0f, rect.H - 8.0f) }, theme.Border, 0.0f });
	}

	float DropdownButtonWidth(const WuiContext& ctx, const std::string& label,
		float fontSize, float minWidth)
	{
		const std::string localized = LocalizeLiteral(label);
		const float textW = ctx.MeasureTextWidth(localized, fontSize);
		constexpr float kExtra = 7.0f + 6.0f + 6.5f + 7.0f; // 26.5f
		return std::max(minWidth, textW + kExtra);
	}

	bool DropdownButton(WuiContext& ctx, WuiId id, const WuiRect& rect,
		const std::string& label, const WuiTheme& theme, bool open, float fontSize)
	{
		const std::string localizedLabel = LocalizeLiteral(label);
		const bool focused = id != 0 && ctx.Focus() == id;
		if (id != 0)
		{
			RegisterAccessNode(id, "button", rect, label, open ? "open" : "closed", true, true, focused);
			ctx.RegisterFocusable(id, rect);
		}

		const bool hovered = ctx.IsHovered(rect);
		const bool pressed = hovered && ctx.Input().MouseDown[0];
		const bool keyActivated = focused
			&& (ctx.WasKeyPressed(KeyCodes::Enter) || ctx.WasKeyPressed(KeyCodes::Space));

		if (hovered)
			ctx.SetCursor(WuiCursor::Hand);

		const WuiColor bg = (open || pressed) ? theme.ActiveBg : (hovered ? theme.ButtonHover : theme.ButtonBg);
		const WuiColor border = (open || pressed) ? theme.Accent : (hovered ? theme.BorderStrong : theme.Border);
		ctx.Commands().push_back({ WuiDrawKind::Rect, rect, bg, 3.0f });
		ctx.Commands().push_back({ WuiDrawKind::RectOutline, rect, border, 3.0f, 1.0f });

		constexpr float kPadLeft = 7.0f;
		constexpr float kPadRight = 7.0f;
		constexpr float kArrowW = 6.5f;
		constexpr float kArrowGap = 5.0f;

		const float maxTextW = std::max(0.0f, rect.W - kPadLeft - kPadRight - kArrowW - kArrowGap);
		const std::string shownText = EllipsizeToWidth(ctx, localizedLabel, maxTextW, fontSize);

		const WuiColor textCol = (open || pressed) ? theme.TextBright : theme.Text;
		const float textY = rect.Y + (rect.H - fontSize) * 0.5f;
		ctx.Commands().push_back({ WuiDrawKind::Text, { rect.X + kPadLeft, textY, 0, 0 },
			textCol, 0, 1.0f, shownText, fontSize, false });

		const float arrowRight = rect.X + rect.W - kPadRight;
		const float arrowCenterX = arrowRight - kArrowW * 0.5f;
		const float arrowCenterY = rect.Y + rect.H * 0.5f;
		const WuiColor arrowCol = (open || pressed) ? theme.Accent : (hovered ? theme.Text : theme.TextMuted);

		const float halfW = kArrowW * 0.5f;
		if (open)
		{
			LineSegment(ctx, { arrowCenterX - halfW, arrowCenterY + 1.7f },
				{ arrowCenterX, arrowCenterY - 1.7f }, arrowCol, 1.4f);
			LineSegment(ctx, { arrowCenterX, arrowCenterY - 1.7f },
				{ arrowCenterX + halfW, arrowCenterY + 1.7f }, arrowCol, 1.4f);
		}
		else
		{
			LineSegment(ctx, { arrowCenterX - halfW, arrowCenterY - 1.7f },
				{ arrowCenterX, arrowCenterY + 1.7f }, arrowCol, 1.4f);
			LineSegment(ctx, { arrowCenterX, arrowCenterY + 1.7f },
				{ arrowCenterX + halfW, arrowCenterY - 1.7f }, arrowCol, 1.4f);
		}

		DrawFocusRing(ctx, rect, id, theme);
		return (hovered && ctx.Input().MouseClicked[0]) || keyActivated;
	}


	namespace
	{
		struct AutoPopupSize
		{
			float W = 0.0f;
			float H = 0.0f;
		};

		struct AutoPopupFrame
		{
			WuiContext* Ctx = nullptr;
			WuiId Id = 0;
			size_t SurfaceStartIdx = 0;
			size_t SurfaceEndIdx = 0;
			glm::vec2 Origin { 0.0f };
			float MinWidth = 120.0f;
			float CurrentWidth = 120.0f;
			float Padding = 4.0f;
			float CursorY = 0.0f;
			float LastSpacing = 0.0f;
			bool HasRecordedRect = false;
			float RecordedMinY = 0.0f;
			float RecordedMaxY = 0.0f;
			std::vector<std::pair<size_t, size_t>> ExcludedRanges;
		};

		std::vector<AutoPopupFrame>& AutoPopupStack()
		{
			static std::vector<AutoPopupFrame> stack;
			return stack;
		}
	}

	void RecordAutoPopupRect(WuiContext& ctx, const WuiRect& rect)
	{
		auto& stack = AutoPopupStack();
		if (stack.empty())
			return;
		AutoPopupFrame& frame = stack.back();
		if (frame.Ctx != &ctx)
			return;
		if (rect.H <= 0.0f)
			return;
		// Only track vertical accumulation across rows.
		// Row widths are derived from container width; tracking horizontal extents
		// of layout rows would create a positive feedback expansion loop.
		if (!frame.HasRecordedRect)
		{
			frame.HasRecordedRect = true;
			frame.RecordedMinY = rect.Y;
			frame.RecordedMaxY = rect.Y + rect.H;
		}
		else
		{
			frame.RecordedMinY = std::min(frame.RecordedMinY, rect.Y);
			frame.RecordedMaxY = std::max(frame.RecordedMaxY, rect.Y + rect.H);
		}
	}

	bool BeginAutoPopup(WuiContext& ctx, WuiId id, const glm::vec2& originPos, float minWidth,
		WuiRect* panel, const WuiTheme& theme, float padding, float estimatedHeight)
	{
		if (!ctx.IsPopupOpen(id))
			return false;

		const float pad = std::max(2.0f, padding);
		const float safeMinW = std::max(80.0f, minWidth);
		const AutoPopupSize& remembered = ctx.Persist<AutoPopupSize>(id ^ 0xA070u, AutoPopupSize {});
		const float guessW = remembered.W > 1.0f ? std::max(safeMinW, remembered.W) : safeMinW;
		const float guessH = remembered.H > 1.0f ? std::max(28.0f, remembered.H)
			: std::max(28.0f, estimatedHeight);

		float x = originPos.x;
		float y = originPos.y;
		const glm::vec2 vp = ctx.ViewportSize();
		if (vp.x > 16.0f && vp.y > 16.0f)
		{
			x = std::clamp(x, 4.0f, std::max(4.0f, vp.x - guessW - 4.0f));
			y = std::clamp(y, 4.0f, std::max(4.0f, vp.y - guessH - 4.0f));
		}

		const WuiRect rect { x, y, guessW, guessH };
		if (panel)
			*panel = rect;

		ctx.PushOverlay();
		auto& cmds = ctx.Commands();
		const size_t startIdx = cmds.size();
		DrawPanelSurface(ctx, rect, theme);
		const size_t endIdx = cmds.size();

		AutoPopupFrame frame;
		frame.Ctx = &ctx;
		frame.Id = id;
		frame.SurfaceStartIdx = startIdx;
		frame.SurfaceEndIdx = endIdx;
		frame.Origin = { x, y };
		frame.MinWidth = safeMinW;
		frame.CurrentWidth = guessW;
		frame.Padding = pad;
		frame.CursorY = y + pad;
		AutoPopupStack().push_back(std::move(frame));
		return true;
	}

	WuiRect AutoPopupNextRow(WuiContext& ctx, float height, float spacing)
	{
		auto& stack = AutoPopupStack();
		if (stack.empty() || stack.back().Ctx != &ctx)
			return { 0.0f, 0.0f, 180.0f, height };
		AutoPopupFrame& frame = stack.back();
		const WuiRect row { frame.Origin.x + frame.Padding, frame.CursorY,
			std::max(16.0f, frame.CurrentWidth - frame.Padding * 2.0f), height };
		frame.CursorY += height + spacing;
		frame.LastSpacing = spacing;
		RecordAutoPopupRect(ctx, row);
		return row;
	}

	void AutoPopupAdvance(WuiContext& ctx, float deltaY)
	{
		auto& stack = AutoPopupStack();
		if (stack.empty() || stack.back().Ctx != &ctx)
			return;
		AutoPopupFrame& frame = stack.back();
		frame.CursorY += deltaY;
		frame.LastSpacing = 0.0f;
	}

	void AutoPopupSeparator(WuiContext& ctx, const WuiTheme& theme, float height)
	{
		const WuiRect row = AutoPopupNextRow(ctx, height, 0.0f);
		ContextMenuSeparator(ctx, row, theme);
	}

	WuiRect EndAutoPopup(WuiContext& ctx, WuiId id, const WuiTheme& theme,
		bool closeOnOutsideClick, const WuiRect* extraIgnoreRect)
	{
		(void)theme;
		auto& stack = AutoPopupStack();
		if (stack.empty() || stack.back().Ctx != &ctx || stack.back().Id != id)
		{
			ctx.PopOverlay();
			return {};
		}

		AutoPopupFrame frame = std::move(stack.back());
		stack.pop_back();

		auto& cmds = ctx.Commands();
		const size_t totalEnd = cmds.size();

		auto isExcluded = [&frame](size_t idx)
		{
			for (const auto& range : frame.ExcludedRanges)
				if (idx >= range.first && idx < range.second)
					return true;
			return false;
		};

		bool hasBoundsY = frame.HasRecordedRect;
		float minY = frame.RecordedMinY;
		float maxY = frame.RecordedMaxY;
		float maxContentW = frame.MinWidth;

		auto expandY = [&](float y0, float y1)
		{
			if (!hasBoundsY)
			{
				hasBoundsY = true;
				minY = y0;
				maxY = y1;
			}
			else
			{
				minY = std::min(minY, y0);
				maxY = std::max(maxY, y1);
			}
		};

		for (size_t idx = frame.SurfaceEndIdx; idx < totalEnd; ++idx)
		{
			if (isExcluded(idx))
				continue;
			const WuiDrawCommand& cmd = cmds[idx];
			if (cmd.Kind == WuiDrawKind::ClipPush || cmd.Kind == WuiDrawKind::ClipPop)
				continue;
			if (cmd.Kind == WuiDrawKind::Text)
			{
				const float tw = ctx.MeasureTextWidth(cmd.Text, cmd.FontSize, cmd.Family);
				const float th = std::max(cmd.FontSize, 15.0f) + 2.0f;
				expandY(cmd.Rect.Y, cmd.Rect.Y + th);
				// Content width: only left-anchored text items can legitimately expand the popup width.
				// Elements positioned near the right edge (arrows, shortcuts) are relative to row width
				// and must NOT feed back into container width expansion to prevent amplification loops.
				if (cmd.Rect.X <= frame.Origin.x + frame.Padding + 36.0f)
				{
					const float neededW = (cmd.Rect.X - frame.Origin.x) + tw + frame.Padding + 8.0f;
					maxContentW = std::max(maxContentW, neededW);
				}
			}
			else if (cmd.Kind == WuiDrawKind::Quad)
			{
				for (const glm::vec2& v : cmd.Vertices)
					expandY(v.y, v.y);
			}
			else
			{
				expandY(cmd.Rect.Y, cmd.Rect.Y + cmd.Rect.H);
			}
		}

		const float cursorEndY = frame.CursorY - frame.LastSpacing;
		if (cursorEndY > frame.Origin.y + frame.Padding + 0.5f)
			expandY(frame.Origin.y + frame.Padding, cursorEndY);

		const float finalW = maxContentW;
		const float finalH = hasBoundsY
			? std::max(28.0f, (maxY - frame.Origin.y) + frame.Padding)
			: 32.0f;

		float finalX = frame.Origin.x;
		float finalY = frame.Origin.y;
		const glm::vec2 vp = ctx.ViewportSize();
		if (vp.x > 16.0f && vp.y > 16.0f)
		{
			finalX = std::clamp(finalX, 4.0f, std::max(4.0f, vp.x - finalW - 4.0f));
			finalY = std::clamp(finalY, 4.0f, std::max(4.0f, vp.y - finalH - 4.0f));
		}
		const float dx = finalX - frame.Origin.x;
		const float dy = finalY - frame.Origin.y;
		if (std::abs(dx) > 0.01f || std::abs(dy) > 0.01f)
		{
			for (size_t idx = frame.SurfaceStartIdx; idx < totalEnd; ++idx)
			{
				if (isExcluded(idx))
					continue;
				WuiDrawCommand& cmd = cmds[idx];
				cmd.Rect.X += dx;
				cmd.Rect.Y += dy;
				if (cmd.Kind == WuiDrawKind::Quad)
				{
					for (glm::vec2& v : cmd.Vertices)
					{
						v.x += dx;
						v.y += dy;
					}
				}
			}
		}

		const WuiRect finalPanel { finalX, finalY, finalW, finalH };
		for (size_t idx = frame.SurfaceStartIdx; idx < frame.SurfaceEndIdx && idx < totalEnd; ++idx)
			cmds[idx].Rect = finalPanel;

		AutoPopupSize& remembered = ctx.Persist<AutoPopupSize>(id ^ 0xA070u, AutoPopupSize {});
		remembered.W = finalW;
		remembered.H = finalH;

		if (!stack.empty() && stack.back().Ctx == &ctx)
			stack.back().ExcludedRanges.emplace_back(frame.SurfaceStartIdx, totalEnd);

		ctx.RegisterOverlayRect(finalPanel);
		ctx.PushHoverBlocker(finalPanel);
		if (closeOnOutsideClick)
		{
			if (extraIgnoreRect && extraIgnoreRect->W > 0.0f && extraIgnoreRect->H > 0.0f)
			{
				if (!ctx.HitTestRaw(*extraIgnoreRect, ctx.Input().MousePos))
					ctx.ClosePopupsOnOutsideClick({ id }, finalPanel);
			}
			else
			{
				ctx.ClosePopupsOnOutsideClick({ id }, finalPanel);
			}
		}
		ctx.PopOverlay();
		return finalPanel;
	}

	bool BeginContextMenu(WuiContext& ctx, WuiId id, const glm::vec2& pinnedPos, float width,
		size_t itemCount, WuiRect* panel, const WuiTheme& theme)
	{
		const float estH = itemCount > 0 ? (static_cast<float>(itemCount) * 22.0f + 8.0f) : 40.0f;
		return BeginAutoPopup(ctx, id, pinnedPos, width, panel, theme, 4.0f, estH);
	}

	void EndContextMenu(WuiContext& ctx, WuiId id, const WuiRect& panel, const WuiTheme& theme)
	{
		(void)panel;
		EndAutoPopup(ctx, id, theme, true, nullptr);
	}

	WuiRect ContextMenuNextItem(WuiContext& ctx, float height)
	{
		return AutoPopupNextRow(ctx, height, 0.0f);
	}

	bool ContextMenuItem(WuiContext& ctx, WuiId id, const WuiRect& rect, const std::string& label,
		const WuiTheme& theme, bool enabled)
	{
		return MenuItem(ctx, id, rect, label, enabled, theme);
	}

	bool ContextMenuToggleItem(WuiContext& ctx, WuiId id, const WuiRect& rect, const std::string& label,
		bool checked, const WuiTheme& theme, bool enabled)
	{
		return MenuItem(ctx, id, rect, label, checked, enabled, theme);
	}

	void ContextMenuSeparator(WuiContext& ctx, const WuiRect& rect, const WuiTheme& theme)
	{
		RecordAutoPopupRect(ctx, rect);
		ctx.Commands().push_back({ WuiDrawKind::Rect,
			{ rect.X + 6.0f, rect.Y + rect.H * 0.5f, std::max(0.0f, rect.W - 12.0f), 1.0f }, theme.Border, 0.0f });
	}


	int Breadcrumb(WuiContext& ctx, const WuiRect& area, const std::string& path, const WuiTheme& theme,
		WuiId id)
	{
		int clicked = -1;
		const bool focused = id != 0 && ctx.Focus() == id;
		int cursor = -1;
		int keyboardActivated = -1;
		std::vector<std::string> segments;
		if (id != 0)
		{
			size_t scan = 0;
			while (scan <= path.size())
			{
				const size_t slash = path.find('/', scan);
				const std::string segment = path.substr(scan,
					slash == std::string::npos ? std::string::npos : slash - scan);
				if (!segment.empty())
					segments.push_back(segment);
				if (slash == std::string::npos)
					break;
				scan = slash + 1;
			}
			ctx.RegisterFocusable(id, area);
			int& stored = ctx.Persist<int>(DerivedChildId(id, ".cursor.", 0), 0);
			if (segments.empty())
				stored = 0;
			else
			{
				stored = std::max(0, std::min(stored, static_cast<int>(segments.size()) - 1));
				if (focused)
				{
					if (ctx.WasKeyPressed(KeyCodes::Left))
						stored = std::max(0, stored - 1);
					else if (ctx.WasKeyPressed(KeyCodes::Right))
						stored = std::min(static_cast<int>(segments.size()) - 1, stored + 1);
					if (ctx.WasKeyPressed(KeyCodes::Enter) || ctx.WasKeyPressed(KeyCodes::Space))
						keyboardActivated = stored;
				}
				cursor = stored;
			}
			WuiAccessNode node;
			node.Id = id;
			node.Window = WuiAccessibility::Get().CurrentWindow();
			node.Panel = WuiAccessibility::Get().CurrentPanel();
			node.Kind = "breadcrumb";
			node.Label = path;
			node.Value = cursor >= 0
				? ("segments=" + std::to_string(segments.size()) + " cursor=" + segments[static_cast<size_t>(cursor)])
				: std::string("segments=0");
			node.Rect = area;
			node.Enabled = true;
			node.Interactive = true;
			node.Focused = focused;
			WuiAccessibility::Get().Register(node);
		}
		float x = area.X + 2.0f;
		size_t start = 0;
		int index = 0;
		const float textW = 7.0f;
		while (start <= path.size())
		{
			const size_t slash = path.find('/', start);
			const std::string segment = path.substr(start, slash == std::string::npos ? std::string::npos : slash - start);
			if (!segment.empty())
			{
				const float w = textW * static_cast<float>(segment.size()) + 8.0f;
				const WuiRect item { x, area.Y, w, area.H };
				const bool hovered = ctx.IsHovered(item);
				const bool cursorHere = focused && index == cursor;
				if (hovered || cursorHere)
				{
					ctx.Commands().push_back({ WuiDrawKind::Rect, item, theme.ButtonHover, 2.0f });
					if (hovered)
						ctx.SetCursor(WuiCursor::Hand);
				}
				PushText(ctx, { item.X + 4.0f, item.Y + (item.H - 13.0f) * 0.5f }, segment,
					(hovered || cursorHere) ? theme.Text : theme.TextMuted, 13.0f);
				if (ctx.IsClicked(item))
					clicked = index;
				x += w;
				if (slash != std::string::npos)
				{
					PushText(ctx, { x + 2.0f, area.Y + (area.H - 13.0f) * 0.5f }, "/", theme.TextMuted, 13.0f);
					x += 10.0f;
				}
				++index;
			}
			if (slash == std::string::npos)
				break;
			start = slash + 1;
		}
		DrawFocusRing(ctx, area, id, theme);
		return keyboardActivated >= 0 ? keyboardActivated : clicked;
	}


	bool SearchField(WuiContext& ctx, WuiId id, const WuiRect& rect, std::string& buffer,
		const std::string& placeholder, const WuiTheme& theme)
	{
		const WuiRect glass { rect.X + 6.0f, rect.Y + rect.H * 0.5f - 5.0f, 8.0f, 8.0f };
		ctx.Commands().push_back({ WuiDrawKind::RectOutline, glass, theme.TextMuted, 4.0f, 1.0f });
		ctx.Commands().push_back({ WuiDrawKind::Rect, { glass.X + 7.0f, glass.Y + 7.0f, 4.0f, 1.0f }, theme.TextMuted, 0.0f });

		const WuiRect field { rect.X + 18.0f, rect.Y, std::max(20.0f, rect.W - 38.0f), rect.H };
		const WuiRect clearRect { rect.X + rect.W - 18.0f, rect.Y + rect.H * 0.5f - 7.0f, 14.0f, 14.0f };
		TextFieldA11y a11y;
		a11y.Label = placeholder;
		a11y.Placeholder = placeholder;
		if (id != 0)
		{
			ctx.RegisterFocusable(id, field);
			WuiAccessNode node;
			node.Id = id;
			node.Window = WuiAccessibility::Get().CurrentWindow();
			node.Panel = WuiAccessibility::Get().CurrentPanel();
			node.Kind = "text-field";
			node.Label = placeholder;
			node.Value = buffer.empty() ? placeholder : buffer;
			node.Rect = field;
			node.Enabled = true;
			node.Interactive = true;
			node.Focused = ctx.Focus() == id;
			WuiAccessibility::Get().Register(node);
		}
		bool submitted = false;
		if (buffer.empty())
		{
			ctx.Commands().push_back({ WuiDrawKind::Rect, field, theme.ButtonBg, 3.0f });
			ctx.Commands().push_back({ WuiDrawKind::RectOutline, field, theme.Border, 3.0f, 1.0f });
			PushText(ctx, { field.X + 6.0f, field.Y + (field.H - 13.0f) * 0.5f }, placeholder, theme.TextMuted, 13.0f);
			if (ctx.IsClicked(field))
				ctx.SetFocus(id);
			if (ctx.Focus() == id)
				submitted = TextField(ctx, id, field, buffer, theme, nullptr, &a11y);
		}
		else
		{
			submitted = TextField(ctx, id, field, buffer, theme, nullptr, &a11y);
			if (ctx.IsHovered(clearRect))
			{
				ctx.Commands().push_back({ WuiDrawKind::Rect, clearRect, theme.ButtonHover, 2.0f });
				ctx.SetCursor(WuiCursor::Hand);
			}
			PushText(ctx, { clearRect.X + 3.0f, clearRect.Y - 1.0f }, "x", theme.TextMuted, 12.0f);
			if (ctx.IsClicked(clearRect))
			{
				buffer.clear();
				ctx.SetFocus(0);
			}
		}
		return submitted;
	}


	ListViewResult ListView(WuiContext& ctx, const WuiRect& area, const std::vector<ListViewItem>& items,
		float rowHeight, float& scrollY, const WuiTheme& theme, WuiId id)
	{
		ListViewResult result;
		const float contentHeight = rowHeight * static_cast<float>(items.size()) + 8.0f;
		result.ItemRects.reserve(items.size());
		const bool focused = id != 0 && ctx.Focus() == id;
		if (id != 0 && !items.empty())
			ctx.RegisterFocusable(id, area);
		BeginScrollArea(ctx, area, contentHeight, scrollY, theme);
		if (id != 0 && !items.empty())
		{
			int selected = -1;
			for (size_t i = 0; i < items.size(); ++i)
			{
				if (items[i].Selected && !items[i].Disabled)
				{
					selected = static_cast<int>(i);
					break;
				}
			}
			const float bandTop = std::max(area.Y, area.Y + 4.0f - scrollY);
			const float bandBottom = std::min(area.Y + area.H,
				area.Y + 4.0f + rowHeight * static_cast<float>(items.size()) - scrollY);
			if (bandBottom > bandTop)
			{
				WuiAccessNode node;
				node.Id = id;
				node.Window = WuiAccessibility::Get().CurrentWindow();
				node.Panel = WuiAccessibility::Get().CurrentPanel();
				node.Kind = "list";
				node.Value = "items=" + std::to_string(items.size())
					+ (selected >= 0 ? " selected=" + items[static_cast<size_t>(selected)].Label : std::string());
				node.Rect = { area.X, bandTop, area.W, bandBottom - bandTop };
				node.Enabled = true;
				node.Interactive = true;
				node.Focused = focused;
				WuiAccessibility::Get().Register(node);
			}
		}
		for (size_t i = 0; i < items.size(); ++i)
		{
			const ListViewItem& item = items[i];
			const WuiRect row { area.X + 4.0f, area.Y + 4.0f + rowHeight * static_cast<float>(i) - scrollY,
				std::max(0.0f, area.W - 8.0f), rowHeight };
			result.ItemRects.push_back(row);
			if (row.Y + row.H < area.Y || row.Y > area.Y + area.H)
				continue;
			const float rowCenterY = row.Y + row.H * 0.5f;
			if (item.Id != 0 && rowCenterY >= area.Y && rowCenterY <= area.Y + area.H)
			{
				WuiAccessNode node;
				node.Id = item.Id;
				node.Window = WuiAccessibility::Get().CurrentWindow();
				node.Panel = WuiAccessibility::Get().CurrentPanel();
				node.Kind = "list-row";
				node.Label = item.Label;
				node.Value = item.SubLabel;
				if (!item.SubLabel.empty())
					node.Tooltip = item.Label + "\n" + item.SubLabel;
				node.Rect = row;
				node.Enabled = !item.Disabled;
				node.Interactive = !item.Disabled;
				node.Focused = focused && item.Selected;
				WuiAccessibility::Get().Register(node);
			}
			const bool hovered = !item.Disabled && ctx.IsHovered(row);
			if (hovered)
				result.Hovered = static_cast<int>(i);

			if (item.Selected)
				ctx.Commands().push_back({ WuiDrawKind::Rect, row, theme.PanelBg, 2.0f });
			else if (hovered)
				ctx.Commands().push_back({ WuiDrawKind::Rect, row, theme.ButtonHover, 2.0f });

			float textX = row.X + 6.0f;
			if (item.Icon != 0)
			{
				const float icon = 16.0f;
				ctx.Commands().push_back({ WuiDrawKind::Image,
					{ row.X + 4.0f, row.Y + (row.H - icon) * 0.5f, icon, icon },
					item.Disabled ? theme.TextDisabled : theme.TextBright, 0.0f, 1.0f, "", 15.0f, false, item.Icon, item.Uv });
				textX = row.X + 24.0f;
			}
			PushText(ctx, { textX, row.Y + (row.H - 14.0f) * 0.5f }, item.Label,
				item.Disabled ? theme.TextMuted : theme.Text, 14.0f, item.Selected);
			if (!item.SubLabel.empty())
			{
				const float labelW = ctx.MeasureTextWidth(item.Label, 14.0f);
				const float subW = ctx.MeasureTextWidth(item.SubLabel, 13.0f);
				const float idealSubX = row.X + row.W - 8.0f - subW;
				const float minSubX = textX + labelW + 8.0f;
				if (idealSubX >= minSubX)
				{
					PushText(ctx, { idealSubX, row.Y + (row.H - 13.0f) * 0.5f },
						item.SubLabel, theme.TextMuted, 13.0f);
				}
				else
				{
					const float availableSubW = (row.X + row.W - 8.0f) - minSubX;
					if (availableSubW >= 36.0f)
					{
						const std::string ellipsizedSub = Wui::EllipsizeMiddleToWidth(ctx, item.SubLabel, availableSubW, 13.0f);
						PushText(ctx, { minSubX, row.Y + (row.H - 13.0f) * 0.5f },
							ellipsizedSub, theme.TextMuted, 13.0f);
					}
				}
			}

			if (hovered && !item.SubLabel.empty())
				Tooltip(ctx, row, item.Label + "\n" + item.SubLabel);

			if (item.Disabled)
				continue;
			if (ctx.Input().MouseClicked[1] && hovered)
				result.ContextClicked = static_cast<int>(i);
			if (ctx.IsDoubleClicked(row))
				result.DoubleClicked = static_cast<int>(i);
			else if (ctx.IsClicked(row))
				result.Clicked = static_cast<int>(i);
		}
		if (focused && !items.empty())
		{
			int current = -1;
			for (size_t i = 0; i < items.size(); ++i)
			{
				if (items[i].Selected)
				{
					current = static_cast<int>(i);
					break;
				}
			}
			const auto enabledAt = [&items](int index)
			{
				return index >= 0 && index < static_cast<int>(items.size()) && !items[static_cast<size_t>(index)].Disabled;
			};
			int target = -1;
			if (ctx.WasKeyPressed(KeyCodes::Down))
			{
				for (int i = (current < 0 ? 0 : current + 1); i < static_cast<int>(items.size()); ++i)
					if (enabledAt(i)) { target = i; break; }
			}
			else if (ctx.WasKeyPressed(KeyCodes::Up))
			{
				for (int i = (current < 0 ? static_cast<int>(items.size()) - 1 : current - 1); i >= 0; --i)
					if (enabledAt(i)) { target = i; break; }
			}
			else if (ctx.WasKeyPressed(KeyCodes::Home))
			{
				for (int i = 0; i < static_cast<int>(items.size()); ++i)
					if (enabledAt(i)) { target = i; break; }
			}
			else if (ctx.WasKeyPressed(KeyCodes::End))
			{
				for (int i = static_cast<int>(items.size()) - 1; i >= 0; --i)
					if (enabledAt(i)) { target = i; break; }
			}
			if (target >= 0 && target != current)
				result.KeyMoveTo = target;
			if (result.KeyMoveTo < 0 && enabledAt(current)
				&& (ctx.WasKeyPressed(KeyCodes::Enter) || ctx.WasKeyPressed(KeyCodes::Space)))
				result.KeyActivate = current;
			DrawFocusRing(ctx, area, id, theme);
		}
		EndScrollArea(ctx);
		return result;
	}


	GridViewResult GridView(WuiContext& ctx, const WuiRect& area, const std::vector<GridViewItem>& items,
		float cellWidth, float cellHeight, float& scrollY, const WuiTheme& theme)
	{
		GridViewResult result;
		result.ItemRects.reserve(items.size());
		const int columns = std::max(1, static_cast<int>(area.W / std::max(1.0f, cellWidth)));
		const float slotW = area.W / static_cast<float>(columns);
		const int rows = static_cast<int>((items.size() + static_cast<size_t>(columns) - 1) / static_cast<size_t>(columns));
		const float contentHeight = cellHeight * static_cast<float>(rows) + 8.0f;
		BeginScrollArea(ctx, area, contentHeight, scrollY, theme);
		for (size_t i = 0; i < items.size(); ++i)
		{
			const GridViewItem& item = items[i];
			const int column = static_cast<int>(i) % columns;
			const int rowIndex = static_cast<int>(i) / columns;
			const WuiRect cell { area.X + slotW * static_cast<float>(column) + 4.0f,
				area.Y + 4.0f + cellHeight * static_cast<float>(rowIndex) - scrollY,
				std::max(0.0f, slotW - 8.0f), cellHeight - 4.0f };
			result.ItemRects.push_back(cell);
			if (cell.Y + cell.H < area.Y || cell.Y > area.Y + area.H)
				continue;
			const bool hovered = !item.Disabled && ctx.IsHovered(cell);
			if (hovered)
				result.Hovered = static_cast<int>(i);

			if (item.Selected)
				ctx.Commands().push_back({ WuiDrawKind::Rect, cell, theme.PanelBg, 3.0f });
			else if (hovered)
				ctx.Commands().push_back({ WuiDrawKind::Rect, cell, theme.ButtonHover, 3.0f });
			ctx.Commands().push_back({ WuiDrawKind::RectOutline, cell,
				item.Selected ? theme.Accent : theme.Border, 3.0f, 1.0f });

			if (item.Icon != 0)
			{
				const float icon = std::min(cell.W - 16.0f, cell.H - 30.0f);
				if (icon > 4.0f)
					ctx.Commands().push_back({ WuiDrawKind::Image,
						{ cell.X + (cell.W - icon) * 0.5f, cell.Y + 8.0f, icon, icon },
						item.Disabled ? theme.TextDisabled : theme.TextBright, 0.0f, 1.0f, "", 15.0f, false, item.Icon, item.Uv });
			}
			const float labelW = 7.0f * static_cast<float>(item.Label.size());
			PushText(ctx, { cell.X + std::max(4.0f, (cell.W - labelW) * 0.5f), cell.Y + cell.H - 20.0f },
				item.Label, item.Disabled ? theme.TextMuted : theme.Text, 13.0f, item.Selected);

			if (item.Disabled)
				continue;
			if (ctx.Input().MouseClicked[1] && hovered)
				result.ContextClicked = static_cast<int>(i);
			if (ctx.IsDoubleClicked(cell))
				result.DoubleClicked = static_cast<int>(i);
			else if (ctx.IsClicked(cell))
				result.Clicked = static_cast<int>(i);
		}
		EndScrollArea(ctx);
		return result;
	}


	TreeViewResult TreeView(WuiContext& ctx, const WuiRect& area, const std::vector<TreeViewItem>& items,
		float rowHeight, float& scrollY, const WuiTheme& theme, WuiId id)
	{
		TreeViewResult result;
		const float contentHeight = rowHeight * static_cast<float>(items.size()) + 8.0f;
		result.ItemRects.reserve(items.size());
		result.ArrowRects.reserve(items.size());
		BeginScrollArea(ctx, area, contentHeight, scrollY, theme);
		const bool focused = id != 0 && ctx.Focus() == id;
		if (id != 0)
		{
			ctx.RegisterFocusable(id, area);
			if (!items.empty())
			{
				int selected = -1;
				for (size_t i = 0; i < items.size(); ++i)
				{
					if (items[i].Selected && !items[i].Disabled)
					{
						selected = static_cast<int>(i);
						break;
					}
				}
				const float bandTop = std::max(area.Y, area.Y + 4.0f - scrollY);
				const float bandBottom = std::min(area.Y + area.H,
					area.Y + 4.0f + rowHeight * static_cast<float>(items.size()) - scrollY);
				if (bandBottom > bandTop)
				{
					WuiAccessNode node;
					node.Id = id;
					node.Window = WuiAccessibility::Get().CurrentWindow();
					node.Panel = WuiAccessibility::Get().CurrentPanel();
					node.Kind = "tree";
					node.Value = "items=" + std::to_string(items.size())
						+ (selected >= 0 ? " selected=" + items[static_cast<size_t>(selected)].Label : std::string());
					node.Rect = { area.X, bandTop, area.W, bandBottom - bandTop };
					node.Enabled = true;
					node.Interactive = true;
					node.Focused = focused;
					WuiAccessibility::Get().Register(node);
				}
			}
			if (focused)
				DrawFocusRing(ctx, area, id, theme);
		}
		for (size_t i = 0; i < items.size(); ++i)
		{
			const TreeViewItem& item = items[i];
			const int depth = std::max(0, item.Depth);
			constexpr float kIndentStep = 14.0f;
			constexpr float kArrowColumn = 18.0f;
			const float indent = 6.0f + static_cast<float>(depth) * kIndentStep;
			const WuiRect row { area.X + 2.0f + indent, area.Y + 4.0f + rowHeight * static_cast<float>(i) - scrollY,
				std::max(0.0f, area.W - 4.0f - indent), rowHeight };
			const WuiRect arrow { row.X, row.Y, kArrowColumn, rowHeight };
			result.ItemRects.push_back(row);
			result.ArrowRects.push_back(arrow);
			if (row.Y + row.H < area.Y || row.Y > area.Y + area.H)
				continue;

			const float labelX = row.X + 18.0f;
			const WuiRect labelRect { labelX, row.Y, std::max(0.0f, row.W - (labelX - row.X)), row.H };
			const float rowCenterY = row.Y + row.H * 0.5f;
			if (item.Id != 0 && rowCenterY >= area.Y && rowCenterY <= area.Y + area.H)
			{
				WuiAccessNode node;
				node.Id = item.Id;
				node.Window = WuiAccessibility::Get().CurrentWindow();
				node.Panel = WuiAccessibility::Get().CurrentPanel();
				node.Kind = "tree-item";
				node.Label = item.Label;
				node.Value = "depth=" + std::to_string(depth)
					+ " expanded=" + (item.Expanded ? "1" : "0")
					+ " children=" + (item.HasChildren ? "1" : "0");
				node.Rect = labelRect;
				node.Enabled = !item.Disabled;
				node.Interactive = !item.Disabled;
				node.Focused = focused && item.Selected;
				WuiAccessibility::Get().Register(node);
			}

			const bool hovered = !item.Disabled && ctx.IsHovered(row);
			for (int level = 1; level <= depth; ++level)
			{
				const float lineX = area.X + 2.0f + 6.0f + static_cast<float>(level - 1) * kIndentStep + 7.0f;
				ctx.Commands().push_back({ WuiDrawKind::Rect, { lineX, row.Y, 1.0f, row.H },
					{ theme.Border.R, theme.Border.G, theme.Border.B, 0.45f }, 0.0f });
			}
			if (item.Selected)
			{
				ctx.Commands().push_back({ WuiDrawKind::Rect, row, theme.Selection, 2.0f });
				ctx.Commands().push_back({ WuiDrawKind::Rect, { row.X, row.Y + 1.0f, 2.0f, row.H - 2.0f },
					theme.Accent, 1.0f });
			}
			else if (hovered)
				ctx.Commands().push_back({ WuiDrawKind::Rect, row, theme.HoverBg, 2.0f });

			if (item.HasChildren)
			{
				PushText(ctx, { row.X + 4.0f, row.Y + (row.H - 12.0f) * 0.5f },
					item.Expanded ? "▼" : "▶", theme.TextMuted, 10.0f);
				if (ctx.IsClicked(arrow))
					result.ClickedArrow = static_cast<int>(i);
			}
			PushText(ctx, { labelX, row.Y + (row.H - 13.0f) * 0.5f }, item.Label,
				item.Disabled ? theme.TextMuted : theme.Text, 13.0f, item.Selected);

			if (item.Disabled)
				continue;
			if (ctx.Input().MouseClicked[1] && hovered)
				result.ContextClicked = static_cast<int>(i);
			if (ctx.IsDoubleClicked(labelRect))
				result.DoubleClicked = static_cast<int>(i);
			else if (ctx.IsClicked(labelRect))
				result.Clicked = static_cast<int>(i);
		}
		if (focused && !items.empty())
		{
			int current = -1;
			for (size_t i = 0; i < items.size(); ++i)
			{
				if (items[i].Selected)
				{
					current = static_cast<int>(i);
					break;
				}
			}
			const auto enabledAt = [&items](int index)
			{
				return index >= 0 && index < static_cast<int>(items.size()) && !items[static_cast<size_t>(index)].Disabled;
			};

			if (ctx.WasKeyPressed(KeyCodes::Down))
			{
				int target = -1;
				for (int i = (current < 0 ? 0 : current + 1); i < static_cast<int>(items.size()); ++i)
				{
					if (enabledAt(i)) { target = i; break; }
				}
				if (target >= 0 && target != current)
					result.KeyMoveTo = target;
			}
			else if (ctx.WasKeyPressed(KeyCodes::Up))
			{
				int target = -1;
				for (int i = (current < 0 ? static_cast<int>(items.size()) - 1 : current - 1); i >= 0; --i)
				{
					if (enabledAt(i)) { target = i; break; }
				}
				if (target >= 0 && target != current)
					result.KeyMoveTo = target;
			}
			else if (ctx.WasKeyPressed(KeyCodes::Home))
			{
				int target = -1;
				for (int i = 0; i < static_cast<int>(items.size()); ++i)
				{
					if (enabledAt(i)) { target = i; break; }
				}
				if (target >= 0 && target != current)
					result.KeyMoveTo = target;
			}
			else if (ctx.WasKeyPressed(KeyCodes::End))
			{
				int target = -1;
				for (int i = static_cast<int>(items.size()) - 1; i >= 0; --i)
				{
					if (enabledAt(i)) { target = i; break; }
				}
				if (target >= 0 && target != current)
					result.KeyMoveTo = target;
			}
			if (result.KeyMoveTo < 0 && current >= 0 && items[static_cast<size_t>(current)].HasChildren
				&& (ctx.WasKeyPressed(KeyCodes::Left) || ctx.WasKeyPressed(KeyCodes::Right)))
			{
				result.KeyToggleExpand = current;
			}
			if (result.KeyMoveTo < 0 && enabledAt(current) && ctx.WasKeyPressed(KeyCodes::Enter))
				result.KeyActivate = current;
		}
		EndScrollArea(ctx);
		return result;
	}

	WuiRect AxisGizmo(WuiContext& ctx, const WuiRect& viewport, const glm::vec3& viewRight,
		const glm::vec3& viewUp, float size)
	{
		constexpr float kMargin = 6.0f;
		const WuiRect box { viewport.X + viewport.W - size - kMargin,
			viewport.Y + viewport.H - size - kMargin, size, size };
		if (box.W < 24.0f || box.H < 24.0f)
			return box;
		const WuiTheme& theme = CurrentTheme();
		ctx.Commands().push_back({ WuiDrawKind::Rect, box,
			theme.ModalBackdrop, 6.0f });
		ctx.Commands().push_back({ WuiDrawKind::RectOutline, box,
			theme.Border, 6.0f, 1.0f });
		const glm::vec2 center { box.X + box.W * 0.5f, box.Y + box.H * 0.5f };
		const float axisLength = size * 0.38f;
		constexpr float kLineWidth = 1.6f;
		constexpr float kLabelSize = 10.0f;
		constexpr float kLabelGap = 5.0f;
		constexpr float kDegenerate = 0.22f;
		const glm::vec3 axes[3] = { { 1.0f, 0.0f, 0.0f }, { 0.0f, 1.0f, 0.0f }, { 0.0f, 0.0f, 1.0f } };
		const char* axisNames[3] = { "X", "Y", "Z" };
		const WuiColor baseColors[3] = {
			theme.AxisX,
			theme.AxisY,
			theme.AxisZ };
		const glm::vec3 viewNormal = glm::cross(viewRight, viewUp);
		bool degenerate[3] = { false, false, false };
		glm::vec2 screenDirs[3] = {};
		float depths[3] = {};
		for (int i = 0; i < 3; ++i)
		{
			const glm::vec2 dir { glm::dot(axes[i], viewRight), -glm::dot(axes[i], viewUp) };
			const float projected = glm::length(dir);
			screenDirs[i] = dir;
			depths[i] = glm::dot(axes[i], viewNormal);
			degenerate[i] = projected < kDegenerate;
			if (degenerate[i])
				continue;
			const WuiColor color = ShadeAxisColor(baseColors[i], depths[i]);
			const float reach = axisLength * (0.92f + 0.08f * std::max(-1.0f, std::min(1.0f, depths[i])));
			const glm::vec2 unit = dir / projected;
			const glm::vec2 tip = center + unit * reach;
			PushAxisLine(ctx, center, tip, color, kLineWidth);
			const float textW = ctx.MeasureTextWidth(axisNames[i], kLabelSize);
			const float halfExtent = 0.5f * (std::fabs(unit.x) * textW + std::fabs(unit.y) * kLabelSize);
			const glm::vec2 labelCenter = tip + unit * (kLabelGap + halfExtent);
			PushText(ctx, { labelCenter.x - textW * 0.5f, labelCenter.y - kLabelSize * 0.5f },
				axisNames[i], color, kLabelSize);
		}
		for (int i = 0; i < 3; ++i)
		{
			if (!degenerate[i])
				continue;
			const float projected = glm::length(screenDirs[i]);
			const float depth = depths[i];
			const WuiColor color = ShadeAxisColor(baseColors[i], depth);
			constexpr float kMarkerRadius = 4.0f;
			const WuiRect marker { center.x - kMarkerRadius, center.y - kMarkerRadius,
				kMarkerRadius * 2.0f, kMarkerRadius * 2.0f };
			if (depth >= 0.0f)
			{
				ctx.Commands().push_back({ WuiDrawKind::Rect, marker, color, kMarkerRadius });
				ctx.Commands().push_back({ WuiDrawKind::RectOutline, marker,
					ShadeAxisColor(baseColors[i], 1.0f), kMarkerRadius, kLineWidth });
			}
			else
			{
				ctx.Commands().push_back({ WuiDrawKind::Rect, marker,
					theme.ModalBackdrop, kMarkerRadius });
				ctx.Commands().push_back({ WuiDrawKind::RectOutline, marker, color,
					kMarkerRadius, kLineWidth });
			}
			glm::vec2 labelDir = projected > 1e-3f ? screenDirs[i] / projected : glm::vec2 { 0.0f, 0.0f };
			if (projected <= 1e-3f)
			{
				if (i == 0)
					labelDir = { 1.0f, 0.0f };
				else if (i == 1)
					labelDir = { 0.0f, -1.0f };
				else
					labelDir = { -1.0f, 0.0f };
			}
			const float textW = ctx.MeasureTextWidth(axisNames[i], kLabelSize);
			const float halfExtent = 0.5f * (std::fabs(labelDir.x) * textW + std::fabs(labelDir.y) * kLabelSize);
			const glm::vec2 labelCenter = center + labelDir * (kMarkerRadius + kLabelGap + halfExtent);
			PushText(ctx, { labelCenter.x - textW * 0.5f, labelCenter.y - kLabelSize * 0.5f },
				axisNames[i], color, kLabelSize);
		}
		return box;
	}
}
