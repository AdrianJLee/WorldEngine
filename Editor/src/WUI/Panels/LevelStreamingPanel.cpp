#include "wldpch.h"
#include "WUI/Panels/LevelStreamingPanel.h"
#include "World/WUI/WuiWidgets.h"
#include "World/WUI/Widgets/WuiChrome.h"

namespace World
{
	void LevelStreamingPanel::EnsureInitialized()
	{
		if (m_Initialized)
			return;
		m_Initialized = true;

		m_DataLayerManager.RegisterLayer(1, "Base_World", true);
		m_DataLayerManager.RegisterLayer(2, "Day", true);
		m_DataLayerManager.RegisterLayer(4, "Night", false);
	}

	void LevelStreamingPanel::OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host)
	{
		const Wui::WuiTheme& theme = host.Theme();
		EnsureInitialized();

		const Wui::WuiRect area{ rect.X + 6, rect.Y + 6, rect.W - 12, rect.H - 12 };
		Wui::PanelBackground(ctx, area, theme.PanelHeader, 4.0f);
		Wui::HighlightOutline(ctx, area, theme.Border, 4.0f, 1.0f);

		float y = area.Y + 8.0f;
		Wui::Label(ctx, { area.X + 10.0f, y }, "(Level Streaming)", theme.Text, 15.0f);
		y += 26.0f;

		// 1. World Origin Offset
		const auto& origin = m_WorldSpace.GetOriginOffset();
		std::string originStr = "World Origin Offset: X: " + std::to_string(static_cast<int64_t>(origin.x)) +
		                        " m, Y: " + std::to_string(static_cast<int64_t>(origin.y)) +
		                        " m, Z: " + std::to_string(static_cast<int64_t>(origin.z)) + " m";
		Wui::Label(ctx, { area.X + 10.0f, y }, originStr, theme.TextMuted, 13.0f);
		y += 22.0f;

		Wui::Label(ctx, { area.X + 10.0f, y }, "Relocation threshold: 1000m (guards against float jitter and clipping)", theme.TextMuted, 13.0f);
		y += 28.0f;

		// 2. Data Layers
		Wui::Label(ctx, { area.X + 10.0f, y }, "(Data Layers):", theme.Text, 14.0f);
		y += 24.0f;

		const bool isDay = m_DataLayerManager.IsLayerActive("Day");
		const bool isNight = m_DataLayerManager.IsLayerActive("Night");

		std::string dayLabel = std::string("Day: ") + (isDay ? "[Active]" : "[Disabled]");
		std::string nightLabel = std::string("Night: ") + (isNight ? "[Active]" : "[Disabled]");

		Wui::Label(ctx, { area.X + 10.0f, y }, "Base_World: ", theme.TextMuted, 13.0f);
		y += 20.0f;
		Wui::Label(ctx, { area.X + 10.0f, y }, dayLabel, isDay ? theme.Accent : theme.TextMuted, 13.0f);
		y += 20.0f;
		Wui::Label(ctx, { area.X + 10.0f, y }, nightLabel, isNight ? theme.Accent : theme.TextMuted, 13.0f);
		y += 26.0f;

		if (Wui::Button(ctx, Wui::HashId("level.toggle_day_night"), { area.X + 10.0f, y, 180.0f, 24.0f }, "(Toggle Day/Night)", theme))
		{
			m_DataLayerManager.SetLayerActive("Day", !isDay);
			m_DataLayerManager.SetLayerActive("Night", isDay);
		}
		y += 36.0f;

		// 3. AI & NavMesh
		Wui::Label(ctx, { area.X + 10.0f, y }, "AI (AI & Navigation):", theme.Text, 14.0f);
		y += 24.0f;
		Wui::Label(ctx, { area.X + 10.0f, y }, "NavMesh TileCache : (Ready)", theme.TextMuted, 13.0f);
		y += 20.0f;
		Wui::Label(ctx, { area.X + 10.0f, y }, "AI LOD: (Tier 1~3 Active)", theme.TextMuted, 13.0f);
		y += 20.0f;
		Wui::Label(ctx, { area.X + 10.0f, y }, ": (Guard Enabled)", theme.TextMuted, 13.0f);
	}
}
