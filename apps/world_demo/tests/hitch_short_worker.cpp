#include "hitch_short_worker.h"

#include <ludus/foundation/profiling/profiling.hpp>
#include <ludus/foundation/threading/job_profiling.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>

namespace ludus::world_demo::hitch_fixture
{
namespace
{
using namespace foundation;
using namespace foundation::threading;

constexpr time::Duration HANDSHAKE_TIMEOUT = time::Seconds(2);

bool WaitForCompletion(JobSystem& inoutSystem) noexcept
{
    JobOutcome outcome = JobOutcome::Pending;
    return inoutSystem.Wait(outcome, false) == JobStatus::Ok && outcome == JobOutcome::Succeeded;
}
} // namespace

JobSystemHooks ShortWorkerReplay::makeHooks(TraceHooks& inoutHooks) noexcept
{
    return
    {
        .WorkerStartOrNull =
            [](void* contextOrNull, uint32 worker) noexcept {
                const TraceHooks& hooks = *static_cast<const TraceHooks*>(contextOrNull);
                if (hooks.Profiler.WorkerStartOrNull != nullptr)
                {
                    hooks.Profiler.WorkerStartOrNull(hooks.Profiler.ContextOrNull, worker);
                }
            },
        .WorkerStopOrNull =
            [](void* contextOrNull, uint32 worker) noexcept {
                const TraceHooks& hooks = *static_cast<const TraceHooks*>(contextOrNull);
                if (hooks.Profiler.WorkerStopOrNull != nullptr)
                {
                    hooks.Profiler.WorkerStopOrNull(hooks.Profiler.ContextOrNull, worker);
                }
            },
        .TraceOrNull =
            [](void* contextOrNull, const JobTraceEvent& event) noexcept {
                const TraceHooks& hooks = *static_cast<const TraceHooks*>(contextOrNull);
                // Deliberate fixture loss: omit only the required dependency's
                // start endpoint. The successor still receives the matching end.
                if (hooks.Profiler.TraceOrNull != nullptr &&
                    (hooks.ShouldOmitCompletionStart == false || event.Kind != JobTraceKind::Signalled))
                {
                    hooks.Profiler.TraceOrNull(hooks.Profiler.ContextOrNull, event);
                }
                if (event.Kind == JobTraceKind::WaitEntered && hooks.WaitEnteredOrNull != nullptr)
                {
                    hooks.WaitEnteredOrNull->store(true, std::memory_order_release);
                }
            },
        .ContextOrNull = &inoutHooks,
    };
}

JobOutcome ShortWorkerReplay::runAfterWait(void* contextOrNull) noexcept
{
    const std::atomic<bool>& isWaitEntered = *static_cast<const std::atomic<bool>*>(contextOrNull);
    const uint64 start = time::NowTicks();
    while (isWaitEntered.load(std::memory_order_acquire) == false)
    {
        if (time::NowTicks() - start >= HANDSHAKE_TIMEOUT.Nanoseconds)
        {
            return JobOutcome::Failed;
        }
        YieldThread();
    }
    return JobOutcome::Succeeded;
}

JobOutcome ShortWorkerReplay::runShortJob(void*) noexcept
{
    return JobOutcome::Succeeded;
}

bool ShortWorkerReplay::Prepare(ShortWorkerOrder order) noexcept
{
    mOrder = order;
    if (order == ShortWorkerOrder::None)
    {
        return true;
    }
    mRequiredHooks =
    {
        .Profiler = MakeProfilerJobHooks("Hitch short required"),
        .WaitEnteredOrNull = &mIsWaitEntered,
        .ShouldOmitCompletionStart = order == ShortWorkerOrder::MissingEndpoint,
    };
    mIndependentHooks = { .Profiler = MakeProfilerJobHooks("Hitch short independent") };
    if (mRequiredGraph.Initialize() != JobStatus::Ok || mIndependentGraph.Initialize() != JobStatus::Ok ||
        mRequired.Initialize({ .WorkerCount = 1, .Hooks = makeHooks(mRequiredHooks) }) != JobStatus::Ok ||
        mIndependent.Initialize({ .WorkerCount = 1, .Hooks = makeHooks(mIndependentHooks) }) != JobStatus::Ok)
    {
        return false;
    }

    JobHandle required;
    JobHandle publish;
    JobHandle independent;
    const bool shouldCompleteBeforeWait = order == ShortWorkerOrder::BeforeWait;
    return mRequiredGraph.Add(runAfterWait, &mIsWaitEntered, required, LUDUS_JOB_LABEL(HitchRequiredJob)) ==
               JobStatus::Ok &&
           mRequiredGraph.Add(runShortJob, nullptr, publish, LUDUS_JOB_LABEL(HitchPublishForFrame)) == JobStatus::Ok &&
           mRequiredGraph.DependsOn(publish, required) == JobStatus::Ok && mRequiredGraph.Seal() == JobStatus::Ok &&
           mIndependentGraph.Add(shouldCompleteBeforeWait == true ? runShortJob : runAfterWait,
                                 &mIsWaitEntered,
                                 independent,
                                 LUDUS_JOB_LABEL(HitchIndependentJob)) == JobStatus::Ok &&
           mIndependentGraph.Add(runShortJob,
                                 nullptr,
                                 mIndependentCompletion,
                                 LUDUS_JOB_LABEL(HitchPublishIndependent)) == JobStatus::Ok &&
           mIndependentGraph.DependsOn(mIndependentCompletion, independent) == JobStatus::Ok &&
           mIndependentGraph.Seal() == JobStatus::Ok;
}

bool ShortWorkerReplay::observeIndependentCompletion() const noexcept
{
    // The job's outcome is published after the SDK trace hook closes its
    // scope. Observe it here to order this variant before the measured Wait.
    const uint64 start = time::NowTicks();
    while (time::NowTicks() - start < HANDSHAKE_TIMEOUT.Nanoseconds)
    {
        JobOutcome outcome = JobOutcome::Pending;
        if (mIndependentGraph.GetOutcome(mIndependentCompletion, outcome) != JobStatus::Ok)
        {
            return false;
        }
        if (outcome != JobOutcome::Pending && outcome != JobOutcome::Running)
        {
            return outcome == JobOutcome::Succeeded;
        }
        YieldThread();
    }
    return false;
}

bool ShortWorkerReplay::RunFrameWait() noexcept
{
    if (mIndependent.Submit(mIndependentGraph) != JobStatus::Ok ||
        (mOrder == ShortWorkerOrder::BeforeWait && observeIndependentCompletion() == false) ||
        mRequired.Submit(mRequiredGraph) != JobStatus::Ok)
    {
        return false;
    }
    LUDUS_PROFILE_SCOPE(HitchWaitForFrame);
    return WaitForCompletion(mRequired);
}

bool ShortWorkerReplay::JoinIndependent() noexcept
{
    return mOrder == ShortWorkerOrder::None || WaitForCompletion(mIndependent);
}
} // namespace ludus::world_demo::hitch_fixture
