#include "World/Core/Log.h"
#include "World/Core/Window.h"
#include "World/Renderer/Renderer.h"
#include "World/UI/UiScreen.h"
#include "World/UI/UiEffectStack.h"
#include "World/WUI/WuiRhiBackend.h"
#include "World/WUI/WuiJson.h"
#include "World/WUI/WuiWidgets.h"

#include <glm/gtc/packing.hpp>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <memory>
#include <stdexcept>

namespace World::Wui
{
	struct WuiTextLayoutProbe
	{
		static uint64_t Builds(const WuiRhiBackend& b) { return b.m_LayoutBuilds; }
		static uint64_t Hits(const WuiRhiBackend& b) { return b.m_LayoutHits; }
		static uint64_t Evictions(const WuiRhiBackend& b) { return b.m_LayoutEvictions; }
		static uint64_t Generation(const WuiRhiBackend& b) { return b.m_FontGeneration; }
		static uint32_t Bakes(const WuiRhiBackend& b, size_t face) { return b.m_Faces.at(face).Bakes; }
	};
}

namespace
{
	using namespace World;
	using namespace World::Wui;
	using namespace World::UI;

#define CHECK(expr) do { if (!(expr)) throw std::runtime_error(std::to_string(__LINE__) + ": " + #expr); } while (false)

	glm::vec4 ReadPixel(const Rhi::Handle<Rhi::Texture>& color, glm::vec2 at, bool gl,
		std::vector<float>* coverage = nullptr)
	{
		CHECK(color && color->GetDesc().Format == Rhi::Format::R16G16B16A16_SFLOAT);
		const auto size = color->GetDesc().Extent;
		const auto x = static_cast<uint32_t>(at.x), y = static_cast<uint32_t>(at.y);
		CHECK(x < size.Width && y < size.Height);
		auto device = Renderer::GetDevice();
		auto queue = device->CreateQueue("Wui.Readback");
		Rhi::BufferDesc desc;
		desc.Memory = Rhi::MemoryHint::HostVisible;
		desc.Usage = Rhi::BufferUsageTransferDst;
		// GL exposes RGBA16F as four floats through ToGLDataType. Vulkan
		// copies the native half floats, with the rows starting at the top.
		const uint64_t pitch = gl ? 16 : 8;
		desc.Size = uint64_t(size.Width) * size.Height * pitch;
		auto staging = device->CreateBuffer(desc);
		CHECK(staging && queue);
		queue->ExecuteImmediate([&](Rhi::CommandBuffer& cmd) { cmd.CopyTextureToBuffer(color, staging, 0); });
		queue->WaitIdle();
		auto* data = static_cast<const uint8_t*>(staging->Map());
		CHECK(data);
		if (coverage)
		{
			coverage->resize(size_t(size.Width) * size.Height);
			for (uint32_t row = 0; row < size.Height; ++row)
				for (uint32_t col = 0; col < size.Width; ++col)
				{
					const auto* pixel = data + (uint64_t(gl ? size.Height - 1 - row : row) * size.Width + col) * pitch;
					float alpha;
					if (gl) std::memcpy(&alpha, pixel + 12, 4);
					else
					{
						uint32_t pair;
						std::memcpy(&pair, pixel + 4, 4);
						alpha = glm::unpackHalf2x16(pair).y;
					}
					(*coverage)[size_t(row) * size.Width + col] = alpha;
				}
		}
		data += (uint64_t(gl ? size.Height - 1 - y : y) * size.Width + x) * pitch;
		glm::vec4 result;
		if (gl) std::memcpy(&result, data, 16);
		else
		{
			uint32_t halves[2];
			std::memcpy(halves, data, sizeof(halves));
			result = glm::vec4(glm::unpackHalf2x16(halves[0]), glm::unpackHalf2x16(halves[1]));
		}
		staging->Unmap();
		return result;
	}

	void CheckPixel(glm::vec4 value, glm::vec4 expected)
	{
		std::printf("RGBA %.4f %.4f %.4f %.4f\n", value.r, value.g, value.b, value.a);
		for (int i = 0; i < 4; ++i) CHECK(std::abs(value[i] - expected[i]) < 0.004f);
	}

	std::string PlayerName(const char* language)
	{
		std::ifstream stream(std::string("templates/project-example/assets/localization/") + language + "/player_ui.json",
			std::ios::binary);
		CHECK(stream);
		const std::string bytes { std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>() };
		std::string error;
		const auto catalog = JsonValue::Parse(bytes, &error);
		CHECK(catalog && catalog->Find("player.name"));
		return catalog->Find("player.name")->AsString();
	}

	struct TextEvidence
	{
		float Width;
		int Latin, Cjk, SelectionStart, SelectionEnd, Cursor;
	};

	std::vector<TextEvidence> ExerciseFonts(WuiRhiBackend& backend, PresentTarget* target,
		const UiScreen& screen, glm::vec2 size, bool gl)
	{
		using Probe = WuiTextLayoutProbe;
		const auto* label = screen.Find("hp_label");
		CHECK(label && label->Source && label->Source->FindProp("fontSize") && label->Source->FindProp("bold"));
		const float font = std::stof(label->Source->FindProp("fontSize")->Value);
		const bool bold = label->Source->FindProp("bold")->Value == "true";
		const auto english = PlayerName("en"), chinese = PlayerName("zh-CN");
		CHECK(english == "Wayfarer" && chinese == u8"行者" && bold);
		const auto text = english + chinese;
		const auto family = WuiFontFamily::Game;
		const auto originalScale = UiScale();
		std::vector<TextEvidence> evidence;
		// Page loading can lay out the HUD before a window has acquired its
		// fonts. Put the real label's last glyph across that fallback boundary.
		auto page = screen.Document();
		page.Design.ScaleMode = UiScaleMode::Responsive;
		const auto available = (MeasureTextWithHook(english + u8"行", font, family, bold)
			+ MeasureTextWithHook(text, font, family, bold)) * .5f;
		page.ForEachNode([&](UiNode& node, const std::string&) {
			if (node.Id != "hp_label") return;
			for (auto& prop : node.Props)
				if (prop.Name == "text") prop.Value = text;
			node.Props.push_back({ "wrap", "true" });
			node.Anchor.Size.x = available;
		});
		UiScreen preview;
		const auto viewport = ComputeUiViewport(page.Design, page.SafeArea, {page.Design.Resolution, 1});
		CHECK(preview.Build(page) && preview.Layout(viewport));
		CHECK(preview.Find("hp_label") && preview.Find("hp_label")->TextLines.size() == 2);
		CHECK(preview.Layout(viewport) && preview.LayoutChanges() == 0);
		const auto verifyReflow = [&](bool dirty) {
			CHECK(preview.Layout(viewport));
			CHECK((preview.LayoutChanges() != 0) == dirty);
			const auto& lines = preview.Find("hp_label")->TextLines;
			CHECK(lines.size() == 1 && lines[0] == text);
			CHECK(preview.Layout(viewport) && preview.LayoutChanges() == 0);
		};
		WuiContext ctx;
		ctx.SetWindowKey("hud");
		int overrideOwner = 0;
		SetTextMeasureHook(&overrideOwner, [](std::string_view, float, WuiFontFamily) { return -1.0f; });
		for (float scale : { 1.0f, 1.30f })
		{
			SetUiScale(scale);
			Renderer::BeginFrame();
			CHECK(Renderer::BeginFramePresent(target));
			WuiInputState input;
			CHECK(backend.BeginFrame(input));
			ctx.BeginFrame(input);
			const auto builds = Probe::Builds(backend);
			const float width = MeasureTextWithHook(text, font, family, bold);
			CHECK(width > 0 && Probe::Builds(backend) == builds + 1);
			CHECK(MeasureTextWithHook(text, font, family, bold) == width);
			CHECK(WrapTextLines(text, font, width, family, false, bold).size() == 1);
			const auto split = WrapTextLines(text, font, std::nextafter(width, 0.0f), family, false, bold);
			CHECK(split.size() == 2 && split[0] == english + u8"行" && split[1] == u8"者");
			CHECK(Probe::Builds(backend) == builds + 1);
			const auto latin = MeasureTextWithHook(english, font, family, bold);
			const auto first = MeasureTextWithHook(english + u8"行", font, family, bold);
			CHECK(first > latin && first < width);
			CHECK(WrapTextLines(english, font, latin, family, false, bold).size() == 1);
			CHECK(WrapTextLines(english, font, std::nextafter(latin, 0.0f), family, false, bold).size() == 2);
			CHECK(ctx.MeasureTextWidth("WW", font) > ctx.MeasureTextWidth("ii", font) * 2);
			const auto styled = Probe::Builds(backend);
			MeasureTextWithHook(text, font, family, false);
			MeasureTextWithHook(text, font + 1.0f, family, bold);
			MeasureTextWithHook(text, font, WuiFontFamily::Ui, bold);
			CHECK(Probe::Builds(backend) == styled + 3);

			if (scale == 1.0f)
			{
				const auto parentHits = Probe::Hits(backend);
				{
					WuiRhiBackend child;
					child.UseLocalInput(size);
					WuiContext other;
					other.SetWindowKey("float:hud");
					WuiInputState local;
					CHECK(child.BeginFrame(local));
					other.BeginFrame(local);
					CHECK(MeasureTextWithHook(text, font, family, bold) == width);
					CHECK(Probe::Builds(child) == 1 && Probe::Hits(backend) == parentHits);
					CHECK(ctx.MeasureTextWidth(text, font, family) > 0);
					CHECK(Probe::Hits(backend) == parentHits + 1 && Probe::Hits(child) == 0);
					other.EndFrame();
					// Close a floating host with an outstanding input frame.
				}
				CHECK(MeasureTextWithHook(text, font, family, bold) == width);
				CHECK(Probe::Hits(backend) == parentHits + 2);
			}

			CHECK(width < available);
			verifyReflow(true);

			// Click either side of the first CJK glyph's midpoint in the real
			// text field. The cursor returned to the renderer is a UTF-8 byte.
			const WuiRect field { 12, 12, size.x * .5f, 24 };
			auto value = text;
			const auto drawField = [&] {
				TextField(ctx, HashId("hud.player.name"), field, value, CurrentTheme());
				ctx.EndFrame();
				for (const auto& cmd : ctx.Commands())
					if (cmd.Kind == WuiDrawKind::Text && cmd.Text == value) return cmd;
				throw std::runtime_error("missing HUD field drawing");
			};
			const auto fieldCmd = drawField();
			const auto left = ctx.MeasureTextWidth(english, fieldCmd.FontSize);
			const auto right = ctx.MeasureTextWidth(english + u8"行", fieldCmd.FontSize);
			CHECK(right > left);
			const auto afterField = Probe::Builds(backend);
			for (float part : {0.25f, 0.75f})
			{
				WuiInputState click;
				click.ViewportSize = input.ViewportSize;
				click.MousePos = {fieldCmd.Rect.X + left + (right - left) * part, field.Y + field.H * .5f};
				click.MouseClicked[0] = click.MouseReleased[0] = true;
				ctx.BeginFrame(click);
				const auto edited = drawField();
				CHECK(edited.TextCursorByte == static_cast<int>(english.size() + (part < .5f ? 0 : 3)));
			}
			CHECK(Probe::Builds(backend) == afterField);

			const auto rect = screen.RectOf("hp_label");
			WuiDrawCommand glyphs { WuiDrawKind::Text, rect, {1,1,1,1}, 0, 1, text, font, bold };
			glyphs.Family = family;
			auto selection = glyphs;
			selection.Rect.Y += rect.H + font;
			selection.Color.A = 0;
			selection.TextSelStart = static_cast<int>(english.size());
			selection.TextSelEnd = static_cast<int>(english.size() + 3);
			auto caret = glyphs;
			caret.Rect.Y = selection.Rect.Y + rect.H + font;
			caret.TextCursorByte = selection.TextSelEnd;
			const auto beforeDraw = Probe::Hits(backend);
			backend.Render({glyphs, selection, caret}, {});
			CHECK(backend.Submitted() && Probe::Builds(backend) == afterField);
			CHECK(Probe::Hits(backend) == beforeDraw + 3);
			CHECK(Probe::Bakes(backend, 1) > 0 && Probe::Bakes(backend, 5) > 0);
			backend.EndFrame();
			CHECK(MeasureTextWithHook(text, font, family, bold) == -1.0f);
			Renderer::EndFramePresent(target);
			Renderer::EndFrame();
			Renderer::GetDevice()->WaitIdle();

			std::vector<float> pixels;
			ReadPixel(backend.CompositedTexture(), {0,0}, gl, &pixels);
			const int stride = static_cast<int>(size.x);
			const auto alpha = [&](int x, int y) { return pixels.at(size_t(y) * stride + x); };
			const int begin = static_cast<int>(rect.X * scale);
			const int end = static_cast<int>(std::ceil((rect.X + width) * scale));
			TextEvidence result {width, 0, 0, -1, -1, -1};
			for (int x = begin; x < end; ++x)
			{
				for (int y = int(rect.Y * scale); y < int((rect.Y + font) * scale); ++y)
					if (alpha(x, y) > .10f)
						++(x + .5f < (rect.X + latin) * scale ? result.Latin : result.Cjk);
				const float selectionAlpha = alpha(x, int((selection.Rect.Y + font * .5f) * scale));
				if (selectionAlpha > .1f)
				{
					CHECK(std::abs(selectionAlpha - .45f) < .004f);
					if (result.SelectionStart < 0) result.SelectionStart = x;
					result.SelectionEnd = x + 1;
				}
				bool fullColumn = true;
				for (int y = int(std::ceil(caret.Rect.Y * scale)); y < int((caret.Rect.Y + font) * scale); ++y)
					fullColumn &= alpha(x, y) > .99f;
				if (fullColumn && result.Cursor < 0) result.Cursor = x;
			}
			CHECK(result.Latin > 0 && result.Cjk > 0);
			CHECK(std::abs(result.SelectionStart - (rect.X + latin) * scale) <= 1.0f);
			CHECK(std::abs(result.SelectionEnd - (rect.X + first) * scale) <= 1.0f);
			CHECK(std::abs(result.Cursor - result.SelectionEnd) <= 1);
			std::printf("%s scale=%.2f width=%.4f ink=%d/%d selection=[%d,%d) cursor=%d drawHits=%llu builds=%llu\n",
				gl ? "GL" : "VK", scale, width, result.Latin, result.Cjk, result.SelectionStart, result.SelectionEnd,
				result.Cursor, static_cast<unsigned long long>(Probe::Hits(backend) - beforeDraw),
				static_cast<unsigned long long>(Probe::Builds(backend)));
			evidence.push_back(result);
		}
		ClearTextMeasureHook(&overrideOwner);
		const auto verifyMount = [&](bool expectBuild) {
			WuiInputState input;
			CHECK(backend.BeginFrame(input));
			ctx.BeginFrame(input);
			const auto before = Probe::Builds(backend);
			CHECK(MeasureTextWithHook(text, font, family, bold) == evidence.back().Width);
			CHECK(Probe::Builds(backend) == before + (expectBuild ? 1 : 0));
			verifyReflow(expectBuild);
			ctx.EndFrame();
			backend.EndFrame();
		};
		verifyMount(false);
		ctx.SetWindowKey("hud-remounted");
		verifyMount(true);
		const auto generation = Probe::Generation(backend);
		backend.ReleaseDeviceResources();
		verifyMount(true);
		CHECK(Probe::Generation(backend) == generation + 1);

		WuiInputState input;
		CHECK(backend.BeginFrame(input));
		ctx.BeginFrame(input);
		for (unsigned i = 0; i < 1100; ++i)
			MeasureTextWithHook(text + std::to_string(i), font, family, bold);
		CHECK(Probe::Evictions(backend) > 0);
		const auto before = Probe::Builds(backend);
		CHECK(MeasureTextWithHook(text, font, family, bold) == evidence.back().Width);
		CHECK(Probe::Builds(backend) == before + 1);
		const std::string oversized(100000, 'W');
		const auto measured = MeasureTextWithHook(oversized, font, family, bold);
		CHECK(MeasureTextWithHook(oversized, font, family, bold) == measured);
		CHECK(Probe::Builds(backend) == before + 3);
		CHECK(MeasureTextWithHook(text, font, family, bold) == evidence.back().Width);
		CHECK(Probe::Builds(backend) == before + 3);
		std::printf("Font generation=%llu cache hits=%llu builds=%llu evictions=%llu\n",
			static_cast<unsigned long long>(Probe::Generation(backend)), static_cast<unsigned long long>(Probe::Hits(backend)),
			static_cast<unsigned long long>(Probe::Builds(backend)), static_cast<unsigned long long>(Probe::Evictions(backend)));
		ctx.EndFrame();
		backend.EndFrame();
		SetUiScale(originalScale);
		return evidence;
	}

	std::vector<TextEvidence> Exercise(const char* name, Window& window, const UiDocument& page)
	{
		Renderer::Init(name);
		CHECK(Renderer::GetBackendName() == name);
		const bool gl = std::string(name) == "opengl";
		std::printf("Backend %s\n", name);
		const auto size = page.Design.Resolution * 0.5f;
		PresentTargetDesc desc { window.GetNativeWindow(), uint32_t(size.x), uint32_t(size.y), "Wui.Composition" };
		auto* target = Renderer::CreatePresentTarget(desc);
		CHECK(target);
		std::vector<TextEvidence> evidence;
		{
			WuiRhiBackend backend;
			backend.UseLocalInput(size);
			UiScreen screen;
			CHECK(screen.Build(page));
			const auto viewport = ComputeUiViewport(page.Design, page.SafeArea, { size, 1 });
			CHECK(screen.Layout(viewport));
			const auto box = viewport.DesignRectToPhysical(screen.RectOf("root"));
			CHECK(box.W > 0 && box.H > 0);
			const glm::vec2 at {box.X + box.W * .5f, box.Y + box.H * .5f};
			const WuiDrawCommand white { WuiDrawKind::Rect, box, {1,1,1,.5f} };
			const auto render = [&](const std::vector<WuiDrawCommand>& commands) {
				Renderer::BeginFrame();
				CHECK(Renderer::BeginFramePresent(target));
				WuiInputState input;
				CHECK(backend.BeginFrame(input));
				backend.Render(commands, {});
				backend.EndFrame();
				CHECK(backend.Submitted());
				Renderer::EndFramePresent(target);
				Renderer::EndFrame();
				Renderer::GetDevice()->WaitIdle();
				return ReadPixel(backend.CompositedTexture(), at, gl);
			};
			CheckPixel(render({white}), glm::vec4(.5f));
			CheckPixel(render({white, white}), glm::vec4(.75f));
			auto tint = MakeUiEffect(UiEffectKind::Tint);
			tint.Tint = {1,0,0,1};
			tint.Strength = 1;
			tint.Layer = UiEffectLayer::Group;
			WuiDrawCommand group { WuiDrawKind::EffectBegin, box };
			group.Text = page.DocumentKey + "/root";
			group.Effects = std::make_shared<UiEffectStack>(UiEffectStack{tint});
			const WuiDrawCommand end {WuiDrawKind::EffectEnd};
			CheckPixel(render({group, white, white, end}), {.75f,0,0,.75f});
			CheckPixel(ReadPixel(backend.CompositedTexture(), {1,1}, gl), glm::vec4(0));
			auto gray = white;
			gray.Color = {.5f,.5f,.5f,1};
			for (unsigned i = 0; i <= Renderer::FramesInFlight; ++i)
				CheckPixel(render({gray}), {.21404f,.21404f,.21404f,1});
			CHECK(backend.UploadedVertexBytes() == 0);
			auto frost = MakeUiEffect(UiEffectKind::Frost);
			frost.Layer = UiEffectLayer::Background;
			frost.Frozen = true;
			group.Effects = std::make_shared<UiEffectStack>(UiEffectStack{frost});
			CheckPixel(render({gray, group, end}), {.21404f,.21404f,.21404f,1});
			CheckPixel(render({white, group, end}), {.21404f,.21404f,.21404f,1});
			frost.Frozen = false;
			group.Effects = std::make_shared<UiEffectStack>(UiEffectStack{frost});
			CheckPixel(render({white, group, end}), glm::vec4(.5f));
			evidence = ExerciseFonts(backend, target, screen, size, gl);
		}
		Renderer::DestroyPresentTarget(target);
		Renderer::Shutdown();
		return evidence;
	}
}

int main()
{
	std::setvbuf(stdout, nullptr, _IONBF, 0);
	World::Log::Init();
	try
	{
		World::UI::UiDocument page;
		CHECK(World::UI::UiDocumentIO::LoadFile("templates/project-example/assets/ui/hud.wui", page));
		const auto size = page.Design.Resolution * .5f;
		std::unique_ptr<World::Window> window(World::Window::Create({"WUI composition", uint32_t(size.x), uint32_t(size.y)}));
		CHECK(window);
		window->SetVisible(false);
		const auto gl = Exercise("opengl", *window, page);
		const auto vk = Exercise("vulkan", *window, page);
		CHECK(gl.size() == 2 && gl.size() == vk.size());
		for (size_t i = 0; i < gl.size(); ++i)
		{
			CHECK(gl[i].Width == vk[i].Width);
			CHECK(std::abs(gl[i].SelectionStart - vk[i].SelectionStart) <= 1);
			CHECK(std::abs(gl[i].SelectionEnd - vk[i].SelectionEnd) <= 1);
			CHECK(std::abs(gl[i].Cursor - vk[i].Cursor) <= 1);
		}
		return 0;
	}
	catch (const std::exception& e)
	{
		std::fprintf(stderr, "World.UiCompositing FAILED: %s\n", e.what());
		return 1;
	}
}
