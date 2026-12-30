// Qualification only. Thanks to Debray, Lin and Hermenegildo, “Task Granularity Analysis
// in Logic Programs”, PLDI 1990 §1. Measure amortization with equal ranges and joint counts.
// https://cliplab.org/papers/granularity.pdf
// Thanks to Zitzelsberger and ElKoura, “Multithreading in Pixar’s Animation Tools”, SIGGRAPH Asia
// 2019. Compare the pose-to-palette dependency against a barrier without publishing from workers.
// https://sa2019.conference-program.com/presentation/?id=crs_106&sess=sess150
#include "qualification.h"

#include <ludus/animation/clip_player.hpp>
#include <ludus/foundation/threading/jobs.hpp>
#include <ludus/foundation/threading/thread.hpp>

namespace ludus::character_demo::qualification
{
namespace
{
namespace jobs = foundation::threading;
constexpr uint32 WORKERS = 3;
constexpr uint32 RANGE_LIMIT = 4;
constexpr uint32 SMALL_RIG = 32;
constexpr uint32 LARGE_RIG = 96;
constexpr uint32 ACTORS = 128;
constexpr uint32 FRAMES = 120;
constexpr uint32 WARMUP = 8;
constexpr uint32 MARKER_TICK = 15;
constexpr float32 BEND = 0.3F;
constexpr AnimationStatus OK = AnimationStatus::Success;

struct Rig final
{
    animation::Skeleton Skeleton;
    animation::Clip Clip;
    animation::SkinBinding Binding;

    bool Prepare(uint32 count) noexcept
    {
        Array<animation::SkeletonJointRecord> joints;
        Array<animation::SkinBindingJointRecord> palette;
        Array<uint64> ids;
        Array<math::TransformTRS> samples;
        if (joints.TryResize(count) == false || palette.TryResize(count) == false || ids.TryResize(count) == false ||
            samples.TryResize(usize{2} * count) == false)
        {
            return false;
        }
        math::Quaternion bend;
        if (math::TryFromAxisAngle({0, 1, 0}, BEND, bend) != math::MathStatus::Success)
        {
            return false;
        }
        for (uint32 i = 0; i < count; ++i)
        {
            ids[i] = i + 1;
            joints[i].JointId = ids[i];
            joints[i].ParentIndex = i == 0 ? animation::NO_PARENT_JOINT : 0;
            joints[i].SubtreeEnd = i == 0 ? count : i + 1;
            palette[count - 1 - i].JointId = ids[i];
            const float32 offset = static_cast<float32>(i) / static_cast<float32>(count);
            palette[count - 1 - i].InverseBindComponent.Translation = {0, -offset, 0};
            samples[i].Translation = {0, offset, 0};
            samples[i + count] = { .Translation = {offset, offset, 0}, .Rotation = bend, .Scale = {1, 1 + offset, 1} };
        }
        const animation::SkeletonPackage skeleton =
        {
            .Identity = {count, 1},
            .MetersPerUnit = 1,
            .Joints = joints,
        };
        if (animation::TryPrepareSkeleton(skeleton, {}, Skeleton) != OK ||
            animation::TryPrepareSkinBinding(Skeleton, {Skeleton.GetCompatibility(), palette}, {}, Binding) != OK)
        {
            return false;
        }
        const animation::ClipEventRecord marker{ .EventId = count, .TimeSeconds = MARKER_TICK * TICK_SECONDS };
        const StaticArray<animation::RootTransform, 2> roots{{{}, { .Translation = {0, 0, 0.5F} }}};
        const animation::ClipPackage package =
        {
            .Identity = {count, 1},
            .DurationSeconds = 1,
            .SampleRateHertz = 2,
            .SampleCount = 2,
            .WrapMode = animation::ClipWrapMode::Loop,
            .TrackJointIds = ids,
            .Samples = samples,
            .Events = {&marker, 1},
            .RootMode = animation::RootMotionMode::Full,
            .RootSamples = roots,
            .RootEnd = { .Translation = {0, 0, 1} },
        };
        return animation::TryPrepareClip(package, Skeleton, {}, Clip) == OK;
    }
};

struct Actor final
{
    const Rig* SourceOrNull = nullptr;
    animation::ClipPlayer Player;
    animation::ClipAdvanceResult Advance;
    animation::ClipEvent Event;
    animation::LocalPose Local;
    animation::ComponentPose Pose;
    Array<math::Affine3> Candidate;
    Array<math::Affine3> Published;
    uint64 BindingRevision = 1;
    uint64 PreparedRevision = 0;

    bool Prepare(const Rig& rig, uint64 id) noexcept
    {
        SourceOrNull = &rig;
        return animation::TryActivateClipPlayer(rig.Clip, {id, 1}, Player) == OK &&
               animation::TryPrepareLocalPose(rig.Skeleton, Local) == OK &&
               animation::TryPrepareComponentPose(rig.Skeleton, Pose) == OK &&
               Candidate.TryResize(rig.Binding.GetPaletteSize()) == true &&
               Published.TryResize(rig.Binding.GetPaletteSize()) == true;
    }

    bool Evaluate() noexcept
    {
        return animation::TrySampleClip(SourceOrNull->Clip, Player.GetTimeSeconds(), Local) == OK &&
               animation::TryEvaluateComponentPose(SourceOrNull->Skeleton, Local, Pose) == OK;
    }

    bool MakePalette(bool shouldUseBlocks) noexcept
    {
        PreparedRevision = BindingRevision;
        return shouldUseBlocks == true
                   ? TryBuildBlocks(SourceOrNull->Binding, Pose, Candidate)
                   : animation::TryComputeSkinningPalette(SourceOrNull->Binding, Pose, Candidate) == OK;
    }
};

bool AdvancePlayers(BorrowedView<Actor> inoutActors) noexcept
{
    for (Actor& actor : inoutActors)
    {
        if (animation::TryAdvanceClipPlayer(actor.SourceOrNull->Clip,
                                            TICK_SECONDS,
                                            {&actor.Event, 1},
                                            actor.Player,
                                            actor.Advance) != OK)
        {
            return false;
        }
    }
    return true;
}

bool Publish(BorrowedView<Actor> inoutActors) noexcept
{
    for (const Actor& actor : inoutActors)
    {
        if (actor.BindingRevision != actor.PreparedRevision)
        {
            return false;
        }
    }
    for (Actor& actor : inoutActors)
    {
        actor.Published.Swap(actor.Candidate);
    }
    return true;
}

bool Matches(const Actor& actual, const Actor& expected) noexcept
{
    if (actual.Advance.RootDelta.Translation != expected.Advance.RootDelta.Translation ||
        actual.Advance.RootDelta.Rotation != expected.Advance.RootDelta.Rotation ||
        actual.Advance.EventCount != expected.Advance.EventCount ||
        (actual.Advance.EventCount != 0 && IsSameEvent(actual.Event, expected.Event) == false))
    {
        return false;
    }
    for (usize index = 0; index < expected.Published.GetSize(); ++index)
    {
        if (actual.Pose.GetJoints()[index] != expected.Pose.GetJoints()[index] ||
            actual.Published[index] != expected.Published[index])
        {
            return false;
        }
    }
    return true;
}

// One writer per job index. The owner reads the trace only after Wait has released the graph.
struct JobTimes final
{
    uint64 Start = 0;
    uint64 End = 0;
};
struct Pool final
{
    static constexpr usize JOB_LIMIT = usize{2} * RANGE_LIMIT;
    StaticArray<JobTimes, JOB_LIMIT> Times{};
    jobs::JobSystem System;

    static void Trace(void* contextOrNull, const jobs::JobTraceEvent& event) noexcept
    {
        if (contextOrNull == nullptr || event.JobIndex >= JOB_LIMIT)
        {
            return;
        }
        JobTimes& record = static_cast<Pool*>(contextOrNull)->Times[event.JobIndex];
        if (event.Kind == jobs::JobTraceKind::Started)
        {
            record.Start = Now().Nanoseconds;
        }
        else if (event.Kind == jobs::JobTraceKind::Finished)
        {
            record.End = Now().Nanoseconds;
        }
    }
};

struct Range final
{
    BorrowedView<Actor> Actors{nullptr, 0};
    bool ShouldDelay = false;
    jobs::JobHandle PoseJob;
    jobs::JobHandle PaletteJob;
};

jobs::JobOutcome EvaluateRange(void* context) noexcept
{
    Range& range = *static_cast<Range*>(context);
    if (range.ShouldDelay == true)
    {
        jobs::SleepFor(foundation::time::Milliseconds(1));
    }
    for (Actor& actor : range.Actors)
    {
        if (actor.Evaluate() == false)
        {
            return jobs::JobOutcome::Failed;
        }
    }
    return jobs::JobOutcome::Succeeded;
}

jobs::JobOutcome PrepareRange(void* context) noexcept
{
    Range& range = *static_cast<Range*>(context);
    for (Actor& actor : range.Actors)
    {
        if (actor.MakePalette(false) == false)
        {
            return jobs::JobOutcome::Failed;
        }
    }
    return jobs::JobOutcome::Succeeded;
}

enum class Policy : uint8
{
    Serial,
    Blocks,
    Fixed,
    Weighted,
    Pipelined,
};

struct Schedule final
{
    StaticArray<Range, RANGE_LIMIT> Ranges{};
    jobs::JobGraph Graph;
    uint32 Count = 0;

    bool Prepare(BorrowedView<Actor> actors, Policy policy) noexcept
    {
        Count = math::Min(RANGE_LIMIT, static_cast<uint32>(actors.GetSize()));
        if (Graph.Initialize({Count * 2, Count * Count}) != jobs::JobStatus::Ok)
        {
            return false;
        }
        const auto getWeight = [policy](const Actor& actor) noexcept {
            return policy == Policy::Weighted ? actor.SourceOrNull->Skeleton.GetJointCount() : 1U;
        };
        uint32 remaining = 0;
        for (const Actor& actor : actors)
        {
            remaining += getWeight(actor);
        }
        usize first = 0;
        for (uint32 i = 0; i < Count; ++i)
        {
            const uint32 left = Count - i;
            const uint32 target = (remaining + left - 1) / left;
            usize end = first;
            uint32 weight = 0;
            do
            {
                weight += getWeight(actors[end++]);
            } while (weight < target && end + left - 1 < actors.GetSize());
            remaining -= weight;
            Range& range = Ranges[i];
            range.Actors = {actors.GetDataOrNull() + first, end - first};
            first = end;
            if (Graph.Add(EvaluateRange, &range, range.PoseJob, {"AnimationPose"}) != jobs::JobStatus::Ok ||
                Graph.Add(PrepareRange, &range, range.PaletteJob, {"AnimationPalette"}) != jobs::JobStatus::Ok)
            {
                return false;
            }
        }
        for (uint32 i = 0; i < Count; ++i)
        {
            for (uint32 j = 0; j < Count; ++j)
            {
                if ((i == j || policy != Policy::Pipelined) &&
                    Graph.DependsOn(Ranges[i].PaletteJob, Ranges[j].PoseJob) != jobs::JobStatus::Ok)
                {
                    return false;
                }
            }
        }
        return first == actors.GetSize() && Graph.Seal() == jobs::JobStatus::Ok;
    }
};

struct Measurements final
{
    Samples Frames;
    Samples Pose;
    Samples Palette;
    Samples Dispatch;
    Samples Wait;
    Samples Merge;
};

bool TryStep(BorrowedView<Actor> actors,
             Policy policy,
             Schedule& inoutSchedule,
             Pool& inoutPool,
             Measurements& inoutTimes) noexcept
{
    const uint64 start = Now().Nanoseconds;
    if (AdvancePlayers(actors) == false)
    {
        return false;
    }
    const uint64 submitted = Now().Nanoseconds;
    if (policy == Policy::Serial || policy == Policy::Blocks)
    {
        for (Actor& actor : actors)
        {
            if (actor.Evaluate() == false)
            {
                return false;
            }
        }
        const uint64 posed = Now().Nanoseconds;
        for (Actor& actor : actors)
        {
            if (actor.MakePalette(policy == Policy::Blocks) == false)
            {
                return false;
            }
        }
        inoutTimes.Pose.Add(posed - submitted);
        inoutTimes.Palette.Add(Now().Nanoseconds - posed);
    }
    else
    {
        jobs::JobOutcome outcome{};
        if (inoutPool.System.Submit(inoutSchedule.Graph) != jobs::JobStatus::Ok)
        {
            return false;
        }
        const uint64 waiting = Now().Nanoseconds;
        if (inoutPool.System.Wait(outcome) != jobs::JobStatus::Ok || outcome != jobs::JobOutcome::Succeeded)
        {
            return false;
        }
        inoutTimes.Wait.Add(Now().Nanoseconds - waiting);
        uint64 longestPose = 0;
        uint64 longestPalette = 0;
        uint64 latest = 0;
        for (uint32 i = 0; i < inoutSchedule.Count; ++i)
        {
            const Range& range = inoutSchedule.Ranges[i];
            const JobTimes& pose = inoutPool.Times[range.PoseJob.Index];
            const JobTimes& palette = inoutPool.Times[range.PaletteJob.Index];
            if (pose.Start < submitted || pose.End < pose.Start || palette.Start < pose.Start ||
                palette.End < palette.Start)
            {
                return false;
            }
            longestPose = math::Max(longestPose, pose.End - pose.Start);
            longestPalette = math::Max(longestPalette, palette.End - palette.Start);
            latest = math::Max(latest, pose.Start - submitted);
        }
        inoutTimes.Dispatch.Add(latest);
        inoutTimes.Pose.Add(longestPose);
        inoutTimes.Palette.Add(longestPalette);
    }
    const uint64 ready = Now().Nanoseconds;
    if (Publish(actors) == false)
    {
        return false;
    }
    const uint64 end = Now().Nanoseconds;
    inoutTimes.Merge.Add(end - ready);
    inoutTimes.Frames.Add(end - start);
    return true;
}

bool TryCompare(const Rig& first, const Rig& second, uint32 count, Policy policy, Pool& inoutPool) noexcept
{
    Array<Actor> reference;
    Array<Actor> actors;
    const Memory empty;
    if (actors.TryResize(count) == false)
    {
        return false;
    }
    for (uint32 i = 0; i < count; ++i)
    {
        if (actors[i].Prepare(i < count / 2 ? first : second, i + 1) == false)
        {
            return false;
        }
    }
    Schedule schedule;
    const bool isParallel = policy != Policy::Serial && policy != Policy::Blocks;
    if (isParallel == true && schedule.Prepare(actors, policy) == false)
    {
        return false;
    }
    const usize bytes = Memory{}.Containers.LiveRequestedBytes - empty.Containers.LiveRequestedBytes;
    if (reference.TryResize(count) == false)
    {
        return false;
    }
    for (uint32 i = 0; i < count; ++i)
    {
        if (reference[i].Prepare(*actors[i].SourceOrNull, i + 1) == false)
        {
            return false;
        }
    }
    Measurements times;
    Measurements baseline;
    Measurements warm;
    Memory before;
    usize events = 0;
    for (uint32 tick = 0; tick < FRAMES + WARMUP; ++tick)
    {
        if (tick == WARMUP)
        {
            before = Memory{};
        }
        // A delayed leading range may not cause early publication or change output order.
        schedule.Ranges[0].ShouldDelay = tick == 0 && first.Skeleton.GetJointCount() != second.Skeleton.GetJointCount();
        if (TryStep(reference, Policy::Serial, schedule, inoutPool, baseline) == false ||
            TryStep(actors, policy, schedule, inoutPool, tick < WARMUP ? warm : times) == false)
        {
            return false;
        }
        for (uint32 i = 0; i < count; ++i)
        {
            if (Matches(actors[i], reference[i]) == false)
            {
                return false;
            }
            events += actors[i].Advance.EventCount;
        }
    }
    if (before.IsUnchanged() == false || events != usize{2} * count)
    {
        return false;
    }
    if (first.Skeleton.GetJointCount() <= BLOCK_WIDTH + 1 &&
        TryOffsets(first.Binding, actors[0].Pose, reference[0].Published) == false)
    {
        return false;
    }
    // A binding may have been replaced since preparation. Reject the entire set before swapping even actor 0.
    const math::Affine3* previous = actors[0].Published.GetData();
    ++actors[count - 1].BindingRevision;
    if (Publish(actors) == true || actors[0].Published.GetData() != previous)
    {
        return false;
    }
#if LUDUS_COMPILED_LOG_LEVEL <= LUDUS_LOG_LEVEL_INFO
    const uint64 tail = times.Frames.GetTail();
    LUDUS_LOG_INFO(LOG,
                   "actors={} joints={}/{} policy={} bytes={} frame_ns median={} p95={} pose={} palette={} start={} "
                   "wait={} merge={} events={}",
                   count,
                   first.Skeleton.GetJointCount(),
                   second.Skeleton.GetJointCount(),
                   static_cast<uint32>(policy),
                   bytes,
                   times.Frames.Values[(FRAMES - 1) / 2],
                   tail,
                   times.Pose.GetTail(),
                   times.Palette.GetTail(),
                   times.Dispatch.GetTail(),
                   times.Wait.GetTail(),
                   times.Merge.GetTail(),
                   events);
#else
    static_cast<void>(bytes);
#endif
    return true;
}
} // namespace

bool TryQualifyRanges() noexcept
{
    Pool pool;
    if (pool.System.Initialize(
    {
        .WorkerCount = WORKERS,
        .Hooks =
        {
            .TraceOrNull = Pool::Trace,
            .ContextOrNull = &pool,
        },
    }) != jobs::JobStatus::Ok)
    {
        return false;
    }
    for (const usize width : {BLOCK_WIDTH - 1, BLOCK_WIDTH, BLOCK_WIDTH + 1})
    {
        Rig edge;
        if (edge.Prepare(static_cast<uint32>(width)) == false ||
            TryCompare(edge, edge, 1, Policy::Blocks, pool) == false)
        {
            return false;
        }
    }
    Rig small;
    Rig large;
    if (small.Prepare(SMALL_RIG) == false || large.Prepare(LARGE_RIG) == false)
    {
        return false;
    }
    constexpr uint32 FEW = 8;
    constexpr uint32 GROUP = 32;
    for (const uint32 count : {1U, FEW, GROUP, ACTORS})
    {
        for (const bool isMixed : {false, true})
        {
            for (const Policy policy :
                 {Policy::Serial, Policy::Blocks, Policy::Fixed, Policy::Weighted, Policy::Pipelined})
            {
                if (TryCompare(large, isMixed == true ? small : large, count, policy, pool) == false)
                {
                    LUDUS_LOG_ERROR(LOG,
                                    "Pose comparison failed for {} actors under policy {}. Check rig admission, worker "
                                    "support and reference parity.",
                                    count,
                                    static_cast<uint32>(policy));
                    return false;
                }
            }
        }
    }
    return pool.System.Shutdown() == jobs::JobStatus::Ok;
}
} // namespace ludus::character_demo::qualification
