#include "World/Audio/AudioSystem.h"
#include "EditorShell_Internal.h"
#include "WUI/Panels/PhysicsMaterialEditorPanel.h"
#include "WUI/Panels/SequencerPanel.h"
#include "WUI/Panels/ParticleEditorPanel.h"
#include "WUI/Panels/SoundEventEditorPanel.h"
#include "WUI/Panels/TextureSettingsPanel.h"
#include "WUI/Panels/UiDesignerPanel.h"
#include "WUI/Panels/SettingsPanel.h"
#include "WUI/UiAssetOperations.h"
#include "WUI/Panels/ScriptEditorPanel.h"
#include "WUI/Panels/BehaviorTreeEditorPanel.h"
#include "WUI/Common/EditorAssetTypes.h"
#include "WUI/Common/EditorDocumentSession.h"
#include "WUI/Common/AssetOpenService.h"
#include "WUI/Common/AssetFavoritesService.h"
#include "WUI/Panels/AssetInfoPanel.h"
#include "WUI/Panels/UiThemeEditorPanel.h"
#include "World/Animation/PoseSpaceDeformer.h"
#include "World/Gameplay/Framework/InputSettings.h"
#include "World/WUI/WuiJson.h"

namespace World
{

using namespace EditorShellDetail;

namespace
{
	std::string JsonString(const std::string& value)
	{
		return Wui::JsonValue::MakeString(value).Dump();
	}

	void WritePageIds(std::ostream& out, const std::vector<std::string>& pages)
	{
		out << '[';
		for (size_t i = 0; i < pages.size(); ++i)
			out << (i ? "," : "") << JsonString(pages[i]);
		out << ']';
	}

	void WriteGroups(std::ostream& out, const Wui::DockLayout& layout)
	{
		out << ",\"groups\":[";
		bool first = true;
		auto visit = [&](auto&& self, const Wui::DockNode& node) -> void {
			if (!node.IsTabs())
			{
				for (const auto& child : node.Children) self(self, child);
				return;
			}
			if (node.Panels.empty()) return;
			if (!first) out << ',';
			first = false;
			out << "{\"id\":" << JsonString(node.GroupId) << ",\"active\":"
				<< JsonString(node.Active < node.Panels.size() ? node.Panels[node.Active] : "")
				<< ",\"pages\":";
			WritePageIds(out, node.Panels);
			out << '}';
		};
		visit(visit, layout.Root);
		out << ']';
	}

	bool ActiveHost(const std::unique_ptr<FloatWindowHost>& host)
	{
		return host && !host->IsHidden() && !host->Empty();
	}

	const FloatWindowHost* ActiveHostAt(const std::vector<std::unique_ptr<FloatWindowHost>>& hosts, size_t index)
	{
		for (const auto& host : hosts)
			if (ActiveHost(host) && index-- == 0) return host.get();
		return nullptr;
	}
}

bool EditorShell::ReadUiScriptDraft(const std::filesystem::path& path, std::string& source, std::string& error) const
{
	for (const auto& [key, panel] : m_PanelRegistry)
	{
		const auto* tab = dynamic_cast<const ScriptEditorPanel*>(panel.get());
		if (tab && tab->ReadUiScriptDraft(path, source, error)) return true;
	}
	return false;
}

void EditorShell::OnUiAssetMoved(const std::filesystem::path& from, const std::filesystem::path& to)
{
	namespace fs = std::filesystem;
	auto& favorites = Editor::AssetFavoritesService::Get();
	favorites.Relocate(from, to);
	if (!favorites.Error().empty()) PushNotice(favorites.Error());
	const auto root = fs::absolute(World::Paths::AssetRoot()).lexically_normal();
	const auto movedPath = [&](const std::string& logical) -> std::string {
		if (logical.empty() || logical.find(':') != std::string::npos) return {};
		const auto relative = fs::u8path(logical).lexically_normal();
		if (relative.empty() || relative.has_root_path() || *relative.begin() == "..") return {};
		const auto file = (root / relative).lexically_normal();
		auto part = file.begin();
		// Compare complete components, including for case-only renames. A move
		// of "ui" must never rewrite an open file in "ui_backup".
		for (const auto& component : from)
		{
			if (part == file.end() || _wcsicmp(part->c_str(), component.c_str()) != 0) return {};
			++part;
		}
		auto destination = to;
		for (; part != file.end(); ++part) destination /= *part;
		const auto result = destination.lexically_relative(root);
		if (result.empty() || result.has_root_path() || *result.begin() == "..") return {};
		return result.generic_u8string();
	};
	// Rekey existing views in place. Closing/reopening would discard the code
	// buffer, caret and window grouping, and leave a stale entry at the old path.
	std::vector<std::pair<std::string, std::string>> renamed;
	bool changed = false;
	for (const auto& [key, panel] : m_PanelRegistry)
	{
		if (!panel || m_ViewSources.count(key)) continue;
		if (key.rfind("assetpage:ui_designer:", 0) == 0)
		{
			const auto logical = EditorDocumentAssetPath(*panel);
			const auto id = "assetpage:ui_designer:" + logical;
			if (!logical.empty() && id != key) renamed.emplace_back(key, id);
			continue;
		}
		auto* script = dynamic_cast<ScriptEditorPanel*>(panel.get());
		if (script)
		{
			script->SyncLayoutPath();
			if (key != script->Id()) { renamed.emplace_back(key, script->Id()); continue; }
		}
		const auto previous = EditorDocumentAssetPath(*panel);
		const auto moved = movedPath(previous);
		if (moved.empty() || moved == previous) continue;
		const bool filePage = key.rfind("assetpage:", 0) == 0;
		std::string next = key;
		if (filePage) next = key.substr(0, key.find(':', sizeof("assetpage:") - 1) + 1) + moved;
		else if (DynamicPanel(key) && key.size() >= previous.size() &&
			key.compare(key.size() - previous.size(), previous.size(), previous) == 0)
			next = key.substr(0, key.size() - previous.size()) + moved;
		if ((next != key && m_PanelRegistry.count(next)) ||
			!(script ? script->RelocateSource(moved) : RelocateEditorDocumentAsset(*panel, previous, moved)))
		{
			PushNotice(Wui::Tr("workspace.move.reopen", "File moved. Check the open document before saving.") + " · " + moved);
			continue;
		}
		changed = true;
		if (!filePage && DynamicPanel(key)) next = panel->Id();
		if (key != next) renamed.emplace_back(key, next);
	}
	if (auto scene = m_Editor.GetActiveScene())
		UiAssetOperations::RemapEntry(root, from, to, scene->GetWorldSettings().UiEntry);
	if (auto settings = m_PanelRegistry.find("settings"); settings != m_PanelRegistry.end())
		if (auto* panel = dynamic_cast<SettingsPanel*>(settings->second.get()))
			panel->RefreshUiEntry([&](std::string& entry) { UiAssetOperations::RemapEntry(root, from, to, entry); });
	if (!UiAssetOperations::LastMoveWarning().empty()) PushNotice(UiAssetOperations::LastMoveWarning());
	for (auto& logical : m_PendingScriptOpen)
	{
		const auto moved = movedPath(logical);
		if (moved.empty() || moved == logical) continue;
		auto origin = m_ScriptOrigins.extract(logical);
		logical = moved;
		if (!origin.empty()) { origin.key() = logical; m_ScriptOrigins.insert(std::move(origin)); }
	}
	for (const auto& [oldId, newId] : renamed)
		if (!RekeyFilePage(oldId, newId))
			PushNotice(Wui::Tr("asset.open.failed", "Cannot open asset") + " · " + newId);
	if (changed || !renamed.empty()) SaveLayout();
}

bool EditorShell::RekeyFilePage(const std::string& oldId, const std::string& newId)
{
		if (!m_PanelRegistry.count(oldId) || newId.empty() || m_PanelRegistry.count(newId)) return false;
		auto* window = FindFloatHost(oldId);
		auto entry = m_PanelRegistry.extract(oldId);
		entry.key() = newId;
		m_PanelRegistry.insert(std::move(entry));
		auto update = [&](std::string& id) { if (id == oldId) id = newId; };
		for (auto* list : { &m_Panels, &m_AttachedPanels, &m_PendingPanelCloses })
			for (auto& id : *list) update(id);
		auto updateTree = [&](auto&& self, Wui::DockNode& node) -> void {
			for (auto& id : node.Panels) update(id);
			for (auto& child : node.Children) self(self, child);
		};
		updateTree(updateTree, m_Layout.Root);
		for (auto& view : m_ViewSources) update(view.second);
		if (auto usage = m_ViewUsage.extract(oldId); !usage.empty())
		{
			usage.key() = newId;
			m_ViewUsage.insert(std::move(usage));
		}
		if (auto anchor = m_LastDockAnchors.extract(oldId); !anchor.empty())
		{
			anchor.key() = newId;
			m_LastDockAnchors.insert(std::move(anchor));
		}
		for (auto& anchor : m_LastDockAnchors) update(anchor.second);
		for (auto& item : m_PendingFloatRestore)
		{
			updateTree(updateTree, item.Layout.Root);
			for (auto* list : { &item.Layout.Floating, &item.Layout.FloatMemory })
				for (auto& entry : *list) update(entry.Panel);
			for (auto& id : item.Panels) update(id);
			update(item.Active);
		}
		for (auto* list : { &m_Layout.Floating, &m_Layout.FloatMemory })
			for (auto& item : *list) { update(item.Panel); update(item.Group); }
		for (auto* table : { &m_LastFloatRects, &m_LastFloatScreenRects })
		{
			auto position = table->extract(oldId);
			if (position.empty()) continue;
			position.key() = newId;
			table->erase(newId);
			table->insert(std::move(position));
		}
		for (auto* id : { &m_ActiveWindowTag, &m_PanelModalOwner,
			&m_TabDragPanel, &m_DragPanel, &m_MovingFloat, &m_FloatResize, &m_BringFloatFront, &m_DropTargetPanel })
			update(*id);
		update(m_MenuEditingPanel);
		update(m_LastEditingPanel);
		for (auto* id : { &m_DrawingPanel, &m_AssetOrigin, &m_WorkspaceMenuPanel, &m_DragView, &m_ClosePage })
			update(*id);
		for (auto& origin : m_ScriptOrigins) update(origin.second);
		if (window) window->RenamePanel(oldId, newId);
		return true;
}


bool EditorShell::EnsurePanelInstance(const std::string& panel)
{
	if (panel.rfind("assetpage:", 0) == 0) return EnsureFilePage(panel);
	if (!IsDeclaredPanel(panel) && !EnsureWorkspaceTool(panel)) return false;
	if (!m_PanelRegistry.count(panel))
	{
		const auto* spec = DynamicPanel(panel);
		if (!spec) return false;
		(this->*spec->Ensure)(panel);
	}
	const auto found = m_PanelRegistry.find(panel);
	return found != m_PanelRegistry.end() && found->second;
}

bool EditorShell::AiClosePanel(const std::string& panel)
{
	if (!m_Ctx || !IsDeclaredPanel(panel)) return false;
	const auto key = WorkspaceOf(panel);
	if (key.empty()) return true;
	RequestWorkspaceClose(key, panel);
	return WorkspaceOf(panel).empty();
}

bool EditorShell::AiTogglePanel(const std::string& panel)
{
	if (!m_Ctx || !IsDeclaredPanel(panel)) return false;
	if (IsIndependentPanel(panel) && std::strcmp(PanelStateLabel(panel), "hidden") != 0)
		return AiClosePanel(panel);
	if (!EnsurePanelInstance(panel)) return false;
	TogglePanel(*m_Ctx, panel);
	return true;
}

bool EditorShell::AiDetachPanel(const std::string& panel, std::string* message){
		auto fail = [message](const std::string& text)
		{
			if (message)
				*message = text;
			return false;
		};
		if (!EnsurePanelInstance(panel))
			return fail("unavailable panel '" + panel + "'");
		if (!IsIndependentPanel(panel) || m_Layout.Contains(panel))
			return MoveWorkspacePage(panel, {}, Wui::DropZone::Center);

		const char* const state = PanelStateLabel(panel);
		if (std::strcmp(state, "floating") == 0)
		{
			if (message)
				*message = "already floating: " + panel + " (independent OS window)";
			return true;
		}
		const bool wasAttached = std::strcmp(state, "attached") == 0;
		const std::string before = m_Layout.Serialize();
		OpenIndependentPanel(panel);
		FloatWindowHost* host = FindFloatHost(panel);
		if (!host || host->IsHidden())
		{
			return fail("cannot show independent window for '" + panel + "'");
		}
		if (wasAttached)
		{
			m_AttachedPanels.erase(std::remove(m_AttachedPanels.begin(), m_AttachedPanels.end(), panel),
				m_AttachedPanels.end());
			if (m_ActiveWindowTag == panel)
				m_ActiveWindowTag.clear();
		}
		if (m_Ctx)
			RecordDockChange(*m_Ctx, "detach", panel, before);
		if (m_Ctx)
			m_Ctx->RecordOp("float", "detach", panel, wasAttached ? "attached" : "opened");
		SaveLayout();
		const Wui::WuiRect rect = host->ScreenRect();
		if (message)
		{
			std::ostringstream text;
			text << (wasAttached ? "detached " : "opened floating ") << panel
				<< " (independent window at " << static_cast<int>(rect.X) << "," << static_cast<int>(rect.Y)
				<< " " << static_cast<int>(rect.W) << "x" << static_cast<int>(rect.H) << ")";
			*message = text.str();
		}
		return true;
	}


bool EditorShell::AiActivatePanel(const std::string& panel, std::string* message){
		auto fail = [message](const std::string& text)
		{
			if (message) *message = text;
			return false;
		};
		if (!EnsurePanelInstance(panel))
			return fail("unavailable panel '" + panel + "'");
		if (WorkspaceOf(panel) != "" && ActivateWorkspacePanel(panel))
		{
			if (message) *message = "activated " + panel;
			return true;
		}
		// Explicit activation names a view, even if the canonical tab closed
		// while a different view of the same document stayed on screen.
		for (const auto& [view, original] : m_ViewSources)
			if (original == panel && !WorkspaceOf(view).empty())
			{
				if (!m_DrawingPanel.empty())
				{
					m_WorkspaceActions.push_back([this, panel, target = view] {
						if (!ActivateWorkspacePanel(panel) && !WorkspaceOf(target).empty() && DocumentOf(target) == panel)
							MoveWorkspacePage(panel, target, Wui::DropZone::Center);
					});
					return true;
				}
				return MoveWorkspacePage(panel, view, Wui::DropZone::Center);
			}
		if (IsIndependentPanel(panel))
		{
			OpenPanelAttached(panel);
			if (std::strcmp(PanelStateLabel(panel), "hidden") == 0 && m_WorkspaceActions.empty())
				return fail("cannot show panel '" + panel + "'");
			if (message) *message = "activated " + panel + " (" + PanelStateLabel(panel) + ")";
			return true;
		}
		if (auto* window = FindFloatHost(panel); window && !window->IsHidden()) return ActivateWorkspacePanel(panel);
		if (Application::Get().IsMainWindowDormant()) return RouteWorkspaceOpen(panel);
		if (m_Layout.Activate(panel))
		{
			m_LastEditingPanel = panel;
			const bool leftAttachedView = !m_ActiveWindowTag.empty();
			m_ActiveWindowTag.clear();
			SaveLayout();
			if (message)
				*message = "activated " + panel + " (dock tab)"
					+ (leftAttachedView ? "; left the attached-window view" : "");
			return true;
		}
		if (!m_Ctx) return fail("no UI context yet");
		TogglePanel(*m_Ctx, panel);
		if (!m_Layout.Activate(panel)) return fail("cannot activate panel '" + panel + "'");
		m_ActiveWindowTag.clear();
		m_LastEditingPanel = panel;
		if (message) *message = "opened " + panel;
		return true;
	}


bool EditorShell::AiAttachPanel(const std::string& panel, std::string* message){
		auto fail = [message](const std::string& text)
		{
			if (message)
				*message = text;
			return false;
		};
		if (!EnsurePanelInstance(panel))
			return fail("unavailable panel '" + panel + "'");
		if (!WorkspaceNativeWindow("main")) return fail("initial workspace has closed");
		if (!IsIndependentPanel(panel)) return PlaceWorkspaceTab(panel, "main", {}, false, false);

		if (std::strcmp(PanelStateLabel(panel), "attached") == 0)
		{
			if (message)
				*message = "already attached: " + panel + " (top-bar tag active, OS window hidden)";
			return true;
		}
		const std::string before = m_Layout.Serialize();
		if (!PlaceWorkspaceTab(panel, "main", {}, false, false))
			return fail("cannot attach panel '" + panel + "'");
		if (std::strcmp(PanelStateLabel(panel), "attached") != 0)
			return fail("cannot attach panel '" + panel + "'");
		if (m_Ctx)
			RecordDockChange(*m_Ctx, "attach", panel, before);
		if (message)
			*message = std::string("attached ") + panel + " (independent window hidden; top-bar tag = "
				+ PanelTitle(panel) + ")";
		return true;
	}


bool EditorShell::AiRequestFloatCapture(const std::string& panel, const std::string& path){
		FloatWindowHost* host = FindFloatHost(panel);
		if (!host || host->IsHidden() || !host->GetPresentTarget() || path.empty())
			return false;
		Renderer::RequestPresentCapture(host->GetPresentTarget(), path,
			static_cast<uint32_t>(host->ScreenRect().W), static_cast<uint32_t>(host->ScreenRect().H));
		return true;
	}


bool EditorShell::AiRequestPreviewCapture(const std::string& panel, const std::string& path){
		const auto found = m_PanelRegistry.find(panel);
		if (found == m_PanelRegistry.end() || path.empty())
			return false;
		if (auto* material = dynamic_cast<MaterialEditorPanel*>(found->second.get()))
		{
			material->RequestPreviewCapture(path);
			return true;
		}
		if (auto* model = dynamic_cast<ModelPreviewPanel*>(found->second.get()))
		{
			model->RequestPreviewCapture(path);
			return true;
		}
		if (auto* particle = dynamic_cast<ParticleEditorPanel*>(found->second.get()))
		{
			particle->RequestPreviewCapture(path);
			return true;
		}
		return false;
	}


bool EditorShell::AiResizeWindow(const std::string& panel, float width, float height){
		FloatWindowHost* host = FindFloatHost(panel);
		if (!host || host->IsHidden())
			return false;
		const uint32_t targetWidth = static_cast<uint32_t>(std::max(240.0f, width));
		const uint32_t targetHeight = static_cast<uint32_t>(std::max(160.0f, height));
		host->SetClientSize(targetWidth, targetHeight);
		m_LastFloatRects[panel] = Wui::WuiRect { host->ScreenRect().X, host->ScreenRect().Y,
			static_cast<float>(targetWidth), static_cast<float>(targetHeight) };
		return true;
	}


std::string EditorShell::AiDescribeState() const{
		std::ostringstream out;
		out << "{";
		out << "\"docked\":[";
		bool first = true;
		std::vector<Wui::PanelId> docked;
		m_Layout.AllPanels(&docked);
		for (const Wui::PanelId& id : docked)
		{
			if (!first)
				out << ",";
			first = false;
			out << JsonString(id);
		}
		out << "],\"floating\":[";
		first = true;
		for (const Wui::DockFloat& entry : m_Layout.Floating)
		{
			if (!first)
				out << ",";
			first = false;
			out << "{\"panel\":" << JsonString(entry.Panel) << ",\"rect\":[" << entry.Rect.X << "," << entry.Rect.Y
				<< "," << entry.Rect.W << "," << entry.Rect.H << "]}";
		}
		out << "],\"independentWindows\":[";
		first = true;
		for (const std::unique_ptr<FloatWindowHost>& host : m_FloatHosts)
		{
			if (!ActiveHost(host))
				continue;
			if (!first)
				out << ",";
			first = false;
			const Wui::WuiRect rect = host->ScreenRect();
			out << "{\"panel\":" << JsonString(host->Panel()) << ",\"rect\":[" << rect.X << "," << rect.Y
				<< "," << rect.W << "," << rect.H << "],\"tabCount\":" << host->Panels().size()
				<< ",\"window\":" << JsonString(host->Key()) << ",\"generation\":" << host->Generation()
				<< ",\"active\":" << JsonString(host->ActivePanel());
			std::vector<std::string> top;
			for (const auto& tab : host->Layout().Floating) top.push_back(tab.Panel);
			out << ",\"top_group\":" << JsonString("top:" + host->Key()) << ",\"top_tabs\":";
			WritePageIds(out, top);
			WriteGroups(out, host->Layout());
			out << '}';
		}
		out << "],\"materials\":[";
		first = true;
		for (const auto& entry : m_PanelRegistry)
		{
			const auto* material = dynamic_cast<const MaterialEditorPanel*>(entry.second.get());
			if (!material)
				continue;
			const Ref<Material>& asset = material->GetMaterial();
			if (!first)
				out << ",";
			first = false;
			out << "{\"panel\":" << JsonString(entry.first) << ",\"path\":" << JsonString(material->GetMaterialPath());
			if (asset)
			{
				const MaterialDesc& desc = asset->GetDesc();
				out << ",\"albedo\":" << JsonString(desc.AlbedoTexture)
					<< ",\"normal\":" << JsonString(desc.NormalTexture)
					<< ",\"revision\":" << asset->GetRevision()
					<< ",\"baseColor\":[" << desc.BaseColor.r << "," << desc.BaseColor.g << ","
					<< desc.BaseColor.b << "," << desc.BaseColor.a << "]"
					<< ",\"blendMode\":" << static_cast<int>(desc.BlendMode);
			}
			out << "}";
		}
		std::vector<std::string> attachPanels = m_Panels;
		for (const auto& entry : m_PanelRegistry)
			if (std::find(attachPanels.begin(), attachPanels.end(), entry.first) == attachPanels.end())
				attachPanels.push_back(entry.first);
		for (const std::string& id : m_AttachedPanels)
			if (std::find(attachPanels.begin(), attachPanels.end(), id) == attachPanels.end())
				attachPanels.push_back(id);
		out << "],\"attach\":[";
		first = true;
		for (const std::string& id : attachPanels)
		{
			if (!IsDeclaredPanel(id) || !IsIndependentPanel(id))
				continue;
			if (!first)
				out << ",";
			first = false;
			out << "{\"panel\":" << JsonString(id) << ",\"state\":\"" << PanelStateLabel(id) << "\"}";
		}
		out << "],\"windows\":" << AiWindowRectsJson() << '}';
		return out.str();
	}


std::string EditorShell::AiWindowRectsJson() const{
		std::ostringstream out;
		out << "[";
		bool first = true;
		if (Application::HasInstance() && !Application::Get().IsMainWindowDormant())
		{
			int x = 0, y = 0;
			Application::Get().GetWindow().GetPosition(&x, &y);
			std::vector<Wui::PanelId> docked;
			m_Layout.AllPanels(&docked);
			auto active = m_ActiveWindowTag;
			if (active.empty() && m_Layout.IsActive(m_LastEditingPanel)) active = m_LastEditingPanel;
			if (active.empty())
				for (const auto& id : docked) if (m_Layout.IsActive(id)) { active = id; break; }
			out << "{\"window\":\"main\",\"x\":" << x << ",\"y\":" << y
				<< ",\"w\":" << Application::Get().GetWindow().GetWidth()
				<< ",\"h\":" << Application::Get().GetWindow().GetHeight()
				<< ",\"visible\":true,\"state\":\"main\",\"generation\":1,\"active\":" << JsonString(active)
				<< ",\"tabs\":" << docked.size() + m_AttachedPanels.size() << ",\"attached\":";
			WritePageIds(out, m_AttachedPanels);
			out << ",\"top_group\":\"top:main\",\"top_tabs\":";
			WritePageIds(out, m_AttachedPanels);
			WriteGroups(out, m_Layout);
			out << '}';
			first = false;
		}
		for (const std::unique_ptr<FloatWindowHost>& host : m_FloatHosts)
		{
			if (!ActiveHost(host)) continue;
			if (!first)
				out << ",";
			first = false;
			const Wui::WuiRect rect = host->ScreenRect();
			out << "{\"window\":" << JsonString(host->Key()) << ",\"generation\":" << host->Generation()
				<< ",\"active\":" << JsonString(host->ActivePanel()) << ",\"x\":" << rect.X << ",\"y\":" << rect.Y
				<< ",\"w\":" << rect.W << ",\"h\":" << rect.H
				<< ",\"visible\":true,\"state\":\"" << PanelStateLabel(host->Panel())
				<< "\",\"tabs\":" << host->Panels().size();
			std::vector<std::string> top;
			for (const auto& tab : host->Layout().Floating) top.push_back(tab.Panel);
			out << ",\"top_group\":" << JsonString("top:" + host->Key()) << ",\"top_tabs\":";
			WritePageIds(out, top);
			WriteGroups(out, host->Layout());
			out << '}';
		}
		out << "]";
		return out.str();
	}


std::string EditorShell::IndependentWindowPanel(size_t index) const{
		const auto* host = ActiveHostAt(m_FloatHosts, index);
		return host ? host->Panel() : std::string{};
	}


size_t EditorShell::IndependentWindowCount() const{
		return static_cast<size_t>(std::count_if(m_FloatHosts.begin(), m_FloatHosts.end(), ActiveHost));
	}


std::string EditorShell::IndependentWindowLabel(size_t index) const{
		const auto* host = ActiveHostAt(m_FloatHosts, index);
		if (!host) return {};
		std::string label;
		for (size_t i = 0; i < host->Panels().size(); ++i)
		{
			if (i != 0)
				label += " | ";
			label += PanelTitle(host->Panels()[i]);
		}
		return label;
	}


FloatWindowHost* EditorShell::FindFloatHost(const std::string& panel){
		return const_cast<FloatWindowHost*>(static_cast<const EditorShell&>(*this).FindFloatHost(panel));
	}

const FloatWindowHost* EditorShell::FindFloatHost(const std::string& panel) const{
		const FloatWindowHost* hidden = nullptr;
		for (const std::unique_ptr<FloatWindowHost>& host : m_FloatHosts)
		{
			if (!host || !host->Contains(panel)) continue;
			if (!host->IsHidden()) return host.get();
			hidden = host.get();
		}
		return hidden;
	}


void EditorShell::EraseFloatHost(FloatWindowHost* host){
		if (!host)
			return;
		for (const std::string& panel : host->Panels())
			m_LastFloatScreenRects.erase(panel);
		if (auto* log = dynamic_cast<OperationsPanel*>(FindEditorPanel("operations")))
			log->Forget(host->Context());
		m_FloatHosts.erase(std::remove_if(m_FloatHosts.begin(), m_FloatHosts.end(),
			[&](const std::unique_ptr<FloatWindowHost>& candidate) { return candidate.get() == host; }),
			m_FloatHosts.end());
	}


void EditorShell::OpenOrFocusIndependentWindow(const std::string& panel){
		if (std::find(m_AttachedPanels.begin(), m_AttachedPanels.end(), panel) != m_AttachedPanels.end())
		{
			m_ActiveWindowTag = panel;
			return;
		}

		if (FloatWindowHost* host = FindFloatHost(panel))
		{
			if (host->IsHidden())
				host->SetHidden(false);
			host->ActivatePanel(panel);
			host->Focus();
			return;
		}

		AiActivatePanel(panel, nullptr);
	}

void EditorShell::FocusIndependentWindow(const std::string& panel){
		if (FloatWindowHost* host = FindFloatHost(panel))
			host->Focus();
	}

void EditorShell::ActivatePanel(const std::string& panel){
		AiActivatePanel(panel, nullptr);
	}


void EditorShell::EnsureClothPanelFromId(const std::string& panelId)
{
	if (panelId.rfind(kClothPanelPrefix, 0) != 0 || m_PanelRegistry.count(panelId)) return;
	const std::string logical = panelId.substr(std::strlen(kClothPanelPrefix));
	if (logical.empty()) return;
	m_PanelRegistry.emplace(panelId, std::make_unique<ClothAssetEditorPanel>(logical));
	if (std::find(m_Panels.begin(), m_Panels.end(), panelId) == m_Panels.end())
		m_Panels.push_back(panelId);
}

void EditorShell::OpenMaterialEditor(const std::string& path){
		const std::string panelId = std::string(kMaterialPanelPrefix) + MaterialLibrary::NormalizePath(path);
		if (m_PanelRegistry.find(panelId) == m_PanelRegistry.end())
		{
			auto panel = std::make_unique<MaterialEditorPanel>(path);
			panel->OpenMaterial(path);
			m_PanelRegistry.emplace(panelId, std::move(panel));
			m_Panels.push_back(panelId);
			m_Layout.FloatMemory.push_back({ panelId, Wui::WuiRect { 200.0f, 170.0f, 760.0f, 470.0f } });
		}
		OpenPanelAttached(panelId);
	}


void EditorShell::EnsureMaterialPanelFromId(const std::string& panelId){
		if (m_PanelRegistry.find(panelId) != m_PanelRegistry.end())
			return;
		if (panelId.compare(0, std::strlen(kMaterialPanelPrefix), kMaterialPanelPrefix) != 0)
			return;
		const std::string path = panelId.substr(std::strlen(kMaterialPanelPrefix));
		if (path == "(unsaved)")
			return;
		auto panel = std::make_unique<MaterialEditorPanel>(path);
		panel->OpenMaterial(path);
		m_PanelRegistry.emplace(panelId, std::move(panel));
		if (std::find(m_Panels.begin(), m_Panels.end(), panelId) == m_Panels.end())
			m_Panels.push_back(panelId);
	}

void EditorShell::OpenAtlasEditor(const std::string& logicalPath)
{
	std::string path = logicalPath;
	std::replace(path.begin(), path.end(), '\\', '/');
	if (path.empty()) return;
	const std::string panelId = "atlas:" + path;
	if (m_PanelRegistry.find(panelId) == m_PanelRegistry.end())
	{
		auto panel = std::make_unique<SpriteAtlasEditorPanel>(path);
		m_PanelRegistry.emplace(panelId, std::move(panel));
		m_Panels.push_back(panelId);
		m_Layout.FloatMemory.push_back({ panelId, Wui::WuiRect { 200.0f, 150.0f, 820.0f, 540.0f } });
	}
	OpenPanelAttached(panelId);
}

void EditorShell::EnsureAtlasPanelFromId(const std::string& panelId)
{
	if (m_PanelRegistry.find(panelId) != m_PanelRegistry.end())
		return;
	if (panelId.rfind("atlas:", 0) != 0)
		return;
	const std::string path = panelId.substr(6);
	auto panel = std::make_unique<SpriteAtlasEditorPanel>(path);
	m_PanelRegistry.emplace(panelId, std::move(panel));
	if (std::find(m_Panels.begin(), m_Panels.end(), panelId) == m_Panels.end())
		m_Panels.push_back(panelId);
}

SpriteAtlasEditorPanel* EditorShell::FindAtlasPanel(const std::string& logicalPath)
{
	std::string path = logicalPath;
	std::replace(path.begin(), path.end(), '\\', '/');
	const std::string panelId = "atlas:" + path;
	auto it = m_PanelRegistry.find(panelId);
	if (it != m_PanelRegistry.end())
		return dynamic_cast<SpriteAtlasEditorPanel*>(it->second.get());
	return nullptr;
}

void EditorShell::OpenAnimationEditor(const std::string& logicalPath)
{
	std::string path = logicalPath;
	std::replace(path.begin(), path.end(), '\\', '/');
	if (path.empty()) return;
	const std::string panelId = "anim:" + path;
	if (m_PanelRegistry.find(panelId) == m_PanelRegistry.end())
	{
		auto panel = std::make_unique<SpriteAnimationEditorPanel>(path);
		m_PanelRegistry.emplace(panelId, std::move(panel));
		m_Panels.push_back(panelId);
		m_Layout.FloatMemory.push_back({ panelId, Wui::WuiRect { 220.0f, 160.0f, 820.0f, 540.0f } });
	}
	OpenPanelAttached(panelId);
}

void EditorShell::EnsureAnimationPanelFromId(const std::string& panelId)
{
	if (m_PanelRegistry.find(panelId) != m_PanelRegistry.end())
		return;
	if (panelId.rfind("anim:", 0) != 0)
		return;
	const std::string path = panelId.substr(5);
	auto panel = std::make_unique<SpriteAnimationEditorPanel>(path);
	m_PanelRegistry.emplace(panelId, std::move(panel));
	if (std::find(m_Panels.begin(), m_Panels.end(), panelId) == m_Panels.end())
		m_Panels.push_back(panelId);
}

SpriteAnimationEditorPanel* EditorShell::FindAnimationPanel(const std::string& logicalPath)
{
	std::string path = logicalPath;
	std::replace(path.begin(), path.end(), '\\', '/');
	const std::string panelId = "anim:" + path;
	auto it = m_PanelRegistry.find(panelId);
	if (it != m_PanelRegistry.end())
		return dynamic_cast<SpriteAnimationEditorPanel*>(it->second.get());
	return nullptr;
}

void EditorShell::OpenTilemapEditor(const std::string& logicalPath)
{
	std::string path = logicalPath;
	std::replace(path.begin(), path.end(), '\\', '/');
	if (path.empty()) return;
	const std::string panelId = "tilemap:" + path;
	if (m_PanelRegistry.find(panelId) == m_PanelRegistry.end())
	{
		auto panel = std::make_unique<TilemapEditorPanel>(path);
		m_PanelRegistry.emplace(panelId, std::move(panel));
		m_Panels.push_back(panelId);
		m_Layout.FloatMemory.push_back({ panelId, Wui::WuiRect { 240.0f, 170.0f, 880.0f, 580.0f } });
	}
	OpenPanelAttached(panelId);
}

void EditorShell::EnsureTilemapPanelFromId(const std::string& panelId)
{
	if (m_PanelRegistry.find(panelId) != m_PanelRegistry.end())
		return;
	if (panelId.rfind("tilemap:", 0) != 0)
		return;
	const std::string path = panelId.substr(8);
	auto panel = std::make_unique<TilemapEditorPanel>(path);
	m_PanelRegistry.emplace(panelId, std::move(panel));
	if (std::find(m_Panels.begin(), m_Panels.end(), panelId) == m_Panels.end())
		m_Panels.push_back(panelId);
}

TilemapEditorPanel* EditorShell::FindTilemapPanel(const std::string& logicalPath)
{
	std::string path = logicalPath;
	std::replace(path.begin(), path.end(), '\\', '/');
	const std::string panelId = "tilemap:" + path;
	auto it = m_PanelRegistry.find(panelId);
	if (it != m_PanelRegistry.end())
		return dynamic_cast<TilemapEditorPanel*>(it->second.get());
	return nullptr;
}

void EditorShell::OpenRuleTileEditor(const std::string& logicalPath)
{
	std::string path = logicalPath;
	std::replace(path.begin(), path.end(), '\\', '/');
	if (path.empty()) return;
	const std::string panelId = "ruletile:" + path;
	if (m_PanelRegistry.find(panelId) == m_PanelRegistry.end())
	{
		auto panel = std::make_unique<RuleTileEditorPanel>(path);
		m_PanelRegistry.emplace(panelId, std::move(panel));
		m_Panels.push_back(panelId);
		m_Layout.FloatMemory.push_back({ panelId, Wui::WuiRect { 220.0f, 150.0f, 960.0f, 620.0f } });
	}
	OpenPanelAttached(panelId);
}

void EditorShell::EnsureRuleTilePanelFromId(const std::string& panelId)
{
	if (m_PanelRegistry.find(panelId) != m_PanelRegistry.end())
		return;
	if (panelId.rfind("ruletile:", 0) != 0)
		return;
	const std::string path = panelId.substr(9);
	auto panel = std::make_unique<RuleTileEditorPanel>(path);
	m_PanelRegistry.emplace(panelId, std::move(panel));
	if (std::find(m_Panels.begin(), m_Panels.end(), panelId) == m_Panels.end())
		m_Panels.push_back(panelId);
}

RuleTileEditorPanel* EditorShell::FindRuleTilePanel(const std::string& logicalPath)
{
	std::string path = logicalPath;
	std::replace(path.begin(), path.end(), '\\', '/');
	const std::string panelId = "ruletile:" + path;
	auto it = m_PanelRegistry.find(panelId);
	if (it != m_PanelRegistry.end())
		return dynamic_cast<RuleTileEditorPanel*>(it->second.get());
	return nullptr;
}


void EditorShell::EnsureUiThemePanelFromId(const std::string& panelId)
{
	if (panelId.rfind(kUiThemePanelPrefix, 0) != 0 || m_PanelRegistry.count(panelId)) return;
	Editor::AssetOpenTarget target;
	std::string error;
	if (!Editor::AssetOpenService::Resolve(panelId.substr(std::strlen(kUiThemePanelPrefix)), target, error) ||
		(target.Type.Kind != EditorAssetKind::UiTheme && target.Type.Kind != EditorAssetKind::UiPackage)) return;
	m_PanelRegistry.emplace(panelId, std::make_unique<UiThemeEditorPanel>(target.Logical));
	if (std::find(m_Panels.begin(), m_Panels.end(), panelId) == m_Panels.end()) m_Panels.push_back(panelId);
}

void EditorShell::EnsureAssetInfoPanelFromId(const std::string& panelId)
{
	if (panelId.rfind(kAssetInfoPanelPrefix, 0) != 0 || m_PanelRegistry.count(panelId)) return;
	Editor::AssetOpenTarget target;
	std::string error;
	if (!Editor::AssetOpenService::Resolve(panelId.substr(std::strlen(kAssetInfoPanelPrefix)), target, error)) return;
	m_PanelRegistry.emplace(panelId, std::make_unique<AssetInfoPanel>(target.Logical));
	if (std::find(m_Panels.begin(), m_Panels.end(), panelId) == m_Panels.end()) m_Panels.push_back(panelId);
}

void EditorShell::OpenAsset(const std::string& rawPath)
{
	Editor::AssetOpenTarget target;
	std::string error;
	if (!ResolveEditorDocumentTarget(rawPath, target, error))
	{
		Notify(error);
		return;
	}
	const auto& logical = target.Logical;
	const auto& path = target.File;
	const auto activate = [&](const std::string& id) {
		if (EnsurePanelInstance(id) && (RouteWorkspaceOpen(id) || AiActivatePanel(id, &error))) return true;
		Notify(Wui::Tr("asset.open.failed", "Cannot open asset") + " · " + logical + " · " + error);
		return false;
	};
	using Kind = EditorAssetKind;
	try
	{
		switch (target.Type.Kind)
		{
		case Kind::UiDocument:
		{
			// Parse before switching tabs, so a corrupt layout cannot replace
			// the visible draft or claim to have opened successfully.
			const auto session = UiDocumentSession::Open(path, &error);
			if (!session || (session->TextInvalid() && !UiDocumentSession::IsLuau(path)))
			{
				Notify(Wui::Tr("asset.open.failed", "Cannot open asset") + " · " + logical + " · "
					+ (session ? session->Diagnostic() : error));
				return;
			}
			RouteFileAsset("ui_designer", logical);
			return;
		}
		case Kind::UiTheme:
		case Kind::UiPackage:
			activate(std::string(kUiThemePanelPrefix) + logical);
			return;
		case Kind::Scene: OpenScene(path); return;
		case Kind::Material:
		case Kind::Shader: OpenMaterialEditor(logical); return;
		case Kind::Cloth: activate(std::string(kClothPanelPrefix) + logical); return;
		case Kind::SpriteAtlas:
		{
			OpenAtlasEditor(logical);
			auto* panel = FindAtlasPanel(logical);
			if (!panel || !panel->GetAtlas())
				Notify(Wui::Tr("asset.open.failed", "Cannot open asset") + " · " + logical);
			else if (!target.Sprite.empty() && !panel->SelectSprite(target.Sprite))
				Notify(Wui::Tr("asset.open.no_sprite", "Sprite not found in the atlas") + " · " + target.Sprite);
			return;
		}
		case Kind::BehaviorTree:
		case Kind::Blackboard:
		case Kind::EQSQuery: OpenBehaviorTreeEditor(logical); return;
		case Kind::Sequence: OpenSequencer(logical); return;
		case Kind::AnimGraph: OpenAnimGraph(logical); return;
		case Kind::SpriteAnimation: OpenAnimationEditor(logical); return;
		case Kind::Tilemap: OpenTilemapEditor(logical); return;
		case Kind::RuleTile: OpenRuleTileEditor(logical); return;
		case Kind::PhysicsMaterial: OpenPhysicsMaterialEditor(logical); return;
		case Kind::Curve: OpenCurveEditor(logical); return;
		case Kind::PCG: OpenPcgEditor(logical); return;
		case Kind::VFX: OpenParticleEditor(logical); return;
		case Kind::Script: OpenScriptEditor(logical); return;
		case Kind::CppHeader:
		case Kind::CppSource: OpenScriptEditor(path.generic_u8string()); return;
		case Kind::ModelSource:
		case Kind::TextureSource:
		{
			if (auto* browser = ContentBrowserPanelInstance())
				{
					browser->OpenSourceAsset(path);
					return;
				}
			Notify(Wui::Tr("asset.open.no_import", "The content browser is unavailable for import."));
			return;
		}
		case Kind::PoseSpaceDeformer:
		{
			PoseSpaceDeformerData data;
			if (!PoseSpaceDeformerIO::ReadFile(path.string(), data, &error))
			{
				Notify(Wui::Tr("asset.open.failed", "Cannot open asset") + " · " + logical + " · " + error);
				return;
			}
			Notify(Wui::TrFormat("panel.content_browser.psd_opened",
				"Pose Space Deformer '{name}': {samples} pose samples, {drivers} driver bones",
				{ { "name", data.Name }, { "samples", std::to_string(data.Samples.size()) },
				  { "drivers", std::to_string(data.DriverBones.size()) } }));
			OpenModelPreview(logical);
			return;
		}
		case Kind::Model:
		case Kind::Skeleton:
		case Kind::AnimationClip: OpenModelPreview(logical); return;
		case Kind::Prefab: OpenPrefabWindow(logical); return;
		case Kind::Audio:
			if (LowerExtension(path) == ".wsound") OpenSoundEventEditor(logical);
			else Audio::AudioSystem::Get().PostEvent2D(path.generic_u8string(), 1.0f, 1.0f, false);
			return;
		case Kind::Input:
		{
			const auto& configured = InputSettings::Get().MapPath;
			if (logical == (configured.empty() ? "input.weinput" : configured))
			{
				activate("input");
				return;
			}
			activate(std::string(kAssetInfoPanelPrefix) + logical);
			return;
		}
		case Kind::TextureAsset:
			RouteFileAsset("texture_settings", logical);
			return;
		default:
		{
			// Non-authorable files still have an explicit, safe read-only view.
			const auto id = std::string(kAssetInfoPanelPrefix) + logical;
			if (const auto it = m_PanelRegistry.find(id); it != m_PanelRegistry.end())
				if (auto* panel = dynamic_cast<AssetInfoPanel*>(it->second.get())) panel->Reload();
			activate(id);
			return;
		}
		}
	}
	catch (const std::exception& e)
	{
		Notify(Wui::Tr("asset.open.failed", "Cannot open asset") + " · " + logical + " · " + e.what());
	}
}

void EditorShell::OpenPhysicsMaterialEditor(const std::string& logicalPath)
{
	if (!logicalPath.empty()) RouteFileAsset("physics_material_editor", logicalPath);
	else OpenOrFocusIndependentWindow("physics_material_editor");
}

void EditorShell::OpenSequencer(const std::string& logicalPath)
{
	std::string path = logicalPath;
	std::replace(path.begin(), path.end(), '\\', '/');
	if (SequencerPanel* seqPanel = GetSequencerPanel())
	{
		seqPanel->SetEditorControlYielded(false);
		if (!path.empty())
			seqPanel->LoadAsset(path);
	}
	else if (!path.empty())
	{
		SequencerPanel::RequestOpenAsset(path);
	}

	if (RouteWorkspaceOpen("sequencer_panel"))
	{
		SyncSequencerSceneControl(m_Editor.GetDocument().GetScene().get(), !IsReadOnlyMode());
		return;
	}
	if (m_Layout.Contains("sequencer_panel"))
	{
		std::function<bool(Wui::DockNode&)> activateTab = [&](Wui::DockNode& node) -> bool
		{
			if (node.IsTabs())
			{
				for (size_t i = 0; i < node.Panels.size(); ++i)
				{
					if (node.Panels[i] == "sequencer_panel")
					{
						node.Active = i;
						return true;
					}
				}
				return false;
			}
			for (Wui::DockNode& child : node.Children)
				if (activateTab(child))
					return true;
			return false;
		};
		activateTab(m_Layout.Root);
		if (m_ActiveWindowTag == "sequencer_panel")
			m_ActiveWindowTag.clear();
		SyncSequencerSceneControl(m_Editor.GetDocument().GetScene().get(), !IsReadOnlyMode());
		SaveLayout();
		return;
	}

	if (m_Layout.IsFloating("sequencer_panel"))
	{
		if (m_ActiveWindowTag == "sequencer_panel")
			m_ActiveWindowTag.clear();
		SyncSequencerSceneControl(m_Editor.GetDocument().GetScene().get(), !IsReadOnlyMode());
		return;
	}

	std::string anchor;
	Wui::DropZone dropZone = Wui::DropZone::Bottom;
	if (const auto remembered = m_LastDockAnchors.find("sequencer_panel");
		remembered != m_LastDockAnchors.end() && m_Layout.Contains(remembered->second))
	{
		anchor = remembered->second;
	}
	else if (m_Layout.Contains("view"))
	{
		anchor = "view";
		dropZone = Wui::DropZone::Bottom;
	}
	else if (m_Layout.Contains("content_browser"))
	{
		anchor = "content_browser";
		dropZone = Wui::DropZone::Center;
	}
	else
	{
		anchor = m_Layout.FirstPanel();
		dropZone = Wui::DropZone::Bottom;
	}

	if (anchor.empty())
	{
		Wui::DockLayout fresh;
		fresh.Root.Panels.push_back("sequencer_panel");
		fresh.Root.Active = 0;
		m_Layout = std::move(fresh);
	}
	else
	{
		m_Layout.AddTab("sequencer_panel", anchor, dropZone);
		m_LastDockAnchors["sequencer_panel"] = anchor;
	}

	if (m_ActiveWindowTag == "sequencer_panel")
		m_ActiveWindowTag.clear();
	SyncSequencerSceneControl(m_Editor.GetDocument().GetScene().get(), !IsReadOnlyMode());
	SaveLayout();
}

void EditorShell::OpenParticleEditor(const std::string& logicalPath)
{
	if (!logicalPath.empty()) RouteFileAsset("particle_editor", logicalPath);
	else OpenOrFocusIndependentWindow("particle_editor");
}

void EditorShell::OpenSoundEventEditor(const std::string& logicalPath)
{
	if (!logicalPath.empty()) RouteFileAsset("sound_event_editor", logicalPath);
	else OpenOrFocusIndependentWindow("sound_event_editor");
}


void EditorShell::OpenModelPreview(const std::string& logicalPath){
		std::string path = logicalPath;
		std::replace(path.begin(), path.end(), '\\', '/');
		if (path.empty())
			return;
		const std::string panelId = std::string(kModelPanelPrefix) + path;
		if (m_PanelRegistry.find(panelId) == m_PanelRegistry.end())
		{
			auto panel = std::make_unique<ModelPreviewPanel>(path);
			m_PanelRegistry.emplace(panelId, std::move(panel));
			m_Panels.push_back(panelId);
			m_Layout.FloatMemory.push_back({ panelId, Wui::WuiRect { 220.0f, 160.0f, 620.0f, 660.0f } });
		}
		OpenPanelAttached(panelId);
	}


void EditorShell::OpenPrefabWindow(const std::string& logicalPath){
		OpenPrefabWindowChecked(logicalPath, nullptr);
	}


bool EditorShell::OpenPrefabWindowChecked(const std::string& logicalPath, std::string* message){
		std::string path = logicalPath;
		std::replace(path.begin(), path.end(), '\\', '/');
		if (path.empty())
		{
			if (message)
				*message = "empty prefab path";
			return false;
		}
		const std::string panelId = std::string(kPrefabPanelPrefix) + path;
		PrefabPanel* panel = nullptr;
		if (const auto found = m_PanelRegistry.find(panelId); found != m_PanelRegistry.end())
		{
			panel = dynamic_cast<PrefabPanel*>(found->second.get());
		}
		else
		{
			auto created = std::make_unique<PrefabPanel>(path);
			panel = created.get();
			m_PanelRegistry.emplace(panelId, std::move(created));
			m_Panels.push_back(panelId);
			m_Layout.FloatMemory.push_back({ panelId, Wui::WuiRect { 220.0f, 160.0f, 620.0f, 560.0f } });
		}
		if (!panel)
		{
			if (message)
				*message = "panel id '" + panelId + "' is not a prefab window";
			return false;
		}
		const bool readable = panel->ReloadNow(m_Editor.GetActiveScene().get(), message);
		OpenPanelAttached(panelId);
		return readable;
	}


bool EditorShell::SetPrefabPanelField(const std::string& panelId, const std::string& component, const std::string& field, const std::string& value, const std::string& axis, std::string* message){
		PrefabPanel* prefab = PrefabPanelById(panelId);
		if (!prefab)
		{
			if (message)
				*message = "no prefab window for panel '" + panelId + "'";
			return false;
		}
		return prefab->SetEditableField(component, field, value, axis, message);
	}


void EditorShell::RequestImportDestination(const std::string& sourcePath){
		if (sourcePath.empty())
			return;
		m_ImportSourcePath = std::filesystem::path(sourcePath);
		m_ImportStatus.clear();
		m_ImportTreeRoot = World::Paths::AssetRoot();
		m_ImportDestDir = m_ImportTreeRoot;
		if (auto* browser = ContentBrowserPanelInstance())
		{
			const std::string panel = browser->Id();
			if (WorkspaceOf(panel).empty() && !RouteWorkspaceOpen(panel))
				DockPanelBackToTree(panel);
			m_ImportDestDir = browser->CurrentDirectory();
		}
		ScanImportTree();
		m_ImportTreeOpen.clear();
		for (std::filesystem::path dir = m_ImportDestDir; dir != m_ImportTreeRoot && dir.has_relative_path();)
		{
			m_ImportTreeOpen.insert(dir);
			const std::filesystem::path parent = dir.parent_path();
			if (parent == dir)
				break;
			dir = parent;
		}
		m_ImportTreeOpen.insert(m_ImportTreeRoot);
		m_ImportTreeScroll = 0.0f;
		m_ImportModalOpen = true;
		if (m_Ctx)
		{
			m_Ctx->CloseAllPopups();
			m_Ctx->SetFocus(0);
			m_Ctx->RecordOp("import", "dest-open", m_ImportSourcePath.filename().string(), "");
		}
		WLD_CORE_INFO("[import] Select import destination (window modal): {0}", sourcePath);
	}


void EditorShell::Notify(const std::string& message){
		PushNotice(message);
	}


void EditorShell::ScanImportTree(){
		m_ImportTree.clear();
		std::error_code scanError;
		std::filesystem::recursive_directory_iterator scanIt(m_ImportTreeRoot,
			std::filesystem::directory_options::skip_permission_denied, scanError);
		const std::filesystem::recursive_directory_iterator scanEnd;
		for (; scanIt != scanEnd; scanIt.increment(scanError))
		{
			if (scanError)
				break;
			const std::filesystem::directory_entry& entry = *scanIt;
			std::error_code entryError;
			if (!entry.is_directory(entryError))
				continue;
			ImportTreeRow row;
			row.Path = entry.path();
			row.Depth = scanIt.depth() + 1;
			std::error_code childError;
			for (const std::filesystem::directory_entry& child : std::filesystem::directory_iterator(row.Path,
				std::filesystem::directory_options::skip_permission_denied, childError))
			{
				if (childError)
					break;
				std::error_code childDirError;
				if (child.is_directory(childDirError))
				{
					row.HasChildren = true;
					break;
				}
			}
			m_ImportTree.push_back(std::move(row));
		}
		std::sort(m_ImportTree.begin(), m_ImportTree.end(),
			[](const ImportTreeRow& a, const ImportTreeRow& b) { return a.Path < b.Path; });
		ImportTreeRow rootRow;
		rootRow.Path = m_ImportTreeRoot;
		rootRow.Depth = 0;
		rootRow.HasChildren = !m_ImportTree.empty();
		m_ImportTree.insert(m_ImportTree.begin(), std::move(rootRow));
	}


void EditorShell::RenderImportDestinationModal(Wui::WuiContext& ctx){
		const Wui::WuiId modalId = Wui::HashId("modal.importdest");
		if (m_ImportModalOpen)
			ctx.SetModal(modalId);
		else if (ctx.Modal() == modalId)
			ctx.ClearModal();

		const auto logicalText = [this](const std::filesystem::path& dir)
		{
			const std::string relative = dir.lexically_relative(m_ImportTreeRoot).generic_string();
			return (relative.empty() || relative == ".") ? std::string("(Content Root)") : relative;
		};

		Wui::WuiRect panel;
		bool escapePressed = false;
		Wui::ModalFrameDesc frameDesc;
		frameDesc.Id = modalId;
		frameDesc.Title = Wui::Tr("modal.import_dest.title", "Select Import Destination");
		frameDesc.Size = { 560.0f, 440.0f };
		if (!Wui::BeginModalFrame(ctx, frameDesc, &panel, &escapePressed, m_Theme))
			return;

		const float pad = 16.0f;
		const std::string importInfo = Wui::Tr("modal.import_dest.source_file", "Source file: ")
			+ m_ImportSourcePath.filename().string()
			+ Wui::Tr("modal.import_dest.dest_dir", "  - import to: ") + logicalText(m_ImportDestDir);
		Wui::Label(ctx, { panel.X + pad, panel.Y + 40.0f },
			importInfo,
			m_Theme.TextMuted, 13.0f);

		const float statusH = 20.0f;
		const float statusY = panel.Y + panel.H - Wui::ModalFooterPadding - Wui::ModalFooterHeight - 6.0f - statusH;
		const Wui::WuiRect treeArea { panel.X + pad, panel.Y + 62.0f, panel.W - pad * 2.0f,
			std::max(40.0f, statusY - 8.0f - (panel.Y + 62.0f)) };
		Wui::PanelBackground(ctx, treeArea, { 0.09f, 0.095f, 0.10f, 1 });

		std::vector<const ImportTreeRow*> visibleRows;
		std::vector<Wui::TreeViewItem> treeItems;
		std::vector<Wui::WuiId> treeItemIds;
		std::vector<bool> openAtDepth;
		for (const ImportTreeRow& row : m_ImportTree)
		{
			if (row.Depth > 0)
			{
				if (row.Depth - 1 >= static_cast<int>(openAtDepth.size()))
					continue;
				if (!openAtDepth[row.Depth - 1])
					continue;
			}
			if (static_cast<int>(openAtDepth.size()) > row.Depth)
				openAtDepth.resize(static_cast<size_t>(row.Depth));
			const bool expanded = m_ImportTreeOpen.find(row.Path) != m_ImportTreeOpen.end();
			openAtDepth.push_back(expanded);

			const std::filesystem::path rel = row.Path.lexically_relative(m_ImportTreeRoot);
			const std::string relText = (rel == ".") ? std::string() : rel.generic_string();
			Wui::TreeViewItem item;
			item.Id = Wui::HashId(relText.empty() ? "import.dest.tree.root"
				: ("import.dest.tree." + relText).c_str());
			item.Label = row.Path.filename().string();
			item.Depth = row.Depth;
			item.HasChildren = row.HasChildren;
			item.Expanded = expanded;
			item.Selected = m_ImportDestDir == row.Path;
			visibleRows.push_back(&row);
			treeItemIds.push_back(item.Id);
			treeItems.push_back(std::move(item));
		}
		const Wui::TreeViewResult tree = Wui::TreeView(ctx, treeArea, treeItems, 20.0f, m_ImportTreeScroll, m_Theme);
		for (size_t i = 0; i < visibleRows.size(); ++i)
		{
			const ImportTreeRow& row = *visibleRows[i];
			if (tree.ClickedArrow == static_cast<int>(i))
			{
				if (treeItems[i].Expanded)
					m_ImportTreeOpen.erase(row.Path);
				else
					m_ImportTreeOpen.insert(row.Path);
			}
			else if (tree.Clicked == static_cast<int>(i))
			{
				m_ImportDestDir = row.Path;
			}
			if (i < tree.ItemRects.size() && treeItemIds[i] != 0)
			{
				const Wui::WuiRect& rowRect = tree.ItemRects[i];
				const float rowCenterY = rowRect.Y + rowRect.H * 0.5f;
				if (rowRect.W > 0.0f && rowRect.H > 0.0f
					&& rowCenterY >= treeArea.Y && rowCenterY <= treeArea.Y + treeArea.H)
				{
					Wui::WuiAccessNode rowNode;
					rowNode.Id = treeItemIds[i];
					rowNode.Window = Wui::WuiAccessibility::Get().CurrentWindow();
					rowNode.Panel = "shell";
					rowNode.Kind = "tree-item";
					rowNode.Label = treeItems[i].Label;
					rowNode.Value = logicalText(row.Path);
					rowNode.Rect = rowRect;
					rowNode.Interactive = true;
					Wui::WuiAccessibility::Get().Register(rowNode);
				}
			}
		}

		bool closeRequested = false;
		const std::string okBtnText = Wui::Tr("modal.import_dest.import", "Import into This Folder");
		const std::string cancelBtnText = Wui::Tr("modal.import_dest.cancel", "Cancel");
		const Wui::ModalResult footerResult = Wui::ModalFooter(ctx, panel, okBtnText.c_str(), cancelBtnText.c_str(),
			Wui::HashId("import.dest.ok"), Wui::HashId("import.dest.cancel"), true, m_Theme);
		if (footerResult == Wui::ModalResult::Confirm)
		{
			const std::filesystem::path destRelative = m_ImportDestDir.lexically_relative(m_ImportTreeRoot);
			const std::string destRelativeText = destRelative.generic_string();
			const std::string destination =
				(destRelativeText.empty() || destRelativeText == ".") ? std::string() : destRelativeText;
			std::string message;
			if (RequestImportModelFileToAsync(m_ImportSourcePath.string(), destination, m_ImportTreeRoot, false, &message))
			{
				m_ImportStatus = message.empty() ? ("Importing to " + logicalText(m_ImportDestDir)) : message;
				ctx.RecordOp("import", "dest-ok", m_ImportSourcePath.filename().string(), m_ImportStatus);
				WLD_CORE_INFO("[import] {0}", m_ImportStatus);
				closeRequested = true;
			}
			else
			{
				m_ImportStatus = message.empty() ? std::string("Import failed (no reason provided by the host)") : message;
				ctx.RecordOp("import", "dest-failed", m_ImportSourcePath.filename().string(), m_ImportStatus);
				WLD_CORE_WARN("[import] Failed to import '{0}': {1}", m_ImportSourcePath.string(), m_ImportStatus);
			}
		}
		else if (footerResult == Wui::ModalResult::Cancel)
		{
			ctx.RecordOp("import", "dest-cancel", m_ImportSourcePath.filename().string(), "");
			closeRequested = true;
		}
		if (escapePressed)
			closeRequested = true;

		const std::string statusText = "Selected: " + logicalText(m_ImportDestDir)
			+ (m_ImportStatus.empty() ? std::string() : (" · " + m_ImportStatus));
		{
			Wui::WuiAccessNode statusNode;
			statusNode.Id = Wui::HashId("import.dest.status");
			statusNode.Window = Wui::WuiAccessibility::Get().CurrentWindow();
			statusNode.Panel = "shell";
			statusNode.Kind = "status";
			statusNode.Label = "import destination status";
			statusNode.Value = statusText;
			statusNode.Rect = { panel.X + pad, statusY, panel.W - pad * 2.0f, statusH };
			statusNode.Interactive = false;
			Wui::WuiAccessibility::Get().Register(statusNode);
		}
		Wui::Label(ctx, { panel.X + pad, statusY }, statusText,
			m_ImportStatus.empty() ? m_Theme.TextMuted : m_Theme.Text, 13.0f);

		if (closeRequested)
		{
			m_ImportModalOpen = false;
			m_ImportStatus.clear();
			ctx.ClearModal();
		}
		Wui::EndModalFrame(ctx);
	}

}


