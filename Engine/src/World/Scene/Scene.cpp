#include "World/Foliage/FoliageRenderer.h"
#include "World/Foliage/FoliageInteraction.h"
#include "World/Physics/Physics2DUtils.h"
#include "wldpch.h"
#include "World/Core/StringPool.h"
#include "World/Scene/Scene.h"
#include "World/NavMesh/NavMesh.h"
#include "World/NavMesh/NavigationSettings.h"
#include <filesystem>
#include "World/Scene/Components.h"
#include "World/Scene/MaterialSlotOverrides.h"
#include "World/Scene/Systems/TransformSystem.h"
#include "World/Scene/Systems/CameraSystem.h"
#include "World/Scene/Systems/MovementSystem.h"
#include "World/Scene/Systems/SpriteAnimationSystem.h"
#include "World/Renderer/Tilemap.h"
#include "World/Scene/Hierarchy.h"
#include "World/Renderer/TransformInterpolation.h"
#include "World/Script/Runtime/ScriptEngine.h"
#include "World/Script/Bindings/BindGameplay.h"
#include "World/Renderer/AnimationSystem.h"
#include "World/Animation/AnimGraphSystem.h"
#include "World/Animation/Sequencer.h"
#include "World/Animation/MotionMatching.h"
#include "World/Animation/PoseSpaceDeformer.h"
#include "World/Animation/CharacterCloth.h"
#include "World/Physics/ClothSystem.h"
#include "World/Physics/Deformation/LocalVolume.h"
#include "World/Scene/Systems/AnimationPlayerSystem.h"
#include "World/Renderer/FrameExtract.h"
#include "World/Core/Thread/JobSystem.h"
#include "World/Gameplay/Runtime/SystemRegistry.h"
#include "World/Gameplay/Framework/TimerSystem.h"
#include "World/Gameplay/Framework/BehaviorTreeSystem.h"
#include "World/Gameplay/Framework/Blackboard.h"
#include "World/Level/AI/EQSCoverSystem.h"
#include "World/Level/AI/EQS/EnvQueryManager.h"
#include "World/Gameplay/Framework/SmartObjectSystem.h"
#include "World/Physics/Physics3D.h"
#include "World/Audio/AudioSystem.h"
#include "World/Renderer/VirtualCameraSystem.h"
#include "World/Renderer/PostProcess/PostProcessPasses.h"
#include "World/Renderer/ParticleSystem.h"
#include "World/Renderer/ParticleAsset.h"
#include "World/Script/Bindings/BindParticle.h"
#include "World/Environment/WaterSimulation.h"
#include "World/Environment/WeatherSimulation.h"
#include "World/Scene/Systems/WeatherSystem.h"
#include <box2d/box2d.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <mutex>
#include <stdexcept>

namespace World
{
	namespace
	{
		// Process-wide registry of live scenes. Each Scene registers itself on construction and
		// unregisters on destruction; plugin unload uses this to enumerate live scenes (optionally
		// filtered by WorldContext). The table is locked, while registry reads and writes remain
		// confined to the scene owner thread.
		struct LiveSceneEntry
		{
			Scene* Owner = nullptr;
			const WorldContext* Context = nullptr;
			const entt::registry* Registry = nullptr;
		};

		struct SceneSlotEntry
		{
			const Scene* Owner = nullptr;
			uint16_t Generation = 1;
		};

		constexpr std::size_t kMaxSceneSlots = 256;
		std::mutex g_SceneSlotMutex;
		SceneSlotEntry g_SceneSlots[kMaxSceneSlots]{};

		std::pair<uint16_t, uint16_t> AllocateSceneSlot(const Scene* scene)
		{
			std::lock_guard<std::mutex> lock(g_SceneSlotMutex);
			for (std::size_t i = 1; i < kMaxSceneSlots; ++i)
			{
				if (g_SceneSlots[i].Owner == nullptr)
				{
					g_SceneSlots[i].Owner = scene;
					if (g_SceneSlots[i].Generation == 0)
						g_SceneSlots[i].Generation = 1;
					return { static_cast<uint16_t>(i), g_SceneSlots[i].Generation };
				}
			}
			return { 0, 0 };
		}

		void ReleaseSceneSlot(uint16_t slot, const Scene* scene)
		{
			if (slot == 0 || slot >= kMaxSceneSlots)
				return;
			std::lock_guard<std::mutex> lock(g_SceneSlotMutex);
			if (g_SceneSlots[slot].Owner == scene)
			{
				g_SceneSlots[slot].Owner = nullptr;
				g_SceneSlots[slot].Generation++;
				if (g_SceneSlots[slot].Generation == 0)
					g_SceneSlots[slot].Generation = 1;
			}
		}

		bool CheckSceneSlotAlive(const Scene* scene, uint16_t slot, uint16_t generation) noexcept
		{
			if (!scene || slot == 0 || slot >= kMaxSceneSlots)
				return false;
			return g_SceneSlots[slot].Owner == scene && g_SceneSlots[slot].Generation == generation;
		}

		std::mutex g_LiveScenesMutex;
		std::vector<LiveSceneEntry> g_LiveScenes;

		void RegisterLiveScene(Scene* owner, const WorldContext* context, const entt::registry* registry)
		{
			std::lock_guard<std::mutex> lock(g_LiveScenesMutex);
			g_LiveScenes.push_back({ owner, context, registry });
		}

		void UnregisterLiveScene(const entt::registry* registry)
		{
			std::lock_guard<std::mutex> lock(g_LiveScenesMutex);
			g_LiveScenes.erase(std::remove_if(g_LiveScenes.begin(), g_LiveScenes.end(),
				[registry](const LiveSceneEntry& entry) { return entry.Registry == registry; }),
				g_LiveScenes.end());
		}

		template<typename T>
		std::vector<entt::entity> Snapshot(entt::registry& registry)
		{
			auto view = registry.view<T>();
			return { view.begin(), view.end() };
		}

		thread_local bool s_InsideFramePipeline = false;

		// Resolve a script-exposed property to its schema field by case-sensitive name.
		// Nested and non-leaf fields are not resolvable here.
		const Schema::FieldSchema* FindSchemaField(const Schema::TypeSchema& type, const std::string& name)
		{
			for (const Schema::FieldSchema& field : type.Fields)
			{
				if (field.Name == name)
					return &field;
			}
			return nullptr;
		}

		void Report(const std::string& error)
		{
			if (Log::GetCoreLogger()) WLD_CORE_ERROR("{0}", error);
		}

		entt::entity ResolveConnectedEntity2D(const entt::registry& registry, uint64_t connectedValue)
		{
			if (connectedValue == 0) return entt::null;
			entt::entity asEntity = static_cast<entt::entity>(connectedValue);
			if (registry.valid(asEntity)) return asEntity;
			for (auto e : registry.view<UUIDComponent>())
			{
				if (registry.get<UUIDComponent>(e).ID == UUID(connectedValue))
					return e;
			}
			return entt::null;
		}

		// WP3:2D runtime handle lookup. Handles never live in components, so every reader goes
		// through these two helpers; a missing entry means "no live Box2D object".
		b2BodyId FindBody2D(const std::unordered_map<entt::entity, b2BodyId>& bodies, entt::entity entity)
		{
			const auto it = bodies.find(entity);
			return it == bodies.end() ? b2_nullBodyId : it->second;
		}

		b2JointId FindJoint2D(const std::unordered_map<entt::entity, b2JointId>& joints, entt::entity entity)
		{
			const auto it = joints.find(entity);
			return it == joints.end() ? b2_nullJointId : it->second;
		}

		static bool IsSubsumedByCompositeCollider(const entt::registry& registry, entt::entity entity)
		{
			entt::entity current = entity;
			uint32_t guard = 0;
			while (guard++ < 512)
			{
				const auto* hier = registry.try_get<HierarchyComponent>(current);
				if (!hier || hier->Parent == entt::null || !registry.valid(hier->Parent))
					break;
				current = hier->Parent;
				if (registry.any_of<CompositeCollider2DComponent>(current))
					return true;
			}
			return false;
		}

		// Single implementation for creating a 2D rigid body, shared by world start and runtime
		// AddComponent. Position and rotation come from TransformComponent; shape dimensions are
		// scaled by TransformComponent::Scale.
		bool BuildRuntimeBody(b2WorldId worldId, entt::registry& registry,
			std::unordered_map<entt::entity, b2BodyId>& bodies,
			std::unordered_map<entt::entity, uint64_t>& filters, entt::entity entity)
		{
			if (!b2World_IsValid(worldId)) return false;
			if (IsSubsumedByCompositeCollider(registry, entity))
				return false;
			auto* rb = registry.try_get<RigidBody2DComponent>(entity);
			const bool hasCollider = registry.any_of<BoxCollider2DComponent, CircleCollider2DComponent,
				CapsuleCollider2DComponent, PolygonCollider2DComponent, ChainCollider2DComponent,
				CompositeCollider2DComponent>(entity);
			const auto* tilemapForBody = registry.try_get<TilemapComponent>(entity);
			const bool hasTilemapColl = (tilemapForBody && tilemapForBody->GenerateCollision);
			if ((!rb && !hasCollider && !hasTilemapColl) || b2Body_IsValid(FindBody2D(bodies, entity)))
				return false;
			const RigidBody2DComponent defaultStaticRb{};
			if (!rb)
				rb = const_cast<RigidBody2DComponent*>(&defaultStaticRb);
			auto toBox2DType = [](RigidBody2DComponent::BodyType type)
			{
				switch (type)
				{
					case RigidBody2DComponent::BodyType::Static: return b2_staticBody;
					case RigidBody2DComponent::BodyType::Dynamic: return b2_dynamicBody;
					case RigidBody2DComponent::BodyType::Kinematic: return b2_kinematicBody;
				}
				return b2_staticBody;
			};
			auto* transform = registry.try_get<TransformComponent>(entity);
			if (!transform)
			{
				Report("[Physics] Missing Transform for rigid body entity=" + std::to_string(static_cast<uint32_t>(entity)));
				return false;
			}
			b2BodyDef bodyDef = b2DefaultBodyDef();
			bodyDef.type = toBox2DType(rb->Type);
			bodyDef.position = { transform->Location.x, transform->Location.y };
			bodyDef.rotation = b2MakeRot(transform->GetEulerAngles().z);
			bodyDef.motionLocks.angularZ = rb->FixedRotation;
			bodyDef.isBullet = rb->Ccd;
			const b2BodyId body = b2CreateBody(worldId, &bodyDef);
			bodies[entity] = body;
			const auto PrepareShape = [&](b2ShapeDef& shapeDef, bool isSensor)
			{
				shapeDef.filter.categoryBits = rb->Layer;
				shapeDef.filter.maskBits = rb->Mask;
				shapeDef.isSensor = isSensor;
				shapeDef.enableContactEvents = true;
				shapeDef.enableSensorEvents = true;
				shapeDef.enablePreSolveEvents = (rb->Type == RigidBody2DComponent::BodyType::Dynamic);
				shapeDef.userData = Physics::PackEntityUserData(entity);
				if (const auto* surf = registry.try_get<SurfaceEffector2DComponent>(entity))
				{
					if (surf->Enabled)
						shapeDef.material.tangentSpeed = surf->Speed;
				}
				if (const auto* physMat = registry.try_get<PhysicsMaterialComponent>(entity))
				{
					shapeDef.material.friction = std::max(0.0f, physMat->Friction);
					shapeDef.material.restitution = std::max(0.0f, physMat->Restitution);
				}
			};
			if (const auto* composite = registry.try_get<CompositeCollider2DComponent>(entity))
			{
				std::vector<entt::entity> targetEntities;
				targetEntities.push_back(entity);

				std::function<void(entt::entity)> collectChildren = [&](entt::entity parent)
				{
					const auto& children = Hierarchy::ChildrenOf(registry, parent);
					for (entt::entity child : children)
					{
						if (registry.valid(child) && std::find(targetEntities.begin(), targetEntities.end(), child) == targetEntities.end())
						{
							targetEntities.push_back(child);
							collectChildren(child);
						}
					}
					for (auto [childEnt, hier] : registry.view<HierarchyComponent>().each())
					{
						if (hier.Parent == parent && registry.valid(childEnt) &&
							std::find(targetEntities.begin(), targetEntities.end(), childEnt) == targetEntities.end())
						{
							targetEntities.push_back(childEnt);
							collectChildren(childEnt);
						}
					}
				};
				collectChildren(entity);

				for (const entt::entity currEnt : targetEntities)
				{
					glm::mat4 m(1.0f);
					if (currEnt != entity)
					{
						entt::entity cur = currEnt;
						uint32_t guard = 0;
						while (cur != entity && cur != entt::null && registry.valid(cur) && guard++ < 64)
						{
							if (const auto* tr = registry.try_get<TransformComponent>(cur))
								m = tr->GetLocalMatrix() * m;
							const auto* hier = registry.try_get<HierarchyComponent>(cur);
							cur = hier ? hier->Parent : entt::null;
						}
					}
					const glm::mat4 relTransform = glm::scale(glm::mat4(1.0f), glm::vec3(transform->Scale.x, transform->Scale.y, 1.0f)) * m;

					if (const auto* box = registry.try_get<BoxCollider2DComponent>(currEnt))
					{
						const glm::vec2 offset = box->Offset;
						const glm::vec2 halfSize = box->Size;
						const glm::vec4 corners[4] = {
							relTransform * glm::vec4(offset.x - halfSize.x, offset.y - halfSize.y, 0.0f, 1.0f),
							relTransform * glm::vec4(offset.x + halfSize.x, offset.y - halfSize.y, 0.0f, 1.0f),
							relTransform * glm::vec4(offset.x + halfSize.x, offset.y + halfSize.y, 0.0f, 1.0f),
							relTransform * glm::vec4(offset.x - halfSize.x, offset.y + halfSize.y, 0.0f, 1.0f)
						};
					b2Vec2 b2Pts[4];
					for (int i = 0; i < 4; ++i)
						b2Pts[i] = { corners[i].x, corners[i].y };
					b2Hull hull = b2ComputeHull(b2Pts, 4);
					if (hull.count >= 3)
					{
						b2Polygon b2Poly = b2MakePolygon(&hull, 0.0f);
						b2ShapeDef shapeDef = b2DefaultShapeDef();
						shapeDef.density = composite->Density;
						shapeDef.material.friction = composite->Friction;
						shapeDef.material.restitution = composite->Restitution;
						PrepareShape(shapeDef, composite->IsSensor);
						b2CreatePolygonShape(body, &shapeDef, &b2Poly);
					}
					}
					if (const auto* circle = registry.try_get<CircleCollider2DComponent>(currEnt))
					{
						const glm::vec4 center4 = relTransform * glm::vec4(circle->Offset.x, circle->Offset.y, 0.0f, 1.0f);
						const float scaleX = glm::length(glm::vec2(relTransform[0]));
						const float scaleY = glm::length(glm::vec2(relTransform[1]));
						const float radius = circle->Radius * std::max(scaleX, scaleY);
						b2Circle shape;
						shape.center = { center4.x, center4.y };
						shape.radius = radius;
						b2ShapeDef shapeDef = b2DefaultShapeDef();
						shapeDef.density = composite->Density;
						shapeDef.material.friction = composite->Friction;
						shapeDef.material.restitution = composite->Restitution;
						PrepareShape(shapeDef, composite->IsSensor);
						b2CreateCircleShape(body, &shapeDef, &shape);
					}
					if (const auto* capsule = registry.try_get<CapsuleCollider2DComponent>(currEnt))
					{
						const float halfLen = capsule->Length * 0.5f;
						glm::vec4 c1(0.0f), c2(0.0f);
						if (capsule->Direction == 0) // Vertical
						{
							c1 = relTransform * glm::vec4(capsule->Offset.x, capsule->Offset.y - halfLen, 0.0f, 1.0f);
							c2 = relTransform * glm::vec4(capsule->Offset.x, capsule->Offset.y + halfLen, 0.0f, 1.0f);
						}
						else // Horizontal
						{
							c1 = relTransform * glm::vec4(capsule->Offset.x - halfLen, capsule->Offset.y, 0.0f, 1.0f);
							c2 = relTransform * glm::vec4(capsule->Offset.x + halfLen, capsule->Offset.y, 0.0f, 1.0f);
						}
						const float scaleX = glm::length(glm::vec2(relTransform[0]));
						const float scaleY = glm::length(glm::vec2(relTransform[1]));
						const float radius = capsule->Radius * std::max(scaleX, scaleY);
						b2Capsule shape;
						shape.center1 = { c1.x, c1.y };
						shape.center2 = { c2.x, c2.y };
						shape.radius = radius;
						b2ShapeDef shapeDef = b2DefaultShapeDef();
						shapeDef.density = composite->Density;
						shapeDef.material.friction = composite->Friction;
						shapeDef.material.restitution = composite->Restitution;
						PrepareShape(shapeDef, composite->IsSensor);
						b2CreateCapsuleShape(body, &shapeDef, &shape);
					}
					if (const auto* poly = registry.try_get<PolygonCollider2DComponent>(currEnt))
					{
						const auto triangles = Physics2D::DecomposeOrTriangulatePolygon(poly->GetPoints());
						for (const auto& tri : triangles)
						{
							std::vector<b2Vec2> b2Pts(tri.size());
							for (size_t i = 0; i < tri.size(); ++i)
							{
								const glm::vec4 p = relTransform * glm::vec4(poly->Offset.x + tri[i].x, poly->Offset.y + tri[i].y, 0.0f, 1.0f);
								b2Pts[i] = { p.x, p.y };
							}
							b2Hull hull = b2ComputeHull(b2Pts.data(), static_cast<int>(b2Pts.size()));
							if (hull.count >= 3)
							{
								b2Polygon b2Poly = b2MakePolygon(&hull, 0.0f);
								b2ShapeDef shapeDef = b2DefaultShapeDef();
								shapeDef.density = composite->Density;
								shapeDef.material.friction = composite->Friction;
								shapeDef.material.restitution = composite->Restitution;
								PrepareShape(shapeDef, composite->IsSensor);
								b2CreatePolygonShape(body, &shapeDef, &b2Poly);
							}
						}
					}
				}
			}
			else
			{
				if (const auto* box = registry.try_get<BoxCollider2DComponent>(entity))
				{
					b2ShapeDef shapeDef = b2DefaultShapeDef();
					shapeDef.density = box->Density;
					shapeDef.material.friction = box->Friction;
					shapeDef.material.restitution = box->Restitution;
					PrepareShape(shapeDef, box->IsSensor);
					b2Polygon polygon = b2MakeOffsetBox(transform->Scale.x * box->Size.x, transform->Scale.y * box->Size.y,
						{ box->Offset.x, box->Offset.y }, b2MakeRot(0.0f));
					b2CreatePolygonShape(body, &shapeDef, &polygon);
				}
				if (const auto* circle = registry.try_get<CircleCollider2DComponent>(entity))
				{
					b2Circle shape;
					shape.center = { circle->Offset.x, circle->Offset.y };
					shape.radius = circle->Radius * transform->Scale.x;
					b2ShapeDef shapeDef = b2DefaultShapeDef();
					shapeDef.density = circle->Density;
					shapeDef.material.friction = circle->Friction;
					shapeDef.material.restitution = circle->Restitution;
					PrepareShape(shapeDef, circle->IsSensor);
					b2CreateCircleShape(body, &shapeDef, &shape);
				}
				if (const auto* capsule = registry.try_get<CapsuleCollider2DComponent>(entity))
				{
					b2Capsule shape;
					const float halfLen = capsule->Length * 0.5f;
					if (capsule->Direction == 0) // Vertical
					{
						shape.center1 = { capsule->Offset.x, capsule->Offset.y - halfLen * transform->Scale.y };
						shape.center2 = { capsule->Offset.x, capsule->Offset.y + halfLen * transform->Scale.y };
						shape.radius = capsule->Radius * transform->Scale.x;
					}
					else // Horizontal
					{
						shape.center1 = { capsule->Offset.x - halfLen * transform->Scale.x, capsule->Offset.y };
						shape.center2 = { capsule->Offset.x + halfLen * transform->Scale.x, capsule->Offset.y };
						shape.radius = capsule->Radius * transform->Scale.y;
					}
				b2ShapeDef shapeDef = b2DefaultShapeDef();
				shapeDef.density = capsule->Density;
				shapeDef.material.friction = capsule->Friction;
				shapeDef.material.restitution = capsule->Restitution;
				PrepareShape(shapeDef, capsule->IsSensor);
				b2CreateCapsuleShape(body, &shapeDef, &shape);
				}
				if (const auto* poly = registry.try_get<PolygonCollider2DComponent>(entity))
				{
					const auto triangles = Physics2D::DecomposeOrTriangulatePolygon(poly->GetPoints());
					for (const auto& tri : triangles)
					{
						std::vector<b2Vec2> b2Pts(tri.size());
						for (size_t i = 0; i < tri.size(); ++i)
						{
							b2Pts[i] = { (poly->Offset.x + tri[i].x) * transform->Scale.x,
							             (poly->Offset.y + tri[i].y) * transform->Scale.y };
						}
						b2Hull hull = b2ComputeHull(b2Pts.data(), static_cast<int>(b2Pts.size()));
					if (hull.count >= 3)
					{
						b2Polygon b2Poly = b2MakePolygon(&hull, 0.0f);
						b2ShapeDef shapeDef = b2DefaultShapeDef();
						shapeDef.density = poly->Density;
						shapeDef.material.friction = poly->Friction;
						shapeDef.material.restitution = poly->Restitution;
						PrepareShape(shapeDef, poly->IsSensor);
						b2CreatePolygonShape(body, &shapeDef, &b2Poly);
					}
				}
				}
			}
			if (const auto* chain = registry.try_get<ChainCollider2DComponent>(entity))
			{
				auto pts = chain->GetPoints();
				if (pts.size() >= 2)
				{
					while (pts.size() < 4)
					{
						const glm::vec2 mid = (pts[pts.size() - 2] + pts.back()) * 0.5f;
						pts.insert(pts.end() - 1, mid);
					}
					std::vector<b2Vec2> b2Pts(pts.size());
					for (size_t i = 0; i < pts.size(); ++i)
					{
						b2Pts[i] = { (chain->Offset.x + pts[i].x) * transform->Scale.x,
						             (chain->Offset.y + pts[i].y) * transform->Scale.y };
					}
					b2SurfaceMaterial mat = b2DefaultSurfaceMaterial();
					mat.friction = chain->Friction;
					mat.restitution = chain->Restitution;

					b2ChainDef chainDef = b2DefaultChainDef();
					chainDef.points = b2Pts.data();
					chainDef.count = static_cast<int>(b2Pts.size());
					chainDef.isLoop = chain->Loop;
					chainDef.materials = &mat;
					chainDef.materialCount = 1;
					chainDef.userData = Physics::PackEntityUserData(entity);
					chainDef.filter.categoryBits = rb->Layer;
					chainDef.filter.maskBits = rb->Mask;
					b2CreateChain(body, &chainDef);
				}
			}
			if (const auto* tilemapComp = registry.try_get<TilemapComponent>(entity))
			{
				if (tilemapComp->GenerateCollision && tilemapComp->Tilemap.HasPath())
				{
					const std::string& tmPath = StringPool::Get().PathOf(tilemapComp->Tilemap.Path);
					if (auto tm = Tilemap::GetOrLoad(tmPath))
					{
						const float cellW = (tilemapComp->CellSize.x > 0.0f ? tilemapComp->CellSize.x : tm->GetCellSize().x) * transform->Scale.x;
						const float cellH = (tilemapComp->CellSize.y > 0.0f ? tilemapComp->CellSize.y : tm->GetCellSize().y) * transform->Scale.y;
						const float mapW = static_cast<float>(tm->GetWidth()) * cellW;
						const float mapH = static_cast<float>(tm->GetHeight()) * cellH;
						if (tilemapComp->ColliderType == 1) // CompositeChain
						{
							const auto contours = tm->ComputeCompositeChainContours();
							for (auto contour : contours)
							{
								if (contour.size() < 3)
									continue;
								while (contour.size() < 4)
								{
									const glm::vec2 mid = (contour[contour.size() - 2] + contour.back()) * 0.5f;
									contour.insert(contour.end() - 1, mid);
								}
								std::vector<b2Vec2> b2Pts(contour.size());
								for (size_t i = 0; i < contour.size(); ++i)
								{
									const float px = -mapW * 0.5f + (contour[i].x / tm->GetCellSize().x) * cellW;
									const float py = +mapH * 0.5f - (contour[i].y / tm->GetCellSize().y) * cellH;
									b2Pts[i] = { px, py };
								}
								b2SurfaceMaterial mat = b2DefaultSurfaceMaterial();
								mat.friction = 0.6f;
								mat.restitution = 0.0f;

								b2ChainDef chainDef = b2DefaultChainDef();
								chainDef.points = b2Pts.data();
								chainDef.count = static_cast<int>(b2Pts.size());
								chainDef.isLoop = true;
								chainDef.materials = &mat;
								chainDef.materialCount = 1;
								chainDef.userData = Physics::PackEntityUserData(entity);
								chainDef.filter.categoryBits = rb->Layer;
								chainDef.filter.maskBits = rb->Mask;
								b2CreateChain(body, &chainDef);
							}
						}
						else if (tilemapComp->ColliderType == 0) // MergedBoxes
						{
							const auto rects = tm->ComputeMergedColliderRects();
							for (const auto& r : rects)
							{
								const float cx = -mapW * 0.5f + (r.X + r.Width * 0.5f) * cellW;
								const float cy = +mapH * 0.5f - (r.Y + r.Height * 0.5f) * cellH;
								const float hx = (r.Width * cellW) * 0.5f;
								const float hy = (r.Height * cellH) * 0.5f;
								if (hx > 1e-5f && hy > 1e-5f)
								{
									b2Polygon box = b2MakeOffsetBox(hx, hy, { cx, cy }, b2Rot_identity);
									b2ShapeDef shapeDef = b2DefaultShapeDef();
									PrepareShape(shapeDef, false);
									b2CreatePolygonShape(body, &shapeDef, &box);
								}
							}
						}
					}
				}
			}
			filters[entity] = (static_cast<uint64_t>(rb->Layer) << 32) | static_cast<uint64_t>(rb->Mask);
			return true;
		}

		// Box2D v3 joints: Fixed (weld), Distance, and Hinge (revolute). Local anchors are expressed
		// through b2JointDef::localFrameA/B; Box2D converts them using each body's current pose,
		// matching the 3D local-to-world convention. Both entities must already own a live body;
		// otherwise return b2_nullJointId.
		b2JointId BuildRuntimeJoint(b2WorldId worldId, entt::registry& registry,
			const std::unordered_map<entt::entity, b2BodyId>& bodies, entt::entity owner)
		{
			if (!b2World_IsValid(worldId)) return b2_nullJointId;
			auto* joint = registry.try_get<JointComponent>(owner);
			if (!joint) return b2_nullJointId;

			const entt::entity other = joint->Connected;
			if (!registry.valid(other) || other == owner) return b2_nullJointId;
			const b2BodyId ownerBodyId = FindBody2D(bodies, owner);
			const b2BodyId otherBodyId = FindBody2D(bodies, other);
			if (!b2Body_IsValid(ownerBodyId) || !b2Body_IsValid(otherBodyId)) return b2_nullJointId;

			b2Transform localA = b2Transform { { joint->AnchorSelf.x, joint->AnchorSelf.y }, b2Rot_identity };
			b2Transform localB = b2Transform { { joint->AnchorOther.x, joint->AnchorOther.y }, b2Rot_identity };
			b2JointId created = b2_nullJointId;
			switch (joint->Type)
			{
				case JointComponent::JointKind::Fixed:
				{
					b2WeldJointDef def = b2DefaultWeldJointDef();
					def.base.bodyIdA = ownerBodyId;
					def.base.bodyIdB = otherBodyId;
					def.base.localFrameA = localA;
					def.base.localFrameB = localB;
					created = b2CreateWeldJoint(worldId, &def);
					break;
				}
				case JointComponent::JointKind::Distance:
				{
					b2DistanceJointDef def = b2DefaultDistanceJointDef();
					def.base.bodyIdA = ownerBodyId;
					def.base.bodyIdB = otherBodyId;
					def.base.localFrameA = localA;
					def.base.localFrameB = localB;
					if (joint->MinDistance >= 0.0f && joint->MaxDistance >= joint->MinDistance)
					{
						def.enableLimit = true;
						def.minLength = joint->MinDistance;
						def.maxLength = joint->MaxDistance;
					}
					const b2Vec2 worldA = b2Body_GetWorldPoint(ownerBodyId, { joint->AnchorSelf.x, joint->AnchorSelf.y });
					const b2Vec2 worldB = b2Body_GetWorldPoint(otherBodyId, { joint->AnchorOther.x, joint->AnchorOther.y });
					def.length = b2Distance(worldA, worldB);
					created = b2CreateDistanceJoint(worldId, &def);
					break;
				}
				case JointComponent::JointKind::Hinge:
				{
					b2RevoluteJointDef def = b2DefaultRevoluteJointDef();
					def.base.bodyIdA = ownerBodyId;
					def.base.bodyIdB = otherBodyId;
					def.base.localFrameA = localA;
					def.base.localFrameB = localB;
					created = b2CreateRevoluteJoint(worldId, &def);
					break;
				}
			}
			if (!b2Joint_IsValid(created)) return b2_nullJointId;
			b2Joint_SetCollideConnected(created, joint->EnableCollision);
			return created;
		}

		//
		//
		uint64_t PackEntityPair(entt::entity a, entt::entity b)
		{
			const uint32_t x = entt::to_integral(a);
			const uint32_t y = entt::to_integral(b);
			return (static_cast<uint64_t>(std::min(x, y)) << 32) | std::max(x, y);
		}

		entt::entity ResolveShapeEntity(b2ShapeId shape)
		{
			if (!b2Shape_IsValid(shape)) return entt::null;
			return Physics::UnpackEntityUserData(b2Shape_GetUserData(shape));
		}

		uint8_t ResolveShapeColliderIndex(b2ShapeId shape)
		{
			if (!b2Shape_IsValid(shape)) return 0;
			const b2ShapeType type = b2Shape_GetType(shape);
			return type == b2_circleShape ? 1 : 0;
		}

		void AppendContactGeometry(const b2Manifold& manifold, Physics::ContactEvent& event,
			uint8_t colliderIdxA, uint8_t colliderIdxB)
		{
			const glm::vec3 normal(manifold.normal.x, manifold.normal.y, 0.0f);
			if (event.PointCount == 0)
				event.Normal = normal;

			for (int point = 0; point < manifold.pointCount && event.PointCount < Physics::kMaxContactPoints; ++point)
			{
				const b2ManifoldPoint& manifoldPoint = manifold.points[point];
				const glm::vec3 pt(manifoldPoint.clipPoint.x, manifoldPoint.clipPoint.y, 0.0f);
				const float depth = std::max(0.0f, -manifoldPoint.separation);

				Physics::ContactPoint cp;
				cp.Position = pt;
				cp.Normal = normal;
				cp.PenetrationDepth = depth;
				cp.ColliderIndexA = colliderIdxA;
				cp.ColliderIndexB = colliderIdxB;
				event.Points[event.PointCount++] = cp;

				if (depth > event.PenetrationDepth || event.PointCount == 1)
				{
					event.PenetrationDepth = depth;
					event.Point = pt;
					event.Normal = normal;
				}
			}
		}

		void FillContactGeometry(const b2Manifold& manifold, Physics::ContactEvent& event)
		{
			event.PointCount = 0;
			AppendContactGeometry(manifold, event, 0, 0);
		}

		// Translate Box2D contact and sensor facts into the engine's unified Begin/Persist/End
		// event stream. Box2D natively reports begin/end only, so Persist is derived by enumerating
		// current contacts and subtracting this step's Begin entries. Event order is deterministic:
		// Box2D array order followed by registry iteration order. Stale shape handles are skipped
		// rather than dereferenced.
		void HarvestPhysics2DEvents(b2WorldId world, entt::registry& registry,
			const std::unordered_map<entt::entity, b2BodyId>& bodies,
			std::vector<Physics::ContactEvent>& outContacts, std::vector<Physics::TriggerEvent>& outTriggers,
			std::set<uint64_t>& sensorOverlaps)
		{
			if (!b2World_IsValid(world)) return;

			std::unordered_set<uint64_t> beganContacts;
			std::unordered_set<uint64_t> beganTriggers;

			const b2ContactEvents contactEvents = b2World_GetContactEvents(world);
			for (int index = 0; index < contactEvents.beginCount; ++index)
			{
				const b2ContactBeginTouchEvent& source = contactEvents.beginEvents[index];
				if (b2Shape_IsSensor(source.shapeIdA) || b2Shape_IsSensor(source.shapeIdB)) continue;
				const entt::entity entityA = ResolveShapeEntity(source.shapeIdA);
				const entt::entity entityB = ResolveShapeEntity(source.shapeIdB);
				if (entityA == entt::null || entityB == entt::null) continue;

				const uint64_t pairKey = PackEntityPair(entityA, entityB);
				const uint8_t colIdxA = ResolveShapeColliderIndex(source.shapeIdA);
				const uint8_t colIdxB = ResolveShapeColliderIndex(source.shapeIdB);

				auto existing = std::find_if(outContacts.begin(), outContacts.end(),
					[&](const Physics::ContactEvent& e)
					{
						return e.Phase == Physics::ContactPhase::Begin &&
							((e.EntityA == entityA && e.EntityB == entityB) ||
							 (e.EntityA == entityB && e.EntityB == entityA));
					});

				if (existing != outContacts.end())
				{
					if (b2Contact_IsValid(source.contactId))
						AppendContactGeometry(b2Contact_GetData(source.contactId).manifold, *existing, colIdxA, colIdxB);
					continue;
				}

				Physics::ContactEvent event;
				event.EntityA = entityA;
				event.EntityB = entityB;
				event.Phase = Physics::ContactPhase::Begin;
				event.PointCount = 0;
				if (b2Contact_IsValid(source.contactId))
					AppendContactGeometry(b2Contact_GetData(source.contactId).manifold, event, colIdxA, colIdxB);
				beganContacts.insert(pairKey);
				outContacts.push_back(event);
			}
			for (int index = 0; index < contactEvents.endCount; ++index)
			{
				const b2ContactEndTouchEvent& source = contactEvents.endEvents[index];
				const entt::entity entityA = ResolveShapeEntity(source.shapeIdA);
				const entt::entity entityB = ResolveShapeEntity(source.shapeIdB);
				if (entityA == entt::null || entityB == entt::null) continue;

				auto existing = std::find_if(outContacts.begin(), outContacts.end(),
					[&](const Physics::ContactEvent& e)
					{
						return e.Phase == Physics::ContactPhase::End &&
							((e.EntityA == entityA && e.EntityB == entityB) ||
							 (e.EntityA == entityB && e.EntityB == entityA));
					});
				if (existing != outContacts.end())
					continue;

				Physics::ContactEvent event;
				event.EntityA = entityA;
				event.EntityB = entityB;
				event.Phase = Physics::ContactPhase::End;
				event.PointCount = 0;
				outContacts.push_back(event);
			}

			const b2SensorEvents sensorEvents = b2World_GetSensorEvents(world);
			for (int index = 0; index < sensorEvents.beginCount; ++index)
			{
				const b2SensorBeginTouchEvent& source = sensorEvents.beginEvents[index];
				const entt::entity sensor = ResolveShapeEntity(source.sensorShapeId);
				const entt::entity visitor = ResolveShapeEntity(source.visitorShapeId);
				if (sensor == entt::null || visitor == entt::null) continue;
				Physics::TriggerEvent event;
				event.SensorEntity = sensor;
				event.OtherEntity = visitor;
				event.Phase = Physics::ContactPhase::Begin;
				const uint64_t beginKey = PackEntityPair(sensor, visitor);
				beganTriggers.insert(beginKey);
				sensorOverlaps.insert(beginKey);
				outTriggers.push_back(event);
			}
			for (int index = 0; index < sensorEvents.endCount; ++index)
			{
				const b2SensorEndTouchEvent& source = sensorEvents.endEvents[index];
				const entt::entity sensor = ResolveShapeEntity(source.sensorShapeId);
				const entt::entity visitor = ResolveShapeEntity(source.visitorShapeId);
				if (sensor == entt::null || visitor == entt::null) continue;
				Physics::TriggerEvent event;
				event.SensorEntity = sensor;
				event.OtherEntity = visitor;
				event.Phase = Physics::ContactPhase::End;
				sensorOverlaps.erase(PackEntityPair(sensor, visitor));
				outTriggers.push_back(event);
			}

			for (const uint64_t key : sensorOverlaps)
			{
				if (beganTriggers.count(key)) continue;
				const entt::entity sensor = static_cast<entt::entity>(key >> 32);
				const entt::entity visitor = static_cast<entt::entity>(key & 0xFFFFFFFFu);
				Physics::TriggerEvent event;
				event.SensorEntity = sensor;
				event.OtherEntity = visitor;
				event.Phase = Physics::ContactPhase::Persist;
				outTriggers.push_back(event);
			}

			std::unordered_set<uint64_t> persistedContacts;
			for (const entt::entity entity : registry.view<RigidBody2DComponent>())
			{
				const b2BodyId body = FindBody2D(bodies, entity);
				if (!b2Body_IsValid(body)) continue;
				const int capacity = b2Body_GetContactCapacity(body);
				if (capacity <= 0) continue;
				std::vector<b2ContactData> contacts(static_cast<std::size_t>(capacity));
				const int count = b2Body_GetContactData(body, contacts.data(), capacity);
				for (int index = 0; index < count; ++index)
				{
					const b2ContactData& data = contacts[index];
					const entt::entity entityA = ResolveShapeEntity(data.shapeIdA);
					const entt::entity entityB = ResolveShapeEntity(data.shapeIdB);
					if (entityA == entt::null || entityB == entt::null) continue;
					const bool sensorA = b2Shape_IsValid(data.shapeIdA) && b2Shape_IsSensor(data.shapeIdA);
					const bool sensorB = b2Shape_IsValid(data.shapeIdB) && b2Shape_IsSensor(data.shapeIdB);
					if (sensorA || sensorB) continue;
					const uint64_t key = PackEntityPair(entityA, entityB);
					if (beganContacts.count(key) || !persistedContacts.insert(key).second) continue;
					Physics::ContactEvent event;
					event.EntityA = entityA;
					event.EntityB = entityB;
					event.Phase = Physics::ContactPhase::Persist;
					FillContactGeometry(data.manifold, event);
					outContacts.push_back(event);
				}
			}
		}

	}

	Scene::Scene(WorldContext& context) : m_Context(&context), m_OwnerThread(std::this_thread::get_id())
	{
		const auto [slot, gen] = AllocateSceneSlot(this);
		m_SceneSlot = slot;
		m_SceneGeneration = gen;
		MaterialSlotStorage::Install(*this);
		RegisterLiveScene(this, m_Context, &m_Registry);
	}

	Scene::~Scene()
	{
		if (m_RenderExtractSink)
		{
			m_RenderExtractSink->OnExtractSceneDestroyed(*this);
			m_RenderExtractSink = nullptr;
		}
		// Destroying a scene on another thread would also destroy Lua references there.
		if (m_OwnerThread != std::this_thread::get_id())
		{
			Report("Scene destruction must run on its owner thread");
			std::terminate();
		}
		SequencerSystem::SetEditorControlScene(this, false);
		StopScene();
		ReleaseSceneSlot(m_SceneSlot, this);
		UnregisterLiveScene(&m_Registry);
	}

	bool Scene::IsSceneAlive(const Scene* scene, uint16_t slot, uint16_t generation) noexcept
	{
		return CheckSceneSlotAlive(scene, slot, generation);
	}

	Entity Scene::CreateRawEntity()
	{
		AssertStructuralWrite();
		return Entity(this, m_Registry.create());
	}

	void Scene::CreateEntities(std::size_t count, std::vector<Entity>& out)
	{
		AssertStructuralWrite();
		out.reserve(out.size() + count);
		for (std::size_t i = 0; i < count; ++i)
		{
			out.emplace_back(this, m_Registry.create());
		}
	}

	std::size_t Scene::CountLiveComponentInstances(entt::id_type componentId,
		const WorldContext* context)
	{
		std::lock_guard<std::mutex> lock(g_LiveScenesMutex);
		std::size_t count = 0;
		for (const LiveSceneEntry& entry : g_LiveScenes)
		{
			if (context && entry.Context != context)
				continue;
			const auto* storage = entry.Registry->storage(componentId);
			if (storage)
				count += storage->size();
		}
		return count;
	}

	std::vector<Scene*> Scene::LiveScenes(const WorldContext* context)
	{
		std::lock_guard<std::mutex> lock(g_LiveScenesMutex);
		std::vector<Scene*> scenes;
		scenes.reserve(g_LiveScenes.size());
		for (const LiveSceneEntry& entry : g_LiveScenes)
		{
			if (context && entry.Context != context)
				continue;
			if (entry.Owner)
				scenes.push_back(entry.Owner);
		}
		return scenes;
	}

	bool Scene::FindLiveEntity(const UUID& id, const WorldContext* context, const Scene* only,
		Scene** outScene, entt::entity* outEntity)
	{
		std::lock_guard<std::mutex> lock(g_LiveScenesMutex);
		for (const LiveSceneEntry& entry : g_LiveScenes)
		{
			if (!entry.Owner || !entry.Registry)
				continue;
			if (context && entry.Context != context)
				continue;
			if (only && entry.Owner != only)
				continue;
			for (const entt::entity handle : entry.Registry->view<UUIDComponent>())
			{
				const UUIDComponent& identity = entry.Registry->get<UUIDComponent>(handle);
				if (static_cast<uint64_t>(identity.ID) != static_cast<uint64_t>(id))
					continue;
				if (outScene)
					*outScene = entry.Owner;
				if (outEntity)
					*outEntity = handle;
				return true;
			}
		}
		return false;
	}

	void Scene::AssertOwnerThread() const
	{
		if (m_OwnerThread != std::this_thread::get_id())
			throw std::logic_error("Scene access must run on its owner thread");
	}

	void Scene::RegisterFrameSystem(FrameSystem system)
	{
		AssertOwnerThread();
		if (system.Name.empty() || !system.Update)
			throw std::invalid_argument("Scene frame system requires a name and an update function");
		for (const FrameSystem& existing : m_FrameSystemDefinitions)
			if (existing.Name == system.Name)
				throw std::invalid_argument("Scene frame system '" + system.Name + "' is already registered");

		if (!m_FrameSystems)
			m_FrameSystems = std::make_unique<Gameplay::SystemRegistry>();
		Gameplay::SystemDesc desc;
		desc.Name = system.Name;
		desc.Phase = system.Phase;
		desc.ParallelSafe = system.ParallelSafe;
		desc.After = system.After;
		desc.Interval = system.Interval;
		desc.Condition = system.Condition;
		desc.Owner = system.Owner;
		desc.Reads = std::move(system.Reads);
		desc.Writes = std::move(system.Writes);
		desc.AccessDeclared = system.AccessDeclared;
		Gameplay::SystemRegistry::UpdateFn update = std::move(system.Update);
		if (!m_FrameSystems->Register(desc, std::move(update)))
			throw std::invalid_argument("Scene frame system '" + desc.Name + "' rejected: " + m_FrameSystems->GetLastError());
		m_FrameSystemDefinitions.push_back(std::move(system));
	}

	bool Scene::SetFrameSystemEnabled(const std::string& name, bool enabled)
	{
		AssertOwnerThread();
		if (!m_FrameSystems)
			return false;
		return m_FrameSystems->SetEnabled(name, enabled);
	}

	bool Scene::IsFrameSystemEnabled(const std::string& name) const
	{
		if (!m_FrameSystems)
			return false;
		return m_FrameSystems->IsEnabled(name);
	}

	bool Scene::SetFrameSystemOwner(const std::string& name, std::string owner)
	{
		AssertOwnerThread();
		for (FrameSystem& existing : m_FrameSystemDefinitions)
		{
			if (existing.Name == name)
			{
				existing.Owner = owner;
				break;
			}
		}
		if (!m_FrameSystems)
			return false;
		return m_FrameSystems->SetOwner(name, std::move(owner));
	}

	bool Scene::HasFrameSystem(const std::string& name) const
	{
		for (const FrameSystem& existing : m_FrameSystemDefinitions)
			if (existing.Name == name)
				return true;
		return false;
	}

	bool Scene::UnregisterFrameSystem(const std::string& name)
	{
		AssertOwnerThread();
		if (name.empty())
			return false;
		const auto found = std::find_if(m_FrameSystemDefinitions.begin(), m_FrameSystemDefinitions.end(),
			[&name](const FrameSystem& existing) { return existing.Name == name; });
		if (found == m_FrameSystemDefinitions.end())
			return false;
		m_FrameSystemDefinitions.erase(found);
		if (m_FrameSystems)
			m_FrameSystems->Unregister(name);
		return true;
	}

	bool Scene::UnregisterSystemByType(std::type_index type)
	{
		AssertOwnerThread();
		if (type == std::type_index(typeid(void)))
			return false;

		const auto isMatching = [&type](std::type_index itemType) {
			return itemType == type
				|| (itemType != std::type_index(typeid(void))
					&& std::string_view(itemType.name()) == std::string_view(type.name()));
		};

		const auto sFound = std::find_if(m_StartupSystems.begin(), m_StartupSystems.end(),
			[&isMatching](const LifecycleSystem& item) { return isMatching(item.TypeIndex); });
		if (sFound != m_StartupSystems.end())
		{
			m_StartupSystems.erase(sFound);
			return true;
		}

		const auto tFound = std::find_if(m_TeardownSystems.begin(), m_TeardownSystems.end(),
			[&isMatching](const LifecycleSystem& item) { return isMatching(item.TypeIndex); });
		if (tFound != m_TeardownSystems.end())
		{
			m_TeardownSystems.erase(tFound);
			return true;
		}

		const auto found = std::find_if(m_FrameSystemDefinitions.begin(), m_FrameSystemDefinitions.end(),
			[&isMatching](const FrameSystem& existing) { return isMatching(existing.TypeIndex); });
		if (found == m_FrameSystemDefinitions.end())
			return false;
		const std::string name = found->Name;
		m_FrameSystemDefinitions.erase(found);
		if (m_FrameSystems)
			m_FrameSystems->Unregister(name);
		return true;
	}

	bool Scene::HasSystemByType(std::type_index type) const
	{
		if (type == std::type_index(typeid(void)))
			return false;

		const auto isMatching = [&type](std::type_index itemType) {
			return itemType == type
				|| (itemType != std::type_index(typeid(void))
					&& std::string_view(itemType.name()) == std::string_view(type.name()));
		};

		for (const auto& item : m_StartupSystems)
			if (isMatching(item.TypeIndex)) return true;
		for (const auto& item : m_TeardownSystems)
			if (isMatching(item.TypeIndex)) return true;

		for (const FrameSystem& existing : m_FrameSystemDefinitions)
		{
			if (isMatching(existing.TypeIndex))
				return true;
		}
		return false;
	}

	void Scene::RegisterStartupSystem(LifecycleSystem system)
	{
		AssertOwnerThread();
		if (!system.Name.empty())
			UnregisterStartupSystem(system.Name);
		m_StartupSystems.push_back(std::move(system));
	}

	void Scene::RegisterTeardownSystem(LifecycleSystem system)
	{
		AssertOwnerThread();
		if (!system.Name.empty())
			UnregisterTeardownSystem(system.Name);
		m_TeardownSystems.push_back(std::move(system));
	}

	bool Scene::UnregisterStartupSystem(std::string_view name)
	{
		AssertOwnerThread();
		const auto it = std::remove_if(m_StartupSystems.begin(), m_StartupSystems.end(),
			[name](const LifecycleSystem& entry) { return entry.Name == name; });
		if (it == m_StartupSystems.end())
			return false;
		m_StartupSystems.erase(it, m_StartupSystems.end());
		return true;
	}

	bool Scene::UnregisterTeardownSystem(std::string_view name)
	{
		AssertOwnerThread();
		const auto it = std::remove_if(m_TeardownSystems.begin(), m_TeardownSystems.end(),
			[name](const LifecycleSystem& entry) { return entry.Name == name; });
		if (it == m_TeardownSystems.end())
			return false;
		m_TeardownSystems.erase(it, m_TeardownSystems.end());
		return true;
	}

	bool Scene::RunStartupSystem(std::string_view name)
	{
		AssertOwnerThread();
		bool ran = false;
		const bool wasCommitting = m_Committing;
		m_Committing = true;
		for (std::size_t i = 0; i < m_StartupSystems.size(); ++i)
		{
			if (m_StartupSystems[i].Name == name && m_StartupSystems[i].Action)
			{
				m_StartupSystems[i].Action(*this);
				ran = true;
			}
		}
		m_Committing = wasCommitting;
		if (ran)
			FlushStructuralChanges();
		return ran;
	}

	Entity Scene::GetEntityByUUID(uint64_t uuid)
	{
		if (uuid == 0)
			return {};
		for (const entt::entity handle : m_Registry.view<UUIDComponent>())
		{
			if (!m_Registry.valid(handle) || IsPendingDestroy(handle))
				continue;
			if (static_cast<uint64_t>(m_Registry.get<UUIDComponent>(handle).ID) == uuid)
				return Entity(this, handle);
		}
		return {};
	}

	void Scene::RunStartupSystems()
	{
		AssertOwnerThread();
		const bool wasCommitting = m_Committing;
		m_Committing = true;
		for (const auto& sys : m_StartupSystems)
		{
			if (sys.Action)
				sys.Action(*this);
		}
		m_Committing = wasCommitting;
		FlushStructuralChanges();
	}

	void Scene::RunTeardownSystems()
	{
		AssertOwnerThread();
		const bool wasCommitting = m_Committing;
		m_Committing = true;
		for (const auto& sys : m_TeardownSystems)
		{
			if (sys.Action)
				sys.Action(*this);
		}
		m_Committing = wasCommitting;
	}

	void Scene::MarkComponentChanged(entt::id_type componentId)
	{
		m_ComponentVersions[componentId] = m_WorldTick;
	}

	uint64_t Scene::GetComponentChangeTick(entt::id_type componentId) const
	{
		const auto it = m_ComponentVersions.find(componentId);
		return it != m_ComponentVersions.end() ? it->second : 0;
	}

	uint64_t Scene::AddComponentChangeObserver(entt::id_type componentId, ComponentChangeObserverFn fn)
	{
		AssertOwnerThread();
		uint64_t handle = ++m_NextObserverId;
		m_ComponentChangeObservers.push_back({ handle, componentId, std::move(fn) });
		return handle;
	}

	bool Scene::RemoveComponentChangeObserver(uint64_t handle)
	{
		AssertOwnerThread();
		const auto it = std::find_if(m_ComponentChangeObservers.begin(), m_ComponentChangeObservers.end(),
			[handle](const ComponentChangeObserverEntry& entry) { return entry.Handle == handle; });
		if (it == m_ComponentChangeObservers.end())
			return false;
		m_ComponentChangeObservers.erase(it);
		return true;
	}

	void Scene::NotifyComponentChanged(Entity entity, entt::id_type componentId)
	{
		MarkComponentChanged(componentId);
		for (const auto& entry : m_ComponentChangeObservers)
		{
			if (entry.ComponentId == componentId && entry.Callback)
				entry.Callback(entity);
		}
	}

	void Scene::RunFrameSystems(Timestep ts)
	{
		AssertOwnerThread();
		AdvanceWorldTick();
		Gameplay::TimerSystem::BeginVariableFrame(*this, ts);
		if (!m_FrameTimingsBegun)
		{
			m_FrameSystemTimings.clear();
			m_FrameTimingsBegun = true;
		}
		if (!m_PhysicsEventsBegun)
			ClearPhysicsEvents();
		if (!m_FrameSystems)
		{
			m_FrameTimingsBegun = false;
			m_PhysicsEventsBegun = false;
			return;
		}

		s_InsideFramePipeline = true;
		struct PipelineScopeGuard
		{
			~PipelineScopeGuard() { s_InsideFramePipeline = false; }
		} guard;

		for (int phase = static_cast<int>(Gameplay::SystemPhase::Update);
			phase <= static_cast<int>(Gameplay::SystemPhase::PreRender); ++phase)
		{
			m_FrameSystems->RunPhase(static_cast<Gameplay::SystemPhase>(phase), ts);
			for (const Gameplay::SystemTiming& timing : m_FrameSystems->GetLastTimings())
			{
				FrameSystemTiming entry;
				entry.Name = timing.Name;
				entry.ParallelSafe = timing.ParallelSafe;
				entry.Milliseconds = timing.Milliseconds;
				entry.Phase = timing.Phase;
				entry.Owner = timing.Owner;
				entry.Enabled = timing.Enabled;
				m_FrameSystemTimings.push_back(std::move(entry));
			}
		}
		TickGameplayScriptKits(*this, GetTime().DeltaSeconds);
		m_FrameTimingsBegun = false;
		m_PhysicsEventsBegun = false;
	}

	void Scene::SetFixedStepAlpha(float alpha)
	{
		m_FixedStepAlpha = std::clamp(alpha, 0.0f, 1.0f);
	}

	// Capture the authoritative local TRS of every interpolated entity at the end of a fixed step.
	// Only existing state is updated here; state creation happens outside the frame pipeline
	// (OnRuntimeStart or EnsurePhysicsBody).
	void Scene::RecordPhysicsInterpolationState()
	{
		if (!m_PhysicsInterpolationEnabled) return;

		for (const entt::entity entity : m_Registry.view<PhysicsInterpolationState>())
		{
			auto& state = m_Registry.get<PhysicsInterpolationState>(entity);
			if (const auto* transform = m_Registry.try_get<TransformComponent>(entity))
			{
				state.PreviousLocation = transform->Location;
				state.PreviousRotation = transform->Rotation;
				state.PreviousScale = transform->Scale;
			}
			state.Valid = true;
		}
	}

	void Scene::EnqueueContactEvent(const Physics::ContactEvent& event)
	{
		m_ContactEvents.push_back(event);
	}

	void Scene::EnqueueTriggerEvent(const Physics::TriggerEvent& event)
	{
		m_TriggerEvents.push_back(event);
	}

	void Scene::ClearPhysicsEvents()
	{
		m_ContactEvents.clear();
		m_TriggerEvents.clear();
	}

	// Fixed-step stage. Physics and movement advance here with a fixed dt so results are
	// reproducible regardless of frame rate; GameApp's accumulator decides how many steps run.
	void Scene::RunFixedFrameSystems(Timestep fixedDt)
	{
		AssertOwnerThread();
		if (!m_FrameSystems || !m_FrameSystems->IsEnabled(Gameplay::TimerSystem::kSystemName))
			Gameplay::TimerSystem::AdvanceFixedStep(*this, fixedDt);
		if (!m_FrameTimingsBegun)
		{
			m_FrameSystemTimings.clear();
			m_FrameTimingsBegun = true;
		}
		if (!m_PhysicsEventsBegun)
		{
			ClearPhysicsEvents();
			m_PhysicsEventsBegun = true;
		}
		if (!m_FrameSystems)
			return;

		s_InsideFramePipeline = true;
		struct PipelineScopeGuard
		{
			~PipelineScopeGuard() { s_InsideFramePipeline = false; }
		} guard;

		for (int phase = static_cast<int>(Gameplay::SystemPhase::PreFixed);
			phase <= static_cast<int>(Gameplay::SystemPhase::Fixed); ++phase)
		{
			m_FrameSystems->RunPhase(static_cast<Gameplay::SystemPhase>(phase), fixedDt);
			for (const Gameplay::SystemTiming& timing : m_FrameSystems->GetLastTimings())
			{
				FrameSystemTiming entry;
				entry.Name = timing.Name;
				entry.ParallelSafe = timing.ParallelSafe;
				entry.Milliseconds = timing.Milliseconds;
				entry.Phase = timing.Phase;
				entry.Owner = timing.Owner;
				entry.Enabled = timing.Enabled;
				m_FrameSystemTimings.push_back(std::move(entry));
			}
		}
	}

	void Scene::OnFixedUpdate(Timestep fixedDt)
	{
		AssertOwnerThread();
		EnsureDefaultFrameSystems();
		RunFixedFrameSystems(fixedDt);
		LocalVolumeSystem::FixedUpdate(*this, fixedDt.GetSeconds());
		ClothSystem::FixedUpdate(*this, fixedDt.GetSeconds());
	}
	const char* Scene::GetFrameSystemStatsDescription(const Scene& scene)
	{
		static std::string description;
		description.clear();
		for (const FrameSystemTiming& timing : scene.m_FrameSystemTimings)
		{
			if (!description.empty())
				description += ", ";
			description += timing.Name + (timing.ParallelSafe ? "[par]" : "[excl]") + "=" +
				std::to_string(timing.Milliseconds) + "ms";
		}
		return description.c_str();
	}

	void Scene::AssertStructuralWrite() const
	{
		AssertOwnerThread();
		if (m_CallbackDepth && m_ScriptWriteDepth == 0)
			throw std::logic_error("Synchronous structural writes are forbidden in lifecycle callbacks; use DeferStructuralChange");
		if (m_State == SceneState::Stopping || (IsActive() && !m_Committing && m_ScriptWriteDepth == 0))
			throw std::logic_error("An active scene accepts structural writes only while committing a command");
	}

	Scene::ScriptWriteScope::ScriptWriteScope(Scene& scene) : m_Scene(&scene)
	{
		scene.AssertOwnerThread();
		if (scene.m_State == SceneState::Stopping || scene.m_StopRequested)
			throw std::logic_error("Script structural writes are forbidden while the scene is stopping");
		if (scene.m_CallbackDepth == 0 && !scene.m_Committing)
			throw std::logic_error("Script structural writes are only allowed inside lifecycle callbacks or structural commits");
		++scene.m_ScriptWriteDepth;
	}

	Scene::ScriptWriteScope::~ScriptWriteScope()
	{
		if (m_Scene && m_Scene->m_ScriptWriteDepth)
			--m_Scene->m_ScriptWriteDepth;
	}

	Scene::ScriptCallbackScope::ScriptCallbackScope(Scene& scene, Entity owner, entt::id_type component,
		uint64_t generation)
		: m_Scene(&scene)
	{
		scene.AssertOwnerThread();
		if (!owner.IsValid() || owner.GetScene() != &scene)
			return;
		if (scene.m_State == SceneState::Stopping || scene.m_StopRequested)
			return;
		const ScriptSource source { static_cast<entt::entity>(owner), component, generation, false };
		if (!scene.IsSourceAlive(source))
			return;
		m_PreviousSource = scene.m_CallbackSource;
		scene.m_CallbackSource = source;
		++scene.m_CallbackDepth;
		++scene.m_ScriptWriteDepth;
		m_Valid = true;
	}

	Scene::ScriptCallbackScope::~ScriptCallbackScope()
	{
		if (!m_Valid || !m_Scene)
			return;
		m_Scene->m_CallbackSource = m_PreviousSource;
		if (m_Scene->m_CallbackDepth)
			--m_Scene->m_CallbackDepth;
		if (m_Scene->m_ScriptWriteDepth)
			--m_Scene->m_ScriptWriteDepth;
		m_Valid = false;
	}

	Entity Scene::CreateEntityShell(const std::string& name)
	{
		AssertOwnerThread();
		if (m_State == SceneState::Stopping || m_StopRequested)
			throw std::logic_error("Cannot create an entity shell while the scene is stopping");
		if (m_CallbackDepth == 0 && IsActive() && !m_Committing)
			throw std::logic_error("An active scene accepts structural writes only while committing a command or inside a script callback");
		const entt::entity handle = m_Registry.create();
		m_Registry.emplace<TagComponent>(handle, name);
		m_Registry.emplace<UUIDComponent>(handle, UUID());
		Entity entity(this, handle);
		NotifyComponentAdded(entity, entt::type_id<TagComponent>().hash());
		NotifyComponentAdded(entity, entt::type_id<UUIDComponent>().hash());
		return entity;
	}

	bool Scene::IsInsideScriptCallback() const
	{
		AssertOwnerThread();
		return m_CallbackDepth != 0;
	}

	bool Scene::IsVisibleToCurrentScriptUpdate(entt::entity) const
	{
		AssertOwnerThread();
		return true;
	}

	entt::registry& Scene::GetRegistry() { AssertStructuralWrite(); return m_Registry; }
	const entt::registry& Scene::GetRegistry() const { AssertOwnerThread(); return m_Registry; }

	std::vector<Gameplay::PrefabInstanceRecord>& Scene::PrefabInstances()
	{
		AssertOwnerThread();
		return m_PrefabInstances;
	}

	const std::vector<Gameplay::PrefabInstanceRecord>& Scene::PrefabInstances() const
	{
		AssertOwnerThread();
		return m_PrefabInstances;
	}

	Gameplay::PrefabInstanceRecord* Scene::FindPrefabInstance(entt::entity root)
	{
		AssertOwnerThread();
		for (Gameplay::PrefabInstanceRecord& record : m_PrefabInstances)
			if (record.Root == root)
				return &record;
		return nullptr;
	}

	const Gameplay::PrefabInstanceRecord* Scene::FindPrefabInstance(entt::entity root) const
	{
		AssertOwnerThread();
		for (const Gameplay::PrefabInstanceRecord& record : m_PrefabInstances)
			if (record.Root == root)
				return &record;
		return nullptr;
	}

	Gameplay::PrefabInstanceRecord& Scene::AddPrefabInstance(const std::string& prefabPath, entt::entity root)
	{
		AssertOwnerThread();
		if (Gameplay::PrefabInstanceRecord* existing = FindPrefabInstance(root))
		{
			existing->PrefabPath = prefabPath;
			return *existing;
		}
		Gameplay::PrefabInstanceRecord record;
		record.PrefabPath = prefabPath;
		record.Root = root;
		m_PrefabInstances.push_back(std::move(record));
		return m_PrefabInstances.back();
	}

	bool Scene::RemovePrefabInstance(entt::entity root)
	{
		AssertOwnerThread();
		for (auto it = m_PrefabInstances.begin(); it != m_PrefabInstances.end(); ++it)
		{
			if (it->Root != root)
				continue;
			m_PrefabInstances.erase(it);
			return true;
		}
		return false;
	}

	void Scene::SetUnknownComponentFragment(const UUID& entity, const std::string& yaml)
	{
		AssertOwnerThread();
		if (static_cast<uint64_t>(entity) == 0)
			return;
		if (yaml.empty())
			m_UnknownComponentNodes.erase(entity);
		else
			m_UnknownComponentNodes[entity] = yaml;
	}

	void Scene::AddPendingPrefabInstance(Gameplay::PendingPrefabInstanceRecord record)
	{
		AssertOwnerThread();
		if (record.RootUuid == 0)
			return;
		m_PendingPrefabRecords.push_back(std::move(record));
	}

	bool Scene::IsPendingDestroy(entt::entity entity) const
	{
		AssertOwnerThread();
		return m_Registry.valid(entity) && m_Registry.all_of<PendingDestroyTag>(entity);
	}

	bool Scene::IsPendingRemoval(entt::entity entity, entt::id_type component) const
	{
		auto it = m_PendingRemove.find(entity);
		return it != m_PendingRemove.end() && it->second.count(component) != 0;
	}

	bool Scene::IsSourceAlive(const ScriptSource& source) const
	{
		if (source.EntityHandle == entt::null) return true;
		if (!m_Registry.valid(source.EntityHandle) || IsPendingDestroy(source.EntityHandle) ||
			IsPendingRemoval(source.EntityHandle, source.Component)) return false;
		return true;
	}

	bool Scene::DeferStructuralChange(std::function<void(Scene&)> command)
	{
		AssertOwnerThread();
		if (!command || m_State == SceneState::Stopping || m_StopRequested || m_CallbackSource.Destroying) return false;
		if (!IsActive() && !m_CallbackDepth && !m_Committing)
		{
			try { command(*this); return true; }
			catch (const std::exception& error) { Report(std::string("[Scene] StructuralChange: ") + error.what()); }
			catch (...) { Report("[Scene] StructuralChange: unknown exception"); }
			return false;
		}
		m_Changes.push_back({ ChangeKind::General, std::move(command), m_CallbackSource });
		return true;
	}

	void Scene::RequestDestroy(entt::entity entity)
	{
		AssertOwnerThread();
		if (!m_Registry.valid(entity) || m_Registry.all_of<PendingDestroyTag>(entity)) return;
		m_Registry.emplace<PendingDestroyTag>(entity);
		m_Changes.push_back({ ChangeKind::DestroyEntity, {}, {}, entity });
		if (!IsActive() && !m_CallbackDepth && !m_Committing) FlushStructuralChanges();
	}

	void Scene::RequestRemove(entt::entity entity, entt::id_type component)
	{
		AssertOwnerThread();
		if (!m_Registry.valid(entity) || IsPendingDestroy(entity) || IsPendingRemoval(entity, component)) return;
		Entity target(this, entity);
		if (!target.HasComponent(component)) return;
		std::string reason;
		if (!target.CanRemoveComponent(component, &reason)) throw std::logic_error(reason);
		m_PendingRemove[entity].insert(component);
		m_Changes.push_back({ ChangeKind::RemoveComponent, {}, {}, entity, component });
		if (!IsActive() && !m_CallbackDepth && !m_Committing) FlushStructuralChanges();
	}

	bool Scene::CanApplyModuleReload() const
	{
		return m_CallbackDepth == 0 && !m_Committing && m_ScriptWriteDepth == 0 && !m_StopRequested
			&& m_State != SceneState::Stopping;
	}

	void Scene::FlushStructuralChanges()
	{
		AssertOwnerThread();
		if (m_CallbackDepth || m_Committing || m_ScriptWriteDepth)
			throw std::logic_error("Structural changes cannot be recursively committed");
		if (m_StopRequested) { StopScene(); return; }
		std::vector<StructuralChange> batch;
		batch.swap(m_Changes);
		m_Committing = true;
		for (auto& change : batch)
		{
			const auto previousSource = m_CallbackSource;
			// Commands submitted by a command retain its original script owner too.
			m_CallbackSource = change.Source;
			try
			{
				switch (change.Kind)
				{
					case ChangeKind::General:
						if (m_State != SceneState::Stopping && IsSourceAlive(change.Source)) change.Command(*this);
						break;
					case ChangeKind::DestroyEntity: DestroyEntityNow(change.Target); break;
					case ChangeKind::RemoveComponent: RemoveComponentNow(change.Target, change.Component); break;
				}
			}
			catch (const std::exception& error) { FaultSource(change.Source, error.what()); }
			catch (...) { FaultSource(change.Source, "Unknown exception in structural command"); }
			m_CallbackSource = previousSource;
			if (m_StopRequested) break;
		}
		m_Committing = false;
		if (m_StopRequested) StopScene();
	}

	void Scene::InvokeCallback(const ScriptSource& source, const std::function<void()>& callback)
	{
		const auto previous = m_CallbackSource;
		m_CallbackSource = source;
		++m_CallbackDepth;
		try { callback(); }
		catch (...) { --m_CallbackDepth; m_CallbackSource = previous; throw; }
		--m_CallbackDepth;
		m_CallbackSource = previous;
	}

	void Scene::FaultSource(const ScriptSource& source, const std::string& error)
	{
		Report("[Scene] entity=" + std::to_string(static_cast<uint32_t>(source.EntityHandle)) +
			" phase=StructuralChange: " + error);
	}


	void Scene::DestroyPhysicsJoint(entt::entity entity)
	{
		if (!m_Registry.try_get<JointComponent>(entity)) return;
		const auto it = m_PhysicsJoints2D.find(entity);
		if (it == m_PhysicsJoints2D.end()) return;
		const b2JointId jointId = it->second;
		m_PhysicsJoints2D.erase(it);
		if (b2Joint_IsValid(jointId)) b2DestroyJoint(jointId, true);
	}

	void Scene::DestroyJointsReferencing(entt::entity entity)
	{
		for (const entt::entity owner : m_Registry.view<JointComponent>())
			if (m_Registry.get<JointComponent>(owner).Connected == entity)
				DestroyPhysicsJoint(owner);
		for (const entt::entity owner : m_Registry.view<DistanceJoint2DComponent>())
			if (m_Registry.get<DistanceJoint2DComponent>(owner).ConnectedEntity == entity)
				DestroyPhysicsJoint2D(owner);
		for (const entt::entity owner : m_Registry.view<RevoluteJoint2DComponent>())
			if (m_Registry.get<RevoluteJoint2DComponent>(owner).ConnectedEntity == entity)
				DestroyPhysicsJoint2D(owner);
		for (const entt::entity owner : m_Registry.view<PrismaticJoint2DComponent>())
			if (m_Registry.get<PrismaticJoint2DComponent>(owner).ConnectedEntity == entity)
				DestroyPhysicsJoint2D(owner);
		for (const entt::entity owner : m_Registry.view<WheelJoint2DComponent>())
			if (m_Registry.get<WheelJoint2DComponent>(owner).ConnectedEntity == entity)
				DestroyPhysicsJoint2D(owner);
	}

	void Scene::DestroyPhysicsJoint2D(entt::entity entity)
	{
		const auto it = m_PhysicsJoints2D.find(entity);
		if (it != m_PhysicsJoints2D.end())
		{
			if (b2Joint_IsValid(it->second))
				b2DestroyJoint(it->second, true);
			m_PhysicsJoints2D.erase(it);
		}
	}

	void Scene::EnsurePhysicsJoint2D(entt::entity entity)
	{
		if (!m_Registry.valid(entity) || !b2World_IsValid(m_PhysicsWorldId)) return;
		if (b2Joint_IsValid(FindJoint2D(m_PhysicsJoints2D, entity))) return;

		const b2BodyId ownerBodyId = FindBody2D(m_PhysicsBodies2D, entity);
		if (!b2Body_IsValid(ownerBodyId)) return;

		if (const auto* dist = m_Registry.try_get<DistanceJoint2DComponent>(entity))
		{
			const entt::entity other = dist->ConnectedEntity;
			if (!m_Registry.valid(other) || other == entity) return;
			b2BodyId otherBodyId = FindBody2D(m_PhysicsBodies2D, other);
			if (!b2Body_IsValid(otherBodyId)) return;

			b2DistanceJointDef def = b2DefaultDistanceJointDef();
			def.base.bodyIdA = ownerBodyId;
			def.base.bodyIdB = otherBodyId;
			def.base.localFrameA = { { dist->AnchorSelf.x, dist->AnchorSelf.y }, b2Rot_identity };
			def.base.localFrameB = { { dist->AnchorOther.x, dist->AnchorOther.y }, b2Rot_identity };

			const b2Vec2 worldA = b2Body_GetWorldPoint(ownerBodyId, { dist->AnchorSelf.x, dist->AnchorSelf.y });
			const b2Vec2 worldB = b2Body_GetWorldPoint(otherBodyId, { dist->AnchorOther.x, dist->AnchorOther.y });
			def.length = b2Distance(worldA, worldB);

			if (dist->EnableLimit)
			{
				def.enableLimit = true;
				def.minLength = dist->MinDistance >= 0.0f ? dist->MinDistance : def.length;
				def.maxLength = dist->MaxDistance >= dist->MinDistance ? dist->MaxDistance : def.length;
			}
			if (dist->EnableSpring && dist->Hertz > 0.0f)
			{
				def.enableSpring = true;
				def.hertz = dist->Hertz;
				def.dampingRatio = dist->DampingRatio;
			}
			b2JointId jointId = b2CreateDistanceJoint(m_PhysicsWorldId, &def);
			if (b2Joint_IsValid(jointId))
			{
				b2Joint_SetCollideConnected(jointId, dist->EnableCollision);
				m_PhysicsJoints2D[entity] = jointId;
			}
			return;
		}

		if (const auto* rev = m_Registry.try_get<RevoluteJoint2DComponent>(entity))
		{
			const entt::entity other = rev->ConnectedEntity;
			if (!m_Registry.valid(other) || other == entity) return;
			b2BodyId otherBodyId = FindBody2D(m_PhysicsBodies2D, other);
			if (!b2Body_IsValid(otherBodyId)) return;

			b2RevoluteJointDef def = b2DefaultRevoluteJointDef();
			def.base.bodyIdA = ownerBodyId;
			def.base.bodyIdB = otherBodyId;
			def.base.localFrameA = { { rev->AnchorSelf.x, rev->AnchorSelf.y }, b2Rot_identity };
			def.base.localFrameB = { { rev->AnchorOther.x, rev->AnchorOther.y }, b2Rot_identity };

			if (rev->EnableLimit)
			{
				def.enableLimit = true;
				def.lowerAngle = glm::radians(rev->LowerAngle);
				def.upperAngle = glm::radians(rev->UpperAngle);
			}
			if (rev->EnableMotor)
			{
				def.enableMotor = true;
				def.motorSpeed = glm::radians(rev->MotorSpeed);
				def.maxMotorTorque = rev->MaxMotorTorque;
			}
			b2JointId jointId = b2CreateRevoluteJoint(m_PhysicsWorldId, &def);
			if (b2Joint_IsValid(jointId))
			{
				b2Joint_SetCollideConnected(jointId, rev->EnableCollision);
				m_PhysicsJoints2D[entity] = jointId;
			}
			return;
		}

		if (const auto* prism = m_Registry.try_get<PrismaticJoint2DComponent>(entity))
		{
			const entt::entity other = prism->ConnectedEntity;
			if (!m_Registry.valid(other) || other == entity) return;
			b2BodyId otherBodyId = FindBody2D(m_PhysicsBodies2D, other);
			if (!b2Body_IsValid(otherBodyId)) return;

			b2PrismaticJointDef def = b2DefaultPrismaticJointDef();
			def.base.bodyIdA = ownerBodyId;
			def.base.bodyIdB = otherBodyId;

			glm::vec2 axis = glm::length(prism->Axis) > 1e-5f ? glm::normalize(prism->Axis) : glm::vec2(1.0f, 0.0f);
			const float angle = std::atan2(axis.y, axis.x);
			const b2Rot rot = b2MakeRot(angle);

			def.base.localFrameA = { { prism->AnchorSelf.x, prism->AnchorSelf.y }, rot };
			def.base.localFrameB = { { prism->AnchorOther.x, prism->AnchorOther.y }, rot };

			if (prism->EnableLimit)
			{
				def.enableLimit = true;
				def.lowerTranslation = prism->LowerTranslation;
				def.upperTranslation = prism->UpperTranslation;
			}
			if (prism->EnableMotor)
			{
				def.enableMotor = true;
				def.motorSpeed = prism->MotorSpeed;
				def.maxMotorForce = prism->MaxMotorForce;
			}
			b2JointId jointId = b2CreatePrismaticJoint(m_PhysicsWorldId, &def);
			if (b2Joint_IsValid(jointId))
			{
				b2Joint_SetCollideConnected(jointId, prism->EnableCollision);
				m_PhysicsJoints2D[entity] = jointId;
			}
			return;
		}

		if (const auto* wheel = m_Registry.try_get<WheelJoint2DComponent>(entity))
		{
			const entt::entity other = wheel->ConnectedEntity;
			if (!m_Registry.valid(other) || other == entity) return;
			b2BodyId otherBodyId = FindBody2D(m_PhysicsBodies2D, other);
			if (!b2Body_IsValid(otherBodyId)) return;

			b2WheelJointDef def = b2DefaultWheelJointDef();
			def.base.bodyIdA = ownerBodyId;
			def.base.bodyIdB = otherBodyId;

			glm::vec2 axis = glm::length(wheel->SuspensionAxis) > 1e-5f ? glm::normalize(wheel->SuspensionAxis) : glm::vec2(0.0f, 1.0f);
			const float angle = std::atan2(axis.y, axis.x);
			const b2Rot rot = b2MakeRot(angle);

			def.base.localFrameA = { { wheel->AnchorSelf.x, wheel->AnchorSelf.y }, rot };
			def.base.localFrameB = { { wheel->AnchorOther.x, wheel->AnchorOther.y }, rot };

			if (wheel->Hertz > 0.0f)
			{
				def.enableSpring = true;
				def.hertz = wheel->Hertz;
				def.dampingRatio = wheel->DampingRatio;
			}
			if (wheel->EnableLimit)
			{
				def.enableLimit = true;
				def.lowerTranslation = wheel->LowerTranslation;
				def.upperTranslation = wheel->UpperTranslation;
			}
			if (wheel->EnableMotor)
			{
				def.enableMotor = true;
				def.motorSpeed = glm::radians(wheel->MotorSpeed);
				def.maxMotorTorque = wheel->MaxMotorTorque;
			}
			b2JointId jointId = b2CreateWheelJoint(m_PhysicsWorldId, &def);
			if (b2Joint_IsValid(jointId))
			{
				b2Joint_SetCollideConnected(jointId, wheel->EnableCollision);
				m_PhysicsJoints2D[entity] = jointId;
			}
			return;
		}
	}

	void Scene::EnsurePhysicsJoint(entt::entity entity)
	{
		if (!m_Registry.valid(entity)) return;
		auto* joint = m_Registry.try_get<JointComponent>(entity);
		if (!joint) return;
		if (b2Joint_IsValid(FindJoint2D(m_PhysicsJoints2D, entity))) return;

		const bool has3D = m_Registry.all_of<RigidBody3DComponent>(entity);
		if (m_Physics3D && has3D)
		{
			const entt::entity other = joint->Connected;
			if (!m_Registry.valid(other) || other == entity) return;
			if (!m_Registry.all_of<RigidBody3DComponent>(other)) return;
			m_Physics3D->CreateJoint(entity, other, static_cast<int>(joint->Type),
				joint->AnchorSelf, joint->AnchorOther, joint->Axis,
				joint->MinDistance, joint->MaxDistance, joint->EnableCollision,
				joint->EnableMotor, joint->MotorTargetVelocity, joint->MotorMaxForce);
			return;
		}

		if (!b2World_IsValid(m_PhysicsWorldId))
		{
			m_PhysicsJoints2D.erase(entity);
			return;
		}
		const b2JointId created = BuildRuntimeJoint(m_PhysicsWorldId, m_Registry, m_PhysicsBodies2D, entity);
		if (b2Joint_IsValid(created)) m_PhysicsJoints2D[entity] = created;
		else m_PhysicsJoints2D.erase(entity);
	}

	void Scene::DestroyPhysicsBody(entt::entity entity)
	{
		if (!m_Registry.try_get<RigidBody2DComponent>(entity)) return;
		const auto it = m_PhysicsBodies2D.find(entity);
		if (it == m_PhysicsBodies2D.end()) return;
		const b2BodyId bodyId = it->second;
		if (b2Body_IsValid(bodyId))
		{
			const int capacity = b2Body_GetContactCapacity(bodyId);
			if (capacity > 0)
			{
				std::vector<b2ContactData> contacts(static_cast<size_t>(capacity));
				const int count = b2Body_GetContactData(bodyId, contacts.data(), capacity);
				for (int index = 0; index < count; ++index)
				{
					const b2ContactData& data = contacts[index];
					const entt::entity entityA = ResolveShapeEntity(data.shapeIdA);
					const entt::entity entityB = ResolveShapeEntity(data.shapeIdB);
					if (entityA == entt::null || entityB == entt::null)
						continue;
					const bool sensorA = b2Shape_IsValid(data.shapeIdA) && b2Shape_IsSensor(data.shapeIdA);
					const bool sensorB = b2Shape_IsValid(data.shapeIdB) && b2Shape_IsSensor(data.shapeIdB);
					if (sensorA || sensorB)
					{
						Physics::TriggerEvent event;
						event.SensorEntity = sensorA ? entityA : entityB;
						event.OtherEntity = sensorA ? entityB : entityA;
						event.Phase = Physics::ContactPhase::End;
						m_TriggerEvents.push_back(event);
						m_SensorOverlaps2D.erase(PackEntityPair(event.SensorEntity, event.OtherEntity));
						continue;
					}
					Physics::ContactEvent event;
					event.EntityA = entityA;
					event.EntityB = entityB;
					event.Phase = Physics::ContactPhase::End;
					m_ContactEvents.push_back(event);
				}
			}
		}
		m_PhysicsBodies2D.erase(it);
		m_PhysicsFilter2D.erase(entity);
		if (b2Body_IsValid(bodyId)) b2DestroyBody(bodyId);
	}

	bool Scene::IsPhysics2DRunning() const
	{
		return b2World_IsValid(m_PhysicsWorldId);
	}

	bool Scene::TryGetPhysicsBody(entt::entity entity, b2BodyId* bodyId, std::string* error)
	{
		auto Fail = [&](const std::string& message)
		{
			if (error) *error = message;
			return false;
		};
		if (bodyId) *bodyId = b2_nullBodyId;
		if (error) error->clear();
		if (!m_Registry.valid(entity))
			return Fail("requires a live entity");
		const Schema::TypeSchema* schema = m_Context->Schemas().Find("World::RigidBody2DComponent");
		if (!schema || !schema->Storage)
			return Fail("requires the RigidBody2DComponent schema to be registered");
		if (!m_Registry.all_of<RigidBody2DComponent>(entity))
			return Fail("requires a 2D rigid body; this entity has no RigidBody2DComponent");
		if (!b2World_IsValid(m_PhysicsWorldId))
			return Fail("requires a running 2D physics world; start the runtime (Scene:OnRuntimeStart) first");
		const b2BodyId bodyId2D = FindBody2D(m_PhysicsBodies2D, entity);
		if (!b2Body_IsValid(bodyId2D))
			return Fail("has a RigidBody2DComponent but no live Box2D body; the component was not added to the running world");
		if (bodyId) *bodyId = bodyId2D;
		return true;
	}

	void Scene::RegisterPlatformDropThrough(entt::entity platform, entt::entity target, float duration)
	{
		if (duration <= 0.0f) return;
		for (auto& record : m_PlatformDropThroughs)
		{
			if (record.Platform == platform && record.Target == target)
			{
				record.RemainingTime = std::max(record.RemainingTime, duration);
				return;
			}
		}
		m_PlatformDropThroughs.push_back({ platform, target, duration });
	}

	bool Scene::IsPlatformDropThroughActive(entt::entity platform, entt::entity target) const
	{
		for (const auto& record : m_PlatformDropThroughs)
		{
			if (record.Target == target && (record.Platform == platform || record.Platform == entt::null))
			{
				if (record.RemainingTime > 0.0f)
					return true;
			}
		}
		return false;
	}

	b2BodyId Scene::GetPhysicsBody2D(entt::entity entity) const
	{
		return FindBody2D(m_PhysicsBodies2D, entity);
	}

	b2JointId Scene::GetPhysicsJoint2D(entt::entity entity) const
	{
		return FindJoint2D(m_PhysicsJoints2D, entity);
	}

	void Scene::SyncPhysicsBodyFromTransform(entt::entity entity)
	{
		b2BodyId bodyId = b2_nullBodyId;
		std::string error;
		if (!TryGetPhysicsBody(entity, &bodyId, &error))
			throw std::logic_error("Entity:SyncPhysicsBody " + error);
		auto* transform = m_Registry.try_get<TransformComponent>(entity);
		if (!transform)
			throw std::logic_error("Entity:SyncPhysicsBody requires a TransformComponent");
		b2Body_SetTransform(bodyId, { transform->Location.x, transform->Location.y }, b2MakeRot(transform->GetEulerAngles().z));
		b2Body_SetAwake(bodyId, true);
	}

	void Scene::EnsurePhysicsBody(entt::entity entity)
	{
		if (!m_Registry.valid(entity)) return;
		auto* rigidBody = m_Registry.try_get<RigidBody2DComponent>(entity);
		if (!rigidBody) return;
		if (m_PhysicsInterpolationEnabled && !m_Registry.all_of<PhysicsInterpolationState>(entity))
			m_Registry.emplace<PhysicsInterpolationState>(entity);
		if (!b2World_IsValid(m_PhysicsWorldId))
		{
			m_PhysicsBodies2D.erase(entity);
			return;
		}
		if (BuildRuntimeBody(m_PhysicsWorldId, m_Registry, m_PhysicsBodies2D, m_PhysicsFilter2D, entity)) return;
		const b2BodyId bodyId = FindBody2D(m_PhysicsBodies2D, entity);
		if (!b2Body_IsValid(bodyId)) return;
		b2BodyType box2dType = b2_staticBody;
		switch (rigidBody->Type)
		{
			case RigidBody2DComponent::BodyType::Static: box2dType = b2_staticBody; break;
			case RigidBody2DComponent::BodyType::Dynamic: box2dType = b2_dynamicBody; break;
			case RigidBody2DComponent::BodyType::Kinematic: box2dType = b2_kinematicBody; break;
		}
		if (b2Body_GetType(bodyId) != box2dType)
			b2Body_SetType(bodyId, box2dType);

		SyncBodyFilter2D(entity);

		if (m_Physics3D)
			m_Physics3D->RefreshBodyFilter(entity);
	}

	void Scene::SyncBodyFilter2D(entt::entity entity)
	{
		const auto* rigidBody = m_Registry.try_get<RigidBody2DComponent>(entity);
		if (rigidBody == nullptr) return;
		const b2BodyId bodyId = FindBody2D(m_PhysicsBodies2D, entity);
		if (!b2Body_IsValid(bodyId)) return;

		const uint64_t filter = (static_cast<uint64_t>(rigidBody->Layer) << 32) |
			static_cast<uint64_t>(rigidBody->Mask);
		const auto recorded = m_PhysicsFilter2D.find(entity);
		if (recorded != m_PhysicsFilter2D.end() && recorded->second == filter)
			return;

		const int shapeCount = b2Body_GetShapeCount(bodyId);
		if (shapeCount <= 0)
			return;
		std::vector<b2ShapeId> shapes(static_cast<size_t>(shapeCount));
		const int written = b2Body_GetShapes(bodyId, shapes.data(), shapeCount);
		for (int index = 0; index < written; ++index)
		{
			b2Filter shapeFilter = b2Shape_GetFilter(shapes[index]);
			shapeFilter.categoryBits = rigidBody->Layer;
			shapeFilter.maskBits = rigidBody->Mask;
			b2Shape_SetFilter(shapes[index], shapeFilter);
		}
		m_PhysicsFilter2D[entity] = filter;
	}

	void Scene::DestroyEntityNow(entt::entity entity)
	{
		if (m_Registry.valid(entity))
		{
			DestroyJointsReferencing(entity);
			DestroyPhysicsJoint(entity);
			DestroyPhysicsBody(entity);
			if (m_Physics3D) { m_Physics3D->DestroyJoints(entity); m_Physics3D->DestroyBody(entity); }
			m_Registry.destroy(entity);
		}
		m_PendingRemove.erase(entity);
	}

	void Scene::RemoveComponentNow(entt::entity entity, entt::id_type component)
	{
		if (m_Registry.valid(entity) && !IsPendingDestroy(entity))
		{
			Entity target(this, entity);
			std::string reason;
			if (target.HasComponent(component) && target.CanRemoveComponent(component, &reason))
			{
				if (component == entt::type_id<RigidBody2DComponent>().hash()) DestroyPhysicsBody(entity);
				else if (component == entt::type_id<RigidBody3DComponent>().hash()) { if (m_Physics3D) m_Physics3D->DestroyBody(entity); }
				else if (component == entt::type_id<JointComponent>().hash())
				{
					DestroyPhysicsJoint(entity);
					if (m_Physics3D) m_Physics3D->DestroyJoints(entity);
				}
				if (auto* storage = m_Registry.storage(component))
				{
					storage->remove(entity);
					NotifyComponentRemoved(target, component);
				}
			}
			else if (!reason.empty()) Report("[Scene] RemoveComponent: " + reason);
		}
		auto it = m_PendingRemove.find(entity);
		if (it != m_PendingRemove.end())
		{
			it->second.erase(component);
			if (it->second.empty()) m_PendingRemove.erase(it);
		}
	}

	void Scene::BeginFrame()
	{
		AssertOwnerThread();
		m_WorldTransformsDone = false;
		m_AnimationDone = false;
		m_RenderExtractDone = false;
		m_InterpolatedWorldsDone = false;
	}

	void Scene::EnsureWorldTransforms()
	{
		AssertOwnerThread();
		if (m_WorldTransformsDone)
			return;
		m_WorldTransformsDone = true;
		TransformSystem::UpdateWorldTransforms(m_Registry);
	}

	void Scene::EnsureAnimationAdvanced(Timestep dt)
	{
		AssertOwnerThread();
		if (m_AnimationDone)
			return;
		m_AnimationDone = true;
		static const bool s_AnimTiming = []() {
			const char* env = std::getenv("WLD_FRAME_TIMING");
			return env && env[0] != '\0' && env[0] != '0';
		}();
		auto nowTp = []() { return std::chrono::steady_clock::now(); };
		auto t0 = s_AnimTiming ? nowTp() : std::chrono::steady_clock::time_point{};
		double tSeq = 0, tMm = 0, tAg = 0, tAp = 0, tMorph = 0, tPsd = 0, tCloth = 0, tSock = 0;
		auto stepEnd = [&](double& accum)
		{
			if (!s_AnimTiming) return;
			const auto t1 = nowTp();
			accum = std::chrono::duration<double, std::milli>(t1 - t0).count();
			t0 = t1;
		};
		SequencerSystem::Update(*this, dt.GetSeconds());
		stepEnd(tSeq);

		struct PoseOverrideBackup
		{
			entt::entity Entity = entt::null;
			std::vector<glm::mat4> BoneModels;
			std::vector<glm::mat4> Palette;
		};
		std::vector<PoseOverrideBackup> poseBackups;
		const entt::registry& constReg = static_cast<const Scene&>(*this).GetRegistry();
		for (const entt::entity e : constReg.view<SkinnedMeshRendererComponent>())
		{
			if (!AnimationSystem::HasEditorPoseOverride(e))
				continue;
			PoseOverrideBackup backup;
			backup.Entity = e;
			if (const auto* bm = AnimationSystem::GetBoneModelMatrices(e))
				backup.BoneModels = *bm;
			if (const auto* pal = AnimationSystem::GetPalette(e))
				backup.Palette = *pal;
			poseBackups.push_back(std::move(backup));
		}

		MotionMatchingSystem::Update(*this, dt.GetSeconds());
		stepEnd(tMm);
		AnimGraphSystem::Update(*this, dt.GetSeconds());
		stepEnd(tAg);
		AnimationPlayerSystem::Update(*this, dt.GetSeconds());
		stepEnd(tAp);

		for (auto& backup : poseBackups)
		{
			if (!backup.BoneModels.empty())
				AnimationSystem::SetBoneModelMatrices(backup.Entity, std::move(backup.BoneModels));
			if (!backup.Palette.empty())
				AnimationSystem::SetPalette(backup.Entity, std::move(backup.Palette));
		}

		AnimationSystem::UpdateMorphTargets(*this, dt.GetSeconds());
		stepEnd(tMorph);
		PoseSpaceDeformerSystem::Update(*this, dt.GetSeconds());
		stepEnd(tPsd);
		CharacterClothSystem::Update(*this, dt.GetSeconds());
		ClothSystem::PrepareFrame(*this, dt.GetSeconds());
		stepEnd(tCloth);
		AnimationSystem::UpdateSocketAttachments(*this);
		stepEnd(tSock);
		if (s_AnimTiming && IsRunning())
		{
			static struct { double Seq = 0, Mm = 0, Ag = 0, Ap = 0, Morph = 0, Psd = 0, Cloth = 0, Sock = 0; uint32_t N = 0; } s_Acc;
			s_Acc.Seq += tSeq; s_Acc.Mm += tMm; s_Acc.Ag += tAg; s_Acc.Ap += tAp;
			s_Acc.Morph += tMorph; s_Acc.Psd += tPsd; s_Acc.Cloth += tCloth; s_Acc.Sock += tSock;
			if (++s_Acc.N >= 120)
			{
				const double f = static_cast<double>(s_Acc.N);
				WLD_CORE_INFO("[anim-timing] seq={0:.2f} mm={1:.2f} ag={2:.2f} ap={3:.2f} morph={4:.2f} psd={5:.2f} cloth={6:.2f} sock={7:.2f} (ms/frame, n={8})",
					s_Acc.Seq / f, s_Acc.Mm / f, s_Acc.Ag / f, s_Acc.Ap / f,
					s_Acc.Morph / f, s_Acc.Psd / f, s_Acc.Cloth / f, s_Acc.Sock / f, s_Acc.N);
				s_Acc = {};
			}
		}
	}

	void Scene::SetRenderExtractSink(IRenderExtractSink* sink)
	{
		AssertOwnerThread();
		m_RenderExtractSink = sink;
	}

	FrameExtract& Scene::RenderExtract()
	{
		if (!m_RenderExtract)
			m_RenderExtract = std::make_unique<FrameExtract>();
		return *m_RenderExtract;
	}

	const FrameExtract& Scene::RenderExtract() const
	{
		static const FrameExtract kEmpty;
		return m_RenderExtract ? *m_RenderExtract : kEmpty;
	}

	void Scene::EnsureInterpolatedWorldTransforms(float alpha)
	{
		AssertOwnerThread();
		if (m_InterpolatedWorldsDone)
			return;
		m_InterpolatedWorldsDone = true;

		FrameExtract& extract = RenderExtract();
		extract.InterpolatedModels.clear();
		extract.InterpolatedIndex.clear();
		if (!m_PhysicsInterpolationEnabled)
			return;

		extract.InterpolatedModels.reserve(m_Registry.view<PhysicsInterpolationState>().size() + 8);

		struct Frame { entt::entity Entity; glm::mat4 ParentWorld; bool ParentInterpolated; };
		std::vector<Frame> stack;
		for (const entt::entity entity : m_Registry.view<TransformComponent>())
		{
			const auto* hierarchy = m_Registry.try_get<HierarchyComponent>(entity);
			if (!hierarchy || hierarchy->Parent == entt::null || !m_Registry.valid(hierarchy->Parent))
				stack.push_back({ entity, glm::mat4(1.0f), false });
		}

		while (!stack.empty())
		{
			const Frame frame = stack.back();
			stack.pop_back();
			const entt::entity entity = frame.Entity;
			const auto* transform = m_Registry.try_get<TransformComponent>(entity);
			if (!transform)
				continue;

			const auto* state = m_Registry.try_get<PhysicsInterpolationState>(entity);
			const bool interpolateSelf = state != nullptr && state->Valid;
			const glm::mat4 currentLocal = transform->GetLocalMatrix();
			const glm::mat4 renderLocal = interpolateSelf
				? InterpolateRigidTransform(state->PreviousLocation, state->PreviousRotation,
					state->PreviousScale, transform->Location, transform->Rotation, transform->Scale, alpha)
				: currentLocal;

			const auto* hierarchy = m_Registry.try_get<HierarchyComponent>(entity);
			const bool inherit = !hierarchy || hierarchy->InheritTransform;
			const glm::mat4 renderWorld = inherit ? frame.ParentWorld * renderLocal : renderLocal;

			const bool differs = interpolateSelf || (inherit && frame.ParentInterpolated);
			if (differs)
			{
				extract.InterpolatedIndex.emplace(entity, static_cast<uint32_t>(extract.InterpolatedModels.size()));
				extract.InterpolatedModels.push_back(renderWorld);
			}

			for (const entt::entity child : Hierarchy::ChildrenOf(m_Registry, entity))
				if (m_Registry.valid(child))
					stack.push_back({ child, renderWorld, differs });
		}
	}

	void Scene::EnsureRenderExtract(float deltaSeconds)
	{
		AssertOwnerThread();
		if (m_RenderExtractDone)
			return;
		m_RenderExtractDone = true;
		if (!m_RenderExtractSink)
			return;
		RenderExtract().Clear();
		m_RenderExtractSink->ExtractScene(*this, deltaSeconds);
		BuildOctree();
	}

	void Scene::BuildOctree()
	{
		std::vector<OctreeElement> elements;

		if (m_RenderExtract && !m_RenderExtract->Draws.empty())
		{
			std::unordered_map<uint32_t, size_t> entityMap;
			for (const auto& draw : m_RenderExtract->Draws)
			{
				const uint32_t entId = static_cast<uint32_t>(draw.Entity);
				auto it = entityMap.find(entId);
				if (it == entityMap.end())
				{
					entityMap[entId] = elements.size();
					OctreeElement elem;
					elem.EntityId = entId;
					elem.BoundsMin = draw.WorldMin;
					elem.BoundsMax = draw.WorldMax;
					elements.push_back(elem);
				}
				else
				{
					elements[it->second].BoundsMin = glm::min(elements[it->second].BoundsMin, draw.WorldMin);
					elements[it->second].BoundsMax = glm::max(elements[it->second].BoundsMax, draw.WorldMax);
				}
			}
		}
		else
		{
			auto meshView = m_Registry.view<TransformComponent, MeshRendererComponent>();
			for (auto entity : meshView)
			{
				if (!IsEntityInActiveDataLayers(entity))
					continue;
				glm::mat4 modelMat(1.0f);
				if (const auto* wt = m_Registry.try_get<WorldTransformComponent>(entity))
					modelMat = wt->Matrix;
				else
					modelMat = meshView.get<TransformComponent>(entity).GetLocalMatrix();

				OctreeElement elem;
				elem.EntityId = static_cast<uint32_t>(entity);
				glm::vec3 bMin, bMax;
				TransformAabb(modelMat, glm::vec3(-0.5f), glm::vec3(0.5f), bMin, bMax);
				elem.BoundsMin = bMin;
				elem.BoundsMax = bMax;
				elements.push_back(elem);
			}
		}

		auto boxView = m_Registry.view<TransformComponent, BoxCollider3DComponent>();
		for (auto entity : boxView)
		{
			const uint32_t entId = static_cast<uint32_t>(entity);
			const auto& [tc, box] = boxView.get<TransformComponent, BoxCollider3DComponent>(entity);
			glm::mat4 modelMat(1.0f);
			if (const auto* wt = m_Registry.try_get<WorldTransformComponent>(entity))
				modelMat = wt->Matrix;
			else
				modelMat = tc.GetLocalMatrix();

			glm::vec3 bMin, bMax;
			TransformAabb(modelMat, box.Offset - box.HalfExtents, box.Offset + box.HalfExtents, bMin, bMax);

			bool found = false;
			for (auto& existing : elements)
			{
				if (existing.EntityId == entId)
				{
					existing.BoundsMin = glm::min(existing.BoundsMin, bMin);
					existing.BoundsMax = glm::max(existing.BoundsMax, bMax);
					found = true;
					break;
				}
			}
			if (!found)
			{
				OctreeElement elem;
				elem.EntityId = entId;
				elem.BoundsMin = bMin;
				elem.BoundsMax = bMax;
				elements.push_back(elem);
			}
		}

		auto sphereView = m_Registry.view<TransformComponent, SphereCollider3DComponent>();
		for (auto entity : sphereView)
		{
			const uint32_t entId = static_cast<uint32_t>(entity);
			const auto& [tc, sphere] = sphereView.get<TransformComponent, SphereCollider3DComponent>(entity);
			glm::mat4 modelMat(1.0f);
			if (const auto* wt = m_Registry.try_get<WorldTransformComponent>(entity))
				modelMat = wt->Matrix;
			else
				modelMat = tc.GetLocalMatrix();

			glm::vec3 bMin, bMax;
			TransformAabb(modelMat, sphere.Offset - glm::vec3(sphere.Radius), sphere.Offset + glm::vec3(sphere.Radius), bMin, bMax);

			bool found = false;
			for (auto& existing : elements)
			{
				if (existing.EntityId == entId)
				{
					existing.BoundsMin = glm::min(existing.BoundsMin, bMin);
					existing.BoundsMax = glm::max(existing.BoundsMax, bMax);
					found = true;
					break;
				}
			}
			if (!found)
			{
				OctreeElement elem;
				elem.EntityId = entId;
				elem.BoundsMin = bMin;
				elem.BoundsMax = bMax;
				elements.push_back(elem);
			}
		}

		if (elements.empty())
		{
			m_Octree.Clear();
			return;
		}

		glm::vec3 worldMin(1e9f);
		glm::vec3 worldMax(-1e9f);
		for (const auto& elem : elements)
		{
			worldMin = glm::min(worldMin, elem.BoundsMin);
			worldMax = glm::max(worldMax, elem.BoundsMax);
		}
		const glm::vec3 center = (worldMin + worldMax) * 0.5f;
		const float maxDim = std::max({ worldMax.x - worldMin.x, worldMax.y - worldMin.y, worldMax.z - worldMin.z, 20.0f });
		const float halfSize = std::max(maxDim * 0.5f * 1.1f, 10.0f);
		m_Octree.Build(elements, center, halfSize, 6, 16);
	}

	static void SimulateSceneVfx(entt::registry& reg, float dt)
	{
		dt = std::clamp(dt, 0.001f, 0.1f);
		auto& partSys = GetGlobalParticleSystem();
		for (auto entity : reg.view<VfxComponent>())
		{
			auto& vfx = reg.get<VfxComponent>(entity);
			if (vfx.PlaybackState != VfxPlaybackState::Playing) continue;
			if (!vfx.Effect.HasPath()) continue;

			const std::string& path = StringPool::Get().PathOf(vfx.Effect.Path);
			const auto* asset = ParticleAssetRegistry::Get().GetAssetByPath(path);
			if (!asset)
			{
				uint64_t guid = ParticleAssetRegistry::Get().RegisterAsset(path);
				asset = ParticleAssetRegistry::Get().GetAsset(guid);
			}
			if (!asset) continue;

			glm::vec3 pos(0.0f);
			glm::quat rot(1.0f, 0.0f, 0.0f, 0.0f);
			if (const auto* tc = reg.try_get<TransformComponent>(entity))
			{
				pos = tc->Location;
				rot = tc->Rotation;
			}

			for (size_t i = 0; i < asset->Emitters.size(); ++i)
			{
				const auto& em = asset->Emitters[i];
				if (!em.Enabled) continue;
				uint32_t poolId = (static_cast<uint32_t>(entity) << 8) | static_cast<uint32_t>(i);
				auto& pool = partSys.GetPoolForEntity(poolId, em.MaxParticles);
				if (vfx.Seed != 0) pool.SetSeed(vfx.Seed);
				pool.SetMaterialSettings(em.Material);
				pool.SetCollisionSettings(em.Collision);

				ParticleEmitterConfig emComp;
				emComp.EmissionRate = (em.EmissionMode == VfxEmissionMode::Continuous) ? (em.EmissionRate * vfx.Intensity) : 0.0f;
				emComp.Lifetime = em.Lifetime;
				emComp.Speed = em.Speed;
				emComp.SpeedVariance = em.SpeedVariance;
				emComp.SizeStart = em.SizeStart;
				emComp.SizeEnd = em.SizeEnd;
				emComp.ColorStart = PackColor(em.ColorStart);
				emComp.ColorEnd = PackColor(em.ColorEnd);
				emComp.Gravity = em.Gravity;
				emComp.EmitterType = em.EmitterType;
				emComp.RenderMode = em.FacingMode;
				emComp.BlendMode = em.Material.BlendMode;
				emComp.IsPlaying = (vfx.PlaybackState == VfxPlaybackState::Playing) ? 1 : 0;
				emComp.Looping = vfx.Looping && asset->Looping;
				emComp.EmitterDuration = em.EmitterDuration;
				emComp.Duration = asset->Duration;

				float customDamping = 0.0f;
				glm::vec3 attractorCenter(0.0f);
				float attractorStrength = 0.0f;
				float attractorMinDist = 0.2f;
				float orbitSpeed = 0.0f;
				glm::vec3 orbitAxis(0.0f, 1.0f, 0.0f);
				glm::vec3 orbitCenter(0.0f);

				for (const auto& mod : em.Modules)
				{
					if (!mod.Enabled) continue;

					if (mod.Id == "mod.emitter.spawn_rate")
					{
						emComp.EmissionRate = mod.GetFloat("SpawnRate", 50.0f) * vfx.Intensity;
					}
					else if (mod.Id == "mod.emitter.spawn_burst")
					{
						uint32_t bCount = static_cast<uint32_t>(mod.GetFloat("SpawnCount", 1.0f));
						if (pool.ActiveCount() == 0)
						{
							pool.Emit(bCount > 0 ? bCount : 1, emComp, pos, rot);
						}
					}

					else if (mod.Id == "mod.spawn.init_particle")
					{
						emComp.Lifetime = mod.GetFloat("Lifetime", 2.0f);
						emComp.SizeStart = mod.GetFloat("SizeStart", 0.3f);
						emComp.SizeEnd = mod.GetFloat("SizeEnd", 0.05f);
						const auto* pCS = mod.FindParam("ColorStart");
						if (pCS)
						{
							if (pCS->Mode == VfxParamMode::RandomRange)
							{
								emComp.ColorStart = PackColor(pCS->RandomMinVec);
								emComp.ColorStartMax = PackColor(pCS->RandomMaxVec);
							}
							else
							{
								emComp.ColorStart = PackColor(pCS->VecVal);
								emComp.ColorStartMax = 0;
							}
							if (pCS->SplitColor || pCS->Mode == VfxParamMode::Curve)
							{
								pool.SetColorCurves(pCS->ColorCurves[0], pCS->ColorCurves[1], pCS->ColorCurves[2], pCS->ColorCurves[3]);
							}
							else if (pCS->Mode == VfxParamMode::Curve)
							{
								pool.SetColorCurve(pCS->Curve);
							}
						}
						const auto* pCE = mod.FindParam("ColorEnd");
						if (pCE)
						{
							if (pCE->Mode == VfxParamMode::RandomRange)
							{
								float r = static_cast<float>(rand()) / static_cast<float>(RAND_MAX);
								emComp.ColorEnd = PackColor(glm::mix(pCE->RandomMinVec, pCE->RandomMaxVec, r));
							}
							else
							{
								emComp.ColorEnd = PackColor(pCE->VecVal);
							}
						}
					}
					else if (mod.Id == "mod.spawn.cone")
					{
						emComp.EmitterType = ParticleEmitterType::Cone;
						emComp.Speed = mod.GetFloat("InitialSpeed", em.Speed);
						emComp.SpeedVariance = mod.GetFloat("SpeedVariance", em.SpeedVariance);
					}
					else if (mod.Id == "mod.spawn.sphere")
					{
						emComp.EmitterType = ParticleEmitterType::Sphere;
						emComp.Speed = mod.GetFloat("OutwardSpeed", em.Speed);
					}
					else if (mod.Id == "mod.spawn.box")
					{
						emComp.EmitterType = ParticleEmitterType::Box;
						emComp.Speed = mod.GetFloat("Speed", em.Speed);
					}
					else if (mod.Id == "mod.spawn.point")
					{
						emComp.EmitterType = ParticleEmitterType::Point;
						emComp.Speed = mod.GetFloat("Speed", em.Speed);
					}
					else if (mod.Id == "mod.spawn.beam")
					{
						glm::vec3 bStart(0.0f, 0.4f, 0.0f);
						glm::vec3 bEnd(0.0f, 0.4f, 8.0f);
						float bJitter = 0.25f;
						if (const auto* pS = mod.FindParam("BeamStart")) bStart = glm::vec3(pS->VecVal);
						if (const auto* pE = mod.FindParam("BeamEnd")) bEnd = glm::vec3(pE->VecVal);
						if (const auto* pJ = mod.FindParam("JitterStrength")) bJitter = pJ->FloatVal;
						pool.SetBeamMode(true, bStart, bEnd, bJitter);
					}
					else if (mod.Id == "mod.update.gravity")
					{
						const auto* pG = mod.FindParam("Gravity");
						if (pG)
						{
							if (pG->SplitAxes)
							{
								pool.SetGravityAxisCurves(pG->AxisCurve[0], pG->AxisCurve[1], pG->AxisCurve[2]);
								emComp.Gravity = glm::vec3(pG->VecVal);
							}
							else if (pG->Mode == VfxParamMode::RandomRange)
							{
								float r = static_cast<float>(rand()) / static_cast<float>(RAND_MAX);
								emComp.Gravity = glm::mix(glm::vec3(pG->RandomMinVec), glm::vec3(pG->RandomMaxVec), r);
							}
							else
							{
								emComp.Gravity = glm::vec3(pG->VecVal.x, pG->VecVal.y, pG->VecVal.z);
							}
							if (!pG->SplitAxes && pG->Mode == VfxParamMode::Curve)
							{
								pool.SetGravityCurve(pG->Curve);
							}
						}
					}
					else if (mod.Id == "mod.update.drag")
					{
						pool.SetLinearDrag(mod.GetFloat("LinearDrag", 0.0f));
					}
					else if (mod.Id == "mod.update.curl_noise")
					{
						pool.SetCurlNoise(mod.GetFloat("NoiseStrength", 0.0f), mod.GetFloat("NoiseFrequency", 1.0f), 2);
					}
					else if (mod.Id == "mod.update.vortex")
					{
						const auto* pAx = mod.FindParam("VortexAxis");
						glm::vec3 vAxis = pAx ? glm::vec3(pAx->VecVal) : glm::vec3(0.0f, 1.0f, 0.0f);
						pool.SetVortex(mod.GetFloat("VortexStrength", 0.0f), vAxis);
					}
					else if (mod.Id == "mod.update.attractor")
					{
						const auto* pC = mod.FindParam("AttractorCenter");
						attractorCenter = pC ? glm::vec3(pC->VecVal) : glm::vec3(0.0f, 1.0f, 0.0f);
						attractorStrength = mod.GetFloat("AttractorStrength", 0.0f);
						attractorMinDist = std::max(0.05f, mod.GetFloat("MinDistance", 0.2f));
					}
					else if (mod.Id == "mod.update.solve_velocity")
					{
						customDamping = mod.GetFloat("SpeedDamping", 0.0f);
					}
					else if (mod.Id == "mod.spawn.ring")
					{
						emComp.EmitterType = ParticleEmitterType::Circle;
					}
					else if (mod.Id == "mod.update.scale_over_life")
					{
						emComp.SizeStart = mod.GetFloat("StartScale", emComp.SizeStart);
						emComp.SizeEnd = mod.GetFloat("EndScale", emComp.SizeEnd);
					}
					else if (mod.Id == "mod.update.color_over_life")
					{
						const auto* pCS = mod.FindParam("ColorStart");
						if (pCS) emComp.ColorStart = PackColor(pCS->VecVal);
						const auto* pCE = mod.FindParam("ColorEnd");
						if (pCE) emComp.ColorEnd = PackColor(pCE->VecVal);
						for (const auto& p : mod.Parameters)
						{
							if (p.SplitColor || p.Mode == VfxParamMode::Curve)
							{
								pool.SetColorCurves(p.ColorCurves[0], p.ColorCurves[1], p.ColorCurves[2], p.ColorCurves[3]);
							}
							else if (p.Mode == VfxParamMode::Curve)
							{
								pool.SetColorCurve(p.Curve);
							}
						}
					}
					else if (mod.Id == "mod.update.orbit")
					{
						orbitSpeed = mod.GetFloat("OrbitSpeed", 0.0f);
						const auto* pAx = mod.FindParam("OrbitAxis");
						if (pAx) orbitAxis = glm::vec3(pAx->VecVal);
						const auto* pC = mod.FindParam("OrbitCenter");
						if (pC) orbitCenter = glm::vec3(pC->VecVal);
					}
					else if (mod.Id == "mod.render.sprite")
					{
						int bMode = static_cast<int>(mod.GetFloat("BlendMode", 1.0f));
						emComp.BlendMode = (bMode == 1) ? ParticleBlendMode::Additive : ParticleBlendMode::AlphaBlend;
						int fMode = static_cast<int>(mod.GetFloat("FacingMode", 0.0f));
						emComp.RenderMode = (fMode == 1) ? ParticleRenderMode::HorizontalQuad : ParticleRenderMode::Billboard;
						auto mat = pool.GetMaterialSettings();
						mat.BlendMode = emComp.BlendMode;
						mat.FacingMode = emComp.RenderMode;
						mat.EmissiveBoost = mod.GetFloat("EmissiveBoost", 2.0f);
						pool.SetMaterialSettings(mat);
					}
					else if (mod.Id == "mod.update.rotation_over_life")
					{
						float rotSpeed = mod.GetFloat("RotationSpeed", 0.0f);
						if (std::abs(rotSpeed) > 1e-4f)
						{
							float simDt = dt * vfx.PlaybackSpeed;
							for (auto& p : pool.GetParticlesMut())
							{
								if (!p.Active) continue;
								p.Rotation += rotSpeed * simDt;
							}
						}
					}
					else if (mod.Id == "mod.update.vortex_tornado")
					{
						float vStrength = mod.GetFloat("VortexStrength", 6.0f);
						float uBuoyancy = mod.GetFloat("UpwardBuoyancy", 4.0f);
						float cExpand = mod.GetFloat("ConeExpansion", 0.5f);
						float simDt = dt * vfx.PlaybackSpeed;
						for (auto& p : pool.GetParticlesMut())
						{
							if (!p.Active) continue;
							p.Velocity.y += uBuoyancy * simDt;
							float r = glm::length(glm::vec2(p.Position.x, p.Position.z));
							if (r > 0.01f)
							{
								glm::vec2 tang(-p.Position.z / r, p.Position.x / r);
								p.Velocity.x += tang.x * (vStrength * simDt);
								p.Velocity.z += tang.y * (vStrength * simDt);
								p.Velocity.x += (p.Position.x / r) * (cExpand * std::max(0.0f, p.Velocity.y) * simDt);
								p.Velocity.z += (p.Position.z / r) * (cExpand * std::max(0.0f, p.Velocity.y) * simDt);
							}
						}
					}
					else if (mod.Id == "mod.update.shockwave_expansion")
					{
						float expSpd = mod.GetFloat("ExpansionSpeed", 5.0f);
						float maxR = mod.GetFloat("MaxRadius", 8.0f);
						float dissRate = mod.GetFloat("DissipationRate", 1.2f);
						float simDt = dt * vfx.PlaybackSpeed;
						for (auto& p : pool.GetParticlesMut())
						{
							if (!p.Active) continue;
							float normLife = std::clamp(1.0f - (p.Life / std::max(0.001f, p.MaxLife)), 0.0f, 1.0f);
							float curR = glm::mix(0.5f, maxR, std::sqrt(normLife));
							p.Size = glm::vec2(curR);
							p.Color.a *= std::max(0.0f, 1.0f - normLife * dissRate * simDt);
						}
					}
					else if (mod.Id == "mod.render.flipbook")
					{
						uint32_t tX = static_cast<uint32_t>(mod.GetFloat("TilesX", 4.0f));
						uint32_t tY = static_cast<uint32_t>(mod.GetFloat("TilesY", 4.0f));
						float fps = mod.GetFloat("FPS", 16.0f);
						int animMode = static_cast<int>(mod.GetFloat("AnimationMode", 0.0f));
						auto mat = pool.GetMaterialSettings();
						mat.SubUVTilesX = tX;
						mat.SubUVTilesY = tY;
						pool.SetMaterialSettings(mat);
						uint32_t totalF = std::max(1u, tX * tY);
						for (auto& p : pool.GetParticlesMut())
						{
							if (!p.Active) continue;
							float progress = (animMode == 1) ? (1.0f - p.Life / std::max(0.001f, p.MaxLife)) : ((p.MaxLife - p.Life) * fps / totalF);
							p.SubUVFrameIndex = static_cast<uint32_t>(progress * totalF) % totalF;
						}
					}
										else if (mod.IsCustom)
					{
						for (const auto& param : mod.Parameters)
						{
							if (param.Name.find("Gravity") != std::string::npos && param.Type == VfxParamType::Vec3)
								emComp.Gravity += glm::vec3(param.VecVal);
							else if (param.Name.find("Drag") != std::string::npos && param.Type == VfxParamType::Float)
								pool.SetLinearDrag(pool.GetLinearDrag() + param.FloatVal);
						}
					}
				}

				if (std::abs(attractorStrength) > 1e-4f)
				{
					float simDt = dt * vfx.PlaybackSpeed;
					for (auto& p : pool.GetParticlesMut())
					{
						if (!p.Active) continue;
						glm::vec3 toCenter = attractorCenter - p.Position;
						float distSq = std::max(glm::dot(toCenter, toCenter), attractorMinDist * attractorMinDist);
						glm::vec3 pullDir = glm::normalize(toCenter);
						p.Velocity += pullDir * (attractorStrength / distSq) * simDt;
					}
				}

				if (customDamping > 0.001f)
				{
					float simDt = dt * vfx.PlaybackSpeed;
					for (auto& p : pool.GetParticlesMut())
					{
						if (!p.Active) continue;
						p.Velocity *= std::max(0.0f, 1.0f - customDamping * simDt);
					}
				}

				if (std::abs(orbitSpeed) > 1e-4f)
				{
					for (auto& p : pool.GetParticlesMut())
					{
						if (!p.Active) continue;
						glm::vec3 toC = p.Position - orbitCenter;
						float dist = glm::length(toC);
						if (dist > 0.01f)
						{
							glm::vec3 tangent = glm::normalize(glm::cross(orbitAxis, toC));
							p.Velocity = tangent * orbitSpeed;
						}
					}
				}

				if (em.EmissionMode == VfxEmissionMode::Single && pool.ActiveCount() == 0)
				{
					pool.Emit(em.SingleCount > 0 ? em.SingleCount : 1, emComp, pos, rot);
				}
				else if (em.EmissionMode == VfxEmissionMode::Burst && pool.ActiveCount() == 0)
				{
					pool.Emit(em.SingleCount > 0 ? em.SingleCount : 20, emComp, pos, rot);
				}

				const float curPoolTime = pool.GetSimElapsedTime();
				const float sysDur = (asset->Duration > 0.0f) ? asset->Duration : 5.0f;
				const float curCycleTime = (emComp.Looping && sysDur > 0.0f) ? std::fmod(curPoolTime, sysDur) : curPoolTime;
				if (em.EmitterDuration > 0.0f && curCycleTime > em.EmitterDuration)
				{
					emComp.EmissionRate = 0.0f;
				}
				if (!emComp.Looping && sysDur > 0.0f && curPoolTime > sysDur)
				{
					emComp.EmissionRate = 0.0f;
				}

				pool.Update(dt * vfx.PlaybackSpeed, emComp, pos, rot);
			}
		}
	}


	static void SimulateSceneWeather(entt::registry& reg, float dt)
	{
		for (auto entity : reg.view<WeatherSystemComponent>())
		{
			auto& comp = reg.get<WeatherSystemComponent>(entity);
			WeatherSimulation::Update(comp, dt);
		}
	}

	static void SimulateSceneWaterBuoyancy(entt::registry& reg, float dt, float time)
	{
		auto waterView = reg.view<TransformComponent, WaterBodyComponent>();
		for (auto waterEntity : waterView)
		{
			const auto& [waterTrans, waterComp] = waterView.get<TransformComponent, WaterBodyComponent>(waterEntity);
			if (!waterComp.EnableBuoyancy)
				continue;

			const float halfExtentX = (waterTrans.Scale.x > 1.0f) ? waterTrans.Scale.x * 0.5f : 50.0f;
			const float halfExtentZ = (waterTrans.Scale.z > 1.0f) ? waterTrans.Scale.z * 0.5f : 50.0f;

			for (auto candidate : reg.view<TransformComponent>())
			{
				if (candidate == waterEntity)
					continue;
				if (reg.all_of<WaterBodyComponent>(candidate))
					continue;

				// Entity-Component Parity: only RigidBody3D entities float
				const bool isFloating = reg.all_of<RigidBody3DComponent>(candidate);
				if (!isFloating)
					continue;

				auto& objTrans = reg.get<TransformComponent>(candidate);
				const float relX = objTrans.Location.x - waterTrans.Location.x;
				const float relZ = objTrans.Location.z - waterTrans.Location.z;

				if (std::abs(relX) > halfExtentX || std::abs(relZ) > halfExtentZ)
					continue;

				glm::vec3 halfExtents(0.5f);
				if (reg.all_of<BoxCollider3DComponent>(candidate))
					halfExtents = reg.get<BoxCollider3DComponent>(candidate).HalfExtents;
				else
					halfExtents = glm::max(glm::abs(objTrans.Scale) * 0.5f, glm::vec3(0.1f));

				float mass = 10.0f;
				if (reg.all_of<RigidBody3DComponent>(candidate))
					mass = reg.get<RigidBody3DComponent>(candidate).Mass;

				glm::vec3 localCenter = objTrans.Location - glm::vec3(0.0f, waterTrans.Location.y, 0.0f);
				glm::vec3 buoyancyForce(0.0f);
				glm::vec3 torque(0.0f);
				WaterSimulation::ComputeBuoyancy(localCenter, halfExtents, mass, time, waterComp, buoyancyForce, torque);

				const float waveH = WaterSimulation::SampleWaveHeight(objTrans.Location.x, objTrans.Location.z, time, waterComp);
				const float targetY = waterTrans.Location.y + waveH;
				const glm::vec3 normal = WaterSimulation::SampleWaveNormal(objTrans.Location.x, objTrans.Location.z, time, waterComp);

				const float smoothT = std::clamp(dt * 5.0f, 0.0f, 1.0f);
				glm::vec3 newLoc = objTrans.Location;
				newLoc.y = glm::mix(newLoc.y, targetY, smoothT);
				TransformSystem::SetLocation(objTrans, newLoc);

				const glm::vec3 up(0.0f, 1.0f, 0.0f);
				const glm::vec3 norm = glm::normalize(normal);
				const glm::vec3 rotAxis = glm::cross(up, norm);
				const float dotVal = glm::clamp(glm::dot(up, norm), -1.0f, 1.0f);
				glm::quat waveRot(1.0f, 0.0f, 0.0f, 0.0f);
				if (glm::length(rotAxis) > 1e-4f)
				{
					const float rotAngle = std::acos(dotVal);
					waveRot = glm::angleAxis(rotAngle, glm::normalize(rotAxis));
				}
				const glm::quat blendedRot = glm::slerp(objTrans.Rotation, waveRot, smoothT);
				TransformSystem::SetRotation(objTrans, blendedRot);
			}
		}
	}

	void Scene::OnUpdateEditor(Timestep ts, const EditorCamera&)
	{
		AssertOwnerThread();
		BeginFrame();
		LocalVolumeSystem::Preview(*this, ts.GetSeconds());
		SimulateSceneVfx(const_cast<entt::registry&>(static_cast<const Scene&>(*this).GetRegistry()), ts.GetSeconds());
		SimulateSceneWeather(const_cast<entt::registry&>(static_cast<const Scene&>(*this).GetRegistry()), ts.GetSeconds());
	}

	void Scene::EnsureDefaultFrameSystems()
	{
		if (!m_FrameSystemDefinitions.empty())
			return;
		RegisterFrameSystem(Gameplay::TimerSystem::MakePreFixedSystem(*this));
		RegisterFrameSystem({ "physics-2d", false, [this](Timestep ts) { OnUpdatePhysics2D(ts); },
			Gameplay::SystemPhase::Fixed, {} });
		RegisterFrameSystem({ "physics-3d", false, [this](Timestep ts) { OnUpdatePhysics3D(ts); },
			Gameplay::SystemPhase::Fixed, {} });
		RegisterFrameSystem({ "movement-system", false, [this](Timestep ts) { MovementSystem().Update(*this, ts); },
			Gameplay::SystemPhase::Fixed, { "physics-2d", "physics-3d" } });
		RegisterFrameSystem({ "water-buoyancy-system", false, [this](Timestep ts) {
			if (!m_Physics3D || !m_Physics3D->IsStarted()) SimulateSceneWaterBuoyancy(m_Registry, ts.GetSeconds(), static_cast<float>(m_TimeService.ElapsedSeconds));
		}, Gameplay::SystemPhase::Fixed, { "physics-3d" } });
		RegisterFrameSystem({ "weather-system", false, [this](Timestep ts) {
			WeatherSystem().Update(*this, ts);
		}, Gameplay::SystemPhase::Update, {} });
		RegisterFrameSystem({ "smart-object-system", false, [this](Timestep ts) {
			Gameplay::SmartObjectSystem::Update(*this, ts.GetSeconds());
		}, Gameplay::SystemPhase::Fixed, {} });
		RegisterFrameSystem({ "behavior-tree-system", false, [this](Timestep ts) {
			Gameplay::BehaviorTreeSystem::Update(*this, ts.GetSeconds());
		}, Gameplay::SystemPhase::Fixed, { "smart-object-system" } });
		RegisterFrameSystem({ "navmesh-system", false, [this](Timestep ts) {
			if (m_NavMesh && m_NavMesh->GetPolygonCount() > 0)
				NavMeshSystem::Update(*this, ts.GetSeconds(), *m_NavMesh);
		}, Gameplay::SystemPhase::Fixed, { "physics-3d" } });
		RegisterFrameSystem({ "transform-system", false, [this](Timestep ts) { (void)ts; TransformSystem::UpdateWorldTransforms(m_Registry); } });
		RegisterFrameSystem({ "eqs-tactical-system", false,
			[this](Timestep ts) {
				const float dt = std::clamp(ts.GetSeconds(), 1.0f / 120.0f, 1.0f / 15.0f);
				EQS::EnvQueryManager::Get().Update(dt, 0.5f);
			},
			Gameplay::SystemPhase::Update, { "transform-system" } });
		RegisterFrameSystem({ "virtual-camera-system", false, [this](Timestep ts) { VirtualCameraSystem::Update(*this, ts.GetSeconds()); },
			Gameplay::SystemPhase::Late, { "transform-system" } });
		RegisterFrameSystem({ "camera-system", false, [this](Timestep ts) { (void)ts; CameraSystem::UpdateAllCameras(m_Registry, m_ViewportWidth, m_ViewportHeight); },
			Gameplay::SystemPhase::Late, { "virtual-camera-system" } });
		RegisterFrameSystem({ "post-process-system", false, [this](Timestep ts) { PostProcessPipeline::Update(*this, ts.GetSeconds()); },
			Gameplay::SystemPhase::PreRender, {} });
		RegisterFrameSystem({ "sprite-animation-system", false,
			[this](Timestep ts) { ClearAnimationEvents(); SpriteAnimationSystem::Update(m_Registry, ts, this); },
			Gameplay::SystemPhase::PreRender, {} });
		RegisterFrameSystem({ "animation-system", false,
			[this](Timestep ts) { EnsureAnimationAdvanced(ts); },
			Gameplay::SystemPhase::PreRender, {} });
		RegisterFrameSystem({ "foliage-interaction-system", false,
			[this](Timestep ts) {
				const float dt = std::clamp(ts.GetSeconds(), 1.0f / 120.0f, 1.0f / 30.0f);
				FoliageInteractionSystem::BeginFrame(dt);
				auto view = m_Registry.view<TransformComponent, FoliageInteractionComponent>();
				for (auto entity : view)
				{
					auto& [tc, fic] = view.get<TransformComponent, FoliageInteractionComponent>(entity);
					FoliageInteractorSource src;
					src.SourceId = static_cast<uint64_t>(static_cast<uint32_t>(entity));
					src.Position = tc.Location;
					src.PushRadius = fic.PushRadius * std::max(tc.Scale.x, tc.Scale.z);
					src.PushStrength = fic.PushStrength;
					src.RecoverySpeed = fic.RecoverySpeed;
					src.LeaveTracks = (fic.LeaveTracks != 0);
					FoliageInteractionSystem::SubmitInteractor(src);
				}
				FoliageInteractionSystem::StepSimulation(dt);
			},
			Gameplay::SystemPhase::PreRender, { "transform-system" } });
		RegisterFrameSystem({ "render-extract", false,
			[this](Timestep ts) { EnsureRenderExtract(ts.GetSeconds()); },
			Gameplay::SystemPhase::PreRender, { "animation-system" } });
	}

	void Scene::OnUpdateRuntime(Timestep ts)
	{
		BeginFrame();
		EnsureDefaultFrameSystems();
		if (ScriptEngine::IsInitialized())
			ScriptEngine::PollSystemScriptReload(*this, ts.GetSeconds());
		RunFrameSystems(ts);
		SimulateSceneVfx(const_cast<entt::registry&>(static_cast<const Scene&>(*this).GetRegistry()), ts.GetSeconds());
		Audio::AudioSystem::Get().Update(ts.GetSeconds(), this);
		FlushStructuralChanges();
	}

	void Scene::OnUpdateSimulation(Timestep ts, const EditorCamera&)
	{
		BeginFrame();
		EnsureDefaultFrameSystems();
		RunFrameSystems(ts);
		SimulateSceneVfx(const_cast<entt::registry&>(static_cast<const Scene&>(*this).GetRegistry()), ts.GetSeconds());
	}

	void Scene::OnRuntimeStart()
	{
		AssertOwnerThread();
		if (IsActive()) return;
		LocalVolumeSystem::Clear(*this);
		std::string physicsError;
		if (!Physics3DWorld::ValidateScene(*this, &physicsError))
		{
			Report("[Physics3D] " + physicsError);
			throw std::logic_error(physicsError);
		}
		OnPhysics2DStart();
		OnPhysics3DStart();
		for (const auto entity : m_Registry.view<JointComponent>())
		{
			EnsurePhysicsJoint(entity);
		}
		for (const auto entity : m_Registry.view<DistanceJoint2DComponent>())
			EnsurePhysicsJoint2D(entity);
		for (const auto entity : m_Registry.view<RevoluteJoint2DComponent>())
			EnsurePhysicsJoint2D(entity);
		for (const auto entity : m_Registry.view<PrismaticJoint2DComponent>())
			EnsurePhysicsJoint2D(entity);
		for (const auto entity : m_Registry.view<WheelJoint2DComponent>())
			EnsurePhysicsJoint2D(entity);
		if (m_PhysicsInterpolationEnabled)
		{
			for (const auto entity : m_Registry.view<RigidBody2DComponent>())
				if (!m_Registry.all_of<PhysicsInterpolationState>(entity))
					m_Registry.emplace<PhysicsInterpolationState>(entity);
			for (const auto entity : m_Registry.view<RigidBody3DComponent>())
				if (m_Registry.get<RigidBody3DComponent>(entity).Type != RigidBody3DComponent::MotionType::Static &&
					!m_Registry.all_of<PhysicsInterpolationState>(entity))
					m_Registry.emplace<PhysicsInterpolationState>(entity);
		}
		for (const auto entity : m_Registry.view<CameraComponent>())
			EnsureCameraView(entity);
		EnsureDefaultFrameSystems();
		TryAutoLoadNavMesh();
		if (NavigationSettings::Get().AutoRebuildOnLoad &&
			(!m_NavMesh || m_NavMesh->GetPolygonCount() == 0))
		{
			const NavMeshBakeSettings bakeSettings = NavMesh::DefaultProjectBakeSettings();
			std::vector<NavMeshTriangle> triangles;
			NavMesh::ExtractSceneGeometry(*this, bakeSettings, triangles);
			if (!triangles.empty())
			{
				auto navMesh = GetOrCreateNavMesh();
				navMesh->BakeFromScene(*this, bakeSettings);
				WLD_CORE_INFO("[navmesh] auto-rebuilt on runtime start ({0} polygon(s))",
					navMesh->GetPolygonCount());
			}
		}
		if (ScriptEngine::IsInitialized())
		{
			ScriptEngine::LoadSystemScripts(*this);
			if (!m_WorldSettings.LevelScript.empty())
				ScriptEngine::LoadLevelScript(*this, m_WorldSettings.LevelScript);
		}
		for (const auto entity : m_Registry.view<RigidBody2DComponent>())
		{
			EnsurePhysicsBody(entity);
		}
		m_Context->RunSceneAttachHooks(*this);
		m_State = SceneState::Running;
		RunStartupSystems();
	}
	void Scene::OnSimulationStart() { OnRuntimeStart(); }
	void Scene::OnRuntimeStop() { StopScene(); }
	void Scene::OnSimulationStop() { StopScene(); }


	void Scene::StopScene()
	{
		AssertOwnerThread();
		if (m_State == SceneState::Stopping) return;
		// Passive asset stages never load system scripts. Unloading them here
		// would also dispose the running scene's shared script scheduler.
		const bool assetPreview = ClothSystem::IsAssetPreview(*this);
		Gameplay::BehaviorTreeSystem::Stop(*this);
		LocalVolumeSystem::Clear(*this);
		ClothSystem::Clear(*this);
		if (m_State == SceneState::Running)
		{
			RunTeardownSystems();
			m_Context->RunSceneDetachHooks(*this);
		}
		m_State = SceneState::Stopping;
		m_StopRequested = false;
		m_Changes.clear();
		if (!assetPreview && ScriptEngine::IsInitialized())
			ScriptEngine::UnloadSystemScripts(*this);
		OnPhysics2DStop();
		OnPhysics3DStop();
		// Destruction callbacks may request further idempotent deletes/removals, but no general work.
		while (m_Registry.view<PendingDestroyTag>().size() != 0 || !m_PendingRemove.empty())
		{
			std::vector<entt::entity> destroys;
			for (const auto entity : m_Registry.view<PendingDestroyTag>())
				destroys.push_back(entity);
			for (const auto entity : destroys) DestroyEntityNow(entity);
			const auto removals = m_PendingRemove;
			for (const auto& [entity, components] : removals)
				for (const auto component : components) RemoveComponentNow(entity, component);
		}
		m_Changes.clear();
		m_StopRequested = false;
		m_State = SceneState::Stopped;
	}

	void Scene::OnViewportResize(uint32_t width, uint32_t height)
	{
		AssertOwnerThread();
		m_ViewportWidth = width;
		m_ViewportHeight = height;
		if (!IsActive())
			for (const auto entity : m_Registry.view<CameraComponent>())
				EnsureCameraView(entity);
		CameraSystem::UpdateAllCameras(m_Registry, width, height);
	}

	void Scene::EnsureCameraView(entt::entity entity)
	{
		if (!m_Registry.valid(entity)) return;
		if (!m_Registry.all_of<CameraComponent>(entity)) return;
		if (!m_Registry.all_of<CameraViewComponent>(entity))
			m_Registry.emplace<CameraViewComponent>(entity);
	}

	const Camera& Scene::GetCameraView(entt::entity entity)
	{
		AssertOwnerThread();
		if (!IsActive())
			EnsureCameraView(entity);
		return CameraSystem::EnsureView(m_Registry, entity, m_ViewportWidth, m_ViewportHeight);
	}

	Entity Scene::GetPrimaryCameraEntity()
	{
		AssertOwnerThread();
		for (const auto entity : m_Registry.view<CameraComponent, TransformComponent>())
			if (!IsPendingDestroy(entity) && !IsPendingRemoval(entity, entt::type_id<CameraComponent>().hash()) &&
				m_Registry.get<CameraComponent>(entity).Primary) return Entity(this, entity);
		return {};
	}

	bool Scene::IsEntityInActiveDataLayers(entt::entity entity) const
	{
		const auto* level = m_Registry.try_get<LevelEntityComponent>(entity);
		if (!level || level->DataLayerMask == 0)
			return true;
		return (level->DataLayerMask & m_ActiveDataLayers) != 0;
	}

	void Scene::DuplicateEntity(Entity entity)
	{
		AssertStructuralWrite();
		if (!entity.IsValid() || entity.GetScene() != this || IsPendingDestroy(entity)) return;
		if (IsActive() && (entity.HasComponent<RigidBody2DComponent>() || entity.HasComponent<BoxCollider2DComponent>() || entity.HasComponent<CircleCollider2DComponent>()))
			throw std::logic_error("Duplicating physics components requires a stopped scene");
		const std::string name = entity.HasComponent<TagComponent>()
			? StringPool::Get().NameOf(entity.GetComponent<TagComponent>().Tag) : std::string("Empty Entity");
		Entity copy = Entity::CreateEntity(this, name);
		if (entity.HasComponent<TransformComponent>()) copy.AddComponent<TransformComponent>(entity.GetComponent<TransformComponent>());
		for (const Schema::TypeSchema* schema : m_Context->Schemas().List(Schema::TypeCategory::Component))
		{
			if (!schema || !schema->Storage || !schema->Storage->Copy) continue;
			if (entity.HasComponent(schema->Storage->ComponentId))
				schema->Storage->Copy(static_cast<void*>(&copy), static_cast<void*>(&entity));
		}
	}

	void Scene::CopyScene(Ref<Scene>& other, Ref<Scene>& newScene)
	{
		if (!other || !newScene || other == newScene) throw std::logic_error("Scene clone requires distinct source and destination scenes");
		other->AssertOwnerThread();
		newScene->AssertStructuralWrite();
		if (newScene->IsActive()) throw std::logic_error("Scene clone destination must be stopped");
		newScene->m_ViewportHeight = other->m_ViewportHeight;
		newScene->m_ViewportWidth = other->m_ViewportWidth;
		std::unordered_map<UUID, entt::entity> entityMap;
		for (const auto entity : other->m_Registry.view<UUIDComponent>())
		{
			const auto id = other->m_Registry.get<UUIDComponent>(entity).ID;
			const auto* tag = other->m_Registry.try_get<TagComponent>(entity);
			entityMap[id] = Entity::CreateEntity(newScene.get(),
				tag ? StringPool::Get().NameOf(tag->Tag) : std::string("Empty Entity"), id);
			MaterialSlotStorage::CopyTemplate(Entity(newScene.get(), entityMap[id]), Entity(other.get(), entity));
		}
		for (const Schema::TypeSchema* schema : other->m_Context->Schemas().List(Schema::TypeCategory::Component))
		{
			if (!schema || !schema->Storage || !schema->Storage->CopyAll) continue;
			schema->Storage->CopyAll(static_cast<void*>(&newScene->m_Registry), static_cast<void*>(&other->m_Registry), static_cast<const void*>(&entityMap));
		}
		newScene->m_PrefabInstances.clear();
		for (const Gameplay::PrefabInstanceRecord& source : other->m_PrefabInstances)
		{
			const auto* sourceIdentity = other->m_Registry.try_get<UUIDComponent>(source.Root);
			if (!sourceIdentity)
				continue;
			const auto rootIt = entityMap.find(sourceIdentity->ID);
			if (rootIt == entityMap.end())
				continue;
			Gameplay::PrefabInstanceRecord& record =
				newScene->AddPrefabInstance(source.PrefabPath, rootIt->second);
			record.Version = source.Version;
			record.SparsePlacement = source.SparsePlacement;
			record.EntityMapping = source.EntityMapping;
			record.PropertyOverrides = source.PropertyOverrides;
			record.StructuralOverrides = source.StructuralOverrides;
			for (const auto& [handle, fields] : source.Overrides)
			{
				const auto* identity = other->m_Registry.try_get<UUIDComponent>(static_cast<entt::entity>(handle));
				if (!identity)
					continue;
				const auto entityIt = entityMap.find(identity->ID);
				if (entityIt == entityMap.end())
					continue;
				record.Overrides[static_cast<uint32_t>(entityIt->second)] = fields;
			}
		}
		newScene->m_WorldSettings = other->m_WorldSettings;
		// Play and Simulate must see the same enabled layers as their source.
		// Otherwise hidden test rigs can contact the visible character on the first tick.
		newScene->m_ActiveDataLayers = other->m_ActiveDataLayers;
		newScene->m_NavMesh = other->m_NavMesh;
		newScene->m_ScenePath = other->m_ScenePath;
	}

		static bool OnPhysics2DPreSolve(b2ShapeId shapeIdA, b2ShapeId shapeIdB, b2Vec2 point, b2Vec2 normal, void* context)
		{
			(void)point;
			Scene* scene = static_cast<Scene*>(context);
			if (!scene) return true;
			entt::entity entityA = Physics::UnpackEntityUserData(b2Shape_GetUserData(shapeIdA));
			entt::entity entityB = Physics::UnpackEntityUserData(b2Shape_GetUserData(shapeIdB));

			const Scene* constScene = scene;
			const auto& reg = constScene->GetRegistry();
			auto checkEffector = [&](entt::entity platformEnt, entt::entity otherEnt, b2ShapeId platformShape, b2ShapeId otherShape, const glm::vec2& normFromPlat) -> bool
			{
				if (!reg.valid(platformEnt)) return true;
				const auto* effector = reg.try_get<PlatformEffector2DComponent>(platformEnt);
				if (!effector || !effector->OneWay) return true;

				if (scene->IsPlatformDropThroughActive(platformEnt, otherEnt))
					return false;

				const auto* transform = reg.try_get<TransformComponent>(platformEnt);
				const float rotZ = transform ? transform->GetEulerAngles().z : 0.0f;

				const b2BodyId bodyPlat = b2Shape_GetBody(platformShape);
				const b2BodyId bodyOther = b2Shape_GetBody(otherShape);
				const b2Vec2 vP = b2Body_IsValid(bodyPlat) ? b2Body_GetLinearVelocity(bodyPlat) : b2Vec2{ 0.0f, 0.0f };
				const b2Vec2 vO = b2Body_IsValid(bodyOther) ? b2Body_GetLinearVelocity(bodyOther) : b2Vec2{ 0.0f, 0.0f };
				const glm::vec2 relVel { vO.x - vP.x, vO.y - vP.y };

				return Physics2D::EvaluatePlatformEffector(effector->SurfaceArc, effector->RotationalOffset, rotZ, normFromPlat, relVel);
			};

			const glm::vec2 normAtoB { normal.x, normal.y };
			if (!checkEffector(entityA, entityB, shapeIdA, shapeIdB, normAtoB))
				return false;
			if (!checkEffector(entityB, entityA, shapeIdB, shapeIdA, -normAtoB))
				return false;

			return true;
		}

	void Scene::OnPhysics2DStart()
	{
		if (b2World_IsValid(m_PhysicsWorldId)) return;
		b2WorldDef worldDef = b2DefaultWorldDef();
		worldDef.gravity = { 0.0f, -9.8f };
		worldDef.restitutionThreshold = 0.5f;
		m_PhysicsWorldId = b2CreateWorld(&worldDef);
		b2World_SetPreSolveCallback(m_PhysicsWorldId, OnPhysics2DPreSolve, this);
		m_PhysicsBodies2D.clear();
		m_PhysicsJoints2D.clear();
		m_PhysicsFilter2D.clear();
		for (const auto entity : m_Registry.view<RigidBody2DComponent>())
		{
			BuildRuntimeBody(m_PhysicsWorldId, m_Registry, m_PhysicsBodies2D, m_PhysicsFilter2D, entity);
		}
		for (const auto entity : m_Registry.view<TilemapComponent>())
		{
			if (!m_Registry.all_of<RigidBody2DComponent>(entity))
				BuildRuntimeBody(m_PhysicsWorldId, m_Registry, m_PhysicsBodies2D, m_PhysicsFilter2D, entity);
		}
		for (const auto entity : m_Registry.view<PolygonCollider2DComponent>())
		{
			if (!m_Registry.all_of<RigidBody2DComponent>(entity))
				BuildRuntimeBody(m_PhysicsWorldId, m_Registry, m_PhysicsBodies2D, m_PhysicsFilter2D, entity);
		}
		for (const auto entity : m_Registry.view<ChainCollider2DComponent>())
		{
			if (!m_Registry.all_of<RigidBody2DComponent>(entity))
				BuildRuntimeBody(m_PhysicsWorldId, m_Registry, m_PhysicsBodies2D, m_PhysicsFilter2D, entity);
		}
		for (const auto entity : m_Registry.view<CompositeCollider2DComponent>())
		{
			if (!m_Registry.all_of<RigidBody2DComponent>(entity))
				BuildRuntimeBody(m_PhysicsWorldId, m_Registry, m_PhysicsBodies2D, m_PhysicsFilter2D, entity);
		}
	}

	// Advance the 2D physics world by one fixed step. Interpolation history is captured first,
	// then body filters are synchronized, the world steps, and Box2D facts are harvested into the
	// pending event queues.
	void Scene::OnUpdatePhysics2D(Timestep ts)
	{
		if (!b2World_IsValid(m_PhysicsWorldId)) return;
		RecordPhysicsInterpolationState();
		for (const auto entity : m_Registry.view<RigidBody2DComponent>())
			SyncBodyFilter2D(entity);
		const float dt = ts.GetSeconds();
		for (auto it = m_PlatformDropThroughs.begin(); it != m_PlatformDropThroughs.end(); )
		{
			it->RemainingTime -= dt;
			if (it->RemainingTime <= 0.0f || !m_Registry.valid(it->Target))
				it = m_PlatformDropThroughs.erase(it);
			else
				++it;
		}
		b2World_Step(m_PhysicsWorldId, ts.GetSeconds(), 4);
		HarvestPhysics2DEvents(m_PhysicsWorldId, m_Registry, m_PhysicsBodies2D, m_ContactEvents, m_TriggerEvents, m_SensorOverlaps2D);
		// Phase 11: Apply 2D Area & Buoyancy Effectors across active sensor overlaps
		for (const uint64_t pair : m_SensorOverlaps2D)
		{
			const entt::entity entA = static_cast<entt::entity>(pair >> 32);
			const entt::entity entB = static_cast<entt::entity>(pair & 0xFFFFFFFF);
			if (!m_Registry.valid(entA) || !m_Registry.valid(entB)) continue;

			auto applyEffectorPair = [&](entt::entity sensorEnt, entt::entity targetEnt)
			{
				const b2BodyId targetBody = FindBody2D(m_PhysicsBodies2D, targetEnt);
				if (!b2Body_IsValid(targetBody) || b2Body_GetType(targetBody) != b2_dynamicBody) return;

				const auto* sTr = m_Registry.try_get<TransformComponent>(sensorEnt);
				if (!sTr) return;

				if (const auto* area = m_Registry.try_get<AreaEffector2DComponent>(sensorEnt))
				{
					if (area->Enabled && area->ForceMagnitude > 0.0f)
					{
						const b2Vec2 bPos = b2Body_GetPosition(targetBody);
						glm::vec2 forceDir = area->ForceDirection;
						if (area->ForceMode == 0)
						{
							if (!area->UseGlobalCoordinates)
							{
								const float rotZ = sTr->GetEulerAngles().z;
								forceDir = {
									area->ForceDirection.x * std::cos(rotZ) - area->ForceDirection.y * std::sin(rotZ),
									area->ForceDirection.x * std::sin(rotZ) + area->ForceDirection.y * std::cos(rotZ)
								};
							}
							if (glm::length(forceDir) > 1e-4f)
								forceDir = glm::normalize(forceDir);
						}
						else if (area->ForceMode == 1)
						{
							const glm::vec2 toCenter(sTr->Location.x - bPos.x, sTr->Location.y - bPos.y);
							const float d = glm::length(toCenter);
							forceDir = d > 1e-4f ? (toCenter / d) : glm::vec2(0.0f);
						}
						else if (area->ForceMode == 2)
						{
							const glm::vec2 fromCenter(bPos.x - sTr->Location.x, bPos.y - sTr->Location.y);
							const float d = glm::length(fromCenter);
							forceDir = d > 1e-4f ? (fromCenter / d) : glm::vec2(0.0f);
						}

						float forceMag = area->ForceMagnitude;
						const float mass = b2Body_GetMass(targetBody);
						if (area->AffectsInertia) forceMag *= mass;
						glm::vec2 totalForce = forceDir * forceMag;

						if (area->LinearDrag > 0.0f)
						{
							const b2Vec2 v = b2Body_GetLinearVelocity(targetBody);
							totalForce.x -= v.x * area->LinearDrag * mass;
							totalForce.y -= v.y * area->LinearDrag * mass;
						}
						b2Body_ApplyForceToCenter(targetBody, { totalForce.x, totalForce.y }, true);

						if (area->AngularDrag > 0.0f)
						{
							const float w = b2Body_GetAngularVelocity(targetBody);
							const float I = b2Body_GetRotationalInertia(targetBody);
							b2Body_ApplyTorque(targetBody, -w * area->AngularDrag * I, true);
						}
					}
				}

				if (const auto* buoy = m_Registry.try_get<BuoyancyEffector2DComponent>(sensorEnt))
				{
					if (buoy->Enabled)
					{
						const b2Vec2 bPos = b2Body_GetPosition(targetBody);
						const float waterSurfaceY = sTr->Location.y + buoy->SurfaceLevel;
						if (bPos.y < waterSurfaceY)
						{
							const float depth = waterSurfaceY - bPos.y;
							const float submerged = std::clamp(depth / 1.0f, 0.0f, 1.0f);
							const float mass = b2Body_GetMass(targetBody);
							const b2Vec2 grav = b2World_GetGravity(m_PhysicsWorldId);
							const float buoyantForceY = -grav.y * buoy->Density * mass * submerged;
							const b2Vec2 v = b2Body_GetLinearVelocity(targetBody);
							const b2Vec2 relV = { v.x - buoy->FlowVelocity.x, v.y - buoy->FlowVelocity.y };
							const float dragX = -relV.x * buoy->LinearDrag * mass * submerged;
							const float dragY = -relV.y * buoy->LinearDrag * mass * submerged;
							b2Body_ApplyForceToCenter(targetBody, { dragX, buoyantForceY + dragY }, true);
							if (buoy->AngularDrag > 0.0f)
							{
								const float w = b2Body_GetAngularVelocity(targetBody);
								const float I = b2Body_GetRotationalInertia(targetBody);
								b2Body_ApplyTorque(targetBody, -w * buoy->AngularDrag * I * submerged, true);
							}
						}
					}
				}
			};

			applyEffectorPair(entA, entB);
			applyEffectorPair(entB, entA);
		}
		for (const auto entity : m_Registry.view<RigidBody2DComponent>())
		{
			if (IsPendingDestroy(entity) || IsPendingRemoval(entity, entt::type_id<RigidBody2DComponent>().hash())) continue;
			const b2BodyId bodyId = FindBody2D(m_PhysicsBodies2D, entity);
			auto* transform = m_Registry.try_get<TransformComponent>(entity);
			if (!transform || !b2Body_IsValid(bodyId))
			{
				Report("[Physics] Skipping invalid body or missing Transform entity=" + std::to_string(static_cast<uint32_t>(entity)));
				continue;
			}
			const b2Transform body = b2Body_GetTransform(bodyId);
			transform->Location.x = body.p.x;
			transform->Location.y = body.p.y;
			transform->Rotation = glm::angleAxis(b2Rot_GetAngle(body.q), glm::vec3(0.0f, 0.0f, 1.0f));
			transform->Flags |= (TransformFlags::DirtyLocal | TransformFlags::DirtyWorld);
		}
	}

	void Scene::OnPhysics2DStop()
	{
		m_PhysicsJoints2D.clear();
		if (b2World_IsValid(m_PhysicsWorldId)) b2DestroyWorld(m_PhysicsWorldId);
		m_PhysicsWorldId = b2_nullWorldId;
		m_SensorOverlaps2D.clear();
		m_PlatformDropThroughs.clear();
		m_PhysicsBodies2D.clear();
		m_PhysicsFilter2D.clear();
	}

	bool Scene::SyncPhysics3DTransform(entt::entity entity, const glm::vec3& location, const glm::quat& rotation)
	{
		AssertOwnerThread();
		if (!m_Registry.valid(entity)) return false;
		if (IsPendingDestroy(entity) || IsPendingRemoval(entity, entt::type_id<RigidBody3DComponent>().hash())) return false;
		auto* transform = m_Registry.try_get<TransformComponent>(entity);
		if (!transform) return false;
		const bool locationChanged = glm::distance(transform->Location, location) > 1e-4f;
		const bool rotationChanged = std::fabs(glm::dot(transform->Rotation, rotation)) < 1.0f - 1e-4f;
		if (!locationChanged && !rotationChanged) return false;
		transform->Location = location;
		transform->Rotation = rotation;
		transform->Flags |= (TransformFlags::DirtyLocal | TransformFlags::DirtyWorld);
		return true;
	}

	void Scene::OnPhysics3DStart()
	{
		if (m_Physics3D) return;
		auto world = std::make_unique<Physics3DWorld>();
		world->SetContactCallback([this](const Physics::ContactEvent& event) { EnqueueContactEvent(event); });
		world->SetTriggerCallback([this](const Physics::TriggerEvent& event) { EnqueueTriggerEvent(event); });
		world->Start(*this);
		m_Physics3D = std::move(world);
	}

	void Scene::OnUpdatePhysics3D(Timestep ts)
	{
		if (!m_Physics3D) return;
		RecordPhysicsInterpolationState();
		m_Physics3D->RefreshAllBodyFilters();
		m_Physics3D->Step(ts.GetSeconds());
		m_Physics3D->SyncTransforms();
	}

	void Scene::OnPhysics3DStop()
	{
		if (!m_Physics3D) return;
		m_Physics3D->Stop();
		m_Physics3D.reset();
	}

	uint64_t Scene::AddComponentObserver(entt::id_type componentId, std::function<void(Entity)> onAdd, std::function<void(Entity)> onRemove)
	{
		AssertOwnerThread();
		const uint64_t id = ++m_NextObserverId;
		m_ComponentObservers.push_back({ id, componentId, std::move(onAdd), std::move(onRemove) });
		return id;
	}

	void Scene::RemoveComponentObserver(uint64_t observerId)
	{
		AssertOwnerThread();
		auto it = std::remove_if(m_ComponentObservers.begin(), m_ComponentObservers.end(),
			[observerId](const ComponentObserverEntry& entry) {
				return entry.Id == observerId;
			});
		m_ComponentObservers.erase(it, m_ComponentObservers.end());
	}

	void Scene::NotifyComponentAdded(Entity entity, entt::id_type componentId)
	{
		AssertOwnerThread();
		if (componentId == entt::type_id<CameraComponent>().hash())
			EnsureCameraView(static_cast<entt::entity>(entity));
		std::vector<std::function<void(Entity)>> callbacks;
		callbacks.reserve(m_ComponentObservers.size());
		for (const auto& observer : m_ComponentObservers)
		{
			if (observer.ComponentId == componentId && observer.OnAdd)
				callbacks.push_back(observer.OnAdd);
		}
		for (const auto& cb : callbacks)
		{
			cb(entity);
		}
	}

	void Scene::NotifyComponentRemoved(Entity entity, entt::id_type componentId)
	{
		AssertOwnerThread();
		std::vector<std::function<void(Entity)>> callbacks;
		callbacks.reserve(m_ComponentObservers.size());
		for (const auto& observer : m_ComponentObservers)
		{
			if (observer.ComponentId == componentId && observer.OnRemove)
				callbacks.push_back(observer.OnRemove);
		}
		for (const auto& cb : callbacks)
		{
			cb(entity);
		}
	}

	std::shared_ptr<NavMesh> Scene::GetOrCreateNavMesh()
	{
		if (!m_NavMesh)
			m_NavMesh = std::make_shared<NavMesh>();
		return m_NavMesh;
	}

	void Scene::SetScenePath(const std::string& path)
	{
		m_ScenePath = path;
		TryAutoLoadNavMesh();
	}

	void Scene::TryAutoLoadNavMesh()
	{
		if (m_NavMesh && m_NavMesh->GetPolygonCount() > 0)
			return;

		if (!m_ScenePath.empty())
		{
			std::filesystem::path p(m_ScenePath);
			auto candidate1 = p;
			candidate1.replace_extension(".wnavmesh");
			std::error_code ec;
			if (std::filesystem::exists(candidate1, ec) && !std::filesystem::is_directory(candidate1, ec))
			{
				if (GetOrCreateNavMesh()->LoadFromFile(candidate1.string()))
					return;
			}

			auto candidate2 = p.parent_path() / (p.stem().string() + ".wnavmesh");
			if (std::filesystem::exists(candidate2, ec) && !std::filesystem::is_directory(candidate2, ec))
			{
				if (GetOrCreateNavMesh()->LoadFromFile(candidate2.string()))
					return;
			}
		}
	}

	bool Scene::SaveNavMesh(const std::string& path) const
	{
		if (!m_NavMesh)
			return false;
		std::string targetPath = path;
		if (targetPath.empty())
		{
			if (m_ScenePath.empty())
				return false;
			std::filesystem::path p(m_ScenePath);
			p.replace_extension(".wnavmesh");
			targetPath = p.string();
		}
		return m_NavMesh->SaveToFile(targetPath);
	}

	bool Scene::LoadNavMesh(const std::string& path)
	{
		if (path.empty())
		{
			TryAutoLoadNavMesh();
			return m_NavMesh && m_NavMesh->GetPolygonCount() > 0;
		}
		return GetOrCreateNavMesh()->LoadFromFile(path);
	}
}


