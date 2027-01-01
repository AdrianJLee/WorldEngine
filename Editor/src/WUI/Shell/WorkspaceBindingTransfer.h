#pragma once

#include "World/WUI/WuiContext.h"

#include <algorithm>
#include <vector>

namespace World
{
	// Called only between frames, after both layouts have been validated.
	// An unvisited page may have no live state. A conflicting destination,
	// however, rejects the entire batch before any edit or focus is moved.
	inline bool TransferWorkspaceBindings(Wui::WuiContext& from, Wui::WuiContext& to, std::vector<uint64_t> scopes)
	{
		if (&from == &to) return true;
		scopes.erase(std::remove_if(scopes.begin(), scopes.end(),
			[&](uint64_t scope) { return !from.HasBindingScopeState(scope); }), scopes.end());
		for (auto it = scopes.begin(); it != scopes.end(); ++it)
			if (std::find(scopes.begin(), it, *it) != it || !from.CanMoveBindingScopeTo(*it, to)) return false;

		for (size_t i = 0; i < scopes.size(); ++i)
			if (!from.MoveBindingScopeTo(scopes[i], to))
			{
				while (i) to.MoveBindingScopeTo(scopes[--i], from);
				return false;
			}
		return true;
	}
}
