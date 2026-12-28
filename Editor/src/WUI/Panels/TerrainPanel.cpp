#include "World/Environment/PCGBiome.h"
#include "WUI/Common/PanelTargets.h"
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
	namespace
	{
		class TerrainModifyCommand final : public IEditorCommand
		{
		public:
			TerrainModifyCommand(std::shared_ptr<TerrainData> terrain,
				std::vector<float> beforeHeights,
				std::vector<uint32_t> beforeSplat,
				std::vector<uint8_t> beforeHoles,
				std::vector<float> afterHeights,
				std::vector<uint32_t> afterSplat,
				std::vector<uint8_t> afterHoles,
				std::string_view name = "Terrain Edit")
				: m_Terrain(std::move(terrain)),
				  m_BeforeHeights(std::move(beforeHeights)),
				  m_BeforeSplat(std::move(beforeSplat)),
				  m_BeforeHoles(std::move(beforeHoles)),
				  m_AfterHeights(std::move(afterHeights)),
				  m_AfterSplat(std::move(afterSplat)),
				  m_AfterHoles(std::move(afterHoles)),
				  m_Name(name)
			{}

			void Execute() override
			{
				if (m_Terrain)
					Apply(m_AfterHeights, m_AfterSplat, m_AfterHoles);
			}

			void Undo() override
			{
				if (m_Terrain)
					Apply(m_BeforeHeights, m_BeforeSplat, m_BeforeHoles);
			}

			std::string_view GetName() const override { return m_Name; }
			size_t GetMemorySize() const override
			{
				return sizeof(*this) + (m_BeforeHeights.size() + m_AfterHeights.size()) * sizeof(float)
					+ (m_BeforeSplat.size() + m_AfterSplat.size()) * sizeof(uint32_t)
					+ (m_BeforeHoles.size() + m_AfterHoles.size()) * sizeof(uint8_t);
			}

		private:
			void Apply(const std::vector<float>& h, const std::vector<uint32_t>& s, const std::vector<uint8_t>& holes)
			{
				const uint32_t w = m_Terrain->GetWidth();
				const uint32_t height = m_Terrain->GetHeight();
				if (h.size() == m_Terrain->GetHeightBuffer().size())
				{
					for (uint32_t z = 0; z < height; ++z)
						for (uint32_t x = 0; x < w; ++x)
							m_Terrain->SetHeight(x, z, h[z * w + x] * m_Terrain->GetHeightScale());
				}
				if (s.size() == m_Terrain->GetSplatmapBuffer().size())
				{
					for (uint32_t z = 0; z < height; ++z)
						for (uint32_t x = 0; x < w; ++x)
						{
							uint32_t packed = s[z * w + x];
							glm::vec4 weights(
								(packed & 0xFF) / 255.0f,
								((packed >> 8) & 0xFF) / 255.0f,
								((packed >> 16) & 0xFF) / 255.0f,
								((packed >> 24) & 0xFF) / 255.0f
							);
							m_Terrain->SetSplatWeights(x, z, weights);
						}
				}
				if (holes.size() == m_Terrain->GetHoleBuffer().size())
				{
					for (uint32_t z = 0; z < height; ++z)
						for (uint32_t x = 0; x < w; ++x)
							m_Terrain->SetHole(x, z, holes[z * w + x] != 0);
				}
				m_Terrain->MarkDirty(0.0f, 0.0f, m_Terrain->GetWorldWidth(), m_Terrain->GetWorldHeight());
			}

			std::shared_ptr<TerrainData> m_Terrain;
			std::vector<float> m_BeforeHeights;
			std::vector<uint32_t> m_BeforeSplat;
			std::vector<uint8_t> m_BeforeHoles;
			std::vector<float> m_AfterHeights;
			std::vector<uint32_t> m_AfterSplat;
			std::vector<uint8_t> m_AfterHoles;
			std::string m_Name;
		};

		std::string TPTr(const char* key, const char* fallback)
		{
			return Wui::Tr(std::string("panel.terrain.") + key, fallback);
		}

		std::string TPFmt(const char* key, const char* fallback,
			std::initializer_list<std::pair<std::string_view, std::string_view>> args = {})
		{
			return Wui::TrFormat(std::string("panel.terrain.") + key, fallback,
				std::vector<std::pair<std::string_view, std::string_view>>(args));
		}
	}

	TerrainPanel::TerrainPanel()
	{
		CreateDefaultTerrain(256, 256, 1.0f);
	}

	void TerrainPanel::CreateDefaultTerrain(uint32_t width, uint32_t height, float cellSize)
	{
		m_Terrain = std::make_shared<TerrainData>(width, height, cellSize, 1.0f);
		if (m_Terrain)
		{
			m_Terrain->GetLayer(0).Name = TPTr("paint.preset_grass", "草地");
			m_Terrain->GetLayer(0).AlbedoTexture = AssetRef { StringPool::Get().InternPath("engine/textures/terrain/grass_albedo.png"), AssetId{} };
			m_Terrain->GetLayer(0).NormalTexture = AssetRef { StringPool::Get().InternPath("engine/textures/terrain/grass_normal.png"), AssetId{} };
			m_Terrain->GetLayer(0).Roughness = 0.8f;
			m_Terrain->GetLayer(0).Tiling = glm::vec2(10.0f, 10.0f);

			m_Terrain->GetLayer(1).Name = TPTr("paint.preset_dirt", "泥土");
			m_Terrain->GetLayer(1).AlbedoTexture = AssetRef { StringPool::Get().InternPath("engine/textures/terrain/dirt_albedo.png"), AssetId{} };
			m_Terrain->GetLayer(1).NormalTexture = AssetRef { StringPool::Get().InternPath("engine/textures/terrain/dirt_normal.png"), AssetId{} };
			m_Terrain->GetLayer(1).Roughness = 0.9f;
			m_Terrain->GetLayer(1).Tiling = glm::vec2(10.0f, 10.0f);

			m_Terrain->GetLayer(2).Name = TPTr("paint.preset_rock", "岩石");
			m_Terrain->GetLayer(2).AlbedoTexture = AssetRef { StringPool::Get().InternPath("engine/textures/terrain/rock_albedo.png"), AssetId{} };
			m_Terrain->GetLayer(2).NormalTexture = AssetRef { StringPool::Get().InternPath("engine/textures/terrain/rock_normal.png"), AssetId{} };
			m_Terrain->GetLayer(2).Roughness = 0.6f;
			m_Terrain->GetLayer(2).Tiling = glm::vec2(5.0f, 5.0f);

			m_Terrain->GetLayer(3).Name = TPTr("paint.preset_sand", "河砂");
			m_Terrain->GetLayer(3).AlbedoTexture = AssetRef { StringPool::Get().InternPath("engine/textures/terrain/sand_albedo.png"), AssetId{} };
			m_Terrain->GetLayer(3).NormalTexture = AssetRef { StringPool::Get().InternPath("engine/textures/terrain/sand_normal.png"), AssetId{} };
			m_Terrain->GetLayer(3).Roughness = 0.9f;
			m_Terrain->GetLayer(3).Tiling = glm::vec2(10.0f, 10.0f);
		}
		m_Dirty = false;
		m_StatusFeedback = Wui::TrFormat("panel.terrain.initialized",
			"已初始化 {width}x{height} 地貌基底。",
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
			m_StatusFeedback = TPFmt("status.loaded", "已加载地形资产: {path}", { { "path", path } });
			return true;
		}
		m_StatusFeedback = TPFmt("status.load_failed", "加载地形资产失败: {path}", { { "path", path } });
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
			m_StatusFeedback = TPFmt("status.saved", "地形资产已保存: {path}", { { "path", path } });
			return true;
		}
		m_StatusFeedback = TPFmt("status.save_failed", "保存地形资产失败: {path}", { { "path", path } });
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
		m_PanelTitle = TPTr("title", "地形与地貌");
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
				const std::string shownStatus = Wui::EllipsizeMiddleToWidth(ctx, m_StatusFeedback, contentW, theme.FontSizeSmall);
				Wui::Label(ctx, { startX, statusY }, shownStatus.c_str(), theme.TextMuted, theme.FontSizeSmall);
			}
			return;
		}

		std::string entityTag = "Landscape";
		if (m_BoundEntity.HasComponent<TagComponent>())
			entityTag = StringPool::Get().NameOf(m_BoundEntity.GetComponent<TagComponent>().Tag);
		std::string tagBuf = TPFmt("status.entity_info", "当前地形: [{name}] | 尺寸: {w}x{h} ({ww}m x {wh}m)",
			{ { "name", entityTag },
			  { "w", std::to_string(m_Terrain->GetWidth()) },
			  { "h", std::to_string(m_Terrain->GetHeight()) },
			  { "ww", std::to_string(static_cast<int>(m_Terrain->GetWorldWidth())) },
			  { "wh", std::to_string(static_cast<int>(m_Terrain->GetWorldHeight())) } });
		const std::string shownTag = Wui::EllipsizeMiddleToWidth(ctx, tagBuf, contentW, theme.FontSizeSmall);
		Wui::Label(ctx, { startX, curY }, shownTag.c_str(), theme.TextMuted, theme.FontSizeSmall);
		curY += 22.0f;

		if (host.IsReadOnlyMode())
		{
			Wui::Label(ctx, { startX, curY + 2.0f },
				TPTr("status.play_mode_locked", "运行模式下地形编辑已锁定"),
				theme.Warning, theme.FontSizeBody);
			return;
		}

		const std::vector<std::string> tabs = {
			TPTr("tab.sculpt", "地貌雕刻"),
			TPTr("tab.paint", "材质绘制"),
			TPTr("tab.manage", "全局管理")
		};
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
			const std::string shownStatus = Wui::EllipsizeMiddleToWidth(ctx, m_StatusFeedback, contentW, theme.FontSizeSmall);
			Wui::Label(ctx, { startX, statusY }, shownStatus.c_str(), theme.TextMuted, theme.FontSizeSmall);
		}
	}
	void TerrainPanel::RenderBrushSettings(Wui::WuiContext& ctx, float startX, float& currentY, float contentWidth, const Wui::WuiTheme& theme, const char* idPrefix)
	{
		const float labelW = std::clamp(contentWidth * 0.40f, 110.0f, 150.0f);
		const float fieldW = contentWidth - labelW;

		Wui::LabelWithTerm(ctx, { startX, currentY + 3.0f }, TPTr("brush.radius", "笔刷半径 (m):"), "", theme.Text, theme.FontSizeSmall, theme, labelW - 4.0f);
		Wui::DragFloat(ctx, Wui::HashId((std::string(idPrefix) + ".radius").c_str()), { startX + labelW, currentY, fieldW, 22.0f }, m_BrushRadius, 0.5f, 0.5f, 200.0f, theme);
		currentY += 28.0f;

		Wui::LabelWithTerm(ctx, { startX, currentY + 3.0f }, TPTr("brush.strength", "笔刷强度 (%):"), "", theme.Text, theme.FontSizeSmall, theme, labelW - 4.0f);
		Wui::DragFloat(ctx, Wui::HashId((std::string(idPrefix) + ".strength").c_str()), { startX + labelW, currentY, fieldW, 22.0f }, m_BrushStrength, 0.01f, 0.01f, 1.0f, theme);
		currentY += 28.0f;

		const std::vector<std::string> falloffOptions = {
			TPTr("falloff.linear", "线性衰减"),
			TPTr("falloff.smooth", "平滑过渡"),
			TPTr("falloff.sharp", "尖锐峰顶"),
			TPTr("falloff.constant", "恒定印章")
		};
		int curFalloffIdx = static_cast<int>(m_Falloff);
		Wui::LabelWithTerm(ctx, { startX, currentY + 3.0f }, TPTr("brush.falloff", "衰减模式:"), "", theme.Text, theme.FontSizeSmall, theme, labelW - 4.0f);
		if (Wui::Combo(ctx, Wui::HashId((std::string(idPrefix) + ".falloff").c_str()), { startX + labelW, currentY, fieldW, 22.0f }, "", falloffOptions, curFalloffIdx, theme))
		{
			SetBrushFalloff(static_cast<TerrainBrushFalloff>(std::clamp(curFalloffIdx, 0, 3)));
		}
		currentY += 32.0f;
	}

	void TerrainPanel::RenderWizard(Wui::WuiContext& ctx, float startX, float& currentY, float contentWidth, const Wui::WuiTheme& theme, PanelHost& host)
	{
		const float pad = theme.PadSmall;

		Wui::Label(ctx, { startX, currentY + 2.0f }, TPTr("wizard.title", "创建 3D 地形地貌"), theme.Accent, theme.FontSizeBody);
		currentY += 26.0f;

		Wui::Label(ctx, { startX, currentY }, TPTr("wizard.desc", "当前场景中暂无地形实体。请选择适宜的关卡尺寸并创建："), theme.TextMuted, theme.FontSizeSmall);
		currentY += 22.0f;

		const struct PresetSpec { int64_t res; std::string label; } presets[3] = {
			{ 127, TPTr("wizard.preset_127", "127x127 小型") },
			{ 255, TPTr("wizard.preset_255", "255x255 标准") },
			{ 511, TPTr("wizard.preset_511", "511x511 大型") }
		};
		const float presetW = (contentWidth - 2.0f * pad) / 3.0f;
		const float presetH = 28.0f;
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
		currentY += presetH + 12.0f;

		const float labelW = std::clamp(contentWidth * 0.40f, 110.0f, 150.0f);
		const float dragW = contentWidth - labelW;
		Wui::LabelWithTerm(ctx, { startX, currentY + 3.0f }, TPTr("wizard.cell_size", "网格间距 (m):"), "", theme.Text, theme.FontSizeSmall, theme, labelW - 4.0f);
		Wui::DragFloat(ctx, Wui::HashId("terrain.wizard.cell_size"), { startX + labelW, currentY, dragW, 22.0f }, m_WizardCellSize, 0.1f, 0.25f, 10.0f, theme);
		currentY += 28.0f;

		Wui::LabelWithTerm(ctx, { startX, currentY + 3.0f }, TPTr("wizard.height_scale", "高度缩放:"), "", theme.Text, theme.FontSizeSmall, theme, labelW - 4.0f);
		Wui::DragFloat(ctx, Wui::HashId("terrain.wizard.height_scale"), { startX + labelW, currentY, dragW, 22.0f }, m_WizardHeightScale, 1.0f, 1.0f, 500.0f, theme);
		currentY += 32.0f;

		const Wui::WuiRect createBtnRect { startX, currentY, contentWidth, 32.0f };
		auto createTheme = theme;
		createTheme.ButtonBg = theme.ActiveBg;
		createTheme.Border = theme.Accent;
		if (Wui::Button(ctx, Wui::HashId("terrain.wizard.create"), createBtnRect, TPTr("wizard.create_btn", "创建 3D 地形实体"), createTheme))
		{
			Ref<Scene> scene = host.GetActiveScene();
			if (scene)
			{
				Entity created;
				const uint32_t res = static_cast<uint32_t>(m_WizardResolution);
				const float cell = m_WizardCellSize;
				const float hScale = m_WizardHeightScale;
				if (scene->DeferStructuralChange([&created, cell, hScale](Scene& s)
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
					if (m_Terrain)
					{
						m_Terrain->SetHeightScale(hScale);
					}
					{
						std::error_code ec;
						std::filesystem::create_directories(World::Paths::AssetRoot() / "terrains", ec);
						SaveTerrain((World::Paths::AssetRoot() / "terrains/default.wterrain").generic_string());
					}
					m_StatusFeedback = TPTr("status.created_entity", "已在场景中成功创建 3D 地形实体。");
				}
			}
		}
		currentY += 38.0f;
	}

	void TerrainPanel::RenderSculptTab(Wui::WuiContext& ctx, float startX, float& currentY, float contentWidth, const Wui::WuiTheme& theme, PanelHost& host)
	{
		const float rowH = theme.RowHeight;

		Wui::Label(ctx, { startX, currentY + 4.0f }, TPTr("sculpt.title", "地貌雕刻工具"), theme.Accent, theme.FontSizeBody);
		currentY += rowH;

		const struct ModeCard { TerrainSculptMode mode; std::string label; std::string tip; } sculptModes[6] = {
			{ TerrainSculptMode::Raise,   TPTr("sculpt.mode_raise", "抬升高度"), TPTr("sculpt.tip_raise", "抬升局部地形高度，按住 Shift 反向压低") },
			{ TerrainSculptMode::Lower,   TPTr("sculpt.mode_lower", "压低凹陷"), TPTr("sculpt.tip_lower", "压低局部地形挖掘沟壑或盆地，按住 Shift 反向抬升") },
			{ TerrainSculptMode::Smooth,  TPTr("sculpt.mode_smooth", "平滑过渡"), TPTr("sculpt.tip_smooth", "平滑陡坡台阶与尖锐棱角，使起伏过渡自然") },
			{ TerrainSculptMode::Flatten, TPTr("sculpt.mode_flatten", "压平台地"), TPTr("sculpt.tip_flatten", "以目标基底高度为参考压平周边地形") },
			{ TerrainSculptMode::Erode,   TPTr("sculpt.mode_erode", "雨蚀风化"), TPTr("sculpt.tip_erode", "模拟水流侵蚀与自然冲刷沟壑风化效果") },
			{ TerrainSculptMode::Hole,    TPTr("sculpt.mode_hole", "洞穴开孔"), TPTr("sculpt.tip_hole", "在点击处剔除地形网格创建洞穴入口，按住 Shift 填补") }
		};
		const float colW = (contentWidth - theme.PadSmall) * 0.5f;
		const float cardH = 26.0f;
		for (int i = 0; i < 6; ++i)
		{
			const int row = i / 2;
			const int col = i % 2;
			const Wui::WuiRect btnRect {
				startX + static_cast<float>(col) * (colW + theme.PadSmall),
				currentY + static_cast<float>(row) * (cardH + theme.PadSmall),
				colW,
				cardH
			};
			auto modeTheme = theme;
			if (m_SculptMode == sculptModes[i].mode)
			{
				modeTheme.ButtonBg = theme.ActiveBg;
				modeTheme.Border = theme.Accent;
			}
			if (Wui::Button(ctx, Wui::HashId(("terrain.sculpt.mode." + std::to_string(i)).c_str()), btnRect, sculptModes[i].label, modeTheme))
			{
				SetSculptMode(sculptModes[i].mode);
			}
			Wui::Tooltip(ctx, btnRect, sculptModes[i].tip);
		}
		currentY += 3.0f * (cardH + theme.PadSmall) + 10.0f;

		RenderBrushSettings(ctx, startX, currentY, contentWidth, theme, "terrain.sculpt");

		if (m_SculptMode == TerrainSculptMode::Flatten)
		{
			const float btnW = 90.0f;
			const float labelW = std::clamp(contentWidth * 0.40f, 110.0f, 150.0f);
			const float dragW = contentWidth - labelW - btnW - theme.PadSmall;
			Wui::LabelWithTerm(ctx, { startX, currentY + 3.0f }, TPTr("sculpt.target_height", "目标高度 (m):"), "", theme.Text, theme.FontSizeSmall, theme, labelW - 4.0f);
			Wui::DragFloat(ctx, Wui::HashId("terrain.sculpt.target_h"), { startX + labelW, currentY, dragW, 22.0f }, m_TargetHeight, 0.5f, -100.0f, 1000.0f, theme);
			if (Wui::Button(ctx, Wui::HashId("terrain.sculpt.pick_center_h"), { startX + labelW + dragW + theme.PadSmall, currentY, btnW, 22.0f }, TPTr("sculpt.pick_center_height", "取中心高度"), theme))
			{
				if (m_Terrain)
				{
					const uint32_t cx = m_Terrain->GetWidth() / 2;
					const uint32_t cz = m_Terrain->GetHeight() / 2;
					m_TargetHeight = m_Terrain->GetHeight(cx, cz);
					m_StatusFeedback = TPFmt("status.target_height_picked", "已采集中心点高度: {height}m", { { "height", std::to_string(static_cast<int>(m_TargetHeight)) } });
				}
			}
			currentY += 28.0f;
		}
		else if (m_SculptMode == TerrainSculptMode::Hole)
		{
			if (Wui::Button(ctx, Wui::HashId("terrain.sculpt.fill_holes"), { startX, currentY, contentWidth, 24.0f }, TPTr("sculpt.fill_all_holes", "填补全图所有孔洞"), theme))
			{
				if (m_Terrain)
				{
					auto beforeHeights = m_Terrain->GetHeightBuffer();
					auto beforeSplat = m_Terrain->GetSplatmapBuffer();
					auto beforeHoles = m_Terrain->GetHoleBuffer();

					const uint32_t w = m_Terrain->GetWidth();
					const uint32_t h = m_Terrain->GetHeight();
					for (uint32_t z = 0; z < h; ++z)
					{
						for (uint32_t x = 0; x < w; ++x)
						{
							m_Terrain->SetHole(x, z, false);
						}
					}

					auto afterHeights = m_Terrain->GetHeightBuffer();
					auto afterSplat = m_Terrain->GetSplatmapBuffer();
					auto afterHoles = m_Terrain->GetHoleBuffer();

					m_Terrain->MarkDirty(0.0f, 0.0f, m_Terrain->GetWorldWidth(), m_Terrain->GetWorldHeight());
					host.PushCommand(std::make_unique<TerrainModifyCommand>(
						m_Terrain,
						std::move(beforeHeights),
						std::move(beforeSplat),
						std::move(beforeHoles),
						std::move(afterHeights),
						std::move(afterSplat),
						std::move(afterHoles),
						"Fill All Terrain Holes"
					));
					host.MarkDocumentDirty();
					m_StatusFeedback = TPTr("status.holes_filled", "已填补全图所有开孔区域。");
				}
			}
			currentY += 28.0f;
		}

		Wui::Label(ctx, { startX, currentY }, TPTr("sculpt.hotkey_hint", "快捷键: [ / ] 调整笔刷半径，Shift + [ / ] 调整笔刷强度"), theme.TextMuted, theme.FontSizeSmall);
		currentY += 20.0f;
	}
	void TerrainPanel::RenderPaintTab(Wui::WuiContext& ctx, float startX, float& currentY, float contentWidth, const Wui::WuiTheme& theme, PanelHost& host)
	{
		const float rowH = theme.RowHeight;

		Wui::Label(ctx, { startX, currentY + 4.0f }, TPTr("paint.title", "地表材质多层权重绘制"), theme.Accent, theme.FontSizeBody);
		currentY += rowH;

		if (m_Terrain && m_Terrain->GetLayerCount() == 0)
		{
			for (uint32_t idx = 0; idx < 4; ++idx)
			{
				TerrainLayer newLayer;
				static const char* kDefaultNames[4] = { "草地", "泥土", "岩石", "河砂" };
				static const char* kDefaultAlbedo[4] = {
					"engine/textures/terrain/grass_albedo.png",
					"engine/textures/terrain/dirt_albedo.png",
					"engine/textures/terrain/rock_albedo.png",
					"engine/textures/terrain/sand_albedo.png"
				};
				static const char* kDefaultNormal[4] = {
					"engine/textures/terrain/grass_normal.png",
					"engine/textures/terrain/dirt_normal.png",
					"engine/textures/terrain/rock_normal.png",
					"engine/textures/terrain/sand_normal.png"
				};
				newLayer.Name = kDefaultNames[idx % 4];
				newLayer.AlbedoTexture = AssetRef { StringPool::Get().InternPath(kDefaultAlbedo[idx % 4]), AssetId{} };
				newLayer.NormalTexture = AssetRef { StringPool::Get().InternPath(kDefaultNormal[idx % 4]), AssetId{} };
				newLayer.Roughness = (idx == 2 ? 0.6f : 0.85f);
				newLayer.Tiling = (idx == 2 ? glm::vec2(5.0f, 5.0f) : glm::vec2(10.0f, 10.0f));
				m_Terrain->AddLayer(newLayer);
			}
		}

		// 1. 动态增加与移除材质层入口
		const float halfBtnW = (contentWidth - theme.PadSmall) * 0.5f;
		const float btnH = 24.0f;
		if (Wui::Button(ctx, Wui::HashId("terrain.layer.add"), { startX, currentY, halfBtnW, btnH },
			TPTr("paint.btn_add_layer", "+ 添加材质层"), theme))
		{
			if (m_Terrain)
			{
				TerrainLayer newLayer;
				const uint32_t newIdx = m_Terrain->GetLayerCount();
				newLayer.Name = TPTr("paint.name", "图层") + std::to_string(newIdx + 1);
				newLayer.Roughness = 0.85f;
				newLayer.Tiling = glm::vec2(10.0f, 10.0f);
				static const char* kDefaultAlbedo[4] = {
					"engine/textures/terrain/grass_albedo.png",
					"engine/textures/terrain/dirt_albedo.png",
					"engine/textures/terrain/rock_albedo.png",
					"engine/textures/terrain/sand_albedo.png"
				};
				static const char* kDefaultNormal[4] = {
					"engine/textures/terrain/grass_normal.png",
					"engine/textures/terrain/dirt_normal.png",
					"engine/textures/terrain/rock_normal.png",
					"engine/textures/terrain/sand_normal.png"
				};
				newLayer.AlbedoTexture = AssetRef { StringPool::Get().InternPath(kDefaultAlbedo[newIdx % 4]), AssetId{} };
				newLayer.NormalTexture = AssetRef { StringPool::Get().InternPath(kDefaultNormal[newIdx % 4]), AssetId{} };
				m_Terrain->AddLayer(newLayer);
				SetActivePaintLayer(newIdx);
				m_CachedPaintLayer = -1;
				m_StatusFeedback = TPFmt("status.layer_added", "已添加地表材质层: {name}", { { "name", newLayer.Name } });
				host.MarkDocumentDirty();
			}
		}
		Wui::Tooltip(ctx, { startX, currentY, halfBtnW, btnH },
			TPTr("paint.tip_add_layer", "在地形材质列表中添加一个新的自定义材质图层").c_str());

		auto remTheme = theme;
		const bool canRemove = m_Terrain && m_Terrain->GetLayerCount() > 1;
		if (!canRemove)
			remTheme.Text = theme.TextDisabled;
		if (Wui::Button(ctx, Wui::HashId("terrain.layer.remove"), { startX + halfBtnW + theme.PadSmall, currentY, halfBtnW, btnH },
			TPTr("paint.btn_remove_layer", "- 移除选中层"), remTheme) && canRemove)
		{
			const uint32_t toRemove = m_ActivePaintLayer;
			m_Terrain->RemoveLayer(toRemove);
			if (m_ActivePaintLayer >= m_Terrain->GetLayerCount())
				m_ActivePaintLayer = m_Terrain->GetLayerCount() - 1;
			m_CachedPaintLayer = -1;
			m_StatusFeedback = TPFmt("status.layer_removed", "已移除材质层 #{index}", { { "index", std::to_string(toRemove + 1) } });
			host.MarkDocumentDirty();
		}
		Wui::Tooltip(ctx, { startX + halfBtnW + theme.PadSmall, currentY, halfBtnW, btnH },
			TPTr("paint.tip_remove_layer", "移除当前选中的材质层（至少保留 1 个图层）").c_str());

		currentY += btnH + 6.0f;

		// 2. 动态材质层调色板列表
		const uint32_t layerCount = m_Terrain ? m_Terrain->GetLayerCount() : 0;
		const float colW = (contentWidth - theme.PadSmall) * 0.5f;
		const float itemH = 26.0f;
		static const char* kChannelPrefix[4] = { "[R] ", "[G] ", "[B] ", "[A] " };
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

			std::string layerName = (m_Terrain && i < m_Terrain->GetLayerCount() && !m_Terrain->GetLayer(i).Name.empty())
				? m_Terrain->GetLayer(i).Name
				: ("图层 " + std::to_string(i + 1));
			std::string prefix = (i < 4) ? kChannelPrefix[i] : ("[" + std::to_string(i + 1) + "] ");
			std::string title = prefix + layerName;

			if (Wui::Button(ctx, Wui::HashId(("terrain.paint.layer." + std::to_string(i)).c_str()), itemRect, title, itemTheme))
			{
				SetActivePaintLayer(i);
				m_CachedPaintLayer = -1;
			}
		}
		const int totalGridRows = static_cast<int>((layerCount + 1) / 2);
		currentY += static_cast<float>(totalGridRows) * (itemH + 3.0f) + 6.0f;

		Wui::Label(ctx, { startX, currentY + 3.0f }, TPTr("paint.preset_label", "材质预设:"), theme.TextMuted, theme.FontSizeSmall);
		const float presetFieldW = contentWidth - 75.0f;
		const Wui::WuiRect presetRect { startX + 75.0f, currentY, presetFieldW, 22.0f };

		struct TerrainPresetItem {
			std::string Label;
			std::string LocalizedName;
			const char* Albedo;
			const char* Normal;
			float Roughness;
			glm::vec2 Tiling;
		};
		const TerrainPresetItem presets[] = {
			{ TPTr("paint.select_preset", "(选择材质预设)..."), "", "", "", 0.0f, { 10.0f, 10.0f } },
			{ TPTr("paint.preset_grass", "草地") + " [16x16, 0.85]", TPTr("paint.preset_grass", "草地"), "engine/textures/terrain/grass_albedo.wtex", "engine/textures/terrain/grass_normal.wtex", 0.85f, { 16.0f, 16.0f } },
			{ TPTr("paint.preset_dirt", "泥土") + " [14x14, 0.90]", TPTr("paint.preset_dirt", "泥土"), "engine/textures/terrain/dirt_albedo.wtex", "engine/textures/terrain/dirt_normal.wtex", 0.90f, { 14.0f, 14.0f } },
			{ TPTr("paint.preset_rock", "岩石") + " [10x10, 0.65]", TPTr("paint.preset_rock", "岩石"), "engine/textures/terrain/rock_albedo.wtex", "engine/textures/terrain/rock_normal.wtex", 0.65f, { 10.0f, 10.0f } },
			{ TPTr("paint.preset_sand", "河砂") + " [18x18, 0.92]", TPTr("paint.preset_sand", "河砂"), "engine/textures/terrain/sand_albedo.wtex", "engine/textures/terrain/sand_normal.wtex", 0.92f, { 18.0f, 18.0f } },
			{ TPTr("paint.preset_snow", "雪原") + " [12x12, 0.50]", TPTr("paint.preset_snow", "雪原"), "engine/textures/terrain/grass_albedo.wtex", "engine/textures/terrain/grass_normal.wtex", 0.50f, { 12.0f, 12.0f } },
			{ TPTr("paint.preset_mud", "泥泞") + " [15x15, 0.95]", TPTr("paint.preset_mud", "泥泞"), "engine/textures/terrain/dirt_albedo.wtex", "engine/textures/terrain/dirt_normal.wtex", 0.95f, { 15.0f, 15.0f } },
			{ TPTr("paint.preset_gravel", "碎石") + " [12x12, 0.70]", TPTr("paint.preset_gravel", "碎石"), "engine/textures/terrain/rock_albedo.wtex", "engine/textures/terrain/rock_normal.wtex", 0.70f, { 12.0f, 12.0f } }
		};

		std::vector<std::string> presetLabels;
		for (const auto& p : presets)
			presetLabels.push_back(p.Label);

		int curPresetIdx = 0;
		if (Wui::Combo(ctx, Wui::HashId("terrain.layer.preset_combo"), presetRect, "", presetLabels, curPresetIdx, theme) && curPresetIdx > 0)
		{
			if (m_Terrain && m_ActivePaintLayer < m_Terrain->GetLayerCount())
			{
				auto& layer = m_Terrain->GetLayer(m_ActivePaintLayer);
				const auto& p = presets[curPresetIdx];
				layer.Name = p.LocalizedName;
				layer.AlbedoTexture.Path = StringPool::Get().InternPath(p.Albedo);
				layer.NormalTexture.Path = StringPool::Get().InternPath(p.Normal);
				layer.Roughness = p.Roughness;
				layer.Tiling = p.Tiling;
				m_CachedPaintLayer = -1;
				m_StatusFeedback = TPFmt("status.preset_applied", "已为材质层 #{index} 应用预设: {name}",
					{ { "index", std::to_string(m_ActivePaintLayer + 1) }, { "name", layer.Name } });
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

			Wui::Label(ctx, { startX, currentY + 4.0f }, TPTr("paint.inspector_title", "材质层参数检视"), theme.Accent, theme.FontSizeSmall);
			currentY += 24.0f;

			const float fieldLabelW = 85.0f;
			Wui::Label(ctx, { startX, currentY + 4.0f }, TPTr("paint.name", "层名称:"), theme.TextMuted, theme.FontSizeSmall);
			if (Wui::TextField(ctx, Wui::HashId("terrain.layer.name"), { startX + fieldLabelW, currentY, contentWidth - fieldLabelW, 22.0f }, m_EditLayerName, theme))
			{
				layer.Name = m_EditLayerName;
				host.MarkDocumentDirty();
			}
			currentY += 26.0f;

			Wui::Label(ctx, { startX, currentY + 3.0f }, TPTr("paint.albedo", "漫反射贴图:"), theme.TextMuted, theme.FontSizeSmall);
			const float thumbSize = 22.0f;
			const float thumbPad = 4.0f;
			const Wui::WuiRect albThumbRect { startX + fieldLabelW, currentY, thumbSize, thumbSize };
			const Wui::WuiRect albComboRect { startX + fieldLabelW + thumbSize + thumbPad, currentY, contentWidth - fieldLabelW - thumbSize - thumbPad, 22.0f };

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
			if (PanelTargets::Action(ctx, "terrain.albedo.thumbnail", albThumbRect, "Albedo", theme,
					!host.IsReadOnlyMode(), PanelTargets::Id(m_LoadedPath + "/" + std::to_string(m_ActivePaintLayer) + "/" + m_EditLayerAlbedo), "asset").Activated)
			{
				host.OpenAssetPicker("Albedo", AssetCategory::Texture, [this, &layer, &host](const std::string& picked) {
					const auto& texPaths = Editor::AssetCatalog::PathsFor(EditorAssetKind::TextureAsset);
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
					m_StatusFeedback = TPFmt("status.albedo_set", "已设置漫反射贴图: {path}", { { "path", picked.empty() ? "(none)" : picked } });
					host.MarkDocumentDirty();
				});
			}

			const auto& texPaths = Editor::AssetCatalog::PathsFor(EditorAssetKind::TextureAsset);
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
				m_StatusFeedback = TPFmt("status.albedo_set", "已设置漫反射贴图: {path}", { { "path", picked.empty() ? "(none)" : picked } });
				host.MarkDocumentDirty();
			}
			currentY += 26.0f;

			Wui::Label(ctx, { startX, currentY + 3.0f }, TPTr("paint.normal", "法线贴图:"), theme.TextMuted, theme.FontSizeSmall);
			const Wui::WuiRect normThumbRect { startX + fieldLabelW, currentY, thumbSize, thumbSize };
			const Wui::WuiRect normComboRect { startX + fieldLabelW + thumbSize + thumbPad, currentY, contentWidth - fieldLabelW - thumbSize - thumbPad, 22.0f };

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
			if (PanelTargets::Action(ctx, "terrain.normal.thumbnail", normThumbRect, "Normal", theme,
					!host.IsReadOnlyMode(), PanelTargets::Id(m_LoadedPath + "/" + std::to_string(m_ActivePaintLayer) + "/" + m_EditLayerNormal), "asset").Activated)
			{
				host.OpenAssetPicker("Normal", AssetCategory::Texture, [this, &layer, &host](const std::string& picked) {
					layer.NormalTexture.Path = picked.empty() ? PathId() : StringPool::Get().InternPath(picked);
					m_EditLayerNormal = picked;
					m_StatusFeedback = TPFmt("status.normal_set", "已设置法线贴图: {path}", { { "path", picked.empty() ? "(none)" : picked } });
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
				m_StatusFeedback = TPFmt("status.normal_set", "已设置法线贴图: {path}", { { "path", picked.empty() ? "(none)" : picked } });
				host.MarkDocumentDirty();
			}
			currentY += 26.0f;

			const float halfW = (contentWidth - 65.0f - theme.PadSmall) * 0.5f;
			Wui::Label(ctx, { startX, currentY + 4.0f }, TPTr("paint.roughness_tiling", "粗糙度 / 平铺:"), theme.TextMuted, theme.FontSizeSmall);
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
			if (Wui::Button(ctx, Wui::HashId("terrain.layer.fill_all"), { startX, currentY, actBtnW, 24.0f }, TPTr("paint.fill_map", "整图满铺当前层"), theme))
			{
				if (m_Terrain)
				{
					auto beforeHeights = m_Terrain->GetHeightBuffer();
					auto beforeSplat = m_Terrain->GetSplatmapBuffer();
					auto beforeHoles = m_Terrain->GetHoleBuffer();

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

					auto afterHeights = m_Terrain->GetHeightBuffer();
					auto afterSplat = m_Terrain->GetSplatmapBuffer();
					auto afterHoles = m_Terrain->GetHoleBuffer();

					m_Terrain->MarkDirty(0.0f, 0.0f, m_Terrain->GetWorldWidth(), m_Terrain->GetWorldHeight());
					host.PushCommand(std::make_unique<TerrainModifyCommand>(
						m_Terrain,
						std::move(beforeHeights),
						std::move(beforeSplat),
						std::move(beforeHoles),
						std::move(afterHeights),
						std::move(afterSplat),
						std::move(afterHoles),
						"Fill Terrain Layer"
					));
					host.MarkDocumentDirty();
					m_StatusFeedback = TPFmt("status.fill_layer", "已将材质层 [{name}] 100% 满铺填充至整张地图。",
						{ { "name", layer.Name.empty() ? ("Layer " + std::to_string(m_ActivePaintLayer + 1)) : layer.Name } });
				}
			}
			Wui::Tooltip(ctx, { startX, currentY, actBtnW, 24.0f }, TPTr("paint.fill_map_tip", "将当前选中的材质层 100% 满铺填充至整张地形图"));

			if (Wui::Button(ctx, Wui::HashId("terrain.layer.auto_slope"), { startX + actBtnW + theme.PadSmall, currentY, actBtnW, 24.0f }, TPTr("paint.auto_slope", "按坡度自动铺设"), theme))
			{
				if (m_Terrain)
				{
					auto beforeHeights = m_Terrain->GetHeightBuffer();
					auto beforeSplat = m_Terrain->GetSplatmapBuffer();
					auto beforeHoles = m_Terrain->GetHoleBuffer();

					const uint32_t tw = m_Terrain->GetWidth();
					const uint32_t th = m_Terrain->GetHeight();
					const float cellSize = m_Terrain->GetCellSize();

					for (uint32_t z = 0; z < th; ++z)
					{
						for (uint32_t x = 0; x < tw; ++x)
						{
							const float worldX = static_cast<float>(x) * cellSize;
							const float worldZ = static_cast<float>(z) * cellSize;
							const glm::vec3 normal = m_Terrain->SampleNormal(worldX, worldZ);
							const float slope = 1.0f - std::clamp(normal.y, 0.0f, 1.0f);
							const float h = m_Terrain->GetHeight(x, z);

							glm::vec4 weights(0.0f);
							if (slope > 0.32f)
							{
								const float t = std::clamp((slope - 0.32f) / 0.18f, 0.0f, 1.0f);
								weights = glm::vec4(0.0f, 1.0f - t, t, 0.0f);
							}
							else if (slope > 0.15f)
							{
								const float t = (slope - 0.15f) / (0.32f - 0.15f);
								weights = glm::vec4(1.0f - t, t, 0.0f, 0.0f);
							}
							else if (h < 4.0f && slope < 0.15f)
							{
								const float t = std::clamp((4.0f - h) / 4.0f, 0.0f, 1.0f) * 0.7f;
								weights = glm::vec4(1.0f - t, 0.0f, 0.0f, t);
							}
							else
							{
								weights = glm::vec4(1.0f, 0.0f, 0.0f, 0.0f);
							}

							const float totalW = weights.x + weights.y + weights.z + weights.w;
							if (totalW > 1e-4f)
								weights /= totalW;
							else
								weights = glm::vec4(1.0f, 0.0f, 0.0f, 0.0f);

							m_Terrain->SetSplatWeights(x, z, weights);
						}
					}

					auto afterHeights = m_Terrain->GetHeightBuffer();
					auto afterSplat = m_Terrain->GetSplatmapBuffer();
					auto afterHoles = m_Terrain->GetHoleBuffer();

					m_Terrain->MarkDirty(0.0f, 0.0f, m_Terrain->GetWorldWidth(), m_Terrain->GetWorldHeight());
					host.PushCommand(std::make_unique<TerrainModifyCommand>(
						m_Terrain,
						std::move(beforeHeights),
						std::move(beforeSplat),
						std::move(beforeHoles),
						std::move(afterHeights),
						std::move(afterSplat),
						std::move(afterHoles),
						"Auto Splat by Slope"
					));
					host.MarkDocumentDirty();
					m_StatusFeedback = TPTr("status.auto_slope_done", "已根据地形法线坡度与高度自动完成全图材质权重分布。");
				}
			}
			Wui::Tooltip(ctx, { startX + actBtnW + theme.PadSmall, currentY, actBtnW, 24.0f }, TPTr("paint.auto_slope_tip", "根据陡峭度与高度自动为草地、泥土、岩石与河砂分配权重"));
			currentY += 28.0f;
		}

		RenderBrushSettings(ctx, startX, currentY, contentWidth, theme, "terrain.paint");
		Wui::Label(ctx, { startX, currentY }, TPTr("paint.hotkey_hint", "提示: 鼠标左键涂抹材质权重，按住 Shift + 左键擦除"), theme.TextMuted, theme.FontSizeSmall);
		currentY += 20.0f;
	}

	void TerrainPanel::RenderSettingsTab(Wui::WuiContext& ctx, float startX, float& currentY, float contentWidth, const Wui::WuiTheme& theme, PanelHost& host)
	{
		const float rowH = theme.RowHeight;
		const float halfW = (contentWidth - theme.PadSmall) * 0.5f;

		Wui::Label(ctx, { startX, currentY + 4.0f }, TPTr("manage.title", "地形全局管理与生成"), theme.Accent, theme.FontSizeBody);
		currentY += rowH;

		if (m_Terrain)
		{
			const uint32_t w = m_Terrain->GetWidth();
			const uint32_t h = m_Terrain->GetHeight();
			const float ww = m_Terrain->GetWorldWidth();
			const float wh = m_Terrain->GetWorldHeight();
			const uint32_t cx = m_Terrain->GetChunkCountX(64);
			const uint32_t cz = m_Terrain->GetChunkCountZ(64);
			std::string statsStr = TPFmt("manage.stats", "数据分辨率: {w}x{h} ({ww}m x {wh}m) | 分块: {cx}x{cz} (共 {total} 块)",
				{ { "w", std::to_string(w) }, { "h", std::to_string(h) }, { "ww", std::to_string(static_cast<int>(ww)) }, { "wh", std::to_string(static_cast<int>(wh)) }, { "cx", std::to_string(cx) }, { "cz", std::to_string(cz) }, { "total", std::to_string(cx * cz) } });
			const std::string shownStats = Wui::EllipsizeMiddleToWidth(ctx, statsStr, contentWidth, theme.FontSizeSmall);
			Wui::Label(ctx, { startX, currentY }, shownStats.c_str(), theme.Text, theme.FontSizeSmall);
			currentY += 24.0f;
		}

		std::string assetRelPath = "terrains/default.wterrain";
		float compHeightScale = 50.0f;

		if (m_BoundEntity.IsValid() && m_BoundEntity.HasComponent<TerrainComponent>())
		{
			auto& comp = m_BoundEntity.GetComponent<TerrainComponent>();
			if (comp.TerrainAsset.HasPath())
			{
				assetRelPath = StringPool::Get().PathOf(comp.TerrainAsset.Path);
			}
			compHeightScale = comp.HeightScale;

			const float labelW = std::clamp(contentWidth * 0.40f, 130.0f, 160.0f);
			const float fieldW = contentWidth - labelW;

			Wui::LabelWithTerm(ctx, { startX, currentY + 3.0f }, TPTr("manage.lod_ratio", "CDLOD 视距系数:"), "", theme.Text, theme.FontSizeSmall, theme, labelW - 4.0f);
			if (Wui::DragFloat(ctx, Wui::HashId("terrain.settings.lod_ratio"), { startX + labelW, currentY, fieldW, 22.0f }, comp.LodDistanceRatio, 0.1f, 0.5f, 10.0f, theme))
			{
				host.MarkDocumentDirty();
			}
			currentY += 28.0f;

			Wui::LabelWithTerm(ctx, { startX, currentY + 3.0f }, TPTr("manage.height_scale", "垂直高度缩放:"), "", theme.Text, theme.FontSizeSmall, theme, labelW - 4.0f);
			if (Wui::DragFloat(ctx, Wui::HashId("terrain.settings.hscale"), { startX + labelW, currentY, fieldW, 22.0f }, comp.HeightScale, 0.5f, 0.1f, 500.0f, theme))
			{
				if (m_Terrain) m_Terrain->SetHeightScale(comp.HeightScale);
				host.MarkDocumentDirty();
			}
			currentY += 28.0f;

			bool enableCollision = (comp.EnableCollision != 0);
			if (Wui::Checkbox(ctx, Wui::HashId("terrain.settings.collision"), { startX, currentY, halfW, 22.0f }, TPTr("manage.enable_collision", "启用地形碰撞"), enableCollision, theme))
			{
				comp.EnableCollision = enableCollision ? 1 : 0;
				host.MarkDocumentDirty();
			}

			bool holeCutout = (comp.HoleCutoutEnabled != 0);
			if (Wui::Checkbox(ctx, Wui::HashId("terrain.settings.hole_cutout"), { startX + halfW + theme.PadSmall, currentY, halfW, 22.0f }, TPTr("manage.hole_cutout", "启用洞穴开孔"), holeCutout, theme))
			{
				comp.HoleCutoutEnabled = holeCutout ? 1 : 0;
				host.MarkDocumentDirty();
			}
			currentY += 32.0f;
		}

		const float seedLabelW = 100.0f;
		Wui::Label(ctx, { startX, currentY + 3.0f }, TPTr("manage.seed", "随机种子:"), theme.Text, theme.FontSizeSmall);
		Wui::DragInt(ctx, Wui::HashId("terrain.settings.seed"), { startX + seedLabelW, currentY, contentWidth - seedLabelW, 22.0f }, m_ProceduralSeed, 1, 999999, theme);
		currentY += 28.0f;

		if (Wui::Button(ctx, Wui::HashId("terrain.gen.mountains"), { startX, currentY, halfW, 26.0f }, TPTr("manage.gen_mountains", "生成程序化山脉"), theme))
		{
			if (m_Terrain)
			{
				auto beforeHeights = m_Terrain->GetHeightBuffer();
				auto beforeSplat = m_Terrain->GetSplatmapBuffer();
				auto beforeHoles = m_Terrain->GetHoleBuffer();

				m_Terrain->GenerateProceduralLandscape(static_cast<uint32_t>(m_ProceduralSeed));
				m_Terrain->MarkDirty(0.0f, 0.0f, m_Terrain->GetWorldWidth(), m_Terrain->GetWorldHeight());

				auto afterHeights = m_Terrain->GetHeightBuffer();
				auto afterSplat = m_Terrain->GetSplatmapBuffer();
				auto afterHoles = m_Terrain->GetHoleBuffer();

				host.PushCommand(std::make_unique<TerrainModifyCommand>(
					m_Terrain,
					std::move(beforeHeights),
					std::move(beforeSplat),
					std::move(beforeHoles),
					std::move(afterHeights),
					std::move(afterSplat),
					std::move(afterHoles),
					"Generate Procedural Mountains"
				));
				host.MarkDocumentDirty();
				m_StatusFeedback = TPTr("status.gen_mountains", "已完成程序化连绵山脉高度生成。");
			}
		}

		if (Wui::Button(ctx, Wui::HashId("terrain.reset.flat"), { startX + halfW + theme.PadSmall, currentY, halfW, 26.0f }, TPTr("manage.reset_flat", "重置为平坦地形"), theme))
		{
			if (m_Terrain)
			{
				auto beforeHeights = m_Terrain->GetHeightBuffer();
				auto beforeSplat = m_Terrain->GetSplatmapBuffer();
				auto beforeHoles = m_Terrain->GetHoleBuffer();

				const uint32_t w = m_Terrain->GetWidth();
				const uint32_t h = m_Terrain->GetHeight();
				for (uint32_t z = 0; z < h; ++z)
				{
					for (uint32_t x = 0; x < w; ++x)
					{
						m_Terrain->SetHeight(x, z, 0.0f);
						m_Terrain->SetHole(x, z, false);
						m_Terrain->SetSplatWeights(x, z, glm::vec4(1.0f, 0.0f, 0.0f, 0.0f));
					}
				}
				m_Terrain->MarkDirty(0.0f, 0.0f, m_Terrain->GetWorldWidth(), m_Terrain->GetWorldHeight());

				auto afterHeights = m_Terrain->GetHeightBuffer();
				auto afterSplat = m_Terrain->GetSplatmapBuffer();
				auto afterHoles = m_Terrain->GetHoleBuffer();

				host.PushCommand(std::make_unique<TerrainModifyCommand>(
					m_Terrain,
					std::move(beforeHeights),
					std::move(beforeSplat),
					std::move(beforeHoles),
					std::move(afterHeights),
					std::move(afterSplat),
					std::move(afterHoles),
					"Reset to Flat Terrain"
				));
				host.MarkDocumentDirty();
				m_StatusFeedback = TPTr("status.reset_flat", "已将全图高度重置为平坦地形。");
			}
		}
		currentY += 32.0f;

		const std::filesystem::path fullAssetPath = World::Paths::AssetRoot() / assetRelPath;

		if (Wui::Button(ctx, Wui::HashId("terrain.save.asset"), { startX, currentY, halfW, 26.0f }, TPTr("manage.save_asset", "保存地形资产"), theme))
		{
			std::error_code ec;
			std::filesystem::create_directories(fullAssetPath.parent_path(), ec);
			SaveTerrain(fullAssetPath.generic_string());
		}

		if (Wui::Button(ctx, Wui::HashId("terrain.load.asset"), { startX + halfW + theme.PadSmall, currentY, halfW, 26.0f }, TPTr("manage.load_asset", "重新加载资产"), theme))
		{
			if (LoadTerrain(fullAssetPath.generic_string()))
			{
				if (m_Terrain)
					m_Terrain->MarkDirty(0.0f, 0.0f, m_Terrain->GetWorldWidth(), m_Terrain->GetWorldHeight());
			}
		}
		currentY += 30.0f;

		const std::filesystem::path raw16Path = World::Paths::AssetRoot() / "terrains/heightmap.r16";
		const float maxH = std::max(50.0f, compHeightScale * 50.0f);

		if (Wui::Button(ctx, Wui::HashId("terrain.export.raw16"), { startX, currentY, halfW, 26.0f }, TPTr("manage.export_raw16", "导出 16 位高度图"), theme))
		{
			if (m_Terrain)
			{
				std::error_code ec;
				std::filesystem::create_directories(raw16Path.parent_path(), ec);
				if (m_Terrain->ExportHeightmapRaw16(raw16Path.generic_string()))
				{
					m_StatusFeedback = TPFmt("status.raw16_exported", "已导出 16 位高度图: {path}", { { "path", "terrains/heightmap.r16" } });
				}
				else
				{
					m_StatusFeedback = TPFmt("status.raw16_export_failed", "导出 16 位高度图失败: {path}", { { "path", "terrains/heightmap.r16" } });
				}
			}
		}

		if (Wui::Button(ctx, Wui::HashId("terrain.import.raw16"), { startX + halfW + theme.PadSmall, currentY, halfW, 26.0f }, TPTr("manage.import_raw16", "导入 16 位高度图"), theme))
		{
			if (m_Terrain)
			{
				auto beforeHeights = m_Terrain->GetHeightBuffer();
				auto beforeSplat = m_Terrain->GetSplatmapBuffer();
				auto beforeHoles = m_Terrain->GetHoleBuffer();

				if (m_Terrain->ImportHeightmapRaw16(raw16Path.generic_string(), m_Terrain->GetWidth(), m_Terrain->GetHeight(), 0.0f, maxH))
				{
					auto afterHeights = m_Terrain->GetHeightBuffer();
					auto afterSplat = m_Terrain->GetSplatmapBuffer();
					auto afterHoles = m_Terrain->GetHoleBuffer();

					m_Terrain->MarkDirty(0.0f, 0.0f, m_Terrain->GetWorldWidth(), m_Terrain->GetWorldHeight());
					host.PushCommand(std::make_unique<TerrainModifyCommand>(
						m_Terrain,
						std::move(beforeHeights),
						std::move(beforeSplat),
						std::move(beforeHoles),
						std::move(afterHeights),
						std::move(afterSplat),
						std::move(afterHoles),
						"Import Raw16 Heightmap"
					));
					host.MarkDocumentDirty();
					m_StatusFeedback = TPFmt("status.raw16_imported", "已成功导入 16 位高度图: {path}", { { "path", "terrains/heightmap.r16" } });
				}
				else
				{
					m_StatusFeedback = TPFmt("status.raw16_import_failed", "导入 16 位高度图失败: {path}", { { "path", "terrains/heightmap.r16" } });
				}
			}
		}
		currentY += 30.0f;
	}
}
