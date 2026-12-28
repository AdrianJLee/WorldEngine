#include "WUI/Modals/AssetPickerModal.h"
#include "WUI/Common/AssetFavoritesService.h"
#include "WUI/Common/AssetOpenService.h"
#include "WUI/Common/EditorPanel.h"
#include "World/Core/KeyCodes.h"
#include "World/Utils/Paths.h"
#include "World/WUI/WuiAccessibility.h"
#include "World/WUI/WuiWidgets.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <stdexcept>
#include <thread>

namespace
{
	using namespace World;
	using namespace World::Wui;
	namespace fs = std::filesystem;
	namespace search = World::Editor::AssetSearch;

#define PICK_CHECK(expr) do { if (!(expr)) throw std::runtime_error( \
	std::string("AssetPickerModalTests.cpp line ") + std::to_string(__LINE__) + ": " + #expr); } while (false)

	const std::string hud = "ui/hud.wui", worldHud = "ui/world_hud.wui";
	const std::string layout = "ui/showcase_actions.ui.luau";
	const std::string atlas = "textures/characters/hero_atlas.watlas";
	const std::string psd = "animation/mannequin_corrective.wpsd";
	const std::string sequence = "sequences/showcase_cinematic.wseq";
	const std::string theme = "engine/ui/themes/Ember.wuitheme";
	const std::string package = "engine/ui/themes/Ember.wuipackage";
	const std::string motion = "engine/animation/mannequin_locomotion.wmm";

	struct Project
	{
		const fs::path Root = fs::temp_directory_path() / ("we-modal-" +
			std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
		const fs::path Assets = Root / "assets", Engine = Root / "engine";
		const fs::path PreviousAssets = Paths::AssetRoot(), PreviousEngine = Paths::EngineContentRoot();
		const std::string PreviousLayout = std::getenv("WLD_WUI_LAYOUT_PATH") ? std::getenv("WLD_WUI_LAYOUT_PATH") : "";
		const bool Accessibility = WuiAccessibility::Get().Enabled();

		static void SetLayout(const std::string& path)
		{
#ifdef _WIN32
			_putenv_s("WLD_WUI_LAYOUT_PATH", path.c_str());
#else
			if (path.empty()) unsetenv("WLD_WUI_LAYOUT_PATH");
			else setenv("WLD_WUI_LAYOUT_PATH", path.c_str(), 1);
#endif
		}
		Project() { PICK_CHECK(fs::create_directory(Root)); }
		void Prepare()
		{
			for (const auto& path : { hud, worldHud, layout, atlas, psd, sequence, theme, package, motion,
				std::string("textures/characters/hero_spritesheet.wtex"), std::string("cloth/cape.wcloth") })
			{
				const bool engine = path.rfind("engine/", 0) == 0;
				const auto target = (engine ? Root : Assets) / path;
				const auto source = engine ? fs::path("Engine/content") / path.substr(7)
					: fs::path("templates/project-example/assets") / path;
				fs::create_directories(target.parent_path());
				PICK_CHECK(fs::copy_file(source, target));
			}
			// A literal nested mount prefix cannot be represented by the
			// logical key of a different file. Include a real same-name theme.
			fs::create_directories(Assets / "assets/ui");
			fs::create_directories(Assets / "engine/ui/themes");
			fs::create_directories(Engine / "content/ui");
			PICK_CHECK(fs::copy_file(Assets / worldHud, Assets / "assets" / hud));
			PICK_CHECK(fs::copy_file(Root / theme, Assets / theme));
			PICK_CHECK(fs::copy_file(Assets / hud, Engine / "content" / hud));
			SetLayout((Root / "layout.json").generic_u8string());
			Paths::SetAssetRootOverride(Assets);
			Paths::SetEngineContentRootOverride(Engine);
			WuiAccessibility::Get().SetEnabled(true);
		}
		~Project()
		{
			Paths::SetAssetRootOverride(PreviousAssets);
			Paths::SetEngineContentRootOverride(PreviousEngine);
			SetLayout(PreviousLayout);
			WuiAccessibility::Get().SetEnabled(Accessibility);
			std::error_code ec;
			fs::remove_all(Root, ec);
		}
	};

	void WaitForIndex()
	{
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
		for (;;)
		{
			const auto index = search::Current();
			PICK_CHECK(!index.Failed);
			if (!index.Pending && index.Data) return;
			PICK_CHECK(std::chrono::steady_clock::now() < deadline);
			std::this_thread::sleep_for(std::chrono::milliseconds(2));
		}
	}

	class Host final : public PanelHost
	{
	public:
		WuiTheme Style;
		CommandHistory History;
		SelectionFilter Filter;
		std::string Opened;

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
		void OpenAsset(const std::string& key) override { Opened = key; }
	};

	struct Harness
	{
		Host Editor;
		WuiContext Context;
		AssetPickerModal Picker;
		std::string Clipboard;
		glm::vec2 Viewport { 960, 720 };
		const WuiId Search = HashId("modal.asset_picker.search");
		const WuiId Favorites = HashId("modal.asset_picker.favorites");
		const WuiId Mode = HashId("modal.asset_picker.mode");
		const WuiId Clear = HashId("modal.asset_picker.clear");
		Harness()
		{
			Context.SetWindowKey("asset-modal-test");
			Context.SetPanelId("fixture.asset-modal");
			Context.SetDeferredPresentation(true);
			Context.SetClipboard = [this](std::string_view value) { Clipboard.assign(value); return true; };
		}
		void Frame(WuiInputState input = {})
		{
			input.ViewportSize = Viewport;
			Context.BeginFrame(input);
			if (Picker.IsOpen())
			{
				Context.SetModal(HashId("modal.asset_picker"));
				Picker.OnRender(Context, { 0, 0, Viewport.x, Viewport.y }, Editor);
			}
			else if (Context.Modal()) Context.ClearModal();
			Context.EndFrame();
			Context.PresentFrame(true);
		}
		void Open()
		{
			Editor.Opened.clear();
			// A localized or misleading title can never impose a PSD constraint.
			Picker.Open("Open assets (.wpsd)", AssetCategory::Unknown, {});
			Frame();
			Frame();
			PICK_CHECK(Context.Focus() == Search && Context.IsTextInputActive());
			PICK_CHECK(WuiTextFocus::Get().BlocksKey(KeyCodes::KP1));
		}
		static WuiId Item(const std::string& key) { return HashId("modal.asset_picker.item") ^ HashId(key.c_str()); }
		static WuiId Tab(BrowserAssetFilterBit bit) { return HashId("modal.asset_picker.tab") ^ static_cast<uint32_t>(bit); }
		static const WuiAccessNode* Find(WuiId id) { return WuiAccessibility::Get().Find(id); }
		static glm::vec2 Center(WuiId id)
		{
			const auto* node = Find(id);
			if (!node || !node->Enabled || !node->Visible || !node->Interactive)
				throw std::runtime_error("Missing interactive modal node " + std::to_string(id));
			const auto& r = node->HitRect;
			PICK_CHECK(r.W > 0 && r.H > 0);
			return { r.X + .5f * r.W, r.Y + .5f * r.H };
		}
		void Point(glm::vec2 position, bool down, int button = 0, bool twice = false)
		{
			WuiInputState input;
			input.MousePos = position;
			input.MouseClicked[button] = input.MouseDown[button] = down;
			input.MouseDoubleClicked[button] = down && twice;
			input.MouseReleased[button] = !down;
			Frame(input);
		}
		void Click(WuiId id, int button = 0, bool twice = false)
		{
			const auto position = Center(id);
			Point(position, true, button, twice);
			Point(position, false, button);
			Frame();
		}
		void Type(const std::string& chars)
		{
			WuiInputState input;
			input.TextInput.assign(chars.begin(), chars.end());
			Frame(input);
		}
		void Key(uint32_t key)
		{
			WuiInputState input;
			input.KeyPressed = { key };
			Frame(input);
			Frame();
		}
	};

	void MountAliases(const Project& project)
	{
		const auto index = search::Current();
		PICK_CHECK(index.Data && !index.Data->Find("assets/" + hud) && !index.Data->Find("engine/content/" + hud));
		const auto* primary = index.Data->Find(hud);
		const auto* builtin = index.Data->Find(theme);
		PICK_CHECK(primary && !primary->Engine && primary->Size == fs::file_size(project.Assets / hud));
		PICK_CHECK(builtin && builtin->Engine && fs::equivalent(search::DiskPath(builtin->Path), project.Root / theme));
		for (const auto& collision : { project.Assets / "assets" / hud, project.Assets / theme,
			project.Engine / "content" / hud })
		{
			Editor::AssetOpenTarget opened;
			std::string diagnostic;
			PICK_CHECK(!Editor::AssetOpenService::Resolve(collision.generic_u8string(), opened, diagnostic));
			PICK_CHECK(!diagnostic.empty() && opened.Logical.empty());
		}
	}

	void ResizeWithPopup(Harness& h)
	{
		const auto size = h.Viewport;
		for (const bool group : { false, true })
		{
			h.Open();
			if (group) h.Click(h.Favorites);
			const auto popup = HashId(group ? "modal.asset_picker.group" : "modal.asset_picker.type");
			h.Click(popup);
			PICK_CHECK(h.Context.IsPopupOpen(popup));
			h.Viewport = { 160, 132 };
			h.Frame();
			PICK_CHECK(!h.Context.HasOpenPopup() && h.Picker.IsOpen());
			if (group) h.Click(HashId("modal.asset_picker.close"));
			else h.Key(KeyCodes::Escape);
			PICK_CHECK(!h.Picker.IsOpen() && !h.Context.Modal() && h.Editor.Opened.empty());
			h.Viewport = size;
		}
	}

	void ReplacementWhilePicking(Harness& h, const Project& project)
	{
		const std::string key = "ui/picker_version.wui";
		const auto path = project.Assets / key;
		PICK_CHECK(fs::copy_file(project.Assets / hud, path));
		const auto stamp = fs::last_write_time(path);
		const auto replace = [&] {
			const auto size = fs::file_size(path);
			const auto& other = size == fs::file_size(project.Assets / hud) ? worldHud : hud;
			PICK_CHECK(fs::copy_file(project.Assets / other, path, fs::copy_options::overwrite_existing));
			fs::last_write_time(path, stamp);
			PICK_CHECK(fs::last_write_time(path) == stamp && fs::file_size(path) != size);
		};
		const auto refresh = [&] {
			search::Invalidate();
			WaitForIndex();
			const auto view = search::Current();
			const auto* file = view.Data->Find(key);
			PICK_CHECK(file && file->Size == fs::file_size(path));
		};
		refresh();
		auto& favorites = Editor::AssetFavoritesService::Get();
		const auto row = h.Item(key), star = row ^ HashId("asset.favorite");
		const auto menu = HashId("modal.asset_picker.context");
		h.Open();
		h.Type("picker_version");
		h.Clipboard = "unchanged";
		// A stale star cannot bookmark a replacement, even if it wasn't
		// selected and the action has no row cursor to validate against.
		replace();
		h.Click(star);
		PICK_CHECK(!favorites.Contains(key) && h.Picker.GetSelectedItem().empty());
		refresh();
		h.Frame();
		const auto pressed = h.Center(star);
		h.Point(pressed, true);
		replace();
		refresh();
		h.Point(pressed, false);
		h.Frame();
		PICK_CHECK(!favorites.Contains(key));
		for (const auto* action : { "star", "copy", "pick", "preview" })
		{
			h.Click(row, 1);
			PICK_CHECK(h.Context.IsPopupOpen(menu) && h.Picker.GetSelectedItem() == key);
			replace();
			h.Click(row ^ HashId(action));
			PICK_CHECK(h.Picker.IsOpen() && h.Editor.Opened.empty() && h.Picker.GetSelectedItem().empty());
			PICK_CHECK(!favorites.Contains(key) && h.Clipboard == "unchanged" && !h.Context.IsPopupOpen(menu));
			refresh();
			h.Frame();
		}
		// A refresh while a menu is open must close it without transferring
		// the old menu command to the new file at the same path.
		h.Click(row, 1);
		replace();
		refresh();
		h.Frame();
		PICK_CHECK(!h.Context.IsPopupOpen(menu) && h.Picker.GetSelectedItem().empty());
		h.Click(row, 1);
		h.Click(row ^ HashId("copy"));
		PICK_CHECK(h.Clipboard == key);
		h.Click(star);
		PICK_CHECK(favorites.Contains(key));
		h.Click(star);
		PICK_CHECK(!favorites.Contains(key));
		h.Key(KeyCodes::Escape);
		PICK_CHECK(!h.Picker.IsOpen() && fs::remove(path));
		search::Invalidate();
		WaitForIndex();
	}

	void FilteringAndSearch(Harness& h)
	{
		h.Open();
		const auto ui = h.Tab(BrowserAssetFilterBit::UI);
		const auto script = h.Tab(BrowserAssetFilterBit::Script);
		h.Point(h.Center(ui), true);
		h.Point(h.Center(script), false);
		h.Frame();
		PICK_CHECK(h.Find(h.Item(psd)) && h.Find(h.Item(hud)));
		h.Click(ui);
		PICK_CHECK(h.Find(ui) && h.Find(ui)->Value == "on");
		PICK_CHECK(!h.Find(h.Item(psd)) && h.Find(h.Item(layout)) && h.Find(h.Item(theme)) && h.Find(h.Item(package)));
		PICK_CHECK(!h.Context.IsTextInputActive());
		h.Click(h.Item(layout));
		PICK_CHECK(h.Picker.GetSelectedItem() == layout);
		h.Click(script);
		PICK_CHECK(!h.Find(h.Item(layout)) && h.Picker.GetSelectedItem().empty());
		h.Click(h.Tab(BrowserAssetFilterBit::None));
		h.Click(h.Mode);
		h.Click(h.Search);
		h.Type("HUD");
		PICK_CHECK(h.Find(h.Item(hud)) && h.Find(h.Item(worldHud)));
		PICK_CHECK(h.Center(h.Item(hud)).y < h.Center(h.Item(worldHud)).y);
		h.Key(KeyCodes::Enter);
		PICK_CHECK(!h.Picker.IsOpen() && h.Editor.Opened == hud && !h.Context.IsTextInputActive());

		h.Open();
		h.Type("hero_walk");
		const auto sprite = atlas + "#hero_walk";
		h.Click(h.Item(sprite));
		PICK_CHECK(h.Picker.GetSelectedItem() == sprite && h.Editor.Opened.empty());
		h.Click(h.Item(sprite), 0, true);
		PICK_CHECK(!h.Picker.IsOpen() && h.Editor.Opened == sprite);
	}

	void FavoritesAndLifetime(Harness& h, const Project& project)
	{
		h.Open();
		h.Type("showcase_actions");
		const auto row = h.Item(layout);
		const auto star = row ^ HashId("asset.favorite");
		h.Click(star);
		auto& favorites = Editor::AssetFavoritesService::Get();
		PICK_CHECK(favorites.Contains(layout) && h.Picker.GetSelectedItem().empty());
		PICK_CHECK(h.Find(star) && h.Find(star)->Value == "on");
		const auto group = favorites.CreateGroup("Screens");
		PICK_CHECK(!group.empty() && favorites.Move(layout, group, 0) && favorites.Add("ui", true, group));
		h.Click(h.Clear);
		h.Click(h.Favorites);
		PICK_CHECK(h.Find(row) && !h.Find(h.Item(hud)));
		h.Click(h.Item("ui"));
		PICK_CHECK(h.Find(h.Item(hud)) && !h.Find(h.Item(psd)));
		h.Click(row, 1);
		PICK_CHECK(h.Context.IsPopupOpen(HashId("modal.asset_picker.context")));
		h.Click(row ^ HashId("star"));
		PICK_CHECK(!favorites.Contains(layout) && !h.Context.IsPopupOpen(HashId("modal.asset_picker.context")));
		h.Click(row);
		PICK_CHECK(h.Picker.GetSelectedItem() == layout);

		// An immutable snapshot can outlive its file. Do not submit it even
		// if the asynchronous refresh has not published a replacement yet.
		PICK_CHECK(fs::remove(project.Assets / layout));
		h.Key(KeyCodes::Enter);
		PICK_CHECK(h.Picker.IsOpen() && h.Editor.Opened.empty() && h.Picker.GetSelectedItem().empty());
		WaitForIndex();
		h.Frame();
		PICK_CHECK(!h.Find(row) && h.Find(h.Item(hud)));
		h.Click(h.Item(hud));
		PICK_CHECK(fs::remove(project.Assets / hud));
		search::Invalidate();
		WaitForIndex();
		h.Frame();
		PICK_CHECK(h.Picker.GetSelectedItem().empty());
		h.Key(KeyCodes::Enter);
		PICK_CHECK(h.Picker.IsOpen() && h.Editor.Opened.empty());
		h.Key(KeyCodes::Escape);
	}

	void HardConstraints(Harness& h)
	{
		std::string chosen;
		h.Viewport = { 440, 336 };
		h.Picker.Open("Pick a corrective", EditorAssetKind::PoseSpaceDeformer, [&](const auto& value) { chosen = value; });
		h.Frame();
		h.Frame();
		PICK_CHECK(h.Find(h.Item(psd)) && !h.Find(h.Item(motion)) && !h.Find(h.Item(sequence)));
		PICK_CHECK(!h.Find(HashId("modal.asset_picker.type")));
		const auto* required = h.Find(HashId("modal.asset_picker.locked"));
		PICK_CHECK(required && !required->Interactive && required->Value == ".wpsd");
		h.Click(h.Item(psd));
		h.Key(KeyCodes::Enter);
		PICK_CHECK(chosen == psd && !h.Picker.IsOpen());
		chosen.clear();
		h.Picker.Open("Sequence", AssetCategory::Sequence, [&](const auto& value) { chosen = value; });
		h.Frame();
		h.Frame();
		PICK_CHECK(h.Find(h.Item(sequence)) && !h.Find(h.Item(psd)));
		h.Type(".wseq");
		h.Key(KeyCodes::Enter);
		PICK_CHECK(chosen == sequence && !h.Picker.IsOpen());
	}
}

void RunAssetPickerModalTests()
{
	Project project;
	project.Prepare();
	WaitForIndex();
	MountAliases(project);
	Harness harness;
	FilteringAndSearch(harness);
	ReplacementWhilePicking(harness, project);
	FavoritesAndLifetime(harness, project);
	ResizeWithPopup(harness);
	HardConstraints(harness);
	std::printf("[PASS] RunAssetPickerModalTests\n");
}
