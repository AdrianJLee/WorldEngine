#pragma once

#include "WUI/Common/ViewportHost.h"
#include "WUI/Panels/ClothAuthoring.h"
#include "World/Scene/Components.h"
#include "World/WUI/WuiAccessibility.h"
#include "World/WUI/WuiWidget.h"
#include "World/WUI/WuiWidgets.h"
#include "World/WUI/Widgets/WuiChrome.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <optional>
#include <utility>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace World
{
	class CompoundCommand;
	struct ViewportColliderGeometry;
	//
	namespace ViewChrome
	{
		inline const Wui::WuiRect kPreviewImageUv { 0.0f, 1.0f, 1.0f, -1.0f };

		inline constexpr float kOrbitRadiansPerPixel = 0.01f;
		inline constexpr float kOrbitPitchLimit = 1.55334f;

		inline void ApplyOrbitDrag(float& yaw, float& pitch, const glm::vec2& delta,
			float pitchLimit = kOrbitPitchLimit)
		{
			yaw -= delta.x * kOrbitRadiansPerPixel;
			pitch = std::clamp(pitch + delta.y * kOrbitRadiansPerPixel, -pitchLimit, pitchLimit);
		}

		inline void OrbitBasis(float yaw, float pitch, glm::vec3* right, glm::vec3* up,
			glm::vec3* forward)
		{
			const glm::vec3 eye { std::cos(pitch) * std::sin(yaw), std::sin(pitch),
				std::cos(pitch) * std::cos(yaw) };
			const glm::vec3 f = -glm::normalize(eye);
			glm::vec3 r = glm::cross(f, glm::vec3 { 0.0f, 1.0f, 0.0f });
			const float length = glm::length(r);
			r = length > 1e-6f ? r / length : glm::vec3 { 1.0f, 0.0f, 0.0f };
			if (forward)
				*forward = f;
			if (right)
				*right = r;
			if (up)
				*up = glm::normalize(glm::cross(r, f));
		}

		inline void BasisYawPitch(const glm::vec3& forward, float* yawDegrees, float* pitchDegrees)
		{
			const float length = glm::length(forward);
			const glm::vec3 f = length > 1e-6f ? forward / length : glm::vec3 { 0.0f, 0.0f, -1.0f };
			if (yawDegrees)
				*yawDegrees = glm::degrees(std::atan2(-f.x, -f.z));
			if (pitchDegrees)
				*pitchDegrees = glm::degrees(std::asin(std::clamp(-f.y, -1.0f, 1.0f)));
		}

		inline void PushLine(Wui::WuiContext& ctx, const glm::vec2& from, const glm::vec2& to,
			const Wui::WuiColor& color, float thickness)
		{
			const glm::vec2 d = to - from;
			const float length = glm::length(d);
			if (length < 1e-3f)
				return;
			const glm::vec2 n { -d.y / length * thickness * 0.5f,
				d.x / length * thickness * 0.5f };
			Wui::WuiDrawCommand command;
			command.Kind = Wui::WuiDrawKind::Quad;
			command.Color = color;
			command.Vertices = { from + n, to + n, to - n, from - n };
			ctx.Commands().push_back(std::move(command));
		}

		inline Wui::WuiRect DrawAxisIndicator(Wui::WuiContext& ctx, const Wui::WuiRect& viewport,
			const glm::vec3& viewRight, const glm::vec3& viewUp, float size = 48.0f)
		{
			return Wui::AxisGizmo(ctx, viewport, viewRight, viewUp, size);
		}

		inline std::string AxisReadout(float yawDegrees, float pitchDegrees, bool twoDimensional)
		{
			char text[128] = {};
			std::snprintf(text, sizeof(text), "yaw=%.2f;pitch=%.2f;mode=%s",
				static_cast<double>(yawDegrees), static_cast<double>(pitchDegrees),
				twoDimensional ? "2d" : "3d");
			return text;
		}

		inline Wui::WuiRect RegisterAxisNode(const Wui::WuiRect& rect, const std::string& id,
			const std::string& label, const std::string& value, const std::string& tooltip)
		{
			Wui::WuiAccessNode node;
			node.Id = Wui::HashId(id.c_str());
			node.Window = Wui::WuiAccessibility::Get().CurrentWindow();
			node.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
			node.Kind = "gizmo";
			node.Label = label;
			node.Value = value;
			node.Tooltip = tooltip;
			node.Rect = rect;
			node.Enabled = true;
			node.Interactive = false;
			node.Visible = true;
			Wui::WuiAccessibility::Get().Register(node);
			return rect;
		}
	}

	class TerrainData;

	class ViewportPanel final : public EditorPanel
	{
	public:
		explicit ViewportPanel(ViewportHost& host, std::string id = "view") : m_Host(host), m_Id(std::move(id)) {}
		const char* Id() const override { return m_Id.c_str(); }
		const char* Title() const override { return "View"; }
		void OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host) override;
		bool OnShortcut(uint32_t keyCode, bool ctrl, bool shift, bool alt) override;

		void ApplyDisplayOptions(SceneRenderer& renderer, SceneRendererOptions& options, bool gameView) const;
		void SetNavMeshVisible(bool visible);
		bool IsNavMeshVisible();

		void SetOctreeBoundsVisible(bool visible);
		bool IsOctreeBoundsVisible();
		void SetLODHudVisible(bool visible);
		bool IsLODHudVisible();

		void SetMeshletClustersVisible(bool visible);
		bool IsMeshletClustersVisible();

		void SetWorldPartitionVisible(bool visible);
		bool IsWorldPartitionVisible();

		void SetAllAudioGizmosVisible(bool visible);
		bool IsAllAudioGizmosVisible();

	private:
		ViewportHost& m_Host;
		std::string m_Id;
		std::optional<bool> m_AllLights, m_AllColliders, m_ColliderOutlines, m_LodColors, m_Cascades;
		std::optional<bool> m_NavFill, m_NavObstacles, m_NavAreaCosts, m_NavLinks, m_NavPaths;
		int m_LightingDebug = -1;
		bool m_ShowWorldPartition = true;
		bool m_ShowAllAudioGizmos = false;
		bool m_ShowNavMesh = true;
		bool m_ShowOctreeBounds = false;
		bool m_ShowLODHud = true;
		bool m_ShowMeshletClusters = false;
		bool m_AudioGizmoActive = false;
		float m_AudioGizmoBeforeMin = 1.0f;
		float m_AudioGizmoBeforeMax = 25.0f;
		ClothAuthoring::Stroke m_ClothStroke;
		std::shared_ptr<Wui::WuiBox> m_Root;
		std::shared_ptr<Wui::WuiImage> m_SceneImage;
		std::shared_ptr<Wui::WuiBox> m_ToolPill;
		std::vector<std::shared_ptr<Wui::WuiImageButton>> m_Tools;
		bool m_GizmoActive = false;
		TransformComponent m_GizmoBefore;
		Entity m_GizmoOwner;
		bool m_GizmoAwaitRelease = false;
		std::shared_ptr<ViewportColliderGeometry> m_ColliderBefore;
		std::string m_ActiveViewSubmenu;

		bool m_TerrainStrokeActive = false;
		const Scene* m_StrokeScene = nullptr;
		bool m_FoliageArmed = false, m_FoliageChanged = false, m_PhysicsBrushArmed = false;
		const void* m_FoliageOwner = nullptr;
		glm::vec3 m_LastFoliageHit {};
		float m_FoliagePaintCooldown = 0.0f;
		uint64_t m_LastPhysicsPaintFrame = 0;
		uint64_t m_PhysicsBatch = 0;
		std::shared_ptr<CompoundCommand> m_PhysicsStroke;
		std::shared_ptr<TerrainData> m_StrokeTerrain;
		std::vector<float> m_BeforeHeights;
		std::vector<uint32_t> m_BeforeSplatmap;
		std::vector<uint8_t> m_BeforeHoles;
		uint8_t m_StrokeTab { 0 };

		enum class PoseRigTargetMode : uint8_t
		{
			FabrikTarget = 0,
			AimTarget = 1,
			BoneNode = 2
		};

		bool m_PoseRigMode = false;
		PoseRigTargetMode m_PoseRigTarget = PoseRigTargetMode::BoneNode;
		int32_t m_PoseRigSelectedBone = -1;
		uint32_t m_PoseRigEntityId = 0xFFFFFFFFu;
		const void* m_PoseRigScenePtr = nullptr;
		std::unordered_map<uint32_t, std::unordered_map<int32_t, glm::quat>> m_PoseBoneOffsets;
		struct PoseBaseTRS
		{
			std::vector<glm::vec3> Translations;
			std::vector<glm::quat> Rotations;
			std::vector<glm::vec3> Scales;
		};

		std::unordered_map<uint32_t, uint64_t> m_PoseWrittenMatrixHash;
		std::unordered_map<uint32_t, PoseBaseTRS> m_PoseBaseCache;
		std::unordered_set<uint32_t> m_PoseOverrideEntities;
	};
}
