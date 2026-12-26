#include "World/Level/Core/ChunkTypes.h"
#include "World/Level/Core/ChunkHeader.h"
#include "World/Level/Core/DeltaState.h"
#include "World/Level/Core/WorldSpace.h"
#include "World/Level/Authoring/EntityDescriptor.h"
#include "World/Level/Authoring/LevelCatalog.h"
#include "World/Level/Authoring/LevelPackage.h"
#include "World/Level/Cooking/LevelCooker.h"
#include "World/Level/Runtime/StreamableChunk.h"
#include "World/Level/Core/ChunkIndex.h"
#include "World/Level/Runtime/ChunkStreamingCoordinator.h"
#include "World/Level/Runtime/LevelStreamingRuntime.h"
#include "World/Level/Runtime/StreamingSettings.h"
#include "World/Level/Runtime/DataLayerManager.h"
#include "World/Level/Streaming/SpatialGridDriver.h"
#include "World/Level/Streaming/SectorPortalDriver.h"
#include "World/Level/AI/NavMeshTileTypes.h"
#include "World/Level/AI/NavMeshChunkStitcher.h"
#include "World/Level/AI/AiVirtualizationTypes.h"
#include "World/Level/AI/AiVirtualizationManager.h"
#include "World/Level/AI/AiPerceptionGate.h"
#include "World/Level/Script/LevelScriptTypes.h"
#include "World/Core/StringPool.h"
#include "World/Asset/ProjectManifest.h"
#include "World/Core/Thread/JobSystem.h"
#include "World/Core/WorldContext.h"
#include "World/Core/EngineHostMode.h"
#include "World/Gameplay/Runtime/GameHost.h"
#include "World/Network/NetSession.h"
#include "World/Physics/PhysicsSettings.h"
#include "World/Scene/Hierarchy.h"
#include "World/Scene/SceneSerializer.h"
#include "World/Scene/Scene.h"
#include "World/Scene/Components.h"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <limits>
#include <stdexcept>
#include <string>
#include <thread>
#ifdef _WIN32
#include <Windows.h>
#endif

namespace
{
	void Check(bool condition, const char* expression, int line)
	{
		if (!condition)
		{
			throw std::runtime_error(std::string("line ") + std::to_string(line) + ": " + expression);
		}
	}
#define CHECK(expression) Check(static_cast<bool>(expression), #expression, __LINE__)

	using namespace World;
	using namespace World::Level;
	using namespace std::chrono_literals;
	using Clock = std::chrono::steady_clock;

#ifdef _WIN32
	Gameplay::GameAppDesc StreamingProject()
	{
		EngineEnvironment::SetHostMode(EngineHostMode::Headless);
		CHECK(PhysicsSettings::LoadFromProject("templates/project-example"));
		return { "com.test.streaming", "templates/project-example/assets" };
	}

	// Each real session owns one process. Keep clients alive until the server
	// removes their seat. No test-only hooks into the roster or replication.
	int StreamingClient(uint16_t port)
	{
		Gameplay::GameHost host;
		host.Init(StreamingProject());
		auto& net = Network::NetSession::Get();
		const auto joined = net.Join("127.0.0.1", port);
		const auto deadline = Clock::now() + 45s;
		bool ready = false;
		while (net.GetRole() == Network::Role::Client && Clock::now() < deadline)
		{
			net.Pump();
			if (!ready && net.Operation(joined) == Network::OperationState::Succeeded)
				ready = net.SetReady(true);
			std::this_thread::sleep_for(2ms);
		}
		const bool disconnected = net.GetRole() == Network::Role::Offline;
		host.Shutdown();
		return ready && disconnected ? 0 : 1;
	}

	struct StreamingPeer
	{
		HANDLE Process = nullptr;
		explicit StreamingPeer(uint16_t port)
		{
			std::wstring exe(32768, L'\0');
			const auto size = GetModuleFileNameW(nullptr, exe.data(), static_cast<DWORD>(exe.size()));
			CHECK(size && size < exe.size());
			exe.resize(size);
			auto cmd = L"\"" + exe + L"\" --stream-client " + std::to_wstring(port);
			STARTUPINFOW info{};
			info.cb = sizeof(info);
			PROCESS_INFORMATION child{};
			CHECK(CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
				nullptr, nullptr, &info, &child));
			CloseHandle(child.hThread);
			Process = child.hProcess;
		}
		StreamingPeer(const StreamingPeer&) = delete;
		StreamingPeer& operator=(const StreamingPeer&) = delete;
		~StreamingPeer()
		{
			if (WaitForSingleObject(Process, 0) == WAIT_TIMEOUT)
			{
				TerminateProcess(Process, 1);
				WaitForSingleObject(Process, 5000);
			}
			CloseHandle(Process);
		}
		void Await(bool joining, uint32_t player)
		{
			auto& net = Network::NetSession::Get();
			const auto deadline = Clock::now() + 15s;
			while (Clock::now() < deadline)
			{
				net.Pump();
				if (joining && net.Ready(player))
					return;
				if (WaitForSingleObject(Process, 2) == WAIT_OBJECT_0)
				{
					DWORD code = 0;
					CHECK(!joining && GetExitCodeProcess(Process, &code) && code == 0);
					return;
				}
			}
			throw std::runtime_error("streaming peer timed out");
		}
	};
#endif

	void CheckPlayerStreaming(const std::filesystem::path& dir)
	{
		constexpr uint64_t beaconId = 990000000000000006ULL, platformId = 990000000000000003ULL;
		constexpr uint64_t blueId = 996000000000000006ULL, coralId = 996000000000000007ULL;
		LevelPackage source, players;
		CHECK(source.Load("templates/project-example/assets/scenes/LargeWorldShowcase.wlevel"));
		CHECK(players.Load("templates/project-example/assets/scenes/NetworkCoop.wlevel"));
		const auto* platform = source.FindEntity(platformId);
		const auto* beacon = source.FindEntity(beaconId);
		const auto* blue = players.FindEntity(blueId);
		const auto* coral = players.FindEntity(coralId);
		CHECK(platform && beacon && blue && coral);

		// Keep the two player roots resident. Cook the authored origin platform
		// and distant beacon at the project's actual grid scale.
		LevelPackage props;
		props.AddEntity(*platform);
		props.AddEntity(*beacon);
		const auto cooked = LevelCooker::CookPackage(props, dir / "cooked", { source.GetGridCellSize(), 0 });
		CHECK(cooked.Success && cooked.ChunksCooked == 2 && cooked.TotalEntitiesCooked == 2);
		const glm::vec3 a = platform->Position, b = beacon->Position;
		const float separation = glm::distance(a, b);
		const Asset::StreamingSettings defaults;
		const float inner = defaults.ViewDistance, outer = defaults.UnloadDistance;
		CHECK(separation > 2.0f * outer && inner < outer);
		const auto step = Timestep(1.0f / 60.0f);
		WorldContext context;
		{
			Scene scene(context);
			LevelStreamingRuntime runtime;
			CHECK(runtime.Initialize(context, source.GetId(), dir));
			runtime.SetViewDistances(inner, outer);
			runtime.SetAsyncIO(false);
			runtime.SetTimeBudgetMs(0.0f); // Only one activation per update.
			runtime.SetScene(&scene);
			glm::vec3 observers[] = { a, a, b };
			CHECK(runtime.UpdateObservers(step, observers, 3));
			CHECK(runtime.ActiveChunks() == 1);
			CHECK(runtime.UpdateObservers(step, observers, 3));
			CHECK(runtime.ActiveChunks() == 2 && runtime.ActiveEntityCount() == 2);
			CHECK(scene.GetEntityByUUID(platformId) && scene.GetEntityByUUID(beaconId));
			CHECK(!runtime.UpdateObservers(step, observers, SpatialGridDriver::MaxObservers + 1));
			CHECK(!runtime.UpdateObservers(step, nullptr, 1));
			CHECK(runtime.ActiveChunks() == 2);
			observers[0] = b;
			observers[1] = glm::mix(a, b, (inner + outer) / (2.0f * separation));
			CHECK(runtime.UpdateObservers(step, observers, 2));
			CHECK(runtime.ActiveChunks() == 2); // Only the second observer holds the platform's outer ring.
			CHECK(runtime.UpdateObservers(step, observers, 1));
			CHECK(!scene.GetEntityByUUID(platformId) && scene.GetEntityByUUID(beaconId));
			CHECK(runtime.UpdateObservers(step, observers, 2));
			CHECK(runtime.ActiveChunks() == 1); // The outer ring cannot reload it.
			observers[1] = a;
			CHECK(runtime.UpdateObservers(step, observers, 2));
			CHECK(runtime.ActiveChunks() == 2);
			observers[0].x = std::numeric_limits<float>::quiet_NaN();
			CHECK(runtime.UpdateObservers(step, observers, 2));
			CHECK(scene.GetEntityByUUID(platformId) && !scene.GetEntityByUUID(beaconId));
			CHECK(runtime.UpdateObservers(step, nullptr, 0));
			CHECK(runtime.ActiveChunks() == 0 && scene.GetRegistry().view<UUIDComponent>().size() == 0);
		}

#ifdef _WIN32
		const auto project = StreamingProject();
		const auto previous = StreamingSettings::Get();
		auto settings = previous;
		settings.ViewDistance = inner;
		settings.UnloadDistance = outer;
		settings.AsyncIO = false;
		StreamingSettings::Set(settings);
		Gameplay::GameHost host;
		host.Init(project, context);
		auto& net = Network::NetSession::Get();
		CHECK(net.Operation(net.Host(0, 2, "127.0.0.1", true)) == Network::OperationState::Succeeded);
		CHECK(host.StartLevelStreaming(source.GetId(), dir));
		const auto scene = host.GetScene();
		CHECK(SceneSerializer::AppendEntityDocuments(*scene, { blue->DocumentYaml, coral->DocumentYaml }) == 2);
		SceneSerializer::FinalizeEntityImport(*scene);
		auto first = scene->GetEntityByUUID(blueId);
		auto second = scene->GetEntityByUUID(coralId);
		CHECK(first && second);
		const auto one = first.GetComponent<NetworkIdentityComponent>().Owner;
		const auto two = second.GetComponent<NetworkIdentityComponent>().Owner;
		CHECK(one && two && one != two);
		CHECK(glm::distance(first.GetComponent<TransformComponent>().Location, a) < inner);
		auto parent = Entity::CreateEntity(scene.get(), "Moving platform");
		parent.AddComponent<TransformComponent>(b - coral->Position);
		CHECK(Hierarchy::SetParent(scene->GetRegistry(), second, parent));
		host.StartRuntime();
		const auto tick = [&] { host.Tick(step, false); };
		tick();
		CHECK(net.PlayerCount() == 0 && host.GetLevelStreaming()->ActiveChunks() == 0);
		StreamingPeer blueClient(net.Port());
		blueClient.Await(true, one);
		tick();
		CHECK(scene->GetEntityByUUID(platformId) && !scene->GetEntityByUUID(beaconId));
		StreamingPeer coralClient(net.Port());
		coralClient.Await(true, two);
		tick();
		CHECK(net.PlayerCount() == 2 && host.GetLevelStreaming()->ActiveChunks() == 2);
		CHECK(scene->GetEntityByUUID(platformId) && scene->GetEntityByUUID(beaconId));
		second.GetComponent<NetworkIdentityComponent>().Dormant = true;
		tick();
		CHECK(!scene->GetEntityByUUID(beaconId) && scene->GetEntityByUUID(platformId));
		second.GetComponent<NetworkIdentityComponent>().Dormant = false;
		tick();
		CHECK(scene->GetEntityByUUID(beaconId));
		parent.GetComponent<TransformComponent>().SetLocation(a - coral->Position);
		tick();
		CHECK(host.GetLevelStreaming()->ActiveEntityCount() == 1 && scene->GetEntityByUUID(platformId));
		parent.GetComponent<TransformComponent>().SetLocation(b - coral->Position);
		tick();
		CHECK(host.GetLevelStreaming()->ActiveEntityCount() == 2);
		CHECK(net.Kick(one));
		blueClient.Await(false, one);
		tick();
		CHECK(!scene->GetEntityByUUID(platformId) && scene->GetEntityByUUID(beaconId));
		second.GetComponent<NetworkIdentityComponent>().Enabled = false;
		tick();
		CHECK(host.GetLevelStreaming()->ActiveChunks() == 0);
		// Leave before a deferred activation can commit. Resuming must not spawn it.
		Gameplay::GameApp::Get().SetPaused(true);
		second.GetComponent<NetworkIdentityComponent>().Enabled = true;
		tick();
		CHECK(!scene->GetEntityByUUID(beaconId));
		const uint32_t mask = scene->GetActiveDataLayers();
		scene->SetActiveDataLayers(0u);
		Gameplay::GameApp::Get().SetPaused(false);
		tick();
		CHECK(!scene->GetEntityByUUID(beaconId));
		scene->SetActiveDataLayers(mask);
		tick();
		CHECK(scene->GetEntityByUUID(beaconId));
		host.SetScene(CreateRef<Scene>(context), false);
		CHECK(!host.IsLevelStreaming() && !scene->GetEntityByUUID(beaconId));
		tick();
		CHECK(!host.GetScene()->GetEntityByUUID(beaconId));
		CHECK(net.Kick(two));
		coralClient.Await(false, two);
		host.Shutdown();
		StreamingSettings::Set(previous);
#endif
	}
}

int main(int argc, char** argv)
{
	try
	{
		using namespace World;
		using namespace World::Level;
		using namespace World::Level::AI;

#ifdef _WIN32
		if (argc == 3 && std::string(argv[1]) == "--stream-client")
			return StreamingClient(static_cast<uint16_t>(std::stoul(argv[2])));
#endif
		// 1.ChunkHeader layout & constraints (M0)
		{
			ChunkHeader header;
			header.ChunkID = 0x123456789ABCDEF0ULL;
			header.SubspaceID = 42;
			header.BoundsMin = { -50.0f, -10.0f, -50.0f };
			header.BoundsMax = { 50.0f, 100.0f, 50.0f };
			header.StaticEntityCount = 100;
			header.DynamicSpawnerCount = 5;

			CHECK(sizeof(ChunkHeader) == 128);
			CHECK(alignof(ChunkHeader) == 16);
			CHECK(header.Magic == ChunkMagic);
			CHECK(header.Version == ChunkVersion);
			CHECK(ChunkVersion == 2);
			CHECK(header.ChunkID == 0x123456789ABCDEF0ULL);
			CHECK(header.SubspaceID == 42);

			CHECK(sizeof(StaticEntityRecord) == 80);
			CHECK(alignof(StaticEntityRecord) == 16);
		}

		// 2.DeltaStateRegistry (M0)
		{
			DeltaStateRegistry registry;
			CHECK(registry.DestroyedCount() == 0);
			CHECK(registry.PropertyCount() == 0);

			registry.MarkDestroyed(1001);
			registry.MarkDestroyed(1002);
			CHECK(registry.IsDestroyed(1001));
			CHECK(registry.IsDestroyed(1002));
			CHECK(!registry.IsDestroyed(1003));
			CHECK(registry.DestroyedCount() == 2);

			registry.SetProperty(1003, "Health", "50.5");
			registry.SetProperty(1003, "State", "Stunned");
			CHECK(registry.HasProperty(1003, "Health"));
			CHECK(registry.GetProperty(1003, "Health") == "50.5");
			CHECK(registry.GetProperty(1003, "State") == "Stunned");
			CHECK(registry.GetProperty(1003, "Missing", "Default") == "Default");

			registry.Clear();
			CHECK(registry.DestroyedCount() == 0);
			CHECK(registry.PropertyCount() == 0);
			CHECK(!registry.IsDestroyed(1001));
		}

		const std::filesystem::path tempDir = std::filesystem::temp_directory_path() / "worldengine-level2-m4-tests";
		{
			WorldContext context;
			Scene scene(context);

			Entity always = Entity::CreateEntity(&scene, "Floor", UUID(4001));
			always.AddComponent<TransformComponent>(glm::vec3(0.0f));
			always.AddComponent<LevelEntityComponent>(1u);        // Base_World

			Entity dayOnly = Entity::CreateEntity(&scene, "DayStatue", UUID(4002));
			dayOnly.AddComponent<TransformComponent>(glm::vec3(0.0f));
			dayOnly.AddComponent<LevelEntityComponent>(2u);       // Day

			Entity nightOnly = Entity::CreateEntity(&scene, "NightLantern", UUID(4003));
			nightOnly.AddComponent<TransformComponent>(glm::vec3(0.0f));
			nightOnly.AddComponent<LevelEntityComponent>(4u);     // Night

			Entity untagged = Entity::CreateEntity(&scene, "Untagged", UUID(4004));
			untagged.AddComponent<TransformComponent>(glm::vec3(0.0f));

			const entt::entity alwaysHandle = static_cast<entt::entity>(always);
			const entt::entity dayHandle = static_cast<entt::entity>(dayOnly);
			const entt::entity nightHandle = static_cast<entt::entity>(nightOnly);
			const entt::entity untaggedHandle = static_cast<entt::entity>(untagged);

			CHECK(scene.IsEntityInActiveDataLayers(alwaysHandle));
			CHECK(scene.IsEntityInActiveDataLayers(dayHandle));
			CHECK(scene.IsEntityInActiveDataLayers(nightHandle));
			CHECK(scene.IsEntityInActiveDataLayers(untaggedHandle));

			scene.SetActiveDataLayers(1u | 2u);
			CHECK(scene.IsEntityInActiveDataLayers(alwaysHandle));
			CHECK(scene.IsEntityInActiveDataLayers(dayHandle));
			CHECK(!scene.IsEntityInActiveDataLayers(nightHandle));
			CHECK(scene.IsEntityInActiveDataLayers(untaggedHandle));

			scene.SetActiveDataLayers(1u | 4u);
			CHECK(scene.IsEntityInActiveDataLayers(alwaysHandle));
			CHECK(!scene.IsEntityInActiveDataLayers(dayHandle));
			CHECK(scene.IsEntityInActiveDataLayers(nightHandle));

			scene.SetActiveDataLayers(0u);
			CHECK(!scene.IsEntityInActiveDataLayers(alwaysHandle));
			CHECK(!scene.IsEntityInActiveDataLayers(dayHandle));
			CHECK(!scene.IsEntityInActiveDataLayers(nightHandle));
			CHECK(scene.IsEntityInActiveDataLayers(untaggedHandle));
		}

		std::filesystem::remove_all(tempDir);
		std::filesystem::create_directories(tempDir);

		std::string doc;
		std::string docError;
		{
			WorldContext context;
			Scene source(context);

			Entity cube = Entity::CreateEntity(&source, "Mesh:Cube Orange", UUID(987654321ULL));
			cube.AddComponent<TransformComponent>(glm::vec3 { 10.5f, 0.5f, -25.25f },
				glm::vec3 { 0.0f, 45.0f, 0.0f }, glm::vec3 { 1.5f, 1.5f, 1.5f });
			MeshRendererComponent renderer;
			renderer.Primitive = MeshRendererComponent::PrimitiveShape::Cube;
			renderer.Color = glm::vec4 { 1.0f, 0.55f, 0.12f, 1.0f };
			cube.AddComponent<MeshRendererComponent>(renderer);
			cube.AddComponent<LevelEntityComponent>(0x3u);

			CHECK(SceneSerializer::SerializeEntityDocumentToYaml(cube, &doc, &docError));
			CHECK(docError.empty());
			CHECK(doc.find("World::MeshRendererComponent") != std::string::npos);
			CHECK(doc.find("World::TransformComponent") != std::string::npos);
			CHECK(doc.find("World::LevelEntityComponent") != std::string::npos);

			EntityDescriptor descriptor;
			descriptor.DocumentYaml = doc;
			descriptor.ChunkID = 101;
			descriptor.DataLayerMask = 0x3;
			descriptor.RefreshDerivedFromDocument();

			CHECK(descriptor.EntityUUID == 987654321ULL);
			CHECK(descriptor.Name == "Mesh:Cube Orange");
			CHECK(descriptor.Position.x == 10.5f);
			CHECK(descriptor.Position.z == -25.25f);
			CHECK(descriptor.Scale.x == 1.5f);

			const std::filesystem::path entityFile = tempDir / "cube.entity";
			std::string error;
			CHECK(descriptor.Save(entityFile, &error));
			CHECK(error.empty());
			CHECK(std::filesystem::exists(entityFile));

			EntityDescriptor loaded;
			CHECK(loaded.Load(entityFile, &error));
			CHECK(error.empty());
			CHECK(loaded.EntityUUID == 987654321ULL);
			CHECK(loaded.ChunkID == 101);
			CHECK(loaded.DataLayerMask == 0x3);
			CHECK(loaded.Name == "Mesh:Cube Orange");
			CHECK(loaded.Position.x == 10.5f);
			CHECK(loaded.Scale.x == 1.5f);

			Scene target(context);
			CHECK(SceneSerializer::AppendEntityYaml(target, loaded.DocumentYaml, &error) == 1);
			SceneSerializer::FinalizeEntityImport(target);

			auto& registry = target.GetRegistry();
			auto view = registry.view<UUIDComponent, TagComponent, TransformComponent, MeshRendererComponent>();
			size_t restored = 0;
			for (const entt::entity handle : view)
			{
				++restored;
				CHECK(registry.get<UUIDComponent>(handle).ID == UUID(987654321ULL));
				CHECK(StringPool::Get().NameOf(registry.get<TagComponent>(handle).Tag) == "Mesh:Cube Orange");
				CHECK(registry.get<TransformComponent>(handle).Location.x == 10.5f);
				CHECK(registry.get<MeshRendererComponent>(handle).Primitive
					== MeshRendererComponent::PrimitiveShape::Cube);
			}
			CHECK(restored == 1);
		}

		const std::filesystem::path cookedDir = tempDir / "CookedChunks";
		{
			WorldContext context;
			Scene source(context);

			MeshRendererComponent mesh;
			mesh.Primitive = MeshRendererComponent::PrimitiveShape::Cube;

			Entity tower = Entity::CreateEntity(&source, "GuardTower", UUID(2001));
			tower.AddComponent<TransformComponent>(glm::vec3 { 10.0f, 0.0f, 10.0f });
			tower.AddComponent<MeshRendererComponent>(mesh);

			Entity crate = Entity::CreateEntity(&source, "SupplyCrate", UUID(2002));
			crate.AddComponent<TransformComponent>(glm::vec3 { 12.0f, 0.0f, 15.0f });
			crate.AddComponent<MeshRendererComponent>(mesh);

			Entity tree = Entity::CreateEntity(&source, "DistantTree", UUID(2003));
			tree.AddComponent<TransformComponent>(glm::vec3 { 500.0f, 0.0f, 500.0f });

			LevelPackage package;
			package.CaptureFromScene(source, "Barrens", 64);
			CHECK(package.GetEntityCount() == 3);

			for (size_t i = 0; i < package.GetEntityCount(); ++i)
			{
				EntityDescriptor& d = package.GetMutableEntity(i);
				d.ChunkID = (d.EntityUUID == 2003ULL) ? 888ULL : 999ULL;
			}

			CookSettings settings;
			settings.GridCellSize = 64;
			settings.SubspaceID = 0;

			CookResult result = LevelCooker::CookPackage(package, cookedDir, settings);
			CHECK(result.Success);
			CHECK(result.ChunksCooked == 2);
			CHECK(result.TotalEntitiesCooked == 3);
			CHECK(std::filesystem::exists(cookedDir / "999.wchunk"));
			CHECK(std::filesystem::exists(cookedDir / "888.wchunk"));
		}

		{
			WorldContext context;
			Scene scene(context);

			StreamableChunk chunk;
			std::string loadErr;
			CHECK(chunk.LoadFromFile(cookedDir / "999.wchunk", &loadErr));
			CHECK(loadErr.empty());
			CHECK(chunk.GetChunkID() == 999);
			CHECK(chunk.GetState() == ChunkState::MemoryReady);
			CHECK(chunk.GetRecordCount() == 2);
			CHECK(chunk.HasComponentPayload());
			CHECK(chunk.GetDocumentCount() == 2);

			DeltaStateRegistry deltaState;
			deltaState.MarkDestroyed(2002);

			chunk.OnActivateWithDelta(scene, &deltaState);
			CHECK(chunk.GetState() == ChunkState::Active);
			CHECK(chunk.GetSpawnedCount() == 1);

			{
				entt::registry& registry = scene.GetRegistry();
				CHECK(registry.view<UUIDComponent>().size() == 1);

				auto view = registry.view<UUIDComponent, MeshRendererComponent>();
				size_t meshes = 0;
				for (const entt::entity handle : view)
				{
					++meshes;
					CHECK(registry.get<UUIDComponent>(handle).ID == UUID(2001));
					CHECK(registry.get<MeshRendererComponent>(handle).Primitive
						== MeshRendererComponent::PrimitiveShape::Cube);
				}
				CHECK(meshes == 1);
			}

			chunk.OnDeactivate(scene);
			CHECK(chunk.GetState() == ChunkState::MemoryReady);
			CHECK(chunk.GetSpawnedCount() == 0);
			CHECK(scene.GetRegistry().view<UUIDComponent>().size() == 0);
		}

		// 6.SpatialGridDriver & Hysteresis Buffer Streaming (M2)
		{
			SpatialGridDriver driver(100.0f, 150.0f);
			driver.AddChunk(10, ChunkBounds{ { 0.0f, 0.0f, 0.0f }, { 50.0f, 10.0f, 50.0f } });
			driver.AddChunk(20, ChunkBounds{ { 300.0f, 0.0f, 300.0f }, { 350.0f, 10.0f, 350.0f } });
			CHECK(driver.GetTrackedChunkCount() == 2);

			std::vector<uint64_t> toLoad;
			std::vector<uint64_t> toUnload;

			driver.EvaluateStreaming({ 25.0f, 0.0f, 25.0f }, glm::mat4(1.0f), toLoad, toUnload);
			CHECK(toLoad.size() == 1 && toLoad[0] == 10);
			CHECK(toUnload.empty());

			toLoad.clear();
			toUnload.clear();
			driver.EvaluateStreaming({ 120.0f, 0.0f, 25.0f }, glm::mat4(1.0f), toLoad, toUnload);
			CHECK(toLoad.empty());
			CHECK(toUnload.empty());

			toLoad.clear();
			toUnload.clear();
			driver.EvaluateStreaming({ 180.0f, 0.0f, 25.0f }, glm::mat4(1.0f), toLoad, toUnload);
			CHECK(toLoad.empty());
			CHECK(toUnload.empty());

			toLoad.clear();
			toUnload.clear();
			driver.EvaluateStreaming({ 250.0f, 0.0f, 25.0f }, glm::mat4(1.0f), toLoad, toUnload);
			CHECK(toLoad.empty());
			CHECK(toUnload.size() == 1 && toUnload[0] == 10);
		}

		// 7.WorldSpace & Origin Rebasing (M2)
		{
			WorldContext context;
			Scene scene(context);

			Entity e = Entity::CreateEntity(&scene, "Rock");
			auto& tc = e.AddComponent<TransformComponent>(glm::vec3(1050.0f, 10.0f, 1050.0f));

			WorldSpace space(1000.0f);
			CHECK(space.NeedsRebase({ 1050.0f, 0.0f, 1050.0f }));
			CHECK(!space.NeedsRebase({ 500.0f, 0.0f, 500.0f }));

			glm::dvec3 worldPosBefore = space.ToWorldCoordinates(tc.Location);

			space.Rebase(scene, { 1000.0f, 0.0f, 1000.0f });

			CHECK(space.GetOriginOffset().x == 1000.0);
			CHECK(space.GetOriginOffset().z == 1000.0);
			CHECK(tc.Location.x == 50.0f);
			CHECK(tc.Location.y == 10.0f);
			CHECK(tc.Location.z == 50.0f);

			glm::dvec3 worldPosAfter = space.ToWorldCoordinates(tc.Location);
			CHECK(worldPosBefore.x == worldPosAfter.x);
			CHECK(worldPosBefore.y == worldPosAfter.y);
			CHECK(worldPosBefore.z == worldPosAfter.z);
		}

		// 8.NavMeshChunkStitcher (M2)
		{
			NavMeshChunkStitcher stitcher;
			CHECK(stitcher.GetActiveTileCount() == 0);
			CHECK(stitcher.GetStitchedBorderCount() == 0);

			NavMeshTileHeader th;
			NavMeshTileKey k1{ 101, 0, 0, 0 };
			NavMeshTileKey k2{ 102, 1, 0, 0 };
			NavMeshTileKey k3{ 103, 5, 5, 0 };

			stitcher.RegisterTile(101, k1, th);
			CHECK(stitcher.GetActiveTileCount() == 1);
			CHECK(stitcher.GetTileState(k1) == TileStitchState::Loaded);
			CHECK(stitcher.GetStitchedBorderCount() == 0);

			stitcher.RegisterTile(102, k2, th);
			CHECK(stitcher.GetActiveTileCount() == 2);
			CHECK(stitcher.GetTileState(k1) == TileStitchState::Stitched);
			CHECK(stitcher.GetTileState(k2) == TileStitchState::Stitched);
			CHECK(stitcher.GetStitchedBorderCount() == 1);

			stitcher.RegisterTile(103, k3, th);
			CHECK(stitcher.GetTileState(k3) == TileStitchState::Loaded);
			CHECK(stitcher.GetStitchedBorderCount() == 1);

			stitcher.UnregisterTile(102);
			CHECK(stitcher.GetActiveTileCount() == 2);
			CHECK(stitcher.GetTileState(k1) == TileStitchState::Loaded);
			CHECK(stitcher.GetStitchedBorderCount() == 0);
		}

		// 9.AiVirtualizationManager & Offline Delta Simulation (M2)
		{
			AiVirtualizationManager aiManager;
			aiManager.RegisterAi(5001, 101, { 10.0f, 0.0f, 10.0f }, 100.0f, 1);
			aiManager.RegisterAi(5002, 101, { 80.0f, 0.0f, 80.0f }, 100.0f, 2);
			CHECK(aiManager.GetTrackedAiCount() == 2);

			aiManager.UpdateLOD({ 0.0f, 0.0f, 0.0f }, 50.0f, 120.0f);
			CHECK(aiManager.GetAiTier(5001) == AiLodTier::Tier1_Active);
			CHECK(aiManager.GetAiTier(5002) == AiLodTier::Tier2_Hibernated);

			DeltaStateRegistry deltaState;
			aiManager.OnChunkUnloaded(101, deltaState);
			CHECK(aiManager.GetTrackedAiCount() == 0);
			CHECK(deltaState.HasProperty(5001, "AI_Health"));
			CHECK(deltaState.GetProperty(5001, "AI_Health") == "100.000000");

			deltaState.SetProperty(5001, "AI_Health", "45.000000");

			std::vector<AiVirtualSnapshot> restored;
			aiManager.OnChunkLoaded(101, deltaState, restored);
			CHECK(restored.size() == 2);
			CHECK(aiManager.GetTrackedAiCount() == 2);

			auto it = std::find_if(restored.begin(), restored.end(), [](const AiVirtualSnapshot& s) { return s.EntityUUID == 5001; });
			CHECK(it != restored.end());
			CHECK(it->Health == 45.0f);
		}

		// 10.SectorPortalDriver (M3)
		{
			SectorPortalDriver portalDriver;
			portalDriver.AddSector(1, ChunkBounds{ { 0.0f, 0.0f, 0.0f }, { 10.0f, 5.0f, 10.0f } });
			portalDriver.AddSector(2, ChunkBounds{ { 10.0f, 0.0f, 0.0f }, { 20.0f, 5.0f, 10.0f } });
			portalDriver.AddSector(3, ChunkBounds{ { 20.0f, 0.0f, 0.0f }, { 30.0f, 5.0f, 10.0f } });

			portalDriver.AddPortal(1, 2, { 10.0f, 2.5f, 5.0f }, { 0.1f, 2.0f, 1.0f }, true);
			portalDriver.AddPortal(2, 3, { 20.0f, 2.5f, 5.0f }, { 0.1f, 2.0f, 1.0f }, false);

			CHECK(portalDriver.GetSectorCount() == 3);
			CHECK(portalDriver.GetPortalCount() == 2);

			std::vector<uint64_t> toLoad;
			std::vector<uint64_t> toUnload;

			portalDriver.EvaluateStreaming({ 5.0f, 2.5f, 5.0f }, glm::mat4(1.0f), toLoad, toUnload);
			CHECK(toLoad.size() == 2);
			CHECK(std::find(toLoad.begin(), toLoad.end(), 1) != toLoad.end());
			CHECK(std::find(toLoad.begin(), toLoad.end(), 2) != toLoad.end());
			CHECK(std::find(toLoad.begin(), toLoad.end(), 3) == toLoad.end());

			toLoad.clear();
			toUnload.clear();
			portalDriver.SetPortalOpen(2, 3, true);
			portalDriver.EvaluateStreaming({ 5.0f, 2.5f, 5.0f }, glm::mat4(1.0f), toLoad, toUnload);
			CHECK(toLoad.size() == 1 && toLoad[0] == 3);

			toLoad.clear();
			toUnload.clear();
			portalDriver.SetPortalOpen(1, 2, false);
			portalDriver.EvaluateStreaming({ 5.0f, 2.5f, 5.0f }, glm::mat4(1.0f), toLoad, toUnload);
			CHECK(toUnload.size() == 2);
			CHECK(std::find(toUnload.begin(), toUnload.end(), 2) != toUnload.end());
			CHECK(std::find(toUnload.begin(), toUnload.end(), 3) != toUnload.end());
		}

		// 11.DataLayerManager (M3)
		{
			DataLayerManager layerMgr;
			layerMgr.RegisterLayer(1, "Base_World", true);
			layerMgr.RegisterLayer(2, "Day", true);
			layerMgr.RegisterLayer(4, "Night", false);
			CHECK(layerMgr.GetRegisteredLayerCount() == 3);

			CHECK(layerMgr.GetActiveMask() == (1 | 2));
			CHECK(layerMgr.IsEntityVisible(1));
			CHECK(layerMgr.IsEntityVisible(2));
			CHECK(!layerMgr.IsEntityVisible(4));
			CHECK(layerMgr.IsEntityVisible(1 | 4));

			layerMgr.SetLayerActive("Day", false);
			layerMgr.SetLayerActive("Night", true);
			CHECK(layerMgr.GetActiveMask() == (1 | 4));
			CHECK(!layerMgr.IsEntityVisible(2));
			CHECK(layerMgr.IsEntityVisible(4));
		}

		// 12.AiPerceptionGate: Raycast Obstruction via Unloaded Space (M3)
		{
			AiPerceptionGate gate;
			gate.RegisterChunk(10, ChunkBounds{ { 0.0f, 0.0f, 0.0f }, { 50.0f, 10.0f, 50.0f } }, true);
			gate.RegisterChunk(20, ChunkBounds{ { 60.0f, 0.0f, 0.0f }, { 100.0f, 10.0f, 50.0f } }, false);

			uint64_t blockedChunk = 0;
			PerceptionStatus res1 = gate.TestRay({ 10.0f, 5.0f, 25.0f }, { 40.0f, 5.0f, 25.0f }, &blockedChunk);
			CHECK(res1 == PerceptionStatus::Clear);

			PerceptionStatus res2 = gate.TestRay({ 10.0f, 5.0f, 25.0f }, { 80.0f, 5.0f, 25.0f }, &blockedChunk);
			CHECK(res2 == PerceptionStatus::BlockedByUnloadedChunk);
			CHECK(blockedChunk == 20);

			gate.SetChunkLoaded(20, true);
			PerceptionStatus res3 = gate.TestRay({ 10.0f, 5.0f, 25.0f }, { 80.0f, 5.0f, 25.0f }, &blockedChunk);
			CHECK(res3 == PerceptionStatus::Clear);
		}

		{
			WorldContext context;
			Scene sourceScene(context);

			Entity e1 = Entity::CreateEntity(&sourceScene, "PlayerStart", UUID(3001));
			e1.AddComponent<TransformComponent>(glm::vec3(0.0f, 1.0f, 0.0f));

			Entity e2 = Entity::CreateEntity(&sourceScene, "BossMonster", UUID(3002));
			e2.AddComponent<TransformComponent>(glm::vec3(250.0f, 0.0f, 250.0f));

			LevelPackage package;
			package.CaptureFromScene(sourceScene, "Dungeon", 128);
			CHECK(package.GetName() == "Dungeon");
			CHECK(package.GetGridCellSize() == 128);
			CHECK(package.GetEntityCount() == 2);

			const std::filesystem::path pkgEntry = tempDir / "scenes" / "Dungeon.wlevel";
			const std::filesystem::path pkgDir = tempDir / "levels" / "Dungeon";
			std::string expError;
			CHECK(package.Save(pkgEntry, &expError));
			CHECK(expError.empty());
			CHECK(std::filesystem::exists(pkgEntry));
			CHECK(std::filesystem::exists(pkgDir / "entities" / "3001.entity"));
			CHECK(std::filesystem::exists(pkgDir / "entities" / "3002.entity"));

			LevelPackage pruned;
			CHECK(pruned.Load(pkgEntry, &expError));
			CHECK(pruned.GetEntityCount() == 2);
			EntityDescriptor kept = pruned.GetEntity(0);
			LevelPackage slim;
			slim.SetName("Dungeon");
			slim.SetGridCellSize(128);
			slim.AddEntity(kept);
			CHECK(slim.Save(pkgEntry, &expError));
			{
				size_t entityFiles = 0;
				for (const auto& entry : std::filesystem::directory_iterator(pkgDir / "entities"))
					if (entry.path().extension() == ".entity")
						++entityFiles;
				CHECK(entityFiles == 1);
			}

			CookResult cookRes = LevelCooker::CookPackage(slim, pkgDir / "cooked", { 128, 0 });
			CHECK(cookRes.Success);
			CHECK(cookRes.ChunksCooked >= 1);
			CHECK(cookRes.TotalEntitiesCooked == 1);

			StreamableChunk migChunk;
			CHECK(migChunk.LoadFromFile(cookRes.OutputChunkFiles[0]));
			CHECK(migChunk.GetState() == ChunkState::MemoryReady);
		}

		{
			ChunkIndex index;
			{
				StreamableChunk probe;
				CHECK(probe.LoadFromFile(cookedDir / "999.wchunk"));
				ChunkIndexEntry entry;
				entry.ChunkID = probe.GetChunkID();
				entry.File = "999.wchunk";
				entry.Bounds = probe.GetBounds();
				entry.EntityCount = static_cast<uint32_t>(probe.GetRecordCount());
				entry.DataLayerMask = 1u;
				index.Entries().push_back(entry);
			}
			CHECK(index.Entries().size() == 1);
			CHECK(index.Entries()[0].File == "999.wchunk");

			const std::filesystem::path levelDir = tempDir / "StreamLevel";
			std::filesystem::create_directories(levelDir / "cooked");
			std::string indexError;
			CHECK(ChunkIndex::Save(levelDir / "cooked" / ChunkIndex::FileName, index, &indexError));
			CHECK(indexError.empty());

			ChunkIndex reloaded;
			CHECK(ChunkIndex::LoadFromFile(levelDir / "cooked" / ChunkIndex::FileName, &reloaded, &indexError));
			CHECK(reloaded.Entries().size() == 1);
			CHECK(reloaded.Entries()[0].ChunkID == index.Entries()[0].ChunkID);
			CHECK(reloaded.Entries()[0].Bounds.Min.x == index.Entries()[0].Bounds.Min.x);
			CHECK(reloaded.Entries()[0].Bounds.Max.z == index.Entries()[0].Bounds.Max.z);

			std::filesystem::copy_file(cookedDir / "999.wchunk", levelDir / "cooked" / "999.wchunk",
				std::filesystem::copy_options::overwrite_existing);

			WorldContext context;
			LevelStreamingRuntime streaming;
			std::string initError;
			CHECK(streaming.Initialize(context, "StreamLevel", levelDir, &initError));
			streaming.SetAsyncIO(false);
			CHECK(initError.empty());
			CHECK(streaming.IsReady());
			CHECK(streaming.GetLevelId() == "StreamLevel");
			CHECK(streaming.TotalChunks() == 1);
			CHECK(streaming.ActiveChunks() == 0);

			Scene scene(context);
			streaming.SetScene(&scene);
			DeltaStateRegistry deltaState;
			streaming.SetDeltaState(&deltaState);

			streaming.Update(Timestep(0.016f), glm::vec3(10000.0f, 0.0f, 10000.0f), glm::mat4(1.0f));
			CHECK(streaming.LoadedChunks() == 0);
			CHECK(streaming.ActiveChunks() == 0);

			streaming.Update(Timestep(0.016f), glm::vec3(10.0f, 0.0f, 10.0f), glm::mat4(1.0f));
			CHECK(streaming.LoadedChunks() == 1);
			CHECK(streaming.ActiveChunks() == 1);
			CHECK(streaming.ActiveEntityCount() == 2);
			CHECK(scene.GetRegistry().view<UUIDComponent>().size() == 2);

			streaming.Update(Timestep(0.016f), glm::vec3(10000.0f, 0.0f, 10000.0f), glm::mat4(1.0f));
			CHECK(streaming.ActiveChunks() == 0);
			CHECK(streaming.ActiveEntityCount() == 0);

			streaming.Update(Timestep(0.016f), glm::vec3(10.0f, 0.0f, 10.0f), glm::mat4(1.0f));
			CHECK(streaming.ActiveChunks() == 1);
			CHECK(scene.GetRegistry().view<UUIDComponent>().size() == 2);

			LevelStreamingRuntime uninitialized;
			std::string missingError;
			CHECK(!uninitialized.Initialize(context, "NoSuchLevel", tempDir / "NoSuchLevel", &missingError));
			CHECK(!missingError.empty());
			CHECK(!uninitialized.IsReady());
		}

		{
			const std::filesystem::path manifestPath = tempDir / "project.we.yaml";
			Asset::ProjectManifest manifest;
			manifest.Id = "com.test.streaming";
			manifest.StartScene = "levels/Arena";
			manifest.Packages.push_back("content.wpak");
			manifest.Streaming.ViewDistance = 96.0f;
			manifest.Streaming.UnloadDistance = 128.0f;
			manifest.Streaming.TimeBudgetMs = 1.5f;
			manifest.Streaming.AsyncIO = false;

			std::string manifestError;
			CHECK(Asset::ProjectManifest::Save(manifestPath, manifest, &manifestError));
			CHECK(manifestError.empty());

			Asset::ProjectManifest reloaded;
			CHECK(Asset::ProjectManifest::Load(manifestPath, &reloaded, &manifestError));
			CHECK(manifestError.empty());
			CHECK(reloaded.Streaming.ViewDistance == 96.0f);
			CHECK(reloaded.Streaming.UnloadDistance == 128.0f);
			CHECK(reloaded.Streaming.TimeBudgetMs == 1.5f);
			CHECK(reloaded.Streaming.AsyncIO == false);

			{
				const std::filesystem::path badPath = tempDir / "bad-streaming.we.yaml";
				std::ofstream(badPath) <<
					"id: com.test.bad\nversion: 1.0.0\ncontent_root: assets\n"
					"start_scene: levels/Arena\n"
					"streaming:\n  view_distance: 200\n  unload_distance: 100\n";
				Asset::ProjectManifest rejected;
				std::string rejectedError;
				CHECK(!Asset::ProjectManifest::Load(badPath, &rejected, &rejectedError));
				CHECK(!rejectedError.empty());
			}

			{
				const std::filesystem::path badPath = tempDir / "bad-view.we.yaml";
				std::ofstream(badPath) <<
					"id: com.test.bad2\nversion: 1.0.0\ncontent_root: assets\n"
					"start_scene: levels/Arena\n"
					"streaming:\n  view_distance: 0\n  unload_distance: 64\n";
				Asset::ProjectManifest rejected;
				std::string rejectedError;
				CHECK(!Asset::ProjectManifest::Load(badPath, &rejected, &rejectedError));
			}

			{
				const std::filesystem::path plainPath = tempDir / "plain.we.yaml";
				std::ofstream(plainPath) <<
					"id: com.test.plain\nversion: 1.0.0\ncontent_root: assets\n"
					"start_scene: levels/Arena\n";
				Asset::ProjectManifest loadedPlain;
				std::string plainError;
				CHECK(Asset::ProjectManifest::Load(plainPath, &loadedPlain, &plainError));
				CHECK(loadedPlain.Streaming.IsDefault());
			}
		}

		{
			JobSystem::Init(2);

			ChunkIndex index;
			{
				StreamableChunk probe;
				CHECK(probe.LoadFromFile(cookedDir / "888.wchunk"));
				ChunkIndexEntry entry;
				entry.ChunkID = probe.GetChunkID();
				entry.File = "888.wchunk";
				entry.Bounds = probe.GetBounds();
				entry.EntityCount = static_cast<uint32_t>(probe.GetRecordCount());
				index.Entries().push_back(entry);
			}

			const std::filesystem::path levelDir = tempDir / "AsyncLevel";
			std::filesystem::create_directories(levelDir / "cooked");
			std::string indexError;
			CHECK(ChunkIndex::Save(levelDir / "cooked" / ChunkIndex::FileName, index, &indexError));
			std::filesystem::copy_file(cookedDir / "888.wchunk", levelDir / "cooked" / "888.wchunk",
				std::filesystem::copy_options::overwrite_existing);

			WorldContext context;
			Scene scene(context);

			LevelStreamingRuntime streaming;
			std::string initError;
			CHECK(streaming.Initialize(context, "AsyncLevel", levelDir, &initError));
			streaming.SetAsyncIO(true);
			streaming.SetScene(&scene);

			// Drive the real asynchronous read to completion. Two hundred
			// synthetic frames in an optimized build can finish before the OS
			// has even scheduled the read. Keep activation on the update path.
			const auto jobsBefore = JobSystem::GetStats().Executed;
			streaming.Update(Timestep(0.016f), glm::vec3(500.0f, 0.0f, 500.0f), glm::mat4(1.0f));
			JobSystem::WaitAll();
			CHECK(JobSystem::GetStats().Executed > jobsBefore);
			for (int frame = 0;
				frame < 199 && !(streaming.ActiveChunks() == 1 && streaming.PendingPrefetches() == 0);
				++frame)
			{
				streaming.Update(Timestep(0.016f), glm::vec3(500.0f, 0.0f, 500.0f), glm::mat4(1.0f));
			}

			CHECK(streaming.ActiveChunks() == 1);
			CHECK(streaming.PendingPrefetches() == 0);
			const size_t asyncEntities = streaming.ActiveEntityCount();
			CHECK(asyncEntities == 1);

			for (int frame = 0; frame < 16; ++frame)
				streaming.Update(Timestep(0.016f), glm::vec3(500.0f, 0.0f, 500.0f), glm::mat4(1.0f));
			CHECK(streaming.ActiveChunks() == 1);
			CHECK(streaming.ActiveEntityCount() == asyncEntities);
			CHECK(scene.GetRegistry().view<UUIDComponent>().size() == asyncEntities);

			JobSystem::WaitAll();
			JobSystem::Shutdown();
		}

		{
			WorldContext context;
			const std::filesystem::path contentRoot = tempDir / "FreshProject";
			std::filesystem::create_directories(contentRoot / "scenes");

			const std::filesystem::path packageEntry = contentRoot / "scenes" / "Brand New Level.wlevel";
			const std::filesystem::path packageDir = contentRoot / "levels" / "Brand New Level";
			std::string createError;
			CHECK(LevelPackage::CreateEmpty(context, packageEntry, "Brand New Level", &createError));
			CHECK(createError.empty());
			CHECK(std::filesystem::exists(packageEntry));
			CHECK(std::filesystem::is_directory(packageDir / "entities"));

			{
				size_t entityFiles = 0;
				for (const auto& entry : std::filesystem::directory_iterator(packageDir / "entities"))
					if (entry.path().extension() == ".entity")
						++entityFiles;
				CHECK(entityFiles == 3);
			}

			const std::vector<LevelInfo> discovered = LevelCatalog::Discover(contentRoot);
			CHECK(discovered.size() == 1);
			CHECK(discovered[0].Id == "Brand New Level");
			CHECK(discovered[0].DisplayName == "Brand New Level");

			LevelPackage loaded;
			std::string loadError;
			CHECK(loaded.Load(packageEntry, &loadError));
			Ref<Scene> scene = loaded.Instantiate(context);
			CHECK(scene != nullptr);
			{
				entt::registry& registry = scene->GetRegistry();
				CHECK(registry.view<CameraComponent>().size() == 1);
				CHECK(registry.view<DirectionalLightComponent>().size() == 1);
				CHECK(registry.view<MeshRendererComponent>().size() == 1);
			}

			std::string clobberError;
			CHECK(!LevelPackage::CreateEmpty(context, packageEntry, "Brand New Level", &clobberError));
			CHECK(!clobberError.empty());

			{
				Entity extra = Entity::CreateEntity(scene.get(), "ExtraProp");
				extra.AddComponent<TransformComponent>(glm::vec3 { 5.0f, 0.0f, 5.0f });
				LevelPackage repacked;
				repacked.CaptureFromScene(*scene, "Brand New Level", 64);
				CHECK(repacked.GetEntityCount() == 4);
				CHECK(repacked.Save(packageEntry, &loadError));

				LevelPackage reopened;
				CHECK(reopened.Load(packageEntry, &loadError));
				CHECK(reopened.GetEntityCount() == 4);
			}
		}

		CheckPlayerStreaming(tempDir / "LargeWorldShowcase");
		std::filesystem::remove_all(tempDir);
		std::printf("[LevelStreamingTests] Level streaming and multiplayer tests passed successfully!\n");
		return 0;
	}
	catch (const std::exception& e)
	{
		std::fprintf(stderr, "[LevelStreamingTests] FAILED: %s\n", e.what());
		return 1;
	}
}
