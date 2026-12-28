#include "wldpch.h"
#include "World/WUI/Widgets/WuiModal.h"

#include "World/Core/KeyCodes.h"
#include "World/WUI/WuiAccessibility.h"
#include "World/WUI/WuiLocalization.h"

#include <algorithm>
#include <vector>

namespace World::Wui
{
	namespace
	{
		void RegisterAccessNode(WuiId id, const std::string& kind, const WuiRect& rect,
			const std::string& label, const std::string& value, bool enabled, bool interactive)
		{
			if (id == 0)
				return;
			WuiAccessNode node;
			node.Id = id;
			node.Window = WuiAccessibility::Get().CurrentWindow();
			node.Panel = WuiAccessibility::Get().CurrentPanel();
			node.Kind = kind;
			node.Label = label;
			node.Value = value;
			node.Rect = rect;
			node.Enabled = enabled;
			node.Interactive = interactive;
			WuiAccessibility::Get().Register(node);
		}
	}

	void BeginModalInputBlock(WuiContext& ctx)
	{
		const glm::vec2 viewport = ctx.ViewportSize();
		ctx.PushHoverBlocker({ 0.0f, 0.0f, viewport.x, viewport.y });
	}

	void EndModalInputBlock(WuiContext& ctx)
	{
		// Floating panels and child popups may have registered smaller
		// blockers after the modal barrier. Leave those owners intact.
		auto& blocks = ctx.m_HoverBlockers;
		const auto viewport = ctx.ViewportSize();
		const auto barrier = std::find_if(blocks.rbegin(), blocks.rend(), [&](const WuiRect& rect) {
			return rect.X == 0 && rect.Y == 0 && rect.W == viewport.x && rect.H == viewport.y;
		});
		if (barrier != blocks.rend()) blocks.erase(std::next(barrier).base());
	}

	bool BeginModalFrame(WuiContext& ctx, const ModalFrameDesc& desc, WuiRect* frameRect,
		bool* escapePressed, const WuiTheme& theme)
	{
		if (desc.Id == 0 || ctx.Modal() != desc.Id)
			return false;
		ctx.PushOverlay();

		const glm::vec2 viewport = ctx.ViewportSize();
		const WuiRect frame { (viewport.x - desc.Size.x) * 0.5f, (viewport.y - desc.Size.y) * 0.5f,
			desc.Size.x, desc.Size.y };
		if (frameRect)
			*frameRect = frame;
		ctx.RegisterOverlayRect(frame);

		ctx.Commands().push_back({ WuiDrawKind::Rect, { 0, 0, viewport.x, viewport.y }, { 0, 0, 0, 0.5f }, 0.0f });
		ctx.Commands().push_back({ WuiDrawKind::Rect, frame, theme.PanelBg, 5.0f });

		const float titleHeight = std::max(20.0f, desc.TitleHeight);
		const WuiRect titleBar { frame.X, frame.Y, frame.W, titleHeight };
		constexpr float titleFont = 16.0f;
		ctx.Commands().push_back({ WuiDrawKind::Rect, titleBar, theme.PanelHeader, 5.0f });
		ctx.Commands().push_back({ WuiDrawKind::RectOutline, frame, theme.Border, 5.0f, 1.0f });
		const std::string localizedTitle = LocalizeLiteral(desc.Title);
		ctx.Commands().push_back({ WuiDrawKind::Text,
			{ frame.X + 14.0f, frame.Y + std::max(2.0f, (titleHeight - titleFont) * 0.5f), 0, 0 },
			theme.Text, 0.0f, 1.0f, localizedTitle, titleFont, true });
		RegisterAccessNode(desc.Id, "text", titleBar, localizedTitle, localizedTitle, true, false);

		if (escapePressed)
			*escapePressed = ctx.WasKeyPressed(KeyCodes::Escape);
		return true;
	}

	void EndModalFrame(WuiContext& ctx)
	{
		ctx.PopOverlay();
	}

	int ModalButtons(WuiContext& ctx, const WuiRect& frameRect, const ModalButtonDesc* buttons,
		std::size_t count, const WuiTheme& theme)
	{
		constexpr float gap = 8.0f;
		constexpr float minFlexWidth = 48.0f;
		constexpr float maxFlexWidth = 240.0f;
		if (buttons == nullptr || count == 0)
			return -1;

		const float available = std::max(80.0f, frameRect.W - ModalFooterPadding * 2.0f);
		const float totalGap = gap * static_cast<float>(count - 1);
		std::vector<float> widths(count, 0.0f);
		float fixedTotal = 0.0f;
		std::size_t flexCount = 0;
		for (std::size_t i = 0; i < count; ++i)
		{
			if (buttons[i].Width > 0.0f)
			{
				widths[i] = buttons[i].Width;
				fixedTotal += buttons[i].Width;
			}
			else
				++flexCount;
		}
		if (flexCount > 0)
		{
			const float share = (available - totalGap - fixedTotal) / static_cast<float>(flexCount);
			const float flexWidth = std::max(minFlexWidth, std::min(maxFlexWidth, share));
			for (std::size_t i = 0; i < count; ++i)
				if (widths[i] <= 0.0f)
					widths[i] = flexWidth;
		}
		float rowWidth = totalGap;
		for (const float width : widths)
			rowWidth += width;
		if (rowWidth > available)
		{
			const float scale = std::max(0.2f, (available - totalGap) / std::max(1.0f, rowWidth - totalGap));
			rowWidth = totalGap;
			for (float& width : widths)
			{
				width = std::max(24.0f, width * scale);
				rowWidth += width;
			}
		}
		float x = fixedTotal > 0.0f ? frameRect.X + ModalFooterPadding
			: frameRect.X + (frameRect.W - rowWidth) * 0.5f;
		const float y = frameRect.Y + frameRect.H - ModalFooterPadding - ModalFooterHeight;

		int clicked = -1;
		for (std::size_t i = 0; i < count; ++i)
		{
			const WuiRect rect { x, y, widths[i], ModalFooterHeight };
			if (buttons[i].Enabled)
			{
				if (Button(ctx, buttons[i].Id, rect, buttons[i].Label, theme) && clicked < 0)
					clicked = static_cast<int>(i);
			}
			else
			{
				RegisterAccessNode(buttons[i].Id, "button", rect, buttons[i].Label, std::string(), false, false);
				ctx.ActivateButton(buttons[i].Id, rect, false);
				ctx.Commands().push_back({ WuiDrawKind::Rect, rect, theme.ButtonBg, 3.0f });
				ctx.Commands().push_back({ WuiDrawKind::RectOutline, rect, theme.Border, 3.0f, 1.0f });
				ctx.Commands().push_back({ WuiDrawKind::Text,
					{ rect.X + 8.0f, rect.Y + (rect.H - 15.0f) * 0.5f, 0, 0 },
					theme.TextMuted, 0.0f, 1.0f, LocalizeLiteral(buttons[i].Label), 15.0f, false });
			}
			x += widths[i] + gap;
		}
		return clicked;
	}

	ModalResult ModalFooter(WuiContext& ctx, const WuiRect& frameRect, const std::string& confirmLabel,
		const std::string& cancelLabel, WuiId confirmId, WuiId cancelId, bool confirmEnabled,
		const WuiTheme& theme)
	{
		constexpr float fontSize = 15.0f;
		const std::string localizedConfirm = LocalizeLiteral(confirmLabel);
		const std::string localizedCancel = LocalizeLiteral(cancelLabel);
		const float confirmW = std::min(200.0f, std::max(110.0f, ctx.MeasureTextWidth(localizedConfirm, fontSize) + 30.0f));
		const float cancelW = std::min(160.0f, std::max(90.0f, ctx.MeasureTextWidth(localizedCancel, fontSize) + 30.0f));
		const ModalButtonDesc buttons[2] = {
			{ localizedConfirm, confirmId, confirmEnabled, confirmW },
			{ localizedCancel, cancelId, true, cancelW },
		};
		const int clicked = ModalButtons(ctx, frameRect, buttons, 2, theme);
		if (clicked == 0)
			return ModalResult::Confirm;
		if (clicked == 1)
			return ModalResult::Cancel;
		return ModalResult::None;
	}
}
