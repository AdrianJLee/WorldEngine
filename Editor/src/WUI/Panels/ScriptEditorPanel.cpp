#include "wldpch.h"
#include "WUI/Panels/ScriptEditorPanel.h"
#include "WUI/Panels/UiDesignerPanel.h"

#include "Core/EditorPreferences.h"
#include "World/Core/Application.h"
#include "World/Core/KeyCodes.h"
#include "World/Scene/Components.h"
#include "World/Script/Runtime/HotReload.h"
#include "World/Script/Tooling/LuauFormatter.h"
#include "World/Script/Tooling/LuauSyntax.h"
#include "World/Utils/Paths.h"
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
#include <utility>

namespace World
{
	namespace
	{
		std::map<std::string, size_t> s_LayoutLocations;
		constexpr float kToolbarButtonHeight = 24.0f;
		constexpr float kStatusHeight = 28.0f;

		double NowSeconds()
		{
			return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
		}

		uint64_t FingerprintText(const std::string& text)
		{
			uint64_t hash = 1469598103934665603ull;
			for (const char c : text)
			{
				hash ^= static_cast<uint8_t>(c);
				hash *= 1099511628211ull;
			}
			return hash;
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
		const std::filesystem::path path(m_LogicalPath);
		const std::string name = path.filename().empty() ? m_LogicalPath : path.filename().string();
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
		if (auto location = s_LayoutLocations.extract(m_LogicalPath); !location.empty())
		{
			location.key() = logical;
			s_LayoutLocations.insert(std::move(location));
		}
		m_DiskPath = current;
		m_LogicalPath = logical;
		m_PanelId = "script:" + logical;
		m_PanelTitle = current.filename().u8string();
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
		if (m_ExternalConflict || FingerprintText(disk) != m_DiskFingerprint)
		{
			error = Wui::Tr("panel.ui_designer.sim.script_conflict", "Resolve the external script change before simulating.") + " " + m_LogicalPath;
			return true;
		}
		source = m_Buffer.Text();
		return true;
	}

	void ScriptEditorPanel::LoadFromDisk()
	{
		m_DiskPath.clear();
		m_DiskBacked = false;
		m_ExternalConflict = false;
		m_IgnoredFingerprint = 0;
		m_ConflictFingerprint = 0;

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
		m_DiskFingerprint = FingerprintText(m_Buffer.Text());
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
			if (ResolveScriptDiskPath(m_LogicalPath, resolved, nullptr))
			{
				LoadFromDisk();
			}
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

		std::string diskText;
		std::string error;
		if (!ReadDiskFile(m_DiskPath, diskText, &error))
			return;
		const uint64_t hash = FingerprintText(diskText);
		if (hash == m_DiskFingerprint)
		{
			m_ExternalConflict = false;
			return;
		}
		if (hash == m_IgnoredFingerprint)
			return;
		if (!m_Buffer.Dirty())
		{
			m_Buffer.SetText(std::move(diskText));
			m_DiskFingerprint = hash;
			m_IgnoredFingerprint = 0;
			m_ExternalConflict = false;
			SetStatus(Wui::Tr("panel.script.status.auto_reloaded",
				"File changed on disk: reloaded automatically"), false);
			return;
		}
		m_ExternalConflict = true;
		m_ConflictFingerprint = hash;
		SetStatus(Wui::Tr("panel.script.status.external_conflict",
			"File changed on disk: Reload = overwrite with the disk version, Keep = continue editing"), true);
	}

	void ScriptEditorPanel::ApplySave(PanelHost& host)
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
				UiDesignerPanel::RequestOpenPath(m_LogicalPath);
				host.ActivatePanel("ui_designer");
			}
			return;
		}
		if (!m_Buffer.Dirty())
		{
			SetStatus(Wui::Tr("panel.script.status.no_changes", "No unsaved changes"), false);
			return;
		}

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
			output.flush();
			if (!output.good())
			{
				output.close();
				std::error_code cleanup;
				std::filesystem::remove(tempPath, cleanup);
				SetStatus(Wui::Tr("panel.script.error.temp_write",
					"Failed to write temporary file (editor content preserved): ") + tempPath.string(), true);
				return;
			}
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
		m_DiskFingerprint = FingerprintText(m_Buffer.Text());
		m_IgnoredFingerprint = 0;
		m_ConflictFingerprint = 0;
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
		m_Buffer.SetText(std::move(text));
		m_DiskFingerprint = FingerprintText(m_Buffer.Text());
		m_IgnoredFingerprint = 0;
		m_ConflictFingerprint = 0;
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
		if (!ctrl || alt)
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

	void ScriptEditorPanel::OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host)
	{
		const Wui::WuiTheme& theme = host.Theme();
		SyncLayoutSource();
		const bool readOnly = host.IsReadOnlyMode() || !m_DiskBacked ||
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

		Wui::PanelBackground(ctx, rect, { 0.09f, 0.095f, 0.105f, 1.0f });

		const float left = rect.X + theme.Pad;
		const float width = std::max(0.0f, rect.W - theme.Pad * 2.0f);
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
		const bool verify = m_Layout && m_Layout->LastSaveState() == UiDocumentSession::SaveState::AwaitingVerification;
		if (button("script.save", verify ? Wui::Tr("panel.script.verify", "Verify") : Wui::Tr("panel.script.save", "Save"), !readOnly))
			ApplySave(host);
		if (button("script.revert", m_Layout ? Wui::Tr("panel.script.refresh", "Refresh") : Wui::Tr("panel.script.revert", "Revert"), !readOnly && m_DiskBacked))
			ApplyReloadFromDisk(host);
		if (button("script.format", Wui::Tr("panel.script.format", "Format"), !readOnly))
			ApplyFormat();
		if (m_Layout && button("script.layout", Wui::Tr("panel.ui_designer.tab.design", "Designer"), true))
		{
			PublishLayoutSource();
			UiDesignerPanel::RequestOpenPath(m_LogicalPath);
			host.ActivatePanel("ui_designer");
		}
		if (button("script.close", Wui::Tr("panel.script.close", "Close"), true))
			host.CloseEditorPanel(m_PanelId);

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

		const std::string reload = Wui::Tr("panel.script.reload", "Reload");
		const std::string keep = Wui::Tr("panel.script.keep", "Keep");
		const float actionW = std::min(std::max(0.0f, (width - theme.PadSmall) * 0.5f),
			std::max(ctx.MeasureTextWidth(reload, theme.FontSizeTitle), ctx.MeasureTextWidth(keep, theme.FontSizeTitle))
			+ theme.Pad * 2.0f);
		const float actionsW = m_ExternalConflict ? actionW * 2.0f + theme.PadSmall : 0.0f;
		const bool stackActions = m_ExternalConflict && width < actionsW + 160.0f;
		const float footerH = stackActions ? kStatusHeight * 2.0f : kStatusHeight;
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
		const float statusW = std::max(0.0f, statusRect.W - (stackActions ? 0.0f : actionsW + theme.PadSmall));
		const Wui::WuiRect statusTextRect { statusRect.X, statusRect.Y, statusW, statusRect.H };
		RegisterReadonlyNode(Wui::HashId("script.status"), "status", "script status",
			m_LogicalPath + "  " + positionToken + status, statusTextRect);
		Wui::LiteralLabel(ctx, statusTextRect, position + status,
			m_StatusIsError ? theme.Danger : theme.TextMuted, theme.FontSizeSmall);

		if (m_ExternalConflict)
		{
			const float actionY = statusRect.Y + (stackActions ? kStatusHeight : 0.0f);
			const Wui::WuiRect keepRect { right - actionW, actionY, actionW, statusRect.H };
			const Wui::WuiRect reloadRect { right - actionsW, actionY, actionW, statusRect.H };
			if (Wui::Button(ctx, Wui::HashId("script.reload_external"), reloadRect, reload, theme))
				ApplyReloadFromDisk(host);
			if (Wui::Button(ctx, Wui::HashId("script.keep_external"), keepRect, keep, theme))
			{
				m_IgnoredFingerprint = m_ConflictFingerprint;
				m_ExternalConflict = false;
				SetStatus(Wui::Tr("panel.script.status.keep_local",
					"Kept your edits (ignoring this version on disk)"), false);
			}
		}

		const Wui::WuiRect editorRect { left, editorTop, width,
			std::max(0.0f, statusRect.Y - theme.PadSmall - editorTop) };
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
