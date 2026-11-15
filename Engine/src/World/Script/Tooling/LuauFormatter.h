#pragma once

#include "World/Core/Export.h"

#include <string>
#include <string_view>

namespace World
{
	WLD_API std::string FormatLuauSource(std::string_view source, int indentSize = 4);
}
