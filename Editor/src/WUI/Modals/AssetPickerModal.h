#pragma once

#include "WUI/Common/AssetSearchIndex.h"
#include "World/WUI/WuiContext.h"

#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace World
{
	class PanelHost;
	namespace Wui { struct WuiTheme; }
	namespace Editor { class AssetInspection; class AssetFavoritesService; }

	class AssetPickerModal
	{
	public:
		using Selection = std::function<void(const std::string&)>;
		// Legacy single-type requests are translated once, never inferred from
		// the window title, thumbnail renderer or current position in a tab bar.
		void Open(std::string_view title, AssetCategory filterCat, Selection onSelect);
		void Open(std::string_view title, EditorAssetKind requiredKind, Selection onSelect);
		void Close();
		bool IsOpen() const { return m_IsOpen; }

		void OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host);

		const std::string& GetSelectedItem() const { return m_SelectedItem; }
		size_t AssetCount() const { return m_AssetCount; }

	private:
		struct Result
		{
			const Editor::AssetSearch::SearchRow* Row = nullptr;
			std::string Folder; // Favorite folders are navigation targets only.
			std::string Key() const { return Row ? Row->Item.Key() : Folder; }
		};

		void ResetFilter();
		void Select(int index);
		void Refresh(const Editor::AssetSearch::View& index, const Editor::AssetFavoritesService& favorites);
		const Result* Selected() const;
		bool CheckTarget(const Result& target, bool togglingFavorite = false);
		void DrawThumbnail(Wui::WuiContext& ctx, const Wui::WuiRect& box,
			const Result& result, const Wui::WuiTheme& theme) const;

		bool m_IsOpen = false, m_WantFocus = false, m_Grid = true, m_Dirty = true;
		bool m_Favorites = false, m_AllGroups = true;
		std::string m_Title, m_SearchQuery, m_SelectedItem, m_Group, m_Folder, m_Error;
		EditorAssetKind m_Required = EditorAssetKind::Unknown, m_Type = EditorAssetKind::Unknown;
		BrowserAssetFilterBit m_Family = BrowserAssetFilterBit::None;
		Selection m_OnSelect;
		uint64_t m_IndexGeneration = 0, m_FavoriteRevision = 0;
		size_t m_AssetCount = 0;
		int m_Cursor = -1;
		float m_ScrollOffset = 0.0f;
		glm::vec2 m_MenuPosition {};
		std::string m_MenuKey;
		bool m_MenuFavorite = false;
		std::shared_ptr<Editor::AssetInspection> m_Preview;
		// Results retain pointers into this immutable snapshot only.
		std::shared_ptr<const Editor::AssetSearch::Snapshot> m_Source;
		std::vector<Result> m_Results;
	};
}
