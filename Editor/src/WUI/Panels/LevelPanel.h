#pragma once

#include "WUI/Common/EditorPanel.h"
#include "World/Level/Authoring/LevelCatalog.h"

#include <filesystem>
#include <string>
#include <vector>

namespace World
{
	//
	class LevelPanel final : public EditorPanel
	{
	public:
		const char* Id() const override { return "levels"; }
		const char* Title() const override { return "Levels"; }
		void OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host) override;

	private:
		void EnsureLoaded();
		void Reload();
		void RebuildDisplayCaches();
		void RebuildFilterCache();
		bool RenameLevel(PanelHost& host, const std::string& oldId, const std::string& newId,
			std::string* error);
		bool DeleteLevel(PanelHost& host, const std::string& id, std::string* error);
		bool IsCurrentStartScene(const std::string& id) const;

		struct CachedRowDisplay
		{
			std::string FullTitle;
			std::string FullPath;
			std::string TooltipText;
			std::string ShownTitle;
			std::string ShownPath;
			std::string LowerId;
			std::string LowerName;
			float CachedMaxTextWidth = -1.0f;
			float CachedUiScale = -1.0f;
		};

		bool m_Loaded = false;
		std::filesystem::path m_ContentRoot;
		std::string m_ScenesDirDisplay;
		std::vector<Level::LevelInfo> m_Levels;
		std::string m_StartScene;
		std::string m_StartSceneStem;
		std::vector<std::string> m_ComboItems;
		std::vector<CachedRowDisplay> m_RowCache;
		std::vector<size_t> m_FilteredIndices;
		std::string m_CachedSearchFilter;
		bool m_FilterDirty = true;
		std::string m_CachedOpenDocPath;
		std::string m_CachedOpenDocId;
		int m_CachedOpenLevelIndex = -1;
		bool m_OpenDocCacheValid = false;

		float m_ScrollY = 0.0f;
		std::string m_SearchFilter;

		std::string m_NewLevelName = "NewLevel";
		std::string m_NewLevelError;
		std::string m_RenameId;
		std::string m_RenameText;
		std::string m_RowError;
		std::string m_DeleteId;
		std::vector<Level::LevelInfo> m_Recovery;
		std::vector<std::string> m_RecoveryLabels;
		int m_RecoveryIndex = 0;

	};
}

