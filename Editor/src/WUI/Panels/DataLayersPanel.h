#pragma once

#include "WUI/Common/EditorPanel.h"

#include <filesystem>
#include <string>
#include <vector>

namespace World
{
	//
	class DataLayersPanel final : public EditorPanel
	{
	public:
		const char* Id() const override { return "data_layers"; }
		const char* Title() const override { return m_PanelTitle.c_str(); }
		void OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host) override;

	private:
		bool CommitLayerDraft(PanelHost& host, std::string* error);

		std::vector<Level::DataLayerDefinition> m_Draft;
		bool m_DraftValid = false;
		std::filesystem::path m_DraftFor;
		std::string m_NewLayerName;
		std::string m_Error;
		std::string m_Notice;
		float m_ListScroll = 0;
		std::string m_PanelTitle { "数据层" };
	};
}
