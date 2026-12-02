#pragma once

#include <ludus/foundation/base/types.h>
#include <ludus/network/core/link_simulator.h>

namespace ludus::network::test
{
inline constexpr uint32 START_POSITION = 16;
inline constexpr uint32 WALL_POSITION = 32;
inline constexpr uint32 BOUNCE_TICK = WALL_POSITION - START_POSITION;
inline constexpr uint32 STOP_TICK = 24;
inline constexpr uint32 REVERSE_TICK = 36;
inline constexpr uint32 SETTLE_TICK = 42;
inline constexpr uint32 ROUTE_TICKS = 64;
inline constexpr uint32 LATE_PACKET_SEND_TICK = 12;
inline constexpr uint32 LATE_PACKET_ARRIVAL_TICK = 15;
inline constexpr uint32 FIRST_PRESENTATION_TICK = 12;
inline constexpr uint32 PLAYOUT_DELAY_TICKS = 9;
inline constexpr foundation::float64 LATE_PRESENTATION_PHASE = 0.25;
inline constexpr foundation::float64 EARLY_PRESENTATION_PHASE = -LATE_PRESENTATION_PHASE;
inline constexpr uint32 MAX_DISPLAY_AGE_TICKS = 10;
inline constexpr uint32 MAX_PRESENTATION_UNDERFLOWS = 4;
inline constexpr uint32 MAX_DISPLAY_ERROR = 1;
inline constexpr LinkConfig ASYMMETRIC_LINK
{
    .DelayUs = 2,
    .JitterUs = 5,
    .LossPerTenThousand = 930,
    .DuplicatePerTenThousand = 700,
    .Seed = 154,
};

// One spatial axis, unit speed, elastic contact with a static plane and two prescribed stops.
// The continuous route is also the oracle between integer server ticks.
[[nodiscard]] inline foundation::float64 GetRoutePosition(foundation::float64 tick) noexcept
{
    if (tick <= BOUNCE_TICK)
    {
        return START_POSITION + tick;
    }
    if (tick <= STOP_TICK)
    {
        return WALL_POSITION - (tick - BOUNCE_TICK);
    }
    constexpr uint32 STOP_POSITION = WALL_POSITION - (STOP_TICK - BOUNCE_TICK);
    if (tick <= REVERSE_TICK)
    {
        return STOP_POSITION;
    }
    if (tick <= SETTLE_TICK)
    {
        return STOP_POSITION + (tick - REVERSE_TICK);
    }
    return STOP_POSITION + (SETTLE_TICK - REVERSE_TICK);
}
} // namespace ludus::network::test
