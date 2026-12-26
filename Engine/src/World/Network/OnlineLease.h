#pragma once

#include <cstdint>
#include <memory>
#include <string>

namespace World::Network
{
    // Owned by a dedicated session, never by a player VM. All calls, including
    // completion delivery, run on the session thread. HTTP runs in ServiceClient.
    class OnlineLease final
    {
    public:
        OnlineLease();
        ~OnlineLease();
        OnlineLease(const OnlineLease&) = delete;
        OnlineLease& operator=(const OnlineLease&) = delete;

        // An absent server key opts out. Snapshot optional WE_ONLINE_REGION and
        // WE_ONLINE_MODE once, so a replacement lease uses the same playlist.
        bool Start(const char* bind, uint16_t port, uint32_t capacity, uint32_t version = 1);
        bool Enabled() const;
        const char* Status() const;

        // False rejects synchronously. Each accepted request has one Poll result.
        // An empty playerId rejects the peer. Keep a successful ID through the
        // reconnect grace period, and Release it even if the peer has disappeared.
        bool Begin(uint32_t peer, const std::string& ticket);
        void Pump();
        bool Poll(uint32_t& peer, std::string& playerId);
        void Release(const std::string& playerId);

        void Drain();
        // Bounded best effort. Only an acknowledged, empty drain can release
        // this instance's endpoint before lease expiry.
        void Stop();

    private:
        struct Impl;
        std::unique_ptr<Impl> m_Impl;
    };
}
