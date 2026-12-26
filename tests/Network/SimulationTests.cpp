#include "wldpch.h"
#include "World/Core/EngineHostMode.h"
#include "World/Core/WorldContext.h"
#include "World/Gameplay/Runtime/GameApp.h"
#include "World/Level/Authoring/EntityDescriptor.h"
#include "World/Network/NetSession.h"
#include "World/Script/Runtime/ScriptScope.h"
#include "World/Network/NetSimulation.h"
#include "World/Physics/Physics3D.h"
#include "World/Physics/PhysicsSettings.h"
#include "World/Scene/SceneSerializer.h"
#include "World/Script/Runtime/ScriptEngine.h"
#include "World/Script/Vm/LuauVm.h"

#include <cmath>
#include <cstdio>
#include <filesystem>
#include <limits>
#include <stdexcept>

namespace
{
    using namespace World;
    using namespace World::Network;
    using Gameplay::GameApp;
    namespace fs = std::filesystem;

    void Check(bool ok, const char* expression, int line)
    {
        if (!ok) throw std::runtime_error("line " + std::to_string(line) + ": " + expression);
    }
#define CHECK(expr) Check(bool(expr), #expr, __LINE__)

    constexpr uint64_t Camera = 960000000000000001ull;
    constexpr uint64_t Floor = 960000000000000003ull;
    constexpr uint64_t Box = 960000000000000004ull;

    void Load(Scene& scene, const fs::path& project)
    {
        const auto entities = project / "assets/levels/Physics3DTest/entities";
        for (const auto& file : fs::directory_iterator(entities))
        {
            if (file.path().extension() != ".entity") continue;
            std::string error;
            Level::EntityDescriptor entity;
            if (!entity.Load(file.path(), &error) ||
                SceneSerializer::AppendEntityYaml(scene, entity.DocumentYaml, &error) != 1)
                throw std::runtime_error(file.path().string() + ": " + error);
        }
        SceneSerializer::FinalizeEntityImport(scene);
        CHECK(scene.GetEntityByUUID(Camera).HasComponent<CameraComponent>());
        CHECK(scene.GetEntityByUUID(Floor).GetComponent<RigidBody3DComponent>().Type == RigidBody3DComponent::MotionType::Static);
        CHECK(scene.GetEntityByUUID(Box).GetComponent<RigidBody3DComponent>().Type == RigidBody3DComponent::MotionType::Dynamic);
    }

    void Prediction(Scene& scene, uint32_t hz)
    {
        const glm::vec3 origin = scene.GetEntityByUUID(Box).GetComponent<TransformComponent>().Location;
        const float speed = scene.GetEntityByUUID(Floor).GetComponent<BoxCollider3DComponent>().HalfExtents.x / 2;
        const auto axis = glm::vec3(1, 0, 1);
        const auto unit = glm::normalize(axis);
        const float stride = speed / hz;
        glm::vec3 results[2];
        for (int run = 0; run < 2; ++run)
        {
            NetMotion motion(hz, speed, origin);
            Gameplay::GameAppDesc desc;
            desc.FixedStepHz = hz;
            desc.ProjectId = "prediction";
            GameApp::Create(desc);
            uint64_t tick = 0;
            GameApp::Get().SetPhaseCallbacks([&](Timestep) {
                CHECK(motion.Advance(++tick));
                CHECK(!motion.Advance(tick));
            }, {}, {});
            CHECK(motion.SubmitInput(1, axis, 3));
            CHECK(!motion.SubmitInput(1, -axis, 3));
            CHECK(!motion.SubmitInput(99999, axis));
            CHECK(!motion.SubmitInput(2, glm::vec3(std::numeric_limits<float>::infinity())));
            CHECK(motion.SubmitInput(2, axis));
            const uint32_t steps = run ? 2 : 1;
            for (uint32_t i = 0; i < hz / steps; ++i) GameApp::Get().Tick(float(steps) / hz);
            CHECK(tick == hz);
            CHECK(motion.Sequence() == 2);
            results[run] = motion.Position();
            CHECK(glm::distance(results[run], origin + unit * speed) < 0.0001f);
            uint64_t edgeTick = 0;
            uint32_t edges = 0;
            CHECK(motion.NextEdge(edgeTick, edges) && edgeTick == 1 && edges == 3);
            CHECK(!motion.NextEdge(edgeTick, edges));
            const auto corrected = origin + unit * (stride * (hz / 2 - 1));
            CHECK(motion.Reconcile(hz / 2, corrected));
            CHECK(std::abs(motion.LastCorrection() - stride) < 0.0001f);
            CHECK(motion.PendingSteps() == hz / 2);
            CHECK(glm::distance(motion.Position(), results[run] - unit * stride) < 0.0001f);
            CHECK(!motion.NextEdge(edgeTick, edges));
            CHECK(!motion.Reconcile(hz / 2, origin) && !motion.Reconcile(hz + 1, origin));
            CHECK(motion.Reconcile(hz, corrected) && motion.PendingSteps() == 0);
            CHECK(glm::distance(motion.Position(), corrected) < 1e-6f);
            GameApp::Shutdown();
        }
        CHECK(glm::distance(results[0], results[1]) < 1e-6f);

        NetMotion remote(hz, speed, origin);
        for (uint64_t tick = 1; tick <= 300; ++tick) CHECK(remote.Advance(tick));
        CHECK(remote.PendingSteps() == 256 && !remote.Reconcile(1, origin));
        CHECK(remote.Reconcile(300, origin));
        const glm::vec3 delta = unit * (stride * 4);
        CHECK(remote.Snapshot(100, 80, origin) && remote.Snapshot(104, 84, origin + delta));
        CHECK(!remote.Snapshot(103, 85, origin));
        CHECK(remote.ClockOffset() == 20);
        glm::vec3 pose;
        CHECK(remote.SampleRemote(84, 2, pose) && glm::distance(pose, origin + delta * 0.5f) < 1e-5f);
        CHECK(remote.SampleRemote(84 + hz, 0, pose));
        CHECK(glm::distance(pose, origin + delta + unit * (0.1f * speed)) < 1e-5f);
        CHECK(remote.Snapshot(105, 86, results[0], true));
        CHECK(remote.SampleRemote(86, 5, pose) && glm::distance(pose, results[0]) < 1e-6f);
        CHECK(glm::distance(remote.Position(), origin) < 1e-6f);
    }

    void Push(Scene& scene, uint32_t hz)
    {
        auto box = scene.GetEntityByUUID(Box);
        auto& transform = box.GetComponent<TransformComponent>();
        const float half = box.GetComponent<BoxCollider3DComponent>().HalfExtents.x * transform.Scale.x;
        const float radius = half * 0.5f, speed = half * 8;
        const float gap = speed / hz * 0.5f;
        const glm::vec3 forward(1, 0, 0), before = transform.Location;
        NetMotion authority(hz, speed, before - forward * (half + radius + gap));
        scene.OnRuntimeStart();
        auto* world = scene.GetPhysics3DWorld();
        CHECK(world && world->IsStarted());
        CHECK(authority.SubmitInput(1, forward) && authority.Advance(1, &scene, radius));
        const float contactGap = before.x - authority.Position().x - half - radius;
        CHECK(std::abs(contactGap) < 0.005f);
        const auto velocity = world->GetLinearVelocity(box);
        CHECK(glm::dot(velocity, forward) > 0 && std::abs(velocity.z) < 0.001f);
        CHECK(!authority.Advance(1, &scene, radius));
        CHECK(glm::distance(world->GetLinearVelocity(box), velocity) < 1e-6f);
        world->Step(1.0f / hz);
        world->SyncTransforms();
        const auto moved = transform.Location - before;
        CHECK(glm::dot(moved, forward) > 0 && glm::dot(moved, velocity) > 0);
        CHECK(std::abs(moved.z) < 0.005f);
        scene.OnRuntimeStop();
    }

    void History(Scene& scene, uint32_t hz)
    {
        auto camera = scene.GetEntityByUUID(Camera);
        auto floor = scene.GetEntityByUUID(Floor);
        auto box = scene.GetEntityByUUID(Box);
        const auto floorTr = floor.GetComponent<TransformComponent>();
        const float ground = floorTr.Location.y + floorTr.Scale.y * floor.GetComponent<BoxCollider3DComponent>().HalfExtents.y;
        const auto shape = box.GetComponent<BoxCollider3DComponent>();
        const float height = shape.HalfExtents.y * 2;
        auto feet = camera.GetComponent<TransformComponent>().Location;
        feet.y = ground;
        camera.GetComponent<TransformComponent>().SetLocation(feet);
        const auto rotation = glm::angleAxis(glm::radians(45.0f), glm::vec3(0, 1, 0));
        auto& target = box.GetComponent<TransformComponent>();
        target.SetTransform({feet.x, ground + height * 2, floorTr.Location.z}, rotation, {2, 4, 1});
        const auto stand = glm::vec3(0, 1.6f, 0), crouch = glm::vec3(0, 0.8f, 0);
        auto cover = Entity::CreateEntity(&scene, "Low cover");
        const auto coverId = uint64_t(cover.GetComponent<UUIDComponent>().ID);
        auto& wall = cover.AddComponent<TransformComponent>();
        wall.SetTransform({feet.x, ground + height / 2, (feet.z + target.Location.z) / 2}, rotation, {2, 1, 1});
        cover.AddComponent<RigidBody3DComponent>(floor.GetComponent<RigidBody3DComponent>());
        cover.AddComponent<BoxCollider3DComponent>(shape);
        NetHistory archive(hz);
        CHECK(archive.TrackEye(Camera, stand) && archive.Capture(scene, 1));
        CHECK(archive.TrackEye(Camera, crouch) && archive.Capture(scene, 2));
        CHECK(!archive.Capture(scene, 2));
        const float entry = shape.HalfExtents.z / std::cos(glm::radians(45.0f));
        const float expectedTarget = feet.z - target.Location.z - entry;
        const float expectedCover = feet.z - wall.Location.z - entry;
        const auto ray = glm::vec3(0, 0, -1);
        const float range = floor.GetComponent<BoxCollider3DComponent>().HalfExtents.z * 2;
        wall.SetLocation(wall.Location + glm::vec3(range, 0, 0));
        const auto current = wall.Location;
        CHECK(archive.Capture(scene, 3));
        uint64_t hit = 0;
        float distance = 0;
        glm::vec3 origin;
        CHECK(archive.SampleHistory(3, 1, Camera, ray, range, hit, distance, origin) && hit == Box);
        CHECK(glm::distance(origin, feet + stand) < 0.001f && std::abs(distance - expectedTarget) < 0.001f);
        CHECK(archive.SampleHistory(3, 2, Camera, ray, range, hit, distance, origin) && hit == coverId);
        CHECK(glm::distance(origin, feet + crouch) < 0.001f && std::abs(distance - expectedCover) < 0.001f);
        CHECK(archive.SampleHistory(3, 3, Camera, ray, range, hit, distance, origin) && hit == Box);
        CHECK(archive.SampleHistory(3, 3, Camera, ray, expectedCover, hit, distance, origin) && hit == 0);
        CHECK(!archive.SampleHistory(3, 4, Camera, ray, range, hit, distance, origin));
        CHECK(!archive.SampleHistory(2 + hz / 4, 1, Camera, ray, range, hit, distance, origin));
        CHECK(!archive.SampleHistory(3, 2, Floor, ray, range, hit, distance, origin));
        CHECK(!archive.SampleHistory(3, 2, Camera, glm::vec3(0), range, hit, distance, origin));
        CHECK(glm::distance(wall.Location, current) == 0);
        archive.ForgetEye(Camera);
        CHECK(!archive.SampleHistory(3, 2, Camera, ray, range, hit, distance, origin));
    }

    void Turns(uint32_t hz)
    {
        NetTurn turn;
        CHECK(turn.Deal(1, 11) && turn.Deal(2, 21) && turn.Deal(1, 12) && turn.Deal(2, 22));
        CHECK(turn.Start(0, hz) && !turn.Deal(1, 13));
        CHECK(turn.Card(1, 1, 0) == 11 && !turn.Card(2, 1, 0) && !turn.Card(0, 1, 0));
        CHECK(turn.Play(1, 2, 1, 1, 21) == TurnResult::OutOfTurn);
        CHECK(turn.Play(1, 1, 2, 1, 11) == TurnResult::InvalidSequence);
        CHECK(turn.Play(1, 1, 1, 1, 21) == TurnResult::MissingCard);
        CHECK(turn.Play(1, 1, 1, 1, 11) == TurnResult::Played);
        CHECK(turn.Play(2, 1, 1, 1, 11) == TurnResult::Duplicate);
        CHECK(turn.CardCount(1) == 1 && turn.Card(1, 1, 0) == 12 && turn.Version() == 2);
        CHECK(turn.Play(2, 2, 1, 1, 21) == TurnResult::StaleVersion);
        CHECK(turn.Play(1 + hz, 2, 1, 2, 21) == TurnResult::StaleVersion);
        CHECK(turn.ActivePlayer() == 1 && turn.Version() == 3 && turn.CardCount(2) == 2);
        CHECK(turn.Play(2 + hz, 1, 2, 3, 12) == TurnResult::Played);
        CHECK(turn.Play(3 + hz, 2, 1, 4, 21) == TurnResult::Played);
        CHECK(turn.Play(4 + hz, 2, 2, 5, 22) == TurnResult::Played);
        CHECK(!turn.ActivePlayer() && !turn.Deadline() && turn.Version() == 6);
    }

    void Run(const std::string& source)
    {
        std::string error;
        if (!ScriptEngine::GetState().RunString(source, "NetPrediction", &error))
            throw std::runtime_error(error);
    }

    void Bindings(Scene& scene, uint32_t hz)
    {
        Gameplay::GameAppDesc desc;
        desc.ProjectId = "simulation-bindings";
        desc.FixedStepHz = hz;
        GameApp::Create(desc);
        ScriptEngine::Init();
        ScriptEngine::SetActiveScene(&scene);
        auto& net = NetSession::Get();
        const std::string path="scripts/levels/NetworkCoop.luau";
        for(int pass=0;pass<2;++pass)
        {
            const auto scope=ScriptScopeManager::PrepareScopeForReload(&scene,path,true);
            ScriptScopeManager::LoadingScopeGuard loading(scope,path);
            Run(R"luau(
                assert(Net.Define(4101, "Vault.Action", "request", 16))
                assert(Net.On(4101, function(msg) actionSeen = msg.data end))
            )luau");
        }
        Run(R"luau(
            assert(NetTurn.View(1) == nil and not NetTurn.Deal(1, 31))
            assert(Net.Define(71, "input", "request", 32))
            assert(Net.Define(72, "hand", "field", 64))
        )luau");
        CHECK(net.Operation(net.Host(0, 2)) == OperationState::Succeeded);
        CHECK(net.SetReady(true));
        const auto activeScope=ScriptScopeManager::FindScopeByPath(path);
        CHECK(activeScope && !ScriptEngine::LoadLevelScript(scene,path));
        CHECK(ScriptScopeManager::FindScopeByPath(path)==activeScope && ScriptScopeManager::IsScopeAlive(activeScope));
        CHECK(net.Send(4101,"take",4,0,996000000000000005ull,8));
        Run(R"luau(
            local owner = Net.LocalId()
            assert(NetMotion.Open(owner, vector.create(0,0,0), 3))
            assert(NetMotion.TrackEye("960000000000000001", vector.create(0,1.6,0)))
            assert(Net.On(71, function(msg)
                assert(msg.sender == owner)
                assert(NetMotion.SubmitInput(msg.sender, tonumber(msg.sequence), vector.create(3,0,0), 5))
            end))
            assert(Net.Send(71, "right", 0, "0", 1))
            assert(not Net.Send(71, "right", 0, "0", 1))
            assert(NetTurn.Deal(owner, 31) and NetTurn.Deal(owner + 1, 41) and NetTurn.Start(2))
            assert(#NetTurn.View(0).hand == 0 and NetTurn.View(owner).hand[1] == 31)
            assert(NetTurn.PublishHand(owner, "999", 72) and not NetTurn.PublishHand(0, "999", 72))
        )luau");
        GameApp::Get().Tick(2.0f / hz);
        CHECK(net.Tick() == 2);
        Run("assert(actionSeen == 'take')");
        ScriptScopeManager::DisposeLevelScopes(&scene);
        Run("local expected = " + std::to_string(6.0 / hz) + R"luau(
            local owner = Net.LocalId()
            local state = NetMotion.State(owner)
            assert(state.sequence == 1 and state.tick == 2 and math.abs(state.position.x - expected) < 1e-5)
            local edge = NetMotion.NextEdge(owner)
            assert(edge.tick == 1 and edge.pressed == 5 and NetMotion.NextEdge(owner) == nil)
            assert(not NetMotion.Reconcile(owner, 1, vector.create(99,0,0)))
            local ray = NetMotion.SampleHistory(1, "960000000000000001", vector.create(0,0,-1), 20)
            assert(ray and ray.hit == "960000000000000004")
            assert(NetTurn.View(0).version == 2 and NetTurn.View(0).active == owner + 1)
            local private = false
            while true do
                local msg = Net.Poll()
                if not msg then break end
                if msg.id == 72 then
                    assert(msg.data == "1,31" and msg.object == "999")
                    private = true
                end
            end
            assert(private)
            assert(Net.NextScene())
            assert(NetMotion.State(owner) == nil and NetTurn.View(owner).version == 0)
        )luau");
        ScriptEngine::SetActiveScene(nullptr);
        ScriptEngine::Shutdown();
        GameApp::Shutdown();
    }
}

int main(int argc, char** argv)
{
    using namespace World;
    try
    {
        Log::Init();
        EngineEnvironment::SetHostMode(EngineHostMode::Headless);
        const auto root = argc > 1 ? std::filesystem::path(argv[1]) : std::filesystem::current_path();
        auto project = root / "templates/project-example";
        if (!std::filesystem::is_directory(project / "assets/levels/Physics3DTest/entities"))
            project = root / "projects/default";
        CHECK(PhysicsSettings::LoadFromProject(project));
        const uint32_t hz = PhysicsSettings::Get().FixedStepHz;
        WorldContext context;
        {
            Scene scene(context);
            Load(scene, project);
            Prediction(scene, hz);
            Push(scene, hz);
        }
        Scene scene(context);
        Load(scene, project);
        History(scene, hz);
        Turns(hz);
        Bindings(scene, hz);
        std::printf("NetPrediction passed: Physics3DTest at %u Hz, fixed input, push, history, turns, Luau\n", hz);
        return 0;
    }
    catch (const std::exception& e)
    {
        std::fprintf(stderr, "NetPrediction failed: %s\n", e.what());
        if (ScriptEngine::IsInitialized())
        {
            ScriptEngine::SetActiveScene(nullptr);
            ScriptEngine::Shutdown();
        }
        Gameplay::GameApp::Shutdown();
        return 1;
    }
}
