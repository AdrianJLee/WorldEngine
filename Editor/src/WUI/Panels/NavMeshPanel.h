#pragma once

#include "WUI/Common/EditorPanel.h"
#include "World/NavMesh/NavMesh.h"
#include "World/Scene/Entity.h"

#include <glm/glm.hpp>
#include <memory>
#include <string>
#include <vector>
#include <chrono>
#include <future>
#include <filesystem>

namespace World
{
	class NavMeshPanel final : public EditorPanel
	{
	public:
		NavMeshPanel();
		explicit NavMeshPanel(PanelHost& host);
		~NavMeshPanel() override = default;

		const char* Id() const override { return "navmesh"; }
		const char* Title() const override { return m_PanelTitle.c_str(); }

		void OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host) override;
		bool OnShortcut(uint32_t keyCode, bool ctrl, bool shift, bool alt) override;

		static bool ShowPolygons;
		static bool FillPolygons;
		static bool ShowPaths;
		static bool ShowObstacles;
		static bool ShowAreaCosts;
		static bool ShowOffMeshLinks;
		static bool ShowLoSRaycast;

		inline static bool AutoDynamicBake = false;

		struct RaycastProbeData
		{
			glm::vec3 Start { 0.0f, 1.0f, 0.0f };
			glm::vec3 End { 10.0f, 1.0f, 10.0f };
			bool HasTested { false };
			bool IsVisible { false };
			glm::vec3 HitPoint { 0.0f };
		};
		static const RaycastProbeData& GetRaycastProbe() { return s_RaycastProbe; }

		struct WanderProbeData
		{
			glm::vec3 Center { 0.0f, 0.5f, 0.0f };
			float Radius { 15.0f };
			bool HasSampled { false };
			glm::vec3 SampledPoint { 0.0f };
		};
		static const WanderProbeData& GetWanderProbe() { return s_WanderProbe; }

		static const std::vector<glm::vec3>& GetTestPath() { return s_TestPath; }

		float GetAgentRadius() const { return m_AgentRadius; }
		void SetAgentRadius(float r) { m_AgentRadius = r; }
		float GetAgentHeight() const { return m_AgentHeight; }
		void SetAgentHeight(float h) { m_AgentHeight = h; }
		float GetMaxSlope() const { return m_MaxSlope; }
		void SetMaxSlope(float s) { m_MaxSlope = s; }
		float GetStepHeight() const { return m_StepHeight; }
		void SetStepHeight(float s) { m_StepHeight = s; }
		float GetVoxelSize() const { return m_VoxelSize; }
		void SetVoxelSize(float v) { m_VoxelSize = v; }

	private:
		void RenderMetricsCard(Wui::WuiContext& ctx, float startX, float& curY, float contentW, const Wui::WuiTheme& theme, NavMesh* navMesh);
		void RenderBakeTab(Wui::WuiContext& ctx, float startX, float curY, float contentW, float cardH, const Wui::WuiTheme& theme, PanelHost& host, NavMesh* navMesh);
		void RenderVisibilityTab(Wui::WuiContext& ctx, float startX, float curY, float contentW, float cardH, const Wui::WuiTheme& theme);
		void RenderProbesTab(Wui::WuiContext& ctx, float startX, float curY, float contentW, float cardH, const Wui::WuiTheme& theme, PanelHost& host, NavMesh* navMesh);

		void ApplyAgentProfile(int profileIdx);
		void BeginBake(PanelHost& host, const Ref<Scene>& scene, bool automatic);
		void FinishBake(PanelHost& host);
		void CancelBake();
		uint64_t InputVersion(const Scene& scene, bool checkAssets) const;
		void Publish(PanelHost& host, const Ref<Scene>& scene, std::shared_ptr<NavMesh> mesh, bool clear);

		int m_ActiveTabIdx { 0 };
		float m_ScrollY { 0.0f };

		int m_AgentProfileIdx { 0 };

		float m_AgentRadius { 0.5f };
		float m_AgentHeight { 2.0f };
		float m_MaxSlope { 45.0f };
		float m_StepHeight { 0.45f };
		float m_VoxelSize { 1.0f };

		glm::vec3 m_StartPos { 0.0f, 0.0f, 0.0f };
		glm::vec3 m_EndPos { 10.0f, 0.0f, 10.0f };
		bool m_LastPathFound { false };
		float m_LastPathDistance { 0.0f };
		std::string m_PathQueryStatus;

		glm::vec3 m_LoSStart { 0.0f, 1.5f, 0.0f };
		glm::vec3 m_LoSEnd { 12.0f, 1.5f, 12.0f };
		std::string m_LoSStatus;

		glm::vec3 m_WanderCenter { 0.0f, 0.5f, 0.0f };
		float m_WanderRadius { 15.0f };
		std::string m_WanderStatus;

		static inline RaycastProbeData s_RaycastProbe;
		static inline WanderProbeData s_WanderProbe;
		static inline std::vector<glm::vec3> s_TestPath;

		struct AsyncBakeTask
		{
			std::future<std::shared_ptr<NavMesh>> Future;
			std::chrono::high_resolution_clock::time_point StartTime;
			bool IsRunning { false };
			bool Automatic { false };
			std::weak_ptr<Scene> Owner;
			std::filesystem::path Project;
			std::string ScenePath;
			uint64_t InputVersion { 0 };
			uint64_t DocumentRevision { 0 };
			uint64_t Generation { 0 };
		};
		AsyncBakeTask m_AsyncBake;
		uint64_t m_BakeGeneration { 0 };
		uint64_t m_SyncedNavSettingsGen { 0 };
		std::weak_ptr<Scene> m_ObservedScene;
		bool m_StatusSuccess { false };
		int m_BakeScopeIdx { 0 };

		std::chrono::steady_clock::time_point m_LastSceneGeometryChange {};
		uint64_t m_LastSceneGeoHash { 0 };
		bool m_PendingAutoBake { false };

		std::string m_StatusFeedback;
		PanelHost* m_ShellHost { nullptr };
		std::string m_PanelTitle { "3D 导航网格与寻路" };
	};
}
