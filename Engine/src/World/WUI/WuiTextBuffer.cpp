#include "wldpch.h"
#include "World/WUI/WuiTextBuffer.h"

#include <algorithm>

namespace World::Wui
{
	namespace
	{
		// Keep the common prefix/suffix on UTF-8 code point boundaries.
		std::pair<size_t, size_t> UnchangedEnds(std::string_view before, std::string_view after)
		{
			const auto continuation = [](std::string_view s, size_t i) {
				return i < s.size() && (static_cast<unsigned char>(s[i]) & 0xC0u) == 0x80u;
			};
			size_t prefix = 0, suffix = 0;
			while (prefix < std::min(before.size(), after.size()) && before[prefix] == after[prefix])
				++prefix;
			while (prefix && (continuation(before, prefix) || continuation(after, prefix))) --prefix;
			while (suffix < std::min(before.size(), after.size()) - prefix &&
				before[before.size() - suffix - 1] == after[after.size() - suffix - 1])
				++suffix;
			while (suffix && (continuation(before, before.size() - suffix) ||
				continuation(after, after.size() - suffix))) --suffix;
			return {prefix, suffix};
		}

		size_t CodepointLength(unsigned char lead)
		{
			if (lead >= 0xF0)
				return 4;
			if (lead >= 0xE0)
				return 3;
			if (lead >= 0xC0)
				return 2;
			return 1;
		}

		uint32_t DecodeCodepoint(const std::string& text, size_t offset, size_t& length)
		{
			const unsigned char lead = static_cast<unsigned char>(text[offset]);
			length = CodepointLength(lead);
			if (offset + length > text.size())
			{
				length = 1;
				return 0xFFFD;
			}
			uint32_t codepoint = 0;
			switch (length)
			{
				case 1: codepoint = lead; break;
				case 2: codepoint = lead & 0x1Fu; break;
				case 3: codepoint = lead & 0x0Fu; break;
				default: codepoint = lead & 0x07u; break;
			}
			for (size_t i = 1; i < length; ++i)
				codepoint = (codepoint << 6) | (static_cast<unsigned char>(text[offset + i]) & 0x3Fu);
			return codepoint;
		}

		bool IsWordCodepoint(uint32_t codepoint)
		{
			return codepoint >= 0x80
				|| (codepoint >= '0' && codepoint <= '9')
				|| (codepoint >= 'A' && codepoint <= 'Z')
				|| (codepoint >= 'a' && codepoint <= 'z')
				|| codepoint == '_';
		}
	}

	size_t WuiTextBuffer::PrevCodepointBoundary(const std::string& text, size_t offset)
	{
		if (offset == 0)
			return 0;
		if (offset > text.size())
			offset = text.size();
		--offset;
		while (offset > 0 && (static_cast<unsigned char>(text[offset]) & 0xC0) == 0x80)
			--offset;
		return offset;
	}

	size_t WuiTextBuffer::NextCodepointBoundary(const std::string& text, size_t offset)
	{
		if (offset >= text.size())
			return text.size();
		size_t length = CodepointLength(static_cast<unsigned char>(text[offset]));
		if (offset + length > text.size())
			length = 1;
		return offset + length;
	}

	struct WuiTextBuffer::ViewCursor
	{
		size_t Caret, Anchor;
		int Column;
		uint64_t Id;
	};

	WuiTextBuffer::Cursor WuiTextBuffer::CreateViewCursor()
	{
		auto cursor = std::make_shared<ViewCursor>(ViewCursor {m_Caret, m_Anchor, m_DesiredColumn, ++m_NextViewId});
		auto& parked = m_Views.Parked;
		parked.erase(std::remove_if(parked.begin(), parked.end(), [](const auto& p) { return p.expired(); }), parked.end());
		parked.emplace_back(cursor);
		return cursor;
	}

	void WuiTextBuffer::SwapViewCursor(const Cursor& cursor) noexcept
	{
		if (!cursor) return;
		std::swap(m_Caret, cursor->Caret);
		std::swap(m_Anchor, cursor->Anchor);
		std::swap(m_DesiredColumn, cursor->Column);
		std::swap(m_Views.Active, cursor->Id);
	}

	void WuiTextBuffer::MapCursors(size_t offset, size_t erased, size_t inserted, const Edit* history, bool redo)
	{
		const auto map = [&](size_t pos, bool upper) {
			if (pos < offset || (pos == offset && (erased || upper))) return pos;
			if (pos < offset + erased) return offset + (upper ? inserted : 0);
			return pos - erased + inserted;
		};
		const auto update = [&](size_t& caret, size_t& anchor, int& column, uint64_t id) {
			if (history && history->ViewId == id)
			{
				caret = ClampOffset(redo ? history->CaretAfter : history->CaretBefore);
				anchor = ClampOffset(redo ? history->AnchorAfter : history->AnchorBefore);
			}
			else
			{
				const auto before = caret;
				caret = ClampOffset(map(before, before > anchor));
				anchor = ClampOffset(map(anchor, anchor > before));
			}
			column = -1;
		};
		if (history) update(m_Caret, m_Anchor, m_DesiredColumn, m_Views.Active);
		for (const auto& weak : m_Views.Parked)
			if (auto cursor = weak.lock())
				update(cursor->Caret, cursor->Anchor, cursor->Column, cursor->Id);
	}

	void WuiTextBuffer::SetText(std::string text)
	{
		if (m_Views.Parked.empty()) m_Text = std::move(text);
		else
		{
			const auto [prefix, suffix] = UnchangedEnds(m_Text, text);
			m_Text.swap(text);
			MapCursors(prefix, text.size() - prefix - suffix, m_Text.size() - prefix - suffix);
		}
		m_Caret = 0;
		m_Anchor = 0;
		m_DesiredColumn = -1;
		m_Undo.clear();
		m_Redo.clear();
		m_UndoBytes = 0;
		m_UndoOpen = false;
		RebuildLines();
		++m_Revision;
		m_CurrentState = ++m_NextState;
		m_SavedState = m_CurrentState;
	}

	bool WuiTextBuffer::ReplaceAll(std::string text)
	{
		if (text == m_Text)
			return false;
		const auto [prefix, suffix] = UnchangedEnds(m_Text, text);
		std::string erased = m_Text.substr(prefix, m_Text.size() - prefix - suffix);
		std::string inserted = text.substr(prefix, text.size() - prefix - suffix);
		CommitEdit(EditKind::Replace, prefix, std::move(erased), std::move(inserted),
			std::min(m_Caret, text.size()), std::min(m_Anchor, text.size()));
		return true;
	}

	bool WuiTextBuffer::RebaseExternal(std::string_view saved, std::string_view disk)
	{
		if (saved == disk) return true;
		// Require a continuous path back to the saved text. A trimmed history
		// or an undo past the save point must go through explicit comparison.
		auto undo = m_Undo;
		auto redo = m_Redo;
		size_t first = undo.size();
		auto state = m_CurrentState;
		std::string reconstructed = m_Text;
		while (state != m_SavedState)
		{
			if (!first) return false;
			const auto& edit = undo[--first];
			if (edit.StateAfter != state || edit.Offset > reconstructed.size() ||
				reconstructed.compare(edit.Offset, edit.Inserted.size(), edit.Inserted) != 0)
				return false;
			reconstructed.replace(edit.Offset, edit.Inserted.size(), edit.Erased);
			state = edit.StateBefore;
		}
		if (std::string_view(reconstructed) != saved) return false;

		// Preserve unchanged lines between separate disk edits. If line
		// alignment changed, treat the changed region as one conservative hunk.
		struct Hunk { size_t Offset, Erased; std::string Inserted; };
		std::vector<Hunk> hunks;
		const auto [start, tail] = UnchangedEnds(saved, disk);
		const auto oldText = saved.substr(start, saved.size() - start - tail);
		const auto newText = disk.substr(start, disk.size() - start - tail);
		size_t a = 0, b = 0;
		while (true)
		{
			const auto left = oldText.find('\n', a), right = newText.find('\n', b);
			if ((left == std::string_view::npos) != (right == std::string_view::npos) ||
				hunks.size() >= static_cast<size_t>(kUndoStepLimit))
			{
				hunks = {{start, oldText.size(), std::string(newText)}};
				break;
			}
			const auto before = oldText.substr(a, left - a), after = newText.substr(b, right - b);
			if (before != after)
			{
				const auto [prefix, suffix] = UnchangedEnds(before, after);
				hunks.push_back({start + a + prefix, before.size() - prefix - suffix,
					std::string(after.substr(prefix, after.size() - prefix - suffix))});
			}
			if (left == std::string_view::npos) break;
			a = left + 1;
			b = right + 1;
		}

		// Project each disk hunk through the local operations, adjusting the
		// operations in the opposite direction. Nothing live is modified here.
		for (auto h = hunks.rbegin(); h != hunks.rend(); ++h)
		{
			size_t at = h->Offset;
			const size_t erased = h->Erased, inserted = h->Inserted.size();
			const auto shift = [&](size_t pos) {
				if (pos < at) return pos;
				return pos < at + erased ? at : pos - erased + inserted;
			};
			const auto project = [&](Edit& edit) {
				edit.CaretBefore = shift(edit.CaretBefore);
				edit.AnchorBefore = shift(edit.AnchorBefore);
				if (edit.Offset == at && (edit.Erased.empty() || !erased)) return false;
				if (edit.Offset + edit.Erased.size() <= at)
					at = at - edit.Erased.size() + edit.Inserted.size();
				else if (at + erased <= edit.Offset)
					edit.Offset = edit.Offset - erased + inserted;
				else return false;
				edit.CaretAfter = shift(edit.CaretAfter);
				edit.AnchorAfter = shift(edit.AnchorAfter);
				return true;
			};
			for (size_t i = first; i < undo.size(); ++i)
				if (!project(undo[i])) return false;
			if (at > m_Text.size() || erased > m_Text.size() - at ||
				std::string_view(m_Text).substr(at, erased) != saved.substr(h->Offset, erased)) return false;
			h->Offset = at;
			for (auto it = redo.rbegin(); it != redo.rend(); ++it)
				if (!project(*it)) return false;
		}

		Edit external;
		external.ViewId = UINT64_MAX; // No view initiated this operation.
		external.Offset = start;
		external.Erased = std::string(oldText);
		external.Inserted = std::string(newText);
		external.StateBefore = m_SavedState;
		external.StateAfter = ++m_NextState;
		if (first < undo.size()) undo[first].StateBefore = external.StateAfter;
		else
		{
			m_CurrentState = external.StateAfter;
			if (!redo.empty()) redo.back().StateBefore = external.StateAfter;
		}
		m_SavedState = external.StateAfter;
		if (first)
		{
			// Keep the old save point reachable without treating the external
			// edit as a local change on the new side of the baseline.
			undo.insert(undo.begin() + first, external);
			m_UndoBytes += external.Erased.size() + external.Inserted.size();
		}
		for (auto h = hunks.rbegin(); h != hunks.rend(); ++h)
		{
			m_Text.replace(h->Offset, h->Erased, h->Inserted);
			MapCursors(h->Offset, h->Erased, h->Inserted.size(), &external);
		}
		m_Undo = std::move(undo);
		m_Redo = std::move(redo);
		BreakUndoGroup();
		TrimHistory();
		RebuildLines();
		++m_Revision;
		return true;
	}

	void WuiTextBuffer::RebuildLines()
	{
		m_LineStarts.clear();
		m_LineStarts.push_back(0);
		for (size_t i = 0; i < m_Text.size(); ++i)
			if (m_Text[i] == '\n')
				m_LineStarts.push_back(i + 1);
	}

	size_t WuiTextBuffer::ClampOffset(size_t offset) const
	{
		if (offset >= m_Text.size())
			return m_Text.size();
		while (offset > 0 && (static_cast<unsigned char>(m_Text[offset]) & 0xC0) == 0x80)
			--offset;
		return offset;
	}

	std::pair<size_t, size_t> WuiTextBuffer::LineRange(int line) const
	{
		if (m_LineStarts.empty())
			return { 0, 0 };
		line = std::max(0, std::min(line, LineCount() - 1));
		const size_t start = m_LineStarts[static_cast<size_t>(line)];
		size_t end = (line + 1 < LineCount()) ? m_LineStarts[static_cast<size_t>(line) + 1] : m_Text.size();
		if (end > start && m_Text[end - 1] == '\n')
			--end;
		return { start, end };
	}

	int WuiTextBuffer::LineOfOffset(size_t offset) const
	{
		offset = std::min(offset, m_Text.size());
		const auto it = std::upper_bound(m_LineStarts.begin(), m_LineStarts.end(), offset);
		const ptrdiff_t index = it - m_LineStarts.begin() - 1;
		return static_cast<int>(std::max<ptrdiff_t>(0, index));
	}

	int WuiTextBuffer::AdvanceColumn(int column, uint32_t codepoint) const
	{
		if (codepoint == '\t')
			return column + 4;
		if (codepoint == '\r')
			return column;
		return column + 1;
	}

	int WuiTextBuffer::VisualColumn(size_t offset) const
	{
		const int line = LineOfOffset(offset);
		const auto [start, end] = LineRange(line);
		const size_t stop = std::min(offset, end);
		int column = 0;
		for (size_t i = start; i < stop;)
		{
			size_t length = 1;
			const uint32_t codepoint = DecodeCodepoint(m_Text, i, length);
			column = AdvanceColumn(column, codepoint);
			i += length;
		}
		return column;
	}

	int WuiTextBuffer::ColumnOfOffset(size_t offset) const
	{
		return VisualColumn(std::min(offset, m_Text.size()));
	}

	size_t WuiTextBuffer::OffsetAtColumn(int line, int column) const
	{
		const auto [start, end] = LineRange(line);
		int current = 0;
		size_t offset = start;
		while (offset < end)
		{
			size_t length = 1;
			const uint32_t codepoint = DecodeCodepoint(m_Text, offset, length);
			const int next = AdvanceColumn(current, codepoint);
			if (next > column)
				break;
			current = next;
			offset += length;
		}
		return offset;
	}

	std::pair<size_t, size_t> WuiTextBuffer::Selection() const
	{
		return m_Anchor <= m_Caret ? std::make_pair(m_Anchor, m_Caret) : std::make_pair(m_Caret, m_Anchor);
	}

	void WuiTextBuffer::SetCaret(size_t offset, bool keepAnchor)
	{
		m_Caret = ClampOffset(offset);
		if (!keepAnchor)
			m_Anchor = m_Caret;
		m_DesiredColumn = -1;
		BreakUndoGroup();
	}

	void WuiTextBuffer::SelectAll()
	{
		m_Anchor = 0;
		m_Caret = m_Text.size();
		m_DesiredColumn = -1;
		BreakUndoGroup();
	}

	bool WuiTextBuffer::Copy(std::string& out) const
	{
		if (!HasSelection())
			return false;
		const auto [start, end] = Selection();
		out.assign(m_Text, start, end - start);
		return true;
	}

	bool WuiTextBuffer::Cut(std::string& out)
	{
		if (!HasSelection())
			return false;
		const auto [start, end] = Selection();
		out.assign(m_Text, start, end - start);
		CommitEdit(EditKind::Replace, start, out, std::string(), start, start);
		return true;
	}

	bool WuiTextBuffer::Paste(std::string_view text)
	{
		if (text.empty())
			return false;
		const auto [selStart, selEnd] = Selection();
		const size_t offset = HasSelection() ? selStart : m_Caret;
		std::string erased;
		if (HasSelection())
			erased.assign(m_Text, selStart, selEnd - selStart);
		const size_t caretAfter = offset + text.size();
		CommitEdit(EditKind::Replace, offset, std::move(erased), std::string(text), caretAfter, caretAfter);
		return true;
	}

	void WuiTextBuffer::InsertAtCaret(std::string_view text)
	{
		if (text.empty())
			return;
		if (HasSelection())
		{
			const auto [selStart, selEnd] = Selection();
			const size_t caretAfter = selStart + text.size();
			CommitEdit(EditKind::Replace, selStart, m_Text.substr(selStart, selEnd - selStart), std::string(text),
				caretAfter, caretAfter);
			return;
		}
		const size_t caretAfter = m_Caret + text.size();
		CommitEdit(EditKind::Insert, m_Caret, std::string(), std::string(text), caretAfter, caretAfter);
	}

	bool WuiTextBuffer::ReplaceRange(size_t start, size_t end, std::string_view text)
	{
		start = ClampOffset(std::min(start, m_Text.size()));
		end = ClampOffset(std::max(end, start));
		const std::string_view erased(m_Text.data() + start, end - start);
		if (erased.empty() && text.empty())
			return false;
		if (erased == text)
			return false;
		const size_t caretAfter = start + text.size();
		CommitEdit(EditKind::Replace, start, std::string(erased), std::string(text), caretAfter, caretAfter);
		return true;
	}

	void WuiTextBuffer::Backspace()
	{
		if (HasSelection())
		{
			const auto [selStart, selEnd] = Selection();
			CommitEdit(EditKind::Replace, selStart, m_Text.substr(selStart, selEnd - selStart), std::string(),
				selStart, selStart);
			return;
		}
		if (m_Caret == 0)
			return;
		const size_t start = PrevCodepointBoundary(m_Text, m_Caret);
		CommitEdit(EditKind::Backspace, start, m_Text.substr(start, m_Caret - start), std::string(), start, start);
	}

	void WuiTextBuffer::DeleteForward()
	{
		if (HasSelection())
		{
			const auto [selStart, selEnd] = Selection();
			CommitEdit(EditKind::Replace, selStart, m_Text.substr(selStart, selEnd - selStart), std::string(),
				selStart, selStart);
			return;
		}
		if (m_Caret >= m_Text.size())
			return;
		const size_t end = NextCodepointBoundary(m_Text, m_Caret);
		CommitEdit(EditKind::Delete, m_Caret, m_Text.substr(m_Caret, end - m_Caret), std::string(), m_Caret, m_Caret);
	}

	std::string WuiTextBuffer::LineTerminatorAt(size_t offset) const
	{
		const int line = LineOfOffset(offset);
		const auto [start, end] = LineRange(line);
		const bool crlf = end > start && m_Text[end - 1] == '\r' && end < m_Text.size() && m_Text[end] == '\n';
		if (crlf && offset == end)
			return "\n";
		return crlf ? "\r\n" : "\n";
	}

	void WuiTextBuffer::InsertNewline()
	{
		if (HasSelection())
		{
			const auto [selStart, selEnd] = Selection();
			std::string inserted = LineTerminatorAt(selStart);
			const size_t caretAfter = selStart + inserted.size();
			CommitEdit(EditKind::Replace, selStart, m_Text.substr(selStart, selEnd - selStart), std::move(inserted),
				caretAfter, caretAfter);
			return;
		}
		const int line = LineOfOffset(m_Caret);
		const auto [start, end] = LineRange(line);
		std::string inserted = LineTerminatorAt(m_Caret);
		size_t indentEnd = start;
		while (indentEnd < end && (m_Text[indentEnd] == ' ' || m_Text[indentEnd] == '\t'))
			++indentEnd;
		if (indentEnd > m_Caret)
			indentEnd = m_Caret;
		inserted.append(m_Text, start, indentEnd - start);
		const size_t caretAfter = m_Caret + inserted.size();
		CommitEdit(EditKind::Replace, m_Caret, std::string(), std::move(inserted), caretAfter, caretAfter);
	}

	void WuiTextBuffer::IndentSelection(bool outdent)
	{
		const auto [selStart, selEnd] = Selection();
		const int firstLine = LineOfOffset(selStart);
		int lastLine = LineOfOffset(selEnd);
		const bool multiLine = selEnd > selStart && lastLine > firstLine;
		if (multiLine && selEnd == LineRange(lastLine).first)
			--lastLine;

		if (!multiLine)
		{
			if (!outdent)
			{
				InsertAtCaret("    ");
				return;
			}
			const auto [start, end] = LineRange(firstLine);
			size_t removeEnd = start;
			int removed = 0;
			while (removeEnd < end && removed < 4 && m_Text[removeEnd] == ' ')
			{
				++removeEnd;
				++removed;
			}
			if (removed == 0 && removeEnd < end && m_Text[removeEnd] == '\t')
				++removeEnd;
			if (removeEnd == start)
				return;
			const size_t shift = removeEnd - start;
			const size_t caretAfter = m_Caret > removeEnd ? m_Caret - shift : start;
			const size_t anchorAfter = m_Anchor > removeEnd ? m_Anchor - shift : start;
			CommitEdit(EditKind::Replace, start, m_Text.substr(start, shift), std::string(), caretAfter, anchorAfter);
			return;
		}

		const size_t blockStart = LineRange(firstLine).first;
		const size_t blockEnd = LineRange(lastLine).second;
		std::string transformed;
		transformed.reserve(blockEnd - blockStart + static_cast<size_t>(lastLine - firstLine + 1) * 4);
		for (int line = firstLine; line <= lastLine; ++line)
		{
			const auto [lineStart, lineEnd] = LineRange(line);
			std::string_view content(m_Text.data() + lineStart, lineEnd - lineStart);
			if (outdent)
			{
				size_t remove = 0;
				while (remove < content.size() && remove < 4 && content[remove] == ' ')
					++remove;
				if (remove == 0 && !content.empty() && content[0] == '\t')
					remove = 1;
				transformed.append(content.substr(remove));
			}
			else
			{
				transformed.append("    ");
				transformed.append(content);
			}
			if (line < lastLine)
				transformed.push_back('\n');
		}
		const size_t caretAfter = blockStart + transformed.size();
		CommitEdit(EditKind::Replace, blockStart, m_Text.substr(blockStart, blockEnd - blockStart),
			std::move(transformed), caretAfter, blockStart);
	}

	size_t WuiTextBuffer::PrevWordBoundary(size_t offset) const
	{
		size_t i = ClampOffset(offset);
		while (i > 0)
		{
			const size_t prev = PrevCodepointBoundary(m_Text, i);
			size_t length = 1;
			const uint32_t codepoint = DecodeCodepoint(m_Text, prev, length);
			if (IsWordCodepoint(codepoint))
				break;
			i = prev;
		}
		while (i > 0)
		{
			const size_t prev = PrevCodepointBoundary(m_Text, i);
			size_t length = 1;
			const uint32_t codepoint = DecodeCodepoint(m_Text, prev, length);
			if (!IsWordCodepoint(codepoint))
				break;
			i = prev;
		}
		return i;
	}

	size_t WuiTextBuffer::NextWordBoundary(size_t offset) const
	{
		size_t i = ClampOffset(offset);
		while (i < m_Text.size())
		{
			size_t length = 1;
			const uint32_t codepoint = DecodeCodepoint(m_Text, i, length);
			if (!IsWordCodepoint(codepoint))
				break;
			i += length;
		}
		while (i < m_Text.size())
		{
			size_t length = 1;
			const uint32_t codepoint = DecodeCodepoint(m_Text, i, length);
			if (IsWordCodepoint(codepoint))
				break;
			i += length;
		}
		return i;
	}

	void WuiTextBuffer::ApplyCaret(size_t offset, bool extend)
	{
		const size_t target = ClampOffset(offset);
		if (extend)
		{
			m_Caret = target;
		}
		else
		{
			m_Caret = target;
			m_Anchor = target;
		}
		m_DesiredColumn = -1;
		BreakUndoGroup();
	}

	void WuiTextBuffer::MoveVertical(int deltaLines, bool extend)
	{
		if (m_DesiredColumn < 0)
			m_DesiredColumn = VisualColumn(m_Caret);
		const int line = LineOfOffset(m_Caret);
		const int targetLine = std::max(0, std::min(LineCount() - 1, line + deltaLines));
		const size_t target = OffsetAtColumn(targetLine, m_DesiredColumn);
		if (extend)
			m_Caret = target;
		else
		{
			m_Caret = target;
			m_Anchor = target;
		}
		BreakUndoGroup();
	}

	void WuiTextBuffer::MoveCaret(Motion motion, bool extend, int pageLines)
	{
		switch (motion)
		{
			case Motion::Up:
				MoveVertical(-1, extend);
				return;
			case Motion::Down:
				MoveVertical(1, extend);
				return;
			case Motion::PageUp:
				MoveVertical(-std::max(1, pageLines), extend);
				return;
			case Motion::PageDown:
				MoveVertical(std::max(1, pageLines), extend);
				return;
			default:
				break;
		}

		size_t target = m_Caret;
		switch (motion)
		{
			case Motion::Left: target = PrevCodepointBoundary(m_Text, m_Caret); break;
			case Motion::Right: target = NextCodepointBoundary(m_Text, m_Caret); break;
			case Motion::WordLeft: target = PrevWordBoundary(m_Caret); break;
			case Motion::WordRight: target = NextWordBoundary(m_Caret); break;
			case Motion::LineStart: target = LineRange(LineOfOffset(m_Caret)).first; break;
			case Motion::LineEnd: target = LineRange(LineOfOffset(m_Caret)).second; break;
			case Motion::DocStart: target = 0; break;
			case Motion::DocEnd: target = m_Text.size(); break;
			default: break;
		}
		ApplyCaret(target, extend);
	}

	void WuiTextBuffer::CommitEdit(EditKind kind, size_t offset, std::string erased, std::string inserted,
		size_t caretAfter, size_t anchorAfter)
	{
		Edit entry;
		entry.Kind = kind;
		entry.Offset = offset;
		entry.Erased = std::move(erased);
		entry.Inserted = std::move(inserted);
		entry.CaretBefore = m_Caret;
		entry.AnchorBefore = m_Anchor;
		entry.CaretAfter = caretAfter;
		entry.AnchorAfter = anchorAfter;
		entry.StateBefore = m_CurrentState;
		entry.ViewId = m_Views.Active;

		m_Text.replace(offset, entry.Erased.size(), entry.Inserted);
		MapCursors(offset, entry.Erased.size(), entry.Inserted.size());
		RebuildLines();
		m_Caret = ClampOffset(caretAfter);
		m_Anchor = ClampOffset(anchorAfter);
		m_DesiredColumn = -1;
		++m_Revision;
		m_CurrentState = ++m_NextState;
		entry.StateAfter = m_CurrentState;
		RecordUndo(std::move(entry));
	}

	void WuiTextBuffer::RecordUndo(Edit entry)
	{
		const EditKind editKind = entry.Kind;
		bool merged = false;
		if (m_UndoOpen && !m_Undo.empty() && m_Undo.back().Kind == entry.Kind &&
			m_Undo.back().ViewId == entry.ViewId)
		{
			Edit& last = m_Undo.back();
			switch (entry.Kind)
			{
				case EditKind::Insert:
					if (entry.Offset == last.Offset + last.Inserted.size())
					{
						last.Inserted += entry.Inserted;
						merged = true;
					}
					break;
				case EditKind::Backspace:
					if (entry.Offset + entry.Erased.size() == last.Offset)
					{
						last.Offset = entry.Offset;
						last.Erased.insert(0, entry.Erased);
						merged = true;
					}
					break;
				case EditKind::Delete:
					if (entry.Offset == last.Offset)
					{
						last.Erased += entry.Erased;
						merged = true;
					}
					break;
				default:
					break;
			}
			if (merged)
			{
				last.CaretAfter = entry.CaretAfter;
				last.AnchorAfter = entry.AnchorAfter;
				last.StateAfter = entry.StateAfter;
			}
		}
		m_UndoBytes += entry.Erased.size() + entry.Inserted.size();
		if (!merged)
			m_Undo.push_back(std::move(entry));
		m_Redo.clear();
		m_UndoOpen = editKind == EditKind::Insert || editKind == EditKind::Backspace || editKind == EditKind::Delete;
		TrimHistory();
	}

	void WuiTextBuffer::TrimHistory()
	{
		while (m_Undo.size() > static_cast<size_t>(kUndoStepLimit)
			|| (m_UndoBytes > kUndoByteLimit && m_Undo.size() > 1))
		{
			m_UndoBytes -= m_Undo.front().Erased.size() + m_Undo.front().Inserted.size();
			m_Undo.erase(m_Undo.begin());
		}
	}

	bool WuiTextBuffer::Undo()
	{
		if (m_Undo.empty())
			return false;
		Edit entry = std::move(m_Undo.back());
		m_Undo.pop_back();
		m_UndoBytes -= entry.Erased.size() + entry.Inserted.size();
		m_Text.replace(entry.Offset, entry.Inserted.size(), entry.Erased);
		RebuildLines();
		MapCursors(entry.Offset, entry.Inserted.size(), entry.Erased.size(), &entry, false);
		m_CurrentState = entry.StateBefore;
		m_DesiredColumn = -1;
		m_UndoOpen = false;
		++m_Revision;
		m_Redo.push_back(std::move(entry));
		return true;
	}

	bool WuiTextBuffer::Redo()
	{
		if (m_Redo.empty())
			return false;
		Edit entry = std::move(m_Redo.back());
		m_Redo.pop_back();
		m_Text.replace(entry.Offset, entry.Erased.size(), entry.Inserted);
		RebuildLines();
		MapCursors(entry.Offset, entry.Erased.size(), entry.Inserted.size(), &entry, true);
		m_CurrentState = entry.StateAfter;
		m_DesiredColumn = -1;
		m_UndoOpen = false;
		++m_Revision;
		m_UndoBytes += entry.Erased.size() + entry.Inserted.size();
		m_Undo.push_back(std::move(entry));
		TrimHistory();
		return true;
	}
}
