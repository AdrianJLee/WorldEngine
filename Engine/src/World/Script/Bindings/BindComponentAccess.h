#pragma once

#include "World/Core/Export.h"
#include "World/Schema/Schema.h"
#include "World/Script/Vm/ScriptValue.h"

#include <string>

namespace World
{
	class Entity;
	class ScriptBindingContext;

	struct ScriptFieldMapping
	{
		const char* LuaTypeName = nullptr;
		bool ReadOnly = false;
		bool UuidIdentity = false;
		bool NestedObject = false;
	};

	inline constexpr const char* ComponentProxyLuaTypeName = "ComponentProxy";

	WLD_API ScriptFieldMapping DescribeScriptField(const Schema::FieldSchema& field);

	WLD_API ScriptValue SchemaValueToScript(ScriptBindingContext& bindings,
		const Schema::FieldSchema& field, const Schema::Value& value);

	WLD_API Schema::Value ScriptValueToSchemaValue(ScriptBindingContext& bindings,
		const Schema::FieldSchema& field, const ScriptValue& value);

	WLD_API bool RegisterComponentProxyBinding(ScriptBindingContext& bindings, std::string* error = nullptr);

	WLD_API ScriptValue MakeComponentProxy(ScriptBindingContext& bindings,
		const Entity& entity, const Schema::TypeSchema& type);

	WLD_API bool UpdateComponentProxyEntity(ScriptBindingContext& bindings,
		const ScriptValue& proxyValue, const Entity& newOwner);

	WLD_API void* PushComponentProxy(ScriptBindingContext& bindings, lua_State* state,
		const Entity& entity, const Schema::TypeSchema& type);

	WLD_API void* ComponentProxyHandleOnStack(ScriptBindingContext& bindings,
		lua_State* state, int stackIndex);

	WLD_API void SetComponentProxyEntity(void* proxyHandle, const Entity& newOwner);

	struct ScriptFieldAnnotation
	{
		std::string LuaType;
		std::string Note;
	};

	WLD_API ScriptFieldAnnotation DescribeScriptFieldAnnotation(const Schema::FieldSchema& field);
}
