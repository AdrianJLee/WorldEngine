#include "wldpch.h"
#include "World/Core/EngineHostMode.h"
#include "World/Level/Authoring/LevelPackage.h"
#include "World/Network/NetSession.h"
#include "World/Physics/PhysicsSettings.h"
#include "World/Scene/Components.h"

#include <Windows.h>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <stdexcept>
#include <thread>

namespace
{
    using namespace World;
    using namespace World::Network;
    using namespace std::chrono_literals;
    using Clock = std::chrono::steady_clock;
    namespace fs = std::filesystem;

    int failureLine = 1;

    void Check(bool ok, const char* expression, int line)
    {
        if (ok) return;
        failureLine = line;
        throw std::runtime_error("line " + std::to_string(line) + ": " + expression +
                                 ", session: " + NetSession::Get().Status());
    }
#define CHECK(expr) Check(bool(expr), #expr, __LINE__)

    constexpr uint64_t Key = 996000000000000005ull;
    constexpr uint64_t Door = 996000000000000004ull;
    constexpr uint32_t Action = 4101, Result = 4102, Shared = 4103, Inventory = 4104;
    constexpr uint32_t Tint=4150,PrivateHealth=4151,SlowAction=4152,BoundedAction=4153;
    constexpr uint32_t BulkAction=4154;
    glm::vec4& Color(Scene& scene,uint64_t id)
    {
        return scene.GetEntityByUUID(id).GetComponent<MeshRendererComponent>().Color;
    }
    float& Health(Scene& scene)
    {
        return scene.GetEntityByUUID(Key).GetComponent<HealthComponent>().CurrentHealth;
    }
    void BindProperties(Scene& scene)
    {
        auto& n=NetSession::Get();
        scene.GetEntityByUUID(Key).AddComponent<HealthComponent>();
        CHECK(n.SetReplicationBudget(0) && !n.SetReplicationBudget(1023) && !n.SetReplicationBudget(16777217));
        CHECK(n.Define(SlowAction,"Vault.Limited",MessageKind::Request,4));
        CHECK(n.Define(BoundedAction,"Vault.Metered",MessageKind::Request,4));
        CHECK(n.Define(BulkAction,"Vault.Bulk",MessageKind::Request,60000));
        CHECK(!n.SetMessagePolicy(SlowAction,1,28) && !n.SetMessagePolicy(SlowAction,10001,0));
        CHECK(n.SetMessagePolicy(SlowAction,1,0,2) && n.SetMessagePolicy(BoundedAction,0,29,0));
        CHECK(n.Define(Tint,"Vault.Tint",MessageKind::Field,16));
        CHECK(n.Define(PrivateHealth,"Vault.Health",MessageKind::Field,4));
        CHECK(!n.BindField(PrivateHealth,"World::MeshRendererComponent.Color","vec4"));
        CHECK(!n.SetMessagePolicy(Tint,1,0));
        CHECK(n.BindField(Tint,"World::MeshRendererComponent.Color","vec4"));
        CHECK(!n.BindField(Tint,"World::HealthComponent.CurrentHealth","float"));
        CHECK(n.BindField(PrivateHealth,"World::HealthComponent.CurrentHealth","float",true));
        CHECK(n.SetFieldOptional(PrivateHealth) && !n.SetFieldOptional(SlowAction));
        CHECK(!n.FieldNegotiated(PrivateHealth));
    }
    constexpr uint64_t HistoryCount = 2049; // more than one 64 KiB baseline message
    constexpr char Loopback[] = "127.0.0.1";

    std::string Body(const MessageView& m)
    {
        return m.Size ? std::string(reinterpret_cast<const char*>(m.Data),m.Size) : std::string{};
    }

    TransformComponent& Pose(Scene& scene, uint64_t id)
    {
        return scene.GetEntityByUUID(id).GetComponent<TransformComponent>();
    }

    // Run the public lifecycle at the project's fixed rate, independently of
    // the frequency with which the transport is pumped.
    template<class F>
    void Until(Scene& scene, F done, Clock::duration timeout = 20s)
    {
        auto& net = NetSession::Get();
        const auto limit = Clock::now() + timeout;
        const auto step = std::chrono::nanoseconds(1000000000 / PhysicsSettings::Get().FixedStepHz);
        auto next = Clock::now();
        do
        {
            net.Pump();
            if (Clock::now() >= next)
            {
                net.FixedStep();
                net.SyncScene(scene);
                next += step;
            }
            if (done()) return;
            CHECK(net.State() != Phase::Failed);
            std::this_thread::sleep_for(1ms);
        } while (Clock::now() < limit);
        throw std::runtime_error(std::string("session timed out: ") + net.Status());
    }

    void LocalChecks(Scene& scene)
    {
        auto& net = NetSession::Get();
        CHECK(net.GetRole() == Role::Offline && !net.Port() && !net.IsAuthority());
        CHECK(!net.SetReady(true) && !net.NextScene() && !net.Despawn(Key));
        CHECK(!net.Publish(Key, Shared, "open", 4));
        CHECK(net.Operation(0) == OperationState::Unknown && !net.Cancel(0));
        CHECK(!net.Define(0, "invalid", MessageKind::Request, 1));
        CHECK(!net.Define(65535, "invalid", MessageKind::Event, 1));
        CHECK(!net.Define(10, "bad name", MessageKind::Field, 1));
        CHECK(!net.Define(10, "invalid", MessageKind::Field, 1, true));
        CHECK(!net.Define(10, "invalid", MessageKind::Request, 1101, true));
        CHECK(!net.Define(10, "invalid", MessageKind::Event, 60001));
        const auto invalid = net.Host(0, 0);
        CHECK(invalid && net.Operation(invalid) == OperationState::Failed && !net.Cancel(invalid));
        CHECK(net.GetRole() == Role::Offline && *net.Error());
        CHECK(std::string(net.ErrorCode())=="configuration" && !net.CanRetry());

        const auto started = net.Host(0, 2);
        CHECK(started && net.Operation(started) == OperationState::Succeeded && !net.Cancel(started));
        CHECK(std::string(net.ErrorCode())=="none" && !net.CanRetry());
        const auto port = net.Port();
        const auto owner = net.LocalId();
        CHECK(port && owner && net.IsAuthority() && net.PlayerCount() == 1);
        CHECK(net.PlayerAt(0) == owner && !net.PlayerAt(1) && !net.Kick(owner));
        CHECK(!net.Host() && !net.Join(Loopback,port) && !net.Suspend());
        CHECK(!net.Send(Action,"take",4,0,Key,1));
        CHECK(net.SetReady(true));
        net.Pump();
        CHECK(net.State() == Phase::Playing && net.Ready(owner));
        CHECK(!net.Send(Shared,"open",4) && !net.Send(Action,"take",4,owner,Key));
        CHECK(!net.Send(Action,nullptr,1) && !net.Send(Action,"12345678901234567",17));
        CHECK(!net.Send(65535,"data",4) && !net.Send(Result,"event",5,owner+1));
        CHECK(!net.Publish(0,Shared,"bad",3) && !net.Publish(Key,Result,"bad",3));
        CHECK(!net.Publish(Key,Inventory,"bad",3,owner+1));

        std::vector<uint64_t> handled;
        auto receive = [](const MessageView& m, void* ptr) {
            auto& session = NetSession::Get();
            CHECK(m.Type == Notice::Request && m.Id == Action && m.Sender == session.LocalId());
            CHECK(m.Object == Key && Body(m) == "take" && session.Tick() == 1);
            static_cast<std::vector<uint64_t>*>(ptr)->push_back(m.Sequence);
            CHECK(session.Publish(Key,Shared,"taken",5));
        };
        CHECK(net.On(Action,receive,&handled) && !net.On(Action,receive,&handled));
        CHECK(net.Send(Action,"take",4,0,Key,17));
        CHECK(!net.Send(Action,"take",4,0,Key,17) && !net.Send(Action,"take",4,0,Key,16));
        CHECK(handled.empty());
        net.FixedStep();
        net.SyncScene(scene);
        CHECK(handled.size() == 1 && handled.front() == 17);
        MessageView m{};
        while (net.Poll(m)) CHECK(m.Type != Notice::Field && m.Type != Notice::Request);
        net.FixedStep();
        CHECK(net.Poll(m) && m.Type == Notice::Field && m.Id == Shared && m.Object == Key && Body(m) == "taken");
        CHECK(!net.Poll(m));
        CHECK(net.Despawn(Key) && !net.Despawn(Key));
        net.FixedStep();
        CHECK(net.Poll(m) && m.Type == Notice::Removed && !m.Id && m.Object == Key);
        const auto epoch = net.SceneEpoch();
        const auto generation = net.SessionGeneration();
        CHECK(generation && net.RetainsPlayer(owner) && !net.RetainsPlayer(0) && !net.CanResume());
        CHECK(net.Send(Action,"take",4,0,Key,18) && net.NextScene());
        net.FixedStep();
        CHECK(net.SceneEpoch() == epoch+1 && !net.Ready(owner) && handled.size() == 1);
        CHECK(net.SessionGeneration() == generation && net.RetainsPlayer(owner));
        CHECK(net.Poll(m) && m.Type == Notice::Scene && m.Object == epoch+1 && !net.Poll(m));
        net.ResetBindings();
        net.Leave();
        CHECK(!net.Port() && !net.PlayerCount() && !net.Tick() && !net.Poll(m));
        CHECK(!net.SessionGeneration() && !net.RetainsPlayer(owner));
        CHECK(net.Operation(started) == OperationState::Succeeded);
        const auto restart = net.Host(port,1);
        CHECK(restart && net.Operation(restart) == OperationState::Succeeded && net.Port() == port);
        CHECK(net.SetReady(true));
        net.Pump();
        for(const auto rule : {SlowAction,BoundedAction})
        {
            CHECK(net.Send(rule,"take",4,0,Key,1));
            CHECK(!net.Send(rule,"take",4,0,Key,2));
        }
        CHECK(std::string(net.Status()).find("\"throttled\":2")!=std::string::npos);
        net.FixedStep();
        int delivered=0;
        while(net.Poll(m)) if(m.Type==Notice::Request)
        {
            CHECK(m.Sequence==1 && (m.Id==SlowAction || m.Id==BoundedAction));
            ++delivered;
        }
        CHECK(delivered==2);
        // The legacy, unmetered reliable queue can exceed the normal
        // priority watermark without losing an accepted request.
        const std::string bulk(60000,'v');
        for(unsigned i=1;i<=14;++i) CHECK(net.Send(BulkAction,bulk.data(),uint32_t(bulk.size()),0,Key,i));
        net.FixedStep();
        for(unsigned i=1;i<=14;++i)
            CHECK(net.Poll(m) && m.Id==BulkAction && m.Sequence==i && Body(m)==bulk);
        CHECK(!net.Poll(m));
        CHECK(net.SessionGeneration() && net.SessionGeneration() != generation);
    }

    // A different process defines the same schema in C++. It must interoperate
    // with the host's native template file, except for a deliberately changed limit.
    void Client(Scene& scene, uint16_t port, const std::string& mode)
    {
        auto& net = NetSession::Get();
        const auto authored = Pose(scene,Key).Location;
        const auto keyColor = Color(scene,Key), doorColor = Color(scene,Door);
        const float initialHealth=Health(scene);
        CHECK(keyColor!=doorColor);
        unsigned healthArrivals=0;
        CHECK(net.On(PrivateHealth,[](const MessageView& m,void* ref) {
            CHECK(m.Object==Key);
            if(m.Type==Notice::Field) {CHECK(m.Size==4); ++*static_cast<unsigned*>(ref);}
        },&healthArrivals));
        CHECK(net.Define(Action,"Vault.Action",MessageKind::Request,mode=="mismatch"?17:16));
        CHECK(net.Define(Result,"Vault.Result",MessageKind::Event,64));
        CHECK(net.Define(Shared,"Vault.State",MessageKind::Field,32));
        CHECK(net.Define(Inventory,"Vault.Inventory",MessageKind::Field,16));
        if (mode == "mismatch")
        {
            const auto cancel = net.Join(Loopback,port);
            CHECK(cancel && net.Operation(cancel) == OperationState::Pending);
            CHECK(net.Cancel(cancel) && !net.Cancel(cancel));
            CHECK(net.Operation(cancel) == OperationState::Cancelled && net.State() == Phase::Offline);
            net.Pump();
            CHECK(!net.LocalId() && !net.PlayerCount() && net.Operation(cancel) == OperationState::Cancelled);
        }

        const auto op = net.Join(Loopback,port);
        CHECK(op && net.Operation(op) == OperationState::Pending);
        Until(scene,[&] { return net.Operation(op) != OperationState::Pending; });
        CHECK(!net.Cancel(op));
        if (mode != "guest")
        {
            CHECK(net.Operation(op) == OperationState::Failed && net.State() == Phase::Failed);
            CHECK(std::string(net.Error()) == (mode=="mismatch"?"version mismatch":"room full"));
            CHECK(std::string(net.ErrorCode()) == (mode=="mismatch"?"version_mismatch":"room_full"));
            CHECK(net.CanRetry()==(mode=="full"));
            CHECK(!net.LocalId() && !net.PlayerCount() && !net.IsAuthority());
            return;
        }

        CHECK(net.Operation(op) == OperationState::Succeeded && net.GetRole() == Role::Client);
        CHECK(net.FieldNegotiated(PrivateHealth) && net.FieldNegotiated(Tint));
        CHECK(!net.SetFieldOptional(PrivateHealth,false) && !net.FieldNegotiated(SlowAction));
        CHECK(net.PlayerCount() == 2 && net.LocalId() && !net.IsAuthority());
        CHECK(!net.Send(Result,"won",3) && !net.Send(Inventory,"key",3));
        CHECK(!net.Send(Action,"take",4,0,Key) && !net.NextScene() && !net.Kick(net.PlayerAt(0)));
        CHECK(!net.Publish(Key,Shared,"won",3) && !net.Despawn(Key));
        CHECK(!net.Spawn(scene,Door) && !net.TransferOwner(scene,Door,net.LocalId()));
        CHECK(!net.Define(5000,"Late.Rule",MessageKind::Field,32));
        CHECK(net.SetReady(true));

        const auto closed = Pose(scene,Door).Location;
        bool shared=false, granted=false, revoked=false, removed=false, completed=false, pause=false, limited=false;
        uint64_t baselineCount=0, clone=0;
        auto clonePresent=[&] {
            if(!clone) return false;
            auto entity=scene.GetEntityByUUID(clone);
            return entity && entity.HasComponent<MeshRendererComponent>() &&
                entity.GetComponent<NetworkIdentityComponent>().Owner==net.PlayerAt(0) &&
                glm::distance(Pose(scene,clone).Location,closed)<0.001f;
        };
        auto collect = [&] {
            MessageView m{};
            while (net.Poll(m))
            {
                if (m.Type==Notice::Field)
                {
                    if(m.Object==Door && m.Id==Shared)
                    {
                        const auto id=std::stoull(Body(m));
                        CHECK(id && id!=Door && (!clone || clone==id));
                        clone=id;
                        continue;
                    }
                    if(m.Object<Key && m.Id==Shared)
                    {
                        CHECK(m.Object==++baselineCount && Body(m)=="sealed");
                        continue;
                    }
                    CHECK(m.Object==Key && !m.Sender);
                    if (m.Id==Shared) { CHECK(!shared && Body(m)=="sealed"); shared=true; }
                    else { CHECK(m.Id==Inventory && !granted && Body(m)=="key"); granted=true; }
                }
                else if (m.Type==Notice::RateLimited)
                {
                    CHECK(!limited && m.Id==SlowAction && m.Object==Key && m.Sequence==40 && !m.Size);
                    limited=true;
                }
                else if (m.Type==Notice::Removed)
                {
                    CHECK(m.Object==Key);
                    if (m.Id==Inventory) { CHECK(granted && !revoked); revoked=true; }
                    else { CHECK(!m.Id && !removed); removed=true; }
                }
                else if (m.Type==Notice::Event)
                {
                    if(m.Id==Result && Body(m)=="pause")
                    {
                        CHECK(!pause && !granted);
                        pause=true;
                        continue;
                    }
                    CHECK(!completed && m.Id==Result && Body(m)=="complete");
                    CHECK(granted && revoked && removed);
                    completed=true;
                }
            }
        };
        // The key is moved to the door before this client joins. Both the
        // authoritative transform and the shared field must arrive unprompted.
        Until(scene,[&] {
            collect();
            return shared && clonePresent() && Color(scene,Key)==doorColor && Color(scene,clone)==keyColor && net.State()==Phase::Playing && glm::distance(Pose(scene,Key).Location,closed)<0.001f;
        });
        CHECK(!granted && !revoked && !removed);
        CHECK(Health(scene)==initialHealth && !healthArrivals);
        CHECK(baselineCount==HistoryCount);
        // The host acknowledges receipt without handing the request to gameplay.
        // Disconnect in this window, then use the *same* sequence after resume.
        const auto player=net.LocalId();
        const auto beforeFirst=Clock::now();
        CHECK(net.Send(SlowAction,"take",4,0,Key,39));
        CHECK(net.Send(Action,"take",4,0,Key,41));
        Until(scene,[&] { collect(); return pause && healthArrivals && Health(scene)==initialHealth/2; });
        CHECK(healthArrivals==1);
        CHECK(glm::distance(Pose(scene,Key).Location,authored)<0.001f && Color(scene,Key)==doorColor);
        CHECK(net.Suspend() && !net.LocalId());
        CHECK(!scene.GetEntityByUUID(clone));
        CHECK(Health(scene)==initialHealth && Color(scene,Key)==keyColor);
        CHECK(glm::distance(Pose(scene,Key).Location,authored)<0.001f);
        shared=false;
        baselineCount=0;
        const auto resumed=net.Resume();
        CHECK(resumed!=0);
        Until(scene,[&] { collect(); return net.Operation(resumed)==OperationState::Succeeded && shared; });
        CHECK(net.LocalId()==player && baselineCount==HistoryCount && net.SetReady(true));
        CHECK(net.FieldNegotiated(PrivateHealth));
        Until(scene,[&] { collect(); return net.State()==Phase::Playing && clonePresent() && Color(scene,clone)==keyColor && healthArrivals==2; });
        CHECK(net.Send(SlowAction,"take",4,0,Key,40));
        CHECK(net.Send(Action,"take",4,0,Key,41));
        CHECK(net.Send(Action,"take",4,0,Key,41));
        CHECK(net.Send(Action,"open",4,0,Key,42));
        Until(scene,[&] {
            collect();
            return completed && !scene.GetEntityByUUID(clone) && Health(scene)==initialHealth && Color(scene,Key)==keyColor && glm::distance(Pose(scene,Key).Location,authored)<0.001f;
        });
        // A slow CI worker may legitimately replenish a full token.
        CHECK(limited || Clock::now()-beforeFirst>=1s);
        if(limited) std::printf("RateLimited received after resuming the same seat\n");
        net.Leave();
        CHECK(net.GetRole()==Role::Offline && net.Operation(op)==OperationState::Succeeded);
    }

    struct Child
    {
        HANDLE Process = nullptr;
        explicit Child(const fs::path& root, const std::wstring& mode, uint16_t port)
        {
            std::wstring exe(32768,L'\0');
            const DWORD size=GetModuleFileNameW(nullptr,exe.data(),DWORD(exe.size()));
            CHECK(size && size<exe.size());
            exe.resize(size);
            auto command=L"\"" + exe + L"\" --client " + mode + L" " + std::to_wstring(port);
            STARTUPINFOW info{};
            info.cb=sizeof(info);
            info.dwFlags=STARTF_USESHOWWINDOW;
            info.wShowWindow=SW_HIDE;
            PROCESS_INFORMATION child{};
            CHECK(CreateProcessW(exe.c_str(),command.data(),nullptr,nullptr,FALSE,CREATE_NO_WINDOW,
                                 nullptr,root.c_str(),&info,&child));
            CloseHandle(child.hThread);
            Process=child.hProcess;
        }
        Child(const Child&)=delete;
        Child& operator=(const Child&)=delete;
        ~Child()
        {
            if (WaitForSingleObject(Process,0)==WAIT_TIMEOUT)
            {
                TerminateProcess(Process,1);
                WaitForSingleObject(Process,5000);
            }
            CloseHandle(Process);
        }
        bool Finished() const
        {
            if (WaitForSingleObject(Process,0)==WAIT_TIMEOUT) return false;
            DWORD code=0;
            CHECK(GetExitCodeProcess(Process,&code));
            if (code) throw std::runtime_error("session client failed with code "+std::to_string(code));
            return true;
        }
    };

    void Host(Scene& scene, const fs::path& root)
    {
        auto& net=NetSession::Get();
        const auto schema=root/"templates/network/native";
        CHECK(fs::is_regular_file(schema/"network.protocol.json"));
        CHECK(net.ConfigureProject(schema.u8string().c_str()));
        LocalChecks(scene);
        for (auto mode : {L"mismatch",L"full"})
        {
            Child rejected(root,mode,net.Port());
            Until(scene,[&] { CHECK(net.PlayerCount()==1); return rejected.Finished(); },25s);
        }
        net.Leave();
        CHECK(net.Operation(net.Host(0,2))==OperationState::Succeeded);
        CHECK(net.SetReady(true));
        Pose(scene,Key).SetLocation(Pose(scene,Door).Location);
        CHECK(!net.Spawn(scene,Door,net.LocalId()+1));
        const auto clone=net.Spawn(scene,Door);
        CHECK(clone && clone!=Door && net.TransferOwner(scene,clone,net.LocalId()));
        Color(scene,clone)=Color(scene,Key);
        Color(scene,Key)=Color(scene,Door);
        Health(scene)/=2;
        CHECK(!net.Publish(Key,Tint,&Color(scene,Key),sizeof(glm::vec4)));
        const auto cloneId=std::to_string(clone);
        CHECK(net.Publish(Door,Shared,cloneId.data(),uint32_t(cloneId.size())));
        // The key's history crosses the 1024-message transport queue boundary.
        for(uint64_t record=1;record<=HistoryCount;++record)
        {
            CHECK(net.Publish(record,Shared,"sealed",6));
            if(record%256==0)
            {
                net.FixedStep();
                MessageView local{};
                while(net.Poll(local)) CHECK(local.Type!=Notice::Error);
            }
        }
        CHECK(net.Publish(Key,Shared,"sealed",6));
        CHECK(net.Publish(Key,Inventory,"private",7,net.LocalId()));
        std::vector<uint64_t> slow;
        CHECK(net.On(SlowAction,[](const MessageView& message,void* context){
            CHECK(message.Type==Notice::Request && message.Object==Key && Body(message)=="take");
            static_cast<std::vector<uint64_t>*>(context)->push_back(message.Sequence);
        },&slow));
        Child guest(root,L"guest",net.Port());
        bool granted=false, opened=false;
        Until(scene,[&] {
            return net.PlayerCount()==2 && slow.size()==1 && std::string(net.Status()).find("\"id\":4101,")!=std::string::npos;
        });
        CHECK(slow.front()==39);
        const auto guestId=net.PlayerAt(1);
        // A reliable Hide must only retire the pose. Continue automatic
        // properties on the preplaced object, including owner-only health.
        scene.GetEntityByUUID(Key).GetComponent<NetworkIdentityComponent>().SyncTransform=false;
        CHECK(guestId && net.TransferOwner(scene,Key,guestId));
        CHECK(net.FieldNegotiated(PrivateHealth,guestId) && !net.FieldNegotiated(PrivateHealth,net.LocalId()));
        CHECK(net.Send(Result,"pause",5,guestId));
        // Poll only after the abandoned request was revoked. Seeing it here
        // would let an already disconnected player mutate the authority.
        Until(scene,[&] { return net.PlayerCount()==1; });
        scene.GetEntityByUUID(Key).GetComponent<NetworkIdentityComponent>().SyncTransform=true;
        MessageView abandoned{};
        while(net.Poll(abandoned)) CHECK(abandoned.Type!=Notice::Request);
        Until(scene,[&] {
            MessageView m{};
            while (net.Poll(m))
            {
                if (m.Type!=Notice::Request) continue;
                CHECK(m.Id==Action && m.Object==Key && m.Sender==guestId && m.Sender!=net.LocalId());
                CHECK(net.Ready(m.Sender) && net.State()==Phase::Playing);
                if (Body(m)=="take")
                {
                    CHECK(!granted && m.Sequence==41);
                    CHECK(net.TransferOwner(scene,Key,m.Sender));
                    CHECK(net.Publish(Key,Inventory,"key",3,m.Sender));
                    granted=true;
                }
                else
                {
                    CHECK(Body(m)=="open" && granted && !opened && m.Sequence==42);
                    CHECK(net.TransferOwner(scene,Key,net.LocalId()));
                    CHECK(net.Publish(Key,Inventory,"private",7,net.LocalId()));
                    CHECK(net.Despawn(Key) && !net.Despawn(Key));
                    CHECK(net.Despawn(clone) && !net.Despawn(clone));
                    CHECK(net.Send(Result,"complete",8,m.Sender));
                    opened=true;
                }
            }
            return guest.Finished() && net.PlayerCount()==1;
        },35s);
        CHECK(granted && opened);
        CHECK(net.On(SlowAction,nullptr,nullptr));
        net.Leave();
        // Keep the same process, port, scene and DLL for a hundred rounds.
        // The next session must see no stale events, fields, clones or player IDs.
        DWORD initialHandles=0, finalHandles=0;
        uint16_t reusedPort=0;
        for(unsigned cycle=0;cycle<100;++cycle)
        {
            CHECK(net.ConfigureTransport(PathPolicy::Direct));
            CHECK(net.Operation(net.Host(reusedPort,2))==OperationState::Succeeded);
            CHECK(!net.ConfigureTransport(PathPolicy::Relay));
            if(!reusedPort) reusedPort=net.Port();
            CHECK(net.Port()==reusedPort && net.LocalId()==1 && net.PlayerCount()==1 && !net.Tick());
            CHECK(net.SetReady(true));
            net.Pump();
            const auto replica=net.Spawn(scene,Door,net.LocalId());
            CHECK(replica && scene.GetEntityByUUID(replica));
            CHECK(net.Publish(replica,Shared,"open",4));
            net.FixedStep();
            net.SyncScene(scene);
            CHECK(net.NextScene() && net.SceneEpoch()==2 && !scene.GetEntityByUUID(replica));
            net.Leave();
            MessageView empty{};
            CHECK(!net.Port() && !net.PlayerCount() && !net.Poll(empty));
            if(cycle==4) CHECK(GetProcessHandleCount(GetCurrentProcess(),&initialHandles));
        }
        CHECK(GetProcessHandleCount(GetCurrentProcess(),&finalHandles));
        std::printf("100 lifecycle cycles, handles after warm-up %lu, final %lu\n",initialHandles,finalHandles);
        CHECK(finalHandles<=initialHandles+4);
        CHECK(!net.Define(Action,"Vault.Duplicate",MessageKind::Request,16));
        const auto conflict=net.Host(0);
        CHECK(conflict && net.Operation(conflict)==OperationState::Failed);
        CHECK(std::string(net.Error()).find("duplicate")!=std::string::npos);
    }
}

int main(int argc,char** argv)
{
    using namespace World;
    try
    {
        Log::Init();
        EngineEnvironment::SetHostMode(EngineHostMode::Headless);
        const bool child=argc==4 && std::string(argv[1])=="--client";
        const auto root=!child && argc>1?std::filesystem::absolute(argv[1]):std::filesystem::current_path();
        auto project=root/"templates/project-example";
        if (!std::filesystem::exists(project)) project=root/"projects/default";
        CHECK(PhysicsSettings::LoadFromProject(project) && PhysicsSettings::Get().FixedStepHz);
        WorldContext context;
        Level::LevelPackage package;
        std::string error;
        if (!package.Load(project/"assets/scenes/NetworkCoop.wlevel",&error)) throw std::runtime_error(error);
        auto scene=package.Instantiate(context);
        CHECK(scene && scene->GetEntityByUUID(Key).HasComponent<NetworkIdentityComponent>());
        CHECK(glm::distance(Pose(*scene,Key).Location,Pose(*scene,Door).Location)>0.001f);
        BindProperties(*scene);
        if (child) Client(*scene,uint16_t(std::stoul(argv[3])),argv[2]);
        else Host(*scene,root);
        Network::NetSession::Get().Shutdown();
        if (!child) std::printf("NetSession passed: NetworkCoop, protocol, cancellation, port reuse, RPC, privacy, despawn, typed ECS fields, revoke and restore\n");
        return 0;
    }
    catch (const std::exception& e)
    {
        std::fprintf(stderr,"NetSession failed: %s\n",e.what());
        Network::NetSession::Get().Shutdown();
        return failureLine;
    }
}
