// Real template documents and InputAndUiShowcase. No window or graphics device required.
#include "World/Core/Input.h"
#include "World/Core/KeyCodes.h"
#include "World/Core/Log.h"
#include "World/Core/Sha256.h"
#include "World/Core/Timestep.h"
#include "World/Core/WorldContext.h"
#include "World/Gameplay/Framework/EventBus.h"
#include "World/Gameplay/Runtime/GameHost.h"
#include "World/Level/Authoring/LevelPackage.h"
#include "World/Renderer/Camera.h"
#include "World/Renderer/TextureAtlas.h"
#include "World/Renderer/Texture/TextureImportSettings.h"
#include "World/Scene/Components.h"
#include "World/Scene/Entity.h"
#include "World/Scene/Scene.h"
#include "World/Script/Runtime/ScriptComponentRegistry.h"
#include "World/Script/Runtime/ScriptEngine.h"
#include "World/UI/UiCommandRouter.h"
#include "World/UI/UiHost.h"
#include "World/UI/UiThemePackages.h"
#include "World/UI/UiThemeResolver.h"
#include "World/Utils/Paths.h"

#include <yaml-cpp/yaml.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <set>
#include <stdexcept>
#include <string>
#include <unordered_set>

namespace
{
	using namespace World;
	using namespace World::UI;
	namespace fs = std::filesystem;
	using Rect = Wui::WuiRect;

#define CHECK(expr) do { if (!(expr)) throw std::runtime_error(std::string("line ") + std::to_string(__LINE__) + ": " + #expr); } while (false)

	bool Near(float a, float b) { return std::abs(a - b) < 0.001f; }

	glm::vec2 Center(const Rect& r) { return {r.X + r.W / 2, r.Y + r.H / 2}; }

	void CheckGeometry(const UiScreen& screen)
	{
		const auto& vp = screen.Viewport();
		const auto& nodes = screen.Nodes();
		for (size_t i = 0; i < nodes.size(); ++i)
		{
			const auto& n = nodes[i];
			const auto& box = n.Rect;
			const Rect bounds = n.Parent < 0 ? vp.ContentRect : nodes.at(n.Parent).Rect;
			if (!(box.W > 0 && box.H > 0 && box.X >= bounds.X - 0.01f && box.Y >= bounds.Y - 0.01f &&
				box.X + box.W <= bounds.X + bounds.W + 0.01f && box.Y + box.H <= bounds.Y + bounds.H + 0.01f))
				throw std::runtime_error(screen.Document().Screen + ": outside parent or safe area: " + n.Id);
			for (size_t j = 0; j < i; ++j)
			{
				if (nodes[j].Parent != n.Parent) continue;
				const auto& other = nodes[j].Rect;
				if (std::min(box.X + box.W, other.X + other.W) - std::max(box.X, other.X) > 0.01f &&
					std::min(box.Y + box.H, other.Y + other.H) - std::max(box.Y, other.Y) > 0.01f)
					throw std::runtime_error(screen.Document().Screen + ": overlap: " + n.Id + " / " + nodes[j].Id);
			}
			if (n.Type != "Button") continue;
			CHECK(n.Source->On.size() == 1 && n.Source->On[0].Event == "Click" && !n.Source->On[0].Command.empty());
			CHECK(screen.HitTest(vp.DesignToPhysical(Center(box))) == &n);
			const auto physical = vp.DesignRectToPhysical(box);
			const auto mid = Center(physical);
			CHECK(screen.HitTest({physical.X + 0.5f, mid.y}) == &n);
			CHECK(screen.HitTest({physical.X - 0.5f, mid.y}) != &n);
			CHECK(screen.HitTest({mid.x, physical.Y + physical.H - 0.5f}) == &n);
			CHECK(screen.HitTest({mid.x, physical.Y + physical.H + 0.5f}) != &n);
		}
	}

	// The hook represents a headless draw-command sink, not a GPU upload.
	// It accepts only the PNG named by the loaded atlas, checked independently below.
	struct AtlasSink
	{
		std::string Path;
		explicit AtlasSink(const TextureAtlas& atlas) : Path(atlas.GetTexturePath())
		{
			TextureAssetFile file;
			std::string error;
			const auto source = Path.rfind("engine/ui/themes/", 0) == 0
				? Paths::EngineContentRoot() / Path.substr(7) : Paths::AssetRoot() / fs::u8path(Path);
			CHECK(LoadTextureAssetFile(source, file, error));
			CHECK(file.Settings.Identity.IsValid() && file.Settings.Usage == TextureUsage::Ui);
			CHECK(file.Payload.size() >= 24);
			const auto* header = file.Payload.data();
			CHECK(header[0] == 137 && header[1] == 'P' && header[2] == 'N' && header[3] == 'G');
			const auto size = [&](int i) {
				return (uint32_t(header[i]) << 24) | (uint32_t(header[i + 1]) << 16) |
					(uint32_t(header[i + 2]) << 8) | uint32_t(header[i + 3]);
			};
			CHECK(size(16) == atlas.GetWidth() && size(20) == atlas.GetHeight());
			Wui::SetTextureResolveHook(this, [this](std::string_view path) -> uint64_t { return path == Path ? 1 : 0; });
		}
		~AtlasSink() { Wui::ClearTextureResolveHook(this); }
	};

	void CheckTheme(UiDocument doc, const std::string& theme)
	{
		doc.Theme = theme;
		const std::string source = UiDocumentIO::Serialize(doc);
		UiScreen screen;
		std::string error;
		if (!screen.Build(doc, &error)) throw std::runtime_error(error);
		CHECK(screen.ThemeDiagnostic().empty() && UiDocumentIO::Serialize(doc) == source);
		const auto path = "engine/ui/themes/" + theme + ".watlas";
		const auto atlas = TextureAtlas::GetOrLoad(path);
		CHECK(atlas);
		AtlasSink sink(*atlas);
		for (const auto& n : screen.Nodes())
		{
			const auto* authored = doc.FindNode(n.Id);
			CHECK(authored && authored->NodeKey == n.Source->NodeKey);
			if (n.Type != "Image" && n.Type != "Panel" && n.Type != "Button") continue;
			const char* property = n.Type == "Image" ? "atlas" : "skin";
			CHECK(!authored->FindProp(property));
			const auto* resolved = n.Source->FindProp(property);
			CHECK(resolved && resolved->Value == path);
			const auto* sprite = n.Source->FindProp("sprite");
			CHECK(sprite && atlas->FindSubTexture(sprite->Value));
			if (n.Type == "Button")
				CHECK(!authored->On.empty() && !n.Source->On.empty() && authored->On[0].Command == n.Source->On[0].Command);
		}
		const glm::vec2 displays[] = {{1280, 720}, {1920, 1080}, {1920, 1200}, {2560, 1080}};
		for (auto size : displays)
		for (float dpi : {1.0f, 1.25f, 1.5f})
		{
			const auto vp = ComputeUiViewport(doc.Design, doc.SafeArea, {size, dpi});
			CHECK(screen.Layout(vp));
			CheckGeometry(screen);
			Wui::WuiInputState input;
			input.ViewportSize = size;
			Wui::WuiContext ctx;
			ctx.BeginFrame(input);
			UiPaintOptions options;
			options.RegisterAccessibility = false;
			const auto painted = UiPainter::Paint(ctx, screen, options);
			for (const auto& warning : painted.Warnings)
				std::cerr << theme << " " << warning.Path << ": " << warning.Message << '\n';
			CHECK(painted.Ok() && painted.Warnings.empty());
			for (const auto& n : screen.Nodes())
			{
				if (n.Type != "Image" && n.Type != "Button" && n.Type != "Panel") continue;
				const Rect r = vp.DesignRectToPhysical(n.Rect);
				const auto image = std::find_if(ctx.Commands().begin(), ctx.Commands().end(), [&](const auto& c) {
					return c.Kind == Wui::WuiDrawKind::Image && c.Image == 1 &&
						Near(c.Rect.X, r.X) && Near(c.Rect.Y, r.Y) && Near(c.Rect.W, r.W) && Near(c.Rect.H, r.H);
				});
				CHECK(image != ctx.Commands().end());
				if (n.Type != "Image") CHECK(image->NineSlice.x > 0 && image->NineSlice.y > 0);
			}
			ctx.EndFrame();
		}
	}

	void TestDocuments(const fs::path& assets)
	{
		std::unordered_set<std::string> keys;
		for (const char* file : {"hud.wui", "main_menu.wui", "inventory.wui", "world_hud.wui"})
		{
			UiDocument doc, reloaded;
			std::string error;
			if (!UiDocumentIO::LoadFile(assets / "ui" / file, doc, &error)) throw std::runtime_error(error);
			CHECK(doc.FormatVersion == kUiDocumentIdentityVersion && doc.Theme == "Ember");
			CHECK(doc.DocumentKey.size() == 32 && keys.insert(doc.DocumentKey).second);
			doc.ForEachNode([&](UiNode& node, const std::string&) {
				CHECK(node.NodeKey.size() == 32 && keys.insert(node.NodeKey).second);
			});
			struct Temp
			{
				fs::path File;
				~Temp() { std::error_code ec; fs::remove(File, ec); }
			} temp{fs::temp_directory_path() / ("we-template-" + NewUiKey() + ".wui")};
			if (!UiDocumentIO::SaveFile(temp.File, doc, &error) || !UiDocumentIO::LoadFile(temp.File, reloaded, &error))
				throw std::runtime_error(error);
			CHECK(UiDocumentsEquivalent(doc, reloaded));
			for (const char* theme : {"Ember", "Orbit", "Plain", "Pop"})
				CheckTheme(reloaded, theme);
		}
	}

	std::string ReadBinary(const fs::path& file)
	{
		std::ifstream input(file, std::ios::binary);
		CHECK(input);
		return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
	}

	void WriteBinary(const fs::path& file, const std::string& data)
	{
		fs::create_directories(file.parent_path());
		std::ofstream output(file, std::ios::binary | std::ios::trunc);
		output << data;
		output.close();
		CHECK(output && ReadBinary(file) == data);
	}

	void TestThemeDraft(const fs::path& root, UiDocument page)
	{
		// Keep the real HUD navigation and its authored button properties. Its
		// selected theme deliberately does not exist until after the preview.
		page.Nodes.erase(std::remove_if(page.Nodes.begin(), page.Nodes.end(),
			[](const UiNode& node) { return node.Id != "navigation"; }), page.Nodes.end());
		page.Theme = "ui/Preview.wuitheme";
		auto draft = YAML::Load(NeutralUiThemeYaml("ui/soft"));
		draft["Id"] = NewUiKey();
		draft["Palette"]["Button"] = "#2A3B4CFF";
		draft["Radius"] = 13;
		draft["DurationMs"] = 172;
		draft["HighContrast"] = true;
		draft["Controls"]["Button"]["shadowSize"] = 9;
		const auto yaml = YAML::Dump(draft);
		const auto authored = UiDocumentIO::Serialize(page);
		std::string error;
		UiScreen screen;
		CHECK(screen.BuildThemePreview(page, yaml, &error) && error.empty());
		CHECK(UiDocumentIO::Serialize(page) == authored && UiHighContrast(screen.Document()));
		CHECK(Near(screen.GameTheme().Radius, 13) && Near(screen.GameTheme().AnimFastMs, 172));
		const auto* button = screen.Find("inventory_button");
		CHECK(button && button->Source->FindProp("fontSize") && button->Source->FindProp("fontSize")->Value == "15");
		CHECK(button->Source->FindProp("shadowSize") && button->Source->FindProp("shadowSize")->Value == "9");
		const auto size = page.Design.Resolution;
		const auto vp = ComputeUiViewport(page.Design, page.SafeArea, { size, 1.0f });
		CHECK(screen.Layout(vp));
		const auto box = vp.DesignRectToPhysical(button->Rect);
		Wui::WuiContext ctx;
		Wui::WuiInputState input;
		input.ViewportSize = size;
		ctx.BeginFrame(input);
		const auto paint = UiPainter::Paint(ctx, screen);
		CHECK(paint.Ok() && paint.Warnings.empty());
		CHECK(std::any_of(ctx.Commands().begin(), ctx.Commands().end(), [&](const auto& cmd) {
			return cmd.Kind == Wui::WuiDrawKind::Rect && Near(cmd.Rect.X, box.X) && Near(cmd.Rect.Y, box.Y)
				&& Near(cmd.Color.R, 42.0f / 255) && Near(cmd.Color.G, 59.0f / 255) && Near(cmd.Color.B, 76.0f / 255)
				&& Near(cmd.Rounding, 13 * vp.Scale) && Near(cmd.ShadowSize, 9 * vp.Scale);
		}));
		ctx.EndFrame();
		for (const auto* bad : { "Controls: [", "FormatVersion: 1\nControls: {}\nPalette: {Text: invalid}",
			"FormatVersion: 1\nControls: {}\nPalette: {}\nRadius: .nan",
			"FormatVersion: 1\nControls: {Button: {skin: [invalid]}}\nPalette: {}",
			"FormatVersion: 1\nControls: {}\nPalette: {}\nHighContrast: invalid" })
		{
			auto copy = page;
			ResolveGameThemeDraft(copy, bad, error);
			CHECK(!error.empty() && UiDocumentsEquivalent(copy, page));
			CHECK(!screen.BuildThemePreview(page, bad, &error) && !error.empty());
			CHECK(screen.Find("inventory_button") == button && Near(screen.GameTheme().Radius, 13));
		}
		CHECK(!fs::exists(root / page.Theme));
		WriteBinary(root / page.Theme, yaml);
		UiScreen loaded;
		CHECK(loaded.Build(page, &error) && loaded.ThemeDiagnostic().empty());
		CHECK(UiDocumentsEquivalent(loaded.Document(), screen.Document()));
		CHECK(Near(loaded.GameTheme().ButtonBg.R, screen.GameTheme().ButtonBg.R));
		SetUiHighContrast(page, false);
		CHECK(screen.BuildThemePreview(page, yaml, &error) && !UiHighContrast(screen.Document()));
	}

	void TestCustomPackage(const fs::path& root, const UiDocument& page,
		const std::function<TextureAssetFile(const std::string&, const std::string&)>& checkPage)
	{
		const auto digest = [](const std::string& bytes) {
			return Crypto::Sha256Hex(Crypto::Sha256(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size()));
		};
		// Derive a real project package from shipped artwork. The manifest file,
		// package name, theme and dependency basenames are deliberately different.
		const auto engine = Paths::EngineContentRoot();
		const auto art = engine / "ui/themes";
		const std::string manifest = "studio/packs/HUD.WUIPACKAGE", theme = "studio/styles/artist.wuitheme";
		const std::string atlas = "studio/atlases/tiles.watlas", texture = "studio/textures/pixels.wtex";
		auto style = YAML::Load(ReadBinary(art / "Orbit.wuitheme"));
		style["Id"] = NewUiKey();
		style["Controls"]["Panel"]["skin"] = atlas;
		style["Controls"]["Button"]["skin"] = atlas;
		style["Controls"]["Image"]["atlas"] = atlas;
		auto tiles = YAML::Load(ReadBinary(art / "Orbit.watlas"));
		tiles["TexturePath"] = texture;
		WriteBinary(root / theme, YAML::Dump(style));
		WriteBinary(root / atlas, YAML::Dump(tiles));
		WriteBinary(root / texture, ReadBinary(art / "Orbit.wtex"));
		YAML::Node spec;
		spec["FormatVersion"] = 1;
		spec["Name"] = "Winter Pack";
		spec["Version"] = "1.0.0";
		spec["Source"] = manifest;
		spec["Theme"] = theme;
		for (const auto& path : { theme, atlas, texture }) spec["Files"][path] = digest(ReadBinary(root / path));
		const auto valid = YAML::Dump(spec);
		std::string error, selected = page.Theme;
		UiThemePackagePreview preview;
		const auto reject = [&](const std::string& text) {
			WriteBinary(root / manifest, text);
			CHECK(!PreviewUiThemePackage(manifest, root, &page, preview, error));
			CHECK(!error.empty() && preview.SourceTheme.empty() && preview.Files.empty());
			CHECK(!InstallUiThemePackage(manifest, root, selected, error, &page));
			CHECK(!error.empty() && selected == page.Theme && !fs::exists(root / "ui/theme-packs"));
		};
		for (const auto& field : std::vector<std::pair<std::string, std::string>> {
			{ "Name", "../outside" }, { "Name", "NUL" }, { "Version", "1..2" }, { "Version", "1/2" },
			{ "Source", "studio/other.wuipackage" }, { "Theme", "../outside.wuitheme" }, { "FormatVersion", "2" } })
		{
			auto invalid = YAML::Load(valid);
			invalid[field.first] = field.second;
			reject(YAML::Dump(invalid));
		}
		reject(valid + "\nName: second");
		auto invalid = YAML::Load(valid);
		CHECK(invalid["Files"].remove(texture));
		reject(YAML::Dump(invalid));
		for (const auto& extra : { "studio/unreferenced.wtex", "studio/other/PIXELS.wtex", "../escape.wtex" })
		{
			auto extraFile = YAML::Load(valid);
			extraFile["Files"][extra] = digest(ReadBinary(root / texture));
			reject(YAML::Dump(extraFile));
		}
		const auto pristine = ReadBinary(root / texture);
		WriteBinary(root / texture, pristine + "X");
		reject(valid);
		WriteBinary(root / texture, pristine);
		for (const auto& source : { "../" + manifest, "studio/../" + manifest, (root / manifest).generic_u8string() })
			CHECK(!PreviewUiThemePackage(source, root, nullptr, preview, error));
		CHECK(IsManagedUiThemeAsset(manifest));
		CHECK(PreviewUiThemePackage(manifest, root, &page, preview, error));
		CHECK(preview.Source == manifest && preview.SourceTheme == theme && preview.Name == "Winter Pack");
		CHECK(preview.Digest == digest(valid) && preview.Files.size() == 3 && !fs::exists(root / "ui/theme-packs"));
		CHECK(InstallUiThemePackage(manifest, root, selected, error, &page, preview.Digest));
		const auto first = selected;
		const auto directory = fs::u8path(first).parent_path();
		const auto lock = root / directory / "theme.lock.yaml";
		const auto locked = ReadBinary(lock);
		CHECK(first == preview.Theme && YAML::Load(locked)["Source"].as<std::string>() == manifest);
		CHECK(InstallUiThemePackage(manifest, root, selected, error, &page, preview.Digest));
		CHECK(first == selected && ReadBinary(lock) == locked);
		spec["Version"] = "1.1.0";
		WriteBinary(root / manifest, YAML::Dump(spec));
		CHECK(!InstallUiThemePackage(manifest, root, selected, error, &page, preview.Digest) && selected == first);
		CHECK(PreviewUiThemePackage(manifest, root, &page, preview, error));
		CHECK(InstallUiThemePackage(manifest, root, selected, error, &page, preview.Digest) && first != selected);
		CHECK(ReadBinary(lock) == locked);
		fs::rename(root / "studio", root / "offline");
		TextureAtlas::ClearCache();
		const auto firstTexture = checkPage(first, directory.generic_u8string() + "/");
		const auto secondTexture = checkPage(selected, fs::u8path(selected).parent_path().generic_u8string() + "/");
		CHECK(firstTexture.Payload == secondTexture.Payload && firstTexture.Settings.Identity != secondTexture.Settings.Identity);
		CHECK(!CopyUiThemeAsset(first, root, root / directory / "overwrite.wuitheme", error));
		CHECK(!CopyUiThemeAsset(first, root, root / "engine/user.wuitheme", error));
		CHECK(CopyUiThemeAsset(first, root, root / "ui/FromWinter.wuitheme", error));
		auto changed = YAML::Load(locked);
		changed["Source"] = "../invalid.wuipackage";
		WriteBinary(lock, YAML::Dump(changed));
		CHECK(!CopyUiThemeAsset(first, root, root / "ui/broken.wuitheme", error));
		CHECK(!fs::exists(root / "ui/broken.wuitheme"));
		CHECK(checkPage("ui/FromWinter.wuitheme", "ui/theme-assets-").Payload == firstTexture.Payload);

		// A newly mounted engine pack is discoverable both by actual path and
		// by its convenient short name. Never change the checked-in engine.
		const auto mounted = root / "mounted";
		for (const auto* file : { "Orbit.wuitheme", "Orbit.watlas", "Orbit.wtex" })
			WriteBinary(mounted / "ui/themes" / file, ReadBinary(art / file));
		auto shipped = YAML::Load(ReadBinary(art / "Orbit.wuipackage"));
		shipped["Name"] = "Studio";
		shipped["Source"] = "engine/ui/themes/Studio.wuipackage";
		WriteBinary(mounted / "ui/themes/Studio.wuipackage", YAML::Dump(shipped));
		Paths::SetEngineContentRootOverride(mounted);
		CHECK(PreviewUiThemePackage("engine/ui/themes/Studio.wuipackage", root, &page, preview, error));
		CHECK(InstallUiThemePackage("Studio", root, selected, error, &page, preview.Digest));
		Paths::SetEngineContentRootOverride(engine);
		CHECK(selected == preview.Theme && fs::is_regular_file(root / selected));
	}

	void TestThemePackages(const fs::path& assets)
	{
		const auto root = fs::temp_directory_path() / ("we-locked-theme-" + NewUiKey());
		CHECK(fs::create_directory(root));
		struct Restore
		{
			fs::path Previous, Engine, Temporary;
			~Restore()
			{
				TextureAtlas::ClearCache();
				Paths::SetAssetRootOverride(Previous);
				Paths::SetEngineContentRootOverride(Engine);
				std::error_code ec;
				fs::remove_all(Temporary, ec);
			}
		} restore { Paths::AssetRoot(), Paths::EngineContentRoot(), root };
		UiDocument original;
		std::string error;
		CHECK(UiDocumentIO::LoadFile(assets / "ui/hud.wui", original, &error));
		Paths::SetAssetRootOverride(root);
		const auto emptyEngine = root / "empty-engine";
		CHECK(fs::create_directory(emptyEngine));
		Paths::SetEngineContentRootOverride(emptyEngine);
		for (const std::string theme : { "ui/soft", "ui/flat", "ui/contrast" })
		{
			auto neutral = original;
			neutral.Theme = theme;
			// Keep the actual navigation row and its actions; remove all sample art.
			neutral.Nodes.erase(std::remove_if(neutral.Nodes.begin(), neutral.Nodes.end(),
				[](const UiNode& node) { return node.Id != "navigation"; }), neutral.Nodes.end());
			CHECK(neutral.Nodes.size() == 1);
			UiScreen screen;
			CHECK(screen.Build(neutral, &error) && screen.ThemeDiagnostic().empty());
			const auto size = neutral.Design.Resolution;
			CHECK(screen.Layout(ComputeUiViewport(neutral.Design, neutral.SafeArea, { size, 1.0f })));
			CheckGeometry(screen);
			Wui::WuiContext ctx;
			Wui::WuiInputState input;
			input.ViewportSize = size;
			ctx.BeginFrame(input);
			UiPaintOptions options;
			options.RegisterAccessibility = false;
			const auto result = UiPainter::Paint(ctx, screen, options);
			CHECK(result.Ok() && result.Warnings.empty());
			CHECK(std::none_of(ctx.Commands().begin(), ctx.Commands().end(),
				[](const auto& cmd) { return cmd.Kind == Wui::WuiDrawKind::Image; }));
			ctx.EndFrame();
			const auto copy = root / (theme + ".wuitheme");
			CHECK(CopyUiThemeAsset(theme, root, copy, error));
			neutral.Theme += ".wuitheme";
			UiScreen independent;
			CHECK(independent.Build(neutral, &error) && independent.ThemeDiagnostic().empty());
			CHECK(UiHighContrast(independent.Document()) == UiHighContrast(screen.Document()));
			CHECK(Near(independent.GameTheme().Radius, screen.GameTheme().Radius));
		}
		Paths::SetEngineContentRootOverride(restore.Engine);
		TestThemeDraft(root, original);
		const auto checkPage = [&](const std::string& logical, const std::string& expectedPrefix)
		{
			UiDocument page = original;
			page.Theme = logical;
			SetUiHighContrast(page, true);
			const auto pageName = "ui/" + NewUiKey() + ".wui";
			CHECK(UiDocumentIO::SaveFile(root / pageName, page, &error));
			UiDocument loaded;
			CHECK(UiDocumentIO::LoadFile(root / pageName, loaded, &error) && UiDocumentsEquivalent(page, loaded));
			UiScreen screen;
			CHECK(screen.Build(loaded, &error) && screen.ThemeDiagnostic().empty());
			const auto atlasPath = UiThemeAtlas(loaded.Theme);
			CHECK(atlasPath.rfind(expectedPrefix, 0) == 0);
			const auto atlas = TextureAtlas::LoadFromFile(atlasPath);
			CHECK(atlas && atlas->GetTexturePath().rfind(expectedPrefix, 0) == 0);
			const auto* icon = screen.Find("hp_icon");
			CHECK(icon && icon->Source->FindProp("atlas") && icon->Source->FindProp("atlas")->Value == atlasPath);
			CHECK(atlas->FindSubTexture(icon->Source->FindProp("sprite")->Value));
			const auto size = page.Design.Resolution;
			const auto vp = ComputeUiViewport(page.Design, page.SafeArea, { size, 1.0f });
			CHECK(screen.Layout(vp));
			CheckGeometry(screen);
			const auto button = vp.DesignRectToPhysical(screen.RectOf("inventory_button"));
			AtlasSink sink(*atlas);
			Wui::WuiContext ctx;
			Wui::WuiInputState input;
			input.ViewportSize = size;
			ctx.BeginFrame(input);
			UiPaintOptions options;
			options.RegisterAccessibility = false;
			options.FocusedNodeId = "inventory_button";
			const auto paint = UiPainter::Paint(ctx, screen, options);
			CHECK(paint.Ok() && paint.Warnings.empty() && ctx.Focus() == Wui::HashId("inventory_button"));
			bool skin = false, contrastText = false, focus = false;
			for (const auto& cmd : ctx.Commands())
			{
				if (cmd.Kind == Wui::WuiDrawKind::Image && cmd.Image == 1 && Near(cmd.Rect.X, button.X)
					&& Near(cmd.Rect.Y, button.Y) && Near(cmd.Rect.W, button.W) && cmd.NineSlice.x > 0) skin = true;
				if (cmd.Kind == Wui::WuiDrawKind::Text && cmd.TextOutlineSize > 0) contrastText = true;
				if (cmd.Kind == Wui::WuiDrawKind::RectOutline && Near(cmd.Rect.X, button.X + 2 * vp.Scale)
					&& Near(cmd.Rect.Y, button.Y + 2 * vp.Scale) && Near(cmd.Rect.W, button.W - 4 * vp.Scale)
					&& cmd.Color.R == 1 && cmd.Color.G == 1 && cmd.Color.B == 1) focus = true;
			}
			CHECK(skin && contrastText && focus);
			ctx.EndFrame();
			std::set<std::string> included;
			CHECK(CollectUiThemeDependencies(root, root, { pageName }, included, error));
			CHECK(included.count(logical) && included.count(atlasPath) && included.count(atlas->GetTexturePath()));
			auto baked = fs::u8path(atlas->GetTexturePath());
			baked.replace_extension(".wtexc");
			CHECK(included.count(baked.generic_u8string()));
			const auto lock = (fs::u8path(logical).parent_path() / "theme.lock.yaml").generic_u8string();
			CHECK(included.size() == (included.count(lock) ? 5u : 4u));
			CHECK(bool(included.count(lock)) == (logical.rfind("ui/theme-packs/", 0) == 0));
			TextureAssetFile texture;
			CHECK(LoadTextureAssetFile(root / fs::u8path(atlas->GetTexturePath()), texture, error));
			return texture;
		};
		TestCustomPackage(root, original, checkPage);
		for (const std::string name : { "Ember", "Orbit", "Plain", "Pop" })
		{
			auto missing = original;
			missing.ForEachNode([](UiNode& node, const std::string&)
			{
				if (node.Id == "hp_icon")
					for (auto& prop : node.Props) if (prop.Name == "sprite") prop.Value = "removed-icon";
			});
			UiThemePackagePreview info;
			CHECK(!PreviewUiThemePackage(name, root, &missing, info, error));
			CHECK(error.find("removed-icon") != std::string::npos && info.Digest.empty());
			CHECK(PreviewUiThemePackage(name, root, &original, info, error));
			CHECK(info.Name == name && !info.Version.empty() && info.Digest.size() == 64 && info.Files.size() == 3);
			const auto dir = fs::u8path(info.Theme).parent_path();
			CHECK(!fs::exists(root / dir));
			auto selected = original.Theme;
			CHECK(!InstallUiThemePackage(name, root, selected, error, &original, "stale-preview"));
			CHECK(selected == original.Theme && !fs::exists(root / dir));
			CHECK(InstallUiThemePackage(name, root, selected, error, &original, info.Digest));
			CHECK(selected == info.Theme && fs::is_regular_file(root / dir / "theme.lock.yaml"));
			// A v1 checkout can have CRLF text files. Re-install must verify
			// the group in place, without requiring any new metadata or rewrite.
			const auto lockFile = root / dir / "theme.lock.yaml";
			std::string legacy;
			for (char ch : ReadBinary(lockFile))
			{
				if (ch == '\n') legacy.push_back('\r');
				legacy.push_back(ch);
			}
			const auto old = YAML::Load(legacy);
			CHECK(old["FormatVersion"].as<int>() == 1 && old["Source"].as<std::string>() == info.Source);
			CHECK(old["Files"].size() == 3 && !old["SourceTheme"]);
			WriteBinary(lockFile, legacy);
			CHECK(InstallUiThemePackage(name, root, selected, error, &original, info.Digest) && selected == info.Theme);
			CHECK(ReadBinary(lockFile) == legacy);
			TextureAssetFile engine;
			CHECK(LoadTextureAssetFile(Paths::EngineContentRoot() / "ui/themes" / (name + ".wtex"), engine, error));
			Paths::SetEngineContentRootOverride(emptyEngine);
			TextureAtlas::ClearCache();
			const auto installed = checkPage(selected, dir.generic_u8string() + "/");
			CHECK(installed.Payload == engine.Payload && installed.Settings.Identity != engine.Settings.Identity);
			const auto copy = "ui/Independent-" + name + ".wuitheme";
			CHECK(CopyUiThemeAsset(selected, root, root / copy, error));
			CHECK(!CopyUiThemeAsset("ui/soft", root, root / copy, error));
			CHECK(!CopyUiThemeAsset(selected, root, root / "../outside.wuitheme", error));
			// Remove the entire locked directory before opening the independent version.
			const auto detached = root / ("detached-" + name);
			fs::rename(root / dir, detached);
			TextureAtlas::ClearCache();
			const auto independent = checkPage(copy, "ui/theme-assets-");
			CHECK(independent.Payload == engine.Payload && independent.Settings.Identity != engine.Settings.Identity
				&& independent.Settings.Identity != installed.Settings.Identity);
			Paths::SetEngineContentRootOverride(restore.Engine);
			fs::rename(detached, root / dir);
			const auto texture = root / dir / (name + ".wtex");
			{
				std::ofstream changed(texture, std::ios::binary | std::ios::app);
				changed << 'X';
				CHECK(changed);
			}
			selected = copy;
			CHECK(!InstallUiThemePackage(name, root, selected, error, &original, info.Digest));
			CHECK(selected == copy && error.find("Modified locked") != std::string::npos);
			CHECK(!CopyUiThemeAsset(info.Theme, root, root / "ui/broken.wuitheme", error));
			CHECK(!fs::exists(root / "ui/broken.wuitheme"));
		}
	}

	// Measure the actual paint commands using a deterministic page clock.
	float PaintHealth(const UiHost& host, UiMotionState& motion, bool reduced = false)
	{
		const auto& screen = host.Screen();
		const auto bar = screen.Viewport().DesignRectToPhysical(screen.RectOf("hp_bar"));
		Wui::WuiInputState input;
		input.ViewportSize = screen.Viewport().PhysicalSize;
		Wui::WuiContext ctx;
		ctx.BeginFrame(input);
		UiPaintOptions options;
		options.RegisterAccessibility = false;
		options.Overrides = &host.PropertyOverrides();
		options.Motion = &motion;
		options.ReducedMotion = reduced;
		CHECK(UiPainter::Paint(ctx, screen, options).Ok());
		int rects = 0;
		float fill = 0;
		for (const auto& c : ctx.Commands())
		{
			if (c.Kind != Wui::WuiDrawKind::Rect || !Near(c.Rect.X, bar.X) ||
				!Near(c.Rect.Y, bar.Y) || !Near(c.Rect.H, bar.H)) continue;
			if (++rects == 1) CHECK(Near(c.Rect.W, bar.W)); // track
			else fill = c.Rect.W / bar.W;
		}
		ctx.EndFrame();
		CHECK(rects == 2);
		return fill;
	}

	void TestShowcase(const fs::path& assets)
	{
		WorldContext context;
		UiHost host;
		Gameplay::GameHost game;
		Ref<Scene> scene;
		struct Guard
		{
			WorldContext& Context;
			UiHost& Host;
			Gameplay::GameHost& Game;
			Ref<Scene>& Active;
			~Guard()
			{
				Input::ClearSimulatedKeys();
				Game.StopRuntime();
				Host.Shutdown();
				ScriptEngine::SetActiveScene(nullptr);
				ScriptEngine::Shutdown();
				Game.Shutdown();
				Active.reset();
				ScriptComponentRegistry::UnregisterAll(Context);
			}
		} guard{context, host, game, scene};
		ScriptEngine::Init();
		ScriptEngine::Init(context);
		ScriptEngine::ClearScriptErrors();
		Level::LevelPackage level;
		std::string error;
		if (!level.Load(assets / "scenes" / "InputAndUiShowcase.wlevel", &error)) throw std::runtime_error(error);
		scene = level.Instantiate(context);
		CHECK(scene);
		host.SetAccessibilityMode(UiHostAccessibilityMode::SharedChannel);
		host.Initialize(assets);
		game.SetScene(scene, true);
		const auto page = [&](std::string_view name) {
			CHECK(host.Enabled() && host.Screen().Document().Screen == name);
		};
		page("HUD");
		Entity player = scene->GetEntityByUUID(984000000000000006ull);
		Entity target = scene->GetEntityByUUID(984000000000000007ull);
		Entity camera = scene->GetEntityByUUID(984000000000000003ull);
		CHECK(player.IsValid() && target.IsValid() && camera.IsValid());
		CHECK(player.HasComponent<HealthComponent>() && target.HasComponent<HealthComponent>());
		auto& hero = player.GetComponent<HealthComponent>();
		auto& enemy = target.GetComponent<HealthComponent>();
		CHECK(hero.CurrentHealth == hero.MaxHealth && hero.MaxHealth == 100 && hero.Armor == 0);
		CHECK(enemy.CurrentHealth == enemy.MaxHealth && enemy.MaxHealth == 120);

		const auto atlas = TextureAtlas::GetOrLoad("engine/ui/themes/Ember.watlas");
		CHECK(atlas);
		AtlasSink sink(*atlas);
		Wui::WuiContext ctx;
		Wui::WuiInputState input;
		input.ViewportSize = host.Screen().Document().Design.Resolution;
		scene->OnViewportResize(uint32_t(input.ViewportSize.x), uint32_t(input.ViewportSize.y));
		const auto tick = [&]() { scene->OnUpdateRuntime(Timestep(1.0f / 60)); };
		tick();
		const auto projection = scene->GetCameraView(static_cast<entt::entity>(camera)).GetProjectionMatrix();
		UiWorldCamera world{projection * glm::inverse(camera.GetComponent<TransformComponent>().GetLocalMatrix()), input.ViewportSize};
		host.SetWorldCamera(world);
		host.SetWorldPositionResolver(game.GetWorldPositionResolver());
		host.SetWorldSpace(true);
		const auto draw = [&](std::string_view expected = {}) {
			ctx.BeginFrame(input);
			const auto before = ctx.Commands().size();
			CHECK(ScriptEngine::DrawScriptUi(*scene, ctx) == 0 && ctx.Commands().size() == before);
			// HUD and world HUD both show the same live enemy health. Count
			// visible text after the outgoing page has finished fading. The
			// intermediate opacities and cancelled press are checked in UiEndToEnd.
			const float dt = expected.empty() ? 1.0f / 60.0f : host.Screen().GameTheme().AnimFastMs * 0.001f + 0.001f;
			host.DrawFrame(ctx, input, dt);
			if (!expected.empty())
				CHECK(std::count_if(ctx.Commands().begin(), ctx.Commands().end(), [&](const auto& c) {
					return c.Kind == Wui::WuiDrawKind::Text && c.Text == expected;
				}) == 1);
			ctx.EndFrame();
		};
		Gameplay::EventBus events;
		const auto click = [&](const char* id) {
			draw();
			const auto& screen = host.Screen();
			const auto rect = screen.RectOf(id);
			CHECK(rect.W > 0 && rect.H > 0);
			input.MousePos = screen.Viewport().DesignToPhysical(Center(rect));
			input.MouseDown[0] = input.MouseClicked[0] = true;
			CHECK(host.RouteInput(input) && host.Commands().Empty());
			draw();
			input.MouseDown[0] = input.MouseClicked[0] = false;
			input.MouseReleased[0] = true;
			CHECK(host.RouteInput(input) && host.Commands().Size() == 1);
			CHECK(host.Commands().Commands()[0].NodeId == id);
			CHECK(UiCommandRouter::Dispatch(host.Commands(), events, &host.Navigator()).Dispatched == 1);
			CHECK(events.GetPendingCount() == 0 && ScriptEngine::GetScriptErrorCount() == 0);
			host.ClearCommands();
			input.MouseReleased[0] = false;
		};

		draw("100 / 100");
		UiMotionState motion;
		CHECK(Near(PaintHealth(host, motion), 1));
		click("attack_button");
		CHECK(hero.CurrentHealth == hero.MaxHealth - 21 && enemy.CurrentHealth == enemy.MaxHealth - 24);
		draw("79 / 100");
		const float hurt = hero.CurrentHealth / hero.MaxHealth;
		CHECK(Near(std::stof(host.GetProperty("hp_bar", "value")), hurt));
		CHECK(Near(PaintHealth(host, motion), 1));
		const auto* duration = host.Screen().Find("hp_bar")->Source->FindProp("durationMs");
		CHECK(duration && std::stof(duration->Value) > 0);
		const float half = std::stof(duration->Value) / 2000;
		motion.Advance(half);
		const float middle = PaintHealth(host, motion);
		CHECK(middle > hurt && middle < 1);
		motion.Advance(half + 0.001f);
		CHECK(Near(PaintHealth(host, motion), hurt));
		click("heal_button");
		CHECK(hero.CurrentHealth == hero.MaxHealth && host.GetProperty("heal_count", "text") == "x 2");
		draw("100 / 100");
		CHECK(Near(PaintHealth(host, motion), hurt));
		motion.Advance(half);
		const float recovering = PaintHealth(host, motion);
		CHECK(recovering > hurt && recovering < 1);
		click("attack_button");
		draw("79 / 100");
		CHECK(Near(PaintHealth(host, motion), recovering)); // reverse in flight
		CHECK(Near(PaintHealth(host, motion, true), hurt));

		click("inventory_button");
		page("Inventory");
		draw("4 / 5");
		click("tab_weapon");
		click("slot_1");
		click("equip_button");
		CHECK(hero.Armor == 50 && host.GetProperty("stat_def_value", "text") == "50");
		const auto instance = host.PageInstance(host.Screen());
		for (int i = 0; i < 2; ++i)
			CHECK(ScriptEngine::ReloadSystemScript(*scene, "scripts/systems/GameUiStartupSystem.luau") > 0);
		CHECK(host.PageInstance(host.Screen()) == instance && host.GetProperty("capacity_value", "text") == "4 / 5");
		click("close_button");
		page("HUD");
		const float before = hero.CurrentHealth;
		click("attack_button");
		CHECK(Near(before - hero.CurrentHealth, 21 * 100 / (100 + hero.Armor)));
		CHECK(enemy.CurrentHealth == enemy.MaxHealth - 3 * 24);
		click("inventory_button");
		click("equip_button"); // unequip the retained shield
		CHECK(hero.Armor == 0);
		click("slot_2");
		CHECK(host.GetProperty("detail_icon", "sprite") == "star");
		click("equip_button");
		click("tab_material");
		CHECK(host.GetProperty("detail_icon", "sprite") == "heart");
		click("equip_button");
		CHECK(hero.CurrentHealth == hero.MaxHealth);
		click("drop_button");
		CHECK(host.GetProperty("capacity_value", "text") == "2 / 5");
		CHECK(host.GetProperty("equip_button", "disabled") == "true");
		click("tab_all");
		click("close_button");
		click("world_button");
		page("WorldHud");
		draw("48 / 120");
		const auto* plate = host.Screen().Find("bossNameplate");
		CHECK(plate && plate->Source->World.Enabled);
		glm::vec3 position;
		CHECK(game.ResolveWorldPositionByName(plate->Source->World.Target, position));
		CHECK(glm::length(position - target.GetComponent<TransformComponent>().Location) < 0.01f);
		glm::vec2 projected;
		CHECK(ProjectWorldToScreen(world, position + plate->Source->World.Offset, projected));
		const auto rect = host.Screen().Viewport().DesignRectToPhysical(plate->Rect);
		CHECK(glm::length(projected - glm::vec2(rect.X + rect.W / 2, rect.Y + rect.H)) < 1.0f);
		CheckGeometry(host.Screen());
		click("attack_button");
		CHECK(enemy.CurrentHealth == enemy.MaxHealth - 3 * 24 - 36);
		draw("12 / 120");
		CHECK(Near(std::stof(host.GetProperty("bossHp", "value")), enemy.CurrentHealth / enemy.MaxHealth));
		click("attack_button");
		CHECK(enemy.IsDead && enemy.CurrentHealth == 0);
		click("back_button");
		page("HUD");
		click("menu_button");
		page("MainMenu");
		click("inventory_button");
		page("Inventory");
		click("close_button");
		page("MainMenu");
		click("world_button");
		page("WorldHud");
		click("back_button");
		page("MainMenu");
		click("restart_button");
		page("HUD");
		CHECK(!enemy.IsDead && enemy.CurrentHealth == enemy.MaxHealth && hero.CurrentHealth == hero.MaxHealth);
		CHECK(host.GetProperty("heal_count", "text") == "x 3" && hero.Armor == 0);

		// An external component write must be picked up by the Late system without another UI action.
		hero.CurrentHealth = before;
		tick();
		draw("79 / 100");
		CHECK(Near(std::stof(host.GetProperty("hp_bar", "value")), hero.CurrentHealth / hero.MaxHealth));
		const auto key = [&](KeyCodes code, const char* name) {
			Input::SetSimulatedKeyState(code, true);
			tick();
			page(name);
			const auto opened = host.PageInstance(host.Screen());
			tick();
			CHECK(host.PageInstance(host.Screen()) == opened);
			Input::SetSimulatedKeyState(code, false);
			tick();
		};
		key(KeyCodes::I, "Inventory");
		key(KeyCodes::I, "HUD");
		key(KeyCodes::U, "WorldHud");
		key(KeyCodes::U, "HUD");
		key(KeyCodes::M, "MainMenu");
		click("continue_button");
		page("HUD");
		click("close");
		CHECK(!host.Enabled());
		key(KeyCodes::M, "MainMenu");
		key(KeyCodes::M, "HUD");
		CHECK(ScriptEngine::GetScriptErrorCount() == 0);
		game.StopRuntime();
		CHECK(!host.Enabled());
	}
}

int main()
{
	try
	{
		World::Log::Init();
		const auto assets = std::filesystem::current_path() / "templates" / "project-example" / "assets";
		struct Restore
		{
			std::filesystem::path Root = World::Paths::AssetRoot();
			~Restore() { World::Paths::SetAssetRootOverride(Root); }
		} restore;
		World::Paths::SetAssetRootOverride(assets);
		TestDocuments(assets);
		TestThemePackages(assets);
		TestShowcase(assets);
	}
	catch (const std::exception& e)
	{
		std::fprintf(stderr, "World.UiTemplate FAILED: %s\n", e.what());
		return 1;
	}
	std::puts("World.UiTemplate OK");
	return 0;
}
