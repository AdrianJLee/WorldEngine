#include "wldpch.h"
#include "World/Script/Runtime/PluginScriptLibrary.h"

#include "World/Core/Log.h"
#include "World/Script/Runtime/ScriptEngine.h"
#include "World/Script/Bindings/BindServices.h"
#include "World/Script/Vm/LuauVm.h"
#include "World/Script/Vm/ScriptBindingContext.h"
#include "World/Script/Vm/ScriptRef.h"
#include "World/Script/Vm/ScriptValue.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace World
{
	namespace
	{
		using Plugins::WeScriptCallApi;
		using Plugins::WeScriptFunctionCallback;
		using Plugins::WeScriptFunctionDesc;
		using Plugins::WE_PLUGIN_ABI_VERSION;

		constexpr std::size_t kMaxScriptFunctionParams = 16;

		bool FailWith(std::string* error, const std::string& message)
		{
			if (error) *error = message;
			return false;
		}

		bool IsNameStart(char c)
		{
			return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_';
		}

		bool IsNameChar(char c)
		{
			return IsNameStart(c) || (c >= '0' && c <= '9');
		}

		bool IsIdentifier(const std::string& name)
		{
			static const std::set<std::string> keywords = {
				"and", "break", "do", "else", "elseif", "end", "false", "for", "function",
				"goto", "if", "in", "local", "nil", "not", "or", "repeat", "return", "then",
				"true", "until", "while"
			};
			if (name.empty() || !IsNameStart(name.front())) return false;
			for (char c : name)
				if (!IsNameChar(c)) return false;
			return keywords.count(name) == 0;
		}

		bool IsDocLine(const std::string& doc)
		{
			if (doc.empty()) return true;
			const std::size_t first = doc.find_first_not_of(' ');
			if (first != std::string::npos && doc[first] == '@') return false;
			return std::none_of(doc.begin(), doc.end(),
				[](unsigned char c) { return c < 32 || c == 127; });
		}

		bool IsAllowedParamType(const std::string& type)
		{
			return type == "number" || type == "integer" || type == "boolean"
				|| type == "string" || type == "any";
		}

		bool IsAllowedReturnType(const std::string& type)
		{
			return type == "number" || type == "integer" || type == "boolean"
				|| type == "string" || type == "nil" || type == "any";
		}

		void SkipSpaces(const std::string& text, std::size_t* position)
		{
			while (*position < text.size() && (text[*position] == ' ' || text[*position] == '\t'))
				++*position;
		}

		bool ReadIdentifier(const std::string& text, std::size_t* position, std::string* out)
		{
			const std::size_t start = *position;
			while (*position < text.size() && IsNameChar(text[*position]))
				++*position;
			if (*position == start) return false;
			*out = text.substr(start, *position - start);
			return true;
		}

		const std::set<std::string>& StaticReservedNamespaces()
		{
			static const std::set<std::string> reserved = [] {
				std::set<std::string> names;
				names.insert("Input");
				names.insert("Level");
				names.insert("Save");
				names.insert("ui");
				names.insert("events");
				names.insert("timers");
				names.insert("WorldScript");
				std::size_t count = 0;
				const char* const* libraries = LuauVm::AllowedLibraries(&count);
				for (std::size_t index = 0; index < count; ++index)
					if (libraries[index] && libraries[index][0]) names.insert(libraries[index]);
				const char* const* forbidden = LuauVm::ForbiddenGlobals(&count);
				for (std::size_t index = 0; index < count; ++index)
					if (forbidden[index] && forbidden[index][0]) names.insert(forbidden[index]);
				return names;
			}();
			return reserved;
		}

		bool IsReservedNamespace(const std::string& name)
		{
			if (StaticReservedNamespaces().count(name)) return true;
			for (const LuaTypeReflection& type : LuaReflectionRegistry::GetTable())
				if (type.ClassName == name) return true;
			return false;
		}


		struct Entry
		{
			std::string PluginId;
			std::string Name;
			std::string Namespace;
			std::string Member;
			std::string Signature;
			std::string Doc;
			std::string ReturnType;
			std::vector<std::string> ParamNames;
			std::vector<std::string> ParamTypes;
			std::vector<ScriptServiceParam> Params;
			ScriptNativeFunction Function;
			ScriptServiceMethod Method;
		};

		struct State
		{
			std::map<std::string, Entry> Entries;
			std::vector<std::string> StubNames;
			std::vector<std::vector<ScriptServiceMethod>> StubMethods;
			std::vector<ScriptServiceBinding> StubBindings;
			std::vector<const ScriptServiceBinding*> StubTablePointers;
			bool Bound = false;
			std::set<std::string> CreatedNamespaces;
		};

		State& Registry()
		{
			static State state;
			return state;
		}

		std::vector<const Entry*> SortedEntries()
		{
			std::vector<const Entry*> entries;
			entries.reserve(Registry().Entries.size());
			for (const auto& item : Registry().Entries)
				entries.push_back(&item.second);
			std::sort(entries.begin(), entries.end(), [](const Entry* left, const Entry* right)
			{
				if (left->PluginId != right->PluginId) return left->PluginId < right->PluginId;
				return left->Name < right->Name;
			});
			return entries;
		}

		void PointEntryStorage(Entry& entry)
		{
			for (std::size_t index = 0; index < entry.Params.size(); ++index)
			{
				entry.Params[index].Name = entry.ParamNames[index].c_str();
				entry.Params[index].LuaType = entry.ParamTypes[index].c_str();
			}
			entry.Method.Name = entry.Member.c_str();
			entry.Method.Function = entry.Function;
			entry.Method.Params = entry.Params.empty() ? nullptr : entry.Params.data();
			entry.Method.ParamCount = entry.Params.size();
			entry.Method.ExpectedArgs = entry.Params.size();
			entry.Method.ReturnType = entry.ReturnType.c_str();
			entry.Method.Description = entry.Doc.c_str();
		}

		void RebuildStubTables()
		{
			State& state = Registry();
			std::map<std::string, std::vector<const Entry*>> groups;
			for (const Entry* entry : SortedEntries())
				groups[entry->Namespace].push_back(entry);

			state.StubNames.clear();
			state.StubMethods.clear();
			state.StubBindings.assign(groups.size(), ScriptServiceBinding {});
			state.StubTablePointers.clear();
			state.StubTablePointers.reserve(groups.size());

			for (const auto& group : groups)
			{
				state.StubNames.push_back(group.first);
				std::vector<ScriptServiceMethod> methods;
				methods.reserve(group.second.size());
				for (const Entry* entry : group.second)
					methods.push_back(entry->Method);
				state.StubMethods.push_back(std::move(methods));
			}
			for (std::size_t bindingIndex = 0; bindingIndex < state.StubBindings.size(); ++bindingIndex)
			{
				ScriptServiceBinding& binding = state.StubBindings[bindingIndex];
				binding.Name = state.StubNames[bindingIndex].c_str();
				binding.Description = "Global plugin script table; functions are registered by plugins "
					"(deterministic order = namespace, then plugin id + function name).";
				binding.Methods = state.StubMethods[bindingIndex].data();
				binding.MethodCount = state.StubMethods[bindingIndex].size();
				state.StubTablePointers.push_back(&binding);
			}
		}


		struct ScriptCallState
		{
			const ScriptValue* Args = nullptr;
			std::size_t Count = 0;
			std::string PluginId;
			std::string Name;
			std::vector<std::string> ArgStrings;
			ScriptValue Result;
			bool Pushed = false;
			bool OverflowLogged = false;
		};

		bool ReadArg(const ScriptCallState& state, uint32_t index, const ScriptValue** out)
		{
			if (!out || index >= state.Count) return false;
			*out = &state.Args[index];
			return true;
		}

		bool GetArgNumberBridge(void* userData, uint32_t index, double* out)
		{
			auto* state = static_cast<ScriptCallState*>(userData);
			const ScriptValue* value = nullptr;
			if (!state || !out || !ReadArg(*state, index, &value)) return false;
			return value->AsNumber(out);
		}

		bool GetArgStringBridge(void* userData, uint32_t index, const char** outUtf8)
		{
			auto* state = static_cast<ScriptCallState*>(userData);
			if (!state || !outUtf8) return false;
			const ScriptValue* value = nullptr;
			if (!ReadArg(*state, index, &value) || !value->IsString()) return false;
			if (index >= state->ArgStrings.size()) return false;
			std::string& storage = state->ArgStrings[index];
			if (!value->AsString(&storage)) return false;
			*outUtf8 = storage.c_str();
			return true;
		}

		bool GetArgBoolBridge(void* userData, uint32_t index, bool* out)
		{
			auto* state = static_cast<ScriptCallState*>(userData);
			const ScriptValue* value = nullptr;
			if (!state || !out || !ReadArg(*state, index, &value)) return false;
			return value->AsBool(out);
		}

		bool PushValue(ScriptCallState& state, const ScriptValue& value)
		{
			if (state.Pushed)
			{
				if (!state.OverflowLogged)
				{
					state.OverflowLogged = true;
					WLD_CORE_WARN("{0}", "[plugin] " + state.PluginId + ": script function '" + state.Name
						+ "' pushed more than one return value; the extra value was ignored");
				}
				return false;
			}
			state.Result = value;
			state.Pushed = true;
			return true;
		}

		bool PushNumberBridge(void* userData, double value)
		{
			auto* state = static_cast<ScriptCallState*>(userData);
			return state && PushValue(*state, ScriptValue::Number(value));
		}

		bool PushStringBridge(void* userData, const char* utf8)
		{
			auto* state = static_cast<ScriptCallState*>(userData);
			return state && PushValue(*state, ScriptValue::String(utf8 ? utf8 : ""));
		}

		bool PushBoolBridge(void* userData, bool value)
		{
			auto* state = static_cast<ScriptCallState*>(userData);
			return state && PushValue(*state, ScriptValue::Boolean(value));
		}

		bool PushNilBridge(void* userData)
		{
			auto* state = static_cast<ScriptCallState*>(userData);
			return state && PushValue(*state, ScriptValue::Nil());
		}

		ScriptNativeFunction MakeScriptFunctionAdapter(std::string pluginId, std::string name,
			WeScriptFunctionCallback callback, void* userData)
		{
			return [pluginId = std::move(pluginId), name = std::move(name), callback, userData](
				const ScriptValue* args, std::size_t argCount) -> ScriptValue
			{
				ScriptCallState state;
				state.Args = args;
				state.Count = argCount;
				state.PluginId = pluginId;
				state.Name = name;
				state.ArgStrings.resize(argCount);

				WeScriptCallApi call;
				call.UserData = &state;
				call.ArgCount = static_cast<uint32_t>(argCount);
				call.GetArgNumber = &GetArgNumberBridge;
				call.GetArgString = &GetArgStringBridge;
				call.GetArgBool = &GetArgBoolBridge;
				call.PushNumber = &PushNumberBridge;
				call.PushString = &PushStringBridge;
				call.PushBool = &PushBoolBridge;
				call.PushNil = &PushNilBridge;
				try
				{
					callback(userData, &call);
				}
				catch (const std::exception& exception)
				{
					throw std::logic_error("plugin script function '" + name
						+ "' raised an exception: " + exception.what());
				}
				catch (...)
				{
					throw std::logic_error("plugin script function '" + name
						+ "' raised an unknown exception");
				}
				if (!state.Pushed)
					return ScriptValue::Nil();
				return state.Result;
			};
		}


		bool OnScriptOwnerThread()
		{
			try
			{
				ScriptEngine::AssertOwnerThread();
				return true;
			}
			catch (...)
			{
				return false;
			}
		}

		bool BindEntry(ScriptBindingContext& bindings, const Entry& entry, std::string* error)
		{
			State& state = Registry();
			LuauVm* vm = bindings.Vm();
			if (!vm || !bindings.IsValid())
				return FailWith(error, "the Luau VM is not initialized");

			const ScriptValue existing = vm->GetGlobal(entry.Namespace.c_str());
			ScriptTableRef table;
			bool created = false;
			if (existing.IsNil())
			{
				table = vm->CreateTable();
				if (!table.IsValid())
					return FailWith(error, "failed to create the namespace table '" + entry.Namespace + "'");
				if (!vm->SetGlobal(entry.Namespace.c_str(), table.ToValue()))
					return FailWith(error, "failed to publish the namespace table '" + entry.Namespace + "'");
				created = true;
			}
			else
			{
				if (state.CreatedNamespaces.count(entry.Namespace) == 0)
					return FailWith(error, "global name '" + entry.Namespace + "' is already in use");
				if (!existing.AsTable(&table) || !table.IsValid())
					return FailWith(error, "global name '" + entry.Namespace + "' is not a table");
			}

			const ScriptValue function = bindings.CreateFunction(entry.Name.c_str(), entry.Function);
			if (!function.IsFunction())
			{
				if (created) vm->ClearGlobal(entry.Namespace.c_str());
				return FailWith(error, "failed to create the script function value");
			}
			if (!table.SetField(entry.Member.c_str(), function))
			{
				if (created) vm->ClearGlobal(entry.Namespace.c_str());
				return FailWith(error, "failed to bind the function into table '" + entry.Namespace + "'");
			}
			if (created) state.CreatedNamespaces.insert(entry.Namespace);
			return true;
		}

		void UnbindEntry(const Entry& entry)
		{
			if (!Registry().Bound || !ScriptEngine::IsInitialized() || !OnScriptOwnerThread())
				return;
			ScriptBindingContext& bindings = ScriptEngine::GetBindingContext();
			LuauVm* vm = bindings.Vm();
			if (!vm) return;
			const ScriptValue existing = vm->GetGlobal(entry.Namespace.c_str());
			ScriptTableRef table;
			if (!existing.AsTable(&table) || !table.IsValid()) return;
			table.SetField(entry.Member.c_str(), ScriptValue::Nil());
			bool remaining = false;
			for (const auto& item : Registry().Entries)
			{
				if (&item.second != &entry && item.second.Namespace == entry.Namespace)
				{
					remaining = true;
					break;
				}
			}
			if (!remaining)
			{
				vm->ClearGlobal(entry.Namespace.c_str());
				Registry().CreatedNamespaces.erase(entry.Namespace);
			}
		}

		bool ParseSignature(const char* raw, Entry& entry, std::string* error)
		{
			entry.Signature = raw ? raw : "";
			std::string text = entry.Signature;
			std::size_t position = 0;
			SkipSpaces(text, &position);
			if (position >= text.size())
				return true;

			if (text[position] != '(')
				return FailWith(error, "signature must start with '(' (got '" + text + "')");
			++position;
			SkipSpaces(text, &position);

			struct ParsedParam { std::string Name; std::string Type; bool Required = true; };
			std::vector<ParsedParam> parsed;
			bool sawOptional = false;
			if (position < text.size() && text[position] != ')')
			{
				while (true)
				{
					SkipSpaces(text, &position);
					ParsedParam param;
					if (!ReadIdentifier(text, &position, &param.Name) || !IsIdentifier(param.Name))
						return FailWith(error, "signature parameter " + std::to_string(parsed.size() + 1)
							+ " has an invalid name (expected a Lua identifier)");
					SkipSpaces(text, &position);
					if (position < text.size() && text[position] == '?')
					{
						param.Required = false;
						++position;
						SkipSpaces(text, &position);
					}
					if (position >= text.size() || text[position] != ':')
						return FailWith(error, "signature parameter '" + param.Name + "' is missing ':'");
					++position;
					SkipSpaces(text, &position);
					if (!ReadIdentifier(text, &position, &param.Type) || !IsAllowedParamType(param.Type))
						return FailWith(error, "signature parameter '" + param.Name
							+ "' must be number, integer, boolean, string or any");
					SkipSpaces(text, &position);
					if (position < text.size() && text[position] == '?')
					{
						param.Required = false;
						++position;
						SkipSpaces(text, &position);
					}
					for (const ParsedParam& previous : parsed)
						if (previous.Name == param.Name)
							return FailWith(error, "signature parameter '" + param.Name + "' is declared twice");
					if (!param.Required)
						sawOptional = true;
					else if (sawOptional)
						return FailWith(error, "signature parameter '" + param.Name
							+ "' is required but follows an optional parameter");
					parsed.push_back(std::move(param));
					if (parsed.size() > kMaxScriptFunctionParams)
						return FailWith(error, "signature has more than "
							+ std::to_string(kMaxScriptFunctionParams) + " parameters");
					if (position < text.size() && text[position] == ',')
					{
						++position;
						continue;
					}
					break;
				}
				SkipSpaces(text, &position);
			}
			if (position >= text.size() || text[position] != ')')
				return FailWith(error, "signature is missing the closing ')'");
			++position;
			SkipSpaces(text, &position);
			if (position < text.size() && text[position] == ':')
			{
				++position;
				SkipSpaces(text, &position);
				std::string returnType;
				if (!ReadIdentifier(text, &position, &returnType) || !IsAllowedReturnType(returnType))
					return FailWith(error, "signature return type must be number, integer, boolean, string, nil or any");
				entry.ReturnType = returnType;
				SkipSpaces(text, &position);
			}
			if (position != text.size())
				return FailWith(error, "signature has trailing text after the parameter list");

			entry.ParamNames.reserve(parsed.size());
			entry.ParamTypes.reserve(parsed.size());
			for (const ParsedParam& param : parsed)
			{
				entry.ParamNames.push_back(param.Name);
				entry.ParamTypes.push_back(param.Type);
			}
			entry.Params.resize(parsed.size());
			for (std::size_t index = 0; index < parsed.size(); ++index)
			{
				ScriptServiceParam& target = entry.Params[index];
				target.Name = entry.ParamNames[index].c_str();
				target.LuaType = entry.ParamTypes[index].c_str();
				target.Accepted = ScriptServiceArgType::None;
				target.Required = parsed[index].Required;
				target.Description = "";
			}
			return true;
		}

		Entry* FindEntry(const std::string& name)
		{
			const auto found = Registry().Entries.find(name);
			return found == Registry().Entries.end() ? nullptr : &found->second;
		}
	}

	bool PluginScriptLibrary::Register(const std::string& pluginId,
		const Plugins::WeScriptFunctionDesc& desc, std::string* error)
	{
		if (pluginId.empty())
			return FailWith(error, "empty plugin id");
		if (desc.StructSize < offsetof(Plugins::WeScriptFunctionDesc, Callback) + sizeof(desc.Callback))
			return FailWith(error, "script function descriptor struct too small (StructSize="
				+ std::to_string(desc.StructSize) + ")");
		if (desc.AbiVersion != WE_PLUGIN_ABI_VERSION)
			return FailWith(error, "script function descriptor ABI mismatch (descriptor="
				+ std::to_string(desc.AbiVersion) + " host=" + std::to_string(WE_PLUGIN_ABI_VERSION) + ")");
		if (!desc.Name || !desc.Name[0])
			return FailWith(error, "script function name is empty");
		if (!desc.Callback)
			return FailWith(error, "script function '" + std::string(desc.Name) + "' has no callback");

		Entry entry;
		entry.PluginId = pluginId;
		entry.Name = desc.Name;
		const std::size_t dot = entry.Name.find('.');
		if (dot == std::string::npos || entry.Name.find('.', dot + 1) != std::string::npos)
			return FailWith(error, "script function name '" + entry.Name
				+ "' must be '<namespace>.<function>' (exactly one dot)");
		entry.Namespace = entry.Name.substr(0, dot);
		entry.Member = entry.Name.substr(dot + 1);
		if (!IsIdentifier(entry.Namespace) || !IsIdentifier(entry.Member))
			return FailWith(error, "script function name '" + entry.Name
				+ "' must use valid Lua identifiers for both segments");
		if (IsReservedNamespace(entry.Namespace))
			return FailWith(error, "script function namespace '" + entry.Namespace
				+ "' is reserved by the engine");
		entry.Doc = desc.Doc ? desc.Doc : "";
		if (!IsDocLine(entry.Doc))
			return FailWith(error, "script function '" + entry.Name
				+ "' doc must be a single comment line");
		if (!ParseSignature(desc.Signature, entry, error))
			return false;

		const auto duplicate = Registry().Entries.find(entry.Name);
		if (duplicate != Registry().Entries.end())
			return FailWith(error, "script function '" + entry.Name
				+ "' is already registered by plugin '" + duplicate->second.PluginId + "'");

		entry.Function = MakeScriptFunctionAdapter(pluginId, entry.Name, desc.Callback, desc.UserData);
		entry.Method.Name = entry.Member.c_str();
		entry.Method.Function = entry.Function;
		entry.Method.Params = entry.Params.empty() ? nullptr : entry.Params.data();
		entry.Method.ParamCount = entry.Params.size();
		entry.Method.ExpectedArgs = entry.Params.size();
		entry.Method.ReturnType = entry.ReturnType.c_str();
		entry.Method.Description = entry.Doc.c_str();

		if (ScriptEngine::IsInitialized())
		{
			if (!OnScriptOwnerThread())
				return FailWith(error, "script function '" + entry.Name
					+ "' registration must run on the script owner thread");
			std::string bindError;
			if (!BindEntry(ScriptEngine::GetBindingContext(), entry, &bindError))
				return FailWith(error, "script function '" + entry.Name + "' could not be bound: " + bindError);
		}

		const std::string functionName = entry.Name;
		const auto inserted = Registry().Entries.emplace(functionName, std::move(entry));
		PointEntryStorage(inserted.first->second);
		RebuildStubTables();
		if (error) error->clear();
		return true;
	}

	bool PluginScriptLibrary::Unregister(const std::string& pluginId, const std::string& name,
		std::string* error)
	{
		if (pluginId.empty() || name.empty())
			return FailWith(error, "unregister needs a plugin id and a script function name");
		const auto found = Registry().Entries.find(name);
		if (found != Registry().Entries.end())
		{
			if (found->second.PluginId != pluginId)
				return FailWith(error, "script function '" + name + "' is owned by plugin '"
					+ found->second.PluginId + "'; unregister ignored");
			UnbindEntry(found->second);
			Registry().Entries.erase(found);
			RebuildStubTables();
			if (error) error->clear();
			return true;
		}
		if (error) error->clear();
		return true;
	}

	std::size_t PluginScriptLibrary::UnregisterAll(const std::string& pluginId)
	{
		if (pluginId.empty())
			return 0;
		std::size_t removed = 0;
		for (auto it = Registry().Entries.begin(); it != Registry().Entries.end();)
		{
			if (it->second.PluginId != pluginId)
			{
				++it;
				continue;
			}
			UnbindEntry(it->second);
			it = Registry().Entries.erase(it);
			++removed;
		}
		if (removed > 0)
			RebuildStubTables();
		return removed;
	}

	std::size_t PluginScriptLibrary::Count()
	{
		return Registry().Entries.size();
	}

	bool PluginScriptLibrary::IsRegistered(const std::string& pluginId, const std::string& name)
	{
		const Entry* entry = FindEntry(name);
		return entry && entry->PluginId == pluginId;
	}

	std::string PluginScriptLibrary::OwnerOf(const std::string& name)
	{
		const Entry* entry = FindEntry(name);
		return entry ? entry->PluginId : std::string();
	}

	bool PluginScriptLibrary::Describe(const std::string& pluginId, const std::string& name,
		PluginScriptFunctionInfo* out)
	{
		const Entry* entry = FindEntry(name);
		if (!entry || entry->PluginId != pluginId)
			return false;
		if (out)
		{
			out->PluginId = entry->PluginId;
			out->Name = entry->Name;
			out->Namespace = entry->Namespace;
			out->Member = entry->Member;
			out->Signature = entry->Signature;
			out->Doc = entry->Doc;
		}
		return true;
	}

	std::vector<PluginScriptFunctionInfo> PluginScriptLibrary::Snapshot()
	{
		std::vector<PluginScriptFunctionInfo> snapshot;
		snapshot.reserve(Registry().Entries.size());
		for (const Entry* entry : SortedEntries())
		{
			PluginScriptFunctionInfo info;
			info.PluginId = entry->PluginId;
			info.Name = entry->Name;
			info.Namespace = entry->Namespace;
			info.Member = entry->Member;
			info.Signature = entry->Signature;
			info.Doc = entry->Doc;
			snapshot.push_back(std::move(info));
		}
		return snapshot;
	}

	const std::vector<const ScriptServiceBinding*>& PluginScriptLibrary::StubTables()
	{
		return Registry().StubTablePointers;
	}

	bool PluginScriptLibrary::BindAll(ScriptBindingContext& bindings, std::string* error)
	{
		if (!bindings.IsValid() || !bindings.Vm())
			return FailWith(error, "the script binding context is not initialized");
		State& state = Registry();
		state.Bound = false;
		state.CreatedNamespaces.clear();
		for (const Entry* entry : SortedEntries())
		{
			std::string bindError;
			if (!BindEntry(bindings, *entry, &bindError))
			{
				WLD_CORE_ERROR("{0}", "[plugin] " + entry->PluginId + ": script function '"
					+ entry->Name + "' could not be bound: " + bindError);
			}
		}
		state.Bound = true;
		if (error) error->clear();
		return true;
	}

	void PluginScriptLibrary::OnVmShutdown()
	{
		Registry().Bound = false;
		Registry().CreatedNamespaces.clear();
	}
}
