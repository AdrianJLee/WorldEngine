#pragma once

#include "World/Renderer/EditorCamera3D.h"
#include "World/Renderer/SceneRenderer.h"
#include "World/Scene/Entity.h"
#include "World/Scene/SelectionFilter.h"
#include "World/WUI/WuiGizmo.h"

#include <string>

namespace World
{
	// Owned by the view ID. Moving a tab changes the window key, never the camera,
	// attachment set, resize debounce, selection or temporal history.
	struct EditorViewportState
	{
		std::string m_ViewportWindow = "main";
		float m_ViewportScale = 1.0f;
		bool m_ViewportVisible = false;
		bool m_SelectionLinked = true;
		bool m_ViewportTextActive = false;
		bool m_ViewportPopupOpen = false;
		Wui::WuiRect m_ViewportToolbar {}, m_ViewportInputButton {};
		uint32_t m_ViewportTextureGeneration = 0;
		int m_NavigationButton = -1;
		Ref<SceneRenderer> m_SceneRenderer;
		Ref<SceneRenderer> m_PreviewRenderer;
		uint64_t m_PreviewTextureId = 0;
		bool m_CameraPreviewEnabled = true;
		EditorCamera m_EditorCamera;
		EditorCamera3D m_EditorCamera3D;
		Camera m_ViewportCamera3D;
		bool m_Viewport3D = false;
		enum class Viewport3DDrag { None, Orbit, Pan };
		Viewport3DDrag m_Viewport3DDragging = Viewport3DDrag::None;
		float m_FlySpeedScale = 1.0f;
		float m_FlySpeedFeedbackTimer = 0.0f;
		glm::vec2 m_Viewport3DLastMouse { 0.0f, 0.0f };
		glm::vec2 m_FlyAnchorMousePos { 0.0f, 0.0f };
		bool m_ShowReferenceGrid = true;

		SelectionFilter m_SelectionFilter;
		Wui::GizmoOperation m_CurrentGizmoOperation = Wui::GizmoOperation::None;
		bool m_PixelSnapEnabled = false;
		float m_PixelSnapPpu = 16.0f;
		bool m_IsEditingCollider = false;
		Entity m_SelectedEntity;

		glm::vec2 m_ViewportSize = { 0,0 };
		glm::vec2 m_ViewportBounds[2] = { {0,0}, {0,0} };

		bool m_ViewportFocused = false, m_ViewportHovered = false;
		bool m_HasRenderedScene = false;
		bool m_HasValidSceneImage = false;
		uint64_t m_SceneTextureId = 0;
		glm::vec2 m_PendingViewportSize { 0, 0 };
		float m_ViewportResizeDelay = 0.0f;
	};
}
