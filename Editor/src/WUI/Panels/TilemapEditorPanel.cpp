#include "wldpch.h"
#include "WUI/Common/PanelTargets.h"
#include "WUI/Panels/TilemapEditorPanel.h"
#include "World/Renderer/TextureAtlas.h"
#include "World/Scene/Components.h"
#include "World/Scene/Entity.h"
#include "World/Core/Log.h"
#include "World/Utils/Paths.h"
#include "World/WUI/WuiWidgets.h"
#include "World/WUI/Widgets/WuiChrome.h"
#include "World/Renderer/Texture/TextureLibrary.h"
#include "World/WUI/WuiTextureRegistry.h"
#include "WUI/Common/AssetReferenceField.h"
#include "World/WUI/WuiLocalization.h"
#include "World/Core/StringPool.h"

#include <filesystem>
#include <algorithm>
#include <sstream>
#include <iomanip>
#include <cmath>

namespace World
{
	namespace
	{
		std::string TileAssetPath(std::string path)
		{
			std::replace(path.begin(), path.end(), '\\', '/');
			if (path.rfind("assets/", 0) == 0)
				path.erase(0, 7);
			return path;
		}

		bool RuleMatchesAtlas(const RuleTile& rule, const std::string& path, size_t count)
		{
			if (!path.empty() && !rule.GetAtlasPath().empty() && TileAssetPath(rule.GetAtlasPath()) != TileAssetPath(path))
				return false;
			return rule.GetDefaultTileId() > 0 && rule.GetDefaultTileId() <= count
				&& std::all_of(rule.GetRules().begin(), rule.GetRules().end(), [count](const RuleTileRule& item) {
					return item.OutputTileId > 0 && item.OutputTileId <= count;
				});
		}

		std::shared_ptr<RuleTile> ReadMapRule(const std::string& path, const std::string& atlasPath,
			const std::shared_ptr<TextureAtlas>& atlas)
		{
			if (path.empty() || !atlas)
				return {};
			const auto logical = TileAssetPath(path);
			const auto disk = logical.rfind("engine/", 0) == 0
				? Paths::EngineContentRoot() / std::filesystem::u8path(logical.substr(7))
				: Paths::AssetRoot() / std::filesystem::u8path(logical);
			auto rule = RuleTile::LoadFromFile(disk.string());
			return rule && RuleMatchesAtlas(*rule, atlasPath, atlas->GetSubTextureCount()) ? rule : nullptr;
		}
	}

	TilemapEditorPanel::TilemapEditorPanel(std::string logicalPath)
		: m_LogicalPath(std::move(logicalPath))
	{
		std::replace(m_LogicalPath.begin(), m_LogicalPath.end(), '\\', '/');
		m_PanelId = "tilemap:" + m_LogicalPath;
		m_PanelTitle = "Tilemap: " + std::filesystem::path(m_LogicalPath).filename().string();
		Reload();
	}

	std::filesystem::path TilemapEditorPanel::ResolvePhysicalPath() const
	{
		std::filesystem::path p(m_LogicalPath);
		if (std::filesystem::exists(p))
			return std::filesystem::absolute(p);
		std::filesystem::path fromProj = Paths::ProjectDir() / p;
		if (std::filesystem::exists(fromProj))
			return std::filesystem::absolute(fromProj);
		std::filesystem::path fromAssetRoot = Paths::AssetRoot() / p;
		if (std::filesystem::exists(fromAssetRoot))
			return std::filesystem::absolute(fromAssetRoot);
		const std::string s = m_LogicalPath;
		if (s.rfind("engine/", 0) == 0 || s.rfind("engine\\", 0) == 0)
		{
			std::filesystem::path stripped = Paths::EngineContentRoot() / s.substr(7);
			if (std::filesystem::exists(stripped))
				return std::filesystem::absolute(stripped);
		}
		if (s.rfind("assets/", 0) == 0 || s.rfind("assets\\", 0) == 0)
		{
			std::filesystem::path stripped = Paths::AssetRoot() / s.substr(7);
			if (std::filesystem::exists(stripped))
				return std::filesystem::absolute(stripped);
		}
		if (!p.is_absolute())
			return Paths::ProjectDir() / p;
		return p;
	}

	void TilemapEditorPanel::EnsureAtlasAndTextureLoaded(std::shared_ptr<TextureAtlas> validated)
	{
		m_EditAtlasPath = m_Tilemap ? m_Tilemap->GetAtlasPath() : std::string();
		if (!validated && m_EditAtlasPath == m_LoadedAtlasPath)
			return;
		m_LoadedAtlasPath = m_EditAtlasPath;
		m_Atlas = validated ? std::move(validated) : (m_EditAtlasPath.empty() ? nullptr : TextureAtlas::LoadFromFile(m_EditAtlasPath));
		m_PaletteScrollY = 0.0f;
		m_HasRectStart = false;
		m_UiTextureId = 0;
		m_GpuTexture.reset();
		if (!m_Atlas || m_SelectedTileId < 1 || static_cast<size_t>(m_SelectedTileId) > m_Atlas->GetSubTextureCount())
			m_SelectedTileId = 1;
		if (m_ActiveRuleTilePath.empty())
			m_ActiveRuleTile.reset();
		if (m_Atlas && !m_Atlas->GetTexturePath().empty())
		{
			m_GpuTexture = TextureLibrary::Get().Get(m_Atlas->GetTexturePath(), true);
			if (m_GpuTexture)
				m_UiTextureId = Wui::WuiTextureRegistry::Get().Register(m_GpuTexture);
		}
	}

	bool TilemapEditorPanel::Reload(std::string* message)
	{
		m_AssetHistory.Clear();
		m_ActiveRuleTile.reset();
		m_ActiveRuleTilePath.clear();
		m_AutoTileMode = false;
		m_Atlas.reset();
		m_LoadedAtlasPath.clear();
		m_GpuTexture.reset();
		m_UiTextureId = 0;
		const auto phys = ResolvePhysicalPath();
		m_Tilemap = Tilemap::LoadFromFile(phys.string());
		if (!m_Tilemap)
		{
			m_StatusFeedback = "Tilemap:" + m_LogicalPath;
			if (message) *message = m_StatusFeedback;
			return false;
		}

		m_EditName = m_Tilemap->GetName();
		m_EditAtlasPath = m_Tilemap->GetAtlasPath();
		m_EditGridW = m_Tilemap->GetWidth();
		m_EditGridH = m_Tilemap->GetHeight();
		m_EditCellW = m_Tilemap->GetCellSize().x;
		m_EditCellH = m_Tilemap->GetCellSize().y;

		EnsureAtlasAndTextureLoaded();
		const auto& rulePath = m_Tilemap->GetRuleTilePath();
		if (!rulePath.empty())
			BindRuleTile(rulePath, ReadMapRule(rulePath, m_EditAtlasPath, m_Atlas), false);
		m_HasRectStart = false;
		m_Dirty = false;
		if (rulePath.empty() || m_ActiveRuleTile)
			m_StatusFeedback = "Ready: Loaded " + std::to_string(m_Tilemap->GetWidth()) + "x"
				+ std::to_string(m_Tilemap->GetHeight()) + " tilemap";
		if (message) *message = m_StatusFeedback;
		return true;
	}

	bool TilemapEditorPanel::Save(std::string* message)
	{
		if (!m_Tilemap)
		{
			m_StatusFeedback = "No tilemap data available to save";
			if (message) *message = m_StatusFeedback;
			return false;
		}

		if (!m_EditName.empty())
			m_Tilemap->SetName(m_EditName);
		m_Tilemap->SetAtlasPath(m_EditAtlasPath);
		m_Tilemap->SetRuleTilePath(m_ActiveRuleTilePath);
		const uint32_t targetW = static_cast<uint32_t>(std::clamp<int64_t>(m_EditGridW, 1, 128));
		const uint32_t targetH = static_cast<uint32_t>(std::clamp<int64_t>(m_EditGridH, 1, 128));
		if (targetW != m_Tilemap->GetWidth() || targetH != m_Tilemap->GetHeight())
			m_Tilemap->Resize(targetW, targetH);
		m_Tilemap->SetCellSize({ std::max(0.05f, m_EditCellW), std::max(0.05f, m_EditCellH) });

		const auto phys = ResolvePhysicalPath();
		if (!m_Tilemap->SaveToFile(phys.string()))
		{
			m_StatusFeedback = "Save failed: " + phys.string();
			if (message) *message = m_StatusFeedback;
			return false;
		}

		Tilemap::ClearCache();
		m_Dirty = false;
		m_StatusFeedback = "Tilemap saved: " + m_LogicalPath;
		if (message) *message = m_StatusFeedback;
		return true;
	}

	void TilemapEditorPanel::RebuildRuleTileFromSlots()
	{
		// A bound rule takes precedence over the editable local slots.
		if (!m_ActiveRuleTilePath.empty())
			return;
		const uint16_t maxTile = (m_Atlas && m_Atlas->GetSubTextureCount() > 0)
			? static_cast<uint16_t>(std::min<size_t>(m_Atlas->GetSubTextureCount(), 65535u))
			: 16u;
		auto clampTile = [maxTile](uint16_t id) -> uint16_t {
			if (id < 1) return 1;
			return static_cast<uint16_t>(((id - 1) % maxTile) + 1);
		};

		const uint16_t nwTile     = clampTile(m_RuleSlotTiles[0]);
		const uint16_t nTile      = clampTile(m_RuleSlotTiles[1]);
		const uint16_t neTile     = clampTile(m_RuleSlotTiles[2]);
		const uint16_t wTile      = clampTile(m_RuleSlotTiles[3]);
		const uint16_t centerTile = clampTile(m_RuleSlotTiles[4]);
		const uint16_t eTile      = clampTile(m_RuleSlotTiles[5]);
		const uint16_t swTile     = clampTile(m_RuleSlotTiles[6]);
		const uint16_t sTile      = clampTile(m_RuleSlotTiles[7]);
		const uint16_t seTile     = clampTile(m_RuleSlotTiles[8]);
		const uint16_t isoTile    = clampTile(m_RuleSlotTiles[9]);
		const uint16_t innerTile  = clampTile(m_RuleSlotTiles[10]);

		RuleTile rt("CustomAutoRule", m_EditAtlasPath, centerTile);
		const uint8_t T = static_cast<uint8_t>(RuleNeighbor::This);
		const uint8_t N = static_cast<uint8_t>(RuleNeighbor::NotThis);
		const uint8_t X = static_cast<uint8_t>(RuleNeighbor::Ignore);

		rt.AddRule({ { X, N, X,  N, N,  X, N, X }, isoTile });

		rt.AddRule({ { X, N, X,  N, T,  X, T, X }, nwTile });
		rt.AddRule({ { X, N, X,  T, N,  X, T, X }, neTile });
		rt.AddRule({ { X, T, X,  N, T,  X, N, X }, swTile });
		rt.AddRule({ { X, T, X,  T, N,  X, N, X }, seTile });

		rt.AddRule({ { X, N, X,  N, T,  X, N, X }, nwTile });
		rt.AddRule({ { X, N, X,  T, N,  X, N, X }, neTile });
		rt.AddRule({ { X, N, X,  N, N,  X, T, X }, nwTile });
		rt.AddRule({ { X, T, X,  N, N,  X, N, X }, swTile });

		rt.AddRule({ { X, N, X,  T, T,  X, T, X }, nTile });
		rt.AddRule({ { X, T, X,  T, T,  X, N, X }, sTile });
		rt.AddRule({ { X, T, X,  N, T,  X, T, X }, wTile });
		rt.AddRule({ { X, T, X,  T, N,  X, T, X }, eTile });

		rt.AddRule({ { X, N, X,  T, T,  X, N, X }, nTile });
		rt.AddRule({ { X, T, X,  N, N,  X, T, X }, wTile });

		rt.AddRule({ { N, T, T,  T, T,  T, T, T }, innerTile });
		rt.AddRule({ { T, T, N,  T, T,  T, T, T }, innerTile });
		rt.AddRule({ { T, T, T,  T, T,  N, T, T }, innerTile });
		rt.AddRule({ { T, T, T,  T, T,  T, T, N }, innerTile });

		rt.AddRule({ { X, T, X,  T, T,  X, T, X }, centerTile });

		m_ActiveRuleTile = std::make_shared<RuleTile>(std::move(rt));
	}

	void TilemapEditorPanel::BindRuleTile(const std::string& path, std::shared_ptr<RuleTile> rule, bool apply)
	{
		m_ActiveRuleTile = std::move(rule);
		m_ActiveRuleTilePath = path;
		if (apply)
			m_Tilemap->SetRuleTilePath(path);
		if (!m_ActiveRuleTile)
		{
			if (!path.empty())
			{
				m_AutoTileMode = false;
				m_StatusFeedback = Wui::Tr("panel.tilemap.rule.invalid", "The rule tile is missing or incompatible with this atlas.");
			}
			else
				m_StatusFeedback = Wui::Tr("panel.tilemap.rule.local", "Local 3x3 rules");
			return;
		}

		const auto& rules = m_ActiveRuleTile->GetRules();
		for (const auto& rule : rules)
		{
			const auto& n = rule.Neighbors;
			if (n[0] == 2 && n[1] == 2 && n[2] == 2 && n[3] == 2 && n[4] == 2 && n[5] == 2 && n[6] == 2 && n[7] == 2)
				m_RuleSlotTiles[9] = rule.OutputTileId;
			else if (n[0] == 2 && n[1] == 2 && n[3] == 2 && n[4] == 1 && n[6] == 1)
				m_RuleSlotTiles[0] = rule.OutputTileId;
			else if (n[1] == 2 && n[2] == 2 && n[3] == 1 && n[4] == 2 && n[6] == 1)
				m_RuleSlotTiles[2] = rule.OutputTileId;
			else if (n[1] == 1 && n[3] == 2 && n[5] == 2 && n[6] == 2 && n[4] == 1)
				m_RuleSlotTiles[6] = rule.OutputTileId;
			else if (n[1] == 1 && n[3] == 1 && n[4] == 2 && n[6] == 2 && n[7] == 2)
				m_RuleSlotTiles[8] = rule.OutputTileId;
			else if (n[1] == 2 && n[3] == 1 && n[4] == 1 && n[6] == 1)
				m_RuleSlotTiles[1] = rule.OutputTileId;
			else if (n[1] == 1 && n[3] == 1 && n[4] == 1 && n[6] == 2)
				m_RuleSlotTiles[7] = rule.OutputTileId;
			else if (n[1] == 1 && n[3] == 2 && n[4] == 1 && n[6] == 1)
				m_RuleSlotTiles[3] = rule.OutputTileId;
			else if (n[1] == 1 && n[3] == 1 && n[4] == 2 && n[6] == 1)
				m_RuleSlotTiles[5] = rule.OutputTileId;
			else if (n[1] == 1 && n[3] == 1 && n[4] == 1 && n[6] == 1)
			{
				if (n[0] == 2 || n[2] == 2 || n[5] == 2 || n[7] == 2)
					m_RuleSlotTiles[10] = rule.OutputTileId;
				else
					m_RuleSlotTiles[4] = rule.OutputTileId;
			}
		}

		m_AutoTileMode = true;
		// Reopening a saved map must not repaint cells.
		if (apply)
			m_Tilemap->ApplyRuleTile(*m_ActiveRuleTile);
		m_StatusFeedback = Wui::Tr("panel.tilemap.rule.bound", "Bound rule tile") + " " + std::filesystem::u8path(path).filename().u8string();
	}

	void TilemapEditorPanel::PaintCell(uint32_t x, uint32_t y, uint16_t tileId, bool setSolid)
	{
		if (!m_Tilemap)
			return;
		m_Tilemap->SetTile(x, y, tileId);
		m_Tilemap->SetSolid(x, y, tileId == 0 ? false : setSolid);
		if (m_AutoTileMode && m_Tilemap)
		{
			if (!m_ActiveRuleTile)
				RebuildRuleTileFromSlots();
			if (m_ActiveRuleTile)
				m_Tilemap->ApplyRuleTileAt(static_cast<int>(x), static_cast<int>(y), *m_ActiveRuleTile);
		}
		m_Dirty = true;
	}

	void TilemapEditorPanel::FillRectCells(uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1, uint16_t tileId, bool setSolid)
	{
		if (!m_Tilemap)
			return;
		m_Tilemap->FillRect(x0, y0, x1, y1, tileId, setSolid);
		m_Dirty = true;
	}

	void TilemapEditorPanel::FloodFillCells(uint32_t startX, uint32_t startY, uint16_t tileId, bool setSolid)
	{
		if (!m_Tilemap)
			return;
		m_Tilemap->FloodFill(startX, startY, tileId, setSolid);
		m_Dirty = true;
	}

	void TilemapEditorPanel::ClearAll()
	{
		if (!m_Tilemap)
			return;
		m_Tilemap->Clear();
		m_HasRectStart = false;
		m_Dirty = true;
		m_StatusFeedback = "Cleared all tiles and collision layers";
	}

	void TilemapEditorPanel::OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host)
	{
		const Wui::WuiTheme& theme = host.Theme();
		Wui::PanelBackground(ctx, rect, theme.PanelBg);

		if (!m_Tilemap)
			m_Tilemap = std::make_shared<Tilemap>(
				std::filesystem::path(m_LogicalPath).stem().string(),
				static_cast<uint32_t>(m_EditGridW), static_cast<uint32_t>(m_EditGridH));

		const bool changedAtlas = m_EditAtlasPath != m_Tilemap->GetAtlasPath();
		EnsureAtlasAndTextureLoaded();
		if (m_Tilemap->GetRuleTilePath() != m_ActiveRuleTilePath || (changedAtlas && !m_ActiveRuleTilePath.empty()))
		{
			const auto& rulePath = m_Tilemap->GetRuleTilePath();
			BindRuleTile(rulePath, ReadMapRule(rulePath, m_EditAtlasPath, m_Atlas), false);
		}

		float curY = rect.Y + 6.0f;

		// 1. Top Bar: Header, logical path, Save button, and Instantiate in Scene button
		const Wui::WuiRect topBar { rect.X + 8.0f, curY, rect.W - 16.0f, 32.0f };
		Wui::BarSurface(ctx, topBar, theme.PanelHeader, theme.Border);
		Wui::Label(ctx, { topBar.X + 10.0f, topBar.Y + 7.0f }, "2D tilemap (Tilemap & Palette Workstation)", theme.Accent, 13.5f);

		std::string pathText = "Asset: " + m_LogicalPath;
		Wui::Label(ctx, { topBar.X + 350.0f, topBar.Y + 8.0f }, pathText, theme.TextMuted, 11.0f);

		const float btnTopW = 126.0f;
		const Wui::WuiRect btnInst { topBar.X + topBar.W - 240.0f, topBar.Y + 4.0f, btnTopW, 24.0f };
		Wui::Tooltip(ctx, btnInst, "Create a tilemap entity in the current scene");
		if (Wui::Button(ctx, Wui::HashId("tilemap.btn.instantiate"), btnInst, "🏗 Place in Current Scene", theme))
		{
			if (m_Dirty)
				Save();
			if (auto scene = host.GetActiveScene())
			{
				const std::string entName = !m_EditName.empty()
					? m_EditName
					: std::filesystem::path(m_LogicalPath).stem().string();
				Entity ent = Entity::CreateEntity(scene.get(), entName);
				ent.AddComponent<TransformComponent>();
				auto& tc = ent.AddComponent<TilemapComponent>();
				tc.Tilemap.Path = StringPool::Get().InternPath(m_LogicalPath);
				tc.CellSize = { m_EditCellW, m_EditCellH };
				tc.GenerateCollision = true;

				auto& rb = ent.AddComponent<RigidBody2DComponent>();
				rb.Type = RigidBody2DComponent::BodyType::Static;

				host.SetSelectedEntity(ent);
				host.MarkDocumentDirty();
				m_StatusFeedback = "Created tilemap entity in the current scene '" + entName + "' with a static rigid body";
			}
			else
			{
				m_StatusFeedback = "No active scene; cannot place the entity";
			}
		}

		const Wui::WuiRect btnSave { topBar.X + topBar.W - 110.0f, topBar.Y + 4.0f, 102.0f, 24.0f };
		Wui::Tooltip(ctx, btnSave, "Save the tilemap (.wtilemap)");
		if (Wui::Button(ctx, Wui::HashId("tilemap.btn.save"), btnSave, m_Dirty ? "💾 Save Map *" : "💾 Save Map", theme))
		{
			Save();
		}

		curY += 38.0f;

		// 2. Tool Strip (Tools: Brush, Eraser, FloodFill, RectFill, CollisionToggle, Options, Clear)
		const Wui::WuiRect toolBar { rect.X + 8.0f, curY, rect.W - 16.0f, 34.0f };
		Wui::PanelBackground(ctx, toolBar, theme.ContentBg, 3.0f);

		float tX = toolBar.X + 8.0f;

		// Brush
		const bool isBrush = (m_ActiveTool == TilePaintTool::Brush);
		const Wui::WuiRect btnBrush { tX, toolBar.Y + 5.0f, 68.0f, 24.0f };
		Wui::Tooltip(ctx, btnBrush, "Brush tool: click or drag to paint the selected tile");
		if (Wui::Button(ctx, Wui::HashId("tilemap.tool.brush"), btnBrush, isBrush ? "✔ Brush" : "🖌 Brush", theme))
		{
			m_ActiveTool = TilePaintTool::Brush;
			m_HasRectStart = false;
		}
		tX += 74.0f;

		// Eraser
		const bool isEraser = (m_ActiveTool == TilePaintTool::Eraser);
		const Wui::WuiRect btnEraser { tX, toolBar.Y + 5.0f, 76.0f, 24.0f };
		Wui::Tooltip(ctx, btnEraser, "Eraser tool: click or drag to remove tiles and collision");
		if (Wui::Button(ctx, Wui::HashId("tilemap.tool.eraser"), btnEraser, isEraser ? "✔ Eraser" : "🧹 Eraser", theme))
		{
			m_ActiveTool = TilePaintTool::Eraser;
			m_HasRectStart = false;
		}
		tX += 82.0f;

		// Flood Fill
		const bool isFlood = (m_ActiveTool == TilePaintTool::FloodFill);
		const Wui::WuiRect btnFlood { tX, toolBar.Y + 5.0f, 76.0f, 24.0f };
		Wui::Tooltip(ctx, btnFlood, "Flood fill tool: fill a connected region with the selected tile");
		if (Wui::Button(ctx, Wui::HashId("tilemap.tool.flood"), btnFlood, isFlood ? "✔ Fill" : "🪣 Fill", theme))
		{
			m_ActiveTool = TilePaintTool::FloodFill;
			m_HasRectStart = false;
		}
		tX += 82.0f;

		// Rect Fill
		const bool isRect = (m_ActiveTool == TilePaintTool::RectFill);
		const Wui::WuiRect btnRect { tX, toolBar.Y + 5.0f, 88.0f, 24.0f };
		Wui::Tooltip(ctx, btnRect, "Rectangle fill tool: click two corners to fill a region");
		if (Wui::Button(ctx, Wui::HashId("tilemap.tool.rect"), btnRect, isRect ? "✔ Rectangle Fill" : "⬜ Rectangle Fill", theme))
		{
			m_ActiveTool = TilePaintTool::RectFill;
			m_HasRectStart = false;
		}
		tX += 94.0f;

		// Collision Toggle Tool
		const bool isCol = (m_ActiveTool == TilePaintTool::CollisionToggle);
		const Wui::WuiRect btnCol { tX, toolBar.Y + 5.0f, 88.0f, 24.0f };
		Wui::Tooltip(ctx, btnCol, "Collision paint tool: toggle collision on the clicked cell");
		if (Wui::Button(ctx, Wui::HashId("tilemap.tool.collision"), btnCol, isCol ? "✔ Collision Paint" : "🧱 Collision Paint", theme))
		{
			m_ActiveTool = TilePaintTool::CollisionToggle;
			m_HasRectStart = false;
		}
		tX += 98.0f;

		// Paint Solid Checkbox
		const Wui::WuiRect btnSolidToggle { tX, toolBar.Y + 5.0f, 130.0f, 24.0f };
		Wui::Tooltip(ctx, btnSolidToggle, "Enable painting collision on tiles.");
		std::string solidStr = m_PaintSolid ? "✔ Paint Collision: On" : "Paint Collision: Off";
		if (Wui::Button(ctx, Wui::HashId("tilemap.btn.paint_solid"), btnSolidToggle, solidStr, theme))
		{
			m_PaintSolid = !m_PaintSolid;
		}
		tX += 136.0f;

		// Show Collision Outline Checkbox
		const Wui::WuiRect btnShowCol { tX, toolBar.Y + 5.0f, 120.0f, 24.0f };
		Wui::Tooltip(ctx, btnShowCol, "Show or hide collision outlines in the tilemap canvas.");
		std::string showColStr = m_ShowCollisionOverlay ? "👁 Show Colliders: On" : "👁 Show Colliders: Off";
		if (Wui::Button(ctx, Wui::HashId("tilemap.btn.show_collision"), btnShowCol, showColStr, theme))
		{
			m_ShowCollisionOverlay = !m_ShowCollisionOverlay;
		}
		tX += 126.0f;

		// Auto-Tile Toggle
		const Wui::WuiRect btnAutoTile { tX, toolBar.Y + 5.0f, 126.0f, 24.0f };
		Wui::Tooltip(ctx, btnAutoTile, "Enable 8-neighbor auto-tiling: painted tiles switch to the matching edge or corner tile");
		std::string autoStr = m_AutoTileMode ? "✔ Auto-tiling: On" : "⚡ Auto-tiling: Off";
		auto autoBtnTheme = theme;
		if (m_AutoTileMode)
		{
			autoBtnTheme.ButtonBg = theme.ActiveBg;
			autoBtnTheme.Border = theme.Accent;
		}
		if (Wui::Button(ctx, Wui::HashId("tilemap.btn.auto_tile"), btnAutoTile, autoStr, autoBtnTheme))
		{
			m_AutoTileMode = !m_AutoTileMode;
			RebuildRuleTileFromSlots();
		}
		tX += 132.0f;

		// Apply Auto-Tile All
		const Wui::WuiRect btnApplyAll { tX, toolBar.Y + 5.0f, 134.0f, 24.0f };
		Wui::Tooltip(ctx, btnApplyAll, "Apply auto-tiling to the whole map");
		if (Wui::Button(ctx, Wui::HashId("tilemap.btn.apply_all"), btnApplyAll, "⚡ Auto-tile Whole Map", theme))
		{
			RebuildRuleTileFromSlots();
			if (m_ActiveRuleTile)
			{
				m_Tilemap->ApplyRuleTile(*m_ActiveRuleTile);
				m_Dirty = true;
				m_StatusFeedback = Wui::Tr("panel.tilemap.rule.applied", "Applied the current rules to the entire map.");
			}
		}
		tX += 140.0f;

		// Clear Grid
		const Wui::WuiRect btnClear { tX, toolBar.Y + 5.0f, 68.0f, 24.0f };
		Wui::Tooltip(ctx, btnClear, "Clear all tiles and collision data");
		if (Wui::Button(ctx, Wui::HashId("tilemap.btn.clear"), btnClear, "🗑 Clear", theme))
		{
			ClearAll();
		}

		curY += 40.0f;
		const float contentH = rect.H - (curY - rect.Y) - 8.0f;
		const float leftW = std::min(340.0f, rect.W * 0.35f);
		const float rightX = rect.X + 8.0f + leftW + 8.0f;
		const float rightW = rect.W - 16.0f - leftW - 8.0f;

		// 3. Left Column: Map Config & Visual Tile Palette
		const Wui::WuiRect leftCol { rect.X + 8.0f, curY, leftW, contentH };
		Wui::PanelBackground(ctx, leftCol, theme.ContentBg, 4.0f);

		float lY = leftCol.Y + 8.0f;
		Wui::Label(ctx, { leftCol.X + 10.0f, lY }, "(Map & Atlas Setup)", theme.Text, 12.0f);
		lY += 22.0f;

		// Grid Topology Dropdown
		Wui::Label(ctx, { leftCol.X + 10.0f, lY + 3.0f }, "Grid topology:", theme.TextMuted, 11.0f);
		const Wui::WuiRect topoRect { leftCol.X + 68.0f, lY, leftCol.W - 76.0f, 22.0f };
		Wui::Tooltip(ctx, topoRect, "Map topology: Orthogonal or 2.5D Isometric");
		const std::vector<std::string> topoOptions = {
			"(Orthogonal)",
			"2.5D (Isometric)",
			"(Hex Pointy)",
			"(Hex Flat)"
		};
		int currentTopo = m_Tilemap ? static_cast<int>(m_Tilemap->GetGridType()) : 0;
		const int beforeTopo = currentTopo;
		if (Wui::Combo(ctx, Wui::HashId("tilemap.field.topology"), topoRect, "Topology", topoOptions, currentTopo, theme)
			&& currentTopo != beforeTopo)
		{
			if (m_Tilemap)
			{
				m_Tilemap->SetGridType(static_cast<TilemapGridType>(currentTopo));
				m_Dirty = true;
			}
		}
		lY += 26.0f;

		const std::string atlasLabel = Wui::Tr("panel.tilemap.atlas", "Tile atlas");
		const float fieldLabelW = std::min(72.0f, leftCol.W * 0.28f);
		const float openBtnW = std::min(72.0f, leftCol.W * 0.24f);
		const float fieldW = leftCol.W - fieldLabelW - openBtnW - 20.0f;
		Wui::LabelWithTerm(ctx, { leftCol.X + 8.0f, lY + 4.0f }, atlasLabel, "", theme.TextMuted,
			theme.FontSizeCaption, theme, fieldLabelW - 4.0f);
		const Wui::WuiRect atlasFieldRect { leftCol.X + 8.0f + fieldLabelW, lY, fieldW, 24.0f };
		Editor::AssetFieldOptions atlasOptions;
		atlasOptions.Extensions = ".watlas";
		atlasOptions.Owner = m_PanelId + "/atlas";
		atlasOptions.AllowClear = m_ActiveRuleTilePath.empty();
		atlasOptions.Tooltip = Wui::Tr("panel.tilemap.atlas.tip", "The atlas must provide all painted tiles and rule outputs. Clear external rules before unlinking it.");
		std::shared_ptr<TextureAtlas> validatedAtlas;
		atlasOptions.ValidateCommit = [this, &validatedAtlas](const std::string& path)
		{
			if (path.empty())
				return m_ActiveRuleTilePath.empty();
			validatedAtlas = TextureAtlas::LoadFromFile(path);
			const size_t count = validatedAtlas ? validatedAtlas->GetSubTextureCount() : 0;
			const auto& tiles = m_Tilemap->GetRawTiles();
			if (validatedAtlas && std::all_of(tiles.begin(), tiles.end(), [count](uint16_t id) { return id <= count; })
				&& (m_ActiveRuleTilePath.empty() ? (!m_ActiveRuleTile || RuleMatchesAtlas(*m_ActiveRuleTile, {}, count))
					: (m_ActiveRuleTile && RuleMatchesAtlas(*m_ActiveRuleTile, path, count))))
				return true;
			m_StatusFeedback = Wui::Tr("panel.tilemap.atlas.invalid", "This atlas does not match the map tiles or the bound rules.");
			return false;
		};
		std::string atlasPath = m_EditAtlasPath;
		if (Editor::AssetReferenceField(ctx, Wui::HashId(atlasOptions.Owner.c_str()), atlasFieldRect, atlasLabel, atlasPath, atlasOptions, host))
		{
			m_AssetHistory.Push(atlasLabel, m_EditAtlasPath, atlasPath,
				[this](const std::string& expected, const std::string& replacement)
				{
					if (!m_Tilemap || m_Tilemap->GetAtlasPath() != expected)
						return false;
					m_Tilemap->SetAtlasPath(replacement);
					EnsureAtlasAndTextureLoaded();
					m_Dirty = true;
					return true;
				});
			m_Tilemap->SetAtlasPath(atlasPath);
			EnsureAtlasAndTextureLoaded(std::move(validatedAtlas));
			m_Dirty = true;
			m_StatusFeedback.clear();
		}

		const Wui::WuiRect btnOpenAtlas { atlasFieldRect.X + atlasFieldRect.W + 4.0f, lY, openBtnW, 22.0f };
		Wui::Tooltip(ctx, btnOpenAtlas, "Open the linked sprite atlas");
		if (Wui::Button(ctx, Wui::HashId("tilemap.btn.open_atlas"), btnOpenAtlas, "Open Atlas", theme))
		{
			if (!m_EditAtlasPath.empty())
				host.OpenAtlasEditor(m_EditAtlasPath);
		}
		lY += 26.0f;

		// Grid Width & Height
		Wui::Label(ctx, { leftCol.X + 10.0f, lY + 3.0f }, "Grid width/height:", theme.TextMuted, 11.0f);
		const float halfFieldW = (leftCol.W - 82.0f) * 0.5f;
		const Wui::WuiRect gwRect { leftCol.X + 68.0f, lY, halfFieldW, 22.0f };
		const Wui::WuiRect ghRect { leftCol.X + 72.0f + halfFieldW, lY, halfFieldW, 22.0f };
		Wui::Tooltip(ctx, gwRect, "Map width in tiles (1-128)");
		Wui::Tooltip(ctx, ghRect, "Map height in tiles (1-128)");
		int64_t oldGW = m_EditGridW;
		int64_t oldGH = m_EditGridH;
		if (Wui::DragInt(ctx, Wui::HashId("tilemap.field.grid_w"), gwRect, m_EditGridW, 1, 128, theme) ||
			Wui::DragInt(ctx, Wui::HashId("tilemap.field.grid_h"), ghRect, m_EditGridH, 1, 128, theme))
		{
			m_EditGridW = std::clamp<int64_t>(m_EditGridW, 1, 128);
			m_EditGridH = std::clamp<int64_t>(m_EditGridH, 1, 128);
			if (m_EditGridW != oldGW || m_EditGridH != oldGH)
			{
				m_Tilemap->Resize(static_cast<uint32_t>(m_EditGridW), static_cast<uint32_t>(m_EditGridH));
				m_Dirty = true;
			}
		}
		lY += 26.0f;

		// Cell Size W & H
		Wui::Label(ctx, { leftCol.X + 10.0f, lY + 3.0f }, "Cell size:", theme.TextMuted, 11.0f);
		const Wui::WuiRect cwRect { leftCol.X + 68.0f, lY, halfFieldW, 22.0f };
		const Wui::WuiRect chRect { leftCol.X + 72.0f + halfFieldW, lY, halfFieldW, 22.0f };
		Wui::Tooltip(ctx, cwRect, "Cell width in meters");
		Wui::Tooltip(ctx, chRect, "Cell height in meters");
		float oldCW = m_EditCellW;
		float oldCH = m_EditCellH;
		if (Wui::DragFloat(ctx, Wui::HashId("tilemap.field.cell_w"), cwRect, m_EditCellW, 0.05f, 0.05f, 64.0f, theme) ||
			Wui::DragFloat(ctx, Wui::HashId("tilemap.field.cell_h"), chRect, m_EditCellH, 0.05f, 0.05f, 64.0f, theme))
		{
			if (m_EditCellW != oldCW || m_EditCellH != oldCH)
			{
				m_Tilemap->SetCellSize({ m_EditCellW, m_EditCellH });
				m_Dirty = true;
			}
		}
		lY += 28.0f;

		const std::string ruleLabel = Wui::Tr("panel.tilemap.rule", "Rule tile");
		Wui::LabelWithTerm(ctx, { leftCol.X + 8.0f, lY + 4.0f }, ruleLabel, "", theme.TextMuted,
			theme.FontSizeCaption, theme, fieldLabelW - 4.0f);
		const Wui::WuiRect rtComboRect { atlasFieldRect.X, lY, fieldW, 24.0f };
		std::shared_ptr<RuleTile> validatedRule;
		Editor::AssetFieldOptions ruleOptions;
		ruleOptions.Extensions = ".wruletile";
		ruleOptions.Owner = m_PanelId + "/rules/" + m_EditAtlasPath;
		ruleOptions.EmptyLabel = Wui::Tr("panel.tilemap.rule.local", "Local 3x3 rules");
		ruleOptions.Tooltip = Wui::Tr("panel.tilemap.rule.tip", "Use a rule tile for this atlas, or clear it to edit local 3x3 rules.");
		ruleOptions.ValidateCommit = [this, &validatedRule](const std::string& path)
		{
			if (path.empty())
				return true;
			validatedRule = ReadMapRule(path, m_EditAtlasPath, m_Atlas);
			if (!validatedRule)
				m_StatusFeedback = Wui::Tr("panel.tilemap.rule.invalid", "The rule tile is missing or incompatible with this atlas.");
			return validatedRule != nullptr;
		};
		std::string rulePath = m_ActiveRuleTilePath;
		if (Editor::AssetReferenceField(ctx, Wui::HashId(ruleOptions.Owner.c_str()), rtComboRect, ruleLabel, rulePath, ruleOptions, host))
		{
			// A binding and the resulting tile IDs are one edit. Don't overwrite later painting or a resize.
			struct RuleBinding
			{
				std::string Path;
				std::shared_ptr<RuleTile> Rule;
				std::array<uint16_t, 11> Slots;
				bool AutoTile;
				uint32_t Width;
				std::vector<uint16_t> Tiles;
			};
			const auto capture = [this]() -> RuleBinding
			{
				return { m_ActiveRuleTilePath, m_ActiveRuleTile, m_RuleSlotTiles, m_AutoTileMode,
					m_Tilemap->GetWidth(), m_Tilemap->GetRawTiles() };
			};
			auto before = capture();
			BindRuleTile(rulePath, std::move(validatedRule), true);
			m_Dirty = true;
			m_AssetHistory.Push(ruleLabel, std::move(before), capture(), [this](const RuleBinding& expected, const RuleBinding& replacement)
			{
				if (!m_Tilemap || m_Tilemap->GetRuleTilePath() != expected.Path || m_Tilemap->GetWidth() != expected.Width
					|| m_Tilemap->GetRawTiles() != expected.Tiles || m_RuleSlotTiles != expected.Slots)
					return false;
				m_Tilemap->SetRuleTilePath(replacement.Path);
				m_ActiveRuleTilePath = replacement.Path;
				m_ActiveRuleTile = replacement.Rule;
				m_RuleSlotTiles = replacement.Slots;
				m_AutoTileMode = replacement.AutoTile;
				for (uint32_t y = 0; y < m_Tilemap->GetHeight(); ++y)
					for (uint32_t x = 0; x < replacement.Width; ++x)
						m_Tilemap->SetTile(x, y, replacement.Tiles[static_cast<size_t>(y) * replacement.Width + x]);
				m_Dirty = true;
				m_StatusFeedback.clear();
				return true;
			});
		}

		const Wui::WuiRect btnOpenRt { rtComboRect.X + rtComboRect.W + 4.0f, lY, openBtnW, 24.0f };
		if (Wui::ActionButton(ctx, Wui::HashId("tilemap.btn.open_ruletile"), btnOpenRt, "Open Rules", theme,
			!m_ActiveRuleTilePath.empty(), "Open the rule tile in the rule tile editor", false))
			host.OpenRuleTileEditor(m_ActiveRuleTilePath);
		lY += 28.0f;

		const bool localRules = m_ActiveRuleTilePath.empty();
		const std::string localTip = Wui::Tr("panel.tilemap.rule.unlink", "Clear the rule tile to edit local rules.");
		Wui::Label(ctx, { leftCol.X + 10.0f, lY }, localRules ? "⚡ Auto-tile 3x3 rules (select a tile below, then click a direction to bind):" : localTip, theme.Accent, 11.0f);
		lY += 18.0f;
		Wui::Label(ctx, { leftCol.X + 10.0f, lY }, "Logic: check neighbors up/down/left/right and switch to edge/corner tiles where no neighbor exists", theme.TextMuted, 10.0f);
		lY += 16.0f;

		{
			struct RuleSlotSpec { int slotIdx; const char* id; const char* name; const char* ruleTip; };
			const RuleSlotSpec gridSlots[9] = {
				{ 0, "tilemap.rule.nw", "↖ Top-Left", "[Top-Left Outer Corner] Top empty + left empty + right/bottom tiles. Click to bind the selected tile to the top-left corner." },
				{ 1, "tilemap.rule.n",  "↑ Top Edge", "[Top Edge] Top empty + left/right/bottom tiles. Click to bind the selected tile to the top edge." },
				{ 2, "tilemap.rule.ne", "↗ Top-Right", "[Top-Right Outer Corner] Top empty + right empty + left/bottom tiles. Click to bind the selected tile to the top-right corner." },
				{ 3, "tilemap.rule.w",  "← Left Edge", "[Left Edge] Left empty + top/bottom/right tiles. Click to bind the selected tile to the left edge." },
				{ 4, "tilemap.rule.c",  "■ Center", "[Center Solid] Surrounded on all four sides. Click to bind the selected tile to the center." },
				{ 5, "tilemap.rule.e",  "→ Right Edge", "[Right Edge] Right empty + top/bottom/left tiles. Click to bind the selected tile to the right edge." },
				{ 6, "tilemap.rule.sw", "↙ Bottom-Left", "[Bottom-Left Outer Corner] Bottom empty + left empty + right/top tiles. Click to bind the selected tile to the bottom-left corner." },
				{ 7, "tilemap.rule.s",  "↓ Bottom Edge", "[Bottom Edge] Bottom empty + left/right/top tiles. Click to bind the selected tile to the bottom edge." },
				{ 8, "tilemap.rule.se", "↘ Bottom-Right", "[Bottom-Right Outer Corner] Bottom empty + right empty + left/top tiles. Click to bind the selected tile to the bottom-right corner." }
			};

			const float matX = leftCol.X + 8.0f;
			const float matW = leftCol.W - 16.0f;
			const float cellW3 = (matW - 8.0f) / 3.0f;
			const float cellH3 = 24.0f;

			for (int r = 0; r < 3; ++r)
			{
				for (int c = 0; c < 3; ++c)
				{
					const int idx = r * 3 + c;
					const auto& spec = gridSlots[idx];
					const uint16_t boundTile = m_RuleSlotTiles[spec.slotIdx];
					const Wui::WuiRect slotRect { matX + c * (cellW3 + 4.0f), lY + r * (cellH3 + 3.0f), cellW3, cellH3 };
					const std::string slotLabel = std::string(spec.name) + " #" + std::to_string(boundTile);
					Wui::Tooltip(ctx, slotRect, spec.ruleTip);
					auto slotTheme = theme;
					if (spec.slotIdx == 4) slotTheme.Border = theme.Accent;
					if (Wui::ActionButton(ctx, Wui::HashId(spec.id), slotRect, slotLabel, slotTheme, localRules, localRules ? spec.ruleTip : localTip, false))
					{
						m_RuleSlotTiles[spec.slotIdx] = static_cast<uint16_t>(std::max(1, m_SelectedTileId));
						RebuildRuleTileFromSlots();
						if (m_Tilemap)
						{
							m_Tilemap->ApplyRuleTile(*m_ActiveRuleTile);
							m_Dirty = true;
						}
						m_StatusFeedback = std::string("Bound rule slot [") + spec.name + "] to tile #" + std::to_string(m_SelectedTileId);
					}
					if (m_UiTextureId != 0 && m_Atlas && boundTile >= 1 && boundTile <= m_Atlas->GetSubTextureCount()
						&& m_Atlas->GetWidth() > 0 && m_Atlas->GetHeight() > 0)
					{
						if (const SubTexture2D* sub = m_Atlas->GetSubTexture(static_cast<size_t>(boundTile - 1)))
						{
							const float invW = 1.0f / static_cast<float>(m_Atlas->GetWidth());
							const float invH = 1.0f / static_cast<float>(m_Atlas->GetHeight());
							const Wui::WuiRect miniThumb { slotRect.X + slotRect.W - 20.0f, slotRect.Y + 3.0f, 18.0f, 18.0f };
							Wui::Image(ctx, miniThumb, m_UiTextureId, {
								sub->PixelRect.x * invW,
								sub->PixelRect.y * invH,
								sub->PixelRect.z * invW,
								sub->PixelRect.w * invH
							}, theme);
						}
					}
				}
			}
			lY += 3 * (cellH3 + 3.0f) + 2.0f;

			// Extra row: Isolated, Inner Corner, Auto-Fill Sequence
			const Wui::WuiRect isoRect   { matX, lY, cellW3, cellH3 };
			const Wui::WuiRect innerRect { matX + (cellW3 + 4.0f), lY, cellW3, cellH3 };
			const Wui::WuiRect seqRect   { matX + 2.0f * (cellW3 + 4.0f), lY, cellW3, cellH3 };

			Wui::Tooltip(ctx, isoRect, "[Isolated Tile] Used when there are no neighbors on any side. Click to bind the selected tile.");
			if (Wui::ActionButton(ctx, Wui::HashId("tilemap.rule.iso"), isoRect, "● Isolated #" + std::to_string(m_RuleSlotTiles[9]), theme, localRules, localRules ? "" : localTip, false))
			{
				m_RuleSlotTiles[9] = static_cast<uint16_t>(std::max(1, m_SelectedTileId));
				RebuildRuleTileFromSlots();
				if (m_Tilemap) { m_Tilemap->ApplyRuleTile(*m_ActiveRuleTile); m_Dirty = true; }
			}

			Wui::Tooltip(ctx, innerRect, "[Inner Corner] Used when all four sides have tiles but a diagonal is missing. Click to bind the selected tile.");
			if (Wui::ActionButton(ctx, Wui::HashId("tilemap.rule.inner"), innerRect, "✚ Inner Corner #" + std::to_string(m_RuleSlotTiles[10]), theme, localRules, localRules ? "" : localTip, false))
			{
				m_RuleSlotTiles[10] = static_cast<uint16_t>(std::max(1, m_SelectedTileId));
				RebuildRuleTileFromSlots();
				if (m_Tilemap) { m_Tilemap->ApplyRuleTile(*m_ActiveRuleTile); m_Dirty = true; }
			}

			Wui::Tooltip(ctx, seqRect, "Assign the selected tiles to the rule slots in sequence");
			if (Wui::ActionButton(ctx, Wui::HashId("tilemap.rule.seq"), seqRect, "↻ Assign Sequentially", theme, localRules, localRules ? "" : localTip, false))
			{
				const uint16_t base = static_cast<uint16_t>(std::max(1, m_SelectedTileId));
				const uint16_t maxT = (m_Atlas && m_Atlas->GetSubTextureCount() > 0)
					? static_cast<uint16_t>(std::min<size_t>(m_Atlas->GetSubTextureCount(), 65535u)) : 16u;
				auto wrapT = [maxT](unsigned v) -> uint16_t { return static_cast<uint16_t>(((v - 1) % maxT) + 1); };
				m_RuleSlotTiles[4]  = wrapT(base);
				m_RuleSlotTiles[0]  = wrapT(base + 1);
				m_RuleSlotTiles[2]  = wrapT(base + 2);
				m_RuleSlotTiles[6]  = wrapT(base + 3);
				m_RuleSlotTiles[8]  = wrapT(base + 4);
				m_RuleSlotTiles[1]  = wrapT(base + 5);
				m_RuleSlotTiles[7]  = wrapT(base + 6);
				m_RuleSlotTiles[3]  = wrapT(base + 7);
				m_RuleSlotTiles[5]  = wrapT(base + 8);
				m_RuleSlotTiles[10] = wrapT(base + 9);
				m_RuleSlotTiles[9]  = wrapT(base + 15);
				RebuildRuleTileFromSlots();
				if (m_Tilemap) { m_Tilemap->ApplyRuleTile(*m_ActiveRuleTile); m_Dirty = true; }
				m_StatusFeedback = "Assigned 3x3 rules sequentially starting at tile #" + std::to_string(base) + "";
			}
			lY += cellH3 + 8.0f;
		}

		// Visual Tile Palette Header
		Wui::Label(ctx, { leftCol.X + 10.0f, lY }, "(Visual Tile Palette)", theme.Accent, 11.5f);
		lY += 20.0f;

		const float palH = std::max(40.0f, leftCol.H - (lY - leftCol.Y) - 6.0f);
		const Wui::WuiRect palRect { leftCol.X + 6.0f, lY, leftCol.W - 12.0f, palH };
		Wui::PanelBackground(ctx, palRect, theme.PanelBg, 3.0f);

		if (m_Atlas && m_Atlas->GetSubTextureCount() > 0)
		{
			const auto& allSubs = m_Atlas->GetAllSubTextures();
			const float rowH = 34.0f;
			const size_t tileCount = std::min<size_t>(allSubs.size(), 65535u);
			const float totalH = static_cast<float>(tileCount) * rowH + 8.0f;
			Wui::BeginScrollArea(ctx, palRect, totalH, m_PaletteScrollY, theme, Wui::HashId("tilemap.scroll.palette"));

			float itemY = palRect.Y - m_PaletteScrollY + 4.0f;
			const float invAtlasW = m_Atlas->GetWidth() > 0 ? (1.0f / static_cast<float>(m_Atlas->GetWidth())) : 1.0f;
			const float invAtlasH = m_Atlas->GetHeight() > 0 ? (1.0f / static_cast<float>(m_Atlas->GetHeight())) : 1.0f;

			for (size_t i = 0; i < tileCount; ++i)
			{
				const int tileId = static_cast<int>(i) + 1;
				const bool selected = (m_SelectedTileId == tileId);
				const auto& sub = allSubs[i];

				const Wui::WuiRect thumbRect { palRect.X + 6.0f, itemY + 2.0f, 28.0f, 28.0f };
				if (m_UiTextureId != 0 && m_Atlas->GetWidth() > 0 && m_Atlas->GetHeight() > 0)
				{
					const float u0 = sub.PixelRect.x * invAtlasW;
					const float v0 = sub.PixelRect.y * invAtlasH;
					const float uW = sub.PixelRect.z * invAtlasW;
					const float vH = sub.PixelRect.w * invAtlasH;
					Wui::Image(ctx, thumbRect, m_UiTextureId, { u0, v0, uW, vH }, theme);
				}
				else
				{
					Wui::PanelBackground(ctx, thumbRect, theme.ContentBg, 2.0f);
				}
				Wui::HighlightOutline(ctx, thumbRect, selected ? theme.Accent : theme.Border, 2.0f, 1.0f);

				const Wui::WuiRect itemBtnRect { palRect.X + 38.0f, itemY + 2.0f, palRect.W - 44.0f, 28.0f };
				std::string itemLabel = (selected ? "● #" : "  #") + std::to_string(tileId) + " " + sub.Name
					+ " [" + std::to_string(static_cast<int>(sub.PixelRect.z)) + "x"
					+ std::to_string(static_cast<int>(sub.PixelRect.w)) + "]";

				const std::string itemId = m_PanelId + "/palette/" + m_EditAtlasPath + "/" + std::to_string(i);
				if (Wui::Button(ctx, Wui::HashId(itemId.c_str()), itemBtnRect, itemLabel, theme))
				{
					m_SelectedTileId = tileId;
					if (m_ActiveTool == TilePaintTool::Eraser)
						m_ActiveTool = TilePaintTool::Brush;
				}
				if (selected)
				{
					Wui::HighlightOutline(ctx, itemBtnRect, theme.Accent, 2.0f, 1.0f);
				}

				itemY += rowH;
			}
			Wui::EndScrollArea(ctx);
		}
		else
		{
			Wui::Label(ctx, { palRect.X + 16.0f, palRect.Y + 16.0f }, "No valid atlas linked, or the atlas has no sub-slices", theme.TextMuted, 11.5f);
		}

		// 4. Right Column: Interactive 2D Tile Grid Canvas + Viewport Zoom/Pan + Status Bar
		const Wui::WuiRect rightCol { rightX, curY, rightW, contentH };
		Wui::PanelBackground(ctx, rightCol, theme.ContentBg, 4.0f);

		std::string toolTitle = "(Brush)";
		if (m_ActiveTool == TilePaintTool::Eraser) toolTitle = "(Eraser)";
		else if (m_ActiveTool == TilePaintTool::FloodFill) toolTitle = "(Flood Fill)";
		else if (m_ActiveTool == TilePaintTool::RectFill) toolTitle = "(Rect Fill)";
		else if (m_ActiveTool == TilePaintTool::CollisionToggle) toolTitle = "(Collision)";

		// 4.1 Canvas Viewport Toolbar (Tool Status on left, Zoom Controls on right)
		const Wui::WuiRect canvasBar { rightCol.X + 8.0f, rightCol.Y + 6.0f, rightCol.W - 16.0f, 26.0f };
		Wui::PanelBackground(ctx, canvasBar, theme.PanelHeader, 3.0f);

		std::string toolInfo = "2D Grid Canvas - Current tool: " + toolTitle + " | Selected tile #" + std::to_string(m_SelectedTileId);
		Wui::Label(ctx, { canvasBar.X + 8.0f, canvasBar.Y + 5.0f }, toolInfo, theme.Accent, 11.5f);

		// Zoom Control Buttons on the right (compact footprint to prevent canvas clipping)
		const float zoomCtrlW = 210.0f;
		float zX = std::max(canvasBar.X + 160.0f, canvasBar.X + canvasBar.W - zoomCtrlW);
		const std::string zoomPercentStr = "Zoom: " + std::to_string(static_cast<int>(std::round(m_Zoom * 100.0f))) + "%";
		Wui::Label(ctx, { zX, canvasBar.Y + 6.0f }, zoomPercentStr, theme.Text, 11.0f);
		zX += 64.0f;

		const Wui::WuiRect btnZoomIn { zX, canvasBar.Y + 2.0f, 32.0f, 22.0f };
		Wui::Tooltip(ctx, btnZoomIn, "Zoom in on the map canvas");
		if (Wui::Button(ctx, Wui::HashId("tilemap.btn.zoom_in"), btnZoomIn, "+", theme))
		{
			SetZoom(m_Zoom * 1.25f);
		}
		zX += 36.0f;

		const Wui::WuiRect btnZoomOut { zX, canvasBar.Y + 2.0f, 32.0f, 22.0f };
		Wui::Tooltip(ctx, btnZoomOut, "Zoom out of the map canvas");
		if (Wui::Button(ctx, Wui::HashId("tilemap.btn.zoom_out"), btnZoomOut, "-", theme))
		{
			SetZoom(m_Zoom * 0.8f);
		}
		zX += 36.0f;

		const Wui::WuiRect btnFit { zX, canvasBar.Y + 2.0f, 44.0f, 22.0f };
		Wui::Tooltip(ctx, btnFit, "Fit the map to the view");
		if (Wui::Button(ctx, Wui::HashId("tilemap.btn.zoom_fit"), btnFit, "⟲ Fit", theme))
		{
			ResetView();
		}
		zX += 48.0f;

		// [1:1]
		const Wui::WuiRect btn11 { zX, canvasBar.Y + 2.0f, 26.0f, 22.0f };
		Wui::Tooltip(ctx, btn11, "Reset zoom to 100%");
		if (Wui::Button(ctx, Wui::HashId("tilemap.btn.zoom_100"), btn11, "1:1", theme))
		{
			m_Zoom = 1.0f;
		}

		// 4.2 Interactive Canvas Surface
		const Wui::WuiRect innerCanvas { rightCol.X + 8.0f, rightCol.Y + 36.0f, rightCol.W - 16.0f, std::max(60.0f, rightCol.H - 64.0f) };
		Wui::DrawPanelSurface(ctx, innerCanvas, theme);

		// Handle Mouse Wheel Zooming (centered on mouse cursor)
		if (ctx.IsHovered(innerCanvas))
		{
			const float wheel = ctx.Input().Wheel;
			if (wheel != 0.0f)
			{
				const float oldZoom = m_Zoom;
				const float factor = (wheel > 0.0f) ? 1.15f : 0.87f;
				const float newZoom = std::clamp(m_Zoom * factor, 0.2f, 8.0f);
				if (std::abs(newZoom - oldZoom) > 0.001f)
				{
					const glm::vec2 mouse = ctx.Input().MousePos;
					const float centerRelX = mouse.x - (innerCanvas.X + innerCanvas.W * 0.5f);
					const float centerRelY = mouse.y - (innerCanvas.Y + innerCanvas.H * 0.5f);
					m_PanX = (m_PanX - centerRelX) * (newZoom / oldZoom) + centerRelX;
					m_PanY = (m_PanY - centerRelY) * (newZoom / oldZoom) + centerRelY;
					m_Zoom = newZoom;
				}
			}

			// Handle Right-Click or Middle-Click Pan Drag
		}

		const auto document = PanelTargets::Id(m_LogicalPath);
		const auto right = PanelTargets::Drag(ctx, "tilemap.pan", innerCanvas, {}, document, 1);
		const auto middle = PanelTargets::Drag(ctx, "tilemap.pan", innerCanvas, {}, document, 2);
		const auto& pan = middle.Pressed || PanelTargets::Tracking(middle) ? middle : right;
		if (pan.Pressed)
		{
			m_IsPanning = true;
			m_PanStartMouse = pan.PressPosition;
			m_PanStartPanX = m_PanX;
			m_PanStartPanY = m_PanY;
		}
		if (m_IsPanning && PanelTargets::Tracking(pan))
		{
			const glm::vec2 delta = PanelTargets::Position(pan, ctx) - m_PanStartMouse;
			m_PanX = m_PanStartPanX + delta.x;
			m_PanY = m_PanStartPanY + delta.y;
		}
		m_IsPanning = pan.Held;

		const uint32_t gridW = std::max(1u, m_Tilemap->GetWidth());
		const uint32_t gridH = std::max(1u, m_Tilemap->GetHeight());
		const float availW = std::max(32.0f, innerCanvas.W - 24.0f);
		const float availH = std::max(32.0f, innerCanvas.H - 24.0f);
		const float baseCellPx = std::max(4.0f, std::floor(std::min(availW / static_cast<float>(gridW), availH / static_cast<float>(gridH))));
		const float cellPx = std::max(2.0f, baseCellPx * m_Zoom);
		const float totalGridPxW = cellPx * static_cast<float>(gridW);
		const float totalGridPxH = cellPx * static_cast<float>(gridH);
		const float gridOriginX = innerCanvas.X + (innerCanvas.W - totalGridPxW) * 0.5f + m_PanX;
		const float gridOriginY = innerCanvas.Y + (innerCanvas.H - totalGridPxH) * 0.5f + m_PanY;
		const Wui::WuiRect gridBounds { gridOriginX, gridOriginY, totalGridPxW, totalGridPxH };

		Wui::PanelBackground(ctx, innerCanvas, theme.PanelBg, 1.0f);

		const float invAtlasW = (m_Atlas && m_Atlas->GetWidth() > 0) ? (1.0f / static_cast<float>(m_Atlas->GetWidth())) : 1.0f;
		const float invAtlasH = (m_Atlas && m_Atlas->GetHeight() > 0) ? (1.0f / static_cast<float>(m_Atlas->GetHeight())) : 1.0f;

		const std::vector<MergedColliderRect> mergedRects = m_Tilemap->ComputeMergedColliderRects();

		{
			Wui::ClipScope canvasClip(ctx, innerCanvas);

			const TilemapGridType activeGridType = m_Tilemap ? m_Tilemap->GetGridType() : TilemapGridType::Orthogonal;
			const glm::vec2 canvasCenter {
				innerCanvas.X + innerCanvas.W * 0.5f + m_PanX,
				innerCanvas.Y + innerCanvas.H * 0.5f + m_PanY
			};
			glm::vec2 topoCellSize { cellPx, cellPx };
			if (activeGridType == TilemapGridType::Isometric)
				topoCellSize = { cellPx * 1.4f, cellPx * 0.7f };
			else if (activeGridType == TilemapGridType::HexagonalPointy || activeGridType == TilemapGridType::HexagonalFlat)
				topoCellSize = { cellPx * 1.05f, cellPx * 1.05f };

			auto getCellScreenRect = [&](uint32_t x, uint32_t y) -> Wui::WuiRect
			{
				if (activeGridType == TilemapGridType::Orthogonal)
				{
					return {
						gridOriginX + static_cast<float>(x) * cellPx,
						gridOriginY + static_cast<float>(y) * cellPx,
						cellPx,
						cellPx
					};
				}
				const glm::vec2 local = TilemapGridUtils::GridToLocal(
					static_cast<int>(x), static_cast<int>(y), activeGridType, topoCellSize, gridW, gridH);
				const float sx = canvasCenter.x + local.x;
				const float sy = canvasCenter.y - local.y;
				const float drawW = (activeGridType == TilemapGridType::Isometric) ? topoCellSize.x * 0.72f : topoCellSize.x * 0.78f;
				const float drawH = (activeGridType == TilemapGridType::Isometric) ? topoCellSize.y * 0.95f : topoCellSize.y * 0.78f;
				return { sx - drawW * 0.5f, sy - drawH * 0.5f, drawW, drawH };
			};

			auto drawCellPolygonOutline = [&](uint32_t x, uint32_t y, const Wui::WuiColor& color, float thickness)
			{
				const auto poly = TilemapGridUtils::GetCellPolygon(
					static_cast<int>(x), static_cast<int>(y), activeGridType, topoCellSize, gridW, gridH);
				for (size_t k = 0; k < poly.size(); ++k)
				{
					const size_t next = (k + 1) % poly.size();
					const glm::vec2 p0 { canvasCenter.x + poly[k].x, canvasCenter.y - poly[k].y };
					const glm::vec2 p1 { canvasCenter.x + poly[next].x, canvasCenter.y - poly[next].y };
					Wui::LineSegment(ctx, p0, p1, color, thickness);
				}
			};

			for (uint32_t y = 0; y < gridH; ++y)
			{
				for (uint32_t x = 0; x < gridW; ++x)
				{
					const Wui::WuiRect cellRect = getCellScreenRect(x, y);

					if (cellRect.X + cellRect.W < innerCanvas.X - 32.0f || cellRect.X > innerCanvas.X + innerCanvas.W + 32.0f ||
						cellRect.Y + cellRect.H < innerCanvas.Y - 32.0f || cellRect.Y > innerCanvas.Y + innerCanvas.H + 32.0f)
					{
						continue;
					}

					const uint16_t tileId = m_Tilemap->GetTile(x, y);
					if (tileId > 0)
					{
						if (m_UiTextureId != 0 && m_Atlas && tileId <= m_Atlas->GetSubTextureCount()
							&& m_Atlas->GetWidth() > 0 && m_Atlas->GetHeight() > 0)
						{
							if (const SubTexture2D* sub = m_Atlas->GetSubTexture(static_cast<size_t>(tileId - 1)))
							{
								const float u0 = sub->PixelRect.x * invAtlasW;
								const float v0 = sub->PixelRect.y * invAtlasH;
								const float uW = sub->PixelRect.z * invAtlasW;
								const float vH = sub->PixelRect.w * invAtlasH;
								Wui::Image(ctx, cellRect, m_UiTextureId, { u0, v0, uW, vH }, theme);
							}
						}
						else
						{
							Wui::PanelBackground(ctx,
								{ cellRect.X + 1.0f, cellRect.Y + 1.0f, std::max(1.0f, cellRect.W - 2.0f), std::max(1.0f, cellRect.H - 2.0f) },
								theme.Accent, 1.0f);
						}
					}

					if (m_ShowCollisionOverlay && m_Tilemap->IsSolid(x, y))
					{
						if (activeGridType == TilemapGridType::Orthogonal)
						{
							Wui::HighlightOutline(ctx,
								{ cellRect.X + 1.0f, cellRect.Y + 1.0f, std::max(1.0f, cellRect.W - 2.0f), std::max(1.0f, cellRect.H - 2.0f) },
								{ 0.95f, 0.38f, 0.18f, 0.85f }, 1.0f, 1.5f);
						}
						else
						{
							drawCellPolygonOutline(x, y, { 0.95f, 0.38f, 0.18f, 0.90f }, 1.8f);
						}
					}
				}
			}

			const Wui::WuiColor gridLineCol { 0.38f, 0.42f, 0.48f, 0.40f };
			if (activeGridType == TilemapGridType::Orthogonal)
			{
				for (uint32_t x = 0; x <= gridW; ++x)
				{
					const float lx = gridOriginX + static_cast<float>(x) * cellPx;
					if (lx >= innerCanvas.X && lx <= innerCanvas.X + innerCanvas.W)
					{
						const float ly0 = std::max(innerCanvas.Y, gridOriginY);
						const float ly1 = std::min(innerCanvas.Y + innerCanvas.H, gridOriginY + totalGridPxH);
						if (ly1 > ly0)
							Wui::LineSegment(ctx, { lx, ly0 }, { lx, ly1 }, gridLineCol, 1.0f);
					}
				}
				for (uint32_t r = 0; r <= gridH; ++r)
				{
					const float ly = gridOriginY + static_cast<float>(r) * cellPx;
					if (ly >= innerCanvas.Y && ly <= innerCanvas.Y + innerCanvas.H)
					{
						const float lx0 = std::max(innerCanvas.X, gridOriginX);
						const float lx1 = std::min(innerCanvas.X + innerCanvas.W, gridOriginX + totalGridPxW);
						if (lx1 > lx0)
							Wui::LineSegment(ctx, { lx0, ly }, { lx1, ly }, gridLineCol, 1.0f);
					}
				}
			}
			else
			{
				for (uint32_t y = 0; y < gridH; ++y)
				{
					for (uint32_t x = 0; x < gridW; ++x)
					{
						drawCellPolygonOutline(x, y, gridLineCol, 1.0f);
					}
				}
			}

			if (m_ShowCollisionOverlay && activeGridType == TilemapGridType::Orthogonal)
			{
				const Wui::WuiColor mergedCol { 0.20f, 0.95f, 0.42f, 0.95f };
				for (const auto& mr : mergedRects)
				{
					const float sx = gridOriginX + mr.X * cellPx;
					const float sy = gridOriginY + mr.Y * cellPx;
					const float sw = mr.Width * cellPx;
					const float sh = mr.Height * cellPx;
					Wui::HighlightOutline(ctx, { sx, sy, sw, sh }, mergedCol, 2.0f, 2.0f);
				}
			}

			const auto paint = PanelTargets::Drag(ctx, "tilemap.paint", innerCanvas, "Tile canvas",
				PanelTargets::Id(m_LogicalPath + "/" + std::to_string(static_cast<int>(m_ActiveTool)) + "/"
					+ std::to_string(gridW) + "x" + std::to_string(gridH) + "/" + std::to_string(m_SelectedTileId)));
			const glm::vec2 mouse = paint.Pressed ? paint.PressPosition : PanelTargets::Position(paint, ctx);
			if ((paint.Pressed || paint.Released ? innerCanvas.Contains(mouse) : ctx.IsHovered(innerCanvas)) && !m_IsPanning)
			{
				bool hasHoveredCell = false;
				uint32_t gx = 0;
				uint32_t gy = 0;

				if (activeGridType == TilemapGridType::Orthogonal)
				{
					const float relX = mouse.x - gridOriginX;
					const float relY = mouse.y - gridOriginY;
					if (relX >= 0.0f && relX < totalGridPxW && relY >= 0.0f && relY < totalGridPxH)
					{
						gx = static_cast<uint32_t>(relX / cellPx);
						gy = static_cast<uint32_t>(relY / cellPx);
						hasHoveredCell = (gx < gridW && gy < gridH);
					}
				}
				else
				{
					const glm::vec2 localMouse { mouse.x - canvasCenter.x, -(mouse.y - canvasCenter.y) };
					float bestDistSq = 1e30f;
					const float maxRadius = std::max(topoCellSize.x, topoCellSize.y) * 0.55f;
					const float maxRadiusSq = maxRadius * maxRadius;
					for (uint32_t y = 0; y < gridH; ++y)
					{
						for (uint32_t x = 0; x < gridW; ++x)
						{
							const glm::vec2 center = TilemapGridUtils::GridToLocal(
								static_cast<int>(x), static_cast<int>(y), activeGridType, topoCellSize, gridW, gridH);
							const glm::vec2 diff = localMouse - center;
							const float d2 = diff.x * diff.x + diff.y * diff.y;
							if (d2 < bestDistSq && d2 <= maxRadiusSq)
							{
								bestDistSq = d2;
								gx = x;
								gy = y;
								hasHoveredCell = true;
							}
						}
					}
				}

				if (hasHoveredCell && gx < gridW && gy < gridH)
				{
					if (activeGridType == TilemapGridType::Orthogonal)
					{
						const Wui::WuiRect hoverCellRect = getCellScreenRect(gx, gy);
						Wui::HighlightOutline(ctx, hoverCellRect, theme.Accent, 1.0f, 1.5f);
					}
					else
					{
						drawCellPolygonOutline(gx, gy, theme.Accent, 2.2f);
					}

					if (m_ActiveTool == TilePaintTool::RectFill && m_HasRectStart && activeGridType == TilemapGridType::Orthogonal)
					{
						const uint32_t minX = std::min(m_RectStartX, gx);
						const uint32_t maxX = std::max(m_RectStartX, gx);
						const uint32_t minY = std::min(m_RectStartY, gy);
						const uint32_t maxY = std::max(m_RectStartY, gy);
						const float rx = gridOriginX + static_cast<float>(minX) * cellPx;
						const float ry = gridOriginY + static_cast<float>(minY) * cellPx;
						const float rw = static_cast<float>(maxX - minX + 1u) * cellPx;
						const float rh = static_cast<float>(maxY - minY + 1u) * cellPx;
						Wui::HighlightOutline(ctx, { rx, ry, rw, rh }, theme.Accent, 2.0f, 2.0f);
					}

					const bool clicked = paint.Pressed;
					const bool held = PanelTargets::Tracking(paint);
					const uint16_t activeTile = static_cast<uint16_t>(std::max(1, m_SelectedTileId));

					if (m_ActiveTool == TilePaintTool::Brush && (clicked || held))
					{
						PaintCell(gx, gy, activeTile, m_PaintSolid);
					}
					else if (m_ActiveTool == TilePaintTool::Eraser && (clicked || held))
					{
						PaintCell(gx, gy, 0, false);
					}
					else if (m_ActiveTool == TilePaintTool::FloodFill && clicked)
					{
						FloodFillCells(gx, gy, activeTile, m_PaintSolid);
						if (m_AutoTileMode)
						{
							RebuildRuleTileFromSlots();
							if (m_ActiveRuleTile)
								m_Tilemap->ApplyRuleTile(*m_ActiveRuleTile);
						}
					}
					else if (m_ActiveTool == TilePaintTool::RectFill && clicked)
					{
						if (!m_HasRectStart)
						{
							m_HasRectStart = true;
							m_RectStartX = gx;
							m_RectStartY = gy;
							m_StatusFeedback = "Rectangle start: (" + std::to_string(gx) + ", " + std::to_string(gy) + "), click the end point to fill";
						}
						else
						{
							FillRectCells(m_RectStartX, m_RectStartY, gx, gy, activeTile, m_PaintSolid);
							if (m_AutoTileMode)
							{
								RebuildRuleTileFromSlots();
								if (m_ActiveRuleTile)
									m_Tilemap->ApplyRuleTile(*m_ActiveRuleTile);
							}
							m_HasRectStart = false;
							m_StatusFeedback = "Rectangle fill complete";
						}
					}
					else if (m_ActiveTool == TilePaintTool::CollisionToggle && clicked)
					{
						const bool nextSolid = !m_Tilemap->IsSolid(gx, gy);
						m_Tilemap->SetSolid(gx, gy, nextSolid);
						m_Dirty = true;
					}
				}
			}

		}

		// Bottom Status Bar with real-time painted & merged collider counts and zoom feedback
		const uint32_t paintedCount = m_Tilemap->CountPaintedTiles();
		const uint32_t solidCount = m_Tilemap->CountSolidTiles();
		const size_t mergedCount = mergedRects.size();

		std::ostringstream statusLine;
		statusLine << "Painted tiles: " << paintedCount
				   << " | Standalone collision cells: " << solidCount
				   << "-> Box2D :" << mergedCount << " cells"
				   << " | Zoom: " << static_cast<int>(std::round(m_Zoom * 100.0f)) << "%"
				   << " | Tip: mouse wheel zooms; hold right/middle mouse to pan";
		if (!m_StatusFeedback.empty())
			statusLine << "  |  " << m_StatusFeedback;

		// canvasClip pop on scope exit

		Wui::Label(ctx, { rightCol.X + 12.0f, rightCol.Y + rightCol.H - 22.0f }, statusLine.str(), theme.TextMuted, 10.5f);
	}
}
