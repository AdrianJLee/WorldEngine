//
//
//

#include "World/Core/KeyCodes.h"
#include "World/Gameplay/Framework/EventBus.h"
#include "World/UI/UiCommandRouter.h"
#include "World/UI/UiHost.h"
#include "World/UI/UiInputRouter.h"
#include "World/UI/UiNavigator.h"
#include "World/UI/UiScreen.h"
#include "World/UI/UiTypes.h"
#include "World/Utils/Paths.h"
#include "World/WUI/WuiContext.h"

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include <glm/glm.hpp>

namespace
{
	using namespace World;
	using namespace World::UI;

	void Check(bool condition, const char* expression, int line)
	{
		if (!condition)
			throw std::runtime_error(std::string("line ") + std::to_string(line) + ": " + expression);
	}
#define CHECK(expression) Check(static_cast<bool>(expression), #expression, __LINE__)

	void CheckStr(const std::string& actual, const std::string& expected, const char* expression, int line)
	{
		if (actual != expected)
		{
			throw std::runtime_error(std::string("line ") + std::to_string(line) + ": " + expression +
				" (actual '" + actual + "', expected '" + expected + "')");
		}
	}
#define CHECK_STR(actual, expected) CheckStr((actual), (expected), #actual " == " #expected, __LINE__)

	void CheckNear(float actual, float expected, float tolerance, const char* expression, int line)
	{
		if (std::fabs(actual - expected) > tolerance)
		{
			throw std::runtime_error(std::string("line ") + std::to_string(line) + ": " + expression +
				" (actual " + std::to_string(actual) + ", expected " + std::to_string(expected) + ")");
		}
	}
#define CHECK_NEAR(actual, expected, tolerance) \
	CheckNear(static_cast<float>(actual), static_cast<float>(expected), static_cast<float>(tolerance), #actual " ~= " #expected, __LINE__)

	constexpr float kDesignW = 1920.0f;
	constexpr float kDesignH = 1080.0f;

	//
	const char* kDocAlpha = R"YAML(FormatVersion: 1
Screen: HUD
Design:
  Resolution: [1920, 1080]
  ScaleMode: ConstantPixelSize
Nodes:
  - Id: root
    Type: Panel
    Props:
      scrollable: "true"
    Anchor:
      Min: [0, 0]
      Max: [1, 1]
      Pivot: [0.5, 0.5]
      Offset: [0, 0]
      Size: [0, 0]
    Children:
      - Id: label
        Type: Label
        Props:
          text: Alpha
        Anchor:
          Min: [0, 0]
          Max: [0, 0]
          Pivot: [0, 0]
          Offset: [0, 0]
          Size: [200, 60]
      - Id: step
        Type: Label
        Props:
          text: Step
        Anchor:
          Min: [0, 0]
          Max: [0, 0]
          Pivot: [0, 0]
          Offset: [0, 1400]
          Size: [200, 60]
      - Id: action
        Type: Button
        Props:
          label: Go
        Anchor:
          Min: [0, 0]
          Max: [0, 0]
          Pivot: [0, 0]
          Offset: [0, 200]
          Size: [200, 60]
)YAML";

	const char* kDocBravo = R"YAML(FormatVersion: 1
Screen: HUD
Design:
  Resolution: [1920, 1080]
  ScaleMode: ConstantPixelSize
Nodes:
  - Id: root
    Type: Panel
    Props:
      scrollable: "true"
    Anchor:
      Min: [0, 0]
      Max: [1, 1]
      Pivot: [0.5, 0.5]
      Offset: [0, 0]
      Size: [0, 0]
    Children:
      - Id: label
        Type: Label
        Props:
          text: Bravo-Charlie
        Anchor:
          Min: [0, 0]
          Max: [0, 0]
          Pivot: [0, 0]
          Offset: [0, 0]
          Size: [200, 60]
      - Id: step
        Type: Label
        Props:
          text: Step
        Anchor:
          Min: [0, 0]
          Max: [0, 0]
          Pivot: [0, 0]
          Offset: [0, 1400]
          Size: [200, 60]
      - Id: action
        Type: Button
        Props:
          label: Go
        Anchor:
          Min: [0, 0]
          Max: [0, 0]
          Pivot: [0, 0]
          Offset: [0, 200]
          Size: [200, 60]
      - Id: extra
        Type: Label
        Props:
          text: Extra
        Anchor:
          Min: [0, 0]
          Max: [0, 0]
          Pivot: [0, 0]
          Offset: [0, 300]
          Size: [200, 60]
)YAML";

	const char* kDocMalformed = "FormatVersion: 1\nScreen: HUD\nNodes: [oops\n";
	const char* kDocBadVersion = R"YAML(FormatVersion: 2
Screen: HUD
Design:
  Resolution: [1920, 1080]
  ScaleMode: ConstantPixelSize
Nodes:
  - Id: root
    Type: Panel
    Anchor:
      Min: [0, 0]
      Max: [1, 1]
      Pivot: [0.5, 0.5]
      Offset: [0, 0]
      Size: [0, 0]
    Children:
      - Id: label
        Type: Label
        Props:
          text: ShouldNeverAppear
        Anchor:
          Min: [0, 0]
          Max: [0, 0]
          Pivot: [0, 0]
          Offset: [0, 0]
          Size: [200, 60]
)YAML";

	//
	const char* kDocPageA = R"YAML(FormatVersion: 1
Screen: PageA
Design:
  Resolution: [1920, 1080]
  ScaleMode: ConstantPixelSize
Nodes:
  - Id: page_root
    Type: Panel
    Anchor: { Min: [0, 0], Max: [1, 1], Pivot: [0.5, 0.5], Offset: [0, 0], Size: [0, 0] }
    Children:
      - Id: page_label
        Type: Label
        Props: { text: PageABody }
        Anchor: { Min: [0, 0], Max: [0, 0], Pivot: [0, 0], Offset: [0, 0], Size: [400, 60] }
      - Id: page_close
        Type: Button
        Props: { label: ClosePageA }
        On: { Click: ui.close }
        Anchor: { Min: [0, 0], Max: [0, 0], Pivot: [0, 0], Offset: [0, 200], Size: [200, 60] }
)YAML";

	const char* kDocPageB = R"YAML(FormatVersion: 1
Screen: PageB
Design:
  Resolution: [1920, 1080]
  ScaleMode: ConstantPixelSize
Nodes:
  - Id: page_root
    Type: Panel
    Anchor: { Min: [0, 0], Max: [1, 1], Pivot: [0.5, 0.5], Offset: [0, 0], Size: [0, 0] }
    Children:
      - Id: page_label
        Type: Label
        Props: { text: PageBBody }
        Anchor: { Min: [0, 0], Max: [0, 0], Pivot: [0, 0], Offset: [0, 0], Size: [400, 60] }
)YAML";

	const char* kDocPageBReloaded = R"YAML(FormatVersion: 1
Screen: PageB
Design:
  Resolution: [1920, 1080]
  ScaleMode: ConstantPixelSize
Nodes:
  - Id: page_root
    Type: Panel
    Anchor: { Min: [0, 0], Max: [1, 1], Pivot: [0.5, 0.5], Offset: [0, 0], Size: [0, 0] }
    Children:
      - Id: page_label
        Type: Label
        Props: { text: PageBReloaded }
        Anchor: { Min: [0, 0], Max: [0, 0], Pivot: [0, 0], Offset: [0, 0], Size: [400, 60] }
)YAML";

	const char* kDocModalC = R"YAML(FormatVersion: 1
Screen: ModalC
Design:
  Resolution: [1920, 1080]
  ScaleMode: ConstantPixelSize
Nodes:
  - Id: modal_root
    Type: Panel
    Anchor: { Min: [0, 0], Max: [0, 0], Pivot: [0, 0], Offset: [400, 300], Size: [600, 400] }
    Children:
      - Id: modal_label
        Type: Label
        Props: { text: ModalCBody }
        Anchor: { Min: [0, 0], Max: [0, 0], Pivot: [0, 0], Offset: [0, 0], Size: [400, 60] }
)YAML";


	class TempUiProject
	{
	public:
		explicit TempUiProject(const std::string& document)
		{
			std::error_code error;
			const unsigned long long unique = static_cast<unsigned long long>(
				std::chrono::steady_clock::now().time_since_epoch().count());
			m_Root = std::filesystem::temp_directory_path(error) /
				("we-ui-hotreload-" + std::to_string(unique));
			std::filesystem::create_directories(m_Root / "ui", error);
			Write(document, __LINE__);
		}

		~TempUiProject()
		{
			std::error_code error;
			std::filesystem::remove_all(m_Root, error);
		}

		TempUiProject(const TempUiProject&) = delete;
		TempUiProject& operator=(const TempUiProject&) = delete;

		const std::filesystem::path& Root() const { return m_Root; }
		std::filesystem::path Document() const { return m_Root / "ui" / "HUD.wui"; }
		std::filesystem::path PageADocument() const { return m_Root / "ui" / "PageA.wui"; }
		std::filesystem::path PageBDocument() const { return m_Root / "ui" / "PageB.wui"; }
		std::filesystem::path ModalCDocument() const { return m_Root / "ui" / "ModalC.wui"; }

		void Write(const std::string& text, int line)
		{
			WriteDocumentFile(Document(), text, line);
		}

		void WriteDocumentFile(const std::filesystem::path& path, const std::string& text, int line)
		{
			std::error_code error;
			const std::uintmax_t sizeBefore = std::filesystem::file_size(path, error);
			{
				std::ofstream file(path, std::ios::binary | std::ios::trunc);
				file << text;
			}
			const std::uintmax_t sizeAfter = std::filesystem::file_size(path, error);
			Check(!error && sizeAfter == text.size() && sizeAfter != sizeBefore,
				"hot-reload fixture write must change the file stamp (size)", line);
		}

	private:
		std::filesystem::path m_Root;
	};


	void DrawOneFrame(UiHost& host, Wui::WuiContext& ctx)
	{
		Wui::WuiInputState input;
		input.ViewportSize = glm::vec2 { kDesignW, kDesignH };
		ctx.BeginFrame(input);
		host.DrawFrame(ctx, input);
		ctx.EndFrame();
	}

	Wui::WuiInputState KeyInput(uint32_t key)
	{
		Wui::WuiInputState input;
		input.KeyDown.push_back(key);
		input.KeyPressed.push_back(key);
		return input;
	}

	Wui::WuiInputState WheelInput(glm::vec2 point, float delta)
	{
		Wui::WuiInputState input;
		input.MousePos = point;
		input.Wheel = delta;
		return input;
	}

	bool HasTextCommand(Wui::WuiContext& ctx, const std::string& text)
	{
		for (const Wui::WuiDrawCommand& command : ctx.Commands())
		{
			if (command.Text == text)
				return true;
		}
		return false;
	}

	std::string ScreenPropValue(const UiScreen& screen, std::string_view nodeId, std::string_view propName)
	{
		const UiNodeInstance* node = screen.Find(nodeId);
		if (node == nullptr || node->Source == nullptr)
			return "<no node>";
		const UiProp* prop = node->Source->FindProp(propName);
		return prop != nullptr ? prop->Value : std::string("<no prop>");
	}

	std::string PropValue(const UiHost& host, std::string_view nodeId, std::string_view propName)
	{
		return ScreenPropValue(host.Screen(), nodeId, propName);
	}

	std::string DescribeCommands(Wui::WuiContext& ctx)
	{
		std::string description;
		for (const Wui::WuiDrawCommand& command : ctx.MainCommands())
		{
			char buffer[96] = {};
			std::snprintf(buffer, sizeof(buffer), "%d [%.1f,%.1f,%.1f,%.1f] ",
				static_cast<int>(command.Kind), command.Rect.X, command.Rect.Y,
				command.Rect.W, command.Rect.H);
			description += buffer;
			description += command.Text;
			description += '\n';
		}
		return description;
	}

	int CommandIndex(Wui::WuiContext& ctx, const std::string& text)
	{
		const std::vector<Wui::WuiDrawCommand>& commands = ctx.Commands();
		for (std::size_t index = 0; index < commands.size(); ++index)
		{
			if (commands[index].Text == text)
				return static_cast<int>(index);
		}
		return -1;
	}

	void SetHostEnv(const char* name, const std::string& value)
	{
#if defined(_WIN32)
		_putenv_s(name, value.c_str());
#else
		if (value.empty())
			unsetenv(name);
		else
			setenv(name, value.c_str(), 1);
#endif
	}


	void TestDiskChangeReloads()
	{
		TempUiProject project(kDocAlpha);
		UiHost host;
		host.Initialize(project.Root(), true);
		CHECK(host.Enabled());
		CHECK_STR(host.LastReloadError(), "");
		CHECK(host.Screen().Count() == 4);
		CHECK_STR(PropValue(host, "label", "text"), "Alpha");

		Wui::WuiContext ctx;
		DrawOneFrame(host, ctx);

		project.Write(kDocBravo, __LINE__);
		host.PollDocumentChanges();

		CHECK_STR(host.LastReloadError(), "");
		CHECK(host.Screen().Count() == 5);
		CHECK(host.Screen().Find("extra") != nullptr);
		CHECK_STR(PropValue(host, "label", "text"), "Bravo-Charlie");

		DrawOneFrame(host, ctx);
		CHECK(HasTextCommand(ctx, "Bravo-Charlie"));
		CHECK(!HasTextCommand(ctx, "Alpha"));

		host.PollDocumentChanges();
		CHECK(host.Screen().Count() == 5);
		CHECK_STR(host.LastReloadError(), "");
		std::printf("  [ok] disk change -> reload (nodes 4 -> 5, text 'Alpha' -> 'Bravo-Charlie')\n");
	}


	void TestBadFileKeepsPreviousVersion()
	{
		TempUiProject project(kDocAlpha);
		UiHost host;
		host.Initialize(project.Root(), true);
		CHECK(host.Enabled());

		Wui::WuiContext ctx;
		DrawOneFrame(host, ctx);
		const std::size_t nodesBefore = host.Screen().Count();
		CHECK(nodesBefore == 4);

		project.Write(kDocMalformed, __LINE__);
		host.PollDocumentChanges();
		CHECK(!host.LastReloadError().empty());
		std::printf("  [ok] malformed reload error: %s\n", host.LastReloadError().c_str());
		CHECK(host.Enabled());
		CHECK(host.Screen().Count() == nodesBefore);
		CHECK_STR(PropValue(host, "label", "text"), "Alpha");

		const std::string malformedError = host.LastReloadError();
		host.PollDocumentChanges();
		CHECK_STR(host.LastReloadError(), malformedError);
		CHECK(host.Screen().Count() == nodesBefore);

		project.Write(kDocBadVersion, __LINE__);
		host.PollDocumentChanges();
		CHECK(!host.LastReloadError().empty());
		std::printf("  [ok] validation-gate reload error: %s\n", host.LastReloadError().c_str());
		CHECK(host.Screen().Count() == nodesBefore);
		CHECK_STR(PropValue(host, "label", "text"), "Alpha");
		CHECK(host.Screen().Find("label") != nullptr);

		project.Write(kDocBravo, __LINE__);
		host.PollDocumentChanges();
		CHECK_STR(host.LastReloadError(), "");
		CHECK(host.Screen().Count() == nodesBefore + 1);
		CHECK_STR(PropValue(host, "label", "text"), "Bravo-Charlie");
		std::printf("  [ok] bad file kept the previous version; good file reloads again\n");
	}


	void TestRuntimeStateMigratesById()
	{
		TempUiProject project(kDocAlpha);
		UiHost host;
		host.Initialize(project.Root(), true);
		CHECK(host.Enabled());

		Wui::WuiContext ctx;
		DrawOneFrame(host, ctx);

		host.RouteInput(KeyInput(World::Tab));
		CHECK_STR(host.InputRouter().FocusedId(), "action");

		host.RouteInput(WheelInput(glm::vec2 { 100.0f, 100.0f }, -1.0f));
		host.RouteInput(WheelInput(glm::vec2 { 100.0f, 100.0f }, -1.0f));
		const float scrolledBefore = host.Screen().ScrollOffset("root").y;
		CHECK(scrolledBefore > 0.0f);
		CHECK_NEAR(host.Screen().RectOf("label").Y, -scrolledBefore, 0.01f);

		project.Write(kDocBravo, __LINE__);
		host.PollDocumentChanges();
		CHECK_STR(host.LastReloadError(), "");
		CHECK(host.Screen().Count() == 5);
		CHECK_STR(PropValue(host, "label", "text"), "Bravo-Charlie");

		CHECK_NEAR(host.Screen().ScrollOffset("root").y, scrolledBefore, 0.01f);
		CHECK_NEAR(host.Screen().RectOf("label").Y, -scrolledBefore, 0.01f);
		CHECK_STR(host.InputRouter().FocusedId(), "action");

		DrawOneFrame(host, ctx);
		CHECK_NEAR(host.Screen().ScrollOffset("root").y, scrolledBefore, 0.01f);
		CHECK_NEAR(host.Screen().RectOf("label").Y, -scrolledBefore, 0.01f);
		CHECK_STR(host.InputRouter().FocusedId(), "action");
		std::printf("  [ok] reload kept scroll offset %.1f and focus 'action' by stable Id\n",
			static_cast<double>(scrolledBefore));
	}


	void TestDisabledHostIsInert()
	{
		std::error_code error;
		const std::filesystem::path emptyRoot = std::filesystem::temp_directory_path(error) /
			("we-ui-hotreload-empty-" + std::to_string(static_cast<unsigned long long>(
				std::chrono::steady_clock::now().time_since_epoch().count())));
		std::filesystem::create_directories(emptyRoot, error);

		UiHost host;
		host.Initialize(emptyRoot);
		CHECK(!host.Enabled());
		CHECK(host.DocumentPath().empty());
		host.PollDocumentChanges();

		std::string reloadError;
		CHECK(!host.Reload(&reloadError));
		CHECK(!reloadError.empty());
		std::printf("  [ok] disabled host: Reload() -> false ('%s')\n", reloadError.c_str());

		std::filesystem::remove_all(emptyRoot, error);
	}


	void TestPageStackDrawingNavigationAndReload()
	{
		TempUiProject project(kDocAlpha);
		const std::filesystem::path pageA = project.PageADocument();
		const std::filesystem::path pageB = project.PageBDocument();
		const std::filesystem::path modalC = project.ModalCDocument();
		project.WriteDocumentFile(pageA, kDocPageA, __LINE__);
		project.WriteDocumentFile(pageB, kDocPageB, __LINE__);
		project.WriteDocumentFile(modalC, kDocModalC, __LINE__);

		SetHostEnv("WLD_UI_PAGE", pageA.string() + ";" + pageB.string());
		SetHostEnv("WLD_UI_MODAL", modalC.string());

		UiHost host;
		host.Initialize(project.Root(), true);
		CHECK(host.Enabled());
		CHECK(host.Navigator().Count() == 2);
		CHECK(host.Navigator().ModalCount() == 1);
		CHECK_STR(host.Navigator().Stack()[0].Name, "PageA");
		CHECK_STR(host.Navigator().Stack()[1].Name, "PageB");
		CHECK_STR(host.Navigator().Top()->Name, "PageB");

		Wui::WuiContext ctx;
		DrawOneFrame(host, ctx);
		CHECK(HasTextCommand(ctx, "PageABody"));
		CHECK(HasTextCommand(ctx, "PageBBody"));
		CHECK(HasTextCommand(ctx, "ModalCBody"));
		CHECK(!HasTextCommand(ctx, "Alpha"));
		CHECK(CommandIndex(ctx, "PageBBody") > CommandIndex(ctx, "PageABody"));
		CHECK(CommandIndex(ctx, "ModalCBody") > CommandIndex(ctx, "PageBBody"));

		const UI::UiScreen* topScreenBefore = host.Navigator().Top()->Screen;
		const uint64_t pageBefore = host.Navigator().Top()->Instance;
		const uint64_t modalBefore = host.Navigator().TopModal()->Instance;
		std::vector<std::string> callbacks;
		const auto record = [&](const UiPage& page) { callbacks.push_back(page.Name); };
		host.Navigator().SetPageCallbacks({ record, record, record, record });
		CHECK_STR(ScreenPropValue(*topScreenBefore, "page_label", "text"), "PageBBody");
		project.WriteDocumentFile(pageB, kDocPageBReloaded, __LINE__);
		host.PollDocumentChanges();
		CHECK_STR(host.LastReloadError(), "");
		CHECK(host.Navigator().Count() == 2);
		CHECK(host.Navigator().ModalCount() == 1);
		CHECK_STR(host.Navigator().Stack()[0].Name, "PageA");
		CHECK_STR(host.Navigator().Top()->Name, "PageB");
		CHECK(host.Navigator().Top()->Screen == topScreenBefore);
		CHECK(callbacks.empty());
		CHECK(host.Navigator().Top()->Instance == pageBefore);
		CHECK(host.Navigator().TopModal()->Instance == modalBefore);
		CHECK(host.FindPage(pageBefore) == topScreenBefore);
		CHECK_STR(ScreenPropValue(*host.Navigator().Top()->Screen, "page_label", "text"), "PageBReloaded");
		DrawOneFrame(host, ctx);
		CHECK(HasTextCommand(ctx, "PageBReloaded"));
		CHECK(!HasTextCommand(ctx, "PageBBody"));

		Gameplay::EventBus events;
		std::size_t received = 0;
		events.Subscribe<UiCommandEvent>([&received](const UiCommandEvent&) { ++received; });
		UiCommandQueue close;
		close.Push(UiInputCommand { "page_close", "Click", "ui.close", std::string() });
		CHECK(UiCommandRouter::Dispatch(close, events, &host.Navigator()).Navigations == 1);
		CHECK(host.Navigator().ModalCount() == 0);
		CHECK(host.Navigator().Count() == 2);
		CHECK(host.FindPage(modalBefore) == nullptr);
		CHECK(UiCommandRouter::Dispatch(close, events, &host.Navigator()).Navigations == 1);
		CHECK(host.Navigator().Count() == 1);
		CHECK_STR(host.Navigator().Top()->Name, "PageA");
		CHECK(!host.FindPage(pageBefore));
		CHECK(callbacks.size() == 3);
		CHECK_STR(callbacks[0], "ModalC");
		CHECK_STR(callbacks[1], "PageB");
		CHECK_STR(callbacks[2], "PageA");
		host.Navigator().SetPageCallbacks({});
		CHECK(events.DispatchPending() == 0);
		CHECK(received == 0);

		SetHostEnv("WLD_UI_PAGE", "");
		SetHostEnv("WLD_UI_MODAL", "");
		{
			UiHost single;
			single.Initialize(project.Root(), true);
			CHECK(single.Enabled());
			CHECK(single.Navigator().Empty());
			CHECK(single.Navigator().Count() == 0);
			CHECK(single.Navigator().ModalCount() == 0);

			Wui::WuiContext singleContext;
			DrawOneFrame(single, singleContext);
			const std::string before = DescribeCommands(singleContext);

			project.Write(std::string(kDocAlpha) + "\n# M39: reload no-op probe\n", __LINE__);
			single.PollDocumentChanges();
			CHECK_STR(single.LastReloadError(), "");
			CHECK(single.Navigator().Empty());
			CHECK(single.Navigator().Count() == 0);
			CHECK(single.Navigator().ModalCount() == 0);

			DrawOneFrame(single, singleContext);
			CHECK_STR(DescribeCommands(singleContext), before);
			std::printf("  [ok] single screen: reload kept the stack empty and the frame byte-identical\n");
		}

		std::printf("  [ok] page stack: 2 pages + 1 modal drawn by layer, ui.close closed the modal then popped, "
			"reload kept depth/top and re-read the page document\n");
	}

	void TestRepeatedRuntimePageOpens()
	{
		namespace fs = std::filesystem;
		const auto read = [](const fs::path& path) {
			std::ifstream file(path, std::ios::binary);
			CHECK(file.good());
			return std::string(std::istreambuf_iterator<char>(file), {});
		};
		const auto replace = [](std::string source, const std::string& before, const std::string& after) {
			const auto at = source.find(before);
			CHECK(at != std::string::npos);
			source.replace(at, before.size(), after);
			return source;
		};
		const auto rewrite = [&](const fs::path& path, const std::string& bytes) {
			const auto stamp = fs::last_write_time(path);
			CHECK(fs::file_size(path) == bytes.size());
			{
				std::ofstream file(path, std::ios::binary | std::ios::trunc);
				file.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
				file.close();
				CHECK(file.good());
			}
			fs::last_write_time(path, stamp);
			CHECK(fs::last_write_time(path) == stamp && read(path) == bytes);
		};
		const auto page = [&](const char* name) {
			return replace(read(fs::path("templates/project-example/assets/ui") / name),
				"Theme: Ember", "Theme: ui/Ember.wuitheme");
		};
		const auto hud = page("hud.wui"), bag = page("inventory.wui");
		const auto ember = read("Engine/content/ui/themes/Ember.wuitheme");
		TempUiProject project(hud);
		const auto theme = project.Root() / "ui/Ember.wuitheme";
		project.WriteDocumentFile(theme, ember, __LINE__);
		project.WriteDocumentFile(project.PageADocument(), bag, __LINE__);
		struct ResetAssets
		{
			fs::path Previous = Paths::AssetRoot();
			~ResetAssets() { Paths::SetAssetRootOverride(Previous); }
		} reset;
		Paths::SetAssetRootOverride(project.Root());
		UiHost host;
		host.InitializeForLevels(project.Root());
		Wui::WuiContext ctx;
		CHECK(host.OpenDocument(project.Document()));
		const auto& screen = host.Screen();
		const auto first = host.PageInstance(screen);
		CHECK(first && screen.ThemeDiagnostic().empty());
		const auto original = screen.GameTheme();
		const auto label = PropValue(host, "attack_button", "label");
		const auto shadow = PropValue(host, "attack_button", "shadowSize");
		host.SetProperty("attack_button", "label", "Only on this instance");
		DrawOneFrame(host, ctx);
		CHECK_STR(PropValue(host, "attack_button", "label"), "Only on this instance");
		for (int round = 0; round < 3; ++round)
		{
			const auto previous = host.PageInstance(screen);
			CHECK(host.OpenDocument(project.PageADocument()) && screen.Document().Screen == "Inventory");
			CHECK(!host.FindPage(previous) && screen.Find("slot_1"));
			DrawOneFrame(host, ctx);
			CHECK(host.OpenDocument(project.Document()) && screen.Document().Screen == "HUD");
			CHECK(host.PageInstance(screen) != previous && host.PropertyOverrides().Empty());
			CHECK_STR(PropValue(host, "attack_button", "label"), label);
			DrawOneFrame(host, ctx);
		}

		// Explicit opens must observe the bytes even when file watchers would
		// see no change. A failed replacement keeps the last live instance.
		const auto changed = replace(hud, "|Strike", "|Shield");
		rewrite(project.Document(), changed);
		CHECK(host.OpenDocument(project.Document()));
		CHECK_STR(PropValue(host, "attack_button", "label"), replace(label, "|Strike", "|Shield"));
		const auto live = host.PageInstance(screen);
		for (const auto& bad : { replace(hud, "FormatVersion: 2", "FormatVersion: 9"),
			replace(hud, "Type: Button", "Type: Absent") })
		{
			rewrite(project.Document(), bad);
			CHECK(!host.OpenDocument(project.Document()) && !host.OpenDocument(project.Document()));
			CHECK(host.PageInstance(screen) == live);
			CHECK_STR(PropValue(host, "attack_button", "label"), replace(label, "|Strike", "|Shield"));
		}
		rewrite(project.Document(), hud);
		CHECK(host.OpenDocument(project.Document()) && host.PageInstance(screen) != live);
		CHECK_STR(PropValue(host, "attack_button", "label"), label);
		UiDocument independent, authored;
		CHECK(UiDocumentIO::LoadFile(project.Document(), independent) && UiDocumentIO::Parse(hud, authored));
		CHECK(UiDocumentsEquivalent(independent, authored));
		CHECK(!independent.FindNode("attack_button")->FindProp("shadowSize"));

		auto changedTheme = replace(ember, "Button: \"#683628FF\"", "Button: \"#884830FF\"");
		changedTheme = replace(changedTheme, "shadowSize: 5", "shadowSize: 8");
		rewrite(theme, changedTheme);
		CHECK(host.OpenDocument(project.Document()) && screen.ThemeDiagnostic().empty());
		CHECK_NEAR(screen.GameTheme().ButtonBg.R, original.ButtonHover.R, 0.0001f);
		CHECK_STR(PropValue(host, "attack_button", "shadowSize"), "8");
		rewrite(theme, replace(ember, "FormatVersion: 1", "FormatVersion: 9"));
		CHECK(host.OpenDocument(project.Document()) && !screen.ThemeDiagnostic().empty());
		CHECK_STR(PropValue(host, "attack_button", "shadowSize"), "<no prop>");
		rewrite(theme, ember);
		CHECK(host.OpenDocument(project.Document()) && screen.ThemeDiagnostic().empty());
		CHECK_NEAR(screen.GameTheme().ButtonBg.R, original.ButtonBg.R, 0.0001f);
		CHECK_STR(PropValue(host, "attack_button", "shadowSize"), shadow);
		const auto restored = host.PageInstance(screen);
		CHECK(fs::remove(project.Document()));
		CHECK(!host.OpenDocument(project.Document()) && host.PageInstance(screen) == restored);
		host.Shutdown();
	}

	void TestSimulationDraftAndCapture()
	{
		const auto assets = std::filesystem::absolute("templates/project-example/assets");
		UiDocument draft;
		CHECK(UiDocumentIO::LoadFile(assets / "ui/showcase_actions.wui", draft));
		auto& button = draft.Nodes.front();
		const auto key = button.NodeKey;
		const auto name = button.Id;
		TempUiProject project(UiDocumentIO::Serialize(draft));
		UiHost game, simulation;
		game.InitializeForLevels(project.Root());
		std::string error;
		const auto projectDefault = ResolveUiEntry("ui/HUD.wui", "");
		CHECK(projectDefault.Origin == UiEntryOrigin::Project);
		CHECK(game.ActivateLevel(projectDefault, &error));
		const auto gameId = game.PageInstance(game.Screen());
		CHECK(gameId);
		CHECK(!game.ActivateLevel(ResolveUiEntry("ui/HUD.wui", "missing/HUD.wui"), &error));
		CHECK(!error.empty() && game.PageInstance(game.Screen()) == gameId);
		CHECK(game.SetPageProperty(gameId, key, "label", "Open in Play"));
		CHECK(game.SetPageProperty(gameId, key, "gameState", "not for display"));
		UiPresentationSnapshot snapshot;
		CHECK(!game.CapturePresentation(gameId, snapshot, &error));
		Wui::WuiContext ctx;
		DrawOneFrame(game, ctx);
		CHECK(game.CapturePresentation(0, snapshot, &error));
		CHECK(snapshot.Fields.size() == 1 && snapshot.Fields.front().Property == "label");

		bool available = true;
		for (auto& prop : button.Props)
			if (prop.Name == "label") prop.Value = "Unsaved draft";
		simulation.InitializeSimulation(project.Root(), [&](const auto& path, UiDocument& out, std::string& why) {
			if (available && path == "ui/inventory.wui")
				return UiDocumentIO::LoadFile(assets / path, out, &why);
			if (!available || path != "ui/HUD.wui")
			{
				why = "draft unavailable";
				return false;
			}
			out = draft;
			return true;
		});
		CHECK(UiHost::GetActive() == &game);
		CHECK(simulation.OpenDocument("ui/HUD.wui"));
		const auto simId = simulation.PageInstance(simulation.Screen());
		CHECK(simId && simId != gameId);
		CHECK_STR(simulation.GetProperty(name, "label"), "Unsaved draft");
		CHECK(simulation.ApplyPresentation(snapshot, &error));
		CHECK_STR(simulation.GetProperty(name, "label"), "Open in Play");
		auto wrong = snapshot;
		wrong.Fields.front().NodeType = "TextField";
		CHECK(!simulation.ApplyPresentation(wrong, &error));
		wrong = snapshot;
		wrong.ContentRoot = assets;
		CHECK(!simulation.ApplyPresentation(wrong, &error));
		CHECK_STR(simulation.GetProperty(name, "label"), "Open in Play");
		simulation.ClearPresentation();
		CHECK_STR(simulation.GetProperty(name, "label"), "Unsaved draft");
		CHECK_STR(game.GetProperty(name, "label"), "Open in Play");
		available = false;
		CHECK(!simulation.OpenDocument("ui/HUD.wui"));
		CHECK_STR(simulation.LastReloadError(), "draft unavailable");
		CHECK(!simulation.OpenDraft(draft, assets / "ui/hud.wui", &error));
		CHECK(!simulation.OpenDraft(draft, "../ui/HUD.wui", &error));
		CHECK(simulation.PageInstance(simulation.Screen()) == simId);
		CHECK(!simulation.Reload());
		simulation.PollDocumentChanges();
		CHECK_STR(simulation.GetProperty(name, "label"), "Unsaved draft");

		simulation.SetOrigin({ 12, 28 });
		simulation.SetSurface({ draft.Design.Resolution, 1 });
		DrawOneFrame(simulation, ctx);
		const auto center = [&] {
			const auto& screen = simulation.Screen();
			const auto rect = screen.Viewport().DesignRectToPhysical(screen.RectOf(name));
			return glm::vec2 { rect.X + rect.W * 0.5f, rect.Y + rect.H * 0.5f };
		};
		Wui::WuiInputState press, release;
		press.MousePos = release.MousePos = center();
		press.MouseDown[0] = press.MouseClicked[0] = true;
		release.MouseReleased[0] = true;
		CHECK(simulation.RouteInput(press));
		CHECK(simulation.InputRouter().HasCapture());
		CHECK(simulation.SetPageProperty(simId, key, "label", "Selection kept"));
		button.Anchor.Offset.y += button.Anchor.Size.y * 2;
		CHECK(simulation.RefreshSimulation(draft, &error));
		DrawOneFrame(simulation, ctx);
		CHECK_STR(simulation.GetProperty(name, "label"), "Selection kept");
		CHECK(simulation.PageInstance(simulation.Screen()) == simId && center() != press.MousePos);
		CHECK(simulation.InputRouter().FocusedId() == name);
		simulation.RouteInput(release);
		CHECK(simulation.Commands().Empty());
		const auto painted = center();
		auto mixed = draft;
		mixed.Nodes.front().Anchor.Offset.y += button.Anchor.Size.y;
		mixed.Nodes.front().On.front().Command = "game.quit";
		CHECK(!simulation.RefreshSimulation(mixed, &error));
		CHECK(!error.empty());
		mixed.Nodes.front().Type = "UnknownControl";
		CHECK(!simulation.RefreshSimulation(mixed, &error));
		CHECK(center() == painted && simulation.PageInstance(simulation.Screen()) == simId);

		press.MousePos = release.MousePos = painted;
		CHECK(simulation.RouteInput(press) && simulation.RouteInput(release));
		CHECK(simulation.Commands().Size() == 1);
		CHECK_STR(simulation.Commands().Commands().front().Command, button.On.front().Command);
		auto commands = simulation.Commands();
		commands.Push({ "close", "Click", "ui.close", {} });
		Gameplay::EventBus events;
		CHECK(UiCommandRouter::Dispatch(commands, events, &game.Navigator()).Dispatched == 0);
		CHECK(events.GetPendingCount() == 0 && game.PageInstance(game.Screen()) == gameId);
		CHECK(simulation.RouteInput(press));
		simulation.SetSimulationWindow("floating-simulation");
		CHECK(!simulation.InputRouter().HasCapture() && simulation.WindowKey() == "floating-simulation");
		CHECK(game.WindowKey() == "main");
		available = true;
		CHECK(simulation.HandleLocalCommand("ui.open:ui/inventory.wui", &error) && error.empty());
		CHECK(simulation.Screen().Document().DocumentKey != draft.DocumentKey);
		const auto bagId = simulation.PageInstance(simulation.Screen());
		CHECK(simulation.HandleLocalCommand("ui.open:../HUD.wui", &error) && !error.empty());
		CHECK(simulation.PageInstance(simulation.Screen()) == bagId);
		CHECK(simulation.HandleLocalCommand("ui.back", &error) && error.empty());
		CHECK_STR(simulation.GetProperty(name, "label"), "Selection kept");
		CHECK(simulation.PageInstance(simulation.Screen()) != simId);
		CHECK(!simulation.HandleLocalCommand("duel.heal", &error));
		CHECK(simulation.HandleLocalCommand("ui.close", &error) && error.empty() && !simulation.Enabled());
		simulation.Shutdown();
		CHECK(UiHost::GetActive() == &game && game.Enabled());
		CHECK(game.ActivateLevel(ResolveUiEntry("ui/HUD.wui", "script"), &error));
		CHECK(!game.Enabled());
		game.Shutdown();

		Wui::WuiInputState input;
		for (const auto kind : { Wui::WuiEventKind::PointerDown, Wui::WuiEventKind::KeyDown,
			Wui::WuiEventKind::Text, Wui::WuiEventKind::Wheel, Wui::WuiEventKind::PointerUp })
		{
			Wui::WuiInputEvent event;
			event.Kind = kind;
			input.Events.push_back(event);
		}
		auto keyboard = input;
		UiPlatformInputSampler::SuppressPointer(keyboard);
		CHECK(keyboard.Events.size() == 2 && keyboard.Events.front().Kind == Wui::WuiEventKind::KeyDown);
		UiPlatformInputSampler::SuppressKeyboard(input);
		CHECK(input.Events.size() == 3 && input.Events.back().Kind == Wui::WuiEventKind::PointerUp);
	}

	void TestShowcaseStableReloadAndTextFocus()
	{
		UiDocument document;
		CHECK(UiDocumentIO::LoadFile(std::filesystem::absolute(
			"templates/project-example/assets/ui/showcase_actions.wui"), document));
		CHECK(document.FormatVersion == kUiDocumentIdentityVersion && !document.Nodes.empty());
		auto& control = document.Nodes.front();
		CHECK_STR(control.Id, "showcase_activate");
		const std::string key = control.NodeKey;
		TempUiProject project(UiDocumentIO::Serialize(document));
		UiHost host;
		host.Initialize(project.Root(), true);
		CHECK(host.Enabled());
		Wui::WuiContext ctx;
		DrawOneFrame(host, ctx);
		const uint64_t instance = host.PageInstance(host.Screen());
		const auto& screen = host.Screen();
		const auto center = [&] {
			const auto box = screen.Viewport().DesignRectToPhysical(screen.RectOf(control.Id));
			CHECK(box.W > 0 && box.H > 0);
			return glm::vec2 { box.X + box.W * 0.5f, box.Y + box.H * 0.5f };
		};
		Wui::WuiInputState press;
		press.MousePos = center();
		press.MouseClicked[0] = press.MouseDown[0] = true;
		CHECK(host.RouteInput(press));
		CHECK(host.InputRouter().HasCapture() && host.Commands().Empty());
		CHECK(host.SetPageProperty(instance, key, "label", "Opening..."));
		control.Id = "renamed_showcase_switch";
		control.Anchor.Offset.y += control.Anchor.Size.y * 2.0f;
		project.Write(UiDocumentIO::Serialize(document) + "\n# rename and move\n", __LINE__);
		host.PollDocumentChanges();
		CHECK(host.LastReloadError().empty() && host.PageInstance(screen) == instance);
		CHECK(!host.InputRouter().HasCapture());
		CHECK_STR(host.InputRouter().FocusedId(), control.Id);
		CHECK_STR(host.GetProperty(control.Id, "label"), "Opening...");
		DrawOneFrame(host, ctx);
		Wui::WuiInputState release;
		release.MouseReleased[0] = true;
		release.MousePos = center();
		CHECK(release.MousePos != press.MousePos);
		host.RouteInput(release);
		CHECK(host.Commands().Empty());
		CHECK(!host.RouteInput(press));
		CHECK(host.Commands().Empty());
		press.MousePos = release.MousePos;
		CHECK(host.RouteInput(press));
		CHECK(host.RouteInput(release) && host.Commands().Size() == 1);
		CHECK_STR(host.Commands().Commands().front().NodeKey, key);

		// Same alias and same key, incompatible widget type. Neither the button
		// override nor its pending action may be applied to an editor.
		control.Type = "TextField";
		control.Props = { { "value", "" } };
		control.On = { { "Commit", "ShowcaseName" } };
		project.Write(UiDocumentIO::Serialize(document) + "\n# change type\n", __LINE__);
		host.PollDocumentChanges();
		CHECK(host.LastReloadError().empty());
		CHECK(host.InputRouter().FocusedId().empty() && host.Commands().Empty());
		CHECK(host.GetProperty(control.Id, "label").empty());
		DrawOneFrame(host, ctx);
		press.MousePos = center();
		CHECK(host.RouteInput(press));
		CHECK(host.InputRouter().IsEditing() && Wui::WuiTextFocus::Get().Active());
		DrawOneFrame(host, ctx);
		CHECK(ctx.IsTextInputActive() && Wui::WuiTextFocus::Get().Active());
		auto type = KeyInput(World::KP1);
		type.TextInput = { 0x95f8, 0x95e8 };
		host.RouteInput(type);
		CHECK(host.BlocksGameplayKey(World::KP1) && host.BlocksGameplayKey(World::Delete));
		CHECK(host.BlocksGameplayKey(World::W));
		CHECK_STR(host.InputRouter().EditingText(), "\xE9\x97\xB8\xE9\x97\xA8");
		host.FilterUnderlyingInput(type);
		CHECK(type.KeyPressed.empty() && type.TextInput.empty() && type.KeyDown.empty());
		DrawOneFrame(host, ctx);
		CHECK(ctx.IsTextInputActive());
		host.RouteInput(KeyInput(World::Enter));
		CHECK(!host.InputRouter().IsEditing() && host.Commands().Size() == 1);
		CHECK_STR(host.Commands().Commands().front().Value, "\xE9\x97\xB8\xE9\x97\xA8");
		DrawOneFrame(host, ctx);
		CHECK(!ctx.IsTextInputActive() && !Wui::WuiTextFocus::Get().Active());

		control.NodeKey = NewUiKey();
		project.Write(UiDocumentIO::Serialize(document) + "\n# different key, same alias and type\n", __LINE__);
		host.PollDocumentChanges();
		CHECK(host.LastReloadError().empty() && host.InputRouter().FocusedId().empty());
		CHECK(!host.SetPageProperty(instance, key, "value", "wrong instance"));
		document.DocumentKey = NewUiKey();
		project.Write(UiDocumentIO::Serialize(document) + "\n# replace document\n", __LINE__);
		host.PollDocumentChanges();
		CHECK(host.LastReloadError().empty() && host.PageInstance(screen) != instance);
		CHECK(!host.FindPage(instance));
		host.Shutdown();
	}
}

int main()
{
#if defined(_WIN32)
	_putenv_s("WLD_UI_DOC", "");
	_putenv_s("WLD_UI_PAGE", "");
	_putenv_s("WLD_UI_MODAL", "");
#endif

	try
	{
		TestDiskChangeReloads();
		TestBadFileKeepsPreviousVersion();
		TestRuntimeStateMigratesById();
		TestDisabledHostIsInert();
		TestPageStackDrawingNavigationAndReload();
		TestShowcaseStableReloadAndTextFocus();
		TestRepeatedRuntimePageOpens();
		TestSimulationDraftAndCapture();
	}
	catch (const std::exception& e)
	{
		std::fprintf(stderr, "World.UiHotReload FAILED: %s\n", e.what());
		return 1;
	}
	std::printf("World.UiHotReload OK\n");
	return 0;
}
