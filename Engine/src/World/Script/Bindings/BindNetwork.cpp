#include "World/Script/Bindings/BindNetwork.h"
#include "World/Script/Bindings/BindServicesNetwork.h"
#include "World/Script/Bindings/BindSimulation.h"
#include "World/Network/NetSession.h"
#include "World/Script/Runtime/ScriptScope.h"
#include "World/Script/Runtime/ScriptEngine.h"
#include "World/Script/Vm/LuauVm.h"
#include "World/Script/Vm/ScriptRef.h"
#include "World/Script/Vm/ScriptValue.h"
#include "World/Core/Log.h"
#include <charconv>
#include <cmath>
#include <map>
#include <stdexcept>

namespace World
{
    namespace
    {
        using namespace Network;
        using Value = ScriptValue;
        using Arg = ScriptServiceArgType;
        struct Subscription { ScriptFunctionRef Callback; ScriptScopeId Scope; std::string Path; };
        std::map<uint32_t,Subscription> handlers;

        struct Args
        {
            const Value* Data;
            std::size_t Count;
            const Value& at(std::size_t i) const
            {
                if(i>=Count) throw std::invalid_argument("Net: missing argument");
                return Data[i];
            }
            std::string text(std::size_t i) const
            {
                std::string result;
                if(!at(i).AsString(&result)) throw std::invalid_argument("Net: expected string");
                return result;
            }
            uint32_t number(std::size_t i,uint32_t fallback=0,uint32_t max=UINT32_MAX) const
            {
                if(i>=Count || Data[i].IsNil()) return fallback;
                double n=0;
                if(!at(i).AsNumber(&n) || !std::isfinite(n) || n<0 || n>max || std::floor(n)!=n)
                    throw std::invalid_argument("Net: integer outside allowed range");
                return uint32_t(n);
            }
            bool boolean(std::size_t i,bool fallback=false) const
            {
                if(i>=Count || Data[i].IsNil()) return fallback;
                bool b=false;
                if(!at(i).AsBool(&b)) throw std::invalid_argument("Net: expected boolean");
                return b;
            }
            uint64_t object(std::size_t i) const
            {
                if(i>=Count || Data[i].IsNil()) return 0;
                auto value=text(i);
                uint64_t result=0;
                auto end=value.data()+value.size();
                auto parsed=std::from_chars(value.data(),end,result);
                if(parsed.ec!=std::errc{} || parsed.ptr!=end) throw std::invalid_argument("Net: expected decimal object id");
                return result;
            }
        };
        Value ToTable(const MessageView& event)
        {
            constexpr const char* names[]={"connected","members","request","event","field","removed","scene","disconnected","error","rateLimited"};
            auto table=ScriptEngine::GetState().CreateTable();
            table.SetField("kind",Value::String(names[unsigned(event.Type)]));
            table.SetField("id",Value::Number(event.Id));
            table.SetField("sender",Value::Number(event.Sender));
            table.SetField("object",Value::String(std::to_string(event.Object)));
            table.SetField("sequence",Value::String(std::to_string(event.Sequence)));
            table.SetField("data",Value::String(event.Size?std::string(reinterpret_cast<const char*>(event.Data),event.Size):""));
            return table.ToValue();
        }
        void Unsubscribe(uint64_t id)
        {
            if(handlers.erase(uint32_t(id))) NetSession::Get().On(uint32_t(id),nullptr,nullptr);
        }
        void Dispatch(const MessageView& message,void*)
        {
            auto it=handlers.find(message.Id);
            if(it==handlers.end()) return;
            const auto owner=it->second;
            if(owner.Scope && !ScriptScopeManager::IsScopeAlive(owner.Scope)) { Unsubscribe(message.Id); return; }
            ScriptScopeManager::CallbackScopeGuard guard(owner.Scope,owner.Path);
            auto arg=ToTable(message);
            std::string error;
            if(!owner.Callback.Call(&arg,1,nullptr,&error)) WLD_CORE_ERROR("[Net] callback {0}: {1}",message.Id,error);
        }
        Value OperationTable(NetOperation op)
        {
            if(!op) return Value::Nil();
            auto table=ScriptEngine::GetState().CreateTable();
            table.SetField("id",Value::Number(double(op)));
            auto& binding=ScriptEngine::GetBindingContext();
            table.SetField("Cancel",binding.CreateFunction("NetOperation.Cancel",[op](const Value*,size_t){
                return Value::Boolean(NetSession::Get().Cancel(op));
            }));
            table.SetField("State",binding.CreateFunction("NetOperation.State",[op](const Value*,size_t){
                constexpr const char* names[]={"unknown","pending","succeeded","failed","cancelled"};
                return Value::String(names[unsigned(NetSession::Get().Operation(op))]);
            }));
            return table.ToValue();
        }
        Value Invoke(const std::string& key,Args a)
        {
            auto& net=NetSession::Get();
            if(key=="UseRoomService")
            {
                const auto name=a.text(0);
                return Value::Boolean(name.find('\0')==std::string::npos && net.UseRoomService(name.c_str()));
            }
            if(key=="RoomService") return Value::String(net.RoomService());
            if(key=="ConfigureTransport")
            {
                auto policy=a.text(0);
                auto preset=a.Count>1?a.text(1):"off";
                if(policy!="direct" && policy!="prefer" && policy!="relay")
                    throw std::invalid_argument("Net.ConfigureTransport: invalid path policy");
                if(preset!="off" && preset!="typical" && preset!="poor")
                    throw std::invalid_argument("Net.ConfigureTransport: invalid emulation preset");
                return Value::Boolean(net.ConfigureTransport(
                    policy=="direct"?PathPolicy::Direct:policy=="prefer"?PathPolicy::PreferDirect:PathPolicy::Relay,
                    preset=="off"?NetworkPreset::Off:preset=="typical"?NetworkPreset::Typical:NetworkPreset::Poor));
            }
            if(key=="Host")
            {
                auto bind=a.Count>2?a.text(2):"127.0.0.1";
                if(bind!="127.0.0.1" && bind!="0.0.0.0") throw std::invalid_argument("Net.Host: invalid bind address");
                return OperationTable(net.Host(uint16_t(a.number(0,27777,65535)),a.number(1,8,32),bind.c_str()));
            }
            if(key=="Join") return OperationTable(net.Join(a.text(0).c_str(),uint16_t(a.number(1,27777,65535))));
            if(key=="HostRoom" || key=="JoinRoom")
            {
                auto code=a.text(0),token=a.text(1);
                if(code.empty() || token.empty() || code.find('\0')!=std::string::npos ||
                   token.find('\0')!=std::string::npos || token.size()>512) return Value::Nil();
                return OperationTable(key=="HostRoom" ? net.HostRoom(code.c_str(),token.c_str(),a.number(2,8,32))
                    : net.JoinRoom(code.c_str(),token.c_str()));
            }
            if(key=="Suspend") return Value::Boolean(net.Suspend());
            if(key=="JoinTicket")
            {
                auto address=a.text(0),ticket=a.text(2);
                if(ticket.find('\0')!=std::string::npos || address.find('\0')!=std::string::npos) return Value::Nil();
                return OperationTable(net.JoinTicket(address.c_str(),uint16_t(a.number(1,0,65535)),ticket.c_str()));
            }
            if(key=="OnlinePlayer") return Value::String(net.OnlinePlayer(a.number(0)));
            if(key=="Resume") return OperationTable(net.Resume());
            if(key=="Leave") { net.Leave(); return Value::Nil(); }
            if(key=="SetReady") return Value::Boolean(net.SetReady(a.boolean(0)));
            if(key=="Kick") return Value::Boolean(net.Kick(a.number(0)));
            if(key=="Discover") return Value::Boolean(net.Discover());
            if(key=="NextRoom") { auto room=net.NextRoom(); return room?Value::String(room):Value::Nil(); }
            if(key=="Status") return Value::String(net.Status());
            if(key=="Error") return Value::String(net.Error());
            if(key=="ErrorCode") return Value::String(net.ErrorCode());
            if(key=="CanRetry") return Value::Boolean(net.CanRetry());
            if(key=="IsAuthority") return Value::Boolean(net.IsAuthority());
            if(key=="CanHost") return Value::Boolean(net.CanHost());
            if(key=="LocalId") return Value::Number(net.LocalId());
            if(key=="SessionGeneration") return Value::Number(double(net.SessionGeneration()));
            if(key=="CanResume") return Value::Boolean(net.CanResume());
            if(key=="RetainsPlayer") return Value::Boolean(net.RetainsPlayer(a.number(0)));
            if(key=="Tick") return Value::Number(double(net.Tick()));
            if(key=="NextScene") return Value::Boolean(net.NextScene());
            if(key=="Travel")
            {
                const auto level=a.text(0);
                return Value::Boolean(level.find('\0')==std::string::npos && net.Travel(level.c_str()));
            }
            if(key=="Players")
            {
                auto list=ScriptEngine::GetState().CreateTable();
                for(uint32_t i=0;i<net.PlayerCount();++i)
                {
                    auto member=ScriptEngine::GetState().CreateTable();
                    auto player=net.PlayerAt(i);
                    member.SetField("id",Value::Number(player));
                    member.SetField("ready",Value::Boolean(net.Ready(player)));
                    list.SetArrayElement(i+1,member.ToValue());
                }
                return list.ToValue();
            }
            if(key=="SetMessagePolicy")
                return Value::Boolean(net.SetMessagePolicy(a.number(0),a.number(1),a.number(2),a.number(3,1)));
            if(key=="SetReplicationBudget") return Value::Boolean(net.SetReplicationBudget(a.number(0)));
            if(key=="SetFieldOptional") return Value::Boolean(net.SetFieldOptional(a.number(0),a.boolean(1,true)));
            if(key=="FieldNegotiated") return Value::Boolean(net.FieldNegotiated(a.number(0),a.number(1)));
            if(key=="BindField")
            {
                const auto path=a.text(1),type=a.text(2);
                if(path.find('\0')!=path.npos || type.find('\0')!=type.npos) return Value::Boolean(false);
                return Value::Boolean(net.BindField(a.number(0),path.c_str(),type.c_str(),a.boolean(3)));
            }
            if(key=="Define")
            {
                const auto kind=a.text(2);
                if(kind!="request" && kind!="event" && kind!="field") throw std::invalid_argument("Net.Define: invalid kind");
                const auto name=a.text(1);
                if(name.find('\0')!=std::string::npos) return Value::Boolean(false);
                return Value::Boolean(net.Define(a.number(0),name.c_str(),kind=="request"?MessageKind::Request:
                    kind=="event"?MessageKind::Event:MessageKind::Field,a.number(3,1024),a.boolean(4)));
            }
            if(key=="On" || key=="OnRequired")
            {
                auto id=a.number(0);
                if(key=="On" && a.at(1).IsNil()) {Unsubscribe(id); return Value::Boolean(true);}
                ScriptFunctionRef callback;
                if(!a.at(1).AsFunction(&callback)) throw std::invalid_argument("Net.On: expected callback");
                const bool bound = key=="OnRequired" ? net.OnRequired(id,Dispatch,nullptr) : net.On(id,Dispatch,nullptr);
                if(!bound) return Value::Boolean(false);
                handlers[id]={callback,ScriptScopeManager::CurrentLoadingScope(),ScriptScopeManager::CurrentLoadingPath()};
                ScriptScopeManager::NoteExternalSubscription(id,Unsubscribe);
                return Value::Boolean(true);
            }
            if(key=="Send")
            {
                auto body=a.text(1);
                return Value::Boolean(body.size()<=60000 && net.Send(a.number(0),body.data(),uint32_t(body.size()),
                    a.number(2),a.object(3),a.number(4)));
            }
            if(key=="Publish")
            {
                auto body=a.text(2);
                return Value::Boolean(body.size()<=60000 && net.Publish(a.object(0),a.number(1),body.data(),
                    uint32_t(body.size()),a.number(3)));
            }
            if(key=="Spawn")
            {
                auto* scene=ScriptEngine::GetActiveScene();
                const auto id=scene?net.Spawn(*scene,a.object(0),a.number(1),a.object(2)):0;
                return id?Value::String(std::to_string(id)):Value::Nil();
            }
            if(key=="TransferOwner")
            {
                auto* scene=ScriptEngine::GetActiveScene();
                return Value::Boolean(scene && net.TransferOwner(*scene,a.object(0),a.number(1)));
            }
            if(key=="Despawn") return Value::Boolean(net.Despawn(a.object(0)));
            if(key=="Poll")
            {
                MessageView view{};
                return net.Poll(view)?ToTable(view):Value::Nil();
            }
            throw std::invalid_argument("Net: unknown method");
        }
        ScriptNativeFunction Bind(const char* name)
        {
            return [name](const Value* values,std::size_t count){
                if(count && values[0].IsTable()) { ++values; --count; }
                return Invoke(name,{values,count});
            };
        }
        const ScriptServiceParam HostArgs[] = {
            {"port","number",Arg::Number,false,"port."},
            {"capacity","number",Arg::Number,false,"capacity."},
            {"bind","string",Arg::String,false,"bind."}
        };
        const ScriptServiceParam JoinArgs[] = {
            {"address","string",Arg::String,true,"address."},
            {"port","number",Arg::Number,false,"port."}
        };
        const ScriptServiceParam TicketArgs[] = {
            {"address","string",Arg::String,true,"Matched IPv4 address."},
            {"port","number",Arg::Number,true,"Matched game port."},
            {"ticket","string",Arg::String,true,"Single-use admission ticket."}
        };
        const ScriptServiceParam RoomArgs[] = {
            {"code","string",Arg::String,true,"Room assigned by WorldOnline."},
            {"token","string",Arg::String,true,"The local player's sign-in token."},
            {"capacity","number",Arg::Number,false,"Player limit including the host."}
        };
        const ScriptServiceParam SetReadyArgs[] = {
            {"ready","boolean",Arg::Boolean,true,"ready."}
        };
        const ScriptServiceParam KickArgs[] = {
            {"player","number",Arg::Number,true,"player."}
        };
        const ScriptServiceParam PolicyArgs[] = {
            {"id","number",Arg::Number,true,"Request or event ID."},
            {"rate","number",Arg::Number,true,"Up to 10000 messages/s. Zero means unlimited."},
            {"bandwidth","number",Arg::Number,true,"Application bytes per second including message headers."},
            {"priority","number",Arg::Number,false,"Queue admission priority: 0 low, 1 default, 2 high."}
        };
        const ScriptServiceParam BudgetArgs[] = {
            {"bytesPerSecond","number",Arg::Number,true,"Per-viewer transform budget, 0 or 1024..16777216 B/s."}
        };
        const ScriptServiceParam OptionalArgs[] = {
            {"id","number",Arg::Number,true,"Bound field ID."},
            {"enabled","boolean",Arg::Boolean,false,"Default true. Use the local component value if absent on the peer."}
        };
        const ScriptServiceParam NegotiatedArgs[] = {
            {"id","number",Arg::Number,true,"Bound field ID."},
            {"player","number",Arg::Number,false,"Remote player ID on the authority. Omit on clients."}
        };
        const ScriptServiceParam BindingArgs[] = {
            {"id","number",Arg::Number,true,"Persistent field ID."},
            {"path","string",Arg::String,true,"Qualified component and property name."},
            {"valueType","string",Arg::String,true,"Canonical type such as float, bool, vec3 or i32."},
            {"ownerOnly","boolean",Arg::Boolean,false,"Further restrict to the owning player."}
        };
        const ScriptServiceParam DefineArgs[] = {
            {"id","number",Arg::Number,true,"id."},
            {"name","string",Arg::String,true,"name."},
            {"kind","string",Arg::String,true,"kind."},
            {"limit","number",Arg::Number,false,"limit."},
            {"realtime","boolean",Arg::Boolean,false,"realtime."}
        };
        const ScriptServiceParam OnArgs[] = {
            {"id","number",Arg::Number,true,"id."},
            {"callback","any",Arg::None,true,"callback."}
        };
        const ScriptServiceParam SendArgs[] = {
            {"id","number",Arg::Number,true,"id."},
            {"data","string",Arg::String,true,"data."},
            {"recipient","number",Arg::Number,false,"recipient."},
            {"object","string",Arg::String,false,"object."},
            {"sequence","number",Arg::Number,false,"sequence."}
        };
        const ScriptServiceParam PublishArgs[] = {
            {"object","string",Arg::String,true,"object."},
            {"field","number",Arg::Number,true,"field."},
            {"data","string",Arg::String,true,"data."},
            {"owner","number",Arg::Number,false,"owner."}
        };
        const ScriptServiceParam SpawnArgs[] = {
            {"prototype","string",Arg::String,true,"Networked prototype UUID."},
            {"owner","number",Arg::Number,false,"Player ID or zero."},
            {"parent","string",Arg::String,false,"Optional parent UUID."}
        };
        const ScriptServiceParam TransferArgs[] = {
            {"object","string",Arg::String,true,"Network object UUID."},
            {"owner","number",Arg::Number,true,"New player ID or zero."}
        };
        const ScriptServiceParam DespawnArgs[] = {
            {"object","string",Arg::String,true,"object."}
        };
        const ScriptServiceParam TravelArgs[] = {{"levelId","string",Arg::String,true,"Existing level catalog ID."}};
        const ScriptServiceParam ProviderArgs[] = {{"service","string",Arg::String,true,"Named service or platform:name."}};
        const ScriptServiceParam TransportArgs[] = {
            {"policy","string",Arg::String,true,"direct, prefer or relay."},
            {"preset","string",Arg::String,false,"off, typical or poor."}
        };
        const ScriptServiceMethod methods[] = {
            {"UseRoomService",Bind("UseRoomService"),ProviderArgs,1,1,"boolean","Select a lobby and signaling provider while offline."},
            {"RoomService",Bind("RoomService"),nullptr,0,0,"string","Get the configured lobby and signaling provider."},
            {"ConfigureTransport",Bind("ConfigureTransport"),TransportArgs,2,1,"boolean","Set the path policy and optional test impairment while offline. TURN credentials remain native."},
            {"Host",Bind("Host"),HostArgs,3,0,"any","Start a listen server. Defaults to loopback. Returns a cancellable operation."},
            {"Join",Bind("Join"),JoinArgs,2,1,"any","Join a numeric IPv4 host. Returns a cancellable operation."},
            {"JoinTicket",Bind("JoinTicket"),TicketArgs,3,3,"any","Join a matched server using a single-use ticket."},
            {"HostRoom",Bind("HostRoom"),RoomArgs,3,2,"any","Negotiate peers through your existing online room."},
            {"JoinRoom",Bind("JoinRoom"),RoomArgs,2,2,"any","Dial the verified room owner without opening a TCP listener."},
            {"Suspend",Bind("Suspend"),nullptr,0,0,"boolean","Disconnect temporarily and retain the reconnect reservation."},
            {"OnlinePlayer",Bind("OnlinePlayer"),KickArgs,1,1,"string","Server-side account for a verified local player number, or an empty string."},
            {"Resume",Bind("Resume"),nullptr,0,0,"any","Reconnect with the current reservation."},
            {"Leave",Bind("Leave"),nullptr,0,0,"","Close the session and forget the reservation."},
            {"Players",Bind("Players"),nullptr,0,0,"any","Return the player ids and readiness states."},
            {"SessionGeneration",Bind("SessionGeneration"),nullptr,0,0,"number","Local session generation. Preserved on resume. Zero after leaving."},
            {"CanResume",Bind("CanResume"),nullptr,0,0,"boolean","Whether the disconnected client still holds a resume credential. The authority checks expiry."},
            {"RetainsPlayer",Bind("RetainsPlayer"),KickArgs,1,1,"boolean","Authority only. True while the player is present or reserved for reconnection."},
            {"SetReady",Bind("SetReady"),SetReadyArgs,1,1,"boolean","Set the local ready state."},
            {"Kick",Bind("Kick"),KickArgs,1,1,"boolean","Disconnect a player on the authority."},
            {"Discover",Bind("Discover"),nullptr,0,0,"boolean","Query LAN hosts."},
            {"NextRoom",Bind("NextRoom"),nullptr,0,0,"any","Next LAN room JSON or nil."},
            {"Status",Bind("Status"),nullptr,0,0,"string","Read a diagnostic JSON snapshot."},
            {"Error",Bind("Error"),nullptr,0,0,"string","Get the last connection error."},
            {"ErrorCode",Bind("ErrorCode"),nullptr,0,0,"string","Stable connection error key. Returns none when clear."},
            {"CanRetry",Bind("CanRetry"),nullptr,0,0,"boolean","Whether a later retry may help. No automatic replay."},
            {"IsAuthority",Bind("IsAuthority"),nullptr,0,0,"boolean","True on the host and dedicated server."},
            {"CanHost",Bind("CanHost"),nullptr,0,0,"boolean","Whether this build includes permission to host a game."},
            {"LocalId",Bind("LocalId"),nullptr,0,0,"number","Local player id, zero on a dedicated server or before joining."},
            {"Tick",Bind("Tick"),nullptr,0,0,"number","Current local fixed step."},
            {"NextScene",Bind("NextScene"),nullptr,0,0,"boolean","Advance the scene epoch and reset ready flags."},
            {"Travel",Bind("Travel"),TravelArgs,1,1,"boolean","Load a catalog level on the authority and wait for connected players to activate it."},
            {"SetMessagePolicy",Bind("SetMessagePolicy"),PolicyArgs,4,3,"boolean","Configure message rate and congestion limits before the first handshake."},
            {"SetReplicationBudget",Bind("SetReplicationBudget"),BudgetArgs,1,1,"boolean","Set transform bytes per second while offline."},
            {"BindField",Bind("BindField"),BindingArgs,4,3,"boolean","Replicate a named Schema field on network entities."},
            {"SetFieldOptional",Bind("SetFieldOptional"),OptionalArgs,2,1,"boolean","Allow a bound field to be absent on a peer. Set before negotiation."},
            {"FieldNegotiated",Bind("FieldNegotiated"),NegotiatedArgs,2,1,"boolean","Check a peer's negotiated field layout, independent of per-object visibility."},
            {"Define",Bind("Define"),DefineArgs,5,3,"boolean","Declare a request, event or persistent field before negotiation."},
            {"On",Bind("On"),OnArgs,2,2,"boolean","Bind a single fixed-step handler. Nil removes it."},
            {"OnRequired",Bind("OnRequired"),OnArgs,2,2,"boolean","Bind at startup. A missing rule or duplicate handler prevents play."},
            {"Send",Bind("Send"),SendArgs,5,2,"boolean","Send a bounded binary message. Recipients are chosen by the authority."},
            {"Publish",Bind("Publish"),PublishArgs,4,3,"boolean","Publish a field for late join. Optional nonzero owner restricts visibility."},
            {"Spawn",Bind("Spawn"),SpawnArgs,3,1,"any","Clone a networked scene prototype on the authority. Returns a UUID string or nil."},
            {"TransferOwner",Bind("TransferOwner"),TransferArgs,2,2,"boolean","Transfer authority-side ownership and revoke the old owner's private fields."},
            {"Despawn",Bind("Despawn"),DespawnArgs,1,1,"boolean","Retire published fields and remove the replicated dynamic subtree."},
            {"Poll",Bind("Poll"),nullptr,0,0,"any","Return the next unhandled message, membership notice or failure."},
        };
    }

    const ScriptServiceBinding* NetworkServiceBindings(std::size_t* count)
    {
        static const auto tables=[]{
            std::vector<ScriptServiceBinding> result={{"Net","Game sessions and authoritative replication.",methods,std::size(methods)}};
            std::size_t extra=0;
            const auto* services=ServiceNetworkBindings(&extra);
            for(std::size_t i=0;i<extra;++i) result.push_back(services[i]);
            services=SimulationServiceBindings(&extra);
            for(std::size_t i=0;i<extra;++i) result.push_back(services[i]);
            return result;
        }();
        if(count) *count=tables.size();
        return tables.data();
    }
    bool RegisterNetworkBindings(ScriptBindingContext& bindings,std::string* error)
    {
        auto* vm=bindings.Vm();
        if(!vm) return false;
        auto table=vm->CreateTable();
        for(const auto& method:methods)
            if(!table.SetField(method.Name,bindings.CreateFunction(method.Name,method.Function)))
            {
                if(error) *error="cannot register Net method";
                return false;
            }
        return vm->SetGlobal("Net",table.ToValue()) && RegisterServiceNetworkBindings(bindings,error)
            && RegisterSimulationBindings(bindings,error);
    }
    void ShutdownNetworkBindings()
    {
        while(!handlers.empty()) Unsubscribe(handlers.begin()->first);
        ShutdownServiceNetwork();
        ResetSimulationBindings();
    }
}
