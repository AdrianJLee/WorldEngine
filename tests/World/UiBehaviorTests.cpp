#include "World/Asset/ScriptArtifact.h"
#include "World/Gameplay/Framework/EventBus.h"
#include "World/UI/UiBehavior.h"
#include "World/UI/UiCommandRouter.h"
#include "World/UI/UiHost.h"
#include "World/UI/UiLuauDocument.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>

namespace
{
	using namespace World;
	using namespace World::UI;
	namespace fs = std::filesystem;
	constexpr char kModule[] = "scripts/ui/Inventory.luau";

	void Check(bool ok, int line, const char* expression)
	{
		if (!ok) throw std::runtime_error("line " + std::to_string(line) + ": " + expression);
	}
#define CHECK(expression) Check(static_cast<bool>(expression), __LINE__, #expression)

	std::string Read(const fs::path& path)
	{
		std::ifstream file(path, std::ios::binary);
		CHECK(file);
		return { std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>() };
	}

	void Write(const fs::path& path, const std::string& source)
	{
		std::ofstream file(path, std::ios::binary | std::ios::trunc);
		file << source;
		file.close();
		CHECK(file && Read(path) == source);
	}

	struct Project
	{
		const fs::path Root = fs::temp_directory_path() / ("we-ui-behavior-" + NewUiKey());
		const std::string Source = Read("tests/fixtures/content/ui/InventoryBehavior.luau");
		Project()
		{
			CHECK(fs::create_directory(Root));
			CHECK(fs::create_directories(Root / "scripts/ui"));
			CHECK(fs::create_directory(Root / "ui"));
			Write(Root / kModule, Source);
		}
		~Project() { std::error_code ec; fs::remove_all(Root, ec); }
		Project(const Project&) = delete;
		Project& operator=(const Project&) = delete;

		UiDocument SaveAndReload(const std::string& logical, const UiDocument& source) const
		{
			const auto path = Root / logical;
			Write(path, path.extension() == ".luau" ? UiLuauDocument::Serialize(source) : UiDocumentIO::Serialize(source));
			UiDocument disk;
			CHECK(UiDocumentIO::LoadFile(path, disk));
			CHECK(UiDocumentsEquivalent(source, disk));
			return disk;
		}
	};

	UiDocument Template(const std::string& name)
	{
		UiDocument document;
		CHECK(UiDocumentIO::LoadFile(fs::absolute("templates/project-example/assets/ui") / name, document));
		return document;
	}

	UiNode& Node(UiDocument& document, const std::string& id)
	{
		UiNode* result = nullptr;
		document.ForEachNode([&](UiNode& node, const std::string&) { if (node.Id == id) result = &node; });
		CHECK(result);
		return *result;
	}

	void Bind(UiNode& node, const UiBehaviorSteps& steps)
	{
		node.Props.push_back({ "uiScript", kModule });
		node.On = { { "Click", EncodeUiSteps(steps) } };
		UiBehaviorSteps decoded;
		std::string error;
		CHECK(DecodeUiSteps(node.On.front().Command, decoded, error) && decoded == steps);
	}

	UiDocument Inventory()
	{
		auto page = Template("inventory.wui");
		Bind(Node(page, "tab_material"), { { "set", Node(page, "slot_1").NodeKey, "label", "Healing Flask" },
			{ "call", "selectItem" } });
		Bind(Node(page, "drop_button"), { { "set", "stock_label", "text", "Discard" }, { "call", "fail" } });
		return page;
	}

	void Draw(UiHost& host, Wui::WuiContext& ctx, float seconds = 0.0f)
	{
		Wui::WuiInputState input;
		input.ViewportSize = host.Screen().Document().Design.Resolution;
		ctx.BeginFrame(input);
		host.DrawFrame(ctx, input, seconds);
		ctx.EndFrame();
	}

	void Click(UiHost& host, const char* id)
	{
		const auto& screen = host.Screen();
		const auto box = screen.Viewport().DesignRectToPhysical(screen.RectOf(id));
		CHECK(box.W > 0 && box.H > 0);
		Wui::WuiInputState press, release;
		press.MousePos = release.MousePos = { box.X + box.W / 2, box.Y + box.H / 2 };
		press.MouseDown[0] = press.MouseClicked[0] = true;
		release.MouseReleased[0] = true;
		CHECK(host.RouteInput(press));
		CHECK(host.RouteInput(release));
	}

	void TestIdlePresentation(const Project& project)
	{
		auto page = project.SaveAndReload("ui/inventory.wui", Inventory());
		Wui::WuiContext ctx;
		UiHost play;
		play.InitializeForLevels(project.Root);
		CHECK(play.OpenDocument("ui/inventory.wui"));
		const auto& label = Node(page, "stock_label");
		CHECK(play.SetPageProperty(play.PageInstance(play.Screen()), label.NodeKey, "text", "Supplies"));
		Wui::WuiInputState idle;
		idle.ViewportSize = page.Design.Resolution;
		play.SetSurface({ idle.ViewportSize, 1.0f });
		CHECK(!play.CanDeferIdleInput(idle));
		Draw(play, ctx);
		CHECK(play.CanDeferIdleInput(idle));
		auto input = idle;
		input.MouseReleased[0] = true;
		CHECK(!play.CanDeferIdleInput(input));
		input = idle;
		input.Events.emplace_back().Kind = Wui::WuiEventKind::PointerCancel;
		CHECK(!play.CanDeferIdleInput(input));
		input = idle;
		input.TextInput.push_back(0x4E2D);
		CHECK(!play.CanDeferIdleInput(input));
		input = idle;
		input.SourceMount = ctx.Mount() + 1;
		CHECK(!play.CanDeferIdleInput(input));

		ctx.SetDeferredPresentation(true);
		Draw(play, ctx);
		bool arrived = false;
		play.SetPresentationBarrier([&] { ctx.PresentFrame(true); arrived = true; });
		UI::UiPresentationSnapshot snapshot;
		CHECK(!arrived && play.CanDeferIdleInput(idle));
		CHECK(play.CapturePresentation(0, snapshot) && arrived);
		CHECK(snapshot.Fields.size() == 1 && snapshot.Fields.front().NodeKey == label.NodeKey &&
			snapshot.Fields.front().Value == "Supplies");
		play.SetPresentationBarrier({});
		Click(play, "tab_material");
		play.CancelInput(); // Leave only the timer scheduled by InventoryBehavior.
		Draw(play, ctx, .06f);
		CHECK(!play.CanDeferIdleInput(idle));
		ctx.PresentFrame(true);
		play.RouteInput(idle);
		CHECK(play.GetProperty("detail_hint", "text") == "Ready");
		CHECK(play.Commands().Size() == 1 && play.Commands().Commands().front().Command == "inventory.ready");
	}

	void TestBothLayoutsAndDispatch(const Project& project)
	{
		for (const std::string name : { "showcase_actions.wui", "showcase_actions.ui.luau" })
		{
			auto page = Template(name);
			auto& button = page.Nodes.front();
			Bind(button, { { "set", button.NodeKey, "label", "Prepare" }, { "call", "activate" } });
			const auto logical = "ui/" + name;
			auto disk = project.SaveAndReload(logical, page);
			UiHost play, simulation;
			play.InitializeForLevels(project.Root);
			CHECK(play.OpenDocument(logical));
			simulation.InitializeSimulation(project.Root);
			CHECK(simulation.OpenDraft(disk, logical));
			Gameplay::EventBus bus;
			size_t delivered = 0;
			bus.Subscribe<UiCommandEvent>([&](const auto& event) {
				CHECK(std::string(event.Command) == "ShowcaseActivateSwitch");
				CHECK(std::string(event.NodeId) == button.Id);
				++delivered;
			});
			Wui::WuiContext ctx;
			for (UiHost* host : { &simulation, &play })
			{
				Draw(*host, ctx);
				Click(*host, button.Id.c_str());
				CHECK(host->LastBehaviorError().empty() && host->GetProperty(button.Id, "label") == "Activated");
				const auto queue = host->Commands();
				CHECK(queue.Size() == 1 && queue.Commands().front().BehaviorPath == kModule);
				CHECK(queue.Commands().front().BehaviorFunction == "activate");
				CHECK(queue.Commands().front().Command == "ShowcaseActivateSwitch");
				const auto count = host->IsSimulation() ? 0u : 1u;
				CHECK(UiCommandRouter::Dispatch(queue, bus, &host->Navigator()).Dispatched == count);
				CHECK(bus.DispatchPending() == count && delivered == count);
				Draw(*host, ctx);
				bool painted = false;
				for (const auto& command : ctx.Commands()) painted |= command.Text == "Activated";
				CHECK(painted);
			}
		}
	}

	void TestIsolationAndRollback(const Project& project)
	{
		const auto page = project.SaveAndReload("ui/inventory.wui", Inventory());
		UiHost a, b;
		Wui::WuiContext ctx;
		for (UiHost* host : { &a, &b })
		{
			host->InitializeSimulation(project.Root);
			CHECK(host->OpenDraft(page, "ui/inventory.wui"));
			Draw(*host, ctx);
			Click(*host, "tab_material");
			CHECK(host->LastBehaviorError().empty());
			CHECK(host->GetProperty("slot_1", "label") == "Healing Flask");
			CHECK(host->GetProperty("stock_label", "text") == "Supplies 1");
			CHECK(host->Commands().Size() == 1 && host->Commands().Commands().front().Value == "1");
			CHECK(host->Commands().Commands().front().Command == "inventory.pick.3");
		}
		Draw(a, ctx, 0.1f);
		a.RouteInput({});
		CHECK(a.GetProperty("detail_hint", "text") == "Ready");
		CHECK(a.Commands().Size() == 1 && a.Commands().Commands().front().Command == "inventory.ready");
		a.RouteInput({});
		CHECK(a.Commands().Empty() && b.GetProperty("detail_hint", "text") != "Ready");
		const auto before = a.GetProperty("drop_button", "label");
		Click(a, "drop_button");
		CHECK(a.Commands().Empty() && a.GetProperty("drop_button", "label") == before);
		CHECK(a.GetProperty("stock_label", "text") == "Supplies 1");
		CHECK(a.LastBehaviorError().find("fail") != std::string::npos);
		CHECK(a.LastBehaviorError().find("sensitive-input") == std::string::npos);
		Click(a, "drop_button");
		CHECK(a.Commands().Empty() && !a.LastBehaviorError().empty());
		Draw(a, ctx, 0.1f);
		a.RouteInput({});
		CHECK(a.Commands().Empty());
		auto moved = page;
		Node(moved, "root").Anchor.Offset.x += Node(moved, "root").Anchor.Size.x * 0.01f;
		CHECK(a.RefreshSimulation(moved));
		Draw(a, ctx);
		Click(a, "tab_material");
		CHECK(a.GetProperty("stock_label", "text") == "Supplies 2");
		CHECK(b.GetProperty("stock_label", "text") == "Supplies 1");
		CHECK(a.OpenDocument("ui/showcase_actions.wui"));
		Draw(a, ctx, 0.1f);
		a.RouteInput({});
		CHECK(a.Commands().Empty() && a.LastBehaviorError().empty());
		CHECK(a.SimulationBack());
		Draw(a, ctx, 0.1f);
		a.RouteInput({});
		CHECK(a.Commands().Empty());
		Click(a, "tab_material");
		CHECK(a.GetProperty("stock_label", "text") == "Supplies 3");
	}

	void TestTimerNavigationAndRecovery(const Project& project)
	{
		UiHost simulation;
		simulation.InitializeSimulation(project.Root);
		simulation.SetBehaviorLoader([](const fs::path& logical, std::string& bytes, std::string&) {
			CHECK(logical == kModule);
			bytes = R"luau(
				return {
					fail = function(event)
						ui.setState("count", 90)
						ui.request("inventory.drop")
						ui.after(0, "late")
						while true do end
					end,
					selectItem = function(event)
						local count = tonumber(ui.getState("count") or "0") + 1
						ui.setState("count", count)
						ui.set("stock_label", "text", count)
						ui.after(0, "leave")
						ui.after(0, "late")
					end,
					leave = function(event) ui.open("ui/showcase_actions.wui") end,
					late = function(event)
						ui.set("stock_label", "text", "Stale")
						ui.request("inventory.drop")
					end,
					activate = function(event) ui.close() end,
				}
			)luau";
			return true;
		});
		CHECK(simulation.OpenDocument("ui/inventory.wui"));
		Wui::WuiContext ctx;
		Draw(simulation, ctx);
		const auto initial = simulation.PageInstance(simulation.Screen());
		const auto stock = simulation.GetProperty("stock_label", "text");
		Click(simulation, "drop_button");
		CHECK(simulation.LastBehaviorError().find("budget") != std::string::npos);
		CHECK(simulation.Commands().Empty() && simulation.GetProperty("stock_label", "text") == stock);
		simulation.RouteInput({});
		CHECK(simulation.Commands().Empty() && simulation.GetProperty("stock_label", "text") == stock);
		Click(simulation, "tab_material");
		CHECK(simulation.LastBehaviorError().empty() && simulation.Commands().Empty());
		CHECK(simulation.PageInstance(simulation.Screen()) == initial);
		CHECK(simulation.GetProperty("stock_label", "text") == "1");

		// Both timers are due on the same sample as a second real button click.
		// The first navigation must stop both the later timer and the click.
		const auto& screen = simulation.Screen();
		const auto box = screen.Viewport().DesignRectToPhysical(screen.RectOf("tab_material"));
		Wui::WuiInputState input;
		for (const auto kind : { Wui::WuiEventKind::PointerDown, Wui::WuiEventKind::PointerUp })
		{
			auto& edge = input.Events.emplace_back();
			edge.Kind = kind;
			edge.Position = { box.X + box.W / 2, box.Y + box.H / 2 };
		}
		CHECK(simulation.RouteInput(input));
		CHECK(simulation.InputRouter().LastFrame().CommandsEmitted == 1);
		const auto requests = simulation.Commands();
		CHECK(requests.IsSimulation() && requests.Size() == 1);
		const auto& open = requests.Commands().front();
		CHECK(open.Event == "Timer" && open.Command == "ui.open:ui/showcase_actions.wui");
		CHECK(simulation.GetProperty("stock_label", "text") == "1");
		std::string error;
		CHECK(simulation.HandleLocalCommand(open.Command, &error) && error.empty());
		CHECK(!simulation.FindPage(initial) && simulation.SimulationBack(&error));
		Draw(simulation, ctx);
		simulation.RouteInput({});
		CHECK(simulation.Commands().Empty() && simulation.GetProperty("stock_label", "text") == "1");
		Click(simulation, "tab_material");
		CHECK(simulation.GetProperty("stock_label", "text") == "2");
	}

	void TestAtomicPageStack(const Project& project)
	{
		UiHost host;
		host.InitializeForLevels(project.Root);
		CHECK(host.OpenDocument("ui/inventory.wui"));
		std::string error;
		CHECK(host.HandleLocalCommand("ui.open:ui/showcase_actions.wui", &error) && error.empty());
		CHECK(host.Navigator().Count() == 1);
		const auto page = host.Navigator().Top()->Instance;
		auto inventory = Inventory();
		auto& title = Node(inventory, "stock_label").Props.front().Value;
		const auto old = title;
		title = "Inventory after atomic reload";
		project.SaveAndReload("ui/inventory.wui", inventory);
		auto other = Template("showcase_actions.wui");
		auto& control = other.Nodes.front();
		Bind(control, { { "set", control.NodeKey, "label", "Prepare" }, { "call", "activate" } });
		const auto second = "scripts/ui/Second.luau";
		control.Props.back().Value = second;
		project.SaveAndReload("ui/showcase_actions.wui", other);
		Write(project.Root / second, "return {");
		host.PollDocumentChanges();
		CHECK(!host.LastReloadError().empty() && host.GetProperty("stock_label", "text") == old);
		CHECK(host.Navigator().Top()->Instance == page);
		Write(project.Root / second, project.Source);
		host.PollDocumentChanges();
		CHECK(host.LastReloadError().empty() && host.GetProperty("stock_label", "text") == title);
		CHECK(host.Navigator().Top()->Instance == page);
	}

	void TestBehaviorArtifact(const Project& project)
	{
		std::vector<uint8_t> artifact, payload;
		std::string error;
		CHECK(Asset::ScriptArtifact::Pack(kModule, project.Source, artifact, &error));
		CHECK(Asset::ScriptArtifact::IsArtifactBytes(artifact.data(), artifact.size()));
		CHECK(Asset::ScriptArtifact::Unpack(kModule, artifact.data(), artifact.size(), payload, &error));
		CHECK(!payload.empty() && payload.front() == Asset::ScriptArtifact::LuauBytecodeVersion());
		artifact.back() ^= 1;
		CHECK(!Asset::ScriptArtifact::Unpack(kModule, artifact.data(), artifact.size(), payload, &error));
	}

	void TestFailureKeepsPage(const Project& project)
	{
		auto page = Inventory();
		UiHost simulation;
		simulation.InitializeSimulation(project.Root);
		std::string source = project.Source, error;
		bool available = true;
		simulation.SetBehaviorLoader([&](const fs::path& logical, std::string& bytes, std::string&) {
			CHECK(logical == kModule);
			bytes = source;
			return available;
		});
		const auto open = [&] { return simulation.OpenDraft(page, "ui/inventory.wui", &error); };
		CHECK(open() && simulation.CheckSimulationDependencies(&error));
		const auto instance = simulation.PageInstance(simulation.Screen());
		available = false;
		CHECK(!open() && !error.empty());
		available = true;
		for (const auto* invalid : { "return {", "return {}", "while true do end",
			"ui.setState('x', true)", "return { f = string.rep('x', 9 * 1024 * 1024) }" })
		{
			source = invalid;
			CHECK(!simulation.CheckSimulationDependencies(&error));
			CHECK(!simulation.RefreshSimulation(page, &error));
			CHECK(!open() && !error.empty() && simulation.PageInstance(simulation.Screen()) == instance);
		}
		source = project.Source;
		for (const auto* invalid : { "scripts/ui/../Gameplay.luau", "scripts/ui/Page.ui.luau", "scripts/Other.luau" })
		{
			Node(page, "tab_material").Props.back().Value = invalid;
			CHECK(!open() && !error.empty());
		}
		Wui::WuiContext ctx;
		Draw(simulation, ctx);
		Click(simulation, "tab_material");
		CHECK(simulation.GetProperty("stock_label", "text") == "Supplies 1");
		UiHost play;
		play.InitializeForLevels(project.Root);
		CHECK(play.OpenDocument("ui/inventory.wui"));
		Draw(play, ctx);
		Click(play, "tab_material");
		Write(project.Root / kModule, "return {");
		play.PollDocumentChanges();
		CHECK(!play.LastReloadError().empty());
		Click(play, "tab_material");
		CHECK(play.GetProperty("stock_label", "text") == "Supplies 2");
		source.replace(source.find("Supplies "), sizeof("Supplies ") - 1, "Reloaded ");
		Write(project.Root / kModule, source);
		play.PollDocumentChanges();
		CHECK(play.LastReloadError().empty());
		Draw(play, ctx);
		Click(play, "tab_material");
		CHECK(play.GetProperty("stock_label", "text") == "Reloaded 1");
	}
}

int main()
{
	try
	{
		Project project;
		TestBehaviorArtifact(project);
		TestIdlePresentation(project);
		TestBothLayoutsAndDispatch(project);
		TestIsolationAndRollback(project);
		TestTimerNavigationAndRecovery(project);
		TestAtomicPageStack(project);
		TestFailureKeepsPage(project);
	}
	catch (const std::exception& error)
	{
		std::fprintf(stderr, "World.UiBehavior FAILED: %s\n", error.what());
		return 1;
	}
	std::puts("World.UiBehavior OK");
	return 0;
}
