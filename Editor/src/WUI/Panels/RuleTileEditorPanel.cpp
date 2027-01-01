#include "wldpch.h"
#include "WUI/Common/EditorViewState.h"
#include "WUI/Panels/SpriteAssetSafety.h"
#include "WUI/Panels/MaterialEditorPanel_DraftIO.h"
#include "WUI/Common/AssetSearchIndex.h"
#include "WUI/Panels/SpriteEditorLayout.h"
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

	const char* RuleTileEditorPanel::Title() const
	{
		const auto generation = Wui::LocalizationGeneration();
		if (m_PanelTitle.empty() || m_TitleGeneration != generation)
		{
			m_TitleGeneration = generation;
			m_PanelTitle = Wui::Tr("panel.ruletile_prefix", "Rule Tile: ") + std::filesystem::u8path(m_LogicalPath).filename().generic_u8string();
		}
		return m_PanelTitle.c_str();
	}

	RuleTileEditorPanel::RuleTileEditorPanel(std::string logicalPath)
		: m_LogicalPath(std::move(logicalPath))
	{
		std::replace(m_LogicalPath.begin(), m_LogicalPath.end(), '\\', '/');
		m_PanelId = "ruletile:" + m_LogicalPath;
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
		return SpriteFiles::Resolve(m_LogicalPath);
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
		try
		{
			const auto file = std::filesystem::canonical(ResolvePhysicalPath());
			auto source = SpriteFiles::ReadSource(file);
			auto candidate = std::make_shared<RuleTile>();
			std::string reason;
			if (!candidate->DeserializeYaml(source, &reason))
				throw std::runtime_error(SpriteFiles::Text("资产无效，原文件受保护。", "Invalid asset. Original protected. ") + reason);
			m_OriginalFile = file;
			m_OriginalBytes = std::move(source);
			m_RuleTile = std::move(candidate);
		}
		catch (const std::exception& error)
		{
			m_StatusFeedback = std::string(error.what()) + " · " + m_LogicalPath;
			if (message) *message = m_StatusFeedback;
			return false;
		}
		ResetAfterLoad();
		m_Dirty = false;
		m_StatusFeedback = Wui::TrFormat("panel.sprite_tools.rule.loaded", "Loaded {name} · {count} rules", { { "name", m_RuleTile->GetName() }, { "count", std::to_string(m_RuleTile->GetRules().size()) } });
		if (message) *message = m_StatusFeedback;
		return true;
	}

	void RuleTileEditorPanel::ResetAfterLoad()
	{
		m_AssetHistory.Clear();
		m_LoadedAtlasPath.clear();
		m_Atlas.reset();
		m_AtlasTextureId = 0;

		EnsureAtlasLoaded();
		m_SelectedRuleIndex = 0;
		m_RulesScroll = 0;
	}

	void RuleTileEditorPanel::CollectDrafts(PanelHost&, std::vector<EditorDraft>& out)
	{
		if (!m_Dirty || !m_RuleTile) return;
		out.push_back({m_LogicalPath, m_LogicalPath, m_Revision,
			[this](std::string& message) { return Save(&message); },
			[this] { Reload(); },
			[this] { return AssetDraftIO::Pack({m_OriginalBytes, m_RuleTile->SerializeYaml()}); }});
	}

	bool RuleTileEditorPanel::RestoreDraft(PanelHost&, const std::string& key, const std::string& bytes, std::string& error)
	{
		std::string baseline, draft;
		auto candidate = std::make_shared<RuleTile>();
		if (key != m_LogicalPath || m_Dirty || !m_RuleTile
			|| !AssetDraftIO::Unpack(bytes, {&baseline, &draft}) || baseline.empty()
			|| !candidate->DeserializeYaml(draft))
		{
			error = SpriteFiles::Text("无法恢复草稿 ", "Cannot restore draft ") + key;
			return false;
		}
		const bool conflict = m_OriginalBytes != baseline;
		m_OriginalBytes = std::move(baseline);
		m_RuleTile = std::move(candidate);
		ResetAfterLoad();
		MarkEdited();
		m_StatusFeedback = conflict ? SpriteFiles::Changed() : SpriteFiles::Text("已恢复草稿", "Draft restored");
		return true;
	}

	bool RuleTileEditorPanel::Save(std::string* message)
	{
		if (!m_RuleTile)
		{
			m_StatusFeedback = Wui::Tr("panel.sprite_tools.rule.none", "No rule tile data to save");
			if (message) *message = m_StatusFeedback;
			return false;
		}

		if (!SpriteFiles::Save(*m_RuleTile, ResolvePhysicalPath(), m_OriginalFile, m_OriginalBytes, m_StatusFeedback))
		{
			if (message) *message = m_StatusFeedback;
			return false;
		}

		RuleTile::ClearCache();
		m_Dirty = false;
		m_StatusFeedback = Wui::TrFormat("panel.sprite_tools.rule.saved", "Saved rules to {path}", { { "path", m_LogicalPath } });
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
			const Wui::WuiRect info { rect.X + 8, rect.Y + 8, rect.W - 16, 24 };
			SpriteFiles::Readout(ctx, "ruletile.load.error", info, m_StatusFeedback, theme.Danger, theme.FontSizeBody);
			Wui::Tooltip(ctx, info, m_StatusFeedback);
			Editor::AdaptiveToolbar bar(ctx, {rect.X + 8, rect.Y + 40, rect.W - 16, 0});
			const auto retry = SpriteFiles::Text("重试", "Retry");
			const auto copy = SpriteFiles::Text("另存默认规则", "Save default rules as a copy");
			const auto save = Wui::Tr("panel.sprite_tools.rule.save", "Save");
			Wui::ButtonEx(ctx, Wui::HashId("ruletile.save"), bar.Button(save), save, theme, false, false, m_StatusFeedback);
			if (Wui::Button(ctx, Wui::HashId("ruletile.retry"), bar.Button(retry), retry, theme)) Reload();
			if (Wui::Button(ctx, Wui::HashId("ruletile.copy"), bar.Button(copy), copy, theme))
			{
				try
				{
					const auto target = SpriteFiles::CopyPath(ResolvePhysicalPath());
					if (!SpriteFiles::WritableProjectAsset(target)) throw std::runtime_error(SpriteFiles::WriteFailure());
					RuleTile defaults(target.stem().u8string(), "", 1);
					defaults.AddRule({});
					SpriteFiles::Stage staged(target.parent_path());
					staged.Write<RuleTile>(defaults.SerializeYaml());
					staged.PublishNew(target);
					Editor::AssetSearch::Invalidate();
					host.OpenRuleTileEditor(std::filesystem::relative(target, Paths::AssetRoot()).generic_u8string());
				}
				catch (const std::exception& e) { host.Notify(e.what()); }
			}
			return;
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
		if (rect.W < 80 || rect.H < 40) return;
		const auto atlasLabel = Wui::Tr("panel.ruletile.atlas", "Rule tile atlas");
		const auto defLabel = Wui::TrFormat("panel.sprite_tools.rule.default", "Default #{id}", { { "id", std::to_string(m_RuleTile->GetDefaultTileId()) } });
		const auto setDefault = Wui::Tr("panel.sprite_tools.rule.set", "Set default");
		const auto generate = Wui::Tr("panel.sprite_tools.rule.generate", "Generate 47-tile rules");
		const auto add = Wui::Tr("panel.sprite_tools.rule.add", "Add rule");
		const auto save = Wui::Tr("panel.sprite_tools.rule.save", "Save");
		Editor::AdaptiveToolbar strip(ctx, rect);
		const auto title = strip.Take(ctx.MeasureTextWidth(atlasLabel, theme.FontSizeCaption));
		const auto atlasRect = strip.Take(std::clamp(rect.W * 0.3f, 152.0f, 288.0f));
		const auto defRect = strip.Take(ctx.MeasureTextWidth(defLabel, theme.FontSizeCaption) + 8);
		const auto btnSetDef = strip.Button(setDefault);
		const auto btnTmpl = strip.Button(generate);
		const auto btnAddRule = strip.Button(add);
		const auto btnSave = strip.Button(save);
		const auto barRect = strip.Bounds();
		Wui::BarSurface(ctx, barRect, theme.PanelHeader, theme.Border);
		Wui::LiteralLabel(ctx, title, atlasLabel, theme.Text, theme.FontSizeCaption);
		Wui::LiteralLabel(ctx, defRect, defLabel, theme.TextMuted, theme.FontSizeCaption);
		std::shared_ptr<TextureAtlas> validated;
		Editor::AssetFieldOptions options;
		options.Extensions = ".watlas";
		options.Owner = ctx.PanelId() + "/atlas";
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
					MarkEdited();
					return true;
				});
			m_RuleTile->SetAtlasPath(path);
			EnsureAtlasLoaded(std::move(validated));
			MarkEdited();
			m_StatusFeedback.clear();
		}

		Wui::Tooltip(ctx, btnSetDef, Wui::Tr("panel.sprite_tools.rule.tip", "Use the selected sprite as the default."));
		if (Wui::Button(ctx, baseId++, btnSetDef, setDefault, theme))
		{
			m_AssetHistory.Clear();
			m_RuleTile->SetDefaultTileId(static_cast<uint16_t>(m_SelectedTileId));
			MarkEdited();
		}

		const bool canGenerate = m_Atlas && m_SelectedTileId > 0 && m_SelectedTileId <= 65535 - 15
			&& static_cast<size_t>(m_SelectedTileId) + 15 <= m_Atlas->GetSubTextureCount();
		if (Wui::ActionButton(ctx, baseId++, btnTmpl, generate, theme, canGenerate,
			Wui::Tr("panel.ruletile.template.tip", "Generate topology rules using 16 consecutive slices starting at the selection."), false))
		{
			++order.Revision;
			m_AssetHistory.Clear();
			*m_RuleTile = RuleTile::CreateStandard47Template(m_RuleTile->GetName(), m_RuleTile->GetAtlasPath(), static_cast<uint16_t>(m_SelectedTileId));
			MarkEdited();
			m_StatusFeedback = Wui::Tr("panel.sprite_tools.rule.generated", "Generated the standard 47-tile auto-tiling rule template");
		}

		if (Wui::Button(ctx, baseId++, btnAddRule, add, theme))
		{
			RuleTileRule newRule {};
			newRule.OutputTileId = static_cast<uint16_t>(m_SelectedTileId);
			m_AssetHistory.Clear();
			m_RuleTile->AddRule(newRule);
			++order.Revision;
			MarkEdited();
		}

		auto saveTheme = theme;
		if (m_Dirty) { saveTheme.ButtonBg = theme.ActiveBg; saveTheme.Border = theme.Accent; }
		if (Wui::Button(ctx, Wui::HashId("ruletile.save"), btnSave, save, saveTheme))
		{
			Save();
		}

		const float contentY = barRect.Y + barRect.H + 8;
		const float statY = rect.Y + rect.H - 24;
		if (statY <= contentY + 4) return;
		Wui::LiteralLabel(ctx, { rect.X + 12, statY, rect.W - 24, 24 }, m_StatusFeedback, theme.TextMuted, theme.FontSizeCaption);
		SpriteEditor::Columns columns(ctx, { rect.X + 8, contentY, rect.W - 16, statY - contentY - 4 },
			theme, m_PanelId, rect.W * 0.55f, 304, 260, 240, 308, m_BodyScroll);
		const auto& leftCol = columns.Left;
		const auto& rightCol = columns.Right;

		auto& rules = m_RuleTile->GetRules();
		const float cardH = 96.0f;
		const float totalRulesH = static_cast<float>(rules.size()) * (cardH + 8.0f) + 16.0f;

		Wui::LiteralLabel(ctx, { leftCol.X + 4, leftCol.Y, leftCol.W - 8, 20 },
			Wui::TrFormat("panel.sprite_tools.rule.list", "{count} rules · Matched top to bottom", { { "count", std::to_string(rules.size()) } }), theme.TextMuted, theme.FontSizeCaption);

		const Wui::WuiRect rulesScrollRect { leftCol.X, leftCol.Y + 22.0f, leftCol.W, leftCol.H - 22.0f };
		if (totalRulesH > rulesScrollRect.H) columns.ReserveWheel(rulesScrollRect);
		Wui::BeginScrollArea(ctx, rulesScrollRect, totalRulesH, m_RulesScroll, theme);

		float cardY = rulesScrollRect.Y + 6.0f - m_RulesScroll;
		int ruleToDelete = -1;
		int ruleToMoveUp = -1;
		int ruleToMoveDown = -1;

		const std::string directions[] = {
			Wui::Tr("panel.sprite_tools.rule.nw", "Top left"), Wui::Tr("panel.sprite_tools.rule.n", "Top"), Wui::Tr("panel.sprite_tools.rule.ne", "Top right"), Wui::Tr("panel.sprite_tools.rule.w", "Left"),
			Wui::Tr("panel.sprite_tools.rule.e", "Right"), Wui::Tr("panel.sprite_tools.rule.sw", "Bottom left"), Wui::Tr("panel.sprite_tools.rule.s", "Bottom"), Wui::Tr("panel.sprite_tools.rule.se", "Bottom right")
		};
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
			const auto name = Wui::TrFormat("panel.sprite_tools.rule.name", "Rule {number}", { { "number", std::to_string(rIdx + 1) } });
			PanelTargets::Access(rowId, card, "list-item", name, true,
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
							Wui::LiteralLabel(ctx, { cRect.X + 2, cRect.Y, cRect.W - 4, cRect.H }, "#" + std::to_string(rule.OutputTileId), theme.Text, 10);
						}
					}
					else
					{
						const auto id = PanelTargets::Id(ruleKey + ".neighbor." + std::to_string(nIdx));
						const bool editable = !host.IsReadOnlyMode();
						auto& state = rule.Neighbors[nIdx];
						if (ctx.RouteActionTarget(id, cRect, "button", editable, binding).Activated)
						{
							state = static_cast<uint8_t>((state + 1) % 3);
							m_SelectedRuleIndex = static_cast<int>(rIdx);
							MarkEdited();
						}
						Wui::WuiColor fillCol { 0.14f, 0.16f, 0.20f, 1.0f };
						Wui::WuiColor textCol = theme.TextMuted;
						const char* glyph = "·";

						if (state == static_cast<uint8_t>(RuleNeighbor::This))
						{
							fillCol = { 0.18f, 0.65f, 0.28f, 1.0f };
							textCol = { 1.0f, 1.0f, 1.0f, 1.0f };
							glyph = "+";
						}
						else if (state == static_cast<uint8_t>(RuleNeighbor::NotThis))
						{
							fillCol = { 0.78f, 0.22f, 0.22f, 1.0f };
							textCol = { 1.0f, 1.0f, 1.0f, 1.0f };
							glyph = "x";
						}

						Wui::PanelBackground(ctx, cRect, fillCol, 2.0f);
						Wui::LineSegment(ctx, { cRect.X, cRect.Y }, { cRect.X + cRect.W, cRect.Y }, theme.Border, 0.5f);
						Wui::Label(ctx, { cRect.X + 8.0f, cRect.Y + 5.0f }, glyph, textCol, 12.0f);

						const std::string label = name + " / " + directions[nIdx];
						const auto condition = state == 1 ? Wui::Tr("panel.sprite_tools.rule.same", "Same tile") : state == 2 ? Wui::Tr("panel.sprite_tools.rule.other", "Different tile") : Wui::Tr("panel.sprite_tools.rule.any", "Any");
						PanelTargets::Access(id, cRect, "button", label, editable, std::to_string(state));
						Wui::Tooltip(ctx, cRect, label + ": " + condition + Wui::Tr("panel.sprite_tools.rule.cycle", " (Click to change condition)"));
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
			const float infoW = std::max(0.0f, card.X + card.W - infoX - 8);
			Wui::LiteralLabel(ctx, { infoX, card.Y + 4, infoW, 20 },
				Wui::TrFormat("panel.sprite_tools.rule.output", "{rule} · Output #{tile}", { { "rule", name }, { "tile", std::to_string(rule.OutputTileId) } }), theme.Text, theme.FontSizeCaption);

			const auto assign = Wui::Tr("panel.sprite_tools.rule.assign", "Assign selected sprite");
			const Wui::WuiRect btnBindTile { infoX, card.Y + 28, std::min(infoW, Editor::ToolbarButtonWidth(ctx, assign)), 24 };
			if (Wui::Button(ctx, PanelTargets::Id(ruleKey + ".assign." + std::to_string(order.Revision)), btnBindTile, assign, theme))
			{
				m_AssetHistory.Clear();
				rule.OutputTileId = static_cast<uint16_t>(m_SelectedTileId);
				m_SelectedRuleIndex = static_cast<int>(rIdx);
				MarkEdited();
			}

			const auto up = Wui::Tr("panel.sprite_tools.rule.up", "Up");
			const auto down = Wui::Tr("panel.sprite_tools.rule.down", "Down");
			const auto remove = Wui::Tr("panel.sprite_tools.rule.remove", "Delete");
			const float actBtnW = std::min(64.0f, std::max(0.0f, infoW - 8) / 3);
			const float actY = card.Y + 60;
			const Wui::WuiRect btnUp { infoX, actY, actBtnW, 24 };
			const Wui::WuiRect btnDown { infoX + actBtnW + 4, actY, actBtnW, 24 };
			const Wui::WuiRect btnDel { infoX + 2 * (actBtnW + 4), actY, actBtnW, 24 };

			if (Wui::Button(ctx, PanelTargets::Id(ruleKey + ".up." + std::to_string(order.Revision)), btnUp, up, theme))
			{
				ruleToMoveUp = static_cast<int>(rIdx);
			}
			if (Wui::Button(ctx, PanelTargets::Id(ruleKey + ".down." + std::to_string(order.Revision)), btnDown, down, theme))
			{
				ruleToMoveDown = static_cast<int>(rIdx);
			}
			if (Wui::Button(ctx, PanelTargets::Id(ruleKey + ".delete." + std::to_string(order.Revision)), btnDel, remove, theme))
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
			MarkEdited();
		}
		else if (ruleToMoveUp > 0 && ruleToMoveUp < static_cast<int>(rules.size()))
		{
			++order.Revision;
			std::swap(rules[ruleToMoveUp], rules[ruleToMoveUp - 1]);
			m_SelectedRuleIndex = ruleToMoveUp - 1;
			MarkEdited();
		}
		else if (ruleToMoveDown >= 0 && ruleToMoveDown + 1 < static_cast<int>(rules.size()))
		{
			++order.Revision;
			std::swap(rules[ruleToMoveDown], rules[ruleToMoveDown + 1]);
			m_SelectedRuleIndex = ruleToMoveDown + 1;
			MarkEdited();
		}

		const float splitH = rightCol.H * 0.52f;
		const Wui::WuiRect paletteRect { rightCol.X, rightCol.Y, rightCol.W, splitH };
		const Wui::WuiRect sandboxRect { rightCol.X, rightCol.Y + splitH + 8.0f, rightCol.W, rightCol.H - splitH - 8.0f };

		Wui::LiteralLabel(ctx, { paletteRect.X + 4, paletteRect.Y, paletteRect.W - 8, 20 },
			Wui::TrFormat("panel.sprite_tools.rule.palette", "Sprite palette · Selected #{tile}", { { "tile", std::to_string(m_SelectedTileId) } }), theme.TextMuted, theme.FontSizeCaption);

		const size_t tileCount = m_Atlas ? std::min<size_t>(m_Atlas->GetSubTextureCount(), 65535u) : 0;
		const float pGridPad = 4.0f;
		const float pTileSize = 34.0f;
		const int pCols = std::max(1, static_cast<int>((paletteRect.W - 12.0f) / (pTileSize + pGridPad)));
		const size_t pRows = (tileCount + pCols - 1) / pCols;
		const float totalPaletteH = static_cast<float>(pRows) * (pTileSize + pGridPad) + 12.0f;

		const Wui::WuiRect palScrollRect { paletteRect.X, paletteRect.Y + 22.0f, paletteRect.W, paletteRect.H - 22.0f };
		if (totalPaletteH > palScrollRect.H) columns.ReserveWheel(palScrollRect);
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
				PanelTargets::Access(tileId, tRect, "list-item", Wui::TrFormat("panel.sprite_tools.rule.slice", "Sprite #{tile}", { { "tile", std::to_string(tId) } }),
					true, m_SelectedTileId == tId ? "selected" : "");

				Wui::Tooltip(ctx, tRect, Wui::TrFormat("panel.sprite_tools.rule.slice", "Sprite #{tile}", { { "tile", std::to_string(tId) } }));
			}
			palY += pTileSize + pGridPad;
		}

		Wui::EndScrollArea(ctx);

		Wui::LineSegment(ctx, { sandboxRect.X, sandboxRect.Y - 4.0f }, { sandboxRect.X + sandboxRect.W, sandboxRect.Y - 4.0f }, theme.Border, 1.0f);
		const auto clear = Wui::Tr("panel.sprite_tools.rule.reset", "Reset");
		const float clearW = std::min(sandboxRect.W * 0.4f, Editor::ToolbarButtonWidth(ctx, clear));
		const Wui::WuiRect btnClearSand { sandboxRect.X + sandboxRect.W - clearW, sandboxRect.Y, clearW, 24 };
		Wui::LiteralLabel(ctx, { sandboxRect.X + 4, sandboxRect.Y, sandboxRect.W - clearW - 8, 24 },
			Wui::Tr("panel.sprite_tools.rule.preview", "Preview · Left paint, right erase"), theme.TextMuted, theme.FontSizeCaption);
		if (Wui::Button(ctx, Wui::HashId("ruletile.sandbox.reset"), btnClearSand, clear, theme))
		{
			InitSandbox();
		}

		const float sCellSize = std::min({ 26.0f, (sandboxRect.H - 32) / 8, sandboxRect.W / 8 });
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
					Wui::TrFormat("panel.sprite_tools.rule.cell", "Preview {x},{y}", { { "x", std::to_string(sx) }, { "y", std::to_string(sy) } }), true, isSolid ? "1" : "0");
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


	}
}

namespace World
{
	void RuleTileEditorPanel::BindDocumentView(EditorViewState& view)
	{
		view.Copy(m_BodyScroll, m_SelectedTileId, m_SelectedRuleIndex, m_RulesScroll, m_PaletteScroll, m_Sandbox);
	}
}
