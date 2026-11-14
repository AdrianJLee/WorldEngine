// World.UiPaint — GameUI(M2)drawing + accessibility registration, headless.
//
// 覆盖(派工单验收):
//   ① 六件内置类型(Panel/Label/Button/Image/ProgressBar/Toggle)各自至少画出一条命令;
//   ② 未知 Type → 可读错误 + 跳过该节点(不静默画空气),同批其它节点继续画;
//   ③ 无障碍节点数与 Role/Path/Label/Value/Rect 正确,且矩形 = 设计矩形经同一视口映射。
//
// 说明:本文件不构建、不渲染;只断言"命令进了 WuiContext、节点进了无障碍树"。

#include "World/UI/UiPainter.h"
#include "World/UI/UiNodeRegistry.h"
#include "World/UI/UiScreen.h"
#include "World/UI/UiTypes.h"
#include "World/WUI/WuiAccessibility.h"
#include "World/WUI/WuiContext.h"

#include <cmath>
#include <cstdio>
#include <stdexcept>
#include <string>
#include <string_view>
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

	void CheckRect(const Wui::WuiRect& rect, float x, float y, float w, float h, const char* expression, int line)
	{
		const bool ok = std::fabs(rect.X - x) <= 0.01f && std::fabs(rect.Y - y) <= 0.01f &&
			std::fabs(rect.W - w) <= 0.01f && std::fabs(rect.H - h) <= 0.01f;
		if (!ok)
		{
			throw std::runtime_error(std::string("line ") + std::to_string(line) + ": " + expression +
				" (actual [" + std::to_string(rect.X) + ", " + std::to_string(rect.Y) + ", " +
				std::to_string(rect.W) + ", " + std::to_string(rect.H) + "] expected [" +
				std::to_string(x) + ", " + std::to_string(y) + ", " + std::to_string(w) + ", " +
				std::to_string(h) + "])");
		}
	}
#define CHECK_RECT(rect, x, y, w, h) CheckRect((rect), (x), (y), (w), (h), #rect, __LINE__)

	constexpr float kDesignW = 1920.0f;
	constexpr float kDesignH = 1080.0f;
	constexpr float kPhysicalW = 1280.0f;
	constexpr float kPhysicalH = 720.0f;
	// 设计 1920x1080 → 物理 1280x720:宽高比相同 ⇒ 任何 Match 下 Scale 都是 2/3。
	constexpr float kScale = 2.0f / 3.0f;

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

	// 横向拉伸:左边距 x、上边距 y、左右共内缩 inset、固定高 height。
	UiAnchor StretchRow(float x, float y, float inset, float height)
	{
		UiAnchor anchor;
		anchor.Min = { 0.0f, 0.0f };
		anchor.Max = { 1.0f, 0.0f };
		anchor.Pivot = { 0.0f, 0.0f };
		anchor.Offset = { x, y };
		anchor.Size = { -inset, height };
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

	UiDocument BaseDocument(std::vector<UiNode> roots)
	{
		UiDocument doc;
		doc.FormatVersion = kUiDocumentFormatVersion;
		doc.Screen = "HUD";
		doc.Design.Resolution = glm::vec2 { kDesignW, kDesignH };
		doc.Design.ScaleMode = UiScaleMode::ScaleWithScreenSize;
		doc.Design.Match = 0.5f;
		doc.Nodes = std::move(roots);
		return doc;
	}

	UiScreen BuildAndLayout(const UiDocument& doc)
	{
		UiScreen screen;
		std::string error;
		Check(screen.Build(doc, &error), ("screen build: " + error).c_str(), __LINE__);
		UiSurface surface;
		surface.PhysicalSize = glm::vec2 { kPhysicalW, kPhysicalH };
		surface.DpiScale = 1.0f;
		Check(screen.Layout(ComputeUiViewport(doc.Design, doc.SafeArea, surface)), "screen layout", __LINE__);
		return screen;
	}

	// 每帧开头宿主会 `BeginFrame`(命令清零 + 输入快照);绘制前必须已经这样开帧。
	void BeginContext(Wui::WuiContext& ctx)
	{
		Wui::WuiInputState input;
		input.ViewportSize = glm::vec2 { kPhysicalW, kPhysicalH };
		ctx.BeginFrame(input);
	}

	// 派工单要求的六件内置类型 + 各自的属性写法(键必须在该类型登记属性表内)。
	const char* const kBuiltinTypes[6] = { "Panel", "Label", "Button", "Image", "ProgressBar", "Toggle" };

	UiNode MakeBuiltinNode(const std::string& type)
	{
		UiNode node = MakeNode("only", type);
		if (type == "Panel")
		{
			node.Anchor = FullStretch();
			SetProp(node, "title", "@ui.paint-test.missing-key");
		}
		else if (type == "Label")
		{
			node.Anchor = PointAnchor(16.0f, 16.0f, 200.0f, 32.0f);
			SetProp(node, "text", "Health");
		}
		else if (type == "Button")
		{
			node.Anchor = PointAnchor(16.0f, 16.0f, 160.0f, 40.0f);
			SetProp(node, "label", "Close");
		}
		else if (type == "Image")
		{
			node.Anchor = PointAnchor(16.0f, 16.0f, 96.0f, 96.0f);
			SetProp(node, "textureId", "0");
		}
		else if (type == "ProgressBar")
		{
			node.Anchor = PointAnchor(16.0f, 16.0f, 400.0f, 24.0f);
			SetProp(node, "value", "0.5");
		}
		else if (type == "Toggle")
		{
			node.Anchor = PointAnchor(16.0f, 16.0f, 200.0f, 32.0f);
			SetProp(node, "label", "Enabled");
			SetProp(node, "value", "true");
		}
		return node;
	}

	// 六件类型齐全的一份文档(供无障碍断言)。
	UiDocument SampleDocument()
	{
		UiNode root = MakeNode("root", "Panel");
		root.Anchor = FullStretch();
		SetProp(root, "title", "@ui.paint-test.missing-key");

		UiNode title = MakeNode("title", "Label");
		title.Anchor = PointAnchor(32.0f, 32.0f, 400.0f, 32.0f);
		SetProp(title, "text", "Health");

		UiNode close = MakeNode("close", "Button");
		close.Anchor = PointAnchor(32.0f, 96.0f, 160.0f, 40.0f);
		SetProp(close, "label", "Close");

		UiNode icon = MakeNode("icon", "Image");
		icon.Anchor = PointAnchor(32.0f, 160.0f, 96.0f, 96.0f);
		SetProp(icon, "textureId", "0");

		UiNode hp = MakeNode("hp", "ProgressBar");
		hp.Anchor = StretchRow(32.0f, 288.0f, 64.0f, 24.0f);
		SetProp(hp, "value", "0.5");

		UiNode opt = MakeNode("opt", "Toggle");
		opt.Anchor = PointAnchor(32.0f, 336.0f, 200.0f, 32.0f);
		SetProp(opt, "label", "Enabled");
		SetProp(opt, "value", "true");

		root.Children.push_back(std::move(title));
		root.Children.push_back(std::move(close));
		root.Children.push_back(std::move(icon));
		root.Children.push_back(std::move(hp));
		root.Children.push_back(std::move(opt));
		return BaseDocument({ std::move(root) });
	}

	void TestBuiltinTypesPaintCommands()
	{
		for (const char* type : kBuiltinTypes)
		{
			const UiNodeTypeDesc* desc = UiNodeRegistry::Find(type);
			CHECK(desc != nullptr);
			CHECK(!desc->Role.empty());
			CHECK(desc->Paint != nullptr);
			const Wui::WuiComponentDesc* component = UiNodeRegistry::Component(type);
			CHECK(component != nullptr);
			CHECK(component->Id == desc->ComponentId);

			const UiDocument doc = BaseDocument({ MakeBuiltinNode(type) });
			const UiScreen screen = BuildAndLayout(doc);
			Wui::WuiContext ctx;
			BeginContext(ctx);

			const UiPaintResult result = UiPainter::Paint(ctx, screen);
			CHECK(result.Ok());
			CHECK(result.Errors.empty());
			CHECK(result.DrawnNodes == 1);
			CHECK(result.SkippedNodes == 0);
			CHECK(result.Commands > 0);
			CHECK(ctx.Commands().size() == result.Commands);
		}
	}

	void TestAliasesResolveToSameRegistryEntry()
	{
		// `UiNodeRegistry` 复用组件登记口径:规范名/组件 id/结构体名指向同一件。
		CHECK(UiNodeRegistry::Find("Button") == UiNodeRegistry::Find("button"));
		CHECK(UiNodeRegistry::Find("ProgressBar") == UiNodeRegistry::Find("progress"));
		CHECK(UiNodeRegistry::Find("Label") == UiNodeRegistry::Find("WuiLabel"));
		CHECK(UiNodeRegistry::Find("NoSuchType") == nullptr);
	}

	void TestUnknownTypeIsReadableErrorAndSkipped()
	{
		UiNode root = MakeNode("root", "Panel");
		root.Anchor = FullStretch();
		UiNode ghost = MakeNode("ghost", "TotallyUnknown");
		ghost.Anchor = PointAnchor(10.0f, 10.0f, 50.0f, 20.0f);
		root.Children.push_back(std::move(ghost));

		const UiDocument doc = BaseDocument({ std::move(root) });
		const UiScreen screen = BuildAndLayout(doc);
		CHECK(screen.Count() == 2);

		Wui::WuiContext ctx;
		BeginContext(ctx);
		const UiPaintResult result = UiPainter::Paint(ctx, screen);

		CHECK(!result.Ok());
		CHECK(result.Errors.size() == 1);
		CHECK(result.Errors[0].Type == "TotallyUnknown");
		CHECK(result.Errors[0].Path == "root.ghost");
		CHECK(result.Errors[0].Message.find("unknown UI node type 'TotallyUnknown'") != std::string::npos);
		CHECK(result.Errors[0].Message.find("root.ghost") != std::string::npos);
		CHECK(result.SkippedNodes == 1);
		CHECK(result.DrawnNodes == 1);      // 未知节点不影响同批其它节点
		CHECK(result.Commands > 0);
	}

	// ---- M54b:多行文本(显式 \n / 按宽折行 / 行距 / 对齐 / AutoSize 几何)----
	//
	// 这一组补的正是台账里"AutoSize 只有 TextField 一条实机证据"的缺口:
	// 多行文本的**高度**必须由 UiScreen(布局)与 UiPainter(绘制)算出同一个数 —— 两边都用
	// `Wui::WrapTextLines`,这里把"同一个数"钉死。
	// 度量用注入的假钩子(1 码点 = fontSize * 0.6),避免依赖字体文件。
	void TestMultilineTextLayoutAndPaint()
	{
		Wui::SetTextMeasureHook(nullptr, [](std::string_view text, float fontSize, Wui::WuiFontFamily) {
			std::size_t codepoints = 0;
			for (const char ch : text)
				if ((static_cast<unsigned char>(ch) & 0xC0u) != 0x80u)
					++codepoints;
			return static_cast<float>(codepoints) * fontSize * 0.6f;
		});

		// ① 显式 `\n` = 两行:命令数 2(每行一条 Text),行距 1.25 ⇒ 块高 = 2 × 1.25 × 字号。
		{
			UiNode node = MakeNode("two", "Label");
			node.Anchor = PointAnchor(10.0f, 10.0f, 400.0f, 200.0f);
			SetProp(node, "text", "A\nB");
			SetProp(node, "fontSize", "20");
			const UiScreen screen = BuildAndLayout(BaseDocument({ node }));
			Wui::WuiContext ctx;
			BeginContext(ctx);
			const UiPaintResult result = UiPainter::Paint(ctx, screen);
			CHECK(result.Ok());
			int textCommands = 0;
			for (const Wui::WuiDrawCommand& command : ctx.Commands())
				if (command.Kind == Wui::WuiDrawKind::Text)
					++textCommands;
			CHECK(textCommands == 2);                       // 两行 = 两条 Text 命令(单行时是 1)
		}

		// ② AutoSize + 显式 `\n`:高度 = 2 行 × 1.25 × 20 = 50(不是单行的 20)。
		{
			UiNode node = MakeNode("fit", "Label");
			node.Anchor = PointAnchor(10.0f, 10.0f, 400.0f, 200.0f);
			SetProp(node, "text", "A\nB");
			SetProp(node, "fontSize", "20");
			node.Layout.AutoSize = true;   // AutoSize 是**结构化字段**(Layout.AutoSize),不是 Props 里的文本键
			const UiScreen screen = BuildAndLayout(BaseDocument({ node }));
			CHECK(screen.Count() == 1);
			const UiNodeInstance& laid = screen.Nodes()[0];
			CHECK_NEAR(laid.Rect.H, 2.0f * 1.25f * 20.0f, 0.01f);
			// 宽 = 最长行("A" / "B" 各 1 码点)⇒ 1 × 20 × 0.6 = 12。
			CHECK_NEAR(laid.Rect.W, 12.0f, 0.01f);
		}

		// ③ AutoSize + `wrap`:宽度不够时折行,高度随行数增长(显式行长 10 码点);
		//    这里 `wrap=true` 且**父矩形宽**由 AutoSize 自己决定 ⇒ 用它当前的 Rect.W 折行。
		//    口径:wrap 时高度 ≥ 2 行(证明确实折了),且宽度不超过矩形宽。
		{
			UiNode node = MakeNode("wrap", "Label");
			node.Anchor = PointAnchor(10.0f, 10.0f, 60.0f, 200.0f);
			SetProp(node, "text", "ABCDEFGHIJ");
			SetProp(node, "fontSize", "20");
			SetProp(node, "wrap", "true");
			node.Layout.AutoSize = true;   // AutoSize 是**结构化字段**(Layout.AutoSize),不是 Props 里的文本键
			const UiScreen screen = BuildAndLayout(BaseDocument({ node }));
			const UiNodeInstance& laid = screen.Nodes()[0];
			CHECK(laid.Rect.W <= 60.0f + 0.01f);
			CHECK(laid.Rect.H >= 2.0f * 1.25f * 20.0f - 0.01f);
			CHECK(laid.Rect.H <= 10.0f * 1.25f * 20.0f + 0.01f);
		}

		// ④ 行距可覆盖:`lineHeight = 2` ⇒ AutoSize 高 = 2 × 2 × 20 = 80。
		{
			UiNode node = MakeNode("lh", "Label");
			node.Anchor = PointAnchor(10.0f, 10.0f, 400.0f, 200.0f);
			SetProp(node, "text", "A\nB");
			SetProp(node, "fontSize", "20");
			SetProp(node, "lineHeight", "2");
			node.Layout.AutoSize = true;   // AutoSize 是**结构化字段**(Layout.AutoSize),不是 Props 里的文本键
			const UiScreen screen = BuildAndLayout(BaseDocument({ node }));
			CHECK_NEAR(screen.Nodes()[0].Rect.H, 80.0f, 0.01f);
		}

		// ⑤ 对齐 = center:两行的绘制起点都要居中(行宽不同 ⇒ 起点不同,但中心重合)。
		{
			UiNode node = MakeNode("align", "Label");
			node.Anchor = PointAnchor(0.0f, 0.0f, 100.0f, 100.0f);
			SetProp(node, "text", "AA\nBBBB");
			SetProp(node, "fontSize", "10");
			SetProp(node, "align", "center");
			SetProp(node, "lineHeight", "1");
			const UiScreen screen = BuildAndLayout(BaseDocument({ node }));
			Wui::WuiContext ctx;
			BeginContext(ctx);
			CHECK(UiPainter::Paint(ctx, screen).Ok());
			std::vector<float> xs;
			for (const Wui::WuiDrawCommand& command : ctx.Commands())
				if (command.Kind == Wui::WuiDrawKind::Text)
					xs.push_back(command.Rect.X);
			CHECK(xs.size() == 2);
			// 注意:绘制命令的矩形是**物理**像素,而 `UiNodeInstance::Rect` 是设计单位 ——
			// 行宽按**物理**字号量(与 `PaintLabel` 一致),不要拿设计字号算(差一个 kScale)。
			const float physicalW = screen.Nodes()[0].Rect.W * kScale;
			const float physicalFont = 10.0f * kScale;
			const float lineA = 2.0f * physicalFont * 0.6f;      // "AA"
			const float lineB = 4.0f * physicalFont * 0.6f;      // "BBBB"
			CHECK_NEAR(xs[0] - screen.Nodes()[0].Rect.X * kScale, (physicalW - lineA) * 0.5f, 0.05f);
			CHECK_NEAR(xs[1] - screen.Nodes()[0].Rect.X * kScale, (physicalW - lineB) * 0.5f, 0.05f);
			CHECK_NEAR((xs[0] + lineA * 0.5f), (xs[1] + lineB * 0.5f), 0.05f);   // 两行中心重合
		}

		// ⑥ 负对照:同一个长文本**关掉** wrap(且没有显式 `\n`)= 单行一条命令,不折行。
		{
			UiNode node = MakeNode("nowrap", "Label");
			node.Anchor = PointAnchor(0.0f, 0.0f, 30.0f, 100.0f);
			SetProp(node, "text", "ABCDEFGHIJ");
			SetProp(node, "fontSize", "20");
			const UiScreen screen = BuildAndLayout(BaseDocument({ node }));
			Wui::WuiContext ctx;
			BeginContext(ctx);
			CHECK(UiPainter::Paint(ctx, screen).Ok());
			int textCommands = 0;
			for (const Wui::WuiDrawCommand& command : ctx.Commands())
				if (command.Kind == Wui::WuiDrawKind::Text)
					++textCommands;
			CHECK(textCommands == 1);      // 不折行 ⇒ 一条命令(与 ③ 的 ≥2 行形成对照)
		}

		Wui::ClearTextMeasureHook(nullptr);
	}

	void TestAccessibilityNodesRegistered()
	{
		Wui::WuiAccessibility& accessibility = Wui::WuiAccessibility::Get();
		accessibility.SetEnabled(true);
		accessibility.BeginFrame("main", glm::vec2 { kPhysicalW, kPhysicalH });

		const UiDocument doc = SampleDocument();
		const UiScreen screen = BuildAndLayout(doc);
		CHECK(screen.Count() == 6);

		Wui::WuiContext ctx;
		BeginContext(ctx);
		const UiPaintResult result = UiPainter::Paint(ctx, screen);

		CHECK(result.Ok());
		CHECK(result.Warnings.empty());     // 示例文档的属性全在登记属性表 ∪ ExtraProps 内
		CHECK(result.DrawnNodes == 6);
		CHECK(result.AccessNodes == 6);
		CHECK(accessibility.Nodes().size() == 6);

		const Wui::WuiAccessNode* root = accessibility.Find(Wui::HashId("root"));
		CHECK(root != nullptr);
		CHECK(root->Role == "group");
		CHECK(root->Kind == "box");          // 复用组件登记 id(Panel → box)
		CHECK(root->Path == "root");
		CHECK(root->Page == "HUD");
		CHECK(root->Layer == 0);
		CHECK(root->Label == "ui.paint-test.missing-key");   // 缺 key → 回退去掉 '@' 的字面量
		CHECK(root->Interactive == false);
		CHECK(root->Visible);

		const Wui::WuiAccessNode* hp = accessibility.Find(Wui::HashId("hp"));
		CHECK(hp != nullptr);
		CHECK(hp->Role == "progressbar");
		CHECK(hp->Kind == "progress");
		CHECK(hp->Path == "root.hp");
		CHECK(hp->Value == "0.500");
		CHECK(hp->Interactive == false);
		CHECK(hp->Visible);
		// 窗口坐标 = 物理坐标:设计 {32,288,1856,24} × 2/3。
		CHECK_RECT(hp->Rect, 32.0f * kScale, 288.0f * kScale, 1856.0f * kScale, 24.0f * kScale);

		const Wui::WuiAccessNode* close = accessibility.Find(Wui::HashId("close"));
		CHECK(close != nullptr);
		CHECK(close->Role == "button");
		CHECK(close->Kind == "button");
		CHECK(close->Label == "Close");
		CHECK(close->Actions == "click");
		CHECK(close->Interactive);
		CHECK(close->States.empty());

		const Wui::WuiAccessNode* opt = accessibility.Find(Wui::HashId("opt"));
		CHECK(opt != nullptr);
		CHECK(opt->Role == "checkbox");
		CHECK(opt->Value == "on");
		CHECK(opt->States == "checked");
		CHECK(opt->Interactive);

		const Wui::WuiAccessNode* title = accessibility.Find(Wui::HashId("title"));
		CHECK(title != nullptr);
		CHECK(title->Role == "text");
		CHECK(title->Label == "Health");

		const Wui::WuiAccessNode* icon = accessibility.Find(Wui::HashId("icon"));
		CHECK(icon != nullptr);
		CHECK(icon->Role == "img");
		CHECK(icon->Value.empty());          // textureId=0 = 空图槽位(仍画可见占位框)
		CHECK(icon->Rect.W > 0.0f);

		// 绘制坐标与命中坐标是同一映射:用 a11y 矩形中心反查命中,必须命中同一节点。
		const UiNodeInstance* hit = screen.HitTest(glm::vec2 { hp->Rect.X + hp->Rect.W * 0.5f,
			hp->Rect.Y + hp->Rect.H * 0.5f });
		CHECK(hit != nullptr);
		CHECK(hit->Id == "hp");

		accessibility.SetEnabled(false);
	}

	void TestAccessibilityOffRegistersNothing()
	{
		Wui::WuiAccessibility& accessibility = Wui::WuiAccessibility::Get();
		accessibility.SetEnabled(false);
		accessibility.Clear();

		const UiDocument doc = SampleDocument();
		const UiScreen screen = BuildAndLayout(doc);
		Wui::WuiContext ctx;
		BeginContext(ctx);
		const UiPaintResult result = UiPainter::Paint(ctx, screen);

		CHECK(result.Ok());
		CHECK(result.AccessNodes == 0);
		CHECK(accessibility.Nodes().empty());
		CHECK(result.Commands > 0);     // 控制通道关闭不影响绘制
	}

	void TestGodotGradeUiPolishDetails()
	{
		// 1) Panel: 柔和外投影 + 立体光泽
		{
			UiNode panel = MakeNode("card", "Panel");
			panel.Anchor = PointAnchor(20.0f, 20.0f, 300.0f, 180.0f);
			SetProp(panel, "shadowSize", "12");
			SetProp(panel, "bevel", "0.5");
			const UiScreen screen = BuildAndLayout(BaseDocument({ panel }));
			Wui::WuiContext ctx;
			BeginContext(ctx);
			const UiPaintResult res = UiPainter::Paint(ctx, screen);
			CHECK(res.Ok());
			CHECK(!ctx.Commands().empty());
			CHECK_NEAR(ctx.Commands()[0].ShadowSize, 12.0f * kScale, 0.01f);
			CHECK_NEAR(ctx.Commands()[0].BevelStrength, 0.5f, 0.01f);
		}

		// 2) Button: Hover / Pressed(1px 下沉位移) / Focused(焦点发光环 + a11y Focused)
		{
			UiNode btn = MakeNode("play_btn", "Button");
			btn.Anchor = PointAnchor(40.0f, 40.0f, 160.0f, 44.0f);
			SetProp(btn, "label", "Start");
			const UiScreen screen = BuildAndLayout(BaseDocument({ btn }));

			Wui::WuiContext ctxNormal;
			BeginContext(ctxNormal);
			CHECK(UiPainter::Paint(ctxNormal, screen).Ok());

			Wui::WuiContext ctxPressed;
			BeginContext(ctxPressed);
			UiPaintOptions pressOpts;
			pressOpts.HoveredNodeId = "play_btn";
			pressOpts.PressedNodeId = "play_btn";
			pressOpts.FocusedNodeId = "play_btn";
			CHECK(UiPainter::Paint(ctxPressed, screen, pressOpts).Ok());
			CHECK(!ctxPressed.OverlayCommands().empty()); // 焦点发光环进了 overlay

			float normalTextY = 0.0f;
			float pressedTextY = 0.0f;
			for (const auto& cmd : ctxNormal.Commands())
				if (cmd.Kind == Wui::WuiDrawKind::Text) normalTextY = cmd.Rect.Y;
			for (const auto& cmd : ctxPressed.Commands())
				if (cmd.Kind == Wui::WuiDrawKind::Text) pressedTextY = cmd.Rect.Y;
			CHECK_NEAR(pressedTextY - normalTextY, 1.0f * kScale, 0.01f);
		}

		// 3) Label: 文字阴影与外描边字段透传且不改变单行 Text 命令数
		{
			UiNode lbl = MakeNode("hud_score", "Label");
			lbl.Anchor = PointAnchor(10.0f, 10.0f, 200.0f, 30.0f);
			SetProp(lbl, "text", "SCORE 999");
			SetProp(lbl, "shadow", "true");
			SetProp(lbl, "outlineSize", "2");
			const UiScreen screen = BuildAndLayout(BaseDocument({ lbl }));
			Wui::WuiContext ctx;
			BeginContext(ctx);
			CHECK(UiPainter::Paint(ctx, screen).Ok());
			CHECK(ctx.Commands().size() == 1);
			CHECK(ctx.Commands()[0].TextShadowColor.A > 0.1f);
			CHECK_NEAR(ctx.Commands()[0].TextOutlineSize, 2.0f * kScale, 0.01f);
		}

		// 4) Checkbox: 勾选时用两段折线 Quad 画真实对勾 `✓`
		{
			UiNode cb = MakeNode("cb", "Checkbox");
			cb.Anchor = PointAnchor(10.0f, 10.0f, 160.0f, 28.0f);
			SetProp(cb, "checked", "true");
			SetProp(cb, "label", "VSync");
			const UiScreen screen = BuildAndLayout(BaseDocument({ cb }));
			Wui::WuiContext ctx;
			BeginContext(ctx);
			CHECK(UiPainter::Paint(ctx, screen).Ok());
			int quadCount = 0;
			for (const auto& cmd : ctx.Commands())
				if (cmd.Kind == Wui::WuiDrawKind::Quad) ++quadCount;
			CHECK(quadCount == 2);
		}

		// 5) Image: 9-Slice 九宫格参数透传
		{
			UiNode img = MakeNode("frame", "Image");
			img.Anchor = PointAnchor(0.0f, 0.0f, 200.0f, 100.0f);
			SetProp(img, "textureId", "1");
			SetProp(img, "sliceLeft", "12");
			SetProp(img, "sliceTop", "8");
			SetProp(img, "sliceRight", "12");
			SetProp(img, "sliceBottom", "8");
			const UiScreen screen = BuildAndLayout(BaseDocument({ img }));
			Wui::WuiContext ctx;
			BeginContext(ctx);
			CHECK(UiPainter::Paint(ctx, screen).Ok());
			CHECK(ctx.Commands().size() == 1);
			CHECK_NEAR(ctx.Commands()[0].NineSlice.x, 12.0f * kScale, 0.01f);
			CHECK_NEAR(ctx.Commands()[0].NineSlice.y, 8.0f * kScale, 0.01f);
		}
	}
}

int main()
{
	try
	{
		TestBuiltinTypesPaintCommands();
		TestAliasesResolveToSameRegistryEntry();
		TestUnknownTypeIsReadableErrorAndSkipped();
		TestAccessibilityNodesRegistered();
		TestAccessibilityOffRegistersNothing();
		TestMultilineTextLayoutAndPaint();
		TestGodotGradeUiPolishDetails();
	}
	catch (const std::exception& e)
	{
		std::fprintf(stderr, "World.UiPaint FAILED: %s\n", e.what());
		return 1;
	}
	std::printf("World.UiPaint OK\n");
	return 0;
}
