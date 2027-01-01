#include "ContentBrowserPanel_Internal.h"
#include "World/WUI/WuiLayoutStore.h"
#include <cmath>
#include <limits>
#include <cstdlib>
#include <unordered_set>

namespace World
{

using namespace ContentBrowserPanelDetail;

namespace ContentBrowserPanelDetail
{

Wui::WuiColor MixColor(const Wui::WuiColor& from, const Wui::WuiColor& to, float amount){
			return { from.R + (to.R - from.R) * amount, from.G + (to.G - from.G) * amount,
				from.B + (to.B - from.B) * amount, from.A + (to.A - from.A) * amount };
		}


std::string LowerAscii(std::string text){
			for (char& character : text)
				character = static_cast<char>(std::tolower(static_cast<unsigned char>(character)));
			return text;
		}


std::string EllipsizeToWidth(const Wui::WuiContext& ctx, std::string_view text, float maxWidth, float fontSize){
			if (maxWidth <= 0.0f || text.empty())
				return std::string(text);
			if (ctx.MeasureTextWidth(text, fontSize) <= maxWidth)
				return std::string(text);
			std::string out;
			size_t index = 0;
			bool any = false;
			while (index < text.size())
			{
				const size_t begin = index;
				size_t length = 1;
				const unsigned char lead = static_cast<unsigned char>(text[index]);
				if ((lead & 0xE0) == 0xC0) length = 2;
				else if ((lead & 0xF0) == 0xE0) length = 3;
				else if ((lead & 0xF8) == 0xF0) length = 4;
				length = std::min(length, text.size() - index);
				index += length;
				std::string candidate = out;
				candidate.append(text.substr(begin, length));
				if (ctx.MeasureTextWidth(candidate, fontSize) + 12.0f > maxWidth)
					break;
				any = true;
				out = std::move(candidate);
			}
			if (!any)
				return std::string();
			out += "…";
			return out;
		}


std::filesystem::path MakeUniqueAssetPath(const std::filesystem::path& dir, const std::string& base, const std::string& extension){
			std::filesystem::path candidate = dir / (base + extension);
			int counter = 1;
			std::error_code existsError;
			while (std::filesystem::exists(candidate, existsError))
				candidate = dir / (base + " (" + std::to_string(counter++) + ")" + extension);
			return candidate;
		}


std::string SanitizeAssetName(const std::string& raw){
			const auto notSpace = [](unsigned char character) { return std::isspace(character) == 0; };
			std::string name = raw;
			name.erase(name.begin(), std::find_if(name.begin(), name.end(), notSpace));
			name.erase(std::find_if(name.rbegin(), name.rend(), notSpace).base(), name.end());
			for (char& character : name)
				if (character == '\\' || character == '/' || character == ':' || character == '*'
					|| character == '?' || character == '"' || character == '<' || character == '>'
					|| character == '|')
					character = '_';
			return name;
		}


std::string AssetBaseName(const std::string& raw){
			std::string name = SanitizeAssetName(raw);
			constexpr size_t kSuffixLength = 5;   // ".wmat"
			if (name.size() > kSuffixLength)
			{
				std::string tail = name.substr(name.size() - kSuffixLength);
				std::transform(tail.begin(), tail.end(), tail.begin(),
					[](unsigned char character) { return static_cast<char>(std::tolower(character)); });
				if (tail == ".wmat")
					name = name.substr(0, name.size() - kSuffixLength);
			}
			return name;
		}

std::string ShaderBaseName(const std::string& raw){
			std::string name = SanitizeAssetName(raw);
			for (const std::string suffix : { std::string(".slang") })
			{
				if (name.size() <= suffix.size())
					continue;
				std::string tail = name.substr(name.size() - suffix.size());
				std::transform(tail.begin(), tail.end(), tail.begin(),
					[](unsigned char character) { return static_cast<char>(std::tolower(character)); });
				if (tail == suffix)
				{
					name = name.substr(0, name.size() - suffix.size());
					break;
				}
			}
			return name;
		}


std::pair<std::string, std::string> WrapTwoLines(const Wui::WuiContext& ctx, const std::string& text, float width, float fontSize){
			if (text.empty() || ctx.MeasureTextWidth(text, fontSize) <= width)
				return { text, std::string() };
			size_t spaceCut = std::string::npos;
			size_t boundaryCut = std::string::npos;
			for (size_t index = 1; index <= text.size(); ++index)
			{
				if (index < text.size() && (static_cast<unsigned char>(text[index]) & 0xC0) == 0x80)
					continue;
				if (ctx.MeasureTextWidth(text.substr(0, index), fontSize) > width)
					break;
				boundaryCut = index;
				if (index < text.size() && text[index] == ' ')
					spaceCut = index;
			}
			if (spaceCut != std::string::npos)
				return { text.substr(0, spaceCut), EllipsizeToWidth(ctx, text.substr(spaceCut + 1), width, fontSize) };
			if (boundaryCut == std::string::npos || boundaryCut >= text.size())
				return { EllipsizeToWidth(ctx, text, width, fontSize), std::string() };
			return { text.substr(0, boundaryCut), EllipsizeToWidth(ctx, text.substr(boundaryCut), width, fontSize) };
		}


bool ModalActionButton(Wui::WuiContext& ctx, Wui::WuiId id, const Wui::WuiRect& rect, const std::string& label, const std::string& tooltip, bool enabled, bool primary, const Wui::WuiTheme& theme){
			const bool hovered = ctx.IsHovered(rect);
			const Wui::WuiColor fill = !enabled ? theme.PanelBg
				: (primary ? theme.Accent : (hovered ? theme.ButtonHover : theme.ButtonBg));
			Wui::PanelBackground(ctx, rect, fill, 3.0f);
			Wui::HighlightOutline(ctx, rect,
				enabled ? (hovered ? theme.Accent : theme.Border) : theme.Border, 3.0f, 1.0f);
			const Wui::WuiColor textColor = !enabled ? theme.TextDisabled
				: (primary ? theme.WindowBg : theme.Text);
			Wui::Label(ctx, { rect.X + 9.0f, rect.Y + (rect.H - 15.0f) * 0.5f }, label, textColor, 15.0f);
			Wui::WuiAccessNode node;
			node.Id = id;
			node.Window = Wui::WuiAccessibility::Get().CurrentWindow();
			node.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
			node.Kind = "button";
			node.Label = label;
			node.Value = tooltip;
			node.Tooltip = tooltip;
			node.Rect = rect;
			node.Enabled = enabled;
			node.Interactive = true;
			node.Visible = true;
			Wui::WuiAccessibility::Get().Register(node);
			Wui::DrawFocusRing(ctx, rect, id, theme);
			ctx.RegisterFocusable(id, rect);
			if (hovered)
			{
				if (enabled)
					ctx.SetCursor(Wui::WuiCursor::Hand);
				if (!tooltip.empty())
					ctx.SetTooltip(tooltip);
			}
			return ctx.RouteActionTarget(id, rect, "button", enabled).Activated;
		}

}

std::string ContentBrowserPanel::ControlKey(const std::string& key) const
{
	// Keep the original panel's recorded actions and accessibility IDs valid.
	return m_InstanceId == "content_browser" ? key : m_InstanceId + "." + key;
}

Wui::WuiId ContentBrowserPanel::ControlId(const char* key) const
{
	return m_InstanceId == "content_browser" ? Wui::HashId(key) : Wui::HashId(ControlKey(key).c_str());
}

std::function<void()> ContentBrowserPanel::BindCommand(std::function<void()> command) const
{
	// The router can still own a click when another command closes this tab.
	return [alive = std::weak_ptr<AssetCreators>(m_AssetCreators), command = std::move(command)] {
		if (!alive.expired()) command();
	};
}

void ContentBrowserPanel::QueueCommand(Wui::WuiContext& ctx, std::function<void()> command) const
{
	ctx.QueueCommand(BindCommand([this, &ctx, mount = ctx.Mount(), command = std::move(command)] {
		if (m_Ctx != &ctx || ctx.Mount() != mount) return;
		// EndFrame runs outside the panel input scope, after the shell has
		// restored its parent ID. Preserve the browser that initiated the open.
		struct AssetOrigin
		{
			EditorShell* Shell;
			~AssetOrigin() { if (Shell) Shell->SetWorkspaceAssetOrigin({}); }
		} origin { dynamic_cast<EditorShell*>(&m_Host) };
		if (origin.Shell) origin.Shell->SetWorkspaceAssetOrigin(Id());
		command();
	}));
}

ContentBrowserPanel::ContentBrowserPanel(PanelHost& host, std::string instanceId)
	: m_Host(host), m_InstanceId(std::move(instanceId))
{
		const char* isolated = std::getenv("WLD_WUI_LAYOUT_PATH");
		m_StatePath = Wui::WuiLayoutStore::PathsFor(WLD_LOCAL_DIR, Paths::ProjectDir(),
			isolated && *isolated ? std::filesystem::u8path(isolated) : std::filesystem::path {}).Browser;
		if (m_InstanceId != "content_browser")
		{
			// Never interpolate unchecked layout data into a path.
			constexpr std::string_view prefix = "content_browser#";
			if (m_InstanceId.compare(0, prefix.size(), prefix) == 0 && m_InstanceId.size() > prefix.size()
				&& m_InstanceId.find_first_not_of("0123456789", prefix.size()) == std::string::npos)
				m_StatePath.replace_filename("browser-" + m_InstanceId.substr(prefix.size()) + ".json");
			else
			{
				WLD_CORE_WARN("Ignoring invalid content browser state ID: {0}", m_InstanceId);
				m_StatePath.clear();
			}
		}
		m_Model.ContentRoot = World::Paths::AssetRoot();
		m_Model.SourceRoot = ProjectSourceRoot();
		m_Model.PluginsRoot = ProjectPluginsRoot();
		m_Model.EngineContentRoot = World::Paths::EngineContentRoot();
		m_Model.Scope = BrowserRootScope::Content;
		m_Model.Root = m_Model.ContentRoot;
		m_Model.Current = m_Model.Root;
		LoadState();
		RegisterDefaultAssetTypes();
	}


ContentBrowserPanel::~ContentBrowserPanel(){
		if (m_AsyncTreeFuture.valid())
			m_AsyncTreeFuture.wait();
		if (m_AsyncRecursiveFuture.valid())
			m_AsyncRecursiveFuture.wait();
		if (m_AsyncBadgeFuture.valid())
			m_AsyncBadgeFuture.wait();
		UnregisterDefaultAssetTypes();
		FlushSaveState();
	}


void ContentBrowserPanel::UpdateSearch(){
		m_Model.SearchResults.clear();
		const std::string query = LowerAscii(m_Model.Search);
		std::error_code searchError;
		for (const auto& entry : std::filesystem::recursive_directory_iterator(m_Model.Current, std::filesystem::directory_options::skip_permission_denied, searchError))
		{
			if (searchError)
				break;
			if (IsHiddenContentArtifact(entry.path()))
				continue;
			const std::string name = LowerAscii(entry.path().filename().u8string());
			if (name.find(query) != std::string::npos)
				m_Model.SearchResults.push_back(entry.path());
		}
		++m_Model.ListingRevision;
		m_Model.SlicesDirty = true;
	}


void ContentBrowserPanel::RefreshTree(bool force){
		const auto now = std::chrono::steady_clock::now();
		if (!force && !m_Model.DirTreeDirty && std::chrono::duration<double>(now - m_Model.LastTreeCheck).count() < 0.5)
			return;
		m_Model.LastTreeCheck = now;
		if (m_AsyncTreeRunning)
			return;

		std::error_code stampError;
		const auto stamp = std::filesystem::last_write_time(m_Model.Root, stampError);
		if (!force && !m_Model.DirTreeDirty && !m_Model.DirTree.empty()
			&& !stampError && stamp == m_Model.TreeStamp)
			return;

		const std::filesystem::path targetRoot = m_Model.Root;
		if (targetRoot.empty())
			return;
		m_AsyncTreeTargetRoot = targetRoot;
		m_AsyncTreeRunning = true;
		m_AsyncTreeFuture = std::async(std::launch::async,
			[targetRoot, stamp]() -> AsyncTreeScanResult
			{
				AsyncTreeScanResult res;
				res.Root = targetRoot;
				res.Stamp = stamp;
				std::unordered_set<std::string> parentDirs;
				std::error_code scanError;
				std::filesystem::recursive_directory_iterator scanIt(
					targetRoot, std::filesystem::directory_options::skip_permission_denied, scanError);
				const std::filesystem::recursive_directory_iterator scanEnd;
				for (; scanIt != scanEnd; scanIt.increment(scanError))
				{
					if (scanError)
						break;
					const auto& entry = *scanIt;
					std::error_code dirError;
					if (!entry.is_directory(dirError))
						continue;
					BrowserDirNode node;
					node.Path = entry.path();
					node.Depth = scanIt.depth() + 1;
					node.HasChildren = false;
					parentDirs.insert(node.Path.parent_path().generic_string());
					res.Nodes.push_back(std::move(node));
				}
				for (BrowserDirNode& node : res.Nodes)
					node.HasChildren = parentDirs.count(node.Path.generic_string()) != 0;
				std::sort(res.Nodes.begin(), res.Nodes.end(),
					[](const BrowserDirNode& a, const BrowserDirNode& b) { return a.Path < b.Path; });
				BrowserDirNode rootNode;
				rootNode.Path = targetRoot;
				rootNode.Depth = 0;
				rootNode.HasChildren = !res.Nodes.empty();
				res.Nodes.insert(res.Nodes.begin(), std::move(rootNode));
				return res;
			});
	}


void ContentBrowserPanel::RefreshListing(){
		const auto now = std::chrono::steady_clock::now();
		if (!m_Model.ListingDirty && m_Model.ListingPath == m_Model.Current && std::chrono::duration<double>(now - m_Model.LastListingCheck).count() < 0.5)
			return;
		m_Model.LastListingCheck = now;

		std::error_code stampError;
		const auto stamp = std::filesystem::last_write_time(m_Model.Current, stampError);
		if (!m_Model.ListingDirty && m_Model.ListingPath == m_Model.Current && !stampError && stamp == m_Model.ListingStamp)
			return;

		m_Model.Listing.clear();
		std::error_code listError;
		for (const auto& entry : std::filesystem::directory_iterator(m_Model.Current, std::filesystem::directory_options::skip_permission_denied, listError))
		{
			if (listError)
				break;
			if (IsHiddenContentArtifact(entry.path()))
				continue;
			m_Model.Listing.push_back(entry.path());
		}
		std::sort(m_Model.Listing.begin(), m_Model.Listing.end());
		m_Model.ListingPath = m_Model.Current;
		m_Model.ListingStamp = stamp;
		m_Model.ListingDirty = false;
		++m_Model.ListingRevision;
		m_Model.SlicesDirty = true;
	}

void ContentBrowserPanel::RefreshRecursiveListing(){
		const auto now = std::chrono::steady_clock::now();
		if (!m_Model.RecursiveListingDirty && m_Model.RecursiveListingPath == m_Model.Current && std::chrono::duration<double>(now - m_Model.LastRecursiveListingCheck).count() < 0.5) return;
		m_Model.LastRecursiveListingCheck = now;
		if (m_AsyncRecursiveRunning)
			return;
		std::error_code stampError;
		const auto stamp = std::filesystem::last_write_time(m_Model.Current, stampError);
		if (!m_Model.RecursiveListingDirty && m_Model.RecursiveListingPath == m_Model.Current && !stampError && stamp == m_Model.RecursiveListingStamp) return;
		const std::filesystem::path targetDir = m_Model.Current;
		if (targetDir.empty())
			return;
		m_AsyncRecursiveTargetDir = targetDir;
		m_AsyncRecursiveRunning = true;
		m_AsyncRecursiveFuture = std::async(std::launch::async,
			[targetDir, stamp]() -> AsyncRecursiveScanResult
			{
				AsyncRecursiveScanResult res;
				res.Dir = targetDir;
				res.Stamp = stamp;
				std::error_code listError;
				for (const auto& entry : std::filesystem::recursive_directory_iterator(
					targetDir, std::filesystem::directory_options::skip_permission_denied, listError))
				{
					if (listError) break;
					if (IsHiddenContentArtifact(entry.path())) continue;
					res.Entries.push_back(entry.path());
				}
				std::sort(res.Entries.begin(), res.Entries.end());
				return res;
			});
	}

void ContentBrowserPanel::EnsureItemPassesFilters(const std::filesystem::path& path){
		std::error_code ec;
		if (std::filesystem::is_directory(path, ec)) return;
		const EditorAssetKind kind = DescribeAssetType(path, false).Kind;
		if (!MatchesAssetTypeMask(kind, m_Model.TypeFilterMask)) m_Model.TypeFilterMask = 0u;
		if (m_Model.LodFilter != BrowserLodFilter::All){
			const bool isLod = AssetThumbnailCache::IsLodAssetPath(path.filename().generic_string());
			if ((m_Model.LodFilter == BrowserLodFilter::HideLod && isLod) || (m_Model.LodFilter == BrowserLodFilter::OnlyLod && !isLod)) m_Model.LodFilter = BrowserLodFilter::All;
		}
	}


uintmax_t ContentBrowserPanel::FileSize(const std::filesystem::path& path){
		std::error_code stampError;
		const auto stamp = std::filesystem::last_write_time(path, stampError);
		const auto cached = m_Model.SizeCache.find(path);
		if (!stampError && cached != m_Model.SizeCache.end() && cached->second.first == stamp)
			return cached->second.second;
		std::error_code sizeError;
		const uintmax_t size = std::filesystem::file_size(path, sizeError);
		const uintmax_t result = sizeError ? 0 : size;
		m_Model.SizeCache[path] = { stamp, result };
		return result;
	}


void ContentBrowserPanel::InvalidateContents(){
		m_Model.DirTreeDirty = true;
		m_Model.ListingDirty = true;
		m_Model.RecursiveListingDirty = true;
		m_Model.TreeStamp = {};
		m_Model.ListingStamp = {};
		m_Model.RecursiveListingStamp = {};
		++m_Model.ListingRevision;
		m_Model.SlicesDirty = true;
	}


void ContentBrowserPanel::SaveState(){
		m_StateDirty = true;
		m_StateDirtyAt = std::chrono::steady_clock::now();
	}


void ContentBrowserPanel::FlushSaveState(){
		m_StateDirty = false;
		// A background command host must not replace the artist's persisted
		// folder, expansion and scroll positions when the service exits.
		const auto* isolated = std::getenv("WLD_WUI_LAYOUT_PATH");
		if (m_StatePath.empty() || (std::getenv("WLD_HEADLESS") && !(isolated && *isolated)))
			return;
		{
			std::error_code rootError;
			if (m_Model.Root.empty() || !std::filesystem::is_directory(m_Model.Root, rootError))
				return;
		}
		try
		{
			CaptureRootState(m_Model.Scope);
			const auto writeBucket = [this](BrowserRootScope scope)
			{
				const RootState& state = m_RootStates[static_cast<int>(scope)];
				const std::filesystem::path root = RootPathFor(scope);
				Wui::JsonValue node;
				node.type = Wui::JsonValue::Type::Object;
				node.Object.push_back({ "current",
					Wui::JsonValue::MakeString(state.Current.lexically_relative(root).generic_u8string()) });
				node.Object.push_back({ "search", Wui::JsonValue::MakeString(state.Search) });
				node.Object.push_back({ "treeScroll", Wui::JsonValue::MakeNumber(state.TreeScroll) });
				node.Object.push_back({ "contentScroll", Wui::JsonValue::MakeNumber(state.ContentScroll) });
				Wui::JsonValue open;
				open.type = Wui::JsonValue::Type::Array;
				for (const auto& path : state.TreeOpen)
					open.Array.push_back(Wui::JsonValue::MakeString(path.lexically_relative(root).generic_u8string()));
				node.Object.push_back({ "treeOpen", std::move(open) });
				return node;
			};
			Wui::JsonValue root;
			root.type = Wui::JsonValue::Type::Object;
			root.Object.push_back({ "version", Wui::JsonValue::MakeNumber(4) });
			root.Object.push_back({ "listMode", Wui::JsonValue::MakeBool(m_Model.ListMode) });
			root.Object.push_back({ "favoritesExpanded", Wui::JsonValue::MakeBool(m_Favorites.Expanded) });
			root.Object.push_back({ "favoritesFlat", Wui::JsonValue::MakeBool(m_Favorites.Flat) });
			root.Object.push_back({ "scope", Wui::JsonValue::MakeString(ScopeKey(m_Model.Scope)) });
			root.Object.push_back({ "typeFilterMask", Wui::JsonValue::MakeNumber(static_cast<double>(m_Model.TypeFilterMask)) });
			root.Object.push_back({ "lodFilter", Wui::JsonValue::MakeNumber(static_cast<double>(static_cast<uint8_t>(m_Model.LodFilter))) });
			Wui::JsonValue roots;
			roots.type = Wui::JsonValue::Type::Object;
			roots.Object.push_back({ "content", writeBucket(BrowserRootScope::Content) });
			if (m_RootStatesReady[static_cast<int>(BrowserRootScope::ProjectSources)])
				roots.Object.push_back({ "projectSources", writeBucket(BrowserRootScope::ProjectSources) });
			if (m_RootStatesReady[static_cast<int>(BrowserRootScope::ProjectPlugins)])
				roots.Object.push_back({ "projectPlugins", writeBucket(BrowserRootScope::ProjectPlugins) });
			if (m_RootStatesReady[static_cast<int>(BrowserRootScope::EngineContent)])
				roots.Object.push_back({ "engineContent", writeBucket(BrowserRootScope::EngineContent) });
			root.Object.push_back({ "roots", std::move(roots) });
			std::string error;
			if (!Wui::WuiLayoutStore::SaveJson(m_StatePath, root.Dump(), &error))
				WLD_CORE_WARN("Failed to save content browser state: {0}", error);
		}
		catch (const std::exception& error)
		{
			WLD_CORE_WARN("Failed to save content browser state: {0}", error.what());
		}
	}


void ContentBrowserPanel::LoadState(){
		try
		{
			if (!std::filesystem::exists(m_StatePath)) return;
			std::ifstream stream(m_StatePath, std::ios::binary);
			if (!stream) throw std::runtime_error("Cannot open browser state");
			std::string text((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
			std::string error;
			const auto parsed = Wui::JsonValue::Parse(text, &error);
			if (!parsed || stream.bad() || parsed->type != Wui::JsonValue::Type::Object)
				throw std::runtime_error("Invalid browser state: " + error);
			if (const auto* value = parsed->Find("favoritesExpanded"))
				m_Favorites.Expanded = value->AsBool(false);
			if (const auto* value = parsed->Find("favoritesFlat"))
				m_Favorites.Flat = value->AsBool(false);
			if (const Wui::JsonValue* value = parsed->Find("listMode"))
				m_Model.ListMode = value->AsBool(false);
			if (const Wui::JsonValue* value = parsed->Find("typeFilterMask"))
			{
				const auto mask = value->AsNumber(0);
				if (mask >= 0 && mask <= std::numeric_limits<uint32_t>::max() && std::floor(mask) == mask)
					m_Model.TypeFilterMask = static_cast<uint32_t>(mask);
			}
			if (const auto* value = parsed->Find("lodFilter"))
			{
				const auto lod = value->AsNumber(0);
				if (lod >= 0 && lod <= 2 && std::floor(lod) == lod)
					m_Model.LodFilter = static_cast<BrowserLodFilter>(static_cast<int>(lod));
			}
			const auto readBucket = [this](const Wui::JsonValue& object, BrowserRootScope scope)
			{
				const int index = static_cast<int>(scope);
				RootState& state = m_RootStates[index];
				const std::filesystem::path root = RootPathFor(scope);
				const auto restoredDirectory = [&root](const std::string& relative) -> std::filesystem::path
				{
					if (root.empty() || relative.empty()) return {};
					const auto suffix = std::filesystem::u8path(relative);
					if (suffix.has_root_path()) return {};
					const auto target = (root / suffix).lexically_normal();
					std::error_code ec;
					if (!std::filesystem::is_directory(target, ec)) return {};
					const auto inside = std::filesystem::relative(target, root, ec);
					if (ec || inside.empty() || *inside.begin() == "..") return {};
					return inside == "." ? root : target;
				};
				if (const auto* value = object.Find("current"))
					state.Current = restoredDirectory(value->AsString());
				if (const auto* value = object.Find("search"))
				{
					const auto search = value->AsString();
					if (search.size() < sizeof(m_Model.Search)) state.SearchEdit = state.Search = search;
				}
				const auto scroll = [](const Wui::JsonValue* value)
				{
					const auto offset = value ? value->AsNumber(0) : 0;
					return std::isfinite(offset) ? static_cast<float>(std::clamp(offset, 0.0, 1.0e8)) : 0.0f;
				};
				state.TreeScroll = scroll(object.Find("treeScroll"));
				state.ContentScroll = scroll(object.Find("contentScroll"));
				state.TreeOpen.clear();
				if (const auto* value = object.Find("treeOpen"))
					for (const auto& item : value->Array)
						if (auto target = restoredDirectory(item.AsString()); !target.empty())
							state.TreeOpen.insert(std::move(target));
				m_RootStatesReady[index] = true;
			};
			const Wui::JsonValue* roots = parsed->Find("roots");
			if (roots)
			{
				if (const Wui::JsonValue* content = roots->Find("content"))
					readBucket(*content, BrowserRootScope::Content);
				if (const Wui::JsonValue* sources = roots->Find("projectSources"))
					readBucket(*sources, BrowserRootScope::ProjectSources);
				if (const Wui::JsonValue* plugins = roots->Find("projectPlugins"))
					readBucket(*plugins, BrowserRootScope::ProjectPlugins);
				if (const Wui::JsonValue* engine = roots->Find("engineContent"))
					readBucket(*engine, BrowserRootScope::EngineContent);
			}
			else
			{
				readBucket(*parsed, BrowserRootScope::Content);
			}
			m_Model.ContentRoot = World::Paths::AssetRoot();
			m_Model.SourceRoot = ProjectSourceRoot();
			m_Model.PluginsRoot = ProjectPluginsRoot();
			m_Model.EngineContentRoot = World::Paths::EngineContentRoot();
			if (const auto* value = parsed->Find("scope"))
				for (auto scope : { BrowserRootScope::ProjectSources, BrowserRootScope::ProjectPlugins, BrowserRootScope::EngineContent })
				{
					std::error_code ec;
					if (value->AsString() == ScopeKey(scope) && m_RootStatesReady[static_cast<int>(scope)] &&
						std::filesystem::is_directory(RootPathFor(scope), ec))
						m_Model.Scope = scope;
				}
			m_Model.Root = RootPathFor(m_Model.Scope);
			ApplyRootState(m_Model.Scope);
			if (m_Model.Search[0]) UpdateSearch();
		}
		catch (const std::exception& error)
		{
			WLD_CORE_WARN("Failed to load content browser state: {0}", error.what());
			m_StatePath.clear(); // Preserve an unreadable original for recovery.
		}
	}

}
