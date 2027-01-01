#pragma once

#include "WUI/Common/EditorPanel.h"
#include <memory>

namespace World
{
	class UiThemeEditorPanel final : public EditorPanel
	{
		friend class EditorDocumentSession;
		void BindDocumentView(class EditorViewState& view);
		std::string DocumentAssetPath() const;
		bool RelocateDocument(const std::string& path);

	public:
		explicit UiThemeEditorPanel(const std::string& logicalPath);
		~UiThemeEditorPanel() override;
		const char* Id() const override;
		const char* Title() const override;
		void OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host) override;
		bool CanDocumentHistory(bool redo) const override;
		bool HandleDocumentHistory(bool redo) override;
		bool OnShortcut(uint32_t keyCode, bool ctrl, bool shift, bool alt) override;
		bool HasUnsavedChanges() const;
		bool Save(std::string* error = nullptr);
		void DiscardUnsavedChanges();
	private:
		struct State;
		std::unique_ptr<State> m_State;
	};
}
