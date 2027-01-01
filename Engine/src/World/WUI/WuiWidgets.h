#pragma once

#include "World/WUI/WuiContext.h"

namespace World::Wui
{
	// Theme mode: dark (default), light, or system.
	enum class WuiThemeMode : uint8_t
	{
		Dark = 0,
		Light = 1,
		System = 2,
	};

	// Design tokens: theme colors, metrics, and typography constants.
	struct WuiTheme
	{
		// ---- Colors: Neutral ----
		WuiColor WindowBg { 0.059f, 0.067f, 0.082f, 1.0f };      // #0F1115 Window gaps
		WuiColor PanelBg { 0.078f, 0.090f, 0.110f, 1.0f };       // #14171C
		WuiColor PanelHeader { 0.102f, 0.118f, 0.141f, 1.0f };   // #1A1E24
		WuiColor ContentBg { 0.063f, 0.075f, 0.094f, 1.0f };     // #101318 Lists and input boxes
		WuiColor HoverBg { 0.133f, 0.153f, 0.184f, 1.0f };       // #22272F
		WuiColor ActiveBg { 0.165f, 0.188f, 0.220f, 1.0f };      // #2A3038
		WuiColor Border { 0.169f, 0.192f, 0.220f, 1.0f };        // #2B3138
		WuiColor BorderStrong { 0.227f, 0.259f, 0.298f, 1.0f };  // #3A424C
		WuiColor Text { 0.843f, 0.863f, 0.890f, 1.0f };          // #D7DCE3
		WuiColor TextMuted { 0.545f, 0.584f, 0.639f, 1.0f };     // #8B95A3
		WuiColor TextDisabled { 0.353f, 0.384f, 0.427f, 1.0f };  // #5A626D
		// ---- Colors: Semantic ----
		WuiColor Accent { 0.298f, 0.553f, 1.0f, 1.0f };          // #4C8DFF
		WuiColor Success { 0.247f, 0.725f, 0.314f, 1.0f };       // #3FB950
		WuiColor Warning { 0.824f, 0.600f, 0.133f, 1.0f };       // #D29922
		WuiColor Danger { 0.973f, 0.318f, 0.286f, 1.0f };        // #F85149
		WuiColor Selection { 0.298f, 0.553f, 1.0f, 0.22f };      // Accent @22%
		WuiColor FocusRing { 0.298f, 0.553f, 1.0f, 1.0f };
		WuiColor TextBright { 1.0f, 1.0f, 1.0f, 1.0f };          // #FFFFFF Bright text highlight
		WuiColor Info { 0.22f, 0.74f, 0.97f, 1.0f };             // #38BDF8 Info and notifications
		WuiColor AxisX { 0.92f, 0.32f, 0.32f, 1.0f };            // #EB5252 X-axis indicator (red)
		WuiColor AxisY { 0.31f, 0.75f, 0.42f, 1.0f };            // #4FBF6B Y-axis indicator (green)
		WuiColor AxisZ { 0.25f, 0.53f, 0.97f, 1.0f };            // #4087F7 Z-axis indicator (blue)
		WuiColor ModalBackdrop { 0.0f, 0.0f, 0.0f, 0.65f };      // Modal window darkened backdrop
		WuiColor CardBg { 0.102f, 0.118f, 0.145f, 1.0f };        // #1A1E25 Card surfaces
		WuiColor TrackBg { 0.141f, 0.161f, 0.196f, 1.0f };       // #242932 Slider tracks and grooves
		WuiColor Transparent { 0.0f, 0.0f, 0.0f, 0.0f };         // Transparent placeholder
		// ---- Legacy / Compatibility Fields ----
		WuiColor ButtonBg { 0.133f, 0.153f, 0.184f, 1.0f };
		WuiColor ButtonHover { 0.165f, 0.188f, 0.220f, 1.0f };
		// ---- Typography & Layout Metrics ----
		float FontSizeCaption = 11.0f;
		float FontSizeSmall = 12.0f;
		float FontSizeBody = 14.0f;
		float FontSizeTitle = 15.0f;
		float FontSizeHeading = 18.0f;
		float RowHeight = 26.0f;        // Default row height (compact 22 / comfortable 30)
		float ControlHeight = 24.0f;
		float Pad = 8.0f;
		float PadSmall = 4.0f;
		float Radius = 4.0f;
		float AnimFastMs = 120.0f;
		float AnimPanelMs = 180.0f;
	};

	// Active theme and mode. WLD_UI_THEME=dark|light|system overrides default (dark).
	WLD_API const WuiTheme& CurrentTheme();
	// Resolves theme mode to active WuiTheme.
	WLD_API WuiTheme ResolveTheme(WuiThemeMode mode);
	WLD_API void SetThemeMode(WuiThemeMode mode);
	WLD_API WuiThemeMode GetThemeMode();
	// Incremented whenever theme changes; hosts check this to refresh cached themes.
	WLD_API uint32_t ThemeGeneration();
	WLD_API bool IsDarkTheme();

	WLD_API void Panel(WuiContext& ctx, const WuiRect& rect, const std::string& title, const WuiTheme& theme);
	WLD_API void Label(WuiContext& ctx, const glm::vec2& pos, const std::string& text, const WuiColor& color, float fontSize);
	inline constexpr float LabelDefaultWidth = 150.0f;
	WLD_API void LabelWithTerm(WuiContext& ctx, const glm::vec2& pos, const std::string& text, const std::string& term,
		const WuiColor& color, float fontSize, const WuiTheme& theme, float width);
	WLD_API void LabelWithTerm(WuiContext& ctx, const glm::vec2& pos, const std::string& text, const std::string& term,
		const WuiColor& color, float fontSize, const WuiTheme& theme);

	WLD_API float LabelWrapped(WuiContext& ctx, const glm::vec2& pos, const std::string& text, float maxWidth,
		const WuiColor& color, float fontSize, const WuiTheme& theme, float lineSpacing = 3.0f,
		WuiFontFamily family = WuiFontFamily::Ui);
	WLD_API float MeasureWrappedTextHeight(const std::string& text, float maxWidth, float fontSize,
		float lineSpacing = 3.0f, WuiFontFamily family = WuiFontFamily::Ui);

	WLD_API std::string EllipsizeMiddleToWidth(const WuiContext& ctx, std::string_view text, float width, float fontSize);

	WLD_API void Tooltip(WuiContext& ctx, const WuiRect& hoverRect, const std::string& text);
	WLD_API void DrawTooltip(WuiContext& ctx, const WuiTheme& theme);
	WLD_API void DrawFocusRing(WuiContext& ctx, const WuiRect& rect, WuiId id, const WuiTheme& theme,
		const WuiColor* ringColor = nullptr);

// ----------------------------------------------------------------------------
	struct WuiButtonStateColors
	{
		std::optional<WuiColor> Bg;
		std::optional<WuiColor> Border;
		std::optional<WuiColor> Text;
	};

	struct WuiButtonStyle
	{
		enum class State : uint8_t { Normal = 0, Hover = 1, Pressed = 2, Disabled = 3, Focused = 4 };
		static constexpr size_t StateCount = 5;

		float FontSize = -1.0f;
		float PaddingX = -1.0f;
		bool Bold = false;
		std::array<WuiButtonStateColors, StateCount> Colors {};
		bool Disabled = false;
	};

// ----------------------------------------------------------------------------
	struct WuiButtonResolvedStyle
	{
		WuiButtonStyle::State State = WuiButtonStyle::State::Normal;
		WuiColor Bg {};
		WuiColor Border {};
		WuiColor Text {};
		WuiColor FocusRing {};
		bool BgCovered = false;
		bool BorderCovered = false;
		bool TextCovered = false;
		bool FocusRingCovered = false;
		float PaddingX = 8.0f;
		float FontSize = 15.0f;
		bool Bold = false;
	};

	WLD_API WuiButtonResolvedStyle ResolveButtonStyle(const WuiButtonStyle* style, bool disabled, bool pressed,
		bool hovered, bool focused, const WuiColor& fallbackBg, const WuiColor& fallbackBorder,
		const WuiColor& fallbackText, const WuiColor& fallbackFocusRing);

	WLD_API bool Button(WuiContext& ctx, WuiId id, const WuiRect& rect, const std::string& label, const WuiTheme& theme,
		const WuiButtonStyle* style = nullptr);
	WLD_API bool Toggle(WuiContext& ctx, WuiId id, const WuiRect& rect, const std::string& label, const WuiTheme& theme);
	WLD_API bool TabBar(WuiContext& ctx, WuiId id, const WuiRect& rect, const std::vector<std::string>& tabs,
		int& active, const WuiTheme& theme, int* closeRequested = nullptr);
	WLD_API bool Segmented(WuiContext& ctx, WuiId id, const WuiRect& rect, const std::vector<std::string>& options,
		int& selected, const WuiTheme& theme);
	WLD_API bool Checkbox(WuiContext& ctx, WuiId id, const WuiRect& rect, const std::string& label, bool& value, const WuiTheme& theme);
	WLD_API bool Checkbox(WuiContext& ctx, WuiId id, const WuiRect& rect, const std::string& label, const std::string& term,
		bool& value, const WuiTheme& theme);
	WLD_API bool CheckboxMixed(WuiContext& ctx, WuiId id, const WuiRect& rect, const std::string& label,
		bool& value, bool mixed, const WuiTheme& theme);
	WLD_API void SliderFloat(WuiContext& ctx, WuiId id, const WuiRect& rect, float& value, float min, float max, const WuiTheme& theme);
	WLD_API bool DragFloat(WuiContext& ctx, WuiId id, const WuiRect& rect, float& value, float speed, float min, float max, const WuiTheme& theme);
	WLD_API bool DragInt(WuiContext& ctx, WuiId id, const WuiRect& rect, int64_t& value, int64_t min, int64_t max, const WuiTheme& theme);

// ----------------------------------------------------------------------------
	struct WuiNumberStyle
	{
		const char* Unit = "";
		float ValueWidth = 56.0f;
		int Decimals = 3;
		bool Steppers = false;
	};
	WLD_API bool DragBarFloat(WuiContext& ctx, WuiId id, const WuiRect& rect, float& value,
		float min, float max, const WuiTheme& theme, const WuiNumberStyle& style = {});
	WLD_API bool NumberFieldInt(WuiContext& ctx, WuiId id, const WuiRect& rect, int64_t& value,
		int64_t min, int64_t max, const WuiTheme& theme, const WuiNumberStyle& style = {});
	WLD_API bool StepperInt(WuiContext& ctx, WuiId id, const WuiRect& rect, int& value, int min, int max,
		const WuiTheme& theme, const WuiNumberStyle& style = {});
	WLD_API bool ResetDefaultButton(WuiContext& ctx, WuiId id, const WuiRect& rect, bool modified,
		const WuiTheme& theme, const std::string& label = std::string(),
		const std::string& tooltip = std::string());

// ----------------------------------------------------------------------------
	//
	WLD_API bool OpenInEditorButton(WuiContext& ctx, WuiId id, const WuiRect& rect, const WuiTheme& theme,
		bool enabled = true, const std::string& label = std::string(),
		const std::string& tooltip = std::string());

// ----------------------------------------------------------------------------
	//
	//
	// Standard property inspector layout standards:

	struct PropertyRowDesc
	{
		std::string Label;
	std::string Term;
	std::string Tooltip;
		const char* A11yKind = "label";
		std::string A11yLabel;
		std::string A11yValue;
		bool A11yEnabled = true;
		bool Enabled = true;
		bool Modified = false;
		bool InlineValue = false;
		std::string InlineValueText;
		float LabelWidth = 0.0f;
		float TrailingReserve = 0.0f;
		float FieldHeight = 0.0f;
// ----------------------------------------------------------------------------
		float LabelIndent = 0.0f;
		std::string FieldPlaceholder;
		WuiId ResetId = 0;
		bool ShowReset = false;
		bool ResetEnabled = false;
		bool ResetModified = true;
		std::string ResetLabel;
		std::string ResetTooltip;
	};

	struct PropertyRowResult
	{
	WuiRect FieldRect {};
		WuiRect ResetRect {};
		bool ResetClicked = false;
	};

	WLD_API float PropertyRowLabelWidth(const WuiRect& row);
	WLD_API float PropertyRowHeight();
	struct PropertyRowLayout
	{
		WuiRect Field {};
		WuiRect Reset {};
		float LabelWidth = 0.0f;
	};
	WLD_API PropertyRowLayout MeasurePropertyRow(const WuiRect& row, float labelWidth, bool showReset,
		float trailingReserve = 0.0f);
	WLD_API PropertyRowResult PropertyRow(WuiContext& ctx, WuiId id, const WuiRect& row,
		const PropertyRowDesc& desc, const WuiTheme& theme);

	struct PropertyGroupHeaderDesc
	{
		std::string Label;
		std::string Term;
		std::string Tooltip;
	std::string Trailing;
		std::string A11yLabel;
	std::string A11yValue;
		bool Open = false;
		bool Enabled = true;
		bool Modified = false;
		float LabelWidth = 0.0f;
		float ToggleWidth = -1.0f;
		float LabelIndent = 0.0f;
		WuiId ResetId = 0;
		bool ShowReset = false;
		bool ResetEnabled = false;
		bool ResetModified = true;
		std::string ResetLabel;
		std::string ResetTooltip;
		WuiId RemoveId = 0;
		bool ShowRemove = false;
		bool RemoveEnabled = true;
		std::string RemoveLabel;
		std::string RemoveTooltip;
	};

	struct PropertyGroupHeaderResult
	{
		bool Toggled = false;
		bool ResetClicked = false;
		bool RemoveClicked = false;
		WuiRect ResetRect {};
		WuiRect RemoveRect {};
	};

	WLD_API PropertyGroupHeaderResult PropertyGroupHeader(WuiContext& ctx, WuiId id, const WuiRect& row,
		const PropertyGroupHeaderDesc& desc, const WuiTheme& theme);

	struct CollectionRowDesc
	{
		std::string Label;
		std::string Term;
		std::string Tooltip;
		const char* A11yKind = "label";
		std::string A11yLabel;
		std::string A11yValue;
		bool A11yEnabled = true;
		bool Enabled = true;
		bool Modified = false;
		float LabelWidth = 0.0f;
		float Indent = 0.0f;
		float LabelIndent = 0.0f;
		float FieldHeight = 0.0f;
		std::string FieldPlaceholder;
		bool ActionsOutside = false;
		WuiId ResetId = 0;
		bool ShowReset = false;
		bool ResetEnabled = false;
		bool ResetModified = true;
		std::string ResetLabel;
		std::string ResetTooltip;
		WuiId RemoveId = 0;
		bool ShowRemove = false;
		bool RemoveEnabled = true;
		std::string RemoveTooltip;
		WuiId AddId = 0;
		bool ShowAdd = false;
		bool AddEnabled = true;
		std::string AddTooltip;
	};

	struct CollectionRowResult
	{
		WuiRect FieldRect {};
		WuiRect ResetRect {};
		WuiRect RemoveRect {};
		WuiRect AddRect {};
		bool ResetClicked = false;
		bool RemoveClicked = false;
		bool AddClicked = false;
	};

	WLD_API CollectionRowResult CollectionRow(WuiContext& ctx, WuiId id, const WuiRect& row,
		const CollectionRowDesc& desc, const WuiTheme& theme);

	WLD_API bool CollectionActionButton(WuiContext& ctx, WuiId id, const WuiRect& rect,
		const std::string& glyph, const std::string& tooltip, bool enabled, const WuiTheme& theme,
		bool danger = true);

	WLD_API float CollectionActionColumnWidth();

	WLD_API bool ActionButton(WuiContext& ctx, WuiId id, const WuiRect& rect, const std::string& label,
		const WuiTheme& theme, bool enabled = true, const std::string& tooltip = std::string(),
		bool danger = false);

	struct TextFieldA11y
	{
		std::string Label;
		std::string Placeholder;
	};
	WLD_API bool TextField(WuiContext& ctx, WuiId id, const WuiRect& rect, std::string& buffer, const WuiTheme& theme,
		bool* cancelledOut = nullptr, const TextFieldA11y* a11y = nullptr);
	WLD_API bool TextFieldEx(WuiContext& ctx, WuiId id, const WuiRect& rect, std::string& buffer,
		const WuiTheme& theme, const std::string& error, const TextFieldA11y* a11y = nullptr);
	WLD_API void Image(WuiContext& ctx, const WuiRect& rect, uint64_t textureId, const WuiRect& uv, const WuiTheme& theme);

// ----------------------------------------------------------------------------

	WLD_API void GradientFill(WuiContext& ctx, const WuiRect& rect, const WuiColor& topLeft, const WuiColor& topRight,
		const WuiColor& bottomRight, const WuiColor& bottomLeft);
	WLD_API void GradientFill(WuiContext& ctx, const WuiRect& rect, const WuiColor& from, const WuiColor& to,
		bool vertical = true);

// ----------------------------------------------------------------------------

	WLD_API void LineSegment(WuiContext& ctx, const glm::vec2& from, const glm::vec2& to, const WuiColor& color,
		float thickness = 1.0f);
	WLD_API void ConvexQuad(WuiContext& ctx, const std::array<glm::vec2, 4>& vertices, const WuiColor& color);

	enum class ButtonTone : uint8_t
	{
		Default = 0,
		Action,
		Muted
	};

	WLD_API bool ButtonEx(WuiContext& ctx, WuiId id, const WuiRect& rect, const std::string& label,
		const WuiTheme& theme, bool enabled = true, bool primary = false,
		const std::string& tooltip = std::string(), ButtonTone tone = ButtonTone::Default);

	// Design-space widths belong to the layout, never to the selected string.
	// A popup (or an inline search editor) measures its content independently.
	// Fill is reserved for an explicitly sized form column or table cell.
	enum class SelectorUse { Compact, Toolbar, PreviewModel, Reference, Property, Fill };
	constexpr float SelectorWidth(SelectorUse use, float available)
	{
		const float ideal = use == SelectorUse::Compact ? 112.f :
			use == SelectorUse::Toolbar ? 160.f :
			use == SelectorUse::PreviewModel ? 176.f :
			use == SelectorUse::Reference ? 240.f :
			use == SelectorUse::Fill ? available : 320.f;
		return available <= 0.f ? 0.f : (available < ideal ? available : ideal);
	}
	inline WuiRect SelectorRect(WuiRect bounds, SelectorUse use)
	{
		bounds.W = SelectorWidth(use, bounds.W);
		return bounds;
	}
	// The original entry points use Property. Layouts with adjacent actions
	// should size the group first, using SelectorRect for the trigger.
	WLD_API bool Combo(WuiContext& ctx, WuiId id, const WuiRect& rect, const std::string& label,
		const std::vector<std::string>& options, int& selected, const WuiTheme& theme,
		const std::string& displayText = std::string(), bool showAssetIcons = false);
	WLD_API bool SearchableCombo(WuiContext& ctx, WuiId id, const WuiRect& rect, const std::string& label,
		const std::vector<std::string>& options, int& selected, const WuiTheme& theme,
		const std::string& displayText = std::string(), bool showAssetIcons = false);
	WLD_API bool Combo(WuiContext& ctx, WuiId id, const WuiRect& bounds, const std::string& label,
		const std::vector<std::string>& options, int& selected, const WuiTheme& theme,
		const std::string& displayText, bool showAssetIcons, SelectorUse use);
	WLD_API bool SearchableCombo(WuiContext& ctx, WuiId id, const WuiRect& bounds, const std::string& label,
		const std::vector<std::string>& options, int& selected, const WuiTheme& theme,
		const std::string& displayText, bool showAssetIcons, SelectorUse use);
	WLD_API bool TreeNode(WuiContext& ctx, WuiId id, const WuiRect& rect, const std::string& label, bool leaf, const WuiTheme& theme);

	// Menu and popup widgets
	WLD_API bool BeginMenuBar(WuiContext& ctx, const WuiRect& rect, const WuiTheme& theme);
	WLD_API void EndMenuBar(WuiContext& ctx);
	WLD_API bool BeginMenu(WuiContext& ctx, WuiId id, const WuiRect& rect, const std::string& label, const WuiTheme& theme);
	WLD_API void EndMenu(WuiContext& ctx, WuiId id, const WuiRect& panel, const WuiTheme& theme);
	// Draws popup panel background surface (called before items to avoid covering text).
	WLD_API void DrawPanelSurface(WuiContext& ctx, const WuiRect& rect, const WuiTheme& theme);
	WLD_API bool MenuItem(WuiContext& ctx, WuiId id, const WuiRect& rect, const std::string& label, bool enabled, const WuiTheme& theme);
	// checked: renders a checkmark indicator before the label.
	WLD_API bool MenuItem(WuiContext& ctx, WuiId id, const WuiRect& rect, const std::string& label, bool checked, bool enabled, const WuiTheme& theme);
	WLD_API bool BeginModal(WuiContext& ctx, WuiId id, const std::string& title, const glm::vec2& size, WuiRect* panel, const WuiTheme& theme);
	WLD_API void EndModal(WuiContext& ctx, WuiId id);

	// Scroll area: child items are offset by -scrollY; EndScrollArea restores clipping.
	WLD_API bool BeginScrollArea(WuiContext& ctx, const WuiRect& viewport, float contentHeight, float& scrollY,
		const WuiTheme& theme, WuiId id = 0);
	WLD_API void EndScrollArea(WuiContext& ctx);

	WLD_API bool ScrollBar(WuiContext& ctx, WuiId id, const WuiRect& rect, float contentHeight, float viewportHeight,
		float& scrollY, const WuiTheme& theme, bool pageButtons = true);

	WLD_API WuiRect TableCell(const WuiRect& table, const std::vector<float>& columns, size_t row, size_t column, float rowHeight);

// ----------------------------------------------------------------------------
	WLD_API bool TableHeader(WuiContext& ctx, WuiId id, const WuiRect& table, const std::vector<std::string>& columns,
		const std::vector<float>& columnWidths, int& sortColumn, bool& ascending, const WuiTheme& theme);
	WLD_API bool ColorField(WuiContext& ctx, WuiId id, const WuiRect& rect, glm::vec4& rgba, const WuiTheme& theme);
	WLD_API bool Splitter(WuiContext& ctx, WuiId id, const WuiRect& rect, bool vertical, float& value,
		float minValue, float maxValue, const WuiTheme& theme, bool reverse = false);
	WLD_API bool Splitter(WuiContext& ctx, WuiId id, const WuiRect& rect, bool vertical, float& value,
		float minValue, float maxValue, const WuiTheme& theme, bool reverse, bool* doubleClicked);

// ----------------------------------------------------------------------------
	WLD_API bool Vec3Field(WuiContext& ctx, WuiId id, const WuiRect& rect, glm::vec3& value, float speed,
		float minValue, float maxValue, const WuiTheme& theme, int layout = 0);
	WLD_API bool Vec2Field(WuiContext& ctx, WuiId id, const WuiRect& rect, glm::vec2& value, float speed,
		float minValue, float maxValue, const WuiTheme& theme, int layout = 0);
	WLD_API bool Vec4Field(WuiContext& ctx, WuiId id, const WuiRect& rect, glm::vec4& value, float speed,
		float minValue, float maxValue, const WuiTheme& theme, int layout = 0);
	WLD_API bool EmptyState(WuiContext& ctx, const WuiRect& rect, const std::string& glyph, const std::string& title,
		const std::string& hint, const std::string& actionLabel, WuiId actionId, const WuiTheme& theme);
	WLD_API void ProgressBar(WuiContext& ctx, const WuiRect& rect, float fraction, const WuiTheme& theme,
		float radius = 3.0f);
	WLD_API void LoadingSpinner(WuiContext& ctx, const WuiRect& rect, const WuiTheme& theme,
		float speed = 5.5f, float strokeWidth = 2.5f, bool autoAdvance = true, float phaseRadians = 0.0f);

	// Standard window controls (minimize, maximize/restore, close); returns clicked button.
	enum class WindowControl : uint8_t
	{
		None = 0,
		Minimize = 1,
		Maximize = 2,
		Close = 4,
	};
	WLD_API WindowControl WindowControls(WuiContext& ctx, const WuiRect& bar, const WuiTheme& theme, bool maximized = false);
}
