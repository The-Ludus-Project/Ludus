#include "hitch_summary.h"

#include <ludus/foundation/profiling/clock.hpp>
#include <ludus/foundation/time/time.hpp>

namespace ludus::world_demo::hitch_fixture
{
namespace
{
constexpr time::Duration IDLE_POLL = time::Microseconds(50);
}

LiveSummary::~LiveSummary() noexcept
{
    (void)stop();
}

bool LiveSummary::Start(bool shouldStall) noexcept
{
    mShouldStall = shouldStall;
    return mConsumer.Start([this]() noexcept { collect(); }) == threading::ThreadStatus::Ok;
}

void LiveSummary::Submit(uint64 frameId, usize calls) noexcept
{
    const usize write = mWritten.load(std::memory_order_relaxed);
    const usize pending = write - mRead.load(std::memory_order_acquire);
    if (pending == CAPACITY)
    {
        ++mDropped;
        return;
    }
    mObservations[write % CAPACITY] = {frameId, calls};
    mWritten.store(write + 1, std::memory_order_release);
    const usize queuedBytes = (pending + 1) * sizeof(Observation);
    if (queuedBytes > mPeakQueuedBytes)
    {
        mPeakQueuedBytes = queuedBytes;
    }
}

bool LiveSummary::stop() noexcept
{
    if (mConsumer.IsJoinable() == false)
    {
        return true;
    }
    mShouldStop.store(true, std::memory_order_release);
    return mConsumer.Join() == threading::ThreadStatus::Ok;
}

bool LiveSummary::Finish(SummaryResult& outResult) noexcept
{
    if (stop() == false)
    {
        return false;
    }
    outResult = mResult;
    outResult.Dropped = mDropped;
    outResult.PeakQueuedBytes = mPeakQueuedBytes;
    return true;
}

void LiveSummary::collect() noexcept
{
    usize read = 0;
    for (;;)
    {
        const bool shouldStop = mShouldStop.load(std::memory_order_acquire);
        if (mShouldStall == false || shouldStop == true)
        {
            const usize written = mWritten.load(std::memory_order_acquire);
            if (read < written)
            {
                const uint64 start = profiling::NowTicks();
                const Observation sample = mObservations[read % CAPACITY];
                ++mResult.Observations;
                if (sample.Calls > mResult.PeakCalls)
                {
                    mResult.PeakCalls = sample.Calls;
                    mResult.PeakFrameId = sample.FrameId;
                }
                mResult.AnalysisNanoseconds += profiling::NowTicks() - start;
                mRead.store(++read, std::memory_order_release);
                continue;
            }
            if (shouldStop == true)
            {
                return;
            }
        }
        threading::SleepFor(IDLE_POLL);
    }
}
} // namespace ludus::world_demo::hitch_fixture
