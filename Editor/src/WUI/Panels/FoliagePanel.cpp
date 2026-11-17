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
			grass.Name = "Wild Grass";
			grass.MeshAsset.Path = StringPool::Get().InternPath("engine/models/foliage/grass_cluster.wmodel");
			grass.MaterialAsset.Path = StringPool::Get().InternPath("engine/textures/foliage/grass_tuft.png");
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
			flower.Name = "Wild Flowers";
			flower.MeshAsset.Path = StringPool::Get().InternPath("engine/models/foliage/wild_flower.wmodel");
			flower.MaterialAsset.Path = StringPool::Get().InternPath("engine/textures/foliage/wild_flower.png");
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
			shrub.Name = "Forest Shrub";
			shrub.MeshAsset.Path = StringPool::Get().InternPath("engine/models/foliage/bush_cluster.wmodel");
			shrub.MaterialAsset.Path = StringPool::Get().InternPath("engine/textures/foliage/bush_leaves.png");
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
			rock.Name = "Scatter Rocks";
			rock.MeshAsset.Path = StringPool::Get().InternPath("engine/models/foliage/scatter_pebble.wmodel");
			rock.MaterialAsset.Path = StringPool::Get().InternPath("engine/textures/terrain/rock_albedo.png");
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
		m_StatusFeedback = "Foliage palette ready with 4 natural vegetation types.";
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
					t.MeshAsset.Path = StringPool::Get().InternPath(ti == 2 ? "engine/models/foliage/bush_cluster.wmodel" : (ti == 3 ? "engine/models/foliage/scatter_pebble.wmodel" : "engine/models/foliage/grass_cluster.wmodel"));
				if (!t.MaterialAsset.Path.IsValid() || StringPool::Get().PathOf(t.MaterialAsset.Path).empty())
					t.MaterialAsset.Path = StringPool::Get().InternPath(ti == 1 ? "engine/textures/foliage/wild_flower.png" : (ti == 3 ? "engine/textures/terrain/rock_albedo.png" : "engine/textures/foliage/grass_tuft.png"));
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
				m_StatusFeedback = "Play mode is read-only.";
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
							t.MaterialAsset.Path = StringPool::Get().InternPath(ti == 1 ? "engine/textures/foliage/wild_flower.png" : "engine/textures/foliage/grass_tuft.png");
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
				Wui::Label(ctx, { startX, curY + 2.0f }, "This level has no foliage layer.", theme.TextMuted, theme.FontSizeBody);
				return;
			}
			Wui::Label(ctx, { startX, curY + 2.0f }, "(FoliageComponent).",
				theme.TextMuted, theme.FontSizeBody);
			curY += 26.0f;
			Wui::Label(ctx, { startX, curY }, "Click the button below to create one; opening this panel does not modify the scene.",
				theme.TextMuted, theme.FontSizeSmall);
			curY += 24.0f;
			if (Wui::Button(ctx, Wui::HashId("foliage.btn.create_layer"), { startX, curY, 200.0f, 28.0f },
				"Create Foliage Layer", theme))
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
		char headerBuf[256] = {};
		std::snprintf(headerBuf, sizeof(headerBuf), "%s: %zu plants | Hand-painted: %zu | PCG: %zu | Total: %zu",
			m_LoadedPath.empty() ? "default.wfoliage" : std::filesystem::path(m_LoadedPath).filename().string().c_str(),
			typeCount, handInstances, pcgInstances, totalInstances);
		Wui::Label(ctx, { startX, curY }, headerBuf, theme.TextMuted, theme.FontSizeSmall);
		curY += 22.0f;

		if (m_ReadOnly)
		{
			Wui::Label(ctx, { startX, curY + 2.0f },
				"Play / Simulate :",
				theme.Warning, theme.FontSizeBody);
			curY += 26.0f;
			Wui::Label(ctx, { startX, curY },
				"Foliage is read-only at runtime: scene wind and runtime data are not affected by editor brushes.",
				theme.TextMuted, theme.FontSizeSmall);
			return;
		}

		const std::vector<std::string> tools = { "Ecology Scatter", "Erase Management", "Interaction", "Global Wind" };
		if (Wui::TabBar(ctx, Wui::HashId("foliage.tool.tabs"), { startX, curY, contentW, 28.0f }, tools, m_ToolIdx, theme))
		{
			m_Tool = static_cast<FoliageBrushTool>(m_ToolIdx);
		}
		curY += 34.0f;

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

		if (!m_StatusFeedback.empty())
		{
			const float statusY = rect.Y + rect.H - 24.0f;
			Wui::Label(ctx, { startX, statusY }, m_StatusFeedback, theme.TextMuted, theme.FontSizeSmall);
		}
	}

	void FoliagePanel::RenderPaintTab(Wui::WuiContext& ctx, float startX, float& curY, float contentW, const Wui::WuiTheme& theme, PanelHost& host)
	{
		const size_t typeCount = m_Foliage ? m_Foliage->GetTypeCount() : 0;
		if (m_ActiveTypeIdx >= static_cast<int>(typeCount))
			m_ActiveTypeIdx = typeCount > 0 ? static_cast<int>(typeCount - 1) : -1;

		Wui::Label(ctx, { startX, curY + 4.0f }, "(Foliage Palette)", theme.Accent, theme.FontSizeBody);
		curY += 26.0f;

		const float halfBtnW = (contentW - theme.PadSmall) * 0.5f;
		const float btnH = 24.0f;

		if (Wui::Button(ctx, Wui::HashId("foliage.btn.add"), { startX, curY, halfBtnW, btnH }, "+ Add Plant", theme))
		{
			FoliageType newType;
			newType.Name = "New Plant " + std::to_string(typeCount + 1);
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
		Wui::Tooltip(ctx, { startX, curY, halfBtnW, btnH }, "Add a plant type to the ecology list and configure its parameters and mesh asset in the inspector");

		const bool canRemove = (typeCount > 0 && m_ActiveTypeIdx >= 0 && m_ActiveTypeIdx < static_cast<int>(typeCount));
		auto removeTheme = theme;
		if (!canRemove)
			removeTheme.Text = theme.TextDisabled;
		if (Wui::Button(ctx, Wui::HashId("foliage.btn.remove"), { startX + halfBtnW + theme.PadSmall, curY, halfBtnW, btnH }, "- Remove Selected", removeTheme) && canRemove)
		{
			const std::string removedName = m_Foliage->GetType(m_ActiveTypeIdx).Name;
			m_Foliage->RemoveType(static_cast<size_t>(m_ActiveTypeIdx));
			if (m_ActiveTypeIdx >= static_cast<int>(m_Foliage->GetTypeCount()))
				m_ActiveTypeIdx = static_cast<int>(m_Foliage->GetTypeCount()) - 1;
			m_CachedTypeIdx = -1;
			m_StatusFeedback = "Removed foliage species: " + removedName;
			host.MarkDocumentDirty();
		}
		Wui::Tooltip(ctx, { startX + halfBtnW + theme.PadSmall, curY, halfBtnW, btnH }, "Remove the selected plant type and clear all of its scattered instances in the scene");

		curY += btnH + 4.0f;

		if (Wui::Button(ctx, Wui::HashId("foliage.btn.select_all"), { startX, curY, halfBtnW, btnH }, "Select All for Mixed Painting", theme))
		{
			for (size_t i = 0; i < typeCount; ++i)
				m_Foliage->GetType(i).PaintingActive = true;
			m_StatusFeedback = "Mixed-species painting enabled.";
			host.MarkDocumentDirty();
		}
		Wui::Tooltip(ctx, { startX, curY, halfBtnW, btnH }, "Check all plants so the viewport brush paints multiple species");

		if (Wui::Button(ctx, Wui::HashId("foliage.btn.select_single"), { startX + halfBtnW + theme.PadSmall, curY, halfBtnW, btnH }, "Current Only", theme))
		{
			for (size_t i = 0; i < typeCount; ++i)
				m_Foliage->GetType(i).PaintingActive = (static_cast<int>(i) == m_ActiveTypeIdx);
			m_StatusFeedback = "Switched to single-species painting.";
			host.MarkDocumentDirty();
		}
		Wui::Tooltip(ctx, { startX + halfBtnW + theme.PadSmall, curY, halfBtnW, btnH }, "Only the selected plant participates in brush painting; other species are unchecked");

		curY += btnH + 8.0f;

		if (Wui::Button(ctx, Wui::HashId("foliage.btn.clear_pcg"), { startX, curY, contentW, btnH }, "PCG", theme))
		{
			if (m_Foliage)
			{
				const uint32_t cleared = m_Foliage->ClearPCGInstances();
				m_StatusFeedback = "Cleared " + std::to_string(cleared) + " PCG-generated foliage instances.";
				host.MarkDocumentDirty();
			}
		}
		Wui::Tooltip(ctx, { startX, curY, contentW, btnH }, "Remove only PCG-generated foliage; preserve 100% of hand-painted plants.");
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
			Wui::Tooltip(ctx, chkRect, "When checked, this species participates in multi-species brush painting");

			const float badgeW = 52.0f;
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
			std::snprintf(countBuf, sizeof(countBuf), "[%zu instances]", instCount);
			const Wui::WuiRect badgeRect { startX + contentW - badgeW, curY + 1.0f, badgeW, 24.0f };
			Wui::Label(ctx, { badgeRect.X + 4.0f, badgeRect.Y + 5.0f }, countBuf, isSelected ? theme.Accent : theme.TextMuted, theme.FontSizeCaption);

			curY += itemH + 2.0f;

			if (isExpanded)
			{
				const float inspIndent = 12.0f;
				const float inspX = startX + inspIndent;
				const float inspW = contentW - inspIndent;

				if (m_CachedTypeIdx != static_cast<int>(i))
				{
					m_EditName = type.Name;
					m_EditMeshPath = type.MeshAsset.Path.IsValid() ? std::string(StringPool::Get().PathOf(type.MeshAsset.Path)) : "engine/models/foliage/grass_cluster.wmodel";
					m_EditMatPath = type.MaterialAsset.Path.IsValid() ? std::string(StringPool::Get().PathOf(type.MaterialAsset.Path)) : (i == 1 ? "engine/textures/foliage/wild_flower.png" : "engine/textures/foliage/grass_tuft.png");
					m_CachedTypeIdx = static_cast<int>(i);
				}

				Wui::Label(ctx, { inspX, curY + 4.0f }, "Name:", theme.TextMuted, theme.FontSizeSmall);
				if (Wui::TextField(ctx, Wui::HashId(("foliage.insp.name." + std::to_string(i)).c_str()), { inspX + 45.0f, curY, inspW - 45.0f, 22.0f }, m_EditName, theme))
				{
					type.Name = m_EditName;
					host.MarkDocumentDirty();
				}
				curY += 26.0f;

				Wui::Label(ctx, { inspX, curY + 3.0f }, "Mesh:", theme.TextMuted, theme.FontSizeSmall);
				const float thumbSize = 22.0f;
				const float thumbPad = 4.0f;
				const Wui::WuiRect meshThumbRect { inspX + 45.0f, curY, thumbSize, thumbSize };
				const Wui::WuiRect meshComboRect { inspX + 45.0f + thumbSize + thumbPad, curY, inspW - 45.0f - thumbSize - thumbPad, 22.0f };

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
				if (ctx.IsClicked(meshThumbRect))
				{
					host.OpenAssetPicker("Mesh", AssetCategory::Mesh, [this, &type, &host](const std::string& picked) {
						type.MeshAsset.Path = picked.empty() ? PathId() : StringPool::Get().InternPath(picked);
						m_EditMeshPath = picked;
						m_StatusFeedback = "Mesh:" + picked;
						host.MarkDocumentDirty();
					});
				}

				const auto& modelAssets = Editor::AssetCatalog::PathsFor(EditorAssetKind::Model);
				const auto& modelSrcs = Editor::AssetCatalog::PathsFor(EditorAssetKind::ModelSource);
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
				addUniqueMesh("engine/models/foliage/bush_cluster.wmodel");
				addUniqueMesh("engine/models/foliage/scatter_pebble.wmodel");
				for (const auto& mp : modelAssets) addUniqueMesh(mp);
				for (const auto& mp : modelSrcs) addUniqueMesh(mp);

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

				Wui::Label(ctx, { inspX, curY + 3.0f }, "Material:", theme.TextMuted, theme.FontSizeSmall);
				const Wui::WuiRect matThumbRect { inspX + 45.0f, curY, thumbSize, thumbSize };
				const Wui::WuiRect matComboRect { inspX + 45.0f + thumbSize + thumbPad, curY, inspW - 45.0f - thumbSize - thumbPad, 22.0f };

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
				if (ctx.IsClicked(matThumbRect))
				{
					host.OpenAssetPicker("Select a foliage material or texture", AssetCategory::Material, [this, &type, &host](const std::string& picked) {
						type.MaterialAsset.Path = picked.empty() ? PathId() : StringPool::Get().InternPath(picked);
						m_EditMatPath = picked;
						m_StatusFeedback = "Selected foliage material: " + picked;
						host.MarkDocumentDirty();
					});
				}

				const auto& texAssets = Editor::AssetCatalog::PathsFor(EditorAssetKind::TextureSource);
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
				addUniqueMat("engine/textures/foliage/grass_tuft.png");
				addUniqueMat("engine/textures/foliage/wild_flower.png");
				addUniqueMat("engine/textures/foliage/bush_leaves.png");
				addUniqueMat("engine/textures/terrain/grass_albedo.png");
				addUniqueMat("engine/textures/terrain/rock_albedo.png");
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

				Wui::Label(ctx, { inspX, curY + 4.0f }, "Density weight:", theme.TextMuted, theme.FontSizeSmall);
				if (Wui::DragFloat(ctx, Wui::HashId(("foliage.insp.dens." + std::to_string(i)).c_str()), { inspX + 65.0f, curY, inspW - 65.0f, 22.0f }, type.Density, 0.1f, 0.1f, 10.0f, theme))
				{
					host.MarkDocumentDirty();
				}
				curY += 26.0f;

				const float halfFieldW = (inspW - 65.0f - theme.PadSmall) * 0.5f;
				Wui::Label(ctx, { inspX, curY + 4.0f }, "Scale range:", theme.TextMuted, theme.FontSizeSmall);
				if (Wui::DragFloat(ctx, Wui::HashId(("foliage.insp.smin." + std::to_string(i)).c_str()), { inspX + 65.0f, curY, halfFieldW, 22.0f }, type.ScaleMinMax.x, 0.05f, 0.1f, 5.0f, theme))
				{
					if (type.ScaleMinMax.x > type.ScaleMinMax.y) type.ScaleMinMax.y = type.ScaleMinMax.x;
					host.MarkDocumentDirty();
				}
				if (Wui::DragFloat(ctx, Wui::HashId(("foliage.insp.smax." + std::to_string(i)).c_str()), { inspX + 65.0f + halfFieldW + theme.PadSmall, curY, halfFieldW, 22.0f }, type.ScaleMinMax.y, 0.05f, 0.1f, 5.0f, theme))
				{
					if (type.ScaleMinMax.y < type.ScaleMinMax.x) type.ScaleMinMax.x = type.ScaleMinMax.y;
					host.MarkDocumentDirty();
				}
				curY += 26.0f;

				Wui::Label(ctx, { inspX, curY + 4.0f }, "Yaw / Normal:", theme.TextMuted, theme.FontSizeSmall);
				if (Wui::DragFloat(ctx, Wui::HashId(("foliage.insp.yaw." + std::to_string(i)).c_str()), { inspX + 65.0f, curY, halfFieldW, 22.0f }, type.RandomYaw, 5.0f, 0.0f, 360.0f, theme))
				{
					host.MarkDocumentDirty();
				}
				bool alignNorm = type.AlignToNormal;
				if (Wui::Checkbox(ctx, Wui::HashId(("foliage.insp.anorm." + std::to_string(i)).c_str()), { inspX + 65.0f + halfFieldW + theme.PadSmall, curY, halfFieldW, 22.0f }, "Align to Normal", alignNorm, theme))
				{
					type.AlignToNormal = alignNorm;
					host.MarkDocumentDirty();
				}
				curY += 26.0f;

				Wui::Label(ctx, { inspX, curY + 4.0f }, "Slope limit:", theme.TextMuted, theme.FontSizeSmall);
				if (Wui::DragFloat(ctx, Wui::HashId(("foliage.insp.slope." + std::to_string(i)).c_str()), { inspX + 65.0f, curY, inspW - 65.0f, 22.0f }, type.SlopeLimit.y, 1.0f, 0.0f, 90.0f, theme))
				{
					host.MarkDocumentDirty();
				}
				curY += 26.0f;

				Wui::Label(ctx, { inspX, curY + 4.0f }, "Terrain layer filter (splatmap weight):", theme.Accent, theme.FontSizeSmall);
				Wui::Tooltip(ctx, { inspX, curY, inspW, 22.0f }, "Filter by the terrain splatmap weight at the brush: scatter only where checked layers are >= 25% (for example, grass only on grass, not cliffs).");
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
						const char* defNames[4] = { "Alpine Grass ", "Forest Dirt ", "Mountain Rock ", "Riverbed Sand " };
						lName = (l < 4) ? defNames[l] : ("Layer " + std::to_string(l));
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

				Wui::Label(ctx, { inspX, curY + 4.0f }, "View distance / Wind:", theme.TextMuted, theme.FontSizeSmall);
				if (Wui::DragFloat(ctx, Wui::HashId(("foliage.insp.cull." + std::to_string(i)).c_str()), { inspX + 65.0f, curY, halfFieldW, 22.0f }, type.CullDistance, 5.0f, 20.0f, 500.0f, theme))
				{
					host.MarkDocumentDirty();
				}
				if (Wui::DragFloat(ctx, Wui::HashId(("foliage.insp.wind." + std::to_string(i)).c_str()), { inspX + 65.0f + halfFieldW + theme.PadSmall, curY, halfFieldW, 22.0f }, type.WindMultiplier, 0.1f, 0.0f, 3.0f, theme))
				{
					host.MarkDocumentDirty();
				}
				curY += 28.0f;

				Wui::Label(ctx, { inspX, curY + 4.0f }, "Stiffness / Recovery:", theme.TextMuted, theme.FontSizeSmall);
				if (Wui::DragFloat(ctx, Wui::HashId(("foliage.insp.stiff." + std::to_string(i)).c_str()), { inspX + 65.0f, curY, halfFieldW, 22.0f }, type.BendingStiffness, 0.1f, 0.0f, 5.0f, theme))
				{
					host.MarkDocumentDirty();
				}
				if (Wui::DragFloat(ctx, Wui::HashId(("foliage.insp.recov." + std::to_string(i)).c_str()), { inspX + 65.0f + halfFieldW + theme.PadSmall, curY, halfFieldW, 22.0f }, type.BendingRecovery, 0.2f, 0.5f, 20.0f, theme))
				{
					host.MarkDocumentDirty();
				}
				curY += 26.0f;

				bool enablePhys = type.EnablePhysicalInteraction;
				if (Wui::Checkbox(ctx, Wui::HashId(("foliage.insp.phys." + std::to_string(i)).c_str()), { inspX + 65.0f, curY, contentW - 65.0f, 20.0f }, "Enable entity interaction bending (plants only)", enablePhys, theme))
				{
					type.EnablePhysicalInteraction = enablePhys;
					host.MarkDocumentDirty();
				}
				curY += 26.0f;

				if (Wui::Button(ctx, Wui::HashId(("foliage.insp.clear_inst." + std::to_string(i)).c_str()), { inspX, curY, halfFieldW, 24.0f }, "Clear This Species", theme))
				{
					m_Foliage->EraseFoliage(glm::vec3(0.0f), 100000.0f, static_cast<int32_t>(i));
					m_StatusFeedback = "Cleared species [" + type.Name + "] from the scene.";
					host.MarkDocumentDirty();
				}
				if (Wui::Button(ctx, Wui::HashId(("foliage.insp.del_type." + std::to_string(i)).c_str()), { inspX + halfFieldW + theme.PadSmall, curY, halfFieldW, 24.0f }, "- Delete This Plant", theme))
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
			Wui::Label(ctx, { startX + 8.0f, curY + 4.0f }, "The ecology list is empty. Click [+ Add Plant] to create a species.", theme.TextMuted, theme.FontSizeSmall);
			curY += 28.0f;
		}

		curY += 4.0f;

		Wui::Label(ctx, { startX, curY + 4.0f }, "(Brush Controls)", theme.Accent, theme.FontSizeBody);
		curY += 26.0f;

		Wui::Label(ctx, { startX, curY + 4.0f }, "Brush radius (m):", theme.Text, theme.FontSizeSmall);
		Wui::DragFloat(ctx, Wui::HashId("foliage.brush.radius"), { startX + 85.0f, curY, contentW - 85.0f, 22.0f }, m_BrushRadius, 0.5f, 0.5f, 100.0f, theme);
		Wui::Tooltip(ctx, { startX + 85.0f, curY, contentW - 85.0f, 22.0f }, "Radius of the viewport scatter/erase ring (shortcuts: [ decrease / ] increase)");
		curY += 28.0f;

		Wui::Label(ctx, { startX, curY + 4.0f }, "Total scatter density:", theme.Text, theme.FontSizeSmall);
		Wui::DragFloat(ctx, Wui::HashId("foliage.brush.density"), { startX + 85.0f, curY, contentW - 85.0f, 22.0f }, m_BrushDensity, 0.1f, 0.1f, 10.0f, theme);
		Wui::Tooltip(ctx, { startX + 85.0f, curY, contentW - 85.0f, 22.0f }, "Expected instances per unit area (shortcuts: Shift+[ decrease / Shift+] increase)");
		curY += 28.0f;

		const std::vector<size_t> activePaintTypes = GetActivePaintingTypes();
		char modeDesc[128] = {};
		if (activePaintTypes.size() > 1)
		{
			std::snprintf(modeDesc, sizeof(modeDesc), ": %zu", activePaintTypes.size());
			Wui::Label(ctx, { startX, curY + 2.0f }, modeDesc, theme.Success, theme.FontSizeSmall);
		}
		else if (activePaintTypes.size() == 1)
		{
			std::snprintf(modeDesc, sizeof(modeDesc), "Scatter mode: single species [%s]",
				activePaintTypes[0] < typeCount ? m_Foliage->GetType(activePaintTypes[0]).Name.c_str() : "Unnamed");
			Wui::Label(ctx, { startX, curY + 2.0f }, modeDesc, theme.Text, theme.FontSizeSmall);
		}
		else
		{
			Wui::Label(ctx, { startX, curY + 2.0f }, "No scatter species active", theme.Warning, theme.FontSizeSmall);
		}
		curY += 28.0f;
		Wui::Label(ctx, { startX, curY + 4.0f }, "(Batch Tools)", theme.Accent, theme.FontSizeBody);
		curY += 26.0f;

		const float halfW = (contentW - theme.PadSmall) * 0.5f;

		if (Wui::Button(ctx, Wui::HashId("foliage.btn.realign"), { startX, curY, halfW, 28.0f }, "Reproject to Terrain", theme))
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
		Wui::Tooltip(ctx, { startX, curY, halfW, 28.0f }, "After terrain sculpting, reproject all foliage instances onto the new terrain height and normals");

		if (Wui::Button(ctx, Wui::HashId("foliage.btn.clear_type"), { startX + halfW + theme.PadSmall, curY, halfW, 28.0f }, "Clear Selected Species", theme))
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

		if (Wui::Button(ctx, Wui::HashId("foliage.btn.clear_all"), { startX, curY, halfW, 28.0f }, "Clear All Foliage", theme))
		{
			if (m_Foliage)
			{
				m_Foliage->Clear();
				m_StatusFeedback = "Cleared all foliage instances in the scene.";
				host.MarkDocumentDirty();
			}
		}

		if (Wui::Button(ctx, Wui::HashId("foliage.btn.save_asset"), { startX + halfW + theme.PadSmall, curY, halfW, 28.0f }, "(.wfoliage)", theme))
		{
			SaveCurrentFoliage();
			host.MarkDocumentDirty();
		}
		curY += 34.0f;

		Wui::Label(ctx, { startX, curY + 4.0f }, "(Local Wind Dynamics)", theme.Accent, theme.FontSizeBody);
		curY += 26.0f;

		const size_t localWindCount = FoliageRenderer::GetLocalWindCount();
		char windInfo[128] = {};
		std::snprintf(windInfo, sizeof(windInfo), ": %zu / %zu", localWindCount, kMaxLocalWinds);
		Wui::Label(ctx, { startX, curY + 2.0f }, windInfo, localWindCount > 0 ? theme.Success : theme.TextMuted, theme.FontSizeSmall);
		curY += 24.0f;

		if (Wui::Button(ctx, Wui::HashId("foliage.btn.test_impulse"), { startX, curY, halfW, 28.0f }, "💥 (Radial)", theme))
		{
			FoliageInteractionSystem::TriggerImpulse(glm::vec3(0.0f, 0.0f, 0.0f), 18.0f, 4.5f, 3.5f);
			FoliageRenderer::AddLocalWind(glm::vec3(0.0f, 0.0f, 0.0f), 18.0f, 4.5f, 3.5f, 1.2f, LocalWindType::Radial, glm::vec3(0.0f, 1.0f, 0.0f));
			m_StatusFeedback = "Triggered a radial shockwave (radius 18m, strength 4.5)";
		}
		Wui::Tooltip(ctx, { startX, curY, halfW, 28.0f }, "Trigger a spherical shockwave to observe radial bending and damped recovery");

		if (Wui::Button(ctx, Wui::HashId("foliage.btn.test_vortex"), { startX + halfW + theme.PadSmall, curY, halfW, 28.0f }, "🌪 (Vortex)", theme))
		{
			FoliageRenderer::AddLocalWind(glm::vec3(0.0f, 0.0f, 0.0f), 15.0f, 3.8f, 5.0f, 1.5f, LocalWindType::Vortex, glm::vec3(0.0f, 1.0f, 0.0f));
			m_StatusFeedback = "Triggered a local vortex (radius 15m, strength 3.8)";
		}
		Wui::Tooltip(ctx, { startX + halfW + theme.PadSmall, curY, halfW, 28.0f }, "Trigger a tangential vortex to observe spiral twisting");
		curY += 32.0f;

		if (Wui::Button(ctx, Wui::HashId("foliage.btn.clear_winds"), { startX, curY, contentW, 24.0f }, "Clear Test Wind Sources", theme))
		{
			FoliageRenderer::ClearLocalWinds();
			m_StatusFeedback = "Cleared all local wind sources";
		}
		curY += 32.0f;
	}


	void FoliagePanel::RenderInteractTab(Wui::WuiContext& ctx, float startX, float& curY, float contentW, const Wui::WuiTheme& theme, PanelHost& host)
	{
		Wui::Label(ctx, { startX, curY + 4.0f }, "(Physical Bending & Push Test)", theme.Accent, theme.FontSizeBody);
		curY += 26.0f;

		Wui::Label(ctx, { startX, curY + 4.0f }, "Interaction radius (m):", theme.Text, theme.FontSizeSmall);
		Wui::DragFloat(ctx, Wui::HashId("foliage.interact.radius"), { startX + 130.0f, curY, contentW - 130.0f, 22.0f }, m_InteractRadius, 0.5f, 0.5f, 50.0f, theme);
		curY += 28.0f;

		Wui::Label(ctx, { startX, curY + 4.0f }, "Interaction strength:", theme.Text, theme.FontSizeSmall);
		Wui::DragFloat(ctx, Wui::HashId("foliage.interact.strength"), { startX + 130.0f, curY, contentW - 130.0f, 22.0f }, m_InteractStrength, 0.1f, 0.1f, 10.0f, theme);
		curY += 28.0f;

		const float halfW = (contentW - theme.PadSmall) * 0.5f;
		if (Wui::Button(ctx, Wui::HashId("foliage.interact.btn_radial"), { startX, curY, halfW, 26.0f }, "💥 (Radial)", theme))
		{
			FoliageInteractionSystem::TriggerImpulse(glm::vec3(0.0f, 0.0f, 0.0f), m_InteractRadius * 3.0f, m_InteractStrength * 2.0f, 3.5f);
			FoliageRenderer::AddLocalWind(glm::vec3(0.0f, 0.0f, 0.0f), m_InteractRadius * 3.0f, m_InteractStrength * 2.0f, 3.5f, 1.2f, LocalWindType::Radial, glm::vec3(0.0f, 1.0f, 0.0f));
			m_StatusFeedback = "Triggered radial interaction shockwave (FoliageInteractionSystem)";
		}
		if (Wui::Button(ctx, Wui::HashId("foliage.interact.btn_vortex"), { startX + halfW + theme.PadSmall, curY, halfW, 26.0f }, "🌀 (Vortex)", theme))
		{
			FoliageInteractionSystem::TriggerImpulse(glm::vec3(0.0f, 0.0f, 0.0f), m_InteractRadius * 2.5f, m_InteractStrength * 1.8f, 5.0f);
			FoliageRenderer::AddLocalWind(glm::vec3(0.0f, 0.0f, 0.0f), m_InteractRadius * 2.5f, m_InteractStrength * 1.8f, 5.0f, 1.5f, LocalWindType::Vortex, glm::vec3(0.0f, 1.0f, 0.0f));
			m_StatusFeedback = "Triggered interaction vortex (FoliageInteractionSystem)";
		}
		curY += 32.0f;

		if (Wui::Button(ctx, Wui::HashId("foliage.interact.btn_clear"), { startX, curY, contentW, 24.0f }, "Clear Test Wind Fields", theme))
		{
			FoliageRenderer::ClearLocalWinds();
			m_StatusFeedback = "Cleared all local wind fields.";
		}
		curY += 32.0f;

		Wui::Label(ctx, { startX, curY + 4.0f }, "(Dynamic Pusher Entities):", theme.Accent, theme.FontSizeSmall);
		curY += 24.0f;

		auto activeScene = host.GetActiveScene();
		if (activeScene)
		{
			auto view = activeScene->GetRegistry().view<TransformComponent, FoliageInteractionComponent>();
			if (view.begin() == view.end())
			{
				Wui::Label(ctx, { startX + 8.0f, curY }, "No entity with FoliageInteractionComponent in the current scene.", theme.TextMuted, theme.FontSizeSmall);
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
					std::snprintf(l1, sizeof(l1), "Entity: %s", tag.c_str());
					std::snprintf(l2, sizeof(l2), ": %.1fm |", fic.PushRadius, fic.PushStrength, fic.RecoverySpeed);
					Wui::Label(ctx, { startX + 8.0f, curY + 4.0f }, l1, theme.Text, theme.FontSizeSmall);
					Wui::Label(ctx, { startX + 8.0f, curY + 24.0f }, l2, theme.TextMuted, theme.FontSizeSmall);
					curY += 52.0f;
				}
			}
		}
	}

	void FoliagePanel::RenderEraseTab(Wui::WuiContext& ctx, float startX, float& curY, float contentW, const Wui::WuiTheme& theme, PanelHost& host)
	{
		Wui::Label(ctx, { startX, curY + 4.0f }, "(Foliage Erase)", theme.Accent, theme.FontSizeBody);
		curY += 26.0f;

		Wui::Label(ctx, { startX, curY + 4.0f }, "Erase radius (m):", theme.Text, theme.FontSizeSmall);
		Wui::DragFloat(ctx, Wui::HashId("foliage.erase.radius"), { startX + 90.0f, curY, contentW - 90.0f, 22.0f }, m_BrushRadius, 0.5f, 0.5f, 100.0f, theme);
		curY += 28.0f;

		Wui::Label(ctx, { startX, curY + 4.0f }, "Erase target species:", theme.Text, theme.FontSizeSmall);
		curY += 22.0f;

		const float halfW = (contentW - theme.PadSmall) * 0.5f;
		const bool isAll = (m_EraseTarget == FoliageEraseTarget::AllSpecies);

		auto allTheme = theme;
		if (isAll) { allTheme.ButtonBg = theme.ActiveBg; allTheme.Border = theme.Accent; allTheme.Text = theme.Accent; }
		if (Wui::Button(ctx, Wui::HashId("foliage.erase.target_all"), { startX, curY, halfW, 26.0f }, "Erase All Species", allTheme))
		{
			m_EraseTarget = FoliageEraseTarget::AllSpecies;
		}

		auto singleTheme = theme;
		if (!isAll) { singleTheme.ButtonBg = theme.ActiveBg; singleTheme.Border = theme.Accent; singleTheme.Text = theme.Accent; }
		if (Wui::Button(ctx, Wui::HashId("foliage.erase.target_single"), { startX + halfW + theme.PadSmall, curY, halfW, 26.0f }, "Erase Selected Species Only", singleTheme))
		{
			m_EraseTarget = FoliageEraseTarget::ActiveTypeOnly;
		}
		curY += 32.0f;

		Wui::Label(ctx, { startX, curY }, "Viewport controls:", theme.Text, theme.FontSizeSmall);
		curY += 20.0f;
		Wui::Label(ctx, { startX + 8.0f, curY }, "• Shift", theme.TextMuted, theme.FontSizeSmall);
		curY += 18.0f;
		Wui::Label(ctx, { startX + 8.0f, curY }, "Shift + Alt", theme.TextMuted, theme.FontSizeSmall);
		curY += 28.0f;

		if (Wui::Button(ctx, Wui::HashId("foliage.erase.btn_clear_active"), { startX, curY, halfW, 28.0f }, "Clear Selected Species", theme))
		{
			if (m_Foliage && m_ActiveTypeIdx >= 0 && static_cast<size_t>(m_ActiveTypeIdx) < m_Foliage->GetTypeCount())
			{
				m_Foliage->EraseFoliage(glm::vec3(0.0f), 100000.0f, static_cast<int32_t>(m_ActiveTypeIdx));
				m_StatusFeedback = "Cleared all instances of the selected species.";
				host.MarkDocumentDirty();
			}
		}

		if (Wui::Button(ctx, Wui::HashId("foliage.erase.btn_clear_all"), { startX + halfW + theme.PadSmall, curY, halfW, 28.0f }, "Clear Entire Map", theme))
		{
			if (m_Foliage)
			{
				m_Foliage->Clear();
				m_StatusFeedback = "Cleared all foliage instances in the scene.";
				host.MarkDocumentDirty();
			}
		}
		curY += 34.0f;

		if (Wui::Button(ctx, Wui::HashId("foliage.erase.btn_clear_pcg"), { startX, curY, contentW, 28.0f }, "PCG", theme))
		{
			if (m_Foliage)
			{
				const uint32_t cleared = m_Foliage->ClearPCGInstances();
				m_StatusFeedback = "Cleared " + std::to_string(cleared) + " PCG-generated foliage instances.";
				host.MarkDocumentDirty();
			}
		}
		Wui::Tooltip(ctx, { startX, curY, contentW, 28.0f }, "Remove only PCG-generated foliage; hand-painted plants are untouched.");
		curY += 34.0f;
	}

	void FoliagePanel::RenderSettingsTab(Wui::WuiContext& ctx, float startX, float& curY, float contentW, const Wui::WuiTheme& theme, PanelHost& host)
	{
		Wui::Label(ctx, { startX, curY + 4.0f }, "(FoliageComponent)", theme.Accent, theme.FontSizeBody);
		curY += 26.0f;

		if (!m_BoundEntity.IsValid() || !m_BoundEntity.HasComponent<FoliageComponent>())
		{
			Wui::Label(ctx, { startX, curY + 4.0f }, "No FoliageComponent entity found in the active scene.", theme.Warning, theme.FontSizeSmall);
			curY += 26.0f;
			return;
		}

		auto& comp = m_BoundEntity.GetComponent<FoliageComponent>();

		Wui::Label(ctx, { startX, curY + 4.0f }, "Wind disturbance strength:", theme.Text, theme.FontSizeSmall);
		if (Wui::DragFloat(ctx, Wui::HashId("foliage.comp.wind_strength"), { startX + 110.0f, curY, contentW - 110.0f, 22.0f }, comp.WindStrength, 0.05f, 0.0f, 10.0f, theme))
		{
			host.MarkDocumentDirty();
		}
		Wui::Tooltip(ctx, { startX + 110.0f, curY, contentW - 110.0f, 22.0f }, "Maximum sway amplitude along the horizontal wind direction");
		curY += 28.0f;

		Wui::Label(ctx, { startX, curY + 4.0f }, "Wind wave frequency:", theme.Text, theme.FontSizeSmall);
		if (Wui::DragFloat(ctx, Wui::HashId("foliage.comp.wind_freq"), { startX + 110.0f, curY, contentW - 110.0f, 22.0f }, comp.WindFrequency, 0.05f, 0.1f, 10.0f, theme))
		{
			host.MarkDocumentDirty();
		}
		Wui::Tooltip(ctx, { startX + 110.0f, curY, contentW - 110.0f, 22.0f }, "Oscillation frequency of large-area grass wave propagation");
		curY += 28.0f;

		bool enableWind = (comp.EnableWind != 0);
		Wui::Label(ctx, { startX, curY + 4.0f }, "Enable Wind Animation:", theme.Text, theme.FontSizeSmall);
		if (Wui::Checkbox(ctx, Wui::HashId("foliage.comp.enable_wind"), { startX + 110.0f, curY, 80.0f, 22.0f }, "Enable", enableWind, theme))
		{
			comp.EnableWind = enableWind ? 1 : 0;
			host.MarkDocumentDirty();
		}
		curY += 32.0f;

		Wui::Label(ctx, { startX, curY + 4.0f }, "(Culling & Fade)", theme.Accent, theme.FontSizeBody);
		curY += 26.0f;

		Wui::Label(ctx, { startX, curY + 4.0f }, "Max view distance (m):", theme.Text, theme.FontSizeSmall);
		if (Wui::DragFloat(ctx, Wui::HashId("foliage.comp.max_cull"), { startX + 120.0f, curY, contentW - 120.0f, 22.0f }, comp.MaxCullDistance, 5.0f, 10.0f, 1000.0f, theme))
		{
			host.MarkDocumentDirty();
		}
		Wui::Tooltip(ctx, { startX + 120.0f, curY, contentW - 120.0f, 22.0f }, "Foliage is culled beyond this camera distance (not submitted to the GPU)");
		curY += 28.0f;

		Wui::Label(ctx, { startX, curY + 4.0f }, "Lattice fade distance (m):", theme.Text, theme.FontSizeSmall);
		if (Wui::DragFloat(ctx, Wui::HashId("foliage.comp.fade_range"), { startX + 120.0f, curY, contentW - 120.0f, 22.0f }, comp.FadeRange, 1.0f, 1.0f, 100.0f, theme))
		{
			host.MarkDocumentDirty();
		}
		Wui::Tooltip(ctx, { startX + 120.0f, curY, contentW - 120.0f, 22.0f }, "Screen-door dithering for smooth LOD transitions");
		curY += 28.0f;

		bool castShadow = (comp.CastShadow != 0);
		Wui::Label(ctx, { startX, curY + 4.0f }, "(Shadow):", theme.Text, theme.FontSizeSmall);
		if (Wui::Checkbox(ctx, Wui::HashId("foliage.comp.cast_shadow"), { startX + 120.0f, curY, 80.0f, 22.0f }, "On", castShadow, theme))
		{
			comp.CastShadow = castShadow ? 1 : 0;
			host.MarkDocumentDirty();
		}
		curY += 28.0f;

		bool receiveShadow = (comp.ReceiveShadow != 0);
		Wui::Label(ctx, { startX, curY + 4.0f }, "(Receive):", theme.Text, theme.FontSizeSmall);
		if (Wui::Checkbox(ctx, Wui::HashId("foliage.comp.recv_shadow"), { startX + 120.0f, curY, 80.0f, 22.0f }, "On", receiveShadow, theme))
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
		std::snprintf(statBuf, sizeof(statBuf), ": %zu | PCG : %zu | : %zu | : %zu Chunks", handInst, pcgInst, totalInst, chunkCount);
		Wui::Label(ctx, { startX, curY }, statBuf, theme.TextMuted, theme.FontSizeSmall);
		curY += 24.0f;
	}
}
