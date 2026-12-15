#pragma once


#include "WUI/Common/EditorAssetTypes.h"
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
			if (assetType == "Material") return EditorAssetKind::Material;
			if (assetType == "SpriteAtlas" || assetType == "TextureAtlas" || assetType == "Atlas") return EditorAssetKind::SpriteAtlas;
			if (assetType == "SpriteAnimation" || assetType == "Animation2D") return EditorAssetKind::SpriteAnimation;
			if (assetType == "Tilemap" || assetType == "TileMap") return EditorAssetKind::Tilemap;
			if (assetType == "RuleTile" || assetType == "Rule" || assetType == "AutoTile" || assetType == "Rule Tile") return EditorAssetKind::RuleTile;
			if (assetType == "Curve" || assetType == "BezierCurve") return EditorAssetKind::Curve;
			if (assetType == "Sequence" || assetType == "LevelSequence" || assetType == "Level Sequence" || assetType == "WSequence") return EditorAssetKind::Sequence;
			if (assetType == "Cloth" || assetType == "WCloth") return EditorAssetKind::Cloth;
			if (assetType == "MotionMatching" || assetType == "MotionMatchingDB" || assetType == "WMM") return EditorAssetKind::MotionMatching;
			if (assetType == "PoseSpaceDeformer" || assetType == "Pose Space Deformer" || assetType == "PSD" || assetType == "WPSD")
				return EditorAssetKind::PoseSpaceDeformer;
			if (assetType == "AnimGraph" || assetType == "AnimationGraph" || assetType == "Animation Graph")
				return EditorAssetKind::AnimGraph;
			if (assetType == "Skeleton" || assetType == "WSkeleton") return EditorAssetKind::Skeleton;
			if (assetType == "AnimationClip" || assetType == "Animation Clip" || assetType == "WAnimationClip" || assetType == "Clip")
				return EditorAssetKind::AnimationClip;
			if (assetType == "PhysicsMaterial" || assetType == "PhysMat" || assetType == "PhysicalMaterial") return EditorAssetKind::PhysicsMaterial;
			if (assetType == "Shader" || assetType == "MaterialShader" || assetType == "Material Shader")
				return EditorAssetKind::Shader;
			if (assetType == "Model" || assetType == "Mesh" || assetType == "StaticMesh" || assetType == "WModel") return EditorAssetKind::Model;
			if (assetType == "ModelSource" || assetType == "glTF" || assetType == "GLTF" || assetType == "FBX" || assetType == "fbx")
				return EditorAssetKind::ModelSource;
			if (assetType == "Texture" || assetType == "Texture2D") return EditorAssetKind::Texture;
			if (assetType == "Script") return EditorAssetKind::Script;
			if (assetType == "Scene") return EditorAssetKind::Scene;
			if (assetType == "UiDocument" || assetType == "UIDocument"
				|| assetType == "UI Document")
				return EditorAssetKind::UiDocument;
			if (assetType == "VFX" || assetType == "Particle" || assetType == "VisualEffect" || assetType == "Effect")
				return EditorAssetKind::VFX;
			if (assetType == "BehaviorTree" || assetType == "BT" || assetType == "BehaviorTreeAsset")
				return EditorAssetKind::BehaviorTree;
			if (assetType == "Blackboard" || assetType == "BB" || assetType == "BlackboardAsset")
				return EditorAssetKind::Blackboard;
			if (assetType == "EQSQuery" || assetType == "EQS" || assetType == "EnvQuery" || assetType == "EQSAsset")
				return EditorAssetKind::EQSQuery;
			return EditorAssetKind::Unknown;
		}

		inline bool MatchesKind(EditorAssetKind kind, const std::filesystem::path& path)
		{
			switch (kind)
			{
				case EditorAssetKind::Material: return LowerExtension(path) == ".wmat";
				case EditorAssetKind::Shader: return LowerExtension(path) == ".slang";
				case EditorAssetKind::Model: return LowerExtension(path) == ".wmodel";
				case EditorAssetKind::ModelSource:
				{
					const std::string extension = LowerExtension(path);
					return extension == ".gltf" || extension == ".glb" || extension == ".obj" || extension == ".fbx";
				}
				case EditorAssetKind::TextureSource:
				{
					const std::string extension = LowerExtension(path);
					return extension == ".png" || extension == ".jpg" || extension == ".jpeg"
						|| extension == ".tga" || extension == ".bmp";
				}
				case EditorAssetKind::TextureAsset: return LowerExtension(path) == ".wtex";
				case EditorAssetKind::Script:
				{
					const std::string extension = LowerExtension(path);
					return extension == ".lua" || extension == ".luau";
				}
				case EditorAssetKind::Scene: return LowerExtension(path) == ".wlevel";
				case EditorAssetKind::UiDocument: return LowerExtension(path) == ".wui";
				case EditorAssetKind::SpriteAtlas: return LowerExtension(path) == ".watlas";
				case EditorAssetKind::SpriteAnimation: return LowerExtension(path) == ".wanim";
				case EditorAssetKind::Tilemap: return LowerExtension(path) == ".wtilemap";
				case EditorAssetKind::RuleTile: return LowerExtension(path) == ".wruletile";
				case EditorAssetKind::Curve: return LowerExtension(path) == ".wcurve";
				case EditorAssetKind::Sequence: return LowerExtension(path) == ".wseq";
				case EditorAssetKind::Cloth: return LowerExtension(path) == ".wcloth";
				case EditorAssetKind::MotionMatching: return LowerExtension(path) == ".wmm";
				case EditorAssetKind::PoseSpaceDeformer: return LowerExtension(path) == ".wpsd";
				case EditorAssetKind::AnimGraph: return LowerExtension(path) == ".wanimgraph";
				case EditorAssetKind::Skeleton: return LowerExtension(path) == ".wskeleton";
				case EditorAssetKind::AnimationClip: return LowerExtension(path) == ".wclip";
				case EditorAssetKind::PhysicsMaterial: return LowerExtension(path) == ".wphysmat";
				case EditorAssetKind::VFX: return LowerExtension(path) == ".wvfx" || LowerExtension(path) == ".wparticle";
				case EditorAssetKind::BehaviorTree: return LowerExtension(path) == ".wbt" || LowerExtension(path) == ".wbehaviortree";
				case EditorAssetKind::Blackboard: return LowerExtension(path) == ".wbb" || LowerExtension(path) == ".wblackboard";
				case EditorAssetKind::EQSQuery: return LowerExtension(path) == ".weqs" || LowerExtension(path) == ".weqsquery";
				default: return false;
			}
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
						std::string rel = root.IsEngineContent ? ("engine/" + relative.generic_string()) : relative.generic_string();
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
				std::chrono::steady_clock::time_point Stamp {};
				std::vector<std::string> Paths;
				std::future<std::vector<std::string>> PendingScan;
				bool Loaded = false;
				bool Scanning = false;
				bool Dirty = false;
			};

			inline std::map<EditorAssetKind, CatalogCacheEntry>& PathsCache()
			{
				static std::map<EditorAssetKind, CatalogCacheEntry> cache;
				return cache;
			}

			struct DirCacheEntry
			{
				std::chrono::steady_clock::time_point Stamp {};
				std::vector<std::string> Dirs;
				std::future<std::vector<std::string>> PendingScan;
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
			for (auto& [kind, entry] : Detail::PathsCache())
			{
				(void)kind;
				entry.Dirty = true;
			}
			Detail::DirsCache().Dirty = true;
		}

		inline const std::vector<std::string>& PathsFor(EditorAssetKind kind, double ttlSeconds = 10.0)
		{
			using Clock = std::chrono::steady_clock;
			auto& entry = Detail::PathsCache()[kind];
			if (entry.Scanning && entry.PendingScan.valid()
				&& entry.PendingScan.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready)
			{
				entry.Paths = entry.PendingScan.get();
				entry.Stamp = Clock::now();
				entry.Scanning = false;
				entry.Loaded = true;
			}
			if (!entry.Loaded)
			{
				entry.Paths = Scan(kind);
				entry.Stamp = Clock::now();
				entry.Loaded = true;
				entry.Dirty = false;
				return entry.Paths;
			}
			const double elapsed = std::chrono::duration<double>(Clock::now() - entry.Stamp).count();
			if ((entry.Dirty || elapsed > ttlSeconds) && !entry.Scanning)
			{
				const std::filesystem::path primaryRoot = World::Paths::AssetRoot();
				const std::filesystem::path engineRoot = World::Paths::EngineContentRoot();
				entry.Dirty = false;
				entry.Scanning = true;
				entry.PendingScan = std::async(std::launch::async, [kind, primaryRoot, engineRoot]() {
					return ScanRoots(kind, primaryRoot, engineRoot);
				});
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
				dirs.push_back(relative.generic_string());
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
			if (cache.Scanning && cache.PendingScan.valid()
				&& cache.PendingScan.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready)
			{
				cache.Dirs = cache.PendingScan.get();
				cache.Stamp = Clock::now();
				cache.Scanning = false;
				cache.Loaded = true;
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
				cache.PendingScan = std::async(std::launch::async, [root]() {
					return ScanDirsInRoot(root);
				});
			}
			return cache.Dirs;
		}
	}
}

