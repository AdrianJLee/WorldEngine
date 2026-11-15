//
#include "World/Asset/AsyncLoader.h"
#include "World/Asset/ScenePrefetch.h"
#include "World/Asset/WModelIO.h"
#include "World/Core/WorldContext.h"
#include "World/Renderer/Mesh.h"
#include "World/Scene/Components.h"
#include "World/Scene/Scene.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>

namespace
{
	using World::AssetId;
	using World::AssetRef;
	using World::AsyncLoader;
	using World::PathId;
	using World::Ref;
	using World::StringPool;

	void Check(bool condition, const char* expression, int line)
	{
		if (!condition)
			throw std::runtime_error(std::string("line ") + std::to_string(line) + ": " + expression);
	}
#define CHECK(expression) Check(static_cast<bool>(expression), #expression, __LINE__)

	World::Asset::WModelData MakeTinyModel()
	{
		World::Asset::WModelData model;
		model.Meta.Valid = true;
		model.Meta.ImporterVersion = 1;
		model.Meta.Identity = AssetId { 0x7117ull };
		model.Vertices = {
			{ { 0, 0, 0 }, { 0, 1, 0 }, { 0, 0 } },
			{ { 1, 0, 0 }, { 0, 1, 0 }, { 1, 0 } },
			{ { 0, 1, 0 }, { 0, 1, 0 }, { 0, 1 } },
		};
		model.Indices = { 0, 1, 2 };
		model.Bounds.Min = { 0, 0, 0 };
		model.Bounds.Max = { 1, 1, 0 };
		World::Asset::WModelSubmesh submesh;
		submesh.IndexOffset = 0;
		submesh.IndexCount = 3;
		model.Submeshes.push_back(submesh);
		World::Asset::WModelMeshRange range;
		range.FirstSubmesh = 0;
		range.SubmeshCount = 1;
		model.Meshes.push_back(range);
		return model;
	}

	void WriteModel(const std::filesystem::path& path)
	{
		std::filesystem::create_directories(path.parent_path());
		std::string error;
		CHECK(World::Asset::WModelIO::WriteFile(path.string(), MakeTinyModel(), &error));
		CHECK(error.empty());
	}

	bool SameMeshBytes(const World::Mesh& a, const World::Mesh& b)
	{
		const World::MeshDesc& da = a.GetDesc();
		const World::MeshDesc& db = b.GetDesc();
		if (da.VertexLayoutId != db.VertexLayoutId) return false;
		if (da.VertexData != db.VertexData) return false;
		if (da.Indices != db.Indices) return false;
		const World::MeshBounds& ba = a.GetBounds();
		const World::MeshBounds& bb = b.GetBounds();
		if (ba.Min != bb.Min || ba.Max != bb.Max) return false;
		if (a.GetSubmeshes().size() != b.GetSubmeshes().size()) return false;
		for (std::size_t i = 0; i < a.GetSubmeshes().size(); ++i)
		{
			const World::MeshSubmesh& sa = a.GetSubmeshes()[i];
			const World::MeshSubmesh& sb = b.GetSubmeshes()[i];
			if (sa.IndexOffset != sb.IndexOffset || sa.IndexCount != sb.IndexCount
				|| sa.MaterialSlot != sb.MaterialSlot)
				return false;
		}
		return a.GetMaterialSlots() == b.GetMaterialSlots();
	}

	void AsyncMatchesSync(const std::filesystem::path& root)
	{
		const std::filesystem::path file = root / "models" / "tiny.wmodel";
		WriteModel(file);
		const std::string logical = file.string();

		World::Mesh::ClearWModelCache();
		std::string syncError;
		Ref<World::Mesh> syncMesh = World::Mesh::LoadWModel(logical, &syncError);
		CHECK(syncMesh != nullptr);
		CHECK(syncError.empty());
		World::Mesh::ClearWModelCache();

		AsyncLoader loader;
		const PathId path = StringPool::Get().InternPath(logical);
		const AsyncLoader::Status first = loader.RequestMesh(path);
		CHECK(first.State == AsyncLoader::Phase::Pending || first.State == AsyncLoader::Phase::Ready);

		const AsyncLoader::Status second = loader.RequestMesh(path);
		CHECK(second.State == first.State);

		const std::size_t committed = loader.PumpCompletions();
		CHECK(committed <= 1u);

		CHECK(loader.PendingCount() == 0u);
		CHECK(loader.ReadyCount() == 0u);

		std::string asyncError;
		Ref<World::Mesh> fromCache = World::Mesh::LoadWModel(path, &asyncError);
		CHECK(fromCache != nullptr);
		CHECK(fromCache == syncMesh || SameMeshBytes(*fromCache, *syncMesh));
		World::Mesh::ClearWModelCache();
	}

	void BrokenFileFailsOnce(const std::filesystem::path& root)
	{
		const std::filesystem::path file = root / "models" / "broken.wmodel";
		std::filesystem::create_directories(file.parent_path());
		{
			std::ofstream out(file, std::ios::binary | std::ios::trunc);
			out << "not a wmodel";
		}
		const PathId path = StringPool::Get().InternPath(file.string());

		AsyncLoader loader;
		loader.RequestMesh(path);
		loader.PumpCompletions();
		const AsyncLoader::Status status = loader.Query(path);
		CHECK(status.State == AsyncLoader::Phase::Failed);
		CHECK(!status.Error.empty());
		CHECK(loader.FailedCount() == 1u);
		CHECK(loader.RequestMesh(path).State == AsyncLoader::Phase::Failed);

		CHECK(loader.RequestMesh(PathId()).State == AsyncLoader::Phase::Failed);
	}

	void CancelDropsInFlight(const std::filesystem::path& root)
	{
		const std::filesystem::path file = root / "models" / "cancel.wmodel";
		WriteModel(file);
		const PathId path = StringPool::Get().InternPath(file.string());

		World::Mesh::ClearWModelCache();
		AsyncLoader loader;
		loader.RequestMesh(path);
		loader.Cancel(path);
		CHECK(loader.Query(path).State == AsyncLoader::Phase::None);
		loader.PumpCompletions();
		CHECK(loader.PendingCount() == 0u);
		CHECK(!World::Mesh::EvictWModel(path));
		CHECK(World::Mesh::LoadWModel(path, nullptr) != nullptr);
		World::Mesh::ClearWModelCache();
	}

	void ScenePrefetchCounts(const std::filesystem::path& root)
	{
		const std::filesystem::path file = root / "models" / "scene_probe.wmodel";
		WriteModel(file);

		World::WorldContext context;
		Ref<World::Scene> scene = World::CreateRef<World::Scene>(context);
		const entt::entity a = scene->GetRegistry().create();
		World::MeshRendererComponent renderer;
		renderer.Mesh.Path = StringPool::Get().InternPath(file.string());
		scene->GetRegistry().emplace<World::MeshRendererComponent>(a, renderer);
		const entt::entity b = scene->GetRegistry().create();
		scene->GetRegistry().emplace<World::MeshRendererComponent>(b, renderer);
		const entt::entity c = scene->GetRegistry().create();
		scene->GetRegistry().emplace<World::MeshRendererComponent>(c, World::MeshRendererComponent {});

		const World::ScenePrefetchResult result = World::PrefetchSceneAssets(context, *scene);
		CHECK(result.Requested == 1u);
		CHECK(result.AlreadyKnown == 1u);
		CHECK(context.Resources().Has<AsyncLoader>());
		World::Mesh::ClearWModelCache();
	}
}

int main()
{
	const std::filesystem::path root = std::filesystem::temp_directory_path() / "we_async_loader_probe";
	std::error_code ignored;
	std::filesystem::remove_all(root, ignored);
	try
	{
		AsyncMatchesSync(root / "sync");
		BrokenFileFailsOnce(root / "broken");
		CancelDropsInFlight(root / "cancel");
		ScenePrefetchCounts(root / "prefetch");
		std::filesystem::remove_all(root, ignored);
		std::printf("World.AsyncLoader: all checks passed\n");
		return 0;
	}
	catch (const std::exception& error)
	{
		std::filesystem::remove_all(root, ignored);
		std::fprintf(stderr, "World.AsyncLoader: FAILED: %s\n", error.what());
		return 1;
	}
}
