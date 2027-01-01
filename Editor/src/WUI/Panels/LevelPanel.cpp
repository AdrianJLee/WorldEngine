#include "wldpch.h"
#include "WUI/Panels/LevelPanel.h"

#include "World/Asset/ProjectManifest.h"
#include "World/Core/Application.h"
#include "World/Core/UUID.h"
#include "World/Utils/Paths.h"
#ifdef _WIN32
#include <Windows.h>
#endif
#include "World/WUI/Widgets/WuiModal.h"
#include "World/Level/Authoring/LevelCatalog.h"
#include "World/Level/Authoring/LevelPackage.h"
#include "World/WUI/WuiLocalization.h"
#include "World/WUI/WuiWidgets.h"
#include "World/WUI/Widgets/WuiChrome.h"
#include <algorithm>
#include <cctype>
#include <cmath>
#include <fstream>
#include <yaml-cpp/yaml.h>

namespace World
{
	namespace
	{
		namespace fs = std::filesystem;

		std::string LevelText(const char* zh, const char* en)
		{
			return Wui::GetLanguage().rfind("zh", 0) == 0 ? zh : en;
		}

		bool IsValidLevelId(const std::string& id)
		{
			return !id.empty() && id.back() != '.' && id.back() != ' '
				&& id.find_first_of("/\\:*?\"<>|") == std::string::npos
				&& std::none_of(id.begin(), id.end(), [](unsigned char c) { return c < 32; });
		}

		bool SameLevel(const std::string& left, const std::string& right)
		{
			if (left.empty() || right.empty()) return false;
#ifdef _WIN32
			return CompareStringOrdinal(fs::u8path(left).c_str(), -1, fs::u8path(right).c_str(), -1, TRUE) == CSTR_EQUAL;
#else
			return left == right;
#endif
		}

		std::string LevelIdOf(const std::string& path)
		{
			const auto file = fs::u8path(path).filename();
			return (SameLevel(file.extension().u8string(), Level::LevelPackage::EntryExtension)
				? file.stem() : file).u8string();
		}

		// Check every existing ancestor before reading or creating anything. Comparing
		// canonical paths under a redirected recovery root would trust that redirect.
		bool ProjectPath(const fs::path& path)
		{
			const auto& project = Paths::ProjectDir();
			if (project.empty() || path.empty()) return false;
			const auto relative = path.lexically_normal().lexically_relative(project);
			if (relative.empty() || relative.is_absolute() || *relative.begin() == "..") return false;
			auto current = project;
			auto part = relative.begin();
			for (;;)
			{
#ifdef _WIN32
				const DWORD attributes = GetFileAttributesW(current.c_str());
				if (attributes == INVALID_FILE_ATTRIBUTES)
				{
					const auto code = GetLastError();
					return current != project && (code == ERROR_FILE_NOT_FOUND || code == ERROR_PATH_NOT_FOUND);
				}
				if (attributes & FILE_ATTRIBUTE_REPARSE_POINT) return false;
#else
				std::error_code ec;
				auto status = fs::symlink_status(current, ec);
				if (ec) return current != project && ec == std::errc::no_such_file_or_directory;
				if (fs::is_symlink(status)) return false;
#endif
				if (part == relative.end()) return true;
				current /= *part++;
			}
		}

		bool LevelPaths(const fs::path& root, const std::string& id)
		{
			if (!IsValidLevelId(id)) return false;
			const auto entry = Level::LevelCatalog::EntryPathFor(root, id);
			auto journal = entry;
			journal += ".saving";
			std::error_code ec;
			return ProjectPath(entry) && ProjectPath(root / Level::LevelPackage::LevelsDirName / id / "entities")
				&& ProjectPath(journal) && !fs::exists(journal, ec) && !ec;
		}

		bool ReadProject(const fs::path& content, fs::path& path, Asset::ProjectManifest& manifest, std::string* error)
		{
			if (Asset::ProjectManifest::Locate(Paths::ProjectDir(), &path) && ProjectPath(path)
				&& Asset::ProjectManifest::Load(path, &manifest, error)
				&& manifest.ResolveContentRoot(path) == content && ProjectPath(content)) return true;
			if (error) *error = LevelText("项目已更改或路径包含重定向。", "Project changed or path redirected.");
			return false;
		}
		void MoveToVacantPath(const std::filesystem::path& source, const std::filesystem::path& target,
			std::error_code& ec)
		{
			if (!ProjectPath(source) || !ProjectPath(target))
			{
				ec = std::make_error_code(std::errc::permission_denied);
				return;
			}
#ifdef _WIN32
			if (!MoveFileExW(source.c_str(), target.c_str(), MOVEFILE_WRITE_THROUGH))
				ec.assign(static_cast<int>(GetLastError()), std::system_category());
			else ec.clear();
#else
			if (std::filesystem::exists(target, ec))
				ec = std::make_error_code(std::errc::file_exists);
			else if (!ec) std::filesystem::rename(source, target, ec);
#endif
		}

		// The entry is the catalog's publication point. Remove it first,
		// restore it last. A failed second move returns the first item.
		bool MoveLevelPair(const std::filesystem::path& from, const std::filesystem::path& to,
			const std::string& id, bool restoring, std::string* error)
		{
			namespace fs = std::filesystem;
			try
			{
				Level::LevelInfo level;
				if (!LevelPaths(from, id) || !LevelPaths(to, id))
					throw std::runtime_error(LevelText("关卡路径不安全或正在保存。", "Level path is unsafe or a save is pending."));
				if (!Level::LevelCatalog::Resolve(from, id, &level, error)) return false;
				const fs::path entry = Level::LevelCatalog::EntryPathFor(to, id);
				const fs::path content = to / Level::LevelPackage::LevelsDirName / id;
				if (fs::exists(entry) || fs::exists(content))
					throw std::runtime_error(LevelText("目标已存在，未覆盖。", "Destination already exists; nothing overwritten."));
				fs::create_directories(entry.parent_path());
				fs::create_directories(content.parent_path());
				if (!LevelPaths(from, id) || !LevelPaths(to, id))
					throw std::runtime_error(LevelText("关卡路径包含重定向。", "Level path is redirected."));
				const auto entryRel = entry.lexically_relative(to);
				const auto contentRel = content.lexically_relative(to);
				if (fs::canonical(level.EntryPath) != fs::canonical(from) / entryRel
					|| fs::canonical(level.ContentDir) != fs::canonical(from) / contentRel
					|| fs::weakly_canonical(entry) != fs::canonical(to) / entryRel
					|| fs::weakly_canonical(content) != fs::canonical(to) / contentRel)
					throw std::runtime_error(LevelText("关卡路径包含重定向。", "Level path is redirected."));
				const auto& first = restoring ? level.ContentDir : level.EntryPath;
				const auto& second = restoring ? level.EntryPath : level.ContentDir;
				const auto& firstDest = restoring ? content : entry;
				const auto& secondDest = restoring ? entry : content;
				std::error_code moveError;
				MoveToVacantPath(first, firstDest, moveError);
				if (moveError) throw std::system_error(moveError);
				MoveToVacantPath(second, secondDest, moveError);
				Level::LevelInfo verified;
				std::string reason;
				try
				{
					if (!moveError && Level::LevelCatalog::Resolve(to, id, &verified, &reason)) return true;
				}
				catch (const std::exception& e) { reason = e.what(); }
				std::error_code rollbackFirst, rollbackSecond;
				if (!moveError) MoveToVacantPath(secondDest, second, rollbackSecond);
				MoveToVacantPath(firstDest, first, rollbackFirst);
				if (error)
				{
					*error = moveError ? moveError.message() : reason;
					if (rollbackFirst || rollbackSecond)
						*error += LevelText(" · 回滚失败，请检查 ", " · Rollback failed. Check ")
							+ from.generic_u8string() + " / " + to.generic_u8string();
				}
			}
			catch (const std::exception& e) { if (error) *error = e.what(); }
			return false;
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
		m_Recovery.clear();
		m_RecoveryLabels.clear();
		m_RecoveryIndex = 0;
		m_ContentRoot.clear();
		m_ScenesDirDisplay.clear();
		m_StartScene.clear();
		m_StartSceneStem.clear();
		m_RenameId.clear();
		m_RowError.clear();
		m_ComboItems.clear();
		m_RowCache.clear();
		m_FilteredIndices.clear();
		m_FilterDirty = true;
		m_OpenDocCacheValid = false;

		std::filesystem::path manifestPath;
		if (!World::Asset::ProjectManifest::Locate(Paths::ProjectDir(), &manifestPath) || !ProjectPath(manifestPath))
			return;

		std::string error;
		World::Asset::ProjectManifest manifest;
		if (!World::Asset::ProjectManifest::Load(manifestPath, &manifest, &error))
			return;
		m_ContentRoot = manifest.ResolveContentRoot(manifestPath);
		if (!ProjectPath(m_ContentRoot / Level::LevelPackage::ScenesDirName)
			|| !ProjectPath(m_ContentRoot / Level::LevelPackage::LevelsDirName))
		{
			m_ContentRoot.clear();
			return;
		}
		m_ScenesDirDisplay = (m_ContentRoot / Level::LevelPackage::ScenesDirName).string();
		m_StartScene = manifest.StartScene;
		m_StartSceneStem = LevelIdOf(m_StartScene);

		m_Levels = Level::LevelCatalog::Discover(m_ContentRoot);
		const auto trash = manifestPath.parent_path() / ".worldengine" / "level-recovery";
		std::error_code ec;
		if (!ProjectPath(trash))
		{
			m_RowError = LevelText("恢复目录包含重定向，已停用。", "Recovery directory redirected. Recovery disabled.");
			RebuildDisplayCaches();
			RebuildFilterCache();
			return;
		}
		for (fs::directory_iterator it(trash, ec), end; !ec && it != end; it.increment(ec))
		{
			const auto scenes = it->path() / Level::LevelPackage::ScenesDirName;
			if (!ProjectPath(scenes)) continue;
			std::error_code scanError;
			for (fs::directory_iterator file(scenes, scanError), last; !scanError && file != last; file.increment(scanError))
			{
				if (file->path().extension() != Level::LevelPackage::EntryExtension) continue;
				const auto id = file->path().stem().string();
				Level::LevelInfo item;
				if (!LevelPaths(it->path(), id) || !Level::LevelCatalog::Resolve(it->path(), id, &item, nullptr)) continue;
				m_Recovery.push_back(item);
				m_RecoveryLabels.push_back(it->path().filename().u8string());
			}
		}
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
		return SameLevel(m_StartSceneStem, id);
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
			return fail(LevelText("无效的关卡名。", "Invalid level name."));
		if (host.IsReadOnlyMode() || SameLevel(LevelIdOf(host.GetOpenLevelPath()), oldId))
			return fail(LevelText("请先停止运行并关闭此关卡。", "Stop playback and close this level first."));
		if (newId == oldId) return true;

		namespace fs = std::filesystem;
		fs::path projectFile;
		Asset::ProjectManifest project;
		if (!ReadProject(m_ContentRoot, projectFile, project, error)) return false;
		if (!LevelPaths(m_ContentRoot, oldId) || !LevelPaths(m_ContentRoot, newId))
			return fail(LevelText("关卡路径不安全或正在保存。", "Level path is unsafe or a save is pending."));

		const auto oldEntry = Level::LevelCatalog::EntryPathFor(m_ContentRoot, oldId);
		const auto newEntry = Level::LevelCatalog::EntryPathFor(m_ContentRoot, newId);
		const auto oldContent = m_ContentRoot / Level::LevelPackage::LevelsDirName / oldId;
		const auto newContent = m_ContentRoot / Level::LevelPackage::LevelsDirName / newId;
		const bool startup = SameLevel(LevelIdOf(project.StartScene), oldId);
		const auto work = oldEntry.parent_path() / (".rename-" + std::to_string(static_cast<uint64_t>(UUID())));
		const auto staged = work / "new-entry";
		const auto previous = work / "old-entry";
		const auto stagedProject = work / "new-project";
		const auto previousProject = work / "old-project";
		std::vector<std::pair<fs::path, fs::path>> steps;
		size_t completed = 0;
		bool reserved = false;
		const auto cleanup = [&] {
			if (!reserved || !ProjectPath(work)) return;
			std::error_code ignored;
			for (const auto& file : { staged, stagedProject, previous, previousProject })
				if (ProjectPath(file)) fs::remove(file, ignored);
			fs::remove(work, ignored);
		};
		try
		{
			if (fs::exists(newEntry) || fs::exists(newContent))
				return fail(LevelText("目标关卡已存在。", "The destination level already exists."));
			Level::LevelInfo level;
			if (!Level::LevelCatalog::Resolve(m_ContentRoot, oldId, &level, error)) return false;
			const auto writable = [](const fs::path& file) {
				const auto permissions = fs::status(file).permissions();
				return permissions != fs::perms::unknown && (permissions & fs::perms::owner_write) != fs::perms::none;
			};
			if (!writable(oldEntry) || (startup && !writable(projectFile)))
				return fail(LevelText("关卡入口或项目清单为只读。", "The level entry or project manifest is read-only."));

			// Generate and reload the new metadata before taking the original pair offline.
			// Preserve unknown YAML fields and keep the exact original bytes for rollback.
			const auto version = Level::LevelPackage::DiskVersion(oldEntry);
			const auto projectVersion = Level::LevelPackage::DiskVersion(projectFile);
			if (version == "unreadable" || projectVersion == "unreadable" || !ProjectPath(work)
				|| !fs::create_directory(work))
				return fail(LevelText("无法准备改名。", "Cannot stage the rename."));
			reserved = true;
			std::ifstream input(oldEntry, std::ios::binary);
			auto metadata = YAML::Load(input);
			input.close();
			if (!metadata.IsMap()) throw std::runtime_error("Invalid level manifest");
			metadata["Id"] = newId;
			if (metadata["Name"] && metadata["Name"].as<std::string>() == oldId) metadata["Name"] = newId;
			std::ofstream output(staged, std::ios::binary);
			output << YAML::Dump(metadata);
			output.close();
			Level::LevelPackage check;
			std::string reason;
			if (!output || !check.LoadEntry(staged, &reason) || check.GetId() != newId)
				throw std::runtime_error("Failed to verify the renamed entry. " + reason);
			steps = { { oldEntry, previous }, { oldContent, newContent }, { staged, newEntry } };
			if (startup)
			{
				project.StartScene = std::string(Level::LevelPackage::ScenesDirName) + "/" + newId
					+ Level::LevelPackage::EntryExtension;
				fs::copy_file(projectFile, stagedProject);
				Asset::ProjectManifest reloaded;
				if (!Asset::ProjectManifest::Save(stagedProject, project, &reason)
					|| !Asset::ProjectManifest::Load(stagedProject, &reloaded, &reason)
					|| reloaded.StartScene != project.StartScene || reloaded.ContentRoot != project.ContentRoot)
					throw std::runtime_error("Failed to verify the updated start scene. " + reason);
				steps.emplace_back(projectFile, previousProject);
				steps.emplace_back(stagedProject, projectFile);
			}
			if (!LevelPaths(m_ContentRoot, oldId) || !LevelPaths(m_ContentRoot, newId)
				|| !ProjectPath(projectFile) || version != Level::LevelPackage::DiskVersion(oldEntry)
				|| projectVersion != Level::LevelPackage::DiskVersion(projectFile))
				throw std::runtime_error("The project or level changed during rename.");
			for (const auto& step : steps)
			{
				std::error_code ec;
				MoveToVacantPath(step.first, step.second, ec);
				if (ec) throw std::system_error(ec);
				++completed;
			}
			if (!Level::LevelCatalog::Resolve(m_ContentRoot, newId, &level, &reason))
				throw std::runtime_error(reason);
		}
		catch (const std::exception& e)
		{
			while (completed)
			{
				const auto& step = steps[--completed];
				std::error_code rollback;
				MoveToVacantPath(step.second, step.first, rollback);
				if (rollback)
					return fail(std::string(e.what()) + LevelText(" · 回滚受阻，已保留备份 ", " · Rollback blocked. Backup kept at ")
						+ work.generic_u8string() + " · " + rollback.message());
			}
			cleanup();
			return fail(LevelText("改名失败，已保留原关卡。", "Rename failed. Original level kept. ") + e.what());
		}
		cleanup();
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
		if (SameLevel(LevelIdOf(host.GetOpenLevelPath()), id))
		{
			if (error) *error = LevelText("请先关闭此关卡。", "Close this level before deleting it.");
			return false;
		}

		std::filesystem::path manifestPath;
		Asset::ProjectManifest manifest;
		if (host.IsReadOnlyMode() || !ReadProject(m_ContentRoot, manifestPath, manifest, error)
			|| SameLevel(LevelIdOf(manifest.StartScene), id))
		{
			if (error) *error = LevelText("项目状态已变更或关卡受保护。", "Project changed or level protected.");
			return false;
		}
		const auto recovery = manifestPath.parent_path() / ".worldengine" / "level-recovery"
			/ (id + "-" + std::to_string(static_cast<uint64_t>(UUID())));
		if (!MoveLevelPair(m_ContentRoot, recovery, id, false, error)) return false;
		host.Notify(LevelText("关卡已移至 ", "Level moved to ") + recovery.generic_u8string());
		Reload();
		for (size_t i = 0; i < m_Recovery.size(); ++i)
			if (m_Recovery[i].EntryPath.parent_path().parent_path() == recovery)
				m_RecoveryIndex = static_cast<int>(i);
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
					if (host.IsReadOnlyMode() || !LevelPaths(m_ContentRoot, name))
						m_NewLevelError = LevelText("关卡路径不安全或不可写。", "Level path is unsafe or read-only.");
					else if (context && Level::LevelPackage::CreateEmpty(*context, entryPath, name, &createError))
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

		const std::string openDocNow = host.GetOpenLevelPath();
		if (!m_OpenDocCacheValid || openDocNow != m_CachedOpenDocPath)
		{
			m_CachedOpenDocPath = openDocNow;
			m_CachedOpenDocId = LevelIdOf(openDocNow);
			m_CachedOpenLevelIndex = -1;
			for (size_t index = 0; index < m_Levels.size(); ++index)
			{
				if (SameLevel(m_Levels[index].Id, m_CachedOpenDocId))
				{
					m_CachedOpenLevelIndex = static_cast<int>(index);
					break;
				}
			}
			m_OpenDocCacheValid = true;
		}

		{
			const auto comboRect = Wui::SelectorRect({ rect.X + 8.0f, y, rect.W - 16.0f, 24.0f },
				Wui::SelectorUse::Reference);
			const std::string comboDisplayText = m_CachedOpenLevelIndex >= 0
				? ("Current: " + m_Levels[static_cast<size_t>(m_CachedOpenLevelIndex)].Id)
				: "Select Level to open...";
			int selectedIdx = m_CachedOpenLevelIndex;
			const auto quickLabel = LevelText("快速切换关卡", "Quick switch level");
			Wui::Tooltip(ctx, comboRect, quickLabel);
			if (Wui::Combo(ctx, Wui::HashId("level.quick.combo"), comboRect, quickLabel, m_ComboItems, selectedIdx, theme, comboDisplayText))
			{
				if (selectedIdx >= 0 && selectedIdx < static_cast<int>(m_Levels.size()))
				{
					pendingAction = RowAction::Open;
					pendingId = m_Levels[selectedIdx].Id;
				}
			}
			y += 28.0f;
		}

		{
			const Wui::WuiRect searchRect { rect.X + 8.0f, y, rect.W - 16.0f, 22.0f };
			Wui::TextFieldA11y searchA11y;
			searchA11y.Label = "Filter levels";
			searchA11y.Placeholder = "Search levels...";
			Wui::TextField(ctx, Wui::HashId("level.search.filter"), searchRect, m_SearchFilter, theme, nullptr, &searchA11y);
			y += 26.0f;
		}

		if (!m_Recovery.empty())
		{
			const float available = std::max(0.f, rect.W - 16.f);
			const float restoreW = std::min(80.f, available);
			const bool stacked = available < restoreW + 4.f + 72.f;
			const auto selector = Wui::SelectorRect({rect.X + 8, y, stacked ? available : available - restoreW - 4.f, 24},
				Wui::SelectorUse::Reference);
			Wui::Combo(ctx, Wui::HashId("level.delete.versions"), selector, LevelText("已删除的版本", "Deleted version"),
				m_RecoveryLabels, m_RecoveryIndex, theme);
			const auto& item = m_Recovery.at(static_cast<size_t>(m_RecoveryIndex));
			const auto from = item.EntryPath.parent_path().parent_path();
			if (stacked) y += 28;
			const Wui::WuiRect restore {stacked ? selector.X : selector.X + selector.W + 4, y, restoreW, 24};
			if (Wui::ButtonEx(ctx, Wui::HashId("level.delete.restore"), restore, LevelText("恢复", "Restore"), theme,
				!host.IsReadOnlyMode(), false, from.generic_u8string()))
			{
				fs::path manifestPath;
				Asset::ProjectManifest manifest;
				if (ReadProject(m_ContentRoot, manifestPath, manifest, &m_RowError)
					&& MoveLevelPair(from, m_ContentRoot, item.Id, true, &m_RowError))
					Reload();
				else host.Notify(m_RowError);
			}
			y += 28;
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
				const bool open = SameLevel(level.Id, m_CachedOpenDocId);
				const bool isCurrentOpen = open || IsCurrentStartScene(level.Id);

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
					const auto unavailable = LevelText("请先停止运行并关闭此关卡，包括预制体编辑时挂起的关卡。",
						"Stop playback and close this level, including a level suspended for prefab editing.");
					if (Wui::ButtonEx(ctx, Wui::HashId(("level.rename." + level.Id).c_str()),
						{ right - 126.0f, row.Y + 2.0f, 62.0f, 20.0f }, "Rename", theme, !open && !host.IsReadOnlyMode(),
						false, open || host.IsReadOnlyMode() ? unavailable : ""))
					{
						m_RenameId = level.Id;
						m_RenameText = level.Id;
						m_RowError.clear();
					}
					if (Wui::ButtonEx(ctx, Wui::HashId(("level.delete." + level.Id).c_str()),
						{ right - 126.0f, row.Y + 24.0f, 62.0f, 20.0f }, "Delete", theme, !isCurrentOpen && !host.IsReadOnlyMode(),
						false, IsCurrentStartScene(level.Id) ? LevelText("请先更换启动关卡。", "Change the startup level first.")
							: open || host.IsReadOnlyMode() ? unavailable : ""))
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
				if (IsCurrentStartScene(pendingId) || SameLevel(pendingId, m_CachedOpenDocId) || host.IsReadOnlyMode())
					m_RowError = LevelText("启动关卡和当前关卡不可删除，运行时请先停止。", "Cannot delete a start or open level. Stop playback first.");
				else
				{
					m_DeleteId = pendingId;
					ctx.SetModal(Wui::HashId("level.delete.confirm"));
					ctx.SetFocus(Wui::HashId("level.delete.cancel"));
				}
				break;
			case RowAction::None:
				break;
			}
		}

		if (!m_DeleteId.empty())
		{
			Wui::ModalFrameDesc descriptor;
			descriptor.Id = Wui::HashId("level.delete.confirm");
			descriptor.Title = LevelText("将关卡移至恢复目录", "Move level to recovery");
			descriptor.Size = { 560, 208 };
			bool escape = false;
			Wui::WuiRect frame;
			if (Wui::BeginModalFrame(ctx, descriptor, &frame, &escape, theme))
			{
				const auto entry = Level::LevelCatalog::EntryPathFor(m_ContentRoot, m_DeleteId);
				const auto entities = m_ContentRoot / Level::LevelPackage::LevelsDirName / m_DeleteId / "entities";
				std::error_code ec;
				size_t count = 0;
				if (!LevelPaths(m_ContentRoot, m_DeleteId))
					ec = std::make_error_code(std::errc::permission_denied);
				else if (std::filesystem::exists(entities, ec))
				{
					for (std::filesystem::directory_iterator it(entities, ec), end; !ec && it != end; it.increment(ec))
						if (it->path().extension() == ".entity") ++count;
				}
				float lineY = frame.Y + 40;
				const auto detail = [&](const std::string& text) {
					const Wui::WuiRect line { frame.X + 16, lineY, frame.W - 32, 24 };
					Wui::LiteralLabel(ctx, line, text, theme.Text, theme.FontSizeBody);
					Wui::Tooltip(ctx, line, text);
					lineY += 28;
				};
				detail(m_DeleteId);
				detail(entry.generic_u8string());
				detail(entities.generic_u8string());
				detail(ec ? ec.message() : LevelText("实体文件 ", "Entity files ") + std::to_string(count));
				const Wui::ModalButtonDesc buttons[] = {
					{ LevelText("取消", "Cancel"), Wui::HashId("level.delete.cancel"), true },
					{ LevelText("移至恢复目录", "Move to recovery"), Wui::HashId("level.delete.move"), !ec }
				};
				const int choice = Wui::ModalButtons(ctx, frame, buttons, 2, theme);
				if (choice >= 0 || escape)
				{
					if (!escape && choice == 1)
					{
						std::string reason;
						if (!DeleteLevel(host, m_DeleteId, &reason)) m_RowError = reason;
					}
					m_DeleteId.clear();
					ctx.ClearModal();
				}
				Wui::EndModalFrame(ctx);
			}
		}
		if (!m_RowError.empty())
		{
			const Wui::WuiRect line { rect.X + 8, rect.Y + rect.H - footerH - 20, rect.W - 16, 20 };
			Wui::LiteralLabel(ctx, line, m_RowError, theme.Danger, theme.FontSizeCaption);
			Wui::Tooltip(ctx, line, m_RowError);
		}

		Label(ctx, { rect.X + 10.0f, rect.Y + rect.H - 18.0f },
			m_ScenesDirDisplay, theme.TextMuted, 11.0f);
	}
}


