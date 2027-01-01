#pragma once

#include "WUI/Common/EditorPanel.h"

#include "World/Renderer/EditorCamera.h"
#include "World/Renderer/SceneRenderer.h"
#include "World/RHI/Rhi.h"
#include "World/Renderer/Texture/TextureLibrary.h"
#include "World/Level/Authoring/LevelPackage.h"
#include "World/WUI/WuiGizmo.h"

namespace World
{
	class ViewportHost : public PanelHost
	{
	public:
		// Filled immediately before OnRender and consumed before binding another panel.
		struct ViewportControls
		{
			std::string Id = "view";
			bool SelectionLinked = true;
			bool GameView = false;
			bool InputTarget = false;
			bool InputEnabled = false;
			bool ToggleLink = false;
			bool ToggleInput = false;
			bool Activate = false;
			Wui::WuiRect Toolbar {}, InputButton {};
		};
		ViewportControls& WorkspaceViewportControls() { return m_ViewportControls; }

		virtual bool HasRenderedScene() const = 0;
		virtual Ref<SceneRenderer>& GetSceneRenderer() = 0;
		virtual void SetViewportState(bool focused, bool hovered, glm::vec2 size, glm::vec2 bounds[2]) = 0;
		virtual void SetViewportRect(const Wui::WuiRect& rect) = 0;
		virtual bool IsPlaying() const = 0;
		virtual bool IsSimulating() const = 0;
		virtual bool IsPaused() const = 0;
		virtual void TogglePlay() = 0;
		virtual void ToggleSimulate() = 0;
		virtual void TogglePause() = 0;
		virtual uint64_t GetIconId(int index) const = 0;
		virtual uint64_t GetSceneTextureId() const = 0;
		virtual uint64_t GetCameraPreviewTextureId() const = 0;
		virtual bool IsCameraPreviewEnabled() const = 0;
		virtual void ToggleCameraPreview() = 0;
		virtual std::string CameraPreviewLabel() const = 0;
		virtual Entity PickEntityAt(glm::vec2 viewportLocal) = 0;
		virtual EditorCamera& GetEditorCamera() = 0;
		virtual Wui::GizmoOperation GetGizmoOperation() const = 0;
		virtual void SetGizmoOperation(Wui::GizmoOperation op) = 0;
		virtual bool Is2DMode() const = 0;
		virtual void Set2DMode(bool enabled) = 0;
		virtual bool IsPixelSnapEnabled() const = 0;
		virtual void SetPixelSnapEnabled(bool enabled) = 0;
		virtual float GetPixelSnapPpu() const = 0;
		virtual void SetPixelSnapPpu(float ppu) = 0;

		virtual const std::vector<Level::DataLayerDefinition>& GetLevelDataLayers() const = 0;
		virtual uint32_t GetActiveDataLayers() const = 0;
		virtual void SetActiveDataLayers(uint32_t mask) = 0;

		virtual Level::LevelPartitionSettings GetLevelPartitionSettings() const = 0;
		virtual void SetLevelPartitionSettings(const Level::LevelPartitionSettings& settings) = 0;

		virtual float GetFlySpeedScale() const = 0;
		virtual float GetFlySpeedTimer() const = 0;
		virtual bool IsFlyNavigating() const = 0;
	private:
		ViewportControls m_ViewportControls;
	};
}
