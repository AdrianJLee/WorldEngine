#pragma once
#include "World/Schema/Schema.h"

namespace World
{
	//
	//
	struct CameraSettings
	{
		enum class ProjectionType :int
		{
			Perspective = 0,
			Orthographic = 1
		};
		WE_ENUM_SCHEMA(World, ProjectionType, Int32)
			WE_ENUM_VALUE(Perspective);
			WE_ENUM_VALUE(Orthographic);
		WE_ENUM_END

		// Common
		ProjectionType m_ProjectionType = ProjectionType::Orthographic;
		float m_AspectRatio = 1.0f;

		// Orthographic
		float m_OrthographicZoom = 1.0f;
		float m_OrthographicNearClip = -1.0f;
		float m_OrthographicFarClip = 1.0f;

		// Perspective
		float m_PerspectiveFOV = 45.0f;
		float m_PerspectiveNearClip = 0.1f;
		float m_PerspectiveFarClip = 100.0f;

		WE_SCHEMA_BODY(World, CameraSettings, Struct)
			WE_FIELD(m_ProjectionType, Enum, Of(ProjectionType), Group("Projection"));
			WE_FIELD(m_AspectRatio, Float, Transient);
			WE_FIELD(m_OrthographicZoom, Float, Group("Orthographic"));
			WE_FIELD(m_OrthographicNearClip, Float, Group("Orthographic"));
			WE_FIELD(m_OrthographicFarClip, Float, Group("Orthographic"));
			WE_FIELD(m_PerspectiveFOV, Float, Group("Perspective"));
			WE_FIELD(m_PerspectiveNearClip, Float, Group("Perspective"));
			WE_FIELD(m_PerspectiveFarClip, Float, Group("Perspective"));
		WE_SCHEMA_END
	};

	static_assert(sizeof(CameraSettings) == 32, "CameraSettings must be exactly 32 bytes (enum int + 7 floats)");
}
