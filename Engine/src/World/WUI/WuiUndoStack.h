#pragma once

#include <cstddef>
#include <functional>
#include <string>
#include <vector>

namespace World::Wui
{
	class WLD_API WuiUndoStack
	{
	public:
		static constexpr size_t MaxDepth = 64;

		struct Entry
		{
			std::string Name;
			std::function<void()> Undo;
			std::function<void()> Redo;
		};

		void Push(std::string name, std::function<void()> undo, std::function<void()> redo);
		bool CanUndo() const { return m_Index > 0; }
		bool CanRedo() const { return m_Index < m_Entries.size(); }
		const std::string& UndoName() const { return CanUndo() ? m_Entries[m_Index - 1].Name : EmptyName(); }
		const std::string& RedoName() const { return CanRedo() ? m_Entries[m_Index].Name : EmptyName(); }
		bool Undo();
		bool Redo();
		void Clear();
		size_t Depth() const { return m_Entries.size(); }

	private:
		static const std::string& EmptyName();
		std::vector<Entry> m_Entries;
		size_t m_Index = 0;
	};
}
