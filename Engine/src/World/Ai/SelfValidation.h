#pragma once

#include "World/Core/Export.h"

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace World::Ai
{
	struct WLD_API ValidationError
	{
		std::string code;
		std::string file;
		int line = 0;
		std::string message;
	};

	struct WLD_API ValidationReport
	{
		bool valid = true;
		std::vector<ValidationError> errors;
		std::vector<std::string> warnings;
		std::map<std::string, std::string> metrics;

		std::string ToJson() const;
	};

	class WLD_API SelfValidation
	{
	public:
		static ValidationReport ValidateProject(const std::string& projectRoot = "");

		static ValidationReport ValidateAsset(const std::string& assetPath, const std::string& projectRoot = "");

		static std::string ListSchemas();

		static std::string DescribeSchema(const std::string& componentName);

		static std::string GetLuauStubs(const std::string& projectRoot = "");

		static std::string SearchDocs(const std::string& query, const std::string& projectRoot = "");

		static std::string CompileDataTable(const std::string& tablePath, const std::string& projectRoot = "");

		static std::string ImportAsset(const std::string& sourcePath, const std::string& targetRelPath = "", const std::string& replaceAssetId = "", const std::string& projectRoot = "");

		static void RegisterCommands();
		static void RegisterCommands(class CommandRegistry& reg);
	};
}
