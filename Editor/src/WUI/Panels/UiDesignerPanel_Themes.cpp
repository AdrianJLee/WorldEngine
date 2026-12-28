#include "WUI/Panels/UiDesignerPanel.h"

#include "WUI/Common/AssetReferenceField.h"
#include "WUI/Common/UiCreationChoices.h"
#include "World/UI/UiThemePackages.h"
#include "World/UI/UiBehavior.h"
#include "World/UI/UiEntryResolver.h"
#include "World/UI/UiThemeResolver.h"
#include "World/WUI/WuiLocalization.h"
#include "World/WUI/WuiWidgets.h"
#include <yaml-cpp/yaml.h>
#include <algorithm>
#include <fstream>
#include <stdexcept>

namespace World
{
	namespace
	{
		namespace fs = std::filesystem;

		// The keep list belongs to the project, independently of page undo and
		// draft saves. Re-read it before editing and keep unrelated entries.
		struct ThemeKeepState
		{
			std::string Source, Error;
			std::vector<std::string> Paths, Dynamic;
			std::string Draft, Selection, Diagnostic;
			int Selected = 0;
			bool Open = false;
			std::chrono::steady_clock::time_point Refresh {};

			static std::string Read(const fs::path& file)
			{
				if (!fs::exists(file)) return {};
				std::ifstream stream(file, std::ios::binary);
				std::string value((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
				if (stream.bad() || value.empty()) throw std::runtime_error("Cannot read " + file.u8string());
				return value;
			}

			static std::vector<std::string> Parse(const std::string& source, bool dynamic = false)
			{
				if (source.empty()) return {};
				const auto spec = YAML::Load(source);
				if (spec["FormatVersion"].as<int>(0) != 1 || !spec["Keep"].IsSequence())
					throw std::runtime_error("Invalid ui/theme.keep.yaml");
				if (!dynamic) return spec["Keep"].as<std::vector<std::string>>();
				if (!spec["Dynamic"]) return {};
				if (!spec["Dynamic"].IsSequence()) throw std::runtime_error("Invalid ui/theme.keep.yaml Dynamic list");
				return spec["Dynamic"].as<std::vector<std::string>>();
			}

			static fs::path File(const fs::path& root)
			{
				const auto path = fs::canonical(root) / "ui/theme.keep.yaml";
				if (fs::weakly_canonical(path) != path || fs::is_symlink(fs::symlink_status(path)))
					throw std::runtime_error("Redirected UI keep list: " + path.u8string());
				return path;
			}

			void Poll(const fs::path& root)
			{
				const auto now = std::chrono::steady_clock::now();
				if (now < Refresh) return;
				Refresh = now + std::chrono::milliseconds(500);
				try
				{
					auto value = Read(File(root));
					if (value != Source || !Error.empty())
					{
						Paths = Parse(value);
						Dynamic = Parse(value, true);
						Selected = 0;
						Draft.clear();
						Selection.clear();
						Source = std::move(value);
					}
					Error.clear();
				}
				catch (const std::exception& e) { Error = e.what(); }
			}

			void Set(const fs::path& root, const std::string& theme, bool keep, bool dynamic = false)
			{
				fs::path staged;
				try
				{
					const auto file = File(root);
					auto entries = dynamic ? Dynamic : Paths;
					if (dynamic && !Selection.empty())
						entries.erase(std::remove(entries.begin(), entries.end(), Selection), entries.end());
					entries.erase(std::remove(entries.begin(), entries.end(), theme), entries.end());
					if (keep) entries.push_back(theme);
					auto spec = Source.empty() ? YAML::Node() : YAML::Load(Source);
					spec["FormatVersion"] = 1;
					spec["Keep"] = dynamic ? Paths : entries;
					if (dynamic) spec["Dynamic"] = entries;
					const auto encoded = YAML::Dump(spec) + "\n";
					fs::create_directories(file.parent_path());
					staged = file.parent_path() / ("theme.keep." + UI::NewUiKey() + ".tmp");
					std::ofstream stream(staged, std::ios::binary | std::ios::trunc);
					stream << encoded;
					stream.close();
					if (!stream || Read(staged) != encoded || Parse(encoded, dynamic) != entries)
						throw std::runtime_error("Cannot verify the new UI keep list");
					if (Read(file) != Source) throw std::runtime_error("UI keep list changed. Refresh and retry.");
					if (Source.empty()) fs::create_hard_link(staged, file);
					else fs::rename(staged, file);
					auto reloaded = Read(file);
					if (reloaded != encoded || Parse(reloaded, dynamic) != entries)
						throw std::runtime_error("UI keep list changed during save. Check " + file.u8string());
					Source = std::move(reloaded);
					if (dynamic)
					{
						Dynamic = std::move(entries);
						Selected = 0;
						Draft.clear();
						Selection.clear();
						Diagnostic.clear();
					}
					else Paths = std::move(entries);
					Error.clear();
				}
				catch (const std::exception& e) { Error = e.what(); }
				std::error_code ec;
				if (!staged.empty()) fs::remove(staged, ec);
			}
		};

		struct ThemePreviewState
		{
			int Index = 0;
			UI::UiThemePackagePreview Preview;
			std::string Error, SourceTheme, ProjectManifest;
			std::filesystem::path EngineRoot;
			std::vector<std::string> Packages;
			uint64_t LastFrame = 0;
		};
	}

	void UiDesignerPanel::DrawThemePackages(Wui::WuiContext& ctx, const Wui::WuiRect& rect,
		PanelHost& host, float& y, const std::function<void()>& edit)
	{
		const auto& theme = host.Theme();
		const auto owner = "ui_designer.themes." + m_Path.generic_u8string() + ".";
		const auto id = [&](const char* key) { return Wui::HashId((owner + key).c_str()); };
		const float width = rect.W - 24.0f;
		const auto row = [&]()
		{
			const Wui::WuiRect box { rect.X + 8, y, width, 24 };
			y += 28;
			return box;
		};
		const auto note = [&](const std::string& label, const Wui::WuiColor& color)
		{
			y += Wui::LabelWrapped(ctx, { rect.X + 8, y + 4 }, label, width, color, theme.FontSizeSmall, theme) + 12;
		};
		if (m_Document.Theme != "ui/contrast")
		{
			bool enhanced = UI::UiHighContrast(m_Screen.Document().Theme == m_Document.Theme
				? m_Screen.Document() : m_Document);
			const auto box = row();
			if (Wui::Checkbox(ctx, id("enhance"), box,
				Wui::Tr("panel.ui_themes.enhance", "Enhance contrast"), enhanced, theme) && !m_ReadOnly)
			{
				edit();
				UI::SetUiHighContrast(m_Document, enhanced);
			}
			Wui::Tooltip(ctx, box, Wui::Tr("panel.ui_themes.enhance_tip",
				"Keep the artwork. Add text backing, check marks and focus outlines. Off by default."));
		}
		auto& state = ctx.Persist<ThemePreviewState>(id("package.state"), {});
		const bool changedRoot = state.EngineRoot != Paths::EngineContentRoot();
		if (!state.LastFrame || state.LastFrame + 1 < ctx.Frame() || changedRoot)
		{
			state.EngineRoot = Paths::EngineContentRoot();
			auto found = Editor::UiCreation::BuiltinPackages();
			if (changedRoot || found != state.Packages)
			{
				state.Packages = std::move(found);
				state.SourceTheme.clear();
				state.Index = 0;
				state.Preview = {};
				state.Error.clear();
			}
		}
		state.LastFrame = ctx.Frame();
		const auto& packages = state.Packages;
		if (state.SourceTheme != m_Document.Theme)
		{
			state.SourceTheme = m_Document.Theme;
			state.Index = 0;
			state.Preview = {};
			state.Error.clear();
			for (size_t i = 0; i < packages.size(); ++i)
				if (m_Document.Theme == packages[i] || m_Document.Theme.rfind("ui/theme-packs/" + packages[i] + "/", 0) == 0)
					state.Index = static_cast<int>(i);
		}
		auto& keep = ctx.Persist<ThemeKeepState>(id("keep.state"), {});
		keep.Poll(ContentRoot());
		if (!m_Document.Theme.empty() && m_Document.Theme != "ui/default" && !UI::IsNeutralUiTheme(m_Document.Theme))
		{
			const bool retained = std::find(keep.Paths.begin(), keep.Paths.end(), m_Document.Theme) != keep.Paths.end();
			if (Wui::ButtonEx(ctx, id("keep.toggle"), row(), retained
				? Wui::Tr("panel.ui_themes.keep_off", "Publish only when referenced")
				: Wui::Tr("panel.ui_themes.keep_on", "Always include in releases"), theme,
				!m_ReadOnly && keep.Error.empty() && (retained || m_Screen.ThemeDiagnostic().empty()), false,
				Wui::Tr("panel.ui_themes.keep_tip",
					"Immediately update ui/theme.keep.yaml for this project. By default only referenced themes are published.")))
				keep.Set(ContentRoot(), m_Document.Theme, !retained);
		}
		if (!keep.Error.empty()) note(keep.Error, theme.Warning);
		Wui::PropertyGroupHeaderDesc dynamic;
		dynamic.Label = dynamic.A11yLabel = Wui::Tr("panel.ui_themes.dynamic", "Dynamic pages and UI scripts");
		dynamic.Open = keep.Open;
		if (Wui::PropertyGroupHeader(ctx, id("dynamic.group"), row(), dynamic, theme).Toggled)
			keep.Open = !keep.Open;
		if (keep.Open)
		{
			const auto tip = Wui::Tr("panel.ui_themes.dynamic_tip",
				"Keep pages and scripts opened by name at runtime. Changes are saved immediately to ui/theme.keep.yaml.");
			note(tip, theme.TextMuted);
			std::vector<std::string> entries { Wui::Tr("panel.ui_themes.new", "New entry") };
			entries.insert(entries.end(), keep.Dynamic.begin(), keep.Dynamic.end());
			if (Wui::Combo(ctx, id("dynamic.entry"), row(), dynamic.Label, entries, keep.Selected, theme))
			{
				keep.Selection = keep.Selected > 0 ? entries.at(keep.Selected) : std::string {};
				keep.Draft = keep.Selection;
				keep.Diagnostic.clear();
			}
			const auto field = id("dynamic.path");
			const auto pathTip = Wui::Tr("panel.ui_themes.path_tip", "Project-relative .wui, .ui.luau or scripts/ui/*.luau path");
			const bool editable = !m_ReadOnly && keep.Error.empty();
			Editor::AssetFieldOptions options;
			options.Owner = owner + "dynamic." + keep.Selection;
			options.Extensions = ".wui|.ui.luau|.luau";
			options.AllowEngine = false;
			options.Enabled = editable;
			options.Tooltip = pathTip;
			options.AcceptPath = [](const std::string& path) {
				return UI::IsUiBehaviorPath(path) || UI::ResolveUiEntry(path, {}).Mode == UI::UiEntryMode::Document;
			};
			if (Editor::AssetReferenceField(ctx, field, row(), dynamic.Label, keep.Draft, options, host))
				keep.Diagnostic.clear();
			if (Wui::ButtonEx(ctx, id("dynamic.current"), row(),
				Wui::Tr("panel.ui_themes.current_page", "Use current page"), theme, editable && !m_Path.empty(), false, pathTip))
				keep.Draft = m_Path.lexically_relative(ContentRoot()).generic_u8string();
			if (Wui::ButtonEx(ctx, id("dynamic.save"), row(), keep.Selected ?
				Wui::Tr("panel.ui_themes.replace", "Replace entry") : Wui::Tr("panel.ui_themes.retain", "Keep in releases"),
				theme, editable && !keep.Draft.empty() && keep.Draft != keep.Selection, true, tip))
			{
				try
				{
					const auto path = fs::u8path(keep.Draft);
					const auto root = fs::canonical(ContentRoot());
					const bool valid = UI::IsUiBehaviorPath(keep.Draft) ||
						UI::ResolveUiEntry(keep.Draft, {}).Mode == UI::UiEntryMode::Document;
					if (!valid || path.generic_u8string() != keep.Draft || !fs::is_regular_file(root / path) ||
						fs::canonical(root / path) != root / path) keep.Diagnostic = pathTip;
					else keep.Set(ContentRoot(), keep.Draft, true, true);
				}
				catch (const std::exception& e) { keep.Diagnostic = e.what(); }
			}
			if (Wui::ButtonEx(ctx, id("dynamic.remove"), row(), Wui::Tr("panel.ui_themes.remove", "Remove from keep list"),
				theme, editable && keep.Selected > 0, false, Wui::Tr("panel.ui_themes.remove_tip",
					"Keep the asset on disk. Pages and scripts referenced by a layout will still be published.")))
				keep.Set(ContentRoot(), keep.Selection, false, true);
			if (!keep.Diagnostic.empty()) note(keep.Diagnostic, theme.Warning);
		}
		const auto projectLabel = Wui::Tr("panel.ui_themes.project_pack", "Project pack");
		Editor::AssetFieldOptions options;
		options.Extensions = ".wuipackage";
		options.AllowEngine = false;
		options.Owner = owner + "project_pack";
		options.EmptyLabel = Wui::Tr("panel.ui_themes.project_pack.empty", "Choose a .wuipackage");
		options.Tooltip = Wui::Tr("panel.ui_themes.project_pack.tip",
			"Select an existing project manifest. Opening it shows the files and version before installation.");
		Editor::AssetReferenceField(ctx, id("package.project"), row(), projectLabel, state.ProjectManifest, options, host);
		if (Wui::ButtonEx(ctx, id("package.open"), row(), Wui::Tr("panel.ui_themes.project_pack.open", "Open pack details"),
			theme, !state.ProjectManifest.empty(), false, options.Tooltip))
			host.OpenAsset(state.ProjectManifest);
		if (packages.empty())
		{
			note(Wui::Tr("panel.ui_themes.no_builtin", "No built-in theme packs found."), theme.TextMuted);
			return;
		}
		Wui::PropertyRowDesc desc;
		desc.Label = desc.A11yLabel = Wui::Tr("panel.ui_themes.package", "Optional pack");
		desc.A11yValue = packages.at(state.Index);
		desc.Tooltip = Wui::Tr("panel.ui_themes.package_tip", "Preview files and version before installing. No pack is required.");
		desc.LabelWidth = std::min(108.0f, width * 0.40f);
		desc.FieldHeight = 24;
		const auto box = Wui::PropertyRow(ctx, id("package.row"), row(), desc, theme).FieldRect;
		if (Wui::Combo(ctx, id("package.select"), box, desc.Label, packages, state.Index, theme))
		{
			state.Index = std::clamp(state.Index, 0, static_cast<int>(packages.size()) - 1);
			state.Preview = {};
			state.Error.clear();
		}
		const auto manifest = Editor::UiCreation::Manifest(packages.at(state.Index));
		if (Wui::ButtonEx(ctx, id("package.preview"), row(), Wui::Tr("panel.ui_themes.preview", "Preview install or update"),
			theme, true, false, Wui::Tr("panel.ui_themes.preview_tip", "Check the theme, atlas, texture and sprites used by this page. No files change.")))
			UI::PreviewUiThemePackage(manifest, ContentRoot(), &m_Document, state.Preview, state.Error);
		if (!state.Preview.Digest.empty())
		{
			const auto& info = state.Preview;
			note(info.Name + "  " + info.Version + "  ·  " + info.Digest.substr(0, 12), theme.Text);
			note(info.Source, theme.TextMuted);
			for (const auto& file : info.Files)
				note(std::filesystem::u8path(file).filename().u8string(), theme.TextMuted);
			const bool installed = m_Document.Theme == info.Theme;
			if (Wui::ButtonEx(ctx, id("package.apply"), row(), installed
				? Wui::Tr("panel.ui_themes.current", "Using this version")
				: Wui::Tr("panel.ui_themes.install", "Install and apply to draft"),
				theme, !m_ReadOnly && !installed, false, Wui::Tr("panel.ui_themes.install_tip",
					"Verify the full pack before switching this page. Keep existing versions, other pages and local overrides.")))
			{
				std::string logical;
				if (UI::InstallUiThemePackage(manifest, ContentRoot(), logical, state.Error, &m_Document, info.Digest))
				{
					edit();
					m_Document.Theme = logical;
					m_Status = Wui::Tr("panel.ui_themes.installed", "Installed locked theme") + "  " + logical;
					host.SelectContentAsset(logical, "ui-theme-installed");
				}
			}
		}
		if (!state.Error.empty()) note(state.Error, theme.Warning);
	}
}
