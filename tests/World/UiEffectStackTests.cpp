#include "World/Core/EngineHostMode.h"
#include "World/Core/Log.h"
#include "World/Renderer/ShaderUtils.h"
#include "World/Renderer/UiMaterialCompiler.h"
#include "World/UI/UiBinding.h"
#include "World/UI/UiEffectStack.h"
#include "World/UI/UiHost.h"
#include "World/UI/UiLuauDocument.h"
#include "World/UI/UiPainter.h"
#include "World/UI/UiTimeline.h"
#include "World/Utils/Paths.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <map>
#include <stdexcept>

namespace
{
	using namespace World;
	using namespace World::UI;
	using Kind = UiEffectKind;
	using Layer = UiEffectLayer;
	namespace fs = std::filesystem;
	const auto Assets = fs::absolute("templates/project-example/assets");
	const std::string TexturePath = "textures/cloth/garnet_border.wtex";
#define CHECK(expr) do { if (!(expr)) throw std::runtime_error(std::to_string(__LINE__) + " " #expr); } while (0)

	struct Scratch
	{
		fs::path Root = fs::temp_directory_path() / ("world-ui-fx-" + NewUiKey());
		fs::path OldAssets = Paths::AssetRoot();
		EngineHostMode OldMode = EngineEnvironment::GetHostMode();
		Scratch()
		{
			CHECK(fs::create_directory(Root));
			Paths::SetAssetRootOverride(Assets);
		}
		~Scratch()
		{
			Wui::ClearTextureResolveHook(this);
			EngineEnvironment::SetHostMode(OldMode);
			Paths::SetAssetRootOverride(OldAssets);
			std::error_code ec;
			fs::remove_all(Root, ec);
		}
	};

	UiNode& Button(UiDocument& page)
	{
		UiNode* button = nullptr;
		page.ForEachNode([&](UiNode& node, const std::string&) { if (node.Id == "heal_button") button = &node; });
		CHECK(button && button->Type == "Button" && !button->On.empty());
		return *button;
	}

	UiEffectStack Read(const UiNode& node)
	{
		UiEffectStack stack;
		std::string error;
		if (!ReadUiEffects(node, stack, &error)) throw std::runtime_error(error);
		return stack;
	}

	void RoundTrip(const Scratch& scratch, const UiDocument& initial, const UiDocument& edited)
	{
		for (bool luau : {false, true})
		{
			const auto file = scratch.Root / (luau ? "page.ui.luau" : "page.wui");
			const std::string prefix = "-- keep module logic\nlocal visible = true\n";
			const auto original = luau ? prefix + UiLuauDocument::Serialize(initial) : UiDocumentIO::Serialize(initial);
			std::string error, text;
			CHECK(UiDocumentIO::WriteSourceChecked(file, original, nullptr, &error) == UiWriteResult::Written);
			if (luau)
			{
				if (!UiLuauDocument::Rewrite(original, edited, text, &error)) throw std::runtime_error(error);
				CHECK(text.rfind(prefix, 0) == 0);
			}
			else text = UiDocumentIO::Serialize(edited);
			CHECK(UiDocumentIO::WriteSourceChecked(file, text, &original, &error) == UiWriteResult::Written);
			UiDocument loaded;
			CHECK(UiDocumentIO::LoadFile(file, loaded, &error) && UiDocumentsEquivalent(loaded, edited));
			auto& node = Button(loaded);
			auto stack = Read(node);
			CHECK(stack.size() == 6 && stack[2].Source == UiMaterialCompiler::Starter());
			const auto key = stack.front().Key;
			const auto target = UiEffectProperty(key, "strength");
			CHECK(node.Bind.back().Target == target);
			UiTimelineTrack track;
			track.Property = UiEffectProperty(key, "radius");
			track.Keys = { { 0, "8" }, { 200, "16" } };
			CHECK(WriteUiTimelineTrack(node, track, error));
			CHECK(WriteUiTransition(node, target, {}, error));
			std::swap(stack.front(), stack[3]);
			CHECK(WriteUiEffects(node, stack, &error));
			CHECK(Read(node)[3].Key == key && node.Bind.back().Target == target);
			CHECK(node.FindProp("timeline.Main." + track.Property) && node.FindProp("transition." + target));
			stack.erase(stack.begin() + 3);
			CHECK(WriteUiEffects(node, stack, &error));
			CHECK(!node.FindProp("timeline.Main." + track.Property) && !node.FindProp("transition." + target));
			CHECK(!node.FindProp(target) && std::none_of(node.Bind.begin(), node.Bind.end(),
				[&](const auto& b) { return b.Target == target; }));
			CHECK(WriteUiEffects(node, {}, &error));
			CHECK(UiDocumentsEquivalent(initial, loaded));
		}
	}

	void RejectInvalid(const UiDocument& source)
	{
		auto doc = source;
		auto& node = Button(doc);
		const auto stack = Read(node);
		std::string error;
		const auto reject = [&](const UiEffectStack& candidate)
		{
			CHECK(!WriteUiEffects(node, candidate, &error) && !error.empty());
			CHECK(UiDocumentsEquivalent(source, doc));
		};
		auto invalid = stack;
		invalid.front().Radius = std::numeric_limits<float>::quiet_NaN();
		reject(invalid);
		invalid = stack;
		invalid.front().Radius = 33;
		reject(invalid);
		invalid = stack;
		invalid.back().Texture = "../unpublished.wtex";
		reject(invalid);
		invalid.back().Texture = "ui/hud.wui";
		reject(invalid);
		invalid = stack;
		invalid[2].Texture = TexturePath;
		reject(invalid);
		invalid = stack;
		invalid[1].Source = stack[2].Source;
		reject(invalid);
		invalid = stack;
		invalid.push_back(stack.front());
		reject(invalid);
		invalid = stack;
		while (invalid.size() < 17) invalid.push_back(MakeUiEffect(Kind::Sweep));
		reject(invalid);
		auto unchanged = stack;
		for (const auto& binding : std::vector<UiBindingDecl>{
			{ UiEffectProperty(stack[0].Key, "strength"), "const:1.5" },
			{ UiEffectProperty(stack[1].Key, "tint"), "const:0.5" },
			{ UiEffectProperty(stack[2].Key, "angle"), "const:24" },
			{ UiEffectProperty(stack[5].Key, "texture"), "const:" + TexturePath } })
		{
			auto bad = node;
			bad.Bind.back() = binding;
			CHECK(!ReadUiEffects(bad, unchanged, &error) && error.find(binding.Target) != std::string::npos);
			CHECK(!WriteUiEffects(bad, stack, &error));
		}
		auto changed = node;
		const auto radius = UiEffectProperty(stack.front().Key, "radius");
		CHECK(WriteUiTransition(changed, radius, {}, error));
		invalid = stack;
		invalid.front().Kind = Kind::Grayscale;
		CHECK(!WriteUiEffects(changed, invalid, &error) && error.find(radius) != std::string::npos);
		CHECK(Read(changed).front().Kind == Kind::Frost);
		node.Props.push_back({UiEffectProperty(stack[2].Key, "input"), stack[2].Key});
		CHECK(!ReadUiEffects(node, unchanged, &error) && unchanged.front().Key == stack.front().Key);
		node.Props.pop_back();
		for (auto& p : node.Props) if (p.Name == "uiFx.version") p.Value = "2";
		CHECK(!ReadUiEffects(node, unchanged, &error) && !error.empty());
	}

	struct Rendered
	{
		std::map<Layer, UiEffectStack> Layers;
		bool HasText = false;
	};

	Rendered Paint(Wui::WuiContext& ctx, UiScreen& screen, const UiPaintOptions& options, bool expectSuccess)
	{
		Wui::WuiInputState input;
		input.ViewportSize = screen.Document().Design.Resolution * 1.5f;
		ctx.BeginFrame(input);
		const auto result = UiPainter::Paint(ctx, screen, options);
		if (!result.Ok()) throw std::runtime_error(result.Errors.front().Message);
		const auto warning = std::find_if(result.Warnings.begin(), result.Warnings.end(), [](const auto& item) {
			return item.Message.rfind("UI effect: ", 0) == 0 && item.Path.find("heal_button") != std::string::npos;
		});
		CHECK(expectSuccess == (warning == result.Warnings.end()));
		Rendered frame;
		int depth = 0;
		for (const auto& cmd : ctx.Commands())
		{
			if (cmd.Kind == Wui::WuiDrawKind::Text && !cmd.Text.empty()) frame.HasText = true;
			if (cmd.Kind == Wui::WuiDrawKind::EffectEnd) { CHECK(depth > 0); --depth; }
			if (cmd.Kind != Wui::WuiDrawKind::EffectBegin) continue;
			++depth;
			CHECK(cmd.Effects && !cmd.Effects->empty());
			const auto layer = cmd.Effects->front().Layer;
			for (const auto& pass : *cmd.Effects) CHECK(pass.Layer == layer && pass.Enabled);
			CHECK(frame.Layers.emplace(layer, *cmd.Effects).second);
		}
		CHECK(depth == 0 && frame.HasText);
		ctx.EndFrame();
		return frame;
	}

	void ExercisePaint(const UiDocument& before, UiDocument page, const std::string& invalidSource)
	{
		auto& node = Button(page);
		auto stack = Read(node);
		const auto viewport = ComputeUiViewport(page.Design, page.SafeArea, {page.Design.Resolution * 1.5f, 1});
		UiScreen baseline, screen;
		CHECK(baseline.Build(before) && baseline.Layout(viewport));
		const auto original = baseline.RectOf(node.Id);
		const auto physical = viewport.DesignRectToPhysical(original);
		const glm::vec2 center {physical.X + physical.W / 2, physical.Y + physical.H / 2};
		CHECK(baseline.HitTest(center) && baseline.HitTest(center)->Id == node.Id);
		const auto build = [&]
		{
			CHECK(screen.Build(page) && screen.Layout(viewport));
			const auto box = screen.RectOf(node.Id);
			CHECK(original.X == box.X && original.Y == box.Y && original.W == box.W && original.H == box.H);
			CHECK(screen.HitTest(center) && screen.HitTest(center)->Id == node.Id);
		};
		build();
		UiBindingTable bindings;
		bindings.Attach(screen);
		CHECK(bindings.Refresh({}) > 0);
		const auto target = node.Bind.back().Target;
		std::string value;
		CHECK(bindings.Value(node.Id, target, value) && value == "0.375");
		UiPropertyOverrideTable overrides;
		overrides.Set(node.Id, target, value);
		UiPaintOptions options;
		options.RegisterAccessibility = false;
		options.ReducedMotion = true;
		Wui::WuiContext ctx;
		CHECK(Paint(ctx, screen, options, true).Layers.at(Layer::Background).front().Strength == 0.375f);
		options.Overrides = &overrides;
		overrides.Set(node.Id, target, "0.5");
		CHECK(Paint(ctx, screen, options, true).Layers.at(Layer::Background).front().Strength == 0.5f);
		overrides.Set(node.Id, target, value);
		const auto frame = Paint(ctx, screen, options, true);
		CHECK(frame.Layers.size() == 4);
		const auto& background = frame.Layers.at(Layer::Background).front();
		CHECK(background.Strength == 0.375f && background.Frozen);
		CHECK(std::abs(background.Radius - stack.front().Radius * viewport.Scale) < 0.001f);
		CHECK(frame.Layers.at(Layer::Foreground).front().Speed == 0);
		CHECK(frame.Layers.at(Layer::Group).front().Kind == Kind::Grayscale);
		const auto& active = frame.Layers.at(Layer::Content);
		CHECK(active.size() == 3 && active[0].Kind == Kind::Tint && active[1].Program && active[2].TextureId == 73);

		stack[1].Strength = 0.1f;
		stack[2].Source = invalidSource;
		stack.back().Enabled = false;
		CHECK(WriteUiEffects(node, stack));
		build();
		const auto fallback = Paint(ctx, screen, options, false);
		const auto& previous = fallback.Layers.at(Layer::Content);
		CHECK(previous.size() == 3 && previous[0].Strength == active[0].Strength && previous[1].Program == active[1].Program);
		CHECK(previous[2].TextureId == active[2].TextureId && fallback.Layers.size() == frame.Layers.size());
		options.ReducedMotion = false;
		CHECK(Paint(ctx, screen, options, false).Layers.at(Layer::Foreground).front().Speed == stack[3].Speed);
		options.PageInstance = 1;
		CHECK(Paint(ctx, screen, options, false).Layers.empty());
		options.PageInstance = 0;
		stack[2].Source = UiMaterialCompiler::Starter();
		const auto plus = stack[2].Source.find("+ 0.5f * sin");
		CHECK(plus != std::string::npos);
		stack[2].Source[plus] = '-';
		std::swap(stack[1], stack[2]);
		CHECK(WriteUiEffects(node, stack));
		build();
		const auto recovered = Paint(ctx, screen, options, true);
		CHECK(recovered.Layers.at(Layer::Content).size() == 2);
		CHECK(recovered.Layers.at(Layer::Content)[0].Key == stack[1].Key);
		const auto changed = recovered.Layers.at(Layer::Content)[0].Program;
		CHECK(changed && changed->Key != active[1].Program->Key &&
			changed->Fragment.SpirV != active[1].Program->Fragment.SpirV);
		const auto calls = ShaderCompiler::ToolInvocationCount();
		CHECK(Paint(ctx, screen, options, true).Layers.at(Layer::Content)[0].Program == changed);
		CHECK(ShaderCompiler::ToolInvocationCount() == calls);
		CHECK(recovered.Layers.at(Layer::Content)[1].Strength == 0.1f);
		CHECK(recovered.Layers.at(Layer::Foreground).front().Speed != 0);
		overrides.Set(node.Id, target, "1.5");
		CHECK(Paint(ctx, screen, options, false).Layers.at(Layer::Background).front().Strength == 0.375f);
		overrides.Clear();
		stack.back().Enabled = true;
		stack.back().Texture = "textures/cloth/" + NewUiKey() + ".wtex";
		CHECK(WriteUiEffects(node, stack));
		build();
		CHECK(Paint(ctx, screen, options, false).Layers.at(Layer::Content).size() == 2);
		CHECK(WriteUiEffects(node, {}));
		build();
		CHECK(Paint(ctx, screen, options, true).Layers.empty());
		CHECK(WriteUiEffects(node, stack));
		build();
		CHECK(Paint(ctx, screen, options, false).Layers.empty());
	}

	void CheckHostFallback(UiDocument page)
	{
		auto& node = Button(page);
		const auto stack = Read(node);
		UiHost host;
		host.InitializeSimulation(Assets);
		CHECK(host.OpenDraft(page, "ui/hud.wui"));
		Wui::WuiContext ctx;
		const auto drawAndClick = [&](bool previous)
		{
			Wui::WuiInputState input;
			input.ViewportSize = page.Design.Resolution;
			ctx.BeginFrame(input);
			host.DrawFrame(ctx, input, 0.016f);
			bool found = false;
			for (const auto& cmd : ctx.Commands())
			{
				if (cmd.Kind != Wui::WuiDrawKind::EffectBegin || !cmd.Effects) continue;
				for (const auto& pass : *cmd.Effects)
					if (pass.Key == stack[1].Key && pass.Strength == stack[1].Strength) found = true;
			}
			CHECK(found == previous);
			ctx.EndFrame();
			const auto rect = host.Screen().Viewport().DesignRectToPhysical(host.Screen().RectOf(node.Id));
			Wui::WuiInputState press, release;
			press.MousePos = release.MousePos = {rect.X + rect.W / 2, rect.Y + rect.H / 2};
			press.MouseDown[0] = press.MouseClicked[0] = release.MouseReleased[0] = true;
			CHECK(host.RouteInput(press) && host.RouteInput(release));
			CHECK(host.Commands().Size() == 1 && host.Commands().Commands().front().Command == "duel.heal");
		};
		const auto parameter = UiEffectProperty(stack[1].Key, "strength");
		host.SetProperty(node.Id, parameter, "1.5");
		drawAndClick(false); // first paint, only the base control is available
		host.ClearScriptOverrides();
		drawAndClick(true);
		host.SetProperty(node.Id, parameter, "1.5");
		drawAndClick(true); // invalid replacement, previous complete stack
	}

	void CheckCompiler(const Scratch& scratch, UiDocument page, const std::string& invalid)
	{
		std::shared_ptr<const UiMaterialProgram> program;
		const auto starter = UiMaterialCompiler::Starter();
		std::string error;
		if (!UiMaterialCompiler::Compile(starter, program, &error)) throw std::runtime_error(error);
		CHECK(program && !program->Vertex.SpirV.empty() && !program->Fragment.SpirV.empty());
		const auto previous = program;
		CHECK(!UiMaterialCompiler::Compile(invalid, program, &error) && program == previous && !error.empty());
		CHECK(error.find("UiEffect.slang") != std::string::npos && error.find("missingColor") != std::string::npos);
		const auto beforeValidation = ShaderCompiler::ToolInvocationCount();
		CHECK(!UiMaterialCompiler::Compile("#include \"foreign.slang\"\n" + starter, program, &error) && program == previous);
		auto wrongType = starter;
		wrongType.replace(wrongType.find("float2 uv"), 6, "float");
		CHECK(!UiMaterialCompiler::Compile(wrongType, program, &error) && program == previous);
		CHECK(error.find("UiEffect.slang:1:") != std::string::npos && ShaderCompiler::ToolInvocationCount() == beforeValidation);
		const auto archive = scratch.Root / "assets";
		const auto source = page;
		auto stack = Read(Button(page));
		stack[2].Source = invalid;
		CHECK(WriteUiEffects(Button(page), stack));
		const auto failed = page;
		CHECK(!CookUiEffects(page, archive, &error) && UiDocumentsEquivalent(failed, page));
		page = source;
		if (!CookUiEffects(page, archive, &error)) throw std::runtime_error(error);
		const auto text = UiDocumentIO::Serialize(page);
		CHECK(text.find("float4 UiEffect") == std::string::npos && text.find(".source:") == std::string::npos);
		UiDocument reloaded;
		CHECK(UiDocumentIO::Parse(text, reloaded, &error) && UiDocumentsEquivalent(page, reloaded));
		const auto cooked = Read(Button(reloaded))[2];
		CHECK(cooked.Source.empty() && cooked.Artifact == UiMaterialCompiler::SourceKey(starter));
		for (const bool vk : {false, true})
			for (const auto stage : {"VSMain", "PSMain"})
				CHECK(fs::file_size(archive / ShaderCompiler::ArtifactLogicalPath("ui_fx_" + cooked.Artifact + ".slang", stage, vk)) > 20);
		Paths::SetAssetRootOverride(archive);
		const auto calls = ShaderCompiler::ToolInvocationCount();
		CHECK(UiMaterialCompiler::Load(cooked.Artifact, program, &error));
		CHECK(program->Key == previous->Key && program->Vertex.SpirV == previous->Vertex.SpirV &&
			program->Fragment.SpirV == previous->Fragment.SpirV);
		const auto installed = program;
		// Keep the entry and binding unchanged but change the sampled resource
		// dimension in the real cooked fragment. The UI only supplies a 2D view.
		const bool vk = program->Key.find(".vk.") != std::string::npos;
		const auto fragment = archive / ShaderCompiler::ArtifactLogicalPath("ui_fx_" + cooked.Artifact + ".slang", "PSMain", vk);
		const auto& bytes = installed->Fragment.SpirV;
		std::vector<uint32_t> words(bytes.size() / sizeof(uint32_t));
		std::memcpy(words.data(), bytes.data(), bytes.size());
		bool patched = false;
		for (size_t i = 5; i < words.size();)
		{
			const auto count = words[i] >> 16;
			CHECK(count && count <= words.size() - i);
			if ((words[i] & 0xffffu) == 25 && count >= 9 && words[i + 3] == 1)
			{
				words[i + 3] = 2;
				patched = true;
				break;
			}
			i += count;
		}
		CHECK(patched);
		const auto replaceFragment = [&](const void* data)
		{
			std::ofstream out(fragment, std::ios::binary | std::ios::trunc);
			out.write(static_cast<const char*>(data), static_cast<std::streamsize>(bytes.size()));
			out.close();
			CHECK(out);
		};
		replaceFragment(words.data());
		CHECK(!UiMaterialCompiler::Load(cooked.Artifact, program, &error) && program == installed);
		CHECK(error.find("Sampler2D") != std::string::npos);
		CHECK(WriteUiEffects(Button(reloaded), {cooked}));
		UiScreen screen;
		CHECK(screen.Build(reloaded) && screen.Layout(ComputeUiViewport(reloaded.Design, reloaded.SafeArea,
			{ reloaded.Design.Resolution * 1.5f, 1 })));
		UiPaintOptions options;
		options.RegisterAccessibility = false;
		Wui::WuiContext ctx;
		CHECK(Paint(ctx, screen, options, false).Layers.empty());
		replaceFragment(bytes.data());
		CHECK(Paint(ctx, screen, options, true).Layers.at(Layer::Content).front().Program->Key == installed->Key);
		// There is no package mount in this test. Packaged mode must reject
		// loose files, the warm installed snapshot and the compiler cache alike.
		EngineEnvironment::SetHostMode(EngineHostMode::Packaged);
		CHECK(Paint(ctx, screen, options, false).Layers.empty());
		CHECK(!UiMaterialCompiler::Load(cooked.Artifact, program, &error) && program == installed);
		CHECK(!UiMaterialCompiler::Compile(starter, program, &error) && program == installed);
		std::string untouched = cooked.Artifact;
		const auto forbidden = scratch.Root / "packaged-bake";
		CHECK(!UiMaterialCompiler::Bake(starter, forbidden, untouched, &error));
		CHECK(untouched == cooked.Artifact && !fs::exists(forbidden) && !error.empty());
		EngineEnvironment::SetHostMode(scratch.OldMode);
		for (const auto& module : fs::directory_iterator(archive / "shaders"))
		{
			CHECK(module.path().extension() == ".spv");
			std::ofstream(module.path(), std::ios::binary | std::ios::trunc) << "broken";
		}
		CHECK(!UiMaterialCompiler::Load(cooked.Artifact, program, &error) && program == installed);
		CHECK(ShaderCompiler::ToolInvocationCount() == calls);
	}

	void Run()
	{
		Scratch scratch;
		CHECK(fs::is_regular_file(Assets / TexturePath));
		Wui::SetTextureResolveHook(&scratch, [](std::string_view path) -> uint64_t {
			// Match the renderer returning a valid white fallback for missing
			// cloth images. Such a handle cannot prove the dependency exists.
			if (path == TexturePath) return 73;
			return path.rfind("textures/cloth/", 0) == 0 ? 74 : 0;
		});
		UiDocument hud;
		CHECK(UiDocumentIO::LoadFile(Assets / "ui/hud.wui", hud));
		auto page = hud;
		auto& node = Button(page);
		UiEffectStack stack { MakeUiEffect(Kind::Frost), MakeUiEffect(Kind::Tint), MakeUiEffect(Kind::Custom),
			MakeUiEffect(Kind::Sweep), MakeUiEffect(Kind::Grayscale), MakeUiEffect(Kind::Texture) };
		stack[0].Frozen = true;
		stack[4].Layer = Layer::Group;
		stack[5].Enabled = true;
		stack[5].Texture = TexturePath;
		node.Bind.push_back({UiEffectProperty(stack.front().Key, "strength"), "const:0.375"});
		CHECK(WriteUiEffects(node, stack));
		RoundTrip(scratch, hud, page);
		RejectInvalid(page);
		const std::string invalid = "float4 UiEffect(float4 c, float2 uv, float4 tint, float4 p)\n{\n return missingColor;\n}";
		ExercisePaint(hud, page, invalid);
		CheckHostFallback(page);
		CheckCompiler(scratch, page, invalid);
	}
}

int main()
{
	World::Log::Init();
	try { Run(); return 0; }
	catch (const std::exception& e)
	{
		std::fprintf(stderr, "World.UiEffectStack FAILED: %s\n", e.what());
		return 1;
	}
}
