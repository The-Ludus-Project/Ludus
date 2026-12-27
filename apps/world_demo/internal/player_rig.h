#pragma once

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/math/vector.hpp>

#include <ludus/animation/clip.hpp>
#include <ludus/animation/clip_player.hpp>
#include <ludus/animation/pose.hpp>
#include <ludus/animation/pose_plan.hpp>
#include <ludus/animation/skeleton.hpp>
#include <ludus/animation/status.hpp>

namespace ludus::world_demo
{
namespace internal
{
struct WorldTestAccess;
}

/// Only the playback cursor and the joint Gameplay needs cross a tick boundary.
struct PlayerPose final
{
    animation::ClipPlayer Playback;
    foundation::math::Vector3 TipComponent{};
    foundation::uint64 Tick = 0;
};

/// One room's prepared melee clip and reusable evaluation scratch.
class PlayerRig final
{
public:
    [[nodiscard]] animation::AnimationStatus Prepare(PlayerPose& outPose) noexcept;
    /// Advance a tick-local candidate. Discard it on any failure, including a later World commit failure.
    [[nodiscard]] animation::AnimationStatus Advance(foundation::float64 seconds, PlayerPose& inoutCandidate) noexcept;

    /// Publish the staged player clock only once the World accepts this tick.
    void Publish(PlayerPose& inoutPose) noexcept;

private:
    friend struct internal::WorldTestAccess;
    animation::Skeleton mSkeleton;
    animation::Clip mClip;
    animation::PosePlan mPlan;
    animation::ComponentPose mComponent;
};
} // namespace ludus::world_demo
