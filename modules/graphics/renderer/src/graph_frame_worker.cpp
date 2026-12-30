#include "internal/graph_frame_worker.hpp"

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/time/time.hpp>

namespace ludus::graphics::renderer::internal
{
using namespace foundation;
using namespace foundation::threading;

bool GraphFrameWorker::Initialize() noexcept
{
    return mJob.Initialize({ .MaxJobs = 1, .MaxDependencies = 0 }) == JobStatus::Ok &&
           mJob.Add(run, this, mHandle) == JobStatus::Ok && mJob.Seal() == JobStatus::Ok &&
           mSystem.Initialize({ .WorkerCount = 1 }) == JobStatus::Ok;
}

JobOutcome GraphFrameWorker::run(void* context) noexcept
{
    LUDUS_ASSERT(context != nullptr);
    GraphFrameWorker& worker = *static_cast<GraphFrameWorker*>(context);
    worker.mInterval.StartNanoseconds = time::NowTicks();
    const bool hasSucceeded = worker.mKernelOrNull(worker.mPass);
    worker.mInterval.EndNanoseconds = time::NowTicks();
    return hasSucceeded == true ? JobOutcome::Succeeded : JobOutcome::Failed;
}

bool GraphFrameWorker::Submit(GraphHostKernel kernel, const GraphFramePass& pass) noexcept
{
    LUDUS_ASSERT(kernel != nullptr);
    mPass = pass;
    mInterval = {GraphFrameActivity::Worker, pass.Owner};
    mKernelOrNull = kernel;
    if (mSystem.Submit(mJob) == JobStatus::Ok)
    {
        return true;
    }
    mKernelOrNull = nullptr;
    return false;
}

JobOutcome GraphFrameWorker::Collect(bool shouldCancel, GraphFrameInterval& outInterval) noexcept
{
    if (mKernelOrNull == nullptr)
    {
        return JobOutcome::Cancelled;
    }
    if (shouldCancel == true)
    {
        static_cast<void>(mSystem.Cancel());
    }
    JobOutcome outcome{};
    if (mJob.GetOutcome(mHandle, outcome) != JobStatus::Ok || outcome == JobOutcome::Running ||
        outcome == JobOutcome::Pending)
    {
        return JobOutcome::Pending;
    }
    // A terminal outcome publishes all callback writes. Wait only releases the sealed job.
    if (mSystem.Wait(outcome, false) != JobStatus::Ok)
    {
        return JobOutcome::Pending;
    }
    outInterval = mInterval;
    mKernelOrNull = nullptr;
    mPass = {};
    return outcome;
}
} // namespace ludus::graphics::renderer::internal
