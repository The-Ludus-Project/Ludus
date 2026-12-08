#pragma once

#include "player_scene.h"

#include <ludus/foundation/base/pointer.hpp>

namespace ludus::first_person
{
/// Evaluates saved Interact rotation clips against one mounted Raster World.
class PlayerSequences final
{
public:
    PlayerSequences() noexcept;
    ~PlayerSequences() noexcept;

    /// Admit the snapshot's cooked clips. The snapshot must outlive the mounted session.
    [[nodiscard]] bool Open(const PlayableSnapshot& snapshot, const PlayerScene& scene) noexcept;
    /// Claim the closest unfinished sequence within reach when closer than another interaction.
    /// A running sequence claims the press without restarting.
    [[nodiscard]] bool Interact(foundation::math::Vector3d eyeWorld,
                                foundation::float64 simulationSeconds,
                                foundation::float64 otherDistanceSquared) noexcept;
    /// Evaluate the World clock and stage changed draw transforms for Raster.
    [[nodiscard]] bool Stage(foundation::float64 simulationSeconds, PlayerScene& inoutScene) noexcept;
    /// True after any clip has reached its accepted final pose.
    [[nodiscard]] bool HasCompletedClip() const noexcept;
    /// Keep the accepted pose or restore the previous transforms after a rejected submission.
    void Finish(bool hasAcceptedScene, PlayerScene& inoutScene) noexcept;

private:
    struct State;
    foundation::UniquePtr<State> mState;
};
} // namespace ludus::first_person
