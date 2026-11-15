#include "wldpch.h"
#include "World/Script/Tooling/LuauHighlighter.h"

#include <cstring>
#include <algorithm>

namespace World
{
	namespace
	{
		using Wui::WuiCodeToken;
		using Wui::WuiCodeTokenKind;

		constexpr size_t kNone = std::string_view::npos;

		bool IsAsciiDigit(char c) { return c >= '0' && c <= '9'; }
		bool IsHexDigit(char c)
		{
			return IsAsciiDigit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
		}
		bool IsIdentStart(char c)
		{
			return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
		}
		bool IsIdentPart(char c) { return IsIdentStart(c) || IsAsciiDigit(c); }
		bool IsPunctuationChar(char c)
		{
			switch (c)
			{
				case '(': case ')': case '{': case '}': case '[': case ']':
				case ',': case ';':
					return true;
				default:
					return false;
			}
		}

		bool IsOpChar(char c)
		{
			switch (c)
			{
				case '+': case '-': case '*': case '/': case '%': case '^': case '#':
				case '=': case '<': case '>': case '~': case '&': case '|':
				case '?': case '@': case '$':
					return true;
				default:
					return false;
			}
		}

		bool IsKeyword(std::string_view text)
		{
			static constexpr std::string_view kKeywords[] = {
				"and", "break", "continue", "do", "else", "elseif", "end", "export",
				"for", "function", "if", "in", "local", "not", "or", "repeat", "return",
				"then", "type", "typeof", "until", "while",
			};
			for (const std::string_view keyword : kKeywords)
				if (text == keyword)
					return true;
			return false;
		}

		bool IsConstant(std::string_view text)
		{
			return text == "true" || text == "false" || text == "nil";
		}

		bool IsKnownGlobal(std::string_view text)
		{
			static constexpr std::string_view kGlobals[] = {
				"WorldScript", "ui", "Input", "Save", "Level", "events", "timers", "world",
				"game", "scene", "require", "print", "warn", "task", "Scene", "Entity",
				"Vec2", "Vec3", "Color", "math", "string", "table", "debug", "coroutine",
				"os", "tostring", "tonumber", "select", "pairs", "ipairs", "next", "unpack",
				"assert", "error", "pcall", "xpcall", "setmetatable", "getmetatable", "rawget",
				"rawset", "rawequal", "type", "typeof", "_G",
			};
			for (const std::string_view global : kGlobals)
				if (text == global)
					return true;
			return false;
		}

		bool TryLongBracketOpen(std::string_view text, size_t pos, int& outEquals, size_t& outLength)
		{
			if (pos >= text.size() || text[pos] != '[')
				return false;
			size_t cursor = pos + 1;
			int equals = 0;
			while (cursor < text.size() && text[cursor] == '=')
			{
				++equals;
				++cursor;
			}
			if (cursor >= text.size() || text[cursor] != '[')
				return false;
			outEquals = equals;
			outLength = cursor + 1 - pos;
			return true;
		}

		size_t FindLongBracketClose(std::string_view text, size_t from, int equals)
		{
			for (size_t i = from; i < text.size(); ++i)
			{
				if (text[i] != ']')
					continue;
				size_t cursor = i + 1;
				int seen = 0;
				while (seen < equals && cursor < text.size() && text[cursor] == '=')
				{
					++seen;
					++cursor;
				}
				if (seen == equals && cursor < text.size() && text[cursor] == ']')
					return cursor + 1;
			}
			return kNone;
		}

		size_t ScanQuoted(std::string_view line, size_t start)
		{
			const char quote = line[start];
			size_t i = start + 1;
			while (i < line.size())
			{
				const char c = line[i];
				if (c == '\\')
				{
					i += 2;
					continue;
				}
				if (c == quote)
					return i + 1;
				++i;
			}
			return line.size();
		}

		size_t ScanNumber(std::string_view line, size_t start)
		{
			size_t i = start;
			if (i + 1 < line.size() && line[i] == '0' && (line[i + 1] == 'x' || line[i + 1] == 'X'))
			{
				i += 2;
				while (i < line.size() && (IsHexDigit(line[i]) || line[i] == '.' || line[i] == '_'))
					++i;
				if (i < line.size() && (line[i] == 'p' || line[i] == 'P'))
				{
					size_t j = i + 1;
					if (j < line.size() && (line[j] == '+' || line[j] == '-'))
						++j;
					if (j < line.size() && IsAsciiDigit(line[j]))
					{
						i = j;
						while (i < line.size() && IsAsciiDigit(line[i]))
							++i;
					}
				}
				return i;
			}
			if (i + 1 < line.size() && line[i] == '0' && (line[i + 1] == 'b' || line[i + 1] == 'B'))
			{
				i += 2;
				while (i < line.size() && (line[i] == '0' || line[i] == '1' || line[i] == '_'))
					++i;
				return i;
			}
			while (i < line.size())
			{
				const char c = line[i];
				if (IsAsciiDigit(c) || c == '_')
				{
					++i;
					continue;
				}
				if (c == '.' && !(i + 1 < line.size() && line[i + 1] == '.'))
				{
					++i;
					continue;
				}
				break;
			}
			if (i < line.size() && (line[i] == 'e' || line[i] == 'E'))
			{
				size_t j = i + 1;
				if (j < line.size() && (line[j] == '+' || line[j] == '-'))
					++j;
				if (j < line.size() && IsAsciiDigit(line[j]))
				{
					i = j;
					while (i < line.size() && IsAsciiDigit(line[i]))
						++i;
				}
			}
			return i;
		}

		size_t ScanOperator(std::string_view line, size_t start)
		{
			size_t i = start;
			while (i < line.size() && IsOpChar(line[i]))
			{
				if (line[i] == '-' && i + 1 < line.size() && line[i + 1] == '-')
					break;
				++i;
			}
			return i > start ? i : start + 1;
		}

		uint64_t HashLine(std::string_view text)
		{
			uint64_t hash = 1469598103934665603ull;
			for (const char c : text)
			{
				hash ^= static_cast<uint8_t>(c);
				hash *= 1099511628211ull;
			}
			return hash;
		}
	}

	namespace
	{
		bool PrecededByMemberAccess(std::string_view line, size_t pos)
		{
			size_t cursor = pos;
			while (cursor > 0 && (line[cursor - 1] == ' ' || line[cursor - 1] == '\t'))
				--cursor;
			if (cursor == 0)
				return false;
			const char separator = line[cursor - 1];
			if (separator == '.')
				return !(cursor >= 2 && line[cursor - 2] == '.');
			if (separator == ':')
				return !(cursor >= 2 && line[cursor - 2] == ':');
			return false;
		}

		bool FollowedByAssignment(std::string_view line, size_t pos)
		{
			size_t cursor = pos;
			while (cursor < line.size() && (line[cursor] == ' ' || line[cursor] == '\t'))
				++cursor;
			if (cursor >= line.size() || line[cursor] != '=')
				return false;
			return cursor + 1 >= line.size() || line[cursor + 1] != '=';
		}
	}

	void LuauHighlighter::HighlightLine(std::string_view line, LuauHighlightState& state,
		std::vector<Wui::WuiCodeToken>& out, const LuauEngineTypeSet* engineTypes,
		const LuauFileSymbolSet* fileSymbols)
	{
		out.clear();
		const size_t size = line.size();

		struct RawToken
		{
			uint32_t Start = 0;
			uint32_t End = 0;
			WuiCodeTokenKind Kind = WuiCodeTokenKind::Default;
		};
		std::vector<RawToken> rawTokens;
		rawTokens.reserve(size / 4 + 4);

		const auto pushRaw = [&rawTokens](size_t start, size_t end, WuiCodeTokenKind kind)
		{
			if (end > start)
				rawTokens.push_back({ static_cast<uint32_t>(start), static_cast<uint32_t>(end), kind });
		};

		size_t i = 0;
		if (state.BlockCommentLevel >= 0)
		{
			const size_t close = FindLongBracketClose(line, 0, state.BlockCommentLevel);
			if (close == kNone)
			{
				pushRaw(0, size, WuiCodeTokenKind::Comment);
				i = size;
			}
			else
			{
				pushRaw(0, close, WuiCodeTokenKind::Comment);
				i = close;
				state.BlockCommentLevel = -1;
			}
		}
		else if (state.LongStringLevel >= 0)
		{
			const size_t close = FindLongBracketClose(line, 0, state.LongStringLevel);
			if (close == kNone)
			{
				pushRaw(0, size, WuiCodeTokenKind::String);
				i = size;
			}
			else
			{
				pushRaw(0, close, WuiCodeTokenKind::String);
				i = close;
				state.LongStringLevel = -1;
			}
		}

		while (i < size)
		{
			const char c = line[i];
			if (c == ' ' || c == '\t' || c == '\r')
			{
				++i;
				continue;
			}
			if (c == '-' && i + 1 < size && line[i + 1] == '-')
			{
				size_t cursor = i + 2;
				int equals = 0;
				size_t openLength = 0;
				if (TryLongBracketOpen(line, cursor, equals, openLength))
				{
					const size_t close = FindLongBracketClose(line, cursor + openLength, equals);
					if (close == kNone)
					{
						pushRaw(i, size, WuiCodeTokenKind::Comment);
						state.BlockCommentLevel = equals;
						break;
					}
					pushRaw(i, close, WuiCodeTokenKind::Comment);
					i = close;
					continue;
				}
				pushRaw(i, size, WuiCodeTokenKind::Comment);
				break;
			}
			if (c == '[')
			{
				int equals = 0;
				size_t openLength = 0;
				if (TryLongBracketOpen(line, i, equals, openLength))
				{
					const size_t close = FindLongBracketClose(line, i + openLength, equals);
					if (close == kNone)
					{
						pushRaw(i, size, WuiCodeTokenKind::String);
						state.LongStringLevel = equals;
						break;
					}
					pushRaw(i, close, WuiCodeTokenKind::String);
					i = close;
					continue;
				}
			}
			if (c == '"' || c == '\'')
			{
				const size_t end = ScanQuoted(line, i);
				pushRaw(i, end, WuiCodeTokenKind::String);
				i = end;
				continue;
			}
			if (IsAsciiDigit(c) || (c == '.' && i + 1 < size && IsAsciiDigit(line[i + 1])))
			{
				const size_t end = ScanNumber(line, i);
				pushRaw(i, end, WuiCodeTokenKind::Number);
				i = end;
				continue;
			}
			if (IsIdentStart(c))
			{
				size_t end = i + 1;
				while (end < size && IsIdentPart(line[end]))
					++end;
				const std::string_view word = line.substr(i, end - i);
				WuiCodeTokenKind kind = WuiCodeTokenKind::Default;
				if (IsConstant(word))
					kind = WuiCodeTokenKind::Constant;
				else if (word == "self")
					kind = WuiCodeTokenKind::Self;
				else if (IsKeyword(word))
					kind = WuiCodeTokenKind::Keyword;
				else
				{
					const bool memberAccess = PrecededByMemberAccess(line, i);
					const bool fileScope = fileSymbols && !fileSymbols->Empty();
					if (fileScope && fileSymbols->ContainsField(word)
						&& (memberAccess
							|| (!fileSymbols->ContainsLocal(word) && FollowedByAssignment(line, end))))
						kind = WuiCodeTokenKind::Field;
					else if (fileScope && !memberAccess && fileSymbols->ContainsLocal(word))
						kind = WuiCodeTokenKind::Default;
					else if (engineTypes && !engineTypes->Empty() && !memberAccess
						&& engineTypes->Contains(word))
						kind = WuiCodeTokenKind::EngineType;
					else if (IsKnownGlobal(word))
						kind = WuiCodeTokenKind::Global;
				}
				pushRaw(i, end, kind);
				i = end;
				continue;
			}
			if (c == '.')
			{
				if (i + 1 < size && line[i + 1] == '.')
				{
					if (i + 2 < size && line[i + 2] == '.')
					{
						pushRaw(i, i + 3, WuiCodeTokenKind::Operator);
						i += 3;
					}
					else if (i + 2 < size && line[i + 2] == '=')
					{
						pushRaw(i, i + 3, WuiCodeTokenKind::Operator);
						i += 3;
					}
					else
					{
						pushRaw(i, i + 2, WuiCodeTokenKind::Operator);
						i += 2;
					}
				}
				else
				{
					pushRaw(i, i + 1, WuiCodeTokenKind::Punctuation);
					i += 1;
				}
				continue;
			}
			if (c == ':')
			{
				if (i + 1 < size && line[i + 1] == ':')
				{
					pushRaw(i, i + 2, WuiCodeTokenKind::Operator);
					i += 2;
				}
				else
				{
					pushRaw(i, i + 1, WuiCodeTokenKind::Punctuation);
					i += 1;
				}
				continue;
			}
			if (IsPunctuationChar(c))
			{
				pushRaw(i, i + 1, WuiCodeTokenKind::Punctuation);
				i += 1;
				continue;
			}
			if (static_cast<unsigned char>(c) >= 0x80)
			{
				++i;
				continue;
			}
			if (IsOpChar(c))
			{
				const size_t end = ScanOperator(line, i);
				pushRaw(i, end, WuiCodeTokenKind::Operator);
				i = end;
				continue;
			}
			++i;
		}

		const auto tokenText = [&line](const RawToken& t) -> std::string_view
		{
			return line.substr(t.Start, t.End - t.Start);
		};

		const size_t tokenCount = rawTokens.size();

		for (size_t t = 0; t < tokenCount; ++t)
		{
			if (rawTokens[t].Kind == WuiCodeTokenKind::Keyword && tokenText(rawTokens[t]) == "function")
			{
				size_t k = t + 1;
				if (k < tokenCount && tokenText(rawTokens[k]) != "(")
				{
					const bool followedByDotOrColon = (k + 1 < tokenCount)
						&& (tokenText(rawTokens[k + 1]) == "." || tokenText(rawTokens[k + 1]) == ":");
					if (!followedByDotOrColon)
					{
						if (rawTokens[k].Kind == WuiCodeTokenKind::Default)
							rawTokens[k].Kind = WuiCodeTokenKind::Function;
						++k;
					}

					while (k < tokenCount && tokenText(rawTokens[k]) != "(")
					{
						const std::string_view sep = tokenText(rawTokens[k]);
						if (sep == ".")
						{
							++k;
							if (k < tokenCount && tokenText(rawTokens[k]) != "(")
							{
								if (rawTokens[k].Kind == WuiCodeTokenKind::Default)
									rawTokens[k].Kind = WuiCodeTokenKind::Field;
								++k;
							}
						}
						else if (sep == ":")
						{
							++k;
							if (k < tokenCount && tokenText(rawTokens[k]) != "(")
							{
								if (rawTokens[k].Kind == WuiCodeTokenKind::Default)
									rawTokens[k].Kind = WuiCodeTokenKind::Function;
								++k;
							}
						}
						else
						{
							++k;
						}
					}
				}

				if (k < tokenCount && rawTokens[k].Kind == WuiCodeTokenKind::Punctuation && tokenText(rawTokens[k]) == "(")
				{
					int parenDepth = 1;
					bool expectingParam = true;
					++k;
					while (k < tokenCount && parenDepth > 0)
					{
						const std::string_view txt = tokenText(rawTokens[k]);
						if (rawTokens[k].Kind == WuiCodeTokenKind::Punctuation)
						{
							if (txt == "(")
							{
								++parenDepth;
							}
							else if (txt == ")")
							{
								--parenDepth;
								if (parenDepth == 0)
									break;
							}
							else if (txt == "," && parenDepth == 1)
							{
								expectingParam = true;
							}
							else if (txt == ":" && parenDepth == 1)
							{
								expectingParam = false;
							}
						}
						else if (rawTokens[k].Kind == WuiCodeTokenKind::Operator && txt == "=" && parenDepth == 1)
						{
							expectingParam = false;
						}
						else if (expectingParam && parenDepth == 1)
						{
							if (rawTokens[k].Kind == WuiCodeTokenKind::Default || rawTokens[k].Kind == WuiCodeTokenKind::Global)
							{
								rawTokens[k].Kind = WuiCodeTokenKind::Parameter;
								expectingParam = false;
							}
						}
						++k;
					}
				}
			}
		}

		for (size_t t = 0; t < tokenCount; ++t)
		{
			if (rawTokens[t].Kind == WuiCodeTokenKind::Default)
			{
				if (t + 1 < tokenCount && rawTokens[t + 1].Kind == WuiCodeTokenKind::Punctuation
					&& tokenText(rawTokens[t + 1]) == "(")
				{
					rawTokens[t].Kind = WuiCodeTokenKind::Function;
				}
			}
		}

		for (const RawToken& token : rawTokens)
		{
			if (token.Kind != WuiCodeTokenKind::Default && token.End > token.Start)
				out.push_back({ token.Start, token.End, token.Kind });
		}
	}

	void LuauHighlightCache::Clear()
	{
		m_Lines.clear();
		m_ByPointer.clear();
		m_Revision = ~0ull;
		m_LineCount = -1;
		m_EngineTypeHash = 0;
		m_FileSymbols.Clear();
		m_FileSymbolHash = 0;
	}

	void LuauEngineTypeSet::Set(std::vector<std::string> names)
	{
		std::sort(names.begin(), names.end());
		names.erase(std::unique(names.begin(), names.end()), names.end());
		m_Names = std::move(names);
		m_Hash = 1469598103934665603ull;
		for (const std::string& name : m_Names)
		{
			for (const char c : name)
			{
				m_Hash ^= static_cast<unsigned char>(c);
				m_Hash *= 1099511628211ull;
			}
			m_Hash ^= 0xffu;
			m_Hash *= 1099511628211ull;
		}
	}

	void LuauEngineTypeSet::Clear()
	{
		m_Names.clear();
		m_Hash = 0;
	}

	bool LuauEngineTypeSet::Contains(std::string_view name) const
	{
		return !m_Names.empty() && std::binary_search(m_Names.begin(), m_Names.end(), name);
	}

	namespace
	{
		void SortUniqueNames(std::vector<std::string>& names)
		{
			std::sort(names.begin(), names.end());
			names.erase(std::unique(names.begin(), names.end()), names.end());
		}

		void HashNames(uint64_t& hash, const std::vector<std::string>& names)
		{
			for (const std::string& name : names)
			{
				for (const char c : name)
				{
					hash ^= static_cast<unsigned char>(c);
					hash *= 1099511628211ull;
				}
				hash ^= 0xffu;
				hash *= 1099511628211ull;
			}
		}
	}

	void LuauFileSymbolSet::Set(std::vector<std::string> locals, std::vector<std::string> fields)
	{
		SortUniqueNames(locals);
		SortUniqueNames(fields);
		m_Locals = std::move(locals);
		m_Fields = std::move(fields);
		m_Hash = 1469598103934665603ull;
		HashNames(m_Hash, m_Locals);
		m_Hash ^= 0xfeu;
		m_Hash *= 1099511628211ull;
		HashNames(m_Hash, m_Fields);
	}

	void LuauFileSymbolSet::Clear()
	{
		m_Locals.clear();
		m_Fields.clear();
		m_Hash = 0;
	}

	bool LuauFileSymbolSet::ContainsLocal(std::string_view name) const
	{
		return !m_Locals.empty() && std::binary_search(m_Locals.begin(), m_Locals.end(), name);
	}

	bool LuauFileSymbolSet::ContainsField(std::string_view name) const
	{
		return !m_Fields.empty() && std::binary_search(m_Fields.begin(), m_Fields.end(), name);
	}

	void LuauHighlightCache::SetFileSymbols(std::vector<std::string> locals, std::vector<std::string> fields)
	{
		m_FileSymbols.Set(std::move(locals), std::move(fields));
	}

	void LuauHighlightCache::Update(const Wui::WuiTextBuffer& buffer, const LuauEngineTypeSet* engineTypes)
	{
		const int count = std::max(1, buffer.LineCount());
		const uint64_t engineHash = engineTypes ? engineTypes->Hash() : 0ull;
		const uint64_t fileSymbolHash = m_FileSymbols.Hash();
		if (m_Revision == buffer.Revision() && m_LineCount == count && m_EngineTypeHash == engineHash
			&& m_FileSymbolHash == fileSymbolHash)
			return;
		if (m_EngineTypeHash != engineHash || m_FileSymbolHash != fileSymbolHash)
		{
			m_Lines.clear();
			m_ByPointer.clear();
		}
		m_EngineTypeHash = engineHash;
		m_FileSymbolHash = fileSymbolHash;
		m_Revision = buffer.Revision();
		m_LineCount = count;

		const std::string& text = buffer.Text();
		std::vector<Entry> lines(static_cast<size_t>(count));
		LuauHighlightState state;
		for (int line = 0; line < count; ++line)
		{
			const std::pair<size_t, size_t> range = buffer.LineRange(line);
			const std::string_view view(text.data() + range.first, range.second - range.first);
			Entry& entry = lines[static_cast<size_t>(line)];
			entry.Hash = HashLine(view);
			entry.Start = state;
			entry.Text = view.data();
			entry.TextSize = view.size();
			const Entry* previous = static_cast<size_t>(line) < m_Lines.size()
				? &m_Lines[static_cast<size_t>(line)] : nullptr;
			if (previous && previous->Hash == entry.Hash && previous->Start == entry.Start)
			{
				entry.End = previous->End;
				entry.Tokens = previous->Tokens;
			}
			else
			{
				LuauHighlightState scanning = entry.Start;
				LuauHighlighter::HighlightLine(view, scanning, entry.Tokens, engineTypes, &m_FileSymbols);
				entry.End = scanning;
			}
			state = entry.End;
		}
		m_Lines = std::move(lines);
		m_ByPointer.clear();
		for (int line = 0; line < count; ++line)
			m_ByPointer[m_Lines[static_cast<size_t>(line)].Text] = static_cast<size_t>(line);
	}

	const std::vector<Wui::WuiCodeToken>& LuauHighlightCache::Tokens(int line) const
	{
		static const std::vector<Wui::WuiCodeToken> empty;
		if (line < 0 || line >= m_LineCount)
			return empty;
		return m_Lines[static_cast<size_t>(line)].Tokens;
	}

	const std::vector<Wui::WuiCodeToken>* LuauHighlightCache::Find(std::string_view line) const
	{
		const auto found = m_ByPointer.find(line.data());
		if (found == m_ByPointer.end())
			return nullptr;
		const Entry& entry = m_Lines[found->second];
		if (entry.TextSize != line.size() || entry.Hash != HashLine(line))
			return nullptr;
		if (entry.TextSize != 0 && std::memcmp(entry.Text, line.data(), line.size()) != 0)
			return nullptr;
		return &entry.Tokens;
	}
}
