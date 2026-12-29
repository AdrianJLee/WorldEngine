#include "WUI/UiDocumentSession.h"
#include "WUI/Common/AssetOpenService.h"
#include "WUI/Common/ThemeAssetProtection.h"
#include "WUI/Panels/BehaviorTreeEditorPanel.h"
#include "World/Asset/FbxImporter.h"
#include "World/Level/Authoring/LevelPackage.h"
#include "World/Utils/Paths.h"
#include "ContentBrowserPanel_Internal.h"

namespace World
{

using namespace ContentBrowserPanelDetail;


std::string ContentBrowserPanel::ScopeKey(BrowserRootScope scope){
		switch (scope)
		{
			case BrowserRootScope::ProjectSources: return "projectSources";
			case BrowserRootScope::ProjectPlugins: return "projectPlugins";
			case BrowserRootScope::EngineContent: return "engineContent";
			default: return "content";
		}
	}


std::filesystem::path ContentBrowserPanel::RootPathFor(BrowserRootScope scope) const{
		switch (scope)
		{
			case BrowserRootScope::ProjectSources: return m_Model.SourceRoot.empty()
				? ProjectSourceRoot() : m_Model.SourceRoot;
			case BrowserRootScope::ProjectPlugins: return m_Model.PluginsRoot.empty()
				? ProjectPluginsRoot() : m_Model.PluginsRoot;
			case BrowserRootScope::EngineContent: return m_Model.EngineContentRoot.empty()
				? EngineContentRoot() : m_Model.EngineContentRoot;
			default: return m_Model.ContentRoot;
		}
	}

std::filesystem::path ContentBrowserPanel::EngineContentRoot() const{
	return World::Paths::EngineContentRoot();
}

bool ContentBrowserPanel::EngineContentAvailable() const{
	return !EngineContentRoot().empty();
}


std::filesystem::path ContentBrowserPanel::ProjectSourceRoot() const{
		const std::filesystem::path projectRoot = World::Paths::ProjectDir();
		if (projectRoot.empty())
			return {};
		return projectRoot / "src";
	}


std::filesystem::path ContentBrowserPanel::ProjectPluginsRoot() const{
		const std::filesystem::path projectRoot = World::Paths::ProjectDir();
		if (projectRoot.empty())
			return {};
		return projectRoot / "plugins";
	}


bool ContentBrowserPanel::ProjectPluginsAvailable() const{
		const std::filesystem::path root = ProjectPluginsRoot();
		const double now = std::chrono::duration<double>(
			std::chrono::steady_clock::now().time_since_epoch()).count();
		if (root == m_PluginsRootChecked && m_PluginsRootCheckedAt >= 0.0
			&& now - m_PluginsRootCheckedAt < 0.5)
			return m_PluginsRootAvailable;
		m_PluginsRootChecked = root;
		m_PluginsRootCheckedAt = now;
		std::error_code dirError;
		m_PluginsRootAvailable = !root.empty() && std::filesystem::is_directory(root, dirError);
		return m_PluginsRootAvailable;
	}


bool ContentBrowserPanel::ProjectSourcesAvailable() const{
		const std::filesystem::path root = ProjectSourceRoot();
		const double now = std::chrono::duration<double>(
			std::chrono::steady_clock::now().time_since_epoch()).count();
		if (root == m_SourceRootChecked && m_SourceRootCheckedAt >= 0.0
			&& now - m_SourceRootCheckedAt < 0.5)
			return m_SourceRootAvailable;
		m_SourceRootChecked = root;
		m_SourceRootCheckedAt = now;
		std::error_code dirError;
		m_SourceRootAvailable = !root.empty() && std::filesystem::is_directory(root, dirError);
		return m_SourceRootAvailable;
	}


void ContentBrowserPanel::CaptureRootState(BrowserRootScope scope){
		const int index = static_cast<int>(scope);
		RootState& state = m_RootStates[index];
		state.Current = m_Model.Current;
		state.TreeOpen = m_Model.TreeOpen;
		state.Selected = m_Model.Selected;
		state.LastSelected = m_Model.LastSelected;
		state.History = m_Model.History;
		state.HistoryIndex = m_Model.HistoryIndex;
		state.TreeScroll = m_Model.TreeScroll;
		state.ContentScroll = m_Model.ContentScroll;
		state.DirTree = m_Model.DirTree;
		state.DirTreeDirty = m_Model.DirTreeDirty;
		state.TreeStamp = m_Model.TreeStamp;
		state.LastTreeCheck = m_Model.LastTreeCheck;
		state.ListingPath = m_Model.ListingPath;
		state.Listing = m_Model.Listing;
		state.ListingDirty = m_Model.ListingDirty;
		state.ListingStamp = m_Model.ListingStamp;
		state.LastListingCheck = m_Model.LastListingCheck;
		state.RecursiveListingPath = m_Model.RecursiveListingPath;
		state.RecursiveListing = m_Model.RecursiveListing;
		state.RecursiveListingDirty = m_Model.RecursiveListingDirty;
		state.RecursiveListingStamp = m_Model.RecursiveListingStamp;
		state.LastRecursiveListingCheck = m_Model.LastRecursiveListingCheck;
		state.SizeCache = m_Model.SizeCache;
		state.SearchEdit = m_Model.SearchEdit;
		state.SearchResults = m_Model.SearchResults;
		state.Search = std::string(m_Model.Search);
		m_RootStatesReady[index] = true;
	}


void ContentBrowserPanel::ApplyRootState(BrowserRootScope scope){
		m_DirectoryRows.Dirty = true;
		const int index = static_cast<int>(scope);
		RootState& state = m_RootStates[index];
		if (!m_RootStatesReady[index])
		{
			m_Model.DirTree.clear();
			m_Model.DirTreeDirty = true;
			m_Model.Current = m_Model.Root;
			m_Model.TreeOpen.clear();
			m_Model.TreeOpen.insert(m_Model.Root);
			m_Model.Selected.clear();
			m_Model.LastSelected.clear();
			m_Model.History.clear();
			m_Model.HistoryIndex = -1;
			m_Model.TreeScroll = 0.0f;
			m_Model.ContentScroll = 0.0f;
			m_Model.SizeCache.clear();
			m_Model.SearchEdit.clear();
			m_Model.Search[0] = '\0';
			m_Model.SearchResults.clear();
			m_Model.RecursiveListing.clear();
			m_Model.RecursiveListingDirty = true;
			m_Model.RecursiveListingStamp = {};
			return;
		}
		std::error_code dirError;
		m_Model.Current = (!state.Current.empty() && std::filesystem::is_directory(state.Current, dirError))
			? state.Current : m_Model.Root;
		m_Model.TreeOpen = state.TreeOpen;
		m_Model.Selected = state.Selected;
		m_Model.LastSelected = state.LastSelected;
		m_Model.History = state.History;
		m_Model.HistoryIndex = state.HistoryIndex;
		m_Model.TreeScroll = state.TreeScroll;
		m_Model.ContentScroll = state.ContentScroll;
		m_Model.DirTree = state.DirTree;
		m_Model.DirTreeDirty = state.DirTree.empty();
		m_Model.TreeStamp = state.TreeStamp;
		m_Model.LastTreeCheck = {};
		m_Model.ListingPath = state.ListingPath;
		m_Model.Listing = state.Listing;
		m_Model.ListingDirty = state.Listing.empty() || state.ListingPath != m_Model.Current;
		m_Model.ListingStamp = state.ListingStamp;
		m_Model.LastListingCheck = {};
		m_Model.RecursiveListingPath = state.RecursiveListingPath;
		m_Model.RecursiveListing = state.RecursiveListing;
		m_Model.RecursiveListingDirty = state.RecursiveListing.empty();
		m_Model.RecursiveListingStamp = state.RecursiveListingStamp;
		m_Model.LastRecursiveListingCheck = {};
		m_Model.SizeCache = state.SizeCache;
		m_Model.SearchEdit = state.SearchEdit;
		std::snprintf(m_Model.Search, sizeof(m_Model.Search), "%s", state.Search.c_str());
		m_Model.SearchResults = state.SearchResults;
		++m_Model.ListingRevision;
		m_Model.SlicesDirty = true;
	}


bool ContentBrowserPanel::SwitchRoot(RootScope scope){
		m_Model.ContentRoot = World::Paths::AssetRoot();
		m_Model.SourceRoot = ProjectSourceRoot();
		m_Model.PluginsRoot = ProjectPluginsRoot();
		m_Model.EngineContentRoot = World::Paths::EngineContentRoot();
		if (scope == BrowserRootScope::ProjectSources && !ProjectSourcesAvailable())
			return false;
		if (scope == BrowserRootScope::ProjectPlugins && !ProjectPluginsAvailable())
			return false;
		if (scope == BrowserRootScope::EngineContent && !EngineContentAvailable())
			return false;
		const std::filesystem::path desiredRoot = RootPathFor(scope);
		if (desiredRoot.empty())
			return false;
		if (scope == m_Model.Scope && m_Model.Root == desiredRoot && !m_Model.Current.empty())
			return true;
		CaptureRootState(m_Model.Scope);
		m_Model.Scope = scope;
		m_Model.Root = desiredRoot;
		m_Model.ContextMenuPath.clear();
		m_Model.ContextMenuPos = {};
		m_Model.BlankMenuPos = {};
		m_Model.RenameActive = false;
		m_Model.RenameTarget.clear();
		m_Model.RenameEdit.clear();
		m_Model.RenameBuffer[0] = '\0';
		m_Model.ShowDeleteModal = false;
		m_Model.ShowNewFolderInput = false;
		m_Model.NewFolderBuffer[0] = '\0';
		m_Model.Clipboard.clear();
		m_Model.ClipboardCut = false;
		m_Model.PendingDropDest.clear();
		SetNewMenuOwner(0);
		m_TreeMenuPath.clear();
		const bool hadReadyState = m_RootStatesReady[static_cast<int>(scope)];
		ApplyRootState(scope);
		if (!hadReadyState)
			InvalidateContents();
		RefreshTree(false);
		if (m_Model.Search[0])
			UpdateSearch();
		SaveState();
		return true;
	}


bool ContentBrowserPanel::RevealPathInRoot(RootScope scope, const std::filesystem::path& absolutePath){
		if (absolutePath.empty())
			return false;
		if (!SwitchRoot(scope))
			return false;
		std::error_code error;
		if (!std::filesystem::exists(absolutePath, error))
			return false;

		const std::filesystem::path normTarget = absolutePath.lexically_normal();
		const std::filesystem::path normRoot = m_Model.Root.lexically_normal();
		std::string targetStr = normTarget.generic_string();
		std::string rootStr = normRoot.generic_string();
		bool isSubPath = false;
#if defined(_WIN32)
		std::string targetLower = targetStr;
		std::string rootLower = rootStr;
		std::transform(targetLower.begin(), targetLower.end(), targetLower.begin(), ::tolower);
		std::transform(rootLower.begin(), rootLower.end(), rootLower.begin(), ::tolower);
		if (targetLower == rootLower)
			isSubPath = true;
		else if (targetLower.rfind(rootLower, 0) == 0 && (rootLower.back() == "/"[0] || targetLower[rootLower.size()] == "/"[0]))
			isSubPath = true;
#else
		if (targetStr == rootStr)
			isSubPath = true;
		else if (targetStr.rfind(rootStr, 0) == 0 && (rootStr.back() == "/"[0] || targetStr[rootStr.size()] == "/"[0]))
			isSubPath = true;
#endif
		if (!isSubPath)
		{
			const std::filesystem::path relative = normTarget.lexically_relative(normRoot);
			if (relative.empty() || *relative.begin() == "..")
				return false;
		}

		const std::filesystem::path navigateTo = normTarget.parent_path();
		if (!navigateTo.empty() && navigateTo != m_Model.Current
			&& std::filesystem::is_directory(navigateTo, error))
		{
			Navigate(navigateTo);
		}
		m_Model.Selected.clear();
		m_Model.Selected.insert(normTarget);
		m_Model.LastSelected = normTarget;
		Reveal(normTarget);
		EnsureItemPassesFilters(normTarget);

		m_Model.Search[0] = 0;
		m_Model.SearchEdit.clear();
		m_Model.SearchResults.clear();
		m_Model.ContentScroll = 0.0f;
		m_Model.ListingDirty = true;
		m_Model.DirTreeDirty = true;
		m_Model.ListingStamp = {};
		m_Model.TreeStamp = {};
		InvalidateContents();
		SaveState();
		return true;
	}


void ContentBrowserPanel::Navigate(const std::filesystem::path& path){
		if (m_Model.HistoryIndex >= 0 && m_Model.HistoryIndex < static_cast<int>(m_Model.History.size()) && m_Model.History[m_Model.HistoryIndex] == path)
			return;
		if (m_Model.HistoryIndex < static_cast<int>(m_Model.History.size()) - 1)
			m_Model.History.resize(m_Model.HistoryIndex + 1);
		m_Model.History.push_back(path);
		m_Model.HistoryIndex = static_cast<int>(m_Model.History.size()) - 1;
		m_Model.PendingDropDest.clear();
		m_Model.Current = path;
		m_Model.Selected.clear();
		m_Model.LastSelected.clear();
		Reveal(path);
		m_Model.ListingDirty = true;
		m_Model.ListingStamp = {};
		m_Model.RecursiveListingDirty = true;
		m_Model.RecursiveListingStamp = {};
		++m_Model.ListingRevision;
		m_Model.SlicesDirty = true;
		SaveState();
		if (m_Model.Search[0])
			UpdateSearch();
	}


void ContentBrowserPanel::Reveal(const std::filesystem::path& path){
		std::filesystem::path current = path;
		while (current != m_Model.Root && !current.empty() && current.has_parent_path())
		{
			m_Model.TreeOpen.insert(current);
			const std::filesystem::path parent = current.parent_path();
			if (parent == current)
				break;
			current = parent;
		}
	}


void ContentBrowserPanel::GoBack(){
		if (m_Model.HistoryIndex > 0)
		{
			--m_Model.HistoryIndex;
			m_Model.PendingDropDest.clear();
			m_Model.Current = m_Model.History[m_Model.HistoryIndex];
			m_Model.Selected.clear();
			m_Model.LastSelected.clear();
			Reveal(m_Model.Current);
			m_Model.ListingDirty = true;
			m_Model.ListingStamp = {};
			m_Model.RecursiveListingDirty = true;
			m_Model.RecursiveListingStamp = {};
			++m_Model.ListingRevision;
			m_Model.SlicesDirty = true;
			SaveState();
			if (m_Model.Search[0])
				UpdateSearch();
		}
	}


void ContentBrowserPanel::GoUp(){
		if (m_Model.Current != m_Model.Root)
			Navigate(m_Model.Current.parent_path());
	}


void ContentBrowserPanel::OpenItem(const std::filesystem::path& path){
		if (std::filesystem::is_directory(path))
		{
			Navigate(path);
			return;
		}
		{
			const EditorAssetKind kind = DescribeAssetType(path, false).Kind;
			if (kind == EditorAssetKind::CppHeader || kind == EditorAssetKind::CppSource)
			{
				m_Host.OpenScriptEditor(path.generic_u8string());
				if (m_Ctx)
					m_Ctx->RecordOp("browser", "open-cpp", path.filename().generic_string(),
						path.generic_string());
				return;
			}
			if (m_Model.Scope == BrowserRootScope::ProjectPlugins && IsPluginManifestPath(path))
			{
				if (auto* shell = dynamic_cast<EditorShell*>(&m_Host))
					shell->OpenInVisualStudioNow(path);
				if (m_Ctx)
					m_Ctx->RecordOp("browser", "open-plugin-manifest", path.filename().generic_string(),
						path.generic_string());
				return;
			}
		}
		// Never fall back to the operating system based on an unknown suffix.
		// Explicit source imports and normal opens share the same mount resolver.
		m_Host.OpenAsset(path.generic_u8string());
		if (m_Ctx)
			m_Ctx->RecordOp("browser", "open-asset", path.filename().generic_u8string(), path.generic_u8string());
	}

void ContentBrowserPanel::OpenSourceAsset(const std::filesystem::path& path)
	{
		Editor::AssetOpenTarget target;
		std::string error;
		if (!Editor::AssetOpenService::Resolve(path.generic_u8string(), target, error))
		{
			NotifyAssetFailure(error);
			return;
		}
		const auto& logical = target.Logical;
		const bool engine = logical.rfind("engine/", 0) == 0;
		const auto& root = engine ? Paths::EngineContentRoot() : Paths::AssetRoot();
		if (IsTextureSourcePath(path))
		{
			if (logical.empty())
			{
				NotifyAssetFailure(Wui::Tr("panel.content_browser.texture.outside_root",
					"Texture settings need an asset inside the content root."));
			}
			else
			{
				std::string assetLogical;
				bool created = false;
				std::string error;
				const std::filesystem::path toolRoot = TextureToolRoot();
				if (!Editor::EnsureTextureAssetForSource(toolRoot, logical, &assetLogical, &created, error))
				{
					NotifyAssetFailure(error);
					WLD_CORE_WARN("[texture] double-click import failed for '{0}': {1}", logical, error);
				}
				else
				{
					InvalidateContents();
					m_TextureBadges.erase(path);
					if (created)
					{
						WLD_CORE_INFO("[texture] double-click created texture asset: {0}", assetLogical);
						if (m_Ctx)
							m_Ctx->RecordOp("browser", "create-texture-asset", logical, assetLogical);
						m_Host.Notify(Wui::TrFormat(
							"panel.content_browser.notice.texture_asset_created", "Created {asset}",
							{ { "asset", assetLogical } }));
						const std::filesystem::path createdDisk = Editor::ResolveTextureDiskPath(toolRoot, assetLogical);
						NotifyAssetWritten(createdDisk);
						SelectCreated(createdDisk, "create-texture-asset");
					}
					OpenTextureSettingsLogical(assetLogical, false);
				}
			}
		}
		else if (LowerExtension(path) == ".fbx")
		{
			std::filesystem::path siblingPhys = path;
			siblingPhys.replace_extension(".wmodel");
			std::error_code siblingError;
			const Asset::ModelImportSettings resolvedSettings =
				Asset::ModelImportSettings::ResolveForImport(siblingPhys.string());
			if (std::filesystem::is_regular_file(siblingPhys, siblingError))
			{
				Asset::WModelData::MetaData siblingMeta;
				std::string metaError;
				if (Asset::WModelIO::ReadMeta(siblingPhys.string(), siblingMeta, &metaError)
					&& siblingMeta.ImporterVersion >= 1u)
				{
					bool upToDate = (engine);
					if (!upToDate && siblingMeta.SettingsHash == Asset::ModelImportSettings::Hash(resolvedSettings))
					{
						std::ifstream srcFile(path, std::ios::binary | std::ios::ate);
						if (srcFile)
						{
							const std::streamoff srcSize = srcFile.tellg();
							if (srcSize >= 0)
							{
								srcFile.seekg(0);
								std::vector<uint8_t> srcBytes(static_cast<size_t>(srcSize));
								if (srcSize == 0 || srcFile.read(reinterpret_cast<char*>(srcBytes.data()), srcSize))
								{
									uint64_t hash = 14695981039346656037ULL;
									for (const uint8_t byte : srcBytes)
									{
										hash ^= byte;
										hash *= 1099511628211ULL;
									}
									upToDate = (hash == siblingMeta.SourceFingerprint);
								}
							}
						}
					}
					if (upToDate)
					{
						std::string siblingLogical = std::filesystem::u8path(logical).replace_extension(".wmodel").generic_u8string();
						m_Host.OpenModelPreview(siblingLogical);
						WLD_CORE_INFO("[model] opened existing .wmodel for '{0}': {1}",
							path.filename().generic_string(), siblingLogical);
						return;
					}
				}
			}

			std::error_code destError;
			const std::filesystem::path destRelative =
				std::filesystem::relative(path.parent_path(), root, destError);
			const std::string destination = (destError || destRelative == ".") ? std::string() : destRelative.generic_string();
			Asset::FbxImportResult fbxResult;
			std::string importError;
			if (!Asset::FbxImporter::ImportFileWithSettings(path.string(), root.string(),
				resolvedSettings, &fbxResult, &importError, destination))
			{
				const std::string msg = importError.empty() ? "FBX import failed" : importError;
				WLD_CORE_WARN("[fbx] import '{0}' failed: {1}", path.string(), msg);
				NotifyAssetFailure(msg);
			}
			else
			{
				auto notifyLogical = [this, &root](const std::string& outRel)
				{
					if (outRel.empty()) return;
					std::filesystem::path p(outRel);
					if (!p.is_absolute()) p = root / p;
					NotifyAssetWritten(p);
					m_Host.RefreshAssetCatalog(outRel);
				};
				notifyLogical(fbxResult.WModelPath);
				notifyLogical(fbxResult.WSkeletonPath);
				for (const std::string& clipPath : fbxResult.WClipPaths)
					notifyLogical(clipPath);
				for (const std::string& matPath : fbxResult.MaterialPaths)
					notifyLogical(matPath);
				Editor::AssetCatalog::InvalidateAll();
				InvalidateContents();
				std::string modelLogical = fbxResult.WModelPath;
				if (engine && !modelLogical.empty() && modelLogical.rfind("engine/", 0) != 0)
					modelLogical = "engine/" + modelLogical;
				if (!modelLogical.empty())
					m_Host.OpenModelPreview(modelLogical);
				m_Host.Notify(Wui::TrFormat("panel.content_browser.fbx_imported",
					"Imported FBX '{file}': {verts} verts, {bones} bones, {clips} clips",
					{ { "file", path.filename().generic_string() },
					  { "verts", std::to_string(fbxResult.VertexCount) },
					  { "bones", std::to_string(fbxResult.BoneCount) },
					  { "clips", std::to_string(fbxResult.AnimationClipCount) } }));
			}
		}
		else if (LowerExtension(path) == ".gltf" || LowerExtension(path) == ".glb" || LowerExtension(path) == ".obj")
		{
			std::filesystem::path siblingPhys = path;
			siblingPhys.replace_extension(".wmodel");
			std::error_code siblingError;
			if (std::filesystem::is_regular_file(siblingPhys, siblingError))
			{
				Asset::WModelData::MetaData siblingMeta;
				std::string metaError;
				if (Asset::WModelIO::ReadMeta(siblingPhys.string(), siblingMeta, &metaError)
					&& siblingMeta.ImporterVersion == 1u)
				{
					bool upToDate = (engine);
					if (!upToDate)
					{
						const Asset::ModelImportSettings resolvedSettings =
							Asset::ModelImportSettings::ResolveForImport(siblingPhys.string());
						if (siblingMeta.SettingsHash == Asset::ModelImportSettings::Hash(resolvedSettings))
						{
							std::ifstream srcFile(path, std::ios::binary | std::ios::ate);
							if (srcFile)
							{
								const std::streamoff srcSize = srcFile.tellg();
								if (srcSize >= 0)
								{
									srcFile.seekg(0);
									std::vector<uint8_t> srcBytes(static_cast<size_t>(srcSize));
									if (srcSize == 0 || srcFile.read(reinterpret_cast<char*>(srcBytes.data()), srcSize))
									{
										uint64_t hash = 14695981039346656037ULL;
										for (const uint8_t byte : srcBytes)
										{
											hash ^= byte;
											hash *= 1099511628211ULL;
										}
										upToDate = (hash == siblingMeta.SourceFingerprint);
									}
								}
							}
						}
					}
					if (upToDate)
					{
						std::string siblingLogical = std::filesystem::u8path(logical).replace_extension(".wmodel").generic_u8string();
						m_Host.OpenModelPreview(siblingLogical);
						WLD_CORE_INFO("[model] opened existing .wmodel for '{0}': {1}",
							path.filename().generic_string(), siblingLogical);
						return;
					}
				}
			}
			std::string message;
			std::error_code destError;
			const std::filesystem::path destRelative =
				std::filesystem::relative(path.parent_path(), root, destError);
			const std::string destination = (destError || destRelative == ".") ? std::string() : destRelative.generic_string();
			if (!m_Host.RequestImportModelFileToAsync(path.string(), destination, root,
				engine, &message))
			{
				WLD_CORE_WARN("[model] import '{0}' failed: {1}", path.string(), message);
				NotifyAssetFailure(message);
			}
		}
	}

void ContentBrowserPanel::PasteInto(const std::filesystem::path& destination){
		if (Editor::IsProtectedThemeAsset(destination) || (m_Model.ClipboardCut &&
			std::any_of(m_Model.Clipboard.begin(), m_Model.Clipboard.end(), Editor::ContainsProtectedThemeAssets)))
		{
			m_Host.Notify(Wui::Tr("panel.theme.asset_read_only", "This theme asset is read-only. Copy it to a writable project folder to edit it."));
			return;
		}
		std::vector<std::filesystem::path> failed;
		for (const auto& path : m_Model.Clipboard)
		{
			try
			{
				const auto destPath = m_Model.ClipboardCut ? destination / path.filename() :
					UiAssetOperations::CopyDestination(path, destination);
				if (path == destPath) continue;
				std::string error;
				const bool ok = m_Model.ClipboardCut ? UiAssetOperations::Move(path, destPath, &error) :
					UiAssetOperations::Copy(path, destPath, &error);
				if (!ok) throw std::runtime_error(error);
				if (m_Model.ClipboardCut)
				{
					if (m_Model.Selected.erase(path)) m_Model.Selected.insert(destPath);
					if (m_Model.LastSelected == path) m_Model.LastSelected = destPath;
				}
				if (m_Ctx) m_Ctx->RecordOp("browser", m_Model.ClipboardCut ? "move" : "copy",
					path.filename().string(), "-> " + destPath.string());
			}
			catch (const std::exception& ex)
			{
				failed.push_back(path);
				m_Host.Notify(ex.what());
				WLD_CORE_ERROR("Content browser paste failed for {0}: {1}", path.u8string(), ex.what());
			}
		}
		if (m_Model.ClipboardCut)
		{
			m_Model.Clipboard = std::move(failed);
			m_Model.ClipboardCut = !m_Model.Clipboard.empty();
		}
		InvalidateContents();
		SaveState();
		if (m_Model.Search[0])
			UpdateSearch();
	}


namespace ContentBrowserPanelDetail
{
	// Menus only check the reserved names. At preview and again before any
	// mutation, inspect the whole selection, including nested level entries.
	std::string BrowserDeletionError(const std::filesystem::path& root,
		const std::set<std::filesystem::path>& targets, bool inspectFolders)
	{
		namespace fs = std::filesystem;
		using Package = Level::LevelPackage;
		const bool zh = Wui::GetLanguage().rfind("zh", 0) == 0;
		const auto protectedLevel = [zh](const fs::path& file) {
			return (zh ? "关卡入口和实体目录必须一起处理。请在关卡面板中移至恢复目录。"
				: "Keep level entries and entity folders together. Move the level to recovery in the Levels panel.")
				+ std::string(" · ") + file.generic_u8string();
		};
		const auto unsafe = [zh](const fs::path& file) {
			return (zh ? "无法安全核对删除路径，未删除任何项目。" : "Cannot verify deletion path. Nothing was deleted.")
				+ std::string(" · ") + file.generic_u8string();
		};
		for (const auto& path : targets)
		{
			const auto relative = path.lexically_normal().lexically_relative(root.lexically_normal());
			if (relative.empty() || relative == "." || *relative.begin() == ".." || relative.has_root_path())
				return unsafe(path);
			const auto first = LowerAscii(relative.begin()->generic_u8string());
			if (LowerExtension(path) == Package::EntryExtension || first == Package::LevelsDirName
				|| (first == Package::ScenesDirName && relative.parent_path().empty()))
				return protectedLevel(relative);
			if (!inspectFolders) continue;
			std::error_code ec;
			const auto actual = fs::relative(path, root, ec);
			if (ec || actual != relative) return unsafe(path);
			const auto redirected = [](const fs::path& item) {
#ifdef _WIN32
				const DWORD attributes = GetFileAttributesW(item.c_str());
				return attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
#else
				std::error_code error;
				return fs::is_symlink(item, error) || error;
#endif
			};
			if (redirected(path)) return unsafe(path);
			const bool directory = fs::is_directory(path, ec);
			if (ec) return unsafe(path);
			if (!directory) continue;
			for (fs::recursive_directory_iterator it(path, fs::directory_options::none, ec), end;
				!ec && it != end; it.increment(ec))
			{
				if (LowerExtension(it->path()) == Package::EntryExtension)
					return protectedLevel(it->path().lexically_relative(root));
				if (redirected(it->path())) return unsafe(it->path());
			}
			if (ec) return unsafe(path);
		}
		return {};
	}
}

void ContentBrowserPanel::DeleteSelection(){
		const auto blocked = BrowserDeletionError(m_Model.Root, m_Model.Selected, true);
		if (!blocked.empty())
		{
			m_Host.Notify(blocked);
			if (m_Ctx) m_Ctx->RecordOp("browser", "delete-blocked", blocked, "");
			return;
		}
		const std::vector<std::filesystem::path> targets(m_Model.Selected.begin(), m_Model.Selected.end());
		if (std::any_of(targets.begin(), targets.end(), Editor::ContainsProtectedThemeAssets))
		{
			m_Host.Notify(Wui::Tr("panel.theme.asset_read_only", "This theme asset is read-only. Copy it to a writable project folder to edit it."));
			return;
		}
		const size_t count = targets.size();
		bool removedCurrent = false;
		for (const auto& path : targets)
		{
			if (m_Model.Current == path || IsWithinOrEqual(m_Model.Current, path))
				removedCurrent = true;
			const bool covered = std::any_of(targets.begin(), targets.end(),
				[&](const std::filesystem::path& other) { return other != path && IsWithinOrEqual(path, other); });
			if (covered)
				continue;
			std::error_code ec;
			std::filesystem::remove_all(path, ec);
			if (ec)
				WLD_CORE_WARN("Content browser delete failed for '{0}': {1}", path.string(), ec.message());
		}

		const auto referenced = [&](const std::filesystem::path& entry)
		{
			return std::any_of(targets.begin(), targets.end(),
				[&](const std::filesystem::path& target) { return IsWithinOrEqual(entry, target); });
		};
		for (auto it = m_Model.TreeOpen.begin(); it != m_Model.TreeOpen.end();)
		{
			if (referenced(*it)) it = m_Model.TreeOpen.erase(it);
			else ++it;
		}
		m_Model.History.erase(std::remove_if(m_Model.History.begin(), m_Model.History.end(), referenced), m_Model.History.end());
		m_Model.HistoryIndex = static_cast<int>(m_Model.History.size()) - 1;
		m_Model.Clipboard.erase(std::remove_if(m_Model.Clipboard.begin(), m_Model.Clipboard.end(), referenced), m_Model.Clipboard.end());
		if (!m_Model.RenameTarget.empty() && referenced(m_Model.RenameTarget))
		{
			m_Model.RenameTarget.clear();
			m_Model.RenameEdit.clear();
			m_Model.RenameActive = false;
			m_TreeRenameTarget.clear();
		}
		if (!m_Model.PendingDropDest.empty() && referenced(m_Model.PendingDropDest))
			m_Model.PendingDropDest.clear();

		m_Model.Selected.clear();
		m_Model.LastSelected.clear();
		if (removedCurrent)
			Navigate(m_Model.Root);
		InvalidateContents();
		SaveState();
		if (m_Model.Search[0])
			UpdateSearch();
		if (m_Ctx) m_Ctx->RecordOp("browser", "delete", std::to_string(count), "");
	}


void ContentBrowserPanel::CreateFolder(Wui::WuiContext& ctx){
		CreateFolderIn(ctx, m_Model.Current);
	}


std::filesystem::path ContentBrowserPanel::CreateFolderIn(Wui::WuiContext& ctx, const std::filesystem::path& parentDir){
		if (Editor::IsProtectedThemeAsset(parentDir))
		{
			m_Host.Notify(Wui::Tr("panel.theme.asset_read_only", "This theme asset is read-only. Copy it to a writable project folder to edit it."));
			return {};
		}
		std::filesystem::path newPath = parentDir / "New Folder";
		int counter = 1;
		while (std::filesystem::exists(newPath))
			newPath = parentDir / ("New Folder (" + std::to_string(counter++) + ")");
		try
		{
			if (Editor::IsProtectedThemeAsset(newPath) || !std::filesystem::create_directory(newPath)) return {};
			m_Model.Selected.clear();
			m_Model.Selected.insert(newPath);
			m_Model.LastSelected = newPath;
			InvalidateContents();
			SaveState();
			if (m_Ctx) m_Ctx->RecordOp("browser", "mkdir", newPath.filename().string(), "");
			StartRename(ctx, newPath);
			return newPath;
		}
		catch (const std::exception& error)
		{
			WLD_CORE_ERROR("Could not create directory: {0}", error.what());
			return {};
		}
	}

}

