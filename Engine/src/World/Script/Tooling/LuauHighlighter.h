#pragma once

//

#include "World/Core/Export.h"
#include "World/WUI/WuiCodeEditor.h"
#include "World/WUI/WuiTextBuffer.h"

#include <cstdint>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace World
{
	struct LuauHighlightState
	{
		int BlockCommentLevel = -1;
		int LongStringLevel = -1;

		bool operator==(const LuauHighlightState& other) const
		{
			return BlockCommentLevel == other.BlockCommentLevel
				&& LongStringLevel == other.LongStringLevel;
		}
		bool operator!=(const LuauHighlightState& other) const { return !(*this == other); }
	};

	class WLD_API LuauHighlighter
	{
	public:
		static void HighlightLine(std::string_view line, LuauHighlightState& state,
			std::vector<Wui::WuiCodeToken>& out, const class LuauEngineTypeSet* engineTypes = nullptr,
			const class LuauFileSymbolSet* fileSymbols = nullptr);
	};

	class WLD_API LuauEngineTypeSet
	{
	public:
		void Set(std::vector<std::string> names);
		void Clear();
		bool Empty() const { return m_Names.empty(); }
		bool Contains(std::string_view name) const;
		uint64_t Hash() const { return m_Hash; }
		const std::vector<std::string>& Names() const { return m_Names; }

	private:
		std::vector<std::string> m_Names;
		uint64_t m_Hash = 0;
	};

	//
	class WLD_API LuauFileSymbolSet
	{
	public:
		void Set(std::vector<std::string> locals, std::vector<std::string> fields);
		void Clear();
		bool Empty() const { return m_Locals.empty() && m_Fields.empty(); }
		bool ContainsLocal(std::string_view name) const;
		bool ContainsField(std::string_view name) const;
		uint64_t Hash() const { return m_Hash; }
		const std::vector<std::string>& Locals() const { return m_Locals; }
		const std::vector<std::string>& Fields() const { return m_Fields; }

	private:
		std::vector<std::string> m_Locals;
		std::vector<std::string> m_Fields;
		uint64_t m_Hash = 0;
	};

	class WLD_API LuauHighlightCache
	{
	public:
		void Update(const Wui::WuiTextBuffer& buffer, const LuauEngineTypeSet* engineTypes = nullptr);
		void SetFileSymbols(std::vector<std::string> locals, std::vector<std::string> fields);
		const LuauFileSymbolSet& FileSymbols() const { return m_FileSymbols; }
		void Clear();

		const std::vector<Wui::WuiCodeToken>& Tokens(int line) const;
		const std::vector<Wui::WuiCodeToken>* Find(std::string_view line) const;
		int LineCount() const { return m_LineCount; }

	private:
		struct Entry
		{
			uint64_t Hash = 0;
			LuauHighlightState Start;
			LuauHighlightState End;
			const char* Text = nullptr;
			size_t TextSize = 0;
			std::vector<Wui::WuiCodeToken> Tokens;
		};

		std::vector<Entry> m_Lines;
		std::unordered_map<const char*, size_t> m_ByPointer;
		uint64_t m_Revision = ~0ull;
		uint64_t m_EngineTypeHash = 0;
		LuauFileSymbolSet m_FileSymbols;
		uint64_t m_FileSymbolHash = 0;
		int m_LineCount = -1;
	};
}
