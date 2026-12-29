#include "wldpch.h"
#include "WUI/Panels/LevelPanel.h"

#include "World/Asset/ProjectManifest.h"
#include "World/Core/Application.h"
#include "World/Level/Authoring/LevelCatalog.h"
#include "World/Level/Authoring/LevelPackage.h"
#include "World/WUI/WuiLocalization.h"
#include "World/WUI/WuiWidgets.h"
#include "World/WUI/Widgets/WuiChrome.h"
#include <algorithm>
#include <cctype>
#include <cmath>

namespace World
{
	namespace
	{
		bool IsValidLevelId(const std::string& id)
		{
			return !id.empty() && id != "." && id != ".."
				&& id.find_first_of("/\\") == std::string::npos;
		}
	}

	void LevelPanel::EnsureLoaded()
	{
		if (m_Loaded)
			return;
		m_Loaded = true;
		Reload();
	}

	void LevelPanel::Reload()
	{
		m_Levels.clear();
		m_ContentRoot.clear();
		m_ScenesDirDisplay.clear();
		m_StartScene.clear();
		m_StartSceneStem.clear();
		m_ManifestRenderer.clear();
		m_ManifestContentRoot.clear();
		m_RenameId.clear();
		m_RowError.clear();
		m_ComboItems.clear();
		m_RowCache.clear();
		m_FilteredIndices.clear();
		m_FilterDirty = true;
		m_OpenDocCacheValid = false;

		std::filesystem::path manifestPath;
		if (!World::Asset::ProjectManifest::Locate(std::filesystem::current_path(), &manifestPath))
			return;

		std::string error;
		World::Asset::ProjectManifest manifest;
		if (!World::Asset::ProjectManifest::Load(manifestPath, &manifest, &error))
			return;
		m_ContentRoot = manifest.ResolveContentRoot(manifestPath);
		m_ScenesDirDisplay = (m_ContentRoot / Level::LevelPackage::ScenesDirName).string();
		m_ManifestRenderer = manifest.Renderer;
		m_ManifestContentRoot = manifest.ContentRoot.generic_string();
		m_StartScene = manifest.StartScene;
		m_StartSceneStem = m_StartScene.empty() ? std::string() : std::filesystem::path(m_StartScene).stem().string();

		m_Levels = Level::LevelCatalog::Discover(m_ContentRoot);
		RebuildDisplayCaches();
		RebuildFilterCache();
	}

	void LevelPanel::RebuildDisplayCaches()
	{
		m_ComboItems.clear();
		m_ComboItems.reserve(m_Levels.size());
		m_RowCache.clear();
		m_RowCache.reserve(m_Levels.size());

		auto toLowerCopy = [](const std::string& source)
		{
			std::string result = source;
			std::transform(result.begin(), result.end(), result.begin(),
				[](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
			return result;
		};

		for (const Level::LevelInfo& level : m_Levels)
		{
			const std::string title = level.DisplayName.empty()
				? level.Id
				: (level.DisplayName + "  (" + level.Id + ")");
			m_ComboItems.push_back(title);

			CachedRowDisplay row;
			row.FullTitle = title;
			row.FullPath = std::string(Level::LevelPackage::ScenesDirName) + "/" + level.Id
				+ Level::LevelPackage::EntryExtension;
			row.TooltipText = row.FullTitle + "\n" + row.FullPath + "\n(Double-click to open)";
			row.LowerId = toLowerCopy(level.Id);
			row.LowerName = toLowerCopy(level.DisplayName);
			m_RowCache.push_back(std::move(row));
		}
		m_OpenDocCacheValid = false;
	}

	void LevelPanel::RebuildFilterCache()
	{
		m_FilteredIndices.clear();
		m_CachedSearchFilter = m_SearchFilter;
		m_FilterDirty = false;

		std::string lowerFilter = m_SearchFilter;
		std::transform(lowerFilter.begin(), lowerFilter.end(), lowerFilter.begin(),
			[](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });

		m_FilteredIndices.reserve(m_Levels.size());
		for (size_t index = 0; index < m_Levels.size(); ++index)
		{
			if (lowerFilter.empty()
				|| m_RowCache[index].LowerId.find(lowerFilter) != std::string::npos
				|| m_RowCache[index].LowerName.find(lowerFilter) != std::string::npos)
			{
				m_FilteredIndices.push_back(index);
			}
		}
	}

	bool LevelPanel::IsCurrentStartScene(const std::string& id) const
	{
		if (m_StartScene.empty())
			return false;
		if (m_StartScene == id || m_StartScene == std::string(Level::LevelPackage::LevelsDirName) + "/" + id)
			return true;
		return m_StartSceneStem == id;
	}

	bool LevelPanel::RenameLevel(PanelHost& host, const std::string& oldId, const std::string& newId,
		std::string* error)
	{
		const auto fail = [error](const std::string& reason)
		{
			if (error) *error = reason;
			return false;
		};

		if (!IsValidLevelId(newId))
			return fail(Wui::Tr("panel.levels.name_invalid", "Level name cannot contain a path separator."));
		if (newId == oldId)
			return true;

		const std::filesystem::path oldEntry = Level::LevelCatalog::EntryPathFor(m_ContentRoot, oldId);
		const std::filesystem::path newEntry = Level::LevelCatalog::EntryPathFor(m_ContentRoot, newId);
		const std::filesystem::path oldContent = m_ContentRoot / Level::LevelPackage::LevelsDirName / oldId;
		const std::filesystem::path newContent = m_ContentRoot / Level::LevelPackage::LevelsDirName / newId;

		std::error_code ec;
		if (std::filesystem::exists(newEntry, ec))
			return fail("A level with that name already exists.");
		if (std::filesystem::exists(newContent, ec))
			return fail("The target content directory already exists.");

		std::filesystem::rename(oldEntry, newEntry, ec);
		if (ec)
			return fail("Cannot rename the level entry: " + ec.message());
		if (std::filesystem::is_directory(oldContent, ec))
		{
			std::filesystem::rename(oldContent, newContent, ec);
			if (ec)
			{
				std::error_code rollback;
				std::filesystem::rename(newEntry, oldEntry, rollback);
				return fail("Cannot rename the level content directory: " + ec.message()
					+ (rollback ? " (the entry file was rolled back)" : " (rollback also failed)"));
			}
		}

		Level::LevelPackage package;
		std::string manifestError;
		if (package.LoadEntry(newEntry, &manifestError))
		{
			package.SetId(newId);
			if (!package.SaveEntry(&manifestError))
				WLD_CORE_WARN("LevelPanel: level '{0}' renamed, but its entry Id could not be rewritten: {1}",
					newId, manifestError);
		}
		else
		{
			WLD_CORE_WARN("LevelPanel: renamed level '{0}' could not be reopened: {1}", newId, manifestError);
		}

		if (IsCurrentStartScene(oldId))
		{
			const std::string newStart = std::string(Level::LevelPackage::ScenesDirName) + "/" + newId
				+ Level::LevelPackage::EntryExtension;
			std::string message;
			if (!host.SaveProjectStartupSettings(m_ManifestRenderer, newStart, m_ManifestContentRoot, &message))
				WLD_CORE_WARN("LevelPanel: start_scene could not be updated after rename: {0}", message);
			else
			{
				m_StartScene = newStart;
				m_StartSceneStem = std::filesystem::path(m_StartScene).stem().string();
			}
		}

		const std::string openLogical = host.GetOpenDocumentPath();
		if (!openLogical.empty() && std::filesystem::path(openLogical).stem().string() == oldId)
			host.OpenScene(newEntry);

		m_RenameId.clear();
		Reload();
		return true;
	}

	bool LevelPanel::DeleteLevel(PanelHost& host, const std::string& id, std::string* error)
	{
		if (IsCurrentStartScene(id))
		{
			if (error) *error = "This is the project's start scene; point start_scene at another level first.";
			return false;
		}
		const std::string openLogical = host.GetOpenDocumentPath();
		if (!openLogical.empty() && std::filesystem::path(openLogical).stem().string() == id)
		{
			if (error) *error = "This level is open in the editor; open another level before deleting it.";
			return false;
		}

		const std::filesystem::path entry = Level::LevelCatalog::EntryPathFor(m_ContentRoot, id);
		const std::filesystem::path content = m_ContentRoot / Level::LevelPackage::LevelsDirName / id;

		std::error_code ec;
		if (std::filesystem::is_directory(content, ec))
		{
			std::filesystem::remove_all(content, ec);
			if (ec)
			{
				if (error) *error = "Cannot delete the level content directory: " + ec.message();
				return false;
			}
		}
		if (std::filesystem::exists(entry, ec))
		{
			std::filesystem::remove(entry, ec);
			if (ec)
			{
				if (error) *error = "Cannot delete the level entry file: " + ec.message();
				return false;
			}
		}

		Reload();
		return true;
	}

	void LevelPanel::OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host)
	{
		const Wui::WuiTheme& theme = host.Theme();
		EnsureLoaded();

		enum class RowAction { None, Open, Delete, RenameCommit };
		RowAction pendingAction = RowAction::None;
		std::string pendingId;
		std::string pendingNewId;

		float y = rect.Y + 8.0f;
		Label(ctx, { rect.X + 10.0f, y }, "Levels", theme.Text, 15.0f);
		y += 24.0f;

		if (m_ContentRoot.empty())
		{
			Label(ctx, { rect.X + 10.0f, y },
				Wui::Tr("panel.levels.not_found", "No project manifest; cannot locate levels."),
				theme.TextMuted, 13.0f);
			return;
		}

		{
			const float rowY = y;
			const Wui::WuiRect nameRect { rect.X + 8.0f, rowY, rect.W - 16.0f - 76.0f, 22.0f };
			Wui::TextFieldA11y nameA11y;
			nameA11y.Label = "New level name";
			nameA11y.Placeholder = "NewLevel";
			Wui::TextField(ctx, Wui::HashId("level.new.name"), nameRect, m_NewLevelName, theme, nullptr, &nameA11y);

			if (Button(ctx, Wui::HashId("level.new.create"),
				{ nameRect.X + nameRect.W + 4.0f, rowY, 68.0f, 22.0f }, "Create", theme))
			{
				m_NewLevelError.clear();
				m_RowError.clear();
				const std::string name = m_NewLevelName;
				if (!IsValidLevelId(name))
				{
					m_NewLevelError = Wui::Tr("panel.levels.name_invalid",
						"Level name cannot contain a path separator.");
				}
				else
				{
					const std::filesystem::path entryPath = Level::LevelCatalog::EntryPathFor(m_ContentRoot, name);
					std::string createError;
					WorldContext* context = Application::HasInstance()
						? &Application::Get().GetContext() : nullptr;
					if (context && Level::LevelPackage::CreateEmpty(*context, entryPath, name, &createError))
					{
						Reload();
					}
					else
					{
						m_NewLevelError = createError;
						WLD_CORE_ERROR("LevelPanel: creating level '{0}' failed: {1}", name, createError);
					}
				}
			}
			y += 26.0f;
			if (!m_NewLevelError.empty())
			{
				Label(ctx, { rect.X + 10.0f, y }, m_NewLevelError, theme.Danger, 12.0f);
				y += 18.0f;
			}
		}

		const std::string openDocNow = host.GetOpenDocumentPath();
		if (!m_OpenDocCacheValid || openDocNow != m_CachedOpenDocPath)
		{
			m_CachedOpenDocPath = openDocNow;
			m_CachedOpenDocId = openDocNow.empty() ? std::string() : std::filesystem::path(openDocNow).stem().string();
			m_CachedOpenLevelIndex = -1;
			for (size_t index = 0; index < m_Levels.size(); ++index)
			{
				if (m_Levels[index].Id == m_CachedOpenDocId)
				{
					m_CachedOpenLevelIndex = static_cast<int>(index);
					break;
				}
			}
			m_OpenDocCacheValid = true;
		}

		{
			const Wui::WuiRect comboRect { rect.X + 8.0f, y, rect.W - 16.0f, 22.0f };
			const std::string comboDisplayText = m_CachedOpenLevelIndex >= 0
				? ("Current: " + m_Levels[static_cast<size_t>(m_CachedOpenLevelIndex)].Id)
				: "Select Level to open...";
			int selectedIdx = m_CachedOpenLevelIndex;
			if (Wui::Combo(ctx, Wui::HashId("level.quick.combo"), comboRect, "", m_ComboItems, selectedIdx, theme, comboDisplayText))
			{
				if (selectedIdx >= 0 && selectedIdx < static_cast<int>(m_Levels.size()))
				{
					pendingAction = RowAction::Open;
					pendingId = m_Levels[selectedIdx].Id;
				}
			}
			Wui::Tooltip(ctx, comboRect, "(Quick switch level dropdown)");
			y += 26.0f;
		}

		{
			const Wui::WuiRect searchRect { rect.X + 8.0f, y, rect.W - 16.0f, 22.0f };
			Wui::TextFieldA11y searchA11y;
			searchA11y.Label = "Filter levels";
			searchA11y.Placeholder = "Search levels...";
			Wui::TextField(ctx, Wui::HashId("level.search.filter"), searchRect, m_SearchFilter, theme, nullptr, &searchA11y);
			y += 26.0f;
		}

		if (m_Levels.empty())
		{
			Label(ctx, { rect.X + 10.0f, y },
				Wui::Tr("panel.levels.empty",
					"No levels yet. A level is an entry file under scenes/ plus its content under levels/."),
				theme.TextMuted, 13.0f);
			return;
		}

		if (m_FilterDirty || m_SearchFilter != m_CachedSearchFilter)
			RebuildFilterCache();

		const float footerH = 22.0f;
		const float listTopY = y;
		const float listBottomY = rect.Y + rect.H - footerH - 4.0f;
		const float listH = std::max(40.0f, listBottomY - listTopY);
		const Wui::WuiRect listRect { rect.X + 4.0f, listTopY, rect.W - 8.0f, listH };

		constexpr float rowH = 46.0f;
		constexpr float rowGap = 4.0f;
		const float totalContentHeight = static_cast<float>(m_FilteredIndices.size()) * (rowH + rowGap) + 40.0f;
		const bool hasScrollbar = totalContentHeight > listH;
		constexpr float scrollbarWidth = 10.0f;
		const float rowWidth = hasScrollbar ? (listRect.W - scrollbarWidth - 4.0f) : (listRect.W - 4.0f);

		if (m_FilteredIndices.empty() && !m_SearchFilter.empty())
		{
			Label(ctx, { rect.X + 10.0f, y + 8.0f },
				Wui::Tr("panel.levels.no_match", "No matching levels found."), theme.TextMuted, 13.0f);
		}
		else
		{
			Wui::BeginScrollArea(ctx, listRect, totalContentHeight, m_ScrollY, theme, Wui::HashId("level.scrollarea"));
			const float uiScale = Wui::UiScale();

			for (size_t index = 0; index < m_FilteredIndices.size(); ++index)
			{
				const size_t levelIndex = m_FilteredIndices[index];
				const Level::LevelInfo& level = m_Levels[levelIndex];
				CachedRowDisplay& rowCache = m_RowCache[levelIndex];
				const float rowY = listRect.Y + 2.0f + static_cast<float>(index) * (rowH + rowGap) - m_ScrollY;
				const Wui::WuiRect row { listRect.X + 2.0f, rowY, rowWidth, rowH };

				if (row.Y + row.H < listRect.Y || row.Y > listRect.Y + listRect.H)
					continue;

				const bool isHovered = ctx.IsHovered(row);
				const bool isCurrentOpen = (level.Id == m_CachedOpenDocId) || IsCurrentStartScene(level.Id);

				const Wui::WuiColor rowBg = isCurrentOpen
					? (isHovered ? theme.PanelBg : theme.PanelHeader)
					: (isHovered ? theme.ButtonHover : theme.PanelHeader);
				Wui::PanelBackground(ctx, row, rowBg, 2.0f);
				if (isCurrentOpen)
				{
					Wui::PanelBackground(ctx, { row.X, row.Y, 3.0f, row.H }, theme.Accent, 1.0f);
				}

				if (ctx.IsDoubleClicked(row) && m_RenameId != level.Id)
				{
					pendingAction = RowAction::Open;
					pendingId = level.Id;
				}

				const float right = row.X + row.W - 6.0f;
				const float buttonZoneW = 132.0f;
				const float maxTextWidth = std::max(30.0f, row.W - buttonZoneW - 14.0f);

				if (std::abs(rowCache.CachedMaxTextWidth - maxTextWidth) > 0.5f || rowCache.CachedUiScale != uiScale)
				{
					rowCache.ShownTitle = Wui::EllipsizeMiddleToWidth(ctx, rowCache.FullTitle, maxTextWidth, 13.0f);
					rowCache.ShownPath = Wui::EllipsizeMiddleToWidth(ctx, rowCache.FullPath, maxTextWidth, 11.0f);
					rowCache.CachedMaxTextWidth = maxTextWidth;
					rowCache.CachedUiScale = uiScale;
				}

				Label(ctx, { row.X + 8.0f, row.Y + 4.0f },
					rowCache.ShownTitle, isCurrentOpen ? theme.TextBright : theme.Text, 13.0f);

				Label(ctx, { row.X + 8.0f, row.Y + 22.0f },
					rowCache.ShownPath, theme.TextMuted, 11.0f);

				if (isHovered && m_RenameId != level.Id)
				{
					Wui::Tooltip(ctx, row, rowCache.TooltipText);
				}

				if (m_RenameId == level.Id)
				{
					const float fieldWidth = std::clamp(row.W - 120.0f, 60.0f, 160.0f);
					const Wui::WuiRect field { row.X + 6.0f, row.Y + row.H - 26.0f, fieldWidth, 22.0f };
					Wui::TextFieldA11y renameA11y;
					renameA11y.Label = "Rename level to";
					Wui::TextField(ctx, Wui::HashId(("level.rename.field." + level.Id).c_str()), field,
						m_RenameText, theme, nullptr, &renameA11y);
					if (Button(ctx, Wui::HashId(("level.rename.ok." + level.Id).c_str()),
						{ field.X + field.W + 4.0f, field.Y, 44.0f, 22.0f }, "OK", theme))
					{
						pendingAction = RowAction::RenameCommit;
						pendingId = level.Id;
						pendingNewId = m_RenameText;
					}
					if (Button(ctx, Wui::HashId(("level.rename.cancel." + level.Id).c_str()),
						{ field.X + field.W + 52.0f, field.Y, 56.0f, 22.0f }, "Cancel", theme))
						m_RenameId.clear();
				}
				else
				{
					if (Button(ctx, Wui::HashId(("level.open." + level.Id).c_str()),
						{ right - 60.0f, row.Y + 2.0f, 60.0f, 20.0f }, "Open", theme))
					{
						pendingAction = RowAction::Open;
						pendingId = level.Id;
					}
					if (Button(ctx, Wui::HashId(("level.rename." + level.Id).c_str()),
						{ right - 126.0f, row.Y + 2.0f, 62.0f, 20.0f }, "Rename", theme))
					{
						m_RenameId = level.Id;
						m_RenameText = level.Id;
						m_RowError.clear();
					}
					if (Button(ctx, Wui::HashId(("level.delete." + level.Id).c_str()),
						{ right - 126.0f, row.Y + 24.0f, 62.0f, 20.0f }, "Delete", theme))
					{
						pendingAction = RowAction::Delete;
						pendingId = level.Id;
					}
				}
			}

			Wui::EndScrollArea(ctx);

			if (hasScrollbar)
			{
				const Wui::WuiRect scrollbarRect { listRect.X + listRect.W - scrollbarWidth, listRect.Y, scrollbarWidth, listRect.H };
				Wui::ScrollBar(ctx, Wui::HashId("level.scrollbar"), scrollbarRect, totalContentHeight, listRect.H, m_ScrollY, theme, false);
			}
		}

		if (pendingAction != RowAction::None)
		{
			m_RowError.clear();
			m_NewLevelError.clear();
			std::string actionError;
			switch (pendingAction)
			{
			case RowAction::Open:
				if (const Level::LevelInfo* info = Level::LevelCatalog::Find(m_Levels, pendingId))
					host.OpenScene(info->EntryPath);
				break;
			case RowAction::RenameCommit:
				if (!RenameLevel(host, pendingId, pendingNewId, &actionError))
					m_RowError = actionError;
				break;
			case RowAction::Delete:
				if (!DeleteLevel(host, pendingId, &actionError))
					m_RowError = actionError;
				break;
			case RowAction::None:
				break;
			}
		}

		if (!m_RowError.empty())
		{
			Label(ctx, { rect.X + 10.0f, rect.Y + rect.H - footerH - 18.0f }, m_RowError, theme.Danger, 12.0f);
		}

		Label(ctx, { rect.X + 10.0f, rect.Y + rect.H - 18.0f },
			m_ScenesDirDisplay, theme.TextMuted, 11.0f);
	}
}


