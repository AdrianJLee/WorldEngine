#include "World/Environment/PCGBiome.h"
#include "WUI/Common/AssetReferenceField.h"
#include "World/Scene/Hierarchy.h"
#include "WUI/Panels/TerrainPanel.h"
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
		std::filesystem::path ProjectTerrainPath(const std::string& logical)
		{
			if (logical.empty() || Paths::AssetRoot().empty()) return {};
			std::error_code ec;
			const auto root = std::filesystem::weakly_canonical(Paths::AssetRoot(), ec);
			if (ec || root.empty()) return {};
			auto path = std::filesystem::u8path(logical).lexically_normal();
			const auto name = path.generic_u8string();
			if (name.rfind("engine/", 0) == 0) return {};
			if (name.rfind("assets/", 0) == 0) path = std::filesystem::u8path(name.substr(7));
			path = std::filesystem::weakly_canonical(root / path, ec);
			if (ec || path.extension() != ".wterrain") return {};
			const auto rel = path.lexically_relative(root);
			return rel.empty() || *rel.begin() == ".." ? std::filesystem::path{} : path;
		}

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

	// A layer has no persistent ID in the terrain file. Keep a session identity that
	// remains stable per fixed slot until the terrain is reloaded.
	struct TerrainPanel::LayerTarget
	{
		std::weak_ptr<TerrainData> Terrain;
		uint32_t Index;
		uint64_t Id;

		struct Edit final : IEditorCommand
		{
			Edit(const std::shared_ptr<LayerTarget>& target, const TerrainLayer& before, const TerrainLayer& after)
				: Target(target), Before(before), After(after) {}

			void Execute() override { Apply(After); }
			void Undo() override { Apply(Before); }
			std::string_view GetName() const override { return "Edit Terrain Layer Textures"; }

			void Apply(const TerrainLayer& value)
			{
				const auto target = Target.lock();
				if (!target) return;
				const auto terrain = target->Terrain.lock();
				if (!terrain || target->Index >= terrain->GetLayerCount()) return;
				TerrainLayer layer = terrain->GetLayer(target->Index);
				if (Before.AlbedoTexture.Path != After.AlbedoTexture.Path
					|| Before.AlbedoTexture.Identity != After.AlbedoTexture.Identity)
					layer.AlbedoTexture = value.AlbedoTexture;
				if (Before.NormalTexture.Path != After.NormalTexture.Path
					|| Before.NormalTexture.Identity != After.NormalTexture.Identity)
					layer.NormalTexture = value.NormalTexture;
				// Presets also edit the name and surface parameters in this same command.
				if (Before.Name != After.Name) layer.Name = value.Name;
				if (Before.Roughness != After.Roughness) layer.Roughness = value.Roughness;
				if (Before.Metallic != After.Metallic) layer.Metallic = value.Metallic;
				if (Before.Tiling != After.Tiling) layer.Tiling = value.Tiling;
				terrain->SetLayer(target->Index, layer);
			}

			std::weak_ptr<LayerTarget> Target;
			TerrainLayer Before, After;
		};
	};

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
			m_Terrain->GetLayer(0).AlbedoTexture = AssetRef { StringPool::Get().InternPath("engine/textures/terrain/grass_albedo.wtex"), AssetId{} };
			m_Terrain->GetLayer(0).NormalTexture = AssetRef { StringPool::Get().InternPath("engine/textures/terrain/grass_normal.wtex"), AssetId{} };
			m_Terrain->GetLayer(0).Roughness = 0.8f;
			m_Terrain->GetLayer(0).Tiling = glm::vec2(10.0f, 10.0f);

			m_Terrain->GetLayer(1).Name = TPTr("paint.preset_dirt", "泥土");
			m_Terrain->GetLayer(1).AlbedoTexture = AssetRef { StringPool::Get().InternPath("engine/textures/terrain/dirt_albedo.wtex"), AssetId{} };
			m_Terrain->GetLayer(1).NormalTexture = AssetRef { StringPool::Get().InternPath("engine/textures/terrain/dirt_normal.wtex"), AssetId{} };
			m_Terrain->GetLayer(1).Roughness = 0.9f;
			m_Terrain->GetLayer(1).Tiling = glm::vec2(10.0f, 10.0f);

			m_Terrain->GetLayer(2).Name = TPTr("paint.preset_rock", "岩石");
			m_Terrain->GetLayer(2).AlbedoTexture = AssetRef { StringPool::Get().InternPath("engine/textures/terrain/rock_albedo.wtex"), AssetId{} };
			m_Terrain->GetLayer(2).NormalTexture = AssetRef { StringPool::Get().InternPath("engine/textures/terrain/rock_normal.wtex"), AssetId{} };
			m_Terrain->GetLayer(2).Roughness = 0.6f;
			m_Terrain->GetLayer(2).Tiling = glm::vec2(5.0f, 5.0f);

			m_Terrain->GetLayer(3).Name = TPTr("paint.preset_sand", "河砂");
			m_Terrain->GetLayer(3).AlbedoTexture = AssetRef { StringPool::Get().InternPath("engine/textures/terrain/sand_albedo.wtex"), AssetId{} };
			m_Terrain->GetLayer(3).NormalTexture = AssetRef { StringPool::Get().InternPath("engine/textures/terrain/sand_normal.wtex"), AssetId{} };
			m_Terrain->GetLayer(3).Roughness = 0.9f;
			m_Terrain->GetLayer(3).Tiling = glm::vec2(10.0f, 10.0f);
		}
		m_Dirty = false;
		m_StatusFeedback = Wui::TrFormat("panel.terrain.initialized",
			"已初始化 {width}x{height} 地貌基底。",
			{ { "width", std::to_string(width) }, { "height", std::to_string(height) } });
	}

	bool TerrainPanel::ObserveTerrain(const std::shared_ptr<TerrainData>& data, const AssetRef& asset)
	{
		return asset.HasPath() && m_Assets.Observe(data, ProjectTerrainPath(StringPool::Get().PathOf(asset.Path)));
	}

	bool TerrainPanel::RestoreDraft(PanelHost&, const std::string& key, const std::string& bytes, std::string& error)
	{
		const auto file = ProjectTerrainPath(key);
		if (file.empty()) return false;
		const auto data = TerrainRenderer::GetOrCreateTerrainData(AssetRef::FromPath(key));
		return m_Assets.Restore(data, file, key, bytes, error);
	}

	bool TerrainPanel::LoadTerrain(const std::string& path)
	{
		if (!m_Terrain)
			m_Terrain = std::make_shared<TerrainData>();

		if (m_Terrain->LoadFromFile(path))
		{
			m_LayerTargets.erase(std::remove_if(m_LayerTargets.begin(), m_LayerTargets.end(),
				[this](const auto& target) { return target->Terrain.lock() == m_Terrain; }), m_LayerTargets.end());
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

		std::string error;
		if (m_Assets.Save(m_Terrain, std::filesystem::u8path(path), *m_Terrain, error))
		{
			m_LoadedPath = path;
			m_Dirty = false;
			m_StatusFeedback = TPFmt("status.saved", "地形资产已保存: {path}", { { "path", path } });
			return true;
		}
		m_StatusFeedback = TPFmt("status.save_failed", "保存地形资产失败: {path}", { { "path", path } }) + " · " + error;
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

		if (m_BoundEntity.IsValid() && !m_Terrain)
		{
			const bool zh = Wui::GetLanguage().rfind("zh", 0) == 0;
			Wui::Label(ctx, { startX, curY }, zh ? "地形文件不可读。请修复原件或更换资产。"
				: "Unreadable terrain. Repair or reassign the asset.", theme.Warning, theme.FontSizeSmall);
			return;
		}
		if (!m_BoundEntity.IsValid())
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
		if (!ObserveTerrain(m_Terrain, m_BoundEntity.GetComponent<TerrainComponent>().TerrainAsset))
		{
			Wui::LiteralLabel(ctx, {startX, curY, contentW, 20}, Wui::GetLanguage().rfind("zh", 0) == 0
				? "请绑定可读的项目地形资产后再编辑。" : "Assign a readable project terrain before editing.", theme.Warning, theme.FontSizeSmall);
			return;
		}
		if (m_Assets.Dirty(m_Terrain))
			tagBuf = (Wui::GetLanguage().rfind("zh", 0) == 0 ? "* 地形资产未保存 · " : "* Unsaved terrain · ") + tagBuf;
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
				const UUID id;
				const auto logical = "terrains/landscape_" + std::to_string(static_cast<uint64_t>(id)) + ".wterrain";
				const auto destination = ProjectTerrainPath(logical);
				const auto res = static_cast<uint32_t>(m_WizardResolution);
				const bool zh = Wui::GetLanguage().rfind("zh", 0) == 0;
				std::error_code ec;
				if (destination.empty() || std::filesystem::exists(destination, ec) || ec)
				{
					m_StatusFeedback = zh ? "无法创建独立地形文件。" : "Cannot create a separate terrain asset.";
					return;
				}
				std::filesystem::create_directories(destination.parent_path(), ec);
				CreateDefaultTerrain(res, res, m_WizardCellSize);
				m_Terrain->SetHeightScale(m_WizardHeightScale);
				if (ec || !SaveTerrain(destination.generic_u8string()))
				{
					m_StatusFeedback = zh ? "地形写入失败，未创建实体。" : "Terrain write failed. No entity created.";
					return;
				}
				const auto asset = AssetRef::FromPath(logical);
				const auto decoded = TerrainRenderer::GetOrCreateTerrainData(asset, m_WizardCellSize, m_WizardHeightScale);
				if (!decoded || decoded->GetWidth() != res || decoded->GetHeight() != res
					|| decoded->GetSplatmapBuffer() != m_Terrain->GetSplatmapBuffer()
					|| decoded->GetHeightBuffer() != m_Terrain->GetHeightBuffer()
					|| decoded->GetHoleBuffer() != m_Terrain->GetHoleBuffer())
				{
					std::filesystem::remove(destination, ec);
					m_StatusFeedback = zh ? "地形重载校验失败，未创建实体。" : "Terrain verification failed. No entity created.";
					return;
				}
				auto created = Entity::CreateEntity(scene.get(), "Landscape", id);
				created.AddComponent<TransformComponent>();
				auto& comp = created.AddComponent<TerrainComponent>();
				comp.TerrainAsset = asset;
				comp.CellSize = m_WizardCellSize;
				comp.HeightScale = m_WizardHeightScale;
				comp.ChunkResolution = 64;
				m_Terrain = decoded;
				host.PushCommand(std::make_unique<EntityCreateCommand>(created, "Create Terrain"));
				host.SetSelectedEntity(created);
				host.MarkDocumentDirty();
				m_StatusFeedback = (zh ? "已创建地形 " : "Created terrain ") + logical;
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

		const bool zh = Wui::GetLanguage().rfind("zh", 0) == 0;
		Wui::Label(ctx, { startX, currentY }, zh ? "固定四槽 RGBA · 替换或重置保留权重" :
			"4 RGBA slots · Replace/reset keeps weights", theme.TextMuted, theme.FontSizeSmall);
		currentY += 20.0f;
		m_LayerTargets.erase(std::remove_if(m_LayerTargets.begin(), m_LayerTargets.end(),
			[](const auto& target) { return target->Terrain.expired(); }), m_LayerTargets.end());

		const uint32_t layerCount = m_Terrain ? m_Terrain->GetLayerCount() : 0;
		const float colW = (contentWidth - theme.PadSmall) * 0.5f;
		const float itemH = 24.0f;
		static const char* kChannelPrefix[4] = { "[R] ", "[G] ", "[B] ", "[A] " };
		for (uint32_t i = 0; i < layerCount; ++i)
		{
			const int row = static_cast<int>(i / 2);
			const int col = static_cast<int>(i % 2);
			const Wui::WuiRect itemRect {
				startX + static_cast<float>(col) * (colW + theme.PadSmall),
				currentY + static_cast<float>(row) * (itemH + 4.0f),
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
			const std::string prefix = kChannelPrefix[i];
			std::string title = prefix + layerName;

			if (Wui::Button(ctx, Wui::HashId(("terrain.paint.layer." + std::to_string(i)).c_str()), itemRect, title, itemTheme))
			{
				SetActivePaintLayer(i);
			}
		}
		const int totalGridRows = static_cast<int>((layerCount + 1) / 2);
		currentY += static_cast<float>(totalGridRows) * (itemH + 4.0f) + 6.0f;

		Wui::Label(ctx, { startX, currentY + 3.0f }, zh ? "替换材质" : "Replace", theme.TextMuted, theme.FontSizeSmall);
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

		if (m_Terrain && m_ActivePaintLayer < m_Terrain->GetLayerCount())
		{
			auto found = std::find_if(m_LayerTargets.begin(), m_LayerTargets.end(), [&](const auto& target) {
				return target->Index == m_ActivePaintLayer && target->Terrain.lock() == m_Terrain;
			});
			if (found == m_LayerTargets.end())
			{
				m_LayerTargets.push_back(std::make_shared<LayerTarget>(
					LayerTarget{ m_Terrain, m_ActivePaintLayer, ++m_NextLayerId }));
				found = m_LayerTargets.end() - 1;
			}
			const auto target = *found;
			const std::string owner = std::to_string(static_cast<uint32_t>(m_BoundEntity))
				+ "/" + std::to_string(target->Id);
			TerrainLayer& layer = m_Terrain->GetLayer(m_ActivePaintLayer);
			const auto commit = [&](const TerrainLayer& changed) {
				auto command = std::make_unique<LayerTarget::Edit>(target, layer, changed);
				command->Execute();
				host.PushCommand(std::move(command));
				host.MarkDocumentDirty();
			};
			int curPresetIdx = 0;
			if (Wui::Combo(ctx, Wui::HashId(("terrain.layer.preset_combo/" + owner).c_str()), presetRect,
				"", presetLabels, curPresetIdx, theme) && curPresetIdx > 0 && !host.IsReadOnlyMode())
			{
				const auto& p = presets[curPresetIdx];
				TerrainLayer changed = layer;
				changed.Name = p.LocalizedName;
				changed.AlbedoTexture = AssetRef::FromPath(p.Albedo);
				changed.NormalTexture = AssetRef::FromPath(p.Normal);
				changed.Roughness = p.Roughness;
				changed.Tiling = p.Tiling;
				commit(changed);
				m_StatusFeedback = TPFmt("status.preset_applied", "Applied preset {name} to layer #{index}",
					{ { "index", std::to_string(m_ActivePaintLayer + 1) }, { "name", layer.Name } });
			}
			currentY += 28.0f;

			const Wui::WuiRect resetRect { startX, currentY, contentWidth, 24.0f };
			if (Wui::Button(ctx, Wui::HashId(("terrain.layer.reset/" + owner).c_str()), resetRect,
				zh ? "重置当前槽 · 保留权重" : "Reset slot · Keep weights", theme) && !host.IsReadOnlyMode())
			{
				const auto& preset = presets[1 + m_ActivePaintLayer];
				TerrainLayer defaults;
				defaults.Name = preset.LocalizedName;
				defaults.AlbedoTexture = AssetRef::FromPath(preset.Albedo);
				defaults.NormalTexture = AssetRef::FromPath(preset.Normal);
				constexpr float roughness[] = { 0.8f, 0.9f, 0.6f, 0.9f };
				defaults.Roughness = roughness[m_ActivePaintLayer];
				if (m_ActivePaintLayer == 2) defaults.Tiling = glm::vec2(5.0f);
				commit(defaults);
				m_StatusFeedback = (zh ? "已重置材质槽 " : "Reset material slot ") + std::to_string(m_ActivePaintLayer + 1);
			}
			Wui::Tooltip(ctx, resetRect, zh ? "恢复该通道的默认纹理和参数，不改动其他槽或绘制权重。"
				: "Restore this channel's default maps and values. Other slots and painted weights are unchanged.");
			currentY += 28.0f;

			const float fieldLabelW = 85.0f;
			Wui::Label(ctx, { startX, currentY + 4.0f }, TPTr("paint.name", "层名称:"), theme.TextMuted, theme.FontSizeSmall);
			const auto nameId = Wui::HashId(("terrain.layer.name/" + owner).c_str());
			if (ctx.Focus() != nameId)
				m_EditLayerName = layer.Name;
			if (Wui::TextField(ctx, nameId, { startX + fieldLabelW, currentY, contentWidth - fieldLabelW, 22.0f }, m_EditLayerName, theme))
			{
				layer.Name = m_EditLayerName;
				m_Terrain->NoteAssetEdit();
				host.MarkDocumentDirty();
			}
			currentY += 26.0f;

			const auto textureRow = [&](bool albedo)
			{
				const std::string label = albedo ? TPTr("paint.albedo", "Albedo:") : TPTr("paint.normal", "Normal:");
				Wui::Label(ctx, { startX, currentY + 3.0f }, label, theme.TextMuted, theme.FontSizeSmall);
				const Wui::WuiRect field { startX + fieldLabelW, currentY, contentWidth - fieldLabelW, 24.0f };
				currentY += 28.0f;

				const AssetRef& ref = albedo ? layer.AlbedoTexture : layer.NormalTexture;
				const std::string current = ref.HasPath() ? StringPool::Get().PathOf(ref.Path) : std::string();
				std::string picked = current;
				Editor::AssetFieldOptions options;
				options.Extensions = ".wtex";
				options.Enabled = !host.IsReadOnlyMode();
				options.Owner = owner;
				options.Tooltip = albedo
					? TPTr("paint.albedo_tip", "Select an albedo texture. A matching _normal texture in the same folder is applied with it.")
					: TPTr("paint.normal_tip", "Select a linear normal map. Clear to use the layer default.");
				const auto id = Wui::HashId(albedo ? "terrain.layer.albedo_combo" : "terrain.layer.normal_combo");
				if (!Editor::AssetReferenceField(ctx, id, field, label, picked, options, host)
					|| !options.Enabled || picked == current)
					return;

				TerrainLayer changed = layer;
				(albedo ? changed.AlbedoTexture : changed.NormalTexture) =
					picked.empty() ? AssetRef{} : AssetRef::FromPath(picked);
				if (albedo && !picked.empty())
				{
					// Match only a sibling of the selected file, never a same-named file in the other root.
					const auto path = std::filesystem::u8path(picked);
					std::string stem = path.stem().u8string();
					const auto tag = stem.rfind("_albedo");
					if (tag != std::string::npos)
					{
						stem.replace(tag, 7, "_normal");
						const auto paired = path.parent_path() / std::filesystem::u8path(stem + path.extension().u8string());
						const auto logical = paired.generic_u8string();
						const bool engine = logical.rfind("engine/", 0) == 0;
						const auto& root = engine ? Paths::EngineContentRoot() : Paths::AssetRoot();
						std::error_code ec;
						if (!root.empty() && std::filesystem::is_regular_file(root /
							(engine ? std::filesystem::u8path(logical.substr(7)) : paired), ec))
							changed.NormalTexture = AssetRef::FromPath(logical);
					}
				}
				commit(changed);
				const std::string name = picked.empty() ? TPTr("paint.none", "(none)")
					: std::filesystem::u8path(picked).filename().u8string();
				m_StatusFeedback = albedo ? TPFmt("status.albedo_set", "Albedo set to {path}", { { "path", name } })
					: TPFmt("status.normal_set", "Normal set to {path}", { { "path", name } });
			};
			textureRow(true);
			textureRow(false);

			const float halfW = (contentWidth - 65.0f - theme.PadSmall) * 0.5f;
			Wui::Label(ctx, { startX, currentY + 4.0f }, TPTr("paint.roughness_tiling", "粗糙度 / 平铺:"), theme.TextMuted, theme.FontSizeSmall);
			if (Wui::DragFloat(ctx, Wui::HashId("terrain.layer.roughness"), { startX + 65.0f, currentY, halfW, 22.0f }, layer.Roughness, 0.05f, 0.0f, 1.0f, theme))
			{
				m_Terrain->NoteAssetEdit();
				host.MarkDocumentDirty();
			}
			if (Wui::DragFloat(ctx, Wui::HashId("terrain.layer.tiling_x"), { startX + 65.0f + halfW + theme.PadSmall, currentY, halfW, 22.0f }, layer.Tiling.x, 0.5f, 0.5f, 100.0f, theme))
			{
				layer.Tiling.y = layer.Tiling.x;
				m_Terrain->NoteAssetEdit();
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
					const uint32_t ch = m_ActivePaintLayer;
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

		std::string assetRelPath;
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
				if (m_Terrain) { m_Terrain->SetHeightScale(comp.HeightScale); m_Terrain->NoteAssetEdit(); }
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

		const auto fullAssetPath = ProjectTerrainPath(assetRelPath);
		if (fullAssetPath.empty())
		{
			Wui::Label(ctx, { startX, currentY }, Wui::GetLanguage().rfind("zh", 0) == 0
				? "请先绑定项目内的 .wterrain 文件。" : "Assign a project .wterrain asset first.",
				theme.Warning, theme.FontSizeSmall);
			return;
		}

		if (Wui::Button(ctx, Wui::HashId("terrain.save.asset"), { startX, currentY, halfW, 26.0f }, TPTr("manage.save_asset", "保存地形资产"), theme))
		{
			std::error_code ec;
			std::filesystem::create_directories(fullAssetPath.parent_path(), ec);
			if (!SaveTerrain(fullAssetPath.generic_u8string())) host.Notify(m_StatusFeedback);
		}

		if (Wui::Button(ctx, Wui::HashId("terrain.load.asset"), { startX + halfW + theme.PadSmall, currentY, halfW, 26.0f }, TPTr("manage.load_asset", "重新加载资产"), theme))
		{
			if (m_Assets.Dirty(m_Terrain))
				host.Notify(Wui::GetLanguage().rfind("zh", 0) == 0 ? "地形有未保存的修改。请先保存，或关闭面板选择放弃。"
					: "Save the terrain or discard changes when closing the panel before reloading.");
			else if (LoadTerrain(fullAssetPath.generic_u8string()))
				m_Assets.Refresh(m_Terrain, fullAssetPath);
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
