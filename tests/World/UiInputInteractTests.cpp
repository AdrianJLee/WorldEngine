//
//

#include "World/Core/KeyCodes.h"
#include "World/UI/UiInputRouter.h"
#include "World/UI/UiNodeRegistry.h"
#include "World/UI/UiResponsive.h"
#include "World/UI/UiScreen.h"
#include "World/UI/UiTypes.h"
#include "World/WUI/WuiContext.h"
#include "World/WUI/WuiInputCollector.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <glm/glm.hpp>

namespace
{
	using namespace World;
	using namespace World::UI;

	void Check(bool condition, const char* expression, int line)
	{
		if (!condition)
			throw std::runtime_error(std::string("line ") + std::to_string(line) + ": " + expression);
	}
#define CHECK(expression) Check(static_cast<bool>(expression), #expression, __LINE__)

	void CheckStr(const std::string& actual, const std::string& expected, const char* expression, int line)
	{
		if (actual != expected)
		{
			throw std::runtime_error(std::string("line ") + std::to_string(line) + ": " + expression +
				" (actual '" + actual + "', expected '" + expected + "')");
		}
	}
#define CHECK_STR(actual, expected) CheckStr((actual), (expected), #actual " == " #expected, __LINE__)

	void CheckNear(float actual, float expected, float tolerance, const char* expression, int line)
	{
		if (std::fabs(actual - expected) > tolerance)
		{
			throw std::runtime_error(std::string("line ") + std::to_string(line) + ": " + expression +
				" (actual " + std::to_string(actual) + ", expected " + std::to_string(expected) + ")");
		}
	}
#define CHECK_NEAR(actual, expected, tolerance) \
	CheckNear(static_cast<float>(actual), static_cast<float>(expected), static_cast<float>(tolerance), #actual " ~= " #expected, __LINE__)

	constexpr float kW = 1920.0f;
	constexpr float kH = 1080.0f;

	UiAnchor FullStretch()
	{
		UiAnchor anchor;
		anchor.Min = { 0.0f, 0.0f };
		anchor.Max = { 1.0f, 1.0f };
		anchor.Pivot = { 0.5f, 0.5f };
		return anchor;
	}

	UiAnchor PointAnchor(float x, float y, float w, float h)
	{
		UiAnchor anchor;
		anchor.Min = { 0.0f, 0.0f };
		anchor.Max = { 0.0f, 0.0f };
		anchor.Pivot = { 0.0f, 0.0f };
		anchor.Offset = { x, y };
		anchor.Size = { w, h };
		return anchor;
	}

	UiNode MakeNode(std::string id, std::string type)
	{
		UiNode node;
		node.Id = std::move(id);
		node.Type = std::move(type);
		return node;
	}

	void SetProp(UiNode& node, std::string name, std::string value)
	{
		node.Props.push_back(UiProp { std::move(name), std::move(value) });
	}

	void SetOn(UiNode& node, std::string event, std::string command)
	{
		node.On.push_back(UiCommandDecl { std::move(event), std::move(command) });
	}

	UiDocument MakeDoc(std::vector<UiNode> roots)
	{
		UiDocument doc;
		doc.FormatVersion = kUiDocumentFormatVersion;
		doc.Screen = "Interact";
		doc.Design.Resolution = glm::vec2 { kW, kH };
		doc.Design.ScaleMode = UiScaleMode::ConstantPixelSize;
		doc.Nodes = std::move(roots);
		return doc;
	}

	UiScreen BuildAndLayout(const UiDocument& doc)
	{
		UiScreen screen;
		std::string error;
		Check(screen.Build(doc, &error), ("screen build: " + error).c_str(), __LINE__);
		UiDesign design;
		design.Resolution = { kW, kH };
		design.ScaleMode = UiScaleMode::ConstantPixelSize;
		Check(screen.Layout(ComputeUiViewport(design, UiSafeArea {}, UiSurface { { kW, kH }, 1.0f })),
			"screen layout", __LINE__);
		return screen;
	}

	Wui::WuiInputState MouseInput(glm::vec2 point)
	{
		Wui::WuiInputState input;
		input.MousePos = point;
		input.ViewportSize = { kW, kH };
		return input;
	}

	void Press(Wui::WuiInputState& input)
	{
		input.MouseDown[0] = true;
		input.MouseClicked[0] = true;
	}

	Wui::WuiInputState KeyInput(uint32_t key)
	{
		Wui::WuiInputState input;
		input.KeyPressed.push_back(key);
		return input;
	}


	void TestSliderDragCrossFrame()
	{
		UiNode root = MakeNode("root", "Panel");
		root.Anchor = FullStretch();
		UiNode slider = MakeNode("volume", "Slider");
		slider.Anchor = PointAnchor(100.0f, 100.0f, 200.0f, 40.0f);   // x: 100..300
		SetProp(slider, "min", "0");
		SetProp(slider, "max", "1");
		SetOn(slider, "Change", "ui.volume.change");
		SetOn(slider, "Commit", "ui.volume.commit");
		root.Children.push_back(std::move(slider));

		UiScreen screen = BuildAndLayout(MakeDoc({ std::move(root) }));
		UiCommandQueue queue;
		UiInputRouter router;

		Wui::WuiInputState press = MouseInput(glm::vec2 { 200.0f, 120.0f });
		Press(press);
		CHECK(router.Update(screen, press, queue));
		CHECK(router.LastFrame().PointerConsumed);
		CHECK(router.IsDragging());
		CHECK_STR(router.DraggingId(), "volume");
		CHECK(queue.Size() == 1);
		CHECK_STR(queue.Commands()[0].Event, "Change");
		CHECK_STR(queue.Commands()[0].Command, "ui.volume.change");
		CHECK_NEAR(std::stof(queue.Commands()[0].Value), 0.5f, 0.001f);

		queue.Clear();
		Wui::WuiInputState held1 = MouseInput(glm::vec2 { 250.0f, 120.0f });
		held1.MouseDown[0] = true;
		CHECK(router.Update(screen, held1, queue));
		CHECK(router.IsDragging());
		CHECK_NEAR(std::stof(queue.Commands().back().Value), 0.75f, 0.001f);

		queue.Clear();
		Wui::WuiInputState held2 = MouseInput(glm::vec2 { 260.0f, 120.0f });
		held2.MouseDown[0] = true;
		CHECK(router.Update(screen, held2, queue));
		CHECK(router.IsDragging());
		CHECK(queue.Size() == 1);
		CHECK_STR(queue.Commands()[0].Event, "Change");
		CHECK_NEAR(std::stof(queue.Commands()[0].Value), 0.8f, 0.001f);

		queue.Clear();
		Wui::WuiInputState release = MouseInput(glm::vec2 { 200.0f, 120.0f });
		release.MouseReleased[0] = true;
		CHECK(router.Update(screen, release, queue));
		CHECK(router.LastFrame().PointerConsumed);
		CHECK(!router.IsDragging());
		CHECK(queue.Size() == 1);
		CHECK_STR(queue.Commands()[0].Event, "Commit");
		CHECK_STR(queue.Commands()[0].Command, "ui.volume.commit");
		CHECK_NEAR(std::stof(queue.Commands()[0].Value), 0.5f, 0.001f);
	}


	void TestSliderStepQuantization()
	{
		UiNode root = MakeNode("root", "Panel");
		root.Anchor = FullStretch();
		UiNode slider = MakeNode("s", "Slider");
		slider.Anchor = PointAnchor(100.0f, 100.0f, 200.0f, 40.0f);
		SetProp(slider, "min", "0");
		SetProp(slider, "max", "10");
		SetProp(slider, "step", "1");
		root.Children.push_back(std::move(slider));

		UiScreen screen = BuildAndLayout(MakeDoc({ std::move(root) }));
		UiCommandQueue queue;
		UiInputRouter router;

		Wui::WuiInputState press = MouseInput(glm::vec2 { 175.0f, 120.0f });
		Press(press);
		CHECK(router.Update(screen, press, queue));
		CHECK_NEAR(std::stof(queue.Commands().back().Value), 4.0f, 0.001f);

		queue.Clear();
		Wui::WuiInputState held = MouseInput(glm::vec2 { 150.0f, 120.0f });
		held.MouseDown[0] = true;
		CHECK(router.Update(screen, held, queue));
		CHECK_NEAR(std::stof(queue.Commands().back().Value), 3.0f, 0.001f);

		queue.Clear();
		Wui::WuiInputState release = MouseInput(glm::vec2 { 175.0f, 120.0f });
		release.MouseReleased[0] = true;
		CHECK(router.Update(screen, release, queue));
		CHECK_STR(queue.Commands().back().Event, "Commit");
		CHECK_NEAR(std::stof(queue.Commands().back().Value), 4.0f, 0.001f);
	}


	void TestTextFieldTypingCommit()
	{
		UiNode root = MakeNode("root", "Panel");
		root.Anchor = FullStretch();
		UiNode field = MakeNode("input", "TextField");
		field.Anchor = PointAnchor(100.0f, 100.0f, 200.0f, 40.0f);
		SetOn(field, "Commit", "ui.input.commit");
		root.Children.push_back(std::move(field));

		UiScreen screen = BuildAndLayout(MakeDoc({ std::move(root) }));
		UiCommandQueue queue;
		UiInputRouter router;

		Wui::WuiInputState click = MouseInput(glm::vec2 { 150.0f, 120.0f });
		Press(click);
		CHECK(router.Update(screen, click, queue));
		CHECK(queue.Empty());
		CHECK(router.IsEditing());
		CHECK_STR(router.EditingNodeId(), "input");
		CHECK_STR(router.FocusedId(), "input");
		CHECK(router.FocusDomain() == UiFocusDomain::Text);

		Wui::WuiInputState typing = MouseInput(glm::vec2 { 150.0f, 120.0f });
		typing.TextInput = { 'a', 'b', 'c' };
		CHECK(!router.Update(screen, typing, queue));
		CHECK(router.LastFrame().KeyboardConsumed);
		CHECK_STR(router.EditingText(), "abc");
		CHECK(queue.Empty());

		const Wui::WuiInputState backspace = KeyInput(World::Backspace);
		router.Update(screen, backspace, queue);
		CHECK_STR(router.EditingText(), "ab");

		const Wui::WuiInputState enter = KeyInput(World::Enter);
		router.Update(screen, enter, queue);
		CHECK(router.LastFrame().KeyboardConsumed);
		CHECK(!router.IsEditing());
		CHECK(router.FocusDomain() == UiFocusDomain::Navigation);
		CHECK(queue.Size() == 1);
		CHECK_STR(queue.Commands()[0].Event, "Commit");
		CHECK_STR(queue.Commands()[0].NodeId, "input");
		CHECK_STR(queue.Commands()[0].Command, "ui.input.commit");
		CHECK_STR(queue.Commands()[0].Value, "ab");
	}


	void TestTextFieldEscapeRevert()
	{
		UiNode root = MakeNode("root", "Panel");
		root.Anchor = FullStretch();
		UiNode field = MakeNode("input", "TextField");
		field.Anchor = PointAnchor(100.0f, 100.0f, 200.0f, 40.0f);
		SetProp(field, "value", "orig");
		SetOn(field, "Commit", "ui.input.commit");
		root.Children.push_back(std::move(field));

		UiScreen screen = BuildAndLayout(MakeDoc({ std::move(root) }));
		UiCommandQueue queue;
		UiInputRouter router;

		Wui::WuiInputState click = MouseInput(glm::vec2 { 150.0f, 120.0f });
		Press(click);
		router.Update(screen, click, queue);
		CHECK_STR(router.EditingText(), "orig");

		Wui::WuiInputState typing = MouseInput(glm::vec2 { 150.0f, 120.0f });
		typing.TextInput = { 'z' };
		router.Update(screen, typing, queue);
		CHECK_STR(router.EditingText(), "origz");

		const Wui::WuiInputState escape = KeyInput(World::Escape);
		router.Update(screen, escape, queue);
		CHECK(router.LastFrame().KeyboardConsumed);
		CHECK(!router.IsEditing());
		CHECK_STR(router.EditingText(), "orig");
		CHECK(queue.Empty());
	}


	void TestEditingArrowDoesNotNavigate()
	{
		UiNode root = MakeNode("root", "Panel");
		root.Anchor = FullStretch();
		UiNode first = MakeNode("tf0", "TextField");
		first.Anchor = PointAnchor(100.0f, 100.0f, 200.0f, 40.0f);
		UiNode second = MakeNode("tf1", "TextField");
		second.Anchor = PointAnchor(500.0f, 100.0f, 200.0f, 40.0f);
		root.Children.push_back(std::move(first));
		root.Children.push_back(std::move(second));

		UiScreen screen = BuildAndLayout(MakeDoc({ std::move(root) }));
		UiCommandQueue queue;
		UiInputRouter router;

		Wui::WuiInputState click = MouseInput(glm::vec2 { 150.0f, 120.0f });
		Press(click);
		router.Update(screen, click, queue);
		CHECK(router.IsEditing());
		CHECK_STR(router.FocusedId(), "tf0");

		const Wui::WuiInputState right = KeyInput(World::Right);
		router.Update(screen, right, queue);
		CHECK_STR(router.FocusedId(), "tf0");
		CHECK(router.IsEditing());
		CHECK(router.LastFrame().KeyboardConsumed);
	}


	void TestWheelScrollsContainer()
	{
		UiNode root = MakeNode("root", "Panel");
		root.Anchor = FullStretch();
		UiNode scroller = MakeNode("scroller", "Panel");
		scroller.Anchor = PointAnchor(0.0f, 0.0f, 200.0f, 200.0f);
		SetProp(scroller, "scrollable", "true");
		UiNode tall = MakeNode("tall", "Panel");
		tall.Anchor = PointAnchor(0.0f, 300.0f, 50.0f, 50.0f);
		scroller.Children.push_back(std::move(tall));
		root.Children.push_back(std::move(scroller));

		UiScreen screen = BuildAndLayout(MakeDoc({ std::move(root) }));
		UiInputRouter router;

		CHECK_NEAR(screen.ScrollOffset("scroller").y, 0.0f, 0.001f);

		Wui::WuiInputState wheel = MouseInput(glm::vec2 { 100.0f, 100.0f });
		wheel.Wheel = -1.0f;
		CHECK(!router.Update(screen, wheel));
		CHECK(router.LastFrame().WheelConsumed);
		CHECK_STR(router.LastFrame().WheelTargetId, "scroller");
		CHECK_NEAR(screen.ScrollOffset("scroller").y, 40.0f, 0.001f);

		Wui::WuiInputState blank = MouseInput(glm::vec2 { 600.0f, 600.0f });
		blank.Wheel = -1.0f;
		CHECK(!router.Update(screen, blank));
		CHECK(!router.LastFrame().WheelConsumed);
		CHECK_NEAR(screen.ScrollOffset("scroller").y, 40.0f, 0.001f);
	}


	void TestWheelScrollStep()
	{
		UiNode root = MakeNode("root", "Panel");
		root.Anchor = FullStretch();
		UiNode scroller = MakeNode("scroller", "Panel");
		scroller.Anchor = PointAnchor(0.0f, 0.0f, 200.0f, 200.0f);
		SetProp(scroller, "scrollable", "true");
		SetProp(scroller, "scrollStep", "10");
		UiNode tall = MakeNode("tall", "Panel");
		tall.Anchor = PointAnchor(0.0f, 300.0f, 50.0f, 50.0f);
		scroller.Children.push_back(std::move(tall));
		root.Children.push_back(std::move(scroller));

		UiScreen screen = BuildAndLayout(MakeDoc({ std::move(root) }));
		UiInputRouter router;

		Wui::WuiInputState down1 = MouseInput(glm::vec2 { 100.0f, 100.0f });
		down1.Wheel = -1.0f;
		router.Update(screen, down1);
		CHECK_NEAR(screen.ScrollOffset("scroller").y, 10.0f, 0.001f);

		Wui::WuiInputState down2 = MouseInput(glm::vec2 { 100.0f, 100.0f });
		down2.Wheel = -1.0f;
		router.Update(screen, down2);
		CHECK_NEAR(screen.ScrollOffset("scroller").y, 20.0f, 0.001f);

		Wui::WuiInputState up = MouseInput(glm::vec2 { 100.0f, 100.0f });
		up.Wheel = 5.0f;
		router.Update(screen, up);
		CHECK_NEAR(screen.ScrollOffset("scroller").y, 0.0f, 0.001f);
	}


	void TestTextFieldUnicodeBackspace()
	{
		UiNode root = MakeNode("root", "Panel");
		root.Anchor = FullStretch();
		UiNode field = MakeNode("input", "TextField");
		field.Anchor = PointAnchor(100.0f, 100.0f, 200.0f, 40.0f);
		root.Children.push_back(std::move(field));

		UiScreen screen = BuildAndLayout(MakeDoc({ std::move(root) }));
		UiCommandQueue queue;
		UiInputRouter router;

		Wui::WuiInputState click = MouseInput(glm::vec2 { 150.0f, 120.0f });
		Press(click);
		router.Update(screen, click, queue);

		Wui::WuiInputState typing = MouseInput(glm::vec2 { 150.0f, 120.0f });
		typing.TextInput = { 'a', 0x00E9u };
		router.Update(screen, typing, queue);
		CHECK(router.EditingText().size() == 3);

		const Wui::WuiInputState backspace = KeyInput(World::Backspace);
		router.Update(screen, backspace, queue);
		CHECK_STR(router.EditingText(), "a");
	}


	void TestOrderedLayoutGestures()
	{
		UiDocument doc;
		CHECK(UiDocumentIO::LoadFile("templates/network/cpp/assets/ui/Vault.wui", doc));
		CHECK(doc.FormatVersion == kUiDocumentFormatVersion);
		UiScreen screen;
		CHECK(screen.Build(doc));
		CHECK(screen.Layout(ComputeUiViewport(doc, { doc.Design.Resolution, 1.0f })));
		const auto center = [&](const char* id) {
			const auto box = screen.Viewport().DesignRectToPhysical(screen.RectOf(id));
			CHECK(box.W > 0 && box.H > 0);
			return glm::vec2 { box.X + box.W * 0.5f, box.Y + box.H * 0.5f };
		};
		const auto host = center("host"), join = center("join");
		CHECK(host != join);
		Wui::WuiInputCollector collector;
		UiInputRouter router;
		UiCommandQueue queue;
		Wui::WuiContext source, other;
		collector.SetMount(source.Mount());
		const auto point = [&](glm::vec2 pos) {
			const auto physical = pos * Wui::UiScale();
			collector.OnMouseMove(physical.x, physical.y);
		};
		const auto tap = [&](glm::vec2 pos) {
			point(pos);
			collector.OnMouseButton(0, true);
			collector.OnMouseButton(0, false);
		};
		const auto route = [&] {
			Wui::WuiInputState input;
			collector.BeginFrame(input, doc.Design.Resolution, 0);
			queue.Clear();
			router.Update(screen, input, queue);
			collector.EndFrame();
		};
		tap(host);
		tap(join);
		point(screen.Viewport().PhysicalOrigin);
		route();
		CHECK(router.LastFrame().PointerConsumed && router.LastFrame().HitId.empty());
		CHECK(queue.Size() == 2 && router.LastFrame().CommandsEmitted == 2);
		CHECK_STR(queue.Commands()[0].Command, "vault.host");
		CHECK_STR(queue.Commands()[1].Command, "vault.join");
		CHECK_STR(router.FocusedId(), "join");

		point(host);
		collector.OnMouseButton(0, true);
		point(join);
		point(host);
		collector.OnMouseButton(0, false);
		route();
		CHECK(router.LastFrame().PointerConsumed && queue.Empty() && !router.HasCapture());
		point(host);
		collector.OnMouseButton(0, true);
		collector.OnKey(World::Escape, true, false);
		collector.OnMouseButton(0, false);
		collector.OnKey(World::Escape, false, false);
		route();
		CHECK(router.LastFrame().KeyboardConsumed && router.LastFrame().PointerConsumed);
		CHECK(queue.Empty() && !router.HasCapture());
		point(join);
		collector.OnMouseButton(0, true);
		route();
		CHECK(router.PressedId() == "join" && queue.Empty());
		collector.ResetMouseState();
		route();
		CHECK(!router.HasCapture() && router.LastFrame().PointerConsumed && queue.Empty());
		point(host);
		collector.OnMouseButton(0, true);
		route();
		CHECK(router.HasCapture());
		auto cross = MouseInput(host);
		cross.SourceMount = other.Mount();
		cross.Events.push_back({ cross.SourceMount, host, {}, Wui::UiScale(), 0, Wui::WuiEventKind::PointerUp });
		router.Update(screen, cross, queue);
		CHECK(queue.Empty() && !router.HasCapture() && router.FocusedId().empty());

		// A programmatic replacement can retain the same alias and rectangle.
		// Changing a button to a different control cannot complete its gesture.
		auto down = MouseInput(host);
		Press(down);
		CHECK(router.Update(screen, down, queue) && queue.Empty());
		doc.ForEachNode([](UiNode& node, const std::string&) { if (node.Id == "host") node.Type = "Checkbox"; });
		CHECK(screen.Build(doc));
		CHECK(screen.Layout(ComputeUiViewport(doc, { doc.Design.Resolution, 1.0f })));
		auto up = MouseInput(host);
		up.MouseReleased[0] = true;
		router.Update(screen, up, queue);
		CHECK(queue.Empty() && !router.HasCapture());
	}

	void TestCollectorSnapshotAndFocus()
	{
		Wui::WuiInputCollector collector;
		collector.OnKey(World::LeftShift, true, false);
		collector.OnKey(World::KPEnter, true, false);
		collector.OnKey(World::KPEnter, true, true);
		collector.OnChar(0x95f8);
		collector.OnMouseMove(100.0f, 50.0f);
		collector.OnMouseButton(0, true);
		collector.OnMouseButton(0, false);
		collector.OnMouseScroll(0.0f, -2.0f);
		Wui::WuiInputState routed, drawn;
		collector.PeekFrame(routed, { kW, kH }, 60.0f);
		collector.BeginFrame(drawn, { kW, kH }, 60.0f);
		CHECK(routed.MouseClicked[0] && routed.MouseReleased[0] && !routed.MouseDown[0]);
		CHECK(drawn.MouseClicked[0] && drawn.MouseReleased[0] && !drawn.MouseDown[0]);
		CHECK(routed.Wheel == -2.0f && drawn.Wheel == routed.Wheel);
		CHECK(routed.Shift && drawn.Shift);
		CHECK(routed.KeyPressed == drawn.KeyPressed && routed.KeyPressed.size() == 2);
		CHECK(routed.KeyRepeated == drawn.KeyRepeated && routed.KeyRepeated.size() == 1);
		CHECK(routed.KeyRepeated.front() == World::Enter);
		CHECK(routed.TextInput == drawn.TextInput && routed.TextInput.size() == 1);
		CHECK(routed.TextInput.front() == 0x95f8);
		collector.EndFrame();
		collector.PeekFrame(routed, { kW, kH }, 60.0f);
		CHECK(!routed.MouseClicked[0] && !routed.MouseReleased[0] && routed.Wheel == 0.0f);
		CHECK(routed.TextInput.empty() && routed.KeyPressed.empty() && routed.KeyRepeated.empty());
		CHECK(routed.Shift && !routed.KeyDown.empty());
		collector.Reset();
		collector.PeekFrame(routed, { kW, kH }, 60.0f);
		CHECK(!routed.Shift && routed.KeyDown.empty());
	}

	void TestSetEditingTextPreset()
	{
		UiNode root = MakeNode("root", "Panel");
		root.Anchor = FullStretch();
		UiNode field = MakeNode("input", "TextField");
		field.Anchor = PointAnchor(100.0f, 100.0f, 200.0f, 40.0f);
		SetProp(field, "value", "propval");
		root.Children.push_back(std::move(field));

		UiScreen screen = BuildAndLayout(MakeDoc({ std::move(root) }));

		{
			UiCommandQueue queue;
			UiInputRouter router;
			router.SetEditingText("input", "preset");
			Wui::WuiInputState click = MouseInput(glm::vec2 { 150.0f, 120.0f });
			Press(click);
			router.Update(screen, click, queue);
			CHECK_STR(router.EditingText(), "preset");
		}
		{
			UiCommandQueue queue;
			UiInputRouter router;
			Wui::WuiInputState click = MouseInput(glm::vec2 { 150.0f, 120.0f });
			Press(click);
			router.Update(screen, click, queue);
			CHECK_STR(router.EditingText(), "propval");
			router.SetEditingText("input", "live");
			CHECK_STR(router.EditingText(), "live");
		}
	}
}

int main()
{
	try
	{
		TestSliderDragCrossFrame();
		TestSliderStepQuantization();
		TestTextFieldTypingCommit();
		TestTextFieldEscapeRevert();
		TestEditingArrowDoesNotNavigate();
		TestWheelScrollsContainer();
		TestWheelScrollStep();
		TestTextFieldUnicodeBackspace();
		TestSetEditingTextPreset();
		TestCollectorSnapshotAndFocus();
		TestOrderedLayoutGestures();
	}
	catch (const std::exception& error)
	{
		std::fprintf(stderr, "World.UiInputInteract FAILED: %s\n", error.what());
		return 1;
	}
	std::printf("World.UiInputInteract OK\n");
	return 0;
}
