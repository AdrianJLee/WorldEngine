#pragma once

#include "WUI/Common/AdaptiveToolbar.h"

namespace World::SpriteEditor
{
	struct Header
	{
		Wui::WuiRect Place, Save;
		float Bottom;

		Header(Wui::WuiContext& ctx, const Wui::WuiRect& panel, const Wui::WuiTheme& theme,
			const std::string& path, const std::string& place, const std::string& save)
		{
			const float available = std::max(0.0f, panel.W - 32);
			const float placeW = Editor::ToolbarButtonWidth(ctx, place);
			const float saveW = Editor::ToolbarButtonWidth(ctx, save + " *");
			const bool split = available < placeW + saveW + 104;
			const Wui::WuiRect bar { panel.X + 8, panel.Y + 8, panel.W - 16, split ? 60.0f : 32.0f };
			Wui::BarSurface(ctx, bar, theme.PanelHeader, theme.Border);
			const float scale = std::min(1.0f, std::max(0.0f, available - 4) / (placeW + saveW));
			Bottom = bar.Y + bar.H;
			Save = { bar.X + bar.W - 8 - saveW * scale, Bottom - 28, saveW * scale, 24 };
			Place = { Save.X - 4 - placeW * scale, Save.Y, placeW * scale, 24 };
			Wui::LiteralLabel(ctx, { bar.X + 8, bar.Y + 4, split ? available : Place.X - bar.X - 16, 24 },
				path, theme.Text, theme.FontSizeBody);
		}
	};

	// Stack the two work areas in narrow detached windows. A separate scrollbar
	// keeps both reachable without stealing wheel input from lists or the map.
	class Columns
	{
	public:
		Wui::WuiRect Left, Right;

		Columns(Wui::WuiContext& ctx, Wui::WuiRect body, const Wui::WuiTheme& theme,
			const std::string& owner, float preferredLeft, float minLeft, float minRight,
			float leftHeight, float rightHeight, float& scroll)
			: m_Ctx(ctx), m_Scroll(scroll), m_Clip(ctx, body)
		{
			const bool stacked = body.W < minLeft + minRight + 24;
			const float height = std::max(body.H, stacked ? leftHeight + 8 + rightHeight : std::max(leftHeight, rightHeight));
			m_MaxScroll = height - body.H;
			if (m_MaxScroll > 0)
			{
				Wui::ScrollBar(ctx, Wui::HashId((owner + "/body").c_str()),
					{ body.X + body.W - 12, body.Y, 12, body.H }, height, body.H, scroll, theme, false);
				body.W -= 16;
				m_Wheel = ctx.IsHovered(body);
			}
			else scroll = 0;
			const float w = stacked ? body.W : std::clamp(preferredLeft, minLeft, body.W - minRight - 8);
			Left = { body.X, body.Y - scroll, w, stacked ? leftHeight : height };
			Right = stacked ? Wui::WuiRect { body.X, Left.Y + Left.H + 8, w, height - Left.H - 8 }
				: Wui::WuiRect { body.X + w + 8, Left.Y, body.W - w - 8, height };
		}

		void ReserveWheel(const Wui::WuiRect& child)
		{
			if (m_Ctx.IsHovered(child)) m_Wheel = false;
		}

		~Columns()
		{
			if (m_Wheel) m_Scroll = std::clamp(m_Scroll - m_Ctx.Input().Wheel * 40, 0.0f, m_MaxScroll);
		}

	private:
		Wui::WuiContext& m_Ctx;
		float& m_Scroll;
		Wui::ClipScope m_Clip;
		float m_MaxScroll = 0;
		bool m_Wheel = false;
	};
}
