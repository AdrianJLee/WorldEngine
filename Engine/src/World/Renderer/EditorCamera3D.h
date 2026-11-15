#pragma once

#include "World/Core/Export.h"

#include <glm/glm.hpp>

namespace World
{
	enum class ViewportProjection
	{
		Perspective = 0,
		Orthographic = 1,
	};

	enum class ViewportViewpoint
	{
		Free = 0,
		Top = 1,
		Bottom = 2,
		Front = 3,
		Back = 4,
		Right = 5,
		Left = 6,
	};

	//
	class WLD_API EditorCamera3D
	{
	public:
		EditorCamera3D() = default;
		EditorCamera3D(float fovDegrees, float aspectRatio, float nearClip, float farClip, float distance);

		void Orbit(float deltaYawDegrees, float deltaPitchDegrees);
		void RotateInPlace(float deltaYawDegrees, float deltaPitchDegrees);
		void Pan(float deltaRight, float deltaUp);
		void Dolly(float deltaDistance);
		void FocusOn(const glm::vec3& point, float distance);
		void Fly(float forward, float right, float up);

		void SetViewportSize(uint32_t width, uint32_t height);
		void SetTarget(const glm::vec3& target) { m_Target = target; }
		void SetDistance(float distance);
		void SetFOV(float fovDegrees) { m_FOV = fovDegrees; }
		void SetClipPlanes(float nearClip, float farClip);
		void SetYawPitch(float yawDegrees, float pitchDegrees);

		void SetProjection(ViewportProjection proj);
		ViewportProjection GetProjection() const { return m_Projection; }
		bool IsOrthographic() const { return m_Projection == ViewportProjection::Orthographic; }

		void SetViewpoint(ViewportViewpoint vp);
		ViewportViewpoint GetViewpoint() const { return m_Viewpoint; }

		void SetOrthographicSize(float size);
		float GetOrthographicSize() const { return m_OrthographicSize; }

		void Set2DMode(bool enabled);
		bool Is2DMode() const { return m_Is2DMode; }

		const glm::vec3& GetTarget() const { return m_Target; }
		float GetDistance() const { return m_Distance; }
		float GetYaw() const { return m_YawDegrees; }
		float GetPitch() const { return m_PitchDegrees; }
		float GetFOV() const { return m_FOV; }
		float GetAspectRatio() const { return m_Aspect; }
		float GetNearClip() const { return m_Near; }
		float GetFarClip() const { return m_Far; }

		glm::vec3 GetPosition() const;
		glm::vec3 GetForward() const;
		glm::vec3 GetRight() const;
		glm::vec3 GetUp() const;

		glm::mat4 GetViewMatrix() const;
		glm::mat4 GetProjectionMatrix(bool vulkan = false) const;
		glm::mat4 GetViewProjectionMatrix(bool vulkan = false) const;

		glm::mat4 GetInverseViewProjectionMatrix(bool vulkan = false) const;

	private:
		void ClampPitch();

		float m_FOV = 60.0f;
		float m_Aspect = 16.0f / 9.0f;
		float m_Near = 0.1f;
		float m_Far = 1000.0f;
		glm::vec3 m_Target { 0.0f, 0.0f, 0.0f };
		float m_Distance = 10.0f;
		float m_YawDegrees = 0.0f;
		float m_PitchDegrees = 0.0f;
		ViewportProjection m_Projection = ViewportProjection::Perspective;
		ViewportViewpoint m_Viewpoint = ViewportViewpoint::Free;
		float m_OrthographicSize = 10.0f;
		bool m_Is2DMode = false;
	};
}
