#include "wldpch.h"
#include "World/WUI/Widgets/WuiChrome.h"
#include "World/WUI/Widgets/WuiStarGlyph.h"
#include "World/WUI/Widgets/WuiToolbarCommand.h"

#include "World/WUI/WuiAccessibility.h"
#include "World/WUI/WuiLocalization.h"
#include "World/WUI/WuiTree.h"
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


	namespace
	{
		struct DockOverflowOwner
		{
			WuiId Popup = 0;
			std::vector<WuiId> Members;
		};

		struct DockPress
		{
			uint64_t Generation = 0;
			glm::vec2 Origin {};
			DockMotion Motion = DockMotion::Still;
		};

		void WatchDockOverflow(WuiContext& ctx, WuiId id);
	}

	// One capture per button, shared by all bars in this context. Inspect
	// only this target's ordered events: motion before down or after up must
	// not turn a click into a drag. Once crossed, the threshold stays crossed.
	DockMotion TrackDockPress(WuiContext& ctx, const WuiTargetInput& target, int button)
	{
		if (button < 0 || button >= 3) return DockMotion::Cancelled;
		if (!target.Pressed && !target.Held && !target.Released && !target.Cancelled)
			return DockMotion::Still; // Includes keyboard activation.
		auto& press = ctx.Persist<DockPress>(HashId("dock.tab.press") ^ static_cast<WuiId>(button), {});
		if (target.Pressed) press = { target.Generation, target.PressPosition };
		if (press.Generation != target.Generation) return DockMotion::Cancelled;
		const auto sample = [&](glm::vec2 position) {
			const auto delta = position - press.Origin;
			if (press.Motion == DockMotion::Still && glm::dot(delta, delta) >= 4.0f * 4.0f)
				press.Motion = DockMotion::Dragged;
		};
		if (!ctx.Input().Events.empty())
		{
			WuiInputState routed;
			ctx.CopyPointerEvents(target.Generation, routed);
			bool held = !target.Pressed;
			for (const auto& event : routed.Events)
			{
				if (event.Kind == WuiEventKind::PointerDown && event.Code == button)
				{
					press = { target.Generation, event.Position };
					held = true;
				}
				else if (held && event.Kind == WuiEventKind::PointerMove)
					sample(event.Position);
				else if (event.Code == button && (event.Kind == WuiEventKind::PointerUp || event.Kind == WuiEventKind::PointerCancel))
					held = false;
			}
		}
		else if (target.Held)
			sample(ctx.Input().MousePos);
		if (target.Released && !target.Held) sample(target.ReleasePosition);
		if (target.Cancelled || ctx.WasKeyPressed(KeyCodes::Escape))
			press.Motion = DockMotion::Cancelled;
		return press.Motion;
	}

	DockTabBarResult DockTabBar(WuiContext& ctx, const WuiRect& area, const std::vector<DockTab>& tabs,
		const WuiTheme& theme, float tabHeight, float maxTabWidth, float minTabWidth)
	{
		DockTabBarResult result;
		result.TabRects.resize(tabs.size());
		ctx.Commands().push_back({ WuiDrawKind::Rect, { area.X, area.Y, area.W, tabHeight }, theme.PanelHeader, 0.0f });
		result.BarHovered = ctx.IsHovered(area);
		if (tabs.empty())
			return result;

		const float slot = std::max(1.0f, (area.W - 8.0f) / static_cast<float>(tabs.size()));
		// The close button needs its own hit rectangle even when a host asks
		// for a compressed tab. Collapse to the menu alone if it cannot fit.
		const float minimum = std::max(24.0f, minTabWidth);
		const bool overflowNeeded = slot < (tabs.size() > 1 ? minimum : 24.0f) && area.W > 0 && area.H > 0;
		auto& owner = ctx.Persist<DockOverflowOwner>(HashId("dock.tabbar.overflow.owner"), {});
		WuiId popupId = HashId("dock.tabbar.overflow") ^ (tabs.front().Id ? tabs.front().Id : 0x7A13u);
		if (owner.Popup && !ctx.IsPopupOpen(owner.Popup)) owner = {};
		if (owner.Popup)
		{
			// Several bars share a window. Reordering this bar must preserve its
			// open anchor, while a split/merge must not transfer it to another bar.
			const auto member = [&](const DockTab& tab) {
				return std::binary_search(owner.Members.begin(), owner.Members.end(), tab.Id);
			};
			if (std::any_of(tabs.begin(), tabs.end(), member))
			{
				if (overflowNeeded && tabs.size() == owner.Members.size() && std::all_of(tabs.begin(), tabs.end(), member))
					popupId = owner.Popup;
				else
				{
					ctx.ClosePopup(owner.Popup);
					owner = {};
				}
			}
		}
		if (area.W <= 0 || area.H <= 0) return result;
		auto paintTab = [&](int index, const WuiRect& rect, bool overflow)
		{
			const auto& tab = tabs[static_cast<size_t>(index)];
			const WuiId closeId = tab.Id ^ HashId("dock.tab.close");
			const WuiRect close { rect.X + rect.W - 20, rect.Y + (rect.H - 16) * 0.5f, 16, 16 };
			const bool hover = ctx.IsHovered(rect);
			const bool closeHover = hover && ctx.IsHovered(close);
			const char* kind = overflow ? "menu-item" : "tab";
			const auto select = overflow ? ctx.RouteActionTarget(tab.Id, rect, kind) : ctx.RouteDragTarget(tab.Id, rect, kind);
			const auto dismiss = ctx.RouteActionTarget(closeId, close, "tab-close");
			WuiTargetInput middle;
			if (!overflow)
			{
				const auto visible = ctx.ClippedRect(rect);
				if (visible.W > 0 && visible.H > 0) result.TabRects[static_cast<size_t>(index)] = visible;
				middle = ctx.RouteActionTarget(tab.Id, rect, "tab-close-middle", true, 0, 2);
			}
			if (hover)
			{
				if (!overflow) result.Hovered = index;
				ctx.SetCursor(WuiCursor::Hand);
			}
			if (select.Held || tab.Active || (hover && !closeHover))
				PanelBackground(ctx, rect, select.Held ? theme.ActiveBg : tab.Active ? theme.PanelBg : theme.HoverBg, theme.Radius);
			const float inset = overflow ? 28.0f : 6.0f;
			const float budget = close.X - rect.X - inset - 4;
			const std::string title = budget > 0 ? EllipsizeToWidth(ctx, tab.Title, budget, theme.FontSizeBody) : std::string();
			if (title != tab.Title && hover && !closeHover) ctx.SetTooltip(tab.Title);
			PushText(ctx, { rect.X + inset, rect.Y + (rect.H - theme.FontSizeBody) * 0.5f }, title, theme.Text, theme.FontSizeBody, tab.Active);
			if (closeHover || dismiss.Held)
				PanelBackground(ctx, close, dismiss.Held ? theme.Danger : theme.ButtonHover, theme.Radius);
			PushText(ctx, { close.X + 4, close.Y }, "x", dismiss.Held ? theme.TextBright : theme.TextMuted, theme.FontSizeSmall);
			const auto motion = overflow ? DockMotion::Still : TrackDockPress(ctx, select, 0);
			const auto closeMotion = overflow ? DockMotion::Still : TrackDockPress(ctx, dismiss, 0);
			const auto middleMotion = TrackDockPress(ctx, middle, 2);
			// Synchronous snapshot hosts can supply a complete click pulse
			// with neither a held state nor a separate release sample.
			const bool pulse = ctx.Input().Events.empty() && !ctx.Input().MouseDown[0] && !ctx.Input().MouseReleased[0];
			if (!overflow && select.Pressed && motion != DockMotion::Cancelled &&
				(select.Held || (select.Released && motion == DockMotion::Dragged)))
			{
				result.DragStart = index;
				result.PressPosition = select.PressPosition;
				result.Clicked = result.Closed = -1;
			}
			else if (result.DragStart < 0 && ((closeMotion == DockMotion::Still && (dismiss.Activated || (pulse && dismiss.Pressed))) ||
				(middleMotion == DockMotion::Still && middle.Activated && !ctx.Input().MouseDown[0] && !ctx.IsDragActive(nullptr))))
			{
				result.Closed = index;
				result.Clicked = -1;
				if (dismiss.Activated || (pulse && dismiss.Pressed)) ctx.SetFocus(closeId);
			}
			else if (result.DragStart < 0 && result.Closed < 0 && motion == DockMotion::Still &&
				(select.Activated || (pulse && select.Pressed)))
			{
				result.Clicked = index;
				if (!overflow) ctx.SetFocus(tab.Id);
			}
			ctx.RegisterFocusable(tab.Id, rect);
			ctx.RegisterFocusable(closeId, close);
			RegisterAccessNode(tab.Id, kind, rect, tab.Title, tab.Active ? "true" : "false", true, true, ctx.Focus() == tab.Id, {}, true);
			RegisterAccessNode(closeId, "tab-close", close, tab.Title, {}, true, true, ctx.Focus() == closeId, {}, true);
			if (ctx.Focus() == tab.Id) HighlightOutline(ctx, rect, theme.FocusRing, theme.Radius, 1);
			if (ctx.Focus() == closeId) HighlightOutline(ctx, close, theme.FocusRing, theme.Radius, 1);
		};
		if (!overflowNeeded)
		{
			const float width = std::min(maxTabWidth, slot);
			for (size_t i = 0; i < tabs.size(); ++i)
				paintTab(static_cast<int>(i), { area.X + 4 + static_cast<float>(i) * width, area.Y + 2, width, tabHeight - 2 }, false);
			return result;
		}

		// Overflow handling
		const float overflowBtnW = std::min(24.0f, area.W);
		const float availableForTabs = std::max(0.0f, area.W - 8.0f - overflowBtnW - 4.0f);
		const int maxVisible = static_cast<int>(availableForTabs / minimum);
		const float width = maxVisible ? std::min(maxTabWidth, availableForTabs / static_cast<float>(maxVisible)) : 0.0f;

		int activeIdx = 0;
		for (size_t i = 0; i < tabs.size(); ++i)
		{
			if (tabs[i].Active)
			{
				activeIdx = static_cast<int>(i);
				break;
			}
		}

		const int startIdx = maxVisible ? std::max(0, activeIdx - maxVisible + 1) : 0;
		const int endIdx = std::min(static_cast<int>(tabs.size()), startIdx + maxVisible);

		std::vector<int> overflowIndices;
		overflowIndices.reserve(tabs.size() - static_cast<size_t>(endIdx - startIdx));
		for (int i = 0; i < startIdx; ++i)
			overflowIndices.push_back(i);
		for (int i = endIdx; i < static_cast<int>(tabs.size()); ++i)
			overflowIndices.push_back(i);
		result.OverflowCount = static_cast<int>(overflowIndices.size());

		for (int i = startIdx; i < endIdx; ++i)
			paintTab(i, { area.X + 4 + static_cast<float>(i - startIdx) * width, area.Y + 2, width, tabHeight - 2 }, false);

		// Overflow "..." button
		const WuiRect overflowBtn { area.X + std::max(0.0f, area.W - 4.0f - overflowBtnW), area.Y + 2.0f, overflowBtnW, tabHeight - 2.0f };
		result.OverflowRect = ctx.ClippedRect(overflowBtn);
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

		const auto trigger = ctx.RouteTarget(popupId, overflowBtn, "menu-header", WuiTargetIntent::Press);
		ctx.RegisterFocusable(popupId, overflowBtn);
		RegisterAccessNode(popupId, "menu-header", overflowBtn, "More tabs...", popupOpen ? "open" : "closed",
			true, true, ctx.Focus() == popupId);
		if (ctx.Focus() == popupId) HighlightOutline(ctx, overflowBtn, theme.FocusRing, theme.Radius, 1);
		if (trigger.Pressed || (ctx.Focus() == popupId && !ctx.IsTextInputActive() &&
			(ctx.WasKeyPressed(KeyCodes::Enter) || ctx.WasKeyPressed(KeyCodes::Space))))
		{
			ctx.SetFocus(popupId);
			if (popupOpen)
				ctx.ClosePopup(popupId);
			else
				ctx.OpenPopup(popupId);
		}

		if (ctx.IsPopupOpen(popupId))
		{
			if (owner.Popup != popupId)
			{
				if (owner.Popup) ctx.ClosePopup(owner.Popup);
				owner.Popup = popupId;
				owner.Members.clear();
				for (const auto& tab : tabs) owner.Members.push_back(tab.Id);
				std::sort(owner.Members.begin(), owner.Members.end());
				WatchDockOverflow(ctx, popupId);
			}
			WuiRect menuPanel;
			float maxItemTextW = 100.0f;
			for (int origIdx : overflowIndices)
			{
				const float tw = ctx.MeasureTextWidth(tabs[static_cast<size_t>(origIdx)].Title, theme.FontSizeBody);
				maxItemTextW = std::max(maxItemTextW, tw);
			}
			const float menuW = std::clamp(maxItemTextW + 54.0f, 160.0f, 320.0f);
			const glm::vec2 pinnedPos { overflowBtn.X + overflowBtn.W - menuW, overflowBtn.Y + overflowBtn.H + 2.0f };

			if (BeginContextMenu(ctx, popupId, pinnedPos, menuW, overflowIndices.size(), &menuPanel, theme))
			{
				for (int origIdx : overflowIndices)
				{
					paintTab(origIdx, ContextMenuNextItem(ctx, 24.0f), true);
					if (result.Clicked == origIdx || result.Closed == origIdx)
						ctx.ClosePopup(popupId);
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
		// Publish a real action target above the panel's drag/background target.
		// Raw MouseClicked can already belong to that target in a presented window.
		const auto gesture = ctx.RouteActionTarget(id, rect, "button", id != 0);
		const bool focused = id != 0 && ctx.Focus() == id;
		if (id != 0)
		{
			RegisterAccessNode(id, "button", rect, label, open ? "open" : "closed", true, true, focused);
			ctx.RegisterFocusable(id, rect);
		}

		const bool hovered = ctx.IsHovered(rect);
		const bool pressed = hovered && gesture.Held;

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
		const float arrowCenterX = maxTextW <= 0.f ? rect.X + rect.W * .5f : arrowRight - kArrowW * 0.5f;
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
		// Snapshot-only hosts also support a complete click pulse without a
		// separate down/up pair. Never synthesize one for ordered native input.
		const bool pulse = ctx.Input().Events.empty() && gesture.Pressed
			&& !ctx.Input().MouseDown[0] && !ctx.Input().MouseReleased[0];
		return gesture.Activated || pulse;
	}


	namespace WuiWidgetsDetail
	{
		struct AutoPopupSize
		{
			float W = 0.0f;
			float H = 0.0f;
			float Scroll = 0.0f;
			uint64_t LastFrame = 0;
		};

		struct AutoPopupFrame
		{
			struct Mark
			{
				size_t Commands, Targets, Access, Focus, Overlays, Blockers, Panels;
			};
			struct Range { Mark First, Last; };
			WuiContext* Ctx = nullptr;
			WuiId Id = 0;
			size_t SurfaceStartIdx = 0;
			size_t SurfaceEndIdx = 0;
			Mark First {};
			std::vector<Range> Children;
			std::vector<WuiRect> ParentClips;
			glm::vec2 ClientSize {}, Anchor {};
			float NaturalWidth = 0;
			std::vector<size_t> Stretch, AlignRight;
			glm::vec2 Origin { 0.0f };
			float MinWidth = 120.0f;
			float CurrentWidth = 120.0f;
			float Padding = 4.0f;
			float CursorY = 0.0f;
			float LastSpacing = 0.0f;
			bool HasRecordedRect = false;
			float RecordedMinY = 0.0f;
			float RecordedMaxY = 0.0f;
			Mark Here() const
			{
				const auto& tree = Ctx->m_Tree->Candidate;
				return { Ctx->Commands().size(), tree.Nodes.size(),
					Ctx->m_DeferredPresentation ? tree.AccessBindings.size() : Ctx->PopupAccess().size(),
					Ctx->m_Focusables.size(), Ctx->m_OverlayRects.size(), Ctx->m_HoverBlockers.size(), tree.Panels.size() };
			}

			void Begin(WuiContext& ctx, WuiId id)
			{
				Ctx = &ctx;
				Id = id;
				ParentClips.swap(ctx.m_ClipStack);
				ctx.SwapPopupClientSize(ClientSize);
				++ctx.m_Tree->MeasuringPopup;
				ctx.PushOverlay();
				First = Here();
				if (!ctx.m_OpenPopups.empty() && ctx.m_OpenPopups.back() == id)
					ctx.m_Tree->Candidate.PopupLayer = ctx.m_OverlayDepth;
			}

			void ContextMenu() { Ctx->m_Tree->Candidate.ContextMenu = Id; }

			// Window-owned bars have no panel lifetime to retire them when
			// their entire dock node disappears. Check the actual presentation,
			// never an abandoned candidate, before releasing the input barrier.
			static void WatchOverflow(WuiContext& ctx, WuiId id)
			{
				const uint64_t mount = ctx.Mount(), opened = ctx.m_PopupOpenFrame.at(id);
				ctx.OnFramePresented([&ctx, id, mount, opened](bool success) {
					const auto it = ctx.m_PopupOpenFrame.find(id);
					if (ctx.Mount() != mount || it == ctx.m_PopupOpenFrame.end() || it->second != opened) return;
					auto& frame = ctx.m_Tree->Presented;
					if (!success || frame.ContextMenu == id)
					{
						WatchOverflow(ctx, id);
						return;
					}
					ctx.ClosePopup(id);
					if (frame.Popup != id) return;
					frame.Popup = ctx.m_OpenPopups.empty() ? 0 : ctx.m_OpenPopups.back();
					frame.PopupPanel = frame.Popup ? ctx.m_PopupOwners.at(frame.Popup) : 0;
				});
			}

			void Retire()
			{
				auto& ctx = *Ctx;
				auto& tree = ctx.m_Tree->Candidate;
				const auto last = Here();
				Each(&Mark::Targets, last.Targets, [&](size_t i) { tree.Nodes[i].HitRect = {}; });
				auto& nodes = ctx.PopupAccess();
				Each(&Mark::Access, last.Access, [&](size_t i) { nodes[i].Visible = nodes[i].Interactive = false; });
				if (Children.empty())
				{
					ctx.Commands().resize(First.Commands);
					ctx.m_Focusables.resize(std::min(First.Focus, last.Focus));
					ctx.m_OverlayRects.resize(std::min(First.Overlays, last.Overlays));
					ctx.m_HoverBlockers.resize(std::min(First.Blockers, last.Blockers));
				}
			}

			float ScrollToFocus(float scroll, float height) const
			{
				if (Ctx->Input().KeyPressed.empty() && Ctx->Input().KeyRepeated.empty()) return scroll;
				Each(&Mark::Focus, Here().Focus, [&](size_t i) {
					const auto& entry = Ctx->m_Focusables[i];
					if (entry.Id != Ctx->Focus() || entry.Scope != Ctx->BindingScope() || entry.Edit != Ctx->CurrentEditBinding()) return;
					const float y = entry.Rect.Y - Origin.y;
					scroll = std::max(std::min(scroll, y - Padding), y + entry.Rect.H + Padding - height);
				});
				return scroll;
			}

			bool WholeRow(const WuiRect& rect) const
			{
				const float inset = rect.X - Origin.x;
				return inset >= 0 && inset <= Padding + 4 && std::abs(rect.W + 2 * inset - CurrentWidth) < 0.5f;
			}

			// Nested popups have their own viewport anchor. Keep all of their
			// ranges out of the parent's bounds, clipping and translation.
			template<class Fn>
			void Each(size_t Mark::*member, size_t end, Fn visit) const
			{
				size_t index = First.*member;
				for (const auto& child : Children)
				{
					while (index < child.First.*member && index < end) visit(index++);
					index = child.Last.*member;
				}
				while (index < end) visit(index++);
			}

			void Place(const WuiRect& panel, glm::vec2 delta)
			{
				auto& ctx = *Ctx;
				auto& tree = ctx.m_Tree->Candidate;
				const auto last = Here();
				const float grow = panel.W - CurrentWidth;
				auto move = [&](WuiRect& rect, bool stretch = false) {
					if (stretch && WholeRow(rect)) rect.W = std::max(0.0f, rect.W + grow);
					rect.X += delta.x;
					rect.Y += delta.y;
				};
				Each(&Mark::Targets, last.Targets, [&](size_t index) {
					auto& node = tree.Nodes[index];
					move(node.HitRect, node.Kind == "menu-item");
					node.HitRect = IntersectRect(node.HitRect, panel);
				});
				auto& nodes = ctx.PopupAccess();
				Each(&Mark::Access, last.Access, [&](size_t index) {
					auto& node = nodes[index];
					move(node.Rect, node.Kind == "menu-item");
					move(node.HitRect, node.Kind == "menu-item");
					node.HitRect = IntersectRect(node.HitRect, panel);
					node.Visible &= node.HitRect.W > 0 && node.HitRect.H > 0;
					node.Interactive &= node.Visible;
				});
				Each(&Mark::Focus, last.Focus, [&](size_t index) { move(ctx.m_Focusables[index].Rect, true); });
				Each(&Mark::Panels, last.Panels, [&](size_t index) { move(tree.Panels[index].Bounds); });
				Each(&Mark::Overlays, last.Overlays, [&](size_t index) { move(ctx.m_OverlayRects[index].Rect); });
				Each(&Mark::Blockers, last.Blockers, [&](size_t index) { move(ctx.m_HoverBlockers[index]); });
				auto& commands = ctx.Commands();
				Each(&Mark::Commands, last.Commands, [&](size_t index) {
					auto& command = commands[index];
					if (index < SurfaceEndIdx) { command.Rect = panel; return; }
					move(command.Rect);
					if (command.Kind == WuiDrawKind::Quad)
						for (auto& vertex : command.Vertices) vertex += delta;
				});
				for (auto index : Stretch) commands[index].Rect.W = std::max(0.0f, commands[index].Rect.W + grow);
				for (auto index : AlignRight) commands[index].Rect.X += grow;
				ParentClips.swap(ctx.m_ClipStack);
				ctx.SwapPopupClientSize(ClientSize);
				--ctx.m_Tree->MeasuringPopup;
			}
		};

		std::vector<AutoPopupFrame>& AutoPopupStack()
		{
			static thread_local std::vector<AutoPopupFrame> stack;
			return stack;
		}
	}

	namespace
	{
		void WatchDockOverflow(WuiContext& ctx, WuiId id)
		{
			AutoPopupFrame::WatchOverflow(ctx, id);
		}
	}

	void MenuSurface(WuiContext& ctx, const WuiRect& rect, const WuiTheme& theme)
	{
		WuiDrawCommand surface { WuiDrawKind::Rect, rect, theme.PanelBg, theme.Radius };
		surface.ShadowColor = theme.ModalBackdrop;
		surface.ShadowColor.A *= 0.65f;
		surface.ShadowSize = 12.0f;
		surface.ShadowOffset = { 0, 4 };
		ctx.Commands().push_back(std::move(surface));
		HighlightOutline(ctx, rect, theme.BorderStrong, theme.Radius, 1.0f);
	}

	void LiteralLabel(WuiContext& ctx, const WuiRect& rect, const std::string& text,
		const WuiColor& color, float fontSize)
	{
		if (rect.W <= 0 || rect.H <= 0 || text.empty()) return;
		const auto shown = EllipsizeMiddleToWidth(ctx, text, rect.W, fontSize);
		if (shown != text && ctx.IsHovered(rect)) ctx.SetTooltip(text);
		ClipScope clip(ctx, rect);
		PushText(ctx, { rect.X, rect.Y + (rect.H - fontSize) * 0.5f }, shown, color, fontSize);
	}

	namespace
	{
		// The same 16-unit vector glyphs work at all DPI scales without
		// depending on the current UI font having a symbol fallback.
		void CommandGlyph(WuiContext& ctx, glm::vec2 center, std::string_view icon, const WuiColor& color)
		{
			const auto path = [&](std::initializer_list<glm::vec2> points) {
				for (auto p = points.begin() + 1; p != points.end(); ++p)
					LineSegment(ctx, center + *(p - 1), center + *p, color, 1.5f);
			};
			const auto box = [&](float x, float y, float w, float h, float radius = 1.5f) {
				HighlightOutline(ctx, { center.x + x, center.y + y, w, h }, color, radius, 1.25f);
			};
			if (icon == "save")
			{
				path({ {-6,6}, {-6,-6}, {3,-6}, {6,-3}, {6,6}, {-6,6} });
				path({ {-3,-6}, {-3,-2}, {2,-2}, {2,-6} });
				path({ {-3,6}, {-3,1}, {3,1}, {3,6} });
			}
			else if (icon == "undo" || icon == "redo")
			{
				const float d = icon == "undo" ? 1.f : -1.f;
				path({ {-2*d,-6}, {-6*d,-2}, {-2*d,2} });
				path({ {-6*d,-2}, {2*d,-2}, {4*d,-1.5f}, {5.5f*d,0}, {6*d,2}, {5.5f*d,4}, {4*d,5.5f}, {2*d,6}, {-1*d,6} });
			}
			else if (icon == "more")
			{
				for (float x : {-5.f, 0.f, 5.f})
					PanelBackground(ctx, {center.x + x - 1.25f, center.y - 1.25f, 2.5f, 2.5f}, color, 1.25f);
			}
			else if (icon == "down" || icon == "up")
			{
				const float d = icon == "down" ? 1.f : -1.f;
				path({ {-4,-2*d}, {0,2*d}, {4,-2*d} });
			}
			else if (icon == "right")
				path({ {-2,-4}, {2,0}, {-2,4} });
			else if (icon == "search")
			{
				box(-6,-6,9,9,4.5f);
				path({ {2,2}, {6,6} });
			}
			else if (icon == "warning")
			{
				path({ {0,-6}, {7,6}, {-7,6}, {0,-6} });
				path({ {0,-2}, {0,1} });
				path({ {0,3}, {0,4} });
			}
			else if (icon == "sun")
			{
				box(-3,-3,6,6,3);
				for (const glm::vec2 d : { glm::vec2(1,0), glm::vec2(0,1), glm::vec2(.707f,.707f), glm::vec2(.707f,-.707f) })
				{
					path({ d * 5.f, d * 7.f });
					path({ d * -5.f, d * -7.f });
				}
			}
			else if (icon == "backdrop")
			{
				box(-7,-5.5f,14,11);
				path({ {-7,3}, {-3,-1}, {0,2}, {3,-1}, {7,3} });
				box(.5f,-3.5f,2,2,1);
			}
			else if (icon == "tune")
			{
				path({ {-7,-4}, {-4,-4} }); path({ {0,-4}, {7,-4} }); box(-4,-6,4,4,2);
				path({ {-7,4}, {0,4} }); path({ {4,4}, {7,4} }); box(0,2,4,4,2);
			}
			else if (icon == "sphere")
			{
				box(-6,-6,12,12,6);
				path({ {-6,0}, {-4,1.5f}, {0,2}, {4,1.5f}, {6,0} });
				path({ {0,-6}, {-2,-3}, {-2,3}, {0,6} });
			}
			else if (icon == "plane")
				path({ {-7,2}, {-1,-4}, {7,-2}, {1,4}, {-7,2} });
			else if (icon == "compare")
			{
				box(-7,-5,14,10);
				path({ {0,-7}, {0,7} });
			}
			else if (icon == "stop")
				PanelBackground(ctx, { center.x - 5, center.y - 5, 10, 10 }, color, 1.5f);
			else if (icon == "scene")
			{
				path({ {0,-7}, {6,-4}, {6,4}, {0,7}, {-6,4}, {-6,-4}, {0,-7} });
				path({ {-6,-4}, {0,-1}, {6,-4} });
				path({ {0,-1}, {0,7} });
			}
			else if (icon == "variant")
			{
				box(-6,-7,4,4,2); box(-6,3,4,4,2); box(2,-7,4,4,2);
				path({ {-4,-3}, {-4,3} });
				path({ {4,-3}, {4,-1}, {3,0}, {-4,0} });
			}
			else if (icon == "groups")
			{
				box(-7,-6,14,12);
				path({ {-2,-6}, {-2,6} });
			}
			else if (icon == "reload")
			{
				path({ {-5,-1}, {-4,-4}, {-1,-6}, {3,-5}, {6,-2}, {6,2}, {3,5}, {-1,6}, {-5,4} });
				path({ {-6,-6}, {-5,-1}, {0,-2} });
			}
			else if (icon == "star" || icon == "unstar")
				StarGlyph(ctx, center, 7.0f, color, icon == "unstar", 1.25f);
			else if (icon == "apply")
			{
				path({ {-2,-6}, {6,-6}, {6,6}, {-2,6} });
				path({ {-7,0}, {2,0} });
				path({ {-1,-3}, {2,0}, {-1,3} });
			}
			else if (icon == "open")
			{
				path({ {-1,-5}, {-6,-5}, {-6,6}, {5,6}, {5,1} });
				path({ {0,0}, {6,-6} });
				path({ {0,-6}, {6,-6}, {6,0} });
			}
			else if (icon == "folder")
				path({ {-7,-5}, {-2,-5}, {0,-3}, {7,-3}, {7,5}, {-7,5}, {-7,-5} });
			else if (icon == "copy")
			{
				box(-2,-2,8,9);
				path({ {-5,2}, {-6,2}, {-6,-6}, {2,-6}, {2,-5} });
			}
			else if (icon == "paste")
			{
				path({ {-3,-5}, {-6,-5}, {-6,6}, {6,6}, {6,-5}, {3,-5} });
				box(-3,-7,6,4);
				path({ {-3,0}, {3,0} });
				path({ {-3,3}, {1,3} });
			}
			else if (icon == "preview")
			{
				path({ {-7,0}, {-4,-3}, {0,-4}, {4,-3}, {7,0}, {4,3}, {0,4}, {-4,3}, {-7,0} });
				box(-1.5f,-1.5f,3,3);
			}
			else if (icon == "locate")
			{
				box(-5,-5,10,10,5);
				for (const glm::vec2 d : { glm::vec2(1,0), glm::vec2(0,1), glm::vec2(-1,0), glm::vec2(0,-1) })
					path({ d * 3.0f, d * 7.0f });
			}
			else if (icon == "edit" || icon == "rename")
				path({ {-6,6}, {-5,2}, {3,-6}, {6,-3}, {-2,5}, {-6,6} });
			else if (icon == "remove")
			{
				box(-4.5f,-3,9,10);
				path({ {-7,-4}, {7,-4} });
				path({ {-2,-6}, {2,-6} });
				path({ {0,0}, {0,4} });
			}
			else if (icon == "clear")
			{
				path({ {-4,-4}, {4,4} });
				path({ {-4,4}, {4,-4} });
			}
			else if (icon == "image-add")
			{
				path({ {0,-6}, {-7,-6}, {-7,6}, {6,6}, {6,0} });
				path({ {-7,4}, {-3,0}, {0,3}, {2,1}, {6,5} });
				box(-4,-4,2,2,1);
				path({ {2,-4}, {8,-4} });
				path({ {5,-7}, {5,-1} });
			}
			else if (icon == "add")
			{
				path({ {-6,0}, {6,0} });
				path({ {0,-6}, {0,6} });
			}
			else if (icon == "checked") path({ {-6,0}, {-2,4}, {6,-5} });
			else if (icon == "unchecked") box(-5,-5,10,10);
			else box(-2,-2,4,4,2);
		}
	}

	void ToolbarGlyph(WuiContext& ctx, const WuiRect& rect, const std::string& icon, const WuiColor& color)
	{
		if (rect.W < 16.f || rect.H < 16.f) return;
		CommandGlyph(ctx, { rect.X + rect.W * .5f, rect.Y + rect.H * .5f }, icon, color);
	}

	bool ToolbarCommand(WuiContext& ctx, WuiId id, const WuiRect& rect,
		const std::string& icon, const std::string& label, const std::string& hint,
		const WuiTheme& theme, bool enabled, bool selected)
	{
		const auto gesture = ctx.RouteActionTarget(id, rect, "button", enabled);
		const bool hover = ctx.IsHovered(rect);
		const bool focused = enabled && ctx.Focus() == id;
		const bool down = enabled && hover && gesture.Held;
		const auto tip = hint.empty() ? label : hint;
		if (enabled) ctx.RegisterFocusable(id, rect);
		if (hover && enabled) ctx.SetCursor(WuiCursor::Hand);
		if (hover) ctx.SetTooltip(tip);
		if (focused) FocusTooltip(ctx, id, rect, tip);
		if (enabled && (selected || hover || down))
			PanelBackground(ctx, rect, down ? theme.ActiveBg : selected ? theme.Selection : theme.ButtonHover, theme.Radius);
		if (selected && enabled)
			HighlightOutline(ctx, rect, theme.Accent, theme.Radius, 1.f);
		const auto ink = !enabled ? theme.TextDisabled : selected ? theme.Accent : hover ? theme.TextBright : theme.Text;
		ToolbarGlyph(ctx, rect, icon, ink);
		if (enabled) DrawFocusRing(ctx, rect, id, theme);
		RegisterAccessNode(id, "button", rect, label, selected ? "on" : "off", enabled, enabled, focused, tip, true);
		return gesture.Activated;
	}

	bool FavoriteButton(WuiContext& ctx, WuiId id, const WuiRect& rect, bool favorite,
		const WuiTheme& theme, const std::string& tooltip, bool enabled)
	{
		const auto gesture = ctx.RouteActionTarget(id, rect, "button", enabled);
		const bool hover = ctx.IsHovered(rect);
		const bool focus = enabled && ctx.Focus() == id;
		if (enabled) ctx.RegisterFocusable(id, rect);
		if (hover && !tooltip.empty()) ctx.SetTooltip(tooltip);
		if (hover && enabled)
		{
			ctx.SetCursor(WuiCursor::Hand);
			PanelBackground(ctx, rect, gesture.Held ? theme.ActiveBg : theme.HoverBg, theme.Radius);
		}
		if (focus) HighlightOutline(ctx, rect, theme.FocusRing, theme.Radius, 1.0f);
		CommandGlyph(ctx, { rect.X + rect.W * 0.5f, rect.Y + rect.H * 0.5f }, favorite ? "unstar" : "star",
			!enabled ? theme.TextDisabled : favorite ? theme.Warning : hover ? theme.Accent : theme.TextMuted);
		RegisterAccessNode(id, "button", rect, tooltip, favorite ? "on" : "off", enabled, enabled, focus, tooltip, true);
		return gesture.Activated;
	}

	bool MenuCommand(WuiContext& ctx, WuiId id, const WuiRect& rect, const std::string& label,
		const WuiTheme& theme, const std::string& icon, const std::string& shortcut, bool enabled, bool danger)
	{
		RecordAutoPopupRect(ctx, rect);
		const auto split = label.find('\t');
		const std::string title = LocalizeLiteral(label.substr(0, split));
		const std::string keys = shortcut.empty() && split != std::string::npos ? label.substr(split + 1) : shortcut;
		const auto gesture = ctx.RouteActionTarget(id, rect, "menu-item", enabled);
		const bool hover = enabled && ctx.IsHovered(rect);
		const bool focus = enabled && ctx.Focus() == id;
		const bool checked = icon == "checked";
		const std::string state = checked ? "checked" : icon == "unchecked" ? "unchecked" : "";
		if (enabled) ctx.RegisterFocusable(id, rect);
		RegisterAccessNode(id, "menu-item", rect, title, state, enabled, enabled, focus, keys, true);
		if (hover) ctx.SetCursor(WuiCursor::Hand);
		auto& stack = AutoPopupStack();
		auto* popup = !stack.empty() && stack.back().Ctx == &ctx && stack.back().WholeRow(rect) ? &stack.back() : nullptr;
		auto& commands = ctx.Commands();
		if (hover || focus)
		{
			if (popup) popup->Stretch.push_back(commands.size());
			PanelBackground(ctx, rect, gesture.Held ? theme.ActiveBg : hover ? theme.HoverBg : theme.Selection, theme.Radius);
		}
		if (focus)
		{
			if (popup) popup->Stretch.push_back(commands.size());
			HighlightOutline(ctx, rect, theme.FocusRing, theme.Radius, 1.0f);
		}
		const auto ink = !enabled ? theme.TextDisabled : danger ? theme.Danger : theme.Text;
		if (rect.W >= 24)
			CommandGlyph(ctx, { rect.X + 14, rect.Y + rect.H * 0.5f }, icon,
				!enabled || danger ? ink : checked || hover || focus ? theme.Accent : theme.TextMuted);

		const float textInset = 28, pad = theme.Pad;
		const float keyW = keys.empty() ? 0.0f : ctx.MeasureTextWidth(keys, theme.FontSizeCaption) + 12.0f;
		float available = rect.W;
		if (popup)
		{
			const float margins = (rect.X - popup->Origin.x) * 2;
			const float natural = textInset + ctx.MeasureTextWidth(title, theme.FontSizeBody) +
				pad + (keys.empty() ? 0.0f : keyW + pad);
			popup->NaturalWidth = std::max(popup->NaturalWidth, margins + natural);
			available = ctx.ViewportSize().x > 16 ? ctx.ViewportSize().x - 8 - margins : natural;
		}
		const bool showKeys = !keys.empty() && available >= textInset + 24 + keyW + 2 * pad;
		const float budget = available - textInset - pad - (showKeys ? keyW + pad : 0.0f);
		const auto shown = budget > 0 ? EllipsizeToWidth(ctx, title, budget, theme.FontSizeBody) : std::string();
		if (!shown.empty())
			PushText(ctx, { rect.X + textInset, rect.Y + (rect.H - theme.FontSizeBody) * 0.5f }, shown, ink, theme.FontSizeBody);
		if (hover && (shown != title || (!keys.empty() && !showKeys)))
			ctx.SetTooltip(keys.empty() ? title : title + "  " + keys);
		if (showKeys)
		{
			const float h = std::min(20.0f, rect.H - 4.0f);
			const WuiRect key { rect.X + rect.W - pad - keyW, rect.Y + (rect.H - h) * 0.5f, keyW, h };
			const auto start = commands.size();
			PanelBackground(ctx, key, theme.ContentBg, theme.Radius);
			HighlightOutline(ctx, key, theme.BorderStrong, theme.Radius, 1.0f);
			PushText(ctx, { key.X + 6, key.Y + (h - theme.FontSizeCaption) * 0.5f }, keys,
				enabled ? theme.TextMuted : theme.TextDisabled, theme.FontSizeCaption);
			if (popup) for (size_t i = start; i < commands.size(); ++i) popup->AlignRight.push_back(i);
		}
		return gesture.Activated;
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
		const glm::vec2 vp = ctx.ViewportSize();
		const float maxWidth = vp.x > 16.0f ? vp.x - 8.0f : std::max(safeMinW, remembered.W);
		const float guessW = std::min(maxWidth, std::max(safeMinW, remembered.W));
		const float guessH = remembered.H > 1.0f ? std::max(28.0f, remembered.H)
			: std::max(28.0f, estimatedHeight);

		float x = originPos.x;
		float y = originPos.y;
		if (vp.x > 16.0f && vp.y > 16.0f)
		{
			x = std::clamp(x, 4.0f, std::max(4.0f, vp.x - guessW - 4.0f));
			y = std::clamp(y, 4.0f, std::max(4.0f, vp.y - guessH - 4.0f));
		}

		if (remembered.LastFrame + 1 == ctx.Frame()) y -= remembered.Scroll;
		const WuiRect rect { x, y, guessW, guessH };
		if (panel)
			*panel = rect;

		AutoPopupFrame frame;
		frame.Begin(ctx, id);
		frame.Anchor = originPos;
		auto& cmds = ctx.Commands();
		const size_t startIdx = cmds.size();
		MenuSurface(ctx, rect, theme);
		const size_t endIdx = cmds.size();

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
			for (const auto& range : frame.Children)
				if (idx >= range.First.Commands && idx < range.Last.Commands)
					return true;
			return false;
		};

		bool hasBoundsY = frame.HasRecordedRect;
		float minY = frame.RecordedMinY;
		float maxY = frame.RecordedMaxY;
		float maxContentW = std::max(frame.MinWidth, frame.NaturalWidth);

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
				if (cmd.Rect.X <= frame.Origin.x + frame.Padding + 36.0f &&
					!std::binary_search(frame.AlignRight.begin(), frame.AlignRight.end(), idx))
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

		const auto vp = ctx.ViewportSize();
		const float finalW = vp.x > 16.0f ? std::min(maxContentW, vp.x - 8.0f) : maxContentW;
		const float contentH = hasBoundsY
			? std::max(28.0f, (maxY - frame.Origin.y) + frame.Padding)
			: 32.0f;
		const float finalH = vp.y > 16.0f ? std::min(contentH, vp.y - 8.0f) : contentH;

		// Clamp from the requested anchor, not the already clamped estimate.
		float finalX = frame.Anchor.x;
		float finalY = frame.Anchor.y;
		if (vp.x > 16.0f && vp.y > 16.0f)
		{
			finalX = std::clamp(finalX, 4.0f, std::max(4.0f, vp.x - finalW - 4.0f));
			finalY = std::clamp(finalY, 4.0f, std::max(4.0f, vp.y - finalH - 4.0f));
		}
		const WuiRect finalPanel { finalX, finalY, finalW, finalH };
		AutoPopupSize& remembered = ctx.Persist<AutoPopupSize>(id ^ 0xA070u, AutoPopupSize {});
		float scroll = remembered.LastFrame + 1 == ctx.Frame() ? remembered.Scroll : 0.0f;
		if (ctx.IsHovered(finalPanel)) scroll -= ctx.Input().Wheel * theme.ControlHeight * 2;
		scroll = std::clamp(frame.ScrollToFocus(scroll, finalH), 0.0f, contentH - finalH);
		frame.Place(finalPanel, { finalX - frame.Origin.x, finalY - frame.Origin.y - scroll });
		if (finalH < contentH)
		{
			// Insert backwards to preserve recorded indices. Children are
			// independent surfaces and must not inherit the scrolling clip.
			auto clip = [&](size_t begin, size_t end) {
				if (begin >= end) return;
				cmds.insert(cmds.begin() + end, WuiDrawCommand { WuiDrawKind::ClipPop });
				cmds.insert(cmds.begin() + begin, WuiDrawCommand { WuiDrawKind::ClipPush, finalPanel });
			};
			size_t end = totalEnd;
			for (auto it = frame.Children.rbegin(); it != frame.Children.rend(); ++it)
			{
				clip(it->Last.Commands, end);
				end = it->First.Commands;
			}
			clip(frame.SurfaceEndIdx, end);
		}
		remembered.W = finalW;
		remembered.H = finalH;
		remembered.Scroll = scroll;
		remembered.LastFrame = ctx.Frame();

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
		if (ctx.IsPopupOpen(id))
		{
			ctx.RegisterOverlayRect(finalPanel);
			ctx.PushHoverBlocker(finalPanel);
		}
		else
			frame.Retire();
		if (!stack.empty() && stack.back().Ctx == &ctx)
			stack.back().Children.push_back({ frame.First, frame.Here() });
		ctx.PopOverlay();
		return finalPanel;
	}

	bool BeginContextMenu(WuiContext& ctx, WuiId id, const glm::vec2& pinnedPos, float width,
		size_t itemCount, WuiRect* panel, const WuiTheme& theme)
	{
		const float estH = itemCount > 0 ? (static_cast<float>(itemCount) * 22.0f + 8.0f) : 40.0f;
		if (!BeginAutoPopup(ctx, id, pinnedPos, width, panel, theme, 4.0f, estH)) return false;
		AutoPopupStack().back().ContextMenu();
		return true;
	}

	void EndContextMenu(WuiContext& ctx, WuiId id, const WuiRect& panel, const WuiTheme& theme)
	{
		(void)panel;
		if (ctx.WasKeyPressed(KeyCodes::Escape) && !ctx.IsTextInputActive()) ctx.ClosePopup(id);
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
		auto& stack = AutoPopupStack();
		if (!stack.empty() && stack.back().Ctx == &ctx && stack.back().WholeRow(rect))
			stack.back().Stretch.push_back(ctx.Commands().size());
		ctx.Commands().push_back({ WuiDrawKind::Rect,
			{ rect.X + 8.0f, rect.Y + rect.H * 0.5f, std::max(0.0f, rect.W - 16.0f), 1.0f }, theme.BorderStrong, 0.0f });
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
