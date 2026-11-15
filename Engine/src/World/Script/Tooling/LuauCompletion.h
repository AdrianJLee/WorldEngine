#pragma once

//
//

#include "World/Core/Export.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace World
{
	struct LuauCompletionItem
	{
		std::string Name;
		std::string Type;
		std::string Doc;
		std::vector<std::string> Params;
		std::vector<std::string> ParamTypes;

		enum class Kind : uint8_t
		{
			Field,
			Method,    // function X:Y / function X.Y
			Global,
			Keyword,
			Class,
		};
		using KindType = Kind;
		Kind Kind = {};
	};

	class WLD_API LuauCompletionIndex
	{
	public:
		void Clear();

		bool LoadStub(std::string_view text, std::string* error);

		bool LoadStubFile(const std::string& path, std::string* error);

		void SetFileSource(std::string_view fileText);

		std::size_t SymbolCount() const;

		void CollectFileSymbols(std::vector<std::string>& outLocals,
			std::vector<std::string>& outFields) const;

		void Query(std::string_view linePrefix, std::size_t maxItems,
			std::vector<LuauCompletionItem>& out) const;

		bool Describe(std::string_view linePrefix, std::string_view word, LuauCompletionItem& out) const;

		static void ParseContext(std::string_view linePrefix, std::string& receiver,
			char& separator, std::string& prefix);

	private:
		struct ClassInfo
		{
			std::string Name;
			std::string Base;
			std::vector<LuauCompletionItem> Members;
		};

		void ParseStubText(std::string_view text);
		void ParseFileText(std::string_view text);
		const ClassInfo* ResolveClass(std::string_view name) const;
		const ClassInfo* FindClassExact(std::string_view name) const;
		const LuauCompletionItem* FindMember(const ClassInfo* info, std::string_view name) const;
		void CollectClassMembers(const ClassInfo* info,
			std::vector<const LuauCompletionItem*>& out) const;
		void CollectGlobals(std::vector<const LuauCompletionItem*>& out, bool includeKeywords) const;
		void CollectTypeCandidates(std::string_view prefix, std::vector<LuauCompletionItem>& out) const;

		struct InferredSymbol
		{
			std::string Name;
			std::string Type;
			std::vector<InferredSymbol> Fields;
		};
		void ParseInferredLocals(std::string_view text);
		std::vector<InferredSymbol>::iterator FindInferred(std::string_view name);
		const InferredSymbol* FindInferred(std::string_view name) const;
		static const InferredSymbol* FindInferredField(const InferredSymbol* symbol, std::string_view name);
		const InferredSymbol* FindInferredFieldAnywhere(std::string_view name) const;

		std::vector<LuauCompletionItem> m_Items;
		std::vector<LuauCompletionItem> m_Tags;
		std::vector<ClassInfo> m_StubClasses;
		std::vector<LuauCompletionItem> m_FileItems;
		std::vector<ClassInfo> m_FileClasses;
		std::vector<LuauCompletionItem> m_AnnotationFields;
		std::vector<InferredSymbol> m_Inferred;
		std::unordered_map<std::string, std::size_t> m_ItemByName;
	};
}
