#include "World/Network/RoomSignaling.h"
#include "World/Network/PeerHub.h"
#include "World/Network/ServiceClient.h"
#include "World/WUI/WuiJson.h"

#include <Windows.h>
#include <bcrypt.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <deque>
#include <map>
#include <set>
#include <string_view>
#include <utility>

namespace World::Network
{
    namespace
    {
        using Clock = std::chrono::steady_clock;
        using namespace std::chrono_literals;
        using Json = Wui::JsonValue;
        constexpr size_t MaxSignal = 16384; // WorldOnline measures the JSON string, including quotes.
        constexpr size_t MaxMembers = 64;
        constexpr size_t MaxMailbox = 32;
        constexpr auto PollInterval = 200ms;
        constexpr auto MembershipTimeout = 6s;

        std::string Field(const Json& object, const char* name)
        {
            const auto* value = object.Find(name);
            return value ? value->AsString() : std::string{};
        }

        bool Hex(std::string_view value, size_t length)
        {
            return value.size() == length && value.find_first_not_of("0123456789abcdef") == value.npos;
        }

        std::string Nonce()
        {
            std::array<unsigned char, 16> bytes{};
            if (BCryptGenRandom(nullptr, bytes.data(), ULONG(bytes.size()), BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0)
                return {};
            constexpr char digits[] = "0123456789abcdef";
            std::string result;
            for (auto b : bytes)
            {
                result += digits[b >> 4];
                result += digits[b & 15];
            }
            return result;
        }

        // The service authenticates "from". Bind both endpoints, the room, and
        // fresh nonces from both processes before passing any description to RTC.
        // Parse a flat header only. SDP and other messages in the mailbox are
        // untrusted text, never recursively parsed as embedded JSON.
        struct Frame
        {
            std::string_view Attempt, Challenge, Description;
            char Type = 0;

            bool Read(std::string_view data, const std::string& code, const std::string& from,
                      const std::string& to)
            {
                if (data.size() > MaxSignal || data.find('\0') != data.npos)
                    return false;
                std::array<std::string_view, 7> fields;
                for (auto& field : fields)
                {
                    const auto sep = data.find('|');
                    if (sep == data.npos) return false;
                    field = data.substr(0, sep);
                    data.remove_prefix(sep + 1);
                }
                if (fields[0] != "WR1" || fields[1].size() != 1 || fields[2] != code ||
                    fields[3] != from || fields[4] != to || !Hex(fields[5], 32))
                    return false;
                Type = fields[1].front();
                Attempt = fields[5];
                Challenge = fields[6];
                Description = data;
                if (Type == 'H') return Challenge == "-" && data.empty();
                if (!Hex(Challenge, 32)) return false;
                if (Type == 'R') return data.empty();
                return (Type == 'O' || Type == 'A') && !data.empty();
            }
        };
    }

    struct RoomSignaling::Impl
    {
        enum class Stage { Idle, WaitReady, WaitOffer, WaitAnswer, Negotiating, Open };

        struct Exchange
        {
            Clock::time_point Deadline{}, RetryAt{};
            std::string Attempt, Challenge, Out;
            std::deque<std::string> Recent;
            uint32_t Peer = 0;
            Stage State = Stage::Idle;
        };

        PeerHub& Hub;
        ServiceClient Client;
        ConnectOptions Rtc;
        std::string Code, Token, Local, Owner, Target, Instance, PollNonce;
        std::map<std::string, Exchange> Remote;
        Clock::time_point InitialDeadline{}, VerifiedUntil{}, NextPoll{}, PollSentAt{}, PairUntil{};
        NetOperation Request = 0;
        uint32_t AdmittedPeer = 0, VerifiedPeer = 0;
        const char* Failure = nullptr;
        bool Host;
        bool Frozen = false;

        Impl(PeerHub& hub, bool host, const ConnectOptions& rtc) : Hub(hub), Rtc(rtc), Host(host) {}

        void Retire(Exchange& x, const char* reason)
        {
            if (!Host) Failure = reason;
            if (x.Peer) Hub.Drop(x.Peer);
            auto recent = std::move(x.Recent);
            x = {};
            x.Recent = std::move(recent);
        }

        void Queue(const std::string& to, Exchange& x, char type, const std::string& sdp = {})
        {
            auto data = "WR1|" + std::string(1, type) + "|" + Code + "|" + Local + "|" + to +
                "|" + x.Attempt + "|" + (type == 'H' ? "-" : x.Challenge) + "|" + sdp;
            x.Out = Json::MakeString(std::move(data)).Dump();
            x.RetryAt = {};
            if (x.Out.size() > MaxSignal)
                Retire(x, "room description too large");
        }

        void Receive(const std::string& from, Exchange& x, const Frame& frame)
        {
            const auto now = Clock::now();
            if (Host && frame.Type == 'H')
            {
                // At most one challenge or connection per authenticated member.
                // Even after a restart an old offer cannot answer a fresh challenge.
                if ((x.State != Stage::Idle && x.State != Stage::WaitOffer) ||
                    std::find(x.Recent.begin(), x.Recent.end(), frame.Attempt) != x.Recent.end())
                    return;
                x.Attempt = frame.Attempt;
                x.Challenge = Nonce();
                if (x.Challenge.empty()) { Failure = "room entropy unavailable"; return; }
                if (x.Recent.size() == MaxMailbox) x.Recent.pop_front();
                x.Recent.push_back(x.Attempt);
                x.Deadline = now + std::chrono::milliseconds(Rtc.HandshakeTimeoutMs);
                x.State = Stage::WaitOffer;
                Queue(from, x, 'R');
                return;
            }
            if (now >= x.Deadline || frame.Attempt != x.Attempt)
                return;
            // Signal may have committed even if its HTTP response was lost.
            // A valid response to this exchange also acknowledges the send.
            if (!Host && x.State == Stage::WaitReady && frame.Type == 'R')
            {
                x.Out.clear();
                x.Challenge = frame.Challenge;
                x.Peer = Hub.DialRoom(from, Rtc);
                if (!x.Peer) { Failure = "room transport initialization failed"; return; }
                x.State = Stage::WaitAnswer;
                return;
            }
            if (frame.Challenge != x.Challenge) return;
            if (Host && x.State == Stage::WaitOffer && frame.Type == 'O')
            {
                x.Out.clear();
                x.Peer = Hub.PushSignal(from, std::string(frame.Description));
                if (!x.Peer) return Retire(x, "room offer rejected");
                x.State = Stage::Negotiating;
            }
            else if (!Host && x.State == Stage::WaitAnswer && frame.Type == 'A')
            {
                x.Out.clear();
                if (Hub.PushSignal(from, std::string(frame.Description)) != x.Peer)
                    return Retire(x, "room answer rejected");
                x.State = Stage::Negotiating;
            }
        }

        bool Snapshot(const Json& doc)
        {
            const auto* room = doc.Find("room");
            const auto* signals = doc.Find("signals");
            if (!room || Field(*room, "code") != Code || !signals || signals->type != Json::Type::Array ||
                signals->Array.size() > MaxMailbox)
                return false;
            const auto local = Field(doc, "playerId"), owner = Field(*room, "hostId");
            const auto* members = room->Find("members");
            if (!members || members->type != Json::Type::Array || members->Array.size() > MaxMembers ||
                (local == owner) != Host || (!Local.empty() && (Local != local || Owner != owner)))
                return false;
            std::set<std::string> roster;
            for (const auto& member : members->Array)
            {
                auto id = Field(member, "playerId");
                if (!Hex(id, 24) || !roster.insert(std::move(id)).second)
                    return false;
            }
            if (!roster.count(local) || !roster.count(owner)) return false;
            const bool first = Local.empty();
            const auto instance = Field(doc, "instanceId");
            if ((doc.Find("instanceId") && !Hex(instance, 32)) || (!first && instance != Instance) ||
                (!PollNonce.empty() && Field(doc, "pollNonce") != PollNonce))
                return false;
            Instance = instance;
            // A legacy provider can still run a room, but cannot attest a
            // restart. Never carry a two-person grant across a roster change.
            PairUntil = {};
            if (!Instance.empty() && roster.size() == 2)
            {
                const auto* remaining = doc.Find("pairExpiresInMs");
                if (remaining && remaining->type == Json::Type::Number &&
                    remaining->Number >= 0 && remaining->Number <= 86400000)
                {
                    // Start at request dispatch, not receipt. A delayed reply
                    // must not extend either player's original fixed token TTL.
                    PairUntil = PollSentAt + std::chrono::milliseconds(static_cast<int64_t>(remaining->Number));
                }
            }
            Local = local;
            Owner = owner;
            // Revoke existing links before reading this snapshot's messages.
            for (auto it = Remote.begin(); it != Remote.end();)
            {
                if (roster.count(it->first))
                {
                    // A quick reconnect can arrive in the same Poll in which
                    // we first observe the previous link has been removed.
                    auto& x = it->second;
                    if (Host && x.Peer && Hub.RoomPlayer(x.Peer).empty())
                        Retire(x, "room peer closed");
                    ++it;
                    continue;
                }
                if (it->second.Peer) Hub.Drop(it->second.Peer);
                it = Remote.erase(it);
            }
            if (first && !Host)
            {
                auto& x = Remote[Owner];
                x.Attempt = Nonce();
                if (x.Attempt.empty()) return false;
                x.Deadline = InitialDeadline;
                x.State = Stage::WaitReady;
                Queue(Owner, x, 'H');
            }
            for (const auto& message : signals->Array)
            {
                auto from = Field(message, "from");
                if (from == Local || !roster.count(from) || (!Host && from != Owner)) continue;
                const auto* data = message.Find("data");
                Frame frame;
                if (data && data->type == Json::Type::String && frame.Read(data->String, Code, from, Local))
                    Receive(from, Remote[from], frame);
                if (Failure) break;
            }
            return true;
        }

        bool HasDirectPair() const
        {
            return AdmittedPeer && !Rtc.RelayOnly && Remote.size() == 1 &&
                Remote.begin()->second.Peer == AdmittedPeer &&
                Hub.RoomPlayer(AdmittedPeer) == Remote.begin()->first &&
                Hub.Stats(AdmittedPeer).Route == Path::Direct;
        }

        void Complete(const ServiceEvent& event)
        {
            if (event.Id != Request || event.Notice != ServiceNotice::Finished) return;
            Request = 0;
            const auto now = Clock::now();
            const bool poll = Target.empty();
            const bool transient = event.Status == 429 || event.Status >= 500 ||
                event.Error == ServiceError::Timeout || event.Error == ServiceError::Disconnected ||
                event.Error == ServiceError::Resolve || event.Error == ServiceError::Connect;
            if (transient)
            {
                if (poll) NextPoll = now + 400ms;
                else if (auto it = Remote.find(Target); it != Remote.end()) it->second.RetryAt = now + 400ms;
                return;
            }
            if (!poll && event.Status == 403)
            {
                // A member can leave between Poll and Signal. Never terminate
                // other members' working connections for a single stale target.
                auto it = Remote.find(Target);
                if (it != Remote.end()) Retire(it->second, "room peer unavailable");
                NextPoll = {};
                return;
            }
            if (poll && event.Status == 401 && event.Error == ServiceError::HttpStatus &&
                event.Data && event.Size <= 65536 && !Instance.empty() && !PollNonce.empty() &&
                VerifiedPeer && now < VerifiedUntil && now < PairUntil)
            {
                // A fresh Poll to the configured service must identify a
                // different lobby. Never infer a restart from connectivity
                // failure, a proxy 401, or a rejection by the same authority.
                std::string error;
                const auto doc = Json::Parse(std::string(event.Data, event.Size), &error);
                const auto* ok = doc ? doc->Find("ok") : nullptr;
                const auto instance = doc ? Field(*doc, "instanceId") : std::string{};
                if (ok && ok->type == Json::Type::Bool && !ok->Bool && Field(*doc, "error") == "Unauthorized" &&
                    Hex(instance, 32) && instance != Instance && Field(*doc, "pollNonce") == PollNonce)
                {
                    Frozen = true;
                    Token.clear();
                    return;
                }
            }
            if (event.Status != 200 || event.Error != ServiceError::None || !event.Data || event.Size > 65536)
            {
                Failure = "room service rejected request";
                return;
            }
            std::string error;
            const auto doc = Json::Parse(std::string(event.Data, event.Size), &error);
            if (!doc || !doc->Find("ok") || !doc->Find("ok")->AsBool())
            {
                Failure = "invalid room service response";
                return;
            }
            if (poll)
            {
                if (!Snapshot(*doc)) { Failure = "room membership or role invalid"; return; }
                // Require a successful membership snapshot *after* game
                // admission. An RTC handshake completing during an outage
                // cannot inherit the previous grant, even for the same ID.
                VerifiedPeer = now < PairUntil && HasDirectPair() ? AdmittedPeer : 0;
                VerifiedUntil = now + MembershipTimeout;
                NextPoll = now + PollInterval;
            }
            else if (!doc->Find("sent") || !doc->Find("sent")->AsBool())
                Failure = "room signal not accepted";
            else if (auto it = Remote.find(Target); it != Remote.end())
                it->second.Out.clear();
        }

        // Serialize the HTTP operations even for projects with concurrency=1.
        // There is one bounded outgoing message per member, never an SDP backlog.
        void Post(const std::string& to = {}, const std::string& data = {})
        {
            Target = to;
            auto body = "{\"token\":\"" + Token + "\"";
            if (!to.empty()) body += ",\"to\":\"" + to + "\",\"data\":" + data;
            else
            {
                PollSentAt = Clock::now();
                if (!Instance.empty())
                {
                    PollNonce = Nonce();
                    if (PollNonce.empty()) { Failure = "room entropy unavailable"; return; }
                    body += ",\"pollNonce\":\"" + PollNonce + "\"";
                }
            }
            body += '}';
            ServiceRequest request;
            request.Kind = ServiceKind::Online;
            request.Service = NetSession::Get().RoomService();
            request.Target = to.empty() ? "Poll" : "Signal";
            request.Data = body.data();
            request.Size = static_cast<uint32_t>(body.size());
            request.TimeoutMs = 2000;
            Request = Client.Start(request, [](const ServiceEvent& event, void* context) {
                static_cast<Impl*>(context)->Complete(event);
            }, this);
            if (!Request) Failure = "room service configuration rejected";
        }

        void Pump(uint32_t admittedPeer)
        {
            AdmittedPeer = admittedPeer;
            // Do not renew membership from a stale response after a suspended
            // process wakes up, even when the HTTP worker finished on time.
            if (!Frozen)
            {
                if (Clock::now() >= VerifiedUntil) { Failure = "room membership timed out"; return; }
                Client.Pump();
            }
            if (Failure) return;
            const auto now = Clock::now();
            if (Frozen)
            {
                // Both before the first frozen frame and thereafter require
                // the same admitted handle, member and direct path. No further
                // Poll/Signal, offer, answer or reconnection is processed.
                if (now >= PairUntil) Failure = "room pair authorization expired";
                else if (AdmittedPeer != VerifiedPeer || !HasDirectPair())
                    Failure = "room direct pair unavailable after lobby restart";
                return;
            }
            for (auto& entry : Remote)
            {
                auto& x = entry.second;
                if (x.State == Stage::Idle || x.State == Stage::Open || now < x.Deadline) continue;
                if (x.Peer && Hub.Stats(x.Peer).Route != Path::Unknown)
                {
                    x.State = Stage::Open;
                    x.Out.clear();
                }
                else Retire(x, "room handshake timed out");
            }
            uint32_t peer = 0;
            std::string sdp;
            while (!Failure && Hub.PollSignal(peer, sdp))
            {
                auto it = Remote.find(Hub.RoomPlayer(peer));
                if (it == Remote.end() || it->second.Peer != peer) { Hub.Drop(peer); continue; }
                Queue(it->first, it->second, Host ? 'A' : 'O', sdp);
            }
            if (Failure || Request) return;
            if (now >= NextPoll) return Post();
            for (const auto& [member, x] : Remote)
                if (!x.Out.empty() && now >= x.RetryAt)
                    return Post(member, x.Out);
        }
    };

    RoomSignaling::RoomSignaling() = default;
    RoomSignaling::~RoomSignaling() = default;

    bool RoomSignaling::Start(PeerHub& hub, bool host, uint32_t maxPeers, const ConnectOptions& rtc,
                              const char* code, const char* token)
    {
        if (m_Impl) return false;
        if (!code || !*code) code = std::getenv("WLD_ONLINE_ROOM");
        if (!token || !*token) token = std::getenv("WLD_ONLINE_TOKEN");
        m_Error = "invalid room configuration";
        if (!code || !token || !rtc.HandshakeTimeoutMs || rtc.HandshakeTimeoutMs > 60000) return false;
        auto room = std::make_unique<Impl>(hub, host, rtc);
        room->Code = code;
        room->Token = token;
        for (auto& c : room->Code)
            if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
        if (room->Code.size() != 8 || room->Code.find_first_not_of("ABCDEFGHJKLMNPQRSTUVWXYZ23456789") != std::string::npos ||
            room->Token.size() != 43 || room->Token.find_first_not_of(
                "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_") != std::string::npos)
            return false;
        if (room->Rtc.BindAddress.empty() && room->Rtc.TurnHost.compare(0, 4, "127.") == 0 &&
            room->Rtc.TurnHost.find_first_not_of("0123456789.") == std::string::npos)
            room->Rtc.BindAddress = "127.0.0.1";
        room->InitialDeadline = Clock::now() + std::chrono::milliseconds(rtc.HandshakeTimeoutMs);
        room->VerifiedUntil = room->InitialDeadline;
        if (host && !hub.ListenRoom(maxPeers, room->Rtc)) return false;
        room->Post();
        if (room->Failure)
        {
            m_Error = room->Failure;
            if (host) hub.Stop();
            return false;
        }
        m_Error = "";
        m_Impl = std::move(room);
        return true;
    }

    bool RoomSignaling::Pump(PeerHub& hub, uint32_t admittedPeer)
    {
        if (!m_Impl) return true;
        if (&m_Impl->Hub != &hub) m_Impl->Failure = "room hub changed";
        if (!m_Impl->Failure) m_Impl->Pump(admittedPeer);
        if (!m_Impl->Failure) return true;
        m_Error = m_Impl->Failure;
        return false;
    }

    bool RoomSignaling::Enabled() const { return m_Impl != nullptr; }
    bool RoomSignaling::Ready() const { return m_Impl && !m_Impl->Failure && !m_Impl->Local.empty(); }
    bool RoomSignaling::Frozen() const { return Ready() && m_Impl->Frozen; }
    const char* RoomSignaling::LocalPlayer() const { return Ready() ? m_Impl->Local.c_str() : ""; }
    const char* RoomSignaling::Error() const { return m_Error; }
    void RoomSignaling::Stop() { m_Impl.reset(); }
}
