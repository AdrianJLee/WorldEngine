#include "wldpch.h"
#include "WUI/Panels/ScriptsPanel.h"

#include "World/Scene/Components.h"
#include "World/Utils/Paths.h"
#include "World/WUI/WuiAccessibility.h"
#include "World/WUI/WuiLocalization.h"
#include "World/WUI/Widgets/WuiChrome.h"

#include <algorithm>
#include <chrono>
#include <cctype>
#include <string>

namespace World
{
	namespace
	{
		constexpr float kRowButtonHeight = 22.0f;
		constexpr float kDiskRowHeight = 24.0f;
		constexpr float kProjectRowHeight = 24.0f;
		constexpr float kDiskHeaderHeight = 24.0f;
		constexpr float kSectionGap = 6.0f;
		constexpr float kStatusReserve = 26.0f;
		constexpr std::size_t kProjectMinRows = 3;

		double NowSeconds()
		{
			return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
		}

		std::string TruncateUtf8(const std::string& text, std::size_t maxBytes)
		{
			if (text.size() <= maxBytes)
				return text;
			std::size_t cut = maxBytes;
			while (cut > 0 && (static_cast<unsigned char>(text[cut]) & 0xC0) == 0x80)
				--cut;
			return text.substr(0, cut) + "…";
		}


		void RegisterReadonlyNode(Wui::WuiId id, const char* kind, const std::string& label,
			const std::string& value, const Wui::WuiRect& rect)
		{
			Wui::WuiAccessNode node;
			node.Id = id;
			node.Window = Wui::WuiAccessibility::Get().CurrentWindow();
			node.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
			node.Kind = kind;
			node.Label = label;
			node.Value = value;
			node.Rect = rect;
			node.Interactive = false;
			Wui::WuiAccessibility::Get().Register(node);
		}
	}

	void ScriptsPanel::SetStatus(std::string text, bool error)
	{
		m_Status = std::move(text);
		m_StatusIsError = error;
	}

	void ScriptsPanel::FocusProjectSources()
	{
		m_FocusProjectSourcesRequested = true;
		m_ProjectSourcesCollapsed = false;
		m_NextProjectScanSeconds = 0.0;
	}

	void ScriptsPanel::RefreshDiskScripts(bool force)
	{
		const double now = NowSeconds();
		if (!force && now < m_NextScanSeconds)
			return;
		m_NextScanSeconds = now + 0.5;

		m_DiskScripts.clear();
		std::error_code error;
		const std::filesystem::path root = World::Paths::AssetRoot() / "scripts";
		if (!std::filesystem::is_directory(root, error))
			return;

		const std::filesystem::directory_options options = std::filesystem::directory_options::skip_permission_denied;
		for (std::filesystem::recursive_directory_iterator iterator(root, options, error), end;
			iterator != end; iterator.increment(error))
		{
			if (error)
			{
				error.clear();
				continue;
			}
			const std::filesystem::directory_entry& entry = *iterator;
			std::error_code entryError;
			if (!entry.is_regular_file(entryError) || entryError)
				continue;
			const std::filesystem::path relative = entry.path().lexically_relative(root);
			if (relative.empty())
				continue;
			bool generated = false;
			for (const std::filesystem::path& part : relative)
			{
				if (part == "intermediate")
				{
					generated = true;
					break;
				}
			}
			if (generated)
				continue;
			std::string extension = entry.path().extension().string();
			std::transform(extension.begin(), extension.end(), extension.begin(),
				[](unsigned char character) { return static_cast<char>(std::tolower(character)); });
			if (extension != ".lua" && extension != ".luau")
				continue;

			DiskScript script;
			script.LogicalPath = "scripts/" + relative.generic_string();
			script.DiskPath = entry.path();
			m_DiskScripts.push_back(std::move(script));
		}
		std::sort(m_DiskScripts.begin(), m_DiskScripts.end(),
			[](const DiskScript& left, const DiskScript& right) { return left.LogicalPath < right.LogicalPath; });
	}

	void ScriptsPanel::RefreshProjectSources(bool force)
	{
		const double now = NowSeconds();
		if (!force && now < m_NextProjectScanSeconds)
			return;
		m_NextProjectScanSeconds = now + 0.5;

		m_ProjectSources.clear();
		std::error_code error;
		const std::filesystem::path projectRoot = World::Paths::ProjectDir();
		m_HasProject = !projectRoot.empty()
			&& std::filesystem::is_regular_file(projectRoot / "project.we.yaml", error);
		if (!m_HasProject)
			return;
		const std::filesystem::path sourceRoot = projectRoot / "src";
		if (!std::filesystem::is_directory(sourceRoot, error))
			return;

		const std::filesystem::directory_options options =
			std::filesystem::directory_options::skip_permission_denied;
		for (std::filesystem::recursive_directory_iterator iterator(sourceRoot, options, error), end;
			iterator != end; iterator.increment(error))
		{
			if (error)
			{
				error.clear();
				continue;
			}
			const std::filesystem::directory_entry& entry = *iterator;
			std::error_code entryError;
			if (entry.is_directory(entryError) && !entryError)
			{
				const std::string name = entry.path().filename().string();
				if (name == "build" || (!name.empty() && name.front() == '.'))
					iterator.disable_recursion_pending();
				continue;
			}
			if (!entry.is_regular_file(entryError) || entryError)
				continue;
			std::string extension = entry.path().extension().string();
			std::transform(extension.begin(), extension.end(), extension.begin(),
				[](unsigned char character) { return static_cast<char>(std::tolower(character)); });
			if (extension != ".h" && extension != ".cpp")
				continue;
			const std::filesystem::path relative = entry.path().lexically_relative(projectRoot);
			if (relative.empty())
				continue;

			ProjectSource source;
			source.RelativePath = relative.generic_string();
			source.DiskPath = entry.path();
			m_ProjectSources.push_back(std::move(source));
		}
		std::sort(m_ProjectSources.begin(), m_ProjectSources.end(),
			[](const ProjectSource& left, const ProjectSource& right)
			{ return left.RelativePath < right.RelativePath; });
	}

	void ScriptsPanel::OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host)
	{
		m_PanelTitle = Wui::Tr("panel.scripts", "脚本");
		const Wui::WuiTheme& theme = host.Theme();
		if (m_FocusProjectSourcesRequested)
		{
			m_FocusProjectSourcesRequested = false;
			m_ProjectSourcesCollapsed = false;
			RefreshProjectSources(true);
			const std::filesystem::path projectRoot = World::Paths::ProjectDir();
			const std::string sourceRoot = projectRoot.empty()
				? std::string("<project>/src") : (projectRoot / "src").generic_u8string();
			if (host.FocusContentBrowserProjectSources())
			{
				SetStatus(Wui::TrFormat("panel.scripts.project_sources.focus_status",
					"content browser switched to Project C++ ({count}) under {path}",
					{ { "count", std::to_string(m_ProjectSources.size()) }, { "path", sourceRoot } }), false);
			}
			else
			{
				m_ProjectSourcesHighlightUntil = NowSeconds() + 2.5;
				SetStatus(Wui::TrFormat("panel.scripts.project_sources.focus_status",
					"project sources ({count}) under {path}",
					{ { "count", std::to_string(m_ProjectSources.size()) }, { "path", sourceRoot } }), true);
			}
		}
		RefreshDiskScripts(false);
		RefreshProjectSources(false);

		Wui::PanelBackground(ctx, rect, { 0.10f, 0.105f, 0.115f, 1.0f });

		float y = rect.Y + 6.0f;
		const Wui::WuiRect newRect { rect.X + 10.0f, y, 116.0f, 24.0f };
		if (Wui::Button(ctx, Wui::HashId("scripts.new"), newRect,
				Wui::Tr("panel.scripts.new", "New System Script"), theme))
		{
			std::string created;
			std::string message;
			if (host.ScriptsCreateFromTemplate(created, &message))
			{
				m_SelectedDisk = created;
				SetStatus(message.empty() ? ("created " + created) : message, false);
				RefreshDiskScripts(true);
			}
			else
			{
				SetStatus(message.empty() ? std::string("create failed") : message, true);
			}
		}
		Wui::Label(ctx, { rect.X + 136.0f, y + 4.0f },
			Wui::Tr("panel.scripts.new.hint",
				"disk scripts; New creates one under scripts/systems/ (auto-loaded on play)"),
			theme.TextMuted, 12.0f);
		y += 30.0f;

		const auto drawStatusLine = [&]()
		{
			const Wui::WuiRect statusRect { rect.X + 8.0f, rect.Y + rect.H - 22.0f, rect.W - 16.0f, 20.0f };
			const std::string status = m_Status.empty() ? std::string("idle") : m_Status;
			RegisterReadonlyNode(Wui::HashId("scripts.status"), "status", "scripts status", status, statusRect);
			Wui::Label(ctx, { statusRect.X + 2.0f, statusRect.Y + 3.0f },
				TruncateUtf8(status, 150), m_StatusIsError ? theme.Accent : theme.TextMuted, 12.0f);
		};

		if (!m_HasProject)
		{
			const Wui::WuiRect emptyRect { rect.X + 8.0f, y, std::max(0.0f, rect.W - 16.0f),
				std::max(0.0f, rect.Y + rect.H - kStatusReserve - y - 8.0f) };
			(void)Wui::EmptyState(ctx, emptyRect, std::string(),
				Wui::Tr("panel.scripts.project_sources.no_project.title", "No project open"),
				Wui::Tr("panel.scripts.project_sources.no_project",
					"No project is open — open or create one in the launcher; its C++ sources show up here."),
				std::string(), 0, theme);
			drawStatusLine();
			return;
		}

		if (m_ProjectSources.empty() && m_DiskScripts.empty())
		{
			const Wui::WuiRect emptyRect { rect.X + 8.0f, y, std::max(0.0f, rect.W - 16.0f),
				std::max(0.0f, rect.Y + rect.H - kStatusReserve - y - 8.0f) };
			(void)Wui::EmptyState(ctx, emptyRect, std::string(),
				Wui::Tr("panel.scripts.empty.title", "No scripts yet"),
				Wui::Tr("panel.scripts.empty.hint",
					"Use File ▶ New Lua … for a Luau system under scripts/systems/, or File ▶ New C++ … "
					"to add C++ sources under <project>/src/."),
				std::string(), 0, theme);
			drawStatusLine();
			return;
		}

		const float listBottom = rect.Y + rect.H - kStatusReserve;

		y += kSectionGap;
		const std::string projectHeader = Wui::TrFormat("panel.scripts.project_sources.header",
			"C++ Sources ({count})", { { "count", std::to_string(m_ProjectSources.size()) } });
		const Wui::WuiRect projectHeaderRect { rect.X + 8.0f, y, rect.W - 16.0f, 20.0f };
		bool projectOpen = !m_ProjectSourcesCollapsed;
		if (Wui::CollapsibleHeader(ctx, Wui::HashId("panel.scripts.project_sources.header"),
			projectHeaderRect, projectHeader, projectOpen, theme, std::string(), std::string(),
			Wui::Tr("panel.scripts.project_sources.fold_tooltip",
				"Collapse/expand this project's C++ sources; Open in VS always uses the external Visual Studio.")))
		{
			m_ProjectSourcesCollapsed = !projectOpen;
		}
		if (NowSeconds() < m_ProjectSourcesHighlightUntil)
			Wui::HighlightOutline(ctx, projectHeaderRect, theme.Accent, 3.0f, 2.0f);
		y += kDiskHeaderHeight;

		if (!m_ProjectSourcesCollapsed)
		{
			const std::filesystem::path projectRoot = World::Paths::ProjectDir();
			const std::string sourceRoot = projectRoot.empty()
				? std::string("<project>/src") : (projectRoot / "src").generic_u8string();
			const Wui::WuiRect entryRect { rect.X + 8.0f, y, rect.W - 16.0f, kProjectRowHeight + 4.0f };
			const std::string entryLabel = Wui::Tr("panel.scripts.project_sources.open_in_browser",
				"Open Project C++ in Content Browser");
			if (Wui::Button(ctx, Wui::HashId("scripts.project_sources.open_in_browser"), entryRect,
					entryLabel, theme))
			{
				if (!host.FocusContentBrowserProjectSources())
					SetStatus(Wui::Tr("panel.scripts.project_sources.open_in_browser.unavailable",
						"Open or create a project first — project C++ lives in <project>/src."), true);
				else
					SetStatus(Wui::Tr("panel.scripts.project_sources.open_in_browser.done",
						"Content Browser switched to Project C++: ") + sourceRoot, false);
			}
			y += kProjectRowHeight + 6.0f;
			if (m_ProjectSources.empty())
			{
				Wui::Label(ctx, { rect.X + 12.0f, y + 1.0f },
					TruncateUtf8(Wui::Tr("panel.scripts.project_sources.empty",
						"No C++ sources yet — use File ▶ New C++ … or drop files into <project>/src/."), 110),
					theme.TextMuted, 12.0f);
				Wui::Label(ctx, { rect.X + 12.0f, y + kProjectRowHeight + 1.0f },
					TruncateUtf8(sourceRoot, 110), theme.TextMuted, 11.0f);
				y += kProjectRowHeight * 2.0f;
			}
			else
			{
				Wui::Label(ctx, { rect.X + 12.0f, y + 1.0f },
					TruncateUtf8(sourceRoot, 110), theme.TextMuted, 11.0f);
				y += 16.0f;
			}
		}

		y += kSectionGap;
		const std::string diskHeader = "Disk Scripts (" + std::to_string(m_DiskScripts.size()) + ")";
		Wui::SectionHeader(ctx, { rect.X + 8.0f, y, rect.W - 16.0f, 20.0f }, diskHeader, theme.Accent, theme);
		y += kDiskHeaderHeight;

		const std::size_t maxDiskRows = std::max<std::size_t>(1,
			static_cast<std::size_t>(std::max(0.0f, listBottom - y) / kDiskRowHeight));
		const std::size_t visibleDiskRows = std::min(m_DiskScripts.size(), maxDiskRows);
		std::size_t drawnDiskRows = 0;
		for (std::size_t index = 0; index < visibleDiskRows; ++index)
		{
			if (y + kDiskRowHeight > listBottom + 0.5f)
				break;
			const DiskScript& script = m_DiskScripts[index];
			const Wui::WuiRect rowRect { rect.X + 8.0f, y, rect.W - 16.0f, kDiskRowHeight - 2.0f };
			const bool selected = script.LogicalPath == m_SelectedDisk;
			Wui::PanelBackground(ctx, rowRect, selected ? theme.ButtonHover : theme.PanelHeader);
			RegisterReadonlyNode(Wui::HashId(("scripts.disk." + std::to_string(index)).c_str()),
				"list-item", script.LogicalPath, script.DiskPath.string(), rowRect);
			Wui::Label(ctx, { rowRect.X + 8.0f, rowRect.Y + 3.0f },
				TruncateUtf8(script.LogicalPath, 76), selected ? theme.Accent : theme.Text, 12.0f);

			const Wui::WuiRect externalRect {
				rowRect.X + rowRect.W - 70.0f, rowRect.Y + 1.0f, 66.0f, 20.0f };
			const Wui::WuiRect openRect {
				externalRect.X - 102.0f, rowRect.Y + 1.0f, 96.0f, 20.0f };
			if (Wui::Button(ctx, Wui::HashId(("scripts.open." + std::to_string(index)).c_str()),
				openRect, Wui::Tr("panel.scripts.open_in_engine", "Open in Editor"), theme))
			{
				host.OpenScriptEditor(script.LogicalPath);
				SetStatus("open in editor: " + script.LogicalPath, false);
			}
			if (Wui::Button(ctx, Wui::HashId(("scripts.external." + std::to_string(index)).c_str()),
				externalRect, "External", theme))
			{
				std::string message;
				const bool ok = host.ScriptsOpenExternal(script.LogicalPath, &message);
				SetStatus("external: " + (message.empty() ? (ok ? std::string("ok") : std::string("failed")) : message), !ok);
			}
			y += kDiskRowHeight;
			++drawnDiskRows;
		}
		if (m_DiskScripts.size() > drawnDiskRows)
		{
			Wui::Label(ctx, { rect.X + 12.0f, y }, "+" + std::to_string(m_DiskScripts.size() - drawnDiskRows)
				+ " more disk script(s); enlarge the window to see them", theme.TextMuted, 12.0f);
			y += 16.0f;
		}

		drawStatusLine();
	}
}
