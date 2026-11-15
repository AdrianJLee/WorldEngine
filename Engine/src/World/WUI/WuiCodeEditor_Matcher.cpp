#include "WuiCodeEditor_Internal.h"

namespace World::Wui
{

using namespace WuiCodeEditorDetail;

namespace WuiCodeEditorDetail
{

char FoldAsciiChar(char c){
			return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
		}


bool MatchAt(std::string_view text, size_t at, std::string_view needle, bool caseSensitive){
			if (at + needle.size() > text.size())
				return false;
			for (size_t i = 0; i < needle.size(); ++i)
			{
				const char a = text[at + i];
				const char b = needle[i];
				if (a == b)
					continue;
				if (caseSensitive || FoldAsciiChar(a) != FoldAsciiChar(b))
					return false;
			}
			return true;
		}


bool WholeWordAt(std::string_view text, size_t start, size_t end){
			if (start > 0)
			{
				size_t i = start - 1;
				while (i > 0 && (static_cast<unsigned char>(text[i]) & 0xC0u) == 0x80u)
					--i;
				size_t length = 1;
				if (IsWordCodepoint(DecodeCodepoint(text, i, length)))
					return false;
			}
			if (end < text.size())
			{
				size_t length = 1;
				if (IsWordCodepoint(DecodeCodepoint(text, end, length)))
					return false;
			}
			return true;
		}


void WordAtOffset(std::string_view text, size_t offset, size_t& wordStart, size_t& wordEnd){
			wordStart = wordEnd = 0;
			offset = std::min(offset, text.size());
			size_t anchor = offset;
			bool found = false;
			if (offset > 0)
			{
				const size_t prev = PrevBoundary(text, offset);
				size_t length = 1;
				if (IsWordCodepoint(DecodeCodepoint(text, prev, length)))
				{
					anchor = prev;
					found = true;
				}
			}
			if (!found && offset < text.size())
			{
				size_t length = 1;
				if (IsWordCodepoint(DecodeCodepoint(text, offset, length)))
				{
					anchor = offset;
					found = true;
				}
			}
			if (!found)
				return;
			size_t start = anchor;
			while (start > 0)
			{
				const size_t prev = PrevBoundary(text, start);
				size_t length = 1;
				if (!IsWordCodepoint(DecodeCodepoint(text, prev, length)))
					break;
				start = prev;
			}
			size_t end = anchor;
			while (end < text.size())
			{
				size_t length = 1;
				if (!IsWordCodepoint(DecodeCodepoint(text, end, length)))
					break;
				end += length;
			}
			if (end > start)
			{
				wordStart = start;
				wordEnd = end;
			}
		}


bool IsIdentifierRange(std::string_view text, size_t start, size_t end){
			if (end <= start || end > text.size() || end - start > 128)
				return false;
			for (size_t i = start; i < end;)
			{
				size_t length = 1;
				if (!IsWordCodepoint(DecodeCodepoint(text, i, length)))
					return false;
				i += length;
			}
			return true;
		}

}

std::vector<WuiCodeFindMatch> FindCodeMatches(std::string_view text, std::string_view needle, const WuiCodeFindOptions& options){
		std::vector<WuiCodeFindMatch> matches;
		if (needle.empty() || text.empty() || needle.size() > text.size())
			return matches;
		size_t at = 0;
		while (at + needle.size() <= text.size())
		{
			if (MatchAt(text, at, needle, options.CaseSensitive))
			{
				const size_t end = at + needle.size();
				if (!options.WholeWord || WholeWordAt(text, at, end))
				{
					matches.push_back({ at, end });
					at = end;
					continue;
				}
			}
			++at;
		}
		return matches;
	}


int NextCodeMatchIndex(const std::vector<WuiCodeFindMatch>& matches, size_t fromOffset){
		if (matches.empty())
			return -1;
		for (size_t i = 0; i < matches.size(); ++i)
			if (matches[i].Start >= fromOffset)
				return static_cast<int>(i);
		return 0;
	}


int PrevCodeMatchIndex(const std::vector<WuiCodeFindMatch>& matches, size_t fromOffset){
		if (matches.empty())
			return -1;
		for (size_t i = matches.size(); i > 0; --i)
			if (matches[i - 1].Start < fromOffset)
				return static_cast<int>(i - 1);
		return static_cast<int>(matches.size()) - 1;
	}

namespace WuiCodeEditorDetail
{
bool SeedFindQueryFromSelection(std::string_view text, size_t selStart, size_t selEnd, std::string& out){
			if (selEnd <= selStart || selEnd > text.size())
				return false;
			std::string_view selection = text.substr(selStart, selEnd - selStart);
			if (selection.find('\n') != std::string_view::npos
				|| selection.find('\r') != std::string_view::npos)
				return false;
			while (!selection.empty() && (selection.front() == ' ' || selection.front() == '\t'))
				selection.remove_prefix(1);
			while (!selection.empty() && (selection.back() == ' ' || selection.back() == '\t'))
				selection.remove_suffix(1);
			if (selection.empty())
				return false;
			out.assign(selection);
			return true;
		}


bool SelectionIsCurrentFindMatch(const WuiCodeEditorState& state, size_t selStart, size_t selEnd){
			if (state.FindCurrent < 0 || state.FindCurrent >= static_cast<int>(state.FindMatches.size()))
				return false;
			const WuiCodeFindMatch& match = state.FindMatches[static_cast<size_t>(state.FindCurrent)];
			return match.Start == selStart && match.End == selEnd;
		}


bool ApplyFindQueryFromSelection(WuiCodeEditorState& state, const WuiTextBuffer& buffer){
			const auto [selStart, selEnd] = buffer.Selection();
			if (SelectionIsCurrentFindMatch(state, selStart, selEnd))
				return false;
			std::string seed;
			if (!SeedFindQueryFromSelection(buffer.Text(), selStart, selEnd, seed))
				return false;
			state.FindQuery = std::move(seed);
			state.FindAnchor = selStart;
			state.FindScanned = false;
			state.FindCurrent = -1;
			return true;
		}

}
}
