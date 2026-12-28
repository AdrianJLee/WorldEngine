#include "World/Core/KeyCodes.h"
#include "World/WUI/WuiAccessibility.h"
#include "World/WUI/WuiComponentRegistry.h"
#include "World/WUI/WuiInputCollector.h"
#include "World/WUI/WuiScriptedInput.h"
#include "World/WUI/WuiWidget.h"
#include "World/WUI/WuiWidgets.h"

#include <cstdio>
#include <stdexcept>

namespace World::Wui
{
	struct WuiInputCollectorProbe
	{
		static void Poll(WuiInputCollector& input, bool down, bool expired = false)
		{
			input.SyncButton(0, down, input.m_PressTime[0] +
				(expired ? WuiInputCollector::kInjectedHoldTimeoutSeconds : 0.0));
		}
	};
}

namespace
{
	using namespace World::Wui;
	using namespace World;

	#define CHECK(condition) do { if (!(condition)) throw std::runtime_error( \
		std::string("line ") + std::to_string(__LINE__) + ": " + #condition); } while (false)

	const WuiTheme theme;
	const WuiRect left { 8, 8, 100, 24 }, right { 140, 8, 100, 24 };
	const WuiId first = HashId("route.first"), second = HashId("route.second");
	const glm::vec2 a { 32, 20 }, b { 170, 20 };

	WuiInputState Pointer(glm::vec2 position, bool down, bool up)
	{
		WuiInputState input;
		input.MousePos = position;
		input.MouseClicked[0] = down;
		input.MouseReleased[0] = up;
		input.MouseDown[0] = down && !up;
		return input;
	}

	void Open(WuiContext& ctx, const char* window)
	{
		ctx.SetWindowKey(window);
		ctx.SetDeferredPresentation(true);
		ctx.SetPanelId("panel");
	}

	void End(WuiContext& ctx, bool presented = true)
	{
		ctx.EndFrame();
		ctx.PresentFrame(presented);
	}

	void IndependentPointerSources()
	{
		WuiInputCollector input;
		WuiInputState sample;
		auto drain = [&] {
			input.BeginFrame(sample, {640, 480}, 60);
			input.EndFrame();
		};
		auto press = [&] {
			WuiScopedMouseInjection inject;
			input.OnMouseButton(0, true);
			drain();
			CHECK(sample.MouseDown[0] && sample.MouseClicked[0]);
		};
		press();
		WuiInputCollectorProbe::Poll(input, true);
		WuiInputCollectorProbe::Poll(input, false);
		drain();
		CHECK(sample.MouseDown[0] && !sample.MouseReleased[0] && sample.Events.empty());
		input.OnMouseButton(0, false);
		drain();
		CHECK(sample.Events.size() == 1 && sample.Events.front().Kind == WuiEventKind::PointerUp);
		press();
		WuiInputCollectorProbe::Poll(input, true, true);
		drain();
		CHECK(!sample.MouseDown[0] && sample.Events.size() == 1 &&
			sample.Events.front().Kind == WuiEventKind::PointerCancel);
		input.OnMouseButton(0, true);
		WuiInputCollectorProbe::Poll(input, true);
		WuiInputCollectorProbe::Poll(input, false);
		drain();
		CHECK(!sample.MouseDown[0] && sample.Events.size() == 2 &&
			sample.Events.back().Kind == WuiEventKind::PointerCancel);
	}

	void RecycledAccessibilityRows()
	{
		auto& access = WuiAccessibility::Get();
		WuiContext ctx;
		Open(ctx, "main");
		ctx.SetPanelId("properties");
		WuiAccessNode item;
		item.Id = first;
		item.Panel = "properties";
		item.Kind = "text";
		item.Rect = left;
		item.Localized = true;
		item.Value = "Previous long display value";
		item.Tooltip = "Previous long tooltip for a hidden control";
		for (int i = 0; i < 2; ++i)
		{
			ctx.BeginFrame({});
			item.Id = first;
			access.Register(item);
			item.Id = second;
			access.Register(item);
			End(ctx);
		}
		CHECK(access.Find(first));
		const auto generation = access.Find(first)->Generation;
		ctx.BeginFrame({});
		CHECK(!access.Find(first) && !access.Find(second));
		item.Id = first;
		item.Tooltip.clear();
		item.Value = "A";
		access.Register(item);
		item.Value = "B";
		access.Register(item);
		CHECK(access.Find(first) && access.Find(first)->Value == "B");
		access.ClearPanel("main", "unrelated");
		CHECK(!access.Find(second));
		End(ctx, false);
		CHECK(access.Find(first) && access.Find(first)->Value == "Previous long display value" && access.Find(second));
		ctx.BeginFrame({});
		access.Register(item);
		End(ctx);
		CHECK(access.Find(first) && access.Find(first)->Generation == generation);
		CHECK(access.Find(first)->Tooltip.empty() && access.Find(first)->Value == "B" && !access.Find(second));
		ctx.BeginFrame({});
		access.ClearPanel("main", "properties");
		End(ctx);
		CHECK(!access.Find(first) && !access.Find(second));
	}

	void PresentationAndOwnership()
	{
		auto& access = WuiAccessibility::Get();
		WuiContext ctx;
		Open(ctx, "main");
		const auto paint = [&](const WuiInputState& input, WuiRect rect, bool present)
		{
			ctx.BeginFrame(input);
			const bool result = Button(ctx, first, rect, "Choose", theme);
			End(ctx, present);
			return result;
		};
		CHECK(!paint(Pointer(a, true, true), left, true)); // No presented target yet.
		CHECK(ctx.PresentedFrame() == 1);
		const auto published = *access.Find(first);
		CHECK(published.Mount == ctx.Mount() && published.Generation && published.Frame == 1);
		CHECK(!paint({}, right, false));
		CHECK(ctx.PresentedFrame() == 1 && access.Find(first)->Rect.X == left.X);
		CHECK(!paint(Pointer(b, true, true), right, false));
		CHECK(!paint(Pointer(a, true, false), right, false));
		CHECK(paint(Pointer(a, false, true), right, true));
		CHECK(access.Find(first)->Rect.X == right.X && access.Find(first)->Generation == published.Generation);
		CHECK(!paint(Pointer(b, false, true), right, true)); // Release cannot replay.
		CHECK(!paint(Pointer(b, true, false), right, true));
		ctx.SetBindingScope(42);
		CHECK(!paint(Pointer(b, false, true), right, true));
		CHECK(access.Find(first)->Generation != published.Generation);
		CHECK(!paint(Pointer(b, true, false), right, true));
		ctx.BeginFrame({});
		End(ctx);
		CHECK(!access.Find(first));
		CHECK(!paint(Pointer(b, false, true), right, true));
		CHECK(!paint(Pointer(b, true, false), right, true));
		auto wrong = Pointer(b, false, true);
		wrong.SourceMount = ctx.Mount() + 1;
		CHECK(!paint(wrong, right, true));
		CHECK(!paint(Pointer(b, false, true), right, true));
		ctx.BeginFrame({});
		ctx.PushClipRect({ 152, 0, 48, 64 });
		ctx.PushClipRect({ 156, 0, 80, 64 });
		Button(ctx, first, right, "Choose", theme);
		ctx.PopClipRect();
		ctx.PopClipRect();
		End(ctx);
		CHECK(access.Find(first)->HitRect.X == 156 && access.Find(first)->HitRect.W == 44);
		CHECK(!paint(Pointer({ 145, 20 }, true, true), right, true));
	}

	void OrderedEdges()
	{
		WuiContext ctx;
		Open(ctx, "ordered");
		std::string calls;
		auto draw = [&](const WuiInputState& input)
		{
			ctx.BeginFrame(input);
			if (ctx.ActivateButton(second, right))
				ctx.QueueCommand([&] { calls += 'b'; });
			if (ctx.ActivateButton(first, left))
				ctx.QueueCommand([&] { calls += 'a'; });
			CHECK(calls.empty());
			End(ctx);
		};
		draw({});
		WuiInputCollector collector;
		collector.SetMount(ctx.Mount());
		auto feed = [&](glm::vec2 point, bool down)
		{
			collector.OnMouseMove(point.x * UiScale(), point.y * UiScale());
			collector.OnMouseButton(0, down);
		};
		auto drain = [&]
		{
			WuiInputState result;
			collector.BeginFrame(result, { 640, 480 }, 60);
			collector.EndFrame();
			return result;
		};
		feed(a, true);
		feed(b, false);
		draw(drain());
		CHECK(calls.empty());
		feed(a, true);
		feed(a, false);
		feed(b, true);
		feed(b, false);
		WuiInputState peek;
		collector.PeekFrame(peek, { 640, 480 }, 60);
		const auto ordered = drain();
		CHECK(ordered.Events.size() == 8 && peek.Events.size() == ordered.Events.size());
		CHECK(ordered.Events[1].Position == a && ordered.Events[7].Position == b);
		CHECK(ordered.Events[1].Scale == UiScale() && ordered.Events[1].Mount == ctx.Mount());
		draw(ordered);
		CHECK(calls == "ab" && drain().Events.empty());
		calls.clear();
		feed(a, true);
		collector.ResetMouseState();
		feed(a, false);
		draw(drain());
		CHECK(calls.empty());
	}

	void NestedWindowsAndAutomation()
	{
		auto& access = WuiAccessibility::Get();
		auto& scripted = WuiScriptedInput::Get();
		WuiContext parent, child;
		Open(parent, "main");
		Open(child, "float:details");
		parent.BeginFrame({});
		parent.SetPanelId("primary");
		access.SetRegistrationOffset({ 1, 2 });
		child.BeginFrame({});
		child.SetPanelId("details");
		Button(child, first, right, "Choose", theme);
		End(child);
		CHECK(access.CurrentWindow() == "main" && access.CurrentPanel() == "primary");
		CHECK(access.RegistrationOffset() == glm::vec2(1, 2));
		access.SetRegistrationOffset({});
		Button(parent, first, left, "Choose", theme);
		parent.EndFrame();
		CHECK(access.Nodes().size() == 1 && access.Nodes().front().Window == "float:details");
		parent.PresentFrame(true);
		CHECK(access.Nodes().size() == 2);
		CHECK(!access.Find(first) && !access.FindByLabel("Choose", "button"));
		const auto target = access.Nodes().front();
		CHECK(scripted.QueueInvoke(target));
		scripted.QueueType(target.Window, "guarded");
		WuiInputState press;
		scripted.Apply(target.Window, press);
		CHECK(press.MouseClicked[0] && press.SourceMount == child.Mount());
		child.SetBindingScope(99);
		child.BeginFrame(press);
		CHECK(!Button(child, first, right, "Choose", theme));
		End(child);
		WuiInputState release;
		scripted.Apply(target.Window, release);
		CHECK(!release.MouseReleased[0] && !scripted.HasPending());
		CHECK(!scripted.QueueInvoke(target));
		scripted.QueueClick(target.Window, b);
		scripted.QueueType(target.Window, "discard");
		scripted.ClearWindow(target.Window);
		CHECK(!scripted.HasPending());
		child.SetWindowKey("float:renamed");
		CHECK(access.Nodes().size() == 1 && access.Find(first)->Window == "main");
	}

	template<class Draw>
	void Panel(WuiContext& ctx, uint64_t scope, const WuiRect& bounds, Draw draw)
	{
		const auto panel = ctx.PanelId();
		const auto binding = ctx.BindingScope();
		ctx.SetPanelId("panel-" + std::to_string(scope));
		ctx.SetBindingScope(scope);
		{
			WuiPanelInputScope owner(ctx, bounds);
			draw();
		}
		ctx.SetBindingScope(binding);
		ctx.SetPanelId(panel);
	}

	void PanelIsolation()
	{
		WuiContext ctx;
		Open(ctx, "panels");
		WuiInputState l, r;
		auto render = [&](const WuiInputState& state, bool overlap = false, bool present = true)
		{
			ctx.BeginFrame(state);
			Panel(ctx, 1, left, [&] { l = ctx.Input(); });
			Panel(ctx, 2, overlap ? left : right, [&] { r = ctx.Input(); });
			CHECK(ctx.Input().MousePos == state.MousePos && ctx.Input().Events.size() == state.Events.size());
			End(ctx, present);
		};
		render(Pointer(a, true, true));
		CHECK(!l.MouseClicked[0] && !r.MouseClicked[0]);
		render(Pointer(a, true, false));
		CHECK(l.MouseClicked[0] && l.MouseDown[0] && !r.MouseClicked[0] && !r.MouseDown[0]);
		CHECK(ctx.KeyboardPanel() == 1);
		ctx.ForgetBindingScope(2); // Retiring another panel must not cancel this drag.
		auto move = Pointer(b, false, false);
		move.MouseDown[0] = true;
		move.Wheel = 2;
		render(move);
		CHECK(l.MouseDown[0] && !r.MouseDown[0] && !l.Wheel && r.Wheel == 2);
		render(Pointer(b, false, true));
		CHECK(l.MouseReleased[0] && !r.MouseReleased[0]);
		render({}, true, false);
		render(Pointer(a, true, true), true);
		CHECK(l.MouseClicked[0] && !r.MouseClicked[0]); // Skipped overlap was never presented.
		render(Pointer(a, true, true));
		CHECK(!l.MouseClicked[0] && r.MouseClicked[0]); // Later panel occludes the earlier one.
		render(Pointer(a, true, true));
		WuiInputState ordered;
		ordered.MousePos = b;
		ordered.Events = {
			{ ctx.Mount(), a, {}, 1, 0x4f60, WuiEventKind::Text },
			{ ctx.Mount(), b, {}, 1, 0, WuiEventKind::PointerDown, false, true },
			{ ctx.Mount(), b, {}, 1, 0x597d, WuiEventKind::Text },
			{ ctx.Mount(), a, { 0, -1 }, 1, 0, WuiEventKind::Wheel },
			{ ctx.Mount(), b, {}, 1, 0, WuiEventKind::PointerCancel }
		};
		render(ordered);
		CHECK(l.TextInput.size() == 1 && l.TextInput.front() == 0x4f60);
		CHECK(r.TextInput.size() == 1 && r.TextInput.front() == 0x597d);
		CHECK(l.Events.size() == 2 && l.Wheel == -1 && !r.Wheel);
		CHECK(r.Events.size() == 3 && r.Events.front().Shift && r.Events.front().Position == b);
		CHECK(r.Events.back().Kind == WuiEventKind::PointerCancel && !r.MouseReleased[0]);
		render(Pointer(a, false, true));
		CHECK(!l.MouseReleased[0] && !r.MouseReleased[0]);

		ctx.BeginFrame({});
		Panel(ctx, 1, left, [&] { ctx.OpenPopup(first); });
		Panel(ctx, 2, right, [] {});
		End(ctx);
		ctx.BeginFrame(Pointer(b, true, false));
		Panel(ctx, 1, left, [&] {
			CHECK(ctx.Input().MouseClicked[0]);
			CHECK(ctx.ClosePopupsOnOutsideClick({ first }, left));
		});
		Panel(ctx, 2, right, [&] { CHECK(!ctx.Input().MouseClicked[0] && ctx.Input().Events.empty()); });
		End(ctx);
		render(Pointer(b, false, true));
		CHECK(!r.MouseReleased[0]);
	}

	void PanelDropdowns(bool searchable, bool flipUp)
	{
		WuiContext ctx;
		Open(ctx, flipUp ? "float:dropdown" : "main");
		auto& access = WuiAccessibility::Get();
		const WuiRect trigger { 16, flipUp ? 208.0f : 12.0f, 160, 24 };
		const glm::vec2 openAt { trigger.X + 24, trigger.Y + 12 };
		const WuiRect underlay { 184, 8, 104, 224 };
		// Use the same state choices as the designer's button inspector.
		const auto* button = WuiComponentRegistry::Find("button");
		CHECK(button && button->States.size() >= 3 && button->States[1].Id == "hover");
		std::vector<std::string> options;
		for (const auto& state : button->States)
			options.push_back(state.Label.empty() ? state.Id : state.Label);
		int selection = 0;
		float scroll = 0;
		bool underlyingClick = false;
		const auto paint = [&](WuiInputState input) {
			input.ViewportSize = { 300, 240 };
			ctx.BeginFrame(input);
			bool changed = false;
			Panel(ctx, 41, trigger, [&] {
				BeginScrollArea(ctx, trigger, trigger.H * 3, scroll, theme);
				Tooltip(ctx, trigger, "State hint");
				changed = searchable ? SearchableCombo(ctx, first, trigger, "State", options, selection, theme)
					: Combo(ctx, first, trigger, "State", options, selection, theme);
				CHECK(ctx.BindingScope() == 41 && ctx.ClipAllows(trigger) && !ctx.ClipAllows(underlay));
				EndScrollArea(ctx);
			});
			Panel(ctx, 42, underlay, [&] { underlyingClick |= Button(ctx, second, underlay, "Behind", theme); });
			// Both EditorShell and FloatWindowHost flush after restoring the window scope.
			CHECK(ctx.BindingScope() == 0);
			DrawTooltip(ctx, theme);
			End(ctx);
			return changed;
		};
		const auto itemCenter = [&](const std::string& name) {
			const auto* item = access.FindByLabel(name, "combo-option");
			CHECK(item && item->Visible && item->Interactive && item->Layer > 0);
			CHECK(item->Panel == "panel-41" && item->Window == ctx.WindowKey());
			const WuiRect r = item->HitRect;
			CHECK(flipUp ? r.Y + r.H <= trigger.Y : r.Y >= trigger.Y + trigger.H);
			const glm::vec2 center { r.X + r.W / 2, r.Y + r.H / 2 };
			CHECK(access.CanInvoke(*item, center, 0));
			return center;
		};
		const auto painted = [&](const std::string& name) {
			const auto& commands = ctx.OverlayCommands();
			return std::count_if(commands.begin(), commands.end(), [&](const auto& command) {
				return command.Kind == WuiDrawKind::Text && command.Text == name;
			});
		};

		CHECK(!paint({}));
		CHECK(!paint(Pointer(openAt, true, false)));
		CHECK(ctx.IsPopupOpen(first) && painted(options[1]) == 1 && !painted("State hint"));
		CHECK(ctx.IsTextInputActive() == searchable);
		const auto point = itemCenter(options[1]);
		CHECK(!paint(Pointer(openAt, false, true)) && selection == 0);
		CHECK(!paint(Pointer(point, true, false)) && selection == 0);
		CHECK(paint(Pointer(point, false, true)) && selection == 1);
		CHECK(!ctx.IsPopupOpen(first) && !ctx.IsTextInputActive());
		CHECK(!painted(options[1]));
		for (const auto& node : access.Nodes())
			if (node.Window == ctx.WindowKey() && node.Kind == "combo-option")
				CHECK(!node.Visible && !node.Interactive);
		CHECK(!paint({}) && !painted(options[1]));
		CHECK(access.Find(first) && access.Find(first)->Value == options[1]);
		selection = 2;
		CHECK(!paint({}) && access.Find(first) && access.Find(first)->Value == options[2]);
		CHECK(!paint(Pointer(openAt, true, true)));
		CHECK(!paint(Pointer({ 200, 20 }, true, false)) && !ctx.IsPopupOpen(first));
		CHECK(!paint(Pointer({ 200, 20 }, false, true)) && !underlyingClick);
		CHECK(!ctx.IsTextInputActive() && selection == 2);

		CHECK(!paint(Pointer(openAt, true, true)));
		WuiInputState escape;
		escape.KeyPressed = { KeyCodes::Escape };
		CHECK(!paint(escape) && !ctx.IsPopupOpen(first) && selection == 2);
		CHECK(!ctx.IsTextInputActive() && !WuiTextFocus::Get().Active());
		if (!searchable) return;

		CHECK(!paint(Pointer(openAt, true, true)) && ctx.IsTextInputActive());
		CHECK(WuiTextFocus::Get().Window() == ctx.WindowKey());
		WuiInputState filter;
		filter.TextInput = { 'h', 'O' };
		CHECK(!paint(filter) && ctx.IsTextInputActive());
		CHECK(painted(options[1]) == 1 && !painted(options[0]) && !painted(options[2]));
		(void)itemCenter(options[1]);
		WuiInputState submit;
		submit.KeyPressed = { KeyCodes::Enter };
		CHECK(paint(submit) && selection == 1 && !ctx.IsPopupOpen(first));
		CHECK(!ctx.IsTextInputActive() && !WuiTextFocus::Get().Active());
		submit.KeyDown = submit.KeyPressed;
		CHECK(!paint(submit) && ctx.IsPopupOpen(first) && ctx.IsTextInputActive());
		submit.KeyPressed.clear();
		CHECK(!paint(submit) && ctx.IsPopupOpen(first) && selection == 1);
		CHECK(!paint(Pointer(openAt, true, true)) && !ctx.IsPopupOpen(first) && !ctx.IsTextInputActive());
	}

	void DeferredPopupOrderAndIsolation()
	{
		using WuiWidgetsDetail::WuiDeferredPopupScope;
		WuiContext main, child;
		Open(main, "main");
		Open(child, "float:inspector");
		main.BeginFrame({});
		Panel(main, 41, left, [&] {
			WuiDeferredPopupScope parent(main);
			Label(main, a, "parent", theme.Text, theme.FontSizeBody);
			main.PushClipRect(left);
			{
				WuiDeferredPopupScope nested(main);
				CHECK(main.ClipAllows(right));
				Label(main, b, "nested", theme.Text, theme.FontSizeBody);
			}
			CHECK(!main.ClipAllows(right));
			main.PopClipRect();
			Label(main, b, "footer", theme.Text, theme.FontSizeBody);
		});
		CHECK(main.OverlayCommands().empty());
		child.BeginFrame({});
		Panel(child, 41, left, [&] {
			WuiDeferredPopupScope popup(child);
			Label(child, a, "child", theme.Text, theme.FontSizeBody);
		});
		DrawTooltip(child, theme);
		End(child);
		CHECK(child.OverlayCommands().size() == 1 && child.OverlayCommands()[0].Text == "child");
		CHECK(main.OverlayCommands().empty());
		End(main); // Hosts without a tooltip pass still publish the popup.
		const auto& commands = main.OverlayCommands();
		CHECK(commands.size() == 3 && commands[0].Text == "parent" && commands[1].Text == "footer"
			&& commands[2].Text == "nested");
		main.BeginFrame({});
		DrawTooltip(main, theme);
		End(main);
		CHECK(main.OverlayCommands().empty());
	}

	void PanelFocusAndModal()
	{
		WuiContext ctx;
		Open(ctx, "panel-focus");
		std::string before, after;
		auto render = [&](const WuiInputState& input)
		{
			ctx.BeginFrame(input);
			Panel(ctx, 1, left, [&] {
				TextField(ctx, first, left, before, theme);
				if (ctx.KeyboardPanel() == 2)
				{
					ctx.SetFocus(second);
					CHECK(ctx.Focus() == 0);
				}
			});
			Panel(ctx, 2, right, [&] {
				if (ctx.KeyboardPanel() == 1)
				{
					ctx.SetFocus(0);
					ctx.SetTextInputActive(false);
					CHECK(ctx.IsTextInputActive());
				}
				TextField(ctx, first, right, after, theme);
			});
			End(ctx);
		};
		render({});
		render(Pointer(a, true, true));
		CHECK(WuiTextFocus::Get().Panel() == "panel-1");
		WuiInputState text;
		text.TextInput = { 0x4f60 };
		render(text);
		CHECK(before == u8"你" && after.empty());
		auto click = Pointer(b, true, true);
		click.Events = {
			{ ctx.Mount(), b, {}, 1, 0, WuiEventKind::PointerDown },
			{ ctx.Mount(), b, {}, 1, 0x597d, WuiEventKind::Text },
			{ ctx.Mount(), b, {}, 1, 0, WuiEventKind::PointerUp }
		};
		render(click);
		CHECK(before == u8"你" && after == u8"好" && WuiTextFocus::Get().Panel() == "panel-2");
		ctx.BeginFrame({});
		Panel(ctx, 2, right, [&] {
			ctx.SetModal(second);
			ctx.PushOverlay();
			ctx.RegisterOverlayRect(left);
			CHECK(!ctx.ActivateButton(second, left));
			ctx.PopOverlay();
		});
		Panel(ctx, 1, left, [] {});
		End(ctx);
		ctx.BeginFrame(Pointer(a, true, true));
		Panel(ctx, 1, left, [&] { CHECK(ctx.Input().Events.empty() && !ctx.Input().MouseClicked[0]); });
		Panel(ctx, 2, right, [&] {
			ctx.PushOverlay();
			CHECK(ctx.ActivateButton(second, left));
			ctx.PopOverlay();
			ctx.ClearModal();
			CHECK(ctx.Focus() == first);
		});
		End(ctx);
	}

	void PanelTransferAndCapture()
	{
		WuiContext main, child;
		Open(main, "transfer");
		Open(child, "float:transfer");
		std::string text;
		auto edit = [&](WuiContext& owner, const WuiInputState& input) {
			owner.BeginFrame(input);
			Panel(owner, 71, left, [&] { TextField(owner, first, left, text, theme); });
			End(owner);
		};
		edit(main, {});
		edit(main, Pointer(a, true, false));
		CHECK(WuiTextFocus::Get().Window() == "transfer");
		main.BeginFrame({});
		End(main, false); // No new surface, the field still owns its draft.
		CHECK(main.KeyboardPanel() == 71);
		WuiInputState type;
		type.TextInput = { 0x4f60 };
		edit(main, type);
		CHECK(text == u8"你");
		CHECK(main.MoveBindingScopeTo(71, child));
		CHECK(!main.KeyboardPanel() && child.KeyboardPanel() == 71);
		CHECK(!WuiAccessibility::Get().Find(first));
		type.TextInput = { 0x597d };
		edit(child, type);
		CHECK(WuiAccessibility::Get().Find(first)->Mount == child.Mount());
		CHECK(text == u8"你好" && WuiTextFocus::Get().Window() == "float:transfer");
		CHECK(WuiTextFocus::Get().Panel() == "panel-71");

		const auto press = [&](WuiContext& owner, const WuiInputState& input) {
			bool active = false;
			owner.BeginFrame(input);
			Panel(owner, 71, left, [&] {
				active = owner.RouteActionTarget(second, left, "transfer-action").Activated;
			});
			End(owner);
			return active;
		};
		CHECK(!press(child, {}));
		CHECK(!press(child, Pointer(a, true, false)));
		CHECK(child.MoveBindingScopeTo(71, main));
		CHECK(!press(main, Pointer(a, false, true)));
		CHECK(!press(child, Pointer(a, false, true)));
		CHECK(!press(main, Pointer(a, true, false)));
		main.BeginFrame({});
		End(main);
		CHECK(!press(main, Pointer(a, false, true)));
		CHECK(press(main, Pointer(a, true, true)));
	}

	void RoutedControls()
	{
		WuiContext ctx;
		Open(ctx, "controls");
		bool checked = false;
		float value = 0.0f;
		auto render = [&](const WuiInputState& input) {
			ctx.BeginFrame(input);
			Panel(ctx, 1, left, [&] { Checkbox(ctx, first, left, "Toggle", checked, theme); });
			Panel(ctx, 2, right, [&] { SliderFloat(ctx, second, right, value, 0, 1, theme); });
			End(ctx);
		};
		render({});
		render(Pointer(a, true, false));
		CHECK(!checked);
		render(Pointer(b, false, true));
		CHECK(!checked && value == 0.0f);
		render(Pointer(a, true, true));
		CHECK(checked);
		render(Pointer(b, true, false));
		CHECK(value > 0.29f && value < 0.31f);
		auto held = Pointer(a, false, false);
		held.MouseDown[0] = true;
		render(held);
		CHECK(value == 0.0f && checked);
		render(Pointer(a, false, true));
		CHECK(checked && value == 0.0f);
	}

	void CustomTargetsAndReplay()
	{
		WuiContext ctx;
		Open(ctx, "custom");
		WuiTargetInput action;
		bool raw = false;
		const auto draw = [&](const WuiInputState& input, uint64_t binding)
		{
			ctx.BeginFrame(input);
			Panel(ctx, 1, left, [&] {
				raw = ctx.Input().MouseClicked[0] || ctx.Input().MouseReleased[0];
				action = ctx.RouteDragTarget(first, left, "keyframe", true, binding);
			});
			Panel(ctx, 2, right, [&] { CHECK(!ctx.Input().MouseReleased[0]); });
			End(ctx);
		};
		draw({}, 12);
		const uint64_t generation = action.Generation;
		draw(Pointer(a, true, false), 12);
		CHECK(!raw && action.Pressed && action.Held && action.PressPosition == a && action.Generation == generation);
		draw(Pointer(b, false, true), 12);
		CHECK(action.Released && action.ReleasePosition == b && !action.Activated);
		draw(Pointer(a, true, false), 12);
		draw(Pointer(a, false, true), 13);
		CHECK(!action.Activated && !action.Released && action.Generation != generation);
		draw(Pointer(a, true, false), 13);
		draw({}, 13);
		CHECK(action.Cancelled && !action.Held && !action.Activated);
		draw(Pointer(a, false, true), 13);
		CHECK(!action.Activated);

		auto& scripted = WuiScriptedInput::Get();
		auto& access = WuiAccessibility::Get();
		ctx.BeginFrame({});
		Button(ctx, first, left, "Back", theme);
		Button(ctx, second, left, "Front", theme);
		End(ctx);
		CHECK(!scripted.QueueInvoke(*access.Find(first)));
		CHECK(scripted.QueueInvoke(*access.Find(second)));
		scripted.ClearWindow(ctx.WindowKey());
		ctx.BeginFrame({});
		Button(ctx, first, left, "Back", theme);
		ctx.PushOverlay();
		ctx.RegisterOverlayRect(left);
		ctx.PopOverlay();
		End(ctx);
		CHECK(!scripted.QueueInvoke(*access.Find(first)));
		ctx.BeginFrame({});
		ctx.PushClipRect(right);
		Button(ctx, first, left, "Back", theme);
		ctx.PopClipRect();
		End(ctx);
		CHECK(!access.Find(first)->Visible && !scripted.QueueInvoke(*access.Find(first)));
		ctx.BeginFrame({});
		WuiAccessNode legacy;
		legacy.Id = first;
		legacy.Kind = "canvas-item";
		legacy.Rect = left;
		access.Register(legacy);
		legacy.Rect = right;
		access.Register(legacy);
		End(ctx);
		CHECK(!access.Find(first) && access.Nodes().size() == 2);
		for (const auto& node : access.Nodes()) CHECK(!node.Interactive && !scripted.QueueInvoke(node));

		ctx.BeginFrame({});
		Button(ctx, first, left, "Choose", theme);
		End(ctx);
		int calls = 0;
		ctx.BeginFrame(Pointer(a, true, true));
		if (Button(ctx, first, left, "Choose", theme)) ctx.QueueCommand([&] { ++calls; });
		CHECK(!Button(ctx, first, right, "Duplicate", theme));
		End(ctx);
		CHECK(calls == 0);
	}

	void ContextPressReplay()
	{
		auto& access = WuiAccessibility::Get();
		WuiContext ctx;
		Open(ctx, "content-context");
		const auto draw = [&](WuiId contextId, uint64_t binding, bool enabled, const char* kind) {
			ctx.BeginFrame({});
			ctx.RouteDragTarget(first, left, "tree-item", true, 31);
			ctx.RouteTarget(contextId, left, kind, WuiTargetIntent::Press, enabled, binding, 1);
			WuiAccessNode node;
			node.Id = first;
			node.Kind = "tree-item";
			node.Rect = left;
			access.Register(node);
			End(ctx);
			const auto* item = access.Find(first);
			CHECK(item && access.CanInvoke(*item, a, 0));
			return access.CanInvoke(*item, a, 1);
		};
		CHECK(draw(first, 31, true, "context-press"));
		CHECK(!draw(second, 31, true, "context-press"));
		CHECK(!draw(first, 32, true, "context-press"));
		CHECK(!draw(first, 31, false, "context-press"));
		CHECK(!draw(first, 31, true, "different-action"));
	}

	void SurfaceChildReplay()
	{
		auto& access = WuiAccessibility::Get();
		auto& scripted = WuiScriptedInput::Get();
		WuiContext ctx;
		Open(ctx, "surface-replay");
		const WuiId surface = HashId("embedded-surface");
		const WuiRect bounds { 0, 0, 260, 40 }, partial { 0, 8, 64, 24 };
		const auto item = [&](WuiId id, WuiRect rect, int layer = 0) {
			WuiAccessNode node;
			node.Id = id;
			node.Panel = "embedded-page";
			node.Kind = "canvas-button";
			node.Rect = rect;
			node.Layer = layer;
			access.Register(node);
		};
		WuiTargetInput pointer;
		const auto draw = [&](const WuiInputState& input, uint64_t binding, auto extra) {
			ctx.BeginFrame(input);
			Panel(ctx, 9, bounds, [&] {
				pointer = ctx.RouteDragTarget(surface, left, "simulation-surface", true, binding);
				const auto previous = access.SetInputParent(pointer.Generation);
				CHECK(!previous);
				item(first, partial);
				extra();
				CHECK(access.SetInputParent(previous) == pointer.Generation);
			});
			End(ctx);
		};
		const auto none = [] {};
		draw({}, 12, [&] { item(second, right); });
		const auto original = *access.Find(first);
		CHECK(original.HitRect.X == 8 && original.HitRect.W == 56);
		CHECK(!access.CanInvoke(original, { 4, 20 }, 0) && !access.CanInvoke(original, { 84, 20 }, 0));
		CHECK(!access.CanInvoke(original, a, 1) && !access.Find(second)->Visible);
		CHECK(scripted.QueueInvoke(original));
		WuiInputState down, up;
		scripted.Apply(ctx.WindowKey(), down);
		draw(down, 12, none);
		CHECK(pointer.Pressed && pointer.PressPosition == glm::vec2(36, 20));
		scripted.Apply(ctx.WindowKey(), up);
		draw(up, 12, none);
		CHECK(pointer.Released && pointer.Activated && !scripted.HasPending());

		draw({}, 12, [&] { item(second, left); });
		CHECK(!scripted.QueueInvoke(*access.Find(first)) && access.CanInvoke(*access.Find(second), a, 0));
		draw({}, 12, [&] { item(second, left, 3); });
		CHECK(!access.CanInvoke(*access.Find(first), a, 0));
		draw({}, 12, [&] { ctx.RouteActionTarget(second, left, "front-control"); });
		CHECK(!scripted.QueueInvoke(*access.Find(first)));
		draw({}, 12, [&] {
			ctx.PushOverlay();
			ctx.RegisterOverlayRect(left);
			item(second, left, 99);
			ctx.PopOverlay();
		});
		CHECK(!access.Find(second)->Interactive && !scripted.QueueInvoke(*access.Find(first)));
		draw({}, 12, [&] {
			auto previous = ctx.SetEditBinding(76, 5);
			item(second, left);
			ctx.SetEditBinding(previous);
		});
		CHECK(!access.Find(second)->Interactive);
		draw({}, 12, none);
		CHECK(scripted.QueueInvoke(*access.Find(first)));
		scripted.QueueType(ctx.WindowKey(), "must-not-transfer");
		WuiInputState press, cancel;
		scripted.Apply(ctx.WindowKey(), press);
		draw(press, 13, none);
		CHECK(!pointer.Pressed && access.Find(first)->Generation != original.Generation);
		scripted.Apply(ctx.WindowKey(), cancel);
		CHECK(!cancel.MouseReleased[0] && cancel.Events.size() == 1 && !scripted.HasPending());
		CHECK(cancel.Events.front().Kind == WuiEventKind::PointerCancel && cancel.SourceMount == ctx.Mount());
		CHECK(!scripted.QueueInvoke(original));

		CHECK(scripted.QueueInvoke(*access.Find(first)));
		ctx.BeginFrame({});
		Panel(ctx, 9, bounds, [&] {
			access.SetInputParent(pointer.Generation); // This frame has no such surface.
			item(first, left);
			access.SetInputParent(0);
		});
		End(ctx);
		WuiInputState rejected;
		scripted.Apply(ctx.WindowKey(), rejected);
		CHECK(!access.Find(first)->Interactive && !rejected.MouseClicked[0] && !scripted.HasPending());
		ctx.BeginFrame({});
		Panel(ctx, 9, bounds, [&] { pointer = ctx.RouteDragTarget(surface, left, "simulation-surface"); });
		Panel(ctx, 10, bounds, [&] {
			access.SetInputParent(pointer.Generation);
			item(first, left);
			access.SetInputParent(0);
		});
		End(ctx);
		CHECK(!access.Find(first)->Interactive && !scripted.QueueInvoke(*access.Find(first)));
	}

	void PresentationReceipts()
	{
		std::string receipts;
		const auto receive = [&](bool ok) { receipts += ok ? 'Y' : 'N'; };
		{
			WuiContext ctx;
			Open(ctx, "observer");
			ctx.BeginFrame({});
			ctx.OnFramePresented([&](bool ok) { receive(ok); ctx.OnFramePresented(receive); });
			ctx.EndFrame();
			CHECK(receipts.empty());
			ctx.PresentFrame(true);
			ctx.PresentFrame(true);
			CHECK(receipts == "Y");
			ctx.BeginFrame({});
			End(ctx, false);
			CHECK(receipts == "YN");
			ctx.BeginFrame({});
			ctx.OnFramePresented(receive);
			ctx.BeginFrame({});
			CHECK(receipts == "YNN");
			ctx.OnFramePresented(receive);
			ctx.EndFrame();
			ctx.BeginFrame({});
			CHECK(receipts == "YNNN");
			ctx.OnFramePresented(receive);
			ctx.SetWindowKey("remounted");
			CHECK(receipts == "YNNNN");
			ctx.BeginFrame({});
			ctx.OnFramePresented(receive);
		}
		CHECK(receipts == "YNNNNN");
	}

	void TargetEventSequence()
	{
		WuiContext ctx;
		Open(ctx, "simulation");
		WuiInputState sequence;
		auto draw = [&](const WuiInputState& in) {
			ctx.BeginFrame(in);
			Panel(ctx, 9, left, [&] {
				const auto target = ctx.RouteDragTarget(first, left, "simulation-surface");
				sequence = ctx.Input();
				ctx.CopyPointerEvents(target.Generation, sequence);
			});
			Panel(ctx, 11, right, [&] { ctx.ActivateButton(second, right); });
			End(ctx);
		};
		draw({});
		WuiInputState in;
		in.MousePos = b;
		in.Events = {
			{ ctx.Mount(), a, {}, 1.5f, 0, WuiEventKind::PointerDown, true },
			{ ctx.Mount(), a, { 0, 2 }, 1.5f, 0, WuiEventKind::Wheel },
			{ ctx.Mount(), b, {}, 1.5f, 0, WuiEventKind::PointerMove },
			{ ctx.Mount(), b, {}, 1.5f, 0x4f60, WuiEventKind::Text },
			{ ctx.Mount(), b, {}, 1.5f, 0, WuiEventKind::PointerUp },
			{ ctx.Mount(), b, {}, 1.5f, 0, WuiEventKind::PointerDown },
			{ ctx.Mount(), b, {}, 1.5f, 0, WuiEventKind::PointerUp }
		};
		draw(in);
		CHECK(sequence.Events.size() == 5 && sequence.MouseClicked[0] && sequence.MouseReleased[0]);
		CHECK(sequence.Events[0].Position == a && sequence.Events[0].Ctrl && sequence.Events[0].Scale == 1.5f);
		CHECK(sequence.Events[1].Kind == WuiEventKind::Wheel && sequence.Events[1].Scroll.y == 2);
		CHECK(sequence.Events[2].Kind == WuiEventKind::PointerMove && sequence.Events[2].Position == b);
		CHECK(sequence.Events[3].Kind == WuiEventKind::Text && sequence.Events[4].Position == b);
		draw(Pointer(a, true, false));
		CHECK(sequence.MouseClicked[0] && sequence.MouseDown[0] && !sequence.MouseReleased[0]);
		draw({});
		CHECK(sequence.Events.size() == 1 && sequence.Events[0].Kind == WuiEventKind::PointerCancel);
		CHECK(!sequence.MouseDown[0] && !sequence.MouseReleased[0]);
	}

	void NumericDraftIsolation()
	{
		WuiContext main, detached;
		Open(main, "numbers");
		Open(detached, "float:numbers");
		float cube = 2.0f, hud = 3.0f;
		int64_t count = 42;
		auto draw = [&](WuiContext& ctx, uint64_t doc, uint64_t object, const WuiInputState& in, uint64_t range = 1) {
			ctx.BeginFrame(in);
			Panel(ctx, 81, { 0, 0, 260, 40 }, [&] {
				const auto outer = ctx.SetEditBinding(doc, object, range);
				const auto inner = ctx.SetEditBinding(1000, 2000);
				CHECK(ctx.CurrentEditBinding()[0] == 1000);
				ctx.SetEditBinding(inner);
				CHECK(ctx.CurrentEditBinding()[0] == doc && ctx.CurrentEditBinding()[1] == object);
				DragFloat(ctx, first, left, object == 1 ? cube : hud, 0.01f, -100.0f, 100.0f, theme);
				DragInt(ctx, second, right, count, -100, 100, theme);
				ctx.SetEditBinding(outer);
			});
			CHECK(ctx.CurrentEditBinding() == WuiContext::EditBinding {});
			End(ctx);
		};
		draw(main, 100, 1, {});
		draw(main, 100, 1, Pointer(a, true, true));
		CHECK(!main.PendingNumericDrafts());
		WuiInputState partial;
		partial.TextInput = { '-' };
		draw(main, 100, 1, partial);
		CHECK(main.PendingNumericDrafts(100, 1, first) == 1 && cube == 2);
		CHECK(WuiAccessibility::Get().Find(first)->Value == "-");
		WuiInputState commit;
		commit.TextInput = { '7' };
		commit.KeyPressed = { KeyCodes::Enter };
		draw(main, 100, 2, commit);
		CHECK(hud == 3 && cube == 2 && main.PendingNumericDrafts(100, 2) == 0);
		draw(main, 200, 2, {});
		draw(main, 200, 2, Pointer(b, true, true));
		WuiInputState overflow;
		overflow.TextInput.assign(28, '9');
		overflow.KeyPressed = { KeyCodes::Enter };
		draw(main, 200, 2, overflow);
		CHECK(count == 42 && main.PendingNumericDrafts() == 2);
		WuiInputState select;
		select.Ctrl = true;
		select.KeyPressed = { KeyCodes::A };
		draw(main, 200, 2, select);
		CHECK(main.MoveBindingScopeTo(81, detached));
		CHECK(!main.PendingNumericDrafts() && detached.PendingNumericDrafts() == 2);
		draw(detached, 200, 2, commit);
		CHECK(count == 7 && detached.PendingNumericDrafts(200) == 0);
		draw(detached, 100, 1, {}, 2);
		draw(detached, 100, 1, commit, 2);
		CHECK(cube == 2 && detached.PendingNumericDrafts(100) == 1);
		draw(detached, 100, 1, {});
		draw(detached, 100, 1, Pointer(a, true, true));
		draw(detached, 100, 1, commit);
		CHECK(cube == -7 && hud == 3 && !detached.PendingNumericDrafts());
		draw(detached, 100, 1, Pointer(b, true, true));
		draw(detached, 100, 1, partial);
		CHECK(detached.PendingNumericDrafts(100, 1, second) == 1 && count == 7);
		CHECK(!detached.DiscardNumericDrafts(200));
		CHECK(detached.DiscardNumericDrafts(100, 1, second) == 1);
		CHECK(!detached.IsTextInputActive() && !WuiTextFocus::Get().Active());
		draw(detached, 100, 1, commit);
		CHECK(count == 7 && !detached.PendingNumericDrafts());
	}

	void TextAndNumericFocus()
	{
		WuiContext ctx, detached;
		Open(ctx, "text");
		Open(detached, "float:text");
		ctx.SetBindingScope(10);
		std::string text;
		ctx.BeginFrame({});
		ctx.SetFocus(first);
		TextField(ctx, first, left, text, theme);
		End(ctx);
		WuiInputCollector collector;
		collector.OnChar(0x4f60);
		collector.OnKey(KeyCodes::Left, true, false);
		collector.OnKey(KeyCodes::Left, false, false);
		collector.OnChar(0x597d);
		WuiInputState input;
		collector.BeginFrame(input, { 640, 480 }, 60);
		collector.EndFrame();
		ctx.BeginFrame(input);
		TextField(ctx, first, left, text, theme);
		End(ctx);
		CHECK(text == u8"好你");
		CHECK(WuiAccessibility::Get().Find(first)->Value == text);
		int64_t value = 42;
		const auto number = [&](WuiContext& owner, const WuiInputState& state)
		{
			owner.BeginFrame(state);
			const bool changed = NumberFieldInt(owner, second, right, value, -100, 100, theme);
			End(owner);
			return changed;
		};
		// The first paint of this field replaces the text control. Its
		// unpresented geometry must not accept the initial press or its up.
		CHECK(!number(ctx, Pointer(b, true, false)));
		CHECK(!number(ctx, Pointer(b, false, true)));
		CHECK(!ctx.IsTextInputActive());
		CHECK(!number(ctx, Pointer(b, true, false)));
		CHECK(!number(ctx, Pointer(b, false, true)));
		CHECK(ctx.IsTextInputActive() && WuiTextFocus::Get().Id() == second);
		WuiInputState partial;
		partial.TextInput = { '-' };
		CHECK(!number(ctx, partial));
		CHECK(value == 42 && WuiAccessibility::Get().Find(second)->Value == "-");
		CHECK(!number(ctx, {}) && ctx.IsTextInputActive());
		CHECK(ctx.MoveBindingScopeTo(10, detached));
		detached.SetBindingScope(10);
		CHECK(!number(detached, {}) && WuiTextFocus::Get().Window() == "float:text");
		WuiInputState commit;
		commit.TextInput = { '7' };
		commit.KeyPressed = { KeyCodes::Enter };
		CHECK(number(detached, commit) && value == -7 && !detached.IsTextInputActive());
		value = 19;
		CHECK(!number(detached, {}));
		const auto& nodes = WuiAccessibility::Get().Nodes();
		CHECK(std::any_of(nodes.begin(), nodes.end(), [](const auto& node)
		{
			return node.Window == "float:text" && node.Id == second && node.Value == "19";
		}));
	}
}

int main()
{
	try
	{
		WuiAccessibility::Get().SetEnabled(true);
		IndependentPointerSources();
		RecycledAccessibilityRows();
		PresentationAndOwnership();
		OrderedEdges();
		NestedWindowsAndAutomation();
		PanelIsolation();
		DeferredPopupOrderAndIsolation();
		for (bool searchable : { false, true })
			for (bool flipUp : { false, true })
				PanelDropdowns(searchable, flipUp);
		PanelFocusAndModal();
		PanelTransferAndCapture();
		RoutedControls();
		CustomTargetsAndReplay();
		ContextPressReplay();
		SurfaceChildReplay();
		PresentationReceipts();
		TargetEventSequence();
		NumericDraftIsolation();
		TextAndNumericFocus();
		WuiAccessibility::Get().SetEnabled(false);
		std::puts("World.WuiEventRouting: all checks passed");
		return 0;
	}
	catch (const std::exception& error)
	{
		std::fprintf(stderr, "World.WuiEventRouting: FAILED: %s\n", error.what());
		return 1;
	}
}
