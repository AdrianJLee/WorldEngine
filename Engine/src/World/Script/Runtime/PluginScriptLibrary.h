#pragma once

// ============================================================================
//
//
// ============================================================================

#include "World/Core/Export.h"
#include "World/Plugins/WePluginApi.h"

#include <cstddef>
#include <string>
#include <vector>

namespace World
{
	class ScriptBindingContext;
	struct ScriptServiceBinding;

	struct PluginScriptFunctionInfo
	{
		std::string PluginId;
		std::string Name;
		std::string Namespace;
		std::string Member;
		std::string Signature;
		std::string Doc;
	};

	class WLD_API PluginScriptLibrary
	{
	public:
		static bool Register(const std::string& pluginId,
			const Plugins::WeScriptFunctionDesc& desc, std::string* error = nullptr);

		static bool Unregister(const std::string& pluginId, const std::string& name,
			std::string* error = nullptr);
		static std::size_t UnregisterAll(const std::string& pluginId);

		static std::size_t Count();
		static bool IsRegistered(const std::string& pluginId, const std::string& name);
		static std::string OwnerOf(const std::string& name);
		static bool Describe(const std::string& pluginId, const std::string& name,
			PluginScriptFunctionInfo* out);
		static std::vector<PluginScriptFunctionInfo> Snapshot();

		static const std::vector<const ScriptServiceBinding*>& StubTables();

		static bool BindAll(ScriptBindingContext& bindings, std::string* error = nullptr);
		static void OnVmShutdown();
	};
}
