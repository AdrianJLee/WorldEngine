#include "World/Core/Log.h"
#include "World/Core/Window.h"
#include "World/Renderer/Renderer.h"
#include "World/UI/UiScreen.h"
#include "World/UI/UiEffectStack.h"
#include "World/WUI/WuiRhiBackend.h"
#include "World/WUI/WuiTextureRegistry.h"
#include "World/WUI/WuiJson.h"
#include "World/WUI/WuiWidgets.h"

#include <glm/gtc/packing.hpp>
#include <algorithm>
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
		static size_t AtlasBytes(const WuiRhiBackend& b, size_t face) { return b.m_Faces.at(face).Atlas.size(); }
		static size_t UploadedBytes(const WuiRhiBackend& b, size_t face)
		{
			const auto& font = b.m_Faces.at(face);
			return size_t(font.UploadedRows) * font.AtlasW * 4;
		}
		static void RequestAtlasReset(WuiRhiBackend& b, size_t face) { b.m_Faces.at(face).NeedsReset = true; }
		static size_t QuadBytes() { return 4 * sizeof(WuiRhiBackend::Vertex); }
		static std::vector<uint8_t> Geometry(const WuiRhiBackend& b)
		{
			const auto* first = reinterpret_cast<const uint8_t*>(b.m_Vertices.data());
			return {first, first + b.m_VertexCount * sizeof(WuiRhiBackend::Vertex)};
		}
		static float SweepTime(const WuiRhiBackend& b)
		{
			for (size_t i = 0; i < b.m_VertexCount; ++i)
				if (b.m_Vertices[i].Local.z == 4.f) return b.m_Vertices[i].Params.y;
			throw std::runtime_error("missing sweep pass");
		}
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

	std::string LocalizedText(const char* language, const char* file, const char* key)
	{
		std::ifstream stream(std::string("templates/project-example/assets/localization/") + language + "/" + file,
			std::ios::binary);
		CHECK(stream);
		const std::string bytes { std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>() };
		std::string error;
		const auto catalog = JsonValue::Parse(bytes, &error);
		CHECK(catalog && catalog->Find(key));
		return catalog->Find(key)->AsString();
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
		const auto english = LocalizedText("en", "player_ui.json", "player.name");
		const auto chinese = LocalizedText("zh-CN", "player_ui.json", "player.name");
		CHECK(english == "Wayfarer" && chinese == u8"行者" && bold);
		UiDocument inventory;
		CHECK(UiDocumentIO::LoadFile("templates/project-example/assets/ui/inventory.wui", inventory));
		const auto* title = inventory.FindNode("title_label");
		CHECK(title && title->FindProp("fontSize") && title->FindProp("bold") && title->FindProp("bold")->Value == "true");
		const float titleFont = std::stof(title->FindProp("fontSize")->Value);
		const auto titleText = LocalizedText("en", "inventory.json", "inventory.title");
		CHECK(titleFont != font && !titleText.empty());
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
			if (scale == 1.0f)
				for (size_t face : {1u, 5u})
					CHECK(Probe::UploadedBytes(backend, face) == Probe::AtlasBytes(backend, face));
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

			// Exercise the retained single-face path with a real localized HUD
			// label. Check the GPU coverage as well as the CPU staging bytes.
			const auto labelCoverage = [&](const WuiDrawCommand& labelCommand) {
				Renderer::BeginFrame();
				CHECK(Renderer::BeginFramePresent(target));
				WuiInputState local;
				CHECK(backend.BeginFrame(local));
				backend.Render({labelCommand}, {});
				backend.EndFrame();
				CHECK(backend.Submitted());
				Renderer::EndFramePresent(target);
				Renderer::EndFrame();
				Renderer::GetDevice()->WaitIdle();
				std::vector<float> coverage;
				ReadPixel(backend.CompositedTexture(), {0,0}, gl, &coverage);
				return coverage;
			};
			auto single = glyphs;
			single.Text = english;
			single.TextShadowColor = screen.GameTheme().ModalBackdrop;
			const auto original = labelCoverage(single);
			const auto geometry = Probe::Geometry(backend);
			CHECK(*std::max_element(original.begin(), original.end()) > .5f);
			CHECK(labelCoverage(single) == original && Probe::Geometry(backend) == geometry);
			auto moved = single;
			moved.Rect.X += screen.GameTheme().Pad;
			CHECK(labelCoverage(moved) != original);
			moved = single;
			moved.Text = chinese;
			CHECK(labelCoverage(moved) != original);
			CHECK(labelCoverage(single) == original && Probe::Geometry(backend) == geometry);
			// Rebuild the atlas in the real render pass while keeping the same
			// label, offsets and layout run. The cached UVs are no longer valid.
			const auto baked = Probe::Bakes(backend, 1);
			Probe::RequestAtlasReset(backend, 1);
			const auto rebuilt = labelCoverage(single);
			const auto fullBytes = Probe::AtlasBytes(backend, 1);
			CHECK(fullBytes > 0 && Probe::UploadedBytes(backend, 1) == fullBytes);
			CHECK(Probe::Bakes(backend, 1) > baked && rebuilt.size() == original.size());
			CHECK(std::equal(original.begin(), original.end(), rebuilt.begin(),
				[](float a, float b) { return std::abs(a - b) < .004f; }));
			CHECK(labelCoverage(single) == rebuilt);
			CHECK(Probe::UploadedBytes(backend, 1) == 0);

			// First inventory title after the HUD. The new size must be visible
			// immediately, without overwriting or baking the old label again.
			auto heading = single;
			heading.Text = titleText;
			heading.FontSize = titleFont;
			const auto beforeAppend = Probe::Bakes(backend, 1);
			const auto appended = labelCoverage(heading);
			const auto partialBytes = Probe::UploadedBytes(backend, 1);
			const auto afterAppend = Probe::Bakes(backend, 1);
			CHECK(afterAppend > beforeAppend && partialBytes > 0 && partialBytes < fullBytes / 2);
			CHECK(*std::max_element(appended.begin(), appended.end()) > .5f);
			CHECK(labelCoverage(single) == rebuilt && Probe::Bakes(backend, 1) == afterAppend);
			CHECK(Probe::UploadedBytes(backend, 1) == 0);
			CHECK(labelCoverage(heading) == appended && Probe::UploadedBytes(backend, 1) == 0);
			std::printf("%s scale=%.2f inventory atlas bytes=%zu full=%zu\n",
				gl ? "GL" : "VK", scale, partialBytes, fullBytes);

			// A full re-bake gives an independent pixel reference for the new
			// title, whose atlas coordinates have now changed.
			Probe::RequestAtlasReset(backend, 1);
			const auto reference = labelCoverage(heading);
			CHECK(Probe::UploadedBytes(backend, 1) == fullBytes && reference.size() == appended.size());
			CHECK(std::equal(reference.begin(), reference.end(), appended.begin(),
				[](float a, float b) { return std::abs(a - b) < .004f; }));
			if (scale == 1.0f)
			{
				const auto beforeRestore = Probe::Bakes(backend, 1);
				backend.ReleaseDeviceResources();
				CHECK(labelCoverage(heading) == reference);
				CHECK(Probe::Bakes(backend, 1) == beforeRestore && Probe::UploadedBytes(backend, 1) == fullBytes);
			}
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
			// Layout uses the physical render target. Commands use WUI logical
			// units, and the backend applies its DPI scale during projection.
			// Keep readback points in the original target's pixel space.
			const float scale = UiScale();
			CHECK(std::isfinite(scale) && scale > 0);
			const auto logical = [scale](const WuiRect& pixels) {
				return WuiRect {pixels.X / scale, pixels.Y / scale, pixels.W / scale, pixels.H / scale};
			};
			const auto center = [](const WuiRect& pixels) {
				return glm::vec2 {pixels.X + pixels.W * .5f, pixels.Y + pixels.H * .5f};
			};
			const auto rootPixels = viewport.DesignRectToPhysical(screen.RectOf("root"));
			const auto box = logical(rootPixels);
			CHECK(box.W > 0 && box.H > 0);
			const auto at = center(rootPixels);
			const WuiDrawCommand white { WuiDrawKind::Rect, box, {1,1,1,.5f} };
			uint32_t submittedSlot = 0;
			const auto render = [&](const std::vector<WuiDrawCommand>& commands,
				const std::vector<WuiDrawCommand>& overlay = {}) {
				Renderer::BeginFrame();
				CHECK(Renderer::BeginFramePresent(target));
				WuiInputState input;
				CHECK(backend.BeginFrame(input));
				CHECK(std::abs(input.ViewportSize.x * scale - size.x) < .001f &&
					std::abs(input.ViewportSize.y * scale - size.y) < .001f);
				submittedSlot = Renderer::FrameSlot();
				backend.Render(commands, overlay);
				backend.EndFrame();
				CHECK(backend.Submitted());
				Renderer::EndFramePresent(target);
				Renderer::EndFrame();
				Renderer::GetDevice()->WaitIdle();
				return ReadPixel(backend.CompositedTexture(), at, gl);
			};
			const auto checkAt = [&](const char* region, glm::vec2 position, glm::vec4 expected) {
				std::printf("%s %s slot=%u xy=(%.2f,%.2f) uploaded=%llu expected=(%.3f,%.3f,%.3f,%.3f) ",
					name, region, submittedSlot, position.x, position.y,
					static_cast<unsigned long long>(backend.UploadedVertexBytes()), expected.r, expected.g, expected.b, expected.a);
				CheckPixel(ReadPixel(backend.CompositedTexture(), position, gl), expected);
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
			for (unsigned i = 0; i <= Renderer::FramesInFlight; ++i)
				CheckPixel(render({group, white, white, end}), {.75f,0,0,.75f});
			// Tint has no clock input. A static stack must settle in every slot.
			CHECK(backend.UploadedVertexBytes() == 0);
			CheckPixel(ReadPixel(backend.CompositedTexture(), {1,1}, gl), glm::vec4(0));
			auto sweep = MakeUiEffect(UiEffectKind::Sweep);
			sweep.Layer = UiEffectLayer::Group;
			group.Effects = std::make_shared<UiEffectStack>(UiEffectStack{sweep});
			render({group, white, end});
			const auto initialTime = WuiTextLayoutProbe::SweepTime(backend);
			for (unsigned i = 0; i < Renderer::FramesInFlight; ++i)
				CHECK(std::abs(render({group, white, end}).a - .5f) < .004f);
			CHECK(WuiTextLayoutProbe::SweepTime(backend) != initialTime);
			CHECK(backend.UploadedVertexBytes() == WuiTextLayoutProbe::QuadBytes());
			auto gray = white;
			gray.Color = {.5f,.5f,.5f,1};
			for (unsigned i = 0; i <= Renderer::FramesInFlight; ++i)
				CheckPixel(render({gray}), {.21404f,.21404f,.21404f,1});
			CHECK(backend.UploadedVertexBytes() == 0);

			// Mutate the HUD root and combat overlay independently of the
			// navigation panel between them. Its AA contour and shadow occupy
			// many more vertices than the two changing quads.
			using Probe = WuiTextLayoutProbe;
			const auto navPixels = viewport.DesignRectToPhysical(screen.RectOf("navigation"));
			const auto combatPixels = viewport.DesignRectToPhysical(screen.RectOf("combat"));
			const auto nav = logical(navPixels);
			const auto combat = logical(combatPixels);
			CHECK(nav.W > 0 && nav.H > 0 && combat.W > 0 && combat.H > 0);
			const auto navAt = center(navPixels);
			const auto combatAt = center(combatPixels);
			std::printf("%s scale=%.3f target=%.0fx%.0f navigation pixels=(%.2f,%.2f,%.2f,%.2f) logical=(%.2f,%.2f,%.2f,%.2f)\n",
				name, scale, size.x, size.y, navPixels.X, navPixels.Y, navPixels.W, navPixels.H, nav.X, nav.Y, nav.W, nav.H);
			const auto& theme = screen.GameTheme();
			WuiDrawCommand panel {WuiDrawKind::Rect, nav, {1,1,1,1}, theme.Radius};
			panel.ShadowSize = theme.Pad;
			panel.ShadowColor = theme.ModalBackdrop;
			WuiDrawCommand border {WuiDrawKind::RectOutline, nav, theme.Border, theme.Radius};
			WuiDrawCommand overlay {WuiDrawKind::Rect, combat, white.Color};
			for (unsigned i = 0; i <= Renderer::FramesInFlight; ++i)
				CheckPixel(render({white, panel, border}, {overlay}), glm::vec4(.5f));
			CHECK(backend.UploadedVertexBytes() == 0);
			checkAt("warm navigation", navAt, glm::vec4(1));
			checkAt("warm combat", combatAt, glm::vec4(.5f));
			const auto warm = Probe::Geometry(backend);
			CHECK(warm.size() > 32 * Probe::QuadBytes());
			overlay.Color = {0,1,0,1};
			for (unsigned i = 0; i < Renderer::FramesInFlight; ++i)
			{
				CheckPixel(render({gray, panel, border}, {overlay}), {.21404f,.21404f,.21404f,1});
				CHECK(backend.UploadedVertexBytes() == 2 * Probe::QuadBytes());
				checkAt("sparse navigation", navAt, glm::vec4(1));
				checkAt("sparse combat", combatAt, {0,1,0,1});
			}
			std::printf("%s staged=%zu bytes, sparse upload=%llu bytes in each of %u frame slots\n", name,
				warm.size(), static_cast<unsigned long long>(backend.UploadedVertexBytes()), Renderer::FramesInFlight);
			auto changed = panel;
			changed.Color = {0,0,1,1};
			changed.ShadowOffset.x += theme.PadSmall;
			render({gray, changed, border}, {overlay});
			checkAt("changed navigation", navAt, {0,0,1,1});
			render({white, panel, border}, {{WuiDrawKind::Rect, combat, white.Color}});
			CHECK(Probe::Geometry(backend) == warm);
			// Shortening the preceding stream must not replay stale vertices at
			// the old offset, even across the main/overlay command boundary.
			render({panel}, {border});
			checkAt("shifted navigation", navAt, glm::vec4(1));
			render({white, panel}, {border, {WuiDrawKind::Rect, combat, white.Color}});
			CHECK(Probe::Geometry(backend) == warm);
			const WuiDrawCommand clip {WuiDrawKind::ClipPush, box}, pop {WuiDrawKind::ClipPop};
			CheckPixel(render({clip, clip, white, pop, panel, pop}, {overlay}), glm::vec4(.5f));
			checkAt("clipped navigation", navAt, glm::vec4(0));
			checkAt("unclipped combat", combatAt, {0,1,0,1});

			// Exceed the eight-upload limit. The merged tail must retain every
			// changed HUD stripe and the static geometry in between.
			constexpr int stripes = 10;
			std::vector<WuiDrawCommand> split;
			for (int i = 0; i < stripes; ++i)
			{
				auto bar = overlay;
				bar.Rect.X += i * combat.W / stripes;
				bar.Rect.W = combat.W / stripes;
				split.insert(split.end(), {panel, border, bar});
			}
			for (unsigned i = 0; i <= Renderer::FramesInFlight; ++i) render(split);
			CHECK(backend.UploadedVertexBytes() == 0);
			for (int i = 0; i < stripes; ++i) split[3*i + 2].Color = {1,0,0,1};
			for (unsigned slot = 0; slot < Renderer::FramesInFlight; ++slot)
			{
				render(split);
				CHECK(backend.UploadedVertexBytes() >= stripes * Probe::QuadBytes());
				checkAt("merged navigation", navAt, glm::vec4(1));
				for (int i = 0; i < stripes; ++i)
					checkAt("merged combat stripe",
						{combatPixels.X + (i + .5f) * combatPixels.W / stripes, combatAt.y}, {1,0,0,1});
			}

			// A registry update and an in-place write both change the sampled
			// pixels without changing any geometry or the logical image ID.
			Rhi::TextureDesc imageDesc;
			imageDesc.Extent = {1,1,1};
			imageDesc.SynchronousUpload = true;
			const auto red = Renderer::GetDevice()->CreateTexture(imageDesc);
			const auto green = Renderer::GetDevice()->CreateTexture(imageDesc);
			CHECK(red && green);
			const uint8_t redPixel[] = {255,0,0,255}, greenPixel[] = {0,255,0,255};
			red->SetData(redPixel, sizeof(redPixel));
			green->SetData(greenPixel, sizeof(greenPixel));
			auto& registry = WuiTextureRegistry::Get();
			WuiDrawCommand image {WuiDrawKind::Image, box};
			image.Image = registry.Register(red);
			CHECK(image.Image);
			for (unsigned i = 0; i <= Renderer::FramesInFlight; ++i)
				CheckPixel(render({image}), {1,0,0,1});
			CHECK(backend.UploadedVertexBytes() == 0);
			registry.Update(image.Image, green);
			CheckPixel(render({image}), {0,1,0,1});
			CHECK(backend.UploadedVertexBytes() == 0);
			green->SetData(redPixel, sizeof(redPixel));
			CheckPixel(render({image}), {1,0,0,1});
			CHECK(backend.UploadedVertexBytes() == 0);
			registry.Update(image.Image, {});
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
