#include "wldpch.h"
#include "WUI/Panels/SettingsPanel.h"

#include "WUI/Shell/SettingsUi.h"
#include "World/Audio/AudioSettings.h"
#include "World/Gameplay/Framework/InputSettings.h"
#include "World/Level/Runtime/StreamingSettings.h"
#include "World/NavMesh/NavigationSettings.h"
#include "World/Physics/PhysicsSettings.h"
#include "World/Renderer/RenderSettings.h"
#include "World/Renderer/Renderer.h"
#include "World/Renderer/Renderer3D.h"
#include "World/Script/Runtime/ScriptingSettings.h"
#include "World/Settings/SettingsRegistry.h"
#include "World/WUI/LocalizationSettings.h"
#include "World/WUI/Widgets/WuiChrome.h"
#include "World/WUI/WuiAccessibility.h"
#include "World/WUI/WuiLocalization.h"
#include "World/WUI/WuiWidgets.h"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>

namespace World
{
	namespace
	{
		struct ProjectCategoryEntry
		{
			int Index;
			const char* Slug;
			const char* Key;
			const char* English;
			std::vector<const char*> Groups;
		};

		const std::vector<ProjectCategoryEntry>& ProjectCategories()
		{
			static const std::vector<ProjectCategoryEntry> entries = {
				{ 0,  "all",              "settings.category.all",              "All",
					{ "Metadata", "Startup", "Window", "Packaging", "Plugins", "Rendering", "Physics", "Streaming", "Input", "Audio", "Navigation", "Scripting", "Localization" } },
				{ 1,  "startup_metadata", "settings.category.startup_metadata", "Project & Startup",  { "Metadata", "Startup" } },
				{ 2,  "window_packaging", "settings.category.window_packaging", "Window & Packaging", { "Window", "Packaging" } },
				{ 3,  "plugins",          "settings.category.plugins",          "Plugins",            { "Plugins" } },
				{ 4,  "rendering",        "settings.category.rendering",        "Rendering",          { "Rendering" } },
				{ 5,  "physics",          "settings.category.physics",          "Physics",            { "Physics" } },
				{ 6,  "streaming",        "settings.category.streaming",        "Streaming",          { "Streaming" } },
				{ 7,  "input",            "settings.category.input",            "Input",              { "Input" } },
				{ 8,  "audio",            "settings.category.audio",            "Audio",              { "Audio" } },
				{ 9,  "navigation",       "settings.category.navigation",       "Navigation",         { "Navigation" } },
				{ 10, "scripting",        "settings.category.scripting",        "Scripting",          { "Scripting" } },
				{ 11, "localization",     "settings.category.localization",     "Localization",       { "Localization" } },
			};
			return entries;
		}

		double NowSeconds()
		{
			return std::chrono::duration<double>(
				std::chrono::steady_clock::now().time_since_epoch()).count();
		}

		std::string FormatFloat(float value)
		{
			char buffer[32] = {};
			std::snprintf(buffer, sizeof(buffer), "%g", static_cast<double>(value));
			return buffer;
		}

		std::string BoolText(bool value) { return value ? "true" : "false"; }

		std::string TrimCopy(std::string_view raw)
		{
			size_t start = 0;
			while (start < raw.size() && (raw[start] == ' ' || raw[start] == '\t'))
				++start;
			size_t end = raw.size();
			while (end > start && (raw[end - 1] == ' ' || raw[end - 1] == '\t'))
				--end;
			return std::string(raw.substr(start, end - start));
		}

		bool ValidateRelativePath(const std::string& raw, std::string* normalized, std::string* error)
		{
			const std::string trimmed = TrimCopy(raw);
			if (trimmed.empty())
			{
				if (error) *error = "Path must not be empty";
				return false;
			}
			if (trimmed.find('\\') != std::string::npos)
			{
				if (error) *error = "Path must use '/' separators";
				return false;
			}
			const std::filesystem::path path(trimmed);
			if (path.is_absolute() || path.has_root_name())
			{
				if (error) *error = "Path must be relative";
				return false;
			}
			for (const auto& part : path)
			{
				if (part == "..")
				{
					if (error) *error = "Path must not contain '..'";
					return false;
				}
			}
			std::string cleaned;
			for (const auto& part : path)
			{
				if (!cleaned.empty() && cleaned.back() != '/')
					cleaned += '/';
				cleaned += part.string();
			}
			if (normalized)
				*normalized = cleaned.empty() ? trimmed : cleaned;
			return true;
		}

		std::string JoinCsv(const std::vector<std::string>& items)
		{
			std::string out;
			for (size_t i = 0; i < items.size(); ++i)
			{
				if (i > 0)
					out += ", ";
				out += items[i];
			}
			return out;
		}

		bool SplitCsv(const std::string& raw, std::vector<std::string>* out, bool validatePaths, std::string* error)
		{
			std::vector<std::string> parsed;
			size_t pos = 0;
			while (pos <= raw.size())
			{
				const size_t comma = raw.find(',', pos);
				const std::string_view piece = comma == std::string::npos
					? std::string_view(raw).substr(pos)
					: std::string_view(raw).substr(pos, comma - pos);
				std::string item = TrimCopy(piece);
				if (!item.empty())
				{
					if (validatePaths)
					{
						std::string normalized;
						if (!ValidateRelativePath(item, &normalized, error))
							return false;
						item = std::move(normalized);
					}
					if (std::find(parsed.begin(), parsed.end(), item) == parsed.end())
						parsed.push_back(std::move(item));
				}
				if (comma == std::string::npos)
					break;
				pos = comma + 1;
			}
			*out = std::move(parsed);
			return true;
		}

		bool CategoryHasModified(const std::vector<const char*>& groups)
		{
			Settings::SettingsRegistry& registry = Settings::SettingsRegistry::Get();
			for (const char* group : groups)
			{
				for (const Settings::SettingDescriptor* desc : registry.OfScope(Settings::SettingScope::Project, group))
				{
					if (desc->IsDefault && !desc->IsDefault())
						return true;
				}
			}
			return false;
		}

		bool ContainsString(const std::vector<std::string>& list, std::string_view item)
		{
			return std::find(list.begin(), list.end(), item) != list.end();
		}

		void ToggleString(std::vector<std::string>& list, const std::string& item)
		{
			auto it = std::find(list.begin(), list.end(), item);
			if (it != list.end())
				list.erase(it);
			else
				list.push_back(item);
		}
	}

	std::vector<std::string> SettingsPanel::ProjectCategoryLabels() const
	{
		const auto& cats = ProjectCategories();
		std::vector<std::string> labels;
		labels.reserve(cats.size());
		for (const ProjectCategoryEntry& entry : cats)
			labels.push_back(Wui::Tr(entry.Key, entry.English));
		return labels;
	}

	std::vector<std::string> SettingsPanel::ProjectGroupsForSelectedCategory() const
	{
		const auto& cats = ProjectCategories();
		const int idx = std::clamp(m_ProjectCategory, 0, static_cast<int>(cats.size()) - 1);
		std::vector<std::string> out;
		out.reserve(cats[static_cast<size_t>(idx)].Groups.size());
		for (const char* group : cats[static_cast<size_t>(idx)].Groups)
			out.emplace_back(group);
		return out;
	}

	void SettingsPanel::RegisterProjectSettings()
	{
		ClaimRegistryOwnership();
		using Settings::SettingApply;
		using Settings::SettingDescriptor;
		using Settings::SettingOption;
		using Settings::SettingsRegistry;
		using Settings::SettingScope;
		using Settings::SettingType;
		using ReadFn = std::function<std::string()>;
		using WriteFn = std::function<bool(const std::string&, std::string*)>;
		using FlagFn = std::function<bool()>;

		SettingsRegistry& registry = SettingsRegistry::Get();
		registry.ClearScope(SettingScope::Project);

		auto describe = [](const char* id, const char* group, SettingType type, SettingApply apply,
			const char* label, const char* tooltip)
		{
			SettingDescriptor descriptor;
			descriptor.Id = id;
			descriptor.Group = group;
			descriptor.Type = type;
			descriptor.Scope = SettingScope::Project;
			descriptor.Apply = apply;
			descriptor.Label = label;
			descriptor.Tooltip = tooltip;
			return descriptor;
		};

		auto addBool = [&registry, &describe](const char* id, const char* group, SettingApply apply,
			const char* label, const char* tooltip, ReadFn read, WriteFn write, FlagFn isDefault, FlagFn reset)
		{
			SettingDescriptor descriptor = describe(id, group, SettingType::Bool, apply, label, tooltip);
			descriptor.Read = std::move(read);
			descriptor.Write = std::move(write);
			descriptor.IsDefault = std::move(isDefault);
			descriptor.Reset = std::move(reset);
			registry.Register(std::move(descriptor));
		};

		auto addNumber = [&registry, &describe](const char* id, const char* group, SettingType type,
			SettingApply apply, const char* label, const char* tooltip, const char* unit,
			double min, double max, double step, ReadFn read, WriteFn write, FlagFn isDefault, FlagFn reset)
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
			registry.Register(std::move(descriptor));
		};

		auto addEnum = [&registry, &describe](const char* id, const char* group, SettingApply apply,
			const char* label, const char* tooltip, std::vector<SettingOption> options,
			ReadFn read, WriteFn write, FlagFn isDefault, FlagFn reset)
		{
			SettingDescriptor descriptor = describe(id, group, SettingType::Enum, apply, label, tooltip);
			descriptor.Options = std::move(options);
			descriptor.Read = std::move(read);
			descriptor.Write = std::move(write);
			descriptor.IsDefault = std::move(isDefault);
			descriptor.Reset = std::move(reset);
			registry.Register(std::move(descriptor));
		};

		auto addText = [&registry, &describe](const char* id, const char* group, SettingType type,
			SettingApply apply, const char* label, const char* tooltip,
			ReadFn read, WriteFn write, FlagFn isDefault, FlagFn reset)
		{
			SettingDescriptor descriptor = describe(id, group, type, apply, label, tooltip);
			descriptor.Read = std::move(read);
			descriptor.Write = std::move(write);
			descriptor.IsDefault = std::move(isDefault);
			descriptor.Reset = std::move(reset);
			registry.Register(std::move(descriptor));
		};

		auto markChanged = [this]()
		{
			m_PendingSave = true;
			m_LastChangeSeconds = NowSeconds();
			m_Status = Wui::Tr("settings.status.applied", "Applied — saving...");
			m_StatusIsError = false;
		};

		static const Asset::RenderingSettings renderDefaults;
		static const Asset::PhysicsSettingsData physicsDefaults;
		static const Asset::StreamingSettings streamingDefaults;
		static const Asset::WindowSettings windowDefaults;
		static const Asset::PackagingSettings packagingDefaults;
		static const Asset::InputSettingsData inputDefaults;
		static const Asset::AudioSettingsData audioDefaults;
		static const Asset::NavigationSettingsData navigationDefaults;
		static const Asset::ScriptingSettingsData scriptingDefaults;
		static const Asset::LocalizationSettingsData localizationDefaults;

		// ---- Metadata -----------------------------------------------------------
		addText("project.id", "Metadata", SettingType::Text, SettingApply::Restart,
			"Project ID",
			"Project ID\nUnique reverse-domain identifier written to project.we.yaml (e.g. com.studio.mygame).\nMust not be empty.",
			[this] { return m_Manifest.Id; },
			[this, markChanged](const std::string& value, std::string* error)
			{
				const std::string trimmed = TrimCopy(value);
				if (trimmed.empty())
				{
					if (error) *error = Wui::Tr("settings.project.id.error", "Project ID must not be empty");
					return false;
				}
				m_Manifest.Id = trimmed;
				markChanged();
				return true;
			},
			[] { return true; },
			FlagFn {});

		addText("project.version", "Metadata", SettingType::Text, SettingApply::Restart,
			"Project Version",
			"Project version\nSemantic version string stored in project.we.yaml (e.g. 1.0.0).\nMust not be empty.",
			[this] { return m_Manifest.Version; },
			[this, markChanged](const std::string& value, std::string* error)
			{
				const std::string trimmed = TrimCopy(value);
				if (trimmed.empty())
				{
					if (error) *error = Wui::Tr("settings.project.version.error", "Version must not be empty");
					return false;
				}
				m_Manifest.Version = trimmed;
				markChanged();
				return true;
			},
			[this] { return m_Manifest.Version == "1.0.0"; },
			[this, markChanged] { m_Manifest.Version = "1.0.0"; markChanged(); return true; });

		addText("project.display_name", "Metadata", SettingType::Text, SettingApply::Immediate,
			"Display Name",
			"Display name\nHuman-readable project name used as fallback for runtime window title and launcher.\nDefault: empty (falls back to Project ID).",
			[this] { return m_Manifest.DisplayName; },
			[this, markChanged](const std::string& value, std::string*)
			{
				m_Manifest.DisplayName = TrimCopy(value);
				markChanged();
				return true;
			},
			[this] { return m_Manifest.DisplayName.empty(); },
			[this, markChanged] { m_Manifest.DisplayName.clear(); markChanged(); return true; });

		// ---- Startup ------------------------------------------------------------
		addEnum("project.renderer", "Startup", SettingApply::Restart, "Renderer",
			"Renderer backend\nRuntime RHI backend used at startup (OpenGL / Vulkan).\nHot-switching can leak GPU resources, so a restart is required.",
			{ SettingOption { "opengl", "OpenGL" }, SettingOption { "vulkan", "Vulkan" } },
			[this] { return m_Manifest.Renderer; },
			[this, markChanged](const std::string& value, std::string*)
			{
				if (value != "opengl" && value != "vulkan")
					return false;
				m_Manifest.Renderer = value;
				if (m_Host)
				{
					std::string ignored;
					m_Host->SaveProjectStartupSettings(m_Manifest.Renderer, m_Manifest.StartScene,
						m_Manifest.ContentRoot.generic_string(), &ignored);
				}
				markChanged();
				return true;
			},
			[this] { return m_Manifest.Renderer == "opengl"; },
			FlagFn {});

		std::vector<SettingOption> sceneOptions;
		for (const std::string& scene : m_SceneOptions)
			sceneOptions.push_back(SettingOption { scene, scene });
		if (!m_Manifest.StartScene.empty() &&
			std::none_of(sceneOptions.begin(), sceneOptions.end(), [this](const SettingOption& opt)
				{ return opt.Value == m_Manifest.StartScene; }))
		{
			sceneOptions.push_back(SettingOption { m_Manifest.StartScene, m_Manifest.StartScene });
		}
		{
			SettingDescriptor startScene = describe("project.start_scene", "Startup", SettingType::Enum,
				SettingApply::NextPlay, "Start Scene",
				"Start scene\nDefault .wlevel loaded when launching Runtime or packaged builds (relative to content root).\nTakes effect on the next Runtime launch.");
			startScene.Searchable = true;
			startScene.Options = std::move(sceneOptions);
			startScene.Read = [this] { return m_Manifest.StartScene; };
			startScene.Write = [this, markChanged](const std::string& value, std::string* error)
			{
				std::string normalized;
				if (!ValidateRelativePath(value, &normalized, error))
				{
					if (error) *error = Wui::Tr("settings.project.start_scene.error", "Start scene must be a valid relative path");
					return false;
				}
				m_Manifest.StartScene = normalized;
				if (m_Host)
				{
					std::string ignored;
					m_Host->SaveProjectStartupSettings(m_Manifest.Renderer, m_Manifest.StartScene,
						m_Manifest.ContentRoot.generic_string(), &ignored);
				}
				markChanged();
				return true;
			};
			startScene.IsDefault = [this] { return m_Manifest.StartScene.empty(); };
			registry.Register(std::move(startScene));
		}
		RegisterUiEntry(false);

		addText("project.content_root", "Startup", SettingType::Path, SettingApply::Restart,
			"Content Root",
			"Content Root\nDirectory containing project assets (relative to project.we.yaml).\nMount points are created at startup; a restart is required after changes.",
			[this] { return m_Manifest.ContentRoot.generic_string(); },
			[this, markChanged](const std::string& value, std::string* error)
			{
				std::string normalized;
				if (!ValidateRelativePath(value, &normalized, error))
				{
					if (error) *error = Wui::Tr("settings.project.content_root.error", "Content root must be a valid relative path");
					return false;
				}
				m_Manifest.ContentRoot = normalized;
				if (m_Host)
				{
					std::string ignored;
					m_Host->SaveProjectStartupSettings(m_Manifest.Renderer, m_Manifest.StartScene,
						normalized, &ignored);
				}
				markChanged();
				return true;
			},
			[this] { return m_Manifest.ContentRoot == "assets"; },
			[this, markChanged]
			{
				m_Manifest.ContentRoot = "assets";
				if (m_Host)
				{
					std::string ignored;
					m_Host->SaveProjectStartupSettings(m_Manifest.Renderer, m_Manifest.StartScene, "assets", &ignored);
				}
				markChanged();
				return true;
			});

		addText("project.packages", "Startup", SettingType::Text, SettingApply::Restart,
			"Distribution Packages",
			"Distribution packages\nComma-separated relative .wpak archive paths (e.g. packages/Base.wpak).\nEmpty = Runtime loads only the loose content root.",
			[this] { return JoinCsv(m_Manifest.Packages); },
			[this, markChanged](const std::string& value, std::string* error)
			{
				std::vector<std::string> parsed;
				if (!SplitCsv(value, &parsed, true, error))
				{
					if (error) *error = Wui::Tr("settings.project.packages.error", "Package paths must be valid relative paths");
					return false;
				}
				m_Manifest.Packages = std::move(parsed);
				markChanged();
				return true;
			},
			[this] { return m_Manifest.Packages.empty(); },
			[this, markChanged] { m_Manifest.Packages.clear(); markChanged(); return true; });

		// ---- Window -------------------------------------------------------------
		addText("window.title", "Window", SettingType::Text, SettingApply::Restart,
			"Runtime Window Title",
			"Runtime window title\nWindow title applied by Runtime on startup.\nEmpty = falls back to Display Name or Project ID.",
			[this] { return m_Manifest.Window.Title; },
			[this, markChanged](const std::string& value, std::string*)
			{
				m_Manifest.Window.Title = TrimCopy(value);
				markChanged();
				return true;
			},
			[this] { return m_Manifest.Window.Title.empty(); },
			[this, markChanged] { m_Manifest.Window.Title.clear(); markChanged(); return true; });

		addNumber("window.width", "Window", SettingType::Int, SettingApply::Restart,
			"Default Window Width",
			"Default window width\nInitial Runtime window width in pixels (320-7680; overridden by WLD_WINDOW_SIZE).\nDefault: 1280 px.",
			"px", 320.0, 7680.0, 1.0,
			[this] { return std::to_string(m_Manifest.Window.Width); },
			[this, markChanged](const std::string& value, std::string* error)
			{
				const long long parsed = std::atoll(value.c_str());
				if (parsed < 320 || parsed > 7680)
				{
					if (error) *error = Wui::Tr("settings.window.width.error", "Window width must be in [320, 7680] px");
					return false;
				}
				m_Manifest.Window.Width = static_cast<uint32_t>(parsed);
				markChanged();
				return true;
			},
			[this] { return m_Manifest.Window.Width == windowDefaults.Width; },
			[this, markChanged] { m_Manifest.Window.Width = windowDefaults.Width; markChanged(); return true; });

		addNumber("window.height", "Window", SettingType::Int, SettingApply::Restart,
			"Default Window Height",
			"Default window height\nInitial Runtime window height in pixels (240-4320; overridden by WLD_WINDOW_SIZE).\nDefault: 720 px.",
			"px", 240.0, 4320.0, 1.0,
			[this] { return std::to_string(m_Manifest.Window.Height); },
			[this, markChanged](const std::string& value, std::string* error)
			{
				const long long parsed = std::atoll(value.c_str());
				if (parsed < 240 || parsed > 4320)
				{
					if (error) *error = Wui::Tr("settings.window.height.error", "Window height must be in [240, 4320] px");
					return false;
				}
				m_Manifest.Window.Height = static_cast<uint32_t>(parsed);
				markChanged();
				return true;
			},
			[this] { return m_Manifest.Window.Height == windowDefaults.Height; },
			[this, markChanged] { m_Manifest.Window.Height = windowDefaults.Height; markChanged(); return true; });

		addBool("window.fullscreen", "Window", SettingApply::Restart,
			"Start Fullscreen",
			"Start fullscreen\nLaunch Runtime directly in fullscreen mode on the primary monitor (ignored in headless mode).\nDefault: off.",
			[this] { return BoolText(m_Manifest.Window.Fullscreen); },
			[this, markChanged](const std::string& value, std::string*)
			{
				m_Manifest.Window.Fullscreen = (value == "true");
				markChanged();
				return true;
			},
			[this] { return m_Manifest.Window.Fullscreen == windowDefaults.Fullscreen; },
			[this, markChanged] { m_Manifest.Window.Fullscreen = windowDefaults.Fullscreen; markChanged(); return true; });

		addBool("window.resizable", "Window", SettingApply::Restart,
			"Window Resizable",
			"Window resizable\nAllow the user to resize the Runtime window border.\nDefault: on.",
			[this] { return BoolText(m_Manifest.Window.Resizable); },
			[this, markChanged](const std::string& value, std::string*)
			{
				m_Manifest.Window.Resizable = (value == "true");
				markChanged();
				return true;
			},
			[this] { return m_Manifest.Window.Resizable == windowDefaults.Resizable; },
			[this, markChanged] { m_Manifest.Window.Resizable = windowDefaults.Resizable; markChanged(); return true; });

		// ---- Packaging ----------------------------------------------------------
		addEnum("packaging.default_profile", "Packaging", SettingApply::Immediate,
			"Default Package Profile",
			"Default package profile\nDefault build profile used by ProjectPackager when no profile override is supplied (debug / shipping).\nDefault: debug.",
			{ SettingOption { "debug", "Debug" }, SettingOption { "shipping", "Shipping" } },
			[this] { return m_Manifest.Packaging.DefaultProfile; },
			[this, markChanged](const std::string& value, std::string*)
			{
				if (value != "debug" && value != "shipping")
					return false;
				m_Manifest.Packaging.DefaultProfile = value;
				markChanged();
				return true;
			},
			[this] { return m_Manifest.Packaging.DefaultProfile == packagingDefaults.DefaultProfile; },
			[this, markChanged] { m_Manifest.Packaging.DefaultProfile = packagingDefaults.DefaultProfile; markChanged(); return true; });

		addBool("packaging.strip_source_textures", "Packaging", SettingApply::Immediate,
			"Strip Source Textures",
			"Strip source textures\nRemove raw source PNG/JPG files from cooked packages after baking .wtexc artifacts.\nDefault: off.",
			[this] { return BoolText(m_Manifest.Packaging.StripSourceTextures); },
			[this, markChanged](const std::string& value, std::string*)
			{
				m_Manifest.Packaging.StripSourceTextures = (value == "true");
				markChanged();
				return true;
			},
			[this] { return m_Manifest.Packaging.StripSourceTextures == packagingDefaults.StripSourceTextures; },
			[this, markChanged] { m_Manifest.Packaging.StripSourceTextures = packagingDefaults.StripSourceTextures; markChanged(); return true; });

		addText("packaging.output_dir", "Packaging", SettingType::Path, SettingApply::Immediate,
			"Package Output Directory",
			"Package output directory\nDefault relative output directory used by ProjectPackager when no explicit output directory is provided.\nDefault: build/package.",
			[this] { return m_Manifest.Packaging.OutputDir; },
			[this, markChanged](const std::string& value, std::string* error)
			{
				std::string normalized;
				if (!ValidateRelativePath(value, &normalized, error))
				{
					if (error) *error = Wui::Tr("settings.packaging.output_dir.error", "Output directory must be a valid relative path");
					return false;
				}
				m_Manifest.Packaging.OutputDir = normalized;
				markChanged();
				return true;
			},
			[this] { return m_Manifest.Packaging.OutputDir == packagingDefaults.OutputDir; },
			[this, markChanged] { m_Manifest.Packaging.OutputDir = packagingDefaults.OutputDir; markChanged(); return true; });

		// ---- Plugins ------------------------------------------------------------
		addText("plugins.enabled", "Plugins", SettingType::Text, SettingApply::Restart,
			"Enabled Engine Plugins",
			"Enabled engine plugins\nComma-separated Engine-scope plugin IDs to allow-load and package (empty = load all discovered Engine plugins).\nProject plugins always load with the project.",
			[this] { return JoinCsv(m_Manifest.Plugins.Enabled); },
			[this, markChanged](const std::string& value, std::string* error)
			{
				std::vector<std::string> parsed;
				if (!SplitCsv(value, &parsed, false, error))
					return false;
				m_Manifest.Plugins.Enabled = std::move(parsed);
				markChanged();
				return true;
			},
			[this] { return m_Manifest.Plugins.Enabled.empty(); },
			[this, markChanged] { m_Manifest.Plugins.Enabled.clear(); markChanged(); return true; });

		addText("plugins.tolerate_missing", "Plugins", SettingType::Text, SettingApply::Restart,
			"Tolerate Missing Plugins",
			"Tolerate missing plugins\nComma-separated plugin IDs that warn instead of failing startup/cook when absent.",
			[this] { return JoinCsv(m_Manifest.Plugins.TolerateMissing); },
			[this, markChanged](const std::string& value, std::string* error)
			{
				std::vector<std::string> parsed;
				if (!SplitCsv(value, &parsed, false, error))
					return false;
				m_Manifest.Plugins.TolerateMissing = std::move(parsed);
				markChanged();
				return true;
			},
			[this] { return m_Manifest.Plugins.TolerateMissing.empty(); },
			[this, markChanged] { m_Manifest.Plugins.TolerateMissing.clear(); markChanged(); return true; });

		addText("plugins.shipped", "Plugins", SettingType::Text, SettingApply::Immediate,
			"Shipped Plugins",
			"Shipped plugins\nComma-separated plugin IDs recorded for release Runtime loading (also updated automatically by Cook).",
			[this] { return JoinCsv(m_Manifest.Plugins.Shipped); },
			[this, markChanged](const std::string& value, std::string* error)
			{
				std::vector<std::string> parsed;
				if (!SplitCsv(value, &parsed, false, error))
					return false;
				m_Manifest.Plugins.Shipped = std::move(parsed);
				markChanged();
				return true;
			},
			[this] { return m_Manifest.Plugins.Shipped.empty(); },
			[this, markChanged] { m_Manifest.Plugins.Shipped.clear(); markChanged(); return true; });

		// ---- Rendering ----------------------------------------------------------
		auto writeRender = [this, markChanged](const auto& mutator)
		{
			Asset::RenderingSettings next = RenderSettings::Get();
			mutator(next);
			if (next.MaxDirectionalLights + next.MaxPointLights > Renderer3D::MaxLights)
				next.MaxPointLights = Renderer3D::MaxLights - next.MaxDirectionalLights;
			RenderSettings::Set(next);
			m_Manifest.Rendering = RenderSettings::Get();
			m_LastRenderGen = RenderSettings::Generation();
			Renderer::SetVsync(m_Manifest.Rendering.Vsync);
			markChanged();
			return true;
		};

		addBool("culling", "Rendering", SettingApply::Immediate, "Frustum Culling",
			"Frustum culling\nObjects outside the camera view are not submitted for drawing.\nDefault: on. Takes effect immediately.",
			[] { return BoolText(RenderSettings::Get().Culling); },
			[writeRender](const std::string& value, std::string*) { return writeRender([&](Asset::RenderingSettings& s) { s.Culling = (value == "true"); }); },
			[] { return RenderSettings::Get().Culling == renderDefaults.Culling; },
			[writeRender] { return writeRender([](Asset::RenderingSettings& s) { s.Culling = renderDefaults.Culling; }); });

		addBool("shadows", "Rendering", SettingApply::Immediate, "Directional Shadows",
			"Directional shadows\nThe primary directional light renders a shadow map.\nDefault: on. Takes effect immediately.",
			[] { return BoolText(RenderSettings::Get().Shadows); },
			[writeRender](const std::string& value, std::string*) { return writeRender([&](Asset::RenderingSettings& s) { s.Shadows = (value == "true"); }); },
			[] { return RenderSettings::Get().Shadows == renderDefaults.Shadows; },
			[writeRender] { return writeRender([](Asset::RenderingSettings& s) { s.Shadows = renderDefaults.Shadows; }); });

		addBool("vsync", "Rendering", SettingApply::Immediate, "Vertical Sync",
			"V-Sync\nWait for display refresh before presenting (prevents tearing; caps FPS to refresh rate).\nDefault: on. Takes effect immediately.",
			[] { return BoolText(RenderSettings::Get().Vsync); },
			[writeRender](const std::string& value, std::string*) { return writeRender([&](Asset::RenderingSettings& s) { s.Vsync = (value == "true"); }); },
			[] { return RenderSettings::Get().Vsync == renderDefaults.Vsync; },
			[writeRender] { return writeRender([](Asset::RenderingSettings& s) { s.Vsync = renderDefaults.Vsync; }); });

		auto addPresentWait = [&](const char* id, const char* label, const char* description,
			uint8_t Asset::RenderingSettings::* field)
		{
			addNumber(id, "Rendering", SettingType::Int, SettingApply::Restart, label, description,
				"ms", 0.0, double(Asset::RenderingSettings::MaxPresentWaitMs), 1.0,
				[field] { return std::to_string(RenderSettings::Get().*field); },
				[writeRender, field](const std::string& value, std::string* error)
				{
					unsigned ms = 0;
					const char* end = value.data() + value.size();
					const auto parsed = std::from_chars(value.data(), end, ms);
					if (parsed.ec != std::errc{} || parsed.ptr != end || ms > Asset::RenderingSettings::MaxPresentWaitMs)
					{
						if (error) *error = "Expected an integer between 0 and 8 milliseconds";
						return false;
					}
					return writeRender([field, ms](Asset::RenderingSettings& s) { s.*field = static_cast<uint8_t>(ms); });
				},
				[field] { return RenderSettings::Get().*field == renderDefaults.*field; },
				[writeRender, field] {
					return writeRender([field](Asset::RenderingSettings& s) { s.*field = renderDefaults.*field; });
				});
		};
		addPresentWait("opengl_present_wait_ms", "OpenGL present wait",
			"Maximum wait for the current frame before swapping in the OpenGL runtime. Can reduce presentation spikes at the cost of peak throughput. Default 0 disables it.",
			&Asset::RenderingSettings::OpenGLPresentWaitMs);
		addPresentWait("vulkan_present_wait_ms", "Vulkan frame wait",
			"Maximum wait on the Vulkan runtime frame fence after presentation. Limits queue growth at the cost of peak throughput. Default 0 disables it.",
			&Asset::RenderingSettings::VulkanPresentWaitMs);

		addEnum("shadow_map", "Rendering", SettingApply::Restart, "Shadow Map Size",
			"Shadow map size\nDirectional shadow map resolution (512-4096, power of two).\nTakes effect on the next launch.",
			{ SettingOption { "512", "512" }, SettingOption { "1024", "1024" },
				SettingOption { "2048", "2048" }, SettingOption { "4096", "4096" } },
			[] { return std::to_string(RenderSettings::Get().ShadowMapSize); },
			[writeRender](const std::string& value, std::string*)
			{
				const uint32_t sz = static_cast<uint32_t>(std::atoi(value.c_str()));
				if (sz != 512 && sz != 1024 && sz != 2048 && sz != 4096)
					return false;
				return writeRender([sz](Asset::RenderingSettings& s) { s.ShadowMapSize = sz; });
			},
			[] { return RenderSettings::Get().ShadowMapSize == renderDefaults.ShadowMapSize; },
			[writeRender] { return writeRender([](Asset::RenderingSettings& s) { s.ShadowMapSize = renderDefaults.ShadowMapSize; }); });

		addNumber("max_directional", "Rendering", SettingType::Int, SettingApply::Immediate, "Max Directional Lights",
			"Directional light limit\nHow many directional lights are packed per frame (1-2, sharing an 8-light budget with point lights).\nTakes effect immediately.",
			"", 1.0, static_cast<double>(Renderer3D::MaxDirectionalLightCapacity), 1.0,
			[] { return std::to_string(RenderSettings::Get().MaxDirectionalLights); },
			[writeRender](const std::string& value, std::string*)
			{
				const uint32_t count = static_cast<uint32_t>(std::clamp(std::atoi(value.c_str()), 1, 2));
				return writeRender([count](Asset::RenderingSettings& s) { s.MaxDirectionalLights = count; });
			},
			[] { return RenderSettings::Get().MaxDirectionalLights == renderDefaults.MaxDirectionalLights; },
			[writeRender] { return writeRender([](Asset::RenderingSettings& s) { s.MaxDirectionalLights = renderDefaults.MaxDirectionalLights; }); });

		addNumber("max_point", "Rendering", SettingType::Int, SettingApply::Immediate, "Max Point Lights",
			"Point light limit\nHow many point lights are packed per frame (0-7, sharing an 8-light budget with directional lights).\nTakes effect immediately.",
			"", 0.0, static_cast<double>(Renderer3D::MaxPointLightCapacity), 1.0,
			[] { return std::to_string(RenderSettings::Get().MaxPointLights); },
			[writeRender](const std::string& value, std::string*)
			{
				const uint32_t count = static_cast<uint32_t>(std::clamp(std::atoi(value.c_str()), 0, 7));
				return writeRender([count](Asset::RenderingSettings& s) { s.MaxPointLights = count; });
			},
			[] { return RenderSettings::Get().MaxPointLights == renderDefaults.MaxPointLights; },
			[writeRender] { return writeRender([](Asset::RenderingSettings& s) { s.MaxPointLights = renderDefaults.MaxPointLights; }); });

		addNumber("anisotropy", "Rendering", SettingType::Int, SettingApply::Immediate, "Texture Anisotropy",
			"Texture anisotropy\nMaximum anisotropy for scene textures (1-16, clamped to the device limit; 1 = off).\nTakes effect immediately.",
			"", 1.0, 16.0, 1.0,
			[] { return std::to_string(RenderSettings::Get().Anisotropy); },
			[writeRender](const std::string& value, std::string*)
			{
				const uint32_t aniso = static_cast<uint32_t>(std::clamp(std::atoi(value.c_str()), 1, 16));
				return writeRender([aniso](Asset::RenderingSettings& s) { s.Anisotropy = aniso; });
			},
			[] { return RenderSettings::Get().Anisotropy == renderDefaults.Anisotropy; },
			[writeRender] { return writeRender([](Asset::RenderingSettings& s) { s.Anisotropy = renderDefaults.Anisotropy; }); });

		addNumber("render_scale", "Rendering", SettingType::Float, SettingApply::Immediate, "Render Scale",
			"Render resolution scale\nScales the scene render target only (0.25-2.0) while keeping UI and window crisp.\nDefault: 1.0. Takes effect immediately.",
			"x", 0.25, 2.0, 0.05,
			[] { return FormatFloat(RenderSettings::Get().RenderScale); },
			[writeRender](const std::string& value, std::string*)
			{
				const float parsed = std::strtof(value.c_str(), nullptr);
				if (!std::isfinite(parsed))
					return false;
				const float clamped = std::clamp(parsed, Asset::RenderingSettings::MinRenderScale, Asset::RenderingSettings::MaxRenderScale);
				return writeRender([clamped](Asset::RenderingSettings& s) { s.RenderScale = clamped; });
			},
			[] { return std::fabs(RenderSettings::Get().RenderScale - renderDefaults.RenderScale) < 1e-4f; },
			[writeRender] { return writeRender([](Asset::RenderingSettings& s) { s.RenderScale = renderDefaults.RenderScale; }); });

		addEnum("msaa", "Rendering", SettingApply::Restart, "MSAA (restart)",
			"MSAA\nSample count for the scene pass (1/2/4/8). Pipelines and preview targets are created at startup; a restart is required.",
			{ SettingOption { "1", "1" }, SettingOption { "2", "2" },
				SettingOption { "4", "4" }, SettingOption { "8", "8" } },
			[] { return std::to_string(RenderSettings::Get().Msaa); },
			[writeRender](const std::string& value, std::string*)
			{
				const uint32_t msaa = static_cast<uint32_t>(std::atoi(value.c_str()));
				if (!Asset::RenderingSettings::IsValidMsaa(msaa))
					return false;
				return writeRender([msaa](Asset::RenderingSettings& s) { s.Msaa = msaa; });
			},
			[] { return RenderSettings::Get().Msaa == renderDefaults.Msaa; },
			[writeRender] { return writeRender([](Asset::RenderingSettings& s) { s.Msaa = renderDefaults.Msaa; }); });

		addBool("instancing", "Rendering", SettingApply::Immediate, "GPU Instancing",
			"GPU Instancing\nBatch identical meshes and materials into instanced draw calls.\nDefault: on. Takes effect immediately.",
			[] { return BoolText(RenderSettings::Get().Instancing); },
			[writeRender](const std::string& value, std::string*) { return writeRender([&](Asset::RenderingSettings& s) { s.Instancing = (value == "true"); }); },
			[] { return RenderSettings::Get().Instancing == renderDefaults.Instancing; },
			[writeRender] { return writeRender([](Asset::RenderingSettings& s) { s.Instancing = renderDefaults.Instancing; }); });

		addBool("gpu_timing", "Rendering", SettingApply::Immediate, "GPU Timing",
			"GPU Timing\nMeasure scene pass GPU duration with timestamp queries (shown in Stats panel and gpuMs).\nDefault: off. Takes effect immediately.",
			[] { return BoolText(RenderSettings::Get().GpuTiming); },
			[writeRender](const std::string& value, std::string*) { return writeRender([&](Asset::RenderingSettings& s) { s.GpuTiming = (value == "true"); }); },
			[] { return RenderSettings::Get().GpuTiming == renderDefaults.GpuTiming; },
			[writeRender] { return writeRender([](Asset::RenderingSettings& s) { s.GpuTiming = renderDefaults.GpuTiming; }); });

		// ---- Physics ------------------------------------------------------------
		auto writePhysics = [this, markChanged](const auto& mutator)
		{
			Asset::PhysicsSettingsData next = PhysicsSettings::Get();
			mutator(next);
			PhysicsSettings::Set(next);
			m_Manifest.Physics = PhysicsSettings::Get();
			m_LastPhysicsGen = PhysicsSettings::Generation();
			markChanged();
			return true;
		};

		addNumber("physics.fixed_step", "Physics", SettingType::Int, SettingApply::NextPlay, "Fixed Timestep",
			"Fixed timestep\nPhysics simulation step frequency in Hz (1-240). Takes effect on the next Play / Runtime launch.\nDefault: 60 Hz.",
			"Hz", 1.0, 240.0, 1.0,
			[] { return std::to_string(PhysicsSettings::Get().FixedStepHz); },
			[writePhysics](const std::string& value, std::string*)
			{
				const uint32_t hz = static_cast<uint32_t>(std::clamp(std::atoi(value.c_str()), 1, 240));
				return writePhysics([hz](Asset::PhysicsSettingsData& p) { p.FixedStepHz = hz; });
			},
			[] { return PhysicsSettings::Get().FixedStepHz == physicsDefaults.FixedStepHz; },
			[writePhysics] { return writePhysics([](Asset::PhysicsSettingsData& p) { p.FixedStepHz = physicsDefaults.FixedStepHz; }); });

		addNumber("physics.gravity", "Physics", SettingType::Float, SettingApply::NextPlay, "Gravity",
			"Gravity\nWorld Y-axis gravitational acceleration (m/s^2). Takes effect on the next Play / Runtime launch.\nDefault: -9.81 m/s^2.",
			"m/s^2", -50.0, 50.0, 0.1,
			[] { return FormatFloat(PhysicsSettings::Get().Gravity); },
			[writePhysics](const std::string& value, std::string*)
			{
				const float g = std::strtof(value.c_str(), nullptr);
				if (!std::isfinite(g))
					return false;
				return writePhysics([g](Asset::PhysicsSettingsData& p) { p.Gravity = g; });
			},
			[] { return std::fabs(PhysicsSettings::Get().Gravity - physicsDefaults.Gravity) < 1e-4f; },
			[writePhysics] { return writePhysics([](Asset::PhysicsSettingsData& p) { p.Gravity = physicsDefaults.Gravity; }); });

		addBool("physics.multithreaded", "Physics", SettingApply::Immediate, "Multithreaded Physics",
			"Multithreaded Physics\nDispatch Jolt broadphase, narrowphase, and constraint solver jobs across engine worker threads.\nDefault: off (project.we.yaml). Takes effect on the next physics step.",
			[] { return BoolText(PhysicsSettings::Get().Multithreaded); },
			[writePhysics](const std::string& value, std::string*) { return writePhysics([&](Asset::PhysicsSettingsData& p) { p.Multithreaded = (value == "true"); }); },
			[] { return PhysicsSettings::Get().Multithreaded == physicsDefaults.Multithreaded; },
			[writePhysics] { return writePhysics([](Asset::PhysicsSettingsData& p) { p.Multithreaded = physicsDefaults.Multithreaded; }); });

		addEnum("physics.cloth_quality", "Physics", SettingApply::Immediate, "Cloth quality",
			"Cloth quality\nAdaptive targets 6 ms for scene cloth and prioritizes interaction. Full quality keeps the configured detail and solver settings even under load. Custom budget uses the target below.\nDefault: Adaptive. Applies on the next cloth step without resetting cuts or grabs.",
			{ { "adaptive", "Adaptive" }, { "full", "Full quality" }, { "budget", "Custom budget" } },
			[] { return ClothQualityName(PhysicsSettings::Get().Cloth.Mode); },
			[writePhysics](const std::string& value, std::string*)
			{
				for (const auto mode : { ClothQualityMode::Adaptive, ClothQualityMode::Full, ClothQualityMode::Budget })
					if (value == ClothQualityName(mode))
						return writePhysics([mode](Asset::PhysicsSettingsData& p) { p.Cloth.Mode = mode; });
				return false;
			},
			[] { return PhysicsSettings::Get().Cloth.Mode == physicsDefaults.Cloth.Mode; },
			[writePhysics] { return writePhysics([](Asset::PhysicsSettingsData& p) { p.Cloth.Mode = physicsDefaults.Cloth.Mode; }); });

		auto budget = describe("physics.cloth_budget_ms", "Physics", SettingType::Float, SettingApply::Immediate,
			"Cloth target budget", "Cloth target budget\nTarget time for all cloth in the scene. Stability and interaction can require extra time.\nDefault: 6 ms (0.5–16 ms). Applies on the next cloth step.");
		budget.Unit = "ms";
		budget.Min = 0.5;
		budget.Max = 16.0;
		budget.Step = 0.1;
		budget.Read = [] { return FormatFloat(PhysicsSettings::Get().Cloth.BudgetMs); };
		budget.Write = [writePhysics](const std::string& value, std::string* error)
		{
			char* end = nullptr;
			const float ms = std::strtof(value.c_str(), &end);
			if (end != value.c_str() + value.size() || !std::isfinite(ms) || ms < .5f || ms > 16.f)
			{
				if (error) *error = Wui::Tr("settings.physics.cloth_budget_ms.error", "Enter a value from 0.5 to 16 ms.");
				return false;
			}
			return writePhysics([ms](Asset::PhysicsSettingsData& p) { p.Cloth.BudgetMs = ms; });
		};
		budget.IsEnabled = [] { return PhysicsSettings::Get().Cloth.Mode == ClothQualityMode::Budget; };
		budget.DisabledReason = "Choose Custom budget to edit this saved value. Adaptive uses 6 ms and Full quality has no budget.";
		budget.IsDefault = [] { return std::fabs(PhysicsSettings::Get().Cloth.BudgetMs - physicsDefaults.Cloth.BudgetMs) < 1e-4f; };
		budget.Reset = [writePhysics] { return writePhysics([](Asset::PhysicsSettingsData& p) { p.Cloth.BudgetMs = physicsDefaults.Cloth.BudgetMs; }); };
		registry.Register(std::move(budget));

		// ---- Streaming ----------------------------------------------------------
		auto writeStreaming = [this, markChanged](const auto& mutator, std::string* error = nullptr)
		{
			Asset::StreamingSettings next = StreamingSettings::Get();
			if (!mutator(next, error))
				return false;
			StreamingSettings::Set(next);
			m_Manifest.Streaming = StreamingSettings::Get();
			m_LastStreamingGen = StreamingSettings::Generation();
			markChanged();
			return true;
		};

		addEnum("streaming.cell_size", "Streaming", SettingApply::Immediate, "Default Cell Size",
			"Default chunk size\nDefault world-partition chunk edge length in meters.\nDense city/interior: 16m/32m; open world: 64m/128m; huge plains: 256m.",
			{ SettingOption { "16", "16 m" }, SettingOption { "32", "32 m" },
				SettingOption { "64", "64 m" }, SettingOption { "128", "128 m" },
				SettingOption { "256", "256 m" } },
			[] { return std::to_string(StreamingSettings::Get().CellSize); },
			[writeStreaming](const std::string& value, std::string* error)
			{
				const uint32_t cell = static_cast<uint32_t>(std::atoi(value.c_str()));
				if (cell != 16 && cell != 32 && cell != 64 && cell != 128 && cell != 256)
					return false;
				return writeStreaming([cell](Asset::StreamingSettings& s, std::string*) { s.CellSize = cell; return true; }, error);
			},
			[] { return StreamingSettings::Get().CellSize == streamingDefaults.CellSize; },
			[writeStreaming] { return writeStreaming([](Asset::StreamingSettings& s, std::string*) { s.CellSize = streamingDefaults.CellSize; return true; }); });

		addEnum("streaming.plane", "Streaming", SettingApply::Immediate, "Grid Plane",
			"Partition plane\nReference plane for the world spatial grid (3D XZ / 2D XY / 2D ZY / 2.5D isometric / full 3D).\nDefault: HorizontalXZ.",
			{
				SettingOption { "HorizontalXZ", "3D XZ" },
				SettingOption { "VerticalXY", "2D XY" },
				SettingOption { "VerticalZY", "2D ZY" },
				SettingOption { "Isometric", "2.5D Isometric" },
				SettingOption { "Full3D", "Full 3D Volumetric" }
			},
			[] { return StreamingSettings::Get().Plane; },
			[writeStreaming](const std::string& value, std::string* error)
			{
				if (value != "HorizontalXZ" && value != "VerticalXY" && value != "VerticalZY" &&
					value != "Isometric" && value != "Full3D")
					return false;
				return writeStreaming([&](Asset::StreamingSettings& s, std::string*) { s.Plane = value; return true; }, error);
			},
			[] { return StreamingSettings::Get().Plane == streamingDefaults.Plane; },
			[writeStreaming] { return writeStreaming([](Asset::StreamingSettings& s, std::string*) { s.Plane = streamingDefaults.Plane; return true; }); });

		addNumber("streaming.view_distance", "Streaming", SettingType::Float, SettingApply::Immediate,
			"Loading Radius",
			"Loading radius\nDistance from the active view within which level streaming chunks load (32-4096 m).\nDefault: 256 m.",
			"m", 32.0, 4096.0, 16.0,
			[] { return FormatFloat(StreamingSettings::Get().ViewDistance); },
			[writeStreaming](const std::string& value, std::string* error)
			{
				const float parsed = std::strtof(value.c_str(), nullptr);
				if (!std::isfinite(parsed) || parsed < 32.0f || parsed > 4096.0f)
				{
					if (error) *error = Wui::Tr("settings.streaming.view_distance.error", "View distance must be in [32, 4096] m");
					return false;
				}
				return writeStreaming([parsed](Asset::StreamingSettings& s, std::string*)
				{
					s.ViewDistance = parsed;
					if (s.UnloadDistance <= s.ViewDistance)
						s.UnloadDistance = std::min(8192.0f, s.ViewDistance + 32.0f);
					return true;
				}, error);
			},
			[] { return std::fabs(StreamingSettings::Get().ViewDistance - streamingDefaults.ViewDistance) < 1e-4f; },
			[writeStreaming] { return writeStreaming([](Asset::StreamingSettings& s, std::string*)
			{
				s.ViewDistance = streamingDefaults.ViewDistance;
				if (s.UnloadDistance <= s.ViewDistance)
					s.UnloadDistance = streamingDefaults.UnloadDistance;
				return true;
			}); });

		addNumber("streaming.unload_distance", "Streaming", SettingType::Float, SettingApply::Immediate,
			"Unload Radius",
			"Unload radius\nDistance beyond which loaded chunks unload (must exceed Loading Radius; 64-8192 m).\nDefault: 320 m.",
			"m", 64.0, 8192.0, 16.0,
			[] { return FormatFloat(StreamingSettings::Get().UnloadDistance); },
			[writeStreaming](const std::string& value, std::string* error)
			{
				const float parsed = std::strtof(value.c_str(), nullptr);
				if (!std::isfinite(parsed) || parsed < 64.0f || parsed > 8192.0f)
				{
					if (error) *error = Wui::Tr("settings.streaming.unload_distance.error", "Unload distance must be in [64, 8192] m and > loading radius");
					return false;
				}
				return writeStreaming([parsed](Asset::StreamingSettings& s, std::string* err)
				{
					if (parsed <= s.ViewDistance)
					{
						if (err) *err = Wui::Tr("settings.streaming.unload_distance.error", "Unload distance must be in [64, 8192] m and > loading radius");
						return false;
					}
					s.UnloadDistance = parsed;
					return true;
				}, error);
			},
			[] { return std::fabs(StreamingSettings::Get().UnloadDistance - streamingDefaults.UnloadDistance) < 1e-4f; },
			[writeStreaming] { return writeStreaming([](Asset::StreamingSettings& s, std::string*)
			{
				s.UnloadDistance = std::max(streamingDefaults.UnloadDistance, s.ViewDistance + 32.0f);
				return true;
			}); });

		addNumber("streaming.time_budget_ms", "Streaming", SettingType::Float, SettingApply::Immediate,
			"Frame Time Budget",
			"Frame time budget\nMain-thread per-frame budget for chunk loading and activation (0.25-50 ms).\nDefault: 2.0 ms.",
			"ms", 0.25, 50.0, 0.25,
			[] { return FormatFloat(StreamingSettings::Get().TimeBudgetMs); },
			[writeStreaming](const std::string& value, std::string* error)
			{
				const float parsed = std::strtof(value.c_str(), nullptr);
				if (!std::isfinite(parsed) || parsed < 0.25f || parsed > 50.0f)
				{
					if (error) *error = Wui::Tr("settings.streaming.time_budget_ms.error", "Time budget must be in [0.25, 50] ms");
					return false;
				}
				return writeStreaming([parsed](Asset::StreamingSettings& s, std::string*) { s.TimeBudgetMs = parsed; return true; }, error);
			},
			[] { return std::fabs(StreamingSettings::Get().TimeBudgetMs - streamingDefaults.TimeBudgetMs) < 1e-4f; },
			[writeStreaming] { return writeStreaming([](Asset::StreamingSettings& s, std::string*) { s.TimeBudgetMs = streamingDefaults.TimeBudgetMs; return true; }); });

		addBool("streaming.async_io", "Streaming", SettingApply::Immediate,
			"Asynchronous Chunk I/O",
			"Asynchronous chunk I/O\nRead level streaming chunk payloads on worker threads before instantiating.\nDefault: on.",
			[] { return BoolText(StreamingSettings::Get().AsyncIO); },
			[writeStreaming](const std::string& value, std::string* error)
			{
				return writeStreaming([&](Asset::StreamingSettings& s, std::string*) { s.AsyncIO = (value == "true"); return true; }, error);
			},
			[] { return StreamingSettings::Get().AsyncIO == streamingDefaults.AsyncIO; },
			[writeStreaming] { return writeStreaming([](Asset::StreamingSettings& s, std::string*) { s.AsyncIO = streamingDefaults.AsyncIO; return true; }); });

		addNumber("streaming.max_concurrent_loads", "Streaming", SettingType::Int, SettingApply::Immediate,
			"Max Concurrent Loads",
			"Max concurrent loads\nMaximum number of background chunk prefetch jobs in flight simultaneously (1-32).\nDefault: 4.",
			"", 1.0, 32.0, 1.0,
			[] { return std::to_string(StreamingSettings::Get().MaxConcurrentLoads); },
			[writeStreaming](const std::string& value, std::string* error)
			{
				const long long parsed = std::atoll(value.c_str());
				if (parsed < 1 || parsed > 32)
				{
					if (error) *error = Wui::Tr("settings.streaming.max_concurrent_loads.error", "Max concurrent loads must be in [1, 32]");
					return false;
				}
				return writeStreaming([parsed](Asset::StreamingSettings& s, std::string*) { s.MaxConcurrentLoads = static_cast<uint32_t>(parsed); return true; }, error);
			},
			[] { return StreamingSettings::Get().MaxConcurrentLoads == streamingDefaults.MaxConcurrentLoads; },
			[writeStreaming] { return writeStreaming([](Asset::StreamingSettings& s, std::string*) { s.MaxConcurrentLoads = streamingDefaults.MaxConcurrentLoads; return true; }); });

		// ---- Input --------------------------------------------------------------
		auto writeInput = [this, markChanged](const auto& mutator)
		{
			Asset::InputSettingsData next = InputSettings::Get();
			mutator(next);
			InputSettings::Set(next);
			m_Manifest.Input = InputSettings::Get();
			m_LastInputGen = InputSettings::Generation();
			markChanged();
			return true;
		};

		addText("input.map_path", "Input", SettingType::Path, SettingApply::Immediate,
			"Input Map Asset Path",
			"Input map asset path\nRelative path under content root for project actions/axes/contexts.\nDefault: input.weinput.",
			[] { return InputSettings::Get().MapPath; },
			[writeInput](const std::string& value, std::string* error)
			{
				std::string normalized;
				if (!ValidateRelativePath(value, &normalized, error))
				{
					if (error) *error = Wui::Tr("settings.input.map_path.error", "Input map path must be a valid relative path");
					return false;
				}
				return writeInput([&](Asset::InputSettingsData& s) { s.MapPath = normalized; });
			},
			[] { return InputSettings::Get().MapPath == inputDefaults.MapPath; },
			[writeInput] { return writeInput([](Asset::InputSettingsData& s) { s.MapPath = inputDefaults.MapPath; }); });

		addNumber("input.default_deadzone", "Input", SettingType::Float, SettingApply::Immediate,
			"Default Axis Deadzone",
			"Default axis deadzone\nFallback deadzone for gamepad axes without a custom deadzone (0.0-0.9).\nDefault: 0.15.",
			"", 0.0, 0.9, 0.01,
			[] { return FormatFloat(InputSettings::Get().DefaultDeadZone); },
			[writeInput](const std::string& value, std::string* error)
			{
				const float parsed = std::strtof(value.c_str(), nullptr);
				if (!std::isfinite(parsed) || parsed < 0.0f || parsed > 0.9f)
				{
					if (error) *error = Wui::Tr("settings.input.default_deadzone.error", "Deadzone must be in [0.0, 0.9]");
					return false;
				}
				return writeInput([parsed](Asset::InputSettingsData& s) { s.DefaultDeadZone = parsed; });
			},
			[] { return std::fabs(InputSettings::Get().DefaultDeadZone - inputDefaults.DefaultDeadZone) < 1e-4f; },
			[writeInput] { return writeInput([](Asset::InputSettingsData& s) { s.DefaultDeadZone = inputDefaults.DefaultDeadZone; }); });

		addNumber("input.mouse_sensitivity", "Input", SettingType::Float, SettingApply::Immediate,
			"Mouse Sensitivity",
			"Mouse sensitivity\nMultiplier applied to raw mouse delta sampled by InputSystem (0.05-10.0).\nDefault: 1.0.",
			"x", 0.05, 10.0, 0.05,
			[] { return FormatFloat(InputSettings::Get().MouseSensitivity); },
			[writeInput](const std::string& value, std::string* error)
			{
				const float parsed = std::strtof(value.c_str(), nullptr);
				if (!std::isfinite(parsed) || parsed < 0.05f || parsed > 10.0f)
				{
					if (error) *error = Wui::Tr("settings.input.mouse_sensitivity.error", "Mouse sensitivity must be in [0.05, 10.0]");
					return false;
				}
				return writeInput([parsed](Asset::InputSettingsData& s) { s.MouseSensitivity = parsed; });
			},
			[] { return std::fabs(InputSettings::Get().MouseSensitivity - inputDefaults.MouseSensitivity) < 1e-4f; },
			[writeInput] { return writeInput([](Asset::InputSettingsData& s) { s.MouseSensitivity = inputDefaults.MouseSensitivity; }); });

		addBool("input.invert_mouse_y", "Input", SettingApply::Immediate,
			"Invert Mouse Y",
			"Invert Mouse Y\nNegate vertical mouse delta before exposing Input.MouseDelta.\nDefault: off.",
			[] { return BoolText(InputSettings::Get().InvertMouseY); },
			[writeInput](const std::string& value, std::string*) { return writeInput([&](Asset::InputSettingsData& s) { s.InvertMouseY = (value == "true"); }); },
			[] { return InputSettings::Get().InvertMouseY == inputDefaults.InvertMouseY; },
			[writeInput] { return writeInput([](Asset::InputSettingsData& s) { s.InvertMouseY = inputDefaults.InvertMouseY; }); });

		addEnum("input.pairing_mode", "Input", SettingApply::Immediate,
			"Device Pairing Mode",
			"Device pairing mode\nHow input devices are assigned to player slots (auto_claim / explicit).\nDefault: auto_claim.",
			{ SettingOption { "auto_claim", "Auto Claim" }, SettingOption { "explicit", "Explicit" } },
			[] { return InputSettings::Get().PairingMode; },
			[writeInput](const std::string& value, std::string*)
			{
				if (value != "auto_claim" && value != "explicit")
					return false;
				return writeInput([&](Asset::InputSettingsData& s) { s.PairingMode = value; });
			},
			[] { return InputSettings::Get().PairingMode == inputDefaults.PairingMode; },
			[writeInput] { return writeInput([](Asset::InputSettingsData& s) { s.PairingMode = inputDefaults.PairingMode; }); });

		addBool("input.enable_gamepad", "Input", SettingApply::Immediate,
			"Enable Gamepad",
			"Enable gamepad\nPoll connected gamepads and expose controller actions/axes.\nDefault: on.",
			[] { return BoolText(InputSettings::Get().EnableGamepad); },
			[writeInput](const std::string& value, std::string*) { return writeInput([&](Asset::InputSettingsData& s) { s.EnableGamepad = (value == "true"); }); },
			[] { return InputSettings::Get().EnableGamepad == inputDefaults.EnableGamepad; },
			[writeInput] { return writeInput([](Asset::InputSettingsData& s) { s.EnableGamepad = inputDefaults.EnableGamepad; }); });

		// ---- Audio --------------------------------------------------------------
		auto writeAudio = [this, markChanged](const auto& mutator)
		{
			Asset::AudioSettingsData next = AudioSettings::Get();
			mutator(next);
			AudioSettings::Set(next);
			m_Manifest.Audio = AudioSettings::Get();
			m_LastAudioGen = AudioSettings::Generation();
			markChanged();
			return true;
		};

		struct AudioVolRow
		{
			const char* Id;
			const char* Label;
			const char* Tooltip;
			float Asset::AudioSettingsData::* Field;
		};
		static const AudioVolRow audioVolRows[] = {
			{ "audio.master_volume", "Master Volume",
				"Master volume\nLinear gain multiplier for the Master mixer bus (0.0-2.0).\nDefault: 1.0.",
				&Asset::AudioSettingsData::MasterVolume },
			{ "audio.music_volume", "Music Volume",
				"Music volume\nLinear gain multiplier for the Music mixer bus (0.0-2.0).\nDefault: 1.0.",
				&Asset::AudioSettingsData::MusicVolume },
			{ "audio.sfx_volume", "SFX Volume",
				"SFX volume\nLinear gain multiplier for the SFX mixer bus (0.0-2.0).\nDefault: 1.0.",
				&Asset::AudioSettingsData::SfxVolume },
			{ "audio.voice_volume", "Voice Volume",
				"Voice volume\nLinear gain multiplier for the Voice mixer bus (0.0-2.0).\nDefault: 1.0.",
				&Asset::AudioSettingsData::VoiceVolume },
			{ "audio.ui_volume", "UI Volume",
				"UI volume\nLinear gain multiplier for the UI mixer bus (0.0-2.0).\nDefault: 1.0.",
				&Asset::AudioSettingsData::UiVolume },
			{ "audio.ambience_volume", "Ambience Volume",
				"Ambience volume\nLinear gain multiplier for the Ambience mixer bus (0.0-2.0).\nDefault: 1.0.",
				&Asset::AudioSettingsData::AmbienceVolume },
		};
		for (const AudioVolRow& row : audioVolRows)
		{
			float Asset::AudioSettingsData::* field = row.Field;
			addNumber(row.Id, "Audio", SettingType::Float, SettingApply::Immediate,
				row.Label, row.Tooltip, "x", 0.0, 2.0, 0.05,
				[field] { return FormatFloat(AudioSettings::Get().*field); },
				[writeAudio, field](const std::string& value, std::string*)
				{
					const float parsed = std::strtof(value.c_str(), nullptr);
					if (!std::isfinite(parsed))
						return false;
					const float clamped = std::clamp(parsed, 0.0f, 2.0f);
					return writeAudio([field, clamped](Asset::AudioSettingsData& a) { a.*field = clamped; });
				},
				[field] { return std::fabs(AudioSettings::Get().*field - audioDefaults.*field) < 1e-4f; },
				[writeAudio, field] { return writeAudio([field](Asset::AudioSettingsData& a) { a.*field = audioDefaults.*field; }); });
		}

		addBool("audio.spatial_audio", "Audio", SettingApply::Immediate,
			"Spatial Audio",
			"Spatial audio\nEnable 3D/2D spatial panning, attenuation, and Doppler processing on voices.\nDefault: on.",
			[] { return BoolText(AudioSettings::Get().SpatialAudioEnabled); },
			[writeAudio](const std::string& value, std::string*) { return writeAudio([&](Asset::AudioSettingsData& a) { a.SpatialAudioEnabled = (value == "true"); }); },
			[] { return AudioSettings::Get().SpatialAudioEnabled == audioDefaults.SpatialAudioEnabled; },
			[writeAudio] { return writeAudio([](Asset::AudioSettingsData& a) { a.SpatialAudioEnabled = audioDefaults.SpatialAudioEnabled; }); });

		addBool("audio.multi_ray_occlusion", "Audio", SettingApply::Immediate,
			"Multi-Ray Occlusion",
			"Multi-ray occlusion\nUse multi-ray acoustic occlusion queries between listener and sound emitters.\nDefault: on.",
			[] { return BoolText(AudioSettings::Get().MultiRayOcclusion); },
			[writeAudio](const std::string& value, std::string*) { return writeAudio([&](Asset::AudioSettingsData& a) { a.MultiRayOcclusion = (value == "true"); }); },
			[] { return AudioSettings::Get().MultiRayOcclusion == audioDefaults.MultiRayOcclusion; },
			[writeAudio] { return writeAudio([](Asset::AudioSettingsData& a) { a.MultiRayOcclusion = audioDefaults.MultiRayOcclusion; }); });

		addNumber("audio.max_physical_voices", "Audio", SettingType::Int, SettingApply::Immediate,
			"Max Physical Voices",
			"Max physical voices\nMaximum simultaneously mixed physical voices before virtual voice demotion/stealing (8-64).\nDefault: 64.",
			"", 8.0, 64.0, 1.0,
			[] { return std::to_string(AudioSettings::Get().MaxPhysicalVoices); },
			[writeAudio](const std::string& value, std::string*)
			{
				const uint32_t voices = static_cast<uint32_t>(std::clamp(std::atoi(value.c_str()), 8, 64));
				return writeAudio([voices](Asset::AudioSettingsData& a) { a.MaxPhysicalVoices = voices; });
			},
			[] { return AudioSettings::Get().MaxPhysicalVoices == audioDefaults.MaxPhysicalVoices; },
			[writeAudio] { return writeAudio([](Asset::AudioSettingsData& a) { a.MaxPhysicalVoices = audioDefaults.MaxPhysicalVoices; }); });

		addNumber("audio.doppler_scale", "Audio", SettingType::Float, SettingApply::Immediate,
			"Doppler Scale",
			"Doppler scale\nPitch-shift multiplier for relative emitter/listener velocity (0.0-4.0; 0 = disabled).\nDefault: 1.0.",
			"x", 0.0, 4.0, 0.05,
			[] { return FormatFloat(AudioSettings::Get().DopplerScale); },
			[writeAudio](const std::string& value, std::string*)
			{
				const float parsed = std::strtof(value.c_str(), nullptr);
				if (!std::isfinite(parsed))
					return false;
				const float clamped = std::clamp(parsed, 0.0f, 4.0f);
				return writeAudio([clamped](Asset::AudioSettingsData& a) { a.DopplerScale = clamped; });
			},
			[] { return std::fabs(AudioSettings::Get().DopplerScale - audioDefaults.DopplerScale) < 1e-4f; },
			[writeAudio] { return writeAudio([](Asset::AudioSettingsData& a) { a.DopplerScale = audioDefaults.DopplerScale; }); });

		// ---- Navigation ---------------------------------------------------------
		auto writeNav = [this, markChanged](const auto& mutator)
		{
			Asset::NavigationSettingsData next = NavigationSettings::Get();
			mutator(next);
			NavigationSettings::Set(next);
			m_Manifest.Navigation = NavigationSettings::Get();
			m_LastNavigationGen = NavigationSettings::Generation();
			markChanged();
			return true;
		};

		addNumber("navigation.agent_radius", "Navigation", SettingType::Float, SettingApply::Immediate,
			"Default Agent Radius",
			"Default agent radius\nDefault NavMesh bake agent radius in meters (0.1-10.0).\nDefault: 0.5 m.",
			"m", 0.1, 10.0, 0.05,
			[] { return FormatFloat(NavigationSettings::Get().DefaultAgentRadius); },
			[writeNav](const std::string& value, std::string*)
			{
				const float parsed = std::strtof(value.c_str(), nullptr);
				if (!std::isfinite(parsed)) return false;
				return writeNav([parsed](Asset::NavigationSettingsData& n) { n.DefaultAgentRadius = std::clamp(parsed, 0.1f, 10.0f); });
			},
			[] { return std::fabs(NavigationSettings::Get().DefaultAgentRadius - navigationDefaults.DefaultAgentRadius) < 1e-4f; },
			[writeNav] { return writeNav([](Asset::NavigationSettingsData& n) { n.DefaultAgentRadius = navigationDefaults.DefaultAgentRadius; }); });

		addNumber("navigation.agent_height", "Navigation", SettingType::Float, SettingApply::Immediate,
			"Default Agent Height",
			"Default agent height\nDefault NavMesh bake agent clearance height in meters (0.2-20.0).\nDefault: 2.0 m.",
			"m", 0.2, 20.0, 0.1,
			[] { return FormatFloat(NavigationSettings::Get().DefaultAgentHeight); },
			[writeNav](const std::string& value, std::string*)
			{
				const float parsed = std::strtof(value.c_str(), nullptr);
				if (!std::isfinite(parsed)) return false;
				return writeNav([parsed](Asset::NavigationSettingsData& n) { n.DefaultAgentHeight = std::clamp(parsed, 0.2f, 20.0f); });
			},
			[] { return std::fabs(NavigationSettings::Get().DefaultAgentHeight - navigationDefaults.DefaultAgentHeight) < 1e-4f; },
			[writeNav] { return writeNav([](Asset::NavigationSettingsData& n) { n.DefaultAgentHeight = navigationDefaults.DefaultAgentHeight; }); });

		addNumber("navigation.max_slope_deg", "Navigation", SettingType::Float, SettingApply::Immediate,
			"Max Walkable Slope",
			"Max walkable slope\nMaximum terrain/surface incline angle considered walkable during NavMesh baking (5-85 deg).\nDefault: 45 deg.",
			"deg", 5.0, 85.0, 1.0,
			[] { return FormatFloat(NavigationSettings::Get().MaxClimbSlopeDeg); },
			[writeNav](const std::string& value, std::string*)
			{
				const float parsed = std::strtof(value.c_str(), nullptr);
				if (!std::isfinite(parsed)) return false;
				return writeNav([parsed](Asset::NavigationSettingsData& n) { n.MaxClimbSlopeDeg = std::clamp(parsed, 5.0f, 85.0f); });
			},
			[] { return std::fabs(NavigationSettings::Get().MaxClimbSlopeDeg - navigationDefaults.MaxClimbSlopeDeg) < 1e-4f; },
			[writeNav] { return writeNav([](Asset::NavigationSettingsData& n) { n.MaxClimbSlopeDeg = navigationDefaults.MaxClimbSlopeDeg; }); });

		addNumber("navigation.step_height", "Navigation", SettingType::Float, SettingApply::Immediate,
			"Step Height",
			"Step height\nMaximum vertical ledge step height agents can traverse in meters (0.05-5.0).\nDefault: 0.45 m.",
			"m", 0.05, 5.0, 0.05,
			[] { return FormatFloat(NavigationSettings::Get().StepHeight); },
			[writeNav](const std::string& value, std::string*)
			{
				const float parsed = std::strtof(value.c_str(), nullptr);
				if (!std::isfinite(parsed)) return false;
				return writeNav([parsed](Asset::NavigationSettingsData& n) { n.StepHeight = std::clamp(parsed, 0.05f, 5.0f); });
			},
			[] { return std::fabs(NavigationSettings::Get().StepHeight - navigationDefaults.StepHeight) < 1e-4f; },
			[writeNav] { return writeNav([](Asset::NavigationSettingsData& n) { n.StepHeight = navigationDefaults.StepHeight; }); });

		addNumber("navigation.voxel_size", "Navigation", SettingType::Float, SettingApply::Immediate,
			"Bake Voxel Size",
			"Bake voxel size\nSpatial cell resolution used when voxelizing scene geometry into NavMesh polygons (0.1-4.0 m).\nDefault: 1.0 m.",
			"m", 0.1, 4.0, 0.05,
			[] { return FormatFloat(NavigationSettings::Get().VoxelSize); },
			[writeNav](const std::string& value, std::string*)
			{
				const float parsed = std::strtof(value.c_str(), nullptr);
				if (!std::isfinite(parsed)) return false;
				return writeNav([parsed](Asset::NavigationSettingsData& n) { n.VoxelSize = std::clamp(parsed, 0.1f, 4.0f); });
			},
			[] { return std::fabs(NavigationSettings::Get().VoxelSize - navigationDefaults.VoxelSize) < 1e-4f; },
			[writeNav] { return writeNav([](Asset::NavigationSettingsData& n) { n.VoxelSize = navigationDefaults.VoxelSize; }); });

		addBool("navigation.auto_rebuild_on_load", "Navigation", SettingApply::NextPlay,
			"Auto Rebuild on Play",
			"Auto rebuild on Play\nAutomatically bake NavMesh on runtime start when no pre-baked .wnav asset is present.\nDefault: off.",
			[] { return BoolText(NavigationSettings::Get().AutoRebuildOnLoad); },
			[writeNav](const std::string& value, std::string*) { return writeNav([&](Asset::NavigationSettingsData& n) { n.AutoRebuildOnLoad = (value == "true"); }); },
			[] { return NavigationSettings::Get().AutoRebuildOnLoad == navigationDefaults.AutoRebuildOnLoad; },
			[writeNav] { return writeNav([](Asset::NavigationSettingsData& n) { n.AutoRebuildOnLoad = navigationDefaults.AutoRebuildOnLoad; }); });

		// ---- Scripting ----------------------------------------------------------
		auto writeScripting = [this, markChanged](const auto& mutator)
		{
			Asset::ScriptingSettingsData next = ScriptingSettings::Get();
			mutator(next);
			ScriptingSettings::Set(next);
			m_Manifest.Scripting = ScriptingSettings::Get();
			m_LastScriptingGen = ScriptingSettings::Generation();
			markChanged();
			return true;
		};

		addBool("scripting.hot_reload", "Scripting", SettingApply::Immediate,
			"Script Hot Reload",
			"Script hot reload\nAutomatically watch and reload modified Luau scripts while editing.\nDefault: on.",
			[] { return BoolText(ScriptingSettings::Get().HotReloadEnabled); },
			[writeScripting](const std::string& value, std::string*) { return writeScripting([&](Asset::ScriptingSettingsData& s) { s.HotReloadEnabled = (value == "true"); }); },
			[] { return ScriptingSettings::Get().HotReloadEnabled == scriptingDefaults.HotReloadEnabled; },
			[writeScripting] { return writeScripting([](Asset::ScriptingSettingsData& s) { s.HotReloadEnabled = scriptingDefaults.HotReloadEnabled; }); });

		addNumber("scripting.hot_reload_poll_ms", "Scripting", SettingType::Int, SettingApply::Immediate,
			"Hot Reload Poll Interval",
			"Hot reload poll interval\nDirectory polling cadence for script file changes in milliseconds (16-5000 ms).\nDefault: 50 ms.",
			"ms", 16.0, 5000.0, 10.0,
			[] { return std::to_string(ScriptingSettings::Get().HotReloadPollIntervalMs); },
			[writeScripting](const std::string& value, std::string*)
			{
				const uint32_t ms = static_cast<uint32_t>(std::clamp(std::atoi(value.c_str()), 16, 5000));
				return writeScripting([ms](Asset::ScriptingSettingsData& s) { s.HotReloadPollIntervalMs = ms; });
			},
			[] { return ScriptingSettings::Get().HotReloadPollIntervalMs == scriptingDefaults.HotReloadPollIntervalMs; },
			[writeScripting] { return writeScripting([](Asset::ScriptingSettingsData& s) { s.HotReloadPollIntervalMs = scriptingDefaults.HotReloadPollIntervalMs; }); });

		addNumber("scripting.sandbox_instruction_limit", "Scripting", SettingType::Int, SettingApply::Immediate,
			"Sandbox Instruction Limit",
			"Sandbox instruction limit\nMaximum Luau VM instructions per script execution slice (0 = unlimited; up to 100,000,000).\nDefault: 0.",
			"", 0.0, 100000000.0, 1000.0,
			[] { return std::to_string(ScriptingSettings::Get().SandboxInstructionLimit); },
			[writeScripting](const std::string& value, std::string*)
			{
				const long long parsed = std::atoll(value.c_str());
				const uint64_t limit = static_cast<uint64_t>(std::clamp<long long>(parsed, 0LL, 100000000LL));
				return writeScripting([limit](Asset::ScriptingSettingsData& s) { s.SandboxInstructionLimit = limit; });
			},
			[] { return ScriptingSettings::Get().SandboxInstructionLimit == scriptingDefaults.SandboxInstructionLimit; },
			[writeScripting] { return writeScripting([](Asset::ScriptingSettingsData& s) { s.SandboxInstructionLimit = scriptingDefaults.SandboxInstructionLimit; }); });

		addNumber("scripting.sandbox_time_limit_ms", "Scripting", SettingType::Int, SettingApply::Immediate,
			"Sandbox Time Limit",
			"Sandbox time limit\nMaximum Luau VM execution time slice in milliseconds (0 = unlimited; up to 10000 ms).\nDefault: 0 ms.",
			"ms", 0.0, 10000.0, 10.0,
			[] { return std::to_string(ScriptingSettings::Get().SandboxTimeLimitMs); },
			[writeScripting](const std::string& value, std::string*)
			{
				const long long parsed = std::atoll(value.c_str());
				const uint64_t limit = static_cast<uint64_t>(std::clamp<long long>(parsed, 0LL, 10000LL));
				return writeScripting([limit](Asset::ScriptingSettingsData& s) { s.SandboxTimeLimitMs = limit; });
			},
			[] { return ScriptingSettings::Get().SandboxTimeLimitMs == scriptingDefaults.SandboxTimeLimitMs; },
			[writeScripting] { return writeScripting([](Asset::ScriptingSettingsData& s) { s.SandboxTimeLimitMs = scriptingDefaults.SandboxTimeLimitMs; }); });

		addBool("scripting.generate_lua_stubs", "Scripting", SettingApply::Restart,
			"Generate Luau Stubs on Start",
			"Generate Luau stubs on start\nRegenerate WorldEngineAPI.luau autocomplete declarations automatically on editor startup.\nDefault: on.",
			[] { return BoolText(ScriptingSettings::Get().GenerateLuaStubsOnStart); },
			[writeScripting](const std::string& value, std::string*) { return writeScripting([&](Asset::ScriptingSettingsData& s) { s.GenerateLuaStubsOnStart = (value == "true"); }); },
			[] { return ScriptingSettings::Get().GenerateLuaStubsOnStart == scriptingDefaults.GenerateLuaStubsOnStart; },
			[writeScripting] { return writeScripting([](Asset::ScriptingSettingsData& s) { s.GenerateLuaStubsOnStart = scriptingDefaults.GenerateLuaStubsOnStart; }); });

		// ---- Localization -------------------------------------------------------
		auto writeLocalization = [this, markChanged](const auto& mutator)
		{
			Asset::LocalizationSettingsData next = LocalizationSettings::Get();
			if (!mutator(next))
				return false;
			LocalizationSettings::Set(next);
			m_Manifest.Localization = LocalizationSettings::Get();
			m_LastLocalizationGen = LocalizationSettings::Generation();
			markChanged();
			return true;
		};

		addText("localization.default_locale", "Localization", SettingType::Text, SettingApply::Restart,
			"Default Project Locale",
			"Default project locale\nDefault language tag applied by Runtime on startup when WLD_LANG is unset (e.g. en, zh-CN).\nDefault: en.",
			[] { return LocalizationSettings::Get().DefaultLocale; },
			[writeLocalization](const std::string& value, std::string* error)
			{
				const std::string trimmed = TrimCopy(value);
				if (trimmed.empty())
				{
					if (error) *error = Wui::Tr("settings.localization.default_locale.error", "Default locale must not be empty");
					return false;
				}
				return writeLocalization([&](Asset::LocalizationSettingsData& l) { l.DefaultLocale = trimmed; return true; });
			},
			[] { return LocalizationSettings::Get().DefaultLocale == localizationDefaults.DefaultLocale; },
			[writeLocalization] { return writeLocalization([](Asset::LocalizationSettingsData& l) { l.DefaultLocale = localizationDefaults.DefaultLocale; return true; }); });

		addText("localization.fallback_locale", "Localization", SettingType::Text, SettingApply::Immediate,
			"Fallback Locale",
			"Fallback locale\nSecondary language catalog consulted when a key is missing in the active locale before inline English.\nDefault: en.",
			[] { return LocalizationSettings::Get().FallbackLocale; },
			[writeLocalization](const std::string& value, std::string* error)
			{
				const std::string trimmed = TrimCopy(value);
				if (trimmed.empty())
				{
					if (error) *error = Wui::Tr("settings.localization.fallback_locale.error", "Fallback locale must not be empty");
					return false;
				}
				return writeLocalization([&](Asset::LocalizationSettingsData& l) { l.FallbackLocale = trimmed; return true; });
			},
			[] { return LocalizationSettings::Get().FallbackLocale == localizationDefaults.FallbackLocale; },
			[writeLocalization] { return writeLocalization([](Asset::LocalizationSettingsData& l) { l.FallbackLocale = localizationDefaults.FallbackLocale; return true; }); });

		addText("localization.supported_locales", "Localization", SettingType::Text, SettingApply::Immediate,
			"Supported Locales",
			"Supported locales\nComma-separated locale tags packaged during Cook (empty = package all discovered locales).\nDefault: empty.",
			[] { return JoinCsv(LocalizationSettings::Get().SupportedLocales); },
			[writeLocalization](const std::string& value, std::string* error)
			{
				std::vector<std::string> parsed;
				if (!SplitCsv(value, &parsed, false, error))
					return false;
				return writeLocalization([&](Asset::LocalizationSettingsData& l) { l.SupportedLocales = std::move(parsed); return true; });
			},
			[] { return LocalizationSettings::Get().SupportedLocales.empty(); },
			[writeLocalization] { return writeLocalization([](Asset::LocalizationSettingsData& l) { l.SupportedLocales.clear(); return true; }); });
	}

	void SettingsPanel::DrawProjectCategorySidebar(Wui::WuiContext& ctx, const Wui::WuiRect& rect,
		const Wui::WuiTheme& theme)
	{
		Wui::PanelBackground(ctx, rect, theme.ContentBg, 0.0f);
		float y = rect.Y + 4.0f;
		const auto& cats = ProjectCategories();
		for (const ProjectCategoryEntry& entry : cats)
		{
			if (y + 26.0f > rect.Y + rect.H)
				break;
			const Wui::WuiRect row { rect.X + 4.0f, y, rect.W - 8.0f, 24.0f };
			const bool selected = (m_ProjectCategory == entry.Index);
			if (selected)
			{
				Wui::PanelBackground(ctx, row, theme.Selection, 3.0f);
				Wui::PanelBackground(ctx, { row.X, row.Y, 2.0f, row.H }, theme.Accent, 0.0f);
			}
			else if (ctx.IsHovered(row))
			{
				Wui::PanelBackground(ctx, row, theme.HoverBg, 3.0f);
			}

			const Wui::LocalizedLabel localized = Wui::TrLabel(entry.Key, entry.English);
			const std::string& label = localized.Text;
			Wui::Label(ctx, { row.X + 10.0f, row.Y + 4.0f }, label,
				selected ? theme.Text : theme.TextMuted, 13.0f);

			if (entry.Index != 0 && CategoryHasModified(entry.Groups))
			{
				const float dotX = std::min(row.X + row.W - 10.0f,
					row.X + 12.0f + ctx.MeasureTextWidth(label, 13.0f) + 6.0f);
				Wui::PanelBackground(ctx, { dotX, row.Y + 9.5f, 5.0f, 5.0f }, theme.Accent, 2.5f);
			}

			Wui::WuiAccessNode node;
			node.Id = Wui::HashId((std::string("settings.category.") + entry.Slug).c_str());
			node.Window = Wui::WuiAccessibility::Get().CurrentWindow();
			node.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
			node.Kind = "settings-category";
			node.Label = label;
			node.Value = selected ? "active" : "inactive";
			node.Rect = row;
			node.Enabled = true;
			node.Interactive = true;
			node.Visible = true;
			Wui::WuiAccessibility::Get().Register(node);

			if (ctx.IsClicked(row))
			{
				m_ProjectCategory = entry.Index;
				m_Page.ScrollY = 0.0f;
				m_ExtrasScrollY = 0.0f;
			}
			y += 26.0f;
		}
	}

	bool SettingsPanel::DrawProjectCategoryExtras(Wui::WuiContext& ctx, const Wui::WuiRect& rect,
		const Wui::WuiTheme& theme, PanelHost& host)
	{
		bool changed = false;

		if (m_ProjectCategory == 7) // Input
		{
			const Wui::WuiRect btnRect { rect.X, rect.Y + 2.0f, 180.0f, 24.0f };
			if (Wui::ButtonEx(ctx, Wui::HashId("settings.input.open_editor"), btnRect,
				Wui::Tr("settings.input.open_editor", "Open Input Map Editor"), theme, true, false,
				Wui::Tr("settings.input.open_editor.tooltip",
					"Open the Input Map editor to configure actions, axes, and mapping contexts.")))
			{
				host.ActivatePanel("input");
			}
			Wui::Label(ctx, { rect.X + 190.0f, rect.Y + 6.0f },
				Wui::Tr("settings.input.open_editor.hint", "Edit actions, axes, and keybindings in the Input Map panel."),
				theme.TextMuted, 12.0f);
			return false;
		}

		if (m_ProjectCategory == 1) // Project & Startup -> Packages list editor
		{
			const float totalH = 48.0f + static_cast<float>(m_Manifest.Packages.size()) * 26.0f;
			Wui::BeginScrollArea(ctx, rect, totalH, m_ExtrasScrollY, theme, Wui::HashId("settings.extras.scroll"));
			float y = rect.Y + 4.0f - m_ExtrasScrollY;

			const Wui::LocalizedLabel header = Wui::TrLabel("settings.group.packages", "Packages (distribution)");
			Wui::LabelWithTerm(ctx, { rect.X, y }, header.Text, header.Term, theme.TextMuted, 12.0f, theme);
			y += 22.0f;

			for (size_t i = 0; i < m_Manifest.Packages.size(); ++i)
			{
				const Wui::WuiId rowId = Wui::HashId(("settings.packages." + std::to_string(i)).c_str());
				std::string& buffer = ctx.Persist<std::string>(
					Wui::HashId((std::string("settings.packages.") + std::to_string(i) + ".buffer").c_str()),
					m_Manifest.Packages[i]);
				if (ctx.Focus() != rowId && buffer != m_Manifest.Packages[i])
					buffer = m_Manifest.Packages[i];

				const float fieldW = std::max(140.0f, rect.W - 44.0f);
				const Wui::WuiRect field { rect.X, y, fieldW, 20.0f };
				if (Wui::TextField(ctx, rowId, field, buffer, theme) && buffer != m_Manifest.Packages[i])
				{
					std::string normalized;
					std::string err;
					if (ValidateRelativePath(buffer, &normalized, &err))
					{
						m_Manifest.Packages[i] = normalized;
						buffer = normalized;
						changed = true;
					}
					else
					{
						m_Status = err;
						m_StatusIsError = true;
					}
				}
				const Wui::WuiRect rmRect { rect.X + fieldW + 6.0f, y, 22.0f, 20.0f };
				if (Wui::Button(ctx, Wui::HashId((std::string("settings.packages.remove.") + std::to_string(i)).c_str()),
					rmRect, "x", theme))
				{
					m_Manifest.Packages.erase(m_Manifest.Packages.begin() + static_cast<std::ptrdiff_t>(i));
					changed = true;
					break;
				}
				Wui::Tooltip(ctx, rmRect, Wui::Tr("settings.packages.remove.tooltip", "Remove package entry"));
				Wui::Tooltip(ctx, field, Wui::Tr("settings.packages.row.tooltip",
					"Package path\nRelative to the distribution root (e.g. packages/Base.wpak). Press Enter to apply."));
				y += 24.0f;
			}

			if (Wui::Button(ctx, Wui::HashId("settings.packages.add"), { rect.X, y, 108.0f, 22.0f },
				Wui::Tr("settings.packages.add", "+ Add Package"), theme))
			{
				m_Manifest.Packages.emplace_back("packages/Base.wpak");
				changed = true;
			}
			if (m_Manifest.Packages.empty())
			{
				Wui::Label(ctx, { rect.X + 116.0f, y + 4.0f },
					Wui::Tr("settings.packages.empty", "No packages — Runtime loads only the loose content root."),
					theme.TextMuted, 12.0f);
			}
			Wui::EndScrollArea(ctx);
			return changed;
		}

		if (m_ProjectCategory == 3) // Plugins
		{
			const std::vector<PanelHost::DiscoveredPluginSummary> discovered = host.ListDiscoveredPlugins();
			const float totalH = 196.0f
				+ static_cast<float>(discovered.size()) * 24.0f
				+ static_cast<float>(m_Manifest.Plugins.Enabled.size()
					+ m_Manifest.Plugins.TolerateMissing.size()
					+ m_Manifest.Plugins.Shipped.size()) * 24.0f;
			Wui::BeginScrollArea(ctx, rect, totalH, m_ExtrasScrollY, theme, Wui::HashId("settings.extras.scroll"));
			float y = rect.Y + 4.0f - m_ExtrasScrollY;

			Wui::Label(ctx, { rect.X, y },
				Wui::Tr("settings.plugins.discovered", "Discovered Plugins"), theme.TextMuted, 12.0f);
			y += 20.0f;
			if (discovered.empty())
			{
				Wui::Label(ctx, { rect.X, y },
					Wui::Tr("settings.plugins.discovered.empty", "No plugins discovered; add manual IDs below."),
					theme.TextDisabled, 12.0f);
				y += 22.0f;
			}
			else
			{
				for (size_t i = 0; i < discovered.size(); ++i)
				{
					const auto& plugin = discovered[i];
					const std::string scopeTag = plugin.IsEngineScope
						? Wui::Tr("settings.plugins.scope.engine", "Engine")
						: Wui::Tr("settings.plugins.scope.project", "Project");
					const std::string label = (plugin.Name.empty() ? plugin.Id : plugin.Name)
						+ " [" + scopeTag + "] (" + plugin.Id + ")";
					Wui::Label(ctx, { rect.X, y + 3.0f }, label, theme.Text, 12.0f);

					const bool isEnabled = ContainsString(m_Manifest.Plugins.Enabled, plugin.Id);
					const Wui::WuiRect toggleRect { rect.X + std::max(220.0f, rect.W - 110.0f), y, 96.0f, 20.0f };
					if (Wui::ButtonEx(ctx, Wui::HashId(("settings.plugins.disc.toggle." + std::to_string(i)).c_str()),
						toggleRect,
						isEnabled ? Wui::Tr("settings.plugins.enabled_on", "Enabled") : Wui::Tr("settings.plugins.enabled_off", "Enable"),
						theme, true, isEnabled,
						Wui::Tr("settings.plugins.toggle.tooltip", "Toggle this plugin ID in plugins.enabled")))
					{
						ToggleString(m_Manifest.Plugins.Enabled, plugin.Id);
						changed = true;
					}
					y += 24.0f;
				}
			}

			auto drawIdList = [&](const char* titleKey, const char* titleFallback, const char* idPrefix,
				std::vector<std::string>& items, std::string& addBuffer)
			{
				y += 4.0f;
				Wui::Label(ctx, { rect.X, y }, Wui::Tr(titleKey, titleFallback), theme.TextMuted, 12.0f);
				y += 20.0f;

				if (items.empty())
				{
					Wui::Label(ctx, { rect.X, y },
						Wui::Tr("settings.plugins.empty_list", "(empty)"), theme.TextDisabled, 12.0f);
					y += 20.0f;
				}
				else
				{
					for (size_t i = 0; i < items.size(); ++i)
					{
						const float fieldW = std::max(140.0f, rect.W - 44.0f);
						const Wui::WuiId rowId = Wui::HashId((std::string(idPrefix) + "." + std::to_string(i)).c_str());
						std::string& rowBuf = ctx.Persist<std::string>(
							Wui::HashId((std::string(idPrefix) + "." + std::to_string(i) + ".buf").c_str()),
							items[i]);
						if (ctx.Focus() != rowId && rowBuf != items[i])
							rowBuf = items[i];
						if (Wui::TextField(ctx, rowId, { rect.X, y, fieldW, 20.0f }, rowBuf, theme))
						{
							const std::string trimmed = TrimCopy(rowBuf);
							if (!trimmed.empty() && trimmed != items[i])
							{
								items[i] = trimmed;
								rowBuf = trimmed;
								changed = true;
							}
						}
						const Wui::WuiRect rmRect { rect.X + fieldW + 6.0f, y, 22.0f, 20.0f };
						if (Wui::Button(ctx, Wui::HashId((std::string(idPrefix) + ".rm." + std::to_string(i)).c_str()),
							rmRect, "x", theme))
						{
							items.erase(items.begin() + static_cast<std::ptrdiff_t>(i));
							changed = true;
							break;
						}
						Wui::Tooltip(ctx, rmRect, Wui::Tr("settings.plugins.remove.tooltip", "Remove plugin ID"));
						y += 24.0f;
					}
				}

				const float addFieldW = std::max(140.0f, rect.W - 116.0f);
				const Wui::WuiRect addFieldRect { rect.X, y, addFieldW, 20.0f };
				Wui::TextFieldA11y addA11y;
				addA11y.Label = Wui::Tr(titleKey, titleFallback);
				addA11y.Placeholder = Wui::Tr("settings.plugins.id_hint", "com.vendor.plugin");
				const bool enterAdd = Wui::TextField(ctx, Wui::HashId((std::string(idPrefix) + ".add_input").c_str()),
					addFieldRect, addBuffer, theme, nullptr, &addA11y);
				if (addBuffer.empty())
				{
					Wui::Label(ctx, { addFieldRect.X + 6.0f, addFieldRect.Y + 3.0f },
						Wui::Tr("settings.plugins.id_hint", "com.vendor.plugin"), theme.TextDisabled, 11.0f);
				}
				const bool clickAdd = Wui::Button(ctx, Wui::HashId((std::string(idPrefix) + ".add_btn").c_str()),
					{ rect.X + addFieldW + 6.0f, y, 96.0f, 20.0f },
					Wui::Tr("settings.plugins.add", "+ Add ID"), theme);
				if (enterAdd || clickAdd)
				{
					const std::string trimmed = TrimCopy(addBuffer);
					if (!trimmed.empty() && !ContainsString(items, trimmed))
					{
						items.push_back(trimmed);
						addBuffer.clear();
						changed = true;
					}
				}
				y += 26.0f;
			};

			drawIdList("settings.plugins.list.enabled", "Enabled Plugin IDs", "settings.plugins.enabled",
				m_Manifest.Plugins.Enabled, m_NewPluginIdBuffer);
			drawIdList("settings.plugins.list.tolerate_missing", "Tolerate Missing Plugin IDs", "settings.plugins.tolerate",
				m_Manifest.Plugins.TolerateMissing, m_NewTolerateIdBuffer);
			drawIdList("settings.plugins.list.shipped", "Shipped Plugin IDs", "settings.plugins.shipped",
				m_Manifest.Plugins.Shipped, m_NewShippedIdBuffer);

			Wui::EndScrollArea(ctx);
			return changed;
		}

		if (m_ProjectCategory == 11) // Localization -> Supported Locales editor
		{
			const float totalH = 64.0f + static_cast<float>(m_Manifest.Localization.SupportedLocales.size()) * 24.0f;
			Wui::BeginScrollArea(ctx, rect, totalH, m_ExtrasScrollY, theme, Wui::HashId("settings.extras.scroll"));
			float y = rect.Y + 4.0f - m_ExtrasScrollY;

			Wui::Label(ctx, { rect.X, y },
				Wui::Tr("settings.localization.supported_list", "Supported Locales (Cook Packaging List)"),
				theme.TextMuted, 12.0f);
			y += 20.0f;

			if (m_Manifest.Localization.SupportedLocales.empty())
			{
				Wui::Label(ctx, { rect.X, y },
					Wui::Tr("settings.localization.empty_locales", "Empty — Cook packages all discovered locales."),
					theme.TextDisabled, 12.0f);
				y += 20.0f;
			}
			else
			{
				for (size_t i = 0; i < m_Manifest.Localization.SupportedLocales.size(); ++i)
				{
					const float fieldW = std::max(120.0f, rect.W - 44.0f);
					const Wui::WuiId rowId = Wui::HashId(("settings.loc.item." + std::to_string(i)).c_str());
					std::string& rowBuf = ctx.Persist<std::string>(
						Wui::HashId(("settings.loc.item." + std::to_string(i) + ".buf").c_str()),
						m_Manifest.Localization.SupportedLocales[i]);
					if (ctx.Focus() != rowId && rowBuf != m_Manifest.Localization.SupportedLocales[i])
						rowBuf = m_Manifest.Localization.SupportedLocales[i];
					if (Wui::TextField(ctx, rowId, { rect.X, y, fieldW, 20.0f }, rowBuf, theme))
					{
						const std::string trimmed = TrimCopy(rowBuf);
						if (!trimmed.empty() && trimmed != m_Manifest.Localization.SupportedLocales[i])
						{
							m_Manifest.Localization.SupportedLocales[i] = trimmed;
							rowBuf = trimmed;
							LocalizationSettings::Set(m_Manifest.Localization);
							m_LastLocalizationGen = LocalizationSettings::Generation();
							changed = true;
						}
					}
					const Wui::WuiRect rmRect { rect.X + fieldW + 6.0f, y, 22.0f, 20.0f };
					if (Wui::Button(ctx, Wui::HashId(("settings.loc.rm." + std::to_string(i)).c_str()),
						rmRect, "x", theme))
					{
						m_Manifest.Localization.SupportedLocales.erase(
							m_Manifest.Localization.SupportedLocales.begin() + static_cast<std::ptrdiff_t>(i));
						LocalizationSettings::Set(m_Manifest.Localization);
						m_LastLocalizationGen = LocalizationSettings::Generation();
						changed = true;
						break;
					}
					Wui::Tooltip(ctx, rmRect, Wui::Tr("settings.localization.remove_locale.tooltip", "Remove locale"));
					y += 24.0f;
				}
			}

			const float addFieldW = std::max(120.0f, rect.W - 116.0f);
			const Wui::WuiRect addRect { rect.X, y, addFieldW, 20.0f };
			Wui::TextFieldA11y addA11y;
			addA11y.Label = Wui::Tr("settings.localization.supported_list", "Supported Locales (Cook Packaging List)");
			addA11y.Placeholder = Wui::Tr("settings.localization.locale_hint", "zh-CN");
			const bool enterAdd = Wui::TextField(ctx, Wui::HashId("settings.loc.add_input"),
				addRect, m_NewLocaleBuffer, theme, nullptr, &addA11y);
			if (m_NewLocaleBuffer.empty())
			{
				Wui::Label(ctx, { addRect.X + 6.0f, addRect.Y + 3.0f },
					Wui::Tr("settings.localization.locale_hint", "zh-CN"), theme.TextDisabled, 11.0f);
			}
			const bool clickAdd = Wui::Button(ctx, Wui::HashId("settings.loc.add_btn"),
				{ rect.X + addFieldW + 6.0f, y, 96.0f, 20.0f },
				Wui::Tr("settings.localization.add_locale", "+ Add Locale"), theme);
			if (enterAdd || clickAdd)
			{
				const std::string trimmed = TrimCopy(m_NewLocaleBuffer);
				if (!trimmed.empty() && !ContainsString(m_Manifest.Localization.SupportedLocales, trimmed))
				{
					m_Manifest.Localization.SupportedLocales.push_back(trimmed);
					m_NewLocaleBuffer.clear();
					LocalizationSettings::Set(m_Manifest.Localization);
					m_LastLocalizationGen = LocalizationSettings::Generation();
					changed = true;
				}
			}

			Wui::EndScrollArea(ctx);
			return changed;
		}

		return false;
	}
}
