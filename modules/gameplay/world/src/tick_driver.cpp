#include <ludus/gameplay/world/tick_driver.h>

#include <ludus/foundation/base/checked_integer.hpp>
#include <ludus/foundation/math/scalar.hpp>

namespace ludus::gameplay::world
{
using foundation::float32;
using foundation::float64;
using foundation::uint32;
using foundation::uint64;

void InputBridge::Sample(TickInput input) noexcept
{
    if (input.IsCancelled == true)
    {
        Cancel();
        return;
    }
    if (mIsGated == true)
    {
        if (input.IsHeld == false && input.Axis.X == 0 && input.Axis.Y == 0)
        {
            mIsGated = false;
        }
        return;
    }
    mPending.Axis = input.Axis;
    mPending.IsHeld = input.IsHeld;
    mPending.IsPressed |= input.IsPressed;
    mPending.IsReleased |= input.IsReleased;
}
void InputBridge::Cancel() noexcept
{
    mPending = {};
    mPending.IsCancelled = true;
    mIsGated = true;
}
TickInput InputBridge::Consume() noexcept
{
    const TickInput result = mPending;
    mPending.IsPressed = false;
    mPending.IsReleased = false;
    mPending.IsCancelled = false;
    return result;
}
Status TickDriver::Configure(const TickPolicy& policy) noexcept
{
    if (policy.TicksPerSecond == 0 || policy.MaximumCatchUpTicks == 0)
    {
        return Status::InvalidConfiguration;
    }
    // Advance adds at most one clamped frame to a remainder below one tick; that sum must fit.
    uint64 largestPhase = 0;
    if (foundation::TryMultiply(policy.MaximumFrameDelta.Nanoseconds, policy.TicksPerSecond, largestPhase) == false ||
        foundation::TryAdd(largestPhase, PHASE_UNITS_PER_TICK - 1, largestPhase) == false)
    {
        return Status::InvalidConfiguration;
    }
    mPolicy = policy;
    mFrameClock = foundation::time::FrameClock{policy.MaximumFrameDelta};
    dropTiming();
    return Status::Success;
}
float32 TickDriver::GetAlpha() const noexcept
{
    // The largest float32 below one: rounding (PHASE_UNITS_PER_TICK - 1) / PHASE_UNITS_PER_TICK
    // to float32 would otherwise yield exactly one.
    constexpr float32 LARGEST_ALPHA = 1.0F - 0x1.0p-24F;
    if (mMode != TickMode::Playing)
    {
        return 1.0F;
    }
    const float64 alpha = static_cast<float64>(mTickPhase) / static_cast<float64>(PHASE_UNITS_PER_TICK);
    return foundation::math::Min(static_cast<float32>(alpha), LARGEST_ALPHA);
}
void TickDriver::dropTiming() noexcept
{
    mFrameClock.Reset();
    mTickPhase = 0;
    mInput.Cancel();
}
void TickDriver::recordFrame(foundation::time::Duration interval) noexcept
{
    using foundation::time::Duration;
    // Every observed interval is accepted, clamped or excluded; failed sums keep the previous totals.
    const uint64 accounted = mFrameSample.Elapsed.Nanoseconds + mFrameSample.Discarded.Nanoseconds;
    const Duration excluded{interval.Nanoseconds >= accounted ? interval.Nanoseconds - accounted : 0};
    (void)foundation::time::TryAdd(mAccepted, mFrameSample.Elapsed, mAccepted);
    (void)foundation::time::TryAdd(mClamped, mFrameSample.Discarded, mClamped);
    (void)foundation::time::TryAdd(mExcluded, excluded, mExcluded);
}
// Thanks to Glenn Fiedler, "Fix Your Timestep!", Gaffer On Games (2004),
// https://gafferongames.com/post/fix_your_timestep/, for the fixed-step accumulator and catch-up bound.
// Ludus accumulates integer phase and reports frame clamping and discarded whole ticks separately.
Status
TickDriver::Advance(TickCallback callback, foundation::time::Timestamp now, TickInput input, bool isVisible) noexcept
{
    using foundation::time::Duration;
    using foundation::time::TimeStatus;
    // The high-water mark survives frame resets, so a regressed sample can never become a new baseline.
    Duration interval;
    const TimeStatus observed =
        mHasObserved == true ? foundation::time::TryElapsed(mObserved, now, interval) : TimeStatus::Ok;
    if (observed == TimeStatus::Ok)
    {
        mObserved = now;
        mHasObserved = true;
    }
    else
    {
        ++mClockRegressions;
    }
    mFrameSample = { .Status = observed };
    if (isVisible == false || mMode != TickMode::Playing)
    {
        dropTiming();
        recordFrame(interval);
        return Status::Success;
    }
    mInput.Sample(input);
    if (observed == TimeStatus::Ok)
    {
        mFrameSample = mFrameClock.Sample(now);
    }
    recordFrame(interval);
    // The FrameClock is the only clamp; its discarded excess is already recorded. Configure proved that a
    // clamped frame plus the carried remainder fits, so these checks only guard that invariant.
    uint64 phase = 0;
    if (foundation::TryMultiply(mFrameSample.Elapsed.Nanoseconds, mPolicy.TicksPerSecond, phase) == false ||
        foundation::TryAdd(phase, mTickPhase, phase) == false)
    {
        SetMode(TickMode::Faulted);
        return Status::InvalidConfiguration;
    }
    mTickPhase = phase;
    uint32 count = 0;
    while (mTickPhase >= PHASE_UNITS_PER_TICK && count < mPolicy.MaximumCatchUpTicks)
    {
        const Status status = callback.Run(callback.ContextOrNull, mInput.Consume());
        if (status != Status::Success)
        {
            SetMode(TickMode::Faulted);
            return status;
        }
        mTickPhase -= PHASE_UNITS_PER_TICK;
        ++count;
    }
    // Discard whole ticks beyond the catch-up budget; only the fractional remainder carries.
    (void)foundation::TryAdd(mDiscardedTicks, mTickPhase / PHASE_UNITS_PER_TICK, mDiscardedTicks);
    mTickPhase %= PHASE_UNITS_PER_TICK;
    return Status::Success;
}
Status TickDriver::Step(TickCallback callback) noexcept
{
    if (mMode != TickMode::Paused)
    {
        return Status::InvalidPhase;
    }
    const Status status = callback.Run(callback.ContextOrNull, {});
    if (status != Status::Success)
    {
        SetMode(TickMode::Faulted);
    }
    return status;
}
void TickDriver::SetMode(TickMode mode) noexcept
{
    mMode = mode;
    dropTiming();
}
void TickDriver::Interrupt() noexcept
{
    dropTiming();
}
void TickDriver::Reset() noexcept
{
    mMode = TickMode::Playing;
    dropTiming();
}
} // namespace ludus::gameplay::world
