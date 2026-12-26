#include "session.h"

#include <ludus/foundation/base/types.h>

#include <ludus/foundation/time/time.hpp>
#include <ludus/gameplay/world/status.h>
#include <ludus/gameplay/world/tick_driver.h>
#include <ludus/network/core/link_simulator.h>
#include <ludus/network/core/send_queue.h>

namespace ludus::link_session
{
namespace
{
using foundation::uint64;
using foundation::uint8;
using gameplay::world::Status;
using network::LinkStatus;
namespace time = foundation::time;

constexpr uint64 SESSION_SECONDS = 2;
constexpr uint64 SESSION_TICKS = SESSION_SECONDS * gameplay::world::DEFAULT_TICKS_PER_SECOND;
constexpr uint64 MICROSECONDS_PER_SECOND = time::NANOSECONDS_PER_SECOND / time::NANOSECONDS_PER_MICROSECOND;
constexpr foundation::usize MESSAGE_BYTES = 2;
// Both the tick and the longest possible rally fit in one byte.
static_assert(SEND_TICKS < SESSION_TICKS && SESSION_TICKS <= static_cast<uint8>(~uint8{0}));

struct TickTime final
{
    uint64 Number;
    uint64 Microseconds;
};

struct Peer final
{
    network::LinkSimulator Incoming;
    uint8 Rally = 0;
};

struct Session final
{
    Report& Result;
    Peer First{};
    Peer Second{};
};

Status DrainDue(Peer& inoutPeer, Direction& inoutTrace, TickTime tick, uint8& outHighest) noexcept
{
    outHighest = 0;
    network::OwnedMessage message;
    for (;;)
    {
        const LinkStatus status = inoutPeer.Incoming.Receive(tick.Microseconds, message);
        if (status == LinkStatus::Empty)
        {
            return Status::Success;
        }
        if (status != LinkStatus::Ok || message.Size != MESSAGE_BYTES)
        {
            return Status::InvalidConfiguration;
        }
        const uint8 rally = message.Bytes[1];
        if (inoutTrace.Deliveries.TryAdd({message.Bytes[0], tick.Number, rally}) == false)
        {
            return Status::CapacityExceeded;
        }
        if (rally > outHighest)
        {
            outHighest = rally;
        }
    }
}

bool SendOutput(const Peer& sender, Peer& inoutReceiver, Direction& inoutTrace, TickTime tick) noexcept
{
    network::OwnedMessage message;
    message.Size = MESSAGE_BYTES;
    message.Bytes[0] = static_cast<uint8>(tick.Number);
    message.Bytes[1] = sender.Rally;
    const LinkStatus status = inoutReceiver.Incoming.Send(tick.Microseconds, message.GetBytes());
    const foundation::usize pending = inoutReceiver.Incoming.GetPendingCount();
    if (pending > inoutTrace.PeakPending)
    {
        inoutTrace.PeakPending = pending;
    }
    // Each tick supersedes the preceding snapshot. Never retry a lost or refused send.
    return status == LinkStatus::Ok || status == LinkStatus::Dropped || status == LinkStatus::Full;
}

Status RunTick(void* contextOrNull, gameplay::world::TickInput) noexcept
{
    if (contextOrNull == nullptr)
    {
        return Status::InvalidConfiguration;
    }
    Session& session = *static_cast<Session*>(contextOrNull);
    Report& result = session.Result;
    const uint64 number = result.CompletedTicks + 1;
    // Scale the absolute tick once. Rounding each step separately would drift at 60 Hz.
    const TickTime tick
    {
        .Number = number,
        .Microseconds = number * MICROSECONDS_PER_SECOND / gameplay::world::DEFAULT_TICKS_PER_SECOND,
    };

    // BeginTick snapshots both inboxes before either peer plays.
    uint8 firstInput = 0;
    uint8 secondInput = 0;
    const Status first = DrainDue(session.First, result.ToFirst, tick, firstInput);
    if (first != Status::Success)
    {
        return first;
    }
    const Status second = DrainDue(session.Second, result.ToSecond, tick, secondInput);
    if (second != Status::Success)
    {
        return second;
    }

    // Return the latest volley once. Old or duplicate snapshots cannot advance the rally.
    if (firstInput > session.First.Rally)
    {
        session.First.Rally = firstInput + 1;
    }
    if (secondInput > session.Second.Rally)
    {
        session.Second.Rally = secondInput + 1;
    }

    // EndTick publishes the step before either outbound link sees its output.
    result.CompletedTicks = tick.Number;
    if (tick.Number <= SEND_TICKS && (SendOutput(session.First, session.Second, result.ToSecond, tick) == false ||
                                      SendOutput(session.Second, session.First, result.ToFirst, tick) == false))
    {
        return Status::InvalidConfiguration;
    }
    return Status::Success;
}
} // namespace

Links MakeAdverseLinks() noexcept
{
    // Hold more than a queue's worth of ticks before the first possible delivery.
    constexpr network::LinkConfig ADVERSE
    {
        .DelayUs = 540'000,
        .JitterUs = 100'000,
        .LossPerTenThousand = 1'000,
        .DuplicatePerTenThousand = 3'000,
        .Seed = 1,
    };
    Links links{ADVERSE, ADVERSE};
    links.ToSecond.Seed = 2;
    return links;
}

bool RunSession(const Links& links, time::Duration frameInterval, Report& outReport) noexcept
{
    outReport = {};
    Session session{ .Result = outReport };
    session.First.Rally = 1;
    constexpr uint64 SESSION_NANOSECONDS = time::Seconds(SESSION_SECONDS).Nanoseconds;
    if (frameInterval.Nanoseconds == 0 || SESSION_NANOSECONDS % frameInterval.Nanoseconds != 0 ||
        session.First.Incoming.Reset(links.ToFirst) != LinkStatus::Ok ||
        session.Second.Incoming.Reset(links.ToSecond) != LinkStatus::Ok)
    {
        return false;
    }

    gameplay::world::TickDriver driver;
    for (uint64 elapsed = 0; elapsed <= SESSION_NANOSECONDS; elapsed += frameInterval.Nanoseconds)
    {
        if (driver.Advance({RunTick, &session}, time::Timestamp{elapsed}, {}) != Status::Success)
        {
            return false;
        }
    }
    outReport.ToFirst.Counters = session.First.Incoming.GetCounters();
    outReport.ToSecond.Counters = session.Second.Incoming.GetCounters();
    return outReport.CompletedTicks == SESSION_TICKS && session.First.Incoming.GetPendingCount() == 0 &&
           session.Second.Incoming.GetPendingCount() == 0;
}
} // namespace ludus::link_session
