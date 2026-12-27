#pragma once

#include "player_scene.h"

#include <ludus/foundation/base/pointer.hpp>

namespace ludus::platform
{
class HostedSurfaceChannel;
}

namespace ludus::first_person
{
/// Scene changes one accepted script invocation staged for Raster.
struct BehaviorStage final
{
    bool HasLightChange = false;
    /// A door left the display scene. Its collision leaves when Raster accepts the frame.
    bool HasDoorChange = false;
};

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
    /// Dispatch a carried action or the nearest proximity binding. Stage accepted commands for Raster.
    [[nodiscard]] BehaviorStage Interact(foundation::math::Vector3d eyeWorld,
                                         foundation::uint64 tick,
                                         PlayerScene& inoutScene,
                                         const PlayerBehaviorBinding* carriedOrNull = nullptr) noexcept;
    /// Publish the accepted script state and open its door to the player, or restore the previous light and door if
    /// Raster rejects the candidate.
    void
    Finish(bool hasAcceptedScene, PlayerScene& inoutScene, gameplay::traversal::WalkingController& inoutWalk) noexcept;

private:
    struct State;
    foundation::UniquePtr<State> mState;
};
} // namespace ludus::first_person
