#pragma once

#include "World/Asset/ProjectManifest.h"
#include "World/Core/Export.h"
#include "World/Physics/PhysicsSettings.h"
#include "World/Scene/Entity.h"
#include "World/Scene/Scene.h"

#include <entt.hpp>
#include <glm/glm.hpp>
#include <string_view>
#include <vector>

namespace World::Physics
{
	struct RaycastHit
	{
		entt::entity Entity = entt::null;
		glm::vec3 Point { 0.0f };
		glm::vec3 Normal { 0.0f, 1.0f, 0.0f };
		float Distance = 0.0f;
		bool Hit = false;
	};

	struct ShapeCastHit : public RaycastHit
	{
		float PenetrationDepth = 0.0f;
	};

	struct TraceHit : public RaycastHit
	{
		Asset::CollisionResponse Response = Asset::CollisionResponse::Ignore;
	};

	class WLD_API PhysicsQuerySystem
	{
	public:
		// Returns collision mask by channel name (defaults to 0xFFFFFFFF if not found).
		static uint32_t GetChannelMask(std::string_view channelName);

		// Raycast query from origin along direction up to maxDistance.
		static RaycastHit Raycast(Scene& scene, const glm::vec3& origin, const glm::vec3& direction,
		                          float maxDistance = 1000.0f, uint32_t layerMask = 0xFFFFFFFF);

		// Raycast query filtered by collision channel.
		static RaycastHit RaycastChannel(Scene& scene, const glm::vec3& origin, const glm::vec3& direction,
		                                 std::string_view channelName, float maxDistance = 1000.0f);

		// Trace query by Trace channel (returns closest blocking hit, skips overlaps/ignores).
		static TraceHit RaycastTrace(Scene& scene, const glm::vec3& origin, const glm::vec3& direction,
		                             std::string_view traceChannel, float maxDistance = 1000.0f);

		// 2D Raycast alias restricted to XY plane (Z axis ignored).
		static RaycastHit Raycast2D(Scene& scene, const glm::vec2& origin, const glm::vec2& direction,
		                            float maxDistance = 1000.0f, uint32_t layerMask = 0xFFFFFFFF);

		// Sphere and circle sweep query.
		static ShapeCastHit SphereCast(Scene& scene, const glm::vec3& origin, float radius,
		                               const glm::vec3& direction, float maxDistance = 1000.0f, uint32_t layerMask = 0xFFFFFFFF);

		// Capsule sweep query (3D and 2D capsules).
		static ShapeCastHit CapsuleCast(Scene& scene, const glm::vec3& origin, float radius, float halfHeight,
		                                const glm::vec3& direction, float maxDistance = 1000.0f, uint32_t layerMask = 0xFFFFFFFF);

		// Box sweep query.
		static ShapeCastHit BoxCast(Scene& scene, const glm::vec3& origin, const glm::vec3& halfExtents,
		                            const glm::vec3& direction, float maxDistance = 1000.0f, uint32_t layerMask = 0xFFFFFFFF);

		// Overlap query: sphere and circle.
		static std::vector<entt::entity> OverlapSphere(Scene& scene, const glm::vec3& center, float radius,
		                                               uint32_t layerMask = 0xFFFFFFFF);

		// Overlap query: box.
		static std::vector<entt::entity> OverlapBox(Scene& scene, const glm::vec3& center, const glm::vec3& halfExtents,
		                                            uint32_t layerMask = 0xFFFFFFFF);

		struct MoveAndSlide2DResult
		{
			glm::vec2 FinalPosition { 0.0f };
			glm::vec2 FinalVelocity { 0.0f };
			bool Collided { false };
		};

		// 2D kinematic character sliding controller (move_and_slide).
		static MoveAndSlide2DResult MoveAndSlide2D(Scene& scene, entt::entity entity, const glm::vec2& velocity, float dt);
	};
}
