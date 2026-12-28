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
#include <filesystem>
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
				const auto declared = std::filesystem::u8path(normalized);
				facts.InContentRoot = !declared.is_absolute() && !declared.has_root_name();
				for (const std::filesystem::path& part : declared)
					if (part == "..")
						facts.InContentRoot = false;
				facts.IsAsset = IsTextureAssetPath(normalized);
				std::filesystem::path root;
				std::string relPath;
				ResolveTextureRootAndRelInRoots(normalized, contentDir, engineDir, root, relPath);
				const std::filesystem::path file = declared.is_absolute() ? declared : root / std::filesystem::u8path(relPath);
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
							root / std::filesystem::u8path(resolution.BytesLogical), sourceErrorCode));
					return facts;
				}
				facts.Source = normalized;
				facts.SourceExists = std::filesystem::is_regular_file(file, fileError);
				return facts;
			}

			void CheckContentRoots()
			{
				static std::filesystem::path project, engine;
				if (project != Paths::AssetRoot() || engine != Paths::EngineContentRoot())
				{
					project = Paths::AssetRoot();
					engine = Paths::EngineContentRoot();
					InvalidateTextureRefCatalog();
				}
			}
		}

		TextureRefFacts TextureRefFactsFor(const std::string& logical)
		{
			if (logical.empty())
				return TextureRefFacts {};
			const std::string normalized = MaterialLibrary::NormalizePath(logical);
			CheckContentRoots();
			const double now = WallClockSeconds();
			auto& cache = FactsCache();
			const auto it = cache.find(normalized);
			if (it != cache.end() && it->second.Stamp >= 0.0 && now - it->second.Stamp < kCatalogTtlSeconds)
				return it->second.Facts;
			TextureRefFacts computed = ComputeFactsInRoots(normalized, Paths::AssetRoot(), Paths::EngineContentRoot());
			cache[normalized] = FactsCacheEntry { now, computed };
			return computed;
		}

		void InvalidateTextureRefCatalog()
		{
			FactsCache().clear();
			DocCache().clear();
			WarningCache().clear();
		}

		bool NormalizeTextureChoice(const std::string& logical, std::string& assigned, std::string& note)
		{
			note.clear();
			if (logical.empty())
			{
				assigned.clear();
				return true;
			}
			const std::string normalized = MaterialLibrary::NormalizePath(logical);
			std::string asset = normalized;
			bool created = false;
			if (!IsTextureAssetPath(normalized))
			{
				std::string error;
				if (!IsTextureSourceExtension(LowerExtension(normalized))
					|| !EnsureTextureAssetForSource(Paths::AssetRoot(), normalized, &asset, &created, error))
				{
					note = Wui::TrFormat("panel.material.status.texture_import_failed",
						"Could not import this image as a texture asset: {detail}",
						{ { "detail", error.empty() ? normalized : error } });
					WLD_CORE_WARN("[material-ui] texture import failed for '{0}': {1}", normalized, error);
					return false;
				}
			}
			// Recheck the actual target at commit, including a pre-existing sibling of an image.
			const auto facts = ComputeFactsInRoots(asset, Paths::AssetRoot(), Paths::EngineContentRoot());
			if (!facts.InContentRoot || !facts.AssetExists || !facts.Readable || !facts.SourceExists)
			{
				note = Wui::TrFormat("panel.material.status.texture_invalid",
					"Cannot use this texture. Check the asset and its source image. {detail}",
					{ { "detail", facts.Error.empty() ? asset : facts.Error } });
				return false;
			}
			if (created)
				note = Wui::TrFormat("panel.material.status.texture_imported",
					"Imported {source} as a single-file texture asset: {asset}",
					{ { "source", normalized }, { "asset", asset } });
			assigned = std::move(asset);
			return true;
		}

		std::string TextureRefDoc(const std::string& logical)
		{
			if (logical.empty())
				return {};
			const std::string normalized = MaterialLibrary::NormalizePath(logical);
			CheckContentRoots();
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
			CheckContentRoots();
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
