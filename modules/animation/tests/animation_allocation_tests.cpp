// Allocation injection for every Animation preparation path, and proof that pose
// edits, forward kinematics, skinning palettes and inspection never allocate.
// This executable replaces the global allocation functions, which FoundationMemory's
// container domain reaches through the aligned nothrow operator new; sanitizer
// builds use the ordinary suite because sanitizer runtimes replace the same functions.

#include "clip_fixtures.hpp"
#include "codec_fixtures.hpp"
#include "skeleton_fixtures.hpp"

#include <ludus/animation/clip.hpp>
#include <ludus/animation/clip_player.hpp>
#include <ludus/animation/compressed_clip.hpp>
#include <ludus/animation/inspection.hpp>
#include <ludus/animation/modifiers.hpp>
#include <ludus/animation/pose.hpp>
#include <ludus/animation/pose_plan.hpp>
#include <ludus/animation/skeleton.hpp>
#include <ludus/animation/skin_binding.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdlib>
#include <new>

namespace
{
ludus::foundation::int64 gAllocationCount = 0;
bool isTrackingAllocations = false;
ludus::foundation::int64 gFailAfter = -1;

void* AllocateAligned(std::size_t bytes, std::size_t alignment) noexcept
{
    if (isTrackingAllocations == true)
    {
        ++gAllocationCount;
    }
    if (gFailAfter == 0)
    {
        return nullptr;
    }
    if (gFailAfter > 0)
    {
        --gFailAfter;
    }
    if (alignment < alignof(std::max_align_t))
    {
        alignment = alignof(std::max_align_t);
    }
    std::size_t rounded = (bytes + alignment - 1) & ~(alignment - 1);
    if (rounded == 0)
    {
        rounded = alignment;
    }
    return std::aligned_alloc(alignment, rounded);
}

void FreeAligned(void* pointerOrNull) noexcept
{
    std::free(pointerOrNull);
}
} // namespace

// libc++ names the replaceable allocation functions' parameters with reserved
// identifiers (`__sz`), so these replacements cannot match its declarations.
// NOLINTBEGIN(readability-inconsistent-declaration-parameter-name)
void* operator new(std::size_t bytes)
{
    void* pointerOrNull = AllocateAligned(bytes, alignof(std::max_align_t));
    if (pointerOrNull == nullptr)
    {
        throw std::bad_alloc{};
    }
    return pointerOrNull;
}
void* operator new(std::size_t bytes, std::align_val_t alignment)
{
    void* pointerOrNull = AllocateAligned(bytes, static_cast<std::size_t>(alignment));
    if (pointerOrNull == nullptr)
    {
        throw std::bad_alloc{};
    }
    return pointerOrNull;
}
void* operator new(std::size_t bytes, const std::nothrow_t&) noexcept
{
    return AllocateAligned(bytes, alignof(std::max_align_t));
}
void* operator new(std::size_t bytes, std::align_val_t alignment, const std::nothrow_t&) noexcept
{
    return AllocateAligned(bytes, static_cast<std::size_t>(alignment));
}
void operator delete(void* pointerOrNull) noexcept
{
    FreeAligned(pointerOrNull);
}
void operator delete(void* pointerOrNull, std::size_t) noexcept
{
    FreeAligned(pointerOrNull);
}
void operator delete(void* pointerOrNull, std::align_val_t) noexcept
{
    FreeAligned(pointerOrNull);
}
void operator delete(void* pointerOrNull, std::size_t, std::align_val_t) noexcept
{
    FreeAligned(pointerOrNull);
}
void operator delete(void* pointerOrNull, const std::nothrow_t&) noexcept
{
    FreeAligned(pointerOrNull);
}
void operator delete(void* pointerOrNull, std::align_val_t, const std::nothrow_t&) noexcept
{
    FreeAligned(pointerOrNull);
}
// NOLINTEND(readability-inconsistent-declaration-parameter-name)

using namespace ludus::animation;
using namespace ludus::animation::test;
namespace foundation = ludus::foundation;

namespace
{
/// Upper bound on allocations attempted by any one preparation; the loops stop at success.
constexpr ludus::foundation::int64 MAX_INJECTED_FAILURES = 32;

template <typename Prepare, typename RequirePreserved>
void RequireEveryAllocationFailureIsRecoverable(const Prepare& prepare, const RequirePreserved& requirePreserved)
{
    bool hasSucceeded = false;
    for (ludus::foundation::int64 failedAllocation = 0;
         failedAllocation < MAX_INJECTED_FAILURES && hasSucceeded == false;
         ++failedAllocation)
    {
        gFailAfter = failedAllocation;
        const AnimationStatus status = prepare();
        gFailAfter = -1;
        if (status == AnimationStatus::Success)
        {
            hasSucceeded = true;
            REQUIRE(failedAllocation > 0);
        }
        else
        {
            REQUIRE(status == AnimationStatus::OutOfMemory);
            requirePreserved();
        }
    }
    REQUIRE(hasSucceeded == true);
}

ludus::foundation::int64 CountAllocations(const auto& operation)
{
    gAllocationCount = 0;
    isTrackingAllocations = true;
    operation();
    isTrackingAllocations = false;
    return gAllocationCount;
}
} // namespace

TEST_CASE("Every skeleton preparation allocation failure preserves the published generation", "[animation][alloc]")
{
    const ChainJoints chain = MakeChainJoints();
    const BranchJoints branch = MakeBranchJoints();
    Skeleton skeleton = PrepareSkeleton(chain, CHAIN_AUTHORING_ID);
    const ludus::foundation::Fingerprint128 compatibility = skeleton.GetCompatibility();
    RequireEveryAllocationFailureIsRecoverable(
        [&]() { return TryPrepareSkeleton(MakePackage(branch, BRANCH_AUTHORING_ID), {}, skeleton); },
        [&]() {
            REQUIRE(skeleton.GetCompatibility() == compatibility);
            REQUIRE(skeleton.GetJointCount() == CHAIN_JOINT_COUNT);
        });
    REQUIRE(skeleton.GetJointCount() == BRANCH_JOINT_COUNT);
}

TEST_CASE("Every pose and binding preparation allocation failure preserves its output", "[animation][alloc]")
{
    const Skeleton chain = PrepareSkeleton(MakeChainJoints(), CHAIN_AUTHORING_ID);
    const Skeleton branch = PrepareSkeleton(MakeBranchJoints(), BRANCH_AUTHORING_ID);

    LocalPose local;
    REQUIRE(TryPrepareLocalPose(chain, local) == AnimationStatus::Success);
    RequireEveryAllocationFailureIsRecoverable(
        [&]() { return TryPrepareLocalPose(branch, local); },
        [&]() { REQUIRE(local.GetCompatibility() == chain.GetCompatibility()); });
    REQUIRE(local.GetCompatibility() == branch.GetCompatibility());

    ComponentPose component;
    REQUIRE(TryPrepareComponentPose(chain, component) == AnimationStatus::Success);
    RequireEveryAllocationFailureIsRecoverable(
        [&]() { return TryPrepareComponentPose(branch, component); },
        [&]() { REQUIRE(component.GetCompatibility() == chain.GetCompatibility()); });
    REQUIRE(component.GetCompatibility() == branch.GetCompatibility());

    const SkinBindingJointRecord chainEntry{ .JointId = 100, .InverseBindComponent = {} };
    const SkinBindingJointRecord branchEntry{ .JointId = 7, .InverseBindComponent = {} };
    SkinBinding binding;
    REQUIRE(TryPrepareSkinBinding(chain,
                                  { .SkeletonCompatibility = chain.GetCompatibility(), .Palette = {&chainEntry, 1} },
                                  {},
                                  binding) == AnimationStatus::Success);
    RequireEveryAllocationFailureIsRecoverable(
        [&]() {
            return TryPrepareSkinBinding(
                branch,
                { .SkeletonCompatibility = branch.GetCompatibility(), .Palette = {&branchEntry, 1} },
                {},
                binding);
        },
        [&]() { REQUIRE(binding.GetCompatibility() == chain.GetCompatibility()); });
    REQUIRE(binding.GetCompatibility() == branch.GetCompatibility());
}

TEST_CASE("Pose edits, evaluation, skinning and inspection never allocate", "[animation][alloc]")
{
    const Skeleton skeleton = PrepareSkeleton(MakeBranchJoints(), BRANCH_AUTHORING_ID);
    LocalPose local;
    ComponentPose component;
    REQUIRE(TryPrepareLocalPose(skeleton, local) == AnimationStatus::Success);
    REQUIRE(TryPrepareComponentPose(skeleton, component) == AnimationStatus::Success);
    const SkinBindingJointRecord entry{ .JointId = 4, .InverseBindComponent = {} };
    SkinBinding binding;
    REQUIRE(TryPrepareSkinBinding(skeleton,
                                  { .SkeletonCompatibility = skeleton.GetCompatibility(), .Palette = {&entry, 1} },
                                  {},
                                  binding) == AnimationStatus::Success);

    AnimationStatus setStatus = AnimationStatus::InvalidArgument;
    AnimationStatus evaluateStatus = AnimationStatus::InvalidArgument;
    AnimationStatus paletteStatus = AnimationStatus::InvalidArgument;
    AnimationStatus inspectStatus = AnimationStatus::InvalidArgument;
    AnimationStatus resetStatus = AnimationStatus::InvalidArgument;
    math::Affine3 palette{};
    JointInspection inspection{};
    const ludus::foundation::int64 allocations = CountAllocations([&]() {
        setStatus = local.TrySetJoint(3, MakeTransform({1, 0, 0}, math::QuaternionIdentity(), {2, 1, 1}));
        evaluateStatus = TryEvaluateComponentPose(skeleton, local, component);
        paletteStatus = TryComputeSkinningPalette(binding, component, {&palette, 1});
        inspectStatus = TryInspectJoint(skeleton, local, &component, 3, inspection);
        resetStatus = local.TryResetToRest(skeleton);
    });
    REQUIRE(allocations == 0);
    REQUIRE(setStatus == AnimationStatus::Success);
    REQUIRE(evaluateStatus == AnimationStatus::Success);
    REQUIRE(paletteStatus == AnimationStatus::Success);
    REQUIRE(inspectStatus == AnimationStatus::Success);
    REQUIRE(resetStatus == AnimationStatus::Success);
}

TEST_CASE("Every clip preparation allocation failure preserves the published clip", "[animation][alloc]")
{
    const Skeleton skeleton = PrepareSkeleton(MakeChainJoints(), CHAIN_AUTHORING_ID);
    const ClipSource source = MakeClipSource();
    Clip clip = PrepareClip(MakeClipPackage(source, ClipWrapMode::Clamp), skeleton);
    const ludus::foundation::Fingerprint128 published = clip.GetFingerprint();
    RequireEveryAllocationFailureIsRecoverable(
        [&]() { return TryPrepareClip(MakeClipPackage(source, ClipWrapMode::Loop), skeleton, {}, clip); },
        [&]() {
            REQUIRE(clip.GetFingerprint() == published);
            REQUIRE(clip.GetWrapMode() == ClipWrapMode::Clamp);
        });
    REQUIRE(clip.GetWrapMode() == ClipWrapMode::Loop);
}

TEST_CASE("Clip sampling, activation, advances and seeks never allocate", "[animation][alloc]")
{
    const Skeleton skeleton = PrepareSkeleton(MakeChainJoints(), CHAIN_AUTHORING_ID);
    const ClipSource source = MakeClipSource();
    const Clip clip = PrepareClip(MakeClipPackage(source, ClipWrapMode::Loop), skeleton);
    LocalPose local;
    REQUIRE(TryPrepareLocalPose(skeleton, local) == AnimationStatus::Success);
    foundation::StaticArray<ClipEvent, CLIP_EVENT_COUNT * 4> events{};
    const foundation::BorrowedView<ClipEvent> eventView{events.GetData(), events.GetSize()};

    AnimationStatus activateStatus = AnimationStatus::InvalidArgument;
    AnimationStatus advanceStatus = AnimationStatus::InvalidArgument;
    AnimationStatus seekStatus = AnimationStatus::InvalidArgument;
    AnimationStatus sampleStatus = AnimationStatus::InvalidArgument;
    AnimationStatus rootStatus = AnimationStatus::InvalidArgument;
    ClipPlayer player;
    ClipAdvanceResult result{};
    RootTransform root{};
    const ludus::foundation::int64 allocations = CountAllocations([&]() {
        activateStatus = TryActivateClipPlayer(clip,
                                               {
                                                   .InstanceId = 1,
                                                   .ActivationId = 1,
                                                   .StartTimeSeconds = 0.1,
                                                   .Rate = 1,
                                               },
                                               player);
        advanceStatus = TryAdvanceClipPlayer(clip, 2.3, eventView, player, result);
        seekStatus = TrySeekClipPlayer(clip, 0.2, ClipSeekPolicy::Traverse, eventView, player, result);
        sampleStatus = TrySampleClip(clip, player.GetTimeSeconds(), local);
        rootStatus = TrySampleClipRoot(clip, player.GetTimeSeconds(), root);
    });
    REQUIRE(allocations == 0);
    REQUIRE(activateStatus == AnimationStatus::Success);
    REQUIRE(advanceStatus == AnimationStatus::Success);
    REQUIRE(seekStatus == AnimationStatus::Success);
    REQUIRE(sampleStatus == AnimationStatus::Success);
    REQUIRE(rootStatus == AnimationStatus::Success);
}

TEST_CASE("Every compressed clip and decoder preparation allocation failure preserves its output", "[animation][alloc]")
{
    // Cooking runs with allocation injection off: ACL's compressor cannot recover from it.
    const RigJoints joints = MakeRigJoints();
    const Skeleton rig = PrepareRig(joints);
    const RigClipSource activeSource = MakeRigClipSource(joints, AuthoredMotion::Active);
    const RigClipSource idleSource = MakeRigClipSource(joints, AuthoredMotion::MostlyIdle);
    const Clip active = PrepareRigClip(activeSource, rig, ClipWrapMode::Clamp, CODEC_CLIP_DURATION_SECONDS);
    const Clip idle = PrepareRigClip(idleSource, rig, ClipWrapMode::Clamp, CODEC_CLIP_DURATION_SECONDS);
    const foundation::Array<foundation::uint8> activePackage = CookPackage(active, rig);
    const foundation::Array<foundation::uint8> idlePackage = CookPackage(idle, rig);

    CompressedClip compressed = AdmitPackage(activePackage, rig);
    const usize activePayloadBytes = compressed.GetPayloadBytes();
    RequireEveryAllocationFailureIsRecoverable(
        [&]() { return TryPrepareCompressedClip({idlePackage.GetData(), idlePackage.GetSize()}, rig, {}, compressed); },
        [&]() {
            REQUIRE(compressed.GetSourceFingerprint() == active.GetFingerprint());
            REQUIRE(compressed.GetPayloadBytes() == activePayloadBytes);
        });
    REQUIRE(compressed.GetSourceFingerprint() == idle.GetFingerprint());

    CompressedClipDecoder decoder;
    REQUIRE(TryPrepareCompressedClipDecoder(1, decoder) == AnimationStatus::Success);
    RequireEveryAllocationFailureIsRecoverable(
        [&]() { return TryPrepareCompressedClipDecoder(RIG_TRACK_COUNT, decoder); },
        [&]() { REQUIRE(decoder.GetTrackCapacity() == 1); });
    REQUIRE(decoder.GetTrackCapacity() == RIG_TRACK_COUNT);
}

TEST_CASE("Compressed seeks, sequential decode and single-track decode never allocate", "[animation][alloc]")
{
    const RigJoints joints = MakeRigJoints();
    const Skeleton rig = PrepareRig(joints);
    const RigClipSource activeSource = MakeRigClipSource(joints, AuthoredMotion::Active);
    const RigClipSource idleSource = MakeRigClipSource(joints, AuthoredMotion::MostlyIdle);
    const Clip active = PrepareRigClip(activeSource, rig, ClipWrapMode::Loop, CODEC_CLIP_DURATION_SECONDS + 0.01);
    const Clip idle = PrepareRigClip(idleSource, rig, ClipWrapMode::Clamp, CODEC_CLIP_DURATION_SECONDS);
    const foundation::Array<foundation::uint8> activePackage = CookPackage(active, rig);
    const foundation::Array<foundation::uint8> idlePackage = CookPackage(idle, rig);
    const CompressedClip activeCompressed = AdmitPackage(activePackage, rig);
    const CompressedClip idleCompressed = AdmitPackage(idlePackage, rig);
    CompressedClipDecoder decoder;
    REQUIRE(TryPrepareCompressedClipDecoder(RIG_TRACK_COUNT, decoder) == AnimationStatus::Success);
    LocalPose pose;
    REQUIRE(TryPrepareLocalPose(rig, pose) == AnimationStatus::Success);

    usize failures = 0;
    math::TransformTRS hand{};
    const ludus::foundation::int64 allocations = CountAllocations([&]() {
        // Sequential playback at 60 Hz, random seeks across both clips (rebinding the decoder),
        // the loop endpoint gap and single-track decode of the hand.
        for (uint32 step = 0; step < CODEC_CLIP_SAMPLE_COUNT; ++step)
        {
            const float64 time = static_cast<float64>(step) / CODEC_CLIP_RATE_HERTZ;
            failures += decoder.TrySampleClip(activeCompressed, time, pose) == AnimationStatus::Success ? 0 : 1;
        }
        for (const float64 time : {3.2, 0.4, 4.005, 1.7, 0.0, 4.01})
        {
            failures += decoder.TrySampleClip(activeCompressed, time, pose) == AnimationStatus::Success ? 0 : 1;
            failures +=
                decoder.TrySampleClip(idleCompressed, time > 4 ? 4 : time, pose) == AnimationStatus::Success ? 0 : 1;
            failures +=
                decoder.TrySampleJoint(activeCompressed, time, RIG_HAND, hand) == AnimationStatus::Success ? 0 : 1;
        }
    });
    REQUIRE(allocations == 0);
    REQUIRE(failures == 0);
}

TEST_CASE("Pose plan recooks are transactional and shared-player transitions allocate nothing",
          "[animation][alloc][plan]")
{
    const Skeleton skeleton = PrepareSkeleton(MakeChainJoints(), CHAIN_AUTHORING_ID);
    const ClipSource source = MakeClipSource();
    const Clip clip = PrepareClip(MakeClipPackage(source, ClipWrapMode::Loop), skeleton);
    const PosePlayer player{ .Id = 7 };
    const PoseLayer base{ .Id = 1, .PlayerId = 7 };
    const PoseLayer additive{ .Id = 2, .PlayerId = 7, .Operation = PoseOperation::AddLocal, .ReferencePlayerId = 7 };
    const foundation::StaticArray<PoseState, 2> states{{
        { .Id = 1, .Layers = {&base, 1} },
        { .Id = 2, .Layers = {&additive, 1} },
    }};
    const foundation::StaticArray<PoseTransition, 2> edges{{
        { .Id = 1, .FromId = 1, .ToId = 2, .DurationSeconds = 1 },
        { .Id = 2, .FromId = 2, .ToId = 1, .DurationSeconds = 1 },
    }};
    const PoseProgram program
    {
        .Players = {&player, 1},
        .States = states,
        .Transitions = edges,
        .InitialId = 1,
        .InputCount = 1,
    };
    PosePlan plan;
    PoseDiagnostic diagnostic;
    const bool isRequested = true;
    REQUIRE(plan.TryCompile(skeleton, {&clip, 1}, program, diagnostic) == AnimationStatus::Success);
    REQUIRE(plan.TryStage({&clip, 1}, {&isRequested, 1}, 0.25) == AnimationStatus::Success);
    REQUIRE(plan.Commit() == true);
    RequireEveryAllocationFailureIsRecoverable(
        [&]() { return plan.TryCompile(skeleton, {&clip, 1}, program, diagnostic); },
        [&]() {
            REQUIRE(plan.GetTrace().Players[0].GetTimeSeconds() == 0.25);
            REQUIRE(plan.GetTrace().Events[0].EventId == EVENT_QUARTER);
        });
    usize failures = 0;
    const int64 allocations = CountAllocations([&]() {
        for (usize tick = 0; tick < 128; ++tick)
        {
            const uint64 revision = plan.GetPoseOrNull()->GetRevision();
            failures += plan.TryStage({&clip, 1}, {&isRequested, 1}, 0.25) == AnimationStatus::Success ? 0 : 1;
            failures += plan.Commit() == true ? 0 : 1;
            failures += plan.GetPoseOrNull()->GetRevision() > revision ? 0 : 1;
        }
    });
    REQUIRE(allocations == 0);
    REQUIRE(failures == 0);
    REQUIRE(plan.GetTrace().Players[0].GetCycle() == 32);
}

TEST_CASE("Modifier preparation survives allocation failure and game ticks allocate nothing", "[animation][alloc]")
{
    const Skeleton rig = PrepareSkeleton(MakeBranchJoints(), BRANCH_AUTHORING_ID);
    LocalPose pose;
    REQUIRE(TryPrepareLocalPose(rig, pose) == AnimationStatus::Success);
    const ModifierSlot joint{0, true};
    const PoseModifier aim{ .Id = 1, .Kind = ModifierKind::Aim, .Joints = {&joint, 1} };
    const ModifierInput input{ .TargetWorld = { .Translation = {0, 1, 0} } };
    ModifierPipeline pipeline;
    const auto prepare = [&]() { return pipeline.TryPrepare(rig, {&aim, 1}); };
    REQUIRE(prepare() == AnimationStatus::Success);
    REQUIRE(pipeline.TryStage(rig, pose, { .Seconds = 1 }, {&input, 1}) == AnimationStatus::Success);
    REQUIRE(pipeline.Commit() == true);
    RequireEveryAllocationFailureIsRecoverable(prepare, [&]() { REQUIRE(pipeline.GetReports()[0].Id == 1); });
    usize failures = 0;
    const int64 allocations = CountAllocations([&]() {
        for (uint64 tick = 1; tick <= 128; ++tick)
        {
            failures += pipeline.TryStage(rig,
                                          pose,
                                          {
                                              .Tick = tick,
                                              .Seconds = 1,
                                          },
                                          {&input, 1}) == AnimationStatus::Success
                            ? 0
                            : 1;
            failures += pipeline.Commit() == true ? 0 : 1;
            failures += pipeline.GetPoseOrNull()->GetRevision() == tick ? 0 : 1;
        }
    });
    REQUIRE(allocations == 0);
    REQUIRE(failures == 0);
}
