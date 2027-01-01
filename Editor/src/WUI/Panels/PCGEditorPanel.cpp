#include "WUI/Common/EditorViewState.h"
#include "World/WUI/WuiLocalization.h"
#include "wldpch.h"
#include "PCGEditorPanel.h"
#include "FoliagePanel.h"
#include "TerrainPanel.h"
#include "MaterialEditorPanel_DraftIO.h"
#include "World/Core/UUID.h"
#include "World/WUI/WuiWidgets.h"
#include "World/WUI/Widgets/WuiChrome.h"
#include "WUI/Common/EditorPanel.h"
#include "WUI/Common/AssetReferenceField.h"
#include "WUI/Common/AssetSearchIndex.h"
#include "World/Terrain/Terrain.h"
#include "World/Terrain/TerrainRenderer.h"
#include "World/Foliage/Foliage.h"
#include "World/Foliage/FoliageRenderer.h"
#include "World/Scene/Hierarchy.h"
#include "World/Scene/Components.h"
#include "World/Core/StringPool.h"
#include "World/Command/CommandHistory.h"
#include "World/Utils/Paths.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <sstream>

namespace World
{
	namespace
	{
		std::filesystem::path ResolvePcgAssetPath(const std::string& logicalOrPhysical, bool forWrite = false)
		{
			if (logicalOrPhysical.empty())
				return {};

			std::string normalized = logicalOrPhysical;
			std::replace(normalized.begin(), normalized.end(), '\\', '/');

			if (normalized.rfind("engine/", 0) == 0 || normalized.rfind("Engine/", 0) == 0)
				return Paths::EngineContentRoot() / std::filesystem::path(normalized.substr(7));

			std::filesystem::path p(normalized);
			if (p.is_absolute())
				return p;

			if (normalized.rfind("assets/", 0) == 0)
			{
				const std::string stripped = normalized.substr(7);
				if (!Paths::AssetRoot().empty())
					return Paths::AssetRoot() / std::filesystem::path(stripped);
				return Paths::ProjectDir() / p;
			}
			if (normalized.rfind("engine/", 0) == 0 || normalized.rfind("Engine/", 0) == 0)
			{
				const std::string stripped = normalized.substr(7);
				if (!Paths::EngineContentRoot().empty())
					return Paths::EngineContentRoot() / std::filesystem::path(stripped);
			}

			if (!forWrite)
			{
				std::error_code ec;
				if (!Paths::AssetRoot().empty() && std::filesystem::exists(Paths::AssetRoot() / p, ec))
					return Paths::AssetRoot() / p;
				if (!Paths::ProjectDir().empty() && std::filesystem::exists(Paths::ProjectDir() / p, ec))
					return Paths::ProjectDir() / p;
			}

			if (!Paths::AssetRoot().empty())
				return Paths::AssetRoot() / p;
			return Paths::ProjectDir() / p;
		}

		bool LoadRuleGraphFromPath(const std::filesystem::path& path, PCGRuleGraphDesc& graph,
			std::string& original, std::string* error)
		{
			PCGGraphAsset asset;
			std::string bytes;
			if (!AssetDraftIO::Read(path, bytes))
			{
				if (error) *error = path.u8string();
				return false;
			}
			if (!asset.FromYamlString(bytes, error)) return false;
			original = std::move(bytes);
			graph = std::move(asset.RuleGraph);
			return true;
		}

		bool SaveRuleGraphToPath(const std::filesystem::path& path, const PCGRuleGraphDesc& graph,
			std::string& baseline, std::string& error)
		{
			std::error_code ec;
			const auto root = std::filesystem::weakly_canonical(Paths::AssetRoot(), ec);
			if (ec || root.empty()) { error = path.u8string(); return false; }
			const auto target = std::filesystem::weakly_canonical(path, ec);
			const auto relative = target.lexically_relative(root);
			if (ec || relative.empty() || *relative.begin() == ".." || target.extension() != ".wpcggraph")
			{
				error = path.u8string();
				return false;
			}
			PCGGraphAsset asset, decoded;
			if (!baseline.empty() && !asset.FromYamlString(baseline, &error)) return false;
			if (baseline.empty()) asset.Name = target.stem().u8string();
			asset.RuleGraph = graph;
			const auto text = asset.ToYamlString();
			if (!decoded.FromYamlString(text, &error)
				|| !AssetDraftIO::Write(target, text, error, baseline.empty() ? nullptr : &baseline, baseline.empty()))
				return false;
			baseline = text;
			return true;
		}

		bool CreatePcgScript(std::string target, std::string& logicalPath)
		{
			std::replace(target.begin(), target.end(), '\\', '/');
			if (target.rfind("assets/", 0) == 0) target.erase(0, 7);
			const auto& root = Paths::AssetRoot();
			if (root.empty() || target.empty() || target.front() == '/' || target.find_first_of(":\r\n\t") != std::string::npos
				|| target.find('\0') != std::string::npos || target.rfind("engine/", 0) == 0
				|| !Editor::AssetSearch::Matches(target, ".luau|.lua"))
				return false;
			const auto requested = std::filesystem::u8path(target);
			for (const auto& component : requested)
				if (component.empty() || component == "." || component == "..") return false;
			const auto path = root / requested;
			std::error_code ec;
			const auto relative = std::filesystem::relative(path, root, ec);
			if (ec || relative.empty() || relative.is_absolute() || *relative.begin() == "..") return false;
			std::filesystem::create_directories(path.parent_path(), ec);
			if (ec) return false;

			static constexpr char source[] =
				"-- PCG Custom Operator Sandbox\n"
				"-- Process points stream with dynamic attributes\n"
				"local Operator = {}\n\n"
				"function Operator.Process(pointData)\n"
				"    local points = pointData.Points\n"
				"    local filtered = {}\n"
				"    for i, pt in ipairs(points) do\n"
				"        -- Custom distance attenuation, clustering or aspect filter\n"
				"        if pt.Steepness < 35.0 and pt.Position.y > 5.0 then\n"
				"            table.insert(filtered, pt)\n"
				"        end\n"
				"    end\n"
				"    pointData.Points = filtered\n"
				"    pointData.GlobalAttributes:SetFloat(\"CustomFilteredCount\", #filtered)\n"
				"    return pointData\n"
				"end\n\n"
				"return Operator\n";
#ifdef _WIN32
			auto* file = _wfopen(path.c_str(), L"wbx");
#else
			auto* file = std::fopen(path.c_str(), "wbx");
#endif
			if (!file) return false;
			const auto count = std::fwrite(source, 1, sizeof(source) - 1, file);
			if (std::fclose(file) != 0 || count != sizeof(source) - 1) return false;
			std::ifstream verify(path, std::ios::binary);
			if (!verify || std::string(std::istreambuf_iterator<char>(verify), {}) != source) return false;
			logicalPath = relative.generic_u8string();
			return true;
		}
	}

	PCGEditorPanel::PCGEditorPanel() = default;

	void PCGEditorPanel::RefreshAssetCaches()
	{
		Editor::AssetSearch::Invalidate();
	}

	void PCGEditorPanel::ResetGraphPreview()
	{
		m_CachedPoints.clear();
		m_PreviewScene.reset();
		m_PreviewEntity = entt::null;
		m_PreviewGraph.clear();
		m_BakeReport.clear();
		m_ExpandedLayerIdx = PCGBiomeGenerator::GetActiveRuleGraph().Layers.empty() ? -1 : 0;
	}

	void PCGEditorPanel::LoadGraphAsset(const std::string& logicalOrPhysicalPath)
	{
		if (logicalOrPhysicalPath.empty()) return;
		PCGRuleGraphDesc loaded;
		std::string err;
		m_GraphAssetPath = logicalOrPhysicalPath;
		m_ExplicitGraphOpen = true;
		m_GraphBaseline.clear();
		if (!LoadRuleGraphFromPath(ResolvePcgAssetPath(logicalOrPhysicalPath), loaded, m_GraphBaseline, &err))
		{
			ResetGraphPreview();
			m_GraphLoadFailed = true;
			m_StatusFeedback = Wui::TrFormat("panel.pcg.status.load_graph_failed", "加载 PCG 规则图资产失败: {err}", {{"err", err}});
			return;
		}
		m_GraphLoadFailed = false;
		PCGBiomeGenerator::GetMutableRuleGraph() = std::move(loaded);
		ResetGraphPreview();
		m_StatusFeedback = Wui::TrFormat("panel.pcg.status.loaded_graph", "已成功加载 PCG 规则图资产: {path}", {{"path", logicalOrPhysicalPath}});
	}

	void PCGEditorPanel::BindEntity(entt::entity e)
	{
		m_BoundExplicitly = true;
		if (m_BoundEntity == e) return;
		ResetGraphPreview();
		m_BoundEntity = e;
		m_ObservedRuleBinding.clear();
		m_ExplicitGraphOpen = false;
	}

	void PCGEditorPanel::ShowScatterTab(bool generatePreview)
	{
		m_GenerateRequested = generatePreview;
		m_ActiveTab = PCGEditorTab::Scatter;
		m_ActiveTabIdx = static_cast<int>(m_ActiveTab);
		m_TabScrollY = 0;
	}

	const std::vector<PCGSpawnPoint>* PCGEditorPanel::PreviewFor(Entity entity) const
	{
		return entity.IsValid() && !m_CachedPoints.empty() && m_PreviewScene.lock().get() == entity.GetScene()
			&& m_PreviewEntity == static_cast<entt::entity>(entity) ? &m_CachedPoints : nullptr;
	}

	float PCGEditorPanel::EstimateTabContentHeight() const
	{
		switch (m_ActiveTab)
		{
		case PCGEditorTab::Rules:
		{
			float h = 160.0f;
			const auto& graph = PCGBiomeGenerator::GetActiveRuleGraph();
			if (graph.Layers.empty())
			{
				h += 110.0f;
			}
			else
			{
				for (size_t i = 0; i < graph.Layers.size(); ++i)
				{
					const bool isExp = (m_ExpandedLayerIdx == static_cast<int>(i));
					if (isExp)
					{
						const float baseH = 190.0f;
						const float entryH = 120.0f;
						h += baseH + static_cast<float>(graph.Layers[i].Entries.size()) * entryH + 12.0f;
					}
					else
					{
						h += 42.0f;
					}
				}
			}
			return std::max(h + 50.0f, 320.0f);
		}
		case PCGEditorTab::Scatter:
			return 420.0f;
		case PCGEditorTab::SplineRoads:
			return 380.0f;
		case PCGEditorTab::Scripting:
			return 440.0f;
		case PCGEditorTab::Telemetry:
			return 350.0f;
		}
		return 350.0f;
	}

	void PCGEditorPanel::OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host)
	{
		if (rect.W <= 16.0f || rect.H <= 16.0f)
			return;
		m_PanelTitle = Wui::Tr("panel.pcg.title", "PCG 程序化生成工作台");

		const Wui::WuiTheme& theme = host.Theme();
		const float pad = theme.Pad;
		const float startX = rect.X + pad;
		const float contentW = rect.W - pad * 2.0f;
		float curY = rect.Y + 4.0f;

		const Wui::WuiRect badgeRect { startX, curY, 260.0f, 18.0f };
		const Wui::WuiColor badgeBg { 0.35f, 0.28f, 0.08f, 0.35f };
		const Wui::WuiColor badgeBorder { 0.95f, 0.78f, 0.20f, 0.90f };
		Wui::Badge(ctx, badgeRect, Wui::Tr("panel.pcg.badge", "PCG 空间规则与散布流水线").c_str(), badgeBg, badgeBorder, theme, 10.5f, true, 3.0f);
		curY += 24.0f;

		auto activeScene = host.GetActiveScene();
		if (m_WorkScene.lock() != activeScene)
		{
			ResetGraphPreview();
			m_WorkScene = activeScene;
			if (!m_BoundExplicitly) m_BoundEntity = entt::null;
			m_TargetEntity = entt::null;
			m_TargetAsset.clear();
			m_ObservedRuleBinding.clear();
			m_AppendGenerated = false;
		}
		m_BoundExplicitly = false;
		Entity boundEntity;
		if (activeScene)
		{
			if (m_BoundEntity != entt::null && activeScene->GetRegistry().valid(m_BoundEntity) &&
				activeScene->GetRegistry().all_of<BiomePCGComponent>(m_BoundEntity))
			{
				boundEntity = Entity(activeScene.get(), m_BoundEntity);
			}
			else
			{
				Entity sel = host.GetSelectedEntity();
				if (sel.IsValid() && sel.GetScene() == activeScene.get() && sel.HasComponent<BiomePCGComponent>())
				{
					boundEntity = sel;
					m_BoundEntity = static_cast<entt::entity>(sel);
				}
				else
				{
					for (auto [h, comp] : activeScene->GetRegistry().view<BiomePCGComponent>().each())
					{
						boundEntity = Entity(activeScene.get(), h);
						m_BoundEntity = h;
						break;
					}
				}
			}
		}

		if (!boundEntity.IsValid())
		{
			const Wui::WuiRect createRect { startX, curY, contentW, 26.0f };
			if (Wui::Button(ctx, Wui::HashId("pcg.btn.create_entity"), createRect,
				Wui::Tr("panel.pcg.create_entity", "创建 PCG 空间生成器实体"), theme))
			{
				if (activeScene)
				{
					Entity pcgEnt = Entity::CreateEntity(activeScene.get(), Wui::Tr("panel.pcg.create_entity", "PCG 空间生成器"));
					pcgEnt.AddComponent<TransformComponent>();
					auto& comp = pcgEnt.AddComponent<BiomePCGComponent>();
					comp.BoundsRadius = m_BoundsRadius;
					comp.BoundsHeight = m_BoundsHeight;
					comp.DensityMultiplier = m_DensityMultiplier;
					comp.ClearanceMargin = m_ClearanceMargin;
					comp.Seed = static_cast<uint32_t>(m_Seed);
					comp.AutoDeformTerrain = m_AutoDeformTerrain;
					comp.LivePreview = m_LivePreview;
					m_BoundEntity = static_cast<entt::entity>(pcgEnt);
					host.SetSelectedEntity(pcgEnt);
					m_StatusFeedback = Wui::Tr("panel.pcg.status.created", "已创建并绑定新的 PCG 空间生成器实体。");
					host.MarkDocumentDirty();
				}
			}
			curY += 32.0f;
		}
		else
		{
			auto& comp = boundEntity.GetComponent<BiomePCGComponent>();
			std::string tagStr = Wui::Tr("panel.pcg.bound_entity", "当前绑定实体: ");
			if (boundEntity.HasComponent<TagComponent>())
				tagStr += StringPool::Get().NameOf(boundEntity.GetComponent<TagComponent>().Tag);
			else
				tagStr += Wui::Tr("panel.pcg.entity", "实体") + " " + std::to_string(static_cast<uint32_t>(m_BoundEntity));
			tagStr += " [ID: " + std::to_string(static_cast<uint32_t>(m_BoundEntity)) + "]";

			const Wui::WuiRect bindBarRect { startX, curY, contentW, 22.0f };
			Wui::PanelBackground(ctx, bindBarRect, Wui::WuiColor{ 0.10f, 0.22f, 0.16f, 0.85f }, 3.0f);
			Wui::HighlightOutline(ctx, bindBarRect, Wui::WuiColor{ 0.20f, 0.85f, 0.40f, 0.85f }, 3.0f, 1.0f);
			Wui::Label(ctx, { startX + 8.0f, curY + 2.0f }, tagStr.c_str(), theme.Success, theme.FontSizeSmall);
			curY += 26.0f;

			m_BoundsRadius = comp.BoundsRadius;
			m_BoundsHeight = comp.BoundsHeight;
			m_DensityMultiplier = comp.DensityMultiplier;
			m_ClearanceMargin = comp.ClearanceMargin;
			m_Seed = static_cast<int32_t>(comp.Seed);
			m_AutoDeformTerrain = comp.AutoDeformTerrain;
			m_LivePreview = comp.LivePreview;

			// Follow Inspector edits and entity changes without replacing an explicitly opened graph.
			const auto& rulePath = StringPool::Get().PathOf(comp.RuleAsset.Path);
			const auto binding = std::to_string(reinterpret_cast<uintptr_t>(activeScene.get())) + "/"
				+ std::to_string(static_cast<uint32_t>(m_BoundEntity)) + "/" + rulePath;
			if (binding != m_ObservedRuleBinding)
			{
				m_ObservedRuleBinding = binding;
				if (!m_ExplicitGraphOpen)
				{
					// Do not expose the last entity's layers or spawn points if the
					// new reference is empty or could not be loaded.
					m_GraphLoadFailed = false;
					m_GraphAssetPath = rulePath;
					m_GraphBaseline.clear();
					PCGBiomeGenerator::ResetRuleGraphToDefault(comp);
					ResetGraphPreview();
					m_StatusFeedback.clear();
					if (!rulePath.empty()) LoadGraphAsset(rulePath);
				}
			}
		}
		m_ExplicitGraphOpen = false;

		Wui::Label(ctx, { startX, curY }, Wui::EllipsizeMiddleToWidth(ctx, m_StatusFeedback, contentW, theme.FontSizeSmall),
			theme.Accent, theme.FontSizeSmall);
		Wui::Tooltip(ctx, { startX, curY, contentW, 20.0f }, m_StatusFeedback);
		curY += 20.0f;

		const std::vector<std::string> tabs = {
			Wui::Tr("panel.pcg.tab.rules", "规则管线"),
			Wui::Tr("panel.pcg.tab.scatter", "散布烘焙"),
			Wui::Tr("panel.pcg.tab.splines", "道路平整"),
			Wui::Tr("panel.pcg.tab.scripting", "脚本算子"),
			Wui::Tr("panel.pcg.tab.telemetry", "遥测指标")
		};
		if (Wui::TabBar(ctx, Wui::HashId("pcg.tabs"), { startX, curY, contentW, 28.0f }, tabs, m_ActiveTabIdx, theme))
		{
			m_ActiveTab = static_cast<PCGEditorTab>(m_ActiveTabIdx);
		}
		curY += 34.0f;

		const float scrollH = std::max(120.0f, rect.H - (curY - rect.Y) - 4.0f);
		const Wui::WuiRect scrollAreaRect { startX, curY, contentW, scrollH };
		const float contentH = EstimateTabContentHeight();

		if (Wui::BeginScrollArea(ctx, scrollAreaRect, contentH, m_TabScrollY, theme, Wui::HashId("pcg.scroll_area")))
		{
			float tabCurY = scrollAreaRect.Y - m_TabScrollY;
			const float tabContentW = contentW - 12.0f;

			switch (m_ActiveTab)
			{
			case PCGEditorTab::Rules:
				RenderRulesTab(ctx, startX, tabCurY, tabContentW, theme, host);
				break;
			case PCGEditorTab::Scatter:
				RenderScatterTab(ctx, startX, tabCurY, tabContentW, theme, host);
				break;
			case PCGEditorTab::SplineRoads:
				RenderSplineRoadsTab(ctx, startX, tabCurY, tabContentW, theme, host);
				break;
			case PCGEditorTab::Scripting:
				RenderScriptingTab(ctx, startX, tabCurY, tabContentW, theme, host);
				break;
			case PCGEditorTab::Telemetry:
				RenderTelemetryTab(ctx, startX, tabCurY, tabContentW, theme, host);
				break;
			}

			Wui::EndScrollArea(ctx);
		}
	}

	void PCGEditorPanel::RenderRulesTab(Wui::WuiContext& ctx, float startX, float& curY, float contentW, const Wui::WuiTheme& theme, PanelHost& host)
	{
		Wui::Label(ctx, { startX, curY + 2.0f }, Wui::Tr("panel.pcg.rules.title", "纯规则点阵生成管线").c_str(), theme.Accent, theme.FontSizeBody);
		curY += 24.0f;

		const float halfW = (contentW - theme.PadSmall) * 0.5f;

		auto activeScene = host.GetActiveScene();
		BiomePCGComponent* boundCompPtr = nullptr;
		if (activeScene && m_BoundEntity != entt::null && activeScene->GetRegistry().valid(m_BoundEntity))
		{
			boundCompPtr = activeScene->GetRegistry().try_get<BiomePCGComponent>(m_BoundEntity);
		}

		PCGRuleGraphDesc& graph = PCGBiomeGenerator::GetMutableRuleGraph();

		const float btnW4 = (contentW - theme.PadSmall * 4.0f) / 5.0f;
		if (Wui::Button(ctx, Wui::HashId("pcg.btn.add_layer"), { startX, curY, btnW4, 24.0f }, Wui::Tr("panel.pcg.rules.add_layer", "+ 新建规则层"), theme))
		{
			PCGBiomeLayerDesc newLayer;
			newLayer.LayerName = Wui::Tr("panel.pcg.layer.default_name", "规则图层") + " " + std::to_string(graph.Layers.size() + 1);
			newLayer.Enabled = true;
			newLayer.Priority = 1.0f;
			newLayer.ColorTag = glm::vec4(0.2f + 0.15f * (graph.Layers.size() % 5), 0.75f, 0.4f, 0.9f);
			newLayer.ElevationBand = { -1000.0f, 5000.0f, 0.0f };
			newLayer.SlopeDegrees = { 0.0f, 90.0f, 0.0f };
			newLayer.DensityMask = { 0.0f, 1.0f, 0.0f };
			graph.Layers.push_back(newLayer);
			m_ExpandedLayerIdx = static_cast<int>(graph.Layers.size() - 1);
			m_StatusFeedback = Wui::TrFormat("panel.pcg.status.layer_added", "已添加空白规则图层: {name}", {{"name", newLayer.LayerName}});
			host.MarkDocumentDirty();
		}

		const bool zhRules = Wui::GetLanguage().rfind("zh", 0) == 0;
		if (Wui::ButtonEx(ctx, Wui::HashId("pcg.btn.save_asset"), { startX + (btnW4 + theme.PadSmall), curY, btnW4, 24.0f },
			Wui::Tr("panel.pcg.rules.save_asset", "保存资产"), theme, !m_GraphLoadFailed && !host.IsReadOnlyMode(), false,
			m_GraphLoadFailed ? (zhRules ? "读取失败，修复原件后请重新加载。" : "Repair and reload the graph before saving.") : ""))
		{
			auto logical = m_GraphAssetPath;
			if (logical.empty())
			{
				logical = "pcg/custom_rules.wpcggraph";
				std::error_code ec;
				if (std::filesystem::exists(ResolvePcgAssetPath(logical, true), ec))
					logical = "pcg/custom_rules_" + std::to_string(static_cast<uint64_t>(UUID{})) + ".wpcggraph";
			}
			std::string error;
			if (SaveRuleGraphToPath(ResolvePcgAssetPath(logical, true), graph, m_GraphBaseline, error))
			{
				m_GraphAssetPath = logical;
				PCGGraphAsset::ClearCache();
				if (boundCompPtr) boundCompPtr->RuleAsset = AssetRef::FromPath(logical);
				RefreshAssetCaches();
				m_StatusFeedback = Wui::TrFormat("panel.pcg.status.saved", "规则图资产已成功保存至: {path}", {{"path", logical}});
				host.MarkDocumentDirty();
			}
			else
			{
				m_StatusFeedback = (zhRules ? "保存失败，草稿已保留。 " : "Save failed. Edits kept. ") + error;
				host.Notify(m_StatusFeedback);
			}
		}

		if (Wui::Button(ctx, Wui::HashId("pcg.btn.load_asset"), { startX + (btnW4 + theme.PadSmall) * 2.0f, curY, btnW4, 24.0f },
			Wui::Tr("panel.pcg.rules.load_asset", "加载资产"), theme))
		{
			if (m_GraphAssetPath.empty())
				m_StatusFeedback = Wui::Tr("panel.pcg.status.no_graph_selected", "加载失败：未选择有效的规则图资产。");
			else
			{
				LoadGraphAsset(m_GraphAssetPath);
				m_ExplicitGraphOpen = false;
				if (!m_GraphLoadFailed) PCGGraphAsset::ClearCache();
			}
		}

		if (Wui::Button(ctx, Wui::HashId("pcg.btn.clear_all_layers"), { startX + (btnW4 + theme.PadSmall) * 3.0f, curY, btnW4, 24.0f }, Wui::Tr("panel.pcg.rules.clear_canvas", "清空画布"), theme))
		{
			graph.Layers.clear();
			ResetGraphPreview();
			m_StatusFeedback = Wui::Tr("panel.pcg.status.cleared_layers", "已清空所有规则图层并恢复空白画布。");
			host.MarkDocumentDirty();
		}

		if (Wui::Button(ctx, Wui::HashId("pcg.btn.refresh_assets"), { startX + (btnW4 + theme.PadSmall) * 4.0f, curY, btnW4, 24.0f }, Wui::Tr("panel.pcg.rules.refresh_assets", "刷新资产清单"), theme))
		{
			RefreshAssetCaches();
			m_StatusFeedback = Wui::Tr("panel.pcg.status.refreshed_assets", "已刷新工程网格模型与材质资产清单。");
		}
		curY += 30.0f;

		const auto owner = std::to_string(reinterpret_cast<uintptr_t>(activeScene.get())) + "/"
			+ std::to_string(static_cast<uint32_t>(m_BoundEntity));
		const auto graphLabel = Wui::Tr("panel.pcg.rules.graph_file", "PCG rule graph (.wpcggraph):");
		Wui::Label(ctx, { startX, curY + 4.0f }, graphLabel, theme.TextMuted, theme.FontSizeSmall);
		Editor::AssetFieldOptions graphOptions;
		graphOptions.Extensions = ".wpcggraph|.wpcg";
		graphOptions.AllowEngine = false; // PCGGraphAsset::GetOrLoad resolves project paths.
		graphOptions.Owner = owner;
		graphOptions.Enabled = !host.IsReadOnlyMode();
		graphOptions.EmptyLabel = Wui::Tr("panel.pcg.opts.blank_graph", "(Blank rule graph)");
		graphOptions.Tooltip = Wui::Tr("panel.pcg.rules.pick_title", "Choose a PCG rule graph");
		PCGRuleGraphDesc loaded;
		std::string sourceBytes;
		graphOptions.ValidateCommit = [&](const std::string& picked) {
			if (picked.empty()) return true;
			std::string error;
			if (LoadRuleGraphFromPath(ResolvePcgAssetPath(picked), loaded, sourceBytes, &error)) return true;
			m_StatusFeedback = Wui::TrFormat("panel.pcg.status.load_graph_failed", "Failed to load the rule graph: {err}", {{"err", error}});
			return false;
		};
		if (Editor::AssetReferenceField(ctx, Wui::HashId("pcg.combo.graph_path"),
			{ startX + 160.0f, curY, contentW - 160.0f, 24.0f }, graphLabel, m_GraphAssetPath, graphOptions, host))
		{
			if (!m_GraphAssetPath.empty())
			{
				graph = std::move(loaded);
				m_StatusFeedback = Wui::TrFormat("panel.pcg.status.loaded_graph", "Loaded PCG rule graph: {path}", {{"path", m_GraphAssetPath}});
			}
			else
			{
				graph = PCGRuleGraphDesc::CreateBlank();
				m_StatusFeedback.clear();
			}
			m_GraphLoadFailed = false;
			m_GraphBaseline = std::move(sourceBytes);
			ResetGraphPreview();
			if (boundCompPtr)
			{
				boundCompPtr->RuleAsset = m_GraphAssetPath.empty() ? AssetRef{} : AssetRef::FromPath(m_GraphAssetPath);
				m_ObservedRuleBinding = owner + "/" + m_GraphAssetPath;
				host.MarkDocumentDirty();
			}
		}
		curY += 26.0f;

		Wui::Label(ctx, { startX, curY + 2.0f }, Wui::Tr("panel.pcg.grid.spacing_jitter", "网格采样间距 (m) 与扰动:").c_str(), theme.Text, theme.FontSizeSmall);
		curY += 20.0f;
		if (Wui::DragFloat(ctx, Wui::HashId("pcg.sample_spacing"), { startX, curY, halfW, 22.0f }, graph.SampleSpacing, 0.2f, 0.2f, 50.0f, theme))
		{
			graph.SampleSpacing = std::clamp(graph.SampleSpacing, 0.2f, 50.0f);
			host.MarkDocumentDirty();
		}
		if (Wui::DragFloat(ctx, Wui::HashId("pcg.jitter_factor"), { startX + halfW + theme.PadSmall, curY, halfW, 22.0f }, graph.JitterFactor, 0.05f, 0.0f, 1.0f, theme))
		{
			graph.JitterFactor = std::clamp(graph.JitterFactor, 0.0f, 1.0f);
			host.MarkDocumentDirty();
		}
		curY += 28.0f;

		if (graph.Layers.empty())
		{
			const Wui::WuiRect emptyRect { startX, curY, contentW, 80.0f };
			Wui::PanelBackground(ctx, emptyRect, Wui::WuiColor { 0.12f, 0.15f, 0.18f, 0.85f }, 4.0f);
			Wui::HighlightOutline(ctx, emptyRect, Wui::WuiColor { 0.40f, 0.50f, 0.60f, 0.50f }, 4.0f, 1.0f);

			Wui::Label(ctx, { startX + 16.0f, curY + 16.0f }, Wui::Tr("panel.pcg.canvas.empty_title", "空白规则画布 (未绑定预设)").c_str(), theme.Accent, theme.FontSizeBody);
			Wui::Label(ctx, { startX + 16.0f, curY + 42.0f }, Wui::Tr("panel.pcg.canvas.empty_desc", "当前规则图为空。点击上方 [+ 新建图层] 开始构建生成规则。").c_str(), theme.TextMuted, theme.FontSizeSmall);
			curY += 92.0f;
			return;
		}

		int layerToDelete = -1;
		for (size_t i = 0; i < graph.Layers.size(); ++i)
		{
			auto& layer = graph.Layers[i];
			const bool isExpanded = (m_ExpandedLayerIdx == static_cast<int>(i));

			const float baseH = isExpanded ? 180.0f : 34.0f;
			const float entryH = 116.0f;
			const float cardH = isExpanded ? (baseH + static_cast<float>(layer.Entries.size()) * entryH) : 34.0f;
			const Wui::WuiRect layerCard { startX, curY, contentW, cardH };
			Wui::PanelBackground(ctx, layerCard, Wui::WuiColor { 0.10f, 0.13f, 0.17f, 0.90f }, 4.0f);
			const Wui::WuiColor outlineCol { layer.ColorTag.r, layer.ColorTag.g, layer.ColorTag.b, layer.ColorTag.a };
			Wui::HighlightOutline(ctx, layerCard, outlineCol, 4.0f, isExpanded ? 1.5f : 1.0f);

			float cardRowY = curY + 6.0f;

			const Wui::WuiRect foldBtnRect { startX + 6.0f, cardRowY, 20.0f, 22.0f };
			auto foldTheme = theme;
			foldTheme.ButtonBg = { 0, 0, 0, 0 };
			foldTheme.Border = { 0, 0, 0, 0 };
			foldTheme.Text = isExpanded ? theme.Accent : theme.TextMuted;
			if (Wui::Button(ctx, Wui::HashId(("pcg.layer.fold." + std::to_string(i)).c_str()), foldBtnRect, isExpanded ? "▼" : "▶", foldTheme))
			{
				m_ExpandedLayerIdx = isExpanded ? -1 : static_cast<int>(i);
			}

			char titleBuf[128];
			std::snprintf(titleBuf, sizeof(titleBuf), "[%zu] %s ", i + 1, layer.LayerName.c_str(), layer.Entries.size());
			Wui::Label(ctx, { startX + 32.0f, cardRowY + 2.0f }, titleBuf, theme.Text, theme.FontSizeSmall);

			const Wui::WuiRect delBtnRect { startX + contentW - 48.0f, cardRowY, 42.0f, 22.0f };
			auto delTheme = theme;
			delTheme.Text = Wui::WuiColor{ 0.95f, 0.35f, 0.30f, 1.0f };
			if (Wui::Button(ctx, Wui::HashId(("pcg.layer.del." + std::to_string(i)).c_str()), delBtnRect, Wui::Tr("panel.pcg.entry.delete", "移除条目").c_str(), delTheme))
			{
				layerToDelete = static_cast<int>(i);
			}

			if (isExpanded)
			{
				cardRowY += 28.0f;

				Wui::Label(ctx, { startX + 10.0f, cardRowY + 2.0f }, Wui::Tr("panel.pcg.layer.name", "图层名称:").c_str(), theme.TextMuted, theme.FontSizeSmall);
				char nameBuf[128];
				std::snprintf(nameBuf, sizeof(nameBuf), "%s", layer.LayerName.c_str());
				std::string nameStr(nameBuf);
				if (Wui::TextField(ctx, Wui::HashId(("pcg.layer.name." + std::to_string(i)).c_str()),
					{ startX + 70.0f, cardRowY, 160.0f, 22.0f }, nameStr, theme))
				{
					layer.LayerName = nameStr;
					host.MarkDocumentDirty();
				}

				Wui::Label(ctx, { startX + 245.0f, cardRowY + 2.0f }, Wui::Tr("panel.pcg.layer.priority", "计算优先级:").c_str(), theme.TextMuted, theme.FontSizeSmall);
				Wui::DragFloat(ctx, Wui::HashId(("pcg.layer.prio." + std::to_string(i)).c_str()),
					{ startX + 295.0f, cardRowY, contentW - 305.0f, 22.0f }, layer.Priority, 0.1f, 0.1f, 10.0f, theme);
				cardRowY += 26.0f;

				Wui::Label(ctx, { startX + 10.0f, cardRowY + 2.0f }, Wui::Tr("panel.pcg.layer.elevation", "海拔高度限制 (m):").c_str(), theme.TextMuted, theme.FontSizeSmall);
				const float filterHalfW = (contentW - 130.0f) * 0.5f;
				Wui::DragFloat(ctx, Wui::HashId(("pcg.layer.elev_min." + std::to_string(i)).c_str()),
					{ startX + 110.0f, cardRowY, filterHalfW, 20.0f }, layer.ElevationBand.Min, 1.0f, -5000.0f, 5000.0f, theme);
				Wui::DragFloat(ctx, Wui::HashId(("pcg.layer.elev_max." + std::to_string(i)).c_str()),
					{ startX + 110.0f + filterHalfW + 4.0f, cardRowY, filterHalfW, 20.0f }, layer.ElevationBand.Max, 1.0f, -5000.0f, 5000.0f, theme);
				cardRowY += 24.0f;

				Wui::Label(ctx, { startX + 10.0f, cardRowY + 2.0f }, Wui::Tr("panel.pcg.layer.slope", "最大允许坡度 (°):").c_str(), theme.TextMuted, theme.FontSizeSmall);
				Wui::DragFloat(ctx, Wui::HashId(("pcg.layer.slope_min." + std::to_string(i)).c_str()),
					{ startX + 110.0f, cardRowY, filterHalfW, 20.0f }, layer.SlopeDegrees.Min, 0.5f, 0.0f, 90.0f, theme);
				Wui::DragFloat(ctx, Wui::HashId(("pcg.layer.slope_max." + std::to_string(i)).c_str()),
					{ startX + 110.0f + filterHalfW + 4.0f, cardRowY, filterHalfW, 20.0f }, layer.SlopeDegrees.Max, 0.5f, 0.0f, 90.0f, theme);
				cardRowY += 24.0f;

				Wui::Label(ctx, { startX + 10.0f, cardRowY + 2.0f }, Wui::Tr("panel.pcg.layer.noise", "Perlin 噪声密度掩模:").c_str(), theme.TextMuted, theme.FontSizeSmall);
				Wui::DragFloat(ctx, Wui::HashId(("pcg.layer.mask_min." + std::to_string(i)).c_str()),
					{ startX + 110.0f, cardRowY, filterHalfW, 20.0f }, layer.DensityMask.Min, 0.02f, 0.0f, 1.0f, theme);
				Wui::DragFloat(ctx, Wui::HashId(("pcg.layer.mask_max." + std::to_string(i)).c_str()),
					{ startX + 110.0f + filterHalfW + 4.0f, cardRowY, filterHalfW, 20.0f }, layer.DensityMask.Max, 0.02f, 0.0f, 1.0f, theme);
				cardRowY += 26.0f;

				char entSummary[128];
				std::snprintf(entSummary, sizeof(entSummary), "%s: %zu", Wui::Tr("panel.pcg.layer.entry_count", "条目数量").c_str(), layer.Entries.size());
				Wui::Label(ctx, { startX + 10.0f, cardRowY + 2.0f }, entSummary, theme.Accent, theme.FontSizeSmall);

				if (Wui::Button(ctx, Wui::HashId(("pcg.layer.add_entry." + std::to_string(i)).c_str()),
					{ startX + 170.0f, cardRowY, contentW - 180.0f, 20.0f }, Wui::Tr("panel.pcg.layer.add_mesh", "+ 添加网格").c_str(), theme))
				{
					PCGSpawnEntry entry;
					entry.Name = Wui::Tr("panel.pcg.entry.default_name", "条目") + " " + std::to_string(layer.Entries.size() + 1);
					entry.SelectionWeight = 1.0f;
					entry.ScaleRange = glm::vec2(0.85f, 1.25f);
					entry.MeshAsset = AssetRef::FromPath("engine/models/foliage/grass_cluster.wmodel");
					layer.Entries.push_back(entry);
					host.MarkDocumentDirty();
				}
				cardRowY += 26.0f;

				int entryToDelete = -1;
				for (size_t j = 0; j < layer.Entries.size(); ++j)
				{
					auto& entry = layer.Entries[j];
					const Wui::WuiRect entryCardRect { startX + 8.0f, cardRowY, contentW - 16.0f, 110.0f };
					Wui::PanelBackground(ctx, entryCardRect, Wui::WuiColor { 0.07f, 0.09f, 0.13f, 0.95f }, 3.0f);
					Wui::HighlightOutline(ctx, entryCardRect, Wui::WuiColor { 0.22f, 0.30f, 0.40f, 0.85f }, 3.0f, 1.0f);

					float entSubY = cardRowY + 4.0f;
					const float innerX = startX + 14.0f;
					const float innerW = contentW - 28.0f;

					char entTitle[64];
					std::snprintf(entTitle, sizeof(entTitle), "%s %zu:", Wui::Tr("panel.pcg.entry.num", "资产条目").c_str(), j + 1);
					Wui::Label(ctx, { innerX, entSubY + 2.0f }, entTitle, theme.Text, theme.FontSizeSmall);

					std::string entryName = entry.Name;
					if (Wui::TextField(ctx, Wui::HashId(("pcg.ent.name." + std::to_string(i) + "." + std::to_string(j)).c_str()),
						{ innerX + 60.0f, entSubY, 130.0f, 20.0f }, entryName, theme))
					{
						entry.Name = entryName;
						host.MarkDocumentDirty();
					}

					Wui::Label(ctx, { innerX + 200.0f, entSubY + 2.0f }, Wui::Tr("panel.pcg.entry.weight", "生成权重:").c_str(), theme.TextMuted, theme.FontSizeSmall);
					Wui::DragFloat(ctx, Wui::HashId(("pcg.ent.weight." + std::to_string(i) + "." + std::to_string(j)).c_str()),
						{ innerX + 265.0f, entSubY, 55.0f, 20.0f }, entry.SelectionWeight, 0.05f, 0.01f, 10.0f, theme);

					auto rmTheme = theme;
					rmTheme.Text = Wui::WuiColor{ 0.95f, 0.35f, 0.30f, 1.0f };
					if (Wui::Button(ctx, Wui::HashId(("pcg.ent.del." + std::to_string(i) + "." + std::to_string(j)).c_str()),
						{ innerX + innerW - 55.0f, entSubY, 50.0f, 20.0f }, Wui::Tr("panel.pcg.entry.delete", "移除").c_str(), rmTheme))
					{
						entryToDelete = static_cast<int>(j);
					}
					entSubY += 24.0f;

					const auto suffix = std::to_string(i) + "." + std::to_string(j);
					const auto entryOwner = owner + "/" + m_GraphAssetPath + "/" + suffix + "/" + layer.LayerName + "/" + entry.Name;
					const auto drawEntryAsset = [&](const char* key, const std::string& label, const std::string& empty,
						const char* extensions, AssetRef& reference)
					{
						Wui::Label(ctx, { innerX, entSubY + 2.0f }, label, theme.TextMuted, theme.FontSizeSmall);
						Editor::AssetFieldOptions options;
						options.Extensions = extensions;
						options.Owner = entryOwner;
						options.Enabled = !host.IsReadOnlyMode();
						options.EmptyLabel = empty;
						std::string path = StringPool::Get().PathOf(reference.Path);
						if (Editor::AssetReferenceField(ctx, Wui::HashId((std::string(key) + suffix).c_str()),
							{ innerX + 130.0f, entSubY, innerW - 130.0f, 20.0f }, label, path, options, host))
						{
							reference = path.empty() ? AssetRef{} : AssetRef::FromPath(path);
							host.MarkDocumentDirty();
						}
						entSubY += 24.0f;
					};
					drawEntryAsset("pcg.ent.mesh_combo.", Wui::Tr("panel.pcg.entry.mesh", "Static mesh:"),
						Wui::Tr("panel.pcg.opts.no_model", "(No mesh)"), ".wmodel", entry.MeshAsset);
					drawEntryAsset("pcg.ent.mat_combo.", Wui::Tr("panel.pcg.entry.mat", "Material override:"),
						Wui::Tr("panel.pcg.opts.default_mat", "(Default material)"), ".wmat|.wtex", entry.MaterialAsset);

					Wui::Label(ctx, { innerX, entSubY + 2.0f }, Wui::Tr("panel.pcg.entry.scale", "缩放范围 (最小/最大):").c_str(), theme.TextMuted, theme.FontSizeSmall);
					Wui::DragFloat(ctx, Wui::HashId(("pcg.ent.smin." + std::to_string(i) + "." + std::to_string(j)).c_str()),
						{ innerX + 90.0f, entSubY, 45.0f, 20.0f }, entry.ScaleRange.x, 0.05f, 0.1f, 5.0f, theme);
					Wui::DragFloat(ctx, Wui::HashId(("pcg.ent.smax." + std::to_string(i) + "." + std::to_string(j)).c_str()),
						{ innerX + 140.0f, entSubY, 45.0f, 20.0f }, entry.ScaleRange.y, 0.05f, 0.1f, 5.0f, theme);

					Wui::Label(ctx, { innerX + 195.0f, entSubY + 2.0f }, Wui::Tr("panel.pcg.entry.align_normal", "贴合地面法线:").c_str(), theme.TextMuted, theme.FontSizeSmall);
					Wui::DragFloat(ctx, Wui::HashId(("pcg.ent.align." + std::to_string(i) + "." + std::to_string(j)).c_str()),
						{ innerX + 250.0f, entSubY, 45.0f, 20.0f }, entry.AlignToNormal, 0.05f, 0.0f, 1.0f, theme);

					bool phys = entry.EnablePhysicalInteraction;
					if (Wui::Checkbox(ctx, Wui::HashId(("pcg.ent.phys." + std::to_string(i) + "." + std::to_string(j)).c_str()),
						{ innerX + 305.0f, entSubY, innerW - 310.0f, 20.0f }, Wui::Tr("panel.pcg.entry.physics_bending", "物理弯曲").c_str(), phys, theme))
					{
						entry.EnablePhysicalInteraction = phys;
						host.MarkDocumentDirty();
					}

					cardRowY += entryH;
				}

				if (entryToDelete >= 0 && entryToDelete < static_cast<int>(layer.Entries.size()))
				{
					layer.Entries.erase(layer.Entries.begin() + entryToDelete);
					host.MarkDocumentDirty();
				}
			}

			curY += cardH + 8.0f;
		}

		if (layerToDelete >= 0 && layerToDelete < static_cast<int>(graph.Layers.size()))
		{
			graph.Layers.erase(graph.Layers.begin() + layerToDelete);
			if (m_ExpandedLayerIdx >= static_cast<int>(graph.Layers.size()))
				m_ExpandedLayerIdx = static_cast<int>(graph.Layers.size()) - 1;
			m_StatusFeedback = Wui::Tr("panel.pcg.status.layer_removed", "已移除所选规则图层。");
			host.MarkDocumentDirty();
		}
	}

	void PCGEditorPanel::RenderScatterTab(Wui::WuiContext& ctx, float startX, float& curY, float contentW, const Wui::WuiTheme& theme, PanelHost& host)
	{
		const bool zh = Wui::GetLanguage().rfind("zh", 0) == 0;
		const auto scene = host.GetActiveScene();
		if (!scene || host.IsReadOnlyMode() || FoliageData::IsMutationLocked()
			|| !scene->GetRegistry().valid(m_BoundEntity) || !scene->GetRegistry().all_of<BiomePCGComponent>(m_BoundEntity))
		{
			Wui::Label(ctx, { startX, curY }, zh ? "请在编辑模式下选择生成器。" : "Select a generator in Edit mode.",
				theme.Warning, theme.FontSizeSmall);
			return;
		}
		auto& registry = scene->GetRegistry();
		auto& generator = registry.get<BiomePCGComponent>(m_BoundEntity);
		const float labelW = std::min(112.0f, contentW * 0.55f);
		const float fieldW = std::max(16.0f, contentW - labelW);
		Wui::Label(ctx, { startX, curY + 4.0f }, zh ? "散布密度 ×" : "Density ×", theme.Text, theme.FontSizeSmall);
		if (Wui::DragFloat(ctx, Wui::HashId("pcg.density_mult"), { startX + labelW, curY, fieldW, 24.0f },
			m_DensityMultiplier, 0.1f, 0.05f, 10.0f, theme))
		{
			generator.DensityMultiplier = std::clamp(m_DensityMultiplier, 0.05f, 10.0f);
			ResetGraphPreview();
			host.MarkDocumentDirty();
		}
		Wui::Tooltip(ctx, { startX + labelW, curY, fieldW, 24.0f },
			zh ? "默认 1 倍。更改后须重新预览。" : "Default 1×. Preview again after a change.");
		curY += 28.0f;
		Wui::Label(ctx, { startX, curY + 4.0f }, zh ? "实例缩放 ×" : "Scale ×", theme.Text, theme.FontSizeSmall);
		Wui::DragFloat(ctx, Wui::HashId("pcg.scale_mult"), { startX + labelW, curY, fieldW, 24.0f },
			m_ScaleMultiplier, 0.05f, 0.2f, 3.0f, theme);
		Wui::Tooltip(ctx, { startX + labelW, curY, fieldW, 24.0f },
			zh ? "烘焙时乘以预览点的原始缩放，默认 1 倍。" : "Multiplies preview scales when baking. Default 1×.");
		curY += 32.0f;

		const bool generate = Wui::ButtonEx(ctx, Wui::HashId("pcg.btn.generate_cloud"), { startX, curY, contentW, 24.0f },
			Wui::Tr("panel.pcg.scatter.btn_preview", "1. Preview scatter points"), theme, !m_GraphLoadFailed, false,
			m_GraphLoadFailed ? (zh ? "请先重新加载规则图。" : "Reload the rule graph first.") : "") || m_GenerateRequested;
		m_GenerateRequested = false;
		curY += 28.0f;
		if (generate || !m_CachedPoints.empty())
		{
			std::shared_ptr<TerrainData> terrain;
			glm::mat4 world(1.0f);
			const bool ownTerrain = registry.all_of<TerrainComponent>(m_BoundEntity);
			for (auto [handle, component] : registry.view<TerrainComponent>().each())
			{
				if (ownTerrain && handle != m_BoundEntity) continue;
				if (const auto* wt = registry.try_get<WorldTransformComponent>(handle)) world = wt->Matrix;
				else if (const auto* tr = registry.try_get<TransformComponent>(handle)) world = tr->GetLocalMatrix();
				terrain = TerrainRenderer::GetOrCreateTerrainData(component.TerrainAsset, component.CellSize, component.HeightScale);
				if (terrain) break;
			}
			const auto& graph = PCGBiomeGenerator::GetActiveRuleGraph();
			if (generate)
			{
				ResetGraphPreview();
				if (!terrain || m_GraphLoadFailed)
					m_StatusFeedback = zh ? "请先检查地形与规则图。" : "Check the terrain and rule graph first.";
				else
				{
					PCGBiomeGenerator::GenerateBiomePoints(*terrain, generator, m_CachedPoints, world, nullptr, 6.0f, &graph);
					m_PreviewScene = scene;
					m_PreviewEntity = m_BoundEntity;
					m_PreviewTerrain = terrain;
					m_PreviewTerrainWorld = world;
					m_PreviewRevision = terrain->GeometryRevision();
					m_PreviewDensity = generator.DensityMultiplier;
					m_PreviewSeed = generator.Seed;
					m_PreviewGraph = graph.ToYamlString();
					host.SetSelectedEntity(Entity(scene.get(), m_BoundEntity));
					m_StatusFeedback = (zh ? "预览点数 " : "Preview points ") + std::to_string(m_CachedPoints.size());
				}
			}
			else if (!terrain || m_PreviewScene.lock() != scene || m_PreviewEntity != m_BoundEntity
				|| m_PreviewTerrain.lock() != terrain || world != m_PreviewTerrainWorld
				|| m_PreviewRevision != terrain->GeometryRevision() || generator.Seed != m_PreviewSeed
				|| generator.DensityMultiplier != m_PreviewDensity)
			{
				ResetGraphPreview();
				m_StatusFeedback = zh ? "输入已改变，请重新预览。" : "Inputs changed. Preview again.";
			}
		}

		struct Target { entt::entity Handle; std::string Path; };
		std::vector<Target> targets;
		std::vector<std::string> names { zh ? "选择目标植被层…" : "Select target foliage layer…" };
		int index = 0;
		for (auto [handle, layer] : registry.view<FoliageComponent>().each())
		{
			if (!layer.FoliageAsset.HasPath()) continue;
			const auto path = StringPool::Get().PathOf(layer.FoliageAsset.Path);
			const auto* tag = registry.try_get<TagComponent>(handle);
			const std::string name = tag ? StringPool::Get().NameOf(tag->Tag) : "Foliage";
			targets.push_back({ handle, path });
			names.push_back(name + " · " + path + " [" + std::to_string(static_cast<uint32_t>(handle)) + "]");
			if (m_TargetEntity == handle && m_TargetAsset == path) index = static_cast<int>(targets.size());
		}
		Wui::Label(ctx, { startX, curY }, zh ? "目标植被层" : "Target layer", theme.Text, theme.FontSizeSmall);
		curY += 20.0f;
		if (Wui::Combo(ctx, Wui::HashId("pcg.target.foliage"), { startX, curY, contentW, 24.0f }, "", names, index, theme))
		{
			m_BakeReport.clear();
			m_TargetEntity = index > 0 ? targets.at(index - 1).Handle : entt::null;
			m_TargetAsset = index > 0 ? targets.at(index - 1).Path : "";
		}
		curY += 28.0f;
		const Wui::WuiRect createLayer { startX, curY, contentW, 24.0f };
		Wui::Tooltip(ctx, createLayer, zh ? "在本项目新建独立的植被文件并绑定图层实体。撤销创建会保留文件。"
			: "Create a project foliage asset and layer entity. Undo removes the entity and keeps the file.");
		if (Wui::Button(ctx, Wui::HashId("pcg.target.create"), createLayer,
			zh ? "新建独立植被层" : "Create separate foliage layer", theme))
		{
			auto layer = FoliagePanel::CreateProjectLayer(host, FoliageData{}, true);
			if (layer.IsValid())
			{
				m_TargetEntity = static_cast<entt::entity>(layer);
				m_TargetAsset = StringPool::Get().PathOf(layer.GetComponent<FoliageComponent>().FoliageAsset.Path);
				m_AppendGenerated = false;
				m_BakeReport.clear();
				m_StatusFeedback = (zh ? "已创建并重载 " : "Created and reloaded ") + m_TargetAsset;
			}
			return;
		}
		curY += 28.0f;
		if (!index)
		{
			Wui::Label(ctx, { startX, curY }, zh ? "请指定独立的 .wfoliage 资产。" : "Choose a separate .wfoliage asset.",
				theme.TextMuted, theme.FontSizeSmall);
			return;
		}

		auto& component = registry.get<FoliageComponent>(m_TargetEntity);
		const auto targetPath = FoliageRenderer::ResolveAssetPath(m_TargetAsset);
		std::error_code ec;
		const auto root = std::filesystem::weakly_canonical(Paths::AssetRoot(), ec);
		const auto destination = ec ? std::filesystem::path{} : std::filesystem::weakly_canonical(targetPath, ec);
		const auto relative = destination.lexically_relative(root);
		bool unique = true;
		for (const auto& other : targets)
		{
			if (other.Handle == m_TargetEntity) continue;
			const auto path = FoliageRenderer::ResolveAssetPath(other.Path);
			std::error_code aliasError;
			if (path == targetPath || std::filesystem::equivalent(path, targetPath, aliasError)) unique = false;
		}
		if (!unique || ec || Paths::AssetRoot().empty() || root.empty() || relative.empty() || *relative.begin() == ".." || destination.extension() != ".wfoliage")
		{
			Wui::Label(ctx, { startX, curY }, zh ? "目标必须是项目内独立的植被资产。" : "Use an unshared project foliage asset.",
				theme.Warning, theme.FontSizeSmall);
			return;
		}
		const auto data = FoliageRenderer::GetOrCreateFoliageData(component.FoliageAsset);
		if (!data)
		{
			Wui::Label(ctx, { startX, curY }, zh ? "无法读取该植被资产。" : "Cannot read this foliage asset.", theme.Warning, theme.FontSizeSmall);
			return;
		}
		int mode = m_AppendGenerated ? 1 : 0;
		const std::vector<std::string> modes = { zh ? "替换该层全部 PCG 实例" : "Replace all PCG instances in layer",
			zh ? "追加到该层" : "Append to layer" };
		if (Wui::Combo(ctx, Wui::HashId("pcg.bake.mode"), { startX, curY, contentW, 24.0f }, "", modes, mode, theme))
			m_AppendGenerated = mode == 1;
		curY += 28.0f;
		const auto generated = data->GetPCGInstanceCount();
		const auto hand = data->GetHandPaintedInstanceCount();
		const auto count = m_CachedPoints.size();
		const auto projected = count ? (m_AppendGenerated ? generated : 0) + count : generated;
		const std::string summary = (zh ? "预览 " : "Preview ") + std::to_string(count)
			+ " · PCG " + std::to_string(generated) + " → " + std::to_string(projected);
		Wui::Label(ctx, { startX, curY }, summary, theme.Accent, theme.FontSizeSmall);
		curY += 20.0f;
		Wui::Label(ctx, { startX, curY }, (zh ? "保留手绘 " : "Keep hand-painted ") + std::to_string(hand),
			theme.TextMuted, theme.FontSizeSmall);
		curY += 24.0f;
		const bool bake = Wui::Button(ctx, Wui::HashId("pcg.btn.bake_foliage"), { startX, curY, contentW, 24.0f },
			zh ? "2. 烘焙并保存目标植被层" : "2. Bake and save target layer", theme);
		curY += 28.0f;
		const bool clear = Wui::Button(ctx, Wui::HashId("pcg.btn.clear_pcg_only"), { startX, curY, contentW, 24.0f },
			zh ? "仅清除此层 PCG 实例并保存" : "Clear only this layer's PCG and save", theme);
		curY += 28.0f;
		if (bake || clear)
		{
			if (bake && (!count || m_PreviewGraph != PCGBiomeGenerator::GetActiveRuleGraph().ToYamlString()))
			{
				ResetGraphPreview();
				m_BakeReport = zh ? "请重新预览有效点云，未写入。" : "Preview valid points again. Nothing written.";
			}
			else if (clear && !generated)
				m_BakeReport = zh ? "没有可清除的 PCG 实例。" : "No generated instances to clear.";
			else
			{
				FoliageData candidate = *data;
				const auto changed = clear ? candidate.ClearPCGInstances()
					: PCGBiomeGenerator::BakeFoliage(m_CachedPoints, candidate, m_ScaleMultiplier,
						m_AppendGenerated ? PCGFoliageBakeMode::Append : PCGFoliageBakeMode::ReplaceGenerated);
				const auto after = candidate.GetPCGInstanceCount();
				std::filesystem::create_directories(destination.parent_path(), ec);
				auto* editor = host.GetFoliagePanel();
				std::string reason;
				if (!changed || candidate.GetHandPaintedInstanceCount() != hand || ec || !editor
					|| !editor->SaveGeneratedLayer(data, destination, candidate, reason))
					m_BakeReport = (zh ? "写入失败，原植被层未变。 " : "Save failed. Original layer kept. ") + reason;
				else
				{
					*data = std::move(candidate);
					component.InstanceCount = static_cast<uint32_t>(data->GetTotalInstanceCount());
					host.MarkDocumentDirty();
					m_BakeReport = (zh ? "已保存 · PCG " : "Saved · PCG ") + std::to_string(generated)
						+ " → " + std::to_string(after);
				}
			}
			host.Notify(m_BakeReport);
		}
		if (!m_BakeReport.empty())
			Wui::Label(ctx, { startX, curY }, Wui::EllipsizeMiddleToWidth(ctx, m_BakeReport, contentW, theme.FontSizeSmall),
				theme.Text, theme.FontSizeSmall);
	}

	void PCGEditorPanel::RenderSplineRoadsTab(Wui::WuiContext& ctx, float startX, float& curY, float contentW, const Wui::WuiTheme& theme, PanelHost& host)
	{
		Wui::Label(ctx, { startX, curY + 2.0f }, Wui::Tr("panel.pcg.road.title", "样条线道路沿线地形开挖与平整").c_str(), theme.Accent, theme.FontSizeBody);
		curY += 24.0f;

		const float halfW = (contentW - theme.PadSmall) * 0.5f;

		Wui::Label(ctx, { startX, curY + 2.0f }, Wui::Tr("panel.pcg.road.width", "道路平整宽度 (m):").c_str(), theme.Text, theme.FontSizeSmall);
		Wui::DragFloat(ctx, Wui::HashId("pcg.road.width"), { startX + 130.0f, curY, halfW - 130.0f, 22.0f }, m_RoadWidth, 0.5f, 1.0f, 50.0f, theme);

		Wui::Label(ctx, { startX + halfW + theme.PadSmall, curY + 2.0f }, Wui::Tr("panel.pcg.road.depth", "最大开挖/填方深度 (m):").c_str(), theme.Text, theme.FontSizeSmall);
		Wui::DragFloat(ctx, Wui::HashId("pcg.road.cut"), { startX + halfW + theme.PadSmall + 130.0f, curY, halfW - 130.0f, 22.0f }, m_RoadCutDepth, 0.1f, 0.0f, 10.0f, theme);
		curY += 26.0f;

		Wui::Label(ctx, { startX, curY + 2.0f }, Wui::Tr("panel.pcg.road.transition", "开挖填方过渡带宽度 (m):").c_str(), theme.Text, theme.FontSizeSmall);
		Wui::DragFloat(ctx, Wui::HashId("pcg.road.slope"), { startX + 130.0f, curY, halfW - 130.0f, 22.0f }, m_RoadSlopeTransition, 0.5f, 0.5f, 30.0f, theme);

		bool clearFoliage = m_ClearFoliageOnRoad;
		if (Wui::Checkbox(ctx, Wui::HashId("pcg.road.clear_foliage"), { startX + halfW + theme.PadSmall, curY, halfW, 22.0f }, Wui::Tr("panel.pcg.road.clear_foliage_chk", "清除路面上的生成物体与植被"), clearFoliage, theme))
		{
			m_ClearFoliageOnRoad = clearFoliage;
			host.MarkDocumentDirty();
		}
		curY += 28.0f;

		if (Wui::Button(ctx, Wui::HashId("pcg.road.btn_deform"), { startX, curY, contentW, 26.0f },
			Wui::Tr("panel.pcg.road.btn_deform", "沿样条线开挖/平整地形").c_str(), theme))
		{
			auto activeScene = host.GetActiveScene();
			if (activeScene)
			{
				std::shared_ptr<TerrainData> terrain;
				glm::mat4 terrainWorld(1.0f);
				for (auto [h, tc] : activeScene->GetRegistry().view<TerrainComponent>().each())
				{
					Entity e(activeScene.get(), h);
					if (e.HasComponent<TransformComponent>())
						terrainWorld = e.GetComponent<TransformComponent>().GetLocalMatrix();
					if (e.HasComponent<WorldTransformComponent>())
						terrainWorld = e.GetComponent<WorldTransformComponent>().Matrix;
					terrain = TerrainRenderer::GetOrCreateTerrainData(tc.TerrainAsset, tc.CellSize, tc.HeightScale);
					if (terrain)
					{
						auto* editor = host.GetTerrainPanel();
						if (!editor || host.IsReadOnlyMode() || !editor->ObserveTerrain(terrain, tc.TerrainAsset))
						{
							m_StatusFeedback = Wui::GetLanguage().rfind("zh", 0) == 0
								? "请先绑定可编辑的项目地形。" : "Assign an editable project terrain first.";
							return;
						}
						break;
					}
				}

				if (terrain)
				{
					uint32_t splinesProcessed = 0;
					for (auto [sh, splineComp] : activeScene->GetRegistry().view<SplineComponent>().each())
					{
						Spline3D spline;
						std::vector<glm::vec3> knots;
						const auto& children = Hierarchy::ChildrenOf(activeScene->GetRegistry(), sh);
						for (entt::entity ch : children)
						{
							if (const auto* kxf = activeScene->GetRegistry().try_get<TransformComponent>(ch))
								knots.push_back(kxf->Location);
						}
						if (knots.size() >= 2)
						{
							for (const auto& k : knots) spline.AddPoint(k);
							spline.SetClosedLoop(splineComp.ClosedLoop != 0);
							spline.UpdateTangents();
							PCGBiomeGenerator::DeformTerrainAlongSpline(*terrain, spline, m_RoadWidth, m_RoadCutDepth, m_RoadSlopeTransition, terrainWorld);
							splinesProcessed++;
						}
					}
					m_StatusFeedback = Wui::TrFormat("panel.pcg.status.splines_processed", "已完成对 {count} 条样条线道路沿线地形的开挖平整与标高放坡！", {{"count", std::to_string(splinesProcessed)}});
					host.MarkDocumentDirty();
				}
				else
				{
					m_StatusFeedback = Wui::Tr("panel.pcg.status.no_terrain", "当前场景中未找到地形组件 (TerrainComponent)。");
				}
			}
		}
		curY += 30.0f;
	}

	void PCGEditorPanel::RenderScriptingTab(Wui::WuiContext& ctx, float startX, float& curY, float contentW, const Wui::WuiTheme& theme, PanelHost& host)
	{
		Wui::Label(ctx, { startX, curY + 2.0f }, Wui::Tr("panel.pcg.script.sub_title", "Luau 自定义规则算子沙盒").c_str(), theme.Accent, theme.FontSizeBody);
		curY += 24.0f;

		const Wui::WuiRect infoCard { startX, curY, contentW, 64.0f };
		Wui::PanelBackground(ctx, infoCard, Wui::WuiColor { 0.12f, 0.15f, 0.19f, 0.90f }, 4.0f);
		Wui::HighlightOutline(ctx, infoCard, Wui::WuiColor { 0.35f, 0.50f, 0.70f, 0.60f }, 4.0f, 1.0f);

		Wui::Label(ctx, { startX + 12.0f, curY + 10.0f }, Wui::Tr("panel.pcg.script.desc1", "用于高度定制化的生成需求（生物群系竞争、流体侵蚀、斐波那契螺旋等）：").c_str(), theme.Text, theme.FontSizeSmall);
		Wui::Label(ctx, { startX + 12.0f, curY + 32.0f }, Wui::Tr("panel.pcg.script.desc2", "通过动态属性集 (PCGAttributeSet) 与 Luau 脚本对点流进行二次运算过滤。").c_str(), theme.TextMuted, theme.FontSizeSmall);
		curY += 74.0f;

		const auto scriptLabel = Wui::Tr("panel.pcg.script.file", "Luau script file (.luau):");
		const auto templateLabel = Wui::Tr("panel.pcg.script.template_target", "Template output");
		const float labelWidth = std::min(180.0f, contentW * 0.4f);
		Wui::Label(ctx, { startX, curY + 4.0f }, scriptLabel, theme.TextMuted, theme.FontSizeSmall);
		Editor::AssetFieldOptions options;
		options.Extensions = ".lua|.luau";
		options.Enabled = !host.IsReadOnlyMode();
		options.Owner = m_GraphAssetPath + "/" + std::to_string(reinterpret_cast<uintptr_t>(host.GetActiveScene().get()))
			+ "/" + std::to_string(static_cast<uint32_t>(m_BoundEntity));
		options.EmptyLabel = Wui::Tr("panel.pcg.opts.no_script", "(No script operator)");
		options.Tooltip = Wui::Tr("panel.pcg.script.pick_title", "Choose a PCG Luau script");
		Editor::AssetReferenceField(ctx, Wui::HashId("pcg.script.path"),
			{ startX + labelWidth, curY, contentW - labelWidth, 24.0f }, scriptLabel, m_ScriptOperatorPath, options, host);
		curY += 28.0f;

		// The output can name a new file. Selecting an operator must never turn it into a write target.
		Wui::Label(ctx, { startX, curY + 4.0f }, templateLabel, theme.TextMuted, theme.FontSizeSmall);
		const Wui::TextFieldA11y a11y { templateLabel, "scripts/pcg/custom_filter.luau" };
		Wui::TextField(ctx, Wui::HashId("pcg.script.template_target"),
			{ startX + labelWidth, curY, contentW - labelWidth, 24.0f }, m_ScriptTemplatePath, theme, nullptr, &a11y);
		curY += 28.0f;

		const float halfW = (contentW - theme.PadSmall) * 0.5f;
		const auto outputTip = Wui::Tr("panel.pcg.script.output_invalid", "Choose a new .luau or .lua file inside project assets.");
		if (Wui::ActionButton(ctx, Wui::HashId("pcg.script.gen_template"), { startX, curY, halfW, 26.0f },
			Wui::Tr("panel.pcg.script.gen_template", "Generate script template"), theme, options.Enabled, outputTip))
		{
			if (CreatePcgScript(m_ScriptTemplatePath, m_ScriptOperatorPath))
			{
				RefreshAssetCaches();
				m_StatusFeedback = Wui::TrFormat("panel.pcg.status.template_generated", "Generated operator script template: {path}", {{"path", m_ScriptOperatorPath}});
			}
			else m_StatusFeedback = outputTip;
		}

		if (Wui::ActionButton(ctx, Wui::HashId("pcg.script.open"), { startX + halfW + theme.PadSmall, curY, halfW, 26.0f },
			Wui::Tr("panel.pcg.script.open", "Open script"), theme, !m_ScriptOperatorPath.empty(),
			Wui::Tr("panel.pcg.script.open_tip", "Open the selected operator in the script editor.")))
			host.OpenScriptEditor(m_ScriptOperatorPath);
		curY += 32.0f;

		Wui::Label(ctx, { startX, curY + 2.0f }, Wui::Tr("panel.pcg.script.attr_title", "PCG 属性集 (PCGAttributeSet):").c_str(), theme.Accent, theme.FontSizeSmall);
		curY += 22.0f;

		const Wui::WuiRect attrCard { startX, curY, contentW, 64.0f };
		Wui::PanelBackground(ctx, attrCard, Wui::WuiColor { 0.08f, 0.10f, 0.14f, 0.90f }, 3.0f);
		Wui::HighlightOutline(ctx, attrCard, Wui::WuiColor { 0.20f, 0.28f, 0.38f, 0.80f }, 3.0f, 1.0f);

		char buf1[128], buf2[128];
		std::snprintf(buf1, sizeof(buf1), "  * 生成点数 = %zu  |  边界半径 = %.1fm", m_CachedPoints.size(), m_BoundsRadius);
		std::snprintf(buf2, sizeof(buf2), "  * 随机种子 = %d  |  密度乘数 = %.2f  |  当前规则图 = %s", m_Seed, m_DensityMultiplier, m_GraphAssetPath.c_str());
		Wui::Label(ctx, { startX + 8.0f, curY + 10.0f }, buf1, theme.Text, theme.FontSizeSmall);
		Wui::Label(ctx, { startX + 8.0f, curY + 34.0f }, buf2, theme.TextMuted, theme.FontSizeSmall);
		curY += 72.0f;
	}

void PCGEditorPanel::RenderTelemetryTab(Wui::WuiContext& ctx, float startX, float& curY, float contentW, const Wui::WuiTheme& theme, PanelHost& host)
	{
		(void)host;
		Wui::Label(ctx, { startX, curY + 2.0f }, Wui::Tr("panel.pcg.telemetry.sub_title", "PCG 统计指标与运行时遥测").c_str(), theme.Accent, theme.FontSizeBody);
		curY += 24.0f;

		char countBuf[128];
		std::snprintf(countBuf, sizeof(countBuf), "%s: %zu", Wui::Tr("panel.pcg.telemetry.pts", "当前生成点数").c_str(), m_CachedPoints.size());
		Wui::Label(ctx, { startX, curY }, countBuf, theme.Text, theme.FontSizeSmall);
		curY += 22.0f;

		const auto& graph = PCGBiomeGenerator::GetActiveRuleGraph();
		char layerBuf[128];
		std::snprintf(layerBuf, sizeof(layerBuf), "%s: %zu", Wui::Tr("panel.pcg.telemetry.layers", "规则图层数量").c_str(), graph.Layers.size());
		Wui::Label(ctx, { startX, curY }, layerBuf, theme.TextMuted, theme.FontSizeSmall);
		curY += 22.0f;
	}
}

namespace World
{
	void PCGEditorPanel::BindDocumentView(EditorViewState& view)
	{
		view.Copy(m_ActiveTab, m_ActiveTabIdx, m_TabScrollY, m_ExpandedLayerIdx,
			m_ScriptTemplatePath, m_RoadWidth, m_RoadCutDepth, m_RoadSlopeTransition, m_ClearFoliageOnRoad);
	}
}
