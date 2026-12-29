#pragma once

#include "WUI/Common/EditorPanel.h"
#include "World/Scene/Entity.h"
#include "World/Scene/Scene.h"

#include <glm/glm.hpp>
#include <string>
#include <vector>

namespace World
{
	class PhysicsPaintSurface;
	class CompoundCommand;

	class PhysicsPainterPanel final : public EditorPanel
	{
	public:
		PhysicsPainterPanel();
		explicit PhysicsPainterPanel(PanelHost& host);
		~PhysicsPainterPanel() override = default;

		const char* Id() const override { return "physicspainter"; }
		const char* Title() const override { return m_PanelTitle.c_str(); }

		void OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host) override;

		static bool IsActive() { return s_Active; }
		static void SetActive(bool active) { s_Active = active; }
		static void ToggleActive() { s_Active = !s_Active; }

		static float GetBrushRadius() { return s_BrushRadius; }
		static void SetBrushRadius(float r) { s_BrushRadius = std::clamp(r, 0.5f, 50.0f); }

		static int GetBrushDensity() { return s_BrushDensity; }
		static void SetBrushDensity(int d) { s_BrushDensity = std::clamp(d, 1, 30); }

		static bool GetRandomYaw() { return s_RandomYaw; }
		static bool GetAlignToNormal() { return s_AlignToNormal; }
		static float GetMaxSlope() { return s_MaxSlope; }

		static void PaintAt(Scene& scene, const glm::vec3& center, const PhysicsPaintSurface& surface,
			uint64_t batch, std::shared_ptr<CompoundCommand>& stroke, PanelHost& host);

	private:
		std::string m_PanelTitle { "物理画笔与散布" };
		static inline bool s_Active { false };
		static inline float s_BrushRadius { 4.0f };
		static inline int s_BrushDensity { 5 };
		static inline bool s_RandomYaw { true };
		static inline bool s_AlignToNormal { true };
		static inline float s_MaxSlope { 45.0f };
		static inline float s_ScaleMin { 0.8f };
		static inline float s_ScaleMax { 1.25f };
		static inline int s_PresetModelIdx { 0 };
		static inline std::string s_CustomModelPath;
		static inline uint64_t s_LastBatch { 0 };
		uint64_t m_ObservedBatch { 0 };
		uint64_t m_SelectedBatch { 0 };
		std::weak_ptr<Scene> m_BatchScene;
		float m_ScrollY { 0.0f };
	};
}
