// A load client runs one genuine GameApp and NetSession per process. Only the
// two visible player roles run full Runtime instances in RunMultiplayer.py.
#include "World/Core/EngineHostMode.h"
#include "World/Core/Log.h"
#include "World/Gameplay/Runtime/GameApp.h"
#include "World/Network/NetSession.h"
#include <chrono>
#include <charconv>
#include <filesystem>
#include <iostream>
#include <thread>
#include <string>

int main(int argc,char** argv)
{
    using namespace World;
    using namespace World::Network;
    using namespace std::chrono_literals;
    using Clock=std::chrono::steady_clock;
    if(argc<5) return 2;
    auto parse=[](const char* value,uint32_t limit) {
        uint32_t result=0;
        const std::string_view text(value);
        const auto end=text.data()+text.size();
        auto parsed=std::from_chars(text.data(),end,result);
        return parsed.ec==std::errc{} && parsed.ptr==end && result<=limit?result:0u;
    };
    const auto hz=parse(argv[2],1000), duration=parse(argv[3],86400);
    if(!hz || !duration) return 2;
    Log::Init();
    EngineEnvironment::SetHostMode(EngineHostMode::Headless);
    Gameplay::GameAppDesc desc;
    desc.ProjectId=argv[1];
    desc.FixedStepHz=hz;
    Gameplay::GameApp::Create(desc);
    auto& app=Gameplay::GameApp::Get();
    auto& net=NetSession::Get();
    const bool ok=net.Define(4101,"Vault.Action",MessageKind::Request,16) &&
        net.Define(4102,"Vault.Result",MessageKind::Event,64) &&
        net.Define(4103,"Vault.State",MessageKind::Field,32) &&
        net.Define(4104,"Vault.Inventory",MessageKind::Field,16) &&
        net.StartArguments(argc,argv,false);
    bool opened=false,leaked=false,valid=ok;
    uint32_t sent=0,denied=0;
    const auto deadline=Clock::now()+std::chrono::seconds(duration)+120s;
    auto last=Clock::now(),next=last;
    while(valid && Clock::now()<deadline && !net.StopRequested())
    {
        const auto now=Clock::now();
        app.Tick(std::chrono::duration<float>(now-last).count());
        last=now;
        if(net.State()==Phase::Failed) { valid=false; break; }
        if(net.State()==Phase::Playing && now>=next)
        {
            if(!net.Send(4101,"take",4,0,996000000000000005ull)) { valid=false; break; }
            ++sent;
            next=now+200ms;
        }
        MessageView event{};
        while(net.Poll(event))
        {
            if(!event.Size) continue;
            std::string payload(reinterpret_cast<const char*>(event.Data),event.Size);
            if(event.Id==4103 && payload=="open") opened=true;
            if(event.Id==4104) leaked=true;
            if(event.Id==4102 && payload=="Spectators cannot interact.") ++denied;
        }
        std::this_thread::sleep_for(3ms);
    }
    valid=valid && net.StopRequested() && opened && !leaked && sent>=5 && denied+1>=sent;
    std::cout<<"load player="<<net.LocalId()<<" sent="<<sent<<" denied="<<denied
             <<" open="<<opened<<" private="<<leaked<<" error="<<net.Error()<<std::endl;
    Gameplay::GameApp::Shutdown();
    return valid?0:1;
}
