#pragma once

#include "WUI/UiAssetOperations.h"

namespace World
{
	// Internal to editor asset operations. The supplied mover must atomically
	// fail if the destination exists, including during recovery.
	class UiAssetReferences
	{
	public:
		using Path = UiAssetOperations::Path;
		using ExclusiveMove = std::function<bool(const Path&, const Path&, std::string*)>;
		static bool Move(const Path& from, const Path& to, const ExclusiveMove& move,
			const UiAssetOperations::ScriptDraftReader& script, std::string& warning, std::string* error);
		static bool RemapEntry(const Path& root, const Path& from, const Path& to, std::string& entry);
	};
}
