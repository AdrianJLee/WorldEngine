#pragma once

#include "World/Core/Export.h"
#include "World/Script/Vm/ScriptValue.h"

#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace World
{
	class LuauVm;
	class ScriptRef;
	class ScriptTableRef;

	using ScriptNativeFunction = std::function<ScriptValue(const ScriptValue* args, std::size_t argCount)>;
	using ScriptRawFunction = int (*)(lua_State* state);
	using ScriptConstructorFunction = std::function<void(void* data, const ScriptValue* args, std::size_t argCount)>;
	using ScriptDestructorFunction = std::function<void(void* data)>;

	struct ScriptMethodBinding
	{
		const char* Name = nullptr;
		ScriptNativeFunction Function;
		ScriptRawFunction RawFunction = nullptr;
	};

	struct ScriptMetaMethodBinding
	{
		const char* Name = nullptr;
		ScriptNativeFunction Function;
		ScriptRawFunction RawFunction = nullptr;
	};

	struct ScriptUserTypeDesc
	{
		const char* Name = nullptr;
		std::size_t UserdataSize = 0; // sizeof(T)
		ScriptConstructorFunction Constructor;
		const ScriptMethodBinding* Methods = nullptr;
		std::size_t MethodCount = 0;
		const ScriptMetaMethodBinding* MetaMethods = nullptr;
		std::size_t MetaMethodCount = 0;
		ScriptDestructorFunction Destructor;
	};

	class WLD_API ScriptBindingContext
	{
	public:
		explicit ScriptBindingContext(LuauVm& vm);
		~ScriptBindingContext();
		ScriptBindingContext(const ScriptBindingContext&) = delete;
		ScriptBindingContext& operator=(const ScriptBindingContext&) = delete;

		LuauVm* Vm() const;
		bool IsValid() const;

		bool RegisterUserType(const ScriptUserTypeDesc& desc, std::string* error = nullptr);

		bool IsUserTypeRegistered(const char* typeName) const;
		std::size_t UserTypeSize(const char* typeName) const;
		std::vector<std::string> RegisteredUserTypes() const;
		ScriptTableRef MethodsTable(const char* typeName) const;

		ScriptValue NewUserdata(const char* typeName) const;
		bool IsUserdataOfType(const char* typeName, const ScriptValue& value) const;
		void* UserdataPointer(const char* typeName, const ScriptValue& value) const;

		int UserTypeTag(const char* typeName) const;
		void* UserdataPointerOnStack(lua_State* state, int stackIndex, const char* typeName) const;
		void* PushNewUserdata(lua_State* state, const char* typeName) const;

		ScriptValue CreateFunction(const char* debugName, ScriptNativeFunction function) const;
		ScriptValue CreateRawFunction(const char* debugName, ScriptRawFunction function) const;
		ScriptValue NewOpaqueUserdata(const void* data, std::size_t size) const;

		template <typename T>
		bool Unwrap(const char* typeName, const ScriptValue& value, T** out) const
		{
			void* pointer = UserdataPointer(typeName, value);
			if (out)
				*out = static_cast<T*>(pointer);
			return pointer != nullptr;
		}

		template <typename T>
		bool UnwrapOnStack(lua_State* state, int stackIndex, const char* typeName, T** out) const
		{
			void* pointer = UserdataPointerOnStack(state, stackIndex, typeName);
			if (out)
				*out = static_cast<T*>(pointer);
			return pointer != nullptr;
		}

	private:
		struct Impl;
		std::unique_ptr<Impl> m_Impl;
	};
}
