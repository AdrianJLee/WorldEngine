#pragma once

#include "World/Core/Export.h"
#include "World/Script/Vm/ScriptBindingContext.h"

#include <cstddef>
#include <cstdint>
#include <string>

namespace World
{
	class ScriptTableRef;

	//

	enum class ScriptServiceArgType : uint32_t
	{
		None = 0,
		Boolean = 1u << 0,
		Number = 1u << 1,
		String = 1u << 2,
		Table = 1u << 3,
		Function = 1u << 4,
	};

	inline constexpr ScriptServiceArgType operator|(ScriptServiceArgType left, ScriptServiceArgType right)
	{
		return static_cast<ScriptServiceArgType>(static_cast<uint32_t>(left) | static_cast<uint32_t>(right));
	}

	struct ScriptServiceParam
	{
		const char* Name = nullptr;
		const char* LuaType = nullptr;
		ScriptServiceArgType Accepted = ScriptServiceArgType::None;
		bool Required = false;
		const char* Description = nullptr;
	};

	struct ScriptServiceMethod
	{
		const char* Name = nullptr;
		ScriptNativeFunction Function;
		const ScriptServiceParam* Params = nullptr;
		std::size_t ParamCount = 0;
		std::size_t ExpectedArgs = 0;
		const char* ReturnType = nullptr;
		const char* Description = nullptr;
	};

	struct ScriptServiceBinding
	{
		const char* Name = nullptr;
		const char* Description = nullptr;
		const ScriptServiceMethod* Methods = nullptr;
		std::size_t MethodCount = 0;
	};

	WLD_API bool RegisterGameplayServiceBindings(ScriptBindingContext& bindings, std::string* error = nullptr);

	WLD_API const ScriptServiceBinding* GameplayServiceBindings(std::size_t* count);
}
