#pragma once

//
//
//

#include "WUI/Language/SlangHighlight.h"

#include "World/Renderer/MaterialSurfaceContract.hlsli"
#include "World/Script/Tooling/LuauCompletion.h"
#include "World/WUI/WuiCodeEditor.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace World
{
	//
	namespace SlangSemantics
	{
		enum class Origin : unsigned char
		{
			FileScope,
			Parameter,
			Local,
			Member,
		};

		struct Decl
		{
			std::string Name;
			std::string Type;
			Origin Origin = Origin::FileScope;
			bool Function = false;
			bool TypeName = false;
			int Line = 0;
			int ScopeStart = -1;
			int ScopeEnd = -1;
		};

		struct Scope
		{
			int Start = 0;
			int End = 0;
		};

		struct FileIndex
		{
			std::vector<Decl> Decls;
			std::vector<Scope> Scopes;
			std::vector<std::string> Names;
		};

		inline bool IsIdentStart(char c)
		{
			return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
		}
		inline bool IsIdentChar(char c)
		{
			return IsIdentStart(c) || (c >= '0' && c <= '9');
		}
		inline bool IsBlank(char c)
		{
			return c == ' ' || c == '\t' || c == '\r';
		}
		inline std::string_view Trim(std::string_view text)
		{
			while (!text.empty() && IsBlank(text.front()))
				text.remove_prefix(1);
			while (!text.empty() && IsBlank(text.back()))
				text.remove_suffix(1);
			return text;
		}

		inline std::string CleanLine(std::string_view line, bool& blockComment)
		{
			std::string out(line.size(), ' ');
			std::size_t index = 0;
			while (index < line.size())
			{
				const char c = line[index];
				if (blockComment)
				{
					if (c == '*' && index + 1 < line.size() && line[index + 1] == '/')
					{
						blockComment = false;
						index += 2;
						continue;
					}
					++index;
					continue;
				}
				if (c == '/' && index + 1 < line.size() && line[index + 1] == '/')
					break;
				if (c == '/' && index + 1 < line.size() && line[index + 1] == '*')
				{
					blockComment = true;
					index += 2;
					continue;
				}
				if (c == '"' || c == '\'')
				{
					const char quote = c;
					++index;
					while (index < line.size())
					{
						if (line[index] == '\\' && index + 1 < line.size())
						{
							index += 2;
							continue;
						}
						if (line[index] == quote)
						{
							++index;
							break;
						}
						++index;
					}
					continue;
				}
				out[index] = c;
				++index;
			}
			return out;
		}

		struct Word
		{
			std::string_view Text;
			std::size_t Start = 0;
			std::size_t End = 0;
		};

		inline void Tokenize(std::string_view code, std::vector<Word>& out)
		{
			out.clear();
			std::size_t index = 0;
			while (index < code.size())
			{
				if (!IsIdentStart(code[index]))
				{
					++index;
					continue;
				}
				const std::size_t start = index;
				while (index < code.size() && IsIdentChar(code[index]))
					++index;
				out.push_back(Word { code.substr(start, index - start), start, index });
			}
		}

		struct Param
		{
			std::string Name;
			std::string Type;
		};

		struct Signature
		{
			std::string Name;
			std::string ReturnType;
			std::vector<Param> Params;
			bool HasBody = false;
			bool BraceOnLine = false;
		};

		inline bool MatchesWord(std::string_view code, std::string_view keyword)
		{
			return code.size() > keyword.size() && code.compare(0, keyword.size(), keyword) == 0
				&& IsBlank(code[keyword.size()]);
		}

		inline bool StartsWithTypeIntro(std::string_view code)
		{
			static const char* const kIntro[] = { "struct", "interface", "class", "enum", "namespace",
				"using", "typedef", "import", "module", "cbuffer", "tbuffer", "public", "private",
				"internal", "static_assert" };
			for (const char* keyword : kIntro)
				if (MatchesWord(code, keyword))
					return true;
			return false;
		}

		inline bool IsDeclaratorType(std::string_view word, const std::vector<std::string>& fileTypes)
		{
			for (const std::string& name : fileTypes)
				if (word == name)
					return true;
			const SlangSymbols::Symbol* symbol = SlangSymbols::Find(word);
			if (symbol == nullptr)
				return false;
			return symbol->Kind == SlangSymbols::Class::Type
				|| symbol->Kind == SlangSymbols::Class::EngineType;
		}

		inline bool IsReturnType(std::string_view word, const std::vector<std::string>& fileTypes)
		{
			return word == "void" || IsDeclaratorType(word, fileTypes);
		}

		// `float2 uv`, `MaterialInputs input`, `const float3& tint`, `T transform`, `float x = 1` →
		inline void AddParam(std::string_view text, std::vector<Param>& out)
		{
			const std::size_t equal = text.find('=');
			if (equal != std::string_view::npos)
				text = text.substr(0, equal);
			text = Trim(text);
			if (text.empty() || text == "void")
				return;
			std::size_t end = text.size();
			while (end > 0 && IsBlank(text[end - 1]))
				--end;
			std::size_t start = end;
			while (start > 0 && IsIdentChar(text[start - 1]))
				--start;
			if (start == end || !IsIdentStart(text[start]))
				return;
			const std::string_view name = text.substr(start, end - start);
			std::string_view type = Trim(text.substr(0, start));
			while (!type.empty() && (type.back() == '*' || type.back() == '&'))
			{
				type.remove_suffix(1);
				type = Trim(type);
			}
			if (type.empty())
				return;
			for (char c : type)
				if (!IsIdentChar(c) && !IsBlank(c) && c != ':' && c != '*' && c != '&'
					&& c != '<' && c != '>')
					return;
			Param param;
			param.Name.assign(name);
			param.Type.assign(type);
			out.push_back(std::move(param));
		}

		inline void ParseParams(std::string_view list, std::vector<Param>& out)
		{
			int nesting = 0;
			std::size_t start = 0;
			for (std::size_t index = 0; index <= list.size(); ++index)
			{
				const bool atEnd = index == list.size();
				const char c = atEnd ? ',' : list[index];
				if (!atEnd)
				{
					if (c == '(' || c == '[' || c == '{' || c == '<')
						++nesting;
					else if ((c == ')' || c == ']' || c == '}' || c == '>') && nesting > 0)
						--nesting;
				}
				if (c == ',' && nesting == 0)
				{
					AddParam(list.substr(start, index - start), out);
					start = index + 1;
				}
			}
		}

		inline bool ParseSignature(std::string_view code, const std::vector<std::string>& fileTypes,
			bool nextCodeLineStartsBrace, Signature& out)
		{
			const std::size_t open = code.find('(');
			if (open == std::string_view::npos)
				return false;
			int depth = 0;
			std::size_t close = std::string_view::npos;
			for (std::size_t index = open; index < code.size(); ++index)
			{
				if (code[index] == '(')
					++depth;
				else if (code[index] == ')')
				{
					--depth;
					if (depth == 0)
					{
						close = index;
						break;
					}
				}
			}
			if (close == std::string_view::npos)
				return false;

			std::size_t nameEnd = open;
			while (nameEnd > 0 && IsBlank(code[nameEnd - 1]))
				--nameEnd;
			if (nameEnd > 0 && code[nameEnd - 1] == '>')
			{
				int angle = 0;
				std::size_t probe = nameEnd;
				std::size_t openAngle = std::string_view::npos;
				while (probe > 0)
				{
					--probe;
					if (code[probe] == '>')
						++angle;
					else if (code[probe] == '<')
					{
						--angle;
						if (angle <= 0)
						{
							openAngle = probe;
							break;
						}
					}
				}
				if (openAngle == std::string_view::npos)
					return false;
				nameEnd = openAngle;
				while (nameEnd > 0 && IsBlank(code[nameEnd - 1]))
					--nameEnd;
			}
			std::size_t nameStart = nameEnd;
			while (nameStart > 0 && IsIdentChar(code[nameStart - 1]))
				--nameStart;
			if (nameStart == nameEnd || !IsIdentStart(code[nameStart]))
				return false;
			const std::string_view name = code.substr(nameStart, nameEnd - nameStart);
			if (const SlangSymbols::Symbol* known = SlangSymbols::Find(name))
				if (known->Kind == SlangSymbols::Class::Keyword || known->Kind == SlangSymbols::Class::Type)
					return false;

			const std::string_view head = Trim(code.substr(0, nameStart));
			if (head.empty())
				return false;
			std::size_t returnEnd = head.size();
			std::size_t returnStart = returnEnd;
			while (returnStart > 0 && IsIdentChar(head[returnStart - 1]))
				--returnStart;
			const std::string_view returnType = head.substr(returnStart, returnEnd - returnStart);
			if (returnType.empty() || !IsReturnType(returnType, fileTypes))
				return false;

			const std::string_view tail = Trim(code.substr(close + 1));
			const bool braceOnLine = !tail.empty() && tail.front() == '{';
			const bool hasBody = braceOnLine || (tail.empty() && nextCodeLineStartsBrace);
			if (!hasBody && tail != ";")
				return false;

			out.Name.assign(name);
			out.ReturnType.assign(returnType);
			out.Params.clear();
			out.HasBody = hasBody;
			out.BraceOnLine = braceOnLine;
			ParseParams(code.substr(open + 1, close - open - 1), out.Params);
			return true;
		}

		inline bool ParseStatementDecl(std::string_view code, const std::vector<std::string>& fileTypes,
			Decl& out)
		{
			std::vector<Word> words;
			Tokenize(code, words);
			if (words.size() < 2)
				return false;
			std::size_t typeIndex = words.size();
			for (std::size_t index = 0; index < words.size(); ++index)
			{
				if (!IsDeclaratorType(words[index].Text, fileTypes))
					continue;
				typeIndex = index;
				break;
			}
			if (typeIndex == words.size() || typeIndex + 1 >= words.size())
				return false;
			for (std::size_t index = 0; index < typeIndex; ++index)
			{
				const SlangSymbols::Symbol* symbol = SlangSymbols::Find(words[index].Text);
				if (symbol == nullptr || symbol->Kind != SlangSymbols::Class::Keyword)
					return false;
			}
			const Word& name = words[typeIndex + 1];
			const std::string_view between = code.substr(words[typeIndex].End, name.Start - words[typeIndex].End);
			for (char c : between)
				if (!IsBlank(c) && c != '*' && c != '&' && c != '<' && c != '>' && c != ':')
					return false;
			const std::string_view tail = Trim(code.substr(name.End));
			if (!tail.empty() && tail.front() != '=' && tail.front() != ';' && tail.front() != ','
				&& tail.front() != '[' && tail.front() != '(' && tail.front() != '{')
				return false;
			const std::size_t open = code.find('(');
			if (open != std::string_view::npos && open < name.End)
				return false;
			out.Name.assign(name.Text);
			out.Type.assign(words[typeIndex].Text);
			out.Function = false;
			out.TypeName = false;
			return true;
		}

		inline void ScanDeclarations(std::string_view fileText, FileIndex& out)
		{
			out.Decls.clear();
			out.Scopes.clear();
			out.Names.clear();

			struct LineInfo
			{
				std::string Code;
				int DepthBefore = 0;
				int DepthAfter = 0;
			};
			std::vector<LineInfo> lines;
			{
				bool blockComment = false;
				int depth = 0;
				std::size_t start = 0;
				for (;;)
				{
					const std::size_t newline = fileText.find('\n', start);
					const std::size_t end = newline == std::string_view::npos ? fileText.size() : newline;
					std::string_view raw = fileText.substr(start, end - start);
					if (!raw.empty() && raw.back() == '\r')
						raw.remove_suffix(1);
					LineInfo info;
					info.DepthBefore = depth;
					info.Code = CleanLine(raw, blockComment);
					for (char c : info.Code)
					{
						if (c == '{')
							++depth;
						else if (c == '}')
							--depth;
					}
					info.DepthAfter = depth;
					lines.push_back(std::move(info));
					if (newline == std::string_view::npos)
						break;
					start = newline + 1;
				}
			}

			const auto enclosingScope = [&out](int line) -> const Scope*
			{
				const Scope* best = nullptr;
				for (const Scope& scope : out.Scopes)
					if (line >= scope.Start && line <= scope.End
						&& (best == nullptr || scope.Start > best->Start))
						best = &scope;
				return best;
			};

			struct TypeDecl
			{
				std::string Name;
				int Line = 0;
			};
			std::vector<TypeDecl> fileTypes;
			for (std::size_t index = 0; index < lines.size(); ++index)
			{
				const std::string_view code = Trim(lines[index].Code);
				if (code.empty())
					continue;
				std::size_t introLength = 0;
				for (const char* keyword : { "enum", "struct", "interface", "class" })
				{
					if (MatchesWord(code, keyword))
					{
						introLength = std::string_view(keyword).size();
						break;
					}
				}
				if (introLength == 0)
					continue;
				std::string_view rest = Trim(code.substr(introLength));
				if (MatchesWord(rest, "class"))   // `enum class Foo`
					rest = Trim(rest.substr(5));
				std::size_t end = 0;
				while (end < rest.size() && IsIdentChar(rest[end]))
					++end;
				if (end > 0 && IsIdentStart(rest[0]))
					fileTypes.push_back(TypeDecl { std::string(rest.substr(0, end)),
						static_cast<int>(index) });
			}
			std::vector<std::string> typeNames;
			for (const TypeDecl& type : fileTypes)
				typeNames.push_back(type.Name);

			std::vector<Signature> signatures(lines.size());
			std::vector<int> scopeOfSignature(lines.size(), -1);
			for (std::size_t index = 0; index < lines.size(); ++index)
			{
				bool nextBrace = false;
				for (std::size_t probe = index + 1; probe < lines.size(); ++probe)
				{
					const std::string_view code = Trim(lines[probe].Code);
					if (code.empty())
						continue;
					nextBrace = code.front() == '{';
					break;
				}
				Signature signature;
				if (!ParseSignature(lines[index].Code, typeNames, nextBrace, signature))
					continue;

				signatures[index] = signature;
				Decl decl;
				decl.Name = signature.Name;
				decl.Type = signature.ReturnType;
				decl.Function = true;
				decl.Line = static_cast<int>(index);
				decl.Origin = lines[index].DepthBefore > 0 ? Origin::Member : Origin::FileScope;
				if (signature.HasBody)
				{
					std::size_t body = index;
					if (!signature.BraceOnLine)
						for (std::size_t probe = index + 1; probe < lines.size(); ++probe)
							if (!Trim(lines[probe].Code).empty())
							{
								body = probe;
								break;
							}
					Scope scope;
					scope.Start = static_cast<int>(body);
					scope.End = static_cast<int>(lines.size()) - 1;
					for (std::size_t probe = body; probe < lines.size(); ++probe)
						if (lines[probe].DepthAfter <= lines[body].DepthBefore)
						{
							scope.End = static_cast<int>(probe);
							break;
						}
					scopeOfSignature[index] = static_cast<int>(out.Scopes.size());
					out.Scopes.push_back(scope);
					decl.ScopeStart = scope.Start;
					decl.ScopeEnd = scope.End;
				}
				out.Decls.push_back(std::move(decl));
			}

			for (const TypeDecl& type : fileTypes)
			{
				Decl decl;
				decl.Name = type.Name;
				decl.TypeName = true;
				decl.Line = type.Line;
				decl.Origin = lines[static_cast<std::size_t>(type.Line)].DepthBefore > 0
					? Origin::Member : Origin::FileScope;
				out.Decls.push_back(std::move(decl));
			}

			for (std::size_t index = 0; index < lines.size(); ++index)
			{
				const LineInfo& line = lines[index];
				const int lineNumber = static_cast<int>(index);
				if (!signatures[index].Name.empty())
				{
					const Signature& signature = signatures[index];
					const int scopeIndex = scopeOfSignature[index];
					if (scopeIndex < 0)
						continue;
					const Scope& scope = out.Scopes[static_cast<std::size_t>(scopeIndex)];
					for (const Param& param : signature.Params)
					{
						Decl decl;
						decl.Name = param.Name;
						decl.Type = param.Type;
						decl.Origin = Origin::Parameter;
						decl.Line = lineNumber;
						decl.ScopeStart = scope.Start;
						decl.ScopeEnd = scope.End;
						out.Decls.push_back(std::move(decl));
					}
					continue;
				}
				const std::string_view code = Trim(line.Code);
				if (code.empty() || StartsWithTypeIntro(code))
					continue;
				Decl decl;
				if (!ParseStatementDecl(code, typeNames, decl))
					continue;
				decl.Line = lineNumber;
				if (const Scope* scope = enclosingScope(lineNumber))
				{
					decl.Origin = Origin::Local;
					decl.ScopeStart = scope->Start;
					decl.ScopeEnd = scope->End;
				}
				else
				{
					decl.Origin = line.DepthBefore > 0 ? Origin::Member : Origin::FileScope;
				}
				out.Decls.push_back(std::move(decl));
			}

			for (const Decl& decl : out.Decls)
			{
				bool seen = false;
				for (const std::string& name : out.Names)
					if (name == decl.Name)
					{
						seen = true;
						break;
					}
				if (!seen)
					out.Names.push_back(decl.Name);
			}
		}
	}

	class SlangCompletionIndex
	{
	public:
		void Clear()
		{
			m_FileParams.clear();
			m_DeclaredNames.clear();
			m_Index.Decls.clear();
			m_Index.Scopes.clear();
			m_Index.Names.clear();
		}

		void SetFileSource(std::string_view fileText)
		{
			SlangAnnotations::ScanParamDecls(fileText, m_FileParams);
			SlangAnnotations::CollectDeclaredNames(fileText, m_DeclaredNames);
			SlangSemantics::ScanDeclarations(fileText, m_Index);
			for (const std::string& name : m_Index.Names)
			{
				bool seen = false;
				for (const std::string& known : m_DeclaredNames)
					if (known == name)
					{
						seen = true;
						break;
					}
				if (!seen)
					m_DeclaredNames.push_back(name);
			}
		}

		const std::vector<std::string>& DeclaredNames() const { return m_DeclaredNames; }

		std::size_t DeclarationCount() const { return m_Index.Decls.size(); }

		const SlangSemantics::FileIndex& Declarations() const { return m_Index; }

		std::size_t SymbolCount() const
		{
			return SlangSymbols::Count() + MaterialInputCount() + SurfaceCount() + m_FileParams.size()
				+ m_Index.Decls.size();
		}

		void Query(std::string_view linePrefix, std::size_t maxItems,
			std::vector<LuauCompletionItem>& out) const
		{
			QueryAt(linePrefix, -1, maxItems, out);
		}

		void QueryAt(std::string_view linePrefix, int caretLine, std::size_t maxItems,
			std::vector<LuauCompletionItem>& out) const
		{
			std::vector<LuauCompletionItem> candidates;
			std::string parsedPrefix;
			std::string_view prefix;
			if (SlangAnnotations::IsAnnotationLine(linePrefix))
			{
				prefix = TrailingIdentifier(linePrefix);
				AppendSymbols(candidates, /*annotationContext=*/true);
			}
			else
			{
				std::string receiver;
				char separator = '\0';
				LuauCompletionIndex::ParseContext(linePrefix, receiver, separator, parsedPrefix);
				prefix = parsedPrefix;
				if (separator == '.' && !receiver.empty())
					CollectMembers(candidates, receiver);
				else
					CollectGlobals(candidates, caretLine);
			}
			Filter(candidates, prefix);
			Finish(candidates, maxItems);
			out.swap(candidates);
		}

		bool Describe(std::string_view linePrefix, std::string_view word,
			LuauCompletionItem& out) const
		{
			if (word.empty())
				return false;
			if (SlangAnnotations::IsAnnotationLine(linePrefix))
			{
				if (DescribeSymbol(word, /*annotationContext=*/true, out))
					return true;
				return DescribeSymbol(word, /*annotationContext=*/false, out);
			}
			std::string receiver;
			char separator = '\0';
			std::string prefix;
			std::string joined(linePrefix);
			joined.append(word);
			LuauCompletionIndex::ParseContext(joined, receiver, separator, prefix);
			if (separator == '.' && !receiver.empty())
			{
				std::vector<LuauCompletionItem> members;
				CollectMembers(members, receiver);
				return DescribeItems(members, word, out);
			}
			if (DescribeDecl(word, out))
				return true;
			if (DescribeFileParam(word, out))
				return true;
			return DescribeSymbol(word, /*annotationContext=*/false, out);
		}

	private:
		using Symbol = SlangSymbols::Symbol;

		static int KindRank(LuauCompletionItem::KindType kind)
		{
			switch (kind)
			{
				case LuauCompletionItem::KindType::Field: return 0;
				case LuauCompletionItem::KindType::Method: return 1;
				case LuauCompletionItem::KindType::Global: return 2;
				case LuauCompletionItem::KindType::Keyword: return 3;
				default: return 4;
			}
		}

		static void Filter(std::vector<LuauCompletionItem>& items, std::string_view prefix)
		{
			if (prefix.empty())
				return;
			std::vector<LuauCompletionItem> starts;
			for (const LuauCompletionItem& item : items)
				if (SlangText::StartsWithIgnoreCase(item.Name, prefix))
					starts.push_back(item);
			if (!starts.empty())
			{
				items.swap(starts);
				return;
			}
			std::vector<LuauCompletionItem> contains;
			for (const LuauCompletionItem& item : items)
				if (SlangText::ContainsIgnoreCase(item.Name, prefix))
					contains.push_back(item);
			items.swap(contains);
		}

		static void Finish(std::vector<LuauCompletionItem>& items, std::size_t maxItems)
		{
			std::sort(items.begin(), items.end(), [](const LuauCompletionItem& a, const LuauCompletionItem& b)
			{
				const int rankA = KindRank(a.Kind);
				const int rankB = KindRank(b.Kind);
				if (rankA != rankB)
					return rankA < rankB;
				return SlangText::NameLess(a.Name, b.Name);
			});
			if (maxItems > 0 && items.size() > maxItems)
				items.resize(maxItems);
		}

		static std::string_view TrailingIdentifier(std::string_view linePrefix)
		{
			std::size_t end = linePrefix.size();
			while (end > 0 && (linePrefix[end - 1] == ' ' || linePrefix[end - 1] == '\t'))
				--end;
			std::size_t start = end;
			while (start > 0)
			{
				const char c = linePrefix[start - 1];
				const bool ident = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')
					|| (c >= '0' && c <= '9') || c == '_';
				if (!ident)
					break;
				--start;
			}
			return linePrefix.substr(start, end - start);
		}

		static LuauCompletionItem MakeSymbolItem(const Symbol& symbol)
		{
			LuauCompletionItem item;
			item.Name.assign(symbol.Insert.empty() ? symbol.Name : symbol.Insert);
			item.Type.assign(symbol.Category);
			item.Doc.assign(symbol.Doc);
			item.Kind = KindFor(symbol.Kind);
			return item;
		}

		static LuauCompletionItem::KindType KindFor(SlangSymbols::Class kind)
		{
			switch (kind)
			{
				case SlangSymbols::Class::Keyword:
				case SlangSymbols::Class::Type:
				case SlangSymbols::Class::EngineType:
				case SlangSymbols::Class::AnnotationType:
					return LuauCompletionItem::KindType::Keyword;
				case SlangSymbols::Class::AnnotationKey:
				case SlangSymbols::Class::AnnotationSyntax:
					return LuauCompletionItem::KindType::Field;
				default: // Intrinsic / EngineFunction / AnnotationAttr
					return LuauCompletionItem::KindType::Method;
			}
		}

		static bool SymbolInContext(const Symbol& symbol, bool annotationContext)
		{
			if (symbol.Where == SlangSymbols::Context::Both)
				return true;
			return annotationContext ? symbol.Where == SlangSymbols::Context::Annotation
				: symbol.Where == SlangSymbols::Context::Code;
		}

		static void AppendSymbols(std::vector<LuauCompletionItem>& out, bool annotationContext,
			bool skipExisting = false)
		{
			for (std::size_t i = 0; i < SlangSymbols::Count(); ++i)
			{
				const Symbol& symbol = SlangSymbols::kSymbols[i];
				if (!SymbolInContext(symbol, annotationContext))
					continue;
				if (skipExisting)
				{
					bool seen = false;
					for (const LuauCompletionItem& existing : out)
						if (existing.Name == symbol.Name)
						{
							seen = true;
							break;
						}
					if (seen)
						continue;
				}
				out.push_back(MakeSymbolItem(symbol));
			}
		}

		static bool DescribeSymbol(std::string_view word, bool annotationContext, LuauCompletionItem& out)
		{
			const Symbol* symbol = SlangSymbols::Find(word);
			if (symbol == nullptr || !SymbolInContext(*symbol, annotationContext))
				return false;
			out = MakeSymbolItem(*symbol);
			return true;
		}

		static bool DescribeItems(const std::vector<LuauCompletionItem>& items, std::string_view word,
			LuauCompletionItem& out)
		{
			for (const LuauCompletionItem& item : items)
			{
				if (item.Name != word)
					continue;
				out = item;
				return true;
			}
			return false;
		}

		bool DescribeFileParam(std::string_view word, LuauCompletionItem& out) const
		{
			for (const SlangAnnotations::ParamDecl& param : m_FileParams)
			{
				if (param.Name != word)
					continue;
				out = MakeFileParamItem(param);
				return true;
			}
			return false;
		}

		static LuauCompletionItem MakeFileParamItem(const SlangAnnotations::ParamDecl& param)
		{
			LuauCompletionItem item;
			item.Name = param.Name;
			item.Type = param.Type;
			item.Doc = "declared in this file: //! param " + param.Type + " " + param.Name
				+ (param.Default.empty() ? std::string() : " = " + param.Default);
			item.Kind = LuauCompletionItem::KindType::Global;
			return item;
		}


		void CollectMembers(std::vector<LuauCompletionItem>& out, std::string_view receiver) const
		{
			if (receiver == "input")
				AppendContractFields(out, MaterialSurfaceContract::MaterialInputFields,
					MaterialInputCount(), false);
			else if (receiver == "surface")
				AppendContractFields(out, MaterialSurfaceContract::SurfaceFields,
					SurfaceCount(), true);
		}

		void CollectGlobals(std::vector<LuauCompletionItem>& out, int caretLine) const
		{
			CollectIndexed(out, caretLine);
			for (const SlangAnnotations::ParamDecl& param : m_FileParams)
				PushUnique(out, MakeFileParamItem(param));
			AppendSymbols(out, /*annotationContext=*/false, /*skipExisting=*/true);
		}

		void CollectIndexed(std::vector<LuauCompletionItem>& out, int caretLine) const
		{
			const int scope = CaretScope(caretLine);
			for (const SlangSemantics::Decl& decl : m_Index.Decls)
			{
				if (decl.Origin == SlangSemantics::Origin::Member)
					continue;
				if (decl.Origin != SlangSemantics::Origin::FileScope)
				{
					if (scope < 0 || decl.ScopeStart != scope)
						continue;
					if (decl.Line > caretLine)
						continue;
				}
				PushUnique(out, MakeDeclItem(decl));
			}
		}

		int CaretScope(int caretLine) const
		{
			if (caretLine < 0)
				return -1;
			int best = -1;
			for (const SlangSemantics::Scope& scope : m_Index.Scopes)
				if (caretLine >= scope.Start && caretLine <= scope.End && scope.Start > best)
					best = scope.Start;
			return best;
		}

		static void PushUnique(std::vector<LuauCompletionItem>& out, LuauCompletionItem item)
		{
			for (const LuauCompletionItem& existing : out)
				if (existing.Name == item.Name)
					return;
			out.push_back(std::move(item));
		}

		bool DescribeDecl(std::string_view word, LuauCompletionItem& out) const
		{
			for (const SlangSemantics::Decl& decl : m_Index.Decls)
			{
				if (decl.Name != word)
					continue;
				out = MakeDeclItem(decl);
				return true;
			}
			return false;
		}

		static LuauCompletionItem MakeDeclItem(const SlangSemantics::Decl& decl)
		{
			LuauCompletionItem item;
			item.Name = decl.Name;
			item.Type = decl.TypeName ? std::string("type") : decl.Type;
			if (item.Type.empty())
				item.Type = "unknown";
			item.Doc = DescribeDeclText(decl);
			item.Kind = decl.Origin == SlangSemantics::Origin::FileScope
				? LuauCompletionItem::KindType::Global : LuauCompletionItem::KindType::Field;
			return item;
		}

		static std::string DescribeDeclText(const SlangSemantics::Decl& decl)
		{
			const std::string line = std::to_string(decl.Line + 1);
			if (decl.TypeName)
				return (decl.Origin == SlangSemantics::Origin::Member ? std::string("member type")
					: std::string("file-scope type")) + " (declared on line " + line + ")";
			if (decl.Function)
				return (decl.Origin == SlangSemantics::Origin::Member ? std::string("member function")
					: std::string("file-scope function")) + " returning " + decl.Type
					+ " (declared on line " + line + ")";
			switch (decl.Origin)
			{
				case SlangSemantics::Origin::Parameter:
					return "parameter " + decl.Type + " (declared on line " + line + ")";
				case SlangSemantics::Origin::Local:
					return "local " + decl.Type + " (declared on line " + line + ")";
				case SlangSemantics::Origin::Member:
					return "member " + decl.Type + " (declared on line " + line + ")";
				case SlangSemantics::Origin::FileScope:
				default:
					return "file-scope " + decl.Type + " (declared on line " + line + ")";
			}
		}

		void AppendContractFields(std::vector<LuauCompletionItem>& out,
			const MaterialSurfaceContract::FieldInfo* fields, std::size_t count, bool withDefault) const
		{
			for (std::size_t i = 0; i < count; ++i)
			{
				const MaterialSurfaceContract::FieldInfo& field = fields[i];
				LuauCompletionItem item;
				item.Name = field.Name;
				item.Type = field.HlslType;
				item.Doc = field.Semantic;
				if (withDefault && field.DefaultExpression != nullptr && field.DefaultExpression[0] != '\0')
					item.Doc += std::string(" — default ") + field.DefaultExpression;
				else if (!withDefault)
					item.Doc += " (MaterialInputs)";
				item.Kind = LuauCompletionItem::KindType::Field;
				out.push_back(std::move(item));
			}
		}

		static constexpr std::size_t MaterialInputCount()
		{
			return sizeof(MaterialSurfaceContract::MaterialInputFields)
				/ sizeof(MaterialSurfaceContract::MaterialInputFields[0]);
		}
		static constexpr std::size_t SurfaceCount()
		{
			return sizeof(MaterialSurfaceContract::SurfaceFields)
				/ sizeof(MaterialSurfaceContract::SurfaceFields[0]);
		}

		std::vector<SlangAnnotations::ParamDecl> m_FileParams;
		std::vector<std::string> m_DeclaredNames;
		SlangSemantics::FileIndex m_Index;
	};
}
