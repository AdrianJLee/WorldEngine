#pragma once

#include "WUI/Common/EditorPanel.h"
#include "WUI/Shell/SettingsUi.h"
#include "World/Asset/ProjectManifest.h"
#include "World/WUI/WuiUndoStack.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace World
{
	class SettingsPanel final : public EditorPanel
	{
	public:
		SettingsPanel() = default;
		~SettingsPanel() override;

		const char* Id() const override { return "settings"; }
		const char* Title() const override { return m_PanelTitle.c_str(); }
		void OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host) override;
		bool OnShortcut(uint32_t keyCode, bool ctrl, bool shift, bool alt) override;
		bool OwnsClothHistory() const;
		void HandleClothHistoryKeys(Wui::WuiContext& ctx);

		void SyncFromEngine();
		void OpenUiEntry(bool world);
		void RefreshUiEntry(const std::function<void(std::string&)>& remap)
		{
			remap(m_Manifest.UiEntry);
		}
		bool FlushPendingSave(std::string* message = nullptr);
		bool FlushBeforeClose(std::string* message = nullptr);

		// The editor host resolves the path. Only the requested scope is committed.
		bool CommitManifest(const std::filesystem::path& path, bool imports,
			Asset::ProjectManifest& committed, std::string& error);

	private:
		std::string m_PanelTitle { "Project Settings" };
		bool m_Initialized = false;
		bool m_Registered = false;
		int m_Tab = 0;
		int m_ProjectCategory = 0;
		bool m_ImportRegistered = false;
		bool m_WorldRegistered = false;
		Editor::SettingsPageState m_ImportPage;
		Editor::SettingsPageState m_WorldPage;
		bool m_ImportDirty = false;
		std::string m_SaveFailure;
		bool CanEditWorld() const;
		void MarkImportDirty();
		PanelHost* m_Host = nullptr;
		Editor::SettingsPageState m_Page;
		Asset::ProjectManifest m_Manifest;
		std::optional<Asset::ProjectManifest> m_DiskBaseline;
		Asset::ProjectManifest m_EditorBaseline;
		Wui::WuiUndoStack m_ClothHistory;
		std::optional<ClothQualitySettings> m_ClothDragStart;
		bool m_ClothEditActive = false;
		void RestoreClothQuality(const ClothQualitySettings& quality);
		void DrawClothHistory(Wui::WuiContext& ctx, Wui::WuiRect& area, const Wui::WuiTheme& theme);

		uint64_t m_LastRenderGen = ~0ULL;
		uint64_t m_LastPhysicsGen = ~0ULL;
		uint64_t m_LastStreamingGen = ~0ULL;
		uint64_t m_LastInputGen = ~0ULL;
		uint64_t m_LastAudioGen = ~0ULL;
		uint64_t m_LastNavigationGen = ~0ULL;
		uint64_t m_LastScriptingGen = ~0ULL;
		uint64_t m_LastLocalizationGen = ~0ULL;

		int m_CollisionSubTab = 0;       // 0 = Matrix Grid, 1 = Collision Profiles
		int m_ChannelFilter = 0;         // 0 = Object Channels, 1 = Trace Channels, 2 = All Channels
		int m_ProfileChannelFilter = 0;  // 0 = All Channels, 1 = Object Channels, 2 = Trace Channels
		int m_SelectedProfile = 0;
		float m_CollisionScrollY = 0.0f;
		float m_ChannelsScrollY = 0.0f;
		float m_ProfileScrollY = 0.0f;
		float m_ProfileListScrollY = 0.0f;
		float m_ExtrasScrollY = 0.0f;
		bool m_CollisionTriangleOnly = false;
		bool m_ShowAllChannels = false;

		std::string m_NewPluginIdBuffer;
		std::string m_NewTolerateIdBuffer;
		std::string m_NewShippedIdBuffer;
		std::string m_NewLocaleBuffer;

		std::string m_Status = "project.we.yaml";
		bool m_StatusIsError = false;
		bool m_PendingSave = false;
		double m_LastChangeSeconds = 0.0;

		void ClaimRegistryOwnership();
		void RegisterProjectSettings();
		void RegisterImportSettings();
		void RegisterWorldSettings();
		void RegisterUiEntry(bool world);
		void EnsureDefaultProfiles();

		std::vector<std::string> ProjectCategoryLabels() const;
		std::vector<std::string> ProjectGroupsForSelectedCategory() const;
		void DrawProjectCategorySidebar(Wui::WuiContext& ctx, const Wui::WuiRect& rect, const Wui::WuiTheme& theme);
		bool DrawProjectCategoryExtras(Wui::WuiContext& ctx, const Wui::WuiRect& rect, const Wui::WuiTheme& theme,
			PanelHost& host);

		void RenderCollisionTab(Wui::WuiContext& ctx, const Wui::WuiRect& page,
			const Wui::WuiTheme& theme, PanelHost& host);
		void RenderCollisionProfiles(Wui::WuiContext& ctx, const Wui::WuiRect& page,
			const Wui::WuiTheme& theme, PanelHost& host);
	};
}
