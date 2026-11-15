#pragma once

//
//
//     (`surface.BaseColor` / `input.UV` / `Tint.rgb` / `map.Sample(uv).rgb`)→ Field;
//

#include "WUI/Language/SlangKeywords.h"

#include "World/WUI/WuiCodeEditor.h"
#include "World/WUI/WuiTextBuffer.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace World
{
	struct SlangHighlightState
	{
		bool BlockComment = false;

		bool operator==(const SlangHighlightState& other) const
		{
			return BlockComment == other.BlockComment;
		}
		bool operator!=(const SlangHighlightState& other) const { return !(*this == other); }
	};

	struct SlangHighlightSymbols
	{
		const std::vector<std::string>* FileNames = nullptr;
	};

	namespace SlangTokens
	{
		inline const char* KindName(Wui::WuiCodeTokenKind kind)
		{
			switch (kind)
			{
				case Wui::WuiCodeTokenKind::Default: return "default";
				case Wui::WuiCodeTokenKind::Keyword: return "keyword";
				case Wui::WuiCodeTokenKind::String: return "string";
				case Wui::WuiCodeTokenKind::Comment: return "comment";
				case Wui::WuiCodeTokenKind::Number: return "number";
				case Wui::WuiCodeTokenKind::Global: return "global";
				case Wui::WuiCodeTokenKind::Operator: return "operator";
				case Wui::WuiCodeTokenKind::Type: return "type";
				case Wui::WuiCodeTokenKind::Function: return "function";
				case Wui::WuiCodeTokenKind::Field: return "field";
				case Wui::WuiCodeTokenKind::Annotation: return "annotation";
			}
			return "?";
		}
	}

	class SlangHighlighter
	{
	public:
		static void HighlightLine(std::string_view line, SlangHighlightState& state,
			std::vector<Wui::WuiCodeToken>& out, const SlangHighlightSymbols* symbols = nullptr)
		{
			out.clear();
			const size_t size = line.size();
			size_t index = 0;
			auto emit = [&](size_t start, size_t end, Wui::WuiCodeTokenKind kind)
			{
				if (end > start)
					out.push_back(Wui::WuiCodeToken { static_cast<uint32_t>(start),
						static_cast<uint32_t>(end), kind });
			};

			if (state.BlockComment)
			{
				const size_t start = 0;
				size_t close = index;
				bool closed = false;
				while (close + 1 < size)
				{
					if (line[close] == '*' && line[close + 1] == '/')
					{
						close += 2;
						closed = true;
						break;
					}
					++close;
				}
				if (!closed)
				{
					emit(start, size, Wui::WuiCodeTokenKind::Comment);
					return;
				}
				emit(start, close, Wui::WuiCodeTokenKind::Comment);
				state.BlockComment = false;
				index = close;
			}

			while (index < size)
			{
				const char c = line[index];
				if (c == '/' && index + 1 < size && line[index + 1] == '/')
				{
					emit(index, size, Wui::WuiCodeTokenKind::Comment);
					return;
				}
				if (c == '/' && index + 1 < size && line[index + 1] == '*')
				{
					size_t close = index + 2;
					bool closed = false;
					while (close + 1 < size)
					{
						if (line[close] == '*' && line[close + 1] == '/')
						{
							close += 2;
							closed = true;
							break;
						}
						++close;
					}
					if (!closed)
					{
						emit(index, size, Wui::WuiCodeTokenKind::Comment);
						state.BlockComment = true;
						return;
					}
					emit(index, close, Wui::WuiCodeTokenKind::Comment);
					index = close;
					continue;
				}
				if (c == '#' && index == 0)
				{
					size_t directive = index + 1;
					while (directive < size && (line[directive] == ' ' || line[directive] == '\t'))
						++directive;
					size_t wordEnd = directive;
					while (wordEnd < size && IsIdentChar(line[wordEnd]))
						++wordEnd;
					emit(index, wordEnd, Wui::WuiCodeTokenKind::Keyword);
					index = wordEnd;
					continue;
				}
				if (c == '"')
				{
					size_t end = index + 1;
					while (end < size)
					{
						if (line[end] == '\\' && end + 1 < size)
						{
							end += 2;
							continue;
						}
						if (line[end] == '"')
						{
							++end;
							break;
						}
						++end;
					}
					emit(index, end, Wui::WuiCodeTokenKind::String);
					index = end;
					continue;
				}
				if (std::isdigit(static_cast<unsigned char>(c))
					|| (c == '.' && index + 1 < size
						&& std::isdigit(static_cast<unsigned char>(line[index + 1]))))
				{
					size_t end = index;
					while (end < size)
					{
						const char d = line[end];
						if (std::isalnum(static_cast<unsigned char>(d)) || d == '.')
						{
							++end;
							continue;
						}
						if ((d == '+' || d == '-')
							&& end > index
							&& (line[end - 1] == 'e' || line[end - 1] == 'E'))
						{
							++end;
							continue;
						}
						break;
					}
					emit(index, end, Wui::WuiCodeTokenKind::Number);
					index = end;
					continue;
				}
				if (IsIdentStart(c))
				{
					size_t end = index;
					while (end < size && IsIdentChar(line[end]))
						++end;
					const std::string_view word = line.substr(index, end - index);
					Wui::WuiCodeTokenKind kind = Wui::WuiCodeTokenKind::Default;
					if (ClassifyIdentifier(word, line, index, symbols, kind))
						emit(index, end, kind);
					index = end;
					continue;
				}
				if (IsOperator(c))
					emit(index, index + 1, Wui::WuiCodeTokenKind::Operator);
				++index;
			}
		}

	private:
		static bool IsIdentStart(char c)
		{
			return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
		}
		static bool IsIdentChar(char c)
		{
			return IsIdentStart(c) || (c >= '0' && c <= '9');
		}
		static bool IsOperator(char c)
		{
			switch (c)
			{
				case '+': case '-': case '*': case '/': case '%':
				case '=': case '<': case '>': case '!': case '&': case '|':
				case '^': case '~': case '?': case ':': case ';': case ',':
				case '(': case ')': case '{': case '}': case '[': case ']':
				case '.': case '@':
					return true;
				default:
					return false;
			}
		}

		static bool ClassifyIdentifier(std::string_view word, std::string_view line, size_t start,
			const SlangHighlightSymbols* symbols, Wui::WuiCodeTokenKind& out)
		{
			if (SlangSymbols::HighlightKind(word, out))
				return true;
			if (SlangSymbols::IsContractField(word))
			{
				out = Wui::WuiCodeTokenKind::Field;
				return true;
			}
			if (IsMemberAccess(line, start))
			{
				out = Wui::WuiCodeTokenKind::Field;
				return true;
			}
			(void)symbols;
			return false;
		}

		static bool IsMemberAccess(std::string_view line, size_t start)
		{
			size_t probe = start;
			while (probe > 0 && (line[probe - 1] == ' ' || line[probe - 1] == '\t'))
				--probe;
			return probe > 0 && line[probe - 1] == '.';
		}
	};

	//
	namespace SlangAnnotations
	{
		inline void HighlightLineWithAnnotations(std::string_view line, SlangHighlightState& state,
			std::vector<Wui::WuiCodeToken>& out, const SlangHighlightSymbols* symbols = nullptr)
		{
			out.clear();
			if (!IsAnnotationLine(line))
			{
				SlangHighlighter::HighlightLine(line, state, out, symbols);
				return;
			}
			const std::size_t body = BodyStart(line);
			if (body > 0)
			{
				out.push_back(Wui::WuiCodeToken { 0, static_cast<uint32_t>(body),
					Wui::WuiCodeTokenKind::Comment });
			}
			SlangHighlightState bodyState;
			std::vector<Wui::WuiCodeToken> bodyTokens;
			SlangHighlighter::HighlightLine(line.substr(body), bodyState, bodyTokens, symbols);
			for (const Wui::WuiCodeToken& token : bodyTokens)
			{
				out.push_back(Wui::WuiCodeToken {
					token.StartByte + static_cast<uint32_t>(body),
					token.EndByte + static_cast<uint32_t>(body), token.Kind });
			}
			state = bodyState;
		}
	}

	class SlangHighlightCache
	{
	public:
		void Update(const Wui::WuiTextBuffer& buffer, const std::vector<std::string>& fileNames)
		{
			if (m_Revision == buffer.Revision() && m_LineCount == buffer.LineCount()
				&& m_FileNames == fileNames)
				return;
			m_Revision = buffer.Revision();
			m_LineCount = buffer.LineCount();
			m_FileNames = fileNames;
			m_Lines.clear();
			m_ByPointer.clear();
			m_Lines.reserve(static_cast<size_t>(std::max(0, m_LineCount)));
			SlangHighlightSymbols symbols;
			symbols.FileNames = &m_FileNames;
			SlangHighlightState state;
			for (int line = 0; line < m_LineCount; ++line)
			{
				const std::pair<size_t, size_t> range = buffer.LineRange(line);
				const char* text = buffer.Text().data() + range.first;
				const size_t size = range.second - range.first;
				const std::string_view content(text, size);
				Entry entry;
				entry.Start = state;
				if (SlangAnnotations::IsAnnotationLine(content))
					SlangAnnotations::HighlightLineWithAnnotations(content, state, entry.Tokens, &symbols);
				else
					SlangHighlighter::HighlightLine(content, state, entry.Tokens, &symbols);
				entry.End = state;
				entry.Text = text;
				entry.TextSize = size;
				m_ByPointer[text] = m_Lines.size();
				m_Lines.push_back(std::move(entry));
			}
		}

		void Clear()
		{
			m_Lines.clear();
			m_ByPointer.clear();
			m_Revision = ~0ull;
			m_LineCount = -1;
			m_FileNames.clear();
		}

		const std::vector<Wui::WuiCodeToken>& Tokens(int line) const
		{
			static const std::vector<Wui::WuiCodeToken> empty;
			if (line < 0 || line >= static_cast<int>(m_Lines.size()))
				return empty;
			return m_Lines[static_cast<size_t>(line)].Tokens;
		}

		const std::vector<Wui::WuiCodeToken>* Find(std::string_view line) const
		{
			const auto found = m_ByPointer.find(line.data());
			if (found == m_ByPointer.end())
				return nullptr;
			const Entry& entry = m_Lines[found->second];
			if (entry.TextSize != line.size() || entry.Text != line.data())
				return nullptr;
			return &entry.Tokens;
		}

		int LineCount() const { return m_LineCount; }

	private:
		struct Entry
		{
			SlangHighlightState Start;
			SlangHighlightState End;
			const char* Text = nullptr;
			size_t TextSize = 0;
			std::vector<Wui::WuiCodeToken> Tokens;
		};

		std::vector<Entry> m_Lines;
		std::unordered_map<const char*, size_t> m_ByPointer;
		std::vector<std::string> m_FileNames;
		uint64_t m_Revision = ~0ull;
		int m_LineCount = -1;
	};
}
