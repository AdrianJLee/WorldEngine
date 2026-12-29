#pragma once

#include "World/WUI/WuiWidgets.h"

#include <cstdint>
#include <filesystem>
#include <string>

namespace World::Editor
{
	enum class RestoreWindowsMode : int
	{
		Ask = 0,
		Tabs = 1,
		Layout = 2,
		None = 3,
	};

	//
	struct EditorPreferencesData
	{
		std::string Language = "en";
		Wui::WuiThemeMode Theme = Wui::WuiThemeMode::Dark;
		float UiScale = 1.30f;                          // 0.8..1.8
		bool TermHints = true;

		float ScriptFontSize = 14.0f;
		bool AssetHotReload = true;
		bool SceneAutoReload = true;
		bool StartupAutoOpenLastProject = false;
		RestoreWindowsMode RestoreWindows = RestoreWindowsMode::Ask;
		int AiControlPort = 0;                          // 0..65535
		int LogLevel = 2;
		bool DiagFrameTiming = false;                   // WLD_FRAME_TIMING
		bool DiagPresentTrace = false;                  // WLD_VK_PRESENT_TRACE
		bool DiagGlTrace = false;                       // WLD_GL_TRACE_DRAW
		bool DiagAssetTrace = false;                    // WLD_ASSET_HOTRELOAD_TRACE
		bool DiagVulkanValidation = true;
		bool ViewportLightRangesAll = false;
		bool ViewportColliderOutlinesAll = false;
		bool ViewportColliderOutlinesEnabled = true;
		bool NavMeshAutoDynamicBake = false;
	};

	class EditorPreferences
	{
	public:
		static EditorPreferences& Get();

		void Load(const std::filesystem::path& path);
		const EditorPreferencesData& Data() const { return m_Data; }
		const std::filesystem::path& Path() const { return m_Path; }
		const std::string& LastSaveError() const { return m_LastSaveError; }
		uint64_t Generation() const { return m_Generation; }

		void SetLanguage(const std::string& language);
		void SetThemeMode(Wui::WuiThemeMode mode);
		void SetUiScale(float scale);
		void SetShowTermHints(bool enabled);
		void SetScriptFontSize(float size);
		void SetAssetHotReload(bool enabled);
		void SetSceneAutoReload(bool enabled);
		void SetStartupAutoOpenLastProject(bool enabled);
		void SetRestoreWindows(RestoreWindowsMode mode);
		void SetAiControlPort(int port);
		void SetLogLevel(int level);
		void SetDiagFrameTiming(bool enabled);
		void SetDiagPresentTrace(bool enabled);
		void SetDiagGlTrace(bool enabled);
		void SetDiagAssetTrace(bool enabled);
		void SetDiagVulkanValidation(bool enabled);
		void SetViewportLightRangesAll(bool enabled);
		void SetViewportColliderOutlinesAll(bool enabled);
		void SetViewportColliderOutlinesEnabled(bool enabled);
		void SetNavMeshAutoDynamicBake(bool enabled);

		void Apply() const;
		bool Save(std::string* error = nullptr) const;
		static void RegisterSettings();

	private:
		void ApplyDiagnosticEnvironment() const;
		void Commit();

		std::filesystem::path m_Path;
		EditorPreferencesData m_Data;
		std::string m_LastSaveError;
		uint64_t m_Generation = 0;
	};
}
