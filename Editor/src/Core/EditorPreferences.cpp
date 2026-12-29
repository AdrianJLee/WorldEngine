#include "wldpch.h"
#include "Core/EditorPreferences.h"

#include "World/Core/Log.h"
#include "World/Settings/SettingsRegistry.h"
#include "World/WUI/WuiJson.h"
#include "World/WUI/WuiLocalization.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <utility>

namespace World::Editor
{
	namespace
	{
		const char* ThemeToString(Wui::WuiThemeMode mode)
		{
			switch (mode)
			{
				case Wui::WuiThemeMode::Light: return "light";
				case Wui::WuiThemeMode::System: return "system";
				case Wui::WuiThemeMode::Dark:
				default: return "dark";
			}
		}

		Wui::WuiThemeMode ThemeFromString(const std::string& value)
		{
			if (value == "light") return Wui::WuiThemeMode::Light;
			if (value == "system") return Wui::WuiThemeMode::System;
			return Wui::WuiThemeMode::Dark;
		}

		const char* RestoreModeToString(RestoreWindowsMode mode)
		{
			switch (mode)
			{
				case RestoreWindowsMode::Tabs: return "tabs";
				case RestoreWindowsMode::Layout: return "layout";
				case RestoreWindowsMode::None: return "none";
				case RestoreWindowsMode::Ask:
				default: return "ask";
			}
		}

		RestoreWindowsMode RestoreModeFromString(const std::string& value)
		{
			if (value == "tabs") return RestoreWindowsMode::Tabs;
			if (value == "layout") return RestoreWindowsMode::Layout;
			if (value == "none") return RestoreWindowsMode::None;
			return RestoreWindowsMode::Ask;
		}

		struct LogLevelOption
		{
			const char* Value;
			const char* Label;
			spdlog::level::level_enum Level;
		};
		const LogLevelOption kLogLevels[] = {
			{ "trace", "Trace", spdlog::level::trace },
			{ "debug", "Debug", spdlog::level::debug },
			{ "info", "Info", spdlog::level::info },
			{ "warn", "Warn", spdlog::level::warn },
			{ "error", "Error", spdlog::level::err },
			{ "off", "Off", spdlog::level::off },
		};
		constexpr int kLogLevelCount = static_cast<int>(sizeof(kLogLevels) / sizeof(kLogLevels[0]));

		int ClampLogLevel(int level)
		{
			return std::clamp(level, 0, kLogLevelCount - 1);
		}

		int LogLevelFromString(const std::string& value)
		{
			for (int i = 0; i < kLogLevelCount; ++i)
				if (value == kLogLevels[i].Value)
					return i;
			return 2;   // info
		}

		void SetEnvIfUnset(const char* name, const char* value)
		{
			if (std::getenv(name))
				return;
			_putenv_s(name, value);
		}

		std::string FormatFloat(float value)
		{
			char buffer[32] = {};
			const std::to_chars_result result = std::to_chars(buffer, buffer + sizeof(buffer), value);
			if (result.ec != std::errc())
				return std::to_string(value);
			return std::string(buffer, result.ptr);
		}

		std::string FormatBool(bool value) { return value ? "true" : "false"; }
	}

	EditorPreferences& EditorPreferences::Get()
	{
		static EditorPreferences preferences;
		return preferences;
	}

	void EditorPreferences::Load(const std::filesystem::path& path)
	{
		m_Path = path;
		m_Data = {};
		m_LastSaveError.clear();
		std::ifstream file(path, std::ios::binary);
		std::optional<Wui::JsonValue> root;
		if (!file)
			WLD_CORE_INFO("EditorPreferences: {0} not found, using defaults (English/Dark/Per-monitor DPI)", path.string());
		else
		{
			std::ostringstream buffer;
			buffer << file.rdbuf();
			std::string error;
			root = Wui::JsonValue::Parse(buffer.str(), &error);
			if (!root || root->type != Wui::JsonValue::Type::Object)
				WLD_CORE_WARN("EditorPreferences parse failed ({0}): {1} (using defaults)", path.string(), error);
			else
				for (const auto& [key, value] : root->Object)
				{
					const bool isBool = value.type == Wui::JsonValue::Type::Bool;
					const bool isNumber = value.type == Wui::JsonValue::Type::Number;
					const bool isString = value.type == Wui::JsonValue::Type::String;
					if (key == "language" && isString)
						m_Data.Language = value.String;
					else if (key == "theme" && isString)
						m_Data.Theme = ThemeFromString(value.String);
					else if (key == "ui_scale" && isNumber)
						m_Data.UiScale = std::clamp(static_cast<float>(value.Number), 0.8f, 1.8f);
					else if (key == "term_hints" && isBool)
						m_Data.TermHints = value.Bool;
					else if (key == "script_font_size" && isNumber)
						m_Data.ScriptFontSize = std::clamp(static_cast<float>(value.Number), 10.0f, 32.0f);
					else if (key == "asset_hot_reload" && isBool)
						m_Data.AssetHotReload = value.Bool;
					else if (key == "scene_auto_reload" && isBool)
						m_Data.SceneAutoReload = value.Bool;
					else if (key == "startup_auto_open_last_project" && isBool)
						m_Data.StartupAutoOpenLastProject = value.Bool;
					else if (key == "restore_windows" && isString)
						m_Data.RestoreWindows = RestoreModeFromString(value.String);
					else if (key == "ai_control_port" && isNumber)
						m_Data.AiControlPort = std::clamp(static_cast<int>(value.Number), 0, 65535);
					else if (key == "log_level" && isString)
						m_Data.LogLevel = LogLevelFromString(value.String);
					else if (key == "diag_frame_timing" && isBool)
						m_Data.DiagFrameTiming = value.Bool;
					else if (key == "diag_present_trace" && isBool)
						m_Data.DiagPresentTrace = value.Bool;
					else if (key == "diag_gl_trace" && isBool)
						m_Data.DiagGlTrace = value.Bool;
					else if (key == "diag_asset_trace" && isBool)
						m_Data.DiagAssetTrace = value.Bool;
					else if (key == "diag_vulkan_validation" && isBool)
						m_Data.DiagVulkanValidation = value.Bool;
					else if (key == "viewport_light_ranges_all" && isBool)
						m_Data.ViewportLightRangesAll = value.Bool;
					else if (key == "viewport_collider_outlines_all" && isBool)
						m_Data.ViewportColliderOutlinesAll = value.Bool;
					else if (key == "viewport_collider_outlines_enabled" && isBool)
						m_Data.ViewportColliderOutlinesEnabled = value.Bool;
					else if (key == "navmesh_auto_dynamic_bake" && isBool)
						m_Data.NavMeshAutoDynamicBake = value.Bool;
				}
		}
		if (const char* language = std::getenv("WLD_LANG"))
			if (language[0])
				m_Data.Language = language;
		if (const char* theme = std::getenv("WLD_UI_THEME"))
		{
			if (std::strcmp(theme, "light") == 0) m_Data.Theme = Wui::WuiThemeMode::Light;
			else if (std::strcmp(theme, "system") == 0) m_Data.Theme = Wui::WuiThemeMode::System;
			else if (std::strcmp(theme, "dark") == 0) m_Data.Theme = Wui::WuiThemeMode::Dark;
		}
		if (const char* scale = std::getenv("WLD_UI_SCALE"))
		{
			const float parsed = static_cast<float>(std::atof(scale));
			if (parsed >= 0.5f && parsed <= 2.0f)
				m_Data.UiScale = parsed;
		}
		if (const char* hints = std::getenv("WLD_UI_TERM_HINTS"))
			m_Data.TermHints = !(hints[0] == '0' || hints[0] == '\0');
		if (const char* restore = std::getenv("WLD_RESTORE_WINDOWS"))
			if (restore[0])
				m_Data.RestoreWindows = RestoreModeFromString(restore);
		WLD_CORE_INFO("EditorPreferences loaded: {0} (language={1} theme={2} scale={3:.2f} termHints={4} scriptFont={5:.0f} hotReload={6} aiPort={7} log={8} sceneReload={9})",
			path.string(), m_Data.Language, ThemeToString(m_Data.Theme), m_Data.UiScale,
			m_Data.TermHints ? 1 : 0, m_Data.ScriptFontSize, m_Data.AssetHotReload ? 1 : 0,
			m_Data.AiControlPort, kLogLevels[ClampLogLevel(m_Data.LogLevel)].Value,
			m_Data.SceneAutoReload ? 1 : 0);
		Apply();
		ApplyDiagnosticEnvironment();
		RegisterSettings();
	}

	void EditorPreferences::ApplyDiagnosticEnvironment() const
	{
		SetEnvIfUnset("WLD_FRAME_TIMING", m_Data.DiagFrameTiming ? "1" : "0");
		SetEnvIfUnset("WLD_ASSET_HOTRELOAD_TRACE", m_Data.DiagAssetTrace ? "1" : "0");
		SetEnvIfUnset("WLD_VULKAN_VALIDATION", m_Data.DiagVulkanValidation ? "1" : "0");
		if (m_Data.DiagPresentTrace)
			SetEnvIfUnset("WLD_VK_PRESENT_TRACE", "1");
		if (m_Data.DiagGlTrace)
			SetEnvIfUnset("WLD_GL_TRACE_DRAW", "1");
	}

	void EditorPreferences::Apply() const
	{
		ApplyDiagnosticEnvironment();
		Wui::SetLanguage(m_Data.Language);
		Wui::SetThemeMode(m_Data.Theme);
		Wui::SetUiScale(m_Data.UiScale);
		Wui::SetShowTermHints(m_Data.TermHints);
		const spdlog::level::level_enum level = kLogLevels[ClampLogLevel(m_Data.LogLevel)].Level;
		if (auto logger = Log::GetCoreLogger())
			logger->set_level(level);
		if (auto logger = Log::GetClientLogger())
			logger->set_level(level);
	}

	bool EditorPreferences::Save(std::string* error) const
	{
		if (m_Path.empty())
		{
			if (error) *error = "editor preferences path is empty";
			return false;
		}
		std::ofstream file(m_Path, std::ios::binary | std::ios::trunc);
		if (!file)
		{
			if (error) *error = "cannot write " + m_Path.string();
			return false;
		}
		file << "{\n"
			<< "  \"language\": \"" << m_Data.Language << "\",\n"
			<< "  \"theme\": \"" << ThemeToString(m_Data.Theme) << "\",\n"
			<< "  \"ui_scale\": " << FormatFloat(m_Data.UiScale) << ",\n"
			<< "  \"term_hints\": " << FormatBool(m_Data.TermHints) << ",\n"
			<< "  \"script_font_size\": " << FormatFloat(m_Data.ScriptFontSize) << ",\n"
			<< "  \"asset_hot_reload\": " << FormatBool(m_Data.AssetHotReload) << ",\n"
			<< "  \"scene_auto_reload\": " << FormatBool(m_Data.SceneAutoReload) << ",\n"
			<< "  \"startup_auto_open_last_project\": " << FormatBool(m_Data.StartupAutoOpenLastProject) << ",\n"
			<< "  \"restore_windows\": \"" << RestoreModeToString(m_Data.RestoreWindows) << "\",\n"
			<< "  \"ai_control_port\": " << m_Data.AiControlPort << ",\n"
			<< "  \"log_level\": \"" << kLogLevels[ClampLogLevel(m_Data.LogLevel)].Value << "\",\n"
			<< "  \"diag_frame_timing\": " << FormatBool(m_Data.DiagFrameTiming) << ",\n"
			<< "  \"diag_present_trace\": " << FormatBool(m_Data.DiagPresentTrace) << ",\n"
			<< "  \"diag_gl_trace\": " << FormatBool(m_Data.DiagGlTrace) << ",\n"
			<< "  \"diag_asset_trace\": " << FormatBool(m_Data.DiagAssetTrace) << ",\n"
			<< "  \"diag_vulkan_validation\": " << FormatBool(m_Data.DiagVulkanValidation) << ",\n"
			<< "  \"viewport_light_ranges_all\": " << FormatBool(m_Data.ViewportLightRangesAll) << ",\n"
			<< "  \"viewport_collider_outlines_all\": " << FormatBool(m_Data.ViewportColliderOutlinesAll) << ",\n"
			<< "  \"viewport_collider_outlines_enabled\": " << FormatBool(m_Data.ViewportColliderOutlinesEnabled) << ",\n"
			<< "  \"navmesh_auto_dynamic_bake\": " << FormatBool(m_Data.NavMeshAutoDynamicBake) << "\n"
			<< "}\n";
		file.close();
		if (file) return true;
		if (error) *error = "cannot finish writing " + m_Path.u8string();
		return false;
	}

	void EditorPreferences::Commit()
	{
		++m_Generation;
		m_LastSaveError.clear();
		if (!Save(&m_LastSaveError))
			WLD_CORE_WARN("EditorPreferences save failed: {0}", m_LastSaveError);
	}

	void EditorPreferences::SetLanguage(const std::string& language)
	{
		if (m_Data.Language == language)
			return;
		m_Data.Language = language;
		Apply();
		Commit();
	}

	void EditorPreferences::SetThemeMode(Wui::WuiThemeMode mode)
	{
		if (m_Data.Theme == mode)
			return;
		m_Data.Theme = mode;
		Apply();
		Commit();
	}

	void EditorPreferences::SetUiScale(float scale)
	{
		const float clamped = std::clamp(scale, 0.8f, 1.8f);
		if (std::abs(m_Data.UiScale - clamped) < 0.001f)
			return;
		m_Data.UiScale = clamped;
		Apply();
		Commit();
	}

	void EditorPreferences::SetShowTermHints(bool enabled)
	{
		if (m_Data.TermHints == enabled)
			return;
		m_Data.TermHints = enabled;
		Apply();
		Commit();
	}

	void EditorPreferences::SetScriptFontSize(float size)
	{
		const float clamped = std::clamp(size, 10.0f, 32.0f);
		if (std::abs(m_Data.ScriptFontSize - clamped) < 0.01f)
			return;
		m_Data.ScriptFontSize = clamped;
		Commit();
	}

	void EditorPreferences::SetAssetHotReload(bool enabled)
	{
		if (m_Data.AssetHotReload == enabled)
			return;
		m_Data.AssetHotReload = enabled;
		Commit();
	}

	void EditorPreferences::SetSceneAutoReload(bool enabled)
	{
		if (m_Data.SceneAutoReload == enabled)
			return;
		m_Data.SceneAutoReload = enabled;
		Commit();
	}

	void EditorPreferences::SetStartupAutoOpenLastProject(bool enabled)
	{
		if (m_Data.StartupAutoOpenLastProject == enabled)
			return;
		m_Data.StartupAutoOpenLastProject = enabled;
		Commit();
	}

	void EditorPreferences::SetRestoreWindows(RestoreWindowsMode mode)
	{
		if (m_Data.RestoreWindows == mode)
			return;
		m_Data.RestoreWindows = mode;
		Commit();
	}

	void EditorPreferences::SetAiControlPort(int port)
	{
		const int clamped = std::clamp(port, 0, 65535);
		if (m_Data.AiControlPort == clamped)
			return;
		m_Data.AiControlPort = clamped;
		Commit();
	}

	void EditorPreferences::SetLogLevel(int level)
	{
		const int clamped = ClampLogLevel(level);
		if (m_Data.LogLevel == clamped)
			return;
		m_Data.LogLevel = clamped;
		Apply();
		Commit();
	}

	void EditorPreferences::SetDiagFrameTiming(bool enabled)
	{
		if (m_Data.DiagFrameTiming == enabled) return;
		m_Data.DiagFrameTiming = enabled;
		Commit();
	}

	void EditorPreferences::SetDiagPresentTrace(bool enabled)
	{
		if (m_Data.DiagPresentTrace == enabled) return;
		m_Data.DiagPresentTrace = enabled;
		Commit();
	}

	void EditorPreferences::SetDiagGlTrace(bool enabled)
	{
		if (m_Data.DiagGlTrace == enabled) return;
		m_Data.DiagGlTrace = enabled;
		Commit();
	}

	void EditorPreferences::SetDiagAssetTrace(bool enabled)
	{
		if (m_Data.DiagAssetTrace == enabled) return;
		m_Data.DiagAssetTrace = enabled;
		Commit();
	}

	void EditorPreferences::SetDiagVulkanValidation(bool enabled)
	{
		if (m_Data.DiagVulkanValidation == enabled) return;
		m_Data.DiagVulkanValidation = enabled;
		Commit();
	}

	void EditorPreferences::SetViewportLightRangesAll(bool enabled)
	{
		if (m_Data.ViewportLightRangesAll == enabled) return;
		m_Data.ViewportLightRangesAll = enabled;
		Commit();
	}

	void EditorPreferences::SetViewportColliderOutlinesAll(bool enabled)
	{
		if (m_Data.ViewportColliderOutlinesAll == enabled) return;
		m_Data.ViewportColliderOutlinesAll = enabled;
		Commit();
	}

	void EditorPreferences::SetViewportColliderOutlinesEnabled(bool enabled)
	{
		if (m_Data.ViewportColliderOutlinesEnabled == enabled) return;
		m_Data.ViewportColliderOutlinesEnabled = enabled;
		Commit();
	}

	void EditorPreferences::SetNavMeshAutoDynamicBake(bool enabled)
	{
		if (m_Data.NavMeshAutoDynamicBake == enabled) return;
		m_Data.NavMeshAutoDynamicBake = enabled;
		Commit();
	}

	//
	void EditorPreferences::RegisterSettings()
	{
		static bool registered = false;
		if (registered)
			return;
		registered = true;

		using Settings::SettingApply;
		using Settings::SettingDescriptor;
		using Settings::SettingOption;
		using Settings::SettingsRegistry;
		using Settings::SettingScope;
		using Settings::SettingType;
		using WriteFn = std::function<bool(const std::string&, std::string*)>;
		using ReadFn = std::function<std::string()>;
		using FlagFn = std::function<bool()>;

		SettingsRegistry& registry = SettingsRegistry::Get();
		EditorPreferences& prefs = EditorPreferences::Get();
		static const EditorPreferencesData defaults;

		auto describe = [](const char* id, const char* group, SettingType type, SettingApply apply,
			const char* label, const char* tooltip)
		{
			SettingDescriptor descriptor;
			descriptor.Id = id;
			descriptor.Group = group;
			descriptor.Type = type;
			descriptor.Scope = SettingScope::Editor;
			descriptor.Apply = apply;
			descriptor.Label = label;
			descriptor.Tooltip = tooltip;
			return descriptor;
		};

		auto addBool = [&registry, &describe](const char* id, const char* group, SettingApply apply,
			const char* label, const char* tooltip, ReadFn read, WriteFn write, FlagFn isDefault, FlagFn reset,
			bool advanced = false, FlagFn isEnabled = FlagFn {}, std::string disabledReason = std::string())
		{
			SettingDescriptor descriptor = describe(id, group, SettingType::Bool, apply, label, tooltip);
			descriptor.Read = std::move(read);
			descriptor.Write = std::move(write);
			descriptor.IsDefault = std::move(isDefault);
			descriptor.Reset = std::move(reset);
			descriptor.Advanced = advanced;
			descriptor.IsEnabled = std::move(isEnabled);
			descriptor.DisabledReason = std::move(disabledReason);
			registry.Register(std::move(descriptor));
		};

		auto addNumber = [&registry, &describe](const char* id, const char* group, SettingType type, SettingApply apply,
			const char* label, const char* tooltip, const char* unit, double min, double max, double step,
			ReadFn read, WriteFn write, FlagFn isDefault, FlagFn reset, bool advanced = false)
		{
			SettingDescriptor descriptor = describe(id, group, type, apply, label, tooltip);
			descriptor.Unit = unit;
			descriptor.Min = min;
			descriptor.Max = max;
			descriptor.Step = step;
			descriptor.Read = std::move(read);
			descriptor.Write = std::move(write);
			descriptor.IsDefault = std::move(isDefault);
			descriptor.Reset = std::move(reset);
			descriptor.Advanced = advanced;
			registry.Register(std::move(descriptor));
		};

		auto addEnum = [&registry, &describe](const char* id, const char* group, SettingApply apply,
			const char* label, const char* tooltip, std::vector<SettingOption> options,
			ReadFn read, WriteFn write, FlagFn isDefault, FlagFn reset, bool advanced = false)
		{
			SettingDescriptor descriptor = describe(id, group, SettingType::Enum, apply, label, tooltip);
			descriptor.Options = std::move(options);
			descriptor.Read = std::move(read);
			descriptor.Write = std::move(write);
			descriptor.IsDefault = std::move(isDefault);
			descriptor.Reset = std::move(reset);
			descriptor.Advanced = advanced;
			registry.Register(std::move(descriptor));
		};

		addEnum("editor.general.language", "General", SettingApply::Immediate, "Language",
			"Language\nSwitches the language used by the editor UI and panel text.\nDefault: English. Applies immediately.",
			{ SettingOption { "en", "English" }, SettingOption { "zh-CN", "Simplified Chinese" } },
			[&prefs] { return prefs.Data().Language; },
			[&prefs](const std::string& value, std::string*) { prefs.SetLanguage(value); return true; },
			[&prefs] { return prefs.Data().Language == defaults.Language; },
			[&prefs] { prefs.SetLanguage(defaults.Language); return true; });

		addBool("editor.general.term_hints", "General", SettingApply::Immediate, "Show English Terms",
			"Show English terms\nAppends the English term after translated feature/component/parameter names so docs and scripts can be cross-checked.\nDefault: on (only applies when the UI language is not English). Applies immediately.",
			[&prefs] { return FormatBool(prefs.Data().TermHints); },
			[&prefs](const std::string& value, std::string*) { prefs.SetShowTermHints(value == "true"); return true; },
			[&prefs] { return prefs.Data().TermHints == defaults.TermHints; },
			[&prefs] { prefs.SetShowTermHints(defaults.TermHints); return true; },
			false,
			[&prefs] { return prefs.Data().Language.rfind("en", 0) != 0; },
			"Only applies when the interface language is not English.");

		addEnum("editor.appearance.theme", "Appearance", SettingApply::Immediate, "Theme",
			"Theme\nDark is the default; Light and Follow System are also available.\nDefault: Dark. Applies immediately.",
			{ SettingOption { "dark", "Dark" }, SettingOption { "light", "Light" },
				SettingOption { "system", "Follow System" } },
			[&prefs] { return std::string(ThemeToString(prefs.Data().Theme)); },
			[&prefs](const std::string& value, std::string*) { prefs.SetThemeMode(ThemeFromString(value)); return true; },
			[&prefs] { return prefs.Data().Theme == defaults.Theme; },
			[&prefs] { prefs.SetThemeMode(defaults.Theme); return true; });

		addNumber("editor.appearance.ui_scale", "Appearance", SettingType::Float, SettingApply::Immediate,
			"UI Scale",
			"UI scale\nScales the whole UI (layout + controls + text) together; the default is derived from the display DPI.\nRange: 0.8 - 1.8. Applies immediately.",
			"x", 0.8, 1.8, 0.01,
			[&prefs] { return FormatFloat(prefs.Data().UiScale); },
			[&prefs](const std::string& value, std::string*) { prefs.SetUiScale(static_cast<float>(std::atof(value.c_str()))); return true; },
			[&prefs] { return std::abs(prefs.Data().UiScale - defaults.UiScale) < 0.001f; },
			[&prefs] { prefs.SetUiScale(defaults.UiScale); return true; });

		addNumber("editor.editor.script_font_size", "Editor", SettingType::Float, SettingApply::Immediate,
			"Script Editor Font Size",
			"Script editor font size\nFont size used by script windows (Ctrl+wheel still zooms temporarily).\nRange: 10 - 32 px. Applies immediately.",
			"px", 10.0, 32.0, 1.0,
			[&prefs] { return FormatFloat(prefs.Data().ScriptFontSize); },
			[&prefs](const std::string& value, std::string*) { prefs.SetScriptFontSize(static_cast<float>(std::atof(value.c_str()))); return true; },
			[&prefs] { return std::abs(prefs.Data().ScriptFontSize - defaults.ScriptFontSize) < 0.001f; },
			[&prefs] { prefs.SetScriptFontSize(defaults.ScriptFontSize); return true; });

		addBool("editor.workflow.asset_hot_reload", "Workflow", SettingApply::Immediate, "Asset Hot Reload",
			"Asset hot reload\nRe-imports textures/materials/models after they change on disk (content-hash based; rewriting identical content does not trigger).\nDefault: on (the WLD_ASSET_HOTRELOAD environment variable overrides). Applies immediately.",
			[&prefs] { return FormatBool(prefs.Data().AssetHotReload); },
			[&prefs](const std::string& value, std::string*) { prefs.SetAssetHotReload(value == "true"); return true; },
			[&prefs] { return prefs.Data().AssetHotReload == defaults.AssetHotReload; },
			[&prefs] { prefs.SetAssetHotReload(defaults.AssetHotReload); return true; });

		addBool("editor.workflow.scene_auto_reload", "Workflow", SettingApply::Immediate, "Scene Auto Reload",
			"Scene auto reload\nReopens the open level when its .wlevel changes on disk, but only while the document has no unsaved edits and the editor is in Edit mode; the selection and the editor camera are restored. With unsaved edits the scene is never replaced (the viewport keeps showing the reopen prompt).\nDefault: on (the WLD_SCENE_AUTORELOAD=0 environment variable overrides). Applies immediately.",
			[&prefs] { return FormatBool(prefs.Data().SceneAutoReload); },
			[&prefs](const std::string& value, std::string*)
			{ prefs.SetSceneAutoReload(value == "true"); return true; },
			[&prefs] { return prefs.Data().SceneAutoReload == defaults.SceneAutoReload; },
			[&prefs] { prefs.SetSceneAutoReload(defaults.SceneAutoReload); return true; });

		addBool("editor.workflow.startup_auto_open_last_project", "Workflow", SettingApply::Restart,
			"Open Last Project at Startup",
			"Open the last project at startup\nWhen the editor starts without --project or WLD_PROJECT_DIR, "
			"restart into the most recent project once (the startup launcher is skipped); turn off to always "
			"show the project launcher.\nDefault: off. Takes effect after restarting the editor.",
			[&prefs] { return FormatBool(prefs.Data().StartupAutoOpenLastProject); },
			[&prefs](const std::string& value, std::string*)
			{
				prefs.SetStartupAutoOpenLastProject(value == "true");
				return true;
			},
			[&prefs] { return prefs.Data().StartupAutoOpenLastProject == defaults.StartupAutoOpenLastProject; },
			[&prefs] { prefs.SetStartupAutoOpenLastProject(defaults.StartupAutoOpenLastProject); return true; });

		addEnum("editor.workflow.restore_windows", "Workflow", SettingApply::Restart, "Restore Open Windows",
			"How to restore floating windows from the previous session at startup\nDefault: Ask (once at startup, with \"Remember my choice\").\n"
			"Restore as tab = no floating window and no focus stealing; Restore last state = the floating window remains but does not steal focus.\nTakes effect after restarting the editor.",
			{ SettingOption { "ask", "Ask Every Time" },
				SettingOption { "tabs", "Restore as Top-Bar Tabs" },
				SettingOption { "layout", "Restore Previous Layout" },
				SettingOption { "none", "Don't Restore" } },
			[&prefs] { return std::string(RestoreModeToString(prefs.Data().RestoreWindows)); },
			[&prefs](const std::string& value, std::string*) { prefs.SetRestoreWindows(RestoreModeFromString(value)); return true; },
			[&prefs] { return prefs.Data().RestoreWindows == defaults.RestoreWindows; },
			[&prefs] { prefs.SetRestoreWindows(defaults.RestoreWindows); return true; });

		addNumber("editor.automation.ai_control_port", "Automation", SettingType::Int, SettingApply::Restart,
			"AI Control Port",
			"AI control port\nListens on 127.0.0.1 only; lets scripts/AI read the accessibility tree and take screenshots; 0 = off. The --ai-control=<port> argument takes precedence.\nDefault: 0 (off). Takes effect after restarting the editor.",
			"", 0.0, 65535.0, 1.0,
			[&prefs] { return std::to_string(prefs.Data().AiControlPort); },
			[&prefs](const std::string& value, std::string*) { prefs.SetAiControlPort(std::atoi(value.c_str())); return true; },
			[&prefs] { return prefs.Data().AiControlPort == defaults.AiControlPort; },
			[&prefs] { prefs.SetAiControlPort(defaults.AiControlPort); return true; });

		addEnum("editor.diagnostics.log_level", "Diagnostics", SettingApply::Immediate, "Log Level",
			"Log level\nMinimum level for the console and the log file; use Trace/Debug when investigating.\nDefault: Info. Applies immediately.",
			{ SettingOption { "trace", "Trace" }, SettingOption { "debug", "Debug" },
				SettingOption { "info", "Info" }, SettingOption { "warn", "Warn" },
				SettingOption { "error", "Error" }, SettingOption { "off", "Off" } },
			[&prefs] { return std::string(kLogLevels[ClampLogLevel(prefs.Data().LogLevel)].Value); },
			[&prefs](const std::string& value, std::string*) { prefs.SetLogLevel(LogLevelFromString(value)); return true; },
			[&prefs] { return prefs.Data().LogLevel == defaults.LogLevel; },
			[&prefs] { prefs.SetLogLevel(defaults.LogLevel); return true; });

		addBool("editor.diagnostics.frame_timing", "Diagnostics", SettingApply::Restart, "Frame Timing",
			"Frame timing\nSplits a frame into scene update / UI / record-submit phases and prints their timings (WLD_FRAME_TIMING). Debug only.\nDefault: off. Takes effect after restarting the editor.",
			[&prefs] { return FormatBool(prefs.Data().DiagFrameTiming); },
			[&prefs](const std::string& value, std::string*) { prefs.SetDiagFrameTiming(value == "true"); return true; },
			[&prefs] { return prefs.Data().DiagFrameTiming == defaults.DiagFrameTiming; },
			[&prefs] { prefs.SetDiagFrameTiming(defaults.DiagFrameTiming); return true; }, true);

		addBool("editor.diagnostics.present_trace", "Diagnostics", SettingApply::Restart, "Present Trace",
			"Present trace\nPrints acquire/present state every frame (WLD_VK_PRESENT_TRACE) to diagnose blank windows or present failures. Debug only.\nDefault: off. Takes effect after restarting the editor.",
			[&prefs] { return FormatBool(prefs.Data().DiagPresentTrace); },
			[&prefs](const std::string& value, std::string*) { prefs.SetDiagPresentTrace(value == "true"); return true; },
			[&prefs] { return prefs.Data().DiagPresentTrace == defaults.DiagPresentTrace; },
			[&prefs] { prefs.SetDiagPresentTrace(defaults.DiagPresentTrace); return true; }, true);

		addBool("editor.diagnostics.gl_trace", "Diagnostics", SettingApply::Restart, "OpenGL Draw Trace",
			"OpenGL draw trace\nLogs texture/FBO/program bindings and draw calls (WLD_GL_TRACE_DRAW) to diagnose black screens and wrong frames. Debug only.\nDefault: off. Takes effect after restarting the editor.",
			[&prefs] { return FormatBool(prefs.Data().DiagGlTrace); },
			[&prefs](const std::string& value, std::string*) { prefs.SetDiagGlTrace(value == "true"); return true; },
			[&prefs] { return prefs.Data().DiagGlTrace == defaults.DiagGlTrace; },
			[&prefs] { prefs.SetDiagGlTrace(defaults.DiagGlTrace); return true; }, true);

		addBool("editor.diagnostics.asset_trace", "Diagnostics", SettingApply::Restart, "Asset Hot Reload Trace",
			"Asset hot reload trace\nPrints every hot-reload decision (content hash / re-import) in detail (WLD_ASSET_HOTRELOAD_TRACE). Debug only.\nDefault: off. Takes effect after restarting the editor.",
			[&prefs] { return FormatBool(prefs.Data().DiagAssetTrace); },
			[&prefs](const std::string& value, std::string*) { prefs.SetDiagAssetTrace(value == "true"); return true; },
			[&prefs] { return prefs.Data().DiagAssetTrace == defaults.DiagAssetTrace; },
			[&prefs] { prefs.SetDiagAssetTrace(defaults.DiagAssetTrace); return true; }, true);

		addBool("editor.diagnostics.vulkan_validation", "Diagnostics", SettingApply::Restart, "Vulkan Validation",
			"Vulkan validation\nPrints VUID violations and object names (WLD_VULKAN_VALIDATION); device-lost forensics relies on it, so keep it on except while measuring performance.\nDefault: on. Takes effect after restarting the editor.",
			[&prefs] { return FormatBool(prefs.Data().DiagVulkanValidation); },
			[&prefs](const std::string& value, std::string*) { prefs.SetDiagVulkanValidation(value == "true"); return true; },
			[&prefs] { return prefs.Data().DiagVulkanValidation == defaults.DiagVulkanValidation; },
			[&prefs] { prefs.SetDiagVulkanValidation(defaults.DiagVulkanValidation); return true; }, true);

		WLD_CORE_INFO("SettingsRegistry: Registered {0} editor preferences", registry.OfScope(SettingScope::Editor).size());
	}
}
