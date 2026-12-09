#include "wldpch.h"
#include "WUI/Common/TextureRefCatalog.h"

#include "WUI/Panels/TextureSettingsPanel.h"

#include "World/Renderer/MaterialLibrary.h"
#include "World/Renderer/Texture/TextureImportSettings.h"
#include "World/Utils/Paths.h"
#include "World/WUI/WuiLocalization.h"

#include <algorithm>
#include <chrono>
#include <cctype>
#include <cstdint>
#include <future>
#include <map>
#include <unordered_map>

namespace World
{
	namespace Editor
	{
		namespace
		{
			constexpr double kCatalogTtlSeconds = 1.5;

			double WallClockSeconds()
			{
				return std::chrono::duration<double>(
					std::chrono::steady_clock::now().time_since_epoch()).count();
			}

			std::string LowerExtension(const std::string& path)
			{
				const size_t dot = path.find_last_of('.');
				if (dot == std::string::npos)
					return {};
				std::string extension = path.substr(dot);
				std::transform(extension.begin(), extension.end(), extension.begin(),
					[](unsigned char character) { return static_cast<char>(std::tolower(character)); });
				return extension;
			}

			bool IsTextureSourceExtension(const std::string& extension)
			{
				return extension == ".png" || extension == ".jpg" || extension == ".jpeg"
					|| extension == ".tga" || extension == ".bmp";
			}

			void AppendBadge(std::string& tokens, const char* token)
			{
				if (!tokens.empty())
					tokens += ',';
				tokens += token;
			}

			void ResolveTextureRootAndRelInRoots(const std::string& normalized,
				const std::filesystem::path& contentDir, const std::filesystem::path& engineDir,
				std::filesystem::path& outRoot, std::string& outRel)
			{
				if (normalized.rfind("engine/", 0) == 0)
				{
					outRoot = engineDir;
					outRel = normalized.substr(7);
					return;
				}
				outRoot = contentDir;
				outRel = normalized;
			}

			//
			void AddBadgesInRoots(TextureRefFacts& facts, const std::string& normalized,
				const std::filesystem::path& contentDir, const std::filesystem::path& engineDir)
			{
				if (!facts.Known)
					return;
				AppendBadge(facts.Badges, facts.IsAsset ? "asset" : "source");
				if (facts.IsAsset)
				{
					if (!facts.AssetExists)
						AppendBadge(facts.Badges, "missing");
					else if (!facts.Readable)
						AppendBadge(facts.Badges, "unreadable");
					else
					{
						if (facts.Container)
							AppendBadge(facts.Badges, "container");
						else if (facts.Legacy)
							AppendBadge(facts.Badges, "legacy");
						if (!facts.SourceExists)
							AppendBadge(facts.Badges, "missing-source");
					}
				}
				else if (!facts.SourceExists)
					AppendBadge(facts.Badges, "missing");

				const bool judgeArtifact = facts.IsAsset
					? (facts.AssetExists && facts.Readable) : facts.SourceExists;
				if (!judgeArtifact)
					return;
				std::filesystem::path artifactRoot;
				std::string artifactRel;
				ResolveTextureRootAndRelInRoots(normalized, contentDir, engineDir, artifactRoot, artifactRel);
				switch (InspectTextureArtifact(artifactRoot, artifactRel, nullptr).State)
				{
					case TextureArtifactState::Fresh: AppendBadge(facts.Badges, "baked"); break;
					case TextureArtifactState::Stale: AppendBadge(facts.Badges, "stale"); break;
					case TextureArtifactState::NoArtifact: AppendBadge(facts.Badges, "unbaked"); break;
					case TextureArtifactState::Invalid: AppendBadge(facts.Badges, "unreadable"); break;
					case TextureArtifactState::NoSource: break;
				}
			}

			struct AsyncCatalogSnapshot
			{
				std::vector<TextureRefEntry> Entries;
				uint64_t Generation = 0;
			};

			struct EntryCache
			{
				std::vector<TextureRefEntry> Entries;
				std::unordered_map<std::string, size_t> IndexByValue;
				double Stamp = -1.0;
				bool HasSnapshot = false;
				bool ScanRunning = false;
				uint64_t Generation = 1;
				std::future<AsyncCatalogSnapshot> Future;
			};

			EntryCache& Cache()
			{
				static EntryCache cache;
				return cache;
			}

			void RebuildEntryIndex(EntryCache& cache)
			{
				cache.IndexByValue.clear();
				cache.IndexByValue.reserve(cache.Entries.size());
				for (size_t i = 0; i < cache.Entries.size(); ++i)
					cache.IndexByValue.emplace(cache.Entries[i].Value, i);
			}

			struct FactsCacheEntry
			{
				double Stamp = -1.0;
				TextureRefFacts Facts;
			};

			std::unordered_map<std::string, FactsCacheEntry>& FactsCache()
			{
				static std::unordered_map<std::string, FactsCacheEntry> cache;
				return cache;
			}

			struct TextCacheEntry
			{
				double Stamp = -1.0;
				std::string Text;
			};

			std::unordered_map<std::string, TextCacheEntry>& DocCache()
			{
				static std::unordered_map<std::string, TextCacheEntry> cache;
				return cache;
			}

			std::unordered_map<std::string, TextCacheEntry>& WarningCache()
			{
				static std::unordered_map<std::string, TextCacheEntry> cache;
				return cache;
			}

			static TextureRefFacts ComputeFactsInRoots(const std::string& logical,
				const std::filesystem::path& contentDir, const std::filesystem::path& engineDir)
			{
				TextureRefFacts facts;
				if (logical.empty())
					return facts;
				facts.Known = true;
				const std::string normalized = MaterialLibrary::NormalizePath(logical);
				const std::filesystem::path declared(normalized);
				facts.InContentRoot = !declared.is_absolute() && !declared.has_root_name();
				for (const std::filesystem::path& part : declared)
					if (part == "..")
						facts.InContentRoot = false;
				facts.IsAsset = IsTextureAssetPath(normalized);
				std::filesystem::path root;
				std::string relPath;
				ResolveTextureRootAndRelInRoots(normalized, contentDir, engineDir, root, relPath);
				const std::filesystem::path file = declared.is_absolute() ? declared : root / std::filesystem::path(relPath);
				std::error_code fileError;
				if (facts.IsAsset)
				{
					facts.AssetExists = std::filesystem::is_regular_file(file, fileError);
					if (!facts.AssetExists)
						return facts;
					const TextureAssetDocument document = LoadTextureAssetDocument(root, relPath);
					facts.Container = document.Container;
					facts.Legacy = document.Exists && !document.Container;
					facts.Readable = document.Valid;
					if (!document.Valid)
					{
						facts.Error = document.Error;
						return facts;
					}
					TextureSourceResolution resolution;
					if (!ResolveTextureSource(root, relPath, document.Settings, resolution))
					{
						facts.Error = resolution.Error;
						facts.Legacy = true;
						return facts;
					}
					facts.Embedded = resolution.Embedded;
					facts.Source = resolution.BytesLogical;
					facts.ImportSource = resolution.ImportSourceLogical;
					std::error_code sourceErrorCode;
					facts.SourceExists = resolution.Embedded
						|| (!resolution.BytesLogical.empty() && std::filesystem::is_regular_file(
							root / std::filesystem::path(resolution.BytesLogical), sourceErrorCode));
					return facts;
				}
				facts.Source = normalized;
				facts.SourceExists = std::filesystem::is_regular_file(file, fileError);
				return facts;
			}

			static TextureRefFacts DescribeFactsInRoots(const std::string& logical,
				const std::filesystem::path& contentDir, const std::filesystem::path& engineDir)
			{
				TextureRefFacts facts = ComputeFactsInRoots(logical, contentDir, engineDir);
				if (!facts.Known)
					return facts;
				const std::string normalized = MaterialLibrary::NormalizePath(logical);
				AddBadgesInRoots(facts, normalized, contentDir, engineDir);
				facts.State = Wui::WuiTexturePickerDeriveState(normalized, facts.Badges);
				return facts;
			}

			bool HasAssetWithSameStem(const std::vector<TextureRefEntry>& entries, const std::string& logical)
			{
				const std::filesystem::path source(logical);
				for (const TextureRefEntry& entry : entries)
				{
					if (!IsTextureAssetPath(entry.Value))
						continue;
					const std::filesystem::path asset(entry.Value);
					if (asset.parent_path().generic_string() == source.parent_path().generic_string()
						&& asset.stem().string() == source.stem().string())
						return true;
				}
				return false;
			}

			std::vector<TextureRefEntry> BuildEntriesInRoots(
				const std::filesystem::path& contentDir, const std::filesystem::path& engineDir)
			{
				std::vector<TextureRefEntry> entries;
				std::error_code ec;
				std::vector<std::string> assetPaths;
				std::vector<std::string> sourcePaths;
				const auto scanRoot = [&](const std::filesystem::path& scanDir, const std::string& prefix)
				{
					std::error_code scanEc;
					if (!std::filesystem::exists(scanDir, scanEc))
						return;
					for (const std::filesystem::directory_entry& entry : std::filesystem::recursive_directory_iterator(scanDir,
						std::filesystem::directory_options::skip_permission_denied, scanEc))
					{
						if (!entry.is_regular_file(scanEc))
							continue;
						const std::string extension = LowerExtension(entry.path().generic_string());
						const bool asset = extension == ".wtex";
						if (!asset && !IsTextureSourceExtension(extension))
							continue;
						const std::filesystem::path relative = std::filesystem::relative(entry.path(), scanDir, scanEc);
						if (scanEc)
							continue;
						const std::string logical = MaterialLibrary::NormalizePath(prefix + relative.generic_string());
						(asset ? assetPaths : sourcePaths).push_back(logical);
					}
				};
				scanRoot(contentDir, "");
				scanRoot(engineDir, "engine/");
				std::sort(assetPaths.begin(), assetPaths.end());
				std::sort(sourcePaths.begin(), sourcePaths.end());

				for (const std::string& logical : assetPaths)
				{
					const TextureRefFacts facts = DescribeFactsInRoots(logical, contentDir, engineDir);
					TextureRefEntry entry;
					entry.Value = logical;
					entry.Label = logical;
					entry.Badges = facts.Badges;
					const std::string sourceName =
						std::filesystem::path(facts.ImportSource).filename().string();
					if (!sourceName.empty()
						&& sourceName != std::filesystem::path(logical).filename().string())
						entry.Label += " (" + sourceName + ")";
					entries.push_back(std::move(entry));
				}

				for (const std::string& logical : sourcePaths)
				{
					if (HasAssetWithSameStem(entries, logical))
						continue;
					const TextureRefFacts facts = DescribeFactsInRoots(logical, contentDir, engineDir);
					TextureRefEntry entry;
					entry.Value = logical;
					entry.Label = logical;
					entry.Badges = facts.Badges;
					entries.push_back(std::move(entry));
				}
				std::sort(entries.begin(), entries.end(),
					[](const TextureRefEntry& left, const TextureRefEntry& right)
					{
						return left.Value < right.Value;
					});
				return entries;
			}

			void PrewarmTextureRefEntriesAsync()
			{
				EntryCache& cache = Cache();
				if (cache.HasSnapshot || cache.ScanRunning)
					return;
				const uint64_t gen = cache.Generation;
				const std::filesystem::path contentDir = ContentRootPath();
				const std::filesystem::path engineDir = World::Paths::EngineContentRoot();
				cache.ScanRunning = true;
				cache.Future = std::async(std::launch::async,
					[gen, contentDir, engineDir]() -> AsyncCatalogSnapshot
					{
						return AsyncCatalogSnapshot { BuildEntriesInRoots(contentDir, engineDir), gen };
					});
			}
		}

		std::filesystem::path ContentRootPath()
		{
			return World::Paths::AssetRoot();
		}

		TextureRefFacts TextureRefFactsFor(const std::string& logical)
		{
			return DescribeTextureRef(logical);
		}

		TextureRefFacts DescribeTextureRef(const std::string& logical)
		{
			if (logical.empty())
				return TextureRefFacts {};
			const std::string normalized = MaterialLibrary::NormalizePath(logical);
			const double now = WallClockSeconds();
			auto& cache = FactsCache();
			const auto it = cache.find(normalized);
			if (it != cache.end() && it->second.Stamp >= 0.0 && now - it->second.Stamp < kCatalogTtlSeconds)
				return it->second.Facts;
			TextureRefFacts computed = DescribeFactsInRoots(normalized, ContentRootPath(), World::Paths::EngineContentRoot());
			cache[normalized] = FactsCacheEntry { now, computed };
			return computed;
		}

		const std::vector<TextureRefEntry>& TextureRefEntries()
		{
			using namespace std::chrono_literals;
			EntryCache& cache = Cache();
			const double now = WallClockSeconds();
			if (cache.ScanRunning && cache.Future.valid()
				&& cache.Future.wait_for(0ms) == std::future_status::ready)
			{
				AsyncCatalogSnapshot snap = cache.Future.get();
				cache.ScanRunning = false;
				if (snap.Generation == cache.Generation)
				{
					cache.Entries = std::move(snap.Entries);
					RebuildEntryIndex(cache);
					cache.Stamp = now;
					cache.HasSnapshot = true;
				}
			}
			if (cache.HasSnapshot && cache.Stamp >= 0.0 && now - cache.Stamp < kCatalogTtlSeconds)
				return cache.Entries;
			if (!cache.HasSnapshot)
			{
				if (cache.ScanRunning && cache.Future.valid())
				{
					AsyncCatalogSnapshot snap = cache.Future.get();
					cache.ScanRunning = false;
					if (snap.Generation == cache.Generation)
					{
						cache.Entries = std::move(snap.Entries);
						RebuildEntryIndex(cache);
						cache.Stamp = now;
						cache.HasSnapshot = true;
					}
				}
				if (!cache.HasSnapshot)
				{
					cache.Stamp = now;
					cache.Entries = BuildEntriesInRoots(ContentRootPath(), World::Paths::EngineContentRoot());
					RebuildEntryIndex(cache);
					cache.HasSnapshot = true;
				}
				return cache.Entries;
			}
			if (!cache.ScanRunning)
			{
				const uint64_t gen = cache.Generation;
				const std::filesystem::path contentDir = ContentRootPath();
				const std::filesystem::path engineDir = World::Paths::EngineContentRoot();
				cache.ScanRunning = true;
				cache.Future = std::async(std::launch::async,
					[gen, contentDir, engineDir]() -> AsyncCatalogSnapshot
					{
						return AsyncCatalogSnapshot { BuildEntriesInRoots(contentDir, engineDir), gen };
					});
			}
			return cache.Entries;
		}

		void InvalidateTextureRefCatalog()
		{
			EntryCache& cache = Cache();
			++cache.Generation;
			cache.Stamp = -1.0;
			cache.HasSnapshot = false;
			FactsCache().clear();
			DocCache().clear();
			WarningCache().clear();
		}

		Wui::WuiTexturePickerOptions TexturePickerOptions(const std::string& value, const std::string& label,
			const std::string& idPrefix, const std::string& droppedValue, bool readOnly,
			bool includeAllEntries)
		{
			Wui::WuiTexturePickerOptions options;
			options.Label = label;
			options.IdPrefix = idPrefix;
			options.AllowReveal = false;
			const TextureRefFacts facts = DescribeTextureRef(value);
			if (includeAllEntries)
			{
				const std::vector<TextureRefEntry>& entries = TextureRefEntries();
				options.Entries.reserve(entries.size());
				for (const TextureRefEntry& entry : entries)
					options.Entries.push_back(Wui::WuiTexturePickerEntry { entry.Value, entry.Label, entry.Badges });
			}
			else
			{
				PrewarmTextureRefEntriesAsync();
				if (!value.empty())
				{
					EntryCache& cache = Cache();
					if (cache.HasSnapshot)
					{
						const auto it = cache.IndexByValue.find(MaterialLibrary::NormalizePath(value));
						if (it != cache.IndexByValue.end() && it->second < cache.Entries.size())
						{
							const TextureRefEntry& entry = cache.Entries[it->second];
							options.Entries.push_back(Wui::WuiTexturePickerEntry { entry.Value, entry.Label, entry.Badges });
						}
					}
					else if (facts.AssetExists || facts.SourceExists)
					{
						const std::string normalized = MaterialLibrary::NormalizePath(value);
						std::string entryLabel = normalized;
						const std::string sourceName =
							std::filesystem::path(facts.ImportSource).filename().string();
						if (!sourceName.empty()
							&& sourceName != std::filesystem::path(normalized).filename().string())
							entryLabel += " (" + sourceName + ")";
						options.Entries.push_back(Wui::WuiTexturePickerEntry { normalized, std::move(entryLabel), facts.Badges });
					}
				}
			}
			options.Badges = facts.Badges;
			options.State = facts.State;
			options.ImportSourceName = std::filesystem::path(facts.ImportSource).filename().string();
			options.NoneLabel = Wui::Tr("panel.material.texture_none", "(none)");
			options.DroppedValue = droppedValue;
			options.ReadOnly = readOnly;
			return options;
		}

		std::string NormalizeTextureChoice(const std::string& logical, std::string* outNote)
		{
			if (outNote)
				outNote->clear();
			if (logical.empty())
				return logical;
			const std::string normalized = MaterialLibrary::NormalizePath(logical);
			if (IsTextureAssetPath(normalized))
				return normalized;
			if (!IsTextureSourceExtension(LowerExtension(normalized)))
				return normalized;
			std::string assetLogical;
			bool created = false;
			std::string error;
			if (!EnsureTextureAssetForSource(ContentRootPath(), normalized, &assetLogical, &created, error))
			{
				if (outNote)
					*outNote = Wui::TrFormat("panel.material.status.texture_import_failed",
						"Could not import this image as a texture asset: {detail}",
						{ { "detail", error } });
				WLD_CORE_WARN("[material-ui] texture import failed for '{0}': {1}", normalized, error);
				return normalized;
			}
			if (outNote && created)
				*outNote = Wui::TrFormat("panel.material.status.texture_imported",
					"Imported {source} as a single-file texture asset: {asset}",
					{ { "source", normalized }, { "asset", assetLogical } });
			if (created)
				WLD_CORE_INFO("[material-ui] assigned source '{0}' -> imported container '{1}'", normalized,
					assetLogical);
			return assetLogical;
		}

		std::string TextureRefDoc(const std::string& logical)
		{
			if (logical.empty())
				return {};
			const std::string normalized = MaterialLibrary::NormalizePath(logical);
			const double now = WallClockSeconds();
			auto& docCache = DocCache();
			const auto cached = docCache.find(normalized);
			if (cached != docCache.end() && cached->second.Stamp >= 0.0 && now - cached->second.Stamp < kCatalogTtlSeconds)
				return cached->second.Text;
			const TextureRefFacts info = TextureRefFactsFor(logical);
			std::string doc = Wui::Tr("panel.material.texture.ref.tooltip", "Referenced texture: ") + logical;
			if (info.IsAsset)
			{
				if (info.Embedded)
				{
					doc += "\n" + Wui::TrFormat("panel.material.texture.ref.asset_embedded",
						"Single-file texture asset: {asset} — import settings and source bytes live in this "
						"one file",
						{ { "asset", logical } });
					if (!info.ImportSource.empty())
						doc += "\n" + Wui::TrFormat("panel.material.texture.ref.asset_import_source",
							"Import source on disk (optional): {source}",
							{ { "source", info.ImportSource } });
				}
				else
				{
					const std::string source = info.Source.empty()
						? Wui::Tr("panel.material.texture.ref.source_none", "(no source image)")
						: info.Source;
					doc += "\n" + Wui::TrFormat("panel.material.texture.ref.asset_source",
						"Texture asset → source image: {asset} → {source}",
						{ { "asset", logical }, { "source", source } });
				}
				if (!info.AssetExists)
					doc += "\n" + Wui::Tr("panel.material.texture.ref.asset_missing",
						"The texture asset file is missing on disk (the .wtex was moved, renamed or deleted).");
				else if (!info.Embedded && !info.Error.empty())
					doc += "\n" + Wui::Tr("panel.material.texture.ref.source_unresolved",
						"The source image cannot be resolved from this asset: ") + info.Error;
				else if (!info.Embedded && !info.SourceExists)
					doc += "\n" + Wui::Tr("panel.material.texture.ref.source_missing",
						"The source image the asset points at is missing on disk.");
				if (info.Legacy && !info.Embedded)
					doc += "\n" + Wui::Tr("panel.material.texture.ref.legacy_hint",
						"Old-style settings file (settings only): re-import the image in the editor to get a "
						"single-file asset.");
			}
			else if (!info.SourceExists)
			{
				doc += "\n" + Wui::Tr("panel.material.texture.ref.image_missing",
					"The image file is missing on disk.");
			}
			if (!info.InContentRoot)
				doc += "\n" + Wui::Tr("panel.material.texture.ref.outside",
					"The path is outside the content root, so a packaged build will not ship it.");
			docCache[normalized] = TextCacheEntry { now, doc };
			return doc;
		}

		std::string TextureInlineWarning(const std::string& logical)
		{
			if (logical.empty())
				return {};
			const std::string normalized = MaterialLibrary::NormalizePath(logical);
			const double now = WallClockSeconds();
			auto& warnCache = WarningCache();
			const auto cached = warnCache.find(normalized);
			if (cached != warnCache.end() && cached->second.Stamp >= 0.0 && now - cached->second.Stamp < kCatalogTtlSeconds)
				return cached->second.Text;
			const TextureRefFacts info = TextureRefFactsFor(normalized);
			std::string warnText;
			if (!info.IsAsset)
			{
				if (info.SourceExists)
					warnText = Wui::Tr("panel.material.texture.warn.source_ref",
						"Direct raw image reference (.png/.jpg) — import to .wtex and reference the .wtex asset instead: ")
						+ logical;
				else
					warnText = Wui::Tr("panel.material.texture.warn.image_missing",
						"Image not found on disk: ") + logical;
			}
			else if (!info.AssetExists)
			{
				warnText = Wui::Tr("panel.material.texture.warn.asset_missing",
					"Texture asset not found on disk (moved, renamed or deleted): ") + logical;
			}
			else if (!info.Embedded && (!info.Error.empty() || !info.SourceExists))
			{
				const std::string source = info.Source.empty()
					? Wui::Tr("panel.material.texture.ref.source_none", "(no source image)")
					: info.Source;
				if (info.Legacy)
					warnText = Wui::Tr("panel.material.texture.warn.legacy_source",
						"Old-style settings file without embedded bytes and no usable source image: ")
						+ logical + " → " + source + " — "
						+ Wui::Tr("panel.material.texture.warn.legacy_hint",
							"re-import the image in the editor to get a single-file asset");
				else if (!info.Error.empty())
					warnText = Wui::Tr("panel.material.texture.warn.source_unresolved",
						"The asset's source image cannot be resolved: ") + logical + " — " + info.Error;
				else
					warnText = Wui::Tr("panel.material.texture.warn.source_missing",
						"Texture asset has no source image: ") + logical + " → " + source;
			}
			warnCache[normalized] = TextCacheEntry { now, warnText };
			return warnText;
		}
	}
}
