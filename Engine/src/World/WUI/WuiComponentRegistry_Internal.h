#include "wldpch.h"

#include "World/WUI/WuiComponentRegistry.h"

#include "World/WUI/WuiAccessibility.h"
#include "World/WUI/WuiCodeEditor.h"
#include "World/WUI/WuiContext.h"
#include "World/WUI/WuiTextBuffer.h"
#include "World/WUI/WuiTexturePicker.h"
#include "World/WUI/WuiWidget.h"
#include "World/WUI/WuiWidgets.h"
#include "World/WUI/Widgets/WuiChrome.h"
#include "World/WUI/Widgets/WuiControls.h"

#include "World/Core/Log.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <initializer_list>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

//

namespace World::Wui
{
namespace WuiComponentRegistryDetail {}
using namespace WuiComponentRegistryDetail;
	namespace WuiComponentRegistryDetail
	{
		using Property = WuiComponentProperty;
		using State = WuiComponentState;
		using Interaction = WuiComponentInteraction;
float ClampFloat(float value, float low, float high);

const std::string* FindProperty(const WuiComponentDraw& draw, const char* name);

std::string TrimmedLower(const std::string& text);

std::optional<bool> BoolOverride(const WuiComponentDraw& draw, const char* name);

bool BoolProperty(const WuiComponentDraw& draw, const char* name, bool fallback);

std::optional<float> FloatOverride(const WuiComponentDraw& draw, const char* name);

std::optional<int64_t> IntOverride(const WuiComponentDraw& draw, const char* name);

std::string TextProperty(const WuiComponentDraw& draw, const char* name, const std::string& fallback);

bool IsChinese(const WuiComponentDraw& draw);

std::string LocalizedText(const WuiComponentDraw& draw, const char* name, const char* english, const char* chinese);

std::vector<std::string> OptionList(const WuiComponentDraw& draw, const char* name, std::initializer_list<const char*> defaults);


		struct FloatSlot
		{
			float Value = 0.0f;
			std::string Applied;
			bool Initialized = false;
		};

		struct IntSlot
		{
			int64_t Value = 0;
			std::string Applied;
			bool Initialized = false;
		};

		struct BoolSlot
		{
			bool Value = false;
			std::string Applied;
			bool Initialized = false;
		};

		struct TextSlot
		{
			std::string Value;
			std::string Applied;
			bool Initialized = false;
		};

		struct ColorSlot
		{
			glm::vec4 Value { 0.30f, 0.55f, 1.00f, 1.00f };
			std::string Applied;
			bool Initialized = false;
		};
int HexDigit(char ch);

bool ParseHexColor(const std::string& text, glm::vec4& out);

bool& BoolState(WuiContext& ctx, const char* slot, bool initial);

float& DrivenFloat(WuiContext& ctx, const char* slot, const WuiComponentDraw& draw, const char* name, float initial, float min, float max);

int64_t& DrivenInt(WuiContext& ctx, const char* slot, const WuiComponentDraw& draw, const char* name, int64_t initial, int64_t min, int64_t max);

std::string& DrivenText(WuiContext& ctx, const char* slot, const WuiComponentDraw& draw, const char* name, const std::string& initial);

glm::vec4& DrivenColor(WuiContext& ctx, const char* slot, const WuiComponentDraw& draw, const char* name, const glm::vec4& initial);

bool StateIs(const WuiComponentDraw& draw, std::initializer_list<const char*> states);


		struct Slot
		{
			WuiRect Rect {};
			float Scale = 1.0f;
			float Density = 1.0f;
		};
Slot Canvas(const WuiComponentDraw& draw, const WuiTheme& theme, float preferredWidth, float preferredHeight = 0.0f);

WuiId ShellId(const char* componentId);

WuiId BeginShowcase(const WuiComponentDraw& draw, const char* componentId, const char* displayName, const WuiRect& rect);


		class PseudoState
		{
		public:
			PseudoState(const WuiComponentDraw& draw, WuiId focusId, const WuiRect& rect, bool allowPress = false)
				: m_Context(*draw.Context), m_SavedInput(draw.Context->Input()), m_SavedFocus(draw.Context->Focus())
			{
				if (draw.RouteRealInput)
					return;
				const bool hover = draw.State == "hover" || (allowPress && draw.State == "pressed");
				if (hover)
					m_Context.Input().MousePos = { rect.X + rect.W * 0.5f, rect.Y + rect.H * 0.5f };
				const bool pressedVisual = allowPress && draw.State == "pressed";
				if (pressedVisual)
					m_Context.Input().MouseDown[0] = true;
				else
				{
					m_Context.Input().MouseDown[0] = false;
					m_Context.Input().MouseDown[1] = false;
					m_Context.Input().MouseDown[2] = false;
				}
				if (focusId != 0 && draw.State == "focus")
					m_Context.SetFocus(focusId);
				for (int button = 0; button < 3; ++button)
				{
					m_Context.Input().MouseClicked[button] = false;
					m_Context.Input().MouseReleased[button] = false;
					m_Context.Input().MouseDoubleClicked[button] = false;
				}
			}

			~PseudoState()
			{
				m_Context.Input() = m_SavedInput;
				m_Context.SetFocus(m_SavedFocus);
			}

			PseudoState(const PseudoState&) = delete;
			PseudoState& operator=(const PseudoState&) = delete;

		private:
			WuiContext& m_Context;
			WuiInputState m_SavedInput;
			WuiId m_SavedFocus = 0;
		};
WuiTheme DisabledTheme(const WuiTheme& theme);

bool DisabledFor(const WuiComponentDraw& draw, const char* property = "disabled");

WuiTheme ThemedFor(const WuiComponentDraw& draw, const WuiTheme& theme, const char* property = "disabled");

std::string MaybeLongText(const WuiComponentDraw& draw, const std::string& text);


		struct Vec3Slot
		{
			glm::vec3 Value { 0.0f, 0.0f, 0.0f };
			std::string Applied;
			bool Initialized = false;
		};
glm::vec3& DrivenVec3(WuiContext& ctx, const char* slot, const WuiComponentDraw& draw, const char* name, const glm::vec3& initial);


		struct VecNSlot
		{
			glm::vec4 Value { 0.0f, 0.0f, 0.0f, 0.0f };
			std::string Applied;
			bool Initialized = false;
		};
glm::vec4& DrivenVecN(WuiContext& ctx, const char* slot, const WuiComponentDraw& draw, const char* name, int count, const glm::vec4& initial);


		const char* const kButtonStateSuffix[] = { "default", "hover", "pressed", "disabled", "focus" };
std::optional<WuiColor> ColorOverride(const WuiComponentDraw& draw, const char* channel, const char* state);

WuiButtonStyle ButtonStyle(const WuiComponentDraw& draw);

void PreferredSizeOverride(const WuiComponentDraw& draw, float& width, float& height);

void ShowButton(const WuiComponentDraw& draw);

void ShowIconButton(const WuiComponentDraw& draw);

void ShowResetDefaultButton(const WuiComponentDraw& draw);

void ShowOpenInEditorButton(const WuiComponentDraw& draw);

void ShowToggle(const WuiComponentDraw& draw);

void ShowSegmented(const WuiComponentDraw& draw);

void ShowCheckbox(const WuiComponentDraw& draw);

void ShowCheckboxMixed(const WuiComponentDraw& draw);

void ShowSliderFloat(const WuiComponentDraw& draw);

void ShowDragFloat(const WuiComponentDraw& draw);

void ShowDragBarFloat(const WuiComponentDraw& draw);

void ShowNumberFieldInt(const WuiComponentDraw& draw);

void ShowStepperInt(const WuiComponentDraw& draw);

void ShowTextField(const WuiComponentDraw& draw);

void ShowTextFieldError(const WuiComponentDraw& draw);

void ShowComboImpl(const WuiComponentDraw& draw, const char* componentId, const char* displayName, bool searchable);

void ShowCombo(const WuiComponentDraw& draw);

void ShowSearchableCombo(const WuiComponentDraw& draw);

WuiTexturePickerState TexturePickerState(const std::string& text);

void ShowTexturePicker(const WuiComponentDraw& draw);

void ShowColorField(const WuiComponentDraw& draw);

void ShowVec3Field(const WuiComponentDraw& draw);

void ShowVec2Field(const WuiComponentDraw& draw);

void ShowVec4Field(const WuiComponentDraw& draw);

void ShowSearchField(const WuiComponentDraw& draw);

void ShowSplitter(const WuiComponentDraw& draw);

void ShowTabs(const WuiComponentDraw& draw);

void ShowTreeNode(const WuiComponentDraw& draw);

void ShowTreeView(const WuiComponentDraw& draw);

void ShowListView(const WuiComponentDraw& draw);

void ShowGridView(const WuiComponentDraw& draw);

void ShowTableHeader(const WuiComponentDraw& draw);

void ShowScrollArea(const WuiComponentDraw& draw);

void ShowModal(const WuiComponentDraw& draw);

void ShowSectionHeader(const WuiComponentDraw& draw);

void ShowTooltip(const WuiComponentDraw& draw);

void ShowBreadcrumb(const WuiComponentDraw& draw);

void ShowContextMenu(const WuiComponentDraw& draw);

void ShowEmptyState(const WuiComponentDraw& draw);

void ShowProgress(const WuiComponentDraw& draw);

void ShowSpinner(const WuiComponentDraw& draw);

void ShowPlot(const WuiComponentDraw& draw);

void ShowCodeEditor(const WuiComponentDraw& draw);

void PaintRetained(const WuiComponentDraw& draw, const WuiWidgetPtr& root, const WuiRect& rect);

WuiWidgetPtr RetainedLabel(const std::string& text, float fontSize, const WuiColor& color, bool bold = false);

void ShowSeparator(const WuiComponentDraw& draw);

void ShowLabel(const WuiComponentDraw& draw);

void ShowImage(const WuiComponentDraw& draw);

void ShowBadge(const WuiComponentDraw& draw);

void ShowIcon(const WuiComponentDraw& draw);

void ShowBox(const WuiComponentDraw& draw);

void ShowSpacer(const WuiComponentDraw& draw);

void ShowListRow(const WuiComponentDraw& draw);

void ShowGradient(const WuiComponentDraw& draw);

void ShowLineSegment(const WuiComponentDraw& draw);

void ShowCollapsibleHeader(const WuiComponentDraw& draw);

void ShowButtonEx(const WuiComponentDraw& draw);

std::string FloatText3(float value);

void ShowPropertyRow(const WuiComponentDraw& draw);

void ShowPropertyGroupHeader(const WuiComponentDraw& draw);

void ShowCollectionRow(const WuiComponentDraw& draw);

void ShowCollectionActionButton(const WuiComponentDraw& draw);

void ShowScrollBar(const WuiComponentDraw& draw);


		struct RegistryStore
		{
			std::vector<WuiComponentDesc> Items;
			std::unordered_map<std::string, size_t> Index;
			bool Sorted = true;
		};
RegistryStore& Store();

void EnsureSorted(RegistryStore& store);


		void RegisterBuiltins();
std::once_flag& BuiltinsOnce();

	}
bool ParseComponentColor(const std::string& text, WuiColor& out);

bool ParseComponentSize(const std::string& text, float& width, float& height);


	namespace WuiComponentRegistryDetail
	{
std::string FormatColorChannel(float value);

std::string FormatDimension(float value);

	}
std::string FormatComponentColor(const WuiColor& color);

std::string FormatComponentSize(float width, float height);


	namespace WuiComponentRegistryDetail
	{
Property PropBool(const char* name);

Property PropFloat(const char* name, float min, float max, float step);

Property PropInt(const char* name, float min, float max, float step);

Property PropText(const char* name, const char* sample);

Property Grouped(Property property, WuiComponentPropertyGroup group, const char* doc);

Property UnitOf(Property property, const char* unit);

Property NumberDefault(Property property, float value);

Property PropColor(const char* name, const char* defaultText, bool stateScoped, const char* doc);

Property PropSize2(const char* name, float width, float height, const char* doc);

Interaction Item(WuiInteractionKind kind, const char* targetId, WuiInteractionExpect expect, const char* steps, const char* note);

const char* StateLabel(const std::string& id);

std::vector<State> StateList(std::initializer_list<const char*> ids);

std::vector<std::string> A11yIds(std::initializer_list<const char*> ids);

std::vector<std::string> ShellIds(const char* componentId);

WuiComponentDesc Desc(const char* id, const char* typeName, const char* displayName, const char* category, WuiComponentStatus status, const char* sourceFile, const char* a11yNotes, const char* sizeNotes, std::vector<std::string> extraA11yIds, std::vector<State> states, std::vector<Property> properties, void (*showcase)(const WuiComponentDraw&), std::vector<Interaction> interactions = {});

void RegisterBuiltins();

	}
}
