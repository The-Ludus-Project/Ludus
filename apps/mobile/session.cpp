#include "session.hpp"

#include <ludus/foundation/base/version.hpp>
#include <ludus/foundation/time/time.hpp>

namespace ludus::mobile
{
namespace
{
constexpr uint64 TICKS_PER_SECOND = 60;
constexpr uint64 MAXIMUM_CATCH_UP_TICKS = 4;
constexpr uint64 MAXIMUM_COUNTER = ~uint64{0};
} // namespace

void Session::Start(BootMode mode) noexcept
{
    if (mSnapshot.Application == State::Terminating)
    {
        const uint64 lastGeneration = mLastGeneration;
        *this = Session{};
        mLastGeneration = lastGeneration;
    }
    if (mHasStarted == true)
    {
        return;
    }
    mHasStarted = true;
    if (mode == BootMode::WithholdReady)
    {
        publish("control");
        return;
    }
    // Exercise linked FoundationBase metadata and the target monotonic clock.
    const foundation::time::Timestamp start = foundation::time::Now();
    if (foundation::version_string().empty() == true || foundation::time::Now().Nanoseconds < start.Nanoseconds)
    {
        fail();
        return;
    }
    mSnapshot.IsReady = true;
    publish("ready");
}

void Session::fail() noexcept
{
    mSnapshot.HasFailed = true;
}

void Session::resetClock() noexcept
{
    mClock.Reset();
    mPhase = 0;
    mHasReportedTick = false;
}

void Session::publish(const char* name) noexcept
{
    if (mSnapshot.Sequence == MAXIMUM_COUNTER)
    {
        fail();
        return;
    }
    ++mSnapshot.Sequence;
    if (mCount >= EVENT_CAPACITY)
    {
        ++mSnapshot.Lost;
        mEvents[EVENT_CAPACITY] = {"overflow", mSnapshot};
        mCount = EVENT_CAPACITY + 1;
        resetClock();
        return;
    }
    mEvents[mCount++] = {name, mSnapshot};
}

void Session::transition(State state) noexcept
{
    mSnapshot.Application = state;
    resetClock();
    switch (state)
    {
        case State::Inactive:
            publish("inactive");
            break;
        case State::Active:
            publish("active");
            break;
        case State::Background:
            publish("background");
            break;
        case State::Terminating:
            publish("shutdown");
            break;
        case State::Launching:
            break;
    }
}

void Session::SetState(State state) noexcept
{
    if (mSnapshot.HasFailed == true || mSnapshot.Application == State::Terminating || state == mSnapshot.Application ||
        state == State::Launching)
    {
        return;
    }
    if (state != State::Terminating && state != State::Inactive && mSnapshot.Application != State::Inactive)
    {
        transition(State::Inactive);
    }
    transition(state);
}

uint64 Session::AttachSurface() noexcept
{
    if (mSnapshot.HasFailed == true || mSnapshot.Application == State::Terminating || mSnapshot.Generation != 0)
    {
        return 0;
    }
    if (mLastGeneration == MAXIMUM_COUNTER)
    {
        fail();
        return 0;
    }
    mSnapshot.Generation = ++mLastGeneration;
    resetClock();
    publish("surface");
    return mSnapshot.Generation;
}

bool Session::RetireSurface(uint64 generation) noexcept
{
    if (generation == 0 || generation != mSnapshot.Generation)
    {
        return false;
    }
    mSnapshot.Generation = 0;
    resetClock();
    publish("retired");
    return true;
}

bool Session::CanTick() const noexcept
{
    return mSnapshot.IsReady == true && mSnapshot.HasFailed == false && mSnapshot.Application == State::Active &&
           mSnapshot.Generation != 0;
}

void Session::Advance(foundation::time::Timestamp now) noexcept
{
    if (CanTick() == false)
    {
        return;
    }
    const foundation::time::FrameSample frame = mClock.Sample(now);
    if (frame.Status != foundation::time::TimeStatus::Ok)
    {
        publish("clock-regression");
        return;
    }
    if (frame.IsBaseline == true)
    {
        publish("baseline");
        return;
    }
    // The frame clock bounds the product. Retain the sub-tick remainder only.
    const uint64 phase = mPhase + frame.Elapsed.Nanoseconds * TICKS_PER_SECOND;
    const uint64 due = phase / foundation::time::NANOSECONDS_PER_SECOND;
    const uint64 count = due < MAXIMUM_CATCH_UP_TICKS ? due : MAXIMUM_CATCH_UP_TICKS;
    mPhase = phase % foundation::time::NANOSECONDS_PER_SECOND;
    if (count > MAXIMUM_COUNTER - mSnapshot.Ticks)
    {
        fail();
        return;
    }
    mSnapshot.Ticks += count;
    if (count != 0 && mHasReportedTick == false)
    {
        mHasReportedTick = true;
        publish("ticking");
    }
}

void Session::Drain(Report report) noexcept
{
    for (usize index = 0; index < mCount; ++index)
    {
        report(mEvents[index]);
    }
    mCount = 0;
    if (mSnapshot.HasFailed == true && mHasReportedFailure == false)
    {
        mHasReportedFailure = true;
        report({"failed", mSnapshot});
    }
}
} // namespace ludus::mobile
