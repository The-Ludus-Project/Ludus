// Original two-leg step for the Take 4 transfer. Only public, installable APIs.
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/quaternion.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/transform.hpp>
#include <ludus/foundation/math/vector.hpp>

#include <ludus/animation/clip.hpp>
#include <ludus/animation/clip_player.hpp>
#include <ludus/animation/cook/retarget.hpp>
#include <ludus/animation/pose.hpp>
#include <ludus/animation/skeleton.hpp>

#include <cstdio>

namespace
{
using namespace ludus::animation;
using namespace ludus::animation::cook;
using namespace ludus::foundation;
using namespace ludus::foundation::math;
constexpr uint32 JOINTS = 7;
constexpr uint32 RATE = 16;
constexpr uint32 KEYS = RATE + 1;
constexpr uint32 SUPPORT = 1;
constexpr uint32 SWING = 4;
constexpr float32 STANCE = 0.10F;
constexpr float32 SOLE = 0.08F;
constexpr float32 TRAVEL = 0.32F;
constexpr float32 SCALE = 0.90F;
constexpr float32 SOURCE_HEIGHT = 0.88F;
constexpr float32 TARGET_HEIGHT = 0.72F;
constexpr float32 BASIS = 0.20F;
constexpr float32 LIFT = 0.10F;
constexpr float32 FLOAT_ERROR = 0.04F;
constexpr float32 SLIDE_ERROR = 0.12F;
constexpr float32 TOLERANCE = 1e-6F;
constexpr float32 CONTACT_TOLERANCE = 0.001F;
constexpr uint64 TARGET_BASE = 100;
constexpr uint64 ANKLE = TARGET_BASE + SUPPORT + 2;
constexpr ClipIdentity STEP{1539, 1};
constexpr ClipIdentity PROFILE{4556, 1};
constexpr ClipEventRecord BEAT{ .EventId = 42, .TimeSeconds = 0.5 };
constexpr StaticArray<uint64, JOINTS> IDS{{1, 2, 3, 4, 5, 6, 7}};
constexpr usize TRACK_SAMPLES = static_cast<usize>(JOINTS) * KEYS;
using Tracks = StaticArray<TransformTRS, TRACK_SAMPLES>;
using Roots = StaticArray<RootTransform, KEYS>;

Quaternion Bend(float32 angle) noexcept
{
    return {Sin(angle * 0.5F), 0, 0, Cos(angle * 0.5F)};
}

bool PrepareRig(bool isTarget, Skeleton& outRig) noexcept
{
    constexpr float32 THIGH = 0.48F;
    constexpr float32 SHIN = 0.32F;
    StaticArray<SkeletonJointRecord, JOINTS> joints{};
    joints[0].SubtreeEnd = JOINTS;
    joints[0].RestLocal.Translation.Y = (isTarget == true ? TARGET_HEIGHT : SOURCE_HEIGHT) + SOLE;
    for (uint32 i = 0; i < JOINTS; ++i)
    {
        joints[i].JointId = isTarget == true ? TARGET_BASE + i : IDS[i];
    }
    // Reverse sibling order on the source. A positional copy would plant the swinging leg.
    const float32 angle = isTarget == true ? BASIS : 0;
    for (const uint32 hip : StaticArray<uint32, 2>{{SUPPORT, SWING}})
    {
        constexpr uint32 LEG_JOINTS = 3;
        const uint32 end = hip + LEG_JOINTS;
        joints[hip].ParentIndex = 0;
        joints[hip].SubtreeEnd = end;
        joints[hip].RestLocal.Translation.X = ((hip == SUPPORT) == isTarget) ? STANCE : -STANCE;
        joints[hip + 1].ParentIndex = hip;
        joints[hip + 1].SubtreeEnd = end;
        joints[hip + 1].RestLocal.Translation.Y = isTarget == true ? -THIGH : -0.5F;
        joints[hip + 1].RestLocal.Rotation = Bend(angle);
        joints[hip + 2].ParentIndex = hip + 1;
        joints[hip + 2].SubtreeEnd = end;
        joints[hip + 2].RestLocal.Translation = Rotate(Bend(-angle), {0, isTarget == true ? -SHIN : -0.5F, 0});
        joints[hip + 2].RestLocal.Rotation = Bend(-angle);
    }
    return TryPrepareSkeleton({ .Identity = { .AuthoringId = joints[0].JointId }, .Joints = joints }, {}, outRig) ==
           AnimationStatus::Success;
}

// Equal half-metre links on the source. The pole is +Z and the soles stay level.
void PoseLeg(Tracks& inoutSamples, uint32 hip, Vector2 forwardDown) noexcept
{
    const float32 reach = Length(forwardDown);
    const float32 flex = Atan2(Sqrt(1 - reach * reach), reach);
    const float32 angle = -Atan2(forwardDown.X, forwardDown.Y);
    inoutSamples[hip].Rotation = Bend(angle - flex);
    inoutSamples[hip + 1].Rotation = Bend(2 * flex);
    inoutSamples[hip + 2].Rotation = Bend(-angle - flex);
}

bool PrepareMotion(const Skeleton& rig, uint32 rate, Clip& outMotion) noexcept
{
    if (rate == 0 || rate > RATE)
    {
        return false;
    }
    Tracks samples{};
    Roots roots{};
    for (uint32 key = 0; key <= rate; ++key)
    {
        const float32 fraction = static_cast<float32>(key) / static_cast<float32>(rate);
        roots[key].Translation.Z = fraction * TRAVEL;
        for (uint32 joint = 0; joint < JOINTS; ++joint)
        {
            samples[key * JOINTS + joint] = rig.GetJoints()[joint].RestLocal;
        }
        const float32 forward = TRAVEL * (fraction - 0.5F);
        PoseLeg(samples, key * JOINTS + SWING, {-forward, SOURCE_HEIGHT});
        PoseLeg(samples, key * JOINTS + SUPPORT, {forward, SOURCE_HEIGHT - LIFT * Sin(kPiF * fraction)});
    }
    return TryPrepareClip(
               {
                   .Identity = {1, 1},
                   .DurationSeconds = 1,
                   .SampleRateHertz = static_cast<float64>(rate),
                   .SampleCount = rate + 1,
                   .TrackJointIds = IDS,
                   .Samples = {samples.GetData(), static_cast<usize>(rate + 1) * JOINTS},
                   .Events = {&BEAT, 1},
                   .RootMode = RootMotionMode::Planar,
                   .RootSamples = {roots.GetData(), rate + 1},
                   .RootEnd = roots[rate],
               },
               rig,
               {},
               outMotion) == AnimationStatus::Success;
}

bool MakeControl(const Skeleton& rig, const Clip& clean, bool shouldSlide, Clip& outControl) noexcept
{
    Tracks samples{};
    Roots roots{};
    for (uint32 key = 0; key < KEYS; ++key)
    {
        const float64 time = static_cast<float64>(key) / RATE;
        if (TrySampleClipRoot(clean, time, roots[key]) != AnimationStatus::Success)
        {
            return false;
        }
        for (uint32 joint = 0; joint < JOINTS; ++joint)
        {
            const uint32 index = key * JOINTS + joint;
            samples[index] = clean.GetSamples()[index];
        }
        // Inject only into the support hip. Keep the opposite leg and extracted trajectory identical.
        Vector3& offset = samples[key * JOINTS + SUPPORT].Translation;
        if (shouldSlide == true)
        {
            offset.Z += SLIDE_ERROR * static_cast<float32>(time);
        }
        else
        {
            offset.Y += FLOAT_ERROR;
        }
    }
    return TryPrepareClip(
               {
                   .Identity = {ANKLE, shouldSlide == true ? 1U : 2U},
                   .DurationSeconds = 1,
                   .SampleRateHertz = RATE,
                   .SampleCount = KEYS,
                   .TrackJointIds = clean.GetTrackJointIds(),
                   .Samples = samples,
                   .Events = clean.GetEvents(),
                   .RootMode = RootMotionMode::Planar,
                   .RootSamples = roots,
                   .RootEnd = roots[RATE],
               },
               rig,
               {},
               outControl) == AnimationStatus::Success;
}

// Export the native local pose as numeric test data. The preview computes its own FK.
bool Replay(const char* name, const Skeleton& rig, const Clip& clip) noexcept
{
    LocalPose pose;
    LocalPose seek;
    ClipPlayer player;
    ClipPlayer cursor;
    if (TryPrepareLocalPose(rig, pose) != AnimationStatus::Success ||
        TryPrepareLocalPose(rig, seek) != AnimationStatus::Success ||
        TryActivateClipPlayer(clip, {1, 1}, player) != AnimationStatus::Success ||
        TryActivateClipPlayer(clip, {2, 1, 1}, cursor) != AnimationStatus::Success ||
        player.GetClipFingerprint() != clip.GetFingerprint())
    {
        return false;
    }
    constexpr uint32 TICKS = 2 * RATE;
    constexpr float64 DELTA = 1.0 / TICKS;
    for (uint32 tick = 0; tick <= TICKS; ++tick)
    {
        ClipAdvanceResult advance;
        ClipAdvanceResult scrub;
        ClipEvent event;
        const float64 time = tick * DELTA;
        if ((tick != 0 &&
             TryAdvanceClipPlayer(clip, DELTA, {&event, 1}, player, advance) != AnimationStatus::Success) ||
            player.GetTimeSeconds() != time || advance.EventCount != (time == BEAT.TimeSeconds ? 1 : 0) ||
            (advance.EventCount != 0 && (event.EventId != BEAT.EventId || event.TimeSeconds != time)) ||
            TrySeekClipPlayer(clip, time, ClipSeekPolicy::Scrub, {}, cursor, scrub) != AnimationStatus::Success ||
            scrub.EventCount != 0 || cursor.GetTimeSeconds() != time ||
            TrySampleClip(clip, player.GetTimeSeconds(), pose) != AnimationStatus::Success ||
            TrySampleClip(clip, cursor.GetTimeSeconds(), seek) != AnimationStatus::Success)
        {
            return false;
        }
        RootTransform root;
        if (TrySampleClipRoot(clip, time, root) != AnimationStatus::Success || root.Rotation != QuaternionIdentity())
        {
            return false;
        }
        std::fprintf(stdout,
                     "%s %.9g %.9g %.9g %.9g",
                     name,
                     time,
                     static_cast<float64>(root.Translation.X),
                     static_cast<float64>(root.Translation.Y),
                     static_cast<float64>(root.Translation.Z));
        for (uint32 joint = 0; joint < JOINTS; ++joint)
        {
            const TransformTRS& local = pose.GetJoints()[joint];
            const TransformTRS& other = seek.GetJoints()[joint];
            if (local.Translation != other.Translation || local.Rotation != other.Rotation ||
                local.Scale != other.Scale)
            {
                return false;
            }
            const Vector3 position = local.Translation;
            const Quaternion rotation = local.Rotation;
            std::fprintf(stdout,
                         " %.9g %.9g %.9g %.9g %.9g %.9g %.9g",
                         static_cast<float64>(position.X),
                         static_cast<float64>(position.Y),
                         static_cast<float64>(position.Z),
                         static_cast<float64>(rotation.X),
                         static_cast<float64>(rotation.Y),
                         static_cast<float64>(rotation.Z),
                         static_cast<float64>(rotation.W));
        }
        std::fputc('\n', stdout);
    }
    return true;
}
} // namespace

int main()
{
    Skeleton source;
    Skeleton target;
    Clip motion;
    if (PrepareRig(false, source) == false || PrepareRig(true, target) == false ||
        PrepareMotion(source, RATE, motion) == false)
    {
        return 1;
    }
    StaticArray<uint64, JOINTS> mapping{{1, 5, 6, 7, 2, 3, 4}};
    StepProfile profile
    {
        .Identity = PROFILE,
        .SourceRig = source.GetCompatibility(),
        .TargetRig = target.GetCompatibility(),
        .SourceIds = mapping,
        .TravelScale = SCALE,
        .Plant =
        {
            .AnkleId = ANKLE,
            .LastKey = RATE,
            .SoleLocal = {0, -SOLE, 0},
            .AnchorWorld = {STANCE, 0, TRAVEL * SCALE * 0.5F},
        },
        .ShouldPlant = false,
    };
    StepDiagnostic diagnostic;
    RetargetedStep direct;
    RetargetedStep corrected;
    if (TryRetargetStep(source, motion, target, profile, {STEP.AuthoringId, 0}, direct, diagnostic) !=
            AnimationStatus::Success ||
        direct.WasCorrected == true || direct.PeakHeight <= CONTACT_TOLERANCE || direct.PeakSlip <= TOLERANCE ||
        direct.Contact.AnchorWorld == profile.Plant.AnchorWorld)
    {
        return 2;
    }
    profile.ShouldPlant = true;
    ++profile.Identity.Revision;
    if (TryRetargetStep(source, motion, target, profile, STEP, corrected, diagnostic) != AnimationStatus::Success ||
        corrected.WasCorrected == false || corrected.Motion.GetIdentity() != STEP ||
        corrected.Motion.GetSkeletonCompatibility() != target.GetCompatibility() ||
        corrected.Source != motion.GetIdentity() || corrected.SourceFingerprint != motion.GetFingerprint() ||
        corrected.Profile != profile.Identity || corrected.Contact.AnkleId != ANKLE ||
        Distance(corrected.Contact.AnchorWorld, profile.Plant.AnchorWorld) > TOLERANCE ||
        corrected.PeakSlip >= CONTACT_TOLERANCE || corrected.PeakHeight >= CONTACT_TOLERANCE)
    {
        return 3;
    }
    const Fingerprint128 accepted = corrected.Motion.GetFingerprint();
    // Both end keys are reachable. Their interpolated rotations miss the floor by over a centimetre.
    Clip sparse;
    StepProfile coarse = profile;
    coarse.Plant.LastKey = 1;
    if (PrepareMotion(source, 1, sparse) == false ||
        TryRetargetStep(source, sparse, target, coarse, STEP, corrected, diagnostic) != AnimationStatus::OutOfRange ||
        diagnostic.TargetId != ANKLE || diagnostic.Solve != SolveResult::Inactive ||
        corrected.Motion.GetFingerprint() != accepted)
    {
        return 7;
    }
    StepProfile stale = profile;
    stale.TargetRig = source.GetCompatibility();
    if (TryRetargetStep(source, motion, target, stale, STEP, corrected, diagnostic) !=
            AnimationStatus::IncompatibleSkeleton ||
        corrected.Motion.GetFingerprint() != accepted)
    {
        return 8;
    }
    profile.Plant.AnchorWorld.Y = -1;
    if (TryRetargetStep(source, motion, target, profile, STEP, corrected, diagnostic) != AnimationStatus::OutOfRange ||
        diagnostic.TargetId != ANKLE || diagnostic.Solve != SolveResult::Unreachable ||
        corrected.Motion.GetFingerprint() != accepted)
    {
        return 4;
    }
    mapping[SWING] = mapping[SUPPORT];
    if (TryRetargetStep(source, motion, target, profile, STEP, corrected, diagnostic) !=
            AnimationStatus::InvalidJointId ||
        diagnostic.SourceId != mapping[SWING] || corrected.Motion.GetFingerprint() != accepted)
    {
        return 5;
    }
    Clip raised;
    Clip sliding;
    if (MakeControl(target, corrected.Motion, false, raised) == false ||
        MakeControl(target, corrected.Motion, true, sliding) == false || Replay("source", source, motion) == false ||
        Replay("basis", target, direct.Motion) == false || Replay("A", target, sliding) == false ||
        Replay("B", target, corrected.Motion) == false || Replay("C", target, raised) == false)
    {
        return 6;
    }
    return 0;
}
