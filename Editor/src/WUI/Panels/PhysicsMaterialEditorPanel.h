#pragma once

#include "WUI/Common/EditorPanel.h"
#include "WUI/Panels/SoundEventEditorPanel_Drafts.h"
#include "World/Physics/PhysicsMaterial.h"
#include <string>
#include <vector>

namespace World
{
	class PhysicsMaterialEditorPanel final : public EditorPanel
	{
		friend class EditorDocumentSession;
		void BindDocumentView(class EditorViewState& view);

	public:
		const char* Id() const override { return "physics_material_editor"; }
		const char* Title() const override { return m_PanelTitle.c_str(); }

		void OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host) override;
		void CollectDrafts(PanelHost& host, std::vector<EditorDraft>& out) override;
		bool RestoreDraft(PanelHost& host, const std::string& key, const std::string& bytes, std::string& error) override;
		bool CanDocumentHistory(bool redo) const override
		{
			if (m_ReadOnly) return false;
			auto it = m_Documents.find(m_LoadedPath);
			return it != m_Documents.end() && !(redo ? it->second.Redo : it->second.Undo).empty();
		}
		bool HandleDocumentHistory(bool redo) override;
		bool OnShortcut(uint32_t keyCode, bool ctrl, bool shift, bool alt) override;

		static void RequestOpenAsset(const std::string& path);
		void LoadAsset(const std::string& path);
		void SaveAsset();

		const std::string& GetLoadedPath() const noexcept { return m_LoadedPath; }
		const PhysicsMaterial& GetMaterial() const noexcept { return m_Material; }
		bool IsDirty() const noexcept { return m_Dirty; }

	private:
		void RefreshAvailableAssets();
		void Capture(bool dragging);
		bool SaveDocument(const std::string& key, std::string& error);
		std::map<std::string, WorkbenchDraft::Document> m_Documents;
		bool m_ReadOnly = false;

		std::string m_PanelTitle { "物理材质编辑器" };

		static std::string s_PendingOpenPath;
		std::string m_LoadedPath;
		PhysicsMaterial m_Material;
		bool m_Dirty = false;
		std::string m_StatusFeedback;
		std::vector<std::string> m_AvailableAssets;

		float m_OtherFriction = 0.5f;
		float m_OtherRestitution = 0.0f;
		int m_OtherSurfacePreset = 0; // 0: Default, 1: Ice, 2: Rubber
	};
}
