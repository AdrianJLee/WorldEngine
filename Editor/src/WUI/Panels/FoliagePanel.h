#pragma once

#include "WUI/Common/EditorPanel.h"
#include "World/Foliage/Foliage.h"
#include "World/Scene/Entity.h"

#include <memory>
#include <string>
#include <vector>

namespace World
{
	class TerrainData;

	enum class FoliageBrushTool : uint8_t
	{
		Paint = 0,
		Erase = 1,
		Interact = 2,
		Settings = 3
	};

	enum class FoliageEraseTarget : uint8_t
	{
		AllSpecies = 0,
		ActiveTypeOnly = 1
	};

	class FoliagePanel final : public EditorPanel
	{
	public:
		FoliagePanel();
		~FoliagePanel() override = default;

		const char* Id() const override { return "foliage_editor"; }
		const char* Title() const override { return m_PanelTitle.c_str(); }

		void OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host) override;
		bool OnShortcut(uint32_t keyCode, bool ctrl, bool shift, bool alt) override;

		FoliageBrushTool GetTool() const { return m_Tool; }
		void SetTool(FoliageBrushTool tool) { m_Tool = tool; m_ToolIdx = static_cast<int>(tool); }
		float GetBrushRadius() const { return m_BrushRadius; }
		void SetBrushRadius(float r) { m_BrushRadius = std::clamp(r, 0.5f, 100.0f); }
		float GetBrushDensity() const { return m_BrushDensity; }
		void SetBrushDensity(float d) { m_BrushDensity = std::clamp(d, 0.1f, 10.0f); }
		float GetInteractRadius() const { return m_InteractRadius; }
		void SetInteractRadius(float r) { m_InteractRadius = std::clamp(r, 0.5f, 50.0f); }
		float GetInteractStrength() const { return m_InteractStrength; }
		void SetInteractStrength(float s) { m_InteractStrength = std::clamp(s, 0.1f, 10.0f); }
		size_t GetActiveTypeIndex() const { return static_cast<size_t>(std::max(0, m_ActiveTypeIdx)); }
		void SetActiveTypeIndex(size_t idx) { m_ActiveTypeIdx = static_cast<int>(idx); }

		std::vector<size_t> GetActivePaintingTypes() const;
		FoliageEraseTarget GetEraseTarget() const { return m_EraseTarget; }
		void SetEraseTarget(FoliageEraseTarget target) { m_EraseTarget = target; }

		FoliageData* GetActiveFoliage() { return m_Foliage.get(); }
		const FoliageData* GetActiveFoliage() const { return m_Foliage.get(); }

		void ResetDefaultPalette();
		bool LoadFoliageAsset(const std::string& path);
		bool SaveFoliageAsset(const std::string& path);
		bool SaveCurrentFoliage();
		const std::string& GetLoadedPath() const { return m_LoadedPath; }

		size_t GetInstanceCountByType(size_t typeIndex) const;
		void RealignToTerrain(const TerrainData* terrain, const glm::mat4& terrainWorld);

	private:
		bool m_ReadOnly = false;
		void RenderPaintTab(Wui::WuiContext& ctx, float startX, float& curY, float contentW, const Wui::WuiTheme& theme, PanelHost& host);
		void RenderEraseTab(Wui::WuiContext& ctx, float startX, float& curY, float contentW, const Wui::WuiTheme& theme, PanelHost& host);
		void RenderInteractTab(Wui::WuiContext& ctx, float startX, float& curY, float contentW, const Wui::WuiTheme& theme, PanelHost& host);
		void RenderSettingsTab(Wui::WuiContext& ctx, float startX, float& curY, float contentW, const Wui::WuiTheme& theme, PanelHost& host);

		FoliageBrushTool m_Tool { FoliageBrushTool::Paint };
		int m_ToolIdx { 0 };
		FoliageEraseTarget m_EraseTarget { FoliageEraseTarget::AllSpecies };

		float m_BrushRadius { 15.0f };
		float m_BrushDensity { 2.0f };
		float m_InteractRadius { 4.5f };
		float m_InteractStrength { 2.5f };
		int m_ActiveTypeIdx { 0 };
		int m_ExpandedTypeIdx { 0 };

		int m_CachedTypeIdx { -1 };
		std::string m_EditName;
		std::string m_EditMeshPath;
		std::string m_EditMatPath;

		float m_PcgMinElev { 0.0f };
		float m_PcgMaxElev { 1000.0f };
		float m_PcgMaxSlope { 35.0f };
		float m_PcgMoisture { 0.3f };
		int32_t m_PcgSeed { 1337 };

		Entity m_BoundEntity;
		std::shared_ptr<FoliageData> m_Foliage;
		std::string m_LoadedPath;
		std::string m_StatusFeedback;
		std::string m_PanelTitle { "3D 植被与生态散布" };
	};
}
