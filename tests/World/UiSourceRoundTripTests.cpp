#include "WUI/UiDocumentSession.h"
#include "WUI/UiAssetOperations.h"
#include "WUI/UiAssetReferences.h"
#include "World/Asset/ProjectManifest.h"
#include "World/Level/Authoring/LevelPackage.h"
#include "World/UI/UiBehavior.h"
#include "World/UI/UiHost.h"
#include "World/UI/UiComponents.h"
#include "World/UI/UiEntryResolver.h"
#include "World/UI/UiLuauDocument.h"
#include "World/UI/UiScreen.h"
#include "World/UI/UiThemePackages.h"
#include "World/Utils/Paths.h"
#include "World/WUI/WuiLocalization.h"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace
{
	namespace fs = std::filesystem;
	using namespace World;
	using namespace World::UI;

#define CHECK(expression) do { if (!(expression)) throw std::runtime_error( \
	std::string("line ") + std::to_string(__LINE__) + ": " #expression + " " + error); } while (false)

	struct Scratch
	{
		fs::path Root = fs::temp_directory_path() / ("world-layout-" + NewUiKey());
		Scratch() { fs::create_directories(Root); }
		~Scratch() { std::error_code ec; fs::remove_all(Root, ec); }
	};

	std::string Read(const fs::path& path)
	{
		std::ifstream stream(path, std::ios::binary);
		if (!stream) throw std::runtime_error("Missing source: " + path.string());
		return std::string(std::istreambuf_iterator<char>(stream), {});
	}

	void Write(const fs::path& path, const std::string& text)
	{
		std::ofstream stream(path, std::ios::binary | std::ios::trunc);
		stream.write(text.data(), static_cast<std::streamsize>(text.size()));
		stream.close();
		if (!stream) throw std::runtime_error("Cannot write " + path.string());
	}

	struct ReferencedProject
	{
		Scratch ScratchDir;
		fs::path Root = ScratchDir.Root / "assets";
		fs::path Manifest = ScratchDir.Root / "project.we.yaml";
		fs::path LevelFile = Root / "scenes/GameUiShowcase.wlevel";
		fs::path Keep = Root / "ui/theme.keep.yaml";
		fs::path Parts = Root / "ui/Shared";
		fs::path Layout;
		fs::path Pages[2] { Root / "ui/shell.wui", Root / "ui/shell.ui.luau" };
		fs::path Script = Root / "scripts/ui/Actions.luau";
		std::string Logical;
		UiDocument Definition;
		std::string InstanceKey[2], Override;

		static std::string Bytes(const fs::path& path, const UiDocument& doc)
		{
			const auto header = UiDocumentSession::IsLuau(path) ? "-- retain this source line\n" : "\xef\xbb\xbf# retain this source line\n";
			return header + (UiDocumentSession::IsLuau(path) ? UiLuauDocument::Serialize(doc) : UiDocumentIO::Serialize(doc));
		}

		explicit ReferencedProject(const std::string& extension)
		{
			std::string error;
			const auto project = fs::absolute("templates/project-example");
			const auto fixture = project / "assets/ui";
			fs::create_directories(Parts);
			fs::create_directories(Script.parent_path());
			fs::create_directories(LevelFile.parent_path());
			Layout = Parts / ("Action.v2" + extension);
			Logical = Layout.lexically_relative(Root).generic_u8string();
			UiDocument source;
			CHECK(UiDocumentIO::LoadFile(fixture / ("showcase_actions" + extension), source, &error));
			CHECK(MakeUiComponentDefinition(source, source.Nodes.front(), Definition, &error));
			auto& root = Definition.Nodes.front();
			root.On[0].Command = "ui.open:" + Logical;
			CHECK(SetUiComponentPublic(root, UiComponentKind::Action, "Click", true, &error));
			std::vector<UiComponentField> fields;
			CHECK(DescribeUiComponent(Definition, fields, &error) && fields.size() == 1);
			Override = fields.front().Override;
			Write(Layout, Bytes(Layout, Definition));
			for (size_t i = 0; i < 2; ++i)
			{
				UiDocument page;
				CHECK(UiDocumentIO::LoadFile(fixture / (i ? "showcase_actions.ui.luau" : "showcase_actions.wui"), page, &error));
				UiNode instance;
				CHECK(MakeUiComponentInstance(Definition, Logical, instance, &error));
				CHECK(SetUiComponentOverride(instance, Definition, Override, "ui.open:" + Logical, &error));
				InstanceKey[i] = instance.NodeKey;
				auto& control = page.Nodes.front();
				for (auto& prop : control.Props) if (prop.Name == "label") prop.Value = Logical;
				control.On[0].Command = EncodeUiSteps({ { "set", control.NodeKey, "label", Logical }, { "open", Logical } });
				control.On.push_back({ "Commit", "ui.open:ui/Other/Action.v2" + extension });
				page.Nodes.push_back(instance);
				Write(Pages[i], Bytes(Pages[i], page));
			}
			auto level = Read(project / "assets/scenes/GameUiShowcase.wlevel");
			const auto world = level.find("World:");
			CHECK(world != std::string::npos);
			level.insert(world + 6, "\n  ui_entry: '" + Logical + "' # preserve this comment");
			Write(LevelFile, level);
			Write(Manifest, "\xef\xbb\xbf" + Read(project / "project.we.yaml") + "\nui_entry: " + Logical + " # preserve this comment\n");
			Write(Keep, "FormatVersion: 1\nKeep: []\nDynamic: ['" + Logical + "', 'scripts/ui/Actions.luau'] # keep comment\n");
			Write(Script, "-- ui.open(\"" + Logical + "\")\nlocal label = '" + Logical +
				"'\nreturn { other = function() ui.open('ui/Other/Action.v2" + extension + "') end }\n");
		}

		void Verify(const fs::path& current)
		{
			std::string error;
			const auto target = current.lexically_relative(Root).generic_u8string();
			Asset::ProjectManifest manifest;
			CHECK(Asset::ProjectManifest::Load(Manifest, &manifest, &error) && manifest.UiEntry == target);
			Level::LevelPackage package;
			CHECK(package.LoadEntry(LevelFile, &error) && package.GetWorld().UiEntry == target);
			CHECK(Read(Manifest).find("# preserve this comment") != std::string::npos);
			CHECK(Read(Manifest).rfind("\xef\xbb\xbf", 0) == 0 && Read(Pages[0]).rfind("\xef\xbb\xbf", 0) == 0);
			CHECK(Read(LevelFile).find("# preserve this comment") != std::string::npos);
			const auto keep = Read(Keep);
			CHECK(keep.find(target) != std::string::npos && keep.find("'scripts/ui/Actions.luau'] # keep comment") != std::string::npos);
			UiDocument definition;
			CHECK(UiDocumentIO::LoadFile(current, definition, &error));
			CHECK(definition.DocumentKey == Definition.DocumentKey && definition.Nodes[0].NodeKey == Definition.Nodes[0].NodeKey);
			CHECK(definition.Nodes[0].On[0].Command == "ui.open:" + target);
			for (size_t i = 0; i < 2; ++i)
			{
				UiDocument page;
				CHECK(UiDocumentIO::LoadFile(Pages[i], page, &error));
				CHECK(Read(Pages[i]).find("retain this source line") != std::string::npos);
				CHECK(page.Nodes.at(1).NodeKey == InstanceKey[i]);
				CHECK(page.Nodes.at(1).FindProp("componentSource")->Value == target);
				CHECK(page.Nodes.at(1).FindProp("componentKey")->Value == definition.DocumentKey);
				CHECK(page.Nodes.at(1).FindProp(Override)->Value == "ui.open:" + target);
				CHECK(page.Nodes[0].FindProp("label")->Value == Logical);
				CHECK(page.Nodes[0].On[1].Command.find("ui/Other/Action.v2") != std::string::npos);
				UiBehaviorSteps steps;
				CHECK(DecodeUiSteps(page.Nodes[0].On[0].Command, steps, error));
				CHECK(steps.size() == 2 && steps[0][3] == Logical && steps[1][1] == target);
				CHECK(ExpandUiComponents(page, &error, [&](const auto& path, UiDocument& out, std::string* diagnostic) {
					return UiDocumentIO::LoadFile(Root / fs::u8path(path), out, diagnostic);
				}));
				CHECK(page.Nodes[1].NodeKey == InstanceKey[i] && page.Nodes[1].On[0].Command == "ui.open:" + target);
			}
		}
	};

	void TestReferenceMigration(const std::string& extension)
	{
		std::string error;
		ReferencedProject p(extension);
		const auto script = Read(p.Script);
		const auto old = Read(p.Layout);
		const auto originalManifest = Read(p.Manifest);
		const auto renamed = p.Parts / (extension == ".wui" ? "action.V2.WUI" : "action.V2.UI.LUAU");
		const auto spelling = renamed.lexically_relative(p.Root).generic_u8string();
		CHECK(ResolveUiEntry(spelling, {}).Mode == UiEntryMode::Document);
		CHECK(ResolveUiEntry({}, spelling).Target == spelling);
		auto original = UiDocumentSession::Open(p.Layout, &error);
		auto reference = UiDocumentSession::Open(p.Pages[1], &error);
		CHECK(original && reference && original->Valid() && reference->Valid());
		auto edit = reference->Document();
		edit.Nodes[0].DisplayName += " (unsaved)";
		CHECK(reference->Edit(edit, "Keep local text", reference->Revision(), &error));
		auto source = original->Document();
		source.Nodes[0].DisplayName += " (source draft)";
		CHECK(original->Edit(source, "Keep source draft", original->Revision(), &error));
		const auto occupied = p.Parts / ("Occupied" + extension);
		Write(occupied, old);
		CHECK(!UiAssetOperations::Move(p.Layout, occupied, &error));
		CHECK(Read(occupied) == old && Read(p.Manifest) == originalManifest && Read(p.Layout) == old);
		fs::remove(occupied);
		CHECK(UiAssetOperations::Move(p.Layout, renamed, &error));
		p.Verify(renamed);
		CHECK(original->File() == renamed && original->Dirty());
		CHECK(original->Document().Nodes[0].DisplayName == source.Nodes[0].DisplayName);
		CHECK(reference->Dirty() && reference->Document().Nodes[0].DisplayName == edit.Nodes[0].DisplayName);
		const auto folder = p.Root / "ui" / fs::u8path(u8"菜单.副本");
		CHECK(UiAssetOperations::Move(p.Parts, folder, &error));
		const auto current = folder / renamed.filename();
		p.Verify(current);
		CHECK(original->File() == current && UiDocumentSession::Find(current) == original);
		auto cached = renamed.lexically_relative(p.Root).generic_u8string();
		CHECK(UiAssetOperations::RemapEntry(p.Root, p.Parts, folder, cached));
		CHECK(cached == current.lexically_relative(p.Root).generic_u8string());
		std::string different = "ui/Other/" + renamed.filename().u8string();
		CHECK(!UiAssetOperations::RemapEntry(p.Root, p.Parts, folder, different));
		CHECK(reference->Undo(&error) && !reference->Dirty());
		CHECK(reference->Document().Nodes[1].FindProp("componentSource")->Value == cached);
		CHECK(reference->Redo(&error) && reference->Dirty());
		CHECK(original->Save(&error) && reference->Save(&error));
		p.Verify(current);
		CHECK(Read(p.Script) == script);
	}

	void TestThemeWriteProtection()
	{
		std::string error, installed;
		ReferencedProject p(".wui");
		struct RestoreRoots
		{
			fs::path Assets = Paths::AssetRoot(), Engine = Paths::EngineContentRoot();
			~RestoreRoots()
			{
				Paths::SetAssetRootOverride(Assets);
				Paths::SetEngineContentRootOverride(Engine);
			}
		} restore;
		// Both mounts are private copies. Even a broken guard cannot modify
		// the shipped library or any user's project.
		const auto engine = p.ScratchDir.Root / "engine";
		const auto builtins = engine / "ui/themes";
		fs::create_directories(builtins);
		for (const auto* name : { "Orbit.wuipackage", "Orbit.wuitheme", "Orbit.watlas", "Orbit.wtex" })
			CHECK(fs::copy_file(fs::path("Engine/content/ui/themes") / name, builtins / name));
		Paths::SetEngineContentRootOverride(engine);
		Paths::SetAssetRootOverride(p.Root);
		CHECK(InstallUiThemePackage("Orbit", p.Root, installed, error));
		const auto theme = p.Root / fs::u8path(installed);
		const auto version = theme.parent_path();
		const auto lock = version / "theme.lock.yaml";
		const auto locked = Read(lock), original = Read(theme);
		const auto package = builtins / "Orbit.wuipackage";
		const auto manifest = Read(package);
		const auto denied = Wui::Tr("panel.theme.asset_read_only",
			"This theme asset is read-only. Copy it to a writable project folder to edit it.");
		const auto blocked = [&](const fs::path& from, const fs::path& to, bool copy = false) {
			CHECK(fs::exists(from) && !fs::exists(to));
			const bool written = copy ? UiAssetOperations::Copy(from, to, &error)
				: UiAssetOperations::Move(from, to, &error);
			CHECK(!written && error.find(denied) != std::string::npos);
			CHECK(fs::exists(from) && !fs::exists(to));
		};
		blocked(theme, version / "Renamed.wuitheme");
		blocked(version, p.Root / "MovedPack");
		blocked(p.Root / "ui", p.Root / "MovedUI");
		blocked(engine / "ui", engine / "MovedLibrary");
		blocked(package, p.Root / "Orbit.wuipackage");
		blocked(p.Layout, version / "New.wui");
		blocked(p.Layout, builtins / "New.wui", true);
		blocked(p.Parts, version / "NewFolder", true);
		blocked(p.Layout, p.Root / "UI/THEME-PACKS/New.wui", true);

		const auto editable = p.Root / "ui/Editable.wuitheme";
		const auto renamed = p.Root / "ui/Renamed.wuitheme";
		CHECK(UiAssetOperations::Copy(theme, editable, &error) && Read(editable) == original);
		CHECK(UiAssetOperations::Move(editable, renamed, &error) && Read(renamed) == original);
		const auto copy = p.Root / "ui/EditablePack";
		CHECK(UiAssetOperations::Copy(version, copy, &error));
		CHECK(Read(copy / theme.filename()) == original && Read(copy / "Orbit.watlas") == Read(version / "Orbit.watlas"));

		// An ordinary move can patch references in other files. Abort before
		// writing a single change if one of those files is protected.
		const auto reference = p.Root / "ui/theme-packs/ref.wui";
		const auto beforePage = Read(p.Pages[0]), beforeProject = Read(p.Manifest), beforeLayout = Read(p.Layout);
		fs::rename(p.Pages[0], reference);
		const auto next = p.Parts / "Moved.wui";
		blocked(p.Layout, next);
		CHECK(Read(reference) == beforePage && Read(p.Manifest) == beforeProject && Read(p.Layout) == beforeLayout);
		fs::rename(reference, p.Pages[0]);
		CHECK(fs::copy_file("templates/project-example/assets/ui/hud.wui", reference));
		const auto unrelated = Read(reference);
		CHECK(UiAssetOperations::Move(p.Layout, next, &error));
		p.Verify(next);
		CHECK(Read(reference) == unrelated && Read(lock) == locked && Read(theme) == original && Read(package) == manifest);

		// A newly created "ui" directory must not smuggle in a locked subtree
		// via staging or a whole-folder rename. Check rollback and cleanup.
		const auto fresh = p.ScratchDir.Root / "fresh-assets";
		const auto incoming = fresh / "incoming";
		fs::create_directories(incoming / "theme-packs");
		CHECK(fs::copy_file(theme, incoming / "theme-packs/Orbit.wuitheme"));
		Paths::SetAssetRootOverride(fresh);
		blocked(incoming, fresh / "ui", true);
		blocked(incoming, fresh / "ui");
		CHECK(Read(incoming / "theme-packs/Orbit.wuitheme") == original);
		for (const auto& entry : fs::recursive_directory_iterator(p.ScratchDir.Root))
			CHECK(entry.path().filename().u8string().rfind(".ui-", 0) != 0);
	}

	void TestReferenceGuards()
	{
		std::string error;
		ReferencedProject p(".wui");
		const auto target = p.Parts / "Other.wui";
		const auto initial = Read(p.Layout), before = Read(p.Manifest);
		auto wrong = p.Definition;
		wrong.DocumentKey = NewUiKey();
		Write(p.Layout, ReferencedProject::Bytes(p.Layout, wrong));
		CHECK(!UiAssetOperations::Move(p.Layout, target, &error) && error.find("another component") != std::string::npos);
		CHECK(Read(p.Manifest) == before && !fs::exists(target));
		Write(p.Layout, initial);
		const auto raw = Read(p.Pages[1]);
		Write(p.Pages[1], "return {");
		CHECK(!UiAssetOperations::Move(p.Layout, target, &error));
		CHECK(Read(p.Manifest) == before && Read(p.Layout) == initial && Read(p.Pages[1]) == "return {");
		Write(p.Pages[1], raw);
		const auto oldScript = Read(p.Script);
		Write(p.Script, "local pages = { d = '" + p.Logical + "' }\nui.open(pages[selection])");
		CHECK(!UiAssetOperations::Move(p.Layout, target, &error) && error.find("Actions.luau:1") != std::string::npos);
		for (const auto& call : { "ui:open", "ui['open']" })
		{
			const auto script = std::string(call) + "([[" + p.Logical + "]])";
			Write(p.Script, script);
			CHECK(!UiAssetOperations::Move(p.Layout, target, &error) && error.find("Actions.luau:1") != std::string::npos);
			CHECK(Read(p.Script) == script && Read(p.Manifest) == before && Read(p.Layout) == initial);
		}
		Write(p.Script, oldScript);
		UiAssetOperations::SetScriptDraftReader([&](const auto& path, std::string& text, std::string&) {
			if (path != p.Script) return false;
			text = "ui.open('ui/Shared/' .. 'Action.v2.wui')";
			return true;
		});
		const bool moved = UiAssetOperations::Move(p.Layout, target, &error);
		UiAssetOperations::SetScriptDraftReader({});
		CHECK(!moved && error.find("unsaved draft") != std::string::npos);
		CHECK(Read(p.Manifest) == before && Read(p.Layout) == initial && Read(p.Script) == oldScript);
		Write(p.Script, "return { show = function(page) ui.open(page) end }");
		CHECK(UiAssetOperations::Move(p.Layout, target, &error));
		CHECK(UiAssetOperations::LastMoveWarning().find("Actions.luau:1") != std::string::npos);
		p.Verify(target);
	}

	void TestReferenceRollback()
	{
		std::string error, warning;
		ReferencedProject p(".ui.luau");
		auto draft = UiDocumentSession::Open(p.Pages[0], &error);
		CHECK(draft && draft->Valid());
		const auto revision = draft->Revision();
		const auto manifest = Read(p.Manifest), level = Read(p.LevelFile), source = Read(p.Layout);
		const auto keep = Read(p.Keep);
		const auto first = Read(p.Pages[0]), second = Read(p.Pages[1]);
		const auto target = p.Parts / "Another.ui.luau";
		bool published = false;
		// The same exclusive-move adapter as production, with a late creator
		// winning the final destination after references are already published.
		const auto lateOwner = [&](const fs::path& a, const fs::path& b, std::string* detail) {
			if (a == p.Layout && b == target)
			{
				published = Read(p.Manifest) != manifest && Read(p.LevelFile) != level && Read(p.Pages[0]) != first && Read(p.Keep) != keep;
				Write(target, "reserved by another editor");
			}
			if (fs::exists(b)) { if (detail) *detail = "Destination occupied"; return false; }
			fs::rename(a, b);
			return true;
		};
		CHECK(!UiAssetReferences::Move(p.Layout, target, lateOwner, {}, warning, &error) && published);
		CHECK(Read(target) == "reserved by another editor" && Read(p.Layout) == source);
		CHECK(Read(p.Manifest) == manifest && Read(p.LevelFile) == level && Read(p.Keep) == keep);
		CHECK(Read(p.Pages[0]) == first && Read(p.Pages[1]) == second);
		CHECK(draft->Revision() == revision && draft->Source() == first);
		fs::remove(target);
		const auto upper = p.Parts / "ACTION.V2.UI.LUAU";
		const auto failCase = [&](const fs::path& a, const fs::path& b, std::string*) {
			if (fs::exists(b)) return false;
			fs::rename(a, b);
			if (b == upper) Write(p.LevelFile, level + "# External edit\n");
			return true;
		};
		CHECK(!UiAssetReferences::Move(p.Layout, upper, failCase, {}, warning, &error));
		CHECK(Read(p.Layout) == source && Read(p.LevelFile) == level + "# External edit\n");
		CHECK(Read(p.Manifest) == manifest && Read(p.Pages[0]) == first && Read(p.Pages[1]) == second);
		for (const auto& item : fs::directory_iterator(p.Parts)) CHECK(item.path().filename() == p.Layout.filename());
		Write(p.LevelFile, level);
		// A different writer changes one referrer after publication. Recover
		// everything else but never displace the writer's version on rollback.
		const auto external = [&](const fs::path& a, const fs::path& b, std::string*) {
			if (fs::exists(b)) return false;
			fs::rename(a, b);
			if (b == target) Write(p.Pages[1], "-- external owner\n" + second);
			return true;
		};
		CHECK(!UiAssetReferences::Move(p.Layout, target, external, {}, warning, &error));
		CHECK(error.find("retained original") != std::string::npos);
		CHECK(!fs::exists(target) && Read(p.Layout) == source && Read(p.Manifest) == manifest && Read(p.LevelFile) == level);
		CHECK(Read(p.Pages[0]) == first && Read(p.Pages[1]) == "-- external owner\n" + second);
		bool recovered = false;
		for (const auto& item : fs::directory_iterator(p.Pages[1].parent_path()))
			if (item.path().extension() == ".original" && Read(item.path()) == second) recovered = true;
		CHECK(recovered && draft->Revision() == revision && Read(p.Keep) == keep);
	}

	void TestCopyReferences(const std::string& extension)
	{
		std::string error;
		ReferencedProject project(extension);
		const auto source = project.Pages[extension == ".ui.luau" ? 1 : 0];
		const auto dest = project.Root / "ui" / ("copied" + extension);
		UiDocument original;
		CHECK(UiDocumentIO::LoadFile(source, original, &error));
		auto& button = original.Nodes.front();
		const auto oldKey = button.NodeKey;
		const auto instanceKey = original.Nodes.back().NodeKey;
		button.On.resize(1);
		button.On[0].Command = EncodeUiSteps({ { "set", oldKey, "label", oldKey }, { "open", project.Logical } });
		const std::string rule = "responsive.compact.hidden.";
		button.Props.insert(button.Props.begin(), UiProp { rule + instanceKey, "true" });
		original.Styles.push_back({ "copyStyle", { { "responsive.order." + instanceKey, "2" }, { "radius", "8" } } });
		auto bytes = ReferencedProject::Bytes(source, original);
		if (extension == ".ui.luau")
		{
			const auto pos = bytes.find("[\"" + rule + instanceKey + "\"]");
			CHECK(pos != std::string::npos);
			bytes.insert(pos, "-- keep this breakpoint comment\n                ");
		}
		Write(source, bytes);
		CHECK(UiAssetOperations::Copy(source, dest, &error));
		UiDocument loaded;
		CHECK(UiDocumentIO::LoadFile(dest, loaded, &error));
		CHECK(loaded.DocumentKey != original.DocumentKey && loaded.Nodes.size() == 2);
		const auto& newButton = loaded.Nodes.front();
		const auto& newInstance = loaded.Nodes.back();
		CHECK(newButton.NodeKey != oldKey && newInstance.NodeKey != instanceKey);
		CHECK(newButton.Props.front().Name == rule + newInstance.NodeKey);
		CHECK(loaded.Styles.back().Props.front().Name == "responsive.order." + newInstance.NodeKey);
		CHECK(newInstance.FindProp("componentKey") && newInstance.FindProp("componentKey")->Value == project.Definition.DocumentKey);
		CHECK(newInstance.FindProp("componentRoot") && newInstance.FindProp("componentRoot")->Value == project.Definition.Nodes.front().NodeKey);
		CHECK(newInstance.FindProp(project.Override) && newInstance.FindProp(project.Override)->Value == "ui.open:" + project.Logical);
		UiBehaviorSteps steps;
		CHECK(DecodeUiSteps(newButton.On[0].Command, steps, error));
		CHECK(steps.size() == 2 && steps[0][1] == newButton.NodeKey && steps[0][3] == oldKey);
		CHECK(steps[1][1] == project.Logical && Read(source) == bytes);
		if (extension == ".ui.luau")
			CHECK(Read(dest).find("-- keep this breakpoint comment") != std::string::npos);
		UiHost simulation;
		simulation.InitializeSimulation(project.Root);
		CHECK(simulation.OpenDraft(loaded, dest, &error));
		CHECK(simulation.Screen().Find(button.Id));

		// Reject a bad merged result without losing an existing conflict decision.
		auto session = UiDocumentSession::Open(dest, &error);
		CHECK(session && session->Valid());
		auto local = loaded, proposed = loaded;
		local.Screen += "Local";
		proposed.Nodes.front().DisplayName = "Candidate";
		CHECK(session->Edit(local, "Local name", session->Revision(), &error));
		const auto rejectCombination = [&](const UiDocument& doc, std::string& detail) {
			if (doc.Screen != local.Screen || doc.Nodes.front().DisplayName != "Candidate") return true;
			detail = "incompatible combination";
			return false;
		};
		const auto revision = session->Revision();
		CHECK(!session->Propose(loaded, proposed, &error, rejectCombination));
		CHECK(!session->HasConflicts() && session->Revision() == revision && UiDocumentsEquivalent(local, session->Document()));
		proposed.Screen += "External";
		CHECK(!session->Propose(loaded, proposed, &error, rejectCombination));
		CHECK(session->HasConflicts() && session->Conflicts().size() == 1);
		const auto path = session->Conflicts().front().Path;
		CHECK(!session->Resolve({ { path, UiMergeChoice::Current } }, session->Revision(), &error));
		CHECK(session->HasConflicts() && session->Conflicts().size() == 1 && UiDocumentsEquivalent(local, session->Document()));
		CHECK(session->Resolve({ { path, UiMergeChoice::Candidate } }, session->Revision(), &error));
		CHECK(UiDocumentsEquivalent(proposed, session->Document()));
	}

	void TestAssetOperations(const std::string& extension)
	{
		std::string error;
		Scratch scratch;
		const auto fixture = fs::path("templates/project-example/assets/ui") / ("showcase_actions" + extension);
		const auto folder = scratch.Root / "UI.Tools";
		fs::create_directory(folder);
		const auto path = folder / fixture.filename();
		const auto occupied = folder / ("occupied" + extension);
		const auto renamed = folder / ("renamed" + extension);
		fs::copy_file(fixture, path);
		fs::copy_file(fixture, occupied);
		const auto original = Read(path);
		CHECK(UiAssetOperations::Stem(path) == "showcase_actions");
		CHECK(UiAssetOperations::Extension(path) == extension);
		CHECK(UiAssetOperations::Stem(folder) == folder.filename());
		CHECK(UiAssetOperations::RenamedFile(path, "occupied") == occupied.filename());
		CHECK(UiAssetOperations::RenamedFile(path, renamed.filename()) == renamed.filename());
		CHECK(UiAssetOperations::RenamedFile(path, "hud.v2") == "hud.v2" + extension);
		CHECK(UiAssetOperations::RenamedFile(path, fs::u8path(u8"界面.副本")) == fs::u8path(u8"界面.副本" + extension));
		auto visual = UiDocumentSession::Open(path, &error);
		auto code = UiDocumentSession::Open(folder / "." / fixture.filename(), &error);
		CHECK(visual && code == visual);
		auto local = visual->Document();
		local.Nodes.at(0).Anchor.Offset.x -= local.Nodes[0].Anchor.Size.x;
		CHECK(visual->Edit(local, "Move button", visual->Revision(), &error));
		const auto revision = visual->Revision();
		CHECK(!UiAssetOperations::Move(path, occupied, &error));
		CHECK(!UiAssetOperations::Copy(path, occupied, &error));
		CHECK(Read(occupied) == original && Read(path) == original && code->Revision() == revision);
		std::vector<std::pair<fs::path, fs::path>> moves;
		UiAssetOperations::SetMoveObserver([&](const auto& oldFile, const auto& newFile) {
			moves.emplace_back(oldFile, newFile);
		});
		CHECK(UiAssetOperations::Move(path, renamed, &error));
		UiAssetOperations::SetMoveObserver({});
		CHECK(moves.size() == 1 && moves.front().first == path && moves.front().second == renamed);
		CHECK(!UiDocumentSession::Find(path) && UiDocumentSession::Find(renamed) == visual);
		CHECK(code->File() == renamed && code->Revision() > revision && code->Dirty());
		CHECK(!code->EditSource(original, revision, &error));
		CHECK(UiAssetOperations::Copy(renamed, path, &error));
		auto other = UiDocumentSession::Open(path, &error);
		CHECK(other && other != visual && other->Document().DocumentKey != local.DocumentKey);
		CHECK(other->Document().Nodes[0].NodeKey != local.Nodes[0].NodeKey);
		CHECK(other->Document().Nodes[0].Anchor.Offset.x == local.Nodes[0].Anchor.Offset.x);
		const auto otherBytes = Read(path);
		CHECK(code->Save(&error) && Read(path) == otherBytes);
		CHECK(Read(renamed) == visual->Source() && Read(occupied) == original);
		const auto clone = UiAssetOperations::CopyDestination(renamed, folder);
		CHECK(clone.filename() == "renamed-Copy(1)" + extension);
		CHECK(UiAssetOperations::Copy(renamed, clone, &error));
		UiDocument copied;
		CHECK(UiDocumentIO::LoadFile(clone, copied, &error));
		CHECK(copied.DocumentKey != local.DocumentKey && copied.DocumentKey != other->Document().DocumentKey);
		CHECK(copied.Nodes[0].On.at(0).Command == local.Nodes[0].On.at(0).Command);
		CHECK(!UiAssetOperations::Copy(folder, folder / "invalid", &error));
		const auto moved = scratch.Root / "Moved";
		CHECK(UiAssetOperations::Move(folder, moved, &error));
		CHECK(code->File() == moved / renamed.filename() && other->File() == moved / path.filename());
		CHECK(UiDocumentSession::Find(code->File()) == code && !UiDocumentSession::Find(renamed));
		const auto tree = scratch.Root / "Copy";
		CHECK(UiAssetOperations::Copy(moved, tree, &error));
		CHECK(UiDocumentIO::LoadFile(tree / renamed.filename(), copied, &error));
		CHECK(copied.DocumentKey != local.DocumentKey && copied.Nodes[0].NodeKey != local.Nodes[0].NodeKey);
		// Replacing the source with a different document must not silently rebind the tab.
		Write(code->File(), otherBytes);
		CHECK(!code->Refresh(&error) && !code->Save(&error));
		CHECK(code->Document().DocumentKey == local.DocumentKey && Read(code->File()) == otherBytes);
	}

	void TestCommitVerification(const std::string& extension)
	{
		std::string error;
		Scratch scratch;
		const auto fixture = fs::path("templates/project-example/assets/ui") / ("showcase_actions" + extension);
		const auto path = scratch.Root / fixture.filename();
		fs::copy_file(fixture, path);
		auto draft = UiDocumentSession::Open(path, &error);
		CHECK(draft && draft->Valid());
		const auto original = Read(path);
		auto edited = draft->Document();
		edited.Nodes.at(0).DisplayName += " edited";
		CHECK(draft->Edit(edited, "Rename", draft->Revision(), &error));
		using Status = UiDocumentSession::SaveState;
		auto backup = path;
		backup += ".bak";
		fs::create_directory(backup);
		CHECK(!draft->Save(&error) && draft->LastSaveState() == Status::NotWritten);
		CHECK(Read(path) == original && draft->Dirty());
		fs::remove(backup);
		CHECK(draft->BeginSave(&error) && draft->LastSaveState() == Status::AwaitingVerification);
		CHECK(Read(backup) == original && Read(path) == draft->Source());
		const auto offline = scratch.Root / "written.offline";
		fs::rename(path, offline);
		CHECK(!draft->VerifyWrite(&error) && draft->Dirty());
		CHECK(!draft->BeginSave(&error) && !draft->Save(&error) && !fs::exists(path));
		draft.reset();
		draft = UiDocumentSession::Open(path, &error);
		CHECK(draft && draft->LastSaveState() == Status::AwaitingVerification);
		fs::rename(offline, path);
		CHECK(draft->Save(&error) && !draft->Dirty() && draft->LastSaveState() == Status::Verified);
		CHECK(Read(backup) == original);
		UiDocument reloaded;
		CHECK(UiDocumentIO::LoadFile(path, reloaded, &error) && UiDocumentsEquivalent(reloaded, edited));

		const auto base = Read(path);
		auto changed = edited;
		changed.Nodes[0].Anchor.Offset.y += changed.Nodes[0].Anchor.Size.y;
		CHECK(draft->Edit(changed, "Move", draft->Revision(), &error) && draft->BeginSave(&error));
		const auto external = (UiDocumentSession::IsLuau(path) ? "-- external\n" : "# external\n") + base;
		Write(path, external);
		CHECK(!draft->Save(&error) && Read(path) == external && draft->Dirty());
		CHECK(draft->Source().find("external") != std::string::npos);
		CHECK(draft->Save(&error) && Read(backup) == external);
		CHECK(UiDocumentIO::LoadFile(path, reloaded, &error) && UiDocumentsEquivalent(reloaded, changed));
		CHECK(UiDocumentIO::WriteSourceChecked(path, base, &external, &error) == UiWriteResult::NotWritten);
		CHECK(Read(path) == draft->Source());
	}

	void TestOpaqueFields()
	{
		std::string error;
		Scratch scratch;
		const fs::path fixture = "templates/project-example/assets/ui/showcase_actions.wui";
		const auto path = scratch.Root / fixture.filename();
		const auto raw = "AuthorData: { note: keep }\n" + Read(fixture);
		Write(path, raw);
		auto draft = UiDocumentSession::Open(path, &error);
		CHECK(draft && draft->Valid());
		auto changed = draft->Document();
		changed.Nodes.at(0).Props.push_back({ "tooltip", "Show details" });
		CHECK(draft->Edit(changed, "Add tooltip", draft->Revision(), &error));
		CHECK(!draft->Save(&error) && Read(path) == raw && draft->Dirty());
		CHECK(draft->Discard(draft->Revision(), &error));
	}

	void TestLegacySource()
	{
		std::string error;
		Scratch scratch;
		const auto fixture = fs::path("templates/project-example/assets/ui/showcase_actions.ui.luau");
		const auto path = scratch.Root / fixture.filename();
		const std::string prefix = "\xef\xbb\xbf-- 手写脚本\r\nlocal function activate() error('never run') end\r\nactivate()\r\n";
		std::string raw = prefix;
		for (char ch : Read(fixture))
		{
			if (ch == '\r') continue;
			if (ch == '\n') raw += '\r';
			raw += ch;
		}
		const auto replace = [&](const std::string& from, const std::string& to) {
			const auto at = raw.find(from);
			CHECK(at != std::string::npos);
			raw.replace(at, from.size(), to);
		};
		replace("FormatVersion = 2", "FormatVersion = 1");
		for (const char* field : { "DocumentKey =", "NodeKey =" })
		{
			const auto at = raw.find(field);
			CHECK(at != std::string::npos);
			const auto begin = raw.rfind('\n', at) + 1;
			raw.erase(begin, raw.find('\n', at) + 1 - begin);
		}
		const std::string note = "AuthorData = { note = '中文,;{}', priority = 0x10 }; -- 独立手写字段\r\n";
		const std::string finalField = "}, -- 锚点说明保持在原字段\r\n";
		replace("Type = \"Button\",", note + "            Type = \"Button\",");
		replace("Offset = { -24, 24 },", "Offset = { -24, -- 横坐标\r\n                    24 },");
		replace("},\r\n        },\r\n    },", finalField + "        },\r\n    },");
		CHECK(UiDocumentIO::WriteSource(path, raw, nullptr, &error));
		auto session = UiDocumentSession::Open(path, &error);
		CHECK(session && session->Valid());
		const auto legacy = session->Document();
		CHECK(legacy.FormatVersion == 1 && legacy.Nodes.size() == 1 && legacy.Nodes.front().NodeKey.empty());
		const auto& button = legacy.Nodes.front();
		CHECK(UiLuauDocument::NodeOffset(raw, button.Id) < raw.find(note));

		// A plain v1 rename should touch only that literal, even without a NodeKey.
		auto renamed = legacy;
		renamed.Nodes.front().Id += "_renamed";
		auto expected = raw;
		expected.replace(raw.find(button.Id), button.Id.size(), renamed.Nodes.front().Id);
		CHECK(session->Edit(renamed, "Legacy rename", session->Revision(), &error));
		CHECK(session->Source() == expected && session->Undo(&error) && session->Source() == raw);

		// Make the two modeled buttons identical except for their aliases. Only
		// the original carries handwritten metadata, which must follow its AST.
		auto pair = legacy;
		pair.Nodes.push_back(button);
		pair.Nodes.back().Id = NewUiKey();
		CHECK(session->Edit(pair, "Duplicate", session->Revision(), &error));
		const auto duplicated = session->Source();
		// A newly minted key may equal another control's old alias. Make that
		// collision explicit while changing order, and check where the note lands.
		auto reordered = pair;
		std::swap(reordered.Nodes.front(), reordered.Nodes.back());
		EnsureUiDocumentIdentity(reordered);
		reordered.Nodes.back().NodeKey = pair.Nodes.back().Id;
		std::string output;
		CHECK(UiLuauDocument::Rewrite(duplicated, reordered, output, &error));
		const auto first = UiLuauDocument::NodeOffset(output, reordered.Nodes.front().NodeKey);
		const auto last = UiLuauDocument::NodeOffset(output, reordered.Nodes.back().NodeKey);
		CHECK(first < last && last < output.find(note) && output.find(note) != std::string::npos);
		CHECK(output.find(note) == output.rfind(note));
		auto ambiguous = pair;
		ambiguous.Nodes.front().Id += "_one";
		ambiguous.Nodes.back().Id += "_two";
		output = "untouched";
		CHECK(!UiLuauDocument::Rewrite(duplicated, ambiguous, output, &error));
		CHECK(output == "untouched" && error.find("v1") != std::string::npos);
		CHECK(!session->Edit(ambiguous, "Ambiguous rename", session->Revision(), &error));
		CHECK(!session->Save(&error) && Read(path) == raw);
		CHECK(session->Undo(&error) && session->Source() == duplicated);
		auto combined = legacy;
		combined.Nodes.front().Id += "_new";
		combined.Nodes.front().Anchor.Offset.y += button.Anchor.Size.y;
		CHECK(!UiLuauDocument::Rewrite(raw, combined, output, &error) && output == "untouched");
		std::swap(pair.Nodes.front(), pair.Nodes.back());
		CHECK(session->Edit(pair, "Legacy reorder", session->Revision(), &error));
		CHECK(session->Source().find(note) != std::string::npos &&
			session->Source().find(note) > UiLuauDocument::NodeOffset(session->Source(), button.Id));
		pair.Nodes.erase(pair.Nodes.begin());
		CHECK(session->Edit(pair, "Delete copy", session->Revision(), &error));
		CHECK(session->Source().find(note) != std::string::npos);

		const auto v1 = session->Source();
		auto upgraded = session->Document();
		EnsureUiDocumentIdentity(upgraded);
		CHECK(session->Edit(upgraded, "Upgrade to v2", session->Revision(), &error));
		const auto v2 = session->Source();
		CHECK(v2.find(prefix) == 0 && v2.find(note) != std::string::npos);
		CHECK(v2.find(finalField) != std::string::npos && v2.find("-24, -- 横坐标\r\n") != std::string::npos);
		CHECK(v2.find("[\"bg.default\"] = \"#134C46FF\"") != std::string::npos);
		CHECK(v2.find("On = { Click = \"ShowcaseActivateSwitch\" }") != std::string::npos);
		for (size_t i = 0; i < v2.size(); ++i)
			if (v2[i] == '\n') CHECK(i && v2[i - 1] == '\r');
		CHECK(UiLuauDocument::NodeOffset(v2, upgraded.Nodes[0].NodeKey) < v2.find(note));
		CHECK(session->Undo(&error) && session->Source() == v1);
		CHECK(session->Redo(&error) && session->Source() == v2);
		CHECK(session->Save(&error) && Read(path) == v2);
		const auto clone = scratch.Root / "legacy-copy.ui.luau";
		CHECK(UiAssetOperations::Copy(path, clone, &error));
		CHECK(Read(clone).find(note) != std::string::npos && Read(clone).find(prefix) == 0);
		CHECK(Read(path.string() + ".bak") == raw);
		session.reset();
		UiDocument reloaded;
		CHECK(UiDocumentIO::LoadFile(path, reloaded, &error) && UiDocumentsEquivalent(reloaded, upgraded));
		reloaded.Nodes.front().Id += "_after_upgrade";
		CHECK(UiLuauDocument::Rewrite(v2, reloaded, output, &error));
		CHECK(output.find(note) != std::string::npos && output.find(finalField) != std::string::npos);
	}

	void TestFlexDirection()
	{
		std::string error;
		Scratch scratch;
		UiDocument inventory;
		CHECK(UiDocumentIO::LoadFile("templates/project-example/assets/ui/inventory.wui", inventory, &error));
		// Use the three actual slots and their grow/padding/gap settings. Only
		// RowMajor changes after the baseline has been created on disk.
		inventory.ForEachNode([](UiNode& node, const std::string&) {
			if (node.Id != "items_list") return;
			node.Type = "Flex";
			node.Layout.Kind = UiLayoutKind::Flex;
			node.Layout.RowMajor = false;
		});
		const auto* list = inventory.FindNode("items_list");
		CHECK(list && list->Children.size() == 3 && list->Layout.Kind == UiLayoutKind::Flex);
		for (const char* extension : { ".wui", ".ui.luau" })
		{
			const auto path = scratch.Root / ("slots" + std::string(extension));
			auto session = UiDocumentSession::Create(path, inventory, &error);
			CHECK(session && session->Valid());
			for (bool row : { true, false })
			{
				const auto saved = Read(path);
				auto edited = session->Document();
				edited.ForEachNode([&](UiNode& node, const std::string&) {
					if (node.Id == list->Id) node.Layout.RowMajor = row;
				});
				CHECK(!UiDocumentsEquivalent(edited, session->Document()));
				CHECK(session->Edit(edited, "Flex direction", session->Revision(), &error));
				CHECK(session->Dirty() && session->Save(&error) && Read(path) != saved);
				session.reset();
				UiDocument loaded;
				CHECK(UiDocumentIO::LoadFile(path, loaded, &error) && UiDocumentsEquivalent(loaded, edited));
				const auto* slots = loaded.FindNode(list->Id);
				CHECK(slots && slots->Layout.RowMajor == row && slots->Layout.Kind == UiLayoutKind::Flex);
				UiScreen screen;
				CHECK(screen.Build(loaded, &error));
				CHECK(screen.Layout(ComputeUiViewport(loaded.Design, loaded.SafeArea, {loaded.Design.Resolution, 1.0f})));
				const auto a = screen.RectOf(list->Children[0].Id);
				const auto b = screen.RectOf(list->Children[1].Id);
				CHECK(a.W > 0 && a.H > 0 && b.W > 0 && b.H > 0);
				CHECK(row ? (a.Y == b.Y && a.X + a.W < b.X) : (a.X == b.X && a.Y + a.H < b.Y));
				session = UiDocumentSession::Open(path, &error);
				CHECK(session && UiDocumentsEquivalent(session->Document(), edited));
			}
		}
	}

	void TestSource()
	{
		std::string error;
		Scratch scratch;
		const fs::path ui = "templates/project-example/assets/ui";
		const auto yaml = ui / "showcase_actions.wui";
		const auto luau = ui / "showcase_actions.ui.luau";
		UiDocument asset, code;
		CHECK(UiDocumentIO::LoadFile(yaml, asset, &error));
		CHECK(UiLuauDocument::Parse(Read(luau), code, &error));
		CHECK(asset.Nodes.size() == 1 && code.Nodes.size() == 1);
		CHECK(asset.DocumentKey != code.DocumentKey && asset.Nodes[0].NodeKey != code.Nodes[0].NodeKey);
		auto semantic = code;
		semantic.DocumentKey = asset.DocumentKey;
		semantic.Nodes[0].NodeKey = asset.Nodes[0].NodeKey;
		CHECK(UiDocumentsEquivalent(asset, semantic));
		UiScreen a, b;
		CHECK(a.Build(asset, &error) && b.Build(code, &error));
		const auto surface = UiSurface { code.Design.Resolution, 1.0f };
		const auto viewport = ComputeUiViewport(code.Design, code.SafeArea, surface);
		CHECK(a.Layout(viewport) && b.Layout(viewport));
		const auto before = a.RectOf("showcase_activate");
		const auto other = b.RectOf("showcase_activate");
		CHECK(before.X == other.X && before.Y == other.Y && before.W == other.W && before.H == other.H);
		CHECK(before.W == asset.Nodes[0].Anchor.Size.x && before.H == asset.Nodes[0].Anchor.Size.y);

		// Top-level statements and callbacks are syntax only. The AST reader must
		// never evaluate this source, including during post-write verification.
		std::string source = "local function 手工() end"; // Intentionally invalid Luau identifier.
		UiDocument unchanged = code;
		CHECK(!UiLuauDocument::Parse(source, unchanged, &error) && UiDocumentsEquivalent(unchanged, code));
		const std::string prefix = "-- 关卡脚本：手写回调\r\nlocal function onClick() error('must not run') end\r\nonClick()\r\n";
		source = prefix;
		for (auto ch : Read(luau))
		{
			if (ch == '\r') continue;
			if (ch == '\n') source += '\r';
			source += ch;
		}
		const auto position = source.find("Offset =");
		CHECK(position != std::string::npos);
		source.insert(position, "-- 中文位置\r\n                ");
		const auto raw = source;
		const auto key = code.Nodes[0].NodeKey;
		CHECK(UiLuauDocument::NodeOffset(source, key) < source.find("Id ="));
		auto moved = code;
		moved.Nodes[0].Anchor.Offset.x -= before.W + 12;
		std::string patched;
		CHECK(UiLuauDocument::Rewrite(source, moved, patched, &error));
		const auto offset = source.find("-24, 24");
		CHECK(offset != std::string::npos);
		source.replace(offset, 3, std::to_string(static_cast<int>(moved.Nodes[0].Anchor.Offset.x)));
		CHECK(patched == source);
		CHECK(UiLuauDocument::Parse(patched, unchanged, &error) && UiDocumentsEquivalent(unchanged, moved));
		CHECK(b.Build(unchanged, &error) && b.Layout(viewport));
		const auto now = b.RectOf("showcase_activate");
		CHECK(now.X + now.W < before.X && now.Y == before.Y);
		CHECK(unchanged.Nodes[0].On.at(0).Command == "ShowcaseActivateSwitch");

		std::string dynamic = raw;
		dynamic.replace(dynamic.find("\"Activate Switches\""), sizeof("\"Activate Switches\"") - 1, "onClick()");
		CHECK(!UiLuauDocument::Parse(dynamic, unchanged, &error));
		CHECK(!UiLuauDocument::Parse(raw + "return {}", unchanged, &error));
		CHECK(!UiLuauDocument::Parse("return { FormatVersion = 1, FormatVersion = 2 }", unchanged, &error));
		auto augmented = moved;
		augmented.Nodes[0].DisplayName = "开关 \"甲\"";
		augmented.Nodes[0].Bind.push_back({ "label", "const:控制室" });
		augmented.Nodes[0].Props.push_back({ "bg.selected", "#226644FF" });
		UiNode duplicate = augmented.Nodes[0];
		duplicate.NodeKey = NewUiKey();
		duplicate.Id += "_copy";
		augmented.Nodes.insert(augmented.Nodes.begin(), duplicate);
		CHECK(UiLuauDocument::Rewrite(patched, augmented, source, &error));
		CHECK(source.find(prefix) == 0 && source.find("-- 中文位置\r\n") != std::string::npos);
		CHECK(UiLuauDocument::Parse(source, unchanged, &error) && UiDocumentsEquivalent(unchanged, augmented));
		std::swap(augmented.Nodes[0], augmented.Nodes[1]);
		augmented.Nodes[0].Props.pop_back();
		augmented.Nodes[1].Bind.clear();
		CHECK(UiLuauDocument::Rewrite(source, augmented, patched, &error));
		CHECK(UiLuauDocument::Parse(patched, unchanged, &error) && UiDocumentsEquivalent(unchanged, augmented));
		CHECK(unchanged.Nodes[0].NodeKey == key && unchanged.Nodes[0].Id == code.Nodes[0].Id);

		for (const auto& extension : { ".wui", ".ui.luau" })
		{
			const auto path = scratch.Root / ("screen" + std::string(extension));
			const auto model = UiDocumentSession::Starter(true);
			auto session = UiDocumentSession::Create(path, model, &error);
			CHECK(session && !session->Dirty() && session->Valid());
			CHECK(!UiDocumentSession::Create(path, UiDocumentSession::Starter(false), &error));
			CHECK(UiDocumentSession::Open(path.parent_path() / "." / path.filename()) == session);
			const auto original = Read(path);
			auto edit = model;
			auto& item = edit.Nodes[0].Children[1];
			item.Anchor.Offset.y += item.Anchor.Size.y;
			item.DisplayName = "第二页";
			item.Bind = { { "label", "const:开始" } };
			const auto rev = session->Revision();
			CHECK(session->Edit(edit, "Move", rev, &error));
			CHECK(session->Dirty() && session->Revision() > rev);
			CHECK(!session->Edit(model, "Stale", rev, &error));
			CHECK(session->Undo(&error) && !session->Dirty() && session->Source() == original);
			CHECK(session->Redo(&error) && UiDocumentsEquivalent(session->Document(), edit));
			CHECK(session->Save(&error) && !session->Dirty());
			CHECK(Read(fs::path(path.string() + ".bak")) == original);
			session.reset();
			UiDocument reopened;
			CHECK(UiDocumentIO::LoadFile(path, reopened, &error) && UiDocumentsEquivalent(reopened, edit));
			session = UiDocumentSession::Open(path, &error);
			CHECK(session && UiDocumentsEquivalent(session->Document(), edit));
			const auto saved = Read(path);
			edit.Nodes.front().Children.back().Bind.push_back({ "value", "" });
			CHECK(!session->Edit(edit, "Incomplete binding", session->Revision(), &error));
			CHECK(session->Dirty() && !session->Save(&error) && Read(path) == saved);
			CHECK(session->Document().Nodes[0].Children.back().Bind.back().Source.empty());
			CHECK(session->Undo(&error) && !session->Dirty());
			if (UiDocumentSession::IsLuau(path))
			{
				CHECK(!session->EditSource(saved + "\nreturn {", session->Revision(), &error));
				CHECK(!session->Valid() && session->TextInvalid() && !session->Save(&error));
				CHECK(Read(path) == saved && UiDocumentsEquivalent(session->Document(), reopened));
				CHECK(session->Undo(&error) && session->Valid());
			}
			auto changed = reopened;
			changed.Screen += "Next";
			CHECK(session->Edit(changed, "Rename", session->Revision(), &error));
			const auto displaced = path.string() + ".away";
			fs::rename(path, displaced);
			CHECK(!session->Save(&error) && session->Dirty() && Read(displaced) == saved);
			fs::rename(displaced, path);
			CHECK(session->Save(&error));
			CHECK(UiDocumentIO::LoadFile(path, reopened, &error) && UiDocumentsEquivalent(reopened, changed));
		}
	}
}

int main()
{
	try
	{
		TestSource();
		TestLegacySource();
		TestFlexDirection();
		for (const auto* extension : { ".wui", ".ui.luau" })
		{
			TestAssetOperations(extension);
			TestCopyReferences(extension);
			TestReferenceMigration(extension);
			TestCommitVerification(extension);
		}
		TestOpaqueFields();
		TestThemeWriteProtection();
		TestReferenceGuards();
		TestReferenceRollback();
		std::cout << "UI asset and Luau source round trips passed\n";
		return 0;
	}
	catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
