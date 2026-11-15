#pragma once

#include "World/Core/Export.h"
#include "World/Script/Vm/ScriptValue.h"

#include <cstddef>
#include <memory>
#include <string>
#include <vector>

namespace World
{
	class WLD_API ScriptRef
	{
	public:
		ScriptRef() = default;
		~ScriptRef() = default;
		ScriptRef(const ScriptRef& other) = default;
		ScriptRef& operator=(const ScriptRef& other) = default;
		ScriptRef(ScriptRef&& other) noexcept = default;
		ScriptRef& operator=(ScriptRef&& other) noexcept = default;

		bool IsValid() const;
		void Release();
		ScriptValueType Type() const;
		lua_State* State() const;
		int RefId() const;
		bool Push(lua_State* target = nullptr) const;
		ScriptValue ToValue() const;

		const std::shared_ptr<const LuauDetail::ScriptRefPayload>& Payload() const { return m_Payload; }

	protected:
		explicit ScriptRef(std::shared_ptr<const LuauDetail::ScriptRefPayload> payload);

	private:
		std::shared_ptr<const LuauDetail::ScriptRefPayload> m_Payload;
	};

	class WLD_API ScriptTableRef : public ScriptRef
	{
	public:
		ScriptTableRef() = default;
		ScriptTableRef(const ScriptRef& reference);
		explicit ScriptTableRef(std::shared_ptr<const LuauDetail::ScriptRefPayload> payload);

		ScriptValue GetField(const char* name) const;
		bool SetField(const char* name, const ScriptValue& value) const;
		bool HasField(const char* name) const;

		std::size_t Length() const;
		std::vector<ScriptValue> GetArray() const;
		bool SetArrayElement(std::size_t index, const ScriptValue& value) const;

		bool SetIndexFallback(const ScriptTableRef& fallback) const;
		ScriptValue GetMetaField(const char* name) const;
		bool SetMetaField(const char* name, const ScriptValue& value) const;
	};

	class WLD_API ScriptFunctionRef : public ScriptRef
	{
	public:
		ScriptFunctionRef() = default;
		ScriptFunctionRef(const ScriptRef& reference);
		explicit ScriptFunctionRef(std::shared_ptr<const LuauDetail::ScriptRefPayload> payload);

		bool Call(const ScriptValue* args, std::size_t argCount, ScriptValue* result, std::string* error = nullptr) const;
		bool Call(const std::vector<ScriptValue>& args, ScriptValue* result, std::string* error = nullptr) const;
		bool CallMulti(const ScriptValue* args, std::size_t argCount, std::vector<ScriptValue>* results, std::string* error = nullptr) const;
	};
}
