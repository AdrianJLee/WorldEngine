#include "World/Audio/AudioSystem.h"
#include "WUI/Shell/McpClientSetup.h"
#include "App/EditorStartup.h"
#include "World/Command/CommandHistory.h"
#include "EditorShell_Internal.h"
#include "WUI/Panels/UiThemeEditorPanel.h"
#include "World/WUI/WuiWidgets.h"
#include "World/Audio/AudioSettings.h"
#include "World/Gameplay/Framework/InputSettings.h"
#include "World/Level/Runtime/StreamingSettings.h"
#include "World/NavMesh/NavigationSettings.h"
#include "World/Physics/PhysicsSettings.h"
#include "World/Renderer/RenderSettings.h"
#include "World/Script/Runtime/ScriptingSettings.h"
#include "World/WUI/LocalizationSettings.h"
#include <cstdio>

namespace World
{

using namespace EditorShellDetail;


void EditorShell::EnsurePluginPanelsFromRegistry(){
		if (m_LauncherMode || !m_PluginEditorHost)
			return;
		for (const std::string& panelId : m_PluginEditorHost->PanelIds())
			EnsurePluginPanelFromId(panelId);
	}


void EditorShell::EnsurePluginPanelFromId(const std::string& panelId){
		if (m_LauncherMode || !m_PluginEditorHost)
			return;
		if (m_PanelRegistry.find(panelId) != m_PanelRegistry.end())
			return;
		if (!IsPluginPanelId(panelId) || !m_PluginEditorHost->HasPanel(panelId))
			return;
		auto panel = std::make_unique<PluginPanel>(*this, panelId);
		m_PanelRegistry.emplace(panelId, std::move(panel));
		if (std::find(m_Panels.begin(), m_Panels.end(), panelId) == m_Panels.end())
			m_Panels.push_back(panelId);
		if (m_LastFloatRects.find(panelId) == m_LastFloatRects.end())
			m_LastFloatRects[panelId] = Wui::WuiRect { 200.0f, 120.0f, 540.0f, 520.0f };
		if (!m_Layout.FindFloatMemory(panelId, nullptr))
			m_Layout.FloatMemory.push_back({ panelId, m_LastFloatRects[panelId] });
	}


void EditorShell::ClosePluginPanelsNotInRegistry(){
		if (m_LauncherMode || !m_PluginEditorHost)
			return;
		const auto pluginPanelGone = [this](const std::string& panelId)
		{
			return IsPluginPanelId(panelId) && !m_PluginEditorHost->HasPanel(panelId);
		};
		const auto isGone = [&pluginPanelGone](const std::string& panelId)
		{
			return pluginPanelGone(panelId);
		};

		std::vector<std::string> staleHosts;
		for (const std::unique_ptr<FloatWindowHost>& host : m_FloatHosts)
			for (const std::string& panelId : host->Panels())
				if (isGone(panelId) && std::find(staleHosts.begin(), staleHosts.end(), panelId)
					== staleHosts.end())
					staleHosts.push_back(panelId);
		for (const std::string& panelId : staleHosts)
		{
			if (!WorkspaceNativeWindow("main") && IndependentWindowCount() == 1)
				if (auto* window = FindFloatHost(panelId); window && window->Panels().size() == 1)
				{
					auto id = NextWorkspaceId("view");
					if (EnsureWorkspaceTool(id)) window->AddPanel(id);
				}
			RemoveWorkspacePage(panelId);
		}
		m_AttachedPanels.erase(std::remove_if(m_AttachedPanels.begin(), m_AttachedPanels.end(),
			[&isGone](const std::string& panelId) { return isGone(panelId); }), m_AttachedPanels.end());
		if (isGone(m_ActiveWindowTag))
			m_ActiveWindowTag.clear();
		m_Layout.Floating.erase(std::remove_if(m_Layout.Floating.begin(), m_Layout.Floating.end(),
			[&isGone](const Wui::DockFloat& entry) { return isGone(entry.Panel); }), m_Layout.Floating.end());
		m_Layout.FloatMemory.erase(std::remove_if(m_Layout.FloatMemory.begin(), m_Layout.FloatMemory.end(),
			[&isGone](const Wui::DockFloat& entry) { return isGone(entry.Panel); }), m_Layout.FloatMemory.end());
		m_Panels.erase(std::remove_if(m_Panels.begin(), m_Panels.end(),
			[&pluginPanelGone](const std::string& panelId) { return pluginPanelGone(panelId); }), m_Panels.end());
		std::vector<Wui::PanelId> dockedPanels;
		m_Layout.AllPanels(&dockedPanels);
		for (const Wui::PanelId& panelId : dockedPanels)
			if (isGone(panelId))
				m_Layout.RemoveTab(panelId);
		for (auto it = m_PanelRegistry.begin(); it != m_PanelRegistry.end(); )
		{
			if (pluginPanelGone(it->first))
			{
				ForgetPanelState(it->second.get());
				it = m_PanelRegistry.erase(it);
			}
			else
				++it;
		}
	}


void EditorShell::DrawPluginPanel(Wui::WuiContext& ctx, const Wui::WuiRect& rect, const std::string& panelId){
		Plugins::PluginManager* manager = GetPluginManager();
		if (!manager || !m_PluginEditorHost || !m_PluginEditorHost->HasPanel(panelId))
		{
			Label(ctx, { rect.X + 8.0f, rect.Y + 8.0f },
				Wui::Tr("panel.plugin.unavailable", "This plugin panel is no longer available."),
				m_Theme.TextMuted, m_Theme.FontSizeBody);
			return;
		}
		struct RestorePluginContext
		{
			Wui::WuiContext*& Context;
			Wui::WuiRect& Bounds;
			~RestorePluginContext() { Context = nullptr; Bounds = {}; }
		} restore { m_CurrentPluginContext, m_CurrentPluginPanelRect };
		m_CurrentPluginContext = &ctx;
		m_CurrentPluginPanelRect = rect;
		if (manager->RenderEditorPanel(panelId) != 0)
			WLD_CORE_WARN("[plugin] editor panel '{0}' draw failed", panelId);
	}


bool EditorShell::InvokePluginEditorCommand(const std::string& commandName, std::string* message){
		if (!m_PluginEditorHost)
		{
			if (message) *message = Wui::Tr("plugin.command.unavailable", "No editor command surface.");
			return false;
		}
		std::string error;
		if (!m_PluginEditorHost->InvokeEditorCommand(commandName, &error))
		{
			if (message) *message = error;
			return false;
		}
		if (message) *message = "invoked " + commandName;
		return true;
	}


void EditorShell::EnsurePrefabPanelFromId(const std::string& panelId){
		if (m_PanelRegistry.find(panelId) != m_PanelRegistry.end())
			return;
		if (panelId.compare(0, std::strlen(kPrefabPanelPrefix), kPrefabPanelPrefix) != 0)
			return;
		const std::string path = panelId.substr(std::strlen(kPrefabPanelPrefix));
		if (path.empty())
			return;
		auto panel = std::make_unique<PrefabPanel>(path);
		m_PanelRegistry.emplace(panelId, std::move(panel));
		if (std::find(m_Panels.begin(), m_Panels.end(), panelId) == m_Panels.end())
			m_Panels.push_back(panelId);
	}


void EditorShell::EnsureScriptPanelFromId(const std::string& panelId){
		if (m_PanelRegistry.find(panelId) != m_PanelRegistry.end())
			return;
		if (panelId.compare(0, std::strlen(kScriptPanelPrefix), kScriptPanelPrefix) != 0)
			return;
		const std::string path = panelId.substr(std::strlen(kScriptPanelPrefix));
		if (path.empty())
			return;
		auto panel = std::make_unique<ScriptEditorPanel>(path);
		m_PanelRegistry.emplace(panelId, std::move(panel));
		if (std::find(m_Panels.begin(), m_Panels.end(), panelId) == m_Panels.end())
			m_Panels.push_back(panelId);
		if (m_LastFloatRects.find(panelId) == m_LastFloatRects.end())
			m_LastFloatRects[panelId] = Wui::WuiRect { 220.0f, 150.0f, 900.0f, 620.0f };
		if (!m_Layout.FindFloatMemory(panelId, nullptr))
			m_Layout.FloatMemory.push_back({ panelId, m_LastFloatRects[panelId] });
	}


void EditorShell::OpenScriptEditor(const std::string& logicalPath){
		std::string normalized = logicalPath;
		std::replace(normalized.begin(), normalized.end(), '\\', '/');
		if (normalized.empty())
			return;
		if (std::find(m_PendingScriptOpen.begin(), m_PendingScriptOpen.end(), normalized) == m_PendingScriptOpen.end())
		{
			m_ScriptOrigins[normalized] = m_DrawingPanel.empty() ? m_AssetOrigin : m_DrawingPanel;
			m_PendingScriptOpen.push_back(std::move(normalized));
			WLD_CORE_INFO("[script-editor] open request deferred to frame boundary");
		}
	}


std::filesystem::path EditorShell::CurrentProjectRoot() const{
		std::error_code error;
		const std::filesystem::path root = World::Paths::ProjectDir();
		if (root.empty() || !std::filesystem::is_regular_file(root / "project.we.yaml", error))
			return {};
		return root;
	}


bool EditorShell::ResolveCppSourcePath(const std::string& path, std::filesystem::path& out, std::string* error) const{
		auto fail = [error](const std::string& text)
		{
			if (error)
				*error = text;
			return false;
		};
		std::string relative = path;
		constexpr const char* kModuleSourcePrefix = "module:";
		if (relative.rfind(kModuleSourcePrefix, 0) == 0)
			relative.erase(0, std::strlen(kModuleSourcePrefix));
		if (relative.empty())
			return fail("empty C++ source path");

		std::error_code fileError;
		const std::filesystem::path candidate(relative);
		if (candidate.is_absolute() || candidate.has_root_name())
		{
			if (std::filesystem::is_regular_file(candidate, fileError))
			{
				out = candidate;
				return true;
			}
			return fail("file not found: " + candidate.string());
		}

		const std::filesystem::path roots[] = {
			CurrentProjectRoot(),
			std::filesystem::path(WLD_REPO_ROOT),
			World::Paths::AssetRoot(),
		};
		std::string tried;
		for (const std::filesystem::path& root : roots)
		{
			if (root.empty())
				continue;
			const std::filesystem::path full = root / candidate;
			if (!tried.empty())
				tried += ", ";
			tried += full.string();
			if (std::filesystem::is_regular_file(full, fileError))
			{
				out = full;
				return true;
			}
		}
		return fail("C++ source not found: " + path + (tried.empty() ? "" : " (tried " + tried + ")"));
	}


void EditorShell::OpenInVisualStudioNow(const std::filesystem::path& absolute){
		std::string message;
		if (m_Editor.OpenInVisualStudio(absolute, &message))
		{
			PushNotice((Wui::GetLanguage().rfind("zh", 0) == 0 ? "已在 Visual Studio 打开 " : "Opened in Visual Studio ") + absolute.u8string());
			return;
		}
		if (FocusContentBrowserProjectSources())
		{
			if (auto* browser = dynamic_cast<ContentBrowserPanel*>(FindEditorPanel("content_browser")))
			{
				const auto relative = absolute.lexically_normal().lexically_relative(CurrentProjectRoot().lexically_normal());
				const auto root = !relative.empty() && _wcsicmp(relative.begin()->c_str(), L"plugins") == 0
					? ContentBrowserPanel::RootScope::ProjectPlugins : ContentBrowserPanel::RootScope::ProjectSources;
				browser->RevealPathInRoot(root, absolute);
			}
		}
		PushNotice(Wui::TrFormat("notice.vsopen.failed", "Could not open in Visual Studio: {reason}",
			{ { "reason", message.empty() ? absolute.u8string() : message + " · " + absolute.u8string() } }));
		WLD_CORE_WARN("[vsopen] open failed for '{0}': {1}", absolute.string(), message);
	}


void EditorShell::OpenScriptEditorNow(const std::string& logicalPath){
		std::string normalized = logicalPath;
		std::replace(normalized.begin(), normalized.end(), '\\', '/');
		if (normalized.empty())
			return;
		if (IsCppSourcePath(normalized))
		{
			std::filesystem::path resolved;
			std::string resolveError;
			if (ResolveCppSourcePath(normalized, resolved, &resolveError))
			{
				OpenInVisualStudioNow(resolved);
			}
			else
			{
				PushNotice(Wui::TrFormat("notice.vsopen.failed",
					"Could not open in Visual Studio: {reason}", { { "reason", resolveError } }));
				WLD_CORE_WARN("[vsopen] cannot resolve '{0}': {1}", normalized, resolveError);
			}
			return;
		}
		const std::string panelId = std::string(kScriptPanelPrefix) + normalized;
		EnsureScriptPanelFromId(panelId);

		const auto found = m_PanelRegistry.find(panelId);
		if (found != m_PanelRegistry.end() && found->second)
		{
			if (auto* scriptPanel = dynamic_cast<ScriptEditorPanel*>(found->second.get()))
			{
				if (!scriptPanel->IsDiskBacked())
					scriptPanel->LoadFromDisk();
			}
		}

		OpenPanelAttached(panelId);
	}


bool EditorShell::InterceptClothClose(const std::string& panel, bool wholeWindow, const std::function<void()>& resume)
{
	FloatWindowHost* window = FindFloatHost(panel);
	if (wholeWindow && window)
	{
		// An OS close concerns the whole tab group. After each confirmation
		// recheck the remaining tabs still hosted by that same window.
		auto continueClose = resume;
		if (!continueClose && !window->IsHidden() && window->Panels().size() > 1)
		{
			continueClose = [this, window, group = window->Panels()]
			{
				for (const auto& remaining : group)
					if (FindFloatHost(remaining) == window && !window->IsHidden())
					{
						CloseFloatWindow(remaining, true, m_Ctx);
						break;
					}
			};
		}
		if (!continueClose) continueClose = [this, panel] { CloseFloatWindow(panel, true, m_Ctx); };
		if (InterceptDrafts(window->Panels(), continueClose))
		{
			if (!window->IsHidden()) window->ShowWithoutActivation();
			return true;
		}
		for (const auto& id : window->Panels())
			if (InterceptClothClose(id, false, continueClose))
				return true;
		return false;
	}
	if (InterceptDrafts({panel}, resume ? resume : std::function<void()>([this, panel] { AiClosePanel(panel); })))
	{
		if (window && !window->IsHidden()) window->ShowWithoutActivation();
		return true;
	}
	if (panel.rfind(kUiThemePanelPrefix, 0) == 0)
	{
		const auto found = m_PanelRegistry.find(panel);
		auto* theme = found == m_PanelRegistry.end() ? nullptr : dynamic_cast<UiThemeEditorPanel*>(found->second.get());
		if (!theme || !theme->HasUnsavedChanges()) return false;
		if (m_ThemePendingClose.empty())
		{
			m_ThemePendingClose = panel;
			m_ThemeCloseResume = resume;
			m_ThemeCloseError.clear();
			if (auto* target = WorkspaceNativeWindow(DialogWindow())) target->Focus();
		}
		return true;
	}
	if (panel.rfind(kClothPanelPrefix, 0) != 0) return false;
	auto it = m_PanelRegistry.find(panel);
	if (it == m_PanelRegistry.end()) return false;
	auto* page = dynamic_cast<ClothAssetEditorPanel*>(it->second.get());
	if (!page) return false;
	page->RequestClose(resume);
	if (!page->HasUnsavedChanges()) return false;
	if (window && !window->IsHidden())
	{
		window->ShowWithoutActivation();
		window->ActivatePanel(panel);
		window->Focus();
	}
	else OpenPanelAttached(panel);
	return true;
}

bool EditorShell::InterceptClothExit(std::function<void()> resume)
{
	// Re-enter the original action after one document resolves. It guards
	// again, so multiple dirty tabs and edits made during a prompt are covered.
	if (!resume) resume = [this] { m_Editor.CloseAction(); };
	if (InterceptDrafts({}, resume)) return true;
	for (const auto& id : m_Panels)
		if ((id.rfind(kClothPanelPrefix, 0) == 0 || id.rfind(kUiThemePanelPrefix, 0) == 0) && InterceptClothClose(id, false, resume))
			return true;
	return false;
}

void EditorShell::UpdateClothDocuments()
{
	// Never detach or replace a page from its own render callback. A floating
	// host can still be presenting it and iterating over its tab list.
	for (const auto& id : m_Panels)
	{
		if (id.rfind(kClothPanelPrefix, 0) != 0) continue;
		const auto it = m_PanelRegistry.find(id);
		if (it == m_PanelRegistry.end()) continue;
		auto* page = dynamic_cast<ClothAssetEditorPanel*>(it->second.get());
		if (!page) continue;
		const auto action = page->TakeCompletion();
		if (action.Close)
		{
			CloseEditorPanel(id);
			if (!action.OpenCopy.empty()) OpenAsset(action.OpenCopy);
			if (action.Resume) action.Resume();
			return;
		}
		if (std::strcmp(PanelStateLabel(id), "hidden") == 0)
			page->ReleaseIfClean();
	}
}

void EditorShell::CloseEditorPanel(const std::string& panel){
		if (!m_Ctx || panel.empty())
			return;
		const auto id = !m_DrawingPanel.empty() && DocumentOf(m_DrawingPanel) == panel ? m_DrawingPanel : panel;
		auto key = WorkspaceOf(id);
		if (!key.empty()) m_WorkspaceActions.push_back([this, key, id] { RequestWorkspaceClose(key, id); });
	}


	//

PrefabPanel* EditorShell::PrefabPanelById(const std::string& panelId) const{
		const auto found = m_PanelRegistry.find(panelId);
		if (found == m_PanelRegistry.end())
			return nullptr;
		return dynamic_cast<PrefabPanel*>(found->second.get());
	}


bool EditorShell::InterceptPrefabUnsaved(const std::string& panelId, PrefabPendingAction action, const std::string& logicalPath){
		if (m_PrefabGuardBypass || panelId.empty())
			return false;
		PrefabPanel* panel = PrefabPanelById(panelId);
		if (!panel || panel->IsFullEdit() || !panel->HasUnsavedChanges())
			return false;
		if (m_PrefabPendingAction == action && m_PrefabPendingPanel == panelId)
			return true;
		m_PrefabPendingPanel = panelId;
		m_PrefabPendingLogical = logicalPath;
		m_PrefabPendingAction = action;
		if (FloatWindowHost* host = FindFloatHost(panelId); host && !host->IsHidden())
			host->ShowWithoutActivation();
		WLD_CORE_INFO("[prefab] '{0}' has unsaved edits: waiting for the discard confirmation", panelId);
		return true;
	}


void EditorShell::RunPendingPrefabAction(Wui::WuiContext& ctx){
		const std::string panel = m_PrefabPendingPanel;
		const std::string logical = m_PrefabPendingLogical;
		const PrefabPendingAction action = m_PrefabPendingAction;
		m_PrefabPendingPanel.clear();
		m_PrefabPendingLogical.clear();
		m_PrefabPendingAction = PrefabPendingAction::None;
		if (PrefabPanel* prefab = PrefabPanelById(panel))
			prefab->DiscardUnsavedChanges();
		m_PrefabGuardBypass = true;
		if (action == PrefabPendingAction::Close && !panel.empty())
			TogglePanel(ctx, panel);
		else if (action == PrefabPendingAction::OpenDocument && !logical.empty())
			m_Editor.OpenPrefab(logical);
		m_PrefabGuardBypass = false;
	}


void EditorShell::DrawPrefabUnsavedModal(Wui::WuiContext& ctx){
		const Wui::WuiId modalId = Wui::HashId("modal.prefab.unsaved");
		if (m_PrefabPendingAction != PrefabPendingAction::None)
			ctx.SetModal(modalId);
		else if (ctx.Modal() == modalId)
			ctx.ClearModal();

		Wui::WuiRect panel;
		bool escapePressed = false;
		Wui::ModalFrameDesc frameDesc;
		frameDesc.Id = modalId;
		frameDesc.Title = Wui::Tr("modal.prefab.unsaved.title", "Unsaved Prefab Changes");
		frameDesc.Size = { 500.0f, 160.0f };
		if (!Wui::BeginModalFrame(ctx, frameDesc, &panel, &escapePressed, m_Theme))
			return;
		const bool opening = m_PrefabPendingAction == PrefabPendingAction::OpenDocument;
		Label(ctx, { panel.X + 16.0f, panel.Y + 44.0f }, opening
				? Wui::Tr("modal.prefab.unsaved.line1_open", "The full editor loads this asset from disk.")
				: Wui::Tr("modal.prefab.unsaved.line1_close", "This window has unsaved prefab edits."),
			m_Theme.Text, 14.0f);
		Label(ctx, { panel.X + 16.0f, panel.Y + 64.0f }, opening
				? Wui::Tr("modal.prefab.unsaved.line2_open", "Continuing discards the edits made in this window.")
				: Wui::Tr("modal.prefab.unsaved.line2_close", "Closing discards them; Save writes them into the asset."),
			m_Theme.Text, 14.0f);
		Label(ctx, { panel.X + 16.0f, panel.Y + 86.0f }, m_PrefabPendingPanel, m_Theme.TextMuted, 12.0f);
		const std::string discardLabel = Wui::Tr("modal.prefab.unsaved.discard", "Discard");
		const std::string cancelLabel = Wui::Tr("modal.prefab.unsaved.cancel", "Cancel");
		const Wui::WuiId discardId = Wui::HashId("modal.prefab.unsaved.discard");
		const Wui::WuiId cancelId = Wui::HashId("modal.prefab.unsaved.cancel");
		const float buttonGap = 8.0f;
		const float available = std::max(80.0f, panel.W - Wui::ModalFooterPadding * 2.0f);
		const float buttonWidth = std::clamp((available - buttonGap) * 0.5f, 48.0f, 240.0f);
		const float rowWidth = buttonWidth * 2.0f + buttonGap;
		const float buttonX = panel.X + (panel.W - rowWidth) * 0.5f;
		const float buttonY = panel.Y + panel.H - Wui::ModalFooterPadding - Wui::ModalFooterHeight;
		const Wui::WuiRect discardRect { buttonX, buttonY, buttonWidth, Wui::ModalFooterHeight };
		const Wui::WuiRect cancelRect { buttonX + buttonWidth + buttonGap, buttonY, buttonWidth,
			Wui::ModalFooterHeight };
		const auto registerButton = [&ctx](Wui::WuiId id, const Wui::WuiRect& rect, const std::string& label)
		{
			Wui::WuiAccessNode node;
			node.Id = id;
			node.Window = ctx.WindowKey();
			node.Panel = "shell";
			node.Kind = "button";
			node.Label = label;
			node.Rect = rect;
			node.Enabled = true;
			node.Visible = true;
			node.Interactive = true;
			Wui::WuiAccessibility::Get().Register(node);
		};
		registerButton(discardId, discardRect, discardLabel);
		registerButton(cancelId, cancelRect, cancelLabel);
		const bool discardClicked = Wui::Button(ctx, discardId, discardRect, discardLabel, m_Theme);
		const bool cancelClicked = Wui::Button(ctx, cancelId, cancelRect, cancelLabel, m_Theme);
		if (discardClicked)
		{
			RunPendingPrefabAction(ctx);
		}
		else if (cancelClicked || escapePressed)
		{
			m_PrefabPendingPanel.clear();
			m_PrefabPendingLogical.clear();
			m_PrefabPendingAction = PrefabPendingAction::None;
		}
		Wui::EndModalFrame(ctx);
	}


bool EditorShell::ExternalSceneChanged() const{
		return m_Editor.ExternalSceneChanged();
	}


void EditorShell::ReopenExternalScene(){
		m_Editor.ReopenExternalScene();
	}


bool EditorShell::InstantiateModelFile(const std::string& logicalPath, std::string* message){
		return m_Editor.InstantiateModelFile(logicalPath, message);
	}


bool EditorShell::SaveProjectRenderSettings(const Asset::RenderingSettings& settings, std::string* message){
		std::filesystem::path manifestPath;
		if (!Asset::ProjectManifest::Locate(std::filesystem::current_path(), &manifestPath))
		{
			if (message) *message = "project.we.yaml not found (no manifest in working directory)";
			return false;
		}
		Asset::ProjectManifest manifest;
		std::string error;
		if (!Asset::ProjectManifest::Load(manifestPath, &manifest, &error))
		{
			if (message) *message = "Failed to read manifest: " + error;
			return false;
		}
		manifest.Rendering = settings;
		if (!Asset::ProjectManifest::Save(manifestPath, manifest, &error))
		{
			if (message) *message = "Failed to write manifest: " + error;
			return false;
		}
		if (message)
			*message = "Saved rendering settings to " + manifestPath.filename().string();
		return true;
	}


bool EditorShell::SaveProjectPhysicsSettings(const Asset::PhysicsSettingsData& settings, std::string* message){
		std::filesystem::path manifestPath;
		if (!Asset::ProjectManifest::Locate(std::filesystem::current_path(), &manifestPath))
		{
			if (message) *message = "project.we.yaml not found (no manifest in working directory)";
			return false;
		}
		Asset::ProjectManifest manifest;
		std::string error;
		if (!Asset::ProjectManifest::Load(manifestPath, &manifest, &error))
		{
			if (message) *message = "Failed to read manifest: " + error;
			return false;
		}
		manifest.Physics = settings;
		if (!Asset::ProjectManifest::Save(manifestPath, manifest, &error))
		{
			if (message) *message = "Failed to write manifest: " + error;
			return false;
		}
		if (message)
			*message = "Saved physics settings to " + manifestPath.filename().string();
		return true;
	}


bool EditorShell::SaveProjectStreamingSettings(const Asset::StreamingSettings& settings, std::string* message){
		std::filesystem::path manifestPath;
		if (!Asset::ProjectManifest::Locate(std::filesystem::current_path(), &manifestPath))
		{
			if (message) *message = "project.we.yaml not found (no manifest in working directory)";
			return false;
		}
		Asset::ProjectManifest manifest;
		std::string error;
		if (!Asset::ProjectManifest::Load(manifestPath, &manifest, &error))
		{
			if (message) *message = "Failed to read manifest: " + error;
			return false;
		}
		manifest.Streaming = settings;
		if (!Asset::ProjectManifest::Save(manifestPath, manifest, &error))
		{
			if (message) *message = "Failed to write manifest: " + error;
			return false;
		}
		if (message)
			*message = "Saved streaming and spatial partition settings to " + manifestPath.filename().string();
		return true;
	}


bool EditorShell::SaveProjectImportDefaults(const Asset::ModelImportSettings& settings, std::string* message){
		std::filesystem::path manifestPath;
		if (!Asset::ProjectManifest::Locate(std::filesystem::current_path(), &manifestPath))
		{
			if (message) *message = "project.we.yaml not found (no manifest in working directory)";
			return false;
		}
		Asset::ProjectManifest manifest;
		manifest.ImportDefaults = settings;
		auto* panel = dynamic_cast<SettingsPanel*>(FindEditorPanel("settings"));
		std::string error;
		if (!panel || !panel->CommitManifest(manifestPath, true, manifest, error))
		{
			if (message) *message = "Failed to write manifest: " + (panel ? error : "no active settings document");
			return false;
		}
		Asset::ModelImportSettings::SetProjectDefaults(manifest.ImportDefaults);
		if (message)
			*message = "Saved import defaults to " + manifestPath.filename().string();
		return true;
	}


bool EditorShell::SaveProjectStartupSettings(const std::string& renderer, const std::string& startScene, const std::string& contentRoot, std::string* message){
		std::filesystem::path manifestPath;
		if (!Asset::ProjectManifest::Locate(std::filesystem::current_path(), &manifestPath))
		{
			if (message) *message = "project.we.yaml not found (no manifest in working directory)";
			return false;
		}
		Asset::ProjectManifest manifest;
		std::string error;
		if (!Asset::ProjectManifest::Load(manifestPath, &manifest, &error))
		{
			if (message) *message = "Failed to read manifest: " + error;
			return false;
		}
		if (!renderer.empty())
			manifest.Renderer = renderer;
		manifest.StartScene = startScene;
		if (!contentRoot.empty())
			manifest.ContentRoot = contentRoot;
		if (!Asset::ProjectManifest::Save(manifestPath, manifest, &error))
		{
			if (message) *message = "Failed to write manifest: " + error;
			return false;
		}
		if (message)
			*message = "Saved startup item to " + manifestPath.filename().string();
		return true;
	}


std::vector<std::string> EditorShell::ListProjectScenes(){
		std::vector<std::string> scenes;
		std::filesystem::path manifestPath;
		if (!Asset::ProjectManifest::Locate(std::filesystem::current_path(), &manifestPath))
			return scenes;
		Asset::ProjectManifest manifest;
		std::string error;
		if (!Asset::ProjectManifest::Load(manifestPath, &manifest, &error))
			return scenes;
		const std::filesystem::path root = manifest.ResolveContentRoot(manifestPath);
		std::error_code code;
		for (const std::filesystem::directory_entry& entry :
			std::filesystem::recursive_directory_iterator(root, code))
		{
			if (code)
				break;
			if (!entry.is_regular_file(code) || entry.path().extension() != ".wlevel")
				continue;
			scenes.push_back(std::filesystem::relative(entry.path(), root, code).generic_string());
		}
		std::sort(scenes.begin(), scenes.end());
		return scenes;
	}


void EditorShell::ApplyProjectRendererChange(const std::string& renderer){
		m_Editor.ApplyRendererChange(renderer);
	}


bool EditorShell::SaveProjectPackages(const std::vector<std::string>& packages, std::string* message){
		std::filesystem::path manifestPath;
		if (!Asset::ProjectManifest::Locate(std::filesystem::current_path(), &manifestPath))
		{
			if (message) *message = "project.we.yaml not found (no manifest in working directory)";
			return false;
		}
		Asset::ProjectManifest manifest;
		std::string error;
		if (!Asset::ProjectManifest::Load(manifestPath, &manifest, &error))
		{
			if (message) *message = "Failed to read manifest: " + error;
			return false;
		}
		manifest.Packages = packages;
		if (!Asset::ProjectManifest::Save(manifestPath, manifest, &error))
		{
			if (message) *message = "Failed to write manifest: " + error;
			return false;
		}
		if (message)
			*message = "Saved distribution package list (" + std::to_string(packages.size()) + " items)";
		return true;
	}


std::vector<PanelHost::DiscoveredPluginSummary> EditorShell::ListDiscoveredPlugins() const{
		std::vector<DiscoveredPluginSummary> result;
		const Plugins::PluginManager* manager = GetPluginManager();
		if (!manager)
			return result;
		for (const Plugins::PluginEntry& entry : manager->Entries())
		{
			DiscoveredPluginSummary item;
			item.Id = entry.Manifest.Id;
			item.Name = entry.Manifest.Name;
			item.IsEngineScope = (entry.Manifest.Scope == Plugins::PluginScope::Engine);
			result.push_back(std::move(item));
		}
		return result;
	}


bool EditorShell::LoadProjectManifest(Asset::ProjectManifest* out, std::string* message){
		if (!out)
		{
			if (message) *message = "manifest output pointer is null";
			return false;
		}
		std::filesystem::path manifestPath;
		if (!Asset::ProjectManifest::Locate(std::filesystem::current_path(), &manifestPath))
		{
			if (message) *message = "project.we.yaml not found (no manifest in working directory)";
			return false;
		}
		std::string error;
		if (!Asset::ProjectManifest::Load(manifestPath, out, &error))
		{
			if (message) *message = "Failed to read manifest: " + error;
			return false;
		}
		return true;
	}


bool EditorShell::SaveProjectSettingsSnapshot(const Asset::ProjectManifest& settings, std::string* message){
		std::filesystem::path manifestPath;
		if (!Asset::ProjectManifest::Locate(std::filesystem::current_path(), &manifestPath))
		{
			if (message) *message = "project.we.yaml not found (no manifest in working directory)";
			return false;
		}
		Asset::ProjectManifest manifest = settings;
		auto* panel = dynamic_cast<SettingsPanel*>(FindEditorPanel("settings"));
		std::string error;
		if (!panel || !panel->CommitManifest(manifestPath, false, manifest, error))
		{
			if (message) *message = "Failed to write manifest: " + (panel ? error : "no active settings document");
			return false;
		}
		PhysicsSettings::Apply(manifest);
		RenderSettings::Apply(manifest);
		StreamingSettings::Apply(manifest);
		InputSettings::Apply(manifest);
		AudioSettings::Apply(manifest);
		NavigationSettings::Apply(manifest);
		ScriptingSettings::Apply(manifest);
		const std::string editorLangBefore = Wui::GetLanguage();
		LocalizationSettings::Apply(manifest);
		std::error_code prefsEc;
		if (!Editor::EditorPreferences::Get().Path().empty() &&
			std::filesystem::is_regular_file(Editor::EditorPreferences::Get().Path(), prefsEc) &&
			!editorLangBefore.empty() &&
			Wui::GetLanguage() != editorLangBefore)
		{
			Wui::SetLanguage(editorLangBefore);
		}
		if (message)
			*message = "Saved project settings to " + manifestPath.filename().string();
		return true;
	}


bool EditorShell::ImportModelFile(const std::string& sourcePath, std::string* message, std::string* outLogicalModel){
		return m_Editor.ImportModelFile(sourcePath, message, outLogicalModel);
	}


bool EditorShell::ImportModelFileTo(const std::string& sourcePath, const std::string& destinationLogicalDir, std::string* message, std::string* outLogicalModel){
		return m_Editor.ImportModelFile(sourcePath, message, outLogicalModel, destinationLogicalDir);
	}


bool EditorShell::RequestImportModelFileToAsync(const std::string& sourcePath,
		const std::string& destinationLogicalDir,
		const std::filesystem::path& outputRoot,
		bool engineContent,
		std::string* message,
		bool removeSourceOnSuccess){
		std::string status;
		const bool started = m_Editor.StartImportModelFileAsync(
			sourcePath, destinationLogicalDir, outputRoot, engineContent, &status, removeSourceOnSuccess);
		if (message)
			*message = status;
		if (!status.empty())
			Notify(status);
		return started;
	}


void EditorShell::OnAsyncModelImportCompleted(bool success, const std::string& message,
		const std::filesystem::path& outputRoot, const std::string& logicalModel,
		bool engineContent){
		if (!message.empty())
			Notify(message);
		if (!success)
			return;
		(void)engineContent;
		if (const auto browserFound = m_PanelRegistry.find("content_browser");
			browserFound != m_PanelRegistry.end())
		{
			if (auto* browser = dynamic_cast<ContentBrowserPanel*>(browserFound->second.get()))
				browser->OnAsyncModelImportCompleted(outputRoot, logicalModel);
		}
		if (!logicalModel.empty())
			OpenModelPreview(logicalModel);
	}


std::string EditorShell::EditingPanelId() const{
		for (const auto& host : m_FloatHosts)
			if (host && !host->IsHidden() && host->IsFocused()) return host->ActivePanel();
		if (!m_ActiveWindowTag.empty()) return m_ActiveWindowTag;
		const auto& text = Wui::WuiTextFocus::Get();
		if (text.Window() == "main" && !text.Panel().empty() && m_Layout.IsActive(text.Panel()))
			return text.Panel();
		if (m_Layout.IsActive(m_LastEditingPanel)) return m_LastEditingPanel;
		return {};
	}


bool EditorShell::UsesSceneHistory(const std::string& panel){
		return panel.rfind("view#", 0) == 0 || panel.rfind("hierarchy#", 0) == 0 || panel.rfind("properties#", 0) == 0 ||
			panel == "view" || panel == "hierarchy" || panel == "properties" ||
			panel == "levels" || panel == "data_layers" ||
			panel == "terrain_editor" || panel == "foliage_editor" || panel == "pcg_editor" ||
			panel == "navmesh" || panel == "physicspainter";
	}


EditorPanel* EditorShell::FocusedPanel(){
		const auto found = m_PanelRegistry.find(EditingPanelId());
		return found == m_PanelRegistry.end() ? nullptr : found->second.get();
	}


void EditorShell::DockBackIndependentWindow(const std::string& panel){
		FloatWindowHost* host = FindFloatHost(panel);
		if (!host)
			return;
		const std::vector<std::string> panels = host->Panels();
		const Wui::WuiRect rect = host->ScreenRect();
		for (const std::string& id : panels)
			m_LastFloatRects[id] = rect;
		if (m_Ctx)
			for (const auto& id : panels) MovePanelState(id, *m_Ctx);
		for (auto it = panels.rbegin(); it != panels.rend(); ++it) host->RemovePanel(*it);
		host->SetHidden(true);

		const Wui::PanelId anchor = m_Layout.FirstPanel();
		for (const std::string& id : panels)
		{
			if (!anchor.empty() && m_Layout.DockFloating(id, anchor, Wui::DropZone::Center))
				WLD_CORE_INFO("Independent window docked back: {0}", id);
			else
				m_Layout.CloseFloating(id);
		}
	}


void EditorShell::AttachIndependentWindowToSlot(const std::string& panel){
		FloatWindowHost* host = FindFloatHost(panel);
		if (!host)
			return;
		if (!IsIndependentPanel(panel))
		{
			WLD_CORE_INFO("[float] panel '{0}' is a docked panel; attach ignored", panel);
			return;
		}
		const std::vector<std::string> panels = host->Panels();
		const Wui::WuiRect rect = host->ScreenRect();
		for (const std::string& id : panels)
		{
			m_LastFloatRects[id] = rect;
			if (m_Ctx) MovePanelState(id, *m_Ctx);
			if (auto* entry = m_Layout.FindFloat(id)) entry->Rect = rect;
			if (std::find(m_AttachedPanels.begin(), m_AttachedPanels.end(), id) == m_AttachedPanels.end())
				m_AttachedPanels.push_back(id);
		}
		for (auto it = panels.rbegin(); it != panels.rend(); ++it) host->RemovePanel(*it);
		host->SetHidden(true);
		m_ActiveWindowTag = panel;
		WLD_CORE_INFO("Independent window attached as switch tab: {0} (still in dock tree: {1})",
			panel, m_Layout.Contains(panel) ? "yes" : "no");

		m_AttachSlotHighlight = false;
		m_DragPanel.clear();
		m_MovingFloat.clear();
		m_TabDragPanel.clear();
		m_LastDragPos = { 0, 0 };
		m_AttachCooldownFrames = 45;
		WLD_CORE_INFO("Independent window attached to slot: {0} ({1} panels)", panel, panels.size());
		SaveLayout();
	}


void EditorShell::HideFloatPanel(const std::string& panel, Wui::WuiContext* ctx){
		if (InterceptClothClose(panel, false) || InterceptPrefabUnsaved(panel, PrefabPendingAction::Close))
			return;
		const std::string before = m_Layout.Serialize();
		if (FloatWindowHost* host = FindFloatHost(panel))
		{
			const Wui::WuiRect rect = host->ScreenRect();
			if (Wui::DockFloat* entry = m_Layout.FindFloat(panel))
				entry->Rect = rect;
			m_LastFloatRects[panel] = rect;
			// Removing the owner of a multi-tab window remounts its input context.
			if (m_Ctx)
				for (const auto& id : host->Panels()) MovePanelState(id, *m_Ctx);
			host->RemovePanel(panel);
			if (host->Empty())
				host->SetHidden(true);
			else if (m_Ctx)
				for (const auto& id : host->Panels()) MovePanelState(id, host->Context());
		}
		m_LastFloatScreenRects.erase(panel);
		const bool changed = IsIndependentPanel(panel)
			? m_Layout.CloseFloating(panel)
			: DockPanelBackToTree(panel);
		if (changed && ctx)
			RecordDockChange(*ctx, "hide", panel, before);
	}


void EditorShell::CloseFloatWindow(const std::string& panel, bool recordChange, Wui::WuiContext* ctx){
		if (InterceptClothClose(panel, true) || InterceptPrefabUnsaved(panel, PrefabPendingAction::Close))
			return;
		const std::string before = m_Layout.Serialize();
		FloatWindowHost* host = FindFloatHost(panel);
		if (!host)
		{
			if (m_Layout.CloseFloating(panel) && recordChange && ctx)
				RecordDockChange(*ctx, "hide", panel, before);
			if (!IsIndependentPanel(panel))
				DockPanelBackToTree(panel);
			return;
		}
		const std::vector<std::string> panels = host->Panels();
		for (const auto& id : panels)
			if (id != panel && (InterceptClothClose(id, true) || InterceptPrefabUnsaved(id, PrefabPendingAction::Close))) return;
		const Wui::WuiRect rect = host->ScreenRect();
		if (m_Ctx)
			for (const auto& id : panels) MovePanelState(id, *m_Ctx);
		for (auto it = panels.rbegin(); it != panels.rend(); ++it) host->RemovePanel(*it);
		host->SetHidden(true);
		bool changed = false;
		for (const std::string& id : panels)
		{
			if (Wui::DockFloat* entry = m_Layout.FindFloat(id))
				entry->Rect = rect;
			if (IsIndependentPanel(id))
			{
				m_LastFloatRects[id] = rect;
				changed = m_Layout.CloseFloating(id) || changed;
			}
			else
			{
				changed = DockPanelBackToTree(id) || changed;
			}
		}
		if (changed && recordChange && ctx)
			RecordDockChange(*ctx, "hide", panel, before);
	}


float EditorShell::CurrentMenuBarHeight() const
{
		if (m_ActiveWindowTag.empty() || m_ActiveWindowTag == "ui_designer")
			return 26.0f;
		const auto found = m_PanelRegistry.find(m_ActiveWindowTag);
		if (found != m_PanelRegistry.end() && found->second && found->second->HasPanelMenuBar())
			return 26.0f;
		return 0.0f;
}


void EditorShell::DrawMenuBar(Wui::WuiContext& ctx){
		const glm::vec2 viewport = ctx.ViewportSize();

		if (!m_ActiveWindowTag.empty() && m_ActiveWindowTag != "ui_designer")
		{
			// A document can be activated while the workbench menu is still open.
			// Release only that popup so it cannot consume the document's input.
			if (m_OpenMenu)
			{
				ctx.ClosePopup(m_OpenMenu);
				m_OpenMenu = 0;
				m_MenuScrollY = 0.0f;
				m_ActiveMenuSubmenu.clear();
			}
			const auto found = m_PanelRegistry.find(m_ActiveWindowTag);
			if (found != m_PanelRegistry.end() && found->second && found->second->HasPanelMenuBar())
				found->second->DrawPanelMenuBar(ctx, { 0.0f, m_AttachBarHeight, viewport.x, 26.0f }, *this);
			return;
		}

		// Clicking the main menu can transfer OS focus from a floating document
		// before its command is selected. Keep the last editing target for the menu.
		if (!m_OpenMenu && !(ctx.Input().MousePos.y < m_AttachBarHeight + CurrentMenuBarHeight() &&
			(ctx.Input().MouseDown[0] || ctx.Input().MouseReleased[0] || ctx.Input().MouseClicked[0])))
			m_MenuEditingPanel = EditingPanelId();

		struct MenuEntry
		{
			std::string Label;
			bool Checked = false;
			std::function<void()> Action;
			bool Header = false;
			std::string Tooltip;
			Wui::WuiId ExplicitId = 0;
			bool Enabled = true;
			std::vector<MenuEntry> SubEntries = {};
			bool Checkable = false;
		};

		auto makeToggle = [](std::string label, bool checked, std::function<void()> action,
			std::string tooltip = {}, Wui::WuiId explicitId = 0)
		{
			MenuEntry entry;
			entry.Label = std::move(label);
			entry.Checked = checked;
			entry.Action = std::move(action);
			entry.Tooltip = std::move(tooltip);
			entry.ExplicitId = explicitId;
			entry.Checkable = true;
			return entry;
		};

		const Wui::WuiId menuFile = Wui::HashId("menu.file");
		const Wui::WuiId menuEdit = Wui::HashId("menu.edit");
		const Wui::WuiId menuWindow = Wui::HashId("menu.window");
		const Wui::WuiId menuRun = Wui::HashId("menu.run");
		const Wui::WuiId menuTools = Wui::HashId("menu.tools");
		if (!m_MenuBar)
		{
			m_MenuBar = std::make_shared<Wui::WuiBox>();
			m_MenuBar->Direction = Wui::WuiDirection::Row;
			m_MenuBar->Gap = 4;
			m_FileButton = std::make_shared<Wui::WuiButton>();
			m_FileButton->SetId(menuFile);
			m_FileButton->Label = Wui::Tr("menu.file", "File");
			m_FileButton->OnClick = [this, menuFile]
				{
					const bool opening = m_OpenMenu != menuFile;
					m_OpenMenu = opening ? menuFile : 0;
					m_MenuScrollY = 0.0f;
					m_ActiveMenuSubmenu.clear();
					if (opening)
					{
						m_Ctx->CloseAllPopups();
						m_MenuHeaderRect = m_FileButton->Rect();
						m_Ctx->OpenPopup(menuFile);
					}
					else
						m_Ctx->ClosePopup(menuFile);
				};
			m_MenuBar->Add(m_FileButton, { 60, 60, 0, 22, 0 });
			m_EditButton = std::make_shared<Wui::WuiButton>();
			m_EditButton->SetId(menuEdit);
			m_EditButton->Label = Wui::Tr("menu.edit", "Edit");
			m_EditButton->OnClick = [this, menuEdit]
				{
					const bool opening = m_OpenMenu != menuEdit;
					m_OpenMenu = opening ? menuEdit : 0;
					m_MenuScrollY = 0.0f;
					m_ActiveMenuSubmenu.clear();
					if (opening)
					{
						m_Ctx->CloseAllPopups();
						m_MenuHeaderRect = m_EditButton->Rect();
						m_Ctx->OpenPopup(menuEdit);
					}
					else
						m_Ctx->ClosePopup(menuEdit);
				};
			m_MenuBar->Add(m_EditButton, { 60, 60, 0, 22, 0 });
			m_WindowButton = std::make_shared<Wui::WuiButton>();
			m_WindowButton->SetId(menuWindow);
			m_WindowButton->Label = Wui::Tr("menu.window", "Window");
			m_WindowButton->OnClick = [this, menuWindow]
				{
					const bool opening = m_OpenMenu != menuWindow;
					m_OpenMenu = opening ? menuWindow : 0;
					m_MenuScrollY = 0.0f;
					m_ActiveMenuSubmenu.clear();
					if (opening)
					{
						m_Ctx->CloseAllPopups();
						m_MenuHeaderRect = m_WindowButton->Rect();
						m_Ctx->OpenPopup(menuWindow);
					}
					else
						m_Ctx->ClosePopup(menuWindow);
				};
			m_MenuBar->Add(m_WindowButton, { 78, 78, 0, 22, 0 });
			const Wui::WuiId menuAudio = Wui::HashId("menu.audio");
			m_AudioButton = std::make_shared<Wui::WuiButton>();
			m_AudioButton->SetId(menuAudio);
			m_AudioButton->Label = Wui::Tr("menu.audio", "Audio");
			m_AudioButton->OnClick = [this, menuAudio]
				{
					const bool opening = m_OpenMenu != menuAudio;
					m_OpenMenu = opening ? menuAudio : 0;
					m_MenuScrollY = 0.0f;
					m_ActiveMenuSubmenu.clear();
					if (opening)
					{
						m_Ctx->CloseAllPopups();
						m_MenuHeaderRect = m_AudioButton->Rect();
						m_Ctx->OpenPopup(menuAudio);
					}
					else
						m_Ctx->ClosePopup(menuAudio);
				};
						m_MenuBar->Add(m_AudioButton, { 64, 64, 0, 22, 0 });
			m_ToolsButton = std::make_shared<Wui::WuiButton>();
			m_ToolsButton->SetId(menuTools);
			m_ToolsButton->Label = Wui::Tr("menu.tools", "Tools");
			m_ToolsButton->OnClick = [this, menuTools]
				{
					const bool opening = m_OpenMenu != menuTools;
					m_OpenMenu = opening ? menuTools : 0;
					m_MenuScrollY = 0.0f;
					m_ActiveMenuSubmenu.clear();
					if (opening)
					{
						m_Ctx->CloseAllPopups();
						m_MenuHeaderRect = m_ToolsButton->Rect();
						m_Ctx->OpenPopup(menuTools);
					}
					else
						m_Ctx->ClosePopup(menuTools);
				};
			m_MenuBar->Add(m_ToolsButton, { 64, 64, 0, 22, 0 });
			m_RunButton = std::make_shared<Wui::WuiButton>();
			m_RunButton->SetId(menuRun);
			m_RunButton->Label = Wui::Tr("menu.run", "Run");
			m_RunButton->OnClick = [this, menuRun]
				{
					const bool opening = m_OpenMenu != menuRun;
					m_OpenMenu = opening ? menuRun : 0;
					m_MenuScrollY = 0.0f;
					m_ActiveMenuSubmenu.clear();
					if (opening)
					{
						m_Ctx->CloseAllPopups();
						m_MenuHeaderRect = m_RunButton->Rect();
						m_Ctx->OpenPopup(menuRun);
					}
					else
						m_Ctx->ClosePopup(menuRun);
				};
			m_MenuBar->Add(m_RunButton, { 64, 64, 0, 22, 0 });
		}

		// Refresh labels every frame so a live language switch updates the menu bar.
		m_FileButton->Label = Wui::Tr("menu.file", "File");
		m_EditButton->Label = Wui::Tr("menu.edit", "Edit");
		m_WindowButton->Label = Wui::Tr("menu.window", "Window");
		m_AudioButton->Label = Wui::Tr("menu.audio", "Audio");
		m_ToolsButton->Label = Wui::Tr("menu.tools", "Tools");
		m_RunButton->Label = Wui::Tr("menu.run", "Run");

		Wui::PanelBackground(ctx, { 0, 26, viewport.x, 26 }, m_Theme.PanelHeader);
		Wui::WuiAccessibility::Get().SetPanel("shell");
		ctx.SetPanelId("shell");
		Wui::LayoutWidgetTree(m_MenuBar, { 8, 28, viewport.x - 16, 22 });
		Wui::WuiPaintContext paint(ctx);
		m_MenuBar->Paint(paint);

		if (m_OpenMenu != 0 && !ctx.IsPopupOpen(m_OpenMenu))
			m_OpenMenu = 0;
		// Paint the headers first so the opening click is processed this frame.
		// Collapsed menus have no items to draw or register for accessibility.
		if (m_OpenMenu == 0)
			return;

		auto drawMenu = [&](const Wui::WuiId menuId, const std::string& menuIdName, const std::vector<MenuEntry>& entries)
		{
			if (ctx.IsPopupOpen(menuId))
			{
				ctx.PushOverlay();
				std::vector<Wui::WuiDrawCommand>& menuOverlay = ctx.Commands();
				const size_t menuCommandMark = menuOverlay.size();

				// Single column layout with scrolling support: clean vertical layout, never split into two columns
				const glm::vec2 vSize = ctx.ViewportSize();
				float colWidth = 270.0f;
				for (const MenuEntry& entry : entries)
				{
					if (entry.Header)
						continue;
					const float reserved = entry.Checkable ? 42.0f : 22.0f;
					colWidth = std::max(colWidth, ctx.MeasureTextWidth(entry.Label, 15.0f) + reserved);
				}
				colWidth = std::min(colWidth, std::max(270.0f, vSize.x - 24.0f));
				const float totalW = colWidth + 8.0f;
				const float contentH = static_cast<float>(entries.size() * 22 + 8);

				float panelX = m_MenuHeaderRect.X;
				float panelY = m_MenuHeaderRect.Y + m_MenuHeaderRect.H + 2.0f;
				if (panelX + totalW > vSize.x - 8.0f)
					panelX = std::max(4.0f, vSize.x - totalW - 8.0f);
				if (panelY > vSize.y - 120.0f)
					panelY = std::max(4.0f, vSize.y - 120.0f);

				const float maxAvailableH = std::max(120.0f, vSize.y - panelY - 8.0f);
				const bool needsScroll = (contentH > maxAvailableH);
				const float totalH = needsScroll ? maxAvailableH : contentH;

				const Wui::WuiRect panel { panelX, panelY, totalW, totalH };
				DrawPanelSurface(ctx, panel, m_Theme);
				ctx.RegisterOverlayRect(panel);

				const glm::vec2 mousePos = ctx.Input().MousePos;
				if (needsScroll && ctx.HitTestRaw(panel, mousePos))
				{
					m_MenuScrollY -= ctx.Input().Wheel * 40.0f;
					const float maxScroll = std::max(0.0f, contentH - totalH);
					m_MenuScrollY = std::max(0.0f, std::min(m_MenuScrollY, maxScroll));
				}
				else if (!needsScroll)
				{
					m_MenuScrollY = 0.0f;
				}

				Wui::WuiRect activeSubmenuParentRow {};
				const std::vector<MenuEntry>* activeSubEntries = nullptr;
				std::string activeSubmenuKey;

				if (needsScroll)
				{
					const Wui::WuiRect clipRect { panel.X + 2.0f, panel.Y + 2.0f, panel.W - 4.0f, panel.H - 4.0f };
					ctx.Commands().push_back({ Wui::WuiDrawKind::ClipPush, clipRect, m_Theme.PanelBg });
					ctx.PushClipRect(clipRect);
				}

				for (size_t i = 0; i < entries.size(); ++i)
				{
					const float itemY = panel.Y + 4.0f + static_cast<float>(i) * 22.0f - m_MenuScrollY;
					if (itemY + 22.0f < panel.Y - 10.0f || itemY > panel.Y + panel.H + 10.0f)
						continue;

					const Wui::WuiRect item { panel.X + 4.0f, itemY, colWidth - 8.0f, 22.0f };

					if (entries[i].Header)
					{
						if (entries[i].Label == "---")
						{
							Wui::PanelBackground(ctx, { item.X + 4.0f, item.Y + 10.0f, item.W - 8.0f, 1.0f }, m_Theme.Border, 0.0f);
						}
						else
						{
							Label(ctx, { item.X + 4.0f, item.Y + 4.0f }, entries[i].Label, m_Theme.TextMuted, 12.0f);
							Wui::WuiAccessNode node;
							node.Id = entries[i].ExplicitId != 0
								? entries[i].ExplicitId
								: Wui::HashId((menuIdName + ".header." + std::to_string(i)).c_str());
							node.Window = Wui::WuiAccessibility::Get().CurrentWindow();
							node.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
							node.Kind = "menu-header";
							node.Label = entries[i].Label;
							node.Rect = item;
							node.Enabled = true;
							node.Interactive = false;
							Wui::WuiAccessibility::Get().Register(node);
						}
						continue;
					}

					const bool hasSub = !entries[i].SubEntries.empty();
					const std::string entryKey = std::to_string(i);

					if (hasSub)
					{
						const Wui::WuiId catItemId = entries[i].ExplicitId != 0
							? entries[i].ExplicitId
							: Wui::HashId((menuIdName + ".cat." + entryKey).c_str());
						const bool isCurrentActive = (m_ActiveMenuSubmenu == entryKey);

						// CRITICAL BUGFIX: Draw active background BEFORE MenuItem so text is drawn ON TOP of it!
						if (isCurrentActive)
						{
							Wui::PanelBackground(ctx, item, m_Theme.ButtonHover, 2.0f);
						}

						const bool clicked = MenuItem(ctx, catItemId, item, entries[i].Label, true, m_Theme);
						const bool hovered = ctx.IsHovered(item);

						if (clicked || hovered)
						{
							m_ActiveMenuSubmenu = entryKey;
						}
						if (m_ActiveMenuSubmenu == entryKey)
						{
							activeSubmenuParentRow = item;
							activeSubEntries = &entries[i].SubEntries;
							activeSubmenuKey = entryKey;
						}

						// Right side submenu expand arrow
						const float arrowW = ctx.MeasureTextWidth("▶", 11.0f);
						Label(ctx, { item.X + item.W - arrowW - 6.0f, item.Y + 4.0f }, "▶",
							(hovered || isCurrentActive) ? m_Theme.Accent : m_Theme.TextMuted, 11.0f);

						ctx.RegisterOverlayRect(item);
						continue;
					}

					const Wui::WuiId itemId = entries[i].ExplicitId != 0
						? entries[i].ExplicitId
						: Wui::HashId((menuIdName + "." + entries[i].Label).c_str());

					if (!entries[i].Tooltip.empty())
						Wui::Tooltip(ctx, item, entries[i].Tooltip);

					const bool clicked = entries[i].Checkable
						? MenuItem(ctx, itemId, item, entries[i].Label, entries[i].Checked, entries[i].Enabled, m_Theme)
						: MenuItem(ctx, itemId, item, entries[i].Label, entries[i].Enabled, m_Theme);
					if (clicked)
					{
						if (entries[i].Action)
							entries[i].Action();
						ctx.RecordOp("menu", "item", entries[i].Label, menuIdName);
						ctx.CloseAllPopups();
						m_OpenMenu = 0;
						m_MenuScrollY = 0.0f;
						m_ActiveMenuSubmenu.clear();
					}

					if (!entries[i].Tooltip.empty())
					{
						Wui::WuiAccessNode node;
						node.Id = itemId;
						node.Window = Wui::WuiAccessibility::Get().CurrentWindow();
						node.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
						node.Kind = "menu-item";
						node.Label = entries[i].Label;
						node.Value = entries[i].Checkable ? (entries[i].Checked ? "checked" : "unchecked") : std::string();
						node.Tooltip = entries[i].Tooltip;
						node.Rect = item;
						node.Enabled = entries[i].Enabled;
						node.Interactive = entries[i].Enabled;
						Wui::WuiAccessibility::Get().Register(node);
					}
				}

				if (needsScroll)
				{
					ctx.Commands().push_back({ Wui::WuiDrawKind::ClipPop });
					ctx.PopClipRect();
				}

				// Submenu Floating Surface
				Wui::WuiRect subPanel {};
				if (activeSubEntries && !activeSubEntries->empty())
				{
					float subW = 285.0f;
					for (const MenuEntry& entry : *activeSubEntries)
					{
						if (entry.Header)
							continue;
						const float reserved = entry.Checkable ? 42.0f : 22.0f;
						subW = std::max(subW, ctx.MeasureTextWidth(entry.Label, 15.0f) + reserved);
					}
					subW = std::min(subW, std::max(285.0f, vSize.x - 24.0f));
					const float subContentH = static_cast<float>(activeSubEntries->size() * 22 + 8);
					float subX = panel.X + panel.W - 2.0f;
					if (subX + subW > vSize.x - 8.0f)
						subX = std::max(4.0f, panel.X - subW + 2.0f);
					float subY = std::max(4.0f, std::min(activeSubmenuParentRow.Y - 2.0f, vSize.y - subContentH - 8.0f));
					const float maxSubH = std::max(100.0f, vSize.y - subY - 8.0f);
					const bool subNeedsScroll = (subContentH > maxSubH);
					const float subH = subNeedsScroll ? maxSubH : subContentH;
					subPanel = { subX, subY, subW, subH };

					DrawPanelSurface(ctx, subPanel, m_Theme);
					ctx.RegisterOverlayRect(subPanel);

					if (subNeedsScroll)
					{
						const Wui::WuiRect subClip { subPanel.X + 2.0f, subPanel.Y + 2.0f, subPanel.W - 4.0f, subPanel.H - 4.0f };
						ctx.Commands().push_back({ Wui::WuiDrawKind::ClipPush, subClip, m_Theme.PanelBg });
						ctx.PushClipRect(subClip);
					}

					for (size_t sIdx = 0; sIdx < activeSubEntries->size(); ++sIdx)
					{
						const auto& subItem = (*activeSubEntries)[sIdx];
						const Wui::WuiRect sRect { subPanel.X + 4.0f, subPanel.Y + 4.0f + static_cast<float>(sIdx) * 22.0f, subPanel.W - 8.0f, 22.0f };

						if (subItem.Header)
						{
							if (subItem.Label == "---")
								Wui::PanelBackground(ctx, { sRect.X + 4.0f, sRect.Y + 10.0f, sRect.W - 8.0f, 1.0f }, m_Theme.Border, 0.0f);
							else
							{
								Label(ctx, { sRect.X + 4.0f, sRect.Y + 4.0f }, subItem.Label, m_Theme.TextMuted, 12.0f);
								Wui::WuiAccessNode node;
								node.Id = subItem.ExplicitId != 0
									? subItem.ExplicitId
									: Wui::HashId((menuIdName + ".subheader." + activeSubmenuKey + "." + std::to_string(sIdx)).c_str());
								node.Window = Wui::WuiAccessibility::Get().CurrentWindow();
								node.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
								node.Kind = "menu-header";
								node.Label = subItem.Label;
								node.Rect = sRect;
								node.Enabled = true;
								node.Interactive = false;
								Wui::WuiAccessibility::Get().Register(node);
							}
							continue;
						}

						const Wui::WuiId sItemId = subItem.ExplicitId != 0
							? subItem.ExplicitId
							: Wui::HashId((menuIdName + ".sub." + activeSubmenuKey + "." + subItem.Label).c_str());

						if (!subItem.Tooltip.empty())
							Wui::Tooltip(ctx, sRect, subItem.Tooltip);

						const bool clicked = subItem.Checkable
							? MenuItem(ctx, sItemId, sRect, subItem.Label, subItem.Checked, subItem.Enabled, m_Theme)
							: MenuItem(ctx, sItemId, sRect, subItem.Label, subItem.Enabled, m_Theme);
						if (clicked)
						{
							if (subItem.Action)
								subItem.Action();
							ctx.RecordOp("menu", "subitem", subItem.Label, menuIdName);
							ctx.CloseAllPopups();
							m_OpenMenu = 0;
							m_MenuScrollY = 0.0f;
							m_ActiveMenuSubmenu.clear();
						}

						if (!subItem.Tooltip.empty())
						{
							Wui::WuiAccessNode node;
							node.Id = sItemId;
							node.Window = Wui::WuiAccessibility::Get().CurrentWindow();
							node.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
							node.Kind = "menu-item";
							node.Label = subItem.Label;
							node.Value = subItem.Checkable ? (subItem.Checked ? "checked" : "unchecked") : std::string();
							node.Tooltip = subItem.Tooltip;
							node.Rect = sRect;
							node.Enabled = subItem.Enabled;
							node.Interactive = subItem.Enabled;
							Wui::WuiAccessibility::Get().Register(node);
						}
					}

					if (subNeedsScroll)
					{
						ctx.Commands().push_back({ Wui::WuiDrawKind::ClipPop });
						ctx.PopClipRect();
					}
				}

				// Click outside detection: mouse within submenu does not trigger outside close
				const bool inSubmenu = (subPanel.W > 0.0f && ctx.HitTestRaw(subPanel, mousePos));
				if (!inSubmenu)
				{
					ctx.ClosePopupsOnOutsideClick({ menuId }, panel);
				}

				if (m_OpenMenu == menuId && !ctx.IsPopupOpen(menuId))
				{
					m_OpenMenu = 0;
					m_MenuScrollY = 0.0f;
					m_ActiveMenuSubmenu.clear();
				}
				if (ctx.IsKeyPressed(KeyCodes::Escape))
				{
					ctx.ClosePopup(menuId);
					m_OpenMenu = 0;
					m_MenuScrollY = 0.0f;
					m_ActiveMenuSubmenu.clear();
				}

				if (ctx.IsPopupOpen(menuId))
				{
					m_DeferredMenuCommands.insert(m_DeferredMenuCommands.end(),
						menuOverlay.begin() + static_cast<std::ptrdiff_t>(menuCommandMark), menuOverlay.end());
				}
				menuOverlay.resize(menuCommandMark);
				ctx.PopOverlay();
			}
		};

		std::vector<MenuEntry> fileEntries;

		// 1. Scene Operations
		fileEntries.push_back({ Wui::Tr("menu.file.new", "New Scene"), false, [this] { m_Editor.NewScene(); }, false, "", Wui::HashId("menu.file.new") });
		fileEntries.push_back({ Wui::Tr("menu.file.open", "Open Scene"), false, [this] { m_Editor.OpenScene(); }, false, "", Wui::HashId("menu.file.open") });
		fileEntries.push_back({ Wui::Tr("menu.file.save", "Save Scene"), false, [this] { m_Editor.SaveScene(); }, false, "", Wui::HashId("menu.file.save") });

		fileEntries.push_back({ "---", false, {}, true });

		// 2. Project Operations
		fileEntries.push_back({ Wui::Tr("menu.file.new_project", "New Project…"), false,
			[this]
			{
				if (m_Ctx)
					OpenNewProjectModal(*m_Ctx);
			}, false,
			Wui::Tr("menu.file.new_project.tooltip",
				"Create a standard project skeleton at any location: project name + location -> manifest, content root, and a minimal runnable scene."),
			Wui::HashId("menu.file.new_project") });

		fileEntries.push_back({ Wui::Tr("menu.file.open_project", "Open Project…"), false,
			[this]
			{
				if (m_Ctx)
					RequestOpenProjectBrowse(*m_Ctx);
			}, false,
			Wui::Tr("menu.file.open_project.tooltip",
				"Open a project from any folder: pick the project root (folder containing project.we.yaml) and restart into it."),
			Wui::HashId("menu.file.open_project") });

		// Recent Projects Submenu
		{
			RefreshRecentProjectsIfStale();
			std::vector<MenuEntry> recentSubs;
			const size_t recentCount = std::min<size_t>(m_RecentProjects.size(), 10);
			if (recentCount == 0)
			{
				recentSubs.push_back({ Wui::Tr("menu.file.recent.none", "(No Recent Projects)"), false, {}, false, "", Wui::HashId("menu.file.recent.none"), false });
			}
			else
			{
				for (size_t i = 0; i < recentCount; ++i)
				{
					const Editor::RecentProjectEntry& entry = m_RecentProjects[i];
					MenuEntry item;
					item.Label = entry.Name.empty() ? entry.Path : entry.Name;
					item.Checked = false;
					item.Enabled = entry.Valid;
					const std::string path = entry.Path;
					item.Action = [this, path] { m_Editor.RelaunchWithProject(std::filesystem::u8path(path)); };
					item.Tooltip = entry.Valid ? path : path + " — " + entry.InvalidReason;
					item.ExplicitId = Wui::HashId(("menu.file.recent." + std::to_string(i)).c_str());
					recentSubs.push_back(std::move(item));
				}
				recentSubs.push_back({ "---", false, {}, true });
				recentSubs.push_back({ Wui::Tr("menu.file.recent.clear", "Clear Recent Projects List"), false,
					[this]
					{
						for (const auto& r : m_RecentProjects)
						{
							Editor::ProjectLauncher::RemoveRecent(std::filesystem::u8path(r.Path));
						}
						m_RecentProjects.clear();
						PushNotice(Wui::Tr("notice.project.recent_cleared", "Recent projects list cleared"));
					}, false, "", Wui::HashId("menu.file.recent.clear") });
			}
			fileEntries.push_back({ Wui::Tr("menu.file.recent", "Recent Projects"), false, {}, false, "", Wui::HashId("menu.file.recent"), true, std::move(recentSubs) });
		}

		fileEntries.push_back({ Wui::Tr("menu.file.new_plugin", "New Plugin…"), false,
			[this]
			{
				if (m_Ctx)
					OpenNewPluginModal(*m_Ctx);
			}, false,
			Wui::Tr("menu.file.new_plugin.tooltip",
				"Create a plugin package (manifest + source + CMake) from built-in templates."),
			Wui::HashId("menu.file.new_plugin") });

		fileEntries.push_back({ "---", false, {}, true });

		// 3. Scripting & Build Submenu
		{
			std::vector<MenuEntry> scriptSubs;
			scriptSubs.push_back({ Wui::Tr("menu.file.new_cpp_script", "New C++ …"), false,
				[this] { if (m_Ctx) OpenNewCppScriptModal(*m_Ctx); }, false,
				Wui::Tr("menu.file.new_cpp_script.tooltip", "Create a pure-ECS C++ component, system or header file."),
				Wui::HashId("menu.file.new_cpp_script") });

			scriptSubs.push_back({ Wui::Tr("menu.file.new_lua", "New Lua …"), false,
				[this] { if (m_Ctx) OpenNewLuaSystemModal(*m_Ctx); }, false,
				Wui::Tr("menu.file.new_lua.tooltip", "Create a Luau script (system, library, or blank)."),
				Wui::HashId("menu.file.new_lua") });

			scriptSubs.push_back({ Wui::Tr("menu.file.project_sources", "Project Sources…"), false,
				[this] { if (m_Ctx) FocusContentBrowserProjectSources(); }, false,
				Wui::Tr("menu.file.project_sources.tooltip", "Browse project C++ source files in Content Browser."),
				Wui::HashId("menu.file.project_sources") });

			scriptSubs.push_back({ "---", false, {}, true });

			const auto reviewBuild = [this](const std::string& reason)
			{
				if (!m_Ctx) return;
				const auto root = CurrentProjectRoot();
				if (root.empty())
				{
					PushNotice(Wui::Tr("notice.build_entry.no_project", "No project is open — open or create one first."));
					return;
				}
				m_BuildEntryResult = Editor::ProjectScaffolder::PreviewBuildEntryPoints(root);
				if (!reason.empty()) m_BuildEntryResult.Warnings.insert(m_BuildEntryResult.Warnings.begin(), reason);
				m_BuildEntryOpen = true;
				m_Ctx->RecordOp("project", "build-entry-preview", root.filename().u8string(), m_BuildEntryResult.Ok ? "ok" : "failed");
			};
			const auto viewTask = [this]
			{
				m_BuildEntryResult = {};
				m_BuildEntryResult.ProjectRoot = CurrentProjectRoot();
				m_BuildEntryResult.ShowTask = true;
				m_BuildEntryOpen = true;
			};
			const bool zhBuild = Wui::GetLanguage().rfind("zh", 0) == 0;
			scriptSubs.push_back({ Wui::Tr("menu.file.generate_build_entry", "Generate Build Entry Points (CMake + build.cmd)"), false,
				[reviewBuild] { reviewBuild({}); }, false,
				zhBuild ? "预览构建、启动与调试配置的变更。确认前不会写入。" : "Review build, launcher and debugger changes before writing.",
				Wui::HashId("menu.file.generate_build_entry") });

			scriptSubs.push_back({ Wui::Tr("menu.file.build_reload_cpp_module", "Build & Reload C++ Module (Game.dll)"), false,
				[this, reviewBuild, viewTask, zhBuild]
				{
					std::string message;
					const bool started = m_Editor.BuildAndReloadCppModule(&message);
					if (started)
						PushNotice((zhBuild ? "正在构建并重载 Game.dll · " : "Building and reloading Game.dll · ") + CurrentProjectRoot().u8string());
					else if (m_Editor.ProjectBuild().IsRunning())
					{
						PushNotice(zhBuild ? "已有构建正在进行，未重复启动。" : "A build is already running. No new job was started.");
						viewTask();
					}
					else
					{
						std::error_code ec;
						const auto root = CurrentProjectRoot();
						if (!root.empty() && !std::filesystem::is_regular_file(root / "build.cmd", ec))
							reviewBuild(zhBuild ? "缺少 build.cmd，无法开始构建。生成后请重新执行构建并重载。"
								: "Missing build.cmd. Generate the build entry, then run Build & Reload again.");
						else PushNotice(message.empty() ? CppModuleStateText() : message);
					}
					if (m_Ctx) m_Ctx->RecordOp("project", "build-reload", started ? "started" : "rejected", message);
				}, false,
				Wui::Tr("menu.file.build_reload_cpp_module.tooltip", "Unload Game.dll, build in background, then reload."),
				Wui::HashId("menu.file.build_reload_cpp_module") });
			scriptSubs.push_back({ zhBuild ? "查看构建任务…" : "View build task…", false, viewTask, false,
				zhBuild ? "查看当前任务、退出码、构建日志和 Game.dll 的实际状态。" : "Inspect the current task, exit code, build log and Game.dll status.",
				Wui::HashId("menu.file.build_task") });

			scriptSubs.push_back({ Wui::Tr("menu.file.lua_stubs", "Generate Lua API Stubs"), false,
				[this] { m_Editor.GenerateLuaStubsAction(); }, false,
				Wui::Tr("menu.file.lua_stubs.tooltip", "Generate Luau API stubs for code completion."),
				Wui::HashId("menu.file.lua_stubs") });

			fileEntries.push_back({ Wui::Tr("menu.file.cat.scripting", "Scripting & Build"), false, {}, false, "", Wui::HashId("menu.file.cat.scripting"), true, std::move(scriptSubs) });
		}

		// 4. Assets & Packaging Submenu
		{
			std::vector<MenuEntry> assetSubs;
			assetSubs.push_back({ Wui::Tr("menu.file.import", "Import 3D Model (glTF / OBJ)..."), false,
				[this] { m_Editor.ImportModelDialog(); }, false,
				Wui::Tr("menu.file.import.tooltip", "Import glTF / Wavefront OBJ 3D model assets into the project."),
				Wui::HashId("menu.file.import") });

			assetSubs.push_back({ Wui::Tr("menu.file.cooking", "Cooking & Packaging"), false,
				[this] { m_Editor.StartCookingAction(); }, false,
				Wui::Tr("menu.file.cooking.tooltip", "Cook project assets and package standalone distribution bundle."),
				Wui::HashId("menu.file.cooking") });

			assetSubs.push_back({ Wui::Tr("menu.file.export_ops", "Export Operation Log"), false,
				[this] { m_Editor.ExportOperationLog(); }, false,
				Wui::Tr("menu.file.export_ops.tooltip", "Export user operation history log to file."),
				Wui::HashId("menu.file.export_ops") });

			fileEntries.push_back({ Wui::Tr("menu.file.cat.assets", "Assets & Packaging"), false, {}, false, "", Wui::HashId("menu.file.cat.assets"), true, std::move(assetSubs) });
		}

		fileEntries.push_back({ "---", false, {}, true });

		// 5. Settings
		fileEntries.push_back({ Wui::Tr("menu.file.recovery", "Recover unsaved assets..."), false,
			[this] { ReviewRecovery(); }, false, "", Wui::HashId("menu.file.recovery") });
		fileEntries.push_back({ Wui::Tr("menu.file.project_settings", "Project Settings"), false,
			[this] { if (m_Ctx) TogglePanel(*m_Ctx, "settings"); }, false,
			Wui::Tr("menu.file.project_settings.tooltip", "Open Project Settings panel."),
			Wui::HashId("menu.file.project_settings") });

		fileEntries.push_back({ Wui::Tr("menu.file.editor_settings", "Editor Preferences"), false,
			[this] { if (m_Ctx) TogglePanel(*m_Ctx, "prefs"); }, false,
			Wui::Tr("menu.file.editor_settings.tooltip", "Open Editor Preferences panel."),
			Wui::HashId("menu.file.editor_settings") });

		fileEntries.push_back({ "---", false, {}, true });

		// 6. Exit
		fileEntries.push_back({ Wui::Tr("menu.file.exit", "Exit"), false,
			[this] { m_Editor.CloseAction(); }, false,
			Wui::Tr("menu.file.exit.tooltip", "Exit WorldEngine Editor."),
			Wui::HashId("menu.file.exit") });

		drawMenu(menuFile, "menu.file", fileEntries);

		std::vector<MenuEntry> editEntries;
		auto& cmdHistory = m_Editor.GetCommandHistory();
		const std::string owner = m_MenuEditingPanel;
		const bool sceneHistory = UsesSceneHistory(owner) && m_ActiveWindowTag.empty() && m_Layout.IsActive(owner);
		const auto doc = m_PanelRegistry.find(owner);
		const auto* ownerWindow = FindFloatHost(owner);
		const bool mounted = m_Layout.IsActive(owner) || owner == m_ActiveWindowTag || (ownerWindow && !ownerWindow->IsHidden()
			&& ownerWindow->ActivePanel() == owner);
		const auto canEdit = [&](bool redo)
		{
			// An open menu owns keyboard routing. A deliberate command click still
			// reaches the document unless a text editor or modal owns the edit.
			if (ctx.Modal() || Wui::WuiTextFocus::Get().Active()) return false;
			if (sceneHistory) return redo ? cmdHistory.CanRedo() : cmdHistory.CanUndo();
			return mounted && doc != m_PanelRegistry.end() && doc->second->CanDocumentHistory(redo);
		};
		const bool canUndo = canEdit(false);
		const bool canRedo = canEdit(true);
		const std::string undoneName = sceneHistory ? Wui::LocalizeLiteral(cmdHistory.GetUndoName()) : "";
		const std::string redoneName = sceneHistory ? Wui::LocalizeLiteral(cmdHistory.GetRedoName()) : "";
		const std::string undoLabel = canUndo && !undoneName.empty()
			? Wui::TrFormat("menu.edit.undo_format", "Undo {name} (Ctrl+Z)", { { "name", undoneName } })
			: std::string(Wui::Tr("menu.edit.undo", "Undo")) + " (Ctrl+Z)";
		const std::string redoLabel = canRedo && !redoneName.empty()
			? Wui::TrFormat("menu.edit.redo_format", "Redo {name} (Ctrl+Y)", { { "name", redoneName } })
			: std::string(Wui::Tr("menu.edit.redo", "Redo")) + " (Ctrl+Y)";

		auto applyHistory = [this, owner, sceneHistory](bool redo)
		{
			if (sceneHistory)
			{
				auto& history = m_Editor.GetCommandHistory();
				if (redo ? history.Redo() : history.Undo()) m_Editor.MarkDocumentDirty();
				return;
			}
			const auto document = m_PanelRegistry.find(owner);
			if (document != m_PanelRegistry.end() && document->second->CanDocumentHistory(redo))
				document->second->HandleDocumentHistory(redo);
		};
		editEntries.push_back({ undoLabel, false, [applyHistory] { applyHistory(false); },
			false, "", Wui::HashId("menu.edit.undo"), canUndo });
		editEntries.push_back({ redoLabel, false, [applyHistory] { applyHistory(true); },
			false, "", Wui::HashId("menu.edit.redo"), canRedo });

		editEntries.push_back({
			Wui::Tr("menu.edit.clear_history", "Clear History"), false,
			[this] { m_Editor.GetCommandHistory().Clear(); },
			false, "", Wui::HashId("menu.edit.clear_history"), sceneHistory && (canUndo || canRedo)
		});

		const bool hasSelected = sceneHistory && m_Editor.GetSelectedEntity().IsValid();
		editEntries.push_back({
			Wui::Tr("menu.edit.duplicate", "Duplicate Selected (Ctrl+D)"), false,
			[this] { m_Editor.DuplicateSelectedEntity(); },
			false, "", Wui::HashId("menu.edit.duplicate"), hasSelected
		});

		editEntries.push_back({
			Wui::Tr("menu.edit.delete", "Delete Selected (Delete)"), false,
			[this]
			{
				if (auto selected = m_Editor.GetSelectedEntity(); selected.IsValid())
				{
					if (auto scene = m_Editor.GetActiveScene())
					{
						m_Editor.GetCommandHistory().PushAndExecute(
							std::make_unique<EntityDestroyCommand>(selected, "Destroy Entity"));
						m_Editor.SetSelectedEntity({});
						m_Editor.MarkDocumentDirty();
					}
				}
			},
			false, "", Wui::HashId("menu.edit.delete"), hasSelected
		});

		drawMenu(menuEdit, "menu.edit", editEntries);

		drawMenu(menuRun, "menu.run", {
			{ Wui::Tr("menu.run.launch_project", "Launch Project (Runtime)"), false,
				[this] { LaunchCurrentProjectRuntime(); }, false,
				Wui::Tr("menu.run.launch_project.tooltip",
					"Start the current project in a separate Runtime process (manifest start_scene). "
					"The editor keeps running; no restart and no Play session needed."),
				Wui::HashId("menu.run.launch_project") },
			{ Wui::Tr("panel.network.title", "Network Play"), false,
				[this] { ActivatePanel("network"); }, false,
				Wui::Tr("panel.network.menu_tip", "Launch and monitor local multiplayer processes for this project."),
				Wui::HashId("menu.run.network"), !m_LauncherMode },
		});

		std::vector<MenuEntry> windowEntries;

		std::unordered_set<std::string> categorizedPanels;
		auto makePanelEntry = [&](const std::string& panelId, const std::string& customTip = "") -> MenuEntry
		{
			categorizedPanels.insert(panelId);
			const bool visible = m_Layout.Contains(panelId) || m_Layout.IsFloating(panelId) ||
				std::find(m_AttachedPanels.begin(), m_AttachedPanels.end(), panelId) != m_AttachedPanels.end();
			const std::string tip = customTip.empty()
				? Wui::TrFormat("menu.window.panel.tooltip", "Open/Close {panel}", { { "panel", PanelTitle(panelId) } })
				: customTip;
			return makeToggle(PanelTitle(panelId), visible, [this, panelId, &ctx] { TogglePanel(ctx, panelId); }, tip);
		};

		const std::vector<std::string> kGeneralPanels = {
			"view", "hierarchy", "properties", "content_browser", "levels", "data_layers", "operations"
		};
		std::vector<MenuEntry> generalSubs;
		for (const auto& pid : kGeneralPanels)
			if (std::find(m_Panels.begin(), m_Panels.end(), pid) != m_Panels.end())
				generalSubs.push_back(makePanelEntry(pid));

		const std::vector<std::string> kWorldPanels = {
			"terrain_editor", "foliage_editor", "pcg_editor", "physicspainter", "navmesh"
		};
		std::vector<MenuEntry> worldSubs;
		for (const auto& pid : kWorldPanels)
			if (std::find(m_Panels.begin(), m_Panels.end(), pid) != m_Panels.end())
				worldSubs.push_back(makePanelEntry(pid));

		const std::vector<std::string> kLogicPanels = {
			"animgraph", "behaviortree", "sequencer_panel", "curve_editor", "scripts", "input"
		};
		std::vector<MenuEntry> logicSubs;
		for (const auto& pid : kLogicPanels)
			if (std::find(m_Panels.begin(), m_Panels.end(), pid) != m_Panels.end())
				logicSubs.push_back(makePanelEntry(pid));

		const std::vector<std::string> kRenderPanels = {
			"particle_editor", "texture_settings", "physics_material_editor", "ui_designer"
		};
		std::vector<MenuEntry> renderSubs;
		for (const auto& pid : kRenderPanels)
			if (std::find(m_Panels.begin(), m_Panels.end(), pid) != m_Panels.end())
				renderSubs.push_back(makePanelEntry(pid));
		renderSubs.push_back({ Wui::Tr("menu.window.new_material", "New Material…"), false,
			[this] {
				std::string message;
				if (!OpenNewMaterialWizard(false, &message))
					Notify(message.empty()
						? std::string(Wui::Tr("notice.new_material.open_failed", "Could not open the New Material wizard."))
						: message);
			}, false,
			Wui::Tr("menu.window.new_material.tooltip", "Open New Material Wizard.") });

		// 5. Audio Studio
		const std::vector<std::string> kAudioPanels = {
			"sound_event_editor"
		};
		std::vector<MenuEntry> audioSubs;
		for (const auto& pid : kAudioPanels)
			if (std::find(m_Panels.begin(), m_Panels.end(), pid) != m_Panels.end())
				audioSubs.push_back(makePanelEntry(pid));

		// 6. Profiling & System
		const std::vector<std::string> kSystemPanels = {
			"profiler", "memory", "systems", "network", "save"
		};
		std::vector<MenuEntry> systemSubs;
		for (const auto& pid : kSystemPanels)
			if (std::find(m_Panels.begin(), m_Panels.end(), pid) != m_Panels.end())
				systemSubs.push_back(makePanelEntry(pid));

		// 7. Settings & Tools
		const std::vector<std::string> kToolPanels = {
			"settings", "prefs", "plugins"
		};
		std::vector<MenuEntry> toolSubs;
		for (const auto& pid : kToolPanels)
			if (std::find(m_Panels.begin(), m_Panels.end(), pid) != m_Panels.end())
				toolSubs.push_back(makePanelEntry(pid));
		toolSubs.push_back({ Wui::Tr("menu.window.asset_picker", "Asset Picker…"), false,
			[this] { OpenAssetPicker(Wui::Tr("menu.window.asset_picker.title", "Asset Picker"), AssetCategory::Unknown, {}); }, false,
			Wui::Tr("menu.window.asset_picker.tooltip", "Open the Asset Picker to browse and search project assets.") });

		// 8. Workflow Modes
		std::vector<MenuEntry> modeSubs;
		modeSubs.push_back(makeToggle(Wui::Tr("menu.window.mode_select", "Select & Transform [Shift+1]"),
			GetEditorToolMode() == EditorToolMode::Select,
			[this] { SetEditorToolMode(EditorToolMode::Select); }));
		modeSubs.push_back(makeToggle(Wui::Tr("menu.window.mode_landscape", "Landscape Sculpt & Paint [Shift+2]"),
			GetEditorToolMode() == EditorToolMode::Landscape,
			[this] { SetEditorToolMode(EditorToolMode::Landscape); }));
		modeSubs.push_back(makeToggle(Wui::Tr("menu.window.mode_foliage", "Foliage Scatter Mode [Shift+3]"),
			GetEditorToolMode() == EditorToolMode::Foliage,
			[this] { SetEditorToolMode(EditorToolMode::Foliage); }));
		modeSubs.push_back(makeToggle(Wui::Tr("menu.window.mode_painter", "Physics Painter Mode [Shift+4]"),
			GetEditorToolMode() == EditorToolMode::PhysicsPainter,
			[this] { SetEditorToolMode(EditorToolMode::PhysicsPainter); }));

		// 9. Other Panels
		std::vector<MenuEntry> otherSubs;
		for (const std::string& panel : m_Panels)
		{
			if (categorizedPanels.find(panel) == categorizedPanels.end())
			{
				otherSubs.push_back(makePanelEntry(panel));
			}
		}

		std::vector<MenuEntry> workspaces;
		windowEntries.push_back({ Wui::Tr("workspace.new_window", "New workspace window"), false,
			[this] { WorkspaceCommand("new-window", {}, {}); }, false, "", Wui::HashId("workspace.new_window") });
		windowEntries.push_back({ Wui::Tr("workspace.new_log", "Open log view"), false,
			[this] { WorkspaceCommand("tool", "workspace_log", "main"); }, false, "", Wui::HashId("workspace.new_log") });
		windowEntries.push_back({ Wui::Tr("workspace.restore", "Restore display positions"), false,
			[this] { RestoreDisplayPositions(); }, false, "", Wui::HashId("workspace.restore") });
		workspaces.push_back({ Wui::Tr("panel.workspace.scene", "Scene"), false,
			[this] { SelectWorkspace(Wui::WorkspacePreset::Scene); }, false,
			Wui::Tr("panel.workspace.scene_tip", "Hierarchy, viewport and properties above the Content Browser."),
			Wui::HashId("workspace.scene") });
		workspaces.push_back({ Wui::Tr("panel.workspace.wide", "Wide viewport"), false,
			[this] { SelectWorkspace(Wui::WorkspacePreset::WideViewport); }, false,
			Wui::Tr("panel.workspace.wide_tip", "Narrow the side panels and collapse the bottom dock."),
			Wui::HashId("workspace.wide") });
		workspaces.push_back({ Wui::Tr("panel.workspace.animation", "Animation"), false,
			[this] { SelectWorkspace(Wui::WorkspacePreset::Animation); }, false,
			Wui::Tr("panel.workspace.animation_tip", "Open the timeline below the scene."),
			Wui::HashId("workspace.animation") });
		workspaces.push_back(makeToggle(Wui::Tr("panel.workspace.collapse", "Collapse bottom dock"),
			m_Layout.ContentCollapsed, [this]
			{
				m_Layout.ContentCollapsed = !m_Layout.ContentCollapsed;
				if (!m_Layout.ContentCollapsed) m_Layout.Activate("content_browser");
				SaveLayout();
			}, Wui::Tr("panel.workspace.collapse_tip", "Click a bottom tab to expand it again."),
			Wui::HashId("workspace.collapse")));
		workspaces.back().Enabled = m_Layout.HasContentStrip();
		workspaces.push_back({ "---", false, {}, true });
		workspaces.push_back({ Wui::Tr("panel.workspace.load", "Open personal workspace"), false,
			[this, &ctx] { OpenWorkspaceDialog(ctx, WorkspaceDialog::Load); }, false, "", Wui::HashId("workspace.load") });
		workspaces.push_back({ Wui::Tr("panel.workspace.save_as", "Save as personal workspace"), false,
			[this, &ctx] { OpenWorkspaceDialog(ctx, WorkspaceDialog::SaveAs); }, false, "", Wui::HashId("workspace.save_as") });
		workspaces.push_back({ Wui::Tr("panel.workspace.update", "Update personal workspace"), false,
			[this, &ctx] { OpenWorkspaceDialog(ctx, WorkspaceDialog::Update); }, false, "", Wui::HashId("workspace.update") });
		if (!m_LegacyLayoutPath.empty())
			workspaces.push_back({ Wui::Tr("panel.workspace.legacy", "Restore previous layout"), false,
				[this] { RestoreLegacyWorkspace(); }, false,
				Wui::Tr("panel.workspace.legacy_tip", "Import the previous dock layout without closing documents."),
				Wui::HashId("workspace.legacy") });

		// Assemble Window top-level menu
		windowEntries.push_back({ Wui::Tr("panel.workspace.menu", "Workspace"), false, {}, false,
			"", Wui::HashId("menu.window.workspace"), true, std::move(workspaces) });
		windowEntries.push_back({ Wui::Tr("menu.window.cat.general", "General Views"), false, {}, false, "", 0, true, std::move(generalSubs) });
		windowEntries.push_back({ Wui::Tr("menu.window.cat.world", "World Building"), false, {}, false, "", 0, true, std::move(worldSubs) });
		windowEntries.push_back({ Wui::Tr("menu.window.cat.logic", "Animation & Logic"), false, {}, false, "", 0, true, std::move(logicSubs) });
		windowEntries.push_back({ Wui::Tr("menu.window.cat.render", "Rendering & VFX"), false, {}, false, "", 0, true, std::move(renderSubs) });
		if (!audioSubs.empty()) windowEntries.push_back({ Wui::Tr("menu.window.cat.audio", "Audio Studio"), false, {}, false, "", 0, true, std::move(audioSubs) });
		windowEntries.push_back({ Wui::Tr("menu.window.cat.system", "Profiling & System"), false, {}, false, "", 0, true, std::move(systemSubs) });
		windowEntries.push_back({ Wui::Tr("menu.window.cat.tools", "Settings & Tools"), false, {}, false, "", 0, true, std::move(toolSubs) });
		windowEntries.push_back({ Wui::Tr("menu.window.cat.modes", "Workflow Modes"), false, {}, false, "", 0, true, std::move(modeSubs) });
		if (!otherSubs.empty())
		{
			windowEntries.push_back({ Wui::Tr("menu.window.cat.other", "Other Panels"), false, {}, false, "", 0, true, std::move(otherSubs) });
		}
		windowEntries.push_back({ "---", false, {}, true });
		windowEntries.push_back({ Wui::Tr("menu.window.reset_layout", "Reset Layout"), false, [this, &ctx] { ResetLayout(ctx); } });

		drawMenu(menuWindow, "menu.window", windowEntries);

		const Wui::WuiId menuAudio = Wui::HashId("menu.audio");
		std::vector<MenuEntry> audioEntries;
		auto& audioSys = Audio::AudioSystem::Get();
		auto* masterBus = audioSys.GetMixerGraph().FindBus(Audio::kBusMaster);
		const bool isMuted = masterBus ? masterBus->IsMute() : false;

		audioEntries.push_back(makeToggle(
			isMuted ? Wui::Tr("menu.audio.unmute", "Unmute Master") : Wui::Tr("menu.audio.mute", "Mute Master"),
			isMuted,
			[&audioSys] {
				auto* mb = audioSys.GetMixerGraph().FindBus(Audio::kBusMaster);
				if (mb) audioSys.GetMixerGraph().SetBusMute(Audio::kBusMaster, !mb->IsMute());
			},
			Wui::Tr("menu.audio.mute.tooltip", "Toggle master audio bus mute state.")));

		audioEntries.push_back({ Wui::Tr("menu.audio.sound_event_editor", "Sound Event Editor"), false,
			[this] { OpenSoundEventEditor(); }, false,
			Wui::Tr("menu.audio.sound_event_editor.tooltip", "Open the Sound Event Editor to inspect and configure sound assets (.wsound).") });

		audioEntries.push_back({ "---", false, {}, true });

		audioEntries.push_back({ Wui::Tr("menu.audio.stop_all", "Stop All Audio"), false,
			[] { Audio::AudioSystem::Get().StopAll(0.05f); }, false,
			Wui::Tr("menu.audio.stop_all.tooltip", "Immediately stop all playing and previewing audio.") });
		drawMenu(menuAudio, "menu.audio", audioEntries);

		if (m_OpenMenu != menuTools)
			return;

		std::vector<MenuEntry> toolsEntries;
		{
			toolsEntries.push_back({ Wui::Tr("menu.tools.mcp.section", "AI Assistant (MCP)"), false, {}, true });
			const int aiPort = Editor::AiControlPort();
			const bool aiOnline = m_Editor.IsAiControlListening(aiPort);
			const std::vector<Editor::McpClientStatus> clients = Editor::EnumerateMcpClients();

			const std::string statusText = aiOnline
				? Wui::TrFormat("menu.tools.mcp.status_online", "MCP: listening on 127.0.0.1:{port}",
					{ { "port", std::to_string(aiPort) } })
				: (aiPort > 0
					? Wui::TrFormat("menu.tools.mcp.status_pending", "MCP: port {port} is not listening (restart required)",
						{ { "port", std::to_string(aiPort) } })
					: Wui::Tr("menu.tools.mcp.status_hidden", "MCP: AI clients start a hidden editor"));
			const std::string statusTip = aiOnline
				? Wui::TrFormat("menu.tools.mcp.status_online.tooltip",
					"External AI clients can drive this editor through 127.0.0.1:{port}.",
					{ { "port", std::to_string(aiPort) } })
				: (aiPort > 0
					? Wui::TrFormat("menu.tools.mcp.status_pending.tooltip",
						"The AI control port is {port}, but it does not accept connections yet. Restart the editor to apply it.",
						{ { "port", std::to_string(aiPort) } })
					: Wui::Tr("menu.tools.mcp.status_hidden.tooltip",
						"No AI control port is open. When an AI client connects, it starts a hidden editor instead of using this window."));

			toolsEntries.push_back({ statusText, false, {}, false, statusTip, Wui::HashId("menu.tools.mcp.status"), false });

			if (!aiOnline)
			{
				toolsEntries.push_back(makeToggle(
					Wui::Tr("menu.tools.mcp.enable", "Enable AI Control on This Editor (Restart Required)"),
					aiPort > 0,
					[this] {
						Editor::EditorPreferences& preferences = Editor::EditorPreferences::Get();
						preferences.SetAiControlPort(8089);
						std::string error;
						if (!preferences.Save(&error))
						{
							PushNotice(Wui::TrFormat("notice.tools.mcp_pref_failed",
								"Cannot save editor preferences: {error}.", { { "error", error } }));
						}
						else
						{
							PushNotice(Wui::Tr("notice.tools.mcp_restart_required",
								"AI control is enabled on port 8089. Restart the editor to apply it."));
						}
					},
					Wui::Tr("menu.tools.mcp.enable.tooltip",
						"Writes the AI Control Port preference (8089). Restart the editor so AI clients attach to this window instead of a hidden one."),
					Wui::HashId("menu.tools.mcp.enable")));
			}

			toolsEntries.push_back({ "---", false, {}, true });
			toolsEntries.push_back({ Wui::Tr("menu.tools.mcp.clients", "AI Clients"), false, {}, true });

			for (const Editor::McpClientStatus& client : clients)
			{
				const std::string label = client.Installed
					? client.Label
					: client.Label + " " + Wui::Tr("menu.tools.mcp.not_detected", "(not detected)");

				std::string pathText;
				for (const std::filesystem::path& path : client.ConfigPaths)
				{
					if (!pathText.empty())
						pathText += "; ";
					pathText += path.u8string();
				}

				const std::string tip = client.Configured
					? Wui::TrFormat("menu.tools.mcp.client.tooltip_on",
						"Configured at {path}. Click to remove the worldengine entry.",
						{ { "path", pathText } })
					: Wui::TrFormat("menu.tools.mcp.client.tooltip_off",
						"Not configured. Click to add the worldengine entry at {path}.",
						{ { "path", pathText } });

				const std::string clientId = client.Id;
				const bool configured = client.Configured;
				toolsEntries.push_back(makeToggle(
					label, configured,
					[this, clientId, configured, label] {
						BeginMcpSetup(clientId, configured ? "remove" : "configure", false, label);
					},
					tip, Wui::HashId(("menu.tools.mcp.client." + clientId).c_str())));
			}

			toolsEntries.push_back({ "---", false, {}, true });
			toolsEntries.push_back({
				Wui::Tr("menu.tools.mcp.apply", "Apply to Detected Clients"), false,
				[this] {
					BeginMcpSetup("all", "configure", true,
						Wui::Tr("menu.tools.mcp.detected", "detected AI clients"));
				},
				false,
				Wui::Tr("menu.tools.mcp.apply.tooltip",
					"Writes the worldengine entry to every AI client detected on this machine. Existing entries are replaced."),
				Wui::HashId("menu.tools.mcp.apply")
			});
			toolsEntries.push_back({
				Wui::Tr("menu.tools.mcp.remove", "Remove from All Clients"), false,
				[this] {
					BeginMcpSetup("all", "remove", false,
						Wui::Tr("menu.tools.mcp.all", "all AI clients"));
				},
				false,
				Wui::Tr("menu.tools.mcp.remove.tooltip",
					"Removes the worldengine entry from every supported client configuration. Other MCP servers are preserved."),
				Wui::HashId("menu.tools.mcp.remove")
			});
			toolsEntries.push_back({
				Wui::Tr("menu.tools.mcp.logs", "Open MCP Log Folder"), false,
				[this] { OpenMcpLogFolder(); }, false,
				Wui::Tr("menu.tools.mcp.logs.tooltip",
					"Opens the project .we/ai folder that contains mcp-setup.log and mcp-boot.log."),
				Wui::HashId("menu.tools.mcp.logs")
			});

			if (m_McpSetupJob.Active)
			{
				toolsEntries.push_back({ "---", false, {}, true });
				toolsEntries.push_back({
					Wui::Tr("menu.tools.mcp.busy", "Applying MCP configuration…"), false, {}, false,
					Wui::Tr("menu.tools.mcp.busy.tooltip", "Waiting for the setup script to finish."),
					Wui::HashId("menu.tools.mcp.busy"), false
				});
			}
		}
		drawMenu(menuTools, "menu.tools", toolsEntries);

		// Viewport display controls are located directly inside the viewport chrome toolbar.
		// Implementation is located in ViewportPanel::OnRender.
	}


void EditorShell::DrawBuildEntryModal(Wui::WuiContext& ctx)
{
	const auto modalId = Wui::HashId("modal.build_entry");
	if (!m_BuildEntryOpen)
	{
		if (ctx.Modal() == modalId) ctx.ClearModal();
		return;
	}
	auto& result = m_BuildEntryResult;
	const bool zh = Wui::GetLanguage().rfind("zh", 0) == 0;
	const bool preview = result.Preview && result.Ok;
	const bool task = result.ShowTask;
	const auto& build = m_Editor.ProjectBuild();
	const bool running = build.IsRunning();
	const auto project = result.ProjectRoot.u8string();
	const auto heading = task ? (zh ? "构建任务" : "Build task") : preview ? (zh ? "预览构建入口变更" : "Review build entry changes")
		: (zh ? "构建入口结果" : "Build entry results");
	Wui::ModalFrameDesc desc;
	desc.Id = modalId;
	desc.Title = heading;
	desc.Size = { std::clamp(ctx.ViewportSize().x - 32, 400.0f, 720.0f), std::clamp(ctx.ViewportSize().y - 32, 280.0f, 464.0f) };
	Wui::WuiRect frame;
	bool escape = false;
	ctx.SetModal(modalId);
	if (!Wui::BeginModalFrame(ctx, desc, &frame, &escape, m_Theme)) { m_BuildEntryOpen = false; return; }
	const float x = frame.X + 16, width = frame.W - 32;
	const Wui::WuiRect viewport { x, frame.Y + 44, width - 16, frame.H - 56 - Wui::ModalFooterPadding - Wui::ModalFooterHeight };
	struct Line { std::string Id, Text; Wui::WuiColor Color; float Height; };
	std::vector<Line> rows;
	float height = 0;
	std::string report;
	const auto line = [&](const std::string& id, const std::string& text, Wui::WuiColor color)
	{
		if (text.empty()) return;
		const float h = Wui::MeasureWrappedTextHeight(text, viewport.W, 13, 4) + 8;
		rows.push_back({ "modal.build_entry." + id, text, color, h });
		height += h;
		report += text + "\n";
	};
	line("root", project, m_Theme.TextMuted);
	if (task)
	{
		const auto status = running ? std::string(zh ? "构建中，等待当前任务完成。" : "Build in progress. Wait for this task to finish.")
			: build.HasResult() ? (zh ? "上次构建退出码 " : "Last build exit code ") + std::to_string(build.ExitCode())
			: std::string(zh ? "当前没有构建任务。" : "No build task yet.");
		line("task", status, running ? m_Theme.Warning : build.HasResult() && build.ExitCode() ? m_Theme.Danger : m_Theme.Text);
		line("module", CppModuleStateText() + "  " + m_Editor.GetCppModuleStatus().Message, m_Theme.Text);
		if (!running && build.HasResult()) line("log", build.OutputTail(), m_Theme.TextMuted);
	}
	else
	{
		if (!result.Ok) line("error", result.Error, m_Theme.Danger);
		if (preview)
		{
			line("review", zh ? "尚未写入。安全应用只新增和合并。应用全部还会替换或移除所列文件。已有文件先备份到原目录。"
				: "No changes written. Safe apply adds and merges only. Apply all also replaces and removes the listed files. Existing files are backed up beside the originals.", m_Theme.Text);
			if (running) line("busy", zh ? "构建中，等待任务完成再应用。" : "Wait for the current build before applying changes.", m_Theme.Warning);
		}
		const auto list = [&](const char* key, const char* title, const std::vector<std::string>& values, Wui::WuiColor color)
		{
			std::string items;
			for (const auto& value : values) items += (items.empty() ? "" : "  ·  ") + value;
			if (!items.empty()) line(key, std::string(title) + "   " + items, color);
		};
		list("warnings", zh ? "提示" : "Warnings", result.Warnings, m_Theme.Warning);
		list("created", zh ? "新增" : "Add", result.Created, m_Theme.Text);
		list("merged", zh ? "合并并保留自定义项" : "Merge, preserving custom entries", result.Merged, m_Theme.Text);
		list("upgraded", zh ? "替换" : "Replace", result.Upgraded, m_Theme.Warning);
		list("refreshed", zh ? "更新" : "Refresh", result.Refreshed, m_Theme.Text);
		list("removed", zh ? "移除" : "Remove", result.Removed, m_Theme.Warning);
		list("skipped", zh ? "保持不变" : "Keep unchanged", result.Skipped, m_Theme.TextMuted);
		list("backups", zh ? "备份" : "Backups", result.Backups, m_Theme.TextMuted);
		if (result.Ok && !preview)
			line("next", zh ? "从项目目录运行 build.cmd，或在文件菜单中选择构建并重载 C++ 模块。"
				: "Run build.cmd in the project folder or choose Build & Reload C++ Module in the File menu.", m_Theme.TextMuted);
	}
	Wui::BeginScrollArea(ctx, viewport, height, result.Scroll, m_Theme, Wui::HashId("modal.build_entry.scroll"));
	float y = viewport.Y - result.Scroll;
	for (const auto& row : rows)
	{
		const Wui::WuiRect area { x, y, viewport.W, row.Height };
		if (ctx.ClipAllows(area))
		{
			Wui::LabelWrapped(ctx, { x, y }, row.Text, viewport.W, row.Color, 13, m_Theme, 4);
			RegisterShellAccessNode(Wui::HashId(row.Id.c_str()), "text", heading, row.Text, area, false, true, row.Text);
		}
		y += row.Height;
	}
	Wui::EndScrollArea(ctx);
	if (height > viewport.H) Wui::ScrollBar(ctx, Wui::HashId("modal.build_entry.bar"),
		{ x + width - 12, viewport.Y, 12, viewport.H }, height, viewport.H, result.Scroll, m_Theme);
	const bool changes = !result.Changes.empty();
	const bool safe = !result.Created.empty() || !result.Merged.empty();
	const Wui::ModalButtonDesc actions[] = {
		{ zh ? "安全应用" : "Safe apply", Wui::HashId("modal.build_entry.safe"), safe && !running },
		{ zh ? "备份并全部应用" : "Apply all", Wui::HashId("modal.build_entry.apply"), changes && !running },
		{ zh ? "取消" : "Cancel", Wui::HashId("modal.build_entry.cancel"), true }
	};
	const Wui::ModalButtonDesc results[] = {
		{ zh ? "复制详情" : "Copy details", Wui::HashId("modal.build_entry.copy"), !!ctx.SetClipboard },
		{ zh ? "项目目录" : "Project folder", Wui::HashId("modal.build_entry.explorer"), !project.empty() },
		{ Wui::Tr("modal.build_entry.close", "Close"), Wui::HashId("modal.build_entry.close"), true }
	};
	const int clicked = Wui::ModalButtons(ctx, frame, preview ? actions : results, 3, m_Theme);
	if (escape || clicked == 2)
	{
		m_BuildEntryOpen = false;
		ctx.ClearModal();
		m_BuildEntryResult = {};
	}
	else if (preview && !running && (clicked == 0 || clicked == 1))
	{
		std::error_code ec;
		if (CurrentProjectRoot().empty() || !std::filesystem::equivalent(CurrentProjectRoot(), result.ProjectRoot, ec))
		{
			result.Ok = false;
			result.Error = zh ? "项目已切换，请重新预览。" : "The active project changed. Review again.";
		}
		else result = Editor::ProjectScaffolder::ApplyBuildEntryPoints(result, clicked == 1);
		ctx.RecordOp("project", "build-entry", project, result.Ok ? "ok" : "failed");
	}
	else if (!preview && clicked == 0 && ctx.SetClipboard) ctx.SetClipboard(report);
	else if (!preview && clicked == 1 && !project.empty())
	{
		const auto shell = ShellExecuteW(nullptr, L"open", result.ProjectRoot.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
		if (reinterpret_cast<INT_PTR>(shell) <= 32)
			PushNotice(Wui::TrFormat("notice.build_entry.explorer_failed", "Could not open the project folder: {path}", { { "path", project } }));
	}
	Wui::EndModalFrame(ctx);
}


void EditorShell::DrawThemeCloseModal(Wui::WuiContext& ctx)
{
	const auto id = Wui::HashId("modal.theme.unsaved");
	ctx.SetModal(id);
	const auto found = m_PanelRegistry.find(m_ThemePendingClose);
	auto* page = found == m_PanelRegistry.end() ? nullptr : dynamic_cast<UiThemeEditorPanel*>(found->second.get());
	if (!page)
	{
		m_ThemePendingClose.clear();
		m_ThemeCloseResume = {};
		ctx.ClearModal();
		return;
	}
	Wui::WuiRect rect;
	bool escape = false;
	const auto title = Wui::Tr("asset.theme.close_title", "Save changes to this UI theme?");
	if (!Wui::BeginModalFrame(ctx, {id, title, {512, 188}}, &rect, &escape, m_Theme)) return;
	Wui::LiteralLabel(ctx, {rect.X + 16, rect.Y + 44, rect.W - 32, 24}, page->Title(), m_Theme.TextBright, m_Theme.FontSizeBody);
	if (!m_ThemeCloseError.empty())
		Wui::LabelWrapped(ctx, {rect.X + 16, rect.Y + 76}, m_ThemeCloseError, rect.W - 32, m_Theme.Warning, m_Theme.FontSizeSmall, m_Theme);
	const Wui::ModalButtonDesc actions[] = {
		{Wui::Tr("asset.theme.save", "Save"), Wui::HashId("modal.theme.save")},
		{Wui::Tr("asset.theme.discard", "Discard"), Wui::HashId("modal.theme.discard")},
		{Wui::Tr("asset.theme.cancel", "Cancel"), Wui::HashId("modal.theme.cancel")}
	};
	const int action = Wui::ModalButtons(ctx, rect, actions, 3, m_Theme);
	Wui::EndModalFrame(ctx);
	if (action < 0 && !escape) return;
	if (!escape && action == 0 && !page->Save(&m_ThemeCloseError)) return;
	if (!escape && action == 1) page->DiscardUnsavedChanges();
	const auto panel = std::exchange(m_ThemePendingClose, {});
	auto resume = std::exchange(m_ThemeCloseResume, {});
	ctx.ClearModal();
	if (!escape && action != 2)
	{
		// The original window close/exit owns the transaction. Closing an
		// individual tab here would remove it before the user can cancel
		// another document's save prompt.
		if (resume) resume();
		else CloseEditorPanel(panel);
	}
}

void EditorShell::DrawModals(Wui::WuiContext& ctx){
		if (DraftModalOpen()) { DrawDraftModal(ctx); return; }
		if (m_Editor.DrawExternalConflict(ctx, m_Theme)) return;
		if (!m_ThemePendingClose.empty())
		{
			DrawThemeCloseModal(ctx);
			return;
		}
		DrawWorkspaceDialog(ctx);
		DrawPrefabUnsavedModal(ctx);

		RenderImportDestinationModal(ctx);

		DrawNewCppScriptModal(ctx);

		DrawNewLuaSystemModal(ctx);

		DrawNewProjectModal(ctx);

		DrawNewPluginModal(ctx);

		DrawBuildEntryModal(ctx);
		DrawCookConfirmation(ctx);

		DrawProjectLauncherModal(ctx);

		DrawAssetPickerModal(ctx);

		const Wui::WuiId unsaved = Wui::HashId("modal.unsaved");
		if (m_Editor.ShowUnsavedModal()) ctx.SetModal(unsaved);
		else if (ctx.Modal() == unsaved) ctx.ClearModal();
		{
			Wui::WuiRect panel;
			bool escapePressed = false;
			Wui::ModalFrameDesc frameDesc;
			frameDesc.Id = unsaved;
			const auto* draft = m_Editor.PendingUiDraft();
			const bool fields = m_Editor.ReviewingFields();
			const bool saving = m_Editor.SavingAppliedFields();
			frameDesc.Title = fields ? Wui::Tr("panel.ui_designer.fields.title", "Unfinished input")
				: draft ? Wui::Tr("panel.ui_designer.exit.title", "Unsaved UI draft")
				: Wui::Tr("modal.unsaved.title", "Unsaved Changes");
			frameDesc.Size = { 460.0f, draft || fields ? 184.0f : 150.0f };
			if (Wui::BeginModalFrame(ctx, frameDesc, &panel, &escapePressed, m_Theme))
			{
				if (fields)
				{
					const auto hint = saving
						? Wui::Tr("panel.ui_designer.fields.save_hint", "Save applied changes only? Unfinished input stays in this session.")
						: Wui::Tr("panel.ui_designer.fields.leave_hint", "Unfinished input will be lost when leaving. Cancel to continue editing.");
					Wui::LabelWrapped(ctx, {panel.X + 16, panel.Y + 44}, hint, panel.W - 32,
						m_Theme.Text, m_Theme.FontSizeBody, m_Theme);
				}
				else if (draft)
				{
					std::error_code ec;
					auto relative = std::filesystem::relative(draft->File(), Paths::ProjectDir(), ec);
					const auto path = (ec || relative.empty() ? draft->File() : relative).generic_u8string();
					const float width = std::max(1.0f, panel.W - 32);
					Label(ctx, { panel.X + 16, panel.Y + 44 },
						Wui::EllipsizeMiddleToWidth(ctx, path, width, m_Theme.FontSizeBody),
						m_Theme.TextBright, m_Theme.FontSizeBody);
					const auto hint = draft->HasConflicts()
						? Wui::Tr("panel.ui_designer.exit.pending", "Save to review conflicts, or discard this draft and pending changes.")
						: Wui::Tr("panel.ui_designer.exit.prompt", "Save the changes to this file before leaving the project?");
					Wui::LabelWrapped(ctx, { panel.X + 16, panel.Y + 72 }, hint, width,
						m_Theme.Text, m_Theme.FontSizeBody, m_Theme);
				}
				else Label(ctx, { panel.X + 16, panel.Y + 48 },
					Wui::Tr("modal.unsaved.body", "The current scene has unsaved changes."), m_Theme.Text, 14.0f);
				const std::string saveLabel = fields ? (saving
					? Wui::Tr("panel.ui_designer.fields.save", "Save applied changes")
					: Wui::Tr("panel.ui_designer.fields.discard", "Discard unfinished input"))
					: Wui::Tr("modal.unsaved.save", "Save");
				const std::string noSaveLabel = draft ? Wui::Tr("panel.ui_designer.exit.discard", "Discard draft")
					: Wui::Tr("modal.unsaved.nosave", "Don't Save");
				const std::string cancelLabel = Wui::Tr("modal.unsaved.cancel", "Cancel");
				const Wui::ModalButtonDesc buttons[3] = {
					{ saveLabel.c_str(), Wui::HashId("modal.unsaved.save"), true },
					{ noSaveLabel.c_str(), Wui::HashId("modal.unsaved.nosave"), true },
					{ cancelLabel.c_str(), Wui::HashId("modal.unsaved.cancel"), true },
				};
				const Wui::ModalButtonDesc fieldButtons[2] = { buttons[0], buttons[2] };
				const int clicked = fields ? Wui::ModalButtons(ctx, panel, fieldButtons, 2, m_Theme)
					: Wui::ModalButtons(ctx, panel, buttons, 3, m_Theme);
				if (clicked == 0)
				{
					m_Editor.ResolveUnsavedModal(true);
					ctx.ClearModal();
				}
				else if (clicked == 1 && !fields)
				{
					m_Editor.ResolveUnsavedModal(false);
					ctx.ClearModal();
				}
				else if (clicked == 2 || (fields && clicked == 1) || escapePressed)
				{
					m_Editor.CancelUnsavedModal();
					ctx.ClearModal();
				}
				Wui::EndModalFrame(ctx);
			}
		}

		const Wui::WuiId error = Wui::HashId("modal.error");
		if (m_Editor.ShowErrorModal()) ctx.SetModal(error);
		else if (ctx.Modal() == error) ctx.ClearModal();
		{
			Wui::WuiRect panel;
			bool escapePressed = false;
			Wui::ModalFrameDesc frameDesc;
			frameDesc.Id = error;
			frameDesc.Title = Wui::Tr("modal.error.title", "Error");
			frameDesc.Size = { 460.0f, 150.0f };
			if (Wui::BeginModalFrame(ctx, frameDesc, &panel, &escapePressed, m_Theme))
			{
				Label(ctx, { panel.X + 16, panel.Y + 48 }, m_Editor.ErrorText(), m_Theme.Text, 14.0f);
				const std::string okLabel = Wui::Tr("modal.error.ok", "OK");
				const Wui::ModalButtonDesc buttons[1] = {
					{ okLabel.c_str(), Wui::HashId("modal.error.ok"), true },
				};
				const int clicked = Wui::ModalButtons(ctx, panel, buttons, 1, m_Theme);
				if (clicked == 0 || escapePressed)   // Esc = OK
				{
					m_Editor.ShowErrorModal() = false;
					m_Editor.ErrorText().clear();
					ctx.ClearModal();
				}
				Wui::EndModalFrame(ctx);
			}
		}

		const Wui::WuiId loadingLevel = Wui::HashId("modal.loading_level");
		if (m_Editor.IsLoadingScene()) ctx.SetModal(loadingLevel);
		else if (ctx.Modal() == loadingLevel) ctx.ClearModal();
		{
			Wui::WuiRect panel;
			Wui::ModalFrameDesc frameDesc;
			frameDesc.Id = loadingLevel;
			frameDesc.Title = Wui::Tr("modal.loading_level.title", "Opening Level");
			frameDesc.Size = { 440.0f, 140.0f };
			if (Wui::BeginModalFrame(ctx, frameDesc, &panel, nullptr, m_Theme))
			{
				const EditorLayer::SceneLoadStatus& status = m_Editor.GetSceneLoadStatus();
				const Wui::WuiRect spinnerRect { panel.X + 16.0f, panel.Y + 46.0f, 24.0f, 24.0f };
				Wui::LoadingSpinner(ctx, spinnerRect, m_Theme, 5.5f, 2.8f, true);

				const float textX = panel.X + 52.0f;
				const float maxTextW = std::max(80.0f, panel.W - 68.0f);
				const std::string levelText = Wui::EllipsizeMiddleToWidth(ctx, status.LevelName, maxTextW, 14.0f);
				Wui::Label(ctx, { textX, panel.Y + 44.0f }, levelText, m_Theme.Text, 14.0f);

				std::string stageLine = status.StageText;
				if (status.TotalCount > 0)
				{
					stageLine += " (" + std::to_string(status.DoneCount) + "/" + std::to_string(status.TotalCount) + ")";
				}
				const std::string stageTrunc = Wui::EllipsizeMiddleToWidth(ctx, stageLine, maxTextW, 12.0f);
				Wui::Label(ctx, { textX, panel.Y + 64.0f }, stageTrunc, m_Theme.TextMuted, 12.0f);

				const float pctX = panel.X + panel.W - 56.0f;
				const Wui::WuiRect barRect { panel.X + 16.0f, panel.Y + 102.0f, std::max(80.0f, panel.W - 84.0f), 12.0f };
				Wui::ProgressBar(ctx, barRect, status.Progress, m_Theme, 4.0f);

				char pctBuf[16] = {};
				const int pct = std::clamp(static_cast<int>(std::round(status.Progress * 100.0f)), 0, 100);
				std::snprintf(pctBuf, sizeof(pctBuf), "%d%%", pct);
				Wui::Label(ctx, { pctX, panel.Y + 99.0f }, pctBuf, m_Theme.Text, 13.0f);

				Wui::EndModalFrame(ctx);
			}
		}

		const Wui::WuiId cooking = Wui::HashId("modal.cooking");
		if (m_Editor.ShowCookingProgress()) ctx.SetModal(cooking);
		else if (ctx.Modal() == cooking) ctx.ClearModal();
		{
			Wui::WuiRect panel;
			bool escapePressed = false;
			Wui::ModalFrameDesc frameDesc;
			frameDesc.Id = cooking;
			frameDesc.Title = Wui::Tr("modal.packaging.title", "Packaging");
			frameDesc.Size = { 420.0f, 140.0f };
			if (Wui::BeginModalFrame(ctx, frameDesc, &panel, &escapePressed, m_Theme))
			{
				if (m_Editor.CookingFinished())
				{
					const std::string message = m_Editor.CookingSucceeded()
						? Wui::Tr("modal.packaging.finished", "Packaging finished.")
						: Wui::Tr("modal.packaging.failed", "Packaging failed: ") + m_Editor.CookingError();
					Label(ctx, { panel.X + 16, panel.Y + 48 }, message, m_Theme.Text, 14.0f);
					const std::string okLabel = Wui::Tr("modal.packaging.ok", "OK");
					const Wui::ModalButtonDesc buttons[1] = {
						{ okLabel.c_str(), Wui::HashId("modal.cooking.ok"), true },
					};
					const int clicked = Wui::ModalButtons(ctx, panel, buttons, 1, m_Theme);
					if (clicked == 0 || escapePressed)
					{
						m_Editor.ShowCookingProgress() = false;
						ctx.ClearModal();
					}
				}
				else
				{
					Label(ctx, { panel.X + 16, panel.Y + 52 },
						Wui::Tr("modal.packaging.progress", "Packaging..."), m_Theme.Text, 14.0f);
				}
				Wui::EndModalFrame(ctx);
			}
		}

	}

void EditorShell::DrawAssetPickerModal(Wui::WuiContext& ctx){
		const Wui::WuiId modalId = Wui::HashId("modal.asset_picker");
		if (m_AssetPickerModal.IsOpen())
			ctx.SetModal(modalId);
		else if (ctx.Modal() == modalId)
			ctx.ClearModal();
		if (!m_AssetPickerModal.IsOpen())
			return;

		const glm::vec2 vp = ctx.ViewportSize();
		m_AssetPickerModal.OnRender(ctx, { 0.0f, 0.0f, vp.x, vp.y }, *this);
	}

}


