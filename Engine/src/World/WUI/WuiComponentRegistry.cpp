#include "WuiComponentRegistry_Internal.h"

namespace World::Wui
{

using namespace WuiComponentRegistryDetail;

namespace WuiComponentRegistryDetail
{


float ClampFloat(float value, float low, float high){
			return value < low ? low : (value > high ? high : value);
		}


const std::string* FindProperty(const WuiComponentDraw& draw, const char* name){
			for (const std::pair<std::string, std::string>& entry : draw.Properties)
				if (entry.first == name)
					return &entry.second;
			return nullptr;
		}


std::string TrimmedLower(const std::string& text){
			size_t begin = 0;
			size_t end = text.size();
			while (begin < end && (text[begin] == ' ' || text[begin] == '\t' || text[begin] == '\r' || text[begin] == '\n'))
				++begin;
			while (end > begin && (text[end - 1] == ' ' || text[end - 1] == '\t' || text[end - 1] == '\r' || text[end - 1] == '\n'))
				--end;
			std::string out = text.substr(begin, end - begin);
			for (char& ch : out)
				if (ch >= 'A' && ch <= 'Z')
					ch = static_cast<char>(ch - 'A' + 'a');
			return out;
		}


std::optional<bool> BoolOverride(const WuiComponentDraw& draw, const char* name){
			const std::string* text = FindProperty(draw, name);
			if (!text)
				return std::nullopt;
			const std::string lower = TrimmedLower(*text);
			if (lower == "true" || lower == "1" || lower == "on" || lower == "yes" || lower == "checked")
				return true;
			if (lower == "false" || lower == "0" || lower == "off" || lower == "no" || lower == "unchecked")
				return false;
			return std::nullopt;
		}


bool BoolProperty(const WuiComponentDraw& draw, const char* name, bool fallback){
			return BoolOverride(draw, name).value_or(fallback);
		}


std::optional<float> FloatOverride(const WuiComponentDraw& draw, const char* name){
			const std::string* text = FindProperty(draw, name);
			if (!text || text->empty())
				return std::nullopt;
			char* end = nullptr;
			const float parsed = std::strtof(text->c_str(), &end);
			if (end == text->c_str() || !std::isfinite(parsed))
				return std::nullopt;
			return parsed;
		}


std::optional<int64_t> IntOverride(const WuiComponentDraw& draw, const char* name){
			const std::string* text = FindProperty(draw, name);
			if (!text || text->empty())
				return std::nullopt;
			char* end = nullptr;
			const long long parsed = std::strtoll(text->c_str(), &end, 10);
			if (end == text->c_str())
				return std::nullopt;
			return static_cast<int64_t>(parsed);
		}


std::string TextProperty(const WuiComponentDraw& draw, const char* name, const std::string& fallback){
			const std::string* text = FindProperty(draw, name);
			return (text && !text->empty()) ? *text : fallback;
		}


bool IsChinese(const WuiComponentDraw& draw){
			return draw.Locale.rfind("zh", 0) == 0;
		}


std::string LocalizedText(const WuiComponentDraw& draw, const char* name, const char* english, const char* chinese){
			return TextProperty(draw, name, IsChinese(draw) ? std::string(chinese) : std::string(english));
		}


std::vector<std::string> OptionList(const WuiComponentDraw& draw, const char* name, std::initializer_list<const char*> defaults){
			std::vector<std::string> fallback(defaults.begin(), defaults.end());
			const std::string* text = FindProperty(draw, name);
			if (!text || text->empty())
				return fallback;
			std::vector<std::string> parsed;
			std::string current;
			for (char ch : *text)
			{
				const bool separator = ch == ',' || ch == '|' || ch == ';';
				if (!separator)
				{
					current.push_back(ch);
					continue;
				}
				if (!TrimmedLower(current).empty())
					parsed.push_back(current);
				current.clear();
			}
			if (!TrimmedLower(current).empty())
				parsed.push_back(current);
			return parsed.size() >= 2 ? parsed : fallback;
		}


int HexDigit(char ch){
			if (ch >= '0' && ch <= '9')
				return ch - '0';
			if (ch >= 'a' && ch <= 'f')
				return ch - 'a' + 10;
			if (ch >= 'A' && ch <= 'F')
				return ch - 'A' + 10;
			return -1;
		}


bool ParseHexColor(const std::string& text, glm::vec4& out){
			std::string digits;
			for (char ch : text)
			{
				if (ch == '#')
					continue;
				if (HexDigit(ch) < 0)
					return false;
				digits.push_back(ch);
			}
			if (digits.size() != 6 && digits.size() != 8)
				return false;
			const auto channel = [&](size_t index) -> float
			{
				return static_cast<float>(HexDigit(digits[index]) * 16 + HexDigit(digits[index + 1])) / 255.0f;
			};
			out = { channel(0), channel(2), channel(4), digits.size() == 8 ? channel(6) : 1.0f };
			return true;
		}


bool& BoolState(WuiContext& ctx, const char* slot, bool initial){
			BoolSlot& state = ctx.Persist<BoolSlot>(HashId(slot), BoolSlot {});
			if (!state.Initialized)
			{
				state.Value = initial;
				state.Initialized = true;
			}
			return state.Value;
		}


float& DrivenFloat(WuiContext& ctx, const char* slot, const WuiComponentDraw& draw, const char* name, float initial, float min, float max){
			FloatSlot& state = ctx.Persist<FloatSlot>(HashId(slot), FloatSlot {});
			if (!state.Initialized)
			{
				state.Value = initial;
				state.Initialized = true;
			}
			const std::string* text = FindProperty(draw, name);
			const std::string applied = text ? *text : std::string();
			if (text && applied != state.Applied)
			{
				if (const std::optional<float> parsed = FloatOverride(draw, name))
					state.Value = ClampFloat(*parsed, min, max);
				state.Applied = applied;
			}
			else if (!text)
			{
				state.Applied.clear();
			}
			return state.Value;
		}


int64_t& DrivenInt(WuiContext& ctx, const char* slot, const WuiComponentDraw& draw, const char* name, int64_t initial, int64_t min, int64_t max){
			IntSlot& state = ctx.Persist<IntSlot>(HashId(slot), IntSlot {});
			if (!state.Initialized)
			{
				state.Value = initial;
				state.Initialized = true;
			}
			const std::string* text = FindProperty(draw, name);
			const std::string applied = text ? *text : std::string();
			if (text && applied != state.Applied)
			{
				if (const std::optional<int64_t> parsed = IntOverride(draw, name))
					state.Value = std::max(min, std::min(max, *parsed));
				state.Applied = applied;
			}
			else if (!text)
			{
				state.Applied.clear();
			}
			return state.Value;
		}


std::string& DrivenText(WuiContext& ctx, const char* slot, const WuiComponentDraw& draw, const char* name, const std::string& initial){
			TextSlot& state = ctx.Persist<TextSlot>(HashId(slot), TextSlot {});
			if (!state.Initialized)
			{
				state.Value = initial;
				state.Initialized = true;
			}
			const std::string* text = FindProperty(draw, name);
			const std::string applied = text ? *text : std::string();
			if (text && applied != state.Applied)
			{
				state.Value = *text;
				state.Applied = applied;
			}
			else if (!text)
			{
				state.Applied.clear();
			}
			return state.Value;
		}


glm::vec4& DrivenColor(WuiContext& ctx, const char* slot, const WuiComponentDraw& draw, const char* name, const glm::vec4& initial){
			ColorSlot& state = ctx.Persist<ColorSlot>(HashId(slot), ColorSlot {});
			if (!state.Initialized)
			{
				state.Value = initial;
				state.Initialized = true;
			}
			const std::string* text = FindProperty(draw, name);
			const std::string applied = text ? *text : std::string();
			if (text && applied != state.Applied)
			{
				glm::vec4 parsed {};
				if (ParseHexColor(*text, parsed))
					state.Value = parsed;
				state.Applied = applied;
			}
			else if (!text)
			{
				state.Applied.clear();
			}
			return state.Value;
		}


bool StateIs(const WuiComponentDraw& draw, std::initializer_list<const char*> states){
			for (const char* state : states)
				if (draw.State == state)
					return true;
			return false;
		}


Slot Canvas(const WuiComponentDraw& draw, const WuiTheme& theme, float preferredWidth, float preferredHeight ){
			Slot slot;
			slot.Scale = ClampFloat(draw.UiScale, 0.5f, 3.0f);
			slot.Density = ClampFloat(draw.Density, 0.5f, 2.0f);
			const float baseWidth = std::max(8.0f, preferredWidth) * slot.Scale;
			const float baseHeight = std::max(8.0f, preferredHeight > 0.0f ? preferredHeight : theme.ControlHeight);
			const float height = std::min(draw.Rect.H, baseHeight * slot.Scale * slot.Density);
			const float width = std::min(draw.Rect.W, baseWidth);
			slot.Rect = { draw.Rect.X, draw.Rect.Y + (draw.Rect.H - height) * 0.5f, width, height };
			return slot;
		}


WuiId ShellId(const char* componentId){
			const std::string key = std::string("showcase.") + componentId;
			return HashId(key.c_str());
		}


WuiId BeginShowcase(const WuiComponentDraw& draw, const char* componentId, const char* displayName, const WuiRect& rect){
			const WuiId id = ShellId(componentId);
			if (WuiAccessibility::Get().Enabled())
			{
				WuiAccessNode node;
				node.Id = id;
				node.Window = WuiAccessibility::Get().CurrentWindow();
				node.Panel = WuiAccessibility::Get().CurrentPanel();
				node.Kind = "component-root";
				node.Label = displayName;
				node.Value = draw.State;
				node.Rect = rect;
				node.Interactive = false;
				WuiAccessibility::Get().Register(node);
			}
			return id;
		}


WuiTheme DisabledTheme(const WuiTheme& theme){
			WuiTheme out = theme;
			out.Text = theme.TextDisabled;
			out.TextMuted = theme.TextDisabled;
			out.ButtonBg = theme.ContentBg;
			out.ButtonHover = theme.ContentBg;
			out.ActiveBg = theme.ContentBg;
			out.HoverBg = theme.ContentBg;
			out.Accent = theme.TextDisabled;
			out.FocusRing = theme.TextDisabled;
			out.Border = { theme.Border.R, theme.Border.G, theme.Border.B, 0.6f };
			return out;
		}


bool DisabledFor(const WuiComponentDraw& draw, const char* property ){
			return draw.State == "disabled" || BoolProperty(draw, property, false);
		}


WuiTheme ThemedFor(const WuiComponentDraw& draw, const WuiTheme& theme, const char* property ){
			return DisabledFor(draw, property) ? DisabledTheme(theme) : theme;
		}


std::string MaybeLongText(const WuiComponentDraw& draw, const std::string& text){
			if (draw.State != "long-text")
				return text;
			return text + " — The quick brown fox jumps over the lazy dog 0123456789";
		}


glm::vec3& DrivenVec3(WuiContext& ctx, const char* slot, const WuiComponentDraw& draw, const char* name, const glm::vec3& initial){
			Vec3Slot& state = ctx.Persist<Vec3Slot>(HashId(slot), Vec3Slot {});
			if (!state.Initialized)
			{
				state.Value = initial;
				state.Initialized = true;
			}
			const std::string* text = FindProperty(draw, name);
			const std::string applied = text ? *text : std::string();
			if (text && applied != state.Applied)
			{
				glm::vec3 parsed {};
				int count = 0;
				size_t start = 0;
				while (start <= text->size() && count < 3)
				{
					const size_t separator = text->find_first_of(",;| ", start);
					const std::string token = text->substr(start,
						separator == std::string::npos ? std::string::npos : separator - start);
					if (!token.empty())
					{
						char* end = nullptr;
						const float value = std::strtof(token.c_str(), &end);
						if (end != token.c_str() && std::isfinite(value))
							parsed[count++] = value;
					}
					if (separator == std::string::npos)
						break;
					start = separator + 1;
				}
				if (count == 3)
					state.Value = parsed;
				state.Applied = applied;
			}
			else if (!text)
			{
				state.Applied.clear();
			}
			return state.Value;
		}


glm::vec4& DrivenVecN(WuiContext& ctx, const char* slot, const WuiComponentDraw& draw, const char* name, int count, const glm::vec4& initial){
			VecNSlot& state = ctx.Persist<VecNSlot>(HashId(slot), VecNSlot {});
			if (!state.Initialized)
			{
				state.Value = initial;
				state.Initialized = true;
			}
			const std::string* text = FindProperty(draw, name);
			const std::string applied = text ? *text : std::string();
			if (text && applied != state.Applied)
			{
				glm::vec4 parsed { 0.0f, 0.0f, 0.0f, 0.0f };
				int found = 0;
				size_t start = 0;
				while (start <= text->size() && found < count)
				{
					const size_t separator = text->find_first_of(",;| ", start);
					const std::string token = text->substr(start,
						separator == std::string::npos ? std::string::npos : separator - start);
					if (!token.empty())
					{
						char* end = nullptr;
						const float value = std::strtof(token.c_str(), &end);
						if (end != token.c_str() && std::isfinite(value))
							parsed[found++] = value;
					}
					if (separator == std::string::npos)
						break;
					start = separator + 1;
				}
				if (found == count)
					state.Value = parsed;
				state.Applied = applied;
			}
			else if (!text)
				state.Applied.clear();
			return state.Value;
		}


RegistryStore& Store(){
			static RegistryStore store;
			return store;
		}


void EnsureSorted(RegistryStore& store){
			if (store.Sorted)
				return;
			std::sort(store.Items.begin(), store.Items.end(),
				[](const WuiComponentDesc& left, const WuiComponentDesc& right)
				{
					if (left.Category != right.Category)
						return left.Category < right.Category;
					if (left.DisplayName != right.DisplayName)
						return left.DisplayName < right.DisplayName;
					return left.Id < right.Id;
				});
			store.Index.clear();
			for (size_t i = 0; i < store.Items.size(); ++i)
				store.Index[store.Items[i].Id] = i;
			store.Sorted = true;
		}

std::once_flag& BuiltinsOnce(){
			static std::once_flag once;
			return once;
		}

}

const std::vector<WuiComponentDesc>& WuiComponentRegistry::All(){
		std::call_once(BuiltinsOnce(), RegisterBuiltins);
		RegistryStore& store = Store();
		EnsureSorted(store);
		return store.Items;
	}


const WuiComponentDesc* WuiComponentRegistry::Find(const std::string& id){
		std::call_once(BuiltinsOnce(), RegisterBuiltins);
		RegistryStore& store = Store();
		EnsureSorted(store);
		const auto found = store.Index.find(id);
		if (found == store.Index.end())
			return nullptr;
		return &store.Items[found->second];
	}


void WuiComponentRegistry::Register(WuiComponentDesc desc){
		RegistryStore& store = Store();
		if (desc.Id.empty())
		{
			WLD_CORE_WARN("[wui] Component registry: Rejected registration with empty id (DisplayName='{0}')", desc.DisplayName);
			return;
		}
		const auto found = store.Index.find(desc.Id);
		if (found != store.Index.end())
		{
			WLD_CORE_WARN("[wui] Component registry: Component id '{0}' already registered, overriding previous ('{1}')",
				desc.Id, store.Items[found->second].DisplayName);
			store.Items[found->second] = std::move(desc);
			store.Sorted = false;
			return;
		}
		store.Index[desc.Id] = store.Items.size();
		store.Items.push_back(std::move(desc));
		store.Sorted = false;
	}


size_t WuiComponentRegistry::Count(){
		std::call_once(BuiltinsOnce(), RegisterBuiltins);
		return Store().Items.size();
	}


bool ParseComponentColor(const std::string& text, WuiColor& out){
		glm::vec4 parsed {};
		if (!ParseHexColor(text, parsed))
			return false;
		out = { parsed.r, parsed.g, parsed.b, parsed.a };
		return true;
	}


bool ParseComponentSize(const std::string& text, float& width, float& height){
		size_t begin = 0;
		size_t end = text.size();
		while (begin < end && (text[begin] == ' ' || text[begin] == '\t'))
			++begin;
		while (end > begin && (text[end - 1] == ' ' || text[end - 1] == '\t'))
			--end;
		if (begin >= end)
			return false;
		const std::string token = text.substr(begin, end - begin);
		const size_t split = token.find_first_of("xX*");
		if (split == std::string::npos || split == 0 || split + 1 >= token.size())
			return false;
		const std::string left = token.substr(0, split);
		const std::string right = token.substr(split + 1);
		char* leftEnd = nullptr;
		char* rightEnd = nullptr;
		const float parsedWidth = std::strtof(left.c_str(), &leftEnd);
		const float parsedHeight = std::strtof(right.c_str(), &rightEnd);
		const auto onlySpace = [](const char* tail)
		{
			for (; *tail != '\0'; ++tail)
				if (*tail != ' ' && *tail != '\t')
					return false;
			return true;
		};
		if (leftEnd == left.c_str() || rightEnd == right.c_str())
			return false;
		if (!std::isfinite(parsedWidth) || !std::isfinite(parsedHeight))
			return false;
		if (!onlySpace(leftEnd) || !onlySpace(rightEnd))
			return false;
		width = parsedWidth;
		height = parsedHeight;
		return true;
	}

namespace WuiComponentRegistryDetail
{
std::string FormatColorChannel(float value){
			const float clamped = ClampFloat(value, 0.0f, 1.0f);
			const int quantized = static_cast<int>(clamped * 255.0f + 0.5f);
			static const char kDigits[] = "0123456789ABCDEF";
			std::string out;
			out.push_back(kDigits[(quantized >> 4) & 0xF]);
			out.push_back(kDigits[quantized & 0xF]);
			return out;
		}


std::string FormatDimension(float value){
			char buffer[32] = {};
			std::snprintf(buffer, sizeof(buffer), "%.2f", static_cast<double>(value));
			std::string out = buffer;
			while (!out.empty() && out.back() == '0')
				out.pop_back();
			if (!out.empty() && out.back() == '.')
				out.pop_back();
			return out.empty() ? std::string("0") : out;
		}

}

std::string FormatComponentColor(const WuiColor& color){
		std::string out = "#" + FormatColorChannel(color.R) + FormatColorChannel(color.G)
			+ FormatColorChannel(color.B);
		if (color.A < 0.999f)
			out += FormatColorChannel(color.A);
		return out;
	}


std::string FormatComponentSize(float width, float height){
		return FormatDimension(width) + "x" + FormatDimension(height);
	}

namespace
{

bool IsDecimalDigit(char ch){
			return ch >= '0' && ch <= '9';
		}


constexpr unsigned long long kMaxPreferredDimension = 1000000ULL;


unsigned long long ReadDecimalRun(std::string_view text, size_t begin, size_t end){
			unsigned long long value = 0;
			for (size_t i = begin; i < end; ++i)
			{
				value = value * 10ULL + static_cast<unsigned long long>(text[i] - '0');
				if (value > kMaxPreferredDimension)
					value = kMaxPreferredDimension;
			}
			return value;
		}

}


bool ParsePreferredComponentSize(std::string_view sizeNotes, glm::vec2& out){
		const size_t size = sizeNotes.size();
		size_t i = 0;
		while (i < size)
		{
			if (!IsDecimalDigit(sizeNotes[i]))
			{
				++i;
				continue;
			}
			if (i > 0 && sizeNotes[i - 1] == '.')
			{
				++i;
				continue;
			}
			const size_t widthBegin = i;
			while (i < size && IsDecimalDigit(sizeNotes[i]))
				++i;
			const size_t widthEnd = i;

			size_t cursor = widthEnd;
			while (cursor < size && (sizeNotes[cursor] == ' ' || sizeNotes[cursor] == '\t'))
				++cursor;
			if (cursor >= size || sizeNotes[cursor] != 'x')
				continue;
			++cursor;
			while (cursor < size && (sizeNotes[cursor] == ' ' || sizeNotes[cursor] == '\t'))
				++cursor;
			if (cursor >= size || !IsDecimalDigit(sizeNotes[cursor]))
				continue;

			const size_t heightBegin = cursor;
			while (cursor < size && IsDecimalDigit(sizeNotes[cursor]))
				++cursor;
			out = glm::vec2 { static_cast<float>(ReadDecimalRun(sizeNotes, widthBegin, widthEnd)),
				static_cast<float>(ReadDecimalRun(sizeNotes, heightBegin, cursor)) };
			return true;
		}
		return false;
	}


bool PreferredComponentSize(std::string_view componentId, glm::vec2& out){
		const WuiComponentDesc* desc = WuiComponentRegistry::Find(std::string(componentId));
		if (desc == nullptr)
			return false;
		return ParsePreferredComponentSize(desc->SizeNotes, out);
	}

namespace WuiComponentRegistryDetail
{

Property PropBool(const char* name){
			Property property;
			property.Name = name;
			property.Type = Property::Kind::Bool;
			return property;
		}


Property PropFloat(const char* name, float min, float max, float step){
			Property property;
			property.Name = name;
			property.Type = Property::Kind::Float;
			property.Min = min;
			property.Max = max;
			property.Step = step;
			return property;
		}


Property PropInt(const char* name, float min, float max, float step){
			Property property;
			property.Name = name;
			property.Type = Property::Kind::Int;
			property.Min = min;
			property.Max = max;
			property.Step = step;
			return property;
		}


Property PropEnum(const char* name, std::vector<std::string> options){
			Property property;
			property.Name = name;
			property.Type = Property::Kind::Enum;
			property.Options = std::move(options);
			return property;
		}


Property HiddenInEditor(Property property){
			property.EditorHidden = true;
			return property;
		}


Property PropText(const char* name, const char* sample){
			Property property;
			property.Name = name;
			property.Type = Property::Kind::Text;
			property.DefaultText = sample;
			return property;
		}


void RegisterBuiltins(){
			// ---- Buttons ----
			WuiComponentRegistry::Register(Desc(
				"button", "WuiButton", "Button", "Buttons", WuiComponentStatus::Draft,
				"Engine/src/World/WUI/WuiWidgets.cpp",
				"role=button;id=HashId('showcase.button');label=label ;disabled ; DrawFocusRing",
				"showcase 128x24;;H=preferred ×Density×UiScale",
				ShellIds("button"),
				StateList({ "default", "hover", "pressed", "focus", "disabled", "long-text" }),
				{
					// Content
					Grouped(PropText("label", "Apply"), WuiComponentPropertyGroup::Content,
						"Button text (content belongs to Content; size/color to Style)."),
					Grouped(UnitOf(NumberDefault(PropFloat("fontSize", 6.0f, 48.0f, 1.0f), 15.0f), "px"),
						WuiComponentPropertyGroup::Style, "Text size in design units (unset = 15)."),
					Grouped(PropBool("bold"), WuiComponentPropertyGroup::Style,
						"Whether the text is bold (unset = regular)."),
					Grouped(UnitOf(NumberDefault(PropFloat("padding", 0.0f, 64.0f, 1.0f), 8.0f), "px"),
						WuiComponentPropertyGroup::Style, "Left text padding (unset = 8)."),
					Grouped(UnitOf(NumberDefault(PropFloat("radius", 0.0f, 32.0f, 1.0f), 3.0f), "px"),
						WuiComponentPropertyGroup::Style, "Corner radius in design units (unset = theme.Radius)."),
					Grouped(UnitOf(NumberDefault(PropFloat("shadowSize", 0.0f, 32.0f, 1.0f), 5.0f), "px"),
						WuiComponentPropertyGroup::Style, "Button drop shadow size in design units (unset = 5; 0 = off)."),
					Grouped(NumberDefault(PropFloat("bevel", 0.0f, 1.0f, 0.05f), 0.55f),
						WuiComponentPropertyGroup::Style, "Button surface bevel & top inner rim highlight strength (0..1, unset = 0.55)."),
					PropColor("bg", "#22272F", false,
						"Fill for every state; overrides the per-state 'bg.<state>' slots."),
					PropColor("bg.default", "#22272F", true, "Normal ."),
					PropColor("bg.hover", "#2A3038", true, "Hover ."),
					PropColor("bg.pressed", "#2A3038", true, "Pressed ."),
					PropColor("bg.focus", "#22272F", true, "Focus ."),
					PropColor("bg.disabled", "#101318", true, "Disabled ."),
					PropColor("border", "#2B3138", false,
						"Border for every state; overrides the per-state 'border.<state>' slots."),
					PropColor("border.default", "#2B3138", true, "Normal ."),
					PropColor("border.hover", "#2B3138", true, "Hover ."),
					PropColor("border.pressed", "#2B3138", true, "Pressed ."),
					PropColor("border.focus", "#4C8DFF", true,
						"Focus + ."),
					PropColor("border.disabled", "#2B313899", true,
						"Disabled ."),
					PropColor("text", "#D7DCE3", false,
						"Text color for every state; overrides the per-state 'text.<state>' slots."),
					PropColor("text.default", "#D7DCE3", true, "Normal ."),
					PropColor("text.hover", "#D7DCE3", true, "Hover ."),
					PropColor("text.pressed", "#4C8DFF", true, "Pressed ."),
					PropColor("text.focus", "#D7DCE3", true, "Focus ."),
					PropColor("text.disabled", "#5A626D", true, "Disabled ."),
					// Layout
					PropSize2("preferred", 128.0f, 24.0f, "Preferred size, width x height (design units; unset = 128x24)."),
					// Behavior
					Grouped(PropBool("disabled"), WuiComponentPropertyGroup::Behavior,
						"Draw in the disabled state (disabled behavior is decided by ButtonEx or the caller)."),
				},
				&ShowButton,
				{
					Item(WuiInteractionKind::Hover, "showcase.button", WuiInteractionExpect::PixelChange,
						"Move the mouse to the button center (1 frame) then away (1 frame)",
						"= bg.hover;"),
					Item(WuiInteractionKind::Click, "showcase.button", WuiInteractionExpect::Event,
						"Inject press (1 frame) and release (1 frame) at the button center",
						"One activation; draw command count does not change on click; the event is observed by the operation log or caller"),
					Item(WuiInteractionKind::Key, "showcase.button", WuiInteractionExpect::Event,
						"Tab → Enter; Space",
						"Enter/Space ; = border.focus"),
				}));

			WuiComponentRegistry::Register(Desc(
				"button.icon", "WuiImageButton", "Icon Button", "Buttons", WuiComponentStatus::Draft,
				"Engine/src/World/WUI/Widgets/WuiChrome.cpp",
				"role=button;id=HashId('showcase.button.icon');label=label ;enabled/interactive/focused enabled ;enabled=true ;disabled ;textureId=0",
				"showcase 32x24;enabled=false ,enabled/interactive false",
				ShellIds("button.icon"),
				StateList({ "default", "hover", "disabled", "long-text" }),
				{ PropText("label", "Save"), PropBool("disabled") },
				&ShowIconButton));

			WuiComponentRegistry::Register(Desc(
				"button.open-in-editor", "OpenInEditorButton", "Open In Editor", "Buttons",
				WuiComponentStatus::Draft,
				"Engine/src/World/WUI/WuiWidgets.cpp",
				"role=button;id=HashId('showcase.button.open-in-editor');label=label ;value=tooltip ;enabled=false (Enabled/Interactive=false),;,Tab ,Enter/Space",
				"showcase 24x24;glyph = `</>`,/,",
				ShellIds("button.open-in-editor"),
				StateList({ "default", "hover", "focus", "disabled" }),
				{
					PropText("label", "Open in Editor"),
					PropText("tooltip", "Open this script asset in the built-in script editor"),
					PropBool("disabled"),
				},
				&ShowOpenInEditorButton,
				{
					Item(WuiInteractionKind::Hover, "showcase.button.open-in-editor",
						WuiInteractionExpect::PixelChange,
						"Move the mouse to the button center (1 frame) then away (1 frame)",
						"= theme.ButtonHover + Accent"),
					Item(WuiInteractionKind::Click, "showcase.button.open-in-editor",
						WuiInteractionExpect::Event,
						"Inject press (1 frame) and release (1 frame) at the button center",
						"One activation (the panel opens the script editor); draw command count does not change on click"),
					Item(WuiInteractionKind::Key, "showcase.button.open-in-editor",
						WuiInteractionExpect::Event,
						"Tab → Enter; Space",
						"Enter/Space"),
				}));

			WuiComponentRegistry::Register(Desc(
				"button.reset-default", "ResetDefaultButton", "Reset Default", "Buttons", WuiComponentStatus::Draft,
				"Engine/src/World/WUI/WuiWidgets.cpp",
				"role=button;"
				"id=HashId('showcase.button.reset-default');value=modified/default;"
				"enabled/interactive modified;"
				"tooltip Tooltip ——",
				"= rect; = 20x20"
				"(Shrinks the drawn area, not the hit area); the glyph is drawn procedurally (arc + arrow scaled with the plate, line width >= 1px), with no icon font or texture",
				ShellIds("button.reset-default"),
				StateList({ "default", "modified", "hover", "focus", "pressed", "disabled" }),
				{ PropText("label", "Reset"), PropText("tooltip", "Restore the default value"), PropBool("modified") },
				&ShowResetDefaultButton,
				{
					Item(WuiInteractionKind::Hover, "showcase.button.reset-default",
						WuiInteractionExpect::PixelChange,
						"Move the mouse to the button center (1 frame) then away (1 frame)",
						"//(VEC-H7); ButtonHover + Accent + Accent"
						"(pixel hashes across two frames should differ)"),
					Item(WuiInteractionKind::Click, "showcase.button.reset-default",
						WuiInteractionExpect::Event,
						"Inject press at the button center (1 frame; pressed = Selection fill + Accent outline) then release (1 frame)",
						"One reset event (the caller writes the value back to default); draw command count does not change on click"),
					Item(WuiInteractionKind::Key, "showcase.button.reset-default",
						WuiInteractionExpect::Event,
						"Tab → Enter; Space",
						"Enter/Space"),
				}));

			WuiComponentRegistry::Register(Desc(
				"toggle", "Toggle", "Toggle", "Buttons", WuiComponentStatus::Draft,
				"Engine/src/World/WUI/WuiWidgets.cpp",
				"role=toggle;id=HashId('showcase.toggle');value=on/off; Persist<bool>(id)",
				"showcase 148x24; 24px ,16x16 ;H",
				ShellIds("toggle"),
				StateList({ "default", "on", "off", "hover", "focus", "disabled", "long-text" }),
				{
					Grouped(PropText("label", "Enabled"), WuiComponentPropertyGroup::Content,
						"Toggle label drawn after the indicator box."),
					Grouped(PropBool("value"), WuiComponentPropertyGroup::Content,
						"On/off state (unset = off)."),
					Grouped(UnitOf(NumberDefault(PropFloat("fontSize", 6.0f, 48.0f, 1.0f), 15.0f), "px"),
						WuiComponentPropertyGroup::Style, "Label font size in design units (unset = 15)."),
					PropColor("color", "#D7DCE3", false, "Label text color (unset = theme.Text)."),
					Grouped(UnitOf(NumberDefault(PropFloat("boxSize", 8.0f, 32.0f, 1.0f), 16.0f), "px"),
						WuiComponentPropertyGroup::Layout,
						"Square indicator size in design units (unset = 16)."),
					Grouped(PropBool("disabled"), WuiComponentPropertyGroup::Behavior,
						"Draw in the disabled style."),
				},
				&ShowToggle));

			WuiComponentRegistry::Register(Desc(
				"segmented", "Segmented", "Segmented", "Buttons", WuiComponentStatus::Draft,
				"Engine/src/World/WUI/WuiWidgets.cpp",
				"role=segmented;id=HashId('showcase.segmented'); interactive=true —— ,; focused=(P1c-E4);/ kind=segmented-option( id=HashId(str+'.segment.'+i),focused=);value=",
				"showcase 210x24;; 2–4",
				ShellIds("segmented"),
				StateList({ "default", "hover", "focus" }),
				{ PropText("options", "Light,Medium,Heavy"), PropInt("selected", 0, 2, 1) },
				&ShowSegmented));

			// ---- Inputs ----
			WuiComponentRegistry::Register(Desc(
				"checkbox", "Checkbox", "Checkbox", "Inputs", WuiComponentStatus::Draft,
				"Engine/src/World/WUI/WuiWidgets.cpp",
				"role=checkbox;id=HashId('showcase.checkbox');value=true/false;=",
				"showcase 168x24;16x16 + 24px ;H",
				ShellIds("checkbox"),
				StateList({ "default", "checked", "unchecked", "hover", "focus", "disabled", "long-text" }),
				{
					Grouped(PropText("label", "Enabled"), WuiComponentPropertyGroup::Content,
						"Checkbox label drawn after the indicator box."),
					Grouped(PropBool("checked"), WuiComponentPropertyGroup::Content,
						"Checked state (unset = unchecked)."),
					Grouped(PropBool("value"), WuiComponentPropertyGroup::Content,
						"Fallback checked state used when 'checked' is not set."),
					Grouped(UnitOf(NumberDefault(PropFloat("fontSize", 6.0f, 48.0f, 1.0f), 15.0f), "px"),
						WuiComponentPropertyGroup::Style, "Label font size in design units (unset = 15)."),
					PropColor("color", "#D7DCE3", false, "Label text color (unset = theme.Text)."),
					Grouped(UnitOf(NumberDefault(PropFloat("boxSize", 8.0f, 32.0f, 1.0f), 16.0f), "px"),
						WuiComponentPropertyGroup::Layout,
						"Square indicator size in design units (unset = 16)."),
					Grouped(PropBool("disabled"), WuiComponentPropertyGroup::Behavior,
						"Draw in the disabled style."),
				},
				&ShowCheckbox));

			WuiComponentRegistry::Register(Desc(
				"checkbox.mixed", "CheckboxMixed", "Checkbox (Mixed)", "Inputs", WuiComponentStatus::Draft,
				"Engine/src/World/WUI/WuiWidgets.cpp",
				"role=checkbox;id=HashId('showcase.checkbox.mixed');value=mixed/true/false;mixed",
				"checkbox: 168x24",
				ShellIds("checkbox.mixed"),
				StateList({ "default", "mixed", "checked", "unchecked", "disabled", "long-text" }),
				{ PropText("label", "Select all"), PropBool("mixed"), PropBool("disabled") },
				&ShowCheckboxMixed));

			WuiComponentRegistry::Register(Desc(
				"checkbox.persistent", "WuiCheckbox", "Checkbox (Persistent)", "Inputs", WuiComponentStatus::Draft,
				"Engine/src/World/WUI/WuiWidget.h",
				"role=checkbox; checkbox",
				"showcase 168x24;16x16 + 24px ;H",
				ShellIds("checkbox"),
				StateList({ "default", "checked", "unchecked", "disabled" }),
				{ PropText("label", "Enabled"), PropBool("checked") },
				&ShowCheckbox));

			WuiComponentRegistry::Register(Desc(
				"slider.float", "SliderFloat", "Slider", "Inputs", WuiComponentStatus::Draft,
				"Engine/src/World/WUI/WuiWidgets.cpp",
				"role=slider;id=HashId('showcase.slider.float');value=; ←/→ = 1%",
				"showcase 190x24; 4px ;min/max 0..1",
				ShellIds("slider.float"),
				StateList({ "default", "hover", "focus", "disabled" }),
				{
					Grouped(NumberDefault(PropFloat("value", 0.0f, 1.0f, 0.01f), 0.0f),
						WuiComponentPropertyGroup::Content, "Current value (clamped to min..max)."),
					Grouped(NumberDefault(PropFloat("min", -1000.0f, 1000.0f, 0.1f), 0.0f),
						WuiComponentPropertyGroup::Content, "Lower bound of the value range (unset = 0)."),
					Grouped(NumberDefault(PropFloat("max", -1000.0f, 1000.0f, 0.1f), 1.0f),
						WuiComponentPropertyGroup::Content, "Upper bound of the value range (unset = 1)."),
					Grouped(PropText("label", "Volume"), WuiComponentPropertyGroup::Content,
						"Accessibility label / optional caption for the slider."),
					Grouped(UnitOf(NumberDefault(PropFloat("fontSize", 6.0f, 48.0f, 1.0f), 13.0f), "px"),
						WuiComponentPropertyGroup::Style, "Caption font size in design units (unset = 13)."),
					Grouped(UnitOf(NumberDefault(PropFloat("radius", 0.0f, 32.0f, 1.0f), 4.0f), "px"),
						WuiComponentPropertyGroup::Style, "Track corner radius in design units (unset = 4)."),
					Grouped(UnitOf(NumberDefault(PropFloat("trackHeight", 1.0f, 16.0f, 1.0f), 4.0f), "px"),
						WuiComponentPropertyGroup::Layout, "Track thickness in design units (unset = 4)."),
					Grouped(UnitOf(NumberDefault(PropFloat("knobSize", 4.0f, 32.0f, 1.0f), 14.0f), "px"),
						WuiComponentPropertyGroup::Layout, "Knob diameter in design units (unset = 14)."),
					PropColor("trackColor", "#101318", false, "Track background color (unset = theme.ContentBg)."),
					PropColor("fillColor", "#4C8DFF", false, "Filled-portion color (unset = theme.Accent)."),
					PropColor("knobColor", "#D7DCE3", false, "Knob color (unset = theme.Text)."),
					Grouped(PropBool("disabled"), WuiComponentPropertyGroup::Behavior,
						"Draw in the disabled style."),
				},
				&ShowSliderFloat));

			WuiComponentRegistry::Register(Desc(
				"dragfloat", "DragFloat", "Drag Float", "Inputs", WuiComponentStatus::Draft,
				"Engine/src/World/WUI/WuiWidgets.cpp",
				"role=drag-float;id=HashId('showcase.dragfloat');value=;↑/↓ = ,speed ;Shift = 0.1× ,Ctrl = 10×",
				"showcase 150x24; 0..10;min>=max",
				ShellIds("dragfloat"),
				StateList({ "default", "hover", "focus", "disabled" }),
				{ PropFloat("value", -1000.0f, 1000.0f, 0.1f), PropFloat("min", -1000.0f, 1000.0f, 0.1f),
					PropFloat("max", -1000.0f, 1000.0f, 0.1f), PropFloat("speed", 0.001f, 100.0f, 0.01f),
					PropBool("disabled") },
				&ShowDragFloat));

			WuiComponentRegistry::Register(Desc(
				"dragbar.float", "DragBarFloat", "Drag Bar", "Inputs", WuiComponentStatus::Draft,
				"Engine/src/World/WUI/WuiWidgets.cpp",
				"role=slider;id=HashId('showcase.dragbar.float');value=+;",
				"showcase 200x24;""",
				ShellIds("dragbar.float"),
				StateList({ "default", "hover", "focus" }),
				{ PropFloat("value", 0.0f, 1.0f, 0.01f), PropFloat("min", -1000.0f, 1000.0f, 0.1f),
					PropFloat("max", -1000.0f, 1000.0f, 0.1f), PropText("unit", "%") },
				&ShowDragBarFloat));

			WuiComponentRegistry::Register(Desc(
				"numberfield.int", "NumberFieldInt", "Number Field", "Inputs", WuiComponentStatus::Draft,
				"Engine/src/World/WUI/WuiWidgets.cpp",
				"role=number-field;id=HashId('showcase.numberfield.int');value=+;steppers=true DerivedChildId(id,'.dec'/'.inc',0) stepper-button",
				"showcase 128x24; = clamp;/",
				ShellIds("numberfield.int"),
				StateList({ "default", "hover", "focus", "disabled" }),
				{ PropInt("value", 1, 16384, 1), PropText("unit", "px"), PropBool("steppers"), PropBool("disabled") },
				&ShowNumberFieldInt));

			WuiComponentRegistry::Register(Desc(
				"stepper.int", "StepperInt", "Stepper", "Inputs", WuiComponentStatus::Draft,
				"Engine/src/World/WUI/WuiWidgets.cpp",
				"role=stepper;id=HashId('showcase.stepper.int');[−]/[+] DerivedChildId(id,'.dec'/'.inc',0)",
				"showcase 132x24;;",
				ShellIds("stepper.int"),
				StateList({ "default", "hover", "focus", "disabled" }),
				{ PropInt("value", 1, 16, 1), PropBool("disabled") },
				&ShowStepperInt));

			WuiComponentRegistry::Register(Desc(
				"textfield", "WuiTextField", "Text Field", "Inputs", WuiComponentStatus::Draft,
				"Engine/src/World/WUI/WuiWidgets.cpp",
				"role=text-field;id=HashId('showcase.textfield');label= label,= placeholder; TextCursorByte",
				"showcase 210x24;;/",
				ShellIds("textfield"),
				StateList({ "default", "hover", "focus", "disabled", "long-text" }),
				{
					Grouped(PropText("value", "Player"), WuiComponentPropertyGroup::Content,
						"Current text value."),
					Grouped(PropText("label", "Name"), WuiComponentPropertyGroup::Content,
						"Field label; doubles as the accessibility label."),
					Grouped(PropText("placeholder", "Enter a name"), WuiComponentPropertyGroup::Content,
						"Placeholder shown while the value is empty."),
					Grouped(UnitOf(NumberDefault(PropFloat("fontSize", 6.0f, 48.0f, 1.0f), 15.0f), "px"),
						WuiComponentPropertyGroup::Style, "Text font size in design units (unset = 15)."),
					Grouped(UnitOf(NumberDefault(PropFloat("padding", 0.0f, 64.0f, 1.0f), 8.0f), "px"),
						WuiComponentPropertyGroup::Style,
						"Horizontal text padding in design units (unset = 8)."),
					Grouped(UnitOf(NumberDefault(PropFloat("radius", 0.0f, 32.0f, 1.0f), 3.0f), "px"),
						WuiComponentPropertyGroup::Style,
						"Corner radius in design units (unset = theme.Radius)."),
					PropColor("bg", "#171B21", false, "Field background fill (unset = theme.ContentBg)."),
					PropColor("border", "#2B3138", false, "Field border color (unset = theme.Border)."),
					PropColor("color", "#D7DCE3", false, "Text color (unset = theme.Text)."),
					Grouped(PropBool("disabled"), WuiComponentPropertyGroup::Behavior,
						"Draw in the disabled style."),
				},
				&ShowTextField));

			WuiComponentRegistry::Register(Desc(
				"textfield.error", "TextFieldEx", "Text Field (Error)", "Inputs", WuiComponentStatus::Draft,
				"Engine/src/World/WUI/WuiWidgets.cpp",
				"role=text-field;id=HashId('showcase.textfield.error');value ' error=<>';(Caption),",
				"showcase 210x24 + 14px ; theme.Danger",
				ShellIds("textfield.error"),
				StateList({ "default", "valid", "focus", "disabled" }),
				{ PropText("value", "0.0"), PropText("label", "Mass"), PropText("error", "Must be greater than zero") },
				&ShowTextFieldError));

			WuiComponentRegistry::Register(Desc(
				"combo", "Combo", "Combo", "Inputs", WuiComponentStatus::Draft,
				"Engine/src/World/WUI/WuiWidgets.cpp",
				"role=combo;id=HashId('showcase.combo'); kind=combo-option(id=HashId(str+'.option.'+i));state=open showcase",
				"showcase 190x24; = 22px×n + 8,",
				ShellIds("combo"),
				StateList({ "default", "hover", "focus", "open", "disabled" }),
				{ PropText("options", "Low,Medium,High,Ultra"), PropInt("selected", 0, 3, 1), PropBool("disabled") },
				&ShowCombo));

			WuiComponentRegistry::Register(Desc(
				"combo.searchable", "SearchableCombo", "Searchable Combo", "Inputs", WuiComponentStatus::Draft,
				"Engine/src/World/WUI/WuiWidgets.cpp",
				"role=search-combo;id=HashId('showcase.combo.searchable'); combo-option + combo-item(id=HashId(itemKey)); id^0x5A17",
				"showcase 190x24;; id ,",
				ShellIds("combo.searchable"),
				StateList({ "default", "hover", "focus", "open" }),
				{ PropText("options", "Low,Medium,High,Ultra"), PropInt("selected", 0, 3, 1) },
				&ShowSearchableCombo));

			WuiComponentRegistry::Register(Desc(
				"wui.texture-picker", "WuiTexturePicker", "Texture Picker", "Inputs",
				WuiComponentStatus::Draft,
				"Engine/src/World/WUI/WuiTexturePicker.cpp",
				"role=search-combo(id= id; = HashId('showcase.wui.texture-picker')); <IdPrefix>.state(kind=texture-ref,value=auto/empty/set/missing/missing-source/stale/unbaked/legacy/container); <IdPrefix>.locate; combo-option/combo-item SearchableCombo ;/ enabled/interactive=false",
				"showcase 300x24; 26+6, 45%; SearchableCombo",
				A11yIds({ "showcase.wui.texture-picker", "showcase.wui.texture-picker.state",
					"showcase.wui.texture-picker.locate" }),
				StateList({ "default", "hover", "focus", "open", "empty", "missing", "missing-source", "stale",
					"unbaked", "legacy", "container", "external", "long-text", "disabled" }),
				{
					// ---- Content ----
					Grouped(PropText("label", "Albedo"), WuiComponentPropertyGroup::Content,
						"Control label (accessibility label and list search placeholder)."),
					Grouped(PropText("Value", "textures/Icon.wtex"), WuiComponentPropertyGroup::Content,
						"Current texture reference (logical path: source image or .wtex asset). A fallback entry is added when it is not in the candidate list,"
						"'(none)'."),
					Grouped(PropText("Badges", "asset,container,baked"), WuiComponentPropertyGroup::Content,
						"token :asset/source/container/baked/stale/"
						"needs-rebake/unbaked/legacy/missing/missing-source/no-source/unreadable;"
						"token ."),
					Grouped(PropText("ImportSourceName", "Icon.png"), WuiComponentPropertyGroup::Content,
						"Import source name (only used for the display suffix and fallback entry name; the value itself remains a logical path)."),
					// ---- Style ----
					Grouped(UnitOf(NumberDefault(PropFloat("badgeFontSize", 8.0f, 16.0f, 0.5f), 11.0f), "px"),
						WuiComponentPropertyGroup::Style,
						"Badge font size (unset = 11px); badge height = font size + 5, width = measured text width + 10."),
					Grouped(NumberDefault(PropFloat("badgeFillAlpha", 0.0f, 1.0f, 0.05f), 0.22f),
						WuiComponentPropertyGroup::Style,
						"Badge background opacity (unset = 0.22; text color is always the opaque semantic color)."),
					// ---- Layout ----
					PropSize2("preferred", 300.0f, 24.0f, "Preferred size, width x height (design units; unset = 300x24)."),
					// ---- Behavior ----
					Grouped(PropBool("AllowClear"), WuiComponentPropertyGroup::Behavior,
						"'(none)' ,."),
					Grouped(PropBool("AllowReveal"), WuiComponentPropertyGroup::Behavior,
						"Right-side locate button (reveal in the asset browser); disabled with a reason when the value is empty."),
					Grouped(PropBool("AllowPick"), WuiComponentPropertyGroup::Behavior,
						"Click to open the search list; off = display only (not selectable, node interactive=false)."),
					Grouped(PropBool("ReadOnly"), WuiComponentPropertyGroup::Behavior,
						":,,, enabled=false."),
					Grouped(PropText("State", "auto"), WuiComponentPropertyGroup::Behavior,
						"(auto/empty/set/missing/missing-source/stale/unbaked/legacy/container);"
						"auto = Value + Badges ."),
				},
				&ShowTexturePicker,
				{
					Item(WuiInteractionKind::Click, "showcase.wui.texture-picker", WuiInteractionExpect::PixelChange,
						"Click the slot center to open the search list (popup draws candidates)",
						"label ;"),
					Item(WuiInteractionKind::Key, "showcase.wui.texture-picker", WuiInteractionExpect::PixelChange,
						"Tab → Enter ;Esc",
						"; Enter/Space"),
				}));

			WuiComponentRegistry::Register(Desc(
				"colorfield", "ColorField", "Color Field", "Inputs", WuiComponentStatus::Draft,
				"Engine/src/World/WUI/WuiWidgets.cpp",
				"role=color-field;id=HashId('showcase.colorfield');value=#RRGGBB; .sv./.hue./.alpha./.slider./.preset./.hex.",
				"showcase 190x22; 220x132 /",
				ShellIds("colorfield"),
				StateList({ "default", "hover", "focus", "open", "disabled" }),
				{ PropText("color", "#4C8DFF"), PropBool("disabled") },
				&ShowColorField));

			WuiComponentRegistry::Register(Desc(
				"vec3field", "Vec3Field", "Vec3 Field", "Inputs", WuiComponentStatus::Draft,
				"Engine/src/World/WUI/WuiWidgets.cpp",
				"role=vec3-field;id=HashId('showcase.vec3field');value='x,y,z'; vec3-axis(id=HashId(str+'.axis.'+i));↑/↓ ,Shift = 0.1×,Ctrl = 10×",
				"showcase 220x24; layout=1",
				ShellIds("vec3field"),
				StateList({ "default", "hover", "focus", "vertical", "disabled" }),
				{ PropText("value", "0,1,0"), PropFloat("speed", 0.001f, 1.0f, 0.001f), PropBool("disabled") },
				&ShowVec3Field));

			WuiComponentRegistry::Register(Desc(
				"vec2field", "Vec2Field", "Vec2 Field", "Inputs", WuiComponentStatus::Draft,
				"Engine/src/World/WUI/WuiWidgets.cpp",
				"role=vec2-field;id=HashId('showcase.vec2field');value='x,y'; vec2-axis(id=HashId(str+'.axis.'+i),label='X'/'Y');,layout=1",
				"showcase 220x24;; layout=1",
				ShellIds("vec2field"),
				StateList({ "default", "hover", "focus", "vertical", "disabled" }),
				{ PropText("value", "0,1"), PropFloat("speed", 0.001f, 1.0f, 0.001f), PropBool("disabled") },
				&ShowVec2Field));

			WuiComponentRegistry::Register(Desc(
				"vec4field", "Vec4Field", "Vec4 Field", "Inputs", WuiComponentStatus::Draft,
				"Engine/src/World/WUI/WuiWidgets.cpp",
				"role=vec4-field;id=HashId('showcase.vec4field');value='x,y,z,w'; vec4-axis(id=HashId(str+'.axis.'+i),label='X'/'Y'/'Z'/'W'); 2×2,layout=1",
				"showcase 220x52;layout=1 4",
				ShellIds("vec4field"),
				StateList({ "default", "hover", "focus", "vertical", "disabled" }),
				{ PropText("value", "0,1,0,1"), PropFloat("speed", 0.001f, 1.0f, 0.001f), PropBool("disabled") },
				&ShowVec4Field));

			WuiComponentRegistry::Register(Desc(
				"searchfield", "SearchField", "Search Field", "Inputs", WuiComponentStatus::Draft,
				"Engine/src/World/WUI/Widgets/WuiChrome.cpp",
				"role=text-field;id=HashId('showcase.searchfield') —— P1c-E4 ****;label=,value=,focused ; TextField",
				"showcase 200x24; 18px, 18px",
				ShellIds("searchfield"),
				StateList({ "default", "focus", "disabled" }),
				{ PropText("value", ""), PropText("placeholder", "Search assets"), PropBool("disabled") },
				&ShowSearchField));

			WuiComponentRegistry::Register(Desc(
				"codeeditor", "CodeEditor", "Code Editor", "Inputs", WuiComponentStatus::Draft,
				"Engine/src/World/WUI/WuiCodeEditor.cpp",
				"role=code-editor;id=HashId('showcase.codeeditor');interactive=true;enabled=!readonly;value='<n> lines[/, read-only]';P1c-E4 , Tab ,Escape ; '<CompletionIdPrefix>.<i>' '.status', '.hover'",
				"showcase 280x104; 19×UiScale;ErrorLine state=error",
				ShellIds("codeeditor"),
				StateList({ "default", "focus", "error" }),
				{ PropBool("readonly") },
				&ShowCodeEditor));

			// ---- Containers ----
			WuiComponentRegistry::Register(Desc(
				"tabs", "TabBar", "Tabs", "Containers", WuiComponentStatus::Draft,
				"Engine/src/World/WUI/WuiWidgets.cpp",
				"role=tab-bar;id=HashId('showcase.tabs'); interactive=true —— ,; focused=(P1c-E4);/ kind=tab(id=HashId(str+'.tab.'+i),value=true/false,focused=)",
				"showcase 240x24;; closeRequested",
				ShellIds("tabs"),
				StateList({ "default", "hover", "focus" }),
				{ PropText("tabs", "General,Rendering,Physics"), PropInt("active", 0, 2, 1) },
				&ShowTabs));

			WuiComponentRegistry::Register(Desc(
				"treenode", "TreeNode", "Tree Node", "Containers", WuiComponentStatus::Draft,
				"Engine/src/World/WUI/WuiWidgets.cpp",
				"role=tree-node;id=HashId('showcase.treenode');value=open/closed;leaf=true interactive=false Tab",
				"showcase 190x20;/ '+'/'-' ,",
				ShellIds("treenode"),
				StateList({ "default", "open", "closed", "hover", "focus", "disabled" }),
				{ PropText("label", "Materials"), PropBool("leaf") },
				&ShowTreeNode));

			WuiComponentRegistry::Register(Desc(
				"treeview", "TreeView", "Tree View", "Containers", WuiComponentStatus::Draft,
				"Engine/src/World/WUI/WuiChrome.cpp",
				"role=tree+ tree-item( id= Id —— showcase HashId('showcase.treeview.item.N'),ExtraA11yIds ;value='depth=.. expanded=.. children=..'); P1c-E4 :rect=,value='items=N selected=<>',interactive=true,focused=; focused=true;:↑/↓/Home/End ,←/→ ,Enter",
				"showcase 230x96; 22×Density;",
				A11yIds({ "showcase.treeview", "showcase.treeview.item.0", "showcase.treeview.item.1",
					"showcase.treeview.item.2", "showcase.treeview.item.3" }),
				StateList({ "default", "hover", "selected", "focus", "disabled" }),
				{ PropText("label", "Assets"), PropText("disabled", "Locked"), PropFloat("scroll", 0.0f, 200.0f, 1.0f) },
				&ShowTreeView));

			WuiComponentRegistry::Register(Desc(
				"listview", "ListView", "List View", "Containers", WuiComponentStatus::Draft,
				"Engine/src/World/WUI/WuiChrome.cpp",
				"role=list+ list-row( items[i].Id ,showcase HashId('showcase.listview.item.N'));label=,value=SubLabel,disabled enabled/interactive=false; focused=true;:↑/↓/Home/End (KeyMoveTo),Enter/Space ;",
				"showcase 230x96; 24×Density; theme.PanelBg, ButtonHover",
				A11yIds({ "showcase.listview", "showcase.listview.item.0", "showcase.listview.item.1",
					"showcase.listview.item.2" }),
				StateList({ "default", "hover", "selected", "disabled", "scrolled" }),
				{
					// Content
					Grouped(PropText("label", "Textures"), WuiComponentPropertyGroup::Content,
						"Accessibility label for the list container."),
					Grouped(PropText("rowPrefix", "Row "), WuiComponentPropertyGroup::Content,
						"Prefix for generated row labels in list mode."),
					Grouped(PropInt("rowCount", 0.0f, 1000.0f, 1.0f), WuiComponentPropertyGroup::Layout,
						"Number of virtualized rows (0 = nothing drawn)."),
					Grouped(UnitOf(NumberDefault(PropFloat("rowHeight", 12.0f, 64.0f, 1.0f), 24.0f), "px"),
						WuiComponentPropertyGroup::Layout, "List row height in design units (unset = 24)."),
					// Style
					Grouped(UnitOf(NumberDefault(PropFloat("fontSize", 6.0f, 48.0f, 1.0f), 14.0f), "px"),
						WuiComponentPropertyGroup::Style, "Row text font size in design units (unset = 14)."),
					Grouped(UnitOf(NumberDefault(PropFloat("padding", 0.0f, 64.0f, 1.0f), 6.0f), "px"),
						WuiComponentPropertyGroup::Style, "Content padding in design units (unset = 6)."),
					Grouped(UnitOf(NumberDefault(PropFloat("radius", 0.0f, 32.0f, 1.0f), 3.0f), "px"),
						WuiComponentPropertyGroup::Style,
						"Corner radius in design units (unset = theme.Radius)."),
					PropColor("bg", "#101318", false, "Container background fill (unset = theme.ContentBg)."),
					PropColor("rowColor", "#171B21", false, "Even-row color in list mode (unset = theme.PanelBg)."),
					PropColor("rowColorAlt", "#1C2027", false, "Alternate-row color in list mode (unset = theme.ContentBg)."),
					Grouped(NumberDefault(PropInt("columns", 1.0f, 64.0f, 1.0f), 4.0f),
						WuiComponentPropertyGroup::Layout, "Grid: column count (unset = 4)."),
					Grouped(UnitOf(NumberDefault(PropFloat("cellW", 8.0f, 512.0f, 1.0f), 0.0f), "px"),
						WuiComponentPropertyGroup::Layout,
						"Grid: cell width in design units (0 = auto: container width / columns)."),
					Grouped(UnitOf(NumberDefault(PropFloat("cellH", 8.0f, 256.0f, 1.0f), 24.0f), "px"),
						WuiComponentPropertyGroup::Layout, "Grid: cell height in design units (unset = 24)."),
					PropColor("cellColor", "#171B21", false, "Grid: cell background color (unset = theme.PanelBg)."),
					Grouped(UnitOf(NumberDefault(PropFloat("gap", 0.0f, 64.0f, 1.0f), 2.0f), "px"),
						WuiComponentPropertyGroup::Layout, "Grid: gap between cells in design units (unset = 2)."),
					// Behavior
					Grouped(UnitOf(NumberDefault(PropFloat("scroll", 0.0f, 400.0f, 1.0f), 0.0f), "px"),
						WuiComponentPropertyGroup::Behavior,
						"Runtime scroll offset (driven by the scroll system, not edited by hand)."),
					Grouped(PropBool("disabled"), WuiComponentPropertyGroup::Behavior,
						"Draw in the disabled style."),
				},
				&ShowListView));

			WuiComponentRegistry::Register(Desc(
				"gridview", "GridView", "Grid View", "Containers", WuiComponentStatus::Draft,
				"Engine/src/World/WUI/Widgets/WuiChrome.cpp",
				"role=",
				"showcase 230x96; cellW/cellH , = / cellW",
				ShellIds("gridview"),
				StateList({ "default", "hover", "selected", "disabled", "scrolled" }),
				{
					Grouped(PropText("label", "Textures"), WuiComponentPropertyGroup::Content,
						"Accessibility label for the grid."),
					Grouped(PropInt("rowCount", 0.0f, 1000.0f, 1.0f), WuiComponentPropertyGroup::Layout,
						"Item count (virtualized rows; 0 = empty grid)."),
					Grouped(NumberDefault(PropInt("columns", 1.0f, 64.0f, 1.0f), 3.0f),
						WuiComponentPropertyGroup::Layout, "Column count (unset = 3)."),
					Grouped(UnitOf(NumberDefault(PropFloat("cellW", 8.0f, 512.0f, 1.0f), 60.0f), "px"),
						WuiComponentPropertyGroup::Layout, "Cell width in design units (unset = 60)."),
					Grouped(UnitOf(NumberDefault(PropFloat("cellH", 8.0f, 256.0f, 1.0f), 24.0f), "px"),
						WuiComponentPropertyGroup::Layout, "Cell height in design units (unset = 24)."),
					Grouped(UnitOf(NumberDefault(PropFloat("gap", 0.0f, 64.0f, 1.0f), 2.0f), "px"),
						WuiComponentPropertyGroup::Layout, "Gap between cells in design units (unset = 2)."),
					Grouped(UnitOf(NumberDefault(PropFloat("fontSize", 6.0f, 48.0f, 1.0f), 13.0f), "px"),
						WuiComponentPropertyGroup::Style, "Cell label font size in design units (unset = 13)."),
					Grouped(UnitOf(NumberDefault(PropFloat("radius", 0.0f, 32.0f, 1.0f), 3.0f), "px"),
						WuiComponentPropertyGroup::Style, "Cell corner radius in design units (unset = 3)."),
					PropColor("bg", "#101318", false, "Grid background fill (unset = theme.ContentBg)."),
					PropColor("cellColor", "#171B21", false, "Cell background color (unset = theme.PanelBg)."),
					Grouped(PropBool("disabled"), WuiComponentPropertyGroup::Behavior,
						"Draw in the disabled style."),
				},
				&ShowGridView));

			WuiComponentRegistry::Register(Desc(
				"table.header", "TableHeader", "Table Header", "Containers", WuiComponentStatus::Draft,
				"Engine/src/World/WUI/WuiWidgets.cpp",
				"role=table-header-row;id=HashId('showcase.table.header'); interactive=true —— ,,value='sort=<> asc|desc'; kind=table-header(id=HashId(str+'.col.'+i),value=asc/desc/)",
				"showcase 260x24 + 22px ;",
				ShellIds("table.header"),
				StateList({ "default", "hover", "focus" }),
				{ PropText("columns", "Name,Type,Size"), PropInt("sort", 0, 2, 1), PropBool("ascending") },
				&ShowTableHeader));

			WuiComponentRegistry::Register(Desc(
				"scrollarea", "WuiScrollArea", "Scroll Area", "Containers", WuiComponentStatus::Draft,
				"Engine/src/World/WUI/WuiWidgets.cpp",
				"role=scroll-area; Tab , ↑/↓=40px,PageUp/PageDown=0.9 ,Space=,Home/End=;",
				"showcase 220x96, 8 ×24;state=scrolled",
				ShellIds("scrollarea"),
				StateList({ "default", "scrolled" }),
				{ PropFloat("scroll", 0.0f, 400.0f, 1.0f), PropText("rowPrefix", "Row ") },
				&ShowScrollArea));

			WuiComponentRegistry::Register(Desc(
				"modal", "BeginModal", "Modal Dialog", "Containers", WuiComponentStatus::Draft,
				"Engine/src/World/WUI/WuiWidgets.cpp",
				"role=(; button = HashId('showcase.modal.confirm'/'showcase.modal.cancel')); kind=component-root",
				"ctx.ViewportSize :size ;/,",
				A11yIds({ "showcase.modal", "showcase.modal.confirm", "showcase.modal.cancel" }),
				StateList({ "default", "long-text" }),
				{ PropText("title", "Delete entity?"), PropText("message", "This action cannot be undone."),
					PropText("confirm", "Confirm"), PropText("cancel", "Cancel") },
				&ShowModal));

			WuiComponentRegistry::Register(Desc(
				"empty.state", "EmptyState", "Empty State", "Containers", WuiComponentStatus::Draft,
				"Engine/src/World/WUI/WuiWidgets.cpp",
				"role=empty-state; id = actionLabel DerivedChildId(actionId,'.empty-state.',0), HashId('empty-state:'+title);value=hint;interactive=false; action Button",
				"showcase 280x120; 24px ;state=empty glyph/",
				ShellIds("empty.state"),
				StateList({ "default", "empty" }),
				{ PropText("title", "No assets yet"), PropText("hint", "Import a texture or a model to get started."),
					PropText("action", "Import") },
				&ShowEmptyState));

			WuiComponentRegistry::Register(Desc(
				"splitter", "Splitter", "Splitter", "Containers", WuiComponentStatus::Draft,
				"Engine/src/World/WUI/WuiWidgets.cpp",
				"role=splitter;id=HashId('showcase.splitter');value=; 6px",
				"showcase 200x72; + , [min,max]",
				ShellIds("splitter"),
				StateList({ "default", "hover", "focus" }),
				{ PropFloat("value", 24.0f, 200.0f, 1.0f) },
				&ShowSplitter));

			WuiComponentRegistry::Register(Desc(
				"box", "WuiBox", "Box (Layout)", "Containers", WuiComponentStatus::Draft,
				"Engine/src/World/WUI/WuiWidget.cpp",
				"role=;showcase kind=component-root,interactive=false",
				";Direction/Gap ; intrinsic SolveFlex ——",
				ShellIds("box"),
				StateList({ "default", "row" }),
				{
					Grouped(PropText("title", "Panel"), WuiComponentPropertyGroup::Content,
						"Optional header text drawn inside the top of the panel (empty = no header)."),
					Grouped(UnitOf(NumberDefault(PropFloat("radius", 0.0f, 32.0f, 1.0f), 3.0f), "px"),
						WuiComponentPropertyGroup::Style,
						"Corner radius in design units (unset = theme.Radius)."),
					PropColor("bg", "#22272F", false, "Panel background fill (unset = theme.PanelBg)."),
					PropColor("border", "#2B3138", false, "Panel border color (unset = theme.Border)."),
					Grouped(UnitOf(NumberDefault(PropFloat("shadowSize", 0.0f, 48.0f, 1.0f), 8.0f), "px"),
						WuiComponentPropertyGroup::Style, "Drop shadow spread size in design units (unset = 8; 0 = off)."),
					PropColor("shadowColor", "#00000073", false, "Drop shadow color (unset = #00000073)."),
					Grouped(NumberDefault(PropFloat("bevel", 0.0f, 1.0f, 0.05f), 0.35f),
						WuiComponentPropertyGroup::Style, "Panel surface bevel & top inner rim highlight strength (0..1, unset = 0.35)."),
					Grouped(UnitOf(NumberDefault(PropFloat("gap", 0.0f, 24.0f, 1.0f), 6.0f), "px"),
						WuiComponentPropertyGroup::Layout, "Spacing between child rows in design units."),
					Grouped(PropText("direction", "column"), WuiComponentPropertyGroup::Layout,
						"Layout direction: 'row' or 'column'."),
				},
				&ShowBox));

			WuiComponentRegistry::Register(Desc(
				"spacer", "WuiSpacer", "Spacer", "Containers", WuiComponentStatus::Draft,
				"Engine/src/World/WUI/WuiWidget.cpp",
				"role=;showcase kind=component-root,interactive=false, WuiLabel",
				"= Width×Height;showcase 220x20; 48px",
				ShellIds("spacer"),
				StateList({ "default" }),
				{ PropFloat("width", 0.0f, 240.0f, 1.0f), PropText("left", "Left"), PropText("right", "Right") },
				&ShowSpacer));

			WuiComponentRegistry::Register(Desc(
				"listrow", "WuiListRow", "List Row", "Containers", WuiComponentStatus::Draft,
				"Engine/src/World/WUI/WuiWidget.cpp",
				"role=list-row(SetId :id=HashId('showcase.listrow');label=;value=AccessValue;focused=;P1c-E4 Tab ,Enter/Space OnClick — ,); WuiBox/",
				"showcase 224x72; = FontSize+6;Indent ,/",
				ShellIds("listrow"),
				StateList({ "default", "hover", "selected" }),
				{ PropText("label", "Textures/Icon.png"), PropBool("selected"), PropFloat("indent", 0.0f, 32.0f, 1.0f) },
				&ShowListRow));

			// ---- Chrome ----
			WuiComponentRegistry::Register(Desc(
				"sectionheader", "SectionHeader", "Section Header", "Chrome", WuiComponentStatus::Draft,
				"Engine/src/World/WUI/Widgets/WuiChrome.cpp",
				"role=; kind=component-root,interactive=false; 15",
				"showcase 220x24; + 1px ;",
				ShellIds("sectionheader"),
				StateList({ "default", "long-text" }),
				{ PropText("title", "Transform") },
				&ShowSectionHeader));

			WuiComponentRegistry::Register(Desc(
				"separator", "WuiSeparator", "Separator", "Chrome", WuiComponentStatus::Draft,
				"Engine/src/World/WUI/Widgets/WuiControls.cpp",
				"role=; kind=component-root,interactive=false; —— ; Border ,=thickness",
				"showcase 220x12;,",
				ShellIds("separator"),
				StateList({ "default" }),
				{ PropFloat("thickness", 0.5f, 6.0f, 0.5f) },
				&ShowSeparator));

			WuiComponentRegistry::Register(Desc(
				"breadcrumb", "Breadcrumb", "Breadcrumb", "Chrome", WuiComponentStatus::Draft,
				"Engine/src/World/WUI/Widgets/WuiChrome.cpp",
				"role=breadcrumb;id=HashId('showcase.breadcrumb');interactive=true —— = ;label=,value='segments=N cursor=<>',focused=;:←/→ ,Enter/Space ;",
				"showcase 230x20;,",
				ShellIds("breadcrumb"),
				StateList({ "default", "hover" }),
				{ PropText("path", "assets/textures/icon.png") },
				&ShowBreadcrumb));

			WuiComponentRegistry::Register(Desc(
				"tooltip", "Tooltip", "Tooltip", "Chrome", WuiComponentStatus::Draft,
				"Engine/src/World/WUI/Widgets/WuiChrome.cpp",
				"role=; DrawTooltip , overlay; ctx.Tooltip a11y Tooltip",
				"16/20,; 380px,",
				ShellIds("tooltip"),
				StateList({ "default" }),
				{ PropText("label", "Hover me"), PropText("tooltip", "Adds a new entity to the current scene.") },
				&ShowTooltip));

			WuiComponentRegistry::Register(Desc(
				"label", "WuiLabel", "Label", "Chrome", WuiComponentStatus::Draft,
				"Engine/src/World/WUI/WuiWidget.cpp",
				"role=;showcase kind=component-root,interactive=false;//",
				"showcase 220x20; = × / FontSize+6;",
				ShellIds("label"),
				StateList({ "default", "long-text" }),
				{
					Grouped(PropText("label", "Player Name"), WuiComponentPropertyGroup::Content,
						"Localization key or literal shown when 'text' is not set."),
					Grouped(PropText("text", "Player Name"), WuiComponentPropertyGroup::Content,
						"Label text; takes precedence over 'label' when both are set."),
					Grouped(UnitOf(NumberDefault(PropFloat("fontSize", 6.0f, 48.0f, 1.0f), 15.0f), "px"),
						WuiComponentPropertyGroup::Style, "Font size in design units (unset = 15)."),
					PropColor("color", "#D7DCE3", false, "Text color (unset = theme.Text)."),
					Grouped(PropBool("bold"), WuiComponentPropertyGroup::Style,
						"Draw the text in a bold weight (unset = regular)."),
					Grouped(PropEnum("align", { "left", "center", "right" }), WuiComponentPropertyGroup::Style,
						"Horizontal text alignment inside the node (unset = left)."),
					Grouped(PropBool("wrap"), WuiComponentPropertyGroup::Style,
						"Wrap lines that exceed the node width (unset = off; explicit '\n' always breaks)."),
					Grouped(NumberDefault(PropFloat("lineHeight", 1.0f, 3.0f, 0.05f), 1.25f),
						WuiComponentPropertyGroup::Style,
						"Line advance as a multiple of the font size (unset = 1.25)."),
					Grouped(PropBool("shadow"), WuiComponentPropertyGroup::Style,
						"Draw a subtle 1px drop shadow behind the text for readability over 3D scenes (unset = true)."),
					PropColor("shadowColor", "#0000008C", false, "Text drop shadow color (unset = #0000008C)."),
					Grouped(UnitOf(NumberDefault(PropFloat("outlineSize", 0.0f, 6.0f, 0.5f), 0.0f), "px"),
						WuiComponentPropertyGroup::Style, "Text outline thickness in design units (unset = 0)."),
					PropColor("outlineColor", "#000000D9", false, "Text outline color (unset = #000000D9)."),
				},
				&ShowLabel));

			WuiComponentRegistry::Register(Desc(
				"image", "WuiImage", "Image", "Chrome", WuiComponentStatus::Draft,
				"Engine/src/World/WUI/WuiWidget.cpp",
				"role=;showcase kind=component-root,interactive=false; id WuiTextureRegistry",
				"showcase 96x96; id / UV / tint",
				ShellIds("image"),
				StateList({ "default" }),
				{
					Grouped(PropText("label", "Icon"), WuiComponentPropertyGroup::Content,
						"Accessibility label for the image (the image itself draws no text)."),
					Grouped(HiddenInEditor(PropInt("textureId", 0.0f, 100000.0f, 1.0f)),
						WuiComponentPropertyGroup::Content,
						"Host texture id from WuiTextureRegistry (internal; use `texture` instead)."),
					Grouped(PropText("texture", ""), WuiComponentPropertyGroup::Content,
						"Texture logical path (e.g. 'textures/Icon.wtex'); the host resolves it to a texture. "
						"Takes priority over textureId; unset or unresolvable = empty image placeholder."),
					Grouped(UnitOf(NumberDefault(PropFloat("radius", 0.0f, 32.0f, 1.0f), 3.0f), "px"),
						WuiComponentPropertyGroup::Style,
						"Corner radius in design units (unset = theme.Radius)."),
					PropColor("tint", "#FFFFFF", false, "Tint multiplied into the texture (unset = white)."),
					Grouped(UnitOf(NumberDefault(PropFloat("sliceLeft", 0.0f, 256.0f, 1.0f), 0.0f), "px"),
						WuiComponentPropertyGroup::Layout, "9-Slice left border inset in design units (0 = regular stretch)."),
					Grouped(UnitOf(NumberDefault(PropFloat("sliceTop", 0.0f, 256.0f, 1.0f), 0.0f), "px"),
						WuiComponentPropertyGroup::Layout, "9-Slice top border inset in design units (0 = regular stretch)."),
					Grouped(UnitOf(NumberDefault(PropFloat("sliceRight", 0.0f, 256.0f, 1.0f), 0.0f), "px"),
						WuiComponentPropertyGroup::Layout, "9-Slice right border inset in design units (0 = regular stretch)."),
					Grouped(UnitOf(NumberDefault(PropFloat("sliceBottom", 0.0f, 256.0f, 1.0f), 0.0f), "px"),
						WuiComponentPropertyGroup::Layout, "9-Slice bottom border inset in design units (0 = regular stretch)."),
				},
				&ShowImage));

			WuiComponentRegistry::Register(Desc(
				"badge", "Badge", "Badge", "Chrome", WuiComponentStatus::Draft,
				"Engine/src/World/WUI/Widgets/WuiChrome.cpp",
				"role=; kind=component-root,interactive=false;///;",
				"showcase 168x18,;+ radius<0 = , W≥H",
				ShellIds("badge"),
				StateList({ "default", "long-text" }),
				{ PropText("text", "Material Shader"), PropText("fill", "#2A3038"), PropText("textColor", "#D7DCE3"),
					PropFloat("fontSize", 8.0f, 20.0f, 0.5f), PropBool("bold") },
				&ShowBadge));

			WuiComponentRegistry::Register(Desc(
				"icon", "Icon", "Icon (Tinted)", "Chrome", WuiComponentStatus::Draft,
				"Engine/src/World/WUI/Widgets/WuiChrome.cpp",
				"role=; kind=component-root,interactive=false; id WuiTextureRegistry,tint ;textureId=0 = → ,,",
				"showcase 32x32;",
				ShellIds("icon"),
				StateList({ "default" }),
				{ HiddenInEditor(PropInt("textureId", 0.0f, 100000.0f, 1.0f)), PropText("tint", "#FFFFFF") },
				&ShowIcon));

			// ---- Menus ----
			WuiComponentRegistry::Register(Desc(
				"contextmenu", "BeginContextMenu", "Context Menu", "Menus", WuiComponentStatus::Draft,
				"Engine/src/World/WUI/Widgets/WuiChrome.cpp",
				"role=menu-item( id=HashId('showcase.contextmenu.<action>')); value=checked/unchecked;;",
				"= 22px×itemCount + 8;showcase 4",
				A11yIds({ "showcase.contextmenu", "showcase.contextmenu.copy", "showcase.contextmenu.visible",
					"showcase.contextmenu.delete" }),
				StateList({ "default", "hover", "focus", "disabled" }),
				{ PropText("copy", "Copy"), PropText("visible", "Visible"), PropText("delete", "Delete"),
					PropBool("disabled") },
				&ShowContextMenu));

			// ---- Feedback ----
			WuiComponentRegistry::Register(Desc(
				"progress", "WuiProgress", "Progress Bar", "Feedback", WuiComponentStatus::Draft,
				"Engine/src/World/WUI/WuiWidget.cpp",
				"role=; kind=component-root;Fraction 0..1",
				"showcase 200x12;/ 3px ;",
				ShellIds("progress"),
				StateList({ "default", "disabled" }),
				{
					Grouped(NumberDefault(PropFloat("value", 0.0f, 1.0f, 0.01f), 0.0f),
						WuiComponentPropertyGroup::Content, "Progress fraction, clamped to 0..1."),
					Grouped(PropText("label", "Loading"), WuiComponentPropertyGroup::Content,
						"Accessibility label for the progress bar."),
					Grouped(UnitOf(NumberDefault(PropFloat("radius", 0.0f, 32.0f, 1.0f), 3.0f), "px"),
						WuiComponentPropertyGroup::Style,
						"Corner radius of the track and fill in design units (unset = 3)."),
					PropColor("trackColor", "#101318", false, "Track background color (unset = theme.ContentBg)."),
					PropColor("fillColor", "#4C8DFF", false, "Completed-portion fill color (unset = theme.Accent)."),
					PropColor("border", "#2B3138", false, "Track outline border color (unset = theme.Border)."),
					Grouped(NumberDefault(PropFloat("bevel", 0.0f, 1.0f, 0.05f), 0.65f),
						WuiComponentPropertyGroup::Style, "Fill bar bevel & top inner rim highlight strength (0..1, unset = 0.65)."),
					Grouped(PropBool("disabled"), WuiComponentPropertyGroup::Behavior,
						"Draw in the disabled style."),
				},
				&ShowProgress));

			WuiComponentRegistry::Register(Desc(
				"spinner", "WuiSpinner", "Spinner", "Feedback", WuiComponentStatus::Draft,
				"Engine/src/World/WUI/WuiWidget.cpp",
				"role=; kind=component-root,interactive=false;",
				"showcase 32x32;",
				ShellIds("spinner"),
				StateList({ "default", "disabled" }),
				{
					Grouped(NumberDefault(PropFloat("speed", 0.5f, 20.0f, 0.5f), 5.5f),
						WuiComponentPropertyGroup::Behavior, "Rotation speed in radians per second."),
					Grouped(UnitOf(NumberDefault(PropFloat("strokeWidth", 1.0f, 8.0f, 0.5f), 2.5f), "px"),
						WuiComponentPropertyGroup::Style, "Ring stroke thickness in design units."),
					PropColor("trackColor", "#2B3138", false, "Background ring color."),
					PropColor("color", "#4C8DFF", false, "Active rotating arc color."),
					Grouped(PropBool("disabled"), WuiComponentPropertyGroup::Behavior,
						"Draw in the disabled style."),
				},
				&ShowSpinner));

			WuiComponentRegistry::Register(Desc(
				"plot", "WuiPlot", "Plot", "Chrome", WuiComponentStatus::Draft,
				"Engine/src/World/WUI/Widgets/WuiPlot.cpp",
				"role=; kind=component-root,interactive=false;Samples/Samples2 ,; min/max",
				"showcase 240x96;(Line),bars ;MinValue/MaxValue <= 0 ;WarnThreshold >= 0",
				ShellIds("plot"),
				StateList({ "default", "bars" }),
				{
					PropText("style", "Line"),
					NumberDefault(PropFloat("minValue", 0.0f, 1000.0f, 1.0f), 0.0f),
					NumberDefault(PropFloat("maxValue", 0.0f, 1000.0f, 1.0f), 0.0f),
					NumberDefault(PropFloat("warnThreshold", -1.0f, 1000.0f, 1.0f), 16.0f),
					UnitOf(NumberDefault(PropFloat("minHeight", 40.0f, 320.0f, 1.0f), 96.0f), "px"),
					PropColor("lineColor", "#4DB3FF", false, "Primary series line color (unset = widget default {0.30,0.70,1.00,1.00})."),
					PropColor("fillColor", "#4DB3FF2E", false, "Fill under the primary series (unset = widget default {0.30,0.70,1.00,0.18})."),
					PropColor("gridColor", "#FFFFFF14", false, "Grid line color (unset = widget default {1,1,1,0.08}; no grid when A <= 0.001)."),
					PropColor("thresholdColor", "#FF7359E6", false, "WarnThreshold .")
				},
				&ShowPlot));

			WuiComponentRegistry::Register(Desc(
				"gradient", "GradientFill", "Gradient Fill", "Chrome", WuiComponentStatus::Draft,
				"Engine/src/World/WUI/WuiWidgets.cpp",
				"role=; kind=component-root,interactive=false; TL/TR/BR/BL,,",
				"showcase 220x64;;,",
				ShellIds("gradient"),
				StateList({ "default", "horizontal" }),
				{ PropText("top", "#3D4554"), PropText("bottom", "#0D0F14") },
				&ShowGradient));

			WuiComponentRegistry::Register(Desc(
				"line-segment", "LineSegment", "Line Segment", "Chrome", WuiComponentStatus::Draft,
				"Engine/src/World/WUI/WuiWidgets.cpp",
				"role=; kind=component-root,interactive=false;,=(-dy,dx)/|d|,=*thickness/2, {from+n,to+n,to-n,from-n},|to-from|<0.5",
				"showcase 220x64; = Quad ;thickness , x2 ; ClipScope",
				ShellIds("line-segment"),
				StateList({ "default", "diagonal" }),
				{ PropFloat("thickness", 0.5f, 16.0f, 0.5f), PropText("color", "#E4C08A") },
				&ShowLineSegment));

			WuiComponentRegistry::Register(Desc(
				"collapsible", "CollapsibleHeader", "Section Header (Collapsible)", "Containers",
				WuiComponentStatus::Draft,
				"Engine/src/World/WUI/Widgets/WuiChrome.cpp",
				"role=button;id=HashId('showcase.collapsible');label=title,value=open/closed,interactive=true,focused ;,Enter/Space =",
				"showcase 260x24;;/,",
				ShellIds("collapsible"),
				StateList({ "default", "collapsed", "hover", "focus" }),
				{ PropText("title", "Shader Parameters"), PropText("trailing", "12 items"), PropBool("open") },
				&ShowCollapsibleHeader));

			WuiComponentRegistry::Register(Desc(
				"property-row", "PropertyRow", "Property Row", "Properties", WuiComponentStatus::Draft,
				"Engine/src/World/WUI/WuiWidgets.cpp",
				"role=label/ kind;id= id;label=A11yLabel,value=A11yValue,tooltip=/; kind=button;VEC-H6:ResetModified=false→ ****;VEC-H7:,",
				"24, 20, 24; = min; = − − 4 − ;;LabelIndent = ,****;FieldPlaceholder ,",
				A11yIds({ "showcase.property-row", "showcase.property-row.reset" }),
				StateList({ "default", "hover", "focus", "modified", "mixed", "disabled" }),
				{
					PropText("label", "Move Speed"),
					PropText("tooltip", "Movement speed in units per second (default 5)."),
					PropFloat("value", 0.0f, 20.0f, 0.1f),
					PropFloat("indent", 0.0f, 24.0f, 4.0f),
					PropBool("modified"),
					PropBool("mixed"),
					PropBool("reset"),
					PropBool("disabled"),
				},
				&ShowPropertyRow,
				{
					Item(WuiInteractionKind::Hover, "showcase.property-row", WuiInteractionExpect::PixelChange,
						"Move the mouse to the row center (1 frame) then away (1 frame)",
						"= theme.HoverBg;,"),
					Item(WuiInteractionKind::Click, "showcase.property-row.reset", WuiInteractionExpect::Event,
						"Click the ↺ icon at the row end (available when modified=true)",
						"One reset event; the caller writes the value back to default (disabled state sets Enabled=false with a reason; the node is omitted when ResetModified=false)"),
					Item(WuiInteractionKind::Key, "showcase.property-row.reset", WuiInteractionExpect::Event,
						"Tab ↺ → Enter; Space",
						"Enabled controls join the focus table; disabled ones do not (not reachable by Tab)"),
				}));

			WuiComponentRegistry::Register(Desc(
				"property-group-header", "PropertyGroupHeader", "Property Group Header", "Properties",
				WuiComponentStatus::Draft,
				"Engine/src/World/WUI/WuiWidgets.cpp",
				"role=button;id= id;label=A11yLabel,value=open/closed,interactive=true,focused ;,Enter/Space = ;,",
				"24; = theme.ActiveBg, = theme.PanelHeader, = theme.HoverBg; = ;Trailing ; = − − Trailing; ▶/▼ , 13px,",
				A11yIds({ "showcase.property-group-header", "showcase.property-group-header.reset" }),
				StateList({ "default", "collapsed", "hover", "focus", "modified", "disabled" }),
				{
					PropText("label", "Scores"),
					PropText("tooltip", "Per-level score entries (default 1.5, 2.5, 3.5)."),
					PropText("trailing", "3 items"),
					PropBool("open"),
					PropBool("reset"),
					PropBool("disabled"),
				},
				&ShowPropertyGroupHeader,
				{
					Item(WuiInteractionKind::Click, "showcase.property-group-header",
						WuiInteractionExpect::ValueChange,
						"Click the left half of the group header (avoiding row-end actions) then click again",
						"value open / closed ; -/+ ,"),
					Item(WuiInteractionKind::Click, "showcase.property-group-header.reset",
						WuiInteractionExpect::Event,
						"Click the row-end ↺ (reset=true / modified state)",
						"Collection-level reset (single click restores; callers no longer show a second confirmation; the node is omitted when ResetModified=false)"),
					Item(WuiInteractionKind::Key, "showcase.property-group-header", WuiInteractionExpect::ValueChange,
						"Tab → Enter; Space",
						"Keyboard and click share semantics (focus ring + value migration)"),
				}));

			WuiComponentRegistry::Register(Desc(
				"collection-row", "CollectionRow", "Collection Row", "Properties", WuiComponentStatus::Draft,
				"Engine/src/World/WUI/WuiWidgets.cpp",
				"role=label/ kind;id= id;label=/,value=A11yValue,tooltip=; `-` kind=button,`+` (...add);ActionsOutside=true (, = CollectionActionColumnWidth)",
				"24; = − − 4 − ;Indent ,; 24×24",
				A11yIds({ "showcase.collection-row", "showcase.collection-row.reset",
					"showcase.collection-row.remove" }),
				StateList({ "default", "hover", "focus", "add", "disabled" }),
				{
					PropText("label", "1"),
					PropText("tooltip", "Element 1 of Scores (default 1.5)."),
					PropFloat("value", 0.0f, 20.0f, 0.1f),
					PropBool("reset"),
					PropBool("remove"),
					PropBool("add"),
					PropBool("disabled"),
				},
				&ShowCollectionRow,
				{
					Item(WuiInteractionKind::Click, "showcase.collection-row.reset", WuiInteractionExpect::Event,
						"Click the element row-end `↺` (reset=true / modified state)",
						"Single-item reset (clears only this item; the caller restores the script-declared default)"),
					Item(WuiInteractionKind::Click, "showcase.collection-row.remove", WuiInteractionExpect::Event,
						"Click the element row-end `-`",
						"; erase"),
					Item(WuiInteractionKind::Click, "showcase.collection-row.field",
						WuiInteractionExpect::ValueChange, "Drag horizontally in the value column (or click and type)",
						"(FieldRect),"),
				}));

			WuiComponentRegistry::Register(Desc(
				"collection-action-button", "CollectionActionButton", "Collection Action Button", "Buttons",
				WuiComponentStatus::Draft,
				"Engine/src/World/WUI/WuiWidgets.cpp",
				"role=button;id= id;label=(- / + / x),value=tooltip,tooltip=;,Enter/Space =",
				"24×24;danger=true theme.Danger + 22%",
				A11yIds({ "showcase.collection-action-button" }),
				StateList({ "default", "hover", "focus", "disabled" }),
				{
					PropText("glyph", "-"),
					PropText("tooltip", "Remove this element from the collection"),
					PropBool("danger"),
					PropBool("disabled"),
				},
				&ShowCollectionActionButton,
				{
					Item(WuiInteractionKind::Click, "showcase.collection-action-button",
						WuiInteractionExpect::Event, "Click the button center", "One activation event (the caller performs delete or append)"),
					Item(WuiInteractionKind::Key, "showcase.collection-action-button",
						WuiInteractionExpect::Event, "Tab → Enter; Space",
						"Keyboard and click share semantics"),
				}));

			WuiComponentRegistry::Register(Desc(
				"button.disabled", "ButtonEx", "Button (Disabled + Reason)", "Buttons", WuiComponentStatus::Draft,
				"Engine/src/World/WUI/WuiWidgets.cpp",
				"role=button;id=HashId('showcase.button.disabled');label=label ;enabled=false Enabled=false Value/Tooltip=,Interactive true; DrawFocusRing,Enter/Space =",
				"showcase 148x24;,;primary=true Accent",
				ShellIds("button.disabled"),
				StateList({ "default", "hover", "focus", "disabled", "primary", "long-text" }),
				{ PropText("label", "Assign"), PropText("reason", "Select a material instance first"),
					PropBool("disabled"), PropBool("primary") },
				&ShowButtonEx));

			WuiComponentRegistry::Register(Desc(
				"scrollbar", "ScrollBar", "Scroll Bar", "Containers", WuiComponentStatus::Draft,
				"Engine/src/World/WUI/WuiWidgets.cpp",
				"role=scrollbar;id=HashId('showcase.scrollbar');value='scroll=<y>/<max> ratio=<0..1>'; Enabled/Interactive=true , Enabled/Interactive=false",
				"showcase 14x168;/,",
				ShellIds("scrollbar"),
				StateList({ "default", "hover", "focus", "top", "bottom", "disabled" }),
				{ PropFloat("scroll", 0.0f, 400.0f, 1.0f) },
				&ShowScrollBar));
		}

}
}
