#pragma once

#include "World/Core/Export.h"

#include <glm/vec3.hpp>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

struct lua_State;

namespace World
{
	class ScriptRef;
	class ScriptTableRef;
	class ScriptFunctionRef;

	namespace LuauDetail
	{
		class LuauVmState;
		struct ScriptRefPayload;
	}

	enum class ScriptValueType : std::uint8_t
	{
		Nil = 0,
		Boolean,
		Number,
		String,
		Vector,
		Table,
		Function,
		Userdata,
		Other,
	};

	WLD_API const char* ScriptValueTypeName(ScriptValueType type);

	//
	class WLD_API ScriptValue
	{
	public:
		ScriptValue();
		~ScriptValue();
		ScriptValue(const ScriptValue& other);
		ScriptValue(ScriptValue&& other) noexcept;
		ScriptValue& operator=(const ScriptValue& other);
		ScriptValue& operator=(ScriptValue&& other) noexcept;

		static ScriptValue Nil();
		static ScriptValue Boolean(bool value);
		static ScriptValue Number(double value);
		static ScriptValue String(std::string value);
		static ScriptValue String(const char* value);
		static ScriptValue Vector(const glm::vec3& value);

		static ScriptValue FromStack(lua_State* state, int index);

		ScriptValueType Type() const { return m_Type; }
		const char* TypeName() const { return ScriptValueTypeName(m_Type); }
		bool IsNil() const { return m_Type == ScriptValueType::Nil; }
		bool IsBoolean() const { return m_Type == ScriptValueType::Boolean; }
		bool IsNumber() const { return m_Type == ScriptValueType::Number; }
		bool IsString() const { return m_Type == ScriptValueType::String; }
		bool IsVector() const { return m_Type == ScriptValueType::Vector; }
		bool IsTable() const { return m_Type == ScriptValueType::Table; }
		bool IsFunction() const { return m_Type == ScriptValueType::Function; }
		bool IsUserdata() const { return m_Type == ScriptValueType::Userdata; }

		bool AsBool(bool* out) const;
		bool AsNumber(double* out) const;
		bool AsString(std::string* out) const;
		bool AsVector(glm::vec3* out) const;
		const glm::vec3* VectorPtr() const;
		bool AsTable(ScriptTableRef* out) const;
		bool AsFunction(ScriptFunctionRef* out) const;

		void* AsUserdata() const;
		int UserdataTag() const;

		const std::shared_ptr<const LuauDetail::ScriptRefPayload>& Payload() const { return m_Payload; }
		static ScriptValue FromPayload(std::shared_ptr<const LuauDetail::ScriptRefPayload> payload);

	private:
		ScriptValueType m_Type = ScriptValueType::Nil;
		bool m_Bool = false;
		double m_Number = 0.0;
		glm::vec3 m_Vector { 0.0f };
		std::string m_String;
		std::shared_ptr<const LuauDetail::ScriptRefPayload> m_Payload;
	};

	namespace LuauDetail
	{
		struct ScriptRefPayload
		{
			std::shared_ptr<LuauVmState> Vm;
			int Ref = -1;                       // LUA_NOREF
			ScriptValueType Type = ScriptValueType::Other;

			ScriptRefPayload() = default;
			ScriptRefPayload(std::shared_ptr<LuauVmState> vm, int ref, ScriptValueType type);
			~ScriptRefPayload();
			ScriptRefPayload(const ScriptRefPayload&) = delete;
			ScriptRefPayload& operator=(const ScriptRefPayload&) = delete;
		};

		std::shared_ptr<const ScriptRefPayload> MakeRefFromStack(lua_State* state, int index, ScriptValueType* type);

		bool PushValueToStack(lua_State* state, const ScriptValue& value, std::string* error);

		bool ProtectedCall(lua_State* state, int nargs, int nresults, std::string* error);

		bool IsPayloadLive(const std::shared_ptr<const ScriptRefPayload>& payload);
	}
}
