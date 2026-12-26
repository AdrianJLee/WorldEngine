// N0 peer. The supervisor exchanges descriptions over private stdin/stdout pipes.
// All tested payloads travel between two independent RTC stacks, never over this pipe.
#include "World/Network/INetTransport.h"
#include "World/Network/LatestState.h"
#include "ProbeMetrics.h"
#include <rtc/global.hpp>

#include <array>
#include <charconv>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <thread>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

namespace
{
    using namespace World::Network;
    using namespace std::chrono_literals;
    using Bytes = std::vector<uint8_t>;
    using Header = std::array<uint8_t, 13>;

    std::string Env(const char* name)
    {
        const auto* value = std::getenv(name);
        return value ? value : "";
    }

    uint64_t Read(const uint8_t* bytes, unsigned count)
    {
        uint64_t value = 0;
        for (unsigned i = 0; i < count; ++i)
            value = (value << 8) | bytes[i];
        return value;
    }

    void Write(uint8_t* bytes, unsigned count, uint64_t value)
    {
        while (count)
        {
            bytes[--count] = static_cast<uint8_t>(value);
            value >>= 8;
        }
    }

    void Reply(char type, ConnectionId id, const void* data = nullptr, std::size_t size = 0)
    {
        Header header{};
        header[0] = static_cast<uint8_t>(type);
        Write(header.data() + 1, 8, id);
        Write(header.data() + 9, 4, size);
        std::cout.write(reinterpret_cast<const char*>(header.data()), header.size());
        if (size)
            std::cout.write(static_cast<const char*>(data), size);
        std::cout.flush();
        if (!std::cout)
            throw std::runtime_error("Supervisor stopped reading");
    }

    void Poll(INetTransport& peer, uint64_t timeout)
    {
        if (timeout > 30000)
            throw std::runtime_error("Poll timeout out of range");
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout);
        TransportEvent e;
        for (;;)
        {
            if (peer.Poll(e))
            {
                switch (e.Type)
                {
                    case EventType::Description: return Reply('D', e.Id, e.Text.data(), e.Text.size());
                    case EventType::Open: return Reply('O', e.Id);
                    case EventType::Message:
                        return Reply(e.Lane == Channel::Control ? 'C' : 'R', e.Id, e.Data.data(), e.Data.size());
                    case EventType::Closed: return Reply('X', e.Id);
                    case EventType::Failed: return Reply('F', e.Id, e.Text.data(), e.Text.size());
                }
            }
            if (std::chrono::steady_clock::now() >= deadline)
                return Reply('-', 0);
            std::this_thread::sleep_for(1ms);
        }
    }

    ConnectOptions Options(bool initiator, const Bytes& data)
    {
        if (data.size() != 8)
            throw std::runtime_error("Invalid limits");
        ConnectOptions opts;
        opts.Initiator = initiator;
        if (Env("WE_PROBE_SHORT_TIMEOUT") == "1")
            opts.HandshakeTimeoutMs = 1500;
        opts.QueueBytes = static_cast<std::size_t>(Read(data.data(), 4));
        opts.QueueMessages = static_cast<std::size_t>(Read(data.data() + 4, 4));
        opts.BindAddress = Env("WE_PROBE_BIND");
        if (opts.BindAddress.empty())
            opts.BindAddress = "127.0.0.1";
        const auto port = Env("WE_TURN_PORT");
        if (!port.empty())
        {
            opts.RelayOnly = true;
            opts.TurnHost = Env("WE_TURN_HOST");
            if (opts.TurnHost.empty())
                opts.TurnHost = "127.0.0.1";
            const auto* end = port.data() + port.size();
            const auto result = std::from_chars(port.data(), end, opts.TurnPort);
            if (result.ec != std::errc{} || result.ptr != end || !opts.TurnPort)
                throw std::runtime_error("Invalid TURN port");
            opts.TurnUser = Env("WE_TURN_USER");
            opts.TurnPassword = Env("WE_TURN_PASSWORD");
        }
        return opts;
    }

    void StateSample(INetTransport& peer, ConnectionId id, const Bytes& data)
    {
        LatestState pending(id);
        if (!pending.Stage(1, data) || pending.Flush(peer, 10, 2) != SendResult::Invalid ||
            !pending.Stage(9, Bytes{1}) || !pending.Stage(10, data) || pending.Stage(9, data) ||
            pending.Flush(peer, 10, 2) != SendResult::Accepted)
            throw std::runtime_error("Snapshot coalescing failed");
        Reply('+', id);
    }

    void Serve()
    {
        auto peer = CreateRtcTransport();
        Header header;
        std::optional<LatestState> state;
        while (std::cin.read(reinterpret_cast<char*>(header.data()), header.size()))
        {
            const auto id = Read(header.data() + 1, 8);
            const auto size = Read(header.data() + 9, 4);
            if (size > MaxDescriptionBytes + 1)
                throw std::runtime_error("Oversized probe frame");
            Bytes data(static_cast<std::size_t>(size));
            if (size && !std::cin.read(reinterpret_cast<char*>(data.data()), data.size()))
                throw std::runtime_error("Truncated probe frame");

            switch (header[0])
            {
                case 'A':
                case 'B':
                {
                    const auto generation = peer->Connect(Options(header[0] == 'A', data));
                    if (generation)
                        state.emplace(generation);
                    Reply('I', generation);
                    break;
                }
                case 'E':
                case 'e':
                case 'M':
                {
                    const auto values = header[0] == 'M' ? ProbeMetrics::Resources() :
                        ProbeMetrics::Echo(*peer, id, header[0] == 'E', data);
                    Reply('+', id, values.data(), values.size());
                    break;
                }
                case 'S': StateSample(*peer, id, data); break;
                case 'V':
                {
                    if (!state || data.size() != 8)
                        throw std::runtime_error("Invalid snapshot query");
                    TransportEvent e;
                    const auto deadline = std::chrono::steady_clock::now() + 3s;
                    while (!peer->Poll(e) && std::chrono::steady_clock::now() < deadline)
                        std::this_thread::sleep_for(1ms);
                    if (e.Type != EventType::Message || e.Lane != Channel::Realtime || e.Id != id)
                        throw std::runtime_error("Expected a realtime packet");
                    const bool applied = state->Apply(e, Read(data.data(), 8), 2);
                    const auto& value = state->Value();
                    Reply(applied ? '+' : '-', id, value.data(), value.size());
                    break;
                }
                case 'D':
                    Reply(peer->SetRemoteDescription(id, std::string(data.begin(), data.end())) ? '+' : '!', id);
                    break;
                case 'P':
                    Poll(*peer, id);
                    break;
                case 'C':
                case 'R':
                {
                    const auto lane = header[0] == 'C' ? Channel::Control : Channel::Realtime;
                    const auto result = peer->Send(id, lane, data.data(), data.size());
                    switch (result)
                    {
                        case SendResult::Accepted: Reply('+', id); break;
                        case SendResult::Backpressure: Reply('B', id); break;
                        case SendResult::Closed: Reply('X', id); break;
                        case SendResult::TooLarge: Reply('L', id); break;
                        case SendResult::Invalid: Reply('!', id); break;
                    }
                    break;
                }
                case 'T':
                {
                    const auto s = peer->Stats();
                    const uint64_t counters[] = {s.BytesSent, s.BytesReceived, s.DroppedRealtime,
                        s.BackpressureCount, s.QueuedBytes, s.BufferedBytes, s.RttMs};
                    std::array<uint8_t, sizeof(counters)> wire{};
                    for (std::size_t i = 0; i < std::size(counters); ++i)
                        Write(wire.data() + 8 * i, 8, counters[i]);
                    const char route = s.Route == Path::Direct ? 'd' : s.Route == Path::Relay ? 'r' : '?';
                    Reply(route, id, wire.data(), wire.size());
                    break;
                }
                case 'X':
                    peer->Close(id);
                    Reply('+', id);
                    break;
                case 'Q': return;
                default: throw std::runtime_error("Unknown probe command");
            }
        }
        if (std::cin.gcount() || !std::cin.eof())
            throw std::runtime_error("Truncated probe header");
    }
}

int main()
{
#ifdef _WIN32
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    try
    {
        rtc::InitLogger(rtc::LogLevel::None);
        rtc::SetThreadPoolSize(3);
        Serve();
        auto cleanup = rtc::Cleanup();
        if (cleanup.wait_for(std::chrono::seconds(5)) != std::future_status::ready)
            throw std::runtime_error("RTC workers did not shut down");
        cleanup.get();
        return 0;
    }
    catch (const std::exception& e)
    {
        std::cerr << "WorldNetProbe: " << e.what() << '\n';
        return 1;
    }
}
