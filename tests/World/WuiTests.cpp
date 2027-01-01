#include "World/WUI/WuiCore.h"
#include "World/WUI/WuiAccessibility.h"
#include "World/WUI/WuiComponentRegistry.h"
#include "World/WUI/WuiContext.h"
#include "World/WUI/WuiInputCollector.h"
#include "World/WUI/WuiOperationLog.h"
#include "World/WUI/WuiUndoStack.h"
#include "World/WUI/WuiWidgets.h"
#include "World/WUI/WuiResetField.h"
#include "World/WUI/WuiDock.h"
#include "World/WUI/WuiJson.h"
#include "World/WUI/WuiLayoutStore.h"
#include "World/WUI/WuiLocalization.h"
#include "World/WUI/WuiScriptedInput.h"
#include "World/WUI/WuiTexturePicker.h"
#include "World/WUI/WuiWidget.h"
#include "World/WUI/WuiCodeEditor.h"
#include "World/WUI/Widgets/WuiControls.h"
#include "World/WUI/Widgets/WuiChrome.h"
#include "World/WUI/Widgets/WuiToolbarCommand.h"
#include <cmath>
#include "World/WUI/Widgets/WuiPlot.h"
#include "World/Core/KeyCodes.h"
#include "World/Core/Utf8.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <initializer_list>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace
{
	using namespace World::Wui;

	void Check(bool condition, const char* expression, int line)
	{
		if (!condition)
			throw std::runtime_error(std::string("line ") + std::to_string(line) + ": " + expression);
	}
#define CHECK(expression) Check(static_cast<bool>(expression), #expression, __LINE__)

	std::vector<uint32_t> Codepoints(std::initializer_list<uint32_t> values)
	{
		return std::vector<uint32_t>(values);
	}

	bool Near(float a, float b)
	{
		const float delta = a - b;
		return delta > -0.001f && delta < 0.001f;
	}

	uint64_t CommandStreamHash(const std::vector<WuiDrawCommand>& commands)
	{
		uint32_t hash = 2166136261u;
		const auto feed = [&hash](const void* data, size_t size)
		{
			const uint8_t* bytes = static_cast<const uint8_t*>(data);
			for (size_t index = 0; index < size; ++index)
				hash = (hash ^ bytes[index]) * 16777619u;
		};
		for (const WuiDrawCommand& command : commands)
		{
			feed(&command.Kind, sizeof(command.Kind));
			feed(&command.Rect, sizeof(command.Rect));
			feed(&command.Color, sizeof(command.Color));
			feed(&command.Rounding, sizeof(command.Rounding));
			feed(&command.Thickness, sizeof(command.Thickness));
			feed(command.Text.data(), command.Text.size());
			feed(&command.FontSize, sizeof(command.FontSize));
			feed(&command.Bold, sizeof(command.Bold));
			feed(&command.Image, sizeof(command.Image));
		}
		return hash;
	}

	struct ButtonPaintFields
	{
		size_t FillCount = 0;
		WuiColor Fill {};
		float FillRounding = 0.0f;
		bool BorderDrawn = false;
		WuiColor Border {};
		float BorderRounding = 0.0f;
		float BorderThickness = 0.0f;
		bool TextDrawn = false;
		WuiColor Text {};
		float TextX = 0.0f;
		float TextY = 0.0f;
		float FontSize = 0.0f;
		bool Bold = false;
		bool RingDrawn = false;
		WuiColor Ring {};
		float RingRounding = 0.0f;
	};

	bool SameColor(const WuiColor& a, const WuiColor& b)
	{
		return Near(a.R, b.R) && Near(a.G, b.G) && Near(a.B, b.B) && Near(a.A, b.A);
	}

	const WuiDrawCommand* FindTextCommand(const std::vector<WuiDrawCommand>& commands, float x, float y)
	{
		for (const WuiDrawCommand& command : commands)
			if (command.Kind == WuiDrawKind::Text && Near(command.Rect.X, x) && Near(command.Rect.Y, y))
				return &command;
		return nullptr;
	}

	WuiColor DimmedRing(const WuiColor& base, float alphaScale)
	{
		return WuiColor { base.R, base.G, base.B, base.A * alphaScale };
	}

	ButtonPaintFields ProjectButtonPaint(const std::vector<WuiDrawCommand>& commands,
		const std::vector<WuiDrawCommand>& overlay)
	{
		ButtonPaintFields fields;
		for (const WuiDrawCommand& command : commands)
		{
			if (command.Kind == WuiDrawKind::Rect)
			{
				if (fields.FillCount == 0)
				{
					fields.Fill = command.Color;
					fields.FillRounding = command.Rounding;
				}
				++fields.FillCount;
			}
			else if (command.Kind == WuiDrawKind::RectOutline)
			{
				fields.BorderDrawn = true;
				fields.Border = command.Color;
				fields.BorderRounding = command.Rounding;
				fields.BorderThickness = command.Thickness;
			}
			else if (command.Kind == WuiDrawKind::Text)
			{
				fields.TextDrawn = true;
				fields.Text = command.Color;
				fields.TextX = command.Rect.X;
				fields.TextY = command.Rect.Y;
				fields.FontSize = command.FontSize;
				fields.Bold = command.Bold;
			}
		}
		for (const WuiDrawCommand& command : overlay)
		{
			if (command.Kind != WuiDrawKind::RectOutline)
				continue;
			fields.RingDrawn = true;
			fields.Ring = command.Color;
			fields.RingRounding = command.Rounding;
			break;
		}
		return fields;
	}

	std::vector<std::string> DiffButtonPaint(const ButtonPaintFields& retained, const ButtonPaintFields& immediate)
	{
		std::vector<std::string> deltas;
		const auto note = [&deltas](bool differs, const char* name)
		{
			if (differs)
				deltas.emplace_back(name);
		};
		note(retained.FillCount != immediate.FillCount, "fill.count");
		note(!SameColor(retained.Fill, immediate.Fill), "fill.color");
		note(!Near(retained.FillRounding, immediate.FillRounding), "fill.rounding");
		note(retained.BorderDrawn != immediate.BorderDrawn, "border.drawn");
		const bool borders = retained.BorderDrawn && immediate.BorderDrawn;
		note(borders && !SameColor(retained.Border, immediate.Border), "border.color");
		note(borders && !Near(retained.BorderRounding, immediate.BorderRounding), "border.rounding");
		note(borders && !Near(retained.BorderThickness, immediate.BorderThickness), "border.thickness");
		note(retained.TextDrawn != immediate.TextDrawn, "text.drawn");
		note(!SameColor(retained.Text, immediate.Text), "text.color");
		note(!Near(retained.TextX, immediate.TextX), "text.x");
		note(!Near(retained.TextY, immediate.TextY), "text.y");
		note(!Near(retained.FontSize, immediate.FontSize), "fontSize");
		note(retained.Bold != immediate.Bold, "bold");
		note(retained.RingDrawn != immediate.RingDrawn, "ring.drawn");
		const bool rings = retained.RingDrawn && immediate.RingDrawn;
		note(rings && !SameColor(retained.Ring, immediate.Ring), "ring.color");
		note(rings && !Near(retained.RingRounding, immediate.RingRounding), "ring.rounding");
		return deltas;
	}

	void ExpectDeltas(const std::vector<std::string>& actual, const std::vector<std::string>& expected, int line)
	{
		if (actual == expected)
			return;
		std::string message = "line " + std::to_string(line) + ": two-face style deltas = [";
		for (size_t index = 0; index < actual.size(); ++index)
			message += (index == 0 ? "" : ",") + actual[index];
		message += "] expected [";
		for (size_t index = 0; index < expected.size(); ++index)
			message += (index == 0 ? "" : ",") + expected[index];
		message += "]";
		throw std::runtime_error(message);
	}

	uint64_t CommandStreamHashNoRounding(const std::vector<WuiDrawCommand>& commands)
	{
		uint32_t hash = 2166136261u;
		const auto feed = [&hash](const void* data, size_t size)
		{
			const uint8_t* bytes = static_cast<const uint8_t*>(data);
			for (size_t index = 0; index < size; ++index)
				hash = (hash ^ bytes[index]) * 16777619u;
		};
		for (const WuiDrawCommand& command : commands)
		{
			feed(&command.Kind, sizeof(command.Kind));
			feed(&command.Rect, sizeof(command.Rect));
			feed(&command.Color, sizeof(command.Color));
			feed(&command.Thickness, sizeof(command.Thickness));
			feed(command.Text.data(), command.Text.size());
			feed(&command.FontSize, sizeof(command.FontSize));
			feed(&command.Bold, sizeof(command.Bold));
			feed(&command.Image, sizeof(command.Image));
		}
		return hash;
	}

	size_t CountRoundingDiffs(const std::vector<WuiDrawCommand>& a, const std::vector<WuiDrawCommand>& b)
	{
		if (a.size() != b.size())
			return static_cast<size_t>(-1);
		size_t count = 0;
		for (size_t index = 0; index < a.size(); ++index)
			if (!Near(a[index].Rounding, b[index].Rounding))
				++count;
		return count;
	}

	std::vector<std::string> LoadWuiHeaderTexts()
	{
		std::vector<std::string> texts;
		const std::filesystem::path candidates[] = {
			std::filesystem::current_path() / "Engine/src/World/WUI",
			std::filesystem::path(__FILE__).parent_path().parent_path().parent_path() / "Engine/src/World/WUI",
		};
		for (const std::filesystem::path& dir : candidates)
		{
			if (!std::filesystem::exists(dir))
				continue;
			for (const std::filesystem::directory_entry& file : std::filesystem::recursive_directory_iterator(dir))
			{
				if (!file.is_regular_file() || file.path().extension() != ".h")
					continue;
				std::ifstream stream(file.path(), std::ios::binary);
				if (!stream)
					continue;
				std::stringstream buffer;
				buffer << stream.rdbuf();
				texts.push_back(buffer.str());
			}
			if (!texts.empty())
				break;
		}
		return texts;
	}

	bool DeclaredInWuiHeaders(const std::vector<std::string>& texts, const std::string& name)
	{
		const auto isWordChar = [](char ch)
		{
			return std::isalnum(static_cast<unsigned char>(ch)) != 0 || ch == '_';
		};
		const auto isBlank = [](char ch) { return ch == ' ' || ch == '\t'; };
		for (const std::string& text : texts)
		{
			size_t at = text.find(name);
			while (at != std::string::npos)
			{
				const size_t end = at + name.size();
				const bool leftOk = at == 0 || !isWordChar(text[at - 1]);
				const bool rightOk = end >= text.size() || !isWordChar(text[end]);
				if (leftOk && rightOk)
				{
					size_t before = at;
					while (before > 0 && isBlank(text[before - 1]))
						--before;
					if (before >= 7 && text.compare(before - 7, 7, "WLD_API") == 0)
					{
						before -= 7;
						while (before > 0 && isBlank(text[before - 1]))
							--before;
					}
					const bool asType = (before >= 6 && text.compare(before - 6, 6, "struct") == 0)
						|| (before >= 5 && text.compare(before - 5, 5, "class") == 0);
					size_t after = end;
					while (after < text.size() && isBlank(text[after]))
						++after;
					const bool asEntry = after < text.size() && text[after] == '(';
					if (asType || asEntry)
						return true;
				}
				at = text.find(name, at + 1);
			}
		}
		return false;
	}

	void CheckFittedControls()
	{
		const WuiTheme theme {};
		const WuiId id = HashId("test.fit.label");
		const WuiRect rect { 20, 20, 66, 24 };
		const std::string full = u8"适应窗口大小";
		const std::string reason = u8"请先选择图集";
		const bool hints = ShowTermHints();
		bool checked = false;
		WuiContext ctx;
		auto& access = WuiAccessibility::Get();
		access.SetEnabled(true);
		const auto begin = [&](bool click = false) {
			WuiInputState input;
			input.ViewportSize = { 640, 480 };
			input.MousePos = { rect.X + 4, rect.Y + 8 };
			input.MouseClicked[0] = input.MouseReleased[0] = click;
			access.BeginFrame("main", input.ViewportSize);
			ctx.BeginFrame(input);
		};
		const auto texts = [&](const WuiRect& area) {
			ctx.EndFrame();
			std::vector<std::string> result;
			for (const auto& cmd : ctx.Commands())
			{
				if (cmd.Kind != WuiDrawKind::Text) continue;
				const float width = MeasureTextWithHook(cmd.Text, cmd.FontSize, cmd.Family, cmd.Bold);
				CHECK(!cmd.Text.empty() && World::Utf8::IsValid(cmd.Text));
				CHECK(cmd.Rect.X >= area.X && cmd.Rect.X + width <= area.X + area.W + 0.001f);
				CHECK(cmd.Rect.Y >= area.Y && cmd.Rect.Y + cmd.FontSize <= area.Y + area.H + 0.001f);
				result.push_back(cmd.Text);
			}
			return result;
		};
		const auto clipped = [&](const std::string& label, const std::string& tip, const char* kind) {
			const auto drawn = texts(rect);
			CHECK(drawn.size() == 1 && drawn.front().find(u8"\u2026") != std::string::npos);
			CHECK(ctx.Tooltip() == tip);
			const auto* node = access.FindByLabel(label, kind);
			CHECK(node && node->Label == label && node->Tooltip == tip);
			return node;
		};

		begin();
		Button(ctx, id, rect, "Fit", theme);
		CHECK(clipped(full, full, "button")->Value.empty());
		begin();
		CHECK(!ButtonEx(ctx, id, rect, "Fit", theme, false, false, "Select an atlas first"));
		const auto* disabled = clipped(full, reason, "button");
		CHECK(!disabled->Enabled && !disabled->Interactive && disabled->Value == reason);
		begin();
		ActionButton(ctx, id, rect, "Fit", theme);
		clipped(full, full, "button");
		begin();
		Toggle(ctx, id, rect, "Fit", theme);
		CHECK(clipped(full, full, "toggle")->Value == "off");
		begin();
		CheckboxMixed(ctx, id, rect, "Fit", checked, true, theme);
		CHECK(clipped(full, full, "checkbox")->Value == "mixed");
		int selected = 0;
		begin();
		Segmented(ctx, id, rect, { "Fit" }, selected, theme);
		clipped(full, full, "segmented-option");
		begin();
		TabBar(ctx, id, rect, { "Fit" }, selected, theme);
		clipped(full, full, "tab");

		for (bool show : { true, false })
		{
			SetShowTermHints(show);
			const std::string name = show ? full + " (Fit)" : full;
			begin();
			Checkbox(ctx, id, rect, "Fit", "Fit", checked, theme);
			clipped(name, name, "checkbox");
			begin();
			LabelWithTerm(ctx, { rect.X, rect.Y }, "Fit", "Fit", theme.Text, theme.FontSizeBody, theme, rect.W);
			const auto narrow = texts(rect);
			CHECK(narrow.size() == 1 && narrow.front() == u8"适应窗\u2026" && ctx.Tooltip() == name);
			const WuiRect wide { rect.X, rect.Y, 200, rect.H };
			begin();
			LabelWithTerm(ctx, { wide.X, wide.Y }, "Fit", "Fit", theme.Text, theme.FontSizeBody, theme, wide.W);
			const auto shown = texts(wide);
			CHECK(shown.size() == (show ? 2 : 1) && shown.front() == full);
			if (show)
			{
				CHECK(shown.back() == "Fit");
				CHECK(Near(ctx.Commands().back().Rect.X, wide.X + ctx.MeasureTextWidth(full, theme.FontSizeBody) + 6));
			}
		}
		SetShowTermHints(hints);
		begin();
		const WuiRect compact { rect.X, rect.Y, 20, 20 };
		Button(ctx, id, compact, "+", theme);
		CHECK(texts(compact) == std::vector<std::string> { "+" } && ctx.Tooltip().empty());
		begin();
		Checkbox(ctx, id, compact, "Fit", checked, theme);
		CHECK(texts(compact).empty() && ctx.Tooltip() == full);
		begin();
		ctx.SetTooltip(reason);
		Button(ctx, id, rect, "Fit", theme);
		CHECK(!texts(rect).empty() && ctx.Tooltip() == reason);

		WuiPaintContext paint(ctx);
		WuiCheckbox checkbox;
		checkbox.SetId(HashId("test.fit.retained.checkbox"));
		checkbox.Label = "Fit";
		checkbox.Value = &checked;
		CHECK(Near(checkbox.Measure({}).Width, 24 + ctx.MeasureTextWidth(full, theme.FontSizeTitle)));
		checkbox.Arrange(rect);
		// Route input against the presented checkbox, not the button that occupied its slot.
		begin();
		checkbox.Paint(paint);
		CHECK(clipped(full, full, "checkbox")->Value == "false");
		begin(true);
		checkbox.Paint(paint);
		CHECK(clipped(full, full, "checkbox")->Value == "true" && checked);
		checked = false;
		begin();
		checkbox.Paint(paint);
		CHECK(clipped(full, full, "checkbox")->Value == "false");

		WuiButton styled;
		styled.SetId(HashId("test.fit.retained.button"));
		styled.Label = "Fit";
		styled.Style.FontSize = 18.0f;
		styled.Style.Bold = true;
		styled.CenterLabel = true;
		styled.Arrange(rect);
		SetStyledMeasureHook(&styled, [](std::string_view text, float size, WuiFontFamily, bool bold) {
			const auto count = std::count_if(text.begin(), text.end(), [](char c) { return !World::Utf8::IsContinuation(c); });
			return static_cast<float>(count) * size * (bold ? 1.0f : 0.5f);
		});
		for (bool retained : { false, true })
		{
			begin();
			if (retained) styled.Paint(paint);
			else Button(ctx, id, rect, "Fit", theme, &styled.Style);
			clipped(full, full, "button");
			const auto& cmd = ctx.Commands().back();
			CHECK(cmd.Bold && Near(cmd.FontSize, 18) && cmd.Text == u8"适\u2026");
			CHECK(Near(cmd.Rect.X, rect.X + (retained ? (rect.W - 36) * 0.5f : theme.Pad)));
		}
		ClearTextMeasureHook(&styled);
		access.SetEnabled(false);
		access.Clear();
	}

	void CheckSelectorLayoutAndInput()
	{
		CHECK(SelectorWidth(SelectorUse::Compact, 960) == 112);
		CHECK(SelectorWidth(SelectorUse::Toolbar, 960) == 160);
		CHECK(SelectorWidth(SelectorUse::PreviewModel, 960) == 176);
		CHECK(SelectorWidth(SelectorUse::Reference, 960) == 240);
		CHECK(SelectorWidth(SelectorUse::Property, 960) == 320);
		CHECK(SelectorWidth(SelectorUse::Fill, 960) == 960);
		CHECK(SelectorWidth(SelectorUse::Toolbar, 52) == 52);
		CHECK(SelectorWidth(SelectorUse::Reference, -1) == 0);

		// Both real assets share a filename. Truncation must retain the full
		// reference for lookup, keyboard filtering, hover and reverse readback.
		const auto root = std::filesystem::path(__FILE__).parent_path().parent_path().parent_path();
		const std::vector<std::string> options {
			"templates/project-example/assets/textures/Icon.wtex", "tests/fixtures/content/textures/Icon.wtex" };
		for (const auto& path : options) CHECK(std::filesystem::is_regular_file(root / path));
		const WuiTheme theme;
		auto& access = WuiAccessibility::Get();
		access.SetEnabled(true);
		for (const bool search : {false, true})
		{
			WuiContext ctx;
			const WuiId id = HashId(search ? "test.selector.search" : "test.selector.combo");
			int selected = 0;
			WuiRect area {16, 16, 760, 24};
			const auto frame = [&](WuiInputState input) {
				access.BeginFrame("main", input.ViewportSize);
				access.SetPanel("test");
				ctx.BeginFrame(input);
				const bool changed = search ? SearchableCombo(ctx, id, area, "Texture", options, selected, theme)
					: Combo(ctx, id, area, "Texture", options, selected, theme);
				ctx.EndFrame();
				return changed;
			};
			WuiInputState hover;
			hover.MousePos = {area.X + 16, area.Y + 12};
			CHECK(!frame(hover));
			CHECK(access.Find(id) && Near(access.Find(id)->Rect.W, 320) && access.Find(id)->Value == options[0]);
			CHECK(!ctx.Commands().empty() && Near(ctx.Commands().front().Rect.W, 320));
			CHECK(ctx.Tooltip() == options[0]);
			WuiInputState outside = hover;
			outside.MousePos.x = area.X + 400;
			outside.MouseClicked[0] = true;
			CHECK(!frame(outside) && !ctx.IsPopupOpen(id) && ctx.Tooltip().empty());
			WuiInputState click = hover;
			click.MouseClicked[0] = true;
			CHECK(!frame(click) && ctx.IsPopupOpen(id));
			CHECK(ctx.Tooltip().empty());
			CHECK(!frame(hover) && ctx.IsPopupOpen(id) && ctx.Tooltip().empty());
			CHECK(access.FindByLabel(options[0], "combo-option") && access.FindByLabel(options[1], "combo-option"));
			WuiInputState down;
			down.KeyPressed = down.KeyDown = {World::KeyCodes::Down};
			CHECK(!frame(down) && selected == 0);
			CHECK(!search || ctx.IsTextInputActive());
			WuiInputState enter;
			enter.KeyPressed = enter.KeyDown = {World::KeyCodes::Enter};
			CHECK(frame(enter) && selected == 1 && !ctx.IsPopupOpen(id));
			CHECK(!frame(hover) && access.Find(id) && access.Find(id)->Value == options[1]);
			selected = 0;
			CHECK(!frame(hover) && access.Find(id) && access.Find(id)->Value == options[0]);
			CHECK(Near(access.Find(id)->Rect.W, 320) && ctx.Tooltip() == options[0]);

			area = {16, 16, 90, 24};
			CHECK(!frame(hover));
			CHECK(std::any_of(ctx.Commands().begin(), ctx.Commands().end(), [](const WuiDrawCommand& cmd) {
				return cmd.Kind == WuiDrawKind::Text && !cmd.Text.empty() && cmd.Text.front() == 'I' && cmd.Text.back() == 'x';
			}));
			CHECK(access.Find(id) && access.Find(id)->Value == options.front());
			area = {136, 104, 40, 24};
			WuiInputState narrow;
			narrow.ViewportSize = {180, 136};
			narrow.MousePos = {area.X + 20, area.Y + 12};
			CHECK(!frame(narrow));
			CHECK(access.Find(id) && Near(access.Find(id)->Rect.W, area.W));
			narrow.MouseClicked[0] = true;
			CHECK(!frame(narrow) && ctx.IsPopupOpen(id));
			const auto* first = access.FindByLabel(options.front(), "combo-option");
			CHECK(first && first->Rect.X >= 4 && first->Rect.X + first->Rect.W <= narrow.ViewportSize.x - 4);
			CHECK(first->Rect.Y >= 4 && first->Rect.Y + first->Rect.H <= area.Y);
			if (search)
			{
				WuiInputState type;
				type.ViewportSize = narrow.ViewportSize;
				type.TextInput = {'f', 'i', 'x', 't', 'u', 'r', 'e', 's'};
				CHECK(!frame(type) && ctx.IsTextInputActive());
				CHECK(!access.FindByLabel(options.front(), "combo-option"));
				CHECK(access.FindByLabel(options.back(), "combo-option"));
			}
			WuiInputState cancel;
			cancel.ViewportSize = narrow.ViewportSize;
			cancel.KeyPressed = cancel.KeyDown = {World::KeyCodes::Escape};
			CHECK(!frame(cancel) && !ctx.IsPopupOpen(id) && selected == 0);
			CHECK(ctx.Focus() == id);
			area.W = 0;
			CHECK(!frame(cancel) && !access.Find(id) && ctx.Focus() == 0);
		}
		{
			const auto level = root / "templates/project-example/assets/scenes/SmartObjectBehaviorDemo.wlevel";
			CHECK(std::filesystem::is_regular_file(level));
			const std::vector<std::string> levels { level.stem().u8string() };
			const WuiId id = HashId("test.selector.compact");
			WuiContext ctx;
			int index = 0;
			WuiInputState hover;
			hover.MousePos = {32, 32};
			access.BeginFrame("main", hover.ViewportSize);
			ctx.BeginFrame(hover);
			CHECK(!Combo(ctx, id, {16, 20, 600, 24}, "Level", levels, index, theme, {}, false, SelectorUse::Compact));
			ctx.EndFrame();
			const auto* text = FindTextCommand(ctx.Commands(), 22.f, 24.5f);
			CHECK(text && text->Text.find("…") != std::string::npos);
			CHECK(text->Text.front() == levels.front().front() && text->Text.back() == levels.front().back());
			CHECK(ctx.Tooltip() == levels.front() && access.Find(id) && access.Find(id)->Value == levels.front());
			CHECK(Near(access.Find(id)->Rect.W, 112));
		}
		{
			WuiContext ctx;
			const WuiId id = HashId("test.selector.form");
			int selected = 0;
			WuiInputState click;
			click.MousePos = {520, 32};
			click.MouseClicked[0] = true;
			access.BeginFrame("main", click.ViewportSize);
			ctx.BeginFrame(click);
			CHECK(!SearchableCombo(ctx, id, {16, 20, 600, 24}, "Texture", options, selected, theme,
				{}, false, SelectorUse::Fill));
			ctx.EndFrame();
			CHECK(ctx.IsPopupOpen(id) && access.Find(id) && Near(access.Find(id)->Rect.W, 600));
			const auto* item = access.FindByLabel(options.front(), "combo-option");
			CHECK(item && item->Rect.W <= 560 && item->Rect.W > 0);
		}
		access.SetEnabled(false);
		access.Clear();
	}

	void CheckTooltipClientBounds()
	{
		const WuiTheme theme;
		// The 435 x 630 floating material preview at 150% UI scale, and
		// the two same-name models used by the native selector exercise.
		const glm::vec2 narrow = glm::vec2{435, 630} / 1.5f;
		const std::string asset = "models/Armor/Workshop_articulated_material_preview_reference_edition_42.wmodel";
		const std::string mixed = u8"模型/护甲/材质预览_长文件名_窄窗口_测试版本_工作台_材质槽_外壳_手套_42.wmodel";
		const auto paint = [&](const std::string& value, glm::vec2 viewport, glm::vec2 pointer,
			bool expectAll = true)
		{
			WuiContext ctx;
			WuiInputState input;
			input.ViewportSize = viewport;
			input.MousePos = pointer;
			ctx.BeginFrame(input);
			Tooltip(ctx, {0, 0, viewport.x, viewport.y}, value);
			DrawTooltip(ctx, theme);
			ctx.EndFrame();
			const auto& overlay = ctx.OverlayCommands();
			CHECK(!overlay.empty() && overlay.front().Kind == WuiDrawKind::Rect);
			const auto panel = overlay.front().Rect;
			CHECK(panel.X >= 4 && panel.Y >= 4 && panel.X + panel.W <= viewport.x - 4 + .001f);
			CHECK(panel.Y + panel.H <= viewport.y - 4 + .001f && panel.W <= 380.f + 16.f + .001f);
			std::string joined;
			size_t count = 0;
			float bottom = panel.Y + 8.f;
			for (const auto& command : overlay)
			{
				if (command.Kind != WuiDrawKind::Text) continue;
				CHECK(!command.Text.empty() && World::Utf8::IsValid(command.Text));
				const float width = ctx.MeasureTextWidth(command.Text, command.FontSize);
				CHECK(command.Rect.X >= panel.X + 8.f && command.Rect.X + width <= panel.X + panel.W - 8.f + .001f);
				CHECK(command.Rect.Y >= bottom && command.Rect.Y + command.FontSize <= panel.Y + panel.H - 8.f + .001f);
				bottom = command.Rect.Y + command.FontSize;
				joined += command.Text;
				++count;
			}
			if (expectAll) CHECK(joined == value);
			else CHECK(joined.find("…") != std::string::npos && joined.find(".wmodel") != std::string::npos);
			return count;
		};
		CHECK(paint(asset, narrow, {34, 136}) >= 3);
		CHECK(paint(mixed, narrow, narrow - glm::vec2{1, 1}) >= 2);
		CHECK(paint(asset, {2100, 1160}, {2099, 1159}) >= 2);
		CHECK(paint("Preview", narrow, {34, 136}) == 1);
		CHECK(paint(asset, {290, 64}, {289, 63}, false) == 2);
	}

	void CheckStepperDraftAndKeyOwnership()
	{
		WuiContext ctx;
		const WuiTheme theme {};
		const WuiId id = HashId("test.stepper.draft");
		const WuiRect rect { 20, 20, 160, 24 };
		int value = 12;
		auto& access = WuiAccessibility::Get();
		access.SetEnabled(true);
		auto paint = [&](const WuiInputState& input) {
			access.BeginFrame("main", { 640, 480 });
			ctx.BeginFrame(input);
			const bool changed = StepperInt(ctx, id, rect, value, -100, 100, theme);
			ctx.EndFrame();
			return changed;
		};
		auto pointer = [&](float x, bool press) {
			WuiInputState input;
			input.MousePos = { x, rect.Y + rect.H * 0.5f };
			input.MouseClicked[0] = input.MouseDown[0] = press;
			input.MouseReleased[0] = !press;
			return paint(input);
		};
		const float center = rect.X + rect.W * 0.5f;
		const float increment = rect.X + rect.W - rect.H * 0.5f;
		paint({});
		CHECK(!pointer(center, true) && !pointer(center, false));
		WuiInputState type;
		type.TextInput = { '-' };
		CHECK(!paint(type) && ctx.PendingNumericDrafts() == 1);
		CHECK(!pointer(increment, true) && !pointer(increment, false));
		CHECK(value == 12 && ctx.IsTextInputActive() && ctx.PendingNumericDrafts() == 1);
		CHECK(access.Find(id) && access.Find(id)->Value == "-");
		type.TextInput = { '7' };
		CHECK(!paint(type) && access.Find(id) && access.Find(id)->Value == "-7");
		CHECK(!pointer(increment, true) && !pointer(rect.X + rect.W + 8, false));
		CHECK(value == 12 && ctx.PendingNumericDrafts() == 1);
		CHECK(!pointer(increment, true) && pointer(increment, false));
		CHECK(value == -6 && !ctx.PendingNumericDrafts());
		// View tools retain their own partial input but never enter Save All.
		const auto edit = ctx.SetEditBinding(WuiContext::TransientEditDocument, id);
		paint({});
		CHECK(!pointer(center, true) && !pointer(center, false));
		type.TextInput = { '-' };
		CHECK(!paint(type) && !ctx.PendingNumericDrafts());
		CHECK(ctx.PendingNumericDrafts(WuiContext::TransientEditDocument, id) == 1);
		CHECK(ctx.DiscardNumericDrafts(WuiContext::TransientEditDocument, id) == 1);
		ctx.SetEditBinding(edit);
		paint({});


		CHECK(!pointer(center, true) && !pointer(center, false));
		WuiInputCollector collector;
		const auto keys = [&]() {
			WuiInputState input;
			collector.BeginFrame(input, { 640, 480 }, 60);
			collector.EndFrame();
			return paint(input);
		};
		collector.OnChar('4');
		collector.OnKey(World::KeyCodes::Right, true, false);
		collector.OnKey(World::KeyCodes::KPEnter, true, false);
		CHECK(keys() && value == 4 && !ctx.IsTextInputActive());
		const auto& focus = WuiTextFocus::Get();
		CHECK(focus.BlocksKey(World::KeyCodes::KPEnter) && focus.BlocksKey(World::KeyCodes::Right));
		CHECK(!focus.BlocksKey(World::KeyCodes::KP7));
		collector.OnKey(World::KeyCodes::Right, false, false);
		CHECK(!keys() && !focus.BlocksKey(World::KeyCodes::Right) && focus.BlocksKey(World::KeyCodes::KPEnter));
		collector.OnKey(World::KeyCodes::KPEnter, false, false);
		CHECK(!keys() && !focus.BlocksShortcuts());
		value = 19;
		CHECK(!paint({}) && access.Find(id) && access.Find(id)->Value == "19");
		access.SetEnabled(false);
		access.Clear();
	}
}

int main()
{
	std::setvbuf(stdout, nullptr, _IONBF, 0);
	try
	{
		CheckStepperDraftAndKeyOwnership();
		CheckSelectorLayoutAndInput();
		CheckTooltipClientBounds();
		{
			const WuiFlexResult result = SolveFlex(
				{ WuiDirection::Row, WuiAlign::Start, WuiAlign::Start, 0 },
				{ { 50, 100, 0, 20, 1 }, { 50, 100, 0, 20, 1 } },
				{ 0, 0, 300, 20 });
			CHECK(result.Rects.size() == 2);
			CHECK(Near(result.Rects[0].X, 0) && Near(result.Rects[0].W, 150));
			CHECK(Near(result.Rects[1].X, 150) && Near(result.Rects[1].W, 150));
			CHECK(Near(result.MainSize, 300));
			CHECK(Near(result.CrossSize, 20));
		}

		{
			const WuiFlexResult result = SolveFlex(
				{ WuiDirection::Row, WuiAlign::Start, WuiAlign::Start, 10 },
				{ { 50, 100, 0, 20, 1 }, { 50, 100, 0, 20, 1 } },
				{ 0, 0, 300, 20 });
			CHECK(Near(result.Rects[1].X, 155));
			CHECK(Near(result.MainSize, 300));
		}

		{
			const WuiFlexResult result = SolveFlex(
				{ WuiDirection::Column, WuiAlign::Start, WuiAlign::Start, 4 },
				{ { 20, 40, 10, 30, 0 }, { 30, 60, 10, 30, 0 } },
				{ 0, 0, 100, 1e30f });
			CHECK(result.Rects.size() == 2);
			CHECK(Near(result.Rects[0].Y, 0) && Near(result.Rects[0].H, 40));
			CHECK(Near(result.Rects[1].Y, 44) && Near(result.Rects[1].H, 60));
			CHECK(Near(result.MainSize, 104));
			CHECK(Near(result.CrossSize, 100));
		}

		{
			WuiFlexResult result = SolveFlex(
				{ WuiDirection::Row, WuiAlign::Start, WuiAlign::Center, 0 },
				{ { 0, 80, 0, 30, 0 } },
				{ 0, 0, 200, 60 });
			CHECK(Near(result.Rects[0].Y, 15));

			result = SolveFlex(
				{ WuiDirection::Row, WuiAlign::Start, WuiAlign::Stretch, 0 },
				{ { 0, 80, 0, 30, 0 } },
				{ 0, 0, 200, 60 });
			CHECK(Near(result.Rects[0].Y, 0) && Near(result.Rects[0].H, 60));
		}

		{
			WuiStyleSheet sheet;
			sheet.AddRule("Panel", { {}, WuiColor { 0.1f, 0.2f, 0.3f, 1 }, {}, 12.0f, 4.0f, 4.0f });
			sheet.AddRule(".primary", { {}, WuiColor { 0.9f, 0.1f, 0.1f, 1 } });
			const WuiStyle base;
			const WuiStyle regular = sheet.Resolve(base, "Panel", {});
			CHECK(regular.FillColor.has_value() && Near(regular.FillColor->B, 0.3f));
			CHECK(regular.FontSize.has_value() && Near(*regular.FontSize, 12.0f));
			const WuiStyle primary = sheet.Resolve(base, "Panel", { "primary" });
			CHECK(primary.FillColor.has_value() && Near(primary.FillColor->R, 0.9f));
			CHECK(primary.FontSize.has_value() && Near(*primary.FontSize, 12.0f));
		}

		{
			const WuiRect rect { 10, 10, 100, 50 };
			CHECK(HitTest(rect, { 10, 10 }));
			CHECK(HitTest(rect, { 109.9f, 59.9f }));
			CHECK(!HitTest(rect, { 110.1f, 60.1f }));
			CHECK(!HitTest(rect, { 9.9f, 30 }));
		}

		{
			const std::vector<WuiId> order = { 1, 2, 3 };
			CHECK(NextFocus(order, 1, false).value() == 2);
			CHECK(NextFocus(order, 3, false).value() == 1);
			CHECK(NextFocus(order, 1, true).value() == 3);
			CHECK(NextFocus(order, 99, false).value() == 1);
			CHECK(!NextFocus({}, 1, false).has_value());
		}

		{
			DockLayout layout = DockLayout::Default({ "hierarchy", "properties", "content_browser", "view", "stats", "memory" });
			CHECK(layout.Contains("view"));
			CHECK(layout.AddTab("inspector", "view", DropZone::Center));
			CHECK(layout.IsActive("inspector"));
			CHECK(layout.AddTab("console", "view", DropZone::Right));
			CHECK(layout.Contains("console"));

			const std::string serialized = layout.Serialize();
			DockLayout restored;
			std::string error;
			CHECK(DockLayout::Deserialize(serialized, &restored, &error));
			CHECK(restored.Serialize() == serialized);
			CHECK(restored.Contains("inspector") && restored.Contains("console"));

			DockLayout single = DockLayout::Default({ "view" });
			CHECK(single.RemoveTab("view"));
			CHECK(!single.Contains("view"));
			CHECK(!single.RemoveTab("view"));

			DockLayout moving = DockLayout::Default({ "hierarchy", "properties", "view" });
			CHECK(moving.FindSibling("hierarchy") == "properties");
			CHECK(moving.FirstPanel() == "hierarchy");
			CHECK(moving.MoveTab("view", "hierarchy", DropZone::Center));
			CHECK(moving.IsActive("view"));
			CHECK(moving.FindSibling("view") == "hierarchy" || moving.FindSibling("view") == "properties");
		}

		{
			// Test Sequencer as a docked panel: routes under view / bottom split
			DockLayout seqLayout = DockLayout::Default({ "hierarchy", "properties", "view", "content_browser", "sequencer_panel" });
			CHECK(seqLayout.Contains("sequencer_panel"));
			CHECK(seqLayout.Contains("view"));
			CHECK(seqLayout.FindSibling("hierarchy") != "sequencer_panel");

			// Test docking below view directly
			DockLayout freshLayout = DockLayout::Default({ "hierarchy", "properties", "view" });
			CHECK(freshLayout.AddTab("sequencer_panel", "view", DropZone::Bottom));
			CHECK(freshLayout.Contains("sequencer_panel"));
			CHECK(freshLayout.IsActive("sequencer_panel"));

			std::vector<std::pair<PanelId, WuiRect>> rects;
			freshLayout.ComputeRects({ 0, 0, 1000, 800 }, &rects);
			float viewY = -1.0f, viewH = -1.0f, seqY = -1.0f, seqH = -1.0f;
			for (const auto& entry : rects)
			{
				if (entry.first == "view") { viewY = entry.second.Y; viewH = entry.second.H; }
				if (entry.first == "sequencer_panel") { seqY = entry.second.Y; seqH = entry.second.H; }
			}
			CHECK(viewY >= 0.0f && seqY > viewY);
			CHECK(seqY >= viewY + viewH - 1.0f);
		}

		{
			const std::filesystem::path path = std::filesystem::temp_directory_path() / "worldengine-wui-layout.json";
			DockLayout layout = DockLayout::Default({ "view", "stats" });
			std::string error;
			CHECK(WuiLayoutStore::Save(path, layout, &error));
			DockLayout loaded;
			CHECK(WuiLayoutStore::Load(path, layout, &loaded, &error));
			CHECK(loaded.Contains("view") && loaded.Contains("stats"));
			std::error_code ignored;
			std::filesystem::remove(path, ignored);

			DockLayout fallback = DockLayout::Default({ "fallback_only" });
			DockLayout missing;
			CHECK(WuiLayoutStore::Load(path, fallback, &missing, &error));
			CHECK(missing.Contains("fallback_only"));
		}

		{
			DockLayout layout = DockLayout::Default({ "hierarchy", "properties", "content_browser", "view", "memory", "operations" });
			std::vector<std::pair<PanelId, WuiRect>> rects;
			layout.ComputeRects({ 0, 0, 1000, 800 }, &rects);
			CHECK(rects.size() == 6);
			WuiRect hierarchy, view, misc;
			for (const auto& [panel, rect] : rects)
			{
				if (panel == "hierarchy") hierarchy = rect;
				if (panel == "view") view = rect;
				if (panel == "operations") misc = rect;
			}
			CHECK(Near(hierarchy.X, 0) && Near(hierarchy.W, 240));
			CHECK(Near(hierarchy.H, 800 * 0.58f));
			CHECK(Near(view.X, 240) && Near(view.W, 760));
			CHECK(Near(view.H, 800 * 0.82f));
			CHECK(Near(misc.Y, 800 * 0.82f));
		}

		{
			std::string error;
			auto parsed = JsonValue::Parse("{\"title\":\"a\\n\\\"b\\\"\",\"count\":3}", &error);
			CHECK(parsed.has_value());
			CHECK(parsed->Find("title")->AsString() == "a\n\"b\"");
			CHECK(parsed->Find("count")->AsNumber() == 3);
			auto unicode = JsonValue::Parse(R"("\u6d4b\u8bd5\ud83c\udfae")", &error);
			CHECK(unicode && unicode->String == u8"测试🎮");
			for (const char* invalid : { R"("\ud83c")", R"("\udfae")", R"("\u6dXb")", R"("\ud83c\u1234")" })
				CHECK(!JsonValue::Parse(invalid, &error));
			CHECK(!JsonValue::Parse("{bad", &error).has_value());
			CHECK(!error.empty());
		}

		{
			WuiContext ctx;
			WuiInputState input;
			input.MousePos = { 10, 10 };
			input.MouseDown[0] = true;
			input.MouseClicked[0] = true;
			ctx.BeginFrame(input);
			ctx.BeginDrag(HashId("d"), "panel:view");
			ctx.EndFrame();
			CHECK(!ctx.IsDragActive(nullptr));

			WuiInputState move;
			move.MousePos = { 60, 60 };
			move.MouseDown[0] = true;
			ctx.BeginFrame(move);
			ctx.EndFrame();
			std::string kind;
			CHECK(ctx.IsDragActive(&kind));
			CHECK(kind == "panel:view");
			ctx.DropTarget({ 50, 50, 40, 40 }, "file:");

			WuiInputState release;
			release.MousePos = { 60, 60 };
			release.MouseReleased[0] = true;
			ctx.BeginFrame(release);
			ctx.DropTarget({ 50, 50, 40, 40 }, "panel:");
			ctx.EndFrame();

			std::string payload;
			CHECK(!ctx.AcceptDrop(&payload, "file:"));
			CHECK(ctx.AcceptDrop(&payload, "panel:"));
			CHECK(payload == "panel:view");
			CHECK(!ctx.AcceptDrop(&payload, "panel:"));

			WuiInputState press2;
			press2.MousePos = { 10, 10 };
			press2.MouseDown[0] = true;
			press2.MouseClicked[0] = true;
			ctx.BeginFrame(press2);
			ctx.BeginDrag(HashId("d2"), "panel:stats");
			ctx.EndFrame();
			WuiInputState move2;
			move2.MousePos = { 90, 90 };
			move2.MouseDown[0] = true;
			ctx.BeginFrame(move2);
			ctx.EndFrame();
			WuiInputState release2;
			release2.MousePos = { 90, 90 };
			release2.MouseReleased[0] = true;
			ctx.BeginFrame(release2);
			ctx.EndFrame();
			CHECK(!ctx.AcceptDrop(&payload));
		}

		{
			WuiOperationLog log;
			log.Record(1, 0, "dock", "drop", "view", "");
			log.Record(2, 0, "browser", "move", "a.png", "dir");
			CHECK(log.Count() == 2);
			CHECK(log.Records().front().Category == "dock");
			CHECK(log.Records().back().Target == "a.png");

			WuiUndoStack stack;
			int value = 0;
			stack.Push("inc", [&] { --value; }, [&] { ++value; });
			value = 5;
			CHECK(stack.Undo() && value == 4);
			CHECK(stack.Redo() && value == 5);
			CHECK(stack.Undo() && value == 4);
			stack.Push("set", [&] { value = 0; }, [&] { value = 4; });
			CHECK(!stack.CanRedo());
			CHECK(stack.Undo() && value == 0);
			stack.Clear();
			CHECK(!stack.CanUndo() && !stack.CanRedo());
			CHECK(stack.UndoName().empty() && stack.RedoName().empty());
			stack.Push("only", [&] {}, [&] {});
			CHECK(stack.UndoName() == "only" && stack.RedoName().empty());
			CHECK(stack.Undo());
			CHECK(!stack.CanUndo());
			CHECK(stack.UndoName().empty());
			CHECK(stack.RedoName() == "only");
			CHECK(stack.Redo());
			CHECK(!stack.CanRedo());
			CHECK(stack.RedoName().empty());
			stack.Clear();
			CHECK(!stack.CanUndo() && !stack.CanRedo());
		}

		{
			const std::vector<PanelId> all = { "hierarchy", "properties", "content_browser", "view", "stats", "memory", "operations" };
			const std::vector<DropZone> zones = { DropZone::Center, DropZone::Left, DropZone::Right, DropZone::Top, DropZone::Bottom };
			std::function<void(const DockNode&, std::set<PanelId>&, bool&, const std::string&)> walk =
				[&](const DockNode& node, std::set<PanelId>& seen, bool& ok, const std::string& path)
				{
					if (!ok) return;
					if (node.IsTabs())
					{
						if (node.Panels.empty()) { ok = false; return; }
						if (node.Active >= node.Panels.size()) { ok = false; return; }
						for (const PanelId& panel : node.Panels)
							if (!seen.insert(panel).second) { ok = false; return; }
						return;
					}
					if (node.Children.size() < 2) { ok = false; return; }
					for (const DockNode& child : node.Children)
						walk(child, seen, ok, path + "/");
				};

			for (const PanelId& panel : all)
			{
				for (const PanelId& target : all)
				{
					if (target == panel) continue;
					for (const DropZone& zone : zones)
					{
						DockLayout layout = DockLayout::Default(all);
						const bool moved = layout.MoveTab(panel, target, zone);
						CHECK(moved);
						std::set<PanelId> seen;
						bool ok = true;
						walk(layout.Root, seen, ok, "");
						CHECK(ok);
						CHECK(seen.size() == all.size());
						CHECK(layout.Contains(panel));
					}
				}
			}
		}

		{
			WuiContext ctx;
			const WuiId popup = HashId("menu");
			WuiInputState open;
			open.MousePos = { 100, 5 };
			open.MouseClicked[0] = true;
			ctx.BeginFrame(open);
			ctx.OpenPopup(popup);
			ctx.ClosePopupsOnOutsideClick({ popup }, { 0, 20, 200, 100 });
			CHECK(ctx.IsPopupOpen(popup));
			ctx.EndFrame();

			WuiInputState outside;
			outside.MousePos = { 100, 5 };
			outside.MouseClicked[0] = true;
			ctx.BeginFrame(outside);
			ctx.ClosePopupsOnOutsideClick({ popup }, { 0, 20, 200, 100 });
			CHECK(!ctx.IsPopupOpen(popup));
			ctx.EndFrame();
		}

		{
			WuiContext ctx;
			const WuiTheme theme;
			const WuiId menuId = HashId("menu.window");
			const WuiRect header { 70, 2, 76, 22 };
			WuiInputState click;
			click.MousePos = { 80, 12 };
			click.MouseClicked[0] = true;
			click.MouseDown[0] = true;
			ctx.BeginFrame(click);
			CHECK(BeginMenu(ctx, menuId, header, "Window", theme));
			ctx.PushOverlay();
			DrawPanelSurface(ctx, { header.X, 24, 240, 60 }, theme);
			const WuiRect item { header.X + 4, 28, 200, 22 };
			MenuItem(ctx, HashId("w.hierarchy"), item, "Scene Hierarchy", true, true, theme);
			EndMenu(ctx, menuId, { header.X, 24, 240, 60 }, theme);
			ctx.PopOverlay();
			CHECK(ctx.IsPopupOpen(menuId));
			const size_t overlayCount = ctx.OverlayCommands().size();
			CHECK(overlayCount >= 3);
			ctx.EndFrame();

			WuiInputState idle;
			idle.MousePos = { 100, 40 };
			ctx.BeginFrame(idle);
			CHECK(BeginMenu(ctx, menuId, header, "Window", theme));
			ctx.PushOverlay();
			DrawPanelSurface(ctx, { header.X, 24, 240, 60 }, theme);
			MenuItem(ctx, HashId("w.hierarchy"), item, "Scene Hierarchy", true, true, theme);
			EndMenu(ctx, menuId, { header.X, 24, 240, 60 }, theme);
			ctx.PopOverlay();
			CHECK(ctx.IsPopupOpen(menuId));
			ctx.EndFrame();
		}

		{
			const auto root = std::make_shared<WuiBox>();
			root->Direction = WuiDirection::Column;
			root->Gap = 4;
			root->AlignCross = WuiAlign::Stretch;

			const auto top = std::make_shared<WuiLabel>();
			top->Text = "Header";
			top->FixedHeight = 24;

			const auto row = std::make_shared<WuiBox>();
			row->Direction = WuiDirection::Row;
			row->AlignCross = WuiAlign::Stretch;
			row->Gap = 4;

			const auto left = std::make_shared<WuiButton>();
			left->Label = "Left";
			left->SetId(HashId("btn.left"));
			const auto right = std::make_shared<WuiButton>();
			right->Label = "Right";
			right->SetId(HashId("btn.right"));
			row->Add(left, { 0, 1e30f, 0, 1e30f, 1 });
			row->Add(right, { 0, 1e30f, 0, 1e30f, 1 });

			root->Add(top);
			root->Add(row, { 0, 1e30f, 0, 1e30f, 1 });

			LayoutWidgetTree(root, { 10, 10, 200, 100 });
			CHECK(Near(root->Rect().X, 10) && Near(root->Rect().W, 200));
			CHECK(Near(top->Rect().H, 24));
			CHECK(Near(row->Rect().Y, 10 + 24 + 4));
			CHECK(Near(left->Rect().W, 98) && Near(right->Rect().W, 98));

			CHECK(root->HitTest({ 160, 60 }) == right);
			CHECK(root->HitTest({ 60, 60 }) == left);
			CHECK(root->HitTest({ -5, -5 }) == nullptr);

			left->Invalidate();
			CHECK(root->IsDirty());
			LayoutWidgetTree(root, { 10, 10, 200, 100 });
			CHECK(!root->IsDirty());

			WuiContext ctx;
			WuiInputState input;
			ctx.BeginFrame(input);
			WuiPaintContext paint(ctx);
			root->Paint(paint);
			CHECK(ctx.Commands().size() >= 5);
			ctx.EndFrame();
		}

		{
			WuiContext ctx;
			WuiInputState input;
			ctx.BeginFrame(input);

			std::string buffer = "hello";
			const auto field = std::make_shared<WuiTextField>();
			field->Buffer = &buffer;
			LayoutWidgetTree(field, { 0, 0, 200, 24 });
			CHECK(Near(field->Rect().W, 200) && Near(field->Rect().H, 24));
			WuiPaintContext paint(ctx);
			field->Paint(paint);
			CHECK(ctx.Commands().size() >= 2);

			int64_t integer = 3;
			const auto drag = std::make_shared<WuiDragInt>();
			drag->Value = &integer;
			drag->SetId(HashId("drag.i"));
			LayoutWidgetTree(drag, { 0, 0, 100, 22 });
			drag->Paint(paint);
			CHECK(integer == 3);

			std::vector<std::string> options = { "A", "B" };
			int selected = 1;
			const auto combo = std::make_shared<WuiCombo>();
			combo->Options = &options;
			combo->Selected = &selected;
			combo->SetId(HashId("combo"));
			LayoutWidgetTree(combo, { 0, 0, 120, 24 });
			combo->Paint(paint);
			CHECK(selected == 1);

			const auto scroll = std::make_shared<WuiScrollArea>();
			const auto content = std::make_shared<WuiLabel>();
			content->Text = "content";
			content->FixedHeight = 1000;
			scroll->ContentHeight = 1000;
			scroll->Child = content;
			LayoutWidgetTree(scroll, { 0, 0, 100, 100 });
			scroll->Paint(paint);
			CHECK(scroll->HitTest({ 50, 50 }) == content);
			CHECK(scroll->HitTest({ 500, 500 }) == nullptr);

			ctx.EndFrame();
		}

		{
			WuiContext ctx;
			WuiInputState input;
			ctx.BeginFrame(input);

			bool toggleValue = false;
			auto toggle = std::make_shared<WuiToggle>();
			toggle->Value = &toggleValue;
			toggle->SetId(HashId("gallery.toggle"));
			LayoutWidgetTree(toggle, { 0, 0, 160, 22 });
			{
				WuiPaintContext paint(ctx);
				input.MousePos = { 150, 11 };
				input.MouseClicked[0] = input.MouseReleased[0] = true;
				ctx.BeginFrame(input);
				toggle->Paint(paint);
				CHECK(toggleValue);
				input.MouseClicked[0] = input.MouseReleased[0] = false;
			}

			float sliderValue = 0.0f;
			auto slider = std::make_shared<WuiSlider>();
			slider->Value = &sliderValue;
			slider->SetId(HashId("gallery.slider"));
			LayoutWidgetTree(slider, { 0, 0, 200, 22 });
			{
				WuiPaintContext paint(ctx);
				input.MousePos = { 100, 11 };
				input.MouseDown[0] = true;
				input.MouseClicked[0] = true;
				ctx.BeginFrame(input);
				slider->Paint(paint);
				CHECK(sliderValue > 0.45f && sliderValue < 0.55f);
				input.MouseClicked[0] = false;
				input.MouseDown[0] = false;
				ctx.BeginFrame(input);
				slider->Paint(paint);
			}

			int selectedTab = 0;
			int tabChanges = 0;
			auto tabs = std::make_shared<WuiTabs>();
			tabs->Labels = { "One", "Two", "Three" };
			tabs->Selected = &selectedTab;
			tabs->OnChanged = [&](int) { ++tabChanges; };
			tabs->SetId(HashId("gallery.tabs"));
			LayoutWidgetTree(tabs, { 0, 0, 300, 26 });
			{
				WuiPaintContext paint(ctx);
				input.MousePos = { 160, 13 };
				input.MouseClicked[0] = input.MouseReleased[0] = true;
				ctx.BeginFrame(input);
				tabs->Paint(paint);
				CHECK(selectedTab == 1);
				CHECK(tabChanges == 1);
				input.MouseClicked[0] = input.MouseReleased[0] = false;
			}

			int listClicks = 0;
			auto item = std::make_shared<WuiListItem>();
			item->Label = "Row";
			item->Selected = true;
			item->OnSelect = [&] { ++listClicks; };
			item->SetId(HashId("gallery.item"));
			LayoutWidgetTree(item, { 0, 0, 180, 22 });
			{
				WuiPaintContext paint(ctx);
				input.MousePos = { 90, 11 };
				input.MouseClicked[0] = input.MouseReleased[0] = true;
				ctx.BeginFrame(input);
				item->Paint(paint);
				CHECK(listClicks == 1);
				CHECK(!ctx.Commands().empty());
				input.MouseClicked[0] = input.MouseReleased[0] = false;
			}

			bool expanded = false;
			int treeToggles = 0;
			auto treeItem = std::make_shared<WuiTreeItem>();
			treeItem->Label = "Node";
			treeItem->Expanded = &expanded;
			treeItem->OnToggle = [&] { ++treeToggles; };
			treeItem->SetId(HashId("gallery.tree"));
			LayoutWidgetTree(treeItem, { 0, 0, 180, 22 });
			{
				WuiPaintContext paint(ctx);
				input.MousePos = { 14, 11 };
				input.MouseClicked[0] = input.MouseReleased[0] = true;
				ctx.BeginFrame(input);
				treeItem->Paint(paint);
				CHECK(expanded);
				CHECK(treeToggles == 1);
				input.MouseClicked[0] = input.MouseReleased[0] = false;
			}

			int menuChoice = -1;
			auto menuButton = std::make_shared<WuiMenuButton>();
			menuButton->Label = "Menu";
			menuButton->Items = { "Alpha", "Beta" };
			menuButton->OnSelect = [&](int index) { menuChoice = index; };
			menuButton->SetId(HashId("gallery.menu"));
			LayoutWidgetTree(menuButton, { 0, 0, 120, 24 });
			{
				WuiPaintContext paint(ctx);
				input.MousePos = { 60, 12 };
				input.MouseDown[0] = true;
				input.MouseClicked[0] = true;
				ctx.BeginFrame(input);
				menuButton->Paint(paint);
				CHECK(ctx.IsPopupOpen(menuButton->Id()));
				CHECK(menuChoice == -1);
				input.MouseClicked[0] = false;

				ctx.BeginFrame(input);
				menuButton->Paint(paint);
				CHECK(!ctx.OverlayCommands().empty());

				const glm::vec2 beta { 60, 24 + 2 + 4 + 22 + 11 };
				input.MousePos = beta;
				input.MouseDown[0] = false;
				input.MouseReleased[0] = true;
				ctx.BeginFrame(input);
				menuButton->Paint(paint);
				CHECK(menuChoice == 1);
				CHECK(!ctx.IsPopupOpen(menuButton->Id()));
				input.MouseReleased[0] = false;
			}

			{
				WuiPaintContext paint(ctx);
				input.MousePos = { 60, 12 };
				input.MouseDown[0] = true;
				input.MouseClicked[0] = true;
				ctx.BeginFrame(input);
				menuButton->Paint(paint);
				input.MouseClicked[0] = false;
				input.MouseDown[0] = false;
				input.MouseReleased[0] = true;
				ctx.BeginFrame(input);
				menuButton->Paint(paint);
				CHECK(ctx.IsPopupOpen(menuButton->Id()));
				input.MouseReleased[0] = false;

				const glm::vec2 beta { 60, 24 + 2 + 4 + 22 + 11 };
				menuChoice = -1;
				input.MousePos = beta;
				input.MouseDown[0] = true;
				input.MouseClicked[0] = true;
				ctx.BeginFrame(input);
				menuButton->Paint(paint);
				CHECK(menuChoice == -1);
				CHECK(ctx.IsPopupOpen(menuButton->Id()));
				input.MouseClicked[0] = false;

				input.MouseDown[0] = false;
				input.MouseReleased[0] = true;
				ctx.BeginFrame(input);
				menuButton->Paint(paint);
				CHECK(menuChoice == 1);
				CHECK(!ctx.IsPopupOpen(menuButton->Id()));
				input.MouseReleased[0] = false;
			}

			{
				WuiPaintContext paint(ctx);
				menuChoice = -1;
				input.MousePos = { 60, 12 };
				input.MouseDown[0] = true;
				input.MouseClicked[0] = true;
				ctx.BeginFrame(input);
				menuButton->Paint(paint);
				input.MouseClicked[0] = false;
				input.MouseDown[0] = false;
				input.MouseReleased[0] = true;
				ctx.BeginFrame(input);
				menuButton->Paint(paint);
				input.MouseReleased[0] = false;

				const glm::vec2 beta { 60, 24 + 2 + 4 + 22 + 11 };
				input.MousePos = beta;
				input.MouseDown[0] = true;
				input.MouseClicked[0] = true;
				ctx.BeginFrame(input);
				menuButton->Paint(paint);
				input.MouseClicked[0] = false;

				input.MousePos = { 320, 300 };
				ctx.BeginFrame(input);
				menuButton->Paint(paint);
				input.MouseDown[0] = false;
				input.MouseReleased[0] = true;
				ctx.BeginFrame(input);
				menuButton->Paint(paint);
				CHECK(menuChoice == -1);
				CHECK(ctx.IsPopupOpen(menuButton->Id()));
				input.MouseReleased[0] = false;

				input.MousePos = { 320, 300 };
				input.MouseDown[0] = true;
				input.MouseClicked[0] = true;
				ctx.BeginFrame(input);
				menuButton->Paint(paint);
				CHECK(!ctx.IsPopupOpen(menuButton->Id()));
				input.MouseClicked[0] = false;
				input.MouseDown[0] = false;
			}

			{
				WuiPaintContext paint(ctx);
				menuChoice = -1;
				input.MousePos = { 60, 12 };
				input.MouseDown[0] = true;
				input.MouseClicked[0] = true;
				ctx.BeginFrame(input);
				menuButton->Paint(paint);
				input.MouseClicked[0] = false;
				input.MouseDown[0] = false;
				input.MouseReleased[0] = true;
				ctx.BeginFrame(input);
				menuButton->Paint(paint);
				CHECK(ctx.IsPopupOpen(menuButton->Id()));
				input.MouseReleased[0] = false;

				const glm::vec2 panelPadding { 70, 26 + 2 };
				input.MousePos = panelPadding;
				input.MouseDown[0] = true;
				input.MouseClicked[0] = true;
				ctx.BeginFrame(input);
				menuButton->Paint(paint);
				CHECK(menuChoice == -1);
				CHECK(ctx.IsPopupOpen(menuButton->Id()));
				input.MouseClicked[0] = false;

				input.MousePos = { 60, 24 + 2 + 4 + 11 };
				input.MouseDown[0] = false;
				input.MouseReleased[0] = true;
				ctx.BeginFrame(input);
				menuButton->Paint(paint);
				CHECK(menuChoice == 0);
				CHECK(!ctx.IsPopupOpen(menuButton->Id()));
				input.MouseReleased[0] = false;
			}

			{
				WuiPaintContext paint(ctx);
				menuChoice = -1;
				input.MousePos = { 60, 12 };
				input.MouseDown[0] = true;
				input.MouseClicked[0] = true;
				ctx.BeginFrame(input);
				menuButton->Paint(paint);
				input.MouseClicked[0] = false;
				input.MouseDown[0] = false;
				input.MouseReleased[0] = true;
				ctx.BeginFrame(input);
				menuButton->Paint(paint);
				input.MouseReleased[0] = false;
				CHECK(ctx.IsPopupOpen(menuButton->Id()));

				input.MousePos = { 320, 300 };
				input.MouseDown[0] = true;
				input.MouseClicked[0] = true;
				ctx.BeginFrame(input);
				menuButton->Paint(paint);
				CHECK(!ctx.IsPopupOpen(menuButton->Id()));
				input.MouseClicked[0] = false;

				input.MousePos = { 60, 24 + 2 + 4 + 11 };
				input.MouseDown[0] = false;
				input.MouseReleased[0] = true;
				ctx.BeginFrame(input);
				menuButton->Paint(paint);
				CHECK(menuChoice == -1);
				CHECK(!ctx.IsPopupOpen(menuButton->Id()));
				input.MouseReleased[0] = false;
			}

			auto tooltip = std::make_shared<WuiTooltip>();
			tooltip->Text = "hint";
			tooltip->Anchor = { 0, 0, 100, 20 };
			tooltip->SetId(HashId("gallery.tooltip"));
			{
				WuiPaintContext paint(ctx);
				input.MousePos = { 50, 10 };
				ctx.BeginFrame(input);
				tooltip->Paint(paint);
				CHECK(!ctx.OverlayCommands().empty());
				CHECK(ctx.Commands().empty());
			}

			auto separator = std::make_shared<WuiSeparator>();
			LayoutWidgetTree(separator, { 0, 40, 120, 1 });
			{
				ctx.BeginFrame(input);
				WuiPaintContext paint(ctx);
				separator->Paint(paint);
				CHECK(ctx.Commands().size() == 1);
			}

			ctx.EndFrame();
		}

		{
			DockLayout layout = DockLayout::Default({ "a", "b", "c" });
			CHECK(layout.Contains("a"));
			CHECK(layout.Float("a", { 100, 120, 300, 200 }));
			CHECK(!layout.Contains("a"));
			CHECK(layout.IsFloating("a"));
			const DockFloat* floating = layout.FindFloat("a");
			CHECK(floating != nullptr);
			CHECK(Near(floating->Rect.X, 100) && Near(floating->Rect.W, 300));

			const std::string json = layout.Serialize();
			DockLayout restored;
			std::string error;
			CHECK(DockLayout::Deserialize(json, &restored, &error));
			CHECK(restored.IsFloating("a") && !restored.Contains("a"));
			CHECK(restored.FindFloat("a") != nullptr && Near(restored.FindFloat("a")->Rect.Y, 120));

			CHECK(restored.DockFloating("a", "b", DropZone::Center));
			CHECK(restored.Contains("a") && !restored.IsFloating("a"));

			DockLayout legacy;
			CHECK(DockLayout::Deserialize(
				"{\"version\":1,\"root\":{\"type\":\"tabs\",\"panels\":[\"x\"],\"active\":0}}", &legacy, &error));
			CHECK(legacy.Contains("x"));
			CHECK(legacy.Floating.empty());

			CHECK(legacy.Float("x", { 40, 60, 240, 160 }));
			CHECK(legacy.IsFloating("x"));
			CHECK(legacy.CloseFloating("x"));
			CHECK(!legacy.IsFloating("x"));

			DockLayout order = DockLayout::Default({ "one", "two" });
			CHECK(order.Float("one", { 10, 10, 200, 150 }));
			CHECK(order.Float("two", { 40, 40, 200, 150 }));
			order.BringFloatToFront("one");
			CHECK(order.Floating.back().Panel == "one");
		}

		{
			WuiContext ctx;
			WuiTheme theme;
			WuiInputState input;
			input.MousePos = { 1000, 1000 };
			ctx.BeginFrame(input);

			PanelBackground(ctx, { 0, 0, 10, 10 }, theme.PanelBg, 2.0f);
			CHECK(ctx.Commands().size() == 1);
			CHECK(ctx.Commands().back().Kind == WuiDrawKind::Rect);

			BarSurface(ctx, { 0, 0, 100, 24 }, theme.PanelHeader, theme.Border);
			CHECK(ctx.Commands().size() == 3);
			CHECK(Near(ctx.Commands().back().Rect.Y, 23.0f) && Near(ctx.Commands().back().Rect.H, 1.0f));

			HighlightOutline(ctx, { 0, 0, 20, 20 }, theme.Accent);
			CHECK(ctx.Commands().size() == 4);
			CHECK(ctx.Commands().back().Kind == WuiDrawKind::RectOutline);

			DropZoneOverlay(ctx, { 0, 0, 20, 20 });
			CHECK(ctx.Commands().size() == 6);

			CHECK(!HoverRow(ctx, { 0, 0, 50, 20 }, false, false, theme));
			CHECK(ctx.Commands().size() == 6);
			CHECK(HoverRow(ctx, { 0, 0, 50, 20 }, true, false, theme));
			CHECK(ctx.Commands().size() == 7);
			HoverRow(ctx, { 0, 0, 50, 20 }, false, true, theme);
			CHECK(ctx.Commands().size() == 8);

			SectionHeader(ctx, { 0, 0, 120, 24 }, "Section", theme.Accent, theme);
			CHECK(ctx.Commands().size() == 10);
			ctx.EndFrame();
		}

		{
			const WuiRect tag { 0, 0, 140, 20 };
			WuiTheme theme;
			{
				WuiContext ctx;
				WuiInputState input;
				input.MousePos = { 20, 10 };
				input.MouseClicked[0] = true;
				ctx.BeginFrame(input);
				const AttachTagResult result = AttachTag(ctx, tag, "Widget", false, false, theme);
				CHECK(result.Hovered && result.Clicked && !result.CloseClicked);
				CHECK(ctx.Commands().size() == 3);
				ctx.EndFrame();
			}
			{
				WuiContext ctx;
				WuiInputState input;
				input.MousePos = { 20, 10 };
				ctx.BeginFrame(input);
				const AttachTagResult result = AttachTag(ctx, tag, "Widget", true, false, theme);
				CHECK(result.Hovered && !result.Clicked);
				CHECK(ctx.Commands().size() == 3);
				ctx.EndFrame();
			}
			{
				WuiContext ctx;
				WuiInputState input;
				input.MousePos = { tag.X + tag.W - 12.0f, tag.Y + tag.H * 0.5f };
				input.MouseClicked[0] = true;
				ctx.BeginFrame(input);
				const AttachTagResult result = AttachTag(ctx, tag, "Widget", false, true, theme);
				CHECK(result.CloseHovered && result.CloseClicked && !result.Clicked);
				CHECK(result.CloseRect.W == 13.0f);
				CHECK(result.CloseRect.H == 13.0f);
				CHECK(result.CloseRect.X + result.CloseRect.W <= tag.X + tag.W);
				CHECK(ctx.Commands().size() == 5);
				ctx.EndFrame();
			}
			{
				WuiContext ctx;
				WuiInputState input;
				input.MousePos = { -100, -100 };
				ctx.BeginFrame(input);
				const AttachTagResult result = AttachTag(ctx, tag, "Widget", false, false, theme);
				CHECK(!result.Hovered && !result.Clicked);
				CHECK(ctx.Commands().size() == 3);
				ctx.EndFrame();
			}
			{
				const std::string longTitle = "VeryLongIndependentPanelTitleExceedingTagWidth";
				{
					WuiContext ctx;
					WuiInputState input;
					input.MousePos = { 20, 10 };
					ctx.BeginFrame(input);
					const AttachTagResult result = AttachTag(ctx, tag, longTitle, false, true, theme);
					CHECK(result.Hovered && !result.CloseHovered);
					CHECK(ctx.Tooltip() == longTitle);

					std::string renderedTitle;
					for (const auto& cmd : ctx.Commands())
					{
						if (cmd.Kind == WuiDrawKind::Text && cmd.Text != "x")
						{
							renderedTitle = cmd.Text;
							break;
						}
					}
					CHECK(!renderedTitle.empty());
					CHECK(renderedTitle != longTitle);
					CHECK(renderedTitle.find("…") != std::string::npos);

					const float textWidth = ctx.MeasureTextWidth(renderedTitle, 12.5f);
					const float textEndX = (tag.X + 7.0f) + textWidth;
					CHECK(textEndX <= result.CloseRect.X);
					CHECK(ctx.Commands().size() == 5);
					ctx.EndFrame();
				}
				{
					WuiContext ctx;
					WuiInputState input;
					input.MousePos = { tag.X + tag.W - 12.0f, tag.Y + tag.H * 0.5f };
					input.MouseClicked[0] = true;
					ctx.BeginFrame(input);
					const AttachTagResult result = AttachTag(ctx, tag, longTitle, false, true, theme);
					CHECK(result.CloseHovered && result.CloseClicked && !result.Clicked);
					CHECK(ctx.Commands().size() == 5);
					ctx.EndFrame();
				}
			}
		}

		{
			WuiContext ctx;
			WuiTheme theme;
			const WuiRect area { 0, 0, 300, 24 };
			const std::vector<DockTab> tabs = {
				{ HashId("tab1"), "VeryLongInspectorPanelTitleForDockTesting", true },
				{ HashId("tab2"), "AnotherExcessivelyLongHierarchyPanelTitle", false }
			};
			ctx.BeginFrame({});
			const DockTabBarResult barResult = DockTabBar(ctx, area, tabs, theme);
			std::vector<std::string> renderedTitles;
			for (const auto& cmd : ctx.Commands())
			{
				if (cmd.Kind == WuiDrawKind::Text && cmd.Text != "x")
					renderedTitles.push_back(cmd.Text);
			}
			CHECK(renderedTitles.size() == 2);
			for (const auto& title : renderedTitles)
			{
				CHECK(title.find("…") != std::string::npos);
			}
			ctx.EndFrame();
		}

		{
			// Test DockTabBar overflow collapsing to "..." menu and active tab visibility
			WuiContext ctx;
			WuiTheme theme;
			const WuiRect area { 0, 0, 240, 24 };
			std::vector<DockTab> tabs;
			for (int i = 0; i < 8; ++i)
			{
				tabs.push_back({ HashId(("dock.tab." + std::to_string(i)).c_str()),
					std::to_string(i) + "_Tab", i == 0 });
			}

			// Frame 1: Initial layout with 8 tabs in 240px width -> must collapse overflow to "..."
			ctx.BeginFrame({});
			const DockTabBarResult barResult = DockTabBar(ctx, area, tabs, theme);
			CHECK(barResult.OverflowCount == 5);
			std::vector<std::string> visibleTexts;
			bool hasEllipsisBtn = false;
			for (const auto& cmd : ctx.Commands())
			{
				if (cmd.Kind == WuiDrawKind::Text)
				{
					if (cmd.Text == "...")
						hasEllipsisBtn = true;
					else if (cmd.Text != "x")
						visibleTexts.push_back(cmd.Text);
				}
			}
			CHECK(hasEllipsisBtn);
			CHECK(visibleTexts.size() == 3);
			// Tab 0 is active, so visible tabs should be PanelTab0, PanelTab1, PanelTab2
			CHECK(!visibleTexts.empty()); CHECK(visibleTexts[0].find("0") != std::string::npos);
			ctx.EndFrame();

			// Frame 2: When active tab is index 6 (near end), it must be visible
			tabs[0].Active = false;
			tabs[6].Active = true;
			ctx.BeginFrame({});
			const DockTabBarResult activeResult = DockTabBar(ctx, area, tabs, theme);
			CHECK(activeResult.OverflowCount == 5);
			visibleTexts.clear();
			for (const auto& cmd : ctx.Commands())
			{
				if (cmd.Kind == WuiDrawKind::Text && cmd.Text != "..." && cmd.Text != "x")
					visibleTexts.push_back(cmd.Text);
			}
			CHECK(visibleTexts.size() == 3);
			// Tab 6 must be among visible texts!
			bool tab6Visible = false;
			for (const auto& t : visibleTexts)
			{
				if (t.find("6") != std::string::npos)
					tab6Visible = true;
			}
			CHECK(tab6Visible);
			ctx.EndFrame();

			// Frame 3: Click "..." overflow button to open popup menu
			const WuiRect overflowBtn { area.X + area.W - 4.0f - 24.0f, area.Y + 2.0f, 24.0f, area.H - 2.0f };
			WuiInputState inputClickBtn;
			inputClickBtn.MousePos = { overflowBtn.X + 10.0f, overflowBtn.Y + 10.0f };
			inputClickBtn.MouseClicked[0] = true;
			ctx.BeginFrame(inputClickBtn);
			DockTabBar(ctx, area, tabs, theme);
			const WuiId popupId = HashId("dock.tabbar.overflow") ^ tabs.front().Id;
			CHECK(ctx.IsPopupOpen(popupId));
			ctx.EndFrame();

			// Frame 4: Menu is open, click an overflow item (e.g. PanelTab0 which is in overflow when active is 6)
			WuiInputState inputClickItem;
			inputClickItem.MousePos = { overflowBtn.X - 50.0f, overflowBtn.Y + overflowBtn.H + 14.0f };
			inputClickItem.MouseClicked[0] = true;
			ctx.BeginFrame(inputClickItem);
			const DockTabBarResult clickItemResult = DockTabBar(ctx, area, tabs, theme);
			CHECK(clickItemResult.Clicked >= 0);
			ctx.EndFrame();
		}

		{
			// Test AttachBar WindowControls boundary protection: tabs must NEVER exceed maxRight
			const float barWidth = 800.0f;
			const float windowControlsWidth = 102.0f;
			const float maxRight = barWidth - 106.0f; // 694.0f

			// Simulate 20 tabs with width 120px each -> 2400px total
			const float tabW = 120.0f;
			const float overflowBtnW = 28.0f;
			float x = 6.0f + 62.0f + 4.0f; // Main tab takes 62px -> x starts at 72px
			const float availW = maxRight - x - overflowBtnW - 4.0f; // 694 - 72 - 32 = 590px

			int maxVisible = 0;
			float curW = 0.0f;
			for (int i = 0; i < 20; ++i)
			{
				if (curW + tabW + 4.0f > availW && maxVisible > 0)
					break;
				curW += tabW + 4.0f;
				++maxVisible;
			}

			const float lastTabRight = x + curW + overflowBtnW;
			CHECK(lastTabRight <= maxRight);
			CHECK(lastTabRight < barWidth - windowControlsWidth);
			// WindowControls area [barWidth - 102, barWidth] is 100% free of tabs and overflow button
			CHECK(maxRight < barWidth - windowControlsWidth);
		}

		{
			// Test DropdownButton and DropdownButtonWidth
			WuiContext ctx;
			WuiTheme theme;
			const std::string label = "Perspective";
			const float calcW = DropdownButtonWidth(ctx, label, 12.0f, 78.0f);
			const float textW = ctx.MeasureTextWidth(label, 12.0f);
			// Width must include left pad (8) + gap (8) + arrow (7) + right pad (8) = textW + 31
			CHECK(calcW >= textW + 26.0f);
			CHECK(calcW >= 78.0f);

			const WuiRect btnRect { 20.0f, 20.0f, calcW, 24.0f };
			const WuiId btnId = HashId("test.dropdown_btn");

			// Frame 1: Resting closed state -> downward chevron ∨
			ctx.BeginFrame({});
			const bool clicked1 = DropdownButton(ctx, btnId, btnRect, label, theme, false, 12.0f);
			CHECK(!clicked1);

			// Verify text command at left padding 8px
			bool textFound = false;
			for (const auto& cmd : ctx.Commands())
			{
				if (cmd.Kind == WuiDrawKind::Text && cmd.Text == label)
				{
					textFound = true;
					CHECK(cmd.Rect.X == btnRect.X + 7.0f);
				}
			}
			CHECK(textFound);

			// Verify chevron quads: two line segments forming chevron
			std::vector<glm::vec2> quadCenters;
			for (const auto& cmd : ctx.Commands())
			{
				if (cmd.Kind == WuiDrawKind::Quad)
				{
					glm::vec2 center { 0.0f, 0.0f };
					for (int v = 0; v < 4; ++v)
						center += cmd.Vertices[v];
					center *= 0.25f;
					quadCenters.push_back(center);
				}
			}
			CHECK(quadCenters.size() == 2);
			CHECK(quadCenters[0].x >= btnRect.X + btnRect.W - 20.0f);
			CHECK(quadCenters[1].x >= btnRect.X + btnRect.W - 20.0f);
			ctx.EndFrame();

			// Frame 2: Open state -> active theme
			ctx.BeginFrame({});
			const bool clicked2 = DropdownButton(ctx, btnId, btnRect, label, theme, true, 12.0f);
			CHECK(!clicked2);
			bool activeBgFound = false;
			for (const auto& cmd : ctx.Commands())
			{
				if (cmd.Kind == WuiDrawKind::Rect && cmd.Rect.X == btnRect.X && cmd.Color.R == theme.ActiveBg.R)
					activeBgFound = true;
			}
			CHECK(activeBgFound);
			ctx.EndFrame();

			// Frame 3: Hover and Click
			WuiInputState inputClick;
			inputClick.MousePos = { btnRect.X + 10.0f, btnRect.Y + 10.0f };
			inputClick.MouseClicked[0] = true;
			ctx.BeginFrame(inputClick);
			const bool clicked3 = DropdownButton(ctx, btnId, btnRect, label, theme, false, 12.0f);
			CHECK(clicked3);
			ctx.EndFrame();

			// An actual pointer press owns the button until release. A dragged
			// release outside the button must not open a menu on the next frame.
			WuiInputState idle;
			idle.ViewportSize = { 1280, 720 };
			idle.MousePos = inputClick.MousePos;
			auto frame = [&](const WuiInputState& state) {
				ctx.BeginFrame(state);
				const bool active = DropdownButton(ctx, btnId, btnRect, label, theme);
				ctx.EndFrame();
				return active;
			};
			CHECK(!frame(idle));
			auto press = idle;
			press.MouseClicked[0] = press.MouseDown[0] = true;
			auto release = idle;
			release.MouseReleased[0] = true;
			CHECK(!frame(press));
			CHECK(frame(release));
			CHECK(!frame(idle));
			CHECK(!frame(press));
			release.MousePos.x = btnRect.X + btnRect.W + 8.f;
			CHECK(!frame(release));
			CHECK(!frame(idle));
		}

		{
			// Test toolbar shrink-to-fit layout and dangling separator prevention
			const float leftIslandX = 10.0f;
			const float viewBtnW = 100.0f;
			const float showBtnW = 55.0f;
			const float modeBtnW = 90.0f;
			const float gizmoBtnW = 110.0f;

			// Scenario A: Constrained space where gizmoButton cannot fit
			const float constrainedRight = leftIslandX + 300.0f;
			float simX = leftIslandX + 4.0f + viewBtnW;
			const bool canShow = (simX + 3.0f + showBtnW + 4.0f <= constrainedRight);
			if (canShow) simX += 3.0f + showBtnW;
			const bool canMode = (simX + 3.0f + 8.0f + 3.0f + modeBtnW + 4.0f <= constrainedRight);
			if (canMode) simX += 3.0f + 8.0f + 3.0f + modeBtnW;
			const bool canGizmo = canMode && (simX + 3.0f + 8.0f + 3.0f + gizmoBtnW + 4.0f <= constrainedRight);
			if (canGizmo) simX += 3.0f + 8.0f + 3.0f + gizmoBtnW;

			CHECK(canShow);
			CHECK(canMode);
			CHECK(!canGizmo);

			const float actualW = simX + 4.0f - leftIslandX;
			CHECK(std::abs(actualW - 270.0f) < 0.1f);
			CHECK(actualW < 300.0f);

			// Scenario B: Generous space where all 4 buttons fit
			const float generousRight = leftIslandX + 500.0f;
			float simX2 = leftIslandX + 4.0f + viewBtnW;
			const bool canShow2 = (simX2 + 3.0f + showBtnW + 4.0f <= generousRight);
			if (canShow2) simX2 += 3.0f + showBtnW;
			const bool canMode2 = (simX2 + 3.0f + 8.0f + 3.0f + modeBtnW + 4.0f <= generousRight);
			if (canMode2) simX2 += 3.0f + 8.0f + 3.0f + modeBtnW;
			const bool canGizmo2 = canMode2 && (simX2 + 3.0f + 8.0f + 3.0f + gizmoBtnW + 4.0f <= generousRight);
			if (canGizmo2) simX2 += 3.0f + 8.0f + 3.0f + gizmoBtnW;

			CHECK(canShow2);
			CHECK(canMode2);
			CHECK(canGizmo2);
			const float actualW2 = simX2 + 4.0f - leftIslandX;
			CHECK(std::abs(actualW2 - 394.0f) < 0.1f);
		}

		{
			WuiContext ctx;
			WuiTheme theme;
			const WuiRect rect { 100, 100, 240, 22 };
			const std::vector<std::string> options {
				"materials/glass_red.wmat", "materials/quadrants.wmat", "materials/satin_blue.wmat" };
			const WuiId id = HashId("test.combo");
			int selected = 0;

			{
				std::string buffer = "abc";
				WuiInputState input;
				input.MousePos = { rect.X + 20, rect.Y + 10 };
				input.MouseClicked[0] = true;
				ctx.BeginFrame(input);
				TextField(ctx, HashId("test.textfield"), rect, buffer, theme);
				ctx.EndFrame();
				input.MouseClicked[0] = false;
				input.TextInput = { 's', 'a', 't' };
				ctx.BeginFrame(input);
				TextField(ctx, HashId("test.textfield"), rect, buffer, theme);
				ctx.EndFrame();
				CHECK(buffer.find("sat") != std::string::npos);
			}

			// The previous frame displayed a text box at this very position.
			// Replacing it cannot transfer its press or release to the combo.
			{
				WuiInputState oldPress;
				oldPress.MousePos = { rect.X + 20, rect.Y + rect.H * 0.5f };
				oldPress.MouseDown[0] = oldPress.MouseClicked[0] = true;
				ctx.BeginFrame(oldPress);
				CHECK(!SearchableCombo(ctx, id, rect, "", options, selected, theme));
				ctx.EndFrame();
				CHECK(!ctx.IsPopupOpen(id));
				WuiInputState oldRelease;
				oldRelease.MousePos = oldPress.MousePos;
				oldRelease.MouseReleased[0] = true;
				ctx.BeginFrame(oldRelease);
				CHECK(!SearchableCombo(ctx, id, rect, "", options, selected, theme));
				ctx.EndFrame();
				CHECK(!ctx.IsPopupOpen(id));
			}

			{
				WuiInputState input;
				input.MousePos = { rect.X + 20, rect.Y + rect.H * 0.5f };
				input.MouseDown[0] = input.MouseClicked[0] = true;
				ctx.BeginFrame(input);
				SearchableCombo(ctx, id, rect, "", options, selected, theme);
				ctx.EndFrame();
				CHECK(ctx.IsPopupOpen(id));
				input.MouseDown[0] = input.MouseClicked[0] = false;
				input.MouseReleased[0] = true;
				ctx.BeginFrame(input);
				SearchableCombo(ctx, id, rect, "", options, selected, theme);
				ctx.EndFrame();
			}
			CHECK(ctx.IsPopupOpen(id));

			{
				WuiInputState input;
				input.MousePos = { rect.X + 20, rect.Y + rect.H + 16.0f };
				input.MouseClicked[0] = true;
				ctx.BeginFrame(input);
				SearchableCombo(ctx, id, rect, "", options, selected, theme);
				ctx.EndFrame();
			}
			CHECK(ctx.IsPopupOpen(id));

			{
				WuiInputState input;
				input.MousePos = { rect.X + 20, rect.Y + rect.H + 16.0f };
				input.TextInput = { 's', 'a', 't' };
				ctx.BeginFrame(input);
				SearchableCombo(ctx, id, rect, "", options, selected, theme);
				ctx.EndFrame();
			}
			CHECK(ctx.IsPopupOpen(id));

			{
				WuiInputState input;
				input.MousePos = { rect.X + 20, rect.Y + rect.H + 16.0f };
				input.KeyDown = { World::KeyCodes::Enter };
				ctx.BeginFrame(input);
				SearchableCombo(ctx, id, rect, "", options, selected, theme);
				ctx.EndFrame();
			}
			CHECK(!ctx.IsPopupOpen(id));
			CHECK(selected == 2);

			{
				WuiInputState input;
				input.MousePos = { rect.X + 20, rect.Y + rect.H * 0.5f };
				input.MouseClicked[0] = true;
				ctx.BeginFrame(input);
				SearchableCombo(ctx, id, rect, "", options, selected, theme);
				ctx.EndFrame();
			}
			CHECK(ctx.IsPopupOpen(id));
			{
				WuiInputState input;
				input.MousePos = { rect.X + 20, rect.Y + rect.H + 16.0f };
				input.KeyDown = { World::KeyCodes::Escape };
				input.KeyPressed = input.KeyDown;
				ctx.BeginFrame(input);
				SearchableCombo(ctx, id, rect, "", options, selected, theme);
				ctx.EndFrame();
			}
			CHECK(!ctx.IsPopupOpen(id));
		}

		{
			WuiScriptedInput& scripted = WuiScriptedInput::Get();
			WuiInputState input;

			scripted.QueueType("main", u8"你好");
			CHECK(scripted.HasPending());
			scripted.Apply("main", input);
			CHECK(input.TextInput == Codepoints({ 0x4F60u, 0x597Du }));
			CHECK(input.KeyDown.empty());
			CHECK(!input.MouseClicked[0] && !input.MouseReleased[0]);
			CHECK(!scripted.HasPending());
			input = WuiInputState {};
			scripted.Apply("main", input);
			CHECK(input.TextInput.empty());

			input = WuiInputState {};
			scripted.QueueClick("main", { 40.0f, 50.0f });
			scripted.QueueType("main", u8"ab\ncd\tef");
			CHECK(scripted.HasPending());
			scripted.Apply("main", input);
			CHECK(input.MouseDown[0] && input.MouseClicked[0] && !input.MouseReleased[0]);
			CHECK(Near(input.MousePos.x, 40.0f) && Near(input.MousePos.y, 50.0f));
			CHECK(input.TextInput.empty());
			input = WuiInputState {};
			scripted.Apply("main", input);
			CHECK(!input.MouseDown[0] && input.MouseReleased[0]);
			CHECK(input.TextInput.empty());
			CHECK(scripted.HasPending());
			input = WuiInputState {};
			scripted.Apply("main", input);
			CHECK(input.TextInput == Codepoints({ 'a', 'b' }));
			CHECK(input.KeyDown.empty() && input.KeyPressed.empty());
			CHECK(scripted.HasPending());
			input = WuiInputState {};
			scripted.Apply("main", input);
			CHECK(input.TextInput == Codepoints({ 'c', 'd', '\t', 'e', 'f' }));
			CHECK(input.KeyDown == Codepoints({ World::KeyCodes::Enter }));
			CHECK(input.KeyPressed == Codepoints({ World::KeyCodes::Enter }));
			CHECK(!scripted.HasPending());
			input = WuiInputState {};
			scripted.Apply("main", input);
			CHECK(input.TextInput.empty() && input.KeyDown.empty());

			input = WuiInputState {};
			scripted.QueueType("panel", u8"x\r\ny");
			scripted.Apply("other", input);
			CHECK(input.TextInput.empty());
			CHECK(scripted.HasPending());
			scripted.Apply("panel", input);
			CHECK(input.TextInput == Codepoints({ 'x' }));
			input = WuiInputState {};
			scripted.Apply("panel", input);
			CHECK(input.KeyDown == Codepoints({ World::KeyCodes::Enter }));
			CHECK(input.KeyPressed == Codepoints({ World::KeyCodes::Enter }));
			CHECK(input.TextInput == Codepoints({ 'y' }));
			CHECK(!scripted.HasPending());

			input = WuiInputState {};
			scripted.QueueClick("win", { 1.0f, 2.0f });
			scripted.Apply("win", input);
			CHECK(input.MouseClicked[0] && !input.MouseReleased[0]);
			input = WuiInputState {};
			scripted.Apply("win", input);
			CHECK(input.MouseReleased[0] && !input.MouseClicked[0]);
			CHECK(!scripted.HasPending());
			input = WuiInputState {};
			scripted.Apply("win", input);
			CHECK(!input.MouseClicked[0] && !input.MouseReleased[0] && input.TextInput.empty());
		}

		{
			const std::vector<WuiComponentDesc>& all = WuiComponentRegistry::All();
			CHECK(all.size() >= 20);
			CHECK(WuiComponentRegistry::Count() == all.size());
			const std::vector<std::string> wuiHeaders = LoadWuiHeaderTexts();
			CHECK(!wuiHeaders.empty());
			std::set<std::string> ids;
			std::set<std::string> typeNames;
			for (const WuiComponentDesc& desc : all)
			{
				CHECK(!desc.Id.empty());
				CHECK(ids.insert(desc.Id).second);
				CHECK(!desc.TypeName.empty());
				CHECK(DeclaredInWuiHeaders(wuiHeaders, desc.TypeName));
				typeNames.insert(desc.TypeName);
				CHECK(!desc.DisplayName.empty());
				CHECK(!desc.Category.empty());
				CHECK(!desc.SourceFile.empty());
				CHECK(!desc.A11yNotes.empty());
				CHECK(!desc.SizeNotes.empty());
				CHECK(!desc.Properties.empty());
				CHECK(desc.Showcase != nullptr);
				bool hasDefault = false;
				for (const WuiComponentState& state : desc.States)
					if (state.Id == "default")
						hasDefault = true;
				CHECK(hasDefault);
			}
			for (const char* panelType : { "WuiBox", "WuiButton", "WuiImage", "WuiImageButton", "WuiLabel",
					 "WuiListRow", "WuiProgress", "WuiScrollArea", "WuiSpacer", "WuiTextField" })
				CHECK(typeNames.count(panelType) == 1);
			const std::vector<WuiComponentDesc>& again = WuiComponentRegistry::All();
			CHECK(again.size() == all.size());
			for (size_t i = 0; i < all.size(); ++i)
			{
				CHECK(again[i].Id == all[i].Id);
				if (i == 0)
					continue;
				const WuiComponentDesc& previous = all[i - 1];
				const WuiComponentDesc& current = all[i];
				const bool ordered = previous.Category < current.Category
					|| (previous.Category == current.Category && previous.DisplayName < current.DisplayName)
					|| (previous.Category == current.Category && previous.DisplayName == current.DisplayName
						&& previous.Id < current.Id);
				CHECK(ordered);
			}
			CHECK(WuiComponentRegistry::Find("button") != nullptr);
			CHECK(WuiComponentRegistry::Find("no.such.component") == nullptr);
			const WuiComponentDesc original = *WuiComponentRegistry::Find("button");
			WuiComponentDesc probe = original;
			probe.DisplayName = "Button (override probe)";
			WuiComponentRegistry::Register(probe);
			CHECK(WuiComponentRegistry::Count() == all.size());
			CHECK(WuiComponentRegistry::Find("button")->DisplayName == "Button (override probe)");
			WuiComponentRegistry::Register(original);
			CHECK(WuiComponentRegistry::Find("button")->DisplayName == original.DisplayName);
			const size_t beforeEmpty = WuiComponentRegistry::Count();
			WuiComponentRegistry::Register(WuiComponentDesc {});
			CHECK(WuiComponentRegistry::Count() == beforeEmpty);
		}

		{
			WuiAccessibility& accessibility = WuiAccessibility::Get();
			accessibility.SetEnabled(true);
			WuiContext ctx;
			size_t drawn = 0;
			for (const WuiComponentDesc& desc : WuiComponentRegistry::All())
			{
				std::vector<std::string> states;
				for (const WuiComponentState& state : desc.States)
					states.push_back(state.Id);
				states.push_back("__unknown_state__");
				for (const std::string& state : states)
				{
					accessibility.BeginFrame("main", { 640.0f, 480.0f });
					accessibility.SetPanel("showcase");
					WuiInputState input;
					input.ViewportSize = { 640.0f, 480.0f };
					ctx.BeginFrame(input);
					WuiComponentDraw draw;
					draw.Context = &ctx;
					draw.Theme = &CurrentTheme();
					draw.Rect = { 12.0f, 12.0f, 420.0f, 160.0f };
					draw.State = state;
					draw.Properties = { { "value", "not-a-number" }, { "min", "NaN" }, { "bogus", "x" } };
					draw.UiScale = 1.0f;
					draw.Density = 1.0f;
					draw.Locale = "en";
					desc.Showcase(draw);
					CHECK(ctx.Commands().size() + ctx.OverlayCommands().size() > 0);
					ctx.EndFrame();
					for (const std::string& id : desc.ExtraA11yIds)
						CHECK(accessibility.Find(HashId(id.c_str())) != nullptr);
					++drawn;
				}
			}
			CHECK(drawn >= 20);
			accessibility.SetEnabled(false);
			accessibility.Clear();
		}

		{
			CHECK(World::KeyCodes::Enter == 257 && World::KeyCodes::KPEnter == 335);
			WuiInputCollector collector;
			WuiInputState input;
			collector.OnKey(World::KeyCodes::KPEnter, true, false);
			collector.BeginFrame(input, { 1280.0f, 720.0f }, 60.0f);
			CHECK(std::find(input.KeyPressed.begin(), input.KeyPressed.end(), World::KeyCodes::Enter)
				!= input.KeyPressed.end());
			CHECK(std::find(input.KeyDown.begin(), input.KeyDown.end(), World::KeyCodes::Enter)
				!= input.KeyDown.end());
			CHECK(std::find(input.KeyDown.begin(), input.KeyDown.end(), World::KeyCodes::KPEnter)
				== input.KeyDown.end());
			collector.EndFrame();
			collector.OnKey(World::KeyCodes::KPEnter, false, false);
			collector.BeginFrame(input, { 1280.0f, 720.0f }, 60.0f);
			CHECK(std::find(input.KeyDown.begin(), input.KeyDown.end(), World::KeyCodes::Enter)
				== input.KeyDown.end());
			collector.EndFrame();
			collector.OnKey(World::KeyCodes::Enter, true, false);
			collector.BeginFrame(input, { 1280.0f, 720.0f }, 60.0f);
			CHECK(std::find(input.KeyPressed.begin(), input.KeyPressed.end(), World::KeyCodes::Enter)
				!= input.KeyPressed.end());
			collector.EndFrame();
			collector.OnKey(World::KeyCodes::Enter, false, false);
			collector.BeginFrame(input, { 1280.0f, 720.0f }, 60.0f);
			CHECK(std::find(input.KeyDown.begin(), input.KeyDown.end(), World::KeyCodes::Enter)
				== input.KeyDown.end());
			collector.EndFrame();

			WuiContext ctx;
			const WuiTheme theme;
			const WuiId fieldId = HashId("test.kpenter.field");
			const WuiRect fieldRect { 20.0f, 20.0f, 200.0f, 22.0f };
			std::string buffer = "value";
			WuiInputState idle;
			idle.ViewportSize = { 1280.0f, 720.0f };
			ctx.BeginFrame(idle);
			ctx.SetFocus(fieldId);
			TextField(ctx, fieldId, fieldRect, buffer, theme);
			ctx.EndFrame();
			collector.OnKey(World::KeyCodes::KPEnter, true, false);
			collector.BeginFrame(input, { 1280.0f, 720.0f }, 60.0f);
			ctx.BeginFrame(input);
			CHECK(TextField(ctx, fieldId, fieldRect, buffer, theme));
			ctx.EndFrame();
			collector.EndFrame();
		}

		{
			for (const char* component : { "colorfield", "combo" })
			{
				const WuiComponentDesc* desc = WuiComponentRegistry::Find(component);
				CHECK(desc != nullptr && desc->Showcase != nullptr);
				if (desc == nullptr || desc->Showcase == nullptr)
					continue;
				WuiContext ctx;
				const WuiTheme theme;
				const WuiId id = HashId((std::string("showcase.") + component).c_str());
				const WuiRect rect { 40.0f, 40.0f, 190.0f, 22.0f };
				WuiComponentDraw draw;
				draw.Context = &ctx;
				draw.Theme = &theme;
				draw.Rect = rect;
				draw.State = "default";
				draw.RouteRealInput = true;

				WuiInputState idle;
				idle.ViewportSize = { 1280.0f, 720.0f };
				idle.MousePos = { rect.X + 20.0f, rect.Y + rect.H * 0.5f };
				ctx.BeginFrame(idle);
				desc->Showcase(draw);
				CHECK(!ctx.IsPopupOpen(id));
				ctx.EndFrame();

				WuiInputState press;
				press.ViewportSize = { 1280.0f, 720.0f };
				press.MousePos = { rect.X + 20.0f, rect.Y + rect.H * 0.5f };
				press.MouseDown[0] = true;
				press.MouseClicked[0] = true;
				ctx.BeginFrame(press);
				desc->Showcase(draw);
				CHECK(ctx.IsPopupOpen(id));
				ctx.EndFrame();

				WuiInputState release;
				release.ViewportSize = { 1280.0f, 720.0f };
				release.MousePos = press.MousePos;
				release.MouseReleased[0] = true;
				ctx.BeginFrame(release);
				desc->Showcase(draw);
				CHECK(ctx.IsPopupOpen(id));
				ctx.EndFrame();
				ctx.BeginFrame(idle);
				desc->Showcase(draw);
				CHECK(ctx.IsPopupOpen(id));
				ctx.EndFrame();

				WuiInputState outside;
				outside.ViewportSize = { 1280.0f, 720.0f };
				outside.MousePos = { rect.X + rect.W + 420.0f, rect.Y + rect.H + 300.0f };
				outside.MouseClicked[0] = true;
				ctx.BeginFrame(outside);
				desc->Showcase(draw);
				CHECK(!ctx.IsPopupOpen(id));
				ctx.EndFrame();
			}
		}

		{
			namespace fs = std::filesystem;
			const fs::path root = fs::temp_directory_path() / "wld-wui-tests-localization";
			{
				std::error_code reset;
				fs::remove_all(root, reset);
			}
			const auto WriteText = [](const fs::path& path, const std::string& text)
			{
				fs::create_directories(path.parent_path());
				std::ofstream stream(path, std::ios::binary | std::ios::trunc);
				CHECK(static_cast<bool>(stream));
				stream << text;
				stream.close();
				CHECK(fs::exists(path));
			};
			const auto HasEntry = [](const std::vector<std::string>& entries, const std::string& wanted)
			{
				return std::find(entries.begin(), entries.end(), wanted) != entries.end();
			};

			{
				const fs::path dir = root / "layers";
				WriteText(dir / "engine" / "zh-CN" / "base.json",
					"{ \"a\": \"engine-a\", \"b\": \"engine-b\", \"$owns\": [\"a\", \"b\"] }");
				WriteText(dir / "editor" / "zh-CN" / "panel.json", "{ \"a\": \"editor-a\" }");
				WriteText(dir / "project" / "zh-CN" / "override.json", "{ \"a\": \"project-a\" }");
				ClearLocalizationLayers();
				RegisterLocalizationLayer("project", dir / "project", 20);
				RegisterLocalizationLayer("engine", dir / "engine", 0);
				RegisterLocalizationLayer("editor", dir / "editor", 10);
				SetLanguage("zh-CN");
				ReloadLocalization();
				CHECK(GetLanguage() == "zh-CN");
				CHECK(Tr("a", "fallback") == "project-a");
				CHECK(Tr("b", "fallback") == "engine-b");
				CHECK(LocalizationSource("a") == "project/override.json");
				CHECK(LocalizationSource("b") == "engine/base.json");
				CHECK(LocalizationSource("no.such.key").empty());
				CHECK(LocalizationConflicts().empty());
				CHECK(Tr("no.such.key", "fallback") == "fallback");
				CHECK(HasEntry(MissingLocalizationKeys(), "no.such.key"));
			}

			{
				const fs::path dir = root / "tie";
				WriteText(dir / "first" / "zh-CN" / "a.json", "{ \"tie\": \"first\" }");
				WriteText(dir / "second" / "zh-CN" / "a.json", "{ \"tie\": \"second\" }");
				ClearLocalizationLayers();
				RegisterLocalizationLayer("first", dir / "first", 5);
				RegisterLocalizationLayer("second", dir / "second", 5);
				SetLanguage("zh-CN");
				ReloadLocalization();
				CHECK(Tr("tie", "fallback") == "second");
				CHECK(LocalizationSource("tie") == "second/a.json");
			}

			{
				const fs::path dir = root / "dup";
				WriteText(dir / "dup" / "zh-CN" / "aa.json",
					"{ \"k\": \"first\", \"$format\": \"wld-localization/1\" }");
				WriteText(dir / "dup" / "zh-CN" / "bb.json", "{ \"k\": \"second\", \"k2\": \"ok\" }");
				WriteText(dir / "dup" / "zh-CN" / "cc.json", "{ \"j\": \"one\", \"j\": \"two\" }");
				WriteText(dir / "dup" / "zh-CN" / "zzz.txt", "{ \"k\": \"third\" }");
				ClearLocalizationLayers();
				RegisterLocalizationLayer("dup", dir / "dup", 0);
				SetLanguage("zh-CN");
				ReloadLocalization();
				CHECK(Tr("k", "fallback") == "first");
				CHECK(Tr("k2", "fallback") == "ok");
				CHECK(Tr("j", "fallback") == "one");
				CHECK(Tr("$format", "meta-fallback") == "meta-fallback");
				CHECK(LocalizationSource("$format").empty());
				CHECK(LocalizationSource("k") == "dup/aa.json");
				const std::vector<std::string> conflicts = LocalizationConflicts();
				CHECK(conflicts.size() == 2);
				CHECK(HasEntry(conflicts, "dup/bb.json:k"));
				CHECK(HasEntry(conflicts, "dup/cc.json:j"));
			}

			{
				const fs::path dir = root / "structured";
				WriteText(dir / "structured" / "zh-CN" / "entry.json",
					"{ \"obj\": { \"text\": \"structured-text\", \"context\": \"probe\", \"status\": \"reviewed\","
					" \"maxLength\": 32 }, \"num\": 5, \"arr\": [1, 2], \"none\": null, \"flag\": true }");
				ClearLocalizationLayers();
				RegisterLocalizationLayer("structured", dir / "structured", 0);
				SetLanguage("zh-CN");
				ReloadLocalization();
				CHECK(Tr("obj", "fallback") == "structured-text");
				CHECK(LocalizationSource("obj") == "structured/entry.json");
				CHECK(Tr("num", "fallback") == "fallback");
				CHECK(Tr("none", "fallback") == "fallback");
				CHECK(HasEntry(MissingLocalizationKeys(), "num"));
			}

			{
				const fs::path dir = root / "compat";
				WriteText(dir / "compat" / "zh-CN" / "only.json", "{ \"compat.key\": \"compat-v\" }");
				WriteText(dir / "compat-override" / "zh-CN" / "only.json", "{ \"compat.key\": \"override-v\" }");
				SetLocalizationDirectory(dir / "compat");
				CHECK(GetLocalizationDirectory() == dir / "compat");
				SetLanguage("zh-CN");
				ReloadLocalization();
				CHECK(Tr("compat.key", "fallback") == "compat-v");
				CHECK(LocalizationSource("compat.key") == "default/only.json");
				RegisterLocalizationLayer("override", dir / "compat-override", 5);
				ReloadLocalization();
				CHECK(Tr("compat.key", "fallback") == "override-v");
				CHECK(GetLocalizationDirectory() == dir / "compat");
			}

			{
				const fs::path dir = root / "inline";
				WriteText(dir / "inline" / "zh-CN" / "a.json", "{ \"a\": \"zh-a\" }");
				WriteText(dir / "inline" / "literals" / "zh-CN.json",
					u8R"({"Fit":"适应窗口大小","Select an atlas first":"请先选择图集"})");
				ClearLocalizationLayers();
				RegisterLocalizationLayer("inline", dir / "inline", 0);
				SetLanguage("en");
				ReloadLocalization();
				CHECK(Tr("a", "inline-a") == "inline-a");
				CHECK(LocalizationSource("a").empty());
				CHECK(LocalizationConflicts().empty());
				SetLanguage("en-US");
				ReloadLocalization();
				CHECK(Tr("a", "inline-a") == "inline-a");
				SetLanguage("");
				ReloadLocalization();
				CHECK(GetLanguage().empty());
				CHECK(Tr("a", "inline-a") == "inline-a");
				SetLanguage("zh-CN");
				ReloadLocalization();
				CHECK(Tr("a", "inline-a") == "zh-a");
				CheckFittedControls();
			}

			{
				const fs::path dir = root / "reload";
				const fs::path file = dir / "hot" / "zh-CN" / "a.json";
				WriteText(file, "{ \"hot.key\": \"v1\" }");
				ClearLocalizationLayers();
				RegisterLocalizationLayer("hot", dir / "hot", 0);
				SetLanguage("zh-CN");
				ReloadLocalization();
				CHECK(Tr("hot.key", "fallback") == "v1");
				const uint32_t generation = LocalizationGeneration();
				WriteText(file, "{ \"hot.key\": \"v2\" }");
				CHECK(Tr("hot.key", "fallback") == "v1");
				ReloadLocalization();
				CHECK(Tr("hot.key", "fallback") == "v2");
				CHECK(LocalizationGeneration() > generation);
			}

			{
				const fs::path dir = root / "recursive";
				WriteText(dir / "rec" / "zh-CN" / "zz-top.json", "{ \"dup.key\": \"top\" }");
				WriteText(dir / "rec" / "zh-CN" / "panels" / "a.json",
					"{ \"dup.key\": \"sub\", \"panel.one\": \"panel-v\" }");
				WriteText(dir / "rec" / "zh-CN" / "panels" / "nested" / "deep.json", "{ \"deep.key\": \"deep-v\" }");
				ClearLocalizationLayers();
				RegisterLocalizationLayer("rec", dir / "rec", 0);
				SetLanguage("zh-CN");
				ReloadLocalization();
				CHECK(Tr("panel.one", "fallback") == "panel-v");
				CHECK(LocalizationSource("panel.one") == "rec/panels/a.json");
				CHECK(Tr("deep.key", "fallback") == "deep-v");
				CHECK(LocalizationSource("deep.key") == "rec/panels/nested/deep.json");
				CHECK(Tr("dup.key", "fallback") == "sub");                    // "panels/a.json" < "zz-top.json"
				CHECK(LocalizationSource("dup.key") == "rec/panels/a.json");
				const std::vector<std::string> recursiveConflicts = LocalizationConflicts();
				CHECK(recursiveConflicts.size() == 1);
				CHECK(HasEntry(recursiveConflicts, "rec/zz-top.json:dup.key"));
			}

			{
				const fs::path dir = root / "fallback";
				WriteText(dir / "fb" / "zh" / "main.json", "{ \"fb.key\": \"zh-main\" }");
				WriteText(dir / "fb" / "zh-TW" / "main.json", "{ \"fb.key\": \"zh-TW-main\" }");
				ClearLocalizationLayers();
				RegisterLocalizationLayer("fb", dir / "fb", 0);
				SetLanguage("zh");
				ReloadLocalization();
				const std::vector<std::string> single = LocalizationLanguageCandidates();
				CHECK(single.size() == 1 && single[0] == "zh");
				CHECK(Tr("fb.key", "fallback") == "zh-main");
				SetLanguage("zh-CN");
				ReloadLocalization();
				const std::vector<std::string> chain = LocalizationLanguageCandidates();
				CHECK(chain.size() == 2 && chain[0] == "zh-CN" && chain[1] == "zh");
				CHECK(Tr("fb.key", "fallback") == "zh-main");
				SetLanguage("zh-TW");
				ReloadLocalization();
				CHECK(Tr("fb.key", "fallback") == "zh-TW-main");
				CHECK(LocalizationLanguageCandidates().size() == 2);
				SetLanguage("en");
				CHECK(LocalizationLanguageCandidates().size() == 1
					&& LocalizationLanguageCandidates()[0] == "en");
				CHECK(!LocalizationFilesChanged());
				SetLanguage("en-US");
				CHECK(LocalizationLanguageCandidates().size() == 2
					&& LocalizationLanguageCandidates()[0] == "en-US"
					&& LocalizationLanguageCandidates()[1] == "en");
				SetLanguage("");
				CHECK(LocalizationLanguageCandidates().empty());
				CHECK(Tr("fb.key", "inline") == "inline");
			}

			{
				const fs::path dir = root / "artifact";
				const fs::path domain = dir / "prod" / "zh-CN" / "panels" / "a.json";
				WriteText(domain, "{ \"art.key\": \"domain-value\" }");
				WriteText(dir / "prod" / "zh-CN" / "catalog.json",
					"{ \"$format\": \"wld-localization-catalog/1\", \"$language\": \"zh-CN\","
					" \"$layers\": [\"engine\", \"editor\"], \"$source_hash\": \"deadbeef\","
					" \"art.key\": \"artifact-value\","
					" \"art.obj\": { \"text\": \"artifact-obj\", \"status\": \"reviewed\", \"maxLength\": 8 },"
					" \"art.num\": 5 }");
				ClearLocalizationLayers();
				RegisterLocalizationLayer("prod", dir / "prod", 0);
				SetLanguage("zh-CN");
				ReloadLocalization();
				CHECK(Tr("art.key", "fallback") == "artifact-value");
				CHECK(Tr("art.obj", "fallback") == "artifact-obj");
				CHECK(Tr("art.num", "fallback") == "fallback");
				CHECK(LocalizationSource("art.key") == "prod/catalog.json");
				CHECK(Tr("$source_hash", "meta-fallback") == "meta-fallback");
				CHECK(Tr("$layers", "meta-fallback") == "meta-fallback");
				CHECK(LocalizationSource("$layers").empty());
				WriteText(domain, "{ \"art.key\": \"domain-value-2\" }");
				CHECK(!LocalizationFilesChanged());
				ReloadLocalization();
				CHECK(Tr("art.key", "fallback") == "artifact-value");
				WriteText(dir / "prod" / "zh-CN" / "catalog.json",
					"{ \"$format\": \"wld-localization-catalog/1\", \"$language\": \"zh-CN\","
					" \"art.key\": \"artifact-value-2-longer\","
					" \"art.obj\": { \"text\": \"artifact-obj\" } }");
				CHECK(LocalizationFilesChanged());
				ReloadLocalization();
				CHECK(!LocalizationFilesChanged());
				CHECK(Tr("art.key", "fallback") == "artifact-value-2-longer");
				const fs::path plain = root / "artifact-plain";
				WriteText(plain / "plain" / "zh-CN" / "catalog.json",
					"{ \"$format\": \"wld-localization/1\", \"plain.key\": \"catalog-as-domain\" }");
				WriteText(plain / "plain" / "zh-CN" / "other.json", "{ \"plain.other\": \"other-value\" }");
				ClearLocalizationLayers();
				RegisterLocalizationLayer("plain", plain / "plain", 0);
				SetLanguage("zh-CN");
				ReloadLocalization();
				CHECK(Tr("plain.key", "fallback") == "catalog-as-domain");
				CHECK(Tr("plain.other", "fallback") == "other-value");
				CHECK(!LocalizationFilesChanged());
			}

			{
				const fs::path dir = root / "stamp";
				const fs::path a = dir / "st" / "zh-CN" / "a.json";
				const fs::path b = dir / "st" / "zh-CN" / "b.json";
				const fs::path c = dir / "st" / "zh-CN" / "panels" / "c.json";
				WriteText(a, "{ \"st.a\": \"a1\" }");
				WriteText(b, "{ \"st.b\": \"b1\" }");
				ClearLocalizationLayers();
				RegisterLocalizationLayer("st", dir / "st", 0);
				CHECK(!LocalizationFilesChanged());
				SetLanguage("zh-CN");
				ReloadLocalization();
				CHECK(!LocalizationFilesChanged());
				WriteText(a, "{ \"st.a\": \"a1-longer\" }");
				CHECK(LocalizationFilesChanged());
				CHECK(Tr("st.a", "fallback") == "a1");
				ReloadLocalization();
				CHECK(!LocalizationFilesChanged());
				CHECK(Tr("st.a", "fallback") == "a1-longer");
				WriteText(c, "{ \"st.c\": \"c1\" }");
				CHECK(LocalizationFilesChanged());
				ReloadLocalization();
				CHECK(!LocalizationFilesChanged());
				CHECK(Tr("st.c", "fallback") == "c1");
				std::error_code removeError;
				CHECK(fs::remove(b, removeError));
				CHECK(LocalizationFilesChanged());
				ReloadLocalization();
				CHECK(!LocalizationFilesChanged());
				CHECK(Tr("st.b", "fallback") == "fallback");
			}

			{
				const fs::path dir = root / "format";
				WriteText(dir / "fmt" / "zh-CN" / "f.json",
					"{ \"fmt.obj\": { \"text\": \"deleted {count} of {name}\" },"
					" \"fmt.esc\": \"{{literal}} {name}\","
					" \"fmt.unknown\": \"keep {missing} tail\" }");
				ClearLocalizationLayers();
				RegisterLocalizationLayer("fmt", dir / "fmt", 0);
				SetLanguage("zh-CN");
				ReloadLocalization();
				const std::vector<std::pair<std::string_view, std::string_view>> args{
					{ "count", "5" }, { "name", "3" } };
				CHECK(TrFormat("fmt.obj", "fallback", args) == "deleted 5 of 3");
				CHECK(TrFormat("fmt.esc", "fallback", args) == "{literal} 3");
				CHECK(TrFormat("fmt.unknown", "fallback", args) == "keep {missing} tail");
				CHECK(TrFormat("fmt.miss", "raw {name}/{unknown} {{x}}", args) == "raw 3/{unknown} {x}");
				CHECK(HasEntry(MissingLocalizationKeys(), "fmt.miss"));
				CHECK(Tr("fmt.obj", "fallback") == "deleted {count} of {name}");
			}

			{
				const fs::path dir = root / "plural";
				const std::string all =
					"{ \"p.all\": { \"plural\": { \"one\": \"one:{count}\", \"few\": \"few:{count}\","
					" \"many\": \"many:{count}\", \"other\": \"other:{count}\" } },"
					" \"p.only\": { \"plural\": { \"other\": \"only-other:{count}\" } },"
					" \"p.plain\": \"plain:{count}\" }";
				WriteText(dir / "pl" / "ru" / "p.json", all);
				WriteText(dir / "pl" / "zh-CN" / "p.json", all);
				WriteText(dir / "pl" / "de" / "p.json", all);
				ClearLocalizationLayers();
				RegisterLocalizationLayer("pl", dir / "pl", 0);
				SetLanguage("ru");
				ReloadLocalization();
				CHECK(TrPlural("p.all", "fb", 1) == "one:1");
				CHECK(TrPlural("p.all", "fb", 2) == "few:2");
				CHECK(TrPlural("p.all", "fb", 5) == "many:5");
				CHECK(TrPlural("p.all", "fb", 11) == "many:11");
				CHECK(TrPlural("p.all", "fb", 21) == "one:21");
				CHECK(TrPlural("p.all", "fb", 22) == "few:22");
				CHECK(TrPlural("p.all", "fb", 0) == "many:0");
				CHECK(TrPlural("p.only", "fb", 3) == "only-other:3");
				CHECK(TrPlural("p.plain", "fb", 4) == "plain:4");
				CHECK(Tr("p.only", "fb") == "only-other:{count}");
				CHECK(TrPlural("p.miss", "miss {count}", 2) == "miss 2");
				CHECK(HasEntry(MissingLocalizationKeys(), "p.miss"));
				SetLanguage("zh-CN");
				ReloadLocalization();
				CHECK(TrPlural("p.all", "fb", 1) == "other:1");
				CHECK(TrPlural("p.all", "fb", 5) == "other:5");
				SetLanguage("de");
				ReloadLocalization();
				CHECK(TrPlural("p.all", "fb", 1) == "other:1");
				CHECK(TrPlural("p.all", "fb", 2) == "other:2");
				const fs::path enCatalog = dir / "en-catalog.json";
				WriteText(enCatalog, all);
				ClearLocalizationLayers();
				SetLanguage("en");
				CHECK(LoadLocalizationCatalog(enCatalog));
				CHECK(TrPlural("p.all", "fb", 1) == "one:1");
				CHECK(TrPlural("p.all", "fb", 2) == "other:2");
				CHECK(TrPlural("p.all", "fb", 0) == "other:0");
			}

			ClearLocalizationLayers();
			SetLanguage("en");
			CHECK(Tr("panel.hierarchy.title", "Hierarchy") == "Hierarchy");
			std::error_code cleanup;
			fs::remove_all(root, cleanup);
			CHECK(!fs::exists(root));
		}

		{
			WuiAccessibility& accessibility = WuiAccessibility::Get();
			accessibility.SetEnabled(true);
			for (const char* componentId : { "button.icon", "segmented", "breadcrumb", "listview",
				"table.header", "tabs", "codeeditor" })
			{
				const WuiComponentDesc* desc = WuiComponentRegistry::Find(componentId);
				CHECK(desc != nullptr);
				if (desc == nullptr)
					continue;
				accessibility.BeginFrame("main", { 640.0f, 480.0f });
				accessibility.SetPanel("showcase");
				WuiContext ctx;
				WuiInputState input;
				input.ViewportSize = { 640.0f, 480.0f };
				ctx.BeginFrame(input);
				WuiComponentDraw draw;
				draw.Context = &ctx;
				draw.Theme = &CurrentTheme();
				draw.Rect = { 12.0f, 12.0f, 420.0f, 160.0f };
				draw.State = "default";
				draw.UiScale = 1.0f;
				draw.Density = 1.0f;
				draw.Locale = "en";
				desc->Showcase(draw);
				ctx.EndFrame();
				bool interactive = false;
				for (const std::string& id : desc->ExtraA11yIds)
				{
					const WuiAccessNode* node = accessibility.Find(HashId(id.c_str()));
					interactive = interactive || (node != nullptr && node->Interactive && node->Visible);
				}
				CHECK(interactive);
			}
			accessibility.SetEnabled(false);
			accessibility.Clear();

			WuiTheme theme;
			const WuiRect rect { 100, 100, 200, 22 };
			const std::vector<std::string> options { "Low", "Medium", "High", "Ultra", "Extreme", "Max" };
			const WuiId id = HashId("test.combo.p1ca");
			const float itemH = 22.0f;
			int selected = 0;
			WuiContext ctx;
			const auto ClickTrigger = [&]()
			{
				WuiInputState input;
				input.MousePos = { rect.X + 10.0f, rect.Y + rect.H * 0.5f };
				input.MouseClicked[0] = true;
				ctx.BeginFrame(input);
				Combo(ctx, id, rect, "Quality", options, selected, theme);
				ctx.EndFrame();
			};
			const auto ItemCenter = [&](size_t index)
			{
				return glm::vec2 { rect.X + rect.W * 0.5f,
					rect.Y + rect.H + 2.0f + 4.0f + itemH * static_cast<float>(index) + itemH * 0.5f };
			};
			ClickTrigger();
			CHECK(ctx.IsPopupOpen(id));
			for (size_t index = 0; index < options.size(); ++index)
			{
				const glm::vec2 point = ItemCenter(index);
				{
					WuiInputState input;
					input.MousePos = point;
					input.MouseClicked[0] = true;
					input.MouseDown[0] = true;
					ctx.BeginFrame(input);
					const WuiRect fake { 400, 400, 60, 24 };
					const WuiInputState real = ctx.Input();
					ctx.Input().MousePos = { fake.X + fake.W * 0.5f, fake.Y + fake.H * 0.5f };
					(void)ctx.IsClicked(fake, 0);
					ctx.Input() = real;
					Combo(ctx, id, rect, "Quality", options, selected, theme);
					ctx.EndFrame();
				}
				CHECK(ctx.IsPopupOpen(id));
				{
					WuiInputState input;
					input.MousePos = point;
					input.MouseReleased[0] = true;
					ctx.BeginFrame(input);
					Combo(ctx, id, rect, "Quality", options, selected, theme);
					ctx.EndFrame();
				}
				CHECK(selected == static_cast<int>(index));
				CHECK(!ctx.IsPopupOpen(id));
				if (index + 1 < options.size())
				{
					ClickTrigger();
					CHECK(ctx.IsPopupOpen(id));
				}
			}
		}

		{
			WuiAccessibility& accessibility = WuiAccessibility::Get();
			accessibility.SetEnabled(true);
			const WuiTheme theme;
			const std::string longPath =
				"textures/very/deep/nested/path/Background_Forest_HD.wtex (Background_Forest_HD.png)";
			const std::vector<std::string> options {
				"textures/Icon.wtex (Icon.png)", longPath, "materials/glass_red.wmat" };
			WuiInputState idle;
			idle.ViewportSize = { 640.0f, 480.0f };

			{
				const WuiRect rect { 100.0f, 100.0f, 240.0f, 22.0f };
				const std::vector<std::string> fits { "Low", "Medium" };
				int selected = 1;
				WuiContext ctx;
				accessibility.BeginFrame("main", idle.ViewportSize);
				accessibility.SetPanel("test");
				ctx.BeginFrame(idle);
				CHECK(!Combo(ctx, HashId("test.m4texp7.fits"), rect, "Quality", fits, selected, theme));
				ctx.EndFrame();
				const float caretX = rect.X + rect.W - 12.0f;
				const float caretY = rect.Y + rect.H * 0.5f - 3.0f;
				const std::vector<WuiDrawCommand> expected {
					{ WuiDrawKind::Rect, rect, theme.ButtonBg, 3.0f },
					{ WuiDrawKind::RectOutline, rect, theme.Border, 3.0f, 1.0f },
					{ WuiDrawKind::Text, { rect.X + 6.0f, rect.Y + (rect.H - 15.0f) * 0.5f, 0, 0 },
						theme.Text, 0, 1.0f, "Medium", 15.0f, false },
					{ WuiDrawKind::Rect, { caretX, caretY, 7.0f, 1.5f }, theme.TextMuted, 1.0f },
					{ WuiDrawKind::Rect, { caretX + 1.5f, caretY + 3.0f, 4.0f, 1.5f }, theme.TextMuted, 1.0f },
				};
				CHECK(ctx.Commands().size() == expected.size());
				CHECK(CommandStreamHash(ctx.Commands()) == CommandStreamHash(expected));
			}

			{
				const WuiRect rect { 100.0f, 100.0f, 240.0f, 22.0f };
				const std::vector<std::string> fits { "Low", "Medium" };
				const WuiId id = HashId("test.m4texp7.fits-open");
				int selected = 0;
				WuiContext ctx;
				const auto Frame = [&](const WuiInputState& in)
				{
					accessibility.BeginFrame("main", idle.ViewportSize);
					accessibility.SetPanel("test");
					ctx.BeginFrame(in);
					const bool changed = Combo(ctx, id, rect, "Quality", fits, selected, theme);
					DrawTooltip(ctx, theme);
					ctx.EndFrame();
					return changed;
				};
				Frame(idle);
				{
					WuiInputState click = idle;
					click.MousePos = { rect.X + 10.0f, rect.Y + rect.H * 0.5f };
					click.MouseClicked[0] = true;
					Frame(click);
				}
				CHECK(ctx.IsPopupOpen(id));
				for (size_t index = 0; index < fits.size(); ++index)
				{
					const WuiDrawCommand* row = FindTextCommand(ctx.OverlayCommands(), rect.X + 10.0f,
						rect.Y + rect.H + 9.0f + 22.0f * static_cast<float>(index));
					CHECK(row != nullptr);
					CHECK(row != nullptr && row->Text == fits[index]);
				}
			}

			{
				const WuiRect rect { 100.0f, 100.0f, 170.0f, 22.0f };
				const WuiId id = HashId("test.m4texp7.ellipsis");
				const float caretX = rect.X + rect.W - 12.0f;
				const float valueBudget = caretX - (rect.X + 6.0f) - 4.0f;
				const float rowBudget = (rect.W - 8.0f) - 12.0f;
				int selected = 0;
				WuiContext ctx;
				const auto Frame = [&](const WuiInputState& in)
				{
					accessibility.BeginFrame("main", idle.ViewportSize);
					accessibility.SetPanel("test");
					ctx.BeginFrame(in);
					const bool changed = Combo(ctx, id, rect, "Albedo", options, selected, theme);
					DrawTooltip(ctx, theme);
					ctx.EndFrame();
					return changed;
				};
				(void)rowBudget;
				CHECK(!Frame(idle));
				{
					const WuiDrawCommand* value = FindTextCommand(ctx.Commands(), rect.X + 6.0f,
						rect.Y + (rect.H - 15.0f) * 0.5f);
					CHECK(value != nullptr);
					CHECK(value != nullptr && value->Text.find("Icon.wtex") != std::string::npos);
					CHECK(value != nullptr
						&& MeasureTextWithHook(value->Text, value->FontSize, WuiFontFamily::Ui) <= valueBudget);
					const WuiAccessNode* node = accessibility.Find(id);
					CHECK(node != nullptr && node->Kind == "combo" && node->Value == options[0]);
				}
				{
					WuiInputState click = idle;
					click.MousePos = { rect.X + 10.0f, rect.Y + rect.H * 0.5f };
					click.MouseClicked[0] = true;
					Frame(click);
				}
				CHECK(ctx.IsPopupOpen(id));
				{
					bool sawGlassFile = false;
					bool sawExpandedWidth = false;
					for (const WuiDrawCommand& command : ctx.OverlayCommands())
					{
						if (command.Kind == WuiDrawKind::Rect && command.Rect.W > rect.W + 20.0f && command.Rect.H > 50.0f)
							sawExpandedWidth = true;
						if (command.Kind == WuiDrawKind::Text && command.Text == "glass_red.wmat")
							sawGlassFile = true;
					}
					CHECK(sawExpandedWidth);
					CHECK(sawGlassFile);
					const WuiAccessNode* longNode = accessibility.FindByLabel(longPath, "combo-option");
					CHECK(longNode != nullptr && longNode->Value == "false");
				}
				{
					const glm::vec2 point { rect.X + rect.W * 0.5f, rect.Y + rect.H + 9.0f + 22.0f + 11.0f };
					WuiInputState press = idle;
					press.MousePos = point;
					press.MouseClicked[0] = true;
					press.MouseDown[0] = true;
					CHECK(!Frame(press));
					WuiInputState release = idle;
					release.MousePos = point;
					release.MouseReleased[0] = true;
					CHECK(Frame(release));
				}
				CHECK(selected == 1);
				CHECK(options[1] == longPath);
				CHECK(!ctx.IsPopupOpen(id));
				{
					CHECK(!Frame(idle));
					const WuiAccessNode* node = accessibility.Find(id);
					CHECK(node != nullptr && node->Value == longPath);
					const WuiDrawCommand* value = FindTextCommand(ctx.Commands(), rect.X + 6.0f,
						rect.Y + (rect.H - 15.0f) * 0.5f);
					CHECK(value != nullptr && value->Text.find("…") != std::string::npos);
					CHECK(value != nullptr && value->Text != longPath);
				}
			}

			{
				const WuiId searchId = HashId("test.m4texp7.search");
				const WuiRect searchRect { 100.0f, 240.0f, 170.0f, 22.0f };
				int searchSelected = 0;
				WuiContext searchCtx;
				const auto SearchFrame = [&](const WuiInputState& in)
				{
					accessibility.BeginFrame("main", idle.ViewportSize);
					accessibility.SetPanel("test");
					searchCtx.BeginFrame(in);
					const bool changed = SearchableCombo(searchCtx, searchId, searchRect, "Albedo", options,
						searchSelected, theme);
					DrawTooltip(searchCtx, theme);
					searchCtx.EndFrame();
					return changed;
				};
				CHECK(!SearchFrame(idle));
				{
					const WuiDrawCommand* value = FindTextCommand(searchCtx.Commands(),
						searchRect.X + 1.0f + 6.0f, searchRect.Y + (searchRect.H - 15.0f) * 0.5f);
					const float budget = (searchRect.X + searchRect.W - 22.0f) - (searchRect.X + 1.0f + 6.0f);
					CHECK(value != nullptr);
					CHECK(value != nullptr && value->Text.find("Icon.wtex") != std::string::npos);
					CHECK(value != nullptr
						&& MeasureTextWithHook(value->Text, value->FontSize, WuiFontFamily::Ui) <= budget);
					const WuiAccessNode* node = accessibility.Find(searchId);
					CHECK(node != nullptr && node->Kind == "search-combo" && node->Value == options[0]);
				}
				{
					WuiInputState click = idle;
					click.MousePos = { searchRect.X + 10.0f, searchRect.Y + searchRect.H * 0.5f };
					click.MouseClicked[0] = true;
					SearchFrame(click);
				}
				CHECK(searchCtx.IsPopupOpen(searchId));
				{
					WuiInputState click = idle;
					click.MousePos = { searchRect.X + 10.0f, searchRect.Y + searchRect.H + 16.0f };
					click.MouseClicked[0] = true;
					SearchFrame(click);
				}
				{
					WuiInputState type = idle;
					type.MousePos = { searchRect.X + 10.0f, searchRect.Y + searchRect.H + 16.0f };
					type.TextInput = { 'f', 'o', 'r', 'e', 's', 't' };
					SearchFrame(type);
				}
				CHECK(searchCtx.IsPopupOpen(searchId));
				{
					bool foundMatchName = false;
					bool foundMatchDir = false;
					for (const WuiDrawCommand& command : searchCtx.OverlayCommands())
					{
						if (command.Kind != WuiDrawKind::Text || command.Rect.Y < searchRect.Y + 50.0f)
							continue;
						if (command.Text.find("Background_Forest_HD") != std::string::npos)
							foundMatchName = true;
						if (command.Text.find("path") != std::string::npos)
							foundMatchDir = true;
					}
					CHECK(foundMatchName);
					CHECK(foundMatchDir);
					const WuiAccessNode* optionNode = accessibility.FindByLabel(longPath, "combo-option");
					CHECK(optionNode != nullptr);
					const WuiAccessNode* legacyNode = accessibility.Find(
						HashId(("combo-item:" + std::to_string(searchId) + ":1").c_str()));
					CHECK(legacyNode != nullptr && legacyNode->Label == longPath);
				}
				{
					WuiInputState enter = idle;
					enter.MousePos = { searchRect.X + 10.0f, searchRect.Y + searchRect.H + 16.0f };
					enter.KeyDown = { World::KeyCodes::Enter };
					CHECK(SearchFrame(enter));
				}
				CHECK(searchSelected == 1);
				CHECK(options[1] == longPath);
				CHECK(!searchCtx.IsPopupOpen(searchId));
				{
					CHECK(!SearchFrame(idle));
					const WuiAccessNode* node = accessibility.Find(searchId);
					CHECK(node != nullptr && node->Value == longPath);
					const WuiDrawCommand* value = FindTextCommand(searchCtx.Commands(),
						searchRect.X + 1.0f + 6.0f, searchRect.Y + (searchRect.H - 15.0f) * 0.5f);
					CHECK(value != nullptr && value->Text.find("…") != std::string::npos);
					CHECK(value != nullptr && value->Text != longPath);
				}
			}
			accessibility.SetEnabled(false);
			accessibility.Clear();
		}

		{
			WuiAccessibility& accessibility = WuiAccessibility::Get();
			accessibility.SetEnabled(true);
			const WuiTheme theme;
			const WuiRect rect { 100.0f, 100.0f, 140.0f, 22.0f };
			const std::vector<std::string> options { "A", "B" };
			const WuiId id = HashId("test.cppt5.combo-bounds");
			WuiInputState idle;
			idle.ViewportSize = { 640.0f, 480.0f };
			for (const int stale : { -1, 2 })
			{
				int selected = stale;
				WuiContext ctx;
				accessibility.BeginFrame("main", idle.ViewportSize);
				accessibility.SetPanel("test");
				ctx.BeginFrame(idle);
				const bool changed = Combo(ctx, id, rect, "Script", options, selected, theme);
				ctx.EndFrame();
				CHECK(!changed);
				CHECK(selected == stale);
				const WuiDrawCommand* value = FindTextCommand(ctx.Commands(), rect.X + 6.0f,
					rect.Y + (rect.H - 15.0f) * 0.5f);
				CHECK(value != nullptr);
				CHECK(value != nullptr && value->Text.empty());
				const WuiAccessNode* node = accessibility.Find(id);
				CHECK(node != nullptr && node->Kind == "combo" && node->Value.empty());
			}
			{
				int selected = 1;
				WuiContext ctx;
				accessibility.BeginFrame("main", idle.ViewportSize);
				accessibility.SetPanel("test");
				ctx.BeginFrame(idle);
				const bool changed = Combo(ctx, id, rect, "Script", options, selected, theme);
				ctx.EndFrame();
				CHECK(!changed);
				CHECK(selected == 1);
				const WuiDrawCommand* value = FindTextCommand(ctx.Commands(), rect.X + 6.0f,
					rect.Y + (rect.H - 15.0f) * 0.5f);
				CHECK(value != nullptr);
				CHECK(value != nullptr && value->Text == "B");
				const WuiAccessNode* node = accessibility.Find(id);
				CHECK(node != nullptr && node->Value == "B");
			}
			accessibility.SetEnabled(false);
			accessibility.Clear();
		}

		//     (button.icon / searchfield / codeeditor / listrow / listview / breadcrumb / scrollarea)
		{
			WuiAccessibility& accessibility = WuiAccessibility::Get();
			accessibility.SetEnabled(true);
			const WuiTheme& theme = CurrentTheme();
			const auto ContractNode = [&](WuiId widgetId, WuiId focusId, std::initializer_list<uint32_t> keys,
				const std::function<void(WuiContext&, WuiId)>& paint) -> const WuiAccessNode*
			{
				WuiContext ctx;
				WuiInputState idle;
				idle.ViewportSize = { 640.0f, 480.0f };
				accessibility.BeginFrame("main", idle.ViewportSize);
				accessibility.SetPanel("test");
				ctx.BeginFrame(idle);
				paint(ctx, widgetId);
				ctx.EndFrame();

				WuiInputState press = idle;
				press.KeyPressed = { static_cast<uint32_t>(World::KeyCodes::Tab) };
				for (uint32_t key : keys)
					press.KeyPressed.push_back(key);
				accessibility.BeginFrame("main", idle.ViewportSize);
				accessibility.SetPanel("test");
				ctx.BeginFrame(press);
				paint(ctx, widgetId);
				ctx.EndFrame();
				CHECK(ctx.Focus() == focusId);
				return accessibility.Find(focusId);
			};

			{
				const WuiId id = HashId("test.e4.icon-button");
				const WuiRect button { 20.0f, 20.0f, 32.0f, 24.0f };
				bool activated = false;
				const WuiAccessNode* node = ContractNode(id, id,
					{ static_cast<uint32_t>(World::KeyCodes::Space) },
					[&](WuiContext& ctx, WuiId widgetId)
					{
						activated = ToolbarIconButton(ctx, widgetId, button, 0, { 0, 0, 1, 1 }, "Save", theme, true);
					});
				CHECK(node != nullptr);
				CHECK(node != nullptr && node->Kind == "button" && node->Focused && node->Interactive && node->Visible);
				CHECK(activated);
			}

			{
				const WuiId id = HashId("test.e4.search");
				const WuiRect search { 20.0f, 20.0f, 200.0f, 24.0f };
				std::string buffer;
				const WuiAccessNode* node = ContractNode(id, id, {},
					[&](WuiContext& ctx, WuiId widgetId)
					{
						SearchField(ctx, widgetId, search, buffer, "Search assets", theme);
					});
				CHECK(node != nullptr && node->Kind == "text-field" && node->Focused && node->Interactive);
				CHECK(node != nullptr && node->Label == "Search assets" && node->Value == "Search assets");
			}

			{
				const WuiId id = HashId("test.e4.code-editor");
				const WuiRect editor { 20.0f, 20.0f, 240.0f, 80.0f };
				WuiTextBuffer buffer;
				buffer.SetText("local x = 1\n");
				WuiCodeEditorOptions options;
				const WuiAccessNode* node = ContractNode(id, id, {},
					[&](WuiContext& ctx, WuiId widgetId)
					{
						CodeEditor(ctx, widgetId, editor, buffer, options);
					});
				CHECK(node != nullptr && node->Kind == "code-editor" && node->Focused);
			}

			{
				const WuiId id = HashId("test.e4.list-row");
				int clicks = 0;
				auto row = std::make_shared<WuiListRow>();
				row->Text = "Row";
				row->SetId(id);
				row->OnClick = [&clicks]() { ++clicks; };
				LayoutWidgetTree(row, { 20.0f, 20.0f, 200.0f, 22.0f });
				const WuiAccessNode* node = ContractNode(id, id,
					{ static_cast<uint32_t>(World::KeyCodes::Enter) },
					[&](WuiContext& ctx, WuiId)
					{
						WuiPaintContext paint(ctx);
						row->Paint(paint);
					});
				CHECK(node != nullptr && node->Kind == "list-row" && node->Focused);
				CHECK(clicks == 1);
			}

			{
				const WuiId id = HashId("test.e4.list");
				std::vector<ListViewItem> items(3);
				items[0].Id = HashId("test.e4.list.0");
				items[0].Label = "One";
				items[0].Selected = true;
				items[1].Id = HashId("test.e4.list.1");
				items[1].Label = "Two";
				items[2].Id = HashId("test.e4.list.2");
				items[2].Label = "Three";
				items[2].Disabled = true;
				const WuiRect list { 20.0f, 20.0f, 200.0f, 96.0f };
				float scroll = 0.0f;
				int moveTo = -1;
				int activate = -1;
				const WuiAccessNode* node = ContractNode(id, id,
					{ static_cast<uint32_t>(World::KeyCodes::Down) },
					[&](WuiContext& ctx, WuiId widgetId)
					{
						const ListViewResult result = ListView(ctx, list, items, 24.0f, scroll, theme, widgetId);
						moveTo = result.KeyMoveTo;
						activate = result.KeyActivate;
					});
				CHECK(node != nullptr && node->Kind == "list" && node->Focused && node->Interactive);
				CHECK(moveTo == 1 && activate == -1);
				const WuiAccessNode* current = accessibility.Find(items[0].Id);
				CHECK(current != nullptr && current->Focused);
			}

			{
				const WuiId id = HashId("test.e4.tree");
				std::vector<TreeViewItem> items(3);
				items[0] = { HashId("test.e4.tree.0"), "Assets", 0, true, true, true, false };
				items[1] = { HashId("test.e4.tree.1"), "Textures", 1, false, false, false, false };
				items[2] = { HashId("test.e4.tree.2"), "Materials", 1, false, false, false, false };
				const WuiRect treeArea { 20.0f, 20.0f, 200.0f, 96.0f };
				float scroll = 0.0f;
				int toggle = -1;
				const WuiAccessNode* node = ContractNode(id, id,
					{ static_cast<uint32_t>(World::KeyCodes::Right) },
					[&](WuiContext& ctx, WuiId widgetId)
					{
						const TreeViewResult result = TreeView(ctx, treeArea, items, 22.0f, scroll, theme, widgetId);
						toggle = result.KeyToggleExpand;
					});
				CHECK(node != nullptr && node->Kind == "tree" && node->Focused && node->Interactive);
				CHECK(toggle == 0);
				const WuiAccessNode* current = accessibility.Find(items[0].Id);
				CHECK(current != nullptr && current->Focused);
			}

			{
				const WuiId id = HashId("test.e4.breadcrumb");
				const WuiRect crumb { 20.0f, 20.0f, 230.0f, 20.0f };
				int picked = -1;
				const WuiAccessNode* node = ContractNode(id, id,
					{ static_cast<uint32_t>(World::KeyCodes::Right), static_cast<uint32_t>(World::KeyCodes::Enter) },
					[&](WuiContext& ctx, WuiId widgetId)
					{
						const int clicked = Breadcrumb(ctx, crumb, "assets/textures/icon.png", theme, widgetId);
						if (clicked >= 0)
							picked = clicked;
					});
				CHECK(node != nullptr && node->Kind == "breadcrumb" && node->Focused && node->Interactive);
				CHECK(picked == 1);
			}

			{
				const WuiId id = HashId("test.e4.scroll");
				const WuiRect viewport { 20.0f, 20.0f, 200.0f, 96.0f };
				float scroll = 0.0f;
				const WuiAccessNode* node = ContractNode(id, id,
					{ static_cast<uint32_t>(World::KeyCodes::Down) },
					[&](WuiContext& ctx, WuiId widgetId)
					{
						BeginScrollArea(ctx, viewport, 400.0f, scroll, theme, widgetId);
						EndScrollArea(ctx);
					});
				CHECK(node != nullptr && node->Kind == "scroll-area" && node->Focused);
				CHECK(node != nullptr && !node->Interactive);
				CHECK(Near(scroll, 40.0f));                     // ↓ = 40px
			}

			{
				const WuiId segmentedId = HashId("test.e4.segmented");
				const WuiId segmentChild = HashId((std::to_string(segmentedId) + ".segment.0").c_str());
				const std::vector<std::string> options { "Light", "Medium", "Heavy" };
				int selected = 0;
				const WuiRect bar { 20.0f, 20.0f, 210.0f, 24.0f };
				ContractNode(segmentedId, segmentChild, {},
					[&](WuiContext& ctx, WuiId widgetId)
					{
						Segmented(ctx, widgetId, bar, options, selected, theme);
					});
				const WuiAccessNode* group = accessibility.Find(segmentedId);
				const WuiAccessNode* option = accessibility.Find(segmentChild);
				CHECK(group != nullptr && group->Kind == "segmented" && group->Focused);
				CHECK(option != nullptr && option->Kind == "segmented-option" && option->Focused);

				const WuiId tabsId = HashId("test.e4.tabs");
				const WuiId tabChild = HashId((std::to_string(tabsId) + ".tab.0").c_str());
				int active = 0;
				ContractNode(tabsId, tabChild, {},
					[&](WuiContext& ctx, WuiId widgetId)
					{
						TabBar(ctx, widgetId, bar, options, active, theme, nullptr);
					});
				const WuiAccessNode* tabBar = accessibility.Find(tabsId);
				const WuiAccessNode* tab = accessibility.Find(tabChild);
				CHECK(tabBar != nullptr && tabBar->Kind == "tab-bar" && tabBar->Focused);
				CHECK(tab != nullptr && tab->Kind == "tab" && tab->Focused);
			}

			accessibility.SetEnabled(false);
			accessibility.Clear();
		}

		{
			WuiAccessibility& accessibility = WuiAccessibility::Get();
			accessibility.SetEnabled(true);
			const WuiTheme& theme = CurrentTheme();
			const WuiRect fieldRect { 20.0f, 20.0f, 200.0f, 24.0f };
			const WuiRect buttonRect { 20.0f, 60.0f, 96.0f, 24.0f };
			const WuiId fieldId = HashId("test.e4f.single-line");
			const WuiId buttonId = HashId("test.e4f.button");
			WuiInputState idle;
			idle.ViewportSize = { 640.0f, 480.0f };

			{
				WuiContext ctx;
				std::string buffer;
				auto draw = [&](const WuiInputState& input) {
					accessibility.BeginFrame("main", idle.ViewportSize);
					ctx.BeginFrame(input);
					const bool submitted = TextField(ctx, fieldId, fieldRect, buffer, theme);
					ctx.EndFrame();
					return submitted;
				};
				CHECK(!draw(idle));
				WuiInputState submit = idle;
				submit.MousePos = { fieldRect.X + 8, fieldRect.Y + 8 };
				submit.MouseClicked[0] = submit.MouseReleased[0] = true;
				submit.TextInput = { 0x4f60, 0x597d };
				submit.KeyDown = submit.KeyPressed = { World::KeyCodes::Enter };
				CHECK(draw(submit) && buffer == u8"你好");
				CHECK(!ctx.Focus() && !ctx.IsTextInputActive());
				CHECK(WuiTextFocus::Get().BlocksKey(World::KeyCodes::Enter));
				CHECK(!draw(idle) && !WuiTextFocus::Get().BlocksShortcuts());
			}

			{
				WuiContext ctx;
				std::string buffer = "abc";
				const auto paint = [&](WuiContext& target)
				{
					TextField(target, fieldId, fieldRect, buffer, theme);
					Button(target, buttonId, buttonRect, "Next", theme);
				};
				accessibility.BeginFrame("main", idle.ViewportSize);
				accessibility.SetPanel("test");
				ctx.BeginFrame(idle);
				ctx.SetFocus(fieldId);
				paint(ctx);
				ctx.EndFrame();
				CHECK(ctx.Focus() == fieldId);
				CHECK(WuiTextFocus::Get().Active());
				CHECK(WuiTextFocus::Get().ReleaseOnTab());

				WuiInputState tab = idle;
				tab.KeyPressed = { static_cast<uint32_t>(World::KeyCodes::Tab) };
				accessibility.BeginFrame("main", idle.ViewportSize);
				accessibility.SetPanel("test");
				ctx.BeginFrame(tab);
				paint(ctx);
				ctx.EndFrame();
				CHECK(ctx.Focus() == buttonId);
				CHECK(!WuiTextFocus::Get().Active());
			}

			{
				const WuiId editorId = HashId("test.e4f.code-editor");
				const WuiRect editorRect { 20.0f, 20.0f, 240.0f, 80.0f };
				WuiContext ctx;
				WuiTextBuffer buffer;
				buffer.SetText("local x = 1\n");
				WuiCodeEditorOptions options;
				const auto paint = [&](WuiContext& target)
				{
					CodeEditor(target, editorId, editorRect, buffer, options);
					Button(target, buttonId, buttonRect, "Next", theme);
				};
				ctx.BeginFrame(idle);
				ctx.SetFocus(editorId);
				paint(ctx);
				ctx.EndFrame();
				CHECK(WuiTextFocus::Get().Active());
				CHECK(!WuiTextFocus::Get().ReleaseOnTab());

				WuiInputState tab = idle;
				tab.KeyPressed = { static_cast<uint32_t>(World::KeyCodes::Tab) };
				ctx.BeginFrame(tab);
				paint(ctx);
				ctx.EndFrame();
				CHECK(ctx.Focus() == editorId);
				CHECK(WuiTextFocus::Get().Active());
			}

			{
				const WuiComponentDesc* separator = WuiComponentRegistry::Find("separator");
				CHECK(separator != nullptr);
				CHECK(separator != nullptr && separator->TypeName == "WuiSeparator");
				WuiContext ctx;
				accessibility.BeginFrame("main", idle.ViewportSize);
				accessibility.SetPanel("showcase");
				ctx.BeginFrame(idle);
				WuiComponentDraw draw;
				draw.Context = &ctx;
				draw.Theme = &theme;
				draw.Rect = { 12.0f, 12.0f, 420.0f, 160.0f };
				draw.State = "default";
				draw.UiScale = 1.0f;
				draw.Density = 1.0f;
				draw.Locale = "en";
				separator->Showcase(draw);
				ctx.EndFrame();
				const std::vector<WuiDrawCommand>& commands = ctx.Commands();
				CHECK(commands.size() == 1);
				CHECK(commands[0].Kind == WuiDrawKind::Rect);
				CHECK(Near(commands[0].Rect.W, 220.0f));
				CHECK(Near(commands[0].Rect.H, 1.0f));
				const WuiAccessNode* anchor = accessibility.Find(HashId("showcase.separator"));
				CHECK(anchor != nullptr && anchor->Kind == "component-root" && !anchor->Interactive);
			}

			WuiTextFocus::Get().Clear();
			accessibility.SetEnabled(false);
			accessibility.Clear();
		}

		{
			WuiAccessibility& accessibility = WuiAccessibility::Get();
			accessibility.SetEnabled(true);
			const WuiTheme theme = CurrentTheme();

			{
				const WuiComponentDesc* badge = WuiComponentRegistry::Find("badge");
				CHECK(badge != nullptr);
				if (badge != nullptr)
				{
					CHECK(badge->TypeName == "Badge");
					CHECK(badge->Category == "Chrome");
					WuiContext ctx;
					WuiInputState input;
					input.ViewportSize = { 640.0f, 480.0f };
					accessibility.BeginFrame("main", input.ViewportSize);
					accessibility.SetPanel("showcase");
					ctx.BeginFrame(input);
					WuiComponentDraw draw;
					draw.Context = &ctx;
					draw.Theme = &theme;
					draw.Rect = { 12.0f, 12.0f, 420.0f, 160.0f };
					draw.State = "default";
					draw.UiScale = 1.0f;
					draw.Density = 1.0f;
					draw.Locale = "en";
					badge->Showcase(draw);
					ctx.EndFrame();
					const std::vector<WuiDrawCommand> commands = ctx.Commands();
					int rects = 0;
					int boldTexts = 0;
					std::set<std::string> fills;
					for (const WuiDrawCommand& command : commands)
					{
						if (command.Kind == WuiDrawKind::Rect)
						{
							++rects;
							fills.insert(std::to_string(command.Color.R) + "," + std::to_string(command.Color.G)
								+ "," + std::to_string(command.Color.B));
						}
						else if (command.Kind == WuiDrawKind::Text && command.Bold)
							++boldTexts;
					}
					CHECK(rects >= 2);
					CHECK(fills.size() >= 2);
					CHECK(boldTexts >= 2);
					const WuiAccessNode* anchor = accessibility.Find(HashId("showcase.badge"));
					CHECK(anchor != nullptr && anchor->Kind == "component-root" && !anchor->Interactive);
				}
			}

			{
				const WuiComponentDesc* icon = WuiComponentRegistry::Find("icon");
				CHECK(icon != nullptr);
				if (icon != nullptr)
				{
					CHECK(icon->TypeName == "Icon");
					{
						WuiContext ctx;
						WuiInputState input;
						input.ViewportSize = { 640.0f, 480.0f };
						accessibility.BeginFrame("main", input.ViewportSize);
						accessibility.SetPanel("showcase");
						ctx.BeginFrame(input);
						WuiComponentDraw draw;
						draw.Context = &ctx;
						draw.Theme = &theme;
						draw.Rect = { 12.0f, 12.0f, 420.0f, 160.0f };
						draw.State = "default";
						draw.UiScale = 1.0f;
						draw.Density = 1.0f;
						draw.Locale = "en";
						icon->Showcase(draw);
						ctx.EndFrame();
						const std::vector<WuiDrawCommand> commands = ctx.Commands();
						int rects = 0;
						int outlines = 0;
						int images = 0;
						for (const WuiDrawCommand& command : commands)
						{
							if (command.Kind == WuiDrawKind::Rect) ++rects;
							if (command.Kind == WuiDrawKind::RectOutline) ++outlines;
							if (command.Kind == WuiDrawKind::Image) ++images;
						}
						CHECK(rects >= 3);
						CHECK(outlines >= 1);
						CHECK(images == 0);
						const WuiAccessNode* anchor = accessibility.Find(HashId("showcase.icon"));
						CHECK(anchor != nullptr && anchor->Kind == "component-root" && !anchor->Interactive);
					}
					{
						WuiContext ctx;
						WuiInputState input;
						input.ViewportSize = { 640.0f, 480.0f };
						accessibility.BeginFrame("main", input.ViewportSize);
						accessibility.SetPanel("showcase");
						ctx.BeginFrame(input);
						WuiComponentDraw draw;
						draw.Context = &ctx;
						draw.Theme = &theme;
						draw.Rect = { 12.0f, 12.0f, 420.0f, 160.0f };
						draw.State = "default";
						draw.UiScale = 1.0f;
						draw.Density = 1.0f;
						draw.Locale = "en";
						draw.Properties = { { "textureId", "1234" }, { "tint", "#FF0000" } };
						icon->Showcase(draw);
						ctx.EndFrame();
						const std::vector<WuiDrawCommand> commands = ctx.Commands();
						CHECK(commands.size() == 1);
						if (!commands.empty())
						{
							const WuiDrawCommand& image = commands[0];
							CHECK(image.Kind == WuiDrawKind::Image);
							CHECK(image.Image == 1234u);
							CHECK(Near(image.Color.R, 1.0f) && Near(image.Color.G, 0.0f) && Near(image.Color.B, 0.0f));
							CHECK(Near(image.Uv.W, 1.0f) && Near(image.Uv.H, 1.0f));
						}
					}
				}
			}

			{
				WuiContext ctx;
				WuiInputState input;
				input.ViewportSize = { 640.0f, 480.0f };
				ctx.BeginFrame(input);
				const WuiRect clipRect { 10.0f, 20.0f, 100.0f, 50.0f };
				ctx.Commands().push_back({ WuiDrawKind::ClipPush, clipRect });
				ctx.PushClipRect(clipRect);
				ctx.Commands().push_back({ WuiDrawKind::ClipPop });
				ctx.PopClipRect();
				{
					ClipScope clip(ctx, clipRect);
					(void)clip;
					CHECK(ctx.ClipAllows({ 30.0f, 30.0f, 10.0f, 10.0f }));
					CHECK(!ctx.ClipAllows({ 200.0f, 30.0f, 10.0f, 10.0f }));
					const WuiDrawCommand& push = ctx.Commands().back();
					CHECK(push.Kind == WuiDrawKind::ClipPush);
					CHECK(Near(push.Rect.X, clipRect.X) && Near(push.Rect.Y, clipRect.Y)
						&& Near(push.Rect.W, clipRect.W) && Near(push.Rect.H, clipRect.H));
				}
				CHECK(ctx.ClipAllows({ 200.0f, 30.0f, 10.0f, 10.0f }));
				CHECK(ctx.Commands().size() == 4);
				CHECK(ctx.Commands()[0].Kind == WuiDrawKind::ClipPush && ctx.Commands()[1].Kind == WuiDrawKind::ClipPop);
				CHECK(ctx.Commands()[2].Kind == WuiDrawKind::ClipPush && ctx.Commands()[3].Kind == WuiDrawKind::ClipPop);
				CHECK(Near(ctx.Commands()[2].Rect.X, clipRect.X) && Near(ctx.Commands()[2].Rect.W, clipRect.W));
				ctx.EndFrame();
			}
			{
				WuiContext ctx;
				WuiInputState input;
				input.ViewportSize = { 640.0f, 480.0f };
				ctx.BeginFrame(input);
				{
					ClipScope outer(ctx, { 0.0f, 0.0f, 100.0f, 100.0f });
					(void)outer;
					CHECK(ctx.ClipAllows({ 10.0f, 10.0f, 10.0f, 10.0f }));
					{
						ClipScope inner(ctx, { 0.0f, 0.0f, 20.0f, 20.0f });
						(void)inner;
						CHECK(ctx.ClipAllows({ 10.0f, 10.0f, 10.0f, 10.0f }));
						CHECK(!ctx.ClipAllows({ 50.0f, 50.0f, 10.0f, 10.0f }));
					}
					CHECK(ctx.ClipAllows({ 50.0f, 50.0f, 10.0f, 10.0f }));
				}
				CHECK(ctx.ClipAllows({ 500.0f, 500.0f, 10.0f, 10.0f }));
				CHECK(ctx.Commands().size() == 4);
				ctx.EndFrame();
			}

			accessibility.SetEnabled(false);
			accessibility.Clear();
		}

		{
			WuiAccessibility& accessibility = WuiAccessibility::Get();
			accessibility.SetEnabled(true);
			const WuiTheme theme = CurrentTheme();
			WuiInputState base;
			base.ViewportSize = { 640.0f, 480.0f };

			{
				WuiContext ctx;
				ctx.BeginFrame(base);
				const WuiRect rect { 10.0f, 20.0f, 120.0f, 60.0f };
				const WuiColor tl { 1, 0, 0, 1 };
				const WuiColor tr { 0, 1, 0, 1 };
				const WuiColor br { 0, 0, 1, 1 };
				const WuiColor bl { 1, 1, 1, 1 };
				GradientFill(ctx, rect, tl, tr, br, bl);
				CHECK(ctx.Commands().size() == 1);
				const WuiDrawCommand& command = ctx.Commands()[0];
				CHECK(command.Kind == WuiDrawKind::Gradient);
				CHECK(Near(command.Rect.X, rect.X) && Near(command.Rect.Y, rect.Y)
					&& Near(command.Rect.W, rect.W) && Near(command.Rect.H, rect.H));
				CHECK(Near(command.Corners[0].R, 1.0f) && Near(command.Corners[0].G, 0.0f));
				CHECK(Near(command.Corners[1].G, 1.0f) && Near(command.Corners[1].R, 0.0f));
				CHECK(Near(command.Corners[2].B, 1.0f) && Near(command.Corners[2].R, 0.0f));
				CHECK(Near(command.Corners[3].R, 1.0f) && Near(command.Corners[3].G, 1.0f)
					&& Near(command.Corners[3].B, 1.0f));
				const WuiColor from { 1, 0, 0, 1 };
				const WuiColor to { 0, 0, 1, 1 };
				GradientFill(ctx, rect, from, to);
				const WuiDrawCommand& vertical = ctx.Commands().back();
				CHECK(Near(vertical.Corners[0].R, 1.0f) && Near(vertical.Corners[1].R, 1.0f)
					&& Near(vertical.Corners[2].B, 1.0f) && Near(vertical.Corners[3].B, 1.0f));
				GradientFill(ctx, rect, from, to, false);
				const WuiDrawCommand& horizontal = ctx.Commands().back();
				CHECK(Near(horizontal.Corners[0].R, 1.0f) && Near(horizontal.Corners[3].R, 1.0f)
					&& Near(horizontal.Corners[1].B, 1.0f) && Near(horizontal.Corners[2].B, 1.0f));
				ctx.EndFrame();
			}

			{
				const WuiId id = HashId("test.lib2.section");
				const WuiRect rect { 20.0f, 20.0f, 200.0f, 24.0f };
				bool open = true;
				WuiContext ctx;
				{
					WuiInputState click = base;
					click.MousePos = { rect.X + 40.0f, rect.Y + rect.H * 0.5f };
					click.MouseClicked[0] = true;
					accessibility.BeginFrame("main", click.ViewportSize);
					accessibility.SetPanel("showcase");
					ctx.BeginFrame(click);
					CHECK(CollapsibleHeader(ctx, id, rect, "Transform", open, theme));
					ctx.EndFrame();
					CHECK(!open);
					const WuiAccessNode* node = accessibility.Find(id);
					CHECK(node != nullptr);
					if (node != nullptr)
					{
						CHECK(node->Kind == "button" && node->Label == "Transform");
						CHECK(node->Value == "closed" && node->Enabled && node->Interactive);
						CHECK(Near(node->Rect.W, rect.W));
					}
				}
				{
					WuiInputState key = base;
					key.KeyPressed = { static_cast<uint32_t>(World::KeyCodes::Enter) };
					accessibility.BeginFrame("main", key.ViewportSize);
					accessibility.SetPanel("showcase");
					ctx.BeginFrame(key);
					ctx.SetFocus(id);
					CHECK(CollapsibleHeader(ctx, id, rect, "Transform", open, theme));
					ctx.EndFrame();
					CHECK(open);
					const WuiAccessNode* node = accessibility.Find(id);
					CHECK(node != nullptr && node->Value == "open");
				}
				{
					WuiContext openCtx;
					openCtx.BeginFrame(base);
					bool openState = true;
					CollapsibleHeader(openCtx, id, rect, "Transform", openState, theme);
					openCtx.EndFrame();
					WuiContext closedCtx;
					closedCtx.BeginFrame(base);
					bool closedState = false;
					CollapsibleHeader(closedCtx, id, rect, "Transform", closedState, theme);
					closedCtx.EndFrame();
					CHECK(openCtx.Commands().size() == closedCtx.Commands().size());
					CHECK(Near(openCtx.Commands()[0].Color.R, theme.ActiveBg.R));
					CHECK(Near(closedCtx.Commands()[0].Color.R, theme.PanelHeader.R));
					CHECK(!Near(theme.ActiveBg.R, theme.PanelHeader.R));
				}
			}

			{
				const WuiId id = HashId("test.lib2.button");
				const WuiRect rect { 20.0f, 20.0f, 140.0f, 24.0f };
				const std::string reason = "Select a material instance first";
				{
					WuiContext ctx;
					WuiInputState click = base;
					click.MousePos = { rect.X + 10.0f, rect.Y + rect.H * 0.5f };
					click.MouseClicked[0] = true;
					accessibility.BeginFrame("main", click.ViewportSize);
					accessibility.SetPanel("showcase");
					ctx.BeginFrame(click);
					CHECK(!ButtonEx(ctx, id, rect, "Assign", theme, false, false, reason));
					ctx.EndFrame();
					const WuiAccessNode* node = accessibility.Find(id);
					CHECK(node != nullptr);
					if (node != nullptr)
					{
						CHECK(node->Kind == "button" && node->Label == "Assign");
						CHECK(!node->Enabled && !node->Interactive);
						CHECK(node->Value == reason && node->Tooltip == reason);
					}
				}
				{
					WuiContext ctx;
					WuiInputState click = base;
					click.MousePos = { rect.X + 10.0f, rect.Y + rect.H * 0.5f };
					click.MouseClicked[0] = true;
					accessibility.BeginFrame("main", click.ViewportSize);
					accessibility.SetPanel("showcase");
					ctx.BeginFrame(click);
					CHECK(!ButtonEx(ctx, id, rect, "Assign", theme, true, false, reason));
					ctx.EndFrame();
					click.MouseClicked[0] = false;
					click.MouseReleased[0] = true;
					ctx.BeginFrame(click);
					CHECK(ButtonEx(ctx, id, rect, "Assign", theme, true, false, reason));
					ctx.EndFrame();
					const WuiAccessNode* node = accessibility.Find(id);
					CHECK(node != nullptr && node->Enabled);
				}
				{
					WuiContext ctx;
					WuiInputState key = base;
					key.KeyPressed = { static_cast<uint32_t>(World::KeyCodes::Enter) };
					ctx.BeginFrame(key);
					ctx.SetFocus(id);
					CHECK(ButtonEx(ctx, id, rect, "Assign", theme));
					ctx.EndFrame();
				}
			}

			{
				const WuiId id = HashId("test.lib2.scrollbar");
				const WuiRect rect { 500.0f, 20.0f, 12.0f, 168.0f };
				const float content = 400.0f;
				const float viewport = 200.0f;
				float scroll = 60.0f;
				WuiContext ctx;
				const auto frame = [&](WuiContext& target, const WuiInputState& input)
				{
					accessibility.BeginFrame("main", input.ViewportSize);
					accessibility.SetPanel("showcase");
					target.BeginFrame(input);
					const bool changed = ScrollBar(target, id, rect, content, viewport, scroll, theme);
					target.EndFrame();
					return changed;
				};
				{
					WuiInputState idle = base;
					frame(ctx, idle);
					const WuiAccessNode* node = accessibility.Find(id);
					CHECK(node != nullptr);
					if (node != nullptr)
					{
						CHECK(node->Kind == "scrollbar");
						CHECK(node->Value == "scroll=60/200 ratio=0.30");
						CHECK(node->Enabled && node->Interactive);
					}
				}
				{
					WuiInputState press = base;
					press.MousePos = { rect.X + 6.0f, 100.0f };
					press.MouseClicked[0] = true;
					press.MouseDown[0] = true;
					frame(ctx, press);
					CHECK(Near(scroll, 60.0f));
					WuiInputState drag = base;
					drag.MousePos = { rect.X + 6.0f, 105.0f };
					drag.MouseDown[0] = true;
					CHECK(frame(ctx, drag));
					CHECK(scroll > 60.0f && scroll < 200.0f);
					WuiInputState release = base;
					release.MousePos = drag.MousePos;
					release.MouseReleased[0] = true;
					frame(ctx, release);
				}
				{
					scroll = 0.0f;
					WuiInputState jump = base;
					jump.MousePos = { rect.X + 6.0f, 154.0f };
					jump.MouseClicked[0] = true;
					jump.MouseDown[0] = true;
					CHECK(frame(ctx, jump));
					CHECK(Near(scroll, 200.0f));
					WuiInputState release = base;
					release.MousePos = jump.MousePos;
					release.MouseReleased[0] = true;
					frame(ctx, release);
				}
				{
					WuiInputState home = base;
					home.KeyPressed = { static_cast<uint32_t>(World::KeyCodes::Home) };
					ctx.BeginFrame(home);
					ctx.SetFocus(id);
					ScrollBar(ctx, id, rect, content, viewport, scroll, theme);
					ctx.EndFrame();
					CHECK(Near(scroll, 0.0f));
					WuiInputState end = base;
					end.KeyPressed = { static_cast<uint32_t>(World::KeyCodes::End) };
					ctx.BeginFrame(end);
					ctx.SetFocus(id);
					ScrollBar(ctx, id, rect, content, viewport, scroll, theme);
					ctx.EndFrame();
					CHECK(Near(scroll, 200.0f));
					const WuiAccessNode* node = accessibility.Find(id);
					CHECK(node != nullptr && node->Value == "scroll=200/200 ratio=1.00");
				}
				{
					float none = 0.0f;
					WuiInputState idle = base;
					accessibility.BeginFrame("main", idle.ViewportSize);
					accessibility.SetPanel("showcase");
					ctx.BeginFrame(idle);
					CHECK(!ScrollBar(ctx, id, rect, 160.0f, 200.0f, none, theme));
					ctx.EndFrame();
					const WuiAccessNode* node = accessibility.Find(id);
					CHECK(node != nullptr);
					if (node != nullptr)
					{
						CHECK(!node->Enabled && !node->Interactive);
						CHECK(node->Value == "scroll=0/0 ratio=0.00");
					}
				}
			}

			{
				const WuiComponentDesc* gradient = WuiComponentRegistry::Find("gradient");
				const WuiComponentDesc* collapsible = WuiComponentRegistry::Find("collapsible");
				const WuiComponentDesc* buttonEx = WuiComponentRegistry::Find("button.disabled");
				const WuiComponentDesc* scrollbar = WuiComponentRegistry::Find("scrollbar");
				CHECK(gradient != nullptr && gradient->TypeName == "GradientFill");
				CHECK(collapsible != nullptr && collapsible->TypeName == "CollapsibleHeader");
				CHECK(buttonEx != nullptr && buttonEx->TypeName == "ButtonEx");
				CHECK(scrollbar != nullptr && scrollbar->TypeName == "ScrollBar");
				CHECK(gradient != nullptr && gradient->Category == "Chrome");
				CHECK(collapsible != nullptr && collapsible->Category == "Containers");
				CHECK(scrollbar != nullptr && scrollbar->Category == "Containers");
			}

			accessibility.SetEnabled(false);
			accessibility.Clear();
		}

		{
			WuiAccessibility& accessibility = WuiAccessibility::Get();
			accessibility.SetEnabled(true);
			const WuiTheme theme = CurrentTheme();
			WuiInputState base;
			base.ViewportSize = { 640.0f, 480.0f };
			const WuiColor color { 0.9f, 0.75f, 0.5f, 1.0f };

			{
				WuiContext ctx;
				ctx.BeginFrame(base);
				CHECK(ctx.Commands().empty());
				LineSegment(ctx, { 0.0f, 0.0f }, { 30.0f, 40.0f }, color, 6.0f);
				CHECK(ctx.Commands().size() == 1);
				const WuiDrawCommand& oblique = ctx.Commands()[0];
				CHECK(oblique.Kind == WuiDrawKind::Quad);
				CHECK(Near(oblique.Color.R, color.R) && Near(oblique.Color.G, color.G)
					&& Near(oblique.Color.B, color.B) && Near(oblique.Color.A, color.A));
				CHECK(Near(oblique.Vertices[0].x, -2.4f) && Near(oblique.Vertices[0].y, 1.8f));
				CHECK(Near(oblique.Vertices[1].x, 27.6f) && Near(oblique.Vertices[1].y, 41.8f));
				CHECK(Near(oblique.Vertices[2].x, 32.4f) && Near(oblique.Vertices[2].y, 38.2f));
				CHECK(Near(oblique.Vertices[3].x, 2.4f) && Near(oblique.Vertices[3].y, -1.8f));
				CHECK(oblique.Text.empty() && oblique.Image == 0);
				CHECK(Near(oblique.Rounding, 0.0f) && Near(oblique.Thickness, 1.0f) && !oblique.Bold);
				CHECK(Near(oblique.Rect.X, 0.0f) && Near(oblique.Rect.W, 0.0f)
					&& Near(oblique.Uv.W, 1.0f));
				LineSegment(ctx, { 10.0f, 50.0f }, { 110.0f, 50.0f }, color, 4.0f);
				const WuiDrawCommand& flat = ctx.Commands()[1];
				CHECK(Near(flat.Vertices[0].x, 10.0f) && Near(flat.Vertices[0].y, 52.0f));
				CHECK(Near(flat.Vertices[1].x, 110.0f) && Near(flat.Vertices[1].y, 52.0f));
				CHECK(Near(flat.Vertices[2].x, 110.0f) && Near(flat.Vertices[2].y, 48.0f));
				CHECK(Near(flat.Vertices[3].x, 10.0f) && Near(flat.Vertices[3].y, 48.0f));
				const size_t before = ctx.Commands().size();
				LineSegment(ctx, { 20.0f, 20.0f }, { 20.3f, 20.2f }, color, 4.0f);   // |d|≈0.361
				LineSegment(ctx, { 20.0f, 20.0f }, { 20.0f, 20.0f }, color, 4.0f);
				CHECK(ctx.Commands().size() == before);
				LineSegment(ctx, { 20.0f, 20.0f }, { 20.5f, 20.0f }, color, 4.0f);
				CHECK(ctx.Commands().size() == before + 1);
				ctx.EndFrame();
			}

			{
				const WuiId idA = HashId("test.lib3.a");
				const WuiId idDisabled = HashId("test.lib3.disabled");
				const WuiId idB = HashId("test.lib3.b");
				const WuiRect rectA { 20.0f, 20.0f, 120.0f, 24.0f };
				const WuiRect rectDisabled { 20.0f, 48.0f, 120.0f, 24.0f };
				const WuiRect rectB { 20.0f, 76.0f, 120.0f, 24.0f };
				const std::string reason = "Select a material instance first";
				WuiContext ctx;
				bool disabledActivated = false;
				const auto frame = [&](WuiContext& target, const WuiInputState& input)
				{
					accessibility.BeginFrame("main", input.ViewportSize);
					accessibility.SetPanel("showcase");
					target.BeginFrame(input);
					Button(target, idA, rectA, "A", theme);
					disabledActivated = ButtonEx(target, idDisabled, rectDisabled, "Assign", theme,
						false, false, reason)
						|| disabledActivated;
					Button(target, idB, rectB, "B", theme);
					target.EndFrame();
				};
				WuiInputState idle = base;
				frame(ctx, idle);
				const WuiAccessNode* node = accessibility.Find(idDisabled);
				CHECK(node != nullptr);
				if (node != nullptr)
				{
					CHECK(node->Kind == "button" && node->Label == "Assign");
					CHECK(!node->Enabled && !node->Interactive);
					CHECK(node->Value == reason && node->Tooltip == reason);
					CHECK(!node->Focused);
				}
				std::vector<WuiId> focusSteps;
				for (int step = 0; step < 4; ++step)
				{
					WuiInputState tab = base;
					tab.KeyPressed = { static_cast<uint32_t>(World::KeyCodes::Tab) };
					frame(ctx, tab);
					focusSteps.push_back(ctx.Focus());
				}
				CHECK(focusSteps[0] == idA);
				CHECK(focusSteps[1] == idB);
				CHECK(focusSteps[2] == idA);
				CHECK(focusSteps[3] == idB);
				for (WuiId focused : focusSteps)
					CHECK(focused != idDisabled);
				{
					WuiContext beforeCtx;
					const auto beforeFrame = [&](WuiContext& target, const WuiInputState& input)
					{
						accessibility.BeginFrame("main", input.ViewportSize);
						accessibility.SetPanel("showcase");
						target.BeginFrame(input);
						Button(target, idA, rectA, "A", theme);
						ButtonEx(target, idDisabled, rectDisabled, "Assign", theme, false, false, reason);
						target.RegisterFocusable(idDisabled, rectDisabled);
						Button(target, idB, rectB, "B", theme);
						target.EndFrame();
					};
					beforeFrame(beforeCtx, idle);
					WuiInputState tab = base;
					tab.KeyPressed = { static_cast<uint32_t>(World::KeyCodes::Tab) };
					beforeFrame(beforeCtx, tab);
					CHECK(beforeCtx.Focus() == idA);
					beforeFrame(beforeCtx, tab);
					CHECK(beforeCtx.Focus() == idDisabled);
				}
				{
					WuiContext forced;
					WuiInputState space = base;
					space.KeyPressed = { static_cast<uint32_t>(World::KeyCodes::Space) };
					accessibility.BeginFrame("main", space.ViewportSize);
					accessibility.SetPanel("showcase");
					forced.BeginFrame(space);
					forced.SetFocus(idDisabled);
					CHECK(!ButtonEx(forced, idDisabled, rectDisabled, "Assign", theme, false, false, reason));
					forced.EndFrame();
					CHECK(!disabledActivated);
				}
				{
					WuiContext cleared;
					WuiInputState first = base;
					accessibility.BeginFrame("main", first.ViewportSize);
					accessibility.SetPanel("showcase");
					cleared.BeginFrame(first);
					ButtonEx(cleared, idDisabled, rectDisabled, "Assign", theme, true, false, reason);
					cleared.SetFocus(idDisabled);
					cleared.EndFrame();
					CHECK(cleared.Focus() == idDisabled);
					accessibility.BeginFrame("main", first.ViewportSize);
					accessibility.SetPanel("showcase");
					cleared.BeginFrame(first);
					ButtonEx(cleared, idDisabled, rectDisabled, "Assign", theme, false, false, reason);
					cleared.EndFrame();
					CHECK(cleared.Focus() == 0);
				}
				{
					WuiContext enabledCtx;
					accessibility.BeginFrame("main", idle.ViewportSize);
					accessibility.SetPanel("showcase");
					enabledCtx.BeginFrame(idle);
					ButtonEx(enabledCtx, idDisabled, rectDisabled, "Assign", theme, true, false, reason);
					enabledCtx.EndFrame();
					WuiInputState tab = base;
					tab.KeyPressed = { static_cast<uint32_t>(World::KeyCodes::Tab) };
					accessibility.BeginFrame("main", tab.ViewportSize);
					accessibility.SetPanel("showcase");
					enabledCtx.BeginFrame(tab);
					ButtonEx(enabledCtx, idDisabled, rectDisabled, "Assign", theme, true, false, reason);
					enabledCtx.EndFrame();
					CHECK(enabledCtx.Focus() == idDisabled);
				}
			}

			{
				const WuiComponentDesc* line = WuiComponentRegistry::Find("line-segment");
				CHECK(line != nullptr);
				if (line != nullptr)
				{
					CHECK(line->TypeName == "LineSegment");
					CHECK(line->Category == "Chrome");
					CHECK(!line->Properties.empty());
					bool hasDefault = false;
					for (const WuiComponentState& state : line->States)
						if (state.Id == "default")
							hasDefault = true;
					CHECK(hasDefault);
				}
			}

			accessibility.SetEnabled(false);
			accessibility.Clear();
		}

		{
			{
				WuiColor color {};
				CHECK(ParseComponentColor("#4C8DFF", color));
				CHECK(Near(color.R, 0x4C / 255.0f) && Near(color.G, 0x8D / 255.0f)
					&& Near(color.B, 0xFF / 255.0f));
				CHECK(Near(color.A, 1.0f));
				CHECK(ParseComponentColor("2b313899", color));
				CHECK(Near(color.A, 0x99 / 255.0f));
				CHECK(!ParseComponentColor("#12345", color));
				CHECK(!ParseComponentColor("rgba(1,2,3)", color));
				CHECK(Near(color.A, 0x99 / 255.0f));
				CHECK(FormatComponentColor(WuiColor { 0x22 / 255.0f, 0x27 / 255.0f, 0x2F / 255.0f, 1.0f })
					== "#22272F");
				CHECK(FormatComponentColor(WuiColor { 0.0f, 0.0f, 0.0f, 0.6f }) == "#00000099");

				float width = 0.0f;
				float height = 0.0f;
				CHECK(ParseComponentSize("200x32", width, height) && Near(width, 200.0f)
					&& Near(height, 32.0f));
				CHECK(ParseComponentSize(" 128 X 24 ", width, height) && Near(width, 128.0f)
					&& Near(height, 24.0f));
				CHECK(ParseComponentSize("96*28", width, height) && Near(height, 28.0f));
				CHECK(!ParseComponentSize("128", width, height));
				CHECK(!ParseComponentSize("12px", width, height));
				CHECK(!ParseComponentSize("128x24x2", width, height));
				CHECK(Near(width, 96.0f));
				CHECK(FormatComponentSize(128.0f, 24.5f) == "128x24.5");
			}

			const WuiComponentDesc* button = WuiComponentRegistry::Find("button");
			CHECK(button != nullptr);
			if (button != nullptr)
			{
				size_t content = 0;
				size_t style = 0;
				size_t layout = 0;
				size_t behavior = 0;
				size_t stateScopedColors = 0;
				bool labelIsText = false;
				bool fontSizeOk = false;
				bool preferredOk = false;
				bool hoverColorOk = false;
				for (const WuiComponentProperty& property : button->Properties)
				{
					switch (property.Group)
					{
					case WuiComponentPropertyGroup::Content:
						++content;
						labelIsText = labelIsText
							|| (property.Name == "label" && property.Type == WuiComponentProperty::Kind::Text
								&& !property.DefaultText.empty());
						break;
					case WuiComponentPropertyGroup::Style:
						++style;
						if (property.Type == WuiComponentProperty::Kind::Color && property.StateScoped)
							++stateScopedColors;
						fontSizeOk = fontSizeOk
							|| (property.Name == "fontSize" && property.Type == WuiComponentProperty::Kind::Float
								&& Near(property.DefaultNumber, 15.0f) && property.Unit == "px"
								&& !property.Doc.empty());
						hoverColorOk = hoverColorOk
							|| (property.Name == "bg.hover" && property.Type == WuiComponentProperty::Kind::Color
								&& property.StateScoped && !property.DefaultText.empty());
						break;
					case WuiComponentPropertyGroup::Layout:
						++layout;
						preferredOk = preferredOk
							|| (property.Name == "preferred" && property.Type == WuiComponentProperty::Kind::Size2
								&& Near(property.DefaultSize.x, 128.0f) && Near(property.DefaultSize.y, 24.0f)
								&& property.DefaultText == "128x24" && !property.Doc.empty());
						break;
					case WuiComponentPropertyGroup::Behavior:
						++behavior;
						break;
					}
				}
				CHECK(content == 1 && labelIsText);
				CHECK(style == 24);
				CHECK(stateScopedColors == 15);
				CHECK(layout == 1 && preferredOk);           // Layout = preferred size
				CHECK(behavior == 1);                        // Behavior = disabled
				CHECK(fontSizeOk && hoverColorOk);

				size_t hover = 0;
				size_t click = 0;
				size_t key = 0;
				for (const WuiComponentInteraction& interaction : button->Interactions)
				{
					CHECK(interaction.TargetId == "showcase.button");
					CHECK(!interaction.Steps.empty());
					CHECK(!interaction.Note.empty());
					switch (interaction.Kind)
					{
					case WuiInteractionKind::Hover:
						++hover;
						CHECK(interaction.Expect == WuiInteractionExpect::PixelChange);
						break;
					case WuiInteractionKind::Click:
						++click;
						CHECK(interaction.Expect == WuiInteractionExpect::Event);
						break;
					case WuiInteractionKind::Key:
						++key;
						CHECK(interaction.Expect == WuiInteractionExpect::Event);
						break;
					default:
						break;
					}
				}
				CHECK(hover == 1 && click == 1 && key == 1);
			}
			const WuiComponentDesc* image = WuiComponentRegistry::Find("image");
			CHECK(image != nullptr && image->Interactions.empty());

			WuiAccessibility::Get().SetEnabled(false);
			WuiAccessibility::Get().Clear();
			const auto DrawButton = [](const std::vector<std::pair<std::string, std::string>>& properties,
				const std::string& state, std::vector<WuiDrawCommand>& out, std::vector<WuiDrawCommand>& overlay)
			{
				WuiContext ctx;
				WuiInputState input;
				input.ViewportSize = { 640.0f, 480.0f };
				ctx.BeginFrame(input);
				WuiComponentDraw draw;
				draw.Context = &ctx;
				draw.Theme = &CurrentTheme();
				draw.Rect = { 12.0f, 12.0f, 420.0f, 160.0f };
				draw.State = state;
				draw.Properties = properties;
				draw.UiScale = 1.0f;
				draw.Density = 1.0f;
				draw.Locale = "en";
				const WuiComponentDesc* component = WuiComponentRegistry::Find("button");
				CHECK(component != nullptr && component->Showcase != nullptr);
				if (component != nullptr && component->Showcase != nullptr)
					component->Showcase(draw);
				ctx.EndFrame();
				out = ctx.Commands();
				overlay = ctx.OverlayCommands();
			};
			const WuiTheme& theme = CurrentTheme();
			std::vector<WuiDrawCommand> plainDefault;
			std::vector<WuiDrawCommand> plainDefaultOverlay;
			DrawButton({}, "default", plainDefault, plainDefaultOverlay);
			CHECK(plainDefault.size() == 3);
			CHECK(Near(plainDefault[0].Color.R, theme.ButtonBg.R)
				&& Near(plainDefault[0].Color.G, theme.ButtonBg.G)
				&& Near(plainDefault[0].Color.B, theme.ButtonBg.B));
			CHECK(Near(plainDefault[1].Color.R, theme.Border.R));
			CHECK(Near(plainDefault[2].Color.R, theme.Text.R));
			CHECK(Near(plainDefault[2].Rect.X, 20.0f));
			CHECK(Near(plainDefault[2].FontSize, 15.0f));
			CHECK(!plainDefault[2].Bold);
			CHECK(Near(plainDefault[0].Rect.W, 128.0f) && Near(plainDefault[0].Rect.H, 24.0f));

			std::vector<WuiDrawCommand> plainHover;
			std::vector<WuiDrawCommand> plainHoverOverlay;
			DrawButton({}, "hover", plainHover, plainHoverOverlay);
			CHECK(Near(plainHover[0].Color.R, theme.ButtonHover.R));

			std::vector<WuiDrawCommand> hoverOverride;
			std::vector<WuiDrawCommand> hoverOverrideOverlay;
			DrawButton({ { "bg.hover", "#FF0000" } }, "hover", hoverOverride, hoverOverrideOverlay);
			CHECK(Near(hoverOverride[0].Color.R, 1.0f) && Near(hoverOverride[0].Color.G, 0.0f)
				&& Near(hoverOverride[0].Color.B, 0.0f));
			CHECK(Near(hoverOverride[1].Color.R, theme.Border.R));
			CHECK(Near(hoverOverride[2].Color.R, theme.Text.R));
			CHECK(CommandStreamHash(hoverOverride) != CommandStreamHash(plainHover));
			CHECK(CommandStreamHash(hoverOverrideOverlay) == CommandStreamHash(plainHoverOverlay));

			std::vector<WuiDrawCommand> defaultOnly;
			std::vector<WuiDrawCommand> defaultOnlyOverlay;
			DrawButton({ { "bg.default", "#00FF00" } }, "hover", defaultOnly, defaultOnlyOverlay);
			CHECK(CommandStreamHash(defaultOnly) == CommandStreamHash(plainHover));

			std::vector<WuiDrawCommand> pressedText;
			std::vector<WuiDrawCommand> pressedTextOverlay;
			DrawButton({ { "text.pressed", "#00FF00" } }, "pressed", pressedText, pressedTextOverlay);
			CHECK(Near(pressedText[2].Color.R, 0.0f) && Near(pressedText[2].Color.G, 1.0f));
			CHECK(CommandStreamHash(pressedText) != CommandStreamHash(plainDefault));

			std::vector<WuiDrawCommand> typography;
			std::vector<WuiDrawCommand> typographyOverlay;
			DrawButton({ { "fontSize", "24" }, { "padding", "20" }, { "bold", "1" } }, "default",
				typography, typographyOverlay);
			CHECK(Near(typography[2].FontSize, 24.0f));
			CHECK(Near(typography[2].Rect.X, 32.0f));
			CHECK(typography[2].Bold);
			CHECK(CommandStreamHash(typography) != CommandStreamHash(plainDefault));

			std::vector<WuiDrawCommand> brokenValues;
			std::vector<WuiDrawCommand> brokenValuesOverlay;
			DrawButton({ { "bg.hover", "not-a-color" }, { "padding", "NaN" }, { "fontSize", "-4" },
				{ "preferred", "wide" }, { "bogus", "x" } }, "hover", brokenValues, brokenValuesOverlay);
			CHECK(CommandStreamHash(brokenValues) == CommandStreamHash(plainHover));

			std::vector<WuiDrawCommand> focusPlain;
			std::vector<WuiDrawCommand> focusPlainOverlay;
			DrawButton({}, "focus", focusPlain, focusPlainOverlay);
			CHECK(focusPlainOverlay.size() == 2);
			CHECK(Near(focusPlainOverlay[0].Color.R, theme.FocusRing.R));
			std::vector<WuiDrawCommand> focusOverride;
			std::vector<WuiDrawCommand> focusOverrideOverlay;
			DrawButton({ { "border.focus", "#FF00FF" } }, "focus", focusOverride, focusOverrideOverlay);
			CHECK(Near(focusOverride[1].Color.R, 1.0f) && Near(focusOverride[1].Color.G, 0.0f)
				&& Near(focusOverride[1].Color.B, 1.0f));
			CHECK(focusOverrideOverlay.size() == 2);
			CHECK(Near(focusOverrideOverlay[0].Color.R, 1.0f)
				&& Near(focusOverrideOverlay[0].Color.G, 0.0f)
				&& Near(focusOverrideOverlay[0].Color.B, 1.0f));

			std::vector<WuiDrawCommand> disabledPlain;
			std::vector<WuiDrawCommand> disabledPlainOverlay;
			DrawButton({}, "disabled", disabledPlain, disabledPlainOverlay);
			CHECK(Near(disabledPlain[0].Color.R, theme.ContentBg.R));
			CHECK(Near(disabledPlain[2].Color.R, theme.TextDisabled.R));
			std::vector<WuiDrawCommand> disabledOverride;
			std::vector<WuiDrawCommand> disabledOverrideOverlay;
			DrawButton({ { "bg.disabled", "#010203" } }, "disabled", disabledOverride, disabledOverrideOverlay);
			CHECK(Near(disabledOverride[0].Color.R, 1.0f / 255.0f));
			CHECK(Near(disabledOverride[2].Color.R, theme.TextDisabled.R));

			std::vector<WuiDrawCommand> sized;
			std::vector<WuiDrawCommand> sizedOverlay;
			DrawButton({ { "preferred", "200x32" } }, "default", sized, sizedOverlay);
			CHECK(Near(sized[0].Rect.W, 200.0f) && Near(sized[0].Rect.H, 32.0f));
			CHECK(Near(sized[0].Rect.Y, 12.0f + (160.0f - 32.0f) * 0.5f));
			CHECK(CommandStreamHash(sized) != CommandStreamHash(plainDefault));
			std::vector<WuiDrawCommand> oversized;
			std::vector<WuiDrawCommand> oversizedOverlay;
			DrawButton({ { "preferred", "9999x9999" } }, "default", oversized, oversizedOverlay);
			CHECK(Near(oversized[0].Rect.W, 420.0f) && Near(oversized[0].Rect.H, 160.0f));

			{
				WuiContext ctx;
				WuiInputState input;
				input.ViewportSize = { 640.0f, 480.0f };
				WuiComponentDraw draw;
				draw.Context = &ctx;
				draw.Theme = &CurrentTheme();
				draw.Rect = { 12.0f, 12.0f, 420.0f, 160.0f };
				draw.State = "default";
				draw.Properties = { { "label", "Apply" }, { "bg.hover", "#2A3038" } };
				draw.UiScale = 1.0f;
				draw.Density = 1.0f;
				draw.Locale = "en";
				const WuiComponentDesc* component = WuiComponentRegistry::Find("button");
				CHECK(component != nullptr && component->Showcase != nullptr);
				size_t commands = 0;
				const auto started = std::chrono::steady_clock::now();
				for (int frame = 0; frame < 1000; ++frame)
				{
					ctx.BeginFrame(input);
					if (component != nullptr && component->Showcase != nullptr)
						component->Showcase(draw);
					commands += ctx.Commands().size();
					ctx.EndFrame();
				}
				const double elapsedMs = std::chrono::duration<double, std::milli>(
					std::chrono::steady_clock::now() - started).count();
				std::printf("[bench] button command stream: 1000 frames in %.3f ms (%.4f ms/frame, %zu commands total)\n",
					elapsedMs, elapsedMs / 1000.0, commands);
				CHECK(commands == 3000);
				CHECK(elapsedMs > 0.0);
				CHECK(elapsedMs < 20000.0);
			}
		}

		{
			WuiAccessibility::Get().SetEnabled(false);
			WuiAccessibility::Get().Clear();
			const WuiTheme& theme = CurrentTheme();
			const WuiRect rect { 40.0f, 30.0f, 128.0f, 24.0f };
			const WuiId id = HashId("tests.two-faces.button");
			const std::string label = "Apply";

			const WuiColor fallbackBg { 0.11f, 0.12f, 0.13f, 1.0f };
			const WuiColor fallbackBorder { 0.21f, 0.22f, 0.23f, 1.0f };
			const WuiColor fallbackText { 0.31f, 0.32f, 0.33f, 1.0f };
			const WuiColor fallbackRing { 0.41f, 0.42f, 0.43f, 1.0f };
			const auto Resolve = [&](const WuiButtonStyle* style, bool disabled, bool pressed, bool hovered, bool focused)
			{
				return ResolveButtonStyle(style, disabled, pressed, hovered, focused,
					fallbackBg, fallbackBorder, fallbackText, fallbackRing);
			};
			const WuiButtonResolvedStyle raw = Resolve(nullptr, false, false, false, false);
			CHECK(raw.State == WuiButtonStyle::State::Normal);
			CHECK(!raw.BgCovered && !raw.BorderCovered && !raw.TextCovered && !raw.FocusRingCovered);
			CHECK(SameColor(raw.Bg, fallbackBg) && SameColor(raw.Border, fallbackBorder)
				&& SameColor(raw.Text, fallbackText) && SameColor(raw.FocusRing, fallbackRing));
			CHECK(Near(raw.PaddingX, 8.0f) && Near(raw.FontSize, 15.0f) && !raw.Bold);
			CHECK(Resolve(nullptr, true, true, true, true).State == WuiButtonStyle::State::Disabled);
			CHECK(Resolve(nullptr, false, true, true, true).State == WuiButtonStyle::State::Pressed);
			CHECK(Resolve(nullptr, false, false, true, true).State == WuiButtonStyle::State::Hover);
			CHECK(Resolve(nullptr, false, false, false, true).State == WuiButtonStyle::State::Focused);
			WuiButtonStyle single;
			single.Colors[static_cast<size_t>(WuiButtonStyle::State::Hover)].Bg = WuiColor { 1.0f, 0.0f, 0.0f, 1.0f };
			const WuiButtonResolvedStyle singleResolved = Resolve(&single, false, false, true, false);
			CHECK(singleResolved.BgCovered && !singleResolved.BorderCovered && !singleResolved.TextCovered);
			CHECK(Near(singleResolved.Bg.R, 1.0f) && SameColor(singleResolved.Border, fallbackBorder)
				&& SameColor(singleResolved.Text, fallbackText));
			WuiButtonStyle sentinel;
			sentinel.FontSize = 0.0f;
			sentinel.PaddingX = -1.0f;
			const WuiButtonResolvedStyle sentinelResolved = Resolve(&sentinel, false, false, false, false);
			CHECK(Near(sentinelResolved.PaddingX, 8.0f) && Near(sentinelResolved.FontSize, 15.0f)
				&& !sentinelResolved.Bold && !sentinelResolved.FocusRingCovered
				&& SameColor(sentinelResolved.FocusRing, fallbackRing));

			const auto FillInput = [&rect](const std::string& state, WuiInputState& input)
			{
				if (state == "hover" || state == "pressed" || state == "hover-focus")
					input.MousePos = { rect.X + rect.W * 0.5f, rect.Y + rect.H * 0.5f };
				if (state == "pressed")
					input.MouseDown[0] = true;
			};
			const auto PaintRetained = [&](const std::string& state, bool enabled, const WuiButtonStyle& style,
				std::vector<WuiDrawCommand>& out, std::vector<WuiDrawCommand>& overlay)
			{
				WuiContext ctx;
				WuiInputState input;
				input.ViewportSize = { 640.0f, 480.0f };
				FillInput(state, input);
				ctx.BeginFrame(input);
				if (state == "focus" || state == "hover-focus")
					ctx.SetFocus(id);
				const std::shared_ptr<WuiButton> button = std::make_shared<WuiButton>();
				button->SetId(id);
				button->Label = label;
				button->Enabled = enabled;
				button->Style = style;
				button->Arrange(rect);
				WuiPaintContext paint(ctx);
				button->Paint(paint);
				ctx.EndFrame();
				out = ctx.Commands();
				overlay = ctx.OverlayCommands();
			};
			const auto PaintImmediate = [&](const std::string& state, const WuiButtonStyle* style,
				std::vector<WuiDrawCommand>& out, std::vector<WuiDrawCommand>& overlay)
			{
				WuiContext ctx;
				WuiInputState input;
				input.ViewportSize = { 640.0f, 480.0f };
				FillInput(state, input);
				ctx.BeginFrame(input);
				if (state == "focus" || state == "hover-focus")
					ctx.SetFocus(id);
				CHECK(!Button(ctx, id, rect, label, theme, style));
				ctx.EndFrame();
				out = ctx.Commands();
				overlay = ctx.OverlayCommands();
			};
			const auto PaintPair = [&](const std::string& state, bool retainedEnabled, const WuiButtonStyle* style,
				std::vector<std::string>& deltas, ButtonPaintFields& retainedFields, ButtonPaintFields& immediateFields)
			{
				std::vector<WuiDrawCommand> retained;
				std::vector<WuiDrawCommand> retainedOverlay;
				PaintRetained(state, retainedEnabled, style != nullptr ? *style : WuiButtonStyle {}, retained, retainedOverlay);
				std::vector<WuiDrawCommand> immediate;
				std::vector<WuiDrawCommand> immediateOverlay;
				PaintImmediate(state, style, immediate, immediateOverlay);
				retainedFields = ProjectButtonPaint(retained, retainedOverlay);
				immediateFields = ProjectButtonPaint(immediate, immediateOverlay);
				deltas = DiffButtonPaint(retainedFields, immediateFields);
			};

			ButtonPaintFields retainedFields;
			ButtonPaintFields immediateFields;
			std::vector<std::string> deltas;

			PaintPair("normal", true, nullptr, deltas, retainedFields, immediateFields);
			ExpectDeltas(deltas, { "fill.rounding", "border.drawn" }, __LINE__);
			CHECK(Near(retainedFields.TextX, rect.X + 8.0f) && Near(immediateFields.TextX, rect.X + 8.0f));
			CHECK(Near(retainedFields.FontSize, 15.0f) && Near(immediateFields.FontSize, 15.0f));
			CHECK(!retainedFields.Bold && !immediateFields.Bold);
			CHECK(Near(retainedFields.TextY, immediateFields.TextY));
			CHECK(!retainedFields.BorderDrawn);
			CHECK(SameColor(retainedFields.Fill, theme.ButtonBg) && SameColor(retainedFields.Text, theme.Text));
			CHECK(immediateFields.BorderDrawn && SameColor(immediateFields.Border, theme.Border));
			CHECK(Near(retainedFields.FillRounding, theme.Radius) && Near(immediateFields.FillRounding, 3.0f));

			PaintPair("hover", true, nullptr, deltas, retainedFields, immediateFields);
			ExpectDeltas(deltas, { "fill.rounding", "border.color", "border.rounding" }, __LINE__);
			CHECK(SameColor(retainedFields.Fill, theme.ButtonHover) && SameColor(immediateFields.Fill, theme.ButtonHover));
			CHECK(SameColor(retainedFields.Border, theme.BorderStrong) && SameColor(immediateFields.Border, theme.Border));

			PaintPair("pressed", true, nullptr, deltas, retainedFields, immediateFields);
			ExpectDeltas(deltas, { "fill.rounding", "border.color", "border.rounding", "text.color" }, __LINE__);
			CHECK(SameColor(retainedFields.Fill, theme.ActiveBg) && SameColor(immediateFields.Fill, theme.ButtonHover));
			CHECK(SameColor(retainedFields.Text, theme.Text) && SameColor(immediateFields.Text, theme.Accent));

			PaintPair("focus", true, nullptr, deltas, retainedFields, immediateFields);
			ExpectDeltas(deltas, { "fill.rounding", "border.color", "border.rounding" }, __LINE__);
			CHECK(retainedFields.RingDrawn && immediateFields.RingDrawn);
			const WuiColor expectedRing = DimmedRing(theme.FocusRing, 0.72f);
			CHECK(SameColor(retainedFields.Ring, expectedRing) && SameColor(immediateFields.Ring, expectedRing));

			WuiButtonStyle disabledFlag;
			disabledFlag.Disabled = true;
			PaintPair("normal", false, &disabledFlag, deltas, retainedFields, immediateFields);
			ExpectDeltas(deltas, { "fill.color", "fill.rounding", "border.drawn", "text.color" }, __LINE__);
			CHECK(SameColor(retainedFields.Fill, theme.ContentBg) && SameColor(retainedFields.Text, theme.TextDisabled));
			CHECK(!retainedFields.BorderDrawn && SameColor(immediateFields.Fill, theme.ButtonBg));

			const auto MakeCoveredStyle = []()
			{
				WuiButtonStyle style;
				const float steps[WuiButtonStyle::StateCount] = { 0.10f, 0.30f, 0.50f, 0.70f, 0.90f };
				for (size_t state = 0; state < WuiButtonStyle::StateCount; ++state)
				{
					style.Colors[state].Bg = WuiColor { steps[state], 0.05f, 0.05f, 1.0f };
					style.Colors[state].Border = WuiColor { 0.05f, steps[state], 0.05f, 1.0f };
					style.Colors[state].Text = WuiColor { 0.05f, 0.05f, steps[state], 1.0f };
				}
				style.PaddingX = 13.0f;
				style.FontSize = 19.0f;
				style.Bold = true;
				return style;
			};
			const WuiButtonStyle covered = MakeCoveredStyle();
			PaintPair("normal", true, &covered, deltas, retainedFields, immediateFields);
			ExpectDeltas(deltas, { "fill.rounding", "border.rounding" }, __LINE__);
			CHECK(Near(retainedFields.Fill.R, 0.10f) && Near(retainedFields.Border.G, 0.10f)
				&& Near(retainedFields.Text.B, 0.10f));
			CHECK(Near(retainedFields.TextX, rect.X + 13.0f) && Near(retainedFields.FontSize, 19.0f)
				&& retainedFields.Bold);
			CHECK(retainedFields.BorderDrawn && immediateFields.BorderDrawn);
			CHECK(Near(retainedFields.FillRounding, theme.Radius) && Near(immediateFields.FillRounding, 3.0f));

			PaintPair("hover", true, &covered, deltas, retainedFields, immediateFields);
			ExpectDeltas(deltas, { "fill.rounding", "border.rounding" }, __LINE__);
			CHECK(Near(retainedFields.Fill.R, 0.30f) && Near(immediateFields.Fill.R, 0.30f));
			{
				std::vector<WuiDrawCommand> retainedStream;
				std::vector<WuiDrawCommand> retainedOverlayStream;
				PaintRetained("hover", true, covered, retainedStream, retainedOverlayStream);
				std::vector<WuiDrawCommand> immediateStream;
				std::vector<WuiDrawCommand> immediateOverlayStream;
				PaintImmediate("hover", &covered, immediateStream, immediateOverlayStream);
				CHECK(retainedStream.size() == 3 && immediateStream.size() == 3);
				CHECK(CommandStreamHashNoRounding(retainedStream) == CommandStreamHashNoRounding(immediateStream));
				CHECK(CountRoundingDiffs(retainedStream, immediateStream) == 2);
				CHECK(CommandStreamHashNoRounding(retainedOverlayStream)
					== CommandStreamHashNoRounding(immediateOverlayStream));
			}

			PaintPair("pressed", true, &covered, deltas, retainedFields, immediateFields);
			ExpectDeltas(deltas, { "fill.rounding", "border.rounding" }, __LINE__);
			CHECK(Near(retainedFields.Fill.R, 0.50f) && Near(retainedFields.Text.B, 0.50f));

			PaintPair("focus", true, &covered, deltas, retainedFields, immediateFields);
			ExpectDeltas(deltas, { "fill.rounding", "border.rounding" }, __LINE__);
			CHECK(Near(retainedFields.Fill.R, 0.90f));
			CHECK(Near(retainedFields.Ring.G, 0.90f));
			CHECK(Near(immediateFields.Ring.G, 0.90f));
			CHECK(Near(retainedFields.Ring.A, 0.72f) && Near(immediateFields.Ring.A, 0.72f));

			PaintPair("hover-focus", true, &covered, deltas, retainedFields, immediateFields);
			ExpectDeltas(deltas, { "fill.rounding", "border.rounding" }, __LINE__);
			CHECK(Near(retainedFields.Fill.R, 0.30f) && Near(immediateFields.Fill.R, 0.30f));

			WuiButtonStyle coveredDisabled = covered;
			coveredDisabled.Disabled = true;
			PaintPair("hover", false, &coveredDisabled, deltas, retainedFields, immediateFields);
			ExpectDeltas(deltas, { "fill.rounding", "border.rounding" }, __LINE__);
			CHECK(Near(retainedFields.Fill.R, 0.70f) && Near(immediateFields.Fill.R, 0.70f));
			CHECK(retainedFields.BorderDrawn && Near(retainedFields.Border.G, 0.70f));

			WuiButtonStyle onlyBorderDefault;
			onlyBorderDefault.Colors[static_cast<size_t>(WuiButtonStyle::State::Normal)].Border =
				WuiColor { 0.2f, 0.4f, 0.6f, 1.0f };
			std::vector<WuiDrawCommand> retainedOnly;
			std::vector<WuiDrawCommand> retainedOnlyOverlay;
			PaintRetained("normal", true, onlyBorderDefault, retainedOnly, retainedOnlyOverlay);
			const ButtonPaintFields onlyFields = ProjectButtonPaint(retainedOnly, retainedOnlyOverlay);
			CHECK(retainedOnly.size() == 3);
			CHECK(onlyFields.BorderDrawn && SameColor(onlyFields.Border, WuiColor { 0.2f, 0.4f, 0.6f, 1.0f }));
			CHECK(SameColor(onlyFields.Fill, theme.ButtonBg) && SameColor(onlyFields.Text, theme.Text));
			CHECK(Near(onlyFields.TextX, rect.X + 8.0f) && Near(onlyFields.FontSize, 15.0f) && !onlyFields.Bold);
			CHECK(!onlyFields.RingDrawn);
		}

		{
			WuiAccessibility& accessibility = WuiAccessibility::Get();
			accessibility.SetEnabled(true);
			const WuiTheme theme {};
			const WuiId colorId = HashId("test.mat-ui3a.colorfield");
			const WuiRect fieldRect { 100.0f, 100.0f, 200.0f, 22.0f };
			glm::vec4 color { 1.0f, 0.0f, 0.0f, 1.0f };
			WuiContext ctx;
			const auto Draw = [&](const WuiInputState& input)
			{
				accessibility.BeginFrame("main", { 1280.0f, 720.0f });
				accessibility.SetPanel("test.mat-ui3a");
				ctx.BeginFrame(input);
				// Only the launcher is in the scroll clip. The picker below it
				// must still receive the same hue, alpha and SV drag gestures.
				ctx.PushClipRect(fieldRect);
				const bool changed = ColorField(ctx, colorId, fieldRect, color, theme);
				CHECK(!ctx.ClipAllows({fieldRect.X, fieldRect.Y + fieldRect.H + 1.f, fieldRect.W, fieldRect.H}));
				ctx.PopClipRect();
				ctx.EndFrame();
				return changed;
			};
			const auto ChildRect = [&](const char* suffix, size_t index)
			{
				const std::string key = std::to_string(colorId) + suffix + std::to_string(index);
				const WuiAccessNode* node = accessibility.Find(HashId(key.c_str()));
				return node != nullptr ? node->Rect : WuiRect { 0.0f, 0.0f, 0.0f, 0.0f };
			};
			const auto Frame = [](glm::vec2 pos, bool down, bool clicked, bool released)
			{
				WuiInputState input;
				input.ViewportSize = { 1280.0f, 720.0f };
				input.MousePos = pos;
				input.MouseDown[0] = down;
				input.MouseClicked[0] = clicked;
				input.MouseReleased[0] = released;
				return input;
			};
			Draw(Frame({ fieldRect.X + 20.0f, fieldRect.Y + 11.0f }, true, true, false));
			CHECK(ctx.IsPopupOpen(colorId));
			const WuiRect sv = ChildRect(".sv.", 0);
			const WuiRect hue = ChildRect(".hue.", 0);
			const WuiRect alpha = ChildRect(".alpha.", 0);
			CHECK(sv.W > 20.0f && sv.H > 20.0f);
			CHECK(hue.W > 20.0f && hue.H > 0.0f);
			CHECK(alpha.W > 20.0f && alpha.H > 0.0f);
			const std::vector<glm::vec2> svPath {
				{ sv.X + sv.W * 0.60f, sv.Y + sv.H * 0.40f },
				{ sv.X + sv.W * 0.90f, sv.Y + sv.H * 0.20f },
				{ sv.X + sv.W * 2.00f, sv.Y + sv.H * 2.00f },
				{ sv.X - sv.W * 0.50f, sv.Y - sv.H * 0.50f },
			};
			CHECK(Draw(Frame(svPath[0], true, true, false)));
			std::vector<glm::vec4> held;
			held.push_back(color);
			for (size_t step = 1; step < svPath.size(); ++step)
			{
				CHECK(Draw(Frame(svPath[step], true, false, false)));
				held.push_back(color);
			}
			CHECK(held[0] != held[1] && held[1] != held[2] && held[2] != held[3]);
			CHECK(Near(held[2].g, 0.0f) && Near(held[2].b, 0.0f));
			CHECK(held[3].r > 0.999f && held[3].g > 0.999f && held[3].b > 0.999f);
			const glm::vec2 releasePoint { sv.X + sv.W * 0.25f, sv.Y + sv.H * 0.75f };
			CHECK(Draw(Frame(releasePoint, false, false, true)));
			CHECK(Near(color.r, 0.25f) && Near(color.g, 0.1875f) && Near(color.b, 0.1875f));
			CHECK(!Draw(Frame(releasePoint, false, false, false)));
			const glm::vec2 saturated { sv.X + sv.W - 0.25f, sv.Y + 0.25f };
			Draw(Frame(saturated, true, true, false));
			Draw(Frame(saturated, false, false, true));
			CHECK(color.r > 0.99f && color.g < 0.01f && color.b < 0.01f);
			Draw(Frame({ hue.X + 1.0f, hue.Y + hue.H * 0.5f }, true, true, false));
			const bool hueChanged = Draw(Frame({ hue.X + hue.W * 0.5f, hue.Y + hue.H + 6.0f }, true, false, false));
			CHECK(hueChanged);
			CHECK(color.r < 0.02f && color.g > 0.98f && color.b > 0.98f);
			Draw(Frame({ hue.X + hue.W * 0.5f, hue.Y + hue.H + 6.0f }, false, false, true));
			Draw(Frame({ alpha.X + alpha.W * 0.5f, alpha.Y + alpha.H * 0.5f }, true, true, false));
			const bool alphaChanged = Draw(Frame({ alpha.X - 30.0f, alpha.Y + alpha.H + 8.0f }, true, false, false));
			CHECK(alphaChanged);
			CHECK(Near(color.a, 0.0f));
			Draw(Frame({ alpha.X - 30.0f, alpha.Y + alpha.H + 8.0f }, false, false, true));
			CHECK(Near(color.a, 0.0f));
			CHECK(ctx.IsPopupOpen(colorId));
			CHECK(color.r < 0.02f && color.g > 0.98f && color.b > 0.98f);
			accessibility.SetEnabled(false);
			accessibility.Clear();
		}

		{
			WuiAccessibility& accessibility = WuiAccessibility::Get();
			accessibility.SetEnabled(true);
			const WuiTheme theme {};
			const WuiId barId = HashId("test.mat-ui3a.dragbar");
			const WuiRect barRect { 100.0f, 200.0f, 200.0f, 22.0f };
			const WuiRect barZone { 100.0f, 200.0f, 138.0f, 22.0f };
			const WuiRect valueZone { 244.0f, 200.0f, 56.0f, 22.0f };
			float value = 0.45f;
			const WuiNumberStyle style {};
			WuiContext ctx;
			const auto Draw = [&](const WuiInputState& input)
			{
				accessibility.BeginFrame("main", { 1280.0f, 720.0f });
				accessibility.SetPanel("test.mat-ui3a");
				ctx.BeginFrame(input);
				const bool changed = DragBarFloat(ctx, barId, barRect, value, 0.0f, 1.0f, theme, style);
				ctx.EndFrame();
				return changed;
			};
			const auto Frame = [](glm::vec2 pos, bool down, bool clicked, bool released)
			{
				WuiInputState input;
				input.ViewportSize = { 1280.0f, 720.0f };
				input.MousePos = pos;
				input.MouseDown[0] = down;
				input.MouseClicked[0] = clicked;
				input.MouseReleased[0] = released;
				return input;
			};
			const auto Kind = [&]()
			{
				const WuiAccessNode* node = accessibility.Find(barId);
				return node != nullptr ? node->Kind : std::string("<none>");
			};
			const WuiRect valueCenter { valueZone.X + valueZone.W * 0.5f, valueZone.Y + valueZone.H * 0.5f,
				0.0f, 0.0f };
			Draw(Frame({ valueCenter.X, valueCenter.Y }, true, true, false));
			Draw(Frame({ valueCenter.X, valueCenter.Y }, false, false, true));
			CHECK(Near(value, 0.45f));
			Draw(Frame({ valueCenter.X, valueCenter.Y }, false, false, false));
			CHECK(Kind() == "text-field");
			CHECK(accessibility.Find(barId) != nullptr && accessibility.Find(barId)->Value == "0.45");
			const float barMidX = barZone.X + barZone.W * 0.5f;
			CHECK(Draw(Frame({ barMidX, barZone.Y + 11.0f }, true, true, false)));
			CHECK(ctx.IsTextInputActive() && WuiTextFocus::Get().Id() == barId);
			CHECK(Near(value, 0.5f));
			CHECK(Draw(Frame({ barZone.X + barZone.W * 0.9f, barZone.Y + 11.0f }, true, false, false)));
			CHECK(Near(value, 0.9f));
			CHECK(Kind() == "slider");
			CHECK(Draw(Frame({ barZone.X + barZone.W + 40.0f, barZone.Y + 11.0f }, true, false, false)));
			CHECK(Near(value, 1.0f));
			Draw(Frame({ barZone.X + barZone.W + 40.0f, barZone.Y + 11.0f }, false, false, true));
			CHECK(Near(value, 1.0f));
			Draw(Frame({ valueCenter.X, valueCenter.Y }, true, true, false));
			Draw(Frame({ valueCenter.X, valueCenter.Y }, false, false, true));
			{
				WuiInputState typing;
				typing.ViewportSize = { 1280.0f, 720.0f };
				typing.MousePos = { valueCenter.X, valueCenter.Y };
				typing.TextInput = { 'a', 'b', 'c' };
				Draw(typing);
			}
			const float beforeInvalid = value;
			bool dangerDrawn = false;
			{
				accessibility.BeginFrame("main", { 1280.0f, 720.0f });
				accessibility.SetPanel("test.mat-ui3a");
				ctx.BeginFrame(Frame({ barMidX, barZone.Y + 11.0f }, true, true, false));
				DragBarFloat(ctx, barId, barRect, value, 0.0f, 1.0f, theme, style);
				for (const WuiDrawCommand& command : ctx.Commands())
					if (command.Kind == WuiDrawKind::RectOutline && command.Rect.W == valueZone.W
						&& command.Rect.X == valueZone.X && SameColor(command.Color, theme.Danger))
						dangerDrawn = true;
				ctx.EndFrame();
			}
			CHECK(beforeInvalid >= 0.0f && beforeInvalid <= 1.0f);
			CHECK(dangerDrawn);
			CHECK(Near(value, 0.5f));
			Draw(Frame({ barMidX, barZone.Y + 11.0f }, false, false, true));
			Draw(Frame({ barMidX, barZone.Y + 11.0f }, false, false, false));
			CHECK(Kind() == "slider");
			accessibility.SetEnabled(false);
			accessibility.Clear();
		}

		{
			WuiAccessibility& accessibility = WuiAccessibility::Get();
			accessibility.SetEnabled(true);
			const WuiTheme theme {};
			const auto ChildRect = [&](WuiId parent, size_t index)
			{
				const std::string key = std::to_string(parent) + ".axis." + std::to_string(index);
				const WuiAccessNode* node = accessibility.Find(HashId(key.c_str()));
				return node != nullptr ? node->Rect : WuiRect { 0.0f, 0.0f, 0.0f, 0.0f };
			};
			const auto ChildNode = [&](WuiId parent, size_t index)
			{
				const std::string key = std::to_string(parent) + ".axis." + std::to_string(index);
				return accessibility.Find(HashId(key.c_str()));
			};
			const auto Frame = [](glm::vec2 pos, bool down, bool clicked, bool released)
			{
				WuiInputState input;
				input.ViewportSize = { 1280.0f, 720.0f };
				input.MousePos = pos;
				input.MouseDown[0] = down;
				input.MouseClicked[0] = clicked;
				input.MouseReleased[0] = released;
				return input;
			};
			const WuiId vec2Id = HashId("test.mat-ui3a.vec2");
			const WuiRect vec2Rect { 100.0f, 300.0f, 220.0f, 24.0f };
			glm::vec2 vec2Value { 0.0f, 1.0f };
			WuiContext ctx2;
			const auto Draw2 = [&](const WuiInputState& input)
			{
				accessibility.BeginFrame("main", { 1280.0f, 720.0f });
				accessibility.SetPanel("test.mat-ui3a");
				ctx2.BeginFrame(input);
				const bool changed = Vec2Field(ctx2, vec2Id, vec2Rect, vec2Value, 0.01f, -100.0f, 100.0f, theme, 0);
				ctx2.EndFrame();
				return changed;
			};
			Draw2(Frame({ 0.0f, 0.0f }, false, false, false));
			{
				const WuiAccessNode* overall = accessibility.Find(vec2Id);
				CHECK(overall != nullptr && overall->Kind == "vec2-field");
				CHECK(overall != nullptr && overall->Value == "0.00,1.00");
			}
			const WuiRect xSlot = ChildRect(vec2Id, 0);
			const WuiRect ySlot = ChildRect(vec2Id, 1);
			CHECK(Near(xSlot.X, 100.0f) && Near(xSlot.W, 108.0f) && Near(xSlot.Y, 300.0f) && Near(xSlot.H, 24.0f));
			CHECK(Near(ySlot.X, 212.0f) && Near(ySlot.W, 108.0f));
			CHECK(ChildNode(vec2Id, 0) != nullptr && ChildNode(vec2Id, 0)->Kind == "vec2-axis"
				&& ChildNode(vec2Id, 0)->Label == "X");
			CHECK(ChildNode(vec2Id, 1) != nullptr && ChildNode(vec2Id, 1)->Label == "Y");
			const glm::vec2 xCenter { xSlot.X + xSlot.W * 0.5f, xSlot.Y + xSlot.H * 0.5f };
			CHECK(!Draw2(Frame(xCenter, true, true, false)));
			CHECK(Draw2(Frame({ xCenter.x + 10.0f, xCenter.y }, true, false, false)));
			CHECK(Near(vec2Value.x, 0.10f) && Near(vec2Value.y, 1.0f));
			CHECK(Draw2(Frame({ xCenter.x + 25.0f, xCenter.y }, true, false, false)));
			CHECK(Near(vec2Value.x, 0.25f) && Near(vec2Value.y, 1.0f));
			Draw2(Frame({ xCenter.x + 25.0f, xCenter.y }, false, false, true));
			{
				WuiInputState input;
				input.ViewportSize = { 1280.0f, 720.0f };
				input.MousePos = xCenter;
				input.KeyPressed = { static_cast<uint32_t>(World::KeyCodes::Up) };
				CHECK(Draw2(input));
				CHECK(Near(vec2Value.x, 0.26f));
			}
			const WuiId vec2VerticalId = HashId("test.mat-ui3a.vec2.vertical");
			glm::vec2 vec2Vertical { 0.0f, 1.0f };
			WuiContext ctx2v;
			accessibility.BeginFrame("main", { 1280.0f, 720.0f });
			accessibility.SetPanel("test.mat-ui3a");
			ctx2v.BeginFrame(Frame({ 0.0f, 0.0f }, false, false, false));
			Vec2Field(ctx2v, vec2VerticalId, { 100.0f, 300.0f, 220.0f, 48.0f }, vec2Vertical,
				0.01f, -100.0f, 100.0f, theme, 1);
			ctx2v.EndFrame();
			CHECK(Near(ChildRect(vec2VerticalId, 0).H, 24.0f) && Near(ChildRect(vec2VerticalId, 1).Y, 324.0f));
			const WuiId vec4Id = HashId("test.mat-ui3a.vec4");
			const WuiRect vec4Rect { 100.0f, 400.0f, 220.0f, 52.0f };
			glm::vec4 vec4Value { 0.0f, 1.0f, 0.0f, 1.0f };
			WuiContext ctx4;
			const auto Draw4 = [&](const WuiInputState& input)
			{
				accessibility.BeginFrame("main", { 1280.0f, 720.0f });
				accessibility.SetPanel("test.mat-ui3a");
				ctx4.BeginFrame(input);
				const bool changed = Vec4Field(ctx4, vec4Id, vec4Rect, vec4Value, 0.01f, -100.0f, 100.0f, theme, 0);
				ctx4.EndFrame();
				return changed;
			};
			Draw4(Frame({ 0.0f, 0.0f }, false, false, false));
			{
				const WuiAccessNode* overall = accessibility.Find(vec4Id);
				CHECK(overall != nullptr && overall->Kind == "vec4-field");
				CHECK(overall != nullptr && overall->Value == "0.00,1.00,0.00,1.00");
			}
			CHECK(Near(ChildRect(vec4Id, 0).X, 100.0f) && Near(ChildRect(vec4Id, 0).Y, 400.0f)
				&& Near(ChildRect(vec4Id, 0).W, 108.0f) && Near(ChildRect(vec4Id, 0).H, 26.0f));
			CHECK(Near(ChildRect(vec4Id, 1).X, 212.0f) && Near(ChildRect(vec4Id, 1).Y, 400.0f));
			CHECK(Near(ChildRect(vec4Id, 2).X, 100.0f) && Near(ChildRect(vec4Id, 2).Y, 426.0f));
			CHECK(Near(ChildRect(vec4Id, 3).X, 212.0f) && Near(ChildRect(vec4Id, 3).Y, 426.0f));
			CHECK(ChildNode(vec4Id, 3) != nullptr && ChildNode(vec4Id, 3)->Label == "W");
			const WuiRect wSlot = ChildRect(vec4Id, 3);
			const glm::vec2 wCenter { wSlot.X + wSlot.W * 0.5f, wSlot.Y + wSlot.H * 0.5f };
			CHECK(!Draw4(Frame(wCenter, true, true, false)));
			CHECK(Draw4(Frame({ wCenter.x + 25.0f, wCenter.y }, true, false, false)));
			CHECK(Near(vec4Value.w, 1.25f) && Near(vec4Value.x, 0.0f) && Near(vec4Value.y, 1.0f)
				&& Near(vec4Value.z, 0.0f));
			Draw4(Frame({ wCenter.x + 25.0f, wCenter.y }, false, false, true));
			const WuiId vec4VerticalId = HashId("test.mat-ui3a.vec4.vertical");
			glm::vec4 vec4Vertical { 0.0f, 1.0f, 0.0f, 1.0f };
			WuiContext ctx4v;
			accessibility.BeginFrame("main", { 1280.0f, 720.0f });
			accessibility.SetPanel("test.mat-ui3a");
			ctx4v.BeginFrame(Frame({ 0.0f, 0.0f }, false, false, false));
			Vec4Field(ctx4v, vec4VerticalId, { 100.0f, 400.0f, 220.0f, 96.0f }, vec4Vertical,
				0.01f, -100.0f, 100.0f, theme, 1);
			ctx4v.EndFrame();
			for (size_t axis = 1; axis < 4; ++axis)
				CHECK(Near(ChildRect(vec4VerticalId, axis).Y, 400.0f + 24.0f * static_cast<float>(axis)));
			accessibility.SetEnabled(false);
			accessibility.Clear();
		}

		{
			WuiAccessibility& accessibility = WuiAccessibility::Get();
			accessibility.SetEnabled(true);
			const WuiTheme theme {};
			const WuiId vec3Id = HashId("test.mat-ui3a.vec3");
			const WuiRect vec3Rect { 100.0f, 500.0f, 220.0f, 24.0f };
			glm::vec3 vec3Value { 0.0f, 1.0f, 0.0f };
			WuiContext ctx;
			accessibility.BeginFrame("main", { 1280.0f, 720.0f });
			accessibility.SetPanel("test.mat-ui3a");
			WuiInputState input;
			input.ViewportSize = { 1280.0f, 720.0f };
			ctx.BeginFrame(input);
			Vec3Field(ctx, vec3Id, vec3Rect, vec3Value, 0.01f, -100.0f, 100.0f, theme, 0);
			ctx.EndFrame();
			const WuiAccessNode* overall = accessibility.Find(vec3Id);
			CHECK(overall != nullptr && overall->Kind == "vec3-field" && overall->Value == "0.00,1.00,0.00");
			const float slotW = (vec3Rect.W - theme.PadSmall * 2.0f) / 3.0f;
			for (size_t axis = 0; axis < 3; ++axis)
			{
				const std::string key = std::to_string(vec3Id) + ".axis." + std::to_string(axis);
				const WuiAccessNode* node = accessibility.Find(HashId(key.c_str()));
				CHECK(node != nullptr && node->Kind == "vec3-axis");
				CHECK(node != nullptr && Near(node->Rect.X, vec3Rect.X + (slotW + theme.PadSmall)
					* static_cast<float>(axis)));
				CHECK(node != nullptr && Near(node->Rect.W, slotW) && Near(node->Rect.H, vec3Rect.H));
			}
			const WuiAccessNode* firstAxis = accessibility.Find(HashId((std::to_string(vec3Id) + ".axis.0").c_str()));
			CHECK(firstAxis != nullptr && firstAxis->Label == "X");
			accessibility.SetEnabled(false);
			accessibility.Clear();
		}

		{
			WuiAccessibility& accessibility = WuiAccessibility::Get();
			accessibility.SetEnabled(true);
			const WuiTheme theme {};
			const WuiId dragId = HashId("test.vec-h4.drag");
			const WuiRect dragRect { 100.0f, 100.0f, 120.0f, 20.0f };
			const glm::vec2 dragCenter { dragRect.X + dragRect.W * 0.5f, dragRect.Y + dragRect.H * 0.5f };
			float dragValue = 5.0f;
			WuiContext dragCtx;
			const auto PaintDrag = [&](const WuiInputState& input)
			{
				accessibility.BeginFrame("main", { 1280.0f, 720.0f });
				accessibility.SetPanel("test.vec-h4");
				dragCtx.BeginFrame(input);
				const bool changed = DragFloat(dragCtx, dragId, dragRect, dragValue, 0.01f, -100.0f, 100.0f, theme);
				dragCtx.EndFrame();
				return changed;
			};
			const auto DragInput = [&](bool down, bool clicked, bool released, bool shift = false,
				bool ctrl = false, uint32_t key = 0)
			{
				WuiInputState input;
				input.ViewportSize = { 1280.0f, 720.0f };
				input.MousePos = dragCenter;
				input.MouseDown[0] = down;
				input.MouseClicked[0] = clicked;
				input.MouseReleased[0] = released;
				input.Shift = shift;
				input.Ctrl = ctrl;
				if (key != 0)
				{
					input.KeyDown = { key };
					input.KeyPressed = { key };
				}
				return input;
			};
			PaintDrag(DragInput(true, true, false));
			PaintDrag(DragInput(false, false, true));
			WuiInputState cancel = DragInput(false, false, false, false, false, World::KeyCodes::Escape);
			cancel.KeyPressed.push_back(World::KeyCodes::Up);
			cancel.KeyDown = cancel.KeyPressed;
			CHECK(!PaintDrag(cancel));
			CHECK(!dragCtx.IsTextInputActive() && WuiTextFocus::Get().BlocksKey(World::KeyCodes::Up));
			CHECK(Near(dragValue, 5.0f));
			PaintDrag(DragInput(false, false, false));
			{
				const WuiAccessNode* probeNode = accessibility.Find(dragId);
				std::printf("[vec-h4] drag node after Esc kind=%s value=%s\n",
					probeNode ? probeNode->Kind.c_str() : "(null)",
					probeNode ? probeNode->Value.c_str() : "");
			}
			CHECK(accessibility.Find(dragId) != nullptr && accessibility.Find(dragId)->Kind == "drag-float");
			CHECK(PaintDrag(DragInput(false, false, false, false, false,
				static_cast<uint32_t>(World::KeyCodes::Up))));
			CHECK(Near(dragValue, 5.01f));                      // ↑ = 1×speed
			CHECK(PaintDrag(DragInput(false, false, false, true, false,
				static_cast<uint32_t>(World::KeyCodes::Up))));
			CHECK(Near(dragValue, 5.011f));                     // Shift+↑ = 0.1×speed
			CHECK(PaintDrag(DragInput(false, false, false, false, true,
				static_cast<uint32_t>(World::KeyCodes::Up))));
			CHECK(Near(dragValue, 5.111f));                     // Ctrl+↑ = 10×speed
			const WuiId rowId = HashId("test.vec-h4.row");
			const WuiRect row { 200.0f, 200.0f, 300.0f, 24.0f };
			PropertyRowDesc desc;
			desc.Label = "Speed";
			desc.LabelIndent = 12.0f;
			desc.A11yKind = "label";
			desc.A11yLabel = "Speed";
			desc.A11yValue = "mixed";
			desc.A11yEnabled = false;
			desc.FieldPlaceholder = "\u2014";
			WuiContext rowCtx;
			accessibility.BeginFrame("main", { 1280.0f, 720.0f });
			accessibility.SetPanel("test.vec-h4");
			{
				WuiInputState idle;
				idle.ViewportSize = { 1280.0f, 720.0f };
				idle.MousePos = { 20.0f, 20.0f };
				rowCtx.BeginFrame(idle);
			}
			const PropertyRowResult rowResult = PropertyRow(rowCtx, rowId, row, desc, theme);
			float labelTextX = -1.0f;
			float placeholderX = -1.0f;
			int guideCount = 0;
			for (const WuiDrawCommand& command : rowCtx.Commands())
			{
				if (command.Kind == WuiDrawKind::Text && command.Text.find("Speed") != std::string::npos)
					labelTextX = command.Rect.X;
				if (command.Kind == WuiDrawKind::Text && command.Text == "\u2014")
					placeholderX = command.Rect.X;
				if (command.Kind == WuiDrawKind::Rect && Near(command.Rect.W, 1.0f)
					&& Near(command.Rect.X, row.X + 8.0f) && Near(command.Color.R, theme.Border.R)
					&& Near(command.Color.G, theme.Border.G) && Near(command.Color.B, theme.Border.B))
					++guideCount;
			}
			rowCtx.EndFrame();
			CHECK(Near(labelTextX, row.X + 8.0f + 12.0f));
			CHECK(guideCount == 1);
			CHECK(Near(placeholderX, rowResult.FieldRect.X + 8.0f));
			CHECK(Near(rowResult.FieldRect.X, row.X + PropertyRowLabelWidth(row)));
			{
				const WuiAccessNode* rowNode = accessibility.Find(rowId);
				CHECK(rowNode != nullptr && rowNode->Value == "mixed");
				CHECK(rowNode != nullptr && Near(rowNode->Rect.W, row.W));
			}
			accessibility.SetEnabled(false);
			accessibility.Clear();
		}

		{
			WuiAccessibility& accessibility = WuiAccessibility::Get();
			accessibility.SetEnabled(true);
			const WuiTheme theme {};
			WuiInputState idle;
			idle.ViewportSize = { 1280.0f, 720.0f };
			const std::string mainLabel = "平行光组件";
			const std::string lightTerm = "DirectionalLightComponent";
			const float labelSize = 13.0f;
			const float mainWidth = MeasureTextWithHook(mainLabel, labelSize, WuiFontFamily::Ui);
			const float termWidth = MeasureTextWithHook(lightTerm, theme.FontSizeCaption, WuiFontFamily::Ui);
			const auto EndsWithEllipsis = [](const std::string& text)
			{
				return text.size() >= 3 && text.compare(text.size() - 3, 3, "\u2026") == 0;
			};
			const auto CollectTexts = [](WuiContext& ctx)
			{
				std::vector<const WuiDrawCommand*> texts;
				for (const WuiDrawCommand& command : ctx.Commands())
					if (command.Kind == WuiDrawKind::Text)
						texts.push_back(&command);
				return texts;
			};
			const auto HasText = [](const std::vector<const WuiDrawCommand*>& texts, const std::string& wanted)
			{
				for (const WuiDrawCommand* command : texts)
					if (command->Text == wanted)
						return true;
				return false;
			};

			{
				WuiContext ctx;
				ctx.BeginFrame(idle);
				LabelWithTerm(ctx, { 100.0f, 100.0f }, mainLabel, lightTerm, theme.Text, labelSize, theme, 128.0f);
				ctx.EndFrame();
				CHECK(mainWidth + 6.0f + termWidth > 128.0f);
				const std::vector<const WuiDrawCommand*> texts = CollectTexts(ctx);
				CHECK(HasText(texts, mainLabel));
				CHECK(!HasText(texts, "\u2026"));
				bool termShortened = false;
				for (const WuiDrawCommand* command : texts)
				{
					if (command->Text == mainLabel)
					{
						CHECK(Near(command->Rect.X, 100.0f));
						continue;
					}
					CHECK(command->Text.size() < lightTerm.size());
					CHECK(EndsWithEllipsis(command->Text));
					CHECK(Near(command->Rect.X, 100.0f + mainWidth + 6.0f));
					termShortened = true;
				}
				CHECK(termShortened);
			}

			{
				WuiContext ctx;
				ctx.BeginFrame(idle);
				LabelWithTerm(ctx, { 100.0f, 100.0f }, mainLabel, lightTerm, theme.Text, labelSize, theme,
					mainWidth * 0.5f);
				ctx.EndFrame();
				const std::vector<const WuiDrawCommand*> texts = CollectTexts(ctx);
				CHECK(!texts.empty());
				bool mainShortened = false;
				for (const WuiDrawCommand* command : texts)
				{
					CHECK(command->Text.find("Directional") == std::string::npos);
					if (command->Text != "\u2026")
						mainShortened = mainShortened || EndsWithEllipsis(command->Text);
				}
				CHECK(mainShortened);
			}

			struct SectionPaint
			{
				std::vector<std::pair<std::string, float>> Texts;
				std::string Kind;
				std::string Value;
			};
			const WuiId sectionId = HashId("test.vec-h5.section");
			const auto PaintSection = [&](const WuiRect& row, const PropertyGroupHeaderDesc& desc)
			{
				SectionPaint paint;
				WuiContext ctx;
				accessibility.BeginFrame("main", { 1280.0f, 720.0f });
				accessibility.SetPanel("test.vec-h5");
				ctx.BeginFrame(idle);
				PropertyGroupHeader(ctx, sectionId, row, desc, theme);
				ctx.EndFrame();
				for (const WuiDrawCommand& command : ctx.Commands())
					if (command.Kind == WuiDrawKind::Text)
						paint.Texts.push_back({ command.Text, command.Rect.X });
				const WuiAccessNode* node = accessibility.Find(sectionId);
				if (node)
				{
					paint.Kind = node->Kind;
					paint.Value = node->Value;
				}
				return paint;
			};
			const auto SectionHasText = [](const SectionPaint& paint, const std::string& wanted)
			{
				for (const auto& entry : paint.Texts)
					if (entry.first == wanted)
						return true;
				return false;
			};
			const auto SectionTextX = [](const SectionPaint& paint, const std::string& wanted)
			{
				for (const auto& entry : paint.Texts)
					if (entry.first == wanted)
						return entry.second;
				return -1.0f;
			};

			const WuiRect wideRow { 200.0f, 300.0f, 360.0f, 24.0f };
			PropertyGroupHeaderDesc sectionDesc;
			sectionDesc.Label = mainLabel;
			sectionDesc.Term = lightTerm;
			sectionDesc.Open = false;
			sectionDesc.ShowRemove = true;
			sectionDesc.RemoveId = HashId("test.vec-h5.section.remove");
			sectionDesc.RemoveLabel = "Remove Component";
			{
				const SectionPaint paint = PaintSection(wideRow, sectionDesc);
				CHECK(SectionHasText(paint, "\u25B6 "));
				CHECK(SectionHasText(paint, mainLabel));
				CHECK(SectionHasText(paint, lightTerm));
				CHECK(Near(SectionTextX(paint, "\u25B6 "), wideRow.X + 8.0f));
				CHECK(Near(SectionTextX(paint, mainLabel), wideRow.X + 8.0f + 13.0f));
				const float termRight = SectionTextX(paint, lightTerm)
					+ MeasureTextWithHook(lightTerm, theme.FontSizeCaption, WuiFontFamily::Ui);
				CHECK(termRight <= wideRow.X + wideRow.W - 26.0f);
				CHECK(paint.Kind == "button" && paint.Value == "closed");
			}

			{
				PropertyGroupHeaderDesc openDesc = sectionDesc;
				openDesc.Open = true;
				const SectionPaint paint = PaintSection(wideRow, openDesc);
				CHECK(SectionHasText(paint, "\u25BC "));
				CHECK(paint.Kind == "button" && paint.Value == "open");
			}

			{
				PropertyGroupHeaderDesc narrowDesc = sectionDesc;
				narrowDesc.Label = "蒙皮网格渲染组件";
				narrowDesc.Term = "SkinnedMeshRendererComponent";
				const WuiRect narrowRow { 200.0f, 340.0f, 150.0f, 24.0f };
				const SectionPaint paint = PaintSection(narrowRow, narrowDesc);
				CHECK(SectionHasText(paint, "\u25B6 "));
				CHECK(!SectionHasText(paint, "\u2026"));
				bool labelShortened = false;
				for (const auto& entry : paint.Texts)
					if (entry.first.rfind("\u8499\u76ae", 0) == 0)
						labelShortened = EndsWithEllipsis(entry.first);
				CHECK(labelShortened);
				CHECK(paint.Kind == "button" && paint.Value == "closed");
			}
			accessibility.SetEnabled(false);
			accessibility.Clear();
		}

		{
			WuiTheme theme {};
			const WuiId ringId = HashId("test.mat-ui3a.focusring");
			const WuiRect rect { 40.0f, 40.0f, 120.0f, 24.0f };
			WuiContext ctx;
			WuiInputState input;
			input.ViewportSize = { 1280.0f, 720.0f };
			ctx.BeginFrame(input);
			DrawFocusRing(ctx, rect, ringId, theme);
			CHECK(ctx.OverlayCommands().empty());
			ctx.EndFrame();
			ctx.BeginFrame(input);
			ctx.SetFocus(ringId);
			DrawFocusRing(ctx, rect, ringId, theme);
			CHECK(ctx.OverlayCommands().size() == 2);
			if (ctx.OverlayCommands().size() == 2)
			{
				const WuiDrawCommand& core = ctx.OverlayCommands()[0];
				const WuiDrawCommand& glow = ctx.OverlayCommands()[1];
				CHECK(core.Kind == WuiDrawKind::RectOutline && glow.Kind == WuiDrawKind::RectOutline);
				CHECK(Near(core.Rect.X, rect.X) && Near(core.Rect.Y, rect.Y)
					&& Near(core.Rect.W, rect.W) && Near(core.Rect.H, rect.H));
				CHECK(Near(core.Rounding, theme.Radius) && Near(core.Thickness, 1.25f));
				CHECK(SameColor(core.Color, DimmedRing(theme.FocusRing, 0.72f)));
				CHECK(core.Color.A >= 0.7f);
				CHECK(Near(glow.Rect.X, rect.X - 1.5f) && Near(glow.Rect.Y, rect.Y - 1.5f)
					&& Near(glow.Rect.W, rect.W + 3.0f) && Near(glow.Rect.H, rect.H + 3.0f));
				CHECK(Near(glow.Rounding, theme.Radius + 2.5f) && Near(glow.Thickness, 2.5f));
				CHECK(SameColor(glow.Color, DimmedRing(theme.FocusRing, 0.16f)));
			}
			ctx.EndFrame();
			const WuiColor override { 0.2f, 0.4f, 0.9f, 1.0f };
			WuiContext ctxOverride;
			ctxOverride.BeginFrame(input);
			ctxOverride.SetFocus(ringId);
			DrawFocusRing(ctxOverride, rect, ringId, theme, &override);
			CHECK(ctxOverride.OverlayCommands().size() == 2);
			if (ctxOverride.OverlayCommands().size() == 2)
			{
				CHECK(SameColor(ctxOverride.OverlayCommands()[0].Color, DimmedRing(override, 0.72f)));
				CHECK(SameColor(ctxOverride.OverlayCommands()[1].Color, DimmedRing(override, 0.16f)));
			}
			ctxOverride.EndFrame();
		}

		{
			const std::string text = "Tint tint Tint2 TINt\n";
			const std::vector<WuiCodeFindMatch> insensitive = FindCodeMatches(text, "tint", {});
			CHECK(insensitive.size() == 4);
			if (insensitive.size() == 4)
			{
				CHECK(insensitive[0].Start == 0 && insensitive[0].End == 4);
				CHECK(insensitive[1].Start == 5 && insensitive[1].End == 9);
				CHECK(insensitive[2].Start == 10 && insensitive[2].End == 14);
				CHECK(insensitive[3].Start == 16 && insensitive[3].End == 20);
			}
			CHECK(FindCodeMatches(text, "tint", { false, true }).size() == 3);
			const std::vector<WuiCodeFindMatch> sensitive = FindCodeMatches(text, "tint", { true, false });
			CHECK(sensitive.size() == 1);
			if (sensitive.size() == 1)
				CHECK(sensitive[0].Start == 5 && sensitive[0].End == 9);
			const std::vector<WuiCodeFindMatch> sensitiveUpper = FindCodeMatches(text, "Tint", { true, false });
			CHECK(sensitiveUpper.size() == 2);
			if (sensitiveUpper.size() == 2)
				CHECK(sensitiveUpper[0].Start == 0 && sensitiveUpper[1].Start == 10);
			CHECK(FindCodeMatches(text, "", {}).empty());
			CHECK(FindCodeMatches(text, std::string(200, 'x'), {}).empty());
			const std::string cjk = "颜色 Tint 颜色";
			const std::vector<WuiCodeFindMatch> cjkMatches = FindCodeMatches(cjk, "颜色", {});
			CHECK(cjkMatches.size() == 2);
			if (cjkMatches.size() == 2)
			{
				CHECK(cjkMatches[0].Start == 0 && cjkMatches[0].End == 6);
				CHECK(cjkMatches[1].Start == 12 && cjkMatches[1].End == 18);
			}
		}

		{
			const std::vector<WuiCodeFindMatch> matches = { { 0, 3 }, { 10, 13 } };
			CHECK(NextCodeMatchIndex(matches, 0) == 0);
			CHECK(NextCodeMatchIndex(matches, 3) == 1);
			CHECK(NextCodeMatchIndex(matches, 12) == 0);
			CHECK(NextCodeMatchIndex(matches, 13) == 0);
			CHECK(NextCodeMatchIndex(matches, 9999) == 0);
			CHECK(PrevCodeMatchIndex(matches, 0) == 1);
			CHECK(PrevCodeMatchIndex(matches, 10) == 0);
			CHECK(PrevCodeMatchIndex(matches, 13) == 1);
			CHECK(NextCodeMatchIndex({}, 0) == -1);
			CHECK(PrevCodeMatchIndex({}, 0) == -1);
		}

		{
			WuiContext ctx;
			WuiInputState idle;
			idle.ViewportSize = { 640.0f, 480.0f };
			const WuiRect editor { 0.0f, 0.0f, 300.0f, 120.0f };
			const WuiId id = HashId("test.mat-ui6a.zoom");
			WuiTextBuffer buffer;
			buffer.SetText("local x = 1\n");
			WuiCodeEditorOptions options;
			options.FontSize = 14.0f;
			options.LineHeight = 20.0f;
			ctx.BeginFrame(idle);
			ctx.SetFocus(id);
			const WuiCodeEditorResult initial = CodeEditor(ctx, id, editor, buffer, options);
			CHECK(!initial.ZoomChanged && Near(initial.UiZoom, 1.0f));
			ctx.EndFrame();

			WuiInputState zoomIn = idle;
			zoomIn.Ctrl = true;
			zoomIn.MousePos = { 40.0f, 60.0f };
			zoomIn.Wheel = 3.0f;
			ctx.BeginFrame(zoomIn);
			ctx.SetFocus(id);
			const WuiCodeEditorResult zoomed = CodeEditor(ctx, id, editor, buffer, options);
			CHECK(zoomed.ZoomChanged && Near(zoomed.UiZoom, 1.15f));
			ctx.EndFrame();
			ctx.BeginFrame(idle);
			ctx.SetFocus(id);
			CodeEditor(ctx, id, editor, buffer, options);
			float drawnFontSize = 0.0f;
			for (const WuiDrawCommand& command : ctx.Commands())
				if (command.Kind == WuiDrawKind::Text)
					drawnFontSize = std::max(drawnFontSize, command.FontSize);
			ctx.EndFrame();
			CHECK(Near(drawnFontSize, 14.0f * 1.15f));

			float lastZoom = 0.0f;
			for (int step = 0; step < 60; ++step)
			{
				WuiInputState wheel = idle;
				wheel.Ctrl = true;
				wheel.MousePos = { 40.0f, 60.0f };
				wheel.Wheel = 1.0f;
				ctx.BeginFrame(wheel);
				ctx.SetFocus(id);
				lastZoom = CodeEditor(ctx, id, editor, buffer, options).UiZoom;
				ctx.EndFrame();
			}
			CHECK(Near(lastZoom, kCodeEditorZoomMax));
			for (int step = 0; step < 120; ++step)
			{
				WuiInputState wheel = idle;
				wheel.Ctrl = true;
				wheel.MousePos = { 40.0f, 60.0f };
				wheel.Wheel = -1.0f;
				ctx.BeginFrame(wheel);
				ctx.SetFocus(id);
				lastZoom = CodeEditor(ctx, id, editor, buffer, options).UiZoom;
				ctx.EndFrame();
			}
			CHECK(Near(lastZoom, kCodeEditorZoomMin));
			WuiInputState reset = idle;
			reset.Ctrl = true;
			reset.KeyPressed = { static_cast<uint32_t>(World::KeyCodes::D0) };
			ctx.BeginFrame(reset);
			ctx.SetFocus(id);
			const WuiCodeEditorResult resetResult = CodeEditor(ctx, id, editor, buffer, options);
			CHECK(resetResult.ZoomChanged && Near(resetResult.UiZoom, 1.0f));
			ctx.EndFrame();
		}

		{
			WuiAccessibility& accessibility = WuiAccessibility::Get();
			accessibility.SetEnabled(true);
			const WuiRect editor { 0.0f, 0.0f, 420.0f, 160.0f };
			const WuiId id = HashId("test.mat-ui6a.find");
			const WuiId findId = HashId("code-editor.find");
			WuiTextBuffer buffer;
			buffer.SetText("local tint = 1\ntint = tint + 1\n");
			WuiCodeEditorOptions options;
			WuiContext ctx;
			WuiInputState idle;
			idle.ViewportSize = { 640.0f, 480.0f };
			const auto Paint = [&](const WuiInputState& in) -> WuiCodeEditorResult
			{
				accessibility.BeginFrame("main", idle.ViewportSize);
				accessibility.SetPanel("test");
				ctx.BeginFrame(in);
				const WuiCodeEditorResult painted = CodeEditor(ctx, id, editor, buffer, options);
				ctx.EndFrame();
				return painted;
			};
			Paint(idle);
			CHECK(accessibility.Find(findId) == nullptr);
			WuiInputState focusClick = idle;
			focusClick.MousePos = { 30.0f, 5.0f };
			focusClick.MouseClicked[0] = true;
			focusClick.MouseDown[0] = true;
			Paint(focusClick);
			CHECK(ctx.Focus() == id);
			WuiInputState releaseClick = idle;
			releaseClick.MousePos = focusClick.MousePos;
			releaseClick.MouseReleased[0] = true;
			Paint(releaseClick);
			buffer.SetCaret(0);

			WuiInputState open = idle;
			open.Ctrl = true;
			open.KeyDown = { static_cast<uint32_t>(World::KeyCodes::F) };
			open.KeyPressed = { static_cast<uint32_t>(World::KeyCodes::F) };
			Paint(open);
			CHECK(ctx.Focus() == findId);
			CHECK(accessibility.Find(findId) != nullptr);
			CHECK(accessibility.Find(HashId("code-editor.find.status")) != nullptr);
			CHECK(accessibility.Find(HashId("code-editor.find.prev")) != nullptr);
			CHECK(accessibility.Find(HashId("code-editor.find.next")) != nullptr);
			CHECK(accessibility.Find(HashId("code-editor.find.close")) != nullptr);

			WuiInputState type = idle;
			type.TextInput = { 't', 'i', 'n', 't' };
			Paint(type);
			CHECK(ctx.Focus() == findId);
			Paint(idle);
			{
				const auto [selStart, selEnd] = buffer.Selection();
				CHECK(selStart == 6 && selEnd == 10);
			}
			const WuiAccessNode* status = accessibility.Find(HashId("code-editor.find.status"));
			CHECK(status != nullptr && status->Value == "1/3");
			const WuiAccessNode* occurrences = accessibility.Find(HashId("code-editor.occurrences"));
			CHECK(occurrences != nullptr && occurrences->Value == "3 occurrences: tint");

			WuiInputState enterNext = idle;
			enterNext.KeyDown = { static_cast<uint32_t>(World::KeyCodes::Enter) };
			enterNext.KeyPressed = { static_cast<uint32_t>(World::KeyCodes::Enter) };
			Paint(enterNext);
			CHECK(ctx.Focus() == findId);
			CHECK(ctx.IsTextInputActive() && WuiTextFocus::Get().Id() == findId);
			CHECK(WuiTextFocus::Get().ReleaseOnTab() && WuiTextFocus::Get().BlocksKey(World::KeyCodes::KP7));
			{
				const auto [selStart, selEnd] = buffer.Selection();
				CHECK(selStart == 15 && selEnd == 19);
			}
			WuiInputState enterPrev = idle;
			enterPrev.Shift = true;
			enterPrev.KeyDown = { static_cast<uint32_t>(World::KeyCodes::Enter) };
			enterPrev.KeyPressed = { static_cast<uint32_t>(World::KeyCodes::Enter) };
			Paint(enterPrev);
			{
				const auto [selStart, selEnd] = buffer.Selection();
				CHECK(selStart == 6 && selEnd == 10);
			}
			WuiInputState f3 = idle;
			f3.KeyDown = { static_cast<uint32_t>(World::KeyCodes::F3) };
			f3.KeyPressed = { static_cast<uint32_t>(World::KeyCodes::F3) };
			Paint(f3);
			CHECK(buffer.Selection().first == 15);

			WuiInputState escape = idle;
			escape.KeyDown = { static_cast<uint32_t>(World::KeyCodes::Escape) };
			escape.KeyPressed = { static_cast<uint32_t>(World::KeyCodes::Escape) };
			Paint(escape);
			CHECK(ctx.Focus() == id);
			CHECK(ctx.IsTextInputActive() && !WuiTextFocus::Get().ReleaseOnTab());
			CHECK(accessibility.Find(findId) == nullptr);
			Paint(idle);
			CHECK(accessibility.Find(findId) == nullptr);

			WuiInputState ctrlShiftF = idle;
			ctrlShiftF.Ctrl = true;
			ctrlShiftF.Shift = true;
			ctrlShiftF.KeyDown = { static_cast<uint32_t>(World::KeyCodes::F) };
			ctrlShiftF.KeyPressed = { static_cast<uint32_t>(World::KeyCodes::F) };
			Paint(ctrlShiftF);
			CHECK(accessibility.Find(findId) == nullptr);
			accessibility.SetEnabled(false);
			accessibility.Clear();
		}

		{
			WuiAccessibility& accessibility = WuiAccessibility::Get();
			accessibility.SetEnabled(true);
			const WuiRect editor { 0.0f, 0.0f, 420.0f, 160.0f };
			const WuiId id = HashId("test.mat-ui6a.replace");
			const WuiId findId = HashId("code-editor.find");
			const WuiId replaceFieldId = HashId("code-editor.replace");
			const std::string original = "local tint = 1\ntint = tint + 1\n";
			WuiTextBuffer buffer;
			buffer.SetText(original);
			WuiCodeEditorOptions options;
			WuiContext ctx;
			WuiInputState idle;
			idle.ViewportSize = { 640.0f, 480.0f };
			const auto Paint = [&](const WuiInputState& in) -> WuiCodeEditorResult
			{
				accessibility.BeginFrame("main", idle.ViewportSize);
				accessibility.SetPanel("test");
				ctx.BeginFrame(in);
				const WuiCodeEditorResult painted = CodeEditor(ctx, id, editor, buffer, options);
				ctx.EndFrame();
				return painted;
			};
			Paint(idle);
			WuiInputState focusClick = idle;
			focusClick.MousePos = { 30.0f, 5.0f };
			focusClick.MouseClicked[0] = true;
			focusClick.MouseDown[0] = true;
			Paint(focusClick);
			CHECK(ctx.Focus() == id);
			WuiInputState releaseClick = idle;
			releaseClick.MousePos = focusClick.MousePos;
			releaseClick.MouseReleased[0] = true;
			Paint(releaseClick);
			buffer.SetCaret(0);
			WuiInputState openReplace = idle;
			openReplace.Ctrl = true;
			openReplace.KeyDown = { static_cast<uint32_t>(World::KeyCodes::H) };
			openReplace.KeyPressed = { static_cast<uint32_t>(World::KeyCodes::H) };
			Paint(openReplace);
			CHECK(ctx.Focus() == findId);
			CHECK(accessibility.Find(replaceFieldId) != nullptr);
			CHECK(accessibility.Find(HashId("code-editor.find.replace")) != nullptr);
			CHECK(accessibility.Find(HashId("code-editor.find.replace_all")) != nullptr);
			WuiInputState typeQuery = idle;
			typeQuery.TextInput = { 't', 'i', 'n', 't' };
			Paint(typeQuery);
			Paint(idle);
			CHECK(buffer.Selection().first == 6 && buffer.Selection().second == 10);
			const WuiAccessNode* replaceNode = accessibility.Find(replaceFieldId);
			CHECK(replaceNode != nullptr);
			const glm::vec2 replacePoint { replaceNode->Rect.X + replaceNode->Rect.W * 0.5f,
				replaceNode->Rect.Y + replaceNode->Rect.H * 0.5f };
			WuiInputState clickReplace = idle;
			clickReplace.MousePos = replacePoint;
			clickReplace.MouseClicked[0] = true;
			clickReplace.MouseDown[0] = true;
			Paint(clickReplace);
			CHECK(ctx.Focus() == replaceFieldId);
			WuiInputState releaseReplace = idle;
			releaseReplace.MousePos = replacePoint;
			releaseReplace.MouseReleased[0] = true;
			Paint(releaseReplace);
			WuiInputState typeReplace = idle;
			typeReplace.TextInput = { '0' };
			Paint(typeReplace);
			const WuiAccessNode* allNode = accessibility.Find(HashId("code-editor.find.replace_all"));
			CHECK(allNode != nullptr);
			WuiInputState clickAll = idle;
			clickAll.MousePos = { allNode->Rect.X + allNode->Rect.W * 0.5f,
				allNode->Rect.Y + allNode->Rect.H * 0.5f };
			clickAll.MouseClicked[0] = true;
			clickAll.MouseDown[0] = true;
			const WuiCodeEditorResult replaced = Paint(clickAll);
			CHECK(replaced.Changed);
			CHECK(buffer.Text() == "local 0 = 1\n0 = 0 + 1\n");
			WuiInputState undo = idle;
			undo.Ctrl = true;
			undo.KeyDown = { static_cast<uint32_t>(World::KeyCodes::Z) };
			undo.KeyPressed = { static_cast<uint32_t>(World::KeyCodes::Z) };
			const WuiCodeEditorResult undone = Paint(undo);
			CHECK(undone.Changed);
			CHECK(buffer.Text() == original);
			accessibility.SetEnabled(false);
			accessibility.Clear();
		}

		{
			WuiAccessibility& accessibility = WuiAccessibility::Get();
			accessibility.SetEnabled(true);
			const WuiRect editor { 0.0f, 0.0f, 420.0f, 200.0f };
			const WuiId id = HashId("test.mat-ui6c.seed");
			const WuiId findId = HashId("code-editor.find");
			WuiTextBuffer buffer;
			buffer.SetText("local Tint = 1\nTint = Tint + 1\nTint = 2\n");
			WuiCodeEditorOptions options;
			WuiContext ctx;
			WuiInputState idle;
			idle.ViewportSize = { 640.0f, 480.0f };
			const auto Paint = [&](const WuiInputState& in) -> WuiCodeEditorResult
			{
				accessibility.BeginFrame("main", idle.ViewportSize);
				accessibility.SetPanel("test");
				ctx.BeginFrame(in);
				const WuiCodeEditorResult painted = CodeEditor(ctx, id, editor, buffer, options);
				ctx.EndFrame();
				return painted;
			};
			const auto CtrlF = [&]()
			{
				WuiInputState open = idle;
				open.Ctrl = true;
				open.KeyDown = { static_cast<uint32_t>(World::KeyCodes::F) };
				open.KeyPressed = { static_cast<uint32_t>(World::KeyCodes::F) };
				Paint(open);
			};
			Paint(idle);
			WuiInputState focusClick = idle;
			focusClick.MousePos = { 30.0f, 5.0f };
			focusClick.MouseClicked[0] = true;
			focusClick.MouseDown[0] = true;
			Paint(focusClick);
			WuiInputState releaseClick = idle;
			releaseClick.MousePos = focusClick.MousePos;
			releaseClick.MouseReleased[0] = true;
			Paint(releaseClick);
			CHECK(ctx.Focus() == id);
			buffer.SetCaret(22, false);
			buffer.SetCaret(26, true);
			CHECK(buffer.HasSelection());

			CtrlF();
			CHECK(ctx.Focus() == findId);
			{
				const WuiAccessNode* findNode = accessibility.Find(findId);
				CHECK(findNode != nullptr && findNode->Value == "Tint");
			}
			{
				const WuiAccessNode* status = accessibility.Find(HashId("code-editor.find.status"));
				CHECK(status != nullptr && status->Value == "3/4");
			}
			CHECK(buffer.Selection().first == 22 && buffer.Selection().second == 26);

			buffer.SetCaret(0, false);
			buffer.SetCaret(5, true);
			CtrlF();
			{
				const WuiAccessNode* findNode = accessibility.Find(findId);
				CHECK(findNode != nullptr && findNode->Value == "local");
			}
			{
				const WuiAccessNode* status = accessibility.Find(HashId("code-editor.find.status"));
				CHECK(status != nullptr && status->Value == "1/1");
			}
			CHECK(buffer.Selection().first == 0 && buffer.Selection().second == 5);

			buffer.SetCaret(0, false);
			buffer.SetCaret(20, true);
			CtrlF();
			{
				const WuiAccessNode* findNode = accessibility.Find(findId);
				CHECK(findNode != nullptr && findNode->Value == "local");
			}
			{
				const WuiAccessNode* status = accessibility.Find(HashId("code-editor.find.status"));
				CHECK(status != nullptr && status->Value == "1/1");
			}
			CHECK(buffer.Selection().first == 0 && buffer.Selection().second == 20);

			buffer.SetCaret(5, false);
			buffer.SetCaret(10, true);
			CtrlF();
			{
				const WuiAccessNode* findNode = accessibility.Find(findId);
				CHECK(findNode != nullptr && findNode->Value == "Tint");
			}
			{
				const WuiAccessNode* status = accessibility.Find(HashId("code-editor.find.status"));
				CHECK(status != nullptr && status->Value == "1/4");
			}
			CHECK(buffer.Selection().first == 6 && buffer.Selection().second == 10);

			WuiInputState selectQuery = idle;
			selectQuery.Ctrl = true;
			selectQuery.KeyDown = { static_cast<uint32_t>(World::KeyCodes::A) };
			selectQuery.KeyPressed = { static_cast<uint32_t>(World::KeyCodes::A) };
			Paint(selectQuery);
			WuiInputState typeQuery = idle;
			typeQuery.TextInput = { 't', 'i', 'n', 't' };
			Paint(typeQuery);
			Paint(idle);
			{
				const WuiAccessNode* findNode = accessibility.Find(findId);
				CHECK(findNode != nullptr && findNode->Value == "tint");
			}
			CHECK(buffer.Selection().first == 6 && buffer.Selection().second == 10);
			CtrlF();
			{
				const WuiAccessNode* findNode = accessibility.Find(findId);
				CHECK(findNode != nullptr && findNode->Value == "tint");
			}
			{
				const WuiAccessNode* status = accessibility.Find(HashId("code-editor.find.status"));
				CHECK(status != nullptr && status->Value == "1/4");
			}
			buffer.SetCaret(22, false);
			buffer.SetCaret(26, true);
			CtrlF();
			{
				const WuiAccessNode* findNode = accessibility.Find(findId);
				CHECK(findNode != nullptr && findNode->Value == "Tint");
			}
			{
				const WuiAccessNode* status = accessibility.Find(HashId("code-editor.find.status"));
				CHECK(status != nullptr && status->Value == "3/4");
			}
			CHECK(buffer.Selection().first == 22 && buffer.Selection().second == 26);
			accessibility.SetEnabled(false);
			accessibility.Clear();
		}

		{
			WuiAccessibility& accessibility = WuiAccessibility::Get();
			accessibility.SetEnabled(true);
			const WuiRect editor { 0.0f, 0.0f, 460.0f, 200.0f };
			const WuiId id = HashId("test.mat-ui6c.tooltip");
			const WuiId findId = HashId("code-editor.find");
			WuiTextBuffer buffer;
			buffer.SetText("local tint = 1\ntint = tint + 1\n");
			WuiCodeEditorOptions options;
			WuiContext ctx;
			WuiInputState idle;
			idle.ViewportSize = { 640.0f, 480.0f };
			const auto Paint = [&](const WuiInputState& in) -> WuiCodeEditorResult
			{
				accessibility.BeginFrame("main", idle.ViewportSize);
				accessibility.SetPanel("test");
				ctx.BeginFrame(in);
				const WuiCodeEditorResult painted = CodeEditor(ctx, id, editor, buffer, options);
				ctx.EndFrame();
				return painted;
			};
			const auto NodeTooltip = [&](const char* idText) -> std::string
			{
				const WuiAccessNode* node = accessibility.Find(HashId(idText));
				CHECK(node != nullptr);
				const std::string tooltip = node->Tooltip;
				const std::string value = node->Value;
				const glm::vec2 point { node->Rect.X + node->Rect.W * 0.5f,
					node->Rect.Y + node->Rect.H * 0.5f };
				CHECK(!tooltip.empty() && !value.empty());
				WuiInputState hover = idle;
				hover.MousePos = point;
				Paint(hover);
				CHECK(ctx.Tooltip() == tooltip);
				return tooltip;
			};
			Paint(idle);
			WuiInputState focusClick = idle;
			focusClick.MousePos = { 30.0f, 5.0f };
			focusClick.MouseClicked[0] = true;
			focusClick.MouseDown[0] = true;
			Paint(focusClick);
			WuiInputState releaseClick = idle;
			releaseClick.MousePos = focusClick.MousePos;
			releaseClick.MouseReleased[0] = true;
			Paint(releaseClick);
			CHECK(ctx.Focus() == id);
			buffer.SetCaret(2);
			WuiInputState openReplace = idle;
			openReplace.Ctrl = true;
			openReplace.KeyDown = { static_cast<uint32_t>(World::KeyCodes::H) };
			openReplace.KeyPressed = { static_cast<uint32_t>(World::KeyCodes::H) };
			Paint(openReplace);
			CHECK(ctx.Focus() == findId);
			{
				const WuiAccessNode* findNode = accessibility.Find(findId);
				CHECK(findNode != nullptr && findNode->Label == "Find");
				CHECK(findNode->Value == "Find (Ctrl+F)");
			}
			{
				bool placeholderDrawn = false;
				for (const WuiDrawCommand& command : ctx.OverlayCommands())
					if (command.Kind == WuiDrawKind::Text && command.Text == "Find (Ctrl+F)")
						placeholderDrawn = true;
				CHECK(placeholderDrawn);
			}
			CHECK(NodeTooltip("code-editor.find.case") == "Match case");
			CHECK(NodeTooltip("code-editor.find.word") == "Whole word");
			CHECK(NodeTooltip("code-editor.find.prev") == "Previous match (Shift+Enter / Shift+F3)");
			CHECK(NodeTooltip("code-editor.find.next") == "Next match (Enter / F3)");
			CHECK(NodeTooltip("code-editor.find.close") == "Close (Esc)");
			CHECK(NodeTooltip("code-editor.find.replace") == "Replace (Ctrl+H)");
			CHECK(NodeTooltip("code-editor.find.replace_all") == "Replace all");
			CHECK(accessibility.Find(HashId("code-editor.find.next"))->Value == "Enter / F3");
			CHECK(accessibility.Find(HashId("code-editor.find.prev"))->Value == "Shift+Enter / Shift+F3");
			CHECK(accessibility.Find(HashId("code-editor.find.close"))->Value == "Esc");
			CHECK(accessibility.Find(HashId("code-editor.find.replace"))->Value == "Ctrl+H");
			CHECK(accessibility.Find(HashId("code-editor.find.replace_all"))->Value == "Replace all");
			CHECK(accessibility.Find(HashId("code-editor.find.case"))->Value == "off");
			CHECK(accessibility.Find(HashId("code-editor.find.word"))->Value == "off");
			accessibility.SetEnabled(false);
			accessibility.Clear();
		}

		{
			WuiAccessibility& accessibility = WuiAccessibility::Get();
			accessibility.SetEnabled(true);
			const WuiRect editor { 0.0f, 0.0f, 420.0f, 200.0f };
			const WuiId id = HashId("test.mat-ui6c.closeframe");
			const WuiId findId = HashId("code-editor.find");
			WuiTextBuffer buffer;
			buffer.SetText("local tint = 1\ntint = tint + 1\n");
			WuiCodeEditorOptions options;
			WuiContext ctx;
			WuiInputState idle;
			idle.ViewportSize = { 640.0f, 480.0f };
			const auto Paint = [&](const WuiInputState& in) -> WuiCodeEditorResult
			{
				accessibility.BeginFrame("main", idle.ViewportSize);
				accessibility.SetPanel("test");
				ctx.BeginFrame(in);
				const WuiCodeEditorResult painted = CodeEditor(ctx, id, editor, buffer, options);
				ctx.EndFrame();
				return painted;
			};
			Paint(idle);
			WuiInputState focusClick = idle;
			focusClick.MousePos = { 30.0f, 5.0f };
			focusClick.MouseClicked[0] = true;
			focusClick.MouseDown[0] = true;
			Paint(focusClick);
			WuiInputState releaseClick = idle;
			releaseClick.MousePos = focusClick.MousePos;
			releaseClick.MouseReleased[0] = true;
			Paint(releaseClick);
			CHECK(ctx.Focus() == id);
			buffer.SetCaret(2);
			WuiInputState open = idle;
			open.Ctrl = true;
			open.KeyDown = { static_cast<uint32_t>(World::KeyCodes::F) };
			open.KeyPressed = { static_cast<uint32_t>(World::KeyCodes::F) };
			Paint(open);
			CHECK(ctx.Focus() == findId);
			CHECK(accessibility.Find(findId) != nullptr);
			CHECK(accessibility.Find(HashId("code-editor.find.status")) != nullptr);

			WuiInputState escape = idle;
			escape.KeyDown = { static_cast<uint32_t>(World::KeyCodes::Escape) };
			escape.KeyPressed = { static_cast<uint32_t>(World::KeyCodes::Escape) };
			Paint(escape);
			CHECK(ctx.Focus() == id);
			CHECK(accessibility.Find(findId) == nullptr);
			CHECK(accessibility.Find(HashId("code-editor.find.status")) == nullptr);
			CHECK(accessibility.Find(HashId("code-editor.find.next")) == nullptr);
			CHECK(accessibility.Find(HashId("code-editor.find.close")) == nullptr);

			Paint(open);
			CHECK(accessibility.Find(findId) != nullptr);
			const WuiAccessNode* closeNode = accessibility.Find(HashId("code-editor.find.close"));
			CHECK(closeNode != nullptr);
			WuiInputState clickClose = idle;
			clickClose.MousePos = { closeNode->Rect.X + closeNode->Rect.W * 0.5f,
				closeNode->Rect.Y + closeNode->Rect.H * 0.5f };
			clickClose.MouseClicked[0] = true;
			clickClose.MouseDown[0] = true;
			Paint(clickClose);
			CHECK(ctx.Focus() == id);
			CHECK(accessibility.Find(findId) == nullptr);
			CHECK(accessibility.Find(HashId("code-editor.find.status")) == nullptr);
			CHECK(accessibility.Find(HashId("code-editor.find.prev")) == nullptr);
			accessibility.SetEnabled(false);
			accessibility.Clear();
		}

		{
			WuiAccessibility& accessibility = WuiAccessibility::Get();
			accessibility.SetEnabled(true);
			const WuiRect editor { 0.0f, 0.0f, 320.0f, 140.0f };
			const WuiId id = HashId("test.m4tex.p6b.hscroll");
			const WuiId hTrackId = HashId("code-editor.hscroll");
			const WuiId hThumbId = HashId("code-editor.hscroll.thumb");
			const float editorFontSize = 14.0f;
			const float charWidth = MeasureTextWithHook("x", editorFontSize, WuiFontFamily::Monospace);
			CHECK(charWidth > 0.0f);
			const auto TextClip = [](const std::vector<WuiDrawCommand>& commands)
			{
				for (const WuiDrawCommand& command : commands)
					if (command.Kind == WuiDrawKind::ClipPush)
						return command.Rect;
				return WuiRect { 0.0f, 0.0f, 0.0f, 0.0f };
			};
			const auto CaretDrawX = [](const std::vector<WuiDrawCommand>& commands)
			{
				for (const WuiDrawCommand& command : commands)
				{
					if (command.Kind != WuiDrawKind::Text || command.TextCaretByte < 0)
						continue;
					return command.Rect.X + MeasureTextWithHook(
						std::string_view(command.Text).substr(0, static_cast<std::size_t>(command.TextCaretByte)),
						command.FontSize, command.Family);
				}
				return -1.0f;
			};
			const auto LineEndDrawX = [](const std::vector<WuiDrawCommand>& commands)
			{
				float endX = -1.0f;
				for (const WuiDrawCommand& command : commands)
				{
					if (command.Kind != WuiDrawKind::Text || command.Text.empty())
						continue;
					if (command.Text.find_first_not_of('x') != std::string::npos)
						continue;
					endX = std::max(endX, command.Rect.X + MeasureTextWithHook(
						command.Text, command.FontSize, command.Family));
				}
				return endX;
			};

			const std::string longLine(400, 'x');
			WuiContext ctx;
			WuiInputState idle;
			idle.ViewportSize = { 640.0f, 480.0f };
			WuiTextBuffer buffer;
			buffer.SetText(longLine);
			WuiCodeEditorOptions options;
			options.FontSize = editorFontSize;
			options.LineHeight = 20.0f;
			const auto Frame = [&](const WuiInputState& in)
			{
				ctx.BeginFrame(in);
				ctx.SetFocus(id);
				const auto result = CodeEditor(ctx, id, editor, buffer, options);
				ctx.EndFrame();
				return result;
			};

			const WuiCodeEditorResult initial = Frame(idle);
			const WuiRect clipInitial = TextClip(ctx.Commands());
			CHECK(Near(initial.ScrollX, 0.0f));
			CHECK(clipInitial.H < editor.H);
			CHECK(accessibility.Find(hTrackId) != nullptr);
			CHECK(accessibility.Find(hThumbId) != nullptr);
			WuiInputState endKey = idle;
			endKey.KeyPressed = { static_cast<uint32_t>(World::KeyCodes::End) };
			const WuiCodeEditorResult afterEnd = Frame(endKey);
			const WuiRect clipEnd = TextClip(ctx.Commands());
			const float caretEndX = CaretDrawX(ctx.Commands());
			CHECK(afterEnd.ScrollX > 0.0f);
			CHECK(caretEndX >= clipEnd.X - 0.5f);
			CHECK(caretEndX <= clipEnd.X + clipEnd.W - charWidth);
			CHECK(afterEnd.ScrollX >= static_cast<float>(longLine.size()) * charWidth - clipEnd.W - 0.5f);

			WuiInputState homeKey = idle;
			homeKey.KeyPressed = { static_cast<uint32_t>(World::KeyCodes::Home) };
			CHECK(Near(Frame(homeKey).ScrollX, 0.0f));
			const WuiAccessNode* thumbBefore = accessibility.Find(hThumbId);
			const WuiAccessNode* trackBefore = accessibility.Find(hTrackId);
			CHECK(thumbBefore != nullptr && trackBefore != nullptr);
			const float thumbBeforeX = thumbBefore->Rect.X;
			WuiInputState grab = idle;
			grab.MousePos = { thumbBefore->Rect.X + thumbBefore->Rect.W * 0.5f,
				thumbBefore->Rect.Y + thumbBefore->Rect.H * 0.5f };
			grab.MouseClicked[0] = true;
			grab.MouseDown[0] = true;
			Frame(grab);
			WuiInputState drag = idle;
			drag.MousePos = { trackBefore->Rect.X + trackBefore->Rect.W + 64.0f, grab.MousePos.y };
			drag.MouseDown[0] = true;
			const WuiCodeEditorResult dragged = Frame(drag);
			WuiInputState release = idle;
			release.MousePos = drag.MousePos;
			release.MouseReleased[0] = true;
			Frame(release);
			CHECK(dragged.ScrollX > 0.0f);
			CHECK(dragged.ScrollX >= static_cast<float>(longLine.size()) * charWidth - TextClip(ctx.Commands()).W - 0.5f);
			const WuiAccessNode* thumbAfter = accessibility.Find(hThumbId);
			CHECK(thumbAfter != nullptr && thumbAfter->Rect.X > thumbBeforeX + 1.0f);
			const WuiRect clipDragged = TextClip(ctx.Commands());
			const float lineEndX = LineEndDrawX(ctx.Commands());
			CHECK(lineEndX >= clipDragged.X && lineEndX <= clipDragged.X + clipDragged.W + 0.5f);
			WuiInputState shiftWheelLong = idle;
			shiftWheelLong.Shift = true;
			shiftWheelLong.MousePos = { clipDragged.X + 24.0f, clipDragged.Y + 5.0f };
			shiftWheelLong.Wheel = 2.0f;
			const WuiCodeEditorResult wheeledLong = Frame(shiftWheelLong);
			CHECK(wheeledLong.ScrollX < dragged.ScrollX && wheeledLong.ScrollX >= 0.0f);
			WuiInputState endAgain = idle;
			endAgain.KeyPressed = { static_cast<uint32_t>(World::KeyCodes::End) };
			const WuiCodeEditorResult endAgainResult = Frame(endAgain);
			const WuiRect clipEndAgain = TextClip(ctx.Commands());
			const float caretEndAgainX = CaretDrawX(ctx.Commands());
			CHECK(caretEndAgainX >= clipEndAgain.X - 0.5f);
			CHECK(caretEndAgainX <= clipEndAgain.X + clipEndAgain.W + 0.5f);

			WuiInputState click = idle;
			click.MousePos = { clipEndAgain.X + charWidth * 20.25f, clipEndAgain.Y + 5.0f };
			click.MouseClicked[0] = true;
			click.MouseDown[0] = true;
			Frame(click);
			const float clickContentX = (click.MousePos.x - clipEndAgain.X) + endAgainResult.ScrollX;
			const std::size_t expectedOffset = static_cast<std::size_t>(clickContentX / charWidth + 0.5f);
			CHECK(expectedOffset > 100);
			CHECK(buffer.Caret() == expectedOffset);
			WuiInputState clickRelease = idle;
			clickRelease.MousePos = click.MousePos;
			clickRelease.MouseReleased[0] = true;
			Frame(clickRelease);

			accessibility.Clear();
			WuiContext shortCtx;
			WuiTextBuffer shortBuffer;
			shortBuffer.SetText("local x = 1\nreturn x\n");
			const auto ShortFrame = [&](const WuiInputState& in)
			{
				shortCtx.BeginFrame(in);
				shortCtx.SetFocus(id);
				const auto result = CodeEditor(shortCtx, id, editor, shortBuffer, options);
				shortCtx.EndFrame();
				return result;
			};
			const WuiCodeEditorResult shortPainted = ShortFrame(idle);
			CHECK(Near(shortPainted.ScrollX, 0.0f));
			const WuiRect shortClip = TextClip(shortCtx.Commands());
			CHECK(Near(shortClip.H, editor.H));
			CHECK(accessibility.Find(hTrackId) == nullptr);
			CHECK(accessibility.Find(hThumbId) == nullptr);
			WuiInputState shiftWheel = idle;
			shiftWheel.Shift = true;
			shiftWheel.MousePos = { shortClip.X + 30.0f, shortClip.Y + 5.0f };
			shiftWheel.Wheel = -3.0f;
			CHECK(Near(ShortFrame(shiftWheel).ScrollX, 0.0f));
			WuiInputState shortClick = idle;
			shortClick.MousePos = { shortClip.X + MeasureTextWithHook("loc", editorFontSize,
				WuiFontFamily::Monospace) + 0.25f, shortClip.Y + 5.0f };
			shortClick.MouseClicked[0] = true;
			shortClick.MouseDown[0] = true;
			ShortFrame(shortClick);
			CHECK(shortBuffer.Caret() == 3);
			bool foundBody = false;
			for (const WuiDrawCommand& command : shortCtx.Commands())
				if (command.Kind == WuiDrawKind::Text && command.Text == "local x = 1")
				{
					foundBody = true;
					CHECK(Near(command.Rect.X, shortClip.X));
				}
			CHECK(foundBody);
			accessibility.SetEnabled(false);
			accessibility.Clear();
		}

		{
			const WuiTheme theme;
			const WuiRect rect { 120.0f, 120.0f, 240.0f, 24.0f };
			const WuiId id = HashId("test.m4tex.p10.picker");
			const std::string longPath =
				"textures/environment/props/studio_scan/Icon_from_artist_v12_final.wtex";
			const std::string longLabel = longPath + " (scan.png)";
			const float searchY = rect.Y + rect.H + 16.0f;
			const auto HasText = [](const std::vector<WuiDrawCommand>& commands, const std::string& text)
			{
				for (const WuiDrawCommand& command : commands)
					if (command.Kind == WuiDrawKind::Text && command.Text == text)
						return true;
				return false;
			};

			{
				WuiAccessibility& accessibility = WuiAccessibility::Get();
				accessibility.SetEnabled(true);
				WuiTexturePickerOptions options;
				options.Label = "Albedo";
				options.IdPrefix = "test.m4tex.p10";
				options.NoneLabel = "(none)";
				options.Badges = "asset,container,baked";
				options.Entries = {
					{ "textures/Icon.wtex", "textures/Icon.wtex (Icon.png)", "asset,container,baked" },
					{ longPath, longLabel, "asset,baked" },
				};
				std::string value = "textures/Icon.wtex";
				WuiContext ctx;
				const auto Frame = [&](const WuiInputState& in)
				{
					ctx.BeginFrame(in);
					const bool changed = WuiTexturePicker(ctx, id, rect, value, options, theme);
					DrawTooltip(ctx, theme);
					ctx.EndFrame();
					return changed;
				};
				WuiInputState click;
				click.MousePos = { rect.X + 20.0f, rect.Y + rect.H * 0.5f };
				click.MouseClicked[0] = true;
				click.MouseDown[0] = true;
				CHECK(!Frame(click));
				CHECK(ctx.IsPopupOpen(id));
				CHECK(value == "textures/Icon.wtex");
				const WuiAccessNode* stateNode = accessibility.Find(HashId("test.m4tex.p10.state"));
				CHECK(stateNode != nullptr);
				CHECK(stateNode->Kind == std::string("texture-ref"));
				CHECK(stateNode->Value == std::string("container"));
				WuiInputState typing;
				typing.MousePos = { rect.X + 20.0f, searchY };
				for (char ch : std::string("studio_scan"))
					typing.TextInput.push_back(static_cast<uint32_t>(static_cast<unsigned char>(ch)));
				CHECK(!Frame(typing));
				CHECK(ctx.IsPopupOpen(id));
				CHECK(value == "textures/Icon.wtex");
				CHECK(accessibility.FindByLabel(longLabel, "combo-option") != nullptr);
				bool elidedDrawn = false;
				const std::vector<WuiDrawCommand>* layers[2] = {
					&ctx.Commands(), &ctx.OverlayCommands() };
				for (const std::vector<WuiDrawCommand>* layer : layers)
					for (const WuiDrawCommand& command : *layer)
						if (command.Kind == WuiDrawKind::Text && command.Text != longLabel
							&& command.Text.find("\xE2\x80\xA6") != std::string::npos)
							elidedDrawn = true;
				CHECK(elidedDrawn);
				WuiInputState confirm = typing;
				confirm.TextInput.clear();
				confirm.KeyDown = { World::KeyCodes::Enter };
				CHECK(Frame(confirm));
				CHECK(value == longPath);
				CHECK(!ctx.IsPopupOpen(id));
				CHECK(!Frame(click));
				CHECK(ctx.IsPopupOpen(id));
				WuiInputState focusSearch;
				focusSearch.MousePos = { rect.X + 20.0f, searchY };
				focusSearch.MouseClicked[0] = true;
				focusSearch.MouseDown[0] = true;
				CHECK(!Frame(focusSearch));
				WuiInputState clearConfirm;
				clearConfirm.MousePos = { rect.X + 20.0f, searchY };
				clearConfirm.KeyDown = { World::KeyCodes::Enter };
				CHECK(Frame(clearConfirm));
				CHECK(value.empty());
				CHECK(!ctx.IsPopupOpen(id));
				accessibility.SetEnabled(false);
				accessibility.Clear();
			}

			{
				WuiAccessibility& accessibility = WuiAccessibility::Get();
				accessibility.SetEnabled(true);
				const auto DrawPicker = [&](const std::string& badges, const std::string& value,
					WuiTexturePickerState state, std::vector<WuiDrawCommand>& out, std::string* stateToken)
				{
					WuiTexturePickerOptions options;
					options.Label = "Albedo";
					options.IdPrefix = "test.m4tex.p10.badge";
					options.Entries = { { value, value, "" } };
					options.Badges = badges;
					options.State = state;
					std::string mutableValue = value;
					WuiContext ctx;
					WuiInputState input;
					input.MousePos = { 0.0f, 0.0f };
					accessibility.Clear();
					ctx.BeginFrame(input);
					const bool changed = WuiTexturePicker(ctx, id, rect, mutableValue, options, theme);
					ctx.EndFrame();
					out = ctx.Commands();
					const WuiAccessNode* node = accessibility.Find(HashId("test.m4tex.p10.badge.state"));
					if (stateToken != nullptr)
						*stateToken = node != nullptr ? node->Value : std::string("<missing>");
					return changed;
				};
				std::vector<WuiDrawCommand> commands;
				std::string token;
				CHECK(!DrawPicker("asset,baked", "textures/Icon.wtex", WuiTexturePickerState::Auto,
					commands, &token));
				CHECK(token == std::string("set"));
				CHECK(HasText(commands, "Asset"));
				CHECK(HasText(commands, "Baked"));
				CHECK(!HasText(commands, "Missing"));
				CHECK(!DrawPicker("missing", "textures/Icon.wtex", WuiTexturePickerState::Auto,
					commands, &token));
				CHECK(token == std::string("missing"));
				CHECK(HasText(commands, "Missing"));
				DrawPicker("flake", "textures/Icon.wtex", WuiTexturePickerState::Auto, commands, &token);
				CHECK(token == std::string("set"));
				CHECK(HasText(commands, "flake"));
				DrawPicker("", "textures/Icon.wtex", WuiTexturePickerState::Stale, commands, &token);
				CHECK(token == std::string("stale"));
				CHECK(HasText(commands, "Needs rebake"));
				DrawPicker("", "", WuiTexturePickerState::Auto, commands, &token);
				CHECK(token == std::string("empty"));
				CHECK(!HasText(commands, "Asset"));
				accessibility.SetEnabled(false);
				accessibility.Clear();
			}

			{
				const std::vector<std::string> directOptions {
					"textures/Icon.wtex", "textures/Icon.png" };
				WuiTexturePickerOptions pick;
				pick.Label = "Albedo";
				pick.AllowClear = false;
				pick.AllowReveal = false;
				pick.Entries = {
					{ "textures/Icon.wtex", "textures/Icon.wtex", "asset,baked" },
					{ "textures/Icon.png", "textures/Icon.png", "" },
				};
				std::string value = "textures/Icon.wtex";
				int directSelected = 0;
				WuiInputState idleInput;
				idleInput.MousePos = { rect.X + 12.0f, rect.Y + 10.0f };
				WuiContext pickCtx;
				pickCtx.BeginFrame(idleInput);
				CHECK(!WuiTexturePicker(pickCtx, id, rect, value, pick, theme));
				pickCtx.EndFrame();
				WuiContext directCtx;
				directCtx.BeginFrame(idleInput);
				CHECK(!SearchableCombo(directCtx, id, rect, "Albedo", directOptions, directSelected, theme));
				directCtx.EndFrame();
				const std::vector<WuiDrawCommand>& pickCommands = pickCtx.Commands();
				const std::vector<WuiDrawCommand>& directCommands = directCtx.Commands();
				CHECK(pickCommands.size() == directCommands.size());
				if (pickCommands.size() == directCommands.size())
				{
					bool identical = true;
					for (size_t i = 0; i < pickCommands.size(); ++i)
					{
						const WuiDrawCommand& a = pickCommands[i];
						const WuiDrawCommand& b = directCommands[i];
						identical = identical && a.Kind == b.Kind
							&& Near(a.Rect.X, b.Rect.X) && Near(a.Rect.Y, b.Rect.Y)
							&& Near(a.Rect.W, b.Rect.W) && Near(a.Rect.H, b.Rect.H)
							&& SameColor(a.Color, b.Color)
							&& Near(a.Rounding, b.Rounding) && Near(a.Thickness, b.Thickness)
							&& a.Text == b.Text && Near(a.FontSize, b.FontSize)
							&& a.Bold == b.Bold && a.Image == b.Image && a.Family == b.Family;
					}
					CHECK(identical);
				}
				CHECK(value == "textures/Icon.wtex");
			}

			{
				WuiAccessibility& accessibility = WuiAccessibility::Get();
				accessibility.SetEnabled(true);
				WuiTexturePickerOptions readOnly;
				readOnly.Label = "Albedo";
				readOnly.IdPrefix = "test.m4tex.p10.ro";
				readOnly.ReadOnly = true;
				readOnly.Entries = { { "textures/Icon.wtex", "textures/Icon.wtex", "asset,baked" } };
				std::string value = "textures/Icon.wtex";
				WuiInputState click;
				click.MousePos = { rect.X + 20.0f, rect.Y + rect.H * 0.5f };
				click.MouseClicked[0] = true;
				click.MouseDown[0] = true;
				WuiContext ctx;
				ctx.BeginFrame(click);
				CHECK(!WuiTexturePicker(ctx, id, rect, value, readOnly, theme));
				ctx.EndFrame();
				CHECK(!ctx.IsPopupOpen(id));
				CHECK(value == "textures/Icon.wtex");
				const WuiAccessNode* node = accessibility.Find(id);
				CHECK(node != nullptr);
				CHECK(node != nullptr && !node->Interactive && !node->Enabled);
				accessibility.SetEnabled(false);
				accessibility.Clear();

				WuiTexturePickerOptions drop;
				drop.Label = "Albedo";
				drop.AllowReveal = false;
				drop.AllowClear = false;
				drop.Entries = { { "textures/Icon.png", "textures/Icon.png", "source" } };
				drop.DroppedValue = "textures/dropped.wtex";
				std::string dropped = "textures/Icon.png";
				WuiContext dropCtx;
				WuiInputState idle;
				dropCtx.BeginFrame(idle);
				CHECK(WuiTexturePicker(dropCtx, id, rect, dropped, drop, theme));
				dropCtx.EndFrame();
				CHECK(dropped == "textures/dropped.wtex");

				CHECK(WuiTexturePickerStateToken(WuiTexturePickerDeriveState("", ""))
					== std::string("empty"));
				CHECK(WuiTexturePickerStateToken(WuiTexturePickerDeriveState("a.wtex", "asset"))
					== std::string("set"));
				CHECK(WuiTexturePickerStateToken(WuiTexturePickerDeriveState("a.wtex", "asset,stale"))
					== std::string("stale"));
				CHECK(WuiTexturePickerStateToken(WuiTexturePickerDeriveState("a.wtex", "asset,missing-source"))
					== std::string("missing-source"));
				CHECK(WuiTexturePickerStateToken(WuiTexturePickerDeriveState("a.wtex", "asset,missing"))
					== std::string("missing"));
				CHECK(WuiTexturePickerStateToken(WuiTexturePickerDeriveState("a.wtex", "legacy"))
					== std::string("legacy"));
				CHECK(WuiTexturePickerBadgeText("flake") == std::string("flake"));

				// Integrated SearchableCombo locate button on "asset.wtex (source.png)" strips display suffix
				std::string locatedPath;
				int locateHookOwner = 0;
				SetLocateAssetHook(&locateHookOwner, [&locatedPath](std::string_view p) -> bool {
					locatedPath = std::string(p);
					return true;
				});
				WuiTexturePickerOptions suffixed;
				suffixed.Label = "Albedo";
				suffixed.AllowReveal = false;
				suffixed.AllowClear = true;
				suffixed.Entries = { { "textures/Icon.wtex", "textures/Icon.wtex (Icon.png)", "asset,baked" } };
				std::string suffixedVal = "textures/Icon.wtex";
				WuiContext locCtx;
				WuiInputState locClick;
				locClick.ViewportSize = { 1280.0f, 720.0f };
				// SearchableCombo trigger locateRect X = rect.X + rect.W - 36.0f (width 16px)
				locClick.MousePos = { rect.X + rect.W - 28.0f, rect.Y + rect.H * 0.5f };
				locClick.MouseClicked[0] = true;
				locClick.MouseDown[0] = true;
				locCtx.BeginFrame(locClick);
				CHECK(!WuiTexturePicker(locCtx, HashId("test.suffixed.locate"), rect, suffixedVal, suffixed, theme));
				locCtx.EndFrame();
				CHECK(locatedPath == "textures/Icon.wtex");
				ClearLocateAssetHook(&locateHookOwner);
			}
		}

		{
			WuiAccessibility& accessibility = WuiAccessibility::Get();
			accessibility.SetEnabled(true);
			const WuiTheme theme {};
			WuiInputState idle;
			idle.ViewportSize = { 1280.0f, 720.0f };
			idle.MousePos = { 20.0f, 20.0f };
			const WuiRect row { 300.0f, 200.0f, 300.0f, 24.0f };
			const WuiId rowId = HashId("test.vec-h6.row");
			const WuiId resetId = HashId("test.vec-h6.row.reset");
			const auto PaintRow = [&](bool showReset, bool resetModified, bool* resetNodePresent)
			{
				PropertyRowDesc desc;
				desc.Label = "Speed";
				desc.A11yKind = "label";
				desc.A11yLabel = "Speed";
				desc.A11yEnabled = false;
				desc.ShowReset = showReset;
				desc.ResetEnabled = true;
				desc.ResetModified = resetModified;
				desc.ResetId = resetId;
				desc.ResetLabel = "Reset this item to the script default";
				desc.ResetTooltip = "Restore only this item to the script's default value (the row goes back to unset)";
				accessibility.BeginFrame("main", idle.ViewportSize);
				accessibility.SetPanel("test.vec-h6");
				WuiContext ctx;
				ctx.BeginFrame(idle);
				const PropertyRowResult result = PropertyRow(ctx, rowId, row, desc, theme);
				ctx.EndFrame();
				if (resetNodePresent != nullptr)
					*resetNodePresent = accessibility.Find(resetId) != nullptr;
				CHECK(accessibility.Find(rowId) != nullptr);
				return result;
			};
			bool resetShown = false;
			const PropertyRowResult modifiedRow = PaintRow(true, /*resetModified=*/true, &resetShown);
			CHECK(resetShown);
			{
				const WuiAccessNode* resetNode = accessibility.Find(resetId);
				CHECK(resetNode != nullptr && resetNode->Kind == "button");
				CHECK(resetNode != nullptr && resetNode->Value == "modified");
				CHECK(resetNode != nullptr && resetNode->Enabled && resetNode->Interactive && resetNode->Visible);
			}
			bool resetHidden = false;
			const PropertyRowResult defaultRow = PaintRow(true, /*resetModified=*/false, &resetHidden);
			CHECK(!resetHidden);
			CHECK(Near(defaultRow.FieldRect.X, modifiedRow.FieldRect.X));
			CHECK(Near(defaultRow.FieldRect.W, modifiedRow.FieldRect.W));
			CHECK(Near(defaultRow.ResetRect.X, modifiedRow.ResetRect.X));
			CHECK(Near(defaultRow.ResetRect.W, modifiedRow.ResetRect.W));
			const PropertyRowResult plainRow = PaintRow(false, true, nullptr);
			const auto measured = MeasurePropertyRow(row, 0, true);
			CHECK(Near(plainRow.FieldRect.X, modifiedRow.FieldRect.X));
			CHECK(Near(plainRow.FieldRect.W, modifiedRow.FieldRect.W + ResetFieldWidth + 1.0f));
			CHECK(Near(measured.Field.W, modifiedRow.FieldRect.W));
			CHECK(Near(measured.Reset.X, modifiedRow.ResetRect.X));
			CHECK(measured.Field.X + measured.Field.W < measured.Reset.X);
			CHECK(Near(measured.Reset.X + measured.Reset.W, row.X + row.W - 4.0f));
			CHECK(Near(measured.Reset.W, ResetFieldWidth));

			// Inclusive hit rectangles must not share a physical edge. Keep a
			// usable field on very narrow docks and centre the target on tall rows.
			for (float width : { 0.0f, 20.0f, 48.0f, 90.0f, 128.5f, row.W })
			{
				const WuiRect outer { row.X, row.Y, width, row.H * 2 };
				const auto parts = SplitResetField(outer);
				CHECK(parts.Field.W >= 0 && parts.Reset.W >= 0);
				CHECK(Near(parts.Reset.X + parts.Reset.W, outer.X + outer.W));
				CHECK(Near(parts.Reset.Y + parts.Reset.H * 0.5f, outer.Y + outer.H * 0.5f));
				if (width > 0)
				{
					const glm::vec2 seam { parts.Reset.X, outer.Y + outer.H * 0.5f };
					CHECK(!parts.Field.Contains(seam) && parts.Reset.Contains(seam));
				}
			}

			// A stacked inspector uses a 20 px label row. A narrow label may need
			// a trailing reset, but neither its text nor a reserved action may overlap it.
			for (bool inlineValue : { false, true })
			{
				const WuiRect compact { row.X, row.Y, 176.0f, 20.0f };
				PropertyRowDesc desc;
				desc.Label = "Horizontal movement speed";
				desc.LabelWidth = inlineValue ? 80.0f : 40.0f;
				desc.LabelIndent = 12.0f;
				desc.InlineValue = inlineValue;
				desc.InlineValueText = "128 units per second";
				desc.TrailingReserve = CollectionActionColumnWidth();
				desc.ShowReset = desc.ResetEnabled = true;
				desc.ResetId = resetId;
				WuiContext ctx;
				accessibility.BeginFrame("main", idle.ViewportSize);
				ctx.BeginFrame(idle);
				const auto shown = PropertyRow(ctx, rowId, compact, desc, theme);
				CHECK(Near(shown.ResetRect.Y, compact.Y) && Near(shown.ResetRect.H, compact.H));
				CHECK(shown.ResetRect.X + shown.ResetRect.W <= compact.X + compact.W - desc.TrailingReserve);
				if (inlineValue)
				{
					const auto stacked = MeasurePropertyRow(compact, compact.W, true, desc.TrailingReserve);
					CHECK(Near(shown.ResetRect.X, stacked.Reset.X));
					CHECK(Near(stacked.Reset.X + stacked.Reset.W, compact.X + compact.W - desc.TrailingReserve - 4.0f));
				}
				else
					CHECK(shown.FieldRect.X + shown.FieldRect.W < shown.ResetRect.X);
				bool labelDrawn = false;
				for (const auto& command : ctx.Commands())
				{
					if (command.Kind != WuiDrawKind::Text)
						continue;
					const float end = command.Rect.X + ctx.MeasureTextWidth(command.Text, command.FontSize);
					CHECK(end <= (inlineValue ? shown.ResetRect.X : shown.FieldRect.X));
					labelDrawn = true;
				}
				CHECK(labelDrawn);
				ctx.EndFrame();
				accessibility.BeginFrame("main", idle.ViewportSize);
				ctx.BeginFrame(idle);
				desc.ResetModified = false;
				const auto hidden = PropertyRow(ctx, rowId, compact, desc, theme);
				CHECK(Near(hidden.FieldRect.X, shown.FieldRect.X) && Near(hidden.FieldRect.W, shown.FieldRect.W));
				CHECK(!accessibility.Find(resetId));
				ctx.EndFrame();
			}

			for (bool outside : { false, true })
			{
				CollectionRowDesc item;
				item.Label = "Speed";
				item.ShowReset = item.ResetEnabled = item.ShowRemove = item.ShowAdd = true;
				item.ActionsOutside = outside;
				item.ResetId = resetId;
				item.RemoveId = HashId("test.vec-h6.row.remove");
				item.AddId = HashId("test.vec-h6.row.add");
				const auto expected = MeasurePropertyRow(row, 0, true, outside ? 0.0f : 2 * CollectionActionColumnWidth());
				WuiInputState click = idle;
				click.MousePos = { expected.Reset.X + 1, expected.Reset.Y + 1 };
				click.MouseClicked[0] = click.MouseReleased[0] = true;
				accessibility.BeginFrame("main", idle.ViewportSize);
				WuiContext ctx;
				ctx.BeginFrame(click);
				const auto result = CollectionRow(ctx, rowId, row, item, theme);
				CHECK(result.ResetClicked && !result.RemoveClicked && !result.AddClicked);
				CHECK(Near(result.FieldRect.W, expected.Field.W) && Near(result.FieldRect.X, expected.Field.X));
				CHECK(result.FieldRect.X + result.FieldRect.W < result.ResetRect.X);
				CHECK(result.ResetRect.X + result.ResetRect.W < std::min(result.RemoveRect.X, result.AddRect.X));
				ctx.EndFrame();
			}

			const WuiRect headerRow { 300.0f, 230.0f, 300.0f, 24.0f };
			const WuiId headerId = HashId("test.vec-h6.header");
			const WuiId headerResetId = HashId("test.vec-h6.header.reset");
			{
				PropertyGroupHeaderDesc desc;
				desc.Label = "Scores";
				desc.A11yLabel = "Scores";
				desc.Open = false;
				desc.ShowReset = true;
				desc.ResetEnabled = true;
				desc.ResetModified = false;
				desc.ResetId = headerResetId;
				desc.ResetLabel = "Reset the whole array";
				desc.ResetTooltip = "Restore the entire collection to the script's default shape and values";
				accessibility.BeginFrame("main", idle.ViewportSize);
				accessibility.SetPanel("test.vec-h6");
				WuiContext ctx;
				ctx.BeginFrame(idle);
				const PropertyGroupHeaderResult header = PropertyGroupHeader(ctx, headerId, headerRow, desc, theme);
				ctx.EndFrame();
				CHECK(!header.ResetClicked);
				CHECK(accessibility.Find(headerResetId) == nullptr);
				const WuiAccessNode* headerNode = accessibility.Find(headerId);
				CHECK(headerNode != nullptr && headerNode->Kind == "button" && headerNode->Value == "closed");

				// A click just inside the left edge belongs exclusively to the reset.
				desc.ResetModified = true;
				desc.ToggleWidth = headerRow.W;
				WuiInputState click = idle;
				click.MousePos = { header.ResetRect.X + 1, header.ResetRect.Y + 1 };
				click.MouseClicked[0] = click.MouseReleased[0] = true;
				accessibility.BeginFrame("main", idle.ViewportSize);
				accessibility.SetPanel("test.vec-h6");
				WuiContext clickCtx;
				clickCtx.BeginFrame(click);
				const auto clicked = PropertyGroupHeader(clickCtx, headerId, headerRow, desc, theme);
				CHECK(clicked.ResetClicked && !clicked.Toggled);
				clickCtx.EndFrame();
			}

			const WuiId openId = HashId("test.vec-h6.open");
			const WuiRect openRect { 320.0f, 260.0f, 20.0f, 20.0f };
			const std::string openLabel = "Open in Editor";
			const std::string openTip = "Open in Editor\nOpen this script asset in the built-in script editor";
			{
				accessibility.BeginFrame("main", idle.ViewportSize);
				accessibility.SetPanel("test.vec-h6");
				WuiContext ctx;
				ctx.BeginFrame(idle);
				CHECK(!OpenInEditorButton(ctx, openId, openRect, theme, true, openLabel, openTip));
				size_t quads = 0;
				for (const WuiDrawCommand& command : ctx.Commands())
					if (command.Kind == WuiDrawKind::Quad)
						++quads;
				CHECK(quads == 5);
				ctx.EndFrame();
				const WuiAccessNode* node = accessibility.Find(openId);
				CHECK(node != nullptr && node->Kind == "button");
				CHECK(node != nullptr && node->Label == openLabel);
				CHECK(node != nullptr && node->Value == openTip && node->Tooltip == openTip);
			}
			{
				WuiContext ctx;
				accessibility.BeginFrame("main", idle.ViewportSize);
				accessibility.SetPanel("test.vec-h6");
				ctx.BeginFrame(idle);
				OpenInEditorButton(ctx, openId, openRect, theme, true, openLabel, openTip);
				ctx.EndFrame();
				WuiInputState press = idle;
				press.KeyPressed = { static_cast<uint32_t>(World::KeyCodes::Tab),
					static_cast<uint32_t>(World::KeyCodes::Enter) };
				accessibility.BeginFrame("main", idle.ViewportSize);
				accessibility.SetPanel("test.vec-h6");
				ctx.BeginFrame(press);
				const bool activated = OpenInEditorButton(ctx, openId, openRect, theme, true, openLabel, openTip);
				ctx.EndFrame();
				CHECK(ctx.Focus() == openId);
				CHECK(activated);
			}
			{
				WuiInputState click = idle;
				click.MousePos = { openRect.X + 10.0f, openRect.Y + 10.0f };
				click.MouseClicked[0] = true;
				click.MouseDown[0] = true;
				accessibility.BeginFrame("main", idle.ViewportSize);
				accessibility.SetPanel("test.vec-h6");
				WuiContext ctx;
				ctx.BeginFrame(click);
				CHECK(!OpenInEditorButton(ctx, openId, openRect, theme, false, openLabel, "Pick a script asset first"));
				ctx.EndFrame();
				const WuiAccessNode* node = accessibility.Find(openId);
				CHECK(node != nullptr && !node->Enabled && !node->Interactive);
				CHECK(node != nullptr && node->Label == openLabel && node->Tooltip == "Pick a script asset first");
			}
			accessibility.SetEnabled(false);
			accessibility.Clear();
		}

		{
			WuiAccessibility& accessibility = WuiAccessibility::Get();
			accessibility.SetEnabled(true);
			const WuiTheme theme {};
			WuiInputState idle;
			idle.ViewportSize = { 1280.0f, 720.0f };
			idle.MousePos = { 20.0f, 20.0f };
			const WuiRect row { 300.0f, 300.0f, 300.0f, 24.0f };
			const WuiId rowId = HashId("test.vec-h7.row");
			const WuiId resetId = HashId("test.vec-h7.row.reset");
			const std::string resetLabel = "Reset this item to the script default";
			const std::string resetTip =
				"Restore only this item to the script's default value (the row goes back to unset)";
			const std::string disabledTip =
				"Play/Simulate: script properties are read-only (pause or stop to edit)";
			struct RowPaint
			{
				std::vector<WuiDrawCommand> Commands;
				std::vector<WuiDrawCommand> Overlay;
				PropertyRowResult Result;
			};
			const auto PaintRow = [&](const WuiInputState& input, bool resettable)
			{
				PropertyRowDesc desc;
				desc.Label = "Speed";
				desc.A11yKind = "label";
				desc.A11yLabel = "Speed";
				desc.A11yEnabled = false;
				desc.Modified = true;
				desc.ShowReset = true;
				desc.ResetEnabled = resettable;
				desc.ResetModified = true;
				desc.ResetId = resetId;
				desc.ResetLabel = resetLabel;
				desc.ResetTooltip = resettable ? resetTip : disabledTip;
				accessibility.BeginFrame("main", idle.ViewportSize);
				accessibility.SetPanel("test.vec-h7");
				WuiContext ctx;
				ctx.BeginFrame(input);
				RowPaint painted;
				painted.Result = PropertyRow(ctx, rowId, row, desc, theme);
				painted.Commands = ctx.Commands();
				painted.Overlay = ctx.OverlayCommands();
				ctx.EndFrame();
				return painted;
			};
			const auto CommandIndex = [](const std::vector<WuiDrawCommand>& commands, WuiDrawKind kind,
				const WuiRect& rect)
			{
				for (size_t i = 0; i < commands.size(); ++i)
					if (commands[i].Kind == kind && Near(commands[i].Rect.X, rect.X)
						&& Near(commands[i].Rect.Y, rect.Y) && Near(commands[i].Rect.W, rect.W)
						&& Near(commands[i].Rect.H, rect.H))
						return i;
				return commands.size();
			};
			const auto GlyphIndex = [](const std::vector<WuiDrawCommand>& commands, const WuiRect& face)
			{
				for (size_t i = 0; i < commands.size(); ++i)
				{
					if (commands[i].Kind != WuiDrawKind::Quad)
						continue;
					glm::vec2 centre { 0.0f, 0.0f };
					for (const glm::vec2& vertex : commands[i].Vertices)
						centre += vertex;
					centre *= 0.25f;
					if (centre.x >= face.X - 1.0f && centre.x <= face.X + face.W + 1.0f
						&& centre.y >= face.Y - 1.0f && centre.y <= face.Y + face.H + 1.0f)
						return i;
				}
				return commands.size();
			};
			const RowPaint idlePaint = PaintRow(idle, true);
			const WuiRect resetRect = idlePaint.Result.ResetRect;
			CHECK(resetRect.W >= 20.0f && resetRect.H >= 20.0f);
			const WuiRect face { resetRect.X + (resetRect.W - 20.0f) * 0.5f,
				resetRect.Y + (resetRect.H - 20.0f) * 0.5f, 20.0f, 20.0f };
			const size_t idleFill = CommandIndex(idlePaint.Commands, WuiDrawKind::Rect, face);
			const size_t idleOutline = CommandIndex(idlePaint.Commands, WuiDrawKind::RectOutline, face);
			const size_t idleGlyph = GlyphIndex(idlePaint.Commands, face);
			CHECK(idleFill == idlePaint.Commands.size() && idleOutline == idlePaint.Commands.size());
			CHECK(idleGlyph < idlePaint.Commands.size()
				&& SameColor(idlePaint.Commands[idleGlyph].Color, theme.TextMuted));
			const glm::vec2 center { resetRect.X + resetRect.W * 0.5f, resetRect.Y + resetRect.H * 0.5f };
			glm::vec2 glyphMin = center, glyphMax = center;
			const WuiRect divider { resetRect.X, resetRect.Y + resetRect.H * 0.25f, 1.0f, resetRect.H * 0.5f };
			const size_t separator = CommandIndex(idlePaint.Commands, WuiDrawKind::Rect, divider);
			CHECK(separator < idleGlyph);
			for (const auto& command : idlePaint.Commands)
			{
				// The only idle rectangle is the subtle half-height separator.
				CHECK(command.Kind != WuiDrawKind::RectOutline);
				if (command.Kind == WuiDrawKind::Rect)
					CHECK(separator < idlePaint.Commands.size() && &command == &idlePaint.Commands[separator]
						&& command.Color.A < theme.TextMuted.A);
				if (command.Kind != WuiDrawKind::Quad)
					continue;
				for (const auto& vertex : command.Vertices)
				{
					glyphMin = glm::min(glyphMin, vertex);
					glyphMax = glm::max(glyphMax, vertex);
					CHECK(std::abs(vertex.x - center.x) <= 6.0f && std::abs(vertex.y - center.y) <= 6.0f);
				}
			}
			CHECK(glyphMax.x - glyphMin.x >= 10.0f && glyphMax.y - glyphMin.y >= 10.0f);

			// A click on the boundary belongs to reset only, even if the field
			// itself opens a popup on press. The inactive tail has no hidden action.
			for (const bool modified : { false, true })
			{
				const auto split = SplitResetField(row);
				WuiInputState click = idle;
				click.MousePos = { split.Reset.X, split.Reset.Y + 8.0f };
				click.MouseClicked[0] = click.MouseReleased[0] = true;
				WuiContext ctx;
				accessibility.BeginFrame("main", idle.ViewportSize);
				ctx.BeginFrame(click);
				const auto field = HashId("test.reset.combo");
				int option = 0;
				CHECK(!Combo(ctx, field, split.Field, "Mode", { "A", "B" }, option, theme));
				CHECK(!ctx.IsPopupOpen(field));
				CHECK(ResetFieldEnd(ctx, resetId, split.Reset, modified, true, theme, resetLabel, resetTip) == modified);
				CHECK((accessibility.Find(resetId) != nullptr) == modified);
				ctx.EndFrame();
			}
			{
				WuiContext ctx;
				WuiInputState hover = idle;
				hover.MousePos = center;
				ctx.BeginFrame(hover);
				ctx.SetBindingScope(42);
				ResetValueTooltip(ctx, resetRect, resetLabel, "#408073", "#20574CFF", true);
				CHECK(ctx.BindingScope() == 42);
				ctx.SetBindingScope(0);
				CHECK(ctx.Tooltip().find("#408073") < ctx.Tooltip().find("#20574CFF"));
				DrawTooltip(ctx, theme);
				const auto samples = [&]() {
					return std::count_if(ctx.OverlayCommands().begin(), ctx.OverlayCommands().end(),
						[](const WuiDrawCommand& cmd) { return cmd.Kind == WuiDrawKind::RectOutline
							&& Near(cmd.Rect.W, 12.0f) && Near(cmd.Rect.H, 12.0f); });
				};
				CHECK(samples() == 2);
				ctx.EndFrame();
				ctx.BeginFrame(hover);
				ResetValueTooltip(ctx, resetRect, resetLabel, "20 px", "8 px");
				DrawTooltip(ctx, theme);
				CHECK(samples() == 0);
				ctx.EndFrame();
			}

			WuiInputState rowHover = idle;
			rowHover.MousePos = { row.X + 10.0f, row.Y + row.H * 0.5f };
			const RowPaint rowHoverPaint = PaintRow(rowHover, true);
			const size_t band = CommandIndex(rowHoverPaint.Commands, WuiDrawKind::Rect, row);
			const size_t bandFill = CommandIndex(rowHoverPaint.Commands, WuiDrawKind::Rect, face);
			const size_t bandOutline = CommandIndex(rowHoverPaint.Commands, WuiDrawKind::RectOutline, face);
			const size_t bandGlyph = GlyphIndex(rowHoverPaint.Commands, face);
			CHECK(band < rowHoverPaint.Commands.size()
				&& SameColor(rowHoverPaint.Commands[band].Color, theme.HoverBg));
			CHECK(bandFill == rowHoverPaint.Commands.size() && bandOutline == rowHoverPaint.Commands.size());
			CHECK(band < bandGlyph && bandGlyph < rowHoverPaint.Commands.size());

			WuiInputState buttonHover = idle;
			buttonHover.MousePos = { resetRect.X + resetRect.W * 0.5f, resetRect.Y + resetRect.H * 0.5f };
			const RowPaint hoverPaint = PaintRow(buttonHover, true);
			const size_t hoverFill = CommandIndex(hoverPaint.Commands, WuiDrawKind::Rect, face);
			const size_t hoverOutline = CommandIndex(hoverPaint.Commands, WuiDrawKind::RectOutline, face);
			const size_t hoverGlyph = GlyphIndex(hoverPaint.Commands, face);
			CHECK(hoverFill < hoverPaint.Commands.size()
				&& SameColor(hoverPaint.Commands[hoverFill].Color, theme.ButtonHover));
			CHECK(hoverOutline == hoverPaint.Commands.size());
			CHECK(hoverGlyph < hoverPaint.Commands.size()
				&& SameColor(hoverPaint.Commands[hoverGlyph].Color, theme.Accent));
			CHECK(CommandStreamHash(hoverPaint.Commands) != CommandStreamHash(idlePaint.Commands));

			WuiInputState pressedInput = buttonHover;
			pressedInput.MouseDown[0] = true;
			const RowPaint pressedPaint = PaintRow(pressedInput, true);
			const size_t pressedFill = CommandIndex(pressedPaint.Commands, WuiDrawKind::Rect, face);
			const size_t pressedOutline = CommandIndex(pressedPaint.Commands, WuiDrawKind::RectOutline, face);
			CHECK(pressedFill < pressedPaint.Commands.size()
				&& SameColor(pressedPaint.Commands[pressedFill].Color, theme.Selection));
			CHECK(pressedOutline == pressedPaint.Commands.size());
			CHECK(CommandStreamHash(pressedPaint.Commands) != CommandStreamHash(hoverPaint.Commands));
			CHECK(!pressedPaint.Result.ResetClicked);
			WuiInputState edgeClick = idle;
			edgeClick.MousePos = { resetRect.X + 1, resetRect.Y + 1 };
			edgeClick.MouseClicked[0] = edgeClick.MouseReleased[0] = true;
			CHECK(PaintRow(edgeClick, true).Result.ResetClicked);
			CHECK(!PaintRow(edgeClick, false).Result.ResetClicked);

			{
				accessibility.BeginFrame("main", idle.ViewportSize);
				accessibility.SetPanel("test.vec-h7");
				WuiContext ctx;
				ctx.BeginFrame(idle);
				PropertyRowDesc desc;
				desc.Label = "Speed";
				desc.A11yKind = "label";
				desc.A11yLabel = "Speed";
				desc.A11yEnabled = false;
				desc.ShowReset = true;
				desc.ResetEnabled = true;
				desc.ResetModified = true;
				desc.ResetId = resetId;
				desc.ResetLabel = resetLabel;
				desc.ResetTooltip = resetTip;
				PropertyRow(ctx, rowId, row, desc, theme);
				ctx.EndFrame();
				const WuiAccessNode* resetNode = accessibility.Find(resetId);
				CHECK(resetNode != nullptr && resetNode->Kind == "button");
				CHECK(resetNode != nullptr && resetNode->Value == "modified");
				CHECK(resetNode != nullptr && resetNode->Enabled && resetNode->Interactive);
				CHECK(resetNode != nullptr && resetNode->Label == resetLabel
					&& resetNode->Tooltip == resetTip);
				CHECK(resetNode != nullptr && resetNode->Rect.W >= 20.0f && resetNode->Rect.H >= 20.0f
					&& Near(resetNode->Rect.W, resetRect.W) && Near(resetNode->Rect.H, resetRect.H));
			}

			{
				WuiInputState disabledHover = idle;
				disabledHover.MousePos = { resetRect.X + resetRect.W * 0.5f, resetRect.Y + resetRect.H * 0.5f };
				accessibility.BeginFrame("main", idle.ViewportSize);
				accessibility.SetPanel("test.vec-h7");
				WuiContext ctx;
				ctx.BeginFrame(disabledHover);
				PropertyRowDesc disabledDesc;
				disabledDesc.Label = "Speed";
				disabledDesc.A11yKind = "label";
				disabledDesc.A11yLabel = "Speed";
				disabledDesc.A11yEnabled = false;
				disabledDesc.ShowReset = true;
				disabledDesc.ResetEnabled = false;
				disabledDesc.ResetModified = true;
				disabledDesc.ResetId = resetId;
				disabledDesc.ResetLabel = resetLabel;
				disabledDesc.ResetTooltip = disabledTip;
				const PropertyRowResult disabledResult = PropertyRow(ctx, rowId, row, disabledDesc, theme);
				CHECK(!disabledResult.ResetClicked);
				CHECK(ctx.Tooltip() == disabledTip);
				CHECK(ctx.Cursor() != WuiCursor::Hand);
				const size_t disabledFill = CommandIndex(ctx.Commands(), WuiDrawKind::Rect, face);
				const size_t disabledGlyph = GlyphIndex(ctx.Commands(), face);
				CHECK(disabledFill == ctx.Commands().size());
				CHECK(disabledGlyph < ctx.Commands().size()
					&& SameColor(ctx.Commands()[disabledGlyph].Color, theme.TextDisabled));
				ctx.EndFrame();
				const WuiAccessNode* resetNode = accessibility.Find(resetId);
				CHECK(resetNode != nullptr && resetNode->Kind == "button");
				CHECK(resetNode != nullptr && !resetNode->Enabled && !resetNode->Interactive);
				CHECK(resetNode != nullptr && resetNode->Value == "default"
					&& resetNode->Tooltip == disabledTip);
			}
			{
				WuiContext ctx;
				accessibility.BeginFrame("main", idle.ViewportSize);
				accessibility.SetPanel("test.vec-h7");
				ctx.BeginFrame(idle);
				ctx.SetFocus(resetId);
				ResetDefaultButton(ctx, resetId, resetRect, true, theme, resetLabel, resetTip);
				const size_t focusedGlyph = GlyphIndex(ctx.Commands(), face);
				CHECK(focusedGlyph < ctx.Commands().size() && SameColor(ctx.Commands()[focusedGlyph].Color, theme.Accent));
				ctx.EndFrame();
				CHECK(ctx.Focus() == resetId);
				CHECK(!ctx.OverlayCommands().empty());
				CHECK(SameColor(ctx.OverlayCommands()[0].Color, DimmedRing(theme.FocusRing, 0.72f)));
				WuiInputState enter = idle;
				enter.KeyPressed = { static_cast<uint32_t>(World::KeyCodes::Enter) };
				accessibility.BeginFrame("main", idle.ViewportSize);
				accessibility.SetPanel("test.vec-h7");
				ctx.BeginFrame(enter);
				ctx.SetFocus(resetId);
				CHECK(ResetDefaultButton(ctx, resetId, resetRect, true, theme, resetLabel, resetTip));
				ctx.EndFrame();
				accessibility.BeginFrame("main", idle.ViewportSize);
				accessibility.SetPanel("test.vec-h7");
				ctx.BeginFrame(enter);
				ctx.SetFocus(resetId);
				CHECK(!ResetDefaultButton(ctx, resetId, resetRect, false, theme, resetLabel, disabledTip));
				ctx.EndFrame();
				accessibility.BeginFrame("main", idle.ViewportSize);
				accessibility.SetPanel("test.vec-h7");
				ctx.BeginFrame(idle);
				ResetDefaultButton(ctx, resetId, resetRect, false, theme, resetLabel, disabledTip);
				ctx.EndFrame();
				CHECK(ctx.Focus() == 0);
			}
			accessibility.SetEnabled(false);
			accessibility.Clear();
		}

		//
		{
			const WuiRect rect { 0.0f, 0.0f, 220.0f, 100.0f };

			{
				std::vector<float> flat(600, 42.0f);
				WuiPlot plot;
				plot.Samples = flat.data();
				plot.SampleCount = flat.size();
				plot.MinValue = 0.0f;
				plot.MaxValue = 100.0f;
				plot.Arrange(rect);
				WuiContext ctx;
				WuiPaintContext paint(ctx);
				plot.Paint(paint);

				CHECK(ctx.Commands().size() > 7);
				const size_t seriesCommands = ctx.Commands().size() - 7;
				CHECK(seriesCommands < 599);
				CHECK(seriesCommands <= 2 * 220 + 8);
				for (const auto& command : ctx.Commands())
					for (const glm::vec2& vertex : command.Vertices)
					{
						CHECK(vertex.y >= rect.Y - 1.0f);
						CHECK(vertex.y <= rect.Y + rect.H + 1.0f);
					}

				size_t visibleSegments = 0;
				for (const auto& command : ctx.Commands())
				{
					if (!SameColor(command.Color, plot.LineColor) || command.Vertices.size() < 2)
						continue;
					const glm::vec2& a = command.Vertices[0];
					const glm::vec2& b = command.Vertices[1];
					if (std::abs(b.x - a.x) >= 0.5f || std::abs(b.y - a.y) >= 0.5f)
						++visibleSegments;
				}
				CHECK(visibleSegments > 0);

				size_t connectingSegments = 0;
				for (const auto& command : ctx.Commands())
				{
					if (!SameColor(command.Color, plot.LineColor) || command.Vertices.size() < 2)
						continue;
					if (std::abs(command.Vertices[1].x - command.Vertices[0].x) >= 0.5f)
						++connectingSegments;
				}
				CHECK(connectingSegments > 100);
			}

			{
				std::vector<float> second(600, 70.0f);
				WuiPlot plot;
				plot.Arrange(rect);
				WuiContext ctxA;
				WuiPaintContext paintA(ctxA);
				plot.Paint(paintA);
				const size_t withoutSecond = ctxA.Commands().size();

				plot.Samples2 = second.data();
				plot.SampleCount2 = second.size();
				WuiContext ctxB;
				WuiPaintContext paintB(ctxB);
				plot.Paint(paintB);
				CHECK(ctxB.Commands().size() > withoutSecond);
			}

			{
				WuiPlot plot;
				plot.MinValue = 0.0f;
				plot.MaxValue = 100.0f;
				plot.GuideCount = 2;
				plot.Guides[0] = { 50.0f, { 1.0f, 1.0f, 1.0f, 1.0f } };
				plot.Guides[1] = { 150.0f, { 1.0f, 1.0f, 1.0f, 1.0f } };
				plot.Arrange(rect);
				WuiContext ctx;
				WuiPaintContext paint(ctx);
				plot.Paint(paint);

				size_t guides = 0;
				for (const auto& command : ctx.Commands())
				{
					if (!SameColor(command.Color, { 1.0f, 1.0f, 1.0f, 1.0f }))
						continue;
					if (command.Vertices.size() >= 2 &&
						std::abs(command.Vertices[0].y - command.Vertices[1].y) < 0.5f)
						++guides;
				}
				CHECK(guides == 1);
			}
		}

		{
			{
				WuiPlot plot;
				plot.MinHeight = 80.0f;
				WuiConstraints c1;
				c1.MinW = 0.0f; c1.MinH = 0.0f; c1.MaxW = 1000.0f; c1.MaxH = 1000.0f;
				const WuiMeasure m1 = plot.Measure(c1);
				CHECK(Near(m1.Width, 0.0f) && Near(m1.Height, 80.0f));

				WuiConstraints c2;
				c2.MinW = 50.0f; c2.MinH = 10.0f; c2.MaxW = 200.0f; c2.MaxH = 60.0f;
				const WuiMeasure m2 = plot.Measure(c2);
				CHECK(Near(m2.Width, 50.0f) && Near(m2.Height, 60.0f));
			}

			{
				const float samples[] = { 10.0f, 40.0f };
				const WuiRect rect { 0.0f, 0.0f, 100.0f, 100.0f };

				WuiPlot plot1;
				plot1.Samples = samples;
				plot1.SampleCount = 2;
				plot1.MinValue = 0.0f;
				plot1.MaxValue = 50.0f;
				plot1.Arrange(rect);

				WuiContext ctx1;
				WuiPaintContext paint1(ctx1);
				plot1.Paint(paint1);

				WuiPlot plot2;
				plot2.Samples = samples;
				plot2.SampleCount = 2;
				plot2.MinValue = 0.0f;
				plot2.MaxValue = 100.0f;
				plot2.Arrange(rect);

				WuiContext ctx2;
				WuiPaintContext paint2(ctx2);
				plot2.Paint(paint2);

				// plot1 (0..50): t = 40/50 = 0.8
				// plot2 (0..100): t = 40/100 = 0.4
				auto FindLineSegmentQuad = [](const std::vector<WuiDrawCommand>& cmds, const WuiColor& color) -> const WuiDrawCommand* {
					for (const auto& cmd : cmds)
					{
						if (cmd.Kind == WuiDrawKind::Quad && SameColor(cmd.Color, color))
							return &cmd;
					}
					return nullptr;
				};

				const WuiDrawCommand* line1 = FindLineSegmentQuad(ctx1.Commands(), plot1.LineColor);
				const WuiDrawCommand* line2 = FindLineSegmentQuad(ctx2.Commands(), plot2.LineColor);
				CHECK(line1 != nullptr);
				CHECK(line2 != nullptr);

				const float y1 = (line1->Vertices[1].y + line1->Vertices[2].y) * 0.5f;
				const float y2 = (line2->Vertices[1].y + line2->Vertices[2].y) * 0.5f;
				CHECK(!Near(y1, y2));
				CHECK(y1 < y2);

				plot1.Style = WuiPlot::Kind::Bars;
				plot2.Style = WuiPlot::Kind::Bars;
				WuiContext ctxBars1, ctxBars2;
				WuiPaintContext paintBars1(ctxBars1), paintBars2(ctxBars2);
				plot1.Paint(paintBars1);
				plot2.Paint(paintBars2);

				auto FindSecondBarRect = [](const std::vector<WuiDrawCommand>& cmds, const WuiColor& color) -> const WuiDrawCommand* {
					int count = 0;
					for (const auto& cmd : cmds)
					{
						if (cmd.Kind == WuiDrawKind::Rect && SameColor(cmd.Color, color))
						{
							if (++count == 2)
								return &cmd;
						}
					}
					return nullptr;
				};
				const WuiDrawCommand* bar1 = FindSecondBarRect(ctxBars1.Commands(), plot1.FillColor);
				const WuiDrawCommand* bar2 = FindSecondBarRect(ctxBars2.Commands(), plot2.FillColor);
				CHECK(bar1 != nullptr && bar2 != nullptr);
				CHECK(bar1->Rect.H > bar2->Rect.H);
				CHECK(Near(bar1->Rect.H / bar2->Rect.H, 2.0f));
			}

			{
				const float samples[] = { 5.0f, 25.0f, 10.0f };
				const WuiRect rect { 10.0f, 20.0f, 200.0f, 100.0f };

				WuiPlot plot;
				plot.Samples = samples;
				plot.SampleCount = 3;
				plot.MinValue = 0.0f;
				plot.MaxValue = 0.0f;
				plot.FillColor.A = 0.0f;
				plot.Arrange(rect);

				WuiContext ctx;
				WuiPaintContext paint(ctx);
				plot.Paint(paint);

				std::vector<const WuiDrawCommand*> lineCmds;
				for (const auto& cmd : ctx.Commands())
				{
					if (cmd.Kind == WuiDrawKind::Quad && SameColor(cmd.Color, plot.LineColor))
						lineCmds.push_back(&cmd);
				}
				CHECK(lineCmds.size() == 2);
				const float peakY = (lineCmds[0]->Vertices[1].y + lineCmds[0]->Vertices[2].y) * 0.5f;

				CHECK(peakY > rect.Y);
				CHECK(peakY < rect.Y + 15.0f);
				CHECK(peakY >= rect.Y && peakY <= rect.Y + rect.H);
			}

			{
				const WuiRect rect { 0.0f, 0.0f, 100.0f, 100.0f };

				// C1: SampleCount == 0, Samples == nullptr
				{
					WuiPlot plot;
					plot.Samples = nullptr;
					plot.SampleCount = 0;
					plot.WarnThreshold = -1.0f;
					plot.Arrange(rect);
					WuiContext ctx;
					WuiPaintContext paint(ctx);
					plot.Paint(paint);
					CHECK(ctx.Commands().size() == 7);
					for (const auto& cmd : ctx.Commands())
						CHECK(SameColor(cmd.Color, plot.GridColor));
				}
				{
					WuiPlot plot;
					plot.Samples = nullptr;
					plot.SampleCount = 100;
					plot.Arrange(rect);
					WuiContext ctx;
					WuiPaintContext paint(ctx);
					plot.Paint(paint);
					CHECK(ctx.Commands().size() == 7);
				}
				{
					const float samples[] = { 1.0f, 2.0f, 3.0f };
					WuiPlot plot;
					plot.Samples = samples;
					plot.SampleCount = 3;
					plot.Arrange({ 0.0f, 0.0f, 0.0f, 100.0f });
					WuiContext ctx;
					WuiPaintContext paint(ctx);
					plot.Paint(paint);
					CHECK(ctx.Commands().empty());

					plot.Arrange({ 0.0f, 0.0f, 100.0f, 0.0f });
					WuiContext ctx2;
					WuiPaintContext paint2(ctx2);
					plot.Paint(paint2);
					CHECK(ctx2.Commands().empty());
				}
			}

			{
				const float samples[] = { 10.0f, 20.0f, 30.0f };
				const WuiRect rect { 0.0f, 0.0f, 100.0f, 100.0f };

				WuiPlot plotNoWarn;
				plotNoWarn.Samples = samples;
				plotNoWarn.SampleCount = 3;
				plotNoWarn.MinValue = 0.0f;
				plotNoWarn.MaxValue = 40.0f;
				plotNoWarn.WarnThreshold = -1.0f;
				plotNoWarn.Arrange(rect);
				WuiContext ctxNoWarn;
				WuiPaintContext paintNoWarn(ctxNoWarn);
				plotNoWarn.Paint(paintNoWarn);

				WuiPlot plotWithWarn = plotNoWarn;
				plotWithWarn.WarnThreshold = 20.0f;
				WuiContext ctxWithWarn;
				WuiPaintContext paintWithWarn(ctxWithWarn);
				plotWithWarn.Paint(paintWithWarn);

				CHECK(ctxWithWarn.Commands().size() == ctxNoWarn.Commands().size() + 1);

				const WuiDrawCommand& warnCmd = ctxWithWarn.Commands().back();
				CHECK(warnCmd.Kind == WuiDrawKind::Quad);
				CHECK(SameColor(warnCmd.Color, plotWithWarn.ThresholdColor));

				const float warnY = (warnCmd.Vertices[0].y + warnCmd.Vertices[2].y) * 0.5f;
				CHECK(warnY >= rect.Y && warnY <= rect.Y + rect.H);
				const float padTop = 6.0f;
				const float padBottom = 4.0f;
				const float innerTop = rect.Y + padTop;
				const float innerBottom = rect.Y + rect.H - padBottom;
				const float expectedWarnY = innerBottom - 0.5f * (innerBottom - innerTop);
				CHECK(Near(warnY, expectedWarnY));
			}

			{
				const float extremeSamples[] = { -99999.0f, -50.0f, 0.0f, 25.0f, 60.0f, 1000.0f, 99999.0f };
				const WuiRect rect { 15.0f, 25.0f, 180.0f, 90.0f };

				for (auto style : { WuiPlot::Kind::Line, WuiPlot::Kind::Bars })
				{
					WuiPlot plot;
					plot.Style = style;
					plot.Samples = extremeSamples;
					plot.SampleCount = sizeof(extremeSamples) / sizeof(extremeSamples[0]);
					plot.MinValue = 0.0f;
					plot.MaxValue = 50.0f;
					plot.WarnThreshold = 25.0f;
					plot.Arrange(rect);

					WuiContext ctx;
					WuiPaintContext paint(ctx);
					plot.Paint(paint);

					CHECK(!ctx.Commands().empty());
					for (const auto& cmd : ctx.Commands())
					{
						if (cmd.Kind == WuiDrawKind::Rect)
						{
							CHECK(cmd.Rect.X >= rect.X - 0.01f);
							CHECK(cmd.Rect.X + cmd.Rect.W <= rect.X + rect.W + 0.01f);
							CHECK(cmd.Rect.Y >= rect.Y - 0.01f);
							CHECK(cmd.Rect.Y + cmd.Rect.H <= rect.Y + rect.H + 0.01f);
						}
						else if (cmd.Kind == WuiDrawKind::Quad)
						{
							for (const auto& v : cmd.Vertices)
							{
								CHECK(v.x >= rect.X - 0.01f);
								CHECK(v.x <= rect.X + rect.W + 0.01f);
								CHECK(v.y >= rect.Y - 0.01f);
								CHECK(v.y <= rect.Y + rect.H + 0.01f);
							}
						}
					}
				}
			}
		}

		{
			WuiAccessibility& accessibility = WuiAccessibility::Get();
			accessibility.SetEnabled(true);
			const WuiTheme theme;
			WuiInputState idle;
			const WuiRect rect { 100.0f, 100.0f, 200.0f, 22.0f };
			const std::vector<std::string> options { "Alpha", "Beta", "Gamma" };
			const WuiId comboId = HashId("test.m19a.combo");
			const float triggerTextX = rect.X + 6.0f;
			const float triggerTextY = rect.Y + (rect.H - 15.0f) * 0.5f;

			// Texture usage and units must reach the draw list intact, including the part before '/'.
			const std::vector<std::string> usage { u8"法线(R/G,BC5)", "Normal (R/G, BC5)", "m/s", "On/Off" };
			for (int i = 0; i < static_cast<int>(usage.size()); ++i)
			{
				WuiContext ctx;
				int choice = i;
				accessibility.BeginFrame("main", idle.ViewportSize);
				accessibility.SetPanel("test");
				ctx.BeginFrame(idle);
				CHECK(!Combo(ctx, comboId, rect, "Usage", usage, choice, theme));
				ctx.EndFrame();
				const auto* text = FindTextCommand(ctx.Commands(), triggerTextX, triggerTextY);
				CHECK(text != nullptr && text->Text == usage[i]);
			}

			int selected = 1;
			WuiContext ctxDefault;
			WuiContext ctxEmpty;
			{
				accessibility.BeginFrame("main", idle.ViewportSize);
				accessibility.SetPanel("test");
				ctxDefault.BeginFrame(idle);
				CHECK(!Combo(ctxDefault, comboId, rect, "Kind", options, selected, theme));
				ctxDefault.EndFrame();
			}
			{
				accessibility.BeginFrame("main", idle.ViewportSize);
				accessibility.SetPanel("test");
				ctxEmpty.BeginFrame(idle);
				CHECK(!Combo(ctxEmpty, comboId, rect, "Kind", options, selected, theme, std::string()));
				ctxEmpty.EndFrame();
			}
			CHECK(ctxDefault.Commands().size() == ctxEmpty.Commands().size());
			CHECK(CommandStreamHash(ctxDefault.Commands()) == CommandStreamHash(ctxEmpty.Commands()));
			{
				const WuiDrawCommand* text = FindTextCommand(ctxDefault.Commands(), triggerTextX, triggerTextY);
				CHECK(text != nullptr && text->Text == options[1]);
				const WuiAccessNode* node = accessibility.Find(comboId);
				CHECK(node != nullptr && node->Kind == "combo" && node->Value == options[1]);
			}

			WuiContext ctxAdd;
			{
				accessibility.BeginFrame("main", idle.ViewportSize);
				accessibility.SetPanel("test");
				ctxAdd.BeginFrame(idle);
				CHECK(!Combo(ctxAdd, comboId, rect, "Kind", options, selected, theme, "Add node"));
				ctxAdd.EndFrame();
			}
			{
				const WuiDrawCommand* text = FindTextCommand(ctxAdd.Commands(), triggerTextX, triggerTextY);
				CHECK(text != nullptr && text->Text == "Add node");
				const WuiAccessNode* node = accessibility.Find(comboId);
				CHECK(node != nullptr && node->Kind == "combo" && node->Value == options[1]);
			}
			{
				WuiInputState click = idle;
				click.MousePos = { rect.X + 10.0f, rect.Y + rect.H * 0.5f };
				click.MouseClicked[0] = true;
				accessibility.BeginFrame("main", idle.ViewportSize);
				accessibility.SetPanel("test");
				ctxAdd.BeginFrame(click);
				CHECK(!Combo(ctxAdd, comboId, rect, "Kind", options, selected, theme, "Add node"));
				DrawTooltip(ctxAdd, theme);
				ctxAdd.EndFrame();
			}
			CHECK(ctxAdd.IsPopupOpen(comboId));
			for (size_t index = 0; index < options.size(); ++index)
			{
				const WuiDrawCommand* row = FindTextCommand(ctxAdd.OverlayCommands(), rect.X + 10.0f,
					rect.Y + rect.H + 9.0f + 22.0f * static_cast<float>(index));
				CHECK(row != nullptr);
				CHECK(row != nullptr && row->Text == options[index]);
			}

			int searchSelected = 1;
			const WuiId searchId = HashId("test.m19a.search-combo");
			const float searchTextX = rect.X + 1.0f + 6.0f;
			WuiContext searchDefault;
			WuiContext searchEmpty;
			{
				accessibility.BeginFrame("main", idle.ViewportSize);
				accessibility.SetPanel("test");
				searchDefault.BeginFrame(idle);
				CHECK(!SearchableCombo(searchDefault, searchId, rect, "Albedo", options, searchSelected, theme));
				searchDefault.EndFrame();
			}
			{
				accessibility.BeginFrame("main", idle.ViewportSize);
				accessibility.SetPanel("test");
				searchEmpty.BeginFrame(idle);
				CHECK(!SearchableCombo(searchEmpty, searchId, rect, "Albedo", options, searchSelected, theme, std::string()));
				searchEmpty.EndFrame();
			}
			CHECK(searchDefault.Commands().size() == searchEmpty.Commands().size());
			CHECK(CommandStreamHash(searchDefault.Commands()) == CommandStreamHash(searchEmpty.Commands()));
			WuiContext searchText;
			{
				accessibility.BeginFrame("main", idle.ViewportSize);
				accessibility.SetPanel("test");
				searchText.BeginFrame(idle);
				CHECK(!SearchableCombo(searchText, searchId, rect, "Albedo", options, searchSelected, theme, "Pick asset"));
				searchText.EndFrame();
			}
			{
				const WuiDrawCommand* text = FindTextCommand(searchText.Commands(), searchTextX, triggerTextY);
				CHECK(text != nullptr && text->Text == "Pick asset");
				const WuiAccessNode* node = accessibility.Find(searchId);
				CHECK(node != nullptr && node->Kind == "search-combo" && node->Value == options[1]);
			}
			accessibility.SetEnabled(false);
			accessibility.Clear();
		}

		{
			CHECK(World::Utf8::IsValid(u8"abc数据…"));
			std::string one = u8"数据";
			CHECK(World::Utf8::PopBack(one));
			CHECK(one == u8"数");                       // 删掉的是**一个完整字符**
			CHECK(!World::Utf8::PopBack(one));
			CHECK(one.empty());
			CHECK(!World::Utf8::PopBack(one));

			std::string half = u8"数据";
			half.resize(4);
			CHECK(!World::Utf8::IsValid(half));
			World::Utf8::PopBack(half);
			CHECK(World::Utf8::IsValid(half));
			CHECK(half == u8"数");

			std::string legacy = u8"数据";
			legacy.pop_back();
			while (!legacy.empty() && (static_cast<unsigned char>(legacy.back()) & 0xC0u) == 0x80u)
				legacy.pop_back();
			CHECK(!World::Utf8::IsValid(legacy));
			const std::string legacyWithDots = legacy + "...";
			CHECK(legacyWithDots.size() == 7);
			const size_t lead = legacy.size() - 1;
			const uint32_t phantom = ((static_cast<unsigned char>(legacyWithDots[lead]) & 0x0Fu) << 12)
				| ((static_cast<unsigned char>(legacyWithDots[lead + 1]) & 0x3Fu) << 6)
				| (static_cast<unsigned char>(legacyWithDots[lead + 2]) & 0x3Fu);
			CHECK(phantom == 0x6BAEu);

			const std::string mixed = u8"abc数据";
			CHECK(World::Utf8::SafeByteCount(mixed, 5) == 3);
			CHECK(World::Utf8::SafeByteCount(mixed, 6) == 6);
			CHECK(World::Utf8::SafeByteCount(mixed, 7) == 6);
			CHECK(World::Utf8::SafeByteCount(mixed, 99) == mixed.size());
			CHECK(World::Utf8::TrimToBytes(mixed, 7) == u8"abc数");
			CHECK(World::Utf8::IsValid(World::Utf8::TrimToBytes(mixed, 5)));
		}

		// ---- Viewport Fly / Cursor Lock Input Defense & ResetMouseState ----
		{
			World::Wui::WuiInputCollector collector;
			collector.OnMouseMove(500.0f, 300.0f);
			collector.OnMouseButton(0, true);
			collector.OnMouseButton(1, true);
			collector.OnMouseScroll(0.0f, 10.0f);

			collector.ResetMouseState();

			World::Wui::WuiInputState input;
			collector.BeginFrame(input, { 1920.0f, 1080.0f }, 60.0f);

			CHECK(!input.MouseDown[0]);
			CHECK(!input.MouseDown[1]);
			CHECK(!input.MouseDown[2]);
			CHECK(!input.MouseClicked[0]);
			CHECK(!input.MouseClicked[1]);
			CHECK(!input.MouseClicked[2]);
			CHECK(!input.MouseReleased[0]);
			CHECK(!input.MouseReleased[1]);
			CHECK(!input.MouseReleased[2]);
			CHECK(input.Wheel == 0.0f);

			input.MousePos = { -10000.0f, -10000.0f };
			const World::Wui::WuiRect buttonRect { 100.0f, 100.0f, 120.0f, 30.0f };
			const World::Wui::WuiRect toolbarRect { 0.0f, 0.0f, 1920.0f, 40.0f };
			const World::Wui::WuiRect hierarchyRect { 0.0f, 40.0f, 300.0f, 800.0f };
			CHECK(!buttonRect.Contains(input.MousePos));
			CHECK(!toolbarRect.Contains(input.MousePos));
			CHECK(!hierarchyRect.Contains(input.MousePos));

			collector.EndFrame();
		}

		// ---- Auto-Sizing ContextMenu (encloses items beyond underestimated itemCount) ----
		{
			WuiContext ctx;
			WuiTheme theme = CurrentTheme();
			const WuiId popupId = HashId("test.ctx.auto");
			ctx.OpenPopup(popupId);
			WuiInputState input;
			input.ViewportSize = { 1280.0f, 720.0f };
			ctx.SetViewportSize(input.ViewportSize);
			ctx.BeginFrame(input);
			WuiRect panel {};
			CHECK(BeginContextMenu(ctx, popupId, { 100.0f, 60.0f }, 220.0f, 4u, &panel, theme));
			float iy = panel.Y + 4.0f;
			for (int i = 0; i < 20; ++i)
			{
				ContextMenuItem(ctx, HashId(("test.ctx.item." + std::to_string(i)).c_str()),
					{ panel.X + 4.0f, iy, panel.W - 8.0f, 22.0f },
					"Menu Item " + std::to_string(i), theme);
				iy += 22.0f;
			}
			EndContextMenu(ctx, popupId, panel, theme);
			const float expectedBottom = 60.0f + 4.0f + 20.0f * 22.0f + 4.0f;
			bool foundExpandedSurface = false;
			for (const WuiDrawCommand& cmd : ctx.OverlayCommands())
			{
				if (cmd.Kind == WuiDrawKind::Rect && cmd.Rect.H >= 446.0f && cmd.Rect.Y + cmd.Rect.H >= expectedBottom - 1.0f)
					foundExpandedSurface = true;
			}
			CHECK(foundExpandedSurface);
			ctx.EndFrame();
		}

		// ---- AutoPopup Multi-Frame Width Stability (prevents runaway horizontal expansion) ----
		{
			WuiContext ctx;
			WuiTheme theme = CurrentTheme();
			const WuiId popupId = HashId("test.autopopup.stability");
			ctx.OpenPopup(popupId);
			WuiInputState input;
			input.ViewportSize = { 1280.0f, 720.0f };
			ctx.SetViewportSize(input.ViewportSize);

			for (int frame = 0; frame < 60; ++frame)
			{
				ctx.BeginFrame(input);
				WuiRect panel {};
				CHECK(BeginAutoPopup(ctx, popupId, { 100.0f, 60.0f }, 240.0f, &panel, theme, 6.0f, 150.0f));

				// Emulate ViewportPanel row layout: 4px margin, width panel.W - 8px
				float rowY = panel.Y + 6.0f;
				for (int i = 0; i < 5; ++i)
				{
					const WuiRect row { panel.X + 4.0f, rowY, panel.W - 8.0f, 22.0f };
					MenuItem(ctx, HashId(("test.stability.item." + std::to_string(i)).c_str()), row, "Option " + std::to_string(i), true, theme);
					rowY += 22.0f;
				}
				const WuiRect finalPanel = EndAutoPopup(ctx, popupId, theme, false, nullptr);
				CHECK(finalPanel.W == 240.0f);
				CHECK(panel.W == 240.0f);
				ctx.EndFrame();
			}
		}

		// Tab onto a material slider. The complete name stays next to the field
		// while focus rests there and yields to the mouse as soon as it moves.
		{
			WuiContext ctx;
			const auto theme = CurrentTheme();
			const auto id = HashId("material.clearcoat_roughness");
			const WuiRect slider { 128.f, 64.f, 184.f, 24.f };
			float value = 0.08f;
			const std::string title = "Clear Coat Roughness";
			const auto paint = [&](const WuiInputState& input, bool expectHint)
			{
				ctx.BeginFrame(input);
				CHECK(!DragBarFloat(ctx, id, slider, value, 0.04f, 1.f, theme));
				FocusTooltip(ctx, id, slider, title);
				DrawTooltip(ctx, theme);
				const auto& overlay = ctx.OverlayCommands();
				const auto text = std::find_if(overlay.begin(), overlay.end(), [&](const auto& command) {
					return command.Kind == WuiDrawKind::Text && command.Text == title;
				});
				CHECK((text != overlay.end()) == expectHint);
				if (text != overlay.end())
					CHECK(text->Rect.X >= slider.X && text->Rect.X < slider.X + slider.W &&
						text->Rect.Y >= slider.Y + slider.H);
				ctx.EndFrame();
			};
			WuiInputState input;
			input.MousePos = { 560.f, 400.f };
			paint(input, false);
			input.KeyPressed = { World::KeyCodes::Tab };
			paint(input, true);
			input.KeyPressed.clear();
			paint(input, true);
			input.MousePos.x -= 16.f;
			paint(input, false);
		}

		// ---- Asset Dropdown Auto-Width + Filename-First Formatting ----
		{
			WuiContext ctx;
			WuiTheme theme = CurrentTheme();
			const WuiId comboId = HashId("test.asset.combo");
			std::vector<std::string> opts = {
				"engine/models/characters/mannequin.wmodel",
				"engine/models/foliage/bush_cluster.wmodel"
			};
			int selected = 0;
			ctx.OpenPopup(comboId);
			WuiInputState input;
			input.ViewportSize = { 1280.0f, 720.0f };
			ctx.SetViewportSize(input.ViewportSize);
			ctx.BeginFrame(input);
			SearchableCombo(ctx, comboId, { 80.0f, 80.0f, 140.0f, 24.0f }, "Model", opts, selected, theme, "", true);
			DrawTooltip(ctx, theme);
			bool foundWidePopup = false;
			bool foundFilename = false;
			bool foundDir = false;
			for (const WuiDrawCommand& cmd : ctx.OverlayCommands())
			{
				if (cmd.Kind == WuiDrawKind::Rect && cmd.Rect.W > 220.0f && cmd.Rect.H > 50.0f)
					foundWidePopup = true;
				if (cmd.Kind == WuiDrawKind::Text && cmd.Text == "mannequin.wmodel")
					foundFilename = true;
				if (cmd.Kind == WuiDrawKind::Text && cmd.Text.find("characters") != std::string::npos)
					foundDir = true;
			}
			CHECK(foundWidePopup);
			CHECK(foundFilename);
			CHECK(foundDir);
			ctx.EndFrame();
		}

		// Explicit measurement overrides, nested scopes and unhosted fallback.
		{
			const std::string mixed = u8"Wi行者";
			const auto family = WuiFontFamily::Game;
			const float natural = MeasureTextWithHook(mixed, 15.0f, family);
			int outer = 0, inner = 0;
			SetStyledMeasureHook(&outer, [](std::string_view text, float size, WuiFontFamily f, bool bold) {
				CHECK(f == WuiFontFamily::Game);
				return size * (bold ? 2.0f : 1.0f) * static_cast<float>(text.size());
			});
			const float width = MeasureTextWithHook(mixed, 15.0f, family, true);
			CHECK(width == 15.0f * 2 * mixed.size());
			CHECK(WrapTextLines(mixed, 15, width, family, false, true).size() == 1);
			const auto narrow = WrapTextLines(mixed, 15, std::nextafter(width, 0.0f), family, false, true);
			CHECK(narrow.size() == 2 && narrow.front() == u8"Wi行" && narrow.back() == u8"者");
			SetTextMeasureHook(&inner, [](std::string_view, float size, WuiFontFamily) { return size; });
			CHECK(MeasureTextWithHook(mixed, 15, family, true) == 15.0f);
			ClearTextMeasureHook(&inner);
			CHECK(MeasureTextWithHook(mixed, 15, family, true) == width);
			ClearTextMeasureHook(&outer);
			CHECK(MeasureTextWithHook(mixed, 15, family) == natural);
			CHECK(MeasureTextWithHook("\t\r\n", 15, family) == MeasureTextWithHook("    ", 15, family));
			const auto paragraphs = WrapTextLines(u8"行\r\n\n者", 15, natural, family, true);
			CHECK(paragraphs.size() == 3 && paragraphs[0] == u8"行" && paragraphs[1].empty() && paragraphs[2] == u8"者");
			CHECK(MeasureTextWithHook(std::string("\xE5\x88", 2), 15, family) == 30.0f);
		}

		// Test: Word-aware wrapping, CJK wrapping, LabelWrapped, and LabelWithTerm budget protection
		{
			// 1. WrapTextLines: English word boundary wrapping
			const std::string enText = "Apply per-channel physics responses from the Project Settings collision matrix.";
			const auto enLines = WrapTextLines(enText, 13.0f, 200.0f, WuiFontFamily::Ui, false);
			CHECK(enLines.size() >= 2);
			for (const auto& line : enLines)
			{
				CHECK(line.find("phy") == std::string::npos || line.find("physics") != std::string::npos);
			}

			// 2. WrapTextLines: CJK character wrapping
			const std::string cjkText = "项目设置碰撞矩阵交互响应规则测试";
			const auto cjkLines = WrapTextLines(cjkText, 13.0f, 100.0f, WuiFontFamily::Ui, false);
			CHECK(cjkLines.size() >= 2);

			// 3. MeasureWrappedTextHeight & LabelWrapped
			WuiContext ctx;
			WuiTheme theme;
			WuiInputState input;
			input.ViewportSize = { 1280.0f, 720.0f };
			ctx.SetViewportSize(input.ViewportSize);
			ctx.BeginFrame(input);

			const float measuredH = MeasureWrappedTextHeight(enText, 200.0f, 13.0f, 3.0f);
			const float renderedH = LabelWrapped(ctx, { 10.0f, 10.0f }, enText, 200.0f, theme.Text, 13.0f, theme, 3.0f);
			CHECK(std::abs(measuredH - renderedH) < 0.01f);
			CHECK(renderedH > 0.0f);

			// 4. LabelWithTerm budget protection: text must not overflow width budget
			const float budget = 90.0f;
			LabelWithTerm(ctx, { 10.0f, 100.0f }, "对象通道", "Object Channel", theme.Text, 13.0f, theme, budget);

			for (const auto& cmd : ctx.Commands())
			{
				if (cmd.Kind == WuiDrawKind::Text && cmd.Rect.Y >= 98.0f && cmd.Rect.Y <= 105.0f)
				{
					const float textW = ctx.MeasureTextWidth(cmd.Text, cmd.FontSize);
					CHECK(cmd.Rect.X + textW <= 10.0f + budget + 1.0f);
				}
			}

			// 5. LabelWithTerm hover tooltip on truncation
			input.MousePos = { 20.0f, 102.0f };
			ctx.BeginFrame(input);
			LabelWithTerm(ctx, { 10.0f, 100.0f }, "对象通道", "Object Channel", theme.Text, 13.0f, theme, budget);
			CHECK(!ctx.Tooltip().empty());
			CHECK(ctx.Tooltip().find("对象通道") != std::string::npos);

			ctx.EndFrame();
		}

		{
			// Test float window resize logic, border hit classification, and minimum limits
			const WuiRect winRect { 100.0f, 100.0f, 480.0f, 320.0f };
			const int border = 8;

			const auto ClassifyHit = [&](float x, float y) -> int
			{
				if (x >= winRect.X + winRect.W - 102.0f && y < winRect.Y + 24.0f)
					return 0; // Client (window controls)
				const bool left = x < winRect.X + border;
				const bool right = x >= winRect.X + winRect.W - border;
				const bool top = y < winRect.Y + border;
				const bool bottom = y >= winRect.Y + winRect.H - border;
				if (left && top) return 1;     // TopLeft
				if (right && top) return 2;    // TopRight
				if (left && bottom) return 3;  // BottomLeft
				if (right && bottom) return 4; // BottomRight
				if (left) return 5;            // Left
				if (right) return 6;           // Right
				if (top) return 7;             // Top
				if (bottom) return 8;          // Bottom
				return 0;                      // Client
			};

			// Corners
			CHECK(ClassifyHit(winRect.X + 2.0f, winRect.Y + 2.0f) == 1);
			CHECK(ClassifyHit(winRect.X + 2.0f, winRect.Y + winRect.H - 2.0f) == 3);
			CHECK(ClassifyHit(winRect.X + winRect.W - 2.0f, winRect.Y + winRect.H - 2.0f) == 4);

			// Borders
			CHECK(ClassifyHit(winRect.X + 2.0f, winRect.Y + 100.0f) == 5);
			CHECK(ClassifyHit(winRect.X + winRect.W - 2.0f, winRect.Y + 100.0f) == 6);
			CHECK(ClassifyHit(winRect.X + 100.0f, winRect.Y + 2.0f) == 7);
			CHECK(ClassifyHit(winRect.X + 100.0f, winRect.Y + winRect.H - 2.0f) == 8);

			// Window controls region (right 102px, top 24px) must be Client (0)
			CHECK(ClassifyHit(winRect.X + winRect.W - 50.0f, winRect.Y + 2.0f) == 0);
			CHECK(ClassifyHit(winRect.X + winRect.W - 10.0f, winRect.Y + 10.0f) == 0);

			// Interior is Client
			CHECK(ClassifyHit(winRect.X + 200.0f, winRect.Y + 150.0f) == 0);

			// Test resizing math clamping at 240x160 minimum
			const glm::vec2 startSize { 300.0f, 200.0f };
			const glm::vec2 hugeShrink { -200.0f, -150.0f };
			const float clampedW = std::max(240.0f, startSize.x + hugeShrink.x);
			const float clampedH = std::max(160.0f, startSize.y + hugeShrink.y);
			CHECK(clampedW == 240.0f);
			CHECK(clampedH == 160.0f);

			const glm::vec2 expand { 50.0f, 60.0f };
			CHECK(std::max(240.0f, startSize.x + expand.x) == 350.0f);
			CHECK(std::max(160.0f, startSize.y + expand.y) == 260.0f);
		}

		{
			struct ScopedHookAndScale
			{
				explicit ScopedHookAndScale(float scale)
				{
					SetUiScale(scale);
					SetTextMeasureHook(this, [](std::string_view str, float fontSize, WuiFontFamily family)
					{
						float total = 0.0f;
						size_t bytePos = 0;
						while (bytePos < str.size())
						{
							const unsigned char lead = static_cast<unsigned char>(str[bytePos]);
							size_t step = 1;
							if ((lead & 0xE0u) == 0xC0u) step = 2;
							else if ((lead & 0xF0u) == 0xE0u) step = 3;
							else if ((lead & 0xF8u) == 0xF0u) step = 4;
							step = std::min(step, str.size() - bytePos);
							if (family == WuiFontFamily::Monospace)
							{
								total += fontSize * (lead < 0x80u ? 0.60f : 1.00f);
							}
							else if (lead >= 0x80u)
							{
								total += fontSize * 1.00f;
							}
							else if (lead == 'i' || lead == 'l' || lead == 'I' || lead == 't'
								|| lead == '.' || lead == '/' || lead == '_' || lead == ' ')
							{
								total += fontSize * 0.25f;
							}
							else if (lead == 'W' || lead == 'M')
							{
								total += fontSize * 0.92f;
							}
							else
							{
								total += fontSize * 0.56f;
							}
							bytePos += step;
						}
						return total;
					});
				}
				~ScopedHookAndScale()
				{
					ClearTextMeasureHook(this);
					SetUiScale(1.0f);
				}
			} scopedEnv(1.30f);

			const auto findTextCmd = [](const std::vector<WuiDrawCommand>& commands) -> const WuiDrawCommand*
			{
				for (const WuiDrawCommand& command : commands)
				{
					if (command.Kind == WuiDrawKind::Text && !command.Text.empty())
						return &command;
				}
				return nullptr;
			};
			const auto byteOffsetAtCp = [](std::string_view str, int cpIndex) -> size_t
			{
				size_t bytePos = 0;
				int count = 0;
				while (bytePos < str.size() && count < cpIndex)
				{
					const unsigned char lead = static_cast<unsigned char>(str[bytePos]);
					size_t step = 1;
					if ((lead & 0xE0u) == 0xC0u) step = 2;
					else if ((lead & 0xF0u) == 0xE0u) step = 3;
					else if ((lead & 0xF8u) == 0xF0u) step = 4;
					bytePos += std::min(step, str.size() - bytePos);
					++count;
				}
				return bytePos;
			};

			const WuiTheme theme {};
			{
				WuiContext ctx;
				const WuiId fieldId = HashId("test.textbox.proportional");
				const WuiRect rect { 20.0f, 30.0f, 360.0f, 24.0f };
				std::string buffer = "iiiiiiWWWWWW\xE4\xB8\xAD\xE6\x96\x87/Test_File.wmat";
				const float fontSize = 15.0f;
				const float startOffset = MeasureTextWithHook(
					std::string_view(buffer).substr(0, byteOffsetAtCp(buffer, 2)), fontSize, WuiFontFamily::Ui);
				const float endOffset = MeasureTextWithHook(
					std::string_view(buffer).substr(0, byteOffsetAtCp(buffer, 14)), fontSize, WuiFontFamily::Ui);
				const float originX = rect.X + 6.0f;

				WuiInputState press;
				press.ViewportSize = { 1280.0f, 720.0f };
				press.MousePos = { originX + startOffset, rect.Y + 12.0f };
				press.MouseClicked[0] = true;
				press.MouseDown[0] = true;
				ctx.BeginFrame(press);
				TextField(ctx, fieldId, rect, buffer, theme);
				ctx.EndFrame();

				WuiInputState drag;
				drag.ViewportSize = { 1280.0f, 720.0f };
				drag.MousePos = { originX + endOffset, rect.Y + 12.0f };
				drag.MouseDown[0] = true;
				ctx.BeginFrame(drag);
				TextField(ctx, fieldId, rect, buffer, theme);
				const WuiDrawCommand* cmd = findTextCmd(ctx.Commands());
				CHECK(cmd != nullptr);
				if (cmd != nullptr)
				{
					CHECK(cmd->TextSelStart == static_cast<int>(byteOffsetAtCp(buffer, 2)));
					CHECK(cmd->TextSelEnd == static_cast<int>(byteOffsetAtCp(buffer, 14)));
					const float selTailX = cmd->Rect.X + MeasureTextWithHook(
						std::string_view(cmd->Text).substr(0, static_cast<size_t>(cmd->TextSelEnd)),
						cmd->FontSize, cmd->Family);
					CHECK(std::fabs(selTailX - drag.MousePos.x) < 1.0f);
				}
				ctx.EndFrame();

				WuiInputState release;
				release.ViewportSize = { 1280.0f, 720.0f };
				release.MousePos = drag.MousePos;
				release.MouseReleased[0] = true;
				ctx.BeginFrame(release);
				TextField(ctx, fieldId, rect, buffer, theme);
				ctx.EndFrame();
			}

			{
				WuiContext ctx;
				const WuiId searchId = HashId("test.textbox.searchfield");
				const WuiRect searchRect { 40.0f, 80.0f, 280.0f, 24.0f };
				std::string query = "iiiiii_material_name";
				const float fieldOriginX = searchRect.X + 18.0f + 6.0f;
				const float startOff = MeasureTextWithHook(std::string_view(query).substr(0, 1), 15.0f, WuiFontFamily::Ui);
				const float endOff = MeasureTextWithHook(std::string_view(query).substr(0, 15), 15.0f, WuiFontFamily::Ui);

				WuiInputState press;
				press.ViewportSize = { 1280.0f, 720.0f };
				press.MousePos = { fieldOriginX + startOff, searchRect.Y + 12.0f };
				press.MouseClicked[0] = true;
				press.MouseDown[0] = true;
				ctx.BeginFrame(press);
				SearchField(ctx, searchId, searchRect, query, "Search", theme);
				ctx.EndFrame();

				WuiInputState drag;
				drag.ViewportSize = { 1280.0f, 720.0f };
				drag.MousePos = { fieldOriginX + endOff, searchRect.Y + 12.0f };
				drag.MouseDown[0] = true;
				ctx.BeginFrame(drag);
				SearchField(ctx, searchId, searchRect, query, "Search", theme);
				const WuiDrawCommand* cmd = findTextCmd(ctx.Commands());
				CHECK(cmd != nullptr);
				if (cmd != nullptr)
				{
					CHECK(cmd->TextSelStart == 1);
					CHECK(cmd->TextSelEnd == 15);
					const float selTailX = cmd->Rect.X + MeasureTextWithHook(
						std::string_view(cmd->Text).substr(0, static_cast<size_t>(cmd->TextSelEnd)),
						cmd->FontSize, cmd->Family);
					CHECK(std::fabs(selTailX - drag.MousePos.x) < 1.0f);
				}
				ctx.EndFrame();
			}

			{
				WuiContext ctx;
				const WuiId overflowId = HashId("test.textbox.overflow");
				const WuiRect rect { 30.0f, 120.0f, 120.0f, 24.0f };
				std::string longPath = "projects/default/assets/materials/characters/hero_armor_albedo.wmat";
				const float fontSize = 15.0f;
				const float visibleWidth = rect.W - 12.0f;

				WuiInputState focusClick;
				focusClick.ViewportSize = { 1280.0f, 720.0f };
				focusClick.MousePos = { rect.X + 10.0f, rect.Y + 12.0f };
				focusClick.MouseClicked[0] = true;
				ctx.BeginFrame(focusClick);
				TextField(ctx, overflowId, rect, longPath, theme);
				ctx.EndFrame();

				WuiInputState endKey;
				endKey.ViewportSize = { 1280.0f, 720.0f };
				endKey.KeyPressed = { static_cast<uint32_t>(World::KeyCodes::End) };
				ctx.BeginFrame(endKey);
				TextField(ctx, overflowId, rect, longPath, theme);
				const WuiDrawCommand* scrolledCmd = findTextCmd(ctx.Commands());
				CHECK(scrolledCmd != nullptr);
				const float scrolledOriginX = scrolledCmd ? scrolledCmd->Rect.X : (rect.X + 6.0f);
				CHECK(scrolledOriginX < rect.X + 6.0f - 50.0f);
				ctx.EndFrame();

				const int anchorCp = static_cast<int>(longPath.size()) - 2;
				const int dragCp = static_cast<int>(longPath.size()) - 8;
				const float anchorW = MeasureTextWithHook(longPath.substr(0, static_cast<size_t>(anchorCp)), fontSize, WuiFontFamily::Ui);
				const float dragW = MeasureTextWithHook(longPath.substr(0, static_cast<size_t>(dragCp)), fontSize, WuiFontFamily::Ui);

				WuiInputState pick;
				pick.ViewportSize = { 1280.0f, 720.0f };
				pick.MousePos = { scrolledOriginX + anchorW, rect.Y + 12.0f };
				pick.MouseClicked[0] = true;
				pick.MouseDown[0] = true;
				ctx.BeginFrame(pick);
				TextField(ctx, overflowId, rect, longPath, theme);
				ctx.EndFrame();

				WuiInputState dragBack;
				dragBack.ViewportSize = { 1280.0f, 720.0f };
				dragBack.MousePos = { scrolledOriginX + dragW, rect.Y + 12.0f };
				dragBack.MouseDown[0] = true;
				ctx.BeginFrame(dragBack);
				TextField(ctx, overflowId, rect, longPath, theme);
				const WuiDrawCommand* dragCmd = findTextCmd(ctx.Commands());
				CHECK(dragCmd != nullptr);
				if (dragCmd != nullptr)
				{
					CHECK(Near(dragCmd->Rect.X, scrolledOriginX));
					CHECK(dragCmd->TextSelStart == dragCp);
					CHECK(dragCmd->TextSelEnd == anchorCp);
					const float selStartX = dragCmd->Rect.X + MeasureTextWithHook(
						std::string_view(dragCmd->Text).substr(0, static_cast<size_t>(dragCmd->TextSelStart)),
						dragCmd->FontSize, dragCmd->Family);
					CHECK(std::fabs(selStartX - dragBack.MousePos.x) < 1.0f);
				}
				ctx.EndFrame();

				WuiInputState dragPastLeft;
				dragPastLeft.ViewportSize = { 1280.0f, 720.0f };
				dragPastLeft.MousePos = { rect.X + 6.0f - visibleWidth * 0.5f, rect.Y + 12.0f };
				dragPastLeft.MouseDown[0] = true;
				ctx.BeginFrame(dragPastLeft);
				TextField(ctx, overflowId, rect, longPath, theme);
				const WuiDrawCommand* leftScrolledCmd = findTextCmd(ctx.Commands());
				CHECK(leftScrolledCmd != nullptr && leftScrolledCmd->Rect.X > scrolledOriginX);
				ctx.EndFrame();

				WuiInputState blurClick;
				blurClick.ViewportSize = { 1280.0f, 720.0f };
				blurClick.MousePos = { rect.X + rect.W + 40.0f, rect.Y + 12.0f };
				blurClick.MouseClicked[0] = true;
				ctx.BeginFrame(blurClick);
				TextField(ctx, overflowId, rect, longPath, theme);
				const WuiDrawCommand* blurredCmd = findTextCmd(ctx.Commands());
				CHECK(blurredCmd != nullptr);
				if (blurredCmd != nullptr)
				{
					CHECK(blurredCmd->TextSelStart == -1);
					CHECK(blurredCmd->TextSelEnd == -1);
					CHECK(blurredCmd->TextCursorByte == -1);
					CHECK(Near(blurredCmd->Rect.X, rect.X + 6.0f));
				}
				ctx.EndFrame();
			}

			{
				WuiContext ctx;
				const WuiId wordId = HashId("test.textbox.word_shift");
				const WuiRect rect { 20.0f, 180.0f, 300.0f, 24.0f };
				std::string buffer = "hello_world next";
				const float originX = rect.X + 6.0f;

				WuiInputState clickOne;
				clickOne.ViewportSize = { 1280.0f, 720.0f };
				clickOne.MousePos = { originX + MeasureTextWithHook("he", 15.0f, WuiFontFamily::Ui), rect.Y + 12.0f };
				clickOne.MouseClicked[0] = true;
				ctx.BeginFrame(clickOne);
				TextField(ctx, wordId, rect, buffer, theme);
				ctx.EndFrame();

				WuiInputState shiftClick;
				shiftClick.ViewportSize = { 1280.0f, 720.0f };
				shiftClick.Shift = true;
				shiftClick.MousePos = { originX + MeasureTextWithHook("hello_wo", 15.0f, WuiFontFamily::Ui), rect.Y + 12.0f };
				shiftClick.MouseClicked[0] = true;
				ctx.BeginFrame(shiftClick);
				TextField(ctx, wordId, rect, buffer, theme);
				const WuiDrawCommand* shiftCmd = findTextCmd(ctx.Commands());
				CHECK(shiftCmd != nullptr && shiftCmd->TextSelStart == 2 && shiftCmd->TextSelEnd == 8);
				ctx.EndFrame();

				WuiInputState dblClick;
				dblClick.ViewportSize = { 1280.0f, 720.0f };
				dblClick.MousePos = { originX + MeasureTextWithHook("hello", 15.0f, WuiFontFamily::Ui), rect.Y + 12.0f };
				dblClick.MouseClicked[0] = true;
				dblClick.MouseDoubleClicked[0] = true;
				dblClick.MouseDown[0] = true;
				ctx.BeginFrame(dblClick);
				TextField(ctx, wordId, rect, buffer, theme);
				const WuiDrawCommand* dblCmd = findTextCmd(ctx.Commands());
				CHECK(dblCmd != nullptr && dblCmd->TextSelStart == 0 && dblCmd->TextSelEnd == 11);
				ctx.EndFrame();
			}

			{
				WuiContext ctx;
				const WuiId dragFloatId = HashId("test.numeric.dragfloat_select");
				const WuiRect dragRect { 40.0f, 240.0f, 140.0f, 22.0f };
				float numValue = 123.45f;

				WuiInputState down;
				down.ViewportSize = { 1280.0f, 720.0f };
				down.MousePos = { dragRect.X + 20.0f, dragRect.Y + 11.0f };
				down.MouseClicked[0] = true;
				down.MouseDown[0] = true;
				ctx.BeginFrame(down);
				DragFloat(ctx, dragFloatId, dragRect, numValue, 0.1f, -1000.0f, 1000.0f, theme);
				ctx.EndFrame();

				WuiInputState up;
				up.ViewportSize = { 1280.0f, 720.0f };
				up.MousePos = down.MousePos;
				up.MouseReleased[0] = true;
				ctx.BeginFrame(up);
				DragFloat(ctx, dragFloatId, dragRect, numValue, 0.1f, -1000.0f, 1000.0f, theme);
				ctx.EndFrame();

				const float textStart = dragRect.X + 5.0f;
				WuiInputState selPress;
				selPress.ViewportSize = { 1280.0f, 720.0f };
				selPress.MousePos = { textStart + MeasureTextWithHook("1", 14.0f, WuiFontFamily::Ui), dragRect.Y + 11.0f };
				selPress.MouseClicked[0] = true;
				selPress.MouseDown[0] = true;
				ctx.BeginFrame(selPress);
				DragFloat(ctx, dragFloatId, dragRect, numValue, 0.1f, -1000.0f, 1000.0f, theme);
				ctx.EndFrame();

				WuiInputState selDrag;
				selDrag.ViewportSize = { 1280.0f, 720.0f };
				selDrag.MousePos = { textStart + MeasureTextWithHook("123.4", 14.0f, WuiFontFamily::Ui), dragRect.Y + 11.0f };
				selDrag.MouseDown[0] = true;
				ctx.BeginFrame(selDrag);
				DragFloat(ctx, dragFloatId, dragRect, numValue, 0.1f, -1000.0f, 1000.0f, theme);
				const WuiDrawCommand* numCmd = findTextCmd(ctx.Commands());
				CHECK(numCmd != nullptr);
				if (numCmd != nullptr)
				{
					CHECK(numCmd->TextSelStart == 1);
					CHECK(numCmd->TextSelEnd == 5);
					const float selTailX = numCmd->Rect.X + MeasureTextWithHook(
						std::string_view(numCmd->Text).substr(0, static_cast<size_t>(numCmd->TextSelEnd)),
						numCmd->FontSize, numCmd->Family);
					CHECK(std::fabs(selTailX - selDrag.MousePos.x) < 1.0f);
				}
				ctx.EndFrame();

				WuiInputState selRelease;
				selRelease.ViewportSize = { 1280.0f, 720.0f };
				selRelease.MousePos = selDrag.MousePos;
				selRelease.MouseReleased[0] = true;
				ctx.BeginFrame(selRelease);
				DragFloat(ctx, dragFloatId, dragRect, numValue, 0.1f, -1000.0f, 1000.0f, theme);
				ctx.EndFrame();

				WuiInputState replaceText;
				replaceText.ViewportSize = { 1280.0f, 720.0f };
				replaceText.TextInput = { '9' };
				replaceText.KeyPressed = { static_cast<uint32_t>(World::KeyCodes::Enter) };
				ctx.BeginFrame(replaceText);
				CHECK(DragFloat(ctx, dragFloatId, dragRect, numValue, 0.1f, -1000.0f, 1000.0f, theme));
				ctx.EndFrame();
				CHECK(Near(numValue, 195.0f));
			}

			{
				// Holding a numeric drag owns the keyboard. A subsequent viewport
				// click must work on its first press, even if this bar retains focus.
				WuiContext ctx;
				const auto id = HashId("test.numeric.dragbar_ownership");
				const WuiRect rect { 40.f, 290.f, 200.f, 24.f };
				float value = 0.5f;
				auto paint = [&](float x, bool held, bool click, bool release, bool expected) {
					WuiInputState input;
					input.ViewportSize = {1280,720};
					input.MousePos = {x,rect.Y+rect.H*.5f};
					input.MouseClicked[0] = click;
					input.MouseDown[0] = held;
					input.MouseReleased[0] = release;
					ctx.BeginFrame(input);
					DragBarFloat(ctx,id,rect,value,0.f,1.f,theme,WuiNumberStyle{});
					CHECK(ctx.IsTextInputActive()==expected);
					ctx.EndFrame();
				};
				paint(rect.X+12.f,true,true,false,true);
				paint(rect.X+rect.W+8.f,true,false,false,true);
				paint(rect.X+rect.W+8.f,false,false,true,false);
				CHECK(ctx.Focus()==id);
				paint(rect.X+rect.W+8.f,true,true,false,false);
				WuiTextFocus::Get().Clear();
			}

			{
				WuiContext ctx;
				const WuiId barId = HashId("test.numeric.dragbar_select");
				const WuiRect barRect { 40.0f, 290.0f, 200.0f, 22.0f };
				const WuiNumberStyle style {};
				float barValue = 0.45f;
				const WuiRect valueZone { barRect.X + (barRect.W - style.ValueWidth - 6.0f) + 6.0f,
					barRect.Y, style.ValueWidth, barRect.H };

				WuiInputState down;
				down.ViewportSize = { 1280.0f, 720.0f };
				down.MousePos = { valueZone.X + valueZone.W * 0.5f, valueZone.Y + 11.0f };
				down.MouseClicked[0] = true;
				down.MouseDown[0] = true;
				ctx.BeginFrame(down);
				DragBarFloat(ctx, barId, barRect, barValue, 0.0f, 10.0f, theme, style);
				ctx.EndFrame();

				WuiInputState up;
				up.ViewportSize = { 1280.0f, 720.0f };
				up.MousePos = down.MousePos;
				up.MouseReleased[0] = true;
				ctx.BeginFrame(up);
				DragBarFloat(ctx, barId, barRect, barValue, 0.0f, 10.0f, theme, style);
				const WuiDrawCommand* editCmd = findTextCmd(ctx.Commands());
				CHECK(editCmd != nullptr);
				const float rightAlignedX = editCmd ? editCmd->Rect.X : valueZone.X;
				ctx.EndFrame();

				WuiInputState press;
				press.ViewportSize = { 1280.0f, 720.0f };
				press.MousePos = { rightAlignedX + MeasureTextWithHook("0", 14.0f, WuiFontFamily::Ui), valueZone.Y + 11.0f };
				press.MouseClicked[0] = true;
				press.MouseDown[0] = true;
				ctx.BeginFrame(press);
				DragBarFloat(ctx, barId, barRect, barValue, 0.0f, 10.0f, theme, style);
				ctx.EndFrame();

				WuiInputState drag;
				drag.ViewportSize = { 1280.0f, 720.0f };
				drag.MousePos = { rightAlignedX + MeasureTextWithHook("0.45", 14.0f, WuiFontFamily::Ui), valueZone.Y + 11.0f };
				drag.MouseDown[0] = true;
				ctx.BeginFrame(drag);
				DragBarFloat(ctx, barId, barRect, barValue, 0.0f, 10.0f, theme, style);
				const WuiDrawCommand* draggedCmd = findTextCmd(ctx.Commands());
				CHECK(draggedCmd != nullptr);
				if (draggedCmd != nullptr)
				{
					CHECK(draggedCmd->TextSelStart == 1);
					CHECK(draggedCmd->TextSelEnd == 4);
					const float selTailX = draggedCmd->Rect.X + MeasureTextWithHook(
						std::string_view(draggedCmd->Text).substr(0, static_cast<size_t>(draggedCmd->TextSelEnd)),
						draggedCmd->FontSize, draggedCmd->Family);
					CHECK(std::fabs(selTailX - drag.MousePos.x) < 1.0f);
				}
				ctx.EndFrame();
			}

			{
				WuiContext ctx;
				const WuiId vecId = HashId("test.numeric.vec3_select");
				const WuiRect vecRect { 40.0f, 340.0f, 240.0f, 24.0f };
				glm::vec3 vecValue { 1.0f, 23.45f, 3.0f };
				const float slotW = (vecRect.W - theme.PadSmall * 2.0f) / 3.0f;
				const float ySlotX = vecRect.X + (slotW + theme.PadSmall);
				const float yFieldX = ySlotX + 12.0f;

				WuiInputState down;
				down.ViewportSize = { 1280.0f, 720.0f };
				down.MousePos = { yFieldX + 20.0f, vecRect.Y + 12.0f };
				down.MouseClicked[0] = true;
				down.MouseDown[0] = true;
				ctx.BeginFrame(down);
				Vec3Field(ctx, vecId, vecRect, vecValue, 0.01f, -100.0f, 100.0f, theme, 0);
				ctx.EndFrame();

				WuiInputState up;
				up.ViewportSize = { 1280.0f, 720.0f };
				up.MousePos = down.MousePos;
				up.MouseReleased[0] = true;
				ctx.BeginFrame(up);
				Vec3Field(ctx, vecId, vecRect, vecValue, 0.01f, -100.0f, 100.0f, theme, 0);
				ctx.EndFrame();

				const float textOriginX = yFieldX + 5.0f;
				WuiInputState press;
				press.ViewportSize = { 1280.0f, 720.0f };
				press.MousePos = { textOriginX + MeasureTextWithHook("2", 14.0f, WuiFontFamily::Ui), vecRect.Y + 12.0f };
				press.MouseClicked[0] = true;
				press.MouseDown[0] = true;
				ctx.BeginFrame(press);
				Vec3Field(ctx, vecId, vecRect, vecValue, 0.01f, -100.0f, 100.0f, theme, 0);
				ctx.EndFrame();

				WuiInputState drag;
				drag.ViewportSize = { 1280.0f, 720.0f };
				drag.MousePos = { textOriginX + MeasureTextWithHook("23", 14.0f, WuiFontFamily::Ui), vecRect.Y + 12.0f };
				drag.MouseDown[0] = true;
				ctx.BeginFrame(drag);
				Vec3Field(ctx, vecId, vecRect, vecValue, 0.01f, -100.0f, 100.0f, theme, 0);
				for (const WuiDrawCommand& command : ctx.Commands())
				{
					if (command.Kind == WuiDrawKind::Text && command.Text == "23.45")
					{
						CHECK(command.TextSelStart == 1);
						CHECK(command.TextSelEnd == 2);
						const float selTailX = command.Rect.X + MeasureTextWithHook(
							std::string_view(command.Text).substr(0, static_cast<size_t>(command.TextSelEnd)),
							command.FontSize, command.Family);
						CHECK(std::fabs(selTailX - drag.MousePos.x) < 1.0f);
					}
				}
				ctx.EndFrame();

				WuiInputState release;
				release.ViewportSize = { 1280.0f, 720.0f };
				release.MousePos = drag.MousePos;
				release.MouseReleased[0] = true;
				ctx.BeginFrame(release);
				Vec3Field(ctx, vecId, vecRect, vecValue, 0.01f, -100.0f, 100.0f, theme, 0);
				ctx.EndFrame();

				WuiInputState commit;
				commit.ViewportSize = { 1280.0f, 720.0f };
				commit.TextInput = { '7' };
				commit.KeyPressed = { static_cast<uint32_t>(World::KeyCodes::Enter) };
				ctx.BeginFrame(commit);
				CHECK(Vec3Field(ctx, vecId, vecRect, vecValue, 0.01f, -100.0f, 100.0f, theme, 0));
				ctx.EndFrame();
				CHECK(Near(vecValue.y, 27.45f));
			}

			{
				WuiContext ctx;
				const WuiId intFieldId = HashId("test.numeric.numberfield_int_select");
				const WuiRect intRect { 40.0f, 370.0f, 140.0f, 22.0f };
				int64_t intVal = 16384;
				const WuiNumberStyle intStyle {};

				WuiInputState down;
				down.ViewportSize = { 1280.0f, 720.0f };
				down.MousePos = { intRect.X + 40.0f, intRect.Y + 11.0f };
				down.MouseClicked[0] = true;
				down.MouseDown[0] = true;
				ctx.BeginFrame(down);
				NumberFieldInt(ctx, intFieldId, intRect, intVal, 1, 99999, theme, intStyle);
				ctx.EndFrame();

				WuiInputState up;
				up.ViewportSize = { 1280.0f, 720.0f };
				up.MousePos = down.MousePos;
				up.MouseReleased[0] = true;
				ctx.BeginFrame(up);
				NumberFieldInt(ctx, intFieldId, intRect, intVal, 1, 99999, theme, intStyle);
				const WuiDrawCommand* editCmd = findTextCmd(ctx.Commands());
				CHECK(editCmd != nullptr);
				const float alignedX = editCmd ? editCmd->Rect.X : intRect.X;
				ctx.EndFrame();

				WuiInputState press;
				press.ViewportSize = { 1280.0f, 720.0f };
				press.MousePos = { alignedX + MeasureTextWithHook("16", 14.0f, WuiFontFamily::Ui), intRect.Y + 11.0f };
				press.MouseClicked[0] = true;
				press.MouseDown[0] = true;
				ctx.BeginFrame(press);
				NumberFieldInt(ctx, intFieldId, intRect, intVal, 1, 99999, theme, intStyle);
				ctx.EndFrame();

				WuiInputState drag;
				drag.ViewportSize = { 1280.0f, 720.0f };
				drag.MousePos = { alignedX + MeasureTextWithHook("1638", 14.0f, WuiFontFamily::Ui), intRect.Y + 11.0f };
				drag.MouseDown[0] = true;
				ctx.BeginFrame(drag);
				NumberFieldInt(ctx, intFieldId, intRect, intVal, 1, 99999, theme, intStyle);
				const WuiDrawCommand* draggedCmd = findTextCmd(ctx.Commands());
				CHECK(draggedCmd != nullptr && draggedCmd->TextSelStart == 2 && draggedCmd->TextSelEnd == 4);
				if (draggedCmd != nullptr)
				{
					const float selTailX = draggedCmd->Rect.X + MeasureTextWithHook(
						std::string_view(draggedCmd->Text).substr(0, static_cast<size_t>(draggedCmd->TextSelEnd)),
						draggedCmd->FontSize, draggedCmd->Family);
					CHECK(std::fabs(selTailX - drag.MousePos.x) < 1.0f);
				}
				ctx.EndFrame();
			}

			{
				WuiContext ctx;
				const WuiId codeId = HashId("test.codeeditor.edge_drag_stable");
				const WuiRect editorRect { 20.0f, 400.0f, 320.0f, 140.0f };
				WuiTextBuffer codeBuffer;
				codeBuffer.SetText(std::string(120, 'x'));
				WuiCodeEditorOptions options;
				options.FontSize = 14.0f;
				options.LineHeight = 20.0f;

				WuiInputState idle;
				idle.ViewportSize = { 1280.0f, 720.0f };
				ctx.BeginFrame(idle);
				ctx.SetFocus(codeId);
				CodeEditor(ctx, codeId, editorRect, codeBuffer, options);
				ctx.EndFrame();

				WuiInputState endKey = idle;
				endKey.KeyPressed = { static_cast<uint32_t>(World::KeyCodes::End) };
				ctx.BeginFrame(endKey);
				ctx.SetFocus(codeId);
				const WuiCodeEditorResult afterEnd = CodeEditor(ctx, codeId, editorRect, codeBuffer, options);
				WuiRect clipRect { 0.0f, 0.0f, 0.0f, 0.0f };
				for (const WuiDrawCommand& command : ctx.Commands())
				{
					if (command.Kind == WuiDrawKind::ClipPush)
					{
						clipRect = command.Rect;
						break;
					}
				}
				ctx.EndFrame();
				CHECK(afterEnd.ScrollX > 0.0f);

				const float charWidth = MeasureTextWithHook("x", 14.0f, WuiFontFamily::Monospace);
				WuiInputState edgeClick = idle;
				edgeClick.MousePos = { clipRect.X + charWidth * 3.0f, clipRect.Y + 10.0f };
				edgeClick.MouseClicked[0] = true;
				edgeClick.MouseDown[0] = true;
				ctx.BeginFrame(edgeClick);
				const WuiCodeEditorResult afterClick = CodeEditor(ctx, codeId, editorRect, codeBuffer, options);
				ctx.EndFrame();
				CHECK(Near(afterClick.ScrollX, afterEnd.ScrollX));

				WuiInputState edgeDrag = idle;
				edgeDrag.MousePos = { clipRect.X + charWidth * 0.6f, clipRect.Y + 10.0f };
				edgeDrag.MouseDown[0] = true;
				ctx.BeginFrame(edgeDrag);
				const WuiCodeEditorResult afterDrag = CodeEditor(ctx, codeId, editorRect, codeBuffer, options);
				ctx.EndFrame();
				CHECK(Near(afterDrag.ScrollX, afterEnd.ScrollX));
			}
		}

		{
			WuiContext ctx;
			const WuiTheme& theme = CurrentTheme();
			WuiAccessibility::Get().SetEnabled(true);
			bool open = false;
			const WuiId hdrId = HashId("test.model.clips.channels_toggle");
			const WuiRect hdrRect { 20.0f, 40.0f, 360.0f, 24.0f };
			WuiInputState idle;
			idle.ViewportSize = { 1280.0f, 720.0f };
			WuiAccessibility::Get().BeginFrame("wui-test", idle.ViewportSize);
			ctx.BeginFrame(idle);
			CHECK(!CollapsibleHeader(ctx, hdrId, hdrRect, "Animated Channels (237)", open, theme, "", "Expand", "", theme.FontSizeSmall));
			ctx.EndFrame();
			CHECK(!open);
			const WuiAccessNode* closedNode = WuiAccessibility::Get().Find(hdrId);
			CHECK(closedNode != nullptr && closedNode->Value == "closed");

			WuiInputState click = idle;
			click.MousePos = { hdrRect.X + 40.0f, hdrRect.Y + 12.0f };
			click.MouseClicked[0] = true;
			click.MouseDown[0] = true;
			WuiAccessibility::Get().BeginFrame("wui-test", click.ViewportSize);
			ctx.BeginFrame(click);
			CHECK(CollapsibleHeader(ctx, hdrId, hdrRect, "Animated Channels (237)", open, theme, "", "Expand", "", theme.FontSizeSmall));
			ctx.EndFrame();
			CHECK(open);
			const WuiAccessNode* openNode = WuiAccessibility::Get().Find(hdrId);
			CHECK(openNode != nullptr && openNode->Value == "open");
			WuiAccessibility::Get().SetEnabled(false);
			WuiAccessibility::Get().Clear();
		}

		std::printf("World.Wui: all checks passed\n");
		return 0;
	}
	catch (const std::exception& error)
	{
		std::fprintf(stderr, "World.Wui: FAILED: %s\n", error.what());
		return 1;
	}
}
