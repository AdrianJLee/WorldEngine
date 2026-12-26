#include "World/Network/LanDiscovery.h"

#include <winsock2.h>
#include <ws2tcpip.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <deque>
#include <exception>
#include <random>
#include <set>
#include <utility>

namespace World::Network
{
    namespace
    {
        using LanClock = std::chrono::steady_clock;
        using Datagram = std::array<uint8_t, 22>;
        constexpr uint8_t QueryType = 1;
        constexpr uint8_t ReplyType = 2;
        constexpr unsigned MaxDatagramsPerPump = 64;
        constexpr unsigned MaxRepliesPerSecond = 64;
        constexpr unsigned MaxResults = 128;

        // Fixed-size request and reply: WL, version, type, 8-byte query nonce,
        // protocol (u32), signaling port, player count and capacity (u16 each).
        // No variable text, struct padding, credentials or nominated addresses.
        void Put16(uint8_t* dst, uint16_t value)
        {
            value = htons(value);
            std::memcpy(dst, &value, sizeof(value));
        }

        uint16_t Get16(const uint8_t* src)
        {
            uint16_t value;
            std::memcpy(&value, src, sizeof(value));
            return ntohs(value);
        }

        bool Valid(const LanRoom& room)
        {
            return room.Port && room.Capacity && room.Players <= room.Capacity;
        }

        bool ParseIp(const std::string& ipv4, in_addr& address)
        {
            return ipv4.find('\0') == std::string::npos && inet_pton(AF_INET, ipv4.c_str(), &address) == 1;
        }
    }

    struct LanDiscovery::Impl
    {
        SOCKET Socket = INVALID_SOCKET;
        sockaddr_in Target{};
        LanClock::time_point Deadline{};
        Datagram Packet{};
        std::set<std::pair<uint32_t, uint16_t>> Seen;
        std::deque<LanRoom> Results;
        std::string LastError;
        unsigned Replies = 0;
        uint16_t BoundPort = 0;
        bool Host = false;
        bool Started = false;

        void Close()
        {
            if (Socket != INVALID_SOCKET)
                closesocket(std::exchange(Socket, INVALID_SOCKET));
            if (std::exchange(Started, false))
                WSACleanup();
            BoundPort = 0;
        }

        void Stop()
        {
            Close();
            Results.clear();
            Seen.clear();
            LastError.clear();
            Replies = 0;
            Target = {};
            Packet = {};
        }

        bool Fail(const char* message)
        {
            Close();
            LastError = message;
            return false;
        }

        bool Start(const std::string& ipv4, uint16_t port, bool host)
        {
            Stop();
            Host = host;
            WSADATA wsa{};
            if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0)
                return Fail("Winsock unavailable");
            Started = true;
            sockaddr_in address{};
            address.sin_family = AF_INET;
            address.sin_port = htons(port);
            if (!ipv4.empty() && (!ParseIp(ipv4, address.sin_addr) ||
                                  ntohl(address.sin_addr.s_addr) >= 0xe0000000u))
                return Fail("invalid discovery bind address");
            Socket = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
            u_long mode = 1;
            const DWORD ttl = 1;
            int size = sizeof(address);
            if (Socket == INVALID_SOCKET || ioctlsocket(Socket, FIONBIO, &mode) ||
                setsockopt(Socket, IPPROTO_IP, IP_TTL, reinterpret_cast<const char*>(&ttl), sizeof(ttl)) ||
                ::bind(Socket, reinterpret_cast<sockaddr*>(&address), sizeof(address)) ||
                getsockname(Socket, reinterpret_cast<sockaddr*>(&address), &size))
                return Fail("cannot bind discovery socket");
            BoundPort = ntohs(address.sin_port);
            Packet[0] = 'W';
            Packet[1] = 'L';
            Packet[2] = 1;
            Packet[3] = Host ? ReplyType : QueryType;
            return true;
        }

        bool SendTo(const sockaddr_in& address) const
        {
            const int size = static_cast<int>(Packet.size());
            return sendto(Socket, reinterpret_cast<const char*>(Packet.data()), size, 0,
                          reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == size;
        }

        void Answer(const Datagram& query, const sockaddr_in& from)
        {
            if (Replies >= MaxRepliesPerSecond || query[3] != QueryType ||
                !std::all_of(query.begin() + 12, query.end(), [](uint8_t b) { return b == 0; }))
                return;
            std::copy_n(query.data() + 4, 8, Packet.data() + 4);
            ++Replies;
            if (!SendTo(from))
                LastError = "discovery reply failed";
        }

        void Collect(const Datagram& reply, const sockaddr_in& from)
        {
            if (Seen.size() >= MaxResults || reply[3] != ReplyType || from.sin_port != Target.sin_port ||
                (Target.sin_addr.s_addr != INADDR_BROADCAST && Target.sin_addr.s_addr != from.sin_addr.s_addr) ||
                std::memcmp(Packet.data() + 4, reply.data() + 4, 8) != 0)
                return;
            LanRoom room;
            uint32_t protocol;
            std::memcpy(&protocol, reply.data() + 12, sizeof(protocol));
            room.Protocol = ntohl(protocol);
            room.Port = Get16(reply.data() + 16);
            room.Players = Get16(reply.data() + 18);
            room.Capacity = Get16(reply.data() + 20);
            char address[INET_ADDRSTRLEN]{};
            if (!Valid(room) || !inet_ntop(AF_INET, &from.sin_addr, address, sizeof(address)) ||
                !Seen.emplace(from.sin_addr.s_addr, room.Port).second)
                return;
            room.Address = address;
            Results.push_back(std::move(room));
        }
    };

    LanDiscovery::LanDiscovery() : m_Impl(std::make_unique<Impl>()) {}
    LanDiscovery::~LanDiscovery() { Stop(); }

    bool LanDiscovery::Advertise(const std::string& bind, uint16_t port, const LanRoom& room)
    {
        auto& lan = *m_Impl;
        if (!lan.Start(bind, port, true))
            return false;
        if (!Update(room))
            return lan.Fail("invalid room summary");
        lan.Deadline = LanClock::now() + std::chrono::seconds(1);
        return true;
    }

    bool LanDiscovery::Update(const LanRoom& room)
    {
        auto& lan = *m_Impl;
        if (!lan.Host || lan.Socket == INVALID_SOCKET || !Valid(room))
            return false;
        const auto protocol = htonl(room.Protocol);
        std::memcpy(lan.Packet.data() + 12, &protocol, sizeof(protocol));
        Put16(lan.Packet.data() + 16, room.Port);
        Put16(lan.Packet.data() + 18, room.Players);
        Put16(lan.Packet.data() + 20, room.Capacity);
        return true;
    }

    bool LanDiscovery::Query(const std::string& ipv4, uint16_t port)
    {
        auto& lan = *m_Impl;
        if (!lan.Start({}, 0, false))
            return false;
        lan.Target.sin_family = AF_INET;
        lan.Target.sin_port = htons(port);
        if (!port || !ParseIp(ipv4, lan.Target.sin_addr) || lan.Target.sin_addr.s_addr == INADDR_ANY ||
            (lan.Target.sin_addr.s_addr != INADDR_BROADCAST && ntohl(lan.Target.sin_addr.s_addr) >= 0xe0000000u))
            return lan.Fail("invalid discovery destination");
        const BOOL enable = TRUE;
        if (setsockopt(lan.Socket, SOL_SOCKET, SO_BROADCAST, reinterpret_cast<const char*>(&enable), sizeof(enable)))
            return lan.Fail("cannot enable discovery broadcast");
        try
        {
            std::random_device random;
            for (int i = 4; i < 12; i += 4)
            {
                const uint32_t word = random();
                std::memcpy(lan.Packet.data() + i, &word, sizeof(word));
            }
        }
        catch (const std::exception&)
        {
            return lan.Fail("discovery nonce unavailable");
        }
        if (!lan.SendTo(lan.Target))
            return lan.Fail("discovery query failed");
        lan.Deadline = LanClock::now() + std::chrono::seconds(3);
        return true;
    }

    void LanDiscovery::Pump()
    {
        auto& lan = *m_Impl;
        if (lan.Socket == INVALID_SOCKET)
            return;
        const auto now = LanClock::now();
        if (now >= lan.Deadline)
        {
            if (!lan.Host)
            {
                lan.Close();
                return;
            }
            lan.Replies = 0;
            lan.Deadline = now + std::chrono::seconds(1);
        }
        for (unsigned i = 0; i < MaxDatagramsPerPump; ++i)
        {
            Datagram packet{};
            sockaddr_in from{};
            int size = sizeof(from);
            const int n = recvfrom(lan.Socket, reinterpret_cast<char*>(packet.data()), static_cast<int>(packet.size()),
                                   0, reinterpret_cast<sockaddr*>(&from), &size);
            if (n == SOCKET_ERROR)
            {
                const int error = WSAGetLastError();
                if (error == WSAEMSGSIZE || error == WSAECONNRESET)
                    continue;
                if (error != WSAEWOULDBLOCK)
                    lan.LastError = "discovery receive failed";
                break;
            }
            if (n != static_cast<int>(packet.size()) || !from.sin_port || from.sin_addr.s_addr == INADDR_ANY ||
                ntohl(from.sin_addr.s_addr) >= 0xe0000000u || std::memcmp(packet.data(), lan.Packet.data(), 3) != 0)
                continue;
            if (lan.Host)
                lan.Answer(packet, from);
            else
                lan.Collect(packet, from);
        }
    }

    bool LanDiscovery::Poll(LanRoom& room)
    {
        if (m_Impl->Results.empty())
            return false;
        room = std::move(m_Impl->Results.front());
        m_Impl->Results.pop_front();
        return true;
    }

    void LanDiscovery::Stop() { m_Impl->Stop(); }
    uint16_t LanDiscovery::Port() const { return m_Impl->BoundPort; }
    std::string LanDiscovery::Error() const { return m_Impl->LastError; }
}
