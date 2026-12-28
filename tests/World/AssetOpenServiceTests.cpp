#include "WUI/Common/AssetOpenService.h"
#include "WUI/Common/AssetSearchIndex.h"
#include "World/Utils/Paths.h"
#include <stdexcept>

void RunAssetOpenServiceTests()
{
	using namespace World;
	using namespace World::Editor;
	namespace fs = std::filesystem;
	struct MountGuard
	{
		fs::path Project = Paths::AssetRoot(), Engine = Paths::EngineContentRoot();
		~MountGuard()
		{
			Paths::SetAssetRootOverride(Project);
			Paths::SetEngineContentRootOverride(Engine);
		}
	} mounts;
	const auto assets = fs::absolute("templates/project-example/assets");
	const auto engine = fs::absolute("Engine/content");
	Paths::SetAssetRootOverride(assets);
	Paths::SetEngineContentRootOverride(engine);
	auto check = [](bool ok, const std::string& input) {
		if (!ok) throw std::runtime_error("Unexpected asset open target: " + input);
	};
	using K = EditorAssetKind;
	const auto test = [&](const std::string& key, K kind, const fs::path& physical, const std::string& sprite = {}) {
		AssetOpenTarget opened;
		std::string error;
		check(AssetOpenService::Resolve(key, opened, error) && error.empty() &&
			opened.Type.Kind == kind && opened.Sprite == sprite && fs::equivalent(opened.File, physical), key + error);
	};
	test("ui/showcase_actions.ui.luau", K::UiDocument, assets / "ui/showcase_actions.ui.luau");
	test("assets\\ui\\main_menu.wui", K::UiDocument, assets / "ui/main_menu.wui");
	test((assets / "ui/hud.wui").generic_u8string(), K::UiDocument, assets / "ui/hud.wui");
	test("engine/ui/themes/Ember.wuitheme", K::UiTheme, engine / "ui/themes/Ember.wuitheme");
	test("engine/ui/themes/Ember.wuipackage", K::UiPackage, engine / "ui/themes/Ember.wuipackage");
	test("engine/ui/themes/Ember.watlas#button", K::SpriteAtlas, engine / "ui/themes/Ember.watlas", "button");
	for (const auto& bad : {"ui/themes/Ember.wuitheme", "engine/ui/hud.wui", "../project.we.yaml",
		"engine/ui/themes/Ember.watlas#", "ui/missing.wui"})
	{
		AssetOpenTarget out;
		std::string error;
		check(!AssetOpenService::Resolve(bad, out, error) && !error.empty() && out.Logical.empty(), bad);
	}
	check(DescribeAssetType("Menus/HUD.UI.LuAu", false).Kind == K::UiDocument, "mixed case layout");
	check(!AssetSearch::Matches("hud.ui.luau", ".lua|.luau"), "layout classified as a script");
	for (const auto kind : {K::UiDocument, K::UiTheme, K::UiPackage})
		check(AssetFilterBitForKind(kind) == static_cast<uint32_t>(BrowserAssetFilterBit::UI), "UI category");
	for (const auto& definition : EditorAssetDefinitions)
	{
		std::string_view tokens(definition.Extensions);
		while (!tokens.empty())
		{
			const auto pos = tokens.find('|');
			const auto file = "asset" + std::string(tokens.substr(0, pos));
			check(DescribeAssetType(fs::u8path(file), false).Kind == definition.Type.Kind, file);
			if (pos == std::string_view::npos) break;
			tokens.remove_prefix(pos + 1);
		}
	}
}
