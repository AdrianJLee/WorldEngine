#pragma once

#include "World/Core/Export.h"
#include "World/Asset/WModelIO.h"
#include "World/Physics/PhysicsEvents.h"

#include <entt.hpp>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace World
{
	class Scene;
	struct ClothCollider;
	struct ClothBodyCorrection;

	struct DebugLine
	{
		glm::vec3 Begin { 0.0f };
		glm::vec3 End { 0.0f };
	};

	class WLD_API Physics3DWorld
	{
	public:
		static constexpr float kGravity = -9.81f;
		static constexpr uint32_t kDefaultMaxBodies = 65536;
		static constexpr uint32_t kDefaultMaxBodyPairs = 65536;
		static constexpr uint32_t kDefaultMaxContactConstraints = 32768;

		Physics3DWorld();
		~Physics3DWorld();
		Physics3DWorld(const Physics3DWorld&) = delete;
		Physics3DWorld& operator=(const Physics3DWorld&) = delete;

		static bool ValidateScene(const Scene& scene, std::string* error);

		void Start(Scene& scene);
		void Stop();
		bool IsStarted() const { return m_Impl != nullptr; }

		void Step(float fixedDeltaSeconds);
		void SyncTransforms();
		bool IsUsingMultithreadedJobSystem() const;

		// High-throughput capacity & active-body telemetry
		uint32_t GetBodyCount() const;
		uint32_t GetActiveBodyCount() const;
		uint32_t GetMaxBodiesCapacity() const;
		uint32_t GetLastSyncedBodyCount() const;
		uint32_t GetTerrainHeightFieldCount() const;
		bool HasAll3DCollidersInBVH() const;

		// Dynamic runtime body creation & manipulation
		bool EnsureBody(entt::entity entity);
		void DestroyBody(entt::entity entity);
		void RefreshBodyFilter(entt::entity entity);
		void RefreshAllBodyFilters();

		bool ApplyLinearImpulse(entt::entity entity, const glm::vec3& impulse);
		// Teleport a participating dynamic rigid body to this run's initial
		// world pose, clear its velocities and wake it for the next step.
		bool ResetRigidBody3D(entt::entity entity);
		void CollectClothColliders(const glm::vec3& minBounds, const glm::vec3& maxBounds,
			entt::entity exclude, float dt, std::vector<ClothCollider>& appendTo) const;
		void ApplyClothFeedback(const std::vector<ClothBodyCorrection>& corrections);
		void ApplyAngularImpulse(entt::entity entity, const glm::vec3& angularImpulse);
		bool SetLinearVelocity(entt::entity entity, const glm::vec3& velocity);
		glm::vec3 GetLinearVelocity(entt::entity entity) const;
		void SetAngularVelocity(entt::entity entity, const glm::vec3& angularVelocity);
		glm::vec3 GetAngularVelocity(entt::entity entity) const;

		void SetContactCallback(std::function<void(const Physics::ContactEvent&)> callback);
		void SetTriggerCallback(std::function<void(const Physics::TriggerEvent&)> callback);

		void CollectDebugLines(std::vector<DebugLine>& outLines) const;

		// Constraints & motors (Fixed=0, Distance=1, Hinge=2, Slider=3, Cone=4, SwingTwist=5, SixDOF=6)
		void CreateJoint(entt::entity owner, entt::entity other, int kind,
			const glm::vec3& anchorSelf, const glm::vec3& anchorOther, const glm::vec3& axis,
			float minDistance, float maxDistance, bool enableCollision);
		void CreateJoint(entt::entity owner, entt::entity other, int kind,
			const glm::vec3& anchorSelf, const glm::vec3& anchorOther, const glm::vec3& axis,
			float minDistance, float maxDistance, bool enableCollision,
			bool enableMotor, float motorTargetVelocity, float motorMaxForce);
		void DestroyJoints(entt::entity entity);
		void DestroyAllJoints();

		bool TryGetBodyTransform(entt::entity entity, glm::vec3* outLocation, glm::quat* outRotation) const;
		bool GetBodyMotionQualityIsLinearCast(entt::entity entity) const;

		// Jolt NarrowPhase 4-way SIMD BVH accelerated spatial queries
		bool RaycastBVH(const glm::vec3& origin, const glm::vec3& direction, float maxDistance,
			uint32_t layerMask, entt::entity* outEntity, glm::vec3* outPoint,
			glm::vec3* outNormal, float* outDistance) const;
		bool SphereCastBVH(const glm::vec3& origin, float radius, const glm::vec3& direction, float maxDistance,
			uint32_t layerMask, entt::entity* outEntity, glm::vec3* outPoint,
			glm::vec3* outNormal, float* outDistance, float* outPenetration) const;
		bool CapsuleCastBVH(const glm::vec3& origin, float radius, float halfHeight,
			const glm::vec3& direction, float maxDistance, uint32_t layerMask,
			entt::entity* outEntity, glm::vec3* outPoint, glm::vec3* outNormal,
			float* outDistance, float* outPenetration) const;
		bool BoxCastBVH(const glm::vec3& origin, const glm::vec3& halfExtents,
			const glm::vec3& direction, float maxDistance, uint32_t layerMask,
			entt::entity* outEntity, glm::vec3* outPoint, glm::vec3* outNormal,
			float* outDistance, float* outPenetration) const;
		void OverlapSphereBVH(const glm::vec3& center, float radius, uint32_t layerMask,
			std::vector<entt::entity>& outEntities) const;
		void OverlapBoxBVH(const glm::vec3& center, const glm::vec3& halfExtents, uint32_t layerMask,
			std::vector<entt::entity>& outEntities) const;

		// Advanced physical effects: Ragdoll, SoftBody XPBD, Real-Time Destruction
		bool ActivateRagdoll(entt::entity entity, const glm::vec3& pelvisImpulse = glm::vec3(0.0f));
		bool TriggerFracture(entt::entity entity, const glm::vec3& impactPoint,
			const glm::vec3& impactNormal, float impulseMagnitude);
		bool GetSoftBodyDeformedVertices(entt::entity entity, std::vector<glm::vec3>& outWorldVertices) const;
		bool GetSoftBodyDeformedWireframe(entt::entity entity, std::vector<std::pair<glm::vec3, glm::vec3>>& outWorldEdges) const;
		bool GetSoftBodyRenderMeshData(entt::entity entity, std::vector<Asset::WModelVertex>& outWorldVertices, std::vector<uint32_t>& outIndices) const;
		bool GetRagdollBoneTransforms(entt::entity entity, std::vector<glm::vec3>& outPositions, std::vector<glm::quat>& outRotations, std::vector<glm::vec3>& outHalfExtents) const;

	private:
		struct Impl;

		void RequireStarted(const char* operation) const;
		void EmitContactEvent(const Physics::ContactEvent& event) const;
		void EmitTriggerEvent(const Physics::TriggerEvent& event) const;

		std::unique_ptr<Impl> m_Impl;
		std::function<void(const Physics::ContactEvent&)> m_ContactCallback;
		std::function<void(const Physics::TriggerEvent&)> m_TriggerCallback;
	};
}
