#pragma once

#include "World/Core/Export.h"

#include <string>
#include <string_view>

namespace World
{
	struct LuauSyntaxError
	{
		int Line = 0;
		std::string Message;
	};

	WLD_API bool CheckLuauSyntax(std::string_view source, const char* chunkName,
		LuauSyntaxError* error);
}
