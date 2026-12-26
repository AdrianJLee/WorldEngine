#include "World/Network/LanDiscovery.h"
#include "World/Network/PeerHub.h"

#include <winsock2.h>
#include <ws2tcpip.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <thread>

namespace
{
    using namespace World::Network;
    using namespace std::chrono_literals;
    using Kind = HubEvent::Kind;
    using Bytes = std::vector<uint8_t>;
    constexpr const char* Loopback = "127.0.0.1";

    void Check(bool ok, const std::string& message)
    {
        if (!ok)
            throw std::runtime_error(message);
    }

    template<class Predicate>
    void Until(Predicate success, const char* description, std::chrono::milliseconds timeout = 15s)
    {
        const auto deadline = std::chrono::steady_clock::now() + timeout;
        do
        {
            if (success())
                return;
            std::this_thread::sleep_for(1ms);
        } while (std::chrono::steady_clock::now() < deadline);
        throw std::runtime_error(description);
    }

    Bytes Entity(const char* uuid)
    {
        const auto root = std::filesystem::path(__FILE__).parent_path().parent_path().parent_path();
        const auto file = root / "templates/project-example/assets/levels/Physics3DTest/entities" /
                          (std::string(uuid) + ".entity");
        std::ifstream stream(file, std::ios::binary);
        const std::string text{std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
        Check(text.find(uuid) != std::string::npos && text.size() <= MaxRealtimeBytes, "missing Physics3DTest entity");
        return Bytes(text.begin(), text.end());
    }

    HubEvent Next(PeerHub& source, Kind kind, std::initializer_list<PeerHub*> others = {})
    {
        HubEvent event;
        Until([&] {
            for (auto* hub : others)
                hub->Pump();
            source.Pump();
            return source.Poll(event);
        }, "timed out waiting for hub event");
        Check(event.Peer && event.Type == kind, "unexpected hub event: " + event.Reason);
        return event;
    }

    void Send(PeerHub& hub, uint32_t peer, Channel lane, const Bytes& data)
    {
        Until([&] {
            hub.Pump();
            auto result = hub.Send(peer, lane, data.data(), data.size());
            Check(result == SendResult::Accepted || result == SendResult::Backpressure, "RTC send rejected");
            return result == SendResult::Accepted;
        }, "backpressure did not clear", 3s);
    }

    void MultiPeer()
    {
        const auto box = Entity("960000000000000004");
        const auto floor = Entity("960000000000000003");
        PeerHub host, a, b, extra;
        ConnectOptions options;
        options.QueueBytes = 4096;
        Check(host.Listen(Loopback, 0, 2, options), "listen failed");
        const auto port = host.Port();
        Check(port && a.Dial(Loopback, port, options) && b.Dial(Loopback, port, options), "dial failed");
        Check(!PeerHub::ShutdownWorkers(), "cleanup while active");
        const auto first = Next(host, Kind::Open, {&a, &b}).Peer;
        const auto second = Next(host, Kind::Open, {&a, &b}).Peer;
        const auto aId = Next(a, Kind::Open, {&host, &b}).Peer;
        const auto bId = Next(b, Kind::Open, {&host, &a}).Peer;
        Check(first != second && host.Stats(first).Route == Path::Direct && host.Stats(second).Route == Path::Direct,
              "expected distinct direct peers");
        Check(extra.Dial(Loopback, port, options), "full-room dial failed synchronously");
        Check(Next(extra, Kind::Failed, {&host}).Reason == "room full", "missing capacity rejection");
        extra.Stop();

        // Learn the mapping from actual payloads, never TCP accept order or client handles.
        Send(a, aId, Channel::Control, box);
        Send(b, bId, Channel::Control, floor);
        const auto x = Next(host, Kind::Message, {&a, &b});
        const auto y = Next(host, Kind::Message, {&a, &b});
        Check(x.Lane == Channel::Control && y.Lane == Channel::Control &&
              ((x.Data == box && y.Data == floor) || (x.Data == floor && y.Data == box)) &&
              ((x.Peer == first && y.Peer == second) || (x.Peer == second && y.Peer == first)),
              "mixed peer identity or corrupted control payload");
        const auto hostA = x.Data == box ? x.Peer : y.Peer;
        const auto hostB = x.Data == floor ? x.Peer : y.Peer;
        Send(host, hostA, Channel::Realtime, floor);
        Send(host, hostB, Channel::Realtime, box);
        const auto atA = Next(a, Kind::Message, {&host});
        const auto atB = Next(b, Kind::Message, {&host});
        Check(atA.Peer == aId && atA.Lane == Channel::Realtime && atA.Data == floor &&
              atB.Peer == bId && atB.Lane == Channel::Realtime && atB.Data == box,
              "wrong recipient, channel, or realtime payload");
        Check(host.Stats(hostA).BytesReceived == box.size() && host.Stats(hostA).BytesSent == floor.size() &&
              host.Stats(hostB).BytesReceived == floor.size() && host.Stats(hostB).BytesSent == box.size(),
              "per-peer byte accounting mismatch");
        Bytes large(options.QueueBytes + 1);
        Check(a.Send(aId, Channel::Realtime, large.data(), large.size()) == SendResult::TooLarge &&
              a.Send(aId, Channel::Control, large.data(), large.size()) == SendResult::Backpressure &&
              a.Send(aId, Channel::Control, nullptr, 1) == SendResult::Invalid &&
              a.Stats(aId).BackpressureCount > 0, "send limits bypassed");

        host.Drop(hostA);
        host.Drop(hostA);
        Check(Next(host, Kind::Closed).Peer == hostA, "missing local close");
        Check(Next(a, Kind::Closed, {&host}).Peer == aId, "missing remote close");
        Check(host.Send(hostA, Channel::Control, box.data(), box.size()) == SendResult::Closed,
              "dropped handle still sends");
        Send(b, bId, Channel::Realtime, box);
        const auto survivor = Next(host, Kind::Message, {&b});
        Check(survivor.Peer == hostB && survivor.Data == box && survivor.Lane == Channel::Realtime,
              "dropping one peer disrupted another");

        a.Stop();
        Check(a.Dial(Loopback, port, options), "failed to reuse freed slot");
        const auto newA = Next(a, Kind::Open, {&host}).Peer;
        const auto replacement = Next(host, Kind::Open, {&a}).Peer;
        Check(newA != aId && replacement != hostA && replacement != hostB &&
              a.Send(aId, Channel::Control, box.data(), box.size()) == SendResult::Closed,
              "stale generation reached new peer");
        Send(host, replacement, Channel::Control, box);
        const auto rejoined = Next(a, Kind::Message, {&host});
        Check(rejoined.Data == box && rejoined.Lane == Channel::Control && rejoined.Peer == newA,
              "rejoined control stream failed");
        host.Stop();
        a.Stop();
        b.Stop();
        host.Stop();
        HubEvent event;
        Check(!host.Port() && !host.Poll(event) && !a.Poll(event), "stop left events or a bound port");
        Check(host.Listen(Loopback, port, 2, options) && host.Port() == port, "cannot reuse listener port");
        Check(a.Dial(Loopback, port, options), "cannot start cancellable dial");
        a.Stop();
        a.Pump();
        Check(!a.Poll(event), "cancelled attempt leaked an event");
    }

    // An independent socket lets the tests split/forge frames without modifying
    // production code. Its owning test keeps a hub/discovery Winsock lease active.
    struct Socket
    {
        explicit Socket(int type) : Value(socket(AF_INET, type, 0))
        {
            Check(Value != INVALID_SOCKET, "test socket creation failed");
            const DWORD timeout = 2000;
            Check(setsockopt(Value, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout),
                             sizeof(timeout)) == 0, "test socket timeout failed");
        }
        ~Socket() { closesocket(Value); }
        Socket(const Socket&) = delete;
        Socket& operator=(const Socket&) = delete;
        SOCKET Value;
    };

    sockaddr_in Address(uint16_t port)
    {
        sockaddr_in target{};
        target.sin_family = AF_INET;
        target.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        target.sin_port = htons(port);
        return target;
    }

    void RejectedHandshakes()
    {
        PeerHub host;
        ConnectOptions options;
        Check(!host.Listen(Loopback, 0, 0, options) && !host.Error().empty(), "zero capacity accepted");
        Check(!host.Dial("not an address", 1, options) && !host.Error().empty(), "malformed host accepted");
        options.RelayOnly = true;
        Check(!host.Listen(Loopback, 0, 1, options), "missing relay credentials accepted");
        options.RelayOnly = false;
        options.HandshakeTimeoutMs = 500;
        Check(host.Listen(Loopback, 0, 1, options), "test listener unavailable");
        auto address = Address(host.Port());
        {
            Socket client(SOCK_STREAM);
            Check(connect(client.Value, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0, "raw dial failed");
            const char header[] = {'W', 'H', 1, 4, 0, 1, 0, 1}; // one byte over the SDP bound
            Check(send(client.Value, header, 3, 0) == 3, "first header fragment failed");
            host.Pump();
            HubEvent event;
            Check(!host.Poll(event), "partial header was interpreted as complete");
            Check(send(client.Value, header + 3, 5, 0) == 5, "last header fragment failed");
            Check(Next(host, Kind::Failed).Reason == "invalid signaling frame", "oversize offer was not rejected");
        }
        {
            Socket silent(SOCK_STREAM);
            Check(connect(silent.Value, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0,
                  "failed to reclaim negotiation slot");
            Check(Next(host, Kind::Failed).Reason == "handshake timed out", "silent socket held slot indefinitely");
        }
        PeerHub client;
        Check(client.Dial(Loopback, host.Port(), options), "timeout dial failed");
        // Do not pump the listener: TCP can connect, but no ready frame will arrive.
        Check(Next(client, Kind::Failed).Reason == "handshake timed out", "client did not time out");
        HubEvent event;
        client.Pump();
        Check(!client.Poll(event), "duplicate connection terminal");
    }

    void Discovery()
    {
        LanDiscovery host, browser;
        PeerHub listener;
        Check(listener.Listen(Loopback, 0, 3, {}), "discovery signaling listener failed");
        LanRoom info{"not a public field", 0x01020304, listener.Port(), 1, 3};
        Check(host.Advertise(Loopback, 0, info), "advertise failed");
        const auto port = host.Port();
        auto browse = [&] {
            Check(browser.Query(Loopback, port), "query failed");
            LanRoom found;
            Until([&] {
                host.Pump();
                browser.Pump();
                return browser.Poll(found);
            }, "no discovery reply", 2s);
            Check(found.Address == Loopback && found.Port == listener.Port() && found.Protocol == info.Protocol &&
                  found.Players == info.Players && found.Capacity == info.Capacity, "incorrect room summary");
        };
        browse();
        info.Players = 3;
        Check(host.Update(info), "room update failed");
        auto invalid = info;
        ++invalid.Players;
        Check(!host.Update(invalid), "invalid occupancy accepted");
        browse();

        // Validate the actual LAN reply on the wire, independent of the browser decoder.
        Socket raw(SOCK_DGRAM);
        auto target = Address(port);
        std::array<uint8_t, 22> request{'W', 'L', 1, 1, 8, 7, 6, 5, 4, 3, 2, 1};
        Check(sendto(raw.Value, reinterpret_cast<const char*>(request.data()), 22, 0,
                     reinterpret_cast<sockaddr*>(&target), sizeof(target)) == 22, "raw query failed");
        host.Pump();
        std::array<uint8_t, 128> response{};
        const int count = recvfrom(raw.Value, reinterpret_cast<char*>(response.data()),
                                   static_cast<int>(response.size()), 0, nullptr, nullptr);
        const std::array<uint8_t, 22> expected{'W', 'L', 1, 2, 8, 7, 6, 5, 4, 3, 2, 1, 1, 2, 3, 4,
            static_cast<uint8_t>(info.Port >> 8), static_cast<uint8_t>(info.Port), 0, 3, 0, 3};
        Check(count == 22 && std::equal(expected.begin(), expected.end(), response.begin()),
              "LAN reply leaked non-public data or used incorrect byte order");
        host.Stop();
        Check(host.Advertise(Loopback, port, info), "cannot reuse discovery port");
        browser.Stop();
        LanRoom stale;
        Check(!browser.Poll(stale) && !browser.Port(), "discovery stop leaked stale state");
    }
}

int main()
{
    try
    {
        Discovery();
        RejectedHandshakes();
        MultiPeer();
        Check(PeerHub::ShutdownWorkers(), "RTC workers did not stop");
        std::cout << "Hub: discovery, rejection, timeout, RTC lanes, capacity, drop and rejoin passed\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << "Hub: " << error.what() << '\n';
        PeerHub::ShutdownWorkers();
        return 1;
    }
}
