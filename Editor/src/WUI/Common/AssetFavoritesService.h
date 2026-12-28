#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace World::Editor
{
    struct FavoriteGroup
    {
        std::string Id, Name;
    };

    struct FavoriteEntry
    {
        std::string Key, Group;
        bool Folder = false;
    };

    // Shared by the editor's UI thread, including detached windows. Get checks
    // the active workspace. Do not hold row references across edits or reloads.
    class AssetFavoritesService
    {
    public:
        static AssetFavoritesService& Get();
        uint64_t Revision() const;
        const std::vector<FavoriteGroup>& Groups() const;
        const std::vector<FavoriteEntry>& Entries() const;
        bool Contains(const std::string& key) const;
        bool Toggle(const std::string& key, bool folder = false);
        bool Add(const std::string& key, bool folder = false, const std::string& group = {});
        bool AddMany(const std::vector<FavoriteEntry>& entries);
        bool Remove(const std::string& key);
        bool RemoveMany(const std::vector<std::string>& keys);
        // Index is relative to the group's remaining entries after removal.
        bool Move(const std::string& key, const std::string& group, size_t index);
        bool MoveMany(const std::vector<std::string>& keys, const std::string& group, size_t index);
        std::string CreateGroup(const std::string& name);
        bool RenameGroup(const std::string& id, const std::string& name);
        bool RemoveGroup(const std::string& id);
        bool MoveGroup(const std::string& id, size_t index);
        bool Relink(const std::string& key, const std::string& replacement);
        // Missing is cached for list rendering. Before consuming a favorite,
        // verify the stored target on disk, even if size and timestamp match.
        bool Missing(const std::string& key) const;
        bool ValidateTarget(const std::string& key, bool folder = false);
        void Relocate(const std::filesystem::path& from, const std::filesystem::path& to);
        const std::string& Error() const;
        // While true the picker must not overwrite unmigrated favorites.
        bool MigrationPending() const;

    private:
        AssetFavoritesService();
        ~AssetFavoritesService();
        struct Impl;
        std::unique_ptr<Impl> m_Impl;
    };
}
