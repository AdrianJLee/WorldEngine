#include "World/WUI/WuiLayoutStore.h"
#include "World/WUI/WuiJson.h"
#include "../../Editor/src/WUI/Shell/WindowPlacement.h"
#include "../../Editor/src/WUI/Shell/WorkspaceDisplays.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

namespace
{
	using namespace World::Wui;
	namespace fs = std::filesystem;

	void Check(bool condition, const char* expression, int line)
	{
		if (!condition)
			throw std::runtime_error("line " + std::to_string(line) + ": " + expression);
	}

#define CHECK(expression) Check(static_cast<bool>(expression), #expression, __LINE__)

	struct Scratch
	{
		fs::path Root = fs::temp_directory_path() /
			("world-workspace-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
		Scratch() { CHECK(fs::create_directory(Root)); }
		~Scratch() { std::error_code ec; fs::remove_all(Root, ec); }
	};

	std::string Read(const fs::path& path)
	{
		std::ifstream file(path, std::ios::binary);
		CHECK(file);
		return std::string((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
	}

	const std::vector<PanelId> Panels = { "hierarchy", "properties", "content_browser", "view", "profiler",
		"systems", "memory", "operations", "save", "levels", "data_layers", "sequencer_panel", "terrain_editor",
		"foliage_editor", "pcg_editor", "navmesh", "physicspainter" };

	WuiRect Bounds(const DockLayout& layout, const PanelId& id)
	{
		std::vector<std::pair<PanelId, WuiRect>> bounds;
		layout.ComputeRects({ 0, 0, 1440, 900 }, &bounds);
		CHECK(bounds.size() == Panels.size());
		const auto panel = std::find_if(bounds.begin(), bounds.end(), [&](const auto& item) { return item.first == id; });
		CHECK(panel != bounds.end());
		return panel->second;
	}

	void CheckDocking()
	{
		const auto scene = DockLayout::Workspace(Panels, WorkspacePreset::Scene);
		CHECK(scene.IsActive("hierarchy") && scene.IsActive("view") && scene.IsActive("properties"));
		CHECK(scene.IsActive("content_browser") && scene.HasContentStrip());
		const auto left = Bounds(scene, "hierarchy"), view = Bounds(scene, "view");
		const auto right = Bounds(scene, "properties"), browser = Bounds(scene, "content_browser");
		CHECK(std::abs(left.X + left.W - view.X) < 0.01f);
		CHECK(std::abs(view.X + view.W - right.X) < 0.01f);
		CHECK(std::abs(right.X + right.W - browser.W) < 0.01f);
		CHECK(view.W > left.W && view.W > right.W);
		CHECK(std::abs(view.Y + view.H - browser.Y) < 0.01f && browser.X == left.X);
		CHECK(std::abs(browser.Y + browser.H - 900) < 0.01f);
		auto wide = DockLayout::Workspace(Panels, WorkspacePreset::WideViewport);
		CHECK(wide.ContentCollapsed && !wide.IsActive("content_browser"));
		CHECK(Bounds(wide, "content_browser").H == 24);
		CHECK(Bounds(wide, "view").H > view.H && Bounds(wide, "view").W > view.W);
		CHECK(wide.Activate("content_browser") && !wide.ContentCollapsed);
		CHECK(Bounds(wide, "content_browser").H == browser.H);
		const auto animation = DockLayout::Workspace(Panels, WorkspacePreset::Animation);
		CHECK(animation.IsActive("sequencer_panel") && !animation.IsActive("content_browser"));
		CHECK(Bounds(animation, "sequencer_panel").H > browser.H);
	}

	void CheckDisplayRecovery(const fs::path& file, const DockFloat& script, WuiRect left, WuiRect primary)
	{
		using namespace World::EditorShellDetail::WindowPlacement;
		// Reuse the reloaded project document, group and physical desktop from
		// CheckWorkspaceFiles. The simulated panels have the same model but
		// distinct device interfaces. No native monitor is changed by this test.
		const std::string key = "float:" + script.Panel;
		const Display external { "DISPLAY#Model#External", left, 144 };
		const Display laptop { "DISPLAY#Model#Internal", primary, 96 };
		const Desktop both { external, laptop }, single { laptop };
		const Position original { external, script.Rect, false };
		const Position osFallback { laptop, Fit(script.Rect, primary, 1.0f), false };
		const Observation mounted { true, true }, changed { false, true };
		Memory record;
		CHECK(Resolve(record, original, both, mounted, 1.0f) == original);
		const auto temporary = Resolve(record, osFallback, single, changed, 1.0f);
		CHECK(temporary.Screen == laptop && CanGrab(temporary.Normal, primary, 1.0f));
		CHECK(temporary.Normal.W * external.Dpi == script.Rect.W * laptop.Dpi);
		CHECK(temporary.Normal.H * external.Dpi == script.Rect.H * laptop.Dpi);
		const float relativeX = (script.Rect.X - left.X) / (left.W - script.Rect.W);
		const float relativeY = (script.Rect.Y - left.Y) / (left.H - script.Rect.H);
		CHECK(std::abs(temporary.Normal.X - primary.X - relativeX * (primary.W - temporary.Normal.W)) <= 0.5f);
		CHECK(std::abs(temporary.Normal.Y - primary.Y - relativeY * (primary.H - temporary.Normal.H)) <= 0.5f);
		record.Current = temporary;
		CHECK(record.Home == original && !record.User);

		// A real second read of the display payload after a single-screen exit.
		World::WorkspaceDisplays session;
		session.Remember(key, record);
		Memory main;
		const Position maximized { laptop, osFallback.Normal, true };
		CHECK(Resolve(main, maximized, both, mounted, 1.0f) == maximized);
		session.Remember("main", main);
		std::string error;
		CHECK(WuiLayoutStore::SaveJson(file, session.Serialize(), &error));
		World::WorkspaceDisplays reboot;
		CHECK(reboot.Deserialize(Read(file)));
		CHECK(reboot.Find(key) && *reboot.Find(key) == record);
		CHECK(reboot.Find("main") && *reboot.Find("main") == main);
		CHECK(!reboot.Find("float:closed"));
		auto primaryRecord = *reboot.Find("main");
		CHECK(Resolve(primaryRecord, maximized, single, changed, 1.0f) == maximized);
		CHECK(Resolve(primaryRecord, osFallback, single, {}, 1.0f) == osFallback);
		primaryRecord.Current = osFallback;
		CHECK(primaryRecord.User && primaryRecord.Home.Maximized);
		CHECK(Resolve(primaryRecord, osFallback, both, changed, 1.0f) == osFallback);
		CHECK(Resolve(primaryRecord, osFallback, both, { false, false, false, true }, 1.0f) == maximized);
		auto live = *reboot.Find(key);
		CHECK(Resolve(live, osFallback, single, mounted, 1.0f) == temporary);
		CHECK(Resolve(live, temporary, both, changed, 1.0f) == original);

		// A resize and move made during the outage survive reattachment AND
		// another restart. Only the explicit restore command returns this window.
		const Position adjusted { laptop, Fit({ primary.X, primary.Y, script.Rect.W, script.Rect.H }, primary, 1), false };
		live = record;
		CHECK(Resolve(live, adjusted, single, {}, 1.0f) == adjusted);
		live.Current = adjusted;
		CHECK(live.User && *live.User == adjusted && live.Home == original);
		reboot.Remember(key, live);
		CHECK(WuiLayoutStore::SaveJson(file, reboot.Serialize(), &error));
		World::WorkspaceDisplays second;
		CHECK(second.Deserialize(Read(file)) && second.Find(key));
		auto resumed = *second.Find(key);
		CHECK(Resolve(resumed, original, both, mounted, 1.0f) == adjusted);
		CHECK(Resolve(resumed, adjusted, both, changed, 1.0f) == adjusted);
		const Observation restore { false, false, false, true };
		CHECK(Resolve(resumed, adjusted, single, restore, 1.0f) == adjusted && resumed.User);
		CHECK(Resolve(resumed, adjusted, both, restore, 1.0f) == original && !resumed.User);
		// An interactive move ending during the same sample as reconnection
		// must not be mistaken for Win32's emergency repositioning.
		live = record;
		const Observation dragEnd { false, true, true };
		CHECK(Resolve(live, adjusted, both, dragEnd, 1.0f) == adjusted && live.User);

		// Relocate the same physical panel above primary, rotate it and change
		// to 200%. Restoring its original geometry must give exact device pixels.
		const Display rotated { external.Id, { 0, -left.W, left.H, left.W }, 192 };
		live = record;
		const auto portrait = Resolve(live, temporary, { laptop, rotated }, changed, 1.0f);
		CHECK(portrait.Screen == rotated && portrait.Normal.W == rotated.Work.W);
		CHECK(portrait.Normal.H * external.Dpi == original.Normal.H * rotated.Dpi);
		CHECK(CanGrab(portrait.Normal, rotated.Work, 2.0f));
		live.Current = portrait;
		CHECK(Resolve(live, portrait, both, changed, 1.0f) == original);
		const Display newPrimary { external.Id, { 0, 0, left.W, left.H }, external.Dpi };
		const auto switched = Project(original, newPrimary, 1.0f);
		CHECK(switched.Normal.X == script.Rect.X - left.X && switched.Normal.Y == script.Rect.Y - left.Y);
		CHECK(Project(maximized, rotated, 1.0f).Maximized);
		// Ambiguous identity or a failed device query must not move a reachable
		// window to a look-alike. A bad payload must not replace good memory.
		live = record;
		CHECK(Resolve(live, temporary, { laptop, external, rotated }, changed, 1.0f) == temporary);
		CHECK(Resolve(live, temporary, { laptop, { "", left, 144 } }, changed, 1.0f) == temporary);
		const auto before = second.Serialize();
		CHECK(!second.Deserialize("{") && !second.Deserialize(R"({"version":2,"windows":[]})"));
		CHECK(!second.Deserialize(std::string(1024, '[') + std::string(1024, ']')));
		auto damaged = JsonValue::Parse(before, &error);
		CHECK(damaged && damaged->Find("windows") && damaged->Find("windows")->Array.size() == 2);
		auto& rows = damaged->Object.back().second.Array;
		rows.push_back(rows.front());
		CHECK(!second.Deserialize(damaged->Dump()));
		rows.pop_back();
		auto& dpi = rows.front().Object[2].second.Array[1];
		dpi = JsonValue::MakeNumber(0);
		CHECK(!second.Deserialize(damaged->Dump()));
		rows.front().Object.clear();
		CHECK(!second.Deserialize(damaged->Dump()) && second.Serialize() == before);
	}

	void CheckWorkspaceFiles()
	{
		Scratch scratch;
		auto source = fs::absolute("templates/project-example");
		if (!fs::exists(source / "project.we.yaml"))
			source = fs::path(__FILE__).parent_path().parent_path().parent_path() / "templates/project-example";
		const auto first = scratch.Root / "one", second = scratch.Root / "two", moved = scratch.Root / "moved";
		const std::string material = "materials/glass_red.wmat";
		const std::string scriptA = "scripts/components/CoopKey.luau", scriptB = "scripts/components/SwitchMechanism.luau";
		for (const auto& folder : { first, second })
		{
			CHECK(fs::create_directory(folder));
			CHECK(fs::copy_file(source / "project.we.yaml", folder / "project.we.yaml"));
			for (const auto& logical : { material, scriptA, scriptB })
			{
				const auto asset = folder / "assets" / logical;
				fs::create_directories(asset.parent_path());
				CHECK(fs::copy_file(source / "assets" / logical, asset) && fs::file_size(asset) > 0);
			}
		}
		CHECK(Read(first / "project.we.yaml") == Read(second / "project.we.yaml"));
		const auto a = WuiLayoutStore::PathsFor(scratch.Root, first);
		const auto b = WuiLayoutStore::PathsFor(scratch.Root, second);
		CHECK(a.Layout != b.Layout && a.Browser != b.Browser && a.Personal == b.Personal);
		CHECK(a.Legacy == scratch.Root / "wui-layout.json");
		fs::rename(first, moved);
		const auto renamed = WuiLayoutStore::PathsFor(scratch.Root, moved);
		CHECK(renamed.Layout == a.Layout && renamed.Browser == a.Browser);
		const auto overridePath = scratch.Root / "override" / "layout.json";
		const auto isolated = WuiLayoutStore::PathsFor(scratch.Root, moved, overridePath);
		CHECK(isolated.Layout == overridePath && isolated.Legacy.empty());
		CHECK(isolated.Personal.parent_path() == isolated.Browser.parent_path());
		CHECK(isolated.Personal.parent_path().parent_path() == overridePath.parent_path());
		CHECK(isolated.Personal != a.Personal && isolated.Browser != a.Browser);

		// Keep all writes under Scratch, even when PathsFor points at a real editor profile.
		const auto personal = isolated.Personal;
		const auto projectA = scratch.Root / a.Layout.parent_path().filename();
		const auto projectB = scratch.Root / b.Layout.parent_path().filename();
		auto scene = DockLayout::Workspace(Panels, WorkspacePreset::Scene);
		const auto wide = DockLayout::Workspace(Panels, WorkspacePreset::WideViewport);
		// Persist the actual template documents on a secondary desktop to
		// the left and above primary, including the top taskbar work inset.
		const WuiRect same { -1536, -196, 900, 600 };
		scene.Floating = {
			{ "script:" + scriptA, same, false, "scripts", false },
			{ "script:" + scriptB, same, false, "scripts", true },
			{ "material:" + material, same, false, "material", true },
			{ "settings", same, true, "main", true }
		};
		scene.FloatMemory.push_back(scene.Floating.front());
		std::string error;
		CHECK(WuiLayoutStore::Save(isolated.Layout, scene, &error));
		DockLayout restored;
		CHECK(WuiLayoutStore::Load(isolated.Layout, wide, &restored, &error));
		CHECK(restored.Floating.size() == 4 && restored.FloatMemory.size() == 1);
		CHECK(restored.Floating[0].Group == restored.Floating[1].Group);
		CHECK(!restored.Floating[0].GroupActive && restored.Floating[1].GroupActive);
		CHECK(restored.Floating[1].Group != restored.Floating[2].Group);
		CHECK(restored.Floating[3].Attached && restored.Floating[3].GroupActive);
		namespace placement = World::EditorShellDetail::WindowPlacement;
		const auto saved = restored.Floating[0].Rect;
		const auto equal = [](WuiRect a, WuiRect b) {
			return a.X == b.X && a.Y == b.Y && a.W == b.W && a.H == b.H;
		};
		CHECK(equal(saved, same) && equal(restored.FloatMemory.front().Rect, same));
		const WuiRect left { -1920, -256, 1920, 1040 };
		const WuiRect primary { 48, 32, 1872, 1048 };
		CheckDisplayRecovery(projectA / "displays.json", restored.Floating[0], left, primary);
		CHECK(placement::CanGrab(saved, left, 1.5f));
		CHECK(!placement::CanGrab(saved, primary, 1.5f));
		CHECK(equal(placement::Fit(saved, left, 1.5f), saved));
		const auto recovered = placement::Fit(saved, primary, 1.5f);
		CHECK(equal(recovered, { primary.X, primary.Y, same.W, same.H }));
		CHECK(equal(placement::Fit(recovered, primary, 1.0f), recovered));
		// An overlapping body does not help when the draggable strip is above the desktop.
		CHECK(!placement::CanGrab({ 100, -80, same.W, same.H }, primary, 1.0f));
		CHECK(placement::CanGrab({ -300, 100, same.W, same.H }, primary, 1.5f));
		CHECK(!placement::CanGrab({ primary.X - same.W + 102, 100, same.W, same.H }, primary, 1.0f));
		CHECK(placement::CanGrab({ 1800, 100, same.W, same.H }, primary, 1.0f));
		CHECK(!placement::CanGrab({ 1800, 100, same.W, same.H }, primary, 1.5f));
		CHECK(!placement::CanGrab({ 1910, 100, same.W, same.H }, primary, 1.5f));
		CHECK(equal(placement::Fit({ -5000, 4000, 8192, 4096 }, left, 2.0f), left));
		CHECK(equal(placement::Fit({ 5000, 4000, 80, 60 }, primary, 1.5f), { 1560, 840, 360, 240 }));
		const WuiRect tiny { -160, 24, 160, 112 };
		CHECK(equal(placement::Fit(saved, tiny, 2.0f), tiny));
		const float bad = std::numeric_limits<float>::quiet_NaN();
		const auto repaired = placement::Fit({ bad, bad, bad, bad }, primary, bad);
		CHECK(equal(repaired, { primary.X, primary.Y, 240, 160 }));
		restored.ApplyWorkspace(wide);
		CHECK(restored.ContentCollapsed && restored.Floating.size() == 4 && restored.FloatMemory.size() == 1);
		CHECK(restored.FindFloat("script:" + scriptB)->GroupActive);
		restored.Floating[0].GroupActive = true;
		DockLayout unique;
		CHECK(DockLayout::Deserialize(restored.Serialize(), &unique, &error));
		CHECK(unique.Floating[0].GroupActive && !unique.Floating[1].GroupActive);

		const std::string name = u8"场景布局";
		CHECK(WuiLayoutStore::SavePreset(personal, name, scene, false, &error));
		CHECK(!WuiLayoutStore::SavePreset(personal, name, wide, false, &error));
		CHECK(!WuiLayoutStore::SavePreset(personal, "../outside", scene, false, &error));
		CHECK(!WuiLayoutStore::SavePreset(personal, "missing", scene, true, &error));
		CHECK(WuiLayoutStore::ListPresets(personal) == std::vector<std::string>{ name });
		DockLayout projectOne, projectTwo;
		CHECK(WuiLayoutStore::LoadPreset(personal, name, &projectOne, &error));
		CHECK(WuiLayoutStore::LoadPreset(personal, name, &projectTwo, &error));
		CHECK(projectOne.Floating.empty() && projectOne.FloatMemory.empty());
		CHECK(!projectOne.ContentCollapsed && !projectTwo.ContentCollapsed);
		projectOne.Root.Children.front().Ratio = 0.16f;
		projectTwo.Root.Children.front().Ratio = 0.24f;
		CHECK(WuiLayoutStore::Save(projectA / "layout.json", projectOne, &error));
		CHECK(WuiLayoutStore::Save(projectB / "layout.json", projectTwo, &error));
		CHECK(WuiLayoutStore::SaveJson(projectA / "browser.json",
			R"({"scope":"content","roots":{"content":{"current":"materials","search":"glass"}}})", &error));
		CHECK(WuiLayoutStore::SaveJson(projectB / "browser.json",
			R"({"scope":"content","roots":{"content":{"current":"scripts/components","search":"CoopKey"}}})", &error));
		CHECK(!WuiLayoutStore::SaveJson(projectA / "browser.json", "{", &error));
		const auto filterA = JsonValue::Parse(Read(projectA / "browser.json"), &error);
		const auto filterB = JsonValue::Parse(Read(projectB / "browser.json"), &error);
		CHECK(filterA && filterB);
		const auto* rootA = filterA->Find("roots")->Find("content");
		const auto* rootB = filterB->Find("roots")->Find("content");
		CHECK(rootA->Find("current")->AsString() == "materials" && rootA->Find("search")->AsString() == "glass");
		CHECK(rootB->Find("current")->AsString() == "scripts/components" && rootB->Find("search")->AsString() == "CoopKey");
		DockLayout one, two;
		CHECK(WuiLayoutStore::Load(projectA / "layout.json", {}, &one, &error));
		CHECK(WuiLayoutStore::Load(projectB / "layout.json", {}, &two, &error));
		CHECK(Bounds(one, "hierarchy").W < Bounds(scene, "hierarchy").W);
		CHECK(Bounds(two, "hierarchy").W > Bounds(scene, "hierarchy").W);
		CHECK(WuiLayoutStore::LoadPreset(personal, name, &restored, &error));
		CHECK(Bounds(restored, "hierarchy").W == Bounds(scene, "hierarchy").W);
		CHECK(restored.Floating.size() == 4 && restored.FloatMemory.size() == 1);
		CHECK(WuiLayoutStore::SavePreset(personal, name, wide, true, &error));
		CHECK(WuiLayoutStore::LoadPreset(personal, name, &restored, &error) && restored.ContentCollapsed);
		CHECK(!one.ContentCollapsed && !two.ContentCollapsed);

		auto legacy = DockLayout::Default(Panels);
		legacy.Floating = { { "script:" + scriptA, same }, { "script:" + scriptB, same } };
		CHECK(WuiLayoutStore::Save(a.Legacy, legacy, &error));
		CHECK(WuiLayoutStore::Load(a.Legacy, scene, &restored, &error));
		CHECK(restored.Floating.size() == 2 && restored.Floating[0].Group.empty() && restored.Floating[1].Group.empty());
		CHECK(!restored.ContentCollapsed && restored.Root.Direction == WuiDirection::Row);
		CHECK(WuiLayoutStore::SaveJson(isolated.Layout, R"({"root":{"type":"tabs","panels":["view","view"]}})", &error));
		CHECK(!WuiLayoutStore::Load(isolated.Layout, scene, &restored, &error));
		CHECK(restored.Serialize() == scene.Serialize());
		CHECK(!DockLayout::Deserialize(R"({"root":{"type":"split","ratio":0,"children":[]}})", &restored, nullptr));
	}
}

int main()
{
	try
	{
		CheckDocking();
		CheckWorkspaceFiles();
		std::puts("WUI workspace tests passed");
		return 0;
	}
	catch (const std::exception& error)
	{
		std::fprintf(stderr, "WUI workspace test failed: %s\n", error.what());
		return 1;
	}
}
