#include "World/UI/UiPainter.h"
#include "World/UI/UiHost.h"
#include "World/Core/Log.h"
#include "World/UI/UiResources.h"
#include "World/UI/UiLuauDocument.h"
#include "World/Renderer/TextureAtlas.h"
#include "World/Core/Vfs/PackageProvider.h"
#include "World/Utils/Paths.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace
{
	using namespace World;
	using namespace World::UI;
	namespace fs = std::filesystem;
#define REQUIRE(test) do { if (!(test)) throw std::runtime_error(std::to_string(__LINE__) + " " #test); } while (0)
	const fs::path source = fs::absolute("templates/project-example/assets/ui");
	UiDocument Read(const char* name)
	{
		std::string error;
		UiDocument doc;
		if (!UiDocumentIO::LoadFile(source / name, doc, &error)) throw std::runtime_error(error);
		return doc;
	}

	void CheckSources()
	{
		const auto asset = Read("showcase_actions.wui");
		const auto script = Read("showcase_actions.ui.luau");
		const auto& a = asset.Nodes.at(0);
		const auto& b = script.Nodes.at(0);
		REQUIRE(a.Id == b.Id && a.On.at(0).Command == b.On.at(0).Command);
		REQUIRE(asset.DocumentKey != script.DocumentKey && a.NodeKey != b.NodeKey);
		for (const auto size : { glm::vec2(1280,720), glm::vec2(1920,1080), glm::vec2(1920,1200), glm::vec2(2560,1080) })
			for (const float dpi : {1.0f, 1.25f, 1.5f})
			{
				UiScreen first, second;
				REQUIRE(first.Build(asset) && second.Build(script));
				auto v = ComputeUiViewport(asset.Design, asset.SafeArea, { size, dpi });
				v.PhysicalOrigin = { 32, 56 };
				REQUIRE(first.Layout(v) && second.Layout(v));
				const auto r = v.DesignRectToPhysical(first.RectOf(a.Id));
				const auto other = v.DesignRectToPhysical(second.RectOf(b.Id));
				REQUIRE(r.X == other.X && r.Y == other.Y && r.W == other.W && r.H == other.H);
				REQUIRE(first.HitTest({r.X + 0.5f, r.Y + r.H/2}));
				REQUIRE(!first.HitTest({r.X - 0.5f, r.Y + r.H/2}));
				REQUIRE(!first.HitTest({r.X + r.W + 0.5f, r.Y + r.H/2}));
				Wui::WuiContext ctx;
				Wui::WuiInputState input;
				input.ViewportSize = size;
				ctx.BeginFrame(input);
				UiPaintOptions options;
				options.RegisterAccessibility = false;
				REQUIRE(UiPainter::Paint(ctx, first, options).Ok());
				const auto& painted = ctx.Commands().at(0).Rect;
				REQUIRE(painted.X == r.X && painted.Y == r.Y && painted.W == r.W && painted.H == r.H);
				ctx.EndFrame();
			}
	}

	void CheckThemeAndMotion()
	{
		auto doc = Read("main_menu.wui");
		const auto* node = doc.FindNode("continue_button");
		REQUIRE(node);
		UiMotionState motion;
		for (const auto* name : {"Ember", "Orbit", "Plain", "Pop"})
		{
			doc.Theme = name;
			UiScreen screen;
			REQUIRE(screen.Build(doc) && screen.ThemeDiagnostic().empty());
			const auto& theme = screen.GameTheme();
			const auto* instance = screen.Find(node->Id);
			REQUIRE(instance && instance->Source->FindProp("skin"));
			const auto path = instance->Source->FindProp("skin")->Value;
			const auto atlas = TextureAtlas::LoadFromFile(path);
			REQUIRE(atlas && atlas->FindSubTexture("button") && atlas->FindSubTexture("heart"));
			REQUIRE(atlas->FindSubTexture("button")->Border.x > 0);
			REQUIRE(atlas->FindSubTexture("button")->Border.x != atlas->FindSubTexture("button")->Border.z);
			REQUIRE(fs::exists(Paths::EngineContentRoot() / atlas->GetTexturePath().substr(7)));
			const float seconds = theme.AnimFastMs * 0.001f;
			const auto sample = [&](float target, float duration) {
				return motion.Sample(node->NodeKey, "background.r", target, duration, kUiCurveEaseInOut);
			};
			motion.Reset();
			const auto normal = theme.ButtonBg.R, hover = theme.ButtonHover.R;
			REQUIRE(normal != hover && sample(normal, theme.AnimFastMs) == normal);
			REQUIRE(sample(hover, theme.AnimFastMs) == normal);
			motion.Advance(seconds * 0.5f);
			const auto mid = sample(hover, theme.AnimFastMs);
			REQUIRE(mid > std::min(normal, hover) && mid < std::max(normal, hover));
			REQUIRE(sample(normal, theme.AnimFastMs) == mid);
			motion.Advance(seconds + 0.001f);
			REQUIRE(std::abs(sample(normal, theme.AnimFastMs) - normal) < 1e-5f);
			REQUIRE(sample(hover, 0) == hover);
		}
	}

	void CheckPageFade()
	{
		UiHost host;
		host.Initialize(source.parent_path());
		REQUIRE(host.OpenDocument(source / "hud.wui"));
		Wui::WuiContext ctx;
		Wui::WuiInputState input;
		input.ViewportSize = host.Screen().Document().Design.Resolution;
		const auto draw = [&](float dt) {
			ctx.BeginFrame(input);
			host.DrawFrame(ctx, input, dt);
			float alpha = -1;
			for (const auto& command : ctx.Commands())
				if (command.Kind == Wui::WuiDrawKind::Text && command.Text == "100 / 100")
					alpha = std::max(alpha, command.Color.A);
			ctx.EndFrame();
			return alpha;
		};
		const auto full = draw(0);
		REQUIRE(full > 0);
		const auto old = host.PageInstance(host.Screen());
		const auto button = host.Screen().Viewport().DesignRectToPhysical(host.Screen().RectOf("attack_button"));
		input.MousePos = {button.X + button.W / 2, button.Y + button.H / 2};
		input.MouseDown[0] = input.MouseClicked[0] = true;
		REQUIRE(host.RouteInput(input) && host.Commands().Empty());
		REQUIRE(host.OpenDocument(source / "main_menu.wui"));
		REQUIRE(!host.FindPage(old));
		const float half = host.Screen().GameTheme().AnimFastMs * 0.0005f;
		REQUIRE(half > 0 && draw(0) == full);
		input.MouseDown[0] = input.MouseClicked[0] = false;
		input.MouseReleased[0] = true;
		host.RouteInput(input);
		REQUIRE(host.Commands().Empty());
		const auto fading = draw(half);
		REQUIRE(fading > 0 && fading < full);
		REQUIRE(draw(half + 0.001f) == -1);
		REQUIRE(host.OpenDocument(source / "hud.wui"));
		host.SetReducedMotion(true);
		REQUIRE(draw(0) == full);
		REQUIRE(host.OpenDocument(source / "main_menu.wui") && draw(0) == -1);
		host.Shutdown();
	}

	void CheckPack()
	{
		struct Output
		{
			fs::path Root = fs::temp_directory_path() / ("game-ui-" + NewUiKey());
			~Output() { std::error_code ignored; fs::remove_all(Root, ignored); }
		} out;
		const auto cooked = out.Root / "cooked";
		StageUiResources(cooked);
		fs::create_directories(cooked / "ui");
		fs::copy_file(source / "main_menu.wui", cooked / "ui/main_menu.wui");
		std::error_code ec;
		const auto pak = out.Root / "menu.wpak";
		REQUIRE(Vfs::PackageProvider::BuildFromDirectory(cooked, pak, ec));
		fs::remove_all(cooked);
		auto archive = Vfs::PackageProvider::Open(pak, ec);
		REQUIRE(archive);
		std::vector<uint8_t> bytes;
		for (auto* path : {"engine/ui/fonts/CjkRegular.ttf", "engine/ui/fonts/CjkBold.ttf", "engine/ui/fonts/UiBold.ttf",
			"engine/ui/themes/Ember.wuitheme", "engine/ui/themes/Ember.watlas", "engine/ui/themes/Ember.wtex",
			"ui/main_menu.wui"})
			REQUIRE(archive->Open(path, bytes, ec) && !bytes.empty());
		UiDocument check;
		REQUIRE(UiDocumentIO::Parse(std::string(bytes.begin(), bytes.end()), check));
		REQUIRE(UiDocumentsEquivalent(check, Read("main_menu.wui")));
	}
}

int main()
{
	try
	{
		World::Log::Init();
		CheckSources();
		CheckPageFade();
		CheckThemeAndMotion();
		CheckPack();
		std::cout << "Matched both sources at 12 sizes/scales, 4 skins, motion reversal and package-only reads.\n";
		return 0;
	}
	catch (const std::exception& e) { std::cerr << e.what() << std::endl; return 1; }
}
