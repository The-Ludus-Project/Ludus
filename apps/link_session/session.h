#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/foundation/containers/fixed_array.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/network/core/link_simulator.h>

namespace ludus::link_session
{
inline constexpr foundation::uint64 SEND_TICKS = 80;
inline constexpr foundation::usize MAX_DELIVERIES = 2 * SEND_TICKS;

struct Delivery final
{
    foundation::uint64 SentTick;
    foundation::uint64 ReceivedTick;
    foundation::uint8 Rally;

    bool operator==(const Delivery&) const noexcept = default;
};

struct Direction final
{
    foundation::FixedArray<Delivery, MAX_DELIVERIES> Deliveries;
    network::LinkCounters Counters;
    foundation::usize PeakPending = 0;
};

struct Report final
{
    Direction ToFirst;
    Direction ToSecond;
    foundation::uint64 CompletedTicks = 0;
};

struct Links final
{
    network::LinkConfig ToFirst;
    network::LinkConfig ToSecond;
};

/// Independent seeds for the two directions. Default-constructed Links select the no-fault control.
[[nodiscard]] Links MakeAdverseLinks() noexcept;

/// Drive two seconds of synthetic frames. The positive frame interval must divide the session exactly.
/// Returns false on invalid settings, lost ticks, link errors or undrained packets.
[[nodiscard]] bool RunSession(const Links& links, foundation::time::Duration frameInterval, Report& outReport) noexcept;
} // namespace ludus::link_session
