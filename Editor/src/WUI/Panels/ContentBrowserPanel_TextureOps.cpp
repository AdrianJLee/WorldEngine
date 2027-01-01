#include "ContentBrowserPanel_Internal.h"
#include "WUI/Panels/SpriteAssetSafety.h"
#include "World/Asset/GltfImporter.h"
#include "World/Core/WindowFileDrop.h"
#include "World/Renderer/Texture/TextureData.h"
#include "WUI/Common/PanelTargets.h"
#include "WUI/Common/AssetFavoritesService.h"
#include "WUI/Common/ThemeAssetProtection.h"
#include "WUI/Common/ImportedSourceRemoval.h"
#include "World/Renderer/TextureAtlas.h"
#include "World/Renderer/SpriteAnimation.h"
#include "World/Renderer/Tilemap.h"

namespace World
{

namespace ContentBrowserPanelDetail
{
	std::string BrowserDeletionError(const std::filesystem::path& root,
		const std::set<std::filesystem::path>& targets, bool inspectFolders);
}

using namespace ContentBrowserPanelDetail;

namespace
{
	bool PublishTexture(const std::filesystem::path& target, TextureAssetFile& file, std::string& message)
	{
		try
		{
			if (!LoadTextureDataFromMemory(file.Payload).Valid)
				throw std::runtime_error(SpriteFiles::Text("图像无法解码", "Cannot decode image"));
			SpriteFiles::Stage stage(target.parent_path());
			if (!SaveTextureAssetFile(stage.File, file, message)) return false;
			const auto verified = [&](const std::filesystem::path& path) {
				TextureAssetFile loaded;
				return LoadTextureAssetFile(path, loaded, message) && loaded.Settings.Identity.IsValid()
					&& loaded.Settings.Identity == file.Settings.Identity && loaded.Payload == file.Payload;
			};
			if (!verified(stage.File)) throw std::runtime_error(SpriteFiles::WriteFailure());
			stage.PublishNew(target); // Exclusive creation; a late arrival is never overwritten.
			if (!verified(target)) throw std::runtime_error(SpriteFiles::WriteFailure());
			return true;
		}
		catch (const std::exception& error)
		{
			message = target.generic_u8string() + " · " + error.what();
			return false;
		}
	}

	std::string ThemeAssetLockReason()
	{
		return Wui::Tr("panel.theme.asset_read_only", "This theme asset is read-only. Copy it to a writable project folder to edit it.");
	}

	bool RejectThemeWrite(PanelHost& host, const std::filesystem::path& path)
	{
		if (!Editor::IsProtectedThemeAsset(path)) return false;
		host.Notify(ThemeAssetLockReason());
		return true;
	}
}

bool ContentBrowserPanel::LogicalPathFor(const std::filesystem::path& path, std::string* outLogical) const{
		std::error_code relativeError;
		const std::filesystem::path relative = std::filesystem::relative(path, m_Model.Root, relativeError);
		if (relativeError || relative.empty())
			return false;
		if (outLogical)
		{
			std::string logical = relative.generic_u8string();
			if (m_Model.Scope == BrowserRootScope::EngineContent && logical.rfind("engine/", 0) != 0)
				logical = "engine/" + logical;
			*outLogical = logical;
		}
		return true;
	}


bool ContentBrowserPanel::ResolveTextureBadge(const std::filesystem::path& sourcePath,
		Editor::TextureArtifactState* outArtifact, bool* hasAsset)
	{
		const auto now = std::chrono::steady_clock::now();
		TextureBadgeEntry& entry = m_TextureBadges[sourcePath];
		if (entry.Valid && std::chrono::duration<double>(now - entry.LastCheck).count() < 0.5)
		{
			if (hasAsset) *hasAsset = entry.HasAsset;
			if (outArtifact) *outArtifact = entry.Artifact;
			return true;
		}
		entry.LastCheck = now;

		std::error_code stampError;
		const std::filesystem::file_time_type sourceStamp =
			std::filesystem::last_write_time(sourcePath, stampError);
		const bool isAssetFile = IsTextureAssetPath(sourcePath.generic_string());
		const std::filesystem::path assetPath = isAssetFile
			? sourcePath
			: std::filesystem::path(TextureAssetPathForSource(sourcePath.generic_string()));
		std::filesystem::path artifactPath = sourcePath.parent_path()
			/ (sourcePath.stem().string() + ".wtexc");
		std::error_code artifactStampError;
		if (!std::filesystem::is_regular_file(artifactPath, artifactStampError))
			artifactPath = std::filesystem::path(sourcePath.string() + ".wtexc");
		const bool assetExists = isAssetFile || std::filesystem::is_regular_file(assetPath, stampError);
		const std::filesystem::file_time_type assetStamp = assetExists
			? std::filesystem::last_write_time(assetPath, stampError)
			: std::filesystem::file_time_type {};
		const bool artifactExists = std::filesystem::is_regular_file(artifactPath, stampError);
		const std::filesystem::file_time_type artifactStamp = artifactExists
			? std::filesystem::last_write_time(artifactPath, stampError)
			: std::filesystem::file_time_type {};

		if (entry.Valid && entry.HasAsset == assetExists && entry.HasArtifact == artifactExists
			&& entry.SourceStamp == sourceStamp && entry.AssetStamp == assetStamp
			&& entry.ArtifactStamp == artifactStamp)
		{
			if (hasAsset) *hasAsset = entry.HasAsset;
			if (outArtifact) *outArtifact = entry.Artifact;
			return true;
		}

		if (!entry.Pending)
		{
			std::string logical;
			if (!LogicalPathFor(sourcePath, &logical))
				logical = sourcePath.filename().generic_string();
			PendingBadgeRequest req;
			req.SourcePath = sourcePath;
			req.Root = m_Model.Root;
			req.Logical = std::move(logical);
			req.HasAsset = assetExists;
			req.HasArtifact = artifactExists;
			req.SourceStamp = sourceStamp;
			req.AssetStamp = assetStamp;
			req.ArtifactStamp = artifactStamp;
			m_PendingBadgeQueue.push_back(std::move(req));
			entry.Pending = true;
		}
		if (entry.Valid)
		{
			if (hasAsset) *hasAsset = entry.HasAsset;
			if (outArtifact) *outArtifact = entry.Artifact;
			return true;
		}
		return false;
	}


void ContentBrowserPanel::PollAsyncTasks(){
		using namespace std::chrono_literals;
		if (m_AsyncTreeFuture.valid()
			&& m_AsyncTreeFuture.wait_for(0ms) == std::future_status::ready)
		{
			AsyncTreeScanResult res = m_AsyncTreeFuture.get();
			m_AsyncTreeRunning = false;
			if (res.Root == m_Model.Root)
			{
				m_Model.DirTree = std::move(res.Nodes);
				m_DirectoryRows.Dirty = true;
				if (!m_RootRowSeeded)
				{
					m_Model.TreeOpen.insert(m_Model.Root);
					m_RootRowSeeded = true;
				}
				m_Model.TreeStamp = res.Stamp;
				m_Model.DirTreeDirty = false;
			}
		}
		if (m_AsyncRecursiveFuture.valid()
			&& m_AsyncRecursiveFuture.wait_for(0ms) == std::future_status::ready)
		{
			AsyncRecursiveScanResult res = m_AsyncRecursiveFuture.get();
			m_AsyncRecursiveRunning = false;
			if (res.Dir == m_Model.Current)
			{
				m_Model.RecursiveListing = std::move(res.Entries);
				m_Model.RecursiveListingPath = res.Dir;
				m_Model.RecursiveListingStamp = res.Stamp;
				m_Model.RecursiveListingDirty = false;
				++m_Model.ListingRevision;
				m_Model.SlicesDirty = true;
			}
		}
		if (m_AsyncBadgeFuture.valid()
			&& m_AsyncBadgeFuture.wait_for(0ms) == std::future_status::ready)
		{
			std::vector<PendingBadgeRequest> completed = m_AsyncBadgeFuture.get();
			m_AsyncBadgeRunning = false;
			const auto now = std::chrono::steady_clock::now();
			for (const PendingBadgeRequest& item : completed)
			{
				TextureBadgeEntry& entry = m_TextureBadges[item.SourcePath];
				entry.Pending = false;
				entry.Artifact = item.Artifact;
				entry.HasAsset = item.HasAsset;
				entry.HasArtifact = item.HasArtifact;
				entry.SourceStamp = item.SourceStamp;
				entry.AssetStamp = item.AssetStamp;
				entry.ArtifactStamp = item.ArtifactStamp;
				entry.LastCheck = now;
				entry.Valid = true;
			}
			if (!completed.empty())
				m_Model.SlicesDirty = true;
		}
		if (!m_AsyncBadgeRunning && !m_PendingBadgeQueue.empty())
		{
			const size_t batchSize = std::min<size_t>(16, m_PendingBadgeQueue.size());
			std::vector<PendingBadgeRequest> batch(
				std::make_move_iterator(m_PendingBadgeQueue.begin()),
				std::make_move_iterator(m_PendingBadgeQueue.begin() + static_cast<std::ptrdiff_t>(batchSize)));
			m_PendingBadgeQueue.erase(m_PendingBadgeQueue.begin(),
				m_PendingBadgeQueue.begin() + static_cast<std::ptrdiff_t>(batchSize));
			m_AsyncBadgeRunning = true;
			m_AsyncBadgeFuture = std::async(std::launch::async,
				[batch = std::move(batch)]() mutable -> std::vector<PendingBadgeRequest>
				{
					for (PendingBadgeRequest& req : batch)
						req.Artifact = Editor::InspectTextureArtifact(req.Root, req.Logical, nullptr).State;
					return batch;
				});
		}
		if (m_StateDirty && std::chrono::duration<double>(std::chrono::steady_clock::now() - m_StateDirtyAt).count() >= 0.5)
			FlushSaveState();
	}


void ContentBrowserPanel::RegisterTextureBadgeNode(const BrowserSlice& slice, const Wui::WuiRect& rect){
		const std::string& logical = !slice.ThumbnailPath.empty()
			? slice.ThumbnailPath : slice.LogicalPath;
		Wui::WuiAccessNode node;
		node.Id = ControlId("browser.texture.badge." + logical);
		node.Window = Wui::WuiAccessibility::Get().CurrentWindow();
		node.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
		node.Kind = "badge";
		node.Label = (slice.HasTextureAsset
			? Wui::Tr("panel.content_browser.badge.texture_asset", "Asset")
			: Wui::Tr("panel.content_browser.badge.texture_defaults", "Defaults"))
			+ " · " + TextureArtifactBadgeText(slice.TextureArtifact);
		node.Value = std::string("asset=") + (slice.HasTextureAsset ? "yes" : "no")
			+ ";artifact=" + TextureArtifactBadgeCode(slice.TextureArtifact);
		node.Tooltip = Wui::Tr("panel.content_browser.badge.texture_tooltip",
			"Texture asset (.wtex): import settings and embedded image live in this file, and the "
			"status is the baked artifact (<stem>.wtexc).") + "  " + logical;
		node.Rect = rect;
		node.Enabled = true;
		node.Interactive = false;
		node.Visible = true;
		Wui::WuiAccessibility::Get().Register(node);
	}


void ContentBrowserPanel::RegisterGeneratedBadgeNode(const BrowserSlice& slice, const Wui::WuiRect& rect){
		const std::string& logical = slice.LogicalPath;
		Wui::WuiAccessNode node;
		node.Id = ControlId("browser.badge.generated." + logical);
		node.Window = Wui::WuiAccessibility::Get().CurrentWindow();
		node.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
		node.Kind = "badge";
		node.Label = Wui::Tr("asset.badge.generated", "Generated");
		node.Value = logical;
		node.Tooltip = Wui::Tr("panel.content_browser.badge.generated.tooltip",
			"Build-generated source (schema registration / manifest sync) — do not edit by hand.")
			+ "  " + logical;
		node.Rect = rect;
		node.Enabled = true;
		node.Interactive = false;
		node.Visible = true;
		Wui::WuiAccessibility::Get().Register(node);
	}


void ContentBrowserPanel::RegisterUnexpectedSourceBadgeNode(const BrowserSlice& slice, const Wui::WuiRect& rect){
		const std::string& logical = slice.LogicalPath;
		Wui::WuiAccessNode node;
		node.Id = ControlId("browser.badge.unexpected_source." + logical);
		node.Window = Wui::WuiAccessibility::Get().CurrentWindow();
		node.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
		node.Kind = "badge";
		node.Label = Wui::Tr("panel.content_browser.badge.unexpected_source", "Source in Content");
		node.Value = Wui::Tr("panel.content_browser.badge.unexpected_source.value", "warning:source_in_content");
		node.Tooltip = Wui::Tr("panel.content_browser.badge.unexpected_source.tooltip",
			"Raw source file inside Content — normal imports only keep .wtex / .wmodel. "
			"Right-click to import and remove this raw file.") + "  " + logical;
		node.Rect = rect;
		node.Enabled = true;
		node.Interactive = false;
		node.Visible = true;
		Wui::WuiAccessibility::Get().Register(node);
	}


std::filesystem::path ContentBrowserPanel::TextureToolRoot() const{
		return World::Paths::AssetRoot().empty() ? m_Model.Root : World::Paths::AssetRoot();
	}


void ContentBrowserPanel::OpenTextureSettingsLogical(const std::string& logical, bool resetConfirm){
		if (logical.empty())
		{
			NotifyAssetFailure(Wui::Tr("panel.content_browser.texture.outside_root",
				"Texture settings need an asset inside the content root."));
			return;
		}
		if (resetConfirm && RejectThemeWrite(m_Host, Editor::ResolveTextureDiskPath(TextureToolRoot(), logical)))
			return;
		// Route before the browser's window and target group leave scope.
		m_Host.OpenTextureSettings(logical, resetConfirm);
		if (m_Ctx)
			m_Ctx->RecordOp("browser", resetConfirm ? "texture-reset-ask" : "texture-settings", logical, "");
	}


void ContentBrowserPanel::OpenTextureSettingsFor(const std::filesystem::path& path, bool resetConfirm){
		std::string logical;
		if (!LogicalPathFor(path, &logical))
		{
			NotifyAssetFailure(Wui::Tr("panel.content_browser.texture.outside_root",
				"Texture settings need an asset inside the content root."));
			return;
		}
		OpenTextureSettingsLogical(logical, resetConfirm);
	}


void ContentBrowserPanel::CreateTextureAssetFor(const std::filesystem::path& sourcePath){
		std::string logical;
		if (!LogicalPathFor(sourcePath, &logical))
		{
			NotifyAssetFailure(Wui::Tr("panel.content_browser.texture.outside_root",
				"Texture settings need an asset inside the content root."));
			return;
		}
		std::string assetLogical;
		std::string error;
		const std::filesystem::path toolRoot = TextureToolRoot();
		if (!Editor::CreateTextureAssetForSource(toolRoot, logical, &assetLogical, error))
		{
			NotifyAssetFailure(error);
			WLD_CORE_WARN("[texture] create texture asset failed: {0}", error);
			return;
		}
		InvalidateContents();
		m_TextureBadges.erase(sourcePath);
		m_Host.Notify(Wui::TrFormat("panel.content_browser.notice.texture_asset_created",
			"Created {asset}", { { "asset", assetLogical } }));
		WLD_CORE_INFO("[texture] created texture asset: {0}", assetLogical);
		const std::filesystem::path assetPath = Editor::ResolveTextureDiskPath(toolRoot, assetLogical);
		SelectCreated(assetPath, "create-texture-asset");
		OpenTextureSettingsLogical(assetLogical, false);
	}


void ContentBrowserPanel::ImportSourceToWtex(const std::filesystem::path& sourcePath, bool removeSource){
		std::filesystem::path target = sourcePath;
		target.replace_extension(".wtex");
		if (RejectThemeWrite(m_Host, target) || (removeSource && RejectThemeWrite(m_Host, sourcePath)))
			return;
		auto removal = removeSource ? std::make_unique<Editor::ImportedSourceRemoval>(sourcePath) : nullptr;
		std::vector<uint8_t> payload;
		{
			std::ifstream input(sourcePath, std::ios::binary | std::ios::ate);
			if (!input.is_open())
			{
				NotifyAssetFailure("Cannot open source image: " + sourcePath.generic_string());
				return;
			}
			const std::streamoff size = input.tellg();
			if (size <= 0)
			{
				NotifyAssetFailure("Source image is empty: " + sourcePath.generic_string());
				return;
			}
			input.seekg(0);
			payload.resize(static_cast<size_t>(size));
			if (!input.read(reinterpret_cast<char*>(payload.data()), size))
			{
				NotifyAssetFailure("Cannot read source image: " + sourcePath.generic_string());
				return;
			}
		}

		target = MakeUniqueFileName(target.parent_path(), target.filename().string());
		if (RejectThemeWrite(m_Host, target)) return;
		TextureAssetFile container;
		container.Payload = std::move(payload);
		std::string saveError;
		if (!PublishTexture(target, container, saveError))
		{
			NotifyAssetFailure(saveError);
			WLD_CORE_WARN("[texture] import to .wtex failed: {0}", saveError);
			return;
		}
		const bool kept = removal && !removal->RemoveIfUnchanged(container.Payload);
		removal.reset();
		if (kept) removeSource = false;
		NotifyAssetWritten(target);
		m_TextureBadges.erase(sourcePath);
		m_TextureBadges.erase(target);
		InvalidateContents();
		if (m_Model.Search[0])
			UpdateSearch();
		std::string assetLogical;
		if (!LogicalPathFor(target, &assetLogical))
			assetLogical = target.generic_string();
		m_Host.Notify(Wui::TrFormat("panel.content_browser.notice.texture_asset_created",
			"Created {asset}", { { "asset", assetLogical } }));
		if (kept)
			m_Host.Notify(SpriteFiles::Text("源文件已变更、被占用或无法移除，已保留 ", "Source kept (changed, in use or could not remove): ")
				+ sourcePath.generic_u8string());
		WLD_CORE_INFO("[texture] imported source '{0}' -> '{1}' (removedSource={2})",
			sourcePath.generic_string(), assetLogical, removeSource ? "yes" : "no");
		if (m_Ctx)
			m_Ctx->RecordOp("browser", removeSource ? "import-wtex-remove-source" : "import-wtex",
				sourcePath.filename().generic_string(), assetLogical);
		SelectCreated(target, "import-texture");
		OpenTextureSettingsLogical(assetLogical, false);
	}


void ContentBrowserPanel::ImportSourceToWmodel(const std::filesystem::path& sourcePath, bool removeSource){
		if (RejectThemeWrite(m_Host, sourcePath.parent_path()) || (removeSource && RejectThemeWrite(m_Host, sourcePath)))
			return;
		std::string message;
		std::error_code destError;
		const std::filesystem::path destRelative =
			std::filesystem::relative(sourcePath.parent_path(), m_Model.Root, destError);
		const std::string destination = (destError || destRelative == ".")
			? std::string() : destRelative.generic_string();
		if (!m_Host.RequestImportModelFileToAsync(sourcePath.string(), destination, m_Model.Root,
				m_Model.Scope == BrowserRootScope::EngineContent, &message, removeSource))
		{
			WLD_CORE_WARN("[model] import '{0}' failed: {1}", sourcePath.string(), message);
			NotifyAssetFailure(message);
		}
		else if (m_Ctx)
		{
			m_Ctx->RecordOp("browser", removeSource ? "import-wmodel-remove-source" : "import-wmodel",
				sourcePath.filename().generic_string(), destination);
		}
	}


void ContentBrowserPanel::ImportTextureDialog(const std::filesystem::path& destDir){
		if (RejectThemeWrite(m_Host, destDir)) return;
		const std::string picked = FileDialogs::OpenFile(
			"Images (*.png;*.jpg;*.jpeg;*.tga;*.bmp)\0*.png;*.jpg;*.jpeg;*.tga;*.bmp\0All Files (*.*)\0*.*\0");
		if (picked.empty())
			return;
		const std::filesystem::path source(picked);
		const std::filesystem::path prevCurrent = m_Model.Current;
		std::error_code dirEc;
		if (std::filesystem::is_directory(destDir, dirEc) && IsWithinOrEqual(destDir, m_Model.Root))
			m_Model.Current = destDir;
		ImportDroppedTexture(source, { 0.0f, 0.0f, 100000.0f, 100000.0f });
		m_Model.Current = prevCurrent;
	}


void ContentBrowserPanel::ImportDroppedTexture(const std::filesystem::path& source, const Wui::WuiRect& panelRect,
	const std::filesystem::path& plannedTarget){
		std::filesystem::path destination = m_Model.Current;
		const bool overBrowser = m_Ctx != nullptr && m_Ctx->IsHovered(panelRect);
		if (!overBrowser || !IsWithinOrEqual(destination, m_Model.Root))
			destination = m_Model.Root / "textures";
		if (!plannedTarget.empty()) destination = plannedTarget.parent_path();
		if (!IsWithinOrEqual(destination, m_Model.Root) || RejectThemeWrite(m_Host, destination)) return;
		std::error_code directoryError;
		std::filesystem::create_directories(destination, directoryError);
		if (directoryError)
		{
			const std::string message = Wui::TrFormat("panel.content_browser.drop.texture_dir_failed",
				"Cannot create the import folder: {detail}",
				{ { "detail", directoryError.message() } });
			NotifyAssetFailure(message);
			WLD_CORE_WARN("[drop] {0}", message);
			return;
		}
		std::ifstream input(source, std::ios::binary | std::ios::ate);
		if (!input.is_open())
		{
			const std::string message = Wui::TrFormat("panel.content_browser.drop.texture_copy_failed",
				"Cannot read the dropped image: {detail}", { { "detail", source.generic_string() } });
			NotifyAssetFailure(message);
			WLD_CORE_WARN("[drop] {0}", message);
			return;
		}
		const std::streamoff size = input.tellg();
		if (size <= 0)
		{
			NotifyAssetFailure("Dropped image is empty: " + source.generic_string());
			return;
		}
		input.seekg(0);
		std::vector<uint8_t> payload(static_cast<size_t>(size));
		if (!input.read(reinterpret_cast<char*>(payload.data()), size))
		{
			NotifyAssetFailure("Cannot read dropped image bytes: " + source.generic_string());
			return;
		}
		const std::filesystem::path target = plannedTarget.empty()
			? MakeUniqueFileName(destination, source.stem().string() + ".wtex") : plannedTarget;
		if (RejectThemeWrite(m_Host, target)) return;
		TextureAssetFile container;
		container.Payload = std::move(payload);
		std::string saveError;
		if (!PublishTexture(target, container, saveError))
		{
			NotifyAssetFailure(saveError);
			WLD_CORE_WARN("[drop] texture import failed for '{0}': {1}", target.generic_string(), saveError);
			return;
		}
		std::string assetLogical;
		if (!LogicalPathFor(target, &assetLogical))
		{
			std::error_code cleanupError;
			std::filesystem::remove(target, cleanupError);
			NotifyAssetFailure(Wui::Tr("panel.content_browser.texture.outside_root",
				"Texture settings need an asset inside the content root."));
			return;
		}
		NotifyAssetWritten(target);
		InvalidateContents();
		if (m_Model.Search[0])
			UpdateSearch();
		m_TextureBadges.erase(target);
		m_Host.Notify(Wui::TrFormat("panel.content_browser.notice.texture_imported",
			"Imported {source} -> {asset}",
			{ { "source", source.filename().generic_string() }, { "asset", assetLogical } }));
		WLD_CORE_INFO("[drop] imported texture '{0}' -> '{1}' (embedded .wtex container)",
			source.string(), assetLogical);
		if (m_Ctx)
			m_Ctx->RecordOp("browser", "drop-import-texture", source.filename().string(), assetLogical);
		SelectAsset(assetLogical, "import-texture");
	}


void ContentBrowserPanel::ExportTextureAssetDialog(const std::filesystem::path& assetPath){
		const std::string defaultName = assetPath.stem().string() + ".png";
		const std::string picked = FileDialogs::SaveFile(
			"PNG Image (*.png)\0*.png\0TGA Image (*.tga)\0*.tga\0JPEG Image (*.jpg;*.jpeg)\0*.jpg;*.jpeg\0BMP Image (*.bmp)\0*.bmp\0All Files (*.*)\0*.*\0",
			defaultName, "png");
		if (picked.empty())
			return;
		if (RejectThemeWrite(m_Host, std::filesystem::path(picked))) return;

		std::string logical;
		const std::string sourceKey = LogicalPathFor(assetPath, &logical) ? logical : assetPath.generic_string();
		TextureExportOptions opts;
		opts.SearchRoots = { m_Model.Root, TextureToolRoot() };
		TextureExportResult res;
		std::string exportError;
		if (!ExportTextureFile(sourceKey, std::filesystem::path(picked), opts, &res, &exportError))
		{
			NotifyAssetFailure(exportError);
			WLD_CORE_WARN("[texture] export '{0}' failed: {1}", sourceKey, exportError);
			return;
		}
		m_Host.Notify(Wui::TrFormat("panel.content_browser.notice.texture_exported",
			"Exported texture -> {path}", { { "path", picked } }));
		WLD_CORE_INFO("[texture] exported '{0}' -> '{1}' ({2}x{3})",
			sourceKey, picked, res.Width, res.Height);
		if (m_Ctx)
			m_Ctx->RecordOp("browser", "export-texture", assetPath.filename().generic_string(), picked);
	}


void ContentBrowserPanel::ExportModelAssetDialog(const std::filesystem::path& assetPath){
		const std::string defaultName = assetPath.stem().string() + ".glb";
		const std::string picked = FileDialogs::SaveFile(
			"glTF Binary (*.glb)\0*.glb\0glTF 2.0 (*.gltf)\0*.gltf\0Wavefront OBJ (*.obj)\0*.obj\0All Files (*.*)\0*.*\0",
			defaultName, "glb");
		if (picked.empty())
			return;
		if (RejectThemeWrite(m_Host, std::filesystem::path(picked))) return;

		std::string logical;
		const std::string sourceKey = LogicalPathFor(assetPath, &logical) ? logical : assetPath.generic_string();
		Asset::ModelExportOptions opts;
		opts.SearchRoots = { m_Model.Root, World::Paths::AssetRoot(), World::Paths::EngineContentRoot() };
		Asset::ModelExportResult res;
		std::string exportError;
		if (!Asset::ExportModelFile(sourceKey, std::filesystem::path(picked), opts, &res, &exportError))
		{
			NotifyAssetFailure(exportError);
			WLD_CORE_WARN("[model] export '{0}' failed: {1}", sourceKey, exportError);
			return;
		}
		m_Host.Notify(Wui::TrFormat("panel.content_browser.notice.model_exported",
			"Exported model ({meshes} mesh, {materials} mat, {textures} tex) -> {path}",
			{
				{ "meshes", std::to_string(res.MeshCount) },
				{ "materials", std::to_string(res.MaterialCount) },
				{ "textures", std::to_string(res.TextureCount) },
				{ "path", picked }
			}));
		WLD_CORE_INFO("[model] exported '{0}' -> '{1}' (meshes={2}, mats={3}, tex={4})",
			sourceKey, picked, res.MeshCount, res.MaterialCount, res.TextureCount);
		if (m_Ctx)
			m_Ctx->RecordOp("browser", "export-model", assetPath.filename().generic_string(), picked);
	}


void ContentBrowserPanel::ExportSelectedAssetsDialog(){
		std::vector<std::filesystem::path> exportItems;
		for (const std::filesystem::path& selectedPath : m_Model.Selected)
		{
			const std::string ext = LowerExtension(selectedPath);
			if (ext == ".wtex" || ext == ".wmodel")
				exportItems.push_back(selectedPath);
		}
		if (exportItems.empty())
			return;

		const std::string pickedFolder = FileDialogs::SelectFolder(
			Wui::Tr("panel.content_browser.export_folder.title", "Select Export Output Folder").c_str());
		if (pickedFolder.empty())
			return;

		const std::filesystem::path outRoot(pickedFolder);
		if (RejectThemeWrite(m_Host, outRoot)) return;
		uint32_t okCount = 0;
		uint32_t failCount = 0;
		std::string firstError;

		for (const std::filesystem::path& itemPath : exportItems)
		{
			std::error_code relEc;
			std::filesystem::path rel = std::filesystem::relative(itemPath, m_Model.Root, relEc);
			if (relEc || rel.empty() || rel.generic_string().rfind("..", 0) == 0)
				rel = itemPath.filename();

			const std::string ext = LowerExtension(itemPath);
			std::string logical;
			const std::string sourceKey = LogicalPathFor(itemPath, &logical) ? logical : itemPath.generic_string();
			std::filesystem::path destFile = outRoot / rel;
			destFile.replace_extension(ext == ".wtex" ? ".png" : ".glb");
			std::string err;
			bool ok = false;
			if (Editor::IsProtectedThemeAsset(destFile))
				err = ThemeAssetLockReason();
			else if (ext == ".wtex")
			{
				TextureExportOptions opts;
				opts.SearchRoots = { m_Model.Root, TextureToolRoot() };
				ok = ExportTextureFile(sourceKey, destFile, opts, nullptr, &err);
			}
			else
			{
				Asset::ModelExportOptions opts;
				opts.SearchRoots = { m_Model.Root, World::Paths::AssetRoot(), World::Paths::EngineContentRoot() };
				ok = Asset::ExportModelFile(sourceKey, destFile, opts, nullptr, &err);
			}
			if (ok)
				++okCount;
			else
			{
				++failCount;
				if (firstError.empty())
					firstError = err;
				WLD_CORE_WARN("[export] failed for '{0}': {1}", sourceKey, err);
			}
		}

		if (okCount == 0u)
		{
			NotifyAssetFailure(firstError.empty() ? "Batch export failed" : firstError);
			return;
		}
		m_Host.Notify(Wui::TrFormat("panel.content_browser.notice.batch_exported",
			"Exported {ok} asset(s) to {folder} ({fail} failed)",
			{
				{ "ok", std::to_string(okCount) },
				{ "fail", std::to_string(failCount) },
				{ "folder", pickedFolder }
			}));
		if (m_Ctx)
			m_Ctx->RecordOp("browser", "export-selected", std::to_string(okCount), pickedFolder);
	}


void ContentBrowserPanel::ReimportTextureAsset(const std::filesystem::path& assetPath){
		if (RejectThemeWrite(m_Host, assetPath)) return;
		std::string logical;
		if (!LogicalPathFor(assetPath, &logical))
		{
			NotifyAssetFailure(Wui::Tr("panel.content_browser.texture.outside_root",
				"Texture settings need an asset inside the content root."));
			return;
		}
		const std::filesystem::path toolRoot = TextureToolRoot();
		const Editor::TextureAssetDocument document =
			Editor::LoadTextureAssetDocument(toolRoot, logical);
		std::string error;
		if (!document.Valid)
		{
			NotifyAssetFailure(document.Error);
			return;
		}
		Editor::TextureSourceResolution resolution;
		const bool resolved = Editor::ResolveTextureSource(toolRoot, logical, document.Settings, resolution);
		if (resolved)
		{
			const auto bytes = Editor::ResolveTextureDiskPath(toolRoot, resolution.BytesLogical);
			auto artifact = bytes, legacy = bytes;
			artifact.replace_extension(".wtexc");
			legacy += ".wtexc";
			if (RejectThemeWrite(m_Host, bytes) || RejectThemeWrite(m_Host, artifact) || RejectThemeWrite(m_Host, legacy))
				return;
		}
		if (!resolved || !Editor::BakeTextureArtifactNow(toolRoot, resolution.BytesLogical, document.Settings, error))
		{
			const std::string detail = resolution.Error.empty() ? error : resolution.Error;
			NotifyAssetFailure(detail);
			WLD_CORE_WARN("[texture] reimport '{0}' failed: {1}", logical, detail);
			return;
		}
		const std::string source = resolution.BytesLogical;
		m_TextureBadges.clear();
		m_Model.SlicesDirty = true;
		m_Host.Notify(Wui::TrFormat("panel.content_browser.notice.texture_reimported",
			"Re-baked {source}", { { "source", source } }));
		WLD_CORE_INFO("[texture] reimport ok: {0} (source {1})", logical, source);
	}


bool ContentBrowserPanel::GlobalCursorScreen(const Wui::WuiContext& ctx, glm::vec2 position, float* outX, float* outY) const{
		float windowX = 0.0f, windowY = 0.0f;
		if (!m_Host.PanelWindowScreenOrigin(ctx, &windowX, &windowY))
			return false;
		const float scale = Wui::UiScale() > 0.0f ? Wui::UiScale() : 1.0f;
		if (outX)
			*outX = windowX + position.x * scale;
		if (outY)
			*outY = windowY + position.y * scale;
		return true;
	}


void ContentBrowserPanel::DeliverCrossWindowDrop(Wui::WuiContext& ctx, glm::vec2 release){
		std::string payload;
		if (!ctx.IsDragActive(&payload) || payload.rfind("file:", 0) != 0)
			return;
		float screenX = 0.0f, screenY = 0.0f;
		if (!GlobalCursorScreen(ctx, release, &screenX, &screenY))
			return;
		const auto window = m_Host.PanelWindowAtScreen(screenX, screenY);
		if (Editor::AssetDropBridge::Get().DeliverFromScreen(window, screenX, screenY, payload))
		{
			if (m_Ctx)
				m_Ctx->RecordOp("browser", "drop-to-window", payload, "cross-window");
			m_Model.PendingDropDest.clear();
			ctx.EndDrag();
		}
		else if (window != ctx.WindowKey())
		{
			// Releasing over another window's blank space must not move a file
			// to a folder underneath the window.
			m_Model.PendingDropDest.clear();
			ctx.EndDrag();
		}
	}


void ContentBrowserPanel::UpdateDirectoryRows()
{
		auto& rows = m_DirectoryRows;
		if (!rows.Dirty && rows.Current == m_Model.Current && rows.Expanded == m_Model.TreeOpen)
			return;

		// Rebuild only the data, never the hit rectangles. TreeView still handles
		// bounds, scrolling, keyboard focus and accessibility on every frame.
		rows.Items.clear();
		rows.NodeIndices.clear();
		rows.Items.reserve(m_Model.DirTree.size());
		rows.NodeIndices.reserve(m_Model.DirTree.size());
		int collapsedDepth = 0;
		for (size_t i = 0; i < m_Model.DirTree.size(); ++i)
		{
			const BrowserDirNode& node = m_Model.DirTree[i];
			// The scan is sorted by path. Hide the entire subtree, including
			// expanded grandchildren, until we reach a sibling or an ancestor.
			if (node.Depth == 0 || (collapsedDepth && node.Depth > collapsedDepth))
				continue;
			const auto rel = node.Path.lexically_relative(m_Model.Root);
			auto& item = rows.Items.emplace_back();
			item.Id = ControlId("browser.tree." + rel.generic_u8string());
			item.Label = node.Path.filename().u8string();
			item.Depth = node.Depth;
			item.HasChildren = node.HasChildren;
			item.Expanded = m_Model.TreeOpen.find(node.Path) != m_Model.TreeOpen.end();
			item.Selected = m_Model.Current == node.Path;
			collapsedDepth = item.Expanded ? 0 : node.Depth;
			rows.NodeIndices.push_back(i);
		}
		rows.Current = m_Model.Current;
		rows.Expanded = m_Model.TreeOpen;
		rows.Dirty = false;
}

void ContentBrowserPanel::OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host){
		m_Ctx = &ctx;
		// EndFrame commits queued clicks before presentation. The context can
		// then be destroyed or rebound while this browser remains in the shell.
		ctx.OnFramePresented([this, alive = std::weak_ptr<AssetCreators>(m_AssetCreators), owner = &ctx](bool) {
			if (!alive.expired() && m_Ctx == owner) m_Ctx = nullptr;
		});
		PollAsyncTasks();
		const Wui::WuiTheme& theme = host.Theme();
		if (m_NewMaterialPendingOpen && !ctx.Modal())
		{
			m_NewMaterialPendingOpen = false;
			OpenNewMaterialModal(ctx, m_NewMaterialPendingFromSelection);
			m_NewMaterialPendingFromSelection = false;
		}
		if (m_NewShaderPendingOpen && !ctx.Modal())
		{
			m_NewShaderPendingOpen = false;
			OpenNewShaderModal(ctx);
			m_NewShaderPendingDir.clear();
		}

		{
			const auto previewId = ControlId("browser.import.preview");
			bool execute = false;
			if (!m_DropImports.empty() && !ctx.Modal())
				ctx.SetModal(previewId);
			if (m_DropImports.empty() && !ctx.Modal())
			{
				std::vector<std::string> dropped;
				// Consume only for this visible target. Another browser can render
				// first in the same window, or in an entirely different workspace.
				const bool assetRoot = m_Model.Scope == BrowserRootScope::Content || m_Model.Scope == BrowserRootScope::EngineContent;
				if (assetRoot && !ctx.HasOpenPopup())
				{
					auto* shell = dynamic_cast<EditorShell*>(&host);
					if (auto* window = shell && !shell->WorkspaceInputBlocked() ? shell->WorkspaceNativeWindow(ctx.WindowKey()) : nullptr)
					{
						const float scale = Wui::WindowUiScale(window->GetPlatformWindowHandle());
						dropped = ConsumeFileDropsAt(*window, [&](int x, int y) {
							return ctx.IsHoveredAt(rect, glm::vec2(x, y) / scale);
						});
					}
				}
				const bool targetedDrop = !dropped.empty();
				if (m_InstanceId == "content_browser")
					AppendInjectedDroppedFiles(dropped);
				m_DropRoot = m_Model.Root;
				std::set<std::string> reserved;
				for (const auto& path : dropped)
				{
					const auto source = std::filesystem::u8path(path);
					const auto ext = LowerExtension(source);
					const bool model = ext == ".gltf" || ext == ".glb" || ext == ".obj" || ext == ".fbx";
					if (!model && !IsTextureSourcePath(source))
					{
						host.Notify(Wui::Tr("panel.content_browser.drop.unsupported", "Unsupported file type: ") + ext);
						continue;
					}
					auto folder = m_Model.Current;
					if (folder == m_Model.Root || !IsWithinOrEqual(folder, m_Model.Root) ||
						(!model && !targetedDrop && !ctx.IsHovered(rect)))
						folder = m_Model.Root / (model ? "models" : "textures");
					if (RejectThemeWrite(host, folder)) continue;
					const auto file = model ? std::filesystem::path(Asset::ModelImportFileName(source))
						: std::filesystem::path(source.stem().string() + ".wtex");
					auto target = folder / file;
					std::error_code ec;
					const auto taken = [&](const std::filesystem::path& f) {
						return reserved.count(LowerAscii(f.generic_u8string())) || std::filesystem::exists(f, ec);
					};
					for (size_t suffix = model ? 2 : 1; !ec && taken(target); ++suffix)
					{
						const auto stem = file.stem().string();
						if (model)
						{
							do { target = folder / (stem + "_" + std::to_string(suffix++)) / file; }
							while (!ec && taken(target.parent_path()));
							--suffix;
						}
						else target = folder / (stem + "-" + std::to_string(suffix) + ".wtex");
					}
					if (ec || !IsWithinOrEqual(target, m_DropRoot) || RejectThemeWrite(host, target))
					{
						host.Notify(source.generic_u8string() + " · " + (ec ? ec.message() : SpriteFiles::WriteFailure()));
						continue;
					}
					reserved.insert(LowerAscii(target.generic_u8string()));
					if (model) reserved.insert(LowerAscii(target.parent_path().generic_u8string()));
					m_DropImports.push_back({source, target, model, target != folder / file});
				}
				if (!m_DropImports.empty())
				{
					m_ImportScroll = 0;
					execute = m_InstanceId == "content_browser" && m_DropImports.size() == 1 && !m_DropImports.front().Renamed;
					if (!execute) ctx.SetModal(previewId);
				}
			}
			if (!m_DropImports.empty() && !execute)
			{
				Wui::ModalFrameDesc desc;
				desc.Id = previewId;
				desc.Title = SpriteFiles::Text("导入预览 · 重名时保留两份", "Import preview · Keep both on conflict");
				desc.Size = {680, 340};
				Wui::WuiRect frame;
				bool escape = false;
				if (Wui::BeginModalFrame(ctx, desc, &frame, &escape, theme))
				{
					const Wui::WuiRect list {frame.X + 16, frame.Y + 44, frame.W - 32, frame.H - 104};
					Wui::BeginScrollArea(ctx, list, 52.f * m_DropImports.size(), m_ImportScroll, theme, ControlId("browser.import.rows"));
					float y = list.Y - m_ImportScroll;
					size_t detailIndex = 0;
					for (const auto& item : m_DropImports)
					{
						const auto details = [&](const std::string& text, const Wui::WuiColor& color) {
							const Wui::WuiRect line {list.X, y, list.W, 24};
							SpriteFiles::Readout(ctx, ControlKey("browser.import.detail." + std::to_string(detailIndex++)), line, text, color, theme.FontSizeBody);
							Wui::Tooltip(ctx, line, text);
							y += 24;
						};
						details(item.Source.generic_u8string(), theme.TextMuted);
						details((item.Renamed ? SpriteFiles::Text("重名，改为 ", "Conflict, keep as ") : "→ ")
							+ item.Target.lexically_relative(m_DropRoot).generic_u8string(), item.Renamed ? theme.Warning : theme.Text);
						y += 4;
					}
					Wui::EndScrollArea(ctx);
					const auto choice = Wui::ModalFooter(ctx, frame, SpriteFiles::Text("导入", "Import"),
						SpriteFiles::Text("取消", "Cancel"), ControlId("browser.import.confirm"),
						ControlId("browser.import.cancel"), m_Model.Root == m_DropRoot, theme);
					if (choice != Wui::ModalResult::None || escape)
					{
						execute = choice == Wui::ModalResult::Confirm && !escape;
						if (!execute) m_DropImports.clear();
						ctx.ClearModal();
					}
					Wui::EndModalFrame(ctx);
				}
			}
			if (execute)
			{
				for (const auto& item : m_DropImports)
				{
					if (!item.Model)
					{
						ImportDroppedTexture(item.Source, rect, item.Target);
						continue;
					}
					const auto dest = item.Target.parent_path().lexically_relative(m_DropRoot).generic_string();
					std::string message;
					const bool queued = host.RequestImportModelFileToAsync(item.Source.string(), dest, m_DropRoot,
						m_Model.Scope == BrowserRootScope::EngineContent, &message);
					if (!queued) NotifyAssetFailure(item.Source.generic_u8string() + " · " + message);
					ctx.RecordOp("browser", queued ? "drop-import-queued" : "drop-import-failed",
						item.Source.filename().string(), message);
				}
				m_DropImports.clear();
			}
		}
		if (m_TextureEpoch != host.TextureEpoch())
		{
			m_TextureEpoch = host.TextureEpoch();
			m_DirIcon = nullptr;
			m_FileIcon = nullptr;
			m_DirIconId = 0;
			m_FileIconId = 0;
		}
		if (!m_DirIcon)
			m_DirIcon = TextureLibrary::Get().Get(EditorResourcePath("assets/icons/ContentBrowser/DirectoryIcon.wtex"), /*srgb*/ true);
		if (!m_FileIcon)
			m_FileIcon = TextureLibrary::Get().Get(EditorResourcePath("assets/icons/ContentBrowser/FileIcon.wtex"), /*srgb*/ true);
		Wui::WuiTextureRegistry& registry = Wui::WuiTextureRegistry::Get();
		if (registry.Generation() != m_IconGeneration)
		{
			m_DirIconId = registry.Register(m_DirIcon);
			m_FileIconId = registry.Register(m_FileIcon);
			m_IconGeneration = registry.Generation();
		}

		// EndFrame accepts a drop before dispatching queued clicks. A root
		// switch in that batch must finish the move against the old root.
		struct FileDragOrigin
		{
			std::filesystem::path Root, Directory, File;
			std::string Payload;
		};
		auto& origin = ctx.Persist<FileDragOrigin>(ControlId("browser.file.drag.origin"), {});
		const auto acceptFileDrop = [this, &ctx, origin]
		{
			std::string payload;
			if (m_Model.PendingDropDest.empty() || !ctx.AcceptDrop(&payload, "file:"))
				return;
			if (m_Model.Scope != BrowserRootScope::ProjectPlugins && m_Model.Scope != BrowserRootScope::ProjectSources
				&& origin.Root == m_Model.Root && origin.Directory == m_Model.Current && origin.Payload == payload
				&& IsWithinOrEqual(origin.File, m_Model.Root) && IsWithinOrEqual(m_Model.PendingDropDest, m_Model.Root))
			{
				const auto& dragged = origin.File;
				const std::filesystem::path dest = m_Model.PendingDropDest;
				auto sameOrAncestor = [](const std::filesystem::path& a, const std::filesystem::path& b)
				{
					const std::filesystem::path na = a.lexically_normal();
					const std::filesystem::path nb = b.lexically_normal();
					auto ia = na.begin();
					auto ib = nb.begin();
					while (ia != na.end() && ib != nb.end() && *ia == *ib)
					{
						++ia;
						++ib;
					}
					return ia == na.end();
				};
				const bool samePath = dragged == dest;
				const bool sameParent = dragged.parent_path() == dest;
				const bool intoOwnSubtree = !samePath && sameOrAncestor(dragged, dest);
				if (!samePath && !sameParent && !intoOwnSubtree)
				{
					const std::filesystem::path movedTo = dest / dragged.filename();
					try
					{
						std::string moveError;
						const auto blocked = BrowserDeletionError(m_Model.Root, {dragged}, true);
						if (!blocked.empty()) throw std::runtime_error(blocked);
						if (std::filesystem::relative(dest, m_Model.Root) != dest.lexically_relative(m_Model.Root)
							|| !std::filesystem::is_directory(dest))
							throw std::runtime_error(SpriteFiles::Text("目标目录已变更，未移动。", "Destination changed. Nothing moved."));
						if (Editor::ContainsProtectedThemeAssets(dragged) || Editor::IsProtectedThemeAsset(movedTo))
							throw std::runtime_error(ThemeAssetLockReason());
						if (!UiAssetOperations::Move(dragged, movedTo, &moveError))
							throw std::runtime_error(moveError);
						if (m_Ctx) m_Ctx->RecordOp("browser", "move", dragged.filename().string(), "-> " + dest.string());
						if (m_Model.Selected.erase(dragged) > 0)
							m_Model.Selected.insert(movedTo);
						if (m_Model.LastSelected == dragged)
							m_Model.LastSelected = movedTo;
						if (m_Model.Current == dragged)
						{
							m_Model.Current = movedTo;
							if (m_Model.Search[0])
								UpdateSearch();
						}
						Reveal(dest);
						InvalidateContents();
						SaveState();
					}
					catch (const std::exception& error)
					{
						WLD_CORE_ERROR("Content browser move failed: {0}", error.what());
						m_Host.Notify(error.what());
					}
				}
			}
			m_Model.PendingDropDest.clear();
		};

		std::string filePayload;
		const bool fileDrag = ctx.IsDragActive(&filePayload) && filePayload.rfind("file:", 0) == 0;
		// AcceptDrop is consumed one frame after release. A stale destination
		// must not claim a payload that was released over a different panel.
		if (fileDrag)
			m_Model.PendingDropDest.clear();
		std::optional<glm::vec2> fileRelease;
		struct FolderTarget { Wui::WuiRect Rect; std::filesystem::path Path; };
		std::vector<FolderTarget> folders;
		const auto dropFolder = [&](const Wui::WuiRect& area, const std::filesystem::path& path, float radius)
		{
			if (!fileDrag || !m_Favorites.DragKey.empty() || filePayload.find('#') != std::string::npos
				|| m_Model.Scope == BrowserRootScope::ProjectPlugins || area.W <= 0 || area.H <= 0)
				return;
			folders.push_back({ area, path });
			if (ctx.IsHovered(area))
				Wui::HighlightOutline(ctx, area, theme.Accent, radius, 2.0f);
		};
		const auto dragSource = [&](const PanelTargets::Input& input, const std::filesystem::path& path)
		{
			if (input.Cancelled)
				return;
			if (fileDrag && input.Released && !input.Activated)
				fileRelease = input.ReleasePosition;
			if (!input.Held || m_Model.Scope == BrowserRootScope::ProjectPlugins
				|| path == m_Model.Root || (m_Model.RenameActive && m_Model.RenameTarget == path))
				return;
			if (input.Pressed)
			{
				std::string logical = path.lexically_relative(m_Model.Root).generic_u8string();
				if (m_Model.Scope == BrowserRootScope::EngineContent)
					logical = "engine/" + logical;
				origin = { m_Model.Root, m_Model.Current, path, "file:" + logical };
				ctx.BeginDrag(ControlId("browser.drag." + logical), "file:" + logical);
			}
			ctx.SetCursor(Wui::WuiCursor::Hand);
		};

		if (!m_Toolbar)
		{
			m_Toolbar = std::make_shared<Wui::WuiBox>();
			m_Toolbar->Direction = Wui::WuiDirection::Row;
			m_Toolbar->Gap = 6;
			m_Toolbar->AlignCross = Wui::WuiAlign::Center;

			auto addButton = [&](const std::string& label, std::function<void()> action, float width,
				bool centerLabel = false)
			{
				auto button = std::make_shared<Wui::WuiButton>();
				button->Label = label;
				button->CenterLabel = centerLabel;
				button->OnClick = BindCommand(std::move(action));
				m_Toolbar->Add(button, { width, width, 0, 24, 0 });
				return button;
			};
			m_Breadcrumbs = std::make_shared<Wui::WuiBox>();
			m_Breadcrumbs->Direction = Wui::WuiDirection::Row;
			m_Breadcrumbs->Gap = 4;
			m_Breadcrumbs->AlignCross = Wui::WuiAlign::Center;
			auto toolbarSpacer = std::make_shared<Wui::WuiSpacer>();
			m_Toolbar->Add(toolbarSpacer, { 8, 1e30f, 0, 24, 1 });

			m_MoreButton = addButton("…", [this] { m_ToolbarMenuOpen = true; if (m_Ctx) { m_Ctx->ClosePopup(ControlId("browser.filter.type.popup")); m_Ctx->ClosePopup(ControlId("browser.filter.lod.popup")); } }, 30, true);
			m_MoreButton->SetId(ControlId("browser.more"));
			m_MoreButton->CenterLabel = true;

			m_SearchField = std::make_shared<Wui::WuiTextField>();
			m_SearchField->SetId(ControlId("browser.search"));
			m_SearchField->A11yLabel = Wui::Tr("panel.content_browser.search.a11y", "Search assets");
			m_SearchField->A11yPlaceholder = Wui::Tr("panel.content_browser.search.hint", "Search assets…");
			m_SearchField->Buffer = &m_Model.SearchEdit;
			m_SearchField->OnCommit = [this]
				{
					std::strncpy(m_Model.Search, m_Model.SearchEdit.c_str(), sizeof(m_Model.Search) - 1);
					m_Model.Search[sizeof(m_Model.Search) - 1] = 0;
					UpdateSearch();
					SaveState();
				};
			m_Toolbar->Add(m_SearchField, { 140, 162, 0, 24, 0 });
		}

		if (ctx.Input().Alt && !Wui::WuiTextFocus::Get().Active() && !ctx.Modal() && !ctx.HasOpenPopup()
			&& ctx.KeyboardPanel() == ctx.BindingScope())
		{
			if (ctx.WasKeyPressed(KeyCodes::Left) && m_Model.HistoryIndex > 0)
				GoBack();
			else if (ctx.WasKeyPressed(KeyCodes::Right)
				&& m_Model.HistoryIndex < static_cast<int>(m_Model.History.size()) - 1)
			{
				++m_Model.HistoryIndex;
				m_Model.PendingDropDest.clear();
				m_Model.Current = m_Model.History[m_Model.HistoryIndex];
				m_Model.Selected.clear();
				m_Model.LastSelected.clear();
				Reveal(m_Model.Current);
				m_Model.ListingDirty = true;
				m_Model.ListingStamp = {};
				SaveState();
				if (m_Model.Search[0])
					UpdateSearch();
			}
			else if (ctx.WasKeyPressed(KeyCodes::Up) && m_Model.Current != m_Model.Root)
				GoUp();
		}

		if (m_LastCrumbPath != m_Model.Current)
		{
			m_LastCrumbPath = m_Model.Current;
			m_CrumbButtons.clear();
			m_CrumbDests.clear();
			m_CrumbLabels.clear();
			m_Breadcrumbs->Clear();
			const auto addCrumb = [&](const std::string& label, const std::filesystem::path& destination)
			{
				auto button = std::make_shared<Wui::WuiButton>();
				button->Label = label;
				button->OnClick = BindCommand([this, destination] { Navigate(destination); });
				m_Breadcrumbs->Add(button, { static_cast<float>(label.size() * 8 + 20), static_cast<float>(label.size() * 8 + 20), 0, 24, 0 });
				m_CrumbButtons.push_back(button);
				m_CrumbDests.push_back(destination);
				m_CrumbLabels.push_back(label);
			};
			addCrumb(Wui::Tr("panel.content_browser.root", "Root"), m_Model.Root);
			const auto addCrumbSeparator = [&]()
			{
				auto separator = std::make_shared<Wui::WuiLabel>();
				separator->Text = "›";
				separator->Color = theme.TextMuted;
				separator->FontSize = 13.0f;
				separator->FixedWidth = 12.0f;
				m_Breadcrumbs->Add(separator, { 12.0f, 12.0f, 0, 24, 0 });
			};
			std::filesystem::path accumulated = m_Model.Root;
			std::vector<std::string> parts;
			for (const auto& part : m_Model.Current.lexically_relative(m_Model.Root))
			{
				if (part == "." || part.empty())
					continue;
				parts.push_back(part.string());
			}
			const size_t firstShown = parts.size() > 3 ? parts.size() - 2 : 0;
			if (firstShown > 0)
			{
				auto dots = std::make_shared<Wui::WuiLabel>();
				dots->Text = "…";
				dots->Color = theme.TextMuted;
				dots->FontSize = 13.0f;
				dots->FixedWidth = 14.0f;
				m_Breadcrumbs->Add(dots, { 14.0f, 14.0f, 0, 24, 0 });
				for (size_t i = 0; i < firstShown; ++i)
					accumulated /= parts[i];
			}
			for (size_t i = firstShown; i < parts.size(); ++i)
			{
				accumulated /= parts[i];
				addCrumbSeparator();
				addCrumb(parts[i], accumulated);
			}
		}

		Wui::LayoutWidgetTree(m_Toolbar, { rect.X + 6, rect.Y + 6, rect.W - 12, 24 });
		Wui::WuiPaintContext toolbarPaint(ctx);
		m_Toolbar->Paint(toolbarPaint);
		int activeTypeCount = 0;
		std::string singleTypeName;
		for (const auto& opt : kTypeOptions)
		{
			if ((m_Model.TypeFilterMask & opt.Bit) != 0u)
			{
				++activeTypeCount;
				singleTypeName = Wui::Tr(opt.Key, opt.Fallback);
			}
		}
		const std::string typeBtnLabel = activeTypeCount == 0
			? Wui::Tr("panel.content_browser.filter.type_all", "Type: All")
			: (activeTypeCount == 1
				? (Wui::Tr("panel.content_browser.filter.type_prefix", "Type: ") + singleTypeName)
				: Wui::TrFormat("panel.content_browser.filter.type_multi", "Type ({count})", { { "count", std::to_string(activeTypeCount) } }));
		const std::string lodBtnLabel = m_Model.LodFilter == BrowserLodFilter::All
			? Wui::Tr("panel.content_browser.filter.lod_all", "LOD: All")
			: (m_Model.LodFilter == BrowserLodFilter::HideLod
				? Wui::Tr("panel.content_browser.filter.lod_hide", "LOD: Hide")
				: Wui::Tr("panel.content_browser.filter.lod_only", "LOD: Only"));
		const bool hasActiveFilters = m_Model.TypeFilterMask != 0u || m_Model.LodFilter != BrowserLodFilter::All;
		const Wui::WuiId typeFilterBtnId = ControlId("browser.filter.type");
		const Wui::WuiId typeFilterPopupId = ControlId("browser.filter.type.popup");
		const Wui::WuiId lodFilterBtnId = ControlId("browser.filter.lod");
		const Wui::WuiId lodFilterPopupId = ControlId("browser.filter.lod.popup");
		const Wui::WuiRect moreOrSearchRef = m_MoreButton ? m_MoreButton->Rect() : m_SearchField->Rect();
		float toolRight = moreOrSearchRef.X - 16.0f;
		const float maxFilterSpace = std::max(0.0f, toolRight - (rect.X + 76.0f));
		const float clearBtnW = hasActiveFilters ? 24.0f : 0.0f;
		const float clearGap = hasActiveFilters ? 4.0f : 0.0f;
		float lodBtnW = Wui::DropdownButtonWidth(ctx, lodBtnLabel, 12.0f, 74.0f);
		float typeBtnW = Wui::DropdownButtonWidth(ctx, typeBtnLabel, 12.0f, 78.0f);
		const float neededFilterW = typeBtnW + 6.0f + lodBtnW + clearGap + clearBtnW;
		const bool filtersInSecondRow = maxFilterSpace < 120.0f;
		const float availFilterRowW = filtersInSecondRow ? std::max(80.0f, rect.W - 12.0f) : maxFilterSpace;
		if (neededFilterW > availFilterRowW)
		{
			const float availTwo = std::max(80.0f, availFilterRowW - 6.0f - clearGap - clearBtnW);
			const float sumTwo = std::max(1.0f, typeBtnW + lodBtnW);
			typeBtnW = std::max(40.0f, std::floor(availTwo * (typeBtnW / sumTwo)));
			lodBtnW = std::max(40.0f, availTwo - typeBtnW);
		}
		Wui::WuiRect clearFilterRect {};
		Wui::WuiRect lodBtnRect {};
		Wui::WuiRect typeBtnRect {};
		if (!filtersInSecondRow)
		{
			if (hasActiveFilters)
			{
				clearFilterRect = { toolRight - clearBtnW, rect.Y + 6.0f, clearBtnW, 24.0f };
				toolRight -= clearBtnW + clearGap;
			}
			lodBtnRect = { toolRight - lodBtnW, rect.Y + 6.0f, lodBtnW, 24.0f };
			toolRight -= lodBtnW + 6.0f;
			typeBtnRect = { toolRight - typeBtnW, rect.Y + 6.0f, typeBtnW, 24.0f };
			toolRight -= typeBtnW + 8.0f;
		}
		else
		{
			float fx = rect.X + 6.0f;
			const float fy = rect.Y + 34.0f;
			typeBtnRect = { fx, fy, typeBtnW, 24.0f };
			fx += typeBtnW + 6.0f;
			lodBtnRect = { fx, fy, lodBtnW, 24.0f };
			fx += lodBtnW + clearGap;
			if (hasActiveFilters)
				clearFilterRect = { fx, fy, clearBtnW, 24.0f };
		}
		{
			const float budgetRight = (!filtersInSecondRow ? typeBtnRect.X : moreOrSearchRef.X) - 12.0f;
			float x = rect.X + 6.0f;
			for (size_t i = 0; i < m_CrumbLabels.size(); ++i)
			{
				const std::string& label = m_CrumbLabels[i];
				const bool last = (i + 1) == m_CrumbLabels.size();
				const float width = std::min(180.0f, ctx.MeasureTextWidth(label, 13.0f) + 18.0f);
				if (!last && x + width > budgetRight)
				{
					Wui::Label(ctx, { x, rect.Y + 11.0f }, "…", theme.TextMuted, 12.0f);
					x += 16.0f;
					continue;
				}
				const float clampedW = std::min(width, std::max(28.0f, budgetRight - x));
				const Wui::WuiRect crumb { x, rect.Y + 6.0f, clampedW, 24.0f };
				const std::string shownCrumb = EllipsizeToWidth(ctx, label, std::max(8.0f, clampedW - 14.0f), 13.0f);
				const Wui::WuiId crumbId = ControlId("browser.crumb." + std::to_string(i));
				if (Wui::Button(ctx, crumbId, crumb, shownCrumb.empty() ? label : shownCrumb, theme) && !last)
					Navigate(m_CrumbDests[i]);
				dropFolder(crumb, m_CrumbDests[i], 2.0f);
				Wui::WuiAccessNode node;
				node.Id = crumbId;
				node.Window = Wui::WuiAccessibility::Get().CurrentWindow();
				node.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
				node.Kind = "crumb";
				node.Label = label;
				node.Value = last ? "current" : "parent";
				node.Rect = crumb;
				node.Enabled = true;
				node.Interactive = !last;
				node.Visible = true;
				Wui::WuiAccessibility::Get().Register(node);
				if (!last)
					Wui::Label(ctx, { crumb.X + crumb.W + 2.0f, rect.Y + 11.0f }, "›", theme.TextMuted, 12.0f);
				x += clampedW + 14.0f;
			}
		}

		bool openedTypeFilterThisFrame = false;
		bool openedLodFilterThisFrame = false;
		{
			const auto separator = [&](const Wui::WuiRect& firstOfGroup)
			{
				Wui::PanelBackground(ctx, { firstOfGroup.X - 8.0f, rect.Y + 9.0f, 1.0f, 18.0f },
					theme.Border, 0.0f);
			};
			if (typeBtnRect.W > 0.0f)
			{
				if (!filtersInSecondRow) separator(typeBtnRect);
				Wui::Tooltip(ctx, typeBtnRect, Wui::Tr("panel.content_browser.filter.type.tooltip",
					"Filter assets by type (click entries to toggle multiple asset types)"));
				if (Wui::DropdownButton(ctx, typeFilterBtnId, typeBtnRect, typeBtnLabel, theme, ctx.IsPopupOpen(typeFilterPopupId), 12.0f))
				{
					if (ctx.IsPopupOpen(typeFilterPopupId)) ctx.ClosePopup(typeFilterPopupId);
					else { ctx.ClosePopup(lodFilterPopupId); ctx.ClosePopup(ControlId("browser.toolbar.menu")); ctx.OpenPopup(typeFilterPopupId); openedTypeFilterThisFrame = true; }
				}
				Wui::Tooltip(ctx, lodBtnRect, Wui::Tr("panel.content_browser.filter.lod.tooltip",
					"Filter LOD assets (*_LOD1, *_LOD2, ...): show all, hide LODs, or show only LODs"));
				if (Wui::DropdownButton(ctx, lodFilterBtnId, lodBtnRect, lodBtnLabel, theme, ctx.IsPopupOpen(lodFilterPopupId), 12.0f))
				{
					if (ctx.IsPopupOpen(lodFilterPopupId)) ctx.ClosePopup(lodFilterPopupId);
					else { ctx.ClosePopup(typeFilterPopupId); ctx.ClosePopup(ControlId("browser.toolbar.menu")); ctx.OpenPopup(lodFilterPopupId); openedLodFilterThisFrame = true; }
				}
				if (clearFilterRect.W > 0.0f && Wui::ActionButton(ctx, ControlId("browser.filter.clear"), clearFilterRect, "×", theme, true,
					Wui::Tr("panel.content_browser.filter.clear.tooltip", "Clear type and LOD filters")))
				{
					m_Model.TypeFilterMask = 0u; m_Model.LodFilter = BrowserLodFilter::All; m_Model.ContentScroll = 0.0f; SaveState();
				}
			}
			separator(m_SearchField->Rect());
			if (m_MoreButton)
				separator(m_MoreButton->Rect());

			if (m_MoreButton)
				Wui::Tooltip(ctx, m_MoreButton->Rect(), Wui::Tr("panel.content_browser.more.tooltip",
					"More actions: New / Refresh / View / Back-Forward (Alt+←/→/↑)"));
			if (m_MoreButton)
			{
				Wui::WuiAccessNode node;
				node.Id = ControlId("browser.more");
				node.Focused = ctx.Focus() == node.Id;
				node.Window = Wui::WuiAccessibility::Get().CurrentWindow();
				node.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
				node.Kind = "button";
				node.Label = "…";
				node.Value = ctx.IsPopupOpen(ControlId("browser.toolbar.menu")) ? "open" : "closed";
				node.Tooltip = Wui::Tr("panel.content_browser.more.tooltip",
					"More actions: New / Refresh / View / Back-Forward (Alt+←/→/↑)");
				node.Rect = m_MoreButton->Rect();
				Wui::WuiAccessibility::Get().Register(node);
			}
			const Wui::WuiRect searchRect = m_SearchField->Rect();
			if (m_Model.SearchEdit.empty())
				Wui::Label(ctx, { searchRect.X + 8.0f, searchRect.Y + 5.0f },
					Wui::Tr("panel.content_browser.search.hint", "Search assets…"), theme.TextDisabled, 12.0f);
			else
			{
				const Wui::WuiRect clearRect { searchRect.X + searchRect.W - 20.0f, searchRect.Y + 2.0f, 18.0f, 20.0f };
				if (Wui::Button(ctx, ControlId("browser.search.clearfield"), clearRect, "x", theme))
				{
					m_Model.SearchEdit.clear();
					m_Model.Search[0] = 0;
					UpdateSearch();
					SaveState();
				}
				Wui::Tooltip(ctx, clearRect, Wui::Tr("panel.content_browser.search.clear.tooltip", "Clear search"));
			}
		}

		float y = rect.Y + (filtersInSecondRow ? 66.0f : 38.0f);

		const float treeW = std::min(std::max(0.0f, rect.W), std::min(208.0f, std::max(128.0f, rect.W - 112.0f)));
		const Wui::WuiRect sidebar { rect.X, y, treeW, std::max(0.0f, rect.H - (y - rect.Y)) };
		Wui::PanelBackground(ctx, sidebar, theme.PanelBg);
		const float favoriteHeight = RenderFavorites(ctx, sidebar, theme);
		const Wui::WuiRect treeRect { sidebar.X, sidebar.Y + favoriteHeight, sidebar.W, sidebar.H - favoriteHeight };
		RefreshTree(false);
		const float kRootRowH = 22.0f;
		const bool sourcesAvailable = ProjectSourcesAvailable();
		const bool pluginsAvailable = ProjectPluginsAvailable();
		const bool engineAvailable = EngineContentAvailable();
		const float treeListTop = treeRect.Y + kRootRowH * 4.0f + 1.0f;
		const float markWidth = SupportsFavorites() ? kFavoriteMarkSize + theme.PadSmall : 0.0f;
		const Wui::WuiRect treeListRect { treeRect.X, treeListTop, std::max(0.0f, treeRect.W - markWidth),
			std::max(0.0f, treeRect.H - (treeListTop - treeRect.Y)) };
		if (treeRect.H > 0.0f)
		{
			const Wui::WuiRect contentRow { treeRect.X, treeRect.Y, treeRect.W, kRootRowH };
			const Wui::WuiRect engineRow { treeRect.X, treeRect.Y + kRootRowH, treeRect.W, kRootRowH };
			const Wui::WuiRect sourcesRow { treeRect.X, treeRect.Y + kRootRowH * 2.0f, treeRect.W, kRootRowH };
			const Wui::WuiRect pluginsRow { treeRect.X, treeRect.Y + kRootRowH * 3.0f, treeRect.W, kRootRowH };
			const std::string contentLabel = Wui::Tr("panel.content_browser.root.content", "(Content)");
			const std::string engineLabel = Wui::Tr("panel.content_browser.root.engine_content", "(Engine)");
			const std::string sourcesLabel = Wui::Tr("panel.content_browser.root.project_sources", "Project C++");
			const std::string pluginsLabel = Wui::Tr("panel.content_browser.root.project_plugins", "Project Plugins");
			const std::string contentTooltip = Wui::Tr("panel.content_browser.root.content.tooltip",
				"Content root: <project>/assets — scenes, materials, textures, prefabs, scripts.");
			const std::string sourcesTooltip = sourcesAvailable
				? Wui::Tr("panel.content_browser.root.project_sources.tooltip",
					"Project C++ (<project>/src): same grid/list, type column and search as assets; "
					"double-click a file to open it in Visual Studio.")
				: Wui::Tr("panel.content_browser.src.root_unavailable",
					"Open or create a project first — project C++ lives in <project>/src.");
			const std::string pluginsTooltip = pluginsAvailable
				? Wui::Tr("panel.content_browser.root.project_plugins.tooltip",
					"Project plugins (<project>/plugins): same grid/list, type column and search as assets; "
					"read-only — double-click a C++ file or plugin.we.yaml to open it in Visual Studio.")
				: Wui::Tr("panel.content_browser.plugins.root_unavailable",
					"Open a project with a plugins/ directory first — project plugins live in <project>/plugins.");
			const auto rootRow = [&](const Wui::WuiRect& row, BrowserRootScope scope, const char* idText,
				const std::string& label, const std::string& tooltip, const std::filesystem::path& root,
				bool enabled)
			{
				const bool active = m_Model.Scope == scope;
				const bool hovered = enabled && ctx.IsHovered(row);
				const auto id = ControlId(idText);
				const auto input = ctx.RouteActionTarget(id, row, "list-item", enabled, std::filesystem::hash_value(root));
				if (input.Activated)
					QueueCommand(ctx, [this, scope, acceptFileDrop] { acceptFileDrop(); SwitchRoot(scope); });
				Wui::PanelBackground(ctx, row, hovered && input.Held ? theme.ActiveBg :
					active ? theme.Selection : (hovered ? theme.HoverBg : theme.PanelHeader), theme.Radius);
				if (active)
					Wui::PanelBackground(ctx, { row.X + theme.PadSmall, row.Y + theme.PadSmall,
						theme.PadSmall, row.H - 2 * theme.PadSmall }, theme.Accent, theme.PadSmall * 0.5f);
				if (enabled)
				{
					ctx.RegisterFocusable(id, row);
					Wui::DrawFocusRing(ctx, row, id, theme);
				}
				Wui::Label(ctx, { row.X + 20.0f, row.Y + (row.H - 13.0f) * 0.5f }, label,
					enabled ? (active ? theme.TextBright : theme.Text) : theme.TextDisabled, 13.0f);
				Wui::WuiAccessNode node;
				node.Id = id;
				node.Window = Wui::WuiAccessibility::Get().CurrentWindow();
				node.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
				node.Kind = "list-item";
				node.Label = label;
				node.Value = root.generic_string();
				node.Tooltip = tooltip;
				node.Rect = row;
				node.Enabled = enabled;
				node.Focused = ctx.Focus() == id;
				if (active) node.States = "selected";
				node.Interactive = true;
				node.Visible = true;
				Wui::WuiAccessibility::Get().Register(node);
				if (ctx.IsHovered(row))
				{
					if (enabled)
						ctx.SetCursor(Wui::WuiCursor::Hand);
					if (!tooltip.empty())
						ctx.SetTooltip(tooltip);
				}
			};
			rootRow(contentRow, BrowserRootScope::Content, "browser.root.content", contentLabel,
				contentTooltip, m_Model.ContentRoot, true);
			rootRow(engineRow, BrowserRootScope::EngineContent, "browser.root.engine-content", engineLabel,
				Wui::Tr("panel.content_browser.root.engine_content.tooltip", "Browse assets supplied with the engine."),
				EngineContentRoot(), engineAvailable);
			rootRow(sourcesRow, BrowserRootScope::ProjectSources, "browser.root.project-sources",
				sourcesLabel, sourcesTooltip, ProjectSourceRoot(), sourcesAvailable);
			rootRow(pluginsRow, BrowserRootScope::ProjectPlugins, "browser.root.project-plugins",
				pluginsLabel, pluginsTooltip, ProjectPluginsRoot(), pluginsAvailable);
			Wui::PanelBackground(ctx, { treeRect.X + 8.0f, treeListTop - 1.0f, treeRect.W - 16.0f, 1.0f },
				theme.Border, 0.0f);
		}
		UpdateDirectoryRows();
		const auto& visibleNodes = m_DirectoryRows.NodeIndices;
		const auto& treeItems = m_DirectoryRows.Items;
		auto visibleNode = [&](size_t row) -> const BrowserDirNode& {
			return m_Model.DirTree[visibleNodes[row]];
		};
		bool treeRenameDrawn = false;
		if (treeListRect.H > 0.0f)
		{
			const auto treeId = ControlId("browser.tree");
			const float previousScroll = m_Model.TreeScroll;
			Wui::TreeViewResult tree = Wui::TreeView(ctx, treeListRect, treeItems, 22.0f, m_Model.TreeScroll, theme, treeId);
			// The first asynchronous scan has no rows yet. Preserve the saved
			// offset until TreeView can clamp it against the actual directory.
			if (treeItems.empty() && m_AsyncTreeRunning)
				m_Model.TreeScroll = previousScroll;
			else if (m_Model.TreeScroll != previousScroll)
				SaveState();
			if (tree.KeyMoveTo >= 0 && tree.KeyMoveTo < static_cast<int>(visibleNodes.size()))
			{
				Navigate(visibleNode(tree.KeyMoveTo).Path);
				m_Model.TreeScroll = std::max(0.0f, 22.0f * static_cast<float>(tree.KeyMoveTo) - treeListRect.H * 0.5f);
			}
			else if (tree.KeyToggleExpand >= 0 && tree.KeyToggleExpand < static_cast<int>(visibleNodes.size()))
			{
				const std::filesystem::path& path = visibleNode(tree.KeyToggleExpand).Path;
				if (path != m_Model.Root)
				{
					if (treeItems[tree.KeyToggleExpand].Expanded)
						m_Model.TreeOpen.erase(path);
					else
						m_Model.TreeOpen.insert(path);
					SaveState();
				}
			}
			else if (tree.KeyActivate >= 0 && tree.KeyActivate < static_cast<int>(visibleNodes.size()))
			{
				Navigate(visibleNode(tree.KeyActivate).Path);
			}
			// TreeView owns keyboard navigation and drawing. Its scroll clip is
			// already popped, so clip the retained pointer targets explicitly.
			for (size_t i = 0; i < visibleNodes.size(); ++i)
			{
				const BrowserDirNode& node = visibleNode(i);
				if (i >= tree.ItemRects.size() || i >= tree.ArrowRects.size())
					break;
				const Wui::WuiRect& row = tree.ItemRects[i];
				auto visible = Wui::IntersectRect(row, treeListRect);
				if (visible.W <= 0 || visible.H <= 0)
					continue;
				// The trailing mark belongs to the folder, including for right-click and drag.
				visible.W = treeRect.X + treeRect.W - visible.X;
				const auto& item = treeItems[i];
				const auto binding = std::filesystem::hash_value(node.Path);
				const bool renaming = m_Model.RenameActive && m_Model.RenameTarget == node.Path && m_TreeRenameTarget == node.Path;
				auto label = visible;
				if (item.HasChildren)
				{
					const auto arrow = Wui::IntersectRect(tree.ArrowRects[i], visible);
					label.X += arrow.W;
					label.W -= arrow.W;
					const auto toggle = ctx.RouteActionTarget(item.Id, arrow, "tree-arrow", !renaming, binding);
					if (toggle.Pressed)
						ctx.SetFocus(treeId);
					if (toggle.Activated)
					{
						if (item.Expanded) m_Model.TreeOpen.erase(node.Path);
						else m_Model.TreeOpen.insert(node.Path);
						SaveState();
					}
				}
				const auto input = ctx.RouteActionTarget(item.Id, label, "tree-item", !renaming, binding);
				if (input.Pressed)
					ctx.SetFocus(treeId);
				dragSource(input, node.Path);
				if (input.Activated && (!fileDrag || input.Released))
					QueueCommand(ctx, [this, path = node.Path, root = m_Model.Root] {
						if (m_Model.Root == root) Navigate(path);
					});
				const auto context = PanelTargets::ContextPress(ctx, item.Id, visible, binding, !renaming);
				const bool keyboardMenu = item.Selected && ctx.Focus() == treeId && !renaming && !ctx.HasOpenPopup()
					&& !ctx.Modal() && !Wui::WuiTextFocus::Get().Active()
					&& (ctx.WasKeyPressed(KeyCodes::Menu) || (ctx.Input().Shift && ctx.WasKeyPressed(KeyCodes::F10)));
				if (context.Pressed || keyboardMenu)
				{
					ctx.CloseAllPopups();
					m_TreeMenuPath = node.Path;
					m_TreeMenuPos = keyboardMenu ? glm::vec2(visible.X, visible.Y + visible.H) : context.PressPosition;
					ctx.OpenPopup(ControlId("browser.tree.context"));
				}
				if (SupportsFavorites() && !renaming && node.Path != m_Model.Root && visible.H >= 16.0f)
				{
					std::string key = node.Path.lexically_relative(m_Model.Root).generic_u8string();
					if (m_Model.Scope == BrowserRootScope::EngineContent) key = "engine/" + key;
					RenderFavoriteMark(ctx, { treeListRect.X + treeListRect.W, visible.Y, kFavoriteMarkSize, visible.H },
						key, "tree", theme);
				}
				if (m_TreeMenuPath == node.Path && ctx.IsPopupOpen(ControlId("browser.tree.context")))
					Wui::HighlightOutline(ctx, visible, theme.Accent, theme.Radius, 1.0f);
				if (!treeRenameDrawn && renaming)
				{
					ctx.PushClipRect(treeListRect);
					RenderRenameField(ctx, node.Path,
						{ row.X + 18.0f, row.Y + 1.0f, std::max(60.0f, row.W - 22.0f), row.H - 2.0f }, theme);
					ctx.PopClipRect();
					treeRenameDrawn = true;
				}
				dropFolder(visible, node.Path, 2.0f);
			}
		}

		const Wui::WuiId toolbarPopup = ControlId("browser.toolbar.menu");
		if (m_ToolbarMenuOpen)
		{
			m_ToolbarMenuOpen = false;
			ctx.CloseAllPopups();
			m_ToolbarMenuPos = m_MoreButton
				? glm::vec2 { m_MoreButton->Rect().X, m_MoreButton->Rect().Y + m_MoreButton->Rect().H + 2.0f }
				: glm::vec2 { rect.X + 6.0f, rect.Y + 32.0f };
			ctx.OpenPopup(toolbarPopup);
		}
		Wui::WuiRect tbPanel {};
		const bool toolbarSourcesScope = m_Model.Scope == BrowserRootScope::ProjectSources;
		const bool toolbarPluginsScope = m_Model.Scope == BrowserRootScope::ProjectPlugins;
		const bool toolbarThemeLocked = ctx.IsPopupOpen(toolbarPopup) && Editor::IsProtectedThemeAsset(m_Model.Current);
		if (!(m_NewMenuOwner == 1 && CompactNewMenu(ctx))
			&& Wui::BeginAutoPopup(ctx, toolbarPopup, m_ToolbarMenuPos, 236.0f, &tbPanel, theme, 4.0f, 7.0f * 22.0f + 8.0f))
		{
			const float itemH = 22.0f;
			const auto goForward = [this]
			{
				if (m_Model.HistoryIndex >= static_cast<int>(m_Model.History.size()) - 1)
					return;
				++m_Model.HistoryIndex;
				m_Model.Current = m_Model.History[m_Model.HistoryIndex];
				m_Model.Selected.clear();
				m_Model.LastSelected.clear();
				Reveal(m_Model.Current);
				m_Model.ListingDirty = true;
				m_Model.ListingStamp = {};
				SaveState();
				if (m_Model.Search[0])
					UpdateSearch();
			};
			auto item = [&](int index, const std::string& label, bool enabled, std::function<void()> action)
			{
				const Wui::WuiRect row { tbPanel.X + 4.0f,
					tbPanel.Y + 4.0f + itemH * static_cast<float>(index), tbPanel.W - 8.0f, itemH };
				const Wui::WuiId itemId = ControlId("browser.toolbar.menu." + std::to_string(index));
				if (Wui::MenuCommand(ctx, itemId, row, label, theme, index == 3 ? "locate" : "", {}, enabled) && enabled)
				{
					action();
					ctx.ClosePopup(toolbarPopup);
				}
			};
			const Wui::WuiRect newRow { tbPanel.X + 4.0f, tbPanel.Y + 4.0f, tbPanel.W - 8.0f, itemH };
			const std::string readOnlyLockedReason = Wui::Tr("panel.content_browser.src.locked_reason",
				"C++ sources are built by CMake — rename or delete them in Visual Studio or File Explorer.");
			if (toolbarSourcesScope)
			{
				const std::string newCppLabel = Wui::Tr("panel.content_browser.toolbar.new_cpp", "New C++ …");
				if (Wui::MenuCommand(ctx, ControlId("browser.toolbar.menu.newcpp"), newRow, newCppLabel, theme, "add"))
				{
					m_Host.RequestNewCppScript();
					ctx.ClosePopup(toolbarPopup);
				}
			}
			else if (toolbarPluginsScope || toolbarThemeLocked)
			{
				const std::string newLockedLabel = Wui::Tr("panel.content_browser.toolbar.new_locked", "New…");
				const Wui::WuiId newLockedId = ControlId("browser.toolbar.menu.newlocked");
				if (!Wui::MenuCommand(ctx, newLockedId, newRow, newLockedLabel, theme, "add", {}, false))
					RegisterDisabledMenuItem(ctx, newLockedId, newRow, newLockedLabel,
						toolbarThemeLocked ? ThemeAssetLockReason() : readOnlyLockedReason);
			}
			else
				RenderNewAssetRow(ctx, ControlId("browser.toolbar.menu.0"), newRow, theme);
			item(1, Wui::Tr("panel.content_browser.refresh", "Refresh"), true, [this]
				{
					InvalidateContents();
					if (m_Model.Search[0])
						UpdateSearch();
				});
			item(2, m_Model.ListMode
					? Wui::Tr("panel.content_browser.menu.to_grid", "View: Switch to Grid")
					: Wui::Tr("panel.content_browser.menu.to_list", "View: Switch to List"),
				true, [this] { m_Model.ListMode = !m_Model.ListMode; SaveState(); });
			item(3, Wui::Tr("panel.content_browser.menu.reveal", "Open in Explorer"),
				m_Model.Current != m_Model.Root, [this] { OpenFolderInExplorer(m_Model.Current); });
			item(4, Wui::Tr("panel.content_browser.menu.back", "Back") + "   (Alt+←)",
				m_Model.HistoryIndex > 0, [this] { GoBack(); });
			item(5, Wui::Tr("panel.content_browser.menu.forward", "Forward") + "   (Alt+→)",
				m_Model.HistoryIndex < static_cast<int>(m_Model.History.size()) - 1, goForward);
			item(6, Wui::Tr("panel.content_browser.menu.up", "Up") + "   (Alt+↑)",
				m_Model.Current != m_Model.Root, [this] { GoUp(); });
			tbPanel = Wui::EndAutoPopup(ctx, toolbarPopup, theme, false, nullptr);
		}
		if (ctx.IsPopupOpen(toolbarPopup))
			RenderNewAssetMenu(ctx, toolbarPopup, 1, !toolbarSourcesScope && !toolbarPluginsScope && !toolbarThemeLocked,
				"browser.toolbar.menu.new.", m_ToolbarMenuPos, tbPanel, theme);
		else if (m_NewMenuOwner == 1)
		{
			SetNewMenuOwner(0);
		}

		const Wui::WuiId treePopup = ControlId("browser.tree.context");
		if (ctx.IsPopupOpen(treePopup) && !m_TreeMenuPath.empty())
		{
			const bool treeRoot = m_TreeMenuPath == m_Model.Root;
			const bool treeSourcesScope = m_Model.Scope == BrowserRootScope::ProjectSources;
			const bool treePluginsScope = m_Model.Scope == BrowserRootScope::ProjectPlugins;
			const bool treeThemeLocked = Editor::IsProtectedThemeAsset(m_TreeMenuPath);
			const bool treeReadOnlyScope = treeSourcesScope || treePluginsScope || treeThemeLocked;
			const bool treeContainsLocked = treeThemeLocked || Editor::ContainsProtectedThemeAssets(m_TreeMenuPath);
			const auto treeDeleteError = BrowserDeletionError(m_Model.Root, {m_TreeMenuPath}, false);
			const std::string treeLockedReason = treeContainsLocked ? ThemeAssetLockReason() : Wui::Tr("panel.content_browser.src.locked_reason",
				"C++ sources are built by CMake — rename or delete them in Visual Studio or File Explorer.");
			struct TreeMenuItemLoc
			{
				std::string Label;
				Wui::WuiId Id;
				bool Enabled;
				std::function<void()> Action;
			};
			const std::vector<TreeMenuItemLoc> items = {
				{ Wui::Tr("panel.content_browser.item.new_folder", "New Folder"), ControlId("browser.tree.menu.newfolder"), !treeReadOnlyScope,
					[this, &ctx]
					{
						const std::filesystem::path parent = m_TreeMenuPath;
						m_Model.TreeOpen.insert(parent);
						const std::filesystem::path created = CreateFolderIn(ctx, parent);
						if (!created.empty())
							m_TreeRenameTarget = created;
					} },
				{ Wui::Tr("panel.content_browser.item.rename", "Rename"), ControlId("browser.tree.menu.rename"), !treeRoot && !treeReadOnlyScope && !treeContainsLocked,
					[this, &ctx]
					{
						StartRename(ctx, m_TreeMenuPath);
						if (m_Model.RenameActive && m_Model.RenameTarget == m_TreeMenuPath)
							m_TreeRenameTarget = m_TreeMenuPath;
					} },
				{ Wui::Tr("panel.content_browser.item.delete", "Delete"), ControlId("browser.tree.menu.delete"), !treeRoot && !treeReadOnlyScope && !treeContainsLocked,
					[this]
					{
						m_Model.Selected.clear();
						m_Model.Selected.insert(m_TreeMenuPath);
						m_Model.LastSelected = m_TreeMenuPath;
						m_Model.ShowDeleteModal = true;
					} },
				{ Wui::Tr("panel.content_browser.menu.reveal", "Open in Explorer"), ControlId("browser.tree.menu.openinexplorer"), true,
					[this] { OpenFolderInExplorer(m_TreeMenuPath); } },
				{ Wui::Tr("panel.content_browser.refresh", "Refresh"), ControlId("browser.tree.menu.refresh"), true,
					[this]
					{
						InvalidateContents();
						if (m_Model.Search[0])
							UpdateSearch();
					} },
			};
			std::vector<BrowserCommand> commands;
			std::string logical;
			if (!treeRoot && SupportsFavorites() && LogicalPathFor(m_TreeMenuPath, &logical))
			{
				const bool starred = Editor::AssetFavoritesService::Get().Contains(logical);
				commands.push_back({ ControlId("browser.tree.menu.favorite"),
					starred ? Wui::Tr("panel.content_browser.favorites.remove", "Remove from favorites")
						: Wui::Tr("panel.content_browser.favorites.add", "Add to favorites"),
					starred ? "unstar" : "star", {}, true, false,
					[this, logical] { FavoriteResult(Editor::AssetFavoritesService::Get().Toggle(logical, true)); } });
				commands.push_back({ ControlId("browser.tree.menu.copy-path"),
					Wui::Tr("panel.content_browser.favorites.copy", "Copy logical path"), "copy", {},
					static_cast<bool>(ctx.SetClipboard), false, [&ctx, logical] { ctx.SetClipboard(logical); } });
			}
			for (const auto& item : items)
			{
				const bool danger = item.Id == ControlId("browser.tree.menu.delete");
				const auto* icon = danger ? "remove" : item.Id == ControlId("browser.tree.menu.rename") ? "rename"
					: item.Id == ControlId("browser.tree.menu.newfolder") ? "folder"
					: item.Id == ControlId("browser.tree.menu.openinexplorer") ? "locate" : "";
				const bool blocked = danger && !treeDeleteError.empty();
				commands.push_back({ item.Id, item.Label, icon, {}, item.Enabled && !blocked, danger, item.Action,
					blocked ? treeDeleteError : !item.Enabled && (treeReadOnlyScope || treeContainsLocked) ? treeLockedReason : std::string() });
			}
			RenderBrowserMenu(ctx, treePopup, m_TreeMenuPos, commands, theme, "browser-tree");
		}
		else
		{
			m_TreeMenuPath.clear();
			if (ctx.IsPopupOpen(treePopup))
				ctx.ClosePopup(treePopup);
		}

		const glm::vec2 vpSize = ctx.ViewportSize();
		constexpr float kTypePopupW = 400.0f;
		constexpr float kTypePopupEstH = 236.0f;
		const float typeBelowY = typeBtnRect.Y + typeBtnRect.H + 3.0f;
		const float typeOriginY = (vpSize.y > 0.0f && typeBelowY + kTypePopupEstH > vpSize.y - 4.0f && typeBtnRect.Y - kTypePopupEstH - 3.0f >= 4.0f)
			? (typeBtnRect.Y - kTypePopupEstH - 3.0f) : typeBelowY;
		Wui::WuiRect typePopupPanel {};
		if (!openedTypeFilterThisFrame && Wui::BeginAutoPopup(ctx, typeFilterPopupId, { typeBtnRect.X, typeOriginY }, kTypePopupW, &typePopupPanel, theme, 4.0f, kTypePopupEstH))
		{
			if (Wui::ContextMenuToggleItem(ctx, ControlId("browser.filter.type.all"), Wui::AutoPopupNextRow(ctx, 22.0f),
				Wui::Tr("panel.content_browser.filter.all_types", "All Types"), m_Model.TypeFilterMask == 0u, theme))
			{ m_Model.TypeFilterMask = 0u; m_Model.ContentScroll = 0.0f; SaveState(); }
			Wui::AutoPopupSeparator(ctx, theme);
			constexpr size_t kOptCount = sizeof(kTypeOptions) / sizeof(kTypeOptions[0]);
			for (size_t idx = 0; idx < kOptCount; idx += 2)
			{
				const Wui::WuiRect pairRow = Wui::AutoPopupNextRow(ctx, 22.0f);
				const float halfW = std::floor((pairRow.W - 4.0f) * 0.5f);
				const Wui::WuiRect leftCell { pairRow.X, pairRow.Y, halfW, pairRow.H };
				const auto& leftOpt = kTypeOptions[idx];
				if (Wui::ContextMenuToggleItem(ctx, ControlId(std::string("browser.filter.type.") + leftOpt.Id),
					leftCell, Wui::Tr(leftOpt.Key, leftOpt.Fallback), (m_Model.TypeFilterMask & leftOpt.Bit) != 0u, theme))
				{ m_Model.TypeFilterMask ^= leftOpt.Bit; m_Model.ContentScroll = 0.0f; SaveState(); }
				if (idx + 1 < kOptCount)
				{
					const Wui::WuiRect rightCell { pairRow.X + halfW + 4.0f, pairRow.Y, pairRow.W - halfW - 4.0f, pairRow.H };
					const auto& rightOpt = kTypeOptions[idx + 1];
					if (Wui::ContextMenuToggleItem(ctx, ControlId(std::string("browser.filter.type.") + rightOpt.Id),
						rightCell, Wui::Tr(rightOpt.Key, rightOpt.Fallback), (m_Model.TypeFilterMask & rightOpt.Bit) != 0u, theme))
					{ m_Model.TypeFilterMask ^= rightOpt.Bit; m_Model.ContentScroll = 0.0f; SaveState(); }
				}
			}
			if (ctx.IsKeyPressed(KeyCodes::Escape)) ctx.ClosePopup(typeFilterPopupId);
			Wui::EndAutoPopup(ctx, typeFilterPopupId, theme);
		}
		constexpr float kLodPopupEstH = 74.0f;
		const float lodBelowY = lodBtnRect.Y + lodBtnRect.H + 3.0f;
		const float lodOriginY = (vpSize.y > 0.0f && lodBelowY + kLodPopupEstH > vpSize.y - 4.0f && lodBtnRect.Y - kLodPopupEstH - 3.0f >= 4.0f)
			? (lodBtnRect.Y - kLodPopupEstH - 3.0f) : lodBelowY;
		Wui::WuiRect lodPopupPanel {};
		if (!openedLodFilterThisFrame && Wui::BeginAutoPopup(ctx, lodFilterPopupId, { lodBtnRect.X, lodOriginY }, 188.0f, &lodPopupPanel, theme, 4.0f, kLodPopupEstH))
		{
			struct LodMenuOpt { BrowserLodFilter Mode; const char* Id; const char* Key; const char* Fallback; };
			const LodMenuOpt kLodOpts[] = {
				{ BrowserLodFilter::All,     "browser.filter.lod.all",  "panel.content_browser.filter.lod.menu_all",  "All (Include LOD)" },
				{ BrowserLodFilter::HideLod, "browser.filter.lod.hide", "panel.content_browser.filter.lod.menu_hide", "Hide LOD (*_LODn)" },
				{ BrowserLodFilter::OnlyLod, "browser.filter.lod.only", "panel.content_browser.filter.lod.menu_only", "Only LOD (*_LODn)" },
			};
			for (const auto& opt : kLodOpts)
			{
				if (Wui::ContextMenuToggleItem(ctx, ControlId(opt.Id), Wui::AutoPopupNextRow(ctx, 22.0f),
					Wui::Tr(opt.Key, opt.Fallback), m_Model.LodFilter == opt.Mode, theme))
				{ m_Model.LodFilter = opt.Mode; m_Model.ContentScroll = 0.0f; SaveState(); ctx.ClosePopup(lodFilterPopupId); }
			}
			if (ctx.IsKeyPressed(KeyCodes::Escape)) ctx.ClosePopup(lodFilterPopupId);
			Wui::EndAutoPopup(ctx, lodFilterPopupId, theme);
		}
		const Wui::WuiRect content { rect.X + treeW + 6, y, std::max(0.0f, rect.W - treeW - 6), sidebar.H };
		const bool searching = m_Model.Search[0] != 0;
		const bool recursiveFilter = !searching && (m_Model.TypeFilterMask != 0u || m_Model.LodFilter == BrowserLodFilter::OnlyLod);
		if (!searching && !recursiveFilter) RefreshListing();
		else if (recursiveFilter) RefreshRecursiveListing();
		const std::vector<std::filesystem::path>& paths = searching ? m_Model.SearchResults : (recursiveFilter ? m_Model.RecursiveListing : m_Model.Listing);

		dropFolder(content, m_Model.Current, 0.0f);

		int& sortColumn = m_SortColumn;
		bool& sortAscending = m_SortAscending;
		const bool needRebuildSlices = m_Model.SlicesDirty
			|| m_Model.CachedSlicesRevision != m_Model.ListingRevision
			|| m_Model.CachedSearching != searching
			|| m_Model.CachedRecursiveFilter != recursiveFilter
			|| m_Model.CachedTypeMask != m_Model.TypeFilterMask
			|| m_Model.CachedLodFilter != m_Model.LodFilter
			|| m_Model.CachedListMode != m_Model.ListMode
			|| m_Model.CachedSortColumn != sortColumn
			|| m_Model.CachedSortAscending != sortAscending
			|| m_Model.CachedScope != m_Model.Scope;
		if (needRebuildSlices)
		{
			std::vector<BrowserSlice>& rebuilt = m_Model.CachedSlices;
			rebuilt.clear();
			rebuilt.reserve(paths.size());
			for (const std::filesystem::path& path : paths)
			{
				std::error_code dirError;
				const bool isDir = std::filesystem::is_directory(path, dirError);
				const EditorAssetType type = DescribeAssetType(path, isDir);
				if (!MatchesBrowserFilters(path, isDir, type.Kind, m_Model.TypeFilterMask, m_Model.LodFilter)) continue;
				BrowserSlice slice;
				slice.Path = path;
				slice.IsDir = isDir;
				const std::filesystem::path rel = path.lexically_relative(m_Model.Root);
				const std::string relStr = (!rel.empty() && rel.generic_string().rfind("..", 0) != 0)
					? rel.generic_u8string() : path.filename().generic_u8string();
				slice.LogicalPath = relStr;
				slice.ThumbnailPath = (m_Model.Scope == BrowserRootScope::EngineContent
					&& relStr.rfind("engine/", 0) != 0)
					? ("engine/" + relStr) : relStr;
				slice.ThumbCategory = isDir ? AssetCategory::Unknown
					: AssetThumbnailCache::DetectCategory(slice.ThumbnailPath);
				slice.Name = isDir || path.extension().empty() ? path.filename().u8string() : path.stem().u8string();
				slice.Type = type.Name;
				slice.Kind = type.Kind;
				slice.Extension = LowerExtension(path);
				slice.GeneratedSource = m_Model.Scope == BrowserRootScope::ProjectSources
					&& !slice.IsDir && IsGeneratedSourcePath(rel);
				slice.PluginManifest = !slice.IsDir && IsPluginManifestPath(path);
				if (slice.Kind == EditorAssetKind::TextureAsset && !slice.IsDir)
				{
					slice.TextureArtifactKnown = ResolveTextureBadge(
						path, &slice.TextureArtifact, &slice.HasTextureAsset);
				}
				if ((slice.Kind == EditorAssetKind::TextureSource || slice.Kind == EditorAssetKind::ModelSource)
					&& !slice.IsDir)
				{
					slice.UnexpectedSourceInContent = true;
				}
				switch (type.Kind)
				{
					case EditorAssetKind::Folder: slice.TypeLabel = Wui::Tr("asset.file.folder", "Folder"); break;
					case EditorAssetKind::Scene: slice.TypeLabel = Wui::Tr("asset.file.scene", "Scene"); break;
					case EditorAssetKind::Material: slice.TypeLabel = Wui::Tr("asset.file.material", "Material"); break;
					case EditorAssetKind::Tilemap: slice.TypeLabel = Wui::Tr("asset.file.tilemap", "Tilemap"); break;
					case EditorAssetKind::RuleTile: slice.TypeLabel = Wui::Tr("asset.file.rule_tile", "Rule Tile"); break;
					case EditorAssetKind::Curve: slice.TypeLabel = Wui::Tr("asset.file.curve", "Curve"); break;
					case EditorAssetKind::AnimGraph: slice.TypeLabel = Wui::Tr("asset.file.animgraph", "Animation Graph"); break;
					case EditorAssetKind::Skeleton: slice.TypeLabel = Wui::Tr("asset.file.skeleton", "Skeleton"); break;
					case EditorAssetKind::AnimationClip: slice.TypeLabel = Wui::Tr("asset.file.animation_clip", "Animation Clip"); break;
					case EditorAssetKind::PhysicsMaterial: slice.TypeLabel = Wui::Tr("asset.file.physics_material", "Physics Material"); break;
					case EditorAssetKind::Shader:
						slice.TypeLabel = Wui::Tr("asset.file.shader", "Material Shader");
						break;
					case EditorAssetKind::Model: slice.TypeLabel = Wui::Tr("asset.file.model", "Model"); break;
					case EditorAssetKind::ModelSource:
						slice.TypeLabel = Wui::Tr("asset.file.model_source", "glTF source (import only)"); break;
					case EditorAssetKind::UiDocument:
						slice.TypeLabel = Wui::Tr("asset.file.ui", "UI Document");
						break;
					case EditorAssetKind::TextureAsset:
						slice.TypeLabel = Wui::Tr("asset.file.texture", "Texture");
						break;
					case EditorAssetKind::TextureSource:
						slice.TypeLabel = Wui::Tr("asset.file.texture_source", "Texture source");
						break;
					case EditorAssetKind::Script:
						slice.TypeLabel = Wui::Tr(type.LocalizationKey ? type.LocalizationKey : "asset.file.script",
							type.Name);
						break;
					case EditorAssetKind::CppHeader:
						slice.TypeLabel = Wui::Tr("asset.file.cpp_header", "C++ Header");
						break;
					case EditorAssetKind::CppSource: slice.TypeLabel = Wui::Tr("asset.file.cpp_source", "C++ Source"); break;
					case EditorAssetKind::Audio: slice.TypeLabel = Wui::Tr("asset.file.audio", "Audio"); break;
					case EditorAssetKind::PCG: slice.TypeLabel = Wui::Tr("asset.file.pcg", "PCG Graph"); break;
					case EditorAssetKind::VFX: slice.TypeLabel = Wui::Tr("asset.file.vfx", "VFX Effect"); break;
					case EditorAssetKind::Prefab: slice.TypeLabel = Wui::Tr("asset.type.prefab", "Prefab"); break;
					case EditorAssetKind::Sequence: slice.TypeLabel = Wui::Tr("asset.file.sequence", "Level Sequence"); break;
					case EditorAssetKind::MotionMatching: slice.TypeLabel = Wui::Tr("asset.file.motion_matching", "Motion Matching DB"); break;
					case EditorAssetKind::SpriteAtlas: slice.TypeLabel = Wui::Tr("asset.type.sprite_atlas", "Sprite Atlas"); break;
					case EditorAssetKind::SpriteAnimation: slice.TypeLabel = Wui::Tr("asset.type.sprite_animation", "Sprite Animation"); break;
					case EditorAssetKind::BehaviorTree: slice.TypeLabel = Wui::Tr("asset.kind.behaviortree", "BehaviorTree"); break;
					case EditorAssetKind::Blackboard: slice.TypeLabel = Wui::Tr("asset.kind.blackboard", "Blackboard"); break;
					case EditorAssetKind::EQSQuery: slice.TypeLabel = Wui::Tr("asset.kind.eqsquery", "EQS Query"); break;
					default: slice.TypeLabel = type.LocalizationKey ? Wui::Tr(type.LocalizationKey, type.Name) : type.Name; break;
				}
				if (slice.PluginManifest)
					slice.TypeLabel = Wui::Tr("panel.content_browser.type.plugin_manifest", "Plugin Manifest");
				if (m_Model.ListMode)
				{
					slice.Size = slice.IsDir ? 0 : FileSize(path);
					slice.SizeKnown = true;
				}
				rebuilt.push_back(std::move(slice));
			}

			if (m_Model.ListMode && sortColumn >= 0 && rebuilt.size() > 1)
			{
				std::stable_sort(rebuilt.begin(), rebuilt.end(),
					[&](const BrowserSlice& left, const BrowserSlice& right)
					{
						if (sortColumn == 2 && left.IsDir != right.IsDir)
							return left.IsDir;
						int order = 0;
						if (sortColumn == 0)
						{
							order = LowerAscii(left.Name).compare(LowerAscii(right.Name));
							if (order == 0)
								order = left.Name.compare(right.Name);
						}
						else if (sortColumn == 1)
							order = left.Extension.compare(right.Extension);
						else
							order = left.Size < right.Size ? -1 : (left.Size > right.Size ? 1 : 0);
						if (order == 0)
							order = LowerAscii(left.Name).compare(LowerAscii(right.Name));
						if (order == 0)
							order = left.Path.generic_string().compare(right.Path.generic_string());
						return sortAscending ? order < 0 : order > 0;
					});
			}
			// Intersect against every matching slice, including offscreen rows.
			// This also clears stale selections when a search returns no results.
			if (!m_Model.Selected.empty())
			{
				std::set<std::filesystem::path> retained;
				for (const auto& slice : rebuilt)
					if (m_Model.Selected.count(slice.Path)) retained.insert(slice.Path);
				m_Model.Selected.swap(retained);
			}
			if (!m_Model.Selected.count(m_Model.LastSelected))
				m_Model.LastSelected = m_Model.Selected.empty() ? std::filesystem::path{} : *m_Model.Selected.begin();
			m_Model.SlicesDirty = false;
			m_Model.CachedSlicesRevision = m_Model.ListingRevision;
			m_Model.CachedSearching = searching;
			m_Model.CachedRecursiveFilter = recursiveFilter;
			m_Model.CachedTypeMask = m_Model.TypeFilterMask;
			m_Model.CachedLodFilter = m_Model.LodFilter;
			m_Model.CachedListMode = m_Model.ListMode;
			m_Model.CachedSortColumn = sortColumn;
			m_Model.CachedSortAscending = sortAscending;
			m_Model.CachedScope = m_Model.Scope;
		}
		if (Wui::WuiAccessibility::Get().Enabled())
		{
			std::string selectedText;
			if (!m_Model.LastSelected.empty())
			{
				std::error_code selectionError;
				const std::filesystem::path relative =
					std::filesystem::relative(m_Model.LastSelected, m_Model.Root, selectionError);
				selectedText = selectionError ? m_Model.LastSelected.generic_string()
					: relative.generic_string();
			}
			Wui::WuiAccessNode node;
			node.Id = ControlId("browser.selection");
			node.Window = Wui::WuiAccessibility::Get().CurrentWindow();
			node.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
			node.Kind = "text";
			node.Label = Wui::Tr("panel.content_browser.selection", "Selected asset");
			node.Value = selectedText;
			node.Tooltip = Wui::Tr("panel.content_browser.selection.tooltip",
				"Logical path of the selected asset (empty = nothing selected)");
			node.Rect = rect;
			node.Enabled = true;
			node.Interactive = false;
			Wui::WuiAccessibility::Get().Register(node);
		}
		const std::vector<BrowserSlice>& slices = m_Model.CachedSlices;

		// Declare the background first. A visible slice is the frontmost
		// context target even if the pointer moves again before this paint.
		const auto blankContext = PanelTargets::Press(ctx, ControlKey("browser.blank"), content,
			std::filesystem::hash_value(m_Model.Current));
		std::optional<std::filesystem::path> pendingOpen;
		auto interact = [&](const std::filesystem::path& path, const Wui::WuiRect& itemRect, bool isDir)
		{
			const bool selected = m_Model.Selected.find(path) != m_Model.Selected.end();
			const bool hovered = ctx.IsHovered(itemRect);
			if (hovered && !isDir)
			{
				const std::string extension = LowerExtension(path);
				if (extension == ".wcloth")
					Wui::Tooltip(ctx, itemRect, path.filename().generic_u8string()
						+ Wui::Tr("panel.cloth.open_hint", " — double-click to edit this cloth in its own tab."));
				else if (extension == ".gltf" || extension == ".glb" || extension == ".obj" || extension == ".fbx")
					Wui::Tooltip(ctx, itemRect, Wui::Tr("panel.content_browser.source_hint",
						"Source model file inside Content (not referenceable): import to .wmodel and remove this raw file")
						+ "  →  " + path.stem().string() + ".wmodel");
				else if (TextureCompiler::IsTextureSourceExtension(extension))
					Wui::Tooltip(ctx, itemRect, Wui::Tr("panel.content_browser.texture_source_hint",
						"Raw image file inside Content (should not stay here): right-click to import into a .wtex asset and remove the raw file")
						+ "  →  " + path.stem().string() + ".wtex");
			}
			if (isDir && fileDrag)
			{
				auto body = content;
				if (m_Model.ListMode)
				{
					body.Y += kTableHeaderHeight;
					body.H -= kTableHeaderHeight;
				}
				dropFolder(Wui::IntersectRect(itemRect, body), path, 2.0f);
			}
			const auto rel = path.lexically_relative(m_Model.Root).generic_u8string();
			const auto id = ControlId("browser.slice." + (rel.empty() || rel.rfind("..", 0) == 0
				? path.filename().generic_string() : rel));
			const auto binding = std::filesystem::hash_value(path);
			const bool renaming = m_Model.RenameActive && m_Model.RenameTarget == path && !treeRenameDrawn;
			const auto input = PanelTargets::Existing(ctx, id, itemRect, "asset-slice", theme, !renaming, binding);
			dragSource(input, path);
			const bool keyboard = !renaming && ctx.Focus() == id && !ctx.HasOpenPopup() && !ctx.Modal()
				&& !Wui::WuiTextFocus::Get().Active();
			if (keyboard && ctx.WasKeyPressed(KeyCodes::Space) && SupportsFavorites() && !isDir)
			{
				std::string logical;
				if (LogicalPathFor(path, &logical)) ShowFavoriteDialog(FavoriteDialog::Preview, logical);
			}
			else if (input.Activated && (input.DoubleClicked || (keyboard && ctx.WasKeyPressed(KeyCodes::Enter))) && (!fileDrag || input.Released))
				pendingOpen = path;
			else if (input.Activated && (!fileDrag || input.Released))
			{
				// Several releases can arrive together. Apply selections in
				// event order, independent of the grid's current sort order.
				QueueCommand(ctx, [this, path, directory = m_Model.Current, ctrl = ctx.Input().Ctrl, shift = ctx.Input().Shift]
				{
					if (m_Model.Current != directory || std::none_of(m_Model.CachedSlices.begin(), m_Model.CachedSlices.end(),
						[&path](const BrowserSlice& slice) { return slice.Path == path; }))
						return;
					if (ctrl)
					{
						if (!m_Model.Selected.erase(path)) m_Model.Selected.insert(path);
					}
					else if (shift && !m_Model.LastSelected.empty())
					{
						const auto& entries = m_Model.CachedSlices;
						auto start = std::find_if(entries.begin(), entries.end(),
							[&](const BrowserSlice& slice) { return slice.Path == m_Model.LastSelected; });
						auto end = std::find_if(entries.begin(), entries.end(),
							[&](const BrowserSlice& slice) { return slice.Path == path; });
						if (start != entries.end() && end != entries.end())
						{
							if (start > end) std::swap(start, end);
							for (auto it = start; it <= end; ++it)
								m_Model.Selected.insert(it->Path);
						}
						else
							m_Model.Selected.insert(path);
					}
					else
					{
						m_Model.Selected.clear();
						m_Model.Selected.insert(path);
					}
					m_Model.LastSelected = m_Model.Selected.count(path) ? path :
						(m_Model.Selected.empty() ? std::filesystem::path {} : *m_Model.Selected.begin());
				});
			}
			const auto context = PanelTargets::ContextPress(ctx, id, itemRect, binding, !renaming);
			const bool keyboardMenu = keyboard && (ctx.WasKeyPressed(KeyCodes::Menu)
				|| (ctx.Input().Shift && ctx.WasKeyPressed(KeyCodes::F10)));
			if (context.Pressed || keyboardMenu)
			{
				if (!selected)
				{
					m_Model.Selected.clear();
					m_Model.Selected.insert(path);
				}
				m_Model.LastSelected = path;
				m_Model.ContextMenuPath = path;
				m_Model.ContextMenuPos = keyboardMenu ? glm::vec2(itemRect.X, itemRect.Y + itemRect.H) : context.PressPosition;
				ctx.CloseAllPopups();
				ctx.OpenPopup(ControlId("browser.context"));
			}
			return selected || hovered;
		};

		const float previousContentScroll = m_Model.ContentScroll;
		if (slices.empty())
		{
			const Wui::WuiRect emptyRect { content.X + 12.0f, content.Y + 12.0f,
				std::max(0.0f, content.W - 24.0f), std::max(0.0f, content.H - 24.0f) };
			if (!searching && hasActiveFilters)
			{
				if (Wui::EmptyState(ctx, emptyRect, std::string(),
					Wui::Tr("panel.content_browser.filter.empty_title", "No matching assets"),
					Wui::Tr("panel.content_browser.filter.empty_hint", "No assets in this folder match the active type or LOD filter. Adjust filters or clear them."),
					Wui::Tr("panel.content_browser.filter.empty_action", "Clear Filters"),
					ControlId("browser.filter.empty_clear"), theme))
				{ m_Model.TypeFilterMask = 0u; m_Model.LodFilter = BrowserLodFilter::All; m_Model.ContentScroll = 0.0f; SaveState(); }
			}
			else if (searching)
			{
				const bool clearRequested = Wui::EmptyState(ctx, emptyRect, std::string(),
					Wui::Tr("panel.content_browser.search.empty_title", "No search results"),
					Wui::Tr("panel.content_browser.search.empty_hint",
						"Nothing matches in this folder or its subfolders. Try another keyword, or clear the search."),
					Wui::Tr("panel.content_browser.search.empty_action", "Clear Search"),
					ControlId("browser.search.clear"), theme);
				if (clearRequested)
				{
					m_Model.Search[0] = 0;
					m_Model.SearchEdit.clear();
					m_Model.SearchResults.clear();
					m_Model.ListingDirty = true;
					m_Model.ListingStamp = {};
					SaveState();
				}
			}
			else
			{
				const bool createRequested = Wui::EmptyState(ctx, emptyRect, std::string(),
					Wui::Tr("panel.content_browser.empty.title", "This folder is empty"),
					Wui::Tr("panel.content_browser.empty.hint",
						"Create a folder here, or drop a .gltf / .glb / .obj / .fbx model into the window to import it."),
					Wui::Tr("panel.content_browser.empty.action", "New Folder"),
					ControlId("browser.empty.newfolder"), theme);
				if (createRequested)
					CreateFolder(ctx);
			}
		}
		else if (m_Model.ListMode)
			RenderListSlices(ctx, content, theme, slices, sortColumn, sortAscending, interact, treeRenameDrawn);
		else
			RenderGridSlices(ctx, content, theme, slices, interact, treeRenameDrawn);
		if (m_Model.ContentScroll != previousContentScroll) SaveState();

		if (pendingOpen.has_value())
			OpenItem(*pendingOpen);

		if (m_Favorites.Release)
			fileRelease = m_Favorites.Release;
		if (fileRelease)
			DeliverCrossWindowDrop(ctx, *fileRelease);
		FinishFavoriteDrop(ctx, fileRelease);
		if (fileRelease && !folders.empty() && ctx.IsDragActive(nullptr)
			&& origin.Root == m_Model.Root && origin.Directory == m_Model.Current && origin.Payload == filePayload)
		{
			// The legacy drop API samples MousePos synchronously. Test only
			// the captured up edge, even if a later move is in the same frame.
			auto& mouse = ctx.Input().MousePos;
			const auto hover = mouse;
			mouse = *fileRelease;
			const auto target = std::find_if(folders.rbegin(), folders.rend(),
				[&](const FolderTarget& folder) { return ctx.IsHovered(folder.Rect); });
			if (target != folders.rend())
				ctx.DropTarget(target->Rect, "file:");
			mouse = hover;
			if (target != folders.rend())
				m_Model.PendingDropDest = target->Path;
		}
		acceptFileDrop();
		if (!fileDrag)
		{
			m_Model.PendingDropDest.clear();
		}

		const Wui::WuiId popup = ControlId("browser.context");
		if (ctx.IsPopupOpen(popup) && !m_Model.ContextMenuPath.empty())
		{
			struct BrowserItem
			{
				std::string Label;
				std::function<void()> Action;
				bool Enabled = true;
				std::string Reason;
				std::string Id;
			};
			const bool single = m_Model.Selected.size() == 1;
			const bool sourcesScope = m_Model.Scope == BrowserRootScope::ProjectSources;
			const bool pluginsScope = m_Model.Scope == BrowserRootScope::ProjectPlugins;
			const bool readOnlyScope = sourcesScope || pluginsScope;
			const std::string sourcesLockedReason = Wui::Tr("panel.content_browser.src.locked_reason",
				"C++ sources are built by CMake — rename or delete them in Visual Studio or File Explorer.");
			const std::string openInVsLabel = Wui::Tr("panel.content_browser.menu.open_vs",
				"Open in Visual Studio");
			const EditorAssetKind contextKind = std::filesystem::is_directory(m_Model.ContextMenuPath)
				? EditorAssetKind::Folder : DescribeAssetType(m_Model.ContextMenuPath, false).Kind;
			const bool contextIsCpp = contextKind == EditorAssetKind::CppHeader
				|| contextKind == EditorAssetKind::CppSource;
			const bool contextIsPluginManifest = pluginsScope && contextKind != EditorAssetKind::Folder
				&& IsPluginManifestPath(m_Model.ContextMenuPath);
			const bool contextOpensInVs = contextIsCpp || contextIsPluginManifest;
			const bool prefabFile =
				!std::filesystem::is_directory(m_Model.ContextMenuPath)
				&& LowerExtension(m_Model.ContextMenuPath) == ".wprefab";
			const std::string contextExtension = std::filesystem::is_directory(m_Model.ContextMenuPath)
				? std::string() : LowerExtension(m_Model.ContextMenuPath);
			const bool textureAssetFile = contextExtension == ".wtex";
			const bool textureSourceFile = TextureCompiler::IsTextureSourceExtension(contextExtension);
			const bool modelSourceFile = (contextExtension == ".gltf" || contextExtension == ".glb"
				|| contextExtension == ".obj" || contextExtension == ".fbx");
			const bool modelAssetFile = contextExtension == ".wmodel";
			size_t exportableSelectedCount = 0;
			if (!single)
			{
				for (const std::filesystem::path& selectedPath : m_Model.Selected)
				{
					const std::string ext = LowerExtension(selectedPath);
					if (ext == ".wtex" || ext == ".wmodel")
						++exportableSelectedCount;
				}
			}
			std::vector<BrowserItem> items;
			if (prefabFile)
			{
				items.push_back({ Wui::Tr("panel.content_browser.item.open_prefab", "Open Prefab Window"),
					[this] { OpenItem(m_Model.ContextMenuPath); }, true, {}, "open-prefab" });
				items.push_back({ Wui::Tr("panel.content_browser.item.edit_prefab", "Edit Prefab"),
					[this]
					{
						std::string logical;
						if (!LogicalPathFor(m_Model.ContextMenuPath, &logical))
							logical = m_Model.ContextMenuPath.generic_string();
						m_Host.OpenPrefabEditor(logical);
					}, true, {}, "edit-prefab" });
				items.push_back({ Wui::Tr("panel.content_browser.item.instantiate", "Instantiate in Scene"),
					[this]
					{
						std::string logical;
						if (!LogicalPathFor(m_Model.ContextMenuPath, &logical))
							logical = m_Model.ContextMenuPath.generic_string();
						std::string message;
						if (!m_Host.RequestPrefabPlacement(logical, 0, &message))
							WLD_CORE_WARN("[prefab] instantiate failed: {0}", message);
						else
							WLD_CORE_INFO("[prefab] {0}", message);
					}, true, {}, "instantiate" });
				items.push_back({ Wui::Tr("panel.content_browser.item.rename", "Rename"),
					[this, single] { if (single && m_Ctx) StartRename(*m_Ctx, m_Model.ContextMenuPath); }, true, {}, "rename" });
				items.push_back({ Wui::Tr("panel.content_browser.item.reveal", "Show in Explorer"),
					[this] { OpenInExplorer(m_Model.ContextMenuPath); }, true, {}, "reveal" });
				items.push_back({ Wui::Tr("panel.content_browser.item.delete", "Delete"),
					[this] { m_Model.ShowDeleteModal = true; }, true, {}, "delete" });
			}
			else if (textureAssetFile)
			{
				items.push_back({ Wui::Tr("panel.content_browser.item.copy", "Copy"),
					[this] { Copy(); }, true, {}, "copy" });
				items.push_back({ Wui::Tr("panel.content_browser.item.create_atlas_from_tex", "Create 2D Sprite Atlas"),
					[this]
					{
						std::string texLogical;
						if (!LogicalPathFor(m_Model.ContextMenuPath, &texLogical))
							texLogical = m_Model.ContextMenuPath.generic_string();
						std::filesystem::path dir = m_Model.ContextMenuPath.parent_path();
						std::string baseName = m_Model.ContextMenuPath.stem().string() + "_atlas";
						std::filesystem::path target = MakeUniqueAssetPath(dir, baseName, ".watlas");
						if (RejectThemeWrite(m_Host, target)) return;
						TextureAtlas atlas(texLogical, 256, 256);
						atlas.AddSubTexture(SubTexture2D("slice_0", { 0.0f, 0.0f, 64.0f, 64.0f }, 256, 256, { 0.5f, 0.5f }));
						atlas.AddSubTexture(SubTexture2D("slice_1", { 64.0f, 0.0f, 64.0f, 64.0f }, 256, 256, { 0.5f, 0.5f }));
						if (!atlas.SaveToFile(target.string()))
						{
							NotifyAssetFailure(target.generic_u8string());
							return;
						}
						NotifyAssetWritten(target);
						SelectCreated(target, "new-sprite-atlas");
						std::string targetLogical;
						m_Host.OpenAtlasEditor(LogicalPathFor(target, &targetLogical) ? targetLogical : target.generic_string());
					}, true, {}, "create-atlas" });
				items.push_back({ Wui::Tr("panel.content_browser.item.texture_settings", "Texture Settings…"),
					[this] { OpenTextureSettingsFor(m_Model.ContextMenuPath, false); }, true, {}, "texture-settings" });
				items.push_back({ Wui::Tr("panel.content_browser.item.texture_reimport", "Reimport"),
					[this] { ReimportTextureAsset(m_Model.ContextMenuPath); }, true, {}, "texture-reimport" });
				items.push_back({ Wui::Tr("panel.content_browser.item.texture_reset", "Reset to Defaults"),
					[this] { OpenTextureSettingsFor(m_Model.ContextMenuPath, true); }, true, {}, "texture-reset" });
				if (single)
				{
					items.push_back({ Wui::Tr("panel.content_browser.item.export_texture", "Export Texture…"),
						[this] { ExportTextureAssetDialog(m_Model.ContextMenuPath); }, true, std::string(), "export-texture" });
				}
				else if (exportableSelectedCount > 1u)
				{
					items.push_back({ Wui::Tr("panel.content_browser.item.export_selected", "Export Selected Assets…"),
						[this] { ExportSelectedAssetsDialog(); }, true, std::string(), "export-selected" });
				}
				items.push_back({ Wui::Tr("panel.content_browser.item.rename", "Rename"),
					[this, single] { if (single && m_Ctx) StartRename(*m_Ctx, m_Model.ContextMenuPath); }, true, {}, "rename" });
				items.push_back({ Wui::Tr("panel.content_browser.item.reveal", "Show in Explorer"),
					[this] { OpenInExplorer(m_Model.ContextMenuPath); }, true, {}, "reveal" });
				items.push_back({ Wui::Tr("panel.content_browser.item.delete", "Delete"),
					[this] { m_Model.ShowDeleteModal = true; }, true, {}, "delete" });
			}
			else
			{
				const std::string openLabel = contextExtension == ".wphysmat"
					? Wui::Tr("panel.content_browser.item.edit_physmat", "Edit Physics Material")
					: (contextOpensInVs ? openInVsLabel : Wui::Tr("panel.content_browser.item.open", "Open"));
				items = {
					{ openLabel,
						[this] { OpenItem(m_Model.ContextMenuPath); }, true, std::string(),
						contextOpensInVs ? std::string("open-vs") : std::string("open") },
					{ Wui::Tr("panel.content_browser.item.cut", "Cut"), [this] { Cut(); }, true, std::string(), "cut" },
					{ Wui::Tr("panel.content_browser.item.copy", "Copy"), [this] { Copy(); }, true, std::string(), "copy" },
					{ Wui::Tr("panel.content_browser.item.paste", "Paste"), [this] { PasteInto(std::filesystem::is_directory(m_Model.ContextMenuPath) ? m_Model.ContextMenuPath : m_Model.Current); }, true, std::string(), "paste" },
					{ Wui::Tr("panel.content_browser.item.rename", "Rename"), [this, single] { if (single && m_Ctx) StartRename(*m_Ctx, m_Model.ContextMenuPath); }, true, std::string(), "rename" },
					{ Wui::Tr("panel.content_browser.menu.reveal", "Open in Explorer"), [this] { OpenInExplorer(m_Model.ContextMenuPath); }, true, std::string(), "reveal" },
					{ Wui::Tr("panel.content_browser.item.delete", "Delete"), [this] { m_Model.ShowDeleteModal = true; }, true, std::string(), "delete" },
				};
				if (readOnlyScope)
				{
					for (BrowserItem& entry : items)
					{
						const bool destructive = entry.Id == "cut" || entry.Id == "paste"
							|| entry.Id == "rename" || entry.Id == "delete";
						if (destructive)
						{
							entry.Enabled = false;
							entry.Reason = sourcesLockedReason;
						}
					}
				}
				if (textureSourceFile)
				{
					items.insert(items.begin(), BrowserItem {
						Wui::Tr("panel.content_browser.item.import_wtex_keep", "Import to .wtex (Keep Source)"),
						[this] { ImportSourceToWtex(m_Model.ContextMenuPath, false); },
						true, std::string(), "import-wtex-keep" });
					items.insert(items.begin(), BrowserItem {
						Wui::Tr("panel.content_browser.item.import_wtex_remove", "Import to .wtex & Remove Source"),
						[this] { ImportSourceToWtex(m_Model.ContextMenuPath, true); },
						true, std::string(), "import-wtex-remove" });
				}
				if (single && modelAssetFile)
				{
					items.insert(items.begin() + 1, BrowserItem {
						Wui::Tr("panel.content_browser.item.export_model", "Export Model…"),
						[this] { ExportModelAssetDialog(m_Model.ContextMenuPath); },
						true, std::string(), "export-model" });
				}
				else if (!single && exportableSelectedCount > 1u)
				{
					items.insert(items.begin() + 1, BrowserItem {
						Wui::Tr("panel.content_browser.item.export_selected", "Export Selected Assets…"),
						[this] { ExportSelectedAssetsDialog(); },
						true, std::string(), "export-selected" });
				}
				if (modelSourceFile)
				{
					items.insert(items.begin(), BrowserItem {
						Wui::Tr("panel.content_browser.item.import_wmodel_keep", "Import to .wmodel (Keep Source)"),
						[this] { ImportSourceToWmodel(m_Model.ContextMenuPath, false); },
						true, std::string(), "import-wmodel-keep" });
					items.insert(items.begin(), BrowserItem {
						Wui::Tr("panel.content_browser.item.import_wmodel_remove", "Import to .wmodel & Remove Source"),
						[this] { ImportSourceToWmodel(m_Model.ContextMenuPath, true); },
						true, std::string(), "import-wmodel-remove" });
				}
				if (contextExtension == ".watlas")
				{
					items.insert(items.begin(), BrowserItem {
						Wui::Tr("panel.content_browser.item.create_tilemap_from_atlas", "Create 2D Tilemap"),
						[this]
						{
							std::string atlasLogical;
							if (!LogicalPathFor(m_Model.ContextMenuPath, &atlasLogical))
								atlasLogical = m_Model.ContextMenuPath.generic_string();
							std::filesystem::path dir = m_Model.ContextMenuPath.parent_path();
							std::string baseName = m_Model.ContextMenuPath.stem().string() + "_tilemap";
							std::filesystem::path target = MakeUniqueAssetPath(dir, baseName, ".wtilemap");
							if (RejectThemeWrite(m_Host, target)) return;
							Tilemap tm(baseName, 12, 8, atlasLogical);
							tm.FillRect(0, 0, 11, 7, 1, false);
							tm.FillRect(0, 0, 11, 0, 2, true);
							tm.FillRect(0, 7, 11, 7, 2, true);
							tm.FillRect(0, 0, 0, 7, 2, true);
							tm.FillRect(11, 0, 11, 7, 2, true);
							if (!tm.SaveToFile(target.string()))
							{
								NotifyAssetFailure(target.generic_u8string());
								return;
							}
							NotifyAssetWritten(target);
							SelectCreated(target, "new-tilemap");
							std::string targetLogical;
							m_Host.OpenTilemapEditor(LogicalPathFor(target, &targetLogical) ? targetLogical : target.generic_string());
						}, true, {}, "create-tilemap" });
					items.insert(items.begin(), BrowserItem {
						Wui::Tr("panel.content_browser.item.create_anim_from_atlas", "Create Sprite Animation"),
						[this]
						{
							std::string atlasLogical;
							if (!LogicalPathFor(m_Model.ContextMenuPath, &atlasLogical))
								atlasLogical = m_Model.ContextMenuPath.generic_string();
							std::filesystem::path dir = m_Model.ContextMenuPath.parent_path();
							std::string baseName = m_Model.ContextMenuPath.stem().string() + "_anim";
							std::filesystem::path target = MakeUniqueAssetPath(dir, baseName, ".wanim");
							if (RejectThemeWrite(m_Host, target)) return;
							SpriteAnimation anim(baseName, 12.0f, AnimationLoopMode::Loop);
							anim.SetAtlasPath(atlasLogical);
							auto loadedAtlas = TextureAtlas::LoadFromFile(m_Model.ContextMenuPath.string());
							if (loadedAtlas && loadedAtlas->GetSubTextureCount() > 0)
							{
								for (const auto& sub : loadedAtlas->GetAllSubTextures())
									anim.AddFrame(SpriteAnimationFrame(sub.Name, 0.0833f));
							}
							else
							{
								anim.AddFrame(SpriteAnimationFrame("slice_0", 0.0833f));
							}
							if (!anim.SaveToFile(target.string()))
							{
								NotifyAssetFailure(target.generic_u8string());
								return;
							}
							NotifyAssetWritten(target);
							SelectCreated(target, "new-sprite-animation");
							std::string targetLogical;
							m_Host.OpenAnimationEditor(LogicalPathFor(target, &targetLogical) ? targetLogical : target.generic_string());
						}, true, {}, "create-animation" });
				}
				if (contextExtension == ".wtilemap")
				{
					items.insert(items.begin(), BrowserItem {
						Wui::Tr("panel.content_browser.item.open_tilemap_editor", "Open 2D Tilemap Editor"),
						[this]
						{
							std::string tilemapLogical;
							m_Host.OpenTilemapEditor(LogicalPathFor(m_Model.ContextMenuPath, &tilemapLogical)
								? tilemapLogical : m_Model.ContextMenuPath.generic_string());
						}, true, {}, "open-tilemap" });
				}
			}
			std::string logical;
			if (SupportsFavorites() && LogicalPathFor(m_Model.ContextMenuPath, &logical))
			{
				auto& service = Editor::AssetFavoritesService::Get();
				size_t starred = 0;
				for (const auto& selected : m_Model.Selected)
				{
					std::string key;
					if (LogicalPathFor(selected, &key) && service.Contains(key)) ++starred;
				}
				if (textureAssetFile)
					items.insert(items.begin(), BrowserItem { Wui::Tr("panel.content_browser.item.open", "Open"),
						[this] { OpenItem(m_Model.ContextMenuPath); }, true, {}, "open" });
				if (single && contextKind != EditorAssetKind::Folder)
					items.push_back({ Wui::Tr("panel.content_browser.favorites.preview", "Preview"),
						[this, logical] { ShowFavoriteDialog(FavoriteDialog::Preview, logical); }, true, {}, "preview" });
				if (single && contextKind == EditorAssetKind::SpriteAtlas)
					items.push_back({ Wui::Tr("panel.content_browser.favorites.sprites", "Favorite atlas sprites…"),
						[this, logical] { ShowFavoriteDialog(FavoriteDialog::Sprites, logical); }, true, {}, "sprites" });
				if (starred < m_Model.Selected.size())
					items.push_back({ Wui::Tr("panel.content_browser.favorites.add", "Add to favorites"),
						[this] { SetSelectionFavorite(true); }, true, {}, "star" });
				if (starred)
					items.push_back({ Wui::Tr("panel.content_browser.favorites.remove", "Remove from favorites"),
						[this] { SetSelectionFavorite(false); }, true, {}, "unstar" });
				items.push_back({ Wui::Tr("panel.content_browser.favorites.copy", "Copy logical path"),
					[&ctx, this] {
						std::string paths;
						for (const auto& selected : m_Model.Selected)
						{
							std::string key;
							if (!LogicalPathFor(selected, &key)) continue;
							if (!paths.empty()) paths += "\n";
							paths += key;
						}
						ctx.SetClipboard(paths);
					}, static_cast<bool>(ctx.SetClipboard), {}, "copy-path" });
			}
			// Read actions (open, preview, copy, export, favorites) remain
			// available. Paste checks its destination, not the clipboard source.
			const bool locked = Editor::IsProtectedThemeAsset(m_Model.ContextMenuPath);
			const bool selectionLocked = locked || Editor::ContainsProtectedThemeAssets(m_Model.ContextMenuPath) || (!single && std::any_of(
				m_Model.Selected.begin(), m_Model.Selected.end(), Editor::ContainsProtectedThemeAssets));
			const bool pasteLocked = Editor::IsProtectedThemeAsset(contextKind == EditorAssetKind::Folder
				? m_Model.ContextMenuPath : m_Model.Current);
			auto imported = m_Model.ContextMenuPath;
			const bool importLocked = textureSourceFile && Editor::IsProtectedThemeAsset(imported.replace_extension(".wtex"));
			const auto deleteError = BrowserDeletionError(m_Model.Root, m_Model.Selected, false);
			std::vector<BrowserCommand> commands;
			for (auto& item : items)
			{
				const auto& id = item.Id;
				if ((selectionLocked && (id == "cut" || id == "delete" || id == "rename"))
					|| (id == "paste" && pasteLocked)
					|| ((locked || importLocked) && (id == "import-wtex-keep" || id == "import-wtex-remove"))
					|| (locked && (id == "texture-reset" || id == "texture-reimport" || id == "create-atlas"
						|| id == "create-tilemap" || id == "create-animation" || id == "import-wmodel-keep"
						|| id == "import-wmodel-remove")))
				{
					item.Enabled = false;
					item.Reason = ThemeAssetLockReason();
				}
				if (id == "delete" && !deleteError.empty())
				{
					item.Enabled = false;
					item.Reason = deleteError;
				}
				const bool danger = id == "delete" || id == "import-wtex-remove" || id == "import-wmodel-remove";
				const std::string icon = danger ? "remove" : id == "copy-path" ? "copy" : id == "reveal" ? "locate"
					: id == "sprites" ? "star" : id == "open-vs" || id == "open-prefab" ? "open"
					: id == "texture-settings" || id == "edit-prefab" ? "edit" : id;
				const std::string shortcut = id == "rename" ? "F2" : id == "delete" ? "Del" : id == "preview" ? "Space"
					: id == "open" || id == "open-vs" || id == "open-prefab" ? "Enter" : "";
				commands.push_back({ ControlId("browser.item." + id), item.Label, icon, shortcut,
					item.Enabled && (id != "rename" || single), danger, item.Action, item.Reason });
			}
			RenderBrowserMenu(ctx, popup, m_Model.ContextMenuPos, commands, theme, "browser");
		}
		else
		{
			m_Model.ContextMenuPath.clear();
			if (ctx.IsPopupOpen(popup))
				ctx.ClosePopup(popup);
		}

		if (blankContext.Pressed && !ctx.IsPointerClickConsumed(1))
		{
			SetNewMenuOwner(0);
			m_Model.BlankMenuPos = blankContext.PressPosition;
			ctx.OpenPopup(ControlId("browser.blankcontext"));
		}
		const Wui::WuiId blankPopup = ControlId("browser.blankcontext");
		Wui::WuiRect menuPanel {};
		const bool blankSourcesScope = m_Model.Scope == BrowserRootScope::ProjectSources;
		const bool blankPluginsScope = m_Model.Scope == BrowserRootScope::ProjectPlugins;
		const bool blankThemeLocked = ctx.IsPopupOpen(blankPopup) && Editor::IsProtectedThemeAsset(m_Model.Current);
		if (!(m_NewMenuOwner == 2 && CompactNewMenu(ctx))
			&& Wui::BeginAutoPopup(ctx, blankPopup, m_Model.BlankMenuPos, 200.0f, &menuPanel, theme, 4.0f, 108.0f))
		{
			const Wui::WuiRect newRow { menuPanel.X + 4, menuPanel.Y + 4, menuPanel.W - 8, 22 };
			if (blankSourcesScope)
			{
				const std::string newCppLabel = Wui::Tr("panel.content_browser.toolbar.new_cpp", "New C++ …");
				if (Wui::MenuCommand(ctx, ControlId("browser.blank.new.cpp"), newRow, newCppLabel, theme, "add"))
					m_Host.RequestNewCppScript();
			}
			else if (blankPluginsScope || blankThemeLocked)
			{
				const std::string newLockedLabel = Wui::Tr("panel.content_browser.toolbar.new_locked", "New…");
				const Wui::WuiId newLockedId = ControlId("browser.blank.new.locked");
				if (!Wui::MenuCommand(ctx, newLockedId, newRow, newLockedLabel, theme, "add", {}, false))
					RegisterDisabledMenuItem(ctx, newLockedId, newRow, newLockedLabel,
						blankThemeLocked ? ThemeAssetLockReason() : Wui::Tr("panel.content_browser.src.locked_reason",
							"C++ sources are built by CMake — rename or delete them in Visual Studio or File Explorer."));
			}
			else
				RenderNewAssetRow(ctx, ControlId("browser.blank.new"), newRow, theme);
			struct BlankItem { std::string Key; std::string Label; std::function<void()> Action; };
			const std::vector<BlankItem> items = {
				{ "ImportTexture", Wui::Tr("panel.content_browser.menu.import_texture", "Import Texture…"),
					[this] { ImportTextureDialog(m_Model.Current); } },
				{ "Paste", Wui::Tr("panel.content_browser.item.paste", "Paste"), [this] { PasteInto(m_Model.Current); } },
				{ "Refresh", Wui::Tr("panel.content_browser.refresh", "Refresh"), [this] { InvalidateContents(); if (m_Model.Search[0]) UpdateSearch(); } },
			};
			for (size_t i = 0; i < items.size(); ++i)
			{
				const Wui::WuiRect item { menuPanel.X + 4, menuPanel.Y + 4 + (i + 1) * 24, menuPanel.W - 8, 22 };
				const bool disabled = ((blankSourcesScope || blankPluginsScope) && items[i].Key == "Paste")
					|| (blankThemeLocked && items[i].Key != "Refresh");
				const auto id = ControlId("browser.blank." + items[i].Key);
				if (Wui::MenuCommand(ctx, id, item,
						items[i].Label, theme, items[i].Key == "Paste" ? "paste" : items[i].Key == "ImportTexture" ? "add" : "", {}, !disabled))
				{
					items[i].Action();
					if (m_Ctx) m_Ctx->RecordOp("menu", "item", items[i].Key, "browser-blank");
					ctx.CloseAllPopups();
				}
				else if (disabled)
					RegisterDisabledMenuItem(ctx, id, item, items[i].Label,
						blankThemeLocked ? ThemeAssetLockReason() : Wui::Tr("panel.content_browser.src.locked_reason",
						"C++ sources are built by CMake — rename or delete them in Visual Studio or File Explorer."));
			}
			menuPanel = Wui::EndAutoPopup(ctx, blankPopup, theme, false, nullptr);
		}
		if (ctx.IsPopupOpen(blankPopup))
			RenderNewAssetMenu(ctx, blankPopup, 2, !blankSourcesScope && !blankPluginsScope && !blankThemeLocked,
				"browser.blank.new.", m_Model.BlankMenuPos, menuPanel, theme);
		else if (m_NewMenuOwner == 2)
		{
			SetNewMenuOwner(0);
		}

		const Wui::WuiId deleteModal = ControlId("browser.delete");
		if (m_Model.ShowDeleteModal && ctx.Modal() == 0)
		{
			m_DeletePreview = m_Model.Selected;
			m_DeleteScroll = 0;
			const auto blocked = BrowserDeletionError(m_Model.Root, m_DeletePreview, true);
			if (!blocked.empty())
			{
				m_Host.Notify(blocked);
				ctx.RecordOp("browser", "delete-blocked", blocked, "");
				m_DeletePreview.clear();
			}
			m_Model.ShowDeleteModal = !m_DeletePreview.empty();
			if (m_Model.ShowDeleteModal) ctx.SetModal(deleteModal);
		}
		else if (!m_Model.ShowDeleteModal && ctx.Modal() == deleteModal)
			ctx.ClearModal();
		Wui::WuiRect panel;
		bool escapePressed = false;
		Wui::ModalFrameDesc frameDesc;
		frameDesc.Id = deleteModal;
		frameDesc.Title = Wui::Tr("panel.content_browser.delete_modal.title", "Delete Confirmation");
		frameDesc.Size = { 560, 256 };
		if (Wui::BeginModalFrame(ctx, frameDesc, &panel, &escapePressed, theme))
		{
			const std::string delMsg = Wui::TrFormat("panel.content_browser.delete_modal.body",
				"Delete {count} item(s)? This cannot be undone.",
				{ { "count", std::to_string(m_DeletePreview.size()) } });
			Label(ctx, { panel.X + 16, panel.Y + 44 }, delMsg, theme.Text, 14.0f);
			const Wui::WuiRect list {panel.X + 16, panel.Y + 68, panel.W - 32, std::max(0.f, panel.H - 128)};
			Wui::BeginScrollArea(ctx, list, 24.f * m_DeletePreview.size(), m_DeleteScroll, theme, ControlId("browser.delete.list"));
			float lineY = list.Y - m_DeleteScroll;
			for (const auto& path : m_DeletePreview)
			{
				std::error_code ec;
				const auto text = path.lexically_relative(m_Model.Root).generic_u8string()
					+ (std::filesystem::is_directory(path, ec) ? SpriteFiles::Text("（包含所有子项）", " (including all contents)") : "");
				const Wui::WuiRect line {list.X, lineY, list.W, 24};
				SpriteFiles::Readout(ctx, ControlKey("browser.delete.path." + path.generic_u8string()), line, text, theme.Text, theme.FontSizeBody);
				Wui::Tooltip(ctx, line, path.generic_u8string());
				lineY += 24;
			}
			Wui::EndScrollArea(ctx);
			const bool unchanged = !m_DeletePreview.empty() && m_DeletePreview == m_Model.Selected;
			const Wui::ModalResult result = Wui::ModalFooter(ctx, panel,
				Wui::Tr("panel.content_browser.delete_modal.yes", "Yes"), Wui::Tr("panel.content_browser.delete_modal.no", "No"),
				ControlId("browser.delete.yes"), ControlId("browser.delete.no"), unchanged, theme);
			if (result == Wui::ModalResult::Confirm && unchanged)
			{
				if (std::any_of(m_Model.Selected.begin(), m_Model.Selected.end(), Editor::ContainsProtectedThemeAssets))
					m_Host.Notify(ThemeAssetLockReason());
				else
					DeleteSelection();
				m_Model.ShowDeleteModal = false;
				ctx.ClearModal();
			}
			else if (result == Wui::ModalResult::Cancel || escapePressed)
			{
				m_Model.ShowDeleteModal = false;
				ctx.ClearModal();
			}
			Wui::EndModalFrame(ctx);
		}

		DrawNewMaterialModal(ctx);
		DrawNewShaderModal(ctx);

		RenderFavoriteMenu(ctx, theme);
		RenderFavoriteDialog(ctx, theme);
		const bool textFocusActive = Wui::WuiTextFocus::Get().Active() || ctx.Modal() != 0
			|| ctx.HasOpenPopup() || m_Favorites.HasFocus;
		if (!textFocusActive && ctx.Input().Ctrl && ctx.WasKeyPressed(KeyCodes::A) && ctx.IsHovered(content))
		{
			std::vector<std::filesystem::path> shortcutPaths;
			shortcutPaths.reserve(slices.size());
			for (const BrowserSlice& slice : slices) shortcutPaths.push_back(slice.Path);
			SelectAll(shortcutPaths);
		}
		const bool readOnlyScope = m_Model.Scope != BrowserRootScope::Content;
		if (!textFocusActive && !readOnlyScope
			&& ctx.WasKeyPressed(KeyCodes::Delete) && !m_Model.Selected.empty() && ctx.IsHovered(content))
		{
			if (std::any_of(m_Model.Selected.begin(), m_Model.Selected.end(), Editor::ContainsProtectedThemeAssets))
				m_Host.Notify(ThemeAssetLockReason());
			else m_Model.ShowDeleteModal = true;
		}
		if (!textFocusActive && !readOnlyScope
			&& ctx.WasKeyPressed(KeyCodes::F2) && m_Model.Selected.size() == 1 && ctx.IsHovered(content)
			&& !RejectThemeWrite(m_Host, *m_Model.Selected.begin()))
			StartRename(ctx, *m_Model.Selected.begin());

		if (m_PendingNewShortcut != 0)
		{
			const int request = m_PendingNewShortcut;
			m_PendingNewShortcut = 0;
			if (ctx.Modal() || ctx.HasOpenPopup() || Wui::WuiTextFocus::Get().BlocksKey(KeyCodes::N))
				return;
			if (Editor::IsProtectedThemeAsset(m_Model.Current))
				m_Host.Notify(ThemeAssetLockReason());
			else if (m_Model.Scope == BrowserRootScope::ProjectSources)
			{
				if (request == 2)
					NotifyAssetFailure(Wui::Tr("panel.content_browser.src.locked_reason",
						"C++ sources are built by CMake — rename or delete them in Visual Studio or File Explorer."));
				else if (!m_Host.RequestNewCppScript())
					NotifyAssetFailure(Wui::Tr("panel.content_browser.new_cpp.unavailable",
						"Open a project first — the New C++ … wizard writes into <project>/src/."));
			}
			else if (m_Model.Scope == BrowserRootScope::ProjectPlugins)
			{
				NotifyAssetFailure(Wui::Tr("panel.content_browser.src.locked_reason",
					"C++ sources are built by CMake — rename or delete them in Visual Studio or File Explorer."));
			}
			else if (request == 2)
			{
				std::string error;
				if (!CreateAssetFromRegistry("folder", &error))
					NotifyAssetFailure(error);
			}
			else
			{
				m_ToolbarMenuOpen = true;
				SetNewMenuOwner(1);
			}
		}
	}

}
