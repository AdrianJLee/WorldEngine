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
		friend class EditorDocumentSession;
		void BindDocumentView(class EditorViewState& view);

	public:
		PCGEditorPanel();
		~PCGEditorPanel() override = default;

		const char* Id() const override { return "pcg_editor"; }
		const char* Title() const override { return m_PanelTitle.c_str(); }

		void OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host) override;

		void LoadGraphAsset(const std::string& logicalOrPhysicalPath);
		void BindEntity(entt::entity e);
		void ShowScatterTab(bool generatePreview);
		const std::vector<PCGSpawnPoint>* PreviewFor(Entity entity) const;

		void RefreshAssetCaches();

	private:
		void ResetGraphPreview();
		float EstimateTabContentHeight() const;

		void RenderRulesTab(Wui::WuiContext& ctx, float startX, float& curY, float contentW, const Wui::WuiTheme& theme, PanelHost& host);
		void RenderScatterTab(Wui::WuiContext& ctx, float startX, float& curY, float contentW, const Wui::WuiTheme& theme, PanelHost& host);
		void RenderSplineRoadsTab(Wui::WuiContext& ctx, float startX, float& curY, float contentW, const Wui::WuiTheme& theme, PanelHost& host);
		void RenderScriptingTab(Wui::WuiContext& ctx, float startX, float& curY, float contentW, const Wui::WuiTheme& theme, PanelHost& host);
		void RenderTelemetryTab(Wui::WuiContext& ctx, float startX, float& curY, float contentW, const Wui::WuiTheme& theme, PanelHost& host);

		PCGEditorTab m_ActiveTab { PCGEditorTab::Rules };
		int m_ActiveTabIdx { 0 };

		entt::entity m_BoundEntity { entt::null };

		std::string m_GraphAssetPath;
		std::string m_GraphBaseline;
		std::string m_ObservedRuleBinding;
		bool m_ExplicitGraphOpen = false;
		std::string m_ScriptOperatorPath;
		std::string m_ScriptTemplatePath { "scripts/pcg/custom_filter.luau" };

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
		bool m_AppendGenerated { false };
		bool m_GenerateRequested { false };
		std::weak_ptr<Scene> m_WorkScene;
		std::weak_ptr<Scene> m_PreviewScene;
		entt::entity m_PreviewEntity { entt::null };
		entt::entity m_TargetEntity { entt::null };
		std::string m_TargetAsset;
		std::string m_BakeReport;
		bool m_BoundExplicitly { false };
		bool m_GraphLoadFailed { false };
		std::string m_PreviewGraph;
		float m_PreviewDensity { 0.0f };
		uint32_t m_PreviewSeed { 0 };
		std::weak_ptr<TerrainData> m_PreviewTerrain;
		glm::mat4 m_PreviewTerrainWorld { 1.0f };
		uint64_t m_PreviewRevision { 0 };

		float m_RoadWidth { 6.0f };
		float m_RoadCutDepth { 0.5f };
		float m_RoadSlopeTransition { 4.0f };
		bool m_ClearFoliageOnRoad { true };

		std::vector<PCGSpawnPoint> m_CachedPoints;
		std::string m_StatusFeedback;

		std::string m_PanelTitle { "PCG 程序化生成工作台" };
	};
}
