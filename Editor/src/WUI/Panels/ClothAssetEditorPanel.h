#pragma once

#include "WUI/Common/EditorPanel.h"

#include <functional>
#include <memory>

namespace World
{
	class ClothAssetEditorPanel final : public EditorPanel
	{
		friend class EditorDocumentSession;
		void BindDocumentView(class EditorViewState& view);
		std::string DocumentAssetPath() const;
		bool RelocateDocument(const std::string& path);

	public:
		explicit ClothAssetEditorPanel(const std::string& logical);
		~ClothAssetEditorPanel() override;
		const char* Id() const override;
		const char* Title() const override;
		void OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host) override;
		bool OnShortcut(uint32_t keyCode, bool ctrl, bool shift, bool alt) override;
		struct Completion
		{
			bool Close = false;
			std::function<void()> Resume;
			std::string OpenCopy;
		};
		void RequestClose(const std::function<void()>& resume);
		Completion TakeCompletion();
		void ReleaseIfClean();
		bool HasUnsavedChanges() const;

	private:
		struct Document;
		std::unique_ptr<Document> m_Document;
	};
}
