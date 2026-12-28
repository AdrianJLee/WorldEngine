#include "WUI/UiAssetOperations.h"
#include "WUI/Common/ThemeAssetProtection.h"
#include "WUI/UiAssetReferences.h"
#include "WUI/UiDocumentSession.h"
#include "World/WUI/WuiLocalization.h"

#include <algorithm>
#include <cctype>
#include <stdexcept>
#include <utility>
#ifdef _WIN32
#include <Windows.h>
#elif defined(__linux__)
#include <fcntl.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace World
{
	namespace
	{
		namespace fs = std::filesystem;
		using Path = fs::path;
		UiAssetOperations::MoveObserver s_OnMove;
		UiAssetOperations::ScriptDraftReader s_ReadScript;
		std::string s_MoveWarning;

		bool Fail(std::string* error, const std::string& message)
		{
			if (error) *error = message;
			return false;
		}

		bool ReadOnlyTheme(std::string* error)
		{
			return Fail(error, Wui::Tr("panel.theme.asset_read_only",
				"This theme asset is read-only. Copy it to a writable project folder to edit it."));
		}

		bool Directory(const Path& path)
		{
			std::error_code ec;
			return fs::is_directory(path, ec);
		}

		bool IsLayoutFile(const Path& path)
		{
			return UiDocumentSession::IsLayout(path) && !Directory(path);
		}

		bool MoveExclusive(const Path& from, const Path& to, std::string* error)
		{
			// Re-check the actual publication paths, including case-only renames,
			// staged copies and the reference transaction's temporary files.
			if (Editor::ContainsProtectedThemeAssets(from) || Editor::IsProtectedThemeAsset(to))
				return ReadOnlyTheme(error);
			// A separate exists() check cannot prevent a concurrent creator winning
			// between the check and the rename. Never request replacement here.
#ifdef _WIN32
			if (MoveFileExW(from.c_str(), to.c_str(), MOVEFILE_WRITE_THROUGH)) return true;
			const std::error_code ec(static_cast<int>(GetLastError()), std::system_category());
#elif defined(__linux__) && defined(SYS_renameat2)
			if (::syscall(SYS_renameat2, AT_FDCWD, from.c_str(), AT_FDCWD, to.c_str(), 1 /* RENAME_NOREPLACE */) == 0)
				return true;
			const std::error_code ec(errno, std::generic_category());
#else
			const auto ec = std::make_error_code(std::errc::operation_not_supported);
#endif
			return Fail(error, "Cannot move to " + to.u8string() + ": " + ec.message());
		}

		bool CheckPaths(const Path& from, const Path& to, bool moving, std::string* error)
		{
			if (from.empty() || to.empty() || to.filename().empty() || to.filename() == "." || to.filename() == "..")
				return Fail(error, "Choose a file or folder name.");
			if (!fs::exists(from)) return Fail(error, "Asset no longer exists: " + from.u8string());
			if (Editor::IsProtectedThemeAsset(to) || (moving && Editor::ContainsProtectedThemeAssets(from)))
				return ReadOnlyTheme(error);
			if (fs::is_symlink(from)) return Fail(error, "Cannot move or copy a linked asset: " + from.u8string());
			if (Directory(from))
			{
				// Account for case aliases and junctions in the destination path.
				auto parent = fs::weakly_canonical(fs::absolute(to).parent_path());
				for (;;)
				{
					if (fs::equivalent(parent, from)) return Fail(error, "Cannot place a folder inside itself.");
					if (parent == parent.root_path()) break;
					parent = parent.parent_path();
				}
			}
			else if (IsLayoutFile(from) != UiDocumentSession::IsLayout(to) ||
				UiDocumentSession::IsLuau(from) != UiDocumentSession::IsLuau(to))
				return Fail(error, "Choose Convert copy to change a UI layout format.");
			return true;
		}
	}

	UiAssetOperations::Path UiAssetOperations::Extension(const Path& path)
	{
		if (Directory(path)) return {};
		if (UiDocumentSession::IsLuau(path)) return path.stem().extension().native() + path.extension().native();
		return path.extension();
	}

	UiAssetOperations::Path UiAssetOperations::Stem(const Path& path)
	{
		if (Directory(path)) return path.filename();
		return UiDocumentSession::IsLuau(path) ? path.stem().stem() : path.stem();
	}

	UiAssetOperations::Path UiAssetOperations::RenamedFile(const Path& source, const Path& enteredName)
	{
		if (enteredName.empty() || Directory(source)) return enteredName;
		if (!UiDocumentSession::IsLayout(source))
		{
			Path result = enteredName;
			if (!enteredName.has_extension()) result += source.extension();
			return result;
		}
		if (UiDocumentSession::IsLayout(enteredName)) return enteredName;
		auto name = enteredName;
		if (UiDocumentSession::IsLuau(source))
		{
			auto ext = name.extension().u8string();
			std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return char(std::tolower(c)); });
			if (ext == ".ui" || ext == ".luau") name = name.stem();
		}
		name += Extension(source);
		return name;
	}

	UiAssetOperations::Path UiAssetOperations::CopyDestination(const Path& source, const Path& directory)
	{
		Path target = directory / source.filename();
		const auto stem = Stem(source), extension = Extension(source);
		for (unsigned int n = 1; fs::exists(target) || UiDocumentSession::Find(target); ++n)
		{
			target = directory / stem;
			target += "-Copy(" + std::to_string(n) + ")";
			target += extension;
		}
		return target;
	}

	void UiAssetOperations::SetMoveObserver(MoveObserver observer)
	{
		s_OnMove = std::move(observer);
	}

	void UiAssetOperations::SetScriptDraftReader(ScriptDraftReader reader)
	{
		s_ReadScript = std::move(reader);
	}

	const std::string& UiAssetOperations::LastMoveWarning()
	{
		return s_MoveWarning;
	}

	bool UiAssetOperations::RemapEntry(const Path& root, const Path& from, const Path& to, std::string& entry)
	{
		return UiAssetReferences::RemapEntry(root, from, to, entry);
	}

	bool UiAssetOperations::Move(const Path& source, const Path& target, std::string* error)
	{
		s_MoveWarning.clear();
		if (error) error->clear();
		try
		{
			if (!CheckPaths(source, target, true, error)) return false;
			const auto from = fs::absolute(source).lexically_normal(), to = fs::absolute(target).lexically_normal();
			if (from == to) return true;
			if (!UiAssetReferences::Move(from, to, MoveExclusive, s_ReadScript, s_MoveWarning, error))
				return false;
			// Disk and sessions have committed. A view refresh failure must not
			// invite a retry of an already successful move.
			try { if (s_OnMove) s_OnMove(from, to); }
			catch (const std::exception& ex)
			{
				if (!s_MoveWarning.empty()) s_MoveWarning += '\n';
				s_MoveWarning += "Moved to " + to.u8string() + ". Reopen the affected views. " + ex.what();
			}
			return true;
		}
		catch (const std::exception& ex) { return Fail(error, ex.what()); }
	}

	bool UiAssetOperations::Copy(const Path& source, const Path& target, std::string* error)
	{
		if (error) error->clear();
		try
		{
			if (!CheckPaths(source, target, false, error)) return false;
			if (fs::exists(target) || UiDocumentSession::Find(target))
				return Fail(error, "Copy destination already exists: " + target.u8string());
			if (!Directory(source))
			{
				if (IsLayoutFile(source)) return UiDocumentSession::CopyLayout(source, target, error);
				return fs::copy_file(source, target) || Fail(error, "Could not copy " + source.u8string());
			}

			// Publish a complete tree at once. Never modify a pre-existing folder,
			// even if a different process creates it while the copy is in progress.
			const Path staging = target.parent_path() / (".ui-copy-" + UI::NewUiKey());
			if (Editor::IsProtectedThemeAsset(staging)) return ReadOnlyTheme(error);
			if (!fs::create_directory(staging)) return Fail(error, "Could not reserve a new copy folder.");
			struct StagingGuard
			{
				Path Root;
				~StagingGuard() { if (!Root.empty()) { std::error_code ec; fs::remove_all(Root, ec); } }
			} guard { staging };
			for (const auto& entry : fs::recursive_directory_iterator(source))
			{
				if (entry.is_symlink()) return Fail(error, "Cannot copy a linked asset: " + entry.path().u8string());
				const Path relative = entry.path().lexically_relative(source);
				// A writable parent named ui can still introduce a reserved
				// theme-packs subtree when the staged directory is published.
				const Path dest = staging / relative;
				if (Editor::IsProtectedThemeAsset(target / relative) || Editor::IsProtectedThemeAsset(dest))
					return ReadOnlyTheme(error);
				if (UiDocumentSession::Find(target / relative))
					return Fail(error, "An open draft occupies " + (target / relative).u8string());
				if (entry.is_directory()) fs::create_directory(dest);
				else if (!Copy(entry.path(), dest, error))
				{
					// Only this unpublished staging tree is being rolled back.
					if (auto staged = UiDocumentSession::Find(dest)) staged->Discard(staged->Revision());
					return false;
				}
			}
			if (!MoveExclusive(staging, target, error)) return false;
			guard.Root.clear();
			return true;
		}
		catch (const std::exception& ex) { return Fail(error, ex.what()); }
	}
}
