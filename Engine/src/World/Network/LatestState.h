#pragma once

#include "World/Network/INetTransport.h"

#include <utility>

namespace World::Network
{
    // Optional policy for one replaceable, unidirectional snapshot stream.
    // The owner supplies the current authoritative simulation tick (not wall time).
    // Use a fresh instance per connection generation and simulation epoch.
    class LatestState
    {
    public:
        explicit LatestState(ConnectionId connection) : m_Connection(connection) {}

        bool Stage(uint64_t tick, const std::vector<uint8_t>& data)
        {
            if (!tick || tick <= m_Staged || data.empty() || data.size() > MaxRealtimeBytes - Header)
                return false;
            std::vector<uint8_t> packet(Header);
            for (std::size_t i = 0; i < Header; ++i)
                packet[i] = static_cast<uint8_t>(tick >> (8 * (Header - 1 - i)));
            packet.insert(packet.end(), data.begin(), data.end());
            m_Pending = std::move(packet);
            m_Staged = tick;
            return true;
        }

        // Backpressure leaves exactly one replaceable packet pending.
        SendResult Flush(INetTransport& peer, uint64_t now, uint64_t maxAge)
        {
            if (m_Pending.empty() || m_Staged > now)
                return SendResult::Invalid;
            if (now - m_Staged > maxAge)
            {
                m_Pending.clear();
                return SendResult::Invalid;
            }
            auto result = peer.Send(m_Connection, Channel::Realtime, m_Pending.data(), m_Pending.size());
            if (result != SendResult::Backpressure)
                m_Pending.clear();
            return result;
        }

        bool Apply(const TransportEvent& event, uint64_t now, uint64_t maxAge)
        {
            if (event.Id != m_Connection || event.Type != EventType::Message ||
                event.Lane != Channel::Realtime || event.Data.size() <= Header ||
                event.Data.size() > MaxRealtimeBytes)
                return false;
            uint64_t tick = 0;
            for (std::size_t i = 0; i < Header; ++i)
                tick = (tick << 8) | event.Data[i];
            if (tick <= m_Applied || tick > now || now - tick > maxAge)
                return false;
            m_Value.assign(event.Data.begin() + Header, event.Data.end());
            m_Applied = tick;
            return true;
        }

        uint64_t Tick() const { return m_Applied; }
        const std::vector<uint8_t>& Value() const { return m_Value; }

    private:
        static constexpr std::size_t Header = sizeof(uint64_t);
        ConnectionId m_Connection;
        uint64_t m_Staged = 0;
        uint64_t m_Applied = 0;
        std::vector<uint8_t> m_Pending;
        std::vector<uint8_t> m_Value;
    };
}
