#pragma once

#include <filesystem>
#include <functional>
#include <string>

namespace World
{
	// Content browser operations run on the editor thread. A layout module's
	// compound extension determines both its importer and the editor opening it.
	class UiAssetOperations
	{
	public:
		using Path = std::filesystem::path;
		using MoveObserver = std::function<void(const Path&, const Path&)>;
		using ScriptDraftReader = std::function<bool(const Path&, std::string&, std::string&)>;

		static Path Stem(const Path& path);
		static Path Extension(const Path& path);
		static Path RenamedFile(const Path& source, const Path& enteredName);
		static Path CopyDestination(const Path& source, const Path& directory);
		static bool Move(const Path& source, const Path& target, std::string* error);
		static bool Copy(const Path& source, const Path& target, std::string* error);
		static void SetMoveObserver(MoveObserver observer);
		static void SetScriptDraftReader(ScriptDraftReader reader);
		static const std::string& LastMoveWarning();
		// Called by the shell only after a successful move, including a directory.
		static bool RemapEntry(const Path& contentRoot, const Path& from, const Path& to, std::string& entry);
	};
}
