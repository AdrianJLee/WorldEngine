#pragma once

#include <cstdint>
#include <memory>

namespace World::Network
{
    class PeerHub;
    struct ConnectOptions;

    // Session-thread adapter for a pre-joined WorldOnline room. Owns Poll for
    // this token while running. No service or RTC work is started by default.
    class RoomSignaling final
    {
    public:
        RoomSignaling();
        ~RoomSignaling();
        RoomSignaling(const RoomSignaling&) = delete;
        RoomSignaling& operator=(const RoomSignaling&) = delete;

        // Empty arguments read WLD_ONLINE_ROOM and WLD_ONLINE_TOKEN. Start
        // schedules verification. Ready becomes true only after a valid Poll.
        bool Start(PeerHub& hub, bool host, uint32_t maxPeers, const ConnectOptions& rtc,
                   const char* code, const char* token = nullptr);
        bool Enabled() const;
        bool Ready() const;
        bool Frozen() const; // original direct pair only, no new signaling
        const char* LocalPlayer() const;
        const char* Error() const;
        // Pass the sole remote peer of a fully admitted two-player session,
        // or zero. An open RTC path by itself is not game admission.
        bool Pump(PeerHub& hub, uint32_t admittedPeer); // before PeerHub::Pump, false is terminal
        void Stop();            // before PeerHub::Stop

    private:
        struct Impl;
        std::unique_ptr<Impl> m_Impl;
        const char* m_Error = "";
    };
}
