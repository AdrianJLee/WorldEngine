#pragma once

#include "World/Core/Export.h"
#include "World/Script/Runtime/ScriptScope.h"

#include <cstddef>
#include <cstdint>
#include <string>

namespace World
{
	class Entity;
	class Scene;
	class ScriptBindingContext;
	class ScriptValue;
	struct ScriptServiceBinding;

	using ScriptTaskHandle = std::uint64_t;

	class WLD_API ScriptTaskScheduler
	{
	public:
		static bool RegisterBindings(ScriptBindingContext& bindings, std::string* error = nullptr);
		static const ScriptServiceBinding* TaskServiceBindings(std::size_t* count);

		static ScriptTaskHandle SpawnEntityTask(const Entity& owner, const ScriptValue& fn, std::string* error = nullptr);
		static std::size_t CancelEntityTasks(const Entity& owner);
		static std::size_t CancelEntityTasksByUuid(std::uint64_t entityUuid);
		static std::size_t CancelScopeTasks(ScriptScopeId scopeId);
		static bool CancelTask(ScriptTaskHandle handle);

		static void NotifyEvent(const std::string& eventName, const ScriptValue* args, std::size_t argCount);
		static void Tick(Scene& scene, float dt);
		static std::size_t ActiveTaskCount();
		static void Reset();
	};
}