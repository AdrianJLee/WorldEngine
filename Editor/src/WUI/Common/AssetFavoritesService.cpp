#include "WUI/Common/AssetFavoritesService.h"

#include "WUI/Common/AssetSearchIndex.h"
#include "World/Asset/AssetCatalog.h"
#include "World/Renderer/TextureAtlas.h"
#include "World/Utils/Paths.h"
#include "World/WUI/WuiJson.h"
#include "World/WUI/WuiLayoutStore.h"
#include "World/WUI/WuiLocalization.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <future>
#include <iterator>
#include <unordered_map>
#include <unordered_set>

namespace World::Editor
{
namespace
{
    namespace fs = std::filesystem;
    using Clock = std::chrono::steady_clock;
    using Json = Wui::JsonValue;
    using Wui::WuiLayoutStore;
    using AssetSearch::Lower;
    using Ids = std::unordered_map<std::string, AssetId>;

    // Case-fold only file paths. Sprite identifiers are case sensitive.
    size_t SpriteAt(const std::string& key)
    {
        const auto at = key.find('#');
        return at != std::string::npos && at >= 7 && Lower(key.substr(at - 7, 7)) == ".watlas"
            ? at : std::string::npos;
    }

    std::string FilePart(const std::string& key) { return key.substr(0, SpriteAt(key)); }

    bool HasControls(const std::string& text)
    {
        return std::any_of(text.begin(), text.end(), [](unsigned char c) { return c < 32; });
    }

    std::string Clean(const std::string& key)
    {
        if (key.empty() || HasControls(key)) return {};
        const auto at = SpriteAt(key);
        if (at != std::string::npos && at + 1 == key.size()) return {};
        auto file = AssetSearch::LogicalPath(key.substr(0, at));
        if (file.empty() || file.front() == '/' || file.find(':') != std::string::npos) return {};
        try
        {
            auto path = fs::u8path(file);
            for (const auto& part : path)
                if (part == "..") return {};
            file = path.lexically_normal().generic_u8string();
            if (!file.empty() && file.back() == '/') file.pop_back();
            if (file.empty() || file == "." || file == "engine") return {};
            return at == std::string::npos ? file : file + key.substr(at);
        }
        catch (const std::exception&) { return {}; }
    }

    std::string Fold(const std::string& key)
    {
        const auto at = SpriteAt(key);
        return at == std::string::npos ? Lower(key) : Lower(key.substr(0, at)) + key.substr(at);
    }

    std::string LookupKey(const std::string& key)
    {
        // Contains is also used by the pickers while filtering thousands of rows.
        if (key.empty() || key.back() == '/' || key.find('\\') != std::string::npos ||
            key.rfind("assets/", 0) == 0 || key.rfind("Engine/", 0) == 0 ||
            key.rfind("engine/content/", 0) == 0 || key.find("./") != std::string::npos ||
            key.find("//") != std::string::npos)
            return Fold(Clean(key));
        return Fold(key);
    }

    std::string Logical(const fs::path& path)
    {
        if (!path.is_absolute()) return Clean(path.generic_u8string());
        for (bool engine : {false, true})
        {
            const auto& root = engine ? Paths::EngineContentRoot() : Paths::AssetRoot();
            const auto relative = path.lexically_normal().lexically_relative(root);
            if (!relative.empty() && *relative.begin() != ".." && relative != ".")
                return Clean((engine ? "engine/" : "") + relative.generic_u8string());
        }
        return {};
    }

    bool InsideRoot(const fs::path& disk, const fs::path& root)
    {
        std::error_code ec;
        const auto relative = fs::relative(disk, root, ec);
        return !ec && !relative.empty() && !relative.is_absolute() &&
            relative != "." && *relative.begin() != "..";
    }

    // Use the engine's metadata readers, including the binary model header.
    // Keep project and engine catalogs separate, even for equal logical names.
    AssetId ReadIdentity(const fs::path& disk, const fs::path& root)
    {
        try
        {
            if (!::World::AssetCatalog::IsIdentifiedAssetPath("asset" + disk.extension().string())) return {};
            ::World::AssetCatalog catalog;
            catalog.RefreshPath(disk, root.string());
            std::error_code ec;
            const auto relative = fs::relative(disk, root, ec);
            if (!ec) return catalog.FindIdentity(StringPool::Get().InternPath(relative.generic_string()));
        }
        catch (const std::exception&) { /* A path-only favorite is still usable. */ }
        return {};
    }

    struct FileInfo
    {
        fs::file_time_type Stamp {};
        uintmax_t Size = 0;
        AssetId Identity;
        std::unordered_set<std::string> Sprites;
        bool File = false, Folder = false, Decoded = false;

        bool Matches(const FavoriteEntry& entry, AssetId expected) const
        {
            if (entry.Folder) return Folder;
            if (!File || (expected.IsValid() && Identity != expected)) return false;
            const auto at = SpriteAt(entry.Key);
            return at == std::string::npos || Sprites.count(entry.Key.substr(at + 1)) != 0;
        }
    };

    // Only re-read identity metadata or an atlas when its source has changed.
    void Inspect(FileInfo& info, const std::string& logical, bool sprites)
    {
        const auto& root = logical.rfind("engine/", 0) == 0 ? Paths::EngineContentRoot() : Paths::AssetRoot();
        if (root.empty()) { info = {}; return; }
        const auto disk = AssetSearch::DiskPath(logical);
        std::error_code ec;
        const auto status = fs::status(disk, ec);
        if (ec || !fs::exists(status) || !InsideRoot(disk, root)) { info = {}; return; }
        if (!fs::is_regular_file(status)) { info = {}; info.Folder = fs::is_directory(status); return; }
        const auto stamp = fs::last_write_time(disk, ec);
        if (ec) { info = {}; return; }
        const auto size = fs::file_size(disk, ec);
        if (ec) { info = {}; return; }
        if (!info.File || info.Stamp != stamp || info.Size != size)
        {
            info = {};
            info.File = true;
            info.Stamp = stamp;
            info.Size = size;
            info.Identity = ReadIdentity(disk, root);
        }
        if (!sprites || info.Decoded) return;
        info.Decoded = true;
        std::ifstream in(disk, std::ios::binary);
        if (!in) return;
        std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        TextureAtlas atlas;
        if (in.bad() || !atlas.DeserializeYaml(text)) return;
        for (const auto& slice : atlas.GetAllSubTextures())
        {
            const auto& r = slice.PixelRect;
            if (r.x >= 0 && r.y >= 0 && r.z > 0 && r.w > 0 &&
                r.x + r.z <= atlas.GetWidth() && r.y + r.w <= atlas.GetHeight())
                info.Sprites.insert(slice.Name);
        }
    }

    std::string GroupName(const std::string& input)
    {
        const auto start = input.find_first_not_of(" \t\r\n");
        if (start == std::string::npos) return {};
        auto name = input.substr(start, input.find_last_not_of(" \t\r\n") - start + 1);
        return HasControls(name) ? std::string{} : name;
    }

    struct Document
    {
        std::vector<FavoriteGroup> Groups;
        std::vector<FavoriteEntry> Entries;
        Ids Identities;

        AssetId Identity(const std::string& key) const
        {
            const auto it = Identities.find(key);
            return it == Identities.end() ? AssetId{} : it->second;
        }

        auto FindGroup(const std::string& id)
        {
            return std::find_if(Groups.begin(), Groups.end(), [&](const auto& g) { return g.Id == id; });
        }

        bool CanName(const std::string& name, const std::string& except = {}) const
        {
            return !name.empty() && std::none_of(Groups.begin(), Groups.end(),
                [&](const auto& g) { return g.Id != except && Lower(g.Name) == Lower(name); });
        }

        void Replace(FavoriteEntry& entry, const std::string& key, AssetId id)
        {
            Identities.erase(entry.Key);
            entry.Key = key;
            if (id.IsValid()) Identities[key] = id;
        }

        std::string Serialize() const
        {
            Json groups, entries, doc;
            groups.type = entries.type = Json::Type::Array;
            doc.type = Json::Type::Object;
            for (const auto& group : Groups)
            {
                Json row;
                row.type = Json::Type::Object;
                row.Object = {{"id", Json::MakeString(group.Id)}, {"name", Json::MakeString(group.Name)}};
                groups.Array.push_back(std::move(row));
            }
            for (const auto& entry : Entries)
            {
                Json row;
                row.type = Json::Type::Object;
                row.Object = {{"key", Json::MakeString(entry.Key)}, {"group", Json::MakeString(entry.Group)},
                    {"folder", Json::MakeBool(entry.Folder)}};
                if (const auto id = Identity(entry.Key); id.IsValid())
                    row.Object.emplace_back("assetId", Json::MakeString(FormatAssetId(id)));
                entries.Array.push_back(std::move(row));
            }
            doc.Object.emplace_back("version", Json::MakeNumber(1));
            doc.Object.emplace_back("groups", std::move(groups));
            doc.Object.emplace_back("entries", std::move(entries));
            return doc.Dump();
        }

        bool Load(const Json& doc)
        {
            const auto* version = doc.Find("version");
            const auto* groups = doc.Find("groups");
            const auto* entries = doc.Find("entries");
            if (!version || version->AsNumber() != 1 || !groups || groups->type != Json::Type::Array ||
                !entries || entries->type != Json::Type::Array) return false;
            for (const auto& row : groups->Array)
            {
                const auto* id = row.Find("id");
                const auto* name = row.Find("name");
                if (!id || id->AsString().empty() || FindGroup(id->String) != Groups.end() ||
                    !name || !CanName(GroupName(name->AsString()))) return false;
                Groups.push_back({id->String, GroupName(name->String)});
            }
            std::unordered_set<std::string> seen;
            for (const auto& row : entries->Array)
            {
                const auto* key = row.Find("key");
                const auto* group = row.Find("group");
                const auto* folder = row.Find("folder");
                if (!key || !group || group->type != Json::Type::String ||
                    (!group->String.empty() && FindGroup(group->String) == Groups.end()) ||
                    !folder || folder->type != Json::Type::Bool) return false;
                FavoriteEntry item {Clean(key->AsString()), group->String, folder->Bool};
                if (item.Key.empty() || (item.Folder && SpriteAt(item.Key) != std::string::npos) ||
                    !seen.insert(Fold(item.Key)).second) return false;
                if (const auto* identity = row.Find("assetId"))
                {
                    AssetId id;
                    if (item.Folder || !ParseAssetId(identity->AsString(), &id)) return false;
                    Identities.emplace(item.Key, id);
                }
                Entries.push_back(std::move(item));
            }
            return true;
        }
    };

    bool Read(const fs::path& path, std::string& text)
    {
        std::error_code ec;
        if (!fs::is_regular_file(path, ec)) return false;
        std::ifstream in(path, std::ios::binary);
        if (!in) return false;
        text.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        return !in.bad();
    }

    std::string InvalidTarget() { return Wui::Tr("asset.favorites.invalidTarget", "Choose an existing asset, sprite or folder in this project."); }
    std::string UnknownGroup() { return Wui::Tr("asset.favorites.unknownGroup", "This favorites group no longer exists."); }
    std::string UnknownEntry() { return Wui::Tr("asset.favorites.unknownEntry", "This favorite no longer exists."); }
    std::string InvalidName() { return Wui::Tr("asset.favorites.invalidGroup", "Enter a unique, non-empty group name."); }
    std::string Duplicate() { return Wui::Tr("asset.favorites.duplicate", "This item is already in favorites."); }

    using Locations = std::unordered_map<AssetId, std::string>;

    // Run only for missing stable IDs and a new complete search snapshot.
    // Duplicate IDs (e.g. copied assets) are ambiguous and require manual relinking.
    Locations Locate(const AssetSearch::Snapshot& snapshot, const fs::path& project, const fs::path& engine,
        const Locations& wanted)
    {
        Locations result;
        bool scanEngine = false, scanProject = false;
        for (const auto& pair : wanted)
        {
            if (pair.second.empty()) continue;
            if (pair.second.rfind("engine/", 0) == 0) scanEngine = true;
            else scanProject = true;
        }
        for (const auto& file : snapshot.Files)
        {
            if (file.Engine ? !scanEngine : !scanProject) continue;
            if (!::World::AssetCatalog::IsIdentifiedAssetPath("asset" + file.Extension)) continue;
            const auto& root = file.Engine ? engine : project;
            const auto disk = root / fs::u8path(file.Engine ? file.Path.substr(7) : file.Path);
            if (!InsideRoot(disk, root)) continue;
            const auto id = ReadIdentity(disk, root);
            auto found = wanted.find(id);
            if (found == wanted.end() || found->second.empty() ||
                (found->second.rfind("engine/", 0) == 0) != file.Engine) continue;
            const auto [it, inserted] = result.emplace(id, file.Path);
            if (!inserted) it->second.clear();
        }
        return result;
    }
}

struct AssetFavoritesService::Impl
{
    fs::path Project, Assets, Engine, Path;
    std::string Layout, SavedText, Error, LoadError;
    bool Pending = false;
    Document Data;
    uint64_t Revision = 0;
    std::unordered_map<std::string, size_t> Index;
    std::unordered_set<std::string> Missing;
    std::unordered_map<std::string, FileInfo> Files;
    Clock::time_point NextCheck {};
    size_t Cursor = 0;
    std::future<Locations> Repair;
    uint64_t RepairRevision = 0, RepairGeneration = 0;

    bool Fail(std::string message)
    {
        Error = LoadError.empty() ? std::move(message) : LoadError;
        return false;
    }

    enum class ProbeMode { Cached, IfModified, Fresh };

    FileInfo& Probe(const std::string& key, ProbeMode mode = ProbeMode::Cached)
    {
        const auto logical = FilePart(key);
        const auto [it, inserted] = Files.try_emplace(logical);
        const bool sprite = SpriteAt(key) != std::string::npos;
        // Replacements made by external tools can preserve timestamps and size.
        // Never use the old ID or decoded slice names to authorize an action.
        if (mode == ProbeMode::Fresh) it->second = {};
        if (inserted || mode != ProbeMode::Cached || (sprite && !it->second.Decoded))
            Inspect(it->second, logical, sprite);
        return it->second;
    }

    bool UpdateAvailability(const FavoriteEntry& entry, const FileInfo& file)
    {
        const bool available = file.Matches(entry, Data.Identity(entry.Key));
        if (available ? Missing.erase(entry.Key) != 0 : Missing.insert(entry.Key).second) ++Revision;
        return available;
    }

    void Publish(Document next)
    {
        Data = std::move(next);
        Index.clear();
        Missing.clear();
        std::unordered_set<std::string> used;
        for (size_t i = 0; i < Data.Entries.size(); ++i)
        {
            const auto& entry = Data.Entries[i];
            Index.emplace(Fold(entry.Key), i);
            used.insert(FilePart(entry.Key));
            if (!Probe(entry.Key).Matches(entry, Data.Identity(entry.Key))) Missing.insert(entry.Key);
        }
        for (auto it = Files.begin(); it != Files.end();)
            if (!used.count(it->first)) it = Files.erase(it); else ++it;
        ++Revision;
        Cursor = 0;
        NextCheck = Clock::now() + std::chrono::milliseconds(250);
    }

    // Save before publishing to any window. A damaged, newer, or externally
    // modified workspace must never be replaced with a partial in-memory copy.
    bool Commit(Document next)
    {
        if (!LoadError.empty()) return Fail(LoadError);
        const auto text = next.Serialize();
        std::string disk;
        if (!SavedText.empty() && (!Read(Path, disk) || disk != SavedText))
            return Fail(Wui::Tr("asset.favorites.changed", "Favorites changed on disk. Reopen the project to reload them."));
        if (SavedText == text) { Error.clear(); return true; }
        std::string reason;
        if (!WuiLayoutStore::SaveJson(Path, text, &reason, SavedText.empty()))
            return Fail(Wui::Tr("asset.favorites.saveFailed", "Could not save favorites.") + " " + reason);
        SavedText = text;
        Error.clear();
        Pending = false;
        Publish(std::move(next));
        return true;
    }

    void Block(const fs::path& path, const std::string& detail)
    {
        LoadError = Wui::Tr("asset.favorites.loadFailed", "Could not load favorites. The original file was preserved.")
            + " " + path.generic_u8string() + " " + detail;
        Error = LoadError;
    }

    void Load()
    {
        Project = Paths::ProjectDir();
        Assets = Paths::AssetRoot();
        Engine = Paths::EngineContentRoot();
        const char* layout = std::getenv("WLD_WUI_LAYOUT_PATH");
        Layout = layout ? layout : "";
        const auto workspace = WuiLayoutStore::PathsFor(WLD_LOCAL_DIR, Project, fs::u8path(Layout)).Browser.parent_path();
        // An explicitly isolated layout is sometimes reused across projects.
        // Retain the same per-directory identity as the ordinary user layout.
        auto directory = workspace;
        if (!Layout.empty())
            directory /= WuiLayoutStore::PathsFor(WLD_LOCAL_DIR, Project).Browser.parent_path().filename();
        Path = directory / "asset-favorites.json";
        Pending = false;
        Error.clear();
        LoadError.clear();
        SavedText.clear();
        Files.clear();
        Publish({});
        std::error_code ec;
        const bool exists = fs::exists(Path, ec);
        if (ec) { Pending = true; Block(Path, ec.message()); return; }
        const auto source = exists ? Path : workspace / "asset-picker.json";
        if (!exists && !fs::exists(source, ec))
        {
            if (ec) { Pending = true; Block(source, ec.message()); }
            return;
        }
        std::string text, reason;
        Pending = !exists;
        if (!Read(source, text)) { Block(source, {}); return; }
        auto doc = Json::Parse(text, &reason);
        if (!doc || doc->type != Json::Type::Object) { Block(source, reason); return; }
        Document next;
        if (exists)
        {
            if (!next.Load(*doc)) { Block(source, {}); return; }
            SavedText = std::move(text);
            Publish(std::move(next));
            return;
        }
        const auto* legacy = doc->Find("favorites");
        if (!legacy) { Pending = false; return; }
        if (legacy->type != Json::Type::Array) { Block(source, {}); return; }
        std::unordered_set<std::string> seen;
        for (const auto& item : legacy->Array)
        {
            const auto key = Clean(item.AsString());
            if (key.empty()) { Block(source, InvalidTarget()); return; }
            if (!seen.insert(Fold(key)).second) continue;
            const auto& file = Probe(key);
            next.Entries.push_back({key, {}, file.Folder && SpriteAt(key) == std::string::npos});
            if (file.Identity.IsValid()) next.Identities[key] = file.Identity;
        }
        // Keep the imported data usable and the picker file protected on a failed
        // first write. A subsequent edit retries the whole migration.
        if (!Commit(next)) { Publish(std::move(next)); return; }
        auto& fields = doc->Object;
        fields.erase(std::remove_if(fields.begin(), fields.end(),
            [](const auto& field) { return field.first == "favorites"; }), fields.end());
        std::string current;
        if (!Read(source, current) || current != text || !WuiLayoutStore::SaveJson(source, doc->Dump(), &reason))
            Error = Wui::Tr("asset.favorites.cleanup", "Favorites were saved, but the old picker file could not be updated.") + " " + reason;
    }

    void RepairMissing()
    {
        if (Repair.valid())
        {
            if (Repair.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;
            Locations matches;
            try { matches = Repair.get(); }
            catch (const std::exception& e)
            {
                if (Revision == RepairRevision)
                    Fail(Wui::Tr("asset.favorites.searchFailed", "Could not locate moved favorites.") + " " + e.what());
                return;
            }
            if (Revision != RepairRevision) return;
            Document next = Data;
            bool changed = false;
            for (auto& entry : next.Entries)
            {
                if (!Missing.count(entry.Key)) continue;
                const auto id = Data.Identity(entry.Key);
                const auto match = matches.find(id);
                if (match == matches.end() || match->second.empty() || Index.count(Fold(match->second))) continue;
                if (UpdateAvailability(entry, Probe(entry.Key, ProbeMode::Fresh))) continue;
                if (Probe(match->second, ProbeMode::Fresh).Identity != id) continue;
                next.Replace(entry, match->second, id);
                changed = true;
            }
            if (changed) Commit(std::move(next));
            return;
        }
        if (Missing.empty() || Data.Identities.empty()) return;
        Locations wanted;
        for (const auto& key : Missing)
        {
            const auto id = Data.Identity(key);
            if (!id.IsValid()) continue;
            const auto [it, inserted] = wanted.emplace(id, key);
            if (!inserted) it->second.clear();
        }
        if (wanted.empty()) return;
        auto view = AssetSearch::Current();
        if (!view.Data || view.Pending || view.Failed ||
            (RepairGeneration == view.Generation && RepairRevision == Revision)) return;
        RepairGeneration = view.Generation;
        RepairRevision = Revision;
        try
        {
            Repair = std::async(std::launch::async,
                [data = std::move(view.Data), project = Assets, engine = Engine, ids = std::move(wanted)] {
                    return Locate(*data, project, engine, ids);
                });
        }
        catch (const std::exception& e)
        {
            Fail(Wui::Tr("asset.favorites.searchFailed", "Could not locate moved favorites.") + " " + e.what());
        }
    }

    void Check()
    {
        const char* layout = std::getenv("WLD_WUI_LAYOUT_PATH");
        if (Path.empty() || Assets != Paths::AssetRoot() || Project != Paths::ProjectDir() ||
            Engine != Paths::EngineContentRoot() || Layout != (layout ? layout : ""))
            Load();
        if (Data.Entries.empty() || !LoadError.empty() || Clock::now() < NextCheck) return;
        // Bounded checks include empty folders and deleted sprites, which cannot
        // be inferred from an incomplete or still-refreshing search snapshot.
        const auto count = std::min<size_t>(Data.Entries.size(), 32);
        std::unordered_set<std::string> checked;
        Ids discovered;
        for (size_t i = 0; i < count; ++i)
        {
            const auto& entry = Data.Entries[Cursor];
            Cursor = (Cursor + 1) % Data.Entries.size();
            const auto& file = Probe(entry.Key, checked.insert(FilePart(entry.Key)).second
                ? ProbeMode::IfModified : ProbeMode::Cached);
            const bool available = UpdateAvailability(entry, file);
            // A missing legacy item can be restored or receive a stable ID
            // after its first import. Remember that ID for subsequent moves.
            if (available && file.Identity.IsValid() && !Data.Identity(entry.Key).IsValid())
                discovered.emplace(entry.Key, file.Identity);
        }
        if (!discovered.empty() && !Pending && Error.empty())
        {
            Document next = Data;
            next.Identities.insert(discovered.begin(), discovered.end());
            Commit(std::move(next));
        }
        RepairMissing();
        NextCheck = Clock::now() + std::chrono::milliseconds(250);
    }
};

AssetFavoritesService::AssetFavoritesService() : m_Impl(std::make_unique<Impl>()) {}
AssetFavoritesService::~AssetFavoritesService() = default;

AssetFavoritesService& AssetFavoritesService::Get()
{
    static AssetFavoritesService instance;
    instance.m_Impl->Check();
    return instance;
}

uint64_t AssetFavoritesService::Revision() const { return m_Impl->Revision; }
const std::vector<FavoriteGroup>& AssetFavoritesService::Groups() const { return m_Impl->Data.Groups; }
const std::vector<FavoriteEntry>& AssetFavoritesService::Entries() const { return m_Impl->Data.Entries; }
const std::string& AssetFavoritesService::Error() const { return m_Impl->Error; }
bool AssetFavoritesService::MigrationPending() const { return m_Impl->Pending; }
bool AssetFavoritesService::Contains(const std::string& key) const { return m_Impl->Index.count(LookupKey(key)) != 0; }

bool AssetFavoritesService::Missing(const std::string& key) const
{
    const auto it = m_Impl->Index.find(LookupKey(key));
    return it == m_Impl->Index.end() || m_Impl->Missing.count(Entries()[it->second].Key) != 0;
}

bool AssetFavoritesService::ValidateTarget(const std::string& key, bool folder)
{
    auto& state = *m_Impl;
    if (state.Assets != Paths::AssetRoot() || state.Project != Paths::ProjectDir() ||
        state.Engine != Paths::EngineContentRoot()) return false;
    const auto requested = Clean(key);
    const auto it = state.Index.find(Fold(requested));
    if (it == state.Index.end()) return false;
    const auto& entry = state.Data.Entries[it->second];
    if (entry.Folder != folder) return false;
    if (requested != entry.Key)
    {
        // Lookup is case folded, but different mount spellings or a
        // case-sensitive directory can resolve to different physical files.
        std::error_code ec;
        if (!fs::equivalent(AssetSearch::DiskPath(FilePart(requested)),
            AssetSearch::DiskPath(FilePart(entry.Key)), ec)) return false;
    }
    return state.UpdateAvailability(entry, state.Probe(entry.Key, Impl::ProbeMode::Fresh));
}

bool AssetFavoritesService::Toggle(const std::string& key, bool folder)
{
    return Contains(key) ? Remove(key) : Add(key, folder);
}

bool AssetFavoritesService::Add(const std::string& key, bool folder, const std::string& group)
{
    return AddMany({{key, group, folder}});
}

bool AssetFavoritesService::AddMany(const std::vector<FavoriteEntry>& entries)
{
    auto& state = *m_Impl;
    Document next = state.Data;
    std::unordered_set<std::string> seen, checked;
    for (const auto& row : entries)
    {
        FavoriteEntry item {Clean(row.Key), row.Group, row.Folder};
        if (item.Key.empty() || (item.Folder && SpriteAt(item.Key) != std::string::npos)) return state.Fail(InvalidTarget());
        if (!item.Group.empty() && next.FindGroup(item.Group) == next.Groups.end()) return state.Fail(UnknownGroup());
        const auto folded = Fold(item.Key);
        const auto existing = state.Index.find(folded);
        if (existing != state.Index.end())
        {
            const auto& stored = state.Data.Entries[existing->second];
            if (stored.Folder != item.Folder) return state.Fail(InvalidTarget());
            const auto& file = state.Probe(stored.Key, checked.insert(FilePart(stored.Key)).second
                ? Impl::ProbeMode::Fresh : Impl::ProbeMode::Cached);
            if (!state.UpdateAvailability(stored, file)) return state.Fail(InvalidTarget());
            continue;
        }
        const auto& file = state.Probe(item.Key, checked.insert(FilePart(item.Key)).second
            ? Impl::ProbeMode::Fresh : Impl::ProbeMode::Cached);
        if (!file.Matches(item, {})) return state.Fail(InvalidTarget());
        if (!seen.insert(folded).second) continue;
        if (file.Identity.IsValid()) next.Identities[item.Key] = file.Identity;
        next.Entries.push_back(std::move(item));
    }
    return state.Commit(std::move(next));
}

bool AssetFavoritesService::Remove(const std::string& key) { return RemoveMany({key}); }

bool AssetFavoritesService::RemoveMany(const std::vector<std::string>& keys)
{
    auto& state = *m_Impl;
    Document next = state.Data;
    std::unordered_set<std::string> remove;
    for (const auto& key : keys) remove.insert(LookupKey(key));
    auto& entries = next.Entries;
    entries.erase(std::remove_if(entries.begin(), entries.end(), [&](const auto& entry) {
        if (!remove.count(Fold(entry.Key))) return false;
        next.Identities.erase(entry.Key);
        return true;
    }), entries.end());
    return state.Commit(std::move(next));
}

bool AssetFavoritesService::Move(const std::string& key, const std::string& group, size_t index)
{
    return MoveMany({key}, group, index);
}

bool AssetFavoritesService::MoveMany(const std::vector<std::string>& keys, const std::string& group, size_t index)
{
    auto& state = *m_Impl;
    Document next = state.Data;
    if (!group.empty() && next.FindGroup(group) == next.Groups.end()) return state.Fail(UnknownGroup());
    std::unordered_set<size_t> moved;
    std::vector<FavoriteEntry> selection;
    for (const auto& key : keys)
    {
        const auto it = state.Index.find(LookupKey(key));
        if (it == state.Index.end()) return state.Fail(UnknownEntry());
        if (!moved.insert(it->second).second) continue;
        selection.push_back(Entries()[it->second]);
        selection.back().Group = group;
    }
    auto& rows = next.Entries;
    rows.clear();
    for (size_t i = 0; i < Entries().size(); ++i)
        if (!moved.count(i)) rows.push_back(Entries()[i]);
    auto position = rows.end();
    for (auto it = rows.begin(); it != rows.end(); ++it)
    {
        if (it->Group != group) continue;
        if (!index) { position = it; break; }
        --index;
        position = it + 1;
    }
    rows.insert(position, selection.begin(), selection.end());
    return state.Commit(std::move(next));
}

std::string AssetFavoritesService::CreateGroup(const std::string& input)
{
    auto& state = *m_Impl;
    const auto name = GroupName(input);
    Document next = state.Data;
    if (!next.CanName(name)) { state.Fail(InvalidName()); return {}; }
    std::string id;
    do { id = FormatAssetId(GenerateAssetId()); } while (next.FindGroup(id) != next.Groups.end());
    next.Groups.push_back({id, name});
    return state.Commit(std::move(next)) ? id : std::string{};
}

bool AssetFavoritesService::RenameGroup(const std::string& id, const std::string& input)
{
    auto& state = *m_Impl;
    Document next = state.Data;
    auto it = next.FindGroup(id);
    if (it == next.Groups.end()) return state.Fail(UnknownGroup());
    const auto name = GroupName(input);
    if (!next.CanName(name, id)) return state.Fail(InvalidName());
    it->Name = name;
    return state.Commit(std::move(next));
}

bool AssetFavoritesService::RemoveGroup(const std::string& id)
{
    auto& state = *m_Impl;
    Document next = state.Data;
    auto it = next.FindGroup(id);
    if (it == next.Groups.end()) return state.Fail(UnknownGroup());
    next.Groups.erase(it);
    for (auto& entry : next.Entries)
        if (entry.Group == id) entry.Group.clear();
    return state.Commit(std::move(next));
}

bool AssetFavoritesService::MoveGroup(const std::string& id, size_t index)
{
    auto& state = *m_Impl;
    Document next = state.Data;
    auto it = next.FindGroup(id);
    if (it == next.Groups.end()) return state.Fail(UnknownGroup());
    auto group = *it;
    next.Groups.erase(it);
    next.Groups.insert(next.Groups.begin() + std::min(index, next.Groups.size()), std::move(group));
    return state.Commit(std::move(next));
}

bool AssetFavoritesService::Relink(const std::string& key, const std::string& replacement)
{
    auto& state = *m_Impl;
    const auto original = state.Index.find(LookupKey(key));
    if (original == state.Index.end()) return state.Fail(UnknownEntry());
    Document next = state.Data;
    auto& entry = next.Entries[original->second];
    auto target = Clean(replacement);
    if (target.empty()) return state.Fail(InvalidTarget());
    // Dropping a replacement atlas on a missing slice preserves its name.
    const auto sprite = SpriteAt(entry.Key);
    if (sprite != std::string::npos && SpriteAt(target) == std::string::npos)
    {
        if (!AssetSearch::Matches(target, ".watlas")) return state.Fail(InvalidTarget());
        target += entry.Key.substr(sprite);
    }
    const auto existing = state.Index.find(Fold(target));
    if (existing != state.Index.end() && existing->second != original->second) return state.Fail(Duplicate());
    if (entry.Folder && SpriteAt(target) != std::string::npos) return state.Fail(InvalidTarget());
    const auto& file = state.Probe(target, Impl::ProbeMode::Fresh);
    if (!file.Matches({target, entry.Group, entry.Folder}, {})) return state.Fail(InvalidTarget());
    next.Replace(entry, target, file.Identity);
    return state.Commit(std::move(next));
}

void AssetFavoritesService::Relocate(const fs::path& from, const fs::path& to)
{
    auto& state = *m_Impl;
    if (!state.Pending) state.Error = state.LoadError;
    if (Entries().empty()) return;
    const auto source = Logical(from), target = Logical(to);
    if (source.empty() || target.empty() || source == target) return;
    const auto folded = Fold(source);
    Document next = state.Data;
    bool changed = false;
    std::unordered_set<std::string> seen, checked;
    for (auto& entry : next.Entries)
    {
        const auto key = Fold(entry.Key);
        if (key == folded || key.rfind(folded + "/", 0) == 0 ||
            (SpriteAt(entry.Key) == folded.size() && key.rfind(folded + "#", 0) == 0))
        {
            const auto moved = target + entry.Key.substr(source.size());
            const auto& file = state.Probe(moved, checked.insert(FilePart(moved)).second
                ? Impl::ProbeMode::Fresh : Impl::ProbeMode::Cached);
            auto id = next.Identity(entry.Key);
            if (!id.IsValid()) id = file.Identity;
            next.Replace(entry, moved, id);
            changed = true;
        }
        if (!seen.insert(Fold(entry.Key)).second)
        {
            state.Fail(Duplicate());
            return;
        }
    }
    if (changed) state.Commit(std::move(next));
}
}
