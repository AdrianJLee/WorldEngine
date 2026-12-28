#include "World/Asset/ProjectManifest.h"
#include "World/Asset/RolePackaging.h"
#include "World/Asset/ScriptArtifact.h"
#include "World/Core/Log.h"
#include "World/Core/WorldContext.h"
#include "World/Core/Vfs/DirectoryProvider.h"
#include "World/Core/Vfs/Crc32.h"
#include "World/Core/Vfs/PackageProvider.h"
#include "World/Renderer/ShaderUtils.h"
#include "World/UI/UiBehavior.h"
#include "World/UI/UiComponents.h"
#include "World/UI/UiDependencies.h"
#include "World/UI/UiEffectStack.h"
#include "World/UI/UiLuauDocument.h"
#include "World/UI/UiThemePackages.h"

#include <yaml-cpp/yaml.h>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <sstream>

namespace
{
	using namespace World;
	using namespace World::UI;
	namespace fs = std::filesystem;
	using Names = std::set<std::string>;
	const fs::path Fixture = fs::absolute("templates/project-example");
	constexpr auto LevelPath = "scenes/InputAndUiShowcase.wlevel";
	constexpr auto Page = "screens/duel.wui";
	constexpr auto LevelPage = "screens/level.ui.luau";
	constexpr auto Component = "parts/health.ui.luau";
	constexpr auto Module = "scripts/ui/Inventory.luau";
	constexpr auto Overlay = "art/overlay.wtex";
	constexpr auto Shared = "art/shared.wtex";
	constexpr auto Inventory = "screens/inventory.wui";
	constexpr auto Extra = "screens/dynamic.WUI";
	constexpr auto OverlayPage = "screens/target.wui";
	constexpr auto CustomPackage = "catalog/events.wuipackage";
	constexpr auto CustomSource = "catalog/style.wuitheme";
#define CHECK(condition) do { if (!(condition)) throw std::runtime_error(std::to_string(__LINE__) + " " #condition); } while (0)

	std::string Read(const fs::path& file)
	{
		std::ifstream stream(file, std::ios::binary);
		CHECK(stream);
		return { std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>() };
	}

	void Write(const fs::path& file, const std::string& text)
	{
		fs::create_directories(file.parent_path());
		std::ofstream stream(file, std::ios::binary | std::ios::trunc);
		stream << text;
		stream.close();
		CHECK(stream && Read(file) == text);
	}

	UiNode& Node(UiDocument& doc, const std::string& id)
	{
		UiNode* found = nullptr;
		doc.ForEachNode([&](UiNode& node, const std::string&) { if (node.Id == id) found = &node; });
		CHECK(found);
		return *found;
	}

	struct Project
	{
		fs::path Root = fs::temp_directory_path() / ("ui-deployment-" + NewUiKey());
		fs::path Source = Root / "project/assets";
		std::string Theme, Lock, CustomTheme, CustomLock, PreviousTheme;
		Project()
		{
			CHECK(fs::create_directory(Root));
			const auto assets = Fixture / "assets";
			std::string error;
			Asset::ProjectManifest manifest;
			CHECK(Asset::ProjectManifest::Load(Fixture / "project.we.yaml", &manifest, &error));
			manifest.StartScene = LevelPath;
			manifest.UiEntry = Page;
			fs::create_directories(Source);
			CHECK(Asset::ProjectManifest::Save(Source.parent_path() / "project.we.yaml", manifest, &error));
			auto level = YAML::Load(Read(assets / LevelPath));
			level["World"]["ui_entry"] = LevelPage;
			level["World"]["gravity"] = manifest.Physics.Gravity;
			Write(Source / LevelPath, YAML::Dump(level));
			const auto entities = fs::path("levels/InputAndUiShowcase/entities");
			fs::create_directories(Source / entities);
			for (const auto& entry : fs::directory_iterator(assets / entities))
				if (entry.path().extension() == ".entity") fs::copy_file(entry.path(), Source / entities / entry.path().filename());
			Write(Source / LevelPage, Read(assets / "ui/showcase_actions.ui.luau"));
			Write(Source / Module, Read("tests/fixtures/content/ui/InventoryBehavior.luau"));
			Write(Source / Overlay, Read(assets / "textures/cloth/garnet_border.wtex"));
			Write(Source / Shared, Read(assets / "textures/cloth/linen_border.wtex"));
			Write(Source / "scripts/lib/SharedArt.luau", "return {border = \"art/shared.wtex\"}\n");
			Write(Source / "scripts/ui/Unused.luau", "return {}\n");
			Write(Source / "screens/unused.wui", Read(assets / "ui/showcase_actions.wui"));
			Write(Source / "ui/theme.keep.yaml", "FormatVersion: 1\nKeep: []\nDynamic: [screens/dynamic.WUI]\n");
			if (!InstallUiThemePackage("Orbit", Source, Theme, error)) throw std::runtime_error(error);
			Lock = (fs::u8path(Theme).parent_path() / "theme.lock.yaml").generic_u8string();
			// A project manifest can use an authored theme plus checked engine
			// artwork. Only the referenced installed version belongs in the cook.
			auto spec = YAML::Load(Read("Engine/content/ui/themes/Plain.wuipackage"));
			const auto sourceTheme = spec["Theme"].as<std::string>();
			Write(Source / CustomSource, Read("Engine/content/ui/themes/Plain.wuitheme"));
			spec["Name"] = "Festival";
			spec["Source"] = CustomPackage;
			spec["Theme"] = CustomSource;
			spec["Files"][CustomSource] = spec["Files"][sourceTheme].as<std::string>();
			CHECK(spec["Files"].remove(sourceTheme));
			Write(Source / CustomPackage, YAML::Dump(spec));
			if (!InstallUiThemePackage(CustomPackage, Source, PreviousTheme, error)) throw std::runtime_error(error);
			spec["Version"] = "2.0.0";
			Write(Source / CustomPackage, YAML::Dump(spec));
			UiDocument overlay;
			CHECK(UiDocumentIO::LoadFile(assets / "ui/world_hud.wui", overlay));
			if (!InstallUiThemePackage(CustomPackage, Source, CustomTheme, error, &overlay)) throw std::runtime_error(error);
			CustomLock = (fs::u8path(CustomTheme).parent_path() / "theme.lock.yaml").generic_u8string();
			overlay.Theme = CustomTheme;
			Write(Source / OverlayPage, UiDocumentIO::Serialize(overlay));
			UiDocument extra, page, definition, inventory;
			CHECK(UiDocumentIO::LoadFile(assets / "ui/main_menu.wui", extra));
			extra.Theme = Theme;
			Write(Source / Extra, UiDocumentIO::Serialize(extra));
			CHECK(UiDocumentIO::LoadFile(assets / "ui/inventory.wui", inventory));
			Node(inventory, "drop_button").On = {{"Click", "ui.open:" + std::string(Page)}};
			Write(Source / Inventory, UiDocumentIO::Serialize(inventory));
			CHECK(UiDocumentIO::LoadFile(assets / "ui/hud.wui", page));
			Node(page, "world_button").On = {{"Click", "ui.open:" + std::string(OverlayPage)}};
			auto& button = Node(page, "heal_button");
			CHECK(MakeUiComponentDefinition(page, button, definition, &error));
			auto& root = definition.Nodes.front();
			root.Props.push_back({"uiScript", Module});
			root.On = {{"Click", EncodeUiSteps({{"call", "selectItem"}, {"open", Inventory}})}};
			auto texture = MakeUiEffect(UiEffectKind::Texture);
			texture.Enabled = true;
			texture.Texture = Overlay;
			auto shared = MakeUiEffect(UiEffectKind::Texture);
			shared.Enabled = true;
			shared.Texture = Shared;
			CHECK(WriteUiEffects(root, {texture, MakeUiEffect(UiEffectKind::Custom), shared}, &error));
			Write(Source / Component, UiLuauDocument::Serialize(definition));
			CHECK(MakeUiComponentInstance(definition, Component, button, &error));
			button.Id = "heal_button";
			Write(Source / Page, UiDocumentIO::Serialize(page));
		}
		~Project() { std::error_code ec; fs::remove_all(Root, ec); }

		Names Files() const
		{
			Names paths;
			for (const auto& e : fs::recursive_directory_iterator(Source))
				if (e.is_regular_file()) paths.insert(e.path().lexically_relative(Source).generic_u8string());
			return paths;
		}
	};

	std::string ReadPackage(const Vfs::PackageProvider& archive, const std::string& logical)
	{
		std::error_code ec;
		std::vector<uint8_t> bytes;
		if (!archive.Open(logical, bytes, ec)) throw std::runtime_error("Missing from package: " + logical);
		return {bytes.begin(), bytes.end()};
	}

	void CheckNetworkSources(const fs::path& output, const std::string& role,
		const std::shared_ptr<Vfs::PackageProvider>& archive)
	{
		const auto game = Read(fs::u8path(WLD_UI_DEPLOYMENT_GAME));
		Write(output / "bin/Game.dll", game);
		Write(output / "bin/Game.crc32", std::to_string(Vfs::Crc32::Compute(game.data(), game.size())) + "\n");
		WorldContext context;
		context.Vfs().Mount("pak:network.wpak", archive, 10);
		std::string error;
		if (!Asset::ValidateNetworkRole(context, output, role.c_str(), &error)) throw std::runtime_error(error);
		if (role != "client") return;
		const auto loose = output / "overlay";
		Write(loose / Component, ReadPackage(*archive, Component));
		const auto mount = context.Vfs().Mount("dir:overlay", std::make_shared<Vfs::DirectoryProvider>(loose), 100);
		CHECK(!Asset::ValidateNetworkRole(context, output, role.c_str(), &error) && error.find(Component) != std::string::npos);
		CHECK(context.Vfs().Unmount(mount));

		// Derive two independent real archives from the role cook. The first
		// omits an indexed component. The second restores it and omits only
		// the optional new index, as an older publisher would.
		const auto root = output.parent_path() / "compatibility";
		const auto files = root / "archive-input";
		fs::create_directories(root);
		for (const auto* path : {"assets", "bin"})
			fs::copy(output / path, root / path, fs::copy_options::recursive);
		for (const auto* path : {"project.we.yaml", "network.role"}) fs::copy_file(output / path, root / path);
		for (const auto* key : {"network.role", "network/levels.index", "network/protocol.index", "scripts/network.index", "network/ui.index"})
			Write(files / key, ReadPackage(*archive, key));
		for (const auto* key : {"scripts/network.index", "network/ui.index"})
		{
			std::istringstream lines(ReadPackage(*archive, key));
			std::string path;
			if (std::string_view(key) == "network/ui.index") { std::getline(lines, path); std::getline(lines, path); }
			while (std::getline(lines, path))
				if (path != Component) Write(files / fs::u8path(path), ReadPackage(*archive, path));
		}
		const auto check = [&](bool old)
		{
			std::error_code ec;
			const auto pak = root / "network.wpak";
			CHECK(Vfs::PackageProvider::BuildFromDirectory(files, pak, ec));
			auto provider = Vfs::PackageProvider::Open(pak, ec);
			CHECK(provider);
			context.Vfs().Clear();
			context.Vfs().Mount("pak:network.wpak", provider, 10);
			error.clear();
			CHECK(Asset::ValidateNetworkRole(context, root, role.c_str(), &error) == old);
			if (!old) CHECK(error.find(Component) != std::string::npos);
			context.Vfs().Clear();
		};
		check(false);
		CHECK(fs::remove(root / "network.wpak"));
		CHECK(fs::remove(files / "network/ui.index"));
		Write(files / Component, ReadPackage(*archive, Component));
		check(true);
	}

	void Run()
	{
		Project project;
		const auto files = project.Files();
		UiDeployment graph;
		std::string error;
		if (!CollectUiDependencies(project.Source, files, Page, graph, error)) throw std::runtime_error(error);
		const Names expected {Page, LevelPage, Component, Inventory, Extra, OverlayPage};
		CHECK(graph.Layouts == expected && graph.Modules == Names{Module});
		CHECK(graph.Resources.count(Overlay) && graph.Resources.count(Shared) && graph.Resources.count(project.Lock));
		CHECK(graph.Resources.count(project.CustomTheme) && graph.Resources.count(project.CustomLock));
		CHECK(!graph.Resources.count(project.PreviousTheme) && !graph.Resources.count(CustomSource) && !graph.Resources.count(CustomPackage));
		CHECK(graph.Shared.count(Shared) && !graph.Shared.count(Overlay));
		CHECK(graph.Excluded.count("screens/unused.wui") && graph.Excluded.count("scripts/ui/Unused.luau"));
		for (const auto& missing : {std::string(Page), std::string(LevelPage), std::string(Component),
			std::string(Module), std::string(Inventory), std::string(Extra), std::string(OverlayPage), std::string(Overlay),
			project.Lock, project.CustomLock, project.CustomTheme})
		{
			auto available = files;
			available.erase(missing);
			CHECK(!CollectUiDependencies(project.Source, available, Page, graph, error));
			CHECK(error.find(missing) != std::string::npos && graph.Layouts == expected);
		}
		const auto locked = Read(project.Source / project.Theme);
		Write(project.Source / project.Theme, locked + "\n# changed after installation\n");
		CHECK(!CollectUiDependencies(project.Source, files, Page, graph, error) && !error.empty());
		Write(project.Source / project.Theme, locked);
		const auto original = Read(project.Source / Component);
		UiDocument broken;
		CHECK(UiLuauDocument::Parse(original, broken, &error));
		broken.DocumentKey = NewUiKey();
		Write(project.Source / Component, UiLuauDocument::Serialize(broken));
		CHECK(!CollectUiDependencies(project.Source, files, Page, graph, error) && !error.empty());
		Write(project.Source / Component, original);
		const auto rawLevel = Read(project.Source / LevelPath);
		std::string protocol;
		for (const std::string role : {"server", "client", "host"})
		{
			const auto output = project.Root / role;
			const auto calls = ShaderCompiler::ToolInvocationCount();
			if (!Asset::CookNetworkRole(project.Source.parent_path(), output, role, {}, &error))
				throw std::runtime_error(role + ": " + error);
			const bool server = role == "server";
			if (server) CHECK(ShaderCompiler::ToolInvocationCount() == calls);
			std::error_code ec;
			const auto archive = Vfs::PackageProvider::Open(output / "network.wpak", ec);
			CHECK(archive);
			const auto exists = [&](const std::string& path) { Vfs::StatInfo info; return archive->Stat(path, info, ec); };
			Asset::ProjectManifest published;
			CHECK(Asset::ProjectManifest::Load(output / "project.we.yaml", &published, &error));
			CHECK(published.UiEntry == (server ? "" : Page));
			const auto staged = Read(output / "assets" / LevelPath);
			auto sourceWorld = YAML::Load(rawLevel);
			if (server) sourceWorld["World"].remove("ui_entry");
			CHECK(YAML::Dump(YAML::Load(staged)) == YAML::Dump(sourceWorld));
			CHECK(Read(project.Source / LevelPath) == rawLevel && Read(project.Source / Component) == original);
			const auto levels = ReadPackage(*archive, "network/levels.index");
			CHECK(levels.find(std::to_string(Vfs::Crc32::Compute(staged.data(), staged.size())) + "\t" + LevelPath + "\n") != std::string::npos);
			const auto compatibility = ReadPackage(*archive, "network/protocol.index");
			if (protocol.empty()) protocol = compatibility;
			CHECK(protocol == compatibility);
			for (const auto& path : expected)
			{
				CHECK(exists(path) == !server);
				CHECK(!fs::exists(output / "assets" / path));
			}
			CHECK(exists("network/ui.index") == !server);
			CheckNetworkSources(output, role, archive);
			CHECK(!exists("screens/unused.wui") && !exists("scripts/ui/Unused.luau"));
			CHECK(exists(Module) == !server && exists(project.Lock) == !server && exists(Overlay) == !server);
			CHECK(exists(project.CustomLock) == !server && exists(project.CustomTheme) == !server);
			CHECK(!exists(project.PreviousTheme) && !exists(CustomPackage) && !exists(CustomSource));
			const auto group = YAML::Load(Read(project.Source / project.CustomLock));
			CHECK(group["Source"].as<std::string>() == CustomPackage && group["Files"].size() == 3);
			for (const auto& entry : group["Files"])
			{
				const auto logical = entry.first.as<std::string>();
				CHECK(exists(logical) == !server && !fs::exists(output / "assets" / logical));
				if (!server) CHECK(ReadPackage(*archive, logical) == Read(project.Source / logical));
			}
			CHECK(!fs::exists(output / "assets" / Overlay));
			CHECK(!exists("engine/ui/themes/Pop.wuitheme"));
			const auto scripts = ReadPackage(*archive, "scripts/network.index");
			CHECK(scripts.find(Component) == std::string::npos && (scripts.find(Module) != std::string::npos) == !server);
			if (server)
			{
				CHECK(Read(output / "assets" / Shared) == Read(project.Source / Shared));
				CHECK(!exists("engine/ui/fonts/UiRegular.ttf"));
				continue;
			}
			CHECK(ReadPackage(*archive, Shared) == Read(project.Source / Shared));
			CHECK(ReadPackage(*archive, project.CustomLock) == Read(project.Source / project.CustomLock));
			UiDocument overlay;
			CHECK(UiDocumentIO::Parse(ReadPackage(*archive, OverlayPage), overlay, &error));
			CHECK(overlay.Theme == project.CustomTheme);
			CHECK(ReadPackage(*archive, Module).rfind("WSL1", 0) == 0);
			const auto encoded = ReadPackage(*archive, Component);
			CHECK(encoded.rfind("# WLD-UI-COOKED-1\n", 0) == 0 && encoded.find("float4 UiEffect") == std::string::npos);
			UiDocument component;
			CHECK(UiDocumentIO::Parse(encoded, component, &error));
			UiEffectStack stack;
			CHECK(ReadUiEffects(component.Nodes.front(), stack, &error) && stack.size() == 3 && stack[1].Artifact.size() == 32);
			for (const bool vk : {true, false})
				for (const auto* stage : {"VSMain", "PSMain"})
					CHECK(ReadPackage(*archive, ShaderCompiler::ArtifactLogicalPath("ui_fx_" + stack[1].Artifact + ".slang", stage, vk)).size() > 20);
			UiDocument page;
			CHECK(UiDocumentIO::Parse(ReadPackage(*archive, Page), page, &error));
			CHECK(ExpandUiComponents(page, &error, [&](const std::string& path, UiDocument& doc, std::string* why)
			{
				return UiDocumentIO::Parse(ReadPackage(*archive, path), doc, why);
			}));
			const auto* script = Node(page, "heal_button").FindProp("uiScript");
			CHECK(script && script->Value == Module);
		}
	}
}

int main()
{
	World::Log::Init();
	try { Run(); return 0; }
	catch (const std::exception& e)
	{
		std::fprintf(stderr, "World.UiDeployment FAILED: %s\n", e.what());
		return 1;
	}
}
