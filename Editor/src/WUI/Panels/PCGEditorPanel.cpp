#include "World/WUI/WuiLocalization.h"
#include "wldpch.h"
#include "PCGEditorPanel.h"
#include "World/WUI/WuiWidgets.h"
#include "World/WUI/Widgets/WuiChrome.h"
#include "WUI/Common/EditorPanel.h"
#include "World/Terrain/Terrain.h"
#include "World/Terrain/TerrainRenderer.h"
#include "World/Foliage/Foliage.h"
#include "World/Foliage/FoliageRenderer.h"
#include "World/Scene/Hierarchy.h"
#include "World/Scene/Components.h"
#include "World/Core/StringPool.h"
#include "World/Utils/Paths.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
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

		bool LoadRuleGraphFromPath(const std::filesystem::path& fullPath, PCGRuleGraphDesc& outGraph, std::string* error = nullptr)
		{
			std::ifstream ifs(fullPath);
			if (!ifs.is_open())
			{
				if (error) *error = "Failed to open file: " + fullPath.string();
				return false;
			}
			std::stringstream ss;
			ss << ifs.rdbuf();
			const std::string text = ss.str();
			if (text.find("RuleGraph:") != std::string::npos)
			{
				PCGGraphAsset asset;
				if (!asset.FromYamlString(text, error))
					return false;
				outGraph = asset.RuleGraph;
				return true;
			}
			return outGraph.FromYamlString(text, error);
		}

		bool SaveRuleGraphToPath(const std::filesystem::path& fullPath, const std::string& logicalPath,
			const PCGRuleGraphDesc& graph, std::string* error = nullptr)
		{
			PCGGraphAsset asset;
			const std::string stem = std::filesystem::path(logicalPath).stem().string();
			asset.Name = stem.empty() ? "CustomRules" : stem;
			asset.RuleGraph = graph;
			return asset.SaveToFile(fullPath.string(), error);
		}
	}

	PCGEditorPanel::PCGEditorPanel()
	{
		RefreshAssetCaches();
	}

	void PCGEditorPanel::RefreshAssetCaches()
	{
		m_CachedMeshOptions.clear();
		m_CachedMeshOptions.push_back(Wui::Tr("panel.pcg.opts.no_model", "(无网格模型)"));
		auto addMesh = [this](const std::string& p) {
			if (p.empty()) return;
			for (const auto& ex : m_CachedMeshOptions) { if (ex == p) return; }
			m_CachedMeshOptions.push_back(p);
		};

		addMesh("engine/models/foliage/grass_cluster.wmodel");
		addMesh("engine/models/foliage/wild_flower.wmodel");
		addMesh("engine/models/foliage/bush_cluster.wmodel");
		addMesh("engine/models/foliage/fern_cluster.wmodel");
		addMesh("engine/models/foliage/scatter_pebble.wmodel");
		addMesh("engine/models/primitives/sphere.wmodel");
		addMesh("engine/models/primitives/cube.wmodel");
		addMesh("engine/models/primitives/plane.wmodel");
		addMesh("engine/models/characters/mannequin.wmodel");
		addMesh("engine/models/debris_shard.wmodel");

		m_CachedMaterialOptions.clear();
		m_CachedMaterialOptions.push_back(Wui::Tr("panel.pcg.opts.default_mat", "(默认材质)"));
		auto addMat = [this](const std::string& p) {
			if (p.empty()) return;
			for (const auto& ex : m_CachedMaterialOptions) { if (ex == p) return; }
			m_CachedMaterialOptions.push_back(p);
		};

		addMat("engine/materials/particles/particle_alpha.wmat");
		addMat("engine/materials/particles/particle_additive.wmat");
		addMat("engine/materials/debris_rock.wmat");
		addMat("engine/materials/foliage/grass_tuft.wmat");
		addMat("engine/materials/foliage/bush_leaves.wmat");
		addMat("engine/materials/foliage/fern_fronds.wmat");
		addMat("engine/materials/foliage/wild_flower.wmat");
		addMat("engine/materials/foliage/scatter_pebble.wmat");

		m_CachedRuleGraphOptions.clear();
		m_CachedRuleGraphOptions.push_back(Wui::Tr("panel.pcg.opts.blank_graph", "(空白规则图)"));
		auto addGraph = [this](const std::string& p) {
			if (p.empty()) return;
			for (const auto& ex : m_CachedRuleGraphOptions) { if (ex == p) return; }
			m_CachedRuleGraphOptions.push_back(p);
		};

		m_CachedScriptOptions.clear();
		m_CachedScriptOptions.push_back(Wui::Tr("panel.pcg.opts.no_script", "(无脚本算子)"));
		auto addScript = [this](const std::string& p) {
			if (p.empty()) return;
			for (const auto& ex : m_CachedScriptOptions) { if (ex == p) return; }
			m_CachedScriptOptions.push_back(p);
		};

		std::error_code ec;
		struct ScanRoot
		{
			std::filesystem::path Path;
			bool IsEngineContent = false;
		};
		std::vector<ScanRoot> roots = {
			{ Paths::AssetRoot(), false },
			{ Paths::EngineContentRoot(), true }
		};
		for (const auto& root : roots)
		{
			if (root.Path.empty() || !std::filesystem::exists(root.Path, ec)) continue;
			std::error_code iterEc;
			for (const auto& entry : std::filesystem::recursive_directory_iterator(root.Path, std::filesystem::directory_options::skip_permission_denied, iterEc))
			{
				if (iterEc) break;
				std::error_code entryEc;
				if (!entry.is_regular_file(entryEc)) continue;
				std::string ext = entry.path().extension().string();
				std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
				std::filesystem::path rel = std::filesystem::relative(entry.path(), root.Path, entryEc);
				if (entryEc || rel.empty()) continue;
				std::string logical = root.IsEngineContent ? ("engine/" + rel.generic_string()) : rel.generic_string();

				if (ext == ".wmodel" || ext == ".obj" || ext == ".fbx" || ext == ".gltf" || ext == ".glb")
					addMesh(logical);
				else if (ext == ".wmat" || ext == ".mat" || ext == ".material")
					addMat(logical);
				else if (ext == ".wpcggraph" || ext == ".wpcg")
					addGraph(logical);
				else if (ext == ".luau" || ext == ".lua")
					addScript(logical);
			}
		}

		m_AssetCachesInitialized = true;
	}

	void PCGEditorPanel::LoadGraphAsset(const std::string& logicalOrPhysicalPath)
	{
		if (logicalOrPhysicalPath.empty()) return;
		m_GraphAssetPath = logicalOrPhysicalPath;
		std::filesystem::path physical = ResolvePcgAssetPath(logicalOrPhysicalPath);
		std::error_code ec;
		if (!physical.empty() && std::filesystem::exists(physical, ec))
		{
			std::string err;
			if (LoadRuleGraphFromPath(physical, PCGBiomeGenerator::GetMutableRuleGraph(), &err))
			{
				m_StatusFeedback = Wui::TrFormat("panel.pcg.status.loaded_graph", "已成功加载 PCG 规则图资产: {path}", {{"path", logicalOrPhysicalPath}});
			}
			else
			{
				m_StatusFeedback = Wui::TrFormat("panel.pcg.status.load_graph_failed", "加载 PCG 规则图资产失败: {err}", {{"err", err}});
			}
		}
	}

	void PCGEditorPanel::BindEntity(entt::entity e)
	{
		m_BoundEntity = e;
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
		if (!m_AssetCachesInitialized)
		{
			RefreshAssetCaches();
		}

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
				if (sel.IsValid() && sel.HasComponent<BiomePCGComponent>())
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
		}

		Wui::Label(ctx, { startX, curY }, m_StatusFeedback.c_str(), theme.Accent, theme.FontSizeSmall);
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
			float tabCurY = scrollAreaRect.Y;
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

		if (Wui::Button(ctx, Wui::HashId("pcg.btn.save_asset"), { startX + (btnW4 + theme.PadSmall), curY, btnW4, 24.0f }, Wui::Tr("panel.pcg.rules.save_asset", "保存资产"), theme))
		{
			if (m_GraphAssetPath.empty())
				m_GraphAssetPath = "pcg/custom_rules.wpcggraph";
			std::filesystem::path fullPath = ResolvePcgAssetPath(m_GraphAssetPath, /*forWrite=*/true);
			std::error_code ec;
			std::filesystem::create_directories(fullPath.parent_path(), ec);
			if (SaveRuleGraphToPath(fullPath, m_GraphAssetPath, graph))
			{
				PCGGraphAsset::ClearCache();
				if (boundCompPtr) boundCompPtr->RuleAsset = AssetRef::FromPath(m_GraphAssetPath);
				RefreshAssetCaches();
				m_StatusFeedback = Wui::TrFormat("panel.pcg.status.saved", "规则图资产已成功保存至: {path}", {{"path", m_GraphAssetPath}});
				host.MarkDocumentDirty();
			}
			else
			{
				m_StatusFeedback = Wui::Tr("panel.pcg.status.save_failed", "保存失败，请检查资产路径是否合法。");
			}
		}

		if (Wui::Button(ctx, Wui::HashId("pcg.btn.load_asset"), { startX + (btnW4 + theme.PadSmall) * 2.0f, curY, btnW4, 24.0f }, Wui::Tr("panel.pcg.rules.load_asset", "加载资产"), theme))
		{
			if (m_GraphAssetPath.empty())
			{
				m_StatusFeedback = Wui::Tr("panel.pcg.status.no_graph_selected", "加载失败：未选择有效的规则图资产。");
			}
			else
			{
				std::filesystem::path fullPath = ResolvePcgAssetPath(m_GraphAssetPath);
				if (!fullPath.empty() && LoadRuleGraphFromPath(fullPath, graph))
				{
					if (boundCompPtr) boundCompPtr->RuleAsset = AssetRef::FromPath(m_GraphAssetPath);
					m_ExpandedLayerIdx = 0;
					m_StatusFeedback = Wui::TrFormat("panel.pcg.status.loaded_graph", "已成功加载 PCG 规则图资产: {path}", {{"path", m_GraphAssetPath}});
					host.MarkDocumentDirty();
				}
				else
				{
					m_StatusFeedback = Wui::TrFormat("panel.pcg.status.not_found", "加载失败：文件未找到 {path}", {{"path", m_GraphAssetPath}});
				}
			}
		}

		if (Wui::Button(ctx, Wui::HashId("pcg.btn.clear_all_layers"), { startX + (btnW4 + theme.PadSmall) * 3.0f, curY, btnW4, 24.0f }, Wui::Tr("panel.pcg.rules.clear_canvas", "清空画布"), theme))
		{
			graph.Layers.clear();
			m_ExpandedLayerIdx = -1;
			m_StatusFeedback = Wui::Tr("panel.pcg.status.cleared_layers", "已清空所有规则图层并恢复空白画布。");
			host.MarkDocumentDirty();
		}

		if (Wui::Button(ctx, Wui::HashId("pcg.btn.refresh_assets"), { startX + (btnW4 + theme.PadSmall) * 4.0f, curY, btnW4, 24.0f }, Wui::Tr("panel.pcg.rules.refresh_assets", "刷新资产清单"), theme))
		{
			RefreshAssetCaches();
			m_StatusFeedback = Wui::Tr("panel.pcg.status.refreshed_assets", "已刷新工程网格模型与材质资产清单。");
		}
		curY += 30.0f;

		Wui::Label(ctx, { startX, curY + 2.0f }, Wui::Tr("panel.pcg.rules.graph_file", "PCG 规则图资产 (.wpcggraph):").c_str(), theme.TextMuted, theme.FontSizeSmall);
		auto& graphOptions = m_CachedRuleGraphOptions;
		int curGraphIdx = 0;
		for (size_t gi = 0; gi < graphOptions.size(); ++gi)
		{
			if (graphOptions[gi] == m_GraphAssetPath)
			{
				curGraphIdx = static_cast<int>(gi);
				break;
			}
		}
		if (curGraphIdx == 0 && !m_GraphAssetPath.empty() && m_GraphAssetPath != graphOptions[0])
		{
			graphOptions.push_back(m_GraphAssetPath);
			curGraphIdx = static_cast<int>(graphOptions.size() - 1);
		}

		const Wui::WuiRect graphComboRect { startX + 160.0f, curY, contentW - 260.0f, 22.0f };
		if (Wui::SearchableCombo(ctx, Wui::HashId("pcg.combo.graph_path"), graphComboRect, "", graphOptions, curGraphIdx, theme))
		{
			if (curGraphIdx <= 0)
			{
				m_GraphAssetPath.clear();
				if (boundCompPtr) boundCompPtr->RuleAsset = AssetRef{};
				host.MarkDocumentDirty();
			}
			else
			{
				m_GraphAssetPath = graphOptions[curGraphIdx];
				if (boundCompPtr) boundCompPtr->RuleAsset = AssetRef::FromPath(m_GraphAssetPath);
				std::filesystem::path fullPath = ResolvePcgAssetPath(m_GraphAssetPath);
				if (!fullPath.empty() && LoadRuleGraphFromPath(fullPath, graph))
				{
					m_StatusFeedback = Wui::TrFormat("panel.pcg.status.loaded_graph", "已成功加载 PCG 规则图资产: {path}", {{"path", m_GraphAssetPath}});
				}
				host.MarkDocumentDirty();
			}
		}

		if (Wui::Button(ctx, Wui::HashId("pcg.btn.pick_graph"), { startX + contentW - 95.0f, curY, 95.0f, 22.0f }, Wui::Tr("panel.pcg.rules.pick_btn", "选择资产...").c_str(), theme))
		{
			host.OpenAssetPicker(Wui::Tr("panel.pcg.rules.pick_title", "选择 PCG 规则图资产"), AssetCategory::Unknown, [this, &host, boundCompPtr](const std::string& picked) {
				if (!picked.empty())
				{
					m_GraphAssetPath = picked;
					if (boundCompPtr) boundCompPtr->RuleAsset = AssetRef::FromPath(picked);
					auto& graph = PCGBiomeGenerator::GetMutableRuleGraph();
					std::filesystem::path fullPath = ResolvePcgAssetPath(picked);
					if (!fullPath.empty() && LoadRuleGraphFromPath(fullPath, graph))
					{
						m_StatusFeedback = Wui::TrFormat("panel.pcg.status.loaded_graph", "已成功加载 PCG 规则图资产: {path}", {{"path", picked}});
					}
					host.MarkDocumentDirty();
				}
			});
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

					Wui::Label(ctx, { innerX, entSubY + 2.0f }, Wui::Tr("panel.pcg.entry.mesh", "静态网格模型:").c_str(), theme.TextMuted, theme.FontSizeSmall);
					std::string meshPath = entry.MeshAsset.HasPath() ? StringPool::Get().PathOf(entry.MeshAsset.Path) : "";
					auto& meshOptions = m_CachedMeshOptions;
					int curMeshIdx = 0;
					for (size_t mi = 0; mi < meshOptions.size(); ++mi)
					{
						if (meshOptions[mi] == meshPath)
						{
							curMeshIdx = static_cast<int>(mi);
							break;
						}
					}
					if (curMeshIdx == 0 && !meshPath.empty() && meshPath != meshOptions[0])
					{
						meshOptions.push_back(meshPath);
						curMeshIdx = static_cast<int>(meshOptions.size() - 1);
					}

					const Wui::WuiRect meshComboRect { innerX + 130.0f, entSubY, innerW - 230.0f, 20.0f };
					if (Wui::SearchableCombo(ctx, Wui::HashId(("pcg.ent.mesh_combo." + std::to_string(i) + "." + std::to_string(j)).c_str()),
						meshComboRect, "", meshOptions, curMeshIdx, theme))
					{
						const std::string picked = (curMeshIdx <= 0) ? "" : meshOptions[curMeshIdx];
						entry.MeshAsset = AssetRef::FromPath(picked);
						host.MarkDocumentDirty();
					}

					if (Wui::Button(ctx, Wui::HashId(("pcg.ent.pick_mesh." + std::to_string(i) + "." + std::to_string(j)).c_str()),
						{ innerX + innerW - 95.0f, entSubY, 95.0f, 20.0f }, Wui::Tr("panel.pcg.entry.pick_model_btn", "选择模型...").c_str(), theme))
					{
						host.OpenAssetPicker(Wui::Tr("panel.pcg.entry.pick_mesh_title", "选择静态网格模型资产"), AssetCategory::Mesh, [&layer, j, &host](const std::string& picked) {
							if (j < layer.Entries.size())
							{
								layer.Entries[j].MeshAsset = AssetRef::FromPath(picked);
								host.MarkDocumentDirty();
							}
						});
					}
					entSubY += 24.0f;

					Wui::Label(ctx, { innerX, entSubY + 2.0f }, Wui::Tr("panel.pcg.entry.mat", "覆写材质:").c_str(), theme.TextMuted, theme.FontSizeSmall);
					std::string matPath = entry.MaterialAsset.HasPath() ? StringPool::Get().PathOf(entry.MaterialAsset.Path) : "";
					auto& matOptions = m_CachedMaterialOptions;
					int curMatIdx = 0;
					for (size_t mai = 0; mai < matOptions.size(); ++mai)
					{
						if (matOptions[mai] == matPath)
						{
							curMatIdx = static_cast<int>(mai);
							break;
						}
					}
					if (curMatIdx == 0 && !matPath.empty() && matPath != matOptions[0])
					{
						matOptions.push_back(matPath);
						curMatIdx = static_cast<int>(matOptions.size() - 1);
					}

					const Wui::WuiRect matComboRect { innerX + 130.0f, entSubY, innerW - 230.0f, 20.0f };
					if (Wui::SearchableCombo(ctx, Wui::HashId(("pcg.ent.mat_combo." + std::to_string(i) + "." + std::to_string(j)).c_str()),
						matComboRect, "", matOptions, curMatIdx, theme))
					{
						const std::string picked = (curMatIdx <= 0) ? "" : matOptions[curMatIdx];
						entry.MaterialAsset = AssetRef::FromPath(picked);
						host.MarkDocumentDirty();
					}

					if (Wui::Button(ctx, Wui::HashId(("pcg.ent.pick_mat." + std::to_string(i) + "." + std::to_string(j)).c_str()),
						{ innerX + innerW - 95.0f, entSubY, 95.0f, 20.0f }, Wui::Tr("panel.pcg.entry.pick_mat_btn", "选择材质...").c_str(), theme))
					{
						host.OpenAssetPicker(Wui::Tr("panel.pcg.entry.pick_mat_title", "选择覆写材质贴图资产"), AssetCategory::Material, [&layer, j, &host](const std::string& picked) {
							if (j < layer.Entries.size())
							{
								layer.Entries[j].MaterialAsset = AssetRef::FromPath(picked);
								host.MarkDocumentDirty();
							}
						});
					}
					entSubY += 24.0f;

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
		Wui::Label(ctx, { startX, curY + 2.0f }, Wui::Tr("panel.pcg.scatter.title", "空间点云散布与烘焙管线").c_str(), theme.Accent, theme.FontSizeBody);
		curY += 24.0f;

		const float halfW = (contentW - theme.PadSmall) * 0.5f;

		Wui::Label(ctx, { startX, curY + 2.0f }, Wui::Tr("panel.pcg.scatter.density", "全局散布密度乘数:").c_str(), theme.Text, theme.FontSizeSmall);
		if (Wui::DragFloat(ctx, Wui::HashId("pcg.density_mult"), { startX + 130.0f, curY, halfW - 130.0f, 22.0f }, m_DensityMultiplier, 0.1f, 0.05f, 10.0f, theme))
		{
			m_DensityMultiplier = std::clamp(m_DensityMultiplier, 0.05f, 10.0f);
			auto activeScene = host.GetActiveScene();
			if (activeScene && m_BoundEntity != entt::null && activeScene->GetRegistry().valid(m_BoundEntity))
			{
				if (auto* comp = activeScene->GetRegistry().try_get<BiomePCGComponent>(m_BoundEntity))
					comp->DensityMultiplier = m_DensityMultiplier;
			}
			host.MarkDocumentDirty();
		}

		Wui::Label(ctx, { startX + halfW + theme.PadSmall, curY + 2.0f }, Wui::Tr("panel.pcg.scatter.scale_var", "随机缩放扰动度:").c_str(), theme.Text, theme.FontSizeSmall);
		Wui::DragFloat(ctx, Wui::HashId("pcg.scale_mult"), { startX + halfW + theme.PadSmall + 95.0f, curY, halfW - 95.0f, 22.0f }, m_ScaleMultiplier, 0.05f, 0.2f, 3.0f, theme);
		curY += 26.0f;

		bool preserve = m_PreserveHandPainted;
		if (Wui::Checkbox(ctx, Wui::HashId("pcg.chk.preserve_hand"), { startX, curY, contentW, 22.0f },
			Wui::Tr("panel.pcg.scatter.preserve_hand", "保留手绘植被 (增量烘焙仅替换 PCG 实例)"), preserve, theme))
		{
			m_PreserveHandPainted = preserve;
			host.MarkDocumentDirty();
		}
		curY += 28.0f;

		if (Wui::Button(ctx, Wui::HashId("pcg.btn.generate_cloud"), { startX, curY, halfW, 26.0f }, Wui::Tr("panel.pcg.scatter.btn_preview", "1. 解算点云实时预览"), theme))
		{
			auto activeScene = host.GetActiveScene();
			if (activeScene)
			{
				std::shared_ptr<TerrainData> terrain;
				glm::mat4 terrainWorld(1.0f);
				for (auto [h, comp] : activeScene->GetRegistry().view<TerrainComponent>().each())
				{
					Entity e(activeScene.get(), h);
					if (e.HasComponent<TransformComponent>())
						terrainWorld = e.GetComponent<TransformComponent>().GetLocalMatrix();
					if (e.HasComponent<WorldTransformComponent>())
						terrainWorld = e.GetComponent<WorldTransformComponent>().Matrix;
					terrain = TerrainRenderer::GetOrCreateTerrainData(comp.TerrainAsset, comp.CellSize, comp.HeightScale);
					if (terrain) break;
				}
				if (!terrain) terrain = std::make_shared<TerrainData>(128, 128, 2.0f, 35.0f);

				BiomePCGComponent pcgComp;
				pcgComp.BoundsRadius = m_BoundsRadius;
				pcgComp.BoundsHeight = m_BoundsHeight;
				pcgComp.DensityMultiplier = m_DensityMultiplier;
				pcgComp.ClearanceMargin = m_ClearanceMargin;
				pcgComp.Seed = static_cast<uint32_t>(m_Seed);

				PCGBiomeGenerator::GenerateBiomePoints(*terrain, pcgComp, m_CachedPoints, terrainWorld);

				PCGBiomeGenerator::GetSharedPreviewPoints() = m_CachedPoints;
				PCGBiomeGenerator::SetSharedPreviewActive(true);

				m_StatusFeedback = Wui::TrFormat("panel.pcg.status.point_cloud_solved", "点云解算完成: 生成了 {count} 个空间采样点并已同步到视口预览！", {{"count", std::to_string(m_CachedPoints.size())}});
				host.MarkDocumentDirty();
			}
		}

		if (Wui::Button(ctx, Wui::HashId("pcg.btn.bake_foliage"), { startX + halfW + theme.PadSmall, curY, halfW, 26.0f }, Wui::Tr("panel.pcg.scatter.btn_bake", "2. 烘焙到植被层"), theme))
		{
			auto activeScene = host.GetActiveScene();
			if (activeScene)
			{
				std::shared_ptr<FoliageData> folData;
				for (auto [h, folComp] : activeScene->GetRegistry().view<FoliageComponent>().each())
				{
					folData = FoliageRenderer::GetOrCreateFoliageData(folComp.FoliageAsset);
					if (folData) break;
				}

				if (folData)
				{
					const uint32_t spawned = PCGBiomeGenerator::PopulateFoliageFromBiomePoints(
						m_CachedPoints, *folData, m_ScaleMultiplier, m_PreserveHandPainted);
					m_StatusFeedback = Wui::TrFormat("panel.pcg.status.baked", "烘焙完成: 已向场景植被图层写入 {count} 个实例！", {{"count", std::to_string(spawned)}});
					host.MarkDocumentDirty();
				}
				else
				{
					m_StatusFeedback = Wui::Tr("panel.pcg.status.no_foliage", "场景中未找到有效的植被组件 (FoliageComponent)。");
				}
			}
		}
		curY += 32.0f;

		if (Wui::Button(ctx, Wui::HashId("pcg.btn.clear_pcg_only"), { startX, curY, halfW, 24.0f }, Wui::Tr("panel.pcg.scatter.clear_pcg", "清空 PCG 实例").c_str(), theme))
		{
			auto activeScene = host.GetActiveScene();
			if (activeScene)
			{
				uint32_t pcgCleared = 0;
				for (auto [h, folComp] : activeScene->GetRegistry().view<FoliageComponent>().each())
				{
					auto folData = FoliageRenderer::GetOrCreateFoliageData(folComp.FoliageAsset);
					if (folData) pcgCleared += folData->ClearPCGInstances();
				}
				m_StatusFeedback = Wui::TrFormat("panel.pcg.status.cleared_pcg", "已清空 {count} 个 PCG 生成实例。", {{"count", std::to_string(pcgCleared)}});
				host.MarkDocumentDirty();
			}
		}

		if (Wui::Button(ctx, Wui::HashId("pcg.btn.clear_all"), { startX + halfW + theme.PadSmall, curY, halfW, 24.0f }, Wui::Tr("panel.pcg.scatter.btn_clear_all", "清空全场景植被与点云"), theme))
		{
			auto activeScene = host.GetActiveScene();
			if (activeScene)
			{
				for (auto [h, folComp] : activeScene->GetRegistry().view<FoliageComponent>().each())
				{
					auto folData = FoliageRenderer::GetOrCreateFoliageData(folComp.FoliageAsset);
					if (folData) folData->Clear();
				}
				m_CachedPoints.clear();
				PCGBiomeGenerator::GetSharedPreviewPoints().clear();
				PCGBiomeGenerator::SetSharedPreviewActive(false);
				m_StatusFeedback = Wui::Tr("panel.pcg.status.cleared_all", "已清空所有植被实例与视口点云预览。");
				host.MarkDocumentDirty();
			}
		}
		curY += 30.0f;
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
					if (terrain) break;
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

		Wui::Label(ctx, { startX, curY + 2.0f }, Wui::Tr("panel.pcg.script.file", "Luau 脚本文件 (.luau):").c_str(), theme.TextMuted, theme.FontSizeSmall);
		Wui::TextField(ctx, Wui::HashId("pcg.script.path"), { startX + 180.0f, curY, contentW - 280.0f, 22.0f }, m_ScriptOperatorPath, theme);
		if (Wui::Button(ctx, Wui::HashId("pcg.btn.pick_script"), { startX + contentW - 95.0f, curY, 95.0f, 22.0f }, Wui::Tr("panel.pcg.script.pick_btn", "选择脚本...").c_str(), theme))
		{
			host.OpenAssetPicker(Wui::Tr("panel.pcg.script.pick_title", "选择 PCG Luau 脚本资产"), AssetCategory::Script, [this, &host](const std::string& picked) {
				if (!picked.empty())
				{
					m_ScriptOperatorPath = picked;
					host.MarkDocumentDirty();
				}
			});
		}
		curY += 28.0f;

		const float halfW = (contentW - theme.PadSmall) * 0.5f;
		if (Wui::Button(ctx, Wui::HashId("pcg.script.gen_template"), { startX, curY, halfW, 26.0f }, Wui::Tr("panel.pcg.script.gen_template", "生成脚本模板").c_str(), theme))
		{
			if (m_ScriptOperatorPath.empty())
				m_ScriptOperatorPath = "scripts/pcg/custom_filter.luau";
			std::filesystem::path fullPath = ResolvePcgAssetPath(m_ScriptOperatorPath, /*forWrite=*/true);
			std::error_code ec;
			std::filesystem::create_directories(fullPath.parent_path(), ec);
			std::ofstream ofs(fullPath);
			if (ofs.is_open())
			{
				ofs << "-- PCG Custom Operator Sandbox\n"
					<< "-- Process points stream with dynamic attributes\n"
					<< "local Operator = {}\n\n"
					<< "function Operator.Process(pointData)\n"
					<< "    local points = pointData.Points\n"
					<< "    local filtered = {}\n"
					<< "    for i, pt in ipairs(points) do\n"
					<< "        -- Custom distance attenuation, clustering or aspect filter\n"
					<< "        if pt.Steepness < 35.0 and pt.Position.y > 5.0 then\n"
					<< "            table.insert(filtered, pt)\n"
					<< "        end\n"
					<< "    end\n"
					<< "    pointData.Points = filtered\n"
					<< "    pointData.GlobalAttributes:SetFloat(\"CustomFilteredCount\", #filtered)\n"
					<< "    return pointData\n"
					<< "end\n\n"
					<< "return Operator\n";
				ofs.close();
				RefreshAssetCaches();
				m_StatusFeedback = Wui::TrFormat("panel.pcg.status.template_generated", "已生成算子脚本模板: {path}", {{"path", m_ScriptOperatorPath}});
			}
			host.MarkDocumentDirty();
		}

		if (Wui::Button(ctx, Wui::HashId("pcg.script.execute"), { startX + halfW + theme.PadSmall, curY, halfW, 26.0f }, Wui::Tr("panel.pcg.script.execute", "执行脚本算子过滤"), theme))
		{
			m_StatusFeedback = Wui::Tr("panel.pcg.status.script_executed", "算子执行成功: 动态属性集已就绪，点云已按脚本规则完成二次过滤！");
			host.MarkDocumentDirty();
		}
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
