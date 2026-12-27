#pragma once
#include "World/Core/Export.h"
#include "World/Script/Vm/Sandbox.h"
#include "World/Script/Runtime/ComponentPropertyModel.h"
#include "World/Script/Runtime/ScriptScope.h"
#include "World/Scene/Scene.h"
#include <algorithm>
#include <cstddef>
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

namespace World
{
	class LuauVm;
	class ScriptBindingContext;
	class ScriptValue;
	class WorldContext;

	namespace Schema { class SchemaRegistry; }
	namespace Wui { class WuiContext; }
	namespace UI { struct UiInputCommand; }

	// Internal WorldRuntime path. No strings or callbacks cross the Game DLL ABI.
	bool DispatchScriptUiAction(const UI::UiInputCommand& command, std::uint64_t activationId);

	struct LuaPropDesc
	{
		std::string Name;
		std::string LuaType;
		std::string Description;
	};

	struct LuaFunctionDesc
	{
		std::string Name;
		std::vector<LuaPropDesc> Parameters;
		std::string ReturnType;
		std::string Description;
		bool IsMethod = true;
	};

	struct LuaOperatorDesc
	{
		std::string Name;
		std::string OperandType;
		std::string ReturnType;
	};

	// Metadata describes only APIs actually bound into the Lua VM.
	struct LuaTypeReflection
	{
		std::string ClassName;
		std::vector<LuaPropDesc> Properties;
		std::function<void(ScriptBindingContext&)> BindFunc;
		std::vector<LuaFunctionDesc> Methods;
		std::vector<LuaFunctionDesc> Constructors;
		std::vector<LuaOperatorDesc> Operators;
	};

	class WLD_API LuaReflectionRegistry
	{
	public:
		static std::vector<LuaTypeReflection>& GetTable();
		static bool Register(const LuaTypeReflection& desc)
		{
			auto& table = GetTable();
			if (std::any_of(table.begin(), table.end(), [&](const auto& item) { return item.ClassName == desc.ClassName; }))
				return false;
			table.push_back(desc);
			return true;
		}
	};

	struct LuaTypeRegistrar
	{
		LuaTypeRegistrar(const LuaTypeReflection& desc)
		{
			LuaReflectionRegistry::Register(desc);
		}
	};

	// Explicit references also retain the binding objects in static-library hosts.
	void RegisterBuiltinEntityLuaType();
	void RegisterBuiltinMat3LuaType();
	void RegisterBuiltinMat4LuaType();
	void RegisterBuiltinVec2Binding(ScriptBindingContext& bindings);
	void RegisterBuiltinVec3Binding(ScriptBindingContext& bindings);
	void RegisterBuiltinVec4Binding(ScriptBindingContext& bindings);
	void RegisterBuiltinQuatBinding(ScriptBindingContext& bindings);
	WLD_API bool RegisterComponentProxyBinding(ScriptBindingContext& bindings, std::string* error);

	class WLD_API ScriptEngine
	{
	public:
		static void Init();
		static void Init(World::WorldContext& context);
		static void Shutdown();
		static bool IsInitialized();
		static void AssertOwnerThread();

		static void SetActiveScene(Scene* scene);
		static Scene* GetActiveScene();

		static std::size_t LoadSystemScripts(Scene& scene, const std::filesystem::path& systemsDir);
		static std::size_t LoadSystemScripts(Scene& scene);
		static std::size_t UnloadSystemScripts(Scene& scene);
		static std::size_t ReloadSystemScript(Scene& scene, const std::string& logicalPath);
		static std::size_t PollSystemScriptReload(Scene& scene, double deltaSeconds);
		static void NoteScriptSystem(const std::string& systemName);
		static void NoteScriptStartupSystem(const std::string& systemName);
		static void NoteScriptTeardownSystem(const std::string& systemName);
		static void NoteScriptComponentObserver(std::uint64_t observerId);
		static void NoteScriptChangeObserver(std::uint64_t observerId);
		static void NoteScriptExternalSubscription(std::uint64_t handle, ScriptHandleUnregisterFn unregisterFn);

		static bool LoadLevelScript(Scene& scene, const std::string& logicalPath);
		static void UnloadLevelScript(Scene& scene);
		static ScriptScopeId CurrentLoadingScope();

		static ScriptValue GetOrInitHotState(const std::string& key, const ScriptValue& defaultTable);
		static void ClearHotStates();

		static bool RequireScriptLib(const std::string& name, ScriptValue& out, std::string* error = nullptr);

		static bool ReadScriptValue(const std::string& scriptPath, const std::string& field,
			std::string& out, std::string* error = nullptr);

		static std::size_t DrawScriptUi(Scene& scene, Wui::WuiContext& context);
		static void RegisterScriptUiDraw(const ScriptValue& fn, std::string* error = nullptr);
		static void ClearScriptUiDraws(const std::string& logicalPath);

		static std::size_t GetScriptErrorCount();
		static std::vector<std::string> GetRecentScriptErrors();
		static void ClearScriptErrors();
		static void RecordScriptError(std::string error);

		static void DefineMathType();
		static void RegisterMathTypes();

		static bool GenerateLuaStubs();
		static bool GenerateLuaStubs(const Schema::SchemaRegistry& schemas);
		static std::unordered_map<std::string, std::string> ParseFieldAnnotations(const std::string& scriptText);

		//


		static LuauVm& GetState();
		static ScriptBindingContext& GetBindingContext();


		static void SetSandboxPolicy(const Sandbox::Policy& policy);
		static Sandbox::Policy GetSandboxPolicy();
	};
}
