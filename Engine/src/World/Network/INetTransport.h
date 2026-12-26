#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

// Internal to the runtime. SDK objects and these owning containers never cross the Game ABI.
namespace World::Network
{
    enum class Channel : uint8_t { Control, Realtime };
    enum class SendResult : uint8_t { Accepted, Backpressure, Closed, TooLarge, Invalid };
    enum class EventType : uint8_t { Description, Open, Message, Closed, Failed };
    enum class Path : uint8_t { Unknown, Direct, Relay };

    using ConnectionId = uint64_t;
    constexpr std::size_t MaxControlBytes = 64 * 1024;
    constexpr std::size_t MaxRealtimeBytes = 1200;
    constexpr std::size_t MaxDescriptionBytes = 64 * 1024;

    struct ConnectOptions
    {
        bool Initiator = false;
        bool RelayOnly = false;
        std::string BindAddress;
        std::string TurnHost;
        uint16_t TurnPort = 0;
        std::string TurnUser;
        std::string TurnPassword;
        std::size_t QueueBytes = 1024 * 1024;
        std::size_t QueueMessages = 1024;
        uint32_t HandshakeTimeoutMs = 15000;
    };

    struct TransportEvent
    {
        ConnectionId Id = 0;
        EventType Type = EventType::Failed;
        Channel Lane = Channel::Control;
        std::vector<uint8_t> Data;
        std::string Text; // Local SDP for Description, otherwise a non-sensitive diagnostic.
    };

    struct TransportStats
    {
        Path Route = Path::Unknown;
        uint64_t BytesSent = 0;
        uint64_t BytesReceived = 0;
        uint64_t DroppedRealtime = 0;
        uint64_t BackpressureCount = 0;
        std::size_t QueuedBytes = 0;
        std::size_t BufferedBytes = 0;
        uint32_t RttMs = 0;
    };

    // One peer per instance. All calls are made by the owning thread. RTC workers enqueue only.
    // Connection ids are nonzero generations. Drain Poll to Closed/Failed before
    // reusing this instance. Old ids cannot send to a reconnected peer.
    class INetTransport
    {
    public:
        virtual ~INetTransport() = default;
        virtual ConnectionId Connect(const ConnectOptions& options) = 0;
        virtual bool SetRemoteDescription(ConnectionId id, const std::string& sdp) = 0;
        virtual bool Poll(TransportEvent& event) = 0;
        virtual SendResult Send(ConnectionId id, Channel lane, const uint8_t* data, std::size_t size) = 0;
        virtual void Close(ConnectionId id) = 0;
        virtual TransportStats Stats() const = 0;
    };

    std::unique_ptr<INetTransport> CreateRtcTransport();
}
