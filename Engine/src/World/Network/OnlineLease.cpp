#include "World/Network/OnlineLease.h"
#include "World/Network/ServiceClient.h"
#include "World/WUI/WuiJson.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <deque>
#include <map>
#include <set>
#include <thread>
#include <utility>

namespace World::Network
{
    namespace
    {
        using Clock = std::chrono::steady_clock;
        using namespace std::chrono_literals;
        using Json = Wui::JsonValue;

        // WorldOnline v1 issues 12-byte hex IDs and 32-byte URL-safe tokens.
        bool Identity(const std::string& id)
        {
            return id.size() == 24 && id.find_first_not_of("0123456789abcdef") == id.npos;
        }

        bool Credential(const std::string& value)
        {
            return value.size() == 43 && value.find_first_not_of(
                "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_") == value.npos;
        }

        bool MatchSetting(const wchar_t* name, std::string& value)
        {
            // Check the original Windows value before a code page can replace
            // unsupported characters and accidentally select another playlist.
            const auto* configured = _wgetenv(name);
            if (!configured) return true;
            value.clear();
            for (; *configured; ++configured)
            {
                if (*configured < 32 || *configured > 126 || value.size() == 32) return false;
                value.push_back(static_cast<char>(*configured));
            }
            return value.find_first_not_of(' ') != value.npos;
        }

        std::string String(const Json& doc, const char* key)
        {
            const auto* value = doc.Find(key);
            return value ? value->AsString() : std::string{};
        }

        std::string Quote(const std::string& s) { return Json::MakeString(s).Dump(); }
    }

    struct OnlineLease::Impl
    {
        struct Request
        {
            uint32_t Peer;
            std::string Ticket;
            Clock::time_point Deadline;
        };
        ServiceClient Client;
        std::string Key, Endpoint, Token, ServerId;
        std::string Region = "local", Mode = "default";
        uint32_t Capacity = 0, Version = 0, Revision = 0;
        std::set<std::string> Members;
        std::deque<Request> Waiting;
        std::map<NetOperation, uint32_t> Checking;
        std::deque<std::pair<uint32_t, std::string>> Results;
        NetOperation Control = 0;
        Clock::time_point Next{}, Expires{}, Sent{};
        std::chrono::milliseconds Retry = 250ms;
        bool Ready = false, Draining = false, Confirmed = false, Retrying = false;

        static void Receive(const ServiceEvent& event, void* self)
        {
            if (event.Notice == ServiceNotice::Finished)
                static_cast<Impl*>(self)->Complete(event);
        }

        NetOperation Post(const char* operation, const std::string& body, ServiceReceiver receiver = Receive)
        {
            ServiceRequest request;
            request.Kind = ServiceKind::Online;
            request.Service = "online";
            request.Target = operation;
            request.Data = body.data();
            request.Size = static_cast<uint32_t>(body.size());
            request.TimeoutMs = 2500;
            return Client.Start(request, receiver, this);
        }

        bool Update()
        {
            std::string roster;
            for (const auto& id : Members)
            {
                if (!roster.empty()) roster += ',';
                roster += id;
            }
            std::string body = "{\"roster\":" + Quote(roster) + ",\"token\":";
            Sent = Clock::now();
            if (Token.empty())
            {
                // Do not offer seats until the session has loaded and pumped.
                body += Quote(Key) + ",\"endpoint\":" + Quote(Endpoint) +
                    ",\"region\":" + Quote(Region) + ",\"mode\":" + Quote(Mode) +
                    ",\"version\":\"" + std::to_string(Version) + "\",\"capacity\":" +
                    std::to_string(Capacity) + ",\"ready\":false}";
                Control = Post("RegisterServer", body);
            }
            else
            {
                body += Quote(Token) + ",\"revision\":" + std::to_string(++Revision);
                body += Draining ? "}" : ",\"ready\":true}";
                Control = Post(Draining ? "Drain" : "Heartbeat", body);
            }
            // A release or drain requested during this HTTP operation resets
            // Next. Its newer snapshot must go out as soon as this one finishes.
            Next = Clock::time_point::max();
            return Control != 0;
        }

        void RetryLater(bool invalid)
        {
            Ready = Confirmed = false;
            Retrying = true;
            const auto now = Clock::now();
            if (invalid || now >= Expires)
            {
                Token.clear();
                ServerId.clear();
                Revision = 0;
            }
            Next = now + Retry;
            Retry = std::min(Retry * 2, 5000ms);
        }

        void Complete(const ServiceEvent& event)
        {
            std::string error;
            const auto doc = Json::Parse(std::string(event.Data, event.Size), &error);
            const bool ok = event.Error == ServiceError::None && event.Status == 200 &&
                doc && doc->Find("ok") && doc->Find("ok")->AsBool();
            const auto id = ok ? String(*doc, "serverId") : std::string{};
            if (event.Id != Control)
            {
                const auto it = Checking.find(event.Id);
                if (it == Checking.end()) return;
                std::string player = ok ? String(*doc, "playerId") : std::string{};
                if (!Ready || Draining || id != ServerId || Clock::now() >= Expires ||
                    !Identity(player) || Members.size() >= Capacity || !Members.insert(player).second)
                {
                    player.clear();
                    // An interrupted response may follow a committed Admit.
                    // Reconcile the roster, never retry a single-use ticket.
                    if (event.Status == 401) RetryLater(true);
                    else if (event.Status != 403) Next = {};
                }
                Results.emplace_back(it->second, std::move(player));
                Checking.erase(it);
                return;
            }

            Control = 0;
            const bool registering = Token.empty();
            const auto* expires = ok ? doc->Find("expiresIn") : nullptr;
            const auto* ready = ok ? doc->Find("ready") : nullptr;
            const auto* draining = ok ? doc->Find("draining") : nullptr;
            const double seconds = expires ? expires->AsNumber() : 0;
            if (!Identity(id) || (!registering && id != ServerId) ||
                (registering && !Credential(String(*doc, "token"))) ||
                !ready || ready->type != Json::Type::Bool || !draining || draining->type != Json::Type::Bool ||
                !(seconds >= 1 && seconds <= 86400))
                return RetryLater(event.Status == 401);
            if (registering)
            {
                Token = String(*doc, "token");
                ServerId = id;
            }
            const auto ttl = std::chrono::milliseconds(static_cast<int64_t>(seconds * 1000));
            Expires = Sent + ttl;
            if (Clock::now() >= Expires) return RetryLater(true);
            Retrying = false;
            Retry = 250ms;
            Confirmed = draining->AsBool();
            Draining = Draining || Confirmed;
            Ready = ready->AsBool() && !Draining;
            Next = registering ? Clock::time_point{} : std::min(Next, Sent + ttl / 3);
        }

        void Pump()
        {
            Client.Pump();
            const auto now = Clock::now();
            if (!Control && !Token.empty() && now >= Expires) RetryLater(true);
            while (!Waiting.empty() && (!Ready || now >= Waiting.front().Deadline))
            {
                Results.emplace_back(Waiting.front().Peer, std::string{});
                Waiting.pop_front();
            }
            if (Control) return;
            // Never race a roster snapshot against a ticket consumption. Once
            // a heartbeat is due, stop dispatching the queue until it completes.
            if (now >= Next)
            {
                if (Checking.empty() && !Update()) RetryLater(false);
                return;
            }
            while (!Waiting.empty())
            {
                const auto& pending = Waiting.front();
                const auto op = Post("Admit", "{\"token\":" + Quote(Token) +
                    ",\"ticket\":" + Quote(pending.Ticket) + "}");
                if (!op && Client.LastError() == ServiceError::Busy) break;
                if (op) Checking.emplace(op, pending.Peer);
                else Results.emplace_back(pending.Peer, std::string{});
                Waiting.pop_front();
            }
        }
    };

    OnlineLease::OnlineLease() = default;
    OnlineLease::~OnlineLease() { Stop(); }

    bool OnlineLease::Start(const char* bind, uint16_t port, uint32_t capacity, uint32_t version)
    {
        if (m_Impl) return false;
        const char* key = std::getenv("WLD_ONLINE_SERVER_KEY");
        if (!key || !*key) return true;
        if (!bind || !*bind || !port || !capacity || capacity > 64 || !version) return false;
        auto lease = std::make_unique<Impl>();
        lease->Key = key;
        if (lease->Key.size() < 16 || lease->Key.size() > 256) return false;
        if (!MatchSetting(L"WE_ONLINE_REGION", lease->Region) || !MatchSetting(L"WE_ONLINE_MODE", lease->Mode))
            return false;
        const char* address = std::getenv("WLD_ONLINE_SERVER_ADDRESS");
        if (!address || !*address) address = bind;
        if (std::string(address) == "0.0.0.0") return false;
        lease->Endpoint = std::string(address) + ":" + std::to_string(port);
        lease->Capacity = capacity;
        lease->Version = version;
        if (!lease->Update()) return false;
        m_Impl = std::move(lease);
        return true;
    }

    bool OnlineLease::Enabled() const { return m_Impl != nullptr; }

    const char* OnlineLease::Status() const
    {
        if (!m_Impl) return "disabled";
        if (m_Impl->Draining) return m_Impl->Confirmed ? "drained" : "draining";
        if (m_Impl->Ready) return "ready";
        return m_Impl->Retrying ? "retrying" : "registering";
    }

    bool OnlineLease::Begin(uint32_t peer, const std::string& ticket)
    {
        if (!m_Impl || !peer || !Credential(ticket)) return false;
        auto& s = *m_Impl;
        const auto now = Clock::now();
        if (!s.Ready || s.Draining || now >= s.Expires ||
            s.Waiting.size() + s.Checking.size() + s.Results.size() >= s.Capacity + 4) return false;
        s.Waiting.push_back({peer, ticket, now + 5s});
        return true;
    }

    void OnlineLease::Pump() { if (m_Impl) m_Impl->Pump(); }

    bool OnlineLease::Poll(uint32_t& peer, std::string& playerId)
    {
        if (!m_Impl || m_Impl->Results.empty()) return false;
        auto& result = m_Impl->Results.front();
        peer = result.first;
        playerId = std::move(result.second);
        m_Impl->Results.pop_front();
        return true;
    }

    void OnlineLease::Release(const std::string& playerId)
    {
        if (m_Impl && m_Impl->Members.erase(playerId)) m_Impl->Next = {};
    }

    void OnlineLease::Drain()
    {
        if (!m_Impl || m_Impl->Draining) return;
        m_Impl->Draining = true;
        m_Impl->Ready = false;
        m_Impl->Next = {};
    }

    void OnlineLease::Stop()
    {
        auto lease = std::move(m_Impl);
        if (!lease) return;
        // Only teardown may wait for HTTP. Bound the whole exchange, including
        // a possible first registration that hasn't reached the session yet.
        const auto deadline = Clock::now() + 1s;
        auto finish = [&] {
            while (lease->Control && Clock::now() < deadline)
            {
                lease->Client.Pump();
                if (lease->Control) std::this_thread::sleep_for(1ms);
            }
            return !lease->Control;
        };
        if (lease->Token.empty()) finish();
        if (lease->Token.empty()) return;
        lease->Client.Shutdown();
        lease->Draining = true;
        lease->Confirmed = false;
        // Reconcile any outstanding admissions and the last departure before
        // releasing the endpoint. Keep players in reconnect grace on the roster.
        if (!lease->Update() || !finish() || !lease->Confirmed || !lease->Members.empty()) return;
        lease->Control = lease->Post("UnregisterServer", "{\"token\":" + Quote(lease->Token) + "}",
            [](const ServiceEvent& event, void* self) {
                if (event.Notice == ServiceNotice::Finished) static_cast<Impl*>(self)->Control = 0;
            });
        finish();
    }
}
