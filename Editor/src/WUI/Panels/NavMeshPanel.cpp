#include "World/WUI/WuiLocalization.h"
#include "WUI/Panels/NavMeshPanel.h"
#include "WUI/Panels/ViewportPanel.h"
#include "Core/EditorPreferences.h"
#include "World/WUI/Widgets/WuiChrome.h"
#include "World/WUI/WuiWidgets.h"
#include "World/Terrain/TerrainRenderer.h"
#include "World/Scene/Components.h"
#include "World/Scene/Scene.h"
#include "World/NavMesh/NavigationSettings.h"
#include "World/Core/Log.h"

#include <cstdio>
#include <cmath>
#include <algorithm>
#include <filesystem>
#include <sstream>

namespace World
{
		static inline uint64_t Fnv1aUpdate(uint64_t h, const void* data, size_t size)
	{
		const uint8_t* p = static_cast<const uint8_t*>(data);
		for (size_t i = 0; i < size; ++i)
		{
			h ^= static_cast<uint64_t>(p[i]);
			h *= 1099511628211ULL;
		}
		return h;
	}

	static uint64_t ComputeSceneGeometryHash(Scene& scene)
	{
		const auto& reg = scene.GetRegistry();
		uint64_t h = 14695981039346656037ULL;

		for (auto entity : reg.view<TransformComponent, WhiteboxComponent>())
		{
			const auto& tr = reg.get<TransformComponent>(entity);
			const auto& wb = reg.get<WhiteboxComponent>(entity);
			h = Fnv1aUpdate(h, &tr.Location, sizeof(tr.Location));
			h = Fnv1aUpdate(h, &tr.Rotation, sizeof(tr.Rotation));
			h = Fnv1aUpdate(h, &tr.Scale, sizeof(tr.Scale));
			h = Fnv1aUpdate(h, &wb.Dimensions, sizeof(wb.Dimensions));
			const int shape = static_cast<int>(wb.Shape);
			h = Fnv1aUpdate(h, &shape, sizeof(shape));
		}

		for (auto entity : reg.view<TransformComponent, BoxCollider3DComponent>())
		{
			if (reg.try_get<NavMeshObstacleComponent>(entity) || reg.try_get<NavMeshAgentComponent>(entity))
				continue;
			const auto& tr = reg.get<TransformComponent>(entity);
			const auto& box = reg.get<BoxCollider3DComponent>(entity);
			h = Fnv1aUpdate(h, &tr.Location, sizeof(tr.Location));
			h = Fnv1aUpdate(h, &tr.Rotation, sizeof(tr.Rotation));
			h = Fnv1aUpdate(h, &tr.Scale, sizeof(tr.Scale));
			h = Fnv1aUpdate(h, &box.HalfExtents, sizeof(box.HalfExtents));
			h = Fnv1aUpdate(h, &box.Offset, sizeof(box.Offset));
		}

		for (auto entity : reg.view<TransformComponent, MeshRendererComponent>())
		{
			if (reg.try_get<NavMeshObstacleComponent>(entity) || reg.try_get<NavMeshAgentComponent>(entity))
				continue;
			const auto& tr = reg.get<TransformComponent>(entity);
			const auto& mr = reg.get<MeshRendererComponent>(entity);
			h = Fnv1aUpdate(h, &tr.Location, sizeof(tr.Location));
			h = Fnv1aUpdate(h, &tr.Rotation, sizeof(tr.Rotation));
			h = Fnv1aUpdate(h, &tr.Scale, sizeof(tr.Scale));
			const int prim = static_cast<int>(mr.Primitive);
			h = Fnv1aUpdate(h, &prim, sizeof(prim));
		}

		for (auto entity : reg.view<TransformComponent, TerrainComponent>())
		{
			const auto& tr = reg.get<TransformComponent>(entity);
			const auto& tc = reg.get<TerrainComponent>(entity);
			h = Fnv1aUpdate(h, &tr.Location, sizeof(tr.Location));
			h = Fnv1aUpdate(h, &tc.CellSize, sizeof(tc.CellSize));
		}

		for (auto entity : reg.view<TransformComponent, NavMeshOffMeshLinkComponent>())
		{
			const auto& tr = reg.get<TransformComponent>(entity);
			const auto& link = reg.get<NavMeshOffMeshLinkComponent>(entity);
			h = Fnv1aUpdate(h, &tr.Location, sizeof(tr.Location));
			h = Fnv1aUpdate(h, &link.TargetLocation, sizeof(link.TargetLocation));
		}

		return h;
	}

	bool NavMeshPanel::ShowPolygons = true;
	bool NavMeshPanel::FillPolygons = true;
	bool NavMeshPanel::ShowPaths = true;
	bool NavMeshPanel::ShowObstacles = true;
	bool NavMeshPanel::ShowAreaCosts = true;
	bool NavMeshPanel::ShowOffMeshLinks = true;
	bool NavMeshPanel::ShowLoSRaycast = true;

	static void InitBakeSettingsFromProject(float& radius, float& height, float& maxSlope,
		float& stepHeight, float& voxelSize, int& profileIdx)
	{
		const auto& nav = NavigationSettings::Get();
		radius = nav.DefaultAgentRadius;
		height = nav.DefaultAgentHeight;
		maxSlope = nav.MaxClimbSlopeDeg;
		stepHeight = nav.StepHeight;
		voxelSize = nav.VoxelSize;
		const bool isHumanoid =
			std::abs(radius - 0.5f) < 1e-4f &&
			std::abs(height - 2.0f) < 1e-4f &&
			std::abs(maxSlope - 45.0f) < 1e-4f &&
			std::abs(stepHeight - 0.45f) < 1e-4f;
		profileIdx = isHumanoid ? 0 : 3;
	}

	NavMeshPanel::NavMeshPanel()
		: m_ShellHost(nullptr)
	{
		ApplyAgentProfile(0);
		InitBakeSettingsFromProject(m_AgentRadius, m_AgentHeight, m_MaxSlope, m_StepHeight, m_VoxelSize, m_AgentProfileIdx);
	}

	NavMeshPanel::NavMeshPanel(PanelHost& host)
		: m_ShellHost(&host)
	{
		ApplyAgentProfile(0);
		InitBakeSettingsFromProject(m_AgentRadius, m_AgentHeight, m_MaxSlope, m_StepHeight, m_VoxelSize, m_AgentProfileIdx);
	}

	bool NavMeshPanel::OnShortcut(uint32_t keyCode, bool ctrl, bool shift, bool alt)
	{
		(void)keyCode; (void)ctrl; (void)shift; (void)alt;
		return false;
	}

	void NavMeshPanel::ApplyAgentProfile(int profileIdx)
	{
		m_AgentProfileIdx = profileIdx;
		switch (profileIdx)
		{
		case 0:
			m_AgentRadius = 0.5f;
			m_AgentHeight = 2.0f;
			m_MaxSlope = 45.0f;
			m_StepHeight = 0.45f;
			break;
		case 1:
			m_AgentRadius = 0.25f;
			m_AgentHeight = 0.8f;
			m_MaxSlope = 50.0f;
			m_StepHeight = 0.25f;
			break;
		case 2:
			m_AgentRadius = 1.5f;
			m_AgentHeight = 3.5f;
			m_MaxSlope = 30.0f;
			m_StepHeight = 0.8f;
			break;
		case 3:
		default:
			break;
		}
	}

	void NavMeshPanel::OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host)
	{
		if (rect.W <= 16.0f || rect.H <= 16.0f)
			return;
		m_PanelTitle = Wui::Tr("panel.navmesh.title", "3D 导航网格与寻路");
		m_ShellHost = &host;
		const Wui::WuiTheme& theme = host.Theme();

		const float pad = theme.Pad > 0.0f ? theme.Pad : 8.0f;
		const float startX = rect.X + pad;
		const float contentW = std::max(100.0f, rect.W - pad * 2.0f);
		float curY = rect.Y + pad;

		Ref<Scene> activeScene = host.GetActiveScene();

		static bool s_AutoBakePrefsLoaded = false;
		if (!s_AutoBakePrefsLoaded)
		{
			AutoDynamicBake = Editor::EditorPreferences::Get().Data().NavMeshAutoDynamicBake;
			s_AutoBakePrefsLoaded = true;
		}
		static uint64_t s_SyncedNavSettingsGen = 0;
		const uint64_t currentNavGen = NavigationSettings::Generation();
		if (s_SyncedNavSettingsGen != currentNavGen)
		{
			s_SyncedNavSettingsGen = currentNavGen;
			InitBakeSettingsFromProject(m_AgentRadius, m_AgentHeight, m_MaxSlope, m_StepHeight, m_VoxelSize, m_AgentProfileIdx);
		}

		if (m_AsyncBake.IsRunning && m_AsyncBake.Future.valid())
		{
			if (m_AsyncBake.Future.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready)
			{
				auto newNav = m_AsyncBake.Future.get();
				m_AsyncBake.IsRunning = false;

				const auto now = std::chrono::high_resolution_clock::now();
				const double elapsed = std::chrono::duration<double>(now - m_AsyncBake.StartTime).count();

				if (activeScene)
				{
					activeScene->SetNavMesh(newNav);
					activeScene->SaveNavMesh();
					host.MarkDocumentDirty();

					char msgBuf[256];
					if (newNav->GetPolygonCount() > 0)
					{
						std::snprintf(msgBuf, sizeof(msgBuf), "%s", Wui::TrFormat("panel.navmesh.status.bake_success", "导航网格烘焙成功 (耗时: {time}s, {polys} 个多边形, {verts} 个顶点)", {
							{"time", std::to_string(elapsed).substr(0, 4)},
							{"polys", std::to_string(newNav->GetPolygonCount())},
							{"verts", std::to_string(newNav->GetVertexCount())}
						}).c_str());
					}
					else
					{
						std::snprintf(msgBuf, sizeof(msgBuf), "%s", Wui::TrFormat("panel.navmesh.status.bake_empty", "烘焙完成 (耗时: {time}s)，生成 0 个多边形：未找到可行走的静态几何体", {{"time", std::to_string(elapsed).substr(0, 4)}}).c_str());
					}
					m_StatusFeedback = msgBuf;
					host.Notify(m_StatusFeedback);
				}
			}
		}

		if (AutoDynamicBake && !host.IsReadOnlyMode() && activeScene)
		{
			const uint64_t currentGeoHash = ComputeSceneGeometryHash(*activeScene);
			if (m_LastSceneGeoHash == 0)
			{
				m_LastSceneGeoHash = currentGeoHash;
			}
			else if (currentGeoHash != m_LastSceneGeoHash)
			{
				m_LastSceneGeoHash = currentGeoHash;
				m_LastSceneGeometryChange = std::chrono::steady_clock::now();
				m_PendingAutoBake = true;
			}

			if (m_PendingAutoBake && !m_AsyncBake.IsRunning)
			{
				const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
					std::chrono::steady_clock::now() - m_LastSceneGeometryChange).count();
				if (elapsedMs >= 500)
				{
					m_PendingAutoBake = false;
					NavMeshBakeSettings settings;
					settings.AgentRadius = m_AgentRadius;
					settings.AgentHeight = m_AgentHeight;
					settings.MaxClimbSlopeDeg = m_MaxSlope;
					settings.StepHeight = m_StepHeight;
					settings.VoxelSize = m_VoxelSize;

					settings.IncludeMeshes = true;
					settings.IncludeTerrain = true;
					settings.IncludeWhitebox = true;
					settings.IncludeColliders = true;

					if (m_BakeScopeIdx == 1)
					{
						settings.UseCustomBounds = true;
						const auto cam = host.GetGizmoCamera();
						const glm::vec3 focusPt = cam.Position + cam.Forward * cam.Distance;
						settings.BoundsMin = focusPt - glm::vec3(64.0f, 32.0f, 64.0f);
						settings.BoundsMax = focusPt + glm::vec3(64.0f, 32.0f, 64.0f);
					}

					m_AsyncBake.Future = NavMesh::BakeSceneAsync(*activeScene, settings);
					m_AsyncBake.StartTime = std::chrono::high_resolution_clock::now();
					m_AsyncBake.IsRunning = true;
					m_StatusFeedback = Wui::Tr("panel.navmesh.status.auto_rebake", "[自动增量] 静态几何体发生变动，正在后台自动重烘焙...");
				}
			}
		}
		std::shared_ptr<NavMesh> navMesh = activeScene ? activeScene->GetNavMesh() : nullptr;
		if (!navMesh && activeScene)
			navMesh = activeScene->GetOrCreateNavMesh();

		RenderMetricsCard(ctx, startX, curY, contentW, theme, navMesh.get());

		const std::vector<std::string> tabs = {
			Wui::Tr("panel.navmesh.tab.bake", "烘焙配置"),
			Wui::Tr("panel.navmesh.tab.visuals", "显示层级"),
			Wui::Tr("panel.navmesh.tab.probes", "空间探测")
		};
		const int prevTab = m_ActiveTabIdx;
		Wui::TabBar(ctx, Wui::HashId("navmesh.tabs"), { startX, curY, contentW, 28.0f }, tabs, m_ActiveTabIdx, theme);
		if (m_ActiveTabIdx != prevTab)
		{
			m_ScrollY = 0.0f;
		}
		curY += 34.0f;

		const float availH = std::max(40.0f, (rect.Y + rect.H) - curY - pad);
		float contentNeededH = 280.0f;
		if (m_ActiveTabIdx == 0)
			contentNeededH = 310.0f + (m_StatusFeedback.empty() ? 0.0f : 24.0f);
		else if (m_ActiveTabIdx == 1)
			contentNeededH = (contentW < 340.0f ? 200.0f : 175.0f);
		else if (m_ActiveTabIdx == 2)
			contentNeededH = 340.0f + (m_PathQueryStatus.empty() ? 0.0f : 20.0f) + (m_LoSStatus.empty() ? 0.0f : 20.0f) + (m_WanderStatus.empty() ? 0.0f : 20.0f);

		const float totalContentH = std::max(contentNeededH, availH);
		const Wui::WuiRect scrollViewport{ startX, curY, contentW, availH };

		Wui::BeginScrollArea(ctx, scrollViewport, totalContentH, m_ScrollY, theme, Wui::HashId("navmesh.scroll"));
		const float tabY = curY - m_ScrollY;
		switch (m_ActiveTabIdx)
		{
		case 0:
			RenderBakeTab(ctx, startX, tabY, contentW, totalContentH, theme, host, navMesh.get());
			break;
		case 1:
			RenderVisibilityTab(ctx, startX, tabY, contentW, totalContentH, theme);
			break;
		case 2:
			RenderProbesTab(ctx, startX, tabY, contentW, totalContentH, theme, host, navMesh.get());
			break;
		default:
			break;
		}
		Wui::EndScrollArea(ctx);

		if (totalContentH > availH + 1.0f)
		{
			const float sbW = 6.0f;
			const Wui::WuiRect sbRect{ startX + contentW - sbW, curY, sbW, availH };
			Wui::ScrollBar(ctx, Wui::HashId("navmesh.scrollbar"), sbRect, totalContentH, availH, m_ScrollY, theme, false);
		}
	}

	void NavMeshPanel::RenderMetricsCard(Wui::WuiContext& ctx, float startX, float& curY, float contentW, const Wui::WuiTheme& theme, NavMesh* navMesh)
	{
		const float cardH = 64.0f;
		const Wui::WuiRect cardRect { startX, curY, contentW, cardH };
		Wui::PanelBackground(ctx, cardRect, theme.CardBg, theme.Radius);
		Wui::HighlightOutline(ctx, cardRect, theme.Border, theme.Radius, 1.0f);

		const bool hasPolys = (navMesh && navMesh->GetPolygonCount() > 0);
		std::string badgeText;
		Wui::WuiColor badgeColor = theme.Success;
		if (m_AsyncBake.IsRunning)
		{
			badgeText = Wui::Tr("panel.navmesh.status.baking", "[正在烘焙...] 工作线程正在体素化场景几何体");
			badgeColor = theme.Warning;
		}
		else if (m_PendingAutoBake)
		{
			badgeText = Wui::Tr("panel.navmesh.status.debouncing", "[防抖等待...] 等待几何体变动稳定");
			badgeColor = theme.Accent;
		}
		else if (hasPolys)
		{
			badgeText = Wui::Tr("panel.navmesh.status.baked", "导航网格已生成 (有效多边形)");
			badgeColor = theme.Success;
		}
		else
		{
			badgeText = Wui::Tr("panel.navmesh.status.empty", "导航网格为空 (未烘焙)");
			badgeColor = theme.TextMuted;
		}
		Wui::Label(ctx, { startX + 8.0f, curY + 6.0f }, badgeText.c_str(), badgeColor, theme.FontSizeBody);

		size_t vertCount = navMesh ? navMesh->GetVertexCount() : 0;
		size_t polyCount = navMesh ? navMesh->GetPolygonCount() : 0;
		size_t linkCount = navMesh ? navMesh->GetOffMeshLinks().size() : 0;
		size_t modCount = navMesh ? navMesh->GetAreaModifiers().size() : 0;
		float walkableArea = 0.0f;
		size_t blockedCount = 0;
		if (navMesh)
		{
			for (size_t i = 0; i < polyCount; ++i)
			{
				const auto& p = navMesh->GetPolygon(static_cast<uint32_t>(i));
				if (p.Blocked) ++blockedCount;
				else walkableArea += p.Area;
			}
		}

		char statsBuf1[128] = {};
		std::snprintf(statsBuf1, sizeof(statsBuf1), "%s: %zu   %s: %zu   %s: %.1f m2",
			Wui::Tr("panel.navmesh.stat.polys", "多边形").c_str(), polyCount,
			Wui::Tr("panel.navmesh.stat.verts", "顶点").c_str(), vertCount,
			Wui::Tr("panel.navmesh.stat.area", "可行走面积").c_str(), walkableArea);
		Wui::Label(ctx, { startX + 8.0f, curY + 26.0f }, statsBuf1, theme.Text, theme.FontSizeSmall);

		char statsBuf2[128] = {};
		std::snprintf(statsBuf2, sizeof(statsBuf2), "%s: %zu   %s: %zu   %s: %zu",
			Wui::Tr("panel.navmesh.stat.blocked", "动态阻挡").c_str(), blockedCount,
			Wui::Tr("panel.navmesh.stat.links", "跳跃连接").c_str(), linkCount,
			Wui::Tr("panel.navmesh.stat.mods", "区域修饰").c_str(), modCount);
		Wui::Label(ctx, { startX + 8.0f, curY + 44.0f }, statsBuf2, theme.TextMuted, theme.FontSizeSmall);

		curY += cardH + 8.0f;
	}

	void NavMeshPanel::RenderBakeTab(Wui::WuiContext& ctx, float startX, float curY, float contentW, float cardH, const Wui::WuiTheme& theme, PanelHost& host, NavMesh* navMesh)
	{
		const Wui::WuiRect cardRect { startX, curY, contentW, cardH };
		Wui::PanelBackground(ctx, cardRect, theme.CardBg, theme.Radius);
		Wui::HighlightOutline(ctx, cardRect, theme.Border, theme.Radius, 1.0f);

		float innerY = curY + 8.0f;
		Wui::Label(ctx, { startX + 8.0f, innerY }, Wui::Tr("panel.navmesh.bake.title", "烘焙源与寻路体规格"), theme.Accent, theme.FontSizeSmall);
		innerY += 24.0f;

		const bool prevAutoBake = AutoDynamicBake;
		Wui::Checkbox(ctx, Wui::HashId("navmesh.bake.auto_dynamic"), { startX + 8.0f, innerY, contentW - 16.0f, 22.0f },
			Wui::Tr("panel.navmesh.bake.auto_dynamic", "场景变动自动增量烘焙"), AutoDynamicBake, theme);
		if (AutoDynamicBake != prevAutoBake)
		{
			Editor::EditorPreferences::Get().SetNavMeshAutoDynamicBake(AutoDynamicBake);
		}
		Wui::Tooltip(ctx, { startX + 8.0f, innerY, contentW - 16.0f, 22.0f },
			Wui::Tr("panel.navmesh.bake.auto_dynamic_tip", "场景中静态碰撞体（白模/网格/碰撞体）发生改动时，自动在后台增量重烘焙导航网格"));
		innerY += 26.0f;

		const float labelW = std::min(115.0f, contentW * 0.42f);
		const float fieldW = std::max(60.0f, contentW - labelW - 16.0f);

		Wui::Label(ctx, { startX + 8.0f, innerY + 2.0f }, Wui::Tr("panel.navmesh.bake.profile", "寻路体预设:"), theme.Text, theme.FontSizeSmall);
		static const std::vector<std::string> s_AgentProfiles = {
			Wui::Tr("panel.navmesh.bake.profile_human", "标准人形 (半径 0.5m, 高度 2.0m)"),
			Wui::Tr("panel.navmesh.bake.profile_small", "小型生物 (半径 0.25m, 高度 0.8m)"),
			Wui::Tr("panel.navmesh.bake.profile_boss", "大型Boss/载具 (半径 1.5m, 高度 3.5m)"),
			Wui::Tr("panel.navmesh.bake.profile_custom", "自定义寻路体规格")
		};
		const int beforeProfile = m_AgentProfileIdx;
		if (Wui::Combo(ctx, Wui::HashId("navmesh.bake.profile"), { startX + labelW, innerY, fieldW, 22.0f }, "",
			s_AgentProfiles, m_AgentProfileIdx, theme) && m_AgentProfileIdx != beforeProfile)
		{
			ApplyAgentProfile(m_AgentProfileIdx);
		}
		Wui::Tooltip(ctx, { startX + labelW, innerY, fieldW, 22.0f }, Wui::Tr("panel.navmesh.bake.profile_tip", "切换预设将自动同步调整寻路体半径、高度、最大坡度与台阶高度"));
		innerY += 24.0f;

		Wui::Label(ctx, { startX + 8.0f, innerY + 2.0f }, Wui::Tr("panel.navmesh.bake.scope", "烘焙范围:"), theme.Text, theme.FontSizeSmall);
		static const std::vector<std::string> s_BakeScopes = {
			Wui::Tr("panel.navmesh.bake.scope_full", "全场景静态碰撞几何体"),
			Wui::Tr("panel.navmesh.bake.scope_viewport", "视口焦点区域 (64m 分块)")
		};
		Wui::Combo(ctx, Wui::HashId("navmesh.bake.scope"), { startX + labelW, innerY, fieldW, 22.0f }, "",
			s_BakeScopes, m_BakeScopeIdx, theme);
		Wui::Tooltip(ctx, { startX + labelW, innerY, fieldW, 22.0f }, Wui::Tr("panel.navmesh.bake.scope_tip", "对于大型世界，可仅烘焙视口焦点区域（64m 分块）以避免全图过度开销"));
		innerY += 24.0f;

		Wui::Label(ctx, { startX + 8.0f, innerY + 2.0f }, Wui::Tr("panel.navmesh.bake.agent_radius", "寻路体半径 (m):").c_str(), theme.Text, theme.FontSizeSmall);
		const float prevRadius = m_AgentRadius;
		Wui::DragFloat(ctx, Wui::HashId("navmesh.bake.agent_radius"), { startX + labelW, innerY, fieldW, 22.0f },
			m_AgentRadius, 0.05f, 0.1f, 5.0f, theme);
		if (std::abs(m_AgentRadius - prevRadius) > 1e-4f) m_AgentProfileIdx = 3;
		Wui::Tooltip(ctx, { startX + labelW, innerY, fieldW, 22.0f }, Wui::Tr("panel.navmesh.bake.agent_radius_tip", "寻路胶囊体半径，用于导航边缘障碍充气外扩避障计算"));
		innerY += 24.0f;

		Wui::Label(ctx, { startX + 8.0f, innerY + 2.0f }, Wui::Tr("panel.navmesh.bake.agent_height", "寻路体高度 (m):").c_str(), theme.Text, theme.FontSizeSmall);
		const float prevHeight = m_AgentHeight;
		Wui::DragFloat(ctx, Wui::HashId("navmesh.bake.agent_height"), { startX + labelW, innerY, fieldW, 22.0f },
			m_AgentHeight, 0.1f, 0.5f, 10.0f, theme);
		if (std::abs(m_AgentHeight - prevHeight) > 1e-4f) m_AgentProfileIdx = 3;
		Wui::Tooltip(ctx, { startX + labelW, innerY, fieldW, 22.0f }, Wui::Tr("panel.navmesh.bake.agent_height_tip", "寻路体净空高度要求，低于此高度的通道将被判定为不可通过"));
		innerY += 24.0f;

		Wui::Label(ctx, { startX + 8.0f, innerY + 2.0f }, Wui::Tr("panel.navmesh.bake.max_slope", "最大可行走坡度 (°):").c_str(), theme.Text, theme.FontSizeSmall);
		const float prevSlope = m_MaxSlope;
		Wui::DragFloat(ctx, Wui::HashId("navmesh.bake.max_slope"), { startX + labelW, innerY, fieldW, 22.0f },
			m_MaxSlope, 1.0f, 5.0f, 85.0f, theme);
		if (std::abs(m_MaxSlope - prevSlope) > 1e-4f) m_AgentProfileIdx = 3;
		Wui::Tooltip(ctx, { startX + labelW, innerY, fieldW, 22.0f }, Wui::Tr("panel.navmesh.bake.max_slope_tip", "允许行走的地表最大坡度角（度），超过此坡度视为陡峭不可通行"));
		innerY += 24.0f;

		Wui::Label(ctx, { startX + 8.0f, innerY + 2.0f }, Wui::Tr("panel.navmesh.bake.step_height", "最大攀爬台阶高度 (m):").c_str(), theme.Text, theme.FontSizeSmall);
		const float prevStep = m_StepHeight;
		Wui::DragFloat(ctx, Wui::HashId("navmesh.bake.step_height"), { startX + labelW, innerY, fieldW, 22.0f },
			m_StepHeight, 0.05f, 0.05f, 2.0f, theme);
		if (std::abs(m_StepHeight - prevStep) > 1e-4f) m_AgentProfileIdx = 3;
		Wui::Tooltip(ctx, { startX + labelW, innerY, fieldW, 22.0f }, Wui::Tr("panel.navmesh.bake.step_height_tip", "相邻多边形高度差在此阈值内时视为可通过的连续台阶"));
		innerY += 24.0f;

		Wui::Label(ctx, { startX + 8.0f, innerY + 2.0f }, Wui::Tr("panel.navmesh.bake.voxel_size", "体素采样精度 (m):").c_str(), theme.Text, theme.FontSizeSmall);
		Wui::DragFloat(ctx, Wui::HashId("navmesh.bake.voxel_size"), { startX + labelW, innerY, fieldW, 22.0f },
			m_VoxelSize, 0.1f, 0.2f, 8.0f, theme);
		Wui::Tooltip(ctx, { startX + labelW, innerY, fieldW, 22.0f }, Wui::Tr("panel.navmesh.bake.voxel_size_tip", "三维几何体素化精度，较小体素具备更高精度但增加烘焙时间"));
		innerY += 26.0f;

		const float btnH = 26.0f;
		const float btnW = (contentW - 16.0f - 8.0f) * 0.5f;

		if (m_AsyncBake.IsRunning)
		{
			const auto now = std::chrono::high_resolution_clock::now();
			const double elapsed = std::chrono::duration<double>(now - m_AsyncBake.StartTime).count();
			const std::string bakingBtnText = Wui::TrFormat("panel.navmesh.bake.btn_baking", "正在烘焙... ({time}s)", {{"time", std::to_string(elapsed).substr(0, 4)}});
			Wui::Button(ctx, Wui::HashId("navmesh.btn.baking"), { startX + 8.0f, innerY, btnW, btnH }, bakingBtnText, theme);
			Wui::Tooltip(ctx, { startX + 8.0f, innerY, btnW, btnH }, Wui::Tr("panel.navmesh.status.baking", "[正在烘焙...] 工作线程正在体素化场景几何体"));
		}
		else
		{
			if (Wui::Button(ctx, Wui::HashId("navmesh.btn.bake_scene"), { startX + 8.0f, innerY, btnW, btnH }, Wui::Tr("panel.navmesh.bake.btn_bake", "烘焙场景导航网格"), theme))
			{
				if (host.IsReadOnlyMode())
				{
					m_StatusFeedback = Wui::Tr("panel.navmesh.status.play_locked", "运行模式下导航网格已锁定编辑。");
					host.Notify(m_StatusFeedback);
				}
				else if (Ref<Scene> activeScene = host.GetActiveScene())
				{
					NavMeshBakeSettings settings;
					settings.AgentRadius = m_AgentRadius;
					settings.AgentHeight = m_AgentHeight;
					settings.MaxClimbSlopeDeg = m_MaxSlope;
					settings.StepHeight = m_StepHeight;
					settings.VoxelSize = m_VoxelSize;

					settings.IncludeMeshes = true;
					settings.IncludeTerrain = true;
					settings.IncludeWhitebox = true;
					settings.IncludeColliders = true;

					if (m_BakeScopeIdx == 1)
					{
						settings.UseCustomBounds = true;
						const auto cam = host.GetGizmoCamera();
						const glm::vec3 focusPt = cam.Position + cam.Forward * cam.Distance;
						settings.BoundsMin = focusPt - glm::vec3(64.0f, 32.0f, 64.0f);
						settings.BoundsMax = focusPt + glm::vec3(64.0f, 32.0f, 64.0f);
					}

					m_AsyncBake.Future = NavMesh::BakeSceneAsync(*activeScene, settings);
					m_AsyncBake.StartTime = std::chrono::high_resolution_clock::now();
					m_AsyncBake.IsRunning = true;
					m_StatusFeedback = Wui::Tr("panel.navmesh.status.baking", "[正在烘焙...] 工作线程正在体素化场景几何体");
					host.Notify(m_StatusFeedback);
				}
			}
			Wui::Tooltip(ctx, { startX + 8.0f, innerY, btnW, btnH }, Wui::Tr("panel.navmesh.bake.btn_bake_tip", "在后台工作线程提取场景静态几何体，体素化构建三维凸多边形网格与拓扑邻接关系"));
		}

		if (Wui::Button(ctx, Wui::HashId("navmesh.btn.clear"), { startX + 8.0f + btnW + 8.0f, innerY, btnW, btnH }, Wui::Tr("panel.navmesh.bake.btn_clear", "清空导航网格数据"), theme))
		{
			if (navMesh)
			{
				navMesh->Clear();
				s_TestPath.clear();
				if (Ref<Scene> activeScene = host.GetActiveScene())
					activeScene->SaveNavMesh();
				host.MarkDocumentDirty();
				m_StatusFeedback = Wui::Tr("panel.navmesh.status.cleared", "已清空场景导航网格数据。");
				host.Notify(m_StatusFeedback);
			}
		}
		Wui::Tooltip(ctx, { startX + 8.0f + btnW + 8.0f, innerY, btnW, btnH }, Wui::Tr("panel.navmesh.bake.btn_clear_tip", "清空当前场景中所有的导航网格数据与拓扑多边形"));

		innerY += btnH + 8.0f;
		if (!m_StatusFeedback.empty())
		{
			const bool isSuccess = (navMesh && navMesh->GetPolygonCount() > 0);
			const Wui::WuiColor statusColor = isSuccess ? theme.Success : theme.Warning;
			Wui::Label(ctx, { startX + 8.0f, innerY }, m_StatusFeedback, statusColor, theme.FontSizeSmall);
		}
	}

	void NavMeshPanel::RenderVisibilityTab(Wui::WuiContext& ctx, float startX, float curY, float contentW, float cardH, const Wui::WuiTheme& theme)
	{
		const Wui::WuiRect cardRect { startX, curY, contentW, cardH };
		Wui::PanelBackground(ctx, cardRect, theme.CardBg, theme.Radius);
		Wui::HighlightOutline(ctx, cardRect, theme.Border, theme.Radius, 1.0f);

		float innerY = curY + 8.0f;
		Wui::Label(ctx, { startX + 8.0f, innerY }, Wui::Tr("panel.navmesh.vis.title", "视口 3D 几何调试图层"), theme.Accent, theme.FontSizeSmall);
		innerY += 24.0f;

		const bool narrow = contentW < 340.0f;
		const int cols = narrow ? 2 : 3;
		const float checkW = (contentW - 16.0f - (cols - 1) * 6.0f) / static_cast<float>(cols);

		const float col0X = startX + 8.0f;
		const float col1X = col0X + checkW + 6.0f;
		const float col2X = col1X + checkW + 6.0f;

		Wui::Checkbox(ctx, Wui::HashId("navmesh.vis.polys"), { col0X, innerY, checkW, 22.0f }, Wui::Tr("panel.navmesh.vis.polys", "显示导航多边形 (P)"), ShowPolygons, theme);
		Wui::Tooltip(ctx, { col0X, innerY, checkW, 22.0f }, Wui::Tr("panel.navmesh.vis.polys_tip", "在 3D 视口中绘制凸多边形线框轮廓"));

		Wui::Checkbox(ctx, Wui::HashId("navmesh.vis.fill"), { col1X, innerY, checkW, 22.0f }, Wui::Tr("panel.navmesh.vis.fill", "半透明面填充"), FillPolygons, theme);
		Wui::Tooltip(ctx, { col1X, innerY, checkW, 22.0f }, Wui::Tr("panel.navmesh.vis.fill_tip", "半透明渲染可行走表面多边形，带距离衰减渐变"));

		if (!narrow)
		{
			Wui::Checkbox(ctx, Wui::HashId("navmesh.vis.area_costs"), { col2X, innerY, checkW, 22.0f }, Wui::Tr("panel.navmesh.vis.area_costs", "区域代价色彩分级"), ShowAreaCosts, theme);
			Wui::Tooltip(ctx, { col2X, innerY, checkW, 22.0f }, Wui::Tr("panel.navmesh.vis.area_costs_tip", "按区域类型着色：普通(翡翠绿)、道路(浅绿)、泥泞(蓝紫)、阻挡(红)"));
			innerY += 28.0f;

			Wui::Checkbox(ctx, Wui::HashId("navmesh.vis.links"), { col0X, innerY, checkW, 22.0f }, Wui::Tr("panel.navmesh.vis.links", "双向跳跃连接弧线"), ShowOffMeshLinks, theme);
			Wui::Tooltip(ctx, { col0X, innerY, checkW, 22.0f }, Wui::Tr("panel.navmesh.vis.links_tip", "绘制双向跳跃抛物线弧度与箭头连接"));

			Wui::Checkbox(ctx, Wui::HashId("navmesh.vis.paths"), { col1X, innerY, checkW, 22.0f }, Wui::Tr("panel.navmesh.vis.paths", "寻路折线路径走廊"), ShowPaths, theme);
			Wui::Tooltip(ctx, { col1X, innerY, checkW, 22.0f }, Wui::Tr("panel.navmesh.vis.paths_tip", "绘制金色路径走廊折线与关键路径路点光环"));

			Wui::Checkbox(ctx, Wui::HashId("navmesh.vis.obstacles"), { col2X, innerY, checkW, 22.0f }, Wui::Tr("panel.navmesh.vis.obstacles", "动态碰撞障碍物边界"), ShowObstacles, theme);
			Wui::Tooltip(ctx, { col2X, innerY, checkW, 22.0f }, Wui::Tr("panel.navmesh.vis.obstacles_tip", "绘制动态碰撞障碍物的橙色 3D 包围盒轮廓"));
			innerY += 32.0f;
		}
		else
		{
			innerY += 26.0f;
			Wui::Checkbox(ctx, Wui::HashId("navmesh.vis.area_costs"), { col0X, innerY, checkW, 22.0f }, Wui::Tr("panel.navmesh.vis.area_costs", "区域代价色彩分级"), ShowAreaCosts, theme);
			Wui::Tooltip(ctx, { col0X, innerY, checkW, 22.0f }, Wui::Tr("panel.navmesh.vis.area_costs_tip", "按区域类型着色：普通(翡翠绿)、道路(浅绿)、泥泞(蓝紫)、阻挡(红)"));

			Wui::Checkbox(ctx, Wui::HashId("navmesh.vis.links"), { col1X, innerY, checkW, 22.0f }, Wui::Tr("panel.navmesh.vis.links", "双向跳跃连接弧线"), ShowOffMeshLinks, theme);
			Wui::Tooltip(ctx, { col1X, innerY, checkW, 22.0f }, Wui::Tr("panel.navmesh.vis.links_tip", "绘制双向跳跃抛物线弧度与箭头连接"));
			innerY += 26.0f;

			Wui::Checkbox(ctx, Wui::HashId("navmesh.vis.paths"), { col0X, innerY, checkW, 22.0f }, Wui::Tr("panel.navmesh.vis.paths", "寻路折线路径走廊"), ShowPaths, theme);
			Wui::Tooltip(ctx, { col0X, innerY, checkW, 22.0f }, Wui::Tr("panel.navmesh.vis.paths_tip", "绘制金色路径走廊折线与关键路径路点光环"));

			Wui::Checkbox(ctx, Wui::HashId("navmesh.vis.obstacles"), { col1X, innerY, checkW, 22.0f }, Wui::Tr("panel.navmesh.vis.obstacles", "动态碰撞障碍物边界"), ShowObstacles, theme);
			Wui::Tooltip(ctx, { col1X, innerY, checkW, 22.0f }, Wui::Tr("panel.navmesh.vis.obstacles_tip", "绘制动态碰撞障碍物的橙色 3D 包围盒轮廓"));
			innerY += 32.0f;
		}


		const float tipH = 58.0f;
		const Wui::WuiRect tipRect { startX + 8.0f, innerY, contentW - 16.0f, tipH };
		Wui::PanelBackground(ctx, tipRect, theme.PanelHeader, theme.Radius);
		Wui::HighlightOutline(ctx, tipRect, theme.Border, theme.Radius, 1.0f);
		Wui::Label(ctx, { tipRect.X + 8.0f, tipRect.Y + 6.0f }, Wui::Tr("panel.navmesh.vis.standards", "视口性能与渲染规范").c_str(), theme.Accent, theme.FontSizeSmall);
		Wui::Label(ctx, { tipRect.X + 8.0f, tipRect.Y + 23.0f }, Wui::Tr("panel.navmesh.vis.standards_tip1", "- 65m 视距硬截断与自适应网格密度，保证编辑态流畅度").c_str(), theme.TextMuted, theme.FontSizeSmall);
		Wui::Label(ctx, { tipRect.X + 8.0f, tipRect.Y + 39.0f }, Wui::Tr("panel.navmesh.vis.standards_tip2", "- 目标帧率 60+ FPS，视口高刷低延迟反馈").c_str(), theme.TextMuted, theme.FontSizeSmall);
	}

	void NavMeshPanel::RenderProbesTab(Wui::WuiContext& ctx, float startX, float curY, float contentW, float cardH, const Wui::WuiTheme& theme, PanelHost& host, NavMesh* navMesh)
	{
		(void)host;
		const Wui::WuiRect cardRect { startX, curY, contentW, cardH };
		Wui::PanelBackground(ctx, cardRect, theme.CardBg, theme.Radius);
		Wui::HighlightOutline(ctx, cardRect, theme.Border, theme.Radius, 1.0f);

		float innerY = curY + 8.0f;
		Wui::Label(ctx, { startX + 8.0f, innerY }, Wui::Tr("panel.navmesh.probe.title", "空间路径与探测器"), theme.Accent, theme.FontSizeSmall);
		innerY += 24.0f;

		const float colLabelW = 55.0f;
		const float valW = std::max(30.0f, (contentW - 16.0f - colLabelW - 8.0f) / 3.0f);

		Wui::Label(ctx, { startX + 8.0f, innerY }, Wui::Tr("panel.navmesh.probe.astar_title", "1. A* 寻路路径走廊测试"), theme.Text, theme.FontSizeSmall);
		innerY += 20.0f;

		Wui::Label(ctx, { startX + 8.0f, innerY + 2.0f }, Wui::Tr("panel.navmesh.probe.start", "起点坐标 (S):"), theme.TextMuted, theme.FontSizeSmall);
		Wui::DragFloat(ctx, Wui::HashId("navmesh.probe.sx"), { startX + 8.0f + colLabelW, innerY, valW, 20.0f }, m_StartPos.x, 0.5f, -500.0f, 500.0f, theme);
		Wui::DragFloat(ctx, Wui::HashId("navmesh.probe.sy"), { startX + 8.0f + colLabelW + valW + 4.0f, innerY, valW, 20.0f }, m_StartPos.y, 0.5f, -100.0f, 500.0f, theme);
		Wui::DragFloat(ctx, Wui::HashId("navmesh.probe.sz"), { startX + 8.0f + colLabelW + (valW + 4.0f) * 2.0f, innerY, valW, 20.0f }, m_StartPos.z, 0.5f, -500.0f, 500.0f, theme);
		innerY += 24.0f;

		Wui::Label(ctx, { startX + 8.0f, innerY + 2.0f }, Wui::Tr("panel.navmesh.probe.end", "终点坐标 (E):"), theme.TextMuted, theme.FontSizeSmall);
		Wui::DragFloat(ctx, Wui::HashId("navmesh.probe.ex"), { startX + 8.0f + colLabelW, innerY, valW, 20.0f }, m_EndPos.x, 0.5f, -500.0f, 500.0f, theme);
		Wui::DragFloat(ctx, Wui::HashId("navmesh.probe.ey"), { startX + 8.0f + colLabelW + valW + 4.0f, innerY, valW, 20.0f }, m_EndPos.y, 0.5f, -100.0f, 500.0f, theme);
		Wui::DragFloat(ctx, Wui::HashId("navmesh.probe.ez"), { startX + 8.0f + colLabelW + (valW + 4.0f) * 2.0f, innerY, valW, 20.0f }, m_EndPos.z, 0.5f, -500.0f, 500.0f, theme);
		innerY += 24.0f;

		if (Wui::Button(ctx, Wui::HashId("navmesh.probe.btn_find_path"), { startX + 8.0f, innerY, contentW - 16.0f, 22.0f }, Wui::Tr("panel.navmesh.probe.btn_find_path", "A* 算法规划寻路路径"), theme))
		{
			if (!navMesh || navMesh->GetPolygonCount() == 0)
			{
				m_PathQueryStatus = Wui::Tr("panel.navmesh.probe.not_baked_path", "导航网格未烘焙，无法规划寻路路径。");
				s_TestPath.clear();
			}
			else
			{
				s_TestPath.clear();
				m_LastPathFound = navMesh->FindPath(m_StartPos, m_EndPos, s_TestPath);
				if (m_LastPathFound)
				{
					m_LastPathDistance = 0.0f;
					for (size_t i = 0; i < s_TestPath.size() - 1; ++i)
						m_LastPathDistance += glm::distance(s_TestPath[i], s_TestPath[i + 1]);
					m_PathQueryStatus = Wui::TrFormat("panel.navmesh.probe.path_found", "已找到有效路径！路点数: {count}，总长度: {dist} m", {{"count", std::to_string(s_TestPath.size())}, {"dist", std::to_string(m_LastPathDistance).substr(0, 5)}});
				}
				else
				{
					m_PathQueryStatus = Wui::Tr("panel.navmesh.probe.path_blocked", "未找到可达路径（目标受阻或位于不可行走区域）。");
				}
			}
		}
		innerY += 24.0f;
		if (!m_PathQueryStatus.empty())
		{
			const Wui::WuiColor statColor = m_LastPathFound ? theme.Success : theme.Danger;
			Wui::Label(ctx, { startX + 8.0f, innerY }, m_PathQueryStatus, statColor, theme.FontSizeSmall);
			innerY += 20.0f;
		}

		Wui::Label(ctx, { startX + 8.0f, innerY }, Wui::Tr("panel.navmesh.probe.los_title", "2. 视线遮挡射线投射 (LoS)"), theme.Text, theme.FontSizeSmall);
		innerY += 20.0f;

		Wui::Label(ctx, { startX + 8.0f, innerY + 2.0f }, Wui::Tr("panel.navmesh.probe.eye", "视点位置 (A):"), theme.TextMuted, theme.FontSizeSmall);
		Wui::DragFloat(ctx, Wui::HashId("navmesh.probe.los_sx"), { startX + 8.0f + colLabelW, innerY, valW, 20.0f }, m_LoSStart.x, 0.5f, -500.0f, 500.0f, theme);
		Wui::DragFloat(ctx, Wui::HashId("navmesh.probe.los_sy"), { startX + 8.0f + colLabelW + valW + 4.0f, innerY, valW, 20.0f }, m_LoSStart.y, 0.5f, -100.0f, 500.0f, theme);
		Wui::DragFloat(ctx, Wui::HashId("navmesh.probe.los_sz"), { startX + 8.0f + colLabelW + (valW + 4.0f) * 2.0f, innerY, valW, 20.0f }, m_LoSStart.z, 0.5f, -500.0f, 500.0f, theme);
		innerY += 24.0f;

		Wui::Label(ctx, { startX + 8.0f, innerY + 2.0f }, Wui::Tr("panel.navmesh.probe.target", "目标位置 (B):"), theme.TextMuted, theme.FontSizeSmall);
		Wui::DragFloat(ctx, Wui::HashId("navmesh.probe.los_ex"), { startX + 8.0f + colLabelW, innerY, valW, 20.0f }, m_LoSEnd.x, 0.5f, -500.0f, 500.0f, theme);
		Wui::DragFloat(ctx, Wui::HashId("navmesh.probe.los_ey"), { startX + 8.0f + colLabelW + valW + 4.0f, innerY, valW, 20.0f }, m_LoSEnd.y, 0.5f, -100.0f, 500.0f, theme);
		Wui::DragFloat(ctx, Wui::HashId("navmesh.probe.los_ez"), { startX + 8.0f + colLabelW + (valW + 4.0f) * 2.0f, innerY, valW, 20.0f }, m_LoSEnd.z, 0.5f, -500.0f, 500.0f, theme);
		innerY += 24.0f;

		if (Wui::Button(ctx, Wui::HashId("navmesh.probe.btn_los_test"), { startX + 8.0f, innerY, contentW - 16.0f, 22.0f }, Wui::Tr("panel.navmesh.probe.btn_los_test", "测试视线直通性 (Raycast)"), theme))
		{
			if (!navMesh || navMesh->GetPolygonCount() == 0)
			{
				m_LoSStatus = Wui::Tr("panel.navmesh.probe.not_baked_los", "导航网格未烘焙，无法测试视线直通性。");
			}
			else
			{
				glm::vec3 hitPoint { 0.0f };
				const bool visible = navMesh->Raycast(m_LoSStart, m_LoSEnd, &hitPoint);
				s_RaycastProbe.Start = m_LoSStart;
				s_RaycastProbe.End = m_LoSEnd;
				s_RaycastProbe.HasTested = true;
				s_RaycastProbe.IsVisible = visible;
				s_RaycastProbe.HitPoint = hitPoint;

				if (visible)
				{
					m_LoSStatus = Wui::Tr("panel.navmesh.probe.los_clear", "[畅通] 视线直达目标点");
				}
				else
				{
					char buf[128] = {};
					std::snprintf(buf, sizeof(buf), "%.2f, %.2f, %.2f", hitPoint.x, hitPoint.y, hitPoint.z);
					m_LoSStatus = Wui::TrFormat("panel.navmesh.probe.los_blocked", "[阻挡] 视线在坐标 ({pos}) 处受阻", {{"pos", buf}});
				}
			}
		}
		innerY += 24.0f;
		if (!m_LoSStatus.empty())
		{
			const Wui::WuiColor losColor = s_RaycastProbe.IsVisible ? theme.Success : theme.Danger;
			Wui::Label(ctx, { startX + 8.0f, innerY }, m_LoSStatus, losColor, theme.FontSizeSmall);
			innerY += 20.0f;
		}

		Wui::Label(ctx, { startX + 8.0f, innerY }, Wui::Tr("panel.navmesh.probe.wander_title", "3. 随机漫游采样探测"), theme.Text, theme.FontSizeSmall);
		innerY += 20.0f;

		Wui::Label(ctx, { startX + 8.0f, innerY + 2.0f }, Wui::Tr("panel.navmesh.probe.center", "中心坐标 (C):"), theme.TextMuted, theme.FontSizeSmall);
		Wui::DragFloat(ctx, Wui::HashId("navmesh.probe.w_cx"), { startX + 8.0f + colLabelW, innerY, valW, 20.0f }, m_WanderCenter.x, 0.5f, -500.0f, 500.0f, theme);
		Wui::DragFloat(ctx, Wui::HashId("navmesh.probe.w_cy"), { startX + 8.0f + colLabelW + valW + 4.0f, innerY, valW, 20.0f }, m_WanderCenter.y, 0.5f, -100.0f, 500.0f, theme);
		Wui::DragFloat(ctx, Wui::HashId("navmesh.probe.w_cz"), { startX + 8.0f + colLabelW + (valW + 4.0f) * 2.0f, innerY, valW, 20.0f }, m_WanderCenter.z, 0.5f, -500.0f, 500.0f, theme);
		innerY += 24.0f;

		const float radLabelW = 55.0f;
		Wui::Label(ctx, { startX + 8.0f, innerY + 2.0f }, Wui::Tr("panel.navmesh.probe.radius", "采样半径 (R):"), theme.TextMuted, theme.FontSizeSmall);
		Wui::DragFloat(ctx, Wui::HashId("navmesh.probe.w_rad"), { startX + 8.0f + radLabelW, innerY, contentW - 16.0f - radLabelW, 20.0f }, m_WanderRadius, 0.5f, 1.0f, 100.0f, theme);
		innerY += 24.0f;

		if (Wui::Button(ctx, Wui::HashId("navmesh.probe.btn_sample_wander"), { startX + 8.0f, innerY, contentW - 16.0f, 22.0f }, Wui::Tr("panel.navmesh.probe.btn_sample_wander", "采样随机漫游目标点"), theme))
		{
			if (!navMesh || navMesh->GetPolygonCount() == 0)
			{
				m_WanderStatus = Wui::Tr("panel.navmesh.probe.not_baked_wander", "导航网格未烘焙，无法采样漫游目标点。");
			}
			else
			{
				glm::vec3 outPoint { 0.0f };
				const bool ok = navMesh->GetRandomPointAround(m_WanderCenter, m_WanderRadius, outPoint);
				s_WanderProbe.Center = m_WanderCenter;
				s_WanderProbe.Radius = m_WanderRadius;
				s_WanderProbe.HasSampled = ok;
				s_WanderProbe.SampledPoint = outPoint;

				if (ok)
				{
					char buf[128] = {};
					std::snprintf(buf, sizeof(buf), "%.2f, %.2f, %.2f", outPoint.x, outPoint.y, outPoint.z);
					m_WanderStatus = Wui::TrFormat("panel.navmesh.probe.wander_success", "[成功] 采样随机漫游目标点: ({pos})", {{"pos", buf}});
				}
				else
				{
					m_WanderStatus = Wui::Tr("panel.navmesh.probe.wander_failed", "[失败] 采样失败（指定半径内无可通行多边形）");
				}
			}
		}
		innerY += 24.0f;
		if (!m_WanderStatus.empty())
		{
			const Wui::WuiColor wanderColor = s_WanderProbe.HasSampled ? theme.Accent : theme.Warning;
			Wui::Label(ctx, { startX + 8.0f, innerY }, m_WanderStatus, wanderColor, theme.FontSizeSmall);
		}
	}
}
