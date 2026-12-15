#include "wldpch.h"
#include "World/Core/StringPool.h"
#include "World/Physics/Physics3D.h"
#include "World/Physics/ClothSolver.h"
#include "World/Physics/ConvexDecomposition.h"

#include "World/Asset/WModelIO.h"
#include "World/Core/Log.h"
#include "World/Core/Thread/JobSystem.h"
#include "World/Environment/WaterSimulation.h"
#include "World/Physics/PhysicsEvents.h"
#include "World/Physics/PhysicsJobSystem.h"
#include "World/Physics/PhysicsSettings.h"
#include "World/Scene/Components.h"
#include "World/Scene/Entity.h"
#include "World/Scene/Scene.h"
#include "World/Terrain/Terrain.h"
#include "World/Terrain/TerrainRenderer.h"

#include <Jolt/Jolt.h>
#include <Jolt/RegisterTypes.h>
#include <Jolt/Core/Factory.h>
#include <Jolt/Core/JobSystemSingleThreaded.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Geometry/IndexedTriangle.h>
#include <Jolt/Math/Float3.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Body/BodyFilter.h>
#include <Jolt/Physics/Body/BodyInterface.h>
#include <Jolt/Physics/Body/BodyLock.h>
#include <Jolt/Physics/Body/BodyLockMulti.h>
#include <Jolt/Physics/Body/MotionQuality.h>
#include <Jolt/Physics/Collision/BroadPhase/BroadPhaseLayer.h>
#include <Jolt/Physics/Collision/BroadPhase/BroadPhaseQuery.h>
#include <Jolt/Physics/Collision/TransformedShape.h>
#include <Jolt/Physics/Collision/CastResult.h>
#include <Jolt/Physics/Collision/CollideShape.h>
#include <Jolt/Physics/Collision/CollisionCollectorImpl.h>
#include <Jolt/Physics/Collision/CollisionGroup.h>
#include <Jolt/Physics/Collision/ContactListener.h>
#include <Jolt/Physics/Collision/GroupFilterTable.h>
#include <Jolt/Physics/Collision/NarrowPhaseQuery.h>
#include <Jolt/Physics/Collision/ObjectLayer.h>
#include <Jolt/Physics/Collision/RayCast.h>
#include <Jolt/Physics/Collision/ShapeCast.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/ConvexHullShape.h>
#include <Jolt/Physics/Collision/Shape/HeightFieldShape.h>
#include <Jolt/Physics/Collision/Shape/MeshShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Physics/Collision/Shape/StaticCompoundShape.h>
#include <Jolt/Physics/Constraints/ConeConstraint.h>
#include <Jolt/Physics/Constraints/Constraint.h>
#include <Jolt/Physics/Constraints/DistanceConstraint.h>
#include <Jolt/Physics/Constraints/FixedConstraint.h>
#include <Jolt/Physics/Constraints/HingeConstraint.h>
#include <Jolt/Physics/Constraints/MotorSettings.h>
#include <Jolt/Physics/Constraints/SixDOFConstraint.h>
#include <Jolt/Physics/Constraints/SliderConstraint.h>
#include <Jolt/Physics/Constraints/SwingTwistConstraint.h>
#include <Jolt/Physics/Constraints/TwoBodyConstraint.h>
#include <Jolt/Physics/PhysicsSystem.h>
#include <Jolt/Physics/SoftBody/SoftBodyCreationSettings.h>
#include <Jolt/Physics/SoftBody/SoftBodyMotionProperties.h>
#include <Jolt/Physics/SoftBody/SoftBodySharedSettings.h>

#include <algorithm>
#include <array>
#include <thread>
#include <cmath>
#include <cstdint>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace World
{
	namespace
	{
		// High-throughput AAA capacities (upgraded from 4096 bodies / 2048 contacts)
		constexpr JPH::uint kBroadPhaseLayerCount = 8;
		constexpr JPH::uint kMaxBodies = Physics3DWorld::kDefaultMaxBodies;
		constexpr JPH::uint kMaxBodyPairs = Physics3DWorld::kDefaultMaxBodyPairs;
		constexpr JPH::uint kMaxContactConstraints = Physics3DWorld::kDefaultMaxContactConstraints;
		constexpr JPH::uint kTempAllocatorBytes = 32u * 1024u * 1024u;
		constexpr JPH::uint kMaxJobs = PhysicsJobSystem::kDefaultMaxJobs;
		constexpr uint32_t kMaxPhysicsBarriers = 16;

		constexpr float kLocationEpsilon = 1e-4f;
		constexpr float kRotationEpsilon = 1e-4f;
		constexpr int kDebugCircleSegments = 24;

		std::string EntityLabel(entt::entity entity)
		{
			return std::to_string(static_cast<uint32_t>(entity));
		}

		entt::entity EntityFromBodyUserData(const JPH::Body& body)
		{
			return static_cast<entt::entity>(static_cast<uint32_t>(body.GetUserData()));
		}

		int s_JoltRuntimeUsers = 0;

		void AcquireJoltRuntime()
		{
			if (s_JoltRuntimeUsers++ != 0) return;
			JPH::RegisterDefaultAllocator();
			JPH::Factory::sInstance = new JPH::Factory();
			JPH::RegisterTypes();
		}

		void ReleaseJoltRuntime()
		{
			if (s_JoltRuntimeUsers == 0) return;
			if (--s_JoltRuntimeUsers != 0) return;
			JPH::UnregisterTypes();
			delete JPH::Factory::sInstance;
			JPH::Factory::sInstance = nullptr;
		}

		JPH::RVec3 ToJoltPosition(const glm::vec3& value)
		{
			return JPH::RVec3(value.x, value.y, value.z);
		}

		JPH::Vec3 ToJoltVec3(const glm::vec3& value)
		{
			return JPH::Vec3(value.x, value.y, value.z);
		}

		JPH::Quat ToJoltQuat(const glm::quat& value)
		{
			const float lengthSq = glm::dot(value, value);
			if (!(lengthSq > 0.0f) || !std::isfinite(lengthSq))
				return JPH::Quat::sIdentity();
			const glm::quat normalized = glm::normalize(value);
			return JPH::Quat(normalized.x, normalized.y, normalized.z, normalized.w);
		}

		glm::vec3 ToGlm(const JPH::RVec3& value)
		{
			return glm::vec3(static_cast<float>(value.GetX()),
				static_cast<float>(value.GetY()),
				static_cast<float>(value.GetZ()));
		}

		glm::vec3 ToGlmVec3(const JPH::Vec3& value)
		{
			return glm::vec3(value.GetX(), value.GetY(), value.GetZ());
		}

		glm::quat ToGlmQuat(const JPH::Quat& value)
		{
			return glm::normalize(glm::quat(value.GetW(), value.GetX(), value.GetY(), value.GetZ()));
		}

		JPH::EMotionType ToJoltMotionType(RigidBody3DComponent::MotionType type)
		{
			switch (type)
			{
			case RigidBody3DComponent::MotionType::Static: return JPH::EMotionType::Static;
			case RigidBody3DComponent::MotionType::Kinematic: return JPH::EMotionType::Kinematic;
			case RigidBody3DComponent::MotionType::Dynamic: return JPH::EMotionType::Dynamic;
			}
			return JPH::EMotionType::Static;
		}

		bool IsFiniteVec3(const glm::vec3& value)
		{
			return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
		}

		float MaxComponent(const glm::vec3& value)
		{
			return std::max(value.x, std::max(value.y, value.z));
		}

		glm::vec3 PerpendicularAxis(const glm::vec3& axis)
		{
			const glm::vec3 reference = std::fabs(axis.x) < 0.9f
				? glm::vec3(1.0f, 0.0f, 0.0f)
				: glm::vec3(0.0f, 1.0f, 0.0f);
			return glm::normalize(glm::cross(axis, reference));
		}

		bool HasAny2DPhysics(const entt::registry& registry, entt::entity entity)
		{
			return registry.any_of<RigidBody2DComponent, BoxCollider2DComponent,
				CircleCollider2DComponent, CapsuleCollider2DComponent, PolygonCollider2DComponent,
				ChainCollider2DComponent, CompositeCollider2DComponent>(entity);
		}

		bool HasAny3DPhysics(const entt::registry& registry, entt::entity entity)
		{
			return registry.any_of<RigidBody3DComponent, BoxCollider3DComponent,
				SphereCollider3DComponent, CapsuleCollider3DComponent, MeshCollider3DComponent,
				ConvexCollider3DComponent>(entity);
		}

		bool HasAny3DCollider(const entt::registry& registry, entt::entity entity)
		{
			return registry.any_of<BoxCollider3DComponent, SphereCollider3DComponent,
				CapsuleCollider3DComponent, MeshCollider3DComponent, ConvexCollider3DComponent>(entity);
		}

		void ValidatePositiveScale(entt::entity entity, const TransformComponent& transform)
		{
			const glm::vec3 scale = glm::abs(transform.Scale);
			if (!IsFiniteVec3(scale) || scale.x <= 0.0f || scale.y <= 0.0f || scale.z <= 0.0f)
				throw std::logic_error("[Physics3D] entity " + EntityLabel(entity) +
					" has non-positive or non-finite TransformComponent.Scale");
		}

		void ValidateBoxCollider(const entt::registry& registry, entt::entity entity)
		{
			const auto* box = registry.try_get<BoxCollider3DComponent>(entity);
			if (!box) return;
			if (!IsFiniteVec3(box->HalfExtents) ||
				box->HalfExtents.x <= 0.0f || box->HalfExtents.y <= 0.0f || box->HalfExtents.z <= 0.0f)
				throw std::logic_error("[Physics3D] entity " + EntityLabel(entity) +
					" BoxCollider3D HalfExtents must be positive and finite");
		}

		void ValidateSphereCollider(const entt::registry& registry, entt::entity entity)
		{
			const auto* sphere = registry.try_get<SphereCollider3DComponent>(entity);
			if (!sphere) return;
			if (!std::isfinite(sphere->Radius) || sphere->Radius <= 0.0f)
				throw std::logic_error("[Physics3D] entity " + EntityLabel(entity) +
					" SphereCollider3D Radius must be positive and finite");
		}

		void ValidateCapsuleCollider(const entt::registry& registry, entt::entity entity)
		{
			const auto* capsule = registry.try_get<CapsuleCollider3DComponent>(entity);
			if (!capsule) return;
			if (!std::isfinite(capsule->Radius) || capsule->Radius <= 0.0f)
				throw std::logic_error("[Physics3D] entity " + EntityLabel(entity) +
					" CapsuleCollider3D Radius must be positive and finite");
			if (!std::isfinite(capsule->HalfHeight) || capsule->HalfHeight < 0.0f)
				throw std::logic_error("[Physics3D] entity " + EntityLabel(entity) +
					" CapsuleCollider3D HalfHeight must be non-negative and finite");
		}

		void ValidateConvexCollider(const entt::registry& registry, entt::entity entity)
		{
			const auto* convex = registry.try_get<ConvexCollider3DComponent>(entity);
			if (!convex) return;
			if (convex->HullCount == 0 || convex->HullCount > 64)
				throw std::logic_error("[Physics3D] entity " + EntityLabel(entity) +
					" ConvexCollider3D HullCount must be between 1 and 64");
			if (convex->MaxVerticesPerHull < 8 || convex->MaxVerticesPerHull > 256)
				throw std::logic_error("[Physics3D] entity " + EntityLabel(entity) +
					" ConvexCollider3D MaxVerticesPerHull must be between 8 and 256");
			if (!std::isfinite(convex->ConcavityThreshold) || convex->ConcavityThreshold < 0.001f || convex->ConcavityThreshold > 10.0f)
				throw std::logic_error("[Physics3D] entity " + EntityLabel(entity) +
					" ConvexCollider3D ConcavityThreshold must be positive and finite");
		}

		PathId ResolveConvexColliderMesh(const entt::registry& registry, entt::entity entity, const ConvexCollider3DComponent& collider)
		{
			if (collider.MeshSource.HasPath()) return collider.MeshSource.Path;
			if (const auto* renderer = registry.try_get<MeshRendererComponent>(entity))
				if (renderer->Mesh.HasPath()) return renderer->Mesh.Path;
			return {};
		}

		PathId ResolveMeshColliderMesh(const entt::registry& registry, entt::entity entity, const MeshCollider3DComponent& collider)
		{
			if (collider.Mesh.HasPath()) return collider.Mesh.Path;
			if (const auto* renderer = registry.try_get<MeshRendererComponent>(entity))
				if (renderer->Mesh.HasPath()) return renderer->Mesh.Path;
			return {};
		}

		void AppendColliderShapes(const entt::registry& registry, entt::entity entity, const TransformComponent& transform,
			std::vector<std::pair<glm::vec3, JPH::RefConst<JPH::ShapeSettings>>>& outShapes)
		{
			const glm::vec3 scale = glm::abs(transform.Scale);

			if (const auto* box = registry.try_get<BoxCollider3DComponent>(entity))
			{
				const glm::vec3 halfExtents = glm::abs(box->HalfExtents) * scale;
				outShapes.emplace_back(box->Offset,
					JPH::RefConst<JPH::ShapeSettings>(new JPH::BoxShapeSettings(ToJoltVec3(halfExtents))));
			}
			if (const auto* sphere = registry.try_get<SphereCollider3DComponent>(entity))
			{
				outShapes.emplace_back(sphere->Offset,
					JPH::RefConst<JPH::ShapeSettings>(new JPH::SphereShapeSettings(sphere->Radius * MaxComponent(scale))));
			}
			if (const auto* capsule = registry.try_get<CapsuleCollider3DComponent>(entity))
			{
				const float uniformScale = MaxComponent(scale);
				outShapes.emplace_back(capsule->Offset,
					JPH::RefConst<JPH::ShapeSettings>(new JPH::CapsuleShapeSettings(capsule->HalfHeight * uniformScale, capsule->Radius * uniformScale)));
			}
			if (const auto* mesh = registry.try_get<MeshCollider3DComponent>(entity))
			{
				const std::string path = StringPool::Get().PathOf(ResolveMeshColliderMesh(registry, entity, *mesh));
				if (path.empty())
					throw std::logic_error("[Physics3D] entity " + EntityLabel(entity) +
						" MeshCollider3D has no mesh: set Mesh or add a MeshRendererComponent with a .wmodel asset");

				Asset::WModelData model;
				std::string error;
				if (!Asset::WModelIO::ReadFile(path, model, &error))
					throw std::logic_error("[Physics3D] entity " + EntityLabel(entity) +
						" MeshCollider3D failed to read '" + path + "': " + error);

				if (mesh->Mode == MeshCollider3DComponent::ColliderMode::ConvexHull)
				{
					if (model.Vertices.size() < 4)
						throw std::logic_error("[Physics3D] entity " + EntityLabel(entity) +
							" MeshCollider3D convex hull needs at least 4 vertices ('" + path + "')");
					std::vector<JPH::Vec3> points;
					const size_t maxPoints = static_cast<size_t>(JPH::ConvexHullShape::cMaxPointsInHull);
					const size_t stride = std::max<size_t>(1u, (model.Vertices.size() + maxPoints - 1) / maxPoints);
					points.reserve(model.Vertices.size() / stride + 1);
					for (size_t index = 0; index < model.Vertices.size(); index += stride)
						points.push_back(ToJoltVec3(model.Vertices[index].Position * scale));
					if (stride > 1)
						WLD_CORE_WARN("[Physics3D] entity {0} convex hull '{1}' has {2} vertices; sampled every {3} to fit the 256 point limit",
							EntityLabel(entity), path, model.Vertices.size(), stride);
					outShapes.emplace_back(glm::vec3(0.0f),
						JPH::RefConst<JPH::ShapeSettings>(new JPH::ConvexHullShapeSettings(points.data(), static_cast<int>(points.size()))));
				}
				else
				{
					JPH::VertexList vertices;
					vertices.reserve(model.Vertices.size());
					for (const Asset::WModelVertex& vertex : model.Vertices)
					{
						const glm::vec3 position = vertex.Position * scale;
						vertices.push_back(JPH::Float3(position.x, position.y, position.z));
					}
					JPH::IndexedTriangleList triangles;
					triangles.reserve(model.Indices.size() / 3);
					for (size_t index = 0; index + 2 < model.Indices.size(); index += 3)
						triangles.push_back(JPH::IndexedTriangle(model.Indices[index], model.Indices[index + 1], model.Indices[index + 2], 0));
					if (triangles.empty())
						throw std::logic_error("[Physics3D] entity " + EntityLabel(entity) +
							" MeshCollider3D StaticTriangles has no triangles ('" + path + "')");
					outShapes.emplace_back(glm::vec3(0.0f), JPH::RefConst<JPH::ShapeSettings>(new JPH::MeshShapeSettings(vertices, triangles)));
				}
			}
			if (const auto* convex = registry.try_get<ConvexCollider3DComponent>(entity))
			{
				const std::string path = StringPool::Get().PathOf(ResolveConvexColliderMesh(registry, entity, *convex));
				if (path.empty())
					throw std::logic_error("[Physics3D] entity " + EntityLabel(entity) +
						" ConvexCollider3D has no mesh: set MeshSource or add a MeshRendererComponent with a .wmodel asset");

				Asset::WModelData model;
				std::string error;
				if (!Asset::WModelIO::ReadFile(path, model, &error))
					throw std::logic_error("[Physics3D] entity " + EntityLabel(entity) +
						" ConvexCollider3D failed to read '" + path + "': " + error);

				if (model.Vertices.empty())
					throw std::logic_error("[Physics3D] entity " + EntityLabel(entity) +
						" ConvexCollider3D mesh has no vertices ('" + path + "')");

				const size_t maxPoints = std::min(static_cast<size_t>(convex->MaxVerticesPerHull), static_cast<size_t>(JPH::ConvexHullShape::cMaxPointsInHull));

				if (model.Collision.CollisionType == 1 && !model.Collision.ConvexHulls.empty())
				{
					for (const ConvexHull& hull : model.Collision.ConvexHulls)
					{
						if (hull.Vertices.size() < 3) continue;
						std::vector<JPH::Vec3> points;
						const size_t stride = std::max<size_t>(1u, (hull.Vertices.size() + maxPoints - 1) / maxPoints);
						points.reserve(hull.Vertices.size() / stride + 1);
						for (size_t index = 0; index < hull.Vertices.size(); index += stride)
							points.push_back(ToJoltVec3(hull.Vertices[index] * scale));

						if (!points.empty())
						{
							outShapes.emplace_back(glm::vec3(0.0f),
								JPH::RefConst<JPH::ShapeSettings>(new JPH::ConvexHullShapeSettings(points.data(), static_cast<int>(points.size()))));
						}
					}
				}
				else
				{
					std::vector<glm::vec3> positions;
					positions.reserve(model.Vertices.size());
					for (const Asset::WModelVertex& vertex : model.Vertices)
						positions.push_back(vertex.Position);

					std::vector<ConvexHull> computedHulls;
					ConvexDecomposer::Decompose(positions, model.Indices, convex->HullCount, convex->ConcavityThreshold, computedHulls);

					if (computedHulls.empty())
					{
						ConvexHull singleHull;
						if (ConvexDecomposer::ComputeHull(positions, singleHull))
							computedHulls.push_back(std::move(singleHull));
					}

					for (const ConvexHull& hull : computedHulls)
					{
						if (hull.Vertices.size() < 3) continue;
						std::vector<JPH::Vec3> points;
						const size_t stride = std::max<size_t>(1u, (hull.Vertices.size() + maxPoints - 1) / maxPoints);
						points.reserve(hull.Vertices.size() / stride + 1);
						for (size_t index = 0; index < hull.Vertices.size(); index += stride)
							points.push_back(ToJoltVec3(hull.Vertices[index] * scale));

						if (!points.empty())
						{
							outShapes.emplace_back(glm::vec3(0.0f),
								JPH::RefConst<JPH::ShapeSettings>(new JPH::ConvexHullShapeSettings(points.data(), static_cast<int>(points.size()))));
						}
					}
				}
			}
		}

		JPH::ShapeSettings::ShapeResult CreateBodyShape(const entt::registry& registry, entt::entity entity,
			const TransformComponent& transform)
		{
			std::vector<std::pair<glm::vec3, JPH::RefConst<JPH::ShapeSettings>>> shapes;
			AppendColliderShapes(registry, entity, transform, shapes);
			if (shapes.empty())
			{
				const glm::vec3 halfExtents = glm::max(glm::abs(transform.Scale) * 0.5f, glm::vec3(0.05f));
				JPH::BoxShapeSettings fallback(ToJoltVec3(halfExtents));
				return fallback.Create();
			}
			if (shapes.size() == 1 && shapes[0].first == glm::vec3(0.0f))
				return shapes[0].second->Create();

			JPH::StaticCompoundShapeSettings compound;
			for (const auto& [offset, shape] : shapes)
				compound.AddShape(ToJoltVec3(offset), JPH::Quat::sIdentity(), shape);
			return compound.Create();
		}

		JPH::ShapeSettings::ShapeResult CreateTerrainHeightFieldShape(
			const TerrainData& data,
			const TerrainComponent& comp,
			const TransformComponent& transform)
		{
			const uint32_t rawW = std::max(2u, data.GetWidth());
			const uint32_t rawH = std::max(2u, data.GetHeight());
			const uint32_t maxDim = std::max(rawW, rawH);
			// Jolt HeightFieldShape requires mSampleCount >= 4 and a multiple of mBlockSize (2)
			const uint32_t sampleCount = std::max(4u, ((maxDim + 1u) / 2u) * 2u);
			const glm::vec3 scale = glm::abs(transform.Scale);

			std::vector<float> samples(static_cast<size_t>(sampleCount) * sampleCount, 0.0f);
			for (uint32_t z = 0; z < sampleCount; ++z)
			{
				for (uint32_t x = 0; x < sampleCount; ++x)
				{
					if (x >= rawW || z >= rawH || (comp.HoleCutoutEnabled != 0 && data.IsHole(x, z)))
					{
						samples[static_cast<size_t>(z) * sampleCount + x] = JPH::HeightFieldShapeConstants::cNoCollisionValue;
					}
					else
					{
						samples[static_cast<size_t>(z) * sampleCount + x] = data.GetHeight(x, z) * scale.y;
					}
				}
			}

			const float cellStepX = std::max(0.001f, data.GetCellSize()) * scale.x;
			const float cellStepZ = std::max(0.001f, data.GetCellSize()) * scale.z;

			JPH::HeightFieldShapeSettings hfSettings(
				samples.data(),
				JPH::Vec3(0.0f, 0.0f, 0.0f),
				JPH::Vec3(cellStepX, 1.0f, cellStepZ),
				sampleCount);
			hfSettings.mBlockSize = 2;
			hfSettings.mBitsPerSample = 16;
			return hfSettings.Create();
		}
	}
	struct Physics3DWorld::Impl final
		: public JPH::BroadPhaseLayerInterface
		, public JPH::ObjectVsBroadPhaseLayerFilter
		, public JPH::ObjectLayerPairFilter
		, public JPH::ContactListener
	{
		struct PairEntry
		{
			uint32_t Layer = 1u;
			uint32_t Mask = 0xFFFFFFFFu;
		};

		struct JointRecord
		{
			entt::entity Owner = entt::null;
			entt::entity Other = entt::null;
			JPH::Ref<JPH::Constraint> Constraint;
			bool AllowCollision = false;
		};

		struct RagdollInstance
		{
			entt::entity RootEntity = entt::null;
			std::vector<JPH::BodyID> LimbBodies;
			std::vector<glm::vec3> LimbLocalOffsets;
			std::vector<glm::vec3> LimbHalfExtents;
			std::vector<JPH::Ref<JPH::Constraint>> Constraints;
			std::vector<std::pair<size_t, size_t>> ConstraintPairs;
			std::vector<std::pair<glm::vec3, glm::vec3>> ConstraintLocalAnchors;
		};

		struct SoftBodyInstance
		{
			entt::entity Entity = entt::null;
			JPH::BodyID BodyId;
			float InitialVolume = 1.0f;
		};

		struct DebrisTrack
		{
			entt::entity Entity = entt::null;
			float RemainingLifetime = 0.0f;
		};

		Physics3DWorld& m_Owner;
		Scene* m_Scene = nullptr;
		float m_Gravity = Physics3DWorld::kGravity;
		float m_ElapsedTime = 0.0f;
		JPH::TempAllocatorImpl m_TempAllocator { kTempAllocatorBytes };
		JPH::JobSystemSingleThreaded m_JobSystem { kMaxJobs };
		std::unique_ptr<PhysicsJobSystem> m_JobSystemMulti;
		JPH::PhysicsSystem m_System;

		std::vector<PairEntry> m_PairEntries;
		std::unordered_map<uint64_t, JPH::ObjectLayer> m_PairToObjectLayer;
		std::unordered_map<entt::entity, JPH::BodyID> m_Bodies;
		struct InitialPose { glm::vec3 Position; glm::quat Rotation; };
		std::unordered_map<uint32_t, InitialPose> m_InitialPoses;
		std::unordered_map<uint32_t, entt::entity> m_BodyEntities;
		std::unordered_map<uint32_t, bool> m_BodySensors;
		struct BodyMaterialCache { float Friction = 0.5f; float Restitution = 0.0f; PhysMatCombineMode FrictionCombine = PhysMatCombineMode::Average; PhysMatCombineMode RestitutionCombine = PhysMatCombineMode::Average; };
		std::unordered_map<uint32_t, BodyMaterialCache> m_BodyMaterials;
		std::vector<JPH::BodyID> m_TerrainBodies;
		std::unordered_map<entt::entity, RagdollInstance> m_Ragdolls;
		std::unordered_map<entt::entity, SoftBodyInstance> m_SoftBodies;
		std::vector<DebrisTrack> m_SpawnedDebris;

		std::unordered_set<uint32_t> m_PreviouslyActiveBodyRawIds;
		std::unordered_set<uint32_t> m_PreviouslyActiveSoftBodyRawIds;
		uint32_t m_LastSyncedBodyCount = 0;
		mutable bool m_HasOrphan3DColliders = false;
		mutable bool m_Orphan3DCollidersDirty = true;
		bool m_RuntimeEntitiesDirty = false;
		// Jolt clears rigid velocity on removal. Keep ownership and the original
		// BodyID while the layer is suspended, without accepting queued forces.
		struct SuspendedBody
		{
			glm::vec3 Linear {0.0f}, Angular {0.0f};
			glm::vec3 Location {0.0f};
			glm::quat Rotation {1.0f, 0.0f, 0.0f, 0.0f};
		};
		std::unordered_map<uint32_t, SuspendedBody> m_SuspendedBodies;
		std::vector<entt::scoped_connection> m_RegistryConnections;
		std::vector<std::pair<entt::entity, JPH::BodyID>> m_KinematicBodies;

		JPH::Ref<JPH::GroupFilterTable> m_JointCollisionFilter;
		JPH::uint m_JointSubGroupCapacity = 0;
		JPH::CollisionGroup::SubGroupID m_NextJointSubGroup = 0;
		std::unordered_map<entt::entity, JPH::CollisionGroup::SubGroupID> m_JointSubGroups;
		std::vector<JPH::CollisionGroup::SubGroupID> m_FreeJointSubGroups;
		std::vector<JointRecord> m_JointRecords;

		struct BodyFilterEntry
		{
			entt::entity Entity = entt::null;
			JPH::BodyID BodyId;
			uint32_t Layer = 1u;
			uint32_t Mask = 0xFFFFFFFFu;
		};
		std::vector<BodyFilterEntry> m_FilterEntries;
		std::unordered_map<entt::entity, size_t> m_EntityToFilterIdx;

		static constexpr size_t kContactShardCount = 16;
		struct alignas(64) ContactShard
		{
			std::mutex Mutex;
			std::vector<Physics::ContactEvent> Contacts;
			std::vector<Physics::TriggerEvent> Triggers;
		};
		std::array<ContactShard, kContactShardCount> m_ContactShards;
		std::vector<Physics::ContactEvent> m_PendingContacts;
		std::unordered_map<uint64_t, size_t> m_PendingContactIndex;
		std::vector<Physics::TriggerEvent> m_PendingTriggers;
		std::unordered_set<uint64_t> m_PendingTriggerSet;

		Impl(Physics3DWorld& owner, float gravity)
			: m_Owner(owner)
			, m_Gravity(gravity)
		{
			m_PairEntries.push_back(PairEntry {});
			m_PairToObjectLayer.emplace(PackPair(1u, 0xFFFFFFFFu), static_cast<JPH::ObjectLayer>(0));
		}

		~Impl() override
		{
			Stop();
		}

		static uint64_t PackPair(uint32_t layer, uint32_t mask)
		{
			return (static_cast<uint64_t>(layer) << 32) | static_cast<uint64_t>(mask);
		}

		static uint64_t PackEntityPairKey(entt::entity a, entt::entity b, Physics::ContactPhase phase)
		{
			uint32_t ua = static_cast<uint32_t>(a);
			uint32_t ub = static_cast<uint32_t>(b);
			if (ua > ub) std::swap(ua, ub);
			return ((static_cast<uint64_t>(ua) & 0x3FFFFFFFull) << 32) |
			       (static_cast<uint64_t>(ub) & 0xFFFFFFFFull) |
			       (static_cast<uint64_t>(phase) << 62);
		}

		JPH::uint GetNumBroadPhaseLayers() const override
		{
			return kBroadPhaseLayerCount;
		}

		JPH::BroadPhaseLayer GetBroadPhaseLayer(JPH::ObjectLayer inLayer) const override
		{
			if (inLayer >= m_PairEntries.size())
				return JPH::BroadPhaseLayer(0);
			const uint32_t layer = m_PairEntries[inLayer].Layer;
			for (JPH::uint bit = 0; bit < kBroadPhaseLayerCount - 1; ++bit)
			{
				if ((layer & (1u << bit)) != 0u)
					return JPH::BroadPhaseLayer(static_cast<JPH::BroadPhaseLayer::Type>(bit));
			}
			return JPH::BroadPhaseLayer(static_cast<JPH::BroadPhaseLayer::Type>(kBroadPhaseLayerCount - 1));
		}

#if defined(JPH_EXTERNAL_PROFILE) || defined(JPH_PROFILE_ENABLED)
		const char* GetBroadPhaseLayerName(JPH::BroadPhaseLayer inLayer) const override
		{
			static constexpr const char* kNames[kBroadPhaseLayerCount] = {
				"BP0", "BP1", "BP2", "BP3", "BP4", "BP5", "BP6", "BPOther"
			};
			const auto idx = static_cast<JPH::uint>(static_cast<JPH::BroadPhaseLayer::Type>(inLayer));
			return idx < kBroadPhaseLayerCount ? kNames[idx] : "BPInvalid";
		}
#endif

		bool ShouldCollide(JPH::ObjectLayer inLayer1, JPH::BroadPhaseLayer inLayer2) const override
		{
			if (inLayer1 >= m_PairEntries.size()) return false;
			const uint32_t mask = m_PairEntries[inLayer1].Mask;
			const auto bpIndex = static_cast<JPH::uint>(static_cast<JPH::BroadPhaseLayer::Type>(inLayer2));
			if (bpIndex < kBroadPhaseLayerCount - 1)
				return (mask & (1u << bpIndex)) != 0u;
			return (mask & ~0x7Fu) != 0u || mask != 0u;
		}

		bool ShouldCollide(JPH::ObjectLayer inObject1, JPH::ObjectLayer inObject2) const override
		{
			if (inObject1 >= m_PairEntries.size() || inObject2 >= m_PairEntries.size())
				return false;
			const PairEntry& a = m_PairEntries[inObject1];
			const PairEntry& b = m_PairEntries[inObject2];
			return ((a.Mask & b.Layer) != 0u) && ((b.Mask & a.Layer) != 0u);
		}

		JPH::ObjectLayer RegisterPair(uint32_t layer, uint32_t mask)
		{
			const uint64_t key = PackPair(layer, mask);
			const auto existing = m_PairToObjectLayer.find(key);
			if (existing != m_PairToObjectLayer.end())
				return existing->second;
			if (m_PairEntries.size() >= static_cast<size_t>(JPH::cObjectLayerInvalid))
			{
				WLD_CORE_WARN("[Physics3D] more than 65535 distinct (Layer, Mask) pairs; falling back to object layer 0");
				return 0;
			}
			const JPH::ObjectLayer objectLayer = static_cast<JPH::ObjectLayer>(m_PairEntries.size());
			m_PairEntries.push_back(PairEntry { layer, mask });
			m_PairToObjectLayer.emplace(key, objectLayer);
			return objectLayer;
		}

		entt::entity FindEntity(const JPH::BodyID& bodyId) const
		{
			const auto it = m_BodyEntities.find(bodyId.GetIndexAndSequenceNumber());
			return it == m_BodyEntities.end() ? entt::null : it->second;
		}

		bool IsSensorBody(const JPH::BodyID& bodyId) const
		{
			const auto it = m_BodySensors.find(bodyId.GetIndexAndSequenceNumber());
			return it != m_BodySensors.end() && it->second;
		}

		static uint8_t ResolveSubShapeColliderIndex(const JPH::Body& body, const JPH::SubShapeID& subShapeID)
		{
			const JPH::Shape* shape = body.GetShape();
			if (shape && shape->GetType() == JPH::EShapeType::Compound)
			{
				const auto* compound = static_cast<const JPH::CompoundShape*>(shape);
				JPH::SubShapeID remainder;
				return static_cast<uint8_t>(compound->GetSubShapeIndexFromID(subShapeID, remainder));
			}
			return 0;
		}

		static float CombineMaterialScalar(float a, float b, PhysMatCombineMode mode)
		{
			switch (mode)
			{
			case PhysMatCombineMode::Average:  return 0.5f * (a + b);
			case PhysMatCombineMode::Minimum:  return std::min(a, b);
			case PhysMatCombineMode::Multiply: return a * b;
			case PhysMatCombineMode::Maximum:  return std::max(a, b);
			}
			return 0.5f * (a + b);
		}

		void ApplyPhysicsMaterialCombine(const JPH::Body& inBody1, const JPH::Body& inBody2, JPH::ContactSettings& ioSettings) const
		{
			if (m_BodyMaterials.empty()) return;
			const auto it1 = m_BodyMaterials.find(inBody1.GetID().GetIndexAndSequenceNumber());
			const auto it2 = m_BodyMaterials.find(inBody2.GetID().GetIndexAndSequenceNumber());
			if (it1 == m_BodyMaterials.end() && it2 == m_BodyMaterials.end()) return;

			const BodyMaterialCache* pm1 = (it1 != m_BodyMaterials.end()) ? &it1->second : nullptr;
			const BodyMaterialCache* pm2 = (it2 != m_BodyMaterials.end()) ? &it2->second : nullptr;

			const float f1 = pm1 ? pm1->Friction : inBody1.GetFriction();
			const float f2 = pm2 ? pm2->Friction : inBody2.GetFriction();
			const float r1 = pm1 ? pm1->Restitution : inBody1.GetRestitution();
			const float r2 = pm2 ? pm2->Restitution : inBody2.GetRestitution();

			const PhysMatCombineMode fMode = static_cast<PhysMatCombineMode>(std::max<uint8_t>(
				pm1 ? static_cast<uint8_t>(pm1->FrictionCombine) : 0u,
				pm2 ? static_cast<uint8_t>(pm2->FrictionCombine) : 0u));
			const PhysMatCombineMode rMode = static_cast<PhysMatCombineMode>(std::max<uint8_t>(
				pm1 ? static_cast<uint8_t>(pm1->RestitutionCombine) : 0u,
				pm2 ? static_cast<uint8_t>(pm2->RestitutionCombine) : 0u));

			ioSettings.mCombinedFriction = std::max(0.0f, CombineMaterialScalar(f1, f2, fMode));
			ioSettings.mCombinedRestitution = std::clamp(CombineMaterialScalar(r1, r2, rMode), 0.0f, 1.0f);
		}

		ContactShard& CurrentThreadContactShard()
		{
			const size_t idx = std::hash<std::thread::id>{}(std::this_thread::get_id()) & (kContactShardCount - 1u);
			return m_ContactShards[idx];
		}

		void PushContactEvent(const JPH::Body& inBody1, const JPH::Body& inBody2,
			const JPH::ContactManifold& inManifold, Physics::ContactPhase phase)
		{
			const entt::entity entityA = EntityFromBodyUserData(inBody1);
			const entt::entity entityB = EntityFromBodyUserData(inBody2);
			if (entityA == entt::null || entityB == entt::null || entityA == entityB)
				return;

			ContactShard& shard = CurrentThreadContactShard();

			if (inBody1.IsSensor() || inBody2.IsSensor())
			{
				Physics::TriggerEvent event;
				event.SensorEntity = inBody1.IsSensor() ? entityA : entityB;
				event.OtherEntity = inBody1.IsSensor() ? entityB : entityA;
				event.Phase = phase;
				std::lock_guard<std::mutex> lock(shard.Mutex);
				shard.Triggers.push_back(event);
				return;
			}

			const uint8_t colliderIdxA = ResolveSubShapeColliderIndex(inBody1, inManifold.mSubShapeID1);
			const uint8_t colliderIdxB = ResolveSubShapeColliderIndex(inBody2, inManifold.mSubShapeID2);
			const uint32_t subShapeIdA = inManifold.mSubShapeID1.GetValue();
			const uint32_t subShapeIdB = inManifold.mSubShapeID2.GetValue();
			const glm::vec3 worldNormal = ToGlm(inManifold.mWorldSpaceNormal);

			Physics::ContactEvent event;
			event.EntityA = entityA;
			event.EntityB = entityB;
			event.Phase = phase;
			event.Normal = worldNormal;
			event.PenetrationDepth = inManifold.mPenetrationDepth;
			event.PointCount = 0;

			for (std::size_t i = 0; i < inManifold.mRelativeContactPointsOn1.size() && event.PointCount < Physics::kMaxContactPoints; ++i)
			{
				Physics::ContactPoint cp;
				cp.Position = ToGlm(inManifold.GetWorldSpaceContactPointOn1(static_cast<JPH::uint>(i)));
				cp.Normal = worldNormal;
				cp.PenetrationDepth = inManifold.mPenetrationDepth;
				cp.ColliderIndexA = colliderIdxA;
				cp.ColliderIndexB = colliderIdxB;
				cp.SubShapeIdA = subShapeIdA;
				cp.SubShapeIdB = subShapeIdB;
				event.Points[event.PointCount++] = cp;
			}
			if (event.PointCount > 0)
				event.Point = event.Points[0].Position;

			std::lock_guard<std::mutex> lock(shard.Mutex);
			shard.Contacts.push_back(event);
		}

		void OnContactAdded(const JPH::Body& inBody1, const JPH::Body& inBody2,
			const JPH::ContactManifold& inManifold, JPH::ContactSettings& ioSettings) override
		{
			ApplyPhysicsMaterialCombine(inBody1, inBody2, ioSettings);
			PushContactEvent(inBody1, inBody2, inManifold, Physics::ContactPhase::Begin);
		}

		void OnContactPersisted(const JPH::Body& inBody1, const JPH::Body& inBody2,
			const JPH::ContactManifold& inManifold, JPH::ContactSettings& ioSettings) override
		{
			ApplyPhysicsMaterialCombine(inBody1, inBody2, ioSettings);
			PushContactEvent(inBody1, inBody2, inManifold, Physics::ContactPhase::Persist);
		}

		void OnContactRemoved(const JPH::SubShapeIDPair& inSubShapePair) override
		{
			const entt::entity entityA = FindEntity(inSubShapePair.GetBody1ID());
			const entt::entity entityB = FindEntity(inSubShapePair.GetBody2ID());
			if (entityA == entt::null || entityB == entt::null || entityA == entityB) return;

			ContactShard& shard = CurrentThreadContactShard();
			const bool sensorA = IsSensorBody(inSubShapePair.GetBody1ID());
			const bool sensorB = IsSensorBody(inSubShapePair.GetBody2ID());
			if (sensorA || sensorB)
			{
				Physics::TriggerEvent event;
				event.SensorEntity = sensorA ? entityA : entityB;
				event.OtherEntity = sensorA ? entityB : entityA;
				event.Phase = Physics::ContactPhase::End;
				std::lock_guard<std::mutex> lock(shard.Mutex);
				shard.Triggers.push_back(event);
				return;
			}

			Physics::ContactEvent event;
			event.EntityA = entityA;
			event.EntityB = entityB;
			event.Phase = Physics::ContactPhase::End;
			event.Point = glm::vec3(0.0f);
			event.Normal = glm::vec3(0.0f);
			event.PenetrationDepth = 0.0f;
			event.PointCount = 0;
			std::lock_guard<std::mutex> lock(shard.Mutex);
			shard.Contacts.push_back(event);
		}

		void MergeShardedContacts()
		{
			m_PendingContacts.clear();
			m_PendingContactIndex.clear();
			m_PendingTriggers.clear();
			m_PendingTriggerSet.clear();

			for (ContactShard& shard : m_ContactShards)
			{
				for (const Physics::TriggerEvent& trig : shard.Triggers)
				{
					const uint64_t trigKey = ((static_cast<uint64_t>(static_cast<uint32_t>(trig.SensorEntity)) & 0x3FFFFFFFull) << 32) |
					                         static_cast<uint64_t>(static_cast<uint32_t>(trig.OtherEntity)) |
					                         (static_cast<uint64_t>(trig.Phase) << 62);
					if (m_PendingTriggerSet.insert(trigKey).second)
						m_PendingTriggers.push_back(trig);
				}
				shard.Triggers.clear();

				for (const Physics::ContactEvent& incoming : shard.Contacts)
				{
					const uint64_t pairKey = PackEntityPairKey(incoming.EntityA, incoming.EntityB, incoming.Phase);
					const auto idxIt = m_PendingContactIndex.find(pairKey);
					if (idxIt == m_PendingContactIndex.end())
					{
						m_PendingContactIndex.emplace(pairKey, m_PendingContacts.size());
						m_PendingContacts.push_back(incoming);
					}
					else if (incoming.Phase != Physics::ContactPhase::End)
					{
						Physics::ContactEvent& existing = m_PendingContacts[idxIt->second];
						const bool sameDir = (existing.EntityA == incoming.EntityA);
						for (uint8_t i = 0; i < incoming.PointCount && existing.PointCount < Physics::kMaxContactPoints; ++i)
						{
							Physics::ContactPoint cp = incoming.Points[i];
							if (!sameDir)
							{
								cp.Normal = -cp.Normal;
								std::swap(cp.ColliderIndexA, cp.ColliderIndexB);
								std::swap(cp.SubShapeIdA, cp.SubShapeIdB);
							}
							existing.Points[existing.PointCount++] = cp;
						}
						if (incoming.PenetrationDepth > existing.PenetrationDepth)
						{
							existing.PenetrationDepth = incoming.PenetrationDepth;
							existing.Normal = sameDir ? incoming.Normal : -incoming.Normal;
							existing.Point = incoming.Point;
						}
					}
				}
				shard.Contacts.clear();
			}

			std::sort(m_PendingContacts.begin(), m_PendingContacts.end(),
				[](const Physics::ContactEvent& a, const Physics::ContactEvent& b)
				{
					if (a.Phase != b.Phase) return static_cast<uint8_t>(a.Phase) < static_cast<uint8_t>(b.Phase);
					if (a.EntityA != b.EntityA) return static_cast<uint32_t>(a.EntityA) < static_cast<uint32_t>(b.EntityA);
					return static_cast<uint32_t>(a.EntityB) < static_cast<uint32_t>(b.EntityB);
				});
			std::sort(m_PendingTriggers.begin(), m_PendingTriggers.end(),
				[](const Physics::TriggerEvent& a, const Physics::TriggerEvent& b)
				{
					if (a.Phase != b.Phase) return static_cast<uint8_t>(a.Phase) < static_cast<uint8_t>(b.Phase);
					if (a.SensorEntity != b.SensorEntity) return static_cast<uint32_t>(a.SensorEntity) < static_cast<uint32_t>(b.SensorEntity);
					return static_cast<uint32_t>(a.OtherEntity) < static_cast<uint32_t>(b.OtherEntity);
				});
		}

		// Jolt poses are world-space, TransformComponent is local. Use live
		// ancestor TRS rather than a derived render matrix from the last frame.
		struct ParentPose
		{
			glm::mat4 Matrix {1.0f};
			glm::quat Rotation {1.0f, 0.0f, 0.0f, 0.0f};
		};

		bool ReadParentPose(const entt::registry& registry, entt::entity entity, ParentPose& parent,
			bool useSimulatedParents) const
		{
			entt::entity chain[128];
			size_t depth = 0;
			while (const auto* h = registry.try_get<HierarchyComponent>(entity))
			{
				if (!h->InheritTransform || h->Parent == entt::null || !registry.valid(h->Parent)) break;
				if (depth == std::size(chain)) return false;
				entity = chain[depth++] = h->Parent;
			}
			while (depth)
			{
				const auto ancestor = chain[--depth];
				const auto* t = registry.try_get<TransformComponent>(ancestor);
				if (!t) continue;
				parent.Matrix *= t->GetLocalMatrix();
				parent.Rotation = glm::normalize(parent.Rotation * t->Rotation);
				if (!useSimulatedParents) continue;
				// The order of the Jolt active body array is not hierarchical.
				const auto it = m_Bodies.find(ancestor);
				if (it == m_Bodies.end() || !CanSimulate(ancestor, it->second)) continue;
				const auto& bodies = m_System.GetBodyInterface();
				if (bodies.GetMotionType(it->second) != JPH::EMotionType::Dynamic) continue;
				JPH::RVec3 worldPosition;
				JPH::Quat worldRotation;
				bodies.GetPositionAndRotation(it->second, worldPosition, worldRotation);
				const auto rotation = ToGlmQuat(worldRotation);
				const auto delta = rotation * glm::conjugate(parent.Rotation);
				for (int i = 0; i < 3; ++i)
					parent.Matrix[i] = glm::vec4(delta * glm::vec3(parent.Matrix[i]), 0.0f);
				parent.Matrix[3] = glm::vec4(ToGlm(worldPosition), 1.0f);
				parent.Rotation = rotation;
			}
			const float determinant = glm::determinant(glm::mat3(parent.Matrix));
			return std::isfinite(determinant) && std::abs(determinant) > 1e-12f;
		}

		bool WorldTransform(const entt::registry& registry, entt::entity entity, TransformComponent& transform) const
		{
			if (!registry.all_of<HierarchyComponent>(entity)) return true;
			ParentPose parent;
			if (!ReadParentPose(registry, entity, parent, false)) return false;
			const glm::mat4 world = parent.Matrix * transform.GetLocalMatrix();
			transform.Location = glm::vec3(world[3]);
			transform.Rotation = glm::normalize(parent.Rotation * transform.Rotation);
			for (int i = 0; i < 3; ++i) transform.Scale[i] = glm::length(glm::vec3(world[i]));
			return IsFiniteVec3(transform.Location) && IsFiniteVec3(transform.Scale);
		}

		bool LocalPose(entt::entity entity, glm::vec3& position, glm::quat& rotation) const
		{
			const auto& registry = static_cast<const Scene&>(*m_Scene).GetRegistry();
			if (!registry.all_of<HierarchyComponent>(entity)) return true;
			ParentPose parent;
			if (!ReadParentPose(registry, entity, parent, true)) return false;
			position = glm::vec3(glm::inverse(parent.Matrix) * glm::vec4(position, 1.0f));
			rotation = glm::normalize(glm::conjugate(parent.Rotation) * rotation);
			return IsFiniteVec3(position) && std::isfinite(glm::dot(rotation, rotation));
		}

		void WriteRigidPose(entt::entity entity, glm::vec3 position, glm::quat rotation)
		{
			if (LocalPose(entity, position, rotation))
				m_Scene->SyncPhysics3DTransform(entity, position, rotation);
		}

		JPH::BodyID CreateSingleRigidBody(const entt::registry& registry, entt::entity entity,
			std::vector<JPH::BodyID>* outBatchIds = nullptr)
		{
			if (m_Bodies.find(entity) != m_Bodies.end())
				return m_Bodies[entity];
			const auto* rigidBody = registry.try_get<RigidBody3DComponent>(entity);
			const auto* transform = registry.try_get<TransformComponent>(entity);
			if (!rigidBody || !transform)
				return JPH::BodyID();

			auto world = *transform;
			if (!WorldTransform(registry, entity, world))
				throw std::logic_error("[Physics3D] invalid parent transform for " + EntityLabel(entity));
			JPH::ShapeSettings::ShapeResult shapeResult = CreateBodyShape(registry, entity, world);
			if (shapeResult.HasError())
				throw std::logic_error("[Physics3D] entity " + EntityLabel(entity) + " shape creation failed: " +
					std::string(shapeResult.GetError().c_str()));

			JPH::BodyCreationSettings settings(shapeResult.Get(), ToJoltPosition(world.Location),
				ToJoltQuat(world.Rotation), ToJoltMotionType(rigidBody->Type),
				RegisterPair(rigidBody->Layer, rigidBody->Mask));
			settings.mUserData = static_cast<JPH::uint64>(static_cast<uint32_t>(entity));
			const auto* convexComp = registry.try_get<ConvexCollider3DComponent>(entity);
			settings.mIsSensor = rigidBody->IsSensor || (convexComp && convexComp->IsTrigger != 0);
			settings.mMotionQuality = rigidBody->Ccd ? JPH::EMotionQuality::LinearCast : JPH::EMotionQuality::Discrete;
			if (const auto* physMat = registry.try_get<PhysicsMaterialComponent>(entity))
			{
				settings.mFriction = std::max(0.0f, physMat->Friction);
				settings.mRestitution = std::max(0.0f, physMat->Restitution);
			}
			else
			{
				settings.mFriction = std::max(0.0f, rigidBody->Friction);
				settings.mRestitution = std::max(0.0f, rigidBody->Restitution);
			}
			settings.mLinearDamping = std::max(0.0f, rigidBody->LinearDamping);
			settings.mAngularDamping = std::max(0.0f, rigidBody->AngularDamping);
			settings.mGravityFactor = rigidBody->UseGravity ? 1.0f : 0.0f;
			if (rigidBody->Type == RigidBody3DComponent::MotionType::Dynamic)
			{
				settings.mOverrideMassProperties = JPH::EOverrideMassProperties::CalculateInertia;
				settings.mMassPropertiesOverride.mMass = std::max(0.0001f, rigidBody->Mass);
			}

			JPH::BodyInterface& bodyInterface = m_System.GetBodyInterface();
			JPH::BodyID bodyId;
			if (outBatchIds != nullptr)
			{
				JPH::Body* body = bodyInterface.CreateBody(settings);
				if (!body)
					throw std::logic_error("[Physics3D] Jolt rejected the body of entity " + EntityLabel(entity) +
						" (out of bodies or invalid settings)");
				bodyId = body->GetID();
				outBatchIds->push_back(bodyId);
			}
			else
			{
				bodyId = bodyInterface.CreateAndAddBody(settings, JPH::EActivation::Activate);
				if (bodyId.IsInvalid())
					throw std::logic_error("[Physics3D] Jolt rejected the body of entity " + EntityLabel(entity) +
						" (out of bodies or invalid settings)");
			}

			m_Bodies.emplace(entity, bodyId);
			if (rigidBody->Type == RigidBody3DComponent::MotionType::Dynamic)
				m_InitialPoses.emplace(bodyId.GetIndexAndSequenceNumber(),
					InitialPose { world.Location, ToGlmQuat(settings.mRotation) });
			m_BodyEntities.emplace(bodyId.GetIndexAndSequenceNumber(), entity);
			m_BodySensors.emplace(bodyId.GetIndexAndSequenceNumber(), settings.mIsSensor);
			if (const auto* physMat = registry.try_get<PhysicsMaterialComponent>(entity))
				m_BodyMaterials.emplace(bodyId.GetIndexAndSequenceNumber(), BodyMaterialCache { physMat->Friction, physMat->Restitution, physMat->FrictionCombine, physMat->RestitutionCombine });
			m_EntityToFilterIdx[entity] = m_FilterEntries.size();
			m_FilterEntries.push_back(BodyFilterEntry { entity, bodyId, rigidBody->Layer, rigidBody->Mask });
			if (rigidBody->Type == RigidBody3DComponent::MotionType::Kinematic)
				m_KinematicBodies.emplace_back(entity, bodyId);
			return bodyId;
		}

		void CreateTerrainHeightFields(const entt::registry& registry, std::vector<JPH::BodyID>* outBatchIds = nullptr)
		{
			JPH::BodyInterface& bodyInterface = m_System.GetBodyInterface();
			for (const entt::entity entity : registry.view<TransformComponent, TerrainComponent>())
			{
				const auto& transform = registry.get<TransformComponent>(entity);
				const auto& terrainComp = registry.get<TerrainComponent>(entity);
				if (terrainComp.EnableCollision == 0)
					continue;
				auto data = TerrainRenderer::GetOrCreateTerrainData(
					terrainComp.TerrainAsset, terrainComp.CellSize, terrainComp.HeightScale);
				if (!data || data->GetWidth() < 2 || data->GetHeight() < 2)
					continue;

				JPH::ShapeSettings::ShapeResult hfResult = CreateTerrainHeightFieldShape(*data, terrainComp, transform);
				if (hfResult.HasError())
				{
					WLD_CORE_WARN("[Physics3D] Terrain HeightFieldShape failed for entity {0}: {1}",
						EntityLabel(entity), hfResult.GetError().c_str());
					continue;
				}

				uint32_t layer = 1u;
				uint32_t mask = 0xFFFFFFFFu;
				if (const auto* rb = registry.try_get<RigidBody3DComponent>(entity))
				{
					layer = rb->Layer;
					mask = rb->Mask;
				}

				JPH::BodyCreationSettings settings(
					hfResult.Get(),
					ToJoltPosition(transform.Location),
					ToJoltQuat(transform.Rotation),
					JPH::EMotionType::Static,
					RegisterPair(layer, mask));
				settings.mUserData = static_cast<JPH::uint64>(static_cast<uint32_t>(entity));
				settings.mFriction = 0.8f;
				settings.mRestitution = 0.05f;

				JPH::BodyID bodyId;
				if (outBatchIds != nullptr)
				{
					JPH::Body* body = bodyInterface.CreateBody(settings);
					if (body)
					{
						bodyId = body->GetID();
						outBatchIds->push_back(bodyId);
					}
				}
				else
				{
					bodyId = bodyInterface.CreateAndAddBody(settings, JPH::EActivation::DontActivate);
				}

				if (!bodyId.IsInvalid())
				{
					m_TerrainBodies.push_back(bodyId);
					m_BodyEntities.emplace(bodyId.GetIndexAndSequenceNumber(), entity);
					m_BodySensors.emplace(bodyId.GetIndexAndSequenceNumber(), false);
				}
			}
		}

		void CreateSoftBodyForEntity(entt::registry& registry, entt::entity entity)
		{
			if (m_SoftBodies.find(entity) != m_SoftBodies.end())
				return;
			auto* comp = registry.try_get<SoftBodyComponent>(entity);
			const auto* transform = registry.try_get<TransformComponent>(entity);
			if (!comp || !transform)
				return;

			const glm::vec3 scale = glm::max(glm::abs(transform->Scale), glm::vec3(0.05f));
			const uint32_t res = std::clamp<uint32_t>(comp->GridResolution, 3u, 10u);
			const float invMass = 1.0f / std::max(0.01f, comp->VertexMass);
			JPH::Ref<JPH::SoftBodySharedSettings> shared;

			if (comp->ShapePreset == 1)
			{
				const float spacing = MaxComponent(scale) / static_cast<float>(res - 1u);
				shared = JPH::SoftBodySharedSettings::sCreateCube(res, spacing);
				for (size_t i = 0; i < shared->mVertices.size(); ++i)
				{
					auto& v = shared->mVertices[i];
					v.mInvMass = invMass;
					if (comp->PinTopCorners != 0 && v.mPosition.y >= 0.5f * spacing * static_cast<float>(res - 1u) - 1e-3f)
						v.mInvMass = 0.0f;
				}
				for (auto& e : shared->mEdgeConstraints)
					e.mCompliance = std::max(0.0f, comp->EdgeCompliance);
				for (auto& vol : shared->mVolumeConstraints)
					vol.mCompliance = std::max(0.0f, comp->BendCompliance);
				shared->Optimize();
			}
			else if (comp->ShapePreset == 2)
			{
				shared = new JPH::SoftBodySharedSettings;
				const float stepX = scale.x / static_cast<float>(res - 1u);
				const float stepY = scale.y / static_cast<float>(res - 1u);
				for (uint32_t y = 0; y < res; ++y)
				{
					for (uint32_t x = 0; x < res; ++x)
					{
						const float px = -0.5f * scale.x + static_cast<float>(x) * stepX;
						const float py = -0.5f * scale.y + static_cast<float>(y) * stepY;
						const bool isPinned = (comp->PinTopCorners != 0) && (y == res - 1u) && (x == 0u || x == res - 1u);
						JPH::SoftBodySharedSettings::Vertex v(
							JPH::Float3(px, py, 0.0f),
							JPH::Float3(0.0f, 0.0f, 0.0f),
							isPinned ? 0.0f : invMass);
						shared->mVertices.push_back(v);
					}
				}
				for (uint32_t y = 0; y < res - 1u; ++y)
				{
					for (uint32_t x = 0; x < res - 1u; ++x)
					{
						const uint32_t i0 = y * res + x;
						const uint32_t i1 = i0 + 1u;
						const uint32_t i2 = (y + 1u) * res + x;
						const uint32_t i3 = i2 + 1u;
						shared->AddFace(JPH::SoftBodySharedSettings::Face(i0, i1, i3));
						shared->AddFace(JPH::SoftBodySharedSettings::Face(i0, i3, i2));
					}
				}
				JPH::SoftBodySharedSettings::VertexAttributes attr(
					std::max(0.0f, comp->EdgeCompliance),
					std::max(0.0f, comp->BendCompliance),
					std::max(0.0f, comp->BendCompliance));
				shared->CreateConstraints(&attr, 1u, JPH::SoftBodySharedSettings::EBendType::Distance);
				shared->Optimize();
			}
			else
			{
				// Preset 0: Watertight Pressurized Sphere (UV-welded icosa/cubed sphere)
				shared = new JPH::SoftBodySharedSettings;
				const uint32_t rings = std::max(4u, res + 1u);
				const uint32_t sectors = std::max(6u, res * 2u);
				const glm::vec3 radii = 0.5f * scale;
				const float kPi = 3.14159265358979323846f;

				// Top pole (0), intermediate rings, bottom pole (last)
				shared->mVertices.emplace_back(
					JPH::Float3(0.0f, radii.y, 0.0f),
					JPH::Float3(0.0f, 0.0f, 0.0f),
					(comp->PinTopCorners != 0) ? 0.0f : invMass);
				for (uint32_t r = 1u; r < rings; ++r)
				{
					const float phi = kPi * static_cast<float>(r) / static_cast<float>(rings);
					const float sinPhi = std::sin(phi);
					const float cosPhi = std::cos(phi);
					for (uint32_t s = 0u; s < sectors; ++s)
					{
						const float theta = 2.0f * kPi * static_cast<float>(s) / static_cast<float>(sectors);
						const float px = radii.x * sinPhi * std::cos(theta);
						const float py = radii.y * cosPhi;
						const float pz = radii.z * sinPhi * std::sin(theta);
						shared->mVertices.emplace_back(JPH::Float3(px, py, pz), JPH::Float3(0.0f, 0.0f, 0.0f), invMass);
					}
				}
				const uint32_t bottomPole = static_cast<uint32_t>(shared->mVertices.size());
				shared->mVertices.emplace_back(JPH::Float3(0.0f, -radii.y, 0.0f), JPH::Float3(0.0f, 0.0f, 0.0f), invMass);

				auto ringIdx = [sectors](uint32_t ring, uint32_t sector) -> uint32_t {
					return 1u + (ring - 1u) * sectors + (sector % sectors);
				};

				// Top cap
				for (uint32_t s = 0u; s < sectors; ++s)
					shared->AddFace(JPH::SoftBodySharedSettings::Face(0u, ringIdx(1u, s + 1u), ringIdx(1u, s)));
				// Middle bands
				for (uint32_t r = 1u; r + 1u < rings; ++r)
				{
					for (uint32_t s = 0u; s < sectors; ++s)
					{
						const uint32_t a = ringIdx(r, s);
						const uint32_t b = ringIdx(r, s + 1u);
						const uint32_t c = ringIdx(r + 1u, s);
						const uint32_t d = ringIdx(r + 1u, s + 1u);
						shared->AddFace(JPH::SoftBodySharedSettings::Face(a, b, d));
						shared->AddFace(JPH::SoftBodySharedSettings::Face(a, d, c));
					}
				}
				// Bottom cap
				for (uint32_t s = 0u; s < sectors; ++s)
					shared->AddFace(JPH::SoftBodySharedSettings::Face(bottomPole, ringIdx(rings - 1u, s), ringIdx(rings - 1u, s + 1u)));

				// Guarantee positive signed volume so Jolt ApplyPressure inflates outward
				float sixVol = 0.0f;
				for (const auto& f : shared->mFaces)
				{
					const JPH::Vec3 x1(shared->mVertices[f.mVertex[0]].mPosition);
					const JPH::Vec3 x2(shared->mVertices[f.mVertex[1]].mPosition);
					const JPH::Vec3 x3(shared->mVertices[f.mVertex[2]].mPosition);
					sixVol += x1.Cross(x2).Dot(x3);
				}
				if (sixVol < 0.0f)
				{
					for (auto& f : shared->mFaces)
						std::swap(f.mVertex[1], f.mVertex[2]);
				}

				JPH::SoftBodySharedSettings::VertexAttributes attr(
					std::max(0.0f, comp->EdgeCompliance),
					std::max(0.0f, comp->BendCompliance),
					std::max(0.0f, comp->BendCompliance));
				shared->CreateConstraints(&attr, 1u, JPH::SoftBodySharedSettings::EBendType::Distance);
				shared->Optimize();
			}

			JPH::SoftBodyCreationSettings sbSettings(
				shared,
				ToJoltPosition(transform->Location),
				ToJoltQuat(transform->Rotation),
				RegisterPair(1u, 0xFFFFFFFFu));
			sbSettings.mUserData = static_cast<JPH::uint64>(static_cast<uint32_t>(entity));
			sbSettings.mNumIterations = std::clamp<uint32_t>(comp->SolverIterations, 1u, 20u);
			sbSettings.mLinearDamping = std::max(0.0f, comp->LinearDamping);
			sbSettings.mRestitution = std::clamp(comp->Restitution, 0.0f, 1.0f);
			sbSettings.mFriction = std::clamp(comp->Friction, 0.0f, 1.0f);
			sbSettings.mPressure = (comp->ShapePreset == 2) ? 0.0f : std::max(0.0f, comp->Pressure);
			sbSettings.mUpdatePosition = (comp->PinTopCorners == 0);
			sbSettings.mFacesDoubleSided = (comp->ShapePreset == 2);

			JPH::BodyInterface& bodyInterface = m_System.GetBodyInterface();
			const JPH::BodyID sbId = bodyInterface.CreateAndAddSoftBody(sbSettings, JPH::EActivation::Activate);
			if (sbId.IsInvalid())
				return;

			float initialVolume = 1.0f;
			{
				JPH::BodyLockRead lock(m_System.GetBodyLockInterface(), sbId);
				if (lock.Succeeded())
				{
					const auto* mp = static_cast<const JPH::SoftBodyMotionProperties*>(lock.GetBody().GetMotionProperties());
					if (mp)
					{
						const float v = std::fabs(mp->GetVolume());
						if (v > 1e-4f) initialVolume = v;
					}
				}
			}

			SoftBodyInstance inst;
			inst.Entity = entity;
			inst.BodyId = sbId;
			inst.InitialVolume = initialVolume;
			m_SoftBodies.emplace(entity, inst);
			m_BodyEntities.emplace(sbId.GetIndexAndSequenceNumber(), entity);
			m_BodySensors.emplace(sbId.GetIndexAndSequenceNumber(), false);
			comp->CurrentVolumeRatio = 1.0f;
		}

		void CreateRagdollForEntity(entt::registry& registry, entt::entity entity)
		{
			if (m_Ragdolls.find(entity) != m_Ragdolls.end())
				return;
			auto* comp = registry.try_get<RagdollComponent>(entity);
			const auto* transform = registry.try_get<TransformComponent>(entity);
			if (!comp || !transform)
				return;

			const float h = std::clamp(comp->Height, 0.4f, 5.0f) * std::abs(transform->Scale.y);
			const float sw = std::clamp(comp->ShoulderWidth, 0.15f, 2.0f) * std::abs(transform->Scale.x);
			const float totalMass = std::clamp(comp->TotalMass, 5.0f, 500.0f);
			const glm::vec3 rootPos = transform->Location;
			const glm::quat rootRot = transform->Rotation;
			const JPH::EMotionType motionType = (comp->State == 0) ? JPH::EMotionType::Kinematic : JPH::EMotionType::Dynamic;
			const JPH::ObjectLayer objLayer = RegisterPair(1u, 0xFFFFFFFFu);

			struct BoneSpec
			{
				glm::vec3 LocalPos;
				glm::vec3 HalfExtents;
				float MassFraction;
				int ParentIndex;
				glm::vec3 JointPosLocal;
				bool UseHinge;
				glm::vec3 HingeAxis;
			};

			std::vector<BoneSpec> specs;
			if (comp->Preset == 2)
			{
				// 5-link articulated pendulum chain
				const float segLen = h / 5.0f;
				for (int i = 0; i < 5; ++i)
				{
					specs.push_back(BoneSpec {
						glm::vec3(0.0f, (2.0f - static_cast<float>(i)) * segLen, 0.0f),
						glm::vec3(0.08f * h, 0.45f * segLen, 0.08f * h),
						0.2f,
						i - 1,
						glm::vec3(0.0f, (2.5f - static_cast<float>(i)) * segLen, 0.0f),
						false,
						glm::vec3(0.0f, 0.0f, 1.0f)
					});
				}
			}
			else if (comp->Preset == 1)
			{
				// 8-bone quadruped skeleton
				specs = {
					{ glm::vec3(0.0f, 0.0f, 0.0f),              glm::vec3(sw * 0.4f, h * 0.14f, h * 0.35f), 0.30f, -1, glm::vec3(0.0f), false, glm::vec3(1,0,0) },
					{ glm::vec3(0.0f, h * 0.10f, h * 0.48f),    glm::vec3(sw * 0.3f, h * 0.12f, h * 0.16f), 0.14f,  0, glm::vec3(0.0f, h * 0.05f, h * 0.32f), false, glm::vec3(1,0,0) },
					{ glm::vec3(-sw * 0.4f, -h * 0.25f, h*0.25f), glm::vec3(0.06f*h, h * 0.18f, 0.06f*h),   0.09f,  0, glm::vec3(-sw * 0.4f, -h * 0.08f, h * 0.25f), false, glm::vec3(1,0,0) },
					{ glm::vec3( sw * 0.4f, -h * 0.25f, h*0.25f), glm::vec3(0.06f*h, h * 0.18f, 0.06f*h),   0.09f,  0, glm::vec3( sw * 0.4f, -h * 0.08f, h * 0.25f), false, glm::vec3(1,0,0) },
					{ glm::vec3(-sw * 0.4f, -h * 0.25f,-h*0.25f), glm::vec3(0.06f*h, h * 0.18f, 0.06f*h),   0.09f,  0, glm::vec3(-sw * 0.4f, -h * 0.08f,-h * 0.25f), false, glm::vec3(1,0,0) },
					{ glm::vec3( sw * 0.4f, -h * 0.25f,-h*0.25f), glm::vec3(0.06f*h, h * 0.18f, 0.06f*h),   0.09f,  0, glm::vec3( sw * 0.4f, -h * 0.08f,-h * 0.25f), false, glm::vec3(1,0,0) },
					{ glm::vec3(0.0f, 0.0f, -h * 0.48f),        glm::vec3(0.05f*h, 0.05f*h, h * 0.15f),     0.10f,  0, glm::vec3(0.0f, 0.0f, -h * 0.34f), false, glm::vec3(1,0,0) },
					{ glm::vec3(0.0f, -h * 0.05f, -h * 0.72f),  glm::vec3(0.04f*h, 0.04f*h, h * 0.14f),     0.10f,  6, glm::vec3(0.0f, 0.0f, -h * 0.60f), true,  glm::vec3(1,0,0) },
				};
			}
			else
			{
				// Preset 0: 11-bone symmetric humanoid ragdoll
				specs = {
					// 0: Pelvis
					{ glm::vec3(0.0f, 0.0f, 0.0f),                    glm::vec3(sw * 0.38f, h * 0.08f, sw * 0.25f), 0.16f, -1, glm::vec3(0.0f), false, glm::vec3(1,0,0) },
					// 1: Torso / Chest
					{ glm::vec3(0.0f, h * 0.22f, 0.0f),               glm::vec3(sw * 0.42f, h * 0.14f, sw * 0.26f), 0.26f,  0, glm::vec3(0.0f, h * 0.09f, 0.0f), false, glm::vec3(1,0,0) },
					// 2: Head
					{ glm::vec3(0.0f, h * 0.44f, 0.0f),               glm::vec3(h * 0.08f,  h * 0.09f, h * 0.08f),  0.08f,  1, glm::vec3(0.0f, h * 0.36f, 0.0f), false, glm::vec3(1,0,0) },
					// 3: Left Upper Arm
					{ glm::vec3(-sw * 0.65f, h * 0.28f, 0.0f),        glm::vec3(h * 0.10f,  h * 0.045f, h * 0.045f), 0.045f, 1, glm::vec3(-sw * 0.45f, h * 0.30f, 0.0f), false, glm::vec3(0,0,1) },
					// 4: Left Forearm
					{ glm::vec3(-sw * 0.95f, h * 0.28f, 0.0f),        glm::vec3(h * 0.09f,  h * 0.04f,  h * 0.04f),  0.035f, 3, glm::vec3(-sw * 0.80f, h * 0.28f, 0.0f), true,  glm::vec3(0,1,0) },
					// 5: Right Upper Arm
					{ glm::vec3( sw * 0.65f, h * 0.28f, 0.0f),        glm::vec3(h * 0.10f,  h * 0.045f, h * 0.045f), 0.045f, 1, glm::vec3( sw * 0.45f, h * 0.30f, 0.0f), false, glm::vec3(0,0,1) },
					// 6: Right Forearm
					{ glm::vec3( sw * 0.95f, h * 0.28f, 0.0f),        glm::vec3(h * 0.09f,  h * 0.04f,  h * 0.04f),  0.035f, 5, glm::vec3( sw * 0.80f, h * 0.28f, 0.0f), true,  glm::vec3(0,1,0) },
					// 7: Left Thigh
					{ glm::vec3(-sw * 0.24f, -h * 0.18f, 0.0f),       glm::vec3(h * 0.055f, h * 0.12f, h * 0.055f),  0.10f,  0, glm::vec3(-sw * 0.24f, -h * 0.06f, 0.0f), false, glm::vec3(1,0,0) },
					// 8: Left Shin
					{ glm::vec3(-sw * 0.24f, -h * 0.40f, 0.0f),       glm::vec3(h * 0.045f, h * 0.11f, h * 0.045f),  0.07f,  7, glm::vec3(-sw * 0.24f, -h * 0.30f, 0.0f), true,  glm::vec3(1,0,0) },
					// 9: Right Thigh
					{ glm::vec3( sw * 0.24f, -h * 0.18f, 0.0f),       glm::vec3(h * 0.055f, h * 0.12f, h * 0.055f),  0.10f,  0, glm::vec3( sw * 0.24f, -h * 0.06f, 0.0f), false, glm::vec3(1,0,0) },
					// 10: Right Shin
					{ glm::vec3( sw * 0.24f, -h * 0.40f, 0.0f),       glm::vec3(h * 0.045f, h * 0.11f, h * 0.045f),  0.07f,  9, glm::vec3( sw * 0.24f, -h * 0.30f, 0.0f), true,  glm::vec3(1,0,0) },
				};
			}

			JPH::Ref<JPH::GroupFilterTable> ragdollFilter = new JPH::GroupFilterTable(static_cast<JPH::uint>(specs.size()));
			for (size_t i = 0; i < specs.size(); ++i)
			{
				if (comp->SelfCollision == 0)
				{
					for (size_t j = i + 1; j < specs.size(); ++j)
						ragdollFilter->DisableCollision(static_cast<JPH::CollisionGroup::SubGroupID>(i), static_cast<JPH::CollisionGroup::SubGroupID>(j));
				}
				else if (specs[i].ParentIndex >= 0)
				{
					ragdollFilter->DisableCollision(static_cast<JPH::CollisionGroup::SubGroupID>(i),
						static_cast<JPH::CollisionGroup::SubGroupID>(specs[i].ParentIndex));
				}
			}

			RagdollInstance inst;
			inst.RootEntity = entity;
			JPH::BodyInterface& bodyInterface = m_System.GetBodyInterface();
			const JPH::CollisionGroup::GroupID groupId = static_cast<JPH::CollisionGroup::GroupID>(static_cast<uint32_t>(entity) + 10000u);

			for (size_t i = 0; i < specs.size(); ++i)
			{
				const BoneSpec& spec = specs[i];
				const glm::vec3 worldPos = rootPos + rootRot * spec.LocalPos;
				JPH::BoxShapeSettings boxSettings(ToJoltVec3(glm::max(spec.HalfExtents, glm::vec3(0.02f))));
				JPH::ShapeSettings::ShapeResult shapeRes = boxSettings.Create();
				JPH::BodyID bid;
				if (!shapeRes.HasError())
				{
					JPH::BodyCreationSettings bSettings(shapeRes.Get(), ToJoltPosition(worldPos), ToJoltQuat(rootRot), motionType, objLayer);
					bSettings.mUserData = static_cast<JPH::uint64>(static_cast<uint32_t>(entity));
					bSettings.mCollisionGroup = JPH::CollisionGroup(ragdollFilter, groupId, static_cast<JPH::CollisionGroup::SubGroupID>(i));
					bSettings.mFriction = 0.6f;
					bSettings.mRestitution = 0.05f;
					bSettings.mLinearDamping = 0.15f;
					bSettings.mAngularDamping = std::max(0.05f, comp->JointDamping * 0.25f);
					bSettings.mOverrideMassProperties = JPH::EOverrideMassProperties::CalculateInertia;
					bSettings.mMassPropertiesOverride.mMass = std::max(0.5f, totalMass * spec.MassFraction);

					bid = bodyInterface.CreateAndAddBody(bSettings,
						motionType == JPH::EMotionType::Dynamic ? JPH::EActivation::Activate : JPH::EActivation::DontActivate);
				}
				if (bid.IsInvalid())
				{
					// Roll back partially created limbs to avoid misaligned parent indices
					for (const JPH::BodyID& created : inst.LimbBodies)
					{
						if (bodyInterface.IsAdded(created)) bodyInterface.RemoveBody(created);
						m_BodyEntities.erase(created.GetIndexAndSequenceNumber());
						m_BodySensors.erase(created.GetIndexAndSequenceNumber());
						bodyInterface.DestroyBody(created);
					}
					return;
				}
				inst.LimbBodies.push_back(bid);
				inst.LimbLocalOffsets.push_back(spec.LocalPos);
				inst.LimbHalfExtents.push_back(glm::max(spec.HalfExtents, glm::vec3(0.02f)));
				m_BodyEntities.emplace(bid.GetIndexAndSequenceNumber(), entity);
				m_BodySensors.emplace(bid.GetIndexAndSequenceNumber(), false);
			}

			const float swingRad = glm::radians(std::clamp(comp->SwingLimitDeg, 5.0f, 120.0f));
			const float twistRad = glm::radians(std::clamp(comp->TwistLimitDeg, 5.0f, 90.0f));

			for (size_t i = 0; i < specs.size() && i < inst.LimbBodies.size(); ++i)
			{
				const int parentIdx = specs[i].ParentIndex;
				if (parentIdx < 0 || static_cast<size_t>(parentIdx) >= inst.LimbBodies.size())
					continue;

				const JPH::BodyID parentId = inst.LimbBodies[static_cast<size_t>(parentIdx)];
				const JPH::BodyID childId = inst.LimbBodies[i];
				const glm::vec3 jointWorld = rootPos + rootRot * specs[i].JointPosLocal;
				const glm::vec3 anchorInParent = specs[i].JointPosLocal - specs[static_cast<size_t>(parentIdx)].LocalPos;
				const glm::vec3 anchorInChild = specs[i].JointPosLocal - specs[i].LocalPos;

				JPH::BodyID ids[2] = { parentId, childId };
				JPH::BodyLockMultiWrite lock(m_System.GetBodyLockInterface(), ids, 2);
				JPH::Body* bParent = lock.GetBody(0);
				JPH::Body* bChild = lock.GetBody(1);
				if (!bParent || !bChild)
					continue;

				JPH::Ref<JPH::TwoBodyConstraint> constraint;
				if (specs[i].UseHinge)
				{
					JPH::HingeConstraintSettings hs;
					hs.mSpace = JPH::EConstraintSpace::WorldSpace;
					hs.mPoint1 = ToJoltPosition(jointWorld);
					hs.mPoint2 = ToJoltPosition(jointWorld);
					const glm::vec3 axisW = glm::normalize(rootRot * specs[i].HingeAxis);
					const glm::vec3 normalW = PerpendicularAxis(axisW);
					hs.mHingeAxis1 = hs.mHingeAxis2 = ToJoltVec3(axisW);
					hs.mNormalAxis1 = hs.mNormalAxis2 = ToJoltVec3(normalW);
					hs.mLimitsMin = -swingRad;
					hs.mLimitsMax = swingRad;
					hs.mMaxFrictionTorque = std::max(0.0f, comp->JointDamping);
					constraint = hs.Create(*bParent, *bChild);
				}
				else
				{
					JPH::SwingTwistConstraintSettings st;
					st.mSpace = JPH::EConstraintSpace::WorldSpace;
					st.mPosition1 = ToJoltPosition(jointWorld);
					st.mPosition2 = ToJoltPosition(jointWorld);
					glm::vec3 boneDir = specs[i].LocalPos - specs[static_cast<size_t>(parentIdx)].LocalPos;
					if (glm::length(boneDir) < 1e-4f) boneDir = glm::vec3(0.0f, 1.0f, 0.0f);
					const glm::vec3 twistAxisW = glm::normalize(rootRot * boneDir);
					const glm::vec3 planeAxisW = PerpendicularAxis(twistAxisW);
					st.mTwistAxis1 = st.mTwistAxis2 = ToJoltVec3(twistAxisW);
					st.mPlaneAxis1 = st.mPlaneAxis2 = ToJoltVec3(planeAxisW);
					st.mNormalHalfConeAngle = swingRad;
					st.mPlaneHalfConeAngle = swingRad;
					st.mTwistMinAngle = -twistRad;
					st.mTwistMaxAngle = twistRad;
					st.mMaxFrictionTorque = std::max(0.0f, comp->JointDamping);
					constraint = st.Create(*bParent, *bChild);
				}

				if (constraint)
				{
					m_System.AddConstraint(constraint);
					inst.Constraints.push_back(JPH::Ref<JPH::Constraint>(constraint.GetPtr()));
					inst.ConstraintPairs.emplace_back(static_cast<size_t>(parentIdx), i);
					inst.ConstraintLocalAnchors.emplace_back(anchorInParent, anchorInChild);
				}
			}

			comp->ActiveBoneCount = static_cast<uint8_t>(inst.LimbBodies.size());
			comp->CurrentMaxSeparation = 0.0f;
			m_Ragdolls.emplace(entity, std::move(inst));
		}

		void OnRuntimeEntitySignal(entt::registry&, entt::entity)
		{
			m_RuntimeEntitiesDirty = true;
			m_Orphan3DCollidersDirty = true;
		}

		void OnCollider3DSignal(entt::registry&, entt::entity)
		{
			m_Orphan3DCollidersDirty = true;
		}

		void ConnectRegistrySignals(entt::registry& registry)
		{
			m_RegistryConnections.clear();
			m_RegistryConnections.push_back(registry.on_construct<RigidBody3DComponent>().connect<&Impl::OnRuntimeEntitySignal>(this));
			m_RegistryConnections.push_back(registry.on_destroy<RigidBody3DComponent>().connect<&Impl::OnRuntimeEntitySignal>(this));
			m_RegistryConnections.push_back(registry.on_construct<SoftBodyComponent>().connect<&Impl::OnRuntimeEntitySignal>(this));
			m_RegistryConnections.push_back(registry.on_destroy<SoftBodyComponent>().connect<&Impl::OnRuntimeEntitySignal>(this));
			m_RegistryConnections.push_back(registry.on_construct<RagdollComponent>().connect<&Impl::OnRuntimeEntitySignal>(this));
			m_RegistryConnections.push_back(registry.on_destroy<RagdollComponent>().connect<&Impl::OnRuntimeEntitySignal>(this));
			m_RegistryConnections.push_back(registry.on_construct<BoxCollider3DComponent>().connect<&Impl::OnCollider3DSignal>(this));
			m_RegistryConnections.push_back(registry.on_destroy<BoxCollider3DComponent>().connect<&Impl::OnCollider3DSignal>(this));
			m_RegistryConnections.push_back(registry.on_construct<SphereCollider3DComponent>().connect<&Impl::OnCollider3DSignal>(this));
			m_RegistryConnections.push_back(registry.on_destroy<SphereCollider3DComponent>().connect<&Impl::OnCollider3DSignal>(this));
			m_RegistryConnections.push_back(registry.on_construct<CapsuleCollider3DComponent>().connect<&Impl::OnCollider3DSignal>(this));
			m_RegistryConnections.push_back(registry.on_destroy<CapsuleCollider3DComponent>().connect<&Impl::OnCollider3DSignal>(this));
		}

		void RefreshOrphan3DColliderSnapshot(const entt::registry& registry) const
		{
			m_HasOrphan3DColliders = false;
			m_Orphan3DCollidersDirty = false;
			for (const entt::entity e : registry.view<BoxCollider3DComponent>())
				if (!registry.all_of<RigidBody3DComponent>(e)) { m_HasOrphan3DColliders = true; return; }
			for (const entt::entity e : registry.view<SphereCollider3DComponent>())
				if (!registry.all_of<RigidBody3DComponent>(e)) { m_HasOrphan3DColliders = true; return; }
			for (const entt::entity e : registry.view<CapsuleCollider3DComponent>())
				if (!registry.all_of<RigidBody3DComponent>(e)) { m_HasOrphan3DColliders = true; return; }
		}

		bool HasAll3DCollidersInBVH() const
		{
			if (!m_Scene) return false;
			if (m_Orphan3DCollidersDirty)
			{
				const entt::registry& registry = static_cast<const Scene&>(*m_Scene).GetRegistry();
				RefreshOrphan3DColliderSnapshot(registry);
			}
			return !m_HasOrphan3DColliders;
		}
		void Start(Scene& scene)
		{
			m_Scene = &scene;
			m_ElapsedTime = 0.0f;
			m_System.Init(kMaxBodies, /*inNumBodyMutexes=*/0, kMaxBodyPairs, kMaxContactConstraints,
				*this, *this, *this);
			m_System.SetGravity(JPH::Vec3(0.0f, m_Gravity, 0.0f));
			m_System.SetContactListener(this);

			auto& registry = const_cast<entt::registry&>(static_cast<const Scene&>(scene).GetRegistry());
			JPH::BodyInterface& bodyInterface = m_System.GetBodyInterface();

			// Bulk body preparation for O(N log N) BroadPhase BVH construction
			std::vector<JPH::BodyID> batchStaticIds;
			std::vector<JPH::BodyID> batchDynamicIds;
			const auto rigidBodies = registry.view<RigidBody3DComponent>();
			for (const entt::entity entity : rigidBodies)
			{
				// Skip Ragdoll/SoftBody-owned entities and already-fractured Destructible parents
				if (registry.all_of<RagdollComponent>(entity) || registry.all_of<SoftBodyComponent>(entity))
					continue;
				if (const auto* dest = registry.try_get<DestructibleComponent>(entity); dest && dest->IsFractured != 0)
					continue;
				const auto& rb = rigidBodies.get<RigidBody3DComponent>(entity);
				if (rb.Type == RigidBody3DComponent::MotionType::Static)
					CreateSingleRigidBody(registry, entity, &batchStaticIds);
				else
					CreateSingleRigidBody(registry, entity, &batchDynamicIds);
			}

			CreateTerrainHeightFields(registry, &batchStaticIds);

			if (!batchStaticIds.empty())
			{
				JPH::BodyInterface::AddState state = bodyInterface.AddBodiesPrepare(
					batchStaticIds.data(), static_cast<int>(batchStaticIds.size()));
				bodyInterface.AddBodiesFinalize(
					batchStaticIds.data(), static_cast<int>(batchStaticIds.size()),
					state, JPH::EActivation::DontActivate);
			}
			if (!batchDynamicIds.empty())
			{
				JPH::BodyInterface::AddState state = bodyInterface.AddBodiesPrepare(
					batchDynamicIds.data(), static_cast<int>(batchDynamicIds.size()));
				bodyInterface.AddBodiesFinalize(
					batchDynamicIds.data(), static_cast<int>(batchDynamicIds.size()),
					state, JPH::EActivation::Activate);
			}

			for (const entt::entity entity : registry.view<SoftBodyComponent>())
				CreateSoftBodyForEntity(registry, entity);
			for (const entt::entity entity : registry.view<RagdollComponent>())
				CreateRagdollForEntity(registry, entity);

			SyncBodyLayers(registry);
			m_System.OptimizeBroadPhase();
			RefreshOrphan3DColliderSnapshot(registry);
			m_RuntimeEntitiesDirty = false;
			ConnectRegistrySignals(registry);

			m_JointSubGroups.clear();
			m_FreeJointSubGroups.clear();
			m_NextJointSubGroup = 0;
			m_JointSubGroupCapacity = std::max<JPH::uint>(64u, static_cast<JPH::uint>(m_Bodies.size() + 256u));
			m_JointCollisionFilter = new JPH::GroupFilterTable(m_JointSubGroupCapacity);
		}

		void Stop()
		{
			m_RegistryConnections.clear();
			m_PreviouslyActiveSoftBodyRawIds.clear();
			DestroyAllJoints();
			m_JointCollisionFilter = nullptr;
			JPH::BodyInterface& bodyInterface = m_System.GetBodyInterface();

			for (auto& [entity, ragdoll] : m_Ragdolls)
			{
				for (auto& c : ragdoll.Constraints)
					if (c) m_System.RemoveConstraint(c);
				for (const JPH::BodyID& bid : ragdoll.LimbBodies)
				{
					if (bid.IsInvalid()) continue;
					if (bodyInterface.IsAdded(bid)) bodyInterface.RemoveBody(bid);
					bodyInterface.DestroyBody(bid);
				}
			}
			m_Ragdolls.clear();

			for (auto& [entity, sb] : m_SoftBodies)
			{
				if (sb.BodyId.IsInvalid()) continue;
				if (bodyInterface.IsAdded(sb.BodyId)) bodyInterface.RemoveBody(sb.BodyId);
				bodyInterface.DestroyBody(sb.BodyId);
			}
			m_SoftBodies.clear();

			for (const JPH::BodyID& tbid : m_TerrainBodies)
			{
				if (tbid.IsInvalid()) continue;
				if (bodyInterface.IsAdded(tbid)) bodyInterface.RemoveBody(tbid);
				bodyInterface.DestroyBody(tbid);
			}
			m_TerrainBodies.clear();

			for (const auto& [entity, bodyId] : m_Bodies)
			{
				if (bodyId.IsInvalid()) continue;
				if (bodyInterface.IsAdded(bodyId)) bodyInterface.RemoveBody(bodyId);
				bodyInterface.DestroyBody(bodyId);
			}
			m_Bodies.clear();
			m_InitialPoses.clear();
			m_SuspendedBodies.clear();
			m_BodyEntities.clear();
			m_BodySensors.clear();
			m_BodyMaterials.clear();
			m_FilterEntries.clear();
			m_KinematicBodies.clear();
			m_EntityToFilterIdx.clear();
			for (ContactShard& shard : m_ContactShards) { shard.Contacts.clear(); shard.Triggers.clear(); }
			m_SpawnedDebris.clear();
			m_PreviouslyActiveBodyRawIds.clear();
			m_JointSubGroups.clear();
			m_JointRecords.clear();
			m_PendingContacts.clear();
			m_PendingContactIndex.clear();
			m_PendingTriggers.clear();
			m_PendingTriggerSet.clear();
			m_JobSystemMulti.reset();
			m_Scene = nullptr;
		}

		JPH::JobSystem* SelectJobSystem()
		{
			if (!PhysicsSettings::Get().Multithreaded)
				return &m_JobSystem;
			if (!JobSystem::ParallelAllowed())
				return &m_JobSystem;
			if (!m_JobSystemMulti)
				m_JobSystemMulti = std::make_unique<PhysicsJobSystem>(kMaxPhysicsBarriers, kMaxJobs);
			if (m_JobSystemMulti->IsUsable())
				return m_JobSystemMulti.get();
			return &m_JobSystem;
		}

		bool IsMultithreadedSelected() const
		{
			return m_JobSystemMulti != nullptr && m_JobSystemMulti->IsUsable() &&
				PhysicsSettings::Get().Multithreaded;
		}
		void EnsureRuntimeEntitiesSynced(entt::registry& registry)
		{
			if (!m_RuntimeEntitiesDirty) return;
			m_RuntimeEntitiesDirty = false;

			// Prune Jolt bodies whose entities/components were destroyed
			std::vector<entt::entity> removedBodies;
			for (const auto& [entity, bid] : m_Bodies)
				if (!registry.valid(entity) || !registry.all_of<RigidBody3DComponent>(entity))
					removedBodies.push_back(entity);
			for (const entt::entity e : removedBodies)
				DestroyBody(e);

			for (const entt::entity entity : registry.view<RigidBody3DComponent, TransformComponent>())
			{
				if (registry.all_of<RagdollComponent>(entity) || registry.all_of<SoftBodyComponent>(entity))
					continue;
				if (const auto* dest = registry.try_get<DestructibleComponent>(entity); dest && dest->IsFractured != 0)
					continue;
				if (m_Bodies.find(entity) == m_Bodies.end())
					CreateSingleRigidBody(registry, entity, nullptr);
			}
			for (const entt::entity entity : registry.view<SoftBodyComponent, TransformComponent>())
			{
				if (m_SoftBodies.find(entity) == m_SoftBodies.end())
					CreateSoftBodyForEntity(registry, entity);
			}
			for (const entt::entity entity : registry.view<RagdollComponent, TransformComponent>())
			{
				if (m_Ragdolls.find(entity) == m_Ragdolls.end())
					CreateRagdollForEntity(registry, entity);
			}
			if (m_Orphan3DCollidersDirty)
				RefreshOrphan3DColliderSnapshot(registry);
		}

		// Keep handles, shapes and authored properties stable while an exercise or
		// streamed data layer is hidden. Parked bodies cannot push active objects.
		bool InActiveLayer(entt::entity entity) const
		{
			return m_Scene && static_cast<const Scene&>(*m_Scene).GetRegistry().valid(entity)
				&& m_Scene->IsEntityInActiveDataLayers(entity);
		}

		bool CanSimulate(entt::entity entity, const JPH::BodyID& id) const
		{
			// Layer edits and script calls can occur between fixed steps. Check
			// both the requested state and actual broadphase membership.
			return InActiveLayer(entity) && !id.IsInvalid() && m_System.GetBodyInterface().IsAdded(id);
		}

		void SyncBodyLayers(const entt::registry& registry)
		{
			// A component's DataLayerMask can change directly, without a change
			// to the scene mask or a structural signal. The all-visible case is O(1).
			if (m_Scene->GetActiveDataLayers() == ~uint32_t{0} && m_SuspendedBodies.empty()) return;
			auto& bodies = m_System.GetBodyInterface();
			bool changed = false;
			for (const auto& [raw, entity] : m_BodyEntities)
			{
				if (!registry.valid(entity)) continue;
				const bool active = m_Scene->IsEntityInActiveDataLayers(entity);
				const auto saved = m_SuspendedBodies.find(raw);
				if (active == (saved == m_SuspendedBodies.end())) continue;
				const JPH::BodyID id(raw);
				const auto motion = bodies.GetMotionType(id);
				const auto root = m_Bodies.find(entity);
				const auto* transform = root != m_Bodies.end() && root->second == id
					? registry.try_get<TransformComponent>(entity) : nullptr;
				TransformComponent world;
				if (transform)
				{
					world = *transform;
					if (!WorldTransform(registry, entity, world))
					{
						if (active) continue;
						transform = nullptr;
					}
					else transform = &world;
				}
				const bool dynamicRigid = motion == JPH::EMotionType::Dynamic
					&& bodies.GetBodyType(id) == JPH::EBodyType::RigidBody;
				changed = true;
				if (!active)
				{
					auto& snapshot = m_SuspendedBodies[raw];
					if (dynamicRigid)
					{
						JPH::Vec3 linear, angular;
						bodies.GetLinearAndAngularVelocity(id, linear, angular);
						snapshot.Linear = ToGlmVec3(linear);
						snapshot.Angular = ToGlmVec3(angular);
					}
					if (transform)
					{
						snapshot.Location = transform->Location;
						snapshot.Rotation = transform->Rotation;
					}
					bodies.RemoveBody(id);
					continue;
				}

				const auto& snapshot = saved->second;
				// Only an ordinary rigid body is anchored at the entity transform.
				// Teleport before insertion, never sweep a hidden kinematic edit.
				if (transform && (!dynamicRigid || transform->Location != snapshot.Location || transform->Rotation != snapshot.Rotation))
					bodies.SetPositionAndRotation(id, ToJoltPosition(transform->Location),
						ToJoltQuat(transform->Rotation), JPH::EActivation::DontActivate);
				bodies.AddBody(id, motion == JPH::EMotionType::Static
					? JPH::EActivation::DontActivate : JPH::EActivation::Activate);
				if (dynamicRigid)
					bodies.SetLinearAndAngularVelocity(id, ToJoltVec3(snapshot.Linear), ToJoltVec3(snapshot.Angular));
				m_SuspendedBodies.erase(saved);
			}
			if (!changed) return;

			// A two-body constraint is active if either endpoint is awake. Never
			// let it build an island with an endpoint outside the broadphase.
			for (auto& joint : m_JointRecords)
			{
				if (!joint.Constraint) continue;
				const auto a = m_Bodies.find(joint.Owner), b = m_Bodies.find(joint.Other);
				const bool liveA = a != m_Bodies.end() && CanSimulate(joint.Owner, a->second);
				const bool liveB = b != m_Bodies.end() && CanSimulate(joint.Other, b->second);
				const bool enabled = liveA && liveB;
				if (joint.Constraint->GetEnabled() == enabled) continue;
				joint.Constraint->SetEnabled(enabled);
				joint.Constraint->ResetWarmStart();
				if (liveA && bodies.GetMotionType(a->second) == JPH::EMotionType::Dynamic) bodies.ActivateBody(a->second);
				if (liveB && bodies.GetMotionType(b->second) == JPH::EMotionType::Dynamic) bodies.ActivateBody(b->second);
			}
		}

		void PushKinematicTransforms(const entt::registry& registry, float deltaSeconds)
		{
			if (m_KinematicBodies.empty()) return;
			const float dt = std::max(1e-4f, deltaSeconds);
			JPH::BodyInterface& bodyInterface = m_System.GetBodyInterface();
			for (const auto& [entity, bodyId] : m_KinematicBodies)
			{
				if (!CanSimulate(entity, bodyId)) continue;
				const auto* transform = registry.try_get<TransformComponent>(entity);
				if (!transform) continue;
				auto world = *transform;
				if (!WorldTransform(registry, entity, world)) continue;
				bodyInterface.MoveKinematic(bodyId, ToJoltPosition(world.Location),
					ToJoltQuat(world.Rotation), dt);
			}
		}

		void StepBuoyancy(const entt::registry& registry, float deltaSeconds)
		{
			JPH::BodyInterface& bodyInterface = m_System.GetBodyInterface();
			const JPH::Vec3 gravityVec = m_System.GetGravity();

			struct WaterVolumeSnapshot
			{
				glm::vec3 Center;
				glm::quat InvRotation;
				float HalfX;
				float HalfZ;
				float Depth;
				WaterBodyComponent Comp;
			};
			std::vector<WaterVolumeSnapshot> waters;
			for (const entt::entity we : registry.view<TransformComponent, WaterBodyComponent>())
			{
				if (!m_Scene->IsEntityInActiveDataLayers(we)) continue;
				const auto& wt = registry.get<TransformComponent>(we);
				const auto& wc = registry.get<WaterBodyComponent>(we);
				if (!wc.EnableBuoyancy) continue;
				WaterVolumeSnapshot snap;
				snap.Center = wt.Location;
				snap.InvRotation = glm::conjugate(glm::normalize(wt.Rotation));
				snap.HalfX = std::max(0.5f, std::abs(wt.Scale.x) * 0.5f);
				snap.HalfZ = std::max(0.5f, std::abs(wt.Scale.z) * 0.5f);
				snap.Depth = std::max(4.0f, std::abs(wt.Scale.y) * 10.0f);
				snap.Comp = wc;
				waters.push_back(snap);
			}

			// 1. Entities with explicit BuoyancyComponent
			for (const entt::entity entity : registry.view<RigidBody3DComponent, BuoyancyComponent>())
			{
				const auto it = m_Bodies.find(entity);
				if (it == m_Bodies.end() || !CanSimulate(entity, it->second)) continue;
				const JPH::BodyID bodyId = it->second;
				if (bodyInterface.GetMotionType(bodyId) != JPH::EMotionType::Dynamic) continue;

				const auto& buoyancy = registry.get<BuoyancyComponent>(entity);
				const glm::vec3 bodyPos = ToGlm(bodyInterface.GetCenterOfMassPosition(bodyId));

				float surfaceY = buoyancy.WaterLevelY;
				glm::vec3 surfaceNormal(0.0f, 1.0f, 0.0f);
				glm::vec3 fluidVel = buoyancy.FlowVelocity;

				for (const auto& water : waters)
				{
					const glm::vec3 localPt = water.InvRotation * (bodyPos - water.Center);
					if (std::abs(localPt.x) <= water.HalfX && std::abs(localPt.z) <= water.HalfZ)
					{
						surfaceY = water.Center.y + WaterSimulation::SampleWaveHeight(bodyPos.x, bodyPos.z, m_ElapsedTime, water.Comp);
						surfaceNormal = WaterSimulation::SampleWaveNormal(bodyPos.x, bodyPos.z, m_ElapsedTime, water.Comp);
						break;
					}
				}

				const float effectiveBuoyancy = std::max(0.0f, buoyancy.BuoyancyScale * (buoyancy.FluidDensity / 1000.0f));
				bodyInterface.ApplyBuoyancyImpulse(
					bodyId,
					JPH::RVec3(bodyPos.x, surfaceY, bodyPos.z),
					ToJoltVec3(glm::normalize(surfaceNormal)),
					effectiveBuoyancy,
					std::max(0.0f, buoyancy.LinearDrag),
					std::max(0.0f, buoyancy.AngularDrag),
					ToJoltVec3(fluidVel),
					gravityVec,
					deltaSeconds);
			}

			// 2. O(log N) Jolt BVH query for dynamic bodies inside active WaterBodyComponent volumes
			if (!waters.empty())
			{
				std::unordered_set<entt::entity> processed;
				for (const auto& water : waters)
				{
					const float halfY = water.Depth * 0.5f;
					JPH::BoxShape waterBox(JPH::Vec3(water.HalfX, halfY, water.HalfZ));
					std::vector<entt::entity> candidates;
					const glm::vec3 boxCenter(water.Center.x, water.Center.y - halfY + 2.0f, water.Center.z);
					CollideShapeOverlapBVH(&waterBox, boxCenter, 0xFFFFFFFFu, candidates);

					for (const entt::entity entity : candidates)
					{
						if (!processed.insert(entity).second) continue;
						if (!registry.valid(entity)) continue;
						if (registry.all_of<BuoyancyComponent>(entity) || registry.all_of<WaterBodyComponent>(entity))
							continue;
						const auto it = m_Bodies.find(entity);
						if (it == m_Bodies.end() || !CanSimulate(entity, it->second)) continue;
						const JPH::BodyID bodyId = it->second;
						if (bodyInterface.GetMotionType(bodyId) != JPH::EMotionType::Dynamic) continue;

						const glm::vec3 bodyPos = ToGlm(bodyInterface.GetCenterOfMassPosition(bodyId));
						const glm::vec3 localPt = water.InvRotation * (bodyPos - water.Center);
						if (std::abs(localPt.x) > water.HalfX || std::abs(localPt.z) > water.HalfZ)
							continue;

						const float surfaceY = water.Center.y + WaterSimulation::SampleWaveHeight(bodyPos.x, bodyPos.z, m_ElapsedTime, water.Comp);
						const glm::vec3 surfaceNormal = WaterSimulation::SampleWaveNormal(bodyPos.x, bodyPos.z, m_ElapsedTime, water.Comp);
						const float buoyancyRatio = std::max(0.1f, water.Comp.FluidDensity / 1000.0f * 1.15f);
						bodyInterface.ApplyBuoyancyImpulse(
							bodyId,
							JPH::RVec3(bodyPos.x, surfaceY, bodyPos.z),
							ToJoltVec3(glm::normalize(surfaceNormal)),
							buoyancyRatio,
							std::max(0.2f, water.Comp.FluidDamping),
							std::max(0.2f, water.Comp.FluidDamping * 0.5f),
							JPH::Vec3::sZero(),
							gravityVec,
							deltaSeconds);
					}
				}
			}
		}

		void StepVehicles(entt::registry& registry, float deltaSeconds)
		{
			if (deltaSeconds <= 0.0f) return;
			JPH::BodyInterface& bodyInterface = m_System.GetBodyInterface();
			const JPH::NarrowPhaseQuery& query = m_System.GetNarrowPhaseQuery();

			for (const entt::entity entity : registry.view<RigidBody3DComponent, VehicleComponent>())
			{
				auto& vehicle = registry.get<VehicleComponent>(entity);
				if (vehicle.Enabled == 0)
					continue;
				const auto it = m_Bodies.find(entity);
				if (it == m_Bodies.end() || !CanSimulate(entity, it->second))
					continue;
				const JPH::BodyID chassisId = it->second;
				if (bodyInterface.GetMotionType(chassisId) != JPH::EMotionType::Dynamic)
					continue;

				JPH::RVec3 jPos;
				JPH::Quat jRot;
				bodyInterface.GetPositionAndRotation(chassisId, jPos, jRot);
				const glm::vec3 chassisPos = ToGlm(jPos);
				const glm::quat chassisRot = ToGlmQuat(jRot);
				const glm::vec3 chassisRight = glm::normalize(chassisRot * glm::vec3(1.0f, 0.0f, 0.0f));
				const glm::vec3 chassisUp = glm::normalize(chassisRot * glm::vec3(0.0f, 1.0f, 0.0f));
				const glm::vec3 chassisForward = glm::normalize(chassisRot * glm::vec3(0.0f, 0.0f, 1.0f));

				const glm::vec3 linVel = ToGlmVec3(bodyInterface.GetLinearVelocity(chassisId));
				const glm::vec3 angVel = ToGlmVec3(bodyInterface.GetAngularVelocity(chassisId));
				const auto& rb = registry.get<RigidBody3DComponent>(entity);
				const float chassisMass = std::max(10.0f, rb.Mass);
				const float cornerMass = chassisMass * 0.25f;

				const float halfWheelbase = std::max(0.25f, vehicle.Wheelbase * 0.5f);
				const float halfTrack = std::max(0.25f, vehicle.TrackWidth * 0.5f);
				const float wheelRadius = std::max(0.08f, vehicle.WheelRadius);
				const float restLen = std::max(0.05f, vehicle.SuspensionRestLength);
				const float maxRayLen = restLen + wheelRadius;

				const float omega = 2.0f * 3.14159265358979323846f * std::clamp(vehicle.SuspensionFrequency, 0.5f, 10.0f);
				const float stiffness = cornerMass * omega * omega;
				const float damping = 2.0f * cornerMass * std::clamp(vehicle.SuspensionDamping, 0.1f, 2.0f) * omega;

				const float steerAngleRad = glm::radians(std::clamp(vehicle.MaxSteerAngleDeg, 5.0f, 60.0f)) *
					std::clamp(vehicle.SteerInput, -1.0f, 1.0f);
				const float throttle = std::clamp(vehicle.ThrottleInput, -1.0f, 1.0f);
				const float brake = std::clamp(vehicle.BrakeInput, 0.0f, 1.0f);

				const glm::vec3 wheelLocalOffsets[4] = {
					glm::vec3(-halfTrack, 0.0f,  halfWheelbase), // Front-Left
					glm::vec3( halfTrack, 0.0f,  halfWheelbase), // Front-Right
					glm::vec3(-halfTrack, 0.0f, -halfWheelbase), // Rear-Left
					glm::vec3( halfTrack, 0.0f, -halfWheelbase)  // Rear-Right
				};

								struct VehicleRayBodyFilter final : public JPH::BodyFilter
				{
					JPH::BodyID IgnoreId;
					explicit VehicleRayBodyFilter(JPH::BodyID id) : IgnoreId(id) {}
					bool ShouldCollide(const JPH::BodyID& inBodyID) const override { return inBodyID != IgnoreId; }
					bool ShouldCollideLocked(const JPH::Body& inBody) const override { return inBody.GetID() != IgnoreId && !inBody.IsSensor(); }
				};
				const VehicleRayBodyFilter ignoreChassis(chassisId);
				uint8_t groundedCount = 0;

				for (int w = 0; w < 4; ++w)
				{
					const bool isFront = (w < 2);
					const bool isDriven = (vehicle.DriveMode == 0) ||
						(vehicle.DriveMode == 1 && !isFront) ||
						(vehicle.DriveMode == 2 && isFront);

					const glm::vec3 attachWorld = chassisPos + chassisRot * wheelLocalOffsets[w];
					const JPH::RRayCast ray(ToJoltPosition(attachWorld), ToJoltVec3(-chassisUp * maxRayLen));
					JPH::RayCastResult hit;

					if (!query.CastRay(ray, hit, {}, {}, ignoreChassis))
						continue;

					const float hitDist = hit.mFraction * maxRayLen;
					const float currentLen = std::max(0.0f, hitDist - wheelRadius);
					if (currentLen > restLen)
						continue;

					++groundedCount;
					const float compression = restLen - currentLen;
					const glm::vec3 contactPoint = attachWorld - chassisUp * hitDist;
					const glm::vec3 r = contactPoint - chassisPos;
					const glm::vec3 pointVel = linVel + glm::cross(angVel, r);

					// 1. Second-order spring-damper vertical suspension force
					const float velAlongUp = glm::dot(pointVel, chassisUp);
					const float suspForce = std::max(0.0f, stiffness * compression - damping * velAlongUp);
					glm::vec3 totalWheelForce = chassisUp * suspForce;

					// 2. Steered wheel frame (front wheels steer around chassisUp)
					const glm::quat steerRot = isFront ? glm::angleAxis(steerAngleRad, chassisUp) : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
					const glm::vec3 wheelForward = glm::normalize(steerRot * chassisForward);
					const glm::vec3 wheelRight = glm::normalize(steerRot * chassisRight);

					const float vLong = glm::dot(pointVel, wheelForward);
					const float vLat = glm::dot(pointVel, wheelRight);

					// 3. Longitudinal traction + braking force clamped by tire grip
					float driveForce = 0.0f;
					if (isDriven && std::abs(throttle) > 1e-4f)
					{
						const float drivenCount = (vehicle.DriveMode == 0) ? 4.0f : 2.0f;
						driveForce = (throttle * vehicle.MaxEngineTorque / drivenCount) / wheelRadius;
					}
					if (brake > 1e-4f && std::abs(vLong) > 1e-3f)
					{
						const float brakeForceMag = (brake * vehicle.MaxBrakeTorque * 0.25f) / wheelRadius;
						const float maxStopForce = cornerMass * std::abs(vLong) / deltaSeconds;
						driveForce += (vLong > 0.0f ? -1.0f : 1.0f) * std::min(brakeForceMag, maxStopForce);
					}
					else if (std::abs(throttle) <= 1e-4f)
					{
						// Gentle rolling resistance
						driveForce -= vLong * cornerMass * 0.35f;
					}

					const float maxLongForce = std::max(0.1f, vehicle.TireLongitudinalGrip) * suspForce;
					driveForce = std::clamp(driveForce, -maxLongForce, maxLongForce);
					totalWheelForce += wheelForward * driveForce;

					// 4. Lateral cornering friction impulse opposing lateral slip
					const float desiredLatForce = -(vLat * cornerMass * std::max(0.1f, vehicle.TireLateralGrip) * 6.0f);
					const float maxLatForce = std::max(0.1f, vehicle.TireLateralGrip) * suspForce;
					const float latForce = std::clamp(desiredLatForce, -maxLatForce, maxLatForce);
					totalWheelForce += wheelRight * latForce;

					// Apply combined wheel impulse at contact patch (slightly raised toward CG to prevent unrealistic rollover)
					const glm::vec3 forceApplicationPoint = glm::mix(contactPoint, attachWorld, 0.5f);
					bodyInterface.AddImpulse(chassisId, ToJoltVec3(totalWheelForce * deltaSeconds), ToJoltPosition(forceApplicationPoint));
				}

				const bool driverActive = (std::abs(throttle) > 1e-4f || std::abs(vehicle.SteerInput) > 1e-4f || brake > 1e-4f);
				if (groundedCount > 0 && (driverActive || glm::length(linVel) > 0.05f || glm::length(angVel) > 0.05f))
					bodyInterface.ActivateBody(chassisId);

				vehicle.GroundedWheels = groundedCount;
				vehicle.CurrentSpeedKmh = glm::dot(linVel, chassisForward) * 3.6f;
			}
		}

		void StepRagdolls(entt::registry& registry, float deltaSeconds)
		{
			if (deltaSeconds <= 0.0f) return;
			JPH::BodyInterface& bodyInterface = m_System.GetBodyInterface();

			for (auto& [entity, inst] : m_Ragdolls)
			{
				if (!registry.valid(entity)) continue;
				auto* comp = registry.try_get<RagdollComponent>(entity);
				if (!comp || inst.LimbBodies.empty() || !CanSimulate(entity, inst.LimbBodies.front())) continue;

				// Sync comp->State across all articulated limbs (0=Kinematic, 1/2=Dynamic)
				const JPH::EMotionType desiredMotion = (comp->State == 0) ? JPH::EMotionType::Kinematic : JPH::EMotionType::Dynamic;
				for (const JPH::BodyID& bid : inst.LimbBodies)
				{
					if (bodyInterface.GetMotionType(bid) != desiredMotion)
					{
						bodyInterface.SetMotionType(bid, desiredMotion,
							desiredMotion == JPH::EMotionType::Dynamic ? JPH::EActivation::Activate : JPH::EActivation::DontActivate);
					}
				}

				// Apply pending pelvis impulse if dynamic (then clear to prevent repeat)
				if (comp->State >= 1 && glm::length(comp->PelvisImpulse) > 1e-4f)
				{
					bodyInterface.AddImpulse(inst.LimbBodies[0], ToJoltVec3(comp->PelvisImpulse));
					comp->PelvisImpulse = glm::vec3(0.0f);
				}

				// Powered active ragdoll PD pose motor
				if (comp->State == 2 && comp->PoseStiffness > 0.0f)
				{
					const JPH::Quat targetRot = JPH::Quat::sIdentity();
					for (const JPH::BodyID& bid : inst.LimbBodies)
					{
						if (bodyInterface.GetMotionType(bid) != JPH::EMotionType::Dynamic) continue;
						const JPH::Quat curRot = bodyInterface.GetRotation(bid);
						JPH::Quat delta = targetRot * curRot.Conjugated();
						if (delta.GetW() < 0.0f) delta = -delta;
						JPH::Vec3 axis;
						float angle = 0.0f;
						delta.GetAxisAngle(axis, angle);
						const JPH::Vec3 angVel = bodyInterface.GetAngularVelocity(bid);
						const JPH::Vec3 torque = axis * (angle * comp->PoseStiffness) - angVel * comp->JointDamping;
						bodyInterface.AddAngularImpulse(bid, torque * deltaSeconds);
					}
				}

				// Compute max constraint anchor separation error across all ragdoll joints
				float maxSep = 0.0f;
				for (size_t i = 0; i < inst.ConstraintPairs.size(); ++i)
				{
					const auto [pIdx, cIdx] = inst.ConstraintPairs[i];
					const auto [aParent, aChild] = inst.ConstraintLocalAnchors[i];
					JPH::RVec3 pPos, cPos;
					JPH::Quat pRot, cRot;
					bodyInterface.GetPositionAndRotation(inst.LimbBodies[pIdx], pPos, pRot);
					bodyInterface.GetPositionAndRotation(inst.LimbBodies[cIdx], cPos, cRot);
					const glm::vec3 worldA = ToGlm(pPos) + ToGlmQuat(pRot) * aParent;
					const glm::vec3 worldB = ToGlm(cPos) + ToGlmQuat(cRot) * aChild;
					maxSep = std::max(maxSep, glm::distance(worldA, worldB));
				}
				comp->CurrentMaxSeparation = maxSep;
				comp->ActiveBoneCount = static_cast<uint8_t>(inst.LimbBodies.size());
			}
		}

		void StepSoftBodies(entt::registry& registry, float deltaSeconds)
		{
			if (deltaSeconds <= 0.0f) return;
			const JPH::BodyLockInterface& lockInterface = m_System.GetBodyLockInterface();

			for (auto& [entity, inst] : m_SoftBodies)
			{
				if (!CanSimulate(entity, inst.BodyId)) continue;
				auto* comp = registry.try_get<SoftBodyComponent>(entity);
				if (!comp) continue;

				JPH::BodyLockWrite lock(lockInterface, inst.BodyId);
				if (!lock.Succeeded()) continue;
				JPH::Body& body = lock.GetBody();
				auto* mp = static_cast<JPH::SoftBodyMotionProperties*>(body.GetMotionProperties());
				if (!mp) continue;

				mp->SetPressure(comp->ShapePreset == 2 ? 0.0f : std::max(0.0f, comp->Pressure));
				mp->SetNumIterations(std::clamp<uint32_t>(comp->SolverIterations, 1u, 20u));

				if (glm::length(comp->WindForce) > 1e-4f)
				{
					const JPH::Vec3 windDv = ToJoltVec3(comp->WindForce) * deltaSeconds;
					for (auto& v : mp->GetVertices())
					{
						if (v.mInvMass > 0.0f)
							v.mVelocity += windDv * v.mInvMass;
					}
					if (!body.IsActive())
						m_System.GetBodyInterfaceNoLock().ActivateBody(inst.BodyId);
				}

				const float curVol = std::fabs(mp->GetVolume());
				if (inst.InitialVolume > 1e-4f)
					comp->CurrentVolumeRatio = curVol / inst.InitialVolume;
			}
		}

		bool TriggerFracture(entt::entity entity, const glm::vec3& impactPoint,
			const glm::vec3& impactNormal, float impulseMagnitude)
		{
			if (!m_Scene) return false;
			auto& registry = const_cast<entt::registry&>(static_cast<const Scene&>(*m_Scene).GetRegistry());
			if (!InActiveLayer(entity)) return false;
			auto* dest = registry.try_get<DestructibleComponent>(entity);
			const auto* tr = registry.try_get<TransformComponent>(entity);
			if (!dest || !tr || dest->IsFractured != 0)
				return false;

			glm::vec3 parentLinVel(0.0f);
			glm::vec3 parentAngVel(0.0f);
			float parentMass = 10.0f;
			uint32_t parentLayer = 1u;
			uint32_t parentMask = 0xFFFFFFFFu;
			glm::vec3 baseHalfExtents = glm::max(glm::abs(tr->Scale) * 0.5f, glm::vec3(0.25f));
			if (const auto* box = registry.try_get<BoxCollider3DComponent>(entity))
				baseHalfExtents = glm::abs(box->HalfExtents) * glm::abs(tr->Scale);
			if (const auto* rb = registry.try_get<RigidBody3DComponent>(entity))
			{
				parentMass = std::max(0.5f, rb->Mass);
				parentLayer = rb->Layer;
				parentMask = rb->Mask;
			}

			const auto bodyIt = m_Bodies.find(entity);
			if (bodyIt != m_Bodies.end())
			{
				if (!CanSimulate(entity, bodyIt->second)) return false;
				JPH::BodyInterface& bodyInterface = m_System.GetBodyInterface();
				parentLinVel = ToGlmVec3(bodyInterface.GetLinearVelocity(bodyIt->second));
				parentAngVel = ToGlmVec3(bodyInterface.GetAngularVelocity(bodyIt->second));
			}

			const glm::vec3 parentPos = tr->Location;
			const glm::quat parentRot = tr->Rotation;
			const uint8_t count = std::clamp<uint8_t>(dest->ChunkCount, 4u, 32u);
			const float chunkMass = std::max(0.1f, (parentMass / static_cast<float>(count)) * std::max(0.1f, dest->ChunkMassScale));
			const glm::vec3 normImpact = glm::length(impactNormal) > 1e-4f ? glm::normalize(impactNormal) : glm::vec3(0.0f, 1.0f, 0.0f);

			dest->IsFractured = 1;
			dest->LastImpactNormal = normImpact;
			dest->AccumulatedDamage += std::max(0.0f, impulseMagnitude);

			// Capture intact visual material/color before hiding parent mesh
			bool parentHadMesh = false;
			MeshRendererComponent parentMeshTemplate;
			if (const auto* pm = registry.try_get<MeshRendererComponent>(entity))
			{
				parentHadMesh = true;
				parentMeshTemplate = *pm;
				registry.remove<MeshRendererComponent>(entity);
			}

			// Remove the intact Jolt body so debris chunks do not collide with the shattered parent
			DestroyBody(entity);

			// Deterministic Voronoi cell grid partitioning inside parent bounding volume
			uint32_t rng = dest->FractureSeed != 0u ? dest->FractureSeed : 1337u;
			auto nextRand01 = [&rng]() -> float {
				rng ^= rng << 13;
				rng ^= rng >> 17;
				rng ^= rng << 5;
				return static_cast<float>(rng & 0x00FFFFFFu) / static_cast<float>(0x01000000u);
			};

			const float cellScale = std::pow(1.0f / static_cast<float>(count), 1.0f / 3.0f);
			const glm::vec3 chunkHalf = glm::max(baseHalfExtents * cellScale * 0.85f, glm::vec3(0.08f));
			const float spreadRadius = std::max(0.1f, std::min(dest->FractureRadius, MaxComponent(baseHalfExtents)));

			uint8_t spawned = 0;
			JPH::BodyInterface& bodyInterface = m_System.GetBodyInterface();

			for (uint8_t i = 0; i < count; ++i)
			{
				const float rx = (nextRand01() * 2.0f - 1.0f);
				const float ry = (nextRand01() * 2.0f - 1.0f);
				const float rz = (nextRand01() * 2.0f - 1.0f);
				glm::vec3 localOffset(rx * baseHalfExtents.x * 0.65f, ry * baseHalfExtents.y * 0.65f, rz * baseHalfExtents.z * 0.65f);
				if (glm::length(localOffset) < 1e-3f)
					localOffset = glm::vec3(0.1f * static_cast<float>(i + 1), 0.1f, 0.0f);

				const glm::vec3 chunkWorldPos = parentPos + parentRot * localOffset;
				glm::vec3 radialDir = chunkWorldPos - impactPoint;
				if (glm::length(radialDir) < 1e-3f)
					radialDir = glm::normalize(localOffset);
				else
					radialDir = glm::normalize(radialDir);

				const entt::entity debrisHandle = registry.create();
				registry.emplace<UUIDComponent>(debrisHandle, UUID());
				registry.emplace<TagComponent>(debrisHandle).Tag = StringPool::Get().InternName("FractureDebris_" + std::to_string(i));
				auto& dTr = registry.emplace<TransformComponent>(debrisHandle);
				dTr.Location = chunkWorldPos;
				dTr.Rotation = parentRot;
				dTr.Scale = chunkHalf * 2.0f;

				auto& dBox = registry.emplace<BoxCollider3DComponent>(debrisHandle);
				dBox.HalfExtents = glm::vec3(0.5f, 0.5f, 0.5f);

				auto& dMesh = registry.emplace<MeshRendererComponent>(debrisHandle);
				if (parentHadMesh)
				{
					dMesh.Primitive = MeshRendererComponent::PrimitiveShape::Cube;
					dMesh.Color = parentMeshTemplate.Color;
					dMesh.Material = parentMeshTemplate.Material;
				}
				else
				{
					dMesh.Primitive = MeshRendererComponent::PrimitiveShape::Cube;
					dMesh.Color = glm::vec4(0.75f, 0.72f, 0.68f, 1.0f);
				}

				auto& dRb = registry.emplace<RigidBody3DComponent>(debrisHandle);
				dRb.Type = RigidBody3DComponent::MotionType::Dynamic;
				dRb.Mass = chunkMass;
				dRb.Friction = 0.6f;
				dRb.Restitution = 0.25f;
				dRb.UseGravity = true;
				dRb.Layer = parentLayer;
				dRb.Mask = parentMask;
				const JPH::BodyID bid = CreateSingleRigidBody(registry, debrisHandle, nullptr);
				if (!bid.IsInvalid())
				{
					const glm::vec3 inheritedVel = parentLinVel * dest->InheritVelocityScale +
						glm::cross(parentAngVel, chunkWorldPos - parentPos);
					const glm::vec3 blastVel = (radialDir * 0.7f + normImpact * 0.3f) *
						(dest->ExplosionImpulse * (0.65f + 0.7f * nextRand01()) / std::max(0.5f, spreadRadius));
					bodyInterface.SetLinearVelocity(bid, ToJoltVec3(inheritedVel + blastVel));
					bodyInterface.SetAngularVelocity(bid, ToJoltVec3(glm::vec3(
						(nextRand01() - 0.5f) * 6.0f,
						(nextRand01() - 0.5f) * 6.0f,
						(nextRand01() - 0.5f) * 6.0f)));
					++spawned;
					if (dest->DebrisLifetime > 0.0f)
						m_SpawnedDebris.push_back(DebrisTrack { debrisHandle, dest->DebrisLifetime });
				}
			}

			dest->SpawnedDebrisCount = spawned;
			return spawned > 0;
		}

		void StepDestructibles(entt::registry& registry, float deltaSeconds)
		{
			// 1. Evaluate pending contact impacts against intact DestructibleComponents
			struct PendingFractureCmd
			{
				entt::entity Target;
				glm::vec3 Point;
				glm::vec3 Normal;
				float Impulse;
			};
			std::vector<PendingFractureCmd> toFracture;

			JPH::BodyInterface& bodyInterface = m_System.GetBodyInterface();
			for (const auto& contact : m_PendingContacts)
			{
				if (contact.Phase != Physics::ContactPhase::Begin)
					continue;
				const auto checkEntity = [&](entt::entity target, entt::entity other, const glm::vec3& normalTowardTarget)
				{
					if (!registry.valid(target)) return;
					auto* dest = registry.try_get<DestructibleComponent>(target);
					if (!dest || dest->IsFractured != 0 || dest->TriggerOnImpact == 0) return;

					glm::vec3 vTarget(0.0f), vOther(0.0f);
					float mOther = 1.0f;
					if (const auto itT = m_Bodies.find(target); itT != m_Bodies.end())
						vTarget = ToGlmVec3(bodyInterface.GetLinearVelocity(itT->second));
					if (const auto itO = m_Bodies.find(other); itO != m_Bodies.end())
						vOther = ToGlmVec3(bodyInterface.GetLinearVelocity(itO->second));
					if (const auto* rbO = registry.try_get<RigidBody3DComponent>(other))
						mOther = std::max(0.5f, rbO->Mass);
					else if (const auto* rbT = registry.try_get<RigidBody3DComponent>(target))
						mOther = std::max(0.5f, rbT->Mass);

					const float relSpeed = glm::length(vOther - vTarget);
					const float impactImpulse = relSpeed * mOther;
					if (impactImpulse > 1.0f)
						dest->AccumulatedDamage += impactImpulse;

					if (dest->AccumulatedDamage >= dest->DamageThreshold)
					{
						toFracture.push_back(PendingFractureCmd { target, contact.Point, normalTowardTarget, impactImpulse });
					}
				};

				checkEntity(contact.EntityA, contact.EntityB, -contact.Normal);
				checkEntity(contact.EntityB, contact.EntityA, contact.Normal);
			}

			for (const auto& cmd : toFracture)
				TriggerFracture(cmd.Target, cmd.Point, cmd.Normal, cmd.Impulse);

			// 2. Despawn expired debris
			for (size_t i = 0; i < m_SpawnedDebris.size(); )
			{
				m_SpawnedDebris[i].RemainingLifetime -= deltaSeconds;
				if (m_SpawnedDebris[i].RemainingLifetime <= 0.0f)
				{
					const entt::entity e = m_SpawnedDebris[i].Entity;
					DestroyBody(e);
					if (registry.valid(e))
						registry.destroy(e);
					m_SpawnedDebris[i] = m_SpawnedDebris.back();
					m_SpawnedDebris.pop_back();
				}
				else
				{
					++i;
				}
			}
		}

		void StepForceFields(entt::registry& registry, float deltaSeconds)
		{
			if (deltaSeconds <= 0.0f) return;
			auto windView = registry.view<TransformComponent, LocalWindComponent>();
			if (windView.begin() == windView.end()) return;

			JPH::BodyInterface& bodyInterface = m_System.GetBodyInterface();
			const JPH::BodyLockInterface& lockInterface = m_System.GetBodyLockInterface();

			struct BlastFractureCmd { entt::entity Entity; glm::vec3 Origin; glm::vec3 Normal; float Impulse; };
			std::vector<BlastFractureCmd> blastFractures;

			for (const entt::entity windEntity : windView)
			{
				if (!m_Scene->IsEntityInActiveDataLayers(windEntity)) continue;
				const auto& wTr = windView.get<TransformComponent>(windEntity);
				auto& wind = windView.get<LocalWindComponent>(windEntity);
				const float radius = std::max(0.5f, wind.Radius);
				const float strength = std::max(0.0f, wind.Strength);
				if (strength <= 1e-4f) continue;

				const glm::vec3 center = wTr.Location;
				const glm::vec3 dirNorm = glm::length(wind.Direction) > 1e-4f
					? glm::normalize(wind.Direction)
					: glm::vec3(1.0f, 0.0f, 0.0f);
				const float decay = std::clamp(wind.Decay, 0.5f, 4.0f);
				const float impulseGain = (wind.ImpulseActive != 0) ? 25.0f : 8.0f;

				// O(log N) Jolt BVH sphere overlap for affected bodies
				JPH::SphereShape fieldShape(radius);
				std::vector<entt::entity> affected;
				CollideShapeOverlapBVH(&fieldShape, center, 0xFFFFFFFFu, affected);

				for (const entt::entity target : affected)
				{
					if (target == windEntity || !registry.valid(target)) continue;
					const auto it = m_Bodies.find(target);
					if (it == m_Bodies.end() || !CanSimulate(target, it->second)) continue;
					const JPH::BodyID bid = it->second;
					if (bodyInterface.GetMotionType(bid) != JPH::EMotionType::Dynamic) continue;

					const glm::vec3 bodyPos = ToGlm(bodyInterface.GetCenterOfMassPosition(bid));
					const glm::vec3 offset = bodyPos - center;
					const float dist = glm::length(offset);
					if (dist >= radius) continue;

					const float falloff = std::pow(std::clamp(1.0f - dist / radius, 0.0f, 1.0f), decay);
					glm::vec3 forceDir = dirNorm;
					if (wind.Type == LocalWindType::Radial)
					{
						forceDir = (dist > 1e-4f) ? (offset / dist) : glm::vec3(0.0f, 1.0f, 0.0f);
					}
					else if (wind.Type == LocalWindType::Vortex)
					{
						const glm::vec3 radial = (dist > 1e-4f) ? (offset / dist) : glm::vec3(1.0f, 0.0f, 0.0f);
						glm::vec3 tangent = glm::cross(dirNorm, radial);
						if (glm::length(tangent) > 1e-4f)
							forceDir = glm::normalize(tangent - radial * 0.2f);
					}

					const float impulseMag = strength * falloff * impulseGain * deltaSeconds;
					bodyInterface.AddImpulse(bid, ToJoltVec3(forceDir * impulseMag));

					if (wind.Type == LocalWindType::Radial && wind.ImpulseActive != 0)
					{
						if (auto* dest = registry.try_get<DestructibleComponent>(target); dest && dest->IsFractured == 0)
						{
							const float blastDamage = strength * falloff * 18.0f;
							dest->AccumulatedDamage += blastDamage;
							if (dest->AccumulatedDamage >= dest->DamageThreshold)
								blastFractures.push_back(BlastFractureCmd { target, center, forceDir, blastDamage });
						}
					}
				}

				// Couple wind field to active XPBD SoftBodies within radius
				for (auto& [sbEntity, sbInst] : m_SoftBodies)
				{
					if (!CanSimulate(sbEntity, sbInst.BodyId)) continue;
					JPH::BodyLockWrite lock(lockInterface, sbInst.BodyId);
					if (!lock.Succeeded()) continue;
					JPH::Body& body = lock.GetBody();
					const glm::vec3 sbPos = ToGlm(body.GetCenterOfMassPosition());
					const float dist = glm::distance(sbPos, center);
					if (dist >= radius) continue;
					const float falloff = std::pow(std::clamp(1.0f - dist / radius, 0.0f, 1.0f), decay);
					glm::vec3 forceDir = (wind.Type == LocalWindType::Radial && dist > 1e-4f)
						? glm::normalize(sbPos - center)
						: dirNorm;
					auto* mp = static_cast<JPH::SoftBodyMotionProperties*>(body.GetMotionProperties());
					if (!mp) continue;
					const JPH::Vec3 dv = ToJoltVec3(forceDir * (strength * falloff * 4.0f * deltaSeconds));
					for (auto& v : mp->GetVertices())
						if (v.mInvMass > 0.0f) v.mVelocity += dv * v.mInvMass;
					if (!body.IsActive())
						m_System.GetBodyInterfaceNoLock().ActivateBody(sbInst.BodyId);
				}
			}

			for (const auto& cmd : blastFractures)
				TriggerFracture(cmd.Entity, cmd.Origin, cmd.Normal, cmd.Impulse);
		}

		void Step(float deltaSeconds)
		{
			auto& registry = const_cast<entt::registry&>(static_cast<const Scene&>(*m_Scene).GetRegistry());
			m_ElapsedTime += deltaSeconds;

			EnsureRuntimeEntitiesSynced(registry);
			SyncBodyLayers(registry);
			PushKinematicTransforms(registry, deltaSeconds);
			StepBuoyancy(registry, deltaSeconds);
			StepVehicles(registry, deltaSeconds);
			StepRagdolls(registry, deltaSeconds);
			StepSoftBodies(registry, deltaSeconds);
			StepForceFields(registry, deltaSeconds);

			for (ContactShard& shard : m_ContactShards)
			{
				shard.Contacts.clear();
				shard.Triggers.clear();
			}

			m_System.Update(deltaSeconds, /*inCollisionSteps=*/1, &m_TempAllocator, SelectJobSystem());

			MergeShardedContacts();
			StepDestructibles(registry, deltaSeconds);
			FlushEvents();
		}

		void SyncTransforms(Scene& scene)
		{
			JPH::BodyInterface& bodyInterface = m_System.GetBodyInterface();

			// O(Active) Transform sync: only sync active (awake) bodies + bodies that just went to sleep on this step
			JPH::BodyIDVector activeRigidIds;
			m_System.GetActiveBodies(JPH::EBodyType::RigidBody, activeRigidIds);

			std::unordered_set<uint32_t> currentActiveRawIds;
			currentActiveRawIds.reserve(activeRigidIds.size());

			uint32_t syncedCount = 0;
			auto syncBodyId = [&](const JPH::BodyID& bodyId)
			{
				if (bodyId.IsInvalid() || !bodyInterface.IsAdded(bodyId)) return;
				if (bodyInterface.GetMotionType(bodyId) != JPH::EMotionType::Dynamic) return;
				const entt::entity entity = FindEntity(bodyId);
				if (!InActiveLayer(entity)) return;
				// For ragdoll root, only pelvis (LimbBodies[0]) drives the entity's root TransformComponent
				const auto ragIt = m_Ragdolls.find(entity);
				if (ragIt != m_Ragdolls.end())
				{
					if (ragIt->second.LimbBodies.empty() || ragIt->second.LimbBodies[0] != bodyId)
						return;
				}
				JPH::RVec3 position;
				JPH::Quat rotation;
				bodyInterface.GetPositionAndRotation(bodyId, position, rotation);
				if (ragIt != m_Ragdolls.end())
					scene.SyncPhysics3DTransform(entity, ToGlm(position), ToGlmQuat(rotation));
				else
					WriteRigidPose(entity, ToGlm(position), ToGlmQuat(rotation));
				++syncedCount;
			};

			for (const JPH::BodyID& bodyId : activeRigidIds)
			{
				currentActiveRawIds.insert(bodyId.GetIndexAndSequenceNumber());
				syncBodyId(bodyId);
			}

			// Sync bodies that transitioned Active -> Sleeping on this exact step one last time
			for (const uint32_t prevRawId : m_PreviouslyActiveBodyRawIds)
			{
				if (currentActiveRawIds.find(prevRawId) == currentActiveRawIds.end())
				{
					syncBodyId(JPH::BodyID(prevRawId));
				}
			}
			m_PreviouslyActiveBodyRawIds.swap(currentActiveRawIds);

			// Sync active soft bodies + soft bodies that just transitioned Active -> Sleeping
			std::unordered_set<uint32_t> currentActiveSoftIds;
			for (const auto& [entity, sb] : m_SoftBodies)
			{
				if (!CanSimulate(entity, sb.BodyId)) continue;
				const uint32_t rawId = sb.BodyId.GetIndexAndSequenceNumber();
				const bool isActive = bodyInterface.IsActive(sb.BodyId);
				if (isActive)
					currentActiveSoftIds.insert(rawId);
				else if (m_PreviouslyActiveSoftBodyRawIds.find(rawId) == m_PreviouslyActiveSoftBodyRawIds.end())
					continue;
				JPH::RVec3 position;
				JPH::Quat rotation;
				bodyInterface.GetPositionAndRotation(sb.BodyId, position, rotation);
				scene.SyncPhysics3DTransform(entity, ToGlm(position), ToGlmQuat(rotation));
				++syncedCount;
			}
			m_PreviouslyActiveSoftBodyRawIds.swap(currentActiveSoftIds);

			m_LastSyncedBodyCount = syncedCount;
		}
		void DestroyBody(entt::entity entity)
		{
			DestroyJoints(entity);
			JPH::BodyInterface& bodyInterface = m_System.GetBodyInterface();

			const auto ragIt = m_Ragdolls.find(entity);
			if (ragIt != m_Ragdolls.end())
			{
				for (auto& c : ragIt->second.Constraints)
					if (c) m_System.RemoveConstraint(c);
				for (const JPH::BodyID& bid : ragIt->second.LimbBodies)
				{
					if (bid.IsInvalid()) continue;
					if (bodyInterface.IsAdded(bid)) bodyInterface.RemoveBody(bid);
					m_SuspendedBodies.erase(bid.GetIndexAndSequenceNumber());
					m_BodyEntities.erase(bid.GetIndexAndSequenceNumber());
					m_BodySensors.erase(bid.GetIndexAndSequenceNumber());
					m_PreviouslyActiveBodyRawIds.erase(bid.GetIndexAndSequenceNumber());
					bodyInterface.DestroyBody(bid);
				}
				m_Ragdolls.erase(ragIt);
			}

			const auto sbIt = m_SoftBodies.find(entity);
			if (sbIt != m_SoftBodies.end())
			{
				const JPH::BodyID bid = sbIt->second.BodyId;
				if (!bid.IsInvalid())
				{
					if (bodyInterface.IsAdded(bid)) bodyInterface.RemoveBody(bid);
					m_SuspendedBodies.erase(bid.GetIndexAndSequenceNumber());
					m_BodyEntities.erase(bid.GetIndexAndSequenceNumber());
					m_BodySensors.erase(bid.GetIndexAndSequenceNumber());
					m_PreviouslyActiveBodyRawIds.erase(bid.GetIndexAndSequenceNumber());
					bodyInterface.DestroyBody(bid);
				}
				m_SoftBodies.erase(sbIt);
			}

			// Clean up terrain HeightField body if entity owned one
			for (size_t ti = 0; ti < m_TerrainBodies.size(); )
			{
				const JPH::BodyID tbid = m_TerrainBodies[ti];
				if (FindEntity(tbid) == entity)
				{
					if (bodyInterface.IsAdded(tbid)) bodyInterface.RemoveBody(tbid);
					m_SuspendedBodies.erase(tbid.GetIndexAndSequenceNumber());
					m_BodyEntities.erase(tbid.GetIndexAndSequenceNumber());
					m_BodySensors.erase(tbid.GetIndexAndSequenceNumber());
					bodyInterface.DestroyBody(tbid);
					m_TerrainBodies[ti] = m_TerrainBodies.back();
					m_TerrainBodies.pop_back();
				}
				else
				{
					++ti;
				}
			}

			// P0-3: Recycle joint subgroup ID and reset its collision bits so reused IDs never inherit stale disables
			const auto subIt = m_JointSubGroups.find(entity);
			if (subIt != m_JointSubGroups.end())
			{
				const JPH::CollisionGroup::SubGroupID freedSub = subIt->second;
				if (m_JointCollisionFilter)
				{
					for (JPH::uint other = 0; other < m_JointSubGroupCapacity; ++other)
						if (other != freedSub)
							m_JointCollisionFilter->EnableCollision(freedSub, other);
				}
				m_FreeJointSubGroups.push_back(freedSub);
				m_JointSubGroups.erase(subIt);
			}

			const auto it = m_Bodies.find(entity);
			if (it == m_Bodies.end()) return;
			if (bodyInterface.IsAdded(it->second)) bodyInterface.RemoveBody(it->second);
			m_SuspendedBodies.erase(it->second.GetIndexAndSequenceNumber());
			m_InitialPoses.erase(it->second.GetIndexAndSequenceNumber());
			m_BodyEntities.erase(it->second.GetIndexAndSequenceNumber());
			m_BodySensors.erase(it->second.GetIndexAndSequenceNumber());
			m_BodyMaterials.erase(it->second.GetIndexAndSequenceNumber());
			m_PreviouslyActiveBodyRawIds.erase(it->second.GetIndexAndSequenceNumber());
			bodyInterface.DestroyBody(it->second);
			m_Bodies.erase(it);
			const auto fIt = m_EntityToFilterIdx.find(entity);
			if (fIt != m_EntityToFilterIdx.end())
			{
				const size_t idx = fIt->second;
				const size_t lastIdx = m_FilterEntries.size() - 1u;
				if (idx != lastIdx)
				{
					m_FilterEntries[idx] = m_FilterEntries[lastIdx];
					m_EntityToFilterIdx[m_FilterEntries[idx].Entity] = idx;
				}
				m_FilterEntries.pop_back();
				m_EntityToFilterIdx.erase(fIt);
			}
			if (!m_KinematicBodies.empty())
			{
				m_KinematicBodies.erase(std::remove_if(m_KinematicBodies.begin(), m_KinematicBodies.end(), [entity](const auto& p) { return p.first == entity; }), m_KinematicBodies.end());
			}
		}

		void RefreshAllBodyFilters()
		{
			if (!m_Scene || m_FilterEntries.empty()) return;
			const entt::registry& registry = static_cast<const Scene&>(*m_Scene).GetRegistry();
			const auto* rbStorage = registry.storage<RigidBody3DComponent>();
			if (!rbStorage) return;
			JPH::BodyInterface& bodyInterface = m_System.GetBodyInterface();
			for (BodyFilterEntry& entry : m_FilterEntries)
			{
				if (!rbStorage->contains(entry.Entity)) continue;
				const RigidBody3DComponent& rb = rbStorage->get(entry.Entity);
				if (rb.Layer == entry.Layer && rb.Mask == entry.Mask)
					continue;
				entry.Layer = rb.Layer;
				entry.Mask = rb.Mask;
				const JPH::ObjectLayer desiredLayer = RegisterPair(entry.Layer, entry.Mask);
				bodyInterface.SetObjectLayer(entry.BodyId, desiredLayer);
			}
		}

		void RefreshBodyFilter(entt::entity entity)
		{
			if (!m_Scene) return;
			const auto it = m_Bodies.find(entity);
			if (it == m_Bodies.end()) return;
			const entt::registry& registry = static_cast<const Scene&>(*m_Scene).GetRegistry();
			if (!registry.valid(entity)) return;
			const auto* rb = registry.try_get<RigidBody3DComponent>(entity);
			if (!rb) return;
			const JPH::ObjectLayer desiredLayer = RegisterPair(rb->Layer, rb->Mask);
			JPH::BodyInterface& bodyInterface = m_System.GetBodyInterface();
			if (bodyInterface.GetObjectLayer(it->second) != desiredLayer)
				bodyInterface.SetObjectLayer(it->second, desiredLayer);
			const auto fIt = m_EntityToFilterIdx.find(entity);
			if (fIt != m_EntityToFilterIdx.end() && fIt->second < m_FilterEntries.size())
			{
				m_FilterEntries[fIt->second].Layer = rb->Layer;
				m_FilterEntries[fIt->second].Mask = rb->Mask;
			}
		}

		JPH::CollisionGroup::SubGroupID AcquireJointSubGroup(entt::entity entity)
		{
			const auto it = m_JointSubGroups.find(entity);
			if (it != m_JointSubGroups.end()) return it->second;
			JPH::CollisionGroup::SubGroupID subGroup;
			if (!m_FreeJointSubGroups.empty())
			{
				subGroup = m_FreeJointSubGroups.back();
				m_FreeJointSubGroups.pop_back();
			}
			else
			{
				if (m_NextJointSubGroup >= m_JointSubGroupCapacity)
				{
					const JPH::uint newCap = std::max<JPH::uint>(m_JointSubGroupCapacity * 2u, 64u);
					JPH::Ref<JPH::GroupFilterTable> expanded = new JPH::GroupFilterTable(newCap);
					for (JPH::uint i = 0; i < m_JointSubGroupCapacity; ++i)
						for (JPH::uint j = i + 1; j < m_JointSubGroupCapacity; ++j)
							if (!m_JointCollisionFilter->IsCollisionEnabled(i, j))
								expanded->DisableCollision(i, j);
					m_JointCollisionFilter = expanded;
					m_JointSubGroupCapacity = newCap;
					// P0-3: Rebind every existing body in m_JointSubGroups so all bodies share the expanded GroupFilterTable*
					for (const auto& [existingEnt, existingSub] : m_JointSubGroups)
					{
						const auto ebIt = m_Bodies.find(existingEnt);
						if (ebIt == m_Bodies.end()) continue;
						JPH::BodyLockWrite rebindLock(m_System.GetBodyLockInterface(), ebIt->second);
						if (rebindLock.Succeeded())
							rebindLock.GetBody().SetCollisionGroup(JPH::CollisionGroup(m_JointCollisionFilter, /*inGroupID=*/1, existingSub));
					}
				}
				subGroup = m_NextJointSubGroup++;
			}
			m_JointSubGroups.emplace(entity, subGroup);
			const auto bodyIt = m_Bodies.find(entity);
			if (bodyIt != m_Bodies.end())
			{
				JPH::BodyLockWrite lock(m_System.GetBodyLockInterface(), bodyIt->second);
				if (lock.Succeeded())
					lock.GetBody().SetCollisionGroup(JPH::CollisionGroup(m_JointCollisionFilter, /*inGroupID=*/1, subGroup));
			}
			return subGroup;
		}

		void CreateJoint(entt::entity owner, entt::entity other, int kind,
			const glm::vec3& anchorSelf, const glm::vec3& anchorOther, const glm::vec3& axis,
			float minDistance, float maxDistance, bool enableCollision,
			bool enableMotor, float motorTargetVelocity, float motorMaxForce)
		{
			const auto itA = m_Bodies.find(owner);
			const auto itB = m_Bodies.find(other);
			if (itA == m_Bodies.end() || itB == m_Bodies.end()) return;

			if (!enableCollision && m_JointCollisionFilter)
			{
				const auto subA = AcquireJointSubGroup(owner);
				const auto subB = AcquireJointSubGroup(other);
				m_JointCollisionFilter->DisableCollision(subA, subB);
			}

			JPH::BodyID ids[2] = { itA->second, itB->second };
			JPH::BodyLockMultiWrite lock(m_System.GetBodyLockInterface(), ids, 2);
			JPH::Body* bodyA = lock.GetBody(0);
			JPH::Body* bodyB = lock.GetBody(1);
			if (!bodyA || !bodyB) return;

			const glm::vec3 normAxis = glm::length(axis) > 1e-5f ? glm::normalize(axis) : glm::vec3(0.0f, 1.0f, 0.0f);
			const glm::vec3 normPerp = PerpendicularAxis(normAxis);
			const float safeMaxForce = std::max(0.0f, motorMaxForce);

			JPH::Ref<JPH::TwoBodyConstraint> constraint;
			switch (kind)
			{
			case 0: // Fixed
			{
				JPH::FixedConstraintSettings s;
				s.mSpace = JPH::EConstraintSpace::LocalToBodyCOM;
				s.mPoint1 = ToJoltPosition(anchorSelf);
				s.mPoint2 = ToJoltPosition(anchorOther);
				constraint = s.Create(*bodyA, *bodyB);
				break;
			}
			case 1: // Distance
			{
				JPH::DistanceConstraintSettings s;
				s.mSpace = JPH::EConstraintSpace::LocalToBodyCOM;
				s.mPoint1 = ToJoltPosition(anchorSelf);
				s.mPoint2 = ToJoltPosition(anchorOther);
				if (minDistance >= 0.0f) s.mMinDistance = minDistance;
				if (maxDistance >= 0.0f) s.mMaxDistance = std::max(s.mMinDistance, maxDistance);
				constraint = s.Create(*bodyA, *bodyB);
				break;
			}
			case 2: // Hinge
			{
				JPH::HingeConstraintSettings s;
				s.mSpace = JPH::EConstraintSpace::LocalToBodyCOM;
				s.mPoint1 = ToJoltPosition(anchorSelf);
				s.mPoint2 = ToJoltPosition(anchorOther);
				s.mHingeAxis1 = s.mHingeAxis2 = ToJoltVec3(normAxis);
				s.mNormalAxis1 = s.mNormalAxis2 = ToJoltVec3(normPerp);
				if (minDistance >= -180.0f && maxDistance > minDistance && maxDistance <= 180.0f && (minDistance >= 0.0f || maxDistance > 0.0f))
				{
					s.mLimitsMin = glm::radians(minDistance);
					s.mLimitsMax = glm::radians(maxDistance);
				}
				if (enableMotor)
					s.mMotorSettings.SetTorqueLimit(safeMaxForce);
				auto* hinge = static_cast<JPH::HingeConstraint*>(s.Create(*bodyA, *bodyB));
				if (hinge && enableMotor)
				{
					hinge->SetMotorState(JPH::EMotorState::Velocity);
					hinge->SetTargetAngularVelocity(motorTargetVelocity);
				}
				constraint = hinge;
				break;
			}
			case 3: // Slider (Prismatic)
			{
				JPH::SliderConstraintSettings s;
				s.mSpace = JPH::EConstraintSpace::LocalToBodyCOM;
				s.mPoint1 = ToJoltPosition(anchorSelf);
				s.mPoint2 = ToJoltPosition(anchorOther);
				s.mSliderAxis1 = s.mSliderAxis2 = ToJoltVec3(normAxis);
				s.mNormalAxis1 = s.mNormalAxis2 = ToJoltVec3(normPerp);
				if (maxDistance >= minDistance && (minDistance != -1.0f || maxDistance != -1.0f))
				{
					s.mLimitsMin = std::min(0.0f, minDistance);
					s.mLimitsMax = std::max(0.0f, maxDistance);
				}
				if (enableMotor)
					s.mMotorSettings.SetForceLimit(safeMaxForce);
				auto* slider = static_cast<JPH::SliderConstraint*>(s.Create(*bodyA, *bodyB));
				if (slider && enableMotor)
				{
					slider->SetMotorState(JPH::EMotorState::Velocity);
					slider->SetTargetVelocity(motorTargetVelocity);
				}
				constraint = slider;
				break;
			}
			case 4: // Cone
			{
				JPH::ConeConstraintSettings s;
				s.mSpace = JPH::EConstraintSpace::LocalToBodyCOM;
				s.mPoint1 = ToJoltPosition(anchorSelf);
				s.mPoint2 = ToJoltPosition(anchorOther);
				s.mTwistAxis1 = s.mTwistAxis2 = ToJoltVec3(normAxis);
				const float halfConeDeg = (maxDistance > 0.0f) ? std::clamp(maxDistance, 1.0f, 175.0f) : 45.0f;
				s.mHalfConeAngle = glm::radians(halfConeDeg);
				constraint = s.Create(*bodyA, *bodyB);
				break;
			}
			case 5: // SwingTwist
			{
				JPH::SwingTwistConstraintSettings s;
				s.mSpace = JPH::EConstraintSpace::LocalToBodyCOM;
				s.mPosition1 = ToJoltPosition(anchorSelf);
				s.mPosition2 = ToJoltPosition(anchorOther);
				s.mTwistAxis1 = s.mTwistAxis2 = ToJoltVec3(normAxis);
				s.mPlaneAxis1 = s.mPlaneAxis2 = ToJoltVec3(normPerp);
				const float swingDeg = (minDistance > 0.0f) ? std::clamp(minDistance, 1.0f, 175.0f) : 45.0f;
				const float twistDeg = (maxDistance > 0.0f) ? std::clamp(maxDistance, 1.0f, 175.0f) : 30.0f;
				s.mNormalHalfConeAngle = glm::radians(swingDeg);
				s.mPlaneHalfConeAngle = glm::radians(swingDeg);
				s.mTwistMinAngle = -glm::radians(twistDeg);
				s.mTwistMaxAngle = glm::radians(twistDeg);
				if (enableMotor)
				{
					s.mSwingMotorSettings.SetTorqueLimit(safeMaxForce);
					s.mTwistMotorSettings.SetTorqueLimit(safeMaxForce);
				}
				auto* st = static_cast<JPH::SwingTwistConstraint*>(s.Create(*bodyA, *bodyB));
				if (st && enableMotor)
				{
					st->SetTwistMotorState(JPH::EMotorState::Velocity);
					st->SetTargetAngularVelocityCS(JPH::Vec3(motorTargetVelocity, 0.0f, 0.0f));
				}
				constraint = st;
				break;
			}
			case 6: // SixDOF
			{
				JPH::SixDOFConstraintSettings s;
				s.mSpace = JPH::EConstraintSpace::LocalToBodyCOM;
				s.mPosition1 = ToJoltPosition(anchorSelf);
				s.mPosition2 = ToJoltPosition(anchorOther);
				s.mAxisX1 = s.mAxisX2 = ToJoltVec3(normAxis);
				s.mAxisY1 = s.mAxisY2 = ToJoltVec3(normPerp);
				s.MakeFixedAxis(JPH::SixDOFConstraintSettings::EAxis::TranslationX);
				s.MakeFixedAxis(JPH::SixDOFConstraintSettings::EAxis::TranslationY);
				s.MakeFixedAxis(JPH::SixDOFConstraintSettings::EAxis::TranslationZ);
				const float rotLimit = (maxDistance > 0.0f) ? glm::radians(std::clamp(maxDistance, 1.0f, 175.0f)) : glm::radians(45.0f);
				s.SetLimitedAxis(JPH::SixDOFConstraintSettings::EAxis::RotationX, -rotLimit, rotLimit);
				s.SetLimitedAxis(JPH::SixDOFConstraintSettings::EAxis::RotationY, -rotLimit, rotLimit);
				s.SetLimitedAxis(JPH::SixDOFConstraintSettings::EAxis::RotationZ, -rotLimit, rotLimit);
				if (enableMotor)
					s.mMotorSettings[JPH::SixDOFConstraintSettings::EAxis::RotationX].SetTorqueLimit(safeMaxForce);
				auto* sixDof = static_cast<JPH::SixDOFConstraint*>(s.Create(*bodyA, *bodyB));
				if (sixDof && enableMotor)
				{
					sixDof->SetMotorState(JPH::SixDOFConstraintSettings::EAxis::RotationX, JPH::EMotorState::Velocity);
					sixDof->SetTargetAngularVelocityCS(JPH::Vec3(motorTargetVelocity, 0.0f, 0.0f));
				}
				constraint = sixDof;
				break;
			}
			default:
				return;
			}

			if (!constraint) return;
			// The scene creates joints after Start has already detached hidden
			// bodies. Both are locked here, so do not reacquire BodyInterface locks.
			constraint->SetEnabled(bodyA->IsInBroadPhase() && bodyB->IsInBroadPhase());
			m_System.AddConstraint(constraint);
			m_JointRecords.push_back(JointRecord { owner, other, JPH::Ref<JPH::Constraint>(constraint.GetPtr()), enableCollision });
		}

		void DestroyJoints(entt::entity entity)
		{
			auto it = m_JointRecords.begin();
			while (it != m_JointRecords.end())
			{
				if (it->Owner == entity || it->Other == entity)
				{
					if (it->Constraint) m_System.RemoveConstraint(it->Constraint);
					if (!it->AllowCollision && m_JointCollisionFilter)
					{
						const auto subA = m_JointSubGroups.find(it->Owner);
						const auto subB = m_JointSubGroups.find(it->Other);
						if (subA != m_JointSubGroups.end() && subB != m_JointSubGroups.end())
							m_JointCollisionFilter->EnableCollision(subA->second, subB->second);
					}
					it = m_JointRecords.erase(it);
				}
				else
				{
					++it;
				}
			}
		}

		void DestroyAllJoints()
		{
			for (const auto& record : m_JointRecords)
				if (record.Constraint) m_System.RemoveConstraint(record.Constraint);
			m_JointRecords.clear();
		}

		bool TryGetBodyTransform(entt::entity entity, glm::vec3* outLocation, glm::quat* outRotation) const
		{
			const JPH::BodyInterface& bodyInterface = m_System.GetBodyInterface();
			JPH::BodyID bid;
			if (const auto it = m_Bodies.find(entity); it != m_Bodies.end())
				bid = it->second;
			else if (const auto sbIt = m_SoftBodies.find(entity); sbIt != m_SoftBodies.end())
				bid = sbIt->second.BodyId;
			else if (const auto ragIt = m_Ragdolls.find(entity); ragIt != m_Ragdolls.end() && !ragIt->second.LimbBodies.empty())
				bid = ragIt->second.LimbBodies[0];
			else
				return false;

			if (!CanSimulate(entity, bid)) return false;
			JPH::RVec3 pos;
			JPH::Quat rot;
			bodyInterface.GetPositionAndRotation(bid, pos, rot);
			if (outLocation) *outLocation = ToGlm(pos);
			if (outRotation) *outRotation = ToGlmQuat(rot);
			return true;
		}

		bool GetBodyMotionQualityIsLinearCast(entt::entity entity) const
		{
			const auto it = m_Bodies.find(entity);
			if (it == m_Bodies.end()) return false;
			return m_System.GetBodyInterface().GetMotionQuality(it->second) == JPH::EMotionQuality::LinearCast;
		}

		void FlushEvents()
		{
			std::vector<Physics::ContactEvent> contacts;
			std::vector<Physics::TriggerEvent> triggers;
			contacts.swap(m_PendingContacts);
			m_PendingContactIndex.clear();
			triggers.swap(m_PendingTriggers);
			m_PendingTriggerSet.clear();
			for (const auto& ev : contacts) m_Owner.EmitContactEvent(ev);
			for (const auto& ev : triggers) m_Owner.EmitTriggerEvent(ev);
		}
		void CollectDebugLines(std::vector<DebugLine>& outLines) const
		{
			if (!m_Scene) return;
			const entt::registry& registry = static_cast<const Scene&>(*m_Scene).GetRegistry();
			const JPH::BodyInterface& bodyInterface = m_System.GetBodyInterface();

			for (const auto& [entity, bodyId] : m_Bodies)
			{
				if (!CanSimulate(entity, bodyId)) continue;
				JPH::RVec3 jPos;
				JPH::Quat jRot;
				bodyInterface.GetPositionAndRotation(bodyId, jPos, jRot);
				const glm::vec3 pos = ToGlm(jPos);
				const glm::quat rot = ToGlmQuat(jRot);
				const glm::vec3 scale = registry.all_of<TransformComponent>(entity)
					? glm::abs(registry.get<TransformComponent>(entity).Scale)
					: glm::vec3(1.0f);

				if (const auto* box = registry.try_get<BoxCollider3DComponent>(entity))
				{
					const glm::vec3 he = glm::abs(box->HalfExtents) * scale;
					const glm::vec3 c = pos + rot * box->Offset;
					glm::vec3 corners[8];
					for (int i = 0; i < 8; ++i)
					{
						const glm::vec3 local(
							(i & 1) ? he.x : -he.x,
							(i & 2) ? he.y : -he.y,
							(i & 4) ? he.z : -he.z);
						corners[i] = c + rot * local;
					}
					static constexpr int kEdges[12][2] = {
						{0,1},{2,3},{4,5},{6,7},
						{0,2},{1,3},{4,6},{5,7},
						{0,4},{1,5},{2,6},{3,7}
					};
					for (const auto& edge : kEdges)
						outLines.push_back(DebugLine { corners[edge[0]], corners[edge[1]] });
				}
				if (const auto* sphere = registry.try_get<SphereCollider3DComponent>(entity))
				{
					const float r = sphere->Radius * MaxComponent(scale);
					const glm::vec3 c = pos + rot * sphere->Offset;
					const float step = 6.2831853f / static_cast<float>(kDebugCircleSegments);
					for (int i = 0; i < kDebugCircleSegments; ++i)
					{
						const float a0 = step * static_cast<float>(i);
						const float a1 = step * static_cast<float>(i + 1);
						outLines.push_back(DebugLine { c + rot * glm::vec3(std::cos(a0)*r, std::sin(a0)*r, 0.0f), c + rot * glm::vec3(std::cos(a1)*r, std::sin(a1)*r, 0.0f) });
						outLines.push_back(DebugLine { c + rot * glm::vec3(std::cos(a0)*r, 0.0f, std::sin(a0)*r), c + rot * glm::vec3(std::cos(a1)*r, 0.0f, std::sin(a1)*r) });
						outLines.push_back(DebugLine { c + rot * glm::vec3(0.0f, std::cos(a0)*r, std::sin(a0)*r), c + rot * glm::vec3(0.0f, std::cos(a1)*r, std::sin(a1)*r) });
					}
				}
				if (const auto* capsule = registry.try_get<CapsuleCollider3DComponent>(entity))
				{
					const float uniformScale = MaxComponent(scale);
					const float r = capsule->Radius * uniformScale;
					const float hh = capsule->HalfHeight * uniformScale;
					const glm::vec3 c = pos + rot * capsule->Offset;
					const float step = 6.2831853f / static_cast<float>(kDebugCircleSegments);
					for (int i = 0; i < kDebugCircleSegments; ++i)
					{
						const float a0 = step * static_cast<float>(i);
						const float a1 = step * static_cast<float>(i + 1);
						const glm::vec3 p0(std::cos(a0) * r, 0.0f, std::sin(a0) * r);
						const glm::vec3 p1(std::cos(a1) * r, 0.0f, std::sin(a1) * r);
						outLines.push_back(DebugLine { c + rot * (p0 + glm::vec3(0.0f, hh, 0.0f)), c + rot * (p1 + glm::vec3(0.0f, hh, 0.0f)) });
						outLines.push_back(DebugLine { c + rot * (p0 - glm::vec3(0.0f, hh, 0.0f)), c + rot * (p1 - glm::vec3(0.0f, hh, 0.0f)) });
					}
					outLines.push_back(DebugLine { c + rot * glm::vec3( r, -hh, 0.0f), c + rot * glm::vec3( r, hh, 0.0f) });
					outLines.push_back(DebugLine { c + rot * glm::vec3(-r, -hh, 0.0f), c + rot * glm::vec3(-r, hh, 0.0f) });
					outLines.push_back(DebugLine { c + rot * glm::vec3(0.0f, -hh,  r), c + rot * glm::vec3(0.0f, hh,  r) });
					outLines.push_back(DebugLine { c + rot * glm::vec3(0.0f, -hh, -r), c + rot * glm::vec3(0.0f, hh, -r) });
				}

			}
		}

		class LayerMaskBodyFilter final : public JPH::BodyFilter
		{
		public:
			LayerMaskBodyFilter(const Scene& scene, uint32_t layerMask)
				: m_Scene(scene), m_Registry(scene.GetRegistry()), m_LayerMask(layerMask) {}

			bool ShouldCollideLocked(const JPH::Body& inBody) const override
			{
				if (inBody.IsSensor()) return false;
				const entt::entity e = EntityFromBodyUserData(inBody);
				if (e == entt::null || !m_Registry.valid(e)) return true;
				if (!m_Scene.IsEntityInActiveDataLayers(e)) return false;
				uint32_t layer = 1u;
				if (const auto* rb3d = m_Registry.try_get<RigidBody3DComponent>(e))
					layer = rb3d->Layer;
				else if (const auto* kcc = m_Registry.try_get<CharacterControllerComponent>(e))
					layer = kcc->CollisionLayer;
				return (layer & m_LayerMask) != 0u;
			}

		private:
			const Scene& m_Scene;
			const entt::registry& m_Registry;
			uint32_t m_LayerMask;
		};

		bool RaycastBVH(const glm::vec3& origin, const glm::vec3& direction, float maxDistance,
			uint32_t layerMask, entt::entity* outEntity, glm::vec3* outPoint,
			glm::vec3* outNormal, float* outDistance) const
		{
			if (!m_Scene || maxDistance <= 0.0f) return false;
			const float dirLen = glm::length(direction);
			if (dirLen < 1e-6f) return false;
			const glm::vec3 normDir = direction / dirLen;

			LayerMaskBodyFilter bodyFilter(*m_Scene, layerMask);

			const JPH::RRayCast ray(ToJoltPosition(origin), ToJoltVec3(normDir * maxDistance));
			JPH::RayCastResult hit;
			if (!m_System.GetNarrowPhaseQuery().CastRay(ray, hit, {}, {}, bodyFilter))
				return false;

			const JPH::RVec3 hitPos = ray.GetPointOnRay(hit.mFraction);
			glm::vec3 hitNormal(0.0f, 1.0f, 0.0f);
			entt::entity hitEntity = FindEntity(hit.mBodyID);
			{
				JPH::BodyLockRead lock(m_System.GetBodyLockInterface(), hit.mBodyID);
				if (lock.Succeeded())
				{
					const JPH::Body& body = lock.GetBody();
					hitNormal = ToGlmVec3(body.GetWorldSpaceSurfaceNormal(hit.mSubShapeID2, hitPos));
					if (hitEntity == entt::null)
						hitEntity = EntityFromBodyUserData(body);
				}
			}

			if (outEntity) *outEntity = hitEntity;
			if (outPoint) *outPoint = ToGlm(hitPos);
			if (outNormal) *outNormal = hitNormal;
			if (outDistance) *outDistance = hit.mFraction * maxDistance;
			return true;
		}

		bool CastShapeBVH(const JPH::Shape* shape, const glm::vec3& origin, const glm::vec3& direction,
			float maxDistance, uint32_t layerMask, entt::entity* outEntity, glm::vec3* outPoint,
			glm::vec3* outNormal, float* outDistance, float* outPenetration) const
		{
			if (!m_Scene || !shape || maxDistance <= 0.0f) return false;
			const float dirLen = glm::length(direction);
			if (dirLen < 1e-6f) return false;
			const glm::vec3 normDir = direction / dirLen;

			LayerMaskBodyFilter bodyFilter(*m_Scene, layerMask);

			const JPH::RShapeCast shapeCast = JPH::RShapeCast::sFromWorldTransform(
				shape,
				JPH::Vec3::sOne(),
				JPH::RMat44::sTranslation(ToJoltPosition(origin)),
				ToJoltVec3(normDir * maxDistance));
			JPH::ShapeCastSettings settings;
			settings.mBackFaceModeTriangles = JPH::EBackFaceMode::IgnoreBackFaces;
			settings.mReturnDeepestPoint = true;

			JPH::ClosestHitCollisionCollector<JPH::CastShapeCollector> collector;
			m_System.GetNarrowPhaseQuery().CastShape(shapeCast, settings, JPH::RVec3::sZero(), collector, {}, {}, bodyFilter);
			if (!collector.HadHit())
				return false;

			const JPH::ShapeCastResult& res = collector.mHit;
			glm::vec3 normal = ToGlmVec3(-res.mPenetrationAxis);
			if (glm::length(normal) > 1e-5f)
				normal = glm::normalize(normal);
			else
				normal = -normDir;

			entt::entity hitEntity = FindEntity(res.mBodyID2);
			if (outEntity) *outEntity = hitEntity;
			if (outPoint) *outPoint = ToGlmVec3(res.mContactPointOn2);
			if (outNormal) *outNormal = normal;
			if (outDistance) *outDistance = std::max(0.0f, res.mFraction * maxDistance);
			if (outPenetration) *outPenetration = std::max(0.0f, res.mPenetrationDepth);
			return true;
		}

		void CollideShapeOverlapBVH(const JPH::Shape* shape, const glm::vec3& center,
			uint32_t layerMask, std::vector<entt::entity>& outEntities) const
		{
			if (!m_Scene || !shape) return;
			LayerMaskBodyFilter bodyFilter(*m_Scene, layerMask);

			JPH::CollideShapeSettings settings;
			JPH::AllHitCollisionCollector<JPH::CollideShapeCollector> collector;
			m_System.GetNarrowPhaseQuery().CollideShape(
				shape,
				JPH::Vec3::sOne(),
				JPH::RMat44::sTranslation(ToJoltPosition(center)),
				settings,
				JPH::RVec3::sZero(),
				collector,
				{}, {}, bodyFilter);

			std::unordered_set<entt::entity> seen;
			for (const JPH::CollideShapeResult& hit : collector.mHits)
			{
				const entt::entity e = FindEntity(hit.mBodyID2);
				if (e != entt::null && seen.insert(e).second)
					outEntities.push_back(e);
			}
		}

		bool ActivateRagdoll(entt::entity entity, const glm::vec3& pelvisImpulse)
		{
			if (!InActiveLayer(entity)) return false;
			auto& registry = const_cast<entt::registry&>(static_cast<const Scene&>(*m_Scene).GetRegistry());
			if (!registry.valid(entity)) return false;
			auto* comp = registry.try_get<RagdollComponent>(entity);
			if (!comp) return false;
			if (const auto old = m_Ragdolls.find(entity); old != m_Ragdolls.end() &&
				(old->second.LimbBodies.empty() || !CanSimulate(entity, old->second.LimbBodies.front()))) return false;
			if (comp->State == 0) comp->State = 1;
			if (m_Ragdolls.find(entity) == m_Ragdolls.end())
				CreateRagdollForEntity(registry, entity);
			const auto it = m_Ragdolls.find(entity);
			if (it == m_Ragdolls.end() || it->second.LimbBodies.empty()) return false;

			JPH::BodyInterface& bodyInterface = m_System.GetBodyInterface();
			for (const JPH::BodyID& bid : it->second.LimbBodies)
				bodyInterface.SetMotionType(bid, JPH::EMotionType::Dynamic, JPH::EActivation::Activate);
			const glm::vec3 effectiveImpulse = (glm::length(pelvisImpulse) > 1e-4f) ? pelvisImpulse : comp->PelvisImpulse;
			if (glm::length(effectiveImpulse) > 1e-4f)
				bodyInterface.AddImpulse(it->second.LimbBodies[0], ToJoltVec3(effectiveImpulse));
			// Clear component impulse so StepRagdolls does not apply it a second time
			comp->PelvisImpulse = glm::vec3(0.0f);
			return true;
		}

		bool GetRagdollBoneTransforms(entt::entity entity,
			std::vector<glm::vec3>& outPositions,
			std::vector<glm::quat>& outRotations,
			std::vector<glm::vec3>& outHalfExtents) const
		{
			outPositions.clear();
			outRotations.clear();
			outHalfExtents.clear();
			const auto it = m_Ragdolls.find(entity);
			if (it == m_Ragdolls.end() || it->second.LimbBodies.empty() || !CanSimulate(entity, it->second.LimbBodies.front()))
				return false;
			const JPH::BodyInterface& bodyInterface = m_System.GetBodyInterface();
			const size_t n = it->second.LimbBodies.size();
			outPositions.reserve(n);
			outRotations.reserve(n);
			outHalfExtents.reserve(n);
			for (size_t i = 0; i < n; ++i)
			{
				JPH::RVec3 p;
				JPH::Quat q;
				bodyInterface.GetPositionAndRotation(it->second.LimbBodies[i], p, q);
				outPositions.push_back(ToGlm(p));
				outRotations.push_back(ToGlmQuat(q));
				outHalfExtents.push_back(i < it->second.LimbHalfExtents.size() ? it->second.LimbHalfExtents[i] : glm::vec3(0.08f));
			}
			return true;
		}
		bool GetSoftBodyDeformedVertices(entt::entity entity, std::vector<glm::vec3>& outWorldVertices) const
		{
			outWorldVertices.clear();
			const auto it = m_SoftBodies.find(entity);
			if (it == m_SoftBodies.end() || !CanSimulate(entity, it->second.BodyId)) return false;

			JPH::BodyLockRead lock(m_System.GetBodyLockInterface(), it->second.BodyId);
			if (!lock.Succeeded()) return false;
			const JPH::Body& body = lock.GetBody();
			const auto* mp = static_cast<const JPH::SoftBodyMotionProperties*>(body.GetMotionProperties());
			if (!mp) return false;

			const JPH::RMat44 comTransform = body.GetCenterOfMassTransform();
			const auto& verts = mp->GetVertices();
			outWorldVertices.reserve(verts.size());
			for (const auto& v : verts)
				outWorldVertices.push_back(ToGlm(comTransform * v.mPosition));
			return true;
		}

		bool GetSoftBodyDeformedWireframe(entt::entity entity, std::vector<std::pair<glm::vec3, glm::vec3>>& outWorldEdges) const
		{
			outWorldEdges.clear();
			const auto it = m_SoftBodies.find(entity);
			if (it == m_SoftBodies.end() || !CanSimulate(entity, it->second.BodyId)) return false;

			JPH::BodyLockRead lock(m_System.GetBodyLockInterface(), it->second.BodyId);
			if (!lock.Succeeded()) return false;
			const JPH::Body& body = lock.GetBody();
			const auto* mp = static_cast<const JPH::SoftBodyMotionProperties*>(body.GetMotionProperties());
			if (!mp || !mp->GetSettings()) return false;

			const JPH::RMat44 comTransform = body.GetCenterOfMassTransform();
			const auto& verts = mp->GetVertices();
			const auto& edges = mp->GetSettings()->mEdgeConstraints;
			outWorldEdges.reserve(edges.size());
			for (const auto& e : edges)
			{
				if (e.mVertex[0] < verts.size() && e.mVertex[1] < verts.size())
				{
					outWorldEdges.emplace_back(
						ToGlm(comTransform * verts[e.mVertex[0]].mPosition),
						ToGlm(comTransform * verts[e.mVertex[1]].mPosition));
				}
			}
			return !outWorldEdges.empty();
		}

		bool GetSoftBodyRenderMeshData(entt::entity entity, std::vector<Asset::WModelVertex>& outWorldVertices, std::vector<uint32_t>& outIndices) const
		{
			outWorldVertices.clear();
			outIndices.clear();
			const auto it = m_SoftBodies.find(entity);
			if (it == m_SoftBodies.end() || !CanSimulate(entity, it->second.BodyId)) return false;

			JPH::BodyLockRead lock(m_System.GetBodyLockInterface(), it->second.BodyId);
			if (!lock.Succeeded()) return false;
			const JPH::Body& body = lock.GetBody();
			const auto* mp = static_cast<const JPH::SoftBodyMotionProperties*>(body.GetMotionProperties());
			if (!mp || !mp->GetSettings()) return false;

			const JPH::RMat44 comTransform = body.GetCenterOfMassTransform();
			const auto& verts = mp->GetVertices();
			const auto& faces = mp->GetSettings()->mFaces;
			if (verts.empty() || faces.empty()) return false;

			outWorldVertices.resize(verts.size());
			glm::vec3 minP(1e30f), maxP(-1e30f);
			for (size_t i = 0; i < verts.size(); ++i)
			{
				const glm::vec3 wp = ToGlm(comTransform * verts[i].mPosition);
				outWorldVertices[i].Position = wp;
				outWorldVertices[i].Normal = glm::vec3(0.0f);
				minP = glm::min(minP, wp);
				maxP = glm::max(maxP, wp);
			}
			const glm::vec3 span = glm::max(maxP - minP, glm::vec3(1e-4f));
			for (size_t i = 0; i < verts.size(); ++i)
			{
				const glm::vec3 rel = (outWorldVertices[i].Position - minP) / span;
				outWorldVertices[i].TexCoord = glm::vec2(rel.x, rel.y > rel.z ? rel.y : rel.z);
			}
			outIndices.reserve(faces.size() * 3u);
			for (const auto& f : faces)
			{
				if (f.mVertex[0] >= verts.size() || f.mVertex[1] >= verts.size() || f.mVertex[2] >= verts.size())
					continue;
				const uint32_t i0 = f.mVertex[0];
				const uint32_t i1 = f.mVertex[1];
				const uint32_t i2 = f.mVertex[2];
				outIndices.push_back(i0);
				outIndices.push_back(i1);
				outIndices.push_back(i2);
				const glm::vec3 fn = glm::cross(
					outWorldVertices[i1].Position - outWorldVertices[i0].Position,
					outWorldVertices[i2].Position - outWorldVertices[i0].Position);
				outWorldVertices[i0].Normal += fn;
				outWorldVertices[i1].Normal += fn;
				outWorldVertices[i2].Normal += fn;
			}
			for (auto& v : outWorldVertices)
			{
				const float len = glm::length(v.Normal);
				v.Normal = (std::isfinite(len) && len > 1e-6f) ? (v.Normal / len) : glm::vec3(0.0f, 1.0f, 0.0f);
			}
			return !outIndices.empty();
		}
	};

	Physics3DWorld::Physics3DWorld() = default;
	Physics3DWorld::~Physics3DWorld() { Stop(); }

	bool Physics3DWorld::ValidateScene(const Scene& scene, std::string* error)
	{
		const auto reject = [error](const std::string& message) -> bool
		{
			if (error) *error = message;
			return false;
		};

		const entt::registry& registry = scene.GetRegistry();

		for (const entt::entity entity : registry.view<TransformComponent>())
		{
			if (HasAny2DPhysics(registry, entity) && HasAny3DPhysics(registry, entity))
				return reject("[Physics3D] entity " + EntityLabel(entity) +
					" mixes 2D and 3D physics components; split into separate entities");
		}

		const auto jointComponents = registry.view<JointComponent>();
		for (const entt::entity jointEntity : jointComponents)
		{
			const JointComponent& joint = jointComponents.get<JointComponent>(jointEntity);
			if (joint.Connected == entt::null || !registry.valid(joint.Connected)) continue;
			const JointComponent* other = registry.try_get<JointComponent>(joint.Connected);
			if (other && other->Connected == jointEntity)
				return reject("[Physics3D] entities " + EntityLabel(jointEntity) + " and " + EntityLabel(joint.Connected) +
					" mutually reference each other via JointComponent.Connected; author the joint on exactly one "
					"of the two bodies (mutual references would create the same constraint twice)");
		}

		try
		{
			const auto rigidBodies = registry.view<RigidBody3DComponent>();
			for (const entt::entity entity : rigidBodies)
			{
				const TransformComponent* transform = registry.try_get<TransformComponent>(entity);
				if (transform) ValidatePositiveScale(entity, *transform);
				ValidateBoxCollider(registry, entity);
				ValidateSphereCollider(registry, entity);
				ValidateCapsuleCollider(registry, entity);
				ValidateConvexCollider(registry, entity);
				if (const auto* meshCol = registry.try_get<MeshCollider3DComponent>(entity))
				{
					const auto& rb = rigidBodies.get<RigidBody3DComponent>(entity);
					if (meshCol->Mode == MeshCollider3DComponent::ColliderMode::StaticTriangles &&
						rb.Type != RigidBody3DComponent::MotionType::Static)
					{
						return reject("[Physics3D] entity " + EntityLabel(entity) +
							" MeshCollider3D StaticTriangles is only supported on Static bodies");
					}
				}
			}
		}
		catch (const std::exception& exception)
		{
			return reject(exception.what());
		}
		return true;
	}

	void Physics3DWorld::Start(Scene& scene)
	{
		if (m_Impl)
			throw std::logic_error("Physics3DWorld::Start requires a stopped world; call Stop() first");

		std::string error;
		if (!ValidateScene(scene, &error))
			throw std::logic_error(error);

		AcquireJoltRuntime();
		try
		{
			float gravity = PhysicsSettings::Get().Gravity;
			if (!std::isfinite(gravity))
			{
				WLD_CORE_WARN("Physics3D: physics.gravity non-finite ({0}), falling back to default {1}",
					gravity, Physics3DWorld::kGravity);
				gravity = Physics3DWorld::kGravity;
			}
			const float sceneOverride = scene.GetWorldSettings().Gravity;
			if (std::isfinite(sceneOverride))
				gravity = sceneOverride;
			m_Impl = std::make_unique<Impl>(*this, gravity);
			m_Impl->Start(scene);
		}
		catch (...)
		{
			if (m_Impl) m_Impl->Stop();
			m_Impl.reset();
			ReleaseJoltRuntime();
			throw;
		}
	}

	void Physics3DWorld::Stop()
	{
		if (!m_Impl) return;
		m_Impl->Stop();
		m_Impl.reset();
		ReleaseJoltRuntime();
	}

	void Physics3DWorld::RequireStarted(const char* operation) const
	{
		if (!m_Impl)
			throw std::logic_error(std::string("Physics3DWorld::") + operation +
				" requires a running 3D physics world; call Start(Scene&) first");
	}

	void Physics3DWorld::Step(float fixedDeltaSeconds)
	{
		RequireStarted("Step");
		if (!(fixedDeltaSeconds > 0.0f)) return;
		m_Impl->Step(fixedDeltaSeconds);
	}

	void Physics3DWorld::SyncTransforms()
	{
		RequireStarted("SyncTransforms");
		m_Impl->SyncTransforms(*m_Impl->m_Scene);
	}

	bool Physics3DWorld::IsUsingMultithreadedJobSystem() const
	{
		return m_Impl != nullptr && m_Impl->IsMultithreadedSelected();
	}

	uint32_t Physics3DWorld::GetBodyCount() const
	{
		if (!m_Impl) return 0u;
		return m_Impl->m_System.GetNumBodies();
	}

	uint32_t Physics3DWorld::GetActiveBodyCount() const
	{
		if (!m_Impl) return 0u;
		return m_Impl->m_System.GetNumActiveBodies(JPH::EBodyType::RigidBody) +
			m_Impl->m_System.GetNumActiveBodies(JPH::EBodyType::SoftBody);
	}

	uint32_t Physics3DWorld::GetMaxBodiesCapacity() const
	{
		return kDefaultMaxBodies;
	}

	uint32_t Physics3DWorld::GetLastSyncedBodyCount() const
	{
		return m_Impl ? m_Impl->m_LastSyncedBodyCount : 0u;
	}

	uint32_t Physics3DWorld::GetTerrainHeightFieldCount() const
	{
		return m_Impl ? static_cast<uint32_t>(m_Impl->m_TerrainBodies.size()) : 0u;
	}

	bool Physics3DWorld::HasAll3DCollidersInBVH() const
	{
		return m_Impl != nullptr && m_Impl->HasAll3DCollidersInBVH();
	}

	bool Physics3DWorld::EnsureBody(entt::entity entity)
	{
		if (!m_Impl || !m_Impl->InActiveLayer(entity)) return false;
		const entt::registry& registry = static_cast<const Scene&>(*m_Impl->m_Scene).GetRegistry();
		const auto id = m_Impl->CreateSingleRigidBody(registry, entity, nullptr);
		return m_Impl->CanSimulate(entity, id);
	}

	void Physics3DWorld::CollectClothColliders(const glm::vec3& minBounds, const glm::vec3& maxBounds,
		entt::entity exclude, float dt, std::vector<ClothCollider>& result) const
	{
		if (!m_Impl || !glm::all(glm::lessThanEqual(minBounds,maxBounds))) return;
		const JPH::AABox bounds(ToJoltVec3(minBounds),ToJoltVec3(maxBounds));
		JPH::AllHitCollisionCollector<JPH::TransformedShapeCollector> hits;
		m_Impl->m_System.GetNarrowPhaseQuery().CollectTransformedShapes(bounds,hits);
		std::sort(hits.mHits.begin(),hits.mHits.end(),[](const JPH::TransformedShape& a, const JPH::TransformedShape& b) {
			if (a.mBodyID != b.mBodyID) return a.mBodyID < b.mBodyID;
			return a.mSubShapeIDCreator.GetID().GetValue() < b.mSubShapeIDCreator.GetID().GetValue();
		});
		for (const auto& shape : hits.mHits)
		{
			if (!shape.mShape || shape.mBodyID.IsInvalid()) continue;
			const auto entity = m_Impl->FindEntity(shape.mBodyID);
			if (entity == exclude || (entity != entt::null && !m_Impl->m_Scene->IsEntityInActiveDataLayers(entity))) continue;
			JPH::BodyLockRead lock(m_Impl->m_System.GetBodyLockInterface(),shape.mBodyID);
			if (!lock.Succeeded()) continue;
			const auto& body = lock.GetBody();
			if (body.IsSensor() || body.GetBodyType() != JPH::EBodyType::RigidBody) continue;
			ClothCollider c;
			c.Body = shape.mBodyID.GetIndexAndSequenceNumber();
			c.Friction = body.GetFriction();
			c.CenterOfMass = ToGlm(body.GetCenterOfMassPosition());
			if (body.IsDynamic())
			{
				c.InverseMass = body.GetMotionProperties()->GetInverseMass();
				const JPH::Mat44 inertia = body.GetInverseInertia();
				c.InverseInertia = glm::mat3(ToGlmVec3(inertia.GetAxisX()),ToGlmVec3(inertia.GetAxisY()),ToGlmVec3(inertia.GetAxisZ()));
			}
			const auto linear = body.IsStatic() ? glm::vec3(0) : ToGlmVec3(body.GetLinearVelocity());
			const auto angular = body.IsStatic() ? glm::vec3(0) : ToGlmVec3(body.GetAngularVelocity());
			const float speed = glm::length(angular);
			const glm::quat inverseStep = speed > 1.e-6f ? glm::angleAxis(-dt * speed, angular/speed) : glm::quat(1,0,0,0);
			auto previous = [&](const glm::vec3& p) { return c.CenterOfMass-linear*dt + inverseStep*(p-c.CenterOfMass); };
			c.A = ToGlm(shape.mShapePositionCOM);
			c.Rotation = ToGlmQuat(shape.mShapeRotation);
			c.OldRotation = inverseStep * c.Rotation;
			const auto scale = glm::abs(ToGlmVec3(shape.GetShapeScale()));
			switch (shape.mShape->GetSubType())
			{
			case JPH::EShapeSubType::Box:
				c.Kind = ClothColliderKind::Box;
				c.HalfExtents = scale * ToGlmVec3(static_cast<const JPH::BoxShape*>(shape.mShape.GetPtr())->GetHalfExtent());
				break;
			case JPH::EShapeSubType::Sphere:
				c.Kind = ClothColliderKind::Sphere;
				c.Radius = MaxComponent(scale) * static_cast<const JPH::SphereShape*>(shape.mShape.GetPtr())->GetRadius();
				c.B = c.A;
				break;
			case JPH::EShapeSubType::Capsule:
			{
				c.Kind = ClothColliderKind::Capsule;
				const auto* capsule = static_cast<const JPH::CapsuleShape*>(shape.mShape.GetPtr());
				const auto offset = c.Rotation * glm::vec3(0,scale.y * capsule->GetHalfHeightOfCylinder(),0);
				c.Radius = MaxComponent(scale) * capsule->GetRadius();
				c.B = c.A + offset;
				c.A -= offset;
				break;
			}
			default:
			{
				// Extract only the overlapping leaves of the cooked triangle mesh / terrain heightfield.
				JPH::TransformedShape::GetTrianglesContext context;
				shape.GetTrianglesStart(context,bounds,JPH::RVec3::sZero());
				JPH::Float3 vertices[3*64];
				c.Kind = ClothColliderKind::Triangle;
				while (const int n = shape.GetTrianglesNext(context,64,vertices))
				{
					for (int i = 0; i < n; ++i)
					{
						const auto point = [&](int k) { const auto& v = vertices[3*i+k]; return glm::vec3(v.x,v.y,v.z); };
						c.A = point(0); c.B = point(1); c.C = point(2);
						if (glm::any(glm::lessThan(glm::max(c.A,glm::max(c.B,c.C)),minBounds)) ||
							glm::any(glm::greaterThan(glm::min(c.A,glm::min(c.B,c.C)),maxBounds))) continue;
						c.OldA = previous(c.A); c.OldB = previous(c.B); c.OldC = previous(c.C);
						result.push_back(c);
					}
				}
				continue;
			}
			}
			c.OldA = previous(c.A);
			c.OldB = previous(c.B);
			result.push_back(c);
		}
	}

	void Physics3DWorld::ApplyClothFeedback(const std::vector<ClothBodyCorrection>& corrections)
	{
		if (!m_Impl) return;
		auto& bodies = m_Impl->m_System.GetBodyInterface();
		for (const auto& delta : corrections)
		{
			auto finite = [](const glm::vec3& v) { return std::isfinite(glm::dot(v,v)); };
			if (delta.Body == UINT32_MAX || !finite(delta.Translation) || !finite(delta.RotationVector)
				|| !finite(delta.LinearVelocity) || !finite(delta.AngularVelocity)) continue;
			const JPH::BodyID id(delta.Body);
			const auto entity = m_Impl->FindEntity(id);
			if (!m_Impl->CanSimulate(entity, id) || bodies.GetMotionType(id) != JPH::EMotionType::Dynamic) continue;
			JPH::RVec3 origin;
			JPH::Quat rotation;
			bodies.GetPositionAndRotation(id,origin,rotation);
			const auto center = ToGlm(bodies.GetCenterOfMassPosition(id));
			const float angle = glm::length(delta.RotationVector);
			const glm::quat turn = angle > 1.e-8f ? glm::angleAxis(angle,delta.RotationVector/angle) : glm::quat(1,0,0,0);
			const auto nextOrigin = center + delta.Translation + turn * (ToGlm(origin) - center);
			const auto nextRotation = glm::normalize(turn * ToGlmQuat(rotation));
			bodies.SetPositionAndRotation(id,ToJoltPosition(nextOrigin),ToJoltQuat(nextRotation),JPH::EActivation::Activate);
			bodies.AddLinearAndAngularVelocity(id,ToJoltVec3(delta.LinearVelocity),ToJoltVec3(delta.AngularVelocity));
			// Ragdoll limbs share an entity. Only its registered root drives that transform.
			const auto root = m_Impl->m_Bodies.find(entity);
			if (root != m_Impl->m_Bodies.end() && root->second == id)
				m_Impl->WriteRigidPose(entity,nextOrigin,nextRotation);
		}
	}

	bool Physics3DWorld::ResetRigidBody3D(entt::entity entity)
	{
		if (!m_Impl || !m_Impl->InActiveLayer(entity) || m_Impl->m_Scene->IsPendingDestroy(entity)) return false;
		const auto body = m_Impl->m_Bodies.find(entity);
		if (body == m_Impl->m_Bodies.end() || !m_Impl->CanSimulate(entity, body->second)) return false;
		const auto id = body->second;
		const auto initial = m_Impl->m_InitialPoses.find(id.GetIndexAndSequenceNumber());
		auto& bodies = m_Impl->m_System.GetBodyInterface();
		if (initial == m_Impl->m_InitialPoses.end() || bodies.GetMotionType(id) != JPH::EMotionType::Dynamic)
			return false;
		auto& registry = const_cast<entt::registry&>(static_cast<const Scene&>(*m_Impl->m_Scene).GetRegistry());
		auto* transform = registry.try_get<TransformComponent>(entity);
		const auto* rb = registry.try_get<RigidBody3DComponent>(entity);
		auto local = initial->second;
		if (!transform || !rb || rb->Type != RigidBody3DComponent::MotionType::Dynamic
			|| !m_Impl->LocalPose(entity, local.Position, local.Rotation)) return false;

		bodies.SetPositionRotationAndVelocity(id, ToJoltPosition(initial->second.Position),
			ToJoltQuat(initial->second.Rotation), JPH::Vec3::sZero(), JPH::Vec3::sZero());
		bodies.InvalidateContactCache(id);
		for (auto& joint : m_Impl->m_JointRecords)
			if ((joint.Owner == entity || joint.Other == entity) && joint.Constraint) joint.Constraint->ResetWarmStart();
		bodies.ActivateBody(id);
		// A reset is a discontinuity. Even a sub-millimetre change must reach
		// ECS and must not interpolate from the old, possibly distant pose.
		transform->Location = local.Position;
		transform->Rotation = local.Rotation;
		transform->SetDirty();
		if (auto* previous = registry.try_get<PhysicsInterpolationState>(entity))
		{
			previous->PreviousLocation = transform->Location;
			previous->PreviousRotation = transform->Rotation;
			previous->PreviousScale = transform->Scale;
			previous->Valid = true;
		}
		return true;
	}

	bool Physics3DWorld::ApplyLinearImpulse(entt::entity entity, const glm::vec3& impulse)
	{
		if (!m_Impl) return false;
		const auto it = m_Impl->m_Bodies.find(entity);
		if (it != m_Impl->m_Bodies.end())
		{
			if (!m_Impl->CanSimulate(entity, it->second)) return false;
			m_Impl->m_System.GetBodyInterface().AddImpulse(it->second, ToJoltVec3(impulse));
			return true;
		}
		const auto ragIt = m_Impl->m_Ragdolls.find(entity);
		if (ragIt != m_Impl->m_Ragdolls.end() && !ragIt->second.LimbBodies.empty())
		{
			if (!m_Impl->CanSimulate(entity, ragIt->second.LimbBodies[0])) return false;
			m_Impl->m_System.GetBodyInterface().AddImpulse(ragIt->second.LimbBodies[0], ToJoltVec3(impulse));
			return true;
		}
		const auto sbIt = m_Impl->m_SoftBodies.find(entity);
		if (sbIt != m_Impl->m_SoftBodies.end())
		{
			if (!m_Impl->CanSimulate(entity, sbIt->second.BodyId)) return false;
			JPH::BodyLockWrite lock(m_Impl->m_System.GetBodyLockInterface(), sbIt->second.BodyId);
			if (lock.Succeeded())
			{
				auto* mp = static_cast<JPH::SoftBodyMotionProperties*>(lock.GetBody().GetMotionProperties());
				if (mp)
				{
					const JPH::Vec3 jImp = ToJoltVec3(impulse);
					for (auto& v : mp->GetVertices())
						if (v.mInvMass > 0.0f) v.mVelocity += jImp * v.mInvMass;
					m_Impl->m_System.GetBodyInterfaceNoLock().ActivateBody(sbIt->second.BodyId);
					return true;
				}
			}
		}
		return false;
	}

	void Physics3DWorld::ApplyAngularImpulse(entt::entity entity, const glm::vec3& angularImpulse)
	{
		if (!m_Impl) return;
		const auto it = m_Impl->m_Bodies.find(entity);
		if (it != m_Impl->m_Bodies.end() && m_Impl->CanSimulate(entity, it->second))
			m_Impl->m_System.GetBodyInterface().AddAngularImpulse(it->second, ToJoltVec3(angularImpulse));
	}

	bool Physics3DWorld::SetLinearVelocity(entt::entity entity, const glm::vec3& velocity)
	{
		if (!m_Impl) return false;
		const auto it = m_Impl->m_Bodies.find(entity);
		if (it != m_Impl->m_Bodies.end())
		{
			if (!m_Impl->CanSimulate(entity, it->second)) return false;
			m_Impl->m_System.GetBodyInterface().SetLinearVelocity(it->second, ToJoltVec3(velocity));
			return true;
		}
		const auto ragIt = m_Impl->m_Ragdolls.find(entity);
		if (ragIt != m_Impl->m_Ragdolls.end() && !ragIt->second.LimbBodies.empty())
		{
			if (!m_Impl->CanSimulate(entity, ragIt->second.LimbBodies[0])) return false;
			const JPH::Vec3 jVel = ToJoltVec3(velocity);
			for (const JPH::BodyID& bid : ragIt->second.LimbBodies)
				m_Impl->m_System.GetBodyInterface().SetLinearVelocity(bid, jVel);
			return true;
		}
		const auto sbIt = m_Impl->m_SoftBodies.find(entity);
		if (sbIt != m_Impl->m_SoftBodies.end())
		{
			if (!m_Impl->CanSimulate(entity, sbIt->second.BodyId)) return false;
			JPH::BodyLockWrite lock(m_Impl->m_System.GetBodyLockInterface(), sbIt->second.BodyId);
			if (lock.Succeeded())
			{
				auto* mp = static_cast<JPH::SoftBodyMotionProperties*>(lock.GetBody().GetMotionProperties());
				if (mp)
				{
					const JPH::Vec3 jVel = ToJoltVec3(velocity);
					for (auto& v : mp->GetVertices())
						if (v.mInvMass > 0.0f) v.mVelocity = jVel;
					m_Impl->m_System.GetBodyInterfaceNoLock().ActivateBody(sbIt->second.BodyId);
					return true;
				}
			}
		}
		return false;
	}

	glm::vec3 Physics3DWorld::GetLinearVelocity(entt::entity entity) const
	{
		if (!m_Impl) return glm::vec3(0.0f);
		const auto it = m_Impl->m_Bodies.find(entity);
		if (it != m_Impl->m_Bodies.end() && m_Impl->CanSimulate(entity, it->second))
			return ToGlmVec3(m_Impl->m_System.GetBodyInterface().GetLinearVelocity(it->second));
		return glm::vec3(0.0f);
	}

	void Physics3DWorld::SetAngularVelocity(entt::entity entity, const glm::vec3& angularVelocity)
	{
		if (!m_Impl) return;
		const auto it = m_Impl->m_Bodies.find(entity);
		if (it != m_Impl->m_Bodies.end() && m_Impl->CanSimulate(entity, it->second))
			m_Impl->m_System.GetBodyInterface().SetAngularVelocity(it->second, ToJoltVec3(angularVelocity));
	}

	glm::vec3 Physics3DWorld::GetAngularVelocity(entt::entity entity) const
	{
		if (!m_Impl) return glm::vec3(0.0f);
		const auto it = m_Impl->m_Bodies.find(entity);
		if (it != m_Impl->m_Bodies.end() && m_Impl->CanSimulate(entity, it->second))
			return ToGlmVec3(m_Impl->m_System.GetBodyInterface().GetAngularVelocity(it->second));
		return glm::vec3(0.0f);
	}

	void Physics3DWorld::SetContactCallback(std::function<void(const Physics::ContactEvent&)> callback)
	{
		m_ContactCallback = std::move(callback);
	}

	void Physics3DWorld::SetTriggerCallback(std::function<void(const Physics::TriggerEvent&)> callback)
	{
		m_TriggerCallback = std::move(callback);
	}

	void Physics3DWorld::EmitContactEvent(const Physics::ContactEvent& event) const
	{
		if (!m_ContactCallback) return;
		try { m_ContactCallback(event); }
		catch (const std::exception& exception) { WLD_CORE_ERROR("[Physics3D] contact callback failed: {0}", exception.what()); }
		catch (...) { WLD_CORE_ERROR("[Physics3D] contact callback failed: unknown exception"); }
	}

	void Physics3DWorld::EmitTriggerEvent(const Physics::TriggerEvent& event) const
	{
		if (!m_TriggerCallback) return;
		try { m_TriggerCallback(event); }
		catch (const std::exception& exception) { WLD_CORE_ERROR("[Physics3D] trigger callback failed: {0}", exception.what()); }
		catch (...) { WLD_CORE_ERROR("[Physics3D] trigger callback failed: unknown exception"); }
	}

	void Physics3DWorld::CollectDebugLines(std::vector<DebugLine>& outLines) const
	{
		RequireStarted("CollectDebugLines");
		m_Impl->CollectDebugLines(outLines);
	}

	void Physics3DWorld::DestroyBody(entt::entity entity)
	{
		if (!m_Impl) return;
		m_Impl->DestroyBody(entity);
	}

	void Physics3DWorld::RefreshBodyFilter(entt::entity entity)
	{
		if (!m_Impl) return;
		m_Impl->RefreshBodyFilter(entity);
	}

	void Physics3DWorld::RefreshAllBodyFilters()
	{
		if (!m_Impl) return;
		m_Impl->RefreshAllBodyFilters();
	}

	void Physics3DWorld::CreateJoint(entt::entity owner, entt::entity other, int kind,
		const glm::vec3& anchorSelf, const glm::vec3& anchorOther, const glm::vec3& axis,
		float minDistance, float maxDistance, bool enableCollision)
	{
		CreateJoint(owner, other, kind, anchorSelf, anchorOther, axis, minDistance, maxDistance, enableCollision, false, 0.0f, 100.0f);
	}

	void Physics3DWorld::CreateJoint(entt::entity owner, entt::entity other, int kind,
		const glm::vec3& anchorSelf, const glm::vec3& anchorOther, const glm::vec3& axis,
		float minDistance, float maxDistance, bool enableCollision,
		bool enableMotor, float motorTargetVelocity, float motorMaxForce)
	{
		RequireStarted("CreateJoint");
		m_Impl->CreateJoint(owner, other, kind, anchorSelf, anchorOther, axis,
			minDistance, maxDistance, enableCollision, enableMotor, motorTargetVelocity, motorMaxForce);
	}

	void Physics3DWorld::DestroyJoints(entt::entity entity)
	{
		if (!m_Impl) return;
		m_Impl->DestroyJoints(entity);
	}

	void Physics3DWorld::DestroyAllJoints()
	{
		if (!m_Impl) return;
		m_Impl->DestroyAllJoints();
	}

	bool Physics3DWorld::TryGetBodyTransform(entt::entity entity, glm::vec3* outLocation, glm::quat* outRotation) const
	{
		if (!m_Impl) return false;
		return m_Impl->TryGetBodyTransform(entity, outLocation, outRotation);
	}

	bool Physics3DWorld::GetBodyMotionQualityIsLinearCast(entt::entity entity) const
	{
		if (!m_Impl) return false;
		return m_Impl->GetBodyMotionQualityIsLinearCast(entity);
	}

	bool Physics3DWorld::RaycastBVH(const glm::vec3& origin, const glm::vec3& direction, float maxDistance,
		uint32_t layerMask, entt::entity* outEntity, glm::vec3* outPoint,
		glm::vec3* outNormal, float* outDistance) const
	{
		if (!m_Impl) return false;
		return m_Impl->RaycastBVH(origin, direction, maxDistance, layerMask, outEntity, outPoint, outNormal, outDistance);
	}

	bool Physics3DWorld::SphereCastBVH(const glm::vec3& origin, float radius, const glm::vec3& direction, float maxDistance,
		uint32_t layerMask, entt::entity* outEntity, glm::vec3* outPoint,
		glm::vec3* outNormal, float* outDistance, float* outPenetration) const
	{
		if (!m_Impl || radius <= 0.0f) return false;
		JPH::SphereShape shape(radius);
		return m_Impl->CastShapeBVH(&shape, origin, direction, maxDistance, layerMask,
			outEntity, outPoint, outNormal, outDistance, outPenetration);
	}

	bool Physics3DWorld::CapsuleCastBVH(const glm::vec3& origin, float radius, float halfHeight,
		const glm::vec3& direction, float maxDistance, uint32_t layerMask,
		entt::entity* outEntity, glm::vec3* outPoint, glm::vec3* outNormal,
		float* outDistance, float* outPenetration) const
	{
		if (!m_Impl || radius <= 0.0f || halfHeight < 0.0f) return false;
		JPH::CapsuleShape shape(halfHeight, radius);
		return m_Impl->CastShapeBVH(&shape, origin, direction, maxDistance, layerMask,
			outEntity, outPoint, outNormal, outDistance, outPenetration);
	}

	bool Physics3DWorld::BoxCastBVH(const glm::vec3& origin, const glm::vec3& halfExtents,
		const glm::vec3& direction, float maxDistance, uint32_t layerMask,
		entt::entity* outEntity, glm::vec3* outPoint, glm::vec3* outNormal,
		float* outDistance, float* outPenetration) const
	{
		if (!m_Impl || halfExtents.x <= 0.0f || halfExtents.y <= 0.0f || halfExtents.z <= 0.0f) return false;
		JPH::BoxShape shape(ToJoltVec3(halfExtents));
		return m_Impl->CastShapeBVH(&shape, origin, direction, maxDistance, layerMask,
			outEntity, outPoint, outNormal, outDistance, outPenetration);
	}

	void Physics3DWorld::OverlapSphereBVH(const glm::vec3& center, float radius, uint32_t layerMask,
		std::vector<entt::entity>& outEntities) const
	{
		if (!m_Impl || radius <= 0.0f) return;
		JPH::SphereShape shape(radius);
		m_Impl->CollideShapeOverlapBVH(&shape, center, layerMask, outEntities);
	}

	void Physics3DWorld::OverlapBoxBVH(const glm::vec3& center, const glm::vec3& halfExtents, uint32_t layerMask,
		std::vector<entt::entity>& outEntities) const
	{
		if (!m_Impl || halfExtents.x <= 0.0f || halfExtents.y <= 0.0f || halfExtents.z <= 0.0f) return;
		JPH::BoxShape shape(ToJoltVec3(halfExtents));
		m_Impl->CollideShapeOverlapBVH(&shape, center, layerMask, outEntities);
	}

	bool Physics3DWorld::ActivateRagdoll(entt::entity entity, const glm::vec3& pelvisImpulse)
	{
		if (!m_Impl) return false;
		return m_Impl->ActivateRagdoll(entity, pelvisImpulse);
	}

	bool Physics3DWorld::TriggerFracture(entt::entity entity, const glm::vec3& impactPoint,
		const glm::vec3& impactNormal, float impulseMagnitude)
	{
		if (!m_Impl) return false;
		return m_Impl->TriggerFracture(entity, impactPoint, impactNormal, impulseMagnitude);
	}

	bool Physics3DWorld::GetSoftBodyDeformedVertices(entt::entity entity, std::vector<glm::vec3>& outWorldVertices) const
	{
		if (!m_Impl) return false;
		return m_Impl->GetSoftBodyDeformedVertices(entity, outWorldVertices);
	}

	bool Physics3DWorld::GetSoftBodyDeformedWireframe(entt::entity entity, std::vector<std::pair<glm::vec3, glm::vec3>>& outWorldEdges) const
	{
		if (!m_Impl) return false;
		return m_Impl->GetSoftBodyDeformedWireframe(entity, outWorldEdges);
	}

	bool Physics3DWorld::GetSoftBodyRenderMeshData(entt::entity entity, std::vector<Asset::WModelVertex>& outWorldVertices, std::vector<uint32_t>& outIndices) const
	{
		if (!m_Impl) return false;
		return m_Impl->GetSoftBodyRenderMeshData(entity, outWorldVertices, outIndices);
	}

	bool Physics3DWorld::GetRagdollBoneTransforms(entt::entity entity, std::vector<glm::vec3>& outPositions, std::vector<glm::quat>& outRotations, std::vector<glm::vec3>& outHalfExtents) const
	{
		if (!m_Impl) return false;
		return m_Impl->GetRagdollBoneTransforms(entity, outPositions, outRotations, outHalfExtents);
	}
}
