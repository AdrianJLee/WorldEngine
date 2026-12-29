#include "wldpch.h"
#include "World/Gameplay/Framework/BehaviorTreeAsset.h"
#include "World/Gameplay/Framework/SmartObjectSystem.h"
#include "World/Gameplay/Framework/DamageSystem.h"
#include "World/Level/AI/EQSCoverSystem.h"
#include "World/Level/AI/EQS/EQSAsset.h"
#include "World/Level/AI/EQS/EnvQueryManager.h"
#include "World/NavMesh/NavMesh.h"
#include "World/Scene/Scene.h"
#include "World/Scene/Entity.h"
#include "World/Scene/Components.h"
#include "World/Schema/SchemaRegistry.h"
#include "World/Script/Bindings/BindComponentAccess.h"
#include "World/Script/Runtime/HotReload.h"
#include "World/Script/Runtime/ScriptEngine.h"
#include "World/Script/Vm/LuauHeaders.h"
#include "World/Script/Vm/LuauVm.h"
#include "World/Script/Vm/ScriptBindingContext.h"
#include "World/Script/Vm/ScriptRef.h"
#include "World/Script/Vm/ScriptValue.h"
#include "World/Core/Vfs/Vfs.h"
#include "World/Utils/Paths.h"
#include "World/Core/Log.h"

#include <yaml-cpp/yaml.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <new>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

namespace World::Gameplay
{
	namespace
	{
		std::weak_ptr<Blackboard> QueryBoard(BehaviorContext& ctx, uint32_t handle)
		{
			auto& registry = BlackboardRegistry::Get();
			auto board = registry.GetBlackboard(ctx.CurrentScene, handle);
			// Standalone runners can still supply a board registered with the legacy API.
			if (!board) board = registry.GetBlackboard(handle);
			if (board.get() != &ctx.Board) return {};
			return board;
		}

		std::string KindToString(BehaviorTreeNodeKind kind)
		{
			switch (kind)
			{
			case BehaviorTreeNodeKind::Selector: return "Selector";
			case BehaviorTreeNodeKind::Sequence: return "Sequence";
			case BehaviorTreeNodeKind::Condition: return "Condition";
			case BehaviorTreeNodeKind::Action: return "Action";
			case BehaviorTreeNodeKind::Decorator: return "Decorator";
			case BehaviorTreeNodeKind::Parallel: return "Parallel";
			default: return "Selector";
			}
		}

		BehaviorTreeNodeKind StringToKind(const std::string& str)
		{
			if (str == "Sequence") return BehaviorTreeNodeKind::Sequence;
			if (str == "Condition") return BehaviorTreeNodeKind::Condition;
			if (str == "Action") return BehaviorTreeNodeKind::Action;
			if (str == "Decorator") return BehaviorTreeNodeKind::Decorator;
			if (str == "Parallel") return BehaviorTreeNodeKind::Parallel;
			return BehaviorTreeNodeKind::Selector;
		}

		std::string AbortModeToString(FlowAbortMode mode)
		{
			switch (mode)
			{
			case FlowAbortMode::None: return "None";
			case FlowAbortMode::Self: return "Self";
			case FlowAbortMode::LowerPriority: return "LowerPriority";
			case FlowAbortMode::Both: return "Both";
			default: return "None";
			}
		}

		FlowAbortMode StringToAbortMode(const std::string& str)
		{
			if (str == "Self") return FlowAbortMode::Self;
			if (str == "LowerPriority") return FlowAbortMode::LowerPriority;
			if (str == "Both") return FlowAbortMode::Both;
			return FlowAbortMode::None;
		}

		std::string ConditionOpToString(ConditionOperator op)
		{
			switch (op)
			{
			case ConditionOperator::IsSet: return "IsSet";
			case ConditionOperator::IsNotSet: return "IsNotSet";
			case ConditionOperator::Equal: return "Equal";
			case ConditionOperator::NotEqual: return "NotEqual";
			case ConditionOperator::Greater: return "Greater";
			case ConditionOperator::Less: return "Less";
			default: return "IsSet";
			}
		}

		ConditionOperator StringToConditionOp(const std::string& str)
		{
			if (str == "IsNotSet") return ConditionOperator::IsNotSet;
			if (str == "Equal") return ConditionOperator::Equal;
			if (str == "NotEqual") return ConditionOperator::NotEqual;
			if (str == "Greater") return ConditionOperator::Greater;
			if (str == "Less") return ConditionOperator::Less;
			return ConditionOperator::IsSet;
		}

		// =========================================================================
		// Behavior Tree Luau Script Context Bridge (Module Cache + Blackboard Sync)
		// =========================================================================

		struct ActiveSceneGuard
		{
			Scene* Previous = nullptr;
			explicit ActiveSceneGuard(Scene* scene)
				: Previous(ScriptEngine::GetActiveScene())
			{
				ScriptEngine::SetActiveScene(scene);
			}
			~ActiveSceneGuard()
			{
				ScriptEngine::SetActiveScene(Previous);
			}
		};

		bool EndsWithNoCase(const std::string& text, const char* suffix)
		{
			const std::size_t suffixLen = std::strlen(suffix);
			if (text.size() < suffixLen)
				return false;
			for (std::size_t i = 0; i < suffixLen; ++i)
			{
				char left = text[text.size() - suffixLen + i];
				char right = suffix[i];
				if (left >= 'A' && left <= 'Z') left = static_cast<char>(left - 'A' + 'a');
				if (right >= 'A' && right <= 'Z') right = static_cast<char>(right - 'A' + 'a');
				if (left != right)
					return false;
			}
			return true;
		}

		bool StartsWithNoCase(const std::string& text, const char* prefix)
		{
			const std::size_t prefixLen = std::strlen(prefix);
			if (text.size() < prefixLen)
				return false;
			for (std::size_t i = 0; i < prefixLen; ++i)
			{
				char left = text[i];
				char right = prefix[i];
				if (left >= 'A' && left <= 'Z') left = static_cast<char>(left - 'A' + 'a');
				if (right >= 'A' && right <= 'Z') right = static_cast<char>(right - 'A' + 'a');
				if (left != right)
					return false;
			}
			return true;
		}

		std::string TrimBtScriptPath(const std::string& rawPath)
		{
			const std::size_t begin = rawPath.find_first_not_of(" \t\r\n");
			if (begin == std::string::npos)
				return {};
			const std::size_t end = rawPath.find_last_not_of(" \t\r\n");
			return rawPath.substr(begin, end - begin + 1);
		}

		bool ReadDirectDiskText(const std::filesystem::path& filePath, std::string& outSource)
		{
			std::error_code ec;
			if (!std::filesystem::is_regular_file(filePath, ec) || ec)
				return false;
			std::ifstream file(filePath, std::ios::binary);
			if (!file.is_open())
				return false;
			std::ostringstream buffer;
			buffer << file.rdbuf();
			outSource = buffer.str();
			return !outSource.empty();
		}

		bool ResolveBtScriptSource(const std::string& rawPath, bool isAction,
			std::string& outResolvedPath, std::string& outSource, std::string* outError)
		{
			const std::string trimmed = TrimBtScriptPath(rawPath);
			if (trimmed.empty())
			{
				if (outError) *outError = "empty behavior tree script path";
				return false;
			}

			World::Vfs::Path normalized;
			std::error_code normalizeEc;
			if (!World::Vfs::Normalize(trimmed, normalized, normalizeEc))
			{
				if (outError)
				{
					*outError = "invalid behavior tree script path '" + rawPath +
						"' (absolute paths, drive letters and '.'/'..' segments are rejected)";
				}
				return false;
			}

			std::vector<std::string> candidates;
			std::unordered_set<std::string> seen;
			auto addCandidateBase = [&](const std::string& base)
			{
				if (base.empty())
					return;
				auto pushSafeCandidate = [&](const std::string& candidate)
				{
					World::Vfs::Path safeCandidate;
					std::error_code ec;
					if (!World::Vfs::Normalize(candidate, safeCandidate, ec))
						return;
					if (seen.insert(safeCandidate).second)
						candidates.push_back(std::move(safeCandidate));
				};

				if (EndsWithNoCase(base, ".luau") || EndsWithNoCase(base, ".lua"))
				{
					pushSafeCandidate(base);
				}
				else
				{
					pushSafeCandidate(base + ".luau");
					pushSafeCandidate(base + ".lua");
				}
			};

			addCandidateBase(normalized);
			std::string stripped = normalized;
			if (StartsWithNoCase(stripped, "assets/"))
			{
				stripped = stripped.substr(7);
				addCandidateBase(stripped);
			}

			const std::string dirPrefix = isAction ? "scripts/ai/actions/" : "scripts/ai/conditions/";
			if (!StartsWithNoCase(stripped, "scripts/"))
				addCandidateBase(dirPrefix + stripped);
			if (!StartsWithNoCase(normalized, "scripts/"))
				addCandidateBase(dirPrefix + normalized);

			std::string lastError;
			for (const std::string& candidate : candidates)
			{
				World::Vfs::Path safeCandidate;
				std::error_code ec;
				if (!World::Vfs::Normalize(candidate, safeCandidate, ec))
					continue;

				std::string source;
				std::string err;
				if (ResolveScriptSource(safeCandidate, source, &err) && !source.empty())
				{
					outResolvedPath = safeCandidate;
					outSource = std::move(source);
					if (outError) outError->clear();
					return true;
				}
				if (!err.empty())
					lastError = err;

				if (ReadDirectDiskText(World::Paths::AssetRoot() / safeCandidate, source))
				{
					outResolvedPath = safeCandidate;
					outSource = std::move(source);
					if (outError) outError->clear();
					return true;
				}
			}

			if (outError)
			{
				*outError = "behavior tree script '" + rawPath + "' could not be read" +
					(lastError.empty() ? std::string() : ": " + lastError);
			}
			return false;
		}

		struct BtScriptModuleEntry
		{
			ScriptTableRef ModuleTable;
			ScriptTableRef Environment;
			uint64_t Fingerprint = 0;
		};

		std::unordered_map<std::string, BtScriptModuleEntry>& BtScriptModuleCache()
		{
			static std::unordered_map<std::string, BtScriptModuleEntry> cache;
			return cache;
		}

		bool LoadBtScriptModule(const std::string& scriptPath, bool isAction,
			ScriptTableRef& outTable, std::string& outResolvedPath, std::string* outError)
		{
			if (!ScriptEngine::IsInitialized())
			{
				if (outError) *outError = "ScriptEngine is not initialized";
				return false;
			}

			std::string source;
			if (!ResolveBtScriptSource(scriptPath, isAction, outResolvedPath, source, outError))
				return false;

			const uint64_t fingerprint = FingerprintScriptText(source);
			auto& cache = BtScriptModuleCache();
			if (const auto it = cache.find(outResolvedPath);
				it != cache.end() && it->second.Fingerprint == fingerprint && it->second.ModuleTable.IsValid())
			{
				outTable = it->second.ModuleTable;
				if (outError) outError->clear();
				return true;
			}
			cache.erase(outResolvedPath);

			LuauVm& vm = ScriptEngine::GetState();
			ScriptTableRef env = vm.CreateEnvironment();
			if (!env.IsValid())
			{
				if (outError) *outError = "failed to create sandboxed environment for '" + outResolvedPath + "'";
				return false;
			}

			std::string loadErr;
			ScriptFunctionRef chunk = vm.LoadChunk(std::string_view(source), outResolvedPath.c_str(), env, &loadErr);
			if (!chunk.IsValid())
			{
				if (outError) *outError = "compile failed for '" + outResolvedPath + "': " + loadErr;
				return false;
			}

			ScriptValue returned;
			std::string callErr;
			if (!chunk.Call(nullptr, 0, &returned, &callErr))
			{
				if (outError) *outError = "runtime error loading '" + outResolvedPath + "': " + callErr;
				return false;
			}

			ScriptTableRef moduleTable;
			if (!returned.AsTable(&moduleTable) || !moduleTable.IsValid())
			{
				if (outError) *outError = "behavior tree script '" + outResolvedPath + "' must return a module table";
				return false;
			}

			cache[outResolvedPath] = BtScriptModuleEntry{ moduleTable, env, fingerprint };
			outTable = moduleTable;
			if (outError) outError->clear();
			return true;
		}

		const Schema::FieldSchema& DummyVecField(Schema::Kind kind)
		{
			static const Schema::FieldSchema kVec2 = [] {
				Schema::FieldSchema f;
				f.Name = "BlackboardVec2";
				f.K = Schema::Kind::Vec2;
				return f;
			}();
			static const Schema::FieldSchema kVec3 = [] {
				Schema::FieldSchema f;
				f.Name = "BlackboardVec3";
				f.K = Schema::Kind::Vec3;
				return f;
			}();
			static const Schema::FieldSchema kVec4 = [] {
				Schema::FieldSchema f;
				f.Name = "BlackboardVec4";
				f.K = Schema::Kind::Vec4;
				return f;
			}();
			if (kind == Schema::Kind::Vec2) return kVec2;
			if (kind == Schema::Kind::Vec4) return kVec4;
			return kVec3;
		}

		ScriptValue BoxEntityValue(ScriptBindingContext& bindings, const Entity& entity)
		{
			ScriptValue value = bindings.NewUserdata("Entity");
			Entity* target = nullptr;
			if (bindings.Unwrap<Entity>("Entity", value, &target) && target)
				new (target) Entity(entity);
			return value;
		}

		bool TryReadVec2(ScriptBindingContext& bindings, const ScriptValue& val, glm::vec2& out)
		{
			try
			{
				const Schema::Value converted = ScriptValueToSchemaValue(bindings, DummyVecField(Schema::Kind::Vec2), val);
				if (const auto* v = std::get_if<glm::vec2>(&converted))
				{
					out = *v;
					return true;
				}
			}
			catch (...) {}

			ScriptTableRef tbl;
			if (val.AsTable(&tbl) && tbl.IsValid())
			{
				double x = 0.0, y = 0.0;
				if (tbl.GetField("x").AsNumber(&x) && tbl.GetField("y").AsNumber(&y))
				{
					out = glm::vec2(static_cast<float>(x), static_cast<float>(y));
					return true;
				}
			}
			return false;
		}

		bool TryReadVec3(ScriptBindingContext& bindings, const ScriptValue& val, glm::vec3& out)
		{
			if (val.AsVector(&out))
				return true;
			try
			{
				const Schema::Value converted = ScriptValueToSchemaValue(bindings, DummyVecField(Schema::Kind::Vec3), val);
				if (const auto* v = std::get_if<glm::vec3>(&converted))
				{
					out = *v;
					return true;
				}
			}
			catch (...) {}

			ScriptTableRef tbl;
			if (val.AsTable(&tbl) && tbl.IsValid())
			{
				double x = 0.0, y = 0.0, z = 0.0;
				if (tbl.GetField("x").AsNumber(&x) && tbl.GetField("y").AsNumber(&y) && tbl.GetField("z").AsNumber(&z))
				{
					out = glm::vec3(static_cast<float>(x), static_cast<float>(y), static_cast<float>(z));
					return true;
				}
			}
			return false;
		}

		bool TryReadVec4(ScriptBindingContext& bindings, const ScriptValue& val, glm::vec4& out)
		{
			try
			{
				const Schema::Value converted = ScriptValueToSchemaValue(bindings, DummyVecField(Schema::Kind::Vec4), val);
				if (const auto* v = std::get_if<glm::vec4>(&converted))
				{
					out = *v;
					return true;
				}
			}
			catch (...) {}

			ScriptTableRef tbl;
			if (val.AsTable(&tbl) && tbl.IsValid())
			{
				double x = 0.0, y = 0.0, z = 0.0, w = 0.0;
				if (tbl.GetField("x").AsNumber(&x) && tbl.GetField("y").AsNumber(&y) &&
					tbl.GetField("z").AsNumber(&z) && tbl.GetField("w").AsNumber(&w))
				{
					out = glm::vec4(static_cast<float>(x), static_cast<float>(y), static_cast<float>(z), static_cast<float>(w));
					return true;
				}
			}
			return false;
		}

		ScriptValue BlackboardValueToScript(LuauVm& vm, ScriptBindingContext& bindings, const BlackboardValue& value)
		{
			return std::visit([&](const auto& v) -> ScriptValue
			{
				using T = std::decay_t<decltype(v)>;
				if constexpr (std::is_same_v<T, bool>)
					return ScriptValue::Boolean(v);
				else if constexpr (std::is_arithmetic_v<T>)
					return ScriptValue::Number(static_cast<double>(v));
				else if constexpr (std::is_same_v<T, std::string>)
					return ScriptValue::String(v);
				else if constexpr (std::is_same_v<T, glm::vec2>)
					return SchemaValueToScript(bindings, DummyVecField(Schema::Kind::Vec2), Schema::Value(v));
				else if constexpr (std::is_same_v<T, glm::vec3>)
					return SchemaValueToScript(bindings, DummyVecField(Schema::Kind::Vec3), Schema::Value(v));
				else if constexpr (std::is_same_v<T, glm::vec4>)
					return SchemaValueToScript(bindings, DummyVecField(Schema::Kind::Vec4), Schema::Value(v));
				else if constexpr (std::is_same_v<T, std::vector<float>> ||
					std::is_same_v<T, std::vector<int32_t>> ||
					std::is_same_v<T, std::vector<uint32_t>>)
				{
					ScriptTableRef arr = vm.CreateTable();
					for (std::size_t i = 0; i < v.size(); ++i)
						arr.SetArrayElement(i + 1, ScriptValue::Number(static_cast<double>(v[i])));
					return arr.ToValue();
				}
				else if constexpr (std::is_same_v<T, std::vector<std::string>>)
				{
					ScriptTableRef arr = vm.CreateTable();
					for (std::size_t i = 0; i < v.size(); ++i)
						arr.SetArrayElement(i + 1, ScriptValue::String(v[i]));
					return arr.ToValue();
				}
				else if constexpr (std::is_same_v<T, std::vector<glm::vec3>>)
				{
					ScriptTableRef arr = vm.CreateTable();
					for (std::size_t i = 0; i < v.size(); ++i)
						arr.SetArrayElement(i + 1, SchemaValueToScript(bindings, DummyVecField(Schema::Kind::Vec3), Schema::Value(v[i])));
					return arr.ToValue();
				}
				else
					return ScriptValue::Nil();
			}, value);
		}

		void SyncBlackboardToLua(LuauVm& vm, ScriptBindingContext& bindings, const Blackboard& board, ScriptTableRef& bbTable)
		{
			if (!bbTable.IsValid())
				bbTable = vm.CreateTable();
			if (!bbTable.IsValid())
				return;

			for (const auto& [keyName, keyId] : board.GetAllKeys())
			{
				const BlackboardValue* val = board.GetValue(keyId);
				if (!val)
					continue;
				bbTable.SetField(keyName.c_str(), BlackboardValueToScript(vm, bindings, *val));
			}
		}

		void SyncLuaToBlackboard(LuauVm& vm, ScriptBindingContext& bindings, const ScriptTableRef& bbTable, Blackboard& board)
		{
			if (!bbTable.IsValid() || !vm.State())
				return;

			lua_State* L = vm.State();
			const int savedTop = lua_gettop(L);
			if (!bbTable.Push(L))
			{
				lua_settop(L, savedTop);
				return;
			}
			const int tableIdx = lua_gettop(L);

			lua_pushnil(L);
			while (lua_next(L, tableIdx) != 0)
			{
				if (lua_type(L, -2) == LUA_TSTRING)
				{
					size_t keyLen = 0;
					const char* keyPtr = lua_tolstring(L, -2, &keyLen);
					if (keyPtr && keyLen > 0)
					{
						const std::string keyName(keyPtr, keyLen);
						const int valType = lua_type(L, -1);
						const ScriptValue val = ScriptValue::FromStack(L, -1);

						if (board.HasKey(keyName))
						{
							const uint32_t keyId = board.GetKeyId(keyName);
							const BlackboardKeyType keyType = board.GetKeyType(keyId);
							switch (keyType)
							{
								case BlackboardKeyType::Bool:
								{
									bool b = false;
									if (val.AsBool(&b))
										board.SetValue(keyId, BlackboardValue(b));
									break;
								}
								case BlackboardKeyType::Int32:
								{
									double n = 0.0;
									if (val.AsNumber(&n) && std::isfinite(n))
										board.SetValue(keyId, BlackboardValue(static_cast<int32_t>(n)));
									break;
								}
								case BlackboardKeyType::Float:
								{
									double n = 0.0;
									if (val.AsNumber(&n) && std::isfinite(n))
										board.SetValue(keyId, BlackboardValue(static_cast<float>(n)));
									break;
								}
								case BlackboardKeyType::Double:
								{
									double n = 0.0;
									if (val.AsNumber(&n) && std::isfinite(n))
										board.SetValue(keyId, BlackboardValue(n));
									break;
								}
								case BlackboardKeyType::Entity:
								{
									double n = 0.0;
									Entity* entityPtr = nullptr;
									if (val.AsNumber(&n) && std::isfinite(n) && n >= 0.0)
										board.SetValue(keyId, BlackboardValue(static_cast<uint32_t>(n)));
									else if (bindings.Unwrap<Entity>("Entity", val, &entityPtr) && entityPtr && entityPtr->IsValid())
										board.SetValue(keyId, BlackboardValue(static_cast<uint32_t>(*entityPtr)));
									break;
								}
								case BlackboardKeyType::String:
								{
									std::string s;
									if (val.AsString(&s))
										board.SetValue(keyId, BlackboardValue(std::move(s)));
									break;
								}
								case BlackboardKeyType::Vector2:
								{
									glm::vec2 v{};
									if (TryReadVec2(bindings, val, v))
										board.SetValue(keyId, BlackboardValue(v));
									break;
								}
								case BlackboardKeyType::Vector3:
								{
									glm::vec3 v{};
									if (valType == LUA_TVECTOR)
									{
										if (const float* raw = lua_tovector(L, -1))
											board.SetValue(keyId, BlackboardValue(glm::vec3(raw[0], raw[1], raw[2])));
									}
									else if (TryReadVec3(bindings, val, v))
									{
										board.SetValue(keyId, BlackboardValue(v));
									}
									break;
								}
								case BlackboardKeyType::Vector4:
								{
									glm::vec4 v{};
									if (TryReadVec4(bindings, val, v))
										board.SetValue(keyId, BlackboardValue(v));
									break;
								}
								case BlackboardKeyType::ArrayFloat:
								{
									ScriptTableRef arr;
									if (val.AsTable(&arr) && arr.IsValid())
									{
										std::vector<float> out;
										for (const ScriptValue& item : arr.GetArray())
										{
											double n = 0.0;
											if (item.AsNumber(&n)) out.push_back(static_cast<float>(n));
										}
										board.SetValue(keyId, BlackboardValue(std::move(out)));
									}
									break;
								}
								case BlackboardKeyType::ArrayInt32:
								{
									ScriptTableRef arr;
									if (val.AsTable(&arr) && arr.IsValid())
									{
										std::vector<int32_t> out;
										for (const ScriptValue& item : arr.GetArray())
										{
											double n = 0.0;
											if (item.AsNumber(&n)) out.push_back(static_cast<int32_t>(n));
										}
										board.SetValue(keyId, BlackboardValue(std::move(out)));
									}
									break;
								}
								case BlackboardKeyType::ArrayEntity:
								{
									ScriptTableRef arr;
									if (val.AsTable(&arr) && arr.IsValid())
									{
										std::vector<uint32_t> out;
										for (const ScriptValue& item : arr.GetArray())
										{
											double n = 0.0;
											Entity* entPtr = nullptr;
											if (item.AsNumber(&n) && n >= 0.0) out.push_back(static_cast<uint32_t>(n));
											else if (bindings.Unwrap<Entity>("Entity", item, &entPtr) && entPtr && entPtr->IsValid())
												out.push_back(static_cast<uint32_t>(*entPtr));
										}
										board.SetValue(keyId, BlackboardValue(std::move(out)));
									}
									break;
								}
								case BlackboardKeyType::ArrayString:
								{
									ScriptTableRef arr;
									if (val.AsTable(&arr) && arr.IsValid())
									{
										std::vector<std::string> out;
										for (const ScriptValue& item : arr.GetArray())
										{
											std::string s;
											if (item.AsString(&s)) out.push_back(std::move(s));
										}
										board.SetValue(keyId, BlackboardValue(std::move(out)));
									}
									break;
								}
								case BlackboardKeyType::ArrayVector3:
								{
									ScriptTableRef arr;
									if (val.AsTable(&arr) && arr.IsValid())
									{
										std::vector<glm::vec3> out;
										for (const ScriptValue& item : arr.GetArray())
										{
											glm::vec3 v{};
											if (TryReadVec3(bindings, item, v)) out.push_back(v);
										}
										board.SetValue(keyId, BlackboardValue(std::move(out)));
									}
									break;
								}
								default:
									break;
							}
						}
						else
						{
							if (valType == LUA_TBOOLEAN)
							{
								bool b = false;
								if (val.AsBool(&b))
									board.RegisterKey(keyName, BlackboardKeyType::Bool, BlackboardValue(b));
							}
							else if (valType == LUA_TNUMBER)
							{
								double n = 0.0;
								if (val.AsNumber(&n) && std::isfinite(n))
									board.RegisterKey(keyName, BlackboardKeyType::Float, BlackboardValue(static_cast<float>(n)));
							}
							else if (valType == LUA_TSTRING)
							{
								std::string s;
								if (val.AsString(&s))
									board.RegisterKey(keyName, BlackboardKeyType::String, BlackboardValue(std::move(s)));
							}
							else if (valType == LUA_TVECTOR)
							{
								if (const float* raw = lua_tovector(L, -1))
									board.RegisterKey(keyName, BlackboardKeyType::Vector3, BlackboardValue(glm::vec3(raw[0], raw[1], raw[2])));
							}
							else if (valType == LUA_TUSERDATA)
							{
								glm::vec3 v3{};
								Entity* entPtr = nullptr;
								if (bindings.Unwrap<Entity>("Entity", val, &entPtr) && entPtr && entPtr->IsValid())
									board.RegisterKey(keyName, BlackboardKeyType::Entity, BlackboardValue(static_cast<uint32_t>(*entPtr)));
								else if (TryReadVec3(bindings, val, v3))
									board.RegisterKey(keyName, BlackboardKeyType::Vector3, BlackboardValue(v3));
							}
						}
					}
				}
				lua_pop(L, 1);
			}

			lua_settop(L, savedTop);
		}

		struct BtProxyContext
		{
			ScriptValue ProxyValue;
			ScriptTableRef FallbackTable;
			bool UsedFallback = false;
		};

		BtProxyContext BuildBtProxy(LuauVm& vm, ScriptBindingContext& bindings, BehaviorContext& ctx)
		{
			BtProxyContext out;
			const Schema::TypeSchema* btSchema = ctx.CurrentScene.GetContext().Schemas().Find("BehaviorTreeComponent");
			if (!btSchema)
				btSchema = ctx.CurrentScene.GetContext().Schemas().Find("World::BehaviorTreeComponent");
			if (btSchema && ctx.Self.IsValid() && ctx.Self.HasComponent<BehaviorTreeComponent>())
			{
				out.ProxyValue = MakeComponentProxy(bindings, ctx.Self, *btSchema);
				out.UsedFallback = false;
				return out;
			}

			out.FallbackTable = vm.CreateTable();
			out.UsedFallback = true;
			if (out.FallbackTable.IsValid())
			{
				out.FallbackTable.SetField("ExecutionTimer", ScriptValue::Number(ctx.Component.ExecutionTimer));
				out.FallbackTable.SetField("BlackboardValue", ScriptValue::Number(ctx.Component.BlackboardValue));
				out.FallbackTable.SetField("BlackboardTargetPos",
					SchemaValueToScript(bindings, DummyVecField(Schema::Kind::Vec3), Schema::Value(ctx.Component.BlackboardTargetPos)));
				out.FallbackTable.SetField("TargetEntity", ScriptValue::Number(static_cast<double>(ctx.Component.TargetEntity)));
				out.FallbackTable.SetField("BlackboardTag", ScriptValue::Number(static_cast<double>(ctx.Component.BlackboardTag)));
				out.FallbackTable.SetField("StateMachineState", ScriptValue::Number(static_cast<double>(ctx.Component.StateMachineState)));
				out.FallbackTable.SetField("Enabled", ScriptValue::Number(static_cast<double>(ctx.Component.Enabled)));
				out.ProxyValue = out.FallbackTable.ToValue();
			}
			return out;
		}

		void SyncBtProxyFallback(ScriptBindingContext& bindings, const BtProxyContext& proxy, BehaviorContext& ctx)
		{
			if (!proxy.UsedFallback || !proxy.FallbackTable.IsValid())
				return;

			double num = 0.0;
			if (proxy.FallbackTable.GetField("ExecutionTimer").AsNumber(&num) && std::isfinite(num))
				ctx.Component.ExecutionTimer = static_cast<float>(num);
			if (proxy.FallbackTable.GetField("BlackboardValue").AsNumber(&num) && std::isfinite(num))
				ctx.Component.BlackboardValue = static_cast<float>(num);
			if (proxy.FallbackTable.GetField("TargetEntity").AsNumber(&num) && std::isfinite(num) && num >= 0.0)
				ctx.Component.TargetEntity = static_cast<uint32_t>(num);
			if (proxy.FallbackTable.GetField("BlackboardTag").AsNumber(&num) && std::isfinite(num) && num >= 0.0)
				ctx.Component.BlackboardTag = static_cast<uint32_t>(num);
			if (proxy.FallbackTable.GetField("StateMachineState").AsNumber(&num) && std::isfinite(num) && num >= 0.0)
				ctx.Component.StateMachineState = static_cast<uint8_t>(num);

			glm::vec3 pos{};
			if (TryReadVec3(bindings, proxy.FallbackTable.GetField("BlackboardTargetPos"), pos))
				ctx.Component.BlackboardTargetPos = pos;
		}

		uint64_t EntityRunKey(const BehaviorContext& ctx)
		{
			const uint64_t sceneHash = static_cast<uint64_t>(reinterpret_cast<std::uintptr_t>(&ctx.CurrentScene)) * 1099511628211ull;
			const uint64_t entRaw = static_cast<uint64_t>(static_cast<uint32_t>(static_cast<entt::entity>(ctx.Self)));
			return sceneHash ^ (entRaw + 0x9e3779b97f4a7c15ull);
		}

		bool InterpretConditionResult(const ScriptValue& value)
		{
			if (value.IsBoolean())
			{
				bool flag = false;
				return value.AsBool(&flag) && flag;
			}
			if (value.IsString())
			{
				std::string text;
				if (value.AsString(&text))
					return text == "true" || text == "Success" || text == "1";
				return false;
			}
			if (value.IsNumber())
			{
				double number = 0.0;
				return value.AsNumber(&number) && number != 0.0;
			}
			return !value.IsNil();
		}

		NodeStatus InterpretActionStatus(const ScriptValue& value)
		{
			if (value.IsString())
			{
				std::string text;
				if (value.AsString(&text))
				{
					if (text == "Running") return NodeStatus::Running;
					if (text == "Failure") return NodeStatus::Failure;
					return NodeStatus::Success;
				}
			}
			if (value.IsBoolean())
			{
				bool flag = false;
				if (value.AsBool(&flag))
					return flag ? NodeStatus::Success : NodeStatus::Failure;
			}
			if (value.IsNumber())
			{
				double number = 0.0;
				if (value.AsNumber(&number) && std::isfinite(number))
				{
					const int code = static_cast<int>(std::llround(number));
					if (code == 1) return NodeStatus::Running;
					if (code == 3 || code < 0) return NodeStatus::Failure;
					return NodeStatus::Success;
				}
			}
			return NodeStatus::Success;
		}

		class ScriptConditionNode final : public BehaviorNode
		{
		public:
			explicit ScriptConditionNode(std::string scriptPath)
				: m_ScriptPath(std::move(scriptPath))
			{
			}

			NodeStatus Tick(BehaviorContext& ctx) override
			{
				if (m_ScriptPath.empty() || !ScriptEngine::IsInitialized())
					return NodeStatus::Success;

				ActiveSceneGuard sceneGuard(&ctx.CurrentScene);
				ScriptTableRef moduleTable;
				std::string resolvedPath;
				std::string loadError;
				if (!LoadBtScriptModule(m_ScriptPath, false, moduleTable, resolvedPath, &loadError))
				{
					if (Log::GetCoreLogger())
						WLD_CORE_ERROR("[BT ScriptCondition] {}", loadError);
					ScriptEngine::RecordScriptError("[BT ScriptCondition] " + loadError);
					return NodeStatus::Failure;
				}

				LuauVm& vm = ScriptEngine::GetState();
				ScriptBindingContext& bindings = ScriptEngine::GetBindingContext();
				ScriptTableRef& bbTable = m_BlackboardTables[EntityRunKey(ctx)];
				SyncBlackboardToLua(vm, bindings, ctx.Board, bbTable);

				ScriptFunctionRef evalFn;
				const ScriptValue evaluateField = moduleTable.GetField("Evaluate");
				if (!evaluateField.AsFunction(&evalFn) || !evalFn.IsValid())
				{
					const ScriptValue checkField = moduleTable.GetField("Check");
					checkField.AsFunction(&evalFn);
				}

				if (evalFn.IsValid())
				{
					const ScriptValue entityVal = BoxEntityValue(bindings, ctx.Self);
					const BtProxyContext btProxy = BuildBtProxy(vm, bindings, ctx);
					const ScriptValue callArgs[] = { entityVal, btProxy.ProxyValue, bbTable.ToValue() };
					ScriptValue result;
					std::string callError;
					const bool ok = evalFn.Call(callArgs, 3, &result, &callError);
					SyncLuaToBlackboard(vm, bindings, bbTable, ctx.Board);
					SyncBtProxyFallback(bindings, btProxy, ctx);
					if (!ok)
					{
						if (Log::GetCoreLogger())
							WLD_CORE_ERROR("[BT ScriptCondition '{}'] Evaluate failed: {}", resolvedPath, callError);
						ScriptEngine::RecordScriptError("[BT ScriptCondition '" + resolvedPath + "'] Evaluate failed: " + callError);
						return NodeStatus::Failure;
					}
					return InterpretConditionResult(result) ? NodeStatus::Success : NodeStatus::Failure;
				}

				const ScriptValue condField = moduleTable.GetField("Condition");
				if (!condField.IsNil())
					return InterpretConditionResult(condField) ? NodeStatus::Success : NodeStatus::Failure;

				if (Log::GetCoreLogger())
					WLD_CORE_WARN("[BT ScriptCondition '{}'] defines neither Evaluate/Check function nor Condition field", resolvedPath);
				return NodeStatus::Failure;
			}

			void Shutdown(BehaviorContext& ctx) override
			{
				m_BlackboardTables.erase(EntityRunKey(ctx));
			}

		private:
			std::string m_ScriptPath;
			std::unordered_map<uint64_t, ScriptTableRef> m_BlackboardTables;
		};

		class ScriptActionNode final : public BehaviorNode
		{
		public:
			explicit ScriptActionNode(std::string scriptPath)
				: m_ScriptPath(std::move(scriptPath))
			{
			}

			NodeStatus Tick(BehaviorContext& ctx) override
			{
				if (m_ScriptPath.empty() || !ScriptEngine::IsInitialized())
					return NodeStatus::Success;

				ActiveSceneGuard sceneGuard(&ctx.CurrentScene);
				ScriptTableRef moduleTable;
				std::string resolvedPath;
				std::string loadError;
				if (!LoadBtScriptModule(m_ScriptPath, true, moduleTable, resolvedPath, &loadError))
				{
					if (Log::GetCoreLogger())
						WLD_CORE_ERROR("[BT ScriptAction] {}", loadError);
					ScriptEngine::RecordScriptError("[BT ScriptAction] " + loadError);
					m_EntityStates[EntityRunKey(ctx)].Entered = false;
					return NodeStatus::Failure;
				}

				LuauVm& vm = ScriptEngine::GetState();
				ScriptBindingContext& bindings = ScriptEngine::GetBindingContext();
				EntityRunState& state = m_EntityStates[EntityRunKey(ctx)];
				SyncBlackboardToLua(vm, bindings, ctx.Board, state.BlackboardTable);

				ScriptFunctionRef tickFn;
				const ScriptValue onTickField = moduleTable.GetField("OnTick");
				if (!onTickField.AsFunction(&tickFn) || !tickFn.IsValid())
				{
					const ScriptValue tickField = moduleTable.GetField("Tick");
					tickField.AsFunction(&tickFn);
				}

				if (!tickFn.IsValid())
				{
					const ScriptValue statusField = moduleTable.GetField("Status");
					if (!statusField.IsNil())
						return InterpretActionStatus(statusField);
					return NodeStatus::Success;
				}

				const ScriptValue entityVal = BoxEntityValue(bindings, ctx.Self);
				const BtProxyContext btProxy = BuildBtProxy(vm, bindings, ctx);

				if (!state.Entered)
				{
					state.Entered = true;
					ScriptFunctionRef enterFn;
					if (moduleTable.GetField("OnEnter").AsFunction(&enterFn) && enterFn.IsValid())
					{
						const ScriptValue enterArgs[] = { entityVal, btProxy.ProxyValue, state.BlackboardTable.ToValue() };
						std::string enterErr;
						const bool enterOk = enterFn.Call(enterArgs, 3, nullptr, &enterErr);
						SyncLuaToBlackboard(vm, bindings, state.BlackboardTable, ctx.Board);
						SyncBtProxyFallback(bindings, btProxy, ctx);
						if (!enterOk)
						{
							state.Entered = false;
							if (Log::GetCoreLogger())
								WLD_CORE_ERROR("[BT ScriptAction '{}'] OnEnter failed: {}", resolvedPath, enterErr);
							ScriptEngine::RecordScriptError("[BT ScriptAction '" + resolvedPath + "'] OnEnter failed: " + enterErr);
							return NodeStatus::Failure;
						}
					}
				}

				const ScriptValue tickArgs[] = {
					entityVal,
					btProxy.ProxyValue,
					state.BlackboardTable.ToValue(),
					ScriptValue::Number(static_cast<double>(ctx.Dt))
				};
				ScriptValue result;
				std::string tickErr;
				const bool tickOk = tickFn.Call(tickArgs, 4, &result, &tickErr);
				SyncLuaToBlackboard(vm, bindings, state.BlackboardTable, ctx.Board);
				SyncBtProxyFallback(bindings, btProxy, ctx);

				if (!tickOk)
				{
					if (Log::GetCoreLogger())
						WLD_CORE_ERROR("[BT ScriptAction '{}'] OnTick failed: {}", resolvedPath, tickErr);
					ScriptEngine::RecordScriptError("[BT ScriptAction '" + resolvedPath + "'] OnTick failed: " + tickErr);
					InvokeExit(moduleTable, resolvedPath, vm, bindings, ctx, state, entityVal, btProxy, "Failure");
					state.Entered = false;
					return NodeStatus::Failure;
				}

				const NodeStatus status = InterpretActionStatus(result);
				if (status != NodeStatus::Running)
				{
					InvokeExit(moduleTable, resolvedPath, vm, bindings, ctx, state, entityVal, btProxy,
						status == NodeStatus::Success ? "Completed" : "Failure");
					state.Entered = false;
				}
				return status;
			}

			void OnAbort(BehaviorContext& ctx) override
			{
				ExitIfEntered(ctx, "Aborted", false);
			}

			void Reset(BehaviorContext& ctx) override
			{
				ExitIfEntered(ctx, "Aborted", false);
			}

			void Shutdown(BehaviorContext& ctx) override
			{
				ExitIfEntered(ctx, "Aborted", true);
			}

		private:
			struct EntityRunState
			{
				bool Entered = false;
				ScriptTableRef BlackboardTable;
			};

			void InvokeExit(const ScriptTableRef& moduleTable, const std::string& resolvedPath,
				LuauVm& vm, ScriptBindingContext& bindings, BehaviorContext& ctx,
				EntityRunState& state, const ScriptValue& entityVal, const BtProxyContext& btProxy,
				const char* reason)
			{
				ScriptFunctionRef exitFn;
				if (!moduleTable.GetField("OnExit").AsFunction(&exitFn) || !exitFn.IsValid())
					return;
				const ScriptValue exitArgs[] = {
					entityVal,
					btProxy.ProxyValue,
					state.BlackboardTable.ToValue(),
					ScriptValue::String(reason)
				};
				std::string exitErr;
				const bool exitOk = exitFn.Call(exitArgs, 4, nullptr, &exitErr);
				SyncLuaToBlackboard(vm, bindings, state.BlackboardTable, ctx.Board);
				SyncBtProxyFallback(bindings, btProxy, ctx);
				if (!exitOk)
				{
					if (Log::GetCoreLogger())
						WLD_CORE_ERROR("[BT ScriptAction '{}'] OnExit('{}') failed: {}", resolvedPath, reason, exitErr);
					ScriptEngine::RecordScriptError("[BT ScriptAction '" + resolvedPath + "'] OnExit('" + std::string(reason) + "') failed: " + exitErr);
				}
			}

			void ExitIfEntered(BehaviorContext& ctx, const char* reason, bool eraseEntry)
			{
				const uint64_t key = EntityRunKey(ctx);
				const auto it = m_EntityStates.find(key);
				if (it == m_EntityStates.end())
					return;
				if (it->second.Entered && !m_ScriptPath.empty() && ScriptEngine::IsInitialized())
				{
					ActiveSceneGuard sceneGuard(&ctx.CurrentScene);
					ScriptTableRef moduleTable;
					std::string resolvedPath;
					if (LoadBtScriptModule(m_ScriptPath, true, moduleTable, resolvedPath, nullptr))
					{
						LuauVm& vm = ScriptEngine::GetState();
						ScriptBindingContext& bindings = ScriptEngine::GetBindingContext();
						SyncBlackboardToLua(vm, bindings, ctx.Board, it->second.BlackboardTable);
						const ScriptValue entityVal = BoxEntityValue(bindings, ctx.Self);
						const BtProxyContext btProxy = BuildBtProxy(vm, bindings, ctx);
						InvokeExit(moduleTable, resolvedPath, vm, bindings, ctx, it->second, entityVal, btProxy, reason);
					}
					it->second.Entered = false;
				}
				if (eraseEntry)
					m_EntityStates.erase(it);
			}

			std::string m_ScriptPath;
			std::unordered_map<uint64_t, EntityRunState> m_EntityStates;
		};
		std::shared_ptr<BehaviorNode> CreateConditionNode(const BehaviorTreeNodeDesc& desc)
		{
			std::string type = desc.ConditionType;
			float param = desc.FloatParam;

			if (type == "HealthBelow")
			{
				return std::make_shared<ConditionNode>([param](BehaviorContext& ctx) {
					if (!ctx.Self.HasComponent<HealthComponent>())
						return false;
					float hp = ctx.Self.GetComponent<HealthComponent>().CurrentHealth;
					float threshold = param > 0.0f ? param : 60.0f;
					return hp < threshold;
				});
			}
			else if (type == "HealthAbove")
			{
				return std::make_shared<ConditionNode>([param](BehaviorContext& ctx) {
					if (!ctx.Self.HasComponent<HealthComponent>())
						return false;
					float hp = ctx.Self.GetComponent<HealthComponent>().CurrentHealth;
					return hp > param;
				});
			}
			else if (type == "HasTarget")
			{
				return std::make_shared<ConditionNode>([](BehaviorContext& ctx) {
					if (ctx.Board.HasKey("TargetEntity"))
					{
						uint32_t ent = ctx.Board.Get<uint32_t>("TargetEntity", 0);
						if (ent != 0 && ent != static_cast<uint32_t>(entt::null))
							return true;
					}
					return ctx.Component.TargetEntity != 0 && ctx.Component.TargetEntity != static_cast<uint32_t>(entt::null);
				});
			}
			else if (type == "TargetInRange" || type == "IsEnemyInRange")
			{
				return std::make_shared<ConditionNode>([param](BehaviorContext& ctx) {
					if (!ctx.Self.HasComponent<TransformComponent>())
						return false;

					const auto& tr = ctx.Self.GetComponent<TransformComponent>();
					glm::vec3 selfPos = tr.Location;
					glm::vec3 targetPos = ctx.Board.Get<glm::vec3>("TargetPos", ctx.Component.BlackboardTargetPos);

					uint32_t targetId = ctx.Board.Get<uint32_t>("TargetEntity", ctx.Component.TargetEntity);
					if (targetId != 0 && targetId != static_cast<uint32_t>(entt::null))
					{
						Entity targetEntity(&ctx.CurrentScene, static_cast<entt::entity>(targetId));
						if (targetEntity.IsValid() && targetEntity.HasComponent<TransformComponent>())
						{
							targetPos = targetEntity.GetComponent<TransformComponent>().Location;
						}
					}

					float range = param > 0.0f ? param : 5.0f;
					float dist = glm::length(targetPos - selfPos);
					return dist <= range;
				});
			}
			else if (type == "TimerElapsed" || type == "TimerExceeded")
			{
				return std::make_shared<ConditionNode>([param](BehaviorContext& ctx) {
					return ctx.Component.ExecutionTimer >= param;
				});
			}
			else if (type == "BlackboardTagEquals")
			{
				uint32_t tag = static_cast<uint32_t>(param);
				return std::make_shared<ConditionNode>([tag](BehaviorContext& ctx) {
					uint32_t actualTag = ctx.Board.Get<uint32_t>("Tag", ctx.Component.BlackboardTag);
					return actualTag == tag;
				});
			}
			else if (type == "BlackboardValueAbove" || type == "BlackboardValueGreater")
			{
				return std::make_shared<ConditionNode>([param](BehaviorContext& ctx) {
					float actualVal = ctx.Board.Get<float>("Value", ctx.Component.BlackboardValue);
					return actualVal > param;
				});
			}
			else if (type == "BlackboardValueBelow" || type == "BlackboardValueLess")
			{
				return std::make_shared<ConditionNode>([param](BehaviorContext& ctx) {
					float actualVal = ctx.Board.Get<float>("Value", ctx.Component.BlackboardValue);
					return actualVal < param;
				});
			}
			else if (type == "ScriptCondition")
			{
				return std::make_shared<ScriptConditionNode>(desc.StringParam);
			}
			else if (type == "AlwaysFalse")
			{
				return std::make_shared<ConditionNode>([](BehaviorContext&) { return false; });
			}
			else
			{
				return std::make_shared<ConditionNode>([](BehaviorContext&) { return true; });
			}
		}

		std::shared_ptr<BehaviorNode> CreateActionNode(const BehaviorTreeNodeDesc& desc)
		{
			std::string type = desc.ActionType;
			float param = desc.FloatParam;

			if (type == "SeekSmartObject")
			{
				return std::make_shared<ActionNode>([param](BehaviorContext& ctx) {
					if (ctx.Component.StateMachineState == 1 || ctx.Component.StateMachineState == 2)
						return NodeStatus::Success;

					if (!ctx.Self.HasComponent<TransformComponent>())
						return NodeStatus::Failure;

					auto& tr = ctx.Self.GetComponent<TransformComponent>();
					float radius = param > 0.0f ? param : 50.0f;
					entt::entity targetSo = SmartObjectSystem::FindNearestAvailableSlot(ctx.CurrentScene, tr.Location, 1, radius);
					if (targetSo == entt::null) {
						targetSo = SmartObjectSystem::FindNearestAvailableSlot(ctx.CurrentScene, tr.Location, 0, radius);
					}
					if (targetSo == entt::null)
						return NodeStatus::Failure;

					bool claimed = SmartObjectSystem::ClaimSlot(ctx.CurrentScene, targetSo, (entt::entity)ctx.Self);
					if (claimed)
					{
						ctx.Component.StateMachineState = 1;
						ctx.Component.TargetEntity = static_cast<uint32_t>(targetSo);
						glm::vec3 slotPos = SmartObjectSystem::GetSlotWorldPosition(ctx.CurrentScene, targetSo);
						ctx.Component.BlackboardTargetPos = slotPos;
						ctx.Component.ExecutionTimer = 0.0f;

						ctx.Board.Set("TargetEntity", ctx.Component.TargetEntity);
						ctx.Board.Set("TargetPos", slotPos);
						return NodeStatus::Success;
					}
					return NodeStatus::Failure;
				});
			}
else if (type == "UseSmartObject")
			{
				return std::make_shared<ActionNode>([param](BehaviorContext& ctx) {
					uint32_t targetRaw = ctx.Board.Get<uint32_t>("TargetEntity", ctx.Component.TargetEntity);
					if (ctx.Component.StateMachineState == 0 || targetRaw == static_cast<uint32_t>(entt::null))
						return NodeStatus::Failure;

					entt::entity targetSo = static_cast<entt::entity>(targetRaw);
					if (!ctx.Self.HasComponent<TransformComponent>() || !ctx.Self.HasComponent<HealthComponent>())
						return NodeStatus::Failure;

					auto& tr = ctx.Self.GetComponent<TransformComponent>();
					auto& health = ctx.Self.GetComponent<HealthComponent>();

					glm::vec3 slotPos = ctx.Board.Get<glm::vec3>("TargetPos", ctx.Component.BlackboardTargetPos);
					glm::vec3 diff = slotPos - tr.Location;
					float distSq = diff.x * diff.x + diff.z * diff.z;

					if (distSq > 0.16f)
					{
						ctx.Component.StateMachineState = 1; // Seek
						if (ctx.Self.HasComponent<NavMeshAgentComponent>())
						{
							auto& agent = ctx.Self.GetComponent<NavMeshAgentComponent>();
							agent.Destination = slotPos;
							agent.Speed = 3.0f;
							agent.AutoRepath = 1;
						}
						else
						{
							float dist = std::sqrt(distSq);
							float speed = 3.0f;
							float dt = ctx.Dt > 0.0f ? ctx.Dt : 0.016f;
							float step = std::min(dist, speed * dt);
							tr.Location.x += (diff.x / dist) * step;
							tr.Location.z += (diff.z / dist) * step;
						}
						return NodeStatus::Running;
					}

					if (ctx.Component.StateMachineState != 2)
					{
						bool used = SmartObjectSystem::UseSlot(ctx.CurrentScene, targetSo, (entt::entity)ctx.Self);
						if (used)
						{
							ctx.Component.StateMachineState = 2; // Use
							ctx.Component.ExecutionTimer = 0.0f;
						}
						else
						{
							ctx.Component.StateMachineState = 0;
							ctx.Component.TargetEntity = static_cast<uint32_t>(entt::null);
							ctx.Board.Set("TargetEntity", uint32_t(0));
							return NodeStatus::Failure;
						}
					}

					ctx.Component.ExecutionTimer += (ctx.Dt > 0.0f ? ctx.Dt : 0.016f);
					if (ctx.Component.ExecutionTimer < 1.0f)
					{
						return NodeStatus::Running;
					}

					float healAmount = param > 0.0f ? param : 60.0f;
					DamageSystem::Heal(health, healAmount);
					SmartObjectSystem::ReleaseSlot(ctx.CurrentScene, targetSo);
					ctx.Component.StateMachineState = 3;
					ctx.Component.BlackboardValue += 1.0f;
					ctx.Component.TargetEntity = static_cast<uint32_t>(entt::null);
					ctx.Component.ExecutionTimer = 0.0f;

					ctx.Board.Set("TargetEntity", uint32_t(0));
					ctx.Board.Set("Value", ctx.Component.BlackboardValue);
					return NodeStatus::Success;
				});
			}
			else if (type == "Patrol")
			{
				return std::make_shared<ActionNode>([param](BehaviorContext& ctx) {
					ctx.Component.StateMachineState = 0;
					if (!ctx.Self.HasComponent<TransformComponent>())
						return NodeStatus::Failure;

					auto& tr = ctx.Self.GetComponent<TransformComponent>();
					float radius = param > 0.0f ? param : 10.0f;

					if (ctx.Self.HasComponent<NavMeshAgentComponent>())
					{
						auto& agent = ctx.Self.GetComponent<NavMeshAgentComponent>();
						if (agent.ReachedDestination != 0)
						{
							agent.ReachedDestination = 0;
							agent.HasPath = 0;
							return NodeStatus::Success;
						}
						if (agent.HasPath == 0)
						{
							const auto& navMesh = ctx.CurrentScene.GetNavMesh();
							glm::vec3 nextPatrolPos = tr.Location;
							if (navMesh && navMesh->GetPolygonCount() > 0)
							{
								navMesh->GetRandomPointAround(tr.Location, radius, nextPatrolPos);
							}
							else
							{
								float angle = static_cast<float>(rand() % 360) * 0.0174533f;
								nextPatrolPos = tr.Location + glm::vec3(std::cos(angle) * radius * 0.5f, 0.0f, std::sin(angle) * radius * 0.5f);
							}
							agent.Destination = nextPatrolPos;
							agent.AutoRepath = 1;
							agent.ReachedDestination = 0;
							ctx.Board.Set("TargetPos", nextPatrolPos);
							ctx.Component.BlackboardTargetPos = nextPatrolPos;
						}
						return NodeStatus::Running;
					}

					float dir = (ctx.Component.BlackboardTag == 1) ? -1.0f : 1.0f;
					float speed = param > 0.0f ? param : 2.0f;
					float dt = ctx.Dt > 0.0f ? ctx.Dt : 0.016f;
					tr.Location.x += dir * speed * dt;
					if (tr.Location.x >= 3.0f) { tr.Location.x = 3.0f; ctx.Component.BlackboardTag = 1; }
					else if (tr.Location.x <= -3.0f) { tr.Location.x = -3.0f; ctx.Component.BlackboardTag = 0; }
					ctx.Board.Set("Tag", ctx.Component.BlackboardTag);
					return NodeStatus::Success;
				});
			}
			else if (type == "MoveToTarget" || type == "MoveTo")
			{
				return std::make_shared<ActionNode>([param](BehaviorContext& ctx) {
					if (!ctx.Self.HasComponent<TransformComponent>())
						return NodeStatus::Failure;

					auto& tr = ctx.Self.GetComponent<TransformComponent>();
					glm::vec3 targetPos = ctx.Board.Get<glm::vec3>("TargetPos", ctx.Component.BlackboardTargetPos);

					uint32_t targetId = ctx.Board.Get<uint32_t>("TargetEntity", ctx.Component.TargetEntity);
					if (targetId != 0 && targetId != static_cast<uint32_t>(entt::null))
					{
						Entity targetEntity(&ctx.CurrentScene, static_cast<entt::entity>(targetId));
						if (targetEntity.IsValid() && targetEntity.HasComponent<TransformComponent>())
						{
							targetPos = targetEntity.GetComponent<TransformComponent>().Location;
							ctx.Board.Set("TargetPos", targetPos);
							ctx.Component.BlackboardTargetPos = targetPos;
						}
					}

					ctx.Component.StateMachineState = 1; // Moving

					if (ctx.Self.HasComponent<NavMeshAgentComponent>())
					{
						auto& agent = ctx.Self.GetComponent<NavMeshAgentComponent>();
						agent.Destination = targetPos;
						if (param > 0.0f) agent.Speed = param;
						agent.AutoRepath = 1;

						if (agent.ReachedDestination != 0)
						{
							return NodeStatus::Success;
						}
						return NodeStatus::Running;
					}

					glm::vec3 diff = targetPos - tr.Location;
					float dist = glm::length(diff);
					float speed = param > 0.0f ? param : 3.0f;
					float dt = ctx.Dt > 0.0f ? ctx.Dt : 0.016f;
					float step = speed * dt;

					if (dist <= 0.05f || step >= dist)
					{
						tr.Location = targetPos;
						return NodeStatus::Success;
					}

					tr.Location += (diff / dist) * step;
					return NodeStatus::Running;
				});
			}
			else if (type == "FindTacticalCover" || type == "RunEQSQuery")
			{
				std::string modeStr = "Cover";
				if (!desc.StringParam.empty())
					modeStr = desc.StringParam;

				return std::make_shared<ActionNode>(
					[param, modeStr](BehaviorContext& ctx) -> NodeStatus {
						if (!ctx.Self.HasComponent<TransformComponent>())
							return NodeStatus::Failure;

						if (ctx.Board.Get<bool>("EQSQueryPending", false))
						{
							return NodeStatus::Running;
						}

						if (ctx.Board.HasKey("EQSQueryCompleted") && ctx.Board.Get<bool>("EQSQueryCompleted", false))
						{
							ctx.Board.Set("EQSQueryCompleted", false);
							bool success = ctx.Board.Get<bool>("EQSQuerySuccess", false);
							if (success)
							{
								ctx.Component.BlackboardTargetPos = ctx.Board.Get<glm::vec3>("TargetPos", ctx.Component.BlackboardTargetPos);
								ctx.Component.BlackboardValue = ctx.Board.Get<float>("Value", ctx.Component.BlackboardValue);
								ctx.Component.BlackboardTag = static_cast<uint32_t>(ctx.Board.Get<int32_t>("Tag", 88));

								return NodeStatus::Success;
							}
							return NodeStatus::Failure;
						}

						auto& tr = ctx.Self.GetComponent<TransformComponent>();
						uint32_t querierRaw = static_cast<uint32_t>((entt::entity)ctx.Self);
						uint32_t threatHint = 0;
						float radius = param > 0.0f ? param : 25.0f;
						float spacing = 1.5f;
						EQSQueryMode queryMode = EQSQueryMode::Cover;
						if (modeStr == "Flank") queryMode = EQSQueryMode::Flank;
						else if (modeStr == "Retreat") queryMode = EQSQueryMode::Retreat;

						uint8_t genMode = 0;


						glm::vec3 threatPos(0.0f);
						uint32_t resolvedThreatRaw = 0;
						EQSCoverSystem::ResolveSceneThreatPosition(ctx.CurrentScene, querierRaw, threatHint, tr.Location, threatPos, &resolvedThreatRaw);

						std::vector<CoverBox> obstacles;
						EQSCoverSystem::GatherSceneObstacles(ctx.CurrentScene, querierRaw, resolvedThreatRaw, obstacles);

						std::shared_ptr<EQS::EQSQuery> query;
						if (modeStr.rfind(".weqs") != std::string::npos)
						{
							auto eqAsset = EQS::EQSAsset::GetOrLoad(modeStr);
							if (eqAsset)
								query = eqAsset->BuildQuery(resolvedThreatRaw);
						}
						if (!query)
						{
							if (queryMode == EQSQueryMode::Flank)
								query = EQSCoverSystem::BuildPresetFlankQuery(genMode);
							else if (queryMode == EQSQueryMode::Retreat)
								query = EQSCoverSystem::BuildPresetRetreatQuery(genMode);
							else
								query = EQSCoverSystem::BuildPresetCoverQuery(genMode);
						}

						EQS::EQSQueryContext queryCtx;
						queryCtx.ScenePtr = &ctx.CurrentScene;
						queryCtx.QuerierPos = tr.Location;
						queryCtx.QuerierEntityRaw = querierRaw;
						queryCtx.ThreatPos = threatPos;
						queryCtx.ThreatEntityHint = resolvedThreatRaw;
						queryCtx.QueryRadius = radius;
						queryCtx.GridSpacing = spacing;
						queryCtx.Obstacles = std::move(obstacles);

						uint32_t reqId = EQS::EnvQueryManager::Get().RequestQuery(
							query, queryCtx,
							[weak = QueryBoard(ctx, querierRaw)](const EQS::EQSQueryResult& res) {
								auto board = weak.lock();
								if (board)
								{
									if (res.Success)
									{
										board->Set("TargetPos", res.BestPosition);
										board->Set("CoverPos", res.BestPosition);
										board->Set("Value", res.BestScore);
										board->Set("Tag", static_cast<int32_t>(88));
										board->Set("EQSQuerySuccess", true);
									}
									else
									{
										board->Set("EQSQuerySuccess", false);
									}
									board->Set("EQSQueryPending", false);
									board->Set("EQSQueryCompleted", true);
								}
							}
						);

						ctx.Board.Set("EQSQueryPending", true);
						ctx.Board.Set("EQSQueryCompleted", false);
						ctx.Board.Set("EQSQuerySuccess", false);
						ctx.Board.Set("EQSActiveReqId", static_cast<int32_t>(reqId));
						return NodeStatus::Running;
					},
					[](BehaviorContext& ctx) {
						if (ctx.Board.Get<bool>("EQSQueryPending", false))
						{
							uint32_t reqId = static_cast<uint32_t>(ctx.Board.Get<int32_t>("EQSActiveReqId", 0));
							if (reqId != 0)
								EQS::EnvQueryManager::Get().CancelRequest(reqId);
							ctx.Board.Set("EQSQueryPending", false);
							ctx.Board.Set("EQSQueryCompleted", false);
						}
					}
				);
			}
			else if (type == "MoveToEQSPosition")
			{
				return std::make_shared<ActionNode>(
					[param](BehaviorContext& ctx) -> NodeStatus {
						if (!ctx.Self.HasComponent<TransformComponent>())
							return NodeStatus::Failure;

						auto& tr = ctx.Self.GetComponent<TransformComponent>();
						glm::vec3 targetPos = ctx.Board.Get<glm::vec3>("CoverPos", ctx.Board.Get<glm::vec3>("TargetPos", ctx.Component.BlackboardTargetPos));

						if (ctx.Self.HasComponent<NavMeshAgentComponent>())
						{
							auto& agent = ctx.Self.GetComponent<NavMeshAgentComponent>();
							agent.Destination = targetPos;
							if (param > 0.0f) agent.Speed = param;
							agent.AutoRepath = 1;

							if (agent.ReachedDestination != 0)
							{
								return NodeStatus::Success;
							}
							return NodeStatus::Running;
						}

						glm::vec3 diff = targetPos - tr.Location;
						float dist = glm::length(diff);
						float speed = param > 0.0f ? param : 3.5f;
						float dt = ctx.Dt > 0.0f ? ctx.Dt : 0.016f;
						float step = speed * dt;

						if (dist <= 0.05f || step >= dist)
						{
							tr.Location = targetPos;
							return NodeStatus::Success;
						}

						tr.Location += (diff / dist) * step;
						return NodeStatus::Running;
					},
					[](BehaviorContext& ctx) {
						if (ctx.Self.HasComponent<NavMeshAgentComponent>())
						{
							auto& agent = ctx.Self.GetComponent<NavMeshAgentComponent>();
							agent.HasPath = 0;
						}
					}
				);
			}
			else if (type == "ExecuteEQSTacticalAction")
			{
				std::string modeStr = desc.StringParam.empty() ? "Cover" : desc.StringParam;
				return std::make_shared<ActionNode>(
					[param, modeStr](BehaviorContext& ctx) -> NodeStatus {
						if (!ctx.Self.HasComponent<TransformComponent>())
							return NodeStatus::Failure;

						if (ctx.Board.Get<bool>("EQSQueryPending", false))
						{
							return NodeStatus::Running;
						}

						if (!ctx.Board.HasKey("CoverPos") && !ctx.Board.Get<bool>("EQSQueryCompleted", false))
						{
							auto& tr = ctx.Self.GetComponent<TransformComponent>();
							uint32_t querierRaw = static_cast<uint32_t>((entt::entity)ctx.Self);
							uint32_t threatHint = 0;
							float radius = 25.0f;
							float spacing = 1.5f;
							EQSQueryMode queryMode = (modeStr == "Flank") ? EQSQueryMode::Flank
								: ((modeStr == "Retreat") ? EQSQueryMode::Retreat : EQSQueryMode::Cover);


							glm::vec3 threatPos(0.0f);
							uint32_t resolvedThreatRaw = 0;
							EQSCoverSystem::ResolveSceneThreatPosition(ctx.CurrentScene, querierRaw, threatHint, tr.Location, threatPos, &resolvedThreatRaw);

							std::vector<CoverBox> obstacles;
							EQSCoverSystem::GatherSceneObstacles(ctx.CurrentScene, querierRaw, resolvedThreatRaw, obstacles);

							std::shared_ptr<EQS::EQSQuery> query;
							if (modeStr.rfind(".weqs") != std::string::npos)
							{
								auto eqAsset = EQS::EQSAsset::GetOrLoad(modeStr);
								if (eqAsset)
									query = eqAsset->BuildQuery(resolvedThreatRaw);
							}
							if (!query)
							{
								query = (queryMode == EQSQueryMode::Flank)
									? EQSCoverSystem::BuildPresetFlankQuery(0)
									: ((queryMode == EQSQueryMode::Retreat)
										? EQSCoverSystem::BuildPresetRetreatQuery(0)
										: EQSCoverSystem::BuildPresetCoverQuery(0));
							}

							EQS::EQSQueryContext queryCtx;
							queryCtx.ScenePtr = &ctx.CurrentScene;
							queryCtx.QuerierPos = tr.Location;
							queryCtx.QuerierEntityRaw = querierRaw;
							queryCtx.ThreatPos = threatPos;
							queryCtx.ThreatEntityHint = resolvedThreatRaw;
							queryCtx.QueryRadius = radius;
							queryCtx.GridSpacing = spacing;
							queryCtx.Obstacles = std::move(obstacles);

							uint32_t reqId = EQS::EnvQueryManager::Get().RequestQuery(
								query, queryCtx,
								[weak = QueryBoard(ctx, querierRaw)](const EQS::EQSQueryResult& res) {
									auto board = weak.lock();
									if (board)
									{
										if (res.Success)
										{
											board->Set("TargetPos", res.BestPosition);
											board->Set("CoverPos", res.BestPosition);
											board->Set("Value", res.BestScore);
											board->Set("Tag", static_cast<int32_t>(88));
											board->Set("EQSQuerySuccess", true);
										}
										else
										{
											board->Set("EQSQuerySuccess", false);
										}
										board->Set("EQSQueryPending", false);
										board->Set("EQSQueryCompleted", true);
									}
								}
							);

							ctx.Board.Set("EQSQueryPending", true);
							ctx.Board.Set("EQSQueryCompleted", false);
							ctx.Board.Set("EQSActiveReqId", static_cast<int32_t>(reqId));
							return NodeStatus::Running;
						}

						if (ctx.Board.Get<bool>("EQSQueryCompleted", false))
						{
							if (!ctx.Board.Get<bool>("EQSQuerySuccess", false))
							{
								ctx.Board.Set("EQSQueryCompleted", false);
								return NodeStatus::Failure;
							}
						}

						glm::vec3 coverPos = ctx.Board.Get<glm::vec3>("CoverPos", ctx.Component.BlackboardTargetPos);
						if (ctx.Self.HasComponent<NavMeshAgentComponent>())
						{
							auto& agent = ctx.Self.GetComponent<NavMeshAgentComponent>();
							agent.Destination = coverPos;
							if (param > 0.0f) agent.Speed = param;
							agent.AutoRepath = 1;

							if (agent.ReachedDestination != 0)
							{
								ctx.Board.Set("EQSQueryCompleted", false);
								return NodeStatus::Success;
							}
							return NodeStatus::Running;
						}

						auto& tr = ctx.Self.GetComponent<TransformComponent>();
						glm::vec3 diff = coverPos - tr.Location;
						float dist = glm::length(diff);
						float speed = param > 0.0f ? param : 3.5f;
						float dt = ctx.Dt > 0.0f ? ctx.Dt : 0.016f;
						float step = speed * dt;

						if (dist <= 0.05f || step >= dist)
						{
							tr.Location = coverPos;
							ctx.Board.Set("EQSQueryCompleted", false);
							return NodeStatus::Success;
						}

						tr.Location += (diff / dist) * step;
						return NodeStatus::Running;
					},
					[](BehaviorContext& ctx) {
						if (ctx.Board.Get<bool>("EQSQueryPending", false))
						{
							uint32_t reqId = static_cast<uint32_t>(ctx.Board.Get<int32_t>("EQSActiveReqId", 0));
							if (reqId != 0)
								EQS::EnvQueryManager::Get().CancelRequest(reqId);
							ctx.Board.Set("EQSQueryPending", false);
							ctx.Board.Set("EQSQueryCompleted", false);
						}
						if (ctx.Self.HasComponent<NavMeshAgentComponent>())
						{
							auto& agent = ctx.Self.GetComponent<NavMeshAgentComponent>();
							agent.HasPath = 0;
						}
					}
				);
			}
			else if (type == "Wait")
			{
				return std::make_shared<ActionNode>(
					[param](BehaviorContext& ctx) {
						ctx.Component.ExecutionTimer += (ctx.Dt > 0.0f ? ctx.Dt : 0.016f);
						if (ctx.Component.ExecutionTimer >= param)
						{
							ctx.Component.ExecutionTimer = 0.0f;
							return NodeStatus::Success;
						}
						return NodeStatus::Running;
					},
					[](BehaviorContext& ctx) {
						ctx.Component.ExecutionTimer = 0.0f;
					}
				);
			}
			else if (type == "SetBlackboardValue")
			{
				return std::make_shared<ActionNode>([param, desc](BehaviorContext& ctx) {
					std::string keyName = desc.StringParam.empty() ? "Value" : desc.StringParam;
					ctx.Board.Set(keyName, param);
					ctx.Component.BlackboardValue = param;
					return NodeStatus::Success;
				});
			}
			else if (type == "IncrementBlackboardValue")
			{
				return std::make_shared<ActionNode>([param, desc](BehaviorContext& ctx) {
					std::string keyName = desc.StringParam.empty() ? "Value" : desc.StringParam;
					float cur = ctx.Board.Get<float>(keyName, ctx.Component.BlackboardValue);
					cur += (param != 0.0f ? param : 1.0f);
					ctx.Board.Set(keyName, cur);
					ctx.Component.BlackboardValue = cur;
					return NodeStatus::Success;
				});
			}
			else if (type == "SetBlackboardTag")
			{
				return std::make_shared<ActionNode>([param, desc](BehaviorContext& ctx) {
					uint32_t tag = static_cast<uint32_t>(param);
					std::string keyName = desc.StringParam.empty() ? "Tag" : desc.StringParam;
					ctx.Board.Set(keyName, tag);
					ctx.Component.BlackboardTag = tag;
					return NodeStatus::Success;
				});
			}
			else if (type == "ResetTimer")
			{
				return std::make_shared<ActionNode>([](BehaviorContext& ctx) {
					ctx.Component.ExecutionTimer = 0.0f;
					return NodeStatus::Success;
				});
			}
			else if (type == "ScriptAction")
			{
				return std::make_shared<ScriptActionNode>(desc.StringParam);
			}
			else
			{
				return std::make_shared<ActionNode>([](BehaviorContext&) {
					return NodeStatus::Success;
				});
			}
		}

		std::shared_ptr<BehaviorNode> BuildSubtree(
			uint32_t nodeId,
			const std::vector<BehaviorTreeNodeDesc>& nodes,
			std::unordered_set<uint32_t>& visited)
		{
			if (visited.count(nodeId) > 0)
				return nullptr;
			visited.insert(nodeId);

			const BehaviorTreeNodeDesc* pDesc = nullptr;
			for (const auto& n : nodes)
			{
				if (n.Id == nodeId)
				{
					pDesc = &n;
					break;
				}
			}
			if (!pDesc)
				return nullptr;

			const auto& desc = *pDesc;
			switch (desc.Kind)
			{
			case BehaviorTreeNodeKind::Selector:
			{
				auto sel = std::make_shared<SelectorNode>();
				sel->SetNodeId(desc.Id);
				sel->SetName(desc.Title);
				for (const auto& n : nodes)
				{
					if (n.ParentId == desc.Id)
					{
						auto child = BuildSubtree(n.Id, nodes, visited);
						if (child) sel->AddChild(child);
					}
				}
				return sel;
			}
			case BehaviorTreeNodeKind::Sequence:
			{
				auto seq = std::make_shared<SequenceNode>();
				seq->SetNodeId(desc.Id);
				seq->SetName(desc.Title);
				for (const auto& n : nodes)
				{
					if (n.ParentId == desc.Id)
					{
						auto child = BuildSubtree(n.Id, nodes, visited);
						if (child) seq->AddChild(child);
					}
				}
				return seq;
			}
			case BehaviorTreeNodeKind::Parallel:
			{
				auto par = std::make_shared<ParallelNode>();
				par->SetNodeId(desc.Id);
				par->SetName(desc.Title);
				for (const auto& n : nodes)
				{
					if (n.ParentId == desc.Id)
					{
						auto child = BuildSubtree(n.Id, nodes, visited);
						if (child) par->AddChild(child);
					}
				}
				return par;
			}
			case BehaviorTreeNodeKind::Decorator:
			{
				std::shared_ptr<BehaviorNode> childNode = nullptr;
				for (const auto& n : nodes)
				{
					if (n.ParentId == desc.Id)
					{
						childNode = BuildSubtree(n.Id, nodes, visited);
						break;
					}
				}
				auto dec = std::make_shared<BlackboardConditionDecorator>(
					desc.StringParam.empty() ? "TargetPos" : desc.StringParam,
					desc.CompOp,
					desc.FloatParam,
					childNode,
					desc.AbortMode);
				dec->SetNodeId(desc.Id);
				dec->SetName(desc.Title);
				return dec;
			}
			case BehaviorTreeNodeKind::Condition:
			{
				auto cond = CreateConditionNode(desc);
				if (cond)
				{
					cond->SetNodeId(desc.Id);
					cond->SetName(desc.Title);
				}
				return cond;
			}
			case BehaviorTreeNodeKind::Action:
			{
				auto act = CreateActionNode(desc);
				if (act)
				{
					act->SetNodeId(desc.Id);
					act->SetName(desc.Title);
				}
				return act;
			}
			default:
				return nullptr;
			}
		}
	}

	void BehaviorTreeAsset::Clear()
	{
		m_Nodes.clear();
		m_BlackboardKeys.clear();
		m_BlackboardAssetPath.clear();
	}

	void BehaviorTreeAsset::SetDefaultTemplate()
	{
		Clear();

		m_BlackboardKeys = {
			{ "TargetPos", "Vector3", "0,0,0" },
			{ "ExecutionTimer", "Float", "0.0" },
			{ "TargetEntity", "Entity", "0" },
			{ "PatrolSpeed", "Float", "2.0" }
		};

		BehaviorTreeNodeDesc root;
		root.Id = 1;
		root.ParentId = 0;
		root.Kind = BehaviorTreeNodeKind::Selector;
		root.Title = "Root Selector";
		root.Description = "Root selector evaluating heal and patrol branches";

		BehaviorTreeNodeDesc healSeq;
		healSeq.Id = 2;
		healSeq.ParentId = 1;
		healSeq.Kind = BehaviorTreeNodeKind::Sequence;
		healSeq.Title = "Emergency Heal";
		healSeq.Description = "Seek and use health smart object when low HP";

		BehaviorTreeNodeDesc lowHpCond;
		lowHpCond.Id = 3;
		lowHpCond.ParentId = 2;
		lowHpCond.Kind = BehaviorTreeNodeKind::Condition;
		lowHpCond.Title = "Low Health Check";
		lowHpCond.Description = "Check if CurrentHealth < 60";
		lowHpCond.ConditionType = "HealthBelow";
		lowHpCond.FloatParam = 60.0f;

		BehaviorTreeNodeDesc seekAction;
		seekAction.Id = 4;
		seekAction.ParentId = 2;
		seekAction.Kind = BehaviorTreeNodeKind::Action;
		seekAction.Title = "Seek Smart Object";
		seekAction.Description = "Find and claim nearest medical station";
		seekAction.ActionType = "SeekSmartObject";
		seekAction.FloatParam = 50.0f;

		BehaviorTreeNodeDesc useAction;
		useAction.Id = 5;
		useAction.ParentId = 2;
		useAction.Kind = BehaviorTreeNodeKind::Action;
		useAction.Title = "Use Smart Object";
		useAction.Description = "Approach and use medical station to heal";
		useAction.ActionType = "UseSmartObject";
		useAction.FloatParam = 60.0f;

		BehaviorTreeNodeDesc patrolAction;
		patrolAction.Id = 6;
		patrolAction.ParentId = 1;
		patrolAction.Kind = BehaviorTreeNodeKind::Action;
		patrolAction.Title = "Patrol Area";
		patrolAction.Description = "NavMesh roaming patrol";
		patrolAction.ActionType = "Patrol";
		patrolAction.FloatParam = 10.0f;

		m_Nodes.push_back(std::move(root));
		m_Nodes.push_back(std::move(healSeq));
		m_Nodes.push_back(std::move(lowHpCond));
		m_Nodes.push_back(std::move(seekAction));
		m_Nodes.push_back(std::move(useAction));
		m_Nodes.push_back(std::move(patrolAction));
	}

	bool BehaviorTreeAsset::LoadFromFile(const std::string& path, std::string* error)
	{
		std::ifstream in(path, std::ios::binary);
		if (!in) { if (error) *error = "Cannot read " + path; return false; }
		std::ostringstream bytes;
		bytes << in.rdbuf();
		if (in.bad()) { if (error) *error = "Cannot read " + path; return false; }
		return FromYamlString(bytes.str(), error, path);
	}

	bool BehaviorTreeAsset::FromYamlString(const std::string& bytes, std::string* error, const std::string& path)
	{
		try
		{
			YAML::Node root = YAML::Load(bytes);
			if (!root || !root.IsMap() || !root["Nodes"].IsSequence())
			{
				if (error) *error = "Failed to parse YAML file: " + path;
				return false;
			}

			Clear();

			if (root["BlackboardAsset"])
			{
				m_BlackboardAssetPath = root["BlackboardAsset"].as<std::string>();
			}

			if (root["Blackboard"] && root["Blackboard"].IsSequence())
			{
				for (const auto& bbNode : root["Blackboard"])
				{
					BehaviorBlackboardKeyDesc keyDesc;
					if (bbNode["KeyName"]) keyDesc.KeyName = bbNode["KeyName"].as<std::string>();
					if (bbNode["TypeName"]) keyDesc.TypeName = bbNode["TypeName"].as<std::string>();
					if (bbNode["DefaultValue"])
					{
						try {
							keyDesc.DefaultValue = bbNode["DefaultValue"].as<std::string>();
						} catch (...) {
							std::stringstream ss;
							ss << bbNode["DefaultValue"];
							keyDesc.DefaultValue = ss.str();
						}
					}
					m_BlackboardKeys.push_back(std::move(keyDesc));
				}
			}

			if (root["Nodes"] && root["Nodes"].IsSequence())
			{
				for (const auto& nNode : root["Nodes"])
				{
					BehaviorTreeNodeDesc nodeDesc;
					if (nNode["Id"]) nodeDesc.Id = nNode["Id"].as<uint32_t>();
					if (nNode["ParentId"]) nodeDesc.ParentId = nNode["ParentId"].as<uint32_t>();
					if (nNode["Kind"]) nodeDesc.Kind = StringToKind(nNode["Kind"].as<std::string>());
					if (nNode["Title"]) nodeDesc.Title = nNode["Title"].as<std::string>();
					if (nNode["Description"]) nodeDesc.Description = nNode["Description"].as<std::string>();
					if (nNode["ConditionType"]) nodeDesc.ConditionType = nNode["ConditionType"].as<std::string>();
					if (nNode["ActionType"])
					{
						nodeDesc.ActionType = nNode["ActionType"].as<std::string>();
						if (nodeDesc.ActionType == "FindTacticalCover")
						{
							nodeDesc.ActionType = "RunEQSQuery";
						}
					}
					if (nNode["FloatParam"]) nodeDesc.FloatParam = nNode["FloatParam"].as<float>();
					if (nNode["StringParam"]) nodeDesc.StringParam = nNode["StringParam"].as<std::string>();
					if (nNode["AbortMode"]) nodeDesc.AbortMode = StringToAbortMode(nNode["AbortMode"].as<std::string>());
					if (nNode["CompOp"]) nodeDesc.CompOp = StringToConditionOp(nNode["CompOp"].as<std::string>());
					m_Nodes.push_back(std::move(nodeDesc));
				}
			}

			return true;
		}
		catch (const std::exception& e)
		{
			if (error) *error = e.what();
			return false;
		}
	}

	std::string BehaviorTreeAsset::ToYamlString() const
	{
		YAML::Emitter out;
		out << YAML::BeginMap;
		out << YAML::Key << "FormatVersion" << YAML::Value << 1;
		out << YAML::Key << "AssetType" << YAML::Value << "BehaviorTree";
		if (!m_BlackboardAssetPath.empty())
		{
			out << YAML::Key << "BlackboardAsset" << YAML::Value << m_BlackboardAssetPath;
		}

		out << YAML::Key << "Blackboard" << YAML::Value << YAML::BeginSeq;
		for (const auto& key : m_BlackboardKeys)
		{
			out << YAML::BeginMap;
			out << YAML::Key << "KeyName" << YAML::Value << key.KeyName;
			out << YAML::Key << "TypeName" << YAML::Value << key.TypeName;
			out << YAML::Key << "DefaultValue" << YAML::Value << key.DefaultValue;
			out << YAML::EndMap;
		}
		out << YAML::EndSeq;

		out << YAML::Key << "Nodes" << YAML::Value << YAML::BeginSeq;
		for (const auto& node : m_Nodes)
		{
			out << YAML::BeginMap;
			out << YAML::Key << "Id" << YAML::Value << node.Id;
			out << YAML::Key << "ParentId" << YAML::Value << node.ParentId;
			out << YAML::Key << "Kind" << YAML::Value << KindToString(node.Kind);
			out << YAML::Key << "Title" << YAML::Value << node.Title;
			out << YAML::Key << "Description" << YAML::Value << node.Description;
			out << YAML::Key << "ConditionType" << YAML::Value << node.ConditionType;
			out << YAML::Key << "ActionType" << YAML::Value << node.ActionType;
			out << YAML::Key << "FloatParam" << YAML::Value << node.FloatParam;
			out << YAML::Key << "StringParam" << YAML::Value << node.StringParam;
			out << YAML::Key << "AbortMode" << YAML::Value << AbortModeToString(node.AbortMode);
			out << YAML::Key << "CompOp" << YAML::Value << ConditionOpToString(node.CompOp);
			out << YAML::EndMap;
		}
		out << YAML::EndSeq;
		out << YAML::EndMap;
		return out.good() ? std::string(out.c_str()) + "\n" : std::string();
	}

	bool BehaviorTreeAsset::SaveToFile(const std::string& path, std::string* error) const
	{
		try
		{
			std::filesystem::path fsPath(path);
			if (fsPath.has_parent_path())
			{
				std::error_code ec;
				std::filesystem::create_directories(fsPath.parent_path(), ec);
			}

			const auto bytes = ToYamlString();
			std::ofstream fout(path, std::ios::binary | std::ios::trunc);
			fout << bytes;
			fout.close();
			if (!fout || bytes.empty())
			{
				if (error) *error = "Failed to write file: " + path;
				return false;
			}
			return true;
		}
		catch (const std::exception& e)
		{
			if (error) *error = e.what();
			return false;
		}
	}

	std::shared_ptr<BehaviorNode> BehaviorTreeAsset::InstantiateTree() const
	{
		if (m_Nodes.empty())
			return nullptr;

		uint32_t rootId = m_Nodes.front().Id;
		for (const auto& node : m_Nodes)
		{
			if (node.ParentId == 0)
			{
				rootId = node.Id;
				break;
			}
		}

		// Guard the recursive builder and the eight-level traversal state against invalid assets.
		std::unordered_map<uint32_t, uint32_t> parents;
		size_t roots = 0;
		for (const auto& node : m_Nodes)
		{
			if (!node.Id || !parents.emplace(node.Id, node.ParentId).second) return nullptr;
			if (!node.ParentId) ++roots;
		}
		if (roots != 1) return nullptr;
		for (const auto& node : m_Nodes)
		{
			uint32_t parent = node.ParentId;
			for (size_t depth = 0; parent; ++depth)
			{
				const auto it = parents.find(parent);
				if (it == parents.end() || depth >= 8) return nullptr;
				parent = it->second;
			}
		}
		std::unordered_set<uint32_t> visited;
		auto root = BuildSubtree(rootId, m_Nodes, visited);
		return visited.size() == m_Nodes.size() ? root : nullptr;
	}

	std::shared_ptr<Blackboard> BehaviorTreeAsset::InstantiateBlackboard() const
	{
		if (!m_BlackboardAssetPath.empty())
		{
			BlackboardAsset bbAsset;
			std::string err;
			std::filesystem::path resolvedPath = m_BlackboardAssetPath;
			if (resolvedPath.is_relative() && !std::filesystem::exists(resolvedPath))
			{
				if (m_BlackboardAssetPath.rfind("assets/", 0) == 0) resolvedPath = m_BlackboardAssetPath.substr(7);
				resolvedPath = Paths::AssetRoot() / resolvedPath;
			}
			if (bbAsset.LoadFromFile(resolvedPath.string(), &err))
			{
				return bbAsset.Instantiate();
			}
			return nullptr;
		}

		auto bb = std::make_shared<Blackboard>();
		for (const auto& key : m_BlackboardKeys)
		{
			BlackboardKeyType ktype = BlackboardKeyType::Float;
			if (key.TypeName == "Bool") ktype = BlackboardKeyType::Bool;
			else if (key.TypeName == "Int" || key.TypeName == "Int32") ktype = BlackboardKeyType::Int32;
			else if (key.TypeName == "Float") ktype = BlackboardKeyType::Float;
			else if (key.TypeName == "Double") ktype = BlackboardKeyType::Double;
			else if (key.TypeName == "Vector2" || key.TypeName == "Vec2") ktype = BlackboardKeyType::Vector2;
			else if (key.TypeName == "Vector3" || key.TypeName == "Vec3") ktype = BlackboardKeyType::Vector3;
			else if (key.TypeName == "Vector4" || key.TypeName == "Vec4" || key.TypeName == "Color" || key.TypeName == "Quat") ktype = BlackboardKeyType::Vector4;
			else if (key.TypeName == "Entity") ktype = BlackboardKeyType::Entity;
			else if (key.TypeName == "String") ktype = BlackboardKeyType::String;
			else if (key.TypeName == "ArrayFloat" || key.TypeName == "FloatArray" || key.TypeName == "Float[]") ktype = BlackboardKeyType::ArrayFloat;
			else if (key.TypeName == "ArrayInt" || key.TypeName == "ArrayInt32" || key.TypeName == "IntArray" || key.TypeName == "Int[]") ktype = BlackboardKeyType::ArrayInt32;
			else if (key.TypeName == "ArrayVector3" || key.TypeName == "Vector3Array" || key.TypeName == "Vec3[]" || key.TypeName == "Waypoints") ktype = BlackboardKeyType::ArrayVector3;
			else if (key.TypeName == "ArrayEntity" || key.TypeName == "EntityArray" || key.TypeName == "Entity[]" || key.TypeName == "PerceivedThreats") ktype = BlackboardKeyType::ArrayEntity;
			else if (key.TypeName == "ArrayString" || key.TypeName == "StringArray" || key.TypeName == "String[]") ktype = BlackboardKeyType::ArrayString;

			if (key.DefaultValue.empty())
			{
				bb->RegisterKey(key.KeyName, ktype);
				continue;
			}
			// Use the same typed YAML decoder for embedded defaults and standalone boards.
			try
			{
				YAML::Node item, values;
				item["Name"] = key.KeyName;
				item["Type"] = key.TypeName == "Int" ? "Int32" : key.TypeName;
				if (ktype == BlackboardKeyType::String) item["Default"] = key.DefaultValue;
				else item["Default"] = YAML::Load(key.DefaultValue);
				values["Keys"].push_back(item);
				BlackboardAsset typed;
				if (!typed.FromYamlString(YAML::Dump(values)) || typed.GetKeys().size() != 1) return nullptr;
				bb->RegisterKey(key.KeyName, ktype, typed.GetKeys().front().DefaultValue);
			}
			catch (const std::exception&) { return nullptr; }
		}
		return bb;
	}

	const std::vector<std::string>& BehaviorTreeAsset::GetStandardConditionTypes()
	{
		static const std::vector<std::string> s_Types = {
			"HasTarget",
			"TargetInRange",
			"HealthBelow",
			"HealthAbove",
			"TimerElapsed",
			"BlackboardTagEquals",
			"BlackboardValueGreater",
			"BlackboardValueLess",
			"ScriptCondition",
			"AlwaysTrue",
			"AlwaysFalse",
			"Custom"
		};
		return s_Types;
	}

	const std::vector<std::string>& BehaviorTreeAsset::GetStandardActionTypes()
	{
		static const std::vector<std::string> s_Types = {
			"Wait",
			"Patrol",
			"MoveToTarget",
			"SeekSmartObject",
			"UseSmartObject",
			"RunEQSQuery",
			"MoveToEQSPosition",
			"ExecuteEQSTacticalAction",
			"SetBlackboardValue",
			"IncrementBlackboardValue",
			"SetBlackboardTag",
			"ResetTimer",
			"ScriptAction",
			"Custom"
		};
		return s_Types;
	}

	const std::vector<std::string>& BehaviorTreeAsset::GetStandardBlackboardTypes()
	{
		static const std::vector<std::string> s_Types = {
			"Float",
			"Int",
			"Bool",
			"String",
			"Vector3",
			"Vector2",
			"Vector4",
			"Entity",
			"Double",
			"ArrayVector3",
			"ArrayEntity",
			"ArrayFloat",
			"ArrayInt",
			"ArrayString"
		};
		return s_Types;
	}

	void ClearBehaviorTreeScriptCache()
	{
		BtScriptModuleCache().clear();
	}
}
