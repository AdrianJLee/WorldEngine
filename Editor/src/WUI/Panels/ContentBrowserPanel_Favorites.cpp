#include "ContentBrowserPanel_Internal.h"
#include "WUI/Common/AssetFavoritesService.h"
#include "WUI/Common/AssetInspection.h"
#include "WUI/Common/AssetThumbnailRenderer.h"
#include "WUI/Common/PanelTargets.h"
#include "World/WUI/Widgets/WuiStarGlyph.h"

namespace World
{
	using namespace ContentBrowserPanelDetail;
	using namespace Wui;

	namespace
	{
		using Editor::AssetFavoritesService;
		using Editor::FavoriteEntry;

		constexpr float RowHeight = 24.0f;
		constexpr float HeaderHeight = 28.0f;
		constexpr float Pad = 4.0f;
		constexpr float ScrollWidth = 12.0f;
		constexpr auto GroupPayload = "favorite-group:";

		size_t SpriteSeparator(const std::string& key)
		{
			const auto at = key.find('#');
			return at != std::string::npos && at >= 7 && LowerAscii(key.substr(at - 7, 7)) == ".watlas"
				? at : std::string::npos;
		}

		std::string AssetPart(const std::string& key)
		{
			return key.substr(0, SpriteSeparator(key));
		}

		std::string SpritePart(const std::string& key)
		{
			const auto split = SpriteSeparator(key);
			return split == std::string::npos ? std::string() : key.substr(split + 1);
		}

		std::string FavoriteName(const std::string& key)
		{
			const std::string sprite = SpritePart(key);
			const auto file = std::filesystem::u8path(AssetPart(key)).filename().u8string();
			return sprite.empty() ? file : sprite + " · " + file;
		}

		std::string Ungrouped()
		{
			return Wui::Tr("panel.content_browser.favorites.ungrouped", "Ungrouped");
		}

		std::vector<std::string> OrderedKeys(const AssetFavoritesService& service,
			const std::set<std::string>& selected)
		{
			std::vector<std::string> keys;
			for (const auto& entry : service.Entries())
				if (selected.count(entry.Key)) keys.push_back(entry.Key);
			return keys;
		}

		void ScrollThumb(WuiContext& ctx, WuiId id, const WuiRect& area,
			float height, float& scroll, const WuiTheme& theme)
		{
			if (height > area.H && area.H > RowHeight)
				ScrollBar(ctx, id, { area.X + area.W - ScrollWidth, area.Y, ScrollWidth, area.H },
					height, area.H, scroll, theme, false);
		}
	}

	// The same clipped menu is used for the tree, file selection and favorites.
	// The row IDs stay stable when labels are translated or the list scrolls.
	void ContentBrowserPanelDetail::RenderBrowserMenu(WuiContext& ctx, WuiId popup, glm::vec2 origin,
		const std::vector<BrowserCommand>& items, const WuiTheme& theme, const char* source)
	{
		if (!ctx.IsPopupOpen(popup)) return;
		if (items.empty() || ctx.WasKeyPressed(KeyCodes::Escape))
		{
			ctx.ClosePopup(popup);
			return;
		}
		const auto viewport = ctx.ViewportSize();
		const float total = RowHeight * static_cast<float>(items.size());
		const float height = std::min(total, std::max(0.0f, viewport.y - 4 * Pad));
		const float gutter = total > height ? ScrollWidth : 0.0f;
		float width = 192.0f;
		for (const auto& item : items)
			width = std::max(width, ctx.MeasureTextWidth(item.Label, theme.FontSizeBody)
				+ ctx.MeasureTextWidth(item.Shortcut, theme.FontSizeSmall) + 64.0f + gutter);
		width = std::min(width, std::max(0.0f, viewport.x - 2 * Pad));
		const WuiRect panel {
			std::clamp(origin.x, Pad, std::max(Pad, viewport.x - width - Pad)),
			std::clamp(origin.y, Pad, std::max(Pad, viewport.y - height - 3 * Pad)), width, height + 2 * Pad };
		const WuiRect area { panel.X + Pad, panel.Y + Pad, panel.W - 2 * Pad, height };
		ctx.PushOverlay();
		ctx.RegisterOverlayRect(panel);
		ctx.ClosePopupsOnOutsideClick({ popup }, panel);
		MenuSurface(ctx, panel, theme);
		struct MenuState { float Scroll = 0; uint64_t LastFrame = 0; WuiId First = 0; };
		auto& state = ctx.Persist<MenuState>(popup, {});
		const bool opened = state.LastFrame + 1 != ctx.Frame() || state.First != items.front().Id;
		state.LastFrame = ctx.Frame();
		state.First = items.front().Id;
		if (opened) state.Scroll = 0;
		const bool down = ctx.WasKeyPressed(KeyCodes::Down);
		const bool up = ctx.WasKeyPressed(KeyCodes::Up);
		const bool first = ctx.WasKeyPressed(KeyCodes::Home);
		const bool last = ctx.WasKeyPressed(KeyCodes::End);
		if (opened || down || up || first || last)
		{
			const auto it = std::find_if(items.begin(), items.end(),
				[&](const auto& entry) { return entry.Id == ctx.Focus(); });
			const int count = static_cast<int>(items.size());
			const int step = up || last ? -1 : 1;
			int index = it == items.end() || opened || first || last ? (step < 0 ? 0 : -1)
				: static_cast<int>(it - items.begin());
			for (int i = 0; i < count; ++i)
			{
				index = (index + step + count) % count;
				if (!items[index].Enabled) continue;
				ctx.SetFocus(items[index].Id);
				const float y = RowHeight * index;
				state.Scroll = std::max(y + RowHeight - height, std::min(state.Scroll, y));
				break;
			}
		}
		const BrowserCommand* command = nullptr;
		BeginScrollArea(ctx, area, total, state.Scroll, theme);
		for (size_t i = 0; i < items.size(); ++i)
		{
			const auto& item = items[i];
			const WuiRect row { area.X, area.Y + i * RowHeight - state.Scroll, area.W - gutter, RowHeight };
			const auto hit = IntersectRect(area, row);
			if (hit.H <= 0.0f) continue;
			if (MenuCommand(ctx, item.Id, row, item.Label, theme, item.Icon, item.Shortcut,
				item.Enabled, item.Danger) && item.Enabled && !opened)
				command = &item;
			if (!item.Enabled && !item.Reason.empty())
				RegisterDisabledMenuItem(ctx, item.Id, hit, item.Label, item.Reason);
		}
		EndScrollArea(ctx);
		ScrollThumb(ctx, popup ^ 0x2145u, area, total, state.Scroll, theme);
		ctx.PopOverlay();
		ctx.PushHoverBlocker(panel);
		if (command && ctx.IsPopupOpen(popup))
		{
			ctx.ClosePopup(popup);
			ctx.RecordOp("menu", "item", command->Label, source);
			command->Action();
		}
	}

	bool ContentBrowserPanel::SupportsFavorites() const
	{
		return m_Model.Scope == BrowserRootScope::Content || m_Model.Scope == BrowserRootScope::EngineContent;
	}

	bool ContentBrowserPanel::FavoriteResult(bool ok)
	{
		if (!ok)
		{
			const auto& error = AssetFavoritesService::Get().Error();
			m_Host.Notify(error.empty() ? Wui::Tr("panel.content_browser.favorites.failed", "Could not update favorites.") : error);
		}
		return ok;
	}

	bool ContentBrowserPanel::RenderFavoriteMark(WuiContext& ctx, const WuiRect& slot, const std::string& key,
		const char* source, const WuiTheme& theme)
	{
		if (!SupportsFavorites() || key.empty() || !AssetFavoritesService::Get().Contains(key))
			return false;

		// Leave all pointer and keyboard input with the underlying item.
		const float size = std::min(slot.W, slot.H);
		const WuiRect mark { slot.X + (slot.W - size) * 0.5f, slot.Y + (slot.H - size) * 0.5f, size, size };
		const auto visible = ctx.ClippedRect(mark);
		if (visible.W <= 0.0f || visible.H <= 0.0f)
			return true; // Keep the row's text budget stable as it scrolls out of view.
		StarGlyph(ctx, { slot.X + slot.W * 0.5f, slot.Y + slot.H * 0.5f }, size * 0.5f, theme.Warning, true, 0.0f);

		auto& tree = WuiAccessibility::Get();
		if (tree.Enabled())
		{
			WuiAccessNode node;
			node.Id = ControlId(std::string("browser.favorite-mark.") + source + "." + key);
			node.Window = tree.CurrentWindow();
			node.Panel = tree.CurrentPanel();
			node.Kind = "badge";
			node.States = "favorite";
			node.Label = Wui::Tr("panel.content_browser.favorites.title", "Favorites");
			node.Value = key;
			node.Rect = visible;
			node.Interactive = false;
			node.Localized = true;
			tree.Register(node);
		}
		return true;
	}

	bool ContentBrowserPanel::SetSelectionFavorite(bool add, const std::string& group)
	{
		if (!SupportsFavorites() || m_Model.Selected.empty()) return false;
		auto& service = AssetFavoritesService::Get();
		std::vector<FavoriteEntry> additions;
		std::vector<std::string> removals;
		for (const auto& path : m_Model.Selected)
		{
			std::string key;
			if (!LogicalPathFor(path, &key) || path == m_Model.Root) continue;
			if (add)
			{
				std::error_code ec;
				additions.push_back({ key, group, std::filesystem::is_directory(path, ec) });
			}
			else removals.push_back(key);
		}
		return FavoriteResult(add ? service.AddMany(additions) : service.RemoveMany(removals));
	}

	void ContentBrowserPanel::ActivateFavorite(const std::string& key, bool folder, bool locate)
	{
		auto& service = AssetFavoritesService::Get();
		if (!service.ValidateTarget(key, folder))
		{
			if (!locate && service.Contains(key)) ShowFavoriteDialog(FavoriteDialog::Relink, key, key);
			else m_Host.Notify(Wui::Tr("panel.content_browser.favorites.missing", "Missing favorite") + " · " + key);
			return;
		}
		const auto path = AssetPart(key);
		const auto scope = path.rfind("engine/", 0) == 0 ? RootScope::EngineContent : RootScope::Content;
		const auto absolute = Editor::AssetSearch::DiskPath(path);
		if (locate)
		{
			if (folder)
			{
				m_Model.TypeFilterMask = 0;
				m_Model.LodFilter = BrowserLodFilter::All;
			}
			if (RevealPathInRoot(scope, absolute))
				m_Favorites.Reveal = absolute;
			else
				m_Host.Notify(Wui::Tr("panel.content_browser.favorites.missing", "Missing favorite") + " · " + key);
		}
		else if (folder)
		{
			if (!SwitchRoot(scope)) return;
			m_Model.SearchEdit.clear();
			m_Model.Search[0] = 0;
			m_Model.SearchResults.clear();
			Navigate(absolute);
			InvalidateContents();
		}
		else m_Host.OpenAsset(key);
	}

	void ContentBrowserPanel::ShowFavoriteDialog(FavoriteDialog dialog, std::string key, std::string draft)
	{
		auto& ui = m_Favorites;
		ui.Dialog = dialog;
		ui.Target = std::move(key);
		ui.Draft = std::move(draft);
		ui.Error.clear();
		ui.FocusDraft = true;
		ui.Inspection.reset();
		ui.PreviewLoaded = false;
		ui.SpriteScroll = 0;
		ui.SpriteQuery.clear();
	}


	float ContentBrowserPanel::RenderFavorites(WuiContext& ctx, const WuiRect& sidebar, const WuiTheme& theme)
	{
		auto& ui = m_Favorites;
		auto& service = AssetFavoritesService::Get();
		ui.Drops.clear();
		ui.Release.reset();
		ui.HasFocus = false;
		const auto clearSelection = [&] {
			ui.Selected.clear();
			ui.Anchor.clear();
		};
		std::string payload;
		const bool dragging = ctx.IsDragActive(&payload);
		if (!dragging && !ctx.Input().MouseDown[0]) ui.DragKey.clear();
		if (sidebar.H < HeaderHeight) { clearSelection(); return 0; }
		const auto menu = [&](FavoriteMenu page, const std::string& target, glm::vec2 origin) {
			ctx.CloseAllPopups();
			ui.Menu = page;
			ui.Target = target;
			ui.Origin = origin;
			ctx.OpenPopup(ControlId("browser.favorites.popup"));
		};
		const bool menuKey = ctx.WasKeyPressed(KeyCodes::Menu) ||
			(ctx.Input().Shift && ctx.WasKeyPressed(KeyCodes::F10));
		const WuiRect header { sidebar.X, sidebar.Y, sidebar.W, HeaderHeight };
		const WuiRect more { header.X + header.W - RowHeight, header.Y + 2, RowHeight, RowHeight };
		const WuiRect create { more.X - RowHeight, more.Y, RowHeight, RowHeight };
		const WuiRect toggle { header.X, header.Y, header.W - 2 * RowHeight, header.H };
		const auto title = Wui::Tr("panel.content_browser.favorites.title", "Favorites");
		const auto count = std::to_string(service.Entries().size());
		const auto toggleId = ControlId("browser.favorites.toggle");
		PanelBackground(ctx, header, theme.PanelHeader);
		const auto toggleInput = PanelTargets::Existing(ctx, toggleId, toggle, "button", theme);
		PanelTargets::Access(toggleId, toggle, "button", title, true, (ui.Expanded ? "expanded " : "collapsed ") + count);
		if (ctx.IsHovered(toggle))
		{
			PanelBackground(ctx, toggle, theme.HoverBg, theme.Radius);
			ctx.SetTooltip(Wui::Tr("panel.content_browser.favorites.toggle_tip", "Show or hide favorites. Drop an asset here to favorite it."));
		}
		LiteralLabel(ctx, { toggle.X + Pad, toggle.Y, toggle.W - 2 * Pad, toggle.H },
			(ui.Expanded ? "− " : "+ ") + title + "  " + count, theme.TextBright, theme.FontSizeBody);
		if (toggleInput.Activated && !dragging)
		{
			ui.Expanded = !ui.Expanded;
			SaveState();
		}
		const auto headerMenu = PanelTargets::ContextPress(ctx, toggleId, toggle);
		if (headerMenu.Pressed || (ctx.Focus() == toggleId && menuKey))
			menu(FavoriteMenu::Header, {}, headerMenu.Pressed ? headerMenu.PressPosition : glm::vec2(toggle.X, toggle.Y + toggle.H));
		if (CollectionActionButton(ctx, ControlId("browser.favorites.new"), create, "+",
			Wui::Tr("panel.content_browser.favorites.new", "New group"), true, theme, false))
			ShowFavoriteDialog(FavoriteDialog::NewGroup);
		if (CollectionActionButton(ctx, ControlId("browser.favorites.more"), more, "…",
			Wui::Tr("panel.content_browser.favorites.manage", "Manage favorites"), true, theme, false))
			menu(FavoriteMenu::Header, {}, { more.X, more.Y + more.H });

		const bool groupDrag = dragging && payload.rfind(GroupPayload, 0) == 0;
		const bool assetDrag = dragging && payload.rfind("file:", 0) == 0 &&
			(!ui.DragKey.empty() || SupportsFavorites());
		if (assetDrag)
		{
			ui.Drops.push_back({ header, {}, {}, false });
			if (ctx.IsHovered(header)) HighlightOutline(ctx, header, theme.Accent, theme.Radius, 2);
		}
		if (!ui.Expanded || sidebar.H < HeaderHeight + RowHeight) { clearSelection(); return HeaderHeight; }

		// On short bottom docks the list temporarily occupies the entire sidebar.
		// Collapsing its fixed header always restores the four root selectors.
		const float height = sidebar.H >= 304 ? std::min(360.0f, sidebar.H * 0.5f) : sidebar.H;
		const WuiRect search { sidebar.X + Pad, header.Y + HeaderHeight + Pad, sidebar.W - 2 * Pad - 52, RowHeight };
		const WuiRect filter { search.X + search.W + Pad, search.Y, 48, RowHeight };
		const std::string queryBefore = ui.Query;
		const auto searchId = ControlId("browser.favorites.search");
		const auto prompt = Wui::Tr("panel.content_browser.favorites.search", "Search favorites");
		const TextFieldA11y searchLabel { prompt, prompt };
		TextField(ctx, searchId, search, ui.Query, theme, nullptr, &searchLabel);
		if (ui.Query.empty() && ctx.Focus() != searchId)
			LiteralLabel(ctx, { search.X + 8, search.Y, search.W - 16, search.H }, prompt, theme.TextMuted, theme.FontSizeSmall);
		if (ctx.Focus() == searchId)
		{
			ctx.SetTextInputActive(true, true);
			ui.HasFocus = true;
		}
		if (queryBefore != ui.Query)
		{
			ui.Scroll = 0;
			clearSelection();
		}
		const bool filtered = ui.FolderFilter || ui.MissingFilter || ui.TypeMask;
		const std::string filterText = Wui::Tr("panel.content_browser.favorites.type", "Type");
		if (DropdownButton(ctx, ControlId("browser.favorites.types"), filter, filterText, theme,
			filtered || (ctx.IsPopupOpen(ControlId("browser.favorites.popup")) && ui.Menu == FavoriteMenu::Types), theme.FontSizeCaption))
			menu(FavoriteMenu::Types, {}, { filter.X, filter.Y + filter.H });
		if (filtered) HighlightOutline(ctx, filter, theme.Accent, theme.Radius, 1);

		const WuiRect area { sidebar.X, search.Y + search.H + Pad, sidebar.W, height - HeaderHeight - RowHeight - 2 * Pad };
		if (area.H < 1) { clearSelection(); return height; }

		const auto query = LowerAscii(ui.Query);
		struct Row
		{
			WuiId Id;
			std::string Title, Group;
			const FavoriteEntry* Entry = nullptr;
			bool All = false;
		};
		std::vector<Row> rows;
		const auto& entries = service.Entries();
		rows.reserve(entries.size() + service.Groups().size() + 2);
		const auto all = Wui::Tr("panel.content_browser.favorites.all", "All favorites");
		rows.push_back({ ControlId("browser.favorites.all"), all, {}, nullptr, true });
		std::map<std::string, std::vector<const FavoriteEntry*>> groups;
		for (const auto& entry : entries)
		{
			if (ui.FolderFilter && !entry.Folder) continue;
			if (ui.MissingFilter && !service.Missing(entry.Key)) continue;
			if (ui.TypeMask && !MatchesAssetTypeMask(
				DescribeAssetType(std::filesystem::u8path(AssetPart(entry.Key)), entry.Folder).Kind, ui.TypeMask)) continue;
			if (!query.empty() && LowerAscii(entry.Key).find(query) == std::string::npos) continue;
			groups[entry.Group].push_back(&entry);
		}
		std::vector<std::string> visibleKeys;
		const auto section = [&](const std::string& id, const std::string& name) {
			const auto& matches = groups[id];
			if (!ui.Flat)
			{
				rows.push_back({ ControlId("browser.favorites.group." + id),
					name + "  " + std::to_string(matches.size()), id });
				if (query.empty() && !filtered && ui.Folded.count(id)) return;
			}
			for (const auto* entry : matches)
			{
				visibleKeys.push_back(entry->Key);
				rows.push_back({ ControlId("browser.favorites.entry." + entry->Key),
					FavoriteName(entry->Key), id, entry });
			}
		};
		section({}, Ungrouped());
		for (const auto& group : service.Groups()) section(group.Id, group.Name);
		// Keep scrolled-off rows selected, but never act on hidden or filtered rows.
		// A group can be toggled after this frame's row list was built.
		std::vector<std::string> remove;
		const auto pruneSelection = [&] {
			if (ui.Selected.empty() && ui.Anchor.empty() && remove.empty()) return;
			std::set<std::string> available;
			for (const auto& row : rows)
				if (row.Entry && (ui.Flat || !query.empty() || filtered || !ui.Folded.count(row.Group)))
					available.insert(row.Entry->Key);
			for (auto it = ui.Selected.begin(); it != ui.Selected.end(); )
				if (!available.count(*it)) it = ui.Selected.erase(it);
				else ++it;
			if (!available.count(ui.Anchor)) ui.Anchor.clear();
			remove.erase(std::remove_if(remove.begin(), remove.end(),
				[&](const std::string& key) { return !available.count(key); }), remove.end());
		};
		pruneSelection();
		const bool empty = visibleKeys.empty() && (entries.empty() || filtered || !query.empty());
		const float total = (rows.size() + (empty ? 1 : 0)) * RowHeight;
		const float gutter = total > area.H ? ScrollWidth : 0;
		const bool keyboard = !ctx.IsTextInputActive() && !ctx.HasOpenPopup() && !ctx.Modal();
		const auto focused = std::find_if(rows.begin(), rows.end(), [&](const auto& row) { return row.Id == ctx.Focus(); });
		if (keyboard && focused != rows.end())
		{
			ui.HasFocus = true;
			const int i = static_cast<int>(focused - rows.begin());
			int next = i;
			if (ctx.WasKeyPressed(KeyCodes::Down)) ++next;
			else if (ctx.WasKeyPressed(KeyCodes::Up)) --next;
			else if (ctx.WasKeyPressed(KeyCodes::Home)) next = 0;
			else if (ctx.WasKeyPressed(KeyCodes::End)) next = static_cast<int>(rows.size()) - 1;
			next = std::clamp(next, 0, static_cast<int>(rows.size()) - 1);
			if (i != next)
			{
				ctx.SetFocus(rows[next].Id);
				ui.Scroll = std::max((next + 1) * RowHeight - area.H, std::min(ui.Scroll, next * RowHeight));
			}
			if (ctx.Input().Ctrl && ctx.WasKeyPressed(KeyCodes::A))
				ui.Selected = std::set<std::string>(visibleKeys.begin(), visibleKeys.end());
		}

		BeginScrollArea(ctx, area, total, ui.Scroll, theme, ControlId("browser.favorites.scroll"));
		for (size_t i = 0; i < rows.size(); ++i)
		{
			const auto& row = rows[i];
			if (row.Entry && !ui.Flat && query.empty() && !filtered && ui.Folded.count(row.Group)) continue;
			const WuiRect rect { area.X, area.Y + i * RowHeight - ui.Scroll, area.W - gutter, RowHeight };
			const auto visible = IntersectRect(rect, area);
			if (visible.H <= 0) continue;
			const bool group = !row.Entry;
			const auto& key = group ? row.Group : row.Entry->Key;
			const bool missing = !group && service.Missing(key);
			const bool selected = row.All ? ui.Flat : !group && ui.Selected.count(key);
			const bool folded = group && ui.Folded.count(row.Group) && query.empty() && !filtered;
			const auto* kind = group ? "tree-item" : "list-item";
			const auto input = PanelTargets::Existing(ctx, row.Id, visible, kind, theme);
			const auto context = PanelTargets::ContextPress(ctx, row.Id, visible);
			const bool focus = ctx.Focus() == row.Id;
			ui.HasFocus |= focus;
			const auto tip = group ? row.Title : (missing ? Wui::Tr("panel.content_browser.favorites.missing", "Missing favorite") + "\n" : "") + key;
			if (ctx.IsHovered(rect)) ctx.SetTooltip(tip);
			if (selected || ctx.IsHovered(rect) || group)
				PanelBackground(ctx, rect, selected ? theme.Selection : ctx.IsHovered(rect) ? theme.HoverBg : theme.PanelHeader, theme.Radius);
			const auto glyph = row.All ? (ui.Flat ? "−" : "+") : group ? (folded ? "+" : "−") : missing ? "!" : "";
			const WuiRect icon { rect.X + Pad, rect.Y + Pad, 16, 16 };
			if (group || missing)
				LiteralLabel(ctx, icon, glyph, missing ? theme.Warning : theme.TextMuted, theme.FontSizeBody);
			else if (row.Entry->Folder && m_DirIconId)
				Icon(ctx, icon, m_DirIconId, { 0, 1, 1, -1 }, theme.TextBright, theme);
			else if (!row.Entry->Folder)
				Editor::AssetThumbnailRenderer::DrawThumbnail(ctx, icon, AssetPart(key),
					AssetThumbnailCache::DetectCategory(AssetPart(key)), theme);
			LiteralLabel(ctx, { rect.X + RowHeight, rect.Y, rect.W - RowHeight - Pad, rect.H },
				row.Title, missing ? theme.Warning : group ? theme.TextBright : theme.Text, theme.FontSizeSmall);
			DrawFocusRing(ctx, visible, row.Id, theme);
			WuiAccessNode node;
			node.Id = row.Id;
			node.Panel = WuiAccessibility::Get().CurrentPanel();
			node.Window = WuiAccessibility::Get().CurrentWindow();
			node.Kind = kind;
			node.Label = row.Title;
			node.Value = row.All ? (ui.Flat ? "flat" : "grouped") : key;
			node.States = (selected ? std::string("selected ") : std::string()) + (missing ? "missing" : group && !row.All ? (folded ? "collapsed" : "expanded") : "");
			node.Tooltip = tip;
			node.Rect = visible;
			node.Interactive = true;
			node.Focused = focus;
			node.Localized = true;
			WuiAccessibility::Get().Register(node);

			if (assetDrag || (groupDrag && group && !row.All && !key.empty()))
			{
				ui.Drops.push_back({ visible, row.Group, group ? std::string() : key, group && !row.All });
				if (ctx.IsHovered(visible))
				{
					if (group && !groupDrag) HighlightOutline(ctx, visible, theme.Accent, theme.Radius, 2);
					else
					{
						const bool after = ctx.Input().MousePos.y >= visible.Y + visible.H * 0.5f;
						PanelBackground(ctx, { visible.X, visible.Y + (after ? visible.H - 2 : 0), visible.W, 2 }, theme.Accent);
					}
				}
			}
			if (input.Pressed && input.Held && !input.Cancelled && !row.All && !key.empty() && !missing
				&& (group || service.ValidateTarget(key, row.Entry->Folder)))
			{
				ui.DragKey = group ? std::string() : key;
				ctx.BeginDrag(row.Id, group ? GroupPayload + key : "file:" + key);
			}
			if (dragging && input.Released && !input.Cancelled) ui.Release = input.ReleasePosition;
			const bool secondary = context.Pressed || (focus && menuKey && keyboard);
			if (secondary)
			{
				if (!group && !selected) ui.Selected = { key };
				menu(row.All ? FavoriteMenu::Header : group ? FavoriteMenu::Group : FavoriteMenu::Entry, key,
					context.Pressed ? context.PressPosition : glm::vec2(visible.X, visible.Y + visible.H));
				continue;
			}
			if (!group && keyboard && focus)
			{
				if (ctx.WasKeyPressed(KeyCodes::Delete))
					remove = selected ? OrderedKeys(service, ui.Selected) : std::vector<std::string> { key };
				if (ctx.WasKeyPressed(KeyCodes::Space) && !missing && !row.Entry->Folder)
					ShowFavoriteDialog(FavoriteDialog::FavoritePreview, key);
			}
			if (!input.Activated || dragging) continue;
			if (row.All)
			{
				ui.Flat = !ui.Flat;
				pruneSelection();
				ui.Scroll = 0;
				SaveState();
			}
			else if (group)
			{
				if (!ui.Folded.erase(key)) ui.Folded.insert(key);
				pruneSelection();
			}
			else if (input.DoubleClicked || (keyboard && focus && ctx.WasKeyPressed(KeyCodes::Enter)))
			{
				QueueCommand(ctx, [this, key, folder = row.Entry->Folder] { ActivateFavorite(key, folder, false); });
			}
			else if (ctx.Input().Shift && !ui.Anchor.empty())
			{
				auto a = std::find(visibleKeys.begin(), visibleKeys.end(), ui.Anchor);
				auto b = std::find(visibleKeys.begin(), visibleKeys.end(), key);
				if (a == visibleKeys.end()) a = b;
				if (b < a) std::swap(a, b);
				if (!ctx.Input().Ctrl) ui.Selected.clear();
				ui.Selected.insert(a, b + 1);
			}
			else
			{
				if (!ctx.Input().Ctrl) ui.Selected.clear();
				if (!ui.Selected.erase(key)) ui.Selected.insert(key);
				ui.Anchor = key;
			}
		}
		if (empty)
		{
			const WuiRect note { area.X + Pad, area.Y + total - RowHeight - ui.Scroll, area.W - 2 * Pad - gutter, RowHeight };
			LiteralLabel(ctx, note, entries.empty() ? Wui::Tr("panel.content_browser.favorites.empty", "Drag files or folders here")
				: Wui::Tr("panel.content_browser.favorites.no_matches", "No matching favorites"), theme.TextMuted, theme.FontSizeSmall);
		}
		EndScrollArea(ctx);
		ScrollThumb(ctx, ControlId("browser.favorites.thumb"), area, total, ui.Scroll, theme);
		if (assetDrag) ui.Drops.insert(ui.Drops.begin(), { area, {}, {}, false });
		if (!remove.empty()) FavoriteResult(service.RemoveMany(remove));
		return height;
	}


	void ContentBrowserPanel::FinishFavoriteDrop(WuiContext& ctx, const std::optional<glm::vec2>& release)
	{
		auto& ui = m_Favorites;
		std::string payload;
		if (!ctx.IsDragActive(&payload) || (!release && !ctx.Input().MouseReleased[0])) return;
		const auto point = release.value_or(ctx.Input().MousePos);
		const auto zone = std::find_if(ui.Drops.rbegin(), ui.Drops.rend(),
			[&](const FavoriteDrop& drop) { return ctx.HitTestRaw(ctx.ClippedRect(drop.Rect), point) && !ctx.Modal() && !ctx.HasOpenPopup(); });
		if (zone == ui.Drops.rend()) return;
		auto& service = AssetFavoritesService::Get();
		const bool after = point.y >= zone->Rect.Y + zone->Rect.H * 0.5f;
		if (payload.rfind(GroupPayload, 0) == 0 && zone->GroupHeader)
		{
			const std::string id = payload.substr(std::char_traits<char>::length(GroupPayload));
			if (zone->Group != id)
			{
				size_t index = 0;
				for (const auto& group : service.Groups())
				{
					if (group.Id == zone->Group) break;
					if (group.Id != id) ++index;
				}
				FavoriteResult(service.MoveGroup(id, index + (after ? 1 : 0)));
			}
		}
		else if (payload.rfind("file:", 0) == 0)
		{
			const auto key = payload.substr(5);
			if (ui.DragKey.empty() && !zone->Before.empty() && service.Missing(zone->Before))
			{
				ShowFavoriteDialog(FavoriteDialog::Relink, zone->Before, key);
				m_Model.PendingDropDest.clear();
				ctx.EndDrag();
				return;
			}
			std::vector<std::string> keys;
			if (!ui.DragKey.empty())
				keys = ui.Selected.count(key) ? OrderedKeys(service, ui.Selected) : std::vector<std::string> { key };
			else
			{
				const auto disk = Editor::AssetSearch::DiskPath(AssetPart(key));
				std::error_code ec;
				std::vector<FavoriteEntry> additions;
				if (m_Model.Selected.count(disk) && m_Model.Selected.size() > 1)
				{
					for (const auto& path : m_Model.Selected)
					{
						std::string logical;
						if (!LogicalPathFor(path, &logical) || path == m_Model.Root) continue;
						keys.push_back(logical);
						additions.push_back({ logical, zone->Group, std::filesystem::is_directory(path, ec) });
					}
				}
				else
				{
					keys.push_back(key);
					additions.push_back({ key, zone->Group, std::filesystem::is_directory(disk, ec) });
				}
				if (!FavoriteResult(service.AddMany(additions))) keys.clear();
				// Dropping onto the title adds bookmarks without disturbing the
				// groups of any existing favorites in a mixed selection.
				if (!zone->GroupHeader && zone->Before.empty()) keys.clear();
			}
			if (!keys.empty() && std::find(keys.begin(), keys.end(), zone->Before) == keys.end())
			{
				size_t index = 0;
				const std::set<std::string> moving(keys.begin(), keys.end());
				for (const auto& entry : service.Entries())
				{
					if (entry.Group != zone->Group || moving.count(entry.Key)) continue;
					if (entry.Key == zone->Before)
					{
						if (after) ++index;
						break;
					}
					++index;
				}
				FavoriteResult(service.MoveMany(keys, zone->Group, index));
			}
			ui.Folded.erase(zone->Group);
		}
		else return;
		m_Model.PendingDropDest.clear();
		ctx.EndDrag();
		ui.DragKey.clear();
	}

	void ContentBrowserPanel::RenderFavoriteMenu(WuiContext& ctx, const WuiTheme& theme)
	{
		if (!ctx.IsPopupOpen(ControlId("browser.favorites.popup"))) return;
		auto& ui = m_Favorites;
		auto& service = AssetFavoritesService::Get();
		if ((ui.Menu == FavoriteMenu::Entry || ui.Menu == FavoriteMenu::Move)
			&& (!ui.Expanded || !ui.Selected.count(ui.Target)))
		{
			ctx.ClosePopup(ControlId("browser.favorites.popup"));
			return;
		}
		std::vector<BrowserCommand> items;
		const auto action = [&](const std::string& tag, const std::string& label, const std::string& icon,
			std::function<void()> fn, bool enabled = true, bool danger = false, const std::string& shortcut = {}) {
			items.push_back({ ControlId("browser.favorites.menu." + tag), label, icon, shortcut,
				enabled, danger, std::move(fn), {} });
		};
		const auto newGroup = [&] {
			action("new", Wui::Tr("panel.content_browser.favorites.new", "New group"), "add",
				[this] { ShowFavoriteDialog(FavoriteDialog::NewGroup); });
		};
		const auto cleanup = [&] {
			const bool missing = std::any_of(service.Entries().begin(), service.Entries().end(),
				[&](const auto& entry) { return service.Missing(entry.Key); });
			action("cleanup", Wui::Tr("panel.content_browser.favorites.cleanup", "Remove missing favorites…"), "clear",
				[this] { ShowFavoriteDialog(FavoriteDialog::Cleanup); }, missing, true);
		};
		const auto target = ui.Target;
		if (ui.Menu == FavoriteMenu::Types)
		{
			const auto choose = [&](const std::string& tag, const std::string& label, uint32_t mask, bool folder, bool missing) {
				const bool active = mask == ui.TypeMask && folder == ui.FolderFilter && missing == ui.MissingFilter;
				action("type." + tag, label, active ? "checked" : "unchecked", [&, mask, folder, missing] {
					ui.TypeMask = mask;
					ui.FolderFilter = folder;
					ui.MissingFilter = missing;
					ui.Selected.clear();
					ui.Anchor.clear();
					ui.Scroll = 0;
				});
			};
			choose("all", Wui::Tr("panel.content_browser.filter.all_types", "All Types"), 0, false, false);
			choose("folder", Wui::Tr("asset.file.folder", "Folder"), 0, true, false);
			choose("missing", Wui::Tr("panel.content_browser.favorites.missing", "Missing favorite"), 0, false, true);
			for (const auto& type : kTypeOptions)
				choose(type.Id, Wui::Tr(type.Key, type.Fallback), type.Bit, false, false);
		}
		else if (ui.Menu == FavoriteMenu::Move)
		{
			const auto destination = [&](std::string group, const std::string& name) {
				action("move." + group, name, "folder", [&, group] {
					if (FavoriteResult(service.MoveMany(OrderedKeys(service, ui.Selected), group, service.Entries().size())))
						ui.Folded.erase(group);
				});
			};
			destination({}, Ungrouped());
			for (const auto& group : service.Groups()) destination(group.Id, group.Name);
		}
		else if (ui.Menu == FavoriteMenu::Entry)
		{
			const auto it = std::find_if(service.Entries().begin(), service.Entries().end(),
				[&](const auto& entry) { return entry.Key == target; });
			if (it == service.Entries().end()) { ctx.ClosePopup(ControlId("browser.favorites.popup")); return; }
			const bool folder = it->Folder;
			const bool missing = service.Missing(target);
			const bool single = ui.Selected.size() == 1;
			action("open", Wui::Tr("panel.content_browser.item.open", "Open"), "open",
				[=] { ActivateFavorite(target, folder, false); }, !missing && single, false, "Enter");
			action("locate", Wui::Tr("panel.content_browser.favorites.locate", "Locate in browser"), "locate",
				[=] { ActivateFavorite(target, folder, true); }, !missing && single);
			if (!folder)
				action("preview", Wui::Tr("panel.content_browser.favorites.preview", "Preview"), "preview",
					[=] { ShowFavoriteDialog(FavoriteDialog::FavoritePreview, target); }, !missing && single, false, "Space");
			action("copy", Wui::Tr("panel.content_browser.favorites.copy", "Copy logical path"), "copy",
				[&] {
					std::string paths;
					for (const auto& key : OrderedKeys(service, ui.Selected))
					{
						if (!paths.empty()) paths += "\n";
						paths += key;
					}
					ctx.SetClipboard(paths);
				}, static_cast<bool>(ctx.SetClipboard));
			if (missing)
				action("relink", Wui::Tr("panel.content_browser.favorites.relink", "Relink favorite…"), "edit",
					[&, target] {
						std::string draft = target;
						if (SupportsFavorites() && m_Model.Selected.size() == 1)
							LogicalPathFor(*m_Model.Selected.begin(), &draft);
						ShowFavoriteDialog(FavoriteDialog::Relink, target, draft);
					}, single);
			action("move", Wui::Tr("panel.content_browser.favorites.move", "Move to group…"), "folder",
				[&] { ui.Menu = FavoriteMenu::Move; ctx.OpenPopup(ControlId("browser.favorites.popup")); });
			action("remove", Wui::Tr("panel.content_browser.favorites.remove", "Remove from favorites"), "unstar",
				[&] { FavoriteResult(service.RemoveMany(OrderedKeys(service, ui.Selected))); }, true, false, "Del");
		}
		else
		{
			newGroup();
			action("add", Wui::Tr("panel.content_browser.favorites.selection", "Add browser selection"), "star",
				[&, target] { SetSelectionFavorite(true, target); }, SupportsFavorites() && !m_Model.Selected.empty());
			if (ui.Menu == FavoriteMenu::Group && !target.empty())
			{
				const auto it = std::find_if(service.Groups().begin(), service.Groups().end(),
					[&](const auto& group) { return group.Id == target; });
				if (it == service.Groups().end()) { ctx.ClosePopup(ControlId("browser.favorites.popup")); return; }
				const auto index = static_cast<size_t>(it - service.Groups().begin());
				action("rename", Wui::Tr("panel.content_browser.favorites.rename", "Rename group…"), "rename",
					[this, target, name = it->Name] { ShowFavoriteDialog(FavoriteDialog::RenameGroup, target, name); });
				action("up", Wui::Tr("panel.content_browser.favorites.up", "Move group up"), "",
					[&, target, index] { FavoriteResult(service.MoveGroup(target, index - 1)); }, index > 0);
				action("down", Wui::Tr("panel.content_browser.favorites.down", "Move group down"), "",
					[&, target, index] { FavoriteResult(service.MoveGroup(target, index + 1)); }, index + 1 < service.Groups().size());
				action("delete", Wui::Tr("panel.content_browser.favorites.delete_group", "Delete group, keep favorites"), "remove",
					[&, target] { FavoriteResult(service.RemoveGroup(target)); }, true, true);
			}
			cleanup();
		}
		RenderBrowserMenu(ctx, ControlId("browser.favorites.popup"), ui.Origin, items, theme, "browser-favorites");
	}


	void ContentBrowserPanel::RenderFavoriteDialog(WuiContext& ctx, const WuiTheme& theme)
	{
		auto& ui = m_Favorites;
		if (ui.Dialog == FavoriteDialog::None) return;
		auto& service = AssetFavoritesService::Get();
		const auto id = ControlId("browser.favorites.modal");
		if (!ctx.Modal())
		{
			ctx.SetModal(id);
			return; // Do not send the menu's Enter/release edge into its dialog.
		}
		if (ctx.Modal() != id) return;

		const bool fromFavorites = ui.Dialog == FavoriteDialog::FavoritePreview;
		const bool preview = fromFavorites || ui.Dialog == FavoriteDialog::Preview;
		const bool atlas = ui.Dialog == FavoriteDialog::Sprites;
		const bool relink = ui.Dialog == FavoriteDialog::Relink;
		const bool cleanup = ui.Dialog == FavoriteDialog::Cleanup;
		const auto viewport = ctx.ViewportSize();
		ModalFrameDesc desc;
		desc.Id = id;
		desc.Title = preview ? Wui::Tr("panel.content_browser.favorites.preview", "Preview")
			: atlas ? Wui::Tr("panel.content_browser.favorites.sprites", "Favorite atlas sprites…")
			: relink ? Wui::Tr("panel.content_browser.favorites.relink", "Relink favorite…")
			: cleanup ? Wui::Tr("panel.content_browser.favorites.cleanup", "Remove missing favorites…")
			: ui.Dialog == FavoriteDialog::RenameGroup ? Wui::Tr("panel.content_browser.favorites.rename", "Rename group…")
			: Wui::Tr("panel.content_browser.favorites.new", "New group");
		desc.Size = { std::min(preview ? 640.0f : 456.0f, std::max(0.0f, viewport.x - 16)),
			std::min(preview || atlas ? 480.0f : 192.0f, std::max(0.0f, viewport.y - 16)) };
		bool escape = false;
		WuiRect panel;
		if (!BeginModalFrame(ctx, desc, &panel, &escape, theme)) return;
		const float x = panel.X + 16, y = panel.Y + 40, width = std::max(0.0f, panel.W - 32);
		const float bottom = panel.Y + panel.H - ModalFooterHeight - ModalFooterPadding - 8;
		bool close = escape;
		if (preview || atlas)
		{
			const auto path = AssetPart(ui.Target);
			const auto index = Editor::AssetSearch::Current();
			const auto* file = index.Data ? index.Data->Find(path) : nullptr;
			const bool load = file && !index.Failed && (!ui.PreviewLoaded || ui.PreviewStamp != file->Stamp);
			// The browser also offers direct previews for unstarred files. Only
			// actions from the favorites list are bound to a saved identity.
			const bool missing = fromFavorites && (service.Missing(ui.Target)
				|| (load && !service.ValidateTarget(ui.Target)));
			LiteralLabel(ctx, { x, y, width, RowHeight }, ui.Target, theme.TextBright, theme.FontSizeBody);
			const WuiRect body { x, y + 28, width, std::max(0.0f, bottom - y - 28) };
			if (!file || index.Failed || missing)
			{
				ui.Inspection.reset();
				ui.PreviewLoaded = false;
				LiteralLabel(ctx, body, missing ? Wui::Tr("panel.content_browser.favorites.missing", "Missing favorite")
					: index.Pending ? Wui::Tr("panel.content_browser.favorites.indexing", "Indexing assets…")
					: Wui::Tr("panel.content_browser.favorites.unavailable", "Preview unavailable"), theme.TextMuted, theme.FontSizeBody);
			}
			else if (atlas)
			{
				const auto searchId = ControlId("browser.favorites.sprite.search");
				const auto queryBefore = ui.SpriteQuery;
				const auto label = Wui::Tr("panel.content_browser.favorites.sprite_search", "Search sprites");
				const TextFieldA11y a11y { label, label };
				TextField(ctx, searchId, { x, body.Y, width, RowHeight }, ui.SpriteQuery, theme, nullptr, &a11y);
				if (queryBefore != ui.SpriteQuery) ui.SpriteScroll = 0;
				if (ui.SpriteQuery.empty() && ctx.Focus() != searchId)
					LiteralLabel(ctx, { x + 8, body.Y, width - 16, RowHeight }, label, theme.TextMuted, theme.FontSizeSmall);
				const auto needle = LowerAscii(ui.SpriteQuery);
				std::vector<const Editor::AssetSearch::Slice*> matches;
				for (const auto& slice : file->Slices)
					if (needle.empty() || LowerAscii(slice.Name).find(needle) != std::string::npos) matches.push_back(&slice);
				const WuiRect list { x, body.Y + 28, width, std::max(0.0f, body.H - 28) };
				const float total = matches.size() * RowHeight;
				BeginScrollArea(ctx, list, total, ui.SpriteScroll, theme, ControlId("browser.favorites.sprite.list"));
				if (matches.empty())
					LiteralLabel(ctx, list, index.Pending ? Wui::Tr("panel.content_browser.favorites.indexing", "Indexing assets…")
						: Wui::Tr("panel.content_browser.favorites.no_sprites", "No matching sprites"), theme.TextMuted, theme.FontSizeBody);
				for (size_t i = 0; i < matches.size(); ++i)
				{
					const auto& slice = *matches[i];
					const float top = list.Y + i * RowHeight - ui.SpriteScroll;
					if (top + RowHeight <= list.Y || top >= list.Y + list.H) continue;
					const auto key = path + "#" + slice.Name;
					const bool starred = service.Contains(key);
					const auto tip = starred ? Wui::Tr("panel.content_browser.favorites.remove", "Remove from favorites")
						: Wui::Tr("panel.content_browser.favorites.add", "Add to favorites");
					if (FavoriteButton(ctx, ControlId("browser.star.sprite." + key),
						{ x, top, RowHeight, RowHeight }, starred, theme, tip + "\n" + key))
						FavoriteResult(service.Toggle(key, false));
					LiteralLabel(ctx, { x + 32, top, width - 32 - ScrollWidth, RowHeight },
						slice.Name, theme.Text, theme.FontSizeBody);
				}
				EndScrollArea(ctx);
				ScrollThumb(ctx, ControlId("browser.favorites.sprite.thumb"), list, total, ui.SpriteScroll, theme);
			}
			else
			{
				if (load)
				{
					ui.Inspection.reset();
					ui.PreviewStamp = file->Stamp;
					ui.PreviewLoaded = true;
					try
					{
						ui.Inspection = Editor::InspectImageAsset(*file, SpritePart(ui.Target));
						if (!ui.Inspection) ui.Inspection = Editor::InspectMediaAsset(*file);
						if (!ui.Inspection) ui.Inspection = Editor::InspectSceneAsset(*file);
					}
					catch (const std::exception& error)
					{
						WLD_CORE_WARN("[browser] preview failed for {0}: {1}", ui.Target, error.what());
					}
				}
				ClipScope clip(ctx, body);
				if (ui.Inspection)
					ui.Inspection->Draw(ctx, ControlId("browser.favorites.inspection"), body, theme);
				else
				{
					const float side = std::max(0.0f, std::min(width, body.H - RowHeight));
					Editor::AssetThumbnailRenderer::DrawThumbnail(ctx, { x + (width - side) / 2, body.Y, side, side },
						path, AssetThumbnailCache::DetectCategory(path), theme);
					LiteralLabel(ctx, { x, bottom - RowHeight, width, RowHeight }, file->Extension + " · " +
						FormatBytes(static_cast<size_t>(file->Size)), theme.TextMuted, theme.FontSizeSmall);
				}
			}
			const ModalButtonDesc button { Wui::Tr("panel.content_browser.favorites.close", "Close"), ControlId("browser.favorites.close") };
			close |= ModalButtons(ctx, panel, &button, 1, theme) == 0;
		}
		else
		{
			bool submitted = false;
			std::vector<std::string> missing;
			if (cleanup)
			{
				for (const auto& entry : service.Entries())
					if (service.Missing(entry.Key)) missing.push_back(entry.Key);
				LiteralLabel(ctx, { x, y, width, RowHeight },
					Wui::TrFormat("panel.content_browser.favorites.confirm_cleanup", "Remove {count} missing favorites?",
						{ { "count", std::to_string(missing.size()) } }), theme.Text, theme.FontSizeBody);
				LiteralLabel(ctx, { x, y + RowHeight, width, RowHeight },
					Wui::Tr("panel.content_browser.favorites.keep_files", "Files and folders will be kept."), theme.TextMuted, theme.FontSizeSmall);
			}
			else
			{
				const auto label = relink ? Wui::Tr("panel.content_browser.favorites.replacement", "Replacement logical path (optional #sprite)")
					: Wui::Tr("panel.content_browser.favorites.group_name", "Group name");
				const auto fieldId = ControlId("browser.favorites.draft");
				const TextFieldA11y a11y { label, label };
				LiteralLabel(ctx, { x, y, width, RowHeight }, label, theme.Text, theme.FontSizeBody);
				if (ui.FocusDraft)
				{
					ctx.SetFocus(fieldId);
					ui.FocusDraft = false;
				}
				const auto before = ui.Draft;
				submitted = TextField(ctx, fieldId, { x, y + RowHeight, width, 28 }, ui.Draft, theme, nullptr, &a11y);
				if (before != ui.Draft) ui.Error.clear();
				if (ctx.Focus() == fieldId) ctx.SetTextInputActive(true, true);
			}
			if (!ui.Error.empty())
				LiteralLabel(ctx, { x, y + 56, width, RowHeight }, ui.Error, theme.Danger, theme.FontSizeSmall);
			else if (relink)
				LiteralLabel(ctx, { x, y + 56, width, RowHeight }, ui.Target, theme.TextMuted, theme.FontSizeSmall);
			const bool canApply = cleanup ? !missing.empty() : ui.Draft.find_first_not_of(" \t\r\n") != std::string::npos;
			const auto result = ModalFooter(ctx, panel, cleanup ? Wui::Tr("panel.content_browser.favorites.clean", "Remove")
				: Wui::Tr("panel.content_browser.favorites.apply", "Apply"), Wui::Tr("panel.content_browser.favorites.cancel", "Cancel"),
				ControlId("browser.favorites.apply"), ControlId("browser.favorites.cancel"), canApply, theme);
			if (result == ModalResult::Cancel) close = true;
			else if (!close && canApply && (submitted || result == ModalResult::Confirm))
			{
				if (cleanup) close = service.RemoveMany(missing);
				else if (relink) close = service.Relink(ui.Target, ui.Draft);
				else if (ui.Dialog == FavoriteDialog::RenameGroup) close = service.RenameGroup(ui.Target, ui.Draft);
				else
				{
					const auto group = service.CreateGroup(ui.Draft);
					close = !group.empty();
					if (close)
					{
						ui.Expanded = true;
						ui.Flat = false;
						ui.Scroll = (service.Entries().size() + service.Groups().size() + 2) * RowHeight;
						SaveState();
					}
				}
				if (!close)
				{
					ui.Error = service.Error();
					ui.FocusDraft = true;
				}
			}
		}
		EndModalFrame(ctx);
		if (close)
		{
			ui.Dialog = FavoriteDialog::None;
			ui.Inspection.reset();
			ctx.ClearModal();
		}
	}
}
