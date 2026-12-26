#include "World/Network/NetSession.h"
#include "World/Network/NetFields.h"
#include "World/Network/NetDiagnostics.h"
#include "World/Network/PeerHub.h"
#include "World/Network/LanDiscovery.h"
#include "World/Network/NetWire.h"
#include "World/Network/NetReplication.h"
#include "World/Network/OnlineLease.h"
#include "World/Network/OnlineProvider.h"
#include "World/Network/RoomSignaling.h"
#include "World/Script/Bindings/BindSimulation.h"
#include "World/Script/Runtime/ScriptScope.h"
#include "World/Script/Runtime/ScriptEngine.h"
#include "World/Gameplay/Runtime/GameApp.h"
#include "World/Core/Log.h"
#include "World/WUI/WuiJson.h"

#include <Windows.h>
#include <bcrypt.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <charconv>
#include <cmath>
#include <deque>
#include <filesystem>
#include <fstream>
#include <map>
#include <random>
#include <set>
#include <sstream>
#include <string_view>

namespace World::Network
{
    namespace
    {
        using namespace Wire;
        using Clock = std::chrono::steady_clock;
        using namespace std::chrono_literals;
        using Json = Wui::JsonValue;
        constexpr uint32_t Version = 1;
        constexpr uint32_t WireVersion = 3; // Welcome carries the current catalog level.
        constexpr uint32_t MaxPlayers = 32;
        constexpr std::size_t Budget = 1024 * 1024;
        constexpr std::size_t MaxPending = 1024;
        // 256 rules, 64 long binding paths and all remaining rule policies
        // fit together, including the project prefix and level identity.
        constexpr uint32_t MaxSchemaBytes=48*1024;
        constexpr uint32_t MaxLevelBytes=192;
        static_assert(MaxSchemaBytes+1+MaxLevelBytes+48+512+18<=MaxControlBytes);
        constexpr std::size_t MaxFields = 4096;

        struct FailureInfo { const char* Code; bool Retry; };
        // Keep the original wire diagnostics unchanged for previous clients.
        // Only known transient conditions are retryable. Unknown peer text
        // must never become a localization key or authorize an automatic retry.
        FailureInfo ClassifyFailure(std::string_view error)
        {
            if(error.empty()) return {"none",false};
            if(error=="version mismatch" || error=="signaling version mismatch")
                return {"version_mismatch",false};
            if(error=="room full") return {"room_full",true};
            if(error=="resume expired") return {"resume_expired",false};
            if(error=="kicked") return {"kicked",false};
            if(error=="server draining") return {"server_draining",false};
            if(error=="invalid ticket" || error=="access denied" || error=="room identity mismatch" ||
               error=="room membership or role invalid" || error=="room pair authorization expired")
                return {"access_denied",false};
            if(error=="host unreachable" || error=="Peer connection failed" ||
               error=="No usable ICE candidates" || error=="Peer negotiation failed")
                return {"unreachable",true};
            if(error=="handshake timed out" || error=="join timeout" || error=="ICE negotiation timed out" ||
               error=="level acknowledgement timeout" || error=="room membership timed out" ||
               error=="room handshake timed out") return {"timeout",true};
            if(error=="host disconnected" || error=="peer disconnected" || error=="room peer closed" ||
               error=="peer closed during handshake" || error=="signaling connection closed" ||
               error=="reliable send failed" || error=="signaling send failed" || error=="Data channel error" ||
               error=="Data channel send failed") return {"disconnected",true};
            if(error=="host busy" || error=="server unavailable" || error=="room direct pair unavailable after lobby restart")
                return {"service_unavailable",true};
            if(error=="room service rejected request" || error=="room signal not accepted")
                return {"service_rejected",false};
            if(error=="cannot listen on signaling port") return {"listen_failed",false};
            if(error=="network event queue exhausted" || error=="Control receive queue exhausted")
                return {"queue_full",true};
            if(error=="invalid level identity" || error=="network level activation failed")
                return {"level_mismatch",false};
            if(error=="invalid host settings" || error=="invalid host address" || error=="missing relay settings" ||
               error=="invalid listener address or capacity" || error=="invalid transport options" ||
               error=="room service configuration rejected" || error=="client package cannot host" ||
               error=="online server registration configuration rejected" ||
               error=="room provider requires rooms and signaling capabilities")
                return {"configuration",false};
            return {"unknown",false};
        }

        struct Rule
        {
            std::string Name;
            MessageKind Kind;
            uint32_t Limit;
            bool Realtime;
            Receiver Handler = nullptr;
            void* Context = nullptr;
            std::string Source;
            ScriptScopeId Scope = kInvalidScriptScope;
            uint32_t Rate=0, Bandwidth=0, Priority=1;
        };
        struct Allowance
        {
            Clock::time_point At{};
            double Messages=0,BytesLeft=0;
            void Refill(const Rule& rule,Clock::time_point now)
            {
                const double elapsed=At==Clock::time_point{}?1.0:std::chrono::duration<double>(now-At).count();
                At=now;
                Messages=std::min(double(rule.Rate),Messages+elapsed*rule.Rate);
                BytesLeft=std::min(double(rule.Bandwidth),BytesLeft+elapsed*rule.Bandwidth);
            }
        };
        struct Notification
        {
            Notice Type;
            uint32_t Sender = 0, Id = 0;
            uint64_t Object = 0, Sequence = 0;
            Bytes Body;
            MessageView View() const
            {
                return {Body.data(), Object, Sequence, uint32_t(Body.size()), Sender, Id, Type};
            }
        };
        struct Link
        {
            struct Scheduled { Clock::time_point Due; Bytes Packet; };
            uint32_t Player = 0;
            Clock::time_point Deadline = Clock::now()+10s;
            uint32_t Epoch = 0;
            std::deque<Scheduled> Pending;
            std::multimap<Clock::time_point,Bytes> Realtime;
            std::size_t PendingBytes = 0;
            bool Closing = false;
            bool CheckingTicket = false, InitialReady = false, LoadingLevel = false;
            std::string ClientLevel;
            NetFields::Cache AutoFields;
            NetFields::Rules Agreed;
            bool FieldOffer=false;
        };
        struct Member
        {
            uint32_t Peer = 0;
            bool Ready = false;
            std::string Key;
            std::string OnlineId;
        };
        struct Reservation
        {
            uint32_t Player;
            Clock::time_point Until;
            std::string OnlineId;
        };
        struct SavedField
        {
            uint32_t PrivateTo;
            Bytes Packet;
        };
        struct Traffic
        {
            uint64_t Received=0, Sent=0, Baseline=0, Delta=0, Resync=0;
        };
        struct Round
        {
            PeerHub Hub;
            RoomSignaling Room;
            OnlineLease Lease;
            bool Draining = false;
            Clock::time_point Started=Clock::now();
            std::map<std::tuple<uint32_t,uint32_t,uint64_t>,Traffic> Counters;
            bool Truncated=false;
            std::array<uint32_t,1024> FixedTimes{};
            uint64_t Samples=0;
            uint64_t Corrections=0, PeakCorrectionMm=0;
            NetworkPreset Preset=NetworkPreset::Off;
            // Reproducible application-message impairment. Never use this
            // stream for identity, credentials or session tokens.
            std::minstd_rand Impairment{43751};
            uint64_t Delayed=0, SimulatedLoss=0, ExtraLag=0;
            void Count(uint32_t peer,const Bytes& bytes,bool incoming)
            {
                // Only parse fixed headers. No message bodies, credentials, SDP or addresses.
                if(bytes.empty()) return;
                Reader in(bytes);
                const auto kind=Kind(in.U8());
                uint32_t id=0;
                uint64_t object=0;
                bool baseline=false;
                if((kind==Kind::Message || kind==Kind::AutoField) && in.Left()>=24)
                {
                    in.U32(); id=in.U32(); object=in.U64();
                }
                if((kind==Kind::Transform || kind==Kind::Resync || kind==Kind::Ack ||
                    kind==Kind::Spawn || kind==Kind::Hide) && in.Left()>=20)
                {
                    in.U32(); object=in.U64(); in.U64();
                    if(kind==Kind::Transform && in.Left()>=8) baseline=in.U64()==0;
                }
                auto key=std::make_tuple(peer,id,object);
                if(Counters.size()>=128 && !Counters.count(key)) { Truncated=true; return; }
                auto& meter=Counters[key];
                (incoming?meter.Received:meter.Sent)+=bytes.size();
                if(kind==Kind::Transform) ++(baseline?meter.Baseline:meter.Delta);
                if(kind==Kind::Spawn) ++meter.Baseline;
                if(kind==Kind::Resync) ++meter.Resync;
            }
            LanDiscovery Advert;
            Role Mode = Role::Offline;
            Phase State = Phase::Offline;
            uint16_t Port = 0;
            uint32_t Capacity = 0, Local = 0, NextPlayer = 1, Epoch = 1, Remote = 0;
            uint64_t Step = 0, Sequence = 0;
            std::string ActiveLevel, PendingLevel;
            bool Barrier=false;
            Clock::time_point BarrierDeadline{};
            uint64_t Dropped = 0, Rejected = 0, Throttled=0;
            // Sender zero is local. A remote bucket lives as long as its seat,
            // including the time a disconnected player has to resume.
            std::map<std::pair<uint32_t,uint32_t>,Allowance> Limits;
            bool AdmitMessage(const Rule& rule,uint32_t id,uint32_t sender,uint32_t size,
                              size_t queued,size_t packets)
            {
                // A sender can react to local backpressure. Never discard a
                // delivered reliable request based on other players' traffic.
                if(!sender)
                {
                    const size_t watermarks[]={8,12,15};
                    const auto pressure=rule.Rate || rule.Bandwidth || rule.Priority!=1 ?
                        watermarks[rule.Priority] : size_t(16);
                    if(queued+size>Budget*pressure/16 || packets>=MaxPending*pressure/16)
                    { ++Throttled; return false; }
                }
                if(!rule.Rate && !rule.Bandwidth) return true;
                auto& credit=Limits[{sender,id}];
                credit.Refill(rule,Clock::now());
                if((rule.Rate && credit.Messages<1) || (rule.Bandwidth && credit.BytesLeft<size))
                { ++Throttled; return false; }
                return true;
            }
            void Charge(const Rule& rule,uint32_t id,uint32_t sender,uint32_t size)
            {
                if(!rule.Rate && !rule.Bandwidth) return;
                auto& credit=Limits.at({sender,id});
                if(rule.Rate) credit.Messages-=1;
                if(rule.Bandwidth) credit.BytesLeft-=size;
            }
            Clock::time_point Deadline{};
            std::map<uint32_t, Link> Links;
            std::map<uint32_t, Member> Members;
            std::map<std::string, Reservation> Reservations;
            std::map<std::pair<uint32_t,uint32_t>,uint64_t> Last, Delivered;
            std::map<std::pair<uint64_t,uint32_t>,SavedField> Fields;
            std::size_t FieldBytes = 0, Queued = 0;
            std::deque<Notification> Inbound, Events;
            Notification LastEvent{};
            NetReplication Replication;
            NetFields Bound;
            std::string Poses;
            Clock::time_point NextPose{};
            void MarkDelivered(const Notification& n)
            {
                if(n.Type!=Notice::Request) return;
                auto& seq=Delivered[{n.Sender,n.Id}];
                seq=std::max(seq,n.Sequence);
            }
            void ForgetPlayer(uint32_t player)
            {
                // The seat can no longer be resumed. Reclaim its private
                // baselines, including entries for objects that outlive it.
                for(auto it=Fields.begin();it!=Fields.end();)
                    if(it->second.PrivateTo==player)
                    {
                        FieldBytes-=it->second.Packet.size();
                        it=Fields.erase(it);
                    }
                    else ++it;
                for(auto it=Last.lower_bound({player,0});it!=Last.end() && it->first.first==player;)
                    it=Last.erase(it);
                for(auto it=Delivered.lower_bound({player,0});it!=Delivered.end() && it->first.first==player;)
                    it=Delivered.erase(it);
                for(auto it=Limits.lower_bound({player,0});it!=Limits.end() && it->first.first==player;)
                    it=Limits.erase(it);
            }
            void Revoke(uint32_t player)
            {
                auto purge=[this,player](auto& queue){
                    for(auto it=queue.begin();it!=queue.end();)
                    {
                        if(it->Type==Notice::Request && it->Sender==player)
                        {
                            Queued-=it->Body.size();
                            it=queue.erase(it);
                        }
                        else ++it;
                    }
                };
                purge(Inbound); purge(Events);
                for(auto it=Last.lower_bound({player,0});it!=Last.end() && it->first.first==player;++it)
                {
                    auto delivered=Delivered.find(it->first);
                    it->second=delivered==Delivered.end()?0:delivered->second;
                }
                Replication.RemoveViewer(player);
            }
            bool Authority() const { return Mode == Role::Host || Mode == Role::Server; }
            bool Online() const { return State == Phase::Waiting || State == Phase::Playing; }
            bool RosterDirty = false, Overflow = false;
            uint32_t ReadyCount() const
            {
                uint32_t result = 0;
                for (const auto& entry : Members) result += entry.second.Ready;
                return result;
            }
            void Notify(Notification n, bool gameplay=false)
            {
                const auto limit=Mode==Role::Client?MaxPending+MaxFields:MaxPending;
                if (Events.size()+Inbound.size() >= limit || Queued+n.Body.size()>Budget)
                {
                    Overflow = true;
                    return;
                }
                Queued += n.Body.size();
                (gameplay ? Inbound : Events).push_back(std::move(n));
            }
            bool Write(uint32_t peer, const Bytes& packet, bool realtime=false)
            {
                auto it=Links.find(peer);
                if (it==Links.end() || it->second.Closing) return false;
                auto& link=it->second;
                const auto type=Kind(packet.front());
                const bool delay=Preset!=NetworkPreset::Off && type!=Kind::Leave && type!=Kind::Suspend;
                auto due=Clock::now();
                if(delay)
                {
                    const bool poor=Preset==NetworkPreset::Poor;
                    auto draw=[this](int limit){return std::uniform_int_distribution<int>(0,limit-1)(Impairment);};
                    if(realtime && draw(100)<(poor?5:1)) { ++SimulatedLoss; ++Dropped; return true; }
                    const int jitter=poor?30:10;
                    due+=std::chrono::milliseconds((poor?80:40)+draw(jitter*2+1)-jitter);
                    if(realtime && poor && draw(100)<2) { due+=100ms; ++ExtraLag; }
                    ++Delayed;
                }
                else if (link.Pending.empty() || realtime || type==Kind::Leave || type==Kind::Suspend)
                {
                    auto result=Hub.Send(peer, realtime ? Channel::Realtime : Channel::Control,
                                         packet.data(),packet.size());
                    if (result==SendResult::Accepted) { Count(peer,packet,false); return true; }
                    if (realtime) { ++Dropped; return false; }
                    if (result!=SendResult::Backpressure) { link.Closing=true; return false; }
                }
                if(realtime)
                {
                    // Do not allow simulated jitter to consume the control lane's capacity.
                    if(link.Realtime.size()>=MaxPending/2 || link.PendingBytes+packet.size()>Budget/2)
                    { ++Dropped; return false; }
                    link.Realtime.emplace(due,packet);
                    link.PendingBytes+=packet.size();
                    return true;
                }
                if (link.Pending.size()>=MaxPending || link.PendingBytes+packet.size()>Budget)
                {
                    link.Closing=true;
                    return false;
                }
                link.Pending.push_back({due,packet});
                link.PendingBytes+=packet.size();
                return true;
            }
            void Broadcast(const Bytes& packet)
            {
                for (const auto& [id,m] : Members)
                    if (m.Peer) Write(m.Peer,packet);
            }
            void ResetScene(uint32_t epoch)
            {
                Epoch=epoch;
                Last.clear();
                Delivered.clear();
                Limits.clear();
                Fields.clear();
                FieldBytes=0;
                Bound.Restore();
                for(auto& entry:Links) entry.second.AutoFields={};
                Poses.clear(); NextPose={};
                Replication.Reset(epoch);
                Inbound.clear();
                Events.clear();
                Queued=0;
                Notify({Notice::Scene,0,0,epoch});
            }
        };

        struct Runtime
        {
            std::unique_ptr<Round> Current=std::make_unique<Round>();
            std::map<uint32_t,Rule> Rules;
            NetFields::Rules Bindings;
            std::set<uint32_t> Optional;
            bool RecordPoses=false;
            uint32_t ReplicationBudget=0;
            std::set<uint32_t> Retired;
            std::string ConfigError;
            bool ClientOnly=false;
            LanDiscovery Browser;
            bool Searching=false, AutoReady=false, Stop=false, Used=false, Locked=false;
            std::string Error, JsonBuffer, RoomBuffer, Address, ResumeKey, Protocol, Admission;
            std::string RoomCode,RoomToken,Ticket;
            std::string RoomService="online";
            uint64_t ResumeSequence=0;
            ConnectOptions Rtc;
            NetworkPreset Preset=NetworkPreset::Off;
            bool TransportInvalid=false;
            uint16_t Port=0;
            uint32_t ContentVersion=Version;
            NetOperation Serial=0, Generation=0;
            std::map<NetOperation,OperationState> History;
            std::filesystem::path StatusPath,StopPath,DrainPath;
            std::ofstream Trace;
            Clock::time_point TraceStarted{};
            bool Redacted=false;
            uint64_t TraceSize=0;
            Clock::time_point NextReport{};
            NetOperation Begin()
            {
                if (History.size()>=128) History.erase(History.begin());
                History[++Serial]=OperationState::Pending;
                Error.clear();
                Used=true;
                return Serial;
            }
            void ClearRound()
            {
                Current->Bound.Restore();
                Current->Replication.RestoreLocalScene();
                ResetSimulationBindings();
                Current->Room.Stop();
                Current->Lease.Stop();
                Current=std::make_unique<Round>();
                Current->Preset=Preset;
                Current->Replication.SetBudget(ReplicationBudget);
                Locked=false;
            }
            void Fail(const std::string& why)
            {
                Ticket.clear();
                Error=why;
                if (Serial && History[Serial]==OperationState::Pending)
                    History[Serial]=OperationState::Failed;
                auto& r=*Current;
                if(r.Mode==Role::Client && !ResumeKey.empty()) ResumeSequence=r.Sequence;
                r.Bound.Restore();
                r.Replication.RestoreLocalScene();
                ResetSimulationBindings();
                r.Room.Stop();
                r.Lease.Stop();
                r.Hub.Stop();
                r.Advert.Stop();
                r.Links.clear();
                r.Members.clear();
                r.State=Phase::Failed;
                r.Mode=Role::Offline;
                r.Local=0;
                r.Inbound.clear();
                r.Events.clear();
                r.Overflow=false;
                r.Queued=0;
                r.Notify({Notice::Error,0,0,0,0,Bytes(why.begin(),why.end())});
                NextReport={};
            }
            std::string Schema(bool mandatoryOnly=false) const
            {
                std::ostringstream out;
                out<<ContentVersion<<'/'<<Protocol<<'/';
                if (auto* app=Gameplay::GameApp::TryGet())
                    out<<app->Desc().ProjectId<<'/'<<app->Desc().FixedStepHz;
                for(const auto& [id,rule] : Rules)
                    if(!mandatoryOnly || !Optional.count(id))
                        out<<'|'<<id<<','<<rule.Name<<','<<int(rule.Kind)<<','<<rule.Limit<<','<<rule.Realtime;
                for(const auto& [id,rule]:Rules)
                    if(rule.Rate || rule.Bandwidth || rule.Priority!=1)
                        out<<"|q,"<<id<<','<<rule.Rate<<','<<rule.Bandwidth<<','<<rule.Priority;
                for(const auto& [id,b]:Bindings)
                    if(!mandatoryOnly || !Optional.count(id))
                        out<<"|auto1,"<<id<<','<<b.Path()<<','<<b.Type<<','<<b.OwnerOnly;
                return out.str();
            }
        };
        Runtime& StateData() { static Runtime data; return data; }
        Round& Current() { return *StateData().Current; }

        // Version 3 peers with no extension send exactly the original Hello
        // and Welcome. Only automatic, reliable fields have an authored default.
        constexpr uint8_t FieldOfferVersion=1;
        void RequireBindings(const Runtime& s,Link& link)
        {
            for(const auto& [id,b]:s.Bindings)
                if(!s.Optional.count(id)) link.Agreed.emplace(id,b);
        }
        void OfferBindings(const Runtime& s,Link& link,Writer& hello)
        {
            if(s.Optional.empty()) return;
            link.FieldOffer=true;
            hello.U8(FieldOfferVersion).U8(uint8_t(s.Optional.size()));
            for(auto id:s.Optional)
            {
                const auto& rule=s.Rules.at(id);
                const auto& binding=s.Bindings.at(id);
                hello.U32(id).Text(rule.Name).U32(rule.Limit).Text(binding.Path())
                     .Text(binding.Type).U8(binding.OwnerOnly);
            }
        }
        bool SelectBindings(const Runtime& s,Link& link,Reader& in)
        {
            RequireBindings(s,link);
            if(!in.Left()) return true;
            link.FieldOffer=true;
            if(in.U8()!=FieldOfferVersion) return false;
            const auto count=in.U8();
            if(!count || count>64 || count+link.Agreed.size()>64) return false;
            uint32_t last=0;
            std::set<std::string> names,paths;
            for(unsigned i=0;i<count;++i)
            {
                const auto id=in.U32();
                const auto name=in.Text(64);
                const auto limit=in.U32();
                const auto path=in.Text(161),type=in.Text(6);
                const auto owner=in.U8();
                const auto sep=path.rfind('.');
                if(id<=last || id>=65535 || s.Retired.count(id) || !limit || limit>60000 || owner>1 ||
                   name.empty() || name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.")!=name.npos ||
                   !names.insert(name).second || !paths.insert(path).second || sep==path.npos ||
                   !FieldBinding{path.substr(0,sep),path.substr(sep+1),type,owner!=0}.Valid(limit))
                    return false;
                last=id;
                const auto rule=s.Rules.find(id);
                if(rule==s.Rules.end())
                {
                    // Reject attempts to remap a local name or property to a new ID.
                    for(const auto& [_,r]:s.Rules) if(r.Name==name) return false;
                    for(const auto& [_,b]:s.Bindings) if(b.Path()==path) return false;
                    continue;
                }
                if(!s.Optional.count(id) || rule->second.Name!=name || rule->second.Limit!=limit) return false;
                const auto& local=s.Bindings.at(id);
                if(local.Path()!=path || local.Type!=type || local.OwnerOnly!=bool(owner)) return false;
                // No schema accessors or object permissions ever come from the remote peer.
                link.Agreed.emplace(id,local);
            }
            return !in.Left();
        }
        void ConfirmBindings(const Runtime& s,const Link& link,Writer& welcome)
        {
            if(!link.FieldOffer) return;
            const auto required=s.Bindings.size()-s.Optional.size();
            welcome.U8(FieldOfferVersion).U8(uint8_t(link.Agreed.size()-required));
            for(auto id:s.Optional) if(link.Agreed.count(id)) welcome.U32(id);
        }
        void ReadConfirmation(const Runtime& s,Link& link,Reader& in)
        {
            RequireBindings(s,link);
            if(link.FieldOffer)
            {
                if(in.U8()!=FieldOfferVersion) throw std::invalid_argument("invalid field negotiation");
                const auto count=in.U8();
                if(count>s.Optional.size()) throw std::invalid_argument("excess optional fields");
                uint32_t last=0;
                for(unsigned i=0;i<count;++i)
                {
                    const auto id=in.U32();
                    if(id<=last || !s.Optional.count(id)) throw std::invalid_argument("unoffered field");
                    link.Agreed.emplace(id,s.Bindings.at(id));
                    last=id;
                }
            }
            in.End();
        }

        std::string Token()
        {
            std::array<unsigned char,24> bytes{};
            if (BCryptGenRandom(nullptr,bytes.data(),ULONG(bytes.size()),BCRYPT_USE_SYSTEM_PREFERRED_RNG)<0)
                throw std::runtime_error("random source unavailable");
            std::string result;
            constexpr char hex[]="0123456789abcdef";
            for(auto b:bytes) { result+=hex[b>>4]; result+=hex[b&15]; }
            return result;
        }
        const char* ModeName(Role mode)
        {
            constexpr const char* names[]={"offline","host","client","server"};
            return names[unsigned(mode)];
        }
        const char* PhaseName(Phase state)
        {
            constexpr const char* names[]={"offline","connecting","waiting","playing","failed"};
            return names[unsigned(state)];
        }
        void Roster(Round& r)
        {
            const auto count=uint32_t(r.Members.size());
            r.State=!r.Barrier && count && r.ReadyCount()==count ? Phase::Playing : Phase::Waiting;
            Writer roster(Kind::Roster);
            roster.U32(r.Epoch).U32(count);
            for(const auto& [id,m] : r.Members) roster.U32(id).U8(m.Ready);
            r.Broadcast(roster.Data);
            r.Advert.Update({"",WireVersion,r.Port,uint16_t(count),uint16_t(r.Capacity)});
            r.Notify({Notice::Members});
            r.RosterDirty=false;
            StateData().NextReport={};
        }
        void Disconnected(Round& r,uint32_t peer,bool reserve)
        {
            auto iter=r.Links.find(peer);
            if(iter==r.Links.end()) return;
            auto id=iter->second.Player;
            r.Links.erase(iter);
            if(!id) return;
            auto m=r.Members.find(id);
            if(m==r.Members.end()) return;
            if(reserve) r.Reservations[m->second.Key]={id,Clock::now()+15s,m->second.OnlineId};
            else if(!m->second.OnlineId.empty()) r.Lease.Release(m->second.OnlineId);
            r.Members.erase(m);
            r.Revoke(id);
            if(!reserve) r.ForgetPlayer(id);
            r.RosterDirty=true;
            r.Notify({Notice::Disconnected,id});
        }
        void Reject(Round& r,uint32_t peer,const std::string& reason)
        {
            ++r.Rejected;
            r.Write(peer,Writer(Kind::Reject).Text(reason).Data);
            auto& link=r.Links.at(peer);
            link.Deadline=Clock::now()+500ms;
            link.Closing=true;
        }
        std::string CatalogLevel()
        {
            if(auto* app=Gameplay::GameApp::TryGet()) return app->Levels().GetPrimaryLevel();
            return {};
        }
        void Welcome(Round& r,uint32_t peer,uint32_t id,bool ready,const std::string& onlineId)
        {
            auto& link=r.Links.at(peer);
            link.Player=id;
            link.CheckingTicket=false;
            link.Epoch=r.Epoch;
            auto& member=r.Members[id];
            // Listen can precede the host's first LevelService::Pump, or the
            // process can re-host in a different level after a previous match.
            if(r.ActiveLevel.empty()) r.ActiveLevel=CatalogLevel();
            const bool load=!r.ActiveLevel.empty() && (r.Epoch>1 ||
                (!link.ClientLevel.empty() && r.ActiveLevel!=link.ClientLevel));
            member={peer,ready && !load,Token(),onlineId};
            if(load)
            {
                link.LoadingLevel=true;
                link.Epoch=0;
                link.Deadline=Clock::now()+30s;
            }
            Writer welcome(Kind::Welcome);
            welcome.U32(id).U32(r.Epoch).U32(r.Capacity).Text(member.Key).Text(load?r.ActiveLevel:std::string{});
            ConfirmBindings(StateData(),link,welcome);
            r.Write(peer,welcome.Data);
            r.RosterDirty=true;
            r.Notify({Notice::Connected,id});
            // Pack small fields so a legal 4096-field baseline cannot overrun
            // the transport's 1024-message queue while waiting for the roster.
            Writer batch(Kind::Baseline);
            batch.U32(r.Epoch);
            for(const auto& [key,f]:r.Fields)
            {
                if(f.PrivateTo && f.PrivateTo!=id) continue;
                if(batch.Data.size()+4+f.Packet.size()>MaxControlBytes)
                {
                    if(!r.Write(peer,batch.Data)) return;
                    batch.Data.resize(5);
                }
                batch.U32(uint32_t(f.Packet.size())).Blob(f.Packet.data(),f.Packet.size());
            }
            if(batch.Data.size()>5) r.Write(peer,batch.Data);
        }
        void Admit(Runtime& s,uint32_t peer,Reader& in)
        {
            auto& r=*s.Current;
            auto& link=r.Links.at(peer);
            if(link.Player || link.Closing || link.CheckingTicket) throw std::invalid_argument("duplicate admission");
            const auto version=in.U32();
            if(version!=WireVersion) return Reject(r,peer,"version mismatch");
            auto schema=in.Text(MaxSchemaBytes+1+MaxLevelBytes);
            auto resume=in.Text(48);
            auto admission=in.Text(512);
            auto ready=in.U8();
            // Keep the outer Hello layout readable by older listeners so
            // they can return an explicit version mismatch before closing.
            const auto split=schema.rfind('\0');
            if(split==std::string::npos || split>MaxSchemaBytes || schema.size()-split-1>MaxLevelBytes)
                return Reject(r,peer,"invalid level identity");
            link.ClientLevel=schema.substr(split+1);
            schema.resize(split);
            if(schema!=s.Schema(true) || !SelectBindings(s,link,in)) return Reject(r,peer,"version mismatch");
            if(ready>1) throw std::invalid_argument("invalid ready state");
            if(!r.Lease.Enabled() && admission!=s.Admission) return Reject(r,peer,"access denied");
            auto it=r.Reservations.find(resume);
            if(!resume.empty() && (it==r.Reservations.end() || it->second.Until<Clock::now()))
                return Reject(r,peer,"resume expired");
            if(resume.empty() && r.Draining) return Reject(r,peer,"server draining");
            if(resume.empty() && r.Members.size()+r.Reservations.size()>=r.Capacity)
                return Reject(r,peer,"room full");
            if(resume.empty() && r.Lease.Enabled())
            {
                if(!r.Lease.Begin(peer,admission)) return Reject(r,peer,"invalid ticket");
                link.CheckingTicket=true;
                link.InitialReady=ready!=0;
                return;
            }
            auto id=resume.empty()?r.NextPlayer++:it->second.Player;
            if(!id) throw std::invalid_argument("invalid admission");
            const auto onlineId=resume.empty()?r.Hub.RoomPlayer(peer):it->second.OnlineId;
            if(r.Room.Enabled() && (onlineId.empty() || onlineId!=r.Hub.RoomPlayer(peer)))
                return Reject(r,peer,"room identity mismatch");
            if(!resume.empty()) r.Reservations.erase(it);
            Welcome(r,peer,id,ready!=0,onlineId);
        }
        void PumpAdmissions(Round& r)
        {
            if(!r.Lease.Enabled()) return;
            r.Lease.Pump();
            uint32_t peer=0;
            std::string onlineId;
            while(r.Lease.Poll(peer,onlineId))
            {
                auto it=r.Links.find(peer);
                if(it==r.Links.end() || it->second.Closing || !it->second.CheckingTicket)
                {
                    if(!onlineId.empty()) r.Lease.Release(onlineId);
                    continue;
                }
                if(onlineId.empty()) { Reject(r,peer,"invalid ticket"); continue; }
                if(r.Draining || r.Members.size()+r.Reservations.size()>=r.Capacity ||
                   it->second.Deadline<Clock::now() || !r.NextPlayer)
                {
                    r.Lease.Release(onlineId);
                    Reject(r,peer,"server unavailable");
                    continue;
                }
                Welcome(r,peer,r.NextPlayer++,it->second.InitialReady,onlineId);
            }
        }

        void Handle(Runtime& s,const HubEvent& e)
        {
            auto& r=*s.Current;
            auto peer=e.Peer;
            if(e.Type==HubEvent::Kind::Open)
            {
                r.Links.emplace(peer,Link{});
                s.Locked=true;
                if(!r.Authority())
                {
                    r.Remote=peer;
                    const auto schema=s.Schema(true),level=CatalogLevel();
                    if(schema.size()>MaxSchemaBytes || level.size()>MaxLevelBytes)
                    { s.Fail("network protocol or level identity too long"); return; }
                    Writer hello(Kind::Hello);
                    hello.U32(WireVersion).Text(schema+'\0'+level).Text(s.ResumeKey)
                         .Text(s.Ticket.empty()?s.Admission:s.Ticket).U8(s.AutoReady);
                    if(e.SupportsFieldOffers) OfferBindings(s,r.Links.at(peer),hello);
                    if(hello.Data.size()>MaxControlBytes) { s.Fail("network protocol too long"); return; }
                    r.Write(peer,hello.Data);
                    s.Ticket.clear();
                }
                return;
            }
            if(e.Type!=HubEvent::Kind::Message)
            {
                if(r.Authority()) Disconnected(r,peer,true);
                else s.Fail(e.Reason.empty()?"host disconnected":e.Reason);
                return;
            }
            auto iter=r.Links.find(peer);
            if(iter==r.Links.end() || iter->second.Closing) return;
            auto& link=iter->second;
            Reader in(e.Data);
            const auto type=Kind(in.U8());
            const bool authority=r.Authority();
            if(e.Lane!=Channel::Control && type!=Kind::Message && type!=Kind::Transform)
                throw std::invalid_argument("control lane required");
            if(authority && !link.Player)
            {
                if(type!=Kind::Hello) throw std::invalid_argument("hello expected");
                return Admit(s,peer,in);
            }
            if(!authority && (type==Kind::Reject || type==Kind::Kick))
            {
                auto error=in.Text(96); in.End(); s.ResumeKey.clear();
                s.Fail(error);
                return;
            }
            if(!authority && type==Kind::Welcome && !r.Local)
            {
                r.Local=in.U32(); r.Epoch=in.U32(); r.Capacity=in.U32();
                s.ResumeKey=in.Text(48);
                r.PendingLevel=in.Text(192);
                if(r.PendingLevel.empty()) r.ActiveLevel=CatalogLevel();
                ReadConfirmation(s,link,in);
                r.Barrier=!r.PendingLevel.empty();
                r.BarrierDeadline=Clock::now()+35s;
                if(!r.Local || !r.Epoch || !r.Capacity || r.Capacity>MaxPlayers || s.ResumeKey.size()!=48)
                    throw std::invalid_argument("invalid welcome");
                link.Epoch=r.Epoch;
                r.Replication.Reset(r.Epoch);
                r.Notify({Notice::Connected,r.Local});
                return;
            }
            if(!authority && !r.Local)
            {
                if(e.Lane==Channel::Realtime) return;
                throw std::invalid_argument("welcome expected");
            }
            if(authority && (type==Kind::Leave || type==Kind::Suspend))
            {
                in.End(); r.Hub.Drop(peer); Disconnected(r,peer,type==Kind::Suspend); return;
            }
            const auto epoch=in.U32();
            if(!authority && type==Kind::Scene && epoch==r.Epoch+1 && epoch)
            {
                if(r.Barrier) throw std::invalid_argument("overlapping level transition");
                r.PendingLevel=in.Left()?in.Text(192):std::string{};
                r.Barrier=!r.PendingLevel.empty();
                r.BarrierDeadline=Clock::now()+35s;
                in.End();
                r.ResetScene(epoch);
                ResetSimulationBindings();
                for(auto& [id,m]:r.Members) m.Ready=false;
                r.State=Phase::Waiting;
                return;
            }
            if(epoch!=r.Epoch) { ++r.Rejected; return; }
            if(!authority && type==Kind::RequestLimited)
            {
                const auto id=in.U32();
                const auto object=in.U64(),seq=in.U64();
                in.End();
                auto rule=s.Rules.find(id);
                if(!seq || rule==s.Rules.end() || rule->second.Kind!=MessageKind::Request ||
                   rule->second.Realtime || (!rule->second.Rate && !rule->second.Bandwidth))
                    throw std::invalid_argument("invalid request rejection");
                // Keep rejections out of the authority-only request handler.
                r.Notify({Notice::RateLimited,0,id,object,seq});
                return;
            }
            if(authority && type==Kind::LevelLoaded)
            {
                const auto ready=in.U8(); in.End();
                if(!link.LoadingLevel || ready>1) throw std::invalid_argument("unexpected level acknowledgement");
                link.LoadingLevel=false;
                link.Epoch=r.Epoch;
                r.Members.at(link.Player).Ready=ready!=0;
                if(!r.Barrier) r.Write(peer,Writer(Kind::LevelStart).U32(epoch).Data);
                r.RosterDirty=true;
                return;
            }
            if(!authority && type==Kind::LevelStart)
            {
                in.End();
                if(!r.Barrier || !r.PendingLevel.empty()) throw std::invalid_argument("level not loaded");
                r.Barrier=false;
                return;
            }
            if(authority && link.LoadingLevel) { ++r.Rejected; return; }
            if(authority && type==Kind::Ready)
            {
                auto ready=in.U8(); in.End();
                if(ready>1) throw std::invalid_argument("bad ready");
                link.Epoch=r.Epoch;
                auto& member=r.Members.at(link.Player);
                if(member.Ready!=bool(ready)) { member.Ready=ready!=0; r.RosterDirty=true; }
                return;
            }
            if(!authority && type==Kind::Roster)
            {
                auto count=in.U32();
                if(!count || count>r.Capacity) throw std::invalid_argument("invalid roster");
                std::map<uint32_t,Member> members;
                while(count--)
                {
                    uint32_t id=in.U32(); auto ready=in.U8();
                    if(!id || ready>1 || !members.emplace(id,Member{0,bool(ready),{}}).second)
                        throw std::invalid_argument("invalid member");
                }
                in.End();
                if(!members.count(r.Local)) throw std::invalid_argument("not a member");
                r.Members=std::move(members);
                r.State=!r.Barrier && r.ReadyCount()==r.Members.size()?Phase::Playing:Phase::Waiting;
                if(!r.Barrier) s.History[s.Serial]=OperationState::Succeeded;
                s.NextReport={};
                r.Notify({Notice::Members});
                return;
            }
            if(!authority && type==Kind::Baseline)
            {
                while(in.Left())
                {
                    const auto length=in.U32();
                    const auto* start=in.Take(length);
                    if(length<25 || start[0]!=uint8_t(Kind::Message)) throw std::invalid_argument("invalid baseline");
                    HubEvent field;
                    field.Type=HubEvent::Kind::Message;
                    field.Peer=peer;
                    field.Lane=Channel::Control;
                    field.Data.assign(start,start+length);
                    Reader item(field.Data);
                    item.U8(); item.U32();
                    auto rule=s.Rules.find(item.U32());
                    if(rule==s.Rules.end() || rule->second.Kind!=MessageKind::Field)
                        throw std::invalid_argument("invalid baseline rule");
                    Handle(s,field);
                }
                return;
            }
            if(!authority && type==Kind::RevokeFields)
            {
                if(!in.Left() || in.Left()%12 || in.Left()>12*MaxFields)
                    throw std::invalid_argument("invalid field withdrawal batch");
                while(in.Left())
                {
                    const auto object=in.U64();
                    const auto field=in.U32();
                    if(!object || !link.Agreed.count(field)) throw std::invalid_argument("invalid field withdrawal");
                    r.Bound.Forget(object,field);
                }
                return;
            }
            if(!authority && (type==Kind::Forget || type==Kind::Despawn))
            {
                auto object=in.U64(); auto field=in.U32(); in.End();
                if(!field || s.Bindings.count(field)) r.Bound.Forget(object,field);
                if(!field || !s.Bindings.count(field)) r.Notify({Notice::Removed,0,field,object},true);
                return;
            }
            if(type==Kind::Transform || type==Kind::Hide || type==Kind::Spawn || type==Kind::Ack || type==Kind::Resync)
            {
                if(authority != (type==Kind::Ack || type==Kind::Resync))
                    throw std::invalid_argument("wrong replication direction");
                if(type==Kind::Hide)
                {
                    auto copy=in;
                    r.Bound.Forget(copy.U64(),0);
                }
                r.Replication.Receive(type,in,link.Player,[&](const Bytes& reply){return r.Write(peer,reply);});
                return;
            }
            if(type!=Kind::Message && type!=Kind::AutoField) throw std::invalid_argument("invalid packet");
            const auto id=in.U32();
            const auto object=in.U64();
            const auto seq=in.U64();
            auto rule=s.Rules.find(id);
            const bool automatic=type==Kind::AutoField;
            const auto fieldOnly=automatic?in.U8():0;
            if(automatic!=(s.Bindings.count(id)!=0) || (automatic && !link.Agreed.count(id)) || fieldOnly>1 ||
               rule==s.Rules.end() || !seq || in.Left()>rule->second.Limit ||
               (e.Lane==Channel::Realtime)!=rule->second.Realtime ||
               authority!=(rule->second.Kind==MessageKind::Request))
                throw std::invalid_argument("message rejected");
            if(authority && (r.Barrier || link.Epoch!=r.Epoch || !r.Members.at(link.Player).Ready))
            { ++r.Rejected; return; }
            if(rule->second.Kind!=MessageKind::Field)
            {
                auto& last=r.Last[{link.Player,id}];
                if(seq<=last) { ++r.Rejected; return; }
                if(authority)
                {
                    if(!r.AdmitMessage(rule->second,id,link.Player,uint32_t(e.Data.size()),0,0))
                    {
                        ++r.Rejected;
                        if(!rule->second.Realtime)
                            r.Write(peer,Writer(Kind::RequestLimited).U32(epoch).U32(id).U64(object).U64(seq).Data);
                        return;
                    }
                    r.Charge(rule->second,id,link.Player,uint32_t(e.Data.size()));
                }
                last=seq;
            }
            auto size=in.Left();
            auto bytes=in.Take(size);
            if(auto it=s.Bindings.find(id);it!=s.Bindings.end())
            {
                r.Bound.Receive(it->second,object,id,seq,fieldOnly!=0,Bytes(bytes,bytes+size));
                return;
            }
            auto notice=authority ? Notice::Request :
                (rule->second.Kind==MessageKind::Event ? Notice::Event : Notice::Field);
            r.Notify({notice,link.Player,id,object,seq,Bytes(bytes,bytes+size)},true);
        }

        bool Number(const char* text,uint32_t max,uint32_t& out)
        {
            if(!text || !*text) return false;
            auto end=text+std::strlen(text);
            auto result=std::from_chars(text,end,out);
            return result.ec==std::errc{} && result.ptr==end && out<=max;
        }
        void Report(Runtime& s)
        {
            auto now=Clock::now();
            if(s.NextReport>now) return;
            s.NextReport=now+100ms;
            std::error_code ec;
            if(!s.StopPath.empty() && std::filesystem::exists(s.StopPath,ec)) s.Stop=true;
            if(!s.DrainPath.empty() && !s.Current->Draining && std::filesystem::exists(s.DrainPath,ec))
                NetSession::Get().Drain();
            if(s.Trace.is_open() && s.Current->Mode!=Role::Offline)
            {
                s.Redacted=true;
                const std::string frame=NetSession::Get().Status();
                s.Redacted=false;
                s.TraceSize+=frame.size()+1;
                if(s.TraceSize<=16u*1024u*1024u)
                {
                    s.Trace<<frame<<'\n';
                    s.Trace.flush();
                }
                if(!s.Trace || s.TraceSize>=16u*1024u*1024u) s.Trace.close();
            }
            if(s.StatusPath.empty()) return;
            auto tmp=s.StatusPath;
            tmp += ".tmp";
            std::ofstream file(tmp,std::ios::binary|std::ios::trunc);
            file<<NetSession::Get().Status()<<'\n';
            file.close();
            if(file) MoveFileExW(tmp.c_str(),s.StatusPath.c_str(),MOVEFILE_REPLACE_EXISTING);
        }
    }

    NetSession& NetSession::Get() { static NetSession instance; return instance; }
    const char* NetSession::RoomService() const { return StateData().RoomService.c_str(); }
    uint32_t NetSession::StreamingAnchorPriority(uint64_t object) const
    {
        return IsAuthority()?Current().Replication.StreamingAnchorPriority(object):0;
    }
    bool NetSession::UseRoomService(const char* service)
    {
        auto& s=StateData();
        if(!service || !*service || GetRole()!=Role::Offline || !s.ResumeKey.empty()) return false;
        const std::string value=service;
        const bool adapter=value.compare(0,9,"platform:")==0;
        auto name=adapter?value.substr(9):value;
        if(name.empty() || name.size()>64 || name.find_first_not_of(
                "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-")!=std::string::npos)
            return false;
        if(adapter && (OnlineCapabilities(name.c_str()) & (Rooms|Signaling))!=(Rooms|Signaling))
        {
            s.Error="room provider requires rooms and signaling capabilities";
            return false;
        }
        s.RoomService=value;
        return true;
    }
    bool NetSession::ConfigureTransport(PathPolicy policy,NetworkPreset preset)
    {
        if(GetRole()!=Role::Offline || policy>PathPolicy::Relay || preset>NetworkPreset::Poor) return false;
        auto& s=StateData();
        ConnectOptions rtc;
        rtc.RelayOnly=policy==PathPolicy::Relay;
        if(policy!=PathPolicy::Direct)
        {
            auto env=[](const char* name){auto value=std::getenv(name);return std::string(value?value:"");};
            rtc.TurnHost=env("WE_TURN_HOST"); rtc.TurnUser=env("WE_TURN_USER");
            rtc.TurnPassword=env("WE_TURN_PASSWORD");
            uint32_t port=0;
            if(!Number(env("WE_TURN_PORT").c_str(),65535,port) || !port || rtc.TurnHost.empty() ||
               rtc.TurnUser.empty() || rtc.TurnPassword.empty())
            {
                s.Error="missing relay settings";
                s.TransportInvalid=true;
                return false;
            }
            rtc.TurnPort=uint16_t(port);
        }
        s.TransportInvalid=false;
        s.Rtc=std::move(rtc);
        s.Preset=preset;
        s.Error.clear();
        return true;
    }
    Role NetSession::GetRole() const {return Current().Mode;}
    void Diagnostics::RecordCorrection(float metres)
    {
        auto& r=Current();
        const double distance=static_cast<double>(metres)*1000.0;
        if(r.Mode!=Role::Client || !(distance>=0.5 && distance<static_cast<double>(UINT64_MAX))) return;
        const auto mm=static_cast<uint64_t>(distance+0.5);
        ++r.Corrections;
        r.PeakCorrectionMm=std::max(r.PeakCorrectionMm,mm);
    }
    Phase NetSession::State() const {return Current().State;}
    uint32_t NetSession::LocalId() const {return Current().Local;}
    uint16_t NetSession::Port() const {return Current().Port;}
    uint64_t NetSession::Tick() const {return Current().Step;}
    uint32_t NetSession::SceneEpoch() const {return Current().Epoch;}
    bool NetSession::IsAuthority() const {return Current().Authority();}
    bool NetSession::CanHost() const {return !StateData().ClientOnly;}
    uint32_t NetSession::PlayerCount() const {return uint32_t(Current().Members.size());}
    uint64_t NetSession::SessionGeneration() const {return StateData().Generation;}
    bool NetSession::CanResume() const
    {
        return GetRole()==Role::Offline && !StateData().ResumeKey.empty();
    }
    bool NetSession::RetainsPlayer(uint32_t player) const
    {
        const auto& r=Current();
        if(!player || !r.Authority()) return false;
        if(r.Members.count(player)) return true;
        const auto now=Clock::now();
        return std::any_of(r.Reservations.begin(),r.Reservations.end(),[&](const auto& entry) {
            return entry.second.Player==player && entry.second.Until>now;
        });
    }
    uint32_t NetSession::PlayerAt(uint32_t index) const
    {
        auto& members=Current().Members;
        return index<members.size()?std::next(members.begin(),index)->first:0;
    }
    bool NetSession::Ready(uint32_t player) const
    {
        auto& members=Current().Members;
        auto it=members.find(player);
        return it!=members.end() && it->second.Ready;
    }
    const char* NetSession::Error() const {return StateData().Error.c_str();}
    const char* NetSession::ErrorCode() const
    {
        const auto& s=StateData();
        if(!s.ConfigError.empty() && s.ConfigError==s.Error) return "configuration";
        return ClassifyFailure(s.Error).Code;
    }
    bool NetSession::CanRetry() const {return ClassifyFailure(StateData().Error).Retry;}
    bool NetSession::StopRequested() const {return StateData().Stop;}

    NetOperation NetSession::Host(uint16_t port,uint32_t capacity,const char* bind,bool dedicated)
    {
        return Listen(port,capacity,bind,dedicated,nullptr,nullptr);
    }
    NetOperation NetSession::HostRoom(const char* code,const char* token,uint32_t capacity)
    {
        if(!code || !*code || std::strlen(code)>64) return 0;
        return Listen(0,capacity,"127.0.0.1",false,code,token);
    }
    NetOperation NetSession::Listen(uint16_t port,uint32_t capacity,const char* bind,bool dedicated,
                                    const char* room,const char* token)
    {
        auto& s=StateData();
        if(GetRole()!=Role::Offline) return 0;
        s.ClearRound();
        auto op=s.Begin();
        s.Generation=op;
        auto& r=Current();
        if(s.TransportInvalid) { s.Fail("missing relay settings"); return op; }
        if(s.ClientOnly || !s.ConfigError.empty())
        { s.Fail(s.ClientOnly?"client package cannot host":s.ConfigError); return op; }
        if(!bind || capacity<1 || capacity>MaxPlayers)
        { s.Fail("invalid host settings"); return op; }
        if(room)
        {
            if(!r.Room.Start(r.Hub,true,capacity+4,s.Rtc,room,token))
            { s.Fail(r.Room.Error()); return op; }
        }
        else if(!r.Hub.Listen(bind,port,capacity+4,s.Rtc))
        { s.Fail(r.Hub.Error()); return op; }
        r.Mode=dedicated?Role::Server:Role::Host;
        r.State=Phase::Waiting;
        r.ActiveLevel=CatalogLevel();
        r.Capacity=capacity;
        r.Port=r.Hub.Port();
        if(dedicated && !r.Lease.Start(bind,r.Port,capacity,s.ContentVersion))
        { s.Fail("online server registration configuration rejected"); return op; }
        if(!dedicated)
        {
            r.Local=r.NextPlayer++;
            r.Members.emplace(r.Local,Member{0,s.AutoReady,{}});
        }
        s.ResumeKey.clear();
        if(!room && !s.Rtc.RelayOnly && s.Admission.empty() && !r.Lease.Enabled())
            r.Advert.Advertise(bind,LanDiscovery::DefaultPort,{"",WireVersion,r.Port,uint16_t(r.Members.size()),uint16_t(capacity)});
        r.RosterDirty=true;
        if(!room) s.History[op]=OperationState::Succeeded;
        s.NextReport={};
        Report(s);
        return op;
    }

    NetOperation NetSession::Join(const char* ipv4,uint16_t port)
    {
        if(GetRole()!=Role::Offline) return 0;
        auto& s=StateData();
        s.RoomCode.clear(); s.RoomToken.clear(); s.ResumeSequence=0;
        s.Address=ipv4?ipv4:"";
        s.Port=port;
        s.ResumeKey.clear();
        return Resume();
    }
    NetOperation NetSession::JoinRoom(const char* code,const char* token)
    {
        if(GetRole()!=Role::Offline || !code || !*code || std::strlen(code)>64 ||
           (token && std::strlen(token)>512)) return 0;
        auto& s=StateData();
        s.RoomCode=code;
        s.RoomToken=token?token:"";
        s.ResumeKey.clear();
        s.ResumeSequence=0;
        s.Address.clear(); s.Port=0;
        return Resume();
    }
    NetOperation NetSession::JoinTicket(const char* ipv4,uint16_t port,const char* ticket)
    {
        if(GetRole()!=Role::Offline || !ticket || !*ticket || std::strlen(ticket)>512) return 0;
        auto& s=StateData();
        s.Ticket=ticket;
        const auto op=Join(ipv4,port);
        if(!op || Operation(op)==OperationState::Failed) s.Ticket.clear();
        return op;
    }
    const char* NetSession::OnlinePlayer(uint32_t player) const
    {
        auto& r=Current();
        auto it=r.Members.find(player);
        return it==r.Members.end()?"":it->second.OnlineId.c_str();
    }
    void NetSession::Drain()
    {
        auto& r=Current();
        if(r.Mode!=Role::Server || r.Draining) return;
        r.Draining=true;
        r.Advert.Stop();
        if(r.Lease.Enabled()) r.Lease.Drain();
    }
    NetOperation NetSession::Resume()
    {
        auto& s=StateData();
        if(GetRole()!=Role::Offline) return 0;
        s.ClearRound();
        auto op=s.Begin();
        if(s.ResumeKey.empty()) s.Generation=op;
        auto& r=Current();
        if(s.TransportInvalid) { s.Fail("missing relay settings"); return op; }
        if(!s.ConfigError.empty()) { s.Fail(s.ConfigError); return op; }
        if(!s.RoomCode.empty())
        {
            if(!r.Room.Start(r.Hub,false,1,s.Rtc,s.RoomCode.c_str(),s.RoomToken.empty()?nullptr:s.RoomToken.c_str()))
            { s.Fail(r.Room.Error()); return op; }
        }
        else if(!r.Hub.Dial(s.Address,s.Port,s.Rtc))
        { s.Fail(r.Hub.Error()); return op; }
        r.Mode=Role::Client;
        r.Sequence=s.ResumeSequence;
        r.Port=s.Port;
        r.State=Phase::Connecting;
        r.Deadline=Clock::now()+20s;
        s.NextReport={};
        return op;
    }
    OperationState NetSession::Operation(NetOperation id) const
    {
        auto& history=StateData().History;
        auto it=history.find(id);
        return it==history.end()?OperationState::Unknown:it->second;
    }
    bool NetSession::Cancel(NetOperation id)
    {
        if(!id || id!=StateData().Serial || Operation(id)!=OperationState::Pending) return false;
        Leave(); return true;
    }
    bool NetSession::SetReady(bool ready)
    {
        auto& r=Current();
        if(!r.Local || !r.Online() || r.Barrier) return false;
        if(r.Authority()) { r.Members.at(r.Local).Ready=ready; r.RosterDirty=true; return true; }
        return r.Write(r.Remote,Writer(Kind::Ready).U32(r.Epoch).U8(ready).Data);
    }
    bool NetSession::Kick(uint32_t player)
    {
        auto& r=Current();
        if(!r.Authority() || player==r.Local || !r.Members.count(player)) return false;
        auto peer=r.Members.at(player).Peer;
        r.Write(peer,Writer(Kind::Kick).Text("kicked").Data);
        auto& link=r.Links.at(peer);
        link.Closing=true;
        link.Deadline=Clock::now()+500ms;
        link.Player=0;
        const auto& onlineId=r.Members.at(player).OnlineId;
        if(!onlineId.empty()) r.Lease.Release(onlineId);
        r.Members.erase(player);
        r.Revoke(player);
        r.ForgetPlayer(player);
        r.RosterDirty=true;
        return true;
    }
    bool NetSession::Suspend()
    {
        auto& r=Current();
        auto& s=StateData();
        if(r.Mode!=Role::Client || !r.Online() || !r.Remote || s.ResumeKey.empty()) return false;
        r.Write(r.Remote,Writer(Kind::Suspend).Data);
        s.ResumeSequence=r.Sequence;
        s.ClearRound();
        s.NextReport={};
        Report(s);
        return true;
    }
    void NetSession::Leave()
    {
        auto& s=StateData();
        if(Current().Mode==Role::Client && Current().Remote)
            Current().Write(Current().Remote,Writer(Kind::Leave).Data);
        if(Operation(s.Serial)==OperationState::Pending) s.History[s.Serial]=OperationState::Cancelled;
        s.ClearRound();
        s.Generation=0;
        s.Error.clear();
        s.ResumeKey.clear();
        s.Admission.clear();
        s.Ticket.clear();
        s.RoomCode.clear(); s.RoomToken.clear(); s.ResumeSequence=0;
        s.Address.clear(); s.Port=0;
        s.NextReport={};
        Report(s);
    }
    void NetSession::Shutdown()
    {
        auto& s=StateData();
        Leave();
        s.Browser.Stop();
        if(s.Used && !PeerHub::ShutdownWorkers()) WLD_CORE_ERROR("Network workers did not shut down cleanly");
        s.Rules.clear(); s.History.clear(); s.Bindings.clear(); s.Optional.clear();
        s.ReplicationBudget=0; s.RecordPoses=false;
        s.Searching=s.AutoReady=s.Stop=s.Used=false;
        s.ContentVersion=Version;
        s.Retired.clear(); s.ConfigError.clear(); s.ClientOnly=false;
        s.Rtc={};
        s.RoomService="online";
        s.TransportInvalid=false; s.Preset=NetworkPreset::Off;
        s.Protocol.clear(); s.Admission.clear(); s.Address.clear(); s.Port=0;
        s.StopPath.clear(); s.StatusPath.clear(); s.DrainPath.clear();
        if(s.Trace.is_open()) s.Trace.close();
        s.TraceSize=0;
    }
    bool NetSession::Discover(const char* address)
    {
        auto& s=StateData();
        s.Searching=address && s.Browser.Query(address);
        return s.Searching;
    }
    const char* NetSession::NextRoom()
    {
        auto& s=StateData();
        LanRoom room;
        if(!s.Browser.Poll(room)) return nullptr;
        std::ostringstream out;
        out<<"{\"address\":\""<<room.Address<<"\",\"port\":"<<room.Port<<",\"players\":"<<room.Players
           <<",\"capacity\":"<<room.Capacity<<",\"version\":"<<room.Protocol<<'}';
        s.RoomBuffer=out.str();
        return s.RoomBuffer.c_str();
    }

    const char* NetSession::Status() const
    {
        auto& s=StateData();
        auto& r=Current();
        uint64_t sent=0,received=0,dropped=r.Dropped,queued=r.Queued;
        uint32_t rtt=0;
        uint64_t deferred=0;
        Path path=Path::Unknown;
        for(const auto& [peer,link]:r.Links)
        {
            const auto stats=r.Hub.Stats(peer);
            if(link.Player) deferred+=r.Replication.Deferred(link.Player);
            sent+=stats.BytesSent; received+=stats.BytesReceived;
            dropped+=stats.DroppedRealtime;
            queued+=stats.BufferedBytes+stats.QueuedBytes+link.PendingBytes;
            rtt=std::max(rtt,stats.RttMs);
            if(stats.Route==Path::Relay || path==Path::Unknown) path=stats.Route;
        }
        const char* route=path==Path::Direct?"direct":path==Path::Relay?"relay":"unknown";
        const size_t samples=static_cast<size_t>(std::min<uint64_t>(r.Samples,r.FixedTimes.size()));
        auto sorted=r.FixedTimes;
        std::sort(sorted.begin(),sorted.begin()+samples);
        auto percentile=[&](size_t pc){return samples?sorted[(samples*pc+99)/100-1]:0u;};
        std::ostringstream out;
        out<<"{\"version\":"<<Version<<",\"wireVersion\":"<<WireVersion;
        if(!s.Redacted)
            out<<",\"roomFrozen\":"<<(r.Room.Frozen()?"true":"false")
               <<",\"errorCode\":\""<<ErrorCode()<<"\",\"retryable\":"<<(CanRetry()?"true":"false")
               <<",\"loadingLevel\":"<<(r.Barrier?"true":"false")
               <<",\"activeLevel\":"<<Json::MakeString(r.ActiveLevel).Dump()
               <<",\"pathPolicy\":\""<<(s.Rtc.RelayOnly?"relay":s.Rtc.TurnHost.empty()?"direct":"prefer")
               <<"\",\"emulation\":\""<<(s.Preset==NetworkPreset::Poor?"poor":s.Preset==NetworkPreset::Typical?"typical":"off")
               <<"\",\"delayed\":"<<r.Delayed<<",\"simulatedLoss\":"<<r.SimulatedLoss<<",\"extraLag\":"<<r.ExtraLag;
        out<<",\"replicationBudget\":"<<s.ReplicationBudget<<",\"replicationDeferred\":"<<deferred;
        if(s.Redacted && s.RecordPoses && r.Authority()) out<<r.Poses;
        out<<",\"elapsedMs\":"
           <<std::chrono::duration_cast<std::chrono::milliseconds>(
               Clock::now()-(s.Redacted?s.TraceStarted:r.Started)).count()
           <<",\"role\":\""<<ModeName(r.Mode)<<"\",\"state\":\""<<PhaseName(r.State)
           <<"\",\"error\":"<<Json::MakeString(s.Redacted?"":s.Error).Dump()<<",\"players\":"<<r.Members.size()
           <<",\"ready\":"<<r.ReadyCount()<<",\"local\":"<<r.Local<<",\"port\":"<<r.Port
           <<",\"sent\":"<<sent<<",\"received\":"<<received<<",\"rtt\":"<<rtt
           <<",\"route\":\""<<route<<"\",\"scene\":"<<r.Epoch<<",\"tick\":"<<r.Step
           <<",\"dropped\":"<<dropped<<",\"queued\":"<<queued<<",\"rejected\":"<<r.Rejected<<",\"throttled\":"<<r.Throttled
           <<",\"corrections\":"<<r.Corrections<<",\"peakCorrectionMm\":"<<r.PeakCorrectionMm
           <<",\"lease\":\""<<r.Lease.Status()<<"\",\"draining\":"<<(r.Draining?"true":"false")
           <<",\"signaling\":\""<<(r.Room.Enabled()?"room":"direct")<<"\",\"roomReady\":"<<(r.Room.Ready()?"true":"false")
           <<",\"fixedSamples\":"<<samples<<",\"fixedP95Us\":"<<percentile(95)<<",\"fixedP99Us\":"<<percentile(99)
           <<",\"members\":[";
        bool first=true;
        for(const auto& [id,member]:r.Members)
        {
            if(!first) out<<',';
            first=false;
            out<<"{\"player\":"<<id<<",\"ready\":"<<(member.Ready?"true":"false");
            if(!s.Redacted && !member.OnlineId.empty())
                out<<",\"onlineId\":"<<Json::MakeString(member.OnlineId).Dump();
            out<<'}';
        }
        out<<"],\"truncated\":"<<(r.Truncated?"true":"false")<<",\"traffic\":[";
        first=true;
        for(const auto& [key,c]:r.Counters)
        {
            const auto& [peer,id,object]=key;
            if(!first) out<<',';
            first=false;
            out<<"{\"peer\":"<<peer<<",\"id\":"<<id<<",\"object\":\""<<object
               <<"\",\"in\":"<<c.Received<<",\"out\":"<<c.Sent<<",\"baseline\":"<<c.Baseline
               <<",\"delta\":"<<c.Delta<<",\"resync\":"<<c.Resync;
            // A byte counter survives Hide. The live inspector must also
            // check that the receiving ECS still holds this override.
            if(!s.Redacted && r.Mode==Role::Client && object && (!id || s.Bindings.count(id)))
                out<<",\"applied\":"<<((id?r.Bound.Applied(object,id):r.Replication.Applied(object))?"true":"false");
            out<<'}';
        }
        out<<"]}";
        s.JsonBuffer=out.str();
        return s.JsonBuffer.c_str();
    }
    bool NetSession::NextScene()
    {
        auto& r=Current();
        if(!r.Authority() || r.Epoch==UINT32_MAX || r.Barrier || !r.PendingLevel.empty()) return false;
        for(const auto& entry:r.Links) if(entry.second.LoadingLevel) return false;
        r.ResetScene(r.Epoch+1);
        ResetSimulationBindings();
        for(auto& [peer,m]:r.Members) m.Ready=false;
        r.State=Phase::Waiting;
        r.Broadcast(Writer(Kind::Scene).U32(r.Epoch).Data);
        r.RosterDirty=true;
        return true;
    }
    bool NetSession::Travel(const char* levelId)
    {
        auto& r=Current();
        auto* app=Gameplay::GameApp::TryGet();
        if(!app || !levelId || !*levelId || std::strlen(levelId)>192 || !r.Authority() ||
           r.Epoch==UINT32_MAX || r.Barrier || !r.PendingLevel.empty()) return false;
        for(const auto& entry:r.Links) if(entry.second.LoadingLevel) return false;
        auto& levels=app->Levels();
        if(levels.IsLoading() || levels.GetPrimaryLevel()==levelId || !levels.FindLevel(levelId)) return false;
        r.PendingLevel=levelId;
        return true;
    }
    bool NetSession::AdvanceTravel()
    {
        auto& s=StateData();
        auto& r=Current();
        if(!r.Online()) return true;
        if(!r.PendingLevel.empty())
        {
            // A new Hello or a completed ticket check can be processed after
            // Travel was queued. Finish that client's current Welcome first.
            if(r.Authority())
                for(const auto& entry:r.Links) if(entry.second.LoadingLevel) return true;
            auto& levels=Gameplay::GameApp::Get().Levels();
            const std::string destination=r.PendingLevel;
            auto fail=[&] {
                s.Fail("network level activation failed");
                Report(s);
                return false;
            };
            // Resolve only a known catalog ID. No peer can supply a disk path.
            if(destination.find('\0')!=std::string::npos || !levels.FindLevel(destination) || levels.IsLoading())
                return fail();
            // A disconnected player can miss A -> B -> A. A matching label is
            // not proof that the local script and physics state are current.
            if(levels.GetPrimaryLevel()==destination) levels.Unload(destination);
            if(!levels.RequestLoad(destination,false)) return fail();
            if(r.Authority())
            {
                r.Barrier=true;
                r.ResetScene(r.Epoch+1);
                ResetSimulationBindings();
                r.State=Phase::Waiting;
                for(auto& [id,member]:r.Members)
                {
                    member.Ready=!member.Peer && s.AutoReady;
                    if(!member.Peer) continue;
                    auto& link=r.Links.at(member.Peer);
                    link.Epoch=0;
                    link.LoadingLevel=true;
                    link.Deadline=Clock::now()+30s;
                }
                r.Broadcast(Writer(Kind::Scene).U32(r.Epoch).Text(destination).Data);
                r.RosterDirty=true;
            }
            const auto errors=ScriptEngine::GetScriptErrorCount();
            levels.Pump();
            // Level teardown and startup run project code, including Leave.
            if(&Current()!=&r || !Current().Online()) return false;
            if(!levels.GetPrimaryScene() || levels.GetPrimaryLevel()!=destination ||
               ScriptEngine::GetScriptErrorCount()!=errors) return fail();
            r.ActiveLevel=destination;
            r.PendingLevel.clear();
            if(!r.Authority() && !r.Write(r.Remote,Writer(Kind::LevelLoaded).U32(r.Epoch).U8(s.AutoReady).Data))
                return fail();
        }
        if(!r.Barrier) return true;
        if(!r.Authority())
        {
            if(Clock::now()>r.BarrierDeadline) s.Fail("level acknowledgement timeout");
            return false;
        }
        for(const auto& entry:r.Links) if(entry.second.LoadingLevel) return false;
        r.Barrier=false;
        r.Broadcast(Writer(Kind::LevelStart).U32(r.Epoch).Data);
        Roster(r);
        return true;
    }
    bool NetSession::Define(uint32_t id,const char* name,MessageKind kind,uint32_t limit,bool realtime)
    {
        auto& s=StateData();
        if(!name || !*name || std::strlen(name)>64 || !id || id>=65535 || kind>MessageKind::Field ||
           !limit || limit>(realtime?1100u:60000u) || (realtime && kind==MessageKind::Field))
            return false;
        std::string token=name;
        if(token.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.")!=std::string::npos)
            return false;
        const auto scope=ScriptScopeManager::CurrentLoadingScope();
        const auto& source=ScriptScopeManager::CurrentLoadingPath();
        auto old=s.Rules.find(id);
        if(old!=s.Rules.end() && scope && !source.empty() && old->second.Scope &&
           old->second.Source==source && scope!=old->second.Scope &&
           !ScriptScopeManager::IsScopeAlive(old->second.Scope) && !old->second.Handler)
        {
            auto& prev=old->second;
            if(prev.Name!=token || prev.Kind!=kind || prev.Limit!=limit || prev.Realtime!=realtime)
            {
                s.Error="network rule changed, restart the game session: "+token;
                return false;
            }
            prev.Scope=scope;
            return true;
        }
        if(s.Locked || s.Rules.size()>=256) return false;
        bool duplicate=s.Retired.count(id)!=0 || s.Rules.count(id)!=0;
        for(const auto& entry:s.Rules) if(entry.second.Name==token) duplicate=true;
        if(duplicate)
        {
            s.ConfigError="duplicate or retired network rule "+std::to_string(id)+" ("+token+")";
            s.Error=s.ConfigError;
            return false;
        }
        s.Rules.emplace(id,Rule{token,kind,limit,realtime,nullptr,nullptr,source,scope});
        if(s.Schema().size()<=MaxSchemaBytes) return true;
        s.Rules.erase(id);
        s.Error="network protocol too long";
        return false;
    }
    bool NetSession::BindField(uint32_t id,const char* path,const char* valueType,bool ownerOnly)
    {
        auto& s=StateData();
        if(!path || !valueType) return false;
        const auto rule=s.Rules.find(id);
        if(rule==s.Rules.end() || rule->second.Kind!=MessageKind::Field || rule->second.Realtime) return false;
        const std::string full(path);
        const auto dot=full.rfind('.');
        if(dot==full.npos) return false;
        FieldBinding b{full.substr(0,dot),full.substr(dot+1),valueType,ownerOnly};
        if(!b.Valid(rule->second.Limit)) return false;
        for(const auto& [number,prev]:s.Bindings)
        {
            if(number==id) return prev.Path()==full && prev.Type==b.Type && prev.OwnerOnly==ownerOnly;
            if(prev.Path()==full) return false;
        }
        // Level scripts can run after Listen/Join but before the first Open
        // event. Freeze at the same protocol boundary as Define.
        if(s.Locked || s.Bindings.size()>=64) return false;
        for(const auto& entry:s.Current->Fields) if(entry.first.second==id) return false;
        s.Bindings.emplace(id,std::move(b));
        if(s.Schema().size()>MaxSchemaBytes) {s.Bindings.erase(id);return false;}
        return true;
    }
    bool NetSession::SetFieldOptional(uint32_t id,bool optional)
    {
        auto& s=StateData();
        if(!s.Bindings.count(id)) return false;
        if((s.Optional.count(id)!=0)==optional) return true;
        if(s.Locked) return false;
        if(optional) s.Optional.insert(id);
        else s.Optional.erase(id);
        return true;
    }
    bool NetSession::FieldNegotiated(uint32_t id,uint32_t player) const
    {
        const auto& r=Current();
        if(!r.Online()) return false;
        uint32_t peer=r.Remote;
        if(r.Authority())
        {
            auto member=r.Members.find(player);
            if(member==r.Members.end() || !member->second.Peer) return false;
            peer=member->second.Peer;
        }
        else if(player) return false;
        auto link=r.Links.find(peer);
        return link!=r.Links.end() && !link->second.Closing && link->second.Agreed.count(id);
    }
    bool NetSession::SetMessagePolicy(uint32_t id,uint32_t rate,uint32_t bytes,uint32_t priority)
    {
        auto& s=StateData();
        auto it=s.Rules.find(id);
        if(it==s.Rules.end() || it->second.Kind==MessageKind::Field || rate>10000 ||
           bytes>16777216 || (bytes && bytes<it->second.Limit+25) || priority>2) return false;
        auto& rule=it->second;
        if(rule.Rate==rate && rule.Bandwidth==bytes && rule.Priority==priority) return true;
        if(s.Locked || s.Current->Sequence || !s.Current->Limits.empty()) return false;
        const auto previous=rule;
        rule.Rate=rate; rule.Bandwidth=bytes; rule.Priority=priority;
        if(s.Schema().size()<=MaxSchemaBytes) return true;
        rule=previous;
        return false;
    }
    bool NetSession::SetReplicationBudget(uint32_t value)
    {
        if((value && value<1024) || value>16777216 || GetRole()!=Role::Offline) return false;
        StateData().ReplicationBudget=value;
        return true;
    }
    bool NetSession::On(uint32_t id,Receiver handler,void* context)
    {
        auto& rules=StateData().Rules;
        auto it=rules.find(id);
        if(it==rules.end() || (handler && it->second.Handler)) return false;
        it->second.Handler=handler; it->second.Context=context; return true;
    }
    bool NetSession::OnRequired(uint32_t id,Receiver handler,void* context)
    {
        if(handler && On(id,handler,context)) return true;
        auto& s=StateData();
        if(s.ConfigError.empty())
            s.ConfigError="required network handler missing or already bound: "+std::to_string(id);
        s.Fail(s.ConfigError);
        WLD_CORE_ERROR("[network] {}",s.ConfigError);
        return false;
    }
    void NetSession::ResetBindings()
    {
        for(auto& entry:StateData().Rules)
        { entry.second.Handler=nullptr; entry.second.Context=nullptr; }
    }
    bool NetSession::Poll(MessageView& message)
    {
        auto& r=Current();
        if(r.Events.empty()) return false;
        r.LastEvent=std::move(r.Events.front()); r.Events.pop_front();
        r.MarkDelivered(r.LastEvent);
        r.Queued-=r.LastEvent.Body.size();
        message=r.LastEvent.View(); return true;
    }

    bool NetSession::Send(uint32_t id,const void* data,uint32_t size,uint32_t target,uint64_t object,uint64_t request)
    {
        auto& s=StateData(); auto& r=Current();
        auto it=s.Rules.find(id);
        if(!r.Online() || r.Barrier || it==s.Rules.end() || (size && !data) || size>it->second.Limit) return false;
        const auto& rule=it->second;
        const bool clientRequest=rule.Kind==MessageKind::Request;
        if(rule.Kind==MessageKind::Field || (clientRequest && (target || !Ready(r.Local))) ||
           (!clientRequest && (!r.Authority() || (target && !r.Members.count(target))))) return false;
        size_t backlog=0,packets=0;
        if(r.Authority() && (clientRequest || (r.Local && (!target || target==r.Local))))
        {
            backlog=r.Queued;
            packets=r.Inbound.size()+r.Events.size();
        }
        if(!r.Authority() || !clientRequest)
            for(const auto& [peer,link]:r.Links)
            {
                if(r.Authority() && (!link.Player || (target && link.Player!=target))) continue;
                backlog=std::max(backlog,link.PendingBytes);
                packets=std::max(packets,link.Pending.size()+link.Realtime.size());
            }
        if(!r.AdmitMessage(rule,id,0,size+25,backlog,packets)) return false;
        auto seq=request?request:++r.Sequence;
        r.Sequence=std::max(seq,r.Sequence);
        Writer packet(Kind::Message);
        packet.U32(r.Epoch).U32(id).U64(object).U64(seq).Blob(data,size);
        if(!r.Authority())
        {
            if(!r.Write(r.Remote,packet.Data,rule.Realtime)) return false;
            r.Charge(rule,id,0,size+25);
            return true;
        }
        bool accepted=false;
        if(clientRequest || (r.Local && (!target || target==r.Local)))
        {
            if(clientRequest)
            {
                auto& last=r.Last[{r.Local,id}];
                if(seq<=last) { ++r.Rejected; return false; }
                last=seq;
            }
            r.Notify({clientRequest?Notice::Request:Notice::Event,clientRequest?r.Local:0,id,object,seq,
                      Bytes(packet.Data.end()-size,packet.Data.end())},true);
            accepted=!r.Overflow;
        }
        bool ok=true;
        if(!clientRequest) for(const auto& [player,m]:r.Members)
            if(m.Peer && (!target || player==target))
            {
                if(r.Write(m.Peer,packet.Data,rule.Realtime)) accepted=true;
                else ok=false;
            }
        if(accepted) r.Charge(rule,id,0,size+25);
        return ok && !r.Overflow;
    }
    bool NetSession::Publish(uint64_t object,uint32_t field,const void* data,uint32_t size,uint32_t owner)
    {
        auto& r=Current(); auto& rules=StateData().Rules;
        auto it=rules.find(field);
        if(!object || !r.Authority() || StateData().Bindings.count(field) || it==rules.end() || it->second.Kind!=MessageKind::Field ||
           size>it->second.Limit || (size && !data) || (owner && !r.Members.count(owner))) return false;
        auto key=std::make_pair(object,field);
        auto old=r.Fields.find(key);
        if(old==r.Fields.end() && r.Fields.size()>=MaxFields) return false;
        auto seq=++r.Sequence;
        Writer p(Kind::Message);
        p.U32(r.Epoch).U32(field).U64(object).U64(seq).Blob(data,size);
        auto total=r.FieldBytes+p.Data.size()-(old==r.Fields.end()?0:old->second.Packet.size());
        if(total>Budget/2) return false;
        bool ok=true;
        for(const auto& [id,m]:r.Members)
        {
            bool allow=!owner || owner==id;
            bool revoke=!allow && old!=r.Fields.end() && (!old->second.PrivateTo || old->second.PrivateTo==id);
            if(!allow && !revoke) continue;
            if(m.Peer)
            {
                if(allow) ok=r.Write(m.Peer,p.Data) && ok;
                else ok=r.Write(m.Peer,Writer(Kind::Forget).U32(r.Epoch).U64(object).U32(field).Data) && ok;
            }
            else if(allow) r.Notify({Notice::Field,0,field,object,seq,Bytes(p.Data.end()-size,p.Data.end())},true);
            else r.Notify({Notice::Removed,0,field,object},true);
        }
        r.FieldBytes=total;
        r.Fields[key]={owner,std::move(p.Data)};
        return ok;
    }
    uint64_t NetSession::Spawn(Scene& scene,uint64_t prototype,uint32_t owner,uint64_t parent)
    {
        auto& r=Current();
        if(!prototype || !r.Authority() || (owner && !r.Members.count(owner))) return 0;
        return r.Replication.Spawn(scene,prototype,owner,parent);
    }
    bool NetSession::TransferOwner(Scene& scene,uint64_t object,uint32_t owner)
    {
        auto& r=Current();
        if(!object || !r.Authority() || (owner && !r.Members.count(owner))) return false;
        uint32_t previous=0;
        if(!r.Replication.TransferOwner(scene,object,owner,&previous)) return false;
        if(!previous || previous==owner) return true;
        // A private field may contain inventory or other player-specific data.
        // Revoke the old grant, including its reconnect baseline. The game must
        // explicitly publish the new owner's value after the handoff.
        auto member=r.Members.find(previous);
        for(auto it=r.Fields.lower_bound({object,0});it!=r.Fields.end() && it->first.first==object;)
        {
            if(it->second.PrivateTo!=previous) { ++it; continue; }
            const auto id=it->first.second;
            if(member!=r.Members.end())
            {
                if(auto peer=member->second.Peer)
                    r.Write(peer,Writer(Kind::Forget).U32(r.Epoch).U64(object).U32(id).Data);
                else r.Notify({Notice::Removed,0,id,object},true);
            }
            r.FieldBytes-=it->second.Packet.size();
            it=r.Fields.erase(it);
        }
        return true;
    }
    static bool RemovePublishedObject(Round& r,uint64_t object)
    {
        const auto before=r.FieldBytes;
        std::set<uint32_t> recipients;
        for(auto it=r.Fields.lower_bound({object,0});it!=r.Fields.end() && it->first.first==object;)
        {
            for(const auto& m:r.Members)
                if(!it->second.PrivateTo || m.first==it->second.PrivateTo) recipients.insert(m.first);
            r.FieldBytes-=it->second.Packet.size();
            it=r.Fields.erase(it);
        }
        auto packet=Writer(Kind::Despawn).U32(r.Epoch).U64(object).U32(0).Data;
        for(auto player:recipients)
        {
            auto peer=r.Members.at(player).Peer;
            if(peer) r.Write(peer,packet);
            else r.Notify({Notice::Removed,0,0,object},true);
        }
        return before!=r.FieldBytes;
    }
    bool NetSession::Despawn(uint64_t object)
    {
        auto& r=Current();
        if(!object || !r.Authority()) return false;
        std::vector<uint64_t> descendants;
        const bool retired=r.Replication.Retire(object,&descendants);
        for(auto id:descendants) RemovePublishedObject(r,id);
        return RemovePublishedObject(r,object) || retired;
    }
    void NetSession::Pump()
    {
        auto& s=StateData();
        if(s.Searching) s.Browser.Pump();
        auto& r=Current();
        if(r.Mode==Role::Offline)
        {
            if(!s.StopPath.empty() || !s.StatusPath.empty()) Report(s);
            return;
        }
        if(r.Room.Enabled())
        {
            uint32_t admitted=0;
            if(r.Members.size()==2 && r.Local && r.Members.count(r.Local) && r.Links.size()==1)
            {
                const auto& [peer,link]=*r.Links.begin();
                auto member=r.Members.find(link.Player);
                const bool matches=r.Authority()?link.Player && member!=r.Members.end() && member->second.Peer==peer:
                                                r.Remote==peer;
                if(!link.Closing && matches) admitted=peer;
            }
            if(!r.Room.Pump(r.Hub,admitted)) { s.Fail(r.Room.Error()); Report(s); return; }
            if(r.Room.Ready() && r.Authority())
            {
                s.History[s.Serial]=OperationState::Succeeded;
                r.Members.at(r.Local).OnlineId=r.Room.LocalPlayer();
            }
        }
        r.Hub.Pump();
        r.Advert.Pump();
        auto now=Clock::now();
        for(auto it=r.Reservations.begin();it!=r.Reservations.end();)
            if(it->second.Until<=now)
            {
                if(!it->second.OnlineId.empty()) r.Lease.Release(it->second.OnlineId);
                r.ForgetPlayer(it->second.Player);
                it=r.Reservations.erase(it);
            }
            else ++it;
        HubEvent e;
        for(unsigned i=0;i<512 && r.Hub.Poll(e);++i)
        {
            try
            {
                if(e.Type==HubEvent::Kind::Message) r.Count(e.Peer,e.Data,true);
                Handle(s,e);
            }
            catch(const std::exception&)
            {
                if(!r.Authority()) { s.Fail("invalid authority response"); break; }
                ++r.Rejected; r.Hub.Drop(e.Peer); Disconnected(r,e.Peer,false);
            }
            if(r.Mode==Role::Offline) break;
        }
        if(r.Mode==Role::Client && r.State==Phase::Connecting && now>r.Deadline) s.Fail("join timeout");
        if(r.Mode==Role::Server) PumpAdmissions(r);
        std::vector<uint32_t> expired;
        for(auto& [peer,l]:r.Links)
        {
            while(!l.Pending.empty() && l.Pending.front().Due<=now)
            {
                auto& pkt=l.Pending.front().Packet;
                auto result=r.Hub.Send(peer,Channel::Control,pkt.data(),pkt.size());
                if(result==SendResult::Backpressure) break;
                if(result!=SendResult::Accepted) { l.Closing=true; break; }
                r.Count(peer,pkt,false);
                l.PendingBytes-=pkt.size(); l.Pending.pop_front();
            }
            while(!l.Realtime.empty() && l.Realtime.begin()->first<=now)
            {
                const auto& pkt=l.Realtime.begin()->second;
                if(r.Hub.Send(peer,Channel::Realtime,pkt.data(),pkt.size())==SendResult::Accepted)
                    r.Count(peer,pkt,false);
                else ++r.Dropped;
                l.PendingBytes-=pkt.size();
                l.Realtime.erase(l.Realtime.begin());
            }
            if(l.Closing || (r.Authority() && (!l.Player || l.LoadingLevel) && now>l.Deadline))
            {
                if(!l.Closing || l.Player || !r.Authority() || now>l.Deadline) expired.push_back(peer);
            }
        }
        for(auto peer:expired)
        {
            r.Hub.Drop(peer);
            if(!r.Authority()) { s.Fail("reliable send failed"); break; }
            Disconnected(r,peer,false);
        }
        if(r.Overflow) s.Fail("network event queue exhausted");
        if(r.Authority() && r.RosterDirty) Roster(r);
        Report(s);
    }
    void NetSession::FixedStep()
    {
        auto& r=Current();
        if(!r.Online()) return;
        ++r.Step;
        auto count=r.Inbound.size();
        while(count-- && !r.Inbound.empty())
        {
            auto n=std::move(r.Inbound.front()); r.Inbound.pop_front();
            auto& rules=StateData().Rules;
            auto it=rules.find(n.Id);
            if(it!=rules.end() && it->second.Handler)
            {
                r.Queued-=n.Body.size();
                r.MarkDelivered(n);
                auto epoch=r.Epoch;
                it->second.Handler(n.View(),it->second.Context);
                if(&Current()!=&r || Current().Epoch!=epoch) return;
            }
            else r.Events.push_back(std::move(n));
        }
        StepSimulationBindings(r.Step);
    }
    void NetSession::RecordFixedStep(uint32_t microseconds)
    {
        auto& r=Current();
        if(r.Authority()) r.FixedTimes[r.Samples++%r.FixedTimes.size()]=microseconds;
    }
    void NetSession::SyncScene(Scene& scene)
    {
        auto& r=Current();
        if(!r.Online()) return;
        auto& s=StateData();
        try
        {
            r.Bound.Validate(scene,s.Bindings);
            if(!r.Authority())
            {
                r.Replication.Apply(scene);
                r.Bound.Apply(scene,s.Bindings,r.Replication,[&](uint64_t object,uint32_t id,uint64_t seq,const Bytes* value) {
                    // Bound fields update ECS without requiring a gameplay queue consumer.
                    if(s.Rules.at(id).Handler)
                        r.Notify({value?Notice::Field:Notice::Removed,0,id,object,seq,value?*value:Bytes{}},true);
                });
                return;
            }
            r.Replication.Begin(scene,r.Step,r.Epoch);
            if(s.RecordPoses && s.Trace.is_open() && Clock::now()>=r.NextPose)
            {
                r.Poses=PublicPoseSample(scene,r.Replication,r.Step);
                r.NextPose=Clock::now()+100ms;
            }
            for(auto& [peer,l]:r.Links)
                if(l.Player && l.Epoch==r.Epoch && !l.Closing)
                {
                    r.Replication.SendTo(l.Player,[&](const Bytes& packet,bool unreliable){
                        return r.Write(peer,packet,unreliable);
                    });
                    r.Bound.Send(scene,l.Agreed,r.Replication,l.AutoFields,l.Player,r.Epoch,r.Step,r.Sequence,
                        [&](const Bytes& packet){return r.Write(peer,packet);});
                }
        }
        catch(const std::exception& error)
        {
            WLD_CORE_ERROR("[network] scene replication: {}",error.what());
            s.Fail(error.what());
        }
    }

    bool NetSession::ConfigureProject(const char* root)
    {
        auto& s=StateData();
        if(!root || !*root || s.Locked || GetRole()!=Role::Offline) return false;
        auto project=std::filesystem::u8path(root);
        auto rules=s.Rules;
        auto bindings=s.Bindings;
        auto optional=s.Optional;
        auto retired=s.Retired;
        auto readRules=[&](const std::filesystem::path& path) {
            if(!std::filesystem::exists(path)) return;
            if(std::filesystem::file_size(path)>1024*1024) throw std::invalid_argument("protocol exceeds 1 MiB");
            std::ifstream file(path,std::ios::binary);
            std::string text(std::istreambuf_iterator<char>(file),{});
            if(text.compare(0,3,"\xef\xbb\xbf")==0) text.erase(0,3);
            unsigned depth=0;
            bool quoted=false,escape=false;
            for(char c:text)
            {
                if(quoted)
                {
                    if(escape) escape=false;
                    else if(c=='\\') escape=true;
                    else if(c=='"') quoted=false;
                }
                else if(c=='"') quoted=true;
                else if(c=='{' || c=='[') { if(++depth>16) throw std::invalid_argument("protocol nesting"); }
                else if(c=='}' || c==']') { if(!depth--) throw std::invalid_argument("invalid protocol syntax"); }
            }
            if(quoted || depth) throw std::invalid_argument("incomplete protocol");
            std::string error;
            auto doc=Json::Parse(text,&error);
            auto required=[](const Json& obj,const char* name,Json::Type type)->const Json& {
                auto* item=obj.Find(name);
                if(!item || item->type!=type) throw std::invalid_argument(std::string("missing or invalid ")+name);
                return *item;
            };
            auto number=[](const Json& input,uint32_t limit) {
                double n=input.AsNumber(-1);
                if(!(n>=1 && n<=limit) || std::floor(n)!=n) throw std::invalid_argument("invalid protocol number");
                return uint32_t(n);
            };
            if(!doc || number(required(*doc,"version",Json::Type::Number),1)!=1)
                throw std::invalid_argument("unsupported protocol format");
            if(auto* list=doc->Find("retired"))
            {
                if(list->type!=Json::Type::Array || list->Array.size()>65534) throw std::invalid_argument("invalid retired ids");
                for(const auto& v:list->Array)
                {
                    auto id=number(v,65534);
                    if(!s.Retired.insert(id).second || s.Rules.count(id)) throw std::invalid_argument("retired id collision");
                }
            }
            const auto& list=required(*doc,"rules",Json::Type::Array).Array;
            if(list.size()>256) throw std::invalid_argument("too many rules");
            for(auto& row:list)
            {
                auto id=number(required(row,"id",Json::Type::Number),65534);
                auto name=required(row,"name",Json::Type::String).String;
                auto kind=required(row,"kind",Json::Type::String).String;
                auto limit=number(required(row,"limit",Json::Type::Number),60000);
                auto realtime=required(row,"realtime",Json::Type::Bool).Bool;
                if((kind!="request" && kind!="event" && kind!="field") || name.find('\0')!=std::string::npos ||
                   !Define(id,name.c_str(),kind=="request"?MessageKind::Request:
                           kind=="event"?MessageKind::Event:MessageKind::Field,limit,realtime))
                    throw std::invalid_argument("invalid or duplicate rule "+std::to_string(id)+" ("+name+")");
                if(row.Find("rate") || row.Find("bandwidth") || row.Find("priority"))
                {
                    auto option=[&](const char* key,uint32_t max) {
                        const double v=required(row,key,Json::Type::Number).AsNumber(-1);
                        if(!(v>=0 && v<=max) || std::floor(v)!=v) throw std::invalid_argument("invalid message limit");
                        return uint32_t(v);
                    };
                    if(!SetMessagePolicy(id,option("rate",10000),option("bandwidth",16777216),option("priority",2)))
                        throw std::invalid_argument("invalid message policy "+std::to_string(id));
                }
                if(row.Find("bind") || row.Find("valueType") || row.Find("visibility"))
                {
                    const auto& path=required(row,"bind",Json::Type::String).String;
                    const auto& tag=required(row,"valueType",Json::Type::String).String;
                    const auto& visibility=required(row,"visibility",Json::Type::String).String;
                    if((visibility!="relevant" && visibility!="owner") || path.find('\0')!=path.npos ||
                       tag.find('\0')!=tag.npos || !BindField(id,path.c_str(),tag.c_str(),visibility=="owner"))
                        throw std::invalid_argument("invalid field binding "+std::to_string(id)+" ("+name+")");
                }
                if(row.Find("optional") && !SetFieldOptional(id,required(row,"optional",Json::Type::Bool).Bool))
                    throw std::invalid_argument("optional requires a bound field "+std::to_string(id));
            }
        };
        const char* source="network.protocol.json";
        try
        {
            std::ifstream role(project/"network.role");
            std::string value; role>>value;
            s.ClientOnly=value=="client";
            readRules(project/source);
            source="network.generated.json";
            readRules(project/source);
            return true;
        }
        catch(const std::exception& e)
        {
            s.Rules=std::move(rules); s.Retired=std::move(retired); s.Bindings=std::move(bindings);
            s.Optional=std::move(optional);
            s.ConfigError=std::string(source)+": "+e.what();
            s.Error=s.ConfigError;
            return false;
        }
    }

    bool NetSession::StartArguments(int argc,char** argv,bool dedicated)
    {
        auto& s=StateData();
        std::string bind="127.0.0.1",address,room;
        uint32_t port=27777,capacity=8;
        bool host=false,join=false;
        PathPolicy policy=PathPolicy::Direct;
        NetworkPreset preset=NetworkPreset::Off;
        try
        {
            for(int i=1;i<argc;++i)
            {
                const std::string key=argv[i];
                auto next=[&]() -> const char* {
                    if(++i>=argc) throw std::invalid_argument("missing network argument");
                    return argv[i];
                };
                auto read=[&](uint32_t max){
                    uint32_t number=0;
                    if(!Number(next(),max,number) || !number) throw std::invalid_argument("invalid network number");
                    return number;
                };
                if(key=="--net-host") { host=true; port=read(65535); }
                else if(key=="--net-join") { join=true; address=next(); port=read(65535); }
                else if(key=="--net-host-room" || key=="--net-join-room")
                {
                    if(host || join || dedicated) throw std::invalid_argument("conflicting room role");
                    room=next();
                    if(room.empty() || room.size()>64) throw std::invalid_argument("invalid room code");
                    host=key=="--net-host-room"; join=!host;
                }
                else if(key=="--net-bind") bind=next();
                else if(key=="--net-max") capacity=read(MaxPlayers);
                else if(key=="--net-ready") s.AutoReady=true;
                else if(key=="--net-room-service")
                {
                    if(!UseRoomService(next())) throw std::invalid_argument("invalid or unavailable room service");
                }
                else if(key=="--net-version") s.ContentVersion=read(UINT32_MAX);
                else if(key=="--net-status") s.StatusPath=std::filesystem::u8path(next());
                else if(key=="--net-stop") s.StopPath=std::filesystem::u8path(next());
                else if(key=="--net-drain") s.DrainPath=std::filesystem::u8path(next());
                else if(key=="--net-record-poses") s.RecordPoses=true;
                else if(key=="--net-budget")
                {
                    uint32_t amount;
                    if(!Number(next(),16777216,amount) || !SetReplicationBudget(amount))
                        throw std::invalid_argument("replication budget must be 0 or 1024..16777216 B/s");
                }
                else if(key=="--net-trace")
                {
                    auto path=std::filesystem::u8path(next());
                    if(path.extension()!=".jsonl" || std::filesystem::exists(path) || s.Trace.is_open())
                        throw std::invalid_argument("trace requires a new .jsonl file");
                    s.Trace.open(path,std::ios::binary|std::ios::out);
                    if(!s.Trace) throw std::invalid_argument("cannot create trace file");
                    s.TraceStarted=Clock::now();
                }
                else if(key=="--net-relay" || key=="--net-prefer-direct")
                {
                    if(policy!=PathPolicy::Direct) throw std::invalid_argument("conflicting network route");
                    policy=key=="--net-relay"?PathPolicy::Relay:PathPolicy::PreferDirect;
                }
                else if(key=="--net-emulate")
                {
                    const std::string value=next();
                    if(value=="typical") preset=NetworkPreset::Typical;
                    else if(value=="poor") preset=NetworkPreset::Poor;
                    else if(value=="off") preset=NetworkPreset::Off;
                    else throw std::invalid_argument("invalid network emulation preset");
                }
                else if(key=="--net-scene") s.Protocol=next();
            }
            if((host && join) || (dedicated && join)) throw std::invalid_argument("conflicting network roles");
            if(s.RecordPoses && (!s.Trace.is_open() || (!dedicated && !host)))
                throw std::invalid_argument("pose recording requires an authority trace");
            if(!ConfigureTransport(policy,preset)) throw std::invalid_argument("missing relay settings");
            if(!dedicated && !host && !join) return true;
            auto env=[](const char* name){auto value=std::getenv(name);return std::string(value?value:"");};
            s.Admission=env("WE_NET_ADMISSION");
            if(s.Admission.size()>512) throw std::invalid_argument("invalid admission settings");
            auto op=!room.empty() ? (join?JoinRoom(room.c_str(),nullptr):HostRoom(room.c_str(),nullptr,capacity))
                : join?Join(address.c_str(),uint16_t(port)):Host(uint16_t(port),capacity,bind.c_str(),dedicated);
            Report(s);
            return op && Operation(op)!=OperationState::Failed;
        }
        catch(const std::exception& e) { s.Fail(e.what()); Report(s); return false; }
    }
}
