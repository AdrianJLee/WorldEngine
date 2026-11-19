#pragma once

#include "WUI/Common/EditorPanel.h"
#include "WUI/Shell/SettingsUi.h"
#include "World/Asset/ProjectManifest.h"

#include <string>
#include <vector>

namespace World
{
	//
	class SettingsPanel final : public EditorPanel
	{
	public:
		const char* Id() const override { return "settings"; }
		const char* Title() const override { return m_PanelTitle.c_str(); }
		void OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host) override;

	private:
		std::string m_PanelTitle { "项目设置" };
		bool m_Initialized = false;
		bool m_Registered = false;
		int m_Tab = 0;
		bool m_ImportRegistered = false;
		bool m_WorldRegistered = false;
		Editor::SettingsPageState m_ImportPage;
		Editor::SettingsPageState m_WorldPage;
		Asset::ModelImportSettings m_Import;
		bool m_ImportDirty = false;
		PanelHost* m_Host = nullptr;
		Editor::SettingsPageState m_Page;
		Asset::RenderingSettings m_Edit;
		Asset::PhysicsSettingsData m_Physics;
		bool m_PhysicsChanged = false;
		Asset::StreamingSettings m_Streaming;
		bool m_StreamingChanged = false;
		int m_CollisionSubTab = 0; // 0 = Matrix Grid, 1 = Collision Profiles
		int m_ChannelFilter = 0;   // 0 = Object Channels, 1 = Trace Channels, 2 = All Channels
		int m_ProfileChannelFilter = 0; // 0 = All Channels, 1 = Object Channels, 2 = Trace Channels
		int m_SelectedProfile = 0;
		float m_CollisionScrollY = 0.0f;
		float m_ChannelsScrollY = 0.0f;
		float m_ProfileScrollY = 0.0f;
		float m_ProfileListScrollY = 0.0f;
		bool m_CollisionTriangleOnly = false;
		bool m_ShowAllChannels = false;
		struct StartupSettings
		{
			std::string Renderer = "opengl";
			std::string StartScene;
			std::string ContentRoot;
		};
		StartupSettings m_Startup;
		std::vector<std::string> m_SceneOptions;
		std::vector<std::string> m_Packages;
		std::string m_StartupContentRootBuffer;
		std::string m_Status = "project.we.yaml `rendering`";
		bool m_StatusIsError = false;
		bool m_PendingSave = false;
		double m_LastChangeSeconds = 0.0;
		void RegisterProjectSettings();
		void RegisterImportSettings();
		void RegisterWorldSettings();
		void EnsureDefaultProfiles();
		void RenderCollisionTab(Wui::WuiContext& ctx, const Wui::WuiRect& page,
			const Wui::WuiTheme& theme, PanelHost& host);
		void RenderCollisionProfiles(Wui::WuiContext& ctx, const Wui::WuiRect& page,
			const Wui::WuiTheme& theme, PanelHost& host);
	};
}
