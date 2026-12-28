#include "World/WUI/WuiLocalization.h"
#include "WUI/Common/PanelTargets.h"
#include "World/Environment/PCGBiome.h"
#include "World/Foliage/FoliageInteraction.h"
#include "WUI/Panels/FoliagePanel.h"
#include "WUI/Common/EditorAssetCatalog.h"
#include "WUI/Common/AssetThumbnailRenderer.h"
#include "World/WUI/Widgets/WuiChrome.h"
#include "World/Scene/Components.h"
#include "World/Foliage/FoliageRenderer.h"
#include "World/Terrain/TerrainRenderer.h"
#include "World/WUI/WuiWidgets.h"
#include "World/Core/Log.h"
#include "World/Core/KeyCodes.h"
#include "World/Core/StringPool.h"
#include "World/Utils/Paths.h"

#include <algorithm>
#include <filesystem>
#include <string>
#include <vector>

namespace World
{
	FoliagePanel::FoliagePanel()
	{
		ResetDefaultPalette();
	}

	void FoliagePanel::ResetDefaultPalette()
	{
		m_Foliage = std::make_shared<FoliageData>();
		if (m_Foliage)
		{
			m_Foliage->Clear();
			while (m_Foliage->GetTypeCount() > 0)
			{
				m_Foliage->RemoveType(0);
			}

			FoliageType grass;
			grass.Name = Wui::Tr("panel.foliage.preset.grass", "Wild Grass");
			grass.MeshAsset.Path = StringPool::Get().InternPath("engine/models/foliage/grass_cluster.wmodel");
			grass.MaterialAsset.Path = StringPool::Get().InternPath("engine/textures/foliage/grass_tuft.wtex");
			grass.Density = 3.0f;
			grass.ScaleMinMax = glm::vec2(0.8f, 1.3f);
			grass.RandomYaw = 360.0f;
			grass.PitchVariation = 5.0f;
			grass.SlopeLimit = glm::vec2(0.0f, 45.0f);
			grass.HeightLimit = glm::vec2(-1000.0f, 1000.0f);
			grass.CullDistance = 150.0f;
			grass.WindMultiplier = 1.0f;
			grass.AlignToNormal = true;
			grass.PaintingActive = true;
			grass.LayerMask = 0x01; // Bit 0: Grass
			m_Foliage->AddType(grass);

			FoliageType flower;
			flower.Name = Wui::Tr("panel.foliage.preset.flowers", "Wildflowers");
			flower.MeshAsset.Path = StringPool::Get().InternPath("engine/models/foliage/wild_flower.wmodel");
			flower.MaterialAsset.Path = StringPool::Get().InternPath("engine/textures/foliage/wild_flower.wtex");
			flower.Density = 1.0f;
			flower.ScaleMinMax = glm::vec2(0.6f, 1.0f);
			flower.RandomYaw = 360.0f;
			flower.PitchVariation = 6.0f;
			flower.SlopeLimit = glm::vec2(0.0f, 35.0f);
			flower.HeightLimit = glm::vec2(-1000.0f, 1000.0f);
			flower.CullDistance = 120.0f;
			flower.WindMultiplier = 1.2f;
			flower.AlignToNormal = true;
			flower.PaintingActive = true;
			flower.LayerMask = 0x01; // Bit 0: Grass
			m_Foliage->AddType(flower);

			FoliageType shrub;
			shrub.Name = Wui::Tr("panel.foliage.preset.shrub", "Low Shrub");
			shrub.MeshAsset.Path = StringPool::Get().InternPath("engine/models/foliage/bush_cluster.wmodel");
			shrub.MaterialAsset.Path = StringPool::Get().InternPath("engine/textures/foliage/bush_leaves.wtex");
			shrub.Density = 0.6f;
			shrub.ScaleMinMax = glm::vec2(0.8f, 1.8f);
			shrub.RandomYaw = 360.0f;
			shrub.PitchVariation = 8.0f;
			shrub.SlopeLimit = glm::vec2(0.0f, 40.0f);
			shrub.HeightLimit = glm::vec2(-1000.0f, 1000.0f);
			shrub.CullDistance = 180.0f;
			shrub.WindMultiplier = 0.8f;
			shrub.AlignToNormal = true;
			shrub.PaintingActive = true;
			shrub.LayerMask = 0x03; // Bit 0 & 1: Grass & Dirt
			m_Foliage->AddType(shrub);

			FoliageType rock;
			rock.Name = Wui::Tr("panel.foliage.preset.rocks", "Scattered Rocks");
			rock.MeshAsset.Path = StringPool::Get().InternPath("engine/models/foliage/scatter_pebble.wmodel");
			rock.MaterialAsset.Path = StringPool::Get().InternPath("engine/textures/terrain/rock_albedo.wtex");
			rock.Density = 0.4f;
			rock.ScaleMinMax = glm::vec2(0.5f, 2.0f);
			rock.RandomYaw = 360.0f;
			rock.PitchVariation = 15.0f;
			rock.SlopeLimit = glm::vec2(0.0f, 60.0f);
			rock.HeightLimit = glm::vec2(-1000.0f, 1000.0f);
			rock.CullDistance = 200.0f;
			rock.WindMultiplier = 0.0f;
			rock.AlignToNormal = true;
			rock.PaintingActive = true;
			rock.LayerMask = 0x0E; // Bit 1, 2, 3: Dirt, Rock, Sand
			m_Foliage->AddType(rock);
		}
		m_ActiveTypeIdx = 0;
		m_CachedTypeIdx = -1;
		m_StatusFeedback = Wui::Tr("panel.foliage.status.init", "Foliage palette ready (4 natural species loaded).");
	}

	bool FoliagePanel::LoadFoliageAsset(const std::string& path)
	{
		if (!m_Foliage)
			m_Foliage = std::make_shared<FoliageData>();

		if (m_Foliage->LoadFromFile(path))
		{
			m_LoadedPath = path;
			for (size_t ti = 0; ti < m_Foliage->GetTypeCount(); ++ti)
			{
				auto& t = m_Foliage->GetType(ti);
				if (!t.MeshAsset.Path.IsValid() || StringPool::Get().PathOf(t.MeshAsset.Path).empty())
					t.MeshAsset.Path = StringPool::Get().InternPath(ti == 1 ? "engine/models/foliage/wild_flower.wmodel" : (ti == 2 ? "engine/models/foliage/bush_cluster.wmodel" : (ti == 3 ? "engine/models/foliage/scatter_pebble.wmodel" : "engine/models/foliage/grass_cluster.wmodel")));
				if (!t.MaterialAsset.Path.IsValid() || StringPool::Get().PathOf(t.MaterialAsset.Path).empty())
					t.MaterialAsset.Path = StringPool::Get().InternPath(ti == 1 ? "engine/textures/foliage/wild_flower.wtex" : (ti == 3 ? "engine/textures/terrain/rock_albedo.wtex" : "engine/textures/foliage/grass_tuft.wtex"));
			}
			m_CachedTypeIdx = -1;
			m_StatusFeedback = "Loaded foliage asset: " + path + " (Instances: " + std::to_string(m_Foliage->GetTotalInstanceCount()) + ")";
			return true;
		}
		m_StatusFeedback = "Failed to load foliage asset: " + path;
		return false;
	}

	bool FoliagePanel::SaveFoliageAsset(const std::string& path)
	{
		if (!m_Foliage)
			return false;

		if (m_Foliage->SaveToFile(path))
		{
			m_LoadedPath = path;
			m_StatusFeedback = "Saved foliage asset: " + path + " (Instances: " + std::to_string(m_Foliage->GetTotalInstanceCount()) + ")";
			return true;
		}
		m_StatusFeedback = "Failed to save foliage asset: " + path;
		return false;
	}

	bool FoliagePanel::SaveCurrentFoliage()
	{
		if (m_ReadOnly || !m_Foliage)
		{
			if (m_ReadOnly)
				m_StatusFeedback = Wui::Tr("panel.foliage.status.read_only", "Foliage assets are read-only in Play mode.");
			return false;
		}

		std::filesystem::path target = m_LoadedPath;
		if (target.empty())
		{
			target = World::Paths::AssetRoot() / "foliage" / "default.wfoliage";
		}
		else if (!std::filesystem::exists(target))
		{
			std::filesystem::path p1 = World::Paths::AssetRoot() / target;
			std::filesystem::path p2 = World::Paths::ProjectFile(target.string());
			if (std::filesystem::exists(p1.parent_path()))
				target = p1;
			else if (std::filesystem::exists(p2.parent_path()))
				target = p2;
			else
				target = World::Paths::AssetRoot() / "foliage" / "default.wfoliage";
		}
		std::error_code ec;
		std::filesystem::create_directories(target.parent_path(), ec);
		return SaveFoliageAsset(target.string());
	}

	bool FoliagePanel::OnShortcut(uint32_t keyCode, bool ctrl, bool shift, bool alt)
	{
		if (m_ReadOnly)
			return false;
		(void)ctrl;
		(void)alt;
		if (keyCode == KeyCodes::LeftBracket)
		{
			if (shift)
				SetBrushDensity(m_BrushDensity - 0.2f);
			else
				SetBrushRadius(m_BrushRadius - 1.0f);
			return true;
		}
		else if (keyCode == KeyCodes::RightBracket)
		{
			if (shift)
				SetBrushDensity(m_BrushDensity + 0.2f);
			else
				SetBrushRadius(m_BrushRadius + 1.0f);
			return true;
		}
		return false;
	}

	size_t FoliagePanel::GetInstanceCountByType(size_t typeIndex) const
	{
		if (!m_Foliage)
			return 0;
		return m_Foliage->GetInstanceCountByType(typeIndex);
	}

	void FoliagePanel::RealignToTerrain(const TerrainData* terrain, const glm::mat4& terrainWorld)
	{
		if (!m_Foliage || !terrain)
			return;
		m_Foliage->RealignToTerrain(terrain, terrainWorld);
	}

	std::vector<size_t> FoliagePanel::GetActivePaintingTypes() const
	{
		std::vector<size_t> types;
		if (!m_Foliage)
			return types;

		const size_t count = m_Foliage->GetTypeCount();
		for (size_t i = 0; i < count; ++i)
		{
			if (m_Foliage->GetType(i).PaintingActive)
				types.push_back(i);
		}

		if (types.empty() && m_ActiveTypeIdx >= 0 && static_cast<size_t>(m_ActiveTypeIdx) < count)
		{
			types.push_back(static_cast<size_t>(m_ActiveTypeIdx));
		}
		return types;
	}

	void FoliagePanel::OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host)
	{
		if (rect.W <= 16.0f || rect.H <= 16.0f)
			return;
		m_PanelTitle = Wui::Tr("panel.foliage.title", "3D 植被与生态散布");
		const Wui::WuiTheme& theme = host.Theme();
		Wui::Panel(ctx, rect, Title(), theme);

		const float pad = theme.Pad;
		const float startX = rect.X + pad;
		const float contentW = rect.W - pad * 2.0f;
		float curY = rect.Y + 32.0f + pad;

		Ref<Scene> activeScene = host.GetActiveScene();
		m_ReadOnly = host.IsReadOnlyMode();
		m_BoundEntity = {};
		if (activeScene)
		{
			Entity selected = host.GetSelectedEntity();
			if (selected.IsValid() && selected.GetScene() == activeScene.get() && selected.HasComponent<FoliageComponent>())
			{
				m_BoundEntity = selected;
			}
			else
			{
				for (auto [handle, comp] : std::as_const(*activeScene).GetRegistry().view<FoliageComponent>().each())
				{
					m_BoundEntity = Entity(activeScene.get(), handle);
					break;
				}
			}

			if (m_BoundEntity.IsValid())
			{
				auto& comp = m_BoundEntity.GetComponent<FoliageComponent>();
				m_Foliage = FoliageRenderer::GetOrCreateFoliageData(comp.FoliageAsset);
				m_LoadedPath = std::string(StringPool::Get().PathOf(comp.FoliageAsset.Path));
				if (m_Foliage)
				{
					for (size_t ti = 0; ti < m_Foliage->GetTypeCount(); ++ti)
					{
						auto& t = m_Foliage->GetType(ti);
						if (!t.MeshAsset.Path.IsValid())
							t.MeshAsset.Path = StringPool::Get().InternPath("engine/models/foliage/grass_cluster.wmodel");
						if (!t.MaterialAsset.Path.IsValid())
							t.MaterialAsset.Path = StringPool::Get().InternPath(ti == 1 ? "engine/textures/foliage/wild_flower.wtex" : "engine/textures/foliage/grass_tuft.wtex");
					}
				}
				if (!m_ReadOnly)
					comp.InstanceCount = m_Foliage ? static_cast<uint32_t>(m_Foliage->GetTotalInstanceCount()) : 0;
			}
		}

		if (activeScene && !m_BoundEntity.IsValid())
		{
			if (m_ReadOnly)
			{
				Wui::Label(ctx, { startX, curY + 2.0f }, Wui::Tr("panel.foliage.no_layer", "当前关卡未配置植被图层。").c_str(), theme.TextMuted, theme.FontSizeBody);
				return;
			}
			Wui::Label(ctx, { startX, curY + 2.0f }, Wui::Tr("panel.foliage.need_comp", "场景实体需要挂载 FoliageComponent 植被组件。").c_str(),
				theme.TextMuted, theme.FontSizeBody);
			curY += 26.0f;
			Wui::Label(ctx, { startX, curY }, Wui::Tr("panel.foliage.create_hint", "点击下方按钮以创建植被图层。").c_str(),
				theme.TextMuted, theme.FontSizeSmall);
			curY += 24.0f;
			if (Wui::Button(ctx, Wui::HashId("foliage.btn.create_layer"), { startX, curY, 200.0f, 28.0f },
				Wui::Tr("panel.foliage.btn_create", "创建 3D 植被图层").c_str(), theme))
			{
				activeScene->DeferStructuralChange([](Scene& s) {
					Entity fol = Entity::CreateEntity(&s, "Foliage ");
					fol.AddComponent<TransformComponent>();
					auto& comp = fol.AddComponent<FoliageComponent>();
					comp.FoliageAsset.Path = StringPool::Get().InternPath("assets/foliage/default.wfoliage");
				});
				host.MarkDocumentDirty();
			}
			return;
		}

		if (!m_Foliage)
		{
			m_Foliage = std::make_shared<FoliageData>();
		}

		const size_t totalInstances = m_Foliage->GetTotalInstanceCount();
		const size_t handInstances = m_Foliage->GetHandPaintedInstanceCount();
		const size_t pcgInstances = m_Foliage->GetPCGInstanceCount();
		const size_t typeCount = m_Foliage->GetTypeCount();
		const std::string fileStr = m_LoadedPath.empty() ? "default.wfoliage" : std::filesystem::path(m_LoadedPath).filename().string();
		const std::string headerStr = Wui::TrFormat("panel.foliage.header.info", "资产: {file} | 种类: {types} | 手绘: {hand} | PCG: {pcg} | 总计: {total}",
			{ { "file", fileStr },
			  { "types", std::to_string(typeCount) },
			  { "hand", std::to_string(handInstances) },
			  { "pcg", std::to_string(pcgInstances) },
			  { "total", std::to_string(totalInstances) } });
		Wui::Label(ctx, { startX, curY }, headerStr.c_str(), theme.TextMuted, theme.FontSizeSmall);
		curY += 22.0f;

		if (m_ReadOnly)
		{
			Wui::Label(ctx, { startX, curY + 2.0f },
				Wui::Tr("panel.foliage.play_locked", "Play / Simulate 运行模式下植被编辑已锁定"),
				theme.Warning, theme.FontSizeBody);
			curY += 26.0f;
			Wui::Label(ctx, { startX, curY },
				Wui::Tr("panel.foliage.play_locked_desc", "植被在运行时为只读状态，场景风场与物理数据不被编辑器笔刷修改。"),
				theme.TextMuted, theme.FontSizeSmall);
			return;
		}

		const std::vector<std::string> tools = {
			Wui::Tr("panel.foliage.tab.palette", "生态散布"),
			Wui::Tr("panel.foliage.tab.erase", "擦除管理"),
			Wui::Tr("panel.foliage.tab.interaction", "风场交互"),
			Wui::Tr("panel.foliage.tab.manage", "资产管理")
		};
		if (Wui::TabBar(ctx, Wui::HashId("foliage.tool.tabs"), { startX, curY, contentW, 28.0f }, tools, m_ToolIdx, theme))
		{
			m_Tool = static_cast<FoliageBrushTool>(m_ToolIdx);
		}
		curY += 34.0f;

		if (!m_StatusFeedback.empty())
		{
			const std::string shownStatus = Wui::EllipsizeMiddleToWidth(ctx, m_StatusFeedback, contentW, theme.FontSizeSmall);
			Wui::Label(ctx, { startX, curY + 2.0f }, shownStatus, theme.TextMuted, theme.FontSizeSmall);
			curY += 22.0f;
		}

		switch (m_Tool)
		{
		case FoliageBrushTool::Paint:
			RenderPaintTab(ctx, startX, curY, contentW, theme, host);
			break;
		case FoliageBrushTool::Erase:
			RenderEraseTab(ctx, startX, curY, contentW, theme, host);
			break;
		case FoliageBrushTool::Interact:
			RenderInteractTab(ctx, startX, curY, contentW, theme, host);
			break;
		case FoliageBrushTool::Settings:
			RenderSettingsTab(ctx, startX, curY, contentW, theme, host);
			break;
		}
	}

	void FoliagePanel::RenderPaintTab(Wui::WuiContext& ctx, float startX, float& curY, float contentW, const Wui::WuiTheme& theme, PanelHost& host)
	{
		const size_t typeCount = m_Foliage ? m_Foliage->GetTypeCount() : 0;
		if (m_ActiveTypeIdx >= static_cast<int>(typeCount))
			m_ActiveTypeIdx = typeCount > 0 ? static_cast<int>(typeCount - 1) : -1;

		Wui::Label(ctx, { startX, curY + 4.0f }, Wui::Tr("panel.foliage.palette.title", "植物图谱与种类列表").c_str(), theme.Accent, theme.FontSizeBody);
		curY += 26.0f;

		const float halfBtnW = (contentW - theme.PadSmall) * 0.5f;
		const float btnH = 24.0f;

		if (Wui::Button(ctx, Wui::HashId("foliage.btn.add"), { startX, curY, halfBtnW, btnH }, Wui::Tr("panel.foliage.palette.add", "添加植物种类"), theme))
		{
			FoliageType newType;
			newType.Name = Wui::Tr("panel.foliage.preset.new_plant", "New Plant") + " " + std::to_string(typeCount + 1);
			newType.Density = 1.0f;
			newType.ScaleMinMax = glm::vec2(0.8f, 1.2f);
			newType.RandomYaw = 360.0f;
			newType.PitchVariation = 5.0f;
			newType.SlopeLimit = glm::vec2(0.0f, 45.0f);
			newType.HeightLimit = glm::vec2(-1000.0f, 1000.0f);
			newType.CullDistance = 150.0f;
			newType.WindMultiplier = 1.0f;
			newType.AlignToNormal = true;
			newType.PaintingActive = true;
			newType.LayerMask = 0xFFFFFFFF;

			m_ActiveTypeIdx = static_cast<int>(m_Foliage->AddType(newType));
			m_CachedTypeIdx = -1;
			m_StatusFeedback = "Added foliage species: " + newType.Name;
			host.MarkDocumentDirty();
		}
		Wui::Tooltip(ctx, { startX, curY, halfBtnW, btnH }, Wui::Tr("panel.foliage.palette.add_tip", "向生态列表中添加新植物种类，并在检视器中配置其网格与参数"));

		const bool canRemove = (typeCount > 0 && m_ActiveTypeIdx >= 0 && m_ActiveTypeIdx < static_cast<int>(typeCount));
		auto removeTheme = theme;
		if (!canRemove)
			removeTheme.Text = theme.TextDisabled;
		if (Wui::Button(ctx, Wui::HashId("foliage.btn.remove"), { startX + halfBtnW + theme.PadSmall, curY, halfBtnW, btnH }, Wui::Tr("panel.foliage.palette.remove", "移除选中种类"), removeTheme) && canRemove)
		{
			const std::string removedName = m_Foliage->GetType(m_ActiveTypeIdx).Name;
			m_Foliage->RemoveType(static_cast<size_t>(m_ActiveTypeIdx));
			if (m_ActiveTypeIdx >= static_cast<int>(m_Foliage->GetTypeCount()))
				m_ActiveTypeIdx = static_cast<int>(m_Foliage->GetTypeCount()) - 1;
			m_CachedTypeIdx = -1;
			m_StatusFeedback = "Removed foliage species: " + removedName;
			host.MarkDocumentDirty();
		}
		Wui::Tooltip(ctx, { startX + halfBtnW + theme.PadSmall, curY, halfBtnW, btnH }, Wui::Tr("panel.foliage.palette.remove_tip", "移除选中的植物种类并清空其在场景中的所有实例"));

		curY += btnH + 4.0f;

		if (Wui::Button(ctx, Wui::HashId("foliage.btn.select_all"), { startX, curY, halfBtnW, btnH }, Wui::Tr("panel.foliage.palette.select_all", "全选参与混合涂抹"), theme))
		{
			for (size_t i = 0; i < typeCount; ++i)
				m_Foliage->GetType(i).PaintingActive = true;
			m_StatusFeedback = Wui::Tr("panel.foliage.status.mixed", "Enabled mixed multi-species scatter mode.");
			host.MarkDocumentDirty();
		}
		Wui::Tooltip(ctx, { startX, curY, halfBtnW, btnH }, Wui::Tr("panel.foliage.palette.select_all_tip", "勾选全部植物，视口笔刷将混合散布多种植物"));

		if (Wui::Button(ctx, Wui::HashId("foliage.btn.select_single"), { startX + halfBtnW + theme.PadSmall, curY, halfBtnW, btnH }, Wui::Tr("panel.foliage.palette.select_single", "仅选中单一涂抹"), theme))
		{
			for (size_t i = 0; i < typeCount; ++i)
				m_Foliage->GetType(i).PaintingActive = (static_cast<int>(i) == m_ActiveTypeIdx);
			m_StatusFeedback = Wui::Tr("panel.foliage.status.single", "Switched to single-species scatter mode.");
			host.MarkDocumentDirty();
		}
		Wui::Tooltip(ctx, { startX + halfBtnW + theme.PadSmall, curY, halfBtnW, btnH }, Wui::Tr("panel.foliage.palette.select_single_tip", "仅当前选中的植物参与笔刷散布，取消其他种类的勾选"));

		curY += btnH + 8.0f;

		if (Wui::Button(ctx, Wui::HashId("foliage.btn.clear_pcg"), { startX, curY, contentW, btnH }, Wui::Tr("panel.foliage.palette.clear_pcg", "清空 PCG 生成实例").c_str(), theme))
		{
			if (m_Foliage)
			{
				const uint32_t cleared = m_Foliage->ClearPCGInstances();
				m_StatusFeedback = "Cleared " + std::to_string(cleared) + " PCG-generated foliage instances.";
				host.MarkDocumentDirty();
			}
		}
		Wui::Tooltip(ctx, { startX, curY, contentW, btnH }, Wui::Tr("panel.foliage.palette.clear_pcg_tip", "仅清除由 PCG 程序化生成的植被，100% 保留手工涂抹植物"));
		curY += btnH + 8.0f;

		const float itemH = 26.0f;
		for (size_t i = 0; i < typeCount; ++i)
		{
			auto& type = m_Foliage->GetType(i);
			const bool isSelected = (m_ActiveTypeIdx == static_cast<int>(i));
			const bool isExpanded = (m_ExpandedTypeIdx == static_cast<int>(i));

			const Wui::WuiRect foldRect { startX, curY + 2.0f, 18.0f, 22.0f };
			auto foldTheme = theme;
			foldTheme.ButtonBg = { 0, 0, 0, 0 };
			foldTheme.Border = { 0, 0, 0, 0 };
			foldTheme.Text = isExpanded ? theme.Accent : theme.TextMuted;
			if (Wui::Button(ctx, Wui::HashId(("foliage.type.fold." + std::to_string(i)).c_str()), foldRect, isExpanded ? "v" : ">", foldTheme))
			{
				m_ExpandedTypeIdx = isExpanded ? -1 : static_cast<int>(i);
				m_ActiveTypeIdx = static_cast<int>(i);
			}

			const Wui::WuiRect chkRect { startX + 20.0f, curY + 2.0f, 20.0f, 22.0f };
			bool active = type.PaintingActive;
			if (Wui::Checkbox(ctx, Wui::HashId(("foliage.type.chk." + std::to_string(i)).c_str()), chkRect, "", active, theme))
			{
				type.PaintingActive = active;
				host.MarkDocumentDirty();
			}
			Wui::Tooltip(ctx, chkRect, "勾选后该种类参与多品类混合笔刷涂抹");

			const float badgeW = 72.0f;
			const float nameBtnX = startX + 44.0f;
			const float nameBtnW = std::max(50.0f, contentW - 44.0f - badgeW - 4.0f);
			const Wui::WuiRect nameRect { nameBtnX, curY + 1.0f, nameBtnW, 24.0f };

			auto nameTheme = theme;
			if (isSelected)
			{
				nameTheme.ButtonBg = theme.ActiveBg;
				nameTheme.Border = theme.Accent;
				nameTheme.Text = theme.Accent;
			}
			if (Wui::Button(ctx, Wui::HashId(("foliage.type.sel." + std::to_string(i)).c_str()), nameRect, type.Name, nameTheme))
			{
				m_ActiveTypeIdx = static_cast<int>(i);
				m_ExpandedTypeIdx = static_cast<int>(i);
			}

			const size_t instCount = m_Foliage->GetInstanceCountByType(i);
			char countBuf[32] = {};
			std::snprintf(countBuf, sizeof(countBuf), "[%zu 实例]", instCount);
			const Wui::WuiRect badgeRect { startX + contentW - badgeW, curY + 1.0f, badgeW, 24.0f };
			Wui::Label(ctx, { badgeRect.X + 4.0f, badgeRect.Y + 5.0f }, countBuf, isSelected ? theme.Accent : theme.TextMuted, theme.FontSizeCaption);

			curY += itemH + 2.0f;

			if (isExpanded)
			{
				const float inspIndent = 12.0f;
				const float inspX = startX + inspIndent;
				const float inspW = contentW - inspIndent;
				const float propLabelW = 115.0f;
				const float propFieldX = inspX + propLabelW;
				const float propFieldW = std::max(60.0f, inspW - propLabelW - 4.0f);
				const float halfFieldW = (propFieldW - theme.PadSmall) * 0.5f;

				if (m_CachedTypeIdx != static_cast<int>(i))
				{
					m_EditName = type.Name;
					m_EditMeshPath = type.MeshAsset.Path.IsValid() ? std::string(StringPool::Get().PathOf(type.MeshAsset.Path)) : "engine/models/foliage/grass_cluster.wmodel";
					m_EditMatPath = type.MaterialAsset.Path.IsValid() ? std::string(StringPool::Get().PathOf(type.MaterialAsset.Path)) : (i == 1 ? "engine/textures/foliage/wild_flower.wtex" : "engine/textures/foliage/grass_tuft.wtex");
					m_CachedTypeIdx = static_cast<int>(i);
				}

				Wui::Label(ctx, { inspX, curY + 4.0f }, Wui::Tr("panel.foliage.prop.name", "种类名称:"), theme.TextMuted, theme.FontSizeSmall);
				if (Wui::TextField(ctx, Wui::HashId(("foliage.insp.name." + std::to_string(i)).c_str()), { propFieldX, curY, propFieldW, 22.0f }, m_EditName, theme))
				{
					type.Name = m_EditName;
					host.MarkDocumentDirty();
				}
				curY += 26.0f;

				Wui::Label(ctx, { inspX, curY + 3.0f }, Wui::Tr("panel.foliage.prop.mesh", "静态网格模型:"), theme.TextMuted, theme.FontSizeSmall);
				const float thumbSize = 22.0f;
				const float thumbPad = 4.0f;
				const Wui::WuiRect meshThumbRect { propFieldX, curY, thumbSize, thumbSize };
				const Wui::WuiRect meshComboRect { propFieldX + thumbSize + thumbPad, curY, propFieldW - thumbSize - thumbPad, 22.0f };

				if (!m_EditMeshPath.empty() && m_EditMeshPath != "(none)")
				{
					Editor::AssetThumbnailRenderer::DrawThumbnail(ctx, meshThumbRect, m_EditMeshPath, AssetCategory::Mesh, theme);
					Wui::HighlightOutline(ctx, meshThumbRect, theme.BorderStrong, 3.0f, 1.0f);
				}
				else
				{
					Wui::PanelBackground(ctx, meshThumbRect, theme.ContentBg, 3.0f);
					Wui::HighlightOutline(ctx, meshThumbRect, theme.Border, 3.0f, 1.0f);
					Wui::Label(ctx, { meshThumbRect.X + thumbSize * 0.5f - 4.0f, meshThumbRect.Y + (thumbSize - 14.0f) * 0.5f }, "+", theme.TextDisabled, 12.0f);
				}
				Wui::Tooltip(ctx, meshThumbRect, m_EditMeshPath.empty() || m_EditMeshPath == "(none)" ? "3D Mesh" : (m_EditMeshPath + " "));
				if (PanelTargets::Action(ctx, "foliage.mesh.thumbnail", meshThumbRect, "Mesh", theme,
					!host.IsReadOnlyMode(), PanelTargets::Id(m_LoadedPath + "/" + std::to_string(m_ActiveTypeIdx) + "/" + m_EditMeshPath), "asset").Activated)
				{
					host.OpenAssetPicker("Mesh", AssetCategory::Mesh, [this, &type, &host](const std::string& picked) {
						type.MeshAsset.Path = picked.empty() ? PathId() : StringPool::Get().InternPath(picked);
						m_EditMeshPath = picked;
						m_StatusFeedback = "Mesh:" + picked;
						host.MarkDocumentDirty();
					});
				}

				const auto& modelAssets = Editor::AssetCatalog::PathsFor(EditorAssetKind::Model);
				std::vector<std::string> meshOptions;
				meshOptions.push_back("(none)");
				auto addUniqueMesh = [&](const std::string& opt) {
					std::string optNorm = (opt.rfind("engine/", 0) == 0) ? opt.substr(7) : opt;
					for (const auto& existing : meshOptions) {
						std::string exNorm = (existing.rfind("engine/", 0) == 0) ? existing.substr(7) : existing;
						if (exNorm == optNorm) return;
					}
					meshOptions.push_back(opt);
				};
				addUniqueMesh("engine/models/foliage/grass_cluster.wmodel");
				addUniqueMesh("engine/models/foliage/wild_flower.wmodel");
				addUniqueMesh("engine/models/foliage/bush_cluster.wmodel");
				addUniqueMesh("engine/models/foliage/fern_cluster.wmodel");
				addUniqueMesh("engine/models/foliage/scatter_pebble.wmodel");
				for (const auto& mp : modelAssets) addUniqueMesh(mp);

				int curMeshIdx = 0;
				if (!m_EditMeshPath.empty())
				{
					std::string normCur = (m_EditMeshPath.rfind("engine/", 0) == 0) ? m_EditMeshPath.substr(7) : m_EditMeshPath;
					for (size_t mi = 0; mi < meshOptions.size(); ++mi) {
						std::string optNorm = (meshOptions[mi].rfind("engine/", 0) == 0) ? meshOptions[mi].substr(7) : meshOptions[mi];
						if (optNorm == normCur) {
							curMeshIdx = static_cast<int>(mi);
							break;
						}
					}
					if (curMeshIdx == 0 && m_EditMeshPath != "(none)")
					{
						meshOptions.push_back(m_EditMeshPath);
						curMeshIdx = static_cast<int>(meshOptions.size() - 1);
					}
				}

				if (Wui::SearchableCombo(ctx, Wui::HashId(("foliage.insp.mesh_combo." + std::to_string(i)).c_str()), meshComboRect, "", meshOptions, curMeshIdx, theme))
				{
					const std::string picked = (curMeshIdx <= 0) ? "" : meshOptions[curMeshIdx];
					type.MeshAsset.Path = picked.empty() ? PathId() : StringPool::Get().InternPath(picked);
					m_EditMeshPath = picked;
					m_StatusFeedback = "Mesh:" + picked;
					host.MarkDocumentDirty();
				}
				curY += 26.0f;

				Wui::Label(ctx, { inspX, curY + 3.0f }, Wui::Tr("panel.foliage.prop.material", "覆写材质:"), theme.TextMuted, theme.FontSizeSmall);
				const Wui::WuiRect matThumbRect { propFieldX, curY, thumbSize, thumbSize };
				const Wui::WuiRect matComboRect { propFieldX + thumbSize + thumbPad, curY, propFieldW - thumbSize - thumbPad, 22.0f };

				if (!m_EditMatPath.empty() && m_EditMatPath != "(none)")
				{
					Editor::AssetThumbnailRenderer::DrawThumbnail(ctx, matThumbRect, m_EditMatPath, AssetCategory::Unknown, theme);
					Wui::HighlightOutline(ctx, matThumbRect, theme.BorderStrong, 3.0f, 1.0f);
				}
				else
				{
					Wui::PanelBackground(ctx, matThumbRect, theme.ContentBg, 3.0f);
					Wui::HighlightOutline(ctx, matThumbRect, theme.Border, 3.0f, 1.0f);
					Wui::Label(ctx, { matThumbRect.X + thumbSize * 0.5f - 4.0f, matThumbRect.Y + (thumbSize - 14.0f) * 0.5f }, "+", theme.TextDisabled, 12.0f);
				}
				Wui::Tooltip(ctx, matThumbRect, m_EditMatPath.empty() || m_EditMatPath == "(none)" ? "Select foliage material" : (m_EditMatPath + " "));
				if (PanelTargets::Action(ctx, "foliage.material.thumbnail", matThumbRect, "Material", theme,
					!host.IsReadOnlyMode(), PanelTargets::Id(m_LoadedPath + "/" + std::to_string(m_ActiveTypeIdx) + "/" + m_EditMatPath), "asset").Activated)
				{
					host.OpenAssetPicker("Select a foliage material or texture", AssetCategory::Material, [this, &type, &host](const std::string& picked) {
						type.MaterialAsset.Path = picked.empty() ? PathId() : StringPool::Get().InternPath(picked);
						m_EditMatPath = picked;
						m_StatusFeedback = "Selected foliage material: " + picked;
						host.MarkDocumentDirty();
					});
				}

				const auto& texAssets = Editor::AssetCatalog::PathsFor(EditorAssetKind::TextureAsset);
				const auto& matAssets = Editor::AssetCatalog::PathsFor(EditorAssetKind::Material);
				std::vector<std::string> matOptions;
				matOptions.push_back("(none)");
				auto addUniqueMat = [&](const std::string& opt) {
					std::string optNorm = (opt.rfind("engine/", 0) == 0) ? opt.substr(7) : opt;
					for (const auto& existing : matOptions) {
						std::string exNorm = (existing.rfind("engine/", 0) == 0) ? existing.substr(7) : existing;
						if (exNorm == optNorm) return;
					}
					matOptions.push_back(opt);
				};
				addUniqueMat("engine/textures/foliage/grass_tuft.wtex");
				addUniqueMat("engine/textures/foliage/wild_flower.wtex");
				addUniqueMat("engine/textures/foliage/bush_leaves.wtex");
				addUniqueMat("engine/textures/foliage/fern_fronds.wtex");
				addUniqueMat("engine/materials/foliage/grass_tuft.wmat");
				addUniqueMat("engine/materials/foliage/wild_flower.wmat");
				addUniqueMat("engine/materials/foliage/bush_leaves.wmat");
				addUniqueMat("engine/materials/foliage/fern_fronds.wmat");
				addUniqueMat("engine/textures/terrain/grass_albedo.wtex");
				addUniqueMat("engine/textures/terrain/rock_albedo.wtex");
				for (const auto& tp : texAssets) addUniqueMat(tp);
				for (const auto& mp : matAssets) addUniqueMat(mp);

				int curMatIdx = 0;
				if (!m_EditMatPath.empty())
				{
					std::string normCur = (m_EditMatPath.rfind("engine/", 0) == 0) ? m_EditMatPath.substr(7) : m_EditMatPath;
					for (size_t mi = 0; mi < matOptions.size(); ++mi) {
						std::string optNorm = (matOptions[mi].rfind("engine/", 0) == 0) ? matOptions[mi].substr(7) : matOptions[mi];
						if (optNorm == normCur) {
							curMatIdx = static_cast<int>(mi);
							break;
						}
					}
					if (curMatIdx == 0 && m_EditMatPath != "(none)")
					{
						matOptions.push_back(m_EditMatPath);
						curMatIdx = static_cast<int>(matOptions.size() - 1);
					}
				}

				if (Wui::SearchableCombo(ctx, Wui::HashId(("foliage.insp.mat_combo." + std::to_string(i)).c_str()), matComboRect, "", matOptions, curMatIdx, theme))
				{
					const std::string picked = (curMatIdx <= 0) ? "" : matOptions[curMatIdx];
					type.MaterialAsset.Path = picked.empty() ? PathId() : StringPool::Get().InternPath(picked);
					m_EditMatPath = picked;
					m_StatusFeedback = "Selected foliage material: " + picked;
					host.MarkDocumentDirty();
				}
				curY += 26.0f;

				Wui::Label(ctx, { inspX, curY + 4.0f }, Wui::Tr("panel.foliage.prop.density", "散布密度权重:"), theme.TextMuted, theme.FontSizeSmall);
				if (Wui::DragFloat(ctx, Wui::HashId(("foliage.insp.dens." + std::to_string(i)).c_str()), { propFieldX, curY, propFieldW, 22.0f }, type.Density, 0.1f, 0.1f, 10.0f, theme))
				{
					host.MarkDocumentDirty();
				}
				curY += 26.0f;

				Wui::Label(ctx, { inspX, curY + 4.0f }, Wui::Tr("panel.foliage.prop.scale", "缩放变化范围:"), theme.TextMuted, theme.FontSizeSmall);
				if (Wui::DragFloat(ctx, Wui::HashId(("foliage.insp.smin." + std::to_string(i)).c_str()), { propFieldX, curY, halfFieldW, 22.0f }, type.ScaleMinMax.x, 0.05f, 0.1f, 5.0f, theme))
				{
					if (type.ScaleMinMax.x > type.ScaleMinMax.y) type.ScaleMinMax.y = type.ScaleMinMax.x;
					host.MarkDocumentDirty();
				}
				if (Wui::DragFloat(ctx, Wui::HashId(("foliage.insp.smax." + std::to_string(i)).c_str()), { propFieldX + halfFieldW + theme.PadSmall, curY, halfFieldW, 22.0f }, type.ScaleMinMax.y, 0.05f, 0.1f, 5.0f, theme))
				{
					if (type.ScaleMinMax.y < type.ScaleMinMax.x) type.ScaleMinMax.x = type.ScaleMinMax.y;
					host.MarkDocumentDirty();
				}
				curY += 26.0f;

				Wui::Label(ctx, { inspX, curY + 4.0f }, Wui::Tr("panel.foliage.prop.yaw", "旋转偏角与法线对齐:"), theme.TextMuted, theme.FontSizeSmall);
				if (Wui::DragFloat(ctx, Wui::HashId(("foliage.insp.yaw." + std::to_string(i)).c_str()), { propFieldX, curY, halfFieldW, 22.0f }, type.RandomYaw, 5.0f, 0.0f, 360.0f, theme))
				{
					host.MarkDocumentDirty();
				}
				bool alignNorm = type.AlignToNormal;
				if (Wui::Checkbox(ctx, Wui::HashId(("foliage.insp.anorm." + std::to_string(i)).c_str()), { propFieldX + halfFieldW + theme.PadSmall, curY, halfFieldW, 22.0f }, Wui::Tr("panel.foliage.prop.align_normal", "贴合法线"), alignNorm, theme))
				{
					type.AlignToNormal = alignNorm;
					host.MarkDocumentDirty();
				}
				curY += 26.0f;

				Wui::Label(ctx, { inspX, curY + 4.0f }, Wui::Tr("panel.foliage.prop.slope", "最大允许坡度 (°):"), theme.TextMuted, theme.FontSizeSmall);
				if (Wui::DragFloat(ctx, Wui::HashId(("foliage.insp.slope." + std::to_string(i)).c_str()), { propFieldX, curY, propFieldW, 22.0f }, type.SlopeLimit.y, 1.0f, 0.0f, 90.0f, theme))
				{
					host.MarkDocumentDirty();
				}
				curY += 26.0f;

				Wui::Label(ctx, { inspX, curY + 4.0f }, Wui::Tr("panel.foliage.prop.terrain_filter", "地形层权重过滤 (Splatmap):").c_str(), theme.Accent, theme.FontSizeSmall);
				Wui::Tooltip(ctx, { inspX, curY, inspW, 22.0f }, Wui::Tr("panel.foliage.prop.terrain_filter_tip", "按笔刷处地形 Splatmap 权重过滤：仅在勾选层权重 >= 25% 的区域散布"));
				curY += 22.0f;

				Ref<Scene> activeScene = host.GetActiveScene();
				std::shared_ptr<TerrainData> curTerrain = nullptr;
				if (activeScene)
				{
					for (auto [handle, comp] : std::as_const(*activeScene).GetRegistry().view<TerrainComponent>().each())
					{
						curTerrain = TerrainRenderer::GetOrCreateTerrainData(comp.TerrainAsset, comp.CellSize, comp.HeightScale);
						break;
					}
				}

				const uint32_t totalLayers = curTerrain ? curTerrain->GetLayerCount() : 4;
				const float layerChkHalfW = (inspW - theme.PadSmall) * 0.5f;
				for (uint32_t l = 0; l < totalLayers; ++l)
				{
					const int row = static_cast<int>(l / 2);
					const int col = static_cast<int>(l % 2);
					const Wui::WuiRect chkR {
						inspX + static_cast<float>(col) * (layerChkHalfW + theme.PadSmall),
						curY + static_cast<float>(row) * 24.0f,
						layerChkHalfW, 22.0f
					};
					bool layerAllowed = (type.LayerMask & (1u << l)) != 0;
					std::string lName;
					if (curTerrain && l < curTerrain->GetLayerCount())
						lName = curTerrain->GetLayer(l).Name;
					if (lName.empty())
					{
						static const char* defNames[4] = { "草地", "泥土", "岩石", "河砂" };
						lName = (l < 4) ? defNames[l] : ("图层 " + std::to_string(l + 1));
					}
					else if (lName.find(':') != std::string::npos)
					{
						lName = lName.substr(lName.find(':') + 1);
					}
					if (Wui::Checkbox(ctx, Wui::HashId(("foliage.insp.lmask." + std::to_string(i) + "." + std::to_string(l)).c_str()),
						chkR, lName, layerAllowed, theme))
					{
						if (layerAllowed)
							type.LayerMask |= (1u << l);
						else
							type.LayerMask &= ~(1u << l);
						host.MarkDocumentDirty();
					}
				}
				const int totalLMaskRows = static_cast<int>((totalLayers + 1) / 2);
				curY += static_cast<float>(totalLMaskRows) * 24.0f + 4.0f;

				Wui::Label(ctx, { inspX, curY + 4.0f }, Wui::Tr("panel.foliage.prop.cull_wind", "视距剔除与风力感应:"), theme.TextMuted, theme.FontSizeSmall);
				if (Wui::DragFloat(ctx, Wui::HashId(("foliage.insp.cull." + std::to_string(i)).c_str()), { propFieldX, curY, halfFieldW, 22.0f }, type.CullDistance, 5.0f, 20.0f, 500.0f, theme))
				{
					host.MarkDocumentDirty();
				}
				if (Wui::DragFloat(ctx, Wui::HashId(("foliage.insp.wind." + std::to_string(i)).c_str()), { propFieldX + halfFieldW + theme.PadSmall, curY, halfFieldW, 22.0f }, type.WindMultiplier, 0.1f, 0.0f, 3.0f, theme))
				{
					host.MarkDocumentDirty();
				}
				curY += 28.0f;

				Wui::Label(ctx, { inspX, curY + 4.0f }, Wui::Tr("panel.foliage.prop.stiff_recov", "弯曲刚度与回弹阻尼:"), theme.TextMuted, theme.FontSizeSmall);
				if (Wui::DragFloat(ctx, Wui::HashId(("foliage.insp.stiff." + std::to_string(i)).c_str()), { propFieldX, curY, halfFieldW, 22.0f }, type.BendingStiffness, 0.1f, 0.0f, 5.0f, theme))
				{
					host.MarkDocumentDirty();
				}
				if (Wui::DragFloat(ctx, Wui::HashId(("foliage.insp.recov." + std::to_string(i)).c_str()), { propFieldX + halfFieldW + theme.PadSmall, curY, halfFieldW, 22.0f }, type.BendingRecovery, 0.2f, 0.5f, 20.0f, theme))
				{
					host.MarkDocumentDirty();
				}
				curY += 26.0f;

				bool enablePhys = type.EnablePhysicalInteraction;
				if (Wui::Checkbox(ctx, Wui::HashId(("foliage.insp.phys." + std::to_string(i)).c_str()), { propFieldX, curY, propFieldW, 20.0f }, Wui::Tr("panel.foliage.prop.phys_bending", "启用物理实体推挤弯曲交互"), enablePhys, theme))
				{
					type.EnablePhysicalInteraction = enablePhys;
					host.MarkDocumentDirty();
				}
				curY += 26.0f;

				if (Wui::Button(ctx, Wui::HashId(("foliage.insp.clear_inst." + std::to_string(i)).c_str()), { propFieldX, curY, halfFieldW, 24.0f }, Wui::Tr("panel.foliage.prop.clear_species", "清空此种类全部实例"), theme))
				{
					m_Foliage->EraseFoliage(glm::vec3(0.0f), 100000.0f, static_cast<int32_t>(i));
					m_StatusFeedback = "Cleared species [" + type.Name + "] from the scene.";
					host.MarkDocumentDirty();
				}
				if (Wui::Button(ctx, Wui::HashId(("foliage.insp.del_type." + std::to_string(i)).c_str()), { propFieldX + halfFieldW + theme.PadSmall, curY, halfFieldW, 24.0f }, Wui::Tr("panel.foliage.prop.delete_species", "删除此植物种类"), theme))
				{
					const std::string delName = type.Name;
					m_Foliage->RemoveType(i);
					m_ExpandedTypeIdx = -1;
					if (m_ActiveTypeIdx >= static_cast<int>(m_Foliage->GetTypeCount()))
						m_ActiveTypeIdx = static_cast<int>(m_Foliage->GetTypeCount()) - 1;
					m_CachedTypeIdx = -1;
					m_StatusFeedback = "Deleted foliage type: " + delName;
					host.MarkDocumentDirty();
					break;
				}
				curY += 32.0f;
			}
		}

		if (typeCount == 0)
		{
			Wui::Label(ctx, { startX + 8.0f, curY + 4.0f }, Wui::Tr("panel.foliage.palette.empty", "生态植物列表为空。点击 [+ 添加植物种类] 开始配置。").c_str(), theme.TextMuted, theme.FontSizeSmall);
			curY += 28.0f;
		}

		curY += 4.0f;

		Wui::Label(ctx, { startX, curY + 4.0f }, Wui::Tr("panel.foliage.brush.title", "视口散布笔刷控制").c_str(), theme.Accent, theme.FontSizeBody);
		curY += 26.0f;

		const float brushLabelW = 105.0f;
		Wui::Label(ctx, { startX, curY + 4.0f }, Wui::Tr("panel.foliage.brush.radius", "笔刷半径 (m):"), theme.Text, theme.FontSizeSmall);
		Wui::DragFloat(ctx, Wui::HashId("foliage.brush.radius"), { startX + brushLabelW, curY, contentW - brushLabelW, 22.0f }, m_BrushRadius, 0.5f, 0.5f, 100.0f, theme);
		Wui::Tooltip(ctx, { startX + brushLabelW, curY, contentW - brushLabelW, 22.0f }, Wui::Tr("panel.foliage.brush.radius_tip", "视口散布/擦除环半径 (快捷键: [ 减小 / ] 增大)"));
		curY += 28.0f;

		Wui::Label(ctx, { startX, curY + 4.0f }, Wui::Tr("panel.foliage.brush.density", "总体散布密度:"), theme.Text, theme.FontSizeSmall);
		Wui::DragFloat(ctx, Wui::HashId("foliage.brush.density"), { startX + brushLabelW, curY, contentW - brushLabelW, 22.0f }, m_BrushDensity, 0.1f, 0.1f, 10.0f, theme);
		Wui::Tooltip(ctx, { startX + brushLabelW, curY, contentW - brushLabelW, 22.0f }, Wui::Tr("panel.foliage.brush.density_tip", "单位面积内的预期实例密度 (快捷键: Shift+[ 减小 / Shift+] 增大)"));
		curY += 28.0f;

		const std::vector<size_t> activePaintTypes = GetActivePaintingTypes();
		char modeDesc[128] = {};
		if (activePaintTypes.size() > 1)
		{
			std::snprintf(modeDesc, sizeof(modeDesc), "%s: %zu",
				Wui::Tr("panel.foliage.brush.multi_count", "多选混合种类数").c_str(), activePaintTypes.size());
			Wui::Label(ctx, { startX, curY + 2.0f }, modeDesc, theme.Success, theme.FontSizeSmall);
		}
		else if (activePaintTypes.size() == 1)
		{
			const std::string spName = (activePaintTypes[0] < typeCount) ? m_Foliage->GetType(activePaintTypes[0]).Name : "Unnamed";
			const std::string descStr = Wui::TrFormat("panel.foliage.brush.single_mode", "散布模式: 单一种类 [{species}]", {{"species", spName}});
			Wui::Label(ctx, { startX, curY + 2.0f }, descStr.c_str(), theme.Text, theme.FontSizeSmall);
		}
		else
		{
			Wui::Label(ctx, { startX, curY + 2.0f }, Wui::Tr("panel.foliage.brush.no_species", "未勾选任何散布植物种类").c_str(), theme.Warning, theme.FontSizeSmall);
		}
		curY += 28.0f;
		Wui::Label(ctx, { startX, curY + 4.0f }, Wui::Tr("panel.foliage.batch.title", "地貌贴合与批量操作").c_str(), theme.Accent, theme.FontSizeBody);
		curY += 26.0f;

		const float halfW = (contentW - theme.PadSmall) * 0.5f;

		if (Wui::Button(ctx, Wui::HashId("foliage.btn.realign"), { startX, curY, halfW, 28.0f }, Wui::Tr("panel.foliage.batch.realign", "重新投影贴合地形"), theme))
		{
			Ref<Scene> activeScene = host.GetActiveScene();
			std::shared_ptr<TerrainData> terrain = nullptr;
			glm::mat4 terrainWorld { 1.0f };
			if (activeScene)
			{
				for (auto [handle, comp] : std::as_const(*activeScene).GetRegistry().view<TerrainComponent>().each())
				{
					Entity e(activeScene.get(), handle);
					if (e.HasComponent<TransformComponent>())
					{
						terrainWorld = e.GetComponent<TransformComponent>().GetLocalMatrix();
						if (e.HasComponent<WorldTransformComponent>())
							terrainWorld = e.GetComponent<WorldTransformComponent>().Matrix;
					}
					terrain = TerrainRenderer::GetOrCreateTerrainData(comp.TerrainAsset, comp.CellSize, comp.HeightScale);
					break;
				}
			}

			if (terrain && m_Foliage)
			{
				m_Foliage->RealignToTerrain(terrain.get(), terrainWorld);
				m_StatusFeedback = "Terrain reprojection complete: " + std::to_string(m_Foliage->GetTotalInstanceCount()) + " foliage instances re-aligned to the terrain normal.";
				host.MarkDocumentDirty();
			}
			else
			{
				m_StatusFeedback = "(TerrainComponent),.";
			}
		}
		Wui::Tooltip(ctx, { startX, curY, halfW, 28.0f }, Wui::Tr("panel.foliage.batch.realign_tip", "在雕刻地形后，将全场景植被实例重新投影贴合到最新的地形表面高度与法线上").c_str());

		if (Wui::Button(ctx, Wui::HashId("foliage.btn.clear_type"), { startX + halfW + theme.PadSmall, curY, halfW, 28.0f }, Wui::Tr("panel.foliage.batch.clear_active", "清除当前种类实例"), theme))
		{
			if (m_Foliage && m_ActiveTypeIdx >= 0 && static_cast<size_t>(m_ActiveTypeIdx) < typeCount)
			{
				const std::string typeName = m_Foliage->GetType(m_ActiveTypeIdx).Name;
				m_Foliage->EraseFoliage(glm::vec3(0.0f), 100000.0f, static_cast<int32_t>(m_ActiveTypeIdx));
				m_StatusFeedback = "Cleared species [" + typeName + "] from the scene.";
				host.MarkDocumentDirty();
			}
		}
		curY += 32.0f;

		if (Wui::Button(ctx, Wui::HashId("foliage.btn.clear_all"), { startX, curY, halfW, 28.0f }, Wui::Tr("panel.foliage.batch.clear_all", "清空全场景植被"), theme))
		{
			if (m_Foliage)
			{
				m_Foliage->Clear();
				m_StatusFeedback = Wui::Tr("panel.foliage.status.cleared_all", "Cleared all foliage instances in the scene.");
				host.MarkDocumentDirty();
			}
		}

		if (Wui::Button(ctx, Wui::HashId("foliage.btn.save_asset"), { startX + halfW + theme.PadSmall, curY, halfW, 28.0f }, Wui::Tr("panel.foliage.batch.save", "保存植被资产"), theme))
		{
			SaveCurrentFoliage();
			host.MarkDocumentDirty();
		}
		curY += 34.0f;

		Wui::Label(ctx, { startX, curY + 4.0f }, Wui::Tr("panel.foliage.wind.title", "局域动态风场与交互").c_str(), theme.Accent, theme.FontSizeBody);
		curY += 26.0f;

		const size_t localWindCount = FoliageRenderer::GetLocalWindCount();
		char windInfo[128] = {};
		std::snprintf(windInfo, sizeof(windInfo), "%s: %zu / %zu", Wui::Tr("panel.foliage.wind.active_count", "活跃局域风源").c_str(), localWindCount, kMaxLocalWinds);
		Wui::Label(ctx, { startX, curY + 2.0f }, windInfo, localWindCount > 0 ? theme.Success : theme.TextMuted, theme.FontSizeSmall);
		curY += 24.0f;

		if (Wui::Button(ctx, Wui::HashId("foliage.btn.test_impulse"), { startX, curY, halfW, 28.0f }, Wui::Tr("panel.foliage.wind.radial", "触发径向冲击波"), theme))
		{
			FoliageInteractionSystem::TriggerImpulse(glm::vec3(0.0f, 0.0f, 0.0f), 18.0f, 4.5f, 3.5f);
			FoliageRenderer::AddLocalWind(glm::vec3(0.0f, 0.0f, 0.0f), 18.0f, 4.5f, 3.5f, 1.2f, LocalWindType::Radial, glm::vec3(0.0f, 1.0f, 0.0f));
			m_StatusFeedback = Wui::Tr("panel.foliage.status.radial_triggered", "Triggered local radial shockwave (radius 18m, strength 4.5).");
		}
		Wui::Tooltip(ctx, { startX, curY, halfW, 28.0f }, Wui::Tr("panel.foliage.wind.radial_tip", "触发球形冲击波以观察植被径向弯曲与阻尼回弹").c_str());

		if (Wui::Button(ctx, Wui::HashId("foliage.btn.test_vortex"), { startX + halfW + theme.PadSmall, curY, halfW, 28.0f }, Wui::Tr("panel.foliage.wind.vortex", "触发旋涡风场"), theme))
		{
			FoliageRenderer::AddLocalWind(glm::vec3(0.0f, 0.0f, 0.0f), 15.0f, 3.8f, 5.0f, 1.5f, LocalWindType::Vortex, glm::vec3(0.0f, 1.0f, 0.0f));
			m_StatusFeedback = Wui::Tr("panel.foliage.status.vortex_triggered", "Triggered local vortex wind field (radius 15m, strength 3.8).");
		}
		Wui::Tooltip(ctx, { startX + halfW + theme.PadSmall, curY, halfW, 28.0f }, Wui::Tr("panel.foliage.wind.vortex_tip", "触发切向旋涡风场以观察植被螺旋扭曲动态").c_str());
		curY += 32.0f;

		if (Wui::Button(ctx, Wui::HashId("foliage.btn.clear_winds"), { startX, curY, contentW, 24.0f }, Wui::Tr("panel.foliage.wind.clear", "清空所有测试风源"), theme))
		{
			FoliageRenderer::ClearLocalWinds();
			m_StatusFeedback = Wui::Tr("panel.foliage.status.winds_cleared", "Cleared all test wind sources.");
		}
		curY += 32.0f;
	}


	void FoliagePanel::RenderInteractTab(Wui::WuiContext& ctx, float startX, float& curY, float contentW, const Wui::WuiTheme& theme, PanelHost& host)
	{
		Wui::Label(ctx, { startX, curY + 4.0f }, Wui::Tr("panel.foliage.interact.title", "物理推挤碰撞弯曲测试").c_str(), theme.Accent, theme.FontSizeBody);
		curY += 26.0f;

		Wui::Label(ctx, { startX, curY + 4.0f }, Wui::Tr("panel.foliage.interact.radius", "推挤作用半径 (m):").c_str(), theme.Text, theme.FontSizeSmall);
		Wui::DragFloat(ctx, Wui::HashId("foliage.interact.radius"), { startX + 130.0f, curY, contentW - 130.0f, 22.0f }, m_InteractRadius, 0.5f, 0.5f, 50.0f, theme);
		curY += 28.0f;

		Wui::Label(ctx, { startX, curY + 4.0f }, Wui::Tr("panel.foliage.interact.strength", "推挤冲击强度:").c_str(), theme.Text, theme.FontSizeSmall);
		Wui::DragFloat(ctx, Wui::HashId("foliage.interact.strength"), { startX + 130.0f, curY, contentW - 130.0f, 22.0f }, m_InteractStrength, 0.1f, 0.1f, 10.0f, theme);
		curY += 28.0f;

		const float halfW = (contentW - theme.PadSmall) * 0.5f;
		if (Wui::Button(ctx, Wui::HashId("foliage.interact.btn_radial"), { startX, curY, halfW, 26.0f }, Wui::Tr("panel.foliage.wind.radial", "触发径向冲击波"), theme))
		{
			FoliageInteractionSystem::TriggerImpulse(glm::vec3(0.0f, 0.0f, 0.0f), m_InteractRadius * 3.0f, m_InteractStrength * 2.0f, 3.5f);
			FoliageRenderer::AddLocalWind(glm::vec3(0.0f, 0.0f, 0.0f), m_InteractRadius * 3.0f, m_InteractStrength * 2.0f, 3.5f, 1.2f, LocalWindType::Radial, glm::vec3(0.0f, 1.0f, 0.0f));
			m_StatusFeedback = Wui::Tr("panel.foliage.status.interact_radial", "Triggered physical interaction shockwave (FoliageInteractionSystem).");
		}
		if (Wui::Button(ctx, Wui::HashId("foliage.interact.btn_vortex"), { startX + halfW + theme.PadSmall, curY, halfW, 26.0f }, Wui::Tr("panel.foliage.wind.vortex", "触发旋涡风场"), theme))
		{
			FoliageInteractionSystem::TriggerImpulse(glm::vec3(0.0f, 0.0f, 0.0f), m_InteractRadius * 2.5f, m_InteractStrength * 1.8f, 5.0f);
			FoliageRenderer::AddLocalWind(glm::vec3(0.0f, 0.0f, 0.0f), m_InteractRadius * 2.5f, m_InteractStrength * 1.8f, 5.0f, 1.5f, LocalWindType::Vortex, glm::vec3(0.0f, 1.0f, 0.0f));
			m_StatusFeedback = Wui::Tr("panel.foliage.status.interact_vortex", "Triggered physical interaction vortex (FoliageInteractionSystem).");
		}
		curY += 32.0f;

		if (Wui::Button(ctx, Wui::HashId("foliage.interact.btn_clear"), { startX, curY, contentW, 24.0f }, Wui::Tr("panel.foliage.wind.clear", "清空所有测试风源"), theme))
		{
			FoliageRenderer::ClearLocalWinds();
			m_StatusFeedback = Wui::Tr("panel.foliage.status.interact_cleared", "Cleared all test interaction wind fields.");
		}
		curY += 32.0f;

		Wui::Label(ctx, { startX, curY + 4.0f }, Wui::Tr("panel.foliage.interact.pushers", "场景动态推挤实体列表:").c_str(), theme.Accent, theme.FontSizeSmall);
		curY += 24.0f;

		auto activeScene = host.GetActiveScene();
		if (activeScene)
		{
			auto view = activeScene->GetRegistry().view<TransformComponent, FoliageInteractionComponent>();
			if (view.begin() == view.end())
			{
				Wui::Label(ctx, { startX + 8.0f, curY }, Wui::Tr("panel.foliage.interact.no_pushers", "场景中暂无挂载 FoliageInteractionComponent 的推挤实体。").c_str(), theme.TextMuted, theme.FontSizeSmall);
				curY += 22.0f;
			}
			else
			{
				for (auto entity : view)
				{
					auto& [tc, fic] = view.get<TransformComponent, FoliageInteractionComponent>(entity);
					std::string tag = "Entity";
					if (const auto* tagComp = activeScene->GetRegistry().try_get<TagComponent>(entity))
						tag = StringPool::Get().NameOf(tagComp->Tag);

					const Wui::WuiRect itemRect { startX, curY, contentW, 46.0f };
					Wui::PanelBackground(ctx, itemRect, Wui::WuiColor { 0.12f, 0.16f, 0.20f, 0.85f }, 4.0f);
					Wui::HighlightOutline(ctx, itemRect, Wui::WuiColor { 0.20f, 0.80f, 0.70f, 0.40f }, 4.0f, 1.0f);

					char l1[128], l2[128];
					std::snprintf(l1, sizeof(l1), "%s: %s", Wui::Tr("panel.foliage.interact.entity", "实体").c_str(), tag.c_str());
					std::snprintf(l2, sizeof(l2), "%s: %.1fm | %s: %.1f | %s: %.1f/s",
						Wui::Tr("panel.foliage.interact.radius_short", "半径").c_str(), fic.PushRadius,
						Wui::Tr("panel.foliage.interact.strength_short", "强度").c_str(), fic.PushStrength,
						Wui::Tr("panel.foliage.interact.speed_short", "恢复").c_str(), fic.RecoverySpeed);
					Wui::Label(ctx, { startX + 8.0f, curY + 4.0f }, l1, theme.Text, theme.FontSizeSmall);
					Wui::Label(ctx, { startX + 8.0f, curY + 24.0f }, l2, theme.TextMuted, theme.FontSizeSmall);
					curY += 52.0f;
				}
			}
		}
	}

	void FoliagePanel::RenderEraseTab(Wui::WuiContext& ctx, float startX, float& curY, float contentW, const Wui::WuiTheme& theme, PanelHost& host)
	{
		Wui::Label(ctx, { startX, curY + 4.0f }, Wui::Tr("panel.foliage.erase.title", "植被橡皮擦除设置").c_str(), theme.Accent, theme.FontSizeBody);
		curY += 26.0f;

		Wui::Label(ctx, { startX, curY + 4.0f }, Wui::Tr("panel.foliage.erase.radius", "擦除笔刷半径 (m):").c_str(), theme.Text, theme.FontSizeSmall);
		Wui::DragFloat(ctx, Wui::HashId("foliage.erase.radius"), { startX + 90.0f, curY, contentW - 90.0f, 22.0f }, m_BrushRadius, 0.5f, 0.5f, 100.0f, theme);
		curY += 28.0f;

		Wui::Label(ctx, { startX, curY + 4.0f }, Wui::Tr("panel.foliage.erase.target", "擦除目标种类:").c_str(), theme.Text, theme.FontSizeSmall);
		curY += 22.0f;

		const float halfW = (contentW - theme.PadSmall) * 0.5f;
		const bool isAll = (m_EraseTarget == FoliageEraseTarget::AllSpecies);

		auto allTheme = theme;
		if (isAll) { allTheme.ButtonBg = theme.ActiveBg; allTheme.Border = theme.Accent; allTheme.Text = theme.Accent; }
		if (Wui::Button(ctx, Wui::HashId("foliage.erase.target_all"), { startX, curY, halfW, 26.0f }, Wui::Tr("panel.foliage.erase.all", "擦除所有植物").c_str(), allTheme))
		{
			m_EraseTarget = FoliageEraseTarget::AllSpecies;
		}

		auto singleTheme = theme;
		if (!isAll) { singleTheme.ButtonBg = theme.ActiveBg; singleTheme.Border = theme.Accent; singleTheme.Text = theme.Accent; }
		if (Wui::Button(ctx, Wui::HashId("foliage.erase.target_single"), { startX + halfW + theme.PadSmall, curY, halfW, 26.0f }, Wui::Tr("panel.foliage.erase.selected", "仅擦除选中种类").c_str(), singleTheme))
		{
			m_EraseTarget = FoliageEraseTarget::ActiveTypeOnly;
		}
		curY += 32.0f;

		Wui::Label(ctx, { startX, curY }, Wui::Tr("panel.foliage.erase.controls", "视口快捷交互:").c_str(), theme.Text, theme.FontSizeSmall);
		curY += 20.0f;
		Wui::Label(ctx, { startX + 8.0f, curY }, Wui::Tr("panel.foliage.erase.tip1", "操作提示: 激活擦除工具后，按住 Shift 在视口左键拖动即可擦除").c_str(), theme.TextMuted, theme.FontSizeSmall);
		curY += 18.0f;
		Wui::Label(ctx, { startX + 8.0f, curY }, Wui::Tr("panel.foliage.erase.tip2", "快捷键: [ / ] 快速调节擦除笔刷半径，Shift + [ / ] 调节衰减").c_str(), theme.TextMuted, theme.FontSizeSmall);
		curY += 28.0f;

		if (Wui::Button(ctx, Wui::HashId("foliage.erase.btn_clear_active"), { startX, curY, halfW, 28.0f }, Wui::Tr("panel.foliage.batch.clear_active", "清除当前种类实例"), theme))
		{
			if (m_Foliage && m_ActiveTypeIdx >= 0 && static_cast<size_t>(m_ActiveTypeIdx) < m_Foliage->GetTypeCount())
			{
				m_Foliage->EraseFoliage(glm::vec3(0.0f), 100000.0f, static_cast<int32_t>(m_ActiveTypeIdx));
				m_StatusFeedback = Wui::Tr("panel.foliage.status.cleared_species", "Cleared all instances of the selected species.");
				host.MarkDocumentDirty();
			}
		}

		if (Wui::Button(ctx, Wui::HashId("foliage.erase.btn_clear_all"), { startX + halfW + theme.PadSmall, curY, halfW, 28.0f }, Wui::Tr("panel.foliage.batch.clear_all", "清空全场景植被").c_str(), theme))
		{
			if (m_Foliage)
			{
				m_Foliage->Clear();
				m_StatusFeedback = Wui::Tr("panel.foliage.status.cleared_all", "Cleared all foliage instances in the scene.");
				host.MarkDocumentDirty();
			}
		}
		curY += 34.0f;

		if (Wui::Button(ctx, Wui::HashId("foliage.erase.btn_clear_pcg"), { startX, curY, contentW, 28.0f }, Wui::Tr("panel.foliage.palette.clear_pcg", "清空 PCG 生成实例").c_str(), theme))
		{
			if (m_Foliage)
			{
				const uint32_t cleared = m_Foliage->ClearPCGInstances();
				m_StatusFeedback = "Cleared " + std::to_string(cleared) + " PCG-generated foliage instances.";
				host.MarkDocumentDirty();
			}
		}
		Wui::Tooltip(ctx, { startX, curY, contentW, 28.0f }, Wui::Tr("panel.foliage.palette.clear_pcg_tip", "仅清除由 PCG 程序化生成的植被，100% 保留手工涂抹植物").c_str());
		curY += 34.0f;
	}

	void FoliagePanel::RenderSettingsTab(Wui::WuiContext& ctx, float startX, float& curY, float contentW, const Wui::WuiTheme& theme, PanelHost& host)
	{
		Wui::Label(ctx, { startX, curY + 4.0f }, Wui::Tr("panel.foliage.settings.title", "植被全局组件与风场参数").c_str(), theme.Accent, theme.FontSizeBody);
		curY += 26.0f;

		if (!m_BoundEntity.IsValid() || !m_BoundEntity.HasComponent<FoliageComponent>())
		{
			Wui::Label(ctx, { startX, curY + 4.0f }, Wui::Tr("panel.foliage.settings.no_entity", "当前活动场景中未找到挂载 FoliageComponent 的实体。").c_str(), theme.Warning, theme.FontSizeSmall);
			curY += 26.0f;
			return;
		}

		auto& comp = m_BoundEntity.GetComponent<FoliageComponent>();
		const float setLabelW = 145.0f;
		const float setFieldX = startX + setLabelW;
		const float setFieldW = std::max(60.0f, contentW - setLabelW);

		Wui::Label(ctx, { startX, curY + 4.0f }, Wui::Tr("panel.foliage.settings.wind_strength", "风场扰动强度 (m):").c_str(), theme.Text, theme.FontSizeSmall);
		if (Wui::DragFloat(ctx, Wui::HashId("foliage.comp.wind_strength"), { setFieldX, curY, setFieldW, 22.0f }, comp.WindStrength, 0.05f, 0.0f, 10.0f, theme))
		{
			host.MarkDocumentDirty();
		}
		Wui::Tooltip(ctx, { setFieldX, curY, setFieldW, 22.0f }, Wui::Tr("panel.foliage.settings.wind_strength_tip", "沿水平风向的最大摆动幅度偏置"));
		curY += 28.0f;

		Wui::Label(ctx, { startX, curY + 4.0f }, Wui::Tr("panel.foliage.settings.wind_freq", "风场波动频率 (Hz):").c_str(), theme.Text, theme.FontSizeSmall);
		if (Wui::DragFloat(ctx, Wui::HashId("foliage.comp.wind_freq"), { setFieldX, curY, setFieldW, 22.0f }, comp.WindFrequency, 0.05f, 0.1f, 10.0f, theme))
		{
			host.MarkDocumentDirty();
		}
		Wui::Tooltip(ctx, { setFieldX, curY, setFieldW, 22.0f }, Wui::Tr("panel.foliage.settings.wind_freq_tip", "大面积草浪传播的振荡频率"));
		curY += 28.0f;

		bool enableWind = (comp.EnableWind != 0);
		Wui::Label(ctx, { startX, curY + 4.0f }, Wui::Tr("panel.foliage.settings.enable_wind", "启用动态风场动画:").c_str(), theme.Text, theme.FontSizeSmall);
		if (Wui::Checkbox(ctx, Wui::HashId("foliage.comp.enable_wind"), { setFieldX, curY, 80.0f, 22.0f }, "", enableWind, theme))
		{
			comp.EnableWind = enableWind ? 1 : 0;
			host.MarkDocumentDirty();
		}
		curY += 32.0f;

		Wui::Label(ctx, { startX, curY + 4.0f }, Wui::Tr("panel.foliage.settings.cull_title", "视距裁剪与消隐 (Culling & Fade)").c_str(), theme.Accent, theme.FontSizeBody);
		curY += 26.0f;

		Wui::Label(ctx, { startX, curY + 4.0f }, Wui::Tr("panel.foliage.settings.max_cull", "最大视距剔除 (m):").c_str(), theme.Text, theme.FontSizeSmall);
		if (Wui::DragFloat(ctx, Wui::HashId("foliage.comp.max_cull"), { setFieldX, curY, setFieldW, 22.0f }, comp.MaxCullDistance, 5.0f, 10.0f, 1000.0f, theme))
		{
			host.MarkDocumentDirty();
		}
		Wui::Tooltip(ctx, { setFieldX, curY, setFieldW, 22.0f }, Wui::Tr("panel.foliage.settings.max_cull_tip", "超过此摄像机距离的植被将被视锥剔除，不再提交给 GPU"));
		curY += 28.0f;

		Wui::Label(ctx, { startX, curY + 4.0f }, Wui::Tr("panel.foliage.settings.fade_range", "网格渐变过渡距离 (m):").c_str(), theme.Text, theme.FontSizeSmall);
		if (Wui::DragFloat(ctx, Wui::HashId("foliage.comp.fade_range"), { setFieldX, curY, setFieldW, 22.0f }, comp.FadeRange, 1.0f, 1.0f, 100.0f, theme))
		{
			host.MarkDocumentDirty();
		}
		Wui::Tooltip(ctx, { setFieldX, curY, setFieldW, 22.0f }, Wui::Tr("panel.foliage.settings.fade_range_tip", "透明度抖动消隐过渡距离，实现平滑 LOD 视距过渡"));
		curY += 28.0f;

		bool castShadow = (comp.CastShadow != 0);
		Wui::Label(ctx, { startX, curY + 4.0f }, Wui::Tr("panel.foliage.settings.cast_shadow", "投射动态阴影:").c_str(), theme.Text, theme.FontSizeSmall);
		if (Wui::Checkbox(ctx, Wui::HashId("foliage.comp.cast_shadow"), { setFieldX, curY, 80.0f, 22.0f }, "", castShadow, theme))
		{
			comp.CastShadow = castShadow ? 1 : 0;
			host.MarkDocumentDirty();
		}
		curY += 28.0f;

		bool receiveShadow = (comp.ReceiveShadow != 0);
		Wui::Label(ctx, { startX, curY + 4.0f }, Wui::Tr("panel.foliage.settings.recv_shadow", "接收场景阴影:").c_str(), theme.Text, theme.FontSizeSmall);
		if (Wui::Checkbox(ctx, Wui::HashId("foliage.comp.recv_shadow"), { setFieldX, curY, 80.0f, 22.0f }, "", receiveShadow, theme))
		{
			comp.ReceiveShadow = receiveShadow ? 1 : 0;
			host.MarkDocumentDirty();
		}
		curY += 32.0f;

		const size_t totalInst = m_Foliage ? m_Foliage->GetTotalInstanceCount() : 0;
		const size_t handInst = m_Foliage ? m_Foliage->GetHandPaintedInstanceCount() : 0;
		const size_t pcgInst = m_Foliage ? m_Foliage->GetPCGInstanceCount() : 0;
		const size_t chunkCount = m_Foliage ? m_Foliage->GetChunks().size() : 0;
		char statBuf[256] = {};
		std::snprintf(statBuf, sizeof(statBuf), "%s: %zu | PCG: %zu | %s: %zu | %s: %zu",
			Wui::Tr("panel.foliage.stat.hand", "手绘实例").c_str(), handInst, pcgInst,
			Wui::Tr("panel.foliage.stat.total", "总计").c_str(), totalInst,
			Wui::Tr("panel.foliage.stat.chunks", "区块数").c_str(), chunkCount);
		Wui::Label(ctx, { startX, curY }, statBuf, theme.TextMuted, theme.FontSizeSmall);
		curY += 24.0f;
	}
}
