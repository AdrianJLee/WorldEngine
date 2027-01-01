#include "World/Renderer/RuleTile.h"
#include "World/Renderer/TilemapGridUtils.h"
#pragma once

#include "WUI/Common/EditorPanel.h"
#include <array>
#include "WUI/Panels/AssetBindingHistory.h"
#include "World/Renderer/Tilemap.h"
#include "World/Renderer/TextureAtlas.h"
#include "World/RHI/Rhi.h"
#include <string>
#include <vector>
#include <memory>
#include <filesystem>
#include <algorithm>

namespace World
{
	enum class TilePaintTool : uint8_t
	{
		Brush = 0,
		Eraser = 1,
		FloodFill = 2,
		RectFill = 3,
		CollisionToggle = 4
	};

	class TilemapEditorPanel final : public EditorPanel
	{
		friend class EditorDocumentSession;
		void BindDocumentView(class EditorViewState& view);

	public:
		explicit TilemapEditorPanel(std::string logicalPath);
		~TilemapEditorPanel() override = default;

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

		bool Reload(std::string* message = nullptr);
		void CollectDrafts(PanelHost& host, std::vector<EditorDraft>& out) override;
		bool RestoreDraft(PanelHost& host, const std::string& key, const std::string& bytes, std::string& error) override;
		bool Save(std::string* message = nullptr);

		void PaintCell(uint32_t x, uint32_t y, uint16_t tileId, bool setSolid = false);
		void FillRectCells(uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1, uint16_t tileId, bool setSolid = false);
		void FloodFillCells(uint32_t startX, uint32_t startY, uint16_t tileId, bool setSolid = false);
		void ClearAll();

		std::shared_ptr<Tilemap> GetTilemap() const noexcept { return m_Tilemap; }
		std::shared_ptr<TextureAtlas> GetAtlas() const noexcept { return m_Atlas; }

		int GetSelectedPaletteTile() const noexcept { return m_SelectedTileId; }
		void SetSelectedPaletteTile(int tileId) noexcept { m_SelectedTileId = tileId; }

		TilePaintTool GetActiveTool() const noexcept { return m_ActiveTool; }
		void SetActiveTool(TilePaintTool tool) noexcept { m_ActiveTool = tool; }

		float GetZoom() const noexcept { return m_Zoom; }
		void SetZoom(float zoom) noexcept { m_Zoom = std::clamp(zoom, 0.2f, 8.0f); }
		void ResetView() noexcept { m_Zoom = 1.0f; m_PanX = 0.0f; m_PanY = 0.0f; }

	private:
		std::filesystem::path ResolvePhysicalPath() const;
		void EnsureAtlasAndTextureLoaded(std::shared_ptr<TextureAtlas> validated = {});

		Editor::AssetBindingHistory m_AssetHistory;
		std::string m_LogicalPath;
		std::filesystem::path m_OriginalFile;
		std::string m_OriginalBytes;
		std::string m_PanelId;
		mutable std::string m_PanelTitle;
		mutable uint32_t m_TitleGeneration = 0;
		float m_BodyScroll = 0;

		std::shared_ptr<Tilemap> m_Tilemap;
		std::shared_ptr<TextureAtlas> m_Atlas;

		std::string m_EditName;
		std::string m_EditAtlasPath;
		int64_t m_EditGridW { 16 };
		int64_t m_EditGridH { 12 };
		float m_EditCellW { 1.0f };
		float m_EditCellH { 1.0f };

		int m_SelectedTileId { 1 }; // 1..N = SubTexture index + 1
		TilePaintTool m_ActiveTool { TilePaintTool::Brush };
		bool m_PaintSolid { false };
		bool m_ShowCollisionOverlay { true };
		bool m_AutoTileMode { false };
		std::shared_ptr<RuleTile> m_ActiveRuleTile { nullptr };
		std::array<uint16_t, 11> m_RuleSlotTiles { 2, 6, 3, 8, 1, 9, 4, 7, 5, 16, 10 };
		void RebuildRuleTileFromSlots();
		std::string m_ActiveRuleTilePath;
		void BindRuleTile(const std::string& path, std::shared_ptr<RuleTile> rule, bool apply);
		bool m_Dirty { false };
		uint64_t m_Revision = 0;
		void MarkEdited() { ++m_Revision; m_Dirty = true; }
		void ResetAfterLoad();
		bool m_ChooseVersion = false;
		std::string m_StatusFeedback;

		float m_Zoom { 1.0f };
		float m_PanX { 0.0f };
		float m_PanY { 0.0f };
		bool m_IsPanning { false };
		glm::vec2 m_PanStartMouse { 0.0f, 0.0f };
		float m_PanStartPanX { 0.0f };
		float m_PanStartPanY { 0.0f };

		bool m_HasRectStart { false };
		uint32_t m_RectStartX { 0 };
		uint32_t m_RectStartY { 0 };

		float m_PaletteScrollY { 0.0f };
		uint64_t m_UiTextureId { 0 };
		Rhi::Handle<Rhi::Texture> m_GpuTexture { nullptr };
		std::string m_LoadedAtlasPath;
	};
}