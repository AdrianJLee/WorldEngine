#pragma once

#include "WUI/Common/EditorPanel.h"
#include "World/Command/CommandHistory.h"
#include "World/Renderer/SceneRenderer.h"

#include <glm/glm.hpp>

#include <filesystem>
#include <string>
#include <vector>

namespace World
{
	class EditorDocument;
	class PrefabPanel final : public EditorPanel
	{
		friend class EditorDocumentSession;
		void BindDocumentView(class EditorViewState& view);

	public:
		explicit PrefabPanel(std::string logicalPath);
		~PrefabPanel() override;

		const char* Id() const override { return m_PanelId.c_str(); }
		const char* Title() const override;
		void OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host) override;

		const std::string& LogicalPath() const { return m_LogicalPath; }
		const std::string& StatusText() const { return m_Status; }
		bool HasDocument() const { return m_DocumentValid; }

		bool ReloadNow(Scene* activeScene, std::string* message = nullptr);

		bool HasUnsavedChanges() const;
		bool CanDocumentHistory(bool redo) const override;
		bool OnShortcut(uint32_t keyCode, bool ctrl, bool shift, bool alt) override;
		bool HandleDocumentHistory(bool redo) override;
		void CollectDrafts(PanelHost&, std::vector<EditorDraft>& out) override;
		bool RestoreDraft(PanelHost& host, const std::string& key,
			const std::string& bytes, std::string& error) override;
		void BeginFullEdit(EditorDocument& document, CommandHistory& activeHistory, Entity& selection);
		void EndFullEdit();
		bool AdoptDiskVersion(const EditorDocument& candidate);
		bool IsFullEdit() const { return m_FullDocument != nullptr; }
		void DiscardUnsavedChanges();
		bool SaveToDisk(std::string* message = nullptr);
		bool RevertFromDisk(Scene* activeScene, std::string* message = nullptr);
		bool SetEditableField(const std::string& component, const std::string& field,
			const std::string& value, const std::string& axis, std::string* message = nullptr);

	private:
		struct EntityRow
		{
			entt::entity Handle = entt::null;
			std::string Name;
			size_t ComponentCount = 0;
			int Depth = 0;
		};
		struct InstanceRow
		{
			entt::entity Handle = entt::null;
			std::string Name;
		};

		void RefreshFromDisk(Scene* activeScene, bool force);
		bool LoadStaging(Scene* activeScene);
		CommandHistory& History() { return m_FullHistory ? *m_FullHistory : m_History; }
		void SyncSelection();
		std::string Snapshot() const;
		void RebuildRows();
		std::vector<std::string> BuildComponentSummary(size_t rowIndex) const;
		std::vector<std::string> BuildReadOnlySummary(entt::entity handle) const;
		entt::entity StagingRoot() const;
		void RefreshStatusText();
		void MarkDirty();
		void RefreshAssetWarning();
		std::vector<std::string> CollectReferencedAssets() const;
		void RefreshInstances(Scene* scene);
		void SelectInstance(PanelHost& host, Scene* scene, entt::entity root);

		void EnsurePreviewResources();
		void ReleasePreviewResources();
		void UpdatePreviewTargetSize(const Wui::WuiRect& view);
		uint64_t RenderPreview();
		void FramePreview();
		void PreviewFocusBounds(glm::vec3* center, float* radius) const;
		void DrawPreview(Wui::WuiContext& ctx, const Wui::WuiRect& rect, const Wui::WuiTheme& theme);
		std::string PreviewUnavailableReason() const;

		void DrawEditableComponents(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host);
		float DrawVec3Row(Wui::WuiContext& ctx, float x, float y, float width, const char* idPrefix,
			const std::string& label, const std::string& tooltip, glm::vec3& value, float speed,
			const Wui::WuiTheme& theme, bool& changed);
		float DrawScalarRow(Wui::WuiContext& ctx, float x, float y, float width, const char* idText,
			const std::string& label, const std::string& tooltip, float& value, float speed,
			float min, float max, const Wui::WuiTheme& theme, bool& changed);
		float DrawColorRow(Wui::WuiContext& ctx, float x, float y, float width, const char* idText,
			const std::string& label, const std::string& tooltip, glm::vec4& value,
			const Wui::WuiTheme& theme, bool& changed);
		float DrawAssetRow(Wui::WuiContext& ctx, float x, float y, float width, const char* idText,
			const std::string& label, const std::string& tooltip, const std::string& assetType,
			AssetRef& value, PanelHost& host, bool& changed);
		float EstimateEditorHeight() const;

		void DrawEntityTree(Wui::WuiContext& ctx, const Wui::WuiRect& rect, const Wui::WuiTheme& theme);
		void DrawAssets(Wui::WuiContext& ctx, const Wui::WuiRect& rect, const Wui::WuiTheme& theme);
		void DrawInstances(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host, Scene* scene,
			const Wui::WuiTheme& theme);

		std::string m_PanelId = "prefab:";
		mutable std::string m_PanelTitle;
		mutable uint32_t m_TitleGeneration = 0;
		std::string m_LogicalPath;
		std::string m_Status;
		bool m_StatusIsError = false;
		bool m_DocumentValid = false;

		Ref<Scene> m_Staging;
		std::vector<EntityRow> m_Rows;
		std::vector<std::string> m_Assets;
		std::vector<InstanceRow> m_Instances;
		int m_SelectedRow = 0;
		int m_SelectedAsset = -1;
		entt::entity m_SelectedInstance = entt::null;

		float m_TreeScroll = 0.0f;
		float m_AssetsScroll = 0.0f;
		float m_InstancesScroll = 0.0f;
		float m_DetailsScroll = 0.0f;
		double m_NextDiskScan = 0.0;

		Ref<SceneRenderer> m_PreviewRenderer;
		void* m_PreviewGpuDevice = nullptr;
		uint64_t m_PreviewTextureId = 0;
		const void* m_PreviewTextureHandle = nullptr;
		uint32_t m_UiTextureGeneration = 0;
		uint32_t m_PreviewTargetW = 320;
		uint32_t m_PreviewTargetH = 320;
		uint32_t m_PreviewRequestedW = 320;
		uint32_t m_PreviewRequestedH = 320;
		float m_PreviewUiScale = 1.0f;
		float m_PreviewRenderScale = 1.0f;
		bool m_PreviewSizeDirty = true;
		bool m_PreviewFramed = false;
		bool m_Orbiting = false;
		float m_OrbitYaw = 0.6f;
		float m_OrbitPitch = 0.25f;
		float m_CameraDistance = 4.0f;
		float m_MinDistance = 0.5f;
		float m_MaxDistance = 200.0f;
		glm::vec3 m_Focus { 0.0f };
		glm::vec2 m_LastMouse { 0.0f };

		bool m_Dirty = false;
		bool m_ReadOnly = false;
		uint64_t m_Revision = 0;
		std::string m_Baseline;
		CommandHistory m_History;
		EditorDocument* m_FullDocument = nullptr;
		CommandHistory* m_FullHistory = nullptr;
		Entity* m_FullSelection = nullptr;
		uint64_t m_LastFullRevision = 0;
		std::function<void()> m_ContinueDrag;
		entt::entity m_DragEntity = entt::null;
		std::string m_LastSavedText;
		std::string m_AssetWarning;
	};
}
