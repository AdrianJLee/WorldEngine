#pragma once

#include "WUI/Common/EditorPanel.h"
#include "WUI/Panels/AssetBindingHistory.h"
#include "World/Renderer/TextureAtlas.h"
#include "World/RHI/Rhi.h"
#include <functional>
#include <string>
#include <vector>
#include <memory>

namespace World
{
	class SpriteAtlasEditorPanel final : public EditorPanel
	{
		friend class EditorDocumentSession;
		void BindDocumentView(class EditorViewState& view);

	public:
		explicit SpriteAtlasEditorPanel(std::string logicalPath);
		~SpriteAtlasEditorPanel() override = default;

		const char* Id() const override { return m_PanelId.c_str(); }
		const char* Title() const override;

		void OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host) override;
		bool CanDocumentHistory(bool redo) const override { return m_AssetHistory.Can(redo); }
		bool HandleDocumentHistory(bool redo) override { return m_AssetHistory.Replay(redo); }
		bool OnShortcut(uint32_t keyCode, bool ctrl, bool shift, bool alt) override
		{
			return m_AssetHistory.OnShortcut(keyCode, ctrl, shift, alt);
		}

		const std::string& LogicalPath() const noexcept { return m_LogicalPath; }
		bool HasUnsavedChanges() const noexcept { return m_Dirty; }
		bool ReadOnly() const;

		bool Reload(std::string* message = nullptr);
		void CollectDrafts(PanelHost& host, std::vector<EditorDraft>& out) override;
		bool RestoreDraft(PanelHost& host, const std::string& key, const std::string& bytes, std::string& error) override;
		bool SelectSprite(const std::string& name);
		bool Save(std::string* message = nullptr);

		void AddSprite(const std::string& name, const glm::vec4& pixelRect,
			const glm::vec2& pivot = { 0.5f, 0.5f }, const glm::vec4& border = { 0.0f, 0.0f, 0.0f, 0.0f });
		bool DeleteSprite(size_t index);
		void AutoGridSlice(float cellW, float cellH);
		void AutoAlphaSlice(float alphaThreshold = 0.05f);

		std::shared_ptr<TextureAtlas> GetAtlas() const noexcept { return m_Atlas; }

	private:
		void SyncFromSelected();
		void CommitToSelected();
		std::filesystem::path ResolvePhysicalPath() const;
		void EnsureTextureLoaded();

		Editor::AssetBindingHistory m_AssetHistory;
		std::string m_LogicalPath;
		std::string m_PanelId;
		mutable std::string m_PanelTitle;
		mutable uint32_t m_TitleGeneration = 0;
		std::filesystem::path m_OriginalFile;
		std::filesystem::file_time_type m_OriginalWriteTime {};
		std::string m_OriginalBytes;
		bool m_OriginallyProtected = false;

		std::shared_ptr<TextureAtlas> m_Atlas;
		int m_SelectedIndex { -1 };
		bool m_Dirty { false };
		uint64_t m_Revision = 0;
		uint64_t m_ViewRevision = 0;
		void MarkEdited() { ++m_Revision; m_Dirty = true; }
		void ResetAfterLoad();
		enum class PendingUse { None, Place, Animation };
		PendingUse m_PendingUse = PendingUse::None;
		// Keep the event's original arguments while the UI language changes.
		std::function<std::string()> m_StatusFeedback;

		std::string m_EditTexturePath;
		int64_t m_EditAtlasW { 256 };
		int64_t m_EditAtlasH { 256 };
		float m_GridCellW { 64.0f };
		float m_GridCellH { 64.0f };
		float m_AlphaThreshold { 0.05f };

		std::string m_EditName;
		float m_EditRectX { 0.0f };
		float m_EditRectY { 0.0f };
		float m_EditRectW { 32.0f };
		float m_EditRectH { 32.0f };
		float m_EditPivotX { 0.5f };
		float m_EditPivotY { 0.5f };
		float m_EditBorderL { 0.0f };
		float m_EditBorderR { 0.0f };
		float m_EditBorderT { 0.0f };
		float m_EditBorderB { 0.0f };

		float m_ListScrollY { 0.0f };
		float m_PageScrollY { 0.0f };
		uint64_t m_UiTextureId { 0 };
		Rhi::Handle<Rhi::Texture> m_GpuTexture { nullptr };
		std::string m_LoadedTexturePath;
	};
}
