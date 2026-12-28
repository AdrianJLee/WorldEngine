//
//
#include <cstdint>
#include "World/Core/KeyCodes.h"
#include "World/WUI/WuiAccessibility.h"
#include "World/WUI/WuiContext.h"
#include "World/WUI/WuiScriptedInput.h"
#include "World/WUI/WuiWidgets.h"
#include "World/WUI/Widgets/WuiModal.h"
#include "World/WUI/WuiWidget.h"

#include <cmath>
#include <cstddef>
#include <cstdio>
#include <stdexcept>
#include <string>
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

	bool Near(float a, float b, float tolerance = 0.001f)
	{
		return std::fabs(a - b) <= tolerance;
	}

	bool RectNear(const WuiRect& a, const WuiRect& b, float tolerance = 0.001f)
	{
		return Near(a.X, b.X, tolerance) && Near(a.Y, b.Y, tolerance)
			&& Near(a.W, b.W, tolerance) && Near(a.H, b.H, tolerance);
	}

	std::size_t CountKind(const std::vector<WuiDrawCommand>& commands, WuiDrawKind kind)
	{
		std::size_t count = 0;
		for (const WuiDrawCommand& command : commands)
			if (command.Kind == kind)
				++count;
		return count;
	}

	const WuiDrawCommand* FindCommand(const std::vector<WuiDrawCommand>& commands, WuiDrawKind kind,
		const WuiRect& rect, float tolerance = 0.001f)
	{
		for (const WuiDrawCommand& command : commands)
			if (command.Kind == kind && RectNear(command.Rect, rect, tolerance))
				return &command;
		return nullptr;
	}

	const WuiDrawCommand* FindText(const std::vector<WuiDrawCommand>& commands, const std::string& text)
	{
		for (const WuiDrawCommand& command : commands)
			if (command.Kind == WuiDrawKind::Text && command.Text == text)
				return &command;
		return nullptr;
	}

	struct NodeSnapshot
	{
		bool Found = false;
		WuiId Id = 0;
		std::string Window;
		std::string Kind;
		std::string Label;
		std::string Value;
		WuiRect Rect {};
		bool Enabled = false;
		bool Interactive = false;
		bool Visible = false;
	};

	NodeSnapshot Snapshot(WuiId id)
	{
		NodeSnapshot snapshot;
		const WuiAccessNode* node = WuiAccessibility::Get().Find(id);
		if (!node)
			return snapshot;
		snapshot.Found = true;
		snapshot.Id = node->Id;
		snapshot.Window = node->Window;
		snapshot.Kind = node->Kind;
		snapshot.Label = node->Label;
		snapshot.Value = node->Value;
		snapshot.Rect = node->Rect;
		snapshot.Enabled = node->Enabled;
		snapshot.Interactive = node->Interactive;
		snapshot.Visible = node->Visible;
		return snapshot;
	}

	constexpr const char* kTestWindow = "wui-modal-test";
	constexpr const char* kModalId = "modal.test";
	constexpr const char* kOkId = "modal.test.ok";
	constexpr const char* kCancelId = "modal.test.cancel";

	ModalFrameDesc MakeDesc()
	{
		ModalFrameDesc desc;
		desc.Id = HashId(kModalId);
		desc.Title = "Modal Title";
		desc.Size = glm::vec2(420.0f, 320.0f);
		return desc;
	}

	struct ModalFrameRun
	{
		bool Visible = false;
		bool EscapePressed = false;
		WuiRect Frame {};
		ModalResult Footer = ModalResult::None;
		std::size_t PlainCommands = 0;
		std::size_t OverlayCommands = 0;
		std::size_t OverlayRects = 0;
	};

	ModalFrameRun RunModalFrame(WuiContext& ctx, const WuiTheme& theme, const ModalFrameDesc& desc,
		const WuiInputState& input, bool confirmEnabled)
	{
		ModalFrameRun run;
		WuiAccessibility::Get().BeginFrame(kTestWindow, input.ViewportSize);
		ctx.BeginFrame(input);
		ctx.SetModal(desc.Id);
		run.Visible = BeginModalFrame(ctx, desc, &run.Frame, &run.EscapePressed, theme);
		if (run.Visible)
			run.Footer = ModalFooter(ctx, run.Frame, "OK", "Cancel",
				HashId(kOkId), HashId(kCancelId), confirmEnabled, theme);
		EndModalFrame(ctx);
		run.PlainCommands = ctx.Commands().size();
		run.OverlayCommands = ctx.OverlayCommands().size();
		run.OverlayRects = CountKind(ctx.OverlayCommands(), WuiDrawKind::Rect);
		ctx.EndFrame();
		return run;
	}

	WuiInputState ScriptedClick(const std::string& windowKey, glm::vec2 position, glm::vec2 viewport)
	{
		WuiInputState input;
		input.ViewportSize = viewport;
		WuiScriptedInput& scripted = WuiScriptedInput::Get();
		scripted.QueueClick(windowKey, position);
		scripted.Apply(windowKey, input);
		return input;
	}

	WuiInputState ScriptedRelease(const std::string& windowKey, glm::vec2 viewport)
	{
		WuiInputState input;
		input.ViewportSize = viewport;
		WuiScriptedInput::Get().Apply(windowKey, input);
		return input;
	}

	glm::vec2 Center(const WuiRect& rect)
	{
		return glm::vec2(rect.X + rect.W * 0.5f, rect.Y + rect.H * 0.5f);
	}
}

int main()
{
	try
	{
		const WuiId modalId = HashId(kModalId);
		const WuiTheme theme;
		const ModalFrameDesc desc = MakeDesc();

		WuiAccessibility::Get().SetEnabled(true);

		{
			WuiContext ctx;
			WuiAccessibility::Get().BeginFrame(kTestWindow);
			WuiInputState input;
			input.ViewportSize = glm::vec2(1280.0f, 720.0f);
			input.MousePos = glm::vec2(640.0f, 360.0f);
			ctx.BeginFrame(input);
			CHECK(ctx.Modal() != modalId);
			WuiRect frame { 1.0f, 2.0f, 3.0f, 4.0f };
			bool escapePressed = false;
			CHECK(!BeginModalFrame(ctx, desc, &frame, &escapePressed, theme));
			CHECK(ctx.Commands().empty());
			CHECK(ctx.OverlayCommands().empty());
			CHECK(ctx.Commands().empty() && !escapePressed);
			CHECK(Near(frame.X, 1.0f) && Near(frame.Y, 2.0f) && Near(frame.W, 3.0f) && Near(frame.H, 4.0f));
			EndModalFrame(ctx);
			CHECK(CountKind(ctx.Commands(), WuiDrawKind::Rect) == 0);
			ctx.EndFrame();
		}
		{
			WuiContext ctx;
			WuiInputState input;
			input.ViewportSize = glm::vec2(1280.0f, 720.0f);
			WuiAccessibility::Get().BeginFrame(kTestWindow, input.ViewportSize);
			ctx.BeginFrame(input);
			ctx.SetModal(modalId);
			ModalFrameDesc zero;
			WuiRect frame {};
			CHECK(!BeginModalFrame(ctx, zero, &frame, nullptr, theme));
			CHECK(ctx.Commands().empty() && ctx.OverlayCommands().empty());
			CHECK(Near(frame.W, 0.0f) && Near(frame.H, 0.0f));
			ctx.EndFrame();
		}

		{
			WuiContext ctx;
			WuiAccessibility::Get().BeginFrame(kTestWindow, glm::vec2(1000.0f, 800.0f));
			WuiInputState input;
			input.ViewportSize = glm::vec2(1280.0f, 720.0f);
			input.MousePos = glm::vec2(4.0f, 4.0f);
			ctx.BeginFrame(input);
			ctx.SetViewportSize(glm::vec2(1000.0f, 800.0f));
			CHECK(Near(ctx.ViewportSize().x, 1000.0f) && Near(ctx.ViewportSize().y, 800.0f));
			ctx.SetModal(modalId);

			WuiRect frame {};
			bool escapePressed = false;
			CHECK(BeginModalFrame(ctx, desc, &frame, &escapePressed, theme));
			CHECK(!escapePressed);
			CHECK(Near(frame.X, (1000.0f - desc.Size.x) * 0.5f, 0.5f));
			CHECK(Near(frame.Y, (800.0f - desc.Size.y) * 0.5f, 0.5f));
			CHECK(Near(frame.W, desc.Size.x, 0.5f) && Near(frame.H, desc.Size.y, 0.5f));

			const std::vector<WuiDrawCommand>& commands = ctx.OverlayCommands();
			CHECK(CountKind(commands, WuiDrawKind::Rect) >= 2);
			const WuiDrawCommand* mask = FindCommand(commands, WuiDrawKind::Rect, { 0.0f, 0.0f, 1000.0f, 800.0f });
			CHECK(mask != nullptr);
			CHECK(Near(mask->Color.R, 0.0f, 0.01f) && Near(mask->Color.G, 0.0f, 0.01f));
			CHECK(Near(mask->Color.B, 0.0f, 0.01f) && Near(mask->Color.A, 0.5f, 0.01f));
			CHECK(FindCommand(commands, WuiDrawKind::Rect, frame) != nullptr);
			CHECK(FindCommand(commands, WuiDrawKind::Rect,
				{ frame.X, frame.Y, frame.W, desc.TitleHeight }) != nullptr);
			CHECK(FindCommand(commands, WuiDrawKind::RectOutline, frame) != nullptr);
			const WuiDrawCommand* title = FindText(commands, desc.Title);
			CHECK(title != nullptr);
			CHECK(title->Rect.X >= frame.X && title->Rect.Y >= frame.Y);
			CHECK(title->Rect.Y < frame.Y + desc.TitleHeight);

			const NodeSnapshot titleNode = Snapshot(modalId);
			CHECK(titleNode.Found && titleNode.Id == modalId);
			CHECK(titleNode.Window == kTestWindow);
			CHECK(titleNode.Kind == "text" && titleNode.Label == desc.Title);
			CHECK(titleNode.Enabled && !titleNode.Interactive);
			CHECK(RectNear(titleNode.Rect, { frame.X, frame.Y, frame.W, desc.TitleHeight }));

			EndModalFrame(ctx);
			CHECK(CountKind(ctx.Commands(), WuiDrawKind::Rect) == 0);
			CHECK(ctx.OverlayCommands().size() == commands.size());
			ctx.EndFrame();
		}

		{
			WuiContext ctx;
			ModalFrameDesc odd = desc;
			odd.Size = glm::vec2(301.0f, 201.0f);
			WuiInputState input;
			input.ViewportSize = glm::vec2(801.0f, 601.0f);
			WuiAccessibility::Get().BeginFrame(kTestWindow, input.ViewportSize);
			ctx.BeginFrame(input);
			ctx.SetModal(modalId);
			WuiRect frame {};
			CHECK(BeginModalFrame(ctx, odd, &frame, nullptr, theme));
			CHECK(Near(frame.X, (801.0f - 301.0f) * 0.5f, 0.5f));
			CHECK(Near(frame.Y, (601.0f - 201.0f) * 0.5f, 0.5f));
			CHECK(FindCommand(ctx.OverlayCommands(), WuiDrawKind::Rect,
				{ 0.0f, 0.0f, 801.0f, 601.0f }) != nullptr);
			EndModalFrame(ctx);
			ctx.EndFrame();
		}

		{
			WuiContext ctx;
			WuiInputState input;
			input.ViewportSize = glm::vec2(1280.0f, 720.0f);
			WuiAccessibility::Get().BeginFrame(kTestWindow, input.ViewportSize);
			ctx.BeginFrame(input);
			ctx.SetModal(modalId);
			CHECK(BeginModalFrame(ctx, desc, nullptr, nullptr, theme));
			CHECK(!ctx.OverlayCommands().empty());
			EndModalFrame(ctx);
			ctx.EndFrame();
		}

		{
			WuiContext ctx;
			WuiInputState input;
			input.ViewportSize = glm::vec2(1280.0f, 720.0f);
			input.KeyDown = { World::KeyCodes::Escape };
			input.KeyPressed = { World::KeyCodes::Escape };
			WuiAccessibility::Get().BeginFrame(kTestWindow, input.ViewportSize);
			ctx.BeginFrame(input);
			ctx.SetModal(modalId);
			bool escapePressed = false;
			CHECK(BeginModalFrame(ctx, desc, nullptr, &escapePressed, theme));
			CHECK(escapePressed);
			EndModalFrame(ctx);
			ctx.EndFrame();
			input.KeyPressed.clear();
			input.KeyRepeated = input.KeyDown;
			ctx.BeginFrame(input);
			CHECK(BeginModalFrame(ctx, desc, nullptr, &escapePressed, theme));
			CHECK(!escapePressed);
			EndModalFrame(ctx);
			ctx.EndFrame();
		}
		{
			WuiContext ctx;
			WuiInputState input;
			input.ViewportSize = glm::vec2(1280.0f, 720.0f);
			input.KeyDown = { World::KeyCodes::Enter };
			WuiAccessibility::Get().BeginFrame(kTestWindow, input.ViewportSize);
			ctx.BeginFrame(input);
			ctx.SetModal(modalId);
			bool escapePressed = false;
			CHECK(BeginModalFrame(ctx, desc, nullptr, &escapePressed, theme));
			CHECK(!escapePressed);
			EndModalFrame(ctx);
			ctx.EndFrame();
		}

		{
			WuiContext ctx;
			const glm::vec2 viewport(1000.0f, 800.0f);

			WuiInputState idle;
			idle.ViewportSize = viewport;
			idle.MousePos = glm::vec2(4.0f, 4.0f);
			const ModalFrameRun first = RunModalFrame(ctx, theme, desc, idle, true);
			CHECK(first.Visible && first.Footer == ModalResult::None);
			CHECK(first.PlainCommands == 0 && first.OverlayRects >= 3);

			const NodeSnapshot confirm = Snapshot(HashId(kOkId));
			const NodeSnapshot cancel = Snapshot(HashId(kCancelId));
			CHECK(confirm.Found && cancel.Found);
			CHECK(confirm.Kind == "button" && confirm.Label == "OK");
			CHECK(cancel.Kind == "button" && cancel.Label == "Cancel");
			CHECK(confirm.Window == kTestWindow && confirm.Enabled && confirm.Interactive);
			CHECK(cancel.Window == kTestWindow && cancel.Enabled && cancel.Interactive);
			CHECK(confirm.Visible && cancel.Visible);
			CHECK(Near(confirm.Rect.H, ModalFooterHeight) && Near(cancel.Rect.H, ModalFooterHeight));
			CHECK(Near(confirm.Rect.Y + confirm.Rect.H, first.Frame.Y + first.Frame.H - ModalFooterPadding));
			CHECK(confirm.Rect.X >= first.Frame.X);
			CHECK(confirm.Rect.X + confirm.Rect.W <= first.Frame.X + first.Frame.W);
			CHECK(cancel.Rect.X >= confirm.Rect.X + confirm.Rect.W);
			CHECK(cancel.Rect.X + cancel.Rect.W <= first.Frame.X + first.Frame.W);
			CHECK(cancel.Rect.Y >= first.Frame.Y);
			CHECK(cancel.Rect.Y + cancel.Rect.H <= first.Frame.Y + first.Frame.H);

			const ModalFrameRun confirmPress = RunModalFrame(ctx, theme, desc,
				ScriptedClick(kTestWindow, Center(confirm.Rect), viewport), true);
			CHECK(confirmPress.Footer == ModalResult::None);
			const ModalFrameRun confirmRelease = RunModalFrame(ctx, theme, desc,
				ScriptedRelease(kTestWindow, viewport), true);
			CHECK(confirmRelease.Footer == ModalResult::Confirm);

			const ModalFrameRun cancelPress = RunModalFrame(ctx, theme, desc,
				ScriptedClick(kTestWindow, Center(cancel.Rect), viewport), true);
			CHECK(cancelPress.Footer == ModalResult::None);
			const ModalFrameRun cancelRelease = RunModalFrame(ctx, theme, desc,
				ScriptedRelease(kTestWindow, viewport), true);
			CHECK(cancelRelease.Footer == ModalResult::Cancel);
			CHECK(!WuiScriptedInput::Get().HasPending());
		}

		{
			WuiContext ctx;
			const glm::vec2 viewport(1000.0f, 800.0f);
			WuiInputState idle;
			idle.ViewportSize = viewport;
			const ModalFrameRun first = RunModalFrame(ctx, theme, desc, idle, false);
			CHECK(first.Visible && first.Footer == ModalResult::None);

			const NodeSnapshot confirm = Snapshot(HashId(kOkId));
			const NodeSnapshot cancel = Snapshot(HashId(kCancelId));
			CHECK(confirm.Found && !confirm.Enabled && !confirm.Interactive);
			CHECK(cancel.Found && cancel.Enabled && cancel.Interactive);

			const ModalFrameRun blocked = RunModalFrame(ctx, theme, desc,
				ScriptedClick(kTestWindow, Center(confirm.Rect), viewport), false);
			CHECK(blocked.Footer == ModalResult::None);
			const ModalFrameRun blockedRelease = RunModalFrame(ctx, theme, desc,
				ScriptedRelease(kTestWindow, viewport), false);
			CHECK(blockedRelease.Footer == ModalResult::None);

			const ModalFrameRun cancelPress = RunModalFrame(ctx, theme, desc,
				ScriptedClick(kTestWindow, Center(cancel.Rect), viewport), false);
			CHECK(cancelPress.Footer == ModalResult::None);
			const ModalFrameRun cancelRelease = RunModalFrame(ctx, theme, desc,
				ScriptedRelease(kTestWindow, viewport), false);
			CHECK(cancelRelease.Footer == ModalResult::Cancel);
			CHECK(!WuiScriptedInput::Get().HasPending());
		}

		{
			WuiContext ctx;
			ModalFrameDesc narrow = desc;
			narrow.Size = glm::vec2(200.0f, 160.0f);
			WuiInputState idle;
			idle.ViewportSize = glm::vec2(1000.0f, 800.0f);
			const ModalFrameRun run = RunModalFrame(ctx, theme, narrow, idle, true);
			CHECK(run.Visible && Near(run.Frame.W, 200.0f) && Near(run.Frame.H, 160.0f));
			const NodeSnapshot confirm = Snapshot(HashId(kOkId));
			const NodeSnapshot cancel = Snapshot(HashId(kCancelId));
			CHECK(confirm.Found && cancel.Found);
			CHECK(confirm.Rect.X >= run.Frame.X);
			CHECK(confirm.Rect.W >= 24.0f && cancel.Rect.W >= 24.0f);
			CHECK(cancel.Rect.X >= confirm.Rect.X + confirm.Rect.W);
			CHECK(cancel.Rect.X + cancel.Rect.W <= run.Frame.X + run.Frame.W);
		}

		{
			WuiContext ctx;
			WuiInputState input;
			input.ViewportSize = glm::vec2(1280.0f, 720.0f);
			input.MousePos = glm::vec2(120.0f, 110.0f);
			input.MouseDown[0] = true;
			input.MouseClicked[0] = true;
			WuiAccessibility::Get().BeginFrame(kTestWindow, input.ViewportSize);
			ctx.BeginFrame(input);

			const WuiRect panelUnit { 100.0f, 100.0f, 120.0f, 30.0f };
			const WuiRect cornerUnit { 1200.0f, 660.0f, 70.0f, 30.0f };
			CHECK(ctx.IsHovered(panelUnit));
			CHECK(!Button(ctx, HashId("modal.test.behind"), panelUnit, "Behind", theme));

			BeginModalInputBlock(ctx);
			CHECK(!ctx.IsHovered(panelUnit));
			CHECK(!Button(ctx, HashId("modal.test.behind"), panelUnit, "Behind", theme));
			ctx.Input().MousePos = glm::vec2(1230.0f, 670.0f);
			CHECK(!ctx.IsHovered(cornerUnit));
			CHECK(!Button(ctx, HashId("modal.test.corner"), cornerUnit, "Corner", theme));

			EndModalInputBlock(ctx);
			ctx.Input().MousePos = glm::vec2(120.0f, 110.0f);
			CHECK(ctx.IsHovered(panelUnit));
			CHECK(!Button(ctx, HashId("modal.test.behind"), panelUnit, "Behind", theme));

			BeginModalInputBlock(ctx);
			CHECK(!ctx.IsHovered(panelUnit));
			EndModalInputBlock(ctx);
			CHECK(ctx.IsHovered(panelUnit));

			ctx.PushHoverBlocker({ 0.0f, 0.0f, 10.0f, 10.0f });
			ctx.Input().MousePos = glm::vec2(5.0f, 5.0f);
			CHECK(!ctx.IsHovered({ 0.0f, 0.0f, 10.0f, 10.0f }));
			ctx.Input().MousePos = glm::vec2(120.0f, 110.0f);
			CHECK(ctx.IsHovered(panelUnit));
			ctx.ClearHoverBlockers();
			ctx.EndFrame();

			WuiAccessibility::Get().BeginFrame(kTestWindow, input.ViewportSize);
			ctx.BeginFrame(input);
			CHECK(ctx.IsHovered(panelUnit));
			ctx.EndFrame();
		}

		{
			WuiContext ctx;
			ModalFrameDesc longModal = desc;
			longModal.Size = glm::vec2(620.0f, 420.0f);
			const float contentW = longModal.Size.x - 32.0f;
			const std::string exampleDesc =
				"The standard skeleton plus 18 playable showcase and test levels covering 2D/3D rendering, "
				"physics, animation, audio, UI, enhanced input, AI/NavMesh, VFX, PCG, terrain, foliage, "
				"mesh LOD, and large-world streaming, along with sample materials, prefabs, scripts, and Slang shaders.";
			const std::string cjkHint =
				"内容来自所选模板(templates/project-<id>/**,逐文件复制);清单由引擎 writer 生成;引擎层 C++ 永远在 Engine/**,项目层 C++ 放在 src/**。";
			WuiInputState idle;
			idle.ViewportSize = glm::vec2(1280.0f, 720.0f);
			WuiAccessibility::Get().BeginFrame(kTestWindow, idle.ViewportSize);
			ctx.BeginFrame(idle);
			ctx.SetModal(longModal.Id);
			WuiRect frame {}; bool esc = false;
			CHECK(BeginModalFrame(ctx, longModal, &frame, &esc, theme));
			const float labelX = frame.X + 16.0f;
			const float descH = LabelWrapped(ctx, { labelX, frame.Y + 180.0f }, exampleDesc, contentW, theme.TextMuted, 12.0f, theme, 3.0f);
			const float measuredDescH = MeasureWrappedTextHeight(exampleDesc, contentW, 12.0f, 3.0f);
			CHECK(Near(descH, measuredDescH));
			CHECK(descH > 30.0f);
			const float hintH = LabelWrapped(ctx, { labelX, frame.Y + 260.0f }, cjkHint, contentW, theme.TextMuted, 12.0f, theme, 3.0f);
			CHECK(hintH >= 15.0f);
			for (const WuiDrawCommand& cmd : ctx.Commands())
			{
				if (cmd.Kind == WuiDrawKind::Text && cmd.FontSize <= 12.1f && cmd.Rect.Y >= frame.Y + 175.0f)
				{
					const float w = ctx.MeasureTextWidth(cmd.Text, cmd.FontSize, cmd.Family);
					CHECK(cmd.Rect.X >= frame.X + 16.0f - 0.1f);
					CHECK(cmd.Rect.X + w <= frame.X + frame.W - 16.0f + 1.0f);
				}
			}
			EndModalFrame(ctx);
			ctx.EndFrame();
		}

		{
			WuiContext ctx;
			WuiInputState idle;
			idle.ViewportSize = glm::vec2(1280.0f, 720.0f);
			ctx.BeginFrame(idle);
			ProgressBar(ctx, { 40.0f, 40.0f, 200.0f, 12.0f }, 0.60f, theme, 4.0f);
			const size_t afterBar = ctx.Commands().size();
			CHECK(afterBar >= 2u);
			LoadingSpinner(ctx, { 40.0f, 60.0f, 24.0f, 24.0f }, theme, 5.5f, 2.5f, false, 0.25f);
			const size_t afterSpinA = ctx.Commands().size();
			CHECK(afterSpinA > afterBar);
			const auto firstHeadVerts = ctx.Commands().back().Vertices;
			LoadingSpinner(ctx, { 40.0f, 60.0f, 24.0f, 24.0f }, theme, 5.5f, 2.5f, false, 1.85f);
			const auto secondHeadVerts = ctx.Commands().back().Vertices;
			CHECK(glm::distance(firstHeadVerts[0], secondHeadVerts[0]) > 0.5f);
			ctx.EndFrame();
		}

		WuiAccessibility::Get().SetEnabled(false);
		WuiAccessibility::Get().Clear();

		std::printf("World.WuiModal: all checks passed\n");
		return 0;
	}
	catch (const std::exception& error)
	{
		std::fprintf(stderr, "World.WuiModal: FAILED: %s\n", error.what());
		return 1;
	}
}
