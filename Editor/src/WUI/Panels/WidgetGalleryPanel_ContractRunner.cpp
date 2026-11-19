#include "WidgetGalleryPanel_Internal.h"

#include <optional>

namespace World
{

using namespace WidgetGalleryPanelDetail;

namespace WidgetGalleryPanelDetail
{

uint64_t NowMs(){
			return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
				std::chrono::steady_clock::now().time_since_epoch()).count());
		}


std::string WallStamp(){
			const std::time_t now = std::time(nullptr);
			std::tm local {};
			localtime_s(&local, &now);
			char stamp[32] = {};
			std::strftime(stamp, sizeof(stamp), "%Y-%m-%dT%H:%M:%S", &local);
			return stamp;
		}


const char* RunPhaseName(int phase){
			switch (phase)
			{
			case kRunApproach: return "approach";
			case kRunClickSend: return "click-send";
			case kRunPressHold: return "press-hold";
			case kRunRelease: return "release";
			case kRunLeave: return "leave";
			case kRunFocusScan: return "focus-scan";
			case kRunKeyEnter: return "key-enter";
			case kRunKeySpace: return "key-space";
			case kRunDragMove: return "drag-move";
			case kRunTypeText: return "type-text";
			case kRunScroll: return "scroll";
			case kRunSettle: return "settle";
			default: return "idle";
			}
		}


uint64_t RunPhaseDurationMs(int phase){
			switch (phase)
			{
			case kRunApproach: return 600;
			case kRunClickSend: return 700;
			case kRunPressHold: return 1300;
			case kRunRelease: return 350;
			case kRunLeave: return 700;
			case kRunFocusScan: return 15000;
			case kRunKeyEnter: return 900;
			case kRunKeySpace: return 900;
			case kRunDragMove: return 700;
			case kRunTypeText: return 700;
			case kRunScroll: return 500;
			case kRunSettle: return 250;
			default: return 200;
			}
		}


std::string RunPhaseNote(int phase, const std::string& kind){
			switch (phase)
			{
			case kRunApproach:
				return "Move the mouse to the target center (hover, no buttons)";
			case kRunClickSend:
				return "QueueClick";
			case kRunPressHold:
				return kind == "click"
					? ": MouseDown, pressed"
					: std::string("Press and hold (first frame is the press edge;") + kind + " evidence window)";
			case kRunRelease:
				return "Release (release edge; clickCompleted is verified this frame)";
			case kRunLeave:
				return "Move the mouse out of the target (default appearance; default probe capture window)";
			case kRunFocusScan:
				return "Tab";
			case kRunKeyEnter: return "Enter";
			case kRunKeySpace: return "Space";
			case kRunDragMove: return "Hold + move";
			case kRunTypeText: return "Inject text code points per frame (same TextInput path as real typing)";
			case kRunScroll: return "Inject wheel events per frame";
			case kRunSettle: return "Settle (no input; wait for a11y/state to stabilize)";
			default: return std::string();
			}
		}


int StartRunPhase(const std::string& kind){
			return kind == "key" ? kRunFocusScan : kRunApproach;
		}


int NextRunPhase(const std::string& kind, int phase){
			switch (phase)
			{
			case kRunApproach:
				if (kind == "hover") return kRunLeave;
				if (kind == "scroll") return kRunScroll;
				if (kind == "click") return kRunClickSend;
				return kRunPressHold;
			case kRunClickSend: return kRunPressHold;
			case kRunPressHold:
				if (kind == "drag") return kRunDragMove;
				if (kind == "click") return kRunSettle;
				return kRunRelease;
			case kRunDragMove: return kRunRelease;
			case kRunRelease:
				return kind == "type" ? kRunTypeText : kRunSettle;
			case kRunTypeText: return kRunSettle;
			case kRunLeave: return kRunFinished;
			case kRunScroll: return kRunSettle;
			case kRunKeyEnter: return kRunKeySpace;
			case kRunKeySpace: return kRunSettle;
			case kRunSettle: return kRunFinished;
			default: return kRunFinished;
			}
		}


const char* InteractionKindId(Wui::WuiInteractionKind kind){
			switch (kind)
			{
			case Wui::WuiInteractionKind::Hover: return "hover";
			case Wui::WuiInteractionKind::Click: return "click";
			case Wui::WuiInteractionKind::Drag: return "drag";
			case Wui::WuiInteractionKind::Type: return "type";
			case Wui::WuiInteractionKind::Scroll: return "scroll";
			default: return "key";
			}
		}


const char* InteractionExpectId(Wui::WuiInteractionExpect expect){
			switch (expect)
			{
			case Wui::WuiInteractionExpect::ValueChange: return "value-change";
			case Wui::WuiInteractionExpect::PixelChange: return "pixel-change";
			case Wui::WuiInteractionExpect::Event: return "event";
			default: return "state-change";
			}
		}


const char* InteractionPixelPhase(const std::string& kind){
			if (kind == "hover") return "approach";
			if (kind == "click" || kind == "drag") return "press-hold";
			if (kind == "type") return "type-text";
			if (kind == "scroll") return "scroll";
			if (kind == "key") return "key-enter";
			return "press-hold";
		}


Wui::WuiRect ResolveInteractionTarget(const std::string& targetId, const Wui::WuiRect& slot, const std::string& cachedId, const Wui::WuiRect& cachedRect){
			if (const Wui::WuiAccessNode* node =
				Wui::WuiAccessibility::Get().Find(Wui::HashId(targetId.c_str())))
			{
				if (node->Rect.W > 0.0f && node->Rect.H > 0.0f)
					return node->Rect;
			}
			if (!cachedId.empty() && cachedId == targetId && cachedRect.W > 0.0f
				&& cachedRect.H > 0.0f)
				return cachedRect;
			return slot;
		}


std::string AccessNodeValue(Wui::WuiId id){
			if (const Wui::WuiAccessNode* node = Wui::WuiAccessibility::Get().Find(id))
				return node->Value;
			return std::string();
		}


std::string PlayFocusName(Wui::WuiId id){
			if (id == 0)
				return std::string("none");
			if (const Wui::WuiAccessNode* node = Wui::WuiAccessibility::Get().Find(id))
				return (node->Label.empty() ? node->Kind : node->Label) + "#" + std::to_string(id);
			return "#" + std::to_string(id);
		}


bool PointInside(const Wui::WuiRect& rect, const glm::vec2& point){
			return point.x >= rect.X && point.x <= rect.X + rect.W
				&& point.y >= rect.Y && point.y <= rect.Y + rect.H;
		}


glm::vec2 LeavePoint(const Wui::WuiRect& target, const Wui::WuiRect& canvas){
			const glm::vec2 candidates[] = {
				{ canvas.X + 2.0f, canvas.Y + 2.0f },
				{ canvas.X + canvas.W - 2.0f, canvas.Y + canvas.H - 2.0f },
				{ canvas.X + 2.0f, canvas.Y + canvas.H - 2.0f },
				{ canvas.X + canvas.W - 2.0f, canvas.Y + 2.0f },
			};
			for (const glm::vec2& point : candidates)
				if (!PointInside(target, point))
					return point;
			return { canvas.X - 4.0f, canvas.Y - 4.0f };
		}

}

WidgetGalleryPanel::WbLayout WidgetGalleryPanel::ComputeLayout(const Wui::WuiRect& rect, const Wui::WuiTheme& theme){
		WbLayout layout;
		const float pad = theme.Pad > 0.0f ? theme.Pad : 8.0f;
		const float innerX = rect.X + pad;
		const float innerW = std::max(120.0f, rect.W - 2.0f * pad);
		float y = rect.Y + pad;

		layout.TopBar = { innerX, y, innerW, 26.0f };
		layout.TopBar.H = innerW < 900.0f ? 56.0f : 26.0f;
		y += layout.TopBar.H + 6.0f;
		layout.InfoBar = { innerX, y, innerW, 18.0f };
		y += 18.0f + 8.0f;

		const float actionH = 30.0f;
		layout.Actions = { innerX, rect.Y + rect.H - pad - actionH, innerW, actionH };
		layout.Body = { innerX, y, innerW, std::max(80.0f, layout.Actions.Y - 8.0f - y) };

		layout.Stacked = innerW < 900.0f;
		if (!layout.Stacked)
		{
			const float treeW = std::max(180.0f, innerW * 0.26f);
			const float propsW = std::max(240.0f, innerW * 0.30f);
			layout.Tree = { innerX, layout.Body.Y, treeW, layout.Body.H };
			const float canvasX = innerX + treeW + 10.0f;
			layout.Canvas = { canvasX, layout.Body.Y,
				std::max(180.0f, innerW - treeW - propsW - 20.0f), layout.Body.H };
			layout.Props = { layout.Canvas.X + layout.Canvas.W + 10.0f, layout.Body.Y, propsW,
				layout.Body.H };
		}
		else
		{
			const float treeH = std::clamp(layout.Body.H * 0.34f, 120.0f, 240.0f);
			const float canvasH = std::max(240.0f, layout.Body.H * 0.5f);
			const float propsH = std::max(220.0f, layout.Body.H * 0.6f);
			layout.Tree = { innerX, y, innerW, treeH };
			layout.Canvas = { innerX, y + treeH + 10.0f, innerW, canvasH };
			layout.Props = { innerX, y + treeH + 10.0f + canvasH + 10.0f, innerW, propsH };
		}
		return layout;
	}


void WidgetGalleryPanel::DrawTopBar(Wui::WuiContext& ctx, const WbLayout& layout, const Wui::WuiTheme& theme, float uiScale){
		const Wui::WuiRect bar = layout.TopBar;
		Wui::PanelBackground(ctx, bar, theme.PanelHeader, theme.Radius);
		const bool twoRows = bar.H > 40.0f;
		const float labelSize = 12.0f * FontScale(uiScale);

		float x = bar.X + 8.0f;
		float rowY = bar.Y + 2.0f;
		const float buttonH = twoRows ? 24.0f : bar.H - 4.0f;

		Wui::Label(ctx, { x, rowY + 5.0f }, Wui::Tr("workbench.global.density", "控件密度"),
			theme.TextMuted, labelSize);
		x += 60.0f;
		if (Wui::Button(ctx, Wui::HashId("wui.workbench.btn.density.comfortable"),
			{ x, rowY, 92.0f, buttonH },
			Wui::Tr("workbench.density.comfortable", "Comfortable"), theme))
		{
			m_DensityIndex = 0;
			ctx.RecordOp("gallery", "global", "Density", "comfortable");
		}
		x += 96.0f;
		if (Wui::Button(ctx, Wui::HashId("wui.workbench.btn.density.compact"),
			{ x, rowY, 74.0f, buttonH },
			Wui::Tr("workbench.density.compact", "Compact"), theme))
		{
			m_DensityIndex = 1;
			ctx.RecordOp("gallery", "global", "Density", "compact");
		}
		x += 82.0f;

		Wui::Label(ctx, { x, rowY + 5.0f }, Wui::Tr("workbench.global.scale", "界面缩放"),
			theme.TextMuted, labelSize);
		x += 58.0f;
		static const float kScales[3] = { 1.0f, 1.25f, 1.5f };
		static const char* kScaleLabels[3] = { "100%", "125%", "150%" };
		for (int index = 0; index < 3; ++index)
		{
			const std::string id = std::string("wui.workbench.btn.scale.") + std::to_string(index);
			if (Wui::Button(ctx, Wui::HashId(id.c_str()), { x, rowY, 56.0f, buttonH },
				kScaleLabels[index], theme))
			{
				m_UiScaleIndex = index;
				Editor::EditorPreferences::Get().SetUiScale(kScales[index]);
				Wui::SetUiScale(kScales[index]);
				ctx.RecordOp("gallery", "global", "UiScale", kScaleLabels[index]);
			}
			x += 60.0f;
		}
		x += 6.0f;
		if (twoRows)
		{
			x = bar.X + 8.0f;
			rowY = bar.Y + 30.0f;
		}

		m_LanguageOptions = { "en", "zh-CN" };
		Wui::Label(ctx, { x, rowY + 5.0f }, Wui::Tr("workbench.global.language", "界面语言"),
			theme.TextMuted, labelSize);
		x += 58.0f;
		const Wui::WuiId languageComboId = Wui::HashId("wui.workbench.btn.language");
		if (Wui::Combo(ctx, languageComboId, { x, rowY, 96.0f, buttonH },
			std::string(), m_LanguageOptions, m_LanguageIndex, theme))
		{
			m_LanguageIndex = std::clamp(m_LanguageIndex, 0,
				static_cast<int>(m_LanguageOptions.size()) - 1);
			const std::string language = m_LanguageOptions[static_cast<size_t>(m_LanguageIndex)];
			Editor::EditorPreferences::Get().SetLanguage(language);
			Wui::SetLanguage(language);
			ctx.RecordOp("gallery", "global", "Language", language);
		}
		if (ctx.IsPopupOpen(languageComboId))
			m_PopupOpenNow = true;
		x += 104.0f;

		if (Wui::Checkbox(ctx, Wui::HashId("wui.workbench.btn.longtext"),
			{ x, rowY, 132.0f, buttonH },
			Wui::Tr("workbench.global.long_text", "长文本压测"),
			m_LongText,
			theme))
		{
			ctx.RecordOp("gallery", "global", "LongText", m_LongText ? "on" : "off");
		}

		if (Wui::Button(ctx, Wui::HashId("wui.workbench.btn.reset"),
			{ bar.X + bar.W - 74.0f, rowY, 66.0f, buttonH },
			Wui::Tr("workbench.global.reset", "Reset"), theme))
		{
			const std::string id = m_SelectedId.empty() ? std::string("<first>") : m_SelectedId;
			m_PropertyValues.clear();
			InvalidatePropertyCache();
			m_ForceState = "default";
			m_LongText = false;
			m_Status = Wui::Tr("workbench.status.reset", "Reset: property overrides and forced state cleared");
			ctx.RecordOp("gallery", "global", "Reset", id);
		}
	}


void WidgetGalleryPanel::DrawInfoBar(Wui::WuiContext& ctx, const WbLayout& layout, const Wui::WuiTheme& theme, const Wui::WuiComponentDesc* desc, float uiScale){
		const float size = 12.0f * FontScale(uiScale);
		std::string left = Wui::Tr("workbench.info.registry", "组件登记表: ")
			+ std::to_string(Wui::WuiComponentRegistry::Count())
			+ Wui::Tr("workbench.info.count_unit", " 个组件");
		if (desc != nullptr)
			left += "  |  " + desc->Id;
		Wui::Label(ctx, { layout.InfoBar.X, layout.InfoBar.Y + 2.0f },
			ClipText(ctx, left, layout.InfoBar.W * 0.55f, size), theme.TextMuted, size);

		std::string right = Wui::Tr("workbench.info.last_action", "最近操作: ") + m_LastAction;
		if (m_PlayMode)
			right = Wui::Tr("workbench.info.play_prefix", "运行观测: ")
				+ (m_PlayObservationPrev.empty() ? PlayObservationText() : m_PlayObservationPrev);
		Wui::Label(ctx, { layout.InfoBar.X + layout.InfoBar.W * 0.56f, layout.InfoBar.Y + 2.0f },
			ClipText(ctx, right, layout.InfoBar.W * 0.44f, size), theme.TextMuted, size);
		RegisterWorkbenchNode(Wui::HashId(kInfoId), "text", layout.InfoBar, left,
			m_PlayMode ? right : m_LastAction, true, false);
	}


std::vector<const Wui::WuiComponentDesc*> WidgetGalleryPanel::FilteredComponents() const{
		const auto& all = Wui::WuiComponentRegistry::All();
		std::vector<const Wui::WuiComponentDesc*> visible;
		visible.reserve(all.size());
		for (const Wui::WuiComponentDesc& item : all)
		{
			if (!m_Search.empty())
			{
				std::string haystack = item.Id + " " + item.DisplayName + " " + item.Category;
				std::string needle = m_Search;
				std::transform(haystack.begin(), haystack.end(), haystack.begin(),
					[](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
				std::transform(needle.begin(), needle.end(), needle.begin(),
					[](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
				if (haystack.find(needle) == std::string::npos)
					continue;
			}
			visible.push_back(&item);
		}
		return visible;
	}


const Wui::WuiComponentDesc* WidgetGalleryPanel::ResolveSelection( const std::vector<const Wui::WuiComponentDesc*>& visible) const{
		for (const Wui::WuiComponentDesc* item : visible)
			if (item->Id == m_SelectedId)
				return item;
		return visible.empty() ? nullptr : visible.front();
	}


void WidgetGalleryPanel::SelectComponent(Wui::WuiContext& ctx, const Wui::WuiComponentDesc& desc, const char* how){
		if (m_Run.Active)
		{
			m_Run.Active = false;
			m_Run.Result = "cancelled";
			ctx.RecordOp("gallery", "interaction-run", "cancelled", m_Run.ComponentId);
		}
		m_SelectedId = desc.Id;
		m_ForceState = "default";
		ResetPropertyValues(desc.Id);
		m_PropScroll = 0.0f;
		m_LastAction = std::string("selected ") + desc.Id
			+ (std::string(how) == "select" ? std::string() : std::string(" (") + how + ")");
		ctx.RecordOp("gallery", how, "Component", desc.Id);
	}


const Wui::WuiComponentDesc* WidgetGalleryPanel::DrawTree(Wui::WuiContext& ctx, const WbLayout& layout, const Wui::WuiTheme& theme, float uiScale){
		const Wui::WuiRect area = layout.Tree;
		const float fontScale = FontScale(uiScale);
		Wui::PanelBackground(ctx, area, theme.ContentBg, theme.Radius);
		Wui::SectionHeader(ctx, { area.X, area.Y, area.W, 22.0f },
			Wui::Tr("workbench.tree.title", "Components"), theme.Accent, theme, 14.0f * fontScale);

		const float rowH = m_DensityIndex == 1 ? 20.0f : 24.0f;
		const Wui::WuiRect search { area.X + 6.0f, area.Y + 26.0f,
			std::max(60.0f, area.W - 12.0f), 24.0f };
		if (Wui::SearchField(ctx, Wui::HashId(kTreeSearchId), search, m_Search,
			Wui::Tr("workbench.tree.search", "Search components"), theme))
			ctx.RecordOp("gallery", "filter", "Components", m_Search);

		const std::vector<const Wui::WuiComponentDesc*> visible = FilteredComponents();

		const float listTop = search.Y + search.H + 6.0f;
		const float listHeight = std::max(40.0f, area.Y + area.H - listTop - 6.0f);
		const Wui::WuiRect list { area.X + 4.0f, listTop, std::max(40.0f, area.W - 8.0f), listHeight };
		const float listBottom = list.Y + list.H;

		float contentHeight = 4.0f;
		{
			std::string lastCategory;
			for (const Wui::WuiComponentDesc* item : visible)
			{
				if (item->Category != lastCategory)
				{
					contentHeight += 20.0f;
					lastCategory = item->Category;
				}
				contentHeight += rowH;
			}
		}
		const bool listHovered = ctx.IsHovered(list);
		const bool listHoveredRaw = ctx.HitTestRaw(list, ctx.Input().MousePos);
		const float wheel = ctx.Input().Wheel;
		const float maxScroll = std::max(0.0f, contentHeight - list.H);

		Wui::BeginScrollArea(ctx, list, contentHeight, m_TreeScroll, theme);
		if (wheel != 0.0f && listHoveredRaw && !listHovered)
			m_TreeScroll = std::clamp(m_TreeScroll - wheel * 40.0f, 0.0f, maxScroll);

		if (wheel != 0.0f && listHoveredRaw)
			m_TreeKeyboardFocus = true;
		else if (ctx.Input().MouseClicked[0] && ctx.HitTestRaw(m_PanelRect, ctx.Input().MousePos)
			&& !listHoveredRaw)
			m_TreeKeyboardFocus = false;

		if (!visible.empty() && (listHoveredRaw || m_TreeKeyboardFocus)
			&& !ctx.IsTextInputActive() && !m_PopupOpenPrev)
		{
			size_t index = 0;
			bool found = false;
			for (size_t probe = 0; probe < visible.size(); ++probe)
			{
				if (visible[probe]->Id == m_SelectedId)
				{
					index = probe;
					found = true;
					break;
				}
			}
			size_t next = index;
			if (ctx.WasKeyTriggered(KeyCodes::Down))
				next = std::min(visible.size() - 1, index + 1);
			else if (ctx.WasKeyTriggered(KeyCodes::Up))
				next = index == 0 ? 0 : index - 1;
			else if (ctx.WasKeyTriggered(KeyCodes::Home))
				next = 0;
			else if (ctx.WasKeyTriggered(KeyCodes::End))
				next = visible.size() - 1;
			if (next != index || !found)
				SelectComponent(ctx, *visible[next], "keyboard");
		}

		const Wui::WuiComponentDesc* selected = nullptr;
		int rowIndex = 0;
		float y = list.Y + 4.0f - m_TreeScroll;
		std::string lastCategory;
		for (const Wui::WuiComponentDesc* item : visible)
		{
			if (item->Category != lastCategory)
			{
				lastCategory = item->Category;
				if (y + 20.0f > list.Y && y < listBottom)
					Wui::Label(ctx, { list.X + 4.0f, y + 3.0f }, LocalizeCategory(lastCategory), theme.TextMuted,
						12.0f * fontScale);
				y += 20.0f;
			}
			const Wui::WuiRect row { list.X, y, list.W, rowH };
			y += rowH;
			const bool active = item->Id == m_SelectedId
				|| (m_SelectedId.empty() && !visible.empty() && item == visible.front());
			if (active)
				selected = item;

			const bool inView = row.Y + row.H > list.Y && row.Y < listBottom;
			const std::string rowId = std::string(kTreeRowPrefix) + std::to_string(rowIndex);
			RegisterWorkbenchNode(Wui::HashId(rowId.c_str()), "list-item", row,
				item->DisplayName, item->Id + "|" + StatusText(item->Status), true, inView);
			if (!inView)
			{
				++rowIndex;
				continue;
			}

			const bool hovered = ctx.IsHovered(row);
			Wui::HoverRow(ctx, row, hovered, active, theme, 2.0f);

			const float badgeW = 68.0f;
			Wui::Label(ctx, { row.X + 6.0f, row.Y + 3.0f },
				ClipText(ctx, item->DisplayName, std::max(20.0f, row.W - badgeW - 12.0f),
					13.0f * fontScale),
				active ? theme.Text : theme.TextMuted, 13.0f * fontScale);
			Wui::Label(ctx, { row.X + row.W - badgeW - 2.0f, row.Y + 4.0f }, StatusLabel(item->Status),
				StatusColor(item->Status, theme), 11.0f * fontScale);

			if (hovered && ctx.Input().MouseClicked[0] && !ctx.IsPointerClickConsumed(0))
			{
				if (std::getenv("WLD_TRACE_UI"))
					WLD_CORE_INFO("[workbench] row click {0} at ({1},{2})",
						item->Id, static_cast<int>(ctx.Input().MousePos.x),
						static_cast<int>(ctx.Input().MousePos.y));
				SelectComponent(ctx, *item, "select");
				m_TreeKeyboardFocus = true;
			}
			++rowIndex;
		}
		Wui::EndScrollArea(ctx);

		if (selected == nullptr)
		{
			if (m_SelectedId.empty() && !visible.empty())
			{
				selected = visible.front();
				m_SelectedId = selected->Id;
			}
			else if (!m_SelectedId.empty())
			{
				selected = Wui::WuiComponentRegistry::Find(m_SelectedId);
			}
		}

		if (!visible.empty() && m_LastScrolledSelection != m_SelectedId)
		{
			m_LastScrolledSelection = m_SelectedId;
			const auto rowTopFor = [&](size_t upto) {
				float top = list.Y + 4.0f;
				std::string category;
				for (size_t index = 0; index < upto; ++index)
				{
					if (visible[index]->Category != category)
					{
						category = visible[index]->Category;
						top += 20.0f;
					}
					top += rowH;
				}
				if (!visible.empty() && visible[upto]->Category != category)
					top += 20.0f;
				return top;
			};
			size_t currentIndex = 0;
			for (size_t index = 0; index < visible.size(); ++index)
				if (visible[index]->Id == m_SelectedId)
					currentIndex = index;
			const float selectedTop = rowTopFor(currentIndex);
			const float selectedBottom = selectedTop + rowH;
			if (selectedTop < list.Y + 4.0f + m_TreeScroll)
				m_TreeScroll = std::max(0.0f, selectedTop - list.Y - 4.0f);
			else if (selectedBottom > list.Y + 4.0f + m_TreeScroll + list.H)
				m_TreeScroll = std::min(std::max(0.0f, contentHeight - list.H),
					selectedBottom - list.Y - 4.0f - list.H);
		}
		RegisterWorkbenchNode(Wui::HashId(kTreeListId), "list", list,
			Wui::Tr("workbench.tree.title", "Components"),
			selected != nullptr ? selected->Id : std::string(), true, true);
		RegisterWorkbenchNode(Wui::HashId("wui.workbench.canvas.selected"), "text", list,
			selected != nullptr ? selected->DisplayName : std::string(),
			selected != nullptr ? selected->Id : std::string(), true, false);
		return selected;
	}


void WidgetGalleryPanel::DrawCanvas(Wui::WuiContext& ctx, const WbLayout& layout, const Wui::WuiTheme& theme, const Wui::WuiComponentDesc* desc, float density, float uiScale, bool overlayStage){
		const Wui::WuiRect area = layout.Canvas;
		const float fontScale = FontScale(uiScale);
		Wui::PanelBackground(ctx, area, theme.ContentBg, theme.Radius);
		Wui::SectionHeader(ctx, { area.X, area.Y, area.W, 22.0f },
			Wui::Tr("workbench.canvas.title", "Canvas"), theme.Accent, theme, 14.0f * fontScale);

		const Wui::WuiRect inner { area.X + 8.0f, area.Y + 28.0f,
			std::max(40.0f, area.W - 16.0f), std::max(40.0f, area.H - 36.0f) };
		m_CanvasRect = area;
		m_CanvasInner = inner;
		m_CanvasValid = true;
		m_AppliedState = m_PlayMode ? std::string("default") : m_ForceState;
		if (desc != nullptr)
			m_AppliedProperties = AppliedProperties(*desc, density, uiScale);
		else
			m_AppliedProperties.clear();

		const Wui::WuiColor gridColor { theme.Border.R, theme.Border.G, theme.Border.B, 0.55f };
		const Wui::WuiColor majorColor { theme.BorderStrong.R, theme.BorderStrong.G,
			theme.BorderStrong.B, 0.9f };
		if (m_ShowGrid)
		{
			for (float x = inner.X; x <= inner.X + inner.W + 0.5f; x += 40.0f)
			{
				const bool major = std::fmod(x - inner.X, 200.0f) < 0.5f;
				Wui::PanelBackground(ctx, { x, inner.Y, 1.0f, inner.H },
					major ? majorColor : gridColor, 0.0f);
			}
			for (float y = inner.Y; y <= inner.Y + inner.H + 0.5f; y += 40.0f)
			{
				const bool major = std::fmod(y - inner.Y, 200.0f) < 0.5f;
				Wui::PanelBackground(ctx, { inner.X, y, inner.W, 1.0f },
					major ? majorColor : gridColor, 0.0f);
			}
		}

		if (desc == nullptr)
		{
			Wui::Label(ctx, { inner.X + 10.0f, inner.Y + 12.0f },
				Wui::Tr("workbench.canvas.empty", "No component selected"), theme.TextMuted,
				14.0f * fontScale);
			RegisterWorkbenchNode(Wui::HashId(kCanvasId), "canvas", area, std::string(),
				std::string(), true, false);
			return;
		}

		const std::pair<float, float> preferred = SizeNotesToSize(desc->SizeNotes);
		const float scale = std::max(0.5f, uiScale);
		float width = std::max(kMinCanvasSize, preferred.first * scale);
		float height = std::max(28.0f, preferred.second * scale);
		if (width > inner.W - 16.0f)
		{
			const float shrink = (inner.W - 16.0f) / width;
			width *= shrink;
			height *= shrink;
		}
		if (height > inner.H - 16.0f)
		{
			const float shrink = (inner.H - 16.0f) / height;
			width *= shrink;
			height *= shrink;
		}
		width = std::max(40.0f, width);
		height = std::max(16.0f, height);

		const Wui::WuiRect slot { inner.X + 8.0f, inner.Y + 8.0f, width, height };
		Wui::PanelBackground(ctx, { slot.X - 2.0f, slot.Y - 2.0f, slot.W + 4.0f, slot.H + 4.0f },
			theme.WindowBg, 2.0f);

		m_CanvasSlot = slot;
		if (!overlayStage)
			DrawCanvasShowcase(ctx, theme, *desc, density, uiScale, false, area);

		RegisterWorkbenchNode(Wui::HashId(kCanvasId), "canvas", slot, desc->DisplayName,
			desc->Id + "|" + (m_PlayMode ? std::string("default") : m_ForceState), true, false);
		const std::string label = desc->DisplayName + "  " + FormatFloat(width) + " x "
			+ FormatFloat(height);
		Wui::Label(ctx, { slot.X, slot.Y + slot.H + 4.0f },
			ClipText(ctx, label, inner.W, 12.0f * fontScale), theme.TextMuted, 12.0f * fontScale);
		RegisterWorkbenchNode(Wui::HashId(kCanvasLabelId), "text",
			{ slot.X, slot.Y + slot.H + 4.0f, inner.W, 16.0f }, label, std::string(), true, false);
	}


void WidgetGalleryPanel::DrawCanvasShowcase(Wui::WuiContext& ctx, const Wui::WuiTheme& theme, const Wui::WuiComponentDesc& desc, float density, float uiScale, bool overlayStage, const Wui::WuiRect& clipRect){
		const Wui::WuiRect slot = m_CanvasSlot;
		const float scale = std::max(0.5f, uiScale);
		const size_t overlayBefore = ctx.OverlayCommands().size();
		const size_t mainBefore = ctx.MainCommands().size();
		Wui::WuiInputState savedInput;
		bool injecting = false;
		if (m_PlayMode && desc.Showcase != nullptr)
		{
			savedInput = ctx.Input();
			injecting = AdvanceInteractionRun(ctx, slot, desc);
		}
		std::optional<Wui::ClipScope> overlayClip;
		if (overlayStage)
		{
			ctx.PushOverlay();
			overlayClip.emplace(ctx, clipRect);
		}
		if (desc.Showcase != nullptr)
		{
			const Wui::WuiTheme showcaseTheme = ScaledFontTheme(theme, scale);
			Wui::WuiComponentDraw draw;
			draw.Context = &ctx;
			draw.Theme = &showcaseTheme;
			draw.Rect = slot;
			draw.State = m_PlayMode ? std::string("default") : m_ForceState;
			draw.Properties = m_AppliedProperties;
			draw.UiScale = scale;
			draw.Density = density;
			draw.Locale = Wui::GetLanguage();
			draw.RouteRealInput = m_PlayMode;
			desc.Showcase(draw);
		}
		else
		{
			Wui::Label(ctx, { slot.X + 8.0f, slot.Y + 8.0f }, desc.DisplayName, theme.Text, 14.0f);
			Wui::Label(ctx, { slot.X + 8.0f, slot.Y + 28.0f },
				Wui::Tr("workbench.canvas.no_showcase",
					"Showcase pending (registered by the component owner)"),
				theme.TextMuted, 12.0f);
		}
		if (m_PlayMode)
			ObservePlayInput(ctx, slot, desc);
		if (injecting)
			ctx.Input() = savedInput;
		if (m_PlayMode && m_Run.Active && m_Run.PressHeld)
			ctx.Input().MouseDown[0] = true;
		if (overlayStage)
		{
			overlayClip.reset();
			ctx.PopOverlay();
		}
		const size_t overlayAfter = ctx.OverlayCommands().size();
		const size_t mainAfter = ctx.MainCommands().size();
		const size_t overlayDelta = overlayAfter >= overlayBefore ? overlayAfter - overlayBefore : 0;
		const size_t mainDelta = mainAfter >= mainBefore ? mainAfter - mainBefore : 0;
		m_ShowcaseCommands = std::max(overlayDelta, mainDelta);
		if (!overlayStage && DetectsFullWindowOverlay(ctx, overlayBefore))
		{
			m_OverlayStageComponents.insert(desc.Id);
		}
	}


void WidgetGalleryPanel::DrawProperties(Wui::WuiContext& ctx, const WbLayout& layout, const Wui::WuiTheme& theme, const Wui::WuiComponentDesc* desc, float density, float uiScale){
		const Wui::WuiRect area = layout.Props;
		const float fontScale = FontScale(uiScale);
		const int panelMode = PropPanelMode();
		if (panelMode == 0)
		{
			if (PropTimingEnabled())
				WLD_CORE_INFO("[workbench] props timing mode={0} rows={1} us={2:.1f}", 0, 0, 0.0);
			return;
		}
		const bool timing = PropTimingEnabled();
		const auto timerStart = timing ? std::chrono::steady_clock::now()
			: std::chrono::steady_clock::time_point();
		Wui::PanelBackground(ctx, area, theme.ContentBg, theme.Radius);
		Wui::SectionHeader(ctx, { area.X, area.Y, area.W, 22.0f },
			Wui::Tr("workbench.props.title", "Properties"), theme.Accent, theme, 14.0f * fontScale);

		if (desc == nullptr)
		{
			Wui::Label(ctx, { area.X + 8.0f, area.Y + 32.0f },
				Wui::Tr("workbench.props.empty", "Select a component"), theme.TextMuted,
				13.0f * fontScale);
			return;
		}

		const bool grouped = panelMode == 2;

		const Wui::WuiRect search { area.X + 6.0f, area.Y + 24.0f,
			std::max(60.0f, area.W - 12.0f), 22.0f };
		if (grouped && Wui::SearchField(ctx, Wui::HashId(kPropSearchId), search, m_PropSearch,
			m_PropSearchPlaceholder, theme))
			ctx.RecordOp("gallery", "prop-filter", desc->Id, m_PropSearch);
		if (m_PropSearch != m_PropSearchSource)
		{
			m_PropSearchLower = ToLowerAscii(m_PropSearch);
			m_PropSearchSource = m_PropSearch;
			if (!m_PropSearchLower.empty())
				for (PropGroup& group : m_PropGroups)
					group.Open = true;
		}

		if (m_PropCacheComponent != desc->Id || m_PropCacheLanguage != Wui::GetLanguage())
			RebuildPropertyCache(*desc);

		const float contentTop = grouped ? search.Y + search.H + 4.0f : area.Y + 26.0f;
		const Wui::WuiRect content { area.X + 6.0f, contentTop,
			std::max(60.0f, area.W - 12.0f),
			std::max(60.0f, area.Y + area.H - contentTop - 6.0f) };
		const float metaSize = 12.0f * fontScale;
		const std::string& language = Wui::GetLanguage();
		if (m_PropMetaComponent != desc->Id || m_PropMetaLanguage != language
			|| m_PropMetaDensity != density || m_PropMetaScale != uiScale
			|| m_PropMetaWidth != content.W)
		{
			m_PropMetaComponent = desc->Id;
			m_PropMetaLanguage = language;
			m_PropMetaDensity = density;
			m_PropMetaScale = uiScale;
			m_PropMetaWidth = content.W;
			std::vector<std::string> lines;
			lines.push_back(Wui::Tr("workbench.props.a11y_notes", "a11y: ") + desc->A11yNotes);
			lines.push_back(Wui::Tr("workbench.props.size_notes", "size: ") + desc->SizeNotes);
			lines.push_back(Wui::Tr("workbench.props.source", "source: ") + desc->SourceFile);
			if (!desc->ExtraA11yIds.empty())
			{
				std::string ids;
				for (const std::string& id : desc->ExtraA11yIds)
					ids += (ids.empty() ? "" : ", ") + id;
				lines.push_back(Wui::Tr("workbench.props.extra_ids", "ids: ") + ids);
			}
			lines.push_back(Wui::Tr("workbench.props.globals", "density: ")
				+ (m_DensityIndex == 1 ? "compact" : "comfortable")
				+ "  scale: " + FormatFloat(uiScale)
				+ "  locale: " + (language.empty() ? "en" : language));
			m_PropMetaLines.clear();
			m_PropMetaLines.reserve(lines.size());
			for (const std::string& line : lines)
				m_PropMetaLines.push_back(ClipText(ctx, line, content.W - 4.0f, metaSize));
		}
		const float rowH = 24.0f;
		const float rowGap = 4.0f;
		const float groupH = 22.0f;
		const size_t rowLimit = panelMode == 3 ? 2 : desc->Properties.size();
		const bool searching = !m_PropSearchLower.empty();

		const auto stateVisible = [this](const PropRow& row) {
			return row.ExplicitState.empty() || row.ExplicitState == m_ForceState;
		};
		const auto searchVisible = [](const PropRow& row, const std::string& query) {
			return query.empty() || row.Haystack.find(query) != std::string::npos;
		};

		float contentHeight = 6.0f;
		int visibleTotal = 0;
		if (grouped)
		{
			if (m_PropStateHome < 0)
				contentHeight += StateSelectorHeight(content) + rowGap;
			for (const PropGroup& group : m_PropGroups)
			{
				const int count = static_cast<int>(std::count_if(group.Rows.begin(),
					group.Rows.end(), [&](size_t index) {
						return index < rowLimit && stateVisible(m_PropRows[index])
							&& searchVisible(m_PropRows[index], m_PropSearchLower);
					}));
				visibleTotal += count;
				contentHeight += groupH + rowGap;
				if (!group.Open)
					continue;
				if (group.StateSelector)
					contentHeight += StateSelectorHeight(content) + rowGap;
				contentHeight += static_cast<float>(count) * (rowH + rowGap);
			}
			if (searching && visibleTotal == 0)
				contentHeight += 22.0f;
		}
		else
		{
			for (size_t index = 0; index < m_PropRows.size() && index < rowLimit; ++index)
			{
				if (!stateVisible(m_PropRows[index]))
					continue;
				++visibleTotal;
				contentHeight += rowH + rowGap;
			}
		}
		contentHeight += static_cast<float>(m_PropMetaLines.size()) * 16.0f + 8.0f;

		Wui::BeginScrollArea(ctx, content, contentHeight, m_PropScroll, theme);
		float y = content.Y + 6.0f - m_PropScroll;

		const auto prepareRow = [&](size_t index) -> PropRow& {
			PropRow& row = m_PropRows[index];
			if (row.KeyState == m_ForceState)
				return row;
			const Wui::WuiComponentProperty& prop = desc->Properties[index];
			row.Key = (row.StateScoped && row.ExplicitState.empty() && m_ForceState != "default")
				? prop.Name + "." + m_ForceState
				: prop.Name;
			row.KeyState = m_ForceState;
			row.Value = PropertyValueForKey(*desc, prop, row.Key);
			row.SeedValid = false;
			return row;
		};
		const auto drawRow = [&](size_t index, const Wui::WuiRect& rowRect) {
			PropRow& row = prepareRow(index);
			if (!row.SeedValid)
			{
				SeedPropertyRow(row, desc->Properties[index]);
				row.SeedValid = true;
			}
			if (rowRect.Y + rowRect.H <= content.Y || rowRect.Y >= content.Y + content.H)
				return;
			DrawPropertyRow(ctx, theme, *desc, row, desc->Properties[index], rowRect, fontScale);
		};

		if (grouped)
		{
			if (m_PropStateHome < 0)
				y += DrawPropertyStateSelector(ctx, theme, { content.X, y, content.W, rowH },
					*desc, fontScale) + rowGap;

			for (PropGroup& group : m_PropGroups)
			{
				int count = 0;
				int total = 0;
				for (const size_t index : group.Rows)
				{
					if (index >= rowLimit || !stateVisible(m_PropRows[index]))
						continue;
					++total;
					if (searchVisible(m_PropRows[index], m_PropSearchLower))
						++count;
				}
				if (count != group.LastVisible)
				{
					group.Trailing = std::to_string(count) + "/" + std::to_string(total);
					group.LastVisible = count;
				}
				const Wui::WuiRect header { content.X, y, content.W, groupH };
				bool open = group.Open;
				if (Wui::CollapsibleHeader(ctx, group.HeaderId, header, group.Title, open, theme,
					std::string(), group.Trailing, m_PropGroupTip, 13.0f * fontScale))
				{
					m_LastAction = "group " + group.Id + (open ? " open" : " closed");
					ctx.RecordOp("gallery", "prop-group", group.Id, open ? "open" : "closed");
				}
				if (open != group.Open)
					group.Open = open;
				y += groupH + rowGap;
				if (!group.Open)
					continue;
				if (group.StateSelector)
					y += DrawPropertyStateSelector(ctx, theme, { content.X, y, content.W, rowH },
						*desc, fontScale) + rowGap;
				for (const size_t index : group.Rows)
				{
					if (index >= rowLimit || !stateVisible(m_PropRows[index])
						|| !searchVisible(m_PropRows[index], m_PropSearchLower))
						continue;
					const Wui::WuiRect rowRect { content.X, y, content.W, rowH };
					drawRow(index, rowRect);
					y += rowH + rowGap;
				}
			}
			if (searching && visibleTotal == 0)
			{
				Wui::Label(ctx, { content.X + 2.0f, y + 2.0f },
					Wui::Tr("workbench.props.no_match", "No property matches the filter"),
					theme.TextMuted, 12.0f * fontScale);
				y += 22.0f;
			}
		}
		else
		{
			for (size_t index = 0; index < m_PropRows.size() && index < rowLimit; ++index)
			{
				if (!stateVisible(m_PropRows[index]))
					continue;
				drawRow(index, { content.X, y, content.W, rowH });
				y += rowH + rowGap;
			}
		}

		for (const std::string& line : m_PropMetaLines)
		{
			if (y + 16.0f > content.Y && y < content.Y + content.H)
				Wui::Label(ctx, { content.X + 2.0f, y + 2.0f }, line, theme.TextMuted, metaSize);
			y += 16.0f;
		}
		Wui::EndScrollArea(ctx);

		if (timing)
		{
			const double micros = std::chrono::duration<double, std::micro>(
				std::chrono::steady_clock::now() - timerStart).count();
			WLD_CORE_INFO("[workbench] props timing mode={0} rows={1} us={2:.1f}",
				panelMode, visibleTotal, micros);
		}
	}


void WidgetGalleryPanel::DrawActions(Wui::WuiContext& ctx, const WbLayout& layout, const Wui::WuiTheme& theme, const Wui::WuiComponentDesc* desc, float uiScale){
		const Wui::WuiRect bar = layout.Actions;
		Wui::PanelBackground(ctx, bar, theme.PanelHeader, theme.Radius);
		const float density = m_DensityIndex == 1 ? 0.85f : 1.0f;
		const float fontSize = 12.0f * FontScale(uiScale);

		if (Wui::Button(ctx, Wui::HashId(kCaptureButtonId), { bar.X + 8.0f, bar.Y + 3.0f, 110.0f, 24.0f },
			Wui::Tr("workbench.action.capture", "Capture"), theme))
		{
			if (desc != nullptr && m_CanvasValid)
			{
				WriteCaptureMetadata(*desc, density, uiScale);
				m_Status = Wui::Tr("workbench.status.captured", "Capture metadata written: ")
					+ (WorkbenchDir() / "current.json").string();
				m_LastAction = "capture " + desc->Id;
				ctx.RecordOp("gallery", "capture", desc->Id, "build/wui-workbench/current.json");
			}
			else
			{
				m_Status = Wui::Tr("workbench.status.no_component",
					"Action skipped: no component selected");
			}
		}

		if (Wui::Button(ctx, Wui::HashId(kApproveButtonId), { bar.X + 124.0f, bar.Y + 3.0f, 130.0f, 24.0f },
			Wui::Tr("workbench.action.approve", "Approve"), theme))
		{
			if (desc != nullptr)
			{
				WriteApproval(*desc, density, uiScale);
				const std::string commit = ResolveGitCommit();
				m_Status = Wui::Tr("workbench.status.approved", "Recorded approval: ") + desc->Id
					+ " @ " + commit;
				m_LastAction = "approve " + desc->Id;
				ctx.RecordOp("gallery", "approve", desc->Id, commit);
			}
			else
			{
				m_Status = Wui::Tr("workbench.status.no_component",
					"Action skipped: no component selected");
			}
		}

		RegisterWorkbenchNode(Wui::HashId("wui.workbench.canvas.state"), "text", bar,
			desc != nullptr ? desc->Id : std::string("(none)"),
			m_PlayMode ? std::string("default") : m_ForceState, true, false);

		//
		const bool wide = bar.W >= 680.0f;
		const float modeX = bar.X + 262.0f;
		const float modeY = bar.Y + 3.0f;
		if (Wui::ButtonEx(ctx, Wui::HashId(kModeEditButtonId), { modeX, modeY, 74.0f, 24.0f },
			Wui::Tr("workbench.mode.edit", "编辑模式"), theme, true, !m_PlayMode,
			Wui::Tr("workbench.mode.edit_tip",
				"编辑模式: 强制状态 + 属性覆盖 (基线调试口径)")))
		{
			SetPlayMode(ctx, false);
		}
		if (Wui::ButtonEx(ctx, Wui::HashId(kModePlayButtonId),
			{ modeX + 78.0f, modeY, 74.0f, 24.0f },
			Wui::Tr("workbench.mode.play", "运行交互"), theme, true, m_PlayMode,
			Wui::Tr("workbench.mode.play_tip",
				"运行模式: 真实输入直通展示控件，不强制伪状态")))
		{
			SetPlayMode(ctx, true);
		}
		RegisterWorkbenchNode(Wui::HashId(kModeNodeId), "text",
			{ modeX, modeY, 128.0f, 24.0f }, Wui::Tr("workbench.mode.title", "Workbench mode"),
			m_PlayMode ? "play" : "edit", true, false);

		if (desc != nullptr)
		{
			const bool hasContract = !desc->Interactions.empty();
			const bool runEnabled = m_PlayMode && hasContract;
			const std::string runTip = !m_PlayMode
				? Wui::Tr("workbench.play.run_tip_edit",
					"Switch to Play mode to run the interaction contract")
				: (hasContract
					? Wui::Tr("workbench.play.run_tip",
						"Run every declared interaction; each one writes an evidence file")
					: Wui::Tr("workbench.play.run_tip_static",
						"Static component: no interaction contract declared"));
			const float runX = wide ? modeX + 160.0f : bar.X + bar.W - 146.0f;
			if (Wui::ButtonEx(ctx, Wui::HashId(kRunButtonId), { runX, modeY, 140.0f, 24.0f },
				Wui::Tr("workbench.play.run", "执行交互契约"), theme, runEnabled, false, runTip))
				StartInteractionRun(ctx, *desc);
			RegisterWorkbenchNode(Wui::HashId(kRunNodeId), "button", { runX, modeY, 140.0f, 24.0f },
				"Run interactions",
				m_Run.Active ? ("running " + m_Run.Kind) : (hasContract ? "ready" : "static"),
				runEnabled, true);
		}

		const std::string status = !m_RunStatus.empty() ? m_RunStatus
			: (m_Status.empty()
				? Wui::Tr("workbench.status.idle",
					"Idle. Capture writes metadata; the probe crops the screenshot.")
				: m_Status);
		if (wide)
		{
			const float statusX = modeX + 286.0f;
			Wui::Label(ctx, { statusX, bar.Y + 7.0f },
				ClipText(ctx, status, std::max(40.0f, bar.X + bar.W - statusX - 6.0f),
					12.0f * fontSize),
				theme.TextMuted, fontSize);
		}
		RegisterWorkbenchNode(Wui::HashId(kStatusId), "text", bar, status,
			m_PlayMode ? PlayObservationText() : m_ForceState, true, false);
		if (m_PlayMode)
		{
			const std::string observation = m_PlayObservation.empty() ? PlayObservationText()
				: m_PlayObservation;
			RegisterWorkbenchNode(Wui::HashId(kPlayObservationId), "text", bar,
				Wui::Tr("workbench.play.observation", "Play observation"), observation, true, false);
		}
	}


std::string WidgetGalleryPanel::CaptureMetadataJson(const Wui::WuiComponentDesc& desc, float density, float uiScale) const{
		std::ostringstream out;
		out << "{\n";
		out << "  \"component\": \"" << JsonEscape(desc.Id) << "\",\n";
		out << "  \"displayName\": \"" << JsonEscape(desc.DisplayName) << "\",\n";
		out << "  \"typeName\": \"" << JsonEscape(desc.TypeName) << "\",\n";
		out << "  \"category\": \"" << JsonEscape(desc.Category) << "\",\n";
		out << "  \"status\": \"" << JsonEscape(StatusText(desc.Status)) << "\",\n";
		out << "  \"sourceFile\": \"" << JsonEscape(desc.SourceFile) << "\",\n";
		out << "  \"a11yNotes\": \"" << JsonEscape(desc.A11yNotes) << "\",\n";
		out << "  \"sizeNotes\": \"" << JsonEscape(desc.SizeNotes) << "\",\n";
		out << "  \"states\": [";
		for (size_t index = 0; index < desc.States.size(); ++index)
		{
			out << (index == 0 ? "" : ", ") << "{\"id\": \"" << JsonEscape(desc.States[index].Id)
				<< "\", \"label\": \"" << JsonEscape(desc.States[index].Label) << "\"}";
		}
		out << "],\n";
		out << "  \"commands\": " << m_ShowcaseCommands << ",\n";
		out << "  \"state\": \"" << JsonEscape(m_AppliedState) << "\",\n";
		out << "  \"commit\": \"" << ResolveGitCommit() << "\",\n";
		out << "  \"window\": \"" << JsonEscape(Wui::WuiAccessibility::Get().CurrentWindow()) << "\",\n";
		out << "  \"canvas\": {\"x\": " << m_CanvasRect.X << ", \"y\": " << m_CanvasRect.Y
			<< ", \"w\": " << m_CanvasRect.W << ", \"h\": " << m_CanvasRect.H << "},\n";
		out << "  \"slot\": {\"x\": " << m_CanvasInner.X << ", \"y\": " << m_CanvasInner.Y
			<< ", \"w\": " << m_CanvasInner.W << ", \"h\": " << m_CanvasInner.H << "},\n";
		out << "  \"showcaseSlot\": {\"x\": " << m_CanvasSlot.X << ", \"y\": " << m_CanvasSlot.Y
			<< ", \"w\": " << m_CanvasSlot.W << ", \"h\": " << m_CanvasSlot.H << "},\n";
		out << "  \"uiScale\": " << uiScale << ",\n";
		out << "  \"density\": " << density << ",\n";
		out << "  \"overlayStage\": " << (m_CanvasOverlayStage ? "true" : "false") << ",\n";
		out << "  \"locale\": \"" << JsonEscape(Wui::GetLanguage()) << "\",\n";
		out << "  \"longText\": " << (m_LongText ? "true" : "false") << ",\n";
		out << "  \"a11yIds\": [";
		for (size_t index = 0; index < desc.ExtraA11yIds.size(); ++index)
			out << (index == 0 ? "" : ", ") << "\"" << JsonEscape(desc.ExtraA11yIds[index]) << "\"";
		out << "],\n";
		out << "  \"properties\": {";
		bool first = true;
		for (const auto& [name, value] : m_AppliedProperties)
		{
			out << (first ? "\n" : ",\n") << "    \"" << JsonEscape(name) << "\": \"" << JsonEscape(value)
				<< "\"";
			first = false;
		}
		out << (first ? "}\n" : "\n  }\n");
		out << "}\n";
		return out.str();
	}


void WidgetGalleryPanel::WriteCaptureMetadata(const Wui::WuiComponentDesc& desc, float density, float uiScale) const{
		EnsureWorkbenchDir();
		std::ofstream file(WorkbenchDir() / "current.json", std::ios::binary | std::ios::trunc);
		if (!file)
			return;
		file << CaptureMetadataJson(desc, density, uiScale);
	}


void WidgetGalleryPanel::WriteApproval(const Wui::WuiComponentDesc& desc, float density, float uiScale){
		EnsureWorkbenchDir();
		struct Entry
		{
			std::string Component;
			std::string Commit;
			std::string ApprovedAt;
			std::string Status;
			std::string A11y;
			std::string Size;
			std::string Source;
			std::string Locale;
			float Density = 1.0f;
			float UiScale = 1.0f;
		};
		std::vector<Entry> entries;
		{
			std::ifstream existing(WorkbenchDir() / "approved.json", std::ios::binary);
			std::ostringstream buffer;
			buffer << existing.rdbuf();
			const std::string text = buffer.str();
			const auto readField = [&text](const std::string& key, size_t from) {
				const std::string needle = "\"" + key + "\": \"";
				const size_t at = text.find(needle, from);
				if (at == std::string::npos)
					return std::string();
				const size_t start = at + needle.size();
				const size_t end = text.find('"', start);
				return end == std::string::npos ? std::string() : text.substr(start, end - start);
			};
			size_t cursor = 0;
			while (true)
			{
				const std::string needle = "\"component\": \"";
				const size_t at = text.find(needle, cursor);
				if (at == std::string::npos)
					break;
				const size_t start = at + needle.size();
				const size_t end = text.find('"', start);
				if (end == std::string::npos)
					break;
				Entry entry;
				entry.Component = text.substr(start, end - start);
				entry.Commit = readField("commit", at);
				entry.ApprovedAt = readField("approvedAt", at);
				entry.Status = readField("status", at);
				entry.A11y = readField("a11yNotes", at);
				entry.Size = readField("sizeNotes", at);
				entry.Source = readField("sourceFile", at);
				entry.Locale = readField("locale", at);
				entries.push_back(entry);
				cursor = end;
			}
		}

		Entry entry;
		entry.Component = desc.Id;
		entry.Commit = ResolveGitCommit();
		entry.Status = StatusText(desc.Status);
		entry.A11y = desc.A11yNotes;
		entry.Size = desc.SizeNotes;
		entry.Source = desc.SourceFile;
		entry.Density = density;
		entry.UiScale = uiScale;
		entry.Locale = Wui::GetLanguage().empty() ? "en" : Wui::GetLanguage();
		{
			const std::time_t now = std::time(nullptr);
			char stamp[32] = {};
			std::tm local {};
			localtime_s(&local, &now);
			std::strftime(stamp, sizeof(stamp), "%Y-%m-%dT%H:%M:%S", &local);
			entry.ApprovedAt = stamp;
		}

		bool replaced = false;
		for (Entry& item : entries)
		{
			if (item.Component == entry.Component)
			{
				item = entry;
				replaced = true;
			}
		}
		if (!replaced)
			entries.push_back(entry);
		std::sort(entries.begin(), entries.end(),
			[](const Entry& left, const Entry& right) { return left.Component < right.Component; });

		std::ofstream file(WorkbenchDir() / "approved.json", std::ios::binary | std::ios::trunc);
		if (!file)
			return;
		std::ostringstream out;
		out << "{\n";
		out << "  \"note\": \"WUI component approvals: the component was reviewed at the recorded "
			"commit. Changing a component's look requires re-approval (plan P1).\",\n";
		out << "  \"approved\": [\n";
		for (size_t index = 0; index < entries.size(); ++index)
		{
			const Entry& item = entries[index];
			out << "    { \"component\": \"" << JsonEscape(item.Component) << "\", \"commit\": \""
				<< JsonEscape(item.Commit) << "\", \"approvedAt\": \"" << JsonEscape(item.ApprovedAt)
				<< "\", \"status\": \"" << JsonEscape(item.Status) << "\", \"a11yNotes\": \""
				<< JsonEscape(item.A11y) << "\", \"sizeNotes\": \"" << JsonEscape(item.Size)
				<< "\", \"sourceFile\": \"" << JsonEscape(item.Source) << "\", \"locale\": \""
				<< JsonEscape(item.Locale) << "\", \"density\": " << item.Density
				<< ", \"uiScale\": " << item.UiScale << " }"
				<< (index + 1 < entries.size() ? "," : "") << "\n";
		}
		out << "  ]\n}\n";
		file << out.str();
	}


std::string WidgetGalleryPanel::PropertyValue(const Wui::WuiComponentDesc& desc, const Wui::WuiComponentProperty& prop) const{
		return PropertyValueForKey(desc, prop, prop.Name);
	}


std::string WidgetGalleryPanel::PropertyValueForKey(const Wui::WuiComponentDesc& desc, const Wui::WuiComponentProperty& prop, const std::string& key) const{
		const auto component = m_PropertyValues.find(desc.Id);
		if (component != m_PropertyValues.end())
		{
			const auto found = component->second.find(key);
			if (found != component->second.end())
				return found->second;
		}
		switch (prop.Type)
		{
		case Wui::WuiComponentProperty::Kind::Bool:
			if (!prop.DefaultText.empty())
				return prop.DefaultText;
			return prop.DefaultNumber != 0.0f ? "1" : "0";
		case Wui::WuiComponentProperty::Kind::Float:
			if (prop.DefaultNumber != 0.0f)
				return FormatFloat(prop.DefaultNumber);
			return prop.DefaultText.empty() ? FormatFloat(prop.Min) : prop.DefaultText;
		case Wui::WuiComponentProperty::Kind::Int:
			if (prop.DefaultNumber != 0.0f)
				return std::to_string(static_cast<int64_t>(std::llround(prop.DefaultNumber)));
			return prop.DefaultText.empty()
				? std::to_string(static_cast<int64_t>(std::llround(prop.Min))) : prop.DefaultText;
		case Wui::WuiComponentProperty::Kind::Color:
			return prop.DefaultText.empty()
				? Wui::FormatComponentColor(prop.DefaultColor) : prop.DefaultText;
		case Wui::WuiComponentProperty::Kind::Size2:
			return prop.DefaultText.empty()
				? Wui::FormatComponentSize(prop.DefaultSize.x, prop.DefaultSize.y) : prop.DefaultText;
		case Wui::WuiComponentProperty::Kind::Enum:
			return prop.Options.empty() ? std::string() : prop.Options.front();
		case Wui::WuiComponentProperty::Kind::Text:
		default:
			return prop.DefaultText;
		}
	}


void WidgetGalleryPanel::RebuildPropertyCache(const Wui::WuiComponentDesc& desc){
		m_PropCacheComponent = desc.Id;
		m_PropCacheLanguage = Wui::GetLanguage();
		m_PropSearchPlaceholder = Wui::Tr("workbench.props.search", "Search properties");
		m_PropGroupTip = Wui::Tr("workbench.props.group.tip",
			"Click to collapse / expand the group");
		m_PropRows.clear();
		m_PropGroups.clear();
		m_PropStateHome = -1;
		m_PropStateIds.clear();
		m_PropStateChips.clear();
		m_PropStateChipWidths.clear();
		m_PropStateChipIds.clear();

		for (const Wui::WuiComponentState& state : desc.States)
		{
			if (state.Id.empty())
				continue;
			m_PropStateIds.push_back(state.Id);
			std::string localizedLabel = LocalizeState(state.Id);
			std::string text = !localizedLabel.empty() ? localizedLabel : (state.Label.empty() ? state.Id : state.Label);
			if (text.size() > 16)
				text.resize(16);
			m_PropStateChipWidths.push_back(std::clamp(
				14.0f + static_cast<float>(text.size()) * 7.5f, 54.0f, 110.0f));
			m_PropStateChips.push_back(text);
			m_PropStateChipIds.push_back(Wui::HashId(
				(std::string("wui.workbench.state.") + desc.Id + "." + state.Id).c_str()));
		}

		m_PropRows.resize(desc.Properties.size());
		for (size_t index = 0; index < desc.Properties.size(); ++index)
		{
			const Wui::WuiComponentProperty& prop = desc.Properties[index];
			PropRow& row = m_PropRows[index];
			row.PropIndex = index;
			row.Label = prop.Name;
			row.GroupId = NormalizePropGroup(prop.Group);
			row.StateScoped = prop.StateScoped;
			if (prop.StateScoped)
			{
				for (const std::string& stateId : m_PropStateIds)
				{
					if (prop.Name.size() > stateId.size() + 1
						&& prop.Name.compare(prop.Name.size() - stateId.size(), stateId.size(), stateId) == 0
						&& prop.Name[prop.Name.size() - stateId.size() - 1] == '.')
					{
						row.ExplicitState = stateId;
						break;
					}
				}
			}
			const std::string base = std::string(kPropLabelPrefix) + desc.Id + "."
				+ std::to_string(index);
			row.ControlId = Wui::HashId(base.c_str());
			row.ChildIds[0] = Wui::HashId((base + ".w").c_str());
			row.ChildIds[1] = Wui::HashId((base + ".h").c_str());
			row.ChildIds[2] = Wui::HashId((base + ".lock").c_str());
			row.Haystack = ToLowerAscii(prop.Name);
			if (!prop.Doc.empty())
			{
				row.Haystack += ' ';
				row.Haystack += ToLowerAscii(prop.Doc);
			}
			row.Options = prop.Options;
			if (row.Options.empty())
				row.Options.push_back(PropertyValueForKey(desc, prop, prop.Name));
			row.Key = prop.Name;
			row.KeyState.clear();
			row.SeedValid = false;
		}

		for (size_t index = 0; index < m_PropRows.size(); ++index)
		{
			const std::string& groupId = m_PropRows[index].GroupId;
			PropGroup* target = nullptr;
			for (PropGroup& group : m_PropGroups)
				if (group.Id == groupId)
					target = &group;
			if (target == nullptr)
			{
				PropGroup group;
				group.Id = groupId;
				group.Title = PropGroupTitle(groupId);
				group.HeaderId = Wui::HashId((std::string(kPropGroupHeaderPrefix) + groupId).c_str());
				group.Open = true;
				m_PropGroups.push_back(std::move(group));
				target = &m_PropGroups.back();
			}
			target->Rows.push_back(index);
			if (m_PropRows[index].StateScoped && target != nullptr)
				target->StateSelector = true;
		}
		std::stable_sort(m_PropGroups.begin(), m_PropGroups.end(),
			[](const PropGroup& left, const PropGroup& right) {
				const int leftRank = PropGroupRank(left.Id);
				const int rightRank = PropGroupRank(right.Id);
				return leftRank != rightRank ? leftRank < rightRank : left.Id < right.Id;
			});
		for (size_t index = 0; index < m_PropGroups.size(); ++index)
			if (m_PropGroups[index].StateSelector)
			{
				m_PropStateHome = static_cast<int>(index);
				break;
			}
	}


void WidgetGalleryPanel::InvalidatePropertyCache(){
		m_PropCacheComponent.clear();
		m_PropGroups.clear();
		m_PropRows.clear();
	}


float WidgetGalleryPanel::StateSelectorHeight(const Wui::WuiRect& rect) const{
		if (m_PropStateIds.empty())
			return 0.0f;
		return WalkStateChips(m_PropStateChipWidths, rect, 24.0f,
			[](size_t, const Wui::WuiRect&) {});
	}


float WidgetGalleryPanel::DrawPropertyStateSelector(Wui::WuiContext& ctx, const Wui::WuiTheme& theme, const Wui::WuiRect& rect, const Wui::WuiComponentDesc& desc, float fontScale){
		if (m_PropStateIds.empty())
			return 0.0f;
		return WalkStateChips(m_PropStateChipWidths, rect, 24.0f,
			[&](size_t index, const Wui::WuiRect& chip) {
				const std::string& stateId = m_PropStateIds[index];
				Wui::WuiTheme chipTheme = theme;
				if (stateId == m_ForceState)
				{
					chipTheme.Border = theme.Accent;
				}
				else
				{
					chipTheme.ButtonBg = theme.ContentBg;
					chipTheme.ButtonHover = theme.HoverBg;
					chipTheme.Text = theme.TextMuted;
				}
				if (Wui::Button(ctx, m_PropStateChipIds[index], chip, m_PropStateChips[index], chipTheme))
				{
					m_ForceState = stateId;
					m_LastAction = "state " + stateId;
					ctx.RecordOp("gallery", "state", desc.Id, stateId);
				}
			});
	}


void WidgetGalleryPanel::SeedPropertyRow(PropRow& row, const Wui::WuiComponentProperty& prop){
		switch (prop.Type)
		{
		case Wui::WuiComponentProperty::Kind::Bool:
			row.Flag = row.Value == "1" || row.Value == "true";
			break;
		case Wui::WuiComponentProperty::Kind::Float:
			row.Number = std::clamp(SafeFloat(row.Value, prop.Min), prop.Min, prop.Max);
			break;
		case Wui::WuiComponentProperty::Kind::Int:
			row.Integer = std::clamp<int64_t>(
				static_cast<int64_t>(std::llround(SafeFloat(row.Value, prop.Min))),
				static_cast<int64_t>(std::llround(prop.Min)),
				static_cast<int64_t>(std::llround(prop.Max)));
			break;
		case Wui::WuiComponentProperty::Kind::Color:
		{
			Wui::WuiColor parsed {};
			row.Color = Wui::ParseComponentColor(row.Value, parsed)
				? PropColorToVec4(parsed) : glm::vec4 { 1.0f, 1.0f, 1.0f, 1.0f };
			break;
		}
		case Wui::WuiComponentProperty::Kind::Size2:
			if (!Wui::ParseComponentSize(row.Value, row.SizeW, row.SizeH))
			{
				row.SizeW = 120.0f;
				row.SizeH = 32.0f;
			}
			row.Ratio = row.SizeH > 0.0f ? row.SizeW / row.SizeH : 1.0f;
			break;
		case Wui::WuiComponentProperty::Kind::Enum:
			row.EnumIndex = 0;
			for (size_t option = 0; option < row.Options.size(); ++option)
				if (row.Options[option] == row.Value)
					row.EnumIndex = static_cast<int>(option);
			break;
		case Wui::WuiComponentProperty::Kind::Text:
		default:
			row.Text = row.Value;
			break;
		}
	}


void WidgetGalleryPanel::SerializePropertyRow(PropRow& row, const Wui::WuiComponentProperty& prop){
		switch (prop.Type)
		{
		case Wui::WuiComponentProperty::Kind::Bool:
			row.Value = row.Flag ? "1" : "0";
			break;
		case Wui::WuiComponentProperty::Kind::Float:
			row.Value = FormatFloat(row.Number);
			break;
		case Wui::WuiComponentProperty::Kind::Int:
			row.Value = std::to_string(row.Integer);
			break;
		case Wui::WuiComponentProperty::Kind::Color:
			row.Value = Wui::FormatComponentColor(PropVec4ToColor(row.Color));
			break;
		case Wui::WuiComponentProperty::Kind::Size2:
			row.Value = Wui::FormatComponentSize(row.SizeW, row.SizeH);
			break;
		case Wui::WuiComponentProperty::Kind::Enum:
			if (!row.Options.empty())
			{
				row.EnumIndex = std::clamp(row.EnumIndex, 0, static_cast<int>(row.Options.size()) - 1);
				row.Value = row.Options[static_cast<size_t>(row.EnumIndex)];
			}
			break;
		case Wui::WuiComponentProperty::Kind::Text:
		default:
			break;
		}
	}


bool WidgetGalleryPanel::DrawPropertyRow(Wui::WuiContext& ctx, const Wui::WuiTheme& theme, const Wui::WuiComponentDesc& desc, PropRow& row, const Wui::WuiComponentProperty& prop, const Wui::WuiRect& rowRect, float fontScale){
		const float labelSize = 12.0f * fontScale;
		const float labelW = 96.0f;
		Wui::Label(ctx, { rowRect.X + 2.0f, rowRect.Y + 4.0f },
			ClipText(ctx, row.Label, labelW, labelSize), theme.TextMuted, labelSize);

		const std::string& unit = prop.Unit;
		const float unitW = unit.empty() ? 0.0f : ctx.MeasureTextWidth(unit, labelSize) + 6.0f;
		const Wui::WuiRect control { rowRect.X + labelW + 4.0f, rowRect.Y,
			std::max(40.0f, rowRect.W - (labelW + 8.0f) - unitW), rowRect.H };
		if (unitW > 0.0f)
			Wui::Label(ctx, { control.X + control.W + 4.0f, control.Y + 4.0f },
				ClipText(ctx, unit, unitW - 6.0f, labelSize), theme.TextMuted, labelSize);

		bool changed = false;
		switch (prop.Type)
		{
		case Wui::WuiComponentProperty::Kind::Bool:
			changed = Wui::Checkbox(ctx, row.ControlId, control, std::string(), row.Flag, theme);
			break;
		case Wui::WuiComponentProperty::Kind::Float:
			changed = Wui::DragFloat(ctx, row.ControlId, control, row.Number,
				std::max(0.001f, prop.Step), prop.Min, prop.Max, theme);
			break;
		case Wui::WuiComponentProperty::Kind::Int:
			changed = Wui::DragInt(ctx, row.ControlId, control, row.Integer,
				static_cast<int64_t>(std::llround(prop.Min)),
				static_cast<int64_t>(std::llround(prop.Max)), theme);
			break;
		case Wui::WuiComponentProperty::Kind::Color:
			changed = Wui::ColorField(ctx, row.ControlId, control, row.Color, theme);
			if (ctx.IsPopupOpen(row.ControlId))
				m_PopupOpenNow = true;
			break;
		case Wui::WuiComponentProperty::Kind::Size2:
		{
			const float gap = 4.0f;
			const float lockW = std::clamp(control.W * 0.16f, 40.0f, 52.0f);
			const float fieldW = std::max(30.0f,
				(control.W - lockW - gap * 2.0f - 12.0f) * 0.5f);
			const Wui::WuiRect widthField { control.X, control.Y, fieldW, control.H };
			const Wui::WuiRect heightField { control.X + fieldW + 12.0f, control.Y, fieldW, control.H };
			const Wui::WuiRect lockButton { control.X + control.W - lockW, control.Y, lockW, control.H };
			const float lo = 0.0f;
			const float hi = prop.Max > lo && prop.Max >= 2.0f ? prop.Max : 4096.0f;
			const float speed = std::max(0.001f, prop.Step);
			const bool widthChanged = Wui::DragFloat(ctx, row.ChildIds[0], widthField,
				row.SizeW, speed, lo, hi, theme);
			Wui::Label(ctx, { widthField.X + widthField.W + 2.0f, widthField.Y + 4.0f }, "x",
				theme.TextMuted, labelSize);
			const bool heightChanged = Wui::DragFloat(ctx, row.ChildIds[1], heightField,
				row.SizeH, speed, lo, hi, theme);
			Wui::WuiTheme lockTheme = theme;
			if (row.RatioLock)
			{
				lockTheme.Border = theme.Accent;
			}
			else
			{
				lockTheme.Text = theme.TextMuted;
			}
			if (Wui::Button(ctx, row.ChildIds[2], lockButton,
				row.RatioLock ? Wui::Tr("workbench.props.ratio.locked", "Lock")
					: Wui::Tr("workbench.props.ratio.free", "Free"), lockTheme))
			{
				row.RatioLock = !row.RatioLock;
				if (row.RatioLock && row.SizeH > 0.0f)
					row.Ratio = row.SizeW / row.SizeH;
			}
			if (row.RatioLock && row.Ratio > 0.0f)
			{
				if (widthChanged)
					row.SizeH = std::clamp(row.SizeW / row.Ratio, lo, hi);
				else if (heightChanged)
					row.SizeW = std::clamp(row.SizeH * row.Ratio, lo, hi);
			}
			else if (widthChanged || heightChanged)
			{
				row.Ratio = row.SizeH > 0.0f ? row.SizeW / row.SizeH : row.Ratio;
			}
			changed = widthChanged || heightChanged;
			break;
		}
		case Wui::WuiComponentProperty::Kind::Enum:
		{
			if (row.EnumIndex < 0 || row.EnumIndex >= static_cast<int>(row.Options.size()))
				row.EnumIndex = 0;
			changed = Wui::Combo(ctx, row.ControlId, control, std::string(), row.Options,
				row.EnumIndex, theme);
			if (ctx.IsPopupOpen(row.ControlId))
				m_PopupOpenNow = true;
			break;
		}
		case Wui::WuiComponentProperty::Kind::Text:
		default:
		{
			Wui::TextFieldA11y a11y;
			a11y.Label = row.Label;
			a11y.Placeholder = prop.Doc;
			if (Wui::TextField(ctx, row.ControlId, control, row.Text, theme, nullptr, &a11y))
			{
				row.Value = row.Text;
				changed = true;
			}
			break;
		}
		}

		if (changed)
		{
			if (prop.Type != Wui::WuiComponentProperty::Kind::Text)
				SerializePropertyRow(row, prop);
			SetPropertyValue(desc.Id, row.Key, row.Value);
			m_LastAction = row.Key + " = " + row.Value;
		}
		return changed;
	}


void WidgetGalleryPanel::SetPropertyValue(const std::string& componentId, const std::string& name, const std::string& value){
		m_PropertyValues[componentId][name] = value;
	}


void WidgetGalleryPanel::ResetPropertyValues(const std::string& componentId){
		m_PropertyValues[componentId].clear();
		InvalidatePropertyCache();
	}


std::vector<std::pair<std::string, std::string>> WidgetGalleryPanel::AppliedProperties( const Wui::WuiComponentDesc& desc, float density, float uiScale) const{
		std::vector<std::pair<std::string, std::string>> out;
		out.reserve(desc.Properties.size() + 3);
		out.emplace_back("density", FormatFloat(density));
		out.emplace_back("uiScale", FormatFloat(uiScale));
		out.emplace_back("locale", Wui::GetLanguage().empty() ? "en" : Wui::GetLanguage());

		//
		const auto component = m_PropertyValues.find(desc.Id);
		const std::map<std::string, std::string>* edited =
			component != m_PropertyValues.end() ? &component->second : nullptr;
		std::vector<std::string> longTextKeys;
		if (m_LongText)
		{
			const std::string stress = "Long text stress: " + std::string(160, 'W')
				+ " / long-text stress test (overflow, clipping, wrapping)";
			for (const Wui::WuiComponentProperty& prop : desc.Properties)
			{
				if (prop.Type != Wui::WuiComponentProperty::Kind::Text)
					continue;
				out.emplace_back(prop.Name, stress);
				longTextKeys.push_back(prop.Name);
			}
		}
		if (edited != nullptr)
		{
			for (const auto& entry : *edited)
			{
				if (std::find(longTextKeys.begin(), longTextKeys.end(), entry.first)
					!= longTextKeys.end())
					continue;
				out.emplace_back(entry.first, entry.second);
			}
		}
		return out;
	}

}
