#include "wldpch.h"
#include "WUI/Common/EditorViewState.h"
#include "WUI/Panels/ScriptEditorPanel.h"
#include "WUI/Panels/UiDesignerPanel.h"
#include "WUI/Common/AssetSearchIndex.h"
#include "WUI/Common/GameplayDraft.h"

#include "Core/EditorPreferences.h"
#include "World/Core/Application.h"
#include "World/Core/KeyCodes.h"
#include "World/Scene/Components.h"
#include "World/Script/Runtime/HotReload.h"
#include "World/Script/Tooling/LuauFormatter.h"
#include "World/Script/Tooling/LuauSyntax.h"
#include "World/Utils/Paths.h"
#include "World/Utils/PlatformUtils.h"
#include "World/WUI/WuiAccessibility.h"
#include "World/WUI/WuiLocalization.h"
#include "World/WUI/Widgets/WuiChrome.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <map>
#include <sstream>
#include <unordered_set>
#include <utility>
#include <vector>

namespace World
{
	namespace
	{
		std::map<std::string, size_t> s_LayoutLocations;
		constexpr float kToolbarButtonHeight = 24.0f;
		constexpr float kStatusHeight = 28.0f;
		constexpr float kTreeWidth = 248.0f;
		constexpr float kTreeMinWidth = 192.0f;
		constexpr float kCodeMinWidth = 360.0f;
		const Wui::WuiId kTreeSearchId = Wui::HashId("script.tree.search");

		struct ScriptFolder
		{
			std::map<std::string, ScriptFolder> Folders;
			std::vector<std::string> Files;
		};

		struct ScriptRow
		{
			std::string Path, Name;
			Wui::WuiId Id;
			int Depth;
			bool Folder, Expanded;
		};

		// Script tabs have independent text buffers and WUI bindings. Only the navigation
		// preferences and the filtered index are shared within the active project.
		struct ScriptNavigation
		{
			std::filesystem::path Root;
			std::string Search, FocusOnOpen;
			std::unordered_set<std::string> Closed, SearchClosed;
			std::vector<size_t> Scripts;
			std::vector<ScriptRow> Rows;
			uint64_t Generation = ~0ull;
			float Width = kTreeWidth;
			float LastScroll = 0.0f;
			bool Hidden = false;
			bool Dirty = true;

			auto& Collapsed() { return Search.empty() ? Closed : SearchClosed; }

			void Reveal(const std::string& path)
			{
				for (auto pos = path.find('/'); pos != std::string::npos; pos = path.find('/', pos + 1))
					if (Collapsed().erase(path.substr(0, pos))) Dirty = true;
			}

			void Append(ScriptFolder& folder, const std::string& prefix, int depth)
			{
				for (auto& [name, child] : folder.Folders)
				{
					const auto path = prefix + name;
					const bool open = Collapsed().count(path) == 0;
					Rows.push_back({ path, name, Wui::HashId(("script.tree.folder:" + path).c_str()), depth, true, open });
					if (open) Append(child, path + "/", depth + 1);
				}
				std::sort(folder.Files.begin(), folder.Files.end());
				for (const auto& name : folder.Files)
				{
					const auto path = prefix + name;
					Rows.push_back({ path, name, Wui::HashId(("script.tree.file:" + path).c_str()), depth, false, false });
				}
			}

			void Update(const Editor::AssetSearch::View& view)
			{
				if (!Dirty && Generation == view.Generation) return;
				Rows.clear();
				Dirty = false;
				if (Generation != view.Generation)
				{
					Generation = view.Generation;
					Scripts.clear();
					if (!view.Data) return;
					// The index distinguishes .ui.luau layout documents from UI behavior scripts.
					for (size_t i = 0; i < view.Data->Files.size(); ++i)
					{
						const auto& file = view.Data->Files[i];
						if (!file.Engine && file.Kind == EditorAssetKind::Script) Scripts.push_back(i);
					}
				}
				auto query = Editor::AssetSearch::Lower(Search);
				std::replace(query.begin(), query.end(), '\\', '/');
				ScriptFolder root;
				for (const size_t i : Scripts)
				{
					const auto& file = view.Data->Files[i];
					if (!query.empty() && file.Search.find(query) == std::string::npos) continue;
					auto* parent = &root;
					size_t start = 0;
					for (auto end = file.Path.find('/'); end != std::string::npos; end = file.Path.find('/', start))
					{
						parent = &parent->Folders[file.Path.substr(start, end - start)];
						start = end + 1;
					}
					parent->Files.push_back(file.Path.substr(start));
				}
				Append(root, {}, 0);
			}
		};

		ScriptNavigation& ProjectScripts(Wui::WuiContext& ctx, bool independent)
		{
			static ScriptNavigation project;
			auto& tree = independent ? ctx.Persist<ScriptNavigation>(Wui::HashId("script.tree.view"), {}) : project;
			if (tree.Root != Paths::AssetRoot())
			{
				tree = {};
				tree.Root = Paths::AssetRoot();
			}
			return tree;
		}

		double NowSeconds()
		{
			return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
		}

		const char* ScriptMessage(const char* english, const char* chinese)
		{
			return Wui::GetLanguage().rfind("zh", 0) == 0 ? chinese : english;
		}

		std::string NormalizeLogicalPath(std::string path)
		{
			std::replace(path.begin(), path.end(), '\\', '/');
			while (path.size() > 2 && path.compare(0, 2, "./") == 0)
				path.erase(0, 2);
			return path;
		}

		bool SameLogicalPath(const std::string& left, const std::string& right)
		{
			return NormalizeLogicalPath(left) == NormalizeLogicalPath(right);
		}

		bool ReadDiskFile(const std::filesystem::path& path, std::string& out, std::string* error)
		{
			std::ifstream input(path, std::ios::binary);
			if (!input)
			{
				if (error)
					*error = Wui::Tr("panel.script.error.open_failed", "Cannot read script file: ") + path.string();
				return false;
			}
			std::ostringstream buffer;
			buffer << input.rdbuf();
			if (input.bad())
			{
				if (error)
					*error = Wui::Tr("panel.script.error.read_failed", "Failed to read script file: ") + path.string();
				return false;
			}
			out = buffer.str();
			return true;
		}

		bool ReplaceFileAtomically(const std::filesystem::path& tempPath, const std::filesystem::path& target,
			std::string* error)
		{
#ifdef _WIN32
			if (MoveFileExW(tempPath.wstring().c_str(), target.wstring().c_str(),
				MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
				return true;
			if (error)
				*error = Wui::Tr("panel.script.error.replace_failed",
					"Save failed (could not replace target; the file may be in use): ") + target.string()
					+ " (Win32 " + std::to_string(static_cast<unsigned long>(GetLastError())) + ")";
			return false;
#else
			std::error_code ec;
			std::filesystem::rename(tempPath, target, ec);
			if (ec)
			{
				if (error)
					*error = Wui::Tr("panel.script.error.save_failed", "Save failed: ") + ec.message();
				return false;
			}
			return true;
#endif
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

	void ScriptEditorPanel::EnsureCompletionReady()
	{
		if (m_CompletionStubReady || m_CompletionStubFailed)
			return;
		const std::string stubPath =
			(World::Paths::AssetRoot() / "scripts/intermediate/WorldEngineAPI.luau").string();
		std::string error;
		if (!m_Completion.LoadStubFile(stubPath, &error))
		{
			m_CompletionStubFailed = true;
			SetStatus(Wui::Tr("panel.script.completion.unavailable", "Completion unavailable: ")
				+ (error.empty() ? Wui::Tr("panel.script.completion.missing_stub", "missing ") + stubPath : error), true);
			WLD_CORE_WARN("[script-editor] completion index unavailable: {0}",
				error.empty() ? stubPath : error);
			return;
		}
		m_CompletionStubReady = true;
		WLD_CORE_INFO("[script-editor] completion index loaded ({0} symbols)", m_Completion.SymbolCount());
		RefreshEngineTypes();
	}

	void ScriptEditorPanel::RefreshEngineTypes()
	{
		std::vector<World::LuauCompletionItem> candidates;
		m_Completion.Query("---@type ", 0, candidates);

		std::vector<std::string> names;
		std::size_t commonBaseCount = 0;
		bool insideEngineTier = false;
		for (const World::LuauCompletionItem& item : candidates)
		{
			using Kind = World::LuauCompletionItem::KindType;
			if (!insideEngineTier)
			{
				if (item.Kind == Kind::Keyword && commonBaseCount < 6)
				{
					++commonBaseCount;
					continue;
				}
				insideEngineTier = true;
			}
			if (item.Kind == Kind::Keyword)
				break;
			if (item.Kind == Kind::Class)
				names.push_back(item.Name);
		}
		if (names.empty())
			m_EngineTypes.Clear();
		else
			m_EngineTypes.Set(std::move(names));
		std::string joined;
		for (const std::string& name : m_EngineTypes.Names())
		{
			if (!joined.empty())
				joined += ", ";
			joined += name;
		}
		WLD_CORE_INFO("[script-editor] engine type highlight names: {0}",
			joined.empty() ? std::string("(none)") : joined);
	}

	ScriptEditorPanel::ScriptEditorPanel(std::string logicalPath)
		: m_LogicalPath(NormalizeLogicalPath(logicalPath))
	{
		m_PanelId = "script:" + logicalPath;
		m_IsScript = Editor::AssetSearch::Matches(m_LogicalPath, ".lua|.luau");
		const auto path = std::filesystem::u8path(m_LogicalPath);
		const std::string name = path.filename().empty() ? m_LogicalPath : path.filename().u8string();
		m_PanelTitle = name;
		LoadFromDisk();
	}

	void ScriptEditorPanel::SetStatus(std::string text, bool error)
	{
		m_Status = std::move(text);
		m_StatusIsError = error;
		m_StatusIsSyntax = false;
	}

	void ScriptEditorPanel::RequestSourceLocation(const std::string& logicalPath, size_t byteOffset)
	{
		s_LayoutLocations[NormalizeLogicalPath(logicalPath)] = byteOffset;
	}

	void ScriptEditorPanel::SyncLayoutPath()
	{
		if (!m_Layout || m_DiskPath == m_Layout->File()) return;
		const auto& current = m_Layout->File();
		std::error_code ec;
		const auto relative = std::filesystem::relative(current, World::Paths::AssetRoot(), ec);
		const auto logical = !ec && !relative.empty() && *relative.begin() != ".." ?
			relative.generic_u8string() : current.generic_u8string();
		AdoptSourcePath(current, logical);
	}

	bool ScriptEditorPanel::RelocateSource(const std::string& logical)
	{
		// UI source files are moved atomically by their UiDocumentSession.
		if (m_Layout || !m_DiskBacked || !m_IsScript || logical.empty()) return false;
		std::filesystem::path current;
		if (!ResolveScriptDiskPath(logical, current, nullptr)) return false;
		AdoptSourcePath(current, logical);
		m_DiskUnreadable = false;
		m_NextDiskCheck = 0.0;
		if (!m_ExternalConflict && !m_StatusIsSyntax)
			SetStatus(ScriptMessage("Moved to ", "已移动到 ") + logical, false);
		return true;
	}

	void ScriptEditorPanel::AdoptSourcePath(const std::filesystem::path& current, const std::string& logical)
	{
		if (auto location = s_LayoutLocations.extract(m_LogicalPath); !location.empty())
		{
			location.key() = logical;
			s_LayoutLocations.insert(std::move(location));
		}
		m_DiskPath = current;
		m_LogicalPath = logical;
		m_PanelId = "script:" + logical;
		m_PanelTitle = current.filename().u8string();
		m_RevealScript = true;
		m_SyntaxCheckedRevision = ~0ull;
	}

	void ScriptEditorPanel::SyncLayoutSource()
	{
		SyncLayoutPath();
		if (!m_Layout || m_LayoutRevision == m_Layout->Revision()) return;
		if (m_PublishedBufferRevision != m_Buffer.Revision() && m_LayoutRevision != 0) return;
		const auto caret = m_Buffer.Caret();
		if (m_Buffer.Text() != m_Layout->Source())
		{
			m_Buffer.SetText(m_Layout->Source());
			m_Buffer.SetCaret(std::min(caret, m_Buffer.Text().size()));
		}
		m_LayoutRevision = m_Layout->Revision();
		m_PublishedBufferRevision = m_Buffer.Revision();
		if (!m_Layout->Dirty()) m_Buffer.MarkSaved();
		if (!m_Layout->Valid()) SetStatus(m_Layout->Diagnostic(), true);
		else if (m_Layout->HasConflicts()) SetStatus(Wui::Tr("panel.ui_designer.merge.open",
			"Review conflicts in the UI designer"), true);
		else SetStatus(Wui::Tr("panel.ui_designer.source.shared", "Shared layout draft") +
			"  r" + std::to_string(m_LayoutRevision), false);
	}

	void ScriptEditorPanel::PublishLayoutSource()
	{
		if (!m_Layout || m_PublishedBufferRevision == m_Buffer.Revision()) return;
		std::string error;
		const bool ok = m_Layout->EditSource(m_Buffer.Text(), m_LayoutRevision, &error);
		if (ok || m_Layout->Source() == m_Buffer.Text())
		{
			m_PublishedBufferRevision = m_Buffer.Revision();
			SyncLayoutSource();
		}
		if (!ok) SetStatus(error, true);
	}

	bool ScriptEditorPanel::ReadUiScriptDraft(const std::filesystem::path& path, std::string& source, std::string& error) const
	{
		if (m_Layout || !m_DiskBacked || !m_Buffer.Dirty()) return false;
		std::error_code ec;
		if (m_DiskPath.lexically_normal() != path.lexically_normal() && !std::filesystem::equivalent(m_DiskPath, path, ec))
			return false;
		std::string disk;
		error.clear();
		if (!ReadDiskFile(path, disk, &error)) return true;
		if (m_ExternalConflict || disk != m_DiskBaseline)
		{
			error = Wui::Tr("panel.ui_designer.sim.script_conflict", "Resolve the external script change before simulating.") + " " + m_LogicalPath;
			return true;
		}
		source = m_Buffer.Text();
		return true;
	}

	void ScriptEditorPanel::LoadFromDisk()
	{
		// Reopening a missing source must not replace its recovered, unsaved buffer.
		if (m_RecoveryOnly && Dirty()) return;
		m_DiskPath.clear();
		m_DiskBacked = m_RecoveryOnly = false;
		m_ExternalConflict = false;
		m_Comparing = m_DiskUnreadable = false;
		m_DiskComparison.SetText({});

		std::filesystem::path resolved;
		std::string resolveError;
		const bool resolvedOk = ResolveScriptDiskPath(m_LogicalPath, resolved, &resolveError);
		if (!resolvedOk)
		{
			m_Buffer.SetText(std::string());
			SetStatus(resolveError.empty()
				? Wui::Tr("panel.script.not_editable", "Script is not editable: ") + m_LogicalPath
				: resolveError, true);
			WLD_CORE_INFO("[script-editor] '{0}' opened read-only: {1}", m_LogicalPath,
				resolveError.empty() ? std::string("not a disk script") : resolveError);
			return;
		}
		std::string text;
		std::string readError;
		if (!ReadDiskFile(resolved, text, &readError))
		{
			m_Buffer.SetText(std::string());
			SetStatus(readError, true);
			return;
		}
		m_DiskPath = resolved;
		m_DiskBacked = true;
		if (UiDocumentSession::IsLuau(m_DiskPath))
		{
			m_Layout = UiDocumentSession::Open(m_DiskPath, &readError);
			if (!m_Layout)
			{
				m_DiskBacked = false;
				SetStatus(readError, true);
				return;
			}
			m_LayoutRevision = 0;
			SyncLayoutSource();
			return;
		}
		m_Buffer.SetText(std::move(text));
		m_DiskBaseline = m_Buffer.Text();
		SetStatus(Wui::Tr("panel.script.status.loaded", "Loaded from disk ") + m_LogicalPath, false);
		WLD_CORE_INFO("[script-editor] loaded '{0}' from {1} ({2} bytes)", m_LogicalPath,
			m_DiskPath.string(), m_Buffer.Text().size());
	}

	void ScriptEditorPanel::PollExternalChange()
	{
		const double now = NowSeconds();
		if (now < m_NextDiskCheck)
			return;
		m_NextDiskCheck = now + 0.5;

		if (!m_DiskBacked)
		{
			std::filesystem::path resolved;
			if (!ResolveScriptDiskPath(m_LogicalPath, resolved, nullptr)) return;
			if (!m_RecoveryOnly) { LoadFromDisk(); return; }
			m_RecoveryOnly = false;
			m_DiskBacked = true;
			m_DiskPath = std::move(resolved);
		}

		if (m_Layout)
		{
			PublishLayoutSource();
			std::string error;
			if (!m_Layout->Refresh(&error)) SetStatus(error, true);
			SyncLayoutSource();
			return;
		}

		std::string diskText;
		std::string error;
		if (!ReadDiskFile(m_DiskPath, diskText, &error))
		{
			m_Comparing = false;
			m_DiskUnreadable = true;
			SetStatus(error, true);
			return;
		}
		m_DiskUnreadable = false;
		if (diskText == m_DiskBaseline)
		{
			if (m_ExternalConflict) SetStatus(ScriptMessage("Disk version restored.", "磁盘已恢复原版本。"), false);
			m_ExternalConflict = m_Comparing = false;
			return;
		}
		if (!m_Buffer.Dirty() || diskText == m_Buffer.Text())
		{
			m_DiskBaseline = diskText;
			if (diskText == m_Buffer.Text()) m_Buffer.MarkSaved();
			else m_Buffer.SetText(std::move(diskText));
			m_ExternalConflict = m_Comparing = false;
			SetStatus(Wui::Tr("panel.script.status.auto_reloaded",
				"File changed on disk: reloaded automatically"), false);
			return;
		}
		if (m_ExternalConflict && m_DiskComparison.Text() == diskText) return;
		if (m_Buffer.RebaseExternal(m_DiskBaseline, diskText))
		{
			m_DiskBaseline = std::move(diskText);
			m_DiskComparison.SetText({});
			m_ExternalConflict = m_Comparing = false;
			SetStatus(ScriptMessage("Merged independent changes from disk.", "已合并磁盘上的非重叠改动。"), false);
			return;
		}
		SetConflict(std::move(diskText));
	}

	void ScriptEditorPanel::SetConflict(std::string disk)
	{
		m_ExternalConflict = true;
		m_DiskUnreadable = false;
		m_Comparing = false;
		m_DiskComparison.SetText(std::move(disk));
		SetStatus(ScriptMessage("Disk changed. Compare before replacing either version.",
			"磁盘版本已变更，请先比较再决定取舍。"), true);
	}

	bool ScriptEditorPanel::CheckDiskVersion(bool overwriteCompared)
	{
		const GameplayDraft::Baseline expected { true,
			overwriteCompared && m_Comparing && m_ComparedRevision == m_DiskComparison.Revision()
				? m_DiskComparison.Text() : m_DiskBaseline };
		GameplayDraft::Baseline observed;
		std::string error;
		if (expected.Matches(m_DiskPath, error, &observed)) return true;
		// A missing or unreadable original must never silently become an empty, overwritable script.
		if (!observed.Exists)
		{
			m_Comparing = false;
			m_DiskUnreadable = true;
			SetStatus(error, true);
			return false;
		}
		SetConflict(std::move(observed.Bytes));
		return false;
	}

	bool ScriptEditorPanel::Save(PanelHost& host, std::string* error)
	{
		if (Dirty()) ApplySave(host);
		if (error) *error = Dirty() ? m_Status : std::string();
		return !Dirty();
	}

	void ScriptEditorPanel::Discard()
	{
		if (!Dirty()) return;
		m_RecoveryOnly = false;
		LoadFromDisk();
	}

	void ScriptEditorPanel::CollectDrafts(PanelHost& host, std::vector<EditorDraft>& out)
	{
		if (!Dirty()) return;
		out.push_back({ m_LogicalPath, m_LogicalPath, m_Buffer.Revision(),
			[this, &host](std::string& error) { return Save(host, &error); },
			[this] { Discard(); },
			[this] { return GameplayDraft::Baseline{ true, m_DiskBaseline }.Pack(m_Buffer.Text()); } });
	}

	bool ScriptEditorPanel::RestoreDraft(PanelHost&, const std::string& key, const std::string& bytes, std::string& error)
	{
		if (m_Layout || key != m_LogicalPath || Dirty()) return false;
		GameplayDraft::Baseline base;
		std::string edits;
		if (!base.Unpack(bytes, edits, error) || !base.Exists) return false;
		if (!m_DiskBacked)
		{
			const auto name = std::filesystem::u8path(key).filename();
			if (UiDocumentSession::IsLuau(name) || (name.extension() != ".luau" && name.extension() != ".lua")) return false;
			// Recovery must remain available when the source was deleted or unmounted.
			// Do not assign a writable physical target until the host resolves it again.
			m_DiskPath = name;
			m_RecoveryOnly = m_DiskUnreadable = true;
			m_Buffer.SetText(base.Bytes);
			SetStatus(ScriptMessage("Source unavailable. Save a copy to recover the draft.", "原脚本不可用，请另存副本以恢复草稿。"), true);
		}
		m_DiskBaseline = std::move(base.Bytes);
		m_Buffer.ReplaceAll(std::move(edits));
		m_NextDiskCheck = 0.0;
		PollExternalChange();
		return true;
	}

	void ScriptEditorPanel::SaveCopy()
	{
		const auto selected = FileDialogs::SaveFile("Luau (*.luau)\0*.luau\0Lua (*.lua)\0*.lua\0",
			m_DiskPath.stem().u8string() + "-copy" + m_DiskPath.extension().u8string(), "luau");
		if (selected.empty()) return;
		const auto path = std::filesystem::u8path(selected);
		// Never replace another script (including the conflicted original) through Save Copy.
		const auto file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
		if (file == INVALID_HANDLE_VALUE)
		{
			SetStatus(ScriptMessage("Choose a new, writable file.", "请选择尚不存在且可写的新文件。"), true);
			return;
		}
		const auto& text = m_Buffer.Text();
		DWORD written = 0;
		const bool success = text.size() <= MAXDWORD &&
			WriteFile(file, text.data(), static_cast<DWORD>(text.size()), &written, nullptr) &&
			written == text.size() && FlushFileBuffers(file);
		const bool closed = CloseHandle(file) != 0;
		if (!success || !closed)
		{
			DeleteFileW(path.c_str());
			SetStatus(ScriptMessage("Failed to write copy.", "副本写入失败。"), true);
			return;
		}
		SetStatus(ScriptMessage("Saved a copy. Original still pending. ", "已另存副本，原文件仍待处理。 ") + selected, false);
	}

	void ScriptEditorPanel::ApplySave(PanelHost& host, bool overwriteCompared)
	{
		if (host.IsReadOnlyMode())
		{
			SetStatus(Wui::Tr("panel.script.status.readonly_save",
				"Read-only (Play/Simulate): the script cannot be saved"), true);
			return;
		}
		if (!m_DiskBacked)
		{
			SetStatus(Wui::Tr("panel.script.status.not_disk_backed", "Not a disk script, cannot save: ")
				+ m_LogicalPath, true);
			return;
		}
		if (m_Layout)
		{
			PublishLayoutSource();
			if (m_PublishedBufferRevision != m_Buffer.Revision()) return;
			std::string error;
			const bool ok = m_Layout->Save(&error);
			SyncLayoutSource();
			SetStatus(ok ? Wui::Tr("panel.script.status.saved", "Saved ") + m_LogicalPath : error, !ok);
			if (m_Layout->HasConflicts())
			{
				host.OpenAsset(m_LogicalPath);
			}
			return;
		}
		if (!m_Buffer.Dirty())
		{
			SetStatus(Wui::Tr("panel.script.status.no_changes", "No unsaved changes"), false);
			return;
		}

		if (!overwriteCompared)
		{
			m_NextDiskCheck = 0;
			PollExternalChange();
			if (!m_Buffer.Dirty()) return;
		}
		if (!CheckDiskVersion(overwriteCompared)) return;
		const std::string& text = m_Buffer.Text();
		const std::filesystem::path tempPath = m_DiskPath.parent_path()
			/ (m_DiskPath.filename().string() + ".tmp-"
				+ std::to_string(static_cast<unsigned long>(GetCurrentProcessId())));
		{
			std::ofstream output(tempPath, std::ios::binary | std::ios::trunc);
			if (!output)
			{
				SetStatus(Wui::Tr("panel.script.error.temp_create", "Cannot create temporary file: ")
					+ tempPath.string(), true);
				return;
			}
			output.write(text.data(), static_cast<std::streamsize>(text.size()));
			output.close();
			if (!output.good())
			{
				std::error_code cleanup;
				std::filesystem::remove(tempPath, cleanup);
				SetStatus(Wui::Tr("panel.script.error.temp_write",
					"Failed to write temporary file (editor content preserved): ") + tempPath.string(), true);
				return;
			}
		}
		// Recheck the same snapshot after staging, including any explicitly compared version.
		if (!CheckDiskVersion(overwriteCompared))
		{
			std::error_code cleanup;
			std::filesystem::remove(tempPath, cleanup);
			return;
		}
		std::string replaceError;
		if (!ReplaceFileAtomically(tempPath, m_DiskPath, &replaceError))
		{
			std::error_code cleanup;
			std::filesystem::remove(tempPath, cleanup);
			SetStatus(replaceError, true);
			return;
		}

		m_Buffer.MarkSaved();
		m_DiskBaseline = m_Buffer.Text();
		m_Comparing = m_DiskUnreadable = false;
		m_DiskComparison.SetText({});
		m_ExternalConflict = false;
		SetStatus(Wui::Tr("panel.script.status.saved", "Saved ") + m_LogicalPath, false);
		WLD_CORE_INFO("[script-editor] saved '{0}' ({1} bytes)", m_LogicalPath, m_Buffer.Text().size());
	}

	void ScriptEditorPanel::ApplyFormat()
	{
		if (!m_DiskBacked)
			return;
		const std::size_t beforeBytes = m_Buffer.Text().size();
		const std::string formatted = FormatLuauSource(m_Buffer.Text());
		if (m_Buffer.ReplaceAll(formatted))
		{
			SetStatus(Wui::Tr("panel.script.status.formatted",
				"Formatted (4-space indent + trailing whitespace removed)"), false);
			WLD_CORE_INFO("[script-editor] formatted '{0}' ({1} -> {2} bytes)",
				m_LogicalPath, beforeBytes, m_Buffer.Text().size());
		}
		else
			SetStatus(Wui::Tr("panel.script.status.format_unchanged", "No formatting changes"), false);
	}

	void ScriptEditorPanel::ApplyReloadFromDisk(PanelHost& host)
	{
		if (m_RecoveryOnly) return;
		if (!m_DiskBacked)
		{
			LoadFromDisk();
			return;
		}
		if (host.IsReadOnlyMode())
		{
			SetStatus(Wui::Tr("panel.script.status.readonly_reload",
				"Read-only (Play/Simulate): cannot reload from disk"), true);
			return;
		}
		if (m_Layout)
		{
			PublishLayoutSource();
			std::string error;
			if (!m_Layout->Refresh(&error)) SetStatus(error, true);
			SyncLayoutSource();
			return;
		}
		std::string text;
		std::string error;
		if (!ReadDiskFile(m_DiskPath, text, &error))
		{
			SetStatus(error, true);
			return;
		}
		if (m_Buffer.Dirty() && text != (m_Comparing && m_ComparedRevision == m_DiskComparison.Revision()
			? m_DiskComparison.Text() : m_DiskBaseline))
		{
			SetConflict(std::move(text));
			return;
		}
		m_Buffer.SetText(std::move(text));
		m_DiskBaseline = m_Buffer.Text();
		m_Comparing = m_DiskUnreadable = false;
		m_DiskComparison.SetText({});
		m_ExternalConflict = false;
		SetStatus(Wui::Tr("panel.script.status.reloaded",
			"Reloaded from disk (undo history reset)"), false);
	}

	bool ScriptEditorPanel::CanDocumentHistory(bool redo) const
	{
		if (m_HistoryReadOnly) return false;
		if (m_Layout) return !m_Layout->HasConflicts() && (redo ? m_Layout->CanRedo() : m_Layout->CanUndo());
		return redo ? m_Buffer.CanRedo() : m_Buffer.CanUndo();
	}

	bool ScriptEditorPanel::HandleDocumentHistory(bool redo)
	{
		if (!CanDocumentHistory(redo)) return true;
		if (!m_Layout)
		{
			if (redo) m_Buffer.Redo(); else m_Buffer.Undo();
			return true;
		}
		PublishLayoutSource();
		std::string error;
		if (!(redo ? m_Layout->Redo(&error) : m_Layout->Undo(&error))) SetStatus(error, true);
		SyncLayoutSource();
		return true;
	}

	bool ScriptEditorPanel::OnShortcut(uint32_t keyCode, bool ctrl, bool shift, bool alt)
	{
		const auto& text = Wui::WuiTextFocus::Get();
		if (!ctrl || alt || (text.Panel() == ViewId() && text.Id() == kTreeSearchId))
			return false;
		if (keyCode == KeyCodes::S && !shift)
		{
			m_PendingSave = true;
			return true;
		}
		if (keyCode == KeyCodes::R && !shift)
		{
			m_PendingReload = true;
			return true;
		}
		if (keyCode == KeyCodes::F && shift)
		{
			m_PendingFormat = true;
			return true;
		}
		return false;
	}

	float ScriptEditorPanel::RenderScriptTree(Wui::WuiContext& ctx, const Wui::WuiRect& rect,
		PanelHost& host, bool& showTreeButton)
	{
		if (!m_IsScript) return 0.0f;
		auto& tree = ProjectScripts(ctx, !m_ViewId.empty());
		const auto& theme = host.Theme();
		const float pad = theme.Pad, gap = theme.PadSmall, rowH = theme.ControlHeight;
		const float maxWidth = rect.W - 3.0f * pad - kCodeMinWidth;
		const bool canFit = maxWidth >= kTreeMinWidth && rect.H >= 3.0f * rowH + 4.0f * gap;
		showTreeButton = canFit && tree.Hidden;
		const bool opened = tree.FocusOnOpen == m_LogicalPath;
		if (opened || m_FocusAfterSwitch)
		{
			// The outgoing tab can own the keyboard until PresentFrame retires it.
			// Retry once after that, without taking focus back from a new click.
			const auto editor = Wui::HashId("script.editor");
			if (opened || !ctx.KeyboardPanel()) ctx.SetFocus(editor);
			m_FocusAfterSwitch = opened && ctx.Focus() != editor;
			if (opened) tree.FocusOnOpen.clear();
		}
		if (tree.Hidden || !canFit)
		{
			if (ctx.Focus() == kTreeSearchId) ctx.SetFocus(0);
			m_RevealScript = true;
			return 0.0f;
		}

		// Resizing a narrow window must not change the preferred width.
		float width = std::clamp(tree.Width, kTreeMinWidth, maxWidth);
		const float left = rect.X + pad;
		bool resetWidth = false;
		if (Wui::Splitter(ctx, Wui::HashId("script.tree.split"), { left + width, rect.Y, pad, rect.H },
			true, width, kTreeMinWidth, maxWidth, theme, false, &resetWidth))
			tree.Width = width;
		if (resetWidth) tree.Width = kTreeWidth;
		const float right = left + width;
		const float headerY = rect.Y + gap;
		Wui::PanelBackground(ctx, { rect.X, rect.Y, width + pad, rect.H }, theme.ContentBg);
		const auto hide = Wui::Tr("panel.script.tree.hide", "Hide");
		const auto locate = Wui::Tr("panel.script.tree.locate", "Locate");
		const float hideW = ctx.MeasureTextWidth(hide, theme.FontSizeTitle) + 2.0f * pad;
		const float locateW = ctx.MeasureTextWidth(locate, theme.FontSizeTitle) + 2.0f * pad;
		const float locateX = right - hideW - gap - locateW;
		Wui::LiteralLabel(ctx, { left, headerY, locateX - left - gap, rowH },
			Wui::Tr("panel.script.tree.title", "Scripts"), theme.Text, theme.FontSizeBody);
		if (Wui::ButtonEx(ctx, Wui::HashId("script.tree.hide"), { right - hideW, headerY, hideW, rowH },
			hide, theme, true, false, Wui::Tr("panel.script.tree.hide_tip", "Hide the script tree"), Wui::ButtonTone::Muted))
			tree.Hidden = true;

		const auto previous = tree.Search;
		if (Wui::ButtonEx(ctx, Wui::HashId("script.tree.reveal"), { locateX, headerY, locateW, rowH },
			locate, theme, true, false, Wui::Tr("panel.script.tree.locate_tip",
				"Clear the filter and show the current script"), Wui::ButtonTone::Muted))
		{
			tree.Search.clear();
			m_RevealScript = true;
		}
		const Wui::WuiRect search { left, headerY + rowH + gap, width, rowH };
		Wui::SearchField(ctx, kTreeSearchId, search, tree.Search,
			Wui::Tr("panel.script.tree.search", "Search paths"), theme);
		if (ctx.Focus() == kTreeSearchId) ctx.SetTextInputActive(true, true);
		if (tree.Search != previous)
		{
			tree.SearchClosed.clear();
			tree.Dirty = true;
			m_TreeScroll = 0.0f;
			m_RevealScript = tree.Search.empty();
		}

		const auto view = Editor::AssetSearch::Current();
		const auto* file = view.Data ? view.Data->Find(m_LogicalPath) : nullptr;
		const auto& current = file ? file->Path : m_LogicalPath;
		if (opened || !m_TreeFrame || ctx.Frame() != m_TreeFrame + 1)
		{
			if (m_DiskBacked && !file && view.Data && !view.Pending)
				Editor::AssetSearch::Invalidate();
			if (m_ViewId.empty()) m_TreeScroll = tree.LastScroll;
			m_RevealScript = true;
		}
		m_TreeFrame = ctx.Frame();
		if (m_RevealScript && file) tree.Reveal(current);
		tree.Update(view);

		const float top = search.Y + search.H + gap;
		const float height = rect.Y + rect.H - top - gap;
		const float contentH = rowH * static_cast<float>(tree.Rows.size());
		const float rail = contentH > height ? 12.0f : 0.0f;
		const Wui::WuiRect list { left, top, width - rail, height };
		if (tree.Rows.empty())
		{
			const auto message = view.Failed ? Wui::Tr("panel.script.tree.failed", "Cannot list scripts")
				: !view.Data && view.Pending ? Wui::Tr("panel.script.tree.loading", "Finding scripts…")
				: tree.Search.empty() ? Wui::Tr("panel.script.tree.empty", "No scripts in this project")
				: Wui::Tr("panel.script.tree.no_match", "No matching scripts");
			const Wui::WuiRect bounds { left, top, width, rowH };
			Wui::LiteralLabel(ctx, bounds, message, view.Failed ? theme.Danger : theme.TextMuted, theme.FontSizeSmall);
			RegisterReadonlyNode(Wui::HashId("script.tree.status"), "status", message, tree.Search, bounds);
			return width + pad;
		}

		const auto scrollTo = [&](size_t index)
		{
			const float y = static_cast<float>(index) * rowH;
			m_TreeScroll = std::clamp(m_TreeScroll, y + rowH - height, y);
		};
		if (m_RevealScript && file)
		{
			const auto entry = std::find_if(tree.Rows.begin(), tree.Rows.end(),
				[&](const ScriptRow& row) { return !row.Folder && row.Path == current; });
			if (entry != tree.Rows.end()) scrollTo(static_cast<size_t>(entry - tree.Rows.begin()));
			m_RevealScript = false;
		}
		if (rail > 0.0f)
			Wui::ScrollBar(ctx, Wui::HashId("script.tree.bar"), { right - rail, top, rail, height },
				contentH, height, m_TreeScroll, theme, false);
		Wui::BeginScrollArea(ctx, list, contentH, m_TreeScroll, theme, Wui::HashId("script.tree.scroll"));
		struct PathHint { Wui::WuiId Row = 0; uint64_t Frame = 0; double Start = 0; };
		auto& hint = ctx.Persist<PathHint>(Wui::HashId("script.tree.pathHint"), {});
		const auto first = static_cast<size_t>(m_TreeScroll / rowH);
		for (size_t i = first; i < tree.Rows.size(); ++i)
		{
			const float y = top + static_cast<float>(i) * rowH - m_TreeScroll;
			if (y >= top + height) break;
			const auto& row = tree.Rows[i];
			const Wui::WuiRect bounds { left, y, list.W, rowH };
			const bool selected = !row.Folder && row.Path == current;
			const bool hovered = ctx.IsHovered(bounds);
			const auto input = ctx.RouteActionTarget(row.Id, bounds, "tree-item");
			ctx.RegisterFocusable(row.Id, bounds);
			if (input.Held || selected || hovered)
				Wui::PanelBackground(ctx, bounds, input.Held ? theme.ActiveBg : selected ? theme.Selection : theme.HoverBg,
					theme.Radius);
			const float indent = std::min(16.0f * row.Depth, list.W - 96.0f);
			const float labelX = left + indent + 20.0f;
			if (row.Folder)
				Wui::TreeChevron(ctx, 0, { left + indent, y, 20.0f, rowH }, row.Expanded, theme);
			Wui::LiteralLabel(ctx, { labelX, y, left + list.W - labelX - gap, rowH }, row.Name,
				theme.Text, theme.FontSizeBody);
			if (hovered)
			{
				ctx.SetCursor(Wui::WuiCursor::Hand);
				// Do not cover neighbouring rows while moving through the tree.
				const auto now = NowSeconds();
				if (hint.Row != row.Id || hint.Frame + 1 != ctx.Frame()) hint.Start = now;
				hint.Row = row.Id;
				hint.Frame = ctx.Frame();
				if (!input.Held && row.Depth > 0 && now - hint.Start >= 0.5) ctx.SetTooltip(row.Path);
			}
			Wui::DrawFocusRing(ctx, bounds, row.Id, theme);
			auto& accessibility = Wui::WuiAccessibility::Get();
			Wui::WuiAccessNode node;
			node.Id = row.Id;
			node.Window = accessibility.CurrentWindow();
			node.Panel = accessibility.CurrentPanel();
			node.Kind = "tree-item";
			node.Label = row.Name;
			node.Value = node.Tooltip = row.Path;
			node.States = row.Folder ? (row.Expanded ? "expanded" : "collapsed") : (selected ? "selected" : "");
			node.Rect = ctx.ClippedRect(bounds);
			node.Localized = true;
			node.Focused = ctx.Focus() == row.Id;
			accessibility.Register(node);
			if (!input.Activated) continue;
			if (row.Folder)
			{
				if (row.Expanded) tree.Collapsed().insert(row.Path);
				else tree.Collapsed().erase(row.Path);
				tree.Dirty = true;
			}
			else
			{
				std::string path = row.Path;
				if (Editor::AssetSearch::Normalize(path, false))
				{
					tree.FocusOnOpen = selected ? m_LogicalPath : path;
					host.OpenScriptEditor(tree.FocusOnOpen);
				}
				else
				{
					Editor::AssetSearch::Invalidate();
					SetStatus(Wui::Tr("panel.script.error.open_failed", "Cannot read script file: ") + row.Path, true);
				}
			}
		}
		Wui::EndScrollArea(ctx);
		tree.LastScroll = m_TreeScroll;
		return width + pad;
	}

	void ScriptEditorPanel::OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host)
	{
		const Wui::WuiTheme& theme = host.Theme();
		SyncLayoutSource();
		const bool readOnly = host.IsReadOnlyMode() || (!m_DiskBacked && !m_RecoveryOnly) ||
			(m_Layout && !m_Layout->Valid() && !m_Layout->TextInvalid());
		m_HistoryReadOnly = readOnly;

		{
			const float preferenceFontSize = Editor::EditorPreferences::Get().Data().ScriptFontSize;
			if (std::abs(preferenceFontSize - m_PreferenceFontSize) > 0.01f)
			{
				m_PreferenceFontSize = preferenceFontSize;
				m_FontSize = std::max(10.0f, std::min(32.0f, preferenceFontSize));
			}
		}

		if (m_PendingReload)
		{
			m_PendingReload = false;
			ApplyReloadFromDisk(host);
		}
		if (m_PendingSave)
		{
			m_PendingSave = false;
			ApplySave(host);
		}
		if (m_PendingFormat)
		{
			m_PendingFormat = false;
			if (!readOnly) ApplyFormat();
		}
		PollExternalChange();

		if (!m_ExternalConflict || m_DiskUnreadable || m_ComparedRevision != m_DiskComparison.Revision())
			m_Comparing = false;

		if (!readOnly && m_Buffer.Revision() != m_SyntaxCheckedRevision)
		{
			m_SyntaxCheckedRevision = m_Buffer.Revision();
			m_SyntaxDueFrame = ctx.Frame() + 18;
			m_SyntaxScheduled = true;
		}
		if (m_SyntaxScheduled && ctx.Frame() >= m_SyntaxDueFrame)
		{
			m_SyntaxScheduled = false;
			LuauSyntaxError syntaxError;
			if (CheckLuauSyntax(m_Buffer.Text(), m_LogicalPath.c_str(), &syntaxError))
			{
				m_ErrorLine = 0;
				if (m_StatusIsSyntax)
					SetStatus(Wui::Tr("panel.script.syntax.ok", "Syntax check passed"), false);
			}
			else
			{
				m_ErrorLine = syntaxError.Line > 0
					? std::max(1, std::min(syntaxError.Line, static_cast<int>(m_Buffer.LineCount())))
					: 1;
				std::string message = Wui::Tr("panel.script.syntax.error", "Syntax error");
				if (syntaxError.Line > 0)
					message += " L" + std::to_string(syntaxError.Line);
				if (!syntaxError.Message.empty())
					message += ": " + syntaxError.Message;
				SetStatus(std::move(message), true);
				m_StatusIsSyntax = true;
			}
		}

		Wui::PanelBackground(ctx, rect, theme.PanelBg);
		bool showTreeButton = false;
		const float treeWidth = RenderScriptTree(ctx, rect, host, showTreeButton);
		const float left = rect.X + theme.Pad + treeWidth;
		const float width = std::max(0.0f, rect.W - theme.Pad * 2.0f - treeWidth);
		const float right = left + width;
		float x = left;
		float toolbarY = rect.Y + theme.PadSmall;
		const auto button = [&](const char* id, const std::string& label, bool enabled) -> bool
		{
			const float buttonW = std::min(width, ctx.MeasureTextWidth(label, theme.FontSizeTitle) + theme.Pad * 2.0f);
			if (x > left && x + buttonW > right)
			{
				x = left;
				toolbarY += kToolbarButtonHeight + theme.PadSmall;
			}
			const Wui::WuiRect bounds { x, toolbarY, buttonW, kToolbarButtonHeight };
			x += buttonW + theme.PadSmall;
			return Wui::ButtonEx(ctx, Wui::HashId(id), bounds, label, theme, enabled, false, {});
		};
		if (showTreeButton && button("script.tree.show", Wui::Tr("panel.script.tree.title", "Scripts"), true))
			ProjectScripts(ctx, !m_ViewId.empty()).Hidden = false;
		const bool verify = m_Layout && m_Layout->LastSaveState() == UiDocumentSession::SaveState::AwaitingVerification;
		if (button("script.save", verify ? Wui::Tr("panel.script.verify", "Verify") : Wui::Tr("panel.script.save", "Save"), !readOnly && !m_RecoveryOnly))
			ApplySave(host);
		if (button("script.revert", m_Layout ? Wui::Tr("panel.script.refresh", "Refresh") : Wui::Tr("panel.script.revert", "Revert"), !readOnly && m_DiskBacked))
			ApplyReloadFromDisk(host);
		if (button("script.format", Wui::Tr("panel.script.format", "Format"), !readOnly))
			ApplyFormat();
		if (m_Layout && button("script.layout", Wui::Tr("panel.ui_designer.tab.design", "Designer"), true))
		{
			PublishLayoutSource();
			host.OpenAsset(m_LogicalPath);
		}
		if (button("script.close", Wui::Tr("panel.script.close", "Close"), true))
			host.CloseEditorPanel(ViewId());

		if (m_ExternalConflict || m_DiskUnreadable)
		{
			if (button("script.compare", m_Comparing ? ScriptMessage("Hide comparison", "收起比较") :
				ScriptMessage("Compare", "比较"), !m_DiskUnreadable))
			{
				m_Comparing = !m_Comparing;
				m_ComparedRevision = m_DiskComparison.Revision();
			}
			if (button("script.copy", ScriptMessage("Save copy…", "另存副本…"), !readOnly)) SaveCopy();
			if (m_Comparing && button("script.reload_external", ScriptMessage("Use disk", "载入磁盘版本"), !readOnly))
				ApplyReloadFromDisk(host);
			if (m_Comparing && button("script.overwrite", ScriptMessage("Overwrite disk", "覆盖磁盘版本"), !readOnly))
				ApplySave(host, true);
		}

		std::string toolbarHint = m_LogicalPath;
		if (readOnly)
			toolbarHint += Wui::Tr("panel.script.readonly_tag", "   [read-only]");
		if (m_Layout ? m_Layout->Dirty() : m_Buffer.Dirty())
			toolbarHint += "   *";
		if (right - x < 96.0f)
		{
			x = left;
			toolbarY += kToolbarButtonHeight + theme.PadSmall;
		}
		Wui::LiteralLabel(ctx, { x, toolbarY, right - x, kToolbarButtonHeight }, toolbarHint,
			readOnly ? theme.TextMuted : theme.Text, theme.FontSizeSmall);
		const float editorTop = toolbarY + kToolbarButtonHeight + theme.PadSmall;

		const float footerH = kStatusHeight;
		const Wui::WuiRect statusRect { left, std::max(editorTop, rect.Y + rect.H - footerH + theme.PadSmall),
			width, kStatusHeight - 8.0f };
		const int line = m_Buffer.LineOfOffset(m_Buffer.Caret());
		const int column = m_Buffer.ColumnOfOffset(m_Buffer.Caret());
		const std::string position = Wui::TrFormat("panel.script.position", "Ln {line}, Col {column}",
			{ { "line", std::to_string(line + 1) }, { "column", std::to_string(column + 1) } });
		// Keep the position token read by the editor automation channel independent of the display language.
		const std::string positionToken = "Ln " + std::to_string(line + 1) + ", Col " + std::to_string(column + 1);
		std::string status;
		if (m_Layout ? m_Layout->Dirty() : m_Buffer.Dirty())
			status += "  *";
		if (readOnly)
			status += Wui::Tr("panel.script.readonly_tag_short", "  [read-only]");
		const int zoomPercent = static_cast<int>(std::lround(m_SessionZoom * 100.0f));
		status += "  " + std::to_string(static_cast<int>(std::lround(m_FontSize * m_SessionZoom))) + "px";
		if (zoomPercent != 100 || NowSeconds() < m_ZoomIndicatorUntil)
			status += "  " + Wui::TrFormat("panel.script.zoom", "Font {zoom}%",
				{ { "zoom", std::to_string(zoomPercent) } });
		if (!m_Status.empty())
			status += "   |   " + m_Status;
		const float statusW = statusRect.W;
		const Wui::WuiRect statusTextRect { statusRect.X, statusRect.Y, statusW, statusRect.H };
		RegisterReadonlyNode(Wui::HashId("script.status"), "status", "script status",
			m_LogicalPath + "  " + positionToken + status, statusTextRect);
		Wui::LiteralLabel(ctx, statusTextRect, position + status,
			m_StatusIsError ? theme.Danger : theme.TextMuted, theme.FontSizeSmall);

		Wui::WuiRect editorRect { left, editorTop, width,
			std::max(0.0f, statusRect.Y - theme.PadSmall - editorTop) };
		if (m_Comparing)
		{
			const bool stacked = width < 640.0f;
			Wui::WuiRect diskRect = editorRect;
			if (stacked)
			{
				editorRect.H = diskRect.H = std::max(0.0f, (editorRect.H - theme.PadSmall) * 0.5f);
				diskRect.Y += editorRect.H + theme.PadSmall;
			}
			else
			{
				editorRect.W = diskRect.W = (width - theme.PadSmall) * 0.5f;
				diskRect.X += editorRect.W + theme.PadSmall;
			}
			const auto heading = [&](Wui::WuiRect& area, const char* label)
			{
				Wui::LiteralLabel(ctx, { area.X, area.Y, area.W, 20.0f }, label, theme.Text, theme.FontSizeSmall);
				area.Y += 20.0f;
				area.H = std::max(0.0f, area.H - 20.0f);
			};
			heading(editorRect, ScriptMessage("Local edits", "本地草稿"));
			heading(diskRect, ScriptMessage("Disk (read only)", "磁盘版本（只读）"));
			Wui::WuiCodeEditorOptions diskOptions;
			diskOptions.FontSize = m_FontSize;
			diskOptions.ReadOnly = true;
			diskOptions.UiZoom = m_SessionZoom;
			const auto diskId = Wui::HashId(("script.disk:" + m_LogicalPath).c_str());
			if (ctx.Focus() == diskId) ctx.SetTextInputActive(true);
			Wui::CodeEditor(ctx, diskId, diskRect, m_DiskComparison, diskOptions);
		}
		auto& accessibility = Wui::WuiAccessibility::Get();
		Wui::WuiAccessNode editorNode;
		editorNode.Id = Wui::HashId("script.editor");
		editorNode.Window = accessibility.CurrentWindow();
		editorNode.Panel = accessibility.CurrentPanel();
		editorNode.Kind = "editor";
		editorNode.Label = "script editor";
		editorNode.Value = m_LogicalPath;
		editorNode.Rect = editorRect;
		editorNode.Enabled = !readOnly;
		editorNode.Interactive = true;
		accessibility.Register(editorNode);

		EnsureCompletionReady();
		if (m_CompletionStubReady && m_CompletionFileRevision != m_Buffer.Revision())
		{
			m_CompletionFileRevision = m_Buffer.Revision();
			m_Completion.SetFileSource(m_Buffer.Text());
			RefreshEngineTypes();
			std::vector<std::string> fileLocals;
			std::vector<std::string> fileFields;
			m_Completion.CollectFileSymbols(fileLocals, fileFields);
			m_Highlight.SetFileSymbols(std::move(fileLocals), std::move(fileFields));
			WLD_CORE_INFO("[script-editor] file symbol highlight names: {0} locals / {1} fields",
				m_Highlight.FileSymbols().Locals().size(),
				m_Highlight.FileSymbols().Fields().size());
		}
		m_Highlight.Update(m_Buffer, &m_EngineTypes);
		Wui::WuiCodeEditorOptions options;
		options.UiZoom = m_SessionZoom;
		options.FontSize = m_FontSize;
		options.LineHeight = std::round(m_FontSize * (20.0f / 14.0f));
		options.ErrorLine = (m_ErrorLine > 0) ? m_ErrorLine - 1 : -1;
		options.ReadOnly = readOnly;
		options.Highlight = [this](std::string_view text, std::vector<Wui::WuiCodeToken>& out)
		{
			if (const std::vector<Wui::WuiCodeToken>* cached = m_Highlight.Find(text))
			{
				out = *cached;
				return;
			}
			m_Highlight.Update(m_Buffer, &m_EngineTypes);
			if (const std::vector<Wui::WuiCodeToken>* refreshed = m_Highlight.Find(text))
			{
				out = *refreshed;
				return;
			}
			LuauHighlightState state;
			LuauHighlighter::HighlightLine(text, state, out, &m_EngineTypes,
				&m_Highlight.FileSymbols());
		};
		options.GetClipboard = [](std::string& out)
		{
			if (!Application::HasInstance())
				return false;
			out = Application::Get().GetWindow().GetClipboardText();
			return !out.empty();
		};
		options.SetClipboard = [](std::string_view text)
		{
			if (!Application::HasInstance())
				return false;
			Application::Get().GetWindow().SetClipboardText(std::string(text));
			return true;
		};
		if (m_CompletionStubReady)
		{
			options.CompletionIdPrefix = "script.suggest";
			options.Completion = [this](std::string_view linePrefix,
				std::vector<World::LuauCompletionItem>& out)
			{
				m_Completion.Query(linePrefix, 50, out);
			};
			options.Hover = [this](std::string_view linePrefix, std::string_view word,
				World::LuauCompletionItem& out)
			{
				return m_Completion.Describe(linePrefix, word, out);
			};
		}
		const Wui::WuiId editorStateId =
			Wui::HashId(("script.editor:" + m_LogicalPath).c_str());
		if (ctx.Focus() == Wui::HashId("script.editor"))
			ctx.SetFocus(editorStateId);

		if (const auto it = s_LayoutLocations.find(m_LogicalPath); m_Layout && it != s_LayoutLocations.end())
		{
			m_Buffer.SetCaret(std::min(it->second, m_Buffer.Text().size()));
			s_LayoutLocations.erase(it);
			ctx.SetFocus(editorStateId);
		}
		if (ctx.Focus() == editorStateId)
		{
			ctx.SetTextInputActive(true);
			if (m_Layout && !readOnly && ctx.Input().Ctrl &&
				(ctx.WasKeyTriggered(KeyCodes::Z) || ctx.WasKeyTriggered(KeyCodes::Y)))
			{
				PublishLayoutSource();
				std::string error;
				const bool redo = ctx.Input().Shift || ctx.WasKeyTriggered(KeyCodes::Y);
				const bool ok = redo ? m_Layout->Redo(&error) : m_Layout->Undo(&error);
				SyncLayoutSource();
				if (!ok) SetStatus(error, true);
				options.ReadOnly = true; // Prevent the local code buffer from also consuming Ctrl+Z/Y.
			}
		}
		const Wui::WuiCodeEditorResult result =
			Wui::CodeEditor(ctx, editorStateId, editorRect, m_Buffer, options);
		PublishLayoutSource();
		editorNode.Focused = (ctx.Focus() == editorStateId || ctx.Focus() == Wui::HashId("script.editor"));
		accessibility.Register(editorNode);
		if (result.SaveRequested)
			ApplySave(host);
		if (std::fabs(result.UiZoom - m_SessionZoom) > 1e-6f)
			m_SessionZoom = result.UiZoom;
		if (result.ZoomChanged)
			m_ZoomIndicatorUntil = NowSeconds() + 2.0;
	}
}

namespace World
{
	void ScriptEditorPanel::BindDocumentView(EditorViewState& view)
	{
		view.Init(m_ViewId, view.Id);
		view.Text(m_Buffer);
		view.Text(m_DiskComparison);
		view.Copy(m_TreeScroll, m_FontSize, m_PreferenceFontSize, m_SessionZoom);
		view.Fresh(m_FocusAfterSwitch, m_TreeFrame, m_Comparing, m_ComparedRevision,
			m_ZoomIndicatorUntil, m_PendingFormat, m_PendingSave, m_PendingReload);
		view.Init(m_RevealScript, true);
	}
}
