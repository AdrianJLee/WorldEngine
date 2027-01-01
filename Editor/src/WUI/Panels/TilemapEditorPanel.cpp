#include "wldpch.h"
#include "WUI/Common/EditorViewState.h"
#include "WUI/Panels/SpriteAssetSafety.h"
#include "WUI/Panels/MaterialEditorPanel_DraftIO.h"
#include "WUI/Common/AssetSearchIndex.h"
#include "WUI/Panels/SpriteEditorLayout.h"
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
#include <yaml-cpp/yaml.h>

#include <filesystem>
#include <algorithm>
#include <sstream>
#include <iomanip>
#include <cmath>
#include <string_view>

namespace World
{
	namespace
	{
		// yaml-cpp builds a node for every tile and every collision flag.
		// Bound that working set independently of the runtime's map format.
		constexpr int64_t kMaxEditCells = 512 * 512;
		constexpr uintmax_t kMaxMapBytes = 8 * 1024 * 1024;

		// The serializer writes dimensions before either array. Reject large
		// maps from that bounded prefix before yaml-cpp expands two nodes per
		// cell on the UI thread. Reordered/legacy documents still go through
		// the full deserializer and its mandatory size and shape checks.
		bool HeaderExceedsEditBudget(const std::string& source)
		{
			const std::string_view prefix = std::string_view(source).substr(0, 64 * 1024);
			const auto end = std::min(prefix.find("\nTiles:"), prefix.find("\nCollisionMask:"));
			if (end == std::string_view::npos) return false;
			try
			{
				const auto header = YAML::Load(source.substr(0, end));
				if (!header.IsMap() || !header["Width"] || !header["Height"]) return false;
				const auto width = header["Width"].as<uint32_t>();
				const auto height = header["Height"].as<uint32_t>();
				return !width || !height || static_cast<uint64_t>(width) * height > kMaxEditCells;
			}
			catch (const YAML::Exception&) { return false; }
		}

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

	const char* TilemapEditorPanel::Title() const
	{
		const auto generation = Wui::LocalizationGeneration();
		if (m_PanelTitle.empty() || m_TitleGeneration != generation)
		{
			m_TitleGeneration = generation;
			m_PanelTitle = Wui::Tr("panel.tilemap_prefix", "Tilemap: ") + std::filesystem::u8path(m_LogicalPath).filename().generic_u8string();
		}
		return m_PanelTitle.c_str();
	}

	TilemapEditorPanel::TilemapEditorPanel(std::string logicalPath)
		: m_LogicalPath(std::move(logicalPath))
	{
		std::replace(m_LogicalPath.begin(), m_LogicalPath.end(), '\\', '/');
		m_PanelId = "tilemap:" + m_LogicalPath;
		Reload();
	}

	std::filesystem::path TilemapEditorPanel::ResolvePhysicalPath() const
	{
		return SpriteFiles::Resolve(m_LogicalPath);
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
		try
		{
			const auto file = std::filesystem::canonical(ResolvePhysicalPath());
			if (std::filesystem::file_size(file) > kMaxMapBytes)
				throw std::runtime_error(SpriteFiles::Text("超过 8 MiB 编辑预算，只读。", "Read only. Exceeds 8 MiB editing budget."));
			auto source = SpriteFiles::ReadSource(file);
			auto candidate = std::make_shared<Tilemap>();
			const auto reason = SpriteFiles::Text("格式错误或超过 262144 格的预算。", "Invalid format or more than 262144 cells.");
			if (HeaderExceedsEditBudget(source) || !candidate->DeserializeYaml(source, kMaxEditCells))
				throw std::runtime_error(SpriteFiles::Text("资产无效，原文件受保护。", "Invalid asset. Original protected. ") + reason);
			m_OriginalFile = file;
			m_OriginalBytes = std::move(source);
			m_Tilemap = std::move(candidate);
		}
		catch (const std::exception& error)
		{
			m_StatusFeedback = std::string(error.what()) + " · " + m_LogicalPath;
			if (message) *message = m_StatusFeedback;
			return false;
		}
		ResetAfterLoad();
		m_Dirty = false;
		if (m_Tilemap->GetRuleTilePath().empty() || m_ActiveRuleTile)
			m_StatusFeedback = Wui::TrFormat("panel.sprite_tools.map.loaded", "Loaded {w} × {h} map", { { "w", std::to_string(m_Tilemap->GetWidth()) }, { "h", std::to_string(m_Tilemap->GetHeight()) } });
		if (message) *message = m_StatusFeedback;
		return true;
	}

	void TilemapEditorPanel::ResetAfterLoad()
	{
		m_AssetHistory.Clear();
		m_ActiveRuleTile.reset();
		m_ActiveRuleTilePath.clear();
		m_AutoTileMode = false;
		m_Atlas.reset();
		m_LoadedAtlasPath.clear();
		m_GpuTexture.reset();
		m_UiTextureId = 0;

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
		m_ChooseVersion = false;
	}

	void TilemapEditorPanel::CollectDrafts(PanelHost&, std::vector<EditorDraft>& out)
	{
		if (!m_Dirty || !m_Tilemap) return;
		out.push_back({m_LogicalPath, m_LogicalPath, m_Revision,
			[this](std::string& message) { return Save(&message); },
			[this] { Reload(); },
			[this] { return AssetDraftIO::Pack({m_OriginalBytes, m_Tilemap->SerializeYaml()}); }});
	}

	bool TilemapEditorPanel::RestoreDraft(PanelHost&, const std::string& key, const std::string& bytes, std::string& error)
	{
		std::string baseline, draft;
		auto candidate = std::make_shared<Tilemap>();
		if (key != m_LogicalPath || m_Dirty || !m_Tilemap
			|| !AssetDraftIO::Unpack(bytes, {&baseline, &draft}) || baseline.empty()
			|| !candidate->DeserializeYaml(draft, kMaxEditCells))
		{
			error = SpriteFiles::Text("无法恢复草稿 ", "Cannot restore draft ") + key;
			return false;
		}
		const bool conflict = m_OriginalBytes != baseline;
		m_OriginalBytes = std::move(baseline);
		m_Tilemap = std::move(candidate);
		ResetAfterLoad();
		MarkEdited();
		m_StatusFeedback = conflict ? SpriteFiles::Changed() : SpriteFiles::Text("已恢复草稿", "Draft restored");
		return true;
	}

	bool TilemapEditorPanel::Save(std::string* message)
	{
		if (!m_Tilemap)
		{
			m_StatusFeedback = Wui::Tr("panel.sprite_tools.map.none", "No tilemap data available to save");
			if (message) *message = m_StatusFeedback;
			return false;
		}

		if (!m_EditName.empty())
			m_Tilemap->SetName(m_EditName);
		m_Tilemap->SetAtlasPath(m_EditAtlasPath);
		m_Tilemap->SetRuleTilePath(m_ActiveRuleTilePath);
		if (m_EditGridW != m_Tilemap->GetWidth() || m_EditGridH != m_Tilemap->GetHeight())
		{
			m_StatusFeedback = SpriteFiles::Text("请先确认或取消尺寸调整。", "Confirm or cancel the resize first.");
			if (message) *message = m_StatusFeedback;
			return false;
		}

		if (!SpriteFiles::Save(*m_Tilemap, ResolvePhysicalPath(), m_OriginalFile, m_OriginalBytes, m_StatusFeedback))
		{
			if (message) *message = m_StatusFeedback;
			return false;
		}

		Tilemap::ClearCache();
		m_Dirty = false;
		m_StatusFeedback = Wui::TrFormat("panel.sprite_tools.map.saved", "Saved tilemap {path}", { { "path", m_LogicalPath } });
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
		MarkEdited();
	}

	void TilemapEditorPanel::FillRectCells(uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1, uint16_t tileId, bool setSolid)
	{
		if (!m_Tilemap)
			return;
		m_Tilemap->FillRect(x0, y0, x1, y1, tileId, setSolid);
		MarkEdited();
	}

	void TilemapEditorPanel::FloodFillCells(uint32_t startX, uint32_t startY, uint16_t tileId, bool setSolid)
	{
		if (!m_Tilemap)
			return;
		m_Tilemap->FloodFill(startX, startY, tileId, setSolid);
		MarkEdited();
	}

	void TilemapEditorPanel::ClearAll()
	{
		if (!m_Tilemap)
			return;
		m_Tilemap->Clear();
		m_HasRectStart = false;
		MarkEdited();
		m_StatusFeedback = Wui::Tr("panel.sprite_tools.map.cleared", "Cleared all tiles and collision layers");
	}

	void TilemapEditorPanel::OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host)
	{
		const Wui::WuiTheme& theme = host.Theme();
		Wui::PanelBackground(ctx, rect, theme.PanelBg);

		if (!m_Tilemap)
		{
			const Wui::WuiRect info {rect.X + 8, rect.Y + 8, rect.W - 16, 24};
			SpriteFiles::Readout(ctx, "tilemap.load.error", info, m_StatusFeedback, theme.Danger, theme.FontSizeBody);
			Wui::Tooltip(ctx, info, m_StatusFeedback);
			Editor::AdaptiveToolbar bar(ctx, {rect.X + 8, rect.Y + 40, rect.W - 16, 0});
			const auto retry = SpriteFiles::Text("重试", "Retry");
			const auto copy = SpriteFiles::Text("另存原文件副本", "Save unmodified copy");
			const auto save = Wui::Tr("panel.sprite_tools.tilemap.save", "Save Map");
			Wui::ButtonEx(ctx, Wui::HashId("tilemap.btn.save"), bar.Button(save), save, theme, false, false, m_StatusFeedback);
			if (Wui::Button(ctx, Wui::HashId("tilemap.retry"), bar.Button(retry), retry, theme)) Reload();
			if (Wui::Button(ctx, Wui::HashId("tilemap.copy"), bar.Button(copy), copy, theme))
			{
				try
				{
					const auto source = ResolvePhysicalPath();
					const auto copyTo = SpriteFiles::CopyPath(source);
					if (!SpriteFiles::WritableProjectAsset(copyTo)) throw std::runtime_error(SpriteFiles::WriteFailure());
					std::filesystem::copy_file(source, copyTo);
					Editor::AssetSearch::Invalidate();
					host.Notify(copyTo.generic_u8string());
				}
				catch (const std::exception& e) { host.Notify(e.what()); }
			}
			return;
		}

		const bool changedAtlas = m_EditAtlasPath != m_Tilemap->GetAtlasPath();
		EnsureAtlasAndTextureLoaded();
		if (m_Tilemap->GetRuleTilePath() != m_ActiveRuleTilePath || (changedAtlas && !m_ActiveRuleTilePath.empty()))
		{
			const auto& rulePath = m_Tilemap->GetRuleTilePath();
			BindRuleTile(rulePath, ReadMapRule(rulePath, m_EditAtlasPath, m_Atlas), false);
		}

		if (rect.W < 80 || rect.H < 40) return;
		const auto place = Wui::Tr("asset.atlas.place", "Place in Current Scene");
		const auto save = Wui::Tr("panel.sprite_tools.tilemap.save", "Save Map");
		const SpriteEditor::Header header(ctx, rect, theme, m_LogicalPath, place, save);
		bool placeRequested = false;
		if (!m_ChooseVersion && Wui::ButtonEx(ctx, Wui::HashId("tilemap.btn.instantiate"), header.Place, place, theme,
			!host.IsReadOnlyMode() && m_EditGridW == m_Tilemap->GetWidth() && m_EditGridH == m_Tilemap->GetHeight(), false, Wui::Tr("panel.sprite_tools.tilemap.place_tip", "Create a tilemap in the current scene")))
		{
			m_ChooseVersion = m_Dirty;
			placeRequested = !m_Dirty;
		}
		if (m_ChooseVersion)
		{
			const auto choice = SpriteFiles::ChooseVersion(ctx, {rect.X, header.Bottom, rect.W, rect.H}, theme,
				"tilemap.version", place + " · " + m_LogicalPath);
			if (choice == SpriteFiles::Choice::None) return;
			m_ChooseVersion = false;
			if (choice == SpriteFiles::Choice::Cancel || host.IsReadOnlyMode()) return;
			if (choice == SpriteFiles::Choice::Save && !Save()) { host.Notify(m_StatusFeedback); return; }
			placeRequested = true;
		}
		if (placeRequested)
		{
			Tilemap saved;
			try
			{
				if (std::filesystem::canonical(ResolvePhysicalPath()) != m_OriginalFile
					|| !saved.DeserializeYaml(SpriteFiles::ReadSource(m_OriginalFile))) throw std::runtime_error(SpriteFiles::Changed());
				Tilemap::ClearCache();
			}
			catch (const std::exception& e) { host.Notify(e.what()); return; }
			if (auto scene = host.GetActiveScene())
			{
				const std::string entName = !saved.GetName().empty()
					? saved.GetName()
					: std::filesystem::u8path(m_LogicalPath).stem().u8string();
				Entity ent = Entity::CreateEntity(scene.get(), entName);
				ent.AddComponent<TransformComponent>();
				auto& tc = ent.AddComponent<TilemapComponent>();
				tc.Tilemap.Path = StringPool::Get().InternPath(m_LogicalPath);
				tc.CellSize = saved.GetCellSize();
				tc.GenerateCollision = true;

				auto& rb = ent.AddComponent<RigidBody2DComponent>();
				rb.Type = RigidBody2DComponent::BodyType::Static;

				host.SetSelectedEntity(ent);
				host.MarkDocumentDirty();
				m_StatusFeedback = Wui::TrFormat("panel.sprite_tools.map.placed", "Placed tilemap {name} with a static rigid body", { { "name", entName } });
			}
			else
			{
				m_StatusFeedback = Wui::Tr("panel.sprite_tools.no_scene", "Open a scene before placing an entity.");
			}
		}

		if (Wui::ButtonEx(ctx, Wui::HashId("tilemap.btn.save"), header.Save, save + (m_Dirty ? " *" : ""), theme,
			true, false, Wui::Tr("panel.sprite_tools.tilemap.save_tip", "Save the map (.wtilemap)")))
		{
			Save();
		}

		struct Tool
		{
			const char* Id;
			TilePaintTool Type;
			std::string Label, Tip;
			Wui::WuiRect Bounds {};
		};
		Tool tools[] = {
			{ "tilemap.tool.brush", TilePaintTool::Brush, Wui::Tr("panel.sprite_tools.map.brush", "Brush"),
				Wui::Tr("panel.sprite_tools.map.brush_tip", "Click or drag to paint the selected tile.") },
			{ "tilemap.tool.eraser", TilePaintTool::Eraser, Wui::Tr("panel.sprite_tools.map.eraser", "Eraser"),
				Wui::Tr("panel.sprite_tools.map.eraser_tip", "Click or drag to remove tiles and collision.") },
			{ "tilemap.tool.flood", TilePaintTool::FloodFill, Wui::Tr("panel.sprite_tools.map.fill", "Fill"),
				Wui::Tr("panel.sprite_tools.map.fill_tip", "Fill a connected region with the selected tile.") },
			{ "tilemap.tool.rect", TilePaintTool::RectFill, Wui::Tr("panel.sprite_tools.map.rect", "Rectangle"),
				Wui::Tr("panel.sprite_tools.map.rect_tip", "Click two opposite corners to fill a rectangle.") },
			{ "tilemap.tool.collision", TilePaintTool::CollisionToggle, Wui::Tr("panel.sprite_tools.map.collision", "Collision"),
				Wui::Tr("panel.sprite_tools.map.collision_tip", "Click a cell to toggle collision.") }
		};
		const auto paintSolid = Wui::Tr("panel.sprite_tools.map.solid", "Paint collision");
		const auto showCollision = Wui::Tr("panel.sprite_tools.map.show", "Show colliders");
		const auto autoTile = Wui::Tr("panel.sprite_tools.map.auto", "Auto-tile");
		const auto apply = Wui::Tr("panel.sprite_tools.map.apply", "Apply to map");
		const auto clear = Wui::Tr("panel.sprite_tools.map.clear", "Clear");
		Editor::AdaptiveToolbar strip(ctx, { rect.X + 8, header.Bottom + 8, rect.W - 16, 0 });
		for (auto& tool : tools) tool.Bounds = strip.Button(tool.Label);
		const auto btnSolid = strip.Button(paintSolid);
		const auto btnShow = strip.Button(showCollision);
		const auto btnAuto = strip.Button(autoTile);
		const auto btnApply = strip.Button(apply);
		const auto btnClear = strip.Button(clear);
		const auto bar = strip.Bounds();
		Wui::PanelBackground(ctx, bar, theme.ContentBg, 4);
		for (const auto& tool : tools)
		{
			if (Wui::ButtonEx(ctx, Wui::HashId(tool.Id), tool.Bounds, tool.Label, theme, true, tool.Type == m_ActiveTool, tool.Tip))
			{
				m_ActiveTool = tool.Type;
				m_HasRectStart = false;
			}
		}
		if (Wui::ButtonEx(ctx, Wui::HashId("tilemap.btn.paint_solid"), btnSolid, paintSolid, theme, true, m_PaintSolid,
			Wui::Tr("panel.sprite_tools.map.solid_tip", "Paint collision along with the tile.")))
			m_PaintSolid = !m_PaintSolid;
		if (Wui::ButtonEx(ctx, Wui::HashId("tilemap.btn.show_collision"), btnShow, showCollision, theme, true, m_ShowCollisionOverlay,
			Wui::Tr("panel.sprite_tools.map.show_tip", "Show collision outlines on the map.")))
			m_ShowCollisionOverlay = !m_ShowCollisionOverlay;
		if (Wui::ButtonEx(ctx, Wui::HashId("tilemap.btn.auto_tile"), btnAuto, autoTile, theme, true, m_AutoTileMode,
			Wui::Tr("panel.sprite_tools.map.auto_tip", "Choose edge and corner tiles based on neighboring tiles.")))
		{
			m_AutoTileMode = !m_AutoTileMode;
			RebuildRuleTileFromSlots();
		}
		if (Wui::ButtonEx(ctx, Wui::HashId("tilemap.btn.apply_all"), btnApply, apply, theme, true, false,
			Wui::Tr("panel.sprite_tools.map.apply_tip", "Apply auto-tiling to the whole map.")))
		{
			RebuildRuleTileFromSlots();
			if (m_ActiveRuleTile)
			{
				m_Tilemap->ApplyRuleTile(*m_ActiveRuleTile);
				MarkEdited();
				m_StatusFeedback = Wui::Tr("panel.tilemap.rule.applied", "Applied the current rules to the entire map.");
			}
		}
		if (Wui::ActionButton(ctx, Wui::HashId("tilemap.btn.clear"), btnClear, clear, theme, true,
			Wui::Tr("panel.sprite_tools.map.clear_tip", "Clear all tiles and collision data."), true))
			ClearAll();

		const float bodyY = bar.Y + bar.H + 8;
		if (bodyY + 8 >= rect.Y + rect.H) return;
		SpriteEditor::Columns columns(ctx, { rect.X + 8, bodyY, rect.W - 16, rect.Y + rect.H - bodyY - 8 },
			theme, m_PanelId, 352, 292, 280, 484, 320, m_BodyScroll);
		const auto& leftCol = columns.Left;
		Wui::PanelBackground(ctx, leftCol, theme.ContentBg, 4.0f);

		float lY = leftCol.Y + 8.0f;
		Wui::Label(ctx, { leftCol.X + 10.0f, lY }, Wui::Tr("panel.sprite_tools.map.setup", "Map and atlas"), theme.Text, 12.0f);
		lY += 22.0f;

		const auto topology = Wui::Tr("panel.sprite_tools.map.topology", "Grid type");
		const auto dimensions = Wui::Tr("panel.sprite_tools.map.dimensions", "Map size");
		const auto cellSize = Wui::Tr("panel.sprite_tools.map.cell_size", "Cell size (m)");
		const auto atlasLabel = Wui::Tr("panel.tilemap.atlas", "Tile atlas");
		const auto ruleLabel = Wui::Tr("panel.tilemap.rule", "Rule tile");
		const auto open = Wui::Tr("panel.sprite_tools.map.open", "Open");
		const float fieldLabelW = std::min(leftCol.W * 0.34f, 8 + std::max({
			ctx.MeasureTextWidth(topology, theme.FontSizeCaption), ctx.MeasureTextWidth(dimensions, theme.FontSizeCaption),
			ctx.MeasureTextWidth(cellSize, theme.FontSizeCaption), ctx.MeasureTextWidth(atlasLabel, theme.FontSizeCaption),
			ctx.MeasureTextWidth(ruleLabel, theme.FontSizeCaption) }));
		const float fieldX = leftCol.X + 8 + fieldLabelW;
		const float rowW = std::max(0.0f, leftCol.W - fieldLabelW - 16);
		const auto drawLabel = [&](const std::string& label) {
			Wui::LiteralLabel(ctx, { leftCol.X + 8, lY, fieldLabelW - 4, 24 }, label, theme.TextMuted, theme.FontSizeCaption);
		};
		drawLabel(topology);
		const Wui::WuiRect topoRect { fieldX, lY, rowW, 24 };
		Wui::Tooltip(ctx, topoRect, Wui::Tr("panel.sprite_tools.map.topology_tip", "Choose an orthogonal, isometric or hexagonal grid."));
		const std::vector<std::string> topoOptions = {
			Wui::Tr("panel.sprite_tools.map.orthogonal", "Orthogonal"), Wui::Tr("panel.sprite_tools.map.isometric", "2.5D isometric"),
			Wui::Tr("panel.sprite_tools.map.pointy", "Pointy-top hex"), Wui::Tr("panel.sprite_tools.map.flat", "Flat-top hex")
		};
		int currentTopo = m_Tilemap ? static_cast<int>(m_Tilemap->GetGridType()) : 0;
		const int beforeTopo = currentTopo;
		if (Wui::Combo(ctx, Wui::HashId("tilemap.field.topology"), topoRect, topology, topoOptions, currentTopo, theme)
			&& currentTopo != beforeTopo)
		{
			if (m_Tilemap)
			{
				m_Tilemap->SetGridType(static_cast<TilemapGridType>(currentTopo));
				MarkEdited();
			}
		}
		lY += 28.0f;

		const float openBtnW = std::min(rowW * 0.35f, Editor::ToolbarButtonWidth(ctx, open));
		const float fieldW = std::max(0.0f, rowW - openBtnW - 4);
		drawLabel(atlasLabel);
		const Wui::WuiRect atlasFieldRect { fieldX, lY, fieldW, 24 };
		Editor::AssetFieldOptions atlasOptions;
		atlasOptions.Extensions = ".watlas";
		atlasOptions.Owner = ctx.PanelId() + "/atlas";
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
					MarkEdited();
					return true;
				});
			m_Tilemap->SetAtlasPath(atlasPath);
			EnsureAtlasAndTextureLoaded(std::move(validatedAtlas));
			MarkEdited();
			m_StatusFeedback.clear();
		}

		const Wui::WuiRect btnOpenAtlas { atlasFieldRect.X + atlasFieldRect.W + 4.0f, lY, openBtnW, 24.0f };
		Wui::Tooltip(ctx, btnOpenAtlas, Wui::Tr("panel.sprite_tools.map.open_atlas", "Open the linked sprite atlas"));
		if (Wui::Button(ctx, Wui::HashId("tilemap.btn.open_atlas"), btnOpenAtlas, open, theme))
		{
			if (!m_EditAtlasPath.empty())
				host.OpenAtlasEditor(m_EditAtlasPath);
		}
		lY += 28.0f;

		// Grid Width & Height
		drawLabel(dimensions);
		const float halfFieldW = std::max(0.0f, rowW - 4) * 0.5f;
		const Wui::WuiRect gwRect { fieldX, lY, halfFieldW, 24 };
		const Wui::WuiRect ghRect { fieldX + 4 + halfFieldW, lY, halfFieldW, 24 };
		const auto limitHint = SpriteFiles::Text("宽 × 高最多 262144 格。确认后调整尺寸。", "Width × height up to 262144 cells. Confirm to resize.");
		Wui::Tooltip(ctx, gwRect, limitHint);
		Wui::Tooltip(ctx, ghRect, limitHint);
		Wui::DragInt(ctx, Wui::HashId("tilemap.field.grid_w"), gwRect, m_EditGridW, 1, kMaxEditCells, theme);
		Wui::DragInt(ctx, Wui::HashId("tilemap.field.grid_h"), ghRect, m_EditGridH, 1, kMaxEditCells, theme);
		lY += 28;
		if (m_EditGridW != m_Tilemap->GetWidth() || m_EditGridH != m_Tilemap->GetHeight())
		{
			const bool valid = m_EditGridW > 0 && m_EditGridH > 0 && m_EditGridW <= kMaxEditCells / m_EditGridH;
			uint32_t tiles = 0, collisions = 0;
			for (uint32_t y = 0; y < m_Tilemap->GetHeight(); ++y)
				for (uint32_t x = 0; x < m_Tilemap->GetWidth(); ++x)
					if (x >= m_EditGridW || y >= m_EditGridH)
					{
						tiles += m_Tilemap->GetTile(x, y) != 0;
						collisions += m_Tilemap->IsSolid(x, y);
					}
			const auto loss = !valid ? limitHint : SpriteFiles::Text("将移除图块 ", "Tiles lost ") + std::to_string(tiles)
				+ SpriteFiles::Text(" · 碰撞格 ", " · Collisions lost ") + std::to_string(collisions);
			const Wui::WuiRect warning {leftCol.X + 8, lY, leftCol.W - 16, 24};
			SpriteFiles::Readout(ctx, "tilemap.resize.loss", warning, loss, (tiles || collisions || !valid) ? theme.Danger : theme.Text, theme.FontSizeBody);
			Wui::Tooltip(ctx, warning, loss);
			lY += 28;
			const float width = (warning.W - 4) * 0.5f;
			if (Wui::Button(ctx, Wui::HashId("tilemap.resize.cancel"), {warning.X, lY, width, 24},
				SpriteFiles::Text("取消", "Cancel"), theme))
			{
				m_EditGridW = m_Tilemap->GetWidth();
				m_EditGridH = m_Tilemap->GetHeight();
			}
			if (Wui::ButtonEx(ctx, Wui::HashId("tilemap.resize.confirm"), {warning.X + width + 4, lY, width, 24},
				SpriteFiles::Text("确认调整", "Resize"), theme, valid, false, loss))
			{
				m_Tilemap->Resize(static_cast<uint32_t>(m_EditGridW), static_cast<uint32_t>(m_EditGridH));
				m_HasRectStart = false;
				m_AssetHistory.Clear();
				MarkEdited();
			}
			lY += 28;
		}

		// Cell Size W & H
		drawLabel(cellSize);
		const Wui::WuiRect cwRect { fieldX, lY, halfFieldW, 24 };
		const Wui::WuiRect chRect { fieldX + 4 + halfFieldW, lY, halfFieldW, 24 };
		Wui::Tooltip(ctx, cwRect, Wui::Tr("panel.sprite_tools.map.cell_w", "Cell width in meters"));
		Wui::Tooltip(ctx, chRect, Wui::Tr("panel.sprite_tools.map.cell_h", "Cell height in meters"));
		float oldCW = m_EditCellW;
		float oldCH = m_EditCellH;
		const bool cellWidthChanged = Wui::DragFloat(ctx, Wui::HashId("tilemap.field.cell_w"), cwRect, m_EditCellW, 0.01f, std::min(0.0001f, oldCW), std::max(64.0f, oldCW), theme);
		const bool cellHeightChanged = Wui::DragFloat(ctx, Wui::HashId("tilemap.field.cell_h"), chRect, m_EditCellH, 0.01f, std::min(0.0001f, oldCH), std::max(64.0f, oldCH), theme);
		if (cellWidthChanged || cellHeightChanged)
		{
			if (m_EditCellW != oldCW || m_EditCellH != oldCH)
			{
				m_Tilemap->SetCellSize({ m_EditCellW, m_EditCellH });
				MarkEdited();
			}
		}
		lY += 28.0f;

		drawLabel(ruleLabel);
		const Wui::WuiRect rtComboRect { atlasFieldRect.X, lY, fieldW, 24.0f };
		std::shared_ptr<RuleTile> validatedRule;
		Editor::AssetFieldOptions ruleOptions;
		ruleOptions.Extensions = ".wruletile";
		ruleOptions.Owner = ctx.PanelId() + "/rules/" + m_EditAtlasPath;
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
			MarkEdited();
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
				MarkEdited();
				m_StatusFeedback.clear();
				return true;
			});
		}

		const Wui::WuiRect btnOpenRt { rtComboRect.X + rtComboRect.W + 4.0f, lY, openBtnW, 24.0f };
		if (Wui::ActionButton(ctx, Wui::HashId("tilemap.btn.open_ruletile"), btnOpenRt, open, theme,
			!m_ActiveRuleTilePath.empty(), Wui::Tr("panel.sprite_tools.map.open_rule", "Open the rule tile in the rule tile editor"), false))
			host.OpenRuleTileEditor(m_ActiveRuleTilePath);
		lY += 28.0f;

		const bool localRules = m_ActiveRuleTilePath.empty();
		const std::string localTip = Wui::Tr("panel.tilemap.rule.unlink", "Clear the rule tile to edit local rules.");
		Wui::LiteralLabel(ctx, { leftCol.X + 8, lY, leftCol.W - 16, 20 },
			localRules ? Wui::Tr("panel.sprite_tools.map.rules", "3×3 rules · Select a tile, then assign a direction") : localTip, theme.Accent, theme.FontSizeCaption);
		lY += 20;
		Wui::LiteralLabel(ctx, { leftCol.X + 8, lY, leftCol.W - 16, 20 },
			Wui::Tr("panel.sprite_tools.map.logic", "Missing neighbors determine edges and corners."), theme.TextMuted, theme.FontSizeCaption);
		lY += 20;

		{
			struct RuleSlotSpec { int slotIdx; const char* id; std::string name, ruleTip; };
			const RuleSlotSpec gridSlots[9] = {
				{ 0, "tilemap.rule.nw", Wui::Tr("panel.sprite_tools.map.nw", "NW"), Wui::Tr("panel.sprite_tools.map.nw_tip", "Top and left empty. Click to bind the selected tile.") },
				{ 1, "tilemap.rule.n", Wui::Tr("panel.sprite_tools.map.n", "N"), Wui::Tr("panel.sprite_tools.map.n_tip", "Top empty. Click to bind the selected tile.") },
				{ 2, "tilemap.rule.ne", Wui::Tr("panel.sprite_tools.map.ne", "NE"), Wui::Tr("panel.sprite_tools.map.ne_tip", "Top and right empty. Click to bind the selected tile.") },
				{ 3, "tilemap.rule.w", Wui::Tr("panel.sprite_tools.map.w", "W"), Wui::Tr("panel.sprite_tools.map.w_tip", "Left empty. Click to bind the selected tile.") },
				{ 4, "tilemap.rule.c", Wui::Tr("panel.sprite_tools.map.c", "Center"), Wui::Tr("panel.sprite_tools.map.c_tip", "Tiles on all four sides. Click to bind the selected tile.") },
				{ 5, "tilemap.rule.e", Wui::Tr("panel.sprite_tools.map.e", "E"), Wui::Tr("panel.sprite_tools.map.e_tip", "Right empty. Click to bind the selected tile.") },
				{ 6, "tilemap.rule.sw", Wui::Tr("panel.sprite_tools.map.sw", "SW"), Wui::Tr("panel.sprite_tools.map.sw_tip", "Bottom and left empty. Click to bind the selected tile.") },
				{ 7, "tilemap.rule.s", Wui::Tr("panel.sprite_tools.map.s", "S"), Wui::Tr("panel.sprite_tools.map.s_tip", "Bottom empty. Click to bind the selected tile.") },
				{ 8, "tilemap.rule.se", Wui::Tr("panel.sprite_tools.map.se", "SE"), Wui::Tr("panel.sprite_tools.map.se_tip", "Bottom and right empty. Click to bind the selected tile.") },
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
					const bool showThumb = m_UiTextureId != 0 && m_Atlas && boundTile >= 1 && boundTile <= m_Atlas->GetSubTextureCount()
						&& m_Atlas->GetWidth() > 0 && m_Atlas->GetHeight() > 0 && cellW3 >= ctx.MeasureTextWidth(slotLabel, 15) + 32;
					auto slotTheme = theme;
					if (spec.slotIdx == 4) slotTheme.Border = theme.Accent;
					if (Wui::ActionButton(ctx, Wui::HashId(spec.id), slotRect, slotLabel, slotTheme, localRules, localRules ? spec.ruleTip : localTip, false))
					{
						m_RuleSlotTiles[spec.slotIdx] = static_cast<uint16_t>(std::max(1, m_SelectedTileId));
						RebuildRuleTileFromSlots();
						if (m_Tilemap)
						{
							m_Tilemap->ApplyRuleTile(*m_ActiveRuleTile);
							MarkEdited();
						}
						m_StatusFeedback = Wui::TrFormat("panel.sprite_tools.map.bound", "Bound {slot} to tile #{tile}", { { "slot", spec.name }, { "tile", std::to_string(m_SelectedTileId) } });
					}
					if (showThumb)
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

			Wui::Tooltip(ctx, isoRect, Wui::Tr("panel.sprite_tools.map.isolated_tip", "Bind the selected tile for isolated cells."));
			if (Wui::ActionButton(ctx, Wui::HashId("tilemap.rule.iso"), isoRect, Wui::Tr("panel.sprite_tools.map.isolated", "Isolated #") + std::to_string(m_RuleSlotTiles[9]), theme, localRules, localRules ? "" : localTip, false))
			{
				m_RuleSlotTiles[9] = static_cast<uint16_t>(std::max(1, m_SelectedTileId));
				RebuildRuleTileFromSlots();
				if (m_Tilemap) { m_Tilemap->ApplyRuleTile(*m_ActiveRuleTile); MarkEdited(); }
			}

			Wui::Tooltip(ctx, innerRect, Wui::Tr("panel.sprite_tools.map.inner_tip", "Bind the selected tile for inner corners."));
			if (Wui::ActionButton(ctx, Wui::HashId("tilemap.rule.inner"), innerRect, Wui::Tr("panel.sprite_tools.map.inner", "Inner #") + std::to_string(m_RuleSlotTiles[10]), theme, localRules, localRules ? "" : localTip, false))
			{
				m_RuleSlotTiles[10] = static_cast<uint16_t>(std::max(1, m_SelectedTileId));
				RebuildRuleTileFromSlots();
				if (m_Tilemap) { m_Tilemap->ApplyRuleTile(*m_ActiveRuleTile); MarkEdited(); }
			}

			Wui::Tooltip(ctx, seqRect, Wui::Tr("panel.sprite_tools.map.sequence_tip", "Assign the selected tiles to the rule slots in sequence"));
			if (Wui::ActionButton(ctx, Wui::HashId("tilemap.rule.seq"), seqRect, Wui::Tr("panel.sprite_tools.map.sequence", "Sequence"), theme, localRules, localRules ? "" : localTip, false))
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
				if (m_Tilemap) { m_Tilemap->ApplyRuleTile(*m_ActiveRuleTile); MarkEdited(); }
				m_StatusFeedback = Wui::TrFormat("panel.sprite_tools.map.assigned", "Assigned 3×3 rules starting at tile #{tile}", { { "tile", std::to_string(base) } });
			}
			lY += cellH3 + 8.0f;
		}

		// Visual Tile Palette Header
		Wui::Label(ctx, { leftCol.X + 10.0f, lY }, Wui::Tr("panel.sprite_tools.map.palette", "Tile palette"), theme.Accent, 11.5f);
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
			if (totalH > palRect.H) columns.ReserveWheel(palRect);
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
			Wui::LiteralLabel(ctx, { palRect.X + 8, palRect.Y + 8, palRect.W - 16, 24 }, Wui::Tr("panel.sprite_tools.empty_atlas", "Link an atlas with at least one sprite."), theme.TextMuted, theme.FontSizeCaption);
		}

		// 4. Right Column: Interactive 2D Tile Grid Canvas + Viewport Zoom/Pan + Status Bar
		const auto& rightCol = columns.Right;
		Wui::PanelBackground(ctx, rightCol, theme.ContentBg, 4);
		const auto fit = Wui::Tr("panel.sprite_tools.map.fit", "Fit");
		const auto zoom = std::to_string(static_cast<int>(std::round(m_Zoom * 100))) + "%";
		Editor::AdaptiveToolbar canvasTools(ctx, { rightCol.X + 8, rightCol.Y + 8, rightCol.W - 16, 0 });
		const float zoomToolsW = 44 + 32 + 32 + Editor::ToolbarButtonWidth(ctx, fit) + Editor::ToolbarButtonWidth(ctx, "1:1") + 20;
		const auto toolInfo = canvasTools.Take(std::clamp(rightCol.W - 32 - zoomToolsW, 80.0f, 144.0f));
		const auto zoomInfo = canvasTools.Take(44);
		const auto btnZoomIn = canvasTools.Take(32);
		const auto btnZoomOut = canvasTools.Take(32);
		const auto btnFit = canvasTools.Button(fit);
		const auto btn11 = canvasTools.Button("1:1");
		const auto canvasBar = canvasTools.Bounds();
		Wui::PanelBackground(ctx, canvasBar, theme.PanelHeader, 4);
		for (const auto& tool : tools)
			if (tool.Type == m_ActiveTool)
				Wui::LiteralLabel(ctx, toolInfo, tool.Label + " · #" + std::to_string(m_SelectedTileId), theme.Accent, theme.FontSizeCaption);
		Wui::LiteralLabel(ctx, zoomInfo, zoom, theme.Text, theme.FontSizeCaption);
		Wui::Tooltip(ctx, btnZoomIn, Wui::Tr("panel.sprite_tools.map.zoom_in", "Zoom in on the map canvas"));
		if (Wui::Button(ctx, Wui::HashId("tilemap.btn.zoom_in"), btnZoomIn, "+", theme))
		{
			SetZoom(m_Zoom * 1.25f);
		}

		Wui::Tooltip(ctx, btnZoomOut, Wui::Tr("panel.sprite_tools.map.zoom_out", "Zoom out of the map canvas"));
		if (Wui::Button(ctx, Wui::HashId("tilemap.btn.zoom_out"), btnZoomOut, "-", theme))
		{
			SetZoom(m_Zoom * 0.8f);
		}

		Wui::Tooltip(ctx, btnFit, Wui::Tr("panel.sprite_tools.map.zoom_fit", "Fit the map to the view"));
		if (Wui::Button(ctx, Wui::HashId("tilemap.btn.zoom_fit"), btnFit, fit, theme))
		{
			ResetView();
		}

		Wui::Tooltip(ctx, btn11, Wui::Tr("panel.sprite_tools.map.zoom_reset", "Reset zoom to 100%"));
		if (Wui::Button(ctx, Wui::HashId("tilemap.btn.zoom_100"), btn11, "1:1", theme))
		{
			m_Zoom = 1.0f;
		}

		// 4.2 Interactive Canvas Surface
		const float canvasY = canvasBar.Y + canvasBar.H + 4;
		const Wui::WuiRect innerCanvas { rightCol.X + 8, canvasY, rightCol.W - 16, rightCol.Y + rightCol.H - canvasY - 48 };
		columns.ReserveWheel(innerCanvas);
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

					const Wui::WuiRect bounds = activeGridType == TilemapGridType::Orthogonal
						? cellRect : Wui::WuiRect { cellRect.X - topoCellSize.x * .5f, cellRect.Y - topoCellSize.y * .5f,
							cellRect.W + topoCellSize.x, cellRect.H + topoCellSize.y };
					if (!ctx.ClipAllows(bounds))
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
								theme.Accent, 0.0f);
						}
					}

					if (m_ShowCollisionOverlay && m_Tilemap->IsSolid(x, y))
					{
						if (activeGridType == TilemapGridType::Orthogonal)
						{
							// A rounded WUI outline costs 72 quads per tile.
							// Rectilinear cells and merged bounds have square corners.
							Wui::HighlightOutline(ctx,
								{ cellRect.X + 1.0f, cellRect.Y + 1.0f, std::max(1.0f, cellRect.W - 2.0f), std::max(1.0f, cellRect.H - 2.0f) },
								{ 0.95f, 0.38f, 0.18f, 0.85f }, 0.0f, 1.5f);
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
						const auto cell = getCellScreenRect(x, y);
						if (cell.X + cell.W >= innerCanvas.X - 32 && cell.X <= innerCanvas.X + innerCanvas.W + 32
							&& cell.Y + cell.H >= innerCanvas.Y - 32 && cell.Y <= innerCanvas.Y + innerCanvas.H + 32)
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
					const Wui::WuiRect box { sx, sy, sw, sh };
					if (ctx.ClipAllows(box))
						Wui::HighlightOutline(ctx, box, mergedCol, 0.0f, 2.0f);
				}
			}

			const auto paint = PanelTargets::Drag(ctx, "tilemap.paint", innerCanvas, Wui::Tr("panel.sprite_tools.map.canvas", "Tile canvas"),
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
							m_StatusFeedback = Wui::TrFormat("panel.sprite_tools.map.start", "Start at ({x}, {y}). Click the opposite corner.", { { "x", std::to_string(gx) }, { "y", std::to_string(gy) } });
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
							m_StatusFeedback = Wui::Tr("panel.sprite_tools.map.filled", "Rectangle fill complete");
						}
					}
					else if (m_ActiveTool == TilePaintTool::CollisionToggle && clicked)
					{
						const bool nextSolid = !m_Tilemap->IsSolid(gx, gy);
						m_Tilemap->SetSolid(gx, gy, nextSolid);
						MarkEdited();
					}
				}
			}

		}

		// Bottom Status Bar with real-time painted & merged collider counts and zoom feedback
		const uint32_t paintedCount = m_Tilemap->CountPaintedTiles();
		const uint32_t solidCount = m_Tilemap->CountSolidTiles();
		const size_t mergedCount = mergedRects.size();

		const auto stats = Wui::TrFormat("panel.sprite_tools.map.stats", "Tiles {tiles} · Collision cells {solid} · Box2D shapes {merged}", { { "tiles", std::to_string(paintedCount) }, { "solid", std::to_string(solidCount) }, { "merged", std::to_string(mergedCount) } });
		const auto hint = Wui::Tr("panel.sprite_tools.map.hint", "Scroll to zoom. Drag with the right or middle button to pan.");
		Wui::LiteralLabel(ctx, { rightCol.X + 8, rightCol.Y + rightCol.H - 44, rightCol.W - 16, 20 },
			stats, theme.TextMuted, theme.FontSizeCaption);
		Wui::LiteralLabel(ctx, { rightCol.X + 8, rightCol.Y + rightCol.H - 24, rightCol.W - 16, 20 },
			m_StatusFeedback.empty() ? hint : m_StatusFeedback, theme.TextMuted, theme.FontSizeCaption);
	}
}

namespace World
{
	void TilemapEditorPanel::BindDocumentView(EditorViewState& view)
	{
		view.Copy(m_BodyScroll, m_SelectedTileId, m_ActiveTool, m_PaintSolid, m_ShowCollisionOverlay,
			m_AutoTileMode, m_ActiveRuleTile, m_RuleSlotTiles, m_ActiveRuleTilePath, m_Zoom, m_PanX,
			m_PanY, m_PaletteScrollY);
		view.Fresh(m_IsPanning, m_PanStartMouse, m_PanStartPanX, m_PanStartPanY, m_HasRectStart,
			m_RectStartX, m_RectStartY, m_ChooseVersion);
	}
}
