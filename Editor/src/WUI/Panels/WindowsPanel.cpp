#include "wldpch.h"
#include "WUI/Panels/WindowsPanel.h"
#include "WUI/Panels/PhysicsPainterPanel.h"

#include "World/WUI/WuiWidgets.h"
#include "World/WUI/Widgets/WuiChrome.h"

namespace World
{
	void WindowsPanel::OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host)
	{
		const Wui::WuiTheme& theme = host.Theme();
		const size_t count = host.IndependentWindowCount();
		Wui::Label(ctx, { rect.X + 8, rect.Y + 6 }, "Floating Windows (detached):" + std::to_string(count), theme.TextMuted, 13.0f);

		float y = rect.Y + 26.0f;
		for (size_t i = 0; i < count; ++i)
		{
			const std::string panel = host.IndependentWindowPanel(i);
			const std::string label = host.IndependentWindowLabel(i);
			const Wui::WuiRect row { rect.X + 6, y, std::max(120.0f, rect.W - 12), 26.0f };
			Wui::HoverRow(ctx, row, ctx.IsHovered(row), false, theme);
			Wui::Label(ctx, { row.X + 8, row.Y + 6 }, label, theme.Text, 14.0f);

			const Wui::WuiRect focus { row.X + row.W - 150, row.Y + 2, 62, 22 };
			const Wui::WuiRect dockBack { row.X + row.W - 82, row.Y + 2, 74, 22 };
			if (Wui::Button(ctx, Wui::HashId(("window.focus." + panel).c_str()), focus, "Focus", theme))
				host.FocusIndependentWindow(panel);
			if (Wui::Button(ctx, Wui::HashId(("window.dock." + panel).c_str()), dockBack, "Dock", theme))
				host.DockBackIndependentWindow(panel);
			y += 30.0f;
		}

		if (count == 0)
		{
			Wui::Label(ctx, { rect.X + 8, y + 4 }, "Drag a panel tab outside the window to create a floating window.", theme.TextMuted, 13.0f);
			y += 24.0f;
		}

		y += 12.0f;
		const float startX = rect.X + 8.0f;
		const float contentW = std::max(120.0f, rect.W - 16.0f);
		Wui::Label(ctx, { startX, y }, "(Level Authoring Tools)", theme.Accent, theme.FontSizeSmall);
		y += 20.0f;

		const Wui::WuiRect toolCardRect { startX, y, contentW, 58.0f };
		Wui::PanelBackground(ctx, toolCardRect, theme.ContentBg, 4.0f);
		Wui::HighlightOutline(ctx, toolCardRect, theme.Border, 4.0f, 1.0f);

		const bool painterActive = PhysicsPainterPanel::IsActive();
		const std::string painterStatus = painterActive ? "[On]" : "[Off]";
		Wui::Label(ctx, { toolCardRect.X + 8.0f, toolCardRect.Y + 8.0f },
			"(Physics Painter):" + painterStatus,
			painterActive ? theme.Success : theme.Text, theme.FontSizeSmall);

		char pDetail[128];
		std::snprintf(pDetail, sizeof(pDetail), ": %.1fm |",
			PhysicsPainterPanel::GetBrushRadius(), PhysicsPainterPanel::GetBrushDensity());
		Wui::Label(ctx, { toolCardRect.X + 8.0f, toolCardRect.Y + 28.0f }, pDetail, theme.TextMuted, 11.0f);

		const float toggleBtnW = 90.0f;
		const Wui::WuiRect toggleBtn { toolCardRect.X + toolCardRect.W - toggleBtnW - 8.0f, toolCardRect.Y + 8.0f, toggleBtnW, 22.0f };
		if (Wui::Button(ctx, Wui::HashId("windows.toggle.physicspainter"), toggleBtn,
			painterActive ? "Disable Brush" : "Enable Brush", theme))
		{
			PhysicsPainterPanel::ToggleActive();
		}
		Wui::Tooltip(ctx, toggleBtn, "Toggle the 3D viewport ground-raycast scatter brush");

		const float openBtnW = 90.0f;
		const Wui::WuiRect openBtn { toolCardRect.X + toolCardRect.W - openBtnW - 8.0f, toolCardRect.Y + 32.0f, openBtnW, 20.0f };
		if (Wui::Button(ctx, Wui::HashId("windows.open.physicspainter"), openBtn, "Focus Panel", theme))
		{
			host.FocusIndependentWindow("physicspainter");
		}
		Wui::Tooltip(ctx, openBtn, "Focus or open the Physics Brush settings panel");
	}
}
