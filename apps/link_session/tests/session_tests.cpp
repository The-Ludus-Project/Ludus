#include "../session.h"

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/time/time.hpp>
#include <ludus/network/core/link_simulator.h>

#include <catch2/catch_test_macros.hpp>

namespace
{
using namespace ludus::link_session;
using ludus::foundation::uint64;
using ludus::foundation::usize;
using ludus::foundation::time::Milliseconds;
using ludus::network::LinkCounters;
using ludus::network::SIMULATOR_CAPACITY;

void CheckDirection(const Direction& actual, const Direction& replay, const LinkCounters& expected, usize peak)
{
    for (const Direction* direction : {&actual, &replay})
    {
        CHECK(direction->Counters.Accepted == expected.Accepted);
        CHECK(direction->Counters.Dropped == expected.Dropped);
        CHECK(direction->Counters.Duplicated == expected.Duplicated);
        CHECK(direction->Counters.Delivered == expected.Delivered);
        CHECK(direction->Counters.RejectedFull == expected.RejectedFull);
        CHECK(direction->PeakPending == peak);
        REQUIRE(direction->Deliveries.GetSize() == expected.Delivered);
    }
    for (usize i = 0; i < actual.Deliveries.GetSize(); ++i)
    {
        CAPTURE(i);
        CHECK(actual.Deliveries[i] == replay.Deliveries[i]);
    }
}

void Replay(const Links& links, Report& outSingle, Report& outGrouped)
{
    // Some 10 ms frames produce no tick. Every 50 ms frame after the baseline produces three.
    REQUIRE(RunSession(links, Milliseconds(10), outSingle) == true);
    REQUIRE(RunSession(links, Milliseconds(50), outGrouped) == true);
    REQUIRE(outSingle.CompletedTicks == 120);
    REQUIRE(outGrouped.CompletedTicks == outSingle.CompletedTicks);
}

TEST_CASE("Both peers consume zero-delay volleys at the next BeginTick")
{
    Report single;
    Report grouped;
    Replay({}, single, grouped);
    constexpr LinkCounters CONTROL{ .Accepted = SEND_TICKS, .Delivered = SEND_TICKS };
    CheckDirection(single.ToFirst, grouped.ToFirst, CONTROL, 1);
    CheckDirection(single.ToSecond, grouped.ToSecond, CONTROL, 1);
    for (usize i = 0; i < SEND_TICKS; ++i)
    {
        const uint64 tick = i + 1;
        CAPTURE(tick);
        const Delivery& toFirst = single.ToFirst.Deliveries[i];
        const Delivery& toSecond = single.ToSecond.Deliveries[i];
        CHECK(toFirst.SentTick == tick);
        CHECK(toSecond.SentTick == tick);
        CHECK(toFirst.ReceivedTick == tick + 1);
        CHECK(toSecond.ReceivedTick == tick + 1);
        // First serves on tick 1, second returns on tick 2, then they alternate.
        CHECK(toFirst.Rally == tick - tick % 2);
        CHECK(toSecond.Rally == tick - (tick + 1) % 2);
    }
}

TEST_CASE("Seeded links replay reordering, duplicates, loss and recovery after saturation")
{
    Report single;
    Report grouped;
    Replay(MakeAdverseLinks(), single, grouped);
    constexpr LinkCounters FIRST
    {
        .Accepted = 56,
        .Dropped = 6,
        .Duplicated = 13,
        .Delivered = 69,
        .RejectedFull = 18,
    };
    constexpr LinkCounters SECOND
    {
        .Accepted = 56,
        .Dropped = 6,
        .Duplicated = 14,
        .Delivered = 70,
        .RejectedFull = 18,
    };
    CheckDirection(single.ToFirst, grouped.ToFirst, FIRST, SIMULATOR_CAPACITY);
    CheckDirection(single.ToSecond, grouped.ToSecond, SECOND, SIMULATOR_CAPACITY);
    const Direction& first = single.ToFirst;
    CHECK(first.Deliveries[0] == Delivery{3, 39, 0});
    CHECK(first.Deliveries[1] == first.Deliveries[0]);
    CHECK(first.Deliveries[2] == Delivery{4, 39, 0});
    CHECK(first.Deliveries[3] == first.Deliveries[2]);
    CHECK(first.Deliveries[4] == Delivery{1, 39, 0});
    // Repeated snapshots of the same volley still produce just one return.
    CHECK(first.Deliveries[FIRST.Delivered - 1] == Delivery{SEND_TICKS, 118, 2});
    CHECK(single.ToSecond.Deliveries[SECOND.Delivered - 1] == Delivery{78, 114, 3});
    CHECK(single.ToSecond.Deliveries[0] == Delivery{2, 35, 1});
    CHECK(single.ToSecond.Deliveries[1] == Delivery{1, 37, 1});
}

TEST_CASE("A one-direction deadline uses absolute tick microseconds without cumulative rounding")
{
    Links links;
    links.ToFirst.DelayUs = 33'334;
    Report report;
    REQUIRE(RunSession(links, Milliseconds(50), report) == true);
    REQUIRE(report.ToFirst.Deliveries.GetSize() == SEND_TICKS);
    // Tick 1 to 3 spans 33,334 us. Tick 2 to 4 spans 33,333 us.
    CHECK(report.ToFirst.Deliveries[0].ReceivedTick == 3);
    CHECK(report.ToFirst.Deliveries[1].ReceivedTick == 5);
    REQUIRE(report.ToSecond.Deliveries.GetSize() == SEND_TICKS);
    CHECK(report.ToSecond.Deliveries[0].ReceivedTick == 2);
}
} // namespace
