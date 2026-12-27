#include "WUI/UiDocumentSession.h"
#include "World/UI/UiLuauDocument.h"
#include "World/UI/UiScreen.h"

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
	try { TestSource(); TestLegacySource(); TestFlexDirection(); std::cout << "UI asset and Luau source round trips passed\n"; return 0; }
	catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
