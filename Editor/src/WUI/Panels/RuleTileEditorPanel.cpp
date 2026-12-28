#include "wldpch.h"
#include "WUI/Panels/RuleTileEditorPanel.h"
#include "WUI/Common/PanelTargets.h"
#include "WUI/Common/AssetReferenceField.h"
#include "World/WUI/WuiLocalization.h"
#include "World/WUI/WuiWidgets.h"
#include "World/WUI/Widgets/WuiChrome.h"
#include "World/Utils/Paths.h"
#include "World/Renderer/Texture/TextureLibrary.h"
#include "World/WUI/WuiTextureRegistry.h"
#include "WUI/Common/EditorPanel.h"
#include <algorithm>
#include <filesystem>
#include <fstream>

namespace World
{
	namespace
	{
		// [0:NW(0,0), 1:N(1,0), 2:NE(2,0), 3:W(0,1), 4:E(2,1), 5:SW(0,2), 6:S(1,2), 7:SE(2,2)]
		int NeighborIndexFromGrid(int col, int row)
		{
			if (row == 0)
			{
				if (col == 0) return 0; // NW
				if (col == 1) return 1; // N
				if (col == 2) return 2; // NE
			}
			else if (row == 1)
			{
				if (col == 0) return 3; // W
				if (col == 2) return 4; // E
			}
			else if (row == 2)
			{
				if (col == 0) return 5; // SW
				if (col == 1) return 6; // S
				if (col == 2) return 7; // SE
			}
			return -1;
		}
	}

	RuleTileEditorPanel::RuleTileEditorPanel(std::string logicalPath)
		: m_LogicalPath(std::move(logicalPath))
	{
		std::replace(m_LogicalPath.begin(), m_LogicalPath.end(), '\\', '/');
		m_PanelId = "ruletile:" + m_LogicalPath;
		m_PanelTitle = "Rule Tile: " + std::filesystem::path(m_LogicalPath).filename().string();
		InitSandbox();
		Reload();
	}

	void RuleTileEditorPanel::InitSandbox()
	{
		std::fill(std::begin(m_Sandbox), std::end(m_Sandbox), 0);
		m_Sandbox[2 * 8 + 3] = 1; m_Sandbox[2 * 8 + 4] = 1;
		m_Sandbox[3 * 8 + 2] = 1; m_Sandbox[3 * 8 + 3] = 1; m_Sandbox[3 * 8 + 4] = 1; m_Sandbox[3 * 8 + 5] = 1;
		m_Sandbox[4 * 8 + 2] = 1; m_Sandbox[4 * 8 + 3] = 1; m_Sandbox[4 * 8 + 4] = 1; m_Sandbox[4 * 8 + 5] = 1;
		m_Sandbox[5 * 8 + 3] = 1; m_Sandbox[5 * 8 + 4] = 1;
	}

	std::filesystem::path RuleTileEditorPanel::ResolvePhysicalPath() const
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

	void RuleTileEditorPanel::EnsureAtlasLoaded(std::shared_ptr<TextureAtlas> validated)
	{
		const std::string path = m_RuleTile ? m_RuleTile->GetAtlasPath() : std::string();
		if (!validated && path == m_LoadedAtlasPath)
			return;
		m_LoadedAtlasPath = path;
		m_AtlasTextureId = 0;
		m_Atlas = validated ? std::move(validated) : (path.empty() ? nullptr : TextureAtlas::LoadFromFile(path));
		m_PaletteScroll = 0.0f;
		if (!m_Atlas || m_SelectedTileId < 1 || static_cast<size_t>(m_SelectedTileId) > m_Atlas->GetSubTextureCount())
			m_SelectedTileId = 1;
		if (m_Atlas && !m_Atlas->GetTexturePath().empty())
		{
			auto gpu = TextureLibrary::Get().Get(m_Atlas->GetTexturePath(), true);
			if (gpu)
				m_AtlasTextureId = Wui::WuiTextureRegistry::Get().Register(gpu);
		}
	}

	bool RuleTileEditorPanel::Reload(std::string* message)
	{
		m_AssetHistory.Clear();
		m_LoadedAtlasPath.clear();
		m_Atlas.reset();
		m_AtlasTextureId = 0;
		const auto phys = ResolvePhysicalPath();
		m_RuleTile = RuleTile::LoadFromFile(phys.string());
		if (!m_RuleTile)
		{
			m_RuleTile = std::make_shared<RuleTile>("CustomRuleTile", "assets/textures/characters/dungeon_atlas.watlas", 1);
			m_RuleTile->AddRule(RuleTileRule {});
			m_StatusFeedback = "Could not read the rule file; created a default rule template: " + m_LogicalPath;
			if (message) *message = m_StatusFeedback;
			return false;
		}

		EnsureAtlasLoaded();
		m_Dirty = false;
		m_StatusFeedback = "Ready: loaded rule tile " + m_RuleTile->GetName() + " (contains " + std::to_string(m_RuleTile->GetRules().size()) + " rules)";
		if (message) *message = m_StatusFeedback;
		return true;
	}

	bool RuleTileEditorPanel::Save(std::string* message)
	{
		if (!m_RuleTile)
		{
			m_StatusFeedback = "No rule tile data to save";
			if (message) *message = m_StatusFeedback;
			return false;
		}

		const auto phys = ResolvePhysicalPath();
		if (!m_RuleTile->SaveToFile(phys.string()))
		{
			m_StatusFeedback = "Failed to save rule tile: " + phys.string();
			if (message) *message = m_StatusFeedback;
			return false;
		}

		m_Dirty = false;
		m_StatusFeedback = "Rule tile saved: " + m_LogicalPath;
		if (message) *message = m_StatusFeedback;
		return true;
	}

	void RuleTileEditorPanel::OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host)
	{
		const Wui::WuiTheme& theme = host.Theme();
		Wui::WuiId baseId = Wui::HashId(m_PanelId.c_str());
		const auto document = PanelTargets::Id(m_LogicalPath);

		if (!m_RuleTile)
		{
			Reload();
			if (!m_RuleTile)
			{
				Wui::Label(ctx, { rect.X + 16.0f, rect.Y + 16.0f }, "Could not load the rule tile asset", theme.Danger, 14.0f);
				return;
			}
		}

		EnsureAtlasLoaded();

		// Rules have no persistent row IDs. Rebinding the file, rebuilding or
		// reordering its rule list invalidates the previous slots as a unit.
		struct RuleOrder
		{
			std::weak_ptr<RuleTile> Asset;
			uint64_t Revision = 0;
		};
		auto& order = ctx.Persist<RuleOrder>(PanelTargets::Id("ruletile.order"), {});
		if (order.Asset.lock() != m_RuleTile)
		{
			order.Asset = m_RuleTile;
			++order.Revision;
		}
		const bool splitBar = rect.W < 864.0f;
		const float barH = splitBar ? 68.0f : 36.0f;
		const Wui::WuiRect barRect { rect.X, rect.Y, rect.W, barH };
		Wui::PanelBackground(ctx, barRect, theme.PanelHeader, 0.0f);
		Wui::LineSegment(ctx, { barRect.X, barRect.Y + barH }, { barRect.X + barRect.W, barRect.Y + barH }, theme.Border, 1.0f);

		float curX = rect.X + 12.0f;
		float btnY = rect.Y + 6.0f;
		const float btnH = 24.0f;

		const std::string title = Wui::Tr("panel.ruletile.workbench", "Rule Tile Workbench");
		const float titleW = std::min(ctx.MeasureTextWidth(title, theme.FontSizeBody) + 8.0f, rect.W * 0.25f);
		Wui::LabelWithTerm(ctx, { curX, btnY + 4.0f }, title, "", theme.Text, theme.FontSizeBody, theme, titleW - 4.0f);
		curX += titleW;
		const std::string atlasLabel = Wui::Tr("panel.ruletile.atlas", "Rule tile atlas");
		const float atlasW = std::clamp(rect.X + rect.W - curX - (splitBar ? 92.0f : 560.0f), 64.0f, 260.0f);
		const Wui::WuiRect atlasRect { curX, btnY, atlasW, btnH };
		std::shared_ptr<TextureAtlas> validated;
		Editor::AssetFieldOptions options;
		options.Extensions = ".watlas";
		options.Owner = m_PanelId + "/atlas";
		options.Tooltip = Wui::Tr("panel.ruletile.atlas.tip", "The atlas must contain the default tile and every rule output.");
		options.ValidateCommit = [this, &validated](const std::string& path)
		{
			if (path.empty())
				return true;
			validated = TextureAtlas::LoadFromFile(path);
			const size_t count = validated ? validated->GetSubTextureCount() : 0;
			const auto& rules = m_RuleTile->GetRules();
			if (m_RuleTile->GetDefaultTileId() > 0 && m_RuleTile->GetDefaultTileId() <= count
				&& std::all_of(rules.begin(), rules.end(), [count](const RuleTileRule& rule) {
					return rule.OutputTileId > 0 && rule.OutputTileId <= count;
				}))
				return true;
			m_StatusFeedback = Wui::Tr("panel.ruletile.atlas.invalid", "This atlas cannot supply every tile used by the rules.");
			return false;
		};
		std::string path = m_RuleTile->GetAtlasPath();
		if (Editor::AssetReferenceField(ctx, Wui::HashId(options.Owner.c_str()), atlasRect, atlasLabel, path, options, host))
		{
			m_AssetHistory.Push(atlasLabel, m_RuleTile->GetAtlasPath(), path,
				[this](const std::string& expected, const std::string& replacement)
				{
					if (!m_RuleTile || m_RuleTile->GetAtlasPath() != expected)
						return false;
					m_RuleTile->SetAtlasPath(replacement);
					EnsureAtlasLoaded();
					m_Dirty = true;
					return true;
				});
			m_RuleTile->SetAtlasPath(path);
			EnsureAtlasLoaded(std::move(validated));
			m_Dirty = true;
			m_StatusFeedback.clear();
		}
		curX += atlasW + 8.0f;
		if (splitBar)
		{
			curX = rect.X + 12.0f;
			btnY += 32.0f;
		}

		std::string defLabel = "Default slice: #" + std::to_string(m_RuleTile->GetDefaultTileId());
		Wui::Label(ctx, { curX, btnY + 4.0f }, defLabel, theme.TextMuted, 12.0f);
		curX += ctx.MeasureTextWidth(defLabel, 12.0f) + 6.0f;

		const Wui::WuiRect btnSetDef { curX, btnY, 78.0f, btnH };
		Wui::Tooltip(ctx, btnSetDef, "Set the slice selected on the right as the default");
		if (Wui::Button(ctx, baseId++, btnSetDef, "Set as Current", theme))
		{
			m_AssetHistory.Clear();
			m_RuleTile->SetDefaultTileId(static_cast<uint16_t>(m_SelectedTileId));
			m_Dirty = true;
		}
		curX += 86.0f;

		const Wui::WuiRect btnTmpl { curX, btnY, 150.0f, btnH };
		const bool canGenerate = m_Atlas && m_SelectedTileId > 0 && m_SelectedTileId <= 65535 - 15
			&& static_cast<size_t>(m_SelectedTileId) + 15 <= m_Atlas->GetSubTextureCount();
		if (Wui::ActionButton(ctx, baseId++, btnTmpl, "⚡ Generate 47-Tile Standard Rules", theme, canGenerate,
			Wui::Tr("panel.ruletile.template.tip", "Generate topology rules using 16 consecutive slices starting at the selection."), false))
		{
			++order.Revision;
			m_AssetHistory.Clear();
			*m_RuleTile = RuleTile::CreateStandard47Template(m_RuleTile->GetName(), m_RuleTile->GetAtlasPath(), static_cast<uint16_t>(m_SelectedTileId));
			m_Dirty = true;
			m_StatusFeedback = "Generated the standard 47-tile auto-tiling rule template";
		}
		curX += 158.0f;

		const Wui::WuiRect btnAddRule { curX, btnY, 82.0f, btnH };
		if (Wui::Button(ctx, baseId++, btnAddRule, "+ Add Rule", theme))
		{
			RuleTileRule newRule {};
			newRule.OutputTileId = static_cast<uint16_t>(m_SelectedTileId);
			m_AssetHistory.Clear();
			m_RuleTile->AddRule(newRule);
			++order.Revision;
			m_Dirty = true;
		}
		curX += 90.0f;

		const Wui::WuiRect btnSave { rect.X + rect.W - 84.0f, rect.Y + 6.0f, 72.0f, btnH };
		auto saveTheme = theme;
		if (m_Dirty) { saveTheme.ButtonBg = theme.ActiveBg; saveTheme.Border = theme.Accent; }
		if (Wui::Button(ctx, Wui::HashId("ruletile.save"), btnSave, "💾 Save", saveTheme))
		{
			Save();
		}

		const float contentY = barRect.Y + barH + 4.0f;
		const float contentH = rect.H - barH - 28.0f;
		const float leftW = std::max(360.0f, (rect.W - 16.0f) * 0.58f);
		const float rightW = rect.W - leftW - 16.0f;

		const Wui::WuiRect leftCol { rect.X + 8.0f, contentY, leftW, contentH };
		const Wui::WuiRect rightCol { leftCol.X + leftCol.W + 8.0f, contentY, rightW, contentH };

		auto& rules = m_RuleTile->GetRules();
		const float cardH = 96.0f;
		const float totalRulesH = static_cast<float>(rules.size()) * (cardH + 8.0f) + 16.0f;

		Wui::Label(ctx, { leftCol.X + 4.0f, leftCol.Y + 2.0f },
			"Rule list (" + std::to_string(rules.size()) + " rules, matched top to bottom):", theme.TextMuted, 12.0f);

		const Wui::WuiRect rulesScrollRect { leftCol.X, leftCol.Y + 22.0f, leftCol.W, leftCol.H - 22.0f };
		Wui::BeginScrollArea(ctx, rulesScrollRect, totalRulesH, m_RulesScroll, theme);

		float cardY = rulesScrollRect.Y + 6.0f - m_RulesScroll;
		int ruleToDelete = -1;
		int ruleToMoveUp = -1;
		int ruleToMoveDown = -1;

		for (size_t rIdx = 0; rIdx < rules.size(); ++rIdx)
		{
			if (cardY + cardH < rulesScrollRect.Y || cardY > rulesScrollRect.Y + rulesScrollRect.H)
			{
				cardY += cardH + 8.0f;
				continue;
			}

			auto& rule = rules[rIdx];
			const Wui::WuiRect card { leftCol.X + 4.0f, cardY, leftCol.W - 12.0f, cardH };
			const auto ruleKey = "ruletile.rule." + std::to_string(rIdx);
			const auto binding = PanelTargets::Id(m_LogicalPath + "/" + std::to_string(order.Revision));
			const auto rowId = PanelTargets::Id(ruleKey);
			if (ctx.RouteActionTarget(rowId, card, "list-item", true, binding).Activated)
				m_SelectedRuleIndex = static_cast<int>(rIdx);
			const bool isCardSelected = static_cast<int>(rIdx) == m_SelectedRuleIndex;

			Wui::PanelBackground(ctx, card, isCardSelected ? theme.ActiveBg : theme.ButtonBg, theme.Radius);
			Wui::HighlightOutline(ctx, card, isCardSelected ? theme.Accent : theme.Border, theme.Radius, isCardSelected ? 2.0f : 1.0f);

			ctx.RegisterFocusable(rowId, card);
			Wui::DrawFocusRing(ctx, card, rowId, theme);
			PanelTargets::Access(rowId, card, "list-item", "Rule " + std::to_string(rIdx + 1), true,
				"output=" + std::to_string(rule.OutputTileId) + " selected=" + std::to_string(isCardSelected));
			const float mX = card.X + 8.0f;
			const float mY = card.Y + 6.0f;
			const float cellSize = 26.0f;
			const float cellGap = 2.0f;

			for (int row = 0; row < 3; ++row)
			{
				for (int col = 0; col < 3; ++col)
				{
					const Wui::WuiRect cRect { mX + col * (cellSize + cellGap), mY + row * (cellSize + cellGap), cellSize, cellSize };
					int nIdx = NeighborIndexFromGrid(col, row);

					if (nIdx < 0)
					{
						Wui::PanelBackground(ctx, cRect, { 0.1f, 0.12f, 0.16f, 1.0f }, 2.0f);
						Wui::HighlightOutline(ctx, cRect, theme.Accent, 2.0f, 1.5f);

						if (m_AtlasTextureId != 0 && m_Atlas && rule.OutputTileId >= 1 && rule.OutputTileId <= m_Atlas->GetSubTextureCount()
							&& m_Atlas->GetWidth() > 0 && m_Atlas->GetHeight() > 0)
						{
							if (const SubTexture2D* sub = m_Atlas->GetSubTexture(static_cast<size_t>(rule.OutputTileId - 1)))
							{
								const float invW = 1.0f / static_cast<float>(m_Atlas->GetWidth());
								const float invH = 1.0f / static_cast<float>(m_Atlas->GetHeight());
								Wui::Image(ctx, cRect, m_AtlasTextureId, {
									sub->PixelRect.x * invW, sub->PixelRect.y * invH,
									sub->PixelRect.z * invW, sub->PixelRect.w * invH
								}, theme);
							}
						}
						else
						{
							Wui::Label(ctx, { cRect.X + 4.0f, cRect.Y + 6.0f }, "#" + std::to_string(rule.OutputTileId), theme.Text, 10.0f);
						}
					}
					else
					{
						static constexpr const char* directions[] = { "NW", "N", "NE", "W", "E", "SW", "S", "SE" };
						const auto id = PanelTargets::Id(ruleKey + ".neighbor." + std::to_string(nIdx));
						const bool editable = !host.IsReadOnlyMode();
						auto& state = rule.Neighbors[nIdx];
						if (ctx.RouteActionTarget(id, cRect, "button", editable, binding).Activated)
						{
							state = static_cast<uint8_t>((state + 1) % 3);
							m_SelectedRuleIndex = static_cast<int>(rIdx);
							m_Dirty = true;
						}
						Wui::WuiColor fillCol { 0.14f, 0.16f, 0.20f, 1.0f };
						Wui::WuiColor textCol = theme.TextMuted;
						const char* glyph = "·";

						if (state == static_cast<uint8_t>(RuleNeighbor::This))
						{
							fillCol = { 0.18f, 0.65f, 0.28f, 1.0f };
							textCol = { 1.0f, 1.0f, 1.0f, 1.0f };
							glyph = "✓";
						}
						else if (state == static_cast<uint8_t>(RuleNeighbor::NotThis))
						{
							fillCol = { 0.78f, 0.22f, 0.22f, 1.0f };
							textCol = { 1.0f, 1.0f, 1.0f, 1.0f };
							glyph = "✕";
						}

						Wui::PanelBackground(ctx, cRect, fillCol, 2.0f);
						Wui::LineSegment(ctx, { cRect.X, cRect.Y }, { cRect.X + cRect.W, cRect.Y }, theme.Border, 0.5f);
						Wui::Label(ctx, { cRect.X + 8.0f, cRect.Y + 5.0f }, glyph, textCol, 12.0f);

						const std::string label = "Rule " + std::to_string(rIdx + 1) + " / " + directions[nIdx];
						const char* condition = state == 1 ? "This" : state == 2 ? "Not This" : "Any";
						PanelTargets::Access(id, cRect, "button", label, editable, std::to_string(state));
						Wui::Tooltip(ctx, cRect, label + ": " + condition + " (Any / This / Not This)");
						if (editable)
						{
							ctx.RegisterFocusable(id, cRect);
							if (ctx.IsHovered(cRect))
							{
								Wui::HighlightOutline(ctx, cRect, theme.Accent, 2.0f, 1.0f);
								ctx.SetCursor(Wui::WuiCursor::Hand);
							}
							Wui::DrawFocusRing(ctx, cRect, id, theme);
						}
					}
				}
			}

			const float infoX = mX + 3.0f * (cellSize + cellGap) + 14.0f;
			Wui::Label(ctx, { infoX, card.Y + 8.0f }, "Rule #" + std::to_string(rIdx + 1) + ": output slice #" + std::to_string(rule.OutputTileId), theme.Text, 12.0f);

			const Wui::WuiRect btnBindTile { infoX, card.Y + 30.0f, 110.0f, 22.0f };
			if (Wui::Button(ctx, PanelTargets::Id(ruleKey + ".assign." + std::to_string(order.Revision)), btnBindTile, "Assign Current Slice", theme))
			{
				m_AssetHistory.Clear();
				rule.OutputTileId = static_cast<uint16_t>(m_SelectedTileId);
				m_SelectedRuleIndex = static_cast<int>(rIdx);
				m_Dirty = true;
			}

			const float actBtnW = 26.0f;
			const float actY = card.Y + 58.0f;
			const Wui::WuiRect btnUp   { infoX, actY, actBtnW, 22.0f };
			const Wui::WuiRect btnDown { infoX + 30.0f, actY, actBtnW, 22.0f };
			const Wui::WuiRect btnDel  { infoX + 66.0f, actY, 44.0f, 22.0f };

			if (Wui::Button(ctx, PanelTargets::Id(ruleKey + ".up." + std::to_string(order.Revision)), btnUp, "↑", theme))
			{
				ruleToMoveUp = static_cast<int>(rIdx);
			}
			if (Wui::Button(ctx, PanelTargets::Id(ruleKey + ".down." + std::to_string(order.Revision)), btnDown, "↓", theme))
			{
				ruleToMoveDown = static_cast<int>(rIdx);
			}
			if (Wui::Button(ctx, PanelTargets::Id(ruleKey + ".delete." + std::to_string(order.Revision)), btnDel, "Delete", theme))
			{
				ruleToDelete = static_cast<int>(rIdx);
			}

			cardY += cardH + 8.0f;
		}

		Wui::EndScrollArea(ctx);

		if (ruleToDelete >= 0 && ruleToDelete < static_cast<int>(rules.size()))
		{
			++order.Revision;
			rules.erase(rules.begin() + ruleToDelete);
			m_Dirty = true;
		}
		else if (ruleToMoveUp > 0 && ruleToMoveUp < static_cast<int>(rules.size()))
		{
			++order.Revision;
			std::swap(rules[ruleToMoveUp], rules[ruleToMoveUp - 1]);
			m_SelectedRuleIndex = ruleToMoveUp - 1;
			m_Dirty = true;
		}
		else if (ruleToMoveDown >= 0 && ruleToMoveDown + 1 < static_cast<int>(rules.size()))
		{
			++order.Revision;
			std::swap(rules[ruleToMoveDown], rules[ruleToMoveDown + 1]);
			m_SelectedRuleIndex = ruleToMoveDown + 1;
			m_Dirty = true;
		}

		const float splitH = rightCol.H * 0.52f;
		const Wui::WuiRect paletteRect { rightCol.X, rightCol.Y, rightCol.W, splitH };
		const Wui::WuiRect sandboxRect { rightCol.X, rightCol.Y + splitH + 8.0f, rightCol.W, rightCol.H - splitH - 8.0f };

		Wui::Label(ctx, { paletteRect.X + 4.0f, paletteRect.Y + 2.0f },
			"Atlas slice palette (selected #" + std::to_string(m_SelectedTileId) + "):", theme.TextMuted, 12.0f);

		const size_t tileCount = m_Atlas ? std::min<size_t>(m_Atlas->GetSubTextureCount(), 65535u) : 0;
		const float pGridPad = 4.0f;
		const float pTileSize = 34.0f;
		const int pCols = std::max(1, static_cast<int>((paletteRect.W - 12.0f) / (pTileSize + pGridPad)));
		const size_t pRows = (tileCount + pCols - 1) / pCols;
		const float totalPaletteH = static_cast<float>(pRows) * (pTileSize + pGridPad) + 12.0f;

		const Wui::WuiRect palScrollRect { paletteRect.X, paletteRect.Y + 22.0f, paletteRect.W, paletteRect.H - 22.0f };
		Wui::BeginScrollArea(ctx, palScrollRect, totalPaletteH, m_PaletteScroll, theme);

		float palY = palScrollRect.Y + 4.0f - m_PaletteScroll;
		for (size_t r = 0; r < pRows; ++r)
		{
			for (int c = 0; c < pCols; ++c)
			{
				size_t tIdx = r * pCols + c;
				if (tIdx >= tileCount) break;

				const int tId = static_cast<int>(tIdx + 1);
				const Wui::WuiRect tRect { palScrollRect.X + 4.0f + c * (pTileSize + pGridPad), palY, pTileSize, pTileSize };
				const bool isTileSel = (m_SelectedTileId == tId);

				Wui::PanelBackground(ctx, tRect, isTileSel ? theme.Selection : theme.ButtonBg, 2.0f);
				Wui::HighlightOutline(ctx, tRect, isTileSel ? theme.Accent : theme.Border, 2.0f, isTileSel ? 2.0f : 1.0f);

				if (m_AtlasTextureId != 0 && m_Atlas)
				{
					if (const SubTexture2D* sub = m_Atlas->GetSubTexture(tIdx))
					{
						const float invW = 1.0f / static_cast<float>(m_Atlas->GetWidth());
						const float invH = 1.0f / static_cast<float>(m_Atlas->GetHeight());
						Wui::Image(ctx, tRect, m_AtlasTextureId, {
							sub->PixelRect.x * invW, sub->PixelRect.y * invH,
							sub->PixelRect.z * invW, sub->PixelRect.w * invH
						}, theme);
					}
				}

				const auto tileId = PanelTargets::Id("ruletile.palette." + std::to_string(tId));
				if (PanelTargets::Existing(ctx, tileId, tRect, "list-item", theme, true,
					PanelTargets::Id(m_LoadedAtlasPath)).Activated)
					m_SelectedTileId = tId;
				PanelTargets::Access(tileId, tRect, "list-item", "Slice " + std::to_string(tId),
					true, m_SelectedTileId == tId ? "selected" : "");

				Wui::Tooltip(ctx, tRect, "Slice #" + std::to_string(tId));
			}
			palY += pTileSize + pGridPad;
		}

		Wui::EndScrollArea(ctx);

		Wui::LineSegment(ctx, { sandboxRect.X, sandboxRect.Y - 4.0f }, { sandboxRect.X + sandboxRect.W, sandboxRect.Y - 4.0f }, theme.Border, 1.0f);
		Wui::Label(ctx, { sandboxRect.X + 4.0f, sandboxRect.Y + 2.0f }, "Auto-tiling live sandbox (left-click paint / right-click erase):", theme.TextMuted, 12.0f);

		const Wui::WuiRect btnClearSand { sandboxRect.X + sandboxRect.W - 80.0f, sandboxRect.Y, 74.0f, 20.0f };
		if (Wui::Button(ctx, Wui::HashId("ruletile.sandbox.reset"), btnClearSand, "Reset Sandbox", theme))
		{
			InitSandbox();
		}

		const float sCellSize = std::min(26.0f, (sandboxRect.H - 30.0f) / 8.0f);
		const float sStartX = sandboxRect.X + (sandboxRect.W - 8.0f * sCellSize) * 0.5f;
		const float sStartY = sandboxRect.Y + 26.0f;

		if (sCellSize <= 0.f) return;
		const Wui::WuiRect grid { sStartX, sStartY, 8 * sCellSize, 8 * sCellSize };
		const auto cellRect = [&](int x, int y) -> Wui::WuiRect
		{
			return { sStartX + x * sCellSize, sStartY + y * sCellSize, sCellSize, sCellSize };
		};
		const auto cellKey = [](int x, int y) { return "ruletile.sandbox." + std::to_string(y * 8 + x); };
		const auto paint = [&](const auto& gesture, int x, int y, uint8_t value)
		{
			if (gesture.Cancelled) return;
			if (gesture.Pressed) m_Sandbox[y * 8 + x] = value;
			if (!PanelTargets::Tracking(gesture)) return;
			const auto at = PanelTargets::Position(gesture, ctx);
			if (!grid.Contains(at) || !ctx.ClipAllows(grid)) return;
			const int col = std::clamp(static_cast<int>((at.x - sStartX) / sCellSize), 0, 7);
			const int row = std::clamp(static_cast<int>((at.y - sStartY) / sCellSize), 0, 7);
			m_Sandbox[row * 8 + col] = value;
		};
		// Only the initial cell can own the stroke. Resolve the live sandbox
		// after applying the stroke, so adjacent cells update in this frame.
		for (int y = 0; y < 8; ++y)
			for (int x = 0; x < 8; ++x)
			{
				const auto key = cellKey(x, y);
				const auto box = cellRect(x, y);
				paint(ctx.RouteDragTarget(PanelTargets::Id(key), box, "drag", true, document), x, y, 1);
				paint(ctx.RouteDragTarget(PanelTargets::Id(key + ".erase"), box, "drag", true, document, 1), x, y, 0);
			}

		Tilemap sandMap("Sandbox", 8, 8, m_RuleTile->GetAtlasPath());
		for (int sy = 0; sy < 8; ++sy)
			for (int sx = 0; sx < 8; ++sx)
				sandMap.SetTile(sx, sy, m_Sandbox[sy * 8 + sx]);


		for (int sy = 0; sy < 8; ++sy)
		{
			for (int sx = 0; sx < 8; ++sx)
			{
				const auto scRect = cellRect(sx, sy);
				const bool isSolid = m_Sandbox[sy * 8 + sx] != 0;
				PanelTargets::Access(PanelTargets::Id(cellKey(sx, sy)), scRect, "drag",
					"Sandbox " + std::to_string(sx) + "," + std::to_string(sy), true, isSolid ? "1" : "0");
				if (isSolid)
				{
					uint16_t resolvedId = m_RuleTile->ResolveTile(sandMap, sx, sy);
					Wui::PanelBackground(ctx, scRect, { 0.1f, 0.12f, 0.16f, 1.0f }, 1.0f);

					if (m_AtlasTextureId != 0 && m_Atlas && resolvedId >= 1 && resolvedId <= m_Atlas->GetSubTextureCount()
						&& m_Atlas->GetWidth() > 0 && m_Atlas->GetHeight() > 0)
					{
						if (const SubTexture2D* sub = m_Atlas->GetSubTexture(static_cast<size_t>(resolvedId - 1)))
						{
							const float invW = 1.0f / static_cast<float>(m_Atlas->GetWidth());
							const float invH = 1.0f / static_cast<float>(m_Atlas->GetHeight());
							Wui::Image(ctx, scRect, m_AtlasTextureId, {
								sub->PixelRect.x * invW, sub->PixelRect.y * invH,
								sub->PixelRect.z * invW, sub->PixelRect.w * invH
							}, theme);
						}
					}
					else
					{
						Wui::PanelBackground(ctx, scRect, theme.Accent, 1.0f);
					}
				}
				else
				{
					Wui::PanelBackground(ctx, scRect, { 0.08f, 0.09f, 0.12f, 1.0f }, 0.0f);
				}

				Wui::LineSegment(ctx, { scRect.X, scRect.Y }, { scRect.X + scRect.W, scRect.Y }, theme.Border, 0.5f);
				Wui::LineSegment(ctx, { scRect.X, scRect.Y }, { scRect.X, scRect.Y + scRect.H }, theme.Border, 0.5f);
			}
		}

		const float statY = rect.Y + rect.H - 22.0f;
		Wui::LineSegment(ctx, { rect.X + 8.0f, statY }, { rect.X + rect.W - 8.0f, statY }, theme.Border, 1.0f);
		Wui::Label(ctx, { rect.X + 12.0f, statY + 4.0f }, m_StatusFeedback, theme.TextMuted, 11.5f);
	}
}
