#include "World/Script/Tooling/LuauCompletion.h"

#include <algorithm>
#include <fstream>
#include <functional>
#include <iterator>
#include <unordered_set>

namespace World
{
	namespace
	{
		constexpr std::size_t kNone = std::string_view::npos;

		bool IsIdentStart(char c)
		{
			return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
		}

		bool IsIdentPart(char c)
		{
			return IsIdentStart(c) || (c >= '0' && c <= '9');
		}

		bool IsBlank(char c)
		{
			return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f' || c == '\v';
		}

		std::string_view Trim(std::string_view text)
		{
			std::size_t begin = 0;
			while (begin < text.size() && IsBlank(text[begin]))
				++begin;
			std::size_t end = text.size();
			while (end > begin && IsBlank(text[end - 1]))
				--end;
			return text.substr(begin, end - begin);
		}

		bool StartsWith(std::string_view text, std::string_view prefix)
		{
			return text.size() >= prefix.size() && text.compare(0, prefix.size(), prefix) == 0;
		}

		bool StartsWithWord(std::string_view text, std::string_view word)
		{
			if (!StartsWith(text, word))
				return false;
			return text.size() == word.size() || IsBlank(text[word.size()]) || text[word.size()] == '(';
		}

		std::string_view FirstWord(std::string_view text)
		{
			std::size_t end = 0;
			while (end < text.size() && !IsBlank(text[end]))
				++end;
			return text.substr(0, end);
		}

		char LowerAscii(char c)
		{
			return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
		}

		bool EqualsIgnoreCase(std::string_view left, std::string_view right)
		{
			if (left.size() != right.size())
				return false;
			for (std::size_t i = 0; i < left.size(); ++i)
				if (LowerAscii(left[i]) != LowerAscii(right[i]))
					return false;
			return true;
		}

		bool StartsWithIgnoreCase(std::string_view text, std::string_view prefix)
		{
			if (text.size() < prefix.size())
				return false;
			for (std::size_t i = 0; i < prefix.size(); ++i)
				if (LowerAscii(text[i]) != LowerAscii(prefix[i]))
					return false;
			return true;
		}

		bool ContainsIgnoreCase(std::string_view text, std::string_view needle)
		{
			if (needle.empty())
				return true;
			if (needle.size() > text.size())
				return false;
			for (std::size_t start = 0; start + needle.size() <= text.size(); ++start)
			{
				std::size_t i = 0;
				while (i < needle.size() && LowerAscii(text[start + i]) == LowerAscii(needle[i]))
					++i;
				if (i == needle.size())
					return true;
			}
			return false;
		}

		int CompareIgnoreCase(std::string_view left, std::string_view right)
		{
			const std::size_t shared = std::min(left.size(), right.size());
			for (std::size_t i = 0; i < shared; ++i)
			{
				const char a = LowerAscii(left[i]);
				const char b = LowerAscii(right[i]);
				if (a != b)
					return (a < b) ? -1 : 1;
			}
			if (left.size() == right.size())
				return 0;
			return (left.size() < right.size()) ? -1 : 1;
		}

		std::string LowerCopy(std::string_view text)
		{
			std::string result(text);
			for (char& c : result)
				c = LowerAscii(c);
			return result;
		}

		int KindRank(LuauCompletionItem::KindType kind)
		{
			using Kind = LuauCompletionItem::KindType;
			switch (kind)
			{
				case Kind::Field: return 0;
				case Kind::Method: return 1;
				case Kind::Global: return 2;
				case Kind::Class: return 3;
				case Kind::Keyword: return 4;
			}
			return 5;
		}

		constexpr std::string_view kKeywords[] = {
			"and", "break", "continue", "do", "else", "elseif", "end", "export", "false",
			"for", "function", "if", "in", "local", "nil", "not", "or", "repeat", "return",
			"then", "true", "type", "typeof", "until", "while",
		};

		struct BuiltinName
		{
			std::string_view Name;
			const char* Doc;
		};

		constexpr BuiltinName kBuiltinLibraries[] = {
			{ "bit32", "Luau sandbox library" },
			{ "coroutine", "Luau sandbox library" },
			{ "math", "Luau sandbox library" },
			{ "string", "Luau sandbox library" },
			{ "table", "Luau sandbox library" },
			{ "utf8", "Luau sandbox library" },
		};
		constexpr BuiltinName kBuiltinFunctions[] = {
			{ "assert", "Luau base function (sandbox)" },
			{ "error", "Luau base function (sandbox)" },
			{ "gcinfo", "Luau base function (sandbox)" },
			{ "getmetatable", "Luau base function (sandbox)" },
			{ "ipairs", "Luau base function (sandbox)" },
			{ "next", "Luau base function (sandbox)" },
			{ "pairs", "Luau base function (sandbox)" },
			{ "pcall", "Luau base function (sandbox)" },
			{ "print", "Luau base function (sandbox)" },
			{ "select", "Luau base function (sandbox)" },
			{ "setmetatable", "Luau base function (sandbox)" },
			{ "tonumber", "Luau base function (sandbox)" },
			{ "tostring", "Luau base function (sandbox)" },
			{ "type", "Luau base function (sandbox)" },
			{ "typeof", "Luau base function (sandbox)" },
			{ "xpcall", "Luau base function (sandbox)" },
		};

		struct FieldSpec
		{
			std::string_view Name;
			std::string_view Type;
			std::string_view Desc;
		};

		std::vector<std::string> ExtractFunParams(std::string_view type)
		{
			std::vector<std::string> params;
			const std::size_t open = type.find('(');
			if (open == std::string_view::npos)
				return params;
			std::size_t depth = 0;
			std::size_t end = open;
			for (; end < type.size(); ++end)
			{
				if (type[end] == '(')
					++depth;
				else if (type[end] == ')')
				{
					--depth;
					if (depth == 0)
						break;
				}
			}
			const std::string_view inner = type.substr(open + 1,
				std::min(end, type.size()) - (open + 1));
			std::size_t start = 0;
			depth = 0;
			for (std::size_t i = 0; i <= inner.size(); ++i)
			{
				const bool atEnd = i == inner.size();
				const char c = atEnd ? ',' : inner[i];
				if (!atEnd && (c == '(' || c == '{'))
					++depth;
				else if (!atEnd && (c == ')' || c == '}'))
					--depth;
				if (c != ',' || depth != 0)
					continue;
				std::string_view part = Trim(inner.substr(start, i - start));
				start = i + 1;
				const std::size_t colon = part.find(':');
				if (colon != std::string_view::npos)
					part = Trim(part.substr(0, colon));
				if (part.empty() || part == "self" || part == "...")
					continue;
				params.emplace_back(part);
			}
			return params;
		}

		FieldSpec ParseFieldSpec(std::string_view rest)
		{
			FieldSpec spec;
			const std::string_view rawName = FirstWord(rest);
			spec.Name = rawName;
			if (!spec.Name.empty() && spec.Name.back() == '?')
				spec.Name.remove_suffix(1);

			const std::string_view remainder = Trim(rest.substr(rawName.size()));
			if (StartsWith(remainder, "fun("))
			{
				std::size_t depth = 0;
				std::size_t i = 0;
				for (; i < remainder.size(); ++i)
				{
					if (remainder[i] == '(')
						++depth;
					else if (remainder[i] == ')')
					{
						--depth;
						if (depth == 0)
						{
							++i;
							break;
						}
					}
				}
				spec.Type = remainder.substr(0, i);
				spec.Desc = Trim(remainder.substr(i));
			}
			else
			{
				spec.Type = FirstWord(remainder);
				spec.Desc = Trim(remainder.substr(spec.Type.size()));
			}
			return spec;
		}

// ----------------------------------------------------------------------------
		//
		bool IsAnnotationTypePosition(std::string_view linePrefix, std::string_view* outPrefix)
		{
			const std::size_t at = linePrefix.rfind("---@");
			if (at == std::string_view::npos)
				return false;
			const std::string_view body = linePrefix.substr(at + 4);
			std::size_t tokenStart = body.size();
			while (tokenStart > 0 && IsIdentPart(body[tokenStart - 1]))
				--tokenStart;
			if (tokenStart < body.size() && !IsIdentStart(body[tokenStart]))
				return false;
			const std::string_view partial = body.substr(tokenStart);
			std::vector<std::string_view> tokens;
			{
				const std::string_view head = body.substr(0, tokenStart);
				std::size_t cursor = 0;
				while (cursor < head.size())
				{
					while (cursor < head.size() && IsBlank(head[cursor]))
						++cursor;
					const std::size_t start = cursor;
					while (cursor < head.size() && !IsBlank(head[cursor]))
						++cursor;
					if (cursor > start)
						tokens.push_back(head.substr(start, cursor - start));
				}
			}
			if (tokens.empty())
				return false;
			const std::string_view tag = tokens.front();
			if (tag == "class")
			{
				const std::string_view last = tokens.back();
				if (tokens.size() >= 2 && !last.empty() && last.back() == ':')
				{
					*outPrefix = partial;
					return true;
				}
				return false;
			}
			const std::size_t expectedTokens = (tag == "type") ? 1u : 2u;
			if (tag != "type" && tag != "field" && tag != "param")
				return false;
			if (tokens.size() != expectedTokens)
				return false;
			*outPrefix = partial;
			return true;
		}

		struct AnnotationBaseType
		{
			const char* Name;
			const char* Doc;
		};

		constexpr AnnotationBaseType kAnnotationCommonBaseTypes[] = {
			{ "number", "number (Luau number)" },
			{ "string", "string" },
			{ "boolean", "(true / false)" },
			{ "integer", "integer (64-bit value)" },
			{ "table", "table (refine with { [K]: V })" },
			{ "any", "any (members are not checked)" },
		};

		constexpr AnnotationBaseType kAnnotationOtherBaseTypes[] = {
			{ "buffer", "buffer" },
			{ "function", "( fun(...): ... )" },
			{ "never", "never (e.g. the return type of error)" },
			{ "nil", "nil" },
			{ "thread", "thread" },
			{ "unknown", "unknown (narrow before use)" },
			{ "vector", "vector (e.g. return of vec3.new)" },
		};

		struct AnnotationEngineType
		{
			const char* Name;
			const char* FallbackDoc;
		};

		constexpr AnnotationEngineType kAnnotationEngineTypes[] = {
			{ "vec2", "Engine vector type (userdata in Lua; constructed by vec2.new, has x/y)" },
			{ "vec3", "Engine vector type (userdata in Lua; constructed by vec3.new, has x/y/z)" },
			{ "vec4", "Engine vector type (userdata in Lua; constructed by vec4.new, has x/y/z/w)" },
			{ "mat3", "Engine matrix type (userdata in Lua; constructed by mat3.new)" },
			{ "mat4", "Engine matrix type (userdata in Lua; constructed by mat4.new)" },
			{ "quat", "Engine quaternion type (userdata in Lua; constructed by quat.fromEuler / quat.fromAxisAngle)" },
			{ "Entity", "Entity handle (userdata in Lua; receiver of the Entity method table)" },
			{ "WorldScript", "Script instance (annotated class; callback self refers to it)" },
		};

// ----------------------------------------------------------------------------

		std::size_t SkipBlanksAt(std::string_view text, std::size_t pos)
		{
			while (pos < text.size() && IsBlank(text[pos]))
				++pos;
			return pos;
		}

		std::string MaskCommentsAndStrings(std::string_view text)
		{
			std::string masked(text);
			std::size_t index = 0;
			while (index < masked.size())
			{
				const char character = masked[index];
				if (character == '-' && index + 1 < masked.size() && masked[index + 1] == '-')
				{
					std::size_t level = 0;
					std::size_t content = index + 2;
					bool longComment = false;
					if (content < masked.size() && masked[content] == '[')
					{
						std::size_t probe = content + 1;
						while (probe < masked.size() && masked[probe] == '=')
						{
							++level;
							++probe;
						}
						if (probe < masked.size() && masked[probe] == '[')
						{
							longComment = true;
							content = probe + 1;
						}
					}
					std::size_t stop = masked.size();
					if (longComment)
					{
						const std::string closing = "]" + std::string(level, '=') + "]";
						const std::size_t found = masked.find(closing, content);
						stop = found == std::string::npos ? masked.size() : found + closing.size();
					}
					else
					{
						const std::size_t found = masked.find('\n', index);
						stop = found == std::string::npos ? masked.size() : found;
					}
					for (std::size_t cursor = index; cursor < stop; ++cursor)
						if (masked[cursor] != '\n')
							masked[cursor] = ' ';
					index = stop;
					continue;
				}
				if (character == '"' || character == '\'')
				{
					std::size_t cursor = index + 1;
					while (cursor < masked.size() && masked[cursor] != character)
					{
						if (masked[cursor] == '\\' && cursor + 1 < masked.size())
						{
							if (masked[cursor + 1] != '\n') masked[cursor + 1] = ' ';
							cursor += 2;
							continue;
						}
						if (masked[cursor] != '\n') masked[cursor] = ' ';
						++cursor;
					}
					index = cursor < masked.size() ? cursor + 1 : cursor;
					continue;
				}
				if (character == '[' && index + 1 < masked.size() && masked[index + 1] == '[')
				{
					const std::size_t found = masked.find("]]", index + 2);
					const std::size_t stop = found == std::string::npos ? masked.size() : found;
					for (std::size_t cursor = index + 2; cursor < stop; ++cursor)
						if (masked[cursor] != '\n')
							masked[cursor] = ' ';
					index = found == std::string::npos ? masked.size() : stop + 2;
					continue;
				}
				++index;
			}
			return masked;
		}

		std::size_t SkipValueExpression(std::string_view masked, std::size_t pos)
		{
			int depth = 0;
			while (pos < masked.size())
			{
				const char character = masked[pos];
				if (character == '{' || character == '(' || character == '[')
				{
					++depth;
					++pos;
					continue;
				}
				if (character == '}' || character == ')' || character == ']')
				{
					if (depth == 0)
						return pos;
					--depth;
					++pos;
					continue;
				}
				if (depth == 0 && (character == ',' || character == ';' || character == '\n'))
					return pos;
				if (character == '"' || character == '\'')
				{
					++pos;
					while (pos < masked.size() && masked[pos] != character)
						++pos;
					if (pos < masked.size())
						++pos;
					continue;
				}
				++pos;
			}
			return pos;
		}

		std::size_t NextLineStart(std::string_view masked, std::size_t pos)
		{
			const std::size_t found = masked.find('\n', pos);
			return found == std::string_view::npos ? masked.size() : found + 1;
		}

		std::string FirstReturnType(std::string_view type)
		{
			std::size_t start = 0;
			while (start <= type.size())
			{
				const std::size_t bar = type.find('|', start);
				const std::string_view part = Trim(type.substr(start,
					bar == std::string_view::npos ? std::string_view::npos : bar - start));
				if (!part.empty() && part != "nil")
					return std::string(part);
				if (bar == std::string_view::npos)
					break;
				start = bar + 1;
			}
			return std::string();
		}
	}

	void LuauCompletionIndex::Clear()
	{
		m_Items.clear();
		m_ItemByName.clear();
		m_StubClasses.clear();
		m_FileItems.clear();
		m_FileClasses.clear();
		m_AnnotationFields.clear();
		m_Inferred.clear();
	}

	bool LuauCompletionIndex::LoadStub(std::string_view text, std::string* error)
	{
		if (error)
			error->clear();

		if (Trim(text).empty())
		{
			if (error)
				*error = "stub source is empty";
			return false;
		}

		m_Items.clear();
		m_ItemByName.clear();
		m_StubClasses.clear();

		struct TagSpec { const char* Name; const char* Doc; };
		static const TagSpec kAnnotationTags[] = {
			{ "class", "(---@class Name[: Base])." },
			{ "field", "Declare a field on the current class (---@field name[?] type description)." },
			{ "param", "Describe a function parameter (---@param name type description)." },
			{ "return", "(---@return type)." },
			{ "type", "/(---@type Type)." },
			{ "overload", "(---@overload fun(...))." },
			{ "meta", "(---@meta)." },
			{ "diagnostic", "(---@diagnostic disable: ...)." },
		};
		m_Tags.clear();
		for (const TagSpec& spec : kAnnotationTags)
		{
			LuauCompletionItem tag;
			tag.Name = spec.Name;
			tag.Doc = spec.Doc;
			tag.Kind = LuauCompletionItem::KindType::Keyword;
			m_Tags.push_back(std::move(tag));
		}

		ParseStubText(text);

		auto addBuiltin = [&](std::string_view name, std::string_view doc,
			LuauCompletionItem::KindType kind)
		{
			if (m_ItemByName.find(std::string(name)) != m_ItemByName.end())
				return;
			LuauCompletionItem item;
			item.Name.assign(name);
			item.Doc.assign(doc);
			item.Kind = kind;
			m_ItemByName.emplace(item.Name, m_Items.size());
			m_Items.push_back(std::move(item));
		};
		for (const std::string_view keyword : kKeywords)
			addBuiltin(keyword, std::string_view(), LuauCompletionItem::KindType::Keyword);
		for (const BuiltinName& library : kBuiltinLibraries)
			addBuiltin(library.Name, library.Doc, LuauCompletionItem::KindType::Global);
		for (const BuiltinName& function : kBuiltinFunctions)
			addBuiltin(function.Name, function.Doc, LuauCompletionItem::KindType::Global);
		return true;
	}

	bool LuauCompletionIndex::LoadStubFile(const std::string& path, std::string* error)
	{
		std::ifstream file(path, std::ios::binary);
		if (!file)
		{
			if (error)
				*error = "cannot open stub file: " + path;
			return false;
		}
		std::string text;
		text.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
		if (!file.good() && !file.eof())
		{
			if (error)
				*error = "cannot read stub file: " + path;
			return false;
		}
		return LoadStub(text, error);
	}

	void LuauCompletionIndex::ParseStubText(std::string_view text)
	{
		bool inCommentBlock = false;
		bool docTaken = false;
		std::string blockDoc;
		std::string blockReturn;
		std::vector<std::string> blockParams;
		std::vector<std::string> blockParamTypes;
		std::size_t currentClass = kNone;

		auto resetBlock = [&]()
		{
			inCommentBlock = false;
			docTaken = false;
			blockDoc.clear();
			blockReturn.clear();
			blockParams.clear();
			blockParamTypes.clear();
		};

		auto ensureClass = [&](std::string_view name, std::string_view base) -> std::size_t
		{
			for (std::size_t i = 0; i < m_StubClasses.size(); ++i)
			{
				if (m_StubClasses[i].Name == name)
				{
					if (m_StubClasses[i].Base.empty() && !base.empty())
						m_StubClasses[i].Base.assign(base);
					return i;
				}
			}
			ClassInfo info;
			info.Name.assign(name);
			info.Base.assign(base);
			m_StubClasses.push_back(std::move(info));
			return m_StubClasses.size() - 1;
		};

		auto addItem = [&](std::string_view name, std::string_view type, std::string_view doc,
			LuauCompletionItem::KindType kind)
		{
			const auto found = m_ItemByName.find(std::string(name));
			if (found != m_ItemByName.end())
			{
				LuauCompletionItem& existing = m_Items[found->second];
				if (existing.Kind == LuauCompletionItem::KindType::Class
					&& kind == LuauCompletionItem::KindType::Global)
				{
					existing.Kind = LuauCompletionItem::KindType::Global;
					if (existing.Type.empty())
						existing.Type.assign(type);
					if (existing.Doc.empty())
						existing.Doc.assign(doc);
				}
				return;
			}
			LuauCompletionItem item;
			item.Name.assign(name);
			item.Type.assign(type);
			item.Doc.assign(doc);
			item.Kind = kind;
			m_ItemByName.emplace(item.Name, m_Items.size());
			m_Items.push_back(std::move(item));
		};

		auto addMember = [&](std::size_t classIndex, std::string_view name, std::string_view type,
			std::string_view doc, LuauCompletionItem::KindType kind,
			const std::vector<std::string>& params = {},
			const std::vector<std::string>& paramTypes = {})
		{
			ClassInfo& info = m_StubClasses[classIndex];
			for (const LuauCompletionItem& member : info.Members)
				if (member.Name == name)
					return;
			LuauCompletionItem item;
			item.Name.assign(name);
			item.Type.assign(type);
			item.Doc.assign(doc);
			item.Params = params;
			item.ParamTypes = paramTypes;
			item.Kind = kind;
			info.Members.push_back(std::move(item));
		};

		std::size_t lineStart = 0;
		while (lineStart <= text.size())
		{
			const std::size_t lineEnd = text.find('\n', lineStart);
			const bool lastLine = lineEnd == kNone;
			const std::string_view line = Trim(text.substr(lineStart,
				(lastLine ? text.size() : lineEnd) - lineStart));
			lineStart = lastLine ? text.size() + 1 : lineEnd + 1;

			if (StartsWith(line, "---"))
			{
				if (!inCommentBlock)
				{
					inCommentBlock = true;
					docTaken = false;
					blockDoc.clear();
					blockReturn.clear();
				}
				const std::string_view body = line.substr(3);
				if (StartsWith(body, "@"))
				{
					const std::string_view tag = FirstWord(body.substr(1));
					const std::string_view rest = Trim(body.substr(1 + tag.size()));
					if (tag == "class")
					{
						const std::string_view name = FirstWord(rest);
						const std::string_view tail = Trim(rest.substr(name.size()));
						std::string_view base;
						if (!tail.empty() && tail.front() == ':')
							base = FirstWord(Trim(tail.substr(1)));
						if (!name.empty() && IsIdentStart(name.front()))
						{
							currentClass = ensureClass(name, base);
							addItem(name, std::string_view(), blockDoc,
								LuauCompletionItem::KindType::Class);
						}
					}
					else if (tag == "field")
					{
						if (currentClass != kNone)
						{
							const FieldSpec spec = ParseFieldSpec(rest);
							if (!spec.Name.empty() && IsIdentStart(spec.Name.front()))
								addMember(currentClass, spec.Name, spec.Type, spec.Desc,
									LuauCompletionItem::KindType::Field, ExtractFunParams(spec.Type));
						}
					}
					else if (tag == "return")
					{
						if (blockReturn.empty())
						{
							const std::string_view type = FirstWord(rest);
							if (!type.empty())
								blockReturn.assign(type);
						}
					}
					else if (tag == "param")
					{
						const std::string_view name = FirstWord(rest);
						const std::string_view afterName = Trim(rest.substr(name.size()));
						std::string_view type = FirstWord(afterName);
						if (!type.empty() && type.back() == '?')
							type.remove_suffix(1);
						if (!name.empty() && name != "self" && name != "...")
						{
							blockParams.emplace_back(name);
							blockParamTypes.emplace_back(type);
						}
					}
				}
				else
				{
					const std::string_view prose = Trim(body);
					if (!docTaken && !prose.empty())
					{
						blockDoc.assign(prose);
						docTaken = true;
					}
				}
				continue;
			}

			if (!line.empty() && !StartsWith(line, "--"))
			{
				if (StartsWithWord(line, "function"))
				{
					const std::string_view rest = Trim(line.substr(8));
					std::size_t ownerEnd = 0;
					while (ownerEnd < rest.size() && IsIdentPart(rest[ownerEnd]))
						++ownerEnd;
					const std::string_view owner = rest.substr(0, ownerEnd);
					if (!owner.empty() && IsIdentStart(owner.front()) && ownerEnd < rest.size()
						&& (rest[ownerEnd] == ':' || rest[ownerEnd] == '.'))
					{
						std::size_t methodEnd = ownerEnd + 1;
						while (methodEnd < rest.size() && IsIdentPart(rest[methodEnd]))
							++methodEnd;
						const std::string_view method =
							rest.substr(ownerEnd + 1, methodEnd - (ownerEnd + 1));
						if (!method.empty())
						{
							addMember(ensureClass(owner, std::string_view()), method, blockReturn,
								blockDoc, LuauCompletionItem::KindType::Method, blockParams, blockParamTypes);
						}
					}
				}
				else
				{
					std::size_t nameEnd = 0;
					while (nameEnd < line.size() && IsIdentPart(line[nameEnd]))
						++nameEnd;
					const std::string_view name = line.substr(0, nameEnd);
					const std::string_view tail = Trim(line.substr(nameEnd));
					if (!name.empty() && IsIdentStart(name.front()) && StartsWith(tail, "="))
					{
						const std::string_view value = Trim(tail.substr(1));
						if (value == "{}")
						{
							currentClass = ensureClass(name, std::string_view());
							addItem(name, std::string_view(), blockDoc,
								LuauCompletionItem::KindType::Global);
						}
					}
				}
			}
			resetBlock();
		}
	}

	void LuauCompletionIndex::ParseFileText(std::string_view text)
	{
		bool inCommentBlock = false;
		bool docTaken = false;
		std::string blockDoc;
		std::string blockReturn;
		std::size_t currentClass = kNone;
		m_AnnotationFields.clear();

		auto resetBlock = [&]()
		{
			inCommentBlock = false;
			docTaken = false;
			blockDoc.clear();
			blockReturn.clear();
		};

		auto ensureFileClass = [&](std::string_view name, std::string_view base) -> std::size_t
		{
			for (std::size_t i = 0; i < m_FileClasses.size(); ++i)
			{
				if (m_FileClasses[i].Name == name)
				{
					if (m_FileClasses[i].Base.empty() && !base.empty())
						m_FileClasses[i].Base.assign(base);
					return i;
				}
			}
			ClassInfo info;
			info.Name.assign(name);
			info.Base.assign(base);
			m_FileClasses.push_back(std::move(info));
			return m_FileClasses.size() - 1;
		};

		auto addFileItem = [&](std::string_view name, std::string_view type,
			std::string_view doc, LuauCompletionItem::KindType kind)
		{
			for (LuauCompletionItem& item : m_FileItems)
			{
				if (item.Name == name)
				{
					if (item.Kind == LuauCompletionItem::KindType::Class
						&& kind == LuauCompletionItem::KindType::Global)
					{
						item.Kind = LuauCompletionItem::KindType::Global;
						if (item.Type.empty())
							item.Type.assign(type);
						if (item.Doc.empty())
							item.Doc.assign(doc);
					}
					return;
				}
			}
			LuauCompletionItem item;
			item.Name.assign(name);
			item.Type.assign(type);
			item.Doc.assign(doc);
			item.Kind = kind;
			m_FileItems.push_back(std::move(item));
		};

		auto addFileMember = [&](std::size_t classIndex, std::string_view name,
			std::string_view type, std::string_view doc, LuauCompletionItem::KindType kind)
		{
			ClassInfo& info = m_FileClasses[classIndex];
			for (const LuauCompletionItem& member : info.Members)
				if (member.Name == name)
					return;
			LuauCompletionItem item;
			item.Name.assign(name);
			item.Type.assign(type);
			item.Doc.assign(doc);
			item.Kind = kind;
			info.Members.push_back(std::move(item));
		};

		std::size_t lineStart = 0;
		while (lineStart <= text.size())
		{
			const std::size_t lineEnd = text.find('\n', lineStart);
			const bool lastLine = lineEnd == kNone;
			const std::string_view line = Trim(text.substr(lineStart,
				(lastLine ? text.size() : lineEnd) - lineStart));
			lineStart = lastLine ? text.size() + 1 : lineEnd + 1;

			if (StartsWith(line, "---"))
			{
				if (!inCommentBlock)
				{
					inCommentBlock = true;
					docTaken = false;
					blockDoc.clear();
					blockReturn.clear();
				}
				const std::string_view body = line.substr(3);
				if (StartsWith(body, "@"))
				{
					const std::string_view tag = FirstWord(body.substr(1));
					const std::string_view rest = Trim(body.substr(1 + tag.size()));
					if (tag == "class")
					{
						const std::string_view name = FirstWord(rest);
						const std::string_view tail = Trim(rest.substr(name.size()));
						std::string_view base;
						if (!tail.empty() && tail.front() == ':')
							base = FirstWord(Trim(tail.substr(1)));
						if (!name.empty() && IsIdentStart(name.front()))
						{
							currentClass = ensureFileClass(name, base);
							addFileItem(name, std::string_view(), blockDoc,
								LuauCompletionItem::KindType::Class);
						}
					}
					else if (tag == "field")
					{
						const FieldSpec spec = ParseFieldSpec(rest);
						if (!spec.Name.empty() && IsIdentStart(spec.Name.front()))
						{
							bool known = false;
							for (const LuauCompletionItem& existing : m_AnnotationFields)
								if (existing.Name == spec.Name)
								{
									known = true;
									break;
								}
							if (!known)
							{
								LuauCompletionItem field;
								field.Name.assign(spec.Name);
								field.Type.assign(spec.Type);
								field.Doc.assign(spec.Desc);
								field.Kind = LuauCompletionItem::KindType::Field;
								m_AnnotationFields.push_back(std::move(field));
							}
							if (currentClass != kNone)
								addFileMember(currentClass, spec.Name, spec.Type, spec.Desc,
									LuauCompletionItem::KindType::Field);
						}
					}
					else if (tag == "return")
					{
						if (blockReturn.empty())
						{
							const std::string_view type = FirstWord(rest);
							if (!type.empty())
								blockReturn.assign(type);
						}
					}
				}
				else
				{
					const std::string_view prose = Trim(body);
					if (!docTaken && !prose.empty())
					{
						blockDoc.assign(prose);
						docTaken = true;
					}
				}
				continue;
			}

			if (!line.empty() && !StartsWith(line, "--"))
			{
				if (StartsWithWord(line, "local"))
				{
					std::string_view rest = Trim(line.substr(5));
					const bool localFunction = StartsWithWord(rest, "function");
					if (localFunction)
						rest = Trim(rest.substr(8));
					std::size_t nameEnd = 0;
					while (nameEnd < rest.size() && IsIdentPart(rest[nameEnd]))
						++nameEnd;
					const std::string_view name = rest.substr(0, nameEnd);
					if (!name.empty() && IsIdentStart(name.front()))
						addFileItem(name, localFunction && !blockReturn.empty()
								? std::string_view(blockReturn) : std::string_view(),
							blockDoc,
							LuauCompletionItem::KindType::Global);
				}
				else if (StartsWithWord(line, "function"))
				{
					const std::string_view rest = Trim(line.substr(8));
					std::size_t ownerEnd = 0;
					while (ownerEnd < rest.size() && IsIdentPart(rest[ownerEnd]))
						++ownerEnd;
					const std::string_view owner = rest.substr(0, ownerEnd);
					if (owner.empty() || !IsIdentStart(owner.front()))
					{
						resetBlock();
						continue;
					}
					if (ownerEnd < rest.size() && (rest[ownerEnd] == ':' || rest[ownerEnd] == '.'))
					{
						std::size_t methodEnd = ownerEnd + 1;
						while (methodEnd < rest.size() && IsIdentPart(rest[methodEnd]))
							++methodEnd;
						const std::string_view method =
							rest.substr(ownerEnd + 1, methodEnd - (ownerEnd + 1));
						if (!method.empty())
							addFileMember(ensureFileClass(owner, std::string_view()), method,
								blockReturn, blockDoc, LuauCompletionItem::KindType::Method);
					}
					else
					{
						addFileItem(owner, blockReturn.empty() ? std::string_view("function") : blockReturn,
							blockDoc, LuauCompletionItem::KindType::Global);
					}
				}
				else
				{
					std::size_t nameEnd = 0;
					while (nameEnd < line.size() && IsIdentPart(line[nameEnd]))
						++nameEnd;
					const std::string_view name = line.substr(0, nameEnd);
					const std::string_view tail = Trim(line.substr(nameEnd));
					if (!name.empty() && IsIdentStart(name.front()) && StartsWith(tail, "="))
					{
						const std::string_view value = Trim(tail.substr(1));
						if (StartsWith(value, "{"))
						{
							currentClass = ensureFileClass(name, std::string_view());
							addFileItem(name, std::string_view(), blockDoc,
								LuauCompletionItem::KindType::Global);
						}
					}
				}
			}
			resetBlock();
		}
	}

	void LuauCompletionIndex::SetFileSource(std::string_view fileText)
	{
		m_FileItems.clear();
		m_FileClasses.clear();
		m_AnnotationFields.clear();
		m_Inferred.clear();
		if (!Trim(fileText).empty())
		{
			ParseFileText(fileText);
			ParseInferredLocals(fileText);
		}
	}

	void LuauCompletionIndex::CollectFileSymbols(std::vector<std::string>& outLocals,
		std::vector<std::string>& outFields) const
	{
		outLocals.clear();
		outFields.clear();
		for (const LuauCompletionItem& item : m_FileItems)
			if (item.Kind == LuauCompletionItem::KindType::Global)
				outLocals.push_back(item.Name);
		for (const LuauCompletionItem& field : m_AnnotationFields)
			outFields.push_back(field.Name);
		std::function<void(const std::vector<InferredSymbol>&)> collectFields;
		collectFields = [&collectFields, &outFields](const std::vector<InferredSymbol>& fields)
		{
			for (const InferredSymbol& field : fields)
			{
				outFields.push_back(field.Name);
				collectFields(field.Fields);
			}
		};
		for (const InferredSymbol& symbol : m_Inferred)
			collectFields(symbol.Fields);
	}

	std::size_t LuauCompletionIndex::SymbolCount() const
	{
		std::size_t count = m_Items.size() + m_FileItems.size();
		for (const ClassInfo& info : m_StubClasses)
			count += info.Members.size();
		for (const ClassInfo& info : m_FileClasses)
			count += info.Members.size();
		return count;
	}

	const LuauCompletionIndex::ClassInfo* LuauCompletionIndex::ResolveClass(
		std::string_view name) const
	{
		if (name.empty())
			return nullptr;
		for (const ClassInfo& info : m_StubClasses)
			if (info.Name == name)
				return &info;
		for (const ClassInfo& info : m_FileClasses)
			if (info.Name == name)
				return &info;
		for (const ClassInfo& info : m_StubClasses)
			if (EqualsIgnoreCase(info.Name, name))
				return &info;
		for (const ClassInfo& info : m_FileClasses)
			if (EqualsIgnoreCase(info.Name, name))
				return &info;
		return nullptr;
	}

	void LuauCompletionIndex::CollectClassMembers(const ClassInfo* info,
		std::vector<const LuauCompletionItem*>& out) const
	{
		std::vector<std::string> visited;
		int depth = 0;
		while (info && depth < 16)
		{
			++depth;
			if (std::find(visited.begin(), visited.end(), info->Name) != visited.end())
				break;
			visited.push_back(info->Name);
			for (const LuauCompletionItem& member : info->Members)
				out.push_back(&member);
			if (info->Base.empty())
				break;
			info = ResolveClass(info->Base);
		}
	}

	const LuauCompletionIndex::ClassInfo* LuauCompletionIndex::FindClassExact(std::string_view name) const
	{
		if (name.empty())
			return nullptr;
		for (const ClassInfo& info : m_StubClasses)
			if (info.Name == name)
				return &info;
		for (const ClassInfo& info : m_FileClasses)
			if (info.Name == name)
				return &info;
		return nullptr;
	}

	const LuauCompletionItem* LuauCompletionIndex::FindMember(const ClassInfo* info,
		std::string_view name) const
	{
		if (!info)
			return nullptr;
		std::vector<const LuauCompletionItem*> members;
		CollectClassMembers(info, members);
		for (const LuauCompletionItem* member : members)
			if (member->Name == name)
				return member;
		return nullptr;
	}

	void LuauCompletionIndex::CollectGlobals(std::vector<const LuauCompletionItem*>& out,
		bool includeKeywords) const
	{
		out.reserve(out.size() + m_Items.size() + m_FileItems.size());
		for (const LuauCompletionItem& item : m_Items)
		{
			if (!includeKeywords && item.Kind == LuauCompletionItem::KindType::Keyword)
				continue;
			out.push_back(&item);
		}
		for (const LuauCompletionItem& item : m_FileItems)
			out.push_back(&item);
	}

	void LuauCompletionIndex::Query(std::string_view linePrefix, std::size_t maxItems,
		std::vector<LuauCompletionItem>& out) const
	{
		out.clear();

		{
			const std::size_t at = linePrefix.rfind("---@");
			if (at != std::string_view::npos)
			{
				const std::string_view tail = linePrefix.substr(at + 4);
				bool isTagPrefix = true;
				for (const char c : tail)
					if (!IsIdentPart(c))
						isTagPrefix = false;
				if (isTagPrefix)
				{
					for (const LuauCompletionItem& tag : m_Tags)
						if (StartsWithIgnoreCase(tag.Name, tail))
							out.push_back(tag);
					std::sort(out.begin(), out.end(),
						[](const LuauCompletionItem& l, const LuauCompletionItem& r) { return l.Name < r.Name; });
					if (maxItems != 0 && out.size() > maxItems)
						out.resize(maxItems);
					return;
				}
			}
		}

		{
			std::string_view typePrefix;
			if (IsAnnotationTypePosition(linePrefix, &typePrefix))
			{
				CollectTypeCandidates(typePrefix, out);
				if (maxItems != 0 && out.size() > maxItems)
					out.resize(maxItems);
				return;
			}
		}

		std::string receiver;
		std::string prefix;
		char separator = '\0';
		ParseContext(linePrefix, receiver, separator, prefix);

		std::vector<const LuauCompletionItem*> pool;
		bool dedupe = false;
		if (separator != '\0' && !receiver.empty())
		{
			dedupe = true;
			if (receiver == "self")
			{
				dedupe = true;
				if (!m_FileClasses.empty())
					CollectClassMembers(&m_FileClasses.front(), pool);
				if (const ClassInfo* worldScript = ResolveClass("WorldScript"))
					CollectClassMembers(worldScript, pool);
			}
			else if (const ClassInfo* classInfo = ResolveClass(receiver))
			{
				CollectClassMembers(classInfo, pool);
			}
			else
			{
				CollectGlobals(pool, false);
			}
		}
		else
		{
			dedupe = !m_FileItems.empty();
			CollectGlobals(pool, true);
		}

		const std::vector<const LuauCompletionItem*>* candidates = &pool;
		std::vector<const LuauCompletionItem*> unique;
		if (dedupe)
		{
			unique.reserve(pool.size());
			std::unordered_map<std::string, std::size_t> indexByName;
			indexByName.reserve(pool.size() * 2);
			const auto infoScore = [](const LuauCompletionItem& item)
			{
				return (item.Doc.empty() ? 0 : 2) + (item.Type.empty() ? 0 : 1);
			};
			for (const LuauCompletionItem* item : pool)
			{
				const std::string key = LowerCopy(item->Name);
				const auto found = indexByName.find(key);
				if (found == indexByName.end())
				{
					indexByName.emplace(key, unique.size());
					unique.push_back(item);
					continue;
				}
				if (infoScore(*item) > infoScore(*unique[found->second]))
					unique[found->second] = item;
			}
			candidates = &unique;
		}

		std::vector<const LuauCompletionItem*> matched;
		matched.reserve(candidates->size());
		for (const LuauCompletionItem* item : *candidates)
			if (StartsWithIgnoreCase(item->Name, prefix))
				matched.push_back(item);
		if (matched.empty() && !prefix.empty())
		{
			for (const LuauCompletionItem* item : *candidates)
				if (ContainsIgnoreCase(item->Name, prefix))
					matched.push_back(item);
		}

		std::sort(matched.begin(), matched.end(),
			[](const LuauCompletionItem* left, const LuauCompletionItem* right)
			{
				const int rankLeft = KindRank(left->Kind);
				const int rankRight = KindRank(right->Kind);
				if (rankLeft != rankRight)
					return rankLeft < rankRight;
				const int nameOrder = CompareIgnoreCase(left->Name, right->Name);
				if (nameOrder != 0)
					return nameOrder < 0;
				return left->Name < right->Name;
			});

		const std::size_t limit = (maxItems == 0) ? matched.size()
			: std::min(matched.size(), maxItems);
		out.reserve(limit);
		for (std::size_t i = 0; i < limit; ++i)
			out.push_back(*matched[i]);
	}

// ----------------------------------------------------------------------------
	//
	const LuauCompletionIndex::InferredSymbol* LuauCompletionIndex::FindInferred(
		std::string_view name) const
	{
		for (auto it = m_Inferred.rbegin(); it != m_Inferred.rend(); ++it)
			if (it->Name == name)
				return &*it;
		return nullptr;
	}

	std::vector<LuauCompletionIndex::InferredSymbol>::iterator LuauCompletionIndex::FindInferred(
		std::string_view name)
	{
		for (auto it = m_Inferred.end(); it != m_Inferred.begin();)
		{
			--it;
			if (it->Name == name)
				return it;
		}
		return m_Inferred.end();
	}

	const LuauCompletionIndex::InferredSymbol* LuauCompletionIndex::FindInferredField(
		const InferredSymbol* symbol, std::string_view name)
	{
		if (!symbol)
			return nullptr;
		for (auto it = symbol->Fields.rbegin(); it != symbol->Fields.rend(); ++it)
			if (it->Name == name)
				return &*it;
		return nullptr;
	}

	const LuauCompletionIndex::InferredSymbol* LuauCompletionIndex::FindInferredFieldAnywhere(
		std::string_view name) const
	{
		if (name.empty())
			return nullptr;
		for (auto root = m_Inferred.rbegin(); root != m_Inferred.rend(); ++root)
			if (const InferredSymbol* field = FindInferredField(&*root, name))
				if (!field->Type.empty())
					return field;
		for (auto root = m_Inferred.rbegin(); root != m_Inferred.rend(); ++root)
			for (auto field = root->Fields.rbegin(); field != root->Fields.rend(); ++field)
				if (const InferredSymbol* nested = FindInferredField(&*field, name))
					if (!nested->Type.empty())
						return nested;
		return nullptr;
	}

	void LuauCompletionIndex::ParseInferredLocals(std::string_view text)
	{
		m_Inferred.clear();
		const std::string masked = MaskCommentsAndStrings(text);
		if (masked.empty())
			return;

		std::function<void(std::size_t, int, std::vector<InferredSymbol>&)> parseFields;
		std::function<std::string(std::size_t, int, std::vector<InferredSymbol>*)> inferType;

		parseFields = [&](std::size_t brace, int depth, std::vector<InferredSymbol>& out)
		{
			if (depth > 4)
				return;
			std::size_t pos = brace + 1;
			while (pos < masked.size())
			{
				pos = SkipBlanksAt(masked, pos);
				while (pos < masked.size() && (masked[pos] == ',' || masked[pos] == ';'))
					pos = SkipBlanksAt(masked, pos + 1);
				if (pos >= masked.size() || masked[pos] == '}')
					break;
				if (!IsIdentStart(masked[pos]))
				{
					const std::size_t before = pos;
					pos = SkipValueExpression(masked, pos);
					if (pos == before)
						++pos;
					continue;
				}
				std::size_t nameEnd = pos;
				while (nameEnd < masked.size() && IsIdentPart(masked[nameEnd]))
					++nameEnd;
				const std::string fieldName = masked.substr(pos, nameEnd - pos);
				std::size_t after = SkipBlanksAt(masked, nameEnd);
				if (after >= masked.size() || masked[after] != '=' ||
					(after + 1 < masked.size() && masked[after + 1] == '='))
				{
					const std::size_t before = pos;
					pos = SkipValueExpression(masked, pos);
					if (pos == before)
						++pos;
					continue;
				}
				std::vector<InferredSymbol> nested;
				const std::string type = inferType(after + 1, depth + 1, &nested);
				if (!type.empty())
				{
					InferredSymbol field;
					field.Name = fieldName;
					field.Type = type;
					field.Fields = std::move(nested);
					const auto existing = std::find_if(out.begin(), out.end(),
						[&fieldName](const InferredSymbol& item) { return item.Name == fieldName; });
					if (existing != out.end())
						*existing = std::move(field);
					else
						out.push_back(std::move(field));
				}
				pos = SkipValueExpression(masked, after + 1);
			}
		};

		inferType = [&](std::size_t pos, int depth, std::vector<InferredSymbol>* fields) -> std::string
		{
			if (fields)
				fields->clear();
			pos = SkipBlanksAt(masked, pos);
			if (pos >= masked.size() || depth > 4)
				return std::string();
			const char first = masked[pos];
			if (first == '{')
			{
				if (fields)
					parseFields(pos, depth, *fields);
				return "table";
			}
			if (first == '"' || first == '\'')
				return "string";
			if (first == '[' && pos + 1 < masked.size() && masked[pos + 1] == '[')
				return "string";
			if (first >= '0' && first <= '9')
			{
				std::size_t probe = pos;
				while (probe < masked.size() && (IsIdentPart(masked[probe]) || masked[probe] == '.'))
					++probe;
				return "number";
			}
			if ((first == '-' || first == '+') && pos + 1 < masked.size())
			{
				const std::size_t next = SkipBlanksAt(masked, pos + 1);
				if (next < masked.size() && masked[next] >= '0' && masked[next] <= '9')
				{
					std::size_t probe = next;
					while (probe < masked.size() && (IsIdentPart(masked[probe]) || masked[probe] == '.'))
						++probe;
					return "number";
				}
				return std::string();
			}
			if (!IsIdentStart(first))
				return std::string();
			std::size_t end = pos;
			while (end < masked.size() && IsIdentPart(masked[end]))
				++end;
			const std::string name = masked.substr(pos, end - pos);
			if (name == "true" || name == "false")
				return "boolean";
			if (name == "nil")
				return "nil";
			if (name == "function")
				return "function";
			const std::size_t after = SkipBlanksAt(masked, end);
			if (after < masked.size() && masked[after] == '.' && ResolveClass(name))
			{
				std::size_t memberEnd = SkipBlanksAt(masked, after + 1);
				std::size_t cursor = memberEnd;
				while (cursor < masked.size() && IsIdentPart(masked[cursor]))
					++cursor;
				if (masked.substr(memberEnd, cursor - memberEnd) == "new")
					return name;
			}

// ----------------------------------------------------------------------------
			{
				const LuauCompletionIndex& lookup =
					*static_cast<const LuauCompletionIndex*>(this);
				const InferredSymbol* tableSymbol = nullptr;
				std::string type;
				bool resolved = false;
				const InferredSymbol* root = lookup.FindInferred(name);
				if (root && root->Type == "table")
				{
					type = root->Type;
					tableSymbol = root;
					resolved = true;
				}
				else
				{
					for (const LuauCompletionItem& item : m_FileItems)
					{
						if (item.Name == name && !item.Type.empty())
						{
							type = item.Type;
							resolved = true;
							break;
						}
					}
					if (!resolved && root && !root->Type.empty())
					{
						type = root->Type;
						resolved = true;
					}
				}
				if (!resolved && name == "self" && !m_FileClasses.empty())
				{
					if (const InferredSymbol* classTable = lookup.FindInferred(m_FileClasses.front().Name))
					{
						type = classTable->Type;
						tableSymbol = (type == "table") ? classTable : nullptr;
						resolved = !type.empty();
					}
					if (!resolved)
					{
						type = m_FileClasses.front().Name;
						resolved = true;
					}
				}
				if (!resolved && FindClassExact(name))
				{
					type = name;
					resolved = true;
				}
				std::size_t cursor = end;
				while (resolved)
				{
					const std::size_t separatorPos = SkipBlanksAt(masked, cursor);
					if (separatorPos >= masked.size()
						|| (masked[separatorPos] != '.' && masked[separatorPos] != ':'))
						break;
					const std::size_t memberStart = SkipBlanksAt(masked, separatorPos + 1);
					std::size_t memberEnd = memberStart;
					while (memberEnd < masked.size() && IsIdentPart(masked[memberEnd]))
						++memberEnd;
					if (memberEnd == memberStart || !IsIdentStart(masked[memberStart]))
					{
						resolved = false;
						break;
					}
					const std::string member = masked.substr(memberStart, memberEnd - memberStart);
					if (tableSymbol)
					{
						const InferredSymbol* field = FindInferredField(tableSymbol, member);
						if (!field || field->Type.empty())
						{
							resolved = false;
							break;
						}
						type = field->Type;
						tableSymbol = (type == "table") ? field : nullptr;
					}
					else
					{
						const LuauCompletionItem* item = FindMember(FindClassExact(type), member);
						if (!item || item->Type.empty())
						{
							resolved = false;
							break;
						}
						type = item->Type;
					}
					cursor = memberEnd;
				}
				if (resolved && type == "table" && fields && tableSymbol)
					*fields = tableSymbol->Fields;
				if (resolved)
				{
					const std::size_t callPos = SkipBlanksAt(masked, cursor);
					if (callPos < masked.size() && masked[callPos] == '(')
						type = FirstReturnType(type);
					if (!type.empty())
						return type;
				}
			}
			return std::string();
		};

		const auto setField = [](InferredSymbol& container, const std::string& name,
			const std::string& type, std::vector<InferredSymbol> fields)
		{
			for (InferredSymbol& field : container.Fields)
			{
				if (field.Name == name)
				{
					field.Type = type;
					field.Fields = std::move(fields);
					return;
				}
			}
			InferredSymbol field;
			field.Name = name;
			field.Type = type;
			field.Fields = std::move(fields);
			container.Fields.push_back(std::move(field));
		};
		const auto ensureTableField = [&setField](InferredSymbol& container, const std::string& name)
			-> InferredSymbol*
		{
			for (InferredSymbol& field : container.Fields)
				if (field.Name == name)
					return &field;
			InferredSymbol field;
			field.Name = name;
			field.Type = "table";
			container.Fields.push_back(std::move(field));
			return &container.Fields.back();
		};
		const auto appendSymbol = [this](std::string name, std::string type,
			std::vector<InferredSymbol> fields)
		{
			InferredSymbol symbol;
			symbol.Name = std::move(name);
			symbol.Type = std::move(type);
			symbol.Fields = std::move(fields);
			for (LuauCompletionItem& item : m_FileItems)
			{
				if (item.Name == symbol.Name)
				{
					if (item.Type.empty() && !symbol.Type.empty())
						item.Type = symbol.Type;
					break;
				}
			}
			m_Inferred.push_back(std::move(symbol));
		};

		std::size_t index = 0;
		while (index < masked.size())
		{
			if (IsBlank(masked[index]))
			{
				++index;
				continue;
			}
			if (!IsIdentStart(masked[index]))
			{
				index = NextLineStart(masked, index);
				continue;
			}

			const std::string_view view(masked);
			const bool isLocal = StartsWithWord(view.substr(index), "local");
			std::size_t cursor = isLocal ? SkipBlanksAt(masked, index + 5) : index;
			const bool functionDecl = StartsWithWord(view.substr(cursor), "function");
			if (functionDecl)
				cursor = SkipBlanksAt(masked, cursor + 8);
			std::size_t nameEnd = cursor;
			while (nameEnd < masked.size() && IsIdentPart(masked[nameEnd]))
				++nameEnd;
			if (nameEnd == cursor || !IsIdentStart(masked[cursor]))
			{
				index = NextLineStart(masked, index);
				continue;
			}
			const std::string name = masked.substr(cursor, nameEnd - cursor);
			std::size_t after = SkipBlanksAt(masked, nameEnd);
			if (functionDecl)
			{
				if (isLocal || after >= masked.size() ||
					(masked[after] != ':' && masked[after] != '.'))
					appendSymbol(name, "function", {});
				index = NextLineStart(masked, index);
				continue;
			}
			if (after < masked.size() && (masked[after] == ',' || masked[after] == '('))
			{
				index = NextLineStart(masked, index);
				continue;
			}
			const bool assignment = after < masked.size() && masked[after] == '=' &&
				(after + 1 >= masked.size() || masked[after + 1] != '=');
			if (assignment)
			{
				std::vector<InferredSymbol> fields;
				const std::string type = inferType(after + 1, 0, &fields);
				if (isLocal)
				{
					appendSymbol(name, type, std::move(fields));
				}
				else if (auto existing = FindInferred(name); existing != m_Inferred.end())
				{
					if (!type.empty())
					{
						existing->Type = type;
						if (type == "table")
							existing->Fields = std::move(fields);
					}
				}
				index = SkipValueExpression(masked, after + 1);
				continue;
			}
			if (!isLocal && after < masked.size() && masked[after] == '{')
			{
				std::vector<InferredSymbol> fields;
				const std::string type = inferType(after, 0, &fields);
				if (!type.empty())
					appendSymbol(name, type, std::move(fields));
				index = SkipValueExpression(masked, after);
				continue;
			}
			if (!isLocal && after < masked.size() && masked[after] == '.')
			{
				std::vector<std::string> chain { name };
				std::size_t chainEnd = after;
				while (chainEnd < masked.size() && masked[chainEnd] == '.')
				{
					const std::size_t segment = SkipBlanksAt(masked, chainEnd + 1);
					std::size_t segmentEnd = segment;
					while (segmentEnd < masked.size() && IsIdentPart(masked[segmentEnd]))
						++segmentEnd;
					if (segmentEnd == segment || !IsIdentStart(masked[segment]))
						break;
					chain.push_back(masked.substr(segment, segmentEnd - segment));
					chainEnd = SkipBlanksAt(masked, segmentEnd);
				}
				if (chain.size() >= 2 && chainEnd < masked.size() && masked[chainEnd] == '=' &&
					(chainEnd + 1 >= masked.size() || masked[chainEnd + 1] != '='))
				{
					const auto root = FindInferred(chain.front());
					if (root != m_Inferred.end() && root->Type == "table")
					{
						std::vector<InferredSymbol> fields;
						const std::string type = inferType(chainEnd + 1, 0, &fields);
						if (!type.empty())
						{
							InferredSymbol* container = &*root;
							for (std::size_t step = 1; container && step + 1 < chain.size(); ++step)
								container = ensureTableField(*container, chain[step]);
							if (container)
								setField(*container, chain.back(), type, std::move(fields));
						}
					}
				}
				index = SkipValueExpression(masked, chainEnd + 1);
				continue;
			}
			if (isLocal)
			{
				appendSymbol(name, std::string(), {});
			}
			index = NextLineStart(masked, index);
		}
	}

	bool LuauCompletionIndex::Describe(std::string_view linePrefix, std::string_view word,
		LuauCompletionItem& out) const
	{
		if (word.empty())
			return false;
		std::vector<LuauCompletionItem> items;
		Query(linePrefix, 0, items);
		LuauCompletionItem untyped;
		auto enrichMethodType = [](LuauCompletionItem& item)
		{
			if (item.Kind == LuauCompletionItem::KindType::Method && !item.Params.empty())
			{
				std::string sig = "fun(";
				for (std::size_t i = 0; i < item.Params.size(); ++i)
				{
					if (i > 0) sig += ", ";
					sig += item.Params[i];
					if (i < item.ParamTypes.size() && !item.ParamTypes[i].empty())
					{
						sig += ": ";
						sig += item.ParamTypes[i];
					}
				}
				sig += ")";
				if (!item.Type.empty())
				{
					sig += ": ";
					sig += item.Type;
				}
				item.Type = std::move(sig);
			}
		};

		const auto matchExactName = [&items, &untyped, word, &out, &enrichMethodType]() -> bool
		{
			for (const LuauCompletionItem& item : items)
				if (item.Name == word)
				{
					if (!item.Type.empty() || !item.Doc.empty() || !item.Params.empty())
					{
						out = item;
						enrichMethodType(out);
						return true;
					}
					if (untyped.Name.empty())
						untyped = item;
				}
			return false;
		};
		std::string contextReceiver;
		std::string contextPrefix;
		char contextSeparator = '\0';
		ParseContext(linePrefix, contextReceiver, contextSeparator, contextPrefix);
		const bool receiverIsKnownClass = contextSeparator != '\0' && !contextReceiver.empty()
			&& ((contextReceiver == "self" && !m_FileClasses.empty())
				|| ResolveClass(contextReceiver) != nullptr);
		if (receiverIsKnownClass && matchExactName())
			return true;
		//
		for (const LuauCompletionItem& item : m_AnnotationFields)
			if (item.Name == word)
			{
				out = item;
				return true;
			}
		for (const LuauCompletionItem& item : m_AnnotationFields)
			if (EqualsIgnoreCase(item.Name, word))
			{
				out = item;
				return true;
			}
		//
		if (linePrefix.rfind("---@") != std::string_view::npos)
		{
			std::vector<LuauCompletionItem> types;
			CollectTypeCandidates(word, types);
			for (const LuauCompletionItem& item : types)
				if (item.Name == word)
				{
					out = item;
					return true;
				}
			for (const LuauCompletionItem& item : types)
				if (EqualsIgnoreCase(item.Name, word))
				{
					out = item;
					return true;
				}
		}
		{
			const auto trimmed = [](std::string_view value)
			{
				std::size_t end = value.size();
				while (end > 0 && IsBlank(value[end - 1]))
					--end;
				return value.substr(0, end);
			};

			std::string_view prefix = trimmed(linePrefix);
			if (!prefix.empty() && prefix.back() == '.')
			{
				prefix.remove_suffix(1);
				std::vector<std::string> chain;
				bool valid = true;
				while (true)
				{
					prefix = trimmed(prefix);
					const std::size_t end = prefix.size();
					std::size_t start = end;
					while (start > 0 && IsIdentPart(prefix[start - 1]))
						--start;
					if (start == end || !IsIdentStart(prefix[start]) || chain.size() >= 8)
					{
						valid = false;
						break;
					}
					chain.insert(chain.begin(), std::string(prefix.substr(start, end - start)));
					prefix = trimmed(prefix.substr(0, start));
					if (!prefix.empty() && prefix.back() == '.')
					{
						prefix.remove_suffix(1);
						continue;
					}
					break;
				}
				if (valid && !chain.empty())
				{
					const InferredSymbol* symbol = FindInferred(chain.front());
					if (!symbol && chain.front() == "self" && !m_FileClasses.empty())
					{
						for (const ClassInfo& info : m_FileClasses)
						{
							const InferredSymbol* classTable = FindInferred(info.Name);
							if (classTable && classTable->Type == "table")
							{
								symbol = classTable;
								break;
							}
						}
						if (!symbol)
							symbol = FindInferred(m_FileClasses.front().Name);
					}
					if (!symbol)
						symbol = FindInferredFieldAnywhere(chain.front());
					for (std::size_t step = 1; symbol && step < chain.size(); ++step)
						symbol = FindInferredField(symbol, chain[step]);
					if (symbol && symbol->Type == "table")
					{
						const InferredSymbol* field = FindInferredField(symbol, word);
						if (field && !field->Type.empty())
						{
							out.Name.assign(word);
							out.Type = field->Type;
							out.Kind = LuauCompletionItem::KindType::Field;
							return true;
						}
					}
				}
			}

			if (const InferredSymbol* local = FindInferred(word))
			{
				if (!local->Type.empty())
				{
					out.Name.assign(word);
					out.Type = local->Type;
					out.Kind = LuauCompletionItem::KindType::Global;
					return true;
				}
			}
			if (const InferredSymbol* field = FindInferredFieldAnywhere(word))
			{
				out.Name.assign(word);
				out.Type = field->Type;
				out.Kind = LuauCompletionItem::KindType::Field;
				return true;
			}
		}
		if (!receiverIsKnownClass && matchExactName())
			return true;
		for (const LuauCompletionItem& item : items)
			if (EqualsIgnoreCase(item.Name, word))
			{
				if (!item.Type.empty() || !item.Doc.empty() || !item.Params.empty())
				{
					out = item;
					enrichMethodType(out);
					return true;
				}
				if (untyped.Name.empty())
					untyped = item;
			}
		if (!untyped.Name.empty())
		{
			out = untyped;
			enrichMethodType(out);
			return true;
		}
		return false;
	}

	void LuauCompletionIndex::CollectTypeCandidates(std::string_view prefix,
		std::vector<LuauCompletionItem>& out) const
	{
		out.clear();

		const auto appendBase = [&](const AnnotationBaseType& base)
		{
			if (!prefix.empty() && !StartsWithIgnoreCase(base.Name, prefix))
				return;
			LuauCompletionItem item;
			item.Name.assign(base.Name);
			item.Doc.assign(base.Doc);
			item.Kind = LuauCompletionItem::KindType::Keyword;
			out.push_back(std::move(item));
		};
		for (const AnnotationBaseType& base : kAnnotationCommonBaseTypes)
			appendBase(base);

		const auto findClass = [this](std::string_view name) -> const ClassInfo*
		{
			for (const ClassInfo& info : m_StubClasses)
				if (EqualsIgnoreCase(info.Name, name))
					return &info;
			for (const ClassInfo& info : m_FileClasses)
				if (EqualsIgnoreCase(info.Name, name))
					return &info;
			return nullptr;
		};
		const auto findItemDoc = [this](std::string_view name) -> std::string
		{
			for (const LuauCompletionItem& item : m_Items)
				if (EqualsIgnoreCase(item.Name, name))
					return item.Doc;
			return {};
		};
		for (const AnnotationEngineType& engine : kAnnotationEngineTypes)
		{
			if (!prefix.empty() && !StartsWithIgnoreCase(engine.Name, prefix))
				continue;
			if (!findClass(engine.Name))
				continue;
			std::string doc = findItemDoc(engine.Name);
			if (doc.empty())
				doc = engine.FallbackDoc;
			LuauCompletionItem item;
			item.Name.assign(engine.Name);
			item.Doc = std::move(doc);
			item.Kind = LuauCompletionItem::KindType::Class;
			out.push_back(std::move(item));
		}

		for (const AnnotationBaseType& base : kAnnotationOtherBaseTypes)
			appendBase(base);

		std::vector<LuauCompletionItem> named;
		const auto addClass = [&](std::string_view name)
		{
			if (name.empty())
				return;
			for (const LuauCompletionItem& existing : named)
				if (EqualsIgnoreCase(existing.Name, name))
					return;
			for (const LuauCompletionItem& existing : out)
				if (EqualsIgnoreCase(existing.Name, name))
					return;
			LuauCompletionItem item;
			item.Name.assign(name);
			item.Kind = LuauCompletionItem::KindType::Class;
			for (const LuauCompletionItem& source : m_Items)
				if (EqualsIgnoreCase(source.Name, name))
				{
					item.Doc = source.Doc;
					break;
				}
			named.push_back(std::move(item));
		};
		for (const ClassInfo& info : m_StubClasses)
			addClass(info.Name);
		for (const ClassInfo& info : m_FileClasses)
			addClass(info.Name);

		std::sort(named.begin(), named.end(),
			[](const LuauCompletionItem& left, const LuauCompletionItem& right)
			{
				const int order = CompareIgnoreCase(left.Name, right.Name);
				if (order != 0)
					return order < 0;
				return left.Name < right.Name;
			});
		for (LuauCompletionItem& item : named)
			if (prefix.empty() || StartsWithIgnoreCase(item.Name, prefix))
				out.push_back(std::move(item));
	}

	void LuauCompletionIndex::ParseContext(std::string_view linePrefix, std::string& receiver,
		char& separator, std::string& prefix)
	{
		receiver.clear();
		separator = '\0';
		prefix.clear();

		const std::size_t cursor = linePrefix.size();
		std::size_t identifierStart = cursor;
		while (identifierStart > 0 && IsIdentPart(linePrefix[identifierStart - 1]))
			--identifierStart;
		if (identifierStart < cursor && IsIdentStart(linePrefix[identifierStart]))
			prefix.assign(linePrefix.substr(identifierStart, cursor - identifierStart));

		std::size_t beforeSeparator = identifierStart;
		while (beforeSeparator > 0 && IsBlank(linePrefix[beforeSeparator - 1]))
			--beforeSeparator;
		if (beforeSeparator == 0)
			return;
		const char found = linePrefix[beforeSeparator - 1];
		if (found != '.' && found != ':')
			return;

		std::size_t receiverEnd = beforeSeparator - 1;
		while (receiverEnd > 0 && IsBlank(linePrefix[receiverEnd - 1]))
			--receiverEnd;
		std::size_t receiverStart = receiverEnd;
		while (receiverStart > 0 && IsIdentPart(linePrefix[receiverStart - 1]))
			--receiverStart;
		if (receiverStart == receiverEnd || !IsIdentStart(linePrefix[receiverStart]))
			return;

		receiver.assign(linePrefix.substr(receiverStart, receiverEnd - receiverStart));
		separator = found;
	}
}
