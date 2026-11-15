#pragma once

#include "World/WUI/WuiContext.h"
#include "World/Renderer/EditorCamera.h"
#include "World/Scene/Components.h"

namespace World::Wui
{
	enum class GizmoOperation
	{
		None = -1,
		Translate,
		Rotate,
		Scale,
		Rect,
	};

	struct GizmoCamera
	{
		glm::mat4 ViewProjection { 1.0f };
		glm::vec3 Right { 1.0f, 0.0f, 0.0f };
		glm::vec3 Up { 0.0f, 1.0f, 0.0f };
		glm::vec3 Forward { 0.0f, 0.0f, 1.0f };
		glm::vec3 Position { 0.0f, 0.0f, 0.0f };
		float Distance = 10.0f;
		float FovDegrees = 45.0f;
		bool IsOrthographic = false;
		float OrthographicSize = 10.0f;
	};

	WLD_API bool ManipulateGizmo(const GizmoCamera& camera, GizmoOperation operation,
		TransformComponent& transform, const WuiRect& viewport, WuiContext& ctx,
		bool allowManipulation = true);

	WLD_API bool ManipulateRect2D(const GizmoCamera& camera,
		TransformComponent& transform, glm::vec2& pivot, glm::vec2 size,
		const WuiRect& viewport, WuiContext& ctx, bool allowManipulation = true);

	WLD_API bool ManipulateBoxCollider2D(const GizmoCamera& camera,
		const TransformComponent& transform, glm::vec2& offset, glm::vec2& size,
		const WuiRect& viewport, WuiContext& ctx, bool allowManipulation = true);

	WLD_API bool ManipulateAudioSource3D(const GizmoCamera& camera,
		const TransformComponent& transform, float& minDistance, float& maxDistance,
		const WuiRect& viewport, WuiContext& ctx, bool allowManipulation = true);

	WLD_API bool ManipulateCircleCollider2D(const GizmoCamera& camera,
		const TransformComponent& transform, glm::vec2& offset, float& radius,
		const WuiRect& viewport, WuiContext& ctx, bool allowManipulation = true);

	WLD_API bool ManipulateCapsuleCollider2D(const GizmoCamera& camera,
		const TransformComponent& transform, glm::vec2& offset, float& radius, float& length, int direction,
		const WuiRect& viewport, WuiContext& ctx, bool allowManipulation = true);
}
