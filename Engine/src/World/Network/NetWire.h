#pragma once
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>
#include <stdexcept>

namespace World::Network::Wire
{
    using Bytes = std::vector<uint8_t>;
    enum class Kind : uint8_t { Hello=1, Welcome, Reject, Roster, Ready, Leave, Kick, Scene, Message,
                                Forget, Despawn, Transform, Hide, Ack, ChangeOwner, Resync, Suspend, Baseline,
                                Spawn, LevelLoaded, LevelStart, AutoField, RevokeFields, RequestLimited };

    struct Writer
    {
        Bytes Data;
        explicit Writer(Kind kind) : Data{uint8_t(kind)} {}
        Writer& U8(uint8_t v) { Data.push_back(v); return *this; }
        Writer& U32(uint32_t v)
        {
            for (int shift=24; shift>=0; shift-=8) Data.push_back(uint8_t(v >> shift));
            return *this;
        }
        Writer& U64(uint64_t v) { return U32(uint32_t(v >> 32)).U32(uint32_t(v)); }
        Writer& Blob(const void* ptr, std::size_t size)
        {
            if (size)
            {
                auto first = static_cast<const uint8_t*>(ptr);
                Data.insert(Data.end(), first, first+size);
            }
            return *this;
        }
        Writer& Text(const std::string& text) { return U32(uint32_t(text.size())).Blob(text.data(),text.size()); }
    };

    class Reader
    {
        const Bytes& m_Data;
        std::size_t m_Pos = 0;
    public:
        explicit Reader(const Bytes& bytes) : m_Data(bytes) {}
        std::size_t Left() const { return m_Data.size() - m_Pos; }
        void End() const { if (Left()) throw std::invalid_argument("trailing protocol bytes"); }
        const uint8_t* Take(std::size_t n)
        {
            if (n > Left()) throw std::invalid_argument("truncated protocol packet");
            const uint8_t* result = m_Data.data()+m_Pos;
            m_Pos += n;
            return result;
        }
        uint8_t U8() { return *Take(1); }
        uint32_t U32()
        {
            auto p = Take(4);
            return uint32_t(p[0])<<24 | uint32_t(p[1])<<16 | uint32_t(p[2])<<8 | p[3];
        }
        uint64_t U64() { uint64_t high=U32(); return (high<<32)|U32(); }
        std::string Text(uint32_t maxSize)
        {
            auto size=U32();
            if(size>maxSize) throw std::invalid_argument("text exceeds protocol limit");
            return {reinterpret_cast<const char*>(Take(size)),size};
        }
    };
}
