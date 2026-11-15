#pragma once

#include "World/Core/Export.h"

#include <cstddef>
#include <filesystem>
#include <string>
#include <vector>

namespace World
{
	struct LuaTypeReflection;

	namespace Schema { struct TypeSchema; }

	struct ScriptServiceBinding;

	class WLD_API LuaStubGenerator
	{
	public:
		// Pure rendering: neither the registry, output nor filesystem changes on failure.
		static bool Render(const std::vector<LuaTypeReflection>& types, std::string& output, std::string& error);

		static bool Render(const std::vector<LuaTypeReflection>& types,
			const std::vector<const Schema::TypeSchema*>& components, std::string& output, std::string& error);

		static bool Render(const std::vector<LuaTypeReflection>& types,
			const std::vector<const Schema::TypeSchema*>& components,
			const std::vector<const ScriptServiceBinding*>& services,
			std::string& output, std::string& error);

		static bool Render(const std::vector<LuaTypeReflection>& types,
			const std::vector<const Schema::TypeSchema*>& components,
			const std::vector<const ScriptServiceBinding*>& services,
			const std::vector<const ScriptServiceBinding*>& uiTables,
			std::string& output, std::string& error);

		static bool Render(const std::vector<LuaTypeReflection>& types,
			const std::vector<const Schema::TypeSchema*>& components,
			const std::vector<const ScriptServiceBinding*>& services,
			const std::vector<const ScriptServiceBinding*>& uiTables,
			const std::vector<const ScriptServiceBinding*>& pluginTables,
			std::string& output, std::string& error);

		// A successful unchanged generation leaves the destination timestamp intact.
		// A failed generation retains the last valid destination and reports its path.
		static bool Generate(const std::filesystem::path& outputPath, std::string& error);
		static bool Generate(const std::filesystem::path& outputPath, const std::vector<LuaTypeReflection>& types, std::string& error);
		static bool Generate(const std::filesystem::path& outputPath, const std::vector<LuaTypeReflection>& types,
			const std::vector<const Schema::TypeSchema*>& components, std::string& error);
		static bool Generate(const std::filesystem::path& outputPath, const std::vector<LuaTypeReflection>& types,
			const std::vector<const Schema::TypeSchema*>& components,
			const std::vector<const ScriptServiceBinding*>& services, std::string& error);
		static bool Generate(const std::filesystem::path& outputPath, const std::vector<LuaTypeReflection>& types,
			const std::vector<const Schema::TypeSchema*>& components,
			const std::vector<const ScriptServiceBinding*>& services,
			const std::vector<const ScriptServiceBinding*>& uiTables, std::string& error);
		static bool Generate(const std::filesystem::path& outputPath, const std::vector<LuaTypeReflection>& types,
			const std::vector<const Schema::TypeSchema*>& components,
			const std::vector<const ScriptServiceBinding*>& services,
			const std::vector<const ScriptServiceBinding*>& uiTables,
			const std::vector<const ScriptServiceBinding*>& pluginTables, std::string& error);
	};
}
