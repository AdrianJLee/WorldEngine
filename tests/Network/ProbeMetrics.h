#pragma once

#include "World/Network/INetTransport.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <psapi.h>
#else
#include <sys/resource.h>
#endif

namespace ProbeMetrics
{
    namespace Detail
    {
        inline void WriteBigEndian(uint8_t* out, std::size_t width, uint64_t value)
        {
            while (width)
            {
                out[--width] = static_cast<uint8_t>(value);
                value >>= 8;
            }
        }
    }

    // Both peers start with an open connection and an empty event queue. The
    // supervisor never participates in an individual round trip.
    inline std::vector<uint8_t> Echo(World::Network::INetTransport& peer, World::Network::ConnectionId id,
                                     bool active, const std::vector<uint8_t>& payload)
    {
        using namespace World::Network;
        using namespace std::chrono_literals;
        using Clock = std::chrono::steady_clock;
        constexpr uint32_t Samples = 32;
        constexpr std::size_t Prefix = sizeof(uint32_t);
        if (!id || payload.empty() || payload.size() > MaxControlBytes - Prefix)
            throw std::runtime_error("Invalid echo connection or payload size");

        std::vector<uint8_t> frame(Prefix);
        frame.insert(frame.end(), payload.begin(), payload.end());
        std::vector<uint8_t> samples(active ? Samples * sizeof(uint64_t) : 0);
        const auto deadline = Clock::now() + 10s;
        const auto now = [&] {
            const auto time = Clock::now();
            if (time >= deadline)
                throw std::runtime_error("Echo exchange exceeded 10 seconds");
            return time;
        };
        const auto idle = [&](Clock::time_point since) {
            // Let RTC workers run without adding a timer tick to every local
            // packet. Back off on stalls so a missing peer cannot burn a core.
            if (now() - since < 4ms)
                std::this_thread::yield();
            else
                std::this_thread::sleep_for(200us);
        };
        const auto send = [&](const std::vector<uint8_t>& data) {
            const auto waiting = now();
            for (;;)
            {
                const auto start = now();
                const auto result = peer.Send(id, Channel::Control, data.data(), data.size());
                if (result == SendResult::Accepted)
                    return start;
                if (result != SendResult::Backpressure)
                    throw std::runtime_error("Echo control send failed");
                idle(waiting);
            }
        };

        for (uint32_t sequence = 0; sequence <= Samples; ++sequence)
        {
            Detail::WriteBigEndian(frame.data(), Prefix, sequence);
            TransportEvent event;
            const auto start = active ? send(frame) : now();
            while (!peer.Poll(event))
                idle(start);
            const auto received = now();
            if (event.Id != id || event.Type != EventType::Message || event.Lane != Channel::Control)
                throw std::runtime_error("Unexpected transport event during echo");
            if (event.Data != frame)
                throw std::runtime_error("Incorrect echo sequence or payload at round " + std::to_string(sequence));
            if (!active)
                send(event.Data);
            else if (sequence != 0) // Round zero warms up the channel and the peer command loop.
            {
                const auto us = std::chrono::duration_cast<std::chrono::microseconds>(received - start);
                Detail::WriteBigEndian(samples.data() + (sequence - 1) * sizeof(uint64_t),
                                       sizeof(uint64_t), static_cast<uint64_t>(us.count()));
            }
        }
        now();
        return samples;
    }

    // Process lifetime totals, including RTC worker threads. Wire order is
    // user CPU (us), kernel CPU (us), peak resident memory (bytes).
    inline std::vector<uint8_t> Resources()
    {
#ifdef _WIN32
        const auto process = GetCurrentProcess();
        FILETIME created{}, exited{}, kernel{}, user{};
        if (!GetProcessTimes(process, &created, &exited, &kernel, &user))
            throw std::runtime_error("GetProcessTimes failed");
        PROCESS_MEMORY_COUNTERS memory{};
        memory.cb = sizeof(memory);
        if (!GetProcessMemoryInfo(process, &memory, memory.cb))
            throw std::runtime_error("GetProcessMemoryInfo failed");
        const auto micros = [](FILETIME time) {
            const uint64_t ticks = (uint64_t{time.dwHighDateTime} << 32) | time.dwLowDateTime;
            return ticks / 10; // FILETIME counts 100 ns intervals.
        };
        const uint64_t values[] = {micros(user), micros(kernel), memory.PeakWorkingSetSize};
#else
        rusage usage{};
        if (getrusage(RUSAGE_SELF, &usage) != 0)
            throw std::runtime_error("getrusage failed");
        const auto micros = [](timeval time) {
            return static_cast<uint64_t>(time.tv_sec) * 1000000 + static_cast<uint64_t>(time.tv_usec);
        };
        // Linux reports ru_maxrss in KiB.
        const uint64_t values[] = {micros(usage.ru_utime), micros(usage.ru_stime),
                                   static_cast<uint64_t>(usage.ru_maxrss) * 1024};
#endif
        std::vector<uint8_t> wire(sizeof(values));
        std::size_t offset = 0;
        for (const auto value : values)
        {
            Detail::WriteBigEndian(wire.data() + offset, sizeof(value), value);
            offset += sizeof(value);
        }
        return wire;
    }
}
