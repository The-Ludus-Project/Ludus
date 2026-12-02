#pragma once

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/threading/jobs.hpp>

#include <atomic>

namespace ludus::world_demo::hitch_fixture
{
enum class ShortWorkerOrder : foundation::uint8
{
    None,
    BeforeWait,
    AfterWait,
    MissingEndpoint,
};

// Runs two worker-owned graphs. The frame's explicit Wait joins the required
// graph. The other graph remains independently owned until capture shutdown.
class ShortWorkerReplay
{
public:
    [[nodiscard]] bool Prepare(ShortWorkerOrder order) noexcept;
    [[nodiscard]] bool RunFrameWait() noexcept;
    [[nodiscard]] bool JoinIndependent() noexcept;

private:
    struct TraceHooks
    {
        foundation::threading::JobSystemHooks Profiler;
        std::atomic<bool>* WaitEnteredOrNull = nullptr;
        bool ShouldOmitCompletionStart = false;
    };

    [[nodiscard]] static foundation::threading::JobSystemHooks makeHooks(TraceHooks& inoutHooks) noexcept;
    [[nodiscard]] static foundation::threading::JobOutcome runAfterWait(void* contextOrNull) noexcept;
    [[nodiscard]] static foundation::threading::JobOutcome runShortJob(void* contextOrNull) noexcept;
    [[nodiscard]] bool observeIndependentCompletion() const noexcept;

    std::atomic<bool> mIsWaitEntered{false};
    ShortWorkerOrder mOrder = ShortWorkerOrder::None;
    TraceHooks mRequiredHooks;
    TraceHooks mIndependentHooks;
    foundation::threading::JobGraph mRequiredGraph;
    foundation::threading::JobGraph mIndependentGraph;
    foundation::threading::JobHandle mIndependentCompletion;
    foundation::threading::JobSystem mRequired;
    foundation::threading::JobSystem mIndependent;
};
} // namespace ludus::world_demo::hitch_fixture
