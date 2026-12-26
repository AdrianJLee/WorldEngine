#pragma once

#include "World/Core/Export.h"
#include <glm/vec3.hpp>
#include <cstdint>

namespace World { class Scene; }

namespace World::Network
{
    // One game-thread stream per actor, owned and freed by WorldRuntime.
    // Input sequences order samples. Corrections acknowledge *local fixed ticks*.
    class WLD_API NetMotion final
    {
    public:
        NetMotion(uint32_t fixedHz, float maxSpeed, const glm::vec3& origin);
        ~NetMotion();
        NetMotion(const NetMotion&) = delete;
        NetMotion& operator=(const NetMotion&) = delete;

        bool SubmitInput(uint32_t sequence, const glm::vec3& axes, uint32_t pressed = 0);
        bool Advance(uint64_t tick, Scene* authority = nullptr, float sweepRadius = 0,
                     uint32_t layerMask = UINT32_MAX);
        bool NextEdge(uint64_t& tick, uint32_t& pressed);
        bool Reconcile(uint64_t confirmedTick, const glm::vec3& position);
        glm::vec3 Position() const;
        uint64_t Tick() const;
        uint32_t Sequence() const;
        uint32_t PendingSteps() const;
        float LastCorrection() const;

        // Remote samples never feed the local prediction or physics solver.
        bool Snapshot(uint64_t serverTick, uint64_t arrivalTick, const glm::vec3& position, bool teleport = false);
        bool SampleRemote(double localTick, double delayTicks, glm::vec3& position) const;
        double ClockOffset() const;

    private:
        struct Data;
        Data* m_Data;
    };

    // Independent fixed-step archive for authoritative box-collider queries.
    class WLD_API NetHistory final
    {
    public:
        explicit NetHistory(uint32_t fixedHz);
        ~NetHistory();
        NetHistory(const NetHistory&) = delete;
        NetHistory& operator=(const NetHistory&) = delete;

        bool TrackEye(uint64_t shooter, const glm::vec3& localEye);
        void ForgetEye(uint64_t shooter);
        bool Capture(const Scene& scene, uint64_t tick);
        // A valid miss returns true with hit = 0. Missing or expired samples fail.
        bool SampleHistory(uint64_t now, uint64_t tick, uint64_t shooter, const glm::vec3& direction,
                           float range, uint64_t& hit, float& distance, glm::vec3& origin) const;

    private:
        struct Data;
        Data* m_Data;
    };

    enum class TurnResult : uint8_t { Played, Duplicate, InvalidSequence, StaleVersion, OutOfTurn, MissingCard, Closed };

    // Authority-only card game. Seating follows the first deal to each player.
    class WLD_API NetTurn final
    {
    public:
        NetTurn();
        ~NetTurn();
        NetTurn(const NetTurn&) = delete;
        NetTurn& operator=(const NetTurn&) = delete;

        bool Deal(uint32_t player, uint32_t card);
        bool Start(uint64_t tick, uint32_t turnTicks);
        void Advance(uint64_t tick);
        TurnResult Play(uint64_t tick, uint32_t player, uint32_t command, uint32_t version, uint32_t card);
        uint32_t ActivePlayer() const;
        uint32_t Version() const;
        uint64_t Deadline() const;
        uint32_t CardCount(uint32_t owner) const;
        uint32_t Card(uint32_t viewer, uint32_t owner, uint32_t index) const;

    private:
        struct Data;
        Data* m_Data;
    };
}
