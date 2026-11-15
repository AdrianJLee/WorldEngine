#pragma once

#include "WUI/Common/EditorPanel.h"
#include "World/Environment/PCGBiome.h"
#include "World/Scene/Entity.h"

#include <memory>
#include <string>
#include <vector>

namespace World
{
	enum class PCGEditorTab : uint8_t
	{
		Rules = 0,
		Scatter = 1,
		SplineRoads = 2,
		Scripting = 3,
		Telemetry = 4
	};

	class PCGEditorPanel final : public EditorPanel
	{
	public:
		PCGEditorPanel();
		~PCGEditorPanel() override = default;

		const char* Id() const override { return "pcg_editor"; }
		const char* Title() const override { return "PCG 生态生成器工作台 (PCG Graph Workbench)"; }

		void OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host) override;

		void LoadGraphAsset(const std::string& logicalOrPhysicalPath);
		void BindEntity(entt::entity e);

		void RefreshAssetCaches();

	private:
		float EstimateTabContentHeight() const;

		void RenderRulesTab(Wui::WuiContext& ctx, float startX, float& curY, float contentW, const Wui::WuiTheme& theme, PanelHost& host);
		void RenderScatterTab(Wui::WuiContext& ctx, float startX, float& curY, float contentW, const Wui::WuiTheme& theme, PanelHost& host);
		void RenderSplineRoadsTab(Wui::WuiContext& ctx, float startX, float& curY, float contentW, const Wui::WuiTheme& theme, PanelHost& host);
		void RenderScriptingTab(Wui::WuiContext& ctx, float startX, float& curY, float contentW, const Wui::WuiTheme& theme, PanelHost& host);
		void RenderTelemetryTab(Wui::WuiContext& ctx, float startX, float& curY, float contentW, const Wui::WuiTheme& theme, PanelHost& host);

		PCGEditorTab m_ActiveTab { PCGEditorTab::Rules };
		int m_ActiveTabIdx { 0 };

		entt::entity m_BoundEntity { entt::null };

		std::string m_GraphAssetPath { "assets/pcg/custom_rules.wpcggraph" };
		std::string m_ScriptOperatorPath { "assets/scripts/pcg/custom_filter.luau" };

		float m_BoundsRadius { 50.0f };
		float m_BoundsHeight { 40.0f };
		float m_DensityMultiplier { 1.0f };
		float m_ClearanceMargin { 0.0f };
		int32_t m_Seed { 1337 };
		uint8_t m_AutoDeformTerrain { 0 };
		uint8_t m_LivePreview { 1 };

		float m_TabScrollY { 0.0f };

		int m_ExpandedLayerIdx { 0 };

		float m_ScaleMultiplier { 1.0f };
		bool m_PreserveHandPainted { true };

		float m_RoadWidth { 6.0f };
		float m_RoadCutDepth { 0.5f };
		float m_RoadSlopeTransition { 4.0f };
		bool m_ClearFoliageOnRoad { true };

		std::vector<PCGSpawnPoint> m_CachedPoints;
		std::string m_StatusFeedback;

		std::vector<std::string> m_CachedMeshOptions;
		std::vector<std::string> m_CachedMaterialOptions;
		std::vector<std::string> m_CachedRuleGraphOptions;
		std::vector<std::string> m_CachedScriptOptions;
		bool m_AssetCachesInitialized { false };
	};
}
