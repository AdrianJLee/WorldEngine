#pragma once

#include "World/UI/UiDocument.h"

namespace World::UI
{
	// A layout module ends in 'return { ... }'. Only literal data in that table is
	// inspected. No script, including top-level code, is run by the document reader.
	class WLD_API UiLuauDocument
	{
	public:
		static bool Parse(std::string_view source, UiDocument& out, std::string* error = nullptr);
		static bool Rewrite(std::string_view source, const UiDocument& document,
			std::string& out, std::string* error = nullptr);
		static std::string Serialize(const UiDocument& document);
		static size_t NodeOffset(std::string_view source, std::string_view key);
	};
}
