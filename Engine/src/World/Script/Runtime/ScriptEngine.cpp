#include "wldpch.h"
#include "World/Script/Runtime/ScriptEngine.h"
#include "World/Scene/Components.h"
#include "World/Script/Runtime/LuaStubGenerator.h"
#include "World/Core/Application.h"
#include "World/Core/Vfs/Vfs.h"
#include "World/Gameplay/Framework/BehaviorTreeAsset.h"
#include "World/Asset/ScriptArtifact.h"
#include "World/Schema/SchemaRegistry.h"
#include "World/Script/Bindings/BindECS.h"
#include "World/Script/Bindings/BindEvents.h"
#include "World/Script/Bindings/BindUI.h"
#include "World/Script/Bindings/BindServices.h"
#include "World/Script/Bindings/BindAudio.h"
#include "World/Script/Bindings/BindPhysics.h"
#include "World/Script/Bindings/BindCamera.h"
#include "World/Script/Bindings/BindGameplay.h"
#include "World/Script/Bindings/BindStreaming.h"
#include "World/Script/Bindings/BindNetwork.h"
#include "World/Network/NetSession.h"
#include "World/Script/Bindings/BindParticle.h"
#include "World/Script/Bindings/BindCurve.h"
#include "World/Script/Runtime/HotReload.h"
#include "World/Script/Runtime/ScriptingSettings.h"
#include "World/Script/Vm/LuauVm.h"
#include "World/Script/Runtime/PluginScriptLibrary.h"
#include "World/Script/Vm/Sandbox.h"
#include "World/Script/Vm/ScriptBindingContext.h"
#include "World/Script/Runtime/ScriptComponentRegistry.h"
#include "World/Script/Runtime/ScriptFileWatch.h"
#include "World/Script/Runtime/ScriptScope.h"
#include "World/Script/Runtime/ScriptTaskScheduler.h"
#include "World/Script/Runtime/ComponentPropertyModel.h"
#include "World/Script/Vm/ScriptRef.h"
#include "World/Script/Vm/ScriptValue.h"
#include "World/Utils/Paths.h"
#include "World/UI/UiInputRouter.h"
#include "World/WUI/WuiContext.h"

#include <any>
#include <cmath>
#include <fstream>
#include <limits>
#include <locale>
#include <memory>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <thread>
#include <unordered_set>
#include <utility>

namespace World
{
	std::vector<LuaTypeReflection>& LuaReflectionRegistry::GetTable()
	{
		static std::vector<LuaTypeReflection> s_Table;
		return s_Table;
	}

	namespace
	{
		std::unique_ptr<LuauVm> s_Vm;
		std::unique_ptr<ScriptBindingContext> s_Bindings;
		WorldContext* s_ContentContext = nullptr;
		// Active scene pointer (non-owning; cleared in ShutdownInternal).
		Scene* s_ActiveScene = nullptr;

		std::vector<std::string> s_ScriptErrors;
		// File watcher for system/lib/component/level scripts.
		std::unique_ptr<ScriptFileWatch> s_SystemWatch;
		double s_SystemWatchPollAccum = 0.0;
		double s_SystemDirSyncAccum = 0.0;
		bool s_SystemWatchInitialized = false;

		// -------------------------------------------------------------------------
		// -------------------------------------------------------------------------
		struct ScriptLibCacheEntry
		{
			ScriptValue Value;
			uint64_t Fingerprint = 0;
		};
		std::unordered_map<std::string, ScriptLibCacheEntry> s_ScriptLibCache;
		// Stack of libraries currently being loaded for circular dependency detection.
		std::vector<std::string> s_ScriptLibLoading;

		// -------------------------------------------------------------------------
		// -------------------------------------------------------------------------
		struct ScriptValueModuleCacheEntry
		{
			ScriptValue Table;
			uint64_t Fingerprint = 0;
		};
		std::unordered_map<std::string, ScriptValueModuleCacheEntry> s_ScriptValueModuleCache;

		bool ScriptValueToText(const ScriptValue& value, std::string& out)
		{
			if (value.IsString())
				return value.AsString(&out);
			if (value.IsBoolean())
			{
				bool flag = false;
				if (!value.AsBool(&flag))
					return false;
				out = flag ? "true" : "false";
				return true;
			}
			if (value.IsNumber())
			{
				double number = 0.0;
				if (!value.AsNumber(&number))
					return false;
				const double truncated = number < 0.0 ? std::ceil(number) : std::floor(number);
				if (number == truncated && std::fabs(number) < 1.0e15)
					out = std::to_string(static_cast<long long>(number));
				else
				{
					std::ostringstream stream;
					stream.imbue(std::locale::classic());
					stream << number;
					out = stream.str();
				}
				return true;
			}
			return false;
		}

		constexpr const char* kScriptLibPrefix = "scripts/lib/";

		// Case-insensitive prefix comparison.
		bool HasPrefixIgnoreCase(const std::string& text, const char* prefix)
		{
			std::size_t length = 0;
			while (prefix[length] != '\0')
				++length;
			if (text.size() < length)
				return false;
			for (std::size_t index = 0; index < length; ++index)
			{
				const char left = text[index];
				const char right = prefix[index];
				const char lowerLeft = (left >= 'A' && left <= 'Z') ? static_cast<char>(left - 'A' + 'a') : left;
				const char lowerRight = (right >= 'A' && right <= 'Z') ? static_cast<char>(right - 'A' + 'a') : right;
				if (lowerLeft != lowerRight)
					return false;
			}
			return true;
		}

		bool EndsWithText(const std::string& text, const char* suffix)
		{
			std::size_t length = 0;
			while (suffix[length] != '\0')
				++length;
			return text.size() >= length && text.compare(text.size() - length, length, suffix) == 0;
		}

		void BuildScriptValueCandidates(const std::string& scriptPath, std::vector<std::string>& candidates)
		{
			candidates.clear();
			if (EndsWithText(scriptPath, ".luau") || EndsWithText(scriptPath, ".lua"))
				candidates.push_back(scriptPath);
			else
			{
				candidates.push_back(scriptPath + ".luau");
				candidates.push_back(scriptPath + ".lua");
			}
		}

		std::string JoinQuoted(const std::vector<std::string>& values)
		{
			std::string joined;
			for (const std::string& value : values)
			{
				if (!joined.empty())
					joined += ", ";
				joined += "'";
				joined += value;
				joined += "'";
			}
			return joined;
		}

		bool BuildScriptLibCandidates(const std::string& name, std::vector<std::string>& candidates,
			std::string* error)
		{
			candidates.clear();
			if (name.empty())
			{
				if (error) *error = "ecs:RequireLib: library name must be a non-empty string";
				return false;
			}
			if (name.find('\\') != std::string::npos)
			{
				if (error)
					*error = "ecs:RequireLib('" + name +
						"'): library name must use '/' separators (backslashes are rejected)";
				return false;
			}

			Vfs::Path normalized;
			std::error_code normalizeError;
			if (!Vfs::Normalize(name, normalized, normalizeError))
			{
				if (error)
					*error = "ecs:RequireLib('" + name +
						"'): invalid library name (absolute paths, drive letters and '.'/'..' segments are rejected)";
				return false;
			}

			const std::size_t slash = normalized.rfind('/');
			const std::string leaf = (slash == std::string::npos) ? normalized : normalized.substr(slash + 1);
			std::vector<std::string> names;
			if (EndsWithText(leaf, ".luau") || EndsWithText(leaf, ".lua"))
			{
				names.push_back(normalized);
			}
			else if (leaf.find('.') != std::string::npos)
			{
				if (error)
					*error = "ecs:RequireLib('" + name + "'): only .luau/.lua library files are supported";
				return false;
			}
			else
			{
				names.push_back(normalized + ".luau");
				names.push_back(normalized + ".lua");
			}

			const std::size_t prefixLength = std::string(kScriptLibPrefix).size();
			for (const std::string& candidate : names)
			{
				const std::string logical = std::string(kScriptLibPrefix) + candidate;
				if (logical.size() <= prefixLength || !HasPrefixIgnoreCase(logical, kScriptLibPrefix))
				{
					if (error)
						*error = "ecs:RequireLib('" + name + "'): resolved path escapes scripts/lib/";
					return false;
				}
				candidates.push_back(logical);
			}
			return true;
		}

		bool RunScriptLibChunk(const std::string& logicalPath, const std::string& source,
			ScriptValue& out, std::string* error)
		{
			ScriptTableRef env = s_Vm->CreateEnvironment();
			ScriptFunctionRef function = s_Vm->LoadChunk(std::string_view(source), logicalPath.c_str(),
				env, error);
			if (!function.IsValid())
			{
				if (error && !error->empty())
					*error = "ecs:RequireLib('" + logicalPath + "'): " + *error;
				return false;
			}

			ScriptValue result;
			std::string callError;
			if (!function.Call(nullptr, 0, &result, &callError))
			{
				if (error)
					*error = "ecs:RequireLib('" + logicalPath + "'): " + callError;
				return false;
			}
			out = result;
			return true;
		}

		bool LoadScriptLib(const std::string& name, ScriptValue& out, std::string* error)
		{
			if (!s_Vm)
			{
				if (error) *error = "ecs:RequireLib: the Luau VM is not initialized";
				return false;
			}

			std::vector<std::string> candidates;
			if (!BuildScriptLibCandidates(name, candidates, error))
				return false;

			std::string logicalPath;
			std::string source;
			std::string readError;
			for (const std::string& candidate : candidates)
			{
				if (ResolveScriptSource(candidate, source, &readError) && !source.empty())
				{
					logicalPath = candidate;
					break;
				}
			}
			if (logicalPath.empty())
			{
				for (const std::string& candidate : candidates)
					s_ScriptLibCache.erase(candidate);
				if (error)
					*error = "ecs:RequireLib('" + name + "'): cannot read library under <content>/scripts/lib/ (tried " +
						JoinQuoted(candidates) + "): " + readError;
				return false;
			}

			if (std::find(s_ScriptLibLoading.begin(), s_ScriptLibLoading.end(), logicalPath) != s_ScriptLibLoading.end())
			{
				if (error)
					*error = "ecs:RequireLib('" + name + "'): circular dependency detected while loading '" +
						logicalPath + "' (loading stack: " + JoinQuoted(s_ScriptLibLoading) + ")";
				return false;
			}

			const std::string& callerPath = ScriptScopeManager::CurrentLoadingPath();
			if (!callerPath.empty() && callerPath != logicalPath)
				ScriptScopeManager::NoteLibDependency(logicalPath, callerPath);

			if (s_SystemWatch && !s_SystemWatch->IsWatched(logicalPath))
				s_SystemWatch->Watch(logicalPath);

			const uint64_t fingerprint = FingerprintScriptText(source);
			const auto cached = s_ScriptLibCache.find(logicalPath);
			if (cached != s_ScriptLibCache.end() && cached->second.Fingerprint == fingerprint)
			{
				out = cached->second.Value;
				if (error) error->clear();
				return true;
			}
			s_ScriptLibCache.erase(logicalPath);

			s_ScriptLibLoading.push_back(logicalPath);
			struct LoadingScope
			{
				std::vector<std::string>& Stack;
				~LoadingScope() { Stack.pop_back(); }
			} loadingScope{ s_ScriptLibLoading };

			ScriptScopeManager::ClearDependentsForPath(logicalPath);
			std::optional<ScriptScopeManager::LoadingScopeGuard> topLevelLibGuard;
			std::optional<ScriptScopeManager::CallbackScopeGuard> callbackLibGuard;
			if (ScriptScopeManager::IsTopLevelLoading() || ScriptScopeManager::CurrentLoadingScope() == kInvalidScriptScope)
				topLevelLibGuard.emplace(ScriptScopeManager::CurrentLoadingScope(), logicalPath);
			else
				callbackLibGuard.emplace(ScriptScopeManager::CurrentLoadingScope(), logicalPath);

			ScriptValue value;
			std::string loadError;
			if (!RunScriptLibChunk(logicalPath, source, value, &loadError))
			{
				if (error) *error = loadError;
				return false;
			}

			out = value;
			s_ScriptLibCache[logicalPath] = ScriptLibCacheEntry{ value, fingerprint };
			if (s_SystemWatch)
				s_SystemWatch->Watch(logicalPath);
			if (error) error->clear();
			return true;
		}
		Sandbox::Policy s_SandboxPolicy{ 1000000, 0 };
		ScriptFunctionRef s_LookupField;
		ScriptFunctionRef s_CollectFieldNames;
		ScriptFunctionRef s_CollectEntries;
		ScriptFunctionRef s_SetIndex;

		struct DeclarationCache
		{
			bool Valid = false;
			std::string Path;
			uint64_t Fingerprint = 0;
			bool VmAvailable = false;
			std::vector<ComponentPropertyModel::Declaration> Declarations;
			std::vector<std::string> Diagnostics;
		};
		DeclarationCache s_DeclarationCache;
		std::thread::id s_OwnerThread;

		const char* const kFieldLookupSource = "return function(target, key) return target[key] end";
		const char* const kFieldCollectorSource =
			"return function(target)\n"
			"    local names = {}\n"
			"    for key, _ in pairs(target) do\n"
			"        if type(key) == 'string' then table.insert(names, key) end\n"
			"    end\n"
			"    return names\n"
			"end";
		const char* const kEntryCollectorSource =
			"return function(target, wantNumeric)\n"
			"    local entries = {}\n"
			"    for key, value in pairs(target) do\n"
			"        local kind = type(key)\n"
			"        if (wantNumeric and kind == 'number') or (not wantNumeric and kind == 'string') then\n"
			"            table.insert(entries, { name = tostring(key), number = key, value = value })\n"
			"        end\n"
			"    end\n"
			"    return entries\n"
			"end";
		const char* const kSetIndexSource =
			"return function(target, key, value)\n"
			"    target[key] = value\n"
			"end";


		std::vector<uint8_t> ReadScriptBytes(const std::string& scriptFilePath)
		{
			std::vector<uint8_t> bytes;
			std::string error;
			if (!ResolveScriptSourceBytes(scriptFilePath, bytes, &error))
				throw std::logic_error(error);
			return bytes;
		}

		std::string ReadScriptSource(const std::string& scriptFilePath)
		{
			const std::vector<uint8_t> bytes = ReadScriptBytes(scriptFilePath);
			return std::string(bytes.begin(), bytes.end());
		}

		LuaTypeReflection VectorDescription(const char* name, size_t dimensions)
		{
			LuaTypeReflection type;
			type.ClassName = name;
			const char* axes[] = { "x", "y", "z", "w" };
			std::vector<LuaPropDesc> coordinates;
			for (size_t i = 0; i < dimensions; ++i)
			{
				type.Properties.push_back({ axes[i], "number", "Vector coordinate" });
				coordinates.push_back({ axes[i], "number", "Vector coordinate" });
			}
			type.Methods = { { "length", {}, "number", "Euclidean vector length", true } };
			type.Constructors = {
				{ "new", {}, name, "Create a vector", false },
				{ "new", {{ "value", "number", "Value for every coordinate" }}, name, "Fill every coordinate", false },
				{ "new", coordinates, name, "Create a vector from coordinates", false }
			};
			return type;
		}

		struct FieldAnnotation
		{
			std::string Name;
			std::string TypeName;
			std::string Doc;
		};
		using AnnotationList = std::vector<FieldAnnotation>;

		std::string TrimWhitespace(const std::string& text)
		{
			const size_t begin = text.find_first_not_of(" \t\r\n");
			if (begin == std::string::npos)
				return {};
			const size_t end = text.find_last_not_of(" \t\r\n");
			return text.substr(begin, end - begin + 1);
		}

		bool ParseFieldAnnotationRest(const std::string& rest, FieldAnnotation& annotation)
		{
			std::istringstream stream(rest);
			if (!(stream >> annotation.Name))
				return false;
			std::string remainder;
			std::getline(stream, remainder);
			const std::string text = TrimWhitespace(remainder);
			if (text.empty())
				return false;
			std::size_t cursor = 0;
			if (text.front() == '{')
			{
				int nesting = 0;
				bool closed = false;
				for (; cursor < text.size(); ++cursor)
				{
					if (text[cursor] == '{')
						++nesting;
					else if (text[cursor] == '}')
					{
						--nesting;
						if (nesting == 0)
						{
							++cursor;
							closed = true;
							break;
						}
						if (nesting < 0)
							break;
					}
				}
				if (!closed)
					return false;
			}
			else
			{
				cursor = text.find_first_of(" \t");
				if (cursor == std::string::npos)
					cursor = text.size();
			}
			annotation.TypeName = text.substr(0, cursor);
			annotation.Doc = TrimWhitespace(text.substr(cursor));
			return !annotation.TypeName.empty();
		}

		AnnotationList ParseFieldAnnotationListInternal(const std::string& text)
		{
			AnnotationList schema;
			std::istringstream stream(text);
			std::string line;
			while (std::getline(stream, line))
			{
				const size_t start = line.find_first_not_of(" \t\r\n");
				if (start == std::string::npos)
					continue;
				const std::string trimmed = line.substr(start);
				if (trimmed.rfind("---@field", 0) != 0)
					continue;
				FieldAnnotation annotation;
				if (!ParseFieldAnnotationRest(trimmed.substr(9), annotation))
					continue;
				if (std::any_of(schema.begin(), schema.end(),
						[&annotation](const auto& item) { return item.Name == annotation.Name; }))
					continue;
				schema.push_back(std::move(annotation));
			}
			return schema;
		}

		std::unordered_map<std::string, std::string> ParseFieldAnnotationsInternal(const std::string& text)
		{
			std::unordered_map<std::string, std::string> schema;
			for (const FieldAnnotation& annotation : ParseFieldAnnotationListInternal(text))
				schema.emplace(annotation.Name, annotation.TypeName);
			return schema;
		}

		struct ClassAnnotation
		{
			std::string Name;
			std::string Base;
			AnnotationList Fields;
		};
		using ClassList = std::vector<ClassAnnotation>;

		struct ScriptAnnotations
		{
			AnnotationList Flat;
			ClassList Classes;
		};

		constexpr int kMaxObjectDepth = 4;
		constexpr size_t kMaxObjectFields = 64;
		constexpr int kMaxCollectionDepth = 2;

		struct TypeExpression
		{
			std::string Name;
			std::vector<TypeExpression> Arguments;
			bool IsContainer = false;
		};

		std::size_t FindTopLevelColon(const std::string& text)
		{
			int nesting = 0;
			for (std::size_t index = 0; index < text.size(); ++index)
			{
				const char character = text[index];
				if (character == '{')
					++nesting;
				else if (character == '}')
					--nesting;
				else if (character == ':' && nesting == 0)
					return index;
			}
			return std::string::npos;
		}

		bool ParseTypeExpression(const std::string& text, int depth, TypeExpression& out, std::string& reason)
		{
			const std::string trimmed = TrimWhitespace(text);
			if (trimmed.empty())
			{
				reason = "empty type";
				return false;
			}
			if (trimmed.front() != '{')
			{
				if (trimmed.find_first_of(" \t{}:") != std::string::npos)
				{
					reason = "malformed type name '" + trimmed + "'";
					return false;
				}
				out.Name = trimmed;
				return true;
			}
			if (trimmed.size() < 2 || trimmed.back() != '}')
			{
				reason = "unbalanced braces in '" + trimmed + "'";
				return false;
			}
			if (depth >= kMaxCollectionDepth)
			{
				reason = "collection type nesting is deeper than the supported " +
					std::to_string(kMaxCollectionDepth) + " levels";
				return false;
			}
			out.IsContainer = true;
			const std::string inner = trimmed.substr(1, trimmed.size() - 2);
			const std::size_t colon = FindTopLevelColon(inner);
			if (colon == std::string::npos)
			{
				out.Arguments.resize(1);
				return ParseTypeExpression(inner, depth + 1, out.Arguments[0], reason);
			}
			out.Arguments.resize(2);
			return ParseTypeExpression(inner.substr(0, colon), depth + 1, out.Arguments[0], reason) &&
				ParseTypeExpression(inner.substr(colon + 1), depth + 1, out.Arguments[1], reason);
		}

		std::string TypeExpressionText(const TypeExpression& type)
		{
			if (!type.IsContainer)
				return type.Name;
			if (type.Arguments.size() == 1)
				return "{" + TypeExpressionText(type.Arguments[0]) + "}";
			return "{" + TypeExpressionText(type.Arguments[0]) + ": " + TypeExpressionText(type.Arguments[1]) + "}";
		}

		ClassList ParseClassAnnotationListInternal(const std::string& text)
		{
			ClassList classes;
			std::istringstream stream(text);
			std::string line;
			while (std::getline(stream, line))
			{
				const size_t start = line.find_first_not_of(" \t\r\n");
				if (start == std::string::npos)
					continue;
				const std::string trimmed = line.substr(start);
				if (trimmed.rfind("---@class", 0) == 0)
				{
					std::istringstream rest(trimmed.substr(9));
					ClassAnnotation entry;
					if (!(rest >> entry.Name))
						continue;
					std::string token;
					if (rest >> token)
					{
						if (token == ":")
							rest >> entry.Base;
						else if (token.size() > 1 && token.front() == ':')
							entry.Base = token.substr(1);
					}
					classes.push_back(std::move(entry));
					continue;
				}
				if (trimmed.rfind("---@field", 0) != 0 || classes.empty())
					continue;
				FieldAnnotation annotation;
				if (!ParseFieldAnnotationRest(trimmed.substr(9), annotation))
					continue;
				ClassAnnotation& owner = classes.back();
				if (std::any_of(owner.Fields.begin(), owner.Fields.end(),
						[&annotation](const FieldAnnotation& item) { return item.Name == annotation.Name; }))
					continue;
				owner.Fields.push_back(std::move(annotation));
			}
			return classes;
		}

		ScriptAnnotations ParseScriptAnnotationsInternal(const std::string& text)
		{
			ScriptAnnotations parsed;
			parsed.Flat = ParseFieldAnnotationListInternal(text);
			parsed.Classes = ParseClassAnnotationListInternal(text);
			return parsed;
		}

		const AnnotationList& RootAnnotationsOf(const ScriptAnnotations& parsed)
		{
			for (const ClassAnnotation& entry : parsed.Classes)
				if (entry.Base == "WorldScript")
					return entry.Fields;
			if (!parsed.Classes.empty())
				return parsed.Classes.front().Fields;
			return parsed.Flat;
		}

		const ClassAnnotation* FindClassInternal(const ClassList& classes, const std::string& name)
		{
			for (const ClassAnnotation& entry : classes)
				if (entry.Name == name)
					return &entry;
			return nullptr;
		}

		ScriptAnnotations ParseAnnotationsForBytes(const std::vector<uint8_t>& bytes)
		{
			if (Asset::ScriptArtifact::IsArtifactBytes(bytes.data(), bytes.size()))
				return {};
			return ParseScriptAnnotationsInternal(std::string(bytes.begin(), bytes.end()));
		}

		ScriptBindingContext* BindingContextIfAvailable()
		{
			return (s_Vm && s_Bindings) ? s_Bindings.get() : nullptr;
		}

		//   integer/int  → Int32,boolean/bool → Bool,string → String
		Schema::Kind AnnotationToKindInternal(const std::string& typeName)
		{
			if (typeName == "number") return Schema::Kind::Float;
			if (typeName == "integer" || typeName == "int") return Schema::Kind::Int32;
			if (typeName == "boolean" || typeName == "bool") return Schema::Kind::Bool;
			if (typeName == "string") return Schema::Kind::String;
			if (typeName == "vec2") return Schema::Kind::Vec2;
			if (typeName == "vec3") return Schema::Kind::Vec3;
			if (typeName == "vec4") return Schema::Kind::Vec4;
			return Schema::Kind::None;
		}

		Schema::Kind InferKindFromValueInternal(const ScriptValue& value)
		{
			double number = 0.0;
			if (value.AsNumber(&number))
			{
				if (std::isfinite(number) && number == std::floor(number) &&
					number >= (std::numeric_limits<int32_t>::min)() && number <= (std::numeric_limits<int32_t>::max)())
					return Schema::Kind::Int32;
				return Schema::Kind::Float;
			}
			if (value.IsBoolean()) return Schema::Kind::Bool;
			if (value.IsString()) return Schema::Kind::String;
			if (value.IsVector()) return Schema::Kind::Vec3;
			if (value.IsUserdata())
			{
				if (ScriptBindingContext* bindings = BindingContextIfAvailable())
				{
					if (bindings->IsUserdataOfType("vec2", value)) return Schema::Kind::Vec2;
					if (bindings->IsUserdataOfType("vec3", value)) return Schema::Kind::Vec3;
					if (bindings->IsUserdataOfType("vec4", value)) return Schema::Kind::Vec4;
				}
				return Schema::Kind::None;
			}
			return Schema::Kind::None;
		}

		bool ReadPropertyValueInternal(const ScriptValue& value, Schema::Kind kind, Schema::Value* out)
		{
			if (!out)
				return false;
			switch (kind)
			{
				case Schema::Kind::Int32:
				{
					double number = 0.0;
					if (!value.AsNumber(&number) || !std::isfinite(number) || number != std::floor(number) ||
						number < (std::numeric_limits<int32_t>::min)() || number > (std::numeric_limits<int32_t>::max)())
						return false;
					*out = static_cast<int32_t>(number);
					return true;
				}
				case Schema::Kind::Float:
				{
					double number = 0.0;
					if (!value.AsNumber(&number))
						return false;
					*out = static_cast<float>(number);
					return true;
				}
				case Schema::Kind::Bool:
				{
					bool boolean = false;
					if (!value.AsBool(&boolean))
						return false;
					*out = boolean;
					return true;
				}
				case Schema::Kind::String:
				{
					std::string text;
					if (!value.AsString(&text))
						return false;
					*out = std::move(text);
					return true;
				}
				case Schema::Kind::Vec2:
				{
					ScriptBindingContext* bindings = BindingContextIfAvailable();
					glm::vec2* source = nullptr;
					if (!bindings || !bindings->Unwrap("vec2", value, &source) || !source)
						return false;
					*out = *source;
					return true;
				}
				case Schema::Kind::IVec2:
				{
					ScriptBindingContext* bindings = BindingContextIfAvailable();
					glm::vec2* source = nullptr;
					if (!bindings || !bindings->Unwrap("vec2", value, &source) || !source)
						return false;
					*out = glm::ivec2(static_cast<int32_t>(std::round(source->x)), static_cast<int32_t>(std::round(source->y)));
					return true;
				}
				case Schema::Kind::UVec2:
				{
					ScriptBindingContext* bindings = BindingContextIfAvailable();
					glm::vec2* source = nullptr;
					if (!bindings || !bindings->Unwrap("vec2", value, &source) || !source)
						return false;
					*out = glm::uvec2(static_cast<uint32_t>(std::max(0.0f, std::round(source->x))), static_cast<uint32_t>(std::max(0.0f, std::round(source->y))));
					return true;
				}
				case Schema::Kind::Vec3:
				{
					glm::vec3 nativeVec {};
					if (value.AsVector(&nativeVec))
					{
						*out = nativeVec;
						return true;
					}
					ScriptBindingContext* bindings = BindingContextIfAvailable();
					glm::vec3* source = nullptr;
					if (!bindings || !bindings->Unwrap("vec3", value, &source) || !source)
						return false;
					*out = *source;
					return true;
				}
				case Schema::Kind::Vec4:
				{
					ScriptBindingContext* bindings = BindingContextIfAvailable();
					glm::vec4* source = nullptr;
					if (!bindings || !bindings->Unwrap("vec4", value, &source) || !source)
						return false;
					*out = *source;
					return true;
				}
				default:
					return false;
			}
		}

		bool ReadLiveFieldInternal(const ScriptTableRef& table, const std::string& name, Schema::Kind kind,
			Schema::Value* out)
		{
			if (!table.IsValid() || !table.HasField(name.c_str()))
				return false;
			return ReadPropertyValueInternal(table.GetField(name.c_str()), kind, out);
		}

		template <typename T>
		ScriptValue NewVectorUserdata(const char* typeName, const T& vector)
		{
			ScriptBindingContext* bindings = BindingContextIfAvailable();
			if (!bindings)
				return ScriptValue::Nil();
			ScriptValue result = bindings->NewUserdata(typeName);
			T* target = nullptr;
			if (!bindings->Unwrap(typeName, result, &target) || !target)
				return ScriptValue::Nil();
			new (target) T(vector);
			return result;
		}

		ScriptValue ToScriptValueInternal(const Schema::Value& value)
		{
			if (const bool* boolean = std::get_if<bool>(&value)) return ScriptValue::Boolean(*boolean);
			if (const int32_t* number = std::get_if<int32_t>(&value)) return ScriptValue::Number(static_cast<double>(*number));
			if (const float* number = std::get_if<float>(&value)) return ScriptValue::Number(static_cast<double>(*number));
			if (const double* number = std::get_if<double>(&value)) return ScriptValue::Number(*number);
			if (const int64_t* number = std::get_if<int64_t>(&value)) return ScriptValue::Number(static_cast<double>(*number));
			if (const uint32_t* number = std::get_if<uint32_t>(&value)) return ScriptValue::Number(static_cast<double>(*number));
			if (const std::string* text = std::get_if<std::string>(&value)) return ScriptValue::String(*text);
			if (const glm::vec2* vector = std::get_if<glm::vec2>(&value)) return NewVectorUserdata("vec2", *vector);
			if (const glm::ivec2* vector = std::get_if<glm::ivec2>(&value)) return NewVectorUserdata("vec2", glm::vec2(*vector));
			if (const glm::uvec2* vector = std::get_if<glm::uvec2>(&value)) return NewVectorUserdata("vec2", glm::vec2(*vector));
			if (const glm::vec3* vector = std::get_if<glm::vec3>(&value)) return ScriptValue::Vector(*vector);
			if (const glm::ivec3* vector = std::get_if<glm::ivec3>(&value)) return ScriptValue::Vector(glm::vec3(*vector));
			if (const glm::uvec3* vector = std::get_if<glm::uvec3>(&value)) return ScriptValue::Vector(glm::vec3(*vector));
			if (const glm::vec4* vector = std::get_if<glm::vec4>(&value)) return NewVectorUserdata("vec4", *vector);
			if (const glm::ivec4* vector = std::get_if<glm::ivec4>(&value)) return NewVectorUserdata("vec4", glm::vec4(*vector));
			if (const glm::uvec4* vector = std::get_if<glm::uvec4>(&value)) return NewVectorUserdata("vec4", glm::vec4(*vector));
			return ScriptValue::Nil();
		}

		std::vector<std::string> CollectOwnFieldNames(const ScriptTableRef& table)
		{
			std::vector<std::string> names;
			if (!table.IsValid())
				return names;
			ScriptValue namesValue;
			std::string error;
			const ScriptValue args[] = { table.ToValue() };
			if (!s_CollectFieldNames.Call(args, 1, &namesValue, &error))
				throw std::runtime_error(error);
			ScriptTableRef array;
			if (namesValue.AsTable(&array))
			{
				for (const ScriptValue& item : array.GetArray())
				{
					std::string name;
					if (item.AsString(&name))
						names.push_back(std::move(name));
				}
			}
			return names;
		}

		struct OwnEntry
		{
			std::string Name;
			double Number = 0.0;
			bool HasNumber = false;
			ScriptValue Value;
		};

		std::vector<OwnEntry> CollectOwnEntries(const ScriptTableRef& table, bool numeric)
		{
			std::vector<OwnEntry> entries;
			if (!table.IsValid())
				return entries;
			ScriptValue result;
			std::string error;
			const ScriptValue args[] = { table.ToValue(), ScriptValue::Boolean(numeric) };
			if (!s_CollectEntries.Call(args, 2, &result, &error))
				throw std::runtime_error(error);
			ScriptTableRef rows;
			if (!result.AsTable(&rows))
				return entries;
			for (const ScriptValue& row : rows.GetArray())
			{
				ScriptTableRef fields;
				if (!row.AsTable(&fields))
					continue;
				OwnEntry entry;
				std::string name;
				if (fields.GetField("name").AsString(&name))
					entry.Name = std::move(name);
				double number = 0.0;
				if (fields.GetField("number").AsNumber(&number))
				{
					entry.Number = number;
					entry.HasNumber = true;
				}
				entry.Value = fields.GetField("value");
				entries.push_back(std::move(entry));
			}
			return entries;
		}

		enum class TableShape { Empty, StringKeys, ArrayLike, Opaque };

		TableShape ClassifyTable(const ScriptTableRef& table, std::vector<ScriptValue>& elements)
		{
			elements.clear();
			if (!table.IsValid())
				return TableShape::Empty;
			const std::size_t numericKeys = CollectOwnEntries(table, true).size();
			const std::size_t stringKeys = CollectOwnEntries(table, false).size();
			if (numericKeys == 0 && stringKeys == 0)
				return TableShape::Empty;
			if (numericKeys == 0)
				return TableShape::StringKeys;
			if (stringKeys != 0)
				return TableShape::Opaque;
			const std::size_t length = table.Length();
			if (length == 0 || length != numericKeys)
				return TableShape::Opaque;
			elements = table.GetArray();
			return TableShape::ArrayLike;
		}

		bool InferDeclarationFromValueInternal(const ScriptValue& value, const std::string& name, int depth,
			const std::string& scriptPath, std::vector<std::string>* diagnostics,
			ComponentPropertyModel::Declaration& out)
		{
			out = ComponentPropertyModel::Declaration {};
			out.Name = name;
			const Schema::Kind kind = InferKindFromValueInternal(value);
			if (kind != Schema::Kind::None)
			{
				out.Type = kind;
				return ReadPropertyValueInternal(value, kind, &out.Default);
			}
			ScriptTableRef nested;
			if (!value.AsTable(&nested) || !nested.IsValid())
				return false;

			const auto report = [&](const std::string& detail)
			{
				if (diagnostics)
					diagnostics->push_back("[script] " + scriptPath + ": field '" + name + "' " + detail);
			};
			const auto summary = [&](const std::string& detail, PropertyCollection collection)
			{
				out.Type = Schema::Kind::Object;
				out.Collection = collection;
				out.TypeName = "table";
				out.ElementKind = Schema::Kind::None;
				out.ReadOnly = true;
				out.Fields.clear();
				report(detail);
			};

			std::vector<ScriptValue> elements;
			const TableShape shape = ClassifyTable(nested, elements);
			if (shape == TableShape::Empty)
			{
				summary("is an empty table; the field is shown read-only",
					PropertyCollection::Struct);
				return true;
			}
			if (shape == TableShape::Opaque)
			{
				summary("has non-consecutive numeric keys or mixes numeric and string keys; "
					"the field is shown read-only", PropertyCollection::Struct);
				return true;
			}
			if (shape == TableShape::StringKeys)
			{
				out.Type = Schema::Kind::Object;
				out.Collection = PropertyCollection::Struct;
				out.TypeName = "table";
				if (depth >= kMaxObjectDepth)
				{
					summary("nests deeper than the supported " + std::to_string(kMaxObjectDepth) +
						" levels; the field is shown read-only", PropertyCollection::Struct);
					return true;
				}
				const std::vector<std::string> childNames = CollectOwnFieldNames(nested);
				std::unordered_set<std::string> visited;
				for (const std::string& child : childNames)
				{
					if (visited.count(child) || child.empty() || child[0] == '_')
						continue;
					if (out.Fields.size() >= kMaxObjectFields)
						break;
					visited.insert(child);
					ComponentPropertyModel::Declaration field;
					if (InferDeclarationFromValueInternal(nested.GetField(child.c_str()), child, depth + 1,
							scriptPath, diagnostics, field))
						out.Fields.push_back(std::move(field));
				}
				if (out.Fields.empty())
				{
					summary("has no exposable fields; the field is shown read-only",
						PropertyCollection::Struct);
				}
				return true;
			}

			out.Type = Schema::Kind::Object;
			out.Collection = PropertyCollection::Array;
			out.TypeName = "array";
			if (depth >= kMaxObjectDepth)
			{
				summary("nests deeper than the supported " + std::to_string(kMaxObjectDepth) +
					" levels; the field is shown read-only", PropertyCollection::Array);
				return true;
			}
			if (elements.size() > kMaxObjectFields)
			{
				summary("has more than " + std::to_string(kMaxObjectFields) +
					" elements; the field is shown read-only", PropertyCollection::Array);
				return true;
			}
			std::size_t tableElements = 0;
			Schema::Kind elementKind = Schema::Kind::None;
			bool heterogeneous = false;
			for (const ScriptValue& element : elements)
			{
				const Schema::Kind elementValueKind = InferKindFromValueInternal(element);
				if (elementValueKind == Schema::Kind::None)
				{
					ScriptTableRef probe;
					if (element.AsTable(&probe) && probe.IsValid())
					{
						++tableElements;
						continue;
					}
					heterogeneous = true;
					break;
				}
				if (elementKind == Schema::Kind::None)
					elementKind = elementValueKind;
				else if (elementKind != elementValueKind)
				{
					const bool bothNumeric =
						(elementKind == Schema::Kind::Int32 || elementKind == Schema::Kind::Float) &&
						(elementValueKind == Schema::Kind::Int32 || elementValueKind == Schema::Kind::Float);
					if (bothNumeric)
						elementKind = Schema::Kind::Float;
					else
					{
						heterogeneous = true;
						break;
					}
				}
			}
			if (!heterogeneous && tableElements != 0 && tableElements != elements.size())
				heterogeneous = true;
			if (heterogeneous)
			{
				summary("looks like an array but its elements have different value types; "
					"the field is shown read-only", PropertyCollection::Array);
				return true;
			}
			if (tableElements == elements.size())
			{
				out.ElementKind = Schema::Kind::Object;
				for (std::size_t index = 0; index < elements.size(); ++index)
				{
					ComponentPropertyModel::Declaration element;
					if (!InferDeclarationFromValueInternal(elements[index], std::to_string(index + 1),
							depth + 1, scriptPath, diagnostics, element) || element.ReadOnly)
					{
						summary("is an array of tables that could not be inferred element by element; "
							"the field is shown read-only", PropertyCollection::Array);
						return true;
					}
					out.Fields.push_back(std::move(element));
				}
				return true;
			}
			out.ElementKind = elementKind;
			for (std::size_t index = 0; index < elements.size(); ++index)
			{
				ComponentPropertyModel::Declaration element;
				element.Name = std::to_string(index + 1);
				element.Type = elementKind;
				if (!ReadPropertyValueInternal(elements[index], elementKind, &element.Default))
				{
					summary("looks like an array but its elements have different value types; "
						"the field is shown read-only", PropertyCollection::Array);
					return true;
				}
				out.Fields.push_back(std::move(element));
			}
			return true;
		}

		enum class ValueBuild
		{
			Ok,
			UnsupportedType,
			Mismatch,
			BadShape,
		};

		std::vector<ComponentPropertyModel::Declaration> BuildDeclarations(const ScriptTableRef& table,
			const ScriptAnnotations& annotations, const std::string& scriptPath, std::vector<std::string>* diagnostics)
		{
			const std::vector<std::string> names = CollectOwnFieldNames(table);
			const auto skipName = [](const std::string& name)
			{
				return name.empty() || name[0] == '_' || name == "entity";
			};

			std::function<ValueBuild(const TypeExpression&, const ScriptValue&, bool, int,
				std::vector<std::string>&, const std::string&, ComponentPropertyModel::Declaration&, std::string&)> buildValue;
			std::function<void(const FieldAnnotation&, const ScriptTableRef&, const std::vector<std::string>&,
				int, std::vector<std::string>&, ComponentPropertyModel::Declaration&)> buildOne;

			buildValue = [&](const TypeExpression& type, const ScriptValue& value, bool hasValue, int depth,
				std::vector<std::string>& classStack, const std::string& fieldPath,
				ComponentPropertyModel::Declaration& out, std::string& reason) -> ValueBuild
			{
				out = ComponentPropertyModel::Declaration {};
				const bool usableValue = hasValue && !value.IsNil();
				if (!type.IsContainer)
				{
					const Schema::Kind kind = AnnotationToKindInternal(type.Name);
					if (kind != Schema::Kind::None)
					{
						out.Type = kind;
						if (usableValue && !ReadPropertyValueInternal(value, kind, &out.Default))
							return ValueBuild::Mismatch;
						return ValueBuild::Ok;
					}
					if (type.Name == "table")
					{
						if (usableValue)
						{
							ComponentPropertyModel::Declaration inferred;
							if (InferDeclarationFromValueInternal(value, fieldPath, depth, scriptPath,
									diagnostics, inferred) && !inferred.ReadOnly)
							{
								out = std::move(inferred);
								out.Name.clear();
								out.Doc.clear();
								return ValueBuild::Ok;
							}
						}
						out.Type = Schema::Kind::Object;
						out.Collection = PropertyCollection::Struct;
						out.TypeName = "table";
						out.ReadOnly = true;
						return ValueBuild::Ok;
					}
					const ClassAnnotation* nested = FindClassInternal(annotations.Classes, type.Name);
					if (!nested)
					{
						reason = type.Name;
						return ValueBuild::UnsupportedType;
					}
					out.Type = Schema::Kind::Object;
					out.Collection = PropertyCollection::Struct;
					out.TypeName = nested->Name;
					if (depth >= kMaxObjectDepth)
					{
						if (diagnostics)
							diagnostics->push_back("[script] " + scriptPath + ": field '" + fieldPath +
								"' nests deeper than the supported " + std::to_string(kMaxObjectDepth) +
								" levels; the field is shown read-only");
						out.ReadOnly = true;
						return ValueBuild::Ok;
					}
					if (std::find(classStack.begin(), classStack.end(), nested->Name) != classStack.end())
					{
						if (diagnostics)
							diagnostics->push_back("[script] " + scriptPath + ": class '" + nested->Name +
								"' forms a reference cycle; the field is shown read-only");
						out.ReadOnly = true;
						return ValueBuild::Ok;
					}
					ScriptTableRef nestedTable;
					if (usableValue)
						value.AsTable(&nestedTable);
					const std::vector<std::string> nestedNames = CollectOwnFieldNames(nestedTable);
					classStack.push_back(nested->Name);
					std::unordered_set<std::string> nestedVisited;
					for (const FieldAnnotation& child : nested->Fields)
					{
						if (nestedVisited.count(child.Name) || skipName(child.Name))
							continue;
						if (out.Fields.size() >= kMaxObjectFields)
							break;
						nestedVisited.insert(child.Name);
						ComponentPropertyModel::Declaration childDeclaration;
						buildOne(child, nestedTable, nestedNames, depth + 1, classStack, childDeclaration);
						if (childDeclaration.Type == Schema::Kind::None)
							continue;
						out.Fields.push_back(std::move(childDeclaration));
					}
					classStack.pop_back();
					return ValueBuild::Ok;
				}

// ----------------------------------------------------------------------------
				const bool map = type.Arguments.size() == 2;
				out.Type = Schema::Kind::Object;
				out.Collection = map ? PropertyCollection::Map : PropertyCollection::Array;
				out.TypeName = map ? "map" : "array";
				const TypeExpression& element = type.Arguments.back();
				if (map)
				{
					const TypeExpression& key = type.Arguments.front();
					if (key.IsContainer)
					{
						reason = "a map key cannot be a collection";
						return ValueBuild::BadShape;
					}
					const Schema::Kind keyKind = AnnotationToKindInternal(key.Name);
					if (keyKind != Schema::Kind::String && keyKind != Schema::Kind::Int32 && keyKind != Schema::Kind::Float)
					{
						reason = key.Name;
						return ValueBuild::UnsupportedType;
					}
					out.KeyKind = keyKind;
				}
				ScriptTableRef containerTable;
				if (usableValue)
				{
					if (!value.AsTable(&containerTable) || !containerTable.IsValid())
					{
						reason = "the script table holds a different value type";
						return ValueBuild::Mismatch;
					}
				}
				const Schema::Kind elementKind = element.IsContainer
					? Schema::Kind::Object : AnnotationToKindInternal(element.Name);
				if (elementKind == Schema::Kind::None)
				{
					reason = element.Name;
					return ValueBuild::UnsupportedType;
				}
				out.ElementKind = elementKind;
				out.FieldsUnknown = !usableValue;
				if (map)
				{
					const std::vector<OwnEntry> otherKeys = CollectOwnEntries(containerTable, out.KeyKind == Schema::Kind::String);
					if (!otherKeys.empty())
					{
						reason = "the script table holds keys of a different type";
						return ValueBuild::BadShape;
					}
					for (const OwnEntry& entry : CollectOwnEntries(containerTable, out.KeyKind != Schema::Kind::String))
					{
						if (out.Fields.size() >= kMaxObjectFields)
						{
							reason = "the map has more than " + std::to_string(kMaxObjectFields) + " entries";
							return ValueBuild::BadShape;
						}
						ComponentPropertyModel::Declaration child;
						if (elementKind == Schema::Kind::Object)
						{
							std::string nestedReason;
							const ValueBuild nested = buildValue(element, entry.Value, true, depth + 1, classStack,
								fieldPath + "[" + entry.Name + "]", child, nestedReason);
							if (nested != ValueBuild::Ok)
							{
								reason = nestedReason;
								return nested;
							}
						}
						else
						{
							child.Type = elementKind;
							if (!ReadPropertyValueInternal(entry.Value, elementKind, &child.Default))
							{
								reason = "the script table holds a different value type in the map";
								return ValueBuild::Mismatch;
							}
						}
						child.Name = entry.Name;
						out.Fields.push_back(std::move(child));
					}
					return ValueBuild::Ok;
				}
				std::vector<ScriptValue> elements;
				const TableShape shape = ClassifyTable(containerTable, elements);
				if (shape == TableShape::StringKeys || shape == TableShape::Opaque)
				{
					reason = shape == TableShape::Opaque
						? "the script table holds non-consecutive numeric keys or mixed keys"
						: "the script table holds a table with string keys where the annotation declares an array";
					return ValueBuild::BadShape;
				}
				if (elements.size() > kMaxObjectFields)
				{
					reason = "the array has more than " + std::to_string(kMaxObjectFields) + " elements";
					return ValueBuild::BadShape;
				}
				for (std::size_t index = 0; index < elements.size(); ++index)
				{
					ComponentPropertyModel::Declaration child;
					if (elementKind == Schema::Kind::Object)
					{
						std::string nestedReason;
						const ValueBuild nested = buildValue(element, elements[index], true, depth + 1, classStack,
							fieldPath + "[" + std::to_string(index + 1) + "]", child, nestedReason);
						if (nested != ValueBuild::Ok)
						{
							reason = nestedReason;
							return nested;
						}
					}
					else
					{
						child.Type = elementKind;
						if (!ReadPropertyValueInternal(elements[index], elementKind, &child.Default))
						{
							reason = "the script table holds a different value type in the array";
							return ValueBuild::Mismatch;
						}
					}
					child.Name = std::to_string(index + 1);
					out.Fields.push_back(std::move(child));
				}
				return ValueBuild::Ok;
			};

			buildOne = [&](const FieldAnnotation& annotation, const ScriptTableRef& ownerTable,
				const std::vector<std::string>& ownerNames, int depth, std::vector<std::string>& classStack,
				ComponentPropertyModel::Declaration& out)
			{
				out = ComponentPropertyModel::Declaration {};
				out.Name = annotation.Name;
				out.Doc = annotation.Doc;
				const bool hasOwnField = std::find(ownerNames.begin(), ownerNames.end(), annotation.Name) != ownerNames.end();
				const ScriptValue fieldValue = hasOwnField ? ownerTable.GetField(annotation.Name.c_str()) : ScriptValue {};

				TypeExpression expression;
				std::string parseError;
				if (!ParseTypeExpression(annotation.TypeName, 0, expression, parseError))
				{
					if (diagnostics)
						diagnostics->push_back("[script] " + scriptPath + ": field '" + annotation.Name +
							"' declares unsupported type '" + annotation.TypeName + "' (" + parseError +
							"); the field is shown read-only");
					out.Type = Schema::Kind::Object;
					out.Collection = PropertyCollection::Struct;
					out.TypeName = "table";
					out.ReadOnly = true;
					return;
				}

				std::string reason;
				const ValueBuild built = buildValue(expression, fieldValue, hasOwnField, depth, classStack,
					annotation.Name, out, reason);
				out.Name = annotation.Name;
				out.Doc = annotation.Doc;
				if (built == ValueBuild::Ok)
					return;
				if (!expression.IsContainer)
				{
					if (diagnostics)
					{
						if (built == ValueBuild::Mismatch)
							diagnostics->push_back("[script] " + scriptPath + ": field '" + annotation.Name +
								"' declares type '" + annotation.TypeName +
								"' but the script table holds a different value type; "
								"the field is not exposed as a script property");
						else
							diagnostics->push_back("[script] " + scriptPath + ": field '" + annotation.Name +
								"' declares unsupported type '" + annotation.TypeName +
								"' (expected number/integer/boolean/string/vec2/vec3/vec4/table, "
								"`{T}`/`{K: V}` for arrays/maps, or a ---@class declared in this file); "
								"the field is not exposed as a script property");
					}
					out.Type = Schema::Kind::None;
					return;
				}
				if (diagnostics)
				{
					const std::string detail = built == ValueBuild::UnsupportedType
						? "' declares unsupported type '" + annotation.TypeName + "' (" + reason + ")"
						: "' declares type '" + annotation.TypeName + "' but " + reason;
					diagnostics->push_back("[script] " + scriptPath + ": field '" + annotation.Name + detail +
						"; the field is shown read-only");
				}
				out = ComponentPropertyModel::Declaration {};
				out.Name = annotation.Name;
				out.Doc = annotation.Doc;
				out.Type = Schema::Kind::Object;
				out.Collection = expression.Arguments.size() == 2
					? PropertyCollection::Map : PropertyCollection::Array;
				out.TypeName = "table";
				out.ReadOnly = true;
			};

			const auto buildList = [&](const ScriptTableRef& ownerTable, const AnnotationList& list, int depth,
				std::vector<std::string>& classStack, std::unordered_set<std::string>& visited,
				std::vector<ComponentPropertyModel::Declaration>& out)
			{
				const std::vector<std::string> ownerNames = CollectOwnFieldNames(ownerTable);
				for (const FieldAnnotation& annotation : list)
				{
					if (visited.count(annotation.Name) || skipName(annotation.Name))
						continue;
					if (out.size() >= kMaxObjectFields)
						break;
					visited.insert(annotation.Name);
					ComponentPropertyModel::Declaration declaration;
					buildOne(annotation, ownerTable, ownerNames, depth, classStack, declaration);
					if (declaration.Type == Schema::Kind::None)
						continue;
					out.push_back(std::move(declaration));
				}
			};

			std::vector<ComponentPropertyModel::Declaration> declared;
			std::unordered_set<std::string> visited;
			std::vector<std::string> classStack;
			buildList(table, RootAnnotationsOf(annotations), 0, classStack, visited, declared);
			for (const std::string& name : names)
			{
				if (visited.count(name) || skipName(name))
					continue;
				visited.insert(name);
				const ScriptValue value = table.GetField(name.c_str());
				ComponentPropertyModel::Declaration declaration;
				if (!InferDeclarationFromValueInternal(value, name, 0, scriptPath, diagnostics, declaration))
					continue;
				declared.push_back(std::move(declaration));
			}
			return declared;
		}



		bool ReadCallback(const ScriptTableRef& table, const char* name, ScriptFunctionRef* out, std::string* error)
		{
			if (out)
				out->Release();
			const ScriptValue args[] = { table.ToValue(), ScriptValue::String(name) };
			ScriptValue value;
			if (!s_LookupField.Call(args, 2, &value, error))
				return false;
			if (value.IsNil())
				return true;
			if (!out || !value.AsFunction(out))
			{
				if (error)
					*error = std::string(name) + " must be a function or nil";
				return false;
			}
			return true;
		}

		ScriptValue MakeEntityValue(ScriptBindingContext& bindings, Entity entity)
		{
			ScriptValue value = bindings.NewUserdata("Entity");
			Entity* target = nullptr;
			if (!bindings.Unwrap("Entity", value, &target) || !target)
				throw std::logic_error("Entity user type is not registered");
			new (target) Entity(entity);
			return value;
		}

		ScriptEventOwner MakeScriptEventOwner(const Entity& entity, uint64_t generation)
		{
			ScriptEventOwner owner;
			owner.EntityRef = entity;
			owner.ScenePtr = entity.IsValid() ? entity.GetScene() : nullptr;
			owner.Component = 0;
			owner.Generation = generation;
			return owner;
		}

		void SetScriptTableKey(const ScriptTableRef& table, const std::string& name, Schema::Kind keyKind,
			const ScriptValue& value)
		{
			if (keyKind == Schema::Kind::String)
			{
				if (!table.SetField(name.c_str(), value))
					throw std::logic_error("Cannot assign script map key '" + name + "'");
				return;
			}
			double number = 0.0;
			try { number = std::stod(name); }
			catch (...) { throw std::logic_error("Invalid numeric map key '" + name + "'"); }
			ScriptValue result;
			std::string error;
			const ScriptValue args[] = { table.ToValue(), ScriptValue::Number(number), value };
			if (!s_SetIndex.Call(args, 3, &result, &error))
				throw std::runtime_error(error.empty()
					? "Cannot assign script map key '" + name + "'" : error);
		}

		ScriptValue BuildPropertyScriptValue(const PropertyNode& property)
		{
			if (!s_Vm)
				return ScriptValue::Nil();
			if (property.Type != Schema::Kind::Object)
			{
				if (std::holds_alternative<std::monostate>(property.Value))
					return ScriptValue::Nil();
				return ToScriptValueInternal(property.Value);
			}
			ScriptTableRef table = s_Vm->CreateTable();
			if (!table.IsValid())
				return ScriptValue::Nil();
			bool wrote = false;
			if (property.Collection == PropertyCollection::Map)
			{
				for (const PropertyNode& child : property.Children)
				{
					const ScriptValue childValue = BuildPropertyScriptValue(child);
					if (childValue.IsNil())
						continue;
					SetScriptTableKey(table, child.Name, property.KeyKind, childValue);
					wrote = true;
				}
			}
			else if (property.Collection == PropertyCollection::Array)
			{
				std::size_t index = 0;
				for (const PropertyNode& child : property.Children)
				{
					const ScriptValue childValue = BuildPropertyScriptValue(child);
					if (childValue.IsNil())
						break;
					if (!table.SetArrayElement(++index, childValue))
						throw std::logic_error("Cannot assign script array element " + std::to_string(index));
					wrote = true;
				}
			}
			else
			{
				for (const PropertyNode& child : property.Children)
				{
					const ScriptValue childValue = BuildPropertyScriptValue(child);
					if (childValue.IsNil())
						continue;
					if (!table.SetField(child.Name.c_str(), childValue))
						throw std::logic_error("Cannot assign script table field '" + child.Name + "'");
					wrote = true;
				}
			}
			return wrote ? table.ToValue() : ScriptValue::Nil();
		}



		ScriptTableRef InstantiateScriptTable(const std::vector<uint8_t>& bytes, const char* chunkName,
			const ScriptTableRef& environment)
		{
			ScriptTableRef table;
			std::string error;
			ScriptFunctionRef chunk = s_Vm->LoadChunk(bytes, chunkName, environment, &error);
			if (!chunk.IsValid())
				throw std::runtime_error(error.empty() ? "Script failed to compile" : error);
			ScriptValue result;
			if (!chunk.Call(nullptr, 0, &result, &error))
				throw std::runtime_error(error);
			if (!result.AsTable(&table))
				throw std::logic_error("Script must return a table");
			return table;
		}

		ScriptFunctionRef CompileHelper(const char* source, const char* chunkName, std::string* error)
		{
			ScriptFunctionRef chunk = s_Vm->CompileFunction(source, chunkName, ScriptTableRef{}, error);
			if (!chunk.IsValid())
				return {};
			ScriptValue result;
			if (!chunk.Call(nullptr, 0, &result, error))
				return {};
			ScriptFunctionRef function;
			if (!result.AsFunction(&function) && error)
				*error = std::string(chunkName) + ": helper chunk did not return a function";
			return function;
		}

		WorldContext* ResolveWorldContext(Scene* scene)
		{
			if (scene)
				return &scene->GetContext();
			if (s_ContentContext)
				return s_ContentContext;
			if (Application::HasInstance())
				return &Application::Get().GetContext();
			return nullptr;
		}

		void SyncProjectScriptComponents(WorldContext* context)
		{
			if (!context)
				return;
			std::vector<std::string> diagnostics;
			ScriptComponentRegistry::SyncProjectComponents(*context, &diagnostics);
			if (!diagnostics.empty() && Log::GetCoreLogger())
			{
				for (const std::string& diag : diagnostics)
					WLD_CORE_WARN("[Luau Component Registry] {}", diag);
			}
		}

		std::string NormalizeScriptLogicalPath(const std::string& logicalPath)
		{
			std::string normalized = logicalPath;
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

		void SyncScriptWatches(std::vector<std::string>* outNewSystems = nullptr,
			std::vector<std::string>* outNewComponents = nullptr,
			std::vector<std::string>* outRemoved = nullptr)
		{
			if (!s_SystemWatch)
				s_SystemWatch = std::make_unique<ScriptFileWatch>();

			std::vector<std::string> removed;
			const std::filesystem::path assetRoot = World::Paths::AssetRoot();
			std::vector<std::string> newSystems = s_SystemWatch->SyncDirectory(
				assetRoot / "scripts/systems", "scripts/systems/", true, &removed);
			s_SystemWatch->SyncDirectory(assetRoot / "scripts/lib", "scripts/lib/", true, &removed);
			std::vector<std::string> newComponents = s_SystemWatch->SyncDirectory(
				assetRoot / "scripts/components", "scripts/components/", true, &removed);

			const std::string activeLevel = ScriptScopeManager::ActiveLevelScriptPath();
			if (!activeLevel.empty())
			{
				const bool alreadyRemoved = std::find(removed.begin(), removed.end(), activeLevel) != removed.end();
				if (!alreadyRemoved && !FingerprintScriptSource(activeLevel).Exists)
				{
					s_SystemWatch->Unwatch(activeLevel);
					removed.push_back(activeLevel);
				}
				else if (!alreadyRemoved && !s_SystemWatch->IsWatched(activeLevel))
				{
					s_SystemWatch->Watch(activeLevel);
				}
			}

			if (outNewSystems)
				*outNewSystems = std::move(newSystems);
			if (outNewComponents)
				*outNewComponents = std::move(newComponents);
			if (outRemoved)
				*outRemoved = std::move(removed);
			s_SystemWatchInitialized = true;
		}

		bool LoadScopedScriptInternal(Scene& scene, const std::string& logicalPath, bool isLevelScript,
			std::size_t* outSystemCount)
		{
			if (outSystemCount)
				*outSystemCount = 0;
			if (!ScriptEngine::IsInitialized() || logicalPath.empty())
				return false;

			ScriptEngine::SetActiveScene(&scene);

			std::string resolvedPath = NormalizeScriptLogicalPath(logicalPath);
			// A live round owns its current callbacks and gameplay state. Never
			// dispose a scope before discovering its wire declarations are frozen.
			if (Network::NetSession::Get().GetRole() != Network::Role::Offline &&
				ScriptScopeManager::FindScopeByPath(resolvedPath) != kInvalidScriptScope)
			{
				WLD_CORE_WARN("[Net] deferred script reload until disconnect: {}", resolvedPath);
				return false;
			}
			std::string source;
			std::string readError;
			bool readable = ResolveScriptSource(resolvedPath, source, &readError) && !source.empty();
			if (!readable && HasPrefixIgnoreCase(resolvedPath, "assets/"))
			{
				const std::string stripped = resolvedPath.substr(7);
				if (ResolveScriptSource(stripped, source, &readError) && !source.empty())
				{
					resolvedPath = stripped;
					readable = true;
				}
			}

			if (isLevelScript)
			{
				const std::string prevLevel = ScriptScopeManager::ActiveLevelScriptPath();
				if (!prevLevel.empty() && prevLevel != resolvedPath)
				{
					if (s_SystemWatch)
						s_SystemWatch->Unwatch(prevLevel);
					ScriptScopeManager::DisposeLevelScopes(&scene);
				}
			}

			const ScriptScopeId scopeId = ScriptScopeManager::PrepareScopeForReload(&scene, resolvedPath, isLevelScript);
			if (scopeId == kInvalidScriptScope)
				return false;

			if (!readable)
			{
				ScriptScopeManager::DisposeScope(&scene, scopeId);
				const char* tag = isLevelScript ? "[Luau Level Loader]" : "[Luau System Loader]";
				if (Log::GetCoreLogger())
					WLD_CORE_ERROR("{} cannot read '{}': {}", tag, resolvedPath, readError);
				ScriptEngine::RecordScriptError(std::string(tag) + " cannot read '" + resolvedPath + "': " + readError);
				return false;
			}

			const ScriptTableRef env = ScriptScopeManager::ScopeEnvironment(scopeId);
			bool ok = false;
			std::string error;
			{
				ScriptScopeManager::LoadingScopeGuard guard(scopeId, resolvedPath);
				ok = s_Vm->RunStringInEnvironment(source, resolvedPath.c_str(), env, &error);
			}
			if (ok && scene.IsActive())
			{
				ScriptScopeManager::CallbackScopeGuard callbackGuard(scopeId, resolvedPath);
				for (const std::string& startupName : ScriptScopeManager::StartupSystemsOf(scopeId))
					scene.RunStartupSystem(startupName);
			}

			if (!ok)
			{
				ScriptScopeManager::DisposeScope(&scene, scopeId);
				const char* tag = isLevelScript ? "[Luau Level Loader]" : "[Luau System Loader]";
				if (Log::GetCoreLogger())
					WLD_CORE_ERROR("{} '{}' failed: {}", tag, resolvedPath, error);
				ScriptEngine::RecordScriptError(std::string(tag) + " '" + resolvedPath + "' failed: " + error);
				return false;
			}

			if (s_SystemWatch)
				s_SystemWatch->Watch(resolvedPath);

			const std::size_t systems = ScriptScopeManager::TotalSystemCountOf(scopeId);
			if (outSystemCount)
				*outSystemCount = systems;
			if (Log::GetCoreLogger())
				WLD_CORE_INFO("{} '{}' -> {} system(s)",
					isLevelScript ? "[Luau Level Loader]" : "[Luau System Loader]", resolvedPath, systems);
			return true;
		}

		void ShutdownInternal()
		{
			ShutdownNetworkBindings();
			ScriptTaskScheduler::Reset();
			ScriptScopeManager::DisposeAll(s_ActiveScene);
			ScriptScopeManager::ClearHotStates();
			Gameplay::ClearBehaviorTreeScriptCache();
			ResetScriptEventSubscriptions();
			PluginScriptLibrary::OnVmShutdown();
			s_LookupField.Release();
			s_CollectFieldNames.Release();
			s_CollectEntries.Release();
			s_SetIndex.Release();
			s_Bindings.reset();
			if (s_Vm)
				s_Vm->Shutdown();
			s_Vm.reset();
			s_ActiveScene = nullptr;
			s_ScriptLibCache.clear();
			s_ScriptLibLoading.clear();
			s_ScriptValueModuleCache.clear();
			s_SystemWatch.reset();
			s_SystemWatchPollAccum = 0.0;
			s_SystemDirSyncAccum = 0.0;
			s_SystemWatchInitialized = false;
			s_OwnerThread = {};
		}
	}

	// All consumers (systems, level scripts, RequireLib, behavior trees and UI)
	// must consult the context injected by headless hosts as well as Application.
	bool ResolveScriptSourceBytes(const std::string& logicalPath, std::vector<uint8_t>& out, std::string* error)
	{
		std::string normalized;
		std::error_code ec;
		if (!Vfs::Normalize(logicalPath, normalized, ec))
		{
			if (error) *error = "invalid script path: " + logicalPath;
			return false;
		}
		if (auto* context = ResolveWorldContext(nullptr))
		{
			const auto& vfs = context->Vfs();
			const bool network = vfs.Exists("network/protocol.index");
			const bool packaged = network || std::filesystem::is_regular_file(Paths::ProjectFile("runtime.package"), ec);
			Vfs::StatInfo info;
			std::vector<uint8_t> bytes;
			if ((!packaged || (vfs.Resolve(normalized, info, ec) && info.source == Vfs::Source::Package &&
				(!network || info.mountId == "pak:network.wpak"))) && vfs.Read(normalized, bytes, ec) &&
				(!packaged || Asset::ScriptArtifact::IsArtifactBytes(bytes.data(), bytes.size())))
			{
				out = std::move(bytes);
				if (error) error->clear();
				return true;
			}
			if (packaged)
			{
				if (error) *error = "missing package bytecode: " + normalized;
				return false;
			}
		}

		std::ifstream file(Paths::AssetRoot() / std::filesystem::u8path(normalized), std::ios::binary);
		if (!file)
		{
			if (error) *error = "script not found: " + normalized;
			return false;
		}
		out.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
		if (file.bad())
		{
			if (error) *error = "cannot read script: " + normalized;
			return false;
		}
		if (error) error->clear();
		return true;
	}

	bool ScriptEngine::IsInitialized() { return s_Vm != nullptr; }

	void ScriptEngine::AssertOwnerThread()
	{
		if (!s_Vm) throw std::logic_error("ScriptEngine is not initialized");
		if (s_OwnerThread != std::this_thread::get_id()) throw std::logic_error("Lua access must run on the ScriptEngine owner thread");
	}

	void ScriptEngine::SetActiveScene(Scene* scene)
	{
		s_ActiveScene = scene;
	}

	Scene* ScriptEngine::GetActiveScene()
	{
		return s_ActiveScene;
	}

	static std::string SystemScriptPrefix(const std::filesystem::path& systemsDir)
	{
		const std::string leaf = systemsDir.filename().string();
		const std::string parent = systemsDir.parent_path().filename().string();
		if (parent.empty())
			return leaf + "/";
		return parent + "/" + leaf + "/";
	}

	static bool IsSystemScriptFile(const std::filesystem::directory_entry& entry)
	{
		std::error_code ec;
		if (!entry.is_regular_file(ec) || ec)
			return false;
		const std::string ext = entry.path().extension().string();
		return ext == ".luau" || ext == ".lua";
	}

	void ScriptEngine::NoteScriptSystem(const std::string& systemName)
	{
		ScriptScopeManager::NoteFrameSystem(systemName);
	}

	void ScriptEngine::NoteScriptStartupSystem(const std::string& systemName)
	{
		ScriptScopeManager::NoteStartupSystem(systemName);
	}

	void ScriptEngine::NoteScriptTeardownSystem(const std::string& systemName)
	{
		ScriptScopeManager::NoteTeardownSystem(systemName);
	}

	void ScriptEngine::NoteScriptComponentObserver(std::uint64_t observerId)
	{
		ScriptScopeManager::NoteComponentObserver(observerId);
	}

	void ScriptEngine::NoteScriptChangeObserver(std::uint64_t observerId)
	{
		ScriptScopeManager::NoteChangeObserver(observerId);
	}

	void ScriptEngine::NoteScriptExternalSubscription(std::uint64_t handle, ScriptHandleUnregisterFn unregisterFn)
	{
		ScriptScopeManager::NoteExternalSubscription(handle, unregisterFn);
	}

	bool ScriptEngine::LoadLevelScript(Scene& scene, const std::string& logicalPath)
	{
		if (!IsInitialized() || logicalPath.empty())
			return false;
		SyncProjectScriptComponents(ResolveWorldContext(&scene));
		if (!s_SystemWatchInitialized && ScriptingSettings::Get().HotReloadEnabled &&
			!scene.GetContext().Vfs().Exists("network/protocol.index"))
			SyncScriptWatches();
		const bool ok = LoadScopedScriptInternal(scene, logicalPath, true, nullptr);
		if (ok && s_SystemWatch)
		{
			const std::string active = ScriptScopeManager::ActiveLevelScriptPath();
			if (!active.empty())
				s_SystemWatch->Watch(active);
		}
		return ok;
	}

	void ScriptEngine::UnloadLevelScript(Scene& scene)
	{
		const std::string active = ScriptScopeManager::ActiveLevelScriptPath();
		if (!active.empty() && s_SystemWatch)
			s_SystemWatch->Unwatch(active);
		ScriptScopeManager::DisposeLevelScopes(&scene);
	}

	ScriptScopeId ScriptEngine::CurrentLoadingScope()
	{
		return ScriptScopeManager::CurrentLoadingScope();
	}

	ScriptValue ScriptEngine::GetOrInitHotState(const std::string& key, const ScriptValue& defaultTable)
	{
		return ScriptScopeManager::GetOrInitHotState(key, defaultTable);
	}

	void ScriptEngine::ClearHotStates()
	{
		ScriptScopeManager::ClearHotStates();
	}

	bool DispatchScriptUiAction(const UI::UiInputCommand& command, std::uint64_t activationId)
	{
		if (!ScriptEngine::IsInitialized())
			return false;
		ScriptEngine::AssertOwnerThread();
		ScriptFunctionRef handler;
		std::string path;
		const auto owner = ScriptScopeManager::FindUiAction(command.Command, handler, path);
		if (owner == kInvalidScriptScope)
			return false;

		auto report = [&](const char* reason) {
			const std::string message = "[Luau] '" + path + "' ui.onAction('" + command.Command +
				"') failed: " + reason;
			if (Log::GetCoreLogger())
				WLD_CORE_ERROR("{}", message);
			ScriptEngine::RecordScriptError(message);
		};
		try
		{
			ScriptScopeManager::CallbackScopeGuard scope(owner, path);
			ScriptTableRef event = ScriptEngine::GetState().CreateTable();
			// Decimal strings preserve every bit of both identifiers in double-based VMs.
			if (!event.IsValid() ||
				!event.SetField("version", ScriptValue::Number(1)) ||
				!event.SetField("activationId", ScriptValue::String(std::to_string(activationId))) ||
				!event.SetField("pageInstance", ScriptValue::String(std::to_string(command.PageInstance))) ||
				!event.SetField("documentKey", ScriptValue::String(command.DocumentKey)) ||
				!event.SetField("nodeKey", ScriptValue::String(command.NodeKey)) ||
				!event.SetField("nodeId", ScriptValue::String(command.NodeId)) ||
				!event.SetField("action", ScriptValue::String(command.Command)) ||
				!event.SetField("event", ScriptValue::String(command.Event)) ||
				!event.SetField("value", ScriptValue::String(command.Value)))
				throw std::runtime_error("could not create the action payload");
			const ScriptValue payload = event.ToValue();
			std::string error;
			if (!handler.Call(&payload, 1, nullptr, &error))
				report(error.c_str());
		}
		catch (const std::exception& error)
		{
			report(error.what());
		}
		catch (...)
		{
			report("unknown exception");
		}
		return true;
	}

	void ScriptEngine::RegisterScriptUiDraw(const ScriptValue& fn, std::string* error)
	{
		const auto fail = [error](const char* message) {
			if (error)
				*error = message;
		};
		if (!ScriptScopeManager::IsTopLevelLoading() || ScriptScopeManager::CurrentLoadingScope() == kInvalidScriptScope)
		{
			fail("ui.onDraw can only be called while a system script is loading "
				"(put it at the top level of <content root>/scripts/systems/*.luau or a level script)");
			return;
		}
		ScriptFunctionRef ref;
		if (!fn.AsFunction(&ref) || !ref.IsValid())
		{
			fail("ui.onDraw expects a function");
			return;
		}
		ScriptScopeManager::NoteUiDraw(ref);
	}

	std::size_t ScriptEngine::GetScriptErrorCount()
	{
		return s_ScriptErrors.size();
	}

	std::vector<std::string> ScriptEngine::GetRecentScriptErrors()
	{
		return s_ScriptErrors;
	}

	void ScriptEngine::ClearScriptErrors()
	{
		s_ScriptErrors.clear();
	}

	void ScriptEngine::RecordScriptError(std::string error)
	{
		if (!error.empty())
			s_ScriptErrors.push_back(std::move(error));
	}

	void ScriptEngine::ClearScriptUiDraws(const std::string& logicalPath)
	{
		ScriptScopeManager::ClearUiDraws(logicalPath);
	}

	std::size_t ScriptEngine::DrawScriptUi(Scene& scene, Wui::WuiContext& context)
	{
		AssertOwnerThread();
		std::size_t failures = 0;
		const std::vector<std::pair<std::string, ScriptFunctionRef>> draws = ScriptScopeManager::CollectUiDraws();

		for (const auto& entry : draws)
		{
			try
			{
				ScriptScopeManager::CallbackScopeGuard owner(
					ScriptScopeManager::FindScopeByPath(entry.first), entry.first);
				ScriptUiScope scope(context, entry.first.c_str());
				std::string error;
				if (!entry.second.Call(nullptr, 0, nullptr, &error))
					throw std::runtime_error(error);
			}
			catch (const std::exception& error)
			{
				++failures;
				if (Log::GetCoreLogger())
					WLD_CORE_ERROR("[Luau] '{}' ui.onDraw failed: {}", entry.first, error.what());
				RecordScriptError("[Luau] '" + entry.first + "' ui.onDraw failed: " + error.what());
			}
			catch (...)
			{
				++failures;
				if (Log::GetCoreLogger())
					WLD_CORE_ERROR("[Luau] '{}' ui.onDraw failed: unknown exception", entry.first);
				RecordScriptError("[Luau] '" + entry.first + "' ui.onDraw failed: unknown exception");
			}
		}
		DrawScriptFloatingTextsAndTrails(scene, context);
		return failures;
	}

	std::size_t ScriptEngine::ReloadSystemScript(Scene& scene, const std::string& logicalPath)
	{
		std::size_t systems = 0;
		LoadScopedScriptInternal(scene, logicalPath, false, &systems);
		return systems;
	}

	std::size_t ScriptEngine::UnloadSystemScripts(Scene& scene)
	{
		std::size_t removed = 0;
		for (const std::string& path : ScriptScopeManager::LoadedSystemScriptPaths())
			removed += ScriptScopeManager::TotalSystemCountOf(ScriptScopeManager::FindScopeByPath(path));
		const std::string activeLevel = ScriptScopeManager::ActiveLevelScriptPath();
		if (!activeLevel.empty())
			removed += ScriptScopeManager::TotalSystemCountOf(ScriptScopeManager::FindScopeByPath(activeLevel));

		ScriptTaskScheduler::Reset();
		ScriptScopeManager::DisposeAll(&scene);
		ScriptScopeManager::ClearHotStates();
		Gameplay::ClearBehaviorTreeScriptCache();
		s_ScriptLibCache.clear();
		s_ScriptLibLoading.clear();
		s_SystemWatch.reset();
		s_SystemWatchPollAccum = 0.0;
		s_SystemDirSyncAccum = 0.0;
		s_SystemWatchInitialized = false;
		return removed;
	}

	std::size_t ScriptEngine::LoadSystemScripts(Scene& scene, const std::filesystem::path& systemsDir)
	{
		if (!IsInitialized())
			return 0;

		SetActiveScene(&scene);
		SyncProjectScriptComponents(ResolveWorldContext(&scene));

		const auto& vfs = scene.GetContext().Vfs();
		std::error_code ec;
		const bool network = vfs.Exists("network/protocol.index");
		if (network || std::filesystem::is_regular_file(Paths::ProjectFile("runtime.package"), ec))
		{
			std::vector<uint8_t> bytes;
			const char* indexPath = network ? "scripts/network.index" : "scripts/runtime.index";
			Vfs::StatInfo source;
			if (!vfs.Resolve(indexPath, source, ec) || (!network && source.source != Vfs::Source::Package) ||
				!vfs.Read(indexPath, bytes, ec))
			{
				RecordScriptError(std::string("missing ") + indexPath);
				return 0;
			}
			std::istringstream index(std::string(bytes.begin(), bytes.end()));
			std::size_t systems = 0;
			for (std::string path; std::getline(index, path);)
				if (path.rfind("scripts/systems/", 0) == 0)
					systems += ReloadSystemScript(scene, path);
			if (!network && Log::GetCoreLogger())
				WLD_CORE_INFO("[package] registered systems={0} index={1} source={2}", systems, indexPath, source.mountId);
			return systems;
		}

		std::error_code dirEc;
		if (!std::filesystem::exists(systemsDir, dirEc) || !std::filesystem::is_directory(systemsDir, dirEc))
			return 0;

		s_SystemWatchPollAccum = 0.0;
		s_SystemDirSyncAccum = 0.0;
		SyncScriptWatches();

		const std::string prefix = SystemScriptPrefix(systemsDir);
		std::vector<std::string> logicalPaths;
		std::error_code iterEc;
		std::filesystem::recursive_directory_iterator it(
			systemsDir, std::filesystem::directory_options::skip_permission_denied, iterEc);
		std::filesystem::recursive_directory_iterator end;
		for (; !iterEc && it != end; it.increment(iterEc))
		{
			if (!IsSystemScriptFile(*it))
				continue;
			std::error_code relEc;
			const std::filesystem::path rel = std::filesystem::relative(it->path(), systemsDir, relEc);
			if (relEc || rel.empty())
				continue;
			logicalPaths.push_back(prefix + rel.generic_string());
		}

		std::sort(logicalPaths.begin(), logicalPaths.end());

		std::size_t systems = 0;
		for (const std::string& logical : logicalPaths)
			systems += ReloadSystemScript(scene, logical);
		return systems;
	}

	std::size_t ScriptEngine::LoadSystemScripts(Scene& scene)
	{
		return LoadSystemScripts(scene, World::Paths::AssetRoot() / "scripts/systems");
	}

	std::size_t ScriptEngine::PollSystemScriptReload(Scene& scene, double deltaSeconds)
	{
		if (!IsInitialized() || Network::NetSession::Get().GetRole() != Network::Role::Offline)
			return 0;

		const auto& scripting = ScriptingSettings::Get();
		if (!scripting.HotReloadEnabled)
			return 0;

		const double pollIntervalSeconds = static_cast<double>(scripting.HotReloadPollIntervalMs) / 1000.0;
		constexpr double kDirectoryRescanIntervalSeconds = 0.25;
		if (std::isfinite(deltaSeconds) && deltaSeconds > 0.0)
		{
			s_SystemWatchPollAccum += deltaSeconds;
			s_SystemDirSyncAccum += deltaSeconds;
		}
		if (s_SystemWatchPollAccum < pollIntervalSeconds)
			return 0;
		const double pollDelta = s_SystemWatchPollAccum;
		s_SystemWatchPollAccum = 0.0;

		const bool wasInitialized = s_SystemWatchInitialized;
		std::vector<std::string> newlyAddedSystems;
		std::vector<std::string> newlyAddedComponents;
		std::vector<std::string> removedPaths;
		if (!wasInitialized || s_SystemDirSyncAccum >= kDirectoryRescanIntervalSeconds)
		{
			s_SystemDirSyncAccum = 0.0;
			SyncScriptWatches(&newlyAddedSystems, &newlyAddedComponents, &removedPaths);
		}
		else if (s_SystemWatch)
		{
			const std::string activeLevel = ScriptScopeManager::ActiveLevelScriptPath();
			if (!activeLevel.empty() && !s_SystemWatch->IsWatched(activeLevel))
				s_SystemWatch->Watch(activeLevel);
		}

		const std::string activeLevelPath = ScriptScopeManager::ActiveLevelScriptPath();
		std::vector<std::string> systemsToReload;
		std::unordered_set<std::string> systemsQueued;
		std::unordered_set<std::string> removedSystemPaths;
		std::unordered_set<std::string> removedSet;
		std::vector<std::string> removedSystems;
		std::vector<std::string> removedLibs;
		bool componentsDirty = wasInitialized && !newlyAddedComponents.empty();
		bool levelNeedsReload = false;
		bool levelUnloaded = false;
		std::size_t processed = 0;

		auto queueSystemReload = [&](const std::string& path)
		{
			if (!path.empty() && removedSystemPaths.find(path) == removedSystemPaths.end() &&
				systemsQueued.insert(path).second)
				systemsToReload.push_back(path);
		};

		auto recordRemovedPath = [&](const std::string& rawPath)
		{
			const std::string normalized = NormalizeScriptLogicalPath(rawPath);
			if (normalized.empty() || !removedSet.insert(normalized).second)
				return;
			if (!activeLevelPath.empty() && normalized == activeLevelPath)
			{
				levelUnloaded = true;
			}
			else if (HasPrefixIgnoreCase(normalized, "scripts/systems/"))
			{
				removedSystemPaths.insert(normalized);
				removedSystems.push_back(normalized);
			}
			else if (HasPrefixIgnoreCase(normalized, "scripts/components/"))
			{
				componentsDirty = true;
				++processed;
			}
			else if (HasPrefixIgnoreCase(normalized, kScriptLibPrefix))
			{
				removedLibs.push_back(normalized);
			}
		};

		for (const std::string& removed : removedPaths)
			recordRemovedPath(removed);

		std::vector<std::string> changedPaths;
		if (s_SystemWatch)
		{
			for (const std::string& changed : s_SystemWatch->Poll(pollDelta))
			{
				const std::string normalized = NormalizeScriptLogicalPath(changed);
				if (!FingerprintScriptSource(normalized).Exists)
				{
					s_SystemWatch->Unwatch(changed);
					recordRemovedPath(normalized);
				}
				else
				{
					changedPaths.push_back(normalized);
				}
			}
		}

		for (const std::string& removedSys : removedSystems)
		{
			ScriptScopeManager::DisposeScopeByPath(&scene, removedSys);
			++processed;
		}

		if (levelUnloaded)
		{
			UnloadLevelScript(scene);
			++processed;
		}

		auto invalidateLibAndQueueDependents = [&](const std::string& libPath)
		{
			s_ScriptLibCache.erase(libPath);
			const std::vector<std::string> dependents = ScriptScopeManager::DependentsOfLib(libPath);
			for (const std::string& dependent : dependents)
			{
				if (HasPrefixIgnoreCase(dependent, kScriptLibPrefix))
				{
					s_ScriptLibCache.erase(dependent);
				}
				else if (!levelUnloaded && !activeLevelPath.empty() && dependent == activeLevelPath)
				{
					levelNeedsReload = true;
				}
				else if (ScriptScopeManager::FindScopeByPath(dependent) != kInvalidScriptScope)
				{
					queueSystemReload(dependent);
				}
			}
		};

		for (const std::string& removedLib : removedLibs)
		{
			invalidateLibAndQueueDependents(removedLib);
			ScriptScopeManager::ClearDependentsForPath(removedLib);
			++processed;
		}

		if (wasInitialized)
		{
			for (const std::string& addedSys : newlyAddedSystems)
				queueSystemReload(addedSys);
		}

		for (const std::string& normalized : changedPaths)
		{
			if (HasPrefixIgnoreCase(normalized, "scripts/components/"))
			{
				componentsDirty = true;
				++processed;
			}
			else if (HasPrefixIgnoreCase(normalized, kScriptLibPrefix))
			{
				invalidateLibAndQueueDependents(normalized);
				++processed;
			}
			else if (!levelUnloaded && !activeLevelPath.empty() && normalized == activeLevelPath)
			{
				levelNeedsReload = true;
			}
			else if (HasPrefixIgnoreCase(normalized, "scripts/systems/"))
			{
				queueSystemReload(normalized);
			}
		}

		if (componentsDirty)
			SyncProjectScriptComponents(ResolveWorldContext(&scene));

		for (const std::string& sysPath : systemsToReload)
		{
			ReloadSystemScript(scene, sysPath);
			++processed;
		}

		if (levelNeedsReload && !levelUnloaded && !activeLevelPath.empty())
		{
			LoadLevelScript(scene, activeLevelPath);
			++processed;
		}

		return processed;
	}
	bool ScriptEngine::RequireScriptLib(const std::string& name, ScriptValue& out, std::string* error)
	{
		AssertOwnerThread();
		return LoadScriptLib(name, out, error);
	}

	bool ScriptEngine::ReadScriptValue(const std::string& scriptPath, const std::string& field,
		std::string& out, std::string* error)
	{
		const auto fail = [error](std::string message) {
			if (error)
				*error = std::move(message);
			return false;
		};

		if (scriptPath.empty())
			return fail("script binding: the script path must not be empty");
		if (field.empty())
			return fail("script binding '" + scriptPath + "': the field name must not be empty");
		if (!s_Vm)
			return fail("script binding '" + scriptPath + "." + field +
				"' needs an initialized Luau VM (ScriptEngine::Init was not called)");
		if (s_OwnerThread != std::this_thread::get_id())
			return fail("script binding '" + scriptPath + "." + field +
				"' must be evaluated on the ScriptEngine owner thread");

		std::vector<std::string> candidates;
		BuildScriptValueCandidates(scriptPath, candidates);
		std::string source;
		std::string resolvedPath;
		std::string readError;
		for (const std::string& candidate : candidates)
		{
			try
			{
				const std::vector<uint8_t> bytes = ReadScriptBytes(candidate);
				source.assign(bytes.begin(), bytes.end());
				resolvedPath = candidate;
				break;
			}
			catch (const std::exception& exception)
			{
				readError = exception.what();
			}
		}
		if (resolvedPath.empty())
			return fail("script '" + scriptPath + "' could not be read: " + readError);

		const uint64_t fingerprint = FingerprintScriptText(source);
		ScriptTableRef table;
		const auto cached = s_ScriptValueModuleCache.find(resolvedPath);
		if (cached != s_ScriptValueModuleCache.end() && cached->second.Fingerprint == fingerprint)
		{
			if (!cached->second.Table.AsTable(&table))
				return fail("script '" + resolvedPath + "': cached module value is no longer a table");
		}
		else
		{
			s_ScriptValueModuleCache.erase(resolvedPath);

			std::string loadError;
			ScriptFunctionRef function = s_Vm->LoadChunk(std::string_view(source), resolvedPath.c_str(),
				ScriptTableRef(), &loadError);
			if (!function.IsValid())
				return fail("script '" + resolvedPath + "' failed to compile" +
					(loadError.empty() ? std::string() : ": " + loadError));

			ScriptValue returned;
			std::string callError;
			if (!function.Call(nullptr, 0, &returned, &callError))
				return fail("script '" + resolvedPath + "' failed to run" +
					(callError.empty() ? std::string() : ": " + callError));
			if (!returned.AsTable(&table))
				return fail("script '" + resolvedPath + "' returned a " + returned.TypeName() +
					" value; a table is required (add `return { ... }` to the script)");

			s_ScriptValueModuleCache[resolvedPath] = ScriptValueModuleCacheEntry { returned, fingerprint };
		}

		const ScriptValue fieldValue = table.GetField(field.c_str());
		if (fieldValue.IsNil())
			return fail("script '" + scriptPath + "' has no field '" + field + "' (its returned table "
				"declares no such string key)");
		if (!ScriptValueToText(fieldValue, out))
			return fail("script '" + scriptPath + "' field '" + field + "' is a " + fieldValue.TypeName() +
				" value, which has no text representation for a UI binding");
		if (error)
			error->clear();
		return true;
	}

	void ScriptEngine::Init()
	{
		if (s_Vm) { AssertOwnerThread(); return; }
		s_OwnerThread = std::this_thread::get_id();
		std::string error;
		auto vm = std::make_unique<LuauVm>();
		if (!vm->Init(&error))
			throw std::runtime_error("[Lua] failed to initialize the Luau VM: " + error);
		s_Vm = std::move(vm);
		try
		{
			const auto& scripting = ScriptingSettings::Get();
			SetSandboxPolicy({ scripting.SandboxInstructionLimit, scripting.SandboxTimeLimitMs });
			s_Bindings = std::make_unique<ScriptBindingContext>(*s_Vm);
			if (!s_Bindings->IsValid())
				throw std::runtime_error("[Lua] failed to create the script binding context");


			s_LookupField = CompileHelper(kFieldLookupSource, "WorldEngine.FieldLookup", &error);
			s_CollectFieldNames = CompileHelper(kFieldCollectorSource, "WorldEngine.FieldNames", &error);
			s_CollectEntries = CompileHelper(kEntryCollectorSource, "WorldEngine.FieldEntries", &error);
			s_SetIndex = CompileHelper(kSetIndexSource, "WorldEngine.SetIndex", &error);
			if (!s_LookupField.IsValid() || !s_CollectFieldNames.IsValid() ||
				!s_CollectEntries.IsValid() || !s_SetIndex.IsValid())
				throw std::runtime_error("[Lua] failed to create script helpers: " + error);

			RegisterMathTypes();
			if (!RegisterComponentProxyBinding(*s_Bindings, &error))
				throw std::runtime_error("[Lua] failed to register the component proxy binding: " + error);
			if (!RegisterGameplayServiceBindings(*s_Bindings, &error))
				throw std::runtime_error("[Lua] failed to register the gameplay service bindings: " + error);
			if (!RegisterAudioBindings(*s_Bindings, &error))
				throw std::runtime_error("[Lua] failed to register the audio bindings: " + error);
			if (!RegisterPhysicsBindings(*s_Bindings, &error))
				throw std::runtime_error("[Lua] failed to register the physics bindings: " + error);
			if (!RegisterCameraBindings(*s_Bindings, &error))
				throw std::runtime_error("[Lua] failed to register the camera & post-process bindings: " + error);
			if (!RegisterGameplayBindings(*s_Bindings, &error))
				throw std::runtime_error("[Lua] failed to register the gameplay bindings: " + error);
			if (!RegisterStreamingBindings(*s_Bindings, &error))
				throw std::runtime_error("[Lua] failed to register the streaming bindings: " + error);
			if (!RegisterNetworkBindings(*s_Bindings, &error))
				throw std::runtime_error("[Lua] failed to register the network bindings: " + error);
			if (!RegisterParticleBindings(*s_Bindings, &error))
				throw std::runtime_error("[Lua] failed to register the particle bindings: " + error);
			if (!RegisterCurveBindings(*s_Bindings, &error))
				throw std::runtime_error("[Lua] failed to register the curve bindings: " + error);
			if (!RegisterUiBindings(*s_Bindings, &error))
				throw std::runtime_error("[Lua] failed to register the UI bindings: " + error);
			if (!RegisterEventBindings(*s_Bindings, &error))
				throw std::runtime_error("[Lua] failed to register the event/timer bindings: " + error);
			if (!RegisterEcsBindings(*s_Bindings, &error))
				throw std::runtime_error("[Lua] failed to register the ECS bindings: " + error);
			if (!ScriptTaskScheduler::RegisterBindings(*s_Bindings, &error))
				throw std::runtime_error("[Lua] failed to register the task scheduler bindings: " + error);
			if (!PluginScriptLibrary::BindAll(*s_Bindings, &error))
				throw std::runtime_error("[Lua] failed to bind the plugin script functions: " + error);
		}
		catch (...)
		{
			ShutdownInternal();
			throw;
		}
		if (Log::GetCoreLogger()) WLD_CORE_INFO("[Lua] ScriptEngine initialized successfully.");
	}

	void ScriptEngine::Shutdown()
	{
		if (s_Vm)
		{
			AssertOwnerThread();
			// Hosts release all scene/preview references before entering this function.
			ShutdownInternal();
		}
		s_ContentContext = nullptr;
	}

	void ScriptEngine::Init(WorldContext& context)
	{
		s_ContentContext = &context;
	}

	bool ResolveScriptDiskPath(std::string_view logicalPath, std::filesystem::path& out, std::string* error)
	{
		Vfs::Path normalized;
		std::error_code normalizeError;
		if (!Vfs::Normalize(logicalPath, normalized, normalizeError))
		{
			if (error)
				*error = "invalid script path (absolute paths and `.`/`..` segments are rejected): "
					+ std::string(logicalPath);
			return false;
		}

		const Vfs::Vfs* vfs = nullptr;
		if (s_ContentContext)
			vfs = &s_ContentContext->Vfs();
		else if (Application::HasInstance())
			vfs = &Application::Get().GetContext().Vfs();
		if (vfs)
		{
			Vfs::StatInfo stat;
			std::error_code statError;
			if (vfs->Resolve(normalized, stat, statError) && stat.source == Vfs::Source::Package)
			{
				if (error)
					*error = "Read-only in package (script provided by the package): " + normalized;
				return false;
			}
		}

		const std::filesystem::path diskPath =
			World::Paths::AssetRoot() / std::filesystem::path(normalized);
		std::error_code fileError;
		if (!std::filesystem::is_regular_file(diskPath, fileError))
		{
			if (error)
				*error = "script file not found on disk: " + diskPath.string();
			return false;
		}

		std::error_code absoluteError;
		const std::filesystem::path absolute = std::filesystem::absolute(diskPath, absoluteError);
		out = absoluteError ? diskPath : absolute;
		if (error)
			error->clear();
		return true;
	}

	LuauVm& ScriptEngine::GetState()
	{
		AssertOwnerThread();
		return *s_Vm;
	}

	ScriptBindingContext& ScriptEngine::GetBindingContext()
	{
		AssertOwnerThread();
		if (!s_Bindings) throw std::logic_error("ScriptEngine is not initialized");
		return *s_Bindings;
	}

	void ScriptEngine::SetSandboxPolicy(const Sandbox::Policy& policy)
	{
		if (IsInitialized()) AssertOwnerThread();
		s_SandboxPolicy = policy;
		if (s_Vm) Sandbox::SetDefaultPolicy(s_Vm->State(), policy);
	}

	Sandbox::Policy ScriptEngine::GetSandboxPolicy()
	{
		if (IsInitialized()) AssertOwnerThread();
		return s_Vm ? Sandbox::GetDefaultPolicy(s_Vm->State()) : s_SandboxPolicy;
	}

	void ScriptEngine::DefineMathType()
	{
		if (IsInitialized()) AssertOwnerThread();
		auto vec2 = VectorDescription("vec2", 2);
		vec2.Operators = { { "add", "vec2", "vec2" }, { "sub", "vec2", "vec2" },
			{ "mul", "number", "vec2" }, { "mul", "vec2", "vec2" }, { "div", "number", "vec2" }, { "div", "vec2", "vec2" } };
		vec2.BindFunc = [](ScriptBindingContext& bindings) { RegisterBuiltinVec2Binding(bindings); };
		LuaReflectionRegistry::Register(vec2);

		auto vec3 = VectorDescription("vec3", 3);
		vec3.Methods.push_back({ "normalize", {}, "vec3", "Return a normalized vector", true });
		vec3.Methods.push_back({ "dot", {{ "other", "vec3", "Other vector" }}, "number", "Dot product", true });
		vec3.Methods.push_back({ "cross", {{ "other", "vec3", "Other vector" }}, "vec3", "Cross product", true });
		vec3.Methods.push_back({ "distance", {{ "other", "vec3", "Other vector" }}, "number", "Euclidean distance to another vector", true });
		vec3.Operators = { { "add", "vec3", "vec3" }, { "sub", "vec3", "vec3" },
			{ "mul", "number", "vec3" }, { "mul", "vec3", "vec3" }, { "div", "number", "vec3" }, { "div", "vec3", "vec3" } };
		vec3.BindFunc = [](ScriptBindingContext& bindings) { RegisterBuiltinVec3Binding(bindings); };
		LuaReflectionRegistry::Register(vec3);

		auto vec4 = VectorDescription("vec4", 4);
		vec4.BindFunc = [](ScriptBindingContext& bindings) { RegisterBuiltinVec4Binding(bindings); };
		LuaReflectionRegistry::Register(vec4);

		auto quat = LuaTypeReflection{};
		quat.ClassName = "quat";
		quat.Properties = {
			{ "x", "number", "Quaternion x component" },
			{ "y", "number", "Quaternion y component" },
			{ "z", "number", "Quaternion z component" },
			{ "w", "number", "Quaternion w (scalar) component" }
		};
		quat.Constructors = {
			{ "new", {{ "x", "number", "X component" }, { "y", "number", "Y component" },
				{ "z", "number", "Z component" }, { "w", "number", "W (scalar) component" }},
				"quat", "Create a quaternion from x, y, z and w", false }
		};
		quat.Methods = {
			{ "identity", {}, "quat", "Return the identity rotation", false },
			{ "fromEuler", {{ "xDeg", "number", "Rotation around X in degrees" },
				{ "yDeg", "number", "Rotation around Y in degrees" }, { "zDeg", "number", "Rotation around Z in degrees" }},
				"quat", "Create a quaternion from Euler angles in degrees (glm::quat order)", false },
			{ "fromAxisAngle", {{ "axis", "vec3", "Rotation axis (normalized internally)" },
				{ "degrees", "number", "Rotation angle in degrees" }},
				"quat", "Create a quaternion from an axis and an angle in degrees", false }
		};
		quat.Operators = { { "mul", "vec3", "vec3" }, { "mul", "quat", "quat" } };
		quat.BindFunc = [](ScriptBindingContext& bindings) { RegisterBuiltinQuatBinding(bindings); };
		LuaReflectionRegistry::Register(quat);
	}

	void ScriptEngine::RegisterMathTypes()
	{
		AssertOwnerThread();
		if (!s_Bindings) throw std::logic_error("ScriptEngine is not initialized");
		DefineMathType();
		RegisterBuiltinEntityLuaType();
		RegisterBuiltinMat3LuaType();
		RegisterBuiltinMat4LuaType();
		for (const auto& type : LuaReflectionRegistry::GetTable())
			if (type.BindFunc) type.BindFunc(*s_Bindings);
	}

	bool ScriptEngine::GenerateLuaStubs()
	{
		AssertOwnerThread();
		if (WorldContext* ctx = ResolveWorldContext(s_ActiveScene))
		{
			SyncProjectScriptComponents(ctx);
			return GenerateLuaStubs(ctx->Schemas());
		}

		std::string error;
		const std::filesystem::path path(World::Paths::AssetRoot() / "scripts/intermediate/WorldEngineAPI.luau");
		if (!LuaStubGenerator::Generate(path, error))
		{
			if (Log::GetCoreLogger()) WLD_CORE_ERROR("[Lua] {0}", error);
			return false;
		}
		return true;
	}

	bool ScriptEngine::GenerateLuaStubs(const Schema::SchemaRegistry& schemas)
	{
		AssertOwnerThread();
		if (WorldContext* ctx = ResolveWorldContext(s_ActiveScene); ctx && &ctx->Schemas() == &schemas)
			SyncProjectScriptComponents(ctx);

		std::string error;
		const std::filesystem::path path(World::Paths::AssetRoot() / "scripts/intermediate/WorldEngineAPI.luau");
		const std::vector<const Schema::TypeSchema*> components = schemas.List(Schema::TypeCategory::Component);
		std::size_t serviceCount = 0;
		const ScriptServiceBinding* services = GameplayServiceBindings(&serviceCount);
		std::vector<const ScriptServiceBinding*> serviceList;
		serviceList.reserve(serviceCount);
		for (std::size_t index = 0; index < serviceCount; ++index)
			serviceList.push_back(&services[index]);
		std::size_t audioCount = 0;
		const ScriptServiceBinding* audioTables = AudioServiceBindings(&audioCount);
		for (std::size_t index = 0; index < audioCount; ++index)
			serviceList.push_back(&audioTables[index]);
		std::size_t physicsCount = 0;
		const ScriptServiceBinding* physicsTables = PhysicsServiceBindings(&physicsCount);
		for (std::size_t index = 0; index < physicsCount; ++index)
			serviceList.push_back(&physicsTables[index]);
		std::size_t cameraCount = 0;
		const ScriptServiceBinding* cameraTables = CameraServiceBindings(&cameraCount);
		for (std::size_t index = 0; index < cameraCount; ++index)
			serviceList.push_back(&cameraTables[index]);
		std::size_t gpCount = 0;
		const ScriptServiceBinding* gpTables = GameplayCoreServiceBindings(&gpCount);
		for (std::size_t index = 0; index < gpCount; ++index)
			serviceList.push_back(&gpTables[index]);
		std::size_t strCount = 0;
		const ScriptServiceBinding* strTables = StreamingServiceBindings(&strCount);
		for (std::size_t index = 0; index < strCount; ++index)
			serviceList.push_back(&strTables[index]);
		std::size_t networkCount = 0;
		const ScriptServiceBinding* networkTables = NetworkServiceBindings(&networkCount);
		for (std::size_t index = 0; index < networkCount; ++index)
			serviceList.push_back(&networkTables[index]);
		std::size_t particleCount = 0;
		const ScriptServiceBinding* particleTables = ParticleServiceBindings(&particleCount);
		for (std::size_t index = 0; index < particleCount; ++index)
			serviceList.push_back(&particleTables[index]);
		std::size_t vfxCount = 0;
		const ScriptServiceBinding* vfxTables = VfxServiceBindings(&vfxCount);
		for (std::size_t index = 0; index < vfxCount; ++index)
			serviceList.push_back(&vfxTables[index]);
		std::size_t curveCount = 0;
		const ScriptServiceBinding* curveTables = CurveServiceBindings(&curveCount);
		for (std::size_t index = 0; index < curveCount; ++index)
			serviceList.push_back(&curveTables[index]);
		std::size_t uiCount = 0;
		const ScriptServiceBinding* uiTables = ScriptUiBindings(&uiCount);
		std::vector<const ScriptServiceBinding*> uiList;
		uiList.reserve(uiCount);
		for (std::size_t index = 0; index < uiCount; ++index)
			uiList.push_back(&uiTables[index]);
		std::size_t eventCount = 0;
		const ScriptServiceBinding* eventTables = ScriptEventBindings(&eventCount);
		for (std::size_t index = 0; index < eventCount; ++index)
			serviceList.push_back(&eventTables[index]);
		std::size_t ecsCount = 0;
		const ScriptServiceBinding* ecsTables = ScriptEcsBindings(&ecsCount);
		for (std::size_t index = 0; index < ecsCount; ++index)
			serviceList.push_back(&ecsTables[index]);
		std::size_t taskCount = 0;
		const ScriptServiceBinding* taskTables = ScriptTaskScheduler::TaskServiceBindings(&taskCount);
		for (std::size_t index = 0; index < taskCount; ++index)
			serviceList.push_back(&taskTables[index]);
		if (!LuaStubGenerator::Generate(path, LuaReflectionRegistry::GetTable(), components, serviceList,
			uiList, PluginScriptLibrary::StubTables(), error))
		{
			if (Log::GetCoreLogger()) WLD_CORE_ERROR("[Lua] {0}", error);
			return false;
		}
		return true;
	}

	std::unordered_map<std::string, std::string> ScriptEngine::ParseFieldAnnotations(const std::string& scriptText)
	{
		return ParseFieldAnnotationsInternal(scriptText);
	}





}
