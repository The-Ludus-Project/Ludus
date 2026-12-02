#pragma once

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/threading/thread.hpp>

#include <atomic>

namespace ludus::world_demo::hitch_fixture
{
using namespace ludus::foundation;

struct SummaryResult
{
    uint64 Observations = 0;
    uint64 Dropped = 0;
    uint64 PeakFrameId = 0;
    usize PeakCalls = 0;
    usize PeakQueuedBytes = 0;
    uint64 AnalysisNanoseconds = 0;
};

// Single producer (the fixture thread), single consumer. This experimental
// queue never aliases the recorder slab. A full queue loses only summary work.
class LiveSummary final
{
public:
    ~LiveSummary() noexcept;
    bool Start(bool shouldStall) noexcept;
    void Submit(uint64 frameId, usize calls) noexcept;
    [[nodiscard]] bool Finish(SummaryResult& outResult) noexcept;

private:
    void collect() noexcept;
    [[nodiscard]] bool stop() noexcept;

    struct Observation
    {
        uint64 FrameId = 0;
        usize Calls = 0;
    };
    static constexpr usize CAPACITY = 8;
    core::StaticArray<Observation, CAPACITY> mObservations{};
    std::atomic<usize> mWritten{0};
    std::atomic<usize> mRead{0};
    std::atomic<bool> mShouldStop{false};
    threading::Thread mConsumer;
    uint64 mDropped = 0;
    usize mPeakQueuedBytes = 0;
    SummaryResult mResult;
    bool mShouldStall = false;
};
} // namespace ludus::world_demo::hitch_fixture
