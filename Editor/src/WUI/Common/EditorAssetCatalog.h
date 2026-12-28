#pragma once


#include "WUI/Common/EditorAssetTypes.h"
#include "WUI/Common/AssetSearchIndex.h"
#include "World/Utils/Paths.h"

#include <algorithm>
#include <chrono>
#include <future>
#include <map>
#include <string>
#include <vector>
#include <unordered_set>

namespace World
{
	namespace Editor::AssetCatalog
	{
		inline EditorAssetKind KindForName(const std::string& assetType)
		{
			const auto* definition = AssetDefinitionForName(assetType);
			return definition ? definition->Type.Kind : EditorAssetKind::Unknown;
		}

		inline bool MatchesKind(EditorAssetKind kind, const std::filesystem::path& path)
		{
			return kind != EditorAssetKind::Unknown && kind != EditorAssetKind::Folder
				&& DescribeAssetType(path, false).Kind == kind;
		}

		inline std::vector<std::string> ScanRoots(EditorAssetKind kind,
			const std::filesystem::path& primaryRoot, const std::filesystem::path& engineRoot)
		{
			std::vector<std::string> paths;
			if (kind == EditorAssetKind::Unknown || kind == EditorAssetKind::Folder)
				return paths;
			std::error_code ec;
			struct SearchRoot
			{
				std::filesystem::path Path;
				bool IsEngineContent = false;
			};
			std::vector<SearchRoot> searchRoots;
			if (!primaryRoot.empty() && std::filesystem::exists(primaryRoot, ec))
				searchRoots.push_back({ primaryRoot, false });

			if (!engineRoot.empty() && std::filesystem::exists(engineRoot, ec))
				searchRoots.push_back({ engineRoot, true });

			if (searchRoots.empty())
				return paths;

			std::unordered_set<std::string> seen;
			for (const auto& root : searchRoots)
			{
				std::error_code iterEc;
				for (const std::filesystem::directory_entry& entry : std::filesystem::recursive_directory_iterator(root.Path,
					std::filesystem::directory_options::skip_permission_denied, iterEc))
				{
					if (iterEc)
						break;
					std::error_code entryEc;
					if (!entry.is_regular_file(entryEc) || !MatchesKind(kind, entry.path()))
						continue;
					const std::filesystem::path relative = std::filesystem::relative(entry.path(), root.Path, entryEc);
					if (!entryEc && !relative.empty())
					{
						std::string rel = root.IsEngineContent ? ("engine/" + relative.generic_u8string()) : relative.generic_u8string();
						if (!seen.count(rel))
						{
							seen.insert(rel);
							paths.push_back(rel);
						}
					}
				}
			}
			std::sort(paths.begin(), paths.end());
			return paths;
		}

		inline std::vector<std::string> Scan(EditorAssetKind kind)
		{
			return ScanRoots(kind, World::Paths::AssetRoot(), World::Paths::EngineContentRoot());
		}

		namespace Detail
		{
			struct CatalogCacheEntry
			{
				uint64_t Generation = 0;
				std::vector<std::string> Paths;
			};

			struct DirCacheEntry
			{
				std::chrono::steady_clock::time_point Stamp {};
				std::vector<std::string> Dirs;
				std::future<std::vector<std::string>> PendingScan;
				std::filesystem::path Root, ScanningRoot;
				bool Loaded = false;
				bool Scanning = false;
				bool Dirty = false;
			};

			inline DirCacheEntry& DirsCache()
			{
				static DirCacheEntry cache;
				return cache;
			}
		}

		inline void InvalidateAll()
		{
			AssetSearch::Invalidate();
			Detail::DirsCache().Dirty = true;
		}

		inline const std::vector<std::string>& PathsFor(EditorAssetKind kind, double = 10.0)
		{
			static std::map<EditorAssetKind, Detail::CatalogCacheEntry> cache;
			auto& entry = cache[kind];
			const auto view = AssetSearch::Current();
			if (view.Generation != entry.Generation)
			{
				entry.Paths.clear();
				if (view.Data)
					for (const auto& file : view.Data->Files)
						if (kind != EditorAssetKind::Unknown && file.Kind == kind)
							entry.Paths.push_back(file.Path);
				std::sort(entry.Paths.begin(), entry.Paths.end());
				entry.Generation = view.Generation;
			}
			return entry.Paths;
		}

		inline const std::vector<std::string>& PathsForName(const std::string& assetType, double ttlSeconds = 10.0)
		{
			return PathsFor(KindForName(assetType), ttlSeconds);
		}

		inline std::vector<std::string> ScanDirsInRoot(const std::filesystem::path& root)
		{
			std::vector<std::string> dirs;
			std::error_code ec;
			if (root.empty() || !std::filesystem::exists(root, ec))
				return dirs;
			for (const std::filesystem::directory_entry& entry : std::filesystem::recursive_directory_iterator(root,
				std::filesystem::directory_options::skip_permission_denied, ec))
			{
				std::error_code itemError;
				if (!entry.is_directory(itemError))
					continue;
				const std::filesystem::path relative = std::filesystem::relative(entry.path(), root, itemError);
				if (itemError || relative.empty())
					continue;
				dirs.push_back(relative.generic_u8string());
			}
			std::sort(dirs.begin(), dirs.end());
			return dirs;
		}

		inline std::vector<std::string> ScanDirs()
		{
			return ScanDirsInRoot(World::Paths::AssetRoot());
		}

		inline const std::vector<std::string>& Dirs(double ttlSeconds = 10.0)
		{
			using Clock = std::chrono::steady_clock;
			auto& cache = Detail::DirsCache();
			if (cache.Root != World::Paths::AssetRoot())
			{
				cache.Root = World::Paths::AssetRoot();
				cache.Loaded = false;
				cache.Dirs.clear();
			}
			if (cache.Scanning && cache.PendingScan.valid()
				&& cache.PendingScan.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready)
			{
				auto fresh = cache.PendingScan.get();
				cache.Scanning = false;
				if (cache.Root == cache.ScanningRoot && !cache.Dirty)
				{
					cache.Dirs = std::move(fresh);
					cache.Stamp = Clock::now();
					cache.Loaded = true;
				}
			}
			if (!cache.Loaded)
			{
				cache.Dirs = ScanDirs();
				cache.Stamp = Clock::now();
				cache.Loaded = true;
				cache.Dirty = false;
				return cache.Dirs;
			}
			const double elapsed = std::chrono::duration<double>(Clock::now() - cache.Stamp).count();
			if ((cache.Dirty || elapsed > ttlSeconds) && !cache.Scanning)
			{
				const std::filesystem::path root = World::Paths::AssetRoot();
				cache.Dirty = false;
				cache.Scanning = true;
				cache.ScanningRoot = root;
				cache.PendingScan = std::async(std::launch::async, [root]() {
					return ScanDirsInRoot(root);
				});
			}
			return cache.Dirs;
		}
	}
}
