#pragma once

#include "WUI/Common/EditorPanel.h"
#include "WUI/Common/EditorAssetTypes.h"
#include "WUI/Panels/TextureSettingsPanel.h"
#include "World/Asset/AssetTypeRegistry.h"
#include "World/Renderer/Material.h"
#include "World/RHI/Rhi.h"
#include "World/Renderer/Texture/TextureLibrary.h"
#include "World/WUI/WuiWidget.h"
#include "World/WUI/Widgets/WuiChrome.h"
#include "World/Utils/Paths.h"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace World
{
	namespace Editor { class AssetInspection; }

	enum class BrowserRootScope
	{
		Content = 0,
		ProjectSources = 1,
		ProjectPlugins = 2,
		EngineContent = 3,
	};

	struct BrowserDirNode
	{
		std::filesystem::path Path;
		int Depth = 0;
		bool HasChildren = false;
	};

	struct ContentBrowserModel
	{
		std::filesystem::path Root = World::Paths::AssetRoot();
		std::filesystem::path ContentRoot = World::Paths::AssetRoot();
		std::filesystem::path SourceRoot;
		std::filesystem::path PluginsRoot;
		std::filesystem::path EngineContentRoot = World::Paths::EngineContentRoot();
		BrowserRootScope Scope = BrowserRootScope::Content;
		std::filesystem::path Current;
		char Search[256] = { 0 };
		std::vector<std::filesystem::path> SearchResults;
		std::set<std::filesystem::path> Selected;
		std::filesystem::path LastSelected;
		std::filesystem::path RenameTarget;
		char RenameBuffer[256] = { 0 };
		std::string RenameEdit;
		std::string RenameExtension;
		bool RenameActive = false;
		bool RenameNeedsFocus = false;
		std::string SearchEdit;
		std::filesystem::path ContextMenuPath;
		glm::vec2 ContextMenuPos {};
		glm::vec2 BlankMenuPos {};
		std::vector<std::filesystem::path> Clipboard;
		bool ClipboardCut = false;
		bool ShowDeleteModal = false;
		std::vector<std::filesystem::path> History;
		int HistoryIndex = -1;
		bool ShowNewFolderInput = false;
		char NewFolderBuffer[256] = { 0 };
		std::filesystem::path PendingDropDest;
		bool ListMode = false;
		std::set<std::filesystem::path> TreeOpen;
		float TreeScroll = 0;
		float ContentScroll = 0;
		std::vector<BrowserDirNode> DirTree;
		bool DirTreeDirty = true;
		std::filesystem::file_time_type TreeStamp {};
		std::chrono::steady_clock::time_point LastTreeCheck {};
		std::filesystem::path ListingPath;
		std::vector<std::filesystem::path> Listing;
		bool ListingDirty = true;
		std::filesystem::file_time_type ListingStamp {};
		std::chrono::steady_clock::time_point LastListingCheck {};
		std::filesystem::path RecursiveListingPath;
		std::vector<std::filesystem::path> RecursiveListing;
		bool RecursiveListingDirty = true;
		std::filesystem::file_time_type RecursiveListingStamp {};
		std::chrono::steady_clock::time_point LastRecursiveListingCheck {};
		uint32_t TypeFilterMask = 0u;
		BrowserLodFilter LodFilter = BrowserLodFilter::All;
		std::map<std::filesystem::path, std::pair<std::filesystem::file_time_type, uintmax_t>> SizeCache;
		uint64_t ListingRevision = 1;
		bool SlicesDirty = true;
		std::vector<struct BrowserSlice> CachedSlices;
		uint64_t CachedSlicesRevision = 0;
		bool CachedSearching = false;
		bool CachedRecursiveFilter = false;
		uint32_t CachedTypeMask = 0u;
		BrowserLodFilter CachedLodFilter = BrowserLodFilter::All;
		bool CachedListMode = false;
		int CachedSortColumn = -1;
		bool CachedSortAscending = true;
		BrowserRootScope CachedScope = BrowserRootScope::Content;
	};

	struct BrowserSlice
	{
		std::filesystem::path Path;
		std::string LogicalPath;
		std::string ThumbnailPath;
		AssetCategory ThumbCategory = AssetCategory::Unknown;
		bool IsDir = false;
		uintmax_t Size = 0;
		bool SizeKnown = false;
		std::string Name;
		std::string Type;
		EditorAssetKind Kind = EditorAssetKind::Unknown;
		bool GeneratedSource = false;
		bool UnexpectedSourceInContent = false;
		bool PluginManifest = false;
		bool HasTextureAsset = false;
		Editor::TextureArtifactState TextureArtifact = Editor::TextureArtifactState::NoArtifact;
		bool TextureArtifactKnown = false;
		std::string TypeLabel;
		std::string Extension;
		mutable float CachedGridBudget = -1.0f;
		mutable float CachedGridUiScale = -1.0f;
		mutable std::string CachedShownName;
		mutable float CachedShownNameW = 0.0f;
		mutable std::string CachedShownInfo;
		mutable float CachedShownInfoW = 0.0f;
	};

	class ContentBrowserPanel final : public EditorPanel
	{
	public:
		using RootScope = BrowserRootScope;
		explicit ContentBrowserPanel(PanelHost& host, std::string instanceId = "content_browser");
		~ContentBrowserPanel();
		const char* Id() const override { return m_InstanceId.c_str(); }
		const char* Title() const override { return "Content Browser"; }
		void OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host) override;
		bool OnShortcut(uint32_t keyCode, bool ctrl, bool shift, bool alt) override;
		void RefreshContents();
		void OnAsyncModelImportCompleted(const std::filesystem::path& outputRoot,
			const std::string& logicalModel);
		bool SwitchRoot(RootScope scope);
		RootScope CurrentRoot() const { return m_Model.Scope; }
		bool ProjectSourcesAvailable() const;
		bool ProjectPluginsAvailable() const;
		const std::filesystem::path& CurrentDirectory() const { return m_Model.Current; }
		bool RevealPathInRoot(RootScope scope, const std::filesystem::path& absolutePath);
		bool SelectAsset(const std::string& logicalPath, const char* op);
		void OpenSourceAsset(const std::filesystem::path& path);
		bool ConsumePendingLuaWizardRequest();

		bool OpenNewMaterialWizard(std::string* message = nullptr);
		bool OpenNewMaterialFromSelection(std::string* message = nullptr);
		bool OpenNewShaderWizard(std::string* message = nullptr);

	private:
		std::string ControlKey(const std::string& key) const;
		Wui::WuiId ControlId(const char* key) const;
		Wui::WuiId ControlId(const std::string& key) const { return ControlId(key.c_str()); }
		std::function<void()> BindCommand(std::function<void()> command) const;
		void QueueCommand(Wui::WuiContext& ctx, std::function<void()> command) const;
		void UpdateSearch();
		void OpenItem(const std::filesystem::path& path);
		void PasteInto(const std::filesystem::path& destination);
		void DeleteSelection();
		void Navigate(const std::filesystem::path& path);
		void Reveal(const std::filesystem::path& path);
		void GoBack();
		void GoUp();
		void CreateFolder(Wui::WuiContext& ctx);
		std::filesystem::path CreateFolderIn(Wui::WuiContext& ctx, const std::filesystem::path& parentDir);
		void RegisterDefaultAssetTypes();
		void UnregisterDefaultAssetTypes();
		bool CreateAssetFromRegistry(const std::string& typeId, std::string* error);
		void NotifyAssetWritten(const std::filesystem::path& absolute);

		bool CreateMaterialAsset(const std::filesystem::path& dir, std::string* error,
			std::filesystem::path* outPath);
		bool RenderNewAssetRow(Wui::WuiContext& ctx, Wui::WuiId rowId, const Wui::WuiRect& row,
			const Wui::WuiTheme& theme);
		void SetNewMenuOwner(int owner);
		void QueueAssetCreation(Wui::WuiContext& ctx, std::string typeId);
		static bool CompactNewMenu(const Wui::WuiContext& ctx);
		void RenderNewAssetMenu(Wui::WuiContext& ctx, Wui::WuiId popup, int owner, bool canCreate,
			const char* idPrefix, glm::vec2& origin, const Wui::WuiRect& parent, const Wui::WuiTheme& theme);
		bool RenderNewAssetItems(Wui::WuiContext& ctx, const char* idPrefix, glm::vec2& origin,
			const Wui::WuiRect& parentMenu, const Wui::WuiRect& clampArea, const Wui::WuiTheme& theme);
		Wui::WuiRect RenderNewAssetSubmenu(Wui::WuiContext& ctx, const char* idPrefix,
			const Wui::WuiRect& parentRow, const std::vector<std::string>& typeIds,
			float subX, float subW, const Wui::WuiRect& clampArea, const Wui::WuiTheme& theme);
		void NotifyAssetFailure(const std::string& error);
		// ---- U25-M2 ---- 
		void CloseNewMaterialModal(Wui::WuiContext& ctx);
		void DrawNewMaterialModal(Wui::WuiContext& ctx);
		std::string NewMaterialBaseName() const;
		std::string NewMaterialTarget() const;
		std::string NewMaterialNameError() const;
		void OpenNewShaderModal(Wui::WuiContext& ctx);
		void CloseNewShaderModal(Wui::WuiContext& ctx);
		void DrawNewShaderModal(Wui::WuiContext& ctx);
		std::string NewShaderTarget() const;
		std::string NewShaderNameError() const;
		static std::string ShaderContractHeader();
		static std::string ShaderTemplateSource(int templateIndex);
		static MaterialDesc MaterialDescForTemplate(int templateIndex, const std::string& name,
			const MaterialDesc& seed, bool preserveSeedAppearance = false);
		void DeliverCrossWindowDrop(Wui::WuiContext& ctx, glm::vec2 release);
		bool GlobalCursorScreen(const Wui::WuiContext& ctx, glm::vec2 position, float* outX, float* outY) const;
		void RegisterSliceNode(const BrowserSlice& slice, const Wui::WuiRect& rect);
		void SelectCreated(const std::filesystem::path& path, const char* op);
		void ApplyRename(const std::filesystem::path& target, const std::string& newName);
		void StartRename(Wui::WuiContext& ctx, const std::filesystem::path& path);
		void RenderRenameField(Wui::WuiContext& ctx, const std::filesystem::path& path, const Wui::WuiRect& rect, const Wui::WuiTheme& theme);
		void OpenInExplorer(const std::filesystem::path& path);
		void OpenTextureSettingsLogical(const std::string& logical, bool resetConfirm);
		void OpenTextureSettingsFor(const std::filesystem::path& path, bool resetConfirm);
		std::filesystem::path TextureToolRoot() const;
		void ReimportTextureAsset(const std::filesystem::path& assetPath);
		void CreateTextureAssetFor(const std::filesystem::path& sourcePath);
		void ImportSourceToWtex(const std::filesystem::path& sourcePath, bool removeSource);
		void ImportSourceToWmodel(const std::filesystem::path& sourcePath, bool removeSource);
		void ImportTextureDialog(const std::filesystem::path& destDir);
		void ExportTextureAssetDialog(const std::filesystem::path& assetPath);
		void ExportModelAssetDialog(const std::filesystem::path& assetPath);
		void ExportSelectedAssetsDialog();
		void ImportDroppedTexture(const std::filesystem::path& source, const Wui::WuiRect& panelRect,
			const std::filesystem::path& plannedTarget = {});
		struct DropImport
		{
			std::filesystem::path Source, Target;
			bool Model = false, Renamed = false;
		};
		std::vector<DropImport> m_DropImports;
		std::filesystem::path m_DropRoot;
		float m_ImportScroll = 0;
		std::set<std::filesystem::path> m_DeletePreview;
		float m_DeleteScroll = 0;
		bool ResolveTextureBadge(const std::filesystem::path& sourcePath,
			Editor::TextureArtifactState* outArtifact, bool* hasAsset);
		void PollAsyncTasks();
		bool LogicalPathFor(const std::filesystem::path& path, std::string* outLogical) const;
		void RegisterTextureBadgeNode(const BrowserSlice& slice, const Wui::WuiRect& rect);
		void RegisterGeneratedBadgeNode(const BrowserSlice& slice, const Wui::WuiRect& rect);
		void RegisterUnexpectedSourceBadgeNode(const BrowserSlice& slice, const Wui::WuiRect& rect);
		void OpenFolderInExplorer(const std::filesystem::path& path);
		void Cut();
		void Copy();
		void SelectAll(const std::vector<std::filesystem::path>& paths);
		void RefreshTree(bool force);
		void RefreshListing();
		void RefreshRecursiveListing();
		void EnsureItemPassesFilters(const std::filesystem::path& path);
		uintmax_t FileSize(const std::filesystem::path& path);
		void InvalidateContents();
		void SaveState();
		void FlushSaveState();
		void LoadState();
		struct RootState
		{
			std::filesystem::path Current;
			std::set<std::filesystem::path> TreeOpen;
			std::set<std::filesystem::path> Selected;
			std::filesystem::path LastSelected;
			std::vector<std::filesystem::path> History;
			int HistoryIndex = -1;
			float TreeScroll = 0.0f;
			float ContentScroll = 0.0f;
			std::vector<BrowserDirNode> DirTree;
			bool DirTreeDirty = true;
			std::filesystem::file_time_type TreeStamp {};
			std::chrono::steady_clock::time_point LastTreeCheck {};
			std::filesystem::path ListingPath;
			std::vector<std::filesystem::path> Listing;
			bool ListingDirty = true;
			std::filesystem::file_time_type ListingStamp {};
			std::chrono::steady_clock::time_point LastListingCheck {};
			std::filesystem::path RecursiveListingPath;
			std::vector<std::filesystem::path> RecursiveListing;
			bool RecursiveListingDirty = true;
			std::filesystem::file_time_type RecursiveListingStamp {};
			std::chrono::steady_clock::time_point LastRecursiveListingCheck {};
			std::map<std::filesystem::path, std::pair<std::filesystem::file_time_type, uintmax_t>> SizeCache;
			std::string SearchEdit;
			std::vector<std::filesystem::path> SearchResults;
			std::string Search;
		};
			RootState m_RootStates[4];
			bool m_RootStatesReady[4] { false, false, false, false };
		void CaptureRootState(BrowserRootScope scope);
		void ApplyRootState(BrowserRootScope scope);
			std::filesystem::path ProjectSourceRoot() const;
			std::filesystem::path ProjectPluginsRoot() const;
			std::filesystem::path EngineContentRoot() const;
			bool EngineContentAvailable() const;
			std::filesystem::path RootPathFor(BrowserRootScope scope) const;
			static std::string ScopeKey(BrowserRootScope scope);
			mutable double m_SourceRootCheckedAt = -1.0;
			mutable std::filesystem::path m_SourceRootChecked;
			mutable bool m_SourceRootAvailable = false;
			mutable double m_PluginsRootCheckedAt = -1.0;
			mutable std::filesystem::path m_PluginsRootChecked;
			mutable bool m_PluginsRootAvailable = false;
		void RenderGridSlices(Wui::WuiContext& ctx, const Wui::WuiRect& area, const Wui::WuiTheme& theme,
			const std::vector<BrowserSlice>& slices,
			const std::function<void(const std::filesystem::path&, const Wui::WuiRect&, bool)>& interact,
			bool treeRenameDrawn);
		void RenderListSlices(Wui::WuiContext& ctx, const Wui::WuiRect& area, const Wui::WuiTheme& theme,
			const std::vector<BrowserSlice>& slices, int& sortColumn, bool& sortAscending,
			const std::function<void(const std::filesystem::path&, const Wui::WuiRect&, bool)>& interact,
			bool treeRenameDrawn);

		PanelHost& m_Host;
		const std::string m_InstanceId;
		ContentBrowserModel m_Model;
		int m_SortColumn = -1;
		bool m_SortAscending = true;
		struct DirectoryRows
		{
			std::vector<Wui::TreeViewItem> Items;
			std::vector<size_t> NodeIndices;
			std::set<std::filesystem::path> Expanded;
			std::filesystem::path Current;
			bool Dirty = true;
		};
		DirectoryRows m_DirectoryRows;
		void UpdateDirectoryRows();
		enum class FavoriteDialog { None, NewGroup, RenameGroup, Relink, Cleanup, Preview, FavoritePreview, Sprites };
		enum class FavoriteMenu { Header, Group, Entry, Types, Move };
		struct FavoriteDrop
		{
			Wui::WuiRect Rect;
			std::string Group, Before;
			bool GroupHeader = false;
		};
		struct FavoriteUi
		{
			bool Expanded = false, Flat = false, FocusDraft = false, FolderFilter = false;
			bool MissingFilter = false, HasFocus = false;
			float Scroll = 0, SpriteScroll = 0;
			uint32_t TypeMask = 0;
			std::string Query, Anchor, Target, Draft, Error, DragKey, SpriteQuery;
			std::set<std::string> Folded, Selected;
			std::filesystem::path Reveal;
			std::vector<FavoriteDrop> Drops;
			std::optional<glm::vec2> Release;
			FavoriteMenu Menu = FavoriteMenu::Header;
			FavoriteDialog Dialog = FavoriteDialog::None;
			glm::vec2 Origin {};
			std::shared_ptr<Editor::AssetInspection> Inspection;
			int64_t PreviewStamp = 0;
			bool PreviewLoaded = false;
		} m_Favorites;
		bool SupportsFavorites() const;
		bool RenderFavoriteMark(Wui::WuiContext& ctx, const Wui::WuiRect& slot, const std::string& key,
			const char* source, const Wui::WuiTheme& theme);
		float RenderFavorites(Wui::WuiContext& ctx, const Wui::WuiRect& sidebar, const Wui::WuiTheme& theme);
		void RenderFavoriteMenu(Wui::WuiContext& ctx, const Wui::WuiTheme& theme);
		void RenderFavoriteDialog(Wui::WuiContext& ctx, const Wui::WuiTheme& theme);
		void ShowFavoriteDialog(FavoriteDialog dialog, std::string key = {}, std::string draft = {});
		void ActivateFavorite(const std::string& key, bool folder, bool locate);
		void FinishFavoriteDrop(Wui::WuiContext& ctx, const std::optional<glm::vec2>& release);
		bool SetSelectionFavorite(bool add, const std::string& group = {});
		bool FavoriteResult(bool ok);
		struct TextureBadgeEntry
		{
			bool Valid = false;
			bool Pending = false;
			bool HasAsset = false;
			bool HasArtifact = false;
			std::chrono::steady_clock::time_point LastCheck {};
			std::filesystem::file_time_type SourceStamp {};
			std::filesystem::file_time_type AssetStamp {};
			std::filesystem::file_time_type ArtifactStamp {};
			Editor::TextureArtifactState Artifact = Editor::TextureArtifactState::NoArtifact;
		};
		struct PendingBadgeRequest
		{
			std::filesystem::path SourcePath;
			std::filesystem::path Root;
			std::string Logical;
			bool HasAsset = false;
			bool HasArtifact = false;
			std::filesystem::file_time_type SourceStamp {};
			std::filesystem::file_time_type AssetStamp {};
			std::filesystem::file_time_type ArtifactStamp {};
			Editor::TextureArtifactState Artifact = Editor::TextureArtifactState::NoArtifact;
		};
		struct AsyncTreeScanResult
		{
			std::filesystem::path Root;
			std::filesystem::file_time_type Stamp {};
			std::vector<BrowserDirNode> Nodes;
		};
		struct AsyncRecursiveScanResult
		{
			std::filesystem::path Dir;
			std::filesystem::file_time_type Stamp {};
			std::vector<std::filesystem::path> Entries;
		};
		std::map<std::filesystem::path, TextureBadgeEntry> m_TextureBadges;
		std::vector<PendingBadgeRequest> m_PendingBadgeQueue;
		std::future<std::vector<PendingBadgeRequest>> m_AsyncBadgeFuture;
		bool m_AsyncBadgeRunning = false;
		std::future<AsyncTreeScanResult> m_AsyncTreeFuture;
		bool m_AsyncTreeRunning = false;
		std::filesystem::path m_AsyncTreeTargetRoot;
		std::future<AsyncRecursiveScanResult> m_AsyncRecursiveFuture;
		bool m_AsyncRecursiveRunning = false;
		std::filesystem::path m_AsyncRecursiveTargetDir;
		bool m_StateDirty = false;
		std::chrono::steady_clock::time_point m_StateDirtyAt {};
		bool m_NewMaterialOpen = false;
		uint32_t m_NewMaterialOpenedFrame = 0;
		std::string m_NewMaterialName;
		std::vector<std::string> m_NewMaterialFolders;
		int m_NewMaterialFolderIndex = 0;
		int m_NewMaterialTemplate = 0;        // index into MaterialLibrary::BuiltinTemplates()
		std::vector<std::string> m_NewMaterialParentPaths;
		int m_NewMaterialParentIndex = 0;
		std::string m_NewMaterialFailure;
		std::string m_NewMaterialFailureFor;
		bool m_NewMaterialFromSelection = false;
		MaterialDesc m_NewMaterialSeed;
		Entity m_NewMaterialAssignEntity;
		bool m_NewMaterialPendingOpen = false;
		bool m_NewMaterialPendingFromSelection = false;
		std::filesystem::path m_NewMaterialPendingDir;
		void OpenNewMaterialModal(Wui::WuiContext& ctx, bool fromSelection);
		bool m_NewShaderOpen = false;
		uint32_t m_NewShaderOpenedFrame = 0;
		std::string m_NewShaderName;
		std::vector<std::string> m_NewShaderFolders;
		int m_NewShaderFolderIndex = 0;
		int m_NewShaderTemplate = 0;
		std::string m_NewShaderFailure;
		std::string m_NewShaderFailureFor;
		bool m_NewShaderPendingOpen = false;
		std::filesystem::path m_NewShaderPendingDir;
		std::filesystem::path m_TreeMenuPath;
		glm::vec2 m_TreeMenuPos {};
		std::filesystem::path m_TreeRenameTarget;
		bool m_RootRowSeeded = false;
		Rhi::Handle<Rhi::Texture> m_DirIcon;
		Rhi::Handle<Rhi::Texture> m_FileIcon;
		uint64_t m_DirIconId = 0;
		uint64_t m_FileIconId = 0;
		uint32_t m_IconGeneration = ~0u;
		uint32_t m_TextureEpoch = ~0u;
		std::shared_ptr<Wui::WuiBox> m_Toolbar;
		std::shared_ptr<Wui::WuiBox> m_Breadcrumbs;
		std::shared_ptr<Wui::WuiTextField> m_SearchField;
		std::shared_ptr<Wui::WuiButton> m_MoreButton;
		bool m_ToolbarMenuOpen = false;
		glm::vec2 m_ToolbarMenuPos { 0, 0 };
		int m_NewMenuOwner = 0;
		std::string m_ActiveNewAssetCategory;
		bool m_NewCategoryPinned = false;
		bool m_NewRootPinned = false;
		glm::vec2 m_ClosedMenuAt {};
		bool m_WaitForMenuMotion = false;
		uint64_t m_NewInvocation = 0;
		glm::vec2 m_NewAssetPointer {};
		Wui::WuiRect m_NewAssetSubmenuRect {};
		std::chrono::steady_clock::time_point m_NewAssetSwitchAfter {};
		float m_NewAssetScrollY = 0.0f;
		float m_NewAssetSubmenuScrollY = 0.0f;
		std::string m_NewAssetScrolledCategory;
		int m_PendingNewShortcut = 0;
		bool m_PendingLuaWizard = false;
		struct AssetFactory;
		using AssetCreators = std::map<std::string, decltype(AssetTypeDesc::Create)>;
		std::shared_ptr<AssetCreators> m_AssetCreators = std::make_shared<AssetCreators>();
		std::vector<std::shared_ptr<Wui::WuiButton>> m_CrumbButtons;
		std::vector<std::filesystem::path> m_CrumbDests;
		std::vector<std::string> m_CrumbLabels;
		std::filesystem::path m_LastCrumbPath;
		std::filesystem::path m_StatePath;
		Wui::WuiContext* m_Ctx = nullptr;
	};
}
