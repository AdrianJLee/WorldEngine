#pragma once

#include "World/Core/Export.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace World::Wui
{
	//
	class WLD_API WuiTextBuffer
	{
	public:
		enum class Motion
		{
			Left,
			Right,
			Up,
			Down,
			WordLeft,
			WordRight,
			LineStart,
			LineEnd,
			DocStart,
			DocEnd,
			PageUp,
			PageDown,
		};

		static constexpr int kUndoStepLimit = 200;
		static constexpr size_t kUndoByteLimit = 2u * 1024u * 1024u;

		void SetText(std::string text);
		const std::string& Text() const { return m_Text; }
		bool Dirty() const { return m_CurrentState != m_SavedState; }
		void MarkSaved() { m_SavedState = m_CurrentState; }
		uint64_t Revision() const { return m_Revision; }

		int LineCount() const { return static_cast<int>(m_LineStarts.size()); }
		std::pair<size_t, size_t> LineRange(int line) const;
		int LineOfOffset(size_t offset) const;
		int ColumnOfOffset(size_t offset) const;

		size_t Caret() const { return m_Caret; }
		size_t Anchor() const { return m_Anchor; }
		void SetCaret(size_t offset, bool keepAnchor = false);
		std::pair<size_t, size_t> Selection() const;
		bool HasSelection() const { return m_Anchor != m_Caret; }
		void SelectAll();

		bool Copy(std::string& out) const;
		bool Cut(std::string& out);

		void InsertAtCaret(std::string_view text);
		void Backspace();
		void DeleteForward();
		void InsertNewline();
		void IndentSelection(bool outdent);
		bool Paste(std::string_view text);
		bool ReplaceRange(size_t start, size_t end, std::string_view text);

		void MoveCaret(Motion motion, bool extend, int pageLines = 1);

		bool CanUndo() const { return !m_Undo.empty(); }
		bool CanRedo() const { return !m_Redo.empty(); }
		bool Undo();
		bool Redo();
		void BreakUndoGroup() { m_UndoOpen = false; }
		bool ReplaceAll(std::string text);

		static size_t PrevCodepointBoundary(const std::string& text, size_t offset);
		static size_t NextCodepointBoundary(const std::string& text, size_t offset);

	private:
		enum class EditKind : uint8_t
		{
			Insert,
			Backspace,
			Delete,
			Replace,
		};

		struct Edit
		{
			EditKind Kind = EditKind::Replace;
			size_t Offset = 0;
			std::string Erased;
			std::string Inserted;
			size_t CaretBefore = 0, AnchorBefore = 0;
			size_t CaretAfter = 0, AnchorAfter = 0;
			uint64_t StateBefore = 0, StateAfter = 0;
		};

		void CommitEdit(EditKind kind, size_t offset, std::string erased, std::string inserted,
			size_t caretAfter, size_t anchorAfter);
		void RecordUndo(Edit entry);
		void TrimHistory();
		void RebuildLines();
		size_t ClampOffset(size_t offset) const;
		int AdvanceColumn(int column, uint32_t codepoint) const;
		int VisualColumn(size_t offset) const;
		size_t OffsetAtColumn(int line, int column) const;
		void MoveVertical(int deltaLines, bool extend);
		void ApplyCaret(size_t offset, bool extend);
		size_t PrevWordBoundary(size_t offset) const;
		size_t NextWordBoundary(size_t offset) const;
		std::string LineTerminatorAt(size_t offset) const;

		std::string m_Text;
		std::vector<size_t> m_LineStarts { 0 };
		size_t m_Caret = 0;
		size_t m_Anchor = 0;
		int m_DesiredColumn = -1;
		std::vector<Edit> m_Undo;
		std::vector<Edit> m_Redo;
		size_t m_UndoBytes = 0;
		bool m_UndoOpen = false;
		uint64_t m_Revision = 0;
		uint64_t m_CurrentState = 0;
		uint64_t m_SavedState = 0;
		uint64_t m_NextState = 0;
	};
}
