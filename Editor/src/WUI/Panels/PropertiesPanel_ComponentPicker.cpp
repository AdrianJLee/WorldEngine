#include "PropertiesPanel_Internal.h"
#include "WUI/Panels/DeformableInspector.inl"

namespace World
{

using namespace PropertiesPanelDetail;


void PropertiesPanel::DrawAddComponentPicker(Wui::WuiContext& ctx, Entity entity, Scene* scene, Schema::SchemaRegistry& schemas){
		const Wui::WuiTheme& theme = m_Host.Theme();
		const Wui::WuiId addModal = Wui::HashId("prop.add.modal");
		const Wui::WuiId searchId = Wui::HashId("prop.add.search");
		const Wui::WuiId listId = Wui::HashId("prop.add.list");
		const bool justOpened = ctx.Frame() == m_AddOpenedFrame;

		std::vector<const Schema::TypeSchema*> candidates;
		for (const Schema::TypeSchema* schema : schemas.List(Schema::TypeCategory::Component))
			if (schema && schema->Storage && !entity.HasComponent(schema->Storage->ComponentId)
				&& (schema->Id.Name != "World::DeformableComponent" || DeformableAuthoring::CanAttach(entity)))
				candidates.push_back(schema);

		const auto buildRows = [&](const std::string& filter)
		{
			const std::string needle = LowerAscii(filter);
			std::vector<const Schema::TypeSchema*> matched;
			for (const Schema::TypeSchema* schema : candidates)
				if (MatchesComponentFilter(*schema, needle))
					matched.push_back(schema);

			const auto makeItem = [](const Schema::TypeSchema& schema)
			{
				const Wui::LocalizedLabel label = SchemaComponentLabel(schema);
				PickerRow row;
				row.Text = label.Text;
				row.Term = label.Term;
				row.Doc = ComponentDocLabel(schema);
				row.Category = CategoryLabel(schema.CategoryPath);
				row.NodeId = "prop.add." + schema.DisplayName;
				row.Schema = &schema;
				return row;
			};
			const auto makeHeader = [](std::string text, std::string nodeId)
			{
				PickerRow row;
				row.Header = true;
				row.Text = std::move(text);
				row.NodeId = std::move(nodeId);
				return row;
			};
			const auto byName = [](const Schema::TypeSchema* left, const Schema::TypeSchema* right)
			{
				const std::string leftName = LowerAscii(SchemaComponentLabel(*left).Text);
				const std::string rightName = LowerAscii(SchemaComponentLabel(*right).Text);
				if (leftName != rightName)
					return leftName < rightName;
				return left->DisplayName < right->DisplayName;
			};
			std::vector<const Schema::TypeSchema*> visible;
			for (const Schema::TypeSchema* schema : matched)
				if (m_AddCategoryAll || schema->CategoryPath == m_AddCategoryFilter)
					visible.push_back(schema);
			matched = std::move(visible);

			std::vector<PickerRow> rows;
			std::vector<bool> used(matched.size(), false);

			std::vector<PickerRow> recentRows;
			for (const std::string& recentName : m_RecentComponents)
			{
				if (recentRows.size() >= kPickerRecentMax)
					break;
				for (size_t i = 0; i < matched.size(); ++i)
				{
					if (used[i] || SchemaTypeKeyName(*matched[i]) != recentName)
						continue;
					used[i] = true;
					recentRows.push_back(makeItem(*matched[i]));
					break;
				}
			}
			if (!recentRows.empty())
			{
				rows.push_back(makeHeader(Wui::Tr("panel.properties.add.recent", "Recently Used"),
					"prop.add.group.recent"));
				rows.insert(rows.end(), recentRows.begin(), recentRows.end());
			}

			std::map<std::string, std::vector<const Schema::TypeSchema*>> groups;
			std::vector<const Schema::TypeSchema*> uncategorized;
			for (size_t i = 0; i < matched.size(); ++i)
			{
				if (used[i])
					continue;
				if (matched[i]->CategoryPath.empty())
					uncategorized.push_back(matched[i]);
				else
					groups[matched[i]->CategoryPath].push_back(matched[i]);
			}
			for (auto& [category, items] : groups)
			{
				std::stable_sort(items.begin(), items.end(), byName);
				rows.push_back(makeHeader(CategoryLabel(category),
					"prop.add.group." + CategoryKeyName(category)));
				for (const Schema::TypeSchema* schema : items)
					rows.push_back(makeItem(*schema));
			}
			if (!uncategorized.empty())
			{
				std::stable_sort(uncategorized.begin(), uncategorized.end(), byName);
				rows.push_back(makeHeader(Wui::Tr("panel.properties.add.uncategorized", "Uncategorized"),
					"prop.add.group.uncategorized"));
				for (const Schema::TypeSchema* schema : uncategorized)
					rows.push_back(makeItem(*schema));
			}
			return rows;
		};
		const auto heightOf = [](const std::vector<PickerRow>& rows)
		{
			float height = 0.0f;
			for (const PickerRow& row : rows)
				height += row.Header ? kPickerGroupHeader : kPickerRow;
			return height;
		};

		Wui::ModalFrameDesc frameDesc;
		frameDesc.Id = addModal;
		frameDesc.Title = Wui::Tr("panel.properties.add_component", "Add Component");
		frameDesc.Size = { 560.0f, 520.0f };
		Wui::WuiRect frame;
		bool escapePressed = false;
		if (!Wui::BeginModalFrame(ctx, frameDesc, &frame, &escapePressed, theme))
			return;
		// Stable layout prevents component picker window resizing abruptly during filtering.
		const float listTop = frame.Y + 82.0f;
		const float listBottom = frame.Y + frame.H - Wui::ModalFooterHeight - 18.0f;
		const float listHeight = std::max(60.0f, listBottom - listTop);
		const Wui::WuiRect searchRect { frame.X + 16.0f, frame.Y + 48.0f, frame.W - 32.0f, 24.0f };
		const float sidebarWidth = 168.0f;
		const Wui::WuiRect sidebarRect { frame.X + 16.0f, listTop, sidebarWidth, listHeight };
		const Wui::WuiRect listRect { sidebarRect.X + sidebarWidth + 10.0f, listTop,
			frame.W - 32.0f - sidebarWidth - 10.0f, listHeight };

		// The two tracks have different insets and minimum thumb sizes. Route
		// each track as one scrollbar, keeping its existing paint and grab offset.
		const auto handleScrollbar = [&](Wui::WuiId id, const Wui::WuiRect& track, const Wui::WuiRect& thumb,
			float fraction, float maxScroll, float& scroll, bool& dragging, float& grabOffset)
		{
			const auto gesture = ctx.RouteDragTarget(id, track, "scrollbar");
			RegisterNode(id, "scrollbar", track, Wui::Tr("panel.properties.add.scroll", "Scroll"),
				std::to_string(static_cast<int>(fraction * 100.0f + 0.5f)) + "%", true);
			const float travel = std::max(1.0f, track.H - thumb.H);
			const auto scrollTo = [&](float y, float offset) {
				scroll = std::clamp((y - offset - track.Y) / travel * maxScroll, 0.0f, maxScroll);
			};
			if (gesture.Pressed && !gesture.Cancelled)
			{
				dragging = thumb.Contains(gesture.PressPosition);
				if (dragging)
					grabOffset = gesture.PressPosition.y - thumb.Y;
				else
					scrollTo(gesture.PressPosition.y, thumb.H * 0.5f);
			}
			if (dragging && !gesture.Cancelled && (gesture.Held || gesture.Released))
				scrollTo(gesture.Released ? gesture.ReleasePosition.y : ctx.Input().MousePos.y, grabOffset);
			if (!gesture.Held || gesture.Cancelled)
				dragging = false;
		};

		Wui::TextFieldA11y a11y;
		a11y.Label = Wui::Tr("panel.properties.add_component", "Add Component");
		a11y.Placeholder = Wui::Tr("panel.properties.add.search_hint", "Search components…");
		const bool searchFocused = ctx.Focus() == searchId;
		bool searchCancelled = false;
		Wui::TextField(ctx, searchId, searchRect, m_AddSearch, theme, &searchCancelled, &a11y);
		if (m_AddSearch.empty())
			Wui::Label(ctx, { searchRect.X + 8.0f, searchRect.Y + 5.0f }, a11y.Placeholder,
				theme.TextDisabled, 12.0f);
		if (m_AddSearchLast != m_AddSearch)
		{
			m_AddSearchLast = m_AddSearch;
			m_AddHighlight = -1;
		}

		{
			std::map<std::string, int> counts;
			int total = 0;
			for (const Schema::TypeSchema* schema : candidates)
			{
				if (!MatchesComponentFilter(*schema, LowerAscii(m_AddSearch)))
					continue;
				++counts[schema->CategoryPath];
				++total;
			}

			Wui::PanelBackground(ctx, sidebarRect, theme.ContentBg, 4.0f);

			const int totalCategoryItems = 1 + static_cast<int>(counts.size());
			const float totalSidebarHeight = static_cast<float>(totalCategoryItems) * kPickerCategoryRow + 8.0f;
			const float maxCategoryScroll = std::max(0.0f, totalSidebarHeight - sidebarRect.H);
			const bool hasCategoryScrollbar = maxCategoryScroll > 0.0f;

			if (ctx.IsHovered(sidebarRect) && ctx.Input().Wheel != 0.0f)
				m_AddCategoryScroll -= ctx.Input().Wheel * 30.0f;
			m_AddCategoryScroll = std::clamp(m_AddCategoryScroll, 0.0f, maxCategoryScroll);

			const float trackW = kPickerCategoryScrollbarWidth;
			const Wui::WuiRect categoryScrollTrack {
				sidebarRect.X + sidebarRect.W - trackW - 2.0f,
				sidebarRect.Y + 2.0f,
				trackW,
				sidebarRect.H - 4.0f
			};
			const float itemWidth = sidebarRect.W - 8.0f - (hasCategoryScrollbar ? (trackW + 2.0f) : 0.0f);

			{
				Wui::ClipScope sidebarClip(ctx, sidebarRect);
				float itemY = sidebarRect.Y + 4.0f - m_AddCategoryScroll;

				const auto sidebarItem = [&](const std::string& id, const std::string& label,
					bool all, const std::string& filter, int count)
				{
					const Wui::WuiRect item { sidebarRect.X + 4.0f, itemY, itemWidth, kPickerCategoryRow };
					itemY += kPickerCategoryRow;

					if (item.Y + item.H < sidebarRect.Y || item.Y > sidebarRect.Y + sidebarRect.H)
						return;

					const bool selectedCategory = m_AddCategoryAll == all && m_AddCategoryFilter == filter;
					if (selectedCategory)
						Wui::PanelBackground(ctx, item, theme.ActiveBg, 3.0f);
					const std::string text = label + "  (" + std::to_string(count) + ")";
					if (Wui::MenuItem(ctx, Wui::HashId(id.c_str()), item, text, true, theme))
					{
						m_AddCategoryAll = all;
						m_AddCategoryFilter = filter;
						m_AddScroll = 0.0f;
						m_AddHighlight = -1;
					}
				};

				sidebarItem("prop.add.cat.all", Wui::Tr("panel.properties.add.all", "All"), true, std::string(), total);
				for (const auto& [category, count] : counts)
				{
					if (category.empty())
						continue;
					sidebarItem("prop.add.cat." + CategoryKeyName(category), CategoryLabel(category),
						false, category, count);
				}
				if (counts.count(std::string()) > 0)
				{
					sidebarItem("prop.add.cat.uncategorized",
						Wui::Tr("panel.properties.add.uncategorized", "Uncategorized"), false, std::string(),
						counts[std::string()]);
				}
			}

			if (hasCategoryScrollbar)
			{
				const float thumbLength = std::clamp(categoryScrollTrack.H * categoryScrollTrack.H / std::max(1.0f, totalSidebarHeight),
					20.0f, categoryScrollTrack.H);
				const float travel = std::max(0.0f, categoryScrollTrack.H - thumbLength);
				const float fraction = maxCategoryScroll > 0.0f ? std::clamp(m_AddCategoryScroll / maxCategoryScroll, 0.0f, 1.0f) : 0.0f;
				const Wui::WuiRect thumb {
					categoryScrollTrack.X,
					categoryScrollTrack.Y + travel * fraction,
					categoryScrollTrack.W,
					thumbLength
				};

				Wui::PanelBackground(ctx, categoryScrollTrack, theme.PanelHeader, 2.0f);
				Wui::PanelBackground(ctx, thumb,
					(m_AddCategoryThumbDragging || ctx.IsHovered(thumb)) ? theme.Accent : theme.ButtonHover, 2.0f);

				handleScrollbar(Wui::HashId("prop.add.sidebar.scroll"), categoryScrollTrack, thumb, fraction,
					maxCategoryScroll, m_AddCategoryScroll, m_AddCategoryThumbDragging, m_AddCategoryThumbGrabOffset);
			}
			else
			{
				m_AddCategoryThumbDragging = false;
			}
		}

		const std::vector<PickerRow> rows = buildRows(m_AddSearch);
		const float rowsHeight = heightOf(rows);
		const Wui::WuiRect listClip { listRect.X, listRect.Y,
			std::max(80.0f, listRect.W - kScrollbarWidth - 4.0f), listRect.H };
		const Wui::WuiRect scrollTrack { listClip.X + listClip.W + 4.0f, listRect.Y, kScrollbarWidth, listRect.H };
		const float maxScroll = std::max(0.0f, rowsHeight - listClip.H);
		if (!ctx.IsHovered(sidebarRect) && !ctx.IsHovered(listClip) && ctx.IsHovered(frame) && ctx.Input().Wheel != 0.0f)
			m_AddScroll -= ctx.Input().Wheel * 40.0f;
		if (std::getenv("WLD_TRACE_UI") && ctx.Input().Wheel != 0.0f)
			WLD_CORE_INFO("[ui] picker wheel {0} at ({1},{2}) listHover={3} frameHover={4} frame=({5},{6},{7},{8}) scroll={9} max={10}",
				ctx.Input().Wheel, static_cast<int>(ctx.Input().MousePos.x), static_cast<int>(ctx.Input().MousePos.y),
				ctx.IsHovered(listClip) ? 1 : 0, ctx.IsHovered(frame) ? 1 : 0,
				static_cast<int>(frame.X), static_cast<int>(frame.Y), static_cast<int>(frame.W), static_cast<int>(frame.H),
				m_AddScroll, maxScroll);

		int itemCount = 0;
		for (const PickerRow& row : rows)
			if (!row.Header)
				++itemCount;
		if (m_AddHighlight >= itemCount)
			m_AddHighlight = itemCount - 1;
		bool highlightMoved = false;
		if (itemCount > 0 && ctx.WasKeyTriggered(KeyCodes::Down))
		{
			m_AddHighlight = m_AddHighlight < 0 ? 0 : std::min(itemCount - 1, m_AddHighlight + 1);
			highlightMoved = true;
		}
		if (itemCount > 0 && ctx.WasKeyTriggered(KeyCodes::Up))
		{
			m_AddHighlight = m_AddHighlight < 0 ? itemCount - 1 : std::max(0, m_AddHighlight - 1);
			highlightMoved = true;
		}

		const auto activate = [&](const Schema::TypeSchema& schema)
		{
			if (!m_AddOpen) return;
			const uint32_t componentId = schema.Storage->ComponentId;
			const entt::entity handle = entity;
			if (schema.Id.Name == "World::DeformableComponent")
			{
				if (!DeformableAuthoring::Attach(m_Host, entity)) return;
			}
			else if (scene->DeferStructuralChange([handle, componentId](Scene& target)
			{
				Entity added(&target, handle);
				if (added.IsValid() && added.CanAddComponent(componentId))
					added.AddComponent(componentId);
			}))
			{
				if (componentId == entt::type_id<NetworkIdentityComponent>().hash()
					&& entity.HasComponent<NetworkIdentityComponent>())
					RecordNetworkChange(entity, nullptr, &entity.GetComponent<NetworkIdentityComponent>());
				m_Host.MarkDocumentDirty();
			}
			TouchRecent(SchemaTypeKeyName(schema));
			const bool defaultOpen = false;
			ctx.Persist<bool>(Wui::HashId(("prop.open." + schema.DisplayName).c_str()), defaultOpen) = true;
			m_RevealSection = schema.DisplayName;
			m_RevealFrames = kPickerRevealFrames;
			CloseAddComponentPicker(ctx);
			ctx.RecordOp("properties", "add-component", schema.DisplayName, SchemaTypeKeyName(schema));
		};

		Wui::BeginScrollArea(ctx, listClip, rowsHeight, m_AddScroll, theme);
		float rowY = listClip.Y - m_AddScroll;
		int itemIndex = -1;
		float highlightTop = 0.0f;
		float highlightHeight = 0.0f;
		for (const PickerRow& row : rows)
		{
			const float rowHeight = row.Header ? kPickerGroupHeader : kPickerRow;
			const Wui::WuiRect item { listClip.X, rowY, listClip.W, rowHeight };
			rowY += rowHeight;
			// Keyboard navigation and the footer enumerate all component rows,
			// including those scrolled out of the clip.
			if (!row.Header) ++itemIndex;
			const bool highlighted = !row.Header && itemIndex == m_AddHighlight;
			if (highlighted)
			{
				highlightTop = item.Y;
				highlightHeight = item.H;
			}
			if (!ctx.ClipAllows(item))
				continue;
			if (row.Header)
			{
				Wui::Label(ctx, { item.X + 6.0f, item.Y + 4.0f }, row.Text, theme.TextMuted, 12.0f);
				RegisterNode(Wui::HashId(row.NodeId.c_str()), "text", item, row.Text, std::string(), false);
				continue;
			}
			const bool hovered = ctx.IsHovered(item);
			if (highlighted || hovered)
				Wui::PanelBackground(ctx, item, highlighted ? theme.ActiveBg : theme.ButtonHover, 2.0f);
			const float categoryWidth = ctx.MeasureTextWidth(row.Category, 12.0f);
			const bool showCategory = categoryWidth <= item.W * 0.45f;
			const float nameBudget = std::max(40.0f, item.W - 16.0f - (showCategory ? categoryWidth : 0.0f) - 8.0f);
			Wui::LabelWithTerm(ctx, { item.X + 8.0f, item.Y + 4.0f }, row.Text, row.Term, theme.Text,
				14.0f, theme, nameBudget);
			if (showCategory)
				Wui::Label(ctx, { item.X + item.W - 6.0f - categoryWidth, item.Y + 5.0f }, row.Category,
					theme.TextMuted, 12.0f);
			if (!row.Doc.empty())
			{
				Wui::LabelWithTerm(ctx, { item.X + 8.0f, item.Y + 23.0f }, row.Doc, std::string(),
					theme.TextDisabled, theme.FontSizeCaption, theme, item.W - 16.0f);
				Wui::Tooltip(ctx, item, row.Doc);
			}
			const Wui::LocalizedLabel label = SchemaComponentLabel(*row.Schema);
			RegisterNode(Wui::HashId(row.NodeId.c_str()), "menu-item", item, TermText(label),
				row.Category, true, row.Doc);
			if (hovered)
				ctx.SetCursor(Wui::WuiCursor::Hand);
			const auto hit = ctx.RouteDragTarget(Wui::HashId(row.NodeId.c_str()), item, "menu-item",
				true, row.Schema->Storage->ComponentId);
			if (!justOpened && hit.Pressed)
				m_AddHighlight = itemIndex;
			if (!justOpened && hit.Activated && hit.DoubleClicked)
			{
				activate(*row.Schema);
				break;
			}
		}
		Wui::EndScrollArea(ctx);

		if (highlightMoved && m_AddHighlight >= 0 && highlightHeight > 0.0f)
		{
			const float top = highlightTop - listClip.Y;
			if (top < 0.0f)
				m_AddScroll = std::max(0.0f, m_AddScroll + top);
			else if (top + highlightHeight > listClip.H)
				m_AddScroll = std::min(maxScroll, m_AddScroll + top + highlightHeight - listClip.H);
		}
		if (rows.empty())
		{
			const std::string empty = Wui::Tr("panel.properties.add.empty", "No matching components");
			Wui::Label(ctx, { listClip.X + 8.0f, listClip.Y + 8.0f }, empty, theme.TextMuted, 13.0f);
			RegisterNode(Wui::HashId("prop.add.empty"), "text", listClip, empty, std::string(), false);
		}

		if (maxScroll > 0.0f)
		{
			const float thumbLength = std::clamp(listClip.H * listClip.H / std::max(1.0f, rowsHeight),
				28.0f, std::max(28.0f, listClip.H));
			const float travel = std::max(0.0f, listClip.H - thumbLength);
			const float fraction = maxScroll > 0.0f ? std::clamp(m_AddScroll / maxScroll, 0.0f, 1.0f) : 0.0f;
			const Wui::WuiRect thumb { scrollTrack.X + 2.0f, scrollTrack.Y + travel * fraction,
				scrollTrack.W - 4.0f, thumbLength };
			Wui::PanelBackground(ctx, scrollTrack, theme.PanelHeader, 3.0f);
			Wui::PanelBackground(ctx, thumb,
				(m_AddThumbDragging || ctx.IsHovered(thumb)) ? theme.Accent : theme.ButtonHover, 3.0f);
			handleScrollbar(Wui::HashId("prop.add.scroll"), scrollTrack, thumb, fraction,
				maxScroll, m_AddScroll, m_AddThumbDragging, m_AddThumbGrabOffset);
		}
		else
			m_AddThumbDragging = false;

		if (itemCount > 0 && !justOpened && (searchFocused || m_AddListFocus)
			&& ctx.WasKeyPressed(KeyCodes::Enter))
		{
			const int wanted = m_AddHighlight >= 0 ? m_AddHighlight : 0;
			int current = 0;
			for (const PickerRow& row : rows)
			{
				if (row.Header)
					continue;
				if (current++ == wanted)
				{
					activate(*row.Schema);
					break;
				}
			}
		}

		if (ctx.WasKeyPressed(KeyCodes::Tab))
		{
			m_AddListFocus = !m_AddListFocus;
			ctx.SetFocus(m_AddListFocus ? listId : searchId);
			if (m_AddListFocus && m_AddHighlight < 0 && itemCount > 0)
				m_AddHighlight = 0;
		}
		ctx.RegisterFocusable(listId, listRect);

		bool canAdd = m_AddHighlight >= 0 && m_AddHighlight < itemCount;
		const Wui::ModalButtonDesc footerButtons[2] = {
			{ Wui::Tr("panel.properties.add.cancel", "Cancel"), Wui::HashId("prop.add.cancel"), true },
			{ Wui::Tr("panel.properties.add.confirm", "Add"), Wui::HashId("prop.add.confirm"), canAdd },
		};
		const int footerClicked = Wui::ModalButtons(ctx, frame, footerButtons, 2, theme);
		if (footerClicked == 1 && canAdd)
		{
			int current = 0;
			for (const PickerRow& row : rows)
			{
				if (row.Header)
					continue;
				if (current++ == m_AddHighlight)
				{
					activate(*row.Schema);
					break;
				}
			}
		}
		else if (footerClicked == 0)
			CloseAddComponentPicker(ctx);

		if (m_AddOpen && searchCancelled)
		{
			if (!m_AddSearch.empty())
			{
				m_AddSearch.clear();
				ctx.SetFocus(searchId);
			}
			else
				CloseAddComponentPicker(ctx);
		}
		else if (m_AddOpen && escapePressed)
			CloseAddComponentPicker(ctx);
		Wui::EndModalFrame(ctx);
		if (!m_AddOpen)
		{
			m_AddSearch.clear();
			m_AddSearchLast.clear();
			m_AddHighlight = -1;
			m_AddListFocus = false;
			m_AddScroll = 0.0f;
			m_AddThumbDragging = false;
			m_AddThumbGrabOffset = 0.0f;
			m_AddCategoryScroll = 0.0f;
			m_AddCategoryThumbDragging = false;
			m_AddCategoryThumbGrabOffset = 0.0f;
		}
	}

}
