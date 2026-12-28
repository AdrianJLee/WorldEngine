#include "wldpch.h"
#include "WUI/Modals/AssetPickerModal.h"

#include "WUI/Common/AssetFavoritesService.h"
#include "WUI/Common/AssetInspection.h"
#include "WUI/Common/AssetThumbnailRenderer.h"
#include "WUI/Common/EditorPanel.h"
#include "World/Core/KeyCodes.h"
#include "World/WUI/Widgets/WuiChrome.h"
#include "World/WUI/WuiAccessibility.h"
#include "World/WUI/WuiLocalization.h"
#include "World/WUI/WuiWidgets.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#endif

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <sstream>
#include <unordered_set>

namespace World
{
	namespace
	{
		using Kind = EditorAssetKind;
		using Family = BrowserAssetFilterBit;
		namespace Search = Editor::AssetSearch;

		Kind RequiredKind(AssetCategory legacy)
		{
			switch (legacy)
			{
			case AssetCategory::Texture: return Kind::TextureAsset;
			case AssetCategory::Material: return Kind::Material;
			case AssetCategory::Mesh: return Kind::Model;
			case AssetCategory::Prefab: return Kind::Prefab;
			case AssetCategory::Script: return Kind::Script;
			case AssetCategory::Audio: return Kind::Audio;
			case AssetCategory::Level: return Kind::Scene;
			case AssetCategory::Curve: return Kind::Curve;
			case AssetCategory::Shader: return Kind::Shader;
			case AssetCategory::UI: return Kind::UiDocument;
			case AssetCategory::VFX: return Kind::VFX;
			case AssetCategory::Sequence: return Kind::Sequence;
			case AssetCategory::MotionMatching: return Kind::MotionMatching;
			case AssetCategory::Cloth: return Kind::Cloth;
			default: return Kind::Unknown;
			}
		}

		struct Filter
		{
			std::string Label;
			Family Group = Family::None;
			Kind Type = Kind::Unknown;
		};

		std::vector<Filter> QuickFilters()
		{
			return {
				{ Wui::Tr("modal.asset_picker.cat.all", "All") },
				{ Wui::Tr("modal.asset_picker.cat.texture", "Texture"), Family::Texture },
				{ Wui::Tr("modal.asset_picker.cat.material", "Material"), Family::Material },
				{ Wui::Tr("modal.asset_picker.cat.mesh", "Model"), Family::Model },
				{ Wui::Tr("modal.asset_picker.cat.prefab", "Prefab"), Family::Prefab },
				{ Wui::Tr("modal.asset_picker.cat.script", "Script"), Family::Script },
				{ Wui::Tr("modal.asset_picker.cat.audio", "Audio"), Family::Audio },
				{ Wui::Tr("modal.asset_picker.cat.level", "Level"), Family::Level },
				{ Wui::Tr("modal.asset_picker.cat.curve", "Curve"), Family::None, Kind::Curve },
				{ Wui::Tr("modal.asset_picker.cat.shader", "Shader"), Family::Shader },
				{ Wui::Tr("modal.asset_picker.cat.ui", "UI"), Family::UI },
				{ Wui::Tr("modal.asset_picker.cat.vfx", "VFX"), Family::VFX },
				{ Wui::Tr("modal.asset_picker.cat.sequence", "Sequence"), Family::None, Kind::Sequence },
				{ Wui::Tr("modal.asset_picker.cat.motion_matching", "Motion"), Family::None, Kind::MotionMatching },
				{ Wui::Tr("asset.file.cloth", "Cloth"), Family::None, Kind::Cloth },
				{ Wui::Tr("panel.content_browser.filter.type.sprite2d", "2D Asset"), Family::Sprite2D },
				{ Wui::Tr("panel.content_browser.filter.type.animation", "Animation"), Family::Animation },
				{ Wui::Tr("panel.content_browser.filter.type.ai_pcg", "AI & PCG"), Family::AIAndPCG },
			};
		}

		std::string TypeLabel(const EditorAssetDefinition& definition)
		{
			return Wui::Tr(definition.Type.LocalizationKey, definition.Type.Name);
		}

		std::string StarLabel(bool favorite)
		{
			return favorite ? Wui::Tr("asset.field.unstar", "Remove from favorites")
				: Wui::Tr("asset.field.star", "Add to favorites");
		}

		Wui::WuiId ResultId(const std::string& key)
		{
			return Wui::HashId("modal.asset_picker.item") ^ Wui::HashId(key.c_str());
		}

		void RegisterOption(Wui::WuiContext& ctx, Wui::WuiId id, const Wui::WuiRect& rect, const char* kind,
			const std::string& label, const std::string& value, bool selected, bool enabled)
		{
			auto& tree = Wui::WuiAccessibility::Get();
			if (!tree.Enabled()) return;
			Wui::WuiAccessNode node;
			node.Id = id;
			node.Window = ctx.WindowKey();
			node.Panel = ctx.PanelId();
			node.Kind = kind;
			node.Label = label;
			node.Value = value;
			node.Localized = true; // Asset names and logical paths must be read verbatim.
			node.Tooltip = label;
			node.Rect = ctx.ClippedRect(rect);
			node.Enabled = node.Interactive = enabled;
			node.Visible = ctx.ClipAllows(rect);
			node.Focused = ctx.Focus() == id;
			node.States = selected ? "selected" : "";
			tree.Register(node);
		}

		// Sort by the name first. A match in the source folder must not bury
		// an exact filename or sprite name when the query has several words.
		int SearchRank(const std::vector<std::string>& terms, const std::string& name, const std::string& path)
		{
			if (terms.empty()) return 0;
			int rank = 0;
			for (const auto& term : terms)
			{
				const auto found = name.find(term);
				if (found == std::string::npos && path.find(term) == std::string::npos)
					return -1;
				rank = std::max(rank, name == term ? 0 : found == 0 ? 1 : found != std::string::npos ? 2 : 3);
			}
			return rank;
		}

		bool Reveal(PanelHost& host, const std::string& path)
		{
			if (host.RevealAssetInContentBrowser(path))
			{
				host.Notify(Wui::TrFormat("modal.asset_picker.notify.revealed_cb", "Revealed in Content Browser: {path}", { { "path", path } }));
				return true;
			}
#ifdef _WIN32
			std::error_code ec;
			const auto disk = std::filesystem::absolute(Search::DiskPath(path), ec);
			if (!ec && std::filesystem::exists(disk, ec))
			{
				const auto args = L"/select,\"" + disk.wstring() + L"\"";
				if (reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr, L"open", L"explorer.exe", args.c_str(), nullptr, SW_SHOWNORMAL)) > 32)
				{
					host.Notify(Wui::TrFormat("modal.asset_picker.notify.revealed_fs", "Revealed in File Explorer: {path}", { { "path", path } }));
					return true;
				}
			}
#endif
			return false;
		}
	}

	void AssetPickerModal::Open(std::string_view title, AssetCategory category, Selection onSelect)
	{
		Open(title, RequiredKind(category), std::move(onSelect));
	}

	void AssetPickerModal::Open(std::string_view title, EditorAssetKind required, Selection onSelect)
	{
		Close();
		m_IsOpen = m_WantFocus = true;
		m_Title = title.empty() ? Wui::Tr("modal.asset_picker.title", "Select Asset") : std::string(title);
		m_OnSelect = std::move(onSelect);
		m_Required = m_Type = required;
		m_Family = Family::None;
		m_AllGroups = true;
		m_Favorites = false;
		m_Group.clear();
		m_Folder.clear();
		m_SearchQuery.clear();
		ResetFilter();
		Refresh(Search::Current(), Editor::AssetFavoritesService::Get());
	}

	void AssetPickerModal::Close()
	{
		m_IsOpen = false;
		m_Preview.reset();
		m_OnSelect = {};
		m_MenuKey.clear();
		m_Results.clear();
		m_Source.reset();
		m_AssetCount = 0;
		Select(-1);
	}

	void AssetPickerModal::ResetFilter()
	{
		m_Dirty = true;
		m_ScrollOffset = 0;
		Select(-1);
	}

	void AssetPickerModal::Select(int index)
	{
		m_Cursor = index;
		const auto* selected = Selected();
		m_SelectedItem = selected ? selected->Key() : std::string();
		m_Error.clear();
	}

	const AssetPickerModal::Result* AssetPickerModal::Selected() const
	{
		return m_Cursor >= 0 && static_cast<size_t>(m_Cursor) < m_Results.size() ? &m_Results[m_Cursor] : nullptr;
	}

	void AssetPickerModal::Refresh(const Search::View& index, const Editor::AssetFavoritesService& favorites)
	{
		if (!m_Dirty && m_IndexGeneration == index.Generation && m_Source == index.Data
			&& m_FavoriteRevision == favorites.Revision()) return;

		// Preserve an unchanged logical selection over an early/final index
		// transition. Never let a different file inherit its old row number.
		const auto* previous = Selected();
		const auto oldSnapshot = m_Source;
		const auto* oldFile = previous && previous->Row ? &oldSnapshot->Files[previous->Row->FileIndex] : nullptr;
		m_Results.clear();
		m_Source = index.Data;
		m_IndexGeneration = index.Generation;
		m_FavoriteRevision = favorites.Revision();
		m_Dirty = false;

		std::istringstream input(Search::Lower(m_SearchQuery));
		std::vector<std::string> terms;
		for (std::string term; input >> term;) terms.push_back(term);
		std::array<std::vector<Result>, 4> buckets;
		std::unordered_set<std::string> favoriteKeys;
		if (m_Favorites && m_Folder.empty())
		{
			for (const auto& entry : favorites.Entries())
			{
				if ((!m_AllGroups && entry.Group != m_Group) || favorites.Missing(entry.Key)) continue;
				if (entry.Folder)
				{
					auto name = std::filesystem::u8path(entry.Key).filename().generic_u8string();
					const int rank = SearchRank(terms, Search::Lower(name), Search::Lower(entry.Key));
					if (rank >= 0) buckets[rank].push_back({ nullptr, entry.Key });
				}
				else
				{
					const auto fragment = Search::Lower(entry.Key).find(".watlas#");
					const auto split = fragment == std::string::npos ? entry.Key.size() : fragment + 7;
					favoriteKeys.insert(Search::Lower(entry.Key.substr(0, split)) + entry.Key.substr(split));
				}
			}
		}

		m_AssetCount = 0;
		const auto prefix = m_Folder.empty() ? std::string() : Search::Lower(m_Folder) + "/";
		if (m_Source)
		{
			for (const auto& row : m_Source->Rows)
			{
				const auto& file = m_Source->Files[row.FileIndex];
				if (file.Kind == Kind::Unknown || file.Kind == Kind::CppHeader || file.Kind == Kind::CppSource) continue;
				++m_AssetCount;
				if (m_Required != Kind::Unknown && (file.Kind != m_Required || !row.Item.Sprite.empty())) continue;
				if (m_Type != Kind::Unknown && file.Kind != m_Type) continue;
				if (!MatchesAssetTypeMask(file.Kind, static_cast<uint32_t>(m_Family))) continue;
				if (!prefix.empty() && file.Search.compare(0, prefix.size(), prefix) != 0) continue;
				if (m_Favorites && prefix.empty() && !favoriteKeys.count(row.Item.Sprite.empty()
					? file.Search : file.Search + "#" + row.Item.Sprite)) continue;
				const int rank = SearchRank(terms, row.FoldedName, file.Search);
				if (rank >= 0) buckets[rank].push_back({ &row, {} });
			}
		}
		for (auto& bucket : buckets)
			m_Results.insert(m_Results.end(), std::make_move_iterator(bucket.begin()), std::make_move_iterator(bucket.end()));

		m_Cursor = -1;
		if (m_SelectedItem.empty()) return;
		for (size_t i = 0; i < m_Results.size(); ++i)
		{
			const auto& result = m_Results[i];
			if (result.Key() != m_SelectedItem) continue;
			if (oldFile && result.Row)
			{
				const auto& file = m_Source->Files[result.Row->FileIndex];
				if (file.Stamp != oldFile->Stamp || file.Size != oldFile->Size) break;
			}
			m_Cursor = static_cast<int>(i);
			return;
		}
		Select(-1);
		m_Preview.reset();
		if (oldFile && oldSnapshot != m_Source)
			m_Error = Wui::Tr("asset.field.changed", "Asset changed. Choose it again after refresh.");
	}

	bool AssetPickerModal::CheckTarget(const Result& target, bool togglingFavorite)
	{
		const auto key = target.Key();
		auto& favorites = Editor::AssetFavoritesService::Get();
		const bool checkFavorite = (m_Favorites && m_Folder.empty()) || (togglingFavorite && favorites.Contains(key));
		const bool validFavorite = !checkFavorite || favorites.ValidateTarget(key, !target.Row);
		// Folder rows only come from favorite groups. They do not have a file
		// record, but may have disappeared or changed type since the last scan.
		if (!target.Row && validFavorite) return true;
		const auto live = Search::Current();
		if (target.Row && validFavorite && live.Data == m_Source && live.Generation == m_IndexGeneration)
		{
			const auto& file = m_Source->Files[target.Row->FileIndex];
			auto path = file.Path;
			if ((m_Required == Kind::Unknown || (file.Kind == m_Required && target.Row->Item.Sprite.empty()))
				&& Search::Normalize(path, true) && path == file.Path)
			{
				std::error_code ec;
				const auto disk = Search::DiskPath(path);
				const auto stamp = std::filesystem::last_write_time(disk, ec);
				if (!ec && stamp.time_since_epoch().count() == file.Stamp
					&& std::filesystem::file_size(disk, ec) == file.Size && !ec)
					return true;
			}
		}
		if (m_SelectedItem == key) Select(-1);
		m_Error = Wui::Tr("asset.field.changed", "Asset changed. Choose it again after refresh.");
		if (target.Row && live.Data == m_Source) Search::Invalidate();
		return false;
	}

	void AssetPickerModal::DrawThumbnail(Wui::WuiContext& ctx, const Wui::WuiRect& box,
		const Result& result, const Wui::WuiTheme& theme) const
	{
		if (box.W < 8 || box.H < 8) return;
		Wui::ClipScope clip(ctx, box);
		if (!result.Row)
		{
			Wui::PanelBackground(ctx, box, theme.PanelHeader, theme.Radius);
			Wui::LiteralLabel(ctx, box, Wui::Tr("asset.file.folder", "Folder"), theme.Warning, theme.FontSizeCaption);
			return;
		}
		const auto& row = *result.Row;
		const auto& file = m_Source->Files[row.FileIndex];
		if (row.SliceIndex < file.Slices.size() && file.Width > 0 && file.Height > 0)
		{
			const auto& slice = file.Slices[row.SliceIndex];
			const auto* sheet = m_Source->Find(file.Texture);
			const auto texture = sheet && (sheet->Kind == Kind::TextureSource || sheet->Kind == Kind::TextureAsset)
				? AssetThumbnailCache::Get().GetOrCreateTextureId(sheet->Path) : 0;
			if (texture)
			{
				const float scale = std::min(box.W / slice.W, box.H / slice.H);
				const float w = slice.W * scale, h = slice.H * scale;
				Wui::Image(ctx, { box.X + (box.W-w)/2, box.Y + (box.H-h)/2, w, h }, texture,
					{ slice.X/file.Width, slice.Y/file.Height, slice.W/file.Width, slice.H/file.Height }, theme);
				return;
			}
		}
		const auto category = AssetThumbnailCache::DetectCategory(file.Path);
		if (category == AssetCategory::Texture || category == AssetCategory::Mesh
			|| category == AssetCategory::Material || category == AssetCategory::Prefab)
			Editor::AssetThumbnailRenderer::DrawThumbnail(ctx, box, file.Path, category, theme);
		else
		{
			Wui::PanelBackground(ctx, box, theme.PanelHeader, theme.Radius);
			Wui::LiteralLabel(ctx, box, file.Extension.substr(1), theme.Accent, theme.FontSizeCaption);
		}
	}

	void AssetPickerModal::OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host)
	{
		if (!m_IsOpen) return;
		using namespace Wui;
		const auto& theme = host.Theme();
		const float pad = theme.Pad, gap = theme.PadSmall, height = theme.ControlHeight;
		const WuiId searchId = HashId("modal.asset_picker.search");
		const WuiId menuId = HashId("modal.asset_picker.context");
		const WuiId typeId = HashId("modal.asset_picker.type");
		const WuiId groupId = HashId("modal.asset_picker.group");
		auto& favorites = Editor::AssetFavoritesService::Get();
		const auto index = Search::Current();
		const auto dismissPopups = [&] {
			ctx.ClosePopup(menuId);
			ctx.ClosePopup(typeId);
			ctx.ClosePopup(groupId);
			m_MenuKey.clear();
		};
		auto close = [&] {
			dismissPopups();
			ctx.SetFocus(0);
			Close();
		};
		const float margin = rect.W < 560 || rect.H < 400 ? gap : 2 * pad;
		const float w = std::max(0.f, std::min(rect.W - 2 * margin, 816.f));
		const float h = std::max(0.f, std::min(rect.H - 2 * margin, 600.f));
		const float inset = w < 560 ? pad : 2 * pad;
		const float width = std::max(0.f, w - 2 * inset);
		const bool compact = width < 156 || h < height * 5 + pad * 5;
		// Compact mode skips the controls that normally dismiss their own
		// popups. An invisible popup would keep intercepting Escape and Close.
		if (compact) dismissPopups();
		const bool popup = ctx.IsPopupOpen(menuId) || ctx.IsPopupOpen(typeId) || ctx.IsPopupOpen(groupId);
		if (ctx.WasKeyPressed(KeyCodes::Escape))
		{
			if (ctx.IsPopupOpen(menuId))
			{
				ctx.ClosePopup(menuId);
				ctx.SetFocus(ResultId(m_SelectedItem));
			}
			else if (!popup)
			{
				if (m_Preview) m_Preview.reset();
				else { close(); return; }
			}
		}

		ctx.PushOverlay();
		PanelBackground(ctx, rect, theme.ModalBackdrop, 0.0f);
		ctx.RegisterOverlayRect(rect);
		const WuiRect panel { rect.X + (rect.W - w) / 2, rect.Y + (rect.H - h) / 2, w, h };
		DrawPanelSurface(ctx, panel, theme);
		ctx.RegisterOverlayRect(panel);

		const float left = panel.X + inset, right = panel.X + w - inset;
		const float footerY = panel.Y + h - pad - height;
		float top = panel.Y + pad;
		const auto buttonWidth = [&](const std::string& label) {
			return std::ceil((ctx.MeasureTextWidth(label, theme.FontSizeTitle) + 2 * pad + gap) / 4) * 4;
		};
		const auto button = [&](WuiId id, WuiRect box, const std::string& text, bool enabled, bool primary,
			const std::string& tip = std::string()) {
			const auto shown = EllipsizeMiddleToWidth(ctx, text, std::max(0.f, box.W - 2 * pad), theme.FontSizeTitle);
			return ButtonEx(ctx, id, box, shown, theme, enabled, primary, tip.empty() && shown != text ? text : tip);
		};
		if (ButtonEx(ctx, HashId("modal.asset_picker.close"), { right - height, top, height, height }, "×", theme,
			true, false, Tr("modal.asset_picker.close.tip", "Close asset picker (Esc).")))
		{
			close();
			ctx.PopOverlay();
			return;
		}
		if (compact)
		{
			LiteralLabel(ctx, { left, top, std::max(0.f, width - height - pad), height }, m_Title, theme.Text, theme.FontSizeTitle);
			LiteralLabel(ctx, { left, top + height + gap, width, height },
				Tr("modal.asset_picker.resize", "Enlarge the window to browse assets."), theme.TextMuted, theme.FontSizeSmall);
			ctx.PopOverlay();
			return;
		}

		if (m_Preview)
		{
			Refresh(index, favorites);
			if (m_Preview)
			{
				LiteralLabel(ctx, { left, top, width - height - pad, height }, m_SelectedItem, theme.TextBright, theme.FontSizeTitle);
				top += height + pad;
				const WuiRect preview { left, top, width, footerY - top - pad };
				{
					ClipScope clip(ctx, preview);
					m_Preview->Draw(ctx, HashId("modal.asset_picker.preview"), preview, theme);
				}
				if (button(HashId("modal.asset_picker.back"), { left, footerY, std::min(128.f, width), height },
					Tr("modal.asset_picker.back", "Back to results"), true, false))
					m_Preview.reset();
				ctx.PopOverlay();
				return;
			}
		}

		const auto mode = m_Grid ? Tr("modal.asset_picker.view.grid", "Grid View") : Tr("modal.asset_picker.view.list", "List View");
		const float modeW = std::min(width * .38f, buttonWidth(mode));
		const float modeX = right - height - pad - modeW;
		LiteralLabel(ctx, { left, top, modeX - left - gap, height }, m_Title, theme.TextBright, theme.FontSizeTitle);
		if (button(HashId("modal.asset_picker.mode"), { modeX, top, modeW, height }, mode, true, false,
			Tr("modal.asset_picker.view.tip", "Switch between thumbnail grid view and detailed list view.")))
		{
			m_Grid = !m_Grid;
			m_ScrollOffset = 0;
		}
		top += height + pad;

		const std::string favLabel = Tr("asset.field.favorites", "Favorites");
		const float favW = std::min(buttonWidth(favLabel), width * .38f);
		const float searchW = width - favW - 2 * gap - height;
		const auto previousQuery = m_SearchQuery;
		const bool wasSearching = ctx.Focus() == searchId;
		const auto hint = Tr("modal.asset_picker.search.placeholder", "Search assets by name or path...");
		const TextFieldA11y searchAccess { hint, hint };
		const WuiRect searchBox { left, top, searchW, height };
		const bool submitted = TextField(ctx, searchId, searchBox, m_SearchQuery, theme, nullptr, &searchAccess);
		if (m_WantFocus)
		{
			ctx.SetFocus(searchId);
			m_WantFocus = false;
		}
		if (ctx.Focus() == searchId) ctx.SetTextInputActive(true, true);
		if (m_SearchQuery.empty() && ctx.Focus() != searchId)
			LiteralLabel(ctx, { left + pad, top, searchW - 2 * pad, height }, hint, theme.TextMuted, theme.FontSizeSmall);
		if (ButtonEx(ctx, HashId("modal.asset_picker.clear"), { left + searchW + gap, top, height, height },
			"×", theme, !m_SearchQuery.empty(), false, Tr("modal.asset_picker.clear", "Clear search")))
		{
			m_SearchQuery.clear();
			ctx.SetFocus(searchId);
			ctx.SetTextInputActive(true, true);
		}
		if (previousQuery != m_SearchQuery) ResetFilter();
		if (button(HashId("modal.asset_picker.favorites"), { right - favW, top, favW, height }, favLabel, true, m_Favorites))
		{
			m_Favorites = !m_Favorites;
			m_Folder.clear();
			ctx.ClosePopup(groupId);
			ResetFilter();
		}
		top += height + gap;

		const float groupW = m_Favorites ? std::min(208.f, (width - gap) / 2) : 0;
		const float typeW = std::min(m_Favorites ? width - groupW - gap : width, 204.f);
		if (m_Favorites)
		{
			const WuiRect groupBox { right - groupW, top, groupW, height };
			if (!m_Folder.empty())
			{
				if (button(HashId("modal.asset_picker.folder.back"), groupBox, "‹  " + m_Folder, true, true,
					Tr("modal.asset_picker.folder.back", "Back to favorites") + "  ·  " + m_Folder))
				{
					m_Folder.clear();
					ResetFilter();
				}
			}
			else
			{
				std::vector<std::string> groups { Tr("modal.asset_picker.groups", "All groups"),
					Tr("modal.asset_picker.ungrouped", "Ungrouped") };
				int choice = m_AllGroups ? 0 : m_Group.empty() ? 1 : -1;
				for (const auto& group : favorites.Groups())
				{
					if (!m_AllGroups && group.Id == m_Group) choice = static_cast<int>(groups.size());
					groups.push_back(group.Name);
				}
				if (choice < 0)
				{
					choice = 0;
					m_AllGroups = true;
					m_Group.clear();
					ResetFilter();
				}
				if (Combo(ctx, groupId, groupBox, Tr("modal.asset_picker.group", "Favorite group"), groups, choice, theme))
				{
					m_AllGroups = choice == 0;
					m_Group = choice < 2 ? std::string() : favorites.Groups()[choice - 2].Id;
					ResetFilter();
				}
			}
		}

		if (m_Required != Kind::Unknown)
		{
			// A caller constraint is not a soft category tab. Show the exact
			// contract in one row and keep it in force inside favorite folders.
			for (const auto& definition : EditorAssetDefinitions)
			{
				if (definition.Type.Kind != m_Required) continue;
				const auto locked = TrFormat("modal.asset_picker.locked", "Required: {type}  ({ext})",
					{ { "type", TypeLabel(definition) }, { "ext", definition.Extensions } });
				const WuiRect box { left, top, width - groupW - gap, height };
				LiteralLabel(ctx, box, locked, theme.TextMuted, theme.FontSizeSmall);
				RegisterOption(ctx, HashId("modal.asset_picker.locked"), box, "label", locked, definition.Extensions, true, false);
				break;
			}
			top += height + pad;
		}
		else
		{
			auto filters = QuickFilters();
			const size_t quickCount = filters.size();
			for (const auto& definition : EditorAssetDefinitions)
			{
				const auto type = definition.Type.Kind;
				if (type == Kind::CppHeader || type == Kind::CppSource) continue;
				if (std::any_of(filters.begin(), filters.end(), [type](const Filter& filter) { return filter.Type == type; }))
					continue;
				filters.push_back({ TypeLabel(definition) + "  (" + definition.Extensions + ")", Family::None, type });
			}
			auto active = [&](const Filter& filter) { return m_Family == filter.Group && m_Type == filter.Type; };
			auto apply = [&](const Filter& filter) {
				if (active(filter)) return;
				m_Type = filter.Type;
				m_Family = filter.Group;
				ResetFilter();
			};
			int choice = 0;
			std::vector<std::string> labels;
			for (const auto& filter : filters)
			{
				if (active(filter)) choice = static_cast<int>(labels.size());
				labels.push_back(filter.Label);
			}
			if (SearchableCombo(ctx, typeId, { left, top, typeW, height },
				Tr("modal.asset_picker.type", "Asset type"), labels, choice, theme))
				apply(filters[choice]);

			// Wrap by measured text width. The complete list remains reachable
			// from the searchable type control, even in a compact viewport.
			float x = left + typeW + gap;
			float limit = right - (m_Favorites ? groupW + gap : 0);
			const float first = top;
			const int lines = h < 344 ? 1 : h < 456 ? 2 : 3;
			for (size_t i = 0; i < quickCount; ++i)
			{
				const auto& filter = filters[i];
				const auto pill = buttonWidth(filter.Label);
				if (x + pill > limit)
				{
					if (top + height + gap >= first + lines * (height + gap)) break;
					top += height + gap;
					x = left;
					limit = right;
				}
				if (x + pill > limit) continue;
				const auto id = HashId("modal.asset_picker.tab") ^ static_cast<uint32_t>(filter.Group)
					^ (static_cast<uint32_t>(filter.Type) << 20);
				const WuiRect box { x, top, pill, height };
				if (button(id, box, filter.Label, true, active(filter))) apply(filter);
				RegisterOption(ctx, id, box, "button", filter.Label, active(filter) ? "on" : "off", active(filter), true);
				x += pill + gap;
			}
			top += height + pad;
		}

		Refresh(index, favorites);
		if (ctx.IsPopupOpen(menuId) && (m_MenuKey.empty() || m_MenuKey != m_SelectedItem
			|| m_MenuFavorite != favorites.Contains(m_MenuKey)))
			ctx.ClosePopup(menuId);

		enum class Action { None, Confirm, Preview, Reveal, Copy, ToggleFavorite };
		Action action = Action::None;
		const Result* directStar = nullptr;
		const WuiRect list { left, top, width, std::max(0.f, footerY - top - pad) };
		PanelBackground(ctx, list, theme.ContentBg, theme.Radius);
		HighlightOutline(ctx, list, theme.Border, theme.Radius, 1);
		const int count = static_cast<int>(m_Results.size());
		const bool grid = m_Grid && list.H >= 96.f;
		const float rowHeight = grid ? 112.f : 36.f;
		const int columns = grid ? std::max(1, static_cast<int>((width - 2 * pad) / 128)) : 1;
		const float content = gap + ((count + columns - 1) / columns) * rowHeight;
		const bool scrollable = content > list.H;
		const float scrollWidth = scrollable ? 12.f : 0.f;
		const float cell = (width - 2 * gap - scrollWidth) / columns;
		const bool browsing = !popup && !ctx.HasOpenPopup();
		const bool focusedRow = Selected() && ctx.Focus() == ResultId(m_SelectedItem);
		if (browsing && count && (wasSearching || focusedRow || ctx.Focus() == 0))
		{
			const int delta = ctx.WasKeyTriggered(KeyCodes::Down) ? columns :
				ctx.WasKeyTriggered(KeyCodes::Up) ? -columns :
				!wasSearching && ctx.WasKeyTriggered(KeyCodes::Right) ? 1 :
				!wasSearching && ctx.WasKeyTriggered(KeyCodes::Left) ? -1 : 0;
			if (delta)
			{
				Select(m_Cursor < 0 || wasSearching ? 0 : std::clamp(m_Cursor + delta, 0, count - 1));
				const float y = gap + (m_Cursor / columns) * rowHeight;
				m_ScrollOffset = std::max(0.f, std::min(y, std::max(m_ScrollOffset, y + rowHeight - list.H)));
				ctx.SetFocus(ResultId(m_SelectedItem));
			}
			else if (submitted && wasSearching && m_SearchQuery.find_first_not_of(" \t") != std::string::npos)
			{
				Select(0);
				action = Action::Confirm;
			}
		}
		if (scrollable)
			ScrollBar(ctx, HashId("modal.asset_picker.scrollbar"), { right - scrollWidth, top, scrollWidth, list.H },
				content, list.H, m_ScrollOffset, theme, false);

		auto toggle = [&](const std::string& key, bool folder) {
			const bool ok = favorites.Contains(key) ? favorites.Remove(key)
				: favorites.Add(key, folder, m_Favorites && !m_AllGroups ? m_Group : std::string());
			if (!ok) m_Error = favorites.Error();
			else m_Error.clear();
		};
		if (!count)
		{
			const auto title = index.Failed ? Tr("asset.field.indexFailed", "Index unavailable") :
				index.Pending ? Tr("asset.field.loading", "Indexing assets...") :
				Tr("modal.asset_picker.empty.title", "No Matching Assets");
			const auto message = m_Favorites ? Tr("modal.asset_picker.empty.favorites", "Star a compatible asset or choose another group.")
				: m_Required != Kind::Unknown ? Tr("modal.asset_picker.empty.required", "Check the required type and search terms.")
				: Tr("modal.asset_picker.empty.hint", "Try a different search keyword or switch to the All category.");
			ClipScope clip(ctx, list);
			if (list.H >= 120 && list.W > 360)
				EmptyState(ctx, list, "DIR", title, index.Pending || index.Failed ? "" : message, "", 0, theme);
			else
				LiteralLabel(ctx, { left + pad, top + gap, width - 2 * pad, height }, title, theme.TextMuted, theme.FontSizeSmall);
		}
		else
		{
			BeginScrollArea(ctx, { list.X, list.Y, list.W - scrollWidth, list.H }, content, m_ScrollOffset,
				theme, HashId("modal.asset_picker.results"));
			const int first = std::max(0, static_cast<int>((m_ScrollOffset - gap) / rowHeight) * columns);
			for (int i = first; i < count; ++i)
			{
				const float y = top + gap + (i / columns) * rowHeight - m_ScrollOffset;
				if (y >= top + list.H) break;
				const auto& item = m_Results[i];
				const auto key = item.Key();
				const auto id = ResultId(key);
				const auto* file = item.Row ? &m_Source->Files[item.Row->FileIndex] : nullptr;
				const auto name = item.Row ? item.Row->Item.Name : std::filesystem::u8path(item.Folder).filename().generic_u8string();
				const WuiRect box { left + gap + (i % columns) * cell, y, cell - gap, rowHeight - gap };
				const WuiRect star { box.X + box.W - height - gap, box.Y + gap, height, height };
				// A star has a separate routed hit box. The record never depends
				// on a filtered row index or a transient thumbnail handle.
				const auto binding = file ? static_cast<uint64_t>(file->Stamp) ^ static_cast<uint64_t>(file->Size) : 0;
				const bool available = !ctx.IsPopupOpen(menuId);
				ctx.RegisterFocusable(id, box);
				const auto input = ctx.RouteActionTarget(id, box, "asset-option", available, binding);
				const auto context = ctx.RouteActionTarget(id, box,
					"context-release", available, binding, 1);
				const bool over = ctx.IsHovered(box) && !ctx.IsHovered(star) && available;
				const bool keyMenu = ctx.Focus() == id && ctx.Input().Shift && ctx.WasKeyPressed(KeyCodes::F10);
				if (browsing && input.Activated)
				{
					const bool again = m_SelectedItem == key;
					Select(i);
					if (!item.Row || (again && input.DoubleClicked) || ctx.WasKeyPressed(KeyCodes::Enter))
						action = Action::Confirm;
				}
				if (browsing && (context.Activated || keyMenu) && CheckTarget(item))
				{
					Select(i);
					m_MenuKey = key;
					m_MenuFavorite = favorites.Contains(key);
					m_MenuPosition = keyMenu ? glm::vec2(box.X + pad, box.Y + height) : ctx.Input().MousePos;
					ctx.OpenPopup(menuId);
					ctx.SetFocus(0);
				}
				const bool selected = i == m_Cursor;
				const auto color = selected ? theme.TextBright : theme.Text;
				PanelBackground(ctx, box, input.Held ? theme.ActiveBg : over ? theme.HoverBg
					: selected ? theme.Selection : grid ? theme.ButtonBg : theme.ContentBg, theme.Radius);
				if (selected || over)
					HighlightOutline(ctx, box, selected ? theme.Accent : theme.BorderStrong, theme.Radius, 1);
				DrawFocusRing(ctx, box, id, theme);
				if (grid)
				{
					DrawThumbnail(ctx, { box.X + gap, y + gap, box.W - 2 * gap, 60 }, item, theme);
					LiteralLabel(ctx, { box.X + gap, y + 64, box.W - 2 * gap, 20 }, name, color, theme.FontSizeSmall);
					auto source = item.Row ? item.Row->Item.Source : item.Folder;
					if (file && source.empty()) source = file->Extension;
					LiteralLabel(ctx, { box.X + gap, y + 84, box.W - 2 * gap, 20 }, source, theme.TextMuted, theme.FontSizeCaption);
				}
				else
				{
					DrawThumbnail(ctx, { box.X + gap, y + gap, 24, 24 }, item, theme);
					const float labelX = box.X + 32, labelsW = star.X - labelX - gap;
					const float pathW = labelsW > 220 ? labelsW * .58f : 0;
					LiteralLabel(ctx, { labelX, y, labelsW - pathW, box.H }, name, color, theme.FontSizeSmall);
					if (pathW > 0)
						LiteralLabel(ctx, { star.X - pathW, y, pathW - gap, box.H }, key, theme.TextMuted, theme.FontSizeCaption);
				}
				if (over)
				{
					ctx.SetCursor(WuiCursor::Hand);
					Tooltip(ctx, box, key);
				}
				RegisterOption(ctx, id, box, "asset-option", name, key, selected, available);
				const bool favorite = favorites.Contains(key);
				// Keep the automation ID stable, but retire any held star when
				// the row was replaced or another panel changed the command.
				const auto edit = ctx.CurrentEditBinding();
				ctx.SetEditBinding(edit[0] ^ (file ? static_cast<uint64_t>(file->Stamp) : 0),
					edit[1] ^ (file ? file->Size : 0), edit[2] ^ static_cast<uint64_t>(favorite));
				if (FavoriteButton(ctx, id ^ HashId("asset.favorite"), star, favorite, theme, StarLabel(favorite),
					available && !favorites.MigrationPending()) && browsing)
					directStar = &item;
				ctx.SetEditBinding(edit);
			}
			EndScrollArea(ctx);
		}

		const auto* selected = Selected();
		const bool folder = selected && !selected->Row;
		const std::string confirm = folder ? Tr("modal.asset_picker.browse", "Browse folder")
			: m_OnSelect ? Tr("modal.asset_picker.confirm", "Select") : Tr("modal.asset_picker.open", "Open Asset");
		const auto cancel = Tr("modal.asset_picker.cancel", "Cancel");
		const auto locate = Tr("modal.asset_picker.locate", "Locate File");
		const float confirmW = std::min(std::max(80.f, buttonWidth(confirm)), (width - gap) * .54f);
		const float cancelW = std::min(std::max(64.f, buttonWidth(cancel)), width - gap - confirmW);
		const float cancelX = right - confirmW - gap - cancelW;
		const float locateW = std::max(84.f, buttonWidth(locate));
		const bool showLocate = selected && cancelX - left >= locateW + pad;
		const float statusW = cancelX - left - pad - (showLocate ? locateW + gap : 0);
		if (statusW > 24)
		{
			std::string status = m_Error;
			if (status.empty())
				status = selected ? TrFormat("modal.asset_picker.selected", "Selected: {path}", { { "path", m_SelectedItem } })
					: index.Pending ? Tr("asset.field.loading", "Indexing assets...")
					: Tr("modal.asset_picker.hint", "Click or double-click an asset to select it");
			LiteralLabel(ctx, { left, footerY, statusW, height }, status, m_Error.empty() ? theme.TextMuted : theme.Danger, theme.FontSizeSmall);
		}
		if (showLocate && button(HashId("modal.asset_picker.locate"), { cancelX - gap - locateW, footerY, locateW, height },
			locate, true, false, Tr("modal.asset_picker.locate.tip", "Reveal the selected asset in the Content Browser or File Explorer.")))
			action = Action::Reveal;
		if (button(HashId("modal.asset_picker.cancel"), { cancelX, footerY, cancelW, height }, cancel, true, false,
			Tr("modal.asset_picker.cancel.tip", "Cancel without changing the asset reference (Esc).")))
		{
			close();
			ctx.PopOverlay();
			return;
		}
		// Bind a release on Confirm to the selection that existed at press time.
		const WuiId commitId = HashId("modal.asset_picker.confirm") ^ ResultId(m_SelectedItem);
		if (button(commitId, { right - confirmW, footerY, confirmW, height }, confirm, selected != nullptr, selected != nullptr,
			selected ? Tr("modal.asset_picker.confirm.tip", "Confirm the selected asset (Enter).")
				: Tr("modal.asset_picker.confirm.disabled", "Select an asset from the list first.")))
			action = Action::Confirm;

		if (selected && ctx.IsPopupOpen(menuId) && m_MenuKey == m_SelectedItem)
		{
			const bool favorite = favorites.Contains(m_SelectedItem);
			const auto star = StarLabel(favorite);
			const auto copy = Tr("asset.field.copy", "Copy path");
			const auto preview = Tr("asset.field.preview", "Preview");
			float menuW = 208;
			for (const auto& label : { confirm, locate, star, copy, preview })
				menuW = std::max(menuW, buttonWidth(label) + 96);
			WuiRect menu;
			if (BeginContextMenu(ctx, menuId, m_MenuPosition, std::min(menuW, rect.W - 2 * pad), folder ? 5 : 6, &menu, theme))
			{
				const auto header = ContextMenuNextItem(ctx, 36);
				DrawThumbnail(ctx, { header.X + gap, header.Y + gap, 28, 28 }, *selected, theme);
				LiteralLabel(ctx, { header.X + 36, header.Y, header.W - 40, header.H }, m_SelectedItem, theme.TextBright, theme.FontSizeSmall);
				ContextMenuSeparator(ctx, ContextMenuNextItem(ctx, 8), theme);
				const auto command = [&](const char* commandId, const std::string& label, const char* icon,
					Action next, bool enabled = true, const char* shortcut = "") {
					if (MenuCommand(ctx, ResultId(m_MenuKey) ^ HashId(commandId), ContextMenuNextItem(ctx, height),
						label, theme, icon, shortcut, enabled)) action = next;
				};
				command("pick", confirm, folder ? "folder" : "open", Action::Confirm, true, "Enter");
				if (!folder) command("preview", preview, "preview", Action::Preview);
				command("locate", locate, "locate", Action::Reveal);
				ContextMenuSeparator(ctx, ContextMenuNextItem(ctx, 8), theme);
				command("star", star, favorite ? "unstar" : "star", Action::ToggleFavorite, !favorites.MigrationPending());
				command("copy", copy, "copy", Action::Copy, static_cast<bool>(ctx.SetClipboard));
				if (action != Action::None) ctx.ClosePopup(menuId);
				EndContextMenu(ctx, menuId, menu, theme);
				if (action != Action::None) ctx.SetFocus(ResultId(m_SelectedItem));
			}
		}
		ctx.PopOverlay();

		// Defer all model mutations that can close this modal or replace the
		// immutable result set until clips and menu scopes have been released.
		if (directStar)
		{
			if (CheckTarget(*directStar, true)) toggle(directStar->Key(), !directStar->Row);
			return;
		}
		if (!selected || action == Action::None || selected->Key() != m_SelectedItem
			|| !CheckTarget(*selected, action == Action::ToggleFavorite)) return;
		if (action == Action::ToggleFavorite)
			toggle(m_SelectedItem, folder);
		else if (action == Action::Copy)
		{
			if (!ctx.SetClipboard || !ctx.SetClipboard(m_SelectedItem))
				m_Error = Tr("modal.asset_picker.copy_failed", "Could not copy the asset path.");
		}
		else if (action == Action::Confirm && folder)
		{
			m_Folder = selected->Folder;
			m_SearchQuery.clear();
			m_WantFocus = true;
			ResetFilter();
		}
		else if (action == Action::Reveal)
		{
			if (!Reveal(host, folder ? m_SelectedItem : selected->Row->Item.Path))
				m_Error = Tr("modal.asset_picker.locate_failed", "Could not locate this asset.");
		}
		else if (selected->Row)
		{
			if (action == Action::Preview)
			{
				const auto& file = m_Source->Files[selected->Row->FileIndex];
				try
				{
					m_Preview = Editor::InspectImageAsset(file, selected->Row->Item.Sprite);
					if (!m_Preview) m_Preview = Editor::InspectMediaAsset(file);
					if (!m_Preview) m_Preview = Editor::InspectSceneAsset(file);
				}
				catch (const std::exception&) { m_Preview.reset(); }
				if (!m_Preview) m_Error = Tr("asset.field.failed", "Preview unavailable");
			}
			else if (action == Action::Confirm)
			{
				const auto key = m_SelectedItem;
				auto callback = std::move(m_OnSelect);
				close();
				if (callback) callback(key);
				else host.OpenAsset(key);
			}
		}
	}
}
