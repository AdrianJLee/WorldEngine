#include "WUI/UiDocumentSession.h"
#include "World/UI/UiLuauDocument.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace
{
	using namespace World;
	using namespace World::UI;
	namespace fs = std::filesystem;
#define CHECK(expr) do { if (!(expr)) throw std::runtime_error(std::string("line ") + \
	std::to_string(__LINE__) + ": " #expr + " " + error); } while (false)

	struct Scratch
	{
		fs::path Root = fs::temp_directory_path() / ("world-ui-merge-" + NewUiKey());
		Scratch() { fs::create_directories(Root); }
		~Scratch() { std::error_code ec; fs::remove_all(Root, ec); }
	};

	std::string Read(const fs::path& path)
	{
		std::ifstream stream(path, std::ios::binary);
		if (!stream) throw std::runtime_error("Cannot read " + path.string());
		return std::string(std::istreambuf_iterator<char>(stream), {});
	}

	void Write(const fs::path& path, const std::string& text)
	{
		std::ofstream stream(path, std::ios::binary | std::ios::trunc);
		stream.write(text.data(), static_cast<std::streamsize>(text.size()));
		stream.close();
		if (!stream) throw std::runtime_error("Cannot write " + path.string());
	}

	void TestStructure()
	{
		std::string error;
		UiDocument base;
		CHECK(UiDocumentIO::LoadFile("templates/project-example/assets/ui/inventory.wui", base, &error));
		EnsureUiDocumentIdentity(base);
		CHECK(base.Nodes.at(0).Children.size() >= 2);
		CHECK(base.Nodes[0].Children.front().Children.size() >= 3);
		auto a = base, b = base;
		auto& destination = a.Nodes[0].Children[0];
		auto& incoming = b.Nodes[0].Children[0];
		std::rotate(destination.Children.begin(), destination.Children.begin() + 2, destination.Children.end());
		incoming.Children.front().DisplayName = "标题";
		const auto originalKey = incoming.Children.front().NodeKey;
		auto merged = MergeUiDocuments(base, a, b);
		CHECK(merged.Complete());
		const auto& group = merged.Document.Nodes[0].Children[0].Children;
		CHECK(group[0].NodeKey == destination.Children[0].NodeKey);
		for (const auto& child : group)
			if (child.NodeKey == originalKey) CHECK(child.DisplayName == "标题");

		a = base; b = base;
		a.Nodes[0].Children.erase(a.Nodes[0].Children.begin());
		b.Nodes[0].Children[0].Children[0].Bind.push_back({ "text", "const:Backpack" });
		merged = MergeUiDocuments(base, a, b);
		CHECK(merged.Conflicts.size() == 1 && merged.Conflicts[0].Path.find("Subtree") != std::string::npos);
		const auto path = merged.Conflicts[0].Path;
		merged = MergeUiDocuments(base, a, b, { { path, UiMergeChoice::Candidate } });
		CHECK(merged.Complete() && UiDocumentsEquivalent(merged.Document, b));
		merged = MergeUiDocuments(base, a, b, { { path, UiMergeChoice::Current } });
		CHECK(merged.Complete() && UiDocumentsEquivalent(merged.Document, a));

		a = base; b = base;
		auto& left = a.Nodes[0].Children;
		auto& right = b.Nodes[0].Children;
		left[1].Children.push_back(left[0]);
		left.erase(left.begin());
		right[0].Children.push_back(right[1]);
		right.erase(right.begin() + 1);
		merged = MergeUiDocuments(base, a, b);
		CHECK(!merged.Conflicts.empty() && merged.Conflicts.front().Path.find("cycle") != std::string::npos);
		const auto cycle = merged.Conflicts.front().Path;
		merged = MergeUiDocuments(base, a, b, { { cycle, UiMergeChoice::Current } });
		CHECK(merged.Complete() && UiDocumentsEquivalent(merged.Document, a));

		a = base; b = base;
		a.Nodes[0].Props.push_back({ "tooltip", "" });
		b.Nodes[0].Props.push_back({ "tooltip", "$text" });
		merged = MergeUiDocuments(base, a, b);
		CHECK(merged.Conflicts.size() == 1);
		CHECK(merged.Conflicts[0].Base == "<unset>" && merged.Conflicts[0].Current == "\"\"");
		b = base;
		b.Nodes[0].Bind.push_back({ "value", "script:missingField" });
		merged = MergeUiDocuments(base, base, b);
		CHECK(!merged.Conflicts.empty() && merged.Conflicts[0].Path.find("invalid binding") != std::string::npos);
	}

	UiNode& Node(UiDocument& doc, const std::string& id)
	{
		UiNode* found = nullptr;
		doc.ForEachNode([&](UiNode& n, const std::string&) { if (n.Id == id) found = &n; });
		if (!found) throw std::runtime_error("Missing inventory control " + id);
		return *found;
	}

	void TestResourcesAndAliases()
	{
		std::string error;
		UiDocument inventory;
		CHECK(UiDocumentIO::LoadFile("templates/project-example/assets/ui/inventory.wui", inventory, &error));
		const std::string atlas = "engine/ui/themes/Ember.watlas";
		const std::string png = "textures/char_skin_wrinkle_nrm.png";
		CHECK(Read("Engine/content/ui/themes/Ember.watlas").find("Name: shield") != std::string::npos);
		CHECK(fs::exists(fs::path("templates/project-example/assets") / png));
		for (const std::string id : { "detail_icon", "root", "equip_button" })
		{
			auto base = inventory;
			auto& source = Node(base, id);
			const bool image = source.Type == "Image";
			source.Props.erase(std::remove_if(source.Props.begin(), source.Props.end(),
				[](const UiProp& p) { return p.Name == "sprite"; }), source.Props.end());
			auto local = base, incoming = base;
			auto& left = Node(local, id);
			auto& right = Node(incoming, id);
			left.Props.push_back({ image ? "atlas" : "skin", atlas });
			const std::string sprite = image ? "shield" : source.Type == "Button" ? "button" : "panel";
			left.Props.push_back({ "sprite", sprite });
			left.Anchor.Offset.x += source.Anchor.Size.x;
			right.Props.push_back({ image ? "texture" : "skin", png });
			right.Props.push_back({ "tint", "#21A596FF" });
			const auto review = MergeUiDocuments(base, local, incoming);
			CHECK(review.Conflicts.size() == 1 && review.Error.empty());
			const auto& field = review.Conflicts.front();
			CHECK(field.Base == "<unset>" && field.Current.find(atlas) != std::string::npos);
			CHECK(field.Current.find(sprite) != std::string::npos && field.Candidate.find(png) != std::string::npos);
			for (auto choice : { UiMergeChoice::Current, UiMergeChoice::Candidate })
			{
				auto merged = MergeUiDocuments(base, local, incoming, { { field.Path, choice } });
				CHECK(merged.Complete());
				const auto& node = Node(merged.Document, id);
				CHECK(node.Anchor.Offset.x == left.Anchor.Offset.x);
				CHECK(node.FindProp("tint") && node.FindProp("tint")->Value == "#21A596FF");
				if (choice == UiMergeChoice::Current)
				{
					CHECK(node.FindProp("sprite") && node.FindProp("sprite")->Value == sprite);
					CHECK(node.FindProp(image ? "atlas" : "skin") && node.FindProp(image ? "atlas" : "skin")->Value == atlas);
					CHECK(!node.FindProp("texture"));
				}
				else
				{
					CHECK(!node.FindProp("sprite") && !node.FindProp("atlas") && !node.FindProp("textureId"));
					CHECK(node.FindProp(image ? "texture" : "skin") && node.FindProp(image ? "texture" : "skin")->Value == png);
				}
			}
		}

		auto animated = inventory, textured = inventory;
		auto& icon = Node(animated, "detail_icon");
		auto& otherIcon = Node(textured, "detail_icon");
		icon.Props.push_back({ "textureId.hover", "" });
		otherIcon.Props.push_back({ "atlas.hover", atlas });
		otherIcon.Props.push_back({ "sprite.hover", "bag" });
		otherIcon.Props.push_back({ "texture.pressed", png });
		const auto hover = MergeUiDocuments(inventory, animated, textured);
		CHECK(hover.Conflicts.size() == 1 && hover.Conflicts[0].Current.find("textureId.hover") != std::string::npos);
		const auto kept = MergeUiDocuments(inventory, animated, textured,
			{ { hover.Conflicts[0].Path, UiMergeChoice::Current } });
		CHECK(kept.Complete() && kept.Document.FindNode("detail_icon"));
		const auto* selected = kept.Document.FindNode("detail_icon");
		CHECK(selected->FindProp("textureId.hover") && !selected->FindProp("atlas.hover") && !selected->FindProp("sprite.hover"));
		CHECK(selected->FindProp("texture.pressed") && selected->FindProp("texture.pressed")->Value == png);
		// Preserve a one-sided atlas replacement in its exact source order.
		std::rotate(otherIcon.Props.begin(), otherIcon.Props.begin() + 1, otherIcon.Props.end());
		const auto unilateral = MergeUiDocuments(inventory, inventory, textured);
		CHECK(unilateral.Complete() && UiDocumentsEquivalent(unilateral.Document, textured));

		auto local = inventory, incoming = inventory;
		auto& first = Node(local, "detail_title");
		auto& second = Node(incoming, "title_label");
		first.Id = second.Id = "shared_title";
		first.Anchor.Offset.y += first.Anchor.Size.y;
		second.Props.push_back({ "color", "#21A596FF" });
		Node(local, "capacity_value").Id = "capacity_readout";
		const auto review = MergeUiDocuments(inventory, local, incoming);
		CHECK(review.Conflicts.size() == 1 && review.Error.empty());
		const auto& field = review.Conflicts.front();
		CHECK(field.Base.find("title_label") != std::string::npos && field.Base.find("detail_title") != std::string::npos);
		CHECK(field.Current.find(first.NodeKey) != std::string::npos && field.Candidate.find(second.NodeKey) != std::string::npos);
		for (auto choice : { UiMergeChoice::Current, UiMergeChoice::Candidate })
		{
			auto merged = MergeUiDocuments(inventory, local, incoming, { { field.Path, choice } });
			CHECK(merged.Complete() && ValidateUiDocument(merged.Document, nullptr));
			const auto& a = Node(merged.Document, choice == UiMergeChoice::Current ? "shared_title" : "detail_title");
			const auto& b = Node(merged.Document, choice == UiMergeChoice::Current ? "title_label" : "shared_title");
			CHECK(a.NodeKey == first.NodeKey && a.Anchor.Offset.y == first.Anchor.Offset.y);
			CHECK(b.NodeKey == second.NodeKey && b.FindProp("color") && b.FindProp("color")->Value == "#21A596FF");
			CHECK(merged.Document.FindNode("capacity_readout") && merged.Document.NodeCount() == inventory.NodeCount());
		}

		// New nodes lack a previous alias. Both survive, and the alternative
		// name is visible before the editor applies the chosen association.
		local = inventory;
		incoming = inventory;
		auto copy = Node(local, "title_label");
		copy.Id = "extra_title";
		copy.NodeKey = NewUiKey();
		local.Nodes.push_back(copy);
		copy.NodeKey = NewUiKey();
		incoming.Nodes.push_back(copy);
		const auto added = MergeUiDocuments(inventory, local, incoming);
		CHECK(added.Conflicts.size() == 1 && added.Conflicts[0].Candidate.find("extra_title_2") != std::string::npos);
		const auto accepted = MergeUiDocuments(inventory, local, incoming,
			{ { added.Conflicts[0].Path, UiMergeChoice::Candidate } });
		CHECK(accepted.Complete() && accepted.Document.NodeCount() == inventory.NodeCount() + 2);
		CHECK(accepted.Document.FindNode("extra_title") && accepted.Document.FindNode("extra_title")->NodeKey == copy.NodeKey);
	}

	void TestRetainedDrafts()
	{
		std::string error;
		Scratch scratch;
		const auto project = scratch.Root / "project";
		const auto sibling = scratch.Root / "project-copy";
		const auto ui = project / "assets" / "ui";
		fs::create_directories(ui);
		fs::create_directories(sibling);
		const auto fixture = fs::path("templates/project-example/assets/ui");
		const auto yaml = ui / "showcase_actions.wui", luau = ui / "showcase_actions.ui.luau";
		fs::copy_file(fixture / yaml.filename(), yaml);
		fs::copy_file(fixture / luau.filename(), luau);
		fs::copy_file(yaml, sibling / yaml.filename());
		auto visual = UiDocumentSession::Open(yaml, &error);
		auto script = UiDocumentSession::Open(luau, &error);
		auto other = UiDocumentSession::Open(sibling / yaml.filename(), &error);
		CHECK(visual && script && other && UiDocumentSession::PendingForProject(project).empty());
		auto old = visual->Document(), proposal = old;
		old.Nodes[0].Anchor.Offset.x -= old.Nodes[0].Anchor.Size.x;
		proposal.Nodes[0].Anchor.Offset.x += proposal.Nodes[0].Anchor.Size.x;
		CHECK(!visual->Propose(old, proposal, &error) && !visual->Dirty() && visual->HasConflicts());
		CHECK(other->Edit(proposal, "Move", other->Revision(), &error));
		const auto original = Read(luau);
		CHECK(!script->EditSource(original + "\nreturn {", script->Revision(), &error) && script->TextInvalid());
		const auto rev = script->Revision();
		script.reset();
		visual.reset();
		auto pending = UiDocumentSession::PendingForProject(project / "assets" / "..");
		CHECK(pending.size() == 2 && UiDocumentSession::PendingForProject(sibling).size() == 1);
		CHECK(UiDocumentSession::PendingForProject({}).empty());
		visual = UiDocumentSession::Find(yaml);
		script = UiDocumentSession::Find(luau);
		CHECK(visual && script && !visual->Save(&error) && !script->Save(&error));
		CHECK(!script->EditSource(script->Source() + "{", rev, &error));
		CHECK(!script->Discard(rev, &error) && script->Dirty() && Read(luau) == original);
		CHECK(script->Discard(script->Revision(), &error) && script->Revision() > rev);
		CHECK(script->Valid() && !script->CanUndo() && !script->CanRedo() && script->Source() == original);
		CHECK(UiDocumentSession::PendingForProject(project).size() == 1);
		const auto disk = UiDocumentIO::Serialize(old);
		Write(yaml, disk);
		CHECK(visual->Discard(visual->Revision(), &error) && !visual->HasConflicts());
		CHECK(visual->Source() == disk && Read(yaml) == disk && UiDocumentsEquivalent(visual->Document(), old));
		CHECK(UiDocumentSession::PendingForProject(project).empty() && other->Dirty());
		CHECK(other->Save(&error) && UiDocumentSession::PendingForProject(sibling).empty());
	}

	void TestGestureDuringProposal(const std::string& extension)
	{
		std::string error;
		Scratch scratch;
		const auto fixture = fs::path("templates/project-example/assets/ui") / ("showcase_actions" + extension);
		const auto path = scratch.Root / fixture.filename();
		fs::copy_file(fixture, path);
		auto session = UiDocumentSession::Open(path, &error);
		CHECK(session && session->Valid());
		const auto base = session->Document();
		auto start = base, incoming = base;
		start.Nodes[0].Anchor.Offset.x -= start.Nodes[0].Anchor.Size.x;
		incoming.Nodes[0].Anchor.Offset.x += incoming.Nodes[0].Anchor.Size.x;
		CHECK(session->Edit(start, "Move left", session->Revision(), &error));
		auto dragged = start;
		dragged.Nodes[0].Anchor.Offset.y += dragged.Nodes[0].Anchor.Size.y;
		CHECK(!session->Propose(base, incoming, &error) && session->HasConflicts());
		CHECK(!session->EditDelta(start, dragged, "Drag", &error));
		CHECK(session->HasConflicts() && UiDocumentsEquivalent(session->Document(), dragged));
		auto parallel = dragged, moved = dragged;
		parallel.Nodes[0].Anchor.Offset.y += parallel.Nodes[0].Anchor.Size.y;
		moved.Nodes[0].Anchor.Offset.y -= moved.Nodes[0].Anchor.Size.y;
		CHECK(!session->Edit(parallel, "Move down", session->Revision(), &error));
		CHECK(!session->EditDelta(dragged, moved, "Move up", &error));
		CHECK(session->Conflicts().size() == 1 && session->Conflicts().front().Path.find("Offset.y") != std::string::npos);
		const auto y = session->Conflicts().front().Path;
		CHECK(!session->Resolve({ { y, UiMergeChoice::Candidate } }, session->Revision(), &error));
		CHECK(session->Conflicts().size() == 1 && session->Conflicts().front().Path.find("Offset.x") != std::string::npos);
		const auto x = session->Conflicts().front().Path;
		CHECK(session->Resolve({ { x, UiMergeChoice::Candidate } }, session->Revision(), &error));
		CHECK(session->Document().Nodes[0].Anchor.Offset.y == moved.Nodes[0].Anchor.Offset.y);
		CHECK(session->Document().Nodes[0].Anchor.Offset.x == incoming.Nodes[0].Anchor.Offset.x);
		CHECK(session->Save(&error));
		UiDocument loaded;
		CHECK(UiDocumentIO::LoadFile(path, loaded, &error) && UiDocumentsEquivalent(loaded, session->Document()));
	}

	void TestSession(const std::string& extension)
	{
		std::string error;
		Scratch scratch;
		const auto fixture = fs::path("templates/project-example/assets/ui") / ("showcase_actions" + extension);
		const auto path = scratch.Root / fixture.filename();
		fs::copy_file(fixture, path);
		const bool luau = UiDocumentSession::IsLuau(path);
		auto session = UiDocumentSession::Open(path, &error);
		CHECK(session && session->Valid());
		const auto base = session->Document();
		const auto raw = session->Source();
		CHECK(base.Nodes.size() == 1);
		auto local = base, candidate = base;
		local.Nodes.front().Anchor.Offset.y += local.Nodes.front().Anchor.Size.y;
		candidate.Nodes.front().Props.front().Value = "Open gate";
		const auto combined = MergeUiDocuments(base, local, candidate);
		CHECK(combined.Complete() && combined.Document.Nodes[0].Anchor.Offset.y == local.Nodes[0].Anchor.Offset.y);
		CHECK(combined.Document.Nodes[0].Props[0].Value == "Open gate");
		CHECK(MergeUiDocuments(base, local, local).Complete());
		CHECK(session->Edit(local, "Move", session->Revision(), &error));

		// An external save contains both a layout delta and a non-layout comment.
		std::string external;
		if (luau) CHECK(UiLuauDocument::Rewrite(raw, candidate, external, &error));
		else external = UiDocumentIO::Serialize(candidate);
		const std::string comment = luau ? "-- 外部修改\n" : "# 外部修改\n";
		Write(path, comment + external);
		CHECK(session->Save(&error));
		CHECK(Read(path).find(comment) == 0 && UiDocumentsEquivalent(session->Document(), combined.Document));
		CHECK(session->Undo(&error) && UiDocumentsEquivalent(session->Document(), candidate));
		CHECK(session->Source().find(comment) == 0);
		CHECK(session->Redo(&error) && UiDocumentsEquivalent(session->Document(), combined.Document));
		auto previous = session->Document();
		auto current = previous;
		current.Nodes[0].Anchor.Offset.x -= 12;
		CHECK(session->Edit(current, "Left", session->Revision(), &error));
		auto changed = previous;
		changed.Nodes[0].Anchor.Offset.x -= 48;
		changed.Nodes[0].DisplayName = "机关";
		if (luau) CHECK(UiLuauDocument::Rewrite(Read(path), changed, external, &error));
		else external = UiDocumentIO::Serialize(changed);
		Write(path, external);
		CHECK(!session->Save(&error) && session->HasConflicts());
		CHECK(session->Conflicts().size() == 1 && session->Conflicts()[0].Path.find("Offset.x") != std::string::npos);
		const auto conflict = session->Conflicts()[0].Path;
		const auto rev = session->Revision();
		auto updated = current;
		updated.Nodes[0].Anchor.Size.x += 16;
		CHECK(!session->Edit(updated, "Widen", rev, &error) && session->HasConflicts());
		CHECK(!session->Resolve({ { conflict, UiMergeChoice::Candidate } }, rev, &error));
		CHECK(Read(path) == external);
		CHECK(session->Resolve({ { conflict, UiMergeChoice::Candidate } }, session->Revision(), &error));
		CHECK(session->Document().Nodes[0].Anchor.Size.x == updated.Nodes[0].Anchor.Size.x);
		CHECK(session->Document().Nodes[0].Anchor.Offset.x == changed.Nodes[0].Anchor.Offset.x);
		CHECK(session->Document().Nodes[0].DisplayName == "机关");
		const auto resolved = session->Document();
		CHECK(session->Save(&error));
		UiDocument reloaded;
		CHECK(UiDocumentIO::LoadFile(path, reloaded, &error) && UiDocumentsEquivalent(reloaded, resolved));
		updated.Nodes[0].DisplayName = changed.Nodes[0].DisplayName;
		CHECK(session->Undo(&error) && UiDocumentsEquivalent(session->Document(), updated));
		auto later = updated;
		later.Nodes[0].Anchor.Offset.y += 8;
		CHECK(session->Edit(later, "Edit after undo", session->Revision(), &error));
		CHECK(!session->CanRedo() && session->Save(&error));
		CHECK(UiDocumentIO::LoadFile(path, reloaded, &error) && UiDocumentsEquivalent(reloaded, later));
		CHECK(reloaded.Nodes[0].On.size() == 1 && reloaded.Nodes[0].On[0].Command == "ShowcaseActivateSwitch");

		// A later independent disk edit must survive an inverse history step.
		auto externalEdit = later;
		externalEdit.Nodes[0].DisplayName = "External label";
		if (luau) CHECK(UiLuauDocument::Rewrite(Read(path), externalEdit, external, &error));
		else external = UiDocumentIO::Serialize(externalEdit);
		Write(path, external);
		CHECK(session->Refresh(&error) && session->Undo(&error));
		CHECK(session->Document().Nodes[0].DisplayName == "External label");
		CHECK(session->Document().Nodes[0].Anchor.Offset.y == updated.Nodes[0].Anchor.Offset.y);
		CHECK(session->Save(&error));
	}

	void TestTypeAndAction(const std::string& extension)
	{
		std::string error;
		Scratch scratch;
		const auto fixture = fs::path("templates/project-example/assets/ui") / ("showcase_actions" + extension);
		const auto path = scratch.Root / fixture.filename();
		fs::copy_file(fixture, path);
		auto session = UiDocumentSession::Open(path, &error);
		CHECK(session && session->Valid());
		const auto base = session->Document();
		auto local = base, disk = base;
		CHECK(local.Nodes.at(0).Type == "Button" && local.Nodes[0].On.at(0).Event == "Click");
		local.Nodes[0].On[0].Command += "Edited";
		disk.Nodes[0].Type = "Label";
		disk.Nodes[0].DisplayName = "External label";
		auto review = MergeUiDocuments(base, local, disk);
		CHECK(review.Conflicts.size() == 1 && review.Conflicts.front().Path.find("Type") != std::string::npos);
		const auto key = review.Conflicts.front().Path;
		CHECK(!MergeUiDocuments(base, local, disk, { { key, UiMergeChoice::Candidate } }).Complete());
		CHECK(!MergeUiDocuments(base, disk, local).Complete());
		disk.Nodes[0].On.clear();
		disk.Nodes[0].Props = { { "text", disk.Nodes[0].DisplayName } };
		CHECK(session->Edit(local, "Change action", session->Revision(), &error));
		std::string source;
		if (UiDocumentSession::IsLuau(path))
			CHECK(UiLuauDocument::Rewrite(Read(path), disk, source, &error));
		else source = UiDocumentIO::Serialize(disk);
		Write(path, source);
		CHECK(!session->Save(&error) && session->HasConflicts() && Read(path) == source);
		CHECK(session->Conflicts().size() == 1 && session->Conflicts().front().Path == key);
		CHECK(session->Resolve({ { key, UiMergeChoice::Candidate } }, session->Revision(), &error));
		CHECK(UiDocumentsEquivalent(disk, session->Document()));
		CHECK(session->Undo(&error));
		local.Nodes[0].DisplayName = disk.Nodes[0].DisplayName;
		CHECK(UiDocumentsEquivalent(session->Document(), local));
		CHECK(session->Save(&error));
		UiDocument reloaded;
		CHECK(UiDocumentIO::LoadFile(path, reloaded, &error) && UiDocumentsEquivalent(reloaded, local));
	}
}

int main()
{
	try
	{
		TestStructure();
		TestResourcesAndAliases();
		TestRetainedDrafts();
		TestGestureDuringProposal(".wui");
		TestGestureDuringProposal(".ui.luau");
		TestSession(".wui");
		TestSession(".ui.luau");
		TestTypeAndAction(".wui");
		TestTypeAndAction(".ui.luau");
		std::cout << "UI merge, conflict review and inverse history passed\n";
		return 0;
	}
	catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
