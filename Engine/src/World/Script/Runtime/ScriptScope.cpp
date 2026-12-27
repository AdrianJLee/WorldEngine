#include "wldpch.h"
#include "World/Script/Runtime/ScriptScope.h"

#include "World/Scene/Scene.h"
#include "World/Script/Runtime/ScriptEngine.h"
#include "World/Script/Runtime/ScriptTaskScheduler.h"
#include "World/Script/Vm/LuauVm.h"

#include <algorithm>
#include <deque>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace World
{
	namespace
	{
		struct ExternalSubscriptionRecord
		{
			std::uint64_t Handle = 0;
			ScriptHandleUnregisterFn Unregister = nullptr;
		};

		struct ScopeRecord
		{
			ScriptScopeId Id = kInvalidScriptScope;
			std::string LogicalPath;
			bool IsLevelScript = false;
			ScriptTableRef Environment;
			std::vector<std::string> FrameSystems;
			std::vector<std::string> StartupSystems;
			std::vector<std::string> TeardownSystems;
			std::vector<ScriptFunctionRef> UiDraws;
			std::unordered_map<std::string, ScriptFunctionRef> UiActions;
			Scene* Owner = nullptr;
			std::vector<std::uint64_t> ComponentObservers;
			std::vector<std::uint64_t> ChangeObservers;
			std::vector<ExternalSubscriptionRecord> ExternalSubscriptions;
		};

		struct ScopeManagerState
		{
			ScriptScopeId NextScopeId = 1;
			ScriptScopeId CurrentScope = kInvalidScriptScope;
			std::string CurrentPath;
			bool IsTopLevel = false;
			std::vector<ScopeRecord> Scopes;
			std::unordered_map<std::string, std::vector<std::string>> LibDependents;
			std::unordered_map<std::string, ScriptValue> HotStates;
		};

		ScopeManagerState& State()
		{
			static ScopeManagerState state;
			return state;
		}

		std::string NormalizeScopePath(const std::string& path)
		{
			if (path.empty())
				return {};
			std::string normalized = path;
			for (char& ch : normalized)
			{
				if (ch == '\\')
					ch = '/';
			}
			while (normalized.size() >= 2 && normalized[0] == '.' && normalized[1] == '/')
				normalized.erase(0, 2);
			while (!normalized.empty() && normalized.front() == '/')
				normalized.erase(0, 1);
			return normalized;
		}

		ScopeRecord* FindScopeById(ScriptScopeId scopeId)
		{
			if (scopeId == kInvalidScriptScope)
				return nullptr;
			for (ScopeRecord& record : State().Scopes)
			{
				if (record.Id == scopeId)
					return &record;
			}
			return nullptr;
		}

		void AppendUniqueString(std::vector<std::string>& items, const std::string& value)
		{
			if (value.empty())
				return;
			if (std::find(items.begin(), items.end(), value) == items.end())
				items.push_back(value);
		}

		ScriptScopeId AllocateScopeId()
		{
			ScopeManagerState& state = State();
			ScriptScopeId id = state.NextScopeId++;
			if (id == kInvalidScriptScope)
				id = state.NextScopeId++;
			return id;
		}
	}

	ScriptScopeManager::LoadingScopeGuard::LoadingScopeGuard(ScriptScopeId scopeId, std::string logicalPath)
		: m_PrevScope(State().CurrentScope)
		, m_PrevPath(std::move(State().CurrentPath))
		, m_PrevTopLevel(State().IsTopLevel)
	{
		State().CurrentScope = scopeId;
		State().CurrentPath = NormalizeScopePath(logicalPath);
		State().IsTopLevel = (scopeId != kInvalidScriptScope);
	}

	ScriptScopeManager::LoadingScopeGuard::~LoadingScopeGuard()
	{
		State().CurrentScope = m_PrevScope;
		State().CurrentPath = std::move(m_PrevPath);
		State().IsTopLevel = m_PrevTopLevel;
	}

	ScriptScopeManager::CallbackScopeGuard::CallbackScopeGuard(ScriptScopeId scopeId, std::string logicalPath)
	{
		if (scopeId == kInvalidScriptScope)
			return;
		ScopeRecord* record = FindScopeById(scopeId);
		if (!record)
			return;

		ScopeManagerState& state = State();
		m_PrevScope = state.CurrentScope;
		m_PrevPath = std::move(state.CurrentPath);
		m_PrevTopLevel = state.IsTopLevel;
		m_Engaged = true;

		state.CurrentScope = scopeId;
		std::string normalized = NormalizeScopePath(logicalPath);
		state.CurrentPath = normalized.empty() ? record->LogicalPath : std::move(normalized);
		state.IsTopLevel = false;
	}

	ScriptScopeManager::CallbackScopeGuard::~CallbackScopeGuard()
	{
		if (!m_Engaged)
			return;
		ScopeManagerState& state = State();
		state.CurrentScope = m_PrevScope;
		state.CurrentPath = std::move(m_PrevPath);
		state.IsTopLevel = m_PrevTopLevel;
	}

	ScriptScopeId ScriptScopeManager::CurrentLoadingScope()
	{
		return State().CurrentScope;
	}

	const std::string& ScriptScopeManager::CurrentLoadingPath()
	{
		return State().CurrentPath;
	}

	bool ScriptScopeManager::IsTopLevelLoading()
	{
		return State().IsTopLevel;
	}

	bool ScriptScopeManager::IsScopeAlive(ScriptScopeId scopeId)
	{
		return FindScopeById(scopeId) != nullptr;
	}

	ScriptScopeId ScriptScopeManager::PrepareScopeForReload(Scene* scene, const std::string& logicalPath, bool isLevelScript)
	{
		const std::string normalized = NormalizeScopePath(logicalPath);
		if (normalized.empty())
			return kInvalidScriptScope;

		const ScriptScopeId existingId = FindScopeByPath(normalized);
		if (existingId != kInvalidScriptScope)
			DisposeScope(scene, existingId);
		ClearDependentsForPath(normalized);

		ScopeRecord record;
		record.Id = AllocateScopeId();
		record.LogicalPath = normalized;
		record.IsLevelScript = isLevelScript;
		record.Owner = scene;
		if (ScriptEngine::IsInitialized())
			record.Environment = ScriptEngine::GetState().CreateEnvironment();

		const ScriptScopeId id = record.Id;
		State().Scopes.push_back(std::move(record));
		return id;
	}

	ScriptScopeId ScriptScopeManager::FindScopeByPath(const std::string& logicalPath)
	{
		const std::string normalized = NormalizeScopePath(logicalPath);
		if (normalized.empty())
			return kInvalidScriptScope;
		for (const ScopeRecord& record : State().Scopes)
		{
			if (record.LogicalPath == normalized)
				return record.Id;
		}
		return kInvalidScriptScope;
	}

	ScriptTableRef ScriptScopeManager::ScopeEnvironment(ScriptScopeId scopeId)
	{
		if (ScopeRecord* record = FindScopeById(scopeId))
			return record->Environment;
		return ScriptTableRef();
	}

	void ScriptScopeManager::DisposeScope(Scene* scene, ScriptScopeId scopeId)
	{
		if (scopeId == kInvalidScriptScope)
			return;

		ScopeRecord extracted;
		bool found = false;
		{
			auto& scopes = State().Scopes;
			for (auto it = scopes.begin(); it != scopes.end(); ++it)
			{
				if (it->Id == scopeId)
				{
					extracted = std::move(*it);
					scopes.erase(it);
					found = true;
					break;
				}
			}
		}
		if (!found)
			return;

		ScriptTaskScheduler::CancelScopeTasks(extracted.Id);
		extracted.UiDraws.clear();
		extracted.UiActions.clear();

		for (auto it = extracted.ExternalSubscriptions.rbegin(); it != extracted.ExternalSubscriptions.rend(); ++it)
		{
			if (it->Unregister)
				it->Unregister(it->Handle);
		}
		extracted.ExternalSubscriptions.clear();

		if (scene)
		{
			for (const std::uint64_t observerId : extracted.ComponentObservers)
				scene->RemoveComponentObserver(observerId);
			for (const std::uint64_t observerId : extracted.ChangeObservers)
				scene->RemoveComponentChangeObserver(observerId);
			for (const std::string& systemName : extracted.FrameSystems)
				scene->UnregisterFrameSystem(systemName);
			for (const std::string& systemName : extracted.StartupSystems)
				scene->UnregisterStartupSystem(systemName);
			for (const std::string& systemName : extracted.TeardownSystems)
				scene->UnregisterTeardownSystem(systemName);
		}

		extracted.Environment.Release();
		ClearDependentsForPath(extracted.LogicalPath);
	}

	void ScriptScopeManager::DisposeScopeByPath(Scene* scene, const std::string& logicalPath)
	{
		const std::string normalized = NormalizeScopePath(logicalPath);
		if (normalized.empty())
			return;
		const ScriptScopeId id = FindScopeByPath(normalized);
		if (id != kInvalidScriptScope)
			DisposeScope(scene, id);
		else
			ClearDependentsForPath(normalized);
	}

	void ScriptScopeManager::DisposeLevelScopes(Scene* scene)
	{
		std::vector<ScriptScopeId> levelScopeIds;
		for (const ScopeRecord& record : State().Scopes)
		{
			if (record.IsLevelScript)
				levelScopeIds.push_back(record.Id);
		}
		for (auto it = levelScopeIds.rbegin(); it != levelScopeIds.rend(); ++it)
			DisposeScope(scene, *it);
	}

	void ScriptScopeManager::DisposeAll(Scene* scene)
	{
		std::vector<ScriptScopeId> scopeIds;
		scopeIds.reserve(State().Scopes.size());
		for (const ScopeRecord& record : State().Scopes)
			scopeIds.push_back(record.Id);
		for (auto it = scopeIds.rbegin(); it != scopeIds.rend(); ++it)
			DisposeScope(scene, *it);
		State().LibDependents.clear();
		State().CurrentScope = kInvalidScriptScope;
		State().CurrentPath.clear();
		State().IsTopLevel = false;
	}

	void ScriptScopeManager::NoteFrameSystem(const std::string& systemName)
	{
		if (systemName.empty())
			return;
		if (ScopeRecord* record = FindScopeById(State().CurrentScope))
			AppendUniqueString(record->FrameSystems, systemName);
	}

	void ScriptScopeManager::NoteStartupSystem(const std::string& systemName)
	{
		if (systemName.empty())
			return;
		if (ScopeRecord* record = FindScopeById(State().CurrentScope))
			AppendUniqueString(record->StartupSystems, systemName);
	}

	void ScriptScopeManager::NoteTeardownSystem(const std::string& systemName)
	{
		if (systemName.empty())
			return;
		if (ScopeRecord* record = FindScopeById(State().CurrentScope))
			AppendUniqueString(record->TeardownSystems, systemName);
	}

	void ScriptScopeManager::NoteUiDraw(const ScriptFunctionRef& fn)
	{
		if (!fn.IsValid())
			return;
		if (ScopeRecord* record = FindScopeById(State().CurrentScope))
			record->UiDraws.push_back(fn);
	}

	bool ScriptScopeManager::NoteUiAction(const std::string& action, const ScriptFunctionRef& handler,
		std::string& error)
	{
		ScopeRecord* owner = FindScopeById(State().CurrentScope);
		if (!owner || !IsTopLevelLoading() || !handler.IsValid())
		{
			error = "ui.onAction requires a function at the top level of a system or level script";
			return false;
		}
		for (const ScopeRecord& record : State().Scopes)
		{
			if (record.Owner == owner->Owner && record.UiActions.count(action))
			{
				error = "ui.onAction: '" + action + "' already belongs to " + record.LogicalPath;
				return false;
			}
		}
		owner->UiActions.emplace(action, handler);
		return true;
	}

	ScriptScopeId ScriptScopeManager::FindUiAction(const std::string& action, ScriptFunctionRef& handler,
		std::string& path)
	{
		for (const ScopeRecord& record : State().Scopes)
		{
			if (record.Owner != ScriptEngine::GetActiveScene())
				continue;
			const auto found = record.UiActions.find(action);
			if (found != record.UiActions.end())
			{
				// Take a strong reference before entering user code. A callback may unload its scope.
				handler = found->second;
				path = record.LogicalPath;
				return record.Id;
			}
		}
		return kInvalidScriptScope;
	}

	void ScriptScopeManager::ClearUiDraws(const std::string& logicalPath)
	{
		const ScriptScopeId id = FindScopeByPath(logicalPath);
		if (ScopeRecord* record = FindScopeById(id))
			record->UiDraws.clear();
	}

	std::vector<std::pair<std::string, ScriptFunctionRef>> ScriptScopeManager::CollectUiDraws()
	{
		std::vector<std::pair<std::string, ScriptFunctionRef>> draws;
		for (const ScopeRecord& record : State().Scopes)
		{
			for (const ScriptFunctionRef& fn : record.UiDraws)
			{
				if (fn.IsValid())
					draws.emplace_back(record.LogicalPath, fn);
			}
		}
		return draws;
	}

	void ScriptScopeManager::NoteComponentObserver(std::uint64_t observerId)
	{
		if (observerId == 0)
			return;
		if (ScopeRecord* record = FindScopeById(State().CurrentScope))
			record->ComponentObservers.push_back(observerId);
	}

	void ScriptScopeManager::NoteChangeObserver(std::uint64_t observerId)
	{
		if (observerId == 0)
			return;
		if (ScopeRecord* record = FindScopeById(State().CurrentScope))
			record->ChangeObservers.push_back(observerId);
	}

	void ScriptScopeManager::NoteExternalSubscription(std::uint64_t handle, ScriptHandleUnregisterFn unregisterFn)
	{
		if (!unregisterFn)
			return;
		if (ScopeRecord* record = FindScopeById(State().CurrentScope))
			record->ExternalSubscriptions.push_back(ExternalSubscriptionRecord{ handle, unregisterFn });
	}

	std::vector<std::string> ScriptScopeManager::StartupSystemsOf(ScriptScopeId scopeId)
	{
		if (const ScopeRecord* record = FindScopeById(scopeId))
			return record->StartupSystems;
		return {};
	}

	std::size_t ScriptScopeManager::TotalSystemCountOf(ScriptScopeId scopeId)
	{
		if (const ScopeRecord* record = FindScopeById(scopeId))
			return record->FrameSystems.size() + record->StartupSystems.size() + record->TeardownSystems.size();
		return 0;
	}

	std::vector<std::string> ScriptScopeManager::LoadedSystemScriptPaths()
	{
		std::vector<std::string> paths;
		for (const ScopeRecord& record : State().Scopes)
		{
			if (!record.IsLevelScript)
				paths.push_back(record.LogicalPath);
		}
		return paths;
	}

	std::string ScriptScopeManager::ActiveLevelScriptPath()
	{
		for (auto it = State().Scopes.rbegin(); it != State().Scopes.rend(); ++it)
		{
			if (it->IsLevelScript)
				return it->LogicalPath;
		}
		return {};
	}

	void ScriptScopeManager::NoteLibDependency(const std::string& libLogicalPath, const std::string& dependentLogicalPath)
	{
		const std::string normLib = NormalizeScopePath(libLogicalPath);
		const std::string normDependent = NormalizeScopePath(dependentLogicalPath);
		if (normLib.empty() || normDependent.empty() || normLib == normDependent)
			return;
		AppendUniqueString(State().LibDependents[normLib], normDependent);
	}

	void ScriptScopeManager::ClearDependentsForPath(const std::string& dependentLogicalPath)
	{
		const std::string normDependent = NormalizeScopePath(dependentLogicalPath);
		if (normDependent.empty())
			return;
		auto& deps = State().LibDependents;
		for (auto it = deps.begin(); it != deps.end(); )
		{
			auto& list = it->second;
			list.erase(std::remove(list.begin(), list.end(), normDependent), list.end());
			if (list.empty())
				it = deps.erase(it);
			else
				++it;
		}
	}

	std::vector<std::string> ScriptScopeManager::DependentsOfLib(const std::string& libLogicalPath)
	{
		const std::string normLib = NormalizeScopePath(libLogicalPath);
		if (normLib.empty())
			return {};

		std::vector<std::string> result;
		std::unordered_set<std::string> visited;
		std::deque<std::string> queue;

		visited.insert(normLib);
		queue.push_back(normLib);

		const auto& graph = State().LibDependents;
		while (!queue.empty())
		{
			const std::string current = std::move(queue.front());
			queue.pop_front();

			const auto it = graph.find(current);
			if (it == graph.end())
				continue;

			for (const std::string& dependent : it->second)
			{
				if (visited.insert(dependent).second)
				{
					result.push_back(dependent);
					queue.push_back(dependent);
				}
			}
		}

		return result;
	}

	ScriptValue ScriptScopeManager::GetOrInitHotState(const std::string& key, const ScriptValue& defaultTable)
	{
		if (key.empty() || !ScriptEngine::IsInitialized())
			return ScriptValue::Nil();

		auto& hotStates = State().HotStates;
		if (const auto it = hotStates.find(key); it != hotStates.end())
		{
			ScriptTableRef existing;
			if (it->second.AsTable(&existing) && existing.IsValid())
				return it->second;
			hotStates.erase(it);
		}

		ScriptTableRef provided;
		if (defaultTable.AsTable(&provided) && provided.IsValid())
		{
			hotStates[key] = defaultTable;
			return defaultTable;
		}

		ScriptTableRef created = ScriptEngine::GetState().CreateTable();
		ScriptValue value = created.ToValue();
		hotStates[key] = value;
		return value;
	}

	void ScriptScopeManager::ClearHotStates()
	{
		State().HotStates.clear();
	}
}
