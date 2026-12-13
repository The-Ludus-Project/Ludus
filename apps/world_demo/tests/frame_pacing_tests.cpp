#include "internal/frame_pacing.h"
#include "internal/world.h"
#include "loop_pacing_trace.h"

#include <ludus/platform/frame_pacing.h>

#include <catch2/catch_test_macros.hpp>
// Synthetic time only: the injected wait advances a counter instead of sleeping.
using namespace ludus::world_demo;
using ludus::foundation::time::Duration;
using ludus::foundation::time::NANOSECONDS_PER_SECOND;
using ludus::foundation::time::Timestamp;
using ludus::platform::LoopPacing;
using ludus::platform::LoopPacingMode;
using ludus::platform::LoopPacingRates;
using ludus::platform::MAXIMUM_LOOP_FRAMES_PER_SECOND;
using ludus::platform::PaceOutcome;
using ludus::platform::PaceResult;
using ludus::platform::PacingClock;
using ludus::platform::PacingWaitStatus;
namespace
{
constexpr uint64 EPOCH = uint64{1} << 62U;
constexpr uint64 MILLISECOND = NANOSECONDS_PER_SECOND / 1000;
constexpr uint64 IDLE_INTERVAL = 16'666'667;
constexpr uint32 CAP_30_HZ = 30;
constexpr uint64 MAXIMUM_LATE_INTERVALS = 4;
constexpr uint64 CAP_30_INTERVAL = 33'333'333;
constexpr uint64 HIDDEN_INTERVAL = 100'000'000;
/// CPU time spent inside one synthetic frame.
constexpr uint64 FRAME_WORK = 4 * MILLISECOND;
struct SyntheticClock final
{
    uint64 Now = EPOCH;
    uint32 ReadCount = 0;
    uint32 WaitCount = 0;
    uint64 RequestedDeadline = 0;
    uint64 OversleepNanoseconds = 0;
};
Timestamp ReadSyntheticNow(void* contextOrNull) noexcept
{
    SyntheticClock* clock = static_cast<SyntheticClock*>(contextOrNull);
    ++clock->ReadCount;
    return {clock->Now};
}
PacingWaitStatus WaitSynthetic(void* contextOrNull, Duration interval) noexcept
{
    SyntheticClock* clock = static_cast<SyntheticClock*>(contextOrNull);
    ++clock->WaitCount;
    clock->RequestedDeadline = clock->Now + interval.Nanoseconds;
    clock->Now = clock->RequestedDeadline + clock->OversleepNanoseconds;
    return PacingWaitStatus::Completed;
}
PacingClock MakeClock(SyntheticClock& inoutClock) noexcept
{
    return
    {
        .ReadNowOrNull = ReadSyntheticNow,
        .WaitForOrNull = WaitSynthetic,
        .ContextOrNull = &inoutClock,
    };
}
void Load(Session& inoutSession)
{
    REQUIRE(inoutSession.RequestLoad(ExampleLevel()).Error == LevelError::None);
    while (inoutSession.GetLoadStage() != LoadStage::Ready)
    {
        REQUIRE(inoutSession.PollLoad() == Status::Success);
    }
    REQUIRE(inoutSession.Activate());
}
} // namespace
TEST_CASE("LoopPacing preserves the visibility and late wake schedule", "[world-demo][pacing]")
{
    LoopPacing pacing{LoopPacingMode::Presentation};
    SyntheticClock synthetic{ .OversleepNanoseconds = 0 };
    const PacingClock clock = MakeClock(synthetic);
    ludus::tests::CheckLoopPacingTrace(pacing, synthetic, [&] { return pacing.Pace(clock, false); });
}

TEST_CASE("Loop pacing validates its cap and keeps idle pacing by default", "[world-demo][pacing]")
{
    LoopPacing pacing{LoopPacingMode::Presentation};
    REQUIRE(pacing.Configure({ .Limit = 0 }));
    CHECK(pacing.HasLimit() == false);
    CHECK(pacing.GetPacer().GetPolicy().Interval.Nanoseconds == IDLE_INTERVAL);
    CHECK(pacing.GetPacer().GetPolicy().MaximumLateness.Nanoseconds == IDLE_INTERVAL * MAXIMUM_LATE_INTERVALS);
    REQUIRE(pacing.Configure({ .Limit = CAP_30_HZ }));
    CHECK(pacing.HasLimit() == true);
    CHECK(pacing.GetPacer().GetPolicy().Interval.Nanoseconds == CAP_30_INTERVAL);
    CHECK(pacing.Configure({ .Limit = MAXIMUM_LOOP_FRAMES_PER_SECOND + 1 }) == false);
    CHECK(pacing.HasLimit() == true);
    CHECK(pacing.GetPacer().GetPolicy().Interval.Nanoseconds == CAP_30_INTERVAL);
    REQUIRE(pacing.Configure({ .Limit = MAXIMUM_LOOP_FRAMES_PER_SECOND }));
    CHECK(pacing.GetPacer().GetPolicy().Interval.Nanoseconds == 1'000'000);
    CHECK(pacing.IsVisible() == true);
    CHECK(LoopPacingRates::DEFAULT_HIDDEN < LoopPacingRates::DEFAULT_VISIBLE);
    CHECK(NANOSECONDS_PER_SECOND / LoopPacingRates::DEFAULT_HIDDEN == HIDDEN_INTERVAL);
}
TEST_CASE("Without a cap only frames that present nothing wait", "[world-demo][pacing]")
{
    LoopPacing pacing{LoopPacingMode::Presentation};
    REQUIRE(pacing.Configure({ .Limit = 0 }));
    SyntheticClock synthetic;
    const PacingClock clock = MakeClock(synthetic);
    // Presented frames are paced by the FIFO swapchain: no clock read, no wait.
    for (uint32 frame = 0; frame < 3; ++frame)
    {
        CHECK(pacing.Pace(clock, true).Outcome == PaceOutcome::Disabled);
    }
    CHECK(synthetic.ReadCount == 0);
    // Loading or minimized frames anchor an idle schedule, then wait for it.
    CHECK(pacing.Pace(clock, false).Outcome == PaceOutcome::Baseline);
    const uint64 anchor = synthetic.Now;
    for (uint64 frame = 1; frame <= 5; ++frame)
    {
        synthetic.Now += FRAME_WORK;
        const PaceResult result = pacing.Pace(clock, false);
        CHECK(result.Outcome == PaceOutcome::Waited);
        CHECK(result.Wake.Nanoseconds == anchor + frame * IDLE_INTERVAL);
    }
    // Presenting again drops the idle schedule; the next idle frame re-anchors instead of
    // honoring a target from before presentation resumed.
    CHECK(pacing.Pace(clock, true).Outcome == PaceOutcome::Disabled);
    CHECK(pacing.GetPacer().IsScheduled() == false);
    synthetic.Now += NANOSECONDS_PER_SECOND;
    CHECK(pacing.Pace(clock, false).Outcome == PaceOutcome::Baseline);
}
TEST_CASE("A cap paces presented frames and feeds exact frame time to the driver", "[world-demo][pacing]")
{
    LoopPacing pacing{LoopPacingMode::Presentation};
    REQUIRE(pacing.Configure({ .Limit = CAP_30_HZ }));
    SyntheticClock synthetic;
    const PacingClock clock = MakeClock(synthetic);
    Session session;
    Load(session);
    REQUIRE(pacing.Pace(clock, true).Outcome == PaceOutcome::Baseline);
    const uint64 anchor = synthetic.Now;
    // The frame reads its own timestamp after pacing; the first Advance is the driver baseline.
    REQUIRE(session.Driver.Advance(MakeWorldTickCallback(session.World()), {synthetic.Now}, {}) == Status::Success);
    for (uint64 frame = 1; frame <= 30; ++frame)
    {
        synthetic.Now += FRAME_WORK;
        const PaceResult result = pacing.Pace(clock, true);
        REQUIRE(result.Outcome == PaceOutcome::Waited);
        REQUIRE(result.Wake.Nanoseconds == anchor + frame * CAP_30_INTERVAL);
        REQUIRE(session.Driver.Advance(MakeWorldTickCallback(session.World()), {synthetic.Now}, {}) == Status::Success);
    }
    // 30 paced frames of 33,333,333 ns accept 999,999,990 ns: 59 ticks plus a remainder just short of
    // the sixtieth. Pacing rounds the cap; the simulation's rational phase keeps the result exact.
    CHECK(session.Driver.GetAcceptedTime() == Duration{30 * CAP_30_INTERVAL});
    CHECK(session.World().GetTick() == 59);
    CHECK(session.Driver.GetDiscardedTicks() == 0);
}
TEST_CASE("Simulation pause and resume do not interrupt presentation pacing", "[world-demo][pacing][lifecycle]")
{
    LoopPacing pacing{LoopPacingMode::Presentation};
    REQUIRE(pacing.Configure({ .Limit = CAP_30_HZ }));
    SyntheticClock synthetic;
    const PacingClock clock = MakeClock(synthetic);
    Session session;
    Load(session);
    REQUIRE(pacing.Pace(clock, true).Outcome == PaceOutcome::Baseline);
    const uint64 anchor = synthetic.Now;
    REQUIRE(session.Driver.Advance(MakeWorldTickCallback(session.World()), {synthetic.Now}, {}) == Status::Success);
    uint64 frame = 0;
    const auto runFrames = [&](uint64 count) {
        for (uint64 index = 0; index < count; ++index)
        {
            ++frame;
            synthetic.Now += FRAME_WORK;
            const PaceResult result = pacing.Pace(clock, true);
            REQUIRE(result.Outcome == PaceOutcome::Waited);
            REQUIRE(result.Wake.Nanoseconds == anchor + frame * CAP_30_INTERVAL);
            REQUIRE(session.Driver.Advance(MakeWorldTickCallback(session.World()), {synthetic.Now}, {}) ==
                    Status::Success);
        }
    };
    runFrames(3);
    const uint64 tick = session.World().GetTick();
    session.Driver.SetMode(TickMode::Paused);
    runFrames(30);
    CHECK(session.World().GetTick() == tick);
    // Resuming drops the driver's baseline, not the presentation schedule.
    session.Driver.SetMode(TickMode::Playing);
    runFrames(3);
    CHECK(session.World().GetTick() > tick);
}
TEST_CASE("Session replacement and suspension restart pacing from a baseline", "[world-demo][pacing][lifecycle]")
{
    LoopPacing pacing{LoopPacingMode::Presentation};
    REQUIRE(pacing.Configure({ .Limit = 0 }));
    SyntheticClock synthetic;
    const PacingClock clock = MakeClock(synthetic);
    Session session;
    Load(session);
    REQUIRE(session.RequestLoad(ExampleLevel()).Error == LevelError::None);
    // Loading frames that present nothing wait at the idle rate instead of polling.
    CHECK(pacing.Pace(clock, false).Outcome == PaceOutcome::Baseline);
    uint32 idleFrames = 0;
    while (session.GetLoadStage() != LoadStage::Ready)
    {
        REQUIRE(session.PollLoad() == Status::Success);
        synthetic.Now += FRAME_WORK;
        CHECK(pacing.Pace(clock, false).Outcome == PaceOutcome::Waited);
        ++idleFrames;
    }
    CHECK(synthetic.WaitCount == idleFrames);
    // A slow activation frame would otherwise be judged against the loading schedule.
    synthetic.Now += 300 * MILLISECOND;
    REQUIRE(session.Activate());
    pacing.Reset();
    CHECK(pacing.Pace(clock, false).Outcome == PaceOutcome::Baseline);

    // Without the reset, the same stall exceeds four intervals and re-anchors without a burst.
    synthetic.Now += 300 * MILLISECOND;
    const PaceResult stalled = pacing.Pace(clock, false);
    CHECK(stalled.Outcome == PaceOutcome::Rescheduled);
    CHECK(stalled.WaitCount == 0);
    synthetic.Now += FRAME_WORK;
    CHECK(pacing.Pace(clock, false).Outcome == PaceOutcome::Waited);
}
TEST_CASE("A hidden window waits at the hidden rate, even for presented frames", "[world-demo][pacing][visibility]")
{
    LoopPacing pacing{LoopPacingMode::Presentation};
    REQUIRE(pacing.Configure({ .Limit = 0 }));
    SyntheticClock synthetic;
    const PacingClock clock = MakeClock(synthetic);
    const auto countWaitsPerSecond = [&](bool hasPresented) {
        const uint32 waits = synthetic.WaitCount;
        const uint64 end = synthetic.Now + NANOSECONDS_PER_SECOND;
        while (synthetic.Now < end)
        {
            synthetic.Now += FRAME_WORK;
            const PaceResult result = pacing.Pace(clock, hasPresented);
            REQUIRE((result.Outcome == PaceOutcome::Waited || result.Outcome == PaceOutcome::Baseline));
        }
        return synthetic.WaitCount - waits;
    };
    // A visible window that presents nothing (loading) waits at the idle rate.
    const uint32 visibleIdleWaits = countWaitsPerSecond(false);
    CHECK(visibleIdleWaits >= LoopPacingRates::DEFAULT_VISIBLE - 1);
    CHECK(visibleIdleWaits <= LoopPacingRates::DEFAULT_VISIBLE);
    // Hiding switches policy and drops the visible schedule.
    pacing.SetVisible(false);
    CHECK(pacing.IsVisible() == false);
    CHECK(pacing.GetPacer().IsScheduled() == false);
    CHECK(pacing.GetPacer().GetPolicy().Interval.Nanoseconds == HIDDEN_INTERVAL);
    CHECK(pacing.GetPacer().GetPolicy().MaximumLateness.Nanoseconds == HIDDEN_INTERVAL * MAXIMUM_LATE_INTERVALS);
    // An occluded window may still present; the hidden schedule paces it instead of the swapchain.
    const PaceResult baseline = pacing.Pace(clock, true);
    CHECK(baseline.Outcome == PaceOutcome::Baseline);
    CHECK(baseline.WaitCount == 0);
    const uint64 anchor = synthetic.Now;
    for (uint64 frame = 1; frame <= 3; ++frame)
    {
        synthetic.Now += FRAME_WORK;
        const PaceResult result = pacing.Pace(clock, true);
        CHECK(result.Outcome == PaceOutcome::Waited);
        CHECK(result.Wake.Nanoseconds == anchor + frame * HIDDEN_INTERVAL);
    }
    // The hidden schedule applies even when a frame presents.
    CHECK(countWaitsPerSecond(true) == LoopPacingRates::DEFAULT_HIDDEN);
    CHECK(countWaitsPerSecond(false) == LoopPacingRates::DEFAULT_HIDDEN);
    // Repeating the current visibility keeps the schedule and its phase.
    const uint64 target = pacing.GetPacer().GetNextTarget().Nanoseconds;
    pacing.SetVisible(false);
    CHECK(pacing.GetPacer().IsScheduled() == true);
    CHECK(pacing.GetPacer().GetNextTarget().Nanoseconds == target);
}
TEST_CASE("Showing the window again restarts pacing without the hidden phase", "[world-demo][pacing][visibility]")
{
    LoopPacing pacing{LoopPacingMode::Presentation};
    REQUIRE(pacing.Configure({ .Limit = 0 }));
    SyntheticClock synthetic;
    const PacingClock clock = MakeClock(synthetic);
    Session session;
    Load(session);
    pacing.SetVisible(false);
    REQUIRE(pacing.Pace(clock, false).Outcome == PaceOutcome::Baseline);
    REQUIRE(session.Driver.Advance(MakeWorldTickCallback(session.World()), {synthetic.Now}, {}) == Status::Success);
    const uint64 tick = session.World().GetTick();
    for (uint32 frame = 0; frame < 5; ++frame)
    {
        synthetic.Now += FRAME_WORK;
        REQUIRE(pacing.Pace(clock, false).Outcome == PaceOutcome::Waited);
        // Hidden frames drop simulation time, like a hidden browser page.
        REQUIRE(session.Driver.Advance(MakeWorldTickCallback(session.World()), {synthetic.Now}, {}, false) ==
                Status::Success);
    }
    CHECK(session.World().GetTick() == tick);
    // The window is shown 30 ms into a hidden interval. Its first frame starts at once
    // instead of waiting out the old 100 ms target, and the visible policy returns.
    synthetic.Now += 30 * MILLISECOND;
    const uint64 hiddenTarget = pacing.GetPacer().GetNextTarget().Nanoseconds;
    REQUIRE(synthetic.Now < hiddenTarget);
    pacing.SetVisible(true);
    CHECK(pacing.GetPacer().IsScheduled() == false);
    CHECK(pacing.GetPacer().GetPolicy().Interval.Nanoseconds == IDLE_INTERVAL);
    const uint64 shown = synthetic.Now;
    const PaceResult first = pacing.Pace(clock, false);
    CHECK(first.Outcome == PaceOutcome::Baseline);
    CHECK(first.Wake.Nanoseconds == shown);
    CHECK(first.WaitCount == 0);
    // Later idle frames follow the visible phase anchored at the reveal.
    synthetic.Now += FRAME_WORK;
    const PaceResult second = pacing.Pace(clock, false);
    CHECK(second.Outcome == PaceOutcome::Waited);
    CHECK(second.Wake.Nanoseconds == shown + IDLE_INTERVAL);
    // Presented frames return to swapchain pacing.
    CHECK(pacing.Pace(clock, true).Outcome == PaceOutcome::Disabled);
    // The hidden gap is not simulated: the first visible frame is the driver's new baseline.
    REQUIRE(session.Driver.Advance(MakeWorldTickCallback(session.World()), {synthetic.Now}, {}) == Status::Success);
    CHECK(session.World().GetTick() == tick);
}
TEST_CASE("The hidden rate never raises a lower cap and survives a cap change", "[world-demo][pacing][visibility]")
{
    LoopPacing pacing{LoopPacingMode::Presentation};
    REQUIRE(pacing.Configure({ .Limit = CAP_30_HZ }));
    pacing.SetVisible(false);
    CHECK(pacing.GetPacer().GetPolicy().Interval.Nanoseconds == HIDDEN_INTERVAL);
    // A cap below the hidden rate keeps its own, longer interval while hidden.
    constexpr uint32 LOWER_CAP = 5;
    REQUIRE(pacing.Configure({ .Limit = LOWER_CAP }));
    CHECK(pacing.IsVisible() == false);
    CHECK(pacing.GetPacer().GetPolicy().Interval.Nanoseconds == NANOSECONDS_PER_SECOND / LOWER_CAP);
    // A cap chosen while hidden applies once the window is shown.
    constexpr uint32 HIGHER_CAP = 120;
    REQUIRE(pacing.Configure({ .Limit = HIGHER_CAP }));
    CHECK(pacing.GetPacer().GetPolicy().Interval.Nanoseconds == HIDDEN_INTERVAL);
    CHECK(pacing.Configure({ .Limit = MAXIMUM_LOOP_FRAMES_PER_SECOND + 1 }) == false);
    CHECK(pacing.GetPacer().GetPolicy().Interval.Nanoseconds == HIDDEN_INTERVAL);
    pacing.SetVisible(true);
    CHECK(pacing.HasLimit() == true);
    CHECK(pacing.GetPacer().GetPolicy().Interval.Nanoseconds == 8'333'333);
    // With a cap, hidden presented frames wait too; shown again, the cap paces them.
    SyntheticClock synthetic;
    const PacingClock clock = MakeClock(synthetic);
    REQUIRE(pacing.Pace(clock, true).Outcome == PaceOutcome::Baseline);
    synthetic.Now += FRAME_WORK;
    CHECK(pacing.Pace(clock, true).Outcome == PaceOutcome::Waited);
}
TEST_CASE("World reports presentation separately and counts incomplete waits as other", "[world-demo][pacing]")
{
    PacingReport report;
    constexpr usize RECORD_COUNT = 4;
    REQUIRE(report.Reserve(RECORD_COUNT));
    PacingRecord record;
    record.Pace.Outcome = PaceOutcome::WaitFailed;
    report.Record(record);
    record.Pace.Outcome = PaceOutcome::WaitLimit;
    report.Record(record);
    record.HasPresented = true;
    record.Pace.Outcome = PaceOutcome::Disabled;
    report.Record(record);
    record.IsFinal = true;
    report.Record(record);
    PacingSummary summary;
    REQUIRE(report.Summarize(summary));
    CHECK(summary.PresentationPaced == 1);
    CHECK(summary.Other == 2);
    CHECK(summary.FrameStart.Count == 1);
}

TEST_CASE("The pacing report summarizes wake lateness and intervals", "[world-demo][pacing]")
{
    PacingReport report;
    CHECK(report.Reserve(0) == false);
    CHECK(report.Reserve(MAXIMUM_PACING_RECORDS + 1) == false);
    REQUIRE(report.Reserve(4));
    struct RecordTimes final
    {
        uint64 Wake = 0;
        uint64 Lateness = 0;
        uint64 PresentReturn = 0;
    };
    const auto makeRecord = [](PaceOutcome outcome, const RecordTimes& times) {
        PacingRecord record;
        record.Pace.Outcome = outcome;
        record.Pace.Wake = {EPOCH + times.Wake};
        record.Pace.Lateness = {times.Lateness};
        record.PresentReturn = {EPOCH + times.PresentReturn};
        record.HasPresented = true;
        return record;
    };
    report.Record(makeRecord(PaceOutcome::Baseline, { .Wake = 0, .Lateness = 0, .PresentReturn = 1 * MILLISECOND }));
    report.Record(makeRecord(PaceOutcome::Waited,
                             { .Wake = 10 * MILLISECOND, .Lateness = 100'000, .PresentReturn = 11 * MILLISECOND }));
    report.Record(makeRecord(PaceOutcome::Waited,
                             { .Wake = 20 * MILLISECOND, .Lateness = 300'000, .PresentReturn = 21 * MILLISECOND }));
    report.Record(
        makeRecord(PaceOutcome::Late,
                   { .Wake = 35 * MILLISECOND, .Lateness = 5 * MILLISECOND, .PresentReturn = 36 * MILLISECOND }));
    report.Record(makeRecord(PaceOutcome::Waited,
                             {
                                 .Wake = 40 * MILLISECOND,
                                 .Lateness = 0,
                                 .PresentReturn = 41 * MILLISECOND,
                             }));
    CHECK(report.GetDroppedRecords() == 1);
    PacingSummary summary;
    REQUIRE(report.Summarize(summary));
    CHECK(summary.Frames == 4);
    CHECK(summary.Waited == 2);
    CHECK(summary.Late == 1);
    CHECK(summary.Other == 1);
    CHECK(summary.WakeLateness.Count == 2);
    CHECK(summary.WakeLateness.Minimum == 100'000);
    CHECK(summary.WakeLateness.Median == 100'000);
    CHECK(summary.WakeLateness.Maximum == 300'000);
    CHECK(summary.WakeLateness.Mean == 200'000);
    CHECK(summary.FrameStart.Count == 3);
    CHECK(summary.FrameStart.Median == 10 * MILLISECOND);
    CHECK(summary.FrameStart.Maximum == 15 * MILLISECOND);
    CHECK(summary.PresentReturn.Count == 3);
    CHECK(summary.PresentReturn.Percentile99 == 15 * MILLISECOND);
}

TEST_CASE("Pacing retains holes and measures only adjacent display observations", "[world-demo][pacing]")
{
    using ludus::graphics::rhi::PresentationState;
    PacingReport report;
    REQUIRE(report.Reserve(9));
    const auto append = [&report](uint64 sequence, uint64 submission, PresentationState state, uint64 display) {
        PacingRecord record;
        record.HasPresented = true;
        record.CpuStart = {EPOCH + submission};
        record.PresentReturn = {EPOCH + submission + 1};
        record.Display =
        {
            .Submission = submission,
            .Sequence = sequence,
            .State = state,
            .PresentedTime = {display},
            .RefreshInterval = {IDLE_INTERVAL},
            .IsVariableRefresh = sequence == 2,
        };
        report.Record(record);
    };
    append(1, 1, PresentationState::Available, IDLE_INTERVAL);
    append(1, 2, PresentationState::Available, 2 * IDLE_INTERVAL);
    append(1, 3, PresentationState::Dropped, 0);
    append(1, 4, PresentationState::Available, 5 * IDLE_INTERVAL);
    append(2, 5, PresentationState::Available, 9 * IDLE_INTERVAL);
    report.Record({}); // Preparation poll without a submission.
    append(2, 6, PresentationState::Available, 11 * IDLE_INTERVAL);
    append(2, 8, PresentationState::Available, 15 * IDLE_INTERVAL);
    append(2, 9, PresentationState::Pending, 0);
    PacingSummary summary;
    REQUIRE(report.Summarize(summary));
    CHECK(summary.Presented.Count == 2);
    CHECK(summary.Presented.Median == IDLE_INTERVAL);
    CHECK(summary.Presented.Percentile99 == 2 * IDLE_INTERVAL);
    CHECK(summary.Refresh.Count == 8);
    CHECK(summary.Refresh.Median == IDLE_INTERVAL);
    CHECK(summary.VariableRefresh == 4);
    CHECK(report.GetRecords()[2].Display.State == PresentationState::Dropped);
    CHECK(report.GetRecords()[2].Display.Submission == 3);
    CHECK(report.GetRecords()[2].CpuStart.Nanoseconds == EPOCH + 3);
    CHECK(summary.PresentReturn.Count == 7);
    CHECK(report.GetRecords()[8].Display.State == PresentationState::Pending);
}

TEST_CASE("Idle polls cannot exhaust the reserved submission trace", "[world-demo][pacing]")
{
    PacingReport report;
    REQUIRE(report.Reserve(2, 3) == false);
    REQUIRE(report.Reserve(3, 2));
    PacingRecord frame;
    frame.HasPresented = true;
    frame.Display.State = ludus::graphics::rhi::PresentationState::Available;
    frame.Display.Submission = 1;
    frame.Display.PresentedTime = {EPOCH};
    frame.Pace.Outcome = PaceOutcome::Waited;
    report.Record(frame);
    PacingRecord idle;
    idle.Pace.Outcome = PaceOutcome::Waited;
    report.Record(idle);
    report.Record(idle);
    frame.Display.Submission = 2;
    frame.Display.PresentedTime = {EPOCH + IDLE_INTERVAL};
    report.Record(frame);
    REQUIRE(report.GetRecords().GetSize() == 3);
    CHECK(report.GetDroppedRecords() == 1);
    CHECK(report.GetRecords()[2].Display.Submission == 2);
    PacingSummary summary;
    REQUIRE(report.Summarize(summary));
    CHECK(summary.Presented.Count == 1);
    CHECK(summary.FrameStart.Count == 1);
}
