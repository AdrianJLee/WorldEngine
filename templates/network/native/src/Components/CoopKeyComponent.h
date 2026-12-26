#pragma once

#include "World/Schema/Schema.h"
#include <cstdint>
#include <type_traits>

namespace World
{
    // Persistent UUIDs survive a scene reload. Runtime entity handles do not.
    struct CoopKeyComponent
    {
        uint64_t Door = 0;
        uint64_t PlayerOne = 0;
        uint64_t PlayerTwo = 0;
        float Radius = 2.0f;
        float Lift = 3.2f;
        int32_t Capacity = 1;

        WE_SCHEMA_BODY(Game, CoopKeyComponent, Component)
            WE_SCHEMA_META(Category("Network"), Doc("Single-use key. The authority checks distance and inventory before awarding it."))
            WE_FIELD(Door, UInt64, Doc("UUID of the networked door to raise. Zero leaves it unassigned."));
            WE_FIELD(PlayerOne, UInt64, Doc("UUID of player one's pawn. Zero leaves it unassigned."));
            WE_FIELD(PlayerTwo, UInt64, Doc("UUID of player two's pawn. Zero leaves it unassigned."));
            WE_FIELD(Radius, Float, Default(2.0f), Range(0.1f, 10.0f), Unit("m"), Step(0.1f),
                Doc("Maximum pickup distance in world space. Default 2 m."));
            WE_FIELD(Lift, Float, Default(3.2f), Range(0.5f, 20.0f), Unit("m"), Step(0.1f),
                Doc("Vertical travel of the door. Default 3.2 m."));
            WE_FIELD(Capacity, Int32, Default(1), Range(0, 4), Step(1),
                Doc("Available inventory slots per player. Default 1. Set to 0 to test rejection."));
        WE_SCHEMA_END
    };

    static_assert(sizeof(CoopKeyComponent) <= 64 && std::is_trivially_copyable_v<CoopKeyComponent>);
}
