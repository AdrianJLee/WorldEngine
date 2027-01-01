#include "WUI/Panels/PCGEditorPanel.h"
#include "WUI/Panels/NetworkPanel.h"
#include "EditorShell_Internal.h"
#include "WUI/Panels/UiThemeEditorPanel.h"
#include "WUI/Common/EditorAssetCatalog.h"
#include "WUI/Common/EditorDocumentSession.h"
#include "WUI/UiAssetOperations.h"
#include "World/Asset/AssetCatalog.h"
#include <cstdlib>

namespace World
{

using namespace EditorShellDetail;

namespace EditorShellDetail
{
	// Local pages bind a live scene and a slot, never a restorable asset path.
	static bool IsLocalMaterialPage(const std::string& id)
	{
		return id.rfind("material-local:", 0) == 0;
	}

double ShellNowSeconds(){
			return std::chrono::duration<double>(
				std::chrono::steady_clock::now().time_since_epoch()).count();
		}


std::string TrimProjectNameText(const std::string& text){
			size_t begin = 0;
			while (begin < text.size() && std::isspace(static_cast<unsigned char>(text[begin])))
				++begin;
			size_t end = text.size();
			while (end > begin && std::isspace(static_cast<unsigned char>(text[end - 1])))
				--end;
			return text.substr(begin, end - begin);
		}


std::string PluginIdOwnerPrefix(){
			const std::filesystem::path projectRoot = World::Paths::ProjectDir();
			if (projectRoot.empty())
				return "com";
			World::Asset::ProjectManifest manifest;
			std::string error;
			if (World::Asset::ProjectManifest::Load(projectRoot / "project.we.yaml", &manifest, &error)
				&& !manifest.Id.empty()
				&& Editor::PluginScaffolder::ValidatePluginId(manifest.Id + ".probe").empty())
				return manifest.Id;
			return "com";
		}


std::string PluginIdSuffixFromName(const std::string& name){
			std::string slug;
			for (const char character : name)
			{
				const unsigned char c = static_cast<unsigned char>(character);
				if (std::isalnum(c) != 0)
					slug.push_back(static_cast<char>(std::tolower(c)));
				else if ((c == '-' || c == '_') && !slug.empty() && slug.back() != '-')
					slug.push_back('-');
			}
			while (!slug.empty() && slug.back() == '-')
				slug.pop_back();
			return slug.empty() ? std::string("plugin") : slug;
		}


std::string DefaultPluginIdForName(const std::string& name){
			return PluginIdOwnerPrefix() + "." + PluginIdSuffixFromName(name);
		}


std::string PluginRequiresSurface(const std::string& requires){
			if (requires == "t2b")
				return "T2b";
			if (requires == "t3b")
				return "T3b";
			if (requires == "t4")
				return "T4";
			return requires;
		}


void RegisterShellAccessNode(Wui::WuiId id, const char* kind, const std::string& label, const std::string& value, const Wui::WuiRect& rect, bool interactive, bool enabled, const std::string& tooltip){
			Wui::WuiAccessNode node;
			node.Id = id;
			node.Window = Wui::WuiAccessibility::Get().CurrentWindow();
			node.Panel = "shell";
			node.Kind = kind;
			node.Label = label;
			node.Value = value;
			node.Tooltip = tooltip;
			node.Rect = rect;
			node.Enabled = enabled;
			node.Interactive = interactive;
			node.Visible = true;
			Wui::WuiAccessibility::Get().Register(node);
		}


std::string AsciiLowerCopy(const std::string& text){
			std::string lowered = text;
			for (char& character : lowered)
			{
				const unsigned char c = static_cast<unsigned char>(character);
				if (c >= 'A' && c <= 'Z')
					character = static_cast<char>(c - 'A' + 'a');
			}
			return lowered;
		}


bool ContainsCaseInsensitive(const std::string& haystack, const std::string& loweredNeedle){
			if (loweredNeedle.empty())
				return true;
			return AsciiLowerCopy(haystack).find(loweredNeedle) != std::string::npos;
		}


LauncherDeleteVariant ClassifyLauncherDeleteTarget(const std::string& path){
			std::error_code error;
			const std::filesystem::path target = std::filesystem::u8path(path);
			if (path.empty() || !std::filesystem::is_directory(target, error))
				return LauncherDeleteVariant::Missing;
			if (!std::filesystem::is_regular_file(target / Editor::ProjectLauncher::kManifestFileName, error))
				return LauncherDeleteVariant::Reject;
			return LauncherDeleteVariant::Delete;
		}


Wui::WuiTheme DangerButtonTheme(const Wui::WuiTheme& base){
			Wui::WuiTheme theme = base;
			theme.Accent = base.Danger;
			theme.Text = base.Danger;
			return theme;
		}


const char* ZoneName(Wui::DropZone zone){
			switch (zone)
			{
				case Wui::DropZone::Center: return "center";
				case Wui::DropZone::Left: return "left";
				case Wui::DropZone::Right: return "right";
				case Wui::DropZone::Top: return "top";
				case Wui::DropZone::Bottom: return "bottom";
				default: return "?";
			}
		}


bool IsCppSourcePath(const std::string& path){
			std::string extension = std::filesystem::path(path).extension().string();
			std::transform(extension.begin(), extension.end(), extension.begin(),
				[](unsigned char character) { return static_cast<char>(std::tolower(character)); });
			return extension == ".h" || extension == ".hpp" || extension == ".hh"
				|| extension == ".hxx" || extension == ".cpp" || extension == ".cc"
				|| extension == ".cxx";
		}


void RegisterAttachNode(const std::string& panel, const Wui::WuiRect& rect, const char* state, std::string label, bool interactive){
			Wui::WuiAccessNode node;
			node.Id = Wui::HashId(("shell.attach." + panel).c_str());
			node.Window = "main";
			node.Panel = panel;
			node.Kind = "attach-tag";
			node.Label = std::move(label);
			node.Value = state;
			node.Rect = rect;
			node.Enabled = true;
			node.Interactive = interactive;
			Wui::WuiAccessibility::Get().Register(node);
		}

}

EditorShell::EditorShell(EditorLayer& editor, bool launcherMode) : m_Editor(editor), m_LauncherMode(launcherMode){
		UiAssetOperations::SetScriptDraftReader([this](const auto& file, auto& text, auto& error) {
			return ReadUiScriptDraft(file, text, error);
		});
		UiAssetOperations::SetMoveObserver([this](const auto& from, const auto& to) { OnUiAssetMoved(from, to); });
		const char* isolated = std::getenv("WLD_WUI_LAYOUT_PATH");
		const auto paths = Wui::WuiLayoutStore::PathsFor(WLD_LOCAL_DIR, Paths::ProjectDir(),
			isolated && *isolated ? std::filesystem::u8path(isolated) : std::filesystem::path {});
		m_LayoutPath = paths.Layout;
		m_WorkspacePresetDir = paths.Personal;
		std::error_code ec;
		m_WriteLegacyFixture = isolated && *isolated && !std::filesystem::exists(m_LayoutPath, ec);
		if (!paths.Legacy.empty() && std::filesystem::is_regular_file(paths.Legacy, ec))
			m_LegacyLayoutPath = paths.Legacy;
		m_StartupRestorePending = !m_LauncherMode;
		std::vector<Wui::PanelId> dockedPanels;
		for (const PanelSpec& spec : kPanelSpecs)
		{
			if (m_LauncherMode && (std::strcmp(spec.Id, "plugins") == 0 || std::strcmp(spec.Id, "network") == 0))
				continue;
			m_Panels.push_back(spec.Id);
			if (spec.Form == PanelForm::Docked)
				dockedPanels.push_back(spec.Id);
		}
		const Wui::DockLayout fallback = Wui::DockLayout::Workspace(dockedPanels, Wui::WorkspacePreset::Scene);
		auto hasSession = [&](const char* suffix) {
			auto path = m_LayoutPath;
			path += suffix;
			return std::filesystem::exists(path, ec) || ec;
		};
		if (m_LauncherMode || hasSession(".v4") || hasSession(".v4.bak") || hasSession(".v3") || hasSession(".v3.bak"))
		{
			// RestoreWorkspaceSession owns versioned files, including damaged ones.
			m_Layout = fallback;
		}
		else
		{
			std::string error;
			if (!Wui::WuiLayoutStore::Load(m_LayoutPath, fallback, &m_Layout, &error))
			{
				// Never overwrite a layout that failed to parse without preserving the original.
				auto backup = m_LayoutPath;
				backup += ".invalid-" + std::to_string(std::chrono::system_clock::now().time_since_epoch().count());
				m_LayoutWriteBlocked = std::getenv("WLD_HEADLESS") && !(isolated && *isolated);
				if (!m_LayoutWriteBlocked)
					m_LayoutWriteBlocked = !std::filesystem::copy_file(m_LayoutPath, backup, ec);
				WLD_CORE_WARN("Failed to load WUI layout, using default: {0}", error);
				PushNotice(Wui::Tr("panel.workspace.invalid", "Could not load the workspace. The original file was preserved."));
			}

			StripIndependentPanelsFromTree(m_Layout);
			RestoreDockedPanelsFromFloat(m_Layout);
			if (m_Layout.FirstPanel().empty())
				m_Layout.ApplyWorkspace(fallback);
		}

		m_PanelRegistry.emplace("hierarchy", std::make_unique<HierarchyPanel>());
		m_Theme = Wui::CurrentTheme();
		m_ThemeGeneration = Wui::ThemeGeneration();
		m_PanelRegistry.emplace("properties", std::make_unique<PropertiesPanel>(*this, &m_Editor.NetworkPlay()));
		m_PanelRegistry.emplace("content_browser", std::make_unique<ContentBrowserPanel>(*this));
		m_PanelRegistry.emplace("view", std::make_unique<ViewportPanel>(*this));
		m_PanelRegistry.emplace("systems", std::make_unique<SystemsPanel>());
		m_PanelRegistry.emplace("settings", std::make_unique<SettingsPanel>());
		m_PanelRegistry.emplace("prefs", std::make_unique<PreferencesPanel>());
		m_PanelRegistry.emplace("profiler", std::make_unique<ProfilerPanel>());
		if (!m_LauncherMode)
			m_PanelRegistry.emplace("network", std::make_unique<NetworkPanel>(m_Editor.NetworkPlay()));
		m_PanelRegistry.emplace("memory", std::make_unique<MemoryPanel>());
		m_PanelRegistry.emplace("operations", std::make_unique<OperationsPanel>());
		m_PanelRegistry.emplace("save", std::make_unique<SavePanel>());
		m_PanelRegistry.emplace("levels", std::make_unique<LevelPanel>());
		m_PanelRegistry.emplace("data_layers", std::make_unique<DataLayersPanel>());
		m_PanelRegistry.emplace("input", std::make_unique<InputMapPanel>());
		m_PanelRegistry.emplace("texture_settings", std::make_unique<TextureSettingsPanel>());
		m_PanelRegistry.emplace("scripts", std::make_unique<ScriptsPanel>());
		m_PanelRegistry.emplace("ui_designer", std::make_unique<UiDesignerPanel>());
		m_PanelRegistry.emplace("physics_material_editor", std::make_unique<PhysicsMaterialEditorPanel>());
		m_PanelRegistry.emplace("sequencer_panel", std::make_unique<SequencerPanel>());
		m_PanelRegistry.emplace("sound_event_editor", std::make_unique<SoundEventEditorPanel>());
m_PanelRegistry.emplace("curve_editor", std::make_unique<CurveEditorPanel>());
m_PanelRegistry.emplace("animgraph", std::make_unique<AnimGraphPanel>());
		m_PanelRegistry.emplace("behaviortree", std::make_unique<BehaviorTreeEditorPanel>());
		m_PanelRegistry.emplace("particle_editor", std::make_unique<ParticleEditorPanel>());
m_PanelRegistry.emplace("terrain_editor", std::make_unique<TerrainPanel>());
m_PanelRegistry.emplace("foliage_editor", std::make_unique<FoliagePanel>());
		m_PanelRegistry.emplace("pcg_editor", std::make_unique<PCGEditorPanel>());
		m_PanelRegistry.emplace("navmesh", std::make_unique<NavMeshPanel>(*this));
		m_PanelRegistry.emplace("physicspainter", std::make_unique<PhysicsPainterPanel>(*this));
		if (!m_LauncherMode)
			m_PanelRegistry.emplace("plugins", std::make_unique<PluginsPanel>(*this));
		if (!m_LauncherMode)
			m_PluginEditorHost = std::make_unique<PluginEditorHost>(*this);

		for (const Wui::DockFloat& entry : m_Layout.FloatMemory)
			m_LastFloatRects[entry.Panel] = VisibleWindowRect(entry.Rect);
	}


// Plugins register after shell construction. Restore once, after that registration pass.
void EditorShell::RestoreStartupWindows(){
		if (!m_StartupRestorePending) return;
		m_StartupRestorePending = false;
		if (RestoreWorkspaceSession()) return;
		StripIndependentPanelsFromTree(m_Layout);
		std::vector<PendingFloatRestore> restoreItems;
		std::map<std::pair<bool, std::string>, size_t> floatGroups;
		for (const Wui::DockFloat& entry : m_Layout.Floating)
		{
			if (!IsIndependentPanel(entry.Panel) || FindFloatHost(entry.Panel) ||
				std::find(m_AttachedPanels.begin(), m_AttachedPanels.end(), entry.Panel) != m_AttachedPanels.end())
				continue;
			const auto key = std::make_pair(entry.Attached, entry.Group.empty() ? entry.Panel : entry.Group);
			auto found = floatGroups.find(key);
			if (found == floatGroups.end())
			{
				PendingFloatRestore item;
				item.Rect = VisibleWindowRect(entry.Rect);
				item.Attached = entry.Attached;
				floatGroups.emplace(key, restoreItems.size());
				restoreItems.push_back(std::move(item));
				found = floatGroups.find(key);
			}
			restoreItems[found->second].Panels.push_back(entry.Panel);
			if (entry.GroupActive) restoreItems[found->second].Active = entry.Panel;
		}

		if (!restoreItems.empty() && !m_LauncherMode)
		{
			switch (Editor::EditorPreferences::Get().Data().RestoreWindows)
			{
				case Editor::RestoreWindowsMode::None:
					for (const auto& item : restoreItems)
						for (const auto& id : item.Panels) m_Layout.CloseFloating(id);
					SaveLayout();
					WLD_CORE_INFO("[float] restore skipped by preference ({0} windows forgotten)", restoreItems.size());
					break;
				case Editor::RestoreWindowsMode::Tabs:
					RestoreIndependentWindows(restoreItems, true);
					break;
				case Editor::RestoreWindowsMode::Layout:
					RestoreIndependentWindows(restoreItems, false);
					break;
				case Editor::RestoreWindowsMode::Ask:
				default:
					QueueWindowRestore(std::move(restoreItems));
					WLD_CORE_INFO("[float] {0} windows from last session waiting for the restore prompt",
						m_PendingFloatRestore.size());
					break;
			}
		}
	}


EditorShell::~EditorShell(){
		for (const auto& view : m_ViewSources) m_PanelRegistry.erase(view.first);
		UiAssetOperations::SetMoveObserver({});
		UiAssetOperations::SetScriptDraftReader({});
		if (m_LastSequencerControlScene != nullptr)
		{
			SequencerSystem::SetEditorControlScene(m_LastSequencerControlScene, false);
			m_LastSequencerControlScene = nullptr;
		}
		if (m_McpSetupJob.Active && m_McpSetupJob.Process != 0)
		{
			// Leave the short-lived setup process running so a configuration write is never truncated.
			CloseHandle(reinterpret_cast<HANDLE>(m_McpSetupJob.Process));
			m_McpSetupJob.Process = 0;
			m_McpSetupJob.Active = false;
		}
	}


EditorShell::PanelForm EditorShell::FormOf(const std::string& panel) const{
		if (m_ViewSources.count(panel) || panel.rfind("assetpage:", 0) == 0) return PanelForm::Independent;
		if (IsLocalMaterialPage(panel) && m_PanelRegistry.count(panel)) return PanelForm::Independent;
		if (DynamicPanel(panel)) return PanelForm::Independent;
		for (const PanelSpec& spec : kPanelSpecs)
			if (panel == spec.Id)
				return spec.Form;
		return PanelForm::Docked;
	}


bool EditorShell::IsDeclaredPanel(const std::string& panel) const{
		if (panel.rfind("assetpage:", 0) == 0) return m_PanelRegistry.count(panel) != 0;
		if (m_PanelRegistry.count(panel) && (m_ViewSources.count(panel) || panel.find('#') != std::string::npos || panel == "workspace_log")) return true;
		if (IsLocalMaterialPage(panel)) return m_PanelRegistry.count(panel) != 0;
		if (m_LauncherMode && (panel == "plugins" || panel == "network"))
			return false;
		if (const auto* dynamic = DynamicPanel(panel))
		{
			if (panel.size() == std::strlen(dynamic->Prefix)) return false;
			return !IsPluginPanelId(panel) || (m_PluginEditorHost && m_PluginEditorHost->HasPanel(panel));
		}
		for (const PanelSpec& spec : kPanelSpecs)
			if (panel == spec.Id)
				return true;
		return false;
	}


bool EditorShell::IsPluginPanelId(const std::string& panelId){
		return panelId.rfind(kPluginPanelPrefix, 0) == 0;
	}


void EditorShell::StripIndependentPanelsFromTree(Wui::DockLayout& layout) const{
		std::vector<Wui::PanelId> docked;
		layout.AllPanels(&docked);
		for (const Wui::PanelId& panel : docked)
			if (!IsDeclaredPanel(panel) || IsIndependentPanel(panel))
				layout.RemoveTab(panel);

		const auto undeclared = [this](const Wui::DockFloat& entry)
		{
			// EditorLayer unloads plugins before releasing native windows on shutdown.
			// The live wrapper still identifies a panel that was open in this session.
			if (IsPluginPanelId(entry.Panel) && (m_StartupRestorePending ||
				(!PluginManagerAvailable() && m_PanelRegistry.count(entry.Panel)))) return false;
			return !IsDeclaredPanel(entry.Panel);
		};
		layout.Floating.erase(std::remove_if(layout.Floating.begin(), layout.Floating.end(), undeclared),
			layout.Floating.end());
		layout.FloatMemory.erase(std::remove_if(layout.FloatMemory.begin(), layout.FloatMemory.end(), undeclared),
			layout.FloatMemory.end());
	}


void EditorShell::RestoreDockedPanelsFromFloat(Wui::DockLayout& layout) const{
		for (const PanelSpec& spec : kPanelSpecs)
		{
			if (spec.Form != PanelForm::Docked || !layout.IsFloating(spec.Id))
				continue;
			layout.Floating.erase(std::remove_if(layout.Floating.begin(), layout.Floating.end(),
				[&](const Wui::DockFloat& entry) { return entry.Panel == spec.Id; }), layout.Floating.end());
			if (layout.Contains(spec.Id))
				continue;
			const Wui::PanelId anchor = layout.FirstPanel();
			if (!anchor.empty())
			{
				layout.AddTab(spec.Id, anchor, Wui::DropZone::Center);
				continue;
			}
			Wui::DockLayout fresh;
			fresh.Floating = std::move(layout.Floating);
			fresh.FloatMemory = std::move(layout.FloatMemory);
			fresh.Root.Panels.push_back(spec.Id);
			fresh.Root.Active = 0;
			layout = std::move(fresh);
		}
	}


Wui::DockLayout EditorShell::LayoutForSave() const{
		Wui::DockLayout out = m_Layout;
		StripIndependentPanelsFromTree(out);
		RestoreDockedPanelsFromFloat(out);
		const auto transient = [](const Wui::DockFloat& entry) { return IsLocalMaterialPage(entry.Panel); };
		out.Floating.erase(std::remove_if(out.Floating.begin(), out.Floating.end(), transient), out.Floating.end());
		out.FloatMemory.erase(std::remove_if(out.FloatMemory.begin(), out.FloatMemory.end(), transient), out.FloatMemory.end());
		std::vector<Wui::DockFloat> ordered;
		ordered.reserve(out.Floating.size());
		auto append = [&](const std::string& id, const std::string& group, bool attached,
			bool active, const Wui::WuiRect* rect)
		{
			auto* entry = out.FindFloat(id);
			if (!entry) return;
			if (rect) entry->Rect = *rect;
			entry->Attached = attached;
			entry->Group = group;
			entry->GroupActive = active;
			ordered.push_back(*entry);
			entry->Panel.clear();
		};
		for (const auto& id : m_AttachedPanels)
			append(id, "main", true, id == m_ActiveWindowTag, nullptr);
		for (const auto& host : m_FloatHosts)
		{
			if (!host || host->IsHidden() || host->Empty()) continue;
			const auto rect = host->ScreenRect();
			const auto& panels = host->Panels();
			const auto first = std::find_if(panels.begin(), panels.end(),
				[](const auto& id) { return !IsLocalMaterialPage(id); });
			if (first == panels.end()) continue;
			for (const auto& id : panels)
				append(id, *first, false, id == host->ActivePanel()
					|| (IsLocalMaterialPage(host->ActivePanel()) && id == *first), &rect);
		}
		// Unanswered restore prompts must survive an unrelated layout change.
		for (const auto& entry : out.Floating)
			if (!entry.Panel.empty()) ordered.push_back(entry);
		out.Floating = std::move(ordered);
		return out;
	}


Wui::WuiRect EditorShell::FloatRectFor(const std::string& panel) const{
		if (const auto remembered = m_LastFloatRects.find(panel); remembered != m_LastFloatRects.end())
			return VisibleWindowRect(remembered->second);
		if (panel == "behaviortree") return Wui::WuiRect { 100.0f, 60.0f, 1120.0f, 680.0f };
		Wui::WuiRect rect {};
		if (const auto* dynamic = DynamicPanel(panel))
			rect = { 0.0f, 0.0f, dynamic->Width, dynamic->Height };
		for (const PanelSpec& spec : kPanelSpecs)
			if (panel == spec.Id && spec.Form == PanelForm::Independent)
			{
				rect = spec.DefaultFloatRect;
				break;
			}
		int windowX = 0, windowY = 0;
		float clientW = 0.0f, clientH = 0.0f;
		if (Application::HasInstance())
		{
			Application::Get().GetWindow().GetPosition(&windowX, &windowY);
			clientW = static_cast<float>(Application::Get().GetWindow().GetWidth());
			clientH = static_cast<float>(Application::Get().GetWindow().GetHeight());
		}
		if (rect.W <= 0.0f || rect.H <= 0.0f)
			rect = { 0.0f, 0.0f, 480.0f, 340.0f };
		const float uiScale = Wui::UiScale() > 0.0f ? Wui::UiScale() : 1.0f;
		rect.W *= uiScale;
		rect.H *= uiScale;
		rect.X = static_cast<float>(windowX) + (clientW > rect.W ? (clientW - rect.W) * 0.5f : 40.0f);
		rect.Y = static_cast<float>(windowY) + (clientH > rect.H ? (clientH - rect.H) * 0.5f : 40.0f);
		return rect;
	}


Gameplay::SaveService* EditorShell::GetSaveService(){
		return m_Editor.GetSaveService();
	}


bool EditorShell::ScriptsReloadInstance(entt::entity handle, std::string* message){
		return m_Editor.ScriptsReloadInstance(handle, message);
	}


bool EditorShell::ScriptsOpenExternal(const std::string& logicalPath, std::string* message){
		return m_Editor.ScriptsOpenExternal(logicalPath, message);
	}


bool EditorShell::ScriptsCreateFromTemplate(std::string& outLogicalPath, std::string* message){
		return m_Editor.ScriptsCreateFromTemplate(outLogicalPath, message);
	}


bool EditorShell::IsReadOnlyMode() const{
		return m_Editor.IsPlaying() || m_Editor.IsSimulating();
	}


bool EditorShell::IsViewportCamera3D() const{
		return m_Editor.IsViewportCamera3D();
	}


void EditorShell::ToggleViewportCamera3D(){
		m_Editor.ToggleViewportCamera3D();
	}

bool EditorShell::IsReferenceGridEnabled() const {
		return m_Editor.IsReferenceGridEnabled();
	}

void EditorShell::SetReferenceGridEnabled(bool enabled) {
		m_Editor.SetReferenceGridEnabled(enabled);
	}

World::ViewportProjection EditorShell::GetViewportProjection() const {
		return m_Editor.GetViewportProjection();
	}

void EditorShell::SetViewportProjection(World::ViewportProjection proj) {
		m_Editor.SetViewportProjection(proj);
	}

World::ViewportViewpoint EditorShell::GetViewportViewpoint() const {
		return m_Editor.GetViewportViewpoint();
	}

void EditorShell::SetViewportViewpoint(World::ViewportViewpoint vp) {
		m_Editor.SetViewportViewpoint(vp);
	}

void EditorShell::ResetViewportCamera() {
		m_Editor.FocusOnSelectedEntity();
		m_Editor.SetViewportViewpoint(World::ViewportViewpoint::Free);
	}

bool EditorShell::Is2DMode() const {
	return m_Editor.Is2DMode();
}

void EditorShell::Set2DMode(bool enabled) {
	m_Editor.Set2DMode(enabled);
}

bool EditorShell::IsPixelSnapEnabled() const {
	return m_Editor.IsPixelSnapEnabled();
}

void EditorShell::SetPixelSnapEnabled(bool enabled) {
	m_Editor.SetPixelSnapEnabled(enabled);
}

float EditorShell::GetPixelSnapPpu() const {
	return m_Editor.GetPixelSnapPpu();
}

void EditorShell::SetPixelSnapPpu(float ppu) {
	m_Editor.SetPixelSnapPpu(ppu);
}

void EditorShell::SetGizmoOperation(Wui::GizmoOperation op) {
	m_Editor.SetGizmoOperation(op);
}

bool EditorShell::IsEditingCollider() const {
	return m_Editor.IsEditingCollider();
}

void EditorShell::SetEditingCollider(bool editing) {
	m_Editor.SetEditingCollider(editing);
}


Wui::GizmoCamera EditorShell::GetGizmoCamera() const{
		Wui::GizmoCamera camera;
		if (m_Editor.IsPlaying() && m_Editor.IsCurrentGameViewport() && !m_Editor.IsPaused())
		{
			if (Ref<Scene> scene = m_Editor.GetActiveScene())
			{
				Entity cameraEntity = scene->GetPrimaryCameraEntity();
				if (cameraEntity.IsValid() && cameraEntity.HasComponent<CameraComponent>() &&
					cameraEntity.HasComponent<TransformComponent>())
				{
					glm::mat4 world = cameraEntity.GetComponent<TransformComponent>().GetLocalMatrix();
					if (cameraEntity.HasComponent<WorldTransformComponent>())
						world = cameraEntity.GetComponent<WorldTransformComponent>().Matrix;
					const Camera& playCamera = scene->GetCameraView(static_cast<entt::entity>(cameraEntity));
					camera.ViewProjection = playCamera.GetProjectionMatrix() * glm::inverse(world);
					camera.Position = glm::vec3(world[3]);
					camera.Forward = -glm::normalize(glm::vec3(world[2]));
					camera.Right = glm::normalize(glm::vec3(world[0]));
					camera.Up = glm::normalize(glm::vec3(world[1]));
					const glm::mat4& projection = playCamera.GetProjectionMatrix();
					camera.FovDegrees = std::abs(projection[1][1]) > 1e-6f
						? glm::degrees(2.0f * std::atan(1.0f / std::abs(projection[1][1]))) : 45.0f;
					Entity selected = m_Editor.GetSelectedEntity();
					if (selected.IsValid() && selected.GetScene() == scene.get() &&
						selected.HasComponent<TransformComponent>())
					{
						glm::mat4 selectedWorld = selected.GetComponent<TransformComponent>().GetLocalMatrix();
						if (selected.HasComponent<WorldTransformComponent>())
							selectedWorld = selected.GetComponent<WorldTransformComponent>().Matrix;
						camera.Distance = std::max(0.1f, glm::length(camera.Position - glm::vec3(selectedWorld[3])));
					}
					else
						camera.Distance = 10.0f;
					return camera;
				}
			}
		}
		{
			EditorCamera3D& source = m_Editor.GetEditorCamera3D();
			camera.ViewProjection = source.GetViewProjectionMatrix(/*vulkan=*/false);
			camera.Right = source.GetRight();
			camera.Up = source.GetUp();
			camera.Forward = source.GetForward();
			camera.Position = source.GetPosition();
			Entity selected = m_Editor.GetSelectedEntity();
			if (selected.IsValid() && selected.GetScene() && selected.HasComponent<TransformComponent>())
			{
				glm::mat4 selectedWorld = selected.GetComponent<TransformComponent>().GetLocalMatrix();
				if (selected.HasComponent<WorldTransformComponent>())
					selectedWorld = selected.GetComponent<WorldTransformComponent>().Matrix;
				camera.Distance = std::max(0.05f, glm::length(camera.Position - glm::vec3(selectedWorld[3])));
			}
			else
			{
				camera.Distance = source.GetDistance();
			}
			camera.FovDegrees = source.GetFOV();
			camera.IsOrthographic = source.IsOrthographic();
			camera.OrthographicSize = source.GetOrthographicSize();
		}
		return camera;
	}


void EditorShell::ReleaseIndependentWindows(){
		FinishDrafts();
		SaveLayout();
		// View scopes hold references to canonical fields and GPU previews.
		// Dispose them before the source panels and the renderer are released.
		for (const auto& view : m_ViewSources) m_PanelRegistry.erase(view.first);
		m_ViewSources.clear();
		for (const std::unique_ptr<FloatWindowHost>& host : m_FloatHosts)
			if (host)
				host->SetHidden(true);
		if (auto* log = dynamic_cast<OperationsPanel*>(FindEditorPanel("operations")))
			for (const auto& window : m_FloatHosts)
				if (window) log->Forget(window->Context());
		m_FloatHosts.clear();
		m_AttachedPanels.clear();
		m_ActiveWindowTag.clear();
	}


void EditorShell::RecreateIndependentWindows(){
		for (const std::unique_ptr<FloatWindowHost>& host : m_FloatHosts)
			if (host)
			{
				if (m_Ctx)
					for (const auto& panel : host->Panels()) MovePanelState(panel, *m_Ctx);
				host->RecreateWindow();
			}
	}


	// ---- PanelHost ----

uint64_t EditorShell::SceneEditKey(const Scene* scene)
{
	return scene ? (0x53434e4500000000ull | (uint64_t(scene->GetSceneGeneration()) << 16) |
		scene->GetSceneSlot()) : 0;
}

size_t EditorShell::PendingFields(uint64_t document) const
{
	size_t pending = m_Ctx ? m_Ctx->PendingNumericDrafts(document) : 0;
	for (const auto& host : m_FloatHosts)
		if (host) pending += host->Context().PendingNumericDrafts(document);
	if (!document)
		for (const auto& panel : m_PanelRegistry)
			if (panel.second) pending += PendingEditorViewFields(*panel.second);
	return pending;
}

void EditorShell::DiscardPendingFields(uint64_t document)
{
	if (m_Ctx) m_Ctx->DiscardNumericDrafts(document);
	for (const auto& host : m_FloatHosts)
		if (host) host->Context().DiscardNumericDrafts(document);
	if (!document)
		for (const auto& panel : m_PanelRegistry)
			if (panel.second) DiscardEditorViewFields(*panel.second);
}

void EditorShell::OpenUiEntry(bool world)
{
	ActivatePanel("settings");
	if (auto* panel = dynamic_cast<SettingsPanel*>(m_PanelRegistry.at("settings").get()))
		panel->OpenUiEntry(world);
}


bool EditorShell::PanelHasEditingFocus(const char* id) const
{
	return id && EditingPanelId() == id;
}


void EditorShell::RefreshAssetCatalog(const std::string& logicalPath)
{
	Editor::AssetCatalog::InvalidateAll();
	if (logicalPath.empty())
		return;
	if (Ref<Scene> scene = m_Editor.GetActiveScene())
		::World::RefreshAssetCatalog(scene->GetContext(), logicalPath);
}

Ref<Scene> EditorShell::GetActiveScene(){
		return m_Editor.GetActiveScene();
	}


Entity EditorShell::GetSelectedEntity(){
		return m_Editor.GetSelectedEntity();
	}


void EditorShell::SetSelectedEntity(Entity entity){
		m_Editor.SetSelectedEntity(entity);
	}


bool EditorShell::DebugClickHierarchyRow(size_t index){
		const auto it = m_PanelRegistry.find("hierarchy");
		if (it == m_PanelRegistry.end() || !it->second)
			return false;
		auto* panel = dynamic_cast<HierarchyPanel*>(it->second.get());
		return panel && panel->DebugInvokeRowClick(index);
	}


void EditorShell::MarkDocumentDirty(){
		m_Editor.MarkDocumentDirty();
	}


void EditorShell::DuplicateSelectedEntity(){
		m_Editor.DuplicateSelectedEntity();
	}

CommandHistory& EditorShell::GetCommandHistory(){
		return m_Editor.GetCommandHistory();
	}

SelectionFilter& EditorShell::GetSelectionFilter(){
		return m_Editor.GetSelectionFilter();
	}

void EditorShell::PushCommand(std::unique_ptr<IEditorCommand> cmd){
		m_Editor.GetCommandHistory().Push(std::move(cmd));
	}


void EditorShell::OpenScene(const std::filesystem::path& path){
		//
		if (!path.empty())
		{
			m_PendingOpenDocument = path;
		}
	}


std::string EditorShell::GetOpenDocumentPath() const{
		return m_Editor.OpenDocumentLogicalPath();
	}

std::string EditorShell::GetOpenLevelPath() const{
		return m_Editor.OpenLevelPath();
	}


void EditorShell::OpenPrefabEditor(const std::string& logicalPath){
		m_Editor.OpenPrefab(logicalPath);
	}


bool EditorShell::InstantiatePrefabAsset(const std::string& logicalPath, std::string* message){
		return m_Editor.InstantiatePrefabAsset(logicalPath, message);
	}


bool EditorShell::CreatePrefabFromSelection(Entity root, const std::string& logicalPath, bool overwrite, std::string* message){
		return m_Editor.CreatePrefabFromSelection(root, logicalPath, overwrite, message);
	}


bool EditorShell::SelectContentAsset(const std::string& logicalPath, const char* op){
		const std::string panel = "content_browser";
		if (!m_Layout.Contains(panel))
			DockPanelBackToTree(panel);
		AiActivatePanel(panel, nullptr);
		const auto found = m_PanelRegistry.find(panel);
		if (found == m_PanelRegistry.end())
			return false;
		auto* browser = dynamic_cast<ContentBrowserPanel*>(found->second.get());
		if (!browser)
			return false;
		return browser->SelectAsset(logicalPath, op);
	}


bool EditorShell::FocusContentBrowserProjectSources(){
		const std::string panel = "content_browser";
		if (!m_Layout.Contains(panel))
			DockPanelBackToTree(panel);
		AiActivatePanel(panel, nullptr);
		const auto found = m_PanelRegistry.find(panel);
		if (found == m_PanelRegistry.end())
			return false;
		auto* browser = dynamic_cast<ContentBrowserPanel*>(found->second.get());
		if (!browser)
			return false;
		if (!browser->SwitchRoot(ContentBrowserPanel::RootScope::ProjectSources))
		{
			PushNotice(Wui::Tr("notice.project_sources.unavailable",
				"Project C++ lives in <project>/src — open or create a project first."));
			return false;
		}
		if (m_Ctx)
			m_Ctx->RecordOp("browser", "root-project-sources", CurrentProjectRoot().generic_string(),
				(CurrentProjectRoot() / "src").generic_string());
		return true;
	}


bool EditorShell::RequestNewCppScript(){
		if (!m_Ctx || CurrentProjectRoot().empty())
			return false;
		OpenNewCppScriptModal(*m_Ctx);
		return true;
	}


Plugins::PluginManager* EditorShell::GetPluginManager() const{
		return m_Editor.GetPluginManager();
	}


bool EditorShell::PluginManagerAvailable() const{
		return GetPluginManager() != nullptr;
	}


bool EditorShell::IsPluginDisabled(const std::string& id) const{
		return m_Editor.IsPluginDisabled(id);
	}


bool EditorShell::PluginRestartPending(const std::string& id) const{
		return m_Editor.PluginRestartPending(id);
	}


std::string EditorShell::PluginLoadError(const std::string& id) const{
		return m_Editor.PluginLoadError(id);
	}


bool EditorShell::SetPluginEnabled(const std::string& id, bool enabled, std::string* message){
		return m_Editor.SetPluginEnabled(id, enabled, message);
	}


bool EditorShell::LocatePluginInContentBrowser(const std::string& id, std::string* message){
		const auto fail = [message](const std::string& reason)
		{
			if (message)
				*message = reason;
			return false;
		};
		Plugins::PluginManager* plugins = GetPluginManager();
		if (!plugins)
			return fail(Wui::Tr("panel.plugins.notice.need_project", "Open a project first."));
		const Plugins::PluginEntry* entry = plugins->Find(id);
		if (!entry)
			return fail(Wui::TrFormat("panel.plugins.notice.not_found", "No plugin with id '{id}'.",
				{ { "id", id } }));
		if (entry->Manifest.Scope != Plugins::PluginScope::Project)
		{
			return fail(Wui::Tr("panel.plugins.notice.engine_plugin_not_in_browser",
				"Engine plugins live in <engine>/plugins — the content browser shows project plugins only."));
		}
		if (!RevealPathInContentBrowserPanel(ContentBrowserPanel::RootScope::ProjectPlugins,
				entry->Manifest.Root, message))
			return false;
		if (m_Ctx)
			m_Ctx->RecordOp("plugins", "locate", id, entry->Manifest.Root.generic_string());
		return true;
	}


ContentBrowserPanel* EditorShell::ContentBrowserPanelInstance() const{
		const auto& source = m_DrawingPanel.empty() ? m_AssetOrigin : m_DrawingPanel;
		const auto found = m_PanelRegistry.find(source.rfind("content_browser#", 0) == 0 ? source : "content_browser");
		if (found == m_PanelRegistry.end())
			return nullptr;
		return dynamic_cast<ContentBrowserPanel*>(found->second.get());
	}


bool EditorShell::RevealAsset(const std::string& rawPath){
	if (rawPath.empty() || rawPath == "(none)")
		return false;

	std::string path = rawPath;
	if (path.size() >= 4 && path.back() == ')')
	{
		const size_t open = path.rfind(" (");
		if (open != std::string::npos && open > 0)
			path.resize(open);
	}
	std::replace(path.begin(), path.end(), '\\', '/');

	const std::filesystem::path assetRoot = World::Paths::AssetRoot();
	const std::filesystem::path engineRoot = World::Paths::EngineContentRoot();
	const std::filesystem::path projectRoot = World::Paths::ProjectDir();
	std::error_code ec;

	if (path.rfind("engine/", 0) == 0 || path.rfind("Engine/", 0) == 0)
	{
		std::string stripped = path.substr(7);
		std::filesystem::path cand = (engineRoot / stripped).lexically_normal();
		if (std::filesystem::exists(cand, ec))
		{
			std::string msg;
			return RevealPathInContentBrowserPanel(ContentBrowserPanel::RootScope::EngineContent, cand, &msg);
		}
	}

	if (path.rfind("Engine/content/", 0) == 0 || path.rfind("engine/content/", 0) == 0)
	{
		std::string stripped = path.substr(15);
		std::filesystem::path cand = (engineRoot / stripped).lexically_normal();
		if (std::filesystem::exists(cand, ec))
		{
			std::string msg;
			return RevealPathInContentBrowserPanel(ContentBrowserPanel::RootScope::EngineContent, cand, &msg);
		}
	}

	if (path.rfind("assets/", 0) == 0)
	{
		std::string stripped = path.substr(7);
		std::filesystem::path cand = (assetRoot / stripped).lexically_normal();
		if (std::filesystem::exists(cand, ec))
		{
			std::string msg;
			return RevealPathInContentBrowserPanel(ContentBrowserPanel::RootScope::Content, cand, &msg);
		}
	}

	if (!std::filesystem::path(path).is_absolute())
	{
		std::filesystem::path assetCand = (assetRoot / path).lexically_normal();
		if (std::filesystem::exists(assetCand, ec))
		{
			std::string msg;
			return RevealPathInContentBrowserPanel(ContentBrowserPanel::RootScope::Content, assetCand, &msg);
		}

		std::filesystem::path engineCand = (engineRoot / path).lexically_normal();
		if (std::filesystem::exists(engineCand, ec))
		{
			std::string msg;
			return RevealPathInContentBrowserPanel(ContentBrowserPanel::RootScope::EngineContent, engineCand, &msg);
		}

		if (!projectRoot.empty())
		{
			std::filesystem::path pluginCand = (projectRoot / "plugins" / path).lexically_normal();
			if (std::filesystem::exists(pluginCand, ec))
			{
				std::string msg;
				return RevealPathInContentBrowserPanel(ContentBrowserPanel::RootScope::ProjectPlugins, pluginCand, &msg);
			}

			std::filesystem::path srcCand = (projectRoot / "src" / path).lexically_normal();
			if (std::filesystem::exists(srcCand, ec))
			{
				std::string msg;
				return RevealPathInContentBrowserPanel(ContentBrowserPanel::RootScope::ProjectSources, srcCand, &msg);
			}
		}
	}
	else
	{
		std::filesystem::path absPath = std::filesystem::path(path).lexically_normal();
		if (std::filesystem::exists(absPath, ec))
		{
			std::string absStr = absPath.generic_string();
			if (!assetRoot.empty() && absStr.find(assetRoot.generic_string()) != std::string::npos)
				return RevealPathInContentBrowserPanel(ContentBrowserPanel::RootScope::Content, absPath, nullptr);
			if (!engineRoot.empty() && absStr.find(engineRoot.generic_string()) != std::string::npos)
				return RevealPathInContentBrowserPanel(ContentBrowserPanel::RootScope::EngineContent, absPath, nullptr);
			if (!projectRoot.empty() && absStr.find((projectRoot / "plugins").generic_string()) != std::string::npos)
				return RevealPathInContentBrowserPanel(ContentBrowserPanel::RootScope::ProjectPlugins, absPath, nullptr);
			if (!projectRoot.empty() && absStr.find((projectRoot / "src").generic_string()) != std::string::npos)
				return RevealPathInContentBrowserPanel(ContentBrowserPanel::RootScope::ProjectSources, absPath, nullptr);
		}
	}

	return false;
}


bool EditorShell::RevealPathInContentBrowserPanel(ContentBrowserPanel::RootScope scope, const std::filesystem::path& absolutePath, std::string* message){
		const auto fail = [message](const std::string& reason)
		{
			if (message)
				*message = reason;
			return false;
		};
		const std::string panel = "content_browser";
		if (!m_Layout.Contains(panel))
			DockPanelBackToTree(panel);
		AiActivatePanel(panel, nullptr);
		const auto found = m_PanelRegistry.find(panel);
		if (found == m_PanelRegistry.end())
			return fail("content browser panel is not registered");
		auto* browser = dynamic_cast<ContentBrowserPanel*>(found->second.get());
		if (!browser)
			return fail("content browser panel has an unexpected type");
		if (!browser->RevealPathInRoot(scope, absolutePath))
		{
			if (scope == ContentBrowserPanel::RootScope::ProjectPlugins)
				return fail(Wui::Tr("panel.plugins.notice.no_project_plugins_root",
					"Project plugins live in <project>/plugins — this project has no plugins/ directory."));
			return fail(Wui::TrFormat("notice.browser.reveal_failed",
				"Cannot show this folder in the content browser: {path}",
				{ { "path", absolutePath.u8string() } }));
		}
		AiActivatePanel(panel, nullptr);
		Notify("Revealed in Content Browser: " + absolutePath.filename().string());
		return true;
	}


bool EditorShell::AssignMaterialToSelection(const std::string& logicalPath, Entity* outEntity, std::string* outPreviousPath, std::string* message){
		return m_Editor.AssignMaterialToSelection(logicalPath, outEntity, outPreviousPath, message);
	}


bool EditorShell::SetEntityMaterialPath(Entity entity, const std::string& materialPath, std::string* message){
		return m_Editor.AssignMaterialToEntity(entity, materialPath, message, nullptr);
	}


bool EditorShell::OpenNewMaterialWizard(bool fromSelection, std::string* message){
		const std::string panel = "content_browser";
		if (!m_Layout.Contains(panel))
			DockPanelBackToTree(panel);
		AiActivatePanel(panel, nullptr);
		const auto found = m_PanelRegistry.find(panel);
		if (found == m_PanelRegistry.end())
		{
			if (message)
				*message = "content browser panel is not registered";
			return false;
		}
		auto* browser = dynamic_cast<ContentBrowserPanel*>(found->second.get());
		if (!browser)
		{
			if (message)
				*message = "content browser panel has an unexpected type";
			return false;
		}
		return fromSelection ? browser->OpenNewMaterialFromSelection(message)
			: browser->OpenNewMaterialWizard(message);
	}


bool EditorShell::PanelWindowScreenOrigin(const Wui::WuiContext& ctx, float* outX, float* outY){
		const std::string& windowKey = ctx.WindowKey();
		if (windowKey.empty() || windowKey == "main")
		{
			if (!Application::HasInstance())
				return false;
			int windowX = 0, windowY = 0;
			Application::Get().GetWindow().GetPosition(&windowX, &windowY);
			if (outX)
				*outX = static_cast<float>(windowX);
			if (outY)
				*outY = static_cast<float>(windowY);
			return true;
		}
		if (windowKey.rfind("float:", 0) == 0)
		{
			if (const FloatWindowHost* host = WorkspaceHost(windowKey))
			{
				const Wui::WuiRect screen = host->ScreenRect();
				if (outX)
					*outX = screen.X;
				if (outY)
					*outY = screen.Y;
				return true;
			}
		}
		return false;
	}


bool EditorShell::PrefabInstanceInfo(Entity entity, std::string* sourcePath, size_t* overrideCount, Entity* root){
		return m_Editor.PrefabInstanceInfo(entity, sourcePath, overrideCount, root);
	}


bool EditorShell::PrefabInstanceRevert(Entity root, std::string* message){
		return m_Editor.PrefabInstanceRevert(root, message);
	}


bool EditorShell::PrefabInstanceApply(Entity root, std::string* message){
		return m_Editor.PrefabInstanceApply(root, message);
	}


bool EditorShell::PrefabInstanceUnpack(Entity root, std::string* message){
		return m_Editor.PrefabInstanceUnpack(root, message);
	}


bool EditorShell::IsEditingPrefabDocument() const{
		return m_Editor.IsEditingPrefab();
	}


bool EditorShell::SavePrefabDocument(std::string* message){
		if (!m_Editor.IsEditingPrefab())
		{
			if (message) *message = "not editing a prefab";
			return false;
		}
		const std::string logical = m_Editor.PrefabEditLogical();
		if (!m_Editor.SavePrefab())
		{
			if (message) *message = "failed to save " + logical;
			return false;
		}
		if (message) *message = "saved " + logical;
		return true;
	}


bool EditorShell::ClosePrefabDocument(){
		if (!m_Editor.IsEditingPrefab())
			return false;
		m_Editor.ClosePrefab();
		return true;
	}


void EditorShell::DrawPrefabBar(Wui::WuiContext& ctx, float y){
		const glm::vec2 viewport = ctx.ViewportSize();
		const Wui::WuiRect bar { 0.0f, y, viewport.x, kPrefabBarHeight };
		Wui::BarSurface(ctx, bar, m_Theme.PanelHeader, m_Theme.Border);
		ctx.Commands().push_back({ Wui::WuiDrawKind::Rect, { bar.X, bar.Y, 3.0f, bar.H },
			m_Theme.Accent, 0.0f });
		const std::string name = std::filesystem::path(m_Editor.PrefabEditLogical()).filename().string();
		Wui::Label(ctx, { 12.0f, bar.Y + 5.0f },
			Wui::Tr("shell.prefab.editing", "Editing Prefab: ") + name, m_Theme.Text, 13.0f);
		Wui::Label(ctx, { 12.0f + ctx.MeasureTextWidth(
			Wui::Tr("shell.prefab.editing", "Editing Prefab: ") + name, 13.0f) + 10.0f, bar.Y + 6.0f },
			Wui::Tr("shell.prefab.hint", "Saving writes the asset; Back returns to the scene."),
			m_Theme.TextMuted, 11.0f);

		const Wui::WuiRect back { viewport.x - 190.0f, bar.Y + 3.0f, 86.0f, bar.H - 6.0f };
		const Wui::WuiRect save { viewport.x - 98.0f, bar.Y + 3.0f, 90.0f, bar.H - 6.0f };
		if (Wui::Button(ctx, Wui::HashId("shell.prefab.back"), back,
			Wui::Tr("shell.prefab.back", "Back to Scene"), m_Theme))
			m_Editor.ClosePrefab();
		Wui::Tooltip(ctx, back, Wui::Tr("shell.prefab.back.tooltip",
			"Return to the scene you were editing before (unsaved prefab changes stay in the document)."));
		if (Wui::Button(ctx, Wui::HashId("shell.prefab.save"), save,
			Wui::Tr("shell.prefab.save", "Save Prefab"), m_Theme))
			m_Editor.SavePrefab();
		Wui::Tooltip(ctx, save, Wui::Tr("shell.prefab.save.tooltip",
			"Write the document back to this .wprefab (Ctrl+S does the same)."));
	}


	// ---- ViewportHost ----

bool EditorShell::HasRenderedScene() const{
		return m_Editor.HasRenderedScene();
	}


Ref<SceneRenderer>& EditorShell::GetSceneRenderer(){
		return m_Editor.GetSceneRenderer();
	}


void EditorShell::SetViewportState(bool focused, bool hovered, glm::vec2 size, glm::vec2 bounds[2]){
		m_Editor.SetViewportState(focused, hovered, size, bounds);
	}


void EditorShell::SetViewportRect(const Wui::WuiRect& rect){
		m_ViewportRect = rect;
		if (rect.W > 0.0f && rect.H > 0.0f)
			m_ViewportRenderedThisFrame = true;
	}

bool EditorShell::IsModelPreviewPanelOpen(const std::string& assetLogical) const{
		const std::string panelId = std::string(kModelPanelPrefix) + assetLogical;
		if (!IsDeclaredPanel(panelId) || !IsIndependentPanel(panelId))
			return false;
		const char* state = PanelStateLabel(panelId);
		return std::strcmp(state, "attached") == 0 || std::strcmp(state, "floating") == 0;
	}


bool EditorShell::IsPlaying() const{ return m_Editor.IsPlaying(); }

bool EditorShell::IsSimulating() const{ return m_Editor.IsSimulating(); }

bool EditorShell::IsPaused() const{ return m_Editor.IsPaused(); }

void EditorShell::TogglePlay(){ m_Editor.TogglePlay(); }

void EditorShell::ToggleSimulate(){ m_Editor.ToggleSimulate(); }

void EditorShell::TogglePause(){ m_Editor.TogglePause(); }

uint64_t EditorShell::GetIconId(int index) const{
		return m_Editor.GetIconId(index);
	}


uint32_t EditorShell::TextureEpoch() const{
		return m_Editor.TextureEpoch();
	}


uint64_t EditorShell::GetSceneTextureId() const{
		return m_Editor.GetSceneTextureId();
	}


uint64_t EditorShell::GetCameraPreviewTextureId() const{
		return m_Editor.GetCameraPreviewTextureId();
	}


bool EditorShell::IsCameraPreviewEnabled() const{
		return m_Editor.IsCameraPreviewEnabled();
	}


void EditorShell::ToggleCameraPreview(){
		m_Editor.ToggleCameraPreview();
	}


std::string EditorShell::CameraPreviewLabel() const{
		return m_Editor.CameraPreviewLabel();
	}


Entity EditorShell::PickEntityAt(glm::vec2 viewportLocal){
		return m_Editor.PickEntityAt(viewportLocal);
	}


EditorCamera& EditorShell::GetEditorCamera(){
		return m_Editor.GetEditorCamera();
	}


Wui::GizmoOperation EditorShell::GetGizmoOperation() const{
		return m_Editor.GetGizmoOperation();
	}

EditorToolMode EditorShell::GetEditorToolMode() const {
		return m_Editor.GetEditorToolMode();
	}

void EditorShell::SetEditorToolMode(EditorToolMode mode) {
		m_Editor.SetEditorToolMode(mode);
		if (mode == EditorToolMode::Landscape)
			ActivatePanel("terrain_editor");
		else if (mode == EditorToolMode::Foliage)
			ActivatePanel("foliage_editor");
	}

TerrainPanel* EditorShell::GetTerrainPanel() {
		auto it = m_PanelRegistry.find("terrain_editor");
		if (it != m_PanelRegistry.end())
			return dynamic_cast<TerrainPanel*>(it->second.get());
		return nullptr;
	}

FoliagePanel* EditorShell::GetFoliagePanel() {
		auto it = m_PanelRegistry.find("foliage_editor");
		if (it != m_PanelRegistry.end())
			return dynamic_cast<FoliagePanel*>(it->second.get());
		return nullptr;
	}

void EditorShell::OpenPcgEditor(const std::string& logicalPath) {
	ActivatePanel("pcg_editor");
	if (auto* panel = GetPcgEditorPanel()) {
		if (!logicalPath.empty()) {
			panel->LoadGraphAsset(logicalPath);
		}
	}
}

void EditorShell::OpenPcgEditorForEntity(Entity entity, const std::string& logicalPath) {
	ActivatePanel("pcg_editor");
	if (auto* panel = GetPcgEditorPanel()) {
		if (entity.IsValid()) {
			panel->BindEntity(static_cast<entt::entity>(entity));
		}
		if (!logicalPath.empty()) {
			panel->LoadGraphAsset(logicalPath);
		}
	}
}

PCGEditorPanel* EditorShell::GetPcgEditorPanel() {
	auto it = m_PanelRegistry.find("pcg_editor");
	if (it != m_PanelRegistry.end())
		return dynamic_cast<PCGEditorPanel*>(it->second.get());
	return nullptr;
}

SequencerPanel* EditorShell::GetSequencerPanel() {
	auto it = m_PanelRegistry.find("sequencer_panel");
	if (it != m_PanelRegistry.end())
		return dynamic_cast<SequencerPanel*>(it->second.get());
	return nullptr;
}

bool EditorShell::IsSequencerPanelOpen() const {
	if (m_Layout.Contains("sequencer_panel"))
		return true;
	if (m_Layout.IsFloating("sequencer_panel"))
		return true;
	if (const FloatWindowHost* floatHost = FindFloatHost("sequencer_panel"))
		return !floatHost->IsHidden();
	return false;
}

void EditorShell::SyncSequencerSceneControl(const Scene* scene, bool isEditMode) {
	if (m_LastSequencerControlScene != nullptr && m_LastSequencerControlScene != scene)
	{
		SequencerSystem::SetEditorControlScene(m_LastSequencerControlScene, false);
		m_LastSequencerControlScene = nullptr;
	}
	if (!scene)
		return;
	SequencerPanel* seqPanel = GetSequencerPanel();
	const bool shouldControl = isEditMode && !scene->IsActive()
		&& IsSequencerPanelOpen() && seqPanel != nullptr && seqPanel->ShouldControlEditScene();
	SequencerSystem::SetEditorControlScene(scene, shouldControl);
	m_LastSequencerControlScene = shouldControl ? scene : nullptr;
}


const std::vector<Level::DataLayerDefinition>& EditorShell::GetLevelDataLayers() const{
		return m_Editor.GetDocument().GetDataLayers();
	}


uint32_t EditorShell::GetActiveDataLayers() const{
		if (const Ref<Scene> scene = m_Editor.GetActiveScene())
			return scene->GetActiveDataLayers();
		return 0xFFFFFFFFu;
	}


void EditorShell::SetActiveDataLayers(uint32_t mask){
		if (const Ref<Scene> scene = m_Editor.GetActiveScene())
			scene->SetActiveDataLayers(mask);
	}

Level::LevelPartitionSettings EditorShell::GetLevelPartitionSettings() const
{
	const auto& document = m_Editor.GetDocument();
	const auto& levelSettings = document.GetPartitionSettings();
	if (document.IsLevelPackage() && !levelSettings.IsDefault())
		return levelSettings;

	// Both scene submission and the viewport use these defaults every frame.
	// Keep on-disk edits visible without parsing the project twice per frame.
	std::error_code ec;
	std::filesystem::path manifestPath;
	const auto cwd = std::filesystem::current_path(ec);
	if (ec || !Asset::ProjectManifest::Locate(cwd, &manifestPath))
	{
		m_PartitionDefaults.Manifest.clear();
		return levelSettings;
	}
	const auto modified = std::filesystem::last_write_time(manifestPath, ec);
	if (!ec && m_PartitionDefaults.Modified == modified && m_PartitionDefaults.Manifest == manifestPath)
		return m_PartitionDefaults.Settings;

	Asset::ProjectManifest manifest;
	std::string error;
	if (Asset::ProjectManifest::Load(manifestPath, &manifest, &error))
	{
		Level::LevelPartitionSettings projectSettings;
		projectSettings.GridCellSize = manifest.Streaming.CellSize;
		if (manifest.Streaming.Plane == "VerticalXY")
			projectSettings.GridPlane = Level::PartitionGridPlane::VerticalXY;
		else if (manifest.Streaming.Plane == "VerticalZY")
			projectSettings.GridPlane = Level::PartitionGridPlane::VerticalZY;
		else if (manifest.Streaming.Plane == "Isometric")
			projectSettings.GridPlane = Level::PartitionGridPlane::Isometric;
		else if (manifest.Streaming.Plane == "Full3D")
			projectSettings.GridPlane = Level::PartitionGridPlane::Full3D;
		else
			projectSettings.GridPlane = Level::PartitionGridPlane::HorizontalXZ;
		projectSettings.StreamingRadius = manifest.Streaming.ViewDistance;
		if (!ec)
			m_PartitionDefaults = { std::move(manifestPath), modified, projectSettings };
		return projectSettings;
	}
	m_PartitionDefaults.Manifest.clear();
	return levelSettings;
}

void EditorShell::SetLevelPartitionSettings(const Level::LevelPartitionSettings& settings)
{
	m_Editor.GetDocument().MutablePartitionSettings() = settings;
	m_Editor.GetDocument().SavePartitionSettings();
}

float EditorShell::GetFlySpeedScale() const
{
	return m_Editor.GetFlySpeedScale();
}

float EditorShell::GetFlySpeedTimer() const
{
	return m_Editor.GetFlySpeedTimer();
}

bool EditorShell::IsFlyNavigating() const
{
	return m_Editor.IsFlyNavigating();
}


bool EditorShell::GetEditableDataLayers(std::vector<Level::DataLayerDefinition>* out){
		return m_Editor.GetEditableDataLayers(out);
	}


bool EditorShell::ApplyDataLayers(const std::vector<Level::DataLayerDefinition>& layers, std::string* message){
		return m_Editor.ApplyDataLayers(layers, message);
	}


std::string EditorShell::PanelTitle(const std::string& id) const{
		if (id.rfind("assetpage:", 0) == 0)
		{
			auto sep = id.find(':', 10);
			if (sep != std::string::npos) return std::filesystem::u8path(id.substr(sep + 1)).filename().u8string();
		}
		if (auto view = m_ViewSources.find(id); view != m_ViewSources.end())
			return PanelTitle(view->second) + " · " + id.substr(id.find('#') + 1);
		if (auto pos = id.find('#'); pos != std::string::npos && id.find(':') == std::string::npos)
			return PanelTitle(id.substr(0, pos)) + " · " + id.substr(pos + 1);
		if (id == "workspace_log") return Wui::Tr("workspace.log", "Log");
		static const std::pair<const char*, const char*>* kTitles = nullptr;
		static const std::map<std::string, std::pair<const char*, const char*>> titles {
			{ "hierarchy",       { "panel.hierarchy", "Hierarchy" } },
			{ "properties",      { "panel.properties", "Properties" } },
			{ "content_browser", { "panel.content_browser", "Content Browser" } },
			{ "view",            { "panel.view", "View" } },
			{ "systems",         { "panel.systems", "Systems" } },
			{ "settings",        { "panel.settings", "Project Settings" } },
			{ "prefs",           { "panel.prefs", "Editor Preferences" } },
			{ "memory",          { "panel.memory", "Memory" } },
			{ "operations",      { "panel.operations", "Operations" } },
			{ "save",            { "panel.save", "Save" } },
			{ "levels",          { "panel.levels", "Levels" } },
			{ "data_layers",     { "panel.data_layers", "Data Layers" } },
			{ "input",           { "panel.input", "Input Map" } },
			{ "scripts",         { "panel.scripts", "Scripts" } },
			{ "plugins",         { "panel.plugins.title", "Plugins" } },
			{ "texture_settings", { "panel.texture_settings", "Texture Settings" } },
			{ "physics_material_editor", { "panel.physics_material_editor", "Physics Material Editor" } },
			{ "sequencer_panel", { "panel.sequencer", "Sequencer" } },
			{ "sound_event_editor", { "panel.sound_event_editor", "Sound Event Editor" } },
			{ "curve_editor",    { "panel.curve_editor", "Curve Editor" } },
			{ "animgraph",       { "panel.animgraph", "Animation Graph" } },
			{ "behaviortree",    { "panel.behaviortree", "Behavior Tree" } },
			{ "terrain_editor",  { "panel.terrain_editor", "Terrain" } },
			{ "foliage_editor",  { "panel.foliage_editor", "Foliage" } },
			{ "pcg_editor",      { "panel.pcg_editor", "PCG" } },
			{ "navmesh",         { "panel.navmesh", "3D Navigation" } },
			{ "physicspainter",  { "panel.physicspainter", "Physics Painter" } },
			{ "particle_editor", { "panel.particle_editor", "Particle Editor" } },
			{ "ui_designer",     { "panel.ui_designer", "UI Designer" } },
			{ "profiler",        { "panel.profiler", "Profiler" } },
			{ "network",         { "panel.network.title", "Network Play" } },
		};
		(void)kTitles;
		if (IsPluginPanelId(id) && m_PluginEditorHost)
			if (const std::string pluginTitle = m_PluginEditorHost->PanelTitle(id); !pluginTitle.empty())
				return pluginTitle;
		if (id == "behaviortree")
		{
			const auto it = m_PanelRegistry.find(id);
			if (it != m_PanelRegistry.end())
				return it->second->Title();
		}
		if (const auto found = titles.find(id); found != titles.end())
			return Wui::Tr(found->second.first, found->second.second);
		const auto it = m_PanelRegistry.find(id);
		if (it == m_PanelRegistry.end())
		{
			if (id.rfind(kAtlasPanelPrefix, 0) == 0)
				return std::string(Wui::Tr("panel.atlas_prefix", "Atlas: "))
					+ std::filesystem::u8path(id.substr(std::strlen(kAtlasPanelPrefix))).filename().generic_u8string();
			if (id.rfind(kAnimPanelPrefix, 0) == 0)
				return std::string(Wui::Tr("panel.animation_prefix", "Animation: "))
					+ std::filesystem::u8path(id.substr(std::strlen(kAnimPanelPrefix))).filename().generic_u8string();
			if (id.rfind(kTilemapPanelPrefix, 0) == 0)
				return std::string(Wui::Tr("panel.tilemap_prefix", "Tilemap: "))
					+ std::filesystem::u8path(id.substr(std::strlen(kTilemapPanelPrefix))).filename().generic_u8string();
			if (id.rfind(kRuleTilePanelPrefix, 0) == 0)
				return Wui::Tr("panel.ruletile_prefix", "Rule Tile: ")
					+ std::filesystem::u8path(id.substr(std::strlen(kRuleTilePanelPrefix))).filename().generic_u8string();
			return id;
		}
		std::string title = it->second->Title();
		if (const auto* theme = dynamic_cast<const UiThemeEditorPanel*>(it->second.get());
			theme && theme->HasUnsavedChanges())
			title += " *";
		if (const auto* cloth = dynamic_cast<const ClothAssetEditorPanel*>(it->second.get());
			cloth && cloth->HasUnsavedChanges())
			title += " *";
		if (const auto* prefab = dynamic_cast<const PrefabPanel*>(it->second.get());
			prefab && prefab->HasUnsavedChanges())
			title += " *";
		return title;
	}


void EditorShell::SaveLayout(){
		if (m_LauncherMode || m_RestoringSession || m_StartupRestorePending)
			return;
		const char* isolatedLayout = std::getenv("WLD_WUI_LAYOUT_PATH");
		if (std::getenv("WLD_HEADLESS") && !(isolatedLayout && *isolatedLayout))
			return;
		std::string error;
		if (m_LayoutWriteBlocked || !SaveWorkspaceSession(error))
		{
			WLD_CORE_WARN("Failed to save WUI layout: {0}", m_LayoutWriteBlocked ? "backup unavailable" : error);
			PushNotice(m_LayoutWriteBlocked || m_SessionReadOnly
				? Wui::Tr("panel.workspace.save_failed", "Could not save the workspace. Check the log for details.")
				: Wui::Tr("workspace.save_retry", "Layout not saved. The next layout change will retry."));
		}
	}


void EditorShell::RestoreLayout(const std::string& json){
		std::string error;
		Wui::DockLayout restored;
		if (Wui::DockLayout::Deserialize(json, &restored, &error))
		{
			ApplyWorkspace(std::move(restored));
		}
		else
			WLD_CORE_WARN("Failed to restore dock layout: {0}", error);
	}


void EditorShell::RecordDockChange(Wui::WuiContext& ctx, const std::string& action, const std::string& target, const std::string& before){
		const std::string after = m_Layout.Serialize();
		ctx.RecordOp("dock", action, target, "");
		ctx.History().Push("Dock " + action + " " + target,
			[this, before] { RestoreLayout(before); },
			[this, after] { RestoreLayout(after); });
		SaveLayout();
	}


void EditorShell::OpenCurveEditor(const std::string& logicalPath)
{
	if (!logicalPath.empty()) RouteFileAsset("curve_editor", logicalPath);
	else OpenOrFocusIndependentWindow("curve_editor");
}

void EditorShell::OpenBehaviorTreeEditor(const std::string& logicalPath)
{
	if (!logicalPath.empty()) RouteFileAsset("behaviortree", logicalPath);
	else OpenOrFocusIndependentWindow("behaviortree");
}

void EditorShell::OpenAnimGraph(const std::string& logicalPath)
{
	if (!logicalPath.empty()) RouteFileAsset("animgraph", logicalPath);
	else OpenOrFocusIndependentWindow("animgraph");
}

void EditorShell::OpenAssetPicker(std::string_view title, AssetCategory category, std::function<void(const std::string&)> onSelect)
{
	m_AssetPickerModal.Open(title, category, std::move(onSelect));
}

}


