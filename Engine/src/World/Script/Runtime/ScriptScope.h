#pragma once

#include "World/Core/Export.h"
#include "World/Script/Vm/ScriptRef.h"
#include "World/Script/Vm/ScriptValue.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace World
{
	class Scene;

	using ScriptScopeId = std::uint32_t;
	inline constexpr ScriptScopeId kInvalidScriptScope = 0;
	using ScriptHandleUnregisterFn = void (*)(std::uint64_t handle);

	class WLD_API ScriptScopeManager
	{
	public:
		class WLD_API LoadingScopeGuard
		{
		public:
			LoadingScopeGuard(ScriptScopeId scopeId, std::string logicalPath);
			~LoadingScopeGuard();
			LoadingScopeGuard(const LoadingScopeGuard&) = delete;
			LoadingScopeGuard& operator=(const LoadingScopeGuard&) = delete;
		private:
			ScriptScopeId m_PrevScope = kInvalidScriptScope;
			std::string m_PrevPath;
			bool m_PrevTopLevel = false;
		};

		class WLD_API CallbackScopeGuard
		{
		public:
			CallbackScopeGuard(ScriptScopeId scopeId, std::string logicalPath);
			~CallbackScopeGuard();
			CallbackScopeGuard(const CallbackScopeGuard&) = delete;
			CallbackScopeGuard& operator=(const CallbackScopeGuard&) = delete;
		private:
			ScriptScopeId m_PrevScope = kInvalidScriptScope;
			std::string m_PrevPath;
			bool m_PrevTopLevel = false;
			bool m_Engaged = false;
		};

		static ScriptScopeId CurrentLoadingScope();
		static const std::string& CurrentLoadingPath();
		static bool IsTopLevelLoading();
		static bool IsScopeAlive(ScriptScopeId scopeId);

		static ScriptScopeId PrepareScopeForReload(Scene* scene, const std::string& logicalPath, bool isLevelScript);
		static ScriptScopeId FindScopeByPath(const std::string& logicalPath);
		static ScriptTableRef ScopeEnvironment(ScriptScopeId scopeId);

		static void DisposeScope(Scene* scene, ScriptScopeId scopeId);
		static void DisposeScopeByPath(Scene* scene, const std::string& logicalPath);
		static void DisposeLevelScopes(Scene* scene);
		static void DisposeAll(Scene* scene);

		static void NoteFrameSystem(const std::string& systemName);
		static void NoteStartupSystem(const std::string& systemName);
		static void NoteTeardownSystem(const std::string& systemName);
		static void NoteUiDraw(const ScriptFunctionRef& fn);
		static bool NoteUiAction(const std::string& action, const ScriptFunctionRef& handler, std::string& error);
		static ScriptScopeId FindUiAction(const std::string& action, ScriptFunctionRef& handler, std::string& path);
		static void ClearUiDraws(const std::string& logicalPath);
		static std::vector<std::pair<std::string, ScriptFunctionRef>> CollectUiDraws();

		static void NoteComponentObserver(std::uint64_t observerId);
		static void NoteChangeObserver(std::uint64_t observerId);
		static void NoteExternalSubscription(std::uint64_t handle, ScriptHandleUnregisterFn unregisterFn);

		static std::vector<std::string> StartupSystemsOf(ScriptScopeId scopeId);
		static std::size_t TotalSystemCountOf(ScriptScopeId scopeId);
		static std::vector<std::string> LoadedSystemScriptPaths();
		static std::string ActiveLevelScriptPath();

		static void NoteLibDependency(const std::string& libLogicalPath, const std::string& dependentLogicalPath);
		static void ClearDependentsForPath(const std::string& dependentLogicalPath);
		static std::vector<std::string> DependentsOfLib(const std::string& libLogicalPath);

		static ScriptValue GetOrInitHotState(const std::string& key, const ScriptValue& defaultTable);
		static void ClearHotStates();
	};
}
