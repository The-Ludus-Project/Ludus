#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/gameplay/world/action_wake_index.h>

#include <catch2/catch_test_macros.hpp>

namespace
{
using namespace ludus::foundation;
using namespace ludus::gameplay::world;

TEST_CASE("The wake index preserves stable order across heap updates", "[world][agents]")
{
    constexpr usize CAPACITY = 6;
    constexpr uint64 LAST_TICK = 8;
    ActionWakeIndex index;
    REQUIRE(index.TryInitialize({ .SlotCount = CAPACITY }) == Status::Success);
    StaticArray<ActionWaitTicket, CAPACITY> tickets{};
    REQUIRE(index.Schedule(0, LAST_TICK, true, tickets[0]) == Status::Success);
    REQUIRE(index.Schedule(1, 2, false, tickets[1]) == Status::Success);
    REQUIRE(index.Schedule(2, 2, false, tickets[2]) == Status::Success);
    REQUIRE(index.Schedule(3, 7, true, tickets[3]) == Status::Success);
    REQUIRE(index.Schedule(4, 4, false, tickets[4]) == Status::Success);
    REQUIRE(index.Schedule(5, 3, false, tickets[5]) == Status::Success);
    REQUIRE(index.GetScheduledCount() == CAPACITY);
    REQUIRE(index.Schedule(CAPACITY, 1, true, tickets[0]) == Status::InvalidConfiguration);
    REQUIRE(index.Schedule(0, 1, true, tickets[0]) == Status::InvalidPhase);
    REQUIRE(index.Cancel(tickets[2]));
    REQUIRE(index.Cancel(tickets[4]));
    REQUIRE(index.Signal(tickets[3]));
    REQUIRE(index.Signal(tickets[0]));
    REQUIRE_FALSE(index.Signal(tickets[0]));
    REQUIRE_FALSE(index.Signal(tickets[1]));

    BorrowedView<const ActionWake> wakes;
    REQUIRE(index.Capture(1, wakes) == Status::Success);
    REQUIRE(wakes.GetSize() == 2);
    CHECK(wakes[0].Ticket == tickets[0]);
    CHECK(wakes[1].Ticket == tickets[3]);
    CHECK(wakes[0].Tick == 1);
    CHECK(wakes[1].Tick == 1);
    CHECK(wakes[0].Reason == ActionWakeReason::Event);
    CHECK(wakes[1].Reason == ActionWakeReason::Event);
    REQUIRE(index.Consume(wakes[0].Ticket));
    REQUIRE(index.Capture(2, wakes) == Status::InvalidPhase);
    REQUIRE(index.Cancel(wakes[1].Ticket));
    REQUIRE_FALSE(index.Consume(wakes[1].Ticket));

    for (uint64 tick = 2; tick <= LAST_TICK; ++tick)
    {
        REQUIRE(index.Capture(tick, wakes) == Status::Success);
        if (tick == 2 || tick == 3)
        {
            REQUIRE(wakes.GetSize() == 1);
            CHECK(wakes[0].Ticket == (tick == 2 ? tickets[1] : tickets[5]));
            CHECK(wakes[0].Reason == ActionWakeReason::Deadline);
            CHECK(wakes[0].Tick == tick);
            REQUIRE(index.Consume(wakes[0].Ticket));
        }
        else
        {
            CHECK(wakes.IsEmpty());
        }
    }
    CHECK(index.GetScheduledCount() == 0);
}

TEST_CASE("Captured tickets cannot cross owners or resume a rearmed slot", "[world][agents]")
{
    constexpr uint64 START_TICK = 8;
    ActionWakeIndex index;
    ActionWakeIndex other;
    REQUIRE(index.TryInitialize({ .SlotCount = 1, .CompletedTick = START_TICK }) == Status::Success);
    REQUIRE(other.TryInitialize({ .SlotCount = 1, .CompletedTick = START_TICK }) == Status::Success);
    ActionWaitTicket oldWait;
    ActionWaitTicket newWait;
    ActionWaitTicket foreignWait;
    REQUIRE(index.Schedule(0, START_TICK + 2, true, oldWait) == Status::Success);
    REQUIRE(other.Schedule(0, START_TICK + 2, true, foreignWait) == Status::Success);
    REQUIRE_FALSE(index.Signal(foreignWait));
    REQUIRE_FALSE(index.Cancel(foreignWait));
    REQUIRE(index.Signal(oldWait));
    BorrowedView<const ActionWake> wakes;
    REQUIRE(index.Capture(START_TICK + 1, wakes) == Status::Success);
    REQUIRE(wakes.GetSize() == 1);
    REQUIRE(index.Consume(wakes[0].Ticket));
    REQUIRE(index.Schedule(0, START_TICK + 3, true, newWait) == Status::Success);
    REQUIRE(index.Capture(START_TICK + 2, wakes) == Status::Success);
    REQUIRE(wakes.IsEmpty());
    REQUIRE_FALSE(index.Cancel(oldWait));
    REQUIRE_FALSE(index.Consume(oldWait));
    REQUIRE_FALSE(index.Signal(oldWait));
    REQUIRE(index.Capture(START_TICK + 3, wakes) == Status::Success);
    REQUIRE(wakes.GetSize() == 1);
    CHECK(wakes[0].Ticket == newWait);
    CHECK(wakes[0].Reason == ActionWakeReason::Deadline);
    REQUIRE(index.Consume(newWait));
}
TEST_CASE("Rescheduling replaces a pending wait while preserving equal-tick order", "[world][agents]")
{
    ActionWakeIndex index;
    REQUIRE(index.TryInitialize({ .SlotCount = 2 }) == Status::Success);
    ActionWaitTicket first;
    ActionWaitTicket second;
    REQUIRE(index.Schedule(1, 2, false, second) == Status::Success);
    REQUIRE(index.Schedule(0, 1, false, first) == Status::Success);
    REQUIRE(index.Signal(first) == false);
    const ActionWaitTicket retired = first;

    REQUIRE(index.Reschedule(first, 2, true, first) == Status::Success);
    CHECK(retired != first);
    CHECK(index.Reschedule(retired, 1, false, first) == Status::InvalidPhase);
    CHECK(index.GetScheduledCount() == 2);
    CHECK(index.Cancel(retired) == false);

    BorrowedView<const ActionWake> wakes;
    REQUIRE(index.Capture(1, wakes) == Status::Success);
    CHECK(wakes.IsEmpty());
    REQUIRE(index.Capture(2, wakes) == Status::Success);
    REQUIRE(wakes.GetSize() == 2);
    CHECK(wakes[0].Ticket == first);
    CHECK(wakes[1].Ticket == second);
    REQUIRE(index.Consume(first));
    REQUIRE(index.Consume(second));
}
} // namespace
