#pragma once


#include "World/WUI/WuiWidgets.h"

#include <functional>
#include <string>
#include <vector>

namespace World::Wui
{
	WLD_API void PanelBackground(WuiContext& ctx, const WuiRect& rect, const WuiColor& color, float radius = 0.0f);
	WLD_API void BarSurface(WuiContext& ctx, const WuiRect& rect, const WuiColor& fill, const WuiColor& border);
	WLD_API bool HoverRow(WuiContext& ctx, const WuiRect& rect, bool hovered, bool selected, const WuiTheme& theme,
		float radius = 3.0f);
	WLD_API void HighlightOutline(WuiContext& ctx, const WuiRect& rect, const WuiColor& color, float radius = 2.0f,
		float thickness = 2.0f);
	WLD_API void DropZoneOverlay(WuiContext& ctx, const WuiRect& rect, float alpha = 0.30f, float radius = 3.0f);
	WLD_API void SectionHeader(WuiContext& ctx, const WuiRect& rect, const std::string& title, const WuiColor& color,
		const WuiTheme& theme, float fontSize = 15.0f);


	WLD_API bool CollapsibleHeader(WuiContext& ctx, WuiId id, const WuiRect& rect, const std::string& title, bool& open,
		const WuiTheme& theme, const std::string& term = std::string(),
		const std::string& trailing = std::string(), const std::string& tooltip = std::string(),
		float fontSize = 14.0f);

	WLD_API bool TreeChevron(WuiContext& ctx, WuiId id, const WuiRect& rect, bool expanded,
		const WuiTheme& theme, const std::string& tooltip = std::string());


	WLD_API void Badge(WuiContext& ctx, const WuiRect& rect, const std::string& text, const WuiColor& fill,
		const WuiColor& textColor, const WuiTheme& theme, float fontSize = 0.0f, bool bold = true,
		float radius = -1.0f);

	WLD_API void Icon(WuiContext& ctx, const WuiRect& rect, uint64_t textureId, const WuiRect& uv,
		const WuiColor& tint, const WuiTheme& theme, float radius = 0.0f);

	//   ctx.Commands().push_back({ WuiDrawKind::ClipPush, rect }); … { WuiDrawKind::ClipPop }
	class ClipScope
	{
	public:
		ClipScope(WuiContext& ctx, const WuiRect& rect) : m_Context(&ctx)
		{
			ctx.Commands().push_back({ WuiDrawKind::ClipPush, rect });
			ctx.PushClipRect(rect);
		}

		~ClipScope()
		{
			if (m_Context == nullptr)
				return;
			m_Context->Commands().push_back({ WuiDrawKind::ClipPop });
			m_Context->PopClipRect();
		}

		ClipScope(const ClipScope&) = delete;
		ClipScope& operator=(const ClipScope&) = delete;
		ClipScope(ClipScope&&) = delete;
		ClipScope& operator=(ClipScope&&) = delete;

	private:
		WuiContext* m_Context = nullptr;
	};

	struct AttachTagResult
	{
		bool Hovered = false;
		bool CloseHovered = false;
		bool Clicked = false;
		bool CloseClicked = false;
		WuiRect Rect {};
		WuiRect CloseRect {};
	};

	WLD_API AttachTagResult AttachTag(WuiContext& ctx, const WuiRect& rect, const std::string& title, bool active,
		bool closable, const WuiTheme& theme, float fontSize = 13.0f);

	struct DockTab
	{
		WuiId Id = 0;
		std::string Title;
		bool Active = false;
	};

	// Feed each routed tab or close button every frame. Dragged remains latched
	// until release, even if the pointer returns to its original position.
	enum class DockMotion { Still, Dragged, Cancelled };
	WLD_API DockMotion TrackDockPress(WuiContext& ctx, const WuiTargetInput& target, int button = 0);

	struct DockTabBarResult
	{
		int Clicked = -1;
		int Closed = -1;
		int DragStart = -1;
		int Hovered = -1;
		bool BarHovered = false;
		int OverflowCount = 0;
		// Indexed by the original tabs. Hidden tabs, including popup rows, have no slot.
		std::vector<WuiRect> TabRects;
		glm::vec2 PressPosition {}; // Original pointer down for DragStart, in design units.
		WuiRect OverflowRect {};
	};
	static_assert(sizeof(DockTabBarResult) == 48 + sizeof(std::vector<WuiRect>)
		&& offsetof(DockTabBarResult, Clicked) == 0 && offsetof(DockTabBarResult, Closed) == 4
		&& offsetof(DockTabBarResult, DragStart) == 8 && offsetof(DockTabBarResult, Hovered) == 12
		&& offsetof(DockTabBarResult, BarHovered) == 16 && offsetof(DockTabBarResult, OverflowCount) == 20
		&& offsetof(DockTabBarResult, TabRects) == 24
		&& offsetof(DockTabBarResult, PressPosition) == 24 + sizeof(std::vector<WuiRect>)
		&& offsetof(DockTabBarResult, OverflowRect) == 32 + sizeof(std::vector<WuiRect>));

	WLD_API DockTabBarResult DockTabBar(WuiContext& ctx, const WuiRect& area, const std::vector<DockTab>& tabs,
		const WuiTheme& theme, float tabHeight = 24.0f, float maxTabWidth = 150.0f, float minTabWidth = 68.0f);

	struct SplitterResult
	{
		bool Hovered = false;
		bool Active = false;
		float Position = 0.0f;
	};

	WLD_API SplitterResult Splitter(WuiContext& ctx, const WuiRect& area, bool row, const WuiTheme& theme,
		bool dragging, float thickness = 4.0f);

	WLD_API WuiRect Toolbar(WuiContext& ctx, const WuiRect& area, const WuiTheme& theme,
		float rounding = 6.0f, float alpha = 0.85f);
	WLD_API bool ToolbarIconButton(WuiContext& ctx, WuiId id, const WuiRect& rect, uint64_t textureId,
		const WuiRect& uv, const std::string& fallbackLabel, const WuiTheme& theme, bool enabled = true);
	WLD_API void ToolbarSeparator(WuiContext& ctx, const WuiRect& rect, const WuiTheme& theme);
	WLD_API bool DropdownButton(WuiContext& ctx, WuiId id, const WuiRect& rect,
		const std::string& label, const WuiTheme& theme, bool open = false, float fontSize = 12.0f);
	WLD_API float DropdownButtonWidth(const WuiContext& ctx, const std::string& label,
		float fontSize = 12.0f, float minWidth = 0.0f);

	WLD_API bool BeginAutoPopup(WuiContext& ctx, WuiId id, const glm::vec2& originPos, float minWidth,
		WuiRect* panel, const WuiTheme& theme, float padding = 4.0f, float estimatedHeight = 40.0f);
	WLD_API WuiRect EndAutoPopup(WuiContext& ctx, WuiId id, const WuiTheme& theme,
		bool closeOnOutsideClick = true, const WuiRect* extraIgnoreRect = nullptr);
	WLD_API WuiRect AutoPopupNextRow(WuiContext& ctx, float height = 22.0f, float spacing = 0.0f);
	WLD_API void AutoPopupAdvance(WuiContext& ctx, float deltaY);
	WLD_API void AutoPopupSeparator(WuiContext& ctx, const WuiTheme& theme, float height = 7.0f);

	// MenuSurface paints only. The owner supplies its overlay, hit barrier and dismissal policy.
	WLD_API void MenuSurface(WuiContext& ctx, const WuiRect& rect, const WuiTheme& theme);
	WLD_API bool MenuCommand(WuiContext& ctx, WuiId id, const WuiRect& rect, const std::string& label,
		const WuiTheme& theme, const std::string& icon = {}, const std::string& shortcut = {},
		bool enabled = true, bool danger = false);
	// Display an asset name verbatim, with middle ellipsis and a full-name hover hint.
	WLD_API void LiteralLabel(WuiContext& ctx, const WuiRect& rect, const std::string& text,
		const WuiColor& color, float fontSize);
	WLD_API bool FavoriteButton(WuiContext& ctx, WuiId id, const WuiRect& rect, bool favorite,
		const WuiTheme& theme, const std::string& tooltip, bool enabled = true);

	WLD_API bool BeginContextMenu(WuiContext& ctx, WuiId id, const glm::vec2& pinnedPos, float width,
		size_t itemCount, WuiRect* panel, const WuiTheme& theme);
	WLD_API void EndContextMenu(WuiContext& ctx, WuiId id, const WuiRect& panel, const WuiTheme& theme);
	WLD_API WuiRect ContextMenuNextItem(WuiContext& ctx, float height = 22.0f);
	WLD_API bool ContextMenuItem(WuiContext& ctx, WuiId id, const WuiRect& rect, const std::string& label,
		const WuiTheme& theme, bool enabled = true);
	WLD_API bool ContextMenuToggleItem(WuiContext& ctx, WuiId id, const WuiRect& rect, const std::string& label,
		bool checked, const WuiTheme& theme, bool enabled = true);
	WLD_API void ContextMenuSeparator(WuiContext& ctx, const WuiRect& rect, const WuiTheme& theme);

	WLD_API int Breadcrumb(WuiContext& ctx, const WuiRect& area, const std::string& path, const WuiTheme& theme,
		WuiId id = 0);

	WLD_API bool SearchField(WuiContext& ctx, WuiId id, const WuiRect& rect, std::string& buffer,
		const std::string& placeholder, const WuiTheme& theme);

	struct ListViewItem
	{
		WuiId Id = 0;
		std::string Label;
		std::string SubLabel;
		uint64_t Icon = 0;
		WuiRect Uv { 0, 0, 1, 1 };
		bool Selected = false;
		bool Disabled = false;
	};

	struct ListViewResult
	{
		int Clicked = -1;
		int DoubleClicked = -1;
		int ContextClicked = -1;
		int Hovered = -1;
		std::vector<WuiRect> ItemRects;
		int KeyMoveTo = -1;
		int KeyActivate = -1;
	};

	WLD_API ListViewResult ListView(WuiContext& ctx, const WuiRect& area, const std::vector<ListViewItem>& items,
		float rowHeight, float& scrollY, const WuiTheme& theme, WuiId id = 0);

	struct GridViewItem
	{
		WuiId Id = 0;
		std::string Label;
		uint64_t Icon = 0;
		WuiRect Uv { 0, 0, 1, 1 };
		bool Selected = false;
		bool Disabled = false;
	};

	struct GridViewResult
	{
		int Clicked = -1;
		int DoubleClicked = -1;
		int ContextClicked = -1;
		int Hovered = -1;
		std::vector<WuiRect> ItemRects;
	};

	WLD_API GridViewResult GridView(WuiContext& ctx, const WuiRect& area, const std::vector<GridViewItem>& items,
		float cellWidth, float cellHeight, float& scrollY, const WuiTheme& theme);

	struct TreeViewItem
	{
		WuiId Id = 0;
		std::string Label;
		int Depth = 0;
		bool HasChildren = false;
		bool Expanded = false;
		bool Selected = false;
		bool Disabled = false;
	};

	struct TreeViewResult
	{
		std::vector<WuiRect> ItemRects;
		std::vector<WuiRect> ArrowRects;
		int ClickedArrow = -1;
		int Clicked = -1;
		int DoubleClicked = -1;
		int ContextClicked = -1;
		int KeyActivate = -1;
		int KeyToggleExpand = -1;
		int KeyMoveTo = -1;
	};

	WLD_API TreeViewResult TreeView(WuiContext& ctx, const WuiRect& area, const std::vector<TreeViewItem>& items,
		float rowHeight, float& scrollY, const WuiTheme& theme, WuiId id = 0);

	WLD_API WuiRect AxisGizmo(WuiContext& ctx, const WuiRect& viewport, const glm::vec3& viewRight,
		const glm::vec3& viewUp, float size = 48.0f);
}
