#include "World/Ai/SelfValidation.h"
#include "World/Ai/CommandRegistry.h"
#include "World/WUI/WuiJson.h"

#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

#define CHECK(expr) \
	do { \
		if (!(expr)) { \
			std::fprintf(stderr, "[FAIL] %s:%d: %s\n", __FILE__, __LINE__, #expr); \
			std::exit(1); \
		} \
	} while (false)

namespace fs = std::filesystem;

int main()
{
	using namespace World::Ai;
	using namespace World::Wui;

	std::printf("Running WorldAiSelfValidationTests...\n");

	auto& registry = CommandRegistry::Get();

	{
		CHECK(registry.HasCommand("project.validate"));
		CHECK(registry.HasCommand("asset.validate"));
		CHECK(registry.HasCommand("schema.list"));
		CHECK(registry.HasCommand("schema.describe"));
		CHECK(registry.HasCommand("api.luau_stubs"));
		CHECK(registry.HasCommand("docs.search"));
		CHECK(registry.HasCommand("datatable.compile"));
		CHECK(registry.HasCommand("asset.import"));
	}

	{
		std::string result;
		std::string error;
		CHECK(registry.Dispatch("schema.list", {}, result, error));
		CHECK(!result.empty());

		auto jsonList = JsonValue::Parse(result, nullptr);
		CHECK(jsonList.has_value());
		const auto* comps = jsonList->Find("components");
		CHECK(comps != nullptr && comps->type == JsonValue::Type::Array);

		bool foundTransform = false;
		for (const auto& item : comps->Array)
		{
			if (item.AsString() == "TransformComponent")
				foundTransform = true;
		}
		CHECK(foundTransform);

		// describe TransformComponent
		std::map<std::string, std::string> descArgs = { {"component", "TransformComponent"} };
		CHECK(registry.Dispatch("schema.describe", descArgs, result, error));
		auto jsonDesc = JsonValue::Parse(result, nullptr);
		CHECK(jsonDesc.has_value());
		const auto* fields = jsonDesc->Find("fields");
		CHECK(fields != nullptr && fields->type == JsonValue::Type::Array);
		CHECK(!fields->Array.empty());
	}

	{
		std::string result;
		std::string error;
		CHECK(registry.Dispatch("api.luau_stubs", {}, result, error));
		CHECK(!result.empty());
		CHECK(result.find("class") != std::string::npos || result.find("declare") != std::string::npos);
	}

	{
		std::string result;
		std::string error;
		std::map<std::string, std::string> args = { {"path", "non_existent_asset_xyz.wmat"} };
		CHECK(registry.Dispatch("asset.validate", args, result, error));
		auto jsonReport = JsonValue::Parse(result, nullptr);
		CHECK(jsonReport.has_value());
		const auto* validVal = jsonReport->Find("valid");
		CHECK(validVal && !validVal->AsBool());
		const auto* errs = jsonReport->Find("errors");
		CHECK(errs && !errs->Array.empty());
		const auto* codeVal = errs->Array[0].Find("code");
		CHECK(codeVal && codeVal->AsString() == "ERR_ASSET_NOT_FOUND");
	}

	{
		const fs::path tempProj = fs::current_path() / "build" / "tmp_test_project_validate";
		std::error_code ec;
		fs::remove_all(tempProj, ec);
		fs::create_directories(tempProj / "assets" / "scripts", ec);

		auto r1 = SelfValidation::ValidateProject(tempProj.string());
		CHECK(!r1.valid);
		bool foundMissingManifest = false;
		for (const auto& err : r1.errors)
		{
			if (err.code == "ERR_PROJECT_MANIFEST_MISSING")
				foundMissingManifest = true;
		}
		CHECK(foundMissingManifest);

		{
			std::ofstream f(tempProj / "project.we.yaml");
			f << "name: TestProject\nversion: 1.0.0\n";
		}

		{
			std::ofstream s(tempProj / "assets" / "scripts" / "broken.luau");
			s << "function invalid_syntax(\n  -- missing closing parenthesis\nend\n";
		}

		auto r2 = SelfValidation::ValidateProject(tempProj.string());
		CHECK(!r2.valid);
		bool foundSyntaxError = false;
		for (const auto& err : r2.errors)
		{
			if (err.code == "ERR_LUAU_SYNTAX")
				foundSyntaxError = true;
		}
		CHECK(foundSyntaxError);

		{
			std::ofstream s(tempProj / "assets" / "scripts" / "broken.luau");
			s << "function valid_syntax()\n  return 42\nend\n";
		}

		auto r3 = SelfValidation::ValidateProject(tempProj.string());
		CHECK(r3.valid);
		CHECK(r3.errors.empty());
		CHECK(r3.metrics["scripts_checked"] == "1");

		fs::remove_all(tempProj, ec);
	}

	std::printf("WorldAiSelfValidationTests PASSED.\n");
	return 0;
}
