#pragma once

#include <ludus/foundation/base/types.h>
#include <ludus/platform/frame_pacing.h>

#include <catch2/catch_test_macros.hpp>

namespace ludus::tests
{
// Run through each caller's own wait point with the same synthetic frame work and OS oversleep.
template <typename Loop, typename Clock, typename PaceFrame>
void CheckLoopPacingTrace(Loop& inoutLoop, Clock& inoutClock, PaceFrame paceFrame)
{
    using foundation::uint64;
    using platform::PaceOutcome;
    constexpr uint64 VISIBLE = 16'666'667;
    constexpr uint64 HIDDEN = 100'000'000;
    constexpr uint64 WORK = 4'000'000;
    constexpr uint64 STALL = 100'000'000;
    const platform::FramePacer& pacer = inoutLoop.GetPacer();
    const auto checkFrame = [&](bool isVisible, bool isScheduled, PaceOutcome expected, uint64 target) {
        inoutLoop.SetVisible(isVisible);
        CHECK(inoutLoop.IsVisible() == isVisible);
        CHECK(pacer.GetPolicy().Interval.Nanoseconds == (isVisible == true ? VISIBLE : HIDDEN));
        CHECK(pacer.IsScheduled() == isScheduled);
        if (isScheduled == true)
        {
            CHECK(pacer.GetNextTarget().Nanoseconds == target);
        }
        inoutClock.RequestedDeadline = 0;
        const platform::PaceResult result = paceFrame();
        REQUIRE(result.Outcome == expected);
        CHECK(result.Target.Nanoseconds == target);
        CHECK(inoutClock.RequestedDeadline == (expected == PaceOutcome::Waited ? target : 0));
        CHECK(pacer.IsScheduled() == true);
    };

    checkFrame(true, false, PaceOutcome::Baseline, inoutClock.Now);
    inoutClock.Now += WORK;
    const uint64 hide = inoutClock.Now;
    checkFrame(false, false, PaceOutcome::Baseline, hide);
    inoutClock.Now += WORK;
    checkFrame(false, true, PaceOutcome::Waited, hide + HIDDEN);
    inoutClock.Now += WORK;
    const uint64 show = inoutClock.Now;
    checkFrame(true, false, PaceOutcome::Baseline, show);
    inoutClock.Now += WORK;
    inoutClock.OversleepNanoseconds = STALL;
    checkFrame(true, true, PaceOutcome::Waited, show + VISIBLE);
    inoutClock.OversleepNanoseconds = 0;
    const uint64 wake = show + VISIBLE + STALL;
    REQUIRE(inoutClock.Now == wake);
    checkFrame(true, true, PaceOutcome::Rescheduled, show + 2 * VISIBLE);
    checkFrame(true, true, PaceOutcome::Waited, wake + VISIBLE);
}
} // namespace ludus::tests
