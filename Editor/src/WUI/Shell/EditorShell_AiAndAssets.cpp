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

namespace World
{

using namespace EditorShellDetail;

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
	// Rekey existing views in place. Closing/reopening would discard the code
	// buffer, caret and window grouping, and leave a stale entry at the old path.
	std::vector<std::pair<std::string, std::string>> renamed;
	for (const auto& [key, panel] : m_PanelRegistry)
	{
		auto* script = dynamic_cast<ScriptEditorPanel*>(panel.get());
		if (!script) continue;
		script->SyncLayoutPath();
		if (key != script->Id()) renamed.emplace_back(key, script->Id());
	}
	const auto root = World::Paths::AssetRoot();
	if (auto scene = m_Editor.GetActiveScene())
		UiAssetOperations::RemapEntry(root, from, to, scene->GetWorldSettings().UiEntry);
	if (auto settings = m_PanelRegistry.find("settings"); settings != m_PanelRegistry.end())
		if (auto* panel = dynamic_cast<SettingsPanel*>(settings->second.get()))
			panel->RefreshUiEntry([&](std::string& entry) { UiAssetOperations::RemapEntry(root, from, to, entry); });
	if (!UiAssetOperations::LastMoveWarning().empty()) PushNotice(UiAssetOperations::LastMoveWarning());
	for (auto& logical : m_PendingScriptOpen)
	{
		if (!UiDocumentSession::IsLuau(logical)) continue;
		const auto tail = (root / std::filesystem::u8path(logical)).lexically_normal().lexically_relative(from);
		if (tail.empty() || *tail.begin() == "..") continue;
		const auto moved = tail == "." ? to : to / tail;
		logical = moved.lexically_relative(root).generic_u8string();
	}
	for (const auto& [oldId, newId] : renamed)
	{
		// An existing layout session at the target is rejected before the
		// filesystem move. A cached missing-file tab can still occupy the ID.
		if (m_PanelRegistry.count(newId))
		{
			PushNotice("Cannot attach the renamed script: an existing tab occupies " + newId);
			continue;
		}
		auto* window = FindFloatHost(oldId);
		// Changing the owner key remounts the entire window, including its inactive tabs.
		if (window && m_Ctx)
			for (const auto& id : window->Panels()) MovePanelState(id, *m_Ctx);
		auto entry = m_PanelRegistry.extract(oldId);
		entry.key() = newId;
		m_PanelRegistry.insert(std::move(entry));
		auto update = [&](std::string& id) { if (id == oldId) id = newId; };
		for (auto* list : { &m_Panels, &m_AttachedPanels, &m_PendingPanelCloses })
			for (auto& id : *list) update(id);
		for (auto& item : m_PendingFloatRestore)
		{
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
		for (auto* id : { &m_ActiveWindowTag, &m_PanelModalOwner, &m_AttachTagPress, &m_AttachTagDrag,
			&m_TabDragPanel, &m_DragPanel, &m_MovingFloat, &m_FloatResize, &m_BringFloatFront, &m_DropTargetPanel })
			update(*id);
		update(m_MenuEditingPanel);
		update(m_LastEditingPanel);
		if (window)
		{
			window->RenamePanel(oldId, newId);
			if (!window->IsHidden() && m_Ctx)
				for (const auto& id : window->Panels()) MovePanelState(id, window->Context());
		}
	}
	if (!renamed.empty()) SaveLayout();
}


bool EditorShell::EnsurePanelInstance(const std::string& panel)
{
	if (!IsDeclaredPanel(panel)) return false;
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
	// A repeated close must neither create an instance nor activate a background tab.
	if (std::strcmp(PanelStateLabel(panel), "hidden") == 0) return true;
	if (IsIndependentPanel(panel))
	{
		// Use the regular close path so dirty documents still get their prompts.
		TogglePanel(*m_Ctx, panel);
	}
	else
	{
		if (m_Layout.IsFloating(panel)) HideFloatPanel(panel, m_Ctx);
		const auto before = m_Layout.Serialize();
		if (m_Layout.RemoveTab(panel)) RecordDockChange(*m_Ctx, "close", panel, before);
	}
	if (std::strcmp(PanelStateLabel(panel), "hidden") != 0) return false;
	SaveLayout();
	return true;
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
		if (!IsIndependentPanel(panel))
			return fail("panel '" + panel + "' is a docked panel; ui.detach/ui.attach only apply to independent windows");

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
		if (IsIndependentPanel(panel))
		{
			OpenPanelAttached(panel);
			if (std::strcmp(PanelStateLabel(panel), "hidden") == 0)
				return fail("cannot show panel '" + panel + "'");
			if (message) *message = "activated " + panel + " (" + PanelStateLabel(panel) + ")";
			return true;
		}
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
		if (!IsIndependentPanel(panel))
			return fail("panel '" + panel + "' is a docked panel; ui.detach/ui.attach only apply to independent windows");

		if (std::strcmp(PanelStateLabel(panel), "attached") == 0)
		{
			if (message)
				*message = "already attached: " + panel + " (top-bar tag active, OS window hidden)";
			return true;
		}
		const std::string before = m_Layout.Serialize();
		if (FindFloatHost(panel))
			AttachIndependentWindowToSlot(panel);
		else
			OpenPanelAttached(panel);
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
		auto escape = [](const std::string& text)
		{
			std::string out;
			out.reserve(text.size() + 8);
			for (char c : text)
			{
				switch (c)
				{
					case '"': out += "\\\""; break;
					case '\\': out += "\\\\"; break;
					case '\n': out += "\\n"; break;
					case '\r': out += "\\r"; break;
					case '\t': out += "\\t"; break;
					default: out += c; break;
				}
			}
			return out;
		};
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
			out << "\"" << escape(id) << "\"";
		}
		out << "],\"floating\":[";
		first = true;
		for (const Wui::DockFloat& entry : m_Layout.Floating)
		{
			if (!first)
				out << ",";
			first = false;
			out << "{\"panel\":\"" << escape(entry.Panel) << "\",\"rect\":[" << entry.Rect.X << "," << entry.Rect.Y
				<< "," << entry.Rect.W << "," << entry.Rect.H << "]}";
		}
		out << "],\"independentWindows\":[";
		first = true;
		for (const std::unique_ptr<FloatWindowHost>& host : m_FloatHosts)
		{
			if (host->IsHidden())
				continue;
			if (!first)
				out << ",";
			first = false;
			const Wui::WuiRect rect = host->ScreenRect();
			out << "{\"panel\":\"" << escape(host->Panel()) << "\",\"rect\":[" << rect.X << "," << rect.Y
				<< "," << rect.W << "," << rect.H << "],\"tabCount\":" << host->Panels().size() << "}";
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
			out << "{\"panel\":\"" << escape(entry.first) << "\",\"path\":\"" << escape(material->GetMaterialPath()) << "\"";
			if (asset)
			{
				const MaterialDesc& desc = asset->GetDesc();
				out << ",\"albedo\":\"" << escape(desc.AlbedoTexture) << "\""
					<< ",\"normal\":\"" << escape(desc.NormalTexture) << "\""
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
			out << "{\"panel\":\"" << escape(id) << "\",\"state\":\"" << PanelStateLabel(id) << "\"}";
		}
		out << "]}";
		return out.str();
	}


std::string EditorShell::AiWindowRectsJson() const{
		auto escape = [](const std::string& text)
		{
			std::string out;
			out.reserve(text.size() + 8);
			for (char c : text)
			{
				switch (c)
				{
					case '"': out += "\\\""; break;
					case '\\': out += "\\\\"; break;
					case '\n': out += "\\n"; break;
					case '\r': out += "\\r"; break;
					case '\t': out += "\\t"; break;
					default: out += c; break;
				}
			}
			return out;
		};
		std::ostringstream out;
		out << "[";
		bool first = true;
		if (Application::HasInstance())
		{
			int x = 0, y = 0;
			Application::Get().GetWindow().GetPosition(&x, &y);
			out << "{\"window\":\"main\",\"x\":" << x << ",\"y\":" << y
				<< ",\"w\":" << Application::Get().GetWindow().GetWidth()
				<< ",\"h\":" << Application::Get().GetWindow().GetHeight()
				<< ",\"visible\":true,\"state\":\"main\",\"tabs\":1}";
			first = false;
		}
		for (const std::unique_ptr<FloatWindowHost>& host : m_FloatHosts)
		{
			if (!first)
				out << ",";
			first = false;
			const Wui::WuiRect rect = host->ScreenRect();
			out << "{\"window\":\"float:" << escape(host->Panel())
				<< "\",\"x\":" << rect.X << ",\"y\":" << rect.Y
				<< ",\"w\":" << rect.W << ",\"h\":" << rect.H
				<< ",\"visible\":" << (host->IsHidden() ? "false" : "true")
				<< ",\"state\":\"" << PanelStateLabel(host->Panel())
				<< "\",\"tabs\":" << host->Panels().size() << "}";
		}
		out << "]";
		return out.str();
	}


std::string EditorShell::IndependentWindowPanel(size_t index) const{
		if (index >= m_FloatHosts.size() || m_FloatHosts[index]->IsHidden())
			return std::string();
		return m_FloatHosts[index]->Panel();
	}


size_t EditorShell::IndependentWindowCount() const{
		size_t count = 0;
		for (const std::unique_ptr<FloatWindowHost>& host : m_FloatHosts)
			if (!host->IsHidden())
				++count;
		return count;
	}


std::string EditorShell::IndependentWindowLabel(size_t index) const{
		if (index >= m_FloatHosts.size())
			return std::string();
		std::string label;
		for (size_t i = 0; i < m_FloatHosts[index]->Panels().size(); ++i)
		{
			if (i != 0)
				label += " | ";
			label += PanelTitle(m_FloatHosts[index]->Panels()[i]);
		}
		return label;
	}


FloatWindowHost* EditorShell::FindFloatHost(const std::string& panel){
		for (const std::unique_ptr<FloatWindowHost>& host : m_FloatHosts)
			if (host->Contains(panel))
				return host.get();
		return nullptr;
	}

const FloatWindowHost* EditorShell::FindFloatHost(const std::string& panel) const{
		for (const std::unique_ptr<FloatWindowHost>& host : m_FloatHosts)
			if (host->Contains(panel))
				return host.get();
		return nullptr;
	}


void EditorShell::EraseFloatHost(FloatWindowHost* host){
		if (!host)
			return;
		for (const std::string& panel : host->Panels())
			m_LastFloatScreenRects.erase(panel);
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


void EditorShell::OpenAsset(const std::string& rawPath)
{
	if (rawPath.empty())
		return;

	std::string path = rawPath;
	std::replace(path.begin(), path.end(), '\\', '/');

	// Keep the logical mount explicit. A project file must not accidentally
	// open an engine file with the same relative path, or vice versa.
	constexpr std::string_view clothSuffix = ".wcloth";
	if (path.size() > clothSuffix.size() && std::equal(clothSuffix.begin(), clothSuffix.end(),
		path.end() - clothSuffix.size(), [](char a, unsigned char b) { return a == std::tolower(b); }))
	{
		namespace fs = std::filesystem;
		auto relative = fs::u8path(path).lexically_normal();
		if (relative.has_root_path())
		{
			for (const auto& root : { Paths::AssetRoot(), Paths::EngineContentRoot() })
			{
				if (root.empty()) continue;
				std::error_code ec;
				const auto local = fs::relative(relative, root, ec);
				if (ec || local.empty() || local.has_root_path() || *local.begin() == "..") continue;
				relative = root == Paths::EngineContentRoot() ? fs::path("engine") / local : local;
				break;
			}
		}
		else if (!relative.empty() && *relative.begin() == "assets")
			relative = relative.lexically_relative("assets");
		const auto id = std::string(kClothPanelPrefix) + relative.generic_u8string();
		EnsureClothPanelFromId(id);
		OpenPanelAttached(id);
		return;
	}

	std::filesystem::path p(path);
	std::filesystem::path physPath;
	if (std::filesystem::exists(p))
		physPath = std::filesystem::absolute(p);
	else if (path.rfind("engine/", 0) == 0 && !Paths::EngineContentRoot().empty()
		&& std::filesystem::exists(Paths::EngineContentRoot() / path.substr(7)))
		physPath = std::filesystem::absolute(Paths::EngineContentRoot() / path.substr(7));
	else if (!Paths::EngineContentRoot().empty() && std::filesystem::exists(Paths::EngineContentRoot() / p))
		physPath = std::filesystem::absolute(Paths::EngineContentRoot() / p);
	else if (!Paths::AssetRoot().empty() && std::filesystem::exists(Paths::AssetRoot() / p))
		physPath = std::filesystem::absolute(Paths::AssetRoot() / p);
	else if (!Paths::ProjectDir().empty() && std::filesystem::exists(Paths::ProjectDir() / p))
		physPath = std::filesystem::absolute(Paths::ProjectDir() / p);

	std::string logical = path;
	if (!physPath.empty())
	{
		std::error_code ec;
		if (!Paths::EngineContentRoot().empty())
		{
			std::filesystem::path relEngine = std::filesystem::relative(physPath, Paths::EngineContentRoot(), ec);
			if (!ec && !relEngine.empty() && relEngine.generic_string().rfind("..", 0) != 0)
				logical = "engine/" + relEngine.generic_string();
		}
		if (logical == path && !Paths::AssetRoot().empty())
		{
			std::filesystem::path rel = std::filesystem::relative(physPath, Paths::AssetRoot(), ec);
			if (!ec && !rel.empty() && rel.generic_string().rfind("..", 0) != 0)
				logical = rel.generic_string();
		}
	}
	else
	{
		const std::string prefix = "assets/";
		if (logical.rfind(prefix, 0) == 0)
			logical = logical.substr(prefix.size());
	}

	const std::string ext = LowerExtension(physPath.empty() ? p : physPath);

	if (ext == ".wlevel")
	{
		OpenScene(physPath.empty() ? p : physPath);
		Notify("Loaded level: " + logical);
	}
	else if (ext == ".wmat" || ext == ".slang")
	{
		OpenMaterialEditor(logical);
		Notify(Wui::TrFormat("notice.asset.opened_material_editor", "Opened in the Material Editor: {path}", { { "path", logical } }));
	}
	else if (ext == ".watlas")
	{
		OpenAtlasEditor(logical);
		Notify("Opened in the Atlas Editor: " + logical);
	}
	else if (ext == ".wbt" || ext == ".wbehaviortree")
	{
		OpenBehaviorTreeEditor(logical);
		Notify("Opened in the Behavior Tree Editor: " + logical);
	}
	else if (ext == ".wbb" || ext == ".wblackboard")
	{
		OpenBehaviorTreeEditor(logical);
		Notify("Opened in the Blackboard Editor: " + logical);
	}
	else if (ext == ".weqs" || ext == ".weqsquery")
	{
		OpenBehaviorTreeEditor(logical);
		Notify("Opened in the EQS Query Editor: " + logical);
	}
	else if (ext == ".wseq")
	{
		OpenSequencer(logical);
		Notify(Wui::TrFormat("notice.asset.opened_sequencer", "Opened in the Sequencer: {path}", { { "path", logical } }));
	}
	else if (ext == ".wanimgraph")
	{
		OpenAnimGraph(logical);
		Notify(Wui::TrFormat("notice.asset.opened_animgraph", "Opened in the Animation Graph Editor: {path}", { { "path", logical } }));
	}
	else if (ext == ".wanim")
	{
		OpenAnimationEditor(logical);
		Notify("Opened in the Sprite Animation Editor: " + logical);
	}
	else if (ext == ".wtilemap")
	{
		OpenTilemapEditor(logical);
		Notify("Opened in the Tilemap Editor: " + logical);
	}
	else if (ext == ".wruletile")
	{
		OpenRuleTileEditor(logical);
		Notify("Opened in the Rule Tile Workbench: " + logical);
	}
	else if (ext == ".wphysmat")
	{
		OpenPhysicsMaterialEditor(logical);
		Notify("Opened in the Physics Material Editor: " + logical);
	}
	else if (ext == ".wcurve")
	{
		OpenCurveEditor(logical);
		Notify("Opened in the Bezier Curve Editor: " + logical);
	}
	else if (ext == ".wvfx" || ext == ".wparticle")
	{
		OpenParticleEditor(logical);
		Notify("Opened in the Particle System Editor: " + logical);
	}
	else if (ext == ".lua" || (ext == ".luau" && !UiDocumentSession::IsLuau(logical)))
	{
		OpenScriptEditor(logical);
		Notify("Opened in the Script Editor: " + logical);
	}
	else if (ext == ".obj" || ext == ".gltf" || ext == ".glb" || ext == ".fbx")
	{
		std::filesystem::path wmodelCandidate = std::filesystem::path(logical);
		wmodelCandidate.replace_extension(".wmodel");
		const std::string siblingLogical = wmodelCandidate.generic_string();
		std::error_code ec;
		const bool siblingInAssets = !Paths::AssetRoot().empty() && std::filesystem::exists(Paths::AssetRoot() / wmodelCandidate, ec);
		const bool siblingInEngine = siblingLogical.rfind("engine/", 0) == 0 && !Paths::EngineContentRoot().empty()
			&& std::filesystem::exists(Paths::EngineContentRoot() / siblingLogical.substr(7), ec);
		if (siblingInAssets || siblingInEngine)
		{
			OpenModelPreview(siblingLogical);
			Notify(Wui::TrFormat("notice.asset.opened_model_preview", "Opened 3D model preview: {path}", { { "path", siblingLogical } }));
		}
		else
		{
			const bool isEngineSource = (logical.rfind("engine/", 0) == 0 || logical.rfind("Engine/", 0) == 0);
			const std::filesystem::path outputRoot = (isEngineSource && !Paths::EngineContentRoot().empty())
				? Paths::EngineContentRoot() : Paths::AssetRoot();
			const std::filesystem::path sourcePhys = physPath.empty()
				? (isEngineSource ? (outputRoot / std::filesystem::path(logical.substr(7))) : (Paths::AssetRoot() / std::filesystem::path(logical)))
				: physPath;
			std::string destDir = std::filesystem::path(isEngineSource ? logical.substr(7) : logical).parent_path().generic_string();
			std::string message;
			if (RequestImportModelFileToAsync(sourcePhys.string(), destDir, outputRoot, isEngineSource, &message))
			{
				Notify(message.empty() ? ("Importing " + sourcePhys.filename().string() + "…") : message);
			}
			else
			{
				Notify(message.empty() ? Wui::TrFormat("notice.asset.import_failed", "Model import failed: {path}", { { "path", logical } }) : message);
			}
		}
	}
	else if (ext == ".wmodel" || ext == ".wskeleton" || ext == ".wclip" || ext == ".wpsd")
	{
		OpenModelPreview(logical);
		if (ext == ".wskeleton")
			Notify(Wui::TrFormat("notice.asset.opened_skeleton_preview", "Opened 3D skeleton preview: {path}", { { "path", logical } }));
		else if (ext == ".wclip")
			Notify(Wui::TrFormat("notice.asset.opened_clip_preview", "Opened 3D animation clip preview: {path}", { { "path", logical } }));
		else if (ext == ".wpsd")
			Notify(Wui::TrFormat("notice.asset.opened_psd_preview", "Opened Pose Space Deformer preview: {path}", { { "path", logical } }));
		else
			Notify(Wui::TrFormat("notice.asset.opened_model_preview", "Opened 3D model preview: {path}", { { "path", logical } }));
	}
	else if (ext == ".wprefab")
	{
		OpenPrefabWindow(logical);
		Notify("Opened prefab asset window: " + logical);
	}
	else if (ext == ".wsound")
	{
		OpenSoundEventEditor(logical);
		Notify("Opened in the Sound Event Editor: " + logical);
	}
	else if (ext == ".waudio" || ext == ".wav" || ext == ".ogg" || ext == ".mp3")
	{
		std::string playPath = physPath.empty() ? path : physPath.generic_string();
		Audio::AudioSystem::Get().PostEvent2D(playPath, 1.0f, 1.0f, false);
		Notify("Previewing: " + logical);
	}
	else if (UiDocumentSession::IsLayout(logical))
	{
		UiDesignerPanel::RequestOpenPath(logical);
		AiActivatePanel("ui_designer", nullptr);
		Notify("UI :" + logical);
	}
	else if (ext == ".wtex")
	{
		Editor::TextureSettingsRequests::Get().Request(logical, Editor::TextureSettingsRequests::Kind::Open);
		AiActivatePanel("texture_settings", nullptr);
		Notify("Opened in the Texture Panel: " + logical);
	}
	else if (ext == ".png" || ext == ".jpg" || ext == ".jpeg" || ext == ".tga" || ext == ".bmp")
	{
		std::string assetLogical;
		bool created = false;
		std::string ensureError;
		if (!Editor::EnsureTextureAssetForSource(Paths::AssetRoot(), logical, &assetLogical, &created, ensureError))
		{
			Notify(ensureError.empty() ? ("Failed to open texture: " + logical) : ensureError);
			return;
		}
		if (created)
		{
			if (const auto browserFound = m_PanelRegistry.find("content_browser"); browserFound != m_PanelRegistry.end())
				if (auto* browser = dynamic_cast<ContentBrowserPanel*>(browserFound->second.get()))
					browser->RefreshContents();
		}
		Editor::TextureSettingsRequests::Get().Request(assetLogical, Editor::TextureSettingsRequests::Kind::Open);
		AiActivatePanel("texture_settings", nullptr);
		Notify("Opened in the Texture Panel: " + assetLogical);
	}
	else
	{
		Notify("Selected asset: " + logical);
	}
}

void EditorShell::OpenPhysicsMaterialEditor(const std::string& logicalPath)
{
	std::string path = logicalPath;
	std::replace(path.begin(), path.end(), '\\', '/');
	if (!path.empty())
	{
		PhysicsMaterialEditorPanel::RequestOpenAsset(path);
	}
	OpenOrFocusIndependentWindow("physics_material_editor");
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
	std::string path = logicalPath;
	std::replace(path.begin(), path.end(), '\\', '/');
	if (!path.empty())
	{
		ParticleEditorPanel::RequestOpenAsset(path);
	}
	OpenOrFocusIndependentWindow("particle_editor");
}

void EditorShell::OpenSoundEventEditor(const std::string& logicalPath)
{
	std::string path = logicalPath;
	std::replace(path.begin(), path.end(), '\\', '/');
	if (!path.empty())
	{
		SoundEventEditorPanel::RequestOpenEvent(path);
	}
	OpenOrFocusIndependentWindow("sound_event_editor");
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
		const std::string panel = "content_browser";
		if (!m_Layout.Contains(panel))
			DockPanelBackToTree(panel);
		const auto found = m_PanelRegistry.find(panel);
		if (found != m_PanelRegistry.end())
			if (auto* browser = dynamic_cast<ContentBrowserPanel*>(found->second.get()))
				m_ImportDestDir = browser->CurrentDirectory();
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


