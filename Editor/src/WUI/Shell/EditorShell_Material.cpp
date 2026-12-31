#include "EditorShell_Internal.h"

namespace World
{
	void EditorShell::OpenLocalMaterial(Entity entity, bool skinned, int32_t slot)
	{
		if (IsReadOnlyMode() || !entity.IsValid() || entity.GetScene() != GetActiveScene().get()) return;
		for (const auto& target : Editor::EnumerateSlots(entity, skinned))
		{
			if (target.Slot != slot) continue;
			const std::string id = "material-local:" + target.Key();
			if (!m_PanelRegistry.count(id))
			{
				auto panel = std::make_unique<MaterialEditorPanel>();
				panel->BindLocalMaterial(*this, target);
				m_PanelRegistry.emplace(id, std::move(panel));
				m_Panels.push_back(id);
				m_Layout.FloatMemory.push_back({ id, Wui::WuiRect { 200, 168, 760, 472 } });
			}
			else
			{
				auto* panel = dynamic_cast<MaterialEditorPanel*>(m_PanelRegistry.at(id).get());
				if (panel) panel->BindLocalMaterial(*this, target);
			}
			OpenPanelAttached(id);
			return;
		}
	}

	EditorCamera3D EditorShell::MaterialCamera() const { return m_Editor.GetEditorCamera3D(); }

	bool EditorShell::ClaimMaterialPreview(const std::string& owner)
	{
		if (owner.empty() || IsReadOnlyMode()) return false;
		if (!m_MaterialPreviewOwner.empty() && m_MaterialPreviewOwner != owner) return false;
		m_MaterialPreviewOwner = owner;
		m_MaterialPreviewRequested = true;
		return true;
	}

	void EditorShell::ReleaseMaterialPreview(const std::string& owner)
	{
		if (owner != m_MaterialPreviewOwner) return;
		m_MaterialPreviewOwner.clear();
		m_MaterialPreviewRequested = false;
	}

	void EditorShell::UpdateMaterialPreviews()
	{
		if (m_MaterialPreviewOwner.empty()) return;
		const auto it = m_PanelRegistry.find(m_MaterialPreviewOwner);
		auto* panel = it != m_PanelRegistry.end() ? dynamic_cast<MaterialEditorPanel*>(it->second.get()) : nullptr;
		// This runs after both the attached view and the native windows. A
		// visible stop button alone cannot keep a hidden main viewport leased.
		if (!m_MaterialPreviewRequested || !panel || !panel->FinishScenePreviewFrame(*this, m_ViewportRenderedThisFrame))
		{
			if (panel) panel->EndScenePreview();
			m_MaterialPreviewOwner.clear();
		}
		m_MaterialPreviewRequested = false;
	}

	std::unique_ptr<SlotPreviewScope> EditorShell::BeginFloatingMaterialPreview()
	{
		if (m_MaterialPreviewOwner.empty() || IsReadOnlyMode() || !IsViewportRendered()) return {};
		auto it = m_PanelRegistry.find(m_MaterialPreviewOwner);
		const auto* window = FindFloatHost(m_MaterialPreviewOwner);
		if (it == m_PanelRegistry.end() || !window || window->IsHidden() || window->ActivePanel() != m_MaterialPreviewOwner
			|| !window->NativeWindow() || window->NativeWindow()->IsMinimized())
			return {};
		auto* panel = dynamic_cast<MaterialEditorPanel*>(it->second.get());
		return panel ? panel->BeginMainPreview(*this, m_Editor.GetSceneRenderer().get()) : nullptr;
	}
}
