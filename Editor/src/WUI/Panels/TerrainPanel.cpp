#include "World/Environment/PCGBiome.h"
#include "World/Scene/Hierarchy.h"
#include "WUI/Panels/TerrainPanel.h"
#include "WUI/Common/EditorAssetCatalog.h"
#include "WUI/Common/AssetThumbnailRenderer.h"
#include "World/WUI/Widgets/WuiChrome.h"
#include "World/WUI/WuiWidgets.h"
#include "World/WUI/WuiLocalization.h"
#include "World/Core/Log.h"
#include "World/Core/KeyCodes.h"
#include "World/Core/StringPool.h"
#include "World/Command/CommandHistory.h"
#include "World/Scene/Components.h"
#include "World/Utils/Paths.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <iostream>

namespace World
{
	TerrainPanel::TerrainPanel()
	{
		CreateDefaultTerrain(256, 256, 1.0f);
	}

	void TerrainPanel::CreateDefaultTerrain(uint32_t width, uint32_t height, float cellSize)
	{
		m_Terrain = std::make_shared<TerrainData>(width, height, cellSize, 1.0f);
		if (m_Terrain)
		{
			m_Terrain->GetLayer(0).Name = "Grass";
			m_Terrain->GetLayer(0).AlbedoTexture = AssetRef { StringPool::Get().InternPath("engine/textures/terrain/grass_albedo.png"), AssetId{} };
			m_Terrain->GetLayer(0).NormalTexture = AssetRef { StringPool::Get().InternPath("engine/textures/terrain/grass_normal.png"), AssetId{} };
			m_Terrain->GetLayer(0).Roughness = 0.8f;
			m_Terrain->GetLayer(0).Tiling = glm::vec2(10.0f, 10.0f);

			m_Terrain->GetLayer(1).Name = "Dirt";
			m_Terrain->GetLayer(1).AlbedoTexture = AssetRef { StringPool::Get().InternPath("engine/textures/terrain/dirt_albedo.png"), AssetId{} };
			m_Terrain->GetLayer(1).NormalTexture = AssetRef { StringPool::Get().InternPath("engine/textures/terrain/dirt_normal.png"), AssetId{} };
			m_Terrain->GetLayer(1).Roughness = 0.9f;
			m_Terrain->GetLayer(1).Tiling = glm::vec2(10.0f, 10.0f);

			m_Terrain->GetLayer(2).Name = "Rock";
			m_Terrain->GetLayer(2).AlbedoTexture = AssetRef { StringPool::Get().InternPath("engine/textures/terrain/rock_albedo.png"), AssetId{} };
			m_Terrain->GetLayer(2).NormalTexture = AssetRef { StringPool::Get().InternPath("engine/textures/terrain/rock_normal.png"), AssetId{} };
			m_Terrain->GetLayer(2).Roughness = 0.6f;
			m_Terrain->GetLayer(2).Tiling = glm::vec2(5.0f, 5.0f);

			m_Terrain->GetLayer(3).Name = "Sand";
			m_Terrain->GetLayer(3).AlbedoTexture = AssetRef { StringPool::Get().InternPath("engine/textures/terrain/sand_albedo.png"), AssetId{} };
			m_Terrain->GetLayer(3).NormalTexture = AssetRef { StringPool::Get().InternPath("engine/textures/terrain/sand_normal.png"), AssetId{} };
			m_Terrain->GetLayer(3).Roughness = 0.9f;
			m_Terrain->GetLayer(3).Tiling = glm::vec2(10.0f, 10.0f);
		}
		m_Dirty = false;
		m_StatusFeedback = Wui::TrFormat("panel.terrain.initialized",
			"Initialized {width}x{height} landscape base.",
			{ { "width", std::to_string(width) }, { "height", std::to_string(height) } });
	}

	bool TerrainPanel::LoadTerrain(const std::string& path)
	{
		if (!m_Terrain)
			m_Terrain = std::make_shared<TerrainData>();

		if (m_Terrain->LoadFromFile(path))
		{
			m_LoadedPath = path;
			m_Dirty = false;
			m_StatusFeedback = "Loaded terrain asset: " + path;
			return true;
		}
		m_StatusFeedback = "Failed to load terrain: " + path;
		return false;
	}

	bool TerrainPanel::SaveTerrain(const std::string& path)
	{
		if (!m_Terrain)
			return false;

		if (m_Terrain->SaveToFile(path))
		{
			m_LoadedPath = path;
			m_Dirty = false;
			m_StatusFeedback = "Saved terrain asset: " + path;
			return true;
		}
		m_StatusFeedback = "Failed to save terrain: " + path;
		return false;
	}

	bool TerrainPanel::OnShortcut(uint32_t keyCode, bool ctrl, bool shift, bool alt)
	{
		(void)ctrl;
		(void)alt;
		if (keyCode == KeyCodes::LeftBracket)
		{
			if (shift)
				SetBrushStrength(m_BrushStrength - 0.05f);
			else
				SetBrushRadius(m_BrushRadius - 1.0f);
			return true;
		}
		else if (keyCode == KeyCodes::RightBracket)
		{
			if (shift)
				SetBrushStrength(m_BrushStrength + 0.05f);
			else
				SetBrushRadius(m_BrushRadius + 1.0f);
			return true;
		}
		return false;
	}

	void TerrainPanel::OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host)
	{
		const Wui::WuiTheme& theme = host.Theme();
		Wui::Panel(ctx, rect, Title(), theme);

		const float pad = theme.Pad;
		const float startX = rect.X + pad;
		const float contentW = rect.W - pad * 2.0f;
		float curY = rect.Y + 32.0f + pad;

		Ref<Scene> activeScene = host.GetActiveScene();
		m_BoundEntity = {};
		if (activeScene)
		{
			Entity selected = host.GetSelectedEntity();
			if (selected.IsValid() && selected.GetScene() == activeScene.get() && selected.HasComponent<TerrainComponent>())
			{
				m_BoundEntity = selected;
			}
			else
			{
				const auto& registry = std::as_const(*activeScene).GetRegistry();
				for (auto [handle, comp] : registry.view<TerrainComponent>().each())
				{
					m_BoundEntity = Entity(activeScene.get(), handle);
					break;
				}
			}
		}

		if (m_BoundEntity.IsValid())
		{
			auto& comp = m_BoundEntity.GetComponent<TerrainComponent>();
			m_Terrain = TerrainRenderer::GetOrCreateTerrainData(comp.TerrainAsset, comp.CellSize, comp.HeightScale);
		}
		else
		{
			m_Terrain.reset();
		}

		if (!m_BoundEntity.IsValid() || !m_Terrain)
		{
			if (!host.IsReadOnlyMode())
				RenderWizard(ctx, startX, curY, contentW, theme, host);
			if (!m_StatusFeedback.empty())
			{
				const float statusY = rect.Y + rect.H - 24.0f;
				Wui::Label(ctx, { startX, statusY }, m_StatusFeedback, theme.TextMuted, theme.FontSizeSmall);
			}
			return;
		}

		std::string entityTag = "Landscape";
		if (m_BoundEntity.HasComponent<TagComponent>())
			entityTag = StringPool::Get().NameOf(m_BoundEntity.GetComponent<TagComponent>().Tag);
		char tagBuf[128] = {};
		std::snprintf(tagBuf, sizeof(tagBuf), ": [%s] : %ux%u (%.0fm x %.0fm)",
			entityTag.c_str(), m_Terrain->GetWidth(), m_Terrain->GetHeight(),
			m_Terrain->GetWorldWidth(), m_Terrain->GetWorldHeight());
		Wui::Label(ctx, { startX, curY }, tagBuf, theme.TextMuted, theme.FontSizeSmall);
		curY += 22.0f;

		if (host.IsReadOnlyMode())
		{
			Wui::Label(ctx, { startX, curY + 2.0f },
				"Play / Simulate :",
				theme.Warning, theme.FontSizeBody);
			return;
		}

		const std::vector<std::string> tabs = { "Sculpt", "Paint", "Manage" };
		if (Wui::TabBar(ctx, Wui::HashId("terrain.tabs"), { startX, curY, contentW, 28.0f }, tabs, m_ActiveTabIdx, theme))
		{
			m_ActiveTab = static_cast<TerrainToolTab>(m_ActiveTabIdx);
		}
		curY += 34.0f;

		switch (m_ActiveTab)
		{
		case TerrainToolTab::Sculpt:
			RenderSculptTab(ctx, startX, curY, contentW, theme, host);
			break;
		case TerrainToolTab::Paint:
			RenderPaintTab(ctx, startX, curY, contentW, theme, host);
			break;
		case TerrainToolTab::Settings:
			RenderSettingsTab(ctx, startX, curY, contentW, theme, host);
			break;
		}

		if (!m_StatusFeedback.empty())
		{
			const float statusY = rect.Y + rect.H - 24.0f;
			Wui::Label(ctx, { startX, statusY }, m_StatusFeedback, theme.TextMuted, theme.FontSizeSmall);
		}
	}

	void TerrainPanel::RenderWizard(Wui::WuiContext& ctx, float startX, float& currentY, float contentWidth, const Wui::WuiTheme& theme, PanelHost& host)
	{
		const float pad = theme.PadSmall;

		Wui::Label(ctx, { startX, currentY + 2.0f }, "✦ Create 3D Landscape", theme.Accent, theme.FontSizeBody);
		currentY += 26.0f;

		Wui::Label(ctx, { startX, currentY }, "The scene has no terrain. Choose a level size to create one:", theme.TextMuted, theme.FontSizeSmall);
		currentY += 22.0f;

		const struct PresetSpec { int64_t res; const char* label; } presets[3] = {
			{ 127, "127x127\nSmall Area" },
			{ 255, "255x255\nStandard Level (Recommended)" },
			{ 511, "511x511\nLarge Open World" }
		};
		const float presetW = (contentWidth - 2.0f * pad) / 3.0f;
		const float presetH = 34.0f;
		for (int i = 0; i < 3; ++i)
		{
			const Wui::WuiRect btnRect { startX + static_cast<float>(i) * (presetW + pad), currentY, presetW, presetH };
			auto btnTheme = theme;
			if (m_WizardResolution == presets[i].res)
			{
				btnTheme.ButtonBg = theme.ActiveBg;
				btnTheme.Border = theme.Accent;
			}
			if (Wui::Button(ctx, Wui::HashId(("terrain.wizard.preset." + std::to_string(i)).c_str()), btnRect, presets[i].label, btnTheme))
			{
				m_WizardResolution = presets[i].res;
			}
		}
		currentY += presetH + 14.0f;

		const Wui::WuiRect createBtnRect { startX, currentY, contentWidth, 34.0f };
		auto createTheme = theme;
		createTheme.ButtonBg = theme.ActiveBg;
		createTheme.Border = theme.Accent;
		if (Wui::Button(ctx, Wui::HashId("terrain.wizard.create"), createBtnRect, "✦ (Create Landscape)", createTheme))
		{
			Ref<Scene> scene = host.GetActiveScene();
			if (scene)
			{
				Entity created;
				const uint32_t res = static_cast<uint32_t>(m_WizardResolution);
				const float cell = m_WizardCellSize;
				const float hScale = m_WizardHeightScale;
				if (scene->DeferStructuralChange([&created, res, cell, hScale](Scene& s)
					{
						created = Entity::CreateEntity(&s, "Landscape");
						created.AddComponent<TransformComponent>();
						auto& comp = created.AddComponent<TerrainComponent>();
						comp.TerrainAsset = AssetRef { StringPool::Get().InternPath("terrains/default.wterrain"), AssetId{} };
						comp.CellSize = cell;
						comp.HeightScale = hScale;
						comp.ChunkResolution = 64;
					}))
				{
					host.SetSelectedEntity(created);
					
					host.MarkDocumentDirty();
					CreateDefaultTerrain(res, res, cell);
					{
						std::error_code ec;
						std::filesystem::create_directories(World::Paths::AssetRoot() / "terrains", ec);
						SaveTerrain((World::Paths::AssetRoot() / "terrains/default.wterrain").generic_string());
					}
					m_StatusFeedback = "Created the 3D terrain entity.";
				}
			}
		}
		currentY += 40.0f;
	}

	void TerrainPanel::RenderSculptTab(Wui::WuiContext& ctx, float startX, float& currentY, float contentWidth, const Wui::WuiTheme& theme, PanelHost&)
	{
		const float rowH = theme.RowHeight;

		Wui::Label(ctx, { startX, currentY + 4.0f }, "(Sculpt Tools)", theme.Accent, theme.FontSizeBody);
		currentY += rowH;

		const struct ModeCard { TerrainSculptMode mode; const char* label; const char* tip; } sculptModes[4] = {
			{ TerrainSculptMode::Raise,   "✦ Raise/Lower", "Raise terrain height [hold Shift to invert]" },
			{ TerrainSculptMode::Smooth,  "~ Smooth", "Smooth steep drops and sharp peaks for natural ridges" },
			{ TerrainSculptMode::Flatten, "▬ Flatten", "Flatten terrain to the specified base height" },
			{ TerrainSculptMode::Erode,   "≈ Erosion", "Simulate rain erosion gullies and weathering" }
		};
		const float colW = (contentWidth - theme.PadSmall) * 0.5f;
		const float cardH = 26.0f;
		for (int i = 0; i < 4; ++i)
		{
			const int row = i / 2;
			const int col = i % 2;
			const Wui::WuiRect btnRect {
				startX + static_cast<float>(col) * (colW + theme.PadSmall),
				currentY + static_cast<float>(row) * (cardH + 4.0f),
				colW, cardH
			};
			auto btnTheme = theme;
			if (m_SculptMode == sculptModes[i].mode)
			{
				btnTheme.ButtonBg = theme.ActiveBg;
				btnTheme.Border = theme.Accent;
			}
			Wui::Tooltip(ctx, btnRect, sculptModes[i].tip);
			if (Wui::Button(ctx, Wui::HashId(("terrain.sculpt.btn." + std::to_string(i)).c_str()), btnRect, sculptModes[i].label, btnTheme))
			{
				m_SculptMode = sculptModes[i].mode;
				m_SculptModeIdx = i;
			}
		}
		currentY += 2.0f * (cardH + 4.0f) + 8.0f;

		Wui::Label(ctx, { startX, currentY + 3.0f }, "Radius (m):", theme.Text, theme.FontSizeSmall);
		Wui::DragFloat(ctx, Wui::HashId("terrain.brush.radius"), { startX + 70.0f, currentY, contentWidth - 70.0f, 22.0f }, m_BrushRadius, 0.5f, 0.5f, 150.0f, theme);
		currentY += 28.0f;

		Wui::Label(ctx, { startX, currentY + 3.0f }, "Strength (%):", theme.Text, theme.FontSizeSmall);
		Wui::DragFloat(ctx, Wui::HashId("terrain.brush.strength"), { startX + 70.0f, currentY, contentWidth - 70.0f, 22.0f }, m_BrushStrength, 0.01f, 0.01f, 1.0f, theme);
		currentY += 28.0f;

		Wui::Label(ctx, { startX, currentY + 3.0f }, "Falloff (%):", theme.Text, theme.FontSizeSmall);
		Wui::DragFloat(ctx, Wui::HashId("terrain.brush.falloff_factor"), { startX + 70.0f, currentY, contentWidth - 70.0f, 22.0f }, m_BrushFalloffFactor, 0.02f, 0.0f, 1.0f, theme);
		currentY += 28.0f;

		if (m_SculptMode == TerrainSculptMode::Flatten)
		{
			Wui::Label(ctx, { startX, currentY + 3.0f }, "(Target Y m):", theme.Text, theme.FontSizeSmall);
			Wui::DragFloat(ctx, Wui::HashId("terrain.target.height"), { startX + 130.0f, currentY, contentWidth - 130.0f, 22.0f }, m_TargetHeight, 0.5f, -100.0f, 1000.0f, theme);
			currentY += 28.0f;
		}

		currentY += 4.0f;
		Wui::Label(ctx, { startX, currentY }, "Shift + [ / Shift + [", theme.TextMuted, theme.FontSizeSmall);
		currentY += 22.0f;
	}

	void TerrainPanel::RenderPaintTab(Wui::WuiContext& ctx, float startX, float& currentY, float contentWidth, const Wui::WuiTheme& theme, PanelHost& host)
	{
		const float rowH = theme.RowHeight;

		Wui::Label(ctx, { startX, currentY + 4.0f }, "(Surface Material Splatmap)", theme.Accent, theme.FontSizeBody);
		currentY += rowH;

		const float halfBtnW = (contentWidth - theme.PadSmall) * 0.5f;
		const float btnH = 22.0f;
		if (Wui::Button(ctx, Wui::HashId("terrain.layer.add"), { startX, currentY, halfBtnW, btnH }, "+ Add Layer", theme))
		{
			if (m_Terrain)
			{
				TerrainLayer newLayer;
				const uint32_t newIdx = m_Terrain->GetLayerCount();
				newLayer.Name = "Layer " + std::to_string(newIdx);
				newLayer.Roughness = 0.85f;
				newLayer.Tiling = glm::vec2(16.0f, 16.0f);
				newLayer.AlbedoTexture.Path = StringPool::Get().InternPath("engine/textures/terrain/grass_albedo.png");
				newLayer.NormalTexture.Path = StringPool::Get().InternPath("engine/textures/terrain/grass_normal.png");
				m_Terrain->AddLayer(newLayer);
				m_ActivePaintLayer = newIdx;
				m_CachedPaintLayer = -1;
				m_StatusFeedback = "Added terrain material layer: " + newLayer.Name;
				host.MarkDocumentDirty();
			}
		}
		Wui::Tooltip(ctx, { startX, currentY, halfBtnW, btnH }, "Add a terrain material layer with independent texture and tiling parameters");

		if (Wui::Button(ctx, Wui::HashId("terrain.layer.remove"), { startX + halfBtnW + theme.PadSmall, currentY, halfBtnW, btnH }, "- Remove Layer", theme))
		{
			if (m_Terrain && m_Terrain->GetLayerCount() > 1)
			{
				const uint32_t toRemove = m_ActivePaintLayer;
				m_Terrain->RemoveLayer(toRemove);
				if (m_ActivePaintLayer >= m_Terrain->GetLayerCount())
					m_ActivePaintLayer = m_Terrain->GetLayerCount() - 1;
				m_CachedPaintLayer = -1;
				m_StatusFeedback = "Removed layer " + std::to_string(toRemove);
				host.MarkDocumentDirty();
			}
		}
		Wui::Tooltip(ctx, { startX + halfBtnW + theme.PadSmall, currentY, halfBtnW, btnH }, "Remove the selected material layer (at least 1 layer is required)");
		currentY += btnH + 6.0f;

		const uint32_t layerCount = m_Terrain ? m_Terrain->GetLayerCount() : 4;
		const float colW = (contentWidth - theme.PadSmall) * 0.5f;
		const float itemH = 26.0f;
		for (uint32_t i = 0; i < layerCount; ++i)
		{
			const int row = static_cast<int>(i / 2);
			const int col = static_cast<int>(i % 2);
			const Wui::WuiRect itemRect {
				startX + static_cast<float>(col) * (colW + theme.PadSmall),
				currentY + static_cast<float>(row) * (itemH + 3.0f),
				colW, itemH
			};
			auto itemTheme = theme;
			const bool isSelected = (m_ActivePaintLayer == i);
			if (isSelected)
			{
				itemTheme.ButtonBg = theme.ActiveBg;
				itemTheme.Border = theme.Accent;
				itemTheme.Text = theme.Accent;
			}

			const char* icons[6] = { "✦ ", "■ ", "▲ ", "≈ ", "◆ ", "● " };
			const char* icon = (i < 6) ? icons[i] : "• ";
			std::string title = std::string(icon) + std::to_string(i) + ": ";
			if (m_Terrain && i < m_Terrain->GetLayerCount())
				title += m_Terrain->GetLayer(i).Name.empty() ? ("Layer " + std::to_string(i)) : m_Terrain->GetLayer(i).Name;
			else
				title += "Layer " + std::to_string(i);

			if (Wui::Button(ctx, Wui::HashId(("terrain.paint.layer." + std::to_string(i)).c_str()), itemRect, title, itemTheme))
			{
				m_ActivePaintLayer = i;
				m_PaintLayerIdx = static_cast<int>(i);
				m_CachedPaintLayer = -1;
			}
		}
		const int totalGridRows = static_cast<int>((layerCount + 1) / 2);
		currentY += static_cast<float>(totalGridRows) * (itemH + 3.0f) + 4.0f;

		Wui::Label(ctx, { startX, currentY + 3.0f }, "Layer preset:", theme.TextMuted, theme.FontSizeSmall);
		const float presetFieldW = contentWidth - 65.0f;
		const Wui::WuiRect presetRect { startX + 65.0f, currentY, presetFieldW, 22.0f };

		struct TerrainPresetItem {
			const char* Label;
			const char* Name;
			const char* Albedo;
			const char* Normal;
			float Roughness;
			glm::vec2 Tiling;
		};
		static const TerrainPresetItem kTerrainPresets[] = {
			{ "(Select Preset)...", "", "", "", 0.0f, { 10.0f, 10.0f } },
			{ "Alpine Grass  [16x16, 0.85]", "Alpine Grass", "engine/textures/terrain/grass_albedo.png", "engine/textures/terrain/grass_normal.png", 0.85f, { 16.0f, 16.0f } },
			{ "Forest Dirt  [14x14, 0.90]", "Forest Dirt", "engine/textures/terrain/dirt_albedo.png", "engine/textures/terrain/dirt_normal.png", 0.90f, { 14.0f, 14.0f } },
			{ "Mountain Rock  [10x10, 0.65]", "Mountain Rock", "engine/textures/terrain/rock_albedo.png", "engine/textures/terrain/rock_normal.png", 0.65f, { 10.0f, 10.0f } },
			{ "Riverbed Sand  [18x18, 0.92]", "Riverbed Sand", "engine/textures/terrain/sand_albedo.png", "engine/textures/terrain/sand_normal.png", 0.92f, { 18.0f, 18.0f } },
			{ "Snow Field  [12x12, 0.50]", "Snow Field", "engine/textures/terrain/grass_albedo.png", "engine/textures/terrain/grass_normal.png", 0.50f, { 12.0f, 12.0f } },
			{ "Wetland Mud  [15x15, 0.95]", "Wetland Mud", "engine/textures/terrain/dirt_albedo.png", "engine/textures/terrain/dirt_normal.png", 0.95f, { 15.0f, 15.0f } },
			{ "Gravel Pebble  [12x12, 0.70]", "Gravel Pebble", "engine/textures/terrain/rock_albedo.png", "engine/textures/terrain/rock_normal.png", 0.70f, { 12.0f, 12.0f } }
		};
		std::vector<std::string> presetLabels;
		for (const auto& p : kTerrainPresets)
			presetLabels.push_back(p.Label);

		int curPresetIdx = 0;
		if (Wui::Combo(ctx, Wui::HashId("terrain.layer.preset_combo"), presetRect, "", presetLabels, curPresetIdx, theme) && curPresetIdx > 0)
		{
			if (m_Terrain && m_ActivePaintLayer < m_Terrain->GetLayerCount())
			{
				auto& layer = m_Terrain->GetLayer(m_ActivePaintLayer);
				const auto& p = kTerrainPresets[curPresetIdx];
				layer.Name = p.Name;
				layer.AlbedoTexture.Path = StringPool::Get().InternPath(p.Albedo);
				layer.NormalTexture.Path = StringPool::Get().InternPath(p.Normal);
				layer.Roughness = p.Roughness;
				layer.Tiling = p.Tiling;
				m_CachedPaintLayer = -1;
				m_StatusFeedback = "Applied preset to layer " + std::to_string(m_ActivePaintLayer) + " preset: " + p.Name;
				host.MarkDocumentDirty();
			}
		}
		currentY += 28.0f;

		if (m_Terrain && m_ActivePaintLayer < m_Terrain->GetLayerCount())
		{
			TerrainLayer& layer = m_Terrain->GetLayer(m_ActivePaintLayer);
			if (m_CachedPaintLayer != static_cast<int>(m_ActivePaintLayer))
			{
				m_EditLayerName = layer.Name;
				m_EditLayerAlbedo = layer.AlbedoTexture.Path.IsValid() ? std::string(StringPool::Get().PathOf(layer.AlbedoTexture.Path)) : "";
				m_EditLayerNormal = layer.NormalTexture.Path.IsValid() ? std::string(StringPool::Get().PathOf(layer.NormalTexture.Path)) : "";
				m_CachedPaintLayer = static_cast<int>(m_ActivePaintLayer);
			}

			Wui::Label(ctx, { startX, currentY + 4.0f }, "(Layer Inspector)", theme.Accent, theme.FontSizeSmall);
			currentY += 24.0f;

			Wui::Label(ctx, { startX, currentY + 4.0f }, "Name:", theme.TextMuted, theme.FontSizeSmall);
			if (Wui::TextField(ctx, Wui::HashId("terrain.layer.name"), { startX + 55.0f, currentY, contentWidth - 55.0f, 22.0f }, m_EditLayerName, theme))
			{
				layer.Name = m_EditLayerName;
				host.MarkDocumentDirty();
			}
			currentY += 26.0f;

			Wui::Label(ctx, { startX, currentY + 3.0f }, "Albedo:", theme.TextMuted, theme.FontSizeSmall);
			const float thumbSize = 22.0f;
			const float thumbPad = 4.0f;
			const Wui::WuiRect albThumbRect { startX + 55.0f, currentY, thumbSize, thumbSize };
			const Wui::WuiRect albComboRect { startX + 55.0f + thumbSize + thumbPad, currentY, contentWidth - 55.0f - thumbSize - thumbPad, 22.0f };

			if (!m_EditLayerAlbedo.empty() && m_EditLayerAlbedo != "(none)")
			{
				Editor::AssetThumbnailRenderer::DrawThumbnail(ctx, albThumbRect, m_EditLayerAlbedo, AssetCategory::Texture, theme);
				Wui::HighlightOutline(ctx, albThumbRect, theme.BorderStrong, 3.0f, 1.0f);
			}
			else
			{
				Wui::PanelBackground(ctx, albThumbRect, theme.ContentBg, 3.0f);
				Wui::HighlightOutline(ctx, albThumbRect, theme.Border, 3.0f, 1.0f);
				Wui::Label(ctx, { albThumbRect.X + thumbSize * 0.5f - 4.0f, albThumbRect.Y + (thumbSize - 14.0f) * 0.5f }, "+", theme.TextDisabled, 12.0f);
			}
			Wui::Tooltip(ctx, albThumbRect, m_EditLayerAlbedo.empty() || m_EditLayerAlbedo == "(none)" ? "Albedo" : (m_EditLayerAlbedo + " "));
			if (ctx.IsClicked(albThumbRect))
			{
				host.OpenAssetPicker("Albedo", AssetCategory::Texture, [this, &layer, &host](const std::string& picked) {
					const auto& texPaths = Editor::AssetCatalog::PathsFor(EditorAssetKind::TextureSource);
					layer.AlbedoTexture.Path = picked.empty() ? PathId() : StringPool::Get().InternPath(picked);
					m_EditLayerAlbedo = picked;
					if (picked.find("_albedo") != std::string::npos)
					{
						std::string pairedNorm = picked;
						size_t pPos = pairedNorm.find("_albedo");
						pairedNorm.replace(pPos, 7, "_normal");
						if (std::find(texPaths.begin(), texPaths.end(), pairedNorm) != texPaths.end())
						{
							layer.NormalTexture.Path = StringPool::Get().InternPath(pairedNorm);
							m_EditLayerNormal = pairedNorm;
						}
					}
					m_StatusFeedback = "Albedo:" + picked;
					host.MarkDocumentDirty();
				});
			}

			const auto& texPaths = Editor::AssetCatalog::PathsFor(EditorAssetKind::TextureSource);
			std::vector<std::string> albOptions;
			albOptions.push_back("(none)");
			for (const auto& tp : texPaths)
				albOptions.push_back(tp);

			int curAlbIdx = 0;
			if (!m_EditLayerAlbedo.empty())
			{
				std::string normAlb = (m_EditLayerAlbedo.rfind("engine/", 0) == 0) ? m_EditLayerAlbedo.substr(7) : m_EditLayerAlbedo;
				for (size_t ai = 0; ai < albOptions.size(); ++ai) {
					std::string optNorm = (albOptions[ai].rfind("engine/", 0) == 0) ? albOptions[ai].substr(7) : albOptions[ai];
					if (optNorm == normAlb) {
						curAlbIdx = static_cast<int>(ai);
						break;
					}
				}
				if (curAlbIdx == 0 && m_EditLayerAlbedo != "(none)")
				{
					albOptions.push_back(m_EditLayerAlbedo);
					curAlbIdx = static_cast<int>(albOptions.size() - 1);
				}
			}

			if (Wui::SearchableCombo(ctx, Wui::HashId("terrain.layer.albedo_combo"), albComboRect, "", albOptions, curAlbIdx, theme))
			{
				const std::string picked = (curAlbIdx <= 0) ? "" : albOptions[curAlbIdx];
				layer.AlbedoTexture.Path = picked.empty() ? PathId() : StringPool::Get().InternPath(picked);
				m_EditLayerAlbedo = picked;
				if (picked.find("_albedo") != std::string::npos)
				{
					std::string pairedNorm = picked;
					size_t pPos = pairedNorm.find("_albedo");
					pairedNorm.replace(pPos, 7, "_normal");
					if (std::find(texPaths.begin(), texPaths.end(), pairedNorm) != texPaths.end())
					{
						layer.NormalTexture.Path = StringPool::Get().InternPath(pairedNorm);
						m_EditLayerNormal = pairedNorm;
					}
				}
				m_StatusFeedback = "Albedo:" + picked;
				host.MarkDocumentDirty();
			}
			currentY += 26.0f;

			Wui::Label(ctx, { startX, currentY + 3.0f }, "Normal:", theme.TextMuted, theme.FontSizeSmall);
			const Wui::WuiRect normThumbRect { startX + 55.0f, currentY, thumbSize, thumbSize };
			const Wui::WuiRect normComboRect { startX + 55.0f + thumbSize + thumbPad, currentY, contentWidth - 55.0f - thumbSize - thumbPad, 22.0f };

			if (!m_EditLayerNormal.empty() && m_EditLayerNormal != "(none)")
			{
				Editor::AssetThumbnailRenderer::DrawThumbnail(ctx, normThumbRect, m_EditLayerNormal, AssetCategory::Texture, theme);
				Wui::HighlightOutline(ctx, normThumbRect, theme.BorderStrong, 3.0f, 1.0f);
			}
			else
			{
				Wui::PanelBackground(ctx, normThumbRect, theme.ContentBg, 3.0f);
				Wui::HighlightOutline(ctx, normThumbRect, theme.Border, 3.0f, 1.0f);
				Wui::Label(ctx, { normThumbRect.X + thumbSize * 0.5f - 4.0f, normThumbRect.Y + (thumbSize - 14.0f) * 0.5f }, "+", theme.TextDisabled, 12.0f);
			}
			Wui::Tooltip(ctx, normThumbRect, m_EditLayerNormal.empty() || m_EditLayerNormal == "(none)" ? "Normal" : (m_EditLayerNormal + " "));
			if (ctx.IsClicked(normThumbRect))
			{
				host.OpenAssetPicker("Normal", AssetCategory::Texture, [this, &layer, &host](const std::string& picked) {
					layer.NormalTexture.Path = picked.empty() ? PathId() : StringPool::Get().InternPath(picked);
					m_EditLayerNormal = picked;
					m_StatusFeedback = "Normal:" + picked;
				host.MarkDocumentDirty();
				});
			}

			std::vector<std::string> normOptions;
			normOptions.push_back("(none)");
			for (const auto& tp : texPaths)
				normOptions.push_back(tp);

			int curNormIdx = 0;
			if (!m_EditLayerNormal.empty())
			{
				std::string normNorm = (m_EditLayerNormal.rfind("engine/", 0) == 0) ? m_EditLayerNormal.substr(7) : m_EditLayerNormal;
				for (size_t ni = 0; ni < normOptions.size(); ++ni) {
					std::string optNorm = (normOptions[ni].rfind("engine/", 0) == 0) ? normOptions[ni].substr(7) : normOptions[ni];
					if (optNorm == normNorm) {
						curNormIdx = static_cast<int>(ni);
						break;
					}
				}
				if (curNormIdx == 0 && m_EditLayerNormal != "(none)")
				{
					normOptions.push_back(m_EditLayerNormal);
					curNormIdx = static_cast<int>(normOptions.size() - 1);
				}
			}

			if (Wui::SearchableCombo(ctx, Wui::HashId("terrain.layer.normal_combo"), normComboRect, "", normOptions, curNormIdx, theme))
			{
				const std::string picked = (curNormIdx <= 0) ? "" : normOptions[curNormIdx];
				layer.NormalTexture.Path = picked.empty() ? PathId() : StringPool::Get().InternPath(picked);
				m_EditLayerNormal = picked;
				m_StatusFeedback = "Normal:" + picked;
				host.MarkDocumentDirty();
			}
			currentY += 26.0f;

			const float halfW = (contentWidth - 65.0f - theme.PadSmall) * 0.5f;
			Wui::Label(ctx, { startX, currentY + 4.0f }, "Roughness / Tiling:", theme.TextMuted, theme.FontSizeSmall);
			if (Wui::DragFloat(ctx, Wui::HashId("terrain.layer.roughness"), { startX + 65.0f, currentY, halfW, 22.0f }, layer.Roughness, 0.05f, 0.0f, 1.0f, theme))
			{
				host.MarkDocumentDirty();
			}
			if (Wui::DragFloat(ctx, Wui::HashId("terrain.layer.tiling_x"), { startX + 65.0f + halfW + theme.PadSmall, currentY, halfW, 22.0f }, layer.Tiling.x, 0.5f, 0.5f, 100.0f, theme))
			{
				layer.Tiling.y = layer.Tiling.x;
				host.MarkDocumentDirty();
			}
			currentY += 28.0f;

			const float actBtnW = (contentWidth - 65.0f - theme.PadSmall) * 0.5f;
			if (Wui::Button(ctx, Wui::HashId("terrain.layer.fill_all"), { startX + 65.0f, currentY, actBtnW, 22.0f }, "Fill the Entire Map with This Layer", theme))
			{
				if (m_Terrain)
				{
					const uint32_t tw = m_Terrain->GetWidth();
					const uint32_t th = m_Terrain->GetHeight();
					glm::vec4 wVec(0.0f);
					const uint32_t ch = m_ActivePaintLayer % 4;
					if (ch == 0) wVec.x = 1.0f;
					else if (ch == 1) wVec.y = 1.0f;
					else if (ch == 2) wVec.z = 1.0f;
					else if (ch == 3) wVec.w = 1.0f;
					for (uint32_t z = 0; z < th; ++z)
					{
						for (uint32_t x = 0; x < tw; ++x)
						{
							m_Terrain->SetSplatWeights(x, z, wVec);
						}
					}
					m_StatusFeedback = "Filled the current layer [" + layer.Name + "] across the entire map.";
					host.MarkDocumentDirty();
				}
			}
			Wui::Tooltip(ctx, { startX + 65.0f, currentY, actBtnW, 22.0f }, "Set the selected material layer to 100% across the whole terrain");

			if (Wui::Button(ctx, Wui::HashId("terrain.layer.reset_def"), { startX + 65.0f + actBtnW + theme.PadSmall, currentY, actBtnW, 22.0f }, "Reset Defaults", theme))
			{
				layer.Roughness = (m_ActivePaintLayer == 2 ? 0.65f : 0.85f);
				layer.Tiling = (m_ActivePaintLayer == 2 ? glm::vec2(10.0f) : glm::vec2(16.0f));
				m_StatusFeedback = "Restored the layer default tiling and roughness.";
				host.MarkDocumentDirty();
			}
			currentY += 28.0f;
		}

		Wui::Label(ctx, { startX, currentY + 3.0f }, "Radius (m):", theme.Text, theme.FontSizeSmall);
		Wui::DragFloat(ctx, Wui::HashId("terrain.paint.radius"), { startX + 70.0f, currentY, contentWidth - 70.0f, 22.0f }, m_BrushRadius, 0.5f, 0.5f, 150.0f, theme);
		currentY += 28.0f;

		Wui::Label(ctx, { startX, currentY + 3.0f }, "Strength (%):", theme.Text, theme.FontSizeSmall);
		Wui::DragFloat(ctx, Wui::HashId("terrain.paint.strength"), { startX + 70.0f, currentY, contentWidth - 70.0f, 22.0f }, m_BrushStrength, 0.01f, 0.01f, 1.0f, theme);
		currentY += 28.0f;

		Wui::Label(ctx, { startX, currentY + 3.0f }, "Falloff (%):", theme.Text, theme.FontSizeSmall);
		Wui::DragFloat(ctx, Wui::HashId("terrain.paint.falloff_factor"), { startX + 70.0f, currentY, contentWidth - 70.0f, 22.0f }, m_BrushFalloffFactor, 0.02f, 0.0f, 1.0f, theme);
		currentY += 32.0f;

		Wui::Label(ctx, { startX, currentY }, "Shift", theme.TextMuted, theme.FontSizeSmall);
		currentY += 20.0f;
	}

	void TerrainPanel::RenderSettingsTab(Wui::WuiContext& ctx, float startX, float& currentY, float contentWidth, const Wui::WuiTheme& theme, PanelHost& host)
	{
		const float rowH = theme.RowHeight;
		const float halfW = (contentWidth - theme.PadSmall) * 0.5f;

		Wui::Label(ctx, { startX, currentY + 4.0f }, "(Landscape Management)", theme.Accent, theme.FontSizeBody);
		currentY += rowH;

		if (m_Terrain)
		{
			char statsBuf[256] = {};
			const uint32_t w = m_Terrain->GetWidth();
			const uint32_t h = m_Terrain->GetHeight();
			const float ww = m_Terrain->GetWorldWidth();
			const float wh = m_Terrain->GetWorldHeight();
			const uint32_t cx = m_Terrain->GetChunkCountX(64);
			const uint32_t cz = m_Terrain->GetChunkCountZ(64);
			std::snprintf(statsBuf, sizeof(statsBuf), ": %u x %u (%.0fm x %.0fm) |",
				w, h, ww, wh, cx, cz, cx * cz);
			Wui::Label(ctx, { startX, currentY }, statsBuf, theme.Text, theme.FontSizeSmall);
			currentY += 24.0f;
		}

		if (m_BoundEntity.IsValid() && m_BoundEntity.HasComponent<TerrainComponent>())
		{
			auto& comp = m_BoundEntity.GetComponent<TerrainComponent>();
			Wui::Label(ctx, { startX, currentY + 3.0f }, "CDLOD distance ratio:", theme.Text, theme.FontSizeSmall);
			if (Wui::DragFloat(ctx, Wui::HashId("terrain.settings.lod_ratio"), { startX + 130.0f, currentY, contentWidth - 130.0f, 22.0f }, comp.LodDistanceRatio, 0.1f, 0.5f, 10.0f, theme))
			{
				host.MarkDocumentDirty();
			}
			currentY += 28.0f;

			Wui::Label(ctx, { startX, currentY + 3.0f }, "(Scale):", theme.Text, theme.FontSizeSmall);
			if (Wui::DragFloat(ctx, Wui::HashId("terrain.settings.hscale"), { startX + 130.0f, currentY, contentWidth - 130.0f, 22.0f }, comp.HeightScale, 0.5f, 0.1f, 500.0f, theme))
			{
				if (m_Terrain) m_Terrain->SetHeightScale(comp.HeightScale);
				host.MarkDocumentDirty();
			}
			currentY += 32.0f;
		}

		if (Wui::Button(ctx, Wui::HashId("terrain.gen.mountains"), { startX, currentY, halfW, 28.0f }, "✦ Generate Mountains", theme))
		{
			if (m_Terrain)
			{
				const uint32_t w = m_Terrain->GetWidth();
				const uint32_t h = m_Terrain->GetHeight();
				for (uint32_t z = 0; z < h; ++z)
				{
					for (uint32_t x = 0; x < w; ++x)
					{
						const float fx = static_cast<float>(x) * 0.04f;
						const float fz = static_cast<float>(z) * 0.04f;
						const float elevation = std::sin(fx) * 12.0f + std::cos(fz) * 10.0f + std::sin(fx * 2.3f + fz * 1.7f) * 5.0f;
						m_Terrain->SetHeight(x, z, std::max(0.0f, elevation));
					}
				}
				m_Terrain->MarkDirty(0.0f, 0.0f, m_Terrain->GetWorldWidth(), m_Terrain->GetWorldHeight());
				m_StatusFeedback = "Generated procedural mountain terrain.";
			}
		}

		if (Wui::Button(ctx, Wui::HashId("terrain.reset.flat"), { startX + halfW + theme.PadSmall, currentY, halfW, 28.0f }, "↺ Reset to Flat", theme))
		{
			if (m_Terrain)
			{
				const uint32_t w = m_Terrain->GetWidth();
				const uint32_t h = m_Terrain->GetHeight();
				for (uint32_t z = 0; z < h; ++z)
				{
					for (uint32_t x = 0; x < w; ++x)
					{
						m_Terrain->SetHeight(x, z, 0.0f);
					}
				}
				m_Terrain->MarkDirty(0.0f, 0.0f, m_Terrain->GetWorldWidth(), m_Terrain->GetWorldHeight());
				m_StatusFeedback = "Reset to flat terrain.";
			}
		}
		currentY += 34.0f;

		if (Wui::Button(ctx, Wui::HashId("terrain.save.asset"), { startX, currentY, contentWidth, 28.0f }, "default.wterrain", theme))
		{
			{
				std::error_code ec;
				std::filesystem::create_directories(World::Paths::AssetRoot() / "terrains", ec);
				SaveTerrain((World::Paths::AssetRoot() / "terrains/default.wterrain").generic_string());
			}
		}
		currentY += 34.0f;
	}
}
