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
		bool RenameLevel(PanelHost& host, const std::string& oldId, const std::string& newId,
			std::string* error);
		bool DeleteLevel(PanelHost& host, const std::string& id, std::string* error);
		bool IsCurrentStartScene(const std::string& id) const;

		bool m_Loaded = false;
		std::filesystem::path m_ContentRoot;
		std::vector<Level::LevelInfo> m_Levels;
		std::string m_ManifestRenderer;
		std::string m_ManifestContentRoot;
		std::string m_StartScene;

		float m_ScrollY = 0.0f;
		std::string m_SearchFilter;

		std::string m_NewLevelName = "NewLevel";
		std::string m_NewLevelError;
		std::string m_RenameId;
		std::string m_RenameText;
		std::string m_RowError;

	};
}

