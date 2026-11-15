//
#include "World/Asset/AssetTypeRegistry.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace
{
	using World::AssetTypeDesc;
	using World::AssetTypeRegistry;

	void Check(bool condition, const char* expression, int line)
	{
		if (!condition)
			throw std::runtime_error(std::string("line ") + std::to_string(line) + ": " + expression);
	}
#define CHECK(expression) Check(static_cast<bool>(expression), #expression, __LINE__)

	AssetTypeDesc MakeDesc(const std::string& id, const std::string& label, int order, bool folder = false)
	{
		AssetTypeDesc desc;
		desc.Id = id;
		desc.Label = label;
		desc.SortOrder = order;
		desc.IsFolder = folder;
		return desc;
	}

	std::vector<std::string> Ids(const std::vector<AssetTypeDesc>& types)
	{
		std::vector<std::string> ids;
		ids.reserve(types.size());
		for (const AssetTypeDesc& desc : types)
			ids.push_back(desc.Id);
		return ids;
	}
}

int main()
{
	try
	{
		AssetTypeRegistry& registry = AssetTypeRegistry::Get();
		CHECK(&registry == &AssetTypeRegistry::Get());

		registry.Clear();
		CHECK(registry.Size() == 0);
		CHECK(registry.Sorted().empty());

		registry.Register(MakeDesc("scene", "Scene", 20));
		registry.Register(MakeDesc("folder", "Folder", 0, true));
		registry.Register(MakeDesc("material", "Material", 10));
		CHECK(registry.Size() == 3);
		CHECK(registry.Find("material") != nullptr);
		CHECK(registry.Find("material")->Label == "Material");
		CHECK(registry.Find("missing") == nullptr);

		CHECK(registry.Find("scene")->Term == "Scene");

		registry.Register(MakeDesc("material", "Material (v2)", 10));
		CHECK(registry.Size() == 3);
		CHECK(registry.Find("material")->Label == "Material (v2)");

		registry.Register(MakeDesc("", "Nameless", 5));
		CHECK(registry.Size() == 3);

		CHECK(registry.Unregister("material"));
		CHECK(!registry.Unregister("material"));
		CHECK(registry.Size() == 2);

		registry.Clear();
		registry.Register(MakeDesc("beta", "Beta", 100));
		registry.Register(MakeDesc("alpha", "Alpha", 100));
		registry.Register(MakeDesc("folder", "Folder", 0, true));
		registry.Register(MakeDesc("scene", "Scene", 20));
		registry.Register(MakeDesc("script", "Script", 20));
		{
			const std::vector<AssetTypeDesc> sorted = registry.Sorted();
			const std::vector<std::string> ids = Ids(sorted);
			const std::vector<std::string> expected { "folder", "scene", "script", "alpha", "beta" };
			CHECK(ids == expected);
			CHECK(Ids(registry.All()) != expected);
		}

		const std::filesystem::path tempDir =
			std::filesystem::temp_directory_path() / "we-asset-type-registry-test";
		std::error_code ignored;
		std::filesystem::remove_all(tempDir, ignored);
		std::filesystem::create_directories(tempDir, ignored);
		CHECK(std::filesystem::is_directory(tempDir));

		{
			AssetTypeDesc probe = MakeDesc("probe", "Probe", 200);
			probe.Extension = ".probe";
			probe.Create = [](const std::filesystem::path& dir, std::string* error)
			{
				std::ofstream out(dir / "probe.probe", std::ios::binary | std::ios::trunc);
				if (!out.is_open())
				{
					if (error) *error = "could not open probe file";
					return false;
				}
				out << "probe";
				return true;
			};
			registry.Register(std::move(probe));
			const AssetTypeDesc* registered = registry.Find("probe");
			CHECK(registered != nullptr);
			CHECK(registered->Extension == ".probe");
			CHECK(registered->Create != nullptr);

			std::string error;
			CHECK(registered->Create(tempDir, &error));
			CHECK(error.empty());
			CHECK(std::filesystem::is_regular_file(tempDir / "probe.probe"));
			CHECK(std::filesystem::file_size(tempDir / "probe.probe") == 5);
		}

		{
			AssetTypeDesc failing = MakeDesc("failing", "Failing", 201);
			failing.Create = [](const std::filesystem::path&, std::string* error)
			{
				if (error) *error = "disk is full";
				return false;
			};
			registry.Register(std::move(failing));
			std::string error;
			CHECK(!registry.Find("failing")->Create(tempDir, &error));
			CHECK(error == "disk is full");
		}

		CHECK(registry.Unregister("probe"));
		CHECK(registry.Find("probe") == nullptr);
		for (const AssetTypeDesc& desc : registry.Sorted())
			CHECK(desc.Id != "probe");

		registry.Clear();
		CHECK(registry.Size() == 0);
		std::filesystem::remove_all(tempDir, ignored);

		std::printf("World.AssetTypeRegistry: all checks passed\n");
		return 0;
	}
	catch (const std::exception& error)
	{
		std::fprintf(stderr, "World.AssetTypeRegistry: FAILED: %s\n", error.what());
		return 1;
	}
}
