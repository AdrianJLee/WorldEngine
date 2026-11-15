//
#include "World/Core/AssetRef.h"
#include "World/Core/ResourceTable.h"
#include "World/Asset/AssetCatalog.h"
#include "World/Renderer/AssetRegistry.h"
#include "World/Core/WorldContext.h"

#include <cstdio>
#include <stdexcept>
#include <string>
#include <vector>

namespace
{
	using World::AssetId;
	using World::AssetRef;
	using World::AssetRegistry;
	using World::PathId;
	using World::Ref;
	using World::ResourceTable;
	using World::StringPool;

	void Check(bool condition, const char* expression, int line)
	{
		if (!condition)
			throw std::runtime_error(std::string("line ") + std::to_string(line) + ": " + expression);
	}
#define CHECK(expression) Check(static_cast<bool>(expression), #expression, __LINE__)

	// ---- ResourceTable ----
	struct ProbeService
	{
		static int Alive;
		int Value = 0;
		ProbeService() { ++Alive; }
		~ProbeService() { --Alive; }
	};
	int ProbeService::Alive = 0;
	struct OtherService
	{
		std::string Name;
	};

	void ResourceTableBasics()
	{
		ResourceTable table;
		CHECK(table.Size() == 0u);
		CHECK(table.TryGet<ProbeService>() == nullptr);
		CHECK(!table.Has<ProbeService>());

		ProbeService& first = table.Emplace<ProbeService>();
		first.Value = 7;
		CHECK(table.Has<ProbeService>());
		CHECK(table.Get<ProbeService>().Value == 7);
		CHECK(table.TryGet<ProbeService>() == &first);

		ProbeService& second = table.Emplace<ProbeService>();
		CHECK(ProbeService::Alive == 1);
		second.Value = 3;
		CHECK(table.Get<ProbeService>().Value == 3);
		CHECK(table.Size() == 1u);

		table.Emplace<OtherService>().Name = "x";
		CHECK(table.Size() == 2u);
		CHECK(table.Has<ProbeService>() && table.Has<OtherService>());
		CHECK(table.Get<OtherService>().Name == "x");

		CHECK(table.TypeNames().size() == 2u);

		CHECK(table.Remove<ProbeService>());
		CHECK(ProbeService::Alive == 0);
		CHECK(!table.Has<ProbeService>());
		CHECK(!table.Remove<ProbeService>());

		table.Clear();
		CHECK(table.Size() == 0u);
	}

	void ResourceTableMissingThrows()
	{
		ResourceTable table;
		bool threw = false;
		try
		{
			(void)table.Get<ProbeService>();
		}
		catch (const std::logic_error&)
		{
			threw = true;
		}
		CHECK(threw);
	}

	// ---- AssetRegistry ----
	void ResolveAccounting()
	{
		AssetRegistry registry;
		CHECK(registry.Frame() == 0u);

		CHECK(registry.ResolveMesh(AssetRef {}) == nullptr);
		CHECK(registry.ResolveTexture(AssetRef {}) == nullptr);
		CHECK(registry.ResidentCount() == 0u);

		const PathId missing = StringPool::Get().InternPath("__assetregistry_probe__/missing.wmodel");
		CHECK(registry.ResolveMesh(AssetRef { missing, AssetId() }) == nullptr);
		CHECK(registry.ResidentCount() == 1u);
		CHECK(registry.Describe().size() == 1u);

		const uint64_t frame = registry.BeginFrame();
		CHECK(frame == 1u);
		CHECK(registry.Frame() == 1u);
	}

	void PinBlocksCollection()
	{
		AssetRegistry registry;
		const PathId path = StringPool::Get().InternPath("__assetregistry_probe__/pinned.wmodel");
		registry.ResolveMesh(AssetRef { path, AssetId() });
		registry.Pin(path);
		CHECK(registry.IsPinned(path));

		for (int i = 0; i < static_cast<int>(AssetRegistry::kResidentIdleFrames) + 8; ++i)
			registry.BeginFrame();
		registry.CollectGarbage();
		CHECK(registry.ResidentCount() == 1u);
		CHECK(registry.Describe()[0].find("pinned") != std::string::npos);

		registry.Unpin(path);
		registry.BeginFrame();
		registry.CollectGarbage();
		CHECK(registry.ResidentCount() == 0u);
	}

	void ExpiredEntriesAreCollected()
	{
		AssetRegistry registry;
		const PathId a = StringPool::Get().InternPath("__assetregistry_probe__/a.wmodel");
		const PathId b = StringPool::Get().InternPath("__assetregistry_probe__/b.wmodel");
		registry.ResolveMesh(AssetRef { a, AssetId() });
		registry.BeginFrame();
		registry.ResolveMesh(AssetRef { b, AssetId() });
		CHECK(registry.ResidentCount() == 2u);

		for (uint64_t i = 0; i < AssetRegistry::kResidentIdleFrames; ++i)
			registry.BeginFrame();
		registry.ResolveMesh(AssetRef { b, AssetId() });
		registry.BeginFrame();
		registry.CollectGarbage();
		CHECK(registry.ResidentCount() == 1u);
		CHECK(registry.Describe()[0].find("b.wmodel") != std::string::npos);
	}

	void InvalidateDropsEntry()
	{
		AssetRegistry registry;
		const PathId path = StringPool::Get().InternPath("__assetregistry_probe__/inv.wmodel");
		registry.ResolveMesh(AssetRef { path, AssetId() });
		CHECK(registry.ResidentCount() == 1u);
		registry.Invalidate(path);
		CHECK(registry.ResidentCount() == 0u);
	}

	void WorldResourceOwnership()
	{
		World::WorldContext context;
		CHECK(!context.Resources().Has<AssetRegistry>());
		AssetRegistry& registry = context.Resources().Emplace<AssetRegistry>();
		CHECK(context.Resources().Has<AssetRegistry>());
		CHECK(context.Resources().TryGet<AssetRegistry>() == &registry);
		CHECK(context.Resources().Size() == 1u);
	}
}

int main()
{
	try
	{
		ResourceTableBasics();
		ResourceTableMissingThrows();
		ResolveAccounting();
		PinBlocksCollection();
		ExpiredEntriesAreCollected();
		InvalidateDropsEntry();
		WorldResourceOwnership();
		std::printf("World.AssetRegistry: all checks passed\n");
		return 0;
	}
	catch (const std::exception& error)
	{
		std::fprintf(stderr, "World.AssetRegistry: FAILED: %s\n", error.what());
		return 1;
	}
}