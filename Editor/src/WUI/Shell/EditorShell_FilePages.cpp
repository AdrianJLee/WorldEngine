#include "EditorShell_Internal.h"
#include "WUI/Common/AssetOpenService.h"
#include "WUI/Common/EditorDocumentSession.h"
#include "WUI/Panels/AnimGraphPanel.h"
#include "WUI/Panels/BehaviorTreeEditorPanel.h"
#include "WUI/Panels/CurveEditorPanel.h"
#include "WUI/Panels/ParticleEditorPanel.h"
#include "WUI/Panels/PhysicsMaterialEditorPanel.h"
#include "WUI/Panels/SoundEventEditorPanel.h"
#include "WUI/Panels/TextureSettingsPanel.h"
#include "WUI/Panels/UiDesignerPanel.h"

namespace World
{
	namespace
	{
		constexpr std::string_view FilePagePrefix = "assetpage:";

		// Only file editors with independent authoring state are eligible.
		// Scene controllers (PCG, sequencer) and project settings stay global.
		const char* FileEditor(const Editor::AssetOpenTarget& target)
		{
			using Kind = EditorAssetKind;
			switch (target.Type.Kind)
			{
			case Kind::UiDocument: return "ui_designer";
			case Kind::TextureAsset: return "texture_settings";
			case Kind::AnimGraph: return "animgraph";
			case Kind::BehaviorTree:
			case Kind::Blackboard:
			case Kind::EQSQuery: return "behaviortree";
			case Kind::Curve: return "curve_editor";
			case Kind::PhysicsMaterial: return "physics_material_editor";
			case Kind::VFX: return "particle_editor";
			case Kind::Audio: return LowerExtension(target.File) == ".wsound" ? "sound_event_editor" : "";
			default: return "";
			}
		}

		std::unique_ptr<EditorPanel> NewFileEditor(const std::string& base)
		{
			if (base == "ui_designer") return std::make_unique<UiDesignerPanel>();
			if (base == "texture_settings") return std::make_unique<TextureSettingsPanel>();
			if (base == "animgraph") return std::make_unique<AnimGraphPanel>();
			if (base == "behaviortree") return std::make_unique<BehaviorTreeEditorPanel>();
			if (base == "curve_editor") return std::make_unique<CurveEditorPanel>();
			if (base == "physics_material_editor") return std::make_unique<PhysicsMaterialEditorPanel>();
			if (base == "particle_editor") return std::make_unique<ParticleEditorPanel>();
			if (base == "sound_event_editor") return std::make_unique<SoundEventEditorPanel>();
			return {};
		}

		bool SameFile(const std::string& a, const std::string& b)
		{
			return a == b || (!a.empty() && !b.empty() && _stricmp(a.c_str(), b.c_str()) == 0);
		}
	}

	bool EditorShell::EnsureFilePage(const std::string& id)
	{
		if (id.rfind(FilePagePrefix, 0) != 0) return false;
		if (FindEditorPanel(id)) return true;
		const auto separator = id.find(':', FilePagePrefix.size());
		if (separator == std::string::npos || separator == FilePagePrefix.size()) return false;
		const auto base = id.substr(FilePagePrefix.size(), separator - FilePagePrefix.size());
		const auto logical = id.substr(separator + 1);
		Editor::AssetOpenTarget target;
		std::string error;
		// Persisted IDs are canonical. Do not admit absolute paths, aliases or
		// another editor's file type from a layout or an explicit AI command.
		if (!ResolveEditorDocumentTarget(logical, target, error) || target.Logical != logical ||
			base != FileEditor(target)) return false;
		const auto prefix = id.substr(0, separator + 1);
		for (const auto& [key, candidate] : m_PanelRegistry)
		{
			if (!candidate || (key != base && key.rfind(prefix, 0) != 0)) continue;
			if (SameFile(EditorDocumentAssetPath(*candidate), logical)) return false;
		}
		auto owner = NewFileEditor(base);
		if (!owner) return false;
		bool restored = false;
		for (const auto& [key, candidate] : m_PanelRegistry)
		{
			if (!candidate || (key != base && key.rfind(prefix, 0) != 0)) continue;
			const auto parked = RestoreParkedEditorDocument(*candidate, *owner, logical);
			if (!parked) continue;
			if (!*parked) return false;
			restored = true;
			break;
		}
		if (!restored && !RestoreEditorDocumentAsset(*owner, logical)) return false;
		m_PanelRegistry.emplace(id, std::move(owner));
		if (std::find(m_Panels.begin(), m_Panels.end(), id) == m_Panels.end()) m_Panels.push_back(id);
		return true;
	}

	bool EditorShell::RestorePanelDraft(std::string& panel, const std::string& key, const std::string& bytes,
		std::string& error)
	{
		const bool separate = panel.rfind(FilePagePrefix, 0) == 0;
		const auto separator = separate ? panel.find(':', FilePagePrefix.size()) : std::string::npos;
		if (separate && separator == std::string::npos) return false;
		const auto base = separate ? panel.substr(FilePagePrefix.size(), separator - FilePagePrefix.size()) : panel;
		Editor::AssetOpenTarget target;
		target.File = std::filesystem::u8path(key);
		target.Type = DescribeAssetType(target.File, false);
		if (!base.empty() && base == FileEditor(target))
		{
			const auto prefix = std::string(FilePagePrefix) + base + ":";
			// A recovery record can predate promotion to a separate page. The
			// existing document owns the draft, irrespective of its original tab.
			for (const auto& [id, candidate] : m_PanelRegistry)
			{
				if (!candidate || (id != base && id.rfind(prefix, 0) != 0) ||
					!SameFile(EditorDocumentAssetPath(*candidate), key)) continue;
				panel = id;
				return candidate->RestoreDraft(*this, key, bytes, error);
			}
			const auto shared = std::any_of(m_ViewSources.begin(), m_ViewSources.end(), [&](const auto& view) {
				return view.second == base && !WorkspaceOf(view.first).empty();
			});
			auto* primary = FindEditorPanel(base);
			if (separate || shared || (primary && PendingEditorViewFields(*primary)))
			{
				// The file may have disappeared since the crash. Validate the
				// logical identity and let the editor validate the backup itself.
				if (key.empty() || target.File.has_root_path() || *target.File.begin() == ".." ||
					target.File.lexically_normal().generic_u8string() != key || key.find(':') != std::string::npos)
					return false;
				const auto id = prefix + key;
				if (m_PanelRegistry.count(id)) return false;
				auto owner = NewFileEditor(base);
				if (!owner || !owner->RestoreDraft(*this, key, bytes, error)) return false;
				m_PanelRegistry.emplace(id, std::move(owner));
				m_Panels.push_back(id);
				panel = id;
				return true;
			}
		}
		else if (separate) return false;
		return EnsurePanelInstance(panel) && FindEditorPanel(panel)->RestoreDraft(*this, key, bytes, error);
	}

	bool EditorShell::RouteFileAsset(const std::string& base, const std::string& logical, bool resetTexture)
	{
		Editor::AssetOpenTarget target;
		std::string error;
		const auto fail = [&] {
			Notify(error.empty() ? Wui::Tr("asset.open.failed", "Cannot open asset") + " · " + logical : error);
			return false;
		};
		auto* primary = FindEditorPanel(base);
		if (!primary || !ResolveEditorDocumentTarget(logical, target, error) ||
			base != FileEditor(target) || (resetTexture && base != "texture_settings")) return fail();
		const auto& path = target.Logical;
		const auto prefix = std::string(FilePagePrefix) + base + ":";
		const auto present = [&](const std::string& id) {
			if (resetTexture)
			{
				auto* texture = dynamic_cast<TextureSettingsPanel*>(FindEditorPanel(id));
				if (!texture) return fail();
				texture->RequestOpenAsset(texture->AssetLogicalPath(), true);
			}
			// OpenPanelAttached first resolves the preferred existing view or
			// the browser's destination, then falls back to the main tab strip.
			OpenPanelAttached(id);
			return true;
		};
		const auto previous = EditorDocumentAssetPath(*primary);
		if (SameFile(previous, path)) return present(base);

		// Save As and file selectors inside an editor can change its document
		// without changing the panel object. Match live identity before the ID.
		std::string existing;
		bool multipleFiles = false;
		for (const auto& [key, panel] : m_PanelRegistry)
		{
			if (!panel || key.rfind(prefix, 0) != 0) continue;
			multipleFiles = true;
			if (SameFile(EditorDocumentAssetPath(*panel), path))
			{
				existing = key;
				break;
			}
		}
		const auto id = prefix + path;
		if (!existing.empty())
		{
			if (!SameFile(existing, id) && RekeyFilePage(existing, id))
			{
				SaveLayout();
				return present(id);
			}
			return present(existing);
		}
		if (auto* other = FindEditorPanel(id))
		{
			const auto current = EditorDocumentAssetPath(*other);
			if (current.empty() || !RekeyFilePage(id, prefix + current)) return fail();
			SaveLayout();
		}

		const auto& source = m_DrawingPanel.empty() ? m_AssetOrigin : m_DrawingPanel;
		const auto mounted = WorkspaceOf(base);
		const auto origin = WorkspaceOf(source);
		const bool hasSibling = std::any_of(m_ViewSources.begin(), m_ViewSources.end(), [&](const auto& view) {
			return view.second == base && !WorkspaceOf(view.first).empty();
		});
		// Direct single-tab opens still switch inside the editor so that its
		// per-file drafts, history and existing automation retain their owner.
		// A browser opening a different file asks for its own document tab.
		const bool newTab = source.rfind("content_browser", 0) == 0 || m_BrowserTargets.count(source) ||
			(!origin.empty() && origin != mounted);
		if (hasSibling || PendingEditorViewFields(*primary) ||
			(!previous.empty() && (multipleFiles || (newTab && (!mounted.empty() || !m_WorkspaceActions.empty())))))
		{
			if (!EnsureFilePage(id)) return fail();
			return present(id);
		}
		if (!RestoreEditorDocumentAsset(*primary, path))
		{
			// Texture loading switches the active session before decoding.
			// A failed load must return to the previous editable document.
			if (!previous.empty() && EditorDocumentAssetPath(*primary) != previous)
				RestoreEditorDocumentAsset(*primary, previous);
			return fail();
		}
		const bool shown = present(base);
		if (shown && !mounted.empty()) SaveLayout();
		return shown;
	}
}
