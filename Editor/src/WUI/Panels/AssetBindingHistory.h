#pragma once

#include "World/Core/KeyCodes.h"
#include "World/WUI/WuiContext.h"
#include "World/WUI/WuiUndoStack.h"

#include <cstdint>
#include <memory>
#include <utility>

namespace World::Editor
{
	// Owned by a single panel. Clear on document replacement or a structural
	// edit that invalidates the identities captured by the field bindings.
	class AssetBindingHistory
	{
	public:
		void Clear() { m_Stack.Clear(); }

		// Replay must verify the expected current value and the target identity
		// before writing. A stale binding invalidates the remaining history.
		template<class Value, class Apply>
		void Push(std::string label, Value before, Value after, Apply apply)
		{
			auto change = std::make_shared<std::pair<Value, Value>>(std::move(before), std::move(after));
			m_Stack.Push(std::move(label),
				[this, change, apply] { m_Applied = apply(change->second, change->first); },
				[this, change, apply] { m_Applied = apply(change->first, change->second); });
		}

		bool OnShortcut(uint32_t keyCode, bool ctrl, bool shift, bool alt)
		{
			if (!ctrl || alt || Wui::WuiTextFocus::Get().BlocksShortcuts())
				return false;
			const bool undo = keyCode == KeyCodes::Z && !shift;
			const bool redo = (keyCode == KeyCodes::Y && !shift) || (keyCode == KeyCodes::Z && shift);
			if (!undo && !redo)
				return false;

			m_Applied = true;
			if (redo)
				m_Stack.Redo();
			else
				m_Stack.Undo();
			if (!m_Applied)
				Clear();
			// Never forward an exhausted asset history to the scene's undo stack.
			return true;
		}

	private:
		Wui::WuiUndoStack m_Stack;
		bool m_Applied = true;
	};
}
