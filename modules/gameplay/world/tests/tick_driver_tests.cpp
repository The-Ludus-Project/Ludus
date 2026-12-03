#include <ludus/gameplay/world/tick_driver.h>

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/foundation/time/timers.hpp>

#include <catch2/catch_test_macros.hpp>

using namespace ludus::gameplay::world;
using ludus::foundation::StaticArray;
using ludus::foundation::uint64;
using ludus::foundation::usize;
using ludus::foundation::time::Duration;
using ludus::foundation::time::FrameSample;
using ludus::foundation::time::NANOSECONDS_PER_MILLISECOND;
using ludus::foundation::time::NANOSECONDS_PER_SECOND;
using ludus::foundation::time::Timestamp;
using ludus::foundation::time::TimeStatus;

namespace
{
// A long-uptime epoch: integer intervals must stay exact far from zero.
constexpr uint64 EPOCH = uint64{1} << 62U;
constexpr usize PARTITION_COUNT = 7;

Timestamp MakeTimestamp(uint64 nanoseconds)
{
    return {EPOCH + nanoseconds};
}

uint64 GetAccountedTime(const TickDriver& driver)
{
    return driver.GetAcceptedTime().Nanoseconds + driver.GetClampedTime().Nanoseconds +
           driver.GetExcludedTime().Nanoseconds;
}

Status CountTick(void* contextOrNull, TickInput /*input*/) noexcept
{
    LUDUS_ASSERT(contextOrNull != nullptr);
    ++*static_cast<uint64*>(contextOrNull);
    return Status::Success;
}

struct TickAccounting final
{
    uint64 Ticks = 0;
    uint64 Phase = 0;
    uint64 DiscardedTicks = 0;
    uint64 AcceptedNanoseconds = 0;
};
// Drive a fresh tick counter from a baseline at zero to `span`, asking `getFrameLength` for each frame.
template <typename FrameLength>
TickAccounting DriveFrames(uint64 span, FrameLength getFrameLength)
{
    uint64 completedTicks = 0;
    const TickCallback callback{ .Run = CountTick, .ContextOrNull = &completedTicks };
    TickDriver driver;
    REQUIRE(driver.Advance(callback, MakeTimestamp(0), {}) == Status::Success);
    uint64 now = 0;
    uint64 frame = 0;
    while (now < span)
    {
        const uint64 length = getFrameLength(frame);
        REQUIRE(length > 0);
        now = length < span - now ? now + length : span;
        REQUIRE(driver.Advance(callback, MakeTimestamp(now), {}) == Status::Success);
        REQUIRE(driver.GetTickPhase() < PHASE_UNITS_PER_TICK);
        ++frame;
    }
    REQUIRE(driver.GetClampedTime() == Duration{});
    return
    {
        .Ticks = completedTicks,
        .Phase = driver.GetTickPhase(),
        .DiscardedTicks = driver.GetDiscardedTicks(),
        .AcceptedNanoseconds = driver.GetAcceptedTime().Nanoseconds,
    };
}
// Deterministic irregular frame lengths in [1 ns, 50 ms]: short enough that no whole tick is discarded.
struct IrregularFrames final
{
    uint64 State = 0;
    uint64 operator()(uint64 /*frame*/) noexcept
    {
        State = State * 6364136223846793005ULL + 1442695040888963407ULL;
        return (State >> 33U) % (50 * NANOSECONDS_PER_MILLISECOND) + 1;
    }
};
// Accepted phase equals run ticks plus discarded ticks plus the carried remainder, when no reset dropped phase.
void RequirePhaseConservation(const TickAccounting& accounting, uint64 ticksPerSecond = DEFAULT_TICKS_PER_SECOND)
{
    REQUIRE(accounting.AcceptedNanoseconds * ticksPerSecond ==
            (accounting.Ticks + accounting.DiscardedTicks) * PHASE_UNITS_PER_TICK + accounting.Phase);
}
} // namespace

TEST_CASE("Input bridge retains edges and requires neutral input after cancellation", "[world][frame]")
{
    InputBridge input;
    input.Sample({ .IsHeld = true, .IsPressed = true });
    input.Sample({ .IsReleased = true });
    const TickInput tap = input.Consume();
    REQUIRE(tap.IsPressed);
    REQUIRE(tap.IsReleased);
    REQUIRE_FALSE(tap.IsHeld);
    REQUIRE_FALSE(input.Consume().IsPressed);
    input.Sample({ .Axis = {1, 0}, .IsHeld = true });
    input.Cancel();
    input.Sample({ .Axis = {1, 0}, .IsHeld = true, .IsPressed = true });
    REQUIRE(input.Consume().IsCancelled);
    REQUIRE_FALSE(input.Consume().IsPressed);
    input.Sample({});
    input.Sample({ .IsPressed = true });
    REQUIRE(input.Consume().IsPressed);
}

TEST_CASE("Frame integration: startup is a zero baseline and accepted time is exact", "[world][frame]")
{
    uint64 completedTicks = 0;
    const TickCallback callback{ .Run = CountTick, .ContextOrNull = &completedTicks };
    TickDriver driver;
    REQUIRE(driver.Advance(callback, MakeTimestamp(0), {}) == Status::Success);
    REQUIRE(driver.GetFrameSample().IsBaseline);
    REQUIRE(driver.GetFrameSample().Elapsed == Duration{});
    REQUIRE(completedTicks == 0);
    // Uneven integer partitions of one second at a large epoch accumulate without loss.
    uint64 previous = 0;
    for (uint64 frame = 1; frame <= 60; ++frame)
    {
        const uint64 next = frame * NANOSECONDS_PER_SECOND / 60;
        REQUIRE(driver.Advance(callback, MakeTimestamp(next), {}) == Status::Success);
        REQUIRE(driver.GetFrameSample().Elapsed == Duration{next - previous});
        previous = next;
    }
    REQUIRE(driver.GetAcceptedTime() == Duration{NANOSECONDS_PER_SECOND});
    REQUIRE(driver.GetClampedTime() == Duration{});
    REQUIRE(driver.GetExcludedTime() == Duration{});
    REQUIRE(driver.GetDiscardedTicks() == 0);
    REQUIRE(completedTicks == 60);
    REQUIRE(driver.GetTickPhase() == 0);
    // Equal readings are valid zero-length frames.
    const uint64 tick = completedTicks;
    REQUIRE(driver.Advance(callback, MakeTimestamp(previous), {}) == Status::Success);
    REQUIRE(driver.GetFrameSample().Status == TimeStatus::Ok);
    REQUIRE(driver.GetFrameSample().Elapsed == Duration{});
    REQUIRE(completedTicks == tick);
}

TEST_CASE("Frame integration: a stall is clamped once and its loss stays visible", "[world][frame]")
{
    uint64 completedTicks = 0;
    const TickCallback callback{ .Run = CountTick, .ContextOrNull = &completedTicks };
    TickDriver driver;
    REQUIRE(driver.Advance(callback, MakeTimestamp(0), {}) == Status::Success);
    REQUIRE(driver.Advance(callback, MakeTimestamp(2 * NANOSECONDS_PER_SECOND), {}) == Status::Success);
    const FrameSample& stall = driver.GetFrameSample();
    REQUIRE(stall.Elapsed == MAXIMUM_FRAME_DELTA);
    REQUIRE(stall.Discarded == Duration{2 * NANOSECONDS_PER_SECOND - MAXIMUM_FRAME_DELTA.Nanoseconds});
    // The FrameClock is the only clamp: all 250 ms became debt; the catch-up budget ran four ticks.
    REQUIRE(driver.GetAcceptedTime() == MAXIMUM_FRAME_DELTA);
    REQUIRE(driver.GetClampedTime() == stall.Discarded);
    REQUIRE(completedTicks == 4);
    // The clamp and the catch-up trim are reported separately: 15 ticks of debt, four run, 11 discarded.
    REQUIRE(driver.GetDiscardedTicks() == 11);
    REQUIRE(driver.GetTickPhase() == 0);
    // The stall advanced the baseline: the next frame measures from the stalled sample.
    REQUIRE(driver.Advance(callback,
                           MakeTimestamp(2 * NANOSECONDS_PER_SECOND + 10 * NANOSECONDS_PER_MILLISECOND),
                           {}) == Status::Success);
    REQUIRE(driver.GetFrameSample().Elapsed == Duration{10 * NANOSECONDS_PER_MILLISECOND});
    REQUIRE(driver.GetFrameSample().Discarded == Duration{});
    REQUIRE(GetAccountedTime(driver) == 2 * NANOSECONDS_PER_SECOND + 10 * NANOSECONDS_PER_MILLISECOND);
}

TEST_CASE("Frame integration: pause and resume never catch up paused time", "[world][frame]")
{
    uint64 completedTicks = 0;
    const TickCallback callback{ .Run = CountTick, .ContextOrNull = &completedTicks };
    TickDriver driver;
    REQUIRE(driver.Advance(callback, MakeTimestamp(0), {}) == Status::Success);
    REQUIRE(driver.Advance(callback, MakeTimestamp(50 * NANOSECONDS_PER_MILLISECOND), {}) == Status::Success);
    const uint64 tick = completedTicks;
    REQUIRE(tick == 3);
    driver.SetMode(TickMode::Paused);
    for (uint64 frame = 1; frame <= 3; ++frame)
    {
        REQUIRE(driver.Advance(callback,
                               MakeTimestamp(50 * NANOSECONDS_PER_MILLISECOND + frame * NANOSECONDS_PER_SECOND),
                               {}) == Status::Success);
        REQUIRE(driver.GetFrameSample().Elapsed == Duration{});
        REQUIRE(completedTicks == tick);
        REQUIRE(driver.GetAlpha() == 1);
    }
    // Resuming drops the baseline; the first Playing frame contributes nothing.
    driver.SetMode(TickMode::Playing);
    REQUIRE(driver.Advance(callback, MakeTimestamp(4 * NANOSECONDS_PER_SECOND), {}) == Status::Success);
    REQUIRE(driver.GetFrameSample().IsBaseline);
    REQUIRE(completedTicks == tick);
    REQUIRE(driver.Advance(callback,
                           MakeTimestamp(4 * NANOSECONDS_PER_SECOND + 20 * NANOSECONDS_PER_MILLISECOND),
                           {}) == Status::Success);
    REQUIRE(driver.GetFrameSample().Elapsed == Duration{20 * NANOSECONDS_PER_MILLISECOND});
    REQUIRE(completedTicks == tick + 1);
    REQUIRE(driver.GetAcceptedTime() == Duration{70 * NANOSECONDS_PER_MILLISECOND});
    REQUIRE(driver.GetClampedTime() == Duration{});
    REQUIRE(driver.GetExcludedTime() == Duration{4 * NANOSECONDS_PER_SECOND - 50 * NANOSECONDS_PER_MILLISECOND});
    REQUIRE(GetAccountedTime(driver) == 4 * NANOSECONDS_PER_SECOND + 20 * NANOSECONDS_PER_MILLISECOND);
    // A faulted or paused session discards time identically; Step advances exactly one tick.
    driver.SetMode(TickMode::Paused);
    REQUIRE(driver.Step(callback) == Status::Success);
    REQUIRE(completedTicks == tick + 2);
}

TEST_CASE("Frame integration: visibility suspension and interruption exclude hidden time", "[world][frame]")
{
    uint64 completedTicks = 0;
    const TickCallback callback{ .Run = CountTick, .ContextOrNull = &completedTicks };
    TickDriver driver;
    REQUIRE(driver.Advance(callback, MakeTimestamp(0), {}) == Status::Success);
    REQUIRE(driver.Advance(callback, MakeTimestamp(10 * NANOSECONDS_PER_MILLISECOND), {}) == Status::Success);
    // Hidden callbacks reset the baseline and pending edges.
    REQUIRE(driver.Advance(callback, MakeTimestamp(20 * NANOSECONDS_PER_MILLISECOND), { .IsPressed = true }, false) ==
            Status::Success);
    REQUIRE(driver.Advance(callback, MakeTimestamp(30 * NANOSECONDS_PER_SECOND), {}, false) == Status::Success);
    const uint64 tick = completedTicks;
    REQUIRE(driver.Advance(callback, MakeTimestamp(31 * NANOSECONDS_PER_SECOND), {}) == Status::Success);
    REQUIRE(driver.GetFrameSample().IsBaseline);
    REQUIRE(completedTicks == tick);
    // A browser stops callbacks while hidden; the queued input reset interrupts the next interval.
    driver.Interrupt();
    REQUIRE(driver.Advance(callback, MakeTimestamp(90 * NANOSECONDS_PER_SECOND), {}) == Status::Success);
    REQUIRE(driver.GetFrameSample().IsBaseline);
    REQUIRE(driver.GetFrameSample().Discarded == Duration{});
    REQUIRE(completedTicks == tick);
    REQUIRE(driver.GetMode() == TickMode::Playing);
    REQUIRE(driver.GetAcceptedTime() == Duration{10 * NANOSECONDS_PER_MILLISECOND});
    REQUIRE(driver.GetClampedTime() == Duration{});
    REQUIRE(GetAccountedTime(driver) == 90 * NANOSECONDS_PER_SECOND);
}

TEST_CASE("Frame integration: clock regression adds no time and cannot rebase below the high-water mark",
          "[world][frame]")
{
    uint64 completedTicks = 0;
    const TickCallback callback{ .Run = CountTick, .ContextOrNull = &completedTicks };
    TickDriver driver;
    REQUIRE(driver.Advance(callback, MakeTimestamp(0), {}) == Status::Success);
    REQUIRE(driver.Advance(callback, MakeTimestamp(50 * NANOSECONDS_PER_MILLISECOND), {}) == Status::Success);
    const uint64 tick = completedTicks;
    REQUIRE(driver.Advance(callback, MakeTimestamp(20 * NANOSECONDS_PER_MILLISECOND), {}) == Status::Success);
    REQUIRE(driver.GetFrameSample().Status == TimeStatus::ClockRegression);
    REQUIRE(driver.GetFrameSample().Elapsed == Duration{});
    REQUIRE(driver.GetClockRegressions() == 1);
    REQUIRE(completedTicks == tick);
    // Recovery measures from the high-water mark, never re-counting the regressed span.
    REQUIRE(driver.Advance(callback, MakeTimestamp(60 * NANOSECONDS_PER_MILLISECOND), {}) == Status::Success);
    REQUIRE(driver.GetFrameSample().Status == TimeStatus::Ok);
    REQUIRE(driver.GetFrameSample().Elapsed == Duration{10 * NANOSECONDS_PER_MILLISECOND});
    // After a lifecycle reset, a regressed sample must not become the new baseline.
    driver.Interrupt();
    REQUIRE(driver.Advance(callback, MakeTimestamp(40 * NANOSECONDS_PER_MILLISECOND), {}) == Status::Success);
    REQUIRE(driver.GetFrameSample().Status == TimeStatus::ClockRegression);
    REQUIRE_FALSE(driver.GetFrameSample().IsBaseline);
    REQUIRE(driver.GetClockRegressions() == 2);
    REQUIRE(driver.Advance(callback, MakeTimestamp(80 * NANOSECONDS_PER_MILLISECOND), {}) == Status::Success);
    REQUIRE(driver.GetFrameSample().IsBaseline);
    REQUIRE(driver.Advance(callback, MakeTimestamp(90 * NANOSECONDS_PER_MILLISECOND), {}) == Status::Success);
    REQUIRE(driver.GetFrameSample().Elapsed == Duration{10 * NANOSECONDS_PER_MILLISECOND});
    REQUIRE(driver.GetAcceptedTime() == Duration{70 * NANOSECONDS_PER_MILLISECOND});
    REQUIRE(GetAccountedTime(driver) == 90 * NANOSECONDS_PER_MILLISECOND);
}

TEST_CASE("Integer driver: tick and remainder accounting is independent of frame partitioning", "[world][frame]")
{
    // 1.234567891 s at 60 Hz is 74.07407346 ticks: 74 ticks and 74,073,460 phase units remain.
    constexpr uint64 SPAN = 1'234'567'891;
    constexpr uint64 EXPECTED_TICKS = SPAN * DEFAULT_TICKS_PER_SECOND / PHASE_UNITS_PER_TICK;
    constexpr uint64 EXPECTED_PHASE = SPAN * DEFAULT_TICKS_PER_SECOND % PHASE_UNITS_PER_TICK;
    STATIC_REQUIRE(EXPECTED_TICKS == 74);
    STATIC_REQUIRE(EXPECTED_PHASE == 74'073'460);
    const StaticArray<TickAccounting, PARTITION_COUNT> partitions{{
        DriveFrames(SPAN, [](uint64 /*frame*/) { return NANOSECONDS_PER_MILLISECOND; }),
        DriveFrames(SPAN, [](uint64 /*frame*/) { return uint64{16'666'667}; }),
        DriveFrames(SPAN, [](uint64 /*frame*/) { return uint64{6'944'444}; }),
        DriveFrames(SPAN, [](uint64 /*frame*/) { return 50 * NANOSECONDS_PER_MILLISECOND; }),
        DriveFrames(SPAN, [](uint64 frame) { return frame % 2 == 0 ? uint64{1} : 49 * NANOSECONDS_PER_MILLISECOND; }),
        DriveFrames(SPAN, IrregularFrames{ .State = 1 }),
        DriveFrames(SPAN, IrregularFrames{ .State = 0x5eedULL }),
    }};
    for (const TickAccounting& accounting : partitions)
    {
        REQUIRE(accounting.AcceptedNanoseconds == SPAN);
        REQUIRE(accounting.Ticks == EXPECTED_TICKS);
        REQUIRE(accounting.Phase == EXPECTED_PHASE);
        REQUIRE(accounting.DiscardedTicks == 0);
        RequirePhaseConservation(accounting);
    }
}

TEST_CASE("Integer driver: one second at 60 Hz is exactly 60 ticks", "[world][frame]")
{
    const StaticArray<TickAccounting, PARTITION_COUNT> partitions{{
        DriveFrames(NANOSECONDS_PER_SECOND, [](uint64 /*frame*/) { return NANOSECONDS_PER_MILLISECOND; }),
        DriveFrames(NANOSECONDS_PER_SECOND, [](uint64 /*frame*/) { return uint64{16'666'666}; }),
        DriveFrames(NANOSECONDS_PER_SECOND, [](uint64 /*frame*/) { return uint64{16'666'667}; }),
        DriveFrames(NANOSECONDS_PER_SECOND, [](uint64 /*frame*/) { return uint64{6'944'445}; }),
        DriveFrames(NANOSECONDS_PER_SECOND, [](uint64 /*frame*/) { return uint64{33'333'333}; }),
        DriveFrames(NANOSECONDS_PER_SECOND, [](uint64 /*frame*/) { return 50 * NANOSECONDS_PER_MILLISECOND; }),
        DriveFrames(NANOSECONDS_PER_SECOND, IrregularFrames{ .State = 60 }),
    }};
    for (const TickAccounting& accounting : partitions)
    {
        REQUIRE(accounting.Ticks == DEFAULT_TICKS_PER_SECOND);
        REQUIRE(accounting.Phase == 0);
        REQUIRE(accounting.DiscardedTicks == 0);
    }
    // 25 ms is exactly 1.5 ticks: one runs and the remaining half tick is half of the interpolation interval.
    uint64 completedTicks = 0;
    const TickCallback callback{ .Run = CountTick, .ContextOrNull = &completedTicks };
    TickDriver driver;
    REQUIRE(driver.Advance(callback, MakeTimestamp(0), {}) == Status::Success);
    REQUIRE(driver.GetAlpha() == 0);
    REQUIRE(driver.Advance(callback, MakeTimestamp(25 * NANOSECONDS_PER_MILLISECOND), {}) == Status::Success);
    REQUIRE(completedTicks == 1);
    REQUIRE(driver.GetTickPhase() == PHASE_UNITS_PER_TICK / 2);
    REQUIRE(driver.GetAlpha() == 0.5F);
}

TEST_CASE("Integer driver: frame clamp and catch-up loss are explicit and separate", "[world][frame]")
{
    uint64 completedTicks = 0;
    const TickCallback callback{ .Run = CountTick, .ContextOrNull = &completedTicks };
    TickDriver driver;
    REQUIRE(driver.Advance(callback, MakeTimestamp(0), {}) == Status::Success);
    // 2 s stall: 1.75 s clamped by the FrameClock; 250 ms is 15 ticks, four run and 11 are discarded.
    REQUIRE(driver.Advance(callback, MakeTimestamp(2 * NANOSECONDS_PER_SECOND), {}) == Status::Success);
    REQUIRE(driver.GetClampedTime() == Duration{2 * NANOSECONDS_PER_SECOND - MAXIMUM_FRAME_DELTA.Nanoseconds});
    REQUIRE(completedTicks == MAXIMUM_CATCH_UP_TICKS);
    REQUIRE(driver.GetDiscardedTicks() == 11);
    // 70 ms is 4.2 ticks: within budget, so nothing is discarded and 0.2 tick carries.
    uint64 now = 2 * NANOSECONDS_PER_SECOND + 70 * NANOSECONDS_PER_MILLISECOND;
    REQUIRE(driver.Advance(callback, MakeTimestamp(now), {}) == Status::Success);
    REQUIRE(completedTicks == 8);
    REQUIRE(driver.GetDiscardedTicks() == 11);
    REQUIRE(driver.GetTickPhase() == PHASE_UNITS_PER_TICK / 5);
    // 100 ms plus the carried 0.2 tick is 6.2 ticks: four run, two whole ticks are discarded, 0.2 carries.
    now += 100 * NANOSECONDS_PER_MILLISECOND;
    REQUIRE(driver.Advance(callback, MakeTimestamp(now), {}) == Status::Success);
    REQUIRE(completedTicks == 12);
    REQUIRE(driver.GetDiscardedTicks() == 13);
    REQUIRE(driver.GetTickPhase() == PHASE_UNITS_PER_TICK / 5);
    REQUIRE(driver.GetClampedTime() == Duration{2 * NANOSECONDS_PER_SECOND - MAXIMUM_FRAME_DELTA.Nanoseconds});
    RequirePhaseConservation(
    {
        .Ticks = completedTicks,
        .Phase = driver.GetTickPhase(),
        .DiscardedTicks = driver.GetDiscardedTicks(),
        .AcceptedNanoseconds = driver.GetAcceptedTime().Nanoseconds,
    });
    REQUIRE(GetAccountedTime(driver) == now);
    // A smaller catch-up budget discards more whole ticks of the same debt.
    TickDriver single;
    REQUIRE(single.Configure({ .MaximumCatchUpTicks = 1 }) == Status::Success);
    uint64 otherCompletedTicks = 0;
    const TickCallback otherCallback{ .Run = CountTick, .ContextOrNull = &otherCompletedTicks };
    REQUIRE(single.Advance(otherCallback, MakeTimestamp(0), {}) == Status::Success);
    REQUIRE(single.Advance(otherCallback, MakeTimestamp(100 * NANOSECONDS_PER_MILLISECOND), {}) == Status::Success);
    REQUIRE(otherCompletedTicks == 1);
    REQUIRE(single.GetDiscardedTicks() == 5);
    // The largest carried remainder still interpolates strictly below one.
    TickDriver slow;
    REQUIRE(slow.Configure({ .TicksPerSecond = 1, .MaximumFrameDelta = Duration{NANOSECONDS_PER_SECOND} }) ==
            Status::Success);
    uint64 thirdCompletedTicks = 0;
    const TickCallback thirdCallback{ .Run = CountTick, .ContextOrNull = &thirdCompletedTicks };
    REQUIRE(slow.Advance(thirdCallback, MakeTimestamp(0), {}) == Status::Success);
    REQUIRE(slow.Advance(thirdCallback, MakeTimestamp(PHASE_UNITS_PER_TICK - 1), {}) == Status::Success);
    REQUIRE(thirdCompletedTicks == 0);
    REQUIRE(slow.GetTickPhase() == PHASE_UNITS_PER_TICK - 1);
    REQUIRE(slow.GetAlpha() < 1);
    REQUIRE(slow.GetAlpha() > 0.99F);
}

TEST_CASE("Integer driver: configuration rejects zero rates, zero budgets and phase overflow", "[world][frame]")
{
    TickDriver driver;
    REQUIRE(driver.GetPolicy().TicksPerSecond == DEFAULT_TICKS_PER_SECOND);
    REQUIRE(driver.GetPolicy().MaximumFrameDelta == MAXIMUM_FRAME_DELTA);
    REQUIRE(driver.GetPolicy().MaximumCatchUpTicks == MAXIMUM_CATCH_UP_TICKS);
    REQUIRE(driver.Configure({}) == Status::Success);
    REQUIRE(driver.Configure({ .TicksPerSecond = 0 }) == Status::InvalidConfiguration);
    REQUIRE(driver.Configure({ .MaximumCatchUpTicks = 0 }) == Status::InvalidConfiguration);
    // MaximumFrameDelta * TicksPerSecond overflows.
    constexpr uint64 MAXIMUM = ~uint64{0};
    REQUIRE(driver.Configure({ .TicksPerSecond = MAXIMUM / MAXIMUM_FRAME_DELTA.Nanoseconds + 1 }) ==
            Status::InvalidConfiguration);
    // The product fits, but adding the largest carried remainder does not.
    constexpr uint64 LARGEST_RATE = MAXIMUM - (PHASE_UNITS_PER_TICK - 1);
    const Duration nanosecond{1};
    REQUIRE(driver.Configure({ .TicksPerSecond = LARGEST_RATE + 1, .MaximumFrameDelta = nanosecond }) ==
            Status::InvalidConfiguration);
    // Every failure preserved the defaults.
    REQUIRE(driver.GetPolicy().TicksPerSecond == DEFAULT_TICKS_PER_SECOND);
    REQUIRE(driver.GetPolicy().MaximumFrameDelta == MAXIMUM_FRAME_DELTA);
    REQUIRE(driver.GetPolicy().MaximumCatchUpTicks == MAXIMUM_CATCH_UP_TICKS);
    // The exact bound is accepted and sufficient: repeated clamped frames never overflow the phase.
    REQUIRE(driver.Configure({ .TicksPerSecond = LARGEST_RATE, .MaximumFrameDelta = nanosecond }) == Status::Success);
    uint64 completedTicks = 0;
    const TickCallback callback{ .Run = CountTick, .ContextOrNull = &completedTicks };
    REQUIRE(driver.Advance(callback, MakeTimestamp(0), {}) == Status::Success);
    REQUIRE(driver.Advance(callback, MakeTimestamp(1), {}) == Status::Success);
    REQUIRE(completedTicks == MAXIMUM_CATCH_UP_TICKS);
    REQUIRE(driver.GetDiscardedTicks() == LARGEST_RATE / PHASE_UNITS_PER_TICK - MAXIMUM_CATCH_UP_TICKS);
    REQUIRE(driver.GetTickPhase() == LARGEST_RATE % PHASE_UNITS_PER_TICK);
    REQUIRE(driver.Advance(callback, MakeTimestamp(2 * NANOSECONDS_PER_MILLISECOND), {}) == Status::Success);
    REQUIRE(driver.GetClampedTime() == Duration{2 * NANOSECONDS_PER_MILLISECOND - 2});
    REQUIRE(completedTicks == uint64{2} * MAXIMUM_CATCH_UP_TICKS);
    REQUIRE(driver.GetMode() == TickMode::Playing);
    // Configure drops the carried phase and the frame baseline.
    REQUIRE(driver.Configure({}) == Status::Success);
    REQUIRE(driver.GetTickPhase() == 0);
    REQUIRE(driver.Advance(callback, MakeTimestamp(3 * NANOSECONDS_PER_MILLISECOND), {}) == Status::Success);
    REQUIRE(driver.GetFrameSample().IsBaseline);
}
