#pragma once

#include "WUI/Common/EditorPanel.h"
#include "WUI/Panels/AssetBindingHistory.h"
#include "World/Renderer/RuleTile.h"
#include "World/Renderer/TextureAtlas.h"
#include "World/Renderer/Tilemap.h"
#include <string>
#include <memory>
#include <vector>

namespace World
{
	class RuleTileEditorPanel final : public EditorPanel
	{
		friend class EditorDocumentSession;
		void BindDocumentView(class EditorViewState& view);

	public:
		explicit RuleTileEditorPanel(std::string logicalPath);
		~RuleTileEditorPanel() override = default;

		const char* Id() const override { return m_PanelId.c_str(); }
		const char* Title() const override;

		void OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host) override;
		bool CanDocumentHistory(bool redo) const override { return m_AssetHistory.Can(redo); }
		bool HandleDocumentHistory(bool redo) override { return m_AssetHistory.Replay(redo); }
		bool OnShortcut(uint32_t keyCode, bool ctrl, bool shift, bool alt) override
		{
			return m_AssetHistory.OnShortcut(keyCode, ctrl, shift, alt);
		}
		bool HasUnsavedChanges() const noexcept { return m_Dirty; }
		const std::string& LogicalPath() const noexcept { return m_LogicalPath; }
		bool Save(std::string* message = nullptr);
		bool Reload(std::string* message = nullptr);
		void CollectDrafts(PanelHost& host, std::vector<EditorDraft>& out) override;
		bool RestoreDraft(PanelHost& host, const std::string& key, const std::string& bytes, std::string& error) override;

	private:
		std::filesystem::path ResolvePhysicalPath() const;
		void EnsureAtlasLoaded(std::shared_ptr<TextureAtlas> validated = {});

		Editor::AssetBindingHistory m_AssetHistory;
		std::string m_LogicalPath;
		std::filesystem::path m_OriginalFile;
		std::string m_OriginalBytes;
		std::string m_PanelId;
		mutable std::string m_PanelTitle;
		mutable uint32_t m_TitleGeneration = 0;
		float m_BodyScroll = 0;

		std::shared_ptr<RuleTile> m_RuleTile;
		std::shared_ptr<TextureAtlas> m_Atlas;
		uint64_t m_AtlasTextureId { 0 };
		std::string m_LoadedAtlasPath;

		int m_SelectedTileId { 1 };
		int m_SelectedRuleIndex { 0 };
		float m_RulesScroll { 0.0f };
		float m_PaletteScroll { 0.0f };
		bool m_Dirty { false };
		uint64_t m_Revision = 0;
		void MarkEdited() { ++m_Revision; m_Dirty = true; }
		void ResetAfterLoad();
		std::string m_StatusFeedback;

		uint8_t m_Sandbox[8 * 8] { 0 };
		void InitSandbox();
	};
}
