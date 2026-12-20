#pragma once

#include "player_scene.h"

#include <ludus/foundation/base/pointer.hpp>

namespace ludus::platform
{
class HostedSurfaceChannel;
}

namespace ludus::first_person
{
/// Owns this Play session's project behaviors and their staged interaction effects.
class PlayerBehavior final
{
public:
    PlayerBehavior() noexcept;
    ~PlayerBehavior() noexcept;

    /// Snapshot and display scene must outlive this session. Empty bindings are valid.
    [[nodiscard]] bool Open(const PlayableSnapshot& snapshot, const PlayerScene& scene) noexcept;
    /// Borrow the hosted window for accepted diagnostics. Detach before replacing the active World.
    void SetDebugTarget(platform::HostedSurfaceChannel* channelOrNull, foundation::uint64 generation) noexcept;
    /// Squared distance to the nearest reachable project behavior, or a value beyond every valid reach.
    [[nodiscard]] foundation::float64 GetReachableDistanceSquared(foundation::math::Vector3d eyeWorld) noexcept;
    /// Dispatch to the nearest reachable binding. True stages a light change for Raster.
    [[nodiscard]] bool
    Interact(foundation::math::Vector3d eyeWorld, foundation::uint64 tick, PlayerScene& inoutScene) noexcept;
    /// Publish the accepted script state, or restore the previous light if Raster rejects the candidate.
    void Finish(bool hasAcceptedScene, PlayerScene& inoutScene) noexcept;

private:
    struct State;
    foundation::UniquePtr<State> mState;
};
} // namespace ludus::first_person
