#include "WUI/Panels/ViewportPanel_ToolGizmos.h"
#include "World/Command/CommandHistory.h"
#include "World/Scene/SelectionFilter.h"
#include "wldpch.h"
#include "WUI/Panels/ViewportPanel.h"
#include "WUI/Panels/SequencerPanel.h"
#include "World/Animation/CharacterCloth.h"
#include "World/Animation/IkSystem.h"
#include "World/Animation/PoseSpaceDeformer.h"
#include "World/Renderer/AnimationSystem.h"
#include "World/Renderer/Mesh.h"
#include "World/Renderer/Skinning.h"

#include "World/WUI/WuiGizmo.h"
#include "World/Renderer/Tilemap.h"
#include "World/Renderer/GIProbeSolver.h"
#include "World/Renderer/Renderer3D.h"
#include "World/WUI/WuiWidget.h"
#include "World/WUI/WuiAccessibility.h"
#include "World/WUI/WuiLocalization.h"
#include "World/Core/Application.h"
#include "World/Core/KeyCodes.h"
#include "World/Physics/Physics3D.h"
#include "World/Physics/PhysicsQuery.h"
#include "World/Physics/Physics2DUtils.h"
#include "World/Audio/AudioComponents.h"
#include "World/WUI/Widgets/WuiChrome.h"
#include "World/WUI/WuiWidgets.h"
#include "Core/EditorPreferences.h"
#include "WUI/Panels/TerrainPanel.h"
#include "WUI/Panels/PCGEditorPanel.h"
#include "WUI/Panels/FoliagePanel.h"
#include "World/Foliage/Foliage.h"
#include "World/Foliage/FoliageRenderer.h"
#include "World/Terrain/Terrain.h"
#include "World/Terrain/TerrainRenderer.h"
#include "World/Core/Input.h"
#include "WUI/Panels/NavMeshPanel.h"
#include "WUI/Panels/PhysicsPainterPanel.h"
#include "World/Level/PhysicsPainter.h"
#include "World/Level/Spline3D.h"
#include "World/Level/WhiteboxBuilder.h"
#include "World/Scene/Hierarchy.h"
#include "World/NavMesh/NavMesh.h"
#include "World/Renderer/MeshLOD.h"
#include "World/Renderer/MeshletBuilder.h"
#include "World/Renderer/SceneRenderer.h"
#include <glm/gtc/matrix_inverse.hpp>
#include "World/Scene/SceneOcclusion.h"
#include "World/Scene/SceneOctree.h"
#include "World/Scene/Scene.h"
#include "World/Asset/WModelIO.h"
#include "World/Utils/Paths.h"
#include <unordered_map>
#include "World/Environment/PCGBiome.h"
#include "World/Level/AI/EQSCoverSystem.h"
#include "World/Foliage/FoliageInteraction.h"
#include "WUI/Common/EQSPreviewState.h"
#include "World/Core/WorldContext.h"
#include "World/Script/Runtime/ScriptComponentRegistry.h"


namespace World
{
	// Record only the authored geometry. Undo must not overwrite physics material,
	// trigger flags, visibility or other Inspector edits made on the same collider.
	struct ViewportColliderGeometry
	{
		enum class Shape { None, Box, Circle, Capsule, Polygon, Chain };
		Shape Kind = Shape::None;
		glm::vec2 Offset {};
		glm::vec2 Dimensions {};
		NameId Points {};

		static ViewportColliderGeometry Read(Entity entity)
		{
			if (entity.HasComponent<BoxCollider2DComponent>())
			{
				const auto& c = entity.GetComponent<BoxCollider2DComponent>();
				return { Shape::Box, c.Offset, c.Size };
			}
			if (entity.HasComponent<CircleCollider2DComponent>())
			{
				const auto& c = entity.GetComponent<CircleCollider2DComponent>();
				return { Shape::Circle, c.Offset, { c.Radius, 0.0f } };
			}
			if (entity.HasComponent<CapsuleCollider2DComponent>())
			{
				const auto& c = entity.GetComponent<CapsuleCollider2DComponent>();
				return { Shape::Capsule, c.Offset, { c.Radius, c.Length } };
			}
			if (entity.HasComponent<PolygonCollider2DComponent>())
			{
				const auto& c = entity.GetComponent<PolygonCollider2DComponent>();
				return { Shape::Polygon, c.Offset, {}, c.Points };
			}
			if (entity.HasComponent<ChainCollider2DComponent>())
			{
				const auto& c = entity.GetComponent<ChainCollider2DComponent>();
				return { Shape::Chain, c.Offset, {}, c.Points };
			}
			return {};
		}

		bool ChangedFrom(const ViewportColliderGeometry& before) const
		{
			return Kind == before.Kind && Kind != Shape::None
				&& (Offset != before.Offset || Dimensions != before.Dimensions || Points != before.Points);
		}

		void Apply(Entity entity) const
		{
			if (Kind == Shape::Box && entity.HasComponent<BoxCollider2DComponent>())
			{
				auto& c = entity.GetComponent<BoxCollider2DComponent>();
				c.Offset = Offset;
				c.Size = Dimensions;
			}
			else if (Kind == Shape::Circle && entity.HasComponent<CircleCollider2DComponent>())
			{
				auto& c = entity.GetComponent<CircleCollider2DComponent>();
				c.Offset = Offset;
				c.Radius = Dimensions.x;
			}
			else if (Kind == Shape::Capsule && entity.HasComponent<CapsuleCollider2DComponent>())
			{
				auto& c = entity.GetComponent<CapsuleCollider2DComponent>();
				c.Offset = Offset;
				c.Radius = Dimensions.x;
				c.Length = Dimensions.y;
			}
			else if (Kind == Shape::Polygon && entity.HasComponent<PolygonCollider2DComponent>())
				entity.GetComponent<PolygonCollider2DComponent>().Points = Points;
			else if (Kind == Shape::Chain && entity.HasComponent<ChainCollider2DComponent>())
				entity.GetComponent<ChainCollider2DComponent>().Points = Points;
		}
	};

	struct FoliagePreviewState
	{
		bool Active = false;
		entt::entity TargetEntity = entt::null;
		glm::vec3 Displacement { 0.0f };
		glm::vec3 PushDirection { 1.0f, 0.0f, 0.0f };
		float PushMagnitude { 0.0f };
		float LastImpulseTime { 0.0f };
	};

	extern FoliagePreviewState g_FoliagePreviewState;

	namespace
	{
		class EditColliderGeometry final : public IEditorCommand
		{
		public:
			EditColliderGeometry(const Ref<Scene>& scene, Entity owner,
				const ViewportColliderGeometry& before, const ViewportColliderGeometry& after)
				: m_Scene(scene), m_Owner(owner.GetComponent<UUIDComponent>().ID), m_Before(before), m_After(after) {}
			void Execute() override { Restore(m_After); }
			void Undo() override { Restore(m_Before); }
			std::string_view GetName() const override { return "Edit 2D Collider"; }

		private:
			void Restore(const ViewportColliderGeometry& geometry) const
			{
				const auto scene = m_Scene.lock();
				if (!scene || scene->IsActive()) return;
				const auto owner = scene->GetEntityByUUID(m_Owner);
				if (owner.IsValid()) geometry.Apply(owner);
			}
			std::weak_ptr<Scene> m_Scene;
			uint64_t m_Owner;
			ViewportColliderGeometry m_Before, m_After;
		};

		class TerrainModifyCommand final : public IEditorCommand
		{
		public:
			TerrainModifyCommand(std::shared_ptr<TerrainData> terrain,
				std::vector<float> beforeHeights,
				std::vector<uint32_t> beforeSplat,
				std::vector<uint8_t> beforeHoles,
				std::vector<float> afterHeights,
				std::vector<uint32_t> afterSplat,
				std::vector<uint8_t> afterHoles,
				std::string_view name = "Terrain Edit")
				: m_Terrain(std::move(terrain)),
				  m_BeforeHeights(std::move(beforeHeights)),
				  m_BeforeSplat(std::move(beforeSplat)),
				  m_BeforeHoles(std::move(beforeHoles)),
				  m_AfterHeights(std::move(afterHeights)),
				  m_AfterSplat(std::move(afterSplat)),
				  m_AfterHoles(std::move(afterHoles)),
				  m_Name(name)
			{}

			void Execute() override
			{
				if (m_Terrain)
					Apply(m_AfterHeights, m_AfterSplat, m_AfterHoles);
			}

			void Undo() override
			{
				if (m_Terrain)
					Apply(m_BeforeHeights, m_BeforeSplat, m_BeforeHoles);
			}

			std::string_view GetName() const override { return m_Name; }
			size_t GetMemorySize() const override
			{
				return sizeof(*this) + (m_BeforeHeights.size() + m_AfterHeights.size()) * sizeof(float)
					+ (m_BeforeSplat.size() + m_AfterSplat.size()) * sizeof(uint32_t)
					+ (m_BeforeHoles.size() + m_AfterHoles.size()) * sizeof(uint8_t);
			}

		private:
			void Apply(const std::vector<float>& h, const std::vector<uint32_t>& s, const std::vector<uint8_t>& holes)
			{
				const uint32_t w = m_Terrain->GetWidth();
				const uint32_t height = m_Terrain->GetHeight();
				if (h.size() == m_Terrain->GetHeightBuffer().size())
				{
					for (uint32_t z = 0; z < height; ++z)
						for (uint32_t x = 0; x < w; ++x)
							m_Terrain->SetHeight(x, z, h[z * w + x] * m_Terrain->GetHeightScale());
				}
				if (s.size() == m_Terrain->GetSplatmapBuffer().size())
				{
					for (uint32_t z = 0; z < height; ++z)
						for (uint32_t x = 0; x < w; ++x)
						{
							uint32_t packed = s[z * w + x];
							glm::vec4 weights(
								(packed & 0xFF) / 255.0f,
								((packed >> 8) & 0xFF) / 255.0f,
								((packed >> 16) & 0xFF) / 255.0f,
								((packed >> 24) & 0xFF) / 255.0f
							);
							m_Terrain->SetSplatWeights(x, z, weights);
						}
				}
				if (holes.size() == m_Terrain->GetHoleBuffer().size())
				{
					for (uint32_t z = 0; z < height; ++z)
						for (uint32_t x = 0; x < w; ++x)
							m_Terrain->SetHole(x, z, holes[z * w + x] != 0);
				}
				m_Terrain->MarkDirty(0.0f, 0.0f, m_Terrain->GetWorldWidth(), m_Terrain->GetWorldHeight());
			}

			std::shared_ptr<TerrainData> m_Terrain;
			std::vector<float> m_BeforeHeights;
			std::vector<uint32_t> m_BeforeSplat;
			std::vector<uint8_t> m_BeforeHoles;
			std::vector<float> m_AfterHeights;
			std::vector<uint32_t> m_AfterSplat;
			std::vector<uint8_t> m_AfterHoles;
			std::string m_Name;
		};

		static const char* OrthoAxisShortName(World::OrthographicAxis axis)
		{
			switch (axis)
			{
			case World::OrthographicAxis::Top:    return "Top";
			case World::OrthographicAxis::Bottom: return "Bottom";
			case World::OrthographicAxis::Front:  return "Front";
			case World::OrthographicAxis::Back:   return "Back";
			case World::OrthographicAxis::Right:  return "Right";
			case World::OrthographicAxis::Left:   return "Left";
			}
			return "Front";
		}

		// Liang-Barsky 2D segment clipping: preserves exact slope and orientation without geometric distortion
		static bool ClipLineSegment2D(glm::vec2& p0, glm::vec2& p1, float minX, float maxX, float minY, float maxY)
		{
			float t0 = 0.0f, t1 = 1.0f;
			const float dx = p1.x - p0.x;
			const float dy = p1.y - p0.y;

			const auto clipTest = [&](float p, float q) -> bool
			{
				if (p < 0.0f)
				{
					const float r = q / p;
					if (r > t1) return false;
					if (r > t0) t0 = r;
				}
				else if (p > 0.0f)
				{
					const float r = q / p;
					if (r < t0) return false;
					if (r < t1) t1 = r;
				}
				else if (q < 0.0f)
				{
					return false;
				}
				return true;
			};

			if (clipTest(-dx, p0.x - minX) &&
				clipTest(dx, maxX - p0.x) &&
				clipTest(-dy, p0.y - minY) &&
				clipTest(dy, maxY - p0.y))
			{
				const glm::vec2 origP0 = p0;
				p0 = origP0 + t0 * glm::vec2(dx, dy);
				p1 = origP0 + t1 * glm::vec2(dx, dy);
				return true;
			}
			return false;
		}

		// Projection, near-plane clipping, and line quad generation for overlay segments.
		void PushProjectedSegment(Wui::WuiContext& ctx, const glm::mat4& viewProjection,
			const Wui::WuiRect& viewport, const glm::vec4& clipA, const glm::vec4& clipB,
			const Wui::WuiColor& color, float thickness,
			glm::vec2* boundsMin = nullptr, glm::vec2* boundsMax = nullptr)
		{
			constexpr float kMinW = 0.15f;
			glm::vec4 a = clipA;
			glm::vec4 b = clipB;
			if (a.w < kMinW && b.w < kMinW)
				return;
			if (a.w < kMinW)
			{
				const float t = (kMinW - a.w) / (b.w - a.w);
				a = glm::mix(a, b, t);
			}
			else if (b.w < kMinW)
			{
				const float t = (kMinW - b.w) / (a.w - b.w);
				b = glm::mix(b, a, t);
			}
			const auto project = [&viewport](const glm::vec4& clip)
			{
				const glm::vec3 ndc = glm::vec3(clip) / clip.w;
				return glm::vec2 { viewport.X + (ndc.x + 1.0f) * 0.5f * viewport.W,
					viewport.Y + (1.0f - ndc.y) * 0.5f * viewport.H };
			};
			glm::vec2 from = project(a);
			glm::vec2 to = project(b);

			if (std::isnan(from.x) || std::isnan(from.y) || std::isnan(to.x) || std::isnan(to.y))
				return;

			// Clips line segment to viewport bounds using Liang-Barsky algorithm
			const float pad = 4.0f;
			if (!ClipLineSegment2D(from, to, viewport.X - pad, viewport.X + viewport.W + pad,
				viewport.Y - pad, viewport.Y + viewport.H + pad))
			{
				return;
			}

			if (boundsMin)
				*boundsMin = glm::min(*boundsMin, glm::min(from, to));
			if (boundsMax)
				*boundsMax = glm::max(*boundsMax, glm::max(from, to));
			const glm::vec2 delta = to - from;
			const float length = glm::length(delta);
			if (length < 0.5f)
				return;
			Wui::LineSegment(ctx, from, to, color, thickness);
		}

		// Camera PiP preview position (bottom-left corner, 28% width, 16:9 aspect ratio).
		Wui::WuiRect CameraPreviewRect(const Wui::WuiRect& sceneRect)
		{
			const float width = std::max(160.0f, sceneRect.W * 0.28f);
			const float height = width * 9.0f / 16.0f;
			const float margin = 10.0f;
			return { sceneRect.X + margin, sceneRect.Y + sceneRect.H - height - margin, width, height };
		}

// ----------------------------------------------------------------------------

		// World transform: prefers WorldTransformComponent; falls back to local matrix.
		glm::mat4 WorldMatrixOf(const entt::registry& registry, entt::entity handle)
		{
			if (const auto* world = registry.try_get<WorldTransformComponent>(handle))
				return world->Matrix;
			if (const auto* transform = registry.try_get<TransformComponent>(handle))
				return transform->GetLocalMatrix();
			return glm::mat4(1.0f);
		}

		struct ViewportOcclusionHelper
		{
			bool Initialized = false;
			bool HasScene = false;
			Wui::GizmoCamera Camera {};
			Wui::WuiRect SceneRect {};
			std::shared_ptr<TerrainData> Terrain {};
			glm::vec3 TerrainOrigin { 0.0f };
			glm::vec3 TerrainScale { 1.0f };
			std::shared_ptr<const std::vector<SceneOccluder>> SharedOccluders;
			glm::mat4 InvViewProj { 1.0f };

			void EnsureInit(const Ref<Scene>& scene, bool hasRenderedScene,
				const Wui::GizmoCamera& camera, const Wui::WuiRect& sceneRect, entt::entity selectedHandle)
			{
				if (Initialized)
					return;
				Initialized = true;
				Camera = camera;
				SceneRect = sceneRect;
				if (!scene || !hasRenderedScene)
					return;
				HasScene = true;
				InvViewProj = glm::inverse(camera.ViewProjection);

				struct FrameOccluderCache
				{
					uint64_t FrameId = UINT64_MAX;
					uint64_t TransformSignature = 0;
					const Scene* ScenePtr = nullptr;
					std::shared_ptr<TerrainData> Terrain;
					glm::vec3 TerrainOrigin { 0.0f };
					glm::vec3 TerrainScale { 1.0f };
					std::shared_ptr<const std::vector<SceneOccluder>> Occluders;
				};
				static FrameOccluderCache s_FrameCache;
				const uint64_t curFrame = World::Renderer::FrameNumber();
				if (s_FrameCache.FrameId == curFrame && s_FrameCache.ScenePtr == scene.get() && s_FrameCache.Occluders)
				{
					Terrain = s_FrameCache.Terrain;
					TerrainOrigin = s_FrameCache.TerrainOrigin;
					TerrainScale = s_FrameCache.TerrainScale;
					SharedOccluders = s_FrameCache.Occluders;
					return;
				}

				const entt::registry& registry = static_cast<const Scene*>(scene.get())->GetRegistry();
				uint64_t sig = 14695981039346656037ull;
				auto mix64 = [&sig](uint64_t v) { sig ^= v; sig *= 1099511628211ull; };
				for (auto [h, xf] : registry.view<TransformComponent>().each())
				{
					mix64(static_cast<uint64_t>(static_cast<uint32_t>(h)));
					uint32_t tmp = 0;
					std::memcpy(&tmp, &xf.Location.x, 4); mix64(tmp);
					std::memcpy(&tmp, &xf.Location.y, 4); mix64(tmp);
					std::memcpy(&tmp, &xf.Location.z, 4); mix64(tmp);
					std::memcpy(&tmp, &xf.Scale.x, 4); mix64(tmp);
					std::memcpy(&tmp, &xf.Scale.y, 4); mix64(tmp);
					std::memcpy(&tmp, &xf.Scale.z, 4); mix64(tmp);
					std::memcpy(&tmp, &xf.Rotation.w, 4); mix64(tmp);
				}
				for (auto [h, tc] : registry.view<TerrainComponent>().each())
				{
					mix64(static_cast<uint64_t>(static_cast<uint32_t>(h)));
					mix64(static_cast<uint64_t>(tc.TerrainAsset.Path.Value));
				}
				if (s_FrameCache.ScenePtr == scene.get() && s_FrameCache.TransformSignature == sig && s_FrameCache.Occluders)
				{
					s_FrameCache.FrameId = curFrame;
					Terrain = s_FrameCache.Terrain;
					TerrainOrigin = s_FrameCache.TerrainOrigin;
					TerrainScale = s_FrameCache.TerrainScale;
					SharedOccluders = s_FrameCache.Occluders;
					return;
				}

				for (auto [h, tc, xf] : registry.view<TerrainComponent, TransformComponent>().each())
				{
					Terrain = TerrainRenderer::GetOrCreateTerrainData(tc.TerrainAsset, tc.CellSize, tc.HeightScale);
					if (Terrain)
					{
						TerrainOrigin = xf.Location;
						TerrainScale = glm::max(glm::abs(xf.Scale), glm::vec3(0.001f));
						break;
					}
				}
				if (!Terrain)
				{
					for (auto [h, tc] : registry.view<TerrainComponent>().each())
					{
						Terrain = TerrainRenderer::GetOrCreateTerrainData(tc.TerrainAsset, tc.CellSize, tc.HeightScale);
						if (Terrain)
							break;
					}
				}
				SharedOccluders = std::make_shared<std::vector<SceneOccluder>>(
					CollectSceneOccluders(registry, selectedHandle));
				s_FrameCache.FrameId = curFrame;
				s_FrameCache.TransformSignature = sig;
				s_FrameCache.ScenePtr = scene.get();
				s_FrameCache.Terrain = Terrain;
				s_FrameCache.TerrainOrigin = TerrainOrigin;
				s_FrameCache.TerrainScale = TerrainScale;
				s_FrameCache.Occluders = SharedOccluders;
			}

			bool SampleTerrainWorldHeight(float worldX, float worldZ, float& outWorldH) const
			{
				if (!Terrain)
					return false;
				const float localX = (worldX - TerrainOrigin.x) / TerrainScale.x;
				const float localZ = (worldZ - TerrainOrigin.z) / TerrainScale.z;
				const float maxLocalX = static_cast<float>(Terrain->GetWidth() > 0 ? Terrain->GetWidth() - 1 : 0) * Terrain->GetCellSize();
				const float maxLocalZ = static_cast<float>(Terrain->GetHeight() > 0 ? Terrain->GetHeight() - 1 : 0) * Terrain->GetCellSize();
				if (localX < 0.0f || localZ < 0.0f || localX > maxLocalX || localZ > maxLocalZ)
					return false;
				outWorldH = TerrainOrigin.y + Terrain->SampleHeight(localX, localZ) * TerrainScale.y;
				return true;
			}

			bool IsOccluded(const glm::vec3& targetPt, bool isSurface = false, float extraThreshold = 0.0f,
				entt::entity ignoreEntity = entt::null, float towardCameraBias = 0.0f) const
			{
				if (!HasScene)
					return false;

				glm::vec3 rayOrigin = Camera.Position;
				glm::vec3 normDir { 0.0f, 0.0f, -1.0f };
				float dist = 0.0f;
				if (Camera.IsOrthographic)
				{
					const glm::vec3 camFwd = glm::length(Camera.Forward) > 1e-5f
						? glm::normalize(Camera.Forward)
						: glm::vec3(0.0f, 0.0f, -1.0f);
					dist = glm::dot(targetPt - Camera.Position, camFwd);
					if (dist < 0.08f)
						return false;
					normDir = camFwd;
					rayOrigin = targetPt - normDir * dist;
				}
				else
				{
					const glm::vec3 toTarget = targetPt - rayOrigin;
					dist = glm::length(toTarget);
					if (dist < 0.08f)
						return false;
					normDir = toTarget / dist;
				}

				glm::vec3 testPt = targetPt;
				if (towardCameraBias > 0.0f && dist > towardCameraBias + 0.08f)
				{
					testPt = targetPt - normDir * towardCameraBias;
					dist -= towardCameraBias;
				}

				if (Terrain)
				{
					float targetGndH = 0.0f;
					if (!isSurface && SampleTerrainWorldHeight(testPt.x, testPt.z, targetGndH))
					{
						if (testPt.y < targetGndH - 0.04f)
							return true;
					}

					const int numSteps = std::clamp(static_cast<int>(std::ceil(dist / 2.0f)), isSurface ? 4 : 6, 16);
					for (int s = 1; s <= numSteps; ++s)
					{
						const float t = static_cast<float>(s) / static_cast<float>(numSteps);
						const float distFromTarget = (1.0f - t) * dist;
						if (isSurface && distFromTarget < 2.5f)
							break;
						if (!isSurface && distFromTarget < 0.03f)
							break;

						const glm::vec3 rayPt = glm::mix(rayOrigin, testPt, t);
						float gndH = 0.0f;
						if (SampleTerrainWorldHeight(rayPt.x, rayPt.z, gndH))
						{
							const float heightMargin = isSurface ? (0.25f + extraThreshold) : (0.06f + extraThreshold);
							if (gndH > rayPt.y + heightMargin)
								return true;
						}
					}
				}

				if (SharedOccluders && RayHitsSceneOccluders(*SharedOccluders, rayOrigin, normDir, dist, testPt, ignoreEntity))
					return true;
				return false;
			}

			bool IsWorldBadgeOccluded(const glm::vec3& anchorWorld, const Wui::WuiRect& badgeRect,
				entt::entity ignoreEntity = entt::null) const
			{
				if (!HasScene)
					return false;
				if (IsOccluded(anchorWorld, false, 0.0f, ignoreEntity))
					return true;

				const glm::vec4 clip = Camera.ViewProjection * glm::vec4(anchorWorld, 1.0f);
				if (clip.w > 0.05f && SceneRect.W > 1.0f && SceneRect.H > 1.0f)
				{
					const float ndcZ = clip.z / clip.w;
					const float centerX = badgeRect.X + badgeRect.W * 0.5f;
					const float centerY = badgeRect.Y + badgeRect.H * 0.5f;
					const float ndcX = ((centerX - SceneRect.X) / SceneRect.W) * 2.0f - 1.0f;
					const float ndcY = 1.0f - ((centerY - SceneRect.Y) / SceneRect.H) * 2.0f;
					const glm::vec4 worldCenter4 = InvViewProj * glm::vec4(ndcX, ndcY, ndcZ, 1.0f);
					if (std::abs(worldCenter4.w) > 1e-5f)
					{
						const glm::vec3 badgeCenterWorld = glm::vec3(worldCenter4) / worldCenter4.w;
						if (IsOccluded(badgeCenterWorld, false, 0.0f, ignoreEntity))
							return true;
					}
				}
				return false;
			}

			void PushOccludedWorldSegment(Wui::WuiContext& ctx, const glm::vec3& p0, const glm::vec3& p1,
				const Wui::WuiColor& color, float lineWidth, entt::entity ignoreEntity = entt::null,
				bool isSurface = false, float extraThreshold = 0.0f, float towardCameraBias = 0.0f,
				float sampleStepMeters = 0.35f, int maxSamples = 48,
				glm::vec2* boundsMin = nullptr, glm::vec2* boundsMax = nullptr) const
			{
				const float totalDist = glm::distance(p0, p1);
				if (totalDist < 1e-4f)
					return;

				if (!HasScene)
				{
					PushProjectedSegment(ctx, Camera.ViewProjection, SceneRect,
						Camera.ViewProjection * glm::vec4(p0, 1.0f),
						Camera.ViewProjection * glm::vec4(p1, 1.0f),
						color, lineWidth, boundsMin, boundsMax);
					return;
				}

				const glm::vec4 c0 = Camera.ViewProjection * glm::vec4(p0, 1.0f);
				const glm::vec4 c1 = Camera.ViewProjection * glm::vec4(p1, 1.0f);
				if (c0.w < 0.15f && c1.w < 0.15f)
					return;
				if (c0.w >= 0.15f && c1.w >= 0.15f)
				{
					const glm::vec2 n0 { c0.x / c0.w, c0.y / c0.w };
					const glm::vec2 n1 { c1.x / c1.w, c1.y / c1.w };
					if ((n0.x < -1.15f && n1.x < -1.15f) || (n0.x > 1.15f && n1.x > 1.15f) ||
						(n0.y < -1.15f && n1.y < -1.15f) || (n0.y > 1.15f && n1.y > 1.15f))
					{
						return;
					}
				}

				const int minSteps = (totalDist < 0.08f) ? 1 : ((totalDist < 0.30f) ? 2 : 3);
				const int numSteps = std::clamp(static_cast<int>(std::ceil(totalDist / std::max(0.1f, sampleStepMeters))), minSteps, std::max(minSteps, maxSamples));
				bool vis[49];
				const int clampedSteps = std::min(numSteps, 48);
				for (int i = 0; i <= clampedSteps; ++i)
				{
					const float t = static_cast<float>(i) / static_cast<float>(clampedSteps);
					const glm::vec3 pt = glm::mix(p0, p1, t);
					vis[i] = !IsOccluded(pt, isSurface, extraThreshold, ignoreEntity, towardCameraBias);
				}

				float curStart = -1.0f;
				for (int i = 0; i < clampedSteps; ++i)
				{
					const float t0 = static_cast<float>(i) / static_cast<float>(clampedSteps);
					const float t1 = static_cast<float>(i + 1) / static_cast<float>(clampedSteps);
					const bool v0 = vis[i];
					const bool v1 = vis[i + 1];

					if (v0 && v1)
					{
						if (curStart < 0.0f)
							curStart = t0;
					}
					else if (v0 && !v1)
					{
						if (curStart < 0.0f)
							curStart = t0;
						float tVis = t0, tOcc = t1;
						for (int b = 0; b < 4; ++b)
						{
							const float tMid = (tVis + tOcc) * 0.5f;
							if (!IsOccluded(glm::mix(p0, p1, tMid), isSurface, extraThreshold, ignoreEntity, towardCameraBias))
								tVis = tMid;
							else
								tOcc = tMid;
						}
						const glm::vec3 startPt = glm::mix(p0, p1, curStart);
						const glm::vec3 endPt = glm::mix(p0, p1, tVis);
						PushProjectedSegment(ctx, Camera.ViewProjection, SceneRect,
							Camera.ViewProjection * glm::vec4(startPt, 1.0f),
							Camera.ViewProjection * glm::vec4(endPt, 1.0f),
							color, lineWidth, boundsMin, boundsMax);
						curStart = -1.0f;
					}
					else if (!v0 && v1)
					{
						float tOcc = t0, tVis = t1;
						for (int b = 0; b < 4; ++b)
						{
							const float tMid = (tVis + tOcc) * 0.5f;
							if (!IsOccluded(glm::mix(p0, p1, tMid), isSurface, extraThreshold, ignoreEntity, towardCameraBias))
								tVis = tMid;
							else
								tOcc = tMid;
						}
						curStart = tVis;
					}
					else if (curStart >= 0.0f)
					{
						const glm::vec3 startPt = glm::mix(p0, p1, curStart);
						const glm::vec3 endPt = glm::mix(p0, p1, t0);
						PushProjectedSegment(ctx, Camera.ViewProjection, SceneRect,
							Camera.ViewProjection * glm::vec4(startPt, 1.0f),
							Camera.ViewProjection * glm::vec4(endPt, 1.0f),
							color, lineWidth, boundsMin, boundsMax);
						curStart = -1.0f;
					}
				}

				if (curStart >= 0.0f)
				{
					const glm::vec3 startPt = glm::mix(p0, p1, curStart);
					PushProjectedSegment(ctx, Camera.ViewProjection, SceneRect,
						Camera.ViewProjection * glm::vec4(startPt, 1.0f),
						Camera.ViewProjection * glm::vec4(p1, 1.0f),
						color, lineWidth, boundsMin, boundsMax);
				}
			}

			void PushOccludedWorldSegmentLocal(Wui::WuiContext& ctx, const glm::mat4& worldMatrix,
				const glm::vec3& from, const glm::vec3& to, const Wui::WuiColor& color, float lineWidth,
				entt::entity ignoreEntity = entt::null, bool isSurface = false, float extraThreshold = 0.0f,
				float towardCameraBias = 0.0f, glm::vec2* boundsMin = nullptr, glm::vec2* boundsMax = nullptr) const
			{
				const glm::vec3 p0 = glm::vec3(worldMatrix * glm::vec4(from, 1.0f));
				const glm::vec3 p1 = glm::vec3(worldMatrix * glm::vec4(to, 1.0f));
				PushOccludedWorldSegment(ctx, p0, p1, color, lineWidth, ignoreEntity, isSurface,
					extraThreshold, towardCameraBias, 0.35f, 48, boundsMin, boundsMax);
			}

			void PushOccludedWorldCircle(Wui::WuiContext& ctx, const glm::mat4& worldMatrix,
				const glm::vec3& center, float radius, int axis, const Wui::WuiColor& color, float lineWidth,
				entt::entity ignoreEntity = entt::null, int segments = 24,
				glm::vec2* boundsMin = nullptr, glm::vec2* boundsMax = nullptr) const
			{
				if (radius <= 0.0f)
					return;
				constexpr float kTwoPi = 6.28318530718f;
				const int numSegs = std::clamp(segments, 8, 36);
				glm::vec3 prevWorldPt(0.0f);
				for (int i = 0; i <= numSegs; ++i)
				{
					const float angle = kTwoPi * static_cast<float>(i) / static_cast<float>(numSegs);
					glm::vec3 offset(0.0f);
					if (axis == 0)
						offset = { std::cos(angle) * radius, std::sin(angle) * radius, 0.0f };
					else if (axis == 1)
						offset = { std::cos(angle) * radius, 0.0f, std::sin(angle) * radius };
					else
						offset = { 0.0f, std::cos(angle) * radius, std::sin(angle) * radius };

					const glm::vec3 curWorldPt = glm::vec3(worldMatrix * glm::vec4(center + offset, 1.0f));
					if (i > 0)
					{
						PushOccludedWorldSegment(ctx, prevWorldPt, curWorldPt, color, lineWidth,
							ignoreEntity, false, 0.0f, 0.0f, 0.40f, 24, boundsMin, boundsMax);
					}
					prevWorldPt = curWorldPt;
				}
			}
		};

		constexpr float kChromePad = 8.0f;     // Floating chrome margin to viewport edges
		constexpr float kIslandH = 30.0f;      // Floating chrome island bar height
		constexpr float kBtnH = 22.0f;         // Button and widget height inside floating islands
		constexpr float kPillH = 36.0f;        // Center pill button height (play controls)
		const char* const kViewportToolIds[3] = {
			"viewport.tool.play", "viewport.tool.simulate", "viewport.tool.pause" };

		void RegisterReadonlyNode(Wui::WuiId id, const char* kind, const std::string& label,
			const std::string& value, const Wui::WuiRect& rect, const std::string& tooltip = std::string())
		{
			Wui::WuiAccessNode node;
			node.Id = id;
			node.Window = Wui::WuiAccessibility::Get().CurrentWindow();
			node.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
			node.Kind = kind;
			node.Label = label;
			node.Value = value;
			node.Tooltip = tooltip;
			node.Rect = rect;
			node.Interactive = false;
			Wui::WuiAccessibility::Get().Register(node);
		}

		glm::quat SafeNormalizeQuat(const glm::quat& q)
		{
			const float len = glm::length(q);
			if (!std::isfinite(len) || len <= 1e-6f)
				return glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
			return q / len;
		}

		glm::quat ExtractUnitRotation(const glm::mat4& m)
		{
			glm::vec3 c0(m[0]), c1(m[1]), c2(m[2]);
			const float l0 = glm::length(c0);
			const float l1 = glm::length(c1);
			const float l2 = glm::length(c2);
			if (l0 < 1e-5f || l1 < 1e-5f || l2 < 1e-5f)
				return glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
			c0 /= l0;
			c1 /= l1;
			c2 /= l2;
			glm::mat3 basis(c0, c1, c2);
			if (glm::determinant(basis) < 0.0f)
				basis[0] = -basis[0];
			return SafeNormalizeQuat(glm::quat_cast(basis));
		}

		void DecomposeLocalMatrixTRS(const glm::mat4& localMat, glm::vec3& outT, glm::quat& outR, glm::vec3& outS)
		{
			outT = glm::vec3(localMat[3]);
			glm::vec3 c0(localMat[0]), c1(localMat[1]), c2(localMat[2]);
			outS = glm::vec3(glm::length(c0), glm::length(c1), glm::length(c2));
			if (outS.x < 1e-5f) outS.x = 1.0f;
			if (outS.y < 1e-5f) outS.y = 1.0f;
			if (outS.z < 1e-5f) outS.z = 1.0f;
			glm::mat3 rotMat(c0 / outS.x, c1 / outS.y, c2 / outS.z);
			if (glm::determinant(rotMat) < 0.0f)
			{
				outS.x = -outS.x;
				rotMat[0] = -rotMat[0];
			}
			outR = SafeNormalizeQuat(glm::quat_cast(rotMat));
		}

		uint64_t HashNodeMatrices(const std::vector<glm::mat4>& mats)
		{
			uint64_t h = 14695981039346656037ull;
			auto mix = [&h](uint32_t v)
			{
				h ^= static_cast<uint64_t>(v);
				h *= 1099511628211ull;
			};
			mix(static_cast<uint32_t>(mats.size()));
			for (const glm::mat4& m : mats)
			{
				for (int c = 0; c < 4; ++c)
				{
					for (int r = 0; r < 4; ++r)
					{
						uint32_t bits = 0;
						const float val = m[c][r];
						std::memcpy(&bits, &val, sizeof(bits));
						mix(bits);
					}
				}
			}
			return h;
		}

		struct PoseRigModelInfo
		{
			Ref<Mesh> MeshAsset;
			const Asset::WModelData* Model = nullptr;
			int32_t SkinIndex = -1;
			std::vector<int32_t> SelectableBones;
			std::vector<uint8_t> IsSkeletonNode;
		};

		PoseRigModelInfo ResolvePoseRigModel(const entt::registry& registry, entt::entity handle)
		{
			PoseRigModelInfo info;
			if (handle == entt::null || !registry.valid(handle))
				return info;
			const auto* smr = registry.try_get<SkinnedMeshRendererComponent>(handle);
			if (!smr || !smr->Mesh.HasPath())
				return info;
			info.MeshAsset = Mesh::LoadWModel(smr->Mesh.Path);
			info.Model = info.MeshAsset ? info.MeshAsset->GetSkinSourceData() : nullptr;
			if (!info.Model || info.Model->Nodes.empty())
				return info;
			const uint32_t meshIdx = (smr->MeshIndex >= 0 && static_cast<size_t>(smr->MeshIndex) < info.Model->Meshes.size())
				? static_cast<uint32_t>(smr->MeshIndex) : 0u;
			if (meshIdx < info.Model->Meshes.size())
				info.SkinIndex = info.Model->Meshes[meshIdx].SkinIndex;

			const size_t nodeCount = info.Model->Nodes.size();
			info.IsSkeletonNode.assign(nodeCount, 0u);
			std::vector<uint8_t> seen(nodeCount, 0u);
			if (info.SkinIndex >= 0 && static_cast<size_t>(info.SkinIndex) < info.Model->Skins.size())
			{
				const auto& skin = info.Model->Skins[static_cast<size_t>(info.SkinIndex)];
				for (uint32_t jNode : skin.JointNodes)
				{
					if (jNode < nodeCount && !seen[jNode])
					{
						seen[jNode] = 1u;
						info.IsSkeletonNode[jNode] = 1u;
						info.SelectableBones.push_back(static_cast<int32_t>(jNode));
					}
				}
			}
			if (info.SelectableBones.empty())
			{
				for (size_t i = 0; i < nodeCount; ++i)
				{
					if (!info.Model->Nodes[i].Name.empty())
					{
						info.IsSkeletonNode[i] = 1u;
						info.SelectableBones.push_back(static_cast<int32_t>(i));
					}
				}
			}
			return info;
		}

		int32_t PickDefaultPoseRigBone(const Asset::WModelData& model, const std::vector<int32_t>& selectable)
		{
			if (selectable.empty())
				return -1;
			static constexpr const char* kPreferred[] = {
				"Hand.R", "RightHand", "Hand_R", "UpperArm.R", "RightArm", "Head", "Spine2", "Chest"
			};
			for (const char* target : kPreferred)
			{
				for (int32_t idx : selectable)
				{
					if (idx >= 0 && static_cast<size_t>(idx) < model.Nodes.size() && model.Nodes[static_cast<size_t>(idx)].Name == target)
						return idx;
				}
			}
			return selectable.front();
		}

		int32_t FindNodeIndexByNameId(const Asset::WModelData& model, NameId nameId)
		{
			if (!nameId.IsValid())
				return -1;
			const std::string& name = StringPool::Get().NameOf(nameId);
			if (name.empty())
				return -1;
			for (size_t i = 0; i < model.Nodes.size(); ++i)
			{
				if (model.Nodes[i].Name == name)
					return static_cast<int32_t>(i);
			}
			return -1;
		}

		void ResolveNodeHierarchyMatrices(const Asset::WModelData& model, int32_t skinIndex,
			const std::vector<glm::vec3>& translations, const std::vector<glm::quat>& rotations,
			const std::vector<glm::vec3>& scales, std::vector<glm::mat4>& outNodeModel, glm::mat4& outMeshWorld)
		{
			const size_t nodeCount = model.Nodes.size();
			outNodeModel.assign(nodeCount, glm::mat4(1.0f));
			std::vector<uint8_t> state(nodeCount, 0u);
			auto localMat = [&](size_t idx)
			{
				return glm::translate(glm::mat4(1.0f), translations[idx])
					* glm::mat4_cast(SafeNormalizeQuat(rotations[idx]))
					* glm::scale(glm::mat4(1.0f), scales[idx]);
			};
			std::function<glm::mat4(size_t)> resolve = [&](size_t idx) -> glm::mat4
			{
				if (state[idx] == 2u) return outNodeModel[idx];
				if (state[idx] == 1u) return glm::mat4(1.0f);
				state[idx] = 1u;
				glm::mat4 parentWorld(1.0f);
				const int32_t parent = model.Nodes[idx].Parent;
				if (parent >= 0 && static_cast<size_t>(parent) < nodeCount && static_cast<size_t>(parent) != idx)
					parentWorld = resolve(static_cast<size_t>(parent));
				outNodeModel[idx] = parentWorld * localMat(idx);
				state[idx] = 2u;
				return outNodeModel[idx];
			};
			for (size_t i = 0; i < nodeCount; ++i)
				resolve(i);

			outMeshWorld = glm::mat4(1.0f);
			for (size_t i = 0; i < nodeCount; ++i)
			{
				const int32_t mIdx = model.Nodes[i].MeshIndex;
				if (mIdx >= 0 && static_cast<size_t>(mIdx) < model.Meshes.size()
					&& model.Meshes[static_cast<size_t>(mIdx)].SkinIndex == skinIndex)
				{
					outMeshWorld = outNodeModel[i];
					break;
				}
			}
		}

		void ExtractLocalTRSFromNodeMatrices(const Asset::WModelData& model,
			const std::vector<glm::mat4>* liveMats,
			std::vector<glm::vec3>& outT, std::vector<glm::quat>& outR, std::vector<glm::vec3>& outS)
		{
			const size_t nodeCount = model.Nodes.size();
			outT.resize(nodeCount);
			outR.resize(nodeCount);
			outS.resize(nodeCount);
			if (liveMats && liveMats->size() == nodeCount)
			{
				for (size_t i = 0; i < nodeCount; ++i)
				{
					const int32_t parent = model.Nodes[i].Parent;
					const glm::mat4 parentWorld = (parent >= 0 && static_cast<size_t>(parent) < nodeCount && static_cast<size_t>(parent) != i)
						? (*liveMats)[static_cast<size_t>(parent)] : glm::mat4(1.0f);
					const glm::mat4 localMat = glm::inverse(parentWorld) * (*liveMats)[i];
					DecomposeLocalMatrixTRS(localMat, outT[i], outR[i], outS[i]);
				}
			}
			else
			{
				for (size_t i = 0; i < nodeCount; ++i)
				{
					outT[i] = model.Nodes[i].Translation;
					outR[i] = SafeNormalizeQuat(model.Nodes[i].Rotation);
					outS[i] = model.Nodes[i].Scale;
				}
			}
		}

		void CommitPosedBoneMatrices(Scene& scene, entt::entity handle, const Asset::WModelData& model,
			int32_t skinIndex, const std::vector<glm::mat4>& nodeModel, const glm::mat4& meshWorld,
			uint64_t& outWrittenHash, std::unordered_set<uint32_t>* outOverrideEntities = nullptr)
		{
			AnimationSystem::SetBoneModelMatrices(handle, nodeModel);
			if (skinIndex >= 0 && static_cast<size_t>(skinIndex) < model.Skins.size())
			{
				AnimationSystem::SetPalette(handle,
					BuildJointMatrices(model.Skins[static_cast<size_t>(skinIndex)], nodeModel, meshWorld));
			}
			AnimationSystem::SetEditorPoseOverride(handle, true);
			if (outOverrideEntities)
				outOverrideEntities->insert(static_cast<uint32_t>(handle));
			outWrittenHash = HashNodeMatrices(nodeModel);
			if (static_cast<const Scene&>(scene).GetRegistry().all_of<PoseSpaceDeformerComponent>(handle))
				PoseSpaceDeformerSystem::Update(scene, 0.0f);
			AnimationSystem::UpdateSocketAttachments(scene);
		}

		void ApplyImmediateIkPreview(Scene& scene, entt::entity handle, const Asset::WModelData& model,
			int32_t skinIndex, const glm::mat4& entityWorld,
			const std::vector<glm::vec3>& baseT, const std::vector<glm::quat>& baseR, const std::vector<glm::vec3>& baseS,
			const std::unordered_map<int32_t, glm::quat>& offsets, uint64_t& inOutWrittenHash,
			std::vector<glm::mat4>& outNodeModel, glm::mat4& outMeshWorld,
			std::unordered_set<uint32_t>* outOverrideEntities = nullptr)
		{
			const size_t nodeCount = model.Nodes.size();
			std::vector<glm::vec3> t = baseT;
			std::vector<glm::quat> r = baseR;
			std::vector<glm::vec3> s = baseS;
			if (t.size() != nodeCount || r.size() != nodeCount || s.size() != nodeCount)
				ExtractLocalTRSFromNodeMatrices(model, nullptr, t, r, s);
			AnimPose pose;
			pose.Joints.resize(nodeCount);
			for (size_t i = 0; i < nodeCount; ++i)
			{
				pose.Joints[i].Translation = t[i];
				pose.Joints[i].Rotation = r[i];
				pose.Joints[i].Scale = s[i];
			}
			IkSystem::BeginFrame(scene);
			IkSystem::ApplyToPose(scene, handle, model, entityWorld, pose, true, 0.0f);
			IkSystem::EndFrame();
			for (size_t i = 0; i < nodeCount; ++i)
			{
				t[i] = pose.Joints[i].Translation;
				r[i] = SafeNormalizeQuat(pose.Joints[i].Rotation);
				s[i] = pose.Joints[i].Scale;
			}
			for (const auto& [nodeIdx, offsetQ] : offsets)
			{
				if (nodeIdx >= 0 && static_cast<size_t>(nodeIdx) < nodeCount)
					r[static_cast<size_t>(nodeIdx)] = SafeNormalizeQuat(r[static_cast<size_t>(nodeIdx)] * offsetQ);
			}
			ResolveNodeHierarchyMatrices(model, skinIndex, t, r, s, outNodeModel, outMeshWorld);
			CommitPosedBoneMatrices(scene, handle, model, skinIndex, outNodeModel, outMeshWorld, inOutWrittenHash, outOverrideEntities);
		}

		void SyncPoseRigMatrices(Scene& scene, entt::entity handle, const Asset::WModelData& model, int32_t skinIndex,
			std::vector<glm::vec3>& inOutBaseT, std::vector<glm::quat>& inOutBaseR, std::vector<glm::vec3>& inOutBaseS,
			const std::unordered_map<int32_t, glm::quat>& offsets, uint64_t& inOutWrittenHash,
			bool applyStandaloneIk, const glm::mat4& entityWorld,
			std::vector<glm::mat4>& outNodeModel, glm::mat4& outMeshWorld,
			std::unordered_set<uint32_t>* outOverrideEntities = nullptr)
		{
			const size_t nodeCount = model.Nodes.size();
			const std::vector<glm::mat4>* liveMats = AnimationSystem::GetBoneModelMatrices(handle);
			const bool haveLive = (liveMats && liveMats->size() == nodeCount);
			const uint64_t liveHash = haveLive ? HashNodeMatrices(*liveMats) : 0ull;

			const bool liveIsExternal = haveLive && (liveHash != inOutWrittenHash || inOutWrittenHash == 0ull);
			if (inOutBaseR.size() != nodeCount || liveIsExternal)
			{
				ExtractLocalTRSFromNodeMatrices(model, liveIsExternal ? liveMats : nullptr, inOutBaseT, inOutBaseR, inOutBaseS);
			}

			if (applyStandaloneIk)
			{
				ApplyImmediateIkPreview(scene, handle, model, skinIndex, entityWorld,
					inOutBaseT, inOutBaseR, inOutBaseS, offsets, inOutWrittenHash, outNodeModel, outMeshWorld, outOverrideEntities);
				return;
			}

			if (!offsets.empty())
			{
				std::vector<glm::quat> r = inOutBaseR;
				for (const auto& [nodeIdx, offsetQ] : offsets)
				{
					if (nodeIdx >= 0 && static_cast<size_t>(nodeIdx) < nodeCount)
						r[static_cast<size_t>(nodeIdx)] = SafeNormalizeQuat(r[static_cast<size_t>(nodeIdx)] * offsetQ);
				}
				ResolveNodeHierarchyMatrices(model, skinIndex, inOutBaseT, r, inOutBaseS, outNodeModel, outMeshWorld);
				if (!haveLive || liveHash != inOutWrittenHash)
					CommitPosedBoneMatrices(scene, handle, model, skinIndex, outNodeModel, outMeshWorld, inOutWrittenHash, outOverrideEntities);
				return;
			}

			if (haveLive)
			{
				outNodeModel = *liveMats;
				outMeshWorld = glm::mat4(1.0f);
				for (size_t i = 0; i < nodeCount; ++i)
				{
					const int32_t mIdx = model.Nodes[i].MeshIndex;
					if (mIdx >= 0 && static_cast<size_t>(mIdx) < model.Meshes.size()
						&& model.Meshes[static_cast<size_t>(mIdx)].SkinIndex == skinIndex)
					{
						outMeshWorld = outNodeModel[i];
						break;
					}
				}
				return;
			}

			ResolveNodeHierarchyMatrices(model, skinIndex, inOutBaseT, inOutBaseR, inOutBaseS, outNodeModel, outMeshWorld);
		}

		std::vector<SequencerPanel::PosedBoneCapture> CollectPosedBoneCaptures(
			const Asset::WModelData& model,
			const std::unordered_map<int32_t, glm::quat>& offsets,
			const std::vector<glm::vec3>* baseT,
			const std::vector<glm::quat>* baseR,
			const std::vector<glm::vec3>* baseS,
			const std::vector<glm::mat4>* nodeModel,
			bool preferDecomposedNodeMatrices)
		{
			std::vector<SequencerPanel::PosedBoneCapture> captures;
			if (offsets.empty())
				return captures;

			std::vector<int32_t> sortedNodes;
			sortedNodes.reserve(offsets.size());
			for (const auto& [nodeIdx, offsetQ] : offsets)
			{
				(void)offsetQ;
				sortedNodes.push_back(nodeIdx);
			}
			std::sort(sortedNodes.begin(), sortedNodes.end());

			const size_t nodeCount = model.Nodes.size();
			const bool canDecompose = preferDecomposedNodeMatrices && nodeModel && nodeModel->size() == nodeCount;
			for (const int32_t nodeIdx : sortedNodes)
			{
				if (nodeIdx < 0 || static_cast<size_t>(nodeIdx) >= nodeCount)
					continue;
				const size_t bIdx = static_cast<size_t>(nodeIdx);
				const auto& node = model.Nodes[bIdx];
				if (node.Name.empty())
					continue;

				SequencerPanel::PosedBoneCapture cap;
				cap.BoneName = node.Name;
				if (canDecompose)
				{
					const int32_t parentIdx = node.Parent;
					const glm::mat4 parentWorld = (parentIdx >= 0 && static_cast<size_t>(parentIdx) < nodeCount && static_cast<size_t>(parentIdx) != bIdx)
						? (*nodeModel)[static_cast<size_t>(parentIdx)] : glm::mat4(1.0f);
					DecomposeLocalMatrixTRS(glm::inverse(parentWorld) * (*nodeModel)[bIdx],
						cap.LocalTranslation, cap.LocalRotation, cap.LocalScale);
				}
				else
				{
					const auto it = offsets.find(nodeIdx);
					const glm::quat offsetQ = (it != offsets.end()) ? it->second : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
					cap.LocalTranslation = (baseT && bIdx < baseT->size()) ? (*baseT)[bIdx] : node.Translation;
					const glm::quat baseRot = (baseR && bIdx < baseR->size())
						? SafeNormalizeQuat((*baseR)[bIdx]) : SafeNormalizeQuat(node.Rotation);
					cap.LocalRotation = SafeNormalizeQuat(baseRot * offsetQ);
					cap.LocalScale = (baseS && bIdx < baseS->size()) ? (*baseS)[bIdx] : node.Scale;
				}
				captures.push_back(std::move(cap));
			}
			return captures;
		}

		entt::entity FindEntityByUuidInScene(const entt::registry& registry, uint64_t uuid)
		{
			if (uuid == 0)
				return entt::null;
			for (const entt::entity e : registry.view<UUIDComponent>())
			{
				if (static_cast<uint64_t>(registry.get<UUIDComponent>(e).ID) == uuid)
					return e;
			}
			return entt::null;
		}

		glm::vec3 ResolveEffectiveIkTargetPos(const entt::registry& registry, uint64_t targetUuid,
			const glm::vec3& fallbackPos, entt::entity* outTargetEntity = nullptr)
		{
			const entt::entity tEnt = FindEntityByUuidInScene(registry, targetUuid);
			if (tEnt != entt::null && registry.all_of<TransformComponent>(tEnt))
			{
				if (outTargetEntity)
					*outTargetEntity = tEnt;
				return glm::vec3(WorldMatrixOf(registry, tEnt)[3]);
			}
			if (outTargetEntity)
				*outTargetEntity = entt::null;
			return fallbackPos;
		}

		void MoveEntityToWorldPos(entt::registry& registry, entt::entity targetEnt, const glm::vec3& worldPos)
		{
			if (targetEnt == entt::null || !registry.valid(targetEnt) || !registry.all_of<TransformComponent>(targetEnt))
				return;
			auto& xf = registry.get<TransformComponent>(targetEnt);
			glm::mat4 parentWorld(1.0f);
			bool hasParent = false;
			if (const auto* hc = registry.try_get<HierarchyComponent>(targetEnt))
			{
				if (hc->Parent != entt::null && registry.valid(hc->Parent))
				{
					parentWorld = WorldMatrixOf(registry, hc->Parent);
					hasParent = true;
				}
			}
			const glm::vec3 localPos = hasParent
				? glm::vec3(glm::inverse(parentWorld) * glm::vec4(worldPos, 1.0f))
				: worldPos;
			xf.SetLocation(localPos);
			xf.RecalculateTransform();
			if (auto* wt = registry.try_get<WorldTransformComponent>(targetEnt))
				wt->Matrix = parentWorld * xf.GetLocalMatrix();
		}
	}

#include "WUI/Panels/ClothViewport.inl"
#include "WUI/Panels/DeformableViewport.inl"

	void ViewportPanel::OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost&)
	{
		ClothAuthoring::SyncPreviews(m_Host.GetActiveScene());
		if (rect.W <= 16.0f || rect.H <= 16.0f)
		{
			if (m_ClothStroke.Mode != ClothAuthoring::Tool::Select)
				ClothAuthoring::EndStroke(m_Host, m_ClothStroke);
			return;
		}
		const Wui::WuiTheme& theme = m_Host.Theme();
		m_Host.SetViewportRect(rect);

		if (!m_Root)
		{
			m_Root = std::make_shared<Wui::WuiBox>();
			m_Root->Direction = Wui::WuiDirection::Column;
			m_SceneImage = std::make_shared<Wui::WuiImage>();
			m_SceneImage->Uv = { 0, 1, 1, -1 };
			// Viewport scene texture fills panel area; floating controls do not reduce render resolution.
			m_Root->Add(m_SceneImage, { 0, 1e30f, 0, 1e30f, 1 });

			m_ToolPill = std::make_shared<Wui::WuiBox>();
			m_ToolPill->Direction = Wui::WuiDirection::Row;
			m_ToolPill->Gap = 4;
			m_ToolPill->AlignMain = Wui::WuiAlign::Center;
			m_ToolPill->AlignCross = Wui::WuiAlign::Center;
			for (int i = 0; i < 3; ++i)
			{
				auto button = std::make_shared<Wui::WuiImageButton>();
				button->Uv = { 0, 1, 1, -1 };
				button->SetId(Wui::HashId(kViewportToolIds[i]));
				m_ToolPill->Add(button, { 28, 28, 28, 28, 0 });
				m_Tools.push_back(button);
			}
		}

		auto& workspace = m_Host.WorkspaceViewportControls();
		const auto popupId = [&](const char* name) {
			return workspace.Id == "view" ? Wui::HashId(name) : Wui::HashId((workspace.Id + "/" + name).c_str());
		};
		const auto& pointer = ctx.Input();
		workspace.Activate = ctx.IsHovered(rect) &&
			(pointer.MouseClicked[0] || pointer.MouseClicked[1] || pointer.MouseClicked[2]);
		const bool play = m_Host.IsPlaying();
		const bool simulate = m_Host.IsSimulating();
		const bool paused = m_Host.IsPaused();
		const int icons[3] = {
			play ? 1 : 0,
			simulate ? 5 : 4,
			paused ? (simulate ? 7 : 3) : (simulate ? 6 : 2),
		};
		const bool dim[3] = { simulate, play, !play && !simulate };
		const std::string labels[3] = {
			play ? Wui::Tr("viewport.tool.stop_play", "Stop") : Wui::Tr("viewport.tool.play", "Play"),
			simulate ? Wui::Tr("viewport.tool.stop_simulate", "Stop Simulate")
				: Wui::Tr("viewport.tool.simulate", "Simulate"),
			paused ? Wui::Tr("viewport.tool.resume", "Resume") : Wui::Tr("viewport.tool.pause", "Pause"),
		};
		const std::string tooltips[3] = {
			Wui::Tr("viewport.tool.play.tooltip", "Play the scene (F5). Play again to stop."),
			Wui::Tr("viewport.tool.simulate.tooltip",
				"Simulate: run physics/animation without game scripts. Simulate again to stop."),
			Wui::Tr("viewport.tool.pause.tooltip", "Pause / resume the running scene."),
		};
		m_Tools[0]->OnClick = [this] { m_Host.TogglePlay(); };
		m_Tools[1]->OnClick = [this] { m_Host.ToggleSimulate(); };
		m_Tools[2]->OnClick = [this] { m_Host.TogglePause(); };
		for (int i = 0; i < 3; ++i)
		{
			m_Tools[i]->TextureId = m_Host.GetIconId(icons[i]);
			m_Tools[i]->Dim = dim[i];
			m_Tools[i]->Label = labels[i];
			m_Tools[i]->Tooltip = tooltips[i];
		}
		m_SceneImage->TextureId = m_Host.GetSceneTextureId();

		Wui::PanelBackground(ctx, rect, theme.WindowBg);
		Wui::LayoutWidgetTree(m_Root, rect);
		Wui::WuiPaintContext paint(ctx);
		// The first layout provides the size used to allocate the view's
		// render target. Until it is registered, keep the panel background.
		if (m_SceneImage->TextureId) m_Root->Paint(paint);

		const Wui::WuiRect sceneRect = m_SceneImage->Rect();
		RegisterReadonlyNode(Wui::HashId("viewport.surface"), "viewport",
			Wui::Tr("viewport.surface", "Viewport"),
			std::to_string(static_cast<int>(sceneRect.W)) + "x" + std::to_string(static_cast<int>(sceneRect.H)),
			sceneRect, Wui::Tr("viewport.surface.tooltip",
				"The rendered surface fills the whole panel; run controls and the view menu float above it."));

// ----------------------------------------------------------------------------
		ctx.PushOverlay();

				// Adaptive top-bar toolbar layout (3-tier responsive):
		// 1) Wide (W >= 880px): Single row [Left Island] --- [Center Play Controls] --- [Right Island]
		// 2) Medium (650px <= W < 880px): Top row [Left Island] --- [Right Island]; play controls on row 2
		// 3) Narrow (W < 650px): Multi-row layout to prevent clipping
		const bool isWideViewport = (sceneRect.W >= 880.0f);
		const bool isNarrowViewport = (sceneRect.W < 650.0f);

		const std::string controlLabel = play
			? (workspace.InputTarget ? (workspace.InputEnabled
				? Wui::Tr("viewport.play_input.release", "Release input")
				: Wui::Tr("viewport.play_input.idle", "Input paused"))
				: Wui::Tr("viewport.play_input.take", "Take input"))
			: (workspace.SelectionLinked ? Wui::Tr("viewport.selection.linked", "Linked")
				: Wui::Tr("viewport.selection.unlinked", "Local"));
		const std::string controlHint = play
			? (workspace.InputTarget
				? Wui::Tr("viewport.play_input.release_hint", "Release game input. Esc toggles pointer capture.")
				: Wui::Tr("viewport.play_input.take_hint", "Move the game camera, HUD and input to this viewport."))
			: (workspace.SelectionLinked
				? Wui::Tr("viewport.selection.unlink_hint", "Keep this selection independent from other viewports.")
				: Wui::Tr("viewport.selection.link_hint", "Rejoin the shared selection and use its current entity."));
		const float toolWidth = 112.0f;
		const float controlWidth = 4.0f * std::ceil((ctx.MeasureTextWidth(controlLabel, 15.0f) + 20.0f) / 4.0f);
		const bool wrapControl = sceneRect.W < toolWidth + controlWidth + 2.0f * kChromePad;
		const float pillW = toolWidth + (wrapControl ? 0.0f : controlWidth);
		const float pillY = isWideViewport
			? (sceneRect.Y + kChromePad)
			: (sceneRect.Y + kChromePad + kIslandH + 5.0f);
		const float pillX = isNarrowViewport
			? (sceneRect.X + kChromePad)
			: (sceneRect.X + (sceneRect.W - pillW) * 0.5f);
		const Wui::WuiRect pillRect { pillX, pillY, pillW, kPillH };

		const bool pillHovered = ctx.IsHovered(pillRect);
		Wui::Toolbar(ctx, pillRect, theme, kPillH * 0.5f,
			pillHovered ? 0.95f : (play || simulate ? 0.85f : 0.65f));
		Wui::LayoutWidgetTree(m_ToolPill, { pillX, pillY, toolWidth, kPillH });
		m_ToolPill->Paint(paint);
		ctx.RegisterOverlayRect(pillRect);
		const Wui::WuiRect controlRect {
			wrapControl ? pillX : pillX + toolWidth - 4.0f,
			wrapControl ? pillY + kPillH + 4.0f : pillY + (kPillH - 28.0f) * 0.5f,
			std::min(controlWidth, std::max(0.0f, sceneRect.W - 2.0f * kChromePad)), 28.0f };
		if (Wui::ActionButton(ctx, Wui::HashId(play ? "viewport.play_input" : "viewport.selection.link"),
			controlRect, controlLabel, theme, true, controlHint))
		{
			workspace.ToggleInput = play;
			workspace.ToggleLink = !play;
		}
		ctx.RegisterOverlayRect(controlRect);
		workspace.Toolbar = pillRect;
		workspace.InputButton = controlRect;

		const float pillLeftBound = isWideViewport ? (pillRect.X - 10.0f) : (sceneRect.X + sceneRect.W);
		const float pillRightBound = isWideViewport ? (pillRect.X + pillRect.W + 10.0f) : (sceneRect.X);

		// Left Island: View dropdown + Show dropdown + Mode dropdown + Transform Gizmo dropdown
		const World::ViewportProjection currentProj = m_Host.GetViewportProjection();
		const World::ViewportViewpoint currentVp = m_Host.GetViewportViewpoint();
		const bool isOrtho = (currentProj == World::ViewportProjection::Orthographic);
		const bool camera3D = !isOrtho;
		std::string vpShort = Wui::Tr("viewport.vp.free", "Free");
		switch (currentVp)
		{
		case World::ViewportViewpoint::Free:   vpShort = Wui::Tr("viewport.vp.free", "Free"); break;
		case World::ViewportViewpoint::Top:    vpShort = Wui::Tr("viewport.vp.top", "Top"); break;
		case World::ViewportViewpoint::Bottom: vpShort = Wui::Tr("viewport.vp.bottom", "Bottom"); break;
		case World::ViewportViewpoint::Front:  vpShort = Wui::Tr("viewport.vp.front", "Front"); break;
		case World::ViewportViewpoint::Back:   vpShort = Wui::Tr("viewport.vp.back", "Back"); break;
		case World::ViewportViewpoint::Right:  vpShort = Wui::Tr("viewport.vp.right", "Right"); break;
		case World::ViewportViewpoint::Left:   vpShort = Wui::Tr("viewport.vp.left", "Left"); break;
		}
		const std::string projStr = isOrtho ? Wui::Tr("viewport.view.proj_ortho", "Ortho") : Wui::Tr("viewport.view.proj_persp", "Perspective");
		const std::string cameraText = projStr + " · " + vpShort;
		const std::string viewLabel = projStr + " · " + vpShort + " ▼";
		const float viewButtonW = std::max(78.0f, ctx.MeasureTextWidth(viewLabel, 12.0f) + 14.0f);

		// Viewport show overlays toolbar menu
		const std::string showLabel = Wui::Tr("viewport.show.button", "Show") + " ▼";
		const float showBtnW = std::max(56.0f, ctx.MeasureTextWidth(showLabel, 12.0f) + 16.0f);

		// Viewport workflow mode dropdown
		const EditorToolMode currentToolMode = m_Host.GetEditorToolMode();
		std::string modeShort = Wui::Tr("viewport.mode.select_short", "Select");
		if (currentToolMode == EditorToolMode::Landscape)
			modeShort = Wui::Tr("viewport.mode.landscape_short", "Landscape");
		else if (currentToolMode == EditorToolMode::Foliage)
			modeShort = Wui::Tr("viewport.mode.foliage_short", "Foliage");
		else if (currentToolMode == EditorToolMode::PhysicsPainter)
			modeShort = Wui::Tr("viewport.mode.painter_short", "Paint");
		const std::string modeLabel = (sceneRect.W >= 760.0f) ? (Wui::Tr("viewport.mode.dropdown", "Mode") + ": " + modeShort + " ▼") : (modeShort + " ▼");
		const float modeBtnW = std::max(54.0f, ctx.MeasureTextWidth(modeLabel, 12.0f) + 16.0f);

		// Transform Gizmo mode dropdown
		const Wui::GizmoOperation activeGizmo = m_Host.GetGizmoOperation();
		std::string gizmoShort = Wui::Tr("viewport.gizmo.q_short", "Select (Q)");
		switch (activeGizmo)
		{
		case Wui::GizmoOperation::None:      gizmoShort = Wui::Tr("viewport.gizmo.q_short", "Select (Q)"); break;
		case Wui::GizmoOperation::Translate: gizmoShort = Wui::Tr("viewport.gizmo.w_short", "Translate (W)"); break;
		case Wui::GizmoOperation::Rotate:    gizmoShort = Wui::Tr("viewport.gizmo.e_short", "Rotate (E)"); break;
		case Wui::GizmoOperation::Scale:     gizmoShort = Wui::Tr("viewport.gizmo.r_short", "Scale (R)"); break;
		case Wui::GizmoOperation::Rect:      gizmoShort = Wui::Tr("viewport.gizmo.t_short", "Rect (T)"); break;
		}
		const std::string gizmoLabel = (sceneRect.W >= 760.0f) ? (Wui::Tr("viewport.gizmo.dropdown", "Tool") + ": " + gizmoShort + " ▼") : (gizmoShort + " ▼");
		const float gizmoBtnW = std::max(64.0f, ctx.MeasureTextWidth(gizmoLabel, 12.0f) + 16.0f);

		// Left island total width calculation
		Wui::WuiRect viewButton { sceneRect.X + kChromePad, sceneRect.Y + kChromePad + 4.0f, 0.0f, 0.0f };
		Wui::WuiRect showButton { sceneRect.X + kChromePad, sceneRect.Y + kChromePad + 4.0f, 0.0f, 0.0f };
		Wui::WuiRect modeButton { sceneRect.X + kChromePad, sceneRect.Y + kChromePad + 4.0f, 0.0f, 0.0f };
		Wui::WuiRect gizmoButton { sceneRect.X + kChromePad, sceneRect.Y + kChromePad + 4.0f, 0.0f, 0.0f };
		Wui::WuiRect leftIslandRect { sceneRect.X + kChromePad, sceneRect.Y + kChromePad, 0.0f, 0.0f };
		if (!play)
		{
			const float fullLeftIslandW = 4.0f + viewButtonW + 3.0f + showBtnW + 3.0f + 8.0f + 3.0f + modeBtnW + 3.0f + 8.0f + 3.0f + gizmoBtnW + 4.0f;
			const float leftIslandX = sceneRect.X + kChromePad;
			const float leftIslandY = sceneRect.Y + kChromePad;
			const float maxAllowedRight = isWideViewport ? (pillLeftBound - 6.0f) : (sceneRect.X + sceneRect.W - kChromePad);

			// Pre-evaluate exactly which buttons and separators can fit within allowed space
			float simX = leftIslandX + 4.0f + viewButtonW; // viewButton is always placed
			const bool canShow = (simX + 3.0f + showBtnW + 4.0f <= maxAllowedRight);
			if (canShow)
				simX += 3.0f + showBtnW;

			const bool canMode = (simX + 3.0f + 8.0f + 3.0f + modeBtnW + 4.0f <= maxAllowedRight);
			if (canMode)
				simX += 3.0f + 8.0f + 3.0f + modeBtnW;

			const bool canGizmo = canMode && (simX + 3.0f + 8.0f + 3.0f + gizmoBtnW + 4.0f <= maxAllowedRight);
			if (canGizmo)
				simX += 3.0f + 8.0f + 3.0f + gizmoBtnW;

			const float actualLeftIslandW = simX + 4.0f - leftIslandX;

			leftIslandRect = { leftIslandX, leftIslandY, actualLeftIslandW, kIslandH };
			Wui::Toolbar(ctx, leftIslandRect, theme, 6.0f, 0.85f);
			ctx.RegisterOverlayRect(leftIslandRect);

			const float leftBtnY = leftIslandRect.Y + 4.0f;
			viewButton = { leftIslandRect.X + 4.0f, leftBtnY, viewButtonW, kBtnH };
			const std::string viewHint = Wui::Tr("viewport.view.hint",
				"Camera view settings: projection (perspective/orthographic), orientation, rotation lock, and view reset.");
			Wui::Tooltip(ctx, viewButton, viewHint);
			if (Wui::DropdownButton(ctx, Wui::HashId("viewport.view"), viewButton, viewLabel, theme, ctx.IsPopupOpen(popupId("viewport.view.popup")), 12.0f))
			{
				if (ctx.IsPopupOpen(popupId("viewport.view.popup")))
				{
					ctx.ClosePopup(popupId("viewport.view.popup"));
				}
				else
				{
					ctx.ClosePopup(popupId("viewport.show.popup"));
					ctx.ClosePopup(popupId("viewport.mode.popup"));
					ctx.ClosePopup(popupId("viewport.gizmo.popup"));
					ctx.OpenPopup(popupId("viewport.view.popup"));
				}
			}
			RegisterReadonlyNode(Wui::HashId("viewport.camera.mode"), "text", cameraText,
				camera3D ? "3d" : "2d", viewButton,
				Wui::Tr("viewport.camera.hint", "Viewport view mode — switch in the View menu (top-left)."));
			ctx.RegisterOverlayRect(viewButton);

			float leftCursor = viewButton.X + viewButton.W + 3.0f;

			// Show overlays dropdown menu
			if (canShow)
			{
				showButton = { leftCursor, leftBtnY, showBtnW, kBtnH };
				const std::string showHint = Wui::Tr("viewport.show.hint",
					": ,,,,CSM ,3D .");
				Wui::Tooltip(ctx, showButton, showHint);
				if (Wui::DropdownButton(ctx, Wui::HashId("viewport.show"), showButton, showLabel, theme, ctx.IsPopupOpen(popupId("viewport.show.popup")), 12.0f))
				{
					if (ctx.IsPopupOpen(popupId("viewport.show.popup")))
					{
						ctx.ClosePopup(popupId("viewport.show.popup"));
						m_ActiveViewSubmenu.clear();
					}
					else
					{
						ctx.ClosePopup(popupId("viewport.view.popup"));
						ctx.ClosePopup(popupId("viewport.mode.popup"));
						ctx.ClosePopup(popupId("viewport.gizmo.popup"));
						ctx.OpenPopup(popupId("viewport.show.popup"));
					}
				}
				ctx.RegisterOverlayRect(showButton);
				leftCursor += showBtnW + 3.0f;
			}

			// Mode dropdown button (Select / Landscape / Foliage / Paint)
			if (canMode)
			{
				const Wui::WuiRect sepRect { leftCursor, leftIslandRect.Y, 8.0f, kIslandH };
				Wui::ToolbarSeparator(ctx, sepRect, theme);
				leftCursor += 8.0f + 3.0f;

				modeButton = { leftCursor, leftBtnY, modeBtnW, kBtnH };
				Wui::Tooltip(ctx, modeButton, Wui::Tr("viewport.mode.hint",
					"Viewport mode (Select & Transform [Shift+1] / Terrain Sculpt [Shift+2] / Foliage Scatter [Shift+3])"));
				if (Wui::DropdownButton(ctx, Wui::HashId("viewport.mode.dropdown_btn"), modeButton, modeLabel, theme, ctx.IsPopupOpen(popupId("viewport.mode.popup")) || currentToolMode != EditorToolMode::Select, 12.0f))
				{
					if (ctx.IsPopupOpen(popupId("viewport.mode.popup")))
					{
						ctx.ClosePopup(popupId("viewport.mode.popup"));
					}
					else
					{
						ctx.ClosePopup(popupId("viewport.view.popup"));
						ctx.ClosePopup(popupId("viewport.show.popup"));
						ctx.ClosePopup(popupId("viewport.gizmo.popup"));
						ctx.OpenPopup(popupId("viewport.mode.popup"));
					}
				}
				ctx.RegisterOverlayRect(modeButton);
				leftCursor += modeBtnW + 3.0f;
			}

			// Transform tool dropdown button (Translate / Rotate / Scale / Rect)
			if (canGizmo)
			{
				const Wui::WuiRect sepRect { leftCursor, leftIslandRect.Y, 8.0f, kIslandH };
				Wui::ToolbarSeparator(ctx, sepRect, theme);
				leftCursor += 8.0f + 3.0f;

				gizmoButton = { leftCursor, leftBtnY, gizmoBtnW, kBtnH };
				Wui::Tooltip(ctx, gizmoButton, Wui::Tr("viewport.gizmo.hint",
					"Transform tools (Select [Q] / Move [W] / Rotate [E] / Scale [R] / 2D Rect [T])"));
				if (Wui::DropdownButton(ctx, Wui::HashId("viewport.gizmo.dropdown_btn"), gizmoButton, gizmoLabel, theme, ctx.IsPopupOpen(popupId("viewport.gizmo.popup")) || activeGizmo != Wui::GizmoOperation::None, 12.0f))
				{
					if (ctx.IsPopupOpen(popupId("viewport.gizmo.popup")))
					{
						ctx.ClosePopup(popupId("viewport.gizmo.popup"));
					}
					else
					{
						ctx.ClosePopup(popupId("viewport.view.popup"));
						ctx.ClosePopup(popupId("viewport.show.popup"));
						ctx.ClosePopup(popupId("viewport.mode.popup"));
						ctx.OpenPopup(popupId("viewport.gizmo.popup"));
					}
				}
				ctx.RegisterOverlayRect(gizmoButton);
				leftCursor += gizmoBtnW + 3.0f;
			}
		}

		// Right Island: Filter, Data Layers, Snapping/Alignment, and Mode Badge
		SelectionFilter& selFilter = m_Host.GetSelectionFilter();
		size_t selectableLayersCount = 0;
		size_t lockedLayersCount = 0;
		const uint32_t allFilterLayers[] = {
			Layer_Actor, Layer_Light, Layer_Trigger, Layer_Collider,
			Layer_Decor, Layer_Background, Layer_UI
		};
		constexpr size_t kTotalFilterLayers = 7;
		for (uint32_t mask : allFilterLayers)
		{
			if (selFilter.IsLayerSelectable(mask) && !selFilter.IsLayerLocked(mask))
				selectableLayersCount++;
			if (selFilter.IsLayerLocked(mask))
				lockedLayersCount++;
		}

		char filterBtnLabel[64] = {};
		std::snprintf(filterBtnLabel, sizeof(filterBtnLabel), "%s: %zu/%zu ▼",
			Wui::Tr("viewport.filter.dropdown", "Filter").c_str(), selectableLayersCount, kTotalFilterLayers);
		const float filterBtnW = std::max(68.0f, ctx.MeasureTextWidth(filterBtnLabel, 12.0f) + 16.0f);

		const std::vector<Level::DataLayerDefinition>& dataLayers = m_Host.GetLevelDataLayers();
		const uint32_t activeLayers = m_Host.GetActiveDataLayers();
		const bool hasDataLayers = !dataLayers.empty();
		size_t activeCount = 0;
		if (hasDataLayers)
		{
			for (const auto& layer : dataLayers)
			{
				if (!layer.Name.empty() && (layer.LayerMask & activeLayers) != 0)
					activeCount++;
			}
		}
		char layersLabel[64] = {};
		if (hasDataLayers)
		{
			std::snprintf(layersLabel, sizeof(layersLabel), "%s: %zu/%zu ▼",
				Wui::Tr("viewport.layers.dropdown", "Layers").c_str(), activeCount, dataLayers.size());
		}
		else
		{
			std::snprintf(layersLabel, sizeof(layersLabel), "%s ▼",
				Wui::Tr("viewport.layers.dropdown", "Layers").c_str());
		}
		const float layersBtnW = std::max(56.0f, ctx.MeasureTextWidth(layersLabel, 12.0f) + 16.0f);

		const std::string snapLabel = (sceneRect.W >= 760.0f) ? (Wui::Tr("viewport.snap.dropdown", "Snapping & Alignment") + " ▼") : (Wui::Tr("viewport.snap.short", "Snap") + " ▼");
		const float snapBtnW = std::max(56.0f, ctx.MeasureTextWidth(snapLabel, 12.0f) + 16.0f);

		const char* const modeKey = simulate ? (paused ? "paused" : "simulate")
			: (play ? (paused ? "paused" : "play") : "edit");
		const std::string modeText = paused ? Wui::Tr("viewport.mode.paused", "Paused")
			: (simulate ? Wui::Tr("viewport.mode.simulate", "Simulating")
				: (play ? Wui::Tr("viewport.mode.play", "Playing")
					: Wui::Tr("viewport.mode.edit", "Edit Mode")));
		const Wui::WuiColor modeColor = paused ? theme.Warning
			: (simulate ? theme.Accent : (play ? theme.Success : theme.TextDisabled));
		const float modeWidth = ctx.MeasureTextWidth(modeText, 11.5f) + 18.0f;

		const float maxRightSpace = isWideViewport
			? std::max(0.0f, (sceneRect.X + sceneRect.W - kChromePad) - (pillRightBound + 6.0f))
			: std::max(0.0f, sceneRect.W - kChromePad * 2.0f - (isNarrowViewport ? pillW + 8.0f : 0.0f));

		// Pre-evaluate right island elements that fit
		float rightSimW = 4.0f + filterBtnW; // filterBtn always fits first
		const bool canLayers = (rightSimW + 3.0f + 8.0f + 3.0f + layersBtnW + 4.0f <= maxRightSpace);
		if (canLayers)
			rightSimW += 3.0f + 8.0f + 3.0f + layersBtnW;

		const bool canSnap = canLayers && (rightSimW + 3.0f + 8.0f + 3.0f + snapBtnW + 4.0f <= maxRightSpace);
		if (canSnap)
			rightSimW += 3.0f + 8.0f + 3.0f + snapBtnW;

		const bool canBadge = (rightSimW + 3.0f + (canSnap || canLayers ? (8.0f + 3.0f) : 0.0f) + modeWidth + 4.0f <= maxRightSpace);
		if (canBadge)
			rightSimW += 3.0f + (canSnap || canLayers ? (8.0f + 3.0f) : 0.0f) + modeWidth;

		rightSimW += 4.0f; // right padding
		const float rightIslandW = rightSimW;
		const float rightIslandX = sceneRect.X + sceneRect.W - kChromePad - rightIslandW;

		const float rightIslandY = isNarrowViewport
			? (maxRightSpace < rightIslandW ? controlRect.Y + controlRect.H + 8.0f : pillY)
			: (sceneRect.Y + kChromePad);
		Wui::WuiRect rightIslandRect { rightIslandX, rightIslandY, rightIslandW, kIslandH };
		if (!play)
		{
			Wui::Toolbar(ctx, rightIslandRect, theme, 6.0f, 0.85f);
			ctx.RegisterOverlayRect(rightIslandRect);
		}

		float rightCursor = rightIslandRect.X + 4.0f;
		const float rightBtnY = rightIslandRect.Y + 4.0f;

		// Block 1: Selection Filter dropdown
		Wui::WuiRect filterBtnRect {};
		if (!play)
		{
			filterBtnRect = { rightCursor, rightBtnY, filterBtnW, kBtnH };
			Wui::Tooltip(ctx, filterBtnRect, Wui::Tr("viewport.filter.hint",
				"Selection filter: controls which entity layers can be picked in the viewport. Click to expand."));
			auto filterTheme = theme;
			if (selectableLayersCount < kTotalFilterLayers || lockedLayersCount > 0)
				filterTheme.Border = theme.Warning;

			if (Wui::DropdownButton(ctx, Wui::HashId("viewport.filter_dropdown"), filterBtnRect, filterBtnLabel, filterTheme, ctx.IsPopupOpen(popupId("viewport.filter.popup")), 12.0f))
			{
				if (ctx.IsPopupOpen(popupId("viewport.filter.popup")))
					ctx.ClosePopup(popupId("viewport.filter.popup"));
				else
				{
					ctx.ClosePopup(popupId("viewport.layers.popup"));
					ctx.ClosePopup(popupId("viewport.snap.popup"));
					ctx.OpenPopup(popupId("viewport.filter.popup"));
				}
			}
			ctx.RegisterOverlayRect(filterBtnRect);
			rightCursor += filterBtnW + 3.0f;
		}

		// Block 2: Level Data Layers dropdown
		Wui::WuiRect layersBtnRect {};
		if (!play && canLayers)
		{
			const Wui::WuiRect sepRect { rightCursor, rightIslandRect.Y, 8.0f, kIslandH };
			Wui::ToolbarSeparator(ctx, sepRect, theme);
			rightCursor += 8.0f + 3.0f;

			layersBtnRect = { rightCursor, rightBtnY, layersBtnW, kBtnH };
			Wui::Tooltip(ctx, layersBtnRect, Wui::Tr("viewport.layers.hint", "Manage level data-layer streaming and visibility."));
			if (Wui::DropdownButton(ctx, Wui::HashId("viewport.layers_dropdown"), layersBtnRect, layersLabel, theme, ctx.IsPopupOpen(popupId("viewport.layers.popup")), 12.0f))
			{
				if (ctx.IsPopupOpen(popupId("viewport.layers.popup")))
					ctx.ClosePopup(popupId("viewport.layers.popup"));
				else
				{
					ctx.ClosePopup(popupId("viewport.filter.popup"));
					ctx.ClosePopup(popupId("viewport.snap.popup"));
					ctx.OpenPopup(popupId("viewport.layers.popup"));
				}
			}
			ctx.RegisterOverlayRect(layersBtnRect);
			rightCursor += layersBtnW + 3.0f;
		}

		// Block 3: Snapping & Reference Alignment dropdown
		Wui::WuiRect snapBtnRect {};
		if (!play && canSnap)
		{
			const Wui::WuiRect sepRect { rightCursor, rightIslandRect.Y, 8.0f, kIslandH };
			Wui::ToolbarSeparator(ctx, sepRect, theme);
			rightCursor += 8.0f + 3.0f;

			snapBtnRect = { rightCursor, rightBtnY, snapBtnW, kBtnH };
			Wui::Tooltip(ctx, snapBtnRect, Wui::Tr("viewport.snap.hint",
				": ,,2D,CSM."));
			const bool isSnapActive = m_Host.IsPixelSnapEnabled() || IsWorldPartitionVisible() ||
				m_Host.Is2DMode() || m_Cascades.value_or(World::Renderer3D::IsCascadeDebugVisualization()) ||
				IsMeshletClustersVisible() ||
				ctx.IsPopupOpen(popupId("viewport.snap.popup"));
			if (Wui::DropdownButton(ctx, Wui::HashId("viewport.snap.dropdown_btn"), snapBtnRect, snapLabel, theme, isSnapActive, 12.0f))
			{
				if (ctx.IsPopupOpen(popupId("viewport.snap.popup")))
					ctx.ClosePopup(popupId("viewport.snap.popup"));
				else
				{
					ctx.ClosePopup(popupId("viewport.filter.popup"));
					ctx.ClosePopup(popupId("viewport.layers.popup"));
					ctx.OpenPopup(popupId("viewport.snap.popup"));
				}
			}
			ctx.RegisterOverlayRect(snapBtnRect);
			rightCursor += snapBtnW + 3.0f;
		}

		// Block 4: Viewport state badge
		if (!play && canBadge)
		{
			if (canSnap || canLayers)
			{
				const Wui::WuiRect sepRect { rightCursor, rightIslandRect.Y, 8.0f, kIslandH };
				Wui::ToolbarSeparator(ctx, sepRect, theme);
				rightCursor += 8.0f + 3.0f;
			}
			const Wui::WuiRect modeRect { rightCursor, rightBtnY, modeWidth, kBtnH };
			Wui::WuiColor modeFill = modeColor;
			modeFill.A = modeKey[0] == 'e' ? 0.12f : 0.22f;
			Wui::Badge(ctx, modeRect, modeText, modeFill, modeColor, theme, 11.5f, true, 4.0f);
			RegisterReadonlyNode(Wui::HashId("viewport.mode"), "text", modeText, modeKey, modeRect);
			ctx.RegisterOverlayRect(modeRect);
		}

		// Character Pose / IK Rig Context Floating Bar
		const Ref<Scene> rigScene = m_Host.GetActiveScene();
		Entity rigSelected = m_Host.GetSelectedEntity();
		const entt::entity rigHandle = (rigSelected.IsValid() && rigScene && rigSelected.GetScene() == rigScene.get())
			? static_cast<entt::entity>(rigSelected) : entt::null;
		if (rigScene.get() != m_PoseRigScenePtr)
		{
			for (const uint32_t prevId : m_PoseOverrideEntities)
				AnimationSystem::SetEditorPoseOverride(static_cast<entt::entity>(prevId), false);
			m_PoseOverrideEntities.clear();
			m_PoseRigScenePtr = rigScene.get();
			m_PoseRigEntityId = 0xFFFFFFFFu;
			m_PoseRigSelectedBone = -1;
			m_PoseBoneOffsets.clear();
			m_PoseWrittenMatrixHash.clear();
			m_PoseBaseCache.clear();
		}
		if (play || simulate)
		{
			for (const uint32_t prevId : m_PoseOverrideEntities)
				AnimationSystem::SetEditorPoseOverride(static_cast<entt::entity>(prevId), false);
			m_PoseOverrideEntities.clear();
			m_PoseWrittenMatrixHash.clear();
		}
		const uint32_t rigHandleRaw = (rigHandle != entt::null) ? static_cast<uint32_t>(rigHandle) : 0xFFFFFFFFu;
		if (rigHandleRaw != m_PoseRigEntityId)
		{
			if (m_PoseRigEntityId != 0xFFFFFFFFu)
			{
				if (m_PoseOverrideEntities.erase(m_PoseRigEntityId) > 0u)
					AnimationSystem::SetEditorPoseOverride(static_cast<entt::entity>(m_PoseRigEntityId), false);
				m_PoseWrittenMatrixHash.erase(m_PoseRigEntityId);
			}
			m_PoseRigEntityId = rigHandleRaw;
			m_PoseRigSelectedBone = -1;
			if (rigHandle != entt::null && rigScene)
			{
				const entt::registry& rReg = static_cast<const Scene*>(rigScene.get())->GetRegistry();
				if (rReg.any_of<FabrikIkComponent>(rigHandle))
					m_PoseRigTarget = PoseRigTargetMode::FabrikTarget;
				else if (rReg.any_of<AimIkComponent>(rigHandle))
					m_PoseRigTarget = PoseRigTargetMode::AimTarget;
				else
					m_PoseRigTarget = PoseRigTargetMode::BoneNode;
			}
		}

		bool rigHasSkinned = false;
		bool rigHasFabrik = false;
		bool rigHasAim = false;
		PoseRigModelInfo rigModelInfo;
		std::vector<glm::mat4> rigNodeModel;
		glm::mat4 rigMeshWorld(1.0f);
		glm::mat4 rigEntityWorld(1.0f);
		if (rigHandle != entt::null && rigScene)
		{
			const entt::registry& rReg = static_cast<const Scene*>(rigScene.get())->GetRegistry();
			rigHasSkinned = rReg.any_of<SkinnedMeshRendererComponent>(rigHandle);
			rigHasFabrik = rReg.any_of<FabrikIkComponent>(rigHandle);
			rigHasAim = rReg.any_of<AimIkComponent>(rigHandle);
			rigEntityWorld = WorldMatrixOf(rReg, rigHandle);
			if (rigHasSkinned)
			{
				rigModelInfo = ResolvePoseRigModel(rReg, rigHandle);
				if (rigModelInfo.Model)
				{
					const size_t nNodes = rigModelInfo.Model->Nodes.size();
					if (m_PoseRigSelectedBone < 0 || static_cast<size_t>(m_PoseRigSelectedBone) >= nNodes)
						m_PoseRigSelectedBone = PickDefaultPoseRigBone(*rigModelInfo.Model, rigModelInfo.SelectableBones);
					auto& baseTrs = m_PoseBaseCache[rigHandleRaw];
					auto& entOffsets = m_PoseBoneOffsets[rigHandleRaw];
					uint64_t& writtenHash = m_PoseWrittenMatrixHash[rigHandleRaw];
					static const std::unordered_map<int32_t, glm::quat> kEmptyOffsets;
					const auto& activeOffsets = (play || simulate) ? kEmptyOffsets : entOffsets;
					const bool applyIk = !play && !simulate && m_PoseRigMode && (rigHasFabrik || rigHasAim);
					SyncPoseRigMatrices(*rigScene, rigHandle, *rigModelInfo.Model, rigModelInfo.SkinIndex,
						baseTrs.Translations, baseTrs.Rotations, baseTrs.Scales,
						activeOffsets, writtenHash, applyIk, rigEntityWorld, rigNodeModel, rigMeshWorld, &m_PoseOverrideEntities);
					if (!applyIk && activeOffsets.empty() && m_PoseOverrideEntities.erase(rigHandleRaw) > 0u)
					{
						AnimationSystem::SetEditorPoseOverride(rigHandle, false);
						writtenHash = 0ull;
					}
				}
			}
		}

		const bool showPoseRigBar = !play && !simulate && m_Host.GetEditorToolMode() == EditorToolMode::Select
			&& rigHandle != entt::null && (rigHasSkinned || rigHasFabrik || rigHasAim);
		PoseRigTargetMode activePoseTarget = m_PoseRigTarget;
		if (activePoseTarget == PoseRigTargetMode::FabrikTarget && !rigHasFabrik)
			activePoseTarget = rigHasAim ? PoseRigTargetMode::AimTarget : PoseRigTargetMode::BoneNode;
		else if (activePoseTarget == PoseRigTargetMode::AimTarget && !rigHasAim)
			activePoseTarget = rigHasFabrik ? PoseRigTargetMode::FabrikTarget : PoseRigTargetMode::BoneNode;
		else if (activePoseTarget == PoseRigTargetMode::BoneNode && !rigHasSkinned)
			activePoseTarget = rigHasFabrik ? PoseRigTargetMode::FabrikTarget : PoseRigTargetMode::AimTarget;
		const bool poseRigManipActive = showPoseRigBar && m_PoseRigMode && m_Host.HasRenderedScene()
			&& ((activePoseTarget == PoseRigTargetMode::FabrikTarget && rigHasFabrik)
				|| (activePoseTarget == PoseRigTargetMode::AimTarget && rigHasAim)
				|| (activePoseTarget == PoseRigTargetMode::BoneNode && rigModelInfo.Model && m_PoseRigSelectedBone >= 0));

		Wui::WuiRect poseRigTargetBtn {};
		Wui::WuiRect poseRigBoneBtn {};
		Wui::WuiRect poseRigIslandRect {};
		if (showPoseRigBar)
		{
			const std::string rigToggleLbl = Wui::Tr("viewport.pose_rig.toggle", "Pose Rig");
			const float rigToggleW = std::max(64.0f, ctx.MeasureTextWidth(rigToggleLbl, 12.0f) + 16.0f);

			std::string rigTargetShort = Wui::Tr("viewport.pose_rig.target.bone", "Bone Node");
			if (activePoseTarget == PoseRigTargetMode::FabrikTarget)
				rigTargetShort = Wui::Tr("viewport.pose_rig.target.fabrik", "FABRIK Target");
			else if (activePoseTarget == PoseRigTargetMode::AimTarget)
				rigTargetShort = Wui::Tr("viewport.pose_rig.target.aim", "AimIK Target");
			const std::string rigTargetLbl = rigTargetShort + " ▼";
			const float rigTargetW = std::max(72.0f, ctx.MeasureTextWidth(rigTargetLbl, 12.0f) + 16.0f);

			const bool showBoneControls = (activePoseTarget == PoseRigTargetMode::BoneNode)
				&& rigModelInfo.Model && !rigModelInfo.SelectableBones.empty();
			std::string boneDropLbl = "Bone ▼";
			if (showBoneControls && m_PoseRigSelectedBone >= 0
				&& static_cast<size_t>(m_PoseRigSelectedBone) < rigModelInfo.Model->Nodes.size())
			{
				const std::string& bName = rigModelInfo.Model->Nodes[static_cast<size_t>(m_PoseRigSelectedBone)].Name;
				const std::string shownName = Wui::EllipsizeMiddleToWidth(ctx,
					"#" + std::to_string(m_PoseRigSelectedBone) + " " + (bName.empty() ? std::string("Bone") : bName),
					128.0f, 12.0f);
				boneDropLbl = shownName + " ▼";
			}
			const float prevNextW = 22.0f;
			const float boneDropW = showBoneControls ? std::clamp(ctx.MeasureTextWidth(boneDropLbl, 12.0f) + 16.0f, 76.0f, 168.0f) : 0.0f;

			const auto offIt = m_PoseBoneOffsets.find(rigHandleRaw);
			const bool hasPoseOffsets = (offIt != m_PoseBoneOffsets.end() && !offIt->second.empty());
			const std::string resetPoseLbl = Wui::Tr("viewport.pose_rig.reset", "Reset Pose");
			const float resetPoseW = hasPoseOffsets ? std::max(64.0f, ctx.MeasureTextWidth(resetPoseLbl, 12.0f) + 16.0f) : 0.0f;

			const std::string keyPoseLbl = Wui::Tr("viewport.pose_rig.key_pose", "Key Pose");
			const float keyPoseW = std::max(64.0f, ctx.MeasureTextWidth(keyPoseLbl, 12.0f) + 16.0f);

			float rigW = 4.0f + rigToggleW + 3.0f + 8.0f + 3.0f + rigTargetW + 3.0f + 8.0f + 3.0f + keyPoseW + 4.0f;
			const bool fitBoneBlock = showBoneControls && (rigW + 3.0f + 8.0f + 3.0f + prevNextW * 2.0f + boneDropW + 6.0f <= sceneRect.W - kChromePad * 2.0f);
			if (fitBoneBlock)
				rigW += 3.0f + 8.0f + 3.0f + prevNextW * 2.0f + boneDropW + 6.0f;
			const bool fitResetBtn = hasPoseOffsets && (rigW + 3.0f + resetPoseW <= sceneRect.W - kChromePad * 2.0f);
			if (fitResetBtn)
				rigW += 3.0f + resetPoseW;
			rigW = std::min(rigW, std::max(120.0f, sceneRect.W - kChromePad * 2.0f));

			const bool preBannerVis = m_Host.ExternalSceneChanged() && !play && !simulate;
			const float topBarBottom = std::max(pillRect.Y + pillRect.H,
				std::max(leftIslandRect.Y + leftIslandRect.H, rightIslandRect.Y + rightIslandRect.H));
			float rigY = topBarBottom + 6.0f;
			if (preBannerVis)
				rigY = std::max(rigY, sceneRect.Y + 10.0f + 26.0f + 6.0f);
			const float rigX = std::max(sceneRect.X + kChromePad, sceneRect.X + (sceneRect.W - rigW) * 0.5f);

			poseRigIslandRect = { rigX, rigY, rigW, kIslandH };
			Wui::Toolbar(ctx, poseRigIslandRect, theme, 6.0f, 0.88f);
			ctx.RegisterOverlayRect(poseRigIslandRect);

			float rigCur = rigX + 4.0f;
			const float rigBtnY = rigY + 4.0f;

			const Wui::WuiRect toggleRect { rigCur, rigBtnY, rigToggleW, kBtnH };
			Wui::Tooltip(ctx, toggleRect, Wui::Tr("viewport.pose_rig.toggle.tip",
				"Toggle 3D Skeleton / IK Pose Rig Mode: drag bone rotation or IK target gizmos directly in the viewport (suppresses root Transform gizmo)."));
			Wui::WuiButtonStyle rigToggleStyle;
			rigToggleStyle.FontSize = 12.0f;
			rigToggleStyle.PaddingX = 8.0f;
			if (m_PoseRigMode)
			{
				rigToggleStyle.Bold = true;
				rigToggleStyle.Colors[static_cast<size_t>(Wui::WuiButtonStyle::State::Normal)] = { theme.Accent, theme.Accent, theme.WindowBg };
				rigToggleStyle.Colors[static_cast<size_t>(Wui::WuiButtonStyle::State::Hover)] = { theme.Accent, theme.TextBright, theme.WindowBg };
				rigToggleStyle.Colors[static_cast<size_t>(Wui::WuiButtonStyle::State::Pressed)] = { theme.Accent, theme.TextBright, theme.WindowBg };
			}
			if (Wui::Button(ctx, Wui::HashId("viewport.pose_rig.toggle"), toggleRect, rigToggleLbl, theme, &rigToggleStyle))
			{
				m_PoseRigMode = !m_PoseRigMode;
				if (!m_PoseRigMode)
				{
					ctx.ClosePopup(popupId("viewport.pose_rig.target_popup"));
					ctx.ClosePopup(popupId("viewport.pose_rig.bone_popup"));
					if (rigHandle != entt::null && !hasPoseOffsets && m_PoseOverrideEntities.erase(rigHandleRaw) > 0u)
					{
						AnimationSystem::SetEditorPoseOverride(rigHandle, false);
						m_PoseWrittenMatrixHash.erase(rigHandleRaw);
					}
				}
			}
			ctx.RegisterOverlayRect(toggleRect);
			rigCur += rigToggleW + 3.0f;

			Wui::ToolbarSeparator(ctx, { rigCur, rigY, 8.0f, kIslandH }, theme);
			rigCur += 8.0f + 3.0f;

			poseRigTargetBtn = { rigCur, rigBtnY, rigTargetW, kBtnH };
			Wui::Tooltip(ctx, poseRigTargetBtn, Wui::Tr("viewport.pose_rig.target.tip",
				"Select Pose Rig manipulation target: FABRIK End-Effector Target, AimIK Look-At Target, or Character Skeleton Bone."));
			if (Wui::DropdownButton(ctx, Wui::HashId("viewport.pose_rig.target_btn"), poseRigTargetBtn, rigTargetLbl, theme,
				ctx.IsPopupOpen(popupId("viewport.pose_rig.target_popup")), 12.0f))
			{
				const Wui::WuiId tpId = popupId("viewport.pose_rig.target_popup");
				if (ctx.IsPopupOpen(tpId))
					ctx.ClosePopup(tpId);
				else
				{
					ctx.ClosePopup(popupId("viewport.view.popup"));
					ctx.ClosePopup(popupId("viewport.show.popup"));
					ctx.ClosePopup(popupId("viewport.mode.popup"));
					ctx.ClosePopup(popupId("viewport.gizmo.popup"));
					ctx.ClosePopup(popupId("viewport.pose_rig.bone_popup"));
					ctx.OpenPopup(tpId);
				}
			}
			ctx.RegisterOverlayRect(poseRigTargetBtn);
			rigCur += rigTargetW + 3.0f;

			if (fitBoneBlock)
			{
				Wui::ToolbarSeparator(ctx, { rigCur, rigY, 8.0f, kIslandH }, theme);
				rigCur += 8.0f + 3.0f;

				Wui::WuiButtonStyle stepStyle;
				stepStyle.FontSize = 12.0f;
				stepStyle.PaddingX = 6.0f;

				const auto& bones = rigModelInfo.SelectableBones;
				auto findBonePos = [&]() -> size_t
				{
					for (size_t i = 0; i < bones.size(); ++i)
						if (bones[i] == m_PoseRigSelectedBone) return i;
					return 0;
				};

				const Wui::WuiRect prevRect { rigCur, rigBtnY, prevNextW, kBtnH };
				Wui::Tooltip(ctx, prevRect, Wui::Tr("viewport.pose_rig.prev_bone.tip", "Select previous skeleton bone"));
				if (Wui::Button(ctx, Wui::HashId("viewport.pose_rig.prev_bone"), prevRect, "<", theme, &stepStyle))
				{
					const size_t pos = findBonePos();
					m_PoseRigSelectedBone = bones[(pos + bones.size() - 1) % bones.size()];
				}
				ctx.RegisterOverlayRect(prevRect);
				rigCur += prevNextW + 3.0f;

				poseRigBoneBtn = { rigCur, rigBtnY, boneDropW, kBtnH };
				Wui::Tooltip(ctx, poseRigBoneBtn, Wui::Tr("viewport.pose_rig.bone_btn.tip",
					"Pick active skeleton bone (or click a joint sphere directly in the 3D viewport)."));
				if (Wui::DropdownButton(ctx, Wui::HashId("viewport.pose_rig.bone_btn"), poseRigBoneBtn, boneDropLbl, theme,
					ctx.IsPopupOpen(popupId("viewport.pose_rig.bone_popup")), 12.0f))
				{
					const Wui::WuiId bpId = popupId("viewport.pose_rig.bone_popup");
					if (ctx.IsPopupOpen(bpId))
						ctx.ClosePopup(bpId);
					else
					{
						ctx.ClosePopup(popupId("viewport.pose_rig.target_popup"));
						ctx.OpenPopup(bpId);
					}
				}
				ctx.RegisterOverlayRect(poseRigBoneBtn);
				rigCur += boneDropW + 3.0f;

				const Wui::WuiRect nextRect { rigCur, rigBtnY, prevNextW, kBtnH };
				Wui::Tooltip(ctx, nextRect, Wui::Tr("viewport.pose_rig.next_bone.tip", "Select next skeleton bone"));
				if (Wui::Button(ctx, Wui::HashId("viewport.pose_rig.next_bone"), nextRect, ">", theme, &stepStyle))
				{
					const size_t pos = findBonePos();
					m_PoseRigSelectedBone = bones[(pos + 1) % bones.size()];
				}
				ctx.RegisterOverlayRect(nextRect);
				rigCur += prevNextW + 3.0f;
			}

			if (fitResetBtn)
			{
				const Wui::WuiRect resetRect { rigCur, rigBtnY, resetPoseW, kBtnH };
				Wui::Tooltip(ctx, resetRect, Wui::Tr("viewport.pose_rig.reset.tip",
					"Clear viewport manual bone rotation offsets and restore base pose."));
				Wui::WuiButtonStyle rstStyle;
				rstStyle.FontSize = 12.0f;
				rstStyle.PaddingX = 8.0f;
				if (Wui::Button(ctx, Wui::HashId("viewport.pose_rig.reset"), resetRect, resetPoseLbl, theme, &rstStyle))
				{
					m_PoseBoneOffsets[rigHandleRaw].clear();
					if (rigModelInfo.Model && rigScene)
					{
						const auto& baseTrs = m_PoseBaseCache[rigHandleRaw];
						std::vector<glm::vec3> t = baseTrs.Translations;
						std::vector<glm::quat> r = baseTrs.Rotations;
						std::vector<glm::vec3> s = baseTrs.Scales;
						if (t.size() != rigModelInfo.Model->Nodes.size())
							ExtractLocalTRSFromNodeMatrices(*rigModelInfo.Model, nullptr, t, r, s);
						ResolveNodeHierarchyMatrices(*rigModelInfo.Model, rigModelInfo.SkinIndex, t, r, s, rigNodeModel, rigMeshWorld);
						CommitPosedBoneMatrices(*rigScene, rigHandle, *rigModelInfo.Model, rigModelInfo.SkinIndex,
							rigNodeModel, rigMeshWorld, m_PoseWrittenMatrixHash[rigHandleRaw], &m_PoseOverrideEntities);
					}
					m_PoseOverrideEntities.erase(rigHandleRaw);
					AnimationSystem::SetEditorPoseOverride(rigHandle, false);
					m_PoseWrittenMatrixHash.erase(rigHandleRaw);
				}
				ctx.RegisterOverlayRect(resetRect);
				rigCur += resetPoseW + 3.0f;
			}

			Wui::ToolbarSeparator(ctx, { rigCur, rigY, 8.0f, kIslandH }, theme);
			rigCur += 8.0f + 3.0f;

			const Wui::WuiRect keyPoseRect { rigCur, rigBtnY, keyPoseW, kBtnH };
			const bool canKeyPose = !m_Host.IsReadOnlyMode();
			Wui::Tooltip(ctx, keyPoseRect, canKeyPose
				? Wui::Tr("viewport.pose_rig.key_pose.tip",
					"Record current Transform, Morph/PSD weights, and FABRIK/AimIK targets into Sequencer at current time.")
				: Wui::Tr("viewport.pose_rig.key_pose.disabled",
					"Cannot record Sequencer pose keyframe in read-only Play/Simulate mode."));
			Wui::WuiButtonStyle keyPoseStyle;
			keyPoseStyle.FontSize = 12.0f;
			keyPoseStyle.PaddingX = 8.0f;
			keyPoseStyle.Disabled = !canKeyPose;
			if (canKeyPose)
			{
				keyPoseStyle.Colors[static_cast<size_t>(Wui::WuiButtonStyle::State::Normal)] = { theme.ButtonBg, theme.Accent, theme.Accent };
				keyPoseStyle.Colors[static_cast<size_t>(Wui::WuiButtonStyle::State::Hover)] = { theme.Accent, theme.Accent, theme.WindowBg };
			}
			if (Wui::Button(ctx, Wui::HashId("viewport.pose_rig.key_pose"), keyPoseRect, keyPoseLbl, theme, &keyPoseStyle) && canKeyPose)
			{
				std::vector<SequencerPanel::PosedBoneCapture> posedBones;
				if (rigModelInfo.Model)
				{
					const auto offIt = m_PoseBoneOffsets.find(rigHandleRaw);
					if (offIt != m_PoseBoneOffsets.end() && !offIt->second.empty())
					{
						const auto baseIt = m_PoseBaseCache.find(rigHandleRaw);
						const PoseBaseTRS* basePtr = (baseIt != m_PoseBaseCache.end()) ? &baseIt->second : nullptr;
						posedBones = CollectPosedBoneCaptures(
							*rigModelInfo.Model, offIt->second,
							basePtr ? &basePtr->Translations : nullptr,
							basePtr ? &basePtr->Rotations : nullptr,
							basePtr ? &basePtr->Scales : nullptr,
							rigNodeModel.empty() ? nullptr : &rigNodeModel,
							(rigHasFabrik || rigHasAim));
					}
				}
				if (!SequencerPanel::RecordEntityPoseKeyframe(*rigScene, rigHandle, -1.0f, &m_Host, &posedBones))
				{
					m_Host.Notify(Wui::Tr("viewport.pose_rig.key_pose.failed",
						"Failed to record pose keyframe: verify active Scene and Sequencer."));
				}
			}
			ctx.RegisterOverlayRect(keyPoseRect);
		}

		// View Popup: Camera projection, viewpoints, rotation lock, and view reset
		const Wui::WuiId viewPopup = popupId("viewport.view.popup");
		Wui::WuiRect parentPanelView {};
		if (Wui::BeginAutoPopup(ctx, viewPopup, { viewButton.X, leftIslandRect.Y + leftIslandRect.H + 3.0f }, 240.0f, &parentPanelView, theme, 4.0f, 150.0f))
		{
			const Wui::WuiRect parentPanel = parentPanelView;
			const float rowH = 22.0f;
			const float comboH = 24.0f;
			float rowY = parentPanel.Y + 6.0f;

			{
				const Wui::WuiRect comboRect { parentPanel.X + 8.0f, rowY, parentPanel.W - 16.0f, comboH };
				rowY += comboH + 6.0f;
				const std::vector<std::string> projOptions = {
					Wui::Tr("viewport.view.proj_persp", "(Perspective)"),
					Wui::Tr("viewport.view.proj_ortho", "(Orthographic)")
				};
				int selectedProj = (currentProj == World::ViewportProjection::Orthographic) ? 1 : 0;
				if (Wui::Combo(ctx, Wui::HashId("viewport.combo.proj"), comboRect,
					Wui::Tr("viewport.view.proj_label", "Projection"), projOptions, selectedProj, theme))
				{
					m_Host.SetViewportProjection(selectedProj == 1 ? World::ViewportProjection::Orthographic : World::ViewportProjection::Perspective);
				}
				ctx.RegisterOverlayRect(comboRect);
			}

			{
				const Wui::WuiRect comboRect { parentPanel.X + 8.0f, rowY, parentPanel.W - 16.0f, comboH };
				rowY += comboH + 8.0f;
				const std::vector<std::string> vpOptions = {
					Wui::Tr("viewport.vp.free", "(Free Orbit)"),
					Wui::Tr("viewport.vp.top", "Top"),
					Wui::Tr("viewport.vp.front", "Front"),
					Wui::Tr("viewport.vp.right", "Right"),
					Wui::Tr("viewport.vp.bottom", "Bottom"),
					Wui::Tr("viewport.vp.back", "Back"),
					Wui::Tr("viewport.vp.left", "Left")
				};
				int selectedVp = 0;
				switch (currentVp)
				{
				case World::ViewportViewpoint::Free:   selectedVp = 0; break;
				case World::ViewportViewpoint::Top:    selectedVp = 1; break;
				case World::ViewportViewpoint::Front:  selectedVp = 2; break;
				case World::ViewportViewpoint::Right:  selectedVp = 3; break;
				case World::ViewportViewpoint::Bottom: selectedVp = 4; break;
				case World::ViewportViewpoint::Back:   selectedVp = 5; break;
				case World::ViewportViewpoint::Left:   selectedVp = 6; break;
				}
				if (Wui::Combo(ctx, Wui::HashId("viewport.combo.vp"), comboRect,
					Wui::Tr("viewport.view.vp_label", "Orientation"), vpOptions, selectedVp, theme))
				{
					World::ViewportViewpoint newVp = World::ViewportViewpoint::Free;
					switch (selectedVp)
					{
					case 0: newVp = World::ViewportViewpoint::Free; break;
					case 1: newVp = World::ViewportViewpoint::Top; break;
					case 2: newVp = World::ViewportViewpoint::Front; break;
					case 3: newVp = World::ViewportViewpoint::Right; break;
					case 4: newVp = World::ViewportViewpoint::Bottom; break;
					case 5: newVp = World::ViewportViewpoint::Back; break;
					case 6: newVp = World::ViewportViewpoint::Left; break;
					}
					m_Host.SetViewportViewpoint(newVp);
				}
				ctx.RegisterOverlayRect(comboRect);
			}

			{
				const Wui::WuiRect lockRow { parentPanel.X + 4.0f, rowY, parentPanel.W - 8.0f, rowH };
				rowY += rowH + 4.0f;
				const bool locked = m_Host.Is2DMode();
				const std::string lockTip = Wui::Tr("viewport.view.lock_rotation.tooltip",
					"Lock mouse rotation (right-drag pans instead); the Orientation menu at the top-left still changes the view.");
				Wui::Tooltip(ctx, lockRow, lockTip);
				if (Wui::MenuItem(ctx, Wui::HashId("viewport.view.lock_rotation"), lockRow,
					Wui::Tr("viewport.view.lock_rotation", "(Lock Rotation)"), locked, true, theme))
				{
					m_Host.Set2DMode(!locked);
				}
				ctx.RegisterOverlayRect(lockRow);
			}

			Wui::PanelBackground(ctx, { parentPanel.X + 8.0f, rowY, parentPanel.W - 16.0f, 1.0f }, theme.Border, 0.0f);
			rowY += 6.0f;

			{
				const Wui::WuiRect resetRow { parentPanel.X + 4.0f, rowY, parentPanel.W - 8.0f, rowH };
				rowY += rowH;
				Wui::Tooltip(ctx, resetRow, Wui::Tr("viewport.view.reset.tooltip", "Reset the view to the selection or world origin"));
				if (Wui::MenuItem(ctx, Wui::HashId("viewport.view.reset"), resetRow,
					Wui::Tr("viewport.view.reset", "Reset view to Origin"), false, true, theme))
				{
					m_Host.ResetViewportCamera();
					ctx.ClosePopup(viewPopup);
				}
				ctx.RegisterOverlayRect(resetRow);
			}

			const Wui::WuiRect finalPanel = Wui::EndAutoPopup(ctx, viewPopup, theme, false, nullptr);
			const bool insideParent = finalPanel.W > 0.0f && ctx.HitTestRaw(finalPanel, ctx.Input().MousePos);
			const bool comboOpen = ctx.IsPopupOpen(Wui::HashId("viewport.combo.proj")) ||
			                       ctx.IsPopupOpen(Wui::HashId("viewport.combo.vp"));
			if (!comboOpen && (ctx.Input().MouseClicked[0] || ctx.Input().MouseClicked[1]) && !insideParent)
			{
				ctx.ClosePopup(viewPopup);
			}
			if (ctx.IsKeyPressed(KeyCodes::Escape))
			{
				ctx.ClosePopup(viewPopup);
			}
		}

		// Show Popup: Overlays, grid, and debug primitives
		const Wui::WuiId showPopup = popupId("viewport.show.popup");
		Wui::WuiRect parentPanelShow {};
		if (Wui::BeginAutoPopup(ctx, showPopup,
			{ showButton.W > 0.0f ? showButton.X : (viewButton.X + viewButton.W + 3.0f), leftIslandRect.Y + leftIslandRect.H + 3.0f },
			246.0f, &parentPanelShow, theme, 4.0f, 240.0f))
		{
			const Wui::WuiRect parentPanel = parentPanelShow;
			const float rowH = 22.0f;
			float rowY = parentPanel.Y + 6.0f;

			Wui::Label(ctx, { parentPanel.X + 8.0f, rowY + 3.0f },
				Wui::Tr("viewport.view.group.overlays", "Helpers & Gizmos"), theme.TextMuted, 11.5f);
			rowY += rowH;

			Wui::WuiRect activeSubmenuRow {};
			const auto catRow = [&](const char* catId, const std::string& label, const std::string& subKey)
			{
				const Wui::WuiRect row { parentPanel.X + 4.0f, rowY, parentPanel.W - 8.0f, rowH };
				rowY += rowH;
				const bool active = (m_ActiveViewSubmenu == subKey);
				const bool hov = ctx.IsHovered(row);
				if (hov || active)
				{
					Wui::PanelBackground(ctx, row, theme.ButtonHover, 2.0f);
				}
				const bool clicked = Wui::MenuItem(ctx, Wui::HashId(catId), row, label, true, theme);
				if (hov || clicked)
				{
					m_ActiveViewSubmenu = subKey;
				}
				const float arrowW = ctx.MeasureTextWidth("▶", 11.0f);
				Wui::Label(ctx, { row.X + row.W - arrowW - 6.0f, row.Y + (rowH - 11.0f) * 0.5f }, "▶",
					(active || hov) ? theme.Accent : theme.TextMuted, 11.0f);
				ctx.RegisterOverlayRect(row);
				if (m_ActiveViewSubmenu == subKey)
				{
					activeSubmenuRow = row;
				}
			};

			catRow("viewport.show.cat.grids", Wui::Tr("viewport.menu.grids", "Spatial Reference & Grid"), "grids");
			catRow("viewport.show.cat.gizmos", Wui::Tr("viewport.menu.gizmos", "Helper Gizmos & Ranges"), "gizmos");
			catRow("viewport.show.cat.lod", Wui::Tr("viewport.menu.lod_octree", "LOD Meshlet"), "lod");
			catRow("viewport.show.cat.navmesh", Wui::Tr("viewport.menu.navigation", "3D Navigation & Pathfinding"), "navmesh");
			catRow("viewport.show.cat.lighting_debug", Wui::Tr("viewport.menu.lighting_debug", "Lighting Buffer Debug"), "lighting_debug");

			Wui::PanelBackground(ctx, { parentPanel.X + 8.0f, rowY, parentPanel.W - 16.0f, 1.0f }, theme.Border, 0.0f);
			rowY += 6.0f;

			const auto quickItem = [&](const char* id, const std::string& label, bool checked, const std::function<void()>& action)
			{
				const Wui::WuiRect row { parentPanel.X + 4.0f, rowY, parentPanel.W - 8.0f, rowH };
				rowY += rowH;
				if (Wui::MenuItem(ctx, Wui::HashId(id), row, label, checked, true, theme))
					action();
				ctx.RegisterOverlayRect(row);
			};
			quickItem("viewport.show.quick.grid", Wui::Tr("viewport.view.reference_grid", "(Ground Grid)"),
				m_Host.IsReferenceGridEnabled(), [this] { m_Host.SetReferenceGridEnabled(!m_Host.IsReferenceGridEnabled()); });
			quickItem("viewport.show.quick.navmesh", Wui::Tr("viewport.view.navmesh", "3D (NavMesh) [P]"),
				m_ShowNavMesh, [this] { SetNavMeshVisible(!m_ShowNavMesh); });
			quickItem("viewport.show.quick.octree", Wui::Tr("viewport.view.octree_bounds", "(Octree)"),
				m_ShowOctreeBounds, [this] { m_ShowOctreeBounds = !m_ShowOctreeBounds; });
			quickItem("viewport.show.quick.lod_color", Wui::Tr("viewport.view.lod_coloration", "LOD (LOD Color)"),
				m_LodColors.value_or(MeshLODManager::Get().IsLODColorationEnabled()),
				[this] { m_LodColors = !m_LodColors.value_or(MeshLODManager::Get().IsLODColorationEnabled()); });
			quickItem("viewport.show.quick.meshlet_clusters", Wui::Tr("viewport.view.meshlet_clusters", "Meshlet (Meshlet Clusters)"),
				IsMeshletClustersVisible(), [this] { SetMeshletClustersVisible(!IsMeshletClustersVisible()); });

			const Wui::WuiRect finalPanel = Wui::EndAutoPopup(ctx, showPopup, theme, false, nullptr);

			Wui::WuiRect subPanel {};
			if (!m_ActiveViewSubmenu.empty() && activeSubmenuRow.W > 0.0f)
			{
				struct SubItemSpec
				{
					const char* Id;
					std::string Label;
					bool Checked;
					std::string Tooltip;
					std::function<void()> Action;
				};
				std::vector<SubItemSpec> subSpecs;
				const auto addSub = [&](const char* id, const std::string& label, bool checked,
					const std::string& tooltip, const std::function<void()>& action)
				{
					subSpecs.push_back({ id, label, checked, tooltip, action });
				};
				if (m_ActiveViewSubmenu == "grids")
				{
					addSub("viewport.view.reference_grid", Wui::Tr("viewport.view.reference_grid", "Ground Reference Grid (1m/10m)"),
						m_Host.IsReferenceGridEnabled(), Wui::Tr("viewport.grid.hint", "Toggle the ground reference grid (1m/10m)."),
						[this] { m_Host.SetReferenceGridEnabled(!m_Host.IsReferenceGridEnabled()); });
					addSub("viewport.view.world_partition", Wui::Tr("viewport.view.world_partition", "World Partition Streaming Grid"),
						IsWorldPartitionVisible(), Wui::Tr("viewport.partition.hint", "Toggle the world partition and streaming chunk helper grid."),
						[this] { SetWorldPartitionVisible(!IsWorldPartitionVisible()); });
					addSub("viewport.view.pixel_snap", Wui::Tr("viewport.snap.pixel_snap", "2D Pixel Grid Snapping"),
						m_Host.IsPixelSnapEnabled(), Wui::Tr("viewport.snap.hint", "1/PPU ,."),
						[this] { m_Host.SetPixelSnapEnabled(!m_Host.IsPixelSnapEnabled()); });
				}
				else if (m_ActiveViewSubmenu == "gizmos")
				{
					addSub("viewport.view.camera_preview", Wui::Tr("viewport.view.camera_preview", "Camera Frustum & Picture-in-Picture"),
						m_Host.IsCameraPreviewEnabled(), Wui::Tr("viewport.view.camera_preview.tooltip", "PiP ."),
						[this] { m_Host.ToggleCameraPreview(); });

					const bool rangesAll = m_AllLights.value_or(Editor::EditorPreferences::Get().Data().ViewportLightRangesAll);
					addSub("viewport.view.light_ranges", Wui::Tr("viewport.view.light_ranges", "Light ranges: All"),
						rangesAll, Wui::Tr("viewport.overlays.light_ranges.tooltip", ": = Range ; = Direction . = ."),
						[this, rangesAll] { m_AllLights = !rangesAll; });

					const bool collidersEnabled = m_ColliderOutlines.value_or(Editor::EditorPreferences::Get().Data().ViewportColliderOutlinesEnabled);
					addSub("viewport.view.collider_outlines_enabled", Wui::Tr("viewport.view.collider_outlines_enabled", "(Show Colliders)"),
						collidersEnabled, Wui::Tr("viewport.overlays.collider_outlines_enabled.tooltip", "Draw physics collider wireframes in the viewport. When off, even selected entities hide them."),
						[this, collidersEnabled] { m_ColliderOutlines = !collidersEnabled; });

					const bool collidersAll = m_AllColliders.value_or(Editor::EditorPreferences::Get().Data().ViewportColliderOutlinesAll);
					addSub("viewport.view.collider_outlines", Wui::Tr("viewport.view.collider_outlines", ": (All Colliders)"),
						collidersAll, Wui::Tr("viewport.overlays.collider_outlines.tooltip", "Draw collider shapes in edit mode (2D rect/circle, 3D box/sphere/capsule). Off = selected only."),
						[this, collidersAll] { m_AllColliders = !collidersAll; });

					addSub("viewport.view.audio_gizmos", Wui::Tr("viewport.view.audio_gizmos", "Audio attenuation spheres: All"),
						m_ShowAllAudioGizmos, Wui::Tr("viewport.overlays.audio_gizmos.tooltip", "Draw 3D audio attenuation spheres and acoustic reverb volumes. Off = selected only."),
						[this] { m_ShowAllAudioGizmos = !m_ShowAllAudioGizmos; });

					const bool csmOn = m_Cascades.value_or(World::Renderer3D::IsCascadeDebugVisualization());
					addSub("viewport.view.csm_debug", Wui::Tr("viewport.csm.short", "CSM"),
						csmOn, Wui::Tr("viewport.csm.hint", "CSM 4"),
						[this, csmOn] { m_Cascades = !csmOn; });
				}
				else if (m_ActiveViewSubmenu == "lod")
				{
					addSub("viewport.view.octree_bounds", Wui::Tr("viewport.view.octree_bounds", "(Octree Bounds)"),
						m_ShowOctreeBounds, "SceneOctree AABB",
						[this] { m_ShowOctreeBounds = !m_ShowOctreeBounds; });
					addSub("viewport.view.lod_coloration", Wui::Tr("viewport.view.lod_coloration", "LOD (LOD Coloration)"),
						m_LodColors.value_or(MeshLODManager::Get().IsLODColorationEnabled()), "LOD ///",
						[this] { m_LodColors = !m_LodColors.value_or(MeshLODManager::Get().IsLODColorationEnabled()); });
					addSub("viewport.view.meshlet_clusters", Wui::Tr("viewport.view.meshlet_clusters", "Meshlet (Meshlet Clusters)"),
						IsMeshletClustersVisible(), "≤64 /126 , GPU-Driven Meshlet",
						[this] { SetMeshletClustersVisible(!IsMeshletClustersVisible()); });
					addSub("viewport.view.lod_hud", Wui::Tr("viewport.view.lod_hud", "LOD & (LOD & Octree HUD)"),
						m_ShowLODHud, ", Octree / LOD",
						[this] { m_ShowLODHud = !m_ShowLODHud; });
				}
				else if (m_ActiveViewSubmenu == "lighting_debug")
				{
					uint8_t curDebugView = 0;
					Ref<Scene> dbgScene = m_Host.GetActiveScene();
					if (dbgScene)
					{
						const auto& constReg = static_cast<const Scene&>(*dbgScene).GetRegistry();
						for (const entt::entity le : constReg.view<LightingSettingsComponent>())
						{
							curDebugView = constReg.get<LightingSettingsComponent>(le).DebugView;
							break;
						}
					}
					if (m_LightingDebug >= 0) curDebugView = static_cast<uint8_t>(m_LightingDebug);
					static constexpr const char* kDebugIds[13] = {
						"viewport.view.light_dbg.0", "viewport.view.light_dbg.1", "viewport.view.light_dbg.2",
						"viewport.view.light_dbg.3", "viewport.view.light_dbg.4", "viewport.view.light_dbg.5",
						"viewport.view.light_dbg.6", "viewport.view.light_dbg.7", "viewport.view.light_dbg.8",
						"viewport.view.light_dbg.9", "viewport.view.light_dbg.10", "viewport.view.light_dbg.11",
						"viewport.view.light_dbg.12"
					};
					static constexpr const char* kDebugNames[13] = {
						"0: Final Lit", "1: GTAO Occlusion", "2: Contact Shadows", "3: World Normals",
						"4: Roughness", "5: HDR Bloom", "6: Indirect GI", "7: Screen-Space Reflections (SSR)",
						"8: Volumetric Fog", "9: Hi-Z Depth Pyramid", "10: Motion Vectors (Velocity)",
						"11: Auto-Exposure Meter", "12: Prefiltered PMREM IBL"
					};
					for (uint8_t dIdx = 0; dIdx < 13; ++dIdx)
					{
						addSub(kDebugIds[dIdx], kDebugNames[dIdx], curDebugView == dIdx,
							"Inspect this lighting buffer in this viewport.",
							[this, dIdx] { m_LightingDebug = dIdx; });
					}
				}
				else if (m_ActiveViewSubmenu == "navmesh")
				{
					addSub("viewport.view.navmesh", Wui::Tr("viewport.view.navmesh", "3D (NavMesh) [P]"),
						m_ShowNavMesh, Wui::Tr("viewport.overlays.navmesh.tooltip", "Toggle the 3D NavMesh overlay (shortcut P)"),
						[this] { SetNavMeshVisible(!m_ShowNavMesh); });
					addSub("viewport.view.navmesh_fill", Wui::Tr("viewport.view.navmesh_fill", "Translucent filled overlay"),
						m_NavFill.value_or(NavMeshPanel::FillPolygons), "Renders translucent surface fills over walkable surfaces with macro and adaptive grids",
						[this] { m_NavFill = !m_NavFill.value_or(NavMeshPanel::FillPolygons); });
					addSub("viewport.view.navmesh_obstacles", Wui::Tr("viewport.view.navmesh_obstacles", "Dynamic obstacle boxes"),
						m_NavObstacles.value_or(NavMeshPanel::ShowObstacles), "Draw orange 3D bounding boxes for dynamic obstacles",
						[this] { m_NavObstacles = !m_NavObstacles.value_or(NavMeshPanel::ShowObstacles); });
					addSub("viewport.view.navmesh_area_costs", Wui::Tr("viewport.view.navmesh_area_costs", "Area cost colors"),
						m_NavAreaCosts.value_or(NavMeshPanel::ShowAreaCosts), "Color by area: normal (green), road (bright green), mud (blue-violet), blocked (red)",
						[this] { m_NavAreaCosts = !m_NavAreaCosts.value_or(NavMeshPanel::ShowAreaCosts); });
					addSub("viewport.view.navmesh_links", Wui::Tr("viewport.view.navmesh_links", "Off-mesh link arcs"),
						m_NavLinks.value_or(NavMeshPanel::ShowOffMeshLinks), "Draw magenta parabolic jump arcs with arrow indicators",
						[this] { m_NavLinks = !m_NavLinks.value_or(NavMeshPanel::ShowOffMeshLinks); });
					addSub("viewport.view.navmesh_paths", Wui::Tr("viewport.view.navmesh_paths", "Navigation path polylines"),
						m_NavPaths.value_or(NavMeshPanel::ShowPaths), "Draw golden smooth path corridors and waypoint rings",
						[this] { m_NavPaths = !m_NavPaths.value_or(NavMeshPanel::ShowPaths); });
				}

				if (!subSpecs.empty())
				{
					float subW = 246.0f;
					for (const auto& spec : subSpecs)
						subW = std::max(subW, ctx.MeasureTextWidth(spec.Label, 15.0f) + 42.0f);
					const float subH = 12.0f + static_cast<float>(subSpecs.size()) * rowH;

					const glm::vec2 winVp = ctx.ViewportSize();
					subW = std::min(subW, std::max(246.0f, winVp.x - 16.0f));
					float subX = finalPanel.X + finalPanel.W - 2.0f;
					if (subX + subW > winVp.x - 6.0f)
						subX = finalPanel.X - subW + 2.0f;
					subX = std::max(6.0f, std::min(subX, winVp.x - subW - 6.0f));
					float subY = std::max(6.0f, std::min(activeSubmenuRow.Y - 2.0f, winVp.y - subH - 6.0f));
					subPanel = { subX, subY, subW, subH };

					ctx.PushOverlay();
					Wui::DrawPanelSurface(ctx, subPanel, theme);
					ctx.RegisterOverlayRect(subPanel);
					ctx.PushHoverBlocker(subPanel);
					float subRowY = subPanel.Y + 6.0f;
					for (const auto& spec : subSpecs)
					{
						const Wui::WuiRect row { subPanel.X + 4.0f, subRowY, subPanel.W - 8.0f, rowH };
						subRowY += rowH;
						if (!spec.Tooltip.empty())
							Wui::Tooltip(ctx, row, spec.Tooltip);
						if (Wui::MenuItem(ctx, Wui::HashId(spec.Id), row, spec.Label, spec.Checked, true, theme) && spec.Action)
							spec.Action();
						if (!spec.Tooltip.empty())
						{
							Wui::WuiAccessNode node;
							node.Id = Wui::HashId(spec.Id);
							node.Window = Wui::WuiAccessibility::Get().CurrentWindow();
							node.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
							node.Kind = "menu-item";
							node.Label = spec.Label;
							node.Value = spec.Checked ? "checked" : "unchecked";
							node.Tooltip = spec.Tooltip;
							node.Rect = row;
							Wui::WuiAccessibility::Get().Register(node);
						}
						ctx.RegisterOverlayRect(row);
					}
					ctx.PopOverlay();
				}
			}
			const bool insideParent = finalPanel.W > 0.0f && ctx.HitTestRaw(finalPanel, ctx.Input().MousePos);
			const bool insideSub = !m_ActiveViewSubmenu.empty() && subPanel.W > 0.0f && ctx.HitTestRaw(subPanel, ctx.Input().MousePos);
			if ((ctx.Input().MouseClicked[0] || ctx.Input().MouseClicked[1]) && !insideParent && !insideSub)
			{
				ctx.ClosePopup(showPopup);
				m_ActiveViewSubmenu.clear();
			}
			if (ctx.IsKeyPressed(KeyCodes::Escape))
			{
				ctx.ClosePopup(showPopup);
				m_ActiveViewSubmenu.clear();
			}
		}

		// Mode Popup: Workflow modes
		const Wui::WuiId modePopup = popupId("viewport.mode.popup");
		Wui::WuiRect modePanel {};
		if (Wui::BeginAutoPopup(ctx, modePopup,
			{ modeButton.W > 0.0f ? modeButton.X : (leftIslandRect.X + 100.0f), leftIslandRect.Y + leftIslandRect.H + 3.0f },
			265.0f, &modePanel, theme, 4.0f, 156.0f))
		{
			const Wui::WuiRect panel = modePanel;
			const float rowH = 24.0f;
			float rowY = panel.Y + 6.0f;

			Wui::Label(ctx, { panel.X + 8.0f, rowY + 3.0f },
				Wui::Tr("viewport.mode.title", "(Workflow Modes)"), theme.TextMuted, 11.5f);
			rowY += 20.0f;
			Wui::PanelBackground(ctx, { panel.X + 6.0f, rowY, panel.W - 12.0f, 1.0f }, theme.Border, 0.0f);
			rowY += 4.0f;

			const auto modeItem = [&](const char* id, const std::string& label, bool checked, const std::string& tip, const std::function<void()>& action)
			{
				const Wui::WuiRect row { panel.X + 4.0f, rowY, panel.W - 8.0f, rowH };
				rowY += rowH;
				Wui::Tooltip(ctx, row, tip);
				if (Wui::MenuItem(ctx, Wui::HashId(id), row, label, checked, true, theme))
				{
					action();
					ctx.ClosePopup(modePopup);
				}
				ctx.RegisterOverlayRect(row);
			};

			modeItem("viewport.mode.select", Wui::Tr("viewport.mode.select_name", "Select & Transform") + " [Shift+1]",
				currentToolMode == EditorToolMode::Select, "(Select & Transform)",
				[this] { m_Host.SetEditorToolMode(EditorToolMode::Select); });

			modeItem("viewport.mode.landscape", Wui::Tr("viewport.mode.landscape_name", "3D Terrain Sculpt & Paint") + " [Shift+2]",
				currentToolMode == EditorToolMode::Landscape, "3D (Landscape Sculpt & Paint)",
				[this] {
					m_Host.SetEditorToolMode(EditorToolMode::Landscape);
					m_Host.ActivatePanel("terrain_editor");
				});

			modeItem("viewport.mode.foliage", Wui::Tr("viewport.mode.foliage_name", "3D Foliage Scatter Mode") + " [Shift+3]",
				currentToolMode == EditorToolMode::Foliage, "3D (Foliage Scatter)",
				[this] {
					m_Host.SetEditorToolMode(EditorToolMode::Foliage);
					m_Host.ActivatePanel("foliage_editor");
				});

			modeItem("viewport.mode.painter", Wui::Tr("viewport.mode.painter_name", "3D Physics Brush Mode") + " [Shift+4]",
				currentToolMode == EditorToolMode::PhysicsPainter, "3D (Physics Painter)",
				[this] {
					m_Host.SetEditorToolMode(EditorToolMode::PhysicsPainter);
					m_Host.ActivatePanel("physicspainter");
				});

			modeItem("viewport.mode.pcg", Wui::Tr("viewport.mode.pcg_name", "PCG"),
				false, "PCG (PCG Graph Workbench)",
				[this] {
					m_Host.OpenPcgEditor();
				});

			Wui::EndAutoPopup(ctx, modePopup, theme);
			if (ctx.IsKeyPressed(KeyCodes::Escape))
				ctx.ClosePopup(modePopup);
		}

		// Gizmo Popup: Transform gizmos (Q/W/E/R/T)
		const Wui::WuiId gizmoPopup = popupId("viewport.gizmo.popup");
		Wui::WuiRect gizmoPanel {};
		if (Wui::BeginAutoPopup(ctx, gizmoPopup,
			{ gizmoButton.W > 0.0f ? gizmoButton.X : (leftIslandRect.X + 180.0f), leftIslandRect.Y + leftIslandRect.H + 3.0f },
			230.0f, &gizmoPanel, theme, 4.0f, 156.0f))
		{
			const Wui::WuiRect panel = gizmoPanel;
			const float rowH = 24.0f;
			float rowY = panel.Y + 6.0f;

			Wui::Label(ctx, { panel.X + 8.0f, rowY + 3.0f },
				Wui::Tr("viewport.gizmo.title", "(Transform Tools)"), theme.TextMuted, 11.5f);
			rowY += 20.0f;
			Wui::PanelBackground(ctx, { panel.X + 6.0f, rowY, panel.W - 12.0f, 1.0f }, theme.Border, 0.0f);
			rowY += 4.0f;

			const auto gizmoItem = [&](const char* id, const std::string& label, Wui::GizmoOperation op, const std::string& tip)
			{
				const Wui::WuiRect row { panel.X + 4.0f, rowY, panel.W - 8.0f, rowH };
				rowY += rowH;
				Wui::Tooltip(ctx, row, tip);
				if (Wui::MenuItem(ctx, Wui::HashId(id), row, label, activeGizmo == op, true, theme))
				{
					m_Host.SetGizmoOperation(op);
					ctx.ClosePopup(gizmoPopup);
				}
				ctx.RegisterOverlayRect(row);
			};

			gizmoItem("viewport.btn.gizmo_q", Wui::Tr("viewport.gizmo.none", "(None) [Q]"),
				Wui::GizmoOperation::None, "(None)");
			gizmoItem("viewport.btn.gizmo_w", Wui::Tr("viewport.gizmo.translate", "(Move) [W]"),
				Wui::GizmoOperation::Translate, "(Move)");
			gizmoItem("viewport.btn.gizmo_e", Wui::Tr("viewport.gizmo.rotate", "(Rotate) [E]"),
				Wui::GizmoOperation::Rotate, "(Rotate)");
			gizmoItem("viewport.btn.gizmo_r", Wui::Tr("viewport.gizmo.scale", "(Scale) [R]"),
				Wui::GizmoOperation::Scale, "(Scale)");
			gizmoItem("viewport.btn.gizmo_t", Wui::Tr("viewport.gizmo.rect", "2D (Rect) [T]"),
				Wui::GizmoOperation::Rect, "2D (Rect Transform)");

			Wui::EndAutoPopup(ctx, gizmoPopup, theme);
			if (ctx.IsKeyPressed(KeyCodes::Escape))
				ctx.ClosePopup(gizmoPopup);
		}

		// Pose Rig Target Popup
		const Wui::WuiId poseTargetPopup = popupId("viewport.pose_rig.target_popup");
		Wui::WuiRect poseTargetPanel {};
		if (showPoseRigBar && Wui::BeginAutoPopup(ctx, poseTargetPopup,
			{ poseRigTargetBtn.W > 0.0f ? poseRigTargetBtn.X : poseRigIslandRect.X, poseRigIslandRect.Y + poseRigIslandRect.H + 3.0f },
			216.0f, &poseTargetPanel, theme, 4.0f, 110.0f))
		{
			const Wui::WuiRect panel = poseTargetPanel;
			const float rowH = 24.0f;
			float rowY = panel.Y + 6.0f;

			Wui::Label(ctx, { panel.X + 8.0f, rowY + 3.0f },
				Wui::Tr("viewport.pose_rig.target.title", "Pose / IK Target"), theme.TextMuted, 11.5f);
			rowY += 20.0f;
			Wui::PanelBackground(ctx, { panel.X + 6.0f, rowY, panel.W - 12.0f, 1.0f }, theme.Border, 0.0f);
			rowY += 4.0f;

			const auto targetItem = [&](const char* id, const std::string& label, PoseRigTargetMode mode, bool enabled, const std::string& tip)
			{
				const Wui::WuiRect row { panel.X + 4.0f, rowY, panel.W - 8.0f, rowH };
				rowY += rowH;
				Wui::Tooltip(ctx, row, tip);
				if (Wui::MenuItem(ctx, Wui::HashId(id), row, label, activePoseTarget == mode, enabled, theme) && enabled)
				{
					m_PoseRigTarget = mode;
					m_PoseRigMode = true;
					ctx.ClosePopup(poseTargetPopup);
				}
				ctx.RegisterOverlayRect(row);
			};

			targetItem("viewport.pose_rig.opt.fabrik",
				Wui::Tr("viewport.pose_rig.target.fabrik", "FABRIK Target"),
				PoseRigTargetMode::FabrikTarget, rigHasFabrik,
				rigHasFabrik ? Wui::Tr("viewport.pose_rig.opt.fabrik.tip", "Translate FabrikIkComponent::TargetWorldPos in 3D.")
				             : Wui::Tr("viewport.pose_rig.opt.fabrik.disabled", "Entity has no FabrikIkComponent."));
			targetItem("viewport.pose_rig.opt.aim",
				Wui::Tr("viewport.pose_rig.target.aim", "AimIK Target"),
				PoseRigTargetMode::AimTarget, rigHasAim,
				rigHasAim ? Wui::Tr("viewport.pose_rig.opt.aim.tip", "Translate AimIkComponent::TargetWorldPos in 3D.")
				          : Wui::Tr("viewport.pose_rig.opt.aim.disabled", "Entity has no AimIkComponent."));
			const bool canBone = rigModelInfo.Model && !rigModelInfo.SelectableBones.empty();
			targetItem("viewport.pose_rig.opt.bone",
				Wui::Tr("viewport.pose_rig.target.bone", "Bone Node"),
				PoseRigTargetMode::BoneNode, canBone,
				canBone ? Wui::Tr("viewport.pose_rig.opt.bone.tip", "Rotate selected character skeleton bone in 3D.")
				        : Wui::Tr("viewport.pose_rig.opt.bone.disabled", "Entity has no skinned skeleton nodes."));

			Wui::EndAutoPopup(ctx, poseTargetPopup, theme);
			if (ctx.IsKeyPressed(KeyCodes::Escape))
				ctx.ClosePopup(poseTargetPopup);
		}

		// Pose Rig Skeleton Bone Picker Popup
		const Wui::WuiId poseBonePopup = popupId("viewport.pose_rig.bone_popup");
		Wui::WuiRect poseBonePanel {};
		if (showPoseRigBar && rigModelInfo.Model && !rigModelInfo.SelectableBones.empty()
			&& Wui::BeginAutoPopup(ctx, poseBonePopup,
			{ poseRigBoneBtn.W > 0.0f ? poseRigBoneBtn.X : poseRigIslandRect.X, poseRigIslandRect.Y + poseRigIslandRect.H + 3.0f },
			230.0f, &poseBonePanel, theme, 4.0f, 180.0f))
		{
			const Wui::WuiRect panel = poseBonePanel;
			const float rowH = 22.0f;
			float rowY = panel.Y + 6.0f;
			const auto& bones = rigModelInfo.SelectableBones;
			constexpr int kPageSize = 12;
			int& bonePage = ctx.Persist<int>(Wui::HashId("viewport.pose_rig.bone_page"), 0);
			const int maxPage = std::max(0, (static_cast<int>(bones.size()) - 1) / kPageSize);
			bonePage = std::clamp(bonePage, 0, maxPage);

			Wui::Label(ctx, { panel.X + 8.0f, rowY + 3.0f },
				Wui::Tr("viewport.pose_rig.bone.title", "Skeleton Bones") + " (" + std::to_string(bones.size()) + ")",
				theme.TextMuted, 11.5f);
			rowY += 20.0f;
			Wui::PanelBackground(ctx, { panel.X + 6.0f, rowY, panel.W - 12.0f, 1.0f }, theme.Border, 0.0f);
			rowY += 4.0f;

			if (maxPage > 0)
			{
				const Wui::WuiRect prevPageRow { panel.X + 4.0f, rowY, panel.W - 8.0f, rowH };
				rowY += rowH;
				if (Wui::MenuItem(ctx, Wui::HashId("viewport.pose_rig.bone_page_prev"), prevPageRow,
					Wui::Tr("viewport.pose_rig.bone_page_prev", "< Prev Bones"), false, bonePage > 0, theme) && bonePage > 0)
					--bonePage;
				ctx.RegisterOverlayRect(prevPageRow);
			}

			const int startIdx = bonePage * kPageSize;
			const int endIdx = std::min(static_cast<int>(bones.size()), startIdx + kPageSize);
			for (int bi = startIdx; bi < endIdx; ++bi)
			{
				const int32_t nodeIdx = bones[static_cast<size_t>(bi)];
				const std::string& bName = rigModelInfo.Model->Nodes[static_cast<size_t>(nodeIdx)].Name;
				const std::string rowLabel = "#" + std::to_string(nodeIdx) + " " + (bName.empty() ? std::string("Bone") : bName);
				const Wui::WuiRect row { panel.X + 4.0f, rowY, panel.W - 8.0f, rowH };
				rowY += rowH;
				const std::string idKey = "viewport.pose_rig.bone_opt." + std::to_string(bi - startIdx);
				if (Wui::MenuItem(ctx, Wui::HashId(idKey.c_str()), row, rowLabel, m_PoseRigSelectedBone == nodeIdx, true, theme))
				{
					m_PoseRigSelectedBone = nodeIdx;
					m_PoseRigTarget = PoseRigTargetMode::BoneNode;
					m_PoseRigMode = true;
					ctx.ClosePopup(poseBonePopup);
				}
				ctx.RegisterOverlayRect(row);
			}

			if (maxPage > 0)
			{
				const Wui::WuiRect nextPageRow { panel.X + 4.0f, rowY, panel.W - 8.0f, rowH };
				rowY += rowH;
				if (Wui::MenuItem(ctx, Wui::HashId("viewport.pose_rig.bone_page_next"), nextPageRow,
					Wui::Tr("viewport.pose_rig.bone_page_next", "Next Bones >"), false, bonePage < maxPage, theme) && bonePage < maxPage)
					++bonePage;
				ctx.RegisterOverlayRect(nextPageRow);
			}

			Wui::EndAutoPopup(ctx, poseBonePopup, theme);
			if (ctx.IsKeyPressed(KeyCodes::Escape))
				ctx.ClosePopup(poseBonePopup);
		}

		// Snap Popup: Snapping, grids, and reference alignment
		const Wui::WuiId snapPopup = popupId("viewport.snap.popup");
		Wui::WuiRect snapPanel {};
		if (Wui::BeginAutoPopup(ctx, snapPopup,
			{ snapBtnRect.W > 0.0f ? std::min(snapBtnRect.X, sceneRect.X + sceneRect.W - 250.0f - kChromePad) : (sceneRect.X + sceneRect.W - 250.0f - kChromePad), rightIslandRect.Y + rightIslandRect.H + 3.0f },
			250.0f, &snapPanel, theme, 4.0f, 180.0f))
		{
			const Wui::WuiRect panel = snapPanel;
			const float rowH = 24.0f;
			float rowY = panel.Y + 6.0f;

			Wui::Label(ctx, { panel.X + 8.0f, rowY + 3.0f },
				Wui::Tr("viewport.snap.title", "Spatial Snapping & Alignment"), theme.TextMuted, 11.5f);
			rowY += 20.0f;
			Wui::PanelBackground(ctx, { panel.X + 6.0f, rowY, panel.W - 12.0f, 1.0f }, theme.Border, 0.0f);
			rowY += 4.0f;

			const auto snapItem = [&](const char* id, const std::string& label, bool checked, const std::string& tip, const std::function<void()>& action)
			{
				const Wui::WuiRect row { panel.X + 4.0f, rowY, panel.W - 8.0f, rowH };
				rowY += rowH;
				Wui::Tooltip(ctx, row, tip);
				if (Wui::MenuItem(ctx, Wui::HashId(id), row, label, checked, true, theme))
					action();
				ctx.RegisterOverlayRect(row);
			};

			snapItem("viewport.stream_grid", Wui::Tr("viewport.snap.ground_grid", "Ground Reference Grid (1m/10m)"),
				m_Host.IsReferenceGridEnabled(), Wui::Tr("viewport.grid.hint", "Toggle the ground reference grid (1m/10m)."),
				[this] { m_Host.SetReferenceGridEnabled(!m_Host.IsReferenceGridEnabled()); });

			snapItem("viewport.partition_grid", Wui::Tr("viewport.snap.partition", "World Partition Streaming Grid"),
				IsWorldPartitionVisible(), Wui::Tr("viewport.partition.hint", "Toggle the world partition and streaming chunk helper grid."),
				[this] { SetWorldPartitionVisible(!IsWorldPartitionVisible()); });

			snapItem("viewport.btn.toggle_snap", Wui::Tr("viewport.snap.pixel_snap", "2D Pixel Grid Snapping"),
				m_Host.IsPixelSnapEnabled(), Wui::Tr("viewport.snap.hint", "2D pixel-grid snapping (snaps coordinates to 1/PPU steps to avoid subpixel seams)"),
				[this] { m_Host.SetPixelSnapEnabled(!m_Host.IsPixelSnapEnabled()); });

			const bool csmOn = m_Cascades.value_or(World::Renderer3D::IsCascadeDebugVisualization());
			snapItem("viewport.csm_debug", Wui::Tr("viewport.snap.csm_debug", "CSM"),
				csmOn, Wui::Tr("viewport.csm.hint", "CSM 4: (C0),(C1),(C2),(C3)."),
				[this, csmOn] { m_Cascades = !csmOn; });

			snapItem("viewport.meshlet_clusters", Wui::Tr("viewport.snap.meshlet_clusters", "Meshlet (Meshlets)"),
				IsMeshletClustersVisible(), Wui::Tr("viewport.meshlet.hint", "Split into micro-clusters of <=64 vertices/126 triangles and inspect per-cluster true-color shading."),
				[this] { SetMeshletClustersVisible(!IsMeshletClustersVisible()); });

			const bool is2D = m_Host.Is2DMode();
			snapItem("viewport.btn.toggle_2d", Wui::Tr("viewport.snap.lock_rotation", "Lock Mouse Rotation"),
				is2D, Wui::Tr("viewport.2d.hint", "Lock mouse rotation (right-drag pans; the Orientation menu still changes the view)"),
				[this, is2D] { m_Host.Set2DMode(!is2D); });

			Wui::EndAutoPopup(ctx, snapPopup, theme);
			if (ctx.IsKeyPressed(KeyCodes::Escape))
				ctx.ClosePopup(snapPopup);
		}

		const Wui::WuiId layersPopup = popupId("viewport.layers.popup");
		Wui::WuiRect layersPanel {};
		if (Wui::BeginAutoPopup(ctx, layersPopup,
			{ layersBtnRect.W > 0.0f ? std::min(layersBtnRect.X, sceneRect.X + sceneRect.W - 220.0f - kChromePad) : (sceneRect.X + sceneRect.W - 220.0f - kChromePad), rightIslandRect.Y + rightIslandRect.H + 3.0f },
			220.0f, &layersPanel, theme, 4.0f, 96.0f))
		{
			const Wui::WuiRect panel = layersPanel;
			const float rowH = 22.0f;

			float rowY = panel.Y + 6.0f;
			Wui::Label(ctx, { panel.X + 8.0f, rowY + 3.0f }, Wui::Tr("viewport.layers.title", "(Data Layers)"), theme.TextMuted, 12.0f);
			rowY += 20.0f;
			Wui::PanelBackground(ctx, { panel.X + 6.0f, rowY, panel.W - 12.0f, 1.0f }, theme.Border, 0.0f);
			rowY += 4.0f;

			if (dataLayers.empty())
			{
				Wui::Label(ctx, { panel.X + 12.0f, rowY + 3.0f }, Wui::Tr("viewport.layers.empty", "This level has no data layers"), theme.TextDisabled, 11.5f);
			}
			else
			{
				for (const Level::DataLayerDefinition& layer : dataLayers)
				{
					if (layer.Name.empty())
						continue;
					const bool isOn = (layer.LayerMask & activeLayers) != 0;
					const Wui::WuiRect row { panel.X + 4.0f, rowY, panel.W - 8.0f, rowH };
					rowY += rowH;

					const std::string layerHint = Wui::TrFormat("viewport.datalayer.hint",
						"Toggle data layer '{0}' (mask {1}).", { { "name", layer.Name },
							{ "mask", std::to_string(layer.LayerMask) } });
					Wui::Tooltip(ctx, row, layerHint);

					if (Wui::MenuItem(ctx, Wui::HashId(("viewport.layer." + layer.Name).c_str()), row, layer.Name, isOn, true, theme))
					{
						const uint32_t next = isOn ? (activeLayers & ~layer.LayerMask) : (activeLayers | layer.LayerMask);
						m_Host.SetActiveDataLayers(next);
					}
				}

				rowY += 2.0f;
				Wui::PanelBackground(ctx, { panel.X + 6.0f, rowY, panel.W - 12.0f, 1.0f }, theme.Border, 0.0f);
				rowY += 4.0f;
				const float btnHalfW = (panel.W - 16.0f) * 0.5f;
				const Wui::WuiRect allBtn { panel.X + 6.0f, rowY, btnHalfW, 20.0f };
				const Wui::WuiRect baseBtn { panel.X + 10.0f + btnHalfW, rowY, btnHalfW, 20.0f };
				if (Wui::Button(ctx, Wui::HashId("viewport.layers.all"), allBtn, Wui::Tr("viewport.layers.show_all", "Show All"), theme))
				{
					uint32_t allMask = 0;
					for (const auto& l : dataLayers) allMask |= l.LayerMask;
					m_Host.SetActiveDataLayers(allMask);
				}
				if (Wui::Button(ctx, Wui::HashId("viewport.layers.base_only"), baseBtn, Wui::Tr("viewport.layers.base_only", "Base Only"), theme))
				{
					m_Host.SetActiveDataLayers(1u);
				}
			}

			Wui::EndAutoPopup(ctx, layersPopup, theme);
			if (ctx.IsKeyPressed(KeyCodes::Escape))
				ctx.ClosePopup(layersPopup);
		}

		const Wui::WuiId filterPopup = popupId("viewport.filter.popup");
		Wui::WuiRect filterPanel {};
		if (Wui::BeginAutoPopup(ctx, filterPopup,
			{ filterBtnRect.W > 0.0f ? std::min(filterBtnRect.X, sceneRect.X + sceneRect.W - 336.0f - kChromePad) : (sceneRect.X + sceneRect.W - 336.0f - kChromePad), rightIslandRect.Y + rightIslandRect.H + 3.0f },
			336.0f, &filterPanel, theme, 4.0f, 284.0f))
		{
			const Wui::WuiRect panel = filterPanel;
			SelectionFilter& curFilter = m_Host.GetSelectionFilter();
			const float popupRowH = 22.0f;

			float rowY = panel.Y + 6.0f;
			Wui::Label(ctx, { panel.X + 8.0f, rowY + 2.0f },
				Wui::Tr("viewport.filter.title", "(Selection Filter)"), theme.TextMuted, 12.0f);
			rowY += 22.0f;

			const float presetBtnW = (panel.W - 20) * 0.5f;
			float pBtnX = panel.X + 8.0f;
			if (Wui::Button(ctx, Wui::HashId("viewport.filter.preset_all"), { pBtnX, rowY, presetBtnW, 24 }, Wui::Tr("viewport.filter.all", "Select all"), theme))
			{
				curFilter.SetLayerSelectable(Layer_All, true);
			}
			Wui::Tooltip(ctx, { pBtnX, rowY, presetBtnW, 24 }, Wui::GetLanguage().rfind("zh", 0) == 0
				? "所有分类都可选，保留锁定和可见性设置。" : "Enable all categories. Keep locks and visibility.");
			pBtnX += presetBtnW + 4;
			if (Wui::Button(ctx, Wui::HashId("viewport.filter.preset_actors"), { pBtnX, rowY, presetBtnW, 24 }, Wui::Tr("viewport.filter.actors", "Characters only"), theme))
			{
				for (uint32_t mask : allFilterLayers)
					curFilter.SetLayerSelectable(mask, mask == Layer_Actor);
			}
			pBtnX = panel.X + 8;
			rowY += 28;
			if (Wui::Button(ctx, Wui::HashId("viewport.filter.preset_lock_bg"), { pBtnX, rowY, presetBtnW, 24 }, Wui::Tr("viewport.filter.background_lock", "Lock background"), theme))
			{
				curFilter.SetLayerLocked(Layer_Background, true);
				curFilter.SetLayerLocked(Layer_Decor, true);
			}
			pBtnX += presetBtnW + 4;
			if (Wui::Button(ctx, Wui::HashId("viewport.filter.preset_reset"), { pBtnX, rowY, presetBtnW, 24 }, Wui::GetLanguage().rfind("zh", 0) == 0 ? "重置并清除锁定" : "Reset and unlock", theme))
			{
				curFilter.Reset();
			}
			Wui::Tooltip(ctx, { pBtnX, rowY, presetBtnW, 24 }, Wui::GetLanguage().rfind("zh", 0) == 0
				? "显示所有分类、恢复全选并清除全部分类锁定。" : "Show and enable all categories, and remove all category locks.");
			rowY += 28;

			Wui::PanelBackground(ctx, { panel.X + 6.0f, rowY, panel.W - 12.0f, 1.0f }, theme.Border, 0.0f);
			rowY += 4.0f;

			Wui::Label(ctx, { panel.X + 12.0f, rowY + 2.0f }, Wui::Tr("viewport.filter.layers", "Layers"), theme.TextMuted, 11.0f);
			Wui::Label(ctx, { panel.X + 152.0f, rowY + 2.0f }, Wui::Tr("viewport.filter.selectable", "Selectable"), theme.TextMuted, 11.0f);
			Wui::Label(ctx, { panel.X + 248.0f, rowY + 2.0f }, Wui::Tr("viewport.filter.lock", "Lock"), theme.TextMuted, 11.0f);
			rowY += 18.0f;

			struct LayerDef {
				std::string Name;
				uint32_t Mask;
				std::string Tip;
			};
			const LayerDef layerDefs[] = {
				{ Wui::Tr("viewport.filter.actor", "Actor"),     Layer_Actor,      Wui::Tr("viewport.filter.actor_tip", "Dynamic bodies, character controllers, players, and monsters") },
				{ Wui::Tr("viewport.filter.light", "Light"),          Layer_Light,      Wui::Tr("viewport.filter.light_tip", "Directional, point, and 2D polygon lights") },
				{ Wui::Tr("viewport.filter.trigger", "Trigger"),      Layer_Trigger,    Wui::Tr("viewport.filter.trigger_tip", "Sensor volumes that trigger events.") },
				{ Wui::Tr("viewport.filter.collider", "Collider"),     Layer_Collider,   Wui::Tr("viewport.filter.collider_tip", "Static collision boxes and rigid-body shells") },
				{ Wui::Tr("viewport.filter.decor", "Decoration"),     Layer_Decor,      Wui::Tr("viewport.filter.decor_tip", "Tilemaps and decorations") },
				{ Wui::Tr("viewport.filter.bg", "Background"), Layer_Background, Wui::Tr("viewport.filter.bg_tip", "2D parallax layers, distant backgrounds, and skyboxes") },
				{ Wui::Tr("viewport.filter.ui", "UI"),         Layer_UI,         Wui::Tr("viewport.filter.ui_tip", "UI and HUD") }
			};

			Wui::WuiId baseId = Wui::HashId("viewport.filter.layer_items");
			for (const auto& item : layerDefs)
			{
				const Wui::WuiRect rowRect { panel.X + 6.0f, rowY, panel.W - 12.0f, popupRowH };
				Wui::Tooltip(ctx, rowRect, item.Tip);

				Wui::Label(ctx, { panel.X + 10.0f, rowY + 3.0f }, item.Name, theme.Text, 12.0f);

				bool selectable = curFilter.IsLayerSelectable(item.Mask);
				const bool prevSelectable = selectable;
				Wui::WuiRect selRect { panel.X + 148, rowY + 1, 88, 20.0f };
				if (Wui::Checkbox(ctx, baseId++, selRect, Wui::Tr("viewport.filter.select", "Select"), selectable, theme))
				{
					if (selectable != prevSelectable)
						curFilter.SetLayerSelectable(item.Mask, selectable);
				}

				bool locked = curFilter.IsLayerLocked(item.Mask);
				const bool prevLocked = locked;
				Wui::WuiRect lockRect { panel.X + 244, rowY + 1, 84, 20.0f };
				if (Wui::Checkbox(ctx, baseId++, lockRect, Wui::Tr("viewport.filter.lock", "Lock"), locked, theme))
				{
					if (locked != prevLocked)
						curFilter.SetLayerLocked(item.Mask, locked);
				}

				rowY += popupRowH;
			}

			Wui::EndAutoPopup(ctx, filterPopup, theme);
			if (ctx.IsKeyPressed(KeyCodes::Escape))
				ctx.ClosePopup(filterPopup);
		}

		{
		if (!play)
		{
			const Wui::GizmoCamera axisCamera = m_Host.GetGizmoCamera();
			const Wui::WuiRect axisRect = ViewChrome::DrawAxisIndicator(ctx, sceneRect,
				axisCamera.Right, axisCamera.Up);
			float axisYaw = 0.0f;
			float axisPitch = 0.0f;
			ViewChrome::BasisYawPitch(axisCamera.Forward, &axisYaw, &axisPitch);
			ViewChrome::RegisterAxisNode(axisRect, "viewport.axis",
				Wui::Tr("viewport.axis", "Viewport axes"),
				ViewChrome::AxisReadout(axisYaw, axisPitch, !m_Host.IsViewportCamera3D()),
				Wui::Tr("viewport.axis.tooltip",
					"World axes drawn in the corner of the viewport: X red, Y green, Z blue. "
					"They follow the viewport camera; in 2D orthographic views only X and Y are visible."));
			ctx.RegisterOverlayRect(axisRect);
		}
		}
		ctx.PopOverlay();

		const bool hovered = ctx.IsHovered(rect);
		if (ctx.IsClicked(rect) || ctx.IsClicked(rect, 1) || ctx.IsClicked(rect, 2))
			ctx.SetFocus(Wui::HashId("viewport"));
		const bool focused = ctx.Focus() == Wui::HashId("viewport");
		glm::vec2 bounds[2] = { { sceneRect.X, sceneRect.Y },
			{ sceneRect.X + sceneRect.W, sceneRect.Y + sceneRect.H } };
		m_Host.SetViewportState(focused, hovered, { sceneRect.W, sceneRect.H }, bounds);

		const bool bannerVisible = m_Host.ExternalSceneChanged() && !m_Host.IsPlaying() && !m_Host.IsSimulating();
		const float bannerWidth = std::min(sceneRect.W - 24.0f, 470.0f);
		const Wui::WuiRect bannerRect { sceneRect.X + (sceneRect.W - bannerWidth) * 0.5f, sceneRect.Y + 10.0f,
			bannerWidth, 26.0f };
		const bool overBanner = bannerVisible && ctx.IsHovered(bannerRect);

		bool gizmoEngaged = false;
		Entity selected = m_Host.GetSelectedEntity();
		const auto finishGizmo = [&]() {
			if (!m_GizmoActive) return;
			m_GizmoActive = false;
			auto collider = std::move(m_ColliderBefore);
			auto owner = m_GizmoOwner;
			m_GizmoOwner = {};
			const auto scene = m_Host.GetActiveScene();
			if (!scene || !owner.IsValid() || owner.GetScene() != scene.get() || scene->IsPendingDestroy(owner) || scene->IsActive()
				|| !owner.HasComponent<UUIDComponent>() || !owner.HasComponent<TransformComponent>()) return;
			if (collider)
			{
				const auto after = ViewportColliderGeometry::Read(owner);
				if (after.ChangedFrom(*collider))
				{
					m_Host.PushCommand(std::make_unique<EditColliderGeometry>(scene, owner, *collider, after));
					m_Host.MarkDocumentDirty();
				}
				return;
			}
			const auto& after = owner.GetComponent<TransformComponent>();
			if (after.Location == m_GizmoBefore.Location && after.Rotation == m_GizmoBefore.Rotation
				&& after.Scale == m_GizmoBefore.Scale) return;
			m_Host.PushCommand(std::make_unique<EntityTransformCommand>(owner, m_GizmoBefore, after, "Gizmo Transform"));
			m_Host.MarkDocumentDirty();
			if (auto* seq = m_Host.GetSequencerPanel(); seq && seq->IsAutoKeyEnabled() && seq->HasLoadedSequence())
				seq->RecordTransformKeyForEntity(owner, &m_Host);
		};
		if (!ctx.Input().MouseDown[0]) m_GizmoAwaitRelease = false;
		if (m_GizmoActive && (selected != m_GizmoOwner || !selected.IsValid() || play || m_Host.IsReadOnlyMode()
			|| m_Host.GetEditorToolMode() != EditorToolMode::Select || !m_Host.HasRenderedScene()
			|| selected.GetScene() != m_Host.GetActiveScene().get()
			|| m_Host.IsEditingCollider() != static_cast<bool>(m_ColliderBefore)))
		{
			finishGizmo();
			m_GizmoAwaitRelease = ctx.Input().MouseDown[0];
		}
		const Wui::WuiRect previewRect = CameraPreviewRect(sceneRect);
		const std::string previewLabel = m_Host.CameraPreviewLabel();
		const bool previewVisible = m_Host.IsCameraPreviewEnabled() &&
			m_Host.GetCameraPreviewTextureId() != 0 && !previewLabel.empty();
		const bool overPreview = previewVisible && ctx.IsHovered(previewRect);
		const bool clothTool = HandleClothTool(m_Host, ctx, sceneRect, selected, m_ClothStroke, overBanner || overPreview);
		if (clothTool || poseRigManipActive) finishGizmo();
		if (!clothTool && !play && m_Host.GetEditorToolMode() == EditorToolMode::Select && selected.IsValid() && selected.GetScene() == m_Host.GetActiveScene().get() &&
			selected.HasComponent<TransformComponent>() && m_Host.HasRenderedScene())
		{
			Wui::ClipScope viewportClip(ctx, sceneRect);

			auto& transform = selected.GetComponent<TransformComponent>();
			const TransformComponent before = transform;
			const bool editingCollider = m_Host.IsEditingCollider();
			const auto colliderBefore = editingCollider ? ViewportColliderGeometry::Read(selected) : ViewportColliderGeometry{};
			bool nowUsing = false;

			const uint32_t entLayer = SelectionFilter::ClassifyEntityLayer(selected, *selected.GetScene());
			const bool isLocked = m_Host.GetSelectionFilter().IsLayerLocked(entLayer);
			if (m_GizmoActive && (isLocked || (m_ColliderBefore && m_ColliderBefore->Kind != colliderBefore.Kind)))
			{
				finishGizmo();
				m_GizmoAwaitRelease = ctx.Input().MouseDown[0];
			}
			const bool allowManipulation = !m_Host.IsReadOnlyMode() && !isLocked && !m_GizmoAwaitRelease &&
				!ctx.IsTextInputActive() && !Wui::WuiTextFocus::Get().BlocksShortcuts() && (m_GizmoActive || hovered);

			if (poseRigManipActive && selected.GetScene() != nullptr)
			{
				m_GizmoActive = false;
				Scene& activeSc = *selected.GetScene();
				const entt::registry& readReg = std::as_const(activeSc).GetRegistry();
				const entt::entity entH = static_cast<entt::entity>(selected);

				if (activePoseTarget == PoseRigTargetMode::FabrikTarget)
				{
					if (const auto* fbRead = readReg.try_get<FabrikIkComponent>(entH))
					{
						entt::entity linkedTarget = entt::null;
						const glm::vec3 curTarget = ResolveEffectiveIkTargetPos(readReg, fbRead->TargetEntityUuid, fbRead->TargetWorldPos, &linkedTarget);
						TransformComponent targetXf;
						targetXf.SetLocation(curTarget);
						targetXf.RecalculateTransform();
						nowUsing = Wui::ManipulateGizmo(m_Host.GetGizmoCamera(), Wui::GizmoOperation::Translate,
							targetXf, sceneRect, ctx, allowManipulation);
						if (allowManipulation && !play && !simulate && !activeSc.IsActive()
							&& glm::length(targetXf.Location - curTarget) > 1e-6f)
						{
							// Edit-mode only: scene is inactive before writing IK target & optional linked entity.
							entt::registry& mutReg = activeSc.GetRegistry();
							if (auto* fb = mutReg.try_get<FabrikIkComponent>(entH))
								fb->TargetWorldPos = targetXf.Location;
							MoveEntityToWorldPos(mutReg, linkedTarget, targetXf.Location);
							if (rigModelInfo.Model)
							{
								const auto& baseTrs = m_PoseBaseCache[rigHandleRaw];
								ApplyImmediateIkPreview(activeSc, entH, *rigModelInfo.Model, rigModelInfo.SkinIndex, rigEntityWorld,
									baseTrs.Translations, baseTrs.Rotations, baseTrs.Scales,
									m_PoseBoneOffsets[rigHandleRaw], m_PoseWrittenMatrixHash[rigHandleRaw],
									rigNodeModel, rigMeshWorld, &m_PoseOverrideEntities);
							}
							m_Host.MarkDocumentDirty();
						}
						gizmoEngaged = nowUsing;
					}
				}
				else if (activePoseTarget == PoseRigTargetMode::AimTarget)
				{
					if (const auto* aimRead = readReg.try_get<AimIkComponent>(entH))
					{
						entt::entity linkedTarget = entt::null;
						const glm::vec3 curTarget = ResolveEffectiveIkTargetPos(readReg, aimRead->TargetEntityUuid, aimRead->TargetWorldPos, &linkedTarget);
						TransformComponent targetXf;
						targetXf.SetLocation(curTarget);
						targetXf.RecalculateTransform();
						nowUsing = Wui::ManipulateGizmo(m_Host.GetGizmoCamera(), Wui::GizmoOperation::Translate,
							targetXf, sceneRect, ctx, allowManipulation);
						if (allowManipulation && !play && !simulate && !activeSc.IsActive()
							&& glm::length(targetXf.Location - curTarget) > 1e-6f)
						{
							// Edit-mode only: scene is inactive before writing IK target & optional linked entity.
							entt::registry& mutReg = activeSc.GetRegistry();
							if (auto* aim = mutReg.try_get<AimIkComponent>(entH))
								aim->TargetWorldPos = targetXf.Location;
							MoveEntityToWorldPos(mutReg, linkedTarget, targetXf.Location);
							if (rigModelInfo.Model)
							{
								const auto& baseTrs = m_PoseBaseCache[rigHandleRaw];
								ApplyImmediateIkPreview(activeSc, entH, *rigModelInfo.Model, rigModelInfo.SkinIndex, rigEntityWorld,
									baseTrs.Translations, baseTrs.Rotations, baseTrs.Scales,
									m_PoseBoneOffsets[rigHandleRaw], m_PoseWrittenMatrixHash[rigHandleRaw],
									rigNodeModel, rigMeshWorld, &m_PoseOverrideEntities);
							}
							m_Host.MarkDocumentDirty();
						}
						gizmoEngaged = nowUsing;
					}
				}
				else if (activePoseTarget == PoseRigTargetMode::BoneNode && rigModelInfo.Model
					&& m_PoseRigSelectedBone >= 0 && static_cast<size_t>(m_PoseRigSelectedBone) < rigNodeModel.size())
				{
					const size_t bIdx = static_cast<size_t>(m_PoseRigSelectedBone);
					const glm::mat4 boneWorldMat = rigEntityWorld * rigNodeModel[bIdx];
					const glm::vec3 boneWorldPos(boneWorldMat[3]);
					const glm::quat boneWorldRot = ExtractUnitRotation(boneWorldMat);

					TransformComponent boneXf;
					boneXf.SetLocation(boneWorldPos);
					boneXf.SetRotationQuat(boneWorldRot);
					boneXf.RecalculateTransform();
					nowUsing = Wui::ManipulateGizmo(m_Host.GetGizmoCamera(), Wui::GizmoOperation::Rotate,
						boneXf, sceneRect, ctx, allowManipulation);
					if (allowManipulation && nowUsing && ctx.Input().MouseDown[0])
					{
						const glm::quat nextRot = SafeNormalizeQuat(boneXf.Rotation);
						if (std::abs(glm::dot(boneWorldRot, nextRot)) < 0.9999995f)
						{
							const int32_t parentIdx = rigModelInfo.Model->Nodes[bIdx].Parent;
							const glm::mat4 parentWorldMat = (parentIdx >= 0 && static_cast<size_t>(parentIdx) < rigNodeModel.size())
								? (rigEntityWorld * rigNodeModel[static_cast<size_t>(parentIdx)]) : rigEntityWorld;
							const glm::quat parentWorldRot = ExtractUnitRotation(parentWorldMat);
							const glm::quat newLocalRot = SafeNormalizeQuat(glm::inverse(parentWorldRot) * nextRot);
							const auto& baseTrs = m_PoseBaseCache[rigHandleRaw];
							const glm::quat baseLocalRot = (bIdx < baseTrs.Rotations.size())
								? SafeNormalizeQuat(baseTrs.Rotations[bIdx])
								: SafeNormalizeQuat(rigModelInfo.Model->Nodes[bIdx].Rotation);
							const glm::quat newOffset = SafeNormalizeQuat(glm::inverse(baseLocalRot) * newLocalRot);
							if (std::isfinite(newOffset.w) && std::isfinite(newOffset.x) && std::isfinite(newOffset.y) && std::isfinite(newOffset.z))
							{
								m_PoseBoneOffsets[rigHandleRaw][m_PoseRigSelectedBone] = newOffset;
								if (rigHasFabrik || rigHasAim)
								{
									ApplyImmediateIkPreview(activeSc, entH, *rigModelInfo.Model, rigModelInfo.SkinIndex, rigEntityWorld,
										baseTrs.Translations, baseTrs.Rotations, baseTrs.Scales,
										m_PoseBoneOffsets[rigHandleRaw], m_PoseWrittenMatrixHash[rigHandleRaw],
										rigNodeModel, rigMeshWorld, &m_PoseOverrideEntities);
								}
								else
								{
									std::vector<glm::quat> r = baseTrs.Rotations;
									for (const auto& [oIdx, oQ] : m_PoseBoneOffsets[rigHandleRaw])
									{
										if (oIdx >= 0 && static_cast<size_t>(oIdx) < r.size())
											r[static_cast<size_t>(oIdx)] = SafeNormalizeQuat(r[static_cast<size_t>(oIdx)] * oQ);
									}
									ResolveNodeHierarchyMatrices(*rigModelInfo.Model, rigModelInfo.SkinIndex,
										baseTrs.Translations, r, baseTrs.Scales, rigNodeModel, rigMeshWorld);
									CommitPosedBoneMatrices(activeSc, entH, *rigModelInfo.Model, rigModelInfo.SkinIndex,
										rigNodeModel, rigMeshWorld, m_PoseWrittenMatrixHash[rigHandleRaw], &m_PoseOverrideEntities);
								}
								m_Host.MarkDocumentDirty();
							}
						}
					}
					gizmoEngaged = nowUsing;
				}
			}
			else
			{
			if (m_Host.IsEditingCollider())
			{
				if (selected.HasComponent<BoxCollider2DComponent>())
				{
					auto& box = selected.GetComponent<BoxCollider2DComponent>();
					nowUsing = Wui::ManipulateBoxCollider2D(m_Host.GetGizmoCamera(), transform, box.Offset, box.Size, sceneRect, ctx, allowManipulation);
				}
				else if (selected.HasComponent<CircleCollider2DComponent>())
				{
					auto& circle = selected.GetComponent<CircleCollider2DComponent>();
					nowUsing = Wui::ManipulateCircleCollider2D(m_Host.GetGizmoCamera(), transform, circle.Offset, circle.Radius, sceneRect, ctx, allowManipulation);
				}
				else if (selected.HasComponent<CapsuleCollider2DComponent>())
				{
					auto& cap = selected.GetComponent<CapsuleCollider2DComponent>();
					nowUsing = Wui::ManipulateCapsuleCollider2D(m_Host.GetGizmoCamera(), transform, cap.Offset, cap.Radius, cap.Length, cap.Direction, sceneRect, ctx, allowManipulation);
				}
				else if (selected.HasComponent<PolygonCollider2DComponent>())
				{
					auto& poly = selected.GetComponent<PolygonCollider2DComponent>();
					nowUsing = ManipulatePolygonCollider2D(m_Host.GetGizmoCamera(), transform, poly, sceneRect, ctx, allowManipulation);
				}
				else if (selected.HasComponent<ChainCollider2DComponent>())
				{
					auto& chain = selected.GetComponent<ChainCollider2DComponent>();
					nowUsing = ManipulateChainCollider2D(m_Host.GetGizmoCamera(), transform, chain, sceneRect, ctx, allowManipulation);
				}
			}
			else if (m_Host.GetGizmoOperation() == Wui::GizmoOperation::Rect)
			{
				glm::vec2 pivot { 0.5f, 0.5f };
				glm::vec2 baseSize { 1.0f, 1.0f };
				if (selected.HasComponent<SpriteComponent>())
				{
					auto& spr = selected.GetComponent<SpriteComponent>();
					nowUsing = Wui::ManipulateRect2D(m_Host.GetGizmoCamera(), transform, spr.Pivot, baseSize, sceneRect, ctx, allowManipulation);
				}
				else if (selected.HasComponent<TilemapComponent>())
				{
					auto& tmComp = selected.GetComponent<TilemapComponent>();
					float mapW = 16.0f, mapH = 16.0f;
					if (tmComp.Tilemap.HasPath())
					{
						const std::string tmP = StringPool::Get().PathOf(tmComp.Tilemap.Path);
						if (auto tm = Tilemap::GetOrLoad(tmP))
						{
							mapW = static_cast<float>(tm->GetWidth()) * (tmComp.CellSize.x > 0.0f ? tmComp.CellSize.x : tm->GetCellSize().x);
							mapH = static_cast<float>(tm->GetHeight()) * (tmComp.CellSize.y > 0.0f ? tmComp.CellSize.y : tm->GetCellSize().y);
						}
					}
					nowUsing = Wui::ManipulateRect2D(m_Host.GetGizmoCamera(), transform, pivot, { mapW, mapH }, sceneRect, ctx, allowManipulation);
				}
				else
				{
					nowUsing = Wui::ManipulateRect2D(m_Host.GetGizmoCamera(), transform, pivot, baseSize, sceneRect, ctx, allowManipulation);
				}
			}
			else
			{
				nowUsing = Wui::ManipulateGizmo(m_Host.GetGizmoCamera(),
					m_Host.GetGizmoOperation(), transform, sceneRect, ctx,
					/*allowManipulation=*/allowManipulation);
			}
			if (nowUsing && !editingCollider && m_Host.IsPixelSnapEnabled())
			{
				const float ppu = m_Host.GetPixelSnapPpu();
				transform.Location.x = std::round(transform.Location.x * ppu) / ppu;
				transform.Location.y = std::round(transform.Location.y * ppu) / ppu;
			}
			if (selected.HasComponent<FreeformLight2DComponent>())
			{
				auto& light = selected.GetComponent<FreeformLight2DComponent>();
				const bool lightUsing = ManipulateFreeformLight2D(m_Host.GetGizmoCamera(), transform, light, sceneRect, ctx, allowManipulation);
				if (lightUsing) nowUsing = true;
			}
			if (selected.HasComponent<AudioSourceComponent>())
			{
				auto& audioSrc = selected.GetComponent<AudioSourceComponent>();
				if (audioSrc.Spatial3D)
				{
					const float beforeMin = audioSrc.MinDistance;
					const float beforeMax = audioSrc.MaxDistance;
					const bool audioUsing = Wui::ManipulateAudioSource3D(m_Host.GetGizmoCamera(), transform,
						audioSrc.MinDistance, audioSrc.MaxDistance, sceneRect, ctx, allowManipulation);
					if (audioUsing)
					{
						nowUsing = true;
						if (!m_AudioGizmoActive)
						{
							m_AudioGizmoActive = true;
							m_AudioGizmoBeforeMin = beforeMin;
							m_AudioGizmoBeforeMax = beforeMax;
						}
						if (audioSrc.MinDistance != beforeMin || audioSrc.MaxDistance != beforeMax)
						{
							m_Host.MarkDocumentDirty();
						}
					}
					else if (m_AudioGizmoActive)
					{
						m_AudioGizmoActive = false;
						if (audioSrc.MinDistance != m_AudioGizmoBeforeMin || audioSrc.MaxDistance != m_AudioGizmoBeforeMax)
						{
							m_Host.MarkDocumentDirty();
						}
					}
				}
			}
			gizmoEngaged = nowUsing;
			// Manipulators report hover as well as an active drag. Only a press
			// starts a transaction. Release commits even while still hovering.
			if (!m_GizmoActive && nowUsing && allowManipulation && ctx.Input().MouseClicked[0])
			{
				m_GizmoActive = true;
				m_GizmoOwner = selected;
				m_GizmoBefore = before;
				if (editingCollider) m_ColliderBefore = std::make_shared<ViewportColliderGeometry>(colliderBefore);
			}
			if (m_GizmoActive && (!ctx.Input().MouseDown[0] || ctx.Input().MouseReleased[0] || !nowUsing))
				finishGizmo();
			}
		}
		const bool isPainterMode = (m_Host.GetEditorToolMode() == EditorToolMode::PhysicsPainter);
		if (!clothTool && !play && !ctx.Input().Alt && !ctx.IsKeyPressed(KeyCodes::Space) && ctx.IsClicked(sceneRect) && !m_GizmoActive && !gizmoEngaged && !overPreview && !overBanner && m_Host.GetEditorToolMode() == EditorToolMode::Select)
		{
			bool poseJointPicked = false;
			if (showPoseRigBar && m_PoseRigMode && activePoseTarget == PoseRigTargetMode::BoneNode
				&& rigModelInfo.Model && !rigNodeModel.empty() && !rigModelInfo.SelectableBones.empty())
			{
				const glm::vec2 mousePosJ = ctx.Input().MousePos;
				const Wui::GizmoCamera jointCam = m_Host.GetGizmoCamera();
				ViewportOcclusionHelper jointOcc;
				jointOcc.EnsureInit(rigScene, m_Host.HasRenderedScene(), jointCam, sceneRect, rigHandle);
				int32_t bestBone = -1;
				float bestScreenDist = 18.0f;
				float bestCamDist = 1e9f;
				for (int32_t bNode : rigModelInfo.SelectableBones)
				{
					if (bNode < 0 || static_cast<size_t>(bNode) >= rigNodeModel.size())
						continue;
					const glm::vec3 jWorld = glm::vec3(rigEntityWorld * rigNodeModel[static_cast<size_t>(bNode)][3]);
					if (jointOcc.IsOccluded(jWorld, false, 0.0f, rigHandle))
						continue;
					const glm::vec4 clip = jointCam.ViewProjection * glm::vec4(jWorld, 1.0f);
					if (clip.w <= 0.05f)
						continue;
					const glm::vec2 ndc { clip.x / clip.w, clip.y / clip.w };
					const glm::vec2 sp {
						sceneRect.X + (ndc.x + 1.0f) * 0.5f * sceneRect.W,
						sceneRect.Y + (1.0f - ndc.y) * 0.5f * sceneRect.H
					};
					const float sDist = glm::length(mousePosJ - sp);
					const float cDist = glm::distance(jointCam.Position, jWorld);
					if (sDist <= 18.0f && (sDist + 4.0f < bestScreenDist || (std::abs(sDist - bestScreenDist) <= 4.0f && cDist < bestCamDist)))
					{
						bestScreenDist = sDist;
						bestCamDist = cDist;
						bestBone = bNode;
					}
				}
				if (bestBone >= 0)
				{
					m_PoseRigSelectedBone = bestBone;
					m_PoseRigTarget = PoseRigTargetMode::BoneNode;
					poseJointPicked = true;
				}
			}
			if (!poseJointPicked)
			{
			const glm::vec2 local = ctx.Input().MousePos - glm::vec2 { sceneRect.X, sceneRect.Y };
			Entity picked = m_Host.PickEntityAt(local);

			const glm::vec2 mousePos = ctx.Input().MousePos;
			const Wui::GizmoCamera pickCamera = m_Host.GetGizmoCamera();
			const float ndcX = ((mousePos.x - sceneRect.X) / sceneRect.W) * 2.0f - 1.0f;
			const float ndcY = 1.0f - ((mousePos.y - sceneRect.Y) / sceneRect.H) * 2.0f;
			const glm::mat4 invVP = glm::inverse(pickCamera.ViewProjection);
			glm::vec4 nearPointClip(ndcX, ndcY, -1.0f, 1.0f);
			glm::vec4 farPointClip(ndcX, ndcY, 1.0f, 1.0f);
			glm::vec4 nearPointWorld = invVP * nearPointClip;
			glm::vec4 farPointWorld = invVP * farPointClip;
			if (std::abs(nearPointWorld.w) > 1e-6f) nearPointWorld /= nearPointWorld.w;
			if (std::abs(farPointWorld.w) > 1e-6f) farPointWorld /= farPointWorld.w;
			glm::vec3 rayOrigin = pickCamera.Position;
			glm::vec3 rayDir = glm::normalize(glm::vec3(farPointWorld) - rayOrigin);
			if (pickCamera.IsOrthographic)
			{
				rayOrigin = glm::vec3(nearPointWorld);
				rayDir = pickCamera.Forward;
			}

			Entity bestAreaEntity;
			float bestDist = 1e9f;
			bool hitBadge = false;

			const Ref<Scene> activeScene = m_Host.GetActiveScene();
			const auto& filter = m_Host.GetSelectionFilter();
			const auto eligible = [&](Entity candidate) {
				return activeScene && filter.CanSelectEntity(candidate, *activeScene);
			};
			if (!eligible(picked)) picked = {};
			if (activeScene)
			{
				const auto& reg = std::as_const(*activeScene).GetRegistry();
				for (auto [h, areaComp] : reg.view<NavMeshAreaModifierComponent>().each())
				{
					const auto* xform = reg.try_get<TransformComponent>(h);
					if (!xform || !eligible(Entity(activeScene.get(), h))) continue;

					const glm::vec3 modCenter(WorldMatrixOf(reg, h)[3]);
					const glm::vec4 clipPos = pickCamera.ViewProjection * glm::vec4(modCenter, 1.0f);
					if (clipPos.w > 0.05f)
					{
						const glm::vec2 ndc { clipPos.x / clipPos.w, clipPos.y / clipPos.w };
						const glm::vec2 sp {
							sceneRect.X + (ndc.x + 1.0f) * 0.5f * sceneRect.W,
							sceneRect.Y + (1.0f - ndc.y) * 0.5f * sceneRect.H
						};
						const float screenDist = glm::length(mousePos - sp);
						if (screenDist <= 18.0f && screenDist < bestDist)
						{
							bestDist = screenDist;
							bestAreaEntity = Entity(activeScene.get(), h);
							hitBadge = true;
						}
					}

					if (!hitBadge)
					{
						const glm::mat4 localMat = WorldMatrixOf(reg, h);
						if (std::abs(glm::determinant(localMat)) < 1e-10f) continue;
						const glm::mat4 invWorld = glm::inverse(localMat);
						const glm::vec3 localOrig = glm::vec3(invWorld * glm::vec4(rayOrigin, 1.0f));
						const glm::vec3 localDir(invWorld * glm::vec4(rayDir, 0.0f));
						const glm::vec3 bMin = -areaComp.Extents;
						const glm::vec3 bMax = areaComp.Extents;
						float tmin = 0.0f;
						float tmax = 2000.0f;
						bool hitBox = true;
						for (int i = 0; i < 3; ++i)
						{
							if (std::abs(localDir[i]) < 1e-6f)
							{
								if (localOrig[i] < bMin[i] || localOrig[i] > bMax[i]) { hitBox = false; break; }
							}
							else
							{
								const float invD = 1.0f / localDir[i];
								float t1 = (bMin[i] - localOrig[i]) * invD;
								float t2 = (bMax[i] - localOrig[i]) * invD;
								if (t1 > t2) std::swap(t1, t2);
								tmin = std::max(tmin, t1);
								tmax = std::min(tmax, t2);
								if (tmin > tmax) { hitBox = false; break; }
							}
						}
						if (hitBox && tmax > 0.0f)
						{
							const float hitT = (tmin > 0.0f) ? tmin : tmax;
							if (hitT < bestDist)
							{
								bestDist = hitT;
								bestAreaEntity = Entity(activeScene.get(), h);
							}
						}
					}
				}
			}

			if (bestAreaEntity.IsValid())
			{
				picked = bestAreaEntity;
			}

			if (!picked.IsValid() && activeScene)
			{
				std::vector<uint32_t> octreeCandidates;
				activeScene->GetOctree().QueryRay(rayOrigin, rayDir, 2000.0f, octreeCandidates);
				float bestOctreeDist = 1e9f;
				Entity bestOctreeEntity;
				const auto& reg = std::as_const(*activeScene).GetRegistry();
				for (uint32_t entId : octreeCandidates)
				{
					entt::entity h = static_cast<entt::entity>(entId);
					if (!reg.valid(h)) continue;
					const auto* xform = reg.try_get<TransformComponent>(h);
					if (!xform || !eligible(Entity(activeScene.get(), h))) continue;

					glm::vec3 bMin(-0.5f);
					glm::vec3 bMax(0.5f);
					if (const auto* boxCol = reg.try_get<BoxCollider3DComponent>(h))
					{
						bMin = boxCol->Offset - boxCol->HalfExtents;
						bMax = boxCol->Offset + boxCol->HalfExtents;
					}

					const glm::mat4 localMat = WorldMatrixOf(reg, h);
					if (std::abs(glm::determinant(localMat)) < 1e-10f) continue;
					const glm::mat4 invWorld = glm::inverse(localMat);
					const glm::vec3 localOrig = glm::vec3(invWorld * glm::vec4(rayOrigin, 1.0f));
					const glm::vec3 localDir(invWorld * glm::vec4(rayDir, 0.0f));
					float tmin = 0.0f;
					float tmax = 2000.0f;
					bool hitBox = true;
					for (int i = 0; i < 3; ++i)
					{
						if (std::abs(localDir[i]) < 1e-6f)
						{
							if (localOrig[i] < bMin[i] || localOrig[i] > bMax[i]) { hitBox = false; break; }
						}
						else
						{
							const float invD = 1.0f / localDir[i];
							float t1 = (bMin[i] - localOrig[i]) * invD;
							float t2 = (bMax[i] - localOrig[i]) * invD;
							if (t1 > t2) std::swap(t1, t2);
							tmin = std::max(tmin, t1);
							tmax = std::min(tmax, t2);
							if (tmin > tmax) { hitBox = false; break; }
						}
					}
					if (hitBox && tmax > 0.0f)
					{
						const float hitT = (tmin > 0.0f) ? tmin : tmax;
						if (hitT < bestOctreeDist)
						{
							bestOctreeDist = hitT;
							bestOctreeEntity = Entity(activeScene.get(), h);
						}
					}
				}
				if (bestOctreeEntity.IsValid() && bestOctreeDist < bestDist)
				{
					picked = bestOctreeEntity;
				}
			}

			if (std::getenv("WLD_TRACE_UI"))
				WLD_CORE_INFO("[ui] viewport click local=({0},{1}) sceneRect=({2},{3},{4},{5}) -> handle={6} valid={7}",
					local.x, local.y, sceneRect.X, sceneRect.Y, sceneRect.W, sceneRect.H,
					picked.IsValid() ? static_cast<uint32_t>(static_cast<entt::entity>(picked)) : 0u,
					picked.IsValid() ? 1 : 0);
			m_Host.SetSelectedEntity(picked);
			}
		}

// ----------------------------------------------------------------------------
		const bool isLandscapeMode = (m_Host.GetEditorToolMode() == EditorToolMode::Landscape);
		const bool textFocusActive = ctx.IsTextInputActive() || Wui::WuiTextFocus::Get().BlocksShortcuts();
		const bool keyboardOwner = ctx.KeyboardPanel() == ctx.BindingScope() && !textFocusActive &&
			!ctx.HasOpenPopup() && !ctx.Modal();
		if (keyboardOwner && !m_Host.IsReadOnlyMode() && !m_GizmoActive && !m_GizmoAwaitRelease &&
			ctx.WasKeyPressed(KeyCodes::Delete))
		{
			const auto scene = m_Host.GetActiveScene();
			Entity target = m_Host.GetSelectedEntity();
			if (scene && target.IsValid() && target.GetScene() == scene.get() && !scene->IsPendingDestroy(target) &&
				!m_Host.GetSelectionFilter().IsLayerLocked(SelectionFilter::ClassifyEntityLayer(target, *scene)))
			{
				m_Host.GetCommandHistory().PushAndExecute(std::make_unique<EntityDestroyCommand>(target, "Destroy Entity"));
				m_Host.SetSelectedEntity({});
				m_Host.MarkDocumentDirty();
				workspace.Activate = true;
				return;
			}
		}
		if (!play && !textFocusActive && isLandscapeMode && focused)
		{
			TerrainPanel* tp = m_Host.GetTerrainPanel();
			if (tp)
			{
				const bool shift = ctx.Input().Shift;
				if (ctx.WasKeyRepeated(KeyCodes::LeftBracket))
				{
					if (shift)
						tp->SetBrushStrength(tp->GetBrushStrength() - 0.05f);
					else
						tp->SetBrushRadius(tp->GetBrushRadius() - 1.0f);
				}
				if (ctx.WasKeyRepeated(KeyCodes::RightBracket))
				{
					if (shift)
						tp->SetBrushStrength(tp->GetBrushStrength() + 0.05f);
					else
						tp->SetBrushRadius(tp->GetBrushRadius() + 1.0f);
				}
			}
		}

		// Each brush starts from the routed press ray. A miss cannot turn into a
		// stroke by sliding over a surface later, even within the same input batch.
		const auto brushInput = [&](const char* name, uint64_t binding, bool enabled) {
			auto input = ctx.RouteDragTarget(Wui::HashId(name), sceneRect, "viewport",
				enabled && !textFocusActive && !m_Host.IsReadOnlyMode() && !clothTool &&
				!m_Host.IsFlyNavigating(), binding);
			if (input.Pressed && !input.Cancelled)
				ctx.SetFocus(Wui::HashId("viewport"));
			return input;
		};
		const auto inBrushArea = [&](glm::vec2 point) {
			return sceneRect.W > 0 && sceneRect.H > 0 && sceneRect.Contains(point) &&
				!(bannerVisible && bannerRect.Contains(point)) && !(previewVisible && previewRect.Contains(point));
		};
		const auto finishTerrain = [&]() {
			if (!m_TerrainStrokeActive) return;
			m_TerrainStrokeActive = false;
			if (m_StrokeTerrain && m_StrokeScene == m_Host.GetActiveScene().get())
			{
				auto afterHeights = m_StrokeTerrain->GetHeightBuffer();
				auto afterSplat = m_StrokeTerrain->GetSplatmapBuffer();
				auto afterHoles = m_StrokeTerrain->GetHoleBuffer();
				if (afterHeights != m_BeforeHeights || afterSplat != m_BeforeSplatmap || afterHoles != m_BeforeHoles)
				{
					m_Host.PushCommand(std::make_unique<TerrainModifyCommand>(
						m_StrokeTerrain,
						std::move(m_BeforeHeights),
						std::move(m_BeforeSplatmap),
						std::move(m_BeforeHoles),
						std::move(afterHeights),
						std::move(afterSplat),
						std::move(afterHoles),
						m_StrokeTab == static_cast<uint8_t>(TerrainToolTab::Paint) ? "Terrain Paint" : "Terrain Sculpt"
					));
					m_Host.MarkDocumentDirty();
				}
			}
			m_StrokeTerrain.reset();
			m_StrokeScene = nullptr;
		};
		bool terrainHeld = false;
		if (!play && isLandscapeMode && m_Host.HasRenderedScene())
		{
			ViewportOcclusionHelper brushOcc;
			const Ref<Scene> occInitScene = m_Host.GetActiveScene();
			const entt::entity occSel = (selected.IsValid() && selected.GetScene() == occInitScene.get())
				? static_cast<entt::entity>(selected) : entt::null;
			Entity terrainEntity;
			Ref<Scene> activeScene = m_Host.GetActiveScene();
			if (activeScene)
			{
				Entity selectedEnt = m_Host.GetSelectedEntity();
				if (selectedEnt.IsValid() && selectedEnt.GetScene() == activeScene.get() && selectedEnt.HasComponent<TerrainComponent>())
				{
					terrainEntity = selectedEnt;
				}
				else
				{
					const auto& registry = std::as_const(*activeScene).GetRegistry();
					for (auto [handle, comp] : registry.view<TerrainComponent>().each())
					{
						terrainEntity = Entity(activeScene.get(), handle);
						break;
					}
				}
			}

			if (terrainEntity.IsValid())
			{
				glm::mat4 terrainWorld = glm::mat4(1.0f);
				if (terrainEntity.HasComponent<TransformComponent>())
				{
					terrainWorld = terrainEntity.GetComponent<TransformComponent>().GetLocalMatrix();
					if (terrainEntity.HasComponent<WorldTransformComponent>())
						terrainWorld = terrainEntity.GetComponent<WorldTransformComponent>().Matrix;
				}

				auto& comp = terrainEntity.GetComponent<TerrainComponent>();
				std::shared_ptr<TerrainData> terrain = TerrainRenderer::GetOrCreateTerrainData(comp.TerrainAsset, comp.CellSize, comp.HeightScale);

				TerrainPanel* terrainPanel = m_Host.GetTerrainPanel();

				const auto toolTab = terrainPanel ? terrainPanel->GetToolTab() : TerrainToolTab::Sculpt;
				const auto sculptMode = terrainPanel ? terrainPanel->GetSculptMode() : TerrainSculptMode::Raise;
				const auto owner = static_cast<uint64_t>(static_cast<entt::entity>(terrainEntity));
				const auto tool = toolTab == TerrainToolTab::Paint && terrainPanel
					? uint64_t(terrainPanel->GetActivePaintLayer()) : uint64_t(sculptMode);
				const auto brush = brushInput("viewport.terrain.brush", owner ^ (tool << 32) ^ (uint64_t(toolTab) << 56)
					^ reinterpret_cast<uintptr_t>(activeScene.get()) ^ reinterpret_cast<uintptr_t>(terrain.get()),
					terrain && terrainPanel && toolTab != TerrainToolTab::Settings && terrainPanel->ObserveTerrain(terrain, comp.TerrainAsset));
				if (brush.Pressed || brush.Cancelled || !brush.Held || m_StrokeTerrain != terrain)
					finishTerrain();
				terrainHeld = brush.Held && !brush.Cancelled;
				const glm::vec2 mousePos = brush.Pressed ? brush.PressPosition : ctx.Input().MousePos;
				if (terrain && inBrushArea(mousePos) && !m_Host.IsFlyNavigating())
				{
					const Wui::GizmoCamera gizmoCamera = m_Host.GetGizmoCamera();
					const float ndcX = ((mousePos.x - sceneRect.X) / sceneRect.W) * 2.0f - 1.0f;
					const float ndcY = 1.0f - ((mousePos.y - sceneRect.Y) / sceneRect.H) * 2.0f;

					const glm::mat4 invVP = glm::inverse(gizmoCamera.ViewProjection);
					glm::vec4 nearPointClip(ndcX, ndcY, -1.0f, 1.0f);
					glm::vec4 farPointClip(ndcX, ndcY, 1.0f, 1.0f);
					glm::vec4 nearPointWorld = invVP * nearPointClip;
					glm::vec4 farPointWorld = invVP * farPointClip;
					if (std::abs(nearPointWorld.w) > 1e-6f) nearPointWorld /= nearPointWorld.w;
					if (std::abs(farPointWorld.w) > 1e-6f) farPointWorld /= farPointWorld.w;

					glm::vec3 rayOrigin = gizmoCamera.Position;
					glm::vec3 rayDir = glm::normalize(glm::vec3(farPointWorld) - rayOrigin);
					if (gizmoCamera.IsOrthographic)
					{
						rayOrigin = glm::vec3(nearPointWorld);
						rayDir = gizmoCamera.Forward;
					}

					const glm::mat4 invTerrainWorld = glm::inverse(terrainWorld);
					const glm::vec3 localOrigin = glm::vec3(invTerrainWorld * glm::vec4(rayOrigin, 1.0f));
					const glm::vec3 localDir = glm::normalize(glm::vec3(invTerrainWorld * glm::vec4(rayDir, 0.0f)));

					TerrainRaycastHit hit;
					const bool hasHit = terrain->Raycast(localOrigin, localDir, 2000.0f, hit);

					if (hasHit)
					{
						const float R = terrainPanel ? terrainPanel->GetBrushRadius() : 15.0f;
						const bool shiftPressed = ctx.Input().Shift;

						constexpr int kSegments = 32;
						glm::vec3 outerWorld[kSegments];
						for (int i = 0; i < kSegments; ++i)
						{
							const float angle = static_cast<float>(i) / static_cast<float>(kSegments) * 6.2831853f;
							const float px = hit.Point.x + R * std::cos(angle);
							const float pz = hit.Point.z + R * std::sin(angle);
							const float py = terrain->SampleHeight(px, pz) + 0.05f;
							const glm::vec4 localPos(px, py, pz, 1.0f);
							outerWorld[i] = glm::vec3(terrainWorld * localPos);
						}

						Wui::WuiColor outerColor = theme.Info; // default Raise
						if (toolTab == TerrainToolTab::Sculpt)
						{
							TerrainSculptMode eff = sculptMode;
							if (shiftPressed)
							{
								if (eff == TerrainSculptMode::Raise) eff = TerrainSculptMode::Lower;
								else if (eff == TerrainSculptMode::Lower) eff = TerrainSculptMode::Raise;
							}
							switch (eff)
							{
							case TerrainSculptMode::Raise:   outerColor = theme.Info; break;
							case TerrainSculptMode::Lower:   outerColor = theme.Warning; break;
							case TerrainSculptMode::Smooth:  outerColor = theme.Accent; break;
							case TerrainSculptMode::Flatten: outerColor = theme.Warning; break;
							case TerrainSculptMode::Erode:   outerColor = theme.Accent; break;
							case TerrainSculptMode::Hole:    outerColor = theme.Danger; break;
							default: break;
							}
						}
						else if (toolTab == TerrainToolTab::Paint)
						{
							outerColor = shiftPressed ? theme.Accent : theme.Success;
						}

						brushOcc.EnsureInit(occInitScene, true, gizmoCamera, sceneRect, occSel);
						for (int i = 0; i < kSegments; ++i)
						{
							brushOcc.PushOccludedWorldSegment(ctx,
								outerWorld[i], outerWorld[(i + 1) % kSegments], outerColor, 2.4f,
								entt::null, true, 0.05f, 0.05f);
						}

						const float falloffRatio = terrainPanel ? terrainPanel->GetBrushFalloffFactor() : 0.5f;
						const float innerR = R * (1.0f - falloffRatio);
						if (innerR > 0.05f)
						{
							glm::vec3 innerWorld[kSegments];
							for (int i = 0; i < kSegments; ++i)
							{
								const float angle = static_cast<float>(i) / static_cast<float>(kSegments) * 6.2831853f;
								const float px = hit.Point.x + innerR * std::cos(angle);
								const float pz = hit.Point.z + innerR * std::sin(angle);
								const float py = terrain->SampleHeight(px, pz) + 0.05f;
								const glm::vec4 localPos(px, py, pz, 1.0f);
								innerWorld[i] = glm::vec3(terrainWorld * localPos);
							}
							const Wui::WuiColor innerColor { outerColor.R, outerColor.G, outerColor.B, 0.55f };
							for (int i = 0; i < kSegments; ++i)
							{
								brushOcc.PushOccludedWorldSegment(ctx,
									innerWorld[i], innerWorld[(i + 1) % kSegments], innerColor, 1.2f,
									entt::null, true, 0.05f, 0.05f);
							}
						}

						const glm::vec3 worldHit = glm::vec3(terrainWorld * glm::vec4(hit.Point, 1.0f));
						const glm::vec4 clipHit = gizmoCamera.ViewProjection * glm::vec4(worldHit, 1.0f);
						if (clipHit.w > 0.15f)
						{
							const glm::vec3 ndcHit = glm::vec3(clipHit) / clipHit.w;
							const glm::vec2 screenHit {
								sceneRect.X + (ndcHit.x + 1.0f) * 0.5f * sceneRect.W,
								sceneRect.Y + (1.0f - ndcHit.y) * 0.5f * sceneRect.H
							};
							char rBuf[32] = {};
							std::snprintf(rBuf, sizeof(rBuf), "%.1f", R);
							const float strength = terrainPanel ? terrainPanel->GetBrushStrength() : 0.5f;
							const int strPct = static_cast<int>(strength * 100.0f);
							const std::string strPctStr = std::to_string(strPct);
							std::string hudText;
							if (toolTab == TerrainToolTab::Sculpt)
							{
								std::string modeName = Wui::Tr("viewport.terrain.mode_raise", "Raise");
								TerrainSculptMode eff = sculptMode;
								if (shiftPressed)
								{
									if (eff == TerrainSculptMode::Raise) eff = TerrainSculptMode::Lower;
									else if (eff == TerrainSculptMode::Lower) eff = TerrainSculptMode::Raise;
								}
								switch (eff)
								{
								case TerrainSculptMode::Raise:   modeName = Wui::Tr("viewport.terrain.mode_raise", "Raise"); break;
								case TerrainSculptMode::Lower:   modeName = Wui::Tr("viewport.terrain.mode_lower", "Lower"); break;
								case TerrainSculptMode::Smooth:  modeName = Wui::Tr("viewport.terrain.mode_smooth", "Smooth"); break;
								case TerrainSculptMode::Flatten: modeName = Wui::Tr("viewport.terrain.mode_flatten", "Flatten"); break;
								case TerrainSculptMode::Erode:   modeName = Wui::Tr("viewport.terrain.mode_erode", "Erode"); break;
								case TerrainSculptMode::Hole:    modeName = shiftPressed ? Wui::Tr("viewport.terrain.mode_hole_fill", "Fill Hole") : Wui::Tr("viewport.terrain.mode_hole", "Cut Hole"); break;
								default: break;
								}
								hudText = Wui::TrFormat("viewport.terrain.hud_sculpt",
									"Sculpt: {mode} | R: {r}m | S: {s}%",
									{ { "mode", modeName }, { "r", rBuf }, { "s", strPctStr } });
							}
							else if (toolTab == TerrainToolTab::Paint)
							{
								const uint32_t layerIdx = terrainPanel ? terrainPanel->GetActivePaintLayer() : 0;
								const std::string layerName = (terrain && layerIdx < terrain->GetLayerCount()) ? terrain->GetLayer(layerIdx).Name : ("Layer " + std::to_string(layerIdx));
								if (shiftPressed)
								{
									hudText = Wui::TrFormat("viewport.terrain.hud_paint_erase",
										"Paint: Erase to Base | R: {r}m | S: {s}%",
										{ { "r", rBuf }, { "s", strPctStr } });
								}
								else
								{
									hudText = Wui::TrFormat("viewport.terrain.hud_paint",
										"Paint: {layer} | R: {r}m | S: {s}%",
										{ { "layer", layerName }, { "r", rBuf }, { "s", strPctStr } });
								}
							}
							else
							{
								hudText = Wui::TrFormat("viewport.terrain.hud_manage",
									"Terrain | R: {r}m | S: {s}%",
									{ { "r", rBuf }, { "s", strPctStr } });
							}

							const float fontSz = theme.FontSizeSmall;
							const float textW = ctx.MeasureTextWidth(hudText, fontSz);
							const float cardW = textW + 16.0f;
							const float cardH = 22.0f;
							float cardX = screenHit.x + 20.0f;
							float cardY = screenHit.y - 28.0f;
							if (cardX + cardW > sceneRect.X + sceneRect.W - 10.0f)
								cardX = screenHit.x - cardW - 10.0f;
							if (cardY < sceneRect.Y + 10.0f)
								cardY = sceneRect.Y + 10.0f;

							const Wui::WuiRect hudRect { cardX, cardY, cardW, cardH };
							Wui::Toolbar(ctx, hudRect, theme, 4.0f, 0.88f);
							Wui::Label(ctx, { cardX + 8.0f, cardY + 3.0f }, hudText, theme.Text, fontSz);
						}

						if (!brush.Cancelled && (brush.Pressed || (terrainHeld && m_TerrainStrokeActive)))
						{
							if (!m_TerrainStrokeActive)
							{
								m_TerrainStrokeActive = true;
								m_StrokeScene = activeScene.get();
								m_StrokeTerrain = terrain;
								m_StrokeTab = static_cast<uint8_t>(toolTab);
								m_BeforeHeights = terrain->GetHeightBuffer();
								m_BeforeSplatmap = terrain->GetSplatmapBuffer();
								m_BeforeHoles = terrain->GetHoleBuffer();
							}

							const float dt = 0.016f;
							if (toolTab == TerrainToolTab::Sculpt)
							{
								TerrainSculptMode eff = sculptMode;
								if (shiftPressed)
								{
									if (eff == TerrainSculptMode::Raise) eff = TerrainSculptMode::Lower;
									else if (eff == TerrainSculptMode::Lower) eff = TerrainSculptMode::Raise;
								}
								const TerrainBrushFalloff falloffType = terrainPanel ? terrainPanel->GetBrushFalloff() : TerrainBrushFalloff::Smooth;
								const float strength = terrainPanel ? terrainPanel->GetBrushStrength() : 0.5f;
								switch (eff)
								{
								case TerrainSculptMode::Raise:
									terrain->SculptRaiseLower(hit.Point.x, hit.Point.z, R, strength * 2.0f * dt * 60.0f, falloffType);
									break;
								case TerrainSculptMode::Lower:
									terrain->SculptRaiseLower(hit.Point.x, hit.Point.z, R, -strength * 2.0f * dt * 60.0f, falloffType);
									break;
								case TerrainSculptMode::Smooth:
									terrain->SculptSmooth(hit.Point.x, hit.Point.z, R, strength * 0.5f, falloffType);
									break;
								case TerrainSculptMode::Flatten:
								{
									const float targetH = terrainPanel ? terrainPanel->GetTargetHeight() : 0.0f;
									terrain->SculptFlatten(hit.Point.x, hit.Point.z, R, targetH, strength * 0.5f, falloffType);
									break;
								}
								case TerrainSculptMode::Erode:
									terrain->SculptErode(hit.Point.x, hit.Point.z, R, strength * 0.2f, 1);
									break;
								case TerrainSculptMode::Hole:
									terrain->PaintHole(hit.Point.x, hit.Point.z, R, !shiftPressed);
									break;
								default: break;
								}
							}
							else if (toolTab == TerrainToolTab::Paint)
							{
								const TerrainBrushFalloff falloffType = terrainPanel ? terrainPanel->GetBrushFalloff() : TerrainBrushFalloff::Smooth;
								const float strength = terrainPanel ? terrainPanel->GetBrushStrength() : 0.5f;
								const uint32_t activeLayer = terrainPanel ? terrainPanel->GetActivePaintLayer() : 0;
								if (shiftPressed)
								{
									const uint32_t eraseTargetLayer = (activeLayer == 0) ? 1u : 0u;
									terrain->PaintLayer(hit.Point.x, hit.Point.z, R, eraseTargetLayer, strength * 0.5f, falloffType);
								}
								else
								{
									terrain->PaintLayer(hit.Point.x, hit.Point.z, R, activeLayer, strength * 0.5f, falloffType);
								}
							}
							m_Host.MarkDocumentDirty();
						}
					}
				}


			}
		}

// ----------------------------------------------------------------------------
		if (!terrainHeld) finishTerrain();
		const bool isFoliageMode = (m_Host.GetEditorToolMode() == EditorToolMode::Foliage);
		bool foliageHeld = false;
		if (!play && !textFocusActive && !m_Host.IsReadOnlyMode() && isFoliageMode)
		{
			FoliagePanel* foliagePanel = m_Host.GetFoliagePanel();
			FoliageData* foliageData = foliagePanel ? foliagePanel->GetActiveFoliage() : nullptr;
			const Ref<Scene> activeScene = m_Host.GetActiveScene();
			// The viewport can draw before the panel rebinds. Its cached palette
			// may still belong to another scene, or there may be no layer at all.
			Entity layer;
			if (activeScene && foliagePanel && foliageData && foliagePanel->GetTool() != FoliageBrushTool::Settings)
			{
				if (selected.IsValid() && selected.GetScene() == activeScene.get() && selected.HasComponent<FoliageComponent>())
					layer = selected;
				else
				{
					const auto layers = std::as_const(*activeScene).GetRegistry().view<FoliageComponent>();
					if (layers.begin() != layers.end()) layer = Entity(activeScene.get(), *layers.begin());
				}
			}
			if (foliagePanel && foliageData && layer.IsValid() && FoliageRenderer::GetOrCreateFoliageData(
				layer.GetComponent<FoliageComponent>().FoliageAsset).get() == foliageData)
			{
				const bool shift = ctx.Input().Shift;
				if ((focused || hovered) && ctx.WasKeyRepeated(KeyCodes::LeftBracket))
				{
					if (shift)
						foliagePanel->SetBrushDensity(std::clamp(foliagePanel->GetBrushDensity() - 0.2f, 0.1f, 10.0f));
					else
						foliagePanel->SetBrushRadius(foliagePanel->GetBrushRadius() - 1.0f);
				}
				else if ((focused || hovered) && ctx.WasKeyRepeated(KeyCodes::RightBracket))
				{
					if (shift)
						foliagePanel->SetBrushDensity(std::clamp(foliagePanel->GetBrushDensity() + 0.2f, 0.1f, 10.0f));
					else
						foliagePanel->SetBrushRadius(foliagePanel->GetBrushRadius() + 1.0f);
				}

				std::shared_ptr<TerrainData> terrain = nullptr;
				glm::mat4 terrainWorld { 1.0f };
				if (activeScene)
				{
					for (auto [handle, comp] : std::as_const(*activeScene).GetRegistry().view<TerrainComponent>().each())
					{
						Entity e(activeScene.get(), handle);
						if (e.HasComponent<TransformComponent>())
						{
							terrainWorld = e.GetComponent<TransformComponent>().GetLocalMatrix();
							if (e.HasComponent<WorldTransformComponent>())
								terrainWorld = e.GetComponent<WorldTransformComponent>().Matrix;
						}
						terrain = TerrainRenderer::GetOrCreateTerrainData(comp.TerrainAsset, comp.CellSize, comp.HeightScale);
						break;
					}
				}

				const float terrainDeterminant = glm::determinant(glm::mat3(terrainWorld));
				if (!std::isfinite(terrainDeterminant) || std::abs(terrainDeterminant) < 1e-10f)
					terrain.reset();
				const auto gesture = brushInput("viewport.foliage.brush",
					reinterpret_cast<uintptr_t>(foliageData) ^ reinterpret_cast<uintptr_t>(activeScene.get()) ^
					reinterpret_cast<uintptr_t>(terrain.get()) ^ static_cast<uint32_t>(layer) ^
					(uint64_t(foliagePanel->GetTool()) << 56), terrain != nullptr);
				foliageHeld = gesture.Held && !gesture.Cancelled && !gesture.Released;
				const glm::vec2 mousePos = gesture.Pressed ? gesture.PressPosition : ctx.Input().MousePos;
				if (gesture.Pressed || gesture.Cancelled || !gesture.Held || m_FoliageOwner != foliageData)
					m_FoliageArmed = false;
				if (terrain && inBrushArea(mousePos) && !m_Host.IsFlyNavigating())
				{
					const Wui::GizmoCamera gizmoCamera = m_Host.GetGizmoCamera();
					const float ndcX = ((mousePos.x - sceneRect.X) / sceneRect.W) * 2.0f - 1.0f;
					const float ndcY = 1.0f - ((mousePos.y - sceneRect.Y) / sceneRect.H) * 2.0f;

					const glm::mat4 invVP = glm::inverse(gizmoCamera.ViewProjection);
					glm::vec4 nearPointClip(ndcX, ndcY, -1.0f, 1.0f);
					glm::vec4 farPointClip(ndcX, ndcY, 1.0f, 1.0f);
					glm::vec4 nearPointWorld = invVP * nearPointClip;
					glm::vec4 farPointWorld = invVP * farPointClip;
					if (std::abs(nearPointWorld.w) > 1e-6f) nearPointWorld /= nearPointWorld.w;
					if (std::abs(farPointWorld.w) > 1e-6f) farPointWorld /= farPointWorld.w;

					glm::vec3 rayOrigin = gizmoCamera.Position;
					glm::vec3 rayDir = glm::normalize(glm::vec3(farPointWorld) - rayOrigin);
					if (gizmoCamera.IsOrthographic)
					{
						rayOrigin = glm::vec3(nearPointWorld);
						rayDir = gizmoCamera.Forward;
					}

					const glm::mat4 invTerrainWorld = glm::inverse(terrainWorld);
					const glm::vec3 localOrigin = glm::vec3(invTerrainWorld * glm::vec4(rayOrigin, 1.0f));
					const glm::vec3 localDir = glm::normalize(glm::vec3(invTerrainWorld * glm::vec4(rayDir, 0.0f)));

					TerrainRaycastHit hit;
					const bool hasHit = terrain->Raycast(localOrigin, localDir, 2000.0f, hit);
					if (hasHit)
					{
						const bool interactMode = (foliagePanel->GetTool() == FoliageBrushTool::Interact);
						const bool eraseMode = !interactMode && (shift || (foliagePanel->GetTool() == FoliageBrushTool::Erase));
						const float R = interactMode ? foliagePanel->GetInteractRadius() : foliagePanel->GetBrushRadius();

						const glm::vec3 worldHitPoint(terrainWorld * glm::vec4(hit.Point, 1.0f));
						constexpr int kSegments = 64;
						bool valid[kSegments] {};
						glm::vec3 ringWorld[kSegments];
						for (int i = 0; i < kSegments; ++i)
						{
							const float angle = static_cast<float>(i) / static_cast<float>(kSegments) * 6.2831853f;
							const auto sample = worldHitPoint + glm::vec3(R * std::cos(angle), 0.0f, R * std::sin(angle));
							TerrainRaycastHit projected;
							valid[i] = terrain->ProjectWorldPoint(terrainWorld, sample, projected);
							if (valid[i]) ringWorld[i] = projected.Point + glm::vec3(0.0f, 0.05f, 0.0f);
						}

						const Wui::WuiColor ringColor = interactMode ? Wui::WuiColor{ 0.15f, 0.85f, 0.95f, 0.95f } : (eraseMode ? theme.Danger : theme.Success);

						ViewportOcclusionHelper brushOcc;
						const entt::entity occSel = (selected.IsValid() && selected.GetScene() == activeScene.get())
							? static_cast<entt::entity>(selected) : entt::null;
						brushOcc.EnsureInit(activeScene, true, gizmoCamera, sceneRect, occSel);
						for (int i = 0; i < kSegments; ++i)
						{
							if (!valid[i] || !valid[(i + 1) % kSegments]) continue;
							brushOcc.PushOccludedWorldSegment(ctx,
								ringWorld[i], ringWorld[(i + 1) % kSegments], ringColor, 2.4f,
								entt::null, true, 0.05f, 0.05f);
						}

						const std::vector<size_t> activeTypes = foliagePanel->GetActivePaintingTypes();
						const bool multiSpecies = (activeTypes.size() > 1);

						char hudText[256] = {};
						const bool zh = Wui::GetLanguage().rfind("zh", 0) == 0;
						if (interactMode)
						{
							std::snprintf(hudText, sizeof(hudText), zh ? "植被交互 · 半径 %.1f m · 强度 %.1f"
								: "Interact · Radius %.1f m · Strength %.1f",
								R, foliagePanel->GetInteractStrength());
						}
						else if (eraseMode)
						{
							const bool eraseAll = (foliagePanel->GetEraseTarget() == FoliageEraseTarget::AllSpecies) || ctx.Input().Alt;
							std::snprintf(hudText, sizeof(hudText), zh ? "擦除%s · 半径 %.1f m" : "Erase %s · Radius %.1f m",
								eraseAll ? (zh ? "所有种类" : "all species") : (zh ? "选中种类" : "selected species"), R);
						}
						else if (multiSpecies)
						{
							std::snprintf(hudText, sizeof(hudText), zh ? "%zu 种植被 · 半径 %.1f m · 密度 %.1f · Shift 擦除"
								: "%zu species · Radius %.1f m · Density %.1f · Shift to erase",
								activeTypes.size(), R, foliagePanel->GetBrushDensity());
						}
						else
						{
							const size_t typeIdx = !activeTypes.empty() ? activeTypes[0] : foliagePanel->GetActiveTypeIndex();
							std::string typeName = (typeIdx < foliageData->GetTypeCount())
								? foliageData->GetType(typeIdx).Name : "Species";
							typeName = Wui::EllipsizeMiddleToWidth(ctx, typeName, 120.0f, theme.FontSizeSmall);
							std::snprintf(hudText, sizeof(hudText), zh ? "%s · 半径 %.1f m · 密度 %.1f · Shift 擦除"
								: "%s · Radius %.1f m · Density %.1f · Shift to erase",
								typeName.c_str(), R, foliagePanel->GetBrushDensity());
						}

						const float fontSz = theme.FontSizeSmall;
						const float textW = ctx.MeasureTextWidth(hudText, fontSz);
						const float cardW = textW + 16.0f;
						const float cardH = 22.0f;
						float cardX = mousePos.x + 20.0f;
						float cardY = mousePos.y - 28.0f;
						if (cardX + cardW > sceneRect.X + sceneRect.W - 10.0f) cardX = mousePos.x - cardW - 10.0f;
						if (cardY < sceneRect.Y + 10.0f) cardY = sceneRect.Y + 10.0f;

						Wui::Toolbar(ctx, { cardX, cardY, cardW, cardH }, theme, 4.0f, 0.88f);
						Wui::Label(ctx, { cardX + 8.0f, cardY + 3.0f }, hudText, theme.Text, fontSz);

						if (gesture.Pressed && !gesture.Cancelled)
						{
							m_FoliageArmed = true;
							m_FoliageOwner = foliageData;
						}
						m_FoliagePaintCooldown += 0.016f;
						if (m_FoliageArmed && (gesture.Pressed || gesture.Held))
						{
							const float distMoved = glm::distance(glm::vec2(worldHitPoint.x, worldHitPoint.z),
								glm::vec2(m_LastFoliageHit.x, m_LastFoliageHit.z));

							if (interactMode)
							{
								FoliageInteractionSystem::TriggerImpulse(worldHitPoint, R, foliagePanel->GetInteractStrength(), 3.5f);
								FoliageRenderer::AddLocalWind(worldHitPoint, R, foliagePanel->GetInteractStrength() * 2.5f,
									4.0f, 1.5f, LocalWindType::Radial, glm::vec3(0.0f, 1.0f, 0.0f));
							}
							else if (gesture.Pressed || distMoved >= R * 0.25f || m_FoliagePaintCooldown >= 0.10f)
							{
								uint32_t affected = 0;
								if (eraseMode)
								{
									const bool eraseAll = (foliagePanel->GetEraseTarget() == FoliageEraseTarget::AllSpecies) || ctx.Input().Alt;
									const int32_t eraseIdx = eraseAll ? -1 : static_cast<int32_t>(foliagePanel->GetActiveTypeIndex());
									affected = foliageData->EraseFoliage(worldHitPoint, R, eraseIdx);
								}
								else if (multiSpecies)
									affected = foliageData->PaintFoliageMulti(worldHitPoint, R, foliagePanel->GetBrushDensity(),
										activeTypes, terrain.get(), terrainWorld);
								else
								{
									const auto type = activeTypes.empty() ? foliagePanel->GetActiveTypeIndex() : activeTypes.front();
									affected = foliageData->PaintFoliage(worldHitPoint, R, foliagePanel->GetBrushDensity(),
										type, terrain.get(), terrainWorld);
								}
								if (affected)
								{
									foliageData->NoteAssetEdit();
									m_FoliageChanged = true;
									m_Host.MarkDocumentDirty();
								}
								m_LastFoliageHit = worldHitPoint;
								m_FoliagePaintCooldown = 0.0f;
							}
						}
					}
				}
			}
		}

// ----------------------------------------------------------------------------
		if (!foliageHeld && m_FoliageOwner)
		{
			if (auto* panel = m_Host.GetFoliagePanel(); m_FoliageChanged && panel && panel->GetActiveFoliage() == m_FoliageOwner)
				if (!panel->SaveCurrentFoliage())
					m_Host.Notify((Wui::GetLanguage().rfind("zh", 0) == 0 ? "植被写入失败，已保留修改。 " : "Foliage write failed. Edits kept. ")
						+ panel->GetLoadedPath());
			m_FoliageArmed = m_FoliageChanged = false;
			m_FoliageOwner = nullptr;
		}
		if (!play && !textFocusActive && !m_Host.IsReadOnlyMode() && isPainterMode && PhysicsPainterPanel::IsActive())
		{
			if ((focused || hovered) && ctx.WasKeyRepeated(KeyCodes::LeftBracket))
			{
				PhysicsPainterPanel::SetBrushRadius(std::clamp(PhysicsPainterPanel::GetBrushRadius() - 0.5f, 0.5f, 50.0f));
			}
			else if ((focused || hovered) && ctx.WasKeyRepeated(KeyCodes::RightBracket))
			{
				PhysicsPainterPanel::SetBrushRadius(std::clamp(PhysicsPainterPanel::GetBrushRadius() + 0.5f, 0.5f, 50.0f));
			}

			const auto brush = brushInput("viewport.physics.brush",
				reinterpret_cast<uintptr_t>(m_Host.GetActiveScene().get()), !m_GizmoActive);
			if (brush.Pressed || !brush.Held || brush.Cancelled) m_PhysicsBrushArmed = false;
			const glm::vec2 mousePos = brush.Pressed ? brush.PressPosition : ctx.Input().MousePos;
			if (inBrushArea(mousePos) && !m_Host.IsFlyNavigating())
			{
				const Wui::GizmoCamera gizmoCamera = m_Host.GetGizmoCamera();
				const float ndcX = ((mousePos.x - sceneRect.X) / sceneRect.W) * 2.0f - 1.0f;
				const float ndcY = 1.0f - ((mousePos.y - sceneRect.Y) / sceneRect.H) * 2.0f;

				const glm::mat4 invVP = glm::inverse(gizmoCamera.ViewProjection);
				glm::vec4 nearPointClip(ndcX, ndcY, -1.0f, 1.0f);
				glm::vec4 farPointClip(ndcX, ndcY, 1.0f, 1.0f);
				glm::vec4 nearPointWorld = invVP * nearPointClip;
				glm::vec4 farPointWorld = invVP * farPointClip;
				if (std::abs(nearPointWorld.w) > 1e-6f) nearPointWorld /= nearPointWorld.w;
				if (std::abs(farPointWorld.w) > 1e-6f) farPointWorld /= farPointWorld.w;

				glm::vec3 rayOrigin = gizmoCamera.Position;
				glm::vec3 rayDir = glm::normalize(glm::vec3(farPointWorld) - rayOrigin);
				if (gizmoCamera.IsOrthographic)
				{
					rayOrigin = glm::vec3(nearPointWorld);
					rayDir = gizmoCamera.Forward;
				}

				Ref<Scene> activeScene = m_Host.GetActiveScene();
				if (activeScene)
				{
					const PhysicsPaintSurface surface(*activeScene);
					TerrainRaycastHit center;
					if (surface.Raycast(rayOrigin, rayDir, 2000.0f, center))
					{
						const glm::vec3 worldHitPoint = center.Point;
						const float R = PhysicsPainterPanel::GetBrushRadius();
						constexpr int kSegments = 32;
						glm::vec3 ringWorld[kSegments];
						bool valid[kSegments] {};
						for (int i = 0; i < kSegments; ++i)
						{
							const float angle = static_cast<float>(i) / static_cast<float>(kSegments) * 6.2831853f;
							const glm::vec3 offset(R * std::cos(angle), 0.0f, R * std::sin(angle));
							TerrainRaycastHit edge;
							valid[i] = surface.Project(worldHitPoint + offset, R, edge);
							if (valid[i]) ringWorld[i] = edge.Point + glm::vec3(0.0f, 0.05f, 0.0f);
						}

						const Wui::WuiColor ringColor { 1.0f, 0.65f, 0.15f, 0.95f };
						ViewportOcclusionHelper brushOcc;
						const entt::entity occSel = (selected.IsValid() && selected.GetScene() == activeScene.get())
							? static_cast<entt::entity>(selected) : entt::null;
						brushOcc.EnsureInit(activeScene, true, gizmoCamera, sceneRect, occSel);
						for (int i = 0; i < kSegments; ++i)
						{
							if (!valid[i] || !valid[(i + 1) % kSegments]) continue;
							brushOcc.PushOccludedWorldSegment(ctx,
								ringWorld[i], ringWorld[(i + 1) % kSegments], ringColor, 2.4f,
								entt::null, true, 0.05f, 0.05f);
						}

						brushOcc.PushOccludedWorldSegment(ctx,
							worldHitPoint + glm::vec3(-0.3f, 0.03f, 0.0f),
							worldHitPoint + glm::vec3( 0.3f, 0.03f, 0.0f),
							ringColor, 1.8f, entt::null, true, 0.05f, 0.05f);
						brushOcc.PushOccludedWorldSegment(ctx,
							worldHitPoint + glm::vec3(0.0f, 0.03f, -0.3f),
							worldHitPoint + glm::vec3(0.0f, 0.03f,  0.3f),
							ringColor, 1.8f, entt::null, true, 0.05f, 0.05f);

						char hudText[160] = {};
						std::snprintf(hudText, sizeof(hudText), Wui::GetLanguage().rfind("zh", 0) == 0
							? "物理画笔 · 半径 %.1f m · 每次 %d 个" : "Physics brush · Radius %.1f m · %d per dab",
							R, PhysicsPainterPanel::GetBrushDensity());
						const float hudW = ctx.MeasureTextWidth(hudText, 12.0f);
						const Wui::WuiRect hudRect { sceneRect.X + (sceneRect.W - hudW) * 0.5f - 8.0f, sceneRect.Y + sceneRect.H - 32.0f, hudW + 16.0f, 22.0f };
						Wui::PanelBackground(ctx, hudRect, Wui::WuiColor{ 0.08f, 0.08f, 0.10f, 0.88f }, 4.0f);
						Wui::HighlightOutline(ctx, hudRect, ringColor, 4.0f, 1.0f);
						Wui::Label(ctx, { hudRect.X + 8.0f, hudRect.Y + 4.0f }, hudText, ringColor, 12.0f);

						if (brush.Pressed && !brush.Cancelled)
						{
							m_PhysicsBrushArmed = true;
							m_PhysicsBatch = static_cast<uint64_t>(UUID{});
							m_PhysicsStroke.reset();
						}
						if (m_PhysicsBrushArmed && (brush.Pressed || brush.Held))
						{
							if (brush.Pressed || ctx.Frame() - m_LastPhysicsPaintFrame >= 6)
							{
								m_LastPhysicsPaintFrame = ctx.Frame();
								PhysicsPainterPanel::PaintAt(*activeScene, worldHitPoint, surface,
									m_PhysicsBatch, m_PhysicsStroke, m_Host);
							}
						}
					}
				}
			}
		}


// ----------------------------------------------------------------------------

// ----------------------------------------------------------------------------
		//
		{
			const Ref<Scene> overlayScene = m_Host.GetActiveScene();
			if (!play && overlayScene && m_Host.HasRenderedScene())
			{
				const entt::registry& registry = static_cast<const Scene*>(overlayScene.get())->GetRegistry();
				const Wui::GizmoCamera overlayCamera = m_Host.GetGizmoCamera();
				const entt::entity selectedHandle = selected.IsValid()
					&& selected.GetScene() == overlayScene.get()
					? static_cast<entt::entity>(selected) : entt::null;
				const glm::vec3 cameraPos = overlayCamera.Position;

				ViewportOcclusionHelper occ;
				occ.EnsureInit(overlayScene, true, overlayCamera, sceneRect, selectedHandle);
				const std::shared_ptr<TerrainData>& terrainData = occ.Terrain;
				auto sampleTerrainWorldHeight = [&](float worldX, float worldZ, float& outWorldH) -> bool {
					return occ.SampleTerrainWorldHeight(worldX, worldZ, outWorldH);
				};
				auto isOccluded = [&](const glm::vec3& targetPt, bool isSurface = false, float extraThreshold = 0.0f, entt::entity ignoreEntity = entt::null) -> bool {
					return occ.IsOccluded(targetPt, isSurface, extraThreshold, ignoreEntity);
				};
				auto PushOccludedWorldSegment = [&](const glm::vec3& p0, const glm::vec3& p1,
					const Wui::WuiColor& color, float lineWidth, entt::entity ignoreEntity = entt::null) {
					occ.PushOccludedWorldSegment(ctx, p0, p1, color, lineWidth, ignoreEntity);
				};
				auto PushOccludedWorldCircle = [&](const glm::mat4& worldMatrix, const glm::vec3& center, float radius,
					int axis, const Wui::WuiColor& color, float lineWidth, entt::entity ignoreEntity = entt::null, int segments = 24) {
					occ.PushOccludedWorldCircle(ctx, worldMatrix, center, radius, axis, color, lineWidth, ignoreEntity, segments);
				};


				{
					Wui::ClipScope overlayClip(ctx, sceneRect);

					if (selectedHandle != entt::null && registry.all_of<DeformableComponent, TransformComponent>(selectedHandle))
						DrawDeformableRegion(ctx, theme, occ, WorldMatrixOf(registry, selectedHandle),
							registry.get<DeformableComponent>(selectedHandle));

					if (selectedHandle != entt::null && registry.all_of<NetworkIdentityComponent, TransformComponent>(selectedHandle))
					{
						const auto& policy = registry.get<NetworkIdentityComponent>(selectedHandle);
						const glm::mat4 world = WorldMatrixOf(registry, selectedHandle);
						const glm::vec3 center(world[3]);
						// NetReplication::Begin uses the longest world-space basis vector,
						// including parent scale. Apply it once to a world-space sphere.
						float scale = 0.0f;
						for (int axis = 0; axis < 3; ++axis)
							scale = std::max(scale, glm::length(glm::vec3(world[axis])));
						const bool active = policy.Enabled && policy.SyncTransform;
						const auto color = !active ? theme.TextMuted : (policy.Dormant ? theme.Warning : theme.Info);
						const float range = std::min(100000.0f, policy.Radius) * scale;
						if (std::isfinite(policy.Radius) && policy.Radius >= 0.0f && std::isfinite(range)
							&& std::isfinite(center.x) && std::isfinite(center.y) && std::isfinite(center.z))
						{
							for (int axis = 0; axis < 3; ++axis)
							{
								glm::vec3 offset(0.0f);
								offset[axis] = 0.12f * scale;
								PushOccludedWorldSegment(center - offset, center + offset, color, 2.0f);
								if (active && !policy.OwnerOnly && range > 0.0f)
									PushOccludedWorldCircle(glm::mat4(1.0f), center, range, axis, color, 1.5f, entt::null, 36);
							}

							const glm::vec4 clip = overlayCamera.ViewProjection * glm::vec4(center, 1.0f);
							if (clip.w > 0.0f && std::abs(clip.x) <= clip.w && std::abs(clip.y) <= clip.w
								&& std::abs(clip.z) <= clip.w)
							{
								char distance[48] {};
								std::snprintf(distance, sizeof(distance), "%.2f m", range);
								const auto filter = !active ? Wui::Tr("panel.network.identity.inactive", "Sync off")
									: policy.OwnerOnly ? Wui::Tr("panel.network.identity.private", "Owner only")
									: policy.Radius == 0 ? Wui::Tr("panel.network.identity.unlimited", "No distance limit")
									: std::string(distance);
								const auto label = Wui::TrFormat("panel.network.identity.badge", "Owner {owner}  /  {range}",
									{ { "owner", std::to_string(policy.Owner) }, { "range", filter } });
								const float width = ctx.MeasureTextWidth(label, theme.FontSizeSmall) + theme.Pad * 2;
								const Wui::WuiRect badge {
									sceneRect.X + (1.0f + clip.x / clip.w) * 0.5f * sceneRect.W + theme.Pad,
									sceneRect.Y + (1.0f - clip.y / clip.w) * 0.5f * sceneRect.H - theme.ControlHeight - theme.Pad,
									width, theme.ControlHeight
								};
								if (!occ.IsWorldBadgeOccluded(center, badge))
								{
									Wui::Badge(ctx, badge, label, theme.CardBg, color, theme, theme.FontSizeSmall);
									RegisterReadonlyNode(Wui::HashId("viewport.network.identity"), "label",
										Wui::Tr("panel.network.identity.title", "Network Identity"), label, badge);
								}
							}
						}
					}

// ----------------------------------------------------------------------------
					if (poseRigManipActive && selectedHandle != entt::null && selectedHandle == rigHandle)
					{
						const float scaleAvg = std::max(0.05f,
							(glm::length(glm::vec3(rigEntityWorld[0])) + glm::length(glm::vec3(rigEntityWorld[1])) + glm::length(glm::vec3(rigEntityWorld[2]))) / 3.0f);
						if (rigModelInfo.Model && !rigNodeModel.empty())
						{
							const Wui::WuiColor boneCol { 0.35f, 0.85f, 1.0f, 0.85f };
							const Wui::WuiColor activeBoneCol { 1.0f, 0.86f, 0.22f, 0.98f };
							const Wui::WuiColor jointCol { 0.78f, 0.94f, 1.0f, 0.80f };
							const size_t nCount = std::min(rigModelInfo.Model->Nodes.size(), rigNodeModel.size());
							for (size_t bi = 0; bi < nCount; ++bi)
							{
								if (bi >= rigModelInfo.IsSkeletonNode.size() || rigModelInfo.IsSkeletonNode[bi] == 0u)
									continue;
								const glm::vec3 jPos = glm::vec3(rigEntityWorld * rigNodeModel[bi][3]);
								const int32_t parentIdx = rigModelInfo.Model->Nodes[bi].Parent;
								const bool isActiveBone = (activePoseTarget == PoseRigTargetMode::BoneNode && static_cast<int32_t>(bi) == m_PoseRigSelectedBone);
								if (parentIdx >= 0 && static_cast<size_t>(parentIdx) < nCount
									&& static_cast<size_t>(parentIdx) < rigModelInfo.IsSkeletonNode.size()
									&& rigModelInfo.IsSkeletonNode[static_cast<size_t>(parentIdx)] != 0u)
								{
									const glm::vec3 pPos = glm::vec3(rigEntityWorld * rigNodeModel[static_cast<size_t>(parentIdx)][3]);
									if (glm::distance(pPos, jPos) > 1e-4f)
										PushOccludedWorldSegment(pPos, jPos, isActiveBone ? activeBoneCol : boneCol, isActiveBone ? 2.6f : 1.7f, selectedHandle);
								}
								glm::mat4 jBasis(1.0f);
								jBasis[3] = glm::vec4(jPos, 1.0f);
								if (isActiveBone)
								{
									const float hiR = 0.055f * scaleAvg;
									for (int axis = 0; axis < 3; ++axis)
										PushOccludedWorldCircle(jBasis, glm::vec3(0.0f), hiR, axis, activeBoneCol, 2.1f, selectedHandle, 16);
								}
								else if (!isOccluded(jPos, false, 0.0f, selectedHandle))
								{
									PushOccludedWorldCircle(jBasis, glm::vec3(0.0f), 0.022f * scaleAvg, 1, jointCol, 1.2f, selectedHandle, 10);
								}
							}
						}
						if (activePoseTarget == PoseRigTargetMode::FabrikTarget)
						{
							if (const auto* fb = registry.try_get<FabrikIkComponent>(selectedHandle))
							{
								const glm::vec3 tgt = ResolveEffectiveIkTargetPos(registry, fb->TargetEntityUuid, fb->TargetWorldPos);
								glm::vec3 anchorPos = glm::vec3(rigEntityWorld * glm::vec4(0.0f, 1.35f, 0.0f, 1.0f));
								if (rigModelInfo.Model && !rigNodeModel.empty())
								{
									const int32_t tipIdx = FindNodeIndexByNameId(*rigModelInfo.Model, fb->TipBone);
									if (tipIdx >= 0 && static_cast<size_t>(tipIdx) < rigNodeModel.size())
										anchorPos = glm::vec3(rigEntityWorld * rigNodeModel[static_cast<size_t>(tipIdx)][3]);
								}
								const Wui::WuiColor hiCol { 0.30f, 1.0f, 0.50f, 0.98f };
								PushOccludedWorldSegment(anchorPos, tgt, hiCol, 2.2f, selectedHandle);
								glm::mat4 tBasis(1.0f);
								tBasis[3] = glm::vec4(tgt, 1.0f);
								for (int axis = 0; axis < 3; ++axis)
									PushOccludedWorldCircle(tBasis, glm::vec3(0.0f), 0.11f * scaleAvg, axis, hiCol, 2.0f, selectedHandle, 16);
							}
						}
						else if (activePoseTarget == PoseRigTargetMode::AimTarget)
						{
							if (const auto* aim = registry.try_get<AimIkComponent>(selectedHandle))
							{
								const glm::vec3 tgt = ResolveEffectiveIkTargetPos(registry, aim->TargetEntityUuid, aim->TargetWorldPos);
								glm::vec3 eyePos = glm::vec3(rigEntityWorld * glm::vec4(0.0f, 1.55f, 0.0f, 1.0f));
								if (rigModelInfo.Model && !rigNodeModel.empty())
								{
									const int32_t aimIdx = FindNodeIndexByNameId(*rigModelInfo.Model, aim->AimBone);
									if (aimIdx >= 0 && static_cast<size_t>(aimIdx) < rigNodeModel.size())
										eyePos = glm::vec3(rigEntityWorld * rigNodeModel[static_cast<size_t>(aimIdx)][3]);
								}
								const Wui::WuiColor hiCol { 0.25f, 0.96f, 1.0f, 0.98f };
								PushOccludedWorldSegment(eyePos, tgt, hiCol, 2.2f, selectedHandle);
								glm::mat4 tBasis(1.0f);
								tBasis[3] = glm::vec4(tgt, 1.0f);
								for (int axis = 0; axis < 3; ++axis)
									PushOccludedWorldCircle(tBasis, glm::vec3(0.0f), 0.11f * scaleAvg, axis, hiCol, 2.0f, selectedHandle, 16);
							}
						}
					}

// ----------------------------------------------------------------------------
					if (selected.IsValid() && selected.HasComponent<MeshLODComponent>() && selected.HasComponent<TransformComponent>())
					{
						const auto& lod = selected.GetComponent<MeshLODComponent>();
						const glm::mat4 lodWorld = WorldMatrixOf(registry, selectedHandle);
						const glm::vec3 entCenter = glm::vec3(lodWorld[3]);
						const float scaleY = std::max(0.1f, glm::length(glm::vec3(lodWorld[1])));
						const float distToCam = glm::length(overlayCamera.Position - entCenter);

						const glm::vec3 badgeWorld = entCenter + glm::vec3(0.0f, scaleY * 0.6f + 0.5f, 0.0f);
						const glm::vec4 clipPos = overlayCamera.ViewProjection * glm::vec4(badgeWorld, 1.0f);
						if (clipPos.w > 0.05f)
						{
							const glm::vec2 ndc { clipPos.x / clipPos.w, clipPos.y / clipPos.w };
							const glm::vec2 badgePos {
								sceneRect.X + (ndc.x + 1.0f) * 0.5f * sceneRect.W,
								sceneRect.Y + (1.0f - ndc.y) * 0.5f * sceneRect.H
							};
							if (badgePos.x >= sceneRect.X && badgePos.x <= sceneRect.X + sceneRect.W &&
								badgePos.y >= sceneRect.Y && badgePos.y <= sceneRect.Y + sceneRect.H)
							{
								char lodTagText[64];
								const glm::vec4 glmCol = MeshLODManager::Get().GetLODColor(lod.CurrentLOD);
								Wui::WuiColor tagCol { glmCol.r, glmCol.g, glmCol.b, 1.0f };
								if (lod.CurrentLOD == 255)
								{
									std::snprintf(lodTagText, sizeof(lodTagText), "CULLED | Dist: %.1f m", distToCam);
								}
								else if (lod.CurrentLOD < 8)
								{
									std::snprintf(lodTagText, sizeof(lodTagText), "LOD %u | Dist: %.1f m",
										static_cast<unsigned>(lod.CurrentLOD), distToCam);
								}
								else
								{
									std::snprintf(lodTagText, sizeof(lodTagText), "LOD ? | Dist: %.1f m", distToCam);
								}

								const float fontSz = 11.5f;
								const float textW = ctx.MeasureTextWidth(lodTagText, fontSz);
								const Wui::WuiRect tagRect { badgePos.x - textW * 0.5f - 8.0f, badgePos.y - 20.0f, textW + 16.0f, 20.0f };
								if (!occ.IsWorldBadgeOccluded(badgeWorld, tagRect, selectedHandle))
								{
									Wui::PanelBackground(ctx, tagRect, Wui::WuiColor{ 0.05f, 0.10f, 0.15f, 0.90f }, 4.0f);
									Wui::HighlightOutline(ctx, tagRect, tagCol, 4.0f, 1.2f);
									Wui::Label(ctx, { tagRect.X + 8.0f, tagRect.Y + 3.0f }, lodTagText, tagCol, fontSz);
								}
							}
						}
					}

// ----------------------------------------------------------------------------
					struct MeshletBadgeCacheEntry
					{
						std::string SourceSig;
						uint32_t MaxV = 64u;
						uint32_t MaxT = 126u;
						size_t ClusterCount = 0;
						float BoundsMaxY = 0.5f;
					};
					static std::unordered_map<uint32_t, MeshletBadgeCacheEntry> s_MeshletBadgeCache;

					const bool showAllMeshlets = IsMeshletClustersVisible();
					for (const entt::entity handle : registry.view<TransformComponent, MeshletComponent>())
					{
						const auto& meshletComp = registry.get<MeshletComponent>(handle);
						if (!meshletComp.Enabled)
							continue;

						const bool isSelected = (handle == selectedHandle);
						if (!showAllMeshlets && !isSelected && !meshletComp.ShowClusters)
							continue;

						const glm::mat4 world = WorldMatrixOf(registry, handle);
						const uint32_t maxV = std::clamp(static_cast<uint32_t>(meshletComp.MaxVertices), 8u, 64u);
						const uint32_t maxT = std::clamp(static_cast<uint32_t>(meshletComp.MaxTriangles), 4u, 126u);

						std::string sourceSig;
						Ref<Mesh> cachedMeshAsset;
						const WhiteboxComponent* wbComp = registry.try_get<WhiteboxComponent>(handle);
						const MeshRendererComponent* mrComp = registry.try_get<MeshRendererComponent>(handle);
						if (wbComp)
						{
							sourceSig = "wb:" + std::to_string(wbComp->Shape) + ":" + std::to_string(wbComp->Subdivisions)
								+ ":" + std::to_string(wbComp->Steps) + ":" + std::to_string(wbComp->Dimensions.x)
								+ ":" + std::to_string(wbComp->Dimensions.y) + ":" + std::to_string(wbComp->Dimensions.z)
								+ ":" + std::to_string(wbComp->BevelSize);
						}
						else if (mrComp && mrComp->Mesh.HasPath())
						{
							cachedMeshAsset = Mesh::FindCachedWModel(mrComp->Mesh.Path);
							if (cachedMeshAsset)
							{
								sourceSig = "mesh:" + StringPool::Get().PathOf(mrComp->Mesh.Path)
									+ ":" + std::to_string(reinterpret_cast<uintptr_t>(cachedMeshAsset.get()))
									+ ":" + std::to_string(mrComp->MeshIndex);
							}
							else
							{
								sourceSig = "prim:" + std::to_string(static_cast<uint8_t>(mrComp->Primitive));
							}
						}
						else if (mrComp)
						{
							sourceSig = "prim:" + std::to_string(static_cast<uint8_t>(mrComp->Primitive));
						}
						else
						{
							continue;
						}

						const uint32_t eidKey = static_cast<uint32_t>(handle);
						MeshletBadgeCacheEntry& dbg = s_MeshletBadgeCache[eidKey];
						if (dbg.SourceSig != sourceSig || dbg.MaxV != maxV || dbg.MaxT != maxT || dbg.ClusterCount == 0)
						{
							dbg = MeshletBadgeCacheEntry {};
							dbg.SourceSig = sourceSig;
							dbg.MaxV = maxV;
							dbg.MaxT = maxT;

							if (cachedMeshAsset && mrComp && mrComp->Mesh.HasPath() && mrComp->MeshIndex == 0)
							{
								dbg.BoundsMaxY = cachedMeshAsset->GetBounds().Max.y;
								const std::string key = "wmodel:" + StringPool::Get().PathOf(mrComp->Mesh.Path);
								if (auto cachedGpu = MeshletBuilder::FindCachedGpuMeshlets(key, maxV, maxT))
									dbg.ClusterCount = cachedGpu->Clusters.size();
							}
							if (dbg.ClusterCount == 0)
							{
								std::vector<glm::vec3> vertices;
								std::vector<uint32_t> indices;
								if (wbComp)
								{
									WhiteboxMesh wbMesh;
									WhiteboxBuilder::BuildMesh(*wbComp, wbMesh);
									vertices = std::move(wbMesh.Vertices);
									indices = std::move(wbMesh.Indices);
								}
								else if (cachedMeshAsset)
								{
									const MeshDesc& md = cachedMeshAsset->GetDesc();
									const uint32_t stride = md.Layout.GetStride(0);
									const uint32_t vCount = cachedMeshAsset->GetVertexCount();
									if (stride >= sizeof(glm::vec3) && md.VertexData.size() >= static_cast<size_t>(vCount) * stride)
									{
										vertices.resize(vCount);
										for (uint32_t vi = 0; vi < vCount; ++vi)
											std::memcpy(&vertices[vi], md.VertexData.data() + static_cast<size_t>(vi) * stride, sizeof(glm::vec3));
										indices = md.Indices;
									}
								}
								else if (mrComp)
								{
									WhiteboxComponent dummyWb;
									dummyWb.Dimensions = glm::vec3(1.0f);
									dummyWb.Subdivisions = 4;
									dummyWb.Shape = (mrComp->Primitive == MeshRendererComponent::PrimitiveShape::Sphere)
										? static_cast<uint8_t>(WhiteboxComponent::ShapeType::Sphere)
										: static_cast<uint8_t>(WhiteboxComponent::ShapeType::Box);
									WhiteboxMesh wbMesh;
									WhiteboxBuilder::BuildMesh(dummyWb, wbMesh);
									vertices = std::move(wbMesh.Vertices);
									indices = std::move(wbMesh.Indices);
								}
								if (!vertices.empty() && indices.size() >= 3u)
								{
									float maxY = std::numeric_limits<float>::lowest();
									for (const glm::vec3& p : vertices)
										maxY = std::max(maxY, p.y);
									if (maxY > std::numeric_limits<float>::lowest())
										dbg.BoundsMaxY = maxY;
									if (mrComp && mrComp->Mesh.HasPath() && mrComp->MeshIndex == 0)
									{
										const std::string key = "wmodel:" + StringPool::Get().PathOf(mrComp->Mesh.Path);
										if (auto cachedGpu = MeshletBuilder::GetOrBuildCachedGpuMeshlets(key, vertices, indices, maxV, maxT))
											dbg.ClusterCount = cachedGpu->Clusters.size();
									}
									if (dbg.ClusterCount == 0)
									{
										std::vector<Meshlet> meshlets;
										std::vector<uint32_t> meshletVerts;
										std::vector<uint8_t> meshletTris;
										MeshletBuilder::BuildMeshlets(vertices, indices, meshlets, meshletVerts, meshletTris, maxV, maxT);
										dbg.ClusterCount = meshlets.size();
									}
								}
							}
						}

						if (dbg.ClusterCount == 0)
							continue;

						const glm::vec3 entCenter = glm::vec3(world[3]);
						const float scaleY = std::max(0.1f, glm::length(glm::vec3(world[1])));
						const glm::vec3 badgeWorld = entCenter + glm::vec3(0.0f, std::max(0.55f, dbg.BoundsMaxY) * scaleY + 0.35f, 0.0f);
						const glm::vec4 clipPos = overlayCamera.ViewProjection * glm::vec4(badgeWorld, 1.0f);
						if (clipPos.w > 0.05f)
						{
							const glm::vec2 ndc { clipPos.x / clipPos.w, clipPos.y / clipPos.w };
							const glm::vec2 badgePos {
								sceneRect.X + (ndc.x + 1.0f) * 0.5f * sceneRect.W,
								sceneRect.Y + (1.0f - ndc.y) * 0.5f * sceneRect.H
							};
							if (badgePos.x >= sceneRect.X && badgePos.x <= sceneRect.X + sceneRect.W &&
								badgePos.y >= sceneRect.Y && badgePos.y <= sceneRect.Y + sceneRect.H)
							{
								char badgeText[128];
								std::snprintf(badgeText, sizeof(badgeText), "Meshlets: %zu (≤64V/126T)", dbg.ClusterCount);
								const float fontSz = 11.5f;
								const float textW = ctx.MeasureTextWidth(badgeText, fontSz);
								const Wui::WuiRect badgeRect { badgePos.x - textW * 0.5f - 8.0f, badgePos.y - 20.0f, textW + 16.0f, 20.0f };
								if (!occ.IsWorldBadgeOccluded(badgeWorld, badgeRect, handle))
								{
									const Wui::WuiColor badgeBg { 0.06f, 0.10f, 0.18f, 0.90f };
									const Wui::WuiColor badgeBorder { 0.35f, 0.85f, 1.0f, 0.95f };
									const Wui::WuiColor textCol { 0.85f, 0.95f, 1.0f, 1.0f };
									Wui::PanelBackground(ctx, badgeRect, badgeBg, 4.0f);
									Wui::HighlightOutline(ctx, badgeRect, badgeBorder, 4.0f, 1.2f);
									Wui::Label(ctx, { badgeRect.X + 8.0f, badgeRect.Y + 3.0f }, badgeText, textCol, fontSz);
								}
							}
						}
					}

// ----------------------------------------------------------------------------
// ----------------------------------------------------------------------------
					Entity splineEntity;
					if (selected.IsValid())
					{
						if (selected.HasComponent<SplineComponent>())
						{
							splineEntity = selected;
						}
						else
						{
							const auto* hc = registry.try_get<HierarchyComponent>(selectedHandle);
							const entt::entity parentHandle = hc ? hc->Parent : entt::null;
							if (parentHandle != entt::null && registry.valid(parentHandle) && registry.all_of<SplineComponent>(parentHandle))
							{
								splineEntity = Entity(overlayScene.get(), parentHandle);
							}
						}
					}

					if (splineEntity.IsValid() && splineEntity.HasComponent<SplineComponent>())
					{
						std::vector<Entity> knots;
						const auto& children = Hierarchy::ChildrenOf(registry, static_cast<entt::entity>(splineEntity));
						for (const entt::entity h : children)
						{
							knots.push_back(Entity(overlayScene.get(), h));
						}

						if (knots.size() >= 2)
						{
							std::vector<glm::vec3> knotWorldPositions;
							knotWorldPositions.reserve(knots.size());
							for (auto& k : knots)
							{
								glm::vec3 wp = k.GetComponent<TransformComponent>().Location;
								if (k.HasComponent<WorldTransformComponent>())
									wp = glm::vec3(k.GetComponent<WorldTransformComponent>().Matrix[3]);
								knotWorldPositions.push_back(wp);
							}

							for (size_t k = 0; k < knotWorldPositions.size(); ++k)
							{
								const glm::vec3 kp = knotWorldPositions[k];
								const bool isKnotSelected = (static_cast<entt::entity>(knots[k]) == selectedHandle);
								const glm::vec4 clip = overlayCamera.ViewProjection * glm::vec4(kp, 1.0f);
								if (clip.w > 0.01f)
								{
									const float scrX = sceneRect.X + (clip.x / clip.w * 0.5f + 0.5f) * sceneRect.W;
									const float scrY = sceneRect.Y + (1.0f - (clip.y / clip.w * 0.5f + 0.5f)) * sceneRect.H;
									if (scrX >= sceneRect.X && scrX <= sceneRect.X + sceneRect.W &&
										scrY >= sceneRect.Y && scrY <= sceneRect.Y + sceneRect.H)
									{
										if (!occ.IsOccluded(kp, true, 0.04f, static_cast<entt::entity>(knots[k])))
										{
											char kTag[32];
											std::snprintf(kTag, sizeof(kTag), "K%zu", k);
											Wui::Label(ctx, { scrX + 6.0f, scrY - 8.0f }, kTag,
												isKnotSelected ? theme.Warning : theme.Text, 11.0f);
										}
									}
								}
							}
						}
					}

					
// ----------------------------------------------------------------------------
					auto drawOccludedCircle = [&](const glm::vec3& center, float radius, int planeAxis,
						const Wui::WuiColor& col, float th, entt::entity ign)
					{
						constexpr int kSegments = 32;
						constexpr float kTwoPi = 6.28318530718f;
						glm::vec3 pts[kSegments + 1];
						bool vis[kSegments + 1];
						for (int i = 0; i <= kSegments; ++i)
						{
							const float angle = static_cast<float>(i % kSegments) * (kTwoPi / static_cast<float>(kSegments));
							const float ca = std::cos(angle) * radius;
							const float sa = std::sin(angle) * radius;
							glm::vec3 curPoint = center;
							if (planeAxis == 0) // YZ
								curPoint += glm::vec3(0.0f, ca, sa);
							else if (planeAxis == 1)
								curPoint += glm::vec3(ca, 0.0f, sa);
							else // XY
								curPoint += glm::vec3(ca, sa, 0.0f);
							pts[i] = curPoint;
							vis[i] = !isOccluded(curPoint, false, 0.0f, ign);
						}

						for (int i = 0; i < kSegments; ++i)
						{
							const bool v0 = vis[i];
							const bool v1 = vis[i + 1];
							if (v0 && v1)
							{
								PushProjectedSegment(ctx, overlayCamera.ViewProjection, sceneRect,
									overlayCamera.ViewProjection * glm::vec4(pts[i], 1.0f),
									overlayCamera.ViewProjection * glm::vec4(pts[i + 1], 1.0f),
									col, th);
							}
							else if (v0 && !v1)
							{
								glm::vec3 pVis = pts[i], pOcc = pts[i + 1];
								for (int b = 0; b < 2; ++b)
								{
									glm::vec3 pMid = (pVis + pOcc) * 0.5f;
									if (!isOccluded(pMid, false, 0.0f, ign)) pVis = pMid; else pOcc = pMid;
								}
								PushProjectedSegment(ctx, overlayCamera.ViewProjection, sceneRect,
									overlayCamera.ViewProjection * glm::vec4(pts[i], 1.0f),
									overlayCamera.ViewProjection * glm::vec4(pVis, 1.0f),
									col, th);
							}
							else if (!v0 && v1)
							{
								glm::vec3 pOcc = pts[i], pVis = pts[i + 1];
								for (int b = 0; b < 2; ++b)
								{
									glm::vec3 pMid = (pVis + pOcc) * 0.5f;
									if (!isOccluded(pMid, false, 0.0f, ign)) pVis = pMid; else pOcc = pMid;
								}
								PushProjectedSegment(ctx, overlayCamera.ViewProjection, sceneRect,
									overlayCamera.ViewProjection * glm::vec4(pVis, 1.0f),
									overlayCamera.ViewProjection * glm::vec4(pts[i + 1], 1.0f),
									col, th);
							}
						}
					};

// ----------------------------------------------------------------------------
					if (selected.IsValid() && selected.HasComponent<BiomePCGComponent>() &&
						selected.HasComponent<TransformComponent>())
					{
						const auto& pcg = selected.GetComponent<BiomePCGComponent>();
						const auto& xf = selected.GetComponent<TransformComponent>();
						const glm::vec3 entCenter = xf.Location;

						const float scaleFactor = std::max({ std::abs(xf.Scale.x), std::abs(xf.Scale.z), 0.1f });
						const float pcgRadius = std::max(2.0f, pcg.BoundsRadius * scaleFactor);
						const auto* panel = m_Host.GetPcgEditorPanel();
						const auto* preview = panel ? panel->PreviewFor(selected) : nullptr;
						if (preview)
						{
							const auto& previewPoints = *preview;
							const size_t totalPts = previewPoints.size();
							const size_t maxVisible = 600;
							const size_t stride = std::max<size_t>(1, totalPts / maxVisible);
							const float crossSz = 0.25f * scaleFactor;
							for (size_t pIdx = 0; pIdx < totalPts; pIdx += stride)
							{
								const auto& pt = previewPoints[pIdx];
								if (glm::distance(cameraPos, pt.Position) > 300.0f)
									continue;

								const glm::vec4 clip = overlayCamera.ViewProjection * glm::vec4(pt.Position, 1.0f);
								if (clip.w <= 0.01f || std::abs(clip.x) > clip.w * 1.15f || std::abs(clip.y) > clip.w * 1.15f)
									continue;

								if (isOccluded(pt.Position, true, 0.04f, selectedHandle))
									continue;

								const Wui::WuiColor col { pt.ColorTag.r, pt.ColorTag.g, pt.ColorTag.b, pt.ColorTag.a };
								const glm::vec4 cX0 = overlayCamera.ViewProjection * glm::vec4(pt.Position - glm::vec3(crossSz, 0.0f, 0.0f), 1.0f);
								const glm::vec4 cX1 = overlayCamera.ViewProjection * glm::vec4(pt.Position + glm::vec3(crossSz, 0.0f, 0.0f), 1.0f);
								const glm::vec4 cZ0 = overlayCamera.ViewProjection * glm::vec4(pt.Position - glm::vec3(0.0f, 0.0f, crossSz), 1.0f);
								const glm::vec4 cZ1 = overlayCamera.ViewProjection * glm::vec4(pt.Position + glm::vec3(0.0f, 0.0f, crossSz), 1.0f);
								PushProjectedSegment(ctx, overlayCamera.ViewProjection, sceneRect, cX0, cX1, col, 1.6f);
								PushProjectedSegment(ctx, overlayCamera.ViewProjection, sceneRect, cZ0, cZ1, col, 1.6f);
							}
						}
						else
						{
							constexpr int kGrid = 10;
							const float kStep = std::max(2.0f, (pcgRadius * 2.0f) / static_cast<float>(kGrid));
							const float cs = 0.25f * scaleFactor;
							const Wui::WuiColor col { 0.95f, 0.85f, 0.35f, 0.80f };
							for (int z = -kGrid / 2; z <= kGrid / 2; ++z)
							{
								for (int x = -kGrid / 2; x <= kGrid / 2; ++x)
								{
									glm::vec3 samplePos = entCenter + glm::vec3(static_cast<float>(x) * kStep, 0.0f, static_cast<float>(z) * kStep);
									if (glm::distance(samplePos, entCenter) > pcgRadius) continue;
									float gH = entCenter.y;
									if (sampleTerrainWorldHeight(samplePos.x, samplePos.z, gH))
										samplePos.y = gH + 0.05f;

									if (isOccluded(samplePos, true, 0.04f, selectedHandle))
										continue;

									const glm::vec4 cX0 = overlayCamera.ViewProjection * glm::vec4(samplePos - glm::vec3(cs, 0.0f, 0.0f), 1.0f);
									const glm::vec4 cX1 = overlayCamera.ViewProjection * glm::vec4(samplePos + glm::vec3(cs, 0.0f, 0.0f), 1.0f);
									const glm::vec4 cZ0 = overlayCamera.ViewProjection * glm::vec4(samplePos - glm::vec3(0.0f, 0.0f, cs), 1.0f);
									const glm::vec4 cZ1 = overlayCamera.ViewProjection * glm::vec4(samplePos + glm::vec3(0.0f, 0.0f, cs), 1.0f);
									PushProjectedSegment(ctx, overlayCamera.ViewProjection, sceneRect, cX0, cX1, col, 1.4f);
									PushProjectedSegment(ctx, overlayCamera.ViewProjection, sceneRect, cZ0, cZ1, col, 1.4f);
								}
							}
						}

						if (pcg.AutoDeformTerrain != 0)
						{
							const Wui::WuiColor roadSlopeCol { 0.90f, 0.75f, 0.30f, 0.80f };
							for (auto [sh, splineComp] : registry.view<SplineComponent>().each())
							{
								Spline3D spline;
								std::vector<glm::vec3> knots;
								const auto& children = Hierarchy::ChildrenOf(registry, sh);
								for (entt::entity ch : children)
								{
									if (const auto* kxf = registry.try_get<TransformComponent>(ch))
										knots.push_back(kxf->Location);
								}
								if (knots.size() >= 2)
								{
									for (const auto& k : knots)
										spline.AddPoint(k);
									spline.SetClosedLoop(splineComp.ClosedLoop != 0);
									spline.UpdateTangents();
									const float totalLen = spline.GetTotalLength();
									if (totalLen > 1.0f)
									{
										const float halfW = splineComp.RoadWidth * 0.5f;
										const float slopeMargin = 3.0f;
										const float step = 2.0f;
										const int numSamples = static_cast<int>(totalLen / step);
										glm::vec3 prevLeftSlope(0.0f), prevRightSlope(0.0f);
										bool prevLeftVis = false, prevRightVis = false;
										for (int i = 0; i <= numSamples; ++i)
										{
											const float d = std::min(static_cast<float>(i) * step, totalLen);
											glm::vec3 pos, tan;
											spline.SampleAtDistance(d, pos, tan);
											const glm::vec3 side = glm::normalize(glm::cross(tan, glm::vec3(0, 1, 0)));
											const glm::vec3 curLeftSlope = pos - side * (halfW + slopeMargin);
											const glm::vec3 curRightSlope = pos + side * (halfW + slopeMargin);
											const bool curLeftVis = !isOccluded(curLeftSlope, true, 0.05f, selectedHandle);
											const bool curRightVis = !isOccluded(curRightSlope, true, 0.05f, selectedHandle);

											if (i > 0)
											{
												if (prevLeftVis && curLeftVis)
													PushProjectedSegment(ctx, overlayCamera.ViewProjection, sceneRect,
														overlayCamera.ViewProjection * glm::vec4(prevLeftSlope, 1.0f),
														overlayCamera.ViewProjection * glm::vec4(curLeftSlope, 1.0f),
														roadSlopeCol, 1.5f);
												if (prevRightVis && curRightVis)
													PushProjectedSegment(ctx, overlayCamera.ViewProjection, sceneRect,
														overlayCamera.ViewProjection * glm::vec4(prevRightSlope, 1.0f),
														overlayCamera.ViewProjection * glm::vec4(curRightSlope, 1.0f),
														roadSlopeCol, 1.5f);
											}
											prevLeftSlope = curLeftSlope;
											prevRightSlope = curRightSlope;
											prevLeftVis = curLeftVis;
											prevRightVis = curRightVis;
										}
									}
								}
							}
						}
					}


// ----------------------------------------------------------------------------
					const bool hasBtPreview = g_EQSPreviewState.Evaluated && !g_EQSPreviewState.Candidates.empty();

					if (hasBtPreview)
					{
						const entt::entity targetHandle = g_EQSPreviewState.TargetEntity;
						glm::vec3 querierPos = g_EQSPreviewState.QuerierPos;
						float queryR = std::max(2.0f, g_EQSPreviewState.QueryRadius);
						uint32_t threatHint = g_EQSPreviewState.ThreatEntityHint;
						uint8_t bestCoverFound = g_EQSPreviewState.Evaluated ? 1 : 0;

						const Wui::WuiColor eqsCyan { 0.20f, 0.80f, 0.95f, 0.85f };
						drawOccludedCircle(querierPos, queryR, 1, eqsCyan, 2.0f, targetHandle);
						drawOccludedCircle(querierPos, queryR * 0.5f, 1, Wui::WuiColor{ 0.20f, 0.80f, 0.95f, 0.40f }, 1.2f, targetHandle);

						const glm::vec3 threatPos = g_EQSPreviewState.ThreatPos;
						const Wui::WuiColor threatColor { 0.95f, 0.15f, 0.15f, 0.95f };
						const float tCross = 0.5f;
						PushOccludedWorldSegment(threatPos - glm::vec3(tCross, 0, 0), threatPos + glm::vec3(tCross, 0, 0), threatColor, 2.2f, targetHandle);
						PushOccludedWorldSegment(threatPos - glm::vec3(0, tCross, 0), threatPos + glm::vec3(0, tCross, 0), threatColor, 2.2f, targetHandle);
						PushOccludedWorldSegment(threatPos - glm::vec3(0, 0, tCross), threatPos + glm::vec3(0, 0, tCross), threatColor, 2.2f, targetHandle);
						drawOccludedCircle(threatPos, 0.35f, 1, threatColor, 1.8f, targetHandle);
						PushOccludedWorldSegment(threatPos, querierPos, Wui::WuiColor{ 0.95f, 0.25f, 0.15f, 0.65f }, 1.4f, targetHandle);

						if (!g_EQSPreviewState.Candidates.empty())
						{
							float minScore = 1e9f;
							float maxScore = -1e9f;
							for (const auto& cand : g_EQSPreviewState.Candidates)
							{
								if (!cand.FilteredOut)
								{
									minScore = std::min(minScore, cand.TotalScore);
									maxScore = std::max(maxScore, cand.TotalScore);
								}
							}
							if (maxScore <= minScore)
							{
								minScore = 0.0f;
								maxScore = 1.0f;
							}

							for (const auto& cand : g_EQSPreviewState.Candidates)
							{
								if (cand.FilteredOut)
								{
									const Wui::WuiColor cCol { 0.55f, 0.06f, 0.08f, 0.45f };
									const float cs = 0.10f;
									PushOccludedWorldSegment(cand.Position - glm::vec3(cs, 0, 0), cand.Position + glm::vec3(cs, 0, 0), cCol, 1.0f, targetHandle);
									PushOccludedWorldSegment(cand.Position - glm::vec3(0, 0, cs), cand.Position + glm::vec3(0, 0, cs), cCol, 1.0f, targetHandle);
									continue;
								}

								const float t = std::clamp((cand.TotalScore - minScore) / (maxScore - minScore), 0.0f, 1.0f);
								Wui::WuiColor cCol;
								if (t < 0.5f)
								{
									const float u = t / 0.5f;
									cCol.R = glm::mix(0.85f, 0.98f, u);
									cCol.G = glm::mix(0.10f, 0.72f, u);
									cCol.B = glm::mix(0.15f, 0.10f, u);
									cCol.A = glm::mix(0.75f, 0.90f, u);
								}
								else
								{
									const float u = (t - 0.5f) / 0.5f;
									cCol.R = glm::mix(0.98f, 0.10f, u);
									cCol.G = glm::mix(0.72f, 0.98f, u);
									cCol.B = glm::mix(0.10f, 0.35f, u);
									cCol.A = glm::mix(0.90f, 0.98f, u);
								}

								const float cs = 0.16f + t * 0.12f;
								const float thickness = 1.5f + t * 1.0f;
								PushOccludedWorldSegment(cand.Position - glm::vec3(cs, 0, 0), cand.Position + glm::vec3(cs, 0, 0), cCol, thickness, targetHandle);
								PushOccludedWorldSegment(cand.Position - glm::vec3(0, 0, cs), cand.Position + glm::vec3(0, 0, cs), cCol, thickness, targetHandle);

								if (t > 0.85f)
								{
									PushOccludedWorldSegment(cand.Position, cand.Position + glm::vec3(0.0f, 0.40f, 0.0f), cCol, thickness, targetHandle);
								}
							}
						}


						if (bestCoverFound != 0 || g_EQSPreviewState.Evaluated)
						{
							const glm::vec3 bestCover = g_EQSPreviewState.Evaluated
								? g_EQSPreviewState.BestCoverPos : (querierPos + glm::vec3(5.0f, 0.0f, 5.0f));
							const Wui::WuiColor goldMarker { 0.98f, 0.85f, 0.15f, 1.0f };

							PushOccludedWorldSegment(bestCover, bestCover + glm::vec3(0.0f, 3.8f, 0.0f), goldMarker, 2.8f, targetHandle);

							drawOccludedCircle(bestCover, 0.50f, 1, goldMarker, 2.2f, targetHandle);
							drawOccludedCircle(bestCover, 1.00f, 1, Wui::WuiColor{ 0.98f, 0.85f, 0.15f, 0.45f }, 1.5f, targetHandle);

							const float dSz = 0.45f;
							const float dH = 1.6f;
							const glm::vec3 pN = bestCover + glm::vec3(0, dH, dSz);
							const glm::vec3 pS = bestCover + glm::vec3(0, dH, -dSz);
							const glm::vec3 pE = bestCover + glm::vec3(dSz, dH, 0);
							const glm::vec3 pW = bestCover + glm::vec3(-dSz, dH, 0);
							const glm::vec3 pTop = bestCover + glm::vec3(0, dH + dSz, 0);
							const glm::vec3 pBot = bestCover + glm::vec3(0, dH - dSz, 0);

							PushOccludedWorldSegment(pN, pE, goldMarker, 2.2f, targetHandle);
							PushOccludedWorldSegment(pE, pS, goldMarker, 2.2f, targetHandle);
							PushOccludedWorldSegment(pS, pW, goldMarker, 2.2f, targetHandle);
							PushOccludedWorldSegment(pW, pN, goldMarker, 2.2f, targetHandle);

							PushOccludedWorldSegment(pN, pTop, goldMarker, 2.0f, targetHandle);
							PushOccludedWorldSegment(pE, pTop, goldMarker, 2.0f, targetHandle);
							PushOccludedWorldSegment(pS, pTop, goldMarker, 2.0f, targetHandle);
							PushOccludedWorldSegment(pW, pTop, goldMarker, 2.0f, targetHandle);

							PushOccludedWorldSegment(pN, pBot, goldMarker, 2.0f, targetHandle);
							PushOccludedWorldSegment(pE, pBot, goldMarker, 2.0f, targetHandle);
							PushOccludedWorldSegment(pS, pBot, goldMarker, 2.0f, targetHandle);
							PushOccludedWorldSegment(pW, pBot, goldMarker, 2.0f, targetHandle);
						}
					}


// ----------------------------------------------------------------------------
					if (selected.IsValid() && selected.HasComponent<FoliageInteractionComponent>() &&
						selected.HasComponent<TransformComponent>())
					{
						const auto& fol = selected.GetComponent<FoliageInteractionComponent>();
						const auto& xf = selected.GetComponent<TransformComponent>();
						const glm::vec3 entCenter = xf.Location;

						const float radius = std::max(0.2f, fol.PushRadius);
						if (g_FoliagePreviewState.TargetEntity == selectedHandle && g_FoliagePreviewState.Active)
						{
							glm::vec3 disp = g_FoliagePreviewState.Displacement;
							if (glm::length(disp) < 0.01f)
								disp = glm::vec3(fol.PushStrength, 0.0f, 0.0f);
							if (glm::length(disp) >= 0.01f)
							{
								const glm::vec3 arrowStart = entCenter;
								const glm::vec3 arrowEnd = entCenter + glm::normalize(disp) * std::min(radius * 1.2f, glm::length(disp) * 1.5f);
								const Wui::WuiColor arrowCol { 0.15f, 0.95f, 0.50f, 0.95f };
								PushOccludedWorldSegment(arrowStart, arrowEnd, arrowCol, 2.6f, selectedHandle);

								const glm::vec3 arrowDir = glm::normalize(arrowEnd - arrowStart);
								const glm::vec3 arrowSide = glm::cross(arrowDir, glm::vec3(0, 1, 0)) * 0.25f;
								PushOccludedWorldSegment(arrowEnd, arrowEnd - arrowDir * 0.35f + arrowSide, arrowCol, 2.2f, selectedHandle);
								PushOccludedWorldSegment(arrowEnd, arrowEnd - arrowDir * 0.35f - arrowSide, arrowCol, 2.2f, selectedHandle);
							}
						}
					}

// ---- Script Component Entity-Reference Topology Links (Depth-Occluded 3D Gizmo) ----
					if (selectedHandle != entt::null && registry.valid(selectedHandle)
						&& registry.all_of<TransformComponent>(selectedHandle))
					{
						const auto resolveEntityWorldMatrix = [&registry](entt::entity handle) -> glm::mat4
						{
							if (const auto* wt = registry.try_get<WorldTransformComponent>(handle))
								return wt->Matrix;
							if (const auto* tf = registry.try_get<TransformComponent>(handle))
								return tf->GetLocalMatrix();
							return glm::mat4(1.0f);
						};
						const glm::mat4 srcWorld = resolveEntityWorldMatrix(selectedHandle);
						const glm::vec3 srcPos = glm::vec3(srcWorld[3]);
						const Schema::SchemaRegistry& schemas = overlayScene->GetContext().Schemas();

						const auto drawOccludedDiamond = [&](const glm::vec3& center, float radius,
							const Wui::WuiColor& color, entt::entity ignoreEnt)
						{
							const glm::vec3 px = center + glm::vec3(radius, 0.0f, 0.0f);
							const glm::vec3 nx = center - glm::vec3(radius, 0.0f, 0.0f);
							const glm::vec3 py = center + glm::vec3(0.0f, radius, 0.0f);
							const glm::vec3 ny = center - glm::vec3(0.0f, radius, 0.0f);
							const glm::vec3 pz = center + glm::vec3(0.0f, 0.0f, radius);
							const glm::vec3 nz = center - glm::vec3(0.0f, 0.0f, radius);
							const glm::vec3 eq[4] = { px, pz, nx, nz };
							for (int k = 0; k < 4; ++k)
							{
								const glm::vec3& a = eq[k];
								const glm::vec3& b = eq[(k + 1) % 4];
								PushOccludedWorldSegment(a, b, color, 1.8f, ignoreEnt);
								PushOccludedWorldSegment(py, a, color, 1.8f, ignoreEnt);
								PushOccludedWorldSegment(ny, a, color, 1.8f, ignoreEnt);
							}
						};

						const Wui::WuiColor linkColor { 0.25f, 0.88f, 1.0f, 0.95f };
						const Wui::WuiColor arrowColor { 1.0f, 0.82f, 0.28f, 0.95f };

						for (const Schema::TypeSchema* schema : schemas.List(Schema::TypeCategory::Component))
						{
							if (!schema || !schema->Storage || schema->Storage->ComponentId == 0)
								continue;
							const auto* storage = registry.storage(schema->Storage->ComponentId);
							if (!storage || !storage->contains(selectedHandle))
								continue;
							const void* compInstance = storage->value(selectedHandle);
							if (!compInstance)
								continue;

							for (const Schema::FieldSchema& field : schema->Fields)
							{
								if (!ScriptComponentRegistry::IsEntityReferenceField(field) || !field.Get)
									continue;
								const Schema::Value val = field.Get(compInstance);
								uint64_t targetUuid = 0;
								if (const auto* u64 = std::get_if<uint64_t>(&val))
									targetUuid = *u64;
								else if (const auto* i64 = std::get_if<int64_t>(&val))
									targetUuid = *i64 >= 0 ? static_cast<uint64_t>(*i64) : 0ull;
								if (targetUuid == 0)
									continue;

								Entity targetEntity = overlayScene->GetEntityByUUID(targetUuid);
								if (!targetEntity.IsValid())
									continue;
								const entt::entity targetHandle = static_cast<entt::entity>(targetEntity);
								if (targetHandle == selectedHandle || !registry.valid(targetHandle)
									|| !registry.all_of<TransformComponent>(targetHandle))
									continue;

								const glm::mat4 dstWorld = resolveEntityWorldMatrix(targetHandle);
								const glm::vec3 dstPos = glm::vec3(dstWorld[3]);
								const glm::vec3 delta = dstPos - srcPos;
								const float dist = glm::length(delta);
								if (dist < 1e-4f)
									continue;

								const glm::vec3 dir = delta / dist;
								const glm::vec3 refUp = (std::abs(dir.y) > 0.95f)
									? glm::vec3(1.0f, 0.0f, 0.0f)
									: glm::vec3(0.0f, 1.0f, 0.0f);
								const glm::vec3 side = glm::normalize(glm::cross(dir, refUp));
								const glm::vec3 up = glm::normalize(glm::cross(side, dir));

								occ.PushOccludedWorldSegment(ctx, srcPos, dstPos, linkColor, 2.2f, selectedHandle);

								const float arrowLen = std::clamp(dist * 0.12f, 0.22f, 0.65f);
								const float arrowHalfW = arrowLen * 0.45f;
								const glm::vec3 arrowTip = glm::mix(srcPos, dstPos, 0.72f);
								const glm::vec3 arrowBase = arrowTip - dir * arrowLen;
								occ.PushOccludedWorldSegment(ctx, arrowTip, arrowBase + side * arrowHalfW, arrowColor, 2.2f, selectedHandle);
								occ.PushOccludedWorldSegment(ctx, arrowTip, arrowBase - side * arrowHalfW, arrowColor, 2.2f, selectedHandle);
								occ.PushOccludedWorldSegment(ctx, arrowTip, arrowBase + up * arrowHalfW, arrowColor, 2.2f, selectedHandle);
								occ.PushOccludedWorldSegment(ctx, arrowTip, arrowBase - up * arrowHalfW, arrowColor, 2.2f, selectedHandle);

								const float srcDiamondR = std::clamp(dist * 0.035f, 0.12f, 0.28f);
								const float dstDiamondR = std::clamp(dist * 0.045f, 0.16f, 0.34f);
								drawOccludedDiamond(srcPos, srcDiamondR, linkColor, selectedHandle);
								drawOccludedDiamond(dstPos, dstDiamondR, arrowColor, targetHandle);
							}
						}
					}

// ----------------------------------------------------------------------------

				}
			}
		}

// ----------------------------------------------------------------------------
		const Wui::GizmoCamera levelCam = m_Host.GetGizmoCamera();
		const glm::vec3 camPos = levelCam.Position;

		size_t entityCount = 0;
		if (const Ref<Scene> gridScene = m_Host.GetActiveScene())
		{
			const entt::registry& gridRegistry = std::as_const(*gridScene).GetRegistry();
			entityCount = gridRegistry.view<UUIDComponent>().size();
		}
		char hudLine1[160] = {};
		char hudLine2[160] = {};

		ViewportOcclusionHelper postOcc;
		const Ref<Scene> postOccScene = m_Host.GetActiveScene();
		const entt::entity postOccSelected = (selected.IsValid() && selected.GetScene() == postOccScene.get())
			? static_cast<entt::entity>(selected) : entt::null;

		// ==================== World Partition & Streaming Grid ====================
		int32_t activeChunkX = 0;
		int32_t activeChunkY = 0;
		int32_t activeChunkZ = 0;
		size_t authoredChunkCount = 0;
		if (!play && IsWorldPartitionVisible())
		{
			const Level::LevelPartitionSettings partSettings = m_Host.GetLevelPartitionSettings();
			const float chunkSize = static_cast<float>(partSettings.GridCellSize > 0 ? partSettings.GridCellSize : 64);
			const Level::PartitionGridPlane planeMode = partSettings.GridPlane;

			activeChunkX = static_cast<int32_t>(std::floor(camPos.x / chunkSize));
			activeChunkY = static_cast<int32_t>(std::floor(camPos.y / chunkSize));
			activeChunkZ = static_cast<int32_t>(std::floor(camPos.z / chunkSize));

			// Calculate entity distribution density across chunks
			const Ref<Scene> activeScene = m_Host.GetActiveScene();
			if (activeScene)
			{
				std::unordered_set<int64_t> chunkSet;
				const entt::registry& reg = std::as_const(*activeScene).GetRegistry();
				auto transformView = reg.view<TransformComponent>();
				for (auto entity : transformView)
				{
					const auto& tc = transformView.get<TransformComponent>(entity);
					int32_t cA = static_cast<int32_t>(std::floor(tc.Location.x / chunkSize));
					int32_t cB = static_cast<int32_t>(std::floor(tc.Location.z / chunkSize));
					if (planeMode == Level::PartitionGridPlane::VerticalXY)
					{
						cA = static_cast<int32_t>(std::floor(tc.Location.x / chunkSize));
						cB = static_cast<int32_t>(std::floor(tc.Location.y / chunkSize));
					}
					else if (planeMode == Level::PartitionGridPlane::VerticalZY)
					{
						cA = static_cast<int32_t>(std::floor(tc.Location.z / chunkSize));
						cB = static_cast<int32_t>(std::floor(tc.Location.y / chunkSize));
					}
					const int64_t key = (static_cast<int64_t>(cA) << 32) ^ static_cast<uint32_t>(cB);
					chunkSet.insert(key);
				}
				authoredChunkCount = chunkSet.size();
			}

			const char* planeTag = "XZ";
			if (planeMode == Level::PartitionGridPlane::VerticalXY) planeTag = "XY";
			else if (planeMode == Level::PartitionGridPlane::VerticalZY) planeTag = "ZY";
			else if (planeMode == Level::PartitionGridPlane::Isometric) planeTag = "ISO";
			else if (planeMode == Level::PartitionGridPlane::Full3D) planeTag = "3D";

			std::snprintf(hudLine1, sizeof(hudLine1),
				"Partition %um [%s] | Chunk (%d, %d) | Authored: %zu Chunks",
				partSettings.GridCellSize, planeTag,
				activeChunkX, (planeMode == Level::PartitionGridPlane::VerticalXY || planeMode == Level::PartitionGridPlane::VerticalZY) ? activeChunkY : activeChunkZ, authoredChunkCount);

			if (m_Host.IsFlyNavigating() || m_Host.GetFlySpeedTimer() > 0.0f)
			{
				char flyInfo[48] = {};
				const float curSpeed = 12.0f * m_Host.GetFlySpeedScale();
				std::snprintf(flyInfo, sizeof(flyInfo), " | Fly: %.1f m/s (%.1fx)", curSpeed, m_Host.GetFlySpeedScale());
				std::strncat(hudLine1, flyInfo, sizeof(hudLine1) - std::strlen(hudLine1) - 1);
			}
		}
		else if (m_Host.IsReferenceGridEnabled())
		{
			const char* axisTag = "Free (XZ)";
			switch (currentVp)
			{
			case World::ViewportViewpoint::Free:   axisTag = "Free (XZ)"; break;
			case World::ViewportViewpoint::Top:    axisTag = "Top (XZ)"; break;
			case World::ViewportViewpoint::Bottom: axisTag = "Bottom (XZ)"; break;
			case World::ViewportViewpoint::Front:  axisTag = "Front (XY)"; break;
			case World::ViewportViewpoint::Back:   axisTag = "Back (XY)"; break;
			case World::ViewportViewpoint::Right:  axisTag = "Right (ZY)"; break;
			case World::ViewportViewpoint::Left:   axisTag = "Left (ZY)"; break;
			}
			const float scaleValue = isOrtho ? levelCam.OrthographicSize : levelCam.Distance;
			const char* gridStepLabel = "Grid 1m/10m";
			if (scaleValue > 300.0f)
				gridStepLabel = "Grid 50m/100m";
			else if (scaleValue > 60.0f)
				gridStepLabel = "Grid 10m/50m";

			std::snprintf(hudLine1, sizeof(hudLine1),
				"%s | %s | Scale: %.1fu", gridStepLabel, axisTag, scaleValue);

			if (m_Host.IsFlyNavigating() || m_Host.GetFlySpeedTimer() > 0.0f)
			{
				char flyInfo[48] = {};
				const float curSpeed = 12.0f * m_Host.GetFlySpeedScale();
				std::snprintf(flyInfo, sizeof(flyInfo), " | Fly: %.1f m/s (%.1fx)", curSpeed, m_Host.GetFlySpeedScale());
				std::strncat(hudLine1, flyInfo, sizeof(hudLine1) - std::strlen(hudLine1) - 1);
			}
		}
			std::string layersText;
			for (const Level::DataLayerDefinition& layer : m_Host.GetLevelDataLayers())
			{
				if (layer.Name.empty())
					continue;
				if ((layer.LayerMask & m_Host.GetActiveDataLayers()) == 0)
					continue;
				if (!layersText.empty())
					layersText += "+";
				layersText += layer.Name;
			}
			if (layersText.empty())
				layersText = "all";
			std::snprintf(hudLine2, sizeof(hudLine2),
				"Layers: [%s] | Entities: %zu", layersText.c_str(), entityCount);


		// ⑥ Fly-through camera speed floating badge centered in viewport
		if (m_Host.IsFlyNavigating() || m_Host.GetFlySpeedTimer() > 0.0f)
		{
			const float speedScale = m_Host.GetFlySpeedScale();
			const float curSpeed = 12.0f * speedScale;
			char speedText[64] = {};
			std::snprintf(speedText, sizeof(speedText), ": %.1f m/s (%.1fx)", curSpeed, speedScale);

			const float badgeTextW = ctx.MeasureTextWidth(speedText, 13.0f);
			const float badgeW = badgeTextW + 36.0f;
			const float badgeH = 28.0f;
			const Wui::WuiRect badgeRect {
				sceneRect.X + (sceneRect.W - badgeW) * 0.5f,
				sceneRect.Y + kChromePad + kPillH + 8.0f,
				badgeW,
				badgeH
			};

			const Wui::WuiColor badgeBg = theme.CardBg;
			const Wui::WuiColor badgeBorder = theme.Info;
			const Wui::WuiColor badgeTextCol = theme.TextBright;

			Wui::PanelBackground(ctx, badgeRect, badgeBg, 14.0f);
			Wui::HighlightOutline(ctx, badgeRect, badgeBorder, 14.0f, 1.2f);
			Wui::Label(ctx, { badgeRect.X + 18.0f, badgeRect.Y + 7.0f }, speedText, badgeTextCol, 13.0f);
			ctx.RegisterOverlayRect(badgeRect);
		}

		// ---- Camera Picture-in-Picture Preview ----
		//
// ---- 3D NavMesh & AI Navigation Visualization ----
		const bool anyNavRequested = !play && m_ShowNavMesh;
		const Ref<Scene> navScene = m_Host.GetActiveScene();
		if (anyNavRequested && navScene && m_Host.HasRenderedScene())
		{
			const Wui::GizmoCamera debugCamera = m_Host.GetGizmoCamera();
			postOcc.EnsureInit(navScene, true, debugCamera, sceneRect, postOccSelected);
			const glm::mat4& viewProj = debugCamera.ViewProjection;
			Wui::ClipScope navClip(ctx, sceneRect);

			const auto& registry = std::as_const(*navScene).GetRegistry();
			for (auto [handle, areaComp] : registry.view<NavMeshAreaModifierComponent>().each())
			{
				if (areaComp.ClearanceHeight > 0.0f)
				{
					glm::vec3 badgeWorld { 0.0f };
					if (registry.any_of<TransformComponent>(handle))
					{
						const glm::mat4 areaWorld = WorldMatrixOf(registry, handle);
						badgeWorld = glm::vec3(areaWorld * glm::vec4(0.0f, areaComp.Extents.y, 0.0f, 1.0f))
							+ glm::vec3(0.0f, 0.35f, 0.0f);
					}
					const glm::vec4 clipPos = viewProj * glm::vec4(badgeWorld, 1.0f);
					if (clipPos.w > 0.05f)
					{
						const glm::vec3 ndc = glm::vec3(clipPos) / clipPos.w;
						if (ndc.z >= -1.0f && ndc.z <= 1.0f)
						{
							const glm::vec2 badgePos {
								sceneRect.X + (ndc.x * 0.5f + 0.5f) * sceneRect.W,
								sceneRect.Y + (1.0f - (ndc.y * 0.5f + 0.5f)) * sceneRect.H
							};
							if (badgePos.x >= sceneRect.X && badgePos.x <= sceneRect.X + sceneRect.W &&
								badgePos.y >= sceneRect.Y && badgePos.y <= sceneRect.Y + sceneRect.H)
							{
								char clearText[64];
								std::snprintf(clearText, sizeof(clearText), "Clearance: %.1fm", areaComp.ClearanceHeight);
								const float fontSz = 11.0f;
								const float textW = ctx.MeasureTextWidth(clearText, fontSz);
								const Wui::WuiRect tagRect { badgePos.x - textW * 0.5f - 6.0f, badgePos.y - 18.0f, textW + 12.0f, 18.0f };
								if (!postOcc.IsWorldBadgeOccluded(badgeWorld, tagRect, entt::null))
								{
									Wui::PanelBackground(ctx, tagRect, Wui::WuiColor{ 0.05f, 0.12f, 0.20f, 0.88f }, 4.0f);
									Wui::HighlightOutline(ctx, tagRect, Wui::WuiColor{ 0.20f, 0.85f, 1.00f, 0.90f }, 4.0f, 1.2f);
									Wui::Label(ctx, { tagRect.X + 6.0f, tagRect.Y + 2.5f }, clearText, Wui::WuiColor{ 0.20f, 0.85f, 1.00f, 0.90f }, fontSz);
								}
							}
						}
					}
				}
			}
		}

		// Viewport status card positioned at bottom-right corner
		const bool compactHud = (sceneRect.W < 640.0f || sceneRect.H < 360.0f);
		const float hudFont = compactHud ? 10.5f : 11.5f;
		const float hudPadX = compactHud ? 8.0f : 10.0f;
		const float hudGap = compactHud ? 4.0f : 8.0f;
		const float hudMargin = compactHud ? 8.0f : 12.0f;
		const float axisAvoid = (sceneRect.W >= 420.0f) ? (compactHud ? 48.0f : 56.0f) : 0.0f;
		const Ref<Scene> hudScene = m_Host.GetActiveScene();
		const bool showLodHudCard = !play && m_ShowLODHud && hudScene && m_Host.HasRenderedScene();
		const bool lodAtBottomLeft = showLodHudCard && !previewVisible && sceneRect.W >= 340.0f;
		float lodHudW = 0.0f;
		std::string lodLine1;
		std::string lodLine2;
		if (showLodHudCard)
		{
			const auto& lodStats = MeshLODManager::Get().GetStats();
			const size_t octreeNodes = hudScene->GetOctree().GetTotalNodeCount();
			const size_t octreeElements = hudScene->GetOctree().GetTotalElementCount();
			{
				char buf[128];
				const std::string octreePrefix = Wui::Tr("viewport.hud.octree", "Octree");
				std::snprintf(buf, sizeof(buf), "%s: %zu | %zu", octreePrefix.c_str(), octreeNodes, octreeElements);
				lodLine1 = buf;
			}
			if (IsMeshletClustersVisible())
			{
				const MeshletCullStats ms = SceneRenderer::GetLastMeshletStats();
				const uint32_t culledClusters = ms.FrustumCulledClusters + ms.ConeCulledClusters + ms.HiZCulledClusters;
				lodLine2 = Wui::TrFormat("viewport.hud.meshlets",
					"Meshlets ({mode}): {vis} vis / {culled} culled / {total} total",
					{
						{ "mode", SceneRenderer::IsGpuMeshletCullingActive() ? "GPU" : "CPU" },
						{ "vis", std::to_string(ms.VisibleClusters) },
						{ "culled", std::to_string(culledClusters) },
						{ "total", std::to_string(ms.TotalClusters) }
					});
			}
			else
			{
				char buf[128];
				std::snprintf(buf, sizeof(buf), "LOD0: %u | LOD1: %u | LOD2: %u | Culled: %u",
					lodStats.LOD0Count, lodStats.LOD1Count, lodStats.LOD2Count, lodStats.CulledCount);
				lodLine2 = buf;
			}
			const float t1W = ctx.MeasureTextWidth(lodLine1, hudFont);
			const float t2W = ctx.MeasureTextWidth(lodLine2, hudFont);
			const float lodMaxW = lodAtBottomLeft
				? std::max(120.0f, std::min(300.0f, sceneRect.W * 0.45f))
				: std::max(120.0f, std::min(sceneRect.W - axisAvoid - hudMargin * 2.0f, sceneRect.W * 0.44f));
			const float minLodW = std::min(150.0f, lodMaxW);
			lodHudW = std::clamp(std::max(t1W, t2W) + hudPadX * 2.0f, minLodW, lodMaxW);
		}
		const float rightCornerMaxW = std::max(120.0f,
			std::min(sceneRect.W - axisAvoid - hudMargin * 2.0f - (lodAtBottomLeft ? (lodHudW + hudGap) : 0.0f),
				sceneRect.W * 0.46f));
		const bool hasHudData = (!play && (hudLine1[0] != '\0' || entityCount > 0 || !m_Host.GetLevelDataLayers().empty()));
		const float hudH = compactHud ? 34.0f : 42.0f;
		if (hasHudData)
		{
			const float text1W = ctx.MeasureTextWidth(hudLine1, hudFont);
			const float text2W = ctx.MeasureTextWidth(hudLine2, hudFont);
			const float minHudW = std::min(150.0f, rightCornerMaxW);
			const float hudW = std::clamp(std::max(text1W, text2W) + hudPadX * 2.0f, minHudW, rightCornerMaxW);

			const float hudX = std::max(sceneRect.X + hudMargin, sceneRect.X + sceneRect.W - hudW - hudMargin - axisAvoid);
			const Wui::WuiRect hudRect { hudX, sceneRect.Y + sceneRect.H - hudH - hudMargin, hudW, hudH };

			Wui::PanelBackground(ctx, hudRect, theme.CardBg, 6.0f);
			Wui::HighlightOutline(ctx, hudRect, theme.BorderStrong, 6.0f, 1.0f);

			const std::string shownLine2 = Wui::EllipsizeMiddleToWidth(ctx, hudLine2, hudW - hudPadX * 2.0f, hudFont);
			if (hudLine1[0] != '\0')
			{
				const std::string shownLine1 = Wui::EllipsizeMiddleToWidth(ctx, hudLine1, hudW - hudPadX * 2.0f, hudFont);
				Wui::Label(ctx, { hudRect.X + hudPadX, hudRect.Y + (compactHud ? 3.0f : 4.0f) }, shownLine1,
					theme.Info, hudFont);
				Wui::Label(ctx, { hudRect.X + hudPadX, hudRect.Y + (compactHud ? 17.0f : 22.0f) }, shownLine2,
					theme.Text, hudFont);
			}
			else
			{
				Wui::Label(ctx, { hudRect.X + hudPadX, hudRect.Y + (hudH - hudFont) * 0.5f }, shownLine2,
					theme.Text, hudFont);
			}

			ctx.RegisterOverlayRect(hudRect);
		}

		// LOD and Octree telemetry HUD
		if (showLodHudCard)
		{
			const float lodHudH = compactHud ? 34.0f : 44.0f;
			float lodHudX = lodAtBottomLeft
				? (sceneRect.X + hudMargin)
				: std::max(sceneRect.X + hudMargin, sceneRect.X + sceneRect.W - lodHudW - hudMargin - axisAvoid);
			float lodHudY = sceneRect.Y + sceneRect.H - lodHudH - hudMargin;
			if (!lodAtBottomLeft && hasHudData)
			{
				lodHudY -= (hudH + hudGap);
			}

			const Wui::WuiRect lodHudRect {
				lodHudX,
				lodHudY,
				lodHudW,
				lodHudH
			};

			Wui::PanelBackground(ctx, lodHudRect, theme.CardBg, 6.0f);
			Wui::HighlightOutline(ctx, lodHudRect, theme.Accent, 6.0f, 1.0f);

			const std::string shownLod1 = Wui::EllipsizeMiddleToWidth(ctx, lodLine1, lodHudW - hudPadX * 2.0f, hudFont);
			const std::string shownLod2 = Wui::EllipsizeMiddleToWidth(ctx, lodLine2, lodHudW - hudPadX * 2.0f, hudFont);
			Wui::Label(ctx, { lodHudRect.X + hudPadX, lodHudRect.Y + (compactHud ? 3.0f : 4.0f) }, shownLod1,
				theme.Accent, hudFont);
			Wui::Label(ctx, { lodHudRect.X + hudPadX, lodHudRect.Y + (compactHud ? 17.0f : 22.0f) }, shownLod2,
				theme.Text, hudFont);

			ctx.RegisterOverlayRect(lodHudRect);
		}

		if (previewVisible)
		{
			const uint64_t previewTexture = m_Host.GetCameraPreviewTextureId();
			Wui::PanelBackground(ctx, previewRect, theme.WindowBg, 3.0f);
			Wui::LiteralLabel(ctx, { previewRect.X + 6, previewRect.Y, previewRect.W - 12, 18 },
				Wui::TrFormat("viewport.camera_preview", "Camera: {name}", { { "name", previewLabel } }), theme.Text, 12.0f);
			Image(ctx, { previewRect.X + 1.0f, previewRect.Y + 18.0f, previewRect.W - 2.0f, previewRect.H - 19.0f },
				previewTexture, { 0, 1, 1, -1 }, theme);
			Wui::HighlightOutline(ctx, previewRect, theme.Border, 3.0f, 1.0f);
		}

// ----------------------------------------------------------------------------
		if (bannerVisible)
		{
			Wui::PanelBackground(ctx, bannerRect, theme.Warning, 3.0f);
			const auto changed = Wui::Tr("viewport.external.changed", "The scene has changed on disk");
			const bool zh = Wui::GetLanguage().rfind("zh", 0) == 0;
			const std::string reopen = zh ? "比较版本" : "Compare versions";
			const float reopenW = std::min(bannerRect.W * 0.42f, ctx.MeasureTextWidth(reopen, 15) + 20);
			RegisterReadonlyNode(Wui::HashId("scene.external.changed"), "status", changed,
				Wui::Tr("viewport.external.detail", "The scene file was modified externally and has not been reloaded."), bannerRect);
			Wui::LiteralLabel(ctx, { bannerRect.X + 8, bannerRect.Y, bannerRect.W - reopenW - 24, bannerRect.H },
				changed, theme.TextBright, 12);
			const Wui::WuiRect compareRect { bannerRect.X + bannerRect.W - reopenW - 8, bannerRect.Y + 3, reopenW, 20 };
			if (Button(ctx, Wui::HashId("scene.external.reopen"), compareRect, reopen, theme))
				m_Host.ReopenExternalScene();
			Wui::Tooltip(ctx, compareRect, zh ? "比较本地编辑和磁盘版本，再选择如何保留改动。"
				: "Compare local edits with the disk version before choosing which changes to keep.");
			Wui::HighlightOutline(ctx, bannerRect, theme.Border, 3.0f, 1.0f);
		}
		(void)theme;
	}

	void ViewportPanel::ApplyDisplayOptions(SceneRenderer& renderer, SceneRendererOptions& options, bool gameView) const
	{
		options.ShowAllLights = m_AllLights.value_or(options.ShowAllLights);
		options.ShowAllColliders = m_AllColliders.value_or(options.ShowAllColliders);
		options.ShowColliderOutlines = m_ColliderOutlines.value_or(options.ShowColliderOutlines);
		options.FillNavPolygons = m_NavFill.value_or(options.FillNavPolygons);
		options.ShowNavObstacles = m_NavObstacles.value_or(options.ShowNavObstacles);
		options.ShowNavAreaCosts = m_NavAreaCosts.value_or(options.ShowNavAreaCosts);
		options.ShowNavOffMeshLinks = m_NavLinks.value_or(options.ShowNavOffMeshLinks);
		options.ShowNavPaths = m_NavPaths.value_or(options.ShowNavPaths);
		renderer.SetEditorDisplay(gameView ? -1 : m_LightingDebug,
			!gameView && m_LodColors.value_or(MeshLODManager::Get().IsLODColorationEnabled()),
			!gameView && m_Cascades.value_or(Renderer3D::IsCascadeDebugVisualization()));
	}

	void ViewportPanel::SetNavMeshVisible(bool visible)
	{
		m_ShowNavMesh = visible;
	}

	bool ViewportPanel::IsNavMeshVisible()
	{
		return m_ShowNavMesh;
	}

	void ViewportPanel::SetOctreeBoundsVisible(bool visible)
	{
		m_ShowOctreeBounds = visible;
	}

	bool ViewportPanel::IsOctreeBoundsVisible()
	{
		return m_ShowOctreeBounds;
	}

	void ViewportPanel::SetLODHudVisible(bool visible)
	{
		m_ShowLODHud = visible;
	}

	bool ViewportPanel::IsLODHudVisible()
	{
		return m_ShowLODHud;
	}

	void ViewportPanel::SetMeshletClustersVisible(bool visible)
	{
		m_ShowMeshletClusters = visible;
	}

	bool ViewportPanel::IsMeshletClustersVisible()
	{
		const char* env = std::getenv("WLD_MESHLET_CLUSTERS_DEBUG");
		return m_ShowMeshletClusters || (env != nullptr && std::strcmp(env, "0") != 0);
	}

	void ViewportPanel::SetWorldPartitionVisible(bool visible)
	{
		m_ShowWorldPartition = visible;
	}

	bool ViewportPanel::IsWorldPartitionVisible()
	{
		return m_ShowWorldPartition;
	}

	void ViewportPanel::SetAllAudioGizmosVisible(bool visible)
	{
		m_ShowAllAudioGizmos = visible;
	}

	bool ViewportPanel::IsAllAudioGizmosVisible()
	{
		return m_ShowAllAudioGizmos;
	}

	bool ViewportPanel::OnShortcut(uint32_t keyCode, bool ctrl, bool shift, bool alt)
	{
		if (Wui::WuiTextFocus::Get().BlocksKey(keyCode) || m_Host.IsPlaying()) return false;
		if (!ctrl && !shift && !alt)
		{
			if (keyCode == KeyCodes::KP7) { m_Host.SetViewportViewpoint(ViewportViewpoint::Top); return true; }
			if (keyCode == KeyCodes::KP1) { m_Host.SetViewportViewpoint(ViewportViewpoint::Front); return true; }
			if (keyCode == KeyCodes::KP3) { m_Host.SetViewportViewpoint(ViewportViewpoint::Right); return true; }
			if (keyCode == KeyCodes::KP5)
			{
				m_Host.SetViewportProjection(m_Host.GetViewportProjection() == ViewportProjection::Orthographic
					? ViewportProjection::Perspective : ViewportProjection::Orthographic);
				return true;
			}
		}
		if (!ctrl && !shift && !alt && keyCode == KeyCodes::K)
		{
			Entity selected = m_Host.GetSelectedEntity();
			if (selected.IsValid() && selected.HasComponent<TransformComponent>())
			{
				if (m_PoseRigMode && !m_Host.IsReadOnlyMode() && selected.GetScene() != nullptr
					&& (selected.HasComponent<SkinnedMeshRendererComponent>()
						|| selected.HasComponent<FabrikIkComponent>()
						|| selected.HasComponent<AimIkComponent>()))
				{
					const entt::entity entH = static_cast<entt::entity>(selected);
					const uint32_t entRaw = static_cast<uint32_t>(entH);
					std::vector<SequencerPanel::PosedBoneCapture> posedBones;
					const entt::registry& readReg = static_cast<const Scene*>(selected.GetScene())->GetRegistry();
					if (readReg.any_of<SkinnedMeshRendererComponent>(entH))
					{
						const PoseRigModelInfo info = ResolvePoseRigModel(readReg, entH);
						const auto offIt = m_PoseBoneOffsets.find(entRaw);
						if (info.Model && offIt != m_PoseBoneOffsets.end() && !offIt->second.empty())
						{
							const auto baseIt = m_PoseBaseCache.find(entRaw);
							const PoseBaseTRS* basePtr = (baseIt != m_PoseBaseCache.end()) ? &baseIt->second : nullptr;
							const std::vector<glm::mat4>* liveMats = AnimationSystem::GetBoneModelMatrices(entH);
							const bool hasIk = readReg.any_of<FabrikIkComponent, AimIkComponent>(entH);
							posedBones = CollectPosedBoneCaptures(
								*info.Model, offIt->second,
								basePtr ? &basePtr->Translations : nullptr,
								basePtr ? &basePtr->Rotations : nullptr,
								basePtr ? &basePtr->Scales : nullptr,
								liveMats, hasIk);
						}
					}
					return SequencerPanel::RecordEntityPoseKeyframe(*selected.GetScene(),
						entH, -1.0f, &m_Host, &posedBones);
				}
				if (auto* seq = m_Host.GetSequencerPanel())
				{
					if (seq->HasLoadedSequence())
					{
						seq->RecordTransformKeyForEntity(selected, &m_Host);
						return true;
					}
				}
			}
		}

		if (!ctrl && !shift && !alt && keyCode == KeyCodes::P)
		{
			SetNavMeshVisible(!m_ShowNavMesh);
			return true;
		}
		if (shift && !ctrl && !alt)
		{
			if (keyCode == KeyCodes::D1)
			{
				m_Host.SetEditorToolMode(EditorToolMode::Select);
				return true;
			}
			if (keyCode == KeyCodes::D2)
			{
				m_Host.SetEditorToolMode(EditorToolMode::Landscape);
				m_Host.ActivatePanel("terrain_editor");
				return true;
			}
			if (keyCode == KeyCodes::D3)
			{
				m_Host.SetEditorToolMode(EditorToolMode::Foliage);
				m_Host.ActivatePanel("foliage_editor");
				return true;
			}
		}

		if (m_Host.GetEditorToolMode() == EditorToolMode::Landscape)
		{
			TerrainPanel* tp = m_Host.GetTerrainPanel();
			if (tp)
			{
				if (keyCode == KeyCodes::LeftBracket)
				{
					if (shift)
						tp->SetBrushStrength(tp->GetBrushStrength() - 0.05f);
					else
						tp->SetBrushRadius(tp->GetBrushRadius() - 1.0f);
					return true;
				}
				if (keyCode == KeyCodes::RightBracket)
				{
					if (shift)
						tp->SetBrushStrength(tp->GetBrushStrength() + 0.05f);
					else
						tp->SetBrushRadius(tp->GetBrushRadius() + 1.0f);
					return true;
				}
			}
		}

		if (m_Host.GetEditorToolMode() == EditorToolMode::Foliage)
		{
			FoliagePanel* fp = m_Host.GetFoliagePanel();
			if (fp)
			{
				if (keyCode == KeyCodes::LeftBracket)
				{
					if (shift)
						fp->SetBrushDensity(std::clamp(fp->GetBrushDensity() - 0.2f, 0.1f, 10.0f));
					else
						fp->SetBrushRadius(fp->GetBrushRadius() - 1.0f);
					return true;
				}
				if (keyCode == KeyCodes::RightBracket)
				{
					if (shift)
						fp->SetBrushDensity(std::clamp(fp->GetBrushDensity() + 0.2f, 0.1f, 10.0f));
					else
						fp->SetBrushRadius(fp->GetBrushRadius() + 1.0f);
					return true;
				}
			}
		}

		return false;
	}
}



