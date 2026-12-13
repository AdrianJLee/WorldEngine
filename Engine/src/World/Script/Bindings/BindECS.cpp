#include "wldpch.h"
#include "World/Profiling/ProfilingMacros.h"
#include "World/Script/Bindings/BindECS.h"
#include "World/Script/Bindings/BindServices.h"

#include "World/Core/Log.h"
#include "World/Core/WorldContext.h"
#include "World/Gameplay/Runtime/SystemRegistry.h"
#include "World/Physics/PhysicsEvents.h"
#include "World/Scene/Components.h"
#include "World/Scene/Entity.h"
#include "World/Renderer/Tilemap.h"
#include "World/Core/StringPool.h"
#include "World/Utils/Paths.h"
#include "World/Script/LuaType/LuaTypeHelpers.h"
#include "World/Scene/Scene.h"
#include "World/Script/Runtime/ScriptEngine.h"
#include "World/Script/Runtime/ScriptScope.h"
#include "World/Script/Runtime/ScriptTaskScheduler.h"
#include "World/Schema/SchemaRegistry.h"
#include "World/Script/Bindings/BindComponentAccess.h"
#include "World/Script/Vm/LuauHeaders.h"
#include "World/Script/Vm/LuauVm.h"
#include "World/Script/Vm/Sandbox.h"
#include "World/Script/Vm/ScriptBindingContext.h"
#include "World/Script/Vm/ScriptRef.h"
#include "World/Script/Vm/ScriptValue.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <initializer_list>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace World
{
	namespace
	{
		using LuaTypeDetail::NewUserdataOf;

		const Schema::TypeSchema* FindComponentSchema(const Schema::SchemaRegistry& registry, const std::string& name)
		{
			const Schema::TypeSchema* schema = registry.Find(name);
			if (schema && schema->Category == Schema::TypeCategory::Component && schema->Storage)
				return schema;
			if (name.find("::") == std::string::npos)
			{
				schema = registry.Find("Script::" + name);
				if (schema && schema->Category == Schema::TypeCategory::Component && schema->Storage)
					return schema;
				schema = registry.Find("World::" + name);
				if (schema && schema->Category == Schema::TypeCategory::Component && schema->Storage)
					return schema;
			}
			return nullptr;
		}

		struct QueryState
		{
			std::vector<uint32_t> ComponentIds;
			std::vector<std::string> ComponentNames;
			std::vector<uint32_t> ExcludeComponentIds;
			std::vector<uint32_t> ChangedComponentIds;
			uint64_t LastQueryTick = 0;
			std::vector<entt::entity> ScratchMatches;
			std::vector<ScriptValue> PooledArgs;
			bool InUse = false;
		};

		struct QueryStateHolder
		{
			std::shared_ptr<QueryState> State;
		};

		void DestroyQueryStateHolder(void* data)
		{
			static_cast<QueryStateHolder*>(data)->~QueryStateHolder();
		}

		constexpr std::size_t kMaxInlineIterProxies = 16;

		struct QueryIterState
		{
			Scene* OwnerScene = nullptr;
			std::vector<entt::entity> Matches;
			std::size_t Cursor = 0;
			std::size_t CompCount = 0;
			std::vector<void*> ProxyHandles;
			std::vector<ScriptValue> OverflowProxies;
		};

		void DestroyQueryIterState(void* data)
		{
			static_cast<QueryIterState*>(data)->~QueryIterState();
		}

		[[noreturn]] void RaiseQueryErrorFromTop(lua_State* state)
		{
			luaL_where(state, 1);
			lua_insert(state, -2);
			lua_concat(state, 2);
			lua_error(state);
		}

		int QueryTracebackHandler(lua_State* state)
		{
			const int errorType = lua_type(state, 1);
			if (errorType == LUA_TSTRING || errorType == LUA_TNUMBER)
				lua_settop(state, 1);
			else
			{
				lua_settop(state, 0);
				lua_pushliteral(state, "(error object is not a string)");
			}
			lua_pushliteral(state, "\nstack traceback:\n");
			luaL_traceback(state, state, nullptr, 1);
			lua_concat(state, 3);
			return 1;
		}

		const Schema::TypeSchema& ResolveLiveQuerySchema(const Scene& scene,
			const QueryState& query, std::size_t index, const char* apiName)
		{
			const uint32_t componentId = query.ComponentIds[index];
			const Schema::TypeSchema* schema = scene.GetContext().Schemas().FindByComponentId(componentId);
			if (!schema || !schema->Storage)
			{
				const std::string label = (index < query.ComponentNames.size() && !query.ComponentNames[index].empty())
					? ("'" + query.ComponentNames[index] + "' (id=" + std::to_string(componentId) + ")")
					: ("id=" + std::to_string(componentId));
				throw std::logic_error(std::string(apiName) + ": component type " + label +
					" is no longer registered in this scene");
			}
			return *schema;
		}

		bool CollectQueryMatches(Scene& scene,
			const std::vector<uint32_t>& componentIds,
			const std::vector<uint32_t>& excludeComponentIds,
			const std::vector<uint32_t>& changedComponentIds,
			uint64_t& lastQueryTick,
			std::vector<entt::entity>& outMatches)
		{
			outMatches.clear();
			if (componentIds.empty())
				return false;
			const auto& registry = static_cast<const Scene*>(&scene)->GetRegistry();

			std::vector<const entt::sparse_set*> storages;
			storages.reserve(componentIds.size());
			for (const uint32_t componentId : componentIds)
			{
				const auto* storage = registry.storage(componentId);
				if (!storage || storage->empty())
					return false;
				storages.push_back(storage);
			}

			if (!changedComponentIds.empty() && lastQueryTick > 0)
			{
				bool anyChanged = false;
				for (const uint32_t componentId : changedComponentIds)
				{
					if (scene.GetComponentChangeTick(componentId) >= lastQueryTick)
					{
						anyChanged = true;
						break;
					}
				}
				if (!anyChanged)
					return false;
			}
			lastQueryTick = scene.CurrentWorldTick();

			std::vector<const entt::sparse_set*> excludeStorages;
			excludeStorages.reserve(excludeComponentIds.size());
			for (const uint32_t componentId : excludeComponentIds)
			{
				const auto* storage = registry.storage(componentId);
				if (storage && !storage->empty())
					excludeStorages.push_back(storage);
			}

			std::size_t minIdx = 0;
			std::size_t minSize = storages[0]->size();
			for (std::size_t i = 1; i < storages.size(); ++i)
			{
				if (storages[i]->size() < minSize)
				{
					minSize = storages[i]->size();
					minIdx = i;
				}
			}

			const entt::sparse_set* leadStorage = storages[minIdx];
			outMatches.reserve(minSize);
			for (auto it = leadStorage->begin(); it != leadStorage->end(); ++it)
			{
				const entt::entity entity = *it;
				if (!registry.valid(entity) || scene.IsPendingDestroy(entity))
					continue;

				bool matchesAll = true;
				for (std::size_t i = 0; i < storages.size(); ++i)
				{
					if (i == minIdx) continue;
					if (!storages[i]->contains(entity))
					{
						matchesAll = false;
						break;
					}
				}
				if (!matchesAll)
					continue;

				bool excluded = false;
				for (const entt::sparse_set* excludeStorage : excludeStorages)
				{
					if (excludeStorage->contains(entity))
					{
						excluded = true;
						break;
					}
				}
				if (!excluded)
					outMatches.push_back(entity);
			}
			return !outMatches.empty();
		}

		int QueryEachCFunction(lua_State* state)
		{
			const int baseTop = lua_gettop(state);
			bool ok = false;
			{
				std::string errorMessage;
				try
				{
					const auto* holder = static_cast<const QueryStateHolder*>(lua_touserdata(state, lua_upvalueindex(1)));
					if (!holder || !holder->State)
						throw std::logic_error("Query:Each internal state is invalid");
					QueryState& query = *holder->State;

					int callbackIdx = 0;
					if (baseTop >= 2 && lua_isfunction(state, 2))
						callbackIdx = 2;
					else if (baseTop >= 1 && lua_isfunction(state, 1))
						callbackIdx = 1;
					else
						throw std::logic_error("Query:Each requires a callback function");

					Scene* scene = ScriptEngine::GetActiveScene();
					if (!scene)
						throw std::logic_error("Query:Each requires an active scene");

					const bool reentrant = query.InUse;
					struct InUseGuard
					{
						bool* Flag = nullptr;
						explicit InUseGuard(bool* f) : Flag(f) { if (Flag) *Flag = true; }
						~InUseGuard() { if (Flag) *Flag = false; }
					};
					InUseGuard guard(reentrant ? nullptr : &query.InUse);

					const std::size_t compCount = query.ComponentIds.size();
					const Schema::TypeSchema* inlineSchemas[16] {};
					std::vector<const Schema::TypeSchema*> heapSchemas;
					const Schema::TypeSchema** liveSchemas = inlineSchemas;
					if (compCount > 16)
					{
						heapSchemas.resize(compCount, nullptr);
						liveSchemas = heapSchemas.data();
					}
					for (std::size_t index = 0; index < compCount; ++index)
						liveSchemas[index] = &ResolveLiveQuerySchema(*scene, query, index, "Query:Each");

					std::vector<entt::entity> localMatches;
					std::vector<entt::entity>& matches = reentrant ? localMatches : query.ScratchMatches;

					if (CollectQueryMatches(*scene, query.ComponentIds, query.ExcludeComponentIds,
							query.ChangedComponentIds, query.LastQueryTick, matches))
					{
						ScriptBindingContext& context = ScriptEngine::GetBindingContext();
						const int argCount = static_cast<int>(1 + compCount);
						if (!lua_checkstack(state, argCount * 2 + 8))
							throw std::runtime_error("Query:Each Lua stack overflow");

						lua_pushcfunction(state, &QueryTracebackHandler, "World.QueryEachTraceback");
						const int errHandlerIdx = lua_gettop(state);
						const int argBase = errHandlerIdx + 1;

						Entity* entPtr = nullptr;
						void* inlineProxies[16] {};
						std::vector<void*> heapProxies;
						void** proxyHandles = inlineProxies;
						if (compCount > 16)
						{
							heapProxies.resize(compCount, nullptr);
							proxyHandles = heapProxies.data();
						}

						if (!reentrant)
						{
							if (query.PooledArgs.size() != 1 + compCount)
							{
								std::vector<ScriptValue> pooled;
								pooled.reserve(1 + compCount);
								pooled.push_back(NewUserdataOf(context, "Entity", Entity()));
								for (std::size_t index = 0; index < compCount; ++index)
									pooled.push_back(MakeComponentProxy(context, Entity(), *liveSchemas[index]));
								query.PooledArgs = std::move(pooled);
							}
							std::string pushError;
							for (int i = 0; i < argCount; ++i)
							{
								if (!LuauDetail::PushValueToStack(state, query.PooledArgs[static_cast<std::size_t>(i)], &pushError))
									throw std::runtime_error("Query:Each failed to push pooled argument: " + pushError);
							}
							context.UnwrapOnStack<Entity>(state, argBase, "Entity", &entPtr);
							for (std::size_t i = 0; i < compCount; ++i)
								proxyHandles[i] = ComponentProxyHandleOnStack(context, state, argBase + 1 + static_cast<int>(i));
						}
						else
						{
							void* rawEnt = context.PushNewUserdata(state, "Entity");
							if (!rawEnt)
								throw std::runtime_error("Query:Each failed to allocate Entity userdata");
							entPtr = new (rawEnt) Entity();
							for (std::size_t i = 0; i < compCount; ++i)
								proxyHandles[i] = PushComponentProxy(context, state, Entity(), *liveSchemas[i]);
						}

						const auto& registry = static_cast<const Scene*>(scene)->GetRegistry();
						Sandbox::Scope budget(state, Sandbox::GetDefaultPolicy(state));

						for (const entt::entity entity : matches)
						{
							if (!registry.valid(entity) || scene->IsPendingDestroy(entity))
								continue;

							Entity entityHandle(scene, entity);
							if (!entityHandle.IsValid())
								continue;

							if (entPtr)
								*entPtr = entityHandle;
							for (std::size_t i = 0; i < compCount; ++i)
								SetComponentProxyEntity(proxyHandles[i], entityHandle);

							lua_pushvalue(state, callbackIdx);
							for (int slot = 0; slot < argCount; ++slot)
								lua_pushvalue(state, argBase + slot);

							const int status = lua_pcall(state, argCount, 0, errHandlerIdx);
							if (status != 0)
							{
								const char* msg = lua_tostring(state, -1);
								const std::string callError = msg ? msg : "script error";
								lua_settop(state, baseTop);
								throw std::runtime_error("[Luau ECS Query:Each] callback failed: " + callError);
							}
						}
					}
					lua_settop(state, baseTop);
					ok = true;
				}
				catch (const std::exception& exception)
				{
					lua_settop(state, baseTop);
					errorMessage = exception.what();
				}
				catch (...)
				{
					lua_settop(state, baseTop);
					errorMessage = "unknown C++ exception";
				}
				if (!ok)
					lua_pushlstring(state, errorMessage.data(), errorMessage.size());
			}
			if (!ok)
				RaiseQueryErrorFromTop(state);
			return 0;
		}

		int QueryIterNextCFunction(lua_State* state)
		{
			const int baseTop = lua_gettop(state);
			bool ok = false;
			int resultCount = 1;
			{
				std::string errorMessage;
				try
				{
					auto* iter = static_cast<QueryIterState*>(lua_touserdata(state, lua_upvalueindex(1)));
					if (!iter || iter->Cursor >= iter->Matches.size())
					{
						lua_pushnil(state);
						resultCount = 1;
						ok = true;
					}
					else
					{
						Scene* scene = ScriptEngine::GetActiveScene();
						if (!scene || scene != iter->OwnerScene)
						{
							iter->Cursor = iter->Matches.size();
							lua_pushnil(state);
							resultCount = 1;
							ok = true;
						}
						else
						{
							const auto& registry = static_cast<const Scene*>(scene)->GetRegistry();
							bool emitted = false;
							while (iter->Cursor < iter->Matches.size())
							{
								const entt::entity ent = iter->Matches[iter->Cursor++];
								if (!registry.valid(ent) || scene->IsPendingDestroy(ent))
									continue;
								Entity entityHandle(scene, ent);
								if (!entityHandle.IsValid())
									continue;

								ScriptBindingContext& context = ScriptEngine::GetBindingContext();
								if (!lua_checkstack(state, static_cast<int>(iter->CompCount) + 4))
									throw std::runtime_error("Query:Iter Lua stack overflow");

								void* rawEnt = context.PushNewUserdata(state, "Entity");
								if (!rawEnt)
									throw std::runtime_error("Query:Iter failed to allocate Entity userdata");
								new (rawEnt) Entity(entityHandle);

								const std::size_t inlineCount = iter->ProxyHandles.size();
								for (std::size_t i = 0; i < inlineCount; ++i)
								{
									SetComponentProxyEntity(iter->ProxyHandles[i], entityHandle);
									lua_pushvalue(state, lua_upvalueindex(static_cast<int>(2 + i)));
								}
								for (const ScriptValue& ov : iter->OverflowProxies)
								{
									UpdateComponentProxyEntity(context, ov, entityHandle);
									std::string pushError;
									if (!LuauDetail::PushValueToStack(state, ov, &pushError))
										throw std::runtime_error("Query:Iter failed to push proxy: " + pushError);
								}
								resultCount = static_cast<int>(1 + iter->CompCount);
								emitted = true;
								break;
							}
							if (!emitted)
							{
								lua_pushnil(state);
								resultCount = 1;
							}
							ok = true;
						}
					}
				}
				catch (const std::exception& exception)
				{
					lua_settop(state, baseTop);
					errorMessage = exception.what();
				}
				catch (...)
				{
					lua_settop(state, baseTop);
					errorMessage = "unknown C++ exception";
				}
				if (!ok)
					lua_pushlstring(state, errorMessage.data(), errorMessage.size());
			}
			if (!ok)
				RaiseQueryErrorFromTop(state);
			return resultCount;
		}

		int QueryIterCFunction(lua_State* state)
		{
			const int baseTop = lua_gettop(state);
			bool ok = false;
			{
				std::string errorMessage;
				try
				{
					const auto* holder = static_cast<const QueryStateHolder*>(lua_touserdata(state, lua_upvalueindex(1)));
					if (!holder || !holder->State)
						throw std::logic_error("Query:Iter internal state is invalid");
					QueryState& query = *holder->State;

					Scene* scene = ScriptEngine::GetActiveScene();
					if (!scene)
						throw std::logic_error("Query:Iter requires an active scene");

					const std::size_t compCount = query.ComponentIds.size();
					const Schema::TypeSchema* inlineSchemas[16] {};
					std::vector<const Schema::TypeSchema*> heapSchemas;
					const Schema::TypeSchema** liveSchemas = inlineSchemas;
					if (compCount > 16)
					{
						heapSchemas.resize(compCount, nullptr);
						liveSchemas = heapSchemas.data();
					}
					for (std::size_t index = 0; index < compCount; ++index)
						liveSchemas[index] = &ResolveLiveQuerySchema(*scene, query, index, "Query:Iter");

					const std::size_t inlineCount = (std::min)(compCount, kMaxInlineIterProxies);
					if (!lua_checkstack(state, static_cast<int>(inlineCount) + 4))
						throw std::runtime_error("Query:Iter Lua stack overflow");

					void* rawIter = lua_newuserdatadtor(state, sizeof(QueryIterState), &DestroyQueryIterState);
					auto* iter = new (rawIter) QueryIterState();
					iter->OwnerScene = scene;
					iter->CompCount = compCount;

					CollectQueryMatches(*scene, query.ComponentIds, query.ExcludeComponentIds,
						query.ChangedComponentIds, query.LastQueryTick, iter->Matches);

					ScriptBindingContext& context = ScriptEngine::GetBindingContext();
					iter->ProxyHandles.reserve(inlineCount);
					for (std::size_t i = 0; i < inlineCount; ++i)
						iter->ProxyHandles.push_back(PushComponentProxy(context, state, Entity(), *liveSchemas[i]));
					for (std::size_t i = inlineCount; i < compCount; ++i)
						iter->OverflowProxies.push_back(MakeComponentProxy(context, Entity(), *liveSchemas[i]));

					lua_pushcclosurek(state, &QueryIterNextCFunction, "Query:Iter.next", static_cast<int>(1 + inlineCount), nullptr);
					ok = true;
				}
				catch (const std::exception& exception)
				{
					lua_settop(state, baseTop);
					errorMessage = exception.what();
				}
				catch (...)
				{
					lua_settop(state, baseTop);
					errorMessage = "unknown C++ exception";
				}
				if (!ok)
					lua_pushlstring(state, errorMessage.data(), errorMessage.size());
			}
			if (!ok)
				RaiseQueryErrorFromTop(state);
			return 1;
		}

		bool ParseSystemPhase(const std::string& name, Gameplay::SystemPhase* out)
		{
			for (int index = 0; index < static_cast<int>(Gameplay::SystemPhase::Count); ++index)
			{
				const auto phase = static_cast<Gameplay::SystemPhase>(index);
				const char* phaseName = Gameplay::SystemPhaseName(phase);
				if (phaseName && name == phaseName)
				{
					if (out)
						*out = phase;
					return true;
				}
			}
			return false;
		}

		std::string LegalSystemPhaseList()
		{
			std::string list;
			for (int index = 0; index < static_cast<int>(Gameplay::SystemPhase::Count); ++index)
			{
				if (!list.empty())
					list += ", ";
				list += "'";
				list += Gameplay::SystemPhaseName(static_cast<Gameplay::SystemPhase>(index));
				list += "'";
			}
			return list;
		}

		Gameplay::SystemPhase RequireSystemPhase(const std::string& systemName, const ScriptValue& value)
		{
			std::string phaseName;
			if (!value.IsString() || !value.AsString(&phaseName) || phaseName.empty())
				throw std::logic_error("ecs:AddSystem('" + systemName + "'): phase must be a non-empty string");
			Gameplay::SystemPhase phase = Gameplay::SystemPhase::Update;
			if (!ParseSystemPhase(phaseName, &phase))
				throw std::logic_error("ecs:AddSystem('" + systemName + "'): unknown phase '" + phaseName +
					"'; valid phases are " + LegalSystemPhaseList());
			return phase;
		}

		std::vector<std::string> RequireAfterSystems(const std::string& systemName, const ScriptValue& value)
		{
			std::vector<std::string> after;
			if (value.IsNil())
				return after;

			ScriptTableRef table;
			if (!value.IsTable() || !value.AsTable(&table) || !table.IsValid())
				throw std::logic_error("ecs:AddSystem('" + systemName +
					"'): option 'after' must be an array of system name strings");

			for (const ScriptValue& item : table.GetArray())
			{
				std::string dependency;
				if (!item.AsString(&dependency) || dependency.empty())
					throw std::logic_error("ecs:AddSystem('" + systemName +
						"'): option 'after' elements must be non-empty system name strings");
				after.push_back(std::move(dependency));
			}
			return after;
		}

		void RejectUnknownOptionKeys(const ScriptTableRef& table, std::initializer_list<const char*> allowedKeys,
			const char* api)
		{
			lua_State* state = table.State();
			if (!state || !table.Push(state))
				throw std::logic_error(std::string(api) + ": options table is not valid");

			lua_pushnil(state);
			while (lua_next(state, -2) != 0)
			{
				bool known = false;
				if (lua_type(state, -2) == LUA_TSTRING)
				{
					const char* key = lua_tostring(state, -2);
					if (key)
					{
						for (const char* allowed : allowedKeys)
						{
							if (std::string(key) == allowed)
							{
								known = true;
								break;
							}
						}
					}
				}

				if (!known)
				{
					std::string allowedList;
					for (const char* allowed : allowedKeys)
					{
						if (!allowedList.empty())
							allowedList += ", ";
						allowedList += "'";
						allowedList += allowed;
						allowedList += "'";
					}
					lua_pop(state, 2);   // value + table
					throw std::logic_error(std::string(api) + ": unknown option key (allowed: " + allowedList + ")");
				}

				lua_pop(state, 1);
			}
			lua_pop(state, 1);
		}

		// -------------------------------------------------------------------------
		// -------------------------------------------------------------------------
		ScriptValue QueryImpl(const ScriptValue* args, std::size_t count)
		{
			ScriptBindingContext& bindings = ScriptEngine::GetBindingContext();

			std::size_t index = 0;
			if (count >= 1 && args[0].IsTable())
			{
				ScriptTableRef first;
				if (args[0].AsTable(&first) && first.IsValid() && first.GetArray().empty())
					index = 1;
			}

			std::vector<std::string> componentNames;
			for (; index < count; ++index)
			{
				const ScriptValue& arg = args[index];
				if (arg.IsString())
				{
					std::string name;
					arg.AsString(&name);
					if (!name.empty())
						componentNames.push_back(std::move(name));
					continue;
				}
				if (!arg.IsTable())
					throw std::logic_error("ecs:Query: argument must be a table or string of component names");

				ScriptTableRef table;
				if (!arg.AsTable(&table) || !table.IsValid())
					throw std::logic_error("ecs:Query: argument must be a table or string of component names");

				std::vector<ScriptValue> arr = table.GetArray();
				if (arr.empty())
					break;

				for (const ScriptValue& item : arr)
				{
					std::string name;
					if (item.AsString(&name) && !name.empty())
						componentNames.push_back(std::move(name));
					else
						throw std::logic_error("ecs:Query: array elements must be component name strings");
				}
			}

			std::vector<std::string> withoutNames;
			std::vector<std::string> changedNames;
			if (index < count)
			{
				ScriptTableRef options;
				if (!args[index].IsTable() || !args[index].AsTable(&options) || !options.IsValid())
					throw std::logic_error("ecs:Query: options must be a table");
				++index;

				RejectUnknownOptionKeys(options, { "without", "changed" }, "ecs:Query");

				ScriptValue withoutValue = options.GetField("without");
				if (!withoutValue.IsNil())
				{
					ScriptTableRef withoutTable;
					if (!withoutValue.IsTable() || !withoutValue.AsTable(&withoutTable) || !withoutTable.IsValid())
						throw std::logic_error("ecs:Query: option 'without' must be an array of component name strings");
					for (const ScriptValue& item : withoutTable.GetArray())
					{
						std::string name;
						if (item.AsString(&name) && !name.empty())
							withoutNames.push_back(std::move(name));
						else
							throw std::logic_error("ecs:Query: option 'without' elements must be component name strings");
					}
				}

				ScriptValue changedValue = options.GetField("changed");
				if (!changedValue.IsNil())
				{
					ScriptTableRef changedTable;
					if (!changedValue.IsTable() || !changedValue.AsTable(&changedTable) || !changedTable.IsValid())
						throw std::logic_error("ecs:Query: option 'changed' must be an array of component name strings");
					for (const ScriptValue& item : changedTable.GetArray())
					{
						std::string name;
						if (item.AsString(&name) && !name.empty())
							changedNames.push_back(std::move(name));
						else
							throw std::logic_error("ecs:Query: option 'changed' elements must be component name strings");
					}
				}
			}
			if (index < count)
				throw std::logic_error("ecs:Query: too many arguments");

			if (componentNames.empty())
				throw std::logic_error("ecs:Query requires at least one component name");

			Scene* activeScene = ScriptEngine::GetActiveScene();
			if (!activeScene)
				throw std::logic_error("ecs:Query requires an active scene");

			auto& schemaRegistry = activeScene->GetContext().Schemas();
			std::vector<uint32_t> componentIds;
			componentIds.reserve(componentNames.size());
			for (const auto& name : componentNames)
			{
				const Schema::TypeSchema* type = FindComponentSchema(schemaRegistry, name);
				if (!type)
					throw std::logic_error("ecs:Query: '" + name + "' is not a registered component type");
				componentIds.push_back(type->Storage->ComponentId);
			}

			std::vector<uint32_t> excludeComponentIds;
			excludeComponentIds.reserve(withoutNames.size());
			for (const auto& name : withoutNames)
			{
				const Schema::TypeSchema* type = FindComponentSchema(schemaRegistry, name);
				if (!type)
					throw std::logic_error("ecs:Query: '" + name + "' is not a registered component type");
				excludeComponentIds.push_back(type->Storage->ComponentId);
			}

			LuauVm* vm = bindings.Vm();
			if (!vm)
				throw std::logic_error("ecs:Query: Luau VM is not valid");

			ScriptTableRef queryTable = vm->CreateTable();
			if (!queryTable.IsValid())
				throw std::logic_error("ecs:Query: failed to create query table");

			std::vector<uint32_t> changedComponentIds;
			changedComponentIds.reserve(changedNames.size());
			for (const auto& name : changedNames)
			{
				const Schema::TypeSchema* type = FindComponentSchema(schemaRegistry, name);
				if (!type)
					throw std::logic_error("ecs:Query: '" + name + "' is not a registered component type in changed list");
				changedComponentIds.push_back(type->Storage->ComponentId);
			}

			auto queryState = std::make_shared<QueryState>();
			queryState->ComponentIds = std::move(componentIds);
			queryState->ComponentNames = std::move(componentNames);
			queryState->ExcludeComponentIds = std::move(excludeComponentIds);
			queryState->ChangedComponentIds = std::move(changedComponentIds);

			// Methods: Each(callback) and Iter() bound directly as low-overhead C closures
			lua_State* state = vm->State();
			const int baseTop = lua_gettop(state);
			if (!queryTable.Push(state))
			{
				lua_settop(state, baseTop);
				throw std::logic_error("ecs:Query: failed to push query table");
			}
			const int tableIndex = lua_gettop(state);

			void* eachRaw = lua_newuserdatadtor(state, sizeof(QueryStateHolder), &DestroyQueryStateHolder);
			new (eachRaw) QueryStateHolder{ queryState };
			lua_pushcclosurek(state, &QueryEachCFunction, "Query:Each", 1, nullptr);
			lua_setfield(state, tableIndex, "Each");

			void* iterRaw = lua_newuserdatadtor(state, sizeof(QueryStateHolder), &DestroyQueryStateHolder);
			new (iterRaw) QueryStateHolder{ queryState };
			lua_pushcclosurek(state, &QueryIterCFunction, "Query:Iter", 1, nullptr);
			lua_setfield(state, tableIndex, "Iter");

			lua_settop(state, baseTop);

			// Method: Count()
			queryTable.SetField("Count", bindings.CreateFunction("Query:Count",
				[queryState](const ScriptValue*, std::size_t) -> ScriptValue
				{
					Scene* scene = ScriptEngine::GetActiveScene();
					if (!scene)
						throw std::logic_error("Query:Count requires an active scene");

					const auto& registry = static_cast<const Scene*>(scene)->GetRegistry();
					const auto& reqIds = queryState->ComponentIds;
					const auto& excIds = queryState->ExcludeComponentIds;
					if (reqIds.empty())
						return ScriptValue::Number(0.0);

					std::vector<const entt::sparse_set*> storages;
					storages.reserve(reqIds.size());
					for (const uint32_t componentId : reqIds)
					{
						const auto* storage = registry.storage(componentId);
						if (!storage || storage->empty())
							return ScriptValue::Number(0.0);
						storages.push_back(storage);
					}

					std::vector<const entt::sparse_set*> excludeStorages;
					excludeStorages.reserve(excIds.size());
					for (const uint32_t componentId : excIds)
					{
						const auto* storage = registry.storage(componentId);
						if (storage && !storage->empty())
							excludeStorages.push_back(storage);
					}

					std::size_t minIdx = 0;
					std::size_t minSize = storages[0]->size();
					for (std::size_t i = 1; i < storages.size(); ++i)
					{
						if (storages[i]->size() < minSize)
						{
							minSize = storages[i]->size();
							minIdx = i;
						}
					}

					const entt::sparse_set* leadStorage = storages[minIdx];
					double countMatches = 0.0;
					for (auto it = leadStorage->begin(); it != leadStorage->end(); ++it)
					{
						const entt::entity entity = *it;
						if (!registry.valid(entity) || scene->IsPendingDestroy(entity))
							continue;

						bool matchesAll = true;
						for (std::size_t i = 0; i < storages.size(); ++i)
						{
							if (i == minIdx) continue;
							if (!storages[i]->contains(entity))
							{
								matchesAll = false;
								break;
							}
						}
						if (!matchesAll)
							continue;

						bool excluded = false;
						for (const entt::sparse_set* excludeStorage : excludeStorages)
						{
							if (excludeStorage->contains(entity))
							{
								excluded = true;
								break;
							}
						}
						if (!excluded)
							countMatches += 1.0;
					}

					return ScriptValue::Number(countMatches);
				}));

			queryTable.SetMetaField("__type", ScriptValue::String("Query"));
			queryTable.SetMetaField("__tostring", bindings.CreateFunction("Query:ToString",
				[](const ScriptValue*, std::size_t) -> ScriptValue
				{
					return ScriptValue::String("Query");
				}));

			return queryTable.ToValue();
		}

		// -------------------------------------------------------------------------
		// -------------------------------------------------------------------------
		ScriptValue AddSystemImpl(const ScriptValue* args, std::size_t count)
		{
			std::size_t startIndex = 0;
			if (count >= 1 && args[0].IsTable())
			{
				startIndex = 1;
			}

			std::size_t remaining = count - startIndex;
			if (remaining < 1)
				throw std::logic_error("ecs:AddSystem expects (name, fn [, phase | options]) or a table { name, fn/update, phase, after }");

			std::string name;
			Gameplay::SystemPhase phase = Gameplay::SystemPhase::Update;
			std::vector<std::string> after;
			float interval = 0.0f;
			std::function<bool()> condition = nullptr;
			ScriptFunctionRef updateFn;
			const ScriptScopeId ownerScope = ScriptScopeManager::CurrentLoadingScope();
			const std::string ownerPath = ScriptScopeManager::CurrentLoadingPath();

			if (remaining == 1 && args[startIndex].IsTable())
			{
				ScriptTableRef config;
				if (!args[startIndex].AsTable(&config) || !config.IsValid())
					throw std::logic_error("ecs:AddSystem: configuration table is not valid");
				RejectUnknownOptionKeys(config, { "name", "fn", "update", "phase", "after", "interval", "condition" }, "ecs:AddSystem");

				const ScriptValue nameVal = config.GetField("name");
				if (!nameVal.AsString(&name) || name.empty())
					throw std::logic_error("ecs:AddSystem: table must contain a non-empty 'name' string");

				ScriptValue fnVal = config.GetField("fn");
				if (fnVal.IsNil())
					fnVal = config.GetField("update");
				if (!fnVal.IsFunction() || !fnVal.AsFunction(&updateFn) || !updateFn.IsValid())
					throw std::logic_error("ecs:AddSystem('" + name + "'): expected 'fn' or 'update' function in table");

				const ScriptValue phaseVal = config.GetField("phase");
				if (!phaseVal.IsNil())
					phase = RequireSystemPhase(name, phaseVal);

				after = RequireAfterSystems(name, config.GetField("after"));

				const ScriptValue intervalVal = config.GetField("interval");
				if (intervalVal.IsNumber())
				{
					double dInt = 0.0;
					intervalVal.AsNumber(&dInt);
					interval = static_cast<float>(dInt);
				}

				const ScriptValue condVal = config.GetField("condition");
				if (condVal.IsFunction())
				{
					ScriptFunctionRef condFn;
					if (condVal.AsFunction(&condFn) && condFn.IsValid())
					{
						condition = [condFn, ownerScope, ownerPath]() mutable -> bool
						{
							ScriptScopeManager::CallbackScopeGuard scopeGuard(ownerScope, ownerPath);
							ScriptValue res;
							std::string err;
							if (!condFn.Call(nullptr, 0, &res, &err))
								return false;
							bool ok = true;
							if (res.IsBoolean()) res.AsBool(&ok);
							return ok;
						};
					}
				}
			}
			else
			{
				if (remaining < 2)
					throw std::logic_error("ecs:AddSystem expects (name, fn [, phase | options])");

				if (!args[startIndex].AsString(&name) || name.empty())
					throw std::logic_error("ecs:AddSystem: system name must be a non-empty string");

				if (args[startIndex + 1].IsFunction())
				{
					if (!args[startIndex + 1].AsFunction(&updateFn) || !updateFn.IsValid())
						throw std::logic_error("ecs:AddSystem: expected a function for system update");

					if (remaining >= 3 && !args[startIndex + 2].IsNil())
					{
						const ScriptValue& spec = args[startIndex + 2];
						if (spec.IsString())
						{
							phase = RequireSystemPhase(name, spec);
						}
						else if (spec.IsTable())
						{
							ScriptTableRef options;
							if (!spec.AsTable(&options) || !options.IsValid())
								throw std::logic_error("ecs:AddSystem('" + name + "'): options table is not valid");
							RejectUnknownOptionKeys(options, { "phase", "after", "interval", "condition" }, "ecs:AddSystem");

							const ScriptValue phaseValue = options.GetField("phase");
							if (!phaseValue.IsNil())
								phase = RequireSystemPhase(name, phaseValue);
							after = RequireAfterSystems(name, options.GetField("after"));

							const ScriptValue intervalVal = options.GetField("interval");
							if (intervalVal.IsNumber())
							{
								double dInt = 0.0;
								intervalVal.AsNumber(&dInt);
								interval = static_cast<float>(dInt);
							}

							const ScriptValue condVal = options.GetField("condition");
							if (condVal.IsFunction())
							{
								ScriptFunctionRef condFn;
								if (condVal.AsFunction(&condFn) && condFn.IsValid())
								{
									condition = [condFn, ownerScope, ownerPath]() mutable -> bool
									{
										ScriptScopeManager::CallbackScopeGuard scopeGuard(ownerScope, ownerPath);
										ScriptValue res;
										std::string err;
										if (!condFn.Call(nullptr, 0, &res, &err))
											return false;
										bool ok = true;
										if (res.IsBoolean()) res.AsBool(&ok);
										return ok;
									};
								}
							}
						}
						else
						{
							throw std::logic_error("ecs:AddSystem('" + name +
								"'): third argument must be a phase string or an options table { phase = ..., after = { ... } }");
						}
					}
				}
				else
				{
					if (!args[startIndex + 1].IsString())
						throw std::logic_error("ecs:AddSystem('" + name +
							"'): expected a function for system update, or the legacy (name, phase, fn) order with a phase string");
					phase = RequireSystemPhase(name, args[startIndex + 1]);
					if (remaining < 3 || !args[startIndex + 2].AsFunction(&updateFn) || !updateFn.IsValid())
						throw std::logic_error("ecs:AddSystem: expected a function for system update");
				}
			}

			if (!updateFn.IsValid())
				throw std::logic_error("ecs:AddSystem: invalid update callback function");

			Scene* activeScene = ScriptEngine::GetActiveScene();
			if (!activeScene)
				throw std::logic_error("ecs:AddSystem requires an active scene");

			activeScene->EnsureDefaultFrameSystems();

			activeScene->UnregisterFrameSystem(name);

			activeScene->RegisterFrameSystem({
				name,
				false,
				[updateFn, name, ownerScope, ownerPath](Timestep ts)
				{
					WLD_TRACE_SCOPE("Lua.Update");
					WLD_MEM_TAG("Script");
					ScriptScopeManager::CallbackScopeGuard scopeGuard(ownerScope, ownerPath);
					ScriptValue result;
					std::string callError;
					const ScriptValue fnArgs[] = { ScriptValue::Number(static_cast<double>(ts.GetSeconds())) };
					if (!updateFn.Call(fnArgs, 1, &result, &callError))
					{
						if (Log::GetCoreLogger())
							WLD_CORE_ERROR("[Luau ECS System '{}'] update error: {}", name, callError);
						ScriptEngine::RecordScriptError("[Luau ECS System '" + name + "'] update error: " + callError);
					}
				},
				phase,
				std::move(after),
				std::type_index(typeid(void)),
				interval,
				std::move(condition)
			});
			activeScene->SetFrameSystemOwner(name, "Lua:" + name);

			ScriptEngine::NoteScriptSystem(name);

			return ScriptValue::Boolean(true);
		}

		// -------------------------------------------------------------------------
		// -------------------------------------------------------------------------
		ScriptValue AddStartupSystemImpl(const ScriptValue* args, std::size_t count)
		{
			std::size_t startIndex = 0;
			if (count >= 1 && args[0].IsTable())
				startIndex = 1;

			std::size_t remaining = count - startIndex;
			if (remaining < 2)
				throw std::logic_error("ecs:AddStartupSystem expects (name, fn)");

			std::string name;
			if (!args[startIndex].AsString(&name) || name.empty())
				throw std::logic_error("ecs:AddStartupSystem: system name must be a non-empty string");

			ScriptFunctionRef fn;
			if (!args[startIndex + 1].AsFunction(&fn) || !fn.IsValid())
				throw std::logic_error("ecs:AddStartupSystem: expected a function");

			Scene* activeScene = ScriptEngine::GetActiveScene();
			if (!activeScene)
				throw std::logic_error("ecs:AddStartupSystem requires an active scene");

			const ScriptScopeId ownerScope = ScriptScopeManager::CurrentLoadingScope();
			const std::string ownerPath = ScriptScopeManager::CurrentLoadingPath();
			activeScene->RegisterStartupSystem({
				name,
				[fn, name, ownerScope, ownerPath](Scene&)
				{
					ScriptScopeManager::CallbackScopeGuard scopeGuard(ownerScope, ownerPath);
					ScriptValue res;
					std::string err;
					if (!fn.Call(nullptr, 0, &res, &err))
					{
						if (Log::GetCoreLogger())
							WLD_CORE_ERROR("[Luau ECS StartupSystem('{}')] failed: {}", name, err);
						ScriptEngine::RecordScriptError("[Luau ECS StartupSystem('" + name + "')] failed: " + err);
					}
				}
			});
			ScriptEngine::NoteScriptStartupSystem(name);
			return ScriptValue::Boolean(true);
		}

		// -------------------------------------------------------------------------
		// -------------------------------------------------------------------------
		ScriptValue AddTeardownSystemImpl(const ScriptValue* args, std::size_t count)
		{
			std::size_t startIndex = 0;
			if (count >= 1 && args[0].IsTable())
				startIndex = 1;

			std::size_t remaining = count - startIndex;
			if (remaining < 2)
				throw std::logic_error("ecs:AddTeardownSystem expects (name, fn)");

			std::string name;
			if (!args[startIndex].AsString(&name) || name.empty())
				throw std::logic_error("ecs:AddTeardownSystem: system name must be a non-empty string");

			ScriptFunctionRef fn;
			if (!args[startIndex + 1].AsFunction(&fn) || !fn.IsValid())
				throw std::logic_error("ecs:AddTeardownSystem: expected a function");

			Scene* activeScene = ScriptEngine::GetActiveScene();
			if (!activeScene)
				throw std::logic_error("ecs:AddTeardownSystem requires an active scene");

			const ScriptScopeId ownerScope = ScriptScopeManager::CurrentLoadingScope();
			const std::string ownerPath = ScriptScopeManager::CurrentLoadingPath();
			activeScene->RegisterTeardownSystem({
				name,
				[fn, name, ownerScope, ownerPath](Scene&)
				{
					ScriptScopeManager::CallbackScopeGuard scopeGuard(ownerScope, ownerPath);
					ScriptValue res;
					std::string err;
					if (!fn.Call(nullptr, 0, &res, &err))
					{
						if (Log::GetCoreLogger())
							WLD_CORE_ERROR("[Luau ECS TeardownSystem('{}')] failed: {}", name, err);
					}
				}
			});
			ScriptEngine::NoteScriptTeardownSystem(name);
			return ScriptValue::Boolean(true);
		}

		// -------------------------------------------------------------------------
		// -------------------------------------------------------------------------
		ScriptValue OnChangeImpl(const ScriptValue* args, std::size_t count)
		{
			std::size_t startIndex = 0;
			if (count >= 1 && args[0].IsTable())
				startIndex = 1;

			std::size_t remaining = count - startIndex;
			if (remaining < 2)
				throw std::logic_error("ecs:OnChange expects (componentName, callbackFn)");

			std::string compName;
			if (!args[startIndex].AsString(&compName) || compName.empty())
				throw std::logic_error("ecs:OnChange: component name must be a non-empty string");

			ScriptFunctionRef fn;
			if (!args[startIndex + 1].AsFunction(&fn) || !fn.IsValid())
				throw std::logic_error("ecs:OnChange: callback must be a valid function");

			Scene* activeScene = ScriptEngine::GetActiveScene();
			if (!activeScene)
				throw std::logic_error("ecs:OnChange requires an active scene");

			auto& schemaRegistry = activeScene->GetContext().Schemas();
			const Schema::TypeSchema* schema = FindComponentSchema(schemaRegistry, compName);
			if (!schema)
				throw std::logic_error("ecs:OnChange: '" + compName + "' is not a registered component type");

			const uint32_t componentId = schema->Storage->ComponentId;
			const ScriptScopeId ownerScope = ScriptScopeManager::CurrentLoadingScope();
			const std::string ownerPath = ScriptScopeManager::CurrentLoadingPath();
			const uint64_t handle = activeScene->AddComponentChangeObserver(
				componentId,
				[fn, compName, componentId, ownerScope, ownerPath](Entity entity)
				{
					if (!entity.IsValid())
						return;

					Scene* entityScene = entity.GetScene();
					if (!entityScene)
						return;

					const Schema::TypeSchema* liveSchema = entityScene->GetContext().Schemas().FindByComponentId(componentId);
					if (!liveSchema || !liveSchema->Storage)
					{
						if (Log::GetCoreLogger())
							WLD_CORE_ERROR("[Luau ECS OnChange('{}')] component type (id={}) is no longer registered", compName, componentId);
						return;
					}

					ScriptScopeManager::CallbackScopeGuard scopeGuard(ownerScope, ownerPath);
					ScriptBindingContext& context = ScriptEngine::GetBindingContext();
					const ScriptValue callArgs[] = {
						NewUserdataOf(context, "Entity", entity),
						MakeComponentProxy(context, entity, *liveSchema)
					};
					ScriptValue result;
					std::string callError;
					if (!fn.Call(callArgs, 2, &result, &callError))
					{
						if (Log::GetCoreLogger())
							WLD_CORE_ERROR("[Luau ECS OnChange('{}')] callback error: {}", compName, callError);
					}
				});

			ScriptEngine::NoteScriptChangeObserver(handle);
			return ScriptValue::Number(static_cast<double>(handle));
		}

		// -------------------------------------------------------------------------
		// -------------------------------------------------------------------------
		ScriptValue RemoveSystemImpl(const ScriptValue* args, std::size_t count)
		{
			std::size_t startIndex = 0;
			if (count >= 1 && args[0].IsTable())
				startIndex = 1;

			if (count <= startIndex)
				throw std::logic_error("ecs:RemoveSystem expects (name)");

			std::string name;
			if (!args[startIndex].AsString(&name) || name.empty())
				throw std::logic_error("ecs:RemoveSystem: system name must be a non-empty string");

			Scene* activeScene = ScriptEngine::GetActiveScene();
			if (!activeScene)
				throw std::logic_error("ecs:RemoveSystem requires an active scene");

			return ScriptValue::Boolean(activeScene->UnregisterFrameSystem(name));
		}

		// -------------------------------------------------------------------------
		// -------------------------------------------------------------------------
		ScriptValue CreateEntityImpl(const ScriptValue* args, std::size_t count)
		{
			ScriptBindingContext& bindings = ScriptEngine::GetBindingContext();
			std::size_t startIndex = 0;
			if (count >= 1 && args[0].IsTable())
			{
				startIndex = 1;
			}

			std::string name = "Empty Entity";
			if (count > startIndex && !args[startIndex].IsNil())
			{
				if (!args[startIndex].AsString(&name))
					throw std::logic_error("ecs:CreateEntity expects an optional string name");
			}

			Scene* activeScene = ScriptEngine::GetActiveScene();
			if (!activeScene)
				throw std::logic_error("ecs:CreateEntity requires an active scene");

			Entity entity = Entity::CreateEntity(activeScene, name);
			return NewUserdataOf(bindings, "Entity", entity);
		}

		// -------------------------------------------------------------------------
		// -------------------------------------------------------------------------
		void NormalizeArgs(const ScriptValue*& args, std::size_t& count)
		{
			if (count > 0 && args[0].IsTable())
			{
				++args;
				--count;
			}
		}

		ScriptValue CreateMeshImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			if (count < 2)
				throw std::logic_error("ecs:CreateMesh expects at least (name, meshPath)");

			Scene* activeScene = ScriptEngine::GetActiveScene();
			if (!activeScene)
				throw std::logic_error("ecs:CreateMesh requires an active scene");

			std::string name = "Mesh";
			args[0].AsString(&name);
			std::string meshPath;
			args[1].AsString(&meshPath);
			std::string matPath;
			if (count >= 3 && args[2].IsString()) args[2].AsString(&matPath);

			float x = 0, y = 0, z = 0;
			if (count >= 4 && args[3].IsNumber()) { double v; args[3].AsNumber(&v); x = static_cast<float>(v); }
			if (count >= 5 && args[4].IsNumber()) { double v; args[4].AsNumber(&v); y = static_cast<float>(v); }
			if (count >= 6 && args[5].IsNumber()) { double v; args[5].AsNumber(&v); z = static_cast<float>(v); }

			float rx = 0, ry = 0, rz = 0;
			if (count >= 7 && args[6].IsNumber()) { double v; args[6].AsNumber(&v); rx = static_cast<float>(v); }
			if (count >= 8 && args[7].IsNumber()) { double v; args[7].AsNumber(&v); ry = static_cast<float>(v); }
			if (count >= 9 && args[8].IsNumber()) { double v; args[8].AsNumber(&v); rz = static_cast<float>(v); }

			float sx = 1, sy = 1, sz = 1;
			if (count >= 10 && args[9].IsNumber()) { double v; args[9].AsNumber(&v); sx = static_cast<float>(v); }
			if (count >= 11 && args[10].IsNumber()) { double v; args[10].AsNumber(&v); sy = static_cast<float>(v); }
			if (count >= 12 && args[11].IsNumber()) { double v; args[11].AsNumber(&v); sz = static_cast<float>(v); }

			Entity entity = Entity::CreateEntity(activeScene, name);
			auto& tc = entity.AddComponent<TransformComponent>(glm::vec3{ x, y, z }, glm::vec3{ rx, ry, rz }, glm::vec3{ sx, sy, sz });

			auto& mc = entity.AddComponent<MeshRendererComponent>();
			mc.Mesh = AssetRef::FromPath(meshPath);
			if (!matPath.empty()) mc.Material = AssetRef::FromPath(matPath);

			ScriptBindingContext& bindings = ScriptEngine::GetBindingContext();
			return NewUserdataOf(bindings, "Entity", entity);
		}

		ScriptValue CreateLightImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			Scene* activeScene = ScriptEngine::GetActiveScene();
			if (!activeScene)
				throw std::logic_error("ecs:CreateLight requires an active scene");

			std::string name = "Light";
			if (count >= 1 && args[0].IsString()) args[0].AsString(&name);
			std::string type = "directional";
			if (count >= 2 && args[1].IsString()) args[1].AsString(&type);
			for (char& c : type) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));

			glm::vec3 col{ 1.0f, 0.98f, 0.92f };
			if (count >= 3 && args[2].IsString())
			{
				std::string hex;
				args[2].AsString(&hex);
				if (!hex.empty() && hex[0] == '#') hex = hex.substr(1);
				if (hex.length() >= 6)
				{
					try {
						unsigned long val = std::stoul(hex.substr(0, 6), nullptr, 16);
						col.r = ((val >> 16) & 0xFF) / 255.0f;
						col.g = ((val >> 8) & 0xFF) / 255.0f;
						col.b = (val & 0xFF) / 255.0f;
					} catch (...) {}
				}
			}

			float intensity = 1.0f;
			if (count >= 4 && args[3].IsNumber()) { double v; args[3].AsNumber(&v); intensity = static_cast<float>(v); }

			float x = 0, y = 10, z = 0;
			if (count >= 5 && args[4].IsNumber()) { double v; args[4].AsNumber(&v); x = static_cast<float>(v); }
			if (count >= 6 && args[5].IsNumber()) { double v; args[5].AsNumber(&v); y = static_cast<float>(v); }
			if (count >= 7 && args[6].IsNumber()) { double v; args[6].AsNumber(&v); z = static_cast<float>(v); }

			Entity entity = Entity::CreateEntity(activeScene, name);
			auto& tc = entity.AddComponent<TransformComponent>(glm::vec3{ x, y, z });

			if (type == "point")
			{
				auto& plc = entity.AddComponent<PointLightComponent>();
				plc.Color = col;
				plc.Intensity = intensity;
			}
			else if (type == "ambient")
			{
				auto& alc = entity.AddComponent<AmbientLightComponent>();
				alc.Color = col;
				alc.Intensity = intensity;
			}
			else
			{
				auto& dlc = entity.AddComponent<DirectionalLightComponent>();
				dlc.Color = col;
				dlc.Intensity = intensity;
				float dx = -0.42f, dy = -0.84f, dz = -0.34f;
				if (count >= 8 && args[7].IsNumber()) { double v; args[7].AsNumber(&v); dx = static_cast<float>(v); }
				if (count >= 9 && args[8].IsNumber()) { double v; args[8].AsNumber(&v); dy = static_cast<float>(v); }
				if (count >= 10 && args[9].IsNumber()) { double v; args[9].AsNumber(&v); dz = static_cast<float>(v); }
				float len = std::sqrt(dx*dx + dy*dy + dz*dz);
				if (len > 1e-4f) { dx /= len; dy /= len; dz /= len; }
				dlc.Direction = glm::vec3{ dx, dy, dz };
				dlc.CastShadow = true;
			}

			ScriptBindingContext& bindings = ScriptEngine::GetBindingContext();
			return NewUserdataOf(bindings, "Entity", entity);
		}

		ScriptValue CreateCameraImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			Scene* activeScene = ScriptEngine::GetActiveScene();
			if (!activeScene)
				throw std::logic_error("ecs:CreateCamera requires an active scene");

			std::string name = "Camera";
			if (count >= 1 && args[0].IsString()) args[0].AsString(&name);

			float x = 0, y = 5, z = 10;
			if (count >= 2 && args[1].IsNumber()) { double v; args[1].AsNumber(&v); x = static_cast<float>(v); }
			if (count >= 3 && args[2].IsNumber()) { double v; args[2].AsNumber(&v); y = static_cast<float>(v); }
			if (count >= 4 && args[3].IsNumber()) { double v; args[3].AsNumber(&v); z = static_cast<float>(v); }

			float fov = 45.0f;
			if (count >= 5 && args[4].IsNumber()) { double v; args[4].AsNumber(&v); fov = static_cast<float>(v); }

			bool isPrimary = true;
			if (count >= 6 && args[5].IsBoolean()) args[5].AsBool(&isPrimary);

			Entity entity = Entity::CreateEntity(activeScene, name);
			auto& tc = entity.AddComponent<TransformComponent>(glm::vec3{ x, y, z });

			auto& cc = entity.AddComponent<CameraComponent>();
			cc.Primary = isPrimary;
			cc.Camera.m_ProjectionType = CameraSettings::ProjectionType::Perspective;
			cc.Camera.m_PerspectiveFOV = fov;
			cc.Camera.m_PerspectiveNearClip = 0.1f;
			cc.Camera.m_PerspectiveFarClip = 1000.0f;

			auto& alc = entity.AddComponent<AudioListenerComponent>();
			alc.Active = isPrimary;

			ScriptBindingContext& bindings = ScriptEngine::GetBindingContext();
			return NewUserdataOf(bindings, "Entity", entity);
		}

		static glm::vec4 ParseHexColor4(const std::string& hexIn, glm::vec4 fallback)
		{
			std::string hex = hexIn;
			if (!hex.empty() && hex[0] == '#') hex = hex.substr(1);
			if (hex.length() == 6 || hex.length() == 8)
			{
				try {
					unsigned long val = std::stoul(hex, nullptr, 16);
					if (hex.length() == 6)
					{
						return { ((val >> 16) & 0xFF) / 255.0f, ((val >> 8) & 0xFF) / 255.0f, (val & 0xFF) / 255.0f, 1.0f };
					}
					return { ((val >> 24) & 0xFF) / 255.0f, ((val >> 16) & 0xFF) / 255.0f, ((val >> 8) & 0xFF) / 255.0f, (val & 0xFF) / 255.0f };
				} catch (...) {}
			}
			return fallback;
		}

		ScriptValue CreateSpriteImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			Scene* activeScene = ScriptEngine::GetActiveScene();
			if (!activeScene)
				throw std::logic_error("ecs:CreateSprite requires an active scene");

			std::string name = "Sprite";
			if (count >= 1 && args[0].IsString()) args[0].AsString(&name);
			std::string texPath;
			if (count >= 2 && args[1].IsString()) args[1].AsString(&texPath);

			float x = 0, y = 0, w = 1.0f, h = 1.0f;
			if (count >= 3 && args[2].IsNumber()) { double v; args[2].AsNumber(&v); x = static_cast<float>(v); }
			if (count >= 4 && args[3].IsNumber()) { double v; args[3].AsNumber(&v); y = static_cast<float>(v); }
			if (count >= 5 && args[4].IsNumber()) { double v; args[4].AsNumber(&v); w = static_cast<float>(v); }
			if (count >= 6 && args[5].IsNumber()) { double v; args[5].AsNumber(&v); h = static_cast<float>(v); }

			glm::vec4 col { 1.0f, 1.0f, 1.0f, 1.0f };
			if (count >= 7 && args[6].IsString())
			{
				std::string hex;
				args[6].AsString(&hex);
				col = ParseHexColor4(hex, col);
			}
			int32_t sortingOrder = 0;
			if (count >= 8 && args[7].IsNumber()) { double v; args[7].AsNumber(&v); sortingOrder = static_cast<int32_t>(v); }

			Entity entity = Entity::CreateEntity(activeScene, name);
			entity.AddComponent<TransformComponent>(glm::vec3{ x, y, 0.0f }, glm::vec3{ 0.0f }, glm::vec3{ w, h, 1.0f });
			auto& sc = entity.AddComponent<SpriteComponent>(col);
			if (!texPath.empty()) sc.Texture = AssetRef::FromPath(texPath);
			sc.OrderInLayer = sortingOrder;

			ScriptBindingContext& bindings = ScriptEngine::GetBindingContext();
			return NewUserdataOf(bindings, "Entity", entity);
		}

		ScriptValue CreateCamera2DImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			Scene* activeScene = ScriptEngine::GetActiveScene();
			if (!activeScene)
				throw std::logic_error("ecs:CreateCamera2D requires an active scene");

			std::string name = "Camera2D";
			if (count >= 1 && args[0].IsString()) args[0].AsString(&name);

			float x = 0, y = 0, zoom = 10.0f;
			if (count >= 2 && args[1].IsNumber()) { double v; args[1].AsNumber(&v); x = static_cast<float>(v); }
			if (count >= 3 && args[2].IsNumber()) { double v; args[2].AsNumber(&v); y = static_cast<float>(v); }
			if (count >= 4 && args[3].IsNumber()) { double v; args[3].AsNumber(&v); zoom = static_cast<float>(v); }

			bool isPrimary = true;
			if (count >= 5 && args[4].IsBoolean()) args[4].AsBool(&isPrimary);

			Entity entity = Entity::CreateEntity(activeScene, name);
			entity.AddComponent<TransformComponent>(glm::vec3{ x, y, 10.0f });

			auto& cc = entity.AddComponent<CameraComponent>();
			cc.Primary = isPrimary;
			cc.Camera.m_ProjectionType = CameraSettings::ProjectionType::Orthographic;
			cc.Camera.m_OrthographicZoom = zoom;
			cc.Camera.m_OrthographicNearClip = -10.0f;
			cc.Camera.m_OrthographicFarClip = 100.0f;

			auto& alc = entity.AddComponent<AudioListenerComponent>();
			alc.Active = isPrimary;

			ScriptBindingContext& bindings = ScriptEngine::GetBindingContext();
			return NewUserdataOf(bindings, "Entity", entity);
		}

		ScriptValue CreateBox2DImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			if (count < 5)
				throw std::logic_error("ecs:CreateBox2D expects at least (name, x, y, w, h)");

			Scene* activeScene = ScriptEngine::GetActiveScene();
			if (!activeScene)
				throw std::logic_error("ecs:CreateBox2D requires an active scene");

			std::string name = "Box2D";
			args[0].AsString(&name);
			double x = 0, y = 0, w = 1, h = 1;
			args[1].AsNumber(&x);
			args[2].AsNumber(&y);
			args[3].AsNumber(&w);
			args[4].AsNumber(&h);

			bool isDynamic = false;
			if (count >= 6 && args[5].IsBoolean()) args[5].AsBool(&isDynamic);

			glm::vec4 col { 1.0f, 1.0f, 1.0f, 1.0f };
			if (count >= 7 && args[6].IsString())
			{
				std::string hex;
				args[6].AsString(&hex);
				col = ParseHexColor4(hex, col);
			}

			bool isSensor = false;
			if (count >= 8 && args[7].IsBoolean()) args[7].AsBool(&isSensor);

			auto createFn = [&]() -> Entity
			{
				Entity entity = Entity::CreateEntity(activeScene, name);
				entity.AddComponent<TransformComponent>(
					glm::vec3{ static_cast<float>(x), static_cast<float>(y), 0.0f },
					glm::vec3{ 0.0f },
					glm::vec3{ static_cast<float>(w), static_cast<float>(h), 1.0f });

				entity.AddComponent<SpriteComponent>(col);

				auto& rb = entity.AddComponent<RigidBody2DComponent>();
				rb.Type = isDynamic ? RigidBody2DComponent::BodyType::Dynamic : RigidBody2DComponent::BodyType::Static;
				rb.FixedRotation = isDynamic;

				auto& bc = entity.AddComponent<BoxCollider2DComponent>();
				bc.Size = { 0.5f, 0.5f };
				bc.IsSensor = isSensor;

				activeScene->EnsurePhysicsBody(entity);
				return entity;
			};

			Entity entity;
			if (activeScene->IsActive() && activeScene->IsInsideScriptCallback())
			{
				Scene::ScriptWriteScope scope(*activeScene);
				entity = createFn();
			}
			else
			{
				entity = createFn();
			}

			ScriptBindingContext& bindings = ScriptEngine::GetBindingContext();
			return NewUserdataOf(bindings, "Entity", entity);
		}

		ScriptValue CreateTilemapImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			Scene* activeScene = ScriptEngine::GetActiveScene();
			if (!activeScene)
				throw std::logic_error("ecs:CreateTilemap requires an active scene");

			std::string name = "Tilemap";
			if (count >= 1 && args[0].IsString()) args[0].AsString(&name);

			float cellW = 1.0f, cellH = 1.0f;
			if (count >= 2 && args[1].IsNumber()) { double v; args[1].AsNumber(&v); cellW = static_cast<float>(v); }
			if (count >= 3 && args[2].IsNumber()) { double v; args[2].AsNumber(&v); cellH = static_cast<float>(v); }

			uint32_t cols = 16, rows = 16;
			if (count >= 4 && args[3].IsNumber()) { double v; args[3].AsNumber(&v); cols = static_cast<uint32_t>(v); }
			if (count >= 5 && args[4].IsNumber()) { double v; args[4].AsNumber(&v); rows = static_cast<uint32_t>(v); }

			std::string atlasPath = "";
			if (count >= 6 && args[5].IsString()) args[5].AsString(&atlasPath);

			bool generateCollision = true;
			if (count >= 7 && args[6].IsBoolean()) args[6].AsBool(&generateCollision);

			Entity entity = Entity::CreateEntity(activeScene, name);
			entity.AddComponent<TransformComponent>(glm::vec3{ 0.0f });

			auto& tmc = entity.AddComponent<TilemapComponent>();
			tmc.CellSize = glm::vec2(cellW, cellH);
			tmc.GenerateCollision = generateCollision;

			std::string tmVirtualPath = "tilemaps/" + name + ".wtilemap";
			auto tm = std::make_shared<Tilemap>(name, cols, rows, atlasPath);
			tm->SetCellSize(glm::vec2(cellW, cellH));
			Tilemap::RegisterInCache(tmVirtualPath, tm);
			tmc.Tilemap = AssetRef::FromPath(tmVirtualPath);

			ScriptBindingContext& bindings = ScriptEngine::GetBindingContext();
			return NewUserdataOf(bindings, "Entity", entity);
		}

		ScriptValue CreateLight2DImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			Scene* activeScene = ScriptEngine::GetActiveScene();
			if (!activeScene)
				throw std::logic_error("ecs:CreateLight2D requires an active scene");

			std::string name = "Light2D";
			if (count >= 1 && args[0].IsString()) args[0].AsString(&name);

			std::string typeStr = "point";
			if (count >= 2 && args[1].IsString()) args[1].AsString(&typeStr);

			glm::vec4 col { 1.0f, 1.0f, 1.0f, 1.0f };
			if (count >= 3 && args[2].IsString())
			{
				std::string hex;
				args[2].AsString(&hex);
				col = ParseHexColor4(hex, col);
			}

			float intensity = 1.0f;
			if (count >= 4 && args[3].IsNumber()) { double v; args[3].AsNumber(&v); intensity = static_cast<float>(v); }

			float radius = 5.0f;
			if (count >= 5 && args[4].IsNumber()) { double v; args[4].AsNumber(&v); radius = static_cast<float>(v); }

			float x = 0.0f, y = 0.0f;
			if (count >= 6 && args[5].IsNumber()) { double v; args[5].AsNumber(&v); x = static_cast<float>(v); }
			if (count >= 7 && args[6].IsNumber()) { double v; args[6].AsNumber(&v); y = static_cast<float>(v); }

			Entity entity = Entity::CreateEntity(activeScene, name);
			entity.AddComponent<TransformComponent>(glm::vec3{ x, y, 0.0f });

			if (typeStr == "global")
			{
				auto& gl = entity.AddComponent<GlobalLight2DComponent>();
				gl.Color = glm::vec3(col.r, col.g, col.b);
				gl.Intensity = intensity;
			}
			else
			{
				auto& pl = entity.AddComponent<PointLight2DComponent>();
				pl.Color = glm::vec3(col.r, col.g, col.b);
				pl.Intensity = intensity;
				pl.OuterRadius = radius;
				pl.InnerRadius = radius * 0.1f;
			}

			ScriptBindingContext& bindings = ScriptEngine::GetBindingContext();
			return NewUserdataOf(bindings, "Entity", entity);
		}

		static uint8_t ParseWhiteboxShape(const std::string& shapeStr)
		{
			std::string lower = shapeStr;
			for (char& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
			if (lower == "cylinder" || lower == "1") return 1;
			if (lower == "sphere" || lower == "2") return 2;
			if (lower == "stairs" || lower == "3") return 3;
			if (lower == "wedge" || lower == "ramp" || lower == "4") return 4;
			if (lower == "arch" || lower == "5") return 5;
			return 0; // Box
		}

		ScriptValue CreateWhiteboxImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			Scene* activeScene = ScriptEngine::GetActiveScene();
			if (!activeScene)
				throw std::logic_error("ecs:CreateWhitebox requires an active scene");

			std::string name = "Whitebox";
			if (count >= 1 && args[0].IsString()) args[0].AsString(&name);
			std::string shapeStr = "Box";
			if (count >= 2 && args[1].IsString()) args[1].AsString(&shapeStr);

			float x = 0.0f, y = 0.0f, z = 0.0f;
			float sx = 2.0f, sy = 2.0f, sz = 2.0f;
			if (count >= 3 && args[2].IsNumber()) { double v; args[2].AsNumber(&v); x = static_cast<float>(v); }
			if (count >= 4 && args[3].IsNumber()) { double v; args[3].AsNumber(&v); y = static_cast<float>(v); }
			if (count >= 5 && args[4].IsNumber()) { double v; args[4].AsNumber(&v); z = static_cast<float>(v); }
			if (count >= 6 && args[5].IsNumber()) { double v; args[5].AsNumber(&v); sx = static_cast<float>(v); }
			if (count >= 7 && args[6].IsNumber()) { double v; args[6].AsNumber(&v); sy = static_cast<float>(v); }
			if (count >= 8 && args[7].IsNumber()) { double v; args[7].AsNumber(&v); sz = static_cast<float>(v); }

			glm::vec4 col { 0.72f, 0.75f, 0.80f, 1.0f };
			if (count >= 9 && args[8].IsString())
			{
				std::string hex;
				args[8].AsString(&hex);
				col = ParseHexColor4(hex, col);
			}
			bool addCollider = true;
			if (count >= 10 && args[9].IsBoolean())
				args[9].AsBool(&addCollider);

			auto createFn = [&]() -> Entity
			{
				Entity entity = Entity::CreateEntity(activeScene, name);
				entity.AddComponent<TransformComponent>(glm::vec3{ x, y, z });
				auto& wb = entity.AddComponent<WhiteboxComponent>();
				wb.Shape = ParseWhiteboxShape(shapeStr);
				wb.Dimensions = glm::vec3(std::max(0.1f, sx), std::max(0.1f, sy), std::max(0.1f, sz));
				wb.GenerateCollision = addCollider ? 1 : 0;

				auto& mr = entity.AddComponent<MeshRendererComponent>();
				mr.Color = col;

				if (addCollider)
				{
					auto& rb = entity.AddComponent<RigidBody3DComponent>();
					rb.Type = RigidBody3DComponent::MotionType::Static;
					auto& bc = entity.AddComponent<BoxCollider3DComponent>();
					bc.HalfExtents = wb.Dimensions * 0.5f;
				}
				return entity;
			};

			Entity entity;
			if (activeScene->IsActive() && activeScene->IsInsideScriptCallback())
			{
				Scene::ScriptWriteScope scope(*activeScene);
				entity = createFn();
			}
			else
			{
				entity = createFn();
			}

			ScriptBindingContext& bindings = ScriptEngine::GetBindingContext();
			return NewUserdataOf(bindings, "Entity", entity);
		}

		ScriptValue CreateSplineImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			Scene* activeScene = ScriptEngine::GetActiveScene();
			if (!activeScene)
				throw std::logic_error("ecs:CreateSpline requires an active scene");

			std::string name = "SplinePath";
			if (count >= 1 && args[0].IsString()) args[0].AsString(&name);
			bool closedLoop = false;
			if (count >= 2 && args[1].IsBoolean()) args[1].AsBool(&closedLoop);
			float roadWidth = 3.0f;
			if (count >= 3 && args[2].IsNumber()) { double v; args[2].AsNumber(&v); roadWidth = static_cast<float>(v); }

			auto createFn = [&]() -> Entity
			{
				Entity entity = Entity::CreateEntity(activeScene, name);
				entity.AddComponent<TransformComponent>(glm::vec3{ 0.0f });
				auto& sp = entity.AddComponent<SplineComponent>();
				sp.ClosedLoop = closedLoop ? 1 : 0;
				sp.RoadWidth = std::max(0.2f, roadWidth);
				return entity;
			};

			Entity entity;
			if (activeScene->IsActive() && activeScene->IsInsideScriptCallback())
			{
				Scene::ScriptWriteScope scope(*activeScene);
				entity = createFn();
			}
			else
			{
				entity = createFn();
			}

			ScriptBindingContext& bindings = ScriptEngine::GetBindingContext();
			return NewUserdataOf(bindings, "Entity", entity);
		}

		ScriptValue CreateCharacter2DImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			Scene* activeScene = ScriptEngine::GetActiveScene();
			if (!activeScene)
				throw std::logic_error("ecs:CreateCharacter2D requires an active scene");

			std::string name = "Player2D";
			if (count >= 1 && args[0].IsString()) args[0].AsString(&name);
			std::string texPath;
			if (count >= 2 && args[1].IsString()) args[1].AsString(&texPath);
			float x = 0.0f, y = 0.0f, w = 1.0f, h = 1.0f;
			if (count >= 3 && args[2].IsNumber()) { double v; args[2].AsNumber(&v); x = static_cast<float>(v); }
			if (count >= 4 && args[3].IsNumber()) { double v; args[3].AsNumber(&v); y = static_cast<float>(v); }
			if (count >= 5 && args[4].IsNumber()) { double v; args[4].AsNumber(&v); w = static_cast<float>(v); }
			if (count >= 6 && args[5].IsNumber()) { double v; args[5].AsNumber(&v); h = static_cast<float>(v); }

			auto createFn = [&]() -> Entity
			{
				Entity entity = Entity::CreateEntity(activeScene, name);
				entity.AddComponent<TransformComponent>(glm::vec3{ x, y, 0.0f }, glm::vec3{ 0.0f }, glm::vec3{ w, h, 1.0f });
				auto& sp = entity.AddComponent<SpriteComponent>();
				if (!texPath.empty()) sp.Texture = AssetRef::FromPath(texPath);
				sp.OrderInLayer = 10;

				auto& rb = entity.AddComponent<RigidBody2DComponent>();
				rb.Type = RigidBody2DComponent::BodyType::Dynamic;
				rb.FixedRotation = true;

				auto& bc = entity.AddComponent<BoxCollider2DComponent>();
				bc.Size = { 0.45f, 0.45f };

				entity.AddComponent<HealthComponent>();
				activeScene->EnsurePhysicsBody(entity);
				return entity;
			};

			Entity entity;
			if (activeScene->IsActive() && activeScene->IsInsideScriptCallback())
			{
				Scene::ScriptWriteScope scope(*activeScene);
				entity = createFn();
			}
			else
			{
				entity = createFn();
			}

			ScriptBindingContext& bindings = ScriptEngine::GetBindingContext();
			return NewUserdataOf(bindings, "Entity", entity);
		}

		ScriptValue CreateCharacter3DImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			Scene* activeScene = ScriptEngine::GetActiveScene();
			if (!activeScene)
				throw std::logic_error("ecs:CreateCharacter3D requires an active scene");

			std::string name = "Player3D";
			if (count >= 1 && args[0].IsString()) args[0].AsString(&name);
			float x = 0.0f, y = 1.0f, z = 0.0f;
			float radius = 0.4f, height = 1.8f;
			if (count >= 2 && args[1].IsNumber()) { double v; args[1].AsNumber(&v); x = static_cast<float>(v); }
			if (count >= 3 && args[2].IsNumber()) { double v; args[2].AsNumber(&v); y = static_cast<float>(v); }
			if (count >= 4 && args[3].IsNumber()) { double v; args[3].AsNumber(&v); z = static_cast<float>(v); }
			if (count >= 5 && args[4].IsNumber()) { double v; args[4].AsNumber(&v); radius = static_cast<float>(v); }
			if (count >= 6 && args[5].IsNumber()) { double v; args[5].AsNumber(&v); height = static_cast<float>(v); }

			glm::vec4 col { 0.25f, 0.65f, 0.95f, 1.0f };
			if (count >= 7 && args[6].IsString())
			{
				std::string hex;
				args[6].AsString(&hex);
				col = ParseHexColor4(hex, col);
			}

			auto createFn = [&]() -> Entity
			{
				Entity entity = Entity::CreateEntity(activeScene, name);
				entity.AddComponent<TransformComponent>(glm::vec3{ x, y, z });
				auto& mr = entity.AddComponent<MeshRendererComponent>();
				mr.Primitive = MeshRendererComponent::PrimitiveShape::Cube;
				mr.Color = col;

				entity.AddComponent<CharacterControllerComponent>();

				auto& cc = entity.AddComponent<CapsuleCollider3DComponent>();
				cc.Radius = std::max(0.1f, radius);
				cc.HalfHeight = std::max(0.1f, (std::max(0.5f, height) - 2.0f * cc.Radius) * 0.5f);

				entity.AddComponent<HealthComponent>();
				return entity;
			};

			Entity entity;
			if (activeScene->IsActive() && activeScene->IsInsideScriptCallback())
			{
				Scene::ScriptWriteScope scope(*activeScene);
				entity = createFn();
			}
			else
			{
				entity = createFn();
			}

			ScriptBindingContext& bindings = ScriptEngine::GetBindingContext();
			return NewUserdataOf(bindings, "Entity", entity);
		}

		static std::shared_ptr<Tilemap> GetTilemapFromEntityArg(const ScriptValue& val, TilemapComponent** outComp = nullptr)
		{
			Scene* scene = ScriptEngine::GetActiveScene();
			if (!scene) return nullptr;

			entt::entity ent = entt::null;
			if (val.IsNumber())
			{
				double num = 0.0;
				val.AsNumber(&num);
				ent = static_cast<entt::entity>(static_cast<uint32_t>(num));
			}
			else
			{
				ScriptBindingContext& context = ScriptEngine::GetBindingContext();
				Entity* entityPtr = nullptr;
				if (context.Unwrap<Entity>("Entity", val, &entityPtr) && entityPtr && entityPtr->IsValid())
				{
					ent = static_cast<entt::entity>(*entityPtr);
				}
			}

			if (ent == entt::null) return nullptr;
			auto& reg = const_cast<entt::registry&>(static_cast<const Scene*>(scene)->GetRegistry());
			if (!reg.valid(ent)) return nullptr;

			auto* tmc = reg.try_get<TilemapComponent>(ent);
			if (!tmc) return nullptr;
			if (outComp) *outComp = tmc;

			if (!tmc->Tilemap.HasPath()) return nullptr;
			const std::string& path = StringPool::Get().PathOf(tmc->Tilemap.Path);
			if (path.empty()) return nullptr;

			return Tilemap::GetOrLoad(path);
		}

		ScriptValue TilemapSetTileImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			if (count < 4) throw std::logic_error("Tilemap.SetTile expects (entity, x, y, tileId, solid?)");
			auto tm = GetTilemapFromEntityArg(args[0]);
			if (!tm) return ScriptValue::Boolean(false);

			double x = 0, y = 0, tid = 0;
			args[1].AsNumber(&x);
			args[2].AsNumber(&y);
			args[3].AsNumber(&tid);
			tm->SetTile(static_cast<uint32_t>(x), static_cast<uint32_t>(y), static_cast<uint16_t>(tid));

			if (count >= 5 && args[4].IsBoolean())
			{
				bool solid = false;
				args[4].AsBool(&solid);
				tm->SetSolid(static_cast<uint32_t>(x), static_cast<uint32_t>(y), solid);
			}
			return ScriptValue::Boolean(true);
		}

		ScriptValue TilemapFillImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			if (count < 6) throw std::logic_error("Tilemap.Fill expects (entity, x0, y0, x1, y1, tileId, solid?)");
			auto tm = GetTilemapFromEntityArg(args[0]);
			if (!tm) return ScriptValue::Boolean(false);

			double x0 = 0, y0 = 0, x1 = 0, y1 = 0, tid = 0;
			args[1].AsNumber(&x0);
			args[2].AsNumber(&y0);
			args[3].AsNumber(&x1);
			args[4].AsNumber(&y1);
			args[5].AsNumber(&tid);

			bool solid = false;
			if (count >= 7 && args[6].IsBoolean()) args[6].AsBool(&solid);

			tm->FillRect(static_cast<uint32_t>(x0), static_cast<uint32_t>(y0),
				static_cast<uint32_t>(x1), static_cast<uint32_t>(y1),
				static_cast<uint16_t>(tid), solid);
			return ScriptValue::Boolean(true);
		}

		ScriptValue TilemapClearImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			if (count < 1) throw std::logic_error("Tilemap.Clear expects (entity)");
			auto tm = GetTilemapFromEntityArg(args[0]);
			if (!tm) return ScriptValue::Boolean(false);
			tm->Clear();
			return ScriptValue::Boolean(true);
		}

		ScriptValue TilemapGetTileImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			if (count < 3) throw std::logic_error("Tilemap.GetTile expects (entity, x, y)");
			auto tm = GetTilemapFromEntityArg(args[0]);
			if (!tm) return ScriptValue::Number(0.0);
			double x = 0, y = 0;
			args[1].AsNumber(&x);
			args[2].AsNumber(&y);
			return ScriptValue::Number(static_cast<double>(tm->GetTile(static_cast<uint32_t>(x), static_cast<uint32_t>(y))));
		}

		ScriptValue TilemapSetSolidImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			if (count < 4) throw std::logic_error("Tilemap.SetSolid expects (entity, x, y, solid)");
			auto tm = GetTilemapFromEntityArg(args[0]);
			if (!tm) return ScriptValue::Boolean(false);
			double x = 0, y = 0;
			args[1].AsNumber(&x);
			args[2].AsNumber(&y);
			bool solid = false;
			args[3].AsBool(&solid);
			tm->SetSolid(static_cast<uint32_t>(x), static_cast<uint32_t>(y), solid);
			return ScriptValue::Boolean(true);
		}

		ScriptValue TilemapIsSolidImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			if (count < 3) throw std::logic_error("Tilemap.IsSolid expects (entity, x, y)");
			auto tm = GetTilemapFromEntityArg(args[0]);
			if (!tm) return ScriptValue::Boolean(false);
			double x = 0, y = 0;
			args[1].AsNumber(&x);
			args[2].AsNumber(&y);
			return ScriptValue::Boolean(tm->IsSolid(static_cast<uint32_t>(x), static_cast<uint32_t>(y)));
		}

		ScriptValue TilemapSaveAssetImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			if (count < 2) throw std::logic_error("Tilemap.SaveAsset expects (entity, filepath)");
			TilemapComponent* comp = nullptr;
			auto tm = GetTilemapFromEntityArg(args[0], &comp);
			if (!tm || !comp) return ScriptValue::Boolean(false);
			std::string savePath;
			args[1].AsString(&savePath);
			if (savePath.empty()) return ScriptValue::Boolean(false);

			std::filesystem::path fullPath = savePath;
			if (!fullPath.is_absolute()) fullPath = World::Paths::AssetRoot() / savePath;
			bool ok = tm->SaveToFile(fullPath.string());
			if (ok)
			{
				Tilemap::RegisterInCache(savePath, tm);
				comp->Tilemap = AssetRef::FromPath(savePath);
			}
			return ScriptValue::Boolean(ok);
		}

		ScriptValue CreateRawEntityImpl(const ScriptValue*, std::size_t)
		{
			ScriptBindingContext& bindings = ScriptEngine::GetBindingContext();
			Scene* activeScene = ScriptEngine::GetActiveScene();
			if (!activeScene)
				throw std::logic_error("ecs:CreateRawEntity requires an active scene");

			Entity entity = activeScene->CreateRawEntity();
			return NewUserdataOf(bindings, "Entity", entity);
		}

		ScriptValue FindByTagImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			if (count < 1)
				throw std::logic_error("ecs:FindByTag expects (tag: string)");
			Scene* scene = ScriptEngine::GetActiveScene();
			if (!scene)
				return ScriptValue::Nil();

			std::string tag;
			args[0].AsString(&tag);
			if (tag.empty())
				return ScriptValue::Nil();

			NameId tagId = StringPool::Get().InternName(tag);
			const auto& reg = static_cast<const Scene*>(scene)->GetRegistry();
			for (auto ent : reg.view<TagComponent>())
			{
				if (reg.get<TagComponent>(ent).Tag == tagId)
				{
					Entity entity(scene, ent);
					ScriptBindingContext& bindings = ScriptEngine::GetBindingContext();
					return NewUserdataOf(bindings, "Entity", entity);
				}
			}
			return ScriptValue::Nil();
		}

		ScriptValue FindAllByTagImpl(const ScriptValue* args, std::size_t count)
		{
			NormalizeArgs(args, count);
			if (count < 1)
				throw std::logic_error("ecs:FindAllByTag expects (tag: string)");
			Scene* scene = ScriptEngine::GetActiveScene();
			ScriptTableRef result = ScriptEngine::GetState().CreateTable();
			if (!scene)
				return result.ToValue();

			std::string tag;
			args[0].AsString(&tag);
			if (tag.empty())
				return result.ToValue();

			NameId tagId = StringPool::Get().InternName(tag);
			ScriptBindingContext& bindings = ScriptEngine::GetBindingContext();
			const auto& reg = static_cast<const Scene*>(scene)->GetRegistry();
			int arrIdx = 1;
			for (auto ent : reg.view<TagComponent>())
			{
				if (reg.get<TagComponent>(ent).Tag == tagId)
				{
					Entity entity(scene, ent);
					result.SetArrayElement(arrIdx++, NewUserdataOf(bindings, "Entity", entity));
				}
			}
			return result.ToValue();
		}

		// -------------------------------------------------------------------------
		// -------------------------------------------------------------------------
		ScriptValue DestroyEntityImpl(const ScriptValue* args, std::size_t count)
		{
			ScriptBindingContext& bindings = ScriptEngine::GetBindingContext();
			std::size_t startIndex = 0;
			if (count >= 1 && args[0].IsTable())
			{
				startIndex = 1;
			}

			if (count <= startIndex)
				throw std::logic_error("ecs:DestroyEntity expects an Entity argument");

			Entity* entity = nullptr;
			if (!bindings.Unwrap<Entity>("Entity", args[startIndex], &entity) || !entity)
				throw std::logic_error("ecs:DestroyEntity expects an Entity userdata");

			if (!entity->IsValid())
				return ScriptValue::Nil();

			Scene* activeScene = ScriptEngine::GetActiveScene();
			Scene* scene = entity->GetScene() ? entity->GetScene() : activeScene;
			if (!scene)
				throw std::logic_error("ecs:DestroyEntity requires an active scene");

			ScriptTaskScheduler::CancelEntityTasks(*entity);
			scene->DestroyEntity(*entity);
			return ScriptValue::Nil();
		}

		// -------------------------------------------------------------------------
		// -------------------------------------------------------------------------
		ScriptValue EntityCountImpl(const ScriptValue*, std::size_t)
		{
			Scene* activeScene = ScriptEngine::GetActiveScene();
			if (!activeScene)
				throw std::logic_error("ecs:EntityCount requires an active scene");

			double entityCount = 0.0;
			const auto& registry = static_cast<const Scene*>(activeScene)->GetRegistry();
			const auto* entityStorage = registry.storage<entt::entity>();
			if (entityStorage)
			{
				for (auto it = entityStorage->begin(); it != entityStorage->end(); ++it)
				{
					entt::entity entity = *it;
					if (registry.valid(entity) && !activeScene->IsPendingDestroy(entity))
						entityCount += 1.0;
				}
			}

			return ScriptValue::Number(entityCount);
		}

		// -------------------------------------------------------------------------
		//
		//
		//
		constexpr const char* kPhysicsEventSystemName = "lua-physics-events";
		constexpr std::uint64_t kPhysicsEventHandleBase = 1ull << 40;

		struct PhysicsEventSubscription
		{
			std::uint64_t Id = 0;
			bool Trigger = false;             // false = ContactEvent,true = TriggerEvent
			ScriptFunctionRef Callback;
			ScriptScopeId OwnerScope = kInvalidScriptScope;
			std::string OwnerPath;
		};

		struct PhysicsEventDispatchState
		{
			Scene* OwnerScene = nullptr;
			std::vector<PhysicsEventSubscription> Subscriptions;
		};

		std::vector<std::weak_ptr<PhysicsEventDispatchState>>& PhysicsEventStates()
		{
			static std::vector<std::weak_ptr<PhysicsEventDispatchState>> states;
			return states;
		}

		std::uint64_t NextPhysicsEventHandle()
		{
			static std::uint64_t next = kPhysicsEventHandleBase;
			return ++next;
		}

		const char* ContactPhaseToLua(Physics::ContactPhase phase)
		{
			switch (phase)
			{
				case Physics::ContactPhase::Begin: return "Begin";
				case Physics::ContactPhase::Persist: return "Persist";
				case Physics::ContactPhase::End: return "End";
			}
			return "Begin";
		}

		ScriptValue BoxEntityForScene(Scene& scene, entt::entity handle)
		{
			ScriptBindingContext& bindings = ScriptEngine::GetBindingContext();
			return NewUserdataOf(bindings, "Entity", Entity(&scene, handle));
		}

		ScriptValue BoxVector3(const glm::vec3& value)
		{
			ScriptTableRef table = ScriptEngine::GetState().CreateTable();
			table.SetField("x", ScriptValue::Number(static_cast<double>(value.x)));
			table.SetField("y", ScriptValue::Number(static_cast<double>(value.y)));
			table.SetField("z", ScriptValue::Number(static_cast<double>(value.z)));
			return table.ToValue();
		}

		void ReportPhysicsCallbackError(const char* api, const std::string& error)
		{
			if (Log::GetCoreLogger())
				WLD_CORE_ERROR("[Luau ECS {}] callback error: {}", api, error);
		}

		void DispatchContactToLua(const ScriptFunctionRef& callback, ScriptScopeId ownerScope,
			const std::string& ownerPath, Scene& scene, const Physics::ContactEvent& event)
		{
			try
			{
				ScriptScopeManager::CallbackScopeGuard scopeGuard(ownerScope, ownerPath);
				ScriptTableRef payload = ScriptEngine::GetState().CreateTable();
				payload.SetField("a", BoxEntityForScene(scene, event.EntityA));
				payload.SetField("b", BoxEntityForScene(scene, event.EntityB));
				payload.SetField("phase", ScriptValue::String(ContactPhaseToLua(event.Phase)));
				payload.SetField("point", BoxVector3(event.Point));
				payload.SetField("normal", BoxVector3(event.Normal));
				payload.SetField("depth", ScriptValue::Number(static_cast<double>(event.PenetrationDepth)));
				if (event.PointCount > 0)
				{
					ScriptTableRef pointsTable = ScriptEngine::GetState().CreateTable();
					for (uint8_t i = 0; i < event.PointCount; ++i)
					{
						const auto& pt = event.Points[i];
						ScriptTableRef ptTable = ScriptEngine::GetState().CreateTable();
						ptTable.SetField("point", BoxVector3(pt.Position));
						ptTable.SetField("normal", BoxVector3(pt.Normal));
						ptTable.SetField("depth", ScriptValue::Number(static_cast<double>(pt.PenetrationDepth)));
						ptTable.SetField("colliderIndexA", ScriptValue::Number(pt.ColliderIndexA));
						ptTable.SetField("colliderIndexB", ScriptValue::Number(pt.ColliderIndexB));
						pointsTable.SetArrayElement(i + 1, ptTable.ToValue());
					}
					payload.SetField("points", pointsTable.ToValue());
				}

				const ScriptValue callArgs[] = { payload.ToValue() };
				ScriptValue result;
				std::string callError;
				if (!callback.Call(callArgs, 1, &result, &callError))
					ReportPhysicsCallbackError("OnContact", callError);
			}
			catch (const std::exception& error)
			{
				ReportPhysicsCallbackError("OnContact", error.what());
			}
			catch (...)
			{
				ReportPhysicsCallbackError("OnContact", "unknown exception");
			}
		}

		void DispatchTriggerToLua(const ScriptFunctionRef& callback, ScriptScopeId ownerScope,
			const std::string& ownerPath, Scene& scene, const Physics::TriggerEvent& event)
		{
			try
			{
				ScriptScopeManager::CallbackScopeGuard scopeGuard(ownerScope, ownerPath);
				ScriptTableRef payload = ScriptEngine::GetState().CreateTable();
				payload.SetField("sensor", BoxEntityForScene(scene, event.SensorEntity));
				payload.SetField("other", BoxEntityForScene(scene, event.OtherEntity));
				payload.SetField("phase", ScriptValue::String(ContactPhaseToLua(event.Phase)));

				const ScriptValue callArgs[] = { payload.ToValue() };
				ScriptValue result;
				std::string callError;
				if (!callback.Call(callArgs, 1, &result, &callError))
					ReportPhysicsCallbackError("OnTrigger", callError);
			}
			catch (const std::exception& error)
			{
				ReportPhysicsCallbackError("OnTrigger", error.what());
			}
			catch (...)
			{
				ReportPhysicsCallbackError("OnTrigger", "unknown exception");
			}
		}

		void DispatchPhysicsEventsToLua(Scene& scene, PhysicsEventDispatchState& state)
		{
			if (!ScriptEngine::IsInitialized())
				return;
			const std::vector<Physics::ContactEvent>& contacts = scene.GetContactEvents();
			const std::vector<Physics::TriggerEvent>& triggers = scene.GetTriggerEvents();
			if (state.Subscriptions.empty() || (contacts.empty() && triggers.empty()))
				return;

			struct Subscriber
			{
				ScriptFunctionRef Callback;
				bool Trigger = false;
				ScriptScopeId OwnerScope = kInvalidScriptScope;
				std::string OwnerPath;
			};
			std::vector<Subscriber> subscribers;
			subscribers.reserve(state.Subscriptions.size());
			for (const PhysicsEventSubscription& subscription : state.Subscriptions)
			{
				if (!subscription.Callback.IsValid())
					continue;
				subscribers.push_back({ subscription.Callback, subscription.Trigger, subscription.OwnerScope, subscription.OwnerPath });
			}

			for (const Physics::ContactEvent& event : contacts)
				for (const Subscriber& subscriber : subscribers)
					if (!subscriber.Trigger)
						DispatchContactToLua(subscriber.Callback, subscriber.OwnerScope, subscriber.OwnerPath, scene, event);

			for (const Physics::TriggerEvent& event : triggers)
				for (const Subscriber& subscriber : subscribers)
					if (subscriber.Trigger)
						DispatchTriggerToLua(subscriber.Callback, subscriber.OwnerScope, subscriber.OwnerPath, scene, event);
		}

		PhysicsEventDispatchState& EnsurePhysicsEventDispatch(Scene& scene)
		{
			std::vector<std::weak_ptr<PhysicsEventDispatchState>>& states = PhysicsEventStates();
			for (auto it = states.begin(); it != states.end();)
			{
				std::shared_ptr<PhysicsEventDispatchState> live = it->lock();
				if (!live)
				{
					it = states.erase(it);
					continue;
				}
				if (live->OwnerScene == &scene)
					return *live;
				++it;
			}

			std::shared_ptr<PhysicsEventDispatchState> state = std::make_shared<PhysicsEventDispatchState>();
			state->OwnerScene = &scene;
			if (!scene.HasFrameSystem(kPhysicsEventSystemName))
			{
				Scene* target = &scene;
				std::shared_ptr<PhysicsEventDispatchState> captured = state;
				scene.RegisterFrameSystem({
					kPhysicsEventSystemName,
					false,
					[target, captured](Timestep) { DispatchPhysicsEventsToLua(*target, *captured); },
					Gameplay::SystemPhase::Late,
					{}
				});
				scene.SetFrameSystemOwner(kPhysicsEventSystemName, "Lua:physics-events");
			}
			states.push_back(state);
			return *state;
		}

		bool RemovePhysicsEventSubscription(std::uint64_t handle)
		{
			if (handle < kPhysicsEventHandleBase)
				return false;
			for (const std::weak_ptr<PhysicsEventDispatchState>& weak : PhysicsEventStates())
			{
				std::shared_ptr<PhysicsEventDispatchState> state = weak.lock();
				if (!state)
					continue;
				const auto found = std::remove_if(state->Subscriptions.begin(), state->Subscriptions.end(),
					[handle](const PhysicsEventSubscription& subscription) { return subscription.Id == handle; });
				if (found == state->Subscriptions.end())
					continue;
				state->Subscriptions.erase(found, state->Subscriptions.end());
				return true;
			}
			return false;
		}

		void UnregisterPhysicsSubscriptionByHandle(std::uint64_t handle)
		{
			(void)RemovePhysicsEventSubscription(handle);
		}

		ScriptValue SubscribePhysicsEventsImpl(const ScriptValue* args, std::size_t count, bool trigger, const char* api)
		{
			std::size_t startIndex = 0;
			if (count >= 1 && args[0].IsTable())
				startIndex = 1;

			if (count <= startIndex)
				throw std::logic_error(std::string(api) + " expects (fn)");

			ScriptFunctionRef fn;
			if (!args[startIndex].AsFunction(&fn) || !fn.IsValid())
				throw std::logic_error(std::string(api) + ": callback must be a valid function");

			Scene* activeScene = ScriptEngine::GetActiveScene();
			if (!activeScene)
				throw std::logic_error(std::string(api) + " requires an active scene");

			PhysicsEventDispatchState& state = EnsurePhysicsEventDispatch(*activeScene);
			const std::uint64_t handle = NextPhysicsEventHandle();
			const ScriptScopeId ownerScope = ScriptScopeManager::CurrentLoadingScope();
			const std::string ownerPath = ScriptScopeManager::CurrentLoadingPath();
			state.Subscriptions.push_back({ handle, trigger, fn, ownerScope, ownerPath });
			ScriptEngine::NoteScriptExternalSubscription(handle, &UnregisterPhysicsSubscriptionByHandle);
			return ScriptValue::Number(static_cast<double>(handle));
		}

		ScriptValue OnContactImpl(const ScriptValue* args, std::size_t count)
		{
			return SubscribePhysicsEventsImpl(args, count, false, "ecs:OnContact");
		}

		ScriptValue OnTriggerImpl(const ScriptValue* args, std::size_t count)
		{
			return SubscribePhysicsEventsImpl(args, count, true, "ecs:OnTrigger");
		}

		// ---- Animation Events (ecs:OnAnimationEvent) ----
		struct AnimationEventSubscription
		{
			std::uint64_t Id = 0;
			ScriptFunctionRef Callback;
			ScriptScopeId OwnerScope = kInvalidScriptScope;
			std::string OwnerPath;
		};

		struct AnimationEventDispatchState
		{
			Scene* OwnerScene = nullptr;
			std::vector<AnimationEventSubscription> Subscriptions;
		};

		constexpr const char* kAnimationEventSystemName = "lua-animation-events";
		constexpr std::uint64_t kAnimationEventHandleBase = 0x20000000;

		std::vector<std::weak_ptr<AnimationEventDispatchState>>& AnimationEventStates()
		{
			static std::vector<std::weak_ptr<AnimationEventDispatchState>> states;
			return states;
		}

		std::uint64_t NextAnimationEventHandle()
		{
			static std::uint64_t next = kAnimationEventHandleBase;
			return ++next;
		}

		void DispatchAnimationEventToLua(const ScriptFunctionRef& callback, ScriptScopeId ownerScope,
			const std::string& ownerPath, Scene& scene, const Animation::AnimationEvent& event)
		{
			try
			{
				ScriptScopeManager::CallbackScopeGuard scopeGuard(ownerScope, ownerPath);
				ScriptTableRef payload = ScriptEngine::GetState().CreateTable();
				payload.SetField("entity", BoxEntityForScene(scene, event.Entity));
				payload.SetField("tag", ScriptValue::String(event.EventTag));
				payload.SetField("frame", ScriptValue::Number(static_cast<double>(event.FrameIndex)));

				const ScriptValue callArgs[] = { payload.ToValue() };
				std::string callError;
				ScriptValue result;
				if (!callback.Call(callArgs, 1, &result, &callError))
				{
					if (Log::GetCoreLogger())
						WLD_CORE_ERROR("[Luau ECS OnAnimationEvent] callback error: {}", callError);
				}
			}
			catch (const std::exception& error)
			{
				if (Log::GetCoreLogger())
					WLD_CORE_ERROR("[Luau ECS OnAnimationEvent] error: {}", error.what());
			}
			catch (...)
			{
			}
		}

		void DispatchAnimationEventsToLua(Scene& scene, AnimationEventDispatchState& state)
		{
			if (!ScriptEngine::IsInitialized())
				return;
			const std::vector<Animation::AnimationEvent>& animEvents = scene.GetAnimationEvents();
			if (state.Subscriptions.empty() || animEvents.empty())
				return;

			struct AnimSubscriber
			{
				ScriptFunctionRef Callback;
				ScriptScopeId OwnerScope = kInvalidScriptScope;
				std::string OwnerPath;
			};
			std::vector<AnimSubscriber> subscribers;
			subscribers.reserve(state.Subscriptions.size());
			for (const auto& sub : state.Subscriptions)
				if (sub.Callback.IsValid())
					subscribers.push_back({ sub.Callback, sub.OwnerScope, sub.OwnerPath });

			for (const Animation::AnimationEvent& event : animEvents)
				for (const AnimSubscriber& sub : subscribers)
					DispatchAnimationEventToLua(sub.Callback, sub.OwnerScope, sub.OwnerPath, scene, event);
		}

		AnimationEventDispatchState& EnsureAnimationEventDispatch(Scene& scene)
		{
			std::vector<std::weak_ptr<AnimationEventDispatchState>>& states = AnimationEventStates();
			for (auto it = states.begin(); it != states.end();)
			{
				std::shared_ptr<AnimationEventDispatchState> live = it->lock();
				if (!live)
				{
					it = states.erase(it);
					continue;
				}
				if (live->OwnerScene == &scene)
					return *live;
				++it;
			}

			std::shared_ptr<AnimationEventDispatchState> state = std::make_shared<AnimationEventDispatchState>();
			state->OwnerScene = &scene;
			if (!scene.HasFrameSystem(kAnimationEventSystemName))
			{
				Scene* target = &scene;
				std::shared_ptr<AnimationEventDispatchState> captured = state;
				scene.RegisterFrameSystem({
					kAnimationEventSystemName,
					false,
					[target, captured](Timestep) { DispatchAnimationEventsToLua(*target, *captured); },
					Gameplay::SystemPhase::Late,
					{}
				});
				scene.SetFrameSystemOwner(kAnimationEventSystemName, "Lua:animation-events");
			}
			states.push_back(state);
			return *state;
		}

		bool RemoveAnimationEventSubscription(std::uint64_t handle)
		{
			if (handle < kAnimationEventHandleBase)
				return false;
			for (const std::weak_ptr<AnimationEventDispatchState>& weak : AnimationEventStates())
			{
				std::shared_ptr<AnimationEventDispatchState> state = weak.lock();
				if (!state)
					continue;
				const auto found = std::remove_if(state->Subscriptions.begin(), state->Subscriptions.end(),
					[handle](const AnimationEventSubscription& sub) { return sub.Id == handle; });
				if (found == state->Subscriptions.end())
					continue;
				state->Subscriptions.erase(found, state->Subscriptions.end());
				return true;
			}
			return false;
		}

		void UnregisterAnimationSubscriptionByHandle(std::uint64_t handle)
		{
			(void)RemoveAnimationEventSubscription(handle);
		}

		ScriptValue OnAnimationEventImpl(const ScriptValue* args, std::size_t count)
		{
			std::size_t startIndex = 0;
			if (count >= 1 && args[0].IsTable())
				startIndex = 1;
			if (count <= startIndex)
				throw std::logic_error("ecs:OnAnimationEvent expects (fn)");

			ScriptFunctionRef fn;
			if (!args[startIndex].AsFunction(&fn) || !fn.IsValid())
				throw std::logic_error("ecs:OnAnimationEvent: callback must be a valid function");

			Scene* activeScene = ScriptEngine::GetActiveScene();
			if (!activeScene)
				throw std::logic_error("ecs:OnAnimationEvent requires an active scene");

			AnimationEventDispatchState& state = EnsureAnimationEventDispatch(*activeScene);
			const std::uint64_t handle = NextAnimationEventHandle();
			const ScriptScopeId ownerScope = ScriptScopeManager::CurrentLoadingScope();
			const std::string ownerPath = ScriptScopeManager::CurrentLoadingPath();
			state.Subscriptions.push_back({ handle, fn, ownerScope, ownerPath });
			ScriptEngine::NoteScriptExternalSubscription(handle, &UnregisterAnimationSubscriptionByHandle);
			return ScriptValue::Number(static_cast<double>(handle));
		}


		// -------------------------------------------------------------------------
		// -------------------------------------------------------------------------
		ScriptValue OnAddImpl(const ScriptValue* args, std::size_t count)
		{
			std::size_t startIndex = 0;
			if (count >= 1 && args[0].IsTable())
			{
				startIndex = 1;
			}

			std::size_t remaining = count - startIndex;
			if (remaining < 2)
				throw std::logic_error("ecs:OnAdd expects (componentName, callbackFn)");

			std::string compName;
			if (!args[startIndex].AsString(&compName) || compName.empty())
				throw std::logic_error("ecs:OnAdd: component name must be a non-empty string");

			ScriptFunctionRef fn;
			if (!args[startIndex + 1].AsFunction(&fn) || !fn.IsValid())
				throw std::logic_error("ecs:OnAdd: callback must be a valid function");

			Scene* activeScene = ScriptEngine::GetActiveScene();
			if (!activeScene)
				throw std::logic_error("ecs:OnAdd requires an active scene");

			auto& schemaRegistry = activeScene->GetContext().Schemas();
			const Schema::TypeSchema* schema = FindComponentSchema(schemaRegistry, compName);
			if (!schema)
				throw std::logic_error("ecs:OnAdd: '" + compName + "' is not a registered component type");

			const entt::id_type componentId = schema->Storage->ComponentId;
			const ScriptScopeId ownerScope = ScriptScopeManager::CurrentLoadingScope();
			const std::string ownerPath = ScriptScopeManager::CurrentLoadingPath();
			const uint64_t handle = activeScene->AddComponentObserver(
				componentId,
				[fn, compName, ownerScope, ownerPath](Entity entity)
				{
					if (!entity.IsValid())
						return;

					ScriptScopeManager::CallbackScopeGuard scopeGuard(ownerScope, ownerPath);
					ScriptBindingContext& context = ScriptEngine::GetBindingContext();
					const ScriptValue callArgs[] = { NewUserdataOf(context, "Entity", entity) };
					ScriptValue result;
					std::string callError;
					if (!fn.Call(callArgs, 1, &result, &callError))
					{
						if (Log::GetCoreLogger())
							WLD_CORE_ERROR("[Luau ECS OnAdd('{}')] callback error: {}", compName, callError);
					}
				},
				nullptr);

			ScriptEngine::NoteScriptComponentObserver(handle);
			return ScriptValue::Number(static_cast<double>(handle));
		}

		// -------------------------------------------------------------------------
		// -------------------------------------------------------------------------
		ScriptValue OnRemoveImpl(const ScriptValue* args, std::size_t count)
		{
			std::size_t startIndex = 0;
			if (count >= 1 && args[0].IsTable())
			{
				startIndex = 1;
			}

			std::size_t remaining = count - startIndex;
			if (remaining < 2)
				throw std::logic_error("ecs:OnRemove expects (componentName, callbackFn)");

			std::string compName;
			if (!args[startIndex].AsString(&compName) || compName.empty())
				throw std::logic_error("ecs:OnRemove: component name must be a non-empty string");

			ScriptFunctionRef fn;
			if (!args[startIndex + 1].AsFunction(&fn) || !fn.IsValid())
				throw std::logic_error("ecs:OnRemove: callback must be a valid function");

			Scene* activeScene = ScriptEngine::GetActiveScene();
			if (!activeScene)
				throw std::logic_error("ecs:OnRemove requires an active scene");

			auto& schemaRegistry = activeScene->GetContext().Schemas();
			const Schema::TypeSchema* schema = FindComponentSchema(schemaRegistry, compName);
			if (!schema)
				throw std::logic_error("ecs:OnRemove: '" + compName + "' is not a registered component type");

			const entt::id_type componentId = schema->Storage->ComponentId;
			const ScriptScopeId ownerScope = ScriptScopeManager::CurrentLoadingScope();
			const std::string ownerPath = ScriptScopeManager::CurrentLoadingPath();
			const uint64_t handle = activeScene->AddComponentObserver(
				componentId,
				nullptr,
				[fn, compName, ownerScope, ownerPath](Entity entity)
				{
					if (!entity.IsValid())
						return;

					ScriptScopeManager::CallbackScopeGuard scopeGuard(ownerScope, ownerPath);
					ScriptBindingContext& context = ScriptEngine::GetBindingContext();
					const ScriptValue callArgs[] = { NewUserdataOf(context, "Entity", entity) };
					ScriptValue result;
					std::string callError;
					if (!fn.Call(callArgs, 1, &result, &callError))
					{
						if (Log::GetCoreLogger())
							WLD_CORE_ERROR("[Luau ECS OnRemove('{}')] callback error: {}", compName, callError);
					}
				});

			ScriptEngine::NoteScriptComponentObserver(handle);
			return ScriptValue::Number(static_cast<double>(handle));
		}

		// -------------------------------------------------------------------------
		// -------------------------------------------------------------------------
		ScriptValue OffImpl(const ScriptValue* args, std::size_t count)
		{
			std::size_t startIndex = 0;
			if (count >= 1 && args[0].IsTable())
			{
				startIndex = 1;
			}

			if (count <= startIndex)
				throw std::logic_error("ecs:Off expects an observer handle number");

			double handleNum = 0.0;
			if (!args[startIndex].AsNumber(&handleNum) || !std::isfinite(handleNum) ||
				std::floor(handleNum) != handleNum || !(handleNum > 0.0 && handleNum < 18446744073709551616.0))
				return ScriptValue::Boolean(false);

			Scene* activeScene = ScriptEngine::GetActiveScene();
			if (!activeScene)
				throw std::logic_error("ecs:Off requires an active scene");

			const uint64_t handleId = static_cast<uint64_t>(handleNum);
			if (RemovePhysicsEventSubscription(handleId))
				return ScriptValue::Boolean(true);
			if (RemoveAnimationEventSubscription(handleId))
				return ScriptValue::Boolean(true);
			if (activeScene->RemoveComponentChangeObserver(handleId))
				return ScriptValue::Boolean(true);

			activeScene->RemoveComponentObserver(handleId);
			return ScriptValue::Boolean(true);
		}

		// -------------------------------------------------------------------------
		// -------------------------------------------------------------------------
		ScriptValue RequireLibImpl(const ScriptValue* args, std::size_t count)
		{
			std::size_t startIndex = 0;
			if (count >= 1 && args[0].IsTable())
				startIndex = 1;

			if (count <= startIndex)
				throw std::logic_error("ecs:RequireLib expects (name)");

			std::string name;
			if (!args[startIndex].AsString(&name))
				throw std::logic_error("ecs:RequireLib expects a library name string");

			ScriptValue value;
			std::string error;
			if (!ScriptEngine::RequireScriptLib(name, value, &error))
				throw std::logic_error(error.empty() ? ("ecs:RequireLib('" + name + "') failed") : error);
			return value;
		}

		// -------------------------------------------------------------------------
		// -------------------------------------------------------------------------
		ScriptValue HotStateImpl(const ScriptValue* args, std::size_t count)
		{
			std::size_t startIndex = 0;
			if (count >= 1 && args[0].IsTable())
				startIndex = 1;

			if (count <= startIndex)
				throw std::logic_error("ecs:HotState expects (key [, defaultTable])");

			std::string key;
			if (!args[startIndex].AsString(&key) || key.empty())
				throw std::logic_error("ecs:HotState: key must be a non-empty string");

			ScriptValue defaultVal = ScriptValue::Nil();
			if (count > startIndex + 1 && !args[startIndex + 1].IsNil())
			{
				if (!args[startIndex + 1].IsTable())
					throw std::logic_error("ecs:HotState: defaultTable must be a table or nil");
				defaultVal = args[startIndex + 1];
			}

			return ScriptEngine::GetOrInitHotState(key, defaultVal);
		}

		// -------------------------------------------------------------------------
		// -------------------------------------------------------------------------
		ScriptValue ResolveEntityImpl(const ScriptValue* args, std::size_t count)
		{
			std::size_t startIndex = 0;
			if (count >= 1 && args[0].IsTable())
				startIndex = 1;

			if (count <= startIndex)
				throw std::logic_error("ecs:ResolveEntity expects (uuid)");

			if (args[startIndex].IsNil())
				return ScriptValue::Nil();

			uint64_t uuid = 0;
			if (args[startIndex].IsNumber())
			{
				double num = 0.0;
				args[startIndex].AsNumber(&num);
				if (!std::isfinite(num) || std::floor(num) != num ||
					!(num >= 0.0 && num < 18446744073709551616.0))
					throw std::logic_error("ecs:ResolveEntity: numeric uuid must be a non-negative integer");
				uuid = static_cast<uint64_t>(num);
			}
			else if (args[startIndex].IsString())
			{
				std::string text;
				args[startIndex].AsString(&text);
				if (text.empty())
					return ScriptValue::Nil();
				uint64_t parsed = 0;
				const char* begin = text.data();
				const char* end = text.data() + text.size();
				const auto result = std::from_chars(begin, end, parsed, 10);
				if (result.ec != std::errc() || result.ptr != end)
					throw std::logic_error("ecs:ResolveEntity: invalid uuid string '" + text + "'");
				uuid = parsed;
			}
			else
			{
				throw std::logic_error("ecs:ResolveEntity expects a numeric or string UUID");
			}

			if (uuid == 0)
				return ScriptValue::Nil();

			Scene* activeScene = ScriptEngine::GetActiveScene();
			if (!activeScene)
				throw std::logic_error("ecs:ResolveEntity requires an active scene");

			Entity entity = activeScene->GetEntityByUUID(uuid);
			if (!entity.IsValid())
				return ScriptValue::Nil();
			return NewUserdataOf(ScriptEngine::GetBindingContext(), "Entity", entity);
		}
	}

	const ScriptServiceBinding* ScriptEcsBindings(std::size_t* count)
	{
		static const ScriptServiceParam queryParams[] = {
			{ "components", "table", ScriptServiceArgType::Table, true, "Array of registered component type names, e.g. { \"TransformComponent\", \"VelocityComponent\" }." },
			{ "options", "table", ScriptServiceArgType::Table, false, "Optional options table; only 'without' is recognized: { without = { \"DeadTag\" } } excludes entities that carry those components." },
		};
		static const ScriptServiceParam addSystemParams[] = {
			{ "name", "string", ScriptServiceArgType::String, true, "System name; re-registering the same name replaces the previous system." },
			{ "fn", "function", ScriptServiceArgType::None, true, "Called once per frame with dt in seconds." },
			{ "phase", "string|table", ScriptServiceArgType::String | ScriptServiceArgType::Table, false, "Pipeline phase name (PreFixed/Fixed/Update/Late/PreRender; defaults to \"Update\"), or an options table { phase = \"Late\", after = { \"OtherSystem\" } }. The legacy (name, phase, fn) order is also accepted." },
		};
		static const ScriptServiceParam removeSystemParams[] = {
			{ "name", "string", ScriptServiceArgType::String, true, "System name previously passed to ecs:AddSystem." },
		};
		static const ScriptServiceParam createEntityParams[] = {
			{ "name", "string", ScriptServiceArgType::String, false, "Optional entity name; defaults to \"Empty Entity\"." },
		};
		static const ScriptServiceParam createMeshParams[] = {
			{ "name", "string", ScriptServiceArgType::String, true, "Entity tag name." },
			{ "meshPath", "string", ScriptServiceArgType::String, true, "Asset path to .wmodel." },
			{ "materialPath", "string", ScriptServiceArgType::String, false, "Optional asset path to .wmat." },
			{ "x", "number", ScriptServiceArgType::Number, false, "X position (default 0)." },
			{ "y", "number", ScriptServiceArgType::Number, false, "Y position (default 0)." },
			{ "z", "number", ScriptServiceArgType::Number, false, "Z position (default 0)." },
			{ "rx", "number", ScriptServiceArgType::Number, false, "Rotation pitch/X in degrees (default 0)." },
			{ "ry", "number", ScriptServiceArgType::Number, false, "Rotation yaw/Y in degrees (default 0)." },
			{ "rz", "number", ScriptServiceArgType::Number, false, "Rotation roll/Z in degrees (default 0)." },
			{ "sx", "number", ScriptServiceArgType::Number, false, "Scale X (default 1)." },
			{ "sy", "number", ScriptServiceArgType::Number, false, "Scale Y (default 1)." },
			{ "sz", "number", ScriptServiceArgType::Number, false, "Scale Z (default 1)." },
		};
		static const ScriptServiceParam createLightParams[] = {
			{ "name", "string", ScriptServiceArgType::String, false, "Entity tag name (default 'Light')." },
			{ "type", "string", ScriptServiceArgType::String, false, "Light type: 'directional', 'point', or 'ambient'." },
			{ "color", "string", ScriptServiceArgType::String, false, "Hex color string (e.g. '#FFF8E7')." },
			{ "intensity", "number", ScriptServiceArgType::Number, false, "Brightness multiplier (default 1.0)." },
			{ "x", "number", ScriptServiceArgType::Number, false, "X position." },
			{ "y", "number", ScriptServiceArgType::Number, false, "Y position." },
			{ "z", "number", ScriptServiceArgType::Number, false, "Z position." },
			{ "dx", "number", ScriptServiceArgType::Number, false, "Direction X (for directional light)." },
			{ "dy", "number", ScriptServiceArgType::Number, false, "Direction Y (for directional light)." },
			{ "dz", "number", ScriptServiceArgType::Number, false, "Direction Z (for directional light)." },
		};
		static const ScriptServiceParam createCameraParams[] = {
			{ "name", "string", ScriptServiceArgType::String, false, "Entity tag name (default 'Camera')." },
			{ "x", "number", ScriptServiceArgType::Number, false, "X position." },
			{ "y", "number", ScriptServiceArgType::Number, false, "Y position." },
			{ "z", "number", ScriptServiceArgType::Number, false, "Z position." },
			{ "fov", "number", ScriptServiceArgType::Number, false, "Perspective field of view in degrees (default 45)." },
			{ "isPrimary", "boolean", ScriptServiceArgType::Boolean, false, "Whether this camera is the active scene camera (default true)." },
		};
		static const ScriptServiceParam createSpriteParams[] = {
			{ "name", "string", ScriptServiceArgType::String, false, "Entity tag name (default 'Sprite')." },
			{ "texturePath", "string", ScriptServiceArgType::String, false, "Optional texture path (empty = colored rectangle)." },
			{ "x", "number", ScriptServiceArgType::Number, false, "World X position (default 0)." },
			{ "y", "number", ScriptServiceArgType::Number, false, "World Y position (default 0)." },
			{ "w", "number", ScriptServiceArgType::Number, false, "Width scale (default 1)." },
			{ "h", "number", ScriptServiceArgType::Number, false, "Height scale (default 1)." },
			{ "color", "string", ScriptServiceArgType::String, false, "Optional hex tint color (e.g. '#38BDF8FF')." },
			{ "sortingOrder", "number", ScriptServiceArgType::Number, false, "Order in sorting layer (default 0)." },
		};
		static const ScriptServiceParam createCamera2DParams[] = {
			{ "name", "string", ScriptServiceArgType::String, false, "Entity tag name (default 'Camera2D')." },
			{ "x", "number", ScriptServiceArgType::Number, false, "World X position (default 0)." },
			{ "y", "number", ScriptServiceArgType::Number, false, "World Y position (default 0)." },
			{ "zoom", "number", ScriptServiceArgType::Number, false, "Orthographic size / zoom (default 10)." },
			{ "isPrimary", "boolean", ScriptServiceArgType::Boolean, false, "Whether this camera is active (default true)." },
		};
		static const ScriptServiceParam createBox2DParams[] = {
			{ "name", "string", ScriptServiceArgType::String, true, "Entity tag name." },
			{ "x", "number", ScriptServiceArgType::Number, true, "World X position." },
			{ "y", "number", ScriptServiceArgType::Number, true, "World Y position." },
			{ "w", "number", ScriptServiceArgType::Number, true, "Box width in world units." },
			{ "h", "number", ScriptServiceArgType::Number, true, "Box height in world units." },
			{ "isDynamic", "boolean", ScriptServiceArgType::Boolean, false, "True = dynamic rigidbody; false = static platform." },
			{ "color", "string", ScriptServiceArgType::String, false, "Optional hex sprite color." },
			{ "isSensor", "boolean", ScriptServiceArgType::Boolean, false, "True = trigger/sensor only without solid collision." },
		};
		static const ScriptServiceParam findByTagParams[] = {
			{ "tag", "string", ScriptServiceArgType::String, true, "Exact TagComponent string to search for." },
		};
		static const ScriptServiceParam createTilemapParams[] = {
			{ "name", "string", ScriptServiceArgType::String, false, "Entity tag name (default 'Tilemap')." },
			{ "cellW", "number", ScriptServiceArgType::Number, false, "Cell width in world units (default 1.0)." },
			{ "cellH", "number", ScriptServiceArgType::Number, false, "Cell height in world units (default 1.0)." },
			{ "cols", "number", ScriptServiceArgType::Number, false, "Grid column count (default 16)." },
			{ "rows", "number", ScriptServiceArgType::Number, false, "Grid row count (default 16)." },
			{ "atlasOrTexPath", "string", ScriptServiceArgType::String, false, "Texture or Atlas path." },
			{ "generateCollision", "boolean", ScriptServiceArgType::Boolean, false, "Generate merged Box2D collision (default true)." },
		};
		static const ScriptServiceParam createLight2DParams[] = {
			{ "name", "string", ScriptServiceArgType::String, false, "Entity tag name (default 'Light2D')." },
			{ "type", "string", ScriptServiceArgType::String, false, "'point' or 'global' (default 'point')." },
			{ "colorHex", "string", ScriptServiceArgType::String, false, "RGBA hex color (default '#FFFFFFFF')." },
			{ "intensity", "number", ScriptServiceArgType::Number, false, "Light intensity (default 1.0)." },
			{ "radius", "number", ScriptServiceArgType::Number, false, "Point light radius (default 5.0)." },
			{ "x", "number", ScriptServiceArgType::Number, false, "World X position (default 0.0)." },
			{ "y", "number", ScriptServiceArgType::Number, false, "World Y position (default 0.0)." },
		};
		static const ScriptServiceParam createWhiteboxParams[] = {
			{ "name", "string", ScriptServiceArgType::String, false, "Entity tag name (default 'Whitebox')." },
			{ "shape", "string", ScriptServiceArgType::String, false, "Shape ('Box', 'Cylinder', 'Sphere', 'Stairs', 'Wedge', 'Arch')." },
			{ "x", "number", ScriptServiceArgType::Number, false, "World X (default 0)." },
			{ "y", "number", ScriptServiceArgType::Number, false, "World Y (default 0)." },
			{ "z", "number", ScriptServiceArgType::Number, false, "World Z (default 0)." },
			{ "sx", "number", ScriptServiceArgType::Number, false, "Dimension X in meters (default 2)." },
			{ "sy", "number", ScriptServiceArgType::Number, false, "Dimension Y in meters (default 2)." },
			{ "sz", "number", ScriptServiceArgType::Number, false, "Dimension Z in meters (default 2)." },
			{ "colorHex", "string", ScriptServiceArgType::String, false, "RGBA hex color (default '#B8BFCCTT')." },
			{ "addCollider", "boolean", ScriptServiceArgType::Boolean, false, "Attach static 3D collider (default true)." },
		};
		static const ScriptServiceParam createSplineParams[] = {
			{ "name", "string", ScriptServiceArgType::String, false, "Entity tag name (default 'SplinePath')." },
			{ "closedLoop", "boolean", ScriptServiceArgType::Boolean, false, "Closed loop path (default false)." },
			{ "roadWidth", "number", ScriptServiceArgType::Number, false, "Extruded road ribbon width in meters (default 3.0)." },
		};
		static const ScriptServiceParam createCharacter2DParams[] = {
			{ "name", "string", ScriptServiceArgType::String, false, "Entity tag name (default 'Player2D')." },
			{ "texturePath", "string", ScriptServiceArgType::String, false, "Sprite texture path." },
			{ "x", "number", ScriptServiceArgType::Number, false, "World X (default 0)." },
			{ "y", "number", ScriptServiceArgType::Number, false, "World Y (default 0)." },
			{ "w", "number", ScriptServiceArgType::Number, false, "Width (default 1.0)." },
			{ "h", "number", ScriptServiceArgType::Number, false, "Height (default 1.0)." },
		};
		static const ScriptServiceParam createCharacter3DParams[] = {
			{ "name", "string", ScriptServiceArgType::String, false, "Entity tag name (default 'Player3D')." },
			{ "x", "number", ScriptServiceArgType::Number, false, "World X (default 0)." },
			{ "y", "number", ScriptServiceArgType::Number, false, "World Y (default 1.0)." },
			{ "z", "number", ScriptServiceArgType::Number, false, "World Z (default 0)." },
			{ "radius", "number", ScriptServiceArgType::Number, false, "Capsule radius (default 0.4)." },
			{ "height", "number", ScriptServiceArgType::Number, false, "Capsule height (default 1.8)." },
			{ "colorHex", "string", ScriptServiceArgType::String, false, "RGBA hex color." },
		};
		static const ScriptServiceParam tilemapSetTileParams[] = {
			{ "entity", "number|Entity", ScriptServiceArgType::Number, true, "Tilemap entity ID or handle." },
			{ "x", "number", ScriptServiceArgType::Number, true, "Grid column X." },
			{ "y", "number", ScriptServiceArgType::Number, true, "Grid row Y." },
			{ "tileId", "number", ScriptServiceArgType::Number, true, "Tile index (0 = empty, 1..N = sub-texture)." },
			{ "solid", "boolean", ScriptServiceArgType::Boolean, false, "Whether cell has static Box2D collision." },
		};
		static const ScriptServiceParam tilemapFillParams[] = {
			{ "entity", "number|Entity", ScriptServiceArgType::Number, true, "Tilemap entity ID or handle." },
			{ "x0", "number", ScriptServiceArgType::Number, true, "Start column X." },
			{ "y0", "number", ScriptServiceArgType::Number, true, "Start row Y." },
			{ "x1", "number", ScriptServiceArgType::Number, true, "End column X." },
			{ "y1", "number", ScriptServiceArgType::Number, true, "End row Y." },
			{ "tileId", "number", ScriptServiceArgType::Number, true, "Tile index." },
			{ "solid", "boolean", ScriptServiceArgType::Boolean, false, "Whether region has static Box2D collision." },
		};
		static const ScriptServiceParam tilemapClearParams[] = {
			{ "entity", "number|Entity", ScriptServiceArgType::Number, true, "Tilemap entity ID or handle." },
		};
		static const ScriptServiceParam tilemapGetTileParams[] = {
			{ "entity", "number|Entity", ScriptServiceArgType::Number, true, "Tilemap entity ID or handle." },
			{ "x", "number", ScriptServiceArgType::Number, true, "Grid column X." },
			{ "y", "number", ScriptServiceArgType::Number, true, "Grid row Y." },
		};
		static const ScriptServiceParam tilemapSetSolidParams[] = {
			{ "entity", "number|Entity", ScriptServiceArgType::Number, true, "Tilemap entity ID or handle." },
			{ "x", "number", ScriptServiceArgType::Number, true, "Grid column X." },
			{ "y", "number", ScriptServiceArgType::Number, true, "Grid row Y." },
			{ "solid", "boolean", ScriptServiceArgType::Boolean, true, "Whether cell is solid/impassable." },
		};
		static const ScriptServiceParam tilemapIsSolidParams[] = {
			{ "entity", "number|Entity", ScriptServiceArgType::Number, true, "Tilemap entity ID or handle." },
			{ "x", "number", ScriptServiceArgType::Number, true, "Grid column X." },
			{ "y", "number", ScriptServiceArgType::Number, true, "Grid row Y." },
		};
		static const ScriptServiceParam tilemapSaveAssetParams[] = {
			{ "entity", "number|Entity", ScriptServiceArgType::Number, true, "Tilemap entity ID or handle." },
			{ "filepath", "string", ScriptServiceArgType::String, true, "Relative asset path (e.g. 'tilemaps/level1.wtilemap')." },
		};
		static const ScriptServiceMethod tilemapMethods[] = {
			{ "SetTile", &TilemapSetTileImpl, tilemapSetTileParams, 5, 5, "boolean",
				"Set tile index and optional solid collision flag at grid cell (x, y)." },
			{ "Fill", &TilemapFillImpl, tilemapFillParams, 7, 7, "boolean",
				"Fill rectangular grid region [x0, y0] to [x1, y1] with tileId and optional solid collision." },
			{ "Clear", &TilemapClearImpl, tilemapClearParams, 1, 1, "boolean",
				"Clear all tiles and collision masks from tilemap." },
			{ "GetTile", &TilemapGetTileImpl, tilemapGetTileParams, 3, 3, "number",
				"Get tile index at grid cell (x, y)." },
			{ "SetSolid", &TilemapSetSolidImpl, tilemapSetSolidParams, 4, 4, "boolean",
				"Set solid collision flag at grid cell (x, y)." },
			{ "IsSolid", &TilemapIsSolidImpl, tilemapIsSolidParams, 3, 3, "boolean",
				"Query solid collision flag at grid cell (x, y)." },
			{ "SaveAsset", &TilemapSaveAssetImpl, tilemapSaveAssetParams, 2, 2, "boolean",
				"Serialize and save tilemap grid into .wtilemap asset file." },
		};
		static const ScriptServiceParam destroyEntityParams[] = {
			{ "entity", "userdata", ScriptServiceArgType::None, true, "Entity to destroy; queued, committed at the next safe point." },
		};
		static const ScriptServiceParam onAddParams[] = {
			{ "component", "string", ScriptServiceArgType::String, true, "Registered component type name to observe." },
			{ "fn", "function", ScriptServiceArgType::None, true, "Called with the entity whenever the component is added." },
		};
		static const ScriptServiceParam onRemoveParams[] = {
			{ "component", "string", ScriptServiceArgType::String, true, "Registered component type name to observe." },
			{ "fn", "function", ScriptServiceArgType::None, true, "Called with the entity whenever the component is removed." },
		};
		static const ScriptServiceParam onChangeParams[] = {
			{ "component", "string", ScriptServiceArgType::String, true, "Registered component type name to observe." },
			{ "fn", "function", ScriptServiceArgType::None, true, "Called with (entity, component) whenever the component data changes." },
		};
		static const ScriptServiceParam addLifecycleSystemParams[] = {
			{ "name", "string", ScriptServiceArgType::String, true, "System name." },
			{ "fn", "function", ScriptServiceArgType::None, true, "Called on the corresponding lifecycle event." },
		};
		static const ScriptServiceParam offParams[] = {
			{ "handle", "number", ScriptServiceArgType::Number, true, "Handle returned by ecs:OnAdd / ecs:OnRemove / ecs:OnContact / ecs:OnTrigger." },
		};
		static const ScriptServiceParam onContactParams[] = {
			{ "fn", "function", ScriptServiceArgType::None, true, "Called once per contact event of the current frame with a table { a, b, phase, point, normal, depth }." },
		};
				static const ScriptServiceParam onAnimEventParams[] = {
			{ "fn", "function", ScriptServiceArgType::None, true, "Called on keyframe animation events with table { entity, tag, frame }." },
		};
		static const ScriptServiceParam onTriggerParams[] = {
			{ "fn", "function", ScriptServiceArgType::None, true, "Called once per sensor/trigger event of the current frame with a table { sensor, other, phase }." },
		};
		static const ScriptServiceParam requireLibParams[] = {
			{ "name", "string", ScriptServiceArgType::String, true, "Library path relative to the content root's scripts/lib/, without extension and using '/' separators (e.g. \"util/math\"); .luau is preferred and .lua is the fallback." },
		};
		static const ScriptServiceParam hotStateParams[] = {
			{ "key", "string", ScriptServiceArgType::String, true, "Unique state key preserved across hot reloads during play." },
			{ "defaultTable", "table", ScriptServiceArgType::Table, false, "Optional initial table stored when the key does not exist yet." },
		};
		static const ScriptServiceParam resolveEntityParams[] = {
			{ "uuid", "number|string", ScriptServiceArgType::Number | ScriptServiceArgType::String, true, "Persistent entity UUID as a non-negative integer or decimal string." },
		};
		static const ScriptServiceMethod methods[] = {
			{ "Query", &QueryImpl, queryParams, 2, 2, "table",
				"Build a query over the listed component types, optionally excluding entities that carry the components named in options.without; the result has :Each(fn), :Iter() and :Count()." },
			{ "AddSystem", &AddSystemImpl, addSystemParams, 3, 3, "boolean",
				"Register a named system on the active scene at an optional pipeline phase with optional same-phase ordering dependencies (options table: phase, after); idempotent (a repeated name replaces the previous system)." },
			{ "RemoveSystem", &RemoveSystemImpl, removeSystemParams, 1, 1, "boolean",
				"Unregister a named system; false when no such system is registered." },
			{ "CreateEntity", &CreateEntityImpl, createEntityParams, 1, 1, "Entity",
				"Create an entity (Tag + UUID) in the active scene and return its handle." },
			{ "CreateMesh", &CreateMeshImpl, createMeshParams, 12, 12, "Entity",
				"Create an entity with Transform and MeshRendererComponent in one step; returns Entity handle." },
			{ "CreateLight", &CreateLightImpl, createLightParams, 10, 10, "Entity",
				"Create an entity with Transform and LightComponent ('directional', 'point', 'ambient'); returns Entity handle." },
			{ "CreateCamera", &CreateCameraImpl, createCameraParams, 6, 6, "Entity",
				"Create an entity with Transform, CameraComponent and AudioListenerComponent; returns Entity handle." },
			{ "CreateSprite", &CreateSpriteImpl, createSpriteParams, 8, 8, "Entity",
				"Create a 2D sprite entity (Transform + SpriteComponent) in one step; returns Entity handle." },
			{ "CreateCamera2D", &CreateCamera2DImpl, createCamera2DParams, 5, 5, "Entity",
				"Create an orthographic 2D camera entity with AudioListenerComponent; returns Entity handle." },
			{ "CreateBox2D", &CreateBox2DImpl, createBox2DParams, 8, 8, "Entity",
				"Create a 2D physics body + sprite + collider entity (Static/Dynamic/Sensor); returns Entity handle." },
			{ "CreateTilemap", &CreateTilemapImpl, createTilemapParams, 7, 7, "Entity",
				"Create a 2D tilemap entity (Transform + TilemapComponent) with cached Tilemap grid in one step; returns Entity handle." },
			{ "CreateLight2D", &CreateLight2DImpl, createLight2DParams, 7, 7, "Entity",
				"Create a 2D lighting entity (Transform + PointLight2DComponent or GlobalLight2DComponent); returns Entity handle." },
			{ "CreateWhitebox", &CreateWhiteboxImpl, createWhiteboxParams, 10, 10, "Entity",
				"Create a 3D procedural whitebox brush ('Box', 'Cylinder', 'Sphere', 'Stairs', 'Wedge', 'Arch') with color and collider; returns Entity handle." },
			{ "CreateSpline", &CreateSplineImpl, createSplineParams, 3, 3, "Entity",
				"Create a 3D parametric spline entity (Transform + SplineComponent); returns Entity handle." },
			{ "CreateCharacter2D", &CreateCharacter2DImpl, createCharacter2DParams, 6, 6, "Entity",
				"Create a complete 2D character entity (Transform + Sprite + Dynamic RigidBody2D + BoxCollider2D + Health); returns Entity handle." },
			{ "CreateCharacter3D", &CreateCharacter3DImpl, createCharacter3DParams, 7, 7, "Entity",
				"Create a complete 3D character entity (Transform + Capsule Mesh + CharacterController + CapsuleCollider3D + Health); returns Entity handle." },
			{ "CreateRawEntity", &CreateRawEntityImpl, nullptr, 0, 0, "Entity",
				"Create a lightweight anonymous entity (no Tag, no UUID) in the active scene and return its handle." },
			{ "FindByTag", &FindByTagImpl, findByTagParams, 1, 1, "Entity",
				"Find the first entity carrying TagComponent with the exact tag name, or nil if none found." },
			{ "FindAllByTag", &FindAllByTagImpl, findByTagParams, 1, 1, "table",
				"Find all entities carrying TagComponent with the exact tag name; returns an array of Entity handles." },
			{ "DestroyEntity", &DestroyEntityImpl, destroyEntityParams, 1, 1, "boolean",
				"Queue an entity for destruction at the next safe point." },
			{ "EntityCount", &EntityCountImpl, nullptr, 0, 0, "number",
				"Number of live entities in the active scene." },
			{ "OnAdd", &OnAddImpl, onAddParams, 2, 2, "number",
				"Observe component additions; returns a handle for ecs:Off." },
			{ "OnRemove", &OnRemoveImpl, onRemoveParams, 2, 2, "number",
				"Observe component removals; returns a handle for ecs:Off." },
			{ "OnChange", &OnChangeImpl, onChangeParams, 2, 2, "number",
				"Observe component data changes; returns a handle for ecs:Off." },
			{ "AddStartupSystem", &AddStartupSystemImpl, addLifecycleSystemParams, 2, 2, "boolean",
				"Register a startup system that runs once when the active scene starts running." },
			{ "AddTeardownSystem", &AddTeardownSystemImpl, addLifecycleSystemParams, 2, 2, "boolean",
				"Register a teardown system that runs once when the active scene stops running." },
			{ "OnContact", &OnContactImpl, onContactParams, 1, 1, "number",
				"Subscribe to this frame's contact events; called once per event with { a, b, phase, point, normal, depth }. Events are produced in the fixed step and read once per frame, so call it from a variable-phase system; returns a handle for ecs:Off." },
						{ "OnAnimationEvent", &OnAnimationEventImpl, onAnimEventParams, 1, 1, "number",
				"Subscribe to animation keyframe events triggered by SpriteAnimatorComponent; called with { entity, tag, frame }; returns a handle for ecs:Off." },
			{ "OnTrigger", &OnTriggerImpl, onTriggerParams, 1, 1, "number",
				"Subscribe to this frame's sensor/trigger events; called once per event with { sensor, other, phase }; returns a handle for ecs:Off." },
			{ "Off", &OffImpl, offParams, 1, 1, "boolean",
				"Cancel a handle from OnAdd / OnRemove / OnContact / OnTrigger; false when the handle is unknown." },
			{ "RequireLib", &RequireLibImpl, requireLibParams, 1, 1, "any",
				"Load a library module from <content root>/scripts/lib/ inside the same sandbox (no io/os/require/load); the module body runs once per path and the returned value is cached (content changes re-run it); rejects absolute paths, drive letters, '.'/'..' segments, backslashes and non-.luau/.lua names." },
			{ "HotState", &HotStateImpl, hotStateParams, 2, 2, "table",
				"Return a persistent state table keyed by name across script hot reloads, initializing it from defaultTable (or an empty table) on first access." },
			{ "ResolveEntity", &ResolveEntityImpl, resolveEntityParams, 1, 1, "Entity|nil",
				"Resolve a live Entity handle in the active scene by its persistent UUID, or return nil when missing." },
		};
		static const ScriptServiceBinding tables[] = {
			{ "ecs", "Read-only pure-ECS table (also exposed as \"world\"): queries, systems, entity lifecycle, component observers and physics events.",
				methods, sizeof(methods) / sizeof(methods[0]) },
			{ "Tilemap", "Read-only 2D tilemap manipulation service: set tiles, fill rectangles, query cells, and update collision.",
				tilemapMethods, sizeof(tilemapMethods) / sizeof(tilemapMethods[0]) },
		};
		if (count)
			*count = sizeof(tables) / sizeof(tables[0]);
		return tables;
	}

	bool RegisterEcsBindings(ScriptBindingContext& bindings, std::string* error)
	{
		LuauVm* vm = bindings.Vm();
		if (!vm)
		{
			if (error) *error = "invalid Luau VM in binding context";
			return false;
		}

		if (vm->GetGlobal("ecs").Type() != ScriptValueType::Nil)
		{
			if (error) *error = "global 'ecs' is already defined";
			return false;
		}

		if (vm->GetGlobal("world").Type() != ScriptValueType::Nil)
		{
			if (error) *error = "global 'world' is already defined";
			return false;
		}

		ScriptTableRef ecsTable = vm->CreateTable();
		if (!ecsTable.IsValid())
		{
			if (error) *error = "failed to create the ecs table";
			return false;
		}

		std::size_t methodCount = 0;
		const ScriptServiceBinding* ecsDescriptor = ScriptEcsBindings(&methodCount);
		if (!ecsDescriptor || ecsDescriptor->MethodCount == 0)
		{
			if (error) *error = "the ecs binding descriptor is empty";
			return false;
		}
		for (std::size_t index = 0; index < ecsDescriptor->MethodCount; ++index)
		{
			const ScriptServiceMethod& method = ecsDescriptor->Methods[index];
			if (!method.Name || !method.Function || !method.Name[0])
			{
				if (error) *error = "the ecs binding descriptor has an invalid entry";
				return false;
			}
			if (!ecsTable.SetField(method.Name, bindings.CreateFunction(method.Name, method.Function)))
			{
				if (error) *error = std::string("failed to bind ecs.") + method.Name;
				return false;
			}
		}

		// Read-only metatable protection
		if (!ecsTable.SetMetaField("__newindex", bindings.CreateFunction("ecs",
			[](const ScriptValue*, std::size_t) -> ScriptValue
			{
				throw std::logic_error("ecs/world table is read-only; use the documented methods");
			})))
		{
			if (error) *error = "failed to lock the ecs table";
			return false;
		}

		// Expose both 'ecs' and 'world' pointing to the exact same table
		if (!vm->SetGlobal("ecs", ecsTable.ToValue()))
		{
			if (error) *error = "failed to set global 'ecs'";
			return false;
		}

		if (!vm->SetGlobal("world", ecsTable.ToValue()))
		{
			if (error) *error = "failed to set global 'world'";
			return false;
		}

		if (methodCount >= 2)
		{
			const ScriptServiceBinding& tmDesc = ecsDescriptor[1];
			ScriptTableRef tilemapTable = vm->CreateTable();
			if (tilemapTable.IsValid())
			{
				for (std::size_t index = 0; index < tmDesc.MethodCount; ++index)
				{
					const ScriptServiceMethod& method = tmDesc.Methods[index];
					tilemapTable.SetField(method.Name, bindings.CreateFunction(method.Name, method.Function));
				}
				tilemapTable.SetMetaField("__newindex", bindings.CreateFunction("Tilemap",
					[](const ScriptValue*, std::size_t) -> ScriptValue
					{
						throw std::logic_error("Tilemap service table is read-only");
					}));
				vm->SetGlobal("Tilemap", tilemapTable.ToValue());
			}
		}

		ScriptTableRef compTable = vm->CreateTable();
		if (compTable.IsValid())
		{
			struct CompPair { const char* ShortName; const char* FullName; };
			static const CompPair kBuiltins[] = {
				{ "Transform", "TransformComponent" },
				{ "TransformComponent", "TransformComponent" },
				{ "Velocity", "VelocityComponent" },
				{ "VelocityComponent", "VelocityComponent" },
				{ "Camera", "CameraComponent" },
				{ "CameraComponent", "CameraComponent" },
				{ "MeshRenderer", "MeshRendererComponent" },
				{ "MeshRendererComponent", "MeshRendererComponent" },
				{ "SpriteRenderer", "SpriteRendererComponent" },
				{ "SpriteRendererComponent", "SpriteRendererComponent" },
				{ "Circle", "CircleComponent" },
				{ "CircleComponent", "CircleComponent" },
				{ "Hierarchy", "HierarchyComponent" },
				{ "HierarchyComponent", "HierarchyComponent" },
				{ "Tag", "TagComponent" },
				{ "TagComponent", "TagComponent" },
				{ "RigidBody2D", "RigidBody2DComponent" },
				{ "RigidBody2DComponent", "RigidBody2DComponent" },
				{ "BoxCollider2D", "BoxCollider2DComponent" },
				{ "BoxCollider2DComponent", "BoxCollider2DComponent" },
				{ "CircleCollider2D", "CircleCollider2DComponent" },
				{ "CircleCollider2DComponent", "CircleCollider2DComponent" },
			};
			for (const auto& pair : kBuiltins)
			{
				compTable.SetField(pair.ShortName, ScriptValue::String(pair.FullName));
			}

			compTable.SetMetaField("__index", bindings.CreateFunction("Comp.__index",
				[](const ScriptValue* metaArgs, std::size_t metaCount) -> ScriptValue
				{
					if (metaCount < 2 || !metaArgs[1].IsString())
						return ScriptValue::Nil();
					std::string key;
					metaArgs[1].AsString(&key);
					if (key.empty())
						return ScriptValue::Nil();

					Scene* scene = ScriptEngine::GetActiveScene();
					if (scene)
					{
						auto& schemas = scene->GetContext().Schemas();
						const Schema::TypeSchema* schema = FindComponentSchema(schemas, key);
						if (schema)
							return ScriptValue::String(schema->Id.Name);
						schema = FindComponentSchema(schemas, key + "Component");
						if (schema)
							return ScriptValue::String(schema->Id.Name);
					}
					if (key.size() > 9 && key.substr(key.size() - 9) == "Component")
						return ScriptValue::String(key);
					return ScriptValue::String(key + "Component");
				}));

			compTable.SetMetaField("__newindex", bindings.CreateFunction("Comp.__newindex",
				[](const ScriptValue*, std::size_t) -> ScriptValue
				{
					throw std::logic_error("Comp/Components table is read-only");
				}));

			if (!vm->SetGlobal("Comp", compTable.ToValue()) || !vm->SetGlobal("Components", compTable.ToValue()))
			{
				if (error) *error = "failed to set global 'Comp'";
				return false;
			}
		}

		ScriptTableRef phaseTable = vm->CreateTable();
		if (phaseTable.IsValid())
		{
			phaseTable.SetField("PreFixed", ScriptValue::String("PreFixed"));
			phaseTable.SetField("Fixed", ScriptValue::String("Fixed"));
			phaseTable.SetField("Update", ScriptValue::String("Update"));
			phaseTable.SetField("Late", ScriptValue::String("Late"));
			phaseTable.SetField("PreRender", ScriptValue::String("PreRender"));

			phaseTable.SetMetaField("__newindex", bindings.CreateFunction("Phase.__newindex",
				[](const ScriptValue*, std::size_t) -> ScriptValue
				{
					throw std::logic_error("Phase table is read-only");
				}));

			if (!vm->SetGlobal("Phase", phaseTable.ToValue()))
			{
				if (error) *error = "failed to set global 'Phase'";
				return false;
			}
		}

		if (error) error->clear();
		return true;
	}
}
