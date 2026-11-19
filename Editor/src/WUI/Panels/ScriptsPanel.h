#pragma once

#include "WUI/Common/EditorPanel.h"

#include <filesystem>
#include <string>
#include <vector>

namespace World
{
	//
	//
	//
	class ScriptsPanel final : public EditorPanel
	{
	public:
		const char* Id() const override { return "scripts"; }
		const char* Title() const override { return m_PanelTitle.c_str(); }
		void OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host) override;

		void FocusProjectSources();

	private:
		std::string m_PanelTitle { "脚本" };
		struct DiskScript
		{
			std::string LogicalPath;
			std::filesystem::path DiskPath;
		};

		void RefreshDiskScripts(bool force);
		void RefreshProjectSources(bool force);
		void SetStatus(std::string text, bool error);

		struct ProjectSource
		{
			std::string RelativePath;
			std::filesystem::path DiskPath;
		};

		std::vector<DiskScript> m_DiskScripts;
		double m_NextScanSeconds = 0.0;
		std::vector<ProjectSource> m_ProjectSources;
		double m_NextProjectScanSeconds = 0.0;
		bool m_HasProject = false;
		std::string m_Status;
		bool m_StatusIsError = false;
		std::string m_SelectedDisk;
		bool m_ProjectSourcesCollapsed = false;
		bool m_FocusProjectSourcesRequested = false;
		double m_ProjectSourcesHighlightUntil = -1.0;
	};
}
