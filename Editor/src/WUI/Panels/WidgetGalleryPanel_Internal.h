#include "wldpch.h"
#include "WUI/Panels/WidgetGalleryPanel.h"

#include "Core/EditorPreferences.h"

#include "World/Core/KeyCodes.h"
#include "World/WUI/WuiAccessibility.h"
#include "World/WUI/WuiLocalization.h"
#include "World/WUI/WuiScriptedInput.h"
#include "World/WUI/WuiWidgets.h"
#include "World/WUI/Widgets/WuiChrome.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <sstream>
#include <string_view>
#include <system_error>

#ifndef WLD_OUTPUT_DIR
#define WLD_OUTPUT_DIR "build/x64-Debug/"
#endif

namespace World
{
namespace WidgetGalleryPanelDetail {}
using namespace WidgetGalleryPanelDetail;
	namespace WidgetGalleryPanelDetail
	{
		constexpr const char* kCaptureButtonId = "wui.workbench.btn.capture";
		constexpr const char* kApproveButtonId = "wui.workbench.btn.approve";
		constexpr const char* kTreeSearchId = "wui.workbench.tree.search";
		constexpr const char* kTreeRowPrefix = "wui.workbench.tree.row.";
		constexpr const char* kTreeListId = "wui.workbench.tree.list";
		constexpr const char* kCanvasId = "wui.workbench.canvas";
		constexpr const char* kCanvasLabelId = "wui.workbench.canvas.label";
		constexpr const char* kStatusId = "wui.workbench.status";
		constexpr const char* kInfoId = "wui.workbench.info";
		constexpr const char* kPropLabelPrefix = "wui.workbench.prop.";
		constexpr const char* kPropSearchId = "wui.workbench.props.search";
		constexpr const char* kPropGroupHeaderPrefix = "wui.workbench.props.group.";
		constexpr const char* kModeEditButtonId = "wui.workbench.btn.mode.edit";
		constexpr const char* kModePlayButtonId = "wui.workbench.btn.mode.play";
		constexpr const char* kModeNodeId = "wui.workbench.mode";
		constexpr const char* kRunButtonId = "wui.workbench.btn.interactions";
		constexpr const char* kRunNodeId = "wui.workbench.interactions";
		constexpr const char* kPlayObservationId = "wui.workbench.play.observation";

		constexpr float kMinCanvasSize = 120.0f;
		constexpr float kMaxCanvasSize = 640.0f;
void RegisterWorkbenchNode(Wui::WuiId id, const char* kind, const Wui::WuiRect& rect, const std::string& label, const std::string& value = std::string(), bool enabled = true, bool interactive = true);

std::string ClipText(const Wui::WuiContext& ctx, const std::string& text, float width, float fontSize);

float SafeFloat(const std::string& text, float fallback);

std::string FormatFloat(float value);


		//
		// (`Wui::ParseComponentColor` / `Wui::ParseComponentSize` / `FormatComponent*`),
		constexpr const char* kPropGroupGeneral = "General";
std::string ToLowerAscii(std::string_view text);


		using PropGroupEnum = decltype(Wui::WuiComponentProperty::Group);
std::string NormalizePropGroup(PropGroupEnum group);

int PropGroupRank(const std::string& group);

std::string PropGroupTitle(const std::string& group);

glm::vec4 PropColorToVec4(const Wui::WuiColor& color);

Wui::WuiColor PropVec4ToColor(const glm::vec4& rgba);

int PropPanelMode();

bool PropTimingEnabled();


		template <typename Emit>
		float WalkStateChips(const std::vector<float>& widths, const Wui::WuiRect& rect, float rowH,
			Emit&& emit)
		{
			const float gap = 4.0f;
			float x = rect.X + 2.0f;
			float y = rect.Y;
			for (size_t index = 0; index < widths.size(); ++index)
			{
				const float width = widths[index];
				if (x > rect.X + 2.0f && x + width > rect.X + rect.W - 2.0f)
				{
					x = rect.X + 2.0f;
					y += rowH + gap;
				}
				emit(index, Wui::WuiRect { x, y, width, rowH });
				x += width + gap;
			}
			return widths.empty() ? 0.0f : (y - rect.Y) + rowH;
		}
float FontScale(float uiScale);

Wui::WuiTheme ScaledFontTheme(const Wui::WuiTheme& theme, float scale);

const std::filesystem::path& WorkbenchDir();

void EnsureWorkbenchDir();

std::string JsonEscape(const std::string& text);

std::string ReadFirstLine(const std::filesystem::path& path);

std::string ResolveGitCommit();

std::pair<float, float> SizeNotesToSize(const std::string& notes,
	const std::string& componentId = std::string());

const char* StatusText(Wui::WuiComponentStatus status);

std::string StatusLabel(Wui::WuiComponentStatus status);

std::string LocalizeCategory(std::string_view category);

std::string LocalizeState(std::string_view state);

Wui::WuiColor StatusColor(Wui::WuiComponentStatus status, const Wui::WuiTheme& theme);

bool DetectsFullWindowOverlay(const Wui::WuiContext& ctx, size_t from);


		//
		enum RunPhaseId
		{
			kRunIdle = 0,
			kRunApproach,
			kRunClickSend,
			kRunPressHold,
			kRunRelease,
			kRunLeave,
			kRunFocusScan,
			kRunKeyEnter,     // Enter
			kRunKeySpace,     // Space
			kRunDragMove,
			kRunTypeText,
			kRunScroll,
			kRunSettle,
			kRunFinished,
		};
uint64_t NowMs();

std::string WallStamp();

const char* RunPhaseName(int phase);

uint64_t RunPhaseDurationMs(int phase);

std::string RunPhaseNote(int phase, const std::string& kind);

int StartRunPhase(const std::string& kind);

int NextRunPhase(const std::string& kind, int phase);

const char* InteractionKindId(Wui::WuiInteractionKind kind);

const char* InteractionExpectId(Wui::WuiInteractionExpect expect);

const char* InteractionPixelPhase(const std::string& kind);

Wui::WuiRect ResolveInteractionTarget(const std::string& targetId, const Wui::WuiRect& slot, const std::string& cachedId, const Wui::WuiRect& cachedRect);

std::string AccessNodeValue(Wui::WuiId id);

std::string PlayFocusName(Wui::WuiId id);

bool PointInside(const Wui::WuiRect& rect, const glm::vec2& point);

glm::vec2 LeavePoint(const Wui::WuiRect& target, const Wui::WuiRect& canvas);


	}
}
