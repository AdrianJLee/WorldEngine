#include "WUI/Panels/UiThemeDocumentSession.h"
#include "World/Core/Log.h"
#include "World/UI/UiScreen.h"
#include "World/UI/UiThemePackages.h"
#include "World/UI/UiThemeResolver.h"
#include "World/Utils/Paths.h"

#include <yaml-cpp/yaml.h>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace
{
	using namespace World;
	using namespace World::UI;
	using Session = UiThemeDocumentSession;
	namespace fs = std::filesystem;
	constexpr auto Hud = "ui/hud.wui";
	constexpr auto Luau = "ui/showcase_actions.ui.luau";
	constexpr auto EngineTheme = "engine/ui/themes/Orbit.wuitheme";
	constexpr auto Theme = "ui/Studio.wuitheme";

#define CHECK(expr) do { if (!(expr)) throw std::runtime_error(std::string("line ") + \
	std::to_string(__LINE__) + ": " #expr " " + error); } while (false)

	std::string Read(const fs::path& file)
	{
		std::ifstream input(file, std::ios::binary);
		if (!input) throw std::runtime_error("Missing fixture: " + file.u8string());
		return { std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>() };
	}

	void Write(const fs::path& file, const std::string& bytes)
	{
		fs::create_directories(file.parent_path());
		std::ofstream output(file, std::ios::binary | std::ios::trunc);
		output << bytes;
		output.close();
		if (!output || Read(file) != bytes) throw std::runtime_error("Failed to write fixture: " + file.u8string());
	}

	struct Project
	{
		fs::path Previous = Paths::AssetRoot(), PreviousEngine = Paths::EngineContentRoot();
		fs::path Root = fs::temp_directory_path() / ("we-theme-session-" + NewUiKey());
		fs::path Assets = Root / "project/assets", Engine = Root / "engine";

		Project()
		{
			if (!fs::create_directory(Root)) throw std::runtime_error("Cannot reserve test directory");
			const auto project = fs::absolute("templates/project-example");
			Write(Assets.parent_path() / "project.we.yaml", Read(project / "project.we.yaml"));
			for (auto page : { Hud, Luau }) Write(Assets / page, Read(project / "assets" / page));
			for (auto file : { "Orbit.wuipackage", "Orbit.wuitheme", "Orbit.watlas", "Orbit.wtex" })
				Write(Engine / "ui/themes" / file, Read(fs::path("Engine/content/ui/themes") / file));
			Paths::SetAssetRootOverride(Assets);
			Paths::SetEngineContentRootOverride(Engine);
		}
		~Project()
		{
			Paths::SetAssetRootOverride(Previous);
			Paths::SetEngineContentRootOverride(PreviousEngine);
			std::error_code ignored;
			fs::remove_all(Root, ignored);
		}
	};

	void EditAndPreview(const Project& project)
	{
		std::string error;
		Session engine, draft;
		CHECK(engine.Open(EngineTheme, false, error) && engine.ReadOnly());
		const auto original = engine.Source();
		CHECK(!engine.Edit("Palette", {{"Button", "#000000FF"}}, 0, error) && !error.empty());
		CHECK(engine.Source() == original && !engine.Dirty());
		CHECK(!engine.Copy("../outside.wuitheme", error) && !engine.Copy(EngineTheme, error));
		CHECK(engine.Copy(Theme, error) && !engine.Copy(Theme, error));
		CHECK(draft.Open(Theme, false, error) && !draft.ReadOnly());
		const auto initial = draft.Source();
		// TEMP may use an 8.3 parent on Windows. The short and final paths
		// represent the same project, including for an already open draft.
		Paths::SetAssetRootOverride(fs::canonical(project.Assets));
		CHECK(engine.CheckSource(error) && draft.CheckSource(error));
		CHECK(!engine.Copy(Theme, error) && Read(project.Assets / Theme) == initial);
		CHECK(!engine.Copy("ui/theme-packs/ReadOnly.wuitheme", error));
		CHECK(!fs::exists(project.Assets / "ui/theme-packs/ReadOnly.wuitheme"));
		Paths::SetAssetRootOverride(project.Assets);
		CHECK(draft.CheckSource(error));
		const auto id = draft.Root()["Id"].as<std::string>();
		CHECK(id.size() == 32 && id != engine.Root()["Id"].as<std::string>());
		const auto skin = draft.Root()["Controls"]["Button"]["skin"].as<std::string>();
		CHECK(skin.rfind("ui/theme-assets-", 0) == 0 && fs::is_regular_file(project.Assets / skin));
		const auto texture = YAML::Load(Read(project.Assets / skin))["TexturePath"].as<std::string>();
		CHECK(texture.rfind("ui/theme-assets-", 0) == 0 && fs::is_regular_file(project.Assets / texture));

		const auto before = draft.Revision();
		CHECK(!draft.Edit("Palette", {{"Button", "not-a-color"}}, 0, error) && !error.empty());
		CHECK(!draft.Edit("", {{"DurationMs", ".nan"}}, 0, error));
		CHECK(draft.Revision() == before && draft.Source() == initial && !draft.CanNavigate(false));
		CHECK(draft.Edit("Palette", {{"Button", "#123456FF"}}, 1, error));
		CHECK(draft.Edit("Palette", {{"Button", "#315E80FF"}}, 1, error));
		draft.EndGesture();
		CHECK(draft.Dirty() && std::abs(draft.Palette().ButtonBg.R - 49.0f / 255) < 0.0001f);
		const auto moved = "ui/StudioRenamed.wuitheme";
		const auto dirtySource = draft.Source();
		fs::rename(project.Assets / Theme, project.Assets / moved);
		CHECK(!draft.Relocate(EngineTheme, error));
		CHECK(draft.Relocate(moved, error) && draft.Logical() == moved && draft.Dirty());
		CHECK(draft.Source() == dirtySource && draft.CheckSource(error) && !fs::exists(project.Assets / Theme));
		fs::rename(project.Assets / moved, project.Assets / Theme);
		CHECK(draft.Relocate(Theme, error));
		CHECK(draft.Navigate(false, error) && !draft.Dirty() && draft.Source() == initial);
		CHECK(!draft.CanNavigate(false) && draft.Navigate(true, error));
		const auto colored = draft.Source();
		CHECK(draft.Edit("", {{"Radius", "11"}}, 2, error));
		draft.CancelGesture(2);
		CHECK(draft.Source() == colored);
		CHECK(draft.Edit("Button", {{"shadowSize", "7"}, {"bg.hover", "#2468ACFF"}, {"sprite", "panel"}}, 0, error));
		const auto edited = draft.Source();
		CHECK(draft.Navigate(false, error) && draft.Source() == colored);
		CHECK(draft.Navigate(true, error) && draft.Source() == edited);
		CHECK(!draft.Reload(error) && draft.Source() == edited);

		auto page = Session::OpenPage(Hud, error);
		CHECK(page && !page->Dirty());
		const auto revision = page->Revision();
		const auto text = page->Source();
		auto candidate = page->Document();
		candidate.Theme = draft.Logical();
		UiScreen preview;
		CHECK(preview.BuildThemePreview(candidate, draft.Source(), &error));
		const auto* button = preview.Document().FindNode("inventory_button");
		CHECK(button && button->FindProp("skin") && button->FindProp("skin")->Value == skin);
		CHECK(button->FindProp("sprite") && button->FindProp("sprite")->Value == "panel");
		CHECK(button->FindProp("shadowSize") && button->FindProp("shadowSize")->Value == "7");
		CHECK(button->FindProp("fontSize") && button->FindProp("fontSize")->Value == "15");
		CHECK(std::abs(preview.GameTheme().ButtonBg.G - 94.0f / 255) < 0.0001f);
		CHECK(page->Revision() == revision && !page->Dirty() && page->Source() == text);
		CHECK(Read(project.Assets / Hud) == text && Read(project.Assets / Theme) == initial);
		CHECK(draft.Save(error) && !draft.Dirty() && Read(project.Assets / Theme) == edited);
		Session reopened;
		CHECK(reopened.Open(Theme, false, error) && reopened.Source() == edited);
		CHECK(reopened.Root()["Id"].as<std::string>() == id);
		CHECK(reopened.Root()["Controls"]["Button"]["bg.hover"].as<std::string>() == "#2468ACFF");
		UiScreen runtime;
		CHECK(runtime.Build(candidate, &error) && runtime.ThemeDiagnostic().empty());
		CHECK(UiDocumentsEquivalent(runtime.Document(), preview.Document()));
		CHECK(runtime.GameTheme().ButtonBg.G == preview.GameTheme().ButtonBg.G);
		CHECK(Read(project.Engine / "ui/themes/Orbit.wuitheme") == original);
	}

	void CheckPresets(const Project& project)
	{
		using Property = Wui::WuiComponentProperty;
		std::string error;
		const auto field = [](const char* name, Property::Kind kind) {
			Property p;
			p.Name = name;
			p.Type = kind;
			return p;
		};
		const auto button = field("Button", Property::Kind::Color);
		const auto bevel = field("bevel", Property::Kind::Float);
		const auto hover = field("bg.hover", Property::Kind::Color);
		const auto radius = field("Radius", Property::Kind::Float);
		const auto original = YAML::Load(NeutralUiThemeYaml("ui/soft"));
		const auto color = original["Palette"]["Button"].Scalar();
		const auto matches = [](const Wui::WuiColor& actual, const std::string& hex) {
			Wui::WuiColor expected;
			return Wui::ParseComponentColor(hex, expected) && actual.R == expected.R &&
				actual.G == expected.G && actual.B == expected.B && actual.A == expected.A;
		};
		const auto path = "ui/Original.wuitheme";
		const auto file = project.Assets / path;
		CHECK(CopyUiThemeAsset("ui/soft", project.Assets, file, error));
		Session draft;
		CHECK(draft.Open(path, false, error));
		const auto initial = draft.Source();
		CHECK(draft.Root()["EditorPreset"]["Palette"]["Button"].Scalar() == color);
		CHECK(!draft.DiffersFromPreset("Palette", button) && !draft.DiffersFromPreset("", radius));
		CHECK(!draft.DiffersFromPreset("Button", bevel) && !draft.DiffersFromPreset("Button", hover));
		CHECK(!draft.RestorePreset("Palette", button, error) && !draft.CanNavigate(false));
		const auto replacement = original["Palette"]["Hover"].Scalar();
		CHECK(replacement != color && draft.Edit("Palette", {{"Button", replacement}}, 0, error));
		CHECK(draft.DiffersFromPreset("Palette", button));
		CHECK(draft.RestorePreset("Palette", button, error));
		CHECK(draft.Source() == initial && !draft.Dirty());
		CHECK(matches(draft.Palette().ButtonBg, color));
		CHECK(draft.Navigate(false, error) && draft.Dirty());
		CHECK(matches(draft.Palette().ButtonBg, replacement));
		CHECK(draft.Navigate(true, error) && !draft.Dirty());
		CHECK(draft.EditField("Palette", button, replacement, 0, error));
		CHECK(draft.EditField("Palette", button, color.substr(0, 7), 0, error));
		CHECK(!draft.Dirty() && draft.Source() == initial);
		CHECK(draft.Edit("Button", {{"bevel", "0.1800"}, {"bg.hover", color}}, 0, error));
		CHECK(!draft.DiffersFromPreset("Button", bevel) && draft.DiffersFromPreset("Button", hover));
		CHECK(draft.RestorePreset("Button", hover, error) && !draft.Root()["Controls"]["Button"]["bg.hover"]);
		CHECK(draft.Edit("Palette", {{"Button", replacement}}, 0, error) && draft.Save(error));
		Session reopened;
		CHECK(reopened.Open(path, false, error) && !reopened.Dirty());
		CHECK(reopened.DiffersFromPreset("Palette", button) && reopened.PresetValue("Palette", "Button") == color);
		CHECK(reopened.Copy("ui/Fork.wuitheme", error));
		Session copy;
		CHECK(copy.Open("ui/Fork.wuitheme", false, error));
		CHECK(!copy.DiffersFromPreset("Palette", button) && copy.PresetValue("Palette", "Button") == replacement);
		CHECK(!copy.Root()["EditorPreset"]["EditorPreset"]);
		CHECK(reopened.RestorePreset("Palette", button, error) && reopened.Dirty());
		reopened.Discard();
		CHECK(matches(reopened.Palette().ButtonBg, replacement));
		CHECK(reopened.RestorePreset("Palette", button, error) && reopened.Save(error));
		CHECK(draft.Reload(error) && !draft.DiffersFromPreset("Palette", button));
		CHECK(matches(draft.Palette().ButtonBg, color));

		// A pre-upgrade file has no provenance. Preserve the actual saved
		// palette, including when undo crosses the first save with metadata.
		auto legacy = YAML::Load(initial);
		legacy.remove("EditorPreset");
		legacy["Controls"] = YAML::Load("{}");
		legacy["Palette"]["Button"] = replacement;
		const auto bytes = "# Local theme\n" + YAML::Dump(legacy) + "\n";
		Write(file, bytes);
		CHECK(draft.Reload(error) && draft.Source() == bytes && Read(file) == bytes);
		CHECK(!draft.DiffersFromPreset("Palette", button) && !draft.Dirty());
		CHECK(draft.Edit("Palette", {{"Button", color}}, 0, error));
		CHECK(draft.Navigate(false, error) && !draft.Dirty());
		const auto before = draft.Revision();
		CHECK(draft.Edit("Palette", {{"Button", replacement}}, 0, error));
		CHECK(draft.CanNavigate(true) && draft.Revision() == before && draft.Navigate(true, error));
		CHECK(draft.RestorePreset("Palette", button, error) && !draft.Dirty() && draft.Source() == bytes);
		CHECK(draft.Navigate(false, error) && draft.Save(error));
		CHECK(draft.Navigate(false, error) && draft.Save(error));
		CHECK(reopened.Reload(error) && reopened.Root()["EditorPreset"]["Palette"]["Button"].Scalar() == replacement);
		CHECK(!reopened.DiffersFromPreset("Palette", button));
	}

	void CheckConflicts(const Project& project)
	{
		std::string error;
		Session draft;
		CHECK(draft.Open(Theme, false, error));
		const auto file = project.Assets / Theme;
		const auto saved = Read(file);
		CHECK(draft.Edit("Button", {{"sprite", "missing-sprite"}}, 0, error));
		CHECK(!draft.Save(error) && draft.Dirty() && !error.empty() && Read(file) == saved);
		CHECK(draft.Navigate(false, error) && !draft.Dirty());
		CHECK(draft.Edit("", {{"Radius", "12"}}, 0, error));
		const auto unsaved = draft.Source();
		// Same size and timestamp. An external byte change must still win.
		auto external = saved;
		const auto index = external.find("#315E80FF");
		CHECK(index != std::string::npos);
		external.replace(index, 9, "#ABCDEF80");
		const auto stamp = fs::last_write_time(file);
		Write(file, external);
		fs::last_write_time(file, stamp);
		CHECK(!draft.CheckSource(error) && !draft.Save(error) && !error.empty());
		CHECK(draft.Dirty() && draft.Source() == unsaved && Read(file) == external);
		CHECK(draft.Copy("ui/Recovered.wuitheme", error));
		Session recovery;
		CHECK(recovery.Open("ui/Recovered.wuitheme", false, error));
		CHECK(recovery.Palette().Radius == 12 && recovery.Root()["Palette"]["Button"].as<std::string>() == "#315E80FF");
		CHECK(recovery.Root()["Id"].as<std::string>() != draft.Root()["Id"].as<std::string>());
		CHECK(Read(file) == external && draft.Source() == unsaved);
		draft.Discard();
		CHECK(draft.Reload(error) && draft.Source() == external && !draft.Dirty());
		CHECK(draft.Root()["Palette"]["Button"].as<std::string>() == "#ABCDEF80");
		Write(project.Assets / "ui/broken.wuitheme", "FormatVersion: 1\nPalette: [");
		CHECK(!draft.Open("ui/broken.wuitheme", false, error) && !error.empty());
		CHECK(!draft.Open("../escape.wuitheme", false, error) && !draft.Open(Hud, false, error));
		CHECK(draft.Logical() == Theme && draft.Source() == external);
	}

	void CheckPage(const Project& project, const std::string& path)
	{
		std::string error;
		const auto file = project.Assets / path;
		const auto original = Read(file);
		auto page = Session::OpenPage(path, error);
		CHECK(page && page == UiDocumentSession::Find(file) && !page->Dirty());
		const auto other = Session::OpenPage(path == Hud ? Luau : Hud, error);
		CHECK(other && !other->Dirty());
		const auto untouched = other->Source();
		const auto revision = page->Revision();
		auto expected = page->Document();
		expected.Theme = Theme;
		Write(file, original + "\n");
		CHECK(!Session::ApplyToPage(path, page, revision, Theme, error) && !error.empty());
		CHECK(!page->Dirty() && page->Revision() == revision && Read(file) == original + "\n");
		Write(file, original);
		CHECK(!Session::ApplyToPage(path, page, revision, "ui/broken.wuitheme", error));
		CHECK(Session::ApplyToPage(path, page, revision, Theme, error));
		CHECK(page->Dirty() && UiDocumentsEquivalent(page->Document(), expected) && Read(file) == original);
		CHECK(!Session::ApplyToPage(path, page, page->Revision(), EngineTheme, error));
		CHECK(UiDocumentsEquivalent(page->Document(), expected));
		CHECK(page->Undo(&error) && !page->Dirty() && page->Source() == original);
		CHECK(!Session::ApplyToPage(path, page, revision, Theme, error));
		CHECK(page->Redo(&error) && UiDocumentsEquivalent(page->Document(), expected));
		CHECK(!other->Dirty() && other->Source() == untouched && Read(other->File()) == untouched);
		CHECK(page->Save(&error) && !page->Dirty());
		UiDocument reopened;
		CHECK(UiDocumentIO::LoadFile(file, reopened, &error) && UiDocumentsEquivalent(reopened, expected));
	}

	void CheckPackage(const Project& project)
	{
		std::string error, installed;
		constexpr auto logical = "catalog/Session.wuipackage";
		constexpr auto source = "catalog/Source.wuitheme";
		auto spec = YAML::Load(Read(project.Engine / "ui/themes/Orbit.wuipackage"));
		spec["Source"] = logical;
		spec["Theme"] = source;
		spec["Name"] = "Session";
		spec["Files"][source] = spec["Files"][EngineTheme].as<std::string>();
		CHECK(spec["Files"].remove(EngineTheme));
		Write(project.Assets / source, Read(project.Engine / "ui/themes/Orbit.wuitheme"));
		Write(project.Assets / logical, YAML::Dump(spec));
		UiThemePackagePreview info;
		auto page = Session::OpenPage(Hud, error);
		CHECK(page && PreviewUiThemePackage(logical, project.Assets, &page->Document(), info, error));
		CHECK(info.SourceTheme == source && !fs::exists(project.Assets / info.Theme));
		Session preview;
		CHECK(preview.Open(info.SourceTheme, true, error) && preview.ReadOnly());
		CHECK(!preview.Edit("", {{"Radius", "7"}}, 0, error) && !preview.Dirty());
		CHECK(InstallUiThemePackage(logical, project.Assets, installed, error, &page->Document(), info.Digest));
		CHECK(VerifyInstalledUiTheme(installed, project.Assets, error));
		Session locked;
		CHECK(locked.Open(installed, false, error) && locked.ReadOnly());
		CHECK(!locked.Edit("Button", {{"shadowSize", "2"}}, 0, error));
		const auto revision = page->Revision();
		const auto bytes = Read(project.Assets / installed);
		Write(project.Assets / installed, bytes + "\n# externally edited\n");
		CHECK(!VerifyInstalledUiTheme(installed, project.Assets, error));
		CHECK(!Session::ApplyToPage(Hud, page, revision, installed, error));
		CHECK(page->Revision() == revision && !page->Dirty());
		const auto directory = (project.Assets / installed).parent_path();
		const auto lock = Read(directory / "theme.lock.yaml");
		fs::path backup;
		CHECK(!RepairUiThemePackage(logical, project.Assets, std::string(64, '0'), backup, error));
		CHECK(backup.empty() && Read(project.Assets / installed) == bytes + "\n# externally edited\n");
		CHECK(RepairUiThemePackage(logical, project.Assets, info.Digest, backup, error));
		CHECK(Read(backup / fs::u8path(installed).filename()) == bytes + "\n# externally edited\n");
		CHECK(Read(backup / "theme.lock.yaml") == lock && Read(project.Assets / installed) == bytes);
		CHECK(!RepairUiThemePackage(logical, project.Assets, info.Digest, backup, error) && backup.empty());
		const auto atlas = YAML::Load(bytes)["Controls"]["Button"]["skin"].as<std::string>();
		const auto artwork = Read(project.Assets / atlas);
		CHECK(fs::remove(project.Assets / atlas));
		CHECK(!VerifyInstalledUiTheme(installed, project.Assets, error));
		CHECK(error.find(fs::u8path(atlas).filename().u8string()) != std::string::npos);
		CHECK(!Session::ApplyToPage(Hud, page, revision, installed, error));
		CHECK(RepairUiThemePackage(logical, project.Assets, info.Digest, backup, error));
		CHECK(!fs::exists(backup / fs::u8path(atlas).filename()) && Read(backup / "theme.lock.yaml") == lock);
		CHECK(VerifyInstalledUiTheme(installed, project.Assets, error) && Read(project.Assets / atlas) == artwork);
		auto conflicting = YAML::Load(lock);
		conflicting["Version"] = info.Version + ".1";
		const auto otherLock = YAML::Dump(conflicting);
		Write(directory / "theme.lock.yaml", otherLock);
		CHECK(!RepairUiThemePackage(logical, project.Assets, info.Digest, backup, error) && backup.empty());
		CHECK(Read(directory / "theme.lock.yaml") == otherLock && Read(project.Assets / atlas) == artwork);
		CHECK(fs::remove(directory / "theme.lock.yaml"));
		CHECK(RepairUiThemePackage(logical, project.Assets, info.Digest, backup, error));
		CHECK(!fs::exists(backup / "theme.lock.yaml") && Read(directory / "theme.lock.yaml") == lock);
		CHECK(VerifyInstalledUiTheme(installed, project.Assets, error));
		CHECK(page->Revision() == revision && !page->Dirty());
		CHECK(Session::ApplyToPage(Hud, page, revision, installed, error));
		CHECK(page->Document().Theme == installed && page->Undo(&error) && !page->Dirty());
		Write(project.Assets / source, preview.Source() + "\n# digest mismatch\n");
		CHECK(!PreviewUiThemePackage(logical, project.Assets, nullptr, info, error) && !error.empty());
		CHECK(VerifyInstalledUiTheme(installed, project.Assets, error));
	}
}

int main()
{
	try
	{
		World::Log::Init();
		Project project;
		EditAndPreview(project);
		CheckPresets(project);
		CheckConflicts(project);
		CheckPage(project, Hud);
		CheckPage(project, Luau);
		CheckPackage(project);
		std::cout << "UI theme session round trips passed\n";
		return 0;
	}
	catch (const std::exception& ex) { std::cerr << ex.what() << '\n'; return 1; }
}
