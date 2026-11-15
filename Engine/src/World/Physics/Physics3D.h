#pragma once

#include "World/Core/Export.h"
#include "World/Physics/PhysicsEvents.h"

#include <entt.hpp>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace World
{
	class Scene;

	struct DebugLine
	{
		glm::vec3 Begin { 0.0f };
		glm::vec3 End { 0.0f };
	};

	//
	class WLD_API Physics3DWorld
	{
	public:
		static constexpr float kGravity = -9.81f;

		Physics3DWorld();
		~Physics3DWorld();
		Physics3DWorld(const Physics3DWorld&) = delete;
		Physics3DWorld& operator=(const Physics3DWorld&) = delete;

		//    vs RigidBody3D/BoxCollider3D/SphereCollider3D/CapsuleCollider3D/MeshCollider3D);
		static bool ValidateScene(const Scene& scene, std::string* error);

		void Start(Scene& scene);
		void Stop();
		bool IsStarted() const { return m_Impl != nullptr; }

		void Step(float fixedDeltaSeconds);
		void SyncTransforms();
		bool IsUsingMultithreadedJobSystem() const;

		void SetContactCallback(std::function<void(const Physics::ContactEvent&)> callback);
		void SetTriggerCallback(std::function<void(const Physics::TriggerEvent&)> callback);

		void CollectDebugLines(std::vector<DebugLine>& outLines) const;

		void DestroyBody(entt::entity entity);

		void CreateJoint(entt::entity owner, entt::entity other, int kind,
			const glm::vec3& anchorSelf, const glm::vec3& anchorOther, const glm::vec3& axis,
			float minDistance, float maxDistance, bool enableCollision);
		void DestroyJoints(entt::entity entity);
		void DestroyAllJoints();

		bool TryGetBodyTransform(entt::entity entity, glm::vec3* outLocation, glm::quat* outRotation) const;
		bool GetBodyMotionQualityIsLinearCast(entt::entity entity) const;
		void RefreshBodyFilter(entt::entity entity);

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
