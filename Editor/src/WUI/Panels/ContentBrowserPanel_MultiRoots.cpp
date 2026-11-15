#include "World/Audio/AudioSystem.h"
#include "WUI/Panels/BehaviorTreeEditorPanel.h"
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
		state.SizeCache = m_Model.SizeCache;
		state.SearchEdit = m_Model.SearchEdit;
		state.SearchResults = m_Model.SearchResults;
		state.Search = std::string(m_Model.Search);
		m_RootStatesReady[index] = true;
	}


void ContentBrowserPanel::ApplyRootState(BrowserRootScope scope){
		const int index = static_cast<int>(scope);
		RootState& state = m_RootStates[index];
		if (!m_RootStatesReady[index])
		{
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
		m_Model.DirTreeDirty = true;
		m_Model.TreeStamp = {};
		m_Model.LastTreeCheck = {};
		m_Model.ListingPath = state.ListingPath;
		m_Model.Listing = state.Listing;
		m_Model.ListingDirty = true;
		m_Model.ListingStamp = {};
		m_Model.LastListingCheck = {};
		m_Model.SizeCache = state.SizeCache;
		m_Model.SearchEdit = state.SearchEdit;
		std::snprintf(m_Model.Search, sizeof(m_Model.Search), "%s", state.Search.c_str());
		m_Model.SearchResults = state.SearchResults;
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
		m_NewMenuOwner = 0;
		m_TreeMenuPath.clear();
		ApplyRootState(scope);
		InvalidateContents();
		RefreshTree(true);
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
		m_Model.Current = path;
		m_Model.Selected.clear();
		m_Model.LastSelected.clear();
		Reveal(path);
		m_Model.ListingDirty = true;
		m_Model.ListingStamp = {};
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
				m_Host.OpenScriptEditor(path.generic_string());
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
		if (LowerExtension(path) == ".wlevel")
			m_Host.OpenScene(path);
		else if (LowerExtension(path) == ".wui")
		{
			const std::filesystem::path contentRoot = m_Model.Root;
			std::error_code ec;
			const std::filesystem::path relative = std::filesystem::relative(path, contentRoot, ec);
			const std::string logical = ec ? path.generic_string() : relative.generic_string();
			auto* shell = dynamic_cast<EditorShell*>(&m_Host);
			if (shell && shell->AiActivatePanel("ui_designer", nullptr))
			{
				UiDesignerPanel::RequestOpenPath(logical);
				if (m_Ctx)
					m_Ctx->RecordOp("browser", "open-ui-document", path.filename().generic_string(),
						logical);
			}
			else
			{
				NotifyAssetFailure(Wui::Tr("panel.content_browser.ui_designer_unavailable",
					"UI Designer is not available in this editor session."));
			}
		}
		else if (LowerExtension(path) == ".wsound")
		{
			const std::filesystem::path contentRoot = m_Model.Root;
			std::error_code ec;
			const std::filesystem::path relative = std::filesystem::relative(path, contentRoot, ec);
			const std::string logical = ec ? path.generic_string() : relative.generic_string();
			m_Host.OpenSoundEventEditor(logical);
			if (m_Ctx)
				m_Ctx->RecordOp("browser", "open-sound-event", path.filename().generic_string(), logical);
		}
		else if (LowerExtension(path) == ".waudio" || LowerExtension(path) == ".wav" || LowerExtension(path) == ".ogg" || LowerExtension(path) == ".mp3")
		{
			Audio::AudioSystem::Get().PostEvent2D(path.generic_string(), 1.0f, 1.0f, false);
			if (m_Ctx)
				m_Ctx->RecordOp("browser", "play-audio-preview", path.filename().generic_string(), path.generic_string());
		}
		else if (LowerExtension(path) == ".wtex")
		{
			OpenTextureSettingsFor(path, false);
		}
		else if (IsTextureSourcePath(path))
		{
			std::string logical;
			if (!LogicalPathFor(path, &logical))
			{
				NotifyAssetFailure(Wui::Tr("panel.content_browser.texture.outside_root",
					"Texture settings need an asset inside the content root."));
			}
			else
			{
				std::string assetLogical;
				bool created = false;
				std::string error;
				if (!Editor::EnsureTextureAssetForSource(m_Model.Root, logical, &assetLogical, &created,
						error))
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
					}
					OpenTextureSettingsFor(m_Model.Root / assetLogical, false);
				}
			}
		}
		else if (path.extension() == ".wmat")
		{
			const std::filesystem::path contentRoot = m_Model.Root;
			std::error_code ec;
			const std::filesystem::path relative = std::filesystem::relative(path, contentRoot, ec);
			m_Host.OpenMaterialEditor(ec ? path.generic_string() : relative.generic_string());
		}
		else if (LowerExtension(path) == ".slang")
		{
			const std::filesystem::path contentRoot = m_Model.Root;
			std::error_code ec;
			const std::filesystem::path relative = std::filesystem::relative(path, contentRoot, ec);
			m_Host.OpenMaterialEditor(ec ? path.generic_string() : relative.generic_string());
		}
		else if (path.extension() == ".lua" || path.extension() == ".luau")
		{
			const std::filesystem::path contentRoot = m_Model.Root;
			std::error_code ec;
			const std::filesystem::path relative = std::filesystem::relative(path, contentRoot, ec);
			m_Host.OpenScriptEditor(ec ? path.generic_string() : relative.generic_string());
		}
		else if (path.extension() == ".wmodel" || path.extension() == ".wskeleton" || path.extension() == ".wclip" || LowerExtension(path) == ".wskeleton" || LowerExtension(path) == ".wclip")
		{
			const std::filesystem::path contentRoot = m_Model.Root;
			std::error_code ec;
			const std::filesystem::path relative = std::filesystem::relative(path, contentRoot, ec);
			const std::string logical = ec ? path.generic_string() : relative.generic_string();
			m_Host.OpenModelPreview(logical);
			WLD_CORE_INFO("[model] preview opened: {0}", logical);
		}
		else if (path.extension() == ".wprefab")
		{
			const std::filesystem::path contentRoot = m_Model.Root;
			std::error_code ec;
			const std::filesystem::path relative = std::filesystem::relative(path, contentRoot, ec);
			const std::string logical = ec ? path.generic_string() : relative.generic_string();
			m_Host.OpenPrefabWindow(logical);
			WLD_CORE_INFO("[prefab] asset window opened: {0}", logical);
		}
		else if (path.extension() == ".watlas")
		{
			const std::filesystem::path contentRoot = m_Model.Root;
			std::error_code ec;
			const std::filesystem::path relative = std::filesystem::relative(path, contentRoot, ec);
			const std::string logical = ec ? path.generic_string() : relative.generic_string();
			m_Host.OpenAtlasEditor(logical);
			WLD_CORE_INFO("[atlas] editor opened: {0}", logical);
		}
		else if (path.extension() == ".wanim")
		{
			const std::filesystem::path contentRoot = m_Model.Root;
			std::error_code ec;
			const std::filesystem::path relative = std::filesystem::relative(path, contentRoot, ec);
			const std::string logical = ec ? path.generic_string() : relative.generic_string();
			m_Host.OpenAnimationEditor(logical);
			WLD_CORE_INFO("[anim] editor opened: {0}", logical);
		}
		else if (path.extension() == ".wtilemap")
		{
			const std::filesystem::path contentRoot = m_Model.Root;
			std::error_code ec;
			const std::filesystem::path relative = std::filesystem::relative(path, contentRoot, ec);
			const std::string logical = ec ? path.generic_string() : relative.generic_string();
			m_Host.OpenTilemapEditor(logical);
			WLD_CORE_INFO("[tilemap] editor opened: {0}", logical);
		}
		else if (LowerExtension(path) == ".wruletile")
		{
			const std::filesystem::path contentRoot = m_Model.Root;
			std::error_code ec;
			const std::filesystem::path relative = std::filesystem::relative(path, contentRoot, ec);
			const std::string logical = ec ? path.generic_string() : relative.generic_string();
			m_Host.OpenRuleTileEditor(logical);
			WLD_CORE_INFO("[ruletile] editor opened: {0}", logical);
		}
		else if (LowerExtension(path) == ".wphysmat")
		{
			const std::filesystem::path contentRoot = m_Model.Root;
			std::error_code ec;
			const std::filesystem::path relative = std::filesystem::relative(path, contentRoot, ec);
			const std::string logical = ec ? path.generic_string() : relative.generic_string();
			m_Host.OpenPhysicsMaterialEditor(logical);
			WLD_CORE_INFO("[physmat] editor opened: {0}", logical);
		}
		else if (LowerExtension(path) == ".wanimgraph")
		{
			const std::filesystem::path contentRoot = m_Model.Root;
			std::error_code ec;
			const std::filesystem::path relative = std::filesystem::relative(path, contentRoot, ec);
			std::string logical = ec ? path.generic_string() : relative.generic_string();
			if (m_Model.Scope == BrowserRootScope::EngineContent && logical.rfind("engine/", 0) != 0)
				logical = "engine/" + logical;
			auto* shell = dynamic_cast<EditorShell*>(&m_Host);
			if (shell != nullptr)
			{
				shell->OpenAnimGraph(logical);
				if (m_Ctx)
					m_Ctx->RecordOp("browser", "open-anim-graph", path.filename().generic_string(), logical);
			}
			else
			{
				NotifyAssetFailure(Wui::Tr("panel.content_browser.animgraph_unavailable",
					"Animation Graph is not available in this editor session."));
			}
		}
		else if (LowerExtension(path) == ".wcurve")
		{
			const std::filesystem::path contentRoot = m_Model.Root;
			std::error_code ec;
			const std::filesystem::path relative = std::filesystem::relative(path, contentRoot, ec);
			const std::string logical = ec ? path.generic_string() : relative.generic_string();
			m_Host.OpenCurveEditor(logical);
			WLD_CORE_INFO("[curve] editor opened: {0}", logical);
		}
		else if (LowerExtension(path) == ".wpcggraph" || LowerExtension(path) == ".wpcg")
		{
			const std::filesystem::path contentRoot = m_Model.Root;
			std::error_code ec;
			const std::filesystem::path relative = std::filesystem::relative(path, contentRoot, ec);
			const std::string logical = ec ? path.generic_string() : relative.generic_string();
			m_Host.OpenPcgEditor(logical);
			WLD_CORE_INFO("[pcg] editor opened: {0}", logical);
		}
		else if (LowerExtension(path) == ".wbt" || LowerExtension(path) == ".wbehaviortree"
			|| LowerExtension(path) == ".wbb" || LowerExtension(path) == ".wblackboard"
			|| LowerExtension(path) == ".weqs" || LowerExtension(path) == ".weqsquery")
		{
			const std::filesystem::path contentRoot = m_Model.Root;
			std::error_code ec;
			const std::filesystem::path relative = std::filesystem::relative(path, contentRoot, ec);
			std::string logical = ec ? path.generic_string() : relative.generic_string();
			if (m_Model.Scope == BrowserRootScope::EngineContent && logical.rfind("engine/", 0) != 0)
				logical = "engine/" + logical;
			BehaviorTreeEditorPanel::RequestOpenPath(logical);
			m_Host.ActivatePanel("behaviortree");
			if (m_Ctx)
				m_Ctx->RecordOp("browser", "open-behavior-tree", path.filename().generic_string(), logical);
			WLD_CORE_INFO("[behaviortree] editor opened: {0}", logical);
		}
		else if (LowerExtension(path) == ".wvfx" || LowerExtension(path) == ".wparticle")
		{
			const std::filesystem::path contentRoot = m_Model.Root;
			std::error_code ec;
			const std::filesystem::path relative = std::filesystem::relative(path, contentRoot, ec);
			const std::string logical = ec ? path.generic_string() : relative.generic_string();
			m_Host.OpenParticleEditor(logical);
			WLD_CORE_INFO("[vfx] particle editor opened: {0}", logical);
		}
		else if (path.extension() == ".gltf" || path.extension() == ".glb")
		{
			std::string message;
			std::string logicalModel;
			std::error_code destError;
			const std::filesystem::path destRelative =
				std::filesystem::relative(m_Model.Current, m_Model.Root, destError);
			const std::string destination = destError ? std::string() : destRelative.generic_string();
			if (!m_Host.ImportModelFileTo(path.string(), destination, &message, &logicalModel))
				WLD_CORE_WARN("[model] import '{0}' failed: {1}", path.string(), message);
			else
			{
				WLD_CORE_INFO("[model] {0}", message);
				InvalidateContents();
				if (m_Model.Search[0])
					UpdateSearch();
				if (!logicalModel.empty())
				{
					SelectCreated(m_Model.Root / logicalModel, "import-model");
					m_Host.OpenModelPreview(logicalModel);
				}
			}
		}
		else
		{
			const std::string cmd = "start \"\" \"" + std::filesystem::absolute(path).string() + "\"";
			system(cmd.c_str());
		}
	}


void ContentBrowserPanel::PasteInto(const std::filesystem::path& destination){
		for (const auto& path : m_Model.Clipboard)
		{
			if (!std::filesystem::exists(path))
				continue;
			std::filesystem::path destPath = destination / path.filename();
			if (m_Model.ClipboardCut)
			{
				if (path != destPath)
				{
					std::filesystem::rename(path, destPath);
					if (m_Ctx) m_Ctx->RecordOp("browser", "move", path.filename().string(), "-> " + destination.string());
				}
			}
			else
			{
				std::string stem = path.stem().string();
				std::string ext = path.extension().string();
				int counter = 1;
				while (std::filesystem::exists(destPath))
					destPath = destination / (stem + "-Copy(" + std::to_string(counter++) + ")" + ext);
				std::filesystem::copy(path, destPath, std::filesystem::copy_options::recursive);
				if (m_Ctx) m_Ctx->RecordOp("browser", "copy", path.filename().string(), "-> " + destPath.string());
			}
		}
		if (m_Model.ClipboardCut)
		{
			m_Model.Clipboard.clear();
			m_Model.ClipboardCut = false;
		}
		InvalidateContents();
		SaveState();
		if (m_Model.Search[0])
			UpdateSearch();
	}


void ContentBrowserPanel::DeleteSelection(){
		const std::vector<std::filesystem::path> targets(m_Model.Selected.begin(), m_Model.Selected.end());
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
		std::filesystem::path newPath = parentDir / "New Folder";
		int counter = 1;
		while (std::filesystem::exists(newPath))
			newPath = parentDir / ("New Folder (" + std::to_string(counter++) + ")");
		try
		{
			std::filesystem::create_directory(newPath);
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

