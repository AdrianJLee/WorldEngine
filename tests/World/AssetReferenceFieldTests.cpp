#include "WUI/Common/AssetReferenceField.h"
#include "WUI/Common/AssetFavoritesService.h"
#include "WUI/Common/AssetSearchIndex.h"
#include "WUI/Common/EditorPanel.h"
#include "World/Core/KeyCodes.h"
#include "World/Utils/Paths.h"
#include "World/WUI/WuiAccessibility.h"
#include "World/WUI/WuiLocalization.h"

#include <yaml-cpp/yaml.h>

#include <algorithm>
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
		std::string Revealed, Opened;
		bool RevealOk = true;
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
		void OpenAsset(const std::string& path) override { Opened = path; }
		bool RevealAssetInContentBrowser(const std::string& path) override { Revealed = path; return RevealOk; }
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
		glm::vec2 Viewport { 820, 540 };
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
			input.ViewportSize = Viewport;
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
			if (button == 1)
				FIELD_CHECK(WuiAccessibility::Get().CanInvoke(Node(id), position, button));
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
		FIELD_CHECK(!saved["favorites"] && Editor::AssetFavoritesService::Get().Contains(menu));
		FIELD_CHECK(saved["recent"].as<std::vector<std::string>>() == std::vector<std::string>{ worldHud });
		FIELD_CHECK(!saved["grid"].as<bool>());
		FIELD_CHECK(!field.Click(field.Sub("filters")));
		FIELD_CHECK(!field.Click(field.Sub("filter:favorites")));
		FIELD_CHECK(field.Find(field.Choice(menu)) && !field.Find(field.Choice(worldHud)));
		FIELD_CHECK(!field.Click(field.Sub("filters")));
		FIELD_CHECK(!field.Click(field.Sub("filter:recent")));
		FIELD_CHECK(!field.Find(field.Choice(menu)) && field.Find(field.Choice(worldHud)));
		field.Cancel();
	}

	void SharedFavorites(Field& field, const ProjectCopy& project)
	{
		auto& favorites = Editor::AssetFavoritesService::Get();
		const auto group = favorites.CreateGroup("Layouts");
		FIELD_CHECK(!group.empty() && favorites.Move(menu, group, 0));
		FIELD_CHECK(favorites.Add("ui", true, group));
		// Test a real folder and a real but incompatible file from this project.
		FIELD_CHECK(favorites.Add(tiles, false, group));
		field.List();
		const auto star = field.Sub("star:" + worldHud);
		FIELD_CHECK(field.Node(star).Value == "off");
		FIELD_CHECK(!field.Click(star) && favorites.Contains(worldHud));
		FIELD_CHECK(field.Node(star).Value == "on" && field.Open() && field.Value == hud);
		FIELD_CHECK(!field.Click(field.Sub("grid")) && !field.Click(star));
		FIELD_CHECK(!favorites.Contains(worldHud) && field.Node(star).Value == "off");
		FIELD_CHECK(!field.Click(field.Sub("list")) && !field.Click(field.Sub("favorites")));
		FIELD_CHECK(field.Node(field.Sub("favorites")).Value == "on");
		FIELD_CHECK(!field.Find(field.Choice(worldHud)) && field.Find(field.Choice(menu)) && !field.Find(field.Choice(tiles)));
		// The same backing service is changed by the browser or another window.
		FIELD_CHECK(favorites.Add(worldHud) && !field.Frame() && field.Node(star).Value == "on");
		FIELD_CHECK(!field.Click(field.Sub("groups")));
		const auto filter = field.Sub("filter:group:" + group);
		FIELD_CHECK(field.Node(filter).Label == "Layouts");
		FIELD_CHECK(favorites.RenameGroup(group, "Screens") && !field.Frame());
		FIELD_CHECK(field.Node(filter).Label == "Screens" && !field.Click(filter));
		FIELD_CHECK(!field.Find(field.Choice(worldHud)) && field.Find(field.Choice(menu)));
		FIELD_CHECK(field.Node(field.Sub("reset")).Label == "Screens");
		FIELD_CHECK(field.Node(field.Choice("ui")).Kind == "asset-folder" && !field.Click(field.Choice("ui")));
		FIELD_CHECK(field.Open() && field.Value == hud && field.Find(field.Choice(worldHud)) && !field.Find(field.Choice(tiles)));
		FIELD_CHECK(!field.Click(field.Sub("reset")) && field.Node(field.Sub("reset")).Label == "Screens");
		FIELD_CHECK(!field.Click(field.Sub("groups")) && !field.Click(field.Sub("filter:ungrouped")));
		FIELD_CHECK(field.Find(field.Choice(worldHud)) && !field.Find(field.Choice(menu)));
		FIELD_CHECK(!field.Click(field.Sub("favorites")) && field.Find(field.Choice(menu)));
		field.Type("world");
		FIELD_CHECK(!field.Click(field.Sub("filters")));
		const auto projectRow = field.Center(field.Sub("filter:project"));
		const auto engineRow = field.Center(field.Sub("filter:engine"));
		FIELD_CHECK(!field.Point(projectRow, true) && !field.Point(engineRow, false));
		FIELD_CHECK(field.Find(field.Sub("filter:project")) && !field.Find(field.Sub("asset.search")));
		FIELD_CHECK(!field.Click(field.Sub("filter:project")));
		const auto search = field.Node(field.Sub("asset.search"));
		FIELD_CHECK(search.Focused && search.Value == "world" && field.Context.IsTextInputActive());
		FIELD_CHECK(field.Find(field.Choice(worldHud)) && !field.Find(field.Choice(hud)));
		field.Cancel();
		FIELD_CHECK(project.ReadPreferences()["recent"].as<std::vector<std::string>>() == std::vector<std::string>{worldHud});
	}

	void MenuActions(Field& field)
	{
		field.Context.SetFocus(field.Id);
		WuiInputState menuInput;
		menuInput.Shift = true;
		menuInput.KeyPressed = { KeyCodes::F10 };
		FIELD_CHECK(!field.Frame(menuInput) && field.Open() && !field.Frame());
		FIELD_CHECK(field.Node(field.Sub("open")).Focused);
		const auto title = field.Node(field.Sub("menu.title"));
		FIELD_CHECK(title.Label == "hud" && title.Value.find(hud) != std::string::npos);
		FIELD_CHECK(!field.Key(KeyCodes::Space) && !field.Frame());
		FIELD_CHECK(field.Node(field.Sub("inspection")).Kind == "label" && field.Host.Opened.empty());
		field.Cancel();
		FIELD_CHECK(!field.Click(field.Id, 1) && !field.Key(KeyCodes::Enter) && !field.Frame());
		FIELD_CHECK(!field.Open() && field.Host.Opened == hud && field.Value == hud);
		FIELD_CHECK(!field.Click(field.Id, 1) && !field.Key(KeyCodes::C, true) && !field.Frame());
		FIELD_CHECK(!field.Open() && field.Clipboard == hud);
		field.Host.RevealOk = false;
		FIELD_CHECK(!field.Click(field.Id, 1) && !field.Click(field.Sub("reveal")));
		FIELD_CHECK(field.Open() && !field.Node(field.Sub("error")).Label.empty());
		field.Host.RevealOk = true;
		field.Cancel();
		field.Value.clear();
		FIELD_CHECK(!field.Frame() && !field.Click(field.Id, 1));
		for (const auto* inapplicable : {"inspect", "open", "copy", "favorite", "clear", "reveal"})
			FIELD_CHECK(!field.Find(field.Sub(inapplicable)));
		FIELD_CHECK(field.Node(field.Sub("paste")).Enabled && field.Node(field.Sub("edit")).Enabled);
		field.Cancel();
		field.Value = "ui/deleted.wui";
		FIELD_CHECK(!field.Frame() && !field.Click(field.Id, 1));
		FIELD_CHECK(!field.Find(field.Sub("open")) && !field.Find(field.Sub("inspect")) && !field.Find(field.Sub("reveal")));
		FIELD_CHECK(field.Node(field.Sub("copy")).Enabled && field.Node(field.Sub("clear")).Enabled);
		field.Cancel();
		field.Value = hud;
		// Keyboard navigation must scroll the active row fully into the presented viewport.
		const auto viewport = field.Viewport;
		field.Viewport = { 268, 216 };
		FIELD_CHECK(!field.Frame() && !field.Click(field.Id, 1) && !field.Key(KeyCodes::End));
		const auto clear = field.Node(field.Sub("clear"));
		FIELD_CHECK(clear.Focused && clear.HitRect.H == clear.Rect.H);
		FIELD_CHECK(clear.HitRect.X >= 0 && clear.HitRect.X + clear.HitRect.W <= field.Viewport.x);
		FIELD_CHECK(clear.HitRect.Y + clear.HitRect.H <= field.Viewport.y && field.Value == hud);
		field.Cancel();
		field.Viewport = viewport;
		FIELD_CHECK(!field.Frame());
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

	void ReplacedAssets(Field& field, const ProjectCopy& project)
	{
		// Alternate two different real layouts while preserving the last-write time.
		// A path-only or timestamp-only guard would accept the wrong document.
		const std::string key = "ui/reexport.wui";
		const auto file = project.Assets / key;
		FIELD_CHECK(fs::copy_file(project.Assets / hud, file));
		const auto stamp = fs::last_write_time(file);
		const auto refresh = [&] {
			search::Invalidate();
			const auto snapshot = WaitForIndex();
			const auto* record = snapshot->Find(key);
			FIELD_CHECK(record && record->Stamp == stamp.time_since_epoch().count() && record->Size == fs::file_size(file));
			return snapshot;
		};
		const auto replace = [&] {
			const auto size = fs::file_size(file);
			const auto& replacement = size == fs::file_size(project.Assets / hud) ? worldHud : hud;
			FIELD_CHECK(fs::copy_file(project.Assets / replacement, file, fs::copy_options::overwrite_existing));
			fs::last_write_time(file, stamp);
			FIELD_CHECK(fs::last_write_time(file) == stamp && fs::file_size(file) != size);
		};
		const auto list = [&] {
			refresh();
			field.List();
			field.Type("reexport");
			FIELD_CHECK(field.Node(field.Choice(key)).Value == key);
		};
		const auto blocked = [&] {
			FIELD_CHECK(field.Open() && field.Value == menu && !field.Node(field.Sub("error")).Label.empty());
		};
		auto& favorites = Editor::AssetFavoritesService::Get();
		list();
		replace();
		FIELD_CHECK(!field.Click(field.Choice(key)));
		blocked();
		field.Cancel();
		for (const auto action : { KeyCodes::Enter, KeyCodes::Space })
		{
			list();
			FIELD_CHECK(!field.Key(KeyCodes::Down));
			replace();
			FIELD_CHECK(!field.Key(action) && !field.Frame() && !field.Find(field.Sub("inspection")));
			blocked();
			field.Cancel();
		}

		list();
		replace();
		FIELD_CHECK(!field.Click(field.Sub("star:" + key)) && !favorites.Contains(key));
		blocked();
		field.Cancel();
		// A star pressed on the old version must not toggle the replacement
		// even if its new index record is already available on pointer-up.
		list();
		const auto star = field.Center(field.Sub("star:" + key));
		FIELD_CHECK(!field.Point(star, true));
		replace();
		refresh();
		FIELD_CHECK(!field.Point(star, false) && !favorites.Contains(key));
		field.Cancel();

		field.Host.Opened.clear();
		field.Host.Revealed.clear();
		field.Clipboard = "unchanged";
		for (const auto* action : {"copy", "favorite", "open", "reveal", "inspect"})
		{
			list();
			FIELD_CHECK(!field.Click(field.Choice(key), 1));
			replace();
			FIELD_CHECK(!field.Click(field.Sub(action)));
			blocked();
			FIELD_CHECK(field.Clipboard == "unchanged" && !favorites.Contains(key));
			FIELD_CHECK(field.Host.Opened.empty() && field.Host.Revealed.empty() && !field.Find(field.Sub("inspection")));
			FIELD_CHECK(!field.Key(KeyCodes::Escape) && !field.Frame());
			field.Cancel();
		}
		for (bool refreshBeforeUse : {false, true})
		{
			list();
			FIELD_CHECK(!field.Click(field.Choice(key), 1) && !field.Click(field.Sub("inspect")));
			FIELD_CHECK(field.Node(field.Sub("use")).Enabled && field.Find(field.Sub("inspection")));
			replace();
			if (refreshBeforeUse) { refresh(); FIELD_CHECK(!field.Frame()); }
			else FIELD_CHECK(!field.Click(field.Sub("use")));
			blocked();
			FIELD_CHECK(!field.Node(field.Sub("use")).Enabled && !field.Find(field.Sub("inspection")));
			FIELD_CHECK(!field.Key(KeyCodes::Escape) && !field.Frame());
			field.Cancel();
		}

		// Refresh while a field menu is open. It must not acquire the replacement's
		// identity, even when the menu command is issued by a keyboard shortcut.
		refresh();
		field.Value = key;
		FIELD_CHECK(!field.Frame() && !field.Click(field.Id, 1));
		replace();
		const auto indexed = refresh();
		FIELD_CHECK(!field.Frame() && !field.Node(field.Sub("open")).Enabled);
		FIELD_CHECK(!field.Node(field.Sub("copy")).Enabled && !field.Node(field.Sub("favorite")).Enabled);
		FIELD_CHECK(!field.Key(KeyCodes::C, true) && field.Clipboard == "unchanged" && field.Value == key);
		field.Cancel();

		// A new explicitly entered path isn't a stale selection. It can be
		// pasted without waiting for the next asynchronous publication.
		const std::string fresh = "ui/just-created.wui";
		FIELD_CHECK(!indexed->Find(fresh) && fs::copy_file(project.Assets / hud, project.Assets / fresh));
		FIELD_CHECK(field.Paste(fresh) && field.Node(field.Id).Value == fresh);
		// Publishing metadata for this reference is not a different editor
		// binding. The first click must survive a scan between press and release.
		const auto fieldCenter = field.Center(field.Id);
		const auto generation = field.Node(field.Id).Generation;
		FIELD_CHECK(!field.Point(fieldCenter, true));
		search::Invalidate();
		FIELD_CHECK(WaitForIndex()->Find(fresh));
		FIELD_CHECK(!field.Point(fieldCenter, false) && field.Open() && !field.Frame());
		FIELD_CHECK(field.Node(field.Id).Generation == generation && field.Node(field.Sub("asset.search")).Focused);
		field.Cancel();
		field.Value = menu;
		FIELD_CHECK(!field.Frame() && fs::remove(file) && fs::remove(project.Assets / fresh));
		search::Invalidate();
		WaitForIndex();
	}

	void TargetLifetime(Field& field, const ProjectCopy& project)
	{
		// Insert a real layout ahead of the other rows, keyboard-select it, and remove
		// it through a published index refresh. Enter must not bind its replacement.
		const std::string first = "ui/00-first.wui";
		FIELD_CHECK(fs::copy_file(project.Assets / hud, project.Assets / first));
		search::Invalidate();
		FIELD_CHECK(WaitForIndex()->Find(first));
		field.List();
		FIELD_CHECK(!field.Key(KeyCodes::Down) && field.Find(field.Choice(first)));
		FIELD_CHECK(fs::remove(project.Assets / first));
		search::Invalidate();
		FIELD_CHECK(!WaitForIndex()->Find(first));
		FIELD_CHECK(!field.Key(KeyCodes::Enter) && field.Open() && field.Value == menu);
		FIELD_CHECK(!field.Node(field.Sub("error")).Label.empty());
		field.Cancel();

		// Re-exporting a file at the same logical path must also cancel a held action.
		field.List();
		const auto held = field.Center(field.Choice(worldHud));
		FIELD_CHECK(!field.Point(held, true));
		const auto oldTime = fs::last_write_time(project.Assets / worldHud);
		fs::last_write_time(project.Assets / worldHud, oldTime + std::chrono::seconds(2));
		search::Invalidate();
		FIELD_CHECK(WaitForIndex()->Find(worldHud)->Stamp != oldTime.time_since_epoch().count());
		FIELD_CHECK(!field.Point(held, false) && field.Open() && field.Value == menu);
		field.Cancel();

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
		FIELD_CHECK(!field.Click(field.Sub("star:" + key)) && Editor::AssetFavoritesService::Get().Contains(key));
		FIELD_CHECK(!Editor::AssetFavoritesService::Get().Contains(dungeon));
		FIELD_CHECK(!field.Click(field.Sub("favorites")) && field.Find(field.Choice(key)));
		FIELD_CHECK(field.Click(field.Choice(key)) && !field.Open());
		FIELD_CHECK(field.Node(field.Id).Value == dungeon && field.Sprite == "slice_12");
		FIELD_CHECK(project.ReadPreferences()["recent"][0].as<std::string>() == key);
		FIELD_CHECK(!field.Click(field.Id, 1));
		FIELD_CHECK(field.Node(field.Sub("menu.title")).Label == "slice_12 · dungeon_atlas");
		FIELD_CHECK(!field.Click(field.Sub("open")) && field.Host.Opened == key && !field.Open());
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
		field.Host.BridgeEnabled = true;
		FIELD_CHECK(!field.Frame());
		const auto drop = [&](const std::string& reference) {
			const auto position = field.Host.ScreenOrigin + field.Center(field.Id) * UiScale();
			FIELD_CHECK(Editor::AssetDropBridge::Get().DeliverFromScreen(field.Context.WindowKey(),
				position.x, position.y, "file:" + reference));
			return field.Frame();
		};
		FIELD_CHECK(drop(hero + "#hero_walk") && !field.Frame());
		FIELD_CHECK(field.Value == "hero_walk" && field.Node(field.Id).Value == "hero_walk");
		FIELD_CHECK(!drop(key) && field.Open() && field.Value == "hero_walk");
		field.Cancel();
		field.Host.BridgeEnabled = false;
	}

	void FavoriteIdentity(Field& field, const ProjectCopy& project)
	{
		// Preserve every file attribute used by the search snapshot. Only the
		// saved material ID distinguishes these two complete template assets.
		const auto source = fs::path("templates/project-example/assets/materials");
		const auto ceramic = source / "pbr_ceramic_white.wmat", gold = source / "pbr_gold_mirror.wmat";
		FIELD_CHECK(YAML::LoadFile(ceramic.string())["AssetId"].as<std::string>() !=
			YAML::LoadFile(gold.string())["AssetId"].as<std::string>());
		const auto size = std::max(fs::file_size(ceramic), fs::file_size(gold));
		const std::string key = "materials/pbr_ceramic_white.wmat";
		const auto file = project.Assets / key;
		fs::create_directories(file.parent_path());
		const auto stamp = fs::last_write_time(ceramic);
		const auto replace = [&](const fs::path& material) {
			FIELD_CHECK(fs::copy_file(material, file, fs::copy_options::overwrite_existing));
			std::ofstream padding(file, std::ios::binary | std::ios::app);
			padding << std::string(size - fs::file_size(material), ' ');
			padding.close();
			fs::last_write_time(file, stamp);
			FIELD_CHECK(padding.good() && fs::file_size(file) == size && fs::last_write_time(file) == stamp);
		};
		replace(ceramic);
		auto& favorites = Editor::AssetFavoritesService::Get();
		FIELD_CHECK(favorites.Add(key));
		search::Invalidate();
		FIELD_CHECK(WaitForIndex()->Find(key));
		field.Options = {};
		field.Options.Extensions = ".wmat";
		field.Value.clear();
		field.Host.Opened.clear();
		FIELD_CHECK(!field.Frame());
		const auto list = [&](bool grouped) {
			replace(ceramic);
			FIELD_CHECK(favorites.ValidateTarget(key));
			field.List();
			field.Type("ceramic");
			FIELD_CHECK(!field.Click(field.Sub("favorites")));
			if (grouped)
				FIELD_CHECK(!field.Click(field.Sub("groups")) && !field.Click(field.Sub("filter:ungrouped")));
			FIELD_CHECK(field.Node(field.Choice(key)).Value == key);
		};
		const auto blocked = [&] {
			FIELD_CHECK(field.Open() && field.Value.empty() && field.Host.Opened.empty());
			FIELD_CHECK(favorites.Contains(key) && favorites.Missing(key));
			FIELD_CHECK(!field.Node(field.Sub("error")).Label.empty() && !field.Find(field.Sub("inspection")));
		};
		list(false);
		replace(gold);
		FIELD_CHECK(!favorites.Missing(key) && !field.Click(field.Choice(key)));
		blocked();
		FIELD_CHECK(!field.Find(field.Choice(key)));
		field.Cancel();
		for (const auto action : { KeyCodes::Enter, KeyCodes::Space })
		{
			list(true);
			FIELD_CHECK(!field.Key(KeyCodes::Down));
			replace(gold);
			FIELD_CHECK(!field.Key(action) && !field.Frame());
			blocked();
			field.Cancel();
		}
		for (const auto* action : { "open", "inspect", "favorite" })
		{
			list(false);
			FIELD_CHECK(!field.Click(field.Choice(key), 1));
			replace(gold);
			FIELD_CHECK(!field.Click(field.Sub(action)));
			blocked();
			FIELD_CHECK(!field.Key(KeyCodes::Escape) && !field.Frame());
			field.Cancel();
		}

		// The replacement is still a valid path when chosen independently.
		field.List();
		FIELD_CHECK(field.Click(field.Choice(key)) && field.Node(field.Id).Value == key);
		FIELD_CHECK(!field.Click(field.Id, 1) && !field.Click(field.Sub("open")) && field.Host.Opened == key);
		field.Value.clear();
		FIELD_CHECK(!field.Frame() && field.Paste(key) && field.Value == key && favorites.Missing(key));
		FIELD_CHECK(favorites.Add("materials", true));
		field.Value.clear();
		FIELD_CHECK(!field.Frame());
		field.List();
		FIELD_CHECK(!field.Click(field.Sub("favorites")) && !field.Click(field.Choice("materials")));
		FIELD_CHECK(field.Click(field.Choice(key)) && field.Value == key);
		FIELD_CHECK(favorites.Remove("materials") && favorites.Remove(key));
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
	SharedFavorites(field, project);
	MenuActions(field);
	ContextAndValidation(field, project);
	ReplacedAssets(field, project);
	TargetLifetime(field, project);
	AtlasAndSprite(field, project);
	FavoriteIdentity(field, project);
	ProjectSwitchDuringIndexing(project);
	std::printf("[PASS] RunAssetReferenceFieldTests\n");
}
