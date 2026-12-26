#pragma once

#include <cstddef>
#include <cstdint>

namespace RelayMeter
{
    // UDP payload on the client-facing leg and the data inside its TURN envelope.
    // The latter still includes any tunneled ICE checks, DTLS and SCTP overhead.
    struct Traffic
    {
        std::uint64_t DatagramBytes = 0;
        std::uint64_t PayloadBytes = 0;
    };

    constexpr std::uint16_t AllocateRequest = 0x0003;
    constexpr std::uint16_t RefreshRequest = 0x0004;
    constexpr std::uint16_t AllocateSuccess = 0x0103;
    constexpr std::uint16_t AllocateError = 0x0113;
    constexpr std::uint16_t RefreshSuccess = 0x0104;
    constexpr std::uint16_t SendIndication = 0x0016;
    constexpr std::uint16_t DataIndication = 0x0017;
    constexpr std::uint16_t ChannelData = 0x4000;

    struct Frame
    {
        std::uint32_t LifetimeSeconds = 0;
        std::uint16_t Type = 0;
        std::uint16_t PayloadBytes = 0;
        bool HasIntegrity = false;
        std::uint16_t ErrorCode = 0;
    };

    inline std::uint16_t Read16(const std::uint8_t* data)
    {
        return static_cast<std::uint16_t>((data[0] << 8) | data[1]);
    }

    inline std::size_t Padded(std::size_t length)
    {
        return (length + 3) & ~std::size_t{3};
    }

    // Decode only the framing needed by the meter. libjuice handles authentication,
    // permissions and channel bindings. No packed wire structs or unaligned reads.
    inline bool Decode(const std::uint8_t* data, std::size_t size, Frame& result)
    {
        if (size < 4)
            return false;
        const auto type = Read16(data);
        const auto length = Read16(data + 2);
        if (type >= 0x4000 && type <= 0x4fff)
        {
            // RFC 8656: UDP ChannelData padding is optional and is never payload.
            if (size - 4 != length && size - 4 != Padded(length))
                return false;
            result = {0, ChannelData, length};
            return true;
        }

        constexpr std::size_t Header = 20;
        if (size < Header || (type & 0xc000) != 0 || size - Header != length ||
            Read16(data + 4) != 0x2112 || Read16(data + 6) != 0xa442)
            return false;

        result = {0, type, 0};
        bool hasPeer = false;
        bool hasData = false;
        for (std::size_t offset = Header; offset < size; )
        {
            if (size - offset < 4)
                return false;
            const auto attribute = Read16(data + offset);
            const auto bytes = Read16(data + offset + 2);
            offset += 4;
            if (Padded(bytes) > size - offset)
                return false;
            const auto* value = data + offset;
            if (attribute == 0x0009 && bytes >= 4) // ERROR-CODE
                result.ErrorCode = static_cast<std::uint16_t>((value[2] & 7) * 100 + value[3]);
            if (attribute == 0x000d && bytes == 4) // LIFETIME
                result.LifetimeSeconds = (std::uint32_t{Read16(value)} << 16) | Read16(value + 2);
            if ((attribute == 0x0008 && bytes == 20) || (attribute == 0x001c && bytes == 32))
                result.HasIntegrity = true; // Presence only. libjuice checks integrity.
            if (attribute == 0x0012) // XOR-PEER-ADDRESS
                hasPeer = (bytes == 8 && value[1] == 1) || (bytes == 20 && value[1] == 2);
            if (attribute == 0x0013) // DATA
            {
                if (hasData)
                    return false;
                hasData = true;
                result.PayloadBytes = bytes;
            }
            offset += Padded(bytes);
        }
        if (type == SendIndication || type == DataIndication)
            return hasPeer && hasData;
        result.PayloadBytes = 0;
        return true;
    }
}
