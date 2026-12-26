#pragma once

#include "World/Network/INetTransport.h"

namespace World::Network
{
    struct HubEvent
    {
        enum class Kind : uint8_t { Open, Message, Closed, Failed };
        Kind Type = Kind::Failed;
        uint32_t Peer = 0;
        Channel Lane = Channel::Control;
        std::vector<uint8_t> Data;
        std::string Reason;
        bool SupportsFieldOffers = false; // Open only. Actual rules are checked on the control channel.
    };

    // Owned and pumped on the session thread. Each hub assigns its own nonzero peer
    // handles. They are never player identities and are not sent over the wire.
    class PeerHub
    {
    public:
        PeerHub();
        ~PeerHub();
        PeerHub(const PeerHub&) = delete;
        PeerHub& operator=(const PeerHub&) = delete;

        // Port zero selects a free listener port. Dial starts an asynchronous attempt.
        bool Listen(const std::string& bind, uint16_t port, uint32_t maxPeers, const ConnectOptions& rtc);
        bool Dial(const std::string& ipv4, uint16_t port, const ConnectOptions& rtc);
        // Room mode has no signaling socket. The caller authenticates membership
        // and the exchange before supplying an offer (host) or answer (client).
        // DialRoom and PushSignal return a nonzero local peer handle on success.
        bool ListenRoom(uint32_t maxPeers, const ConnectOptions& rtc);
        uint32_t DialRoom(const std::string& member, const ConnectOptions& rtc);
        uint32_t PushSignal(const std::string& member, const std::string& description);
        bool PollSignal(uint32_t& peer, std::string& description);
        std::string RoomPlayer(uint32_t peer) const;
        void Pump();
        bool Poll(HubEvent& event);
        SendResult Send(uint32_t peer, Channel lane, const uint8_t* data, std::size_t bytes);
        void Drop(uint32_t peer);
        void Stop();
        // Final runtime shutdown only, after all hubs have stopped and before
        // unloading the runtime. Never wait for workers from a DLL entry point.
        static bool ShutdownWorkers();
        TransportStats Stats(uint32_t peer) const;
        uint16_t Port() const;
        std::string Error() const;

    private:
        struct Impl;
        std::unique_ptr<Impl> m_Impl;
    };
}
