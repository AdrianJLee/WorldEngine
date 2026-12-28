#include "WUI/Common/AssetFavoritesService.h"
#include "WUI/Common/AssetSearchIndex.h"
#include "World/Utils/Paths.h"
#include "World/WUI/WuiLayoutStore.h"

#include <yaml-cpp/yaml.h>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <thread>

namespace
{
    namespace fs = std::filesystem;
    using namespace World;
    using Editor::AssetFavoritesService;

#define FAVORITE_CHECK(expr) do { if (!(expr)) throw std::runtime_error( \
    std::string("AssetFavoritesTests.cpp line ") + std::to_string(__LINE__) + ": " + #expr); } while (false)

    const std::string Hud = "ui/hud.wui";
    const std::string Menu = "ui/main_menu.wui";
    const std::string Hero = "textures/characters/hero_atlas.watlas";
    const std::string Material = "materials/satin_blue.wmat";
    const std::string EngineTexture = "engine/textures/terrain/rock_albedo.wtex";

    std::string Read(const fs::path& path)
    {
        std::ifstream in(path, std::ios::binary);
        FAVORITE_CHECK(in.good());
        return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }

    void Write(const fs::path& path, const std::string& text)
    {
        fs::create_directories(path.parent_path());
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        out << text;
        out.close();
        FAVORITE_CHECK(out.good());
    }

    void SetLayout(const std::string& path)
    {
#ifdef _WIN32
        _putenv_s("WLD_WUI_LAYOUT_PATH", path.c_str());
#else
        if (path.empty()) unsetenv("WLD_WUI_LAYOUT_PATH");
        else setenv("WLD_WUI_LAYOUT_PATH", path.c_str(), 1);
#endif
    }

    struct Workspace
    {
        const fs::path Root = fs::temp_directory_path() / ("we-asset-favorites-" +
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        const fs::path A = Root / "project-a", B = Root / "project-b";
        const fs::path Assets = A / "assets";
        const fs::path Layout = Root / "personal" / "layout.json";
        const fs::path Legacy = Layout.parent_path() / "layout.json.workspaces" / "asset-picker.json";
        const fs::path OldProject = Paths::ProjectDir(), OldAssets = Paths::AssetRoot(), OldEngine = Paths::EngineContentRoot();
        const std::string OldLayout = std::getenv("WLD_WUI_LAYOUT_PATH") ? std::getenv("WLD_WUI_LAYOUT_PATH") : "";

        Workspace() { FAVORITE_CHECK(fs::create_directory(Root)); }

        void Prepare()
        {
            const fs::path source = fs::absolute("templates/project-example");
            for (const auto& project : {A, B})
            {
                fs::create_directories(project / "assets");
                FAVORITE_CHECK(fs::copy_file(source / "project.we.yaml", project / "project.we.yaml"));
                for (const auto& key : {Hud, Menu, Hero, Material, std::string("textures/characters/hero_spritesheet.wtex")})
                {
                    const auto target = project / "assets" / key;
                    fs::create_directories(target.parent_path());
                    FAVORITE_CHECK(fs::copy_file(source / "assets" / key, target));
                }
            }
            fs::create_directories((Root / EngineTexture).parent_path());
            FAVORITE_CHECK(fs::copy_file(fs::path("Engine/content") / EngineTexture.substr(7), Root / EngineTexture));
            SetLayout(Layout.generic_u8string());
            Paths::SetEngineContentRootOverride(Root / "engine");
            Use(A);
        }

        static void Use(const fs::path& project)
        {
            Paths::SetProjectDirOverride(project);
            Paths::SetAssetRootOverride(project / "assets");
        }

        fs::path Store() const
        {
            const auto identity = Wui::WuiLayoutStore::PathsFor(WLD_LOCAL_DIR, A).Browser.parent_path().filename();
            return Legacy.parent_path() / identity / "asset-favorites.json";
        }

        ~Workspace()
        {
            SetLayout(OldLayout);
            Paths::SetProjectDirOverride(OldProject);
            Paths::SetAssetRootOverride(OldAssets);
            Paths::SetEngineContentRootOverride(OldEngine);
            std::error_code ec;
            fs::remove_all(Root, ec);
        }
    };

    template<class Check>
    void WaitUntil(Check ready)
    {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(8);
        while (!ready(AssetFavoritesService::Get()))
        {
            FAVORITE_CHECK(std::chrono::steady_clock::now() < deadline);
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    }

    std::vector<std::string> Keys(const AssetFavoritesService& service, const std::string& group)
    {
        std::vector<std::string> keys;
        for (const auto& item : service.Entries())
            if (item.Group == group) keys.push_back(item.Key);
        return keys;
    }

    void TestImmediateValidation(Workspace& w, AssetFavoritesService& favorites)
    {
        // Two complete template assets, with identical file statistics. Keep
        // the displaced original outside the live catalog during the swap.
        const std::string key = "materials/pbr_ceramic_white.wmat";
        const auto path = w.Assets / key;
        const auto backup = w.Root / "ceramic.wmat";
        const auto replacement = w.Root / "gold.wmat";
        const auto source = fs::path("templates/project-example/assets");
        auto ceramic = Read(source / key);
        auto gold = Read(source / "materials/pbr_gold_mirror.wmat");
        const auto originalId = YAML::Load(ceramic)["AssetId"].as<std::string>();
        const auto otherId = YAML::Load(gold)["AssetId"].as<std::string>();
        FAVORITE_CHECK(originalId != otherId);
        const auto size = std::max(ceramic.size(), gold.size());
        ceramic.resize(size, ' ');
        gold.resize(size, ' ');
        Write(path, ceramic);
        Write(replacement, gold);
        const auto stamp = fs::last_write_time(path);
        FAVORITE_CHECK(!favorites.ValidateTarget(key)); // Present on disk, not saved.
        FAVORITE_CHECK(favorites.Add(key) && favorites.ValidateTarget(key));
        FAVORITE_CHECK(!favorites.ValidateTarget(key, true) && !favorites.Missing(key));
        const auto saved = Read(w.Store());
        FAVORITE_CHECK(saved.find(originalId) != std::string::npos);
        const auto revision = favorites.Revision();
        fs::rename(path, backup);
        fs::rename(replacement, path);
        fs::last_write_time(path, stamp);
        FAVORITE_CHECK(fs::last_write_time(path) == stamp && fs::file_size(path) == fs::file_size(backup));
        // No service Get(), sleeps, or index invalidation between replacement
        // and the action. The cached listing must not authorize opening gold.
        FAVORITE_CHECK(!favorites.Missing(key) && !favorites.ValidateTarget(key));
        FAVORITE_CHECK(favorites.Missing(key) && favorites.Revision() > revision);
        const auto missingRevision = favorites.Revision();
        FAVORITE_CHECK(!favorites.ValidateTarget(key) && favorites.Revision() == missingRevision);
        FAVORITE_CHECK(!favorites.Add(key) && Read(w.Store()) == saved);
        fs::rename(path, replacement);
        fs::rename(backup, path);
        FAVORITE_CHECK(favorites.ValidateTarget(key) && !favorites.Missing(key));
        FAVORITE_CHECK(favorites.Revision() > missingRevision && Read(w.Store()) == saved);
        FAVORITE_CHECK(favorites.Remove(key) && !favorites.ValidateTarget(key));
        FAVORITE_CHECK(fs::remove(path));
    }

    void TestWorkspace(Workspace& w)
    {
        Write(w.Legacy, R"json({"grid":true,"size":2,"recent":["ui/hud.wui"],"extra":"preserve",
            "favorites":["ui/main_menu.wui","assets/ui/main_menu.wui","ui\\main_menu.wui",
                         "textures/characters/hero_atlas.watlas#hero_idle","ui/removed.wui"]})json");
        // A regular file blocking directory creation gives a deterministic
        // write failure even for privileged users. Do not consume legacy data.
        const auto original = Read(w.Legacy);
        Write(w.Store().parent_path(), "blocked");
        FAVORITE_CHECK(AssetFavoritesService::Get().MigrationPending());
        FAVORITE_CHECK(!AssetFavoritesService::Get().Error().empty() && Read(w.Legacy) == original);
        FAVORITE_CHECK(fs::remove(w.Store().parent_path()));
        SetLayout((w.Root / "other-user" / "layout.json").generic_u8string());
        FAVORITE_CHECK(AssetFavoritesService::Get().Entries().empty());
        SetLayout(w.Layout.generic_u8string());
        auto& favorites = AssetFavoritesService::Get();
        FAVORITE_CHECK(favorites.Error().empty() && !favorites.MigrationPending());
        FAVORITE_CHECK(favorites.Entries().size() == 3 && favorites.Contains(Menu));
        FAVORITE_CHECK(favorites.Contains("assets/ui/main_menu.wui") && favorites.Contains("UI/MAIN_MENU.WUI"));
        FAVORITE_CHECK(favorites.Contains(Hero + "#hero_idle") && !favorites.Contains(Hero + "#HERO_IDLE"));
        FAVORITE_CHECK(!favorites.Missing(Hero + "#hero_idle") && favorites.Missing("ui/removed.wui"));
        const auto old = YAML::Load(Read(w.Legacy));
        FAVORITE_CHECK(old["grid"].as<bool>() && old["size"].as<int>() == 2);
        FAVORITE_CHECK(old["recent"].size() == 1 && old["recent"][0].as<std::string>() == Hud);
        FAVORITE_CHECK(!old["favorites"] && old["extra"].as<std::string>() == "preserve");
        const auto stored = YAML::Load(Read(w.Store()));
        FAVORITE_CHECK(stored["version"].as<int>() == 1 && stored["entries"].size() == 3);
        FAVORITE_CHECK(!favorites.Relink("ui/removed.wui", Menu));
        FAVORITE_CHECK(favorites.Relink("ui/removed.wui", Hud));
        FAVORITE_CHECK(!favorites.Contains("ui/removed.wui") && favorites.Contains(Hud));
        const auto previous = favorites.Revision();
        FAVORITE_CHECK(!favorites.AddMany({{Material, {}, false}, {"../project.we.yaml", {}, false}}));
        FAVORITE_CHECK(!favorites.Contains(Material) && favorites.Revision() == previous);
        FAVORITE_CHECK(!favorites.Add(Hero + "#missing"));
        FAVORITE_CHECK(!favorites.Add(Menu, true));
        FAVORITE_CHECK(!favorites.Add((w.Assets / Hud).generic_u8string()));
        FAVORITE_CHECK(!favorites.Error().empty());

        const auto first = favorites.CreateGroup(u8"  角色  ");
        const auto second = favorites.CreateGroup("Views");
        FAVORITE_CHECK(!first.empty() && !second.empty() && first != second);
        FAVORITE_CHECK(favorites.CreateGroup("views").empty() && !favorites.RenameGroup(first, " Views "));
        FAVORITE_CHECK(!favorites.RenameGroup(first, "   ") && favorites.RenameGroup(second, u8"界面 \"UI\""));
        FAVORITE_CHECK(favorites.MoveGroup(second, 0) && favorites.Groups().front().Id == second);
        FAVORITE_CHECK(favorites.AddMany({{Material, first}, {"textures/characters/", first, true},
            {Hero + "#hero_walk", first}, {EngineTexture, {}}, {Hero, first}, {Material, second}}));
        FAVORITE_CHECK(favorites.Entries().size() == 8 && favorites.Error().empty());
        FAVORITE_CHECK(favorites.MoveMany({Hud, Menu, Hud}, second, 0));
        FAVORITE_CHECK(favorites.Move(Hero + "#hero_idle", first, 1));
        FAVORITE_CHECK(favorites.MoveMany({Hero, Material}, first, 1));
        FAVORITE_CHECK(Keys(favorites, second) == std::vector<std::string>({Hud, Menu}));
        const std::vector<std::string> ordered {Hero + "#hero_idle", Hero, Material, "textures/characters", Hero + "#hero_walk"};
        FAVORITE_CHECK(Keys(favorites, first) == ordered);
        FAVORITE_CHECK(!favorites.Move(Hero, "deleted", 0) && !favorites.Move("missing", first, 0));
        FAVORITE_CHECK(favorites.Toggle(EngineTexture) && !AssetFavoritesService::Get().Contains(EngineTexture));
        FAVORITE_CHECK(favorites.Toggle(EngineTexture) && !favorites.Missing(EngineTexture));
        FAVORITE_CHECK(favorites.ValidateTarget(EngineTexture) && favorites.ValidateTarget("textures/characters", true));
        FAVORITE_CHECK(!favorites.ValidateTarget("textures/characters") && !favorites.Missing("textures/characters"));
        TestImmediateValidation(w, favorites);

        // Both projects deliberately use one isolated layout. The other project
        // cannot inherit migrated favorites or write back to the first user's list.
        const auto saved = Read(w.Store());
        const auto materialId = YAML::Load(Read(w.Assets / Material))["AssetId"].as<std::string>();
        FAVORITE_CHECK(saved.find(materialId) != std::string::npos);
        w.Use(w.B);
        FAVORITE_CHECK(AssetFavoritesService::Get().Entries().empty() && favorites.Groups().empty());
        FAVORITE_CHECK(favorites.Add(Menu) && Read(w.Store()) == saved);
        w.Use(w.A);
        SetLayout((w.Root / "other-user" / "layout.json").generic_u8string());
        FAVORITE_CHECK(AssetFavoritesService::Get().Entries().empty());
        FAVORITE_CHECK(favorites.Add(Hud) && Read(w.Store()) == saved);
        SetLayout(w.Layout.generic_u8string());
        FAVORITE_CHECK(AssetFavoritesService::Get().Groups().size() == 2);
        FAVORITE_CHECK(favorites.Groups()[0].Name == u8"界面 \"UI\"" && favorites.Groups()[1].Name == u8"角色");
        FAVORITE_CHECK(Keys(favorites, first) == ordered && Keys(favorites, second) == std::vector<std::string>({Hud, Menu}));
        FAVORITE_CHECK(favorites.RemoveGroup(second) && favorites.Contains(Menu) && favorites.Contains(Hud));
        FAVORITE_CHECK(Keys(favorites, {}).size() == 3);

        const std::string moved = u8"textures/演员";
        const std::string movedHero = moved + "/hero_atlas.watlas";
        const auto oldFolder = w.Assets / "textures/characters", newFolder = w.Assets / fs::u8path(moved);
        fs::rename(oldFolder, newFolder);
        favorites.Relocate(oldFolder, newFolder);
        FAVORITE_CHECK(favorites.Contains(moved) && !favorites.Contains(Hero));
        FAVORITE_CHECK(!favorites.Missing(moved) && !favorites.Missing(movedHero + "#hero_idle"));
        FAVORITE_CHECK(favorites.Contains(movedHero + "#hero_walk") && favorites.Contains(movedHero));
        FAVORITE_CHECK(favorites.Contains(Material) && favorites.Contains(EngineTexture));
        const auto atlasPath = w.Assets / fs::u8path(movedHero);
        auto atlas = Read(atlasPath);
        const auto at = atlas.find("hero_idle");
        FAVORITE_CHECK(at != std::string::npos);
        const auto stamp = fs::last_write_time(atlasPath);
        auto changed = atlas;
        changed.replace(at, std::string("hero_idle").size(), "hero_rest");
        Write(atlasPath, changed);
        fs::last_write_time(atlasPath, stamp);
        FAVORITE_CHECK(!favorites.ValidateTarget(movedHero + "#hero_idle"));
        FAVORITE_CHECK(favorites.Missing(movedHero + "#hero_idle") && favorites.ValidateTarget(movedHero + "#hero_walk"));
        Write(atlasPath, atlas);
        fs::last_write_time(atlasPath, stamp);
        FAVORITE_CHECK(favorites.ValidateTarget(movedHero + "#hero_idle"));
        atlas.replace(at, std::string("hero_idle").size(), "hero_standing");
        Write(atlasPath, atlas);
        WaitUntil([&](const auto& service) { return service.Missing(movedHero + "#hero_idle"); });
        FAVORITE_CHECK(!favorites.Missing(movedHero + "#hero_walk") && !favorites.Missing(movedHero));
        FAVORITE_CHECK(!favorites.Relink(movedHero + "#hero_idle", movedHero + "#hero_walk"));
        FAVORITE_CHECK(favorites.Relink(movedHero + "#hero_idle", movedHero + "#hero_standing"));
        FAVORITE_CHECK(!favorites.Missing(movedHero + "#hero_standing"));

        // Bypass Relocate as an external editor would. The old path is occupied
        // by a different real material, so a path-only check would silently rebind.
        const std::string renamed = "materials/blue_renamed.wmat";
        fs::rename(w.Assets / Material, w.Assets / renamed);
        FAVORITE_CHECK(fs::copy_file("templates/project-example/assets/materials/pbr_gold_mirror.wmat", w.Assets / Material));
        Editor::AssetSearch::Invalidate();
        WaitUntil([&](const auto& service) { return service.Contains(renamed); });
        FAVORITE_CHECK(!favorites.Contains(Material) && !favorites.Missing(renamed));
        FAVORITE_CHECK(Keys(favorites, first)[2] == renamed);
        FAVORITE_CHECK(favorites.RemoveMany({Hud, Menu, movedHero + "#hero_walk"}));
        w.Use(w.B);
        FAVORITE_CHECK(AssetFavoritesService::Get().Entries().size() == 1 && favorites.Contains(Menu));
        w.Use(w.A);
        FAVORITE_CHECK(AssetFavoritesService::Get().Contains(renamed) && !favorites.Contains(Menu));
        FAVORITE_CHECK(!favorites.Contains(movedHero + "#hero_walk") && favorites.Contains(movedHero + "#hero_standing"));
        FAVORITE_CHECK(!favorites.Missing(moved) && favorites.Groups().size() == 1);

        // An unexpected external edit and an unknown future version both
        // preserve the on-disk document and reject destructive writes.
        const auto revision = favorites.Revision();
        const std::string future = R"({"version":999,"groups":[],"entries":[]})";
        Write(w.Store(), future);
        FAVORITE_CHECK(!favorites.Remove(renamed) && favorites.Contains(renamed));
        FAVORITE_CHECK(favorites.Revision() == revision && !favorites.Error().empty() && Read(w.Store()) == future);
        w.Use(w.B);
        FAVORITE_CHECK(AssetFavoritesService::Get().Contains(Menu));
        w.Use(w.A);
        FAVORITE_CHECK(!AssetFavoritesService::Get().Error().empty() && !favorites.Add(Hud));
        FAVORITE_CHECK(Read(w.Store()) == future);
    }
}

void RunAssetFavoritesTests()
{
    Workspace workspace;
    workspace.Prepare();
    TestWorkspace(workspace);
    std::printf("[PASS] Asset favorites migration, sharing, ordering, identity, persistence and recovery\n");
}
