// Opt-in native benchmark shared by the source tree and installed SDK.
#include "hitch_short_worker.h"
#include "hitch_summary.h"
#include "internal/world.h"

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/profiling/clock.hpp>
#include <ludus/foundation/profiling/profiling.hpp>
#include <ludus/foundation/profiling/trace_system.hpp>
#include <ludus/foundation/threading/job_profiling.hpp>
#include <ludus/foundation/threading/jobs.hpp>

#include <cstdio>
#include <string_view>

namespace
{
using namespace ludus::foundation;
using namespace ludus::foundation::profiling;
using namespace ludus::foundation::threading;
using namespace ludus::world_demo;
using namespace ludus::world_demo::hitch_fixture;

constexpr uint64 FRAME_COUNT = 96;
constexpr uint64 ANCHOR_FRAME = 48;
constexpr uint64 REPEAT_FRAME_COUNT = 24;
constexpr uint64 PRE_TRIGGER_FRAMES = 6;
constexpr uint64 FRAME_BUDGET_NS = 3'000'000;
constexpr uint64 INJECTED_DELAY_NS = 5'000'000;
constexpr uint64 OTHER_DELAY_NS = 500'000;
constexpr uint64 CLUSTER_STEADY_NS = 5'000'000;
constexpr uint64 CLUSTER_BUDGET_NS = 20'000'000;
constexpr uint64 CLUSTER_SPIKE_NS = 30'000'000;
constexpr uint64 SHORT_WORKER_FRAME_NS = 10'000'000;
constexpr uint64 PRESSURE_MARKS = 16'384;
constexpr uint64 PRESSURE_FRAME = ANCHOR_FRAME - 2;
constexpr uint64 CLUSTER_END_FRAME = ANCHOR_FRAME + 2;
constexpr uint64 PATH_DELAY_NS = 120'000;
constexpr uint64 PATH_EXTRA_NS = 100'000;
constexpr uint64 PATH_STRIDE = 10;
constexpr uint64 FREQUENT_PATH_STRIDE = 5;
constexpr usize BURST_QUERIES = 2'048;
constexpr usize CAPTURE_CHUNKS = 12;
constexpr usize PRESSURE_CHUNKS = 2;
constexpr usize REPEAT_CAPTURE_CHUNKS = 64;
constexpr uint64 INDEPENDENT_JOB_NS = INJECTED_DELAY_NS * 2;

enum class CallerReplay : uint8
{
    None,
    Control,
    Shift,
    OneCaller,
};

enum class JobReplay : uint8
{
    None,
    SlowExecution,
    BurstAfterWait,
    QueueDelay,
    RemoveRequiredDelay,
    RemoveIndependentDelay,
    Missing,
};
constexpr uint64 LIVE_SUMMARY_POST_FRAMES = 9;
constexpr uint64 ACTION_FRAME = ANCHOR_FRAME - 4;
constexpr uint64 PHASE_RADIUS = 4;
constexpr uint64 CALLER_SHIFT_NS = 150'000;
constexpr uint64 CALLER_BASE_NS = 50'000;

struct Scenario
{
    std::string_view Name;
    bool HasDelay = false;
    bool HasBurst = false;
    bool HasRepeat = false;
    bool HasDistractor = false;
    bool HasScriptedClock = false;
    bool HasCluster = false;
    bool HasMissingClusterPrefix = false;
    bool HasShortHistory = false;
    bool HasLoad = false;
    bool HasFrequentPath = false;
    bool HasCostlierPath = false;
    bool HasAction = false;
    bool HasIdleDelay = false;
    bool HasOrderChange = false;
    bool HasOrderReversal = false;
    bool HasLeadingBurst = false;
    bool HasFollowingBurst = false;
    CallerReplay Callers = CallerReplay::None;
    JobReplay Jobs = JobReplay::None;
    ShortWorkerOrder ShortWorker = ShortWorkerOrder::None;
};

constexpr Scenario SCENARIOS[] = {
    { .Name = "control" },
    { .Name = "delay", .HasDelay = true },
    { .Name = "burst", .HasBurst = true },
    { .Name = "repeat", .HasBurst = true, .HasRepeat = true },
    { .Name = "repeat-control", .HasRepeat = true },
    { .Name = "cooccurring", .HasBurst = true, .HasDistractor = true },
    { .Name = "distractor-only", .HasDistractor = true },
    { .Name = "isolated", .HasScriptedClock = true },
    { .Name = "cluster", .HasScriptedClock = true, .HasCluster = true },
    { .Name = "cluster-incomplete", .HasScriptedClock = true, .HasCluster = true, .HasMissingClusterPrefix = true },
    { .Name = "pressure", .HasDelay = true, .HasLoad = true },
    { .Name = "incomplete", .HasDelay = true, .HasShortHistory = true, .HasLoad = true },
    { .Name = "frequent-path", .HasFrequentPath = true },
    { .Name = "costlier-path", .HasCostlierPath = true },
    { .Name = "action", .HasDelay = true, .HasAction = true },
    { .Name = "idle-action", .HasAction = true, .HasIdleDelay = true },
    { .Name = "order-change", .HasDelay = true, .HasOrderChange = true },
    { .Name = "order-reversal", .HasDelay = true, .HasOrderReversal = true },
    { .Name = "leading-burst", .HasDelay = true, .HasLeadingBurst = true },
    { .Name = "following-burst", .HasDelay = true, .HasFollowingBurst = true },
    { .Name = "caller-control", .Callers = CallerReplay::Control },
    { .Name = "caller-shift", .Callers = CallerReplay::Shift },
    { .Name = "caller-one", .Callers = CallerReplay::OneCaller },
    { .Name = "worker-delay", .Jobs = JobReplay::SlowExecution },
    { .Name = "worker-queue", .Jobs = JobReplay::QueueDelay },
    { .Name = "worker-undelayed", .Jobs = JobReplay::RemoveRequiredDelay },
    { .Name = "worker-no-other", .Jobs = JobReplay::RemoveIndependentDelay },
    { .Name = "worker-wrong-order", .Jobs = JobReplay::BurstAfterWait },
    { .Name = "worker-missing", .Jobs = JobReplay::Missing },
    { .Name = "worker-short-before", .ShortWorker = ShortWorkerOrder::BeforeWait },
    { .Name = "worker-short-after", .ShortWorker = ShortWorkerOrder::AfterWait },
    { .Name = "worker-short-missing", .ShortWorker = ShortWorkerOrder::MissingEndpoint },
};

struct FrameSample
{
    uint64 BoundaryNanoseconds = 0;
    usize Queries = 0;
};

uint64 AdvanceScriptedBoundary(const Scenario& scenario, uint64 frame, uint64 previousBoundary) noexcept
{
    const uint64 lastSpike = scenario.HasCluster == true ? CLUSTER_END_FRAME : ANCHOR_FRAME;
    const bool isSpike = frame >= ANCHOR_FRAME && frame <= lastSpike;
    return previousBoundary + (isSpike == true ? CLUSTER_SPIKE_NS : CLUSTER_STEADY_NS);
}

void SpinUntil(uint64 start, uint64 duration) noexcept
{
    while (NowTicks() - start < duration)
    {
        // Benchmark-only deterministic lower bound measured by the profiler's own clock.
    }
}

JobOutcome RunShortJob(void*) noexcept
{
    return JobOutcome::Succeeded;
}

JobOutcome RunDelayedJob(void*) noexcept
{
    SpinUntil(NowTicks(), INJECTED_DELAY_NS);
    return JobOutcome::Succeeded;
}

JobOutcome RunIndependentJob(void*) noexcept
{
    SpinUntil(NowTicks(), INDEPENDENT_JOB_NS);
    return JobOutcome::Succeeded;
}

class WorkerReplay
{
public:
    bool Prepare(JobReplay replay) noexcept
    {
        if (replay == JobReplay::None)
        {
            return true;
        }
        if (mRequiredGraph.Initialize() != JobStatus::Ok || mIndependentGraph.Initialize() != JobStatus::Ok ||
            mRequired.Initialize({ .WorkerCount = 1, .Hooks = MakeProfilerJobHooks("Hitch required") }) !=
                JobStatus::Ok ||
            mIndependent.Initialize({ .WorkerCount = 1, .Hooks = MakeProfilerJobHooks("Hitch unrelated") }) !=
                JobStatus::Ok)
        {
            return false;
        }
        JobHandle blocker;
        if (replay == JobReplay::QueueDelay &&
            mRequiredGraph.Add(RunDelayedJob, nullptr, blocker, LUDUS_JOB_LABEL(HitchQueueBlocker)) != JobStatus::Ok)
        {
            return false;
        }
        JobHandle required;
        JobHandle publish;
        JobHandle unrelated;
        const bool hasSlowWork = replay != JobReplay::QueueDelay && replay != JobReplay::RemoveRequiredDelay;
        const bool hasSlowIndependent = replay != JobReplay::RemoveIndependentDelay;
        return mRequiredGraph.Add(hasSlowWork == true ? RunDelayedJob : RunShortJob,
                                  nullptr,
                                  required,
                                  LUDUS_JOB_LABEL(HitchRequiredJob)) == JobStatus::Ok &&
               mRequiredGraph.Add(RunShortJob, nullptr, publish, LUDUS_JOB_LABEL(HitchPublishForFrame)) ==
                   JobStatus::Ok &&
               mRequiredGraph.DependsOn(publish, required) == JobStatus::Ok && mRequiredGraph.Seal() == JobStatus::Ok &&
               mIndependentGraph.Add(hasSlowIndependent == true ? RunIndependentJob : RunShortJob,
                                     nullptr,
                                     unrelated,
                                     LUDUS_JOB_LABEL(HitchIndependentJob)) == JobStatus::Ok &&
               mIndependentGraph.Seal() == JobStatus::Ok;
    }

    bool RunRequired() noexcept
    {
        return mIndependent.Submit(mIndependentGraph) == JobStatus::Ok &&
               mRequired.Submit(mRequiredGraph) == JobStatus::Ok && waitFor(mRequired);
    }

    bool JoinIndependent() noexcept
    {
        return waitFor(mIndependent);
    }

private:
    static bool waitFor(JobSystem& inoutSystem) noexcept
    {
        JobOutcome outcome = JobOutcome::Pending;
        return inoutSystem.Wait(outcome, false) == JobStatus::Ok && outcome == JobOutcome::Succeeded;
    }

    JobGraph mRequiredGraph;
    JobGraph mIndependentGraph;
    JobSystem mRequired;
    JobSystem mIndependent;
};

bool RunWorldQuery(const GameWorld& world) noexcept
{
    LUDUS_PROFILE_SCOPE(HitchWorldQuery);
    RenderFrame frame;
    return world.Extract(0.5F, frame) == true && frame.Count != 0;
}

void RunLoad() noexcept
{
    for (uint64 i = 0; i < PRESSURE_MARKS; ++i)
    {
        LUDUS_PROFILE_MARK(HitchRecorderLoad);
    }
}

void MarkFirstPhase() noexcept
{
    LUDUS_PROFILE_SCOPE(HitchPhaseFirst);
}

void MarkSecondPhase() noexcept
{
    LUDUS_PROFILE_SCOPE(HitchPhaseSecond);
}

void RunSharedScope(bool shouldDelay) noexcept
{
    LUDUS_PROFILE_SCOPE(HitchSharedWork);
    SpinUntil(NowTicks(), CALLER_BASE_NS + (shouldDelay == true ? CALLER_SHIFT_NS : 0));
}

void RunFirstCaller(bool shouldDelay) noexcept
{
    LUDUS_PROFILE_SCOPE(HitchCallerFirst);
    RunSharedScope(shouldDelay);
}

void RunSecondCaller(bool shouldDelay) noexcept
{
    LUDUS_PROFILE_SCOPE(HitchCallerSecond);
    RunSharedScope(shouldDelay);
}

bool RunFrame(GameWorld& inoutWorld,
              WorkerReplay& inoutWorkers,
              ShortWorkerReplay& inoutShortWorkers,
              const Scenario& scenario,
              uint64 frame,
              FrameSample& outSample) noexcept
{
    LUDUS_PROFILE_SCOPE(HitchWorldFrame);
    if (frame == ANCHOR_FRAME)
    {
        LUDUS_PROFILE_MARK(HitchComparisonAnchor);
    }
    if (scenario.HasAction == true && frame == ANCHOR_FRAME)
    {
        LUDUS_PROFILE_MARK(HitchInputTurn);
    }
    if (frame >= ANCHOR_FRAME - PHASE_RADIUS && frame <= ANCHOR_FRAME + PHASE_RADIUS)
    {
        LUDUS_PROFILE_MARK(HitchBusyPhase);
    }
    if (scenario.Callers != CallerReplay::None && frame % PATH_STRIDE == 0)
    {
        RunFirstCaller(scenario.Callers != CallerReplay::Shift);
        if (scenario.Callers != CallerReplay::OneCaller)
        {
            RunSecondCaller(scenario.Callers == CallerReplay::Shift);
        }
    }
    const bool shouldReverse = (scenario.HasOrderChange == true && frame >= PRESSURE_FRAME) ||
                               (scenario.HasOrderReversal == true && frame == PRESSURE_FRAME);
    if (shouldReverse == true)
    {
        MarkSecondPhase();
        MarkFirstPhase();
    }
    else
    {
        MarkFirstPhase();
        MarkSecondPhase();
    }

    const uint64 stride = scenario.HasFrequentPath == true ? FREQUENT_PATH_STRIDE : PATH_STRIDE;
    {
        LUDUS_PROFILE_SCOPE(HitchPath);
        if (frame % stride == 0)
        {
            LUDUS_PROFILE_MARK(HitchExpensivePath);
            const uint64 duration = PATH_DELAY_NS + (scenario.HasCostlierPath == true ? PATH_EXTRA_NS : 0);
            SpinUntil(NowTicks(), duration);
        }
        else
        {
            LUDUS_PROFILE_MARK(HitchCheapPath);
        }
    }

    const bool shouldTurn = scenario.HasAction == true && frame >= ANCHOR_FRAME;
    const float32 axis = shouldTurn == true ? -0.5F : 0.5F;
    if (inoutWorld.RunTick({ .Axis = {axis, 0} }) != Status::Success)
    {
        return false;
    }
    const bool hasExtraQueries = (scenario.HasBurst == true && (scenario.HasRepeat == true || frame == ANCHOR_FRAME)) ||
                                 (scenario.HasLeadingBurst == true && frame == ANCHOR_FRAME - 2) ||
                                 (scenario.HasFollowingBurst == true && frame == ANCHOR_FRAME + 2);
    const bool hasLagBurst = scenario.HasLeadingBurst == true || scenario.HasFollowingBurst == true;
    const usize queries = hasExtraQueries == true || (hasLagBurst == true && frame == ACTION_FRAME)
                              ? (hasLagBurst == true ? CAPTURE_CHUNKS : BURST_QUERIES)
                              : 1;
    const bool hasWorkerBurst = frame == ANCHOR_FRAME && scenario.Jobs != JobReplay::None;
    const bool shouldWaitFirst = hasWorkerBurst == true && scenario.Jobs == JobReplay::BurstAfterWait;
    if (shouldWaitFirst == true && inoutWorkers.RunRequired() == false)
    {
        return false;
    }
    const usize workloadCalls = hasWorkerBurst == true ? CAPTURE_CHUNKS : queries;
    for (usize index = 0; index < workloadCalls; ++index)
    {
        if (RunWorldQuery(inoutWorld) == false)
        {
            return false;
        }
        ++outSample.Queries;
    }
    if (hasWorkerBurst == true && shouldWaitFirst == false && inoutWorkers.RunRequired() == false)
    {
        return false;
    }
    if (scenario.ShortWorker != ShortWorkerOrder::None && frame == ANCHOR_FRAME &&
        inoutShortWorkers.RunFrameWait() == false)
    {
        return false;
    }
    if (scenario.HasDistractor == true && frame == ANCHOR_FRAME)
    {
        LUDUS_PROFILE_SCOPE(HitchDistractor);
        SpinUntil(NowTicks(), OTHER_DELAY_NS);
    }
    {
        LUDUS_PROFILE_SCOPE(HitchFixedCall);
        if ((scenario.HasDelay == true && frame == ANCHOR_FRAME) ||
            (scenario.HasIdleDelay == true && frame == ACTION_FRAME))
        {
            SpinUntil(NowTicks(), INJECTED_DELAY_NS);
        }
    }
    return true;
}

bool RecordScriptedBoundaries(const Scenario& scenario,
                              const core::StaticArray<FrameSample, FRAME_COUNT + 1>& samples) noexcept
{
    // The World replay ran with instrumentation disarmed. This capture has a
    // single clock domain: the controlled frame timeline used by the query.
    if (BeginHitchCapture(
    {
        .MaxChunks = CAPTURE_CHUNKS,
        .FrameBudgetNanoseconds = CLUSTER_BUDGET_NS,
        .PreTriggerFrames = PRE_TRIGGER_FRAMES,
        .PostTriggerFrames = FRAME_COUNT,
    }) == false)
    {
        return false;
    }
    const uint64 firstFrame = scenario.HasMissingClusterPrefix == true ? ANCHOR_FRAME + 1 : 1;
    for (uint64 frame = firstFrame; frame <= FRAME_COUNT; ++frame)
    {
        if (RecordHitchFrame(frame, samples[frame].BoundaryNanoseconds) == HitchFrameResult::InvalidBoundary)
        {
            EndCapture();
            return false;
        }
    }
    return true;
}

int RunReplay(const Scenario& scenario, std::string_view mode, std::string_view tracePath) noexcept
{
    Session session;
    if (session.RequestLoad(ExampleLevel()).Error != LevelError::None)
    {
        return 1;
    }
    while (session.GetLoadStage() != LoadStage::Ready)
    {
        if (session.PollLoad() != Status::Success)
        {
            return 1;
        }
    }
    if (session.Activate() == false)
    {
        return 1;
    }
    WorkerReplay workers;
    ShortWorkerReplay shortWorkers;
    if (workers.Prepare(scenario.Jobs) == false || shortWorkers.Prepare(scenario.ShortWorker) == false)
    {
        return 1;
    }
    usize chunks = CAPTURE_CHUNKS;
    if (scenario.HasLoad == true)
    {
        chunks = PRESSURE_CHUNKS;
    }
    else if (scenario.HasRepeat == true && scenario.HasBurst == true)
    {
        chunks = REPEAT_CAPTURE_CHUNKS;
    }
    else if (scenario.Jobs == JobReplay::Missing)
    {
        chunks = 1;
    }
    const bool shouldRecord = mode != "off";
    const bool shouldStallSummary = mode == "slow-live";
    const bool shouldAnalyzeLive = mode == "live" || shouldStallSummary == true;
    LiveSummary liveSummary;
    if (shouldAnalyzeLive == true && liveSummary.Start(shouldStallSummary) == false)
    {
        return 1;
    }
    const bool shouldSealAtAnchor = scenario.Name == "delay" || scenario.HasLoad == true;
    RegisterThreadForTrace("Hitch world main");
    if (shouldRecord == true && scenario.HasScriptedClock == false &&
        BeginHitchCapture(
        {
            .MaxChunks = chunks,
            .FrameBudgetNanoseconds = FRAME_BUDGET_NS,
            .PreTriggerFrames = PRE_TRIGGER_FRAMES,
            .PostTriggerFrames = shouldSealAtAnchor == true ? FRAME_COUNT - ANCHOR_FRAME : FRAME_COUNT,
        }) == false)
    {
        return 1;
    }

    const uint64 frameCount = scenario.HasRepeat == true ? REPEAT_FRAME_COUNT : FRAME_COUNT;
    core::StaticArray<FrameSample, FRAME_COUNT + 1> samples{};
    uint64 previousBoundary = scenario.HasScriptedClock == true ? 0 : NowTicks();
    for (uint64 frame = 1; frame <= frameCount; ++frame)
    {
        if (scenario.HasLoad == true && ((scenario.HasShortHistory == true && frame == PRESSURE_FRAME) ||
                                         (scenario.HasShortHistory == false && frame == PRE_TRIGGER_FRAMES)))
        {
            // The deliberate retention pressure is outside the measured World frame scope.
            RunLoad();
        }
        if (RunFrame(session.World(), workers, shortWorkers, scenario, frame, samples[frame]) == false)
        {
            EndCapture();
            return 1;
        }
        if (scenario.ShortWorker != ShortWorkerOrder::None && frame == ANCHOR_FRAME)
        {
            // Close the frame at a fixed pacing deadline. The frame owner
            // does not wait for the independent graph here.
            SpinUntil(previousBoundary, SHORT_WORKER_FRAME_NS);
        }
        const uint64 boundary =
            scenario.HasScriptedClock == true ? AdvanceScriptedBoundary(scenario, frame, previousBoundary) : NowTicks();
        samples[frame].BoundaryNanoseconds = boundary;
        previousBoundary = boundary;
        if (shouldAnalyzeLive == true && frame >= ANCHOR_FRAME - PRE_TRIGGER_FRAMES &&
            frame <= ANCHOR_FRAME + LIVE_SUMMARY_POST_FRAMES)
        {
            liveSummary.Submit(frame, samples[frame].Queries);
        }
        if (shouldRecord == true && scenario.HasScriptedClock == false &&
            RecordHitchFrame(frame, boundary) == HitchFrameResult::InvalidBoundary)
        {
            EndCapture();
            return 1;
        }
    }
    if ((scenario.Jobs != JobReplay::None && workers.JoinIndependent() == false) ||
        shortWorkers.JoinIndependent() == false ||
        (shouldRecord == true && scenario.HasScriptedClock == true &&
         RecordScriptedBoundaries(scenario, samples) == false))
    {
        EndCapture();
        return 1;
    }
    EndCapture();
    const TraceHealth health = GetTraceHealth();
    SummaryResult summary;
    if (shouldAnalyzeLive == true && liveSummary.Finish(summary) == false)
    {
        return 1;
    }
    uint64 exportNanoseconds = 0;
    if (mode == "export" || shouldAnalyzeLive == true)
    {
        const uint64 started = NowTicks();
        if (ExportPerfettoTrace(tracePath) == false)
        {
            return 1;
        }
        exportNanoseconds = NowTicks() - started;
    }

    for (uint64 frame = 1; frame <= frameCount; ++frame)
    {
        const FrameSample& sample = samples[frame];
        std::printf("HITCH_FRAME %llu %llu %zu\n",
                    static_cast<unsigned long long>(frame),
                    static_cast<unsigned long long>(sample.BoundaryNanoseconds),
                    sample.Queries);
    }
    std::printf("HITCH_RESULT %llu %llu %zu %llu %llu %llu %llu\n",
                static_cast<unsigned long long>(session.World().GetTick()),
                static_cast<unsigned long long>(session.World().GetReplayHash()),
                health.ReservedBytes,
                static_cast<unsigned long long>(health.EventsRecorded),
                static_cast<unsigned long long>(health.EventsEvicted),
                static_cast<unsigned long long>(health.EventsDropped),
                static_cast<unsigned long long>(exportNanoseconds));
    if (shouldAnalyzeLive == true)
    {
        std::printf("HITCH_SUMMARY %llu %llu %llu %zu %zu %llu\n",
                    static_cast<unsigned long long>(summary.Observations),
                    static_cast<unsigned long long>(summary.Dropped),
                    static_cast<unsigned long long>(summary.PeakFrameId),
                    summary.PeakCalls,
                    summary.PeakQueuedBytes,
                    static_cast<unsigned long long>(summary.AnalysisNanoseconds));
    }
    return 0;
}
} // namespace

int main(int argumentCount, char** arguments)
{
    if (argumentCount != 4)
    {
        std::fputs("Usage: ludus_world_hitch_replay SCENARIO off|record|export|live|slow-live TRACE_PATH\n", stderr);
        return 2;
    }
    const std::string_view mode = arguments[2];
    if (mode != "off" && mode != "record" && mode != "export" && mode != "live" && mode != "slow-live")
    {
        return 2;
    }
    for (const Scenario& scenario : SCENARIOS)
    {
        if (scenario.Name == arguments[1])
        {
            return RunReplay(scenario, mode, arguments[3]);
        }
    }
    return 2;
}
