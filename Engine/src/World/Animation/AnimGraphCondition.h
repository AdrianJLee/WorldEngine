#pragma once


#include "World/Core/Export.h"

#include <functional>
#include <string>
#include <string_view>
#include <unordered_map>

namespace World
{
	namespace AnimGraphCondition
	{
		using ParameterMap = std::unordered_map<std::string, float>;
		using Predicate = std::function<bool(const ParameterMap&)>;

		WLD_API Predicate Parse(std::string_view expression, std::string* error = nullptr);
	}
}
