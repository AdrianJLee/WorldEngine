#include "World/Network/ServiceClient.h"
#include "World/Network/OnlineProvider.h"
#include "World/Script/Bindings/BindServicesNetwork.h"
#include "World/Script/Runtime/ScriptScope.h"
#include "World/Script/Vm/LuauVm.h"
#include "World/Script/Vm/ScriptBindingContext.h"
#include "World/Utils/Paths.h"

#include <array>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <thread>
#include <map>
#include <vector>

namespace
{
    using namespace World;
    using namespace World::Network;
    using namespace std::chrono_literals;
    using Clock = std::chrono::steady_clock;

    void Require(bool condition, const std::string& message)
    {
        if (!condition) throw std::runtime_error(message);
    }

    struct Probe
    {
        std::thread::id Owner = std::this_thread::get_id();
        std::vector<std::string> Messages;
        std::vector<bool> Binary;
        std::string Body;
        std::string Chunks;
        int Opens = 0, Retries = 0, Progress = 0, Finished = 0;
        ServiceError Error = ServiceError::None;
        uint32_t Status = 0;
        uint64_t Received = 0;
        static void Receive(const ServiceEvent& e, void* context)
        {
            auto& p = *static_cast<Probe*>(context);
            Require(p.Owner == std::this_thread::get_id(), "callback ran off owner thread");
            Require(!p.Finished && e.Received >= p.Received, "event after terminal or non-monotonic progress");
            p.Received = e.Received;
            p.Status = e.Status;
            switch (e.Notice)
            {
                case ServiceNotice::Progress: ++p.Progress; break;
                case ServiceNotice::Open: ++p.Opens; break;
                case ServiceNotice::Message:
                    p.Messages.emplace_back(e.Data, e.Size);
                    p.Binary.push_back(e.Binary);
                    break;
                case ServiceNotice::Chunk: p.Chunks.append(e.Data, e.Size); break;
                case ServiceNotice::Reconnecting: ++p.Retries; break;
                case ServiceNotice::Finished:
                    ++p.Finished;
                    p.Error = e.Error;
                    p.Body.assign(e.Data, e.Size);
                    Require(e.State == (e.Error == ServiceError::None ? OperationState::Succeeded :
                        e.Error == ServiceError::Cancelled ? OperationState::Cancelled : OperationState::Failed), "bad terminal state");
                    break;
            }
        }
    };

    ServiceRequest Request(const char* service, const char* target, ServiceKind kind = ServiceKind::Http,
                           const std::string& payload = {})
    {
        ServiceRequest r;
        r.Service = service;
        r.Target = target;
        r.Kind = kind;
        if (!payload.empty())
        {
            r.Data = payload.data();
            r.Size = static_cast<uint32_t>(payload.size());
        }
        return r;
    }

    NetOperation Start(ServiceClient& client, const ServiceRequest& r, Probe& p)
    {
        auto id = client.Start(r, Probe::Receive, &p);
        Require(id != 0, std::string("start ") + r.Service + " failed: " + ServiceErrorName(client.LastError()));
        return id;
    }

    template<class Predicate>
    void Until(ServiceClient& client, Predicate predicate)
    {
        const auto end = Clock::now() + 7s;
        while (!predicate() && Clock::now() < end)
        {
            client.Pump();
            std::this_thread::sleep_for(1ms);
        }
        Require(predicate(), "timed out waiting for service event");
    }

    Probe Complete(ServiceClient& client, const ServiceRequest& request, ServiceError expected)
    {
        Probe p;
        const auto id = Start(client, request, p);
        Until(client, [&] { return p.Finished; });
        Require(!client.Cancel(id) && !client.Close(id), "retired operation still active");
        Require(p.Finished == 1 && p.Error == expected,
            std::string(request.Service) + (request.Target ? request.Target : "") + " expected " + ServiceErrorName(expected) +
            ", got " + ServiceErrorName(p.Error) + " HTTP " + std::to_string(p.Status));
        return p;
    }

    void TestNative(const std::string& asset)
    {
        ServiceClient client;
        Probe rejected;
        const auto reject = [&](const ServiceRequest& r, ServiceError expected) {
            Require(!client.Start(r, Probe::Receive, &rejected) && client.LastError() == expected, "policy failed to reject");
        };
        reject(Request("unknown", "/"), ServiceError::Denied);
        reject(Request("web", "//otherhost"), ServiceError::Denied);
        reject(Request("web", "/../private"), ServiceError::Denied);
        reject(Request("web", "/%2e%2e/private"), ServiceError::Denied);
        reject(Request("web", nullptr, ServiceKind::Stream), ServiceError::Denied);
        auto spoof = Request("web", "/asset");
        spoof.Headers = "X-Test: World\r\nHost: forbidden";
        reject(spoof, ServiceError::Denied);
        reject(Request("online", "Guest", ServiceKind::Online, "[]"), ServiceError::Invalid);
        reject(Request("plainremote", "Guest", ServiceKind::Online, "{}"), ServiceError::Denied);
        reject(Request("udp", nullptr, ServiceKind::Datagram, std::string(129, 'x')), ServiceError::TooLarge);

        auto get = Complete(client, Request("web", "/asset"), ServiceError::None);
        Require(get.Body == asset && get.Progress > 0 && get.Received == asset.size() && get.Status == 200, "asset body mismatch");
        const std::string binary("A\0B", 3);
        auto post = Request("web", "/echo?format=raw", ServiceKind::Http, binary);
        post.Method = "POST";
        post.Headers = "X-Test: World\r\nContent-Type: application/octet-stream";
        Require(Complete(client, post, ServiceError::None).Body == binary, "binary HTTP echo mismatch");
        Require(Complete(client, Request("web", "/redirect"), ServiceError::HttpStatus).Status == 302, "redirect escaped");
        Complete(client, Request("web", "/partial"), ServiceError::Disconnected);
        Complete(client, Request("web", "/large"), ServiceError::TooLarge);
        auto stream = Request("web", "/large");
        stream.StreamResponse = true;
        auto download = Complete(client, stream, ServiceError::None);
        std::string expected;
        for (int i = 0; i < 64; ++i) expected += asset;
        Require(download.Chunks == expected && download.Body.empty(), "chunk download mismatch");
        Complete(client, Request("badcert", "/asset"), ServiceError::Certificate);
        Complete(client, Request("badwss", "/ws", ServiceKind::WebSocket), ServiceError::Certificate);

        auto slow = Request("web", "/slow");
        slow.TimeoutMs = 150;
        Complete(client, slow, ServiceError::Timeout);
        slow.TimeoutMs = 0;
        std::array<Probe, 8> stress;
        std::array<NetOperation, 8> ids{};
        const auto before = Clock::now();
        for (size_t i = 0; i < ids.size(); ++i) ids[i] = Start(client, slow, stress[i]);
        reject(slow, ServiceError::Busy);
        int steps = 0;
        while (Clock::now() - before < 120ms)
        {
            client.Pump();
            ++steps;
            std::this_thread::sleep_for(1ms);
        }
        Require(steps > 2 && Clock::now() - before < 600ms, "slow service blocked owner thread");
        for (auto id : ids) Require(client.Cancel(id) && !client.Cancel(id), "duplicate cancellation accepted");
        for (auto& p : stress)
        {
            Until(client, [&] { return p.Finished; });
            Require(p.Finished == 1 && p.Error == ServiceError::Cancelled, "stress cancellation lost");
        }
        Require(!rejected.Finished, "synchronous rejection produced a callback");

        Probe ws;
        const auto w = Start(client, Request("ws", "/ws", ServiceKind::WebSocket, "subscribe"), ws);
        Until(client, [&] { return ws.Messages.size() >= 2 || ws.Finished; });
        Require(ws.Opens == 1 && ws.Messages == std::vector<std::string>{"push", "subscribe"} &&
            !ws.Binary[0] && !ws.Binary[1], std::string("WS push/subscribe failed: ") + ServiceErrorName(ws.Error));
        Require(client.Send(w, binary.data(), 3, true), "WS send");
        Until(client, [&] { return ws.Messages.size() >= 3 || ws.Finished; });
        Require(ws.Messages.back() == binary && ws.Binary.back(), "WS binary echo");
        Require(client.Close(w) && !client.Close(w), "WS duplicate close");
        Until(client, [&] { return ws.Finished; });
        Require(ws.Error == ServiceError::None, "local close was not clean");
        Complete(client, Request("ws", "/ws-limit", ServiceKind::WebSocket), ServiceError::TooLarge);
        auto idle = Request("ws", "/ws-idle", ServiceKind::WebSocket);
        idle.TimeoutMs = 250;
        Complete(client, idle, ServiceError::Timeout);
        auto retry = Complete(client, Request("retry", nullptr, ServiceKind::WebSocket), ServiceError::Disconnected);
        Require(retry.Retries == 2 && retry.Opens == 3, "incorrect WS reconnect budget");

        Probe tcp;
        const auto t = Start(client, Request("tcp", nullptr, ServiceKind::Stream, asset), tcp);
        Until(client, [&] { return tcp.Messages.size() >= 2 || tcp.Finished; });
        Require(tcp.Messages == std::vector<std::string>{asset, std::string("a\0b", 3)}, "TCP frame reassembly");
        Require(client.Close(t) && !client.Close(t), "TCP close");
        Until(client, [&] { return tcp.Finished; });
        Complete(client, Request("tcp", nullptr, ServiceKind::Stream, "broken"), ServiceError::Protocol);
        Complete(client, Request("tcp", nullptr, ServiceKind::Stream, "limit"), ServiceError::TooLarge);

        Probe udp;
        const auto u = Start(client, Request("udp", nullptr, ServiceKind::Datagram, binary), udp);
        Until(client, [&] { return udp.Messages.size() == 1 || udp.Finished; });
        Require(client.Send(u, nullptr, 0) && !client.Send(u, asset.data(), static_cast<uint32_t>(asset.size())), "UDP limits");
        Until(client, [&] { return udp.Messages.size() == 2 || udp.Finished; });
        Require(udp.Messages == std::vector<std::string>{binary, ""}, "UDP boundaries");
        Require(client.Close(u) && !client.Close(u), "UDP duplicate close");
        Until(client, [&] { return udp.Finished; });
        Complete(client, Request("udp", nullptr, ServiceKind::Datagram, "limit"), ServiceError::TooLarge);
        const auto guest = Complete(client, Request("online", "Guest", ServiceKind::Online, R"({"name":"test"})"), ServiceError::None);
        Require(guest.Body.find("fixture") != std::string::npos, "Online guest token missing");
        const auto join = Complete(client, Request("online", "JoinRoom", ServiceKind::Online, R"({"token":"fixture"})"), ServiceError::HttpStatus);
        Require(join.Status == 409 && join.Body.find("RoomFull") != std::string::npos, "Online failure response lost");
        Probe abandoned;
        Start(client, slow, abandoned);
        client.Shutdown();
        client.Pump();
        Require(!abandoned.Finished, "shutdown dispatched an old callback");
        std::cout << "native: asset, HTTP(S), WS(S), TCP, UDP, Online, policy and concurrency passed\n";
    }

    // Contract fixture only. No commercial SDK or account is required.
    struct Directory
    {
        std::map<NetOperation,std::string> Waiting;
        std::string Output;
        static bool Start(void* owner, NetOperation id, const char* method, const char* data, uint32_t size)
        {
            auto& self=*static_cast<Directory*>(owner);
            return std::string(method)=="Guest" && self.Waiting.emplace(id,std::string(data,size)).second;
        }
        static bool Poll(void* owner, NetOperation id, const char** data, uint32_t* size, uint32_t* status)
        {
            auto& self=*static_cast<Directory*>(owner);
            auto it=self.Waiting.find(id);
            if(it==self.Waiting.end()) return false;
            self.Output=std::move(it->second);
            self.Waiting.erase(it);
            *data=self.Output.data(); *size=uint32_t(self.Output.size()); *status=200;
            return true;
        }
        static void Cancel(void* owner, NetOperation id)
        {
            static_cast<Directory*>(owner)->Waiting.erase(id);
        }
    };

    void TestPlatform()
    {
        Directory dir;
        OnlineProviderV1 api{sizeof(OnlineProviderV1),2,&dir,Directory::Start,Directory::Poll,
                             Directory::Cancel,Identity,0};
        Require(!RegisterOnlineProvider("directory",api),"incompatible provider registered");
        api.Version=1;
        Require(RegisterOnlineProvider("directory",api) && !RegisterOnlineProvider("directory",api),
                "provider registration conflict");
        Require(OnlineCapabilities("directory")==Identity && !OnlineCapabilities("uninstalled"),"wrong capabilities");
        auto& session=NetSession::Get();
        Require(!session.UseRoomService("platform:directory") && !session.UseRoomService("platform:uninstalled") &&
                !session.UseRoomService("http://invalid") && std::string(session.RoomService())=="online",
                "incomplete provider must not replace room routing");
        auto roomApi=api;
        roomApi.Capabilities=Identity|Rooms|Signaling;
        Require(RegisterOnlineProvider("studio",roomApi) && session.UseRoomService("platform:studio"),
                "room provider selection");
        ServiceClient client;
        const std::string doc=R"({"name":"player-1"})";
        auto req=Request("platform:directory","Guest",ServiceKind::Online,doc);
        Probe pending;
        auto id=Start(client,req,pending);
        Require(!UnregisterOnlineProvider("directory",&dir),"unloaded during pending request");
        Require(client.Cancel(id),"cannot cancel platform request");
        client.Pump();
        Require(pending.Error==ServiceError::Cancelled && pending.Finished==1 && dir.Waiting.empty(),"SDK cancellation");
        Require(Complete(client,req,ServiceError::None).Body==doc,"provider result corrupted");
        req.Target="Invite";
        Require(!client.Start(req,Probe::Receive,&pending) && client.LastError()==ServiceError::Denied,
                "unsupported capability should not fall back");
        req.Target="Guest";
        LuauVm vm;
        std::string error;
        Require(vm.Init(&error),error);
        ScriptBindingContext bindings(vm);
        Require(RegisterServiceNetworkBindings(bindings,&error),error);
        struct Cleanup { ~Cleanup(){ ShutdownServiceNetwork(); } } cleanup;
        Require(vm.RunString(R"luau(
            received = nil
            assert(Online.Guest('{"name":"player-2"}',function(e)
                if e.done and e.ok then received = e.json.name end
            end) > 0)
        )luau","Platform.luau",&error),error);
        PumpServiceNetwork();
        std::string name;
        Require(vm.GetGlobal("received").AsString(&name) && name=="player-2","Luau provider callback");
        Require(session.UseRoomService("online") && UnregisterOnlineProvider("studio",&dir),
                "room provider shutdown");
        Start(client,req,pending);
        client.Shutdown();
        Require(dir.Waiting.empty() && UnregisterOnlineProvider("directory",&dir),"provider release");
        Require(!client.Start(req,Probe::Receive,&pending) && client.LastError()==ServiceError::Denied,
                "request after unload");
        std::cout<<"Native online provider contract, cancellation, Lua and unload passed\n";
    }

    void TestScript(const std::string& asset)
    {
        LuauVm vm;
        std::string error;
        Require(vm.Init(&error), error);
        ScriptBindingContext bindings(vm);
        Require(RegisterServiceNetworkBindings(bindings, &error), error);
        struct Cleanup { ~Cleanup() { ShutdownServiceNetwork(); } } cleanup;
        Require(vm.SetGlobal("asset", ScriptValue::String(asset)), "failed to publish asset");
        const auto run = [&](const std::string& source) {
            if (!vm.RunString(source, "ServiceTests.luau", &error)) throw std::runtime_error(error);
        };
        run(R"luau(
            done = 0
            failures = ""
            events = {}
            function check(value, label)
                if not value then failures ..= label .. " " end
            end
            function track(label, expected, inspect)
                return function(e)
                    if inspect then inspect(e) end
                    if not e.done then return end
                    check(e.event == "Finished" and not events[label], label .. "_twice")
                    check(e.error == expected and e.ok == (expected == "None"), label .. "=" .. e.error)
                    events[label] = true
                    done += 1
                end
            end
            assert(Http.Request("missing", {}, function() end) == 0 and Http.LastError() == "Denied")
            assert(Http.Request("web", {path="/asset"}, track("asset", "None", function(e)
                if e.done then check(e.data == asset and e.received == #asset and e.status == 200, "asset_data") end
            end)) > 0)
            assert(Http.Request("web", {path="/large"}, track("size", "TooLarge")) > 0)
            assert(Http.Request("web", {path="/slow", timeoutMs=180}, track("slow", "Timeout")) > 0)
            local cancel = Http.Request("web", {path="/slow"}, track("cancel", "Cancelled"))
            assert(cancel > 0 and Http.Cancel(cancel) and not Http.Cancel(cancel))
            assert(Http.Request("badcert", {path="/asset"}, track("certificate", "Certificate")) > 0)
            assert(WebSocket.Connect("badwss", {path="/ws"}, track("wss", "Certificate")) > 0)
            assert(WebSocket.Connect("ws", {path="/ws-close"}, track("disconnect", "Disconnected")) > 0)
            assert(WebSocket.Connect("ws", {path="/ws-limit"}, track("ws-limit", "TooLarge")) > 0)
            assert(WebSocket.Connect("ws", {path="/ws-idle",timeoutMs=250}, track("ws-idle", "Timeout")) > 0)
            local pushed = false
            assert(WebSocket.Connect("ws", {path="/ws"}, track("websocket", "None", function(e)
                if e.event == "Message" then
                    if not pushed then
                        check(e.data == "push" and not e.binary, "ws_push")
                        pushed = true
                        check(WebSocket.Send(e.id, "A\0B", true), "ws_send")
                    else
                        check(e.data == "A\0B" and e.binary, "ws_binary")
                        check(WebSocket.Close(e.id) and not WebSocket.Close(e.id), "ws_close")
                    end
                end
            end)) > 0)
            local frames = 0
            assert(Stream.Connect("tcp", {data=asset}, track("stream", "None", function(e)
                if e.event == "Message" then
                    frames += 1
                    if frames == 1 then check(e.data == asset, "tcp_first")
                    else
                        check(e.data == "a\0b" and frames == 2, "tcp_second")
                        check(Stream.Close(e.id) and not Stream.Close(e.id), "tcp_close")
                    end
                end
            end)) > 0)
            assert(Stream.Connect("tcp", {data="broken"}, track("broken", "Protocol")) > 0)
            assert(Datagram.Open("udp", {data="A\0B"}, track("datagram", "None", function(e)
                if e.event == "Message" then
                    check(e.data == "A\0B" and e.binary, "udp_binary")
                    check(Datagram.Close(e.id) and not Datagram.Close(e.id), "udp_close")
                end
            end)) > 0)
            assert(Online.Guest('{"name":"test"}', track("guest", "None", function(e)
                if e.done then check(e.json and e.json.token == "fixture" and e.json.playerId == 42, "guest_json") end
            end)) > 0)
            assert(Online.JoinRoom('{"token":"fixture"}', track("join", "HttpStatus", function(e)
                if e.done then check(e.status == 409 and e.json and e.json.error == "RoomFull", "join_json") end
            end)) > 0)
            assert(not Online.RegisterServer and not Online.Heartbeat and not Online.Admit)
        )luau");
        const auto deadline = Clock::now() + 8s;
        double count = 0;
        while (Clock::now() < deadline && count < 15)
        {
            PumpServiceNetwork();
            vm.GetGlobal("done").AsNumber(&count);
            std::this_thread::sleep_for(1ms);
        }
        std::string failures;
        vm.GetGlobal("failures").AsString(&failures);
        Require(count == 15 && failures.empty(), "Luau completed " + std::to_string(count) + "/15: " + failures);

        // Start under a real script owner, dispose after I/O has had time to
        // complete but before pumping. A replacement scope must see no old data.
        const auto scope = ScriptScopeManager::PrepareScopeForReload(nullptr, "systems/network.luau", false);
        {
            ScriptScopeManager::LoadingScopeGuard guard(scope, "systems/network.luau");
            run(R"luau(
                stale = 0
                assert(Http.Request("web", {path="/asset"}, function(e) stale += 1 end) > 0)
                assert(Http.Request("web", {path="/slow"}, function(e) stale += 1 end) > 0)
            )luau");
        }
        std::this_thread::sleep_for(100ms);
        const auto replacement = ScriptScopeManager::PrepareScopeForReload(nullptr, "systems/network.luau", false);
        Require(scope && replacement && scope != replacement, "scope replacement failed");
        const auto until = Clock::now() + 900ms;
        while (Clock::now() < until)
        {
            PumpServiceNetwork();
            std::this_thread::sleep_for(2ms);
        }
        ScriptScopeManager::DisposeScope(nullptr, replacement);
        run("assert(stale == 0 and done == 15 and failures == '')");
        std::cout << "Luau: 15 terminal outcomes and scope disposal passed\n";
    }
}

int main(int argc, char** argv)
{
    try
    {
        Require(argc == 2, "expected fixture project directory");
        if(std::string(argv[1])=="--platform") { TestPlatform(); return 0; }
        World::Paths::SetProjectDirOverride(std::filesystem::path(argv[1]));
        std::ifstream file(World::Paths::ProjectFile("payload.bin"), std::ios::binary);
        const std::string asset((std::istreambuf_iterator<char>(file)), {});
        Require(asset.size() > 128, "expected a real project script as payload");
        TestNative(asset);
        TestScript(asset);
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << "service regression: " << error.what() << '\n';
        return 1;
    }
}
