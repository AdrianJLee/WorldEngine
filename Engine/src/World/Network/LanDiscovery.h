#pragma once

#include <cstdint>
#include <memory>
#include <string>

namespace World::Network
{
    // Only these numeric fields are advertised. Address comes from recvfrom().
    struct LanRoom
    {
        std::string Address;
        uint32_t Protocol = 0;
        uint16_t Port = 0;
        uint16_t Players = 0;
        uint16_t Capacity = 0;
    };

    class LanDiscovery
    {
    public:
        static constexpr uint16_t DefaultPort = 39621;
        LanDiscovery();
        ~LanDiscovery();
        LanDiscovery(const LanDiscovery&) = delete;
        LanDiscovery& operator=(const LanDiscovery&) = delete;

        // Host: bind a query socket and publish the current summary. Port zero
        // selects a free discovery port. Stop also clears any outstanding query.
        bool Advertise(const std::string& bind, uint16_t port, const LanRoom& room);
        bool Update(const LanRoom& room);
        // Browser: send one query and collect matching responses for three seconds.
        bool Query(const std::string& ipv4 = "255.255.255.255", uint16_t port = DefaultPort);
        void Pump();
        bool Poll(LanRoom& room);
        void Stop();
        uint16_t Port() const;
        std::string Error() const;

    private:
        struct Impl;
        std::unique_ptr<Impl> m_Impl;
    };
}
