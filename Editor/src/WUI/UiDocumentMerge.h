#pragma once

#include "World/UI/UiDocument.h"

#include <map>
#include <string>
#include <vector>

namespace World
{
	enum class UiMergeChoice { Current, Candidate };
	using UiMergeChoices = std::map<std::string, UiMergeChoice>;

	struct UiMergeConflict
	{
		std::string Path, Base, Current, Candidate;
		bool RejectOnly = false; // Invalid results cannot replace a working draft.
	};

	struct UiMergeResult
	{
		UI::UiDocument Document;
		std::vector<UiMergeConflict> Conflicts;
		std::string Error;
		bool Complete() const { return Conflicts.empty() && Error.empty(); }
	};

	// Unresolved fields retain the current value in the preview. Callers must
	// never publish a preview until all choices have been checked again.
	UiMergeResult MergeUiDocuments(const UI::UiDocument& base, const UI::UiDocument& current,
		const UI::UiDocument& candidate, const UiMergeChoices& choices = {});
}
