#include "WUI/Common/AssetReferenceField.h"
#include "WUI/Common/AssetSearchIndex.h"
#include "WUI/Common/EditorPanel.h"
#include "World/Core/KeyCodes.h"
#include "World/Utils/Paths.h"
#include "World/WUI/WuiAccessibility.h"
#include "World/WUI/WuiLocalization.h"

#include <yaml-cpp/yaml.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <thread>
#include <unordered_set>

namespace
{
	using namespace World;
	using namespace World::Wui;
	namespace fs = std::filesystem;
	namespace search = World::Editor::AssetSearch;

#define FIELD_CHECK(expr) do { if (!(expr)) throw std::runtime_error( \
	std::string("AssetReferenceFieldTests.cpp line ") + std::to_string(__LINE__) + ": " + #expr); } while (false)

	const std::string hud = "ui/hud.wui";
	const std::string worldHud = "ui/world_hud.wui";
	const std::string menu = "ui/main_menu.wui";
	const std::string dungeon = "textures/characters/dungeon_atlas.watlas";
	const std::string hero = "textures/characters/hero_atlas.watlas";
	const std::string tiles = "textures/characters/dungeon_tileset.wtex";
	const std::string rock = "engine/textures/terrain/rock_albedo.wtex";

	struct ProjectCopy
	{
		const fs::path Root = fs::temp_directory_path() / ("we-asset-field-" +
			std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
		const fs::path Assets = Root / "assets", Engine = Root / "engine";
		const fs::path Preferences = Root / "layout.json.workspaces" / "asset-picker.json";
		const fs::path PreviousAssets = Paths::AssetRoot(), PreviousEngine = Paths::EngineContentRoot();
		const std::string Layout = std::getenv("WLD_WUI_LAYOUT_PATH") ? std::getenv("WLD_WUI_LAYOUT_PATH") : "";
		const bool Accessibility = WuiAccessibility::Get().Enabled();

		static void SetLayout(const std::string& value)
		{
#ifdef _WIN32
			_putenv_s("WLD_WUI_LAYOUT_PATH", value.c_str());
#else
			if (value.empty()) unsetenv("WLD_WUI_LAYOUT_PATH");
			else setenv("WLD_WUI_LAYOUT_PATH", value.c_str(), 1);
#endif
		}

		ProjectCopy() { FIELD_CHECK(fs::create_directory(Root)); }
		void Prepare()
		{
			const fs::path source = fs::absolute("templates/project-example/assets");
			for (const auto& path : { hud, worldHud, menu, dungeon, hero, tiles,
				std::string("textures/characters/hero_spritesheet.wtex"), std::string("input.weinput") })
			{
				fs::create_directories((Assets / path).parent_path());
				FIELD_CHECK(fs::copy_file(source / path, Assets / path));
			}
			fs::create_directories((Root / rock).parent_path());
			FIELD_CHECK(fs::copy_file(fs::path("Engine/content") / rock.substr(7), Root / rock));
			SetLayout((Root / "layout.json").generic_u8string());
			Paths::SetAssetRootOverride(Assets);
			Paths::SetEngineContentRootOverride(Engine);
			WuiAccessibility::Get().SetEnabled(true);
		}
		~ProjectCopy()
		{
			Paths::SetAssetRootOverride(PreviousAssets);
			Paths::SetEngineContentRootOverride(PreviousEngine);
			SetLayout(Layout);
			WuiAccessibility::Get().SetEnabled(Accessibility);
			std::error_code ec;
			fs::remove_all(Root, ec);
		}

		YAML::Node ReadPreferences() const
		{
			std::ifstream input(Preferences, std::ios::binary);
			FIELD_CHECK(input.good());
			return YAML::Load(input);
		}
	};

	std::shared_ptr<const search::Snapshot> WaitForIndex()
	{
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
		for (;;)
		{
			const auto view = search::Current();
			FIELD_CHECK(!view.Failed);
			if (!view.Pending && view.Data) return view.Data;
			FIELD_CHECK(std::chrono::steady_clock::now() < deadline);
			std::this_thread::sleep_for(std::chrono::milliseconds(2));
		}
	}

	class FieldHost final : public PanelHost
	{
	public:
		WuiTheme Style;
		CommandHistory History;
		SelectionFilter Filter;
		std::string Revealed;
		bool BridgeEnabled = false;
		const glm::vec2 ScreenOrigin { 420, 180 };

		Ref<Scene> GetActiveScene() override { return {}; }
		Entity GetSelectedEntity() override { return {}; }
		void SetSelectedEntity(Entity) override {}
		void MarkDocumentDirty() override { throw std::runtime_error("Picker dirtied the host document"); }
		void DuplicateSelectedEntity() override {}
		void OpenScene(const fs::path&) override {}
		CommandHistory& GetCommandHistory() override { return History; }
		SelectionFilter& GetSelectionFilter() override { return Filter; }
		void PushCommand(std::unique_ptr<IEditorCommand> cmd) override { History.Push(std::move(cmd)); }
		WuiTheme& Theme() override { return Style; }
		uint64_t GetIconId(int) const override { return 0; }
		uint32_t TextureEpoch() const override { return 0; }
		size_t IndependentWindowCount() const override { return 0; }
		std::string IndependentWindowPanel(size_t) const override { return {}; }
		std::string IndependentWindowLabel(size_t) const override { return {}; }
		void FocusIndependentWindow(const std::string&) override {}
		void DockBackIndependentWindow(const std::string&) override {}
		bool AttachSlotHighlighted() const override { return false; }
		void AttachIndependentWindowToSlot(const std::string&) override {}
		bool RevealAssetInContentBrowser(const std::string& path) override { Revealed = path; return true; }
		bool PanelWindowScreenOrigin(const WuiContext&, float* x, float* y) override
		{
			if (!BridgeEnabled) return false;
			*x = ScreenOrigin.x; *y = ScreenOrigin.y;
			return true;
		}
	};

	// Use the real presented target tree, including an inspector clip shorter than the popup.
	struct Field
	{
		FieldHost Host;
		WuiContext Context;
		Editor::AssetFieldOptions Options;
		const WuiId Id = HashId("test.asset-reference");
		std::string Value = hud, Sprite, Clipboard;
		uint64_t Object = 1;
		bool Visible = true;

		Field()
		{
			Context.SetWindowKey("asset-reference-test");
			Context.SetPanelId("fixture.inspector");
			Context.SetDeferredPresentation(true);
			Context.GetClipboard = [&](std::string& out) { out = Clipboard; return true; };
			Context.SetClipboard = [&](std::string_view in) { Clipboard.assign(in); return true; };
			Options.Owner = "entry";
			Options.Extensions = Editor::AssetExtensionsForType("UiDocument");
			Frame();
		}

		WuiId Sub(const std::string& key) const { return Id ^ HashId(key.c_str()); }
		WuiId Choice(const std::string& value) const { return Sub("choice:" + value); }
		bool Open() const { return Context.IsPopupOpen(Editor::AssetFieldPopupId(Id)); }
		const WuiAccessNode* Find(WuiId id) const { return WuiAccessibility::Get().Find(id); }
		WuiAccessNode Node(WuiId id) const
		{
			const auto* node = Find(id);
			if (!node || !node->Visible)
				throw std::runtime_error("Missing visible asset node " + std::to_string(id)
					+ " on frame " + std::to_string(Context.Frame()));
			return *node;
		}
		glm::vec2 Center(WuiId id) const
		{
			const auto node = Node(id);
			FIELD_CHECK(node.Enabled && node.Interactive);
			const auto& r = node.HitRect;
			FIELD_CHECK(r.W > 0 && r.H > 0);
			return { r.X + r.W * .5f, r.Y + r.H * .5f };
		}
		bool Frame(WuiInputState input = {})
		{
			const auto previous = Value, part = Sprite;
			input.ViewportSize = { 820, 540 };
			Editor::AssetDropBridge::Get().BeginFrame(Context.Frame() + 1);
			Context.BeginFrame(input);
			Context.SetEditBinding(51, Object);
			Context.PushClipRect({ 64, 24, 300, 40 });
			const bool changed = Visible && Editor::AssetReferenceField(Context, Id,
				{ 72, 32, 284, 24 }, "Reference", Value, Options, Host);
			Context.PopClipRect();
			Editor::FinishAssetFields(Context);
			Context.EndFrame();
			Context.PresentFrame(true);
			FIELD_CHECK(changed == (Value != previous || Sprite != part));
			return changed;
		}
		bool Point(glm::vec2 position, bool down, int button = 0)
		{
			WuiInputState input;
			input.MousePos = position;
			input.MouseClicked[button] = input.MouseDown[button] = down;
			input.MouseReleased[button] = !down;
			return Frame(input);
		}
		bool Click(WuiId id, int button = 0)
		{
			const auto position = Center(id);
			FIELD_CHECK(!Point(position, true, button));
			const bool changed = Point(position, false, button);
			FIELD_CHECK(!Frame()); // Read the committed value in the next published frame.
			return changed;
		}
		bool Key(uint32_t key, bool ctrl = false)
		{
			WuiInputState input;
			input.KeyPressed = { key };
			input.Ctrl = ctrl;
			return Frame(input);
		}
		void Type(const std::string& ascii)
		{
			WuiInputState input;
			input.TextInput.assign(ascii.begin(), ascii.end());
			FIELD_CHECK(!Frame(input));
		}
		void List()
		{
			FIELD_CHECK(!Open() && !Click(Id) && Open());
			FIELD_CHECK(Node(Sub("asset.search")).Focused && Context.IsTextInputActive());
			FIELD_CHECK(WuiTextFocus::Get().BlocksKey(KeyCodes::KP1));
		}
		void Cancel()
		{
			FIELD_CHECK(Open() && !Key(KeyCodes::Escape) && !Frame());
			FIELD_CHECK(!Open() && !Context.IsTextInputActive() && !WuiTextFocus::Get().BlocksShortcuts());
		}
		bool Paste(const std::string& text)
		{
			Clipboard = text;
			FIELD_CHECK(!Click(Id, 1) && Open());
			return Click(Sub("paste"));
		}
	};

	void SearchAndPreview(Field& field, const ProjectCopy& project)
	{
		FIELD_CHECK(field.Node(field.Id).Value == hud);
		for (const auto key : {KeyCodes::Enter, KeyCodes::Space})
		{
			field.Context.SetFocus(field.Id);
			WuiInputState activation;
			activation.KeyPressed = {key};
			if (key == KeyCodes::Space) activation.TextInput = {' '};
			FIELD_CHECK(!field.Frame(activation) && field.Open());
			field.Type("world");
			const auto search = field.Node(field.Sub("asset.search"));
			FIELD_CHECK(search.Focused && search.Value == "world" && field.Value == hud);
			field.Cancel();
		}
		field.List();
		FIELD_CHECK(field.Node(field.Choice(hud)).Kind == "asset-option");
		FIELD_CHECK(field.Node(field.Choice(worldHud)).HitRect.Y > 64);
		field.Type("HUD");
		WuiInputState space;
		space.KeyPressed = { KeyCodes::Space };
		space.TextInput = { ' ' };
		FIELD_CHECK(!field.Frame(space));
		FIELD_CHECK(field.Node(field.Sub("asset.search")).Value == "HUD ");
		field.Type("world");
		FIELD_CHECK(field.Node(field.Sub("asset.search")).Value == "HUD world");
		FIELD_CHECK(!field.Find(field.Choice(hud)) && !field.Find(field.Choice(menu)));
		FIELD_CHECK(field.Node(field.Choice(worldHud)).Value == worldHud);
		FIELD_CHECK(!field.Key(KeyCodes::Down) && !field.Key(KeyCodes::Space) && !field.Frame());
		FIELD_CHECK(field.Node(field.Sub("use")).Enabled);
		FIELD_CHECK(field.Node(field.Sub("inspection")).Kind == "label");
		FIELD_CHECK(field.Value == hud && !fs::exists(project.Preferences));
		FIELD_CHECK(!field.Key(KeyCodes::Escape) && !field.Frame() && field.Open());
		FIELD_CHECK(field.Node(field.Sub("asset.search")).Value == "HUD world");
		FIELD_CHECK(field.Key(KeyCodes::Enter) && !field.Open() && !field.Frame());
		FIELD_CHECK(field.Value == worldHud && field.Node(field.Id).Value == worldHud);
		FIELD_CHECK(!WuiTextFocus::Get().BlocksShortcuts());
		FIELD_CHECK(project.ReadPreferences()["recent"].as<std::vector<std::string>>() ==
			std::vector<std::string>{ worldHud });

		field.Value = hud;
		FIELD_CHECK(!field.Frame() && field.Node(field.Id).Value == hud);
		field.List();
		const auto row = field.Node(field.Choice(menu)).HitRect;
		FIELD_CHECK(!field.Click(field.Sub("grid")));
		FIELD_CHECK(field.Node(field.Choice(menu)).HitRect.H > row.H);
		FIELD_CHECK(project.ReadPreferences()["grid"].as<bool>());
		FIELD_CHECK(!field.Click(field.Sub("list")));
		FIELD_CHECK(field.Node(field.Choice(menu)).HitRect.H == row.H);
		FIELD_CHECK(!field.Click(field.Choice(menu), 1) && !field.Click(field.Sub("favorite")));
		FIELD_CHECK(field.Value == hud && field.Open());
		const auto saved = project.ReadPreferences();
		FIELD_CHECK(saved["favorites"].as<std::vector<std::string>>() == std::vector<std::string>{ menu });
		FIELD_CHECK(saved["recent"].as<std::vector<std::string>>() == std::vector<std::string>{ worldHud });
		FIELD_CHECK(!saved["grid"].as<bool>());
		FIELD_CHECK(!field.Click(field.Sub("filters")));
		FIELD_CHECK(!field.Click(field.Sub("filter:" + Tr("asset.field.favorites", "Favorites"))));
		FIELD_CHECK(field.Find(field.Choice(menu)) && !field.Find(field.Choice(worldHud)));
		FIELD_CHECK(!field.Click(field.Sub("filters")));
		FIELD_CHECK(!field.Click(field.Sub("filter:" + Tr("asset.field.recent", "Recently used"))));
		FIELD_CHECK(!field.Find(field.Choice(menu)) && field.Find(field.Choice(worldHud)));
		field.Cancel();
	}

	void ContextAndValidation(Field& field, const ProjectCopy& project)
	{
		FIELD_CHECK(!field.Click(field.Id, 1) && !field.Click(field.Sub("copy")));
		FIELD_CHECK(!field.Open() && field.Clipboard == hud);
		FIELD_CHECK(!field.Click(field.Id, 1) && !field.Click(field.Sub("reveal")));
		FIELD_CHECK(field.Host.Revealed == hud && !field.Open());
		field.Value = "assets\\ui\\hud.wui";
		FIELD_CHECK(!field.Frame() && field.Node(field.Id).Value == field.Value);
		FIELD_CHECK(!field.Click(field.Id, 1) && !field.Click(field.Sub("copy")));
		FIELD_CHECK(field.Clipboard == hud && field.Value == "assets\\ui\\hud.wui");
		field.Value = hud;
		FIELD_CHECK(!field.Frame());
		for (const auto* path : { "ui/../ui/main_menu.wui", "input.weinput", "ui/deleted.wui",
			"#garbage", "assets/", "ui/hud.wui#" })
		{
			FIELD_CHECK(!field.Paste(path) && field.Open());
			FIELD_CHECK(field.Value == hud && field.Node(field.Id).Value == hud);
			field.Cancel();
		}
		FIELD_CHECK(!field.Click(field.Id, 1) && !field.Click(field.Sub("edit")));
		FIELD_CHECK(field.Node(field.Sub("asset.path")).Focused && !field.Key(KeyCodes::A, true));
		field.Type("ui/missing.wui");
		FIELD_CHECK(field.Node(field.Sub("asset.path")).Value == "ui/missing.wui");
		FIELD_CHECK(!field.Click(field.Sub("apply")) && field.Open() && field.Value == hud);
		FIELD_CHECK(!field.Key(KeyCodes::A, true));
		field.Type("#garbage");
		FIELD_CHECK(field.Node(field.Sub("asset.path")).Value == "#garbage");
		FIELD_CHECK(!field.Click(field.Sub("apply")) && field.Open() && field.Value == hud);
		field.Cancel();

		std::vector<std::string> checked;
		field.Options.ValidateCommit = [&](const std::string& path) { checked.push_back(path); return false; };
		field.List();
		field.Type("main");
		FIELD_CHECK(checked.empty());
		FIELD_CHECK(!field.Click(field.Choice(menu)) && field.Open() && field.Value == hud);
		FIELD_CHECK(checked == std::vector<std::string>{ menu });
		field.Options.ValidateCommit = {};
		field.Cancel();
		FIELD_CHECK(project.ReadPreferences()["recent"].as<std::vector<std::string>>() ==
			std::vector<std::string>{ worldHud });
		FIELD_CHECK(field.Paste("assets\\ui\\main_menu.wui") && field.Node(field.Id).Value == menu);
		field.Options.AllowClear = false;
		FIELD_CHECK(!field.Click(field.Id, 1) && !field.Node(field.Sub("clear")).Enabled);
		field.Cancel();
		field.Options.AllowClear = true;
	}

	void TargetLifetime(Field& field, const ProjectCopy& project)
	{
		field.List();
		const auto candidate = field.Center(field.Choice(worldHud));
		FIELD_CHECK(!field.Point(candidate, true));
		field.Options.Owner = "different target, same field id";
		FIELD_CHECK(!field.Point(candidate, false) && !field.Open() && field.Value == menu);
		FIELD_CHECK(!field.Frame() && !WuiTextFocus::Get().BlocksShortcuts());
		field.List();
		++field.Object;
		FIELD_CHECK(!field.Frame() && !field.Open() && field.Value == menu);
		field.List();
		field.Value = hud;
		FIELD_CHECK(!field.Frame() && !field.Open() && field.Node(field.Id).Value == hud);
		field.List();
		field.Visible = false;
		FIELD_CHECK(!field.Frame() && !field.Open() && !field.Find(field.Id));
		field.Visible = true;
		field.Options.Enabled = false;
		FIELD_CHECK(!field.Frame() && !field.Node(field.Id).Enabled && field.Value == hud);
		field.Options.Enabled = true;
		field.Host.BridgeEnabled = true;
		FIELD_CHECK(!field.Frame());
		const auto screen = field.Host.ScreenOrigin + field.Center(field.Id) * UiScale();
		auto& bridge = Editor::AssetDropBridge::Get();
		const auto& window = field.Context.WindowKey();
		FIELD_CHECK(!bridge.DeliverFromScreen("float:cover", screen.x, screen.y, "file:" + worldHud));
		const auto hit = field.Node(field.Id).HitRect;
		bridge.Register("float:cover", {"front", "asset-field", "test", "file:",
			field.Host.ScreenOrigin.x + hit.X * UiScale(), field.Host.ScreenOrigin.y + hit.Y * UiScale(),
			hit.W * UiScale(), hit.H * UiScale()});
		FIELD_CHECK(bridge.DeliverFromScreen("float:cover", screen.x, screen.y, "file:" + worldHud));
		Editor::AssetDropBridge::Drop drop;
		FIELD_CHECK(bridge.TakeDrop("front", "asset-field", "test", &drop) && drop.Window == "float:cover");
		FIELD_CHECK(!field.Frame() && field.Value == hud);
		FIELD_CHECK(bridge.DeliverFromScreen(window, screen.x, screen.y, "file:" + worldHud));
		field.Host.BridgeEnabled = false;
		FIELD_CHECK(!field.Frame() && field.Value == hud && !bridge.PendingCount());
		field.Host.BridgeEnabled = true;
		FIELD_CHECK(!field.Frame() && !bridge.DeliverFromScreen("float:cover", screen.x, screen.y, "file:" + worldHud));
		FIELD_CHECK(bridge.DeliverFromScreen(window, screen.x, screen.y, "file:" + worldHud));
		FIELD_CHECK(field.Frame() && field.Value == worldHud && !field.Frame());
		FIELD_CHECK(field.Node(field.Id).Value == worldHud);
		field.Host.BridgeEnabled = false;

		// The user can rename a real file between painting the row and selecting it.
		field.List();
		fs::rename(project.Assets / menu, project.Assets / "ui/renamed.wui");
		FIELD_CHECK(!field.Click(field.Choice(menu)) && field.Value == worldHud && field.Open());
		field.Cancel();
		search::Invalidate();
		const auto index = WaitForIndex();
		FIELD_CHECK(!index->Find(menu) && index->Find("ui/renamed.wui"));
		field.List();
		FIELD_CHECK(!field.Find(field.Choice(menu)) && field.Find(field.Choice("ui/renamed.wui")));
		field.Cancel();
	}

	void AtlasAndSprite(Field& field, const ProjectCopy& project)
	{
		field.Value = hero;
		field.Sprite = "hero_idle";
		field.Options.Extensions = ".watlas|.wtex";
		field.Options.Sprite = &field.Sprite;
		field.Options.AllowEngine = false;
		FIELD_CHECK(!field.Frame());
		// Hold a candidate open while an external author re-exports the real atlas.
		field.List();
		field.Type("slice_12");
		const auto lastWrite = fs::last_write_time(project.Assets / dungeon);
		fs::last_write_time(project.Assets / dungeon, lastWrite + std::chrono::seconds(2));
		FIELD_CHECK(!field.Click(field.Choice(dungeon + "#slice_12")) && field.Open());
		FIELD_CHECK(field.Value == hero && field.Sprite == "hero_idle");
		field.Cancel();
		WaitForIndex();
		field.List();
		field.Type("dungeon slice_12");
		const auto key = dungeon + "#slice_12";
		FIELD_CHECK(field.Node(field.Choice(key)).Label == "slice_12");
		FIELD_CHECK(field.Value == hero && field.Sprite == "hero_idle");
		FIELD_CHECK(field.Click(field.Choice(key)) && !field.Open());
		FIELD_CHECK(field.Node(field.Id).Value == dungeon && field.Sprite == "slice_12");
		FIELD_CHECK(project.ReadPreferences()["recent"][0].as<std::string>() == key);
		FIELD_CHECK(!field.Click(field.Id, 1) && !field.Click(field.Sub("copy")) && field.Clipboard == key);
		FIELD_CHECK(!field.Paste(dungeon + "#hero_idle") && field.Value == dungeon && field.Sprite == "slice_12");
		field.Cancel();
		FIELD_CHECK(!field.Paste("#garbage") && field.Value == dungeon && field.Sprite == "slice_12");
		field.Cancel();
		FIELD_CHECK(!field.Paste(rock) && field.Value == dungeon && field.Sprite == "slice_12");
		field.Cancel();
		FIELD_CHECK(field.Paste(tiles) && field.Value == tiles && field.Sprite.empty());
		FIELD_CHECK(!field.Paste(hero) && field.Open() && field.Value == tiles && field.Sprite.empty());
		FIELD_CHECK(field.Click(field.Choice(hero + "#hero_walk")) && field.Value == hero && field.Sprite == "hero_walk");
		FIELD_CHECK(!field.Click(field.Id, 1) && field.Click(field.Sub("clear")));
		FIELD_CHECK(field.Value.empty() && field.Sprite.empty() && field.Node(field.Id).Value.empty());

		field.Options.Sprite = nullptr;
		field.Options.BoundAtlas = hero;
		field.Value = "hero_walk";
		FIELD_CHECK(!field.Frame());
		FIELD_CHECK(!field.Paste(key) && field.Value == "hero_walk");
		field.Cancel();
		FIELD_CHECK(!field.Paste("#garbage") && field.Value == "hero_walk");
		field.Cancel();
		field.List();
		FIELD_CHECK(!field.Find(field.Choice(dungeon + "#slice_0")));
		FIELD_CHECK(field.Click(field.Choice(hero + "#hero_jump")));
		FIELD_CHECK(field.Value == "hero_jump" && field.Node(field.Id).Value == "hero_jump");
	}

	void ProjectSwitchDuringIndexing(const ProjectCopy& project)
	{
		// Reuse the real atlas under different project-relative names to exercise
		// disambiguation, cancellation and publication of a complete snapshot.
		const auto other = project.Root / "other" / "assets";
		fs::create_directories((other / tiles).parent_path());
		fs::copy_file(project.Assets / tiles, other / tiles);
		constexpr int copies = 36;
		for (int i = 0; i < copies; ++i)
		{
			const auto folder = other / ("pack" + std::to_string(i));
			fs::create_directories(folder);
			fs::copy_file(project.Assets / dungeon, folder / fs::path(dungeon).filename());
		}
		Paths::SetAssetRootOverride(other);
		const auto loading = search::Current();
		FIELD_CHECK(loading.Pending && !loading.Data);
		Paths::SetAssetRootOverride(project.Assets);
		const auto original = WaitForIndex();
		FIELD_CHECK(original->Find(hud) && !original->Find("pack0/dungeon_atlas.watlas"));
		Paths::SetAssetRootOverride(other);
		const auto full = WaitForIndex();
		FIELD_CHECK(!full->Find(hud) && full->Find(tiles));
		std::unordered_set<std::string> sources;
		for (const auto& row : full->Rows)
			if (row.Item.Sprite == "slice_12")
				sources.insert(row.Item.Source);
		FIELD_CHECK(sources.size() == copies);
		search::Invalidate();
		FIELD_CHECK(WaitForIndex() == full);
		Paths::SetAssetRootOverride(project.Assets);
		FIELD_CHECK(WaitForIndex()->Find(hud));
	}
}

void RunAssetReferenceFieldTests()
{
	ProjectCopy project;
	project.Prepare();
	const auto snapshot = WaitForIndex();
	const auto* atlas = snapshot->Find(dungeon);
	FIELD_CHECK(atlas && atlas->Texture == tiles && atlas->Width == 256 && atlas->Height == 256);
	FIELD_CHECK(atlas->Slices.size() == 16 && atlas->Slices[12].Name == "slice_12");
	FIELD_CHECK(atlas->Slices[12].X == 0 && atlas->Slices[12].Y == 192);
	FIELD_CHECK(snapshot->Find(rock) && snapshot->Find(rock)->Engine);
	Field field;
	SearchAndPreview(field, project);
	ContextAndValidation(field, project);
	TargetLifetime(field, project);
	AtlasAndSprite(field, project);
	ProjectSwitchDuringIndexing(project);
	std::printf("[PASS] RunAssetReferenceFieldTests\n");
}
