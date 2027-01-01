#include "WUI/Shell/WorkspaceStore.h"
#include "World/WUI/WuiLayoutStore.h"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <stdexcept>

namespace
{
	namespace fs = std::filesystem;
	using namespace World;
	using namespace World::Wui;

	void Check(bool ok, const char* expression, int line)
	{
		if (!ok) throw std::runtime_error("line " + std::to_string(line) + ": " + expression);
	}
#define CHECK(expr) Check(static_cast<bool>(expr), #expr, __LINE__)

	struct Scratch
	{
		fs::path Root = fs::temp_directory_path() /
			("world-workspace-v3-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
		Scratch() { CHECK(fs::create_directory(Root)); }
		~Scratch() { std::error_code ec; fs::remove_all(Root, ec); }
	};

	std::string Read(const fs::path& path)
	{
		std::ifstream file(path, std::ios::binary);
		CHECK(file);
		return std::string(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
	}

	void Write(const fs::path& path, const std::string& text)
	{
		std::ofstream file(path, std::ios::binary | std::ios::trunc);
		file << text;
		file.close();
		CHECK(file);
	}

	std::string Replace(std::string text, const std::string& before, const std::string& after)
	{
		const auto offset = text.find(before);
		CHECK(offset != std::string::npos);
		text.replace(offset, before.size(), after);
		return text;
	}

	const std::string Material = "materials/glass_red.wmat";
	const std::string Script = "scripts/components/CoopKey.luau";
	const std::string Plugin = "plugin.panel.test.editorui.test.editorui.panel";

	WorkspaceSnapshot Example(const fs::path& project)
	{
		auto source = fs::absolute("templates/project-example");
		if (!fs::exists(source / "project.we.yaml"))
			source = fs::path(__FILE__).parent_path().parent_path().parent_path() / "templates/project-example";
		CHECK(fs::create_directory(project));
		CHECK(fs::copy_file(source / "project.we.yaml", project / "project.we.yaml"));
		for (const auto& logical : { Material, Script })
		{
			const auto asset = project / "assets" / logical;
			fs::create_directories(asset.parent_path());
			CHECK(fs::copy_file(source / "assets" / logical, asset));
			CHECK(fs::file_size(asset) > 0);
		}

		WorkspaceSnapshot state;
		state.Main = DockLayout::Workspace({ "hierarchy", "view", "properties", "content_browser", "levels" },
			WorkspacePreset::WideViewport);
		state.Active = "script:" + Script;
		state.Main.Floating.push_back({ state.Active, { 120, 160, 760, 470 }, true, "main", true });
		state.Main.RememberFloat(state.Main.Floating.front());
		WorkspaceWindowSnapshot window;
		window.Key = "float:window#1";
		window.Active = "docview#5";
		window.Rect = { -1536, -196, 900, 600 };
		const std::string material = "material:" + Material;
		window.Layout.Root.Panels = { material, Plugin, window.Active };
		window.Layout.Root.GroupId = "group#2";
		CHECK(window.Layout.Activate(window.Active));
		CHECK(window.Layout.AddTab("content_browser#4", material, DropZone::Right));
		window.Layout.Root.Children.back().GroupId = "group#3";
		state.Windows.push_back(window);
		state.Sources[window.Active] = material;
		state.Targets["content_browser#4"] = "group#2";
		state.Assets[material] = Material;
		state.Assets[state.Active] = Script;
		state.Displays = u8R"({"monitor":"副屏\\DISPLAY2","position":[-1536,-196],"manual":false})";
		state.NextId = 9007199254740993ULL; // Beyond exact integer storage in a JSON double.
		return state;
	}

	void Verify(const WorkspaceSnapshot& expected, const WorkspaceSnapshot& actual)
	{
		CHECK(actual.MainClosed == expected.MainClosed && actual.Active == expected.Active);
		CHECK(actual.Main.Serialize() == expected.Main.Serialize());
		CHECK(actual.Windows.size() == expected.Windows.size());
		for (size_t i = 0; i < expected.Windows.size(); ++i)
		{
			const auto& a = actual.Windows[i];
			const auto& b = expected.Windows[i];
			CHECK(a.Key == b.Key && a.Active == b.Active && a.Layout.Serialize() == b.Layout.Serialize());
			CHECK(a.Rect.X == b.Rect.X && a.Rect.Y == b.Rect.Y && a.Rect.W == b.Rect.W && a.Rect.H == b.Rect.H);
		}
		CHECK(actual.Displays == expected.Displays && actual.NextId == expected.NextId);
		CHECK(actual.Sources == expected.Sources && actual.Targets == expected.Targets && actual.Assets == expected.Assets);
	}

	void CheckPersistence()
	{
		Scratch scratch;
		const auto project = scratch.Root / "project";
		const auto state = Example(project);
		const auto legacy = scratch.Root / "profile" / "layout.json";
		const auto path = fs::path(legacy).concat(".v3");
		const auto backup = fs::path(path).concat(".bak");
		std::string error;
		CHECK(WuiLayoutStore::Save(legacy, state.Main, &error));
		const auto old = Read(legacy);
		CHECK(!WorkspaceStore::Save(legacy, state, &error) && error.rfind("version", 0) == 0);
		CHECK(WorkspaceStore::Save(path, state, &error) && error.empty());
		const auto original = Read(path);
		WorkspaceSnapshot loaded;
		CHECK(WorkspaceStore::Load(path, &loaded, &error) && error.empty());
		Verify(state, loaded);
		const auto& tree = loaded.Windows.front().Layout.Root;
		CHECK(tree.Children.front().GroupId == loaded.Targets.at("content_browser#4"));
		CHECK(tree.Children.front().Panels.at(tree.Children.front().Active) == "docview#5");
		CHECK(loaded.Main.ContentCollapsed && loaded.Main.IsFloating(loaded.Active));
		CHECK(loaded.Main.FloatMemory.front().Panel == loaded.Active);
		CHECK(loaded.Windows.front().Layout.Contains(Plugin));
		CHECK(fs::is_regular_file(project / "assets" / loaded.Assets.at(loaded.Sources.at("docview#5"))));

		// A closed main window must not resurrect itself or lose other windows.
		auto dormant = state;
		dormant.MainClosed = true;
		dormant.Main = {};
		dormant.Assets.erase(dormant.Active);
		dormant.Active.clear();
		CHECK(WorkspaceStore::Save(path, dormant, &error));
		CHECK(Read(backup) == original);
		for (int restart = 0; restart < 2; ++restart)
		{
			WorkspaceSnapshot restored;
			CHECK(WorkspaceStore::Load(path, &restored, &error) && error.empty());
			Verify(dormant, restored);
			CHECK(WorkspaceStore::Save(path, restored, &error));
		}
		CHECK(Read(backup) == original);
		const auto valid = Read(path);
		auto rejected = [&](const WorkspaceSnapshot& invalid) {
			CHECK(!WorkspaceStore::Save(path, invalid, &error) && !error.empty());
			CHECK(Read(path) == valid && Read(backup) == original);
		};
		rejected({});
		auto bad = dormant;
		bad.Windows.clear();
		rejected(bad);
		bad = state;
		bad.Windows.front().Key = "main";
		rejected(bad);
		bad = state;
		bad.Windows.push_back(state.Windows.front());
		rejected(bad);
		bad = state;
		bad.Windows.front().Layout.Root.Children.back().GroupId = "group#2";
		rejected(bad);
		bad = state;
		bad.Windows.front().Layout.Root.Children.back().Panels.push_back("view");
		rejected(bad);
		bad = state;
		bad.Main.Floating.push_back(state.Main.Floating.front());
		rejected(bad);
		bad = state;
		bad.Main.Floating.front().Attached = false;
		rejected(bad);
		bad = state;
		bad.Windows.front().Rect.X = std::numeric_limits<float>::infinity();
		rejected(bad);
		bad = state;
		bad.NextId = 0;
		rejected(bad);

		// Unknown formats are protected on both paths, even with a valid backup.
		const auto future = Replace(valid, R"("version":3)", R"("version":4)");
		Write(path, future);
		CHECK(!WorkspaceStore::Load(path, &loaded, &error) && error.rfind("version", 0) == 0);
		Verify(state, loaded);
		CHECK(!WorkspaceStore::Save(path, state, &error) && error.rfind("version", 0) == 0);
		CHECK(Read(path) == future && Read(backup) == original);
		CHECK(fs::remove(path));
		Write(backup, future);
		CHECK(!WorkspaceStore::Load(path, &loaded, &error) && error.rfind("version", 0) == 0);
		CHECK(!WorkspaceStore::Save(path, state, &error) && error.rfind("version", 0) == 0);
		CHECK(!fs::exists(path) && Read(backup) == future);
		Write(backup, original);
		Write(path, "{");
		CHECK(WorkspaceStore::Load(path, &loaded, &error) && error.find("backup") != std::string::npos);
		Verify(state, loaded);
		CHECK(Read(path) == "{");
		CHECK(WorkspaceStore::Save(path, dormant, &error));
		CHECK(Read(backup) == original && Read(path) == valid);
		bool preserved = false;
		for (const auto& entry : fs::directory_iterator(path.parent_path()))
		{
			const auto name = entry.path().filename().u8string();
			if (name.rfind("layout.json.v3.invalid-", 0) == 0) preserved |= Read(entry.path()) == "{";
			CHECK(name.find(".tmp-") == std::string::npos);
		}
		CHECK(preserved && Read(legacy) == old);
		// An unavailable backup path must fail before replacing the primary.
		CHECK(fs::remove(backup) && fs::create_directory(backup));
		CHECK(!WorkspaceStore::Save(path, state, &error) && !error.empty());
		CHECK(Read(path) == valid && Read(legacy) == old);
	}

	void CheckPartialDamage()
	{
		Scratch scratch;
		const auto state = Example(scratch.Root / "project");
		const auto path = scratch.Root / "layout.json.v3";
		std::string error;
		CHECK(WorkspaceStore::Save(path, state, &error));
		const auto original = Read(path);
		WorkspaceSnapshot loaded;
		Write(path, Replace(original, "\"" + Plugin + "\"", "null"));
		CHECK(WorkspaceStore::Load(path, &loaded, &error) && !error.empty());
		const auto& layout = loaded.Windows.front().Layout;
		CHECK(!layout.Contains(Plugin) && layout.IsActive("docview#5"));
		CHECK(layout.Root.Children.front().GroupId == "group#2" && layout.Root.Children.front().Active == 1);
		Write(path, Replace(original, R"("panels":["content_browser#4"])", R"("panels":[""])"));
		CHECK(WorkspaceStore::Load(path, &loaded, &error) && !error.empty());
		CHECK(loaded.Windows.front().Layout.Root.IsTabs());
		CHECK(loaded.Windows.front().Layout.Root.GroupId == "group#2");
		CHECK(loaded.Windows.front().Layout.Contains(Plugin));
		Write(path, Replace(original, R"("rect":[120,160,760,470])", R"("rect":[0,0,0,0])"));
		CHECK(WorkspaceStore::Load(path, &loaded, &error) && !error.empty());
		const auto* attached = loaded.Main.FindFloat(state.Active);
		CHECK(attached && attached->Rect.W > 0 && attached->Rect.H > 0 && attached->Attached);

		// A missing asset is still a valid document identity for the shell to resolve.
		CHECK(fs::remove(scratch.Root / "project" / "assets" / Material));
		Write(path, original);
		CHECK(WorkspaceStore::Load(path, &loaded, &error) && error.empty());
		Verify(state, loaded);
		for (const auto& broken : {
			Replace(original, R"("panels":["content_browser#4"])", R"("panels":["view"])"),
			Replace(original, R"("group_id":"group#3")", R"("group_id":"group#2")"),
			Replace(original, R"("version":3)", R"("version":3,"version":4)"),
			std::string(1000, '[') + std::string(1000, ']'), original.substr(0, original.size() / 2) })
		{
			Write(path, broken);
			CHECK(!WorkspaceStore::Load(path, &loaded, &error) && !error.empty());
			Verify(state, loaded);
		}
	}
}

int main()
{
	try
	{
		CheckPersistence();
		CheckPartialDamage();
		std::puts("Workspace v3 persistence tests passed");
		return 0;
	}
	catch (const std::exception& error)
	{
		std::fprintf(stderr, "Workspace v3 persistence test failed: %s\n", error.what());
		return 1;
	}
}
