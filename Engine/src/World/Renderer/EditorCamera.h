#pragma once

#include "World/Core/Export.h"
#include "World/Renderer/Camera.h"
#include "World/Events/MouseEvent.h"
#include "World/Core/Timestep.h"

#include <glm/glm.hpp>

namespace World
{
	enum class OrthographicAxis
	{
		Top = 0,
		Bottom = 1,
		Front = 2,
		Back = 3,
		Right = 4,
		Left = 5,
	};

	class WLD_API EditorCamera : public Camera
	{
	public:
		EditorCamera() = default;
		EditorCamera(float fov, float aspectRatio, float nearClip, float farClip);

		void OnUpdate(Timestep ts);
		void OnEvent(Event& e);

		inline float GetDistance() const { return m_Distance; }
		inline void SetDistance(float distance) { m_Distance = distance; }

		inline void SetViewportSize(float width, float height) { m_ViewportWidth = width; m_ViewportHeight = height; UpdateProjection(); }

		const glm::mat4& GetViewMatrix() const { return m_ViewMatrix; }
		glm::mat4 GetViewProjection() const { return m_ProjectionMatrix * m_ViewMatrix; }
		glm::mat4 GetTransform() const { return m_Transform; }

		glm::vec3 GetUpDirection() const;
		glm::vec3 GetRightDirection() const;
		glm::vec3 GetForwardDirection() const;
		const glm::vec3& GetPosition() const { return m_Position; }
		glm::quat GetOrientation() const;

		float GetPitch() const { return m_Pitch; }
		float GetYaw() const { return m_Yaw; }
		float GetFov() const { return m_Fov; }

		void SetOrthographic(bool orthographic);
		bool IsOrthographic() const { return m_IsOrthographic; }
		void SetOrthographicSize(float size);
		float GetOrthographicSize() const { return m_OrthographicSize; }
		const glm::vec3& GetFocalPoint() const { return m_FocalPoint; }
		void SetFocalPoint(const glm::vec3& focalPoint);
		void SetOrthographicAxis(OrthographicAxis axis);
		OrthographicAxis GetOrthographicAxis() const { return m_OrthoAxis; }
	private:

		void UpdateProjection();
		void UpdateView();

		bool OnMouseScroll(MouseScrolledEvent& e);
		void MousePan(const glm::vec2& delta);
		void MousePan(const glm::vec3& delta);
		void MouseRotate(const glm::vec2& delta);
		void MouseZoom(float delta);

		glm::vec3 CalculatePosition() const;

		std::pair<float, float> PanSpeed() const;
		glm::vec3 PanSeed() const;
		float RotationSpeed() const;
		float ZoomSpeed() const;
	private:

		float m_Fov = 45.0f, m_AspectRatio = 16.0f / 9.0f, m_NearClip = 0.1f, m_FarClip = 1000.0f;
		bool m_IsOrthographic = false;
		float m_OrthographicSize = 10.0f;
		OrthographicAxis m_OrthoAxis = OrthographicAxis::Front;
		glm::mat4 m_Transform { 1.0f };
		glm::mat4 m_ViewMatrix { 1.0f };
		glm::vec3 m_Position { 0.0f, 0.0f, 0.0f };

		glm::vec3 m_FocalPoint { 0.0f, 0.0f, 0.0f };
		glm::vec2 m_InitialMousePosition { 0.0f, 0.0f };
		float m_Distance = 10.0f;
		float m_Pitch = 0.0f, m_Yaw = 0.0f;

		float m_ViewportWidth = 1280.0f, m_ViewportHeight = 720.0f;
	};

}
