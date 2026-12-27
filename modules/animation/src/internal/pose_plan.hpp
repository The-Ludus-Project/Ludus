#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/animation/pose_plan.hpp>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/hash/hash.hpp>

namespace ludus::animation::detail
{
using foundation::Array;
using foundation::BorrowedView;
using foundation::float32;
using foundation::float64;
using foundation::StaticArray;
using foundation::uint64;
using foundation::usize;

inline constexpr usize NO_STATE = MAX_PLAN_STATES;
inline constexpr usize NO_PLAYER = MAX_PLAN_PLAYERS;

struct State final
{
    uint64 Id = 0;
    usize Parent = NO_STATE;
    usize Depth = 0;
    usize First = 0;
    usize BaseEnd = 0;
    usize End = 0;
    usize Root = NO_PLAYER;
    uint64 Players = 0;
    uint64 Path = 0;

    [[nodiscard]] LUDUS_INLINE bool Contains(usize index) const noexcept
    {
        return (Path & (uint64{1} << index)) != 0;
    }
};

struct Edge final
{
    PoseTransition Rule{};
    usize From = NO_STATE;
    usize To = NO_STATE;
};

struct Binding final
{
    PosePlayer Settings{};
    foundation::Fingerprint128 Generation{};
    LocalPose Sample;
};

struct Program final
{
    Array<State> States;
    Array<Edge> Edges;
    Array<PoseInstruction> Instructions;
    Array<LocalPose> References;
    Array<float32> Weights;
    Array<Binding> Bindings;
    LocalPose Rest;
    usize InputCount = 0;
    PosePlanCapacity Capacity{};
};

struct Frame final
{
    LocalPose Pose;
    StaticArray<ClipPlayer, MAX_PLAN_PLAYERS> Players{};
    StaticArray<float64, MAX_PLAN_STATES> Elapsed{};
    StaticArray<uint64, MAX_PLAN_STATES> Path{};
    StaticArray<uint64, MAX_PLAN_STATES> Exited{};
    StaticArray<uint64, MAX_PLAN_STATES> Entered{};
    Array<ClipEvent> Events;
    usize Leaf = NO_STATE;
    usize ExitCount = 0;
    usize EntryCount = 0;
    usize EventCount = 0;
    usize RotationFallbacks = 0;
    RootTransform RootDelta{};
    uint64 TransitionId = 0;
    usize Source = NO_STATE;
    float64 FadeElapsed = 0;
    float64 FadeDuration = 0;
    float32 Weight = 1;
    bool HasSnapshot = false;
};

struct PosePlanStorage final
{
    Program Code;
    StaticArray<Frame, 2> Frames{};
    usize Published = 0;
    uint64 Revision = 1;
    [[nodiscard]] LUDUS_INLINE Frame& GetLive() noexcept
    {
        return Frames[Published];
    }
    [[nodiscard]] LUDUS_INLINE Frame& GetNext() noexcept
    {
        return Frames[1 - Published];
    }
    LocalPose Snapshot;
    Array<ClipEvent> Muted;
    bool HasCandidate = false;
};

[[nodiscard]] AnimationStatus
EvaluateLayers(const Program& program, const LocalPose& snapshot, Frame& inoutFrame) noexcept;
} // namespace ludus::animation::detail
