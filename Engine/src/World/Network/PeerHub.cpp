#include "World/Network/PeerHub.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <rtc/global.hpp>

#include <chrono>
#include <cstring>
#include <deque>
#include <exception>
#include <future>
#include <map>
#include <mutex>
#include <utility>

namespace World::Network
{
    namespace
    {
        using Clock = std::chrono::steady_clock;
        using Kind = HubEvent::Kind;

        constexpr uint32_t MaxPeers = 256;
        constexpr uint32_t MaxNegotiating = 32;
        constexpr uint32_t AcceptBudget = 16;
        constexpr std::size_t EventBudget = 1024;
        constexpr std::size_t ByteBudget = 4 * 1024 * 1024;
        std::mutex LifetimeMutex;
        unsigned ActiveHubs = 0;

        // A client waits for a slot before allocating an RTC peer. The host waits
        // for an entire bounded offer. Only SDP travels over this TCP connection.
        enum class Signal : uint8_t { Ready = 1, Full, Busy, Offer, Answer };
        enum class Phase { Connecting, AwaitReady, AwaitOffer, AwaitAnswer, Negotiating, Open, Reject };
        constexpr std::size_t HeaderBytes = 8;
        // Old version-3 listeners require Hello to end after AutoReady.
        // Advertise support in a backwards-compatible SDP answer attribute.
        // This hint never relaxes the mandatory schema or authorizes a field.
        constexpr char FieldOfferAttribute[] = "a=x-world-field-offer:1\r\n";

        bool OffersSupported(const std::string& answer)
        {
            const auto pos = answer.find(FieldOfferAttribute);
            return pos != std::string::npos && pos > 0 && answer[pos - 1] == '\n';
        }

        void CloseSocket(SOCKET& socket)
        {
            if (socket != INVALID_SOCKET)
                closesocket(std::exchange(socket, INVALID_SOCKET));
        }

        bool Nonblocking(SOCKET socket)
        {
            u_long mode = 1;
            return ioctlsocket(socket, FIONBIO, &mode) == 0;
        }

        bool Endpoint(sockaddr_in& out, const std::string& ipv4, uint16_t port, bool listening)
        {
            out.sin_family = AF_INET;
            out.sin_port = htons(port);
            if (listening && ipv4.empty())
                return true;
            if (ipv4.find('\0') != std::string::npos || inet_pton(AF_INET, ipv4.c_str(), &out.sin_addr) != 1)
                return false;
            const auto address = ntohl(out.sin_addr.s_addr);
            return address < 0xe0000000u && (listening || (port && address));
        }

        struct Link
        {
            Link(SOCKET socket, Phase phase, uint32_t timeoutMs)
                : Socket(socket), State(phase), Deadline(Clock::now() + std::chrono::milliseconds(timeoutMs)) {}
            ~Link() { CloseSocket(Socket); }
            Link(const Link&) = delete;
            Link& operator=(const Link&) = delete;

            SOCKET Socket;
            Phase State;
            Clock::time_point Deadline;
            std::unique_ptr<INetTransport> Rtc;
            ConnectionId Generation = 0;
            std::string Out;
            std::size_t Sent = 0;
            std::string In;
            std::size_t Received = 0;
            std::string RoomMember;
            bool SupportsFieldOffers = false;

            void Queue(Signal signal, const std::string& body = {})
            {
                Out.assign("WH\x01", 3);
                Out.push_back(static_cast<char>(signal));
                const auto count = htonl(static_cast<uint32_t>(body.size()));
                Out.append(reinterpret_cast<const char*>(&count), sizeof(count));
                Out.append(body);
                Sent = 0;
            }

            bool Flush()
            {
                if (Out.empty())
                    return true;
                const int n = send(Socket, Out.data() + Sent, static_cast<int>(Out.size() - Sent), 0);
                if (n == SOCKET_ERROR)
                    return WSAGetLastError() == WSAEWOULDBLOCK;
                if (!n)
                    return false;
                Sent += n;
                if (Sent == Out.size())
                    std::string().swap(Out);
                return true;
            }

            // Read exactly one header, then exactly its body. An untrusted length
            // never reaches resize until both message type and limit are checked.
            const char* Read(bool& complete)
            {
                if (In.empty())
                    In.resize(HeaderBytes);
                const int n = recv(Socket, In.data() + Received, static_cast<int>(In.size() - Received), 0);
                if (n == SOCKET_ERROR && WSAGetLastError() == WSAEWOULDBLOCK)
                    return nullptr;
                if (n <= 0)
                    return "signaling connection closed";
                Received += n;
                if (Received == HeaderBytes)
                {
                    if (std::memcmp(In.data(), "WH\x01", 3) != 0)
                        return "signaling version mismatch";
                    uint32_t size;
                    std::memcpy(&size, In.data() + 4, sizeof(size));
                    size = ntohl(size);
                    const auto type = static_cast<Signal>(In[3]);
                    if (State == Phase::AwaitReady && size == 0)
                    {
                        if (type == Signal::Full)
                            return "room full";
                        if (type == Signal::Busy)
                            return "host busy";
                        if (type != Signal::Ready)
                            return "invalid signaling response";
                    }
                    else if (!size || size > MaxDescriptionBytes ||
                             !((State == Phase::AwaitOffer && type == Signal::Offer) ||
                               (State == Phase::AwaitAnswer && type == Signal::Answer)))
                        return "invalid signaling frame";
                    In.resize(HeaderBytes + size);
                }
                complete = Received == In.size();
                return nullptr;
            }
        };
    }

    struct PeerHub::Impl
    {
        SOCKET Listener = INVALID_SOCKET;
        std::map<uint32_t, Link> Links;
        std::deque<HubEvent> Events;
        std::size_t QueuedBytes = 0;
        ConnectOptions Options;
        std::string LastError;
        uint32_t Capacity = 0;
        uint32_t NextId = 0;
        uint32_t LastPolled = 0;
        uint16_t BoundPort = 0;
        bool Started = false;
        bool RoomMode = false;

        void Stop()
        {
            CloseSocket(Listener);
            Links.clear();
            Events.clear();
            QueuedBytes = 0;
            LastPolled = 0;
            BoundPort = 0;
            RoomMode = false;
            Options = {};
            LastError.clear();
            if (std::exchange(Started, false))
            {
                WSACleanup();
                std::lock_guard lock(LifetimeMutex);
                --ActiveHubs;
            }
        }

        bool FailStart(const char* reason)
        {
            Stop();
            LastError = reason;
            return false;
        }

        bool Start(const ConnectOptions& options, bool initiator)
        {
            Stop();
            const bool turn = options.RelayOnly || !options.TurnHost.empty() || options.TurnPort ||
                              !options.TurnUser.empty() || !options.TurnPassword.empty();
            if (!options.HandshakeTimeoutMs || !options.QueueBytes || !options.QueueMessages ||
                (turn && (options.TurnHost.empty() || !options.TurnPort ||
                          options.TurnUser.empty() || options.TurnPassword.empty())))
                return FailStart("invalid transport options");
            WSADATA wsa{};
            if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0)
                return FailStart("Winsock unavailable");
            std::lock_guard lock(LifetimeMutex);
            ++ActiveHubs;
            Started = true;
            Options = options;
            Options.Initiator = initiator;
            return true;
        }

        Link& Add(SOCKET socket, Phase phase)
        {
            do { ++NextId; } while (!NextId || Links.count(NextId));
            return Links.try_emplace(NextId, socket, phase, Options.HandshakeTimeoutMs).first->second;
        }

        uint32_t AddRoomPeer(const std::string& member, const std::string* offer)
        {
            if (Links.size() >= Capacity || Events.size() >= EventBudget)
                return 0;
            uint32_t pending = 0;
            for (const auto& [id, link] : Links)
            {
                if (link.RoomMember == member)
                    return 0;
                if (link.State != Phase::Open && ++pending >= MaxNegotiating)
                    return 0;
            }
            auto& link = Add(INVALID_SOCKET, offer ? Phase::Negotiating : Phase::AwaitAnswer);
            link.RoomMember = member;
            link.Rtc = CreateRtcTransport();
            link.Generation = link.Rtc->Connect(Options);
            if (!link.Generation || (offer && !link.Rtc->SetRemoteDescription(link.Generation, *offer)))
            {
                Links.erase(NextId);
                return 0;
            }
            return NextId;
        }

        void Accept()
        {
            uint32_t used = 0, pending = 0;
            for (const auto& entry : Links)
            {
                if (entry.second.State != Phase::Reject)
                {
                    ++used;
                    if (entry.second.State != Phase::Open)
                        ++pending;
                }
            }
            for (uint32_t i = 0; i < AcceptBudget && Links.size() - used < AcceptBudget; ++i)
            {
                SOCKET socket = accept(Listener, nullptr, nullptr);
                if (socket == INVALID_SOCKET)
                {
                    const auto error = WSAGetLastError();
                    if (error != WSAEWOULDBLOCK && error != WSAECONNRESET)
                        LastError = "signaling accept failed";
                    break;
                }
                if (!Nonblocking(socket))
                {
                    CloseSocket(socket);
                    continue;
                }
                if (used >= Capacity || pending >= MaxNegotiating)
                {
                    Add(socket, Phase::Reject).Queue(used >= Capacity ? Signal::Full : Signal::Busy);
                    continue;
                }
                Add(socket, Phase::AwaitOffer).Queue(Signal::Ready);
                ++used;
                ++pending;
            }
        }

        const char* Negotiate(Link& link)
        {
            if (Clock::now() >= link.Deadline)
                return "handshake timed out";
            if (RoomMode)
                return nullptr; // PushSignal and PollSignal replace the TCP exchange.
            if (link.State == Phase::Connecting)
            {
                fd_set writable{}, failed{};
                FD_SET(link.Socket, &writable);
                FD_SET(link.Socket, &failed);
                timeval now{};
                const int ready = select(0, nullptr, &writable, &failed, &now);
                if (!ready)
                    return nullptr;
                int error = 0, size = sizeof(error);
                if (ready < 0 || FD_ISSET(link.Socket, &failed) ||
                    getsockopt(link.Socket, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&error), &size) || error)
                    return "host unreachable";
                link.State = Phase::AwaitReady;
            }
            if (!link.Flush())
                return "signaling send failed";
            if (!link.Out.empty() || link.State == Phase::Reject)
                return nullptr;
            if (link.State != Phase::Negotiating)
            {
                bool complete = false;
                if (const auto* error = link.Read(complete))
                    return error;
                if (complete)
                {
                    if (!link.Rtc)
                    {
                        link.Rtc = CreateRtcTransport();
                        link.Generation = link.Rtc->Connect(Options);
                        if (!link.Generation)
                            return "transport initialization failed";
                    }
                    if (link.State == Phase::AwaitReady)
                        link.State = Phase::AwaitAnswer;
                    else
                    {
                        const auto description = link.In.substr(HeaderBytes);
                        link.SupportsFieldOffers = Options.Initiator && OffersSupported(description);
                        if (!link.Rtc->SetRemoteDescription(link.Generation, description))
                            return "remote description rejected";
                        link.State = Phase::Negotiating;
                        if (Options.Initiator)
                            CloseSocket(link.Socket);
                    }
                    std::string().swap(link.In);
                    link.Received = 0;
                }
            }
            return nullptr;
        }

        // RTC mailboxes already implement byte/message limits and control priority.
        // Bound the extra copy-out queue too, and rotate peers between pump calls.
        bool PumpLink(uint32_t id, Link& link)
        {
            if (link.State != Phase::Open)
            {
                const auto* error = Negotiate(link);
                if (link.State == Phase::Reject)
                    return !error && !link.Out.empty();
                if (error)
                    return Finish(id, Kind::Failed, error);
                if (!link.Rtc || !link.Out.empty())
                    return true;
            }
            for (unsigned i = 0; i < 32; ++i)
            {
                if (Events.size() >= EventBudget || QueuedBytes > ByteBudget - MaxControlBytes)
                    break;
                LastPolled = id;
                TransportEvent e;
                if (!link.Rtc->Poll(e))
                    break;
                switch (e.Type)
                {
                    case EventType::Description:
                        if (!Options.Initiator && !e.Text.empty() && e.Text.back() == '\n' &&
                            e.Text.size() + sizeof(FieldOfferAttribute) - 1 <= MaxDescriptionBytes)
                            e.Text += FieldOfferAttribute;
                        if (RoomMode)
                            link.Out = std::move(e.Text);
                        else
                            link.Queue(Options.Initiator ? Signal::Offer : Signal::Answer, e.Text);
                        return true;
                    case EventType::Open:
                        CloseSocket(link.Socket);
                        link.State = Phase::Open;
                        Events.push_back({Kind::Open, id, Channel::Control, {}, {}, link.SupportsFieldOffers});
                        break;
                    case EventType::Message:
                        QueuedBytes += e.Data.size();
                        Events.push_back({Kind::Message, id, e.Lane, std::move(e.Data), {}});
                        break;
                    case EventType::Closed:
                        if (link.State != Phase::Open)
                            return Finish(id, Kind::Failed, "peer closed during handshake");
                        return Finish(id, Kind::Closed, "peer disconnected");
                    case EventType::Failed:
                        return Finish(id, Kind::Failed, e.Text);
                }
            }
            return true;
        }

        bool Finish(uint32_t id, Kind kind, const std::string& reason)
        {
            if (Options.Initiator && kind == Kind::Failed)
                LastError = reason;
            Events.push_back({kind, id, Channel::Control, {}, reason});
            return false;
        }
    };

    PeerHub::PeerHub() : m_Impl(std::make_unique<Impl>()) {}
    PeerHub::~PeerHub() { Stop(); }

    bool PeerHub::Listen(const std::string& bind, uint16_t port, uint32_t maxPeers, const ConnectOptions& rtc)
    {
        auto& hub = *m_Impl;
        if (!hub.Start(rtc, false))
            return false;
        sockaddr_in endpoint{};
        if (!maxPeers || maxPeers > MaxPeers || !Endpoint(endpoint, bind, port, true))
            return hub.FailStart("invalid listener address or capacity");
        hub.Listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        int size = sizeof(endpoint);
        if (hub.Listener == INVALID_SOCKET || !Nonblocking(hub.Listener) ||
            ::bind(hub.Listener, reinterpret_cast<sockaddr*>(&endpoint), sizeof(endpoint)) ||
            getsockname(hub.Listener, reinterpret_cast<sockaddr*>(&endpoint), &size) ||
            listen(hub.Listener, SOMAXCONN))
            return hub.FailStart("cannot listen on signaling port");
        if (hub.Options.BindAddress.empty() && endpoint.sin_addr.s_addr != INADDR_ANY)
            hub.Options.BindAddress = bind;
        hub.BoundPort = ntohs(endpoint.sin_port);
        hub.Capacity = maxPeers;
        return true;
    }

    bool PeerHub::Dial(const std::string& ipv4, uint16_t port, const ConnectOptions& rtc)
    {
        auto& hub = *m_Impl;
        if (!hub.Start(rtc, true))
            return false;
        sockaddr_in endpoint{};
        if (!Endpoint(endpoint, ipv4, port, false))
            return hub.FailStart("invalid host address");
        SOCKET client = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (client == INVALID_SOCKET || !Nonblocking(client))
        {
            CloseSocket(client);
            return hub.FailStart("cannot create signaling socket");
        }
        if (hub.Options.BindAddress.empty() && (ntohl(endpoint.sin_addr.s_addr) >> 24) == 127)
            hub.Options.BindAddress = "127.0.0.1";
        const int result = connect(client, reinterpret_cast<sockaddr*>(&endpoint), sizeof(endpoint));
        if (result && WSAGetLastError() != WSAEWOULDBLOCK)
        {
            CloseSocket(client);
            return hub.FailStart("host unreachable");
        }
        hub.Add(client, result ? Phase::Connecting : Phase::AwaitReady);
        return true;
    }

    bool PeerHub::ListenRoom(uint32_t maxPeers, const ConnectOptions& rtc)
    {
        auto& hub = *m_Impl;
        if (!hub.Start(rtc, false))
            return false;
        if (!maxPeers || maxPeers > MaxPeers)
            return hub.FailStart("invalid room capacity");
        hub.RoomMode = true;
        hub.Capacity = maxPeers;
        return true;
    }

    uint32_t PeerHub::DialRoom(const std::string& member, const ConnectOptions& rtc)
    {
        auto& hub = *m_Impl;
        if (!hub.Start(rtc, true))
            return 0;
        hub.RoomMode = true;
        hub.Capacity = 1;
        if (!member.empty() && member.size() <= 64)
            if (auto peer = hub.AddRoomPeer(member, nullptr))
                return peer;
        hub.FailStart("cannot initialize room transport");
        return 0;
    }

    uint32_t PeerHub::PushSignal(const std::string& member, const std::string& description)
    {
        auto& hub = *m_Impl;
        if (!hub.RoomMode || member.empty() || member.size() > 64 || description.empty() ||
            description.size() > MaxDescriptionBytes || description.find('\0') != std::string::npos)
            return 0;
        if (!hub.Options.Initiator)
            return hub.AddRoomPeer(member, &description);
        if (hub.Links.empty())
            return 0;
        auto& [id, link] = *hub.Links.begin();
        if (link.RoomMember != member || link.State != Phase::AwaitAnswer ||
            Clock::now() >= link.Deadline || !link.Out.empty() ||
            !link.Rtc->SetRemoteDescription(link.Generation, description))
            return 0;
        link.SupportsFieldOffers = OffersSupported(description);
        link.State = Phase::Negotiating;
        return id;
    }

    bool PeerHub::PollSignal(uint32_t& peer, std::string& description)
    {
        if (!m_Impl->RoomMode)
            return false;
        for (auto& [id, link] : m_Impl->Links)
        {
            if (link.Out.empty() || Clock::now() >= link.Deadline)
                continue;
            peer = id;
            description = std::exchange(link.Out, {});
            return true;
        }
        return false;
    }

    std::string PeerHub::RoomPlayer(uint32_t peer) const
    {
        const auto it = m_Impl->Links.find(peer);
        return it == m_Impl->Links.end() ? std::string{} : it->second.RoomMember;
    }

    void PeerHub::Pump()
    {
        auto& hub = *m_Impl;
        if (hub.Listener != INVALID_SOCKET && hub.Events.size() < EventBudget)
            hub.Accept();
        auto it = hub.Links.upper_bound(hub.LastPolled);
        for (auto remaining = hub.Links.size(); remaining; --remaining)
        {
            if (it == hub.Links.end())
                it = hub.Links.begin();
            auto current = it++;
            if (!hub.PumpLink(current->first, current->second))
                hub.Links.erase(current);
        }
    }

    bool PeerHub::Poll(HubEvent& event)
    {
        auto& hub = *m_Impl;
        if (hub.Events.empty())
            return false;
        event = std::move(hub.Events.front());
        hub.QueuedBytes -= event.Data.size();
        hub.Events.pop_front();
        return true;
    }

    SendResult PeerHub::Send(uint32_t peer, Channel lane, const uint8_t* data, std::size_t bytes)
    {
        auto it = m_Impl->Links.find(peer);
        if (it == m_Impl->Links.end() || it->second.State != Phase::Open)
            return SendResult::Closed;
        return it->second.Rtc->Send(it->second.Generation, lane, data, bytes);
    }

    void PeerHub::Drop(uint32_t peer)
    {
        auto& hub = *m_Impl;
        if (!hub.Links.erase(peer))
            return;
        for (auto it = hub.Events.begin(); it != hub.Events.end();)
        {
            if (it->Peer == peer)
            {
                hub.QueuedBytes -= it->Data.size();
                it = hub.Events.erase(it);
            }
            else
                ++it;
        }
        hub.Finish(peer, Kind::Closed, "peer dropped");
    }

    TransportStats PeerHub::Stats(uint32_t peer) const
    {
        const auto it = m_Impl->Links.find(peer);
        if (it == m_Impl->Links.end() || !it->second.Rtc)
            return {};
        auto stats = it->second.Rtc->Stats();
        for (const auto& event : m_Impl->Events)
            if (event.Peer == peer)
                stats.QueuedBytes += event.Data.size();
        return stats;
    }

    void PeerHub::Stop() { m_Impl->Stop(); }

    bool PeerHub::ShutdownWorkers()
    {
        std::lock_guard lock(LifetimeMutex);
        if (ActiveHubs)
            return false;
        try
        {
            auto workers = rtc::Cleanup();
            if (workers.wait_for(std::chrono::seconds(5)) != std::future_status::ready)
                return false;
            workers.get();
            return true;
        }
        catch (const std::exception&)
        {
            return false;
        }
    }

    uint16_t PeerHub::Port() const { return m_Impl->BoundPort; }
    std::string PeerHub::Error() const { return m_Impl->LastError; }
}
