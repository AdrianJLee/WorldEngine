#include "wldpch.h"
#include "World/WUI/WuiWidgets.h"
#include "World/WUI/WuiLocalization.h"
#include "World/WUI/WuiAccessibility.h"
#include "World/Core/KeyCodes.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace World::Wui
{
namespace WuiWidgetsDetail {}
using namespace WuiWidgetsDetail;
	namespace WuiWidgetsDetail
	{
void RegisterAccessNode(WuiId id, const char* kind, const WuiRect& rect, const std::string& label, const std::string& value, bool enabled = true, bool interactive = true, bool focused = false, const std::string& tooltip = std::string(), bool localized = false);

std::string FloatToText(float value);


		constexpr float kFocusRingCoreAlpha = 0.72f;
		constexpr float kFocusRingCoreThickness = 1.25f;
		constexpr float kFocusRingGlowAlpha = 0.16f;
		constexpr float kFocusRingGlowThickness = 2.5f;
		constexpr float kFocusRingGlowInset = 1.5f;
		constexpr int kColorDragNone = 0;
		constexpr int kColorDragSv = 1;
		constexpr int kColorDragHue = 2;
		constexpr int kColorDragAlpha = 3;

		struct WuiScrollBarState
		{
			bool Dragging = false;
			float GrabOffset = 0.0f;
		};
void AppendUtf8(std::string& buffer, uint32_t codepoint);

void PopUtf8(std::string& buffer);

WuiId DerivedChildId(WuiId parent, const char* category, size_t index);

WuiId ComboOptionId(WuiId comboId, size_t index);

void PushLineQuad(WuiContext& ctx, glm::vec2 from, glm::vec2 to, float thickness, const WuiColor& color);

std::string EllipsizeToWidth(const WuiContext& ctx, std::string_view text, float maxWidth, float fontSize);


	}
void DrawPanelSurface(WuiContext& ctx, const WuiRect& rect, const WuiTheme& theme);
void RecordAutoPopupRect(WuiContext& ctx, const WuiRect& rect);

void Panel(WuiContext& ctx, const WuiRect& rect, const std::string& title, const WuiTheme& theme);

void Label(WuiContext& ctx, const glm::vec2& pos, const std::string& text, const WuiColor& color, float fontSize);

void LabelWithTerm(WuiContext& ctx, const glm::vec2& pos, const std::string& text, const std::string& term, const WuiColor& color, float fontSize, const WuiTheme& theme);

void LabelWithTerm(WuiContext& ctx, const glm::vec2& pos, const std::string& text, const std::string& term, const WuiColor& color, float fontSize, const WuiTheme& theme, float width);

float LabelWrapped(WuiContext& ctx, const glm::vec2& pos, const std::string& text, float maxWidth,
	const WuiColor& color, float fontSize, const WuiTheme& theme, float lineSpacing,
	WuiFontFamily family);
float MeasureWrappedTextHeight(const std::string& text, float maxWidth, float fontSize,
	float lineSpacing, WuiFontFamily family);


	namespace WuiWidgetsDetail
	{
std::vector<std::string> WrapTooltipText(WuiContext& ctx, const std::string& text, float fontSize, float maxWidth);


		//
		//
		struct WuiDeferredPopupLayer
		{
			uint64_t Frame = 0;
			std::vector<WuiDrawCommand> Commands;
		};
WuiDeferredPopupLayer& DeferredPopupLayer(WuiContext& ctx);


		class WuiDeferredPopupScope
		{
		public:
			explicit WuiDeferredPopupScope(WuiContext& ctx) : m_Ctx(ctx)
			{
				m_Ctx.PushOverlay();
				m_Commands = &m_Ctx.Commands();
				m_Mark = m_Commands->size();
			}

			~WuiDeferredPopupScope()
			{
				Collect();
			}

			void Collect()
			{
				if (m_Commands == nullptr)
					return;
				std::vector<WuiDrawCommand>& deferred = DeferredPopupLayer(m_Ctx).Commands;
				deferred.insert(deferred.end(), m_Commands->begin() + m_Mark, m_Commands->end());
				m_Commands->resize(m_Mark);
				m_Commands = nullptr;
				m_Ctx.PopOverlay();
			}

		private:
			WuiContext& m_Ctx;
			std::vector<WuiDrawCommand>* m_Commands = nullptr;
			size_t m_Mark = 0;
		};
void FlushDeferredPopupDraws(WuiContext& ctx);

	}
void Tooltip(WuiContext& ctx, const WuiRect& hoverRect, const std::string& text);

void DrawTooltip(WuiContext& ctx, const WuiTheme& theme);

void DrawFocusRing(WuiContext& ctx, const WuiRect& rect, WuiId id, const WuiTheme& theme, const WuiColor* ringColor);

WuiButtonResolvedStyle ResolveButtonStyle(const WuiButtonStyle* style, bool disabled, bool pressed, bool hovered, bool focused, const WuiColor& fallbackBg, const WuiColor& fallbackBorder, const WuiColor& fallbackText, const WuiColor& fallbackFocusRing);

bool Button(WuiContext& ctx, WuiId id, const WuiRect& rect, const std::string& label, const WuiTheme& theme, const WuiButtonStyle* style);

bool ButtonEx(WuiContext& ctx, WuiId id, const WuiRect& rect, const std::string& label, const WuiTheme& theme, bool enabled, bool primary, const std::string& tooltip);

bool Toggle(WuiContext& ctx, WuiId id, const WuiRect& rect, const std::string& label, const WuiTheme& theme);

bool TabBar(WuiContext& ctx, WuiId id, const WuiRect& rect, const std::vector<std::string>& tabs, int& active, const WuiTheme& theme, int* closeRequested);

bool Segmented(WuiContext& ctx, WuiId id, const WuiRect& rect, const std::vector<std::string>& options, int& selected, const WuiTheme& theme);

bool Checkbox(WuiContext& ctx, WuiId id, const WuiRect& rect, const std::string& label, bool& value, const WuiTheme& theme);

bool Checkbox(WuiContext& ctx, WuiId id, const WuiRect& rect, const std::string& label, const std::string& term, bool& value, const WuiTheme& theme);

bool CheckboxMixed(WuiContext& ctx, WuiId id, const WuiRect& rect, const std::string& label, bool& value, bool mixed, const WuiTheme& theme);

void SliderFloat(WuiContext& ctx, WuiId id, const WuiRect& rect, float& value, float min, float max, const WuiTheme& theme);


	namespace WuiWidgetsDetail
	{
		struct NumericDragState
		{
			bool Editing = false;
			bool Dragging = false;
			std::string Buffer;
			float DragStartX = 0;
		};
	}

	namespace WuiWidgetsDetail
	{
		struct WuiEditState
		{
			int Cursor = -1;
			int SelStart = -1;
			int SelEnd = -1;
			int DragAnchor = -1;
			float ScrollX = 0.0f;
			bool MouseSelecting = false;
			bool WasFocused = false;
		};
		struct WuiNumericState
		{
			bool Pressed = false;
			bool Dragging = false;
			bool Editing = false;
			float PressX = 0;
			double PressValue = 0;
			std::string Buffer;
			int Cursor = -1;
			int SelStart = -1;
			int SelEnd = -1;
			int DragAnchor = -1;
			float ScrollX = 0.0f;
			bool MouseSelecting = false;
			bool PressOnValue = false;
			int ErrorFrames = 0;
		};
int Utf8Count(std::string_view text);

size_t Utf8Offset(std::string_view text, int cursor);

int CursorAtX(const WuiContext& ctx, std::string_view text, float localX, float fontSize,
	WuiFontFamily family = WuiFontFamily::Ui);

std::pair<int, int> WordRangeAtCursor(std::string_view text, int cursor);

float ComputeTextBoxOriginX(const WuiContext& ctx, std::string_view text, float areaX, float areaWidth,
	float fontSize, float scrollX, bool rightAlign);

void HandleTextBoxMouse(WuiContext& ctx, const WuiRect& hitRect, float textOriginX, float fontSize,
	bool selectAllOnDoubleClick, std::string_view buffer, int& cursor, int& selStart, int& selEnd,
	int& dragAnchor, bool& mouseSelecting, bool allowShiftExtend);

float UpdateTextBoxScrollX(const WuiContext& ctx, std::string_view buffer, float areaWidth, float fontSize,
	float prevScrollX, int cursor, bool focused, bool rightAlign);

void InsertUtf8At(std::string& text, size_t offset, uint32_t codepoint);

void EraseBefore(std::string& text, int& cursor);

void EraseAt(std::string& text, int cursor);

bool EditUpdate(WuiContext& ctx, std::string& buffer, int& cursor, int& selStart, int& selEnd, bool& submitted, bool& cancelled);

void PushTextFieldCommand(WuiContext& ctx, const WuiRect& rect, const std::string& text, const WuiTheme& theme, bool focused, bool hovered, int selStart, int selEnd);

std::string TrimNumberText(std::string text);

std::string FormatFloatDisplay(float value, int decimals);

bool ParseFloatText(const std::string& text, float* out);

bool ParseIntText(const std::string& text, int64_t* out);

void BeginNumericEdit(WuiContext& ctx, WuiNumericState& state, WuiId id, const std::string& text);

void EndNumericEdit(WuiNumericState& state);

void PushNumericTextCommand(WuiContext& ctx, const WuiRect& outerRect, const WuiRect& textArea,
	const std::string& text, const WuiTheme& theme, int cursor, int selStart, int selEnd,
	float scrollX, bool editing, bool rightAlign, const WuiColor& color);

	}
bool DragFloat(WuiContext& ctx, WuiId id, const WuiRect& rect, float& value, float speed, float min, float max, const WuiTheme& theme);

bool DragInt(WuiContext& ctx, WuiId id, const WuiRect& rect, int64_t& value, int64_t min, int64_t max, const WuiTheme& theme);

bool DragBarFloat(WuiContext& ctx, WuiId id, const WuiRect& rect, float& value, float min, float max, const WuiTheme& theme, const WuiNumberStyle& style);


	namespace WuiWidgetsDetail
	{
bool IntNumberFieldCore(WuiContext& ctx, WuiId id, const WuiRect& rect, int64_t& value, int64_t min, int64_t max, const WuiTheme& theme, const WuiNumberStyle& style, bool steppers, const char* kind);

	}
bool NumberFieldInt(WuiContext& ctx, WuiId id, const WuiRect& rect, int64_t& value, int64_t min, int64_t max, const WuiTheme& theme, const WuiNumberStyle& style);

bool StepperInt(WuiContext& ctx, WuiId id, const WuiRect& rect, int& value, int min, int max, const WuiTheme& theme, const WuiNumberStyle& style);

bool ResetDefaultButton(WuiContext& ctx, WuiId id, const WuiRect& rect, bool modified, const WuiTheme& theme, const std::string& label, const std::string& tooltip);


	namespace WuiWidgetsDetail
	{
		constexpr float kPropertyRowHeight = 24.0f;
		constexpr float kPropertyFieldHeight = 20.0f;
		constexpr float kPropertyActionWidth = 24.0f;
		constexpr float kPropertyActionGap = 2.0f;
		constexpr float kPropertyLabelMaxWidth = 140.0f;
		constexpr float kPropertyLabelSize = 13.0f;
		constexpr float kPropertyActionGlyphSize = 13.0f;
		constexpr float kPropertyDotSize = 4.0f;
		constexpr float kPropertyLabelTextX = 8.0f;
		constexpr float kPropertyFieldGutter = 4.0f;
		// All property value columns remain vertically aligned in the panel hierarchy.
		constexpr float kPropertyIndentStep = 12.0f;
		constexpr float kPropertyPlaceholderPadX = 8.0f;
void RegisterRowNode(WuiId id, const char* kind, const WuiRect& rect, const std::string& label, const std::string& value, bool enabled, bool interactive, bool focused, const std::string& tooltip);

float RowLabelWidth(const WuiRect& row, float requested);

WuiRect InsideActionRect(const WuiRect& row, int index);

WuiRect OutsideActionRect(const WuiRect& row, int index);

const char* RowExpandMarker(bool open);


		constexpr float kPropertyExpandMarkerAdvance = 13.0f;
void DrawRowIndentGuide(WuiContext& ctx, const WuiRect& row, float labelIndent, const WuiTheme& theme);

void DrawRowLabel(WuiContext& ctx, const WuiRect& row, const std::string& label, const std::string& term, bool open, bool expandable, const WuiColor& color, float labelWidth, const WuiTheme& theme, float labelIndent = 0.0f);

void DrawModifiedDot(WuiContext& ctx, const WuiRect& row, const WuiTheme& theme);

void RowHoverBackdrop(WuiContext& ctx, const WuiRect& row, bool hovered, bool enabled, const WuiTheme& theme);

bool RowActionButton(WuiContext& ctx, WuiId id, const WuiRect& rect, const std::string& glyph, const std::string& a11yLabel, const std::string& tooltip, bool enabled, const WuiTheme& theme, bool danger);

	}
float PropertyRowLabelWidth(const WuiRect& row);

float PropertyRowHeight();

PropertyRowLayout MeasurePropertyRow(const WuiRect& row, float labelWidth, bool showReset,
	float trailingReserve);

float CollectionActionColumnWidth();

PropertyRowResult PropertyRow(WuiContext& ctx, WuiId id, const WuiRect& row, const PropertyRowDesc& desc, const WuiTheme& theme);

PropertyGroupHeaderResult PropertyGroupHeader(WuiContext& ctx, WuiId id, const WuiRect& row, const PropertyGroupHeaderDesc& desc, const WuiTheme& theme);

CollectionRowResult CollectionRow(WuiContext& ctx, WuiId id, const WuiRect& row, const CollectionRowDesc& desc, const WuiTheme& theme);

bool CollectionActionButton(WuiContext& ctx, WuiId id, const WuiRect& rect, const std::string& glyph, const std::string& tooltip, bool enabled, const WuiTheme& theme, bool danger);

bool ActionButton(WuiContext& ctx, WuiId id, const WuiRect& rect, const std::string& label, const WuiTheme& theme, bool enabled, const std::string& tooltip, bool danger);

bool OpenInEditorButton(WuiContext& ctx, WuiId id, const WuiRect& rect, const WuiTheme& theme, bool enabled, const std::string& label, const std::string& tooltip);


	namespace WuiWidgetsDetail
	{
bool TextFieldCore(WuiContext& ctx, WuiId id, const WuiRect& rect, std::string& buffer, const WuiTheme& theme, bool* cancelledOut, const std::string& error, const TextFieldA11y* a11y = nullptr);

	}
bool TextField(WuiContext& ctx, WuiId id, const WuiRect& rect, std::string& buffer, const WuiTheme& theme, bool* cancelledOut, const TextFieldA11y* a11y);

bool TextFieldEx(WuiContext& ctx, WuiId id, const WuiRect& rect, std::string& buffer, const WuiTheme& theme, const std::string& error, const TextFieldA11y* a11y);

void Image(WuiContext& ctx, const WuiRect& rect, uint64_t textureId, const WuiRect& uv, const WuiTheme& theme);

void GradientFill(WuiContext& ctx, const WuiRect& rect, const WuiColor& topLeft, const WuiColor& topRight, const WuiColor& bottomRight, const WuiColor& bottomLeft);

void GradientFill(WuiContext& ctx, const WuiRect& rect, const WuiColor& from, const WuiColor& to, bool vertical);

void LineSegment(WuiContext& ctx, const glm::vec2& from, const glm::vec2& to, const WuiColor& color, float thickness);
void ConvexQuad(WuiContext& ctx, const std::array<glm::vec2, 4>& vertices, const WuiColor& color);

std::string EllipsizeMiddleToWidth(const WuiContext& ctx, std::string_view text, float width, float fontSize);

bool Combo(WuiContext& ctx, WuiId id, const WuiRect& rect, const std::string& label, const std::vector<std::string>& options, int& selected, const WuiTheme& theme, const std::string& displayText, bool showAssetIcons);

bool SearchableCombo(WuiContext& ctx, WuiId id, const WuiRect& rect, const std::string& label, const std::vector<std::string>& options, int& selected, const WuiTheme& theme, const std::string& displayText, bool showAssetIcons);

bool TreeNode(WuiContext& ctx, WuiId id, const WuiRect& rect, const std::string& label, bool leaf, const WuiTheme& theme);

bool BeginMenuBar(WuiContext& ctx, const WuiRect& rect, const WuiTheme& theme);

void EndMenuBar(WuiContext& ctx);

bool BeginMenu(WuiContext& ctx, WuiId id, const WuiRect& rect, const std::string& label, const WuiTheme& theme);

void EndMenu(WuiContext& ctx, WuiId id, const WuiRect& panel, const WuiTheme& theme);

bool MenuItem(WuiContext& ctx, WuiId id, const WuiRect& rect, const std::string& label, bool enabled, const WuiTheme& theme);

bool MenuItem(WuiContext& ctx, WuiId id, const WuiRect& rect, const std::string& label, bool checked, bool enabled, const WuiTheme& theme);

bool BeginModal(WuiContext& ctx, WuiId id, const std::string& title, const glm::vec2& size, WuiRect* panel, const WuiTheme& theme);

void EndModal(WuiContext& ctx, WuiId id);

bool BeginScrollArea(WuiContext& ctx, const WuiRect& viewport, float contentHeight, float& scrollY, const WuiTheme& theme, WuiId id);

void EndScrollArea(WuiContext& ctx);

bool ScrollBar(WuiContext& ctx, WuiId id, const WuiRect& rect, float contentHeight, float viewportHeight, float& scrollY, const WuiTheme& theme, bool pageButtons);

WuiRect TableCell(const WuiRect& table, const std::vector<float>& columns, size_t row, size_t column, float rowHeight);


	namespace WuiWidgetsDetail
	{
		struct WuiColorFieldState
		{
			std::string Hex;
			bool Initialized = false;
			float H = 0.0f;
			float S = 0.0f;
			float V = 1.0f;
			bool HsvValid = false;
			int DragTarget = 0;
		};

		struct WuiSplitterState
		{
			bool Dragging = false;
			float PressValue = 0.0f;
			float PressAxis = 0.0f;
		};

		constexpr float kColorSwatchWidth = 6.0f;
		constexpr float kColorCheckerSize = 4.0f;
		constexpr float kColorSwatchInset = 3.0f;
		constexpr float kColorPopupWidth = 236.0f;
		constexpr float kColorPopupHeight = 348.0f;
		constexpr float kColorSvHeight = 110.0f;
		constexpr float kColorBarHeight = 12.0f;
		constexpr float kColorPresetCell = 18.0f;
		constexpr int kColorPresetColumns = 10;
		constexpr int kColorPresetRows = 2;
		constexpr float kColorHexRowHeight = 22.0f;
		constexpr float kColorChannelRowHeight = 22.0f;
		constexpr float kColorChannelLabelWidth = 14.0f;
		constexpr float kColorChannelValueWidth = 40.0f;

		// Preset color palette: row 1 = greyscale/neutral, row 2 = vibrant colors
		const glm::vec3 kColorPresets[kColorPresetColumns * kColorPresetRows] = {
			{ 0.00f, 0.00f, 0.00f }, { 1.00f, 1.00f, 1.00f }, { 0.50f, 0.50f, 0.50f }, { 0.25f, 0.25f, 0.25f },
			{ 0.75f, 0.75f, 0.75f }, { 1.00f, 0.27f, 0.23f }, { 1.00f, 0.62f, 0.04f }, { 1.00f, 0.84f, 0.25f },
			{ 0.25f, 0.86f, 0.35f }, { 0.29f, 0.62f, 1.00f },
			{ 0.00f, 0.42f, 0.72f }, { 0.20f, 0.80f, 0.85f }, { 0.55f, 0.35f, 0.95f }, { 0.95f, 0.35f, 0.65f },
			{ 0.55f, 0.27f, 0.07f }, { 0.55f, 0.55f, 0.30f }, { 0.30f, 0.45f, 0.35f }, { 0.95f, 0.95f, 0.90f },
			{ 0.10f, 0.05f, 0.15f }, { 0.65f, 0.15f, 0.15f },
		};
glm::vec3 ColorToHsv(const glm::vec3& rgb);

glm::vec3 HsvToColor(const glm::vec3& hsv);

WuiColor ToWuiColor(const glm::vec3& rgb, float alpha = 1.0f);


		constexpr float kSplitterHitWidth = 6.0f;
		constexpr float kSplitterLineWidth = 1.0f;

		constexpr float kTableSortArrowReserve = 14.0f;
std::string FormatColorHex(const glm::vec4& rgba);

bool ParseColorHex(std::string_view text, glm::vec4& out);

bool SameColor(const glm::vec4& a, const glm::vec4& b);

	}
bool TableHeader(WuiContext& ctx, WuiId id, const WuiRect& table, const std::vector<std::string>& columns, const std::vector<float>& columnWidths, int& sortColumn, bool& ascending, const WuiTheme& theme);

bool ColorField(WuiContext& ctx, WuiId id, const WuiRect& rect, glm::vec4& rgba, const WuiTheme& theme);

bool Splitter(WuiContext& ctx, WuiId id, const WuiRect& rect, bool vertical, float& value, float minValue, float maxValue, const WuiTheme& theme);


	namespace WuiWidgetsDetail
	{
		struct WuiVecFieldState
		{
			bool Pressed = false;
			bool Dragging = false;
			bool Editing = false;
			int Axis = 0;
			float PressX = 0.0f;
			float PressValue = 0.0f;
			std::string Buffer;
			int Cursor = -1;
			int SelStart = -1;
			int SelEnd = -1;
			int DragAnchor = -1;
			float ScrollX = 0.0f;
			bool MouseSelecting = false;
		};

		constexpr float kVecAxisLabelWidth = 12.0f;
		constexpr float kEmptyStateSideMargin = 24.0f;
		constexpr float kEmptyStateButtonPad = 24.0f;
std::string VecAxisText(float value);

std::string VecFieldText(const float* value, int count);


		const char* const kVec2AxisLabels[2] = { "X", "Y" };
		const char* const kVec3AxisLabels[3] = { "X", "Y", "Z" };
		const char* const kVec4AxisLabels[4] = { "X", "Y", "Z", "W" };
	}
bool VecFieldCore(WuiContext& ctx, WuiId id, const WuiRect& rect, float* value, int count, int columns, const char* roleKind, const char* axisKind, const char* const* axisLabels, float speed, float minValue, float maxValue, const WuiTheme& theme, int layout);

bool Vec2Field(WuiContext& ctx, WuiId id, const WuiRect& rect, glm::vec2& value, float speed, float minValue, float maxValue, const WuiTheme& theme, int layout);

bool Vec3Field(WuiContext& ctx, WuiId id, const WuiRect& rect, glm::vec3& value, float speed, float minValue, float maxValue, const WuiTheme& theme, int layout);

bool Vec4Field(WuiContext& ctx, WuiId id, const WuiRect& rect, glm::vec4& value, float speed, float minValue, float maxValue, const WuiTheme& theme, int layout);

bool EmptyState(WuiContext& ctx, const WuiRect& rect, const std::string& glyph, const std::string& title, const std::string& hint, const std::string& actionLabel, WuiId actionId, const WuiTheme& theme);

WindowControl WindowControls(WuiContext& ctx, const WuiRect& bar, const WuiTheme& theme, bool maximized);

}
