#include "World/UI/UiBehavior.h"
#include "World/UI/UiComponents.h"
#include "World/UI/UiLuauDocument.h"
#include "World/UI/UiNodeRegistry.h"
#include "World/UI/UiScreen.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <stdexcept>
#include <string>

namespace
{
	using namespace World::UI;
	namespace fs = std::filesystem;
	using Kind = UiComponentKind;

	void Check(bool ok, const char* expression, int line)
	{
		if (!ok) throw std::runtime_error("line " + std::to_string(line) + ": " + expression);
	}
#define CHECK(expression) Check(static_cast<bool>(expression), #expression, __LINE__)

	struct Scratch
	{
		fs::path Root = fs::temp_directory_path() / ("world-component-" +
			std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
		Scratch() { CHECK(fs::create_directory(Root)); }
		~Scratch() { std::error_code ec; fs::remove_all(Root, ec); }
	};

	std::string Prop(const UiNode& node, const std::string& name)
	{
		const auto* prop = node.FindProp(name);
		CHECK(prop);
		return prop->Value;
	}

	std::string Key(const UiDocument& definition, Kind kind, const std::string& name)
	{
		std::vector<UiComponentField> fields;
		std::string error;
		CHECK(DescribeUiComponent(definition, fields, &error));
		for (const auto& field : fields)
			if (field.Kind == kind && field.Name == name) return field.Override;
		throw std::runtime_error("missing public field " + name);
	}

	UiDocument RoundTrip(const fs::path& path, const UiDocument& document)
	{
		std::string error;
		const bool luau = path.extension() == ".luau";
		const auto source = luau ? UiLuauDocument::Serialize(document) : UiDocumentIO::Serialize(document);
		CHECK(UiDocumentIO::WriteSourceChecked(path, source, nullptr, &error) == UiWriteResult::Written);
		CHECK(UiDocumentIO::WriteSourceChecked(path, source, nullptr, &error) == UiWriteResult::NotWritten);
		UiDocument read;
		CHECK(UiDocumentIO::LoadFile(path, read, &error));
		CHECK(UiDocumentsEquivalent(document, read));
		return read;
	}

	void Run(bool luau)
	{
		Scratch scratch;
		const std::string sourceFile = luau ? "Shortcut.ui.luau" : "Shortcut.wui";
		auto asset = fs::absolute("templates/project-example/assets/ui/hud.wui");
		if (!fs::exists(asset))
			asset = fs::path(__FILE__).parent_path().parent_path().parent_path() / "templates/project-example/assets/ui/hud.wui";
		std::string error;
		UiDocument hud;
		CHECK(UiDocumentIO::LoadFile(asset, hud, &error));
		const auto* button = hud.FindNode("heal_button");
		const auto* badge = hud.FindNode("heal_count");
		const auto* attack = hud.FindNode("attack_button");
		CHECK(button && badge && attack && button->Type == "Button" && !button->On.empty());

		UiDocument definition;
		CHECK(MakeUiComponentDefinition(hud, *button, definition, &error));
		CHECK(definition.DocumentKey != hud.DocumentKey && definition.Nodes.size() == 1);
		auto& root = definition.Nodes.front();
		root.Children = { *badge, *attack };
		auto& slot = root.Children.front();
		auto& internal = root.Children.back();
		internal.On.front().Command = EncodeUiSteps({ { "set", root.NodeKey, "label", "Ready" },
			{ "set", slot.Id, "text", "OK" } });
		CHECK(SetUiComponentPublic(root, Kind::Property, "label", true, &error));
		CHECK(SetUiComponentPublic(root, Kind::Action, "Click", true, &error));
		CHECK(SetUiComponentPublic(slot, Kind::Slot, "Badge", true, &error));
		CHECK(!SetUiComponentPublic(root, Kind::Property, "not_a_property", true, &error));
		CHECK(!UiNodeRegistry::ValidatePropertyValue("Button", "componentSource", "elsewhere", &error));
		CHECK(!UiNodeRegistry::ValidatePropertyValue("Button", "fontSize", "not a number", &error));
		const auto label = Key(definition, Kind::Property, "label");
		const auto click = Key(definition, Kind::Action, "Click");
		const auto fill = Key(definition, Kind::Slot, "Badge");
		UiDocument disk = RoundTrip(scratch.Root / sourceFile, definition);
		UiDocument page = hud;
		page.Nodes.clear();
		for (const std::string shortcut : { "Q", "E" })
		{
			UiNode instance;
			CHECK(MakeUiComponentInstance(disk, sourceFile, instance, &error));
			instance.Id = shortcut;
			if (shortcut == "Q") instance.Anchor = attack->Anchor;
			CHECK(SetUiComponentOverride(instance, disk, click, shortcut == "Q" ? "duel.attack" : "duel.heal", &error));
			if (shortcut == "Q") CHECK(SetUiComponentOverride(instance, disk, label, "Strike", &error));
			const auto before = instance.Props.size();
			CHECK(!SetUiComponentOverride(instance, disk, "fontSize", "40", &error));
			CHECK(instance.Props.size() == before);
			UiNode local = *badge;
			local.Id = "badge_" + shortcut;
			local.NodeKey = NewUiKey();
			local.Props = { { "text", shortcut } };
			CHECK(FillUiComponentSlot(instance, disk, fill, local, &error));
			page.Nodes.push_back(std::move(instance));
		}
		CHECK(page.Nodes.front().NodeKey != page.Nodes.back().NodeKey);
		page = RoundTrip(scratch.Root / (luau ? "Page.wui" : "Page.ui.luau"), page);
		const auto original = UiDocumentIO::Serialize(page);
		size_t reads = 0;
		auto loader = [&](const std::string& path, UiDocument& out, std::string* message)
		{
			if (path != sourceFile) { if (message) *message = "missing definition"; return false; }
			++reads;
			out = disk;
			return true;
		};
		UiScreen screen;
		CHECK(screen.Build(page, &error, loader));
		CHECK(reads == 1 && UiDocumentIO::Serialize(page) == original);
		CHECK(screen.Find("Q") && screen.Find("E") && screen.Find("badge_Q") && screen.Find("badge_E"));
		const auto& q = *screen.Find("Q")->Source;
		const auto& e = *screen.Find("E")->Source;
		CHECK(q.On.front().Command == "duel.attack" && e.On.front().Command == "duel.heal");
		CHECK(Prop(q, "label") == "Strike" && Prop(e, "label") == Prop(*button, "label"));
		CHECK(Prop(*screen.Find("badge_Q")->Source, "text") == "Q" && Prop(*screen.Find("badge_E")->Source, "text") == "E");
		CHECK(q.Children.front().NodeKey != e.Children.front().NodeKey);
		CHECK(q.Children.back().Id != e.Children.back().Id && q.Children.back().NodeKey != e.Children.back().NodeKey);
		CHECK(q.Children.back().Id.size() < 64 && e.Children.back().Id.size() < 64);
		const auto oldInternal = q.Children.back().NodeKey;
		for (const auto* target : { &q, &e })
		{
			UiBehaviorSteps steps;
			CHECK(DecodeUiSteps(target->Children.back().On.front().Command, steps, error));
			CHECK(steps.size() == 2 && steps[0][1] == target->NodeKey && steps[1][1] == target->Children.front().Id);
		}

		// Two wrappers each contain the same two shortcuts. Their aliases,
		// slot fills and set targets must now be distinct across four instances.
		const auto* group = hud.FindNode("combat");
		CHECK(group);
		UiDocument wrapper;
		CHECK(MakeUiComponentDefinition(hud, *group, wrapper, &error));
		wrapper.Nodes.front().Children = page.Nodes;
		const std::string wrapperFile = luau ? "Wrapper.wui" : "Wrapper.ui.luau";
		wrapper = RoundTrip(scratch.Root / wrapperFile, wrapper);
		auto nested = page;
		nested.Nodes.clear();
		for (const std::string id : { "left", "right" })
		{
			UiNode instance;
			CHECK(MakeUiComponentInstance(wrapper, wrapperFile, instance, &error));
			instance.Id = id;
			nested.Nodes.push_back(std::move(instance));
		}
		auto nestedLoader = [&](const std::string& path, UiDocument& out, std::string* message)
		{
			if (path == wrapperFile) { out = wrapper; return true; }
			return loader(path, out, message);
		};
		const auto nestedOriginal = nested;
		CHECK(ExpandUiComponents(nested, &error, nestedLoader));
		CHECK(nested.NodeCount() == 18 && ValidateUiDocument(nested, nullptr));
		for (const auto& outer : nested.Nodes)
		{
			CHECK(outer.Children.size() == 2);
			for (size_t i = 0; i != 2; ++i)
			{
				const auto& shortcut = outer.Children[i];
				CHECK(Prop(shortcut.Children.front().Children.front(), "text") == (i ? "E" : "Q"));
				CHECK(shortcut.Id.size() < 64 && shortcut.Children.back().Id.size() < 64);
				UiBehaviorSteps steps;
				CHECK(DecodeUiSteps(shortcut.Children.back().On.front().Command, steps, error));
				CHECK(steps[0][1] == shortcut.NodeKey && steps[1][1] == shortcut.Children.front().Id);
			}
		}
		const auto beforeCycle = disk;
		disk.Nodes.front().Children.push_back(nestedOriginal.Nodes.front());
		auto cyclic = nestedOriginal;
		CHECK(!ExpandUiComponents(cyclic, &error, nestedLoader) && error.find("cyclic") != std::string::npos);
		CHECK(UiDocumentsEquivalent(cyclic, nestedOriginal));
		disk = beforeCycle;

		auto& changed = disk.Nodes.front();
		changed.Id = "renamed_button";
		for (auto& prop : changed.Props) if (prop.Name == "label") prop.Value = "Recover";
		CHECK(SetUiComponentPublic(changed.Children.front(), Kind::Slot, "KeyCap", true, &error));
		std::reverse(changed.Children.begin(), changed.Children.end());
		CHECK(screen.Build(page, &error, loader));
		CHECK(screen.Find("Q")->Source->Children.front().NodeKey == oldInternal);
		CHECK(Prop(*screen.Find("Q")->Source, "label") == "Strike");
		CHECK(Prop(*screen.Find("E")->Source, "label") == "Recover");
		CHECK(Prop(*screen.Find("badge_Q")->Source, "text") == "Q" && Prop(*screen.Find("badge_E")->Source, "text") == "E");
		CHECK(ResetUiComponentOverride(page.Nodes.front(), label));
		CHECK(screen.Build(page, &error, loader) && Prop(*screen.Find("Q")->Source, "label") == "Recover");

		const auto lastGood = disk;
		const auto* valid = screen.Find("Q");
		auto reject = [&]()
		{
			const auto unchanged = UiDocumentIO::Serialize(page);
			auto copy = page;
			CHECK(!ExpandUiComponents(copy, &error, loader) && !error.empty());
			CHECK(UiDocumentIO::Serialize(copy) == unchanged);
			CHECK(!screen.Build(page, &error, loader) && screen.Find("Q") == valid);
			CHECK(Prop(*screen.Find("Q")->Source, "label") == "Recover");
			disk = lastGood;
		};
		CHECK(SetUiComponentPublic(disk.Nodes.front().Children.back(), Kind::Slot, "KeyCap", false, &error));
		reject();
		disk.Nodes.front().Children.back().Type = "Image";
		reject();
		disk.Nodes.front().Children.front().Type = "UninstalledPluginType";
		reject();
		disk.DocumentKey = NewUiKey();
		reject();
		disk.Nodes.front().Children.push_back(page.Nodes.front());
		reject();
		auto missing = [](const std::string&, UiDocument&, std::string*) { return false; };
		CHECK(!screen.Build(page, &error, missing) && screen.Find("Q") == valid);
		CHECK(!MakeUiComponentInstance(disk, "../outside.wui", page.Nodes.front(), &error));
		CHECK(!MakeUiComponentInstance(disk, "scripts/behavior.luau", page.Nodes.front(), &error));

		CHECK(DetachUiComponent(page, "Q", &error, loader));
		CHECK(!IsUiComponentInstance(page.Nodes.front()) && IsUiComponentInstance(page.Nodes.back()));
		CHECK(Prop(page.Nodes.front(), "label") == "Recover");
		CHECK(page.Nodes.front().Children.front().NodeKey == oldInternal);
		for (auto& prop : disk.Nodes.front().Props) if (prop.Name == "label") prop.Value = "Changed again";
		CHECK(screen.Build(page, &error, loader));
		CHECK(Prop(*screen.Find("Q")->Source, "label") == "Recover");
		CHECK(Prop(*screen.Find("E")->Source, "label") == "Changed again");
		CHECK(ResetUiComponentOverride(page.Nodes.back(), fill));
		CHECK(screen.Build(page, &error, loader) && !screen.Find("badge_E") && screen.Find("badge_Q"));
		CHECK(UiDocumentsEquivalent(page, RoundTrip(scratch.Root / (luau ? "Detached.ui.luau" : "Detached.wui"), page)));
	}
}

int main()
{
	try
	{
		Run(false);
		Run(true);
		std::puts("UI component tests passed");
		return 0;
	}
	catch (const std::exception& ex)
	{
		std::fprintf(stderr, "UI component test failed: %s\n", ex.what());
		return 1;
	}
}
