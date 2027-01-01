#include "WUI/Shell/WorkspaceStore.h"
#include "WUI/Shell/WorkspaceBindingTransfer.h"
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
			("world-workspace-v4-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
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

	void CheckBindingConflicts()
	{
		Scratch scratch;
		const auto state = Example(scratch.Root / "project");
		const auto& group = state.Windows.front().Layout.Root.Children.front();
		CHECK(group.Panels.size() == 3);
		const auto field = HashId("draft");
		std::vector<uint64_t> scopes;
		for (const auto& page : group.Panels) scopes.push_back(HashId(page.c_str()));
		const auto empty = HashId(state.Active.c_str());
		scopes.push_back(empty);
		for (size_t blocked = 0; blocked < group.Panels.size(); ++blocked)
		{
			WuiContext source, target;
			source.SetWindowKey(state.Windows.front().Key);
			target.SetWindowKey("main");
			auto draft = [&](WuiContext& ctx, size_t index) -> std::string& {
				ctx.SetBindingScope(scopes[index]);
				return ctx.Persist<std::string>(field, {});
			};
			for (size_t i = 0; i < group.Panels.size(); ++i) draft(source, i) = group.Panels[i];
			draft(target, blocked) = state.Active;
			CHECK(!TransferWorkspaceBindings(source, target, scopes));
			for (size_t i = 0; i < group.Panels.size(); ++i)
			{
				CHECK(source.HasBindingScopeState(scopes[i]));
				CHECK(draft(source, i) == group.Panels[i]);
				CHECK(target.HasBindingScopeState(scopes[i]) == (i == blocked));
			}
			CHECK(draft(target, blocked) == state.Active);
			target.ForgetBindingScope(scopes[blocked]);
			CHECK(TransferWorkspaceBindings(source, target, scopes));
			for (size_t i = 0; i < group.Panels.size(); ++i)
			{
				CHECK(!source.HasBindingScopeState(scopes[i]));
				CHECK(draft(target, i) == group.Panels[i]);
			}
			CHECK(!source.HasBindingScopeState(empty) && !target.HasBindingScopeState(empty));
		}
	}

	void CheckPersistence()
	{
		Scratch scratch;
		const auto project = scratch.Root / "project";
		const auto state = Example(project);
		const auto legacy = scratch.Root / "profile" / "layout.json";
		const auto path = fs::path(legacy).concat(".v4");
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
		const auto future = Replace(valid, R"("version":4)", R"("version":5)");
		Write(path, future);
		CHECK(!WorkspaceStore::Load(path, &loaded, &error) && error.rfind("version", 0) == 0);
		Verify(state, loaded);
		CHECK(!WorkspaceStore::Save(path, state, &error) && error.rfind("version", 0) == 0);
		CHECK(Read(path) == future && Read(backup) == original);
		Write(path, valid);
		Write(backup, future);
		CHECK(!WorkspaceStore::Save(path, state, &error) && error.rfind("version", 0) == 0);
		CHECK(Read(path) == valid && Read(backup) == future);
		CHECK(fs::remove(path));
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
			if (name.rfind("layout.json.v4.invalid-", 0) == 0) preserved |= Read(entry.path()) == "{";
			CHECK(name.find(".tmp-") == std::string::npos);
		}
		CHECK(preserved && Read(legacy) == old);
		// An unavailable backup path must fail before replacing the primary.
		CHECK(fs::remove(backup) && fs::create_directory(backup));
		CHECK(!WorkspaceStore::Save(path, state, &error) && !error.empty());
		CHECK(Read(path) == valid && Read(legacy) == old);
	}

	void CheckLegacyImport()
	{
		Scratch scratch;
		const auto state = Example(scratch.Root / "project");
		const auto old = scratch.Root / "layout.json.v3";
		const auto backup = fs::path(old).concat(".bak");
		const auto current = scratch.Root / "layout.json.v4";
		std::string error;
		CHECK(!WorkspaceStore::Save(old, state, &error) && !fs::exists(old));
		// Pin the v3 wire format independently of today's writer. The two
		// browser groups come from the native project-example drop smoke.
		const std::string v3 = R"json({
			"version":3, "next_id":"10", "main_closed":false, "active":"material:materials/glass_red.wmat",
			"main":{"version":2,"root":{"type":"tabs","panels":["view","hierarchy"],"group_id":"group#1","active":0},
				"floating":[{"panel":"material:materials/glass_red.wmat","attached":true,
					"group":"main","group_active":true,"rect":[120,160,760,470]}]},
			"windows":[{"key":"float:view#5","active":"content_browser#8","rect":[774,542,1500,940],
				"layout":{"version":2,"root":{"type":"split","direction":"row","ratio":0.5,"children":[
					{"type":"tabs","panels":["view#5","content_browser#7"],"group_id":"group#6","active":1},
					{"type":"tabs","panels":["content_browser#8"],"group_id":"group#9","active":0}]}}}],
			"displays":"","sources":{},"targets":{"content_browser#8":"group#6"},"assets":{}
		})json";
		Write(old, v3);
		WorkspaceSnapshot loaded;
		CHECK(WorkspaceStore::Load(old, &loaded, &error) && error.empty());
		CHECK(loaded.Active == "material:" + Material && loaded.Main.IsFloating(loaded.Active));
		CHECK(loaded.Windows.size() == 1 && loaded.Windows.front().Layout.Floating.empty());
		CHECK(loaded.Windows.front().Layout.IsActive("content_browser#7"));
		CHECK(loaded.Windows.front().Active == "content_browser#8");
		CHECK(loaded.Targets.at("content_browser#8") == "group#6" && loaded.NextId == 10);
		const auto imported = loaded;
		CHECK(!WorkspaceStore::Save(old, loaded, &error) && error.rfind("version", 0) == 0);
		CHECK(Read(old) == v3 && !fs::exists(backup));

		// Older versions never emitted strips on secondary windows. Even
		// otherwise valid attached pages cannot silently enter through v3.
		auto withTop = state;
		auto& window = withTop.Windows.front();
		window.Layout.Floating.push_back({ "settings", window.Rect, true, window.Key, false });
		CHECK(WorkspaceStore::Save(scratch.Root / "strip.v4", withTop, &error));
		Write(old, Replace(Read(scratch.Root / "strip.v4"), R"("version":4)", R"("version":3)"));
		CHECK(!WorkspaceStore::Load(old, &loaded, &error) && !error.empty());
		Verify(imported, loaded);
		Write(backup, v3);
		const auto damaged = Read(old);
		CHECK(WorkspaceStore::Load(old, &loaded, &error) && error.find("backup") != std::string::npos);
		Verify(imported, loaded);
		CHECK(WorkspaceStore::Save(current, loaded, &error) && error.empty());
		CHECK(Read(old) == damaged && Read(backup) == v3);
		CHECK(WorkspaceStore::Load(current, &loaded, &error) && error.empty());
		Verify(imported, loaded);
		CHECK(Read(current).find(R"("version":4)") != std::string::npos);
		// A version mismatch must not reinterpret or rotate a different format.
		Write(current, v3);
		CHECK(!WorkspaceStore::Load(current, &loaded, &error) && error.rfind("version", 0) == 0);
		CHECK(!WorkspaceStore::Save(current, withTop, &error) && error.rfind("version", 0) == 0);
		CHECK(Read(current) == v3 && Read(old) == damaged && Read(backup) == v3);
	}

	void CheckWindowStrips()
	{
		Scratch scratch;
		auto state = Example(scratch.Root / "project");
		const auto path = scratch.Root / "layout.json.v4";
		const auto backup = fs::path(path).concat(".bak");
		const std::string script = state.Active;
		state.Active.clear();
		state.Main.Floating.clear();
		// An empty strip remains a destination, even when the target is
		// restored later than the browser pointing at it.
		state.Targets["content_browser"] = "top:main";
		auto& mixed = state.Windows.front();
		mixed.Active = "settings";
		mixed.Layout.Floating = { { "prefs", mixed.Rect, true, mixed.Key, false },
			{ mixed.Active, mixed.Rect, true, mixed.Key, true } };
		WorkspaceWindowSnapshot pure;
		pure.Key = "float:window#6";
		pure.Rect = { 112, 80, 960, 640 };
		pure.Active = "docview#7";
		pure.Layout.Floating = { { script, pure.Rect, true, pure.Key, false },
			{ pure.Active, pure.Rect, true, pure.Key, true } };
		state.Sources[pure.Active] = "material:" + Material;
		state.Targets["content_browser#4"] = "top:" + pure.Key;
		state.Windows.push_back(pure);
		std::string error;
		CHECK(WorkspaceStore::Save(path, state, &error) && error.empty());
		const auto original = Read(path);
		WorkspaceSnapshot loaded;
		CHECK(WorkspaceStore::Load(path, &loaded, &error) && error.empty());
		Verify(state, loaded);
		CHECK(loaded.Windows.back().Layout.FirstPanel().empty());
		CHECK(loaded.Windows.back().Layout.Floating.front().Panel == script);
		CHECK(loaded.Windows.back().Layout.Floating.back().GroupActive);
		CHECK(loaded.Sources.at(pure.Active) == loaded.Sources.at("docview#5"));
		CHECK(loaded.Windows.front().Layout.IsActive("docview#5"));

		auto rejected = [&](const WorkspaceSnapshot& bad) {
			CHECK(!WorkspaceStore::Save(path, bad, &error) && !error.empty());
			CHECK(Read(path) == original && !fs::exists(backup));
		};
		auto bad = state;
		bad.Windows.back().Layout.Floating.front().Panel = "prefs";
		rejected(bad); // strip vs. another strip
		bad = state;
		bad.Windows.back().Layout.Floating.front().Panel = "docview#5";
		rejected(bad); // strip vs. another window's split
		bad = state;
		bad.Windows.front().Layout.Floating.front().Panel = Plugin;
		rejected(bad); // v2 would silently drop a duplicate of its own tree
		bad = state;
		bad.Windows.back().Layout.Floating.front().Attached = false;
		rejected(bad);
		bad = state;
		bad.Windows.back().Layout.Floating.front().Group = "main";
		rejected(bad);
		bad = state;
		bad.Windows.back().Layout.Floating.front().GroupActive = true;
		rejected(bad);
		bad = state;
		bad.Windows.back().Layout.Floating.back().GroupActive = false;
		rejected(bad);
		bad = state;
		bad.Windows.back().Active.clear();
		rejected(bad);
		bad = state;
		bad.Windows.front().Active = script;
		rejected(bad);
		bad = state;
		bad.Windows.back().Layout.Floating.clear();
		rejected(bad);
		bad = state;
		bad.Windows.front().Layout.Root.Children.front().GroupId = "top:" + pure.Key;
		rejected(bad);
		bad = state;
		bad.Targets["content_browser#4"] = "top:unknown";
		rejected(bad);
		bad = state;
		bad.Targets["content_browser#9"] = "group#2";
		rejected(bad);
		bad = state;
		bad.MainClosed = true;
		bad.Main = {};
		rejected(bad); // neither that browser nor top:main survives

		// Keep the other views and the selected destination after partial
		// damage. A bad target must not remove the browser that points at it.
		Write(path, Replace(original, R"("active":"docview#7")", R"("active":"gone")"));
		CHECK(WorkspaceStore::Load(path, &loaded, &error) && !error.empty());
		Verify(state, loaded);
		Write(path, Replace(original, R"("panel":"settings")", R"("panel":null)"));
		CHECK(WorkspaceStore::Load(path, &loaded, &error) && !error.empty());
		CHECK(loaded.Windows.front().Active == "docview#5" && loaded.Windows.front().Layout.IsActive("docview#5"));
		CHECK(loaded.Windows.front().Layout.Floating.size() == 1 && !loaded.Windows.front().Layout.Floating.front().GroupActive);
		Write(path, Replace(original, R"("panel":"docview#7")", R"("panel":null)"));
		CHECK(WorkspaceStore::Load(path, &loaded, &error) && !error.empty());
		CHECK(loaded.Windows.size() == 2 && loaded.Windows.back().Active == script);
		CHECK(loaded.Windows.back().Layout.Floating.size() == 1 && loaded.Windows.back().Layout.Floating.front().GroupActive);
		Write(path, Replace(original, R"("top:float:window#6")", R"("top:removed")"));
		CHECK(WorkspaceStore::Load(path, &loaded, &error) && !error.empty());
		CHECK(!loaded.Targets.count("content_browser#4") && loaded.Targets.at("content_browser") == "top:main");
		CHECK(loaded.Windows.size() == 2 && loaded.Windows.front().Layout.Contains("content_browser#4"));
		Write(path, original);

		// Preserve selection in the dock tree while top pages are inactive.
		auto dormant = state;
		dormant.Windows.front().Active = "docview#5";
		dormant.Windows.front().Layout.Floating.back().GroupActive = false;
		dormant.Main = {};
		dormant.Targets.erase("content_browser");
		const auto emptyMain = scratch.Root / "empty-main.v4";
		CHECK(WorkspaceStore::Save(emptyMain, dormant, &error));
		CHECK(WorkspaceStore::Load(emptyMain, &loaded, &error) && error.empty());
		Verify(dormant, loaded);
		dormant.MainClosed = true;
		auto closedTarget = dormant;
		closedTarget.Targets["content_browser#4"] = "top:main";
		rejected(closedTarget);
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

		// A sole top page in the initial window must also be visible.
		WorkspaceSnapshot only;
		only.Main.Floating.push_back({ script, pure.Rect, true, "main", false });
		CHECK(!WorkspaceStore::Save(path, only, &error));
		only.Main.Floating.front().GroupActive = true;
		only.Active = script;
		CHECK(WorkspaceStore::Save(path, only, &error));
		CHECK(WorkspaceStore::Load(path, &loaded, &error) && error.empty());
		Verify(only, loaded);
	}

	void CheckPartialDamage()
	{
		Scratch scratch;
		const auto state = Example(scratch.Root / "project");
		const auto path = scratch.Root / "layout.json.v4";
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
		CHECK(!loaded.Targets.count("content_browser#4"));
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
			Replace(original, R"("version":4)", R"("version":4,"version":5)"),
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
		CheckBindingConflicts();
		CheckPersistence();
		CheckLegacyImport();
		CheckWindowStrips();
		CheckPartialDamage();
		std::puts("Workspace v4 persistence and v3 import tests passed");
		return 0;
	}
	catch (const std::exception& error)
	{
		std::fprintf(stderr, "Workspace persistence test failed: %s\n", error.what());
		return 1;
	}
}
