#pragma once

#include "World/Core/Export.h"
#include "World/Scene/Entity.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace World
{
	class ScriptBindingContext;
	struct ScriptServiceBinding;

	//

	enum class ScriptEventValueKind : std::uint8_t
	{
		Number = 0,
		Boolean = 1,
		String = 2,
		Entity = 3,
	};

	struct ScriptEventValue
	{
		ScriptEventValueKind Kind = ScriptEventValueKind::Number;
		double Number = 0.0;
		bool Boolean = false;
		std::string String;
		std::uint32_t EntityHandle = 0;

		static ScriptEventValue MakeNumber(double value);
		static ScriptEventValue MakeBoolean(bool value);
		static ScriptEventValue MakeString(std::string value);
		static ScriptEventValue MakeEntity(std::uint32_t handle);
	};

	WLD_API bool RegisterScriptEventName(const char* name, const char* argSignature,
		std::string* error = nullptr);
	WLD_API bool IsScriptEventNameRegistered(const char* name);
	WLD_API std::size_t GetScriptEventNameCount();
	WLD_API std::uint32_t ScriptEventTypeId(const char* name);

	WLD_API bool SerializeScriptEventPayload(const std::vector<ScriptEventValue>& values,
		std::vector<std::uint8_t>* out, std::string* error = nullptr);
	WLD_API bool DeserializeScriptEventPayload(const std::vector<std::uint8_t>& payload,
		std::vector<ScriptEventValue>* out, std::string* error = nullptr);

	WLD_API bool RegisterEventBindings(ScriptBindingContext& bindings, std::string* error = nullptr);
	WLD_API const ScriptServiceBinding* ScriptEventBindings(std::size_t* count);

	struct ScriptEventOwner
	{
		Scene* ScenePtr = nullptr;
		Entity EntityRef;
		std::uint64_t Component = 0;
		std::uint64_t Generation = 0;
	};

	WLD_API void PushScriptEventOwner(const ScriptEventOwner& owner);
	WLD_API void PopScriptEventOwner();
	WLD_API bool TryGetCurrentScriptEventOwner(ScriptEventOwner* out);

	class ScriptEventOwnerScope
	{
	public:
		explicit ScriptEventOwnerScope(const ScriptEventOwner& owner) { PushScriptEventOwner(owner); }
		~ScriptEventOwnerScope() { PopScriptEventOwner(); }

		ScriptEventOwnerScope(const ScriptEventOwnerScope&) = delete;
		ScriptEventOwnerScope& operator=(const ScriptEventOwnerScope&) = delete;
		ScriptEventOwnerScope(ScriptEventOwnerScope&&) = delete;
		ScriptEventOwnerScope& operator=(ScriptEventOwnerScope&&) = delete;
	};

	WLD_API std::size_t ReleaseScriptEventOwners(const Entity& owner, std::uint64_t generation);
	WLD_API void ResetScriptEventSubscriptions();
}
