#pragma once

#include "WUI/Common/EditorAssetTypes.h"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace World::Editor::AssetSearch
{
    struct Slice
    {
        std::string Name;
        float X = 0, Y = 0, W = 0, H = 0;
    };
    struct File
    {
        std::string Path, Name, Folder, Extension, Search, Texture, Source;
        std::vector<Slice> Slices;
        std::int64_t Stamp = 0;
        std::uintmax_t Size = 0;
        int Width = 0, Height = 0;
        bool Engine = false;
        EditorAssetKind Kind = EditorAssetKind::Unknown;
    };
    struct Choice
    {
        std::string Path, Sprite, Name, Source;
        bool Local = false;
        std::string Key() const { return Sprite.empty() ? Path : Path + "#" + Sprite; }
    };
    struct SearchRow
    {
        size_t FileIndex;
        Choice Item;
        std::string FoldedName;
        size_t SliceIndex = std::string::npos; // Index into Files[FileIndex].Slices for sub-images.
    };
    struct Snapshot
    {
        std::vector<File> Files;
        std::vector<SearchRow> Rows;
        std::unordered_map<std::string, size_t> Lookup;
        const File* Find(const std::string& path) const;
    };
    struct View
    {
        std::shared_ptr<const Snapshot> Data;
        bool Pending = false, Failed = false;
        uint64_t Generation = 0;
    };
    View Current();
    void Invalidate();
    std::string Lower(std::string value);
    // Map legacy authoring prefixes for lookups without rewriting the source field.
    std::string LogicalPath(std::string value);
    bool Matches(const std::string& path, const std::string& suffixes);
    std::filesystem::path DiskPath(const std::string& logical);
    bool Normalize(std::string& logical, bool allowEngine);
}
