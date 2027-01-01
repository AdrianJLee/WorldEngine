#pragma once

#include "WUI/Common/EditorPanel.h"

namespace World
{
	// Fallback for data files which have no standalone editor. No scripts or
	// external programs are run when inspecting an unfamiliar asset.
	class AssetInfoPanel final : public EditorPanel
	{
		friend class EditorDocumentSession;
		void BindDocumentView(class EditorViewState& view);

	public:
		explicit AssetInfoPanel(std::string logical);
		const char* Id() const override { return m_Id.c_str(); }
		const char* Title() const override { return m_Title.c_str(); }
		void OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host) override;
		void Reload();

	private:
		std::string m_Logical, m_Id, m_Title, m_Summary;
		std::vector<std::string> m_Lines;
		float m_Scroll = 0;
		bool m_InputMapping = false;
		uint32_t m_LanguageGeneration = 0;
	};
}
